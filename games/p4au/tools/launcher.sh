#!/usr/bin/env bash
# P4AU PC Launcher: elige usuario y servidor privado, y lanza el juego.
# Si el servidor no esta disponible, Arcade e Historia siguen jugandose dentro del juego.
# Requiere: bash y el binario compilado (private/p4au/build/p4au).
set -euo pipefail

ROOT="$(cd "$(dirname "$0")/../../.." && pwd)"
EXE="$ROOT/private/p4au/build/p4au"
DATA_ROOT="$ROOT/private/p4au"
USERS_FILE="$DATA_ROOT/users.txt"
DEFAULT_SERVER="189.49.111.202:8080"
DEFAULT_NNCS1="189.49.111.202:10025"
DEFAULT_NNCS2="189.49.111.202:10025"

export NX_DATA_ROOT="$DATA_ROOT"
export NX_MEM_LIMIT_GB=10
export NX_GPU=discrete
export NX_FPS_CAP=60
export NX_SHOW_FPS="${NX_SHOW_FPS:-1}"
export NX_HANDHELD=1
export NX_LOG="$DATA_ROOT/nx.log"

echo "================================================="
echo "   P4AU PC Launcher"
echo "================================================="
echo ""

# ---- Elegir usuario ----
echo "Usuarios disponibles en users.txt:"
mapfile -t USERS < <(awk '{print $2}' "$USERS_FILE" 2>/dev/null | grep -v '^$' || true)
if [ ${#USERS[@]} -eq 0 ]; then
    read -r -p "No hay usuarios locales. Nombre del primero [Jugador]: " NEW_USER
    NEW_USER="${NEW_USER:-Jugador}"
    NEW_USER="${NEW_USER:0:31}"
    mkdir -p "$DATA_ROOT"
    printf '4e584855534552310000000000000001 %s\n' "$NEW_USER" > "$USERS_FILE"
    USERS=("$NEW_USER")
fi

for i in "${!USERS[@]}"; do
    echo "  $((i+1))) ${USERS[$i]}"
done
echo ""
read -p "Elige tu usuario [1-${#USERS[@]}]: " USER_CHOICE
USER_CHOICE="${USER_CHOICE:-1}"
if ! [[ "$USER_CHOICE" =~ ^[0-9]+$ ]] || [ "$USER_CHOICE" -lt 1 ] || [ "$USER_CHOICE" -gt "${#USERS[@]}" ]; then
    USER_CHOICE=1
fi
USER_NAME="${USERS[$((USER_CHOICE-1))]}"
export NX_USER="$USER_CHOICE"

echo ""
echo "Usuario: $USER_NAME (NX_USER=$NX_USER)"
echo ""

# ---- Servidor privado (siempre configurado; el juego decide si usar RED o Arcade/Historia) ----
echo "El servidor dedicado debe estar levantado:"
echo "  private/venv/bin/python tools/p4au_dedicated_server.py"
echo "  Panel web: http://127.0.0.1:8081/"
echo ""
read -p "Servidor NEX (ip:puerto) [$DEFAULT_SERVER]: " SERVER
SERVER="${SERVER:-$DEFAULT_SERVER}"
read -p "NNCS 1 (ip:puerto) [$DEFAULT_NNCS1]: " NNCS1
NNCS1="${NNCS1:-$DEFAULT_NNCS1}"
read -p "NNCS 2 (ip:puerto) [$DEFAULT_NNCS2]: " NNCS2
NNCS2="${NNCS2:-$DEFAULT_NNCS2}"
export NX_NET_DNS="nncs1-%.n.n.srv.nintendo.net=${NNCS1},nncs2-%.n.n.srv.nintendo.net=${NNCS2},*=${SERVER}"

unset NX_NEX_PID NX_NEX_TOKEN
echo ""
read -p "Cuenta del servidor (opcional, Enter para omitir) - usuario: " ACC_USER
if [ -n "${ACC_USER:-}" ]; then
    read -r -s -p "Clave de la cuenta: " ACC_PASS
    echo ""
    ACCOUNT_CLI="$ROOT/tools/p4au_account.py"
    if [ -x "$ROOT/private/venv/bin/python" ]; then
        ACCOUNT_PY="$ROOT/private/venv/bin/python"
    else
        ACCOUNT_PY="$(command -v python3)"
    fi
    read -p "Pulsa ENTER para iniciar sesion o escribe 'r' para registrar: " ACC_MODE
    if [ "${ACC_MODE:-}" = "r" ]; then
        ACC_OUT="$("$ACCOUNT_PY" "$ACCOUNT_CLI" --server "$SERVER" register "$ACC_USER" "$ACC_PASS" --nickname "$USER_NAME" 2>/dev/null || true)"
    else
        ACC_OUT="$("$ACCOUNT_PY" "$ACCOUNT_CLI" --server "$SERVER" login "$ACC_USER" "$ACC_PASS" 2>/dev/null || true)"
    fi
    if [ -n "$ACC_OUT" ]; then
        export NX_NEX_PID="$(printf '%s' "$ACC_OUT" | awk '{print $1}')"
        export NX_NEX_TOKEN="$(printf '%s' "$ACC_OUT" | awk '{print $2}')"
        echo "  Cuenta iniciada: PID $NX_NEX_PID"
    else
        echo "  Aviso: no se pudo iniciar la cuenta; se usara el PID generico local."
    fi
fi
if [ -z "${NX_NEX_PID:-}" ]; then
    export NX_NEX_PID="$(python3 "$ROOT/games/p4au/launcher/launcher.py" --print-local-pid 2>/dev/null || true)"
    [ -n "${NX_NEX_PID:-}" ] && echo "  PID generico local: $NX_NEX_PID"
fi

echo ""
echo "  (Cada jugador debe usar un usuario DISTINTO)"
echo "  Servidor: $SERVER | NNCS1: $NNCS1 | NNCS2: $NNCS2"
echo "  Para online: RED -> Combate contra jugador. Sin conexion: Arcade o Historia."
echo ""
echo "Lanzando P4AU..."
echo "  Ejecutable: $EXE"
echo "  Datos:      $DATA_ROOT"
echo "  Usuario:    $USER_NAME (NX_USER=$NX_USER)"
echo ""

if [ ! -x "$EXE" ]; then
    echo "ERROR: No se encontró el ejecutable en $EXE"
    echo "Compila primero: bash games/p4au/tools/build_pc.sh"
    exit 1
fi

exec "$EXE"
