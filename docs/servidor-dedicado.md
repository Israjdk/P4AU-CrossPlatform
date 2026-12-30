# Servidor dedicado P4AU con interfaz web (Linux)

`tools/p4au_dedicated_server.py` arranca el servidor privado `nn::nex` (`tools/online_server.py`)
junto con un panel web de administración (`tools/dedicated_ui.html`) pensado para una comunidad
pequeña o mediana. No necesita dependencias web externas ni CDN: la interfaz usa HTML/CSS/JS
embebidos y la API se sirve con la librería estándar de Python. La persistencia es SQLite
(`tools/p4au_store.py`).

## Arranque rápido

Desde la raíz del repo:

```bash
private/venv/bin/python tools/p4au_dedicated_server.py
```

- Servidor NEX: TCP `8080` (y UDP `10025/10125/33334/33335` para NAT check/probes).
- Relay UDP heredado del prototipo de rollback separado: UDP `27016` (`relay_enabled`/`relay_port`). El rollback
  integrado de RED no lo usa (ver [netplay-rollback.md](netplay-rollback.md)).
- Panel web: `http://127.0.0.1:8081/` · estado público: `http://127.0.0.1:8081/status`.
- Configuración: `private/p4au/dedicated_server.json` (se crea/actualiza al arrancar).
- SQLite: `private/p4au/dedicated.db` (cuentas, sesiones, baneos, DataStore, rankings, referee y auditoría).
- Log del protocolo: `private/p4au/dedicated_server.log`.

El **launcher gráfico** (`games/p4au/launcher/launcher.py`, lanzado con `games/p4au/tools/launcher_gui.sh`) es un
script Python que se abre sin compilar y muestra un panel oscuro moderno (`dashboard.html` en una ventana Yad WebKit
o navegador por defecto) con las secciones Jugar, Online, Cuenta, Instalar y Compilar; los selectores de archivos y
el progreso usan diálogos nativos del escritorio. Configura el servidor privado (Servidor NEX / NNCS 1 / NNCS 2, por
defecto `189.49.111.202:8080`, `189.49.111.202:10025`, `189.49.111.202:10025`) y una **cuenta del servidor** opcional (iniciar
sesión / crear cuenta / cerrar sesión). El rollback ya va integrado en los combates online RED (ver
[netplay-rollback.md](netplay-rollback.md)); no hay tarjeta ni relay aparte que configurar. Al pulsar Jugar exporta
`NX_NET_DNS` y siempre `NX_NEX_PID`: el PID de la
cuenta si hay sesión, o un PID genérico aleatorio de 62 bits generado una vez por instalación (`local_pid`) para que
PC y teléfono no se expulsen entre sí. **Probar conexión** comprueba HTTP `/api/community` y hace probes UDP reales a
ambos NNCS en el puerto 10025; **Abrir panel web** abre `http://127.0.0.1:8081/`. La instalación del juego pide solo
la ROM y `prod.keys` con el selector del sistema, instala dependencias de compilación con `sudo` si faltan y compila
con progreso/registro. `--terminal` abre el menú/diálogo clásico.

El launcher de terminal equivalente es `games/p4au/tools/launcher.sh`; admite la misma cuenta opcional y usa
`tools/p4au_account.py` para el login/registro.

## Despliegue WAN / comunidad

Requisitos de red para que el online funcione fuera de localhost:

- **NNCS (`nncs_ips`)**: el NAT check del juego espera dos direcciones NNCS. En local se usan `127.0.0.1` y
  `127.0.0.2`. En un VPS con dos IPs públicas se asignan ambas; con **una sola IPv4 pública** (por ejemplo
  Hostinger KVM 1) se repite la misma IP en `nncs_ips` y se pone `"udp_bind_address": "0.0.0.0"` (el servidor
  acepta la configuración; hay que validarla en WAN con dos clientes en redes distintas).
- `public_address`: IP pública que se anuncia en las `StationURL` del servidor NEX.
- Firewall:

