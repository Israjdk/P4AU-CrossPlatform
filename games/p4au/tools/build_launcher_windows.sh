#!/usr/bin/env bash
# Cross-compila el launcher nativo de Windows (C# WinForms, .NET 10, .exe autocontenido) desde Linux.
# Salida por defecto: private/p4au/launcher/P4AU-Launcher.exe
set -euo pipefail
root="$(cd "$(dirname "$0")/../../.." && pwd)"
cd "$root"
out="${1:-$root/private/p4au/launcher}"
dotnet="$root/private/third_party/dotnet/dotnet"
if [ ! -x "$dotnet" ]; then
    if command -v dotnet >/dev/null 2>&1; then
        dotnet="$(command -v dotnet)"
    else
        echo "No se encontro .NET SDK 10 (private/third_party/dotnet o dotnet en PATH)." >&2
        exit 1
    fi
fi
mkdir -p "$out"
"$dotnet" publish games/p4au/launcher/windows/P4AuLauncher.csproj -c Release -r win-x64 \
    --self-contained true -p:PublishSingleFile=true -p:IncludeNativeLibrariesForSelfExtract=true \
    -p:EnableWindowsTargeting=true -o "$out"
echo "OK: $out/P4AU-Launcher.exe"
