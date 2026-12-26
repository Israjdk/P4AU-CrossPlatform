# Prepara las herramientas privadas para compilar P4AU en Windows (x86-64).
# Usa el ZIP offline (dependencias_windows): Zig portable, CMake, Ninja, Python, wheels,
# Vulkan-Headers 1.4.357, libopus 1.5.2, y traductor/importador precompilados.
# Si se ejecuta desde un clon sin dependencias, descarga lo que falte y acepta
# Visual Studio Build Tools (clang-cl) o Zig/CMake/Ninja en el PATH.
# Uso: powershell -ExecutionPolicy Bypass -File setup_windows.ps1 [-Check]
param(
    [switch]$Check
)

$ErrorActionPreference = "Stop"
$root = (Resolve-Path (Join-Path $PSScriptRoot "..\..\..")).Path
Set-Location $root
$winDeps = Join-Path $root "dependencias_windows"
if (Test-Path $winDeps) {
    $tp = $winDeps
} else {
    $tp = Join-Path $root "private\third_party"
}

function Info([string]$msg) { Write-Host "== $msg" }
function Fail([string]$msg) { Write-Error $msg; exit 1 }

function Download([string]$url, [string]$dest) {
    Info "Descargando $url"
    try {
        [Net.ServicePointManager]::SecurityProtocol = [Net.SecurityProtocolType]::Tls12
        Invoke-WebRequest -Uri $url -OutFile $dest -UseBasicParsing
    } catch {
        Fail "No se pudo descargar ${url}: $($_.Exception.Message)"
    }
}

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

function Test-Python([string]$exe, [string[]]$prefix) {
    if (-not $exe -or -not (Test-Path $exe)) { return $false }
    try {
        $pyArgs = @()
        if ($prefix) { $pyArgs += $prefix }
        $pyArgs += @("-c", "import sys; sys.exit(0 if sys.version_info >= (3, 11) else 1)")
        & $exe @pyArgs *> $null
        return ($LASTEXITCODE -eq 0)
    } catch {
        return $false
    }
}

function Find-Python {
    $candidates = @()
    $cmd = Get-Command py -ErrorAction SilentlyContinue
    if ($cmd) { $candidates += [pscustomobject]@{ Exe = $cmd.Source; Prefix = @("-3") } }
    foreach ($name in @("python", "python3", "python3.13", "python3.12", "python3.11")) {
        $cmd = Get-Command $name -ErrorAction SilentlyContinue
        if ($cmd) { $candidates += [pscustomobject]@{ Exe = $cmd.Source; Prefix = @() } }
    }
    $patterns = @(
        (Join-Path $env:LOCALAPPDATA "Programs\Python\Python3*\python.exe"),
        (Join-Path $env:ProgramFiles "Python3*\python.exe"),
        (Join-Path ${env:ProgramFiles(x86)} "Python3*\python.exe"),
        "C:\Python3*\python.exe"
    )
    foreach ($pat in $patterns) {
        Get-ChildItem -Path $pat -ErrorAction SilentlyContinue | Sort-Object FullName -Descending | ForEach-Object {
            $candidates += [pscustomobject]@{ Exe = $_.FullName; Prefix = @() }
        }
    }
    foreach ($c in $candidates) {
        if (Test-Python $c.Exe $c.Prefix) { return $c }
    }
    return $null
}

if (-not $Check) {
    New-Item -ItemType Directory -Force (Join-Path $root "private") | Out-Null
    New-Item -ItemType Directory -Force $tp | Out-Null
}

$missing = @()