```text
TCP 8080            servidor NEX/WebSocket y API de cuentas del juego
UDP 10025,10125     NAT check NNCS (en las dos IPs de nncs_ips)
UDP 33334,33335     sinkholes/probes NNCS
UDP 27016           relay heredado del prototipo de rollback separado (opcional; RED no lo usa)
TCP 8081            panel web (sólo si se expone; preferible SSH/Cloudflare Access)
UDP P2P             tráfico de combate directo entre jugadores (NAT traversal)
```

Puedes validar la configuración y ver los puertos sin arrancar el servidor:

```bash
private/venv/bin/python tools/p4au_dedicated_server.py --config private/p4au/dedicated_server.json --check-config
private/venv/bin/python tools/p4au_dedicated_server.py --print-firewall
```

Opciones útiles:

```bash
private/venv/bin/python tools/p4au_dedicated_server.py \
  --config private/p4au/dedicated_server.json \
  --nex-port 8080 \
  --public-address 203.0.113.10 \
  --admin-bind 127.0.0.1 \
  --admin-port 8081 \
  --require-accounts
```

`--no-admin` arranca sólo el backend NEX sin interfaz. `--db/--database`, `--datastore-dir`, `--nex-port`,
`--public-address`, `--log` y `--admin-bind`/`--admin-port` sobreescriben el JSON para esa ejecución.

### Instalación con script / systemd

```bash
# Prepara venv (si falta), dependencias, directorios y configuración inicial
bash tools/install_dedicated_server.sh --root /opt/P4AU

# Instala y arranca el servicio systemd (requiere root)
sudo bash tools/install_dedicated_server.sh --systemd --root /opt/P4AU
```

La unidad de ejemplo está en `tools/p4au-dedicated.service`. El script no copia datos del juego ni `private/`
a ningún otro sitio: solo prepara el entorno y los directorios de datos del servidor.

### Docker / Compose

Hay un `Dockerfile` en `tools/Dockerfile.dedicated` (instala las dependencias de `tools/requirements-dedicated.txt`)
y un ejemplo de Compose en `tools/docker-compose.yml`. Se usa `network_mode: host` porque el servidor necesita
escuchar en dos IPs públicas y puertos UDP; el volumen `/data` guarda el JSON/SQLite/DataStore/log.

```bash
docker compose -f tools/docker-compose.yml up -d --build
```

## Cuentas, identidad y persistencia

Antes el PID/NEX account id se derivaba solo de `NX_USER` (primer usuario = `0x1234ABCD5678EF90`). Ahora se puede
usar una cuenta persistente del servidor:

- El launcher (o `tools/p4au_account.py`) llama a `POST /api/account/register` o `/api/account/login`.
- El servidor crea una cuenta con un **PID genérico aleatorio de 62 bits** (`0x4000000000000000 | 62 bits`,
  persistido en SQLite) y devuelve un token de sesión; nunca usa el PID fijo integrado del juego.
- El launcher exporta `NX_NEX_PID` al lanzar el juego (PID de la cuenta si hay sesión, o el `local_pid` genérico
  aleatorio de la instalación; nunca el PID integrado). El runtime (`svc_account.cpp`) usa ese valor como NEX
  account id; si se lanza sin launcher, genera/persiste también un PID genérico en `<data root>/local_pid`.
- `require_accounts: true` hace que la autenticación NEX exija una cuenta registrada **y un token de sesión válido**:
  sin token o con token caducado/incorrecto la autenticación se rechaza.
- Los tokens de cuenta (`POST /api/account/login` -> `token`) se guardan hasheados y se usan en
  `GET /api/account/me` / `POST /api/account/logout`. Los launchers PC y Android guardan el token de sesión y, si se
  activa la opción local de recordar, también usuario y contraseña en el dispositivo (para auto-login)
  y exportan `NX_NEX_TOKEN`; `hle_net.cpp` entrega ese valor en `LoadNetworkServiceAccountIdTokenCache`, el juego lo
  pone en `AuthenticationInfo.token` y el servidor verifica que corresponde al PID de la cuenta antes de emitir el
  ticket Kerberos. Un token inválido o caducado se rechaza (`AUTH rejected invalid/expired token`).

