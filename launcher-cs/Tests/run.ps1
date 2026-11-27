# The launcher's tests: the stand-in Uncharted.exe and the launcher published first (the process tests start them),
# then the checks. Nothing outside temporary folders is written; no game starts.
#   powershell -NoProfile -ExecutionPolicy Bypass -File launcher-cs\Tests\run.ps1 [-NoPublish]
param([switch]$NoPublish)
$ErrorActionPreference = 'Stop'
$here = Split-Path -Parent $MyInvocation.MyCommand.Path; $cs = Split-Path -Parent $here
$env:DOTNET_CLI_TELEMETRY_OPTOUT = '1'; $env:DOTNET_NOLOGO = '1'
if (-not $NoPublish) {
    & dotnet publish (Join-Path $here 'Stub\Stub.csproj') -c Release -r win-x64 --self-contained false -p:PublishSingleFile=true -o (Join-Path $cs 'out\stub') -v q
    if ($LASTEXITCODE) { throw 'stub publish failed' }
    & powershell -NoProfile -ExecutionPolicy Bypass -File (Join-Path $cs 'build.ps1') -Version v0.0.0-test -Rid win-x64
    if ($LASTEXITCODE) { throw 'launcher publish failed' }
}
& dotnet run --project (Join-Path $here 'Uncharted.Tests.csproj') -v q
exit $LASTEXITCODE
