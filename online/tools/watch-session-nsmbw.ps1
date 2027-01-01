# Two (or -Count) games of the PLAIN New Super Mario Bros. Wii online build for the user to play: no script,
# no autopilot, with sound. Copies in testrun-nsmbw\cN (the exe from src\native-build, the game from fresh\game).
# Logs and a screenshot a second go to logs\watch-nsmbw\ until every window is closed.
param([int]$Count = 2, [string]$Server = '127.0.0.1:52150', [string]$Room = 'default', [string]$Name = 'player', [int[]]$Lag = @(0,50), [int]$Every = 1000)
$c = Split-Path -Parent $PSScriptRoot
Remove-Item Env:SDL_AUDIO_DRIVER,Env:AURORA_TEST_NOACTIVATE -ErrorAction SilentlyContinue
$out = Join-Path $c 'logs\watch-nsmbw'
if (Test-Path $out) { Move-Item $out (Join-Path $c ("logs\watch-nsmbw_" + (Get-Item $out).LastWriteTime.ToString('yyyyMMdd_HHmmss'))) }
New-Item -ItemType Directory -Force $out | Out-Null
$procs = @()
for ($i = 1; $i -le $Count; $i++) {
    $d = "$c\testrun-nsmbw\c$i"
    $env:NSMBW_ONLINE = "server=$Server;room=$Room;name=$Name$i"
    if ($Lag.Count -ge $i -and $Lag[$i-1] -gt 0) { $env:NSMBW_ONLINE += ";lag=$($Lag[$i-1])" }
    $env:NSMBW_NO_UPDATE_CHECK = '1'
    $procs += Start-Process "$d\WiiCompiled.exe" -WorkingDirectory $d -PassThru
    Start-Sleep -Milliseconds 1500
}
Remove-Item Env:NSMBW_ONLINE -ErrorAction SilentlyContinue
"started games $(($procs | ForEach-Object Id) -join ', ') on $Server room $Room"
$sw = [Diagnostics.Stopwatch]::StartNew()
while (@($procs | Where-Object { -not $_.HasExited }).Count -gt 0) {
    Start-Sleep -Milliseconds $Every
    for ($i = 0; $i -lt $procs.Count; $i++) { if (-not $procs[$i].HasExited) { & "$c\tools\shot.ps1" -ProcessId $procs[$i].Id -Out ("$out\c{0}_{1:0000}.jpg" -f ($i+1), $sw.Elapsed.TotalSeconds) | Out-Null } }
}
for ($i = 1; $i -le $Count; $i++) {
    $log = Get-ChildItem "$c\testrun-nsmbw\c$i\UserData\Logs" -Directory | Sort-Object LastWriteTime | Select-Object -Last 1
    Copy-Item "$($log.FullName)\console.log" "$out\c$i.log"
    Get-ChildItem $log.FullName -Filter 'crash_*.txt' | ForEach-Object { Copy-Item $_.FullName "$out\c$i_$($_.Name)" }
}
"games closed, logs in $out"
