#!/usr/bin/env bash
# Linux (x86-64) build setup for the P4AU port. Everything user-space goes under private/ (gitignored):
#   - Python venv with the recompiler / shader-tool dependencies (capstone lz4 zstandard fonttools)
#   - Vulkan-Headers 1.4.357 (needed by runtime/src/vk_gen.h)
#   - libopus 1.5.2 (hwopus audio decoder)
#   - .NET SDK 10.0.401 (Maxwell -> SPIR-V shader translator harness)
#   - Ryubing/Ryujinx shader translator source (commit a82350bb77, MIT)
#
# System packages (clang, cmake, ninja, pkg-config, SDL3, Vulkan loader, FFmpeg dev libs, patch, python3-venv,
# curl, tar, zenity): --system installs them with apt, pacman or dnf (asks for sudo only if not root), then
# prepares the private tools. --system-only installs only the system packages (used by the launcher with sudo),
# --check-system / --check-private report what is missing for the launcher.
#
# Usage: tools/setup_linux.sh [--system | --system-only | --private-only | --check-system | --check-private]
set -euo pipefail
root="$(cd "$(dirname "$0")/.." && pwd)"
tp="$root/private/third_party"

installSystem=0
systemOnly=0
checkSystem=0
checkPrivate=0
for arg in "$@"; do
    case "$arg" in
        --system) installSystem=1 ;;
        --system-only) installSystem=1; systemOnly=1 ;;
        --private-only) ;;
        --check-system) checkSystem=1 ;;
        --check-private) checkPrivate=1 ;;
        -h|--help)
            sed -n '2,16p' "$0" | sed 's/^# \{0,1\}//'
            exit 0
            ;;
        *)
            echo "Opción desconocida: $arg" >&2
            exit 2
            ;;
    esac
done

run_as_root() {
    if [ "$(id -u)" -eq 0 ]; then
        "$@"
    elif command -v sudo >/dev/null 2>&1; then
        sudo "$@"
    else
        echo "Se necesitan permisos de root (sudo no está disponible). Instala estas dependencias manualmente:" >&2
        echo "  clang cmake ninja-build pkg-config patch git curl tar xz-utils python3-venv zenity" >&2
        echo "  SDL3 (libsdl3-dev), Vulkan loader + headers, y FFmpeg dev (libavcodec/libavformat/libavutil/libswscale/libswresample)" >&2
        exit 1
    fi
}

install_system_packages() {
    echo "== Dependencias del sistema"
    if command -v apt-get >/dev/null 2>&1; then
        run_as_root apt-get update
        run_as_root apt-get install -y build-essential clang cmake ninja-build pkg-config patch git curl tar xz-utils \
            python3 python3-venv zenity libsdl3-dev libvulkan1 libvulkan-dev \
            libavcodec-dev libavformat-dev libavutil-dev libswscale-dev libswresample-dev spirv-tools
    elif command -v pacman >/dev/null 2>&1; then
        run_as_root pacman -S --needed --noconfirm base-devel clang cmake ninja pkgconf patch git curl tar xz \
            python zenity sdl3 vulkan-icd-loader vulkan-headers ffmpeg spirv-tools
    elif command -v dnf >/dev/null 2>&1; then
        run_as_root dnf install -y clang cmake ninja-build pkgconf-pkg-config patch git curl tar xz \
            python3 zenity SDL3-devel vulkan-loader vulkan-devel ffmpeg-free-devel spirv-tools
    else
        echo "No reconozco el gestor de paquetes (apt, pacman o dnf). Instala las dependencias a mano (ver README)." >&2
        exit 1
    fi
}

check_system_deps() {
    local missing=()
    for tool in clang clang++ cmake ninja pkg-config patch git curl tar xz python3; do
        command -v "$tool" >/dev/null 2>&1 || missing+=("$tool")
    done
    if ! command -v pkg-config >/dev/null 2>&1 || ! pkg-config --exists libavcodec libavformat libavutil libswscale libswresample; then
        missing+=("FFmpeg dev (libavcodec, libavformat, libavutil, libswscale, libswresample)")
    fi
    if command -v pkg-config >/dev/null 2>&1 && ! pkg-config --exists sdl3; then
        missing+=("SDL3 (libsdl3-dev / sdl3; o compílala y pasa -DCMAKE_PREFIX_PATH)")
    fi
    if ! (ldconfig -p 2>/dev/null | grep -q 'libvulkan\.so\.1') \
        && [ ! -f /usr/lib/libvulkan.so.1 ] && [ ! -f /usr/lib/x86_64-linux-gnu/libvulkan.so.1 ] \
        && ! (command -v pkg-config >/dev/null 2>&1 && pkg-config --exists vulkan); then
        missing+=("Vulkan loader/driver del sistema (libvulkan1 + driver Vulkan 1.3)")
    fi
    if [ "${#missing[@]}" -gt 0 ]; then
        for m in "${missing[@]}"; do echo "$m"; done
        return 1
    fi
    return 0
}

