# Persona 4 Arena Ultimax — port nativo multiplataforma (Linux, Windows y Android)

Port fan no oficial de Persona 4 Arena Ultimax (Nintendo Switch) que funciona de forma nativa en
**Linux**, **Windows** y **Android**, con el mismo runtime, launcher y online privado en las tres plataformas.
**No es un emulador**: el código AArch64 del juego se recompila estáticamente a C++ en Linux/Windows o se ejecuta
nativamente con NCE en Android, y el runtime compartido **SwitchGamesRecomp** reimplementa los servicios de Switch,
audio, entrada, películas y **NVN sobre Vulkan**.

Solo necesitas tu propia copia de Persona 4 Arena Ultimax (Nintendo Switch), la actualización **1.0.2** y tus claves
(`prod.keys` / `title.keys`).

Persona 4 Arena Ultimax es © ATLUS / © SEGA, desarrollado por Arc System Works. Proyecto fan no oficial, sin
afiliación ni respaldo de ATLUS, SEGA, Arc System Works ni Nintendo.

Este proyecto es una continuación independiente del **port Android original de P4AU de
[Brandon04Gonzalez](https://github.com/Brandon04Gonzalez/p4au-android)** (licencia MIT), ampliado con soporte nativo
para Linux y Windows, online privado propio, combate clasificatorio, rankings, usuarios locales, mandos y mejoras de
Android. Se mantienen los créditos y la licencia MIT del proyecto original.

## Plataformas y descargas

| Plataforma | Launcher | Ejecución del juego | Paquete |
| --- | --- | --- | --- |
| **Linux x86-64** | Dashboard web local en Python (Yad/WebKit o navegador) | Código recompilado a C++ (`private/p4au/build/p4au`) | `P4AU-Linux-x64.zip` |
| **Windows x86-64** | WinForms .NET 10 autocontenido (`P4AU-Launcher.exe`) | Código recompilado a C++ (`private\p4au\build\p4au.exe`) | `P4AU-Windows-x64.zip` |
| **Android arm64-v8a** (Android 10+) | Launcher nativo (`Launcher.java`) | NCE: ejecuta el `exefs` original del dump sin recompilar | `P4AU-Android-v1.3.5.apk` |

Los paquetes de esta versión están en **[Releases v1.3.5](https://github.com/Israjdk/P4AU-CrossPlatform/releases/tag/v1.3.5)**:
APK para Android y ZIP para Linux. El ZIP incluye launcher, código fuente, scripts y dependencias privadas de
compilación; la APK incluye runtime, importer y traductor de shaders. **Ningún paquete incluye ROM, claves,
firmware ni datos del juego.** **Windows queda pausado** principalmente por la investigación del bajo rendimiento;
su código sigue en el repositorio y el último paquete disponible es el de la release v1.2.2. Los launchers detectan
automáticamente nuevas releases en GitHub y ofrecen descargar e instalar la actualización desde la propia
aplicación.

## Novedades de v1.3.5

- **OST personalizado — sincronizado con el juego:** el OST se inyecta ahora en el propio decodificador de música
  del juego en lugar de mezclarse aparte, así que respeta el volumen, silenciados, fundidos y paradas del BGM
  original (por ejemplo, el tema de pelea se corta correctamente durante el ataque musical de Rise). También se
  corrigió el volumen para que suene al mismo nivel que antes.
- **Pruebas de texturas de la versión PC (experimental):** se añade `tools/p4au_pc_textures.py`, una herramienta
  para descifrar archivos de texturas FPAC/HIP de la versión PC, convertir sus imágenes al formato de Switch y
  reconstruir el PAC correspondiente para probarlo como mod LayeredFS. Es una base para pruebas; la implementación
  completa de texturas (paquetes, paletas y compatibilidad general) queda para más adelante.
- Mantiene todo lo de v1.3.4/v1.3.3/v1.3.2/v1.3.1/v1.3.0: launchers, Rich Presence Linux, fix de DataStore,
  fix Android de Historia/Entrenamiento, macros de teclado, OST personalizado, online privado y rollback RED opt-in.
- **Linux:** `P4AU-Linux-x64.zip` actualizado a 1.3.5. **Android:** `P4AU-Android-v1.3.5.apk` (`versionCode=30`).
  **Windows** sigue pausado por la investigación del mal rendimiento.

## Novedades de v1.3.4

- **Discord Rich Presence en Linux/PC:** el launcher muestra el estado en Discord mientras juegas:
  - En el menú, en salas, en ranked o peleando online.
  - Contra quién juegas y, en combate, los personajes que se enfrentan (por ejemplo, `Aigis vs Marie`).
  - Modos básicos: **Lluvia de puntos**, **Golden Arena**, **Modo historia**, **Entrenamiento** y **Arcade**.
  - Requiere Discord de escritorio abierto en la misma PC. Para sala/ranked/rival hay que actualizar y reiniciar
    `p4au-dedicated` con el `main` actual (nuevo endpoint `/api/account/presence`).
- **Online — conservación de tarjeta e historial:** el servidor ahora guarda el DataStore de forma transaccional: al
  preparar una subida ya no borra la tarjeta/historial anterior; solo lo reemplaza cuando la subida termina bien, y si
  falla o se corta la conexión conserva la versión anterior. También limpia subidas pendientes abandonadas.
- **Android — bug reportado en Modo historia y Entrenamiento:** el crash reportado ya se supone que está solucionado.
  Se restauró el zero-fill del heap de Android por defecto (`M_BIONIC_ZERO_INIT`), que estaba desactivado y provocaba
  punteros basura en las pantallas de esos modos. El ajuste antiguo queda solo como opt-in con `NX_MALLOC_TUNE=1`.
  Mantiene el retraso de liberación de páginas.
- Mantiene todo lo de v1.3.3/v1.3.2/v1.3.1/v1.3.0: launchers rediseñados, macros de teclado en el menú F1, OST
  personalizado, online base con Friends V2 y rollback RED opt-in (sigue inestable y desactivado por defecto).
- **Linux:** `P4AU-Linux-x64.zip` actualizado a 1.3.4. **Android:** `P4AU-Android-v1.3.4.apk` con el fix.
  **Windows** sigue pausado por la investigación del mal rendimiento.

## Novedades de v1.3.3

- **Rediseño de los launchers de PC y Android:** todo queda un poco más compacto y coherente, con menos scroll y
  accesos más directos a lo importante.
- **Macros de teclado en PC:** el menú **F1** incorpora **CONFIGURAR MACROS** con 8 ranuras para asignar una tecla
  a varios botones a la vez (por ejemplo A+B o B+C). Se guardan en `macros.txt`; al usar una tecla en una macro deja
  de realizar su acción normal.
- **Música personalizada (OST):** se corrigió el reinicio de la pista al recrear el decoder del mismo BGM y el
  corte/fade al cambiar de pista; se mantiene el soporte de 86 huecos personalizados, loop interno de HCA, claves HCA
  de P3R y compartición de la pista con el rival por P2P en online.
- **Online base:** NEX Friends V2 con lista de amigos y solicitudes reales (enviar, aceptar, rechazar, cancelar,
  eliminar, presencia y blacklist persistentes). Requiere actualizar y reiniciar `p4au-dedicated` con el `main`
  actual.
- **Rollback RED (opt-in):** pruebas locales con dos instancias y latencia simulada (3 y 6 frames), múltiples
  rollbacks y rondas, comparación de hashes de estado entre pares y reset por ronda; corregidos el quiesce de hilos y
  el rendimiento del tracking. Aun así, **el rollback sigue siendo muy inestable y poco probado: no se recomienda
  forzar su uso**. Sigue activándose solo con `NX_RED_ROLLBACK=1` y permanece desactivado en los launchers.
- Mantiene todo lo de v1.3.2/v1.3.1/v1.3.0: teclado F1, volumen Android, chat overlay, nube, amigos, vídeo sin
  parpadeo verde, OST personalizado y HUD RED.
- **Linux:** `P4AU-Linux-x64.zip` actualizado a 1.3.3. **Windows** sigue pausado por la investigación del mal
  rendimiento.

## Novedades de v1.3.2

- **Configurar teclado desde el menú F1 (Linux/PC):** vuelve el botón **CONFIGURAR TECLADO** en el panel F1.
  Permite reasignar cada acción (botones, cruceta y sticks) pulsando **CAMBIAR** y luego la nueva tecla; **ESC**
  cancela, **RESTAURAR POR DEFECTO** devuelve el mapa original y los cambios se guardan en `keymap.txt`. La pantalla
  **Ajustes de botones** del juego sigue siendo la nativa original.
- **Android:** las teclas de volumen del sistema (`VOLUME_UP` / `VOLUME_DOWN`) ajustan el volumen multimedia
  (`STREAM_MUSIC`) dentro del juego, también con el overlay del chat abierto.
- Mantiene todo lo de v1.3.1/v1.3.0: chat libre en overlay, guardado en la nube manual/automático, amigos y ranking
  de amigos, rediseño del launcher Android, vídeo Android sin parpadeo verde, OST personalizado y HUD RED de solo
  lectura (`NX_RED_ROLLBACK=1` sigue siendo opt-in).
- **Servidor:** para amigos y nube hace falta actualizar y reiniciar `p4au-dedicated` con el `main` actual.
- **Linux:** `P4AU-Linux-x64.zip` actualizado a 1.3.2. **Windows** sigue pausado por la investigación del mal
  rendimiento.

## Novedades de v1.3.1

- **Android:** las teclas de volumen del sistema (`VOLUME_UP` / `VOLUME_DOWN`) ya ajustan el volumen multimedia
  (`STREAM_MUSIC`) dentro del juego, también con el overlay del chat abierto.
- **Linux:** misma base de v1.3.0, con el launcher actualizado a 1.3.1.
- **Aviso importante:** se agregaron bugs nuevos para trabajarlos más adelante, y además se nos pasó
  el bug del volumen en la primera pasada.
- Windows sigue pausado por la investigación del mal rendimiento.

## Instalación rápida

### Windows (sin instalar dependencias)

El ZIP de Windows es **autocontenido y offline**: no hace falta instalar Python, .NET, CMake, Ninja, Visual Studio
Build Tools ni clang-cl. Solo necesitas un **driver Vulkan** actualizado.

1. Descarga `P4AU-Windows-x64.zip` desde la release y descomprímelo en una carpeta (por ejemplo `C:\P4AU`).
2. Comprueba que la carpeta `dependencias_windows\` está junto a `P4AU-Launcher.exe`:
   - `zig-x86_64-windows-0.14.1.zip` → compilador C++ portable (**Zig**)
   - `cmake-3.31.6-windows-x86_64.zip` y `ninja.exe`
   - `python-3.12.8-amd64.exe` y `wheels-win\`
   - `Vulkan-Headers-1.4.357\` y `opus-1.5.2\`
   - `ffmpeg\` (DLLs y cabeceras para reproducir los vídeos del juego)
   - `spirv_harness.exe` y `nximport.exe` precompilados
3. Ejecuta **`P4AU-Launcher.exe`**.
4. Ve a la pestaña **Instalar**, elige tu ROM base (`.nsp` o `.xci`), la actualización **1.0.2** y `prod.keys`.
5. Pulsa **Instalar (preparar + compilar)**:
   - `setup_windows.ps1` instala Python para el usuario si hace falta (con el instalador incluido), crea el venv
     con las wheels offline y extrae Zig/CMake/Ninja automáticamente.
   - `prepare_pc.ps1` importa la ROM base + la actualización 1.0.2, recompila `main`/`sdk` y traduce los shaders.
   - `build_pc.ps1` compila `private\p4au\build\p4au.exe` con Zig portable.
6. Cuando termine, pulsa **Jugar** en el launcher. El online privado ya viene configurado
   (`189.49.111.202:8080` / NNCS `189.49.111.202:10025`).

> La instalación ocupa solo **~50 MB**: no se duplica la ROM. El launcher pasa `NX_GAME_NSP`, `NX_UPDATE_NSP` y
> `NX_KEYS` al runtime, que lee el `.nsp`/`.xci` base y la actualización 1.0.2 en su sitio. Si tenías una instalación
> anterior con `private\p4au\extract` de ~15 GB, al ejecutar de nuevo **Instalar** se borra automáticamente el volcado
> antiguo y solo quedan los shaders.

> En el primer arranque de la instalación, Zig y CMake se extraen dentro de `dependencias_windows\`; no se descarga
> nada de internet. Si prefieres compilar desde el código fuente sin el ZIP, consulta
> [Compilar en Windows](#compilar-en-windows).

### Linux

1. Descarga `P4AU-Linux-x64.zip`, descomprímelo y ejecuta `./P4AU-Launcher`.
2. Si faltan dependencias del sistema, el launcher ofrece instalarlas con `bash tools/setup_linux.sh --system`.
3. En **Instalar**, selecciona tu ROM base, la actualización **1.0.2** y `prod.keys`; después compila y pulsa **Jugar**.
   El launcher también se actualiza solo desde GitHub: avisa al arrancar si hay una release nueva y tiene un botón
   **Buscar actualización** en la barra lateral (conserva `private/p4au/`).

### Android

1. Instala `P4AU-Android-v1.3.5.apk` (Android 10 o superior, arm64-v8a) y concede acceso a archivos.
2. En el launcher, importa tu `.nsp`/`.xci` base, la actualización **1.0.2** y `prod.keys`, o coloca tu dump en
   `Almacenamiento interno/Persona 4 Arena Ultimax`.
3. Configura tu usuario local y pulsa **Jugar**. Si usas mando Bluetooth/USB, los controles táctiles se ocultan
   automáticamente y los iconos/botones del HUD se adaptan al mando conectado (Xbox, PlayStation o Nintendo Switch
   por defecto); también puedes forzar el layout en el launcher.
4. El launcher avisa al abrirse cuando hay una release nueva en GitHub y la descarga e instala desde la propia app
   (o usa **Buscar actualización** en Sistema). Para instalar APKs de actualización, permite «Instalar aplicaciones
   desconocidas» para P4AU cuando Android lo pida.

## Comunidad

### YouTube

En el canal **P4AU CrossPlatform** se publican las **novedades y actualizaciones** del proyecto, **cómo funciona**
(Linux, Windows, Android, online privado y compilación) y **tutoriales** paso a paso de instalación, uso y compilación:

**https://www.youtube.com/@P4AUCROSSPLATFORM**

### Discord

¿Dudas, partidas, pruebas, avisos o soporte? Entra al **Discord del proyecto**:

**https://discord.gg/W3YZJttT**

## Estado

- **Linux:** 60 fps, launcher gráfico en Python (sin compilar), instalación guiada desde ROM + `prod.keys`,
  recompilación desde la interfaz, teclado, **mandos SDL3 (hasta 2)** y el online privado del juego (menú RED /
  `nn::nex`) contra el servidor comunitario.
- **Windows:** launcher nativo en C# WinForms (.NET 10, un solo `.exe` autocontenido) con las mismas secciones
  (Jugar, Online, Cuenta, Instalar, Compilar) y scripts PowerShell para preparar herramientas y compilar el juego
  (`setup_windows.ps1`, `prepare_pc.ps1`, `build_pc.ps1`). El ZIP incluye un toolchain portable (**Zig + CMake +
  Ninja**, sin Visual Studio) en `dependencias_windows\`. Soporta teclado y **XInput (hasta 2 mandos)**. El
  launcher se ha probado bajo Wine/GE-Proton 11-16.
- **Android:** launcher nativo con importación desde `.nsp`/`.xci` + `prod.keys`, cuentas del servidor, usuarios
  locales, PID genérico, modo rendimiento (`NX_SCENE_SCALE`, 50 % por defecto), resoluciones 480p–1080p, controles
  táctiles con 4 estilos (CRT Midnight, Tinta Sumi-e, Glitch TV y Clásico), editor de piezas/macros, joystick fijo y
  **mandos Bluetooth/USB (hasta 2)**; el HUD del juego cambia solo a iconos Xbox/PlayStation o Nintendo Switch por
  defecto.
- **Online / servidor:** NEX + NNCS/NAT traversal + combate P2P + panel web y SQLite funcionando. Incluye salas,
  combate clasificatorio (emparejamiento, PSR/grado/EXP y ranking), clasificación, mensajes rápidos/chat de sala y
  cuentas. Rankings de Lluvia de puntos (categorías 43–47), tiempo (48–52) y Golden Arena definitiva (53, importada del
  D-Code por DataStore); modos Global/Alrededor/Amigos y estimación de puesto. El despliegue WAN está preparado para
  VPS Linux. Pendiente: TLS real en el canal de control del juego y validar conectividad P2P/NNCS entre dos redes reales.
- **Actualización 1.0.2 e idiomas:** los launchers exigen ROM base + update 1.0.2 y ambos se aplican en sitio; el
  idioma se puede elegir con `NX_LANGUAGE` en las tres plataformas (EFIGS completo; el resto cae a inglés en la ROM US).
- **Auto-actualización:** los launchers de Linux, Windows y Android consultan la última release de
  `Israjdk/P4AU-CrossPlatform`, comparan la versión y descargan su paquete (zip o APK) para actualizar la app sin
  tocar ROM, claves, partidas ni configuración de `private/p4au/`.
- **Cuentas:** registro/login con contraseña (PBKDF2), token de sesión validado contra SQLite y PID genérico aleatorio
  de 62 bits. `require_accounts` puede activarse para exigir cuenta y token válidos. **Guardado en la nube:** con la
  sesión iniciada, los launchers de Linux, Windows y Android suben/bajan automáticamente el progreso (carpeta de
  guardado del usuario local) desde/hacia `/api/account/save` (zip por cuenta, máx. 16 MB). Los datos de cuenta y
  guardado se almacenan en el servidor SQLite; los datos del juego (ROM/claves) siguen sin subirse.

## Capturas — launcher PC

| Inicio | Online |
| --- | --- |
| ![Launcher PC — inicio](docs/media/launcher_inicio.png) | ![Launcher PC — online](docs/media/launcher_online.png) |

| Cuenta del servidor |
| --- |
| ![Launcher PC — cuenta](docs/media/launcher_cuenta.png) |

Capturas reales del dashboard del launcher de escritorio (`games/p4au/launcher/dashboard.html`) con la configuración
del servidor público.

## Capturas — juego

| Sala con mensajes rápidos | Selección de mensaje rápido |
| --- | --- |
| ![Sala con mensaje rápido](docs/media/game_sala_mensaje_rapido.jpg) | ![Selección de mensaje rápido](docs/media/game_mensajes_rapidos.jpg) |

| Clasificatorio — rival encontrado | Combate clasificatorio |
| --- | --- |
| ![Clasificatorio — rival encontrado](docs/media/game_clasificatorio_rival.jpg) | ![Combate clasificatorio](docs/media/game_combate.jpg) |

| Clasificación: PSR, grado y récord | Menú tras la partida ranked |
| --- | --- |
| ![Clasificación](docs/media/game_clasificacion.jpg) | ![Menú clasificatorio tras la partida](docs/media/game_clasificatorio_menu.jpg) |

Capturas reales del juego (PC, runtime nativo) con el online privado: sala y chat de mensajes rápidos,
emparejamiento y combate clasificatorio, y clasificación con PSR/grado guardados en el servidor.

## Cómo funciona todo

### 1. Recompilación y runtime (Linux, Windows y Android)

1. `games/p4au/tools/prepare_pc.sh` (y `prepare_pc.ps1` en Windows) importa tu `.nsp`/`.xci` con tus claves en
   `private/p4au/`, extrae los shaders BNSH del juego, recompila los módulos `main` y `sdk` de AArch64 a C++ (`recomp/`)
   y traduce los shaders Maxwell a SPIR-V con el traductor de Ryujinx.
2. `games/p4au/tools/build_pc.sh` / `build_pc.ps1` compila ese C++ generado junto con el runtime (`runtime/`) y el
   código propio de P4AU (`games/p4au/`) en `private/p4au/build/p4au` (Linux) o `p4au.exe` (Windows).
3. El runtime reimplementa los servicios de Switch (`svc_*`, `hle_*`), entrada, audio (incluido `hwopus` con
   libopus), películas (decodificación software H.264/AAC con FFmpeg) y la API gráfica NVN sobre Vulkan
   (`runtime/src/nvn/`).
4. En Android se usa la misma base con el runtime nativo (`NX_NCE`): el APK no lleva código del juego, sino el
   exefs del dump del jugador y los shaders traducidos en el propio teléfono.

### 2. Launcher PC (Linux y Windows)

El launcher de Linux es `games/p4au/launcher/launcher.py` (Python, no se compila). Por defecto apunta al servidor público
`189.49.111.202:8080` con NNCS `189.49.111.202:10025` en ambos campos (configurable en **Online**). Abre un dashboard
web local (`dashboard.html` + `webui.py` en `127.0.0.1`, dentro de una ventana Yad WebKit o el navegador) con:

- **Jugar:** lanza el juego; configura el servidor y el PID efectivo.
- **Online:** edita servidor NEX, NNCS 1/2 y PID genérico, crea o elimina **usuarios locales** (hasta 8 perfiles;
  cada uno con su partida guardada), prueba conexión (HTTP + probes UDP) y abre el panel del servidor.
- **Cuenta:** iniciar sesión, crear cuenta o cerrar sesión en el servidor privado. Por defecto solo se guarda el token
  de sesión en `private/p4au/launcher.json`; la opción **Recordar usuario y contraseña** (desactivada por defecto)
  guarda también las credenciales en local y renueva la sesión automáticamente. El launcher de Windows y el de
  Android tienen la misma opción (SharedPreferences en Android).
- **Instalar:** pide ROM base, actualización 1.0.2 y `prod.keys`, instala dependencias del sistema con `sudo` si faltan
  y prepara/compila el juego con progreso y registro en `private/p4au/launcher_install.log`.
- **Compilar:** recompila el binario con el código actual.

Arranque:

```bash
bash games/p4au/tools/launcher_gui.sh
# opcional: acceso en el menú de aplicaciones
bash games/p4au/tools/install_launcher_desktop.sh
# launcher de terminal (misma configuración/cuenta, sin dashboard)
bash games/p4au/tools/launcher.sh
```

Al pulsar **Jugar**, el launcher exporta `NX_DATA_ROOT`, `NX_USER`, `NX_MEM_LIMIT_GB=10`, `NX_GPU=discrete`,
`NX_FPS_CAP=60`, `NX_SHOW_FPS=1`, `NX_HANDHELD=1`, `NX_LOG`, `NX_NET_DNS`, `NX_GAME_NSP`, `NX_UPDATE_NSP`, `NX_KEYS`
y siempre `NX_NEX_PID`; si hay sesión de cuenta añade `NX_NEX_TOKEN`. Después sustituye su proceso por el del juego
(`execv`). El runtime aplica el ExeFS y el RomFS BKTR de la actualización 1.0.2 sobre la ROM base sin extraerlos.

#### OST personalizado (opcional)

Los launchers incluyen un apartado **Música personalizada (OST)**. Coloca tus archivos `.mp3`, `.wav` o `.hca` en
`private/p4au/custom_ost` (en Android, «Añadir pista…») y activa la opción: el runtime los muestra como pistas
seleccionables («Don't», etc.) en **Opciones → Sonido e idioma → Música del menú principal** y en el selector de
música de combate, reasignando mientras está activo hasta 86 huecos de BGM del selector (al desactivarlo vuelven
todos los títulos y temas originales; los archivos del juego no se tocan). Los `.hca` (CRI, p. ej. los de Persona 3
Reload) se decodifican directamente con
`clHCA` conservando su chunk de loop; la clave de P3R va incluida y se puede sobrescribir con `NX_OST_HCA_KEY` o
`custom_ost/hca_key.txt`. En online la pista se anuncia al rival y, si no la tiene, se descarga por el socket UDP
P2P del juego y se guarda en `custom_ost/cache`. El volumen se ajusta dentro del juego en
**Opciones → Sonido e idioma → Volumen del OST** (se guarda en `custom_ost/volume.txt`; `NX_OST_VOLUME=0..100` es
el valor inicial si no existe) y la música de instakill nunca queda tapada por el OST. `NX_OST_LOG=1` activa el
registro de depuración.

#### Texturas de la versión PC (experimental)

`tools/p4au_pc_textures.py` permite probar texturas de la versión PC en el port (de momento para archivos de
imágenes planos `char_XX_img.pac` con entradas HIP):

```bash
python3 tools/p4au_pc_textures.py list archivo_pc
python3 tools/p4au_pc_textures.py convert archivo_pc private/p4au/research/char_XX_img.pac salida.pac
```

`list` muestra las entradas de un archivo PC (cifrado o ya descifrado) o de un PAC de Switch. `convert` descifra el
archivo PC, quita la paleta embebida de las HIP y ajusta la cabecera al formato de Switch; las entradas sin cambios
se copian del PAC base de Switch. El PAC resultante se coloca como mod LayeredFS en
`private/p4au/mods/<Nombre>/romfs/data/char/char_XX_img.pac`. Las paletas `.hpl` y los contenedores anidados
todavía no se convierten: es una herramienta de pruebas, no el soporte completo de texturas.

#### Launcher nativo de Windows

El launcher de Windows está en `games/p4au/launcher/windows/` (C# WinForms, .NET 10). Usa el mismo
`private\p4au\launcher.json` y el mismo formato de usuarios/PID que el de Linux, busca la raíz del repositorio
subiendo desde la carpeta del `.exe` y, al pulsar **Jugar**, lanza `private\p4au\build\p4au.exe` con las mismas
variables `NX_*` (oculta el launcher mientras el juego está abierto y lo vuelve a mostrar al salir). Incluye
probador de conexión HTTP + UDP, cuentas del servidor, registro, edición de servidor/NNCS, creación/eliminación de
usuarios locales (máximo 8, cada uno con su partida), regeneración de PID, instalación desde ROM + `prod.keys` y
compilación mostrando el registro en directo.

Generar el ejecutable (autocontenido; no necesita .NET instalado en el PC de destino):

```bash
# desde Linux (cross-compilación con el SDK de private/third_party/dotnet)
bash games/p4au/tools/build_launcher_windows.sh
# salida: private/p4au/launcher/P4AU-Launcher.exe

# en Windows (PowerShell)
powershell -ExecutionPolicy Bypass -File games\p4au\tools\build_launcher_windows.ps1
```

Para compilar el juego en Windows el launcher ejecuta los scripts PowerShell:

```powershell
# 1) prepara/verifica herramientas privadas (Zig portable, CMake, Ninja, Python, Vulkan/opus, traductor)
powershell -ExecutionPolicy Bypass -File games\p4au\tools\setup_windows.ps1
# 2) importa la ROM base + update 1.0.2 + prod.keys, recompila main/sdk y traduce shaders
powershell -ExecutionPolicy Bypass -File games\p4au\tools\prepare_pc.ps1 -Keys prod.keys -TitleKeys title.keys -Rom juego.nsp -Update update.nsp
# 3) compila private\p4au\build\p4au.exe
powershell -ExecutionPolicy Bypass -File games\p4au\tools\build_pc.ps1
```

En el ZIP de Windows **no hace falta instalar Visual Studio**: la carpeta `dependencias_windows\` incluye Zig
portable, CMake, Ninja, Python, las wheels, Vulkan-Headers, libopus y el traductor de shaders/importador
precompilados. Solo necesitas un driver Vulkan. `setup_windows.ps1` extrae y usa todo automáticamente sin
descargar nada de internet. Si trabajas desde el código fuente (sin el ZIP), también se admite Visual Studio 2022
Build Tools con **Desktop development with C++** y `clang-cl`, o Zig/CMake/Ninja en el PATH.

### 3. Identidad de jugador (PID y cuentas)

- Los **usuarios locales** (perfiles de Switch, no cuentas del servidor) se guardan en `private/p4au/users.txt`;
  no se incluyen nombres por defecto en el repositorio. Los launchers de Linux, Windows y Android permiten crearlos,
  elegirlos y eliminarlos (máximo 8, IDs `4e58485553455231...` compatibles con `runtime/src/users.cpp`); al eliminar
  uno se borra también su carpeta de guardado. Si no hay ninguno, el runtime crea un perfil por defecto.
- El PID integrado fijo del juego **no se usa nunca**. Sin cuenta, cada instalación genera una vez un PID genérico
  aleatorio de 62 bits (`0x4000000000000000 | 62 bits`) y lo guarda: en PC en `launcher.json:local_pid`, en Android
  en `SharedPreferences`, y en el runtime como `<data_root>/local_pid` si se lanza sin launcher.
- Con una cuenta del servidor se usa el PID aleatorio de esa cuenta. El launcher exporta `NX_NEX_PID` y el token
  `NX_NEX_TOKEN`.
- El runtime entrega el token al juego mediante `LoadNetworkServiceAccountIdTokenCache`; el juego lo envía en
  `AuthenticationInfo.token` y el servidor lo valida contra `account_sessions` y el PID.
- Dos conexiones con el mismo PID provocan que la segunda reemplace a la primera (se registra `duplicate pid=...`).
  Para jugar a la vez en PC y teléfono: usar PID genérico en ambos (sin cuenta) o dos cuentas distintas.

### 4. Android

- Launcher Android en `games/p4au/java/io/github/p4aurecomp/` (`Launcher`, `ImportActivity`,
  `ControlsEditor`, `Importer`, `LogProvider`) con manifiesto en `games/p4au/AndroidManifest.xml` e iconos en
  `games/p4au/icon/`.
- Incluye inicio/registro/cierre de sesión, opción **Recordar usuario y contraseña** (guardado local + auto-login),
  bloqueo contra el mismo servidor, PID genérico persistente, modo
  rendimiento con `NX_SCENE_SCALE` y exportación de `NX_NEX_PID`/`NX_NEX_TOKEN`. El launcher viene preconfigurado
  por defecto con el servidor público `189.49.111.202:8080` (NNCS `189.49.111.202:10025`); la configuración se
  puede cambiar en **Online**, con diálogo desplazable para pantallas apaisadas y teclado.
- **Usuarios locales en Android:** el launcher permite crear, eliminar y elegir perfiles propios (hasta 8; el
  perfil activo se exporta como `NX_USER` al lanzar el juego, con `users.txt` y carpetas de guardado compatibles con
  el runtime). Al eliminar un perfil se borra también su partida guardada.
- Los campos de texto del juego (tarjeta-P: apodo, título y comentario) abren el teclado nativo: diálogo del
  escritorio en PC y el teclado del sistema en Android.
- **Mandos y controles Android:** soporta mandos Bluetooth/USB estándar (sticks, cruceta, botones, gatillos y
  Start/Select), hasta **2 mandos** (P1/P2). Al usar un mando se ocultan los controles táctiles; los iconos y botones
  del juego se adaptan automáticamente a Xbox, PlayStation o Nintendo Switch (por defecto), con opción de forzarlo en
  el launcher. También funciona con teclado físico.
- **HUD táctil y editor:** el launcher elige el estilo (`NX_TOUCH_STYLE=crt|sumi|glitch|classic`), la opacidad global
  (`NX_TOUCH_OPACITY`), el joystick fijo (`NX_TOUCH_STICK_FIXED`, por defecto activado: el stick se queda en su sitio
  y un doble toque en su lado izquierdo/derecho hace dash) y abre el editor de controles. El editor mueve cada pieza
  por separado (la cruceta se mueve entera, pero cada dirección se redimensiona dentro de su caja con −/+ y el
  tirador cambia la caja completa), añade o borra botones y crea macros (un botón que pulsa varios, p. ej. A+B).
- El APK se compila en Linux con el Android SDK/NDK, JDK y Vulkan headers en `private/third_party` (ver
  [Compilar en Android](#compilar-en-android)).

El APK incluye `libspirvharness.so` para traducir los shaders al importar el `.nsp`/`.xci` en el propio teléfono;
sin ese archivo, `ImportActivity` falla en el paso de traducción.

### 5. Estructura del repositorio

```text
README.md                 esta guía
CMakeLists.txt            build de P4AU (PC Linux / Windows / Android)
docs/
  online-privado.md       protocolo del menú RED: NEX/PRUDPLite/RMC, NAT, cuentas, límites
  servidor-dedicado.md    despliegue, panel, API, SQLite, firewall, WAN/VPS y Docker/systemd
  netplay-rollback.md     rollback integrado en RED (nn::nex): funcionamiento, HUD, Android, variables, límites
  media/                  capturas de los launchers y del juego
games/p4au/               código propio de P4AU (game.cpp), launcher PC/Windows/Android, import Android, iconos y tools
runtime/                  runtime compartido SwitchGamesRecomp (servicios HLE, NVN→Vulkan, audio, red, etc.)
recomp/                   recompilador AArch64→C++
android/                  manifiesto/recursos Android, importer NVC/NCA/RomFS y build_apk.sh
tools/                    servidor NEX, servidor dedicado, panel, SQLite, setup Linux/Windows, script de shaders
tests/                    tests Python del online/SQLite y tests C++ del runtime
third_party/              libadrenotools (drivers GPU personalizados en Android)
private/                  datos derivados del dump, venv, build y configuración (ignorado por git)
```

## Servidores: cómo funciona el online

El modo online principal es el **menú RED del propio juego** (`nn::nex`) apuntando a un servidor privado. El
**rollback netcode va integrado dentro de sus combates** (Linux/PC y Android): el servidor sigue gestionando login,
salas, matchmaking, NAT y resultados, y en la pelea P2P cada cliente predice los inputs del rival y rebobina hasta
12 frames cuando llegan los reales. No hay que configurar relay ni sala aparte. Durante los combates RED se muestra
abajo en el centro un HUD azul pequeño `PING NNMS ROLLBACK NF` (ping y frames de rollback 0 a 12), ocultable con
`NX_PING_OVERLAY=0` (ver [docs/netplay-rollback.md](docs/netplay-rollback.md)).

```text
Cliente (juego) ──TCP 8080──► online_server.py (NEX: auth, salas, ranking, datastore, cuentas)
      │
      ├──UDP 10025/10125/33334/33335──► NNCS: NAT check y NAT traversal
      │
      └──UDP P2P directo──► otro jugador (combate)

Panel/admin ──TCP 8081 local──► p4au_dedicated_server.py + dedicated_ui.html + SQLite
```

### Componentes

| Componente | Archivo | Qué hace |
| --- | --- | --- |
| Backend NEX | `tools/online_server.py` | WebSocket + PRUDPLite + RMC, auth Kerberos, Secure Connection, MatchmakeExtension/MatchMaking, Ranking2, MatchmakeReferee, Friends V2 (amigos y solicitudes reales), DataStore + HTTP, NNCS/NAT traversal, API de cuentas/comunidad/health/metrics y notificaciones (incluida `109000` al disolver salas) |
| Persistencia | `tools/p4au_store.py` | SQLite: cuentas, sesiones/tokens, baneos, DataStore, rankings, referee y auditoría; contraseñas PBKDF2, tokens guardados como SHA-256 |
| Servidor dedicado | `tools/p4au_dedicated_server.py` | Arranca NEX + panel web (+ relay UDP heredado opcional en `relay_port`, 27016), configuración JSON, auth admin (hash PBKDF2 + HTTP Basic), límites, kick/ban, backups de SQLite y CLI `--check-config` / `--print-firewall` |
| Panel y estado | `tools/dedicated_ui.html`, `tools/public_status.html` | Panel administrativo (jugadores, salas, cuentas, rankings, DataStore, auditoría, logs, configuración) y página pública `/status` sin CDN |
| Despliegue | `tools/install_dedicated_server.sh`, `tools/p4au-dedicated.service`, `tools/Dockerfile.dedicated`, `tools/docker-compose.yml` | Instalación en Linux con venv, systemd o Docker (host networking) |
| CLI de cuentas | `tools/p4au_account.py` | `register`, `login`, `me`, `logout` contra la API HTTP del servidor |

### Flujo de una partida online

1. **Control (TCP `8080`):** el juego inicia sesión y crea o busca una sala. El servidor gestiona auth, salas,
   matchmaking, ranking/referee y DataStore. Las notificaciones `3001`/`3002`/`109000` mantienen la UI de la sala
   sincronizada al entrar, salir o disolver. Si un jugador deja la sala (o se desconecta), el host/owner migra al
   restante y se avisa `3002` a todos los que siguen; si era el último, la sala se elimina y se envía `109000`.
2. **NAT check (NNCS UDP `10025/10125`; probes `33334/33335`):** cada cliente descubre su endpoint UDP público. El
   servidor asigna un RVCID único por conexión y reenvía los `InitiateProbe` de NAT traversal entre jugadores.
3. **Combate (UDP P2P directo):** cuando los probes tienen éxito, los paquetes de juego van directos entre los dos
   jugadores; el servidor ya no participa en la pelea.
4. **Comunidad (panel TCP `8081`):** interfaz web, SQLite, moderación, métricas Prometheus y backups.

### Arrancar el servidor en local / LAN

```bash
# Servidor + panel (NEX TCP 8080, panel 127.0.0.1:8081, NNCS UDP 10025/10125/33334/33335)
private/venv/bin/python tools/p4au_dedicated_server.py
```

La configuración vive en `private/p4au/dedicated_server.json` (se crea al arrancar). Ejemplo LAN con una sola IP
(el servidor escucha en todas las interfaces UDP):

```json
{
  "public_address": "192.168.18.22",
  "nex_port": 8080,
  "nncs_ips": ["192.168.18.22", "192.168.18.22"],
  "udp_dummy_ip": "192.168.18.22",
  "udp_bind_address": "0.0.0.0",
  "admin_bind": "127.0.0.1",
  "admin_port": 8081,
  "require_accounts": false
}
```

En local sin IP LAN se usan `127.0.0.1` y `127.0.0.2` para NNCS sin `udp_bind_address`. En el launcher configura
**Servidor NEX** (`IP:8080`) y **NNCS 1 / NNCS 2** (`IP:10025`), o exporta `NX_NET_DNS` a mano:

```bash
NX_NET_DNS="nncs1-%.n.n.srv.nintendo.net=192.168.18.22:10025,nncs2-%.n.n.srv.nintendo.net=192.168.18.22:10025,*=192.168.18.22:8080" \
NX_USER=1 private/p4au/build/p4au
```

Firewall del servidor:

```text
TCP 8080            NEX/WebSocket y API de cuentas
UDP 10025,10125     NAT check NNCS
UDP 33334,33335     probes/sinkholes NNCS
TCP 8081            panel web (solo local, SSH o Cloudflare Access; no exponer sin contraseña)
UDP P2P             tráfico directo entre jugadores
```

### Cuentas y validación

```http
POST /api/account/register  {"username":"...","password":"...","nickname":"..."}
POST /api/account/login     {"username":"...","password":"..."}
GET  /api/account/me        Authorization: Bearer <token>
POST /api/account/logout    Authorization: Bearer <token>
```

`register`/`login` devuelven `pid` (aleatorio de 62 bits) y `token`. Con `require_accounts: true`, la autenticación
NEX rechaza cualquier conexión sin token válido o con PID que no corresponda a la cuenta. Los launchers PC y Android
guardan el token de sesión (y, solo si el usuario activa «Recordar usuario y contraseña», también las credenciales en
local) y lo pasan al juego. También se puede gestionar por CLI:

```bash
private/venv/bin/python tools/p4au_account.py --server 127.0.0.1:8080 register usuario clave --nickname Nick
private/venv/bin/python tools/p4au_account.py --server 127.0.0.1:8080 login usuario clave
```

### Desplegar en un VPS (WAN)

Requisitos: host Linux con IP pública y TCP `8080` + UDP `10025/10125/33334/33335` abiertos (el relay UDP `27016`
es opcional/heredado y el rollback integrado de RED no lo usa). Lo ideal son **dos IPs
públicas** para NNCS; con **una sola IPv4** (por ejemplo un VPS KVM 1) se repite la misma IP en `nncs_ips` y se pone
`"udp_bind_address": "0.0.0.0"`. Ese modo funciona en LAN, pero en WAN conviene probarlo con dos clientes en redes
distintas; si algún jugador tiene NAT simétrico/CGNAT y el P2P falla, harán falta dos IPs o un relay propio.

```bash
# Instalación con venv/config y servicio systemd
bash tools/install_dedicated_server.sh --root /opt/P4AU
sudo bash tools/install_dedicated_server.sh --systemd --root /opt/P4AU

# O con Docker Compose (host networking, volumen persistente /data)
docker compose -f tools/docker-compose.yml up -d --build

# Validar configuración y ver reglas de firewall
private/venv/bin/python tools/p4au_dedicated_server.py \
  --config private/p4au/dedicated_server.json --check-config
private/venv/bin/python tools/p4au_dedicated_server.py --print-firewall
```

En el VPS edita `private/p4au/dedicated_server.json` con `public_address`, `nncs_ips` y la contraseña de admin
(se guarda como hash PBKDF2 desde el panel). Deja el panel en `127.0.0.1:8081` y adminístralo por SSH o túnel con
Cloudflare Access. Para una comunidad pública conviene activar `require_accounts: true` y hacer backups de
`dedicated.db` y `online_datastore/`.

### Límites conocidos

- **TLS real pendiente:** el runtime usa TLS en claro simulado (`runtime/src/svc_ssl.cpp`) y el servidor NEX habla
  HTTP/WebSocket sin TLS. Cloudflare Tunnel sirve para web/panel/estado, pero no sustituye NEX/UDP; no asumir
  confidencialidad del canal de control en Internet hasta añadirlo.
- **NAT simétrico/CGNAT:** el combate del menú RED es P2P directo del juego; el rollback integrado actúa sobre ese
  P2P y no cambia el NAT traversal de NEX. El relay UDP 27016 del prototipo separado sigue en el dedicado como opción
  heredada, pero no se usa desde RED.
- **Cobertura RMC:** los métodos no implementados se cuentan en el panel y `/api/metrics` (`rmc_unhandled`).
- **Pruebas WAN reales:** falta validar entre dos redes distintas con IPs públicas.

## Compilación por plataforma

### Compilar en Linux

Dependencias del sistema (probado en Linux x86-64 con Vulkan 1.3): `clang`, `cmake` ≥ 3.25, `ninja`, `pkg-config`,
`patch`, `git`, `curl`, `tar`, `xz`, Python 3 con `venv`, **SDL3**, loader Vulkan y **FFmpeg dev** (`libavcodec`,
`libavformat`, `libavutil`, `libswscale`, `libswresample`). `tools/setup_linux.sh` instala los paquetes del sistema
(`--system`, pide sudo) y prepara en `private/` el venv Python, Vulkan-Headers 1.4.357, libopus 1.5.2, .NET SDK 10 y
el traductor de Ryujinx (`--check-system` / `--check-private` para comprobar).

```bash
# 1) Dependencias (o instálalas a mano y ejecuta solo bash tools/setup_linux.sh)
bash tools/setup_linux.sh --system

# 2) Importar tu dump, recompilar main/sdk y traducir shaders (~50 MB en private/p4au; la ROM se lee en su sitio)
bash games/p4au/tools/prepare_pc.sh <prod.keys> <title.keys> <game.nsp>

# 3) Compilar (genera private/p4au/build/p4au)
bash games/p4au/tools/build_pc.sh

# 4) Jugar con el launcher gráfico
bash games/p4au/tools/launcher_gui.sh
```

Opciones de build: `-DNX_TESTS=ON` añade tests C++ unitarios (`ctest`), `NX_OPT3=ON` y `NX_LTO=ON` son
experimentales; `-ffp-contract=off` se mantiene para conservar el redondeo del juego. `prepare_pc.sh --skip-import`
reutiliza un `private/p4au` ya importado.

### Compilar en Windows

En el **ZIP de Windows** todo el toolchain va empaquetado en `dependencias_windows\`: Zig 0.14.1 portable, CMake
3.31.6, Ninja, Python 3.12.8, wheels, Vulkan-Headers, libopus y los binarios precompilados del traductor de shaders y
del importador. Solo necesitas un driver Vulkan; **no hace falta Visual Studio ni conexión a internet**.

```powershell
powershell -ExecutionPolicy Bypass -File games\p4au\tools\setup_windows.ps1
powershell -ExecutionPolicy Bypass -File games\p4au\tools\prepare_pc.ps1 -Keys prod.keys -TitleKeys title.keys -Rom juego.nsp
powershell -ExecutionPolicy Bypass -File games\p4au\tools\build_pc.ps1
# resultado: private\p4au\build\p4au.exe
```

**Vídeos y compilación rápida en Windows:** las películas MP4 (H.264/AAC) usan **FFmpeg** incluido en
`dependencias_windows\ffmpeg\` (DLLs LGPL `avcodec`, `swscale`, `swresample`, `avutil`), que `build_pc.ps1` copia
junto a `p4au.exe`. El build y las cachés de Zig viven en `%LOCALAPPDATA%\P4AU\` (fuera de OneDrive), se compila sin
información de depuración (`-g0`), las comprobaciones de Opus en CMake van preconfiguradas y `main`/`sdk` se
recompilan en paralelo. `XInput` y `XAudio2` se cargan dinámicamente para que el ejecutable arranque aunque falten
esas DLL (audio/mandos pasan a modo silencioso/teclado). Si el juego se cierra, el launcher registra el código de
salida y el final de `nx.log`, y avisa si falta `vulkan-1.dll`. Dentro del juego, **F1** abre el panel de
diagnóstico (`win_menu.cpp`): contador de FPS, ping P2P en vivo, pantalla completa, diagnóstico copiable y estado de
la sesión; la pantalla **Ajustes de botones** del juego conserva su aspecto y funcionamiento originales. Los mapas PC
de teclado, mando y ranura se guardan en `keymap.txt`, `gamepad.txt` y `controls.txt` junto al resto de datos del
juego.

Desde un clon del código fuente (sin `dependencias_windows\`) se puede usar Visual Studio 2022 Build Tools con
**Desktop development with C++** + `clang-cl`, o tener Zig, CMake y Ninja en el PATH; Python 3.11+ y driver Vulkan.

El launcher nativo se regenera con `build_launcher_windows.ps1` (Windows) o `build_launcher_windows.sh` (Linux).

### Compilar en Android

Requisitos en Linux: Android SDK (platform 35, build-tools 35.0.0, NDK 28.2.13676358), JDK 11+, CMake, Ninja,
Python 3 y Vulkan-Headers 1.4.357 en `private/third_party`.

```bash
# traductor de shaders para importar la ROM en el teléfono (genera private/build/spirv_harness_android/)
bash android/build_harness_android.sh
bash android/build_apk.sh --nce --install       # APK NCE arm64-v8a (recomendada) en private/p4au/apk_nce/p4au.apk
bash android/build_apk.sh --abis arm64-v8a      # build con código recompilado (no NCE) en private/p4au/apk/p4au.apk
```

La APK NCE no contiene código del juego: al ejecutarla, el launcher importa tu `.nsp`/`.xci` + `prod.keys` y traduce
los shaders en el teléfono, cargando el `exefs` del dump del jugador con el runtime nativo.

## Controles y mandos

- **Linux:** teclado y mandos estándar vía SDL3 (hasta 2). Los mapas PC se guardan en `keymap.txt` (teclado por
  scancode), `macros.txt` (hasta 8 macros de teclado: una tecla pulsa varios botones a la vez), `gamepad.txt`
  (controles físicos del mando a acciones) y `controls.txt` (`gamepad_slot=1|2`; el teclado ocupa la otra ranura; por
  defecto teclado J1 y mando J2, configurable para jugar solo con mando como J1).
- **Windows:** teclado y **XInput** (hasta 2 mandos) usan los mismos `keymap.txt`, `gamepad.txt` y `controls.txt` con
  el mismo enrutado por ranuras. **F1** abre el panel de diagnóstico Win32 (FPS, ping P2P, pantalla completa,
  diagnóstico copiable); la pantalla **Ajustes de botones** del juego queda como la original. El HUD y los botones
  siguen automáticamente al mando conectado (Xbox con XInput; Nintendo Switch por defecto sin mando).
  F11 o Alt+Enter: pantalla completa.
- **Android:** controles táctiles en pantalla (estilos CRT, Sumi-e, Glitch y Clásico, editor y macros) + **mandos
  Bluetooth/USB** (hasta 2, P1/P2); los iconos y prompts del HUD se adaptan solos al mando conectado (Xbox,
  PlayStation, teclado físico o Nintendo Switch por defecto), con override manual en el launcher. Los controles
  táctiles se ocultan al usar un mando. También admite teclado físico.
- **Iconos del HUD:** el runtime parchea el atlas de iconos del juego (`icon.hip`) al subirlo a la GPU para mostrar
  los botones Xbox/PlayStation que ya incluye el propio juego. En Linux/Android, si no hay mando (o se usa teclado
  físico en Android) dibuja keycaps de teclado propios según `keymap.txt`; en Windows de momento sigue con el layout
  de mando. `NX_GAMEPAD_LAYOUT=auto|0|1|2|3` (también `nintendo`, `xbox`, `playstation`, `keyboard`) permite forzar
  el layout. **F1** en Linux abre el panel de diagnóstico (FPS, ping P2P, pantalla completa y copiar diagnóstico) e
  incluye **CONFIGURAR TECLADO** para reasignar las teclas de `keymap.txt` y **CONFIGURAR MACROS** para crear hasta
  8 macros de teclado en `macros.txt` (no edita usuario ni el mapa del mando).

## Tests

```bash
# Store SQLite, handlers RMC (Ranking2, MatchmakeReferee, notificaciones), chat, ranked y usuarios
private/venv/bin/python -m unittest discover -s tests -v

# Tests C++ del runtime (con -DNX_TESTS=ON)
ctest --test-dir private/p4au/build --output-on-failure

# Comprobación de dependencias del launcher
python3 games/p4au/launcher/launcher.py --check
```

## Documentación detallada

- [`docs/online-privado.md`](docs/online-privado.md) — protocolo del menú RED, runtime de red, NEX/PRUDPLite/RMC,
  NNCS/NAT traversal, cuentas y notas de captura/depuración.
- [`docs/servidor-dedicado.md`](docs/servidor-dedicado.md) — servidor dedicado, panel web, API, SQLite, systemd/Docker,
  firewall, WAN/VPS, Cloudflare y seguridad.

## Contribuir

¿Encontraste un bug o fallo, o quieres proponer una mejora? Abre un **issue** en:

**https://github.com/Israjdk/P4AU-CrossPlatform/issues**

Para que se pueda reproducir, incluye plataforma (Linux/Windows/Android y versión), pasos para reproducirlo, resultado
esperado y real, logs (`nx.log`, `launcher_install.log` o `dedicated_server.log`), capturas si aplica y si usabas
mando o controles táctiles. **Nunca adjuntes ROMs, `prod.keys`, `title.keys`, partidas guardadas, tokens ni el
contenido de `private/`.**

Las ideas de nuevas funciones y los pull requests también son bienvenidos. Toda la guía está en
[`CONTRIBUTING.md`](CONTRIBUTING.md).

## Créditos y licencia

- **Proyecto original (port Android de P4AU):** [Brandon04Gonzalez / p4au-android](https://github.com/Brandon04Gonzalez/p4au-android),
  MIT. Base del port Android y de la idea de ejecución nativa NCE; este repositorio es una continuación independiente.
- **Runtime:** [SwitchGamesRecomp / Super Mario Bros. Wonder Recomp](https://github.com/BelmanteGu/SuperMarioWonderRecomp)
  de BelmanteGu (Projeto Belmante), MIT.
- **Traductor de shaders:** Ryujinx (Ryubing), MIT.
- **Vídeo:** [FFmpeg](https://ffmpeg.org/) (libavcodec, libavformat, libavutil, libswscale, libswresample).
- **Audio:** [libopus](https://opus-codec.org/) (BSD-3-Clause).
- **Android:** libadrenotools (BSD-2-Clause).
- **Servidor:** NintendoClients, anynet y pycryptodome (ver `tools/requirements-dedicated.txt`).
- **Agradecimiento:** a Brandon04Gonzalez por crear el port Android original y publicarlo bajo licencia MIT, y a
  BelmanteGu por el runtime SwitchGamesRecomp.

### Licencia MIT

Este proyecto se distribuye bajo **MIT License**. El texto completo, con los avisos de copyright del autor original y
del runtime, está en [`LICENSE`](LICENSE):

```text
MIT License

Copyright (c) 2026 Brandon04Gonzalez (original P4AU Android port)
Copyright (c) 2026 BelmanteGu (SwitchGamesRecomp runtime)

Permission is hereby granted, free of charge, to any person obtaining a copy
of this software and associated documentation files (the "Software"), to deal
in the Software without restriction, including without limitation the rights
to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
copies of the Software, and to permit persons to whom the Software is
furnished to do so, subject to the following conditions:

The above copyright notice and this permission notice shall be included in all
copies or substantial portions of the Software.

THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
SOFTWARE.
```

Avisos de terceros en [`THIRD_PARTY_NOTICES.md`](THIRD_PARTY_NOTICES.md).
