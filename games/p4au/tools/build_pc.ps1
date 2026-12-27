# Compila P4AU en Windows (x86-64). Resultado: private\p4au\build\p4au.exe.
# Usa el Zig portable incluido en dependencias_windows (con CMake + Ninja), o Visual Studio 2022
# Build Tools (clang-cl + MSVC + Windows SDK) si Zig no esta disponible.
# Uso: powershell -ExecutionPolicy Bypass -File build_pc.ps1 [-j8]
param(
    [Parameter(ValueFromRemainingArguments = $true)]
    [string[]]$NinjaArgs
)

$ErrorActionPreference = "Stop"
$root = (Resolve-Path (Join-Path $PSScriptRoot "..\..\..")).Path
Set-Location $root
$depsWin = Join-Path $root "dependencias_windows"
if (-not (Test-Path $depsWin)) { $depsWin = Join-Path $root "private\third_party" }

function Fail([string]$msg) { Write-Error $msg; exit 1 }

function Find-Tool([string]$name, [string[]]$extra) {
    $cmd = Get-Command $name -ErrorAction SilentlyContinue
    if ($cmd) { return $cmd.Source }
    foreach ($p in $extra) {
        if ($p -and (Test-Path $p)) { return $p }
    }
    return $null
}

function Find-VsInstall {
    $vswhere = Join-Path ${env:ProgramFiles(x86)} "Microsoft Visual Studio\Installer\vswhere.exe"
    if (Test-Path $vswhere) {
        try {
            $p = & $vswhere -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath 2>$null
            if ($p) { return ($p | Select-Object -First 1).Trim() }
        } catch { }
    }
    foreach ($base in @("${env:ProgramFiles}\Microsoft Visual Studio\2022", "${env:ProgramFiles(x86)}\Microsoft Visual Studio\2022")) {
        if (-not (Test-Path $base)) { continue }
        foreach ($ed in @("Community", "Professional", "Enterprise", "BuildTools")) {
            $cand = Join-Path $base $ed
            if (Test-Path (Join-Path $cand "VC\Auxiliary\Build\vcvars64.bat")) { return $cand }
        }
    }
    return $null
}

function Find-ClangCl([string]$vsPath) {
    $extra = @()
    if ($vsPath) { $extra += (Join-Path $vsPath "VC\Tools\Llvm\x64\bin\clang-cl.exe") }
    $extra += "C:\Program Files\LLVM\bin\clang-cl.exe"
    $found = Find-Tool "clang-cl" $extra
    if ($found) { return $found }
    $ndk = Join-Path $env:LOCALAPPDATA "Android\Sdk\ndk"
    if (Test-Path $ndk) {
        $candidates = Get-ChildItem -Path $ndk -Directory -ErrorAction SilentlyContinue | Sort-Object Name -Descending
        foreach ($d in $candidates) {
            $p = Join-Path $d.FullName "toolchains\llvm\prebuilt\windows-x86_64\bin\clang-cl.exe"
            if (Test-Path $p) { return $p }
        }
    }
    return $null
}

if (-not (Test-Path (Join-Path $root "private\p4au\gen\main"))) {
    Fail "No estan preparados los datos del juego (private\p4au\gen\main). Usa Instalar en el launcher o prepare_pc.ps1 primero."
}

$vulkan = Join-Path $depsWin "Vulkan-Headers-1.4.357"
if (-not (Test-Path (Join-Path $vulkan "include\vulkan\vulkan.h"))) {
    if ($env:VULKAN_SDK -and (Test-Path (Join-Path $env:VULKAN_SDK "Include\vulkan\vulkan.h"))) {
        $vulkan = $env:VULKAN_SDK
    } else {
        Fail "No se encontro Vulkan-Headers. Ejecuta setup_windows.ps1 o instala el Vulkan SDK."
    }
}