# --- Python venv (recomp / shaders) ---
Info "Python venv (recomp / shaders)"
$venvDir = Join-Path $root "private\venv"
$venvPy = Join-Path $venvDir "Scripts\python.exe"
if (-not (Test-Path $venvPy)) {
    if ($Check) {
        $missing += "Python venv en private\venv (Python 3.11+ requerido)"
    } else {
        $python = Find-Python
        if (-not $python) {
            Info "Python 3.11+ no encontrado; instalando Python 3.12.8 para el usuario actual"
            $installer = Join-Path $tp "python-3.12.8-amd64.exe"
            if (-not (Test-Path $installer)) {
                Download "https://www.python.org/ftp/python/3.12.8/python-3.12.8-amd64.exe" $installer
            }
            $installArgs = @("/quiet", "InstallAllUsers=0", "PrependPath=0", "Include_test=0", "Include_launcher=0", "Shortcuts=0")
            $proc = Start-Process -FilePath $installer -ArgumentList $installArgs -Wait -PassThru
            if ($proc.ExitCode -ne 0) {
                Fail "El instalador de Python termino con codigo $($proc.ExitCode). Instala Python 3.11+ manualmente desde https://www.python.org/downloads/windows/ (marca 'Add python.exe to PATH') y vuelve a intentarlo."
            }
            $python = Find-Python
        }
        if (-not $python) {
            Fail "Python 3.11+ no encontrado. Instala Python 3.11 o superior desde https://www.python.org/downloads/windows/ (marca 'Add python.exe to PATH') y vuelve a intentarlo."
        }
        $pythonArgs = @()
        if ($python.Prefix) { $pythonArgs += $python.Prefix }
        $pythonArgs += @("-m", "venv", $venvDir)
        & $python.Exe @pythonArgs
        if ($LASTEXITCODE -ne 0 -or -not (Test-Path $venvPy)) { Fail "No se pudo crear el venv de Python." }
    }
}
if (Test-Path $venvPy) {
    if ($Check) {
        & $venvPy -c "import capstone, lz4, zstandard, fontTools" 2>$null
        if ($LASTEXITCODE -ne 0) { $missing += "Dependencias Python del venv (capstone, lz4, zstandard, fonttools)" }
    } else {
        & $venvPy -m pip install -q --upgrade pip 2>$null
        $wheelDir = Join-Path $tp "wheels-win"
        $wheelCount = 0
        if (Test-Path $wheelDir) {
            $wheelCount = @(Get-ChildItem -Path $wheelDir -Filter *.whl -ErrorAction SilentlyContinue).Count
        }
        $installed = $false
        if ($wheelCount -gt 0) {
            & $venvPy -m pip install -q --no-index --find-links $wheelDir capstone lz4 zstandard fonttools
            if ($LASTEXITCODE -eq 0) { $installed = $true }
        }
        if (-not $installed) {
            & $venvPy -m pip install -q capstone lz4 zstandard fonttools
            if ($LASTEXITCODE -ne 0) { Fail "No se pudieron instalar capstone/lz4/zstandard/fonttools en el venv." }
        }
    }
}

# --- Vulkan-Headers 1.4.357 ---
Info "Vulkan-Headers 1.4.357"
$vulkanDir = Join-Path $tp "Vulkan-Headers-1.4.357"
$vulkanHeader = Join-Path $vulkanDir "include\vulkan\vulkan.h"
if (-not (Test-Path $vulkanHeader)) {
    if ($Check) {
        $missing += "Vulkan-Headers 1.4.357 en dependencias_windows (o private\third_party)"
    } else {
        $zip = Join-Path $tp "vulkan-headers.zip"
        Download "https://github.com/KhronosGroup/Vulkan-Headers/archive/refs/tags/v1.4.357.zip" $zip
        Expand-Archive -Path $zip -DestinationPath $tp -Force
        Remove-Item $zip -Force -ErrorAction SilentlyContinue
        if (-not (Test-Path $vulkanHeader)) { Fail "No se pudo extraer Vulkan-Headers 1.4.357." }
    }
}

# --- libopus 1.5.2 ---
Info "libopus 1.5.2"
$opusDir = Join-Path $tp "opus-1.5.2"
$opusCmake = Join-Path $opusDir "CMakeLists.txt"
if (-not (Test-Path $opusCmake)) {
    if ($Check) {
        $missing += "libopus 1.5.2 en dependencias_windows (o private\third_party)"
    } else {
        $tar = Join-Path $tp "opus-1.5.2.tar.gz"
        Download "https://downloads.xiph.org/releases/opus/opus-1.5.2.tar.gz" $tar
        $tarCmd = Find-Tool "tar" @()
        if (-not $tarCmd) { Fail "tar.exe no encontrado (Windows 10 1803+ lo incluye)." }
        & $tarCmd -xzf $tar -C $tp
        if ($LASTEXITCODE -ne 0) { Fail "No se pudo extraer libopus 1.5.2." }
        Remove-Item $tar -Force -ErrorAction SilentlyContinue
        if (-not (Test-Path $opusCmake)) { Fail "No se pudo extraer libopus 1.5.2." }
    }
}

