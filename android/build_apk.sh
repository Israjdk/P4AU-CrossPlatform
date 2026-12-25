#!/usr/bin/env bash
# Build the P4AU Android APK: cmake (NDK) -> libp4au.so -> aapt2 -> javac/d8 -> zipalign -> apksigner.
# Needs the Android SDK (ANDROID_HOME, default private/third_party/android-sdk) with NDK 28.2.13676358 and
# build-tools 35.0.0, a JDK (JAVA_HOME, default private/third_party/jdk), Vulkan headers 1.4.357 (VULKAN_SDK with
# Include/, default private/third_party/vk-android), cmake and ninja.
# Usage: android/build_apk.sh [--abis arm64-v8a[,x86_64]] [--nce] [--install]
#   --abis    default arm64-v8a; add x86_64 for the emulator (--nce is arm64-only)
#   --nce     native execution (CMake NX_NCE=ON): the APK holds no game code and runs the exefs of the player's dump
#             (build in private/p4au/ba_nce, APK in private/p4au/apk_nce)
#   --install install with adb
# LAUNCHER_ONLY=1 builds without libp4au.so (the UI/import can be tried, Play cannot start the game).
# Shaders under private/p4au/spirv are packed as assets/spirv.zip (private use only; derived from the player's dump).
# No game data, keys or dump content goes into the APK.
set -euo pipefail
root="$(cd "$(dirname "$0")/.." && pwd)"
game=p4au
priv="$root/private/$game"
abis="arm64-v8a"
install=0
nce=0
while [ $# -gt 0 ]; do
    case "$1" in
        --abis) abis="$2"; shift 2 ;;
        --nce) nce=1; shift ;;
        --install) install=1; shift ;;
        *) echo "unknown argument: $1" >&2; exit 2 ;;
    esac
done
tp="$root/private/third_party"
sdk="${ANDROID_HOME:-$([ -d "$tp/android-sdk" ] && echo "$tp/android-sdk" || echo "$HOME/Android/Sdk")}"
[ -d "$sdk" ] || { echo "Android SDK not found (set ANDROID_HOME)" >&2; exit 1; }
ndk="$sdk/ndk/28.2.13676358"
bt="$sdk/build-tools/35.0.0"
jar="$sdk/platforms/android-35/android.jar"
if [ -z "${JAVA_HOME:-}" ] && [ -d "$tp/jdk" ]; then JAVA_HOME="$tp/jdk"; export JAVA_HOME; fi
[ -n "${JAVA_HOME:-}" ] && [ -x "$JAVA_HOME/bin/javac" ] && export PATH="$JAVA_HOME/bin:$PATH"
out="$priv/apk"; [ "$nce" = 1 ] && out="$priv/apk_nce"
host="$(uname -s | tr '[:upper:]' '[:lower:]')-x86_64"
export VULKAN_SDK="${VULKAN_SDK:-$([ -d "$tp/vk-android" ] && echo "$tp/vk-android" || true)}"
[ -n "$VULKAN_SDK" ] && [ -d "$VULKAN_SDK/Include" ] || { echo "VULKAN_SDK/Include (Vulkan headers 1.4.357) not found" >&2; exit 1; }
llvm="$ndk/toolchains/llvm/prebuilt/$host/bin"
nceFlag=OFF; [ "$nce" = 1 ] && nceFlag=ON

launcher="$root/games/$game"
manifest="$launcher/AndroidManifest.xml"
minapi=29

# Native build, one build directory per ABI.
IFS=',' read -ra abiList <<< "$abis"
buildOf() {
    if [ "$nce" = 1 ]; then echo "$priv/ba_nce"
    elif [ "$1" = arm64-v8a ]; then echo "$priv/ba"
    else echo "$priv/ba_$1"; fi
}
for abi in "${abiList[@]}"; do
    if [ "$nce" = 1 ] && [ "$abi" != arm64-v8a ]; then echo "--nce is arm64-only (NX_NCE needs an AArch64 host)" >&2; exit 2; fi
    build="$(buildOf "$abi")"
    if [ ! -f "$build/build.ninja" ]; then
        cmake -S "$root" -B "$build" -G Ninja -DCMAKE_BUILD_TYPE=Release \
            -DCMAKE_TOOLCHAIN_FILE="$ndk/build/cmake/android.toolchain.cmake" \
            -DANDROID_ABI="$abi" -DANDROID_PLATFORM=android-29 -DANDROID_STL=c++_static \
            -DNX_GAME="$game" -DNX_NCE="$nceFlag"
    fi
    targets=("$game")
    if [ "$abi" = arm64-v8a ]; then targets+=("${game}import"); fi
    echo "== build $game ($abi, NX_NCE=$nceFlag): ${targets[*]}"
    cmake --build "$build" --target "${targets[@]}"
done

# Package native libraries.
rm -rf "$out"
for abi in "${abiList[@]}"; do
    build="$(buildOf "$abi")"
    mkdir -p "$out/lib/$abi"
    if [ "${LAUNCHER_ONLY:-0}" != 1 ]; then
        "$llvm/llvm-strip" --strip-unneeded -o "$out/lib/$abi/lib$game.so" "$build/lib$game.so"
    fi
