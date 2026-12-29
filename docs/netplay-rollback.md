# Rollback netplay (beta, Linux/PC)

Modo de netplay **opt-in** con rollback real sobre el motor determinista de P4AU, pensado para jugar 1 contra 1 en
local o a través del relay UDP del servidor privado. Convive con el online RED/nn::nex (no lo sustituye ni se mete en
sus partidas): se activa solo al lanzar el juego con las variables `NX_NET_*` (o desde el launcher).

> Estado: **beta Linux/PC**. En combate el audio se silencia (los hilos de audio se aparcan para poder rebobinar; en
> menús suenan normal). Android/Windows conservan el build con un modo lockstep sin rollback. No hay espectadores,
> reconexión ni integración todavía con el matchmaking RED.

## Cómo juega la gente

1. En el servidor privado, el servidor dedicado (`tools/p4au_dedicated_server.py`) abre también el **relay UDP**
   (por defecto `0.0.0.0:27016`, `relay_enabled: true`). Permite `UDP 27016` en el firewall/VPS.
2. Cada jugador abre el launcher (`launcher.sh` o `launcher_gui.sh`) → pestaña **Online** → tarjeta **Rollback
   netplay (beta)**:
   - **Relay rollback**: `IP_DEL_SERVIDOR:27016` (por defecto se deriva del servidor NEX guardado).
   - **Sala**: el mismo nombre en ambos jugadores (p. ej. `sala1`).
   - **Mando local**: `teclado J1 / mando 1` (por defecto) o `mando 2 / teclado P2` si en el mismo PC juegas con el
     segundo mando.
   - Un jugador pulsa **Crear sala (host)** y el otro **Unirse (cliente)**.
3. Ambos arrancan P4AU en modo determinista. **Los menús los navega el host** (el cliente ve los mismos menús); el
   host entra a Versus / combate local, se eligen personajes y el combate se juega con rollback. En el terminal
   también está la opción «Rollback netplay (host/cliente) [beta]».

Usad **perfiles locales distintos** (usuarios del launcher) en dos PCs, o el mismo perfil si os da igual el guardado;
si los guardados (`user/save*`) difieren, el log avisa (`netplay: AVISO: los guardados difieren...`) porque los menús
podrían no coincidir. Cada peer verifica al empezar el hash de su guardado.

### Variables de entorno (arranque directo)

| Variable | Quién | Qué es |
| --- | --- | --- |
| `NX_NET_RELAY=ip:puerto` | ambos | relay (empareja por sala; también sirve el relay C++ `tools/netplay_relay` para pruebas) |
| `NX_NET_ROOM=nombre` | ambos | sala (por defecto `default`; en el launcher `sala1`) |
| `NX_NET_HOST=1` | host | rol host |
| `NX_NET_JOIN=1` | cliente | rol cliente (con relay basta `1`; el destino es `NX_NET_RELAY`) |
| `NX_NET_LOCAL_PAD=0\|1` | ambos | pad local: 0 = teclado J1/mando 1, 1 = mando 2/teclado P2 |
| `NX_NET_VERBOSE=1` | ambos | log de diagnóstico de netplay (rollbacks, frames de menú, RTT) |
| `NX_RB_LOG=1` | ambos | log del motor de rollback (snapshots, overflow, inicio/parada) |
| `NX_PING_OVERLAY=0` | ambos | oculta el HUD de ping + rollback en combate (por defecto se muestra) |

Sin relay también funciona P2P directo: host con `NX_NET_HOST=1 NX_NET_PORT=27015` y cliente con
`NX_NET_JOIN=IP_DEL_HOST:27015` (el cliente usa `NX_NET_PORT` si no se pone otro puerto).

## Servidor: relay incluido en el dedicado

`tools/p4au_dedicated_server.py` lleva integrado el relay en un hilo (`NetplayRelay`), con el mismo protocolo
(`runtime/src/netplay/relay_proto.h`): `REG_HOST`/`REG_JOIN` emparejan por sala, `LIST_ROOMS` lista salas (para el
lobby/consultas) y el tráfico de juego se reenvía sin interpretarlo. Opciones en `private/p4au/dedicated_server.json`:

```json
{
  "relay_enabled": true,
  "relay_bind": "0.0.0.0",
  "relay_port": 27016,
  "relay_latency_ms": 0,
  "relay_jitter_ms": 0
}
```

`relay_latency_ms`/`relay_jitter_ms` déjalos a 0 en el servidor real (sirven para probar jitter en local). El relay
está disponible también como binario independiente (`ninja -C private/p4au/build netplay_relay` o build del juego):

```bash
private/p4au/build/netplay_relay --bind 0.0.0.0 --port 27016
```