# --- Shader translator (.NET SDK 10 or prebuilt exe) ---
$prebuiltHarness = Join-Path $tp "spirv_harness.exe"
if (Test-Path $prebuiltHarness) {
    Info "Traductor de shaders precompilado"
} else {
    Info ".NET SDK 10.0.401"
    $dotnetDir = Join-Path $tp "dotnet"
    $dotnetExe = Join-Path $dotnetDir "dotnet.exe"
    if (-not (Test-Path $dotnetExe)) {
        if ($Check) {
            $missing += ".NET SDK 10 en dependencias_windows\dotnet (o private\third_party\dotnet)"
        } else {
            $localZip = Join-Path $tp "dotnet-sdk-10.0.401-win-x64.zip"
            $zip = $localZip
            $downloaded = $false
            if (-not (Test-Path $zip)) {
                $zip = Join-Path $tp "dotnet-sdk.zip"
                Download "https://builds.dotnet.microsoft.com/dotnet/Sdk/10.0.401/dotnet-sdk-10.0.401-win-x64.zip" $zip
                $downloaded = $true
            }
            if (Test-Path $dotnetDir) { Remove-Item -Recurse -Force $dotnetDir }
            New-Item -ItemType Directory -Force $dotnetDir | Out-Null
            Expand-Archive -Path $zip -DestinationPath $dotnetDir -Force
            if ($downloaded) { Remove-Item $zip -Force -ErrorAction SilentlyContinue }
            if (-not (Test-Path $dotnetExe)) { Fail "No se pudo extraer el .NET SDK 10." }
        }
    }

    Info "Ryubing / Ryujinx shader translator"
    $ryubingDir = Join-Path $tp "ryubing"
    $ryubingProj = Join-Path $ryubingDir "src\Ryujinx.Graphics.Shader\Ryujinx.Graphics.Shader.csproj"
    if (-not (Test-Path $ryubingProj)) {
        if ($Check) {
            $missing += "Ryubing/Ryujinx shader translator en dependencias_windows\ryubing (o private\third_party\ryubing)"
        } else {
            $zip = Join-Path $tp "ryubing.zip"
            Download "https://codeberg.org/Software_arch/Ryubing/archive/a82350bb77.zip" $zip
            $tmp = Join-Path $tp "ryubing_tmp"
            if (Test-Path $tmp) { Remove-Item -Recurse -Force $tmp }
            New-Item -ItemType Directory -Force $tmp | Out-Null
            Expand-Archive -Path $zip -DestinationPath $tmp -Force
            $top = Get-ChildItem -Path $tmp -Directory | Select-Object -First 1
            if (-not $top) { Fail "No se pudo extraer Ryubing." }
            if (Test-Path $ryubingDir) { Remove-Item -Recurse -Force $ryubingDir }
            Move-Item -Path $top.FullName -Destination $ryubingDir
            Remove-Item -Recurse -Force $tmp -ErrorAction SilentlyContinue
            Remove-Item $zip -Force -ErrorAction SilentlyContinue
            if (-not (Test-Path $ryubingProj)) { Fail "Ryubing no tiene el proyecto Ryujinx.Graphics.Shader esperado." }
        }
    }
}