Endpoints públicos de cuenta en el puerto NEX (HTTP):

```http
POST /api/account/register  {"username":"...","password":"...","nickname":"..."}
POST /api/account/login     {"username":"...","password":"..."}
GET  /api/account/me        Authorization: Bearer <token>
POST /api/account/logout    Authorization: Bearer <token>
GET  /api/health
GET  /api/community
GET  /api/metrics
```

Las contraseñas de cuenta usan PBKDF2-HMAC-SHA256 con salt; los tokens de sesión se guardan como SHA-256.

### SQLite (`tools/p4au_store.py`)

Tablas: `accounts`, `account_sessions`, `bans`, `datastore`, `ranking_common`, `ranking_scores`,
`referee_rounds`, `referee_stats`, `admin_audit`. El DataStore antiguo (`meta.json` + `*.bin`) se migra
automáticamente la primera vez que se abre la base de datos. Los baneos, rankings y stats de referee sobreviven a
reinicios; las salas y conexiones activas son en memoria.

## Qué permite hacer la interfaz

- **Resumen**: jugadores online, salas, DataStore, uptime, MOTD, listeners, IPs NNCS/puertos UDP, contadores RMC y
  lista de métodos RMC sin manejar (para detectar protocolo que el juego pida y aún no esté implementado).
- **Jugadores**: PID, nombre de cuenta, RVCID, peer TCP, endpoint NAT observado, `natm`/`natf`, tiempo conectado,
  salas y acciones **expulsar / banear / desbanear** con motivo y duración opcional.
- **Salas**: GID, nombre decodificado, descripción, host/owner, participantes con estado online, modo/atributos y
  acciones para **expulsar un participante** o **cerrar la sala**.
- **Cuentas**: lista de cuentas con PID/usuario/nickname/online, creación, cambio de clave y borrado.
- **Rankings**: puntuaciones Ranking2, estadísticas de MatchmakeReferee (victorias/derrotas/empates/rating) y
  últimas rondas/partidas persistidas.
- **DataStore**: objetos persistidos en SQLite, tamaño, propietario, metadatos y borrado, con cuotas configurables.
- **Auditoría**: registro persistente de acciones administrativas y eventos de cuenta/sesión.
- **Registros**: visor del log con filtro y autoactualización.
- **Configuración**: nombre, MOTD, límites de jugadores/salas, cuotas de DataStore, conexiones por IP,
  `allow_new_rooms`, `require_accounts` y cambio/eliminación de contraseña admin (guardada como hash PBKDF2).
- **Comunidad**: vista pública (`/api/community`) y página pública `/status` con MOTD/contadores/salas abiertas.
- **Métricas**: `/api/metrics` en formato Prometheus (jugadores, salas, DataStore, RMC, auth, referee, cuentas,
  baneos y contadores de RMC sin manejar).

Las claves de red/archivos (`public_address`, `nex_port`, `nncs_ips`, `udp_dummy_ip`, `datastore_dir`,
`database_file`, `log_file`, `admin_bind`, `admin_port`) se editan en el JSON y requieren reiniciar.

### Protección del panel

- Por defecto escucha en `127.0.0.1:8081` (sólo local).
- La contraseña admin se guarda como `admin_password_hash` PBKDF2 (las configuraciones antiguas con
  `admin_password` en claro siguen funcionando y se migran al cambiar la contraseña). La API administrativa pide
  HTTP Basic (`admin:<contraseña>`); hay límite de intentos fallidos y cabeceras de seguridad/origen.
- No expongas el panel a Internet sin contraseña. Para administración remota se recomienda
  `admin_bind=127.0.0.1` + túnel SSH, o un túnel de Cloudflare con Cloudflare Access.
