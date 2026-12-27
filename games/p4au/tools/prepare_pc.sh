#!/usr/bin/env bash
# Prepare P4AU's PC data from the player's own dump: import the NSP/XCI with the keys, recompile main/sdk to C++,
# extract and translate the BNSH shaders to SPIR-V. Everything lands in private/p4au (gitignored; never share it or
# any build made from it).
#
# Usage: games/p4au/tools/prepare_pc.sh <prod.keys> <title.keys> <game.nsp|.xci> [update.nsp|.xci] [--skip-import]
#   --skip-import   reuse the existing private/p4au (only recomp/shaders)
# Needs: the host importer built (cmake -S android/importer -B private/build/importer && ninja -C ...),
#   the Python venv, .NET SDK 10, Vulkan-Headers/libopus and the Ryubing checkout in private/third_party
#   (bash tools/setup_linux.sh downloads all of them), FFmpeg dev libs for the later build, and `patch`.
set -euo pipefail
root="$(cd "$(dirname "$0")/../../.." && pwd)"
cd "$root"
P="$root/private/venv/bin/python"
keys="$1"; tkeys="$2"; nsp="$3"
shift 3
update=""; skipImport=0
while [ $# -gt 0 ]; do
    case "$1" in
        --skip-import) skipImport=1 ;;
        --update) if [ $# -lt 2 ]; then echo "falta la ruta de la update tras --update" >&2; exit 2; fi; update="$2"; shift ;;
        -*) echo "argumento desconocido: $1" >&2; exit 2 ;;
        *) if [ -z "$update" ]; then update="$1"; else echo "argumento extra: $1" >&2; exit 2; fi ;;
    esac
    shift
done
if [ -n "$update" ] && [ ! -f "$update" ]; then echo "no encuentro la actualizacion: $update" >&2; exit 2; fi
title=010075A016A3A000   # P4AU US (base 1.0.0 + title update 1.0.2)

# Free the old full extracted RomFS (~15 GB): the launcher reads the NSP/XCI in place.
if [ -d private/p4au/extract/romfs ]; then
    find private/p4au/extract/romfs -mindepth 1 -maxdepth 1 ! -name data -exec rm -rf {} +
    if [ -d private/p4au/extract/romfs/data ]; then
        find private/p4au/extract/romfs/data -mindepth 1 -maxdepth 1 ! -name shader -exec rm -rf {} +
    fi
fi

if [ "$skipImport" = 0 ]; then
    if [ ! -x private/build/importer/nximport ]; then
        CC=clang CXX=clang++ cmake -S android/importer -B private/build/importer -G Ninja
        ninja -C private/build/importer nximport
    fi
    echo "== import (base$( [ -n "$update" ] && echo ' + update 1.0.2' ); solo exefs y shaders; el juego se lee de las ROM sin duplicarlas, ~20 MB)"
    importer_args=(--exefs --shaders-only --title "$title" --out private/p4au "$keys" "$tkeys" "$nsp")
    [ -n "$update" ] && importer_args+=("$update")
    private/build/importer/nximport "${importer_args[@]}"
fi

echo "== recomp main (~25 s)"
$P -m recomp private/p4au/exefs/main private/p4au/gen/main --name main --base 0x4000000000
echo "== recomp sdk (~25 s)"
$P -m recomp private/p4au/exefs/sdk  private/p4au/gen/sdk  --name sdk  --base 0x4010000000

echo "== extract BNSH shaders"
$P games/p4au/tools/bnsh_shaders.py private/p4au/extract/romfs/data/shader private/p4au/shaders_extracted/bnsh

echo "== build the SPIR-V harness (.NET 10)"
export DOTNET_ROOT="$root/private/third_party/dotnet"
export PATH="$DOTNET_ROOT:$PATH" DOTNET_CLI_TELEMETRY_OPTOUT=1
dotnet build tools/maxwell/spirv_harness/SpirvHarness.csproj -c Release -m:2

echo "== translate shaders to SPIR-V (expect ~379 blocks, 0 failures for P4AU 1.0.2)"
H="$root/private/build/spirv_harness/bin/Release/net10.0/spirv_harness.dll"
dotnet "$H" --batch private/p4au/shaders_extracted --out private/p4au/spirv --jobs "$(nproc)" --no-val

echo "done. Build the PC binary with: games/p4au/tools/build_pc.sh"
