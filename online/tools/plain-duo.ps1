# Two scripted test games of the PLAIN build (testrun-nsmbw\c1, c2; exe from src\native-build), on a server of their
# own: plain-duo.ps1 -Out <abs folder> -A "opts" -B "opts" [-Seconds 90] [-Shot 5] [-From 30]. Visible, silent.
param([string]$Out,[string]$A='autopilot=6',[string]$B='autopilot=6',[int]$Seconds=90,[int]$Port=52152,[int]$Shot=5,[int]$From=30,[int]$LagB=50)
$c = Split-Path -Parent $PSScriptRoot
. "$c\tools\quiet.ps1"; Remove-Item Env:AURORA_TEST_NOACTIVATE -ErrorAction SilentlyContinue; $env:NSMBW_NO_UPDATE_CHECK='1'; $env:SDL_AUDIO_DRIVER='dummy'
New-Item -ItemType Directory -Force $Out | Out-Null
foreach ($i in 1,2) { Copy-Item "$c\src\native-build\WiiCompiled.exe" "$c\testrun-nsmbw\c$i\WiiCompiled.exe" -Force }
$srv = Start-Process "$c\server\bin\nsmbw-server.exe" -ArgumentList '--port',"$Port" -PassThru -WindowStyle Hidden -RedirectStandardOutput "$Out\server.log"
$p=@(); $o=$A,$B
try {
  foreach ($i in 0,1) {
    $d="$c\testrun-nsmbw\c$($i+1)"; $env:NSMBW_ONLINE="server=127.0.0.1:$Port;room=plain;name=T$($i+1);lag=$($LagB*$i);$($o[$i])"
    $p += Start-Process "$d\WiiCompiled.exe" -WorkingDirectory $d -PassThru; Start-Sleep -Milliseconds 1200
  }
  $sw=[Diagnostics.Stopwatch]::StartNew()
  while ($sw.Elapsed.TotalSeconds -lt $Seconds) { Start-Sleep $Shot; $t=$sw.Elapsed.TotalSeconds
    foreach ($i in 0,1) { if ($p[$i].HasExited) { "game $($i+1) CLOSED (code $($p[$i].ExitCode))" } elseif ($t -gt $From) { & "$c\tools\shot.ps1" -ProcessId $p[$i].Id -Out ("$Out\c{0}_{1:000}.jpg" -f ($i+1),$t) | Out-Null } } }
} finally {
  foreach ($q in $p) { if (-not $q.HasExited) { Stop-Process -Id $q.Id } }
  Stop-Process -Id $srv.Id -ErrorAction SilentlyContinue; Remove-Item Env:NSMBW_ONLINE -ErrorAction SilentlyContinue
  Start-Sleep 1
  foreach ($i in 1,2) { $l = Get-ChildItem "$c\testrun-nsmbw\c$i\UserData\Logs" -Directory | Sort-Object LastWriteTime | Select-Object -Last 1; Copy-Item "$($l.FullName)\console.log" "$Out\c$i.log" }
}
"done"
