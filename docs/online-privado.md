# El online propio del juego y cómo armar un servidor privado (P4AU)

El menú RED del juego es su **online integrado**: el servicio oficial que ArcSys/Nintendo montaron para la versión
de Switch y el único modo online. Esos servidores **ya no existen**, así que el juego intenta conectar, falla y se queda en bucle. Esta
página documenta (1) cómo funciona ese online por dentro, (2) qué tiene implementado el runtime para hablar su
idioma, y (3) cómo capturar su protocolo y armar un **servidor privado** que lo reemplace.

```
menú RED ──► nn::nex (middleware online, estático en main)
               ├─ JobNNIDLogin / JobSigloLogin ──► backend de cuentas (HTTP/curl)
               ├─ StationProbe / URLProbeList ───► "stations" (listado de servidores)
               ├─ RendezVous / RVNATRelay ───────► RV (emparejamiento + NAT, UDP)
               ├─ PRUDPStream / UDPTransport ────► transporte confiable de gameplay (UDP)
               └─ HttpClient (curl estático) ────► API REST (user/login, user/create, ...)
                     todo bajo nn::socket (POSIX) + nn::nsd (DNS) + nifm/account
```

## Qué se sabe del código del juego (revisión 2026-12-20)

De la tabla de símbolos y las cadenas de `main` (dump en `private/p4au/analysis/`):

- El online es **nn::nex** (491 símbolos RTTI): `JobNNIDLogin`, `JobSigloLogin`, `JobTicketManagerLogin`,
  `JobBackEndServicesLogin`, `RendezVous` (+`RVClientCore`, `RVNATRelay`, `RelayStream`, `RelayMessage`),
  `StationProbe`/`StationProbeList`/`StationContactInfo`, `PRUDPStream`/`PRUDPEndPoint` (PRUDP v0/v1),
  `SecureStream`/`RC4Encryption`/`JobDeriveKey`/`HMACChecksum`, `Ticket`, `AuthenticationClient`,
  `ServiceClient`, `Ranking2Client`, `HttpClient`/`CurlHttpConnection` (curl + nghttp2/HTTP2 estáticos),
  `WebSocketClient`, `NgsBridgeImp`, `NetworkEmulator`/`VirtualModem` (emulación de red para pruebas).
- Rutas HTTP vistas en plano: `user/login`, `user/create`. Claves de config: `Libz_SigloMiddlewareInfo`,
  `DBM_LobbyServerURL`. Hay un **JWT embebido** junto a las cadenas de servicio
  (`{"alg":"RS256","jku":"https://e03a97819c9711e59510d820a52f298a-sb.baaS.nintendo.com/1.0.0/certificates",...}`
  — BaaS de Nintendo). Los nombres de host de las stations **no** están en claro: el juego los **formatea en
  tiempo de ejecución** con plantillas como `g%08x-%%.s.n.srv.nintendo.net`, `nncs1-%.n.n.srv.nintendo.net`,
  `nncs2-%.n.n.srv.nintendo.net` (nombres de servicio `*.n.srv.nintendo.net`, descubrimiento estilo SRV).
- El juego importa el **conjunto POSIX** de `nn::socket` (`Connect(int, sockaddr*, uint)`,
  `GetAddrInfo(..., addrinfo**, ...)`, `Poll(pollfd*, int, int)`, `InetPton/Ntop/Aton`, `RecvFrom/SendTo`, ...)
  y una única función `nn::nsd`: `Resolve(long, Fqdn*, Fqdn const&)`. **No** importa `nn::ssl` (TLS, si lo hay,
  vive dentro del sdk/curl), y el transporte de gameplay es UDP (PRUDP).
- **El contrato real de `Resolve`** (desensamblado de su único call site, `main+0x43dfc4`, confirmado con el
  juego en ejecución el 2026-12-20):

  ```
  snprintf(buf256, 0x100, "g%08x-%%.s.n.srv.nintendo.net", id);   // el FQDN del servicio
  Resolve(out256, buf256, 0);        // a1 = FQDN de entrada (C string); a2 = 0, sin usar
  format(stream, "https://%s/", out256);   // a0 recibe el host resuelto como C string
  ...conexión...                    // el Result ni se comprueba en este call site
  ```

  Es decir: `Fqdn` es compatible con un buffer de chars, y lo que el juego quiere es *nombrar el servicio →
  obtener el host al que conectarse*. El HLE implementa ese contrato (y vuelca los tres argumentos al log por
  si otro call site o versión usa otro layout).
- El punto exacto donde el online moría (logs `private/p4au/nx_fixtest*.log` y `nx.log` del 2026-12-20): tras
  el setup de cuenta (nifm/account HLE), `Resolve` no estaba implementado → el juego conectaba a
  `https://<basura>/` → error `0x41132` → `ShowError` (tragado) → reintento infinito.

