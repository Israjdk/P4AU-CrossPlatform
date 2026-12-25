#!/usr/bin/env bash
# Install / configure the P4AU dedicated server on a Linux host.
#
# Usage:
#   bash tools/install_dedicated_server.sh [--systemd] [--root /opt/P4AU] [--user p4au]
#   bash tools/install_dedicated_server.sh --check
#   bash tools/install_dedicated_server.sh --firewall
#
# The script never copies game/private data anywhere; it only prepares the Python environment,
# the SQLite/datastore directories, an optional config file and (with --systemd) a unit file.
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "$0")" && pwd)"
REPO="$(cd "$SCRIPT_DIR/.." && pwd)"
ROOT="$REPO"
USER_NAME="p4au"
DO_SYSTEMD=0

while [ $# -gt 0 ]; do
    case "$1" in
        --systemd) DO_SYSTEMD=1; shift ;;
        --root) ROOT="$2"; shift 2 ;;
        --user) USER_NAME="$2"; shift 2 ;;
        --check)
            PY="$REPO/private/venv/bin/python"
            [ -x "$PY" ] || PY="$(command -v python3)"
            exec "$PY" "$SCRIPT_DIR/p4au_dedicated_server.py" --config "$REPO/private/p4au/dedicated_server.json" --check-config
            ;;
        --firewall)
            PY="$REPO/private/venv/bin/python"
            [ -x "$PY" ] || PY="$(command -v python3)"
            exec "$PY" "$SCRIPT_DIR/p4au_dedicated_server.py" --config "$REPO/private/p4au/dedicated_server.json" --print-firewall
            ;;
        -h|--help)
            sed -n '2,14p' "$0" | sed 's/^# \{0,1\}//'
            exit 0
            ;;
        *) echo "Opción desconocida: $1" >&2; exit 2 ;;
    esac
done

PY="$REPO/private/venv/bin/python"
if [ ! -x "$PY" ]; then
    echo "No existe private/venv. Creando un venv para el servidor..."
    python3 -m venv "$REPO/private/venv"
    "$REPO/private/venv/bin/pip" install --upgrade pip
    "$REPO/private/venv/bin/pip" install -r "$SCRIPT_DIR/requirements-dedicated.txt"
    PY="$REPO/private/venv/bin/python"
fi

"$PY" -c "import anynet, Crypto, nintendo.nex" 2>/dev/null || {
    echo "Instalando dependencias del servidor en private/venv..."
    "$REPO/private/venv/bin/pip" install -r "$SCRIPT_DIR/requirements-dedicated.txt"
}

mkdir -p "$ROOT/private/p4au/online_datastore"
chmod 700 "$ROOT/private/p4au" || true
if [ ! -f "$ROOT/private/p4au/dedicated_server.json" ]; then
    echo "Creando configuración inicial en $ROOT/private/p4au/dedicated_server.json"
    cat > "$ROOT/private/p4au/dedicated_server.json" <<'JSON'
{
  "server_name": "P4AU Community Server",
  "motd": "Bienvenido al servidor privado de la comunidad. Entra en RED > Combate contra jugador.",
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
  "admin_bind": "127.0.0.1",
  "admin_port": 8081,
  "admin_password": "",
  "admin_password_hash": ""
}
JSON
    chmod 600 "$ROOT/private/p4au/dedicated_server.json"
fi

echo
echo "Comprobando configuración:"
"$PY" "$SCRIPT_DIR/p4au_dedicated_server.py" --config "$ROOT/private/p4au/dedicated_server.json" --check-config || true

if [ "$DO_SYSTEMD" = "1" ]; then
    if [ "$(id -u)" != "0" ]; then
        echo "ERROR: --systemd requiere root (sudo)." >&2
        exit 1
    fi
    if ! id "$USER_NAME" >/dev/null 2>&1; then
        useradd --system --home-dir "$ROOT" --shell /usr/sbin/nologin "$USER_NAME"
    fi
    chown -R "$USER_NAME:$USER_NAME" "$ROOT/private" 2>/dev/null || true
    UNIT=/etc/systemd/system/p4au-dedicated.service
    sed -e "s|/opt/P4AU|$ROOT|g" -e "s/^User=.*/User=$USER_NAME/" -e "s/^Group=.*/Group=$USER_NAME/" \
        "$SCRIPT_DIR/p4au-dedicated.service" > "$UNIT"
    systemctl daemon-reload
    systemctl enable --now p4au-dedicated
    systemctl --no-pager status p4au-dedicated || true
else
    echo
    echo "Siguiente paso: edita $ROOT/private/p4au/dedicated_server.json (public_address y dos nncs_ips públicas),"
    echo "define admin_password desde el panel o con hash, y arranca:"
    echo "  $REPO/private/venv/bin/python tools/p4au_dedicated_server.py --config $ROOT/private/p4au/dedicated_server.json"
    echo "Para systemd: sudo bash tools/install_dedicated_server.sh --systemd --root $ROOT"
fi
