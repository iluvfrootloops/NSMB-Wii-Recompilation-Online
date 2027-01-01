# one couch co-op test game (Luigi on a scripted second remote): solo.ps1 -Out f -A "opts" -Seconds s [-Course 1-1] [-Gap ms] [-From s]
param([string]$Out,[string]$A,[int]$Port=52151,[int]$Seconds=60,[string]$Course='1-1',[int]$Gap=250,[double]$From=24)
$c='<work folder>\NSMBW-0.5.0-windows-x64\online'
. "$c\tools\quiet.ps1"; Remove-Item Env:AURORA_TEST_NOACTIVATE -ErrorAction SilentlyContinue; $env:NSMBW_NO_UPDATE_CHECK='1'
New-Item -ItemType Directory -Force $Out | Out-Null
& "$c\tools\fresh-exe.ps1" -First 1
& "$c\tools\sync-volume.ps1" | Out-Null
$srv = Start-Process "$c\server\bin\nsmbw-server.exe" -ArgumentList '--port',"$Port",'--bubbles','off' -PassThru -WindowStyle Hidden -RedirectStandardOutput "$Out\server.log"
$p=$null; $log=''
try {
  $d="$c\testrun\c1"; $env:NSMBW_INPUT_SCRIPT='99999999:A:1:2'; $env:NSMBW_SCRIPT_REMOTES='2'
  $env:NSMBW_ONLINE="server=127.0.0.1:$Port;room=solo$Port;name=T1;course=$Course;ready=1;coop=1;$A"
  Remove-Item Env:SDL_AUDIO_DRIVER -ErrorAction SilentlyContinue   # with its sound (asked 2026-12-31)
  $p = Start-Process "$d\WiiCompiled.exe" -WorkingDirectory $d -PassThru
  Start-Sleep -Milliseconds 1500
  $log = (Get-ChildItem "$d\UserData\NewerWiiSaveData\Logs" -Directory | Sort-Object LastWriteTime | Select-Object -Last 1).FullName + '\console.log'
  $sw=[Diagnostics.Stopwatch]::StartNew()
  while ($sw.Elapsed.TotalSeconds -lt $Seconds -and -not $p.HasExited) { Start-Sleep -Milliseconds $Gap
    $t=$sw.Elapsed.TotalSeconds
    if ($t -gt $From) { & "$c\tools\shot.ps1" -ProcessId $p.Id -Out ("$Out\c1_{0:000.00}.jpg" -f $t) | Out-Null }
  }
  if ($p.HasExited) { "game CLOSED (code $($p.ExitCode))" }
} finally {
  if ($p -and -not $p.HasExited) { Stop-Process -Id $p.Id }
  Stop-Process -Id $srv.Id -ErrorAction SilentlyContinue
  Remove-Item Env:NSMBW_ONLINE,Env:NSMBW_INPUT_SCRIPT,Env:NSMBW_SCRIPT_REMOTES -ErrorAction SilentlyContinue
  Start-Sleep 1; if ($log) { Copy-Item $log "$Out\c1.log" }
}
"done"