# --- Build tools: portable Zig + CMake + Ninja (bundled), or Visual Studio Build Tools ---
Info "Herramientas de compilacion (Zig portable / Visual Studio)"
$zigDir = Join-Path $tp "zig"
$zigZip = Join-Path $tp "zig-x86_64-windows-0.14.1.zip"
$cmakeDir = Join-Path $tp "cmake"
$cmakeZip = Join-Path $tp "cmake-3.31.6-windows-x86_64.zip"
if (-not $Check) {
    if (-not (Test-Path (Join-Path $zigDir "zig.exe")) -and (Test-Path $zigZip)) {
        Info "Extrayendo Zig portable"
        $tmp = Join-Path $tp "zig_extract"
        if (Test-Path $tmp) { Remove-Item -Recurse -Force $tmp }
        Expand-Archive -Path $zigZip -DestinationPath $tmp -Force
        $top = Get-ChildItem -Path $tmp -Directory | Select-Object -First 1
        New-Item -ItemType Directory -Force $zigDir | Out-Null
        if ($top) { Move-Item -Path (Join-Path $top.FullName "*") -Destination $zigDir -Force }
        else { Move-Item -Path (Join-Path $tmp "*") -Destination $zigDir -Force }
        Remove-Item -Recurse -Force $tmp -ErrorAction SilentlyContinue
    }
    if (-not (Test-Path (Join-Path $cmakeDir "bin\cmake.exe")) -and (Test-Path $cmakeZip)) {
        Info "Extrayendo CMake portable"
        $tmp = Join-Path $tp "cmake_extract"
        if (Test-Path $tmp) { Remove-Item -Recurse -Force $tmp }
        Expand-Archive -Path $cmakeZip -DestinationPath $tmp -Force
        $top = Get-ChildItem -Path $tmp -Directory | Select-Object -First 1
        New-Item -ItemType Directory -Force $cmakeDir | Out-Null
        if ($top) { Move-Item -Path (Join-Path $top.FullName "*") -Destination $cmakeDir -Force }
        else { Move-Item -Path (Join-Path $tmp "*") -Destination $cmakeDir -Force }
        Remove-Item -Recurse -Force $tmp -ErrorAction SilentlyContinue
    }
}
$vsPath = Find-VsInstall
$zigExe = Join-Path $zigDir "zig.exe"
if (-not (Test-Path $zigExe)) {
    $cmd = Get-Command zig -ErrorAction SilentlyContinue
    if ($cmd) { $zigExe = $cmd.Source } else { $zigExe = $null }
}
$cmakeExtra = @((Join-Path $cmakeDir "bin\cmake.exe"))
$ninjaExtra = @((Join-Path $tp "ninja.exe"))
if ($vsPath) {
    $cmakeExtra += (Join-Path $vsPath "Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin\cmake.exe")
    $ninjaExtra += (Join-Path $vsPath "Common7\IDE\CommonExtensions\Microsoft\CMake\Ninja\ninja.exe")
}
$cmakeBundled = Join-Path $cmakeDir "bin\cmake.exe"
if (Test-Path $cmakeBundled) { $cmake = $cmakeBundled } else { $cmake = Find-Tool "cmake" $cmakeExtra }
$ninjaBundled = Join-Path $tp "ninja.exe"
if (Test-Path $ninjaBundled) { $ninja = $ninjaBundled } else { $ninja = Find-Tool "ninja" $ninjaExtra }
$clang = Find-ClangCl $vsPath
$haveZig = $zigExe -and $cmake -and $ninja
$haveVs = $vsPath -and $clang -and $cmake -and $ninja
if (-not $haveZig -and -not $haveVs) {
    if (-not $zigExe -and -not $vsPath) {
        $missing += "Zig portable (incluido en dependencias_windows\zig) o Visual Studio 2022 Build Tools con 'Desktop development with C++'"
    } elseif (-not $zigExe -and -not $clang) {
        $missing += "clang-cl (componente 'C++ Clang tools for Windows' de Visual Studio o Android NDK) o Zig portable"
    }
    if (-not $cmake) { $missing += "CMake 3.25+ (incluido en dependencias_windows\cmake o Visual Studio)" }
    if (-not $ninja) { $missing += "Ninja (incluido en dependencias_windows\ninja.exe o Visual Studio)" }
}

if ($missing.Count -gt 0) {
    Write-Host ""
    Write-Host "Faltan dependencias:"
    foreach ($m in $missing) { Write-Host "  - $m" }
    Write-Host ""
    Write-Host "Instala lo que falte y vuelve a ejecutar este script:"
    Write-Host "  powershell -ExecutionPolicy Bypass -File games\p4au\tools\setup_windows.ps1"
    exit 1
}

if ($Check) {
    Write-Host "Herramientas privadas y de compilacion OK."
} else {
    Write-Host ""
    Write-Host "Listo. Ya puedes instalar/compilar P4AU desde el launcher o con:"
    Write-Host "  powershell -ExecutionPolicy Bypass -File games\p4au\tools\prepare_pc.ps1 -Keys prod.keys -TitleKeys title.keys -Rom juego.nsp"
    Write-Host "  powershell -ExecutionPolicy Bypass -File games\p4au\tools\build_pc.ps1"
}
exit 0
