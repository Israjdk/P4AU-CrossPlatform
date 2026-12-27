# Prepara los datos de P4AU en Windows a partir de tu propio dump (ROM + prod.keys).
# Importa el NSP/XCI, recompila main/sdk a C++ y traduce los shaders BNSH a SPIR-V en private\p4au.
# Uso: powershell -ExecutionPolicy Bypass -File prepare_pc.ps1 -Keys prod.keys -TitleKeys title.keys -Rom juego.nsp -Update update.nsp
param(
    [Parameter(Mandatory = $true)][string]$Keys,
    [Parameter(Mandatory = $true)][string]$TitleKeys,
    [Parameter(Mandatory = $true)][string]$Rom,
    [string]$Update = "",
    [switch]$SkipImport
)

$ErrorActionPreference = "Stop"
$root = (Resolve-Path (Join-Path $PSScriptRoot "..\..\..")).Path
Set-Location $root
$depsWin = Join-Path $root "dependencias_windows"
if (-not (Test-Path $depsWin)) { $depsWin = Join-Path $root "private\third_party" }

function Info([string]$msg) { Write-Host "== $msg" }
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

function Start-RecompProcess([string]$name, [string]$exeDir, [string]$outDir, [string]$base) {
    # Use System.Diagnostics.Process directly: Start-Process -PassThru without -Wait can leave ExitCode
    # null in Windows PowerShell after the process exits, causing false failures even when recomp succeeds.
    $psi = New-Object System.Diagnostics.ProcessStartInfo
    $psi.FileName = $py
    $psi.WorkingDirectory = $root
    $psi.UseShellExecute = $false
    $psi.CreateNoWindow = $true
    $psi.RedirectStandardOutput = $true
    $psi.RedirectStandardError = $true
    $psi.Arguments = '-m recomp "' + $exeDir + '" "' + $outDir + '" --name ' + $name + ' --base ' + $base
    $p = New-Object System.Diagnostics.Process
    $p.StartInfo = $psi
    if (-not $p.Start()) { throw "No se pudo iniciar $name." }
    $outTask = $p.StandardOutput.ReadToEndAsync()
    $errTask = $p.StandardError.ReadToEndAsync()
    return [pscustomobject]@{ Label = $name; Proc = $p; OutTask = $outTask; ErrTask = $errTask }
}

if (-not (Test-Path -LiteralPath $Rom)) { Fail "No encontro la ROM: $Rom" }
if ($Update -and -not (Test-Path -LiteralPath $Update)) { Fail "No encontro la actualizacion 1.0.2: $Update" }
if (-not (Test-Path -LiteralPath $Keys)) { Fail "No encontro prod.keys: $Keys" }
if (-not (Test-Path -LiteralPath $TitleKeys)) { Fail "No encontro title.keys: $TitleKeys" }
if ((Split-Path $Keys -Leaf) -ieq "title.keys") {
    $prodSibling = Join-Path (Split-Path $Keys -Parent) "prod.keys"
    if (Test-Path -LiteralPath $prodSibling) {
        $Keys = $prodSibling
    } else {
        Fail "Seleccionaste title.keys en el campo prod.keys. Elige tu archivo prod.keys (el que tiene master_key_...)."
    }
}
$Keys = (Resolve-Path -LiteralPath $Keys).Path
$TitleKeys = (Resolve-Path -LiteralPath $TitleKeys).Path
$Rom = (Resolve-Path -LiteralPath $Rom).Path
if ($Update) { $Update = (Resolve-Path -LiteralPath $Update).Path }

$py = Join-Path $root "private\venv\Scripts\python.exe"
if (-not (Test-Path $py)) {
    $cmd = Find-Tool "python" @()
    if (-not $cmd) { Fail "No encontro private\venv\Scripts\python.exe ni Python en PATH. Ejecuta setup_windows.ps1 primero." }
    $py = $cmd
}

$title = "010075A016A3A000"

# Free the old full extracted RomFS (~15 GB): the launcher reads the NSP/XCI in place.
$romfsOld = Join-Path $root "private\p4au\extract\romfs"
if (Test-Path $romfsOld) {
    Get-ChildItem -Path $romfsOld -Force | Where-Object { $_.Name -ne "data" } | Remove-Item -Recurse -Force -ErrorAction SilentlyContinue
    $romfsData = Join-Path $romfsOld "data"
    if (Test-Path $romfsData) {
        Get-ChildItem -Path $romfsData -Force | Where-Object { $_.Name -ne "shader" } | Remove-Item -Recurse -Force -ErrorAction SilentlyContinue
    }
}

