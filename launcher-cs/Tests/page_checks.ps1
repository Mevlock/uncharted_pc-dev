# The page's own checks (page_checks.js) in the published launcher: hidden test window (UNCHARTED_SHOT: never shown,
# never activated, muted), fresh temporary folders, no network, no game. Refuses to run while a game (bb-probe.exe)
# runs. Exit code: the number of failed checks (or 99 when the page did not report).
#   powershell -NoProfile -ExecutionPolicy Bypass -File launcher-cs\Tests\page_checks.ps1 [-Exe path] [-PortDir dir]
param([string]$Exe = '', [string]$PortDir = '')
$here = Split-Path -Parent $MyInvocation.MyCommand.Path; $cs = Split-Path -Parent $here
if (-not $Exe) { $Exe = Join-Path $cs 'out\win\UnchartedLauncher.exe' }
if (-not $PortDir) { $PortDir = Split-Path -Parent $cs }
if (Get-Process -Name 'bb-probe' -ErrorAction SilentlyContinue) { Write-Output 'a game (bb-probe.exe) is running: not now'; exit 98 }
$tmp = Join-Path ([IO.Path]::GetTempPath()) ('uc_pagecheck_' + [Guid]::NewGuid().ToString('N').Substring(0, 8))
New-Item -ItemType Directory -Force $tmp | Out-Null
try {
    $env:APPDATA = "$tmp\appdata"; $env:BB_DATA_DIR = "$tmp\data"; $env:UNCHARTED_TEST_ROOT = "$tmp\root"
    $env:UNCHARTED_PORT_DIR = $PortDir; $env:UNCHARTED_OFFLINE = '1'; $env:BB_PROBE = 'none'
    $env:UNCHARTED_SHOT = "$tmp\end.png@30000"; $env:UNCHARTED_TEST_PICK = "$tmp\mine.png"
    # a picture of the player's own for the picture editor's checks: 400 x 200, red left half, blue right half
    Add-Type -AssemblyName System.Drawing
    $bmp = New-Object System.Drawing.Bitmap 400, 200; $g = [System.Drawing.Graphics]::FromImage($bmp)
    $g.FillRectangle([System.Drawing.Brushes]::Red, 0, 0, 200, 200); $g.FillRectangle([System.Drawing.Brushes]::Blue, 200, 0, 200, 200)
    $bmp.Save("$tmp\mine.png", [System.Drawing.Imaging.ImageFormat]::Png); $g.Dispose(); $bmp.Dispose()
    $env:UNCHARTED_SHOT_JS = "window.PAGE_ART = " + (ConvertTo-Json "$tmp\mine.png") + ";`n" + (Get-Content (Join-Path $here 'page_checks.js') -Raw)
    $p = Start-Process -FilePath $Exe -PassThru
    if (-not $p.WaitForExit(60000)) { Stop-Process -Id $p.Id -Force }
    $lines = Get-Content "$tmp\root\launcher\launcher.log" -ErrorAction SilentlyContinue | Select-String 'page: CHECK|page: .*Error' | ForEach-Object { $_.Line -replace '^.*page: ', '' }
    $lines
    $done = $lines | Where-Object { $_ -like 'CHECK done *' } | Select-Object -Last 1
    if (-not $done) { exit 99 }
    $a, $b = ($done -replace 'CHECK done ', '').Split('/')
    exit ([int]$b - [int]$a)
}
finally { Remove-Item -Recurse -Force $tmp -ErrorAction SilentlyContinue }
