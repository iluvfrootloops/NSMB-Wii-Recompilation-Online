# A session you play by hand (autopilot=9 only takes the menus into the course), logged (trace=3) and
# screenshotted (both windows, every -Every ms, into logs\manual\) until you close the game windows.
#   manual-session.ps1 [-Count 2] [-Course 1-1] [-Every 1000] [-Script '']
param([int]$Count = 2, [string]$Course = '1-1', [int]$Every = 1000, [string]$Script = '', [string]$Room = 'manual')
$c = Split-Path -Parent $PSScriptRoot
& "$c\tools\sync-volume.ps1"
$out = Join-Path $c 'logs\manual'
Remove-Item -Recurse -Force $out -ErrorAction SilentlyContinue
New-Item -ItemType Directory -Force $out | Out-Null
$srv = Start-Process -FilePath "$c\server\bin\nsmbw-server.exe" -ArgumentList '--port', '52143' `
    -RedirectStandardOutput "$out\server.log" -WindowStyle Hidden -PassThru
Start-Sleep -Milliseconds 500
$procs = @()
for ($i = 1; $i -le $Count; $i++) {
    $d = Join-Path $c "testrun\c$i"
    $s = if ($Script) { ";script=$Script" } else { '' }
    $env:NSMBW_ONLINE = "server=127.0.0.1:52143;room=$Room;name=Player$i;course=$Course;ready=1;autopilot=9;trace=3$s"
    $env:NSMBW_NO_UPDATE_CHECK = '1'
    $procs += Start-Process -FilePath (Join-Path $d 'WiiCompiled.exe') -WorkingDirectory $d -PassThru
    Start-Sleep -Milliseconds 800
}
Remove-Item Env:NSMBW_ONLINE -ErrorAction SilentlyContinue
"started clients $($procs.Id -join ', '), server $($srv.Id)"
$n = 0
while ($procs | Where-Object { -not $_.HasExited }) {
    for ($i = 0; $i -lt $procs.Count; $i++) {
        if (-not $procs[$i].HasExited) {
            & "$c\tools\shot.ps1" -ProcessId $procs[$i].Id -Out ("$out\c{0}_{1:D4}.jpg" -f ($i + 1), $n) 2>$null | Out-Null
        }
    }
    $n++
    Start-Sleep -Milliseconds $Every
}
Stop-Process -Id $srv.Id -ErrorAction SilentlyContinue
for ($i = 1; $i -le $Count; $i++) {
    $l = Get-ChildItem "$c\testrun\c$i\UserData\NewerWiiSaveData\Logs" | Sort-Object LastWriteTime | Select-Object -Last 1
    Copy-Item "$($l.FullName)\console.log" "$out\c$i.log"
}
"closed: $n screenshot rounds, logs in $out"
