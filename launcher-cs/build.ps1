# Builds the Uncharted launcher: one self-contained file per system (no .NET needed on the player's PC).
#   powershell -NoProfile -ExecutionPolicy Bypass -File launcher-cs\build.ps1 -Version v0.4.0 [-Rid win-x64|linux-x64|all]
# Output: launcher-cs\out\UnchartedLauncher.exe (Windows) and launcher-cs\out\uncharted-launcher (Linux).
# (After the Triforce launcher's build.ps1, GPL-3.0-or-later; its icon step is left out: we use launcher\uncharted.ico.)
param([string]$Version = 'dev', [string]$Rid = 'win-x64', [string]$Dotnet = 'dotnet')
$ErrorActionPreference = 'Stop'
$here = Split-Path -Parent $MyInvocation.MyCommand.Path; $repo = Split-Path -Parent $here
$env:DOTNET_CLI_TELEMETRY_OPTOUT = '1'; $env:DOTNET_NOLOGO = '1'

# The options table must match the Python one it is generated from.
& python (Join-Path $repo 'tools\export_options.py') --check
if ($LASTEXITCODE) { throw 'launcher-cs\ui\options.json is out of date: run python tools\export_options.py' }

$out = Join-Path $here 'out'; New-Item -ItemType Directory -Force $out | Out-Null
$numeric = if ($Version -match '(\d+)\.(\d+)\.(\d+)') { "$($Matches[1]).$($Matches[2]).$($Matches[3])" } else { '0.0.0' }
$common = @('-c', 'Release', "-p:Version=$numeric", "-p:InformationalVersion=$Version", "-p:LauncherVersion=$Version", '-nowarn:MSB3277', '-v', 'q')
if ($Rid -in 'all', 'win-x64') {
    & $Dotnet publish (Join-Path $here 'App\Uncharted.Launcher.csproj') -f net10.0-windows -r win-x64 -o (Join-Path $out 'win') @common
    if ($LASTEXITCODE) { throw 'windows publish failed' }
    Copy-Item (Join-Path $out 'win\UnchartedLauncher.exe') $out -Force
}
if ($Rid -in 'all', 'linux-x64') {
    & $Dotnet publish (Join-Path $here 'App\Uncharted.Launcher.csproj') -f net10.0 -r linux-x64 -o (Join-Path $out 'linux') @common
    if ($LASTEXITCODE) { throw 'linux publish failed' }
    Copy-Item (Join-Path $out 'linux\uncharted-launcher') $out -Force
}
Get-ChildItem $out -File | ForEach-Object { '{0,-24} {1,8:N1} MB' -f $_.Name, ($_.Length / 1MB) }
