#!/usr/bin/env bash
# Add "P4AU Launcher" to the desktop application menu (no compilation needed).
set -euo pipefail
root="$(cd "$(dirname "$0")/../../.." && pwd)"
apps="${XDG_DATA_HOME:-$HOME/.local/share}/applications"
mkdir -p "$apps"
file="$apps/p4au-launcher.desktop"
cat > "$file" <<EOF
[Desktop Entry]
Type=Application
Name=Persona 4 Arena Ultimax
Comment=Instalar y jugar P4AU en Linux/PC
Exec=env bash "$root/games/p4au/tools/launcher_gui.sh"
Icon=applications-games
Terminal=false
Categories=Game;
StartupNotify=true
EOF
chmod +x "$file"
if command -v update-desktop-database >/dev/null 2>&1; then
    update-desktop-database "$apps" >/dev/null 2>&1 || true
fi
echo "Acceso directo creado: $file"
echo "Ya puedes buscar 'Persona 4 Arena Ultimax' en tu menú de aplicaciones."