## Qué tiene el runtime ahora (`runtime/src/hle_net.cpp` + `svc_bsd.cpp` + `svc_account.cpp`)

| Pieza | Estado |
|---|---|
| `nifm` (¿hay red?, IP primaria, peticiones) | HLE — siempre "hay red" |
| `account` (token cache, eventos, uid, nickname) | HLE + `acc:u0` con usuarios falsos (`users.txt`) |
| `nn::socket` conjunto **tipado** (SockAddr) | HLE |
| `nn::socket` conjunto **POSIX** (el que usa nex) | HLE — socket/connect/bind/accept/recv/send/recvfrom/sendto/close/shutdown/fcntl/getsetsockopt/getsockname/**Poll**/GetLastErrno |
| `GetAddrInfo`/`FreeAddrInfo` (POSIX addrinfo) | HLE — resuelve con el host; `NX_NET_DNS` intercepta |
| `InetAton/Ntoa/Ntop/Pton`, `InetHtonl/Ntohl/Htons/Ntohs` | HLE |
| `nn::nsd::Resolve` | HLE — contrato real del juego (a1 = FQDN de entrada, a0 = host resuelto de salida), `NX_NET_DNS`, si no: DNS real; los 3 args volcados al log |
| `bsd:u` (sysmodule de sockets que usa el sdk por dentro) | IPC HLE (Socket/Connect/Close + log del resto) |
| Captura de tráfico | cada `send`/`recv` vuelca hex+ASCII al log (64 msgs por fd y luego 1/128; `NX_NET_DUMP=0` lo apaga) |
| `err::ShowError` | tragado (sin applet de error) — el juego sigue vivo en las rutas de error |

### `NX_NET_DNS`: apuntar el online a tu servidor

```bash
# todos los nombres -> esta máquina (para capturar en local):
NX_NET_DNS="*=127.0.0.1"

# o solo los que te interesan, con comodín de suffix:
NX_NET_DNS="station.p4au.example=192.168.1.50,*.srv.nex.example=192.168.1.50"
```

Lo usan `nn::nsd::Resolve` y `GetAddrInfo`, así que **todo** el flujo (probe de stations, login, RV,
gameplay) puede apuntar a una máquina que tú controlas sin tocar el juego. Las coincidencias son
case-insensitive; `*.suffix` casa cualquier host terminado en `.suffix` y un `*` suelto casa todos.

**Truco del puerto:** el valor puede llevar puerto (`127.0.0.1:8443`). `Resolve` lo escribe tal cual y el
juego construye `https://127.0.0.1:8443/` — así llegas a un probe en un puerto alto **sin root** (el juego
pide `https://` y sin override iría a puerto 443, que sí necesita root para escuchar).

## Capturar el protocolo (paso 1 del servidor privado)

1. **Levanta el probe** (captura TCP+UDP, sin dependencias):

   ```bash
   python3 tools/online_probe.py --tcp 8080,8443,27015 --udp 27015,3478,3479 \
       --log private/p4au/online_capture.log
   ```

   (con `sudo` puedes además escuchar 80/443; sin root, usa el truco del puerto de arriba.)

2. **Lanza el juego con el DNS apuntando al probe**:

   ```bash
   NX_NET_DNS="*=127.0.0.1:8443" NX_NET_DUMP=1 bash games/p4au/tools/run_pc.sh capture 600
   # o lánzalo normal (launcher) y entra al menú RED/online del juego.
   ```

3. **Entra al menú online del juego** (el mismo que antes moría en `nsd::Resolve`). Ahora:
   - `nx.log` muestra `Resolve: a1=<hex>` con el **FQDN real** del servicio (la plantilla
     `g........-...n.srv.nintendo.net` ya formateada) y `Resolve(<host>) -> NX_NET_DNS override ...` —
     anota esos nombres: son la puerta al servidor privado.
   - `Resolve: wrote "127.0.0.1:8443" at a0=...` — el juego ya tiene el host y seguirá con
     `https://127.0.0.1:8443/`.
   - El probe escribe cada paquete (hex+ASCII, con hora y peer) en `online_capture.log`.
   - El juego habla **HTTPS** aquí: lo primero que llegará al probe es un `16 03 01 ...` (ClientHello de
     TLS), cuyo **SNI** repite el nombre de host. El handshake no completará (el probe no sabe de TLS) y el
     juego mostrará su error — pero la captura ya habrá dado el nombre real y los primeros bytes. El
     siguiente paso es termininar TLS en el probe (certificado auto-firmado; si el juego verifica el
     certificado hará falta más) o encontrar cómo desactivar TLS.

4. **Lee las dos mitades del mismo diálogo**: `nx.log` (lo que el juego *cree* que envía/recibe, con fd y
   dirección) + `online_capture.log` (lo que realmente llegó al socket). Con eso se lee el protocolo.

