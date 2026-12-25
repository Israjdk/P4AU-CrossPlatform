#!/usr/bin/env bash
# P4AU graphical launcher (Python, no compilation needed).
# Opens native desktop dialogs (zenity/kdialog/yad; terminal fallback) to install the game from ROM + prod.keys,
# compile/reinstall, configure the private server/account and play.
set -euo pipefail
root="$(cd "$(dirname "$0")/../../.." && pwd)"

# If DISPLAY points at a dead local X server (e.g. a test :99), use the first live local X socket when available.
x_alive() {
    local d="${1:-}"
    case "$d" in
        :*)
            local n="${d#:}"
            n="${n%%.*}"
            case "$n" in ''|*[!0-9]*) return 1 ;; esac
            [ -S "/tmp/.X11-unix/X$n" ]
            ;;
        '') return 1 ;;
        *) return 0 ;;
    esac
}
if [ -z "${WAYLAND_DISPLAY:-}" ] && ! x_alive "${DISPLAY:-}"; then
    for sock in /tmp/.X11-unix/X*; do
        [ -S "$sock" ] || continue
        export DISPLAY=":${sock##*/X}"
        break
    done
fi

if ! command -v python3 >/dev/null 2>&1; then
    echo "ERROR: python3 no está instalado. Instálalo con el gestor de paquetes de tu distribución." >&2
    exit 1
fi
exec python3 "$root/games/p4au/launcher/launcher.py" "$@"
