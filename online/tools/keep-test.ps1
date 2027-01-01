# Bowser's Keep, couch co-op beside online: one couch game (c7) and an online pair (c5, c6), two players flying and shooting in each.
#   keep-test.ps1 -Out folder [-Seconds 75] [-Stomp 100000 (unhurt) or 0] [-SecondAfter 0] [-Lag 200]
param([string]$Out, [int]$Seconds = 75, [int]$Stomp = 100000, [int]$SecondAfter = 0, [int]$First = 5, [switch]$Rocks, [int]$Life = 0, [int[]]$Chars = @(), [int]$Lag = 200, [int]$Port = 52146, [ValidateSet('both', 'couch', 'online')][string]$Only = 'both', [string]$Place = 'course=8-24;area=3;entrance=1')
. "$PSScriptRoot\quiet.ps1"
$env:NSMBW_NO_UPDATE_CHECK = '1'
$c = Split-Path $PSScriptRoot
New-Item -ItemType Directory -Force $Out | Out-Null
if ($Only -ne 'couch') { & "$c\tools\fresh-exe.ps1" -First $First }; if ($Only -ne 'online') { & "$c\tools\fresh-exe.ps1" -First 7 }
& "$c\tools\sync-volume.ps1" | Select-Object -Last 1
$srv = Start-Process "$c\server\bin\nsmbw-server.exe" -ArgumentList '--port', "$Port", '--bubbles', 'off' -PassThru -WindowStyle Hidden -RedirectStandardOutput "$Out\server.log"
$which = switch ($Only) { 'couch' { , 2 } 'online' { 0, 1 } default { 2, 0, 1 } }
$free = (Get-CimInstance Win32_OperatingSystem).FreePhysicalMemory / 1MB; $need = 1.8 * @($which).Count + 0.5
if ($free -lt $need) { Stop-Process -Id $srv.Id; throw ("not started: {0:N1} GB of memory free, {1:N1} needed" -f $free, $need) }
$p = @(); $logs = @(); $names = 'on1', 'on2', 'couch'; $dirs = $First, ($First + 1), 7
try {
    foreach ($i in $which) {
        if ($i -eq 1 -and $SecondAfter) { Start-Sleep $SecondAfter }
        $d = "$c\testrun\c$($dirs[$i])"
        $env:NSMBW_ONLINE = "server=127.0.0.1:$Port;room=keep$(if ($i -eq 2) { 'couch' })$PID;name=$($names[$i]);$Place;ready=1;autopilot=$(if ($Rocks -and $i -eq 1) { 12 } else { 11 });trace=8;stomp=$Stomp" + $(if ($Life) { ";life=$Life" }) + $(if ($Chars.Count -gt $i) { ";char=$($Chars[$i])" }) + $(if ($i -eq 1 -and $Lag) { ";lag=$Lag" }) + $(if ($i -eq 2) { ';coop=1' })
        $p += [pscustomobject]@{ N = $names[$i]; P = Start-Process "$d\WiiCompiled.exe" -WorkingDirectory $d -PassThru }
        Start-Sleep -Milliseconds 1200
        $logs += [pscustomobject]@{ N = $names[$i]; L = (Get-ChildItem "$d\UserData\NewerWiiSaveData\Logs" -Directory | Sort-Object LastWriteTime | Select-Object -Last 1).FullName + '\console.log' }
    }
    for ($t = 0; $t -lt $Seconds; $t += 3) {
        Start-Sleep 3
        foreach ($q in $p) { if ($q.P.HasExited) { "$($q.N) CLOSED by itself at $t s (code $($q.P.ExitCode))" } else { & "$c\tools\shot.ps1" -ProcessId $q.P.Id -Out ("$Out\{0}_{1:D3}.jpg" -f $q.N, $t) 2>$null | Out-Null } }
        if (@($p | Where-Object { $_.P.HasExited }).Count) { break }
    }
} finally {
    foreach ($q in $p) { if (-not $q.P.HasExited) { Stop-Process -Id $q.P.Id } }
    Start-Sleep -Milliseconds 1200
    foreach ($q in $logs) { Copy-Item $q.L "$Out\$($q.N).log" }
    Remove-Item Env:NSMBW_ONLINE, Env:SDL_AUDIO_DRIVER -ErrorAction SilentlyContinue; Stop-Process -Id $srv.Id -ErrorAction SilentlyContinue
}