done
if [ "${LAUNCHER_ONLY:-0}" != 1 ]; then
    build="$(buildOf arm64-v8a)"
    if [ -f "$build/lib${game}import.so" ]; then
        "$llvm/llvm-strip" --strip-unneeded -o "$out/lib/arm64-v8a/lib${game}import.so" "$build/lib${game}import.so"
    fi
    harness="$root/private/build/spirv_harness_android/libspirvharness.so"
    if [ -f "$harness" ]; then
        "$llvm/llvm-strip" --strip-unneeded -o "$out/lib/arm64-v8a/libspirvharness.so" "$harness"
    else
        echo "WARNING: no $harness: on-device shader translation is unavailable (PC-side SPIR-V still works)"
    fi
    if [ -d "$build/adrenotools/src/hook" ]; then
        for h in libhook_impl.so libmain_hook.so libfile_redirect_hook.so libgsl_alloc_hook.so; do
            [ -f "$build/adrenotools/src/hook/$h" ] && \
                "$llvm/llvm-strip" --strip-unneeded -o "$out/lib/arm64-v8a/$h" "$build/adrenotools/src/hook/$h"
        done
    fi
fi

# Resources: shared android/res plus games/p4au/icon/res; the manifest copy names the icon.
"$bt/aapt2" compile --dir "$root/android/res" -o "$out/res.zip"
resZips=("$out/res.zip")
iconRes="$launcher/icon/res"
[ -d "$iconRes" ] || iconRes="$priv/icon/res"
if [ -d "$iconRes" ]; then
    "$bt/aapt2" compile --dir "$iconRes" -o "$out/icon.zip"
    resZips+=("$out/icon.zip")
    sed 's/<application/<application android:icon="@mipmap\/ic_launcher"/' "$manifest" > "$out/AndroidManifest.xml"
    manifest="$out/AndroidManifest.xml"
fi

# Assets: translated shaders as assets/spirv.zip with their id (never committed; derived from the player's dump).
st="$out/stage"; mkdir -p "$st/assets"
spirv="$priv/spirv"
if [ -f "$spirv/results.tsv" ]; then
    python3 -I - "$spirv" "$st/assets/spirv.zip" "$st/assets/spirv.id" <<'PY'
import hashlib, os, sys, zipfile
src, dst, idf = sys.argv[1:4]
names = sorted(n for n in os.listdir(src) if n.endswith('.spv') or n == 'results.tsv')
h = hashlib.sha256()
with zipfile.ZipFile(dst, 'w', zipfile.ZIP_DEFLATED, compresslevel=6) as z:
    for n in names:
        data = open(os.path.join(src, n), 'rb').read()
        h.update(n.encode() + b'\0' + data)
        z.writestr(n, data)
open(idf, 'w').write(h.hexdigest()[:16] + '\n')
print(f'spirv.zip: {len(names)} files, {os.path.getsize(dst) / 1e6:.1f} MB, id {h.hexdigest()[:16]}')
PY
fi
"$bt/aapt2" link -o "$out/base.apk" -I "$jar" --manifest "$manifest" -A "$st/assets" "${resZips[@]}"

# Java launcher (games/p4au/java): javac against android.jar, d8 to classes.dex.
javaDir="$launcher/java"
command -v javac >/dev/null || { echo "a JDK is needed for $javaDir (set JAVA_HOME)" >&2; exit 1; }
mkdir -p "$st/gen" "$st/classes" "$st/dex"
find "$javaDir" "$st/gen" -name '*.java' > "$st/sources.txt"
javac -nowarn -encoding UTF-8 --release 11 -cp "$jar" -d "$st/classes" @"$st/sources.txt"
(cd "$st/classes" && find . -name '*.class' > ../classes.txt && "$bt/d8" --release --min-api "$minapi" --lib "$jar" --output "$st/dex" @../classes.txt)
python3 - "$out/base.apk" "$st/dex/classes.dex" <<'PY'
import sys, zipfile
apk, dex = sys.argv[1:3]
with zipfile.ZipFile(apk, 'a', zipfile.ZIP_DEFLATED, compresslevel=9) as z:
    z.write(dex, 'classes.dex')
PY

# Native libraries.
if [ -d "$out/lib" ]; then
    (cd "$out" && find lib -type f > libfiles.txt && python3 - base.apk libfiles.txt <<'PY'
import sys, zipfile
apk, lst = sys.argv[1:3]
with zipfile.ZipFile(apk, 'a', zipfile.ZIP_DEFLATED, compresslevel=9) as z:
    for line in open(lst):
        p = line.strip()
        if p: z.write(p, p)
PY
    rm -f libfiles.txt)
fi

# Sign with the debug keystore (created on first use).
ks="$HOME/.android/debug.keystore"
if [ ! -f "$ks" ]; then
    mkdir -p "$HOME/.android"
    keytool -genkeypair -keystore "$ks" -storepass android -keypass android -alias androiddebugkey \
        -keyalg RSA -keysize 2048 -validity 10000 -dname "CN=Android Debug,O=Android,C=US" >/dev/null
fi
"$bt/zipalign" -f -p 4 "$out/base.apk" "$out/aligned.apk"
"$bt/apksigner" sign --ks "$ks" --ks-pass pass:android --key-pass pass:android --out "$out/$game.apk" "$out/aligned.apk"
"$bt/apksigner" verify "$out/$game.apk"
echo "APK: $out/$game.apk ($(du -h "$out/$game.apk" | cut -f1))"

if [ "$install" = 1 ]; then "$sdk/platform-tools/adb" install -r "$out/$game.apk"; fi
