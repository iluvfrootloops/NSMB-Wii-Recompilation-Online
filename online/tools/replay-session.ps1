# Plays back a recorded watch session (tools\watch-session.ps1 records each game's remote in courses to
# cN.inputs, every input with the wall clock time it was made) in new games on this PC: the autopilot takes
# them into the course, where they stand until one start time; from then on each game plays its recording
# with the timing it was recorded with (the two recordings line up with each other as they were played).
#   replay-session.ps1 [-Dir logs\watch] [-Lead 50] [-Every 1000] [-Course 1-1]
# Logs and screenshots (every -Every ms) go to logs\replay\. The games are closed after the recordings
# end (+20 s), or when they have all exited.
param([string]$Dir = '', [int]$Lead = 50, [int]$Every = 1000, [string]$Course = '1-1')
. "$PSScriptRoot\quiet.ps1"
$c = Split-Path -Parent $PSScriptRoot
& "$c\tools\sync-volume.ps1"
if (-not $Dir) { $Dir = Join-Path $c 'logs\watch' }
$out = Join-Path $c 'logs\replay'
Remove-Item -Recurse -Force $out -ErrorAction SilentlyContinue
New-Item -ItemType Directory -Force $out | Out-Null

# Each record: u32 entry, u32 frame, i64 wall ms, then the remote sample (the rest of the record).
$files = @(Get-ChildItem $Dir -Filter 'c*.inputs' | Sort-Object Name)
if ($files.Count -eq 0) { "no recordings in $Dir"; exit 1 }
$firsts = @(); $lasts = @()
foreach ($f in $files) {
    $b = [IO.File]::ReadAllBytes($f.FullName)
    $firsts += [BitConverter]::ToInt64($b, 8)
    $size = 92   # 8 (entry, frame) + 8 (wall ms) + 76 (WiiRemoteInput::KpadSample)
    if ($b.Length % $size -ne 0) { "warning: $($f.Name) is not whole $size-byte records" }
    $lasts += [BitConverter]::ToInt64($b, $b.Length - $size + 8)
}
$base = ($firsts | Measure-Object -Minimum).Minimum
$span = (($lasts | Measure-Object -Maximum).Maximum - $base) / 1000
$at = [DateTimeOffset]::UtcNow.ToUnixTimeMilliseconds() + $Lead * 1000
"recordings: $($files.Name -join ', '), $([int]$span) s; playing from $Lead s from now"

$srv = Start-Process -FilePath "$c\server\bin\nsmbw-server.exe" -ArgumentList '--port', '52145' `
    -RedirectStandardOutput "$out\server.log" -WindowStyle Hidden -PassThru
Start-Sleep -Milliseconds 500
$procs = @()
for ($i = 1; $i -le $files.Count; $i++) {
    $d = Join-Path $c "testrun\c$i"
    $env:NSMBW_ONLINE = "server=127.0.0.1:52145;room=replay;name=Player$i;course=$Course;ready=1;autopilot=6;trace=3;" +
                        "replay=$($files[$i-1].FullName);replaybase=$base;replayat=$at"
    $env:NSMBW_NO_UPDATE_CHECK = '1'
    $procs += Start-Process -FilePath "$d\WiiCompiled.exe" -WorkingDirectory $d -PassThru
    Start-Sleep -Milliseconds 800
}
Remove-Item Env:NSMBW_ONLINE -ErrorAction SilentlyContinue
$end = (Get-Date).AddSeconds($Lead + $span + 20)
$n = 0
while (($procs | Where-Object { -not $_.HasExited }) -and (Get-Date) -lt $end) {
    for ($i = 0; $i -lt $procs.Count; $i++) {
        if (-not $procs[$i].HasExited) {
            & "$c\tools\shot.ps1" -ProcessId $procs[$i].Id -Out ("$out\c{0}_{1:D5}.jpg" -f ($i + 1), $n) 2>$null | Out-Null
        }
    }
    $n++
    Start-Sleep -Milliseconds $Every
}
$exited = @()
for ($i = 0; $i -lt $procs.Count; $i++) {
    if ($procs[$i].HasExited) { $exited += "c$($i+1) exited by itself (code $($procs[$i].ExitCode))" }
    else { Stop-Process -Id $procs[$i].Id -ErrorAction SilentlyContinue }
}
Stop-Process -Id $srv.Id -ErrorAction SilentlyContinue
Start-Sleep -Milliseconds 500
for ($i = 1; $i -le $procs.Count; $i++) {
    $l = Get-ChildItem "$c\testrun\c$i\UserData\NewerWiiSaveData\Logs" -Directory | Sort-Object LastWriteTime | Select-Object -Last 1
    Copy-Item (Join-Path $l.FullName 'console.log') "$out\c$i.log" -ErrorAction SilentlyContinue
    $crash = Get-ChildItem $l.FullName -Filter 'crash*' -ErrorAction SilentlyContinue
    if ($crash) { "c$i CRASHED: $($crash.Name -join ', ') in $($l.FullName)" }
}
$exited
"replay done: $n screenshot rounds, logs in $out"