`--print-firewall` del dedicado ya lista `UDP 27016`; añádelo a las reglas del VPS/Docker. El estado del relay
(habilitado, puerto, dirección) aparece en `/api/overview` (bloque `server.relay`) y `/api/community`
(`relay_address`).

## Qué hace por dentro

- **Determinismo** (`runtime/src/netplay/determinism.cpp`): reloj virtual del hilo principal (1/60 s por frame),
  `GenerateRandomBytes`, reloj de calendario fijo, sincronización de hilos loaders y semilla compartida en el
  handshake. Los menús usan lockstep con delay de 4 frames.
- **Rollback** (`runtime/src/netplay/rewind.cpp`): en combate se activa el tracking al detectar ambos personajes
  (`battle_running()`); cada frame se guarda un snapshot de CPU/pila/contexto y un log de pre-imágenes de las páginas
  invitadas protegidas con `mprotect` + SIGSEGV (hasta 12 frames de ventana, el tope del juego de PC). Si llega un
  input remoto distinto del predicho (hold-last), se restaura el snapshot objetivo, se rebobina memoria/contadores y
  se re-simula sin dibujar hasta el frame actual con `setcontext` sobre pila alternativa. El rango de pila capturado
  excluye TLS/TCB (`plat::thread_stack_top`). Si una página supera el límite del log se resetea la ventana de forma
  segura.
- **Inputs** (`runtime/src/netplay/netplay.cpp` + `hle_hid.cpp`): cada `InputMsg` repite los últimos 8 frames de
  entradas para cubrir pérdidas/jitter; en combate se predice el input remoto y al llegar el real se reconcilia.
  `max_lead=12` deja que el juego se adelante hasta 12 frames al último input remoto recibido (el máximo del overlay
  de PC para evitar lag injugable); por encima espera al rival.
- **Desync**: cada peer envía un hash del estado de combate (`games/p4au/game.cpp::battle_state`, offsets de
  update 1.0.2) con 16 frames de retraso (> ventana de rollback); si difiere se registra `DESYNC`.
- **Audio en combate**: los hilos de audio (render, sonido, PopNotification) se aparcan al empezar el combate para
  que no escriban memoria mientras se rebobina; para que el gestor de sonido del juego siga reciclando sus voces,
  el hilo principal ejecuta una iteración de su bucle (`main+0x3877c`) por frame. Al terminar el combate (30 frames
  sin ambos personajes) se detiene el tracking, se desprotege la memoria y se reanuda el audio; al empezar otro
  combate se vuelve a activar.
- **Fin de sesión**: 5 s sin paquetes o un `Disconnect` cierran la sesión (`netplay: session over (...)`), se
  desinstala el proveedor de inputs y el juego sigue en local.
- **HUD de ping + rollback** (`runtime/src/nvn/nvn_present.cpp` + `tools/shaders/present/overlay.glsl`): al estilo
  del overlay del parche de rollback de PC/PS4, solo durante los combates online de rollback (no en menús, salas ni
  offline; `netplay::in_battle()`), se dibuja abajo en el centro de la imagen un texto azul pequeño
  `PING NNMS ROLLBACK NF` (`--MS` mientras llega el primer PONG), con sombra suave y anclado al cuadro de imagen
  (`p.box`). El ping es el RTT de `nx::netplay::rtt_ns()`; el rollback son los frames pendientes de input remoto
  (`netplay::rollback_frames()`, de 0 con conexión perfecta hasta el máximo de 12 de PC). Lo pinta el present pass
  de Vulkan (el mismo del HUD táctil y del contador de FPS): en escritorio el pass se activa solo al iniciar la
  sesión y el HUD se oculta con `NX_PING_OVERLAY=0`. En combate no se presenta durante los frames rebobinados
  (re-simulación rápida).

## Diagnóstico

- El log del juego (`private/p4au/nx.log`) muestra `netplay: frame N rollbacks R hashes_ok H desync D rtt X ms`,
  `rb: tracking started/stopped`, `rb: OVERFLOW ... rolling window reset`, `audio: parked/resumed`.
- Con `NX_NET_VERBOSE=1` se ve cada rollback y cada frame de menú; con `NX_RB_LOG=1` el detalle de snapshots.
- **F1** (Linux/Windows) muestra la misma latencia de la sesión rollback (o la del canal OST en RED) y la copia al
  diagnóstico; el HUD de ping + rollback en pantalla se puede ocultar con `NX_PING_OVERLAY=0`.
- Pruebas locales de dos instancias: `private/p4au/det_runs/run_net_pair.sh` (scripts privados de la máquina de
  desarrollo; no forman parte del producto).
