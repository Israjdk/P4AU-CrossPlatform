# Rollback netcode integrado en RED (nn::nex)

El rollback de P4AU funciona **dentro de las partidas online RED del propio juego**, en Linux/PC y Android:
no hay una sesión aparte ni que configurar un relay o una sala en el launcher. El servidor privado NEX sigue
haciendo login, salas, matchmaking, NAT, transición y resultados; en el combate, cada cliente intercambia sus
inputs por UDP P2P con el rival y el runtime añade predicción + rebobinado sobre ese intercambio.

> Estado: **pruebas de estabilidad (v1.3.4)**. Linux/PC y Android reciben el rollback integrado. En combate el
> audio se aparca mientras el motor rebobina (en menús y fuera del combate suena normal). **El rollback sigue siendo
> muy inestable y poco probado; no se recomienda forzar su uso** (solo pruebas con `NX_RED_ROLLBACK=1`). Windows
> queda pausado principalmente por la investigación del bajo rendimiento; su código sigue en el repositorio pero no
> se publica paquete en esta versión. No hay espectadores, reconexión ni sincronización de resultados más allá de la
> que ya hace el servidor NEX.

## Uso

1. Ambos jugadores usan la misma versión (v1.3.4 o superior) y entran al online RED con normalidad desde el
   launcher (`Jugar` → menú RED del juego).
2. Lobby, matchmaking, selección y transición los gestiona el servidor NEX privado como siempre.
3. El rollback integrado está **desactivado por ahora** en los launchers (Linux/PC y Android fuerzan
   `NX_RED_ROLLBACK=0`); los combates usan la conexión normal del juego. Para pruebas de desarrollo se puede lanzar
   el binario directamente con `NX_RED_ROLLBACK=1`, y al empezar el combate el runtime detecta los paquetes de
   inputs del juego y activa el rollback.
   En la parte inferior central de la imagen aparece el HUD azul `PING NNMS ROLLBACK NF`, solo durante los combates
   online RED:
   - `NN` = RTT medido con el canal de ping del OST (ms; `--MS` mientras llega la primera medida).
   - `NF` = frames de rollback pendientes (0 con conexión perfecta, hasta 12).
4. El HUD se oculta con `NX_PING_OVERLAY=0`. **F1** (Linux/Windows) muestra la latencia de la sesión RED en el panel
   de diagnóstico; en Linux incluye además **CONFIGURAR TECLADO** y **CONFIGURAR MACROS** para editar `keymap.txt`
   y `macros.txt`.

No hace falta abrir ni configurar `UDP 27016`: el relay del rollback separado era un prototipo y ya no se usa
desde el launcher (las variables antiguas `NX_NET_*` se limpian al lanzar el juego). El servidor dedicado conserva
el relay como opción heredada, pero RED no lo necesita.

## Cómo funciona por dentro

- **Observación del protocolo RED** (`runtime/src/hle_net.cpp` → `runtime/src/netplay/red.{h,cpp}`):
  - El juego envía cada frame un datagrama UDP P2P de 92 bytes (cabecera `ea d0 01 00`, tipo `0x23` en el
    offset 34) con los últimos 20 inputs del emisor (u16, el más reciente primero).
  - `hle_net.cpp` pasa cada datagrama UDP del juego a `nx::red::on_datagram()`, que mantiene en el host un mapa
    `frame → input real` del jugador remoto y el `side` local. El protocolo nativo no se modifica.
  - Los offsets del update 1.0.2 son fijos en el binario de `main` en todas las plataformas: `netmgr =
    main+0x12a7710`, slot en `+0x18394`, cursor de lectura compartido en `+0x1839c`, contadores de historial por
    jugador en `+0x18384`, y ring de historial de 9000 entradas u16 por jugador en `+0x6a44 + slot*0x8ca0 +
    player*0x4650`. El juego consume el input del ring en el cursor cada frame y lo copia a `battle_ctx`.
- **Predicción e inyección** (`red.cpp`): en cada boundary de present, con combate RED activo, se rellenan los slots
  del ring del jugador remoto para el frame actual y 12 de lookahead con el input real si ya llegó; si no, se usa
  la predicción **hold-last** (último input confirmado, o neutral al principio). Se registra qué valor vio la
  simulación en cada frame (`present_of`).