if (-not $SkipImport) {
    $importer = Join-Path $root "private\build\importer\nximport.exe"
    if (-not (Test-Path $importer)) {
        $prebuiltImporter = Join-Path $depsWin "nximport.exe"
        if (Test-Path $prebuiltImporter) {
            Info "Usando importador precompilado"
            New-Item -ItemType Directory -Force (Split-Path $importer -Parent) | Out-Null
            Copy-Item -Path $prebuiltImporter -Destination $importer -Force
        } else {
            Info "Compilando el importador (android/importer)"
            $vsPath = Find-VsInstall
            $cmakeExtra = @()
            if ($vsPath) { $cmakeExtra += (Join-Path $vsPath "Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin\cmake.exe") }
            $cmake = Find-Tool "cmake" $cmakeExtra
            if (-not $cmake) { Fail "CMake no encontrado. Ejecuta setup_windows.ps1 o instala CMake." }
            & $cmake -S android/importer -B private/build/importer -G "Visual Studio 17 2022" -A x64 -DCMAKE_MSVC_RUNTIME_LIBRARY=MultiThreaded
            if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }
            & $cmake --build private/build/importer --config Release --target nximport
            if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }
            $rel = Join-Path $root "private\build\importer\Release\nximport.exe"
            if (Test-Path $rel) {
                Copy-Item -Path $rel -Destination $importer -Force
            }
            if (-not (Test-Path $importer)) {
                Fail "No se genero private\build\importer\nximport.exe. Usa Visual Studio Build Tools con C++ x64."
            }
        }
    }
    Info "Importando la ROM y la actualizacion 1.0.2 (solo exefs y shaders; el juego se lee de las ROM sin duplicarlas, ~20 MB)"
    if ($Update) {
        & $importer --exefs --shaders-only --title $title --out private/p4au $Keys $TitleKeys $Rom $Update
    } else {
        & $importer --exefs --shaders-only --title $title --out private/p4au $Keys $TitleKeys $Rom
    }
    if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }
}

Info "Recompilando main y sdk en paralelo (~2 min)"
$logMain = Join-Path $root "private\p4au\recomp_main.log"
$logSdk = Join-Path $root "private\p4au\recomp_sdk.log"
$jobs = @()
try {
    $jobs += Start-RecompProcess "main" "private/p4au/exefs/main" "private/p4au/gen/main" "0x4000000000"
    $jobs += Start-RecompProcess "sdk" "private/p4au/exefs/sdk" "private/p4au/gen/sdk" "0x4010000000"
} catch {
    foreach ($j in $jobs) { try { if (-not $j.Proc.HasExited) { $j.Proc.Kill() } } catch { } }
    Fail "No se pudo iniciar la recompilacion: $($_.Exception.Message)"
}
foreach ($j in $jobs) { $j.Proc.WaitForExit() }
$logs = @{ main = $logMain; sdk = $logSdk }
$exitCodes = @{}
foreach ($j in $jobs) {
    $log = $logs[$j.Label]
    [System.IO.File]::WriteAllText($log, $j.OutTask.Result, [System.Text.Encoding]::UTF8)
    [System.IO.File]::WriteAllText($log + ".err", $j.ErrTask.Result, [System.Text.Encoding]::UTF8)
    $exitCodes[$j.Label] = $j.Proc.ExitCode
    $j.Proc.Dispose()
}
foreach ($lf in @($logMain, $logMain + ".err", $logSdk, $logSdk + ".err")) {
    if (Test-Path -LiteralPath $lf) {
        Get-Content -LiteralPath $lf -ErrorAction SilentlyContinue | ForEach-Object { Write-Host $_ }
    }
}
$mainCode = $exitCodes["main"]
$sdkCode = $exitCodes["sdk"]
if ($null -eq $mainCode -or $null -eq $sdkCode) {
    Fail "Fallo la recompilacion: no se pudo obtener el codigo de salida (main=$mainCode, sdk=$sdkCode)."
}
if ($mainCode -ne 0 -or $sdkCode -ne 0) {
    Fail "Fallo la recompilacion (main=$mainCode, sdk=$sdkCode)."
}

Info "Extrayendo shaders BNSH"
& $py games/p4au/tools/bnsh_shaders.py private/p4au/extract/romfs/data/shader private/p4au/shaders_extracted/bnsh
if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }

$prebuiltHarness = Join-Path $depsWin "spirv_harness.exe"
$jobs = [Environment]::ProcessorCount
if (Test-Path $prebuiltHarness) {
    Info "Traduciendo shaders a SPIR-V con el traductor precompilado (se esperan ~379 bloques, 0 fallos para P4AU 1.0.2)"
    & $prebuiltHarness --batch private/p4au/shaders_extracted --out private/p4au/spirv --jobs $jobs --no-val
    if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }
} else {
    Info "Compilando el traductor de shaders (.NET 10)"
    $dotnet = Join-Path $depsWin "dotnet\dotnet.exe"
    if (-not (Test-Path $dotnet)) {
        $cmd = Find-Tool "dotnet" @()
        if (-not $cmd) { Fail "No encontro .NET SDK 10 (dependencias_windows\dotnet\dotnet.exe ni dotnet en PATH). Ejecuta setup_windows.ps1." }
        $dotnet = $cmd
    }
    $env:DOTNET_CLI_TELEMETRY_OPTOUT = "1"
    & $dotnet build tools/maxwell/spirv_harness/SpirvHarness.csproj -c Release -m:2
    if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }

    $harness = Join-Path $root "private\build\spirv_harness\bin\Release\net10.0\spirv_harness.dll"
    if (-not (Test-Path $harness)) { Fail "No se genero $harness." }
    Info "Traduciendo shaders a SPIR-V (se esperan ~379 bloques, 0 fallos para P4AU 1.0.2)"
    & $dotnet $harness --batch private/p4au/shaders_extracted --out private/p4au/spirv --jobs $jobs --no-val
    if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }
}

Write-Host "Listo. Compila el juego con: games\p4au\tools\build_pc.ps1"
exit 0