check_private_deps() {
    local missing=()
    [ -x "$root/private/venv/bin/python" ] || missing+=("Python venv en private/venv")
    if [ -x "$root/private/venv/bin/python" ]; then
        "$root/private/venv/bin/python" -c "import capstone, lz4, zstandard, fontTools" >/dev/null 2>&1 \
            || missing+=("dependencias Python del venv (capstone, lz4, zstandard, fonttools)")
    fi
    [ -d "$tp/Vulkan-Headers-1.4.357/include/vulkan" ] || missing+=("Vulkan-Headers 1.4.357 en private/third_party")
    [ -f "$tp/opus-1.5.2/CMakeLists.txt" ] || missing+=("libopus 1.5.2 en private/third_party")
    [ -x "$tp/dotnet/dotnet" ] || missing+=(".NET SDK 10 en private/third_party/dotnet")
    [ -f "$tp/ryubing/src/Ryujinx.Graphics.Shader/Ryujinx.Graphics.Shader.csproj" ] \
        || missing+=("Ryubing/Ryujinx shader translator en private/third_party/ryubing")
    if [ "${#missing[@]}" -gt 0 ]; then
        for m in "${missing[@]}"; do echo "$m"; done
        return 1
    fi
    return 0
}

if [ "$checkSystem" = 1 ]; then
    if missing="$(check_system_deps)"; then
        echo "Sistema OK"
        exit 0
    else
        echo "$missing"
        exit 1
    fi
fi
if [ "$checkPrivate" = 1 ]; then
    if missing="$(check_private_deps)"; then
        echo "Herramientas privadas OK"
        exit 0
    else
        echo "$missing"
        exit 1
    fi
fi

if [ "$installSystem" = 1 ]; then
    install_system_packages
    if [ "$systemOnly" = 1 ]; then
        echo "Dependencias del sistema instaladas."
        exit 0
    fi
fi

mkdir -p "$tp"
cd "$tp"

echo "== Python venv (recomp / shaders)"
if [ ! -x "$root/private/venv/bin/python" ]; then
    python3 -m venv "$root/private/venv"
    "$root/private/venv/bin/python" -m pip install -q --upgrade pip || true
fi
if ! "$root/private/venv/bin/python" -c "import capstone, lz4, zstandard, fontTools" >/dev/null 2>&1; then
    wheel_dir="$root/private/third_party/wheels-linux"
    if [ -d "$wheel_dir" ] && ls "$wheel_dir"/*.whl >/dev/null 2>&1; then
        "$root/private/venv/bin/python" -m pip install -q --no-index --find-links "$wheel_dir" \
            capstone lz4 zstandard fonttools \
            || "$root/private/venv/bin/python" -m pip install -q capstone lz4 zstandard fonttools
    else
        "$root/private/venv/bin/python" -m pip install -q capstone lz4 zstandard fonttools
    fi
fi

echo "== Vulkan-Headers 1.4.357"
if [ ! -d Vulkan-Headers-1.4.357/include/vulkan ]; then
    curl -fsSL https://github.com/KhronosGroup/Vulkan-Headers/archive/refs/tags/v1.4.357.tar.gz | tar -xz
fi

echo "== libopus 1.5.2"
if [ ! -f opus-1.5.2/CMakeLists.txt ]; then
    curl -fsSL -o opus.tar.gz https://downloads.xiph.org/releases/opus/opus-1.5.2.tar.gz
    tar -xzf opus.tar.gz
    rm -f opus.tar.gz
fi

echo "== .NET SDK 10.0.401"
if [ ! -x dotnet/dotnet ]; then
    mkdir -p dotnet
    curl -fsSL https://builds.dotnet.microsoft.com/dotnet/Sdk/10.0.401/dotnet-sdk-10.0.401-linux-x64.tar.gz | tar -xz -C dotnet
fi

echo "== Ryubing / Ryujinx shader translator (a82350bb77)"
if [ ! -f ryubing/src/Ryujinx.Graphics.Shader/Ryujinx.Graphics.Shader.csproj ]; then
    mkdir -p ryubing
    curl -fsSL https://codeberg.org/Software_arch/Ryubing/archive/a82350bb77.tar.gz | tar -xz -C ryubing --strip-components=1
fi

echo "== Comprobando dependencias del sistema"
if missing="$(check_system_deps)"; then
    echo "Dependencias del sistema OK (incluido FFmpeg)."
else
    echo "AVISO: faltan dependencias del sistema:"
    while IFS= read -r m; do echo "  - $m"; done <<< "$missing"
    echo "Ejecuta: bash tools/setup_linux.sh --system"
    echo "(o instala los paquetes equivalentes de tu distribución; ver README)."
fi

echo "Listo. Siguientes pasos:"
echo "  bash tools/setup_linux.sh"
echo "  bash games/p4au/tools/launcher_gui.sh   (o: python3 games/p4au/launcher/launcher.py)"