- `/`, `/status`, `/api/community`, `/api/health` son públicos; el resto de `/api/*` requiere auth si hay
  contraseña configurada.

## Configuración (`private/p4au/dedicated_server.json`)

```json
{
  "server_name": "P4AU Community Server",
  "motd": "Bienvenido al servidor privado de la comunidad.",
  "public_address": "127.0.0.1",
  "nex_port": 8080,
  "nncs_ips": ["127.0.0.1", "127.0.0.2"],
  "udp_dummy_ip": "127.0.0.1",
  "datastore_dir": "private/p4au/online_datastore",
  "database_file": "private/p4au/dedicated.db",
  "log_file": "private/p4au/dedicated_server.log",
  "max_players": 100,
  "max_rooms": 100,
  "allow_new_rooms": true,
  "require_accounts": false,
  "max_datastore_object_bytes": 16777216,
  "max_datastore_objects": 2000,
  "max_connections_per_ip": 32,
  "banned_pids": [],
  "nat_endpoints": {},
  "probe_station_public": false,
  "admin_bind": "127.0.0.1",
  "admin_port": 8081,
  "admin_password": "",
  "admin_password_hash": ""
}
```

Notas:

- Si editas el JSON como `root`, deja luego el archivo propiedad del usuario del servicio (`sudo chown p4au:p4au .../dedicated_server.json`). El servidor nunca sobrescribe un JSON ilegible o inválido con los valores por defecto: falla indicando el error para no perder la configuración.
- `public_address` es la IP anunciada en las `StationURL`; en un VPS será su IP pública.
- `nncs_ips` acepta dos IPs distintas (recomendado). Con una sola IPv4 pública se puede repetir la IP en ambos
  valores siempre que `udp_bind_address` sea `"0.0.0.0"`; el modo de una IP está pensado para VPS de un solo IPv4
  y debe probarse entre dos redes reales.
- `udp_bind_address` vacío significa escuchar en cada IP de `nncs_ips`; `"0.0.0.0"` escucha en todas las
  interfaces y habilita el modo de una sola IP.
- `require_accounts` exige que el PID del juego corresponda a una cuenta SQLite registrada.
- `banned_pids` en config se mantiene por compatibilidad y se sincroniza con la tabla `bans`; los baneos nuevos
  llevan motivo/expiración en SQLite.
- `nat_endpoints` (`{"<pid>": "ip:puerto"}`) fuerza el endpoint externo de un PID; `probe_station_public=true`
  anuncia ese endpoint público también en las estaciones de los probes NAT. Son opciones de prueba por túnel
  (`adb reverse` TCP + puente UDP↔TCP) cuando dos clientes no comparten LAN; en LAN/WAN normal se dejan vacío/false.
- Los clientes entran con `NX_NET_DNS`; en local por ejemplo:
  `nncs1-%.n.n.srv.nintendo.net=127.0.0.1:10025,nncs2-%.n.n.srv.nintendo.net=127.0.0.2:10025,*=127.0.0.1:8080`.

## RMC implementados y límites

Implementado y probado: WebSocket/PRUDPLite/RMC, autenticación Kerberos/ticket, Secure Connection con **RVCID
único**, MatchmakeExtension (`0x6D`), MatchMaking (`0x15`), MatchMakingExt (`0x32`), Ranking2 (`0x7A`: PutScore,
GetCommonData, PutCommonData, DeleteCommonData, GetRanking, GetRankingByPrincipalId, GetCategorySetting,
GetRankingChart(s), GetEstimateScoreRank), MatchmakeReferee (`0x78`: rondas, participantes, resultados, stats),
DataStore + HTTP con cuotas, NNCS/NAT check/NAT Traversal, notificaciones al cliente y Friends V2 (`0x66`) sobre el
grafo persistente de amigos: `UpdateAndGetAllInformation` devuelve amigos aceptados y solicitudes enviadas/recibidas
reales, y se implementan `AddFriend` (PID o nombre de cuenta), `RemoveFriend`, aceptar/cancelar/rechazar solicitudes,
presencia/comentario/preferencia y blacklist. Los métodos RMC no reconocidos se cuentan en el panel y en `/api/metrics`
para saber qué añadir.

