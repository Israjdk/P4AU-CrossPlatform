# Compila el launcher nativo de Windows (C# WinForms, .NET 10, un solo .exe autocontenido).
# Salida por defecto: private\p4au\launcher\P4AU-Launcher.exe
param(
    [string]$OutputDir = ""
)

$ErrorActionPreference = "Stop"
$root = (Resolve-Path (Join-Path $PSScriptRoot "..\..\..")).Path
Set-Location $root
$depsWin = Join-Path $root "dependencias_windows"
if (-not (Test-Path $depsWin)) { $depsWin = Join-Path $root "private\third_party" }

$dotnet = Join-Path $depsWin "dotnet\dotnet.exe"
if (-not (Test-Path $dotnet)) {
    $cmd = Get-Command dotnet -ErrorAction SilentlyContinue
    if (-not $cmd) { Write-Error "No se encontro .NET SDK 10. Ejecuta setup_windows.ps1."; exit 1 }
    $dotnet = $cmd.Source
}
if (-not $OutputDir) { $OutputDir = Join-Path $root "private\p4au\launcher" }
New-Item -ItemType Directory -Force $OutputDir | Out-Null

& $dotnet publish games\p4au\launcher\windows\P4AuLauncher.csproj -c Release -r win-x64 `
    --self-contained true -p:PublishSingleFile=true -p:IncludeNativeLibrariesForSelfExtract=true `
    -p:EnableWindowsTargeting=true -o $OutputDir
if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }
Write-Host ("OK: " + (Join-Path $OutputDir "P4AU-Launcher.exe"))
exit 0