## Armar el servidor privado (plan por fases)

- **Fase 0 (hecha): hablar el idioma.** HLE completo de socket/nsd/nifm/account + `NX_NET_DNS` + captura en
  ambos extremos. El juego ya llega a conectar de verdad en vez de morir en DNS.
- **Fase 1: capturar.** Lo de arriba. Resultado esperado: la lista de hosts/puertos y los primeros bytes de
  station-probe, login y RV.
- **Fase 2: responder lo mínimo.** Construir un servidor que conteste lo capturado (station-list, login con
  ticket Kerberos/session key, Secure Connection y matchmaking). Implementado en `tools/online_server.py`.
- **Fase 3: gameplay.** Pruebas P2P UDP y NAT traversal completas con el motor del propio juego, más
  `tools/p4au_dedicated_server.py` como servidor dedicado con panel web.

## Registro de la captura del 2026-12-20 (dos iteraciones)

1. **Primera pasada** (binario con el contrato viejo de `Resolve`): el juego llamó `Resolve(out, in=0)` —
   mi código leía el argumento equivocado, falló, y el juego murió conectando a `https://<basura>/`.
   De ahí salió el desensamblado del call site (`main+0x43dfc4`) y el contrato real.
2. **Segunda pasada** (contrato corregido): `Resolve` funcionó de punta a punta —
   - FQDN real del servicio: **`g2ce30400-%.s.n.srv.nintendo.net`** (la plantilla `g%08x-%%.s...` con el
     id `2ce30400`; el `%.s` literal sobrevive — es lo que el juego pasa, y `NX_NET_DNS="*"` lo casa igual).
   - `wrote "127.0.0.1:8443" at a0` → el juego siguió: `InetPton`, IP primaria, y pidió el servicio
     **`ssl`** por `sm` (no existe → stub genérico, `ssl cmd 5` devolvió ok sin datos de salida).
   - **Crash**: `FATAL: call into the middle of a function: main+3720e0` — el juego toma la dirección de
     un callback push-back con `adrp+add` (`main+371004`) y la llama por registro; el recompilador no
     sembraba entradas desde pares `adrp+add` (solo `adr`, `bl`, FDE, PLT, símbolos, relocs). Arreglado en
     `recomp/analysis.py` (commit `bb1d30e`): main recompilado (16287 funciones, 0 sin handling, la tabla
     ya tiene `main_003720E0`), ctest 11/11, el juego arranca al título.
   - Nada llegó al probe: el crash era antes de la conexión TCP, y la segunda instancia del probe no pudo
     enlazar (la primera seguía viva — comprobar `pgrep -f online_probe` antes de cada captura).
3. **Tercera pasada** (tras el arreglo del recompilador): **sin crash** — el juego llegó mucho más lejos:
   - `Resolve` ×2 (el FQDN del servicio y después el host ya resuelto), IPs, y pidió el servicio **`ssl`**
     por `sm` → stub genérico (`cmd 5` ok sin datos de salida).
   - Se quedó **~35 s "cargando"** (sin una sola llamada de socket: ni connect ni getaddrinfo) y dio el
     error `0x3ed32` (módulo `0x1F6`, desc `0x132` — el mismo desc que el `0x41132` anterior, distinto
     módulo: el componente que falla es otro).
   - Conclusión: el juego **espera algo del sysmodule `ssl`** que el stub nunca le da. El sdk trae la
     biblioteca cliente completa de `nn::ssl` (`nnsslContextCreate/ConnectionCreate/DoHandshake/Read/
     Write/Poll`, proxies CMIF de `ISslContext`/`ISslConnection`): curl del juego lo usa como backend TLS
     (`CURL_SSL_BACKEND`, `CURLOPT_SSL_CTX_FUNCTION...`). En hardware real el sysmodule hace el TLS; con
     el stub, el handshake nunca completa → timeout → error.
   - Plan: implementar un servicio `ssl` falso tipo **"TLS en claro"** — handshake siempre exitoso (sin
     cripto) y Read/Write reenviando en claro por el TCP real: curl cree que negoció TLS y el probe
     recibe HTTP/2 en claro. Para eso falta saber qué comandos manda el cliente: el logging de IPC ahora
     vuelca la cadena de llamadas completa (backtrace) de cada comando sin implementar.
4. **Siguiente paso esperado**: con el servicio `ssl` implementado, curl mandará la petición de verdad →
   el probe verá la conexión TCP y los primeros bytes (HTTP/2 en claro, o el ClientHello si el TLS lo
   hiciera el juego — la captura lo dirá).
