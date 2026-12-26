#!/usr/bin/env bash
# The shader translator (tools/maxwell/spirv_harness: Ryujinx's translator) as a native Android library, so the app
# translates the player's shaders on the phone: private/build/spirv_harness_android/libspirvharness.so (arm64).
# NativeAOT for linux-bionic needs a Linux host (or Docker with the .NET SDK 10 image):
#   bash android/build_harness_android.sh
# Uses the Android NDK already installed for the APK (private/third_party/android-sdk/ndk/28.2.13676358), or set
# ANDROID_NDK to a NDK r28/28c tree. Needs the Ryubing source in private/third_party/ryubing (tools/setup_linux.sh).
set -euo pipefail
root="$(cd "$(dirname "$0")/.." && pwd)"
cd "$root"
NDK="${ANDROID_NDK:-$root/private/third_party/android-sdk/ndk/28.2.13676358}"
[ -x "$NDK/toolchains/llvm/prebuilt/linux-x86_64/bin/aarch64-linux-android29-clang" ] || {
    echo "Android NDK not found at $NDK (set ANDROID_NDK)" >&2
    exit 1
}
export PATH="$NDK/toolchains/llvm/prebuilt/linux-x86_64/bin:$PATH"
if [ -x "$root/private/third_party/dotnet/dotnet" ]; then
    export DOTNET_ROOT="$root/private/third_party/dotnet"
    export PATH="$DOTNET_ROOT:$PATH"
fi
export DOTNET_CLI_TELEMETRY_OPTOUT=1
OUT="$root/private/build/spirv_harness_android"
mkdir -p "$OUT"
dotnet publish tools/maxwell/spirv_harness/SpirvHarness.csproj -c Release -r linux-bionic-arm64 \
    -p:NxBuildDir=spirv_harness_android -p:PublishAot=true -p:NativeLib=Shared -p:OutputType=Library \
    -p:DisableUnsupportedError=true -p:PublishAotUsingRuntimePack=true \
    -p:CppCompilerAndLinker=aarch64-linux-android29-clang -p:ObjCopyName=llvm-objcopy \
    -p:StripSymbols=true -o "$OUT/publish"
cp "$OUT/publish/spirv_harness.so" "$OUT/libspirvharness.so"
ls -la "$OUT/libspirvharness.so"
