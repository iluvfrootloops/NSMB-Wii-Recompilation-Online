# two test games, each with its own options: duo.ps1 -Out f -A "opts" -B "opts" -First 1 -Port n -Seconds s [-Course 8-24] [-After s] [-Solo] [-Exe path]
# Silent and off-screen: set SDL_AUDIO_DRIVER=dummy and AURORA_TEST_NOACTIVATE=1 first. Out must be an absolute path.
param([string]$Out,[string]$A,[string]$B,[int]$First=1,[int]$Port=52151,[int]$Seconds=80,[int]$After=0,[string]$Exe='',[switch]$Solo,[string]$Course='8-24',[int]$Gap=250,[double]$From=24)
$c='<work folder>\NSMBW-0.5.0-windows-x64\online'
. "$c\tools\quiet.ps1"; Remove-Item Env:AURORA_TEST_NOACTIVATE -ErrorAction SilentlyContinue; $env:NSMBW_NO_UPDATE_CHECK='1'
New-Item -ItemType Directory -Force $Out | Out-Null
if ($Exe) { foreach ($i in 0,1) { Copy-Item $Exe "$c\testrun\c$($First+$i)\WiiCompiled.exe" -Force } } else { & "$c\tools\fresh-exe.ps1" -First $First }
& "$c\tools\sync-volume.ps1" | Out-Null
$srv = Start-Process "$c\server\bin\nsmbw-server.exe" -ArgumentList '--port',"$Port",'--bubbles','off' -PassThru -WindowStyle Hidden -RedirectStandardOutput "$Out\server.log"
$p=@(); $logs=@(); $o=$A,$B
try {
  foreach ($i in 0,1) {
    if ($i -and $After) { Start-Sleep $After }
    $d="$c\testrun\c$($First+$i)"; $env:NSMBW_ONLINE="server=127.0.0.1:$Port;room=duo$Port$(if($Solo){$i});name=T$($i+1);course=$Course;ready=1;$($o[$i])"
    if ($i -eq 0) { Remove-Item Env:SDL_AUDIO_DRIVER -ErrorAction SilentlyContinue } else { $env:SDL_AUDIO_DRIVER='dummy' }   # game 1 with its sound (asked 2026-12-31), game 2 silent
    $p += Start-Process "$d\WiiCompiled.exe" -WorkingDirectory $d -PassThru
    Start-Sleep -Milliseconds 1200
    $logs += (Get-ChildItem "$d\UserData\NewerWiiSaveData\Logs" -Directory | Sort-Object LastWriteTime | Select-Object -Last 1).FullName + '\console.log'
  }
  $sw=[Diagnostics.Stopwatch]::StartNew(); $closed=$false
  while ($sw.Elapsed.TotalSeconds -lt $Seconds -and -not $closed) { Start-Sleep -Milliseconds $Gap
    $t=$sw.Elapsed.TotalSeconds
    foreach ($i in 0,1) { if ($p[$i].HasExited) { "game $($i+1) CLOSED (code $($p[$i].ExitCode)) at $t"; $closed=$true } elseif ($t -gt $From) { & "$c\tools\shot.ps1" -ProcessId $p[$i].Id -Out ("$Out\c{0}_{1:000.00}.jpg" -f ($i+1),$t) | Out-Null } }
  }
} finally {
  foreach ($q in $p) { if (-not $q.HasExited) { Stop-Process -Id $q.Id } }
  Stop-Process -Id $srv.Id -ErrorAction SilentlyContinue; Remove-Item Env:NSMBW_ONLINE -ErrorAction SilentlyContinue
  Start-Sleep 1; foreach ($i in 0..($logs.Count-1)) { Copy-Item $logs[$i] "$Out\c$($i+1).log" }
}
"done $Out"