5. **Cuarta pasada** (backtrace del cmd 5): `ISslService::Initialize(3)` via `ServiceSession::Initialize`
   (`sdk+39a900`) ← `nn::ssl::Initialize` ← `nnsslInitialize` ← el juego. El stub devolvió ok y el juego
   siguió (Resolve#2, construcción de mensajes) — pero **sin una sola llamada de socket** y con los hilos
   de trabajo esperando en condition variables: la espera está en la lógica propia del juego (nex), no en
   una respuesta del servicio ssl. Se implementó:
   - `svc_ssl.cpp`: servicio `ssl` propio (cmd 5 → ok; el resto cae al stub genérico con logging completo
     de comando+input+cadena de llamadas).
   - **Autodiagnóstico**: volcado de todos los hilos (con sus cadenas) 8 s y 25 s después del
     `ISslService::Initialize`, y en el momento exacto en que el juego guarda su error
     (`ErrorResultVariant::operator=`) — la espera deja de ser una caja negra sin pedir otra corrida.
6. **Bug del comodín en IP literales** (encontrado al releer la cuarta pasada): el juego re-resolvió el
   `127.0.0.1` que ya le habían dado (Resolve#2) y `NX_NET_DNS="*"` lo casa también, devolviéndole
   `127.0.0.1:8443` — una "IP" con puerto que su lógica de conexión no entiende. Corregido: una IP
   literal se responde tal cual (como el DNS real), sin override, en `Resolve` y `GetAddrInfo`. El truco
   `host:puerto` sigue funcionando para los nombres (Resolve#1 → `https://127.0.0.1:8443/`).

## 2026-12-24: del TCP al WebSocket, PRUDPLite y el primer RMC de NEX

Con los arreglos de socket-options/GetPeerName y un servicio `ssl` "TLS en claro" el online integrado
da un salto grande: ya no muere en el menú RED; llega a hablar con un servidor privado propio.

### Arreglos que desbloquearon el flujo
- **`nnsocketGetPeerName`** (`runtime/src/hle_net.cpp`): el juego (curl) llama esta función exportada por
  el sdk, que internamente usa el cliente `bsd:u` del sdk (nunca inicializado porque `nn::socket::Initialize`
  es HLE) y abortaba en un puntero NULL (`sdk+387514`). Ahora se HLE-ea `GetPeerName` (y alias
  `nnsocketGetPeerName` / `detail::GetPeerName`) sobre la tabla de fds de `hle_net`; además
  `host_to_guest_sockaddr_posix` escribe el layout BSD real (`sin_len` en 0, `sin_family=AF_INET` en 1,
  puerto en 2, IP en 4 — confirmado por el dump de `Connect`).
- **`nn::ssl` ya no se sustituye a nivel de API**: se quitó el stub de `nn::ssl::Context::Create` y el
  cliente real del sdk habla con el servicio `ssl` (`runtime/src/svc_ssl.cpp`).
- **`svc_ssl.cpp` — TLS en claro**:
  - `ISslService`: 5 `Initialize`, 0 `CreateContext`.
  - `ISslContext`: 2 `CreateConnection` (y opciones/contadores/PKI triviales).
  - `ISslConnection`: 0 `SetSocketDescriptor` (guarda el fd de `nn::socket`), 1 `SetHostName`,
    2 `SetVerifyOption`, 3 `SetIoMode`, 8/9 `DoHandshake`/`DoHandshakeGetServerCert` (éxito inmediato, sin
    certificado), 10 `Read` y 11 `Write` (recv/send en claro sobre el fd del host), 12 `Pending`,
    13 `Peek`, 14 `Poll`, 26/27 ALPN, opciones.
  - **`Read`/`Write`/`Peek` son no bloqueantes** y devuelven `ResultWouldBlock = 0x1987B` (módulo SSLSrv
    123 en bits bajos, descripción 204 en bits altos; el juego compara exactamente `0x1987B`, descompuesto
    en `main+39172c`). Devolver 0 bytes como éxito se interpreta como EOF y el driver WebSocket cierra; y
    bloquear dentro de un handler IPC congela todos los servicios (el runtime serializa IPC con un mutex:
    el hilo de audio deja de avanzar y el frame loop se cuelga).
  - Conectar el fd de `nn::socket` con el servicio `ssl` se hace con `net_guest_socket_host_fd`
    (`runtime/src/net_bridge.h`).

### Lo que habla el juego (capturado)
1. **WebSocket**: tras el TCP/TLS-en-claro, el juego envía un upgrade HTTP/1.1 a `/`:
   `Upgrade: websocket`, `Sec-WebSocket-Key: NEX`, `Sec-WebSocket-Version: 13`,
   `Sec-WebSocket-Protocol: NEX`. El servidor responde `101 Switching Protocols` con
   `Sec-WebSocket-Accept` y `Sec-WebSocket-Protocol: NEX`.
2. **PRUDPLite** (formato Switch de NEX, dentro de frames WebSocket binarios):
   - `80 06 00 00 aa 1f 01 00 40 00 00 00 | 00 04 06 00 00 00` = SYN (`type=0`, `flags=NEED_ACK=4`,
     stream types 10/10, ports 31→1 auth, packet_id 0, opción 0 `Support = 0x00000006` es decir
     minor_version 6).
   - El servidor responde SYN+ACK con opción 0 (`Support`) + opción 1 (connection signature, 16B;
     HMAC-MD5 con la clave `26c31f381e46d6eb38e1af6ab70d11` sobre IP+puerto del cliente).
   - CONNECT (type 1, flags RELIABLE|NEED_ACK, packet_id 1) trae opción 0 + opción 0x80 (Lite signature);
     el servidor contesta CONNECT+ACK (packet_id 1, opción Support) y a partir de ahí DATA (type 2,
     flags RELIABLE|NEED_ACK) con ACKs normales.
3. **Primer mensaje NEX/RMC** (104B): `protocol=0x0A` (Authentication), `method=6`
   (`ValidateAndRequestTicketWithParam`), `call_id=8`, con `struct_header` activo (minor_version >=3):
   `ValidateAndRequestTicketParam` con `platform=3`, `username="1311862289879068560"` y un `DataHolder`
   `"AuthenticationInfo"` (token/ngs_version/token_type/server_version).
   El servidor privado respondió con un `ValidateAndRequestTicketResult` mínimo (struct con pid 64-bit,
   ticket buffer, station URL, server_time, server_name, source_key) y el juego **aceptó y parseó la
   respuesta** (mandó aggregate ACK y pasó a otro estado/error `0x26132`), aunque todavía no se completa
   el login.

### Herramienta nueva
- `tools/online_server.py`: servidor privado mínimo sin dependencias — completa el upgrade WebSocket, el
  handshake PRUDPLite (SYN/SYN+ACK, CONNECT/CONNECT+ACK, DATA+ACK, agregación de fragmentos), parsea RMC y
  responde al primer `ValidateAndRequestTicketWithParam` con un ticket falso; registra cada paquete y
  mensaje.
  ```bash
  python3 tools/online_server.py --tcp 8080 --log private/p4au/online_server.log
  # juego: NX_NET_DNS="*=127.0.0.1:8080" ...
  ```

### Lo que falta para un servidor privado completo
- El resultado de autenticación debe llevar un **ticket Kerberos/session key** válido y una **StationURL**
  del servidor seguro (puerto PRUDP 2) que el juego acepte; el siguiente error observado es `0x26132`
  (el servidor aún no valida/descifra el ticket ni conoce la `connection_check` del CONNECT seguro).
- Después vienen los protocolos NEX de juego (SecureConnection/Login, RendezVous, matchmaking, PRUDP de
  partida) — es un proyecto mucho mayor, pero el camino técnico está demostrado: DNS override + TLS en
  claro + WebSocket + PRUDPLite + RMC sobre un servidor propio.

## 2026-12-24 (cierre): servidor privado operativo y partida 2 jugadores

`tools/online_server.py` ya no es un scaffold: implementa el flujo completo del menú RED con nn::nex:

- PRUDPLite sobre WebSocket + RMC; Ticket Granting/Authentication con Kerberos y Secure Connection (Register,
  RequestConnectionData/RequestUrls, UpdateUrls/ReplaceUrl, SendReport).
- MatchmakeExtension (0x6D) y MatchMaking (0x15): browse/crear/unirse/salir, GetParticipantsURLs,
  UpdateApplicationBuffer (11) y UpdateMatchmakeSessionAttribute (12); Ranking2 básico; DataStore (objetos
  persistentes en `private/p4au/online_datastore` + subida/bajada HTTP multipart).
- Servidor NNCS de NAT check en UDP 10025/10125 sobre 127.0.0.1 y 127.0.0.2 (respuestas 16B BE
  `{type, client_port, client_ip, server_ip}`), sinkholes 33334/33335; NAT Traversal (0x03) reenvía
  InitiateProbe (método 2) con Ntrpa/Ntrpp/probeinit=1 y limita reintentos.

### El arreglo clave del join: RVCID único por conexión

En el CONNECT seguro el cliente envía `cid=0`; el servidor asigna ahora un **CID/RVCID único** por conexión
(`NEXT_CONNECTION_ID`, p. ej. 1 para el host y 2 para el join) y lo devuelve en la respuesta de Secure
Connection Register. El juego usa ese valor como su RVCID en las StationURL de prueba
(`RequestProbeInitiationExt`) y su motor NAT indexa los peers por RVCID. `GetParticipantsURLs` debe anunciar
ese mismo RVCID por participante (no `pid & 0xffffffff`, que era el bug): si no coincide, el motor no encuentra
al peer (`lookup -> -1`), las estadísticas de probe quedan en `-1` y a los ~10 s el join envía
`ReportNATTraversalResultDetail(cid, False, detail=200, rtt=0xffffffff)` y `EndParticipation` ("No se ha podido
conectar con la sala", error `0x42932`).

### Flujo verificado con dos clientes (2026-12-24)

Con dos instancias (`NX_USER=1` y `NX_USER=2`) y
`NX_NET_DNS="nncs1-%.n.n.srv.nintendo.net=127.0.0.1:10025,nncs2-%.n.n.srv.nintendo.net=127.0.0.2:10025,*=127.0.0.1:8080"`:

1. Host: RED -> Combate contra jugador -> Crear sala. Join: RED -> Combate contra jugador -> Buscar salas -> unirse.
2. `GetParticipantsURLs` devuelve endpoints 127.0.0.1:32898 / :54797 con RVCID 1 / 2; ambos clientes
   intercambian probes P2P (UDP 25B/27B) en su socket de juego y el join completa el NAT traversal.
3. Ambos aparecen en la sala ("Sala Isradmc", "Preparándose"); ambos pulsan A (`k`): estado "¡Vamos!" ->
   selección de personaje -> tipo -> color -> pantalla VS -> intro `LIVE` del escenario y combate por UDP P2P
   directo (paquetes de estado de 72/216/1000 B entre los dos clientes), sin RMC sin manejar en el servidor.

Limitación de pruebas: el servidor usa direcciones locales fijas (127.0.0.1 / 127.0.0.2) pensadas para dos
clientes en la misma máquina; para LAN/Internet harían falta direcciones/enlace configurables. En llvmpipe la
película de apertura dura ~95 s y la carga de la escena de combate ~50 s (no es un cuelgue del servidor).

### PID único por dispositivo (2026-12-25): evitar expulsiones mutuas PC/teléfono

El servidor identifica cada sesión por el PID NEX (`AuthenticationInfo.username`); si llega otro CONNECT seguro con
el mismo PID, cierra la conexión anterior (correcto para una reconexión, pero PC y teléfono con el mismo PID se
expulsan en bucle cada pocos segundos). Por eso **todos los jugadores usan un PID genérico aleatorio de 62 bits**
(`0x4000000000000000 | 62 bits`; PID positivo < 2^63; colisión práctica ~1/4.6e18), nunca el PID fijo integrado del
juego (`0x1234ABCD5678EF90`):

- Sin cuenta: el PC lo guarda en `private/p4au/launcher.json` (`local_pid`) y Android en SharedPreferences
  (`local_pid`); se exporta como `NX_NEX_PID`.
- Con cuenta registrada: `p4au_store.create_account` genera también un PID genérico aleatorio para la cuenta (no
  secuencial), y el launcher exporta el PID de la cuenta. Cada cuenta/dispositivo debe tener su propio PID si quiere
  jugar a la vez.
- Si se lanza el juego sin launcher y sin `NX_NEX_PID`, `svc_account.cpp` genera/persiste el mismo tipo de PID
  genérico en `<data root>/local_pid` en vez de usar el PID integrado.
- El servidor registra `PRUDP duplicate pid=...: closed previous connection ...` si detecta una colisión.

### Notificaciones NEX (2026-12-25): salir/disolver sala sin colgar la UI

Las notificaciones usan los tipos estándar de NEX (`NotificationEvent.type = categoría*1000 + subtipo`):

- `3001` (nuevo participante): se envía a todos los participantes y a cada participante existente sobre el nuevo;
  el cliente la espera tras crear/unirse a una sala (sin ella la UI se queda en "Creando...").
- `3002` (participación cancelada): `MatchMaking::CancelParticipation`.
- `3007` (participante desconectado): limpieza al cerrarse la conexión.
- `3008` (participación terminada): `MatchMakingExt::EndParticipation` (protocolo 0x32). Las salas de P4AU se crean
  con `Gathering::m_uiFlags = 0x600` (flags de notificar eventos de participación a todos): `3008` debe enviarse a
  **todos** los participantes originales, **incluido el que se sale**, después de la respuesta `bool true`. Sin ese
  `3008` el cliente que se sale se queda colgado/crashea y el host tarda en actualizar la sala.
- En `3002`/`3007`/`3008`: `pidSource = participante`, `param1 = gid`, `param2 = participante`, `text = mensaje`,
  `param3 = 0`. Si la sala no tiene el flag de notificar a todos, solo se avisa al dueño (salvo migración de dueño).
- `4000` (cambio de dueño) y `110000` (cambio de host): al migrar la propiedad si la sala tiene el flag
  `MigrateOwner` (0x10). Sin ese flag, si el dueño sale o se desconecta la sala se disuelve y se manda `109000` a los
  restantes (comportamiento de P4AU).
- `109000` (gathering unregistered): al atender `MatchMaking::UnregisterGathering`/`UnregisterGatherings` se envía a
  todos los participantes, incluido el dueño, tras la respuesta `bool true`; sin ella la confirmación de "disolver
  sala" desaparece pero la pantalla queda congelada esperando el evento (`tests/test_p4au_online.py` lo cubre).

### Mensajes rápidos y chat de sala (2026-12-25)

Los mensajes de sala usan NEX **MessageDelivery** (protocolo `0x1B`, método 1 `DeliverMessage`) con un
`BinaryMessage` como `anydata`. Aunque el protocolo figura como `noresponse`, P4AU espera el **resultado RMC vacío**
tras cada mensaje: si no se envía, su cola de chat se queda bloqueada y cada jugador solo puede mandar un mensaje
por sala hasta volver a entrar. El `recipient` es la gathering (`type=2`, `gid` de la sala) y el `body` es:

- **Mensajes rápidos** (botón `L` en la sala): código UTF-16LE con terminador, p. ej. `"^t:00\0"` para
  «¡Vamos a pasarlo bien!»; el cliente traduce el código a su idioma local.
- **Mensaje libre** (`ZL`): texto UTF-16LE con terminador (máx. 24 caracteres vía `nn::swkbd`).

El cliente envía `sender=0` y `sender_name=""`; el servidor rellena `sender` con el PID de la conexión,
`sender_name` (nickname de cuenta si existe) y `reception_time`, y reenvía el mismo `BinaryMessage` como petición
**servidor → cliente** de `MessageDelivery` (`0x1B`, método 1) a **todos** los participantes de la sala,
**incluido el emisor** (su registro de chat local se actualiza con ese push). El protocolo
**Messaging** (`0x17`, método 1 `DeliverMessage`) también está implementado con respuesta
`modified_message + sandbox_ids + participants` y el mismo reenvío. `tests/test_p4au_online.py` cubre ambos
(`test_room_quick_message_relays_to_all_participants`, `test_messaging_deliver_message_response_and_push`).

### Combate clasificatorio y NAT con dos dispositivos en la misma red (2026-12-25)

`Combate clasificatorio` usa MatchmakeExtension (`0x6D`): primero `BrowseMatchmakeSessionNoHolderNoResultRange`
(método 52) y luego `AutoMatchmakeWithParamPostpone` (método 40) con `AutoMatchmakeParam` (sesión plantilla
`game_mode=0`, `attribs=[769,4,0,0,0,0]`, `flags=0x600`, y criterios de búsqueda
`attribs=['769','4','0,3','','','']`, `max_participants='2,2'`). El servidor ahora:

1. Busca una sesión abierta que cumpla los criterios y tenga hueco; si existe, mete al jugador en ella.
2. Si no, crea la sesión ranked con el PID como owner/host.
3. Devuelve el `MatchmakeSession` **antes** de enviar los `3001` (si el 3001 llega mientras el cliente aún
   monta la pantalla de búsqueda se pierde el diálogo «Se ha encontrado un oponente»).
4. Si el jugador ya está en una sesión (el cliente repite el método 40), le devuelve esa misma sesión.
5. `WithdrawMatchmaking` (46/47) lo saca de las sesiones ranked pendientes.

Con dos jugadores reales el flujo completo funciona: búsqueda → «Se ha encontrado un oponente» → Sí → VS/combate
P2P. Si los dos dispositivos están en la misma red/NAT (móvil + PC), sus probes NNCS llegan con la misma IP
pública pero puertos distintos: `_consume_nat_endpoint` ahora consume los bursts en **orden FIFO** y elimina solo
el burst de ese puerto (antes tomaba el más reciente y le asignaba al primer cliente el puerto del segundo,
dejando al otro sin endpoint y haciendo fallar el NAT/`EndParticipation`). El combate sigue siendo UDP P2P directo:
el VPS solo interviene en login, salas, matchmaking y NAT; para bajar el lag de la pelea hay que optimizar la red
entre los dos jugadores (Wi-Fi/5 GHz, misma región, sin VPN, port forwarding/UPnP), no el servidor NEX.

En el servidor, el logging de cada paquete/RMC es asíncrono (hilo escritor con cola) para no bloquear los hilos de
red con `flush` de archivo/stdout bajo el `LOCK` global; los sockets TCP usan `TCP_NODELAY` y keepalive.

### Resultado de partida ranked: PSR, rango y vuelta al menú (2026-12-26)

Al terminar un combate clasificatorio P4AU ejecuta esta secuencia NEX antes de dejar la pantalla de ganador:

1. `DataStore::GetMeta(data_id=0, owner=pid, persistence_id=1)` (dcode/P-card) y luego `GetMeta` con
   `persistence_id=2` para su objeto **`rank`**: un `meta_binary` de 1024 B con PSR, grado, EXP y récord. La
   primera vez devuelve `DataStoreNotFound` (`0x80690004`); las siguientes devuelve el último objeto de ese slot
   (`make_ds_meta` convierte `meta_binary` hex/bytes correctamente; antes fallaba al serializar `""` como `str`).
2. `DataStore::PostMetaBinary` (método 21) crea el objeto `rank` y devuelve su `data_id`; en partidas posteriores
   `PostMetaBinaryWithDataId` (método 41) actualiza su `meta_binary` (también se soporta `ChangeMeta` 38).
3. `Ranking2::PutScore` para las categorías 1/2/4/5/6 (PSR/récord/etc.) y `GetRanking(category=2)` para el ranking.
4. `DataStore::PreparePostObject/CompletePostObject` para actualizar la P-card `dcode`.
5. `MatchMaking::UnregisterGathering(gid)` de la sesión ranked. En ranked **no** se envía la notificación
   `109000` (en salas normales sí es necesaria para desbloquear la UI): si se manda, P4AU muestra «Se ha producido
   un error mientras se buscaba una sala» en la siguiente búsqueda. Las sesiones ranked se marcan con
   `sess.ranked=True` para distinguirlas de las salas normales.

Con esto la pantalla de ganador avanza al menú de clasificatorio con el PSR/grado actualizados y permite buscar de
nuevo. Pruebas: `test_datastore_get_meta_by_persistence_slot`, `test_datastore_post_meta_binary_rank_slot`,
`test_unregister_ranked_gathering_is_silent`.

## Limitaciones conocidas

- El contrato de `nn::nsd::Resolve` ya se conoce de primera mano (desensamblado del call site + ejecución:
  a1 = FQDN de entrada, a0 = host resuelto de salida, a2 sin usar). Queda por confirmar `InAddr` (layout
  desconocido, headers NDA) — `InetAton` vuelca los bytes de salida al log para leerlo.
- `bsd:u` e `hle_net` tienen tablas de descriptores **separadas**: si algún código mezcla crear el socket por
  un camino y usarlo por el otro, saldrá `ENOTSOCK` en el log (se vería y se unifica si aparece).
- El login NNID real no existe aquí: `acc:u0` da usuarios falsos y el token cache va vacío. Un servidor
  privado tendrá que inventarse su propio "ticket" (modelo Kerberos/NEX) y el cliente lo reenvía al
  servidor seguro.
- El `SO_RCVTIMEO` de 4 bytes del sdk se sigue pasando a Linux como timeval (EINVAL visible en el log);
  de momento el juego usa Poll y no impide avanzar.
- El hueco `adrp+add` del recompilador está arreglado, pero quedan **637 `br` sin resolver** en main
  (llamadas indirectas por punteros calculados en tiempo de ejecución) — si un camino nuevo del online
  choca con uno, el FATAL lo dirá y la semilla correspondiente se añade (mismo patrón que `bb1d30e`).

## Referencias

- `runtime/src/hle_net.cpp` — todo el HLE de red (comentarios con el porqué de cada heurística).
- `runtime/src/svc_ssl.cpp` — servicio `ssl` (TLS en claro: handshake directo + Read/Write sobre el fd).
- `runtime/src/net_bridge.h` — puente `svc_ssl` -> tabla de fds de `hle_net`.
- `runtime/src/svc_bsd.cpp` — `bsd:u`, el sysmodule de sockets por dentro del sdk.
- `runtime/src/svc_account.cpp` — `acc:u0` (usuarios falsos, perfiles, uid).
- `tools/online_probe.py` — captura TCP/UDP del online del juego.
- `tools/online_server.py` — servidor privado NEX operativo (WebSocket + PRUDPLite + RMC, auth segura,
  matchmaking, Ranking2, MatchmakeReferee, NAT traversal, DataStore, cuentas/API HTTP y métricas).
- `tools/p4au_store.py` — persistencia SQLite (cuentas, sesiones, baneos, DataStore, rankings, referee, auditoría).
- `tools/p4au_account.py` — CLI de registro/login de cuentas del servidor (usado por `launcher.sh`).
- `tools/p4au_dedicated_server.py` + `tools/dedicated_ui.html` + `tools/public_status.html` — servidor dedicado Linux
  con panel web de administración y página pública de estado; ver [servidor-dedicado.md](servidor-dedicado.md).
- `tools/install_dedicated_server.sh`, `tools/p4au-dedicated.service`, `tools/Dockerfile.dedicated`,
  `tools/docker-compose.yml` — despliegue systemd/Docker.
- `tests/test_p4au_online.py` — tests Python del store y handlers RMC (Ranking2/MatchmakeReferee).
- `docs/servidor-dedicado.md` — servidor dedicado con panel web y notas de despliegue/Cloudflare.
