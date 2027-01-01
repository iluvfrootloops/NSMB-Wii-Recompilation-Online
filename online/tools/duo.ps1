# two test games, each with its own options: duo.ps1 -Out f -A "opts" -B "opts" -First 1 -Port n -Seconds s [-Course 8-24] [-After s] [-Solo] [-Exe path]
# Silent and off-screen: set SDL_AUDIO_DRIVER=dummy and AURORA_TEST_NOACTIVATE=1 first. Out must be an absolute path.
param([string]$Out,[string]$A,[string]$B,[int]$First=1,[int]$Port=52151,[int]$Seconds=80,[int]$After=0,[string]$Exe='',[switch]$Solo,[string]$Course='8-24')
$c=Split-Path -Parent $PSScriptRoot
. "$c\tools\quiet.ps1"; $env:NSMBW_NO_UPDATE_CHECK='1'
New-Item -ItemType Directory -Force $Out | Out-Null
if ($Exe) { foreach ($i in 0,1) { Copy-Item $Exe "$c\testrun\c$($First+$i)\WiiCompiled.exe" -Force } } else { & "$c\tools\fresh-exe.ps1" -First $First }
& "$c\tools\sync-volume.ps1" | Out-Null
$srv = Start-Process "$c\server\bin\nsmbw-server.exe" -ArgumentList '--port',"$Port",'--bubbles','off' -PassThru -WindowStyle Hidden -RedirectStandardOutput "$Out\server.log"
$p=@(); $logs=@(); $o=$A,$B
try {
  foreach ($i in 0,1) {
    if ($i -and $After) { Start-Sleep $After }
    $d="$c\testrun\c$($First+$i)"; $env:NSMBW_ONLINE="server=127.0.0.1:$Port;room=duo$Port$(if($Solo){$i});name=T$($i+1);course=$Course;ready=1;$($o[$i])"
    $p += Start-Process "$d\WiiCompiled.exe" -WorkingDirectory $d -PassThru
    Start-Sleep -Milliseconds 1200
    $logs += (Get-ChildItem "$d\UserData\NewerWiiSaveData\Logs" -Directory | Sort-Object LastWriteTime | Select-Object -Last 1).FullName + '\console.log'
  }
  for ($t=0; $t -lt $Seconds; $t+=2) { Start-Sleep 2
    foreach ($i in 0,1) { if ($p[$i].HasExited) { "game $($i+1) CLOSED (code $($p[$i].ExitCode)) at $t"; $t=9999 } elseif ($t -gt 24) { & "$c\tools\shot.ps1" -ProcessId $p[$i].Id -Out ("$Out\c{0}_{1:D3}.jpg" -f ($i+1),$t) 2>$null | Out-Null } } }
} finally {
  foreach ($q in $p) { if (-not $q.HasExited) { Stop-Process -Id $q.Id } }
  Stop-Process -Id $srv.Id -ErrorAction SilentlyContinue; Remove-Item Env:NSMBW_ONLINE -ErrorAction SilentlyContinue
  Start-Sleep 1; foreach ($i in 0..($logs.Count-1)) { Copy-Item $logs[$i] "$Out\c$($i+1).log" }
}
"done $Out"