# --- Portable Zig toolchain (no Visual Studio needed) ---
$zig = Join-Path $depsWin "zig\zig.exe"
if (-not (Test-Path $zig)) {
    $altZig = Join-Path $root "private\third_party\zig\zig.exe"
    if (Test-Path $altZig) {
        $zig = $altZig
    } else {
        $zcmd = Get-Command zig -ErrorAction SilentlyContinue
        if ($zcmd) { $zig = $zcmd.Source }
    }
}
if ($zig -and (Test-Path $zig)) {
    $bundledCmake = Join-Path $depsWin "cmake\bin\cmake.exe"
    $bundledNinja = Join-Path $depsWin "ninja.exe"
    if (Test-Path $bundledCmake) { $cmake = $bundledCmake } else { $cmake = Find-Tool "cmake" @() }
    if (Test-Path $bundledNinja) { $ninja = $bundledNinja } else { $ninja = Find-Tool "ninja" @() }
    if (-not $cmake) { Fail "No se encontro CMake. Ejecuta setup_windows.ps1." }
    if (-not $ninja) { Fail "No se encontro Ninja. Ejecuta setup_windows.ps1." }
    # Build and caches live in %LOCALAPPDATA%: fast local SSD, and never synced/scanning through OneDrive.
    if ($env:LOCALAPPDATA) { $localBase = Join-Path $env:LOCALAPPDATA "P4AU" }
    elseif ($env:TEMP) { $localBase = Join-Path $env:TEMP "P4AU" }
    else { $localBase = Join-Path $root "private\p4au" }
    $sha1 = [System.Security.Cryptography.SHA1]::Create()
    $rootHash = -join ($sha1.ComputeHash([System.Text.Encoding]::UTF8.GetBytes($root.ToLowerInvariant())) | ForEach-Object { $_.ToString("x2") })
    $buildDir = Join-Path $localBase ("build-" + $rootHash.Substring(0, 12))
    $cacheFile = Join-Path $buildDir "CMakeCache.txt"
    if (Test-Path $cacheFile) {
        if (-not (Select-String -Path $cacheFile -Pattern "zig" -SimpleMatch -Quiet)) {
            Write-Host "== Limpiando compilacion anterior en el cache local"
            Remove-Item -Recurse -Force $buildDir
        }
    }
    New-Item -ItemType Directory -Force $buildDir | Out-Null
    $zigAr = Join-Path $depsWin "zig_ar.exe"
    $zigRanlib = Join-Path $depsWin "zig_ranlib.exe"
    if (-not (Test-Path $zigAr) -or -not (Test-Path $zigRanlib)) {
        Fail "No se encontraron zig_ar.exe / zig_ranlib.exe en dependencias_windows. Descarga el ZIP de Windows actualizado."
    }
    $toolchain = Join-Path $buildDir "zig_windows_toolchain.cmake"
    $zigFwd = $zig -replace '\\', '/'
    $zigArFwd = $zigAr -replace '\\', '/'
    $zigRanlibFwd = $zigRanlib -replace '\\', '/'
    $tc = @(
        "set(CMAKE_SYSTEM_NAME Windows)",
        "set(CMAKE_SYSTEM_PROCESSOR x86_64)",
        ('set(CMAKE_C_COMPILER "' + $zigFwd + '")'),
        "set(CMAKE_C_COMPILER_ARG1 cc)",
        ('set(CMAKE_CXX_COMPILER "' + $zigFwd + '")'),
        "set(CMAKE_CXX_COMPILER_ARG1 c++)",
        'set(CMAKE_C_FLAGS_INIT "-target x86_64-windows-gnu -g0")',
        'set(CMAKE_CXX_FLAGS_INIT "-target x86_64-windows-gnu -g0")',
        'set(CMAKE_C_FLAGS_RELEASE "-O2 -DNDEBUG" CACHE STRING "" FORCE)',
        'set(CMAKE_CXX_FLAGS_RELEASE "-O2 -DNDEBUG" CACHE STRING "" FORCE)',
        ('set(CMAKE_AR "' + $zigArFwd + '" CACHE FILEPATH "zig ar wrapper" FORCE)'),
        ('set(CMAKE_RANLIB "' + $zigRanlibFwd + '" CACHE FILEPATH "zig ranlib wrapper" FORCE)'),
        # Pre-seeded Opus configure checks: avoids ~20 slow compiler probes on Windows.
        "set(VLA_SUPPORTED 1 CACHE INTERNAL \"\")",
        "set(HAVE_ALLOCA_H 0 CACHE INTERNAL \"\")",
        "set(USE_ALLOCA_SUPPORTED 1 CACHE INTERNAL \"\")",
        "set(HAVE_LIBM 1 CACHE INTERNAL \"\")",
        "set(HAVE_LRINTF 1 CACHE INTERNAL \"\")",
        "set(HAVE_LRINT 1 CACHE INTERNAL \"\")",
        "set(FAST_MATH_SUPPORTED 1 CACHE INTERNAL \"\")",
        "set(STACK_PROTECTOR_SUPPORTED 1 CACHE INTERNAL \"\")",
        "set(HIDDEN_VISIBILITY_SUPPORTED 1 CACHE INTERNAL \"\")",
        "set(HAVE_LIBSSP 1 CACHE INTERNAL \"\")",
        "set(Wall_SUPPORTED 1 CACHE INTERNAL \"\")",
        "set(W_SUPPORTED 1 CACHE INTERNAL \"\")",
        "set(Wstrictprototypes_SUPPORTED 1 CACHE INTERNAL \"\")",
        "set(Wextra_SUPPORTED 1 CACHE INTERNAL \"\")",
        "set(Wcastalign_SUPPORTED 1 CACHE INTERNAL \"\")",
        "set(Wnestedexterns_SUPPORTED 1 CACHE INTERNAL \"\")",
        "set(Wshadow_SUPPORTED 1 CACHE INTERNAL \"\")"
    )
    Set-Content -Path $toolchain -Value $tc -Encoding ASCII
    $env:ZIG_GLOBAL_CACHE_DIR = Join-Path $localBase "zig-cache"
    $env:ZIG_LOCAL_CACHE_DIR = Join-Path $localBase "zig-cache-local"
    Write-Host "== Compilando con Zig portable (CMake + Ninja; cache local en $localBase)"
    & $cmake -S . -B $buildDir -G Ninja "-DCMAKE_MAKE_PROGRAM=$ninja" "-DCMAKE_TOOLCHAIN_FILE=$toolchain" `
        -DNX_GAME=p4au -DCMAKE_BUILD_TYPE=Release "-DNX_VULKAN_SDK=$vulkan"
    if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }
    $nargs = @("-C", $buildDir)
    if ($NinjaArgs -and $NinjaArgs.Count -gt 0) { $nargs += $NinjaArgs }
    & $ninja @nargs
    if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }
    $builtExe = Join-Path $buildDir "p4au.exe"
    if (-not (Test-Path $builtExe)) {
        Fail "La compilacion termino pero no se genero p4au.exe."
    }
    $outDir = Join-Path $root "private\p4au\build"
    New-Item -ItemType Directory -Force $outDir | Out-Null
    Copy-Item -Path $builtExe -Destination (Join-Path $outDir "p4au.exe") -Force
    $ffmpegBin = Join-Path $depsWin "ffmpeg\bin"
    if (-not (Test-Path $ffmpegBin)) { $ffmpegBin = Join-Path $root "private\third_party\ffmpeg-win64\bin" }
    if (Test-Path $ffmpegBin) {
        Copy-Item -Path (Join-Path $ffmpegBin "*.dll") -Destination $outDir -Force
    } else {
        Write-Host "AVISO: no se encontro FFmpeg en dependencias_windows\ffmpeg; los videos no se veran."
    }
    Write-Host "OK: private\p4au\build\p4au.exe"
    exit 0
}

# --- Fallback: Visual Studio Build Tools + clang-cl ---
$vsPath = Find-VsInstall
if (-not $vsPath) {
    Fail "No se encontro Visual Studio 2022 Build Tools con C++ x64. Instala 'Desktop development with C++'."
}
$vcvars = Join-Path $vsPath "VC\Auxiliary\Build\vcvars64.bat"
if (-not (Test-Path $vcvars)) { Fail "No se encontro vcvars64.bat en $vsPath." }

$cmake = Find-Tool "cmake" @(
    (Join-Path $vsPath "Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin\cmake.exe")
)
$ninja = Find-Tool "ninja" @(
    (Join-Path $vsPath "Common7\IDE\CommonExtensions\Microsoft\CMake\Ninja\ninja.exe")
)
if (-not $cmake) { Fail "No se encontro CMake. Instala el componente CMake de Visual Studio o CMake independiente." }
if (-not $ninja) { Fail "No se encontro Ninja. Instala el componente Ninja de Visual Studio o Ninja independiente." }

$clang = Find-ClangCl $vsPath
if (-not $clang) {
    Fail "No se encontro clang-cl. Instala 'C++ Clang tools for Windows' en Visual Studio o el Android NDK."
}

$vulkan = Join-Path $depsWin "Vulkan-Headers-1.4.357"
if (-not (Test-Path (Join-Path $vulkan "include\vulkan\vulkan.h"))) {
    if ($env:VULKAN_SDK -and (Test-Path (Join-Path $env:VULKAN_SDK "Include\vulkan\vulkan.h"))) {
        $vulkan = $env:VULKAN_SDK
    } else {
        Fail "No se encontro Vulkan-Headers. Ejecuta setup_windows.ps1 o instala el Vulkan SDK."
    }
}

$clangDir = Split-Path $clang -Parent
$pathParts = @($clangDir)
if ($cmake) { $pathParts += (Split-Path $cmake -Parent) }
if ($ninja) { $pathParts += (Split-Path $ninja -Parent) }
$venvScripts = Join-Path $root "private\venv\Scripts"
if (Test-Path $venvScripts) { $pathParts += $venvScripts }
$pathPrefix = (($pathParts | Select-Object -Unique) -join ";")

$ninjaArgsStr = ""
if ($NinjaArgs -and $NinjaArgs.Count -gt 0) {
    $parts = @()
    foreach ($a in $NinjaArgs) {
        if ($a -match "\s") { $parts += ('"' + $a + '"') } else { $parts += $a }
    }
    $ninjaArgsStr = ($parts -join " ")
}

$buildDir = Join-Path $root "private\build"
New-Item -ItemType Directory -Force $buildDir | Out-Null
$cmdFile = Join-Path $buildDir "build_p4au.cmd"
$lines = @(
    "@echo off",
    ('call "' + $vcvars + '" >nul || exit /b 1'),
    ('set "PATH=' + $pathPrefix + ';%PATH%"'),
    ('cd /d "' + $root + '"'),
    "if exist private\p4au\build\build.ninja goto build",
    ('"' + $cmake + '" -S . -B private\p4au\build -G Ninja -DNX_GAME=p4au -DCMAKE_BUILD_TYPE=Release "-DCMAKE_C_COMPILER=' + $clang + '" "-DCMAKE_CXX_COMPILER=' + $clang + '" "-DNX_VULKAN_SDK=' + $vulkan + '" || exit /b 1'),
    ":build",
    ('"' + $ninja + '" -C private\p4au\build ' + $ninjaArgsStr),
    "exit /b %ERRORLEVEL%"
)
Set-Content -Path $cmdFile -Value $lines -Encoding ASCII
& cmd.exe /d /c "`"$cmdFile`""
$rc = $LASTEXITCODE
Remove-Item $cmdFile -Force -ErrorAction SilentlyContinue
if ($rc -ne 0) { exit $rc }
if (-not (Test-Path (Join-Path $root "private\p4au\build\p4au.exe"))) {
    Fail "La compilacion termino pero no se genero private\p4au\build\p4au.exe."
}
$ffmpegBin = Join-Path $depsWin "ffmpeg\bin"
if (-not (Test-Path $ffmpegBin)) { $ffmpegBin = Join-Path $root "private\third_party\ffmpeg-win64\bin" }
if (Test-Path $ffmpegBin) {
    Copy-Item -Path (Join-Path $ffmpegBin "*.dll") -Destination (Join-Path $root "private\p4au\build") -Force
} else {
    Write-Host "AVISO: no se encontro FFmpeg; los videos no se veran."
}
Write-Host "OK: private\p4au\build\p4au.exe"
exit 0