## ¿Página web + Cloudflare como base del online?

Separando dos cosas:

1. **Web comunitaria / panel / estado / descargas**: sí, es muy viable. Una landing en Cloudflare
   Pages (o un VPS con Nginx) y el panel de este servidor detrás de `cloudflared` + Cloudflare
   Access funciona bien para administrar, mostrar estado (`/status`) y publicar anuncios. `/api/community` y
   `/api/health` se pueden exponer públicamente sin problema.
2. **El tráfico del juego (`nn::nex`) como tal**: Cloudflare Tunnel **no sustituye** al servidor de
   juego por sí solo:
   - La parte de control (HTTP/WebSocket NEX) podría ir por Cloudflare, pero este runtime habla
     **HTTP/WebSocket en claro** mediante `svc_ssl` (TLS falso). Cloudflare termina TLS en su edge;
     habría que implementar TLS real en `svc_ssl`/cliente (OpenSSL/mbedTLS o similar) para que la
     conexión funcione a través del proxy.
   - El NAT check (UDP `10025/10125/33334/33335`) y el NAT traversal P2P son **UDP**. Cloudflare
     Tunnel no reenvía UDP en planes normales; Spectrum (UDP/TCP arbitrario) es de pago/enterprise.
     El juego necesita además dos IPs NNCS distintas y conectividad UDP directa entre jugadores.
   - Por tanto, la arquitectura recomendable es: **VPS Linux con IP pública (idealmente dos IPs)
     ejecutando este servidor dedicado** para NEX/UDP, y Cloudflare sólo para la web/panel/DNS/Access.

## Limitaciones actuales / pendiente

- **TLS real pendiente** en el tráfico del juego (servidor NEX HTTP/WebSocket en claro con `svc_ssl` TLS falso).
  No debe asumirse confidencialidad del canal de control en Internet sin añadir TLS/Otra capa extremo a extremo.
- **Token de cuenta**: implementado en runtime + servidor (`NX_NEX_TOKEN` → token cache de cuenta →
  `AuthenticationInfo.token` → verificación contra `account_sessions` y PID). Los launchers PC y Android permiten
  registrar/iniciar/cerrar sesión; el teléfono guarda el token en SharedPreferences y lo exporta al juego.
- **NAT simétrico/CGNAT**: el NAT traversal es el del juego (P2P directo). Si dos redes no consiguen abrir el P2P,
  el combate fallará. El panel muestra `natm`/`natf` y el launcher puede probar NNCS para diagnosticar.
- **Cobertura RMC**: Ranking2/Referee/DataStore/Matchmake y Friends V2 (grafo de amigos/solicitudes) están
  implementados; torneos u otras llamadas que el juego haga según su versión pueden quedar como RMC sin manejar
  (visibles en el panel/métricas). Los comentarios, preferencia, presencia y blacklist de Friends V2 son efímeros
  (en memoria del servidor); el grafo de amigos y las solicitudes sí persisten en SQLite.
- Las IPs NNCS de ejemplo son loopback; para WAN hay que configurar la IP pública real (dos IPs o una repetida
  con `udp_bind_address: "0.0.0.0"`) y probar entre dos redes distintas.
- `private/` (datos derivados del dump, saves de prueba, DataStore) no debe publicarse.

## Pruebas

```bash
# Tests Python del store y handlers RMC (Ranking2/MatchmakeReferee)
private/venv/bin/python -m unittest tests/test_p4au_online.py -v

# Compilación y tests C++ del runtime
ninja -C private/p4au/build -j8
ctest --test-dir private/p4au/build --output-on-failure

# Comprobación de dependencias del launcher Python
python3 games/p4au/launcher/launcher.py --check
```