- **Reconciliación y rollback** (`rewind.cpp`): el motor existente guarda por frame snapshot de CPU/pila/contexto
  y un log de pre-imágenes por página invitada protegida (`mprotect(PROT_READ)` + SIGSEGV, ventana de 12 frames).
  Cuando un input real llega tarde y difiere de lo predicho para un frame ya simulado, `red.cpp` pide
  `rollback::request_rollback(present_of[frame], frame_actual)`: se restaura el snapshot, se re-simula sin
  dibujar hasta el frame actual y los hooks de boundary/resume reaplican los inputs reales (los mapas del host no
  se rebobinan). Si el input llega cuando su snapshot ya está fuera de la ventana, se registra y se sigue.
- **Determinismo**: al armar el combate RED se llama `det::start_session(0)` (reloj virtual del hilo principal,
  `GenerateRandomBytes`, calendario y barreras de loaders). En Android NCE `g_counter_svc = true` hace que las
  lecturas de contador del juego pasen por `system_tick()` y respeten el reloj virtual durante el replay.
- **Android**: `rewind.cpp` usa contexto ARM64 propio (`nx_ctx_save`/`nx_ctx_restore`/`nx_call_on_stack`, ya que
  bionic no tiene `getcontext`/`setcontext`/`makecontext`), pila alternativa y `thread_stack_top()` con ancla
  TLS/TCB para excluir TLS de la pila capturada; el crash handler de Android llama a
  `nx::rollback::fault_handler()` antes de write_watch.
- **Audio**: al arrancar tracking se aparcan los hilos de audio para que no escriban memoria durante el rebobinado
  y el hilo principal ejecuta una iteración del bucle de sonido por frame (`audio_rollback_tick`) para reciclar
  voces; en combate el audio queda silencioso mientras el tracking está activo y se reanuda al terminar.
- **HUD** (`runtime/src/nvn/nvn_present.cpp`): usa `nx::red::active()/in_battle()` para mostrarse solo en combate
  RED, `nx::red::rtt_ns()` (ping del side-channel OST) y `nx::red::rollback_frames()` (0..12). El present pass de
  Vulkan pinta el texto azul pequeño abajo-centro con sombra, sin caja.

## Variables y diagnóstico

| Variable | Uso |
| --- | --- |
| `NX_PING_OVERLAY=0` | oculta el HUD `PING NNMS ROLLBACK NF` |
| `NX_RED_VERBOSE=1` | log de diagnóstico RED: armado/desarmado, `rc`, contadores, predicciones, conflictos y rollbacks |
| `NX_RB_LOG=1` | detalle del motor rewind (snapshots, overflow, replay) |
| `NX_RED_TEST_LATENCY=N` | solo pruebas: retrasa N frames la publicación de inputs remotos al host para forzar rollbacks en loopback (por defecto 0) |
| `NX_RED_HASH_EVERY=N` | solo diagnóstico: registra `red: state ...` cada N frames de input y `red: replay state ...` tras cada replay, para comparar el estado de ambos pares en los logs |

El log del juego muestra líneas `red: rollback armed ...`, `red: present ... rc ... real_max ... pending ...
rollbacks ...`, `red: rollback #N ...` y `red: rollback disarmed ...`. Con `NX_RB_LOG=1` aparecen las líneas
`rb: ...` del motor.

## Límites conocidos

- El rollback cubre el intercambio de inputs del combate P2P de RED; no cambia lobby, matchmaking, NAT ni la
  gestión de resultados de NEX.
- La predicción es hold-last; no hay predicción de botones ni ajuste de delay.
- En combate el audio queda silencioso mientras el tracking está activo.
- Sin espectadores ni reconexión.
- Windows no tiene paquete publicado en v1.3.4 (pausado por la investigación del mal rendimiento); Linux y Android
  son las plataformas de prueba actuales.
- Las pruebas locales automáticas usan dos instancias en loopback (`private/run_red_callers.sh` en la máquina de
  desarrollo, fuera del producto); las pruebas entre dos redes reales requieren dos máquinas/redes.
