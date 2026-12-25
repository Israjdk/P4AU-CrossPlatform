# Persona 4 Arena Ultimax — native port for Linux/PC

An unofficial fan port that runs **your own copy** of Persona 4 Arena Ultimax (Nintendo Switch) natively on
**Linux/PC**. This is a **Linux-only fork**. It is **not an emulator**: the game's AArch64 code is statically
recompiled from the Switch dump to C++ and runs on the host CPU, while the shared **SwitchGamesRecomp** runtime
reimplements the Switch services, audio, input and the NVN graphics API over **Vulkan**.

> [!IMPORTANT]
> **No game files are included.** This repository and its releases hold no game code, assets, shaders, keys or
> firmware. You need your own legally dumped copy of the game (v1.0.0, tested with the US release
> `010075A016A3A000`) and your own `prod.keys` (and `title.keys`). How to dump them from your console is not covered
> here. Please do not ask for game files or keys.

> [!NOTE]
> **Multiplayer / online:** includes local play and the game's **own online (RED menu / nn::nex)** through a private
> server with a web dashboard (`tools/p4au_dedicated_server.py`). The launcher configures `NX_NET_DNS` automatically;
> create/join rooms, NAT traversal and the P2P fight run through the game's own online. See
> [Online: the game's own RED menu with a private server](#online-the-games-own-red-menu-with-a-private-server).

Persona 4 Arena Ultimax is © ATLUS / © SEGA, developed by Arc System Works. This is an unofficial fan project, not
affiliated with or endorsed by ATLUS, SEGA, Arc System Works or Nintendo.

## Screenshots

| Launcher — menú principal (Python, sin compilar) |
| --- |
| ![Launcher P4AU](docs/media/p4au/launcher_menu.png) |

| Online — selección de personaje | Online — intro de combate P2P |
| --- | --- |
| ![Selección online](docs/media/p4au/p4au_online_select.png) | ![Combate online](docs/media/p4au/p4au_online_stage.png) |

| Servidor dedicado — panel web | Estado público del servidor (`/status`) |
| --- | --- |
| ![Panel dedicado](docs/media/p4au/dedicated_panel.png) | ![Estado público](docs/media/p4au/public_status.png) |

| P4AU — pantalla de título | P4AU — menú principal 3D |
| --- | --- |
| ![Pantalla de título](docs/media/p4au/p4au_title.png) | ![Menú principal](docs/media/p4au/p4au_main_menu.png) |

| P4AU — Modo Historia | P4AU — película de apertura |
| --- | --- |
| ![Selección de capítulo](docs/media/p4au/p4au_story_select.png) | ![Apertura](docs/media/p4au/p4au_opening_aigis.png) |

The launcher screenshot is from the Python desktop launcher; the online screenshots are real frames from the local
two-client online test; panel/status screenshots are the dedicated server UI; game captures are real frames dumped
by the Linux build (`NX_HEADLESS=1`, `NX_DUMP_FRAMES`). There is also an HTML gallery in
[`docs/media/p4au/index.html`](docs/media/p4au/index.html).

## Status

- **Linux/PC:** runs at 60 fps and includes a graphical launcher that opens without compiling, guided ROM +
  `prod.keys` installation with the system file picker and dependency setup via `sudo`, recompilation from the GUI,
  and the game's own online (RED menu) through a private NEX server with web dashboard.
- **Android (phone):** the same private NEX online works on-device; the launcher has performance mode (reversible
  `NX_SCENE_SCALE` 3D scaling, 50% by default), 480p/540p/600p/720p/1080p resolutions, lightweight touch controls
  drawn as per-button quads (~60 fps at 720p on a Helio G99 / Mali-G57), and stability fixes.
- **Online / private server:** implemented and tested with two local clients through room creation/joining, NAT
  traversal, character/type/color select and battle start; it is still in testing phase for WAN/community hosting.
  Reports are welcome in [Issues](../../issues); include your Linux distribution/GPU, what happened, and the log
  `private/p4au/nx.log`.

## How it works

The Linux/PC build is a **static recompilation** of your own Switch dump:

1. `prepare_pc.sh` imports the `.nsp`/`.xci` with your keys into the gitignored `private/p4au/`, extracts the game's
   shaders, recompiles the `main` and `sdk` AArch64 modules to C++ (`recomp/`), and translates the Maxwell shaders
   to SPIR-V with [Ryujinx](https://github.com/Ryubing/Ryujinx)'s translator.
2. `build_pc.sh` compiles that generated C++ for the host CPU (x86-64 on Linux) together with the shared runtime and
   the P4AU-specific code in `games/p4au/`.
3. The runtime (from [Super Mario Bros. Wonder Recomp](https://github.com/BelmanteGu/SuperMarioWonderRecomp), MIT)
   reimplements Switch services, audio (including `hwopus` with libopus and the SDK 12 AudioRenderer), input, movies
   (software H.264/AAC decoding with **FFmpeg**) and NVN over **Vulkan**.
4. Everything derived from the game or your keys stays in `private/` (gitignored) and is never published.

### AI and testing phase

The P4AU-specific work — especially the **private NEX server**, the **web dashboard**, the **Linux launcher** and
the **game's online integration** — was built starting from the local game using **free AI models**, directed and
tested by a human. The port and especially the online/server features are **still in testing phase**; expect rough
edges and bugs. The implementation is open source under MIT.

## The launcher (Linux/PC)

The graphical launcher is `games/p4au/launcher/launcher.py`, a Python script that opens directly with `python3` —
there is no launcher to compile first. It shows a modern dark dashboard (`dashboard.html` served on localhost inside a
Yad WebKit window, or the default browser when Yad is unavailable) with sections for Play, Online, Account, Install
and Build; file pickers/progress use native desktop dialogs (`zenity`/`kdialog`/`yad`, terminal fallback). Settings
live in `private/p4au/launcher.json`. Without a server account, each PC installation generates a random 62-bit generic
PID (`0x4000000000000000 | 62 random bits`, stored as `local_pid`, exported as `NX_NEX_PID`) so different PCs/phones
do not collide; an account PID overrides it when logged in. `--terminal` keeps the old terminal/dialog menu.

Start it with:

```bash
bash games/p4au/tools/launcher_gui.sh

# optional: add it to the desktop application menu
bash games/p4au/tools/install_launcher_desktop.sh
```

Main actions:

- **Jugar:** launches the game (if it is not installed yet, offers the install wizard). It configures the private
  server fields (`NEX server`, `NNCS 1`, `NNCS 2`, defaults `127.0.0.1:8080`, `127.0.0.1:10025`, `127.0.0.2:10025`)
  and builds `NX_NET_DNS`; the optional server account sets `NX_NEX_PID`. There is no separate offline mode: if the
  server is unreachable, Arcade and Story are still playable in-game.
- **Instalar juego (ROM + prod.keys):** asks only for your **ROM** (`.nsp`/`.xci`) and **prod.keys** using the
  system file picker (`title.keys` uses `prod.keys` too). It checks system build dependencies and, if something is
  missing, asks for your administrator password (`sudo`) to install the packages needed to compile on Linux, then
  downloads user-space tools, imports/prepares the game and compiles it with progress and a log
  (`private/p4au/launcher_install.log`).
- **Compilar de nuevo** and **Instalar dependencias de compilación (sudo):** explicit rebuild and dependency setup.
- **Configurar servidor**, **Elegir usuario**, **Cuenta del servidor**, **Probar conexión** (NEX HTTP + NNCS UDP
  probes + MOTD) and **Abrir panel web**.

When you press Jugar, the launcher sets `NX_DATA_ROOT`, `NX_USER`, `NX_MEM_LIMIT_GB=10`, `NX_GPU=discrete`,
`NX_FPS_CAP=60`, `NX_SHOW_FPS=1`, `NX_HANDHELD=1`, `NX_LOG`, `NX_NET_DNS` and optionally `NX_NEX_PID`/`NX_NEX_TOKEN`,
then replaces itself with the game process (`execv`). The account password is never saved; only the session token
is kept in `launcher.json`.

The terminal launcher (`games/p4au/tools/launcher.sh`) asks for the same user/private-server/account settings and
launches the game the same way. The server and its dashboard are started separately with
`tools/p4au_dedicated_server.py` (see [docs/servidor-dedicado.md](docs/servidor-dedicado.md)).

## Online: the game's own RED menu with a private server

There is a single online mode: the game's own **RED menu (nn::nex)** pointed at a private server. The private server
is `tools/online_server.py`, wrapped by the dedicated server + web dashboard `tools/p4au_dedicated_server.py` (config
in `private/p4au/dedicated_server.json`, panel at `http://127.0.0.1:8081/`, public status page at `/status`). It
implements WebSocket/PRUDPLite/RMC, Kerberos ticket auth, Secure Connection, MatchmakeExtension/MatchMaking, Ranking2,
MatchmakeReferee, DataStore + HTTP, NNCS NAT checks and NAT Traversal; two clients can create/join a room, ready up,
pick character/type/color and enter the battle over direct P2P UDP. Persistent accounts, sessions, bans, DataStore,
rankings, referee stats and admin audit live in SQLite (`tools/p4au_store.py`); the dashboard also has
accounts/rankings/audit tabs, a public status page (`/status`), Prometheus metrics (`/api/metrics`) and an
unhandled-RMC counter.

How it works, in short:

1. **Control plane (`tools/online_server.py`, TCP `8080`)**: the game's RED menu authenticates and makes rooms,
   matchmaking, Ranking2/Referee, DataStore, account API and NAT-traversal signaling here.
2. **NAT check (`NNCS`, UDP `10025/10125` on two distinct IPs; `33334/33335` probes)**: both clients discover their
   public UDP endpoint; the server forwards `InitiateProbe` messages.
3. **Combat plane (direct P2P UDP)**: once the NAT probes succeed, the game sends its state packets directly between
   the two players; the server is no longer involved in the fight.
4. **Community side (`tools/p4au_dedicated_server.py`, TCP `8081`)**: web dashboard, SQLite persistence, accounts,
   moderation, metrics, public `/status` and SQLite backups.

### Run your own server (community / VPS)

Requirements for Internet play: a Linux host with a public IP, ideally **two distinct public IPs** for NNCS (the NAT
check requires two different NNCS addresses), plus TCP `8080` and UDP `10025,10125,33334,33335` reachable. For local
testing, loopback `127.0.0.1` / `127.0.0.2` works out of the box.

```bash
# 1) Install the server (systemd service + config + Python venv):
bash tools/install_dedicated_server.sh --root /opt/P4AU
sudo bash tools/install_dedicated_server.sh --systemd --root /opt/P4AU

# Or with Docker Compose (host networking, persistent /data volume):
docker compose -f tools/docker-compose.yml up -d --build

# 2) Edit /opt/P4AU/private/p4au/dedicated_server.json:
#    public_address = your public IP
#    nncs_ips       = ["PUBLIC_IP_1", "PUBLIC_IP_2"]
#    admin password from the web panel (stored as PBKDF2 hash)
#    require_accounts = true once accounts exist (optional)

# 3) Validate config and print the firewall rules:
private/venv/bin/python tools/p4au_dedicated_server.py \
  --config /opt/P4AU/private/p4au/dedicated_server.json --check-config
private/venv/bin/python tools/p4au_dedicated_server.py --print-firewall

# 4) Service runs NEX on :8080, panel on 127.0.0.1:8081 (keep it local / SSH / Cloudflare Access),
#    public status at http://SERVER:8081/status (or reverse proxy it)
```

Then in the launcher **Configurar servidor** set:

- `Servidor NEX`: `PUBLIC_IP:8080`
- `NNCS 1`: `PUBLIC_IP_1:10025`
- `NNCS 2`: `PUBLIC_IP_2:10025`

or launch manually with:

```bash
NX_NET_DNS="nncs1-%.n.n.srv.nintendo.net=PUBLIC_IP_1:10025,nncs2-%.n.n.srv.nintendo.net=PUBLIC_IP_2:10025,*=PUBLIC_IP:8080" \
NX_USER=1 private/p4au/build/p4au
```

Complete references: [docs/servidor-dedicado.md](docs/servidor-dedicado.md) (deployment, accounts API, SQLite,
panel, Docker/systemd, firewall, security and Cloudflare notes) and
[docs/online-privado.md](docs/online-privado.md) (NEX/RMC protocol details).

```bash
# Server + dashboard (default NEX TCP 8080, panel 127.0.0.1:8081)
private/venv/bin/python tools/p4au_dedicated_server.py

# Clients: use the launcher, or set NX_NET_DNS manually:
NX_NET_DNS="nncs1-%.n.n.srv.nintendo.net=127.0.0.1:10025,nncs2-%.n.n.srv.nintendo.net=127.0.0.2:10025,*=127.0.0.1:8080" \
NX_USER=1 private/p4au/build/p4au
```

Each player should use a different local `NX_USER`; with a server account the launcher/CLI registers or logs in and
the server-assigned PID is exported as `NX_NEX_PID` (`require_accounts` makes it mandatory). Without an account the
runtime keeps its local-user PID fallback. `/api/community`, `/status` and `/api/health` are public; `/api/metrics`
is public on the NEX port and protected by the panel admin auth on the panel port. Administrative endpoints are
protected with the admin password (stored as PBKDF2 hash) over HTTP Basic. See [docs/servidor-dedicado.md](docs/servidor-dedicado.md) for account API, SQLite schema,
dashboard, systemd/Docker deployment, firewall and Cloudflare/network notes, and
[docs/online-privado.md](docs/online-privado.md) for the protocol details.

### The game's own online (RED menu) and a private server

The RED menu is the game's original online, built on **nn::nex** (Nintendo's online middleware, statically linked
in `main`: NNID/Siglo login, station probes, RendezVous NAT traversal, PRUDP reliable-UDP transport, an HTTP API).
Its official servers are gone, so the menu used to die in a retry loop at `nn::nsd::Resolve` (DNS). The runtime now
implements that whole surface over host sockets:

- every `nn::socket` import the game has — both the typed and the **POSIX** sets (`Connect(int, sockaddr*, uint)`,
  `Poll(pollfd*, int, int)`, `GetAddrInfo(..., addrinfo**)`, `InetPton/Ntop/...`) — plus `nn::nsd::Resolve`;
- `NX_NET_DNS="*=127.0.0.1"` (or `host=ip`, `*.suffix=ip`) redirects **all** of the menu's name resolution to a
  machine you control;
- every send/recv is captured to the log (hex+ASCII, rate-limited), and `tools/online_probe.py` captures the same
  traffic server-side (TCP+UDP), so the wire protocol can be read from both ends;
- a fake plaintext-TLS `ssl` service (`runtime/src/svc_ssl.cpp`) lets the sdk's own `nn::ssl` client run against a
  plain TCP server: the game reaches a WebSocket upgrade (`Sec-WebSocket-Protocol: NEX`) and Nintendo's
  **PRUDPLite** transport inside binary WebSocket frames;
- `tools/online_server.py` is a working private NEX server for the RED menu: WebSocket/PRUDPLite/RMC, Kerberos
  ticket authentication, Secure Connection, matchmaking rooms (MatchmakeExtension/MatchMaking), Ranking2,
  MatchmakeReferee, DataStore with HTTP upload/download + SQLite persistence/quotas, NNCS NAT checks and NAT
  Traversal probe relaying, plus the room update methods (`UpdateApplicationBuffer`,
  `UpdateMatchmakeSessionAttribute`). Two local clients with different `NX_USER` can create/join a room, both ready
  up, pick character/type/color and enter the battle over direct P2P UDP (tested on loopback); the server is no
  longer needed once the fight starts. Accounts, sessions, bans, DataStore, rankings/referee and audit are persisted
  in SQLite (`tools/p4au_store.py`), and unknown RMC methods are counted for protocol gap detection.

Run the private server from the repository root:

```bash
private/venv/bin/python tools/online_server.py --tcp 8080 --log private/p4au/online_server.log
NX_NET_DNS="nncs1-%.n.n.srv.nintendo.net=127.0.0.1:10025,nncs2-%.n.n.srv.nintendo.net=127.0.0.2:10025,*=127.0.0.1:8080" \
  bash games/p4au/tools/run_pc.sh capture 60   # enter RED; launch a second client with NX_USER=2
```

Use `python3` instead of `private/venv/bin/python` if the NintendoClients/crypto dependencies are installed. The
server binds TCP 8080 and UDP 10025/10125 on both `127.0.0.1` and `127.0.0.2` (the NAT check needs two distinct NNCS
IPs) plus UDP 33334/33335 on `127.0.0.1`; `private/` (dump-derived data and test saves) must not be published.
The default addresses are loopback for local tests; for remote/Internet hosting set `public_address` and two public
`nncs_ips` (the launcher probes both NNCS endpoints and reads the server MOTD/community info). Full protocol notes
are in [docs/online-privado.md](docs/online-privado.md).

For a dedicated Linux server with a browser dashboard (players, rooms, accounts, rankings/referee, audit, logs,
DataStore quotas, kick/ban with reason/expiry, limits, community MOTD, public `/status`, Prometheus `/api/metrics`
and systemd/Docker deployment assets), run `tools/p4au_dedicated_server.py` (default panel
`http://127.0.0.1:8081/`); see [docs/servidor-dedicado.md](docs/servidor-dedicado.md).

## Linux dependencies

Tested on x86-64 Linux with Vulkan 1.3. Required system packages:

| Dependency | Purpose |
| --- | --- |
| `clang` / `clang++`, `cmake` (3.25+), `ninja`, `pkg-config`, `patch`, `git`, `curl`, `tar`, `xz` | Build toolchain and setup |
| `SDL3` development files | Window, input and audio of the game |
| Vulkan loader + headers 1.4.357 (setup downloads the exact headers into `private/third_party/`) | NVN → Vulkan runtime |
| **FFmpeg development libraries** (`libavcodec`, `libavformat`, `libavutil`, `libswscale`, `libswresample`) | **Required video/movie dependency:** decodes P4AU's H.264/AAC MP4 opening movies on Linux (FFmpeg 6+ recommended) |
| Python 3 + `venv` (`capstone lz4 zstandard fonttools`) | Importer/recompiler and shader tools |
| `.NET SDK 10` + Ryubing/Ryujinx shader translator source | Maxwell → SPIR-V shader translation (downloaded by `setup_linux.sh`) |
| `libopus 1.5.2` | `hwopus` audio decoder (downloaded by `setup_linux.sh`) |

Install the system packages with your distribution's package manager:

```bash
# Debian / Ubuntu (if libsdl3-dev is unavailable in your release, build SDL3 from source, see docs/BUILD.md)
sudo apt install build-essential clang cmake ninja-build pkg-config patch git curl tar xz-utils \
    python3 python3-venv libsdl3-dev libvulkan1 libvulkan-dev \
    libavcodec-dev libavformat-dev libavutil-dev libswscale-dev libswresample-dev spirv-tools

# Arch Linux / CachyOS / Manjaro
sudo pacman -S --needed base-devel clang cmake ninja pkgconf patch git curl tar xz \
    python sdl3 vulkan-icd-loader vulkan-headers ffmpeg spirv-tools

# Fedora (for full FFmpeg codecs you may need ffmpeg-devel from RPM Fusion instead of ffmpeg-free-devel)
sudo dnf install clang cmake ninja-build pkgconf-pkg-config patch git curl tar xz \
    python3 SDL3-devel vulkan-loader vulkan-devel ffmpeg-free-devel spirv-tools
```

Or let the setup script detect your package manager and install them:

```bash
bash tools/setup_linux.sh --system   # installs system packages (asks for sudo) + private tools
```

Without `--system` it only prepares the user-space tools under `private/` (Python venv, Vulkan-Headers 1.4.357,
libopus 1.5.2, .NET SDK 10.0.401 and the Ryubing checkout) and checks that FFmpeg/SDL3 are present:

```bash
bash tools/setup_linux.sh
```

**FFmpeg is mandatory for the Linux build.** CMake finds it with `pkg-config` and fails with a clear message if the
development libraries are missing; without them movies cannot be decoded. Verify with:

```bash
pkg-config --modversion libavcodec libavformat libavutil libswscale libswresample
```

## Linux build and run

```bash
# One-time: import your own dump, recompile main/sdk, translate shaders (~15.5 GB in private/p4au)
bash games/p4au/tools/prepare_pc.sh <prod.keys> <title.keys> <game.nsp>

# Build p4au into private/p4au/build
bash games/p4au/tools/build_pc.sh

# Launch the graphical launcher (Python, no compilation needed)
bash games/p4au/tools/launcher_gui.sh
```

If `private/p4au` is already prepared, only `build_pc.sh` is needed to rebuild. The generated executable is
`private/p4au/build/p4au`; run data/logs live in `private/p4au/`. Build flags
`NX_OPT3=ON` and `NX_LTO=ON` are opt-in and do not change floating-point determinism
(`-ffp-contract=off` stays enabled).

## Credits and license

- Runtime: [SwitchGamesRecomp / Super Mario Bros. Wonder Recomp](https://github.com/BelmanteGu/SuperMarioWonderRecomp)
  by BelmanteGu (Projeto Belmante), MIT.
- Shader translation: Ryujinx's shader translator (Ryubing), MIT.
- Video decoding: [FFmpeg](https://ffmpeg.org/) (libavcodec, libavformat, libavutil, libswscale, libswresample).
- Opus decoding: [libopus](https://opus-codec.org/) (BSD-3-Clause).
- Like the upstream project, this port was written with a lot of AI assistance directed and tested by a human; the
  private NEX server, web dashboard, Linux launcher and online integration were built with free AI models and remain
  in testing phase.

MIT License, see [LICENSE](LICENSE). Third-party notices: [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md).

---

## En español

Port no oficial que ejecuta **tu propia copia** de Persona 4 Arena Ultimax (Nintendo Switch) de forma nativa en
**Linux/PC**. Este fork es **solo para Linux**. **No es un emulador**: el código AArch64 del juego se recompila
estáticamente desde el dump de Switch a C++ para la CPU del host, y el runtime compartido **SwitchGamesRecomp**
reimplementa los servicios de Switch, audio, entrada y **NVN sobre Vulkan**.

> [!IMPORTANT]
> **No se incluyen archivos del juego.** Este repositorio no contiene código, recursos, shaders, claves ni firmware
> del juego. Necesitas tu propia copia volcada legalmente (versión 1.0.0, probada con la de EE. UU.
> `010075A016A3A000`) y tu `prod.keys` (y `title.keys`). No se explica aquí cómo volcarlos; no pidas juegos ni claves.

> [!NOTE]
> **Multijugador / online:** incluye juego local y el **online propio del juego (menú RED / nn::nex)** mediante un
> servidor privado con panel web (`tools/p4au_dedicated_server.py`). El launcher configura `NX_NET_DNS`
> automáticamente; las salas, el NAT traversal y el combate P2P usan el online del propio juego. Ver
> [Online: menú RED del juego con servidor privado](#online-menú-red-del-juego-con-servidor-privado).

Persona 4 Arena Ultimax es © ATLUS / © SEGA, desarrollado por Arc System Works. Proyecto fan no oficial, sin
afiliación ni respaldo de ATLUS, SEGA, Arc System Works ni Nintendo.

### Capturas

La captura del launcher es del nuevo launcher de escritorio en Python y las del juego son frames reales volcados por
el build Linux (`NX_HEADLESS=1`, `NX_DUMP_FRAMES`); están en [`docs/media/p4au/`](docs/media/p4au/) y también en la
galería [`docs/media/p4au/index.html`](docs/media/p4au/index.html). Arriba se muestran el launcher y P4AU en ejecución
(título, menú principal, selección de capítulo del Modo Historia y apertura).

### Estado

- **Linux/PC:** funciona a 60 fps, con launcher gráfico que se abre sin compilar, instalación guiada desde ROM +
  `prod.keys` con el selector de archivos del sistema y dependencias con `sudo`, recompilación desde la interfaz y el
  online propio (menú RED) mediante un servidor NEX privado con panel web.
- **Android (móvil):** el online propio (menú RED) funciona en el teléfono contra el servidor NEX privado; el
  launcher incluye modo rendimiento reversible (`NX_SCENE_SCALE`, 50% por defecto), resoluciones de 480p a 1080p,
  controles táctiles ligeros (quads por botón, ~60 fps a 720p en Helio G99 / Mali-G57) y correcciones de estabilidad.
- **Online / servidor privado:** implementado y probado con dos clientes locales (sala, NAT traversal, selección y
  arranque de combate); sigue en **fase de prueba** para WAN/comunidad. Para reportar fallos usa
  [Issues](../../issues) con tu distribución de Linux/GPU, lo que pasó y el log `private/p4au/nx.log`.

### Cómo funciona el port

Es una **recompilación estática** de tu dump:

1. `prepare_pc.sh` importa el `.nsp`/`.xci` con tus claves a `private/p4au/` (ignorado por git), extrae los shaders,
   recompila los módulos `main` y `sdk` de AArch64 a C++ (`recomp/`) y traduce los shaders Maxwell a SPIR-V con el
   traductor de [Ryujinx](https://github.com/Ryubing/Ryujinx).
2. `build_pc.sh` compila ese C++ generado para el host (x86-64 en Linux) junto con el runtime y el código propio de
   P4AU (`games/p4au/`).
3. El runtime reimplementa servicios de Switch, audio (incluido `hwopus` con libopus y el AudioRenderer del SDK 12),
   entrada, películas (decodificación software H.264/AAC con **FFmpeg**) y NVN sobre **Vulkan**.
4. Todo lo derivado del juego o de tus claves queda en `private/` (ignorado por git) y no se publica.

**IA y fase de prueba:** el trabajo del **servidor NEX privado**, el **panel web**, el **launcher de Linux** y la
**integración del online** se desarrolló a partir del juego local usando **modelos de IA gratuitos**, dirigido y
probado por una persona. El port y sobre todo el online/servidor **siguen en fase de prueba**; puede haber errores.
El código es abierto bajo licencia MIT.

### El launcher (Linux/PC)

El launcher gráfico es `games/p4au/launcher/launcher.py`, un script Python que se abre directamente con `python3`:
**no hay que compilar el launcher**. Muestra un panel oscuro moderno (`dashboard.html` servido en localhost dentro de
una ventana Yad WebKit, o el navegador por defecto si no hay Yad) con secciones Jugar, Online, Cuenta, Instalar y
Compilar; los selectores de archivos y el progreso usan diálogos nativos (`zenity`/`kdialog`/`yad`; alternativa en
terminal). Guarda su configuración en `private/p4au/launcher.json`. Sin cuenta del servidor, cada instalación del PC
genera un PID genérico aleatorio de 62 bits (`0x4000000000000000 | 62 bits`, guardado como `local_pid` y exportado
como `NX_NEX_PID`) para que varios PC/teléfonos no choquen; si hay cuenta iniciada manda el PID de la cuenta.
`--terminal` conserva el menú antiguo.

Se arranca con:

```bash
bash games/p4au/tools/launcher_gui.sh

# opcional: añadirlo al menú de aplicaciones del escritorio
bash games/p4au/tools/install_launcher_desktop.sh
```

Acciones principales:

- **Jugar:** lanza el juego (si aún no está instalado, ofrece instalarlo). Configura el servidor privado con
  **Servidor NEX**, **NNCS 1** y **NNCS 2** (por defecto `127.0.0.1:8080`, `127.0.0.1:10025`, `127.0.0.2:10025`) y
  construye `NX_NET_DNS`. La cuenta del servidor es opcional y fija `NX_NEX_PID`. No hay un modo offline separado: si
  el servidor no responde, Arcade e Historia siguen disponibles dentro del juego.
- **Instalar juego (ROM + prod.keys):** pide solo la **ROM** (`.nsp`/`.xci`) y **prod.keys** con el selector de
  archivos del sistema (`title.keys` usa `prod.keys`). Comprueba las dependencias del sistema y, si faltan, pide tu
  contraseña de administrador (`sudo`) para instalar los paquetes necesarios para compilar en Linux; después descarga
  las herramientas de usuario, importa/prepara el juego y compila, con progreso y registro en
  `private/p4au/launcher_install.log`.
- **Compilar de nuevo** e **Instalar dependencias de compilación (sudo)** para recompilar o instalar dependencias
  explícitamente.
- **Configurar servidor**, **Elegir usuario**, **Cuenta del servidor**, **Probar conexión** (HTTP del NEX + probes UDP
  a ambos NNCS + MOTD) y **Abrir panel web**.

Al pulsar Jugar fija `NX_DATA_ROOT`, `NX_USER`, `NX_MEM_LIMIT_GB=10`, `NX_GPU=discrete`, `NX_FPS_CAP=60`,
`NX_SHOW_FPS=1`, `NX_HANDHELD=1`, `NX_LOG`, `NX_NET_DNS` y, si hay cuenta, `NX_NEX_PID`/`NX_NEX_TOKEN`, y sustituye su
proceso por el del juego (`execv`). La contraseña de la cuenta nunca se guarda; solo el token de sesión en
`launcher.json`.

El launcher de terminal (`games/p4au/tools/launcher.sh`) pide el mismo usuario/servidor/cuenta y lanza el juego igual.
El servidor y su panel se arrancan con `tools/p4au_dedicated_server.py` (ver
[docs/servidor-dedicado.md](docs/servidor-dedicado.md)).

### Online: menú RED del juego con servidor privado

Hay un solo tipo de online: el **menú RED (nn::nex)** del propio juego apuntando a un servidor privado. El servidor
es `tools/online_server.py`, envuelto por el servidor dedicado con panel web `tools/p4au_dedicated_server.py` (config
`private/p4au/dedicated_server.json`, panel `http://127.0.0.1:8081/`, estado público `/status`). Implementa
WebSocket/PRUDPLite/RMC, auth Kerberos, Secure Connection, MatchmakeExtension/MatchMaking, Ranking2,
MatchmakeReferee, DataStore + HTTP, NAT check NNCS y NAT Traversal; dos clientes pueden crear/unirse a una sala,
ponerse listos, elegir personaje/tipo/color y entrar al combate por UDP P2P directo. Las cuentas, sesiones, baneos,
DataStore, rankings, estadísticas de referee y auditoría se guardan en SQLite (`tools/p4au_store.py`); el panel
incluye cuentas/rankings/auditoría, página pública `/status`, métricas Prometheus `/api/metrics` y contador de RMC sin
manejar.

Cómo funciona, en resumen:

1. **Plano de control (`tools/online_server.py`, TCP `8080`)**: login del menú RED, salas, matchmaking,
   Ranking2/Referee, DataStore, API de cuentas y señalización NAT.
2. **NAT check (`NNCS`, UDP `10025/10125` en dos IPs distintas; `33334/33335` probes)**: los clientes descubren su
   endpoint UDP público y el servidor reenvía los `InitiateProbe`.
3. **Plano de combate (UDP P2P directo)**: cuando los probes NAT tienen éxito, los paquetes de estado van directos
   entre jugadores; el servidor ya no participa en la pelea.
4. **Comunidad (`tools/p4au_dedicated_server.py`, TCP `8081`)**: panel web, SQLite, cuentas, moderación, métricas,
   `/status` y backups de SQLite.

#### Abre tu propio servidor (comunidad / VPS)

Para Internet necesitas un host Linux con IP pública, idealmente **dos IPs públicas distintas** para NNCS (el NAT
check exige dos direcciones NNCS diferentes), y TCP `8080` + UDP `10025,10125,33334,33335` accesibles. En local
funciona directamente con `127.0.0.1` / `127.0.0.2`.

```bash
# 1) Instalar servidor (systemd + config + venv Python)
bash tools/install_dedicated_server.sh --root /opt/P4AU
sudo bash tools/install_dedicated_server.sh --systemd --root /opt/P4AU

# O con Docker Compose (host networking, volumen persistente /data)
docker compose -f tools/docker-compose.yml up -d --build

# 2) Editar /opt/P4AU/private/p4au/dedicated_server.json:
#    public_address = tu IP pública
#    nncs_ips       = ["IP_PUBLICA_1", "IP_PUBLICA_2"]
#    contraseña admin desde el panel web (se guarda como hash PBKDF2)
#    require_accounts = true cuando ya existan cuentas (opcional)

# 3) Validar configuración y ver puertos de firewall:
private/venv/bin/python tools/p4au_dedicated_server.py \
  --config /opt/P4AU/private/p4au/dedicated_server.json --check-config
private/venv/bin/python tools/p4au_dedicated_server.py --print-firewall

# 4) El servicio escucha NEX en :8080 y el panel en 127.0.0.1:8081
#    (mantenlo local / SSH / Cloudflare Access); estado público en /status
```

En el launcher **Configurar servidor** pon `Servidor NEX = IP_PUBLICA:8080`, `NNCS 1 = IP_PUBLICA_1:10025` y
`NNCS 2 = IP_PUBLICA_2:10025`, o exporta `NX_NET_DNS` a mano:

```bash
# Local (servidor + panel en el mismo equipo)
private/venv/bin/python tools/p4au_dedicated_server.py

NX_NET_DNS="nncs1-%.n.n.srv.nintendo.net=127.0.0.1:10025,nncs2-%.n.n.srv.nintendo.net=127.0.0.2:10025,*=127.0.0.1:8080" \
NX_USER=1 private/p4au/build/p4au
```

Cada jugador debe usar un `NX_USER` local distinto; si usa una cuenta del servidor, el launcher/CLI registra o inicia
sesión y el PID asignado se exporta como `NX_NEX_PID` (`require_accounts` lo hace obligatorio). Sin cuenta el runtime
mantiene el PID local como compatibilidad. `/api/community`, `/status` y `/api/health` son públicos; `/api/metrics`
es público en el puerto NEX y está protegido por la auth del panel en el puerto del panel. La API administrativa se
protege con la contraseña admin (guardada como hash PBKDF2) sobre HTTP Basic. Ver
[docs/servidor-dedicado.md](docs/servidor-dedicado.md) para la API de cuentas, SQLite, panel, despliegue
systemd/Docker, firewall, seguridad y notas Cloudflare/red, y [docs/online-privado.md](docs/online-privado.md) para el
protocolo NEX/RMC.

### Dependencias de Linux

Probado en Linux x86-64 con Vulkan 1.3. Paquetes del sistema necesarios:

| Dependencia | Para qué sirve |
| --- | --- |
| `clang` / `clang++`, `cmake` (3.25+), `ninja`, `pkg-config`, `patch`, `git`, `curl`, `tar`, `xz` | Herramientas de compilación y preparación |
| `SDL3` (desarrollo) | Ventana, entrada y audio del juego |
| Cargador Vulkan + cabeceras 1.4.357 (el script descarga las exactas en `private/third_party/`) | Runtime NVN → Vulkan |
| **FFmpeg (librerías de desarrollo)** (`libavcodec`, `libavformat`, `libavutil`, `libswscale`, `libswresample`) | **Dependencia de vídeo obligatoria:** decodifica las películas MP4 H.264/AAC de P4AU en Linux (se recomienda FFmpeg 6+) |
| Python 3 + `venv` (`capstone lz4 zstandard fonttools`) | Importador/recompilador y herramientas de shaders |
| `.NET SDK 10` + código del traductor de shaders Ryubing/Ryujinx | Traducción Maxwell → SPIR-V (lo descarga `setup_linux.sh`) |
| `libopus 1.5.2` | Decodificador de audio `hwopus` (lo descarga `setup_linux.sh`) |

Instala los paquetes del sistema con el gestor de tu distribución:

```bash
# Debian / Ubuntu (si tu versión no tiene libsdl3-dev, compila SDL3 desde fuentes, ver docs/BUILD.md)
sudo apt install build-essential clang cmake ninja-build pkg-config patch git curl tar xz-utils \
    python3 python3-venv libsdl3-dev libvulkan1 libvulkan-dev \
    libavcodec-dev libavformat-dev libavutil-dev libswscale-dev libswresample-dev spirv-tools

# Arch Linux / CachyOS / Manjaro
sudo pacman -S --needed base-devel clang cmake ninja pkgconf patch git curl tar xz \
    python sdl3 vulkan-icd-loader vulkan-headers ffmpeg spirv-tools

# Fedora (para códecs completos de FFmpeg puede que necesites ffmpeg-devel de RPM Fusion en vez de ffmpeg-free-devel)
sudo dnf install clang cmake ninja-build pkgconf-pkg-config patch git curl tar xz \
    python3 SDL3-devel vulkan-loader vulkan-devel ffmpeg-free-devel spirv-tools
```

O deja que el script de preparación detecte tu gestor de paquetes e instale las dependencias:

```bash
bash tools/setup_linux.sh --system   # instala paquetes del sistema (pide sudo) + herramientas privadas
```

Sin `--system` solo prepara las herramientas de usuario en `private/` (venv de Python, Vulkan-Headers 1.4.357,
libopus 1.5.2, .NET SDK 10.0.401 y el checkout de Ryubing) y comprueba que FFmpeg/SDL3 estén presentes:

```bash
bash tools/setup_linux.sh
```

**FFmpeg es obligatorio para compilar en Linux.** CMake lo localiza con `pkg-config` y se detiene con un mensaje claro
si faltan las librerías de desarrollo; sin ellas no se pueden decodificar las películas. Comprueba con:

```bash
pkg-config --modversion libavcodec libavformat libavutil libswscale libswresample
```

### Compilar y ejecutar en Linux

```bash
# Una vez: importa tu dump, recompila main/sdk y traduce shaders (~15.5 GB en private/p4au)
bash games/p4au/tools/prepare_pc.sh <prod.keys> <title.keys> <game.nsp>

# Compila p4au en private/p4au/build
bash games/p4au/tools/build_pc.sh

# Abre el launcher gráfico (Python, sin compilar)
bash games/p4au/tools/launcher_gui.sh
```

Si `private/p4au` ya está preparado, basta con `build_pc.sh` para recompilar. El ejecutable queda en
`private/p4au/build/p4au`; los datos/logs están en `private/p4au/`. Los flags
`NX_OPT3=ON` y `NX_LTO=ON` son opcionales y no tocan el determinismo de coma flotante (`-ffp-contract=off` sigue
activo).

### Créditos y licencia

- Runtime: [SwitchGamesRecomp / Super Mario Bros. Wonder Recomp](https://github.com/BelmanteGu/SuperMarioWonderRecomp)
  de BelmanteGu (Projeto Belmante), MIT.
- Traducción de shaders: traductor de shaders de Ryujinx (Ryubing), MIT.
- Decodificación de vídeo: [FFmpeg](https://ffmpeg.org/) (libavcodec, libavformat, libavutil, libswscale,
  libswresample).
- Decodificación Opus: [libopus](https://opus-codec.org/) (BSD-3-Clause).
- Como el proyecto original, este port se escribió con bastante asistencia de IA dirigida y probada por una persona;
  el servidor NEX privado, el panel web, el launcher de Linux y la integración del online se hicieron con modelos de
  IA gratuitos y siguen en fase de prueba.

Licencia MIT, ver [LICENSE](LICENSE). Avisos de terceros: [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md).
