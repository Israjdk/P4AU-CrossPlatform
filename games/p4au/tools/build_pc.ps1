# Compila P4AU en Windows (x86-64). Resultado: private\p4au\build\p4au.exe.
# Necesita Visual Studio 2022 Build Tools (C++ x64 + Windows SDK), CMake, Ninja y clang-cl
# (Visual Studio LLVM o Android NDK). Uso: powershell -ExecutionPolicy Bypass -File build_pc.ps1 [-j8]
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
Write-Host "OK: private\p4au\build\p4au.exe"
exit 0
