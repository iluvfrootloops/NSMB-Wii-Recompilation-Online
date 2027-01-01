# Clown cars online, 1-4 games off-screen and silent, for one or more seconds-long looks:
#   cars-test.ps1 -Out folder [-Count 3] [-First 1] [-Auto 11,11,11] [-After 0,0,22] [-Extras 'a=b','',''] [-Lag 0,200,0] [-Seconds 70] [-Every 3] [-Coop]
param([string]$Out, [int]$Count = 3, [int]$First = 1, [int[]]$Auto = @(11, 11, 11, 11), [int[]]$After = @(0, 0, 0, 0), [string[]]$Extras = @(), [int[]]$Lag = @(0, 200, 0, 80), [int]$Seconds = 70, [double]$Every = 3, [int]$ShotsFrom = 24, [int]$Port = 52149, [int]$Stomp = 100000, [string]$Place = 'course=8-24;area=3;entrance=1', [switch]$Coop)
. "$PSScriptRoot\quiet.ps1"
$env:NSMBW_NO_UPDATE_CHECK = '1'
$c = Split-Path $PSScriptRoot
New-Item -ItemType Directory -Force $Out | Out-Null
$src = "$c\src\native-build-newer\WiiCompiled.exe"; $want = (Get-FileHash -Algorithm MD5 $src).Hash
for ($n = $First; $n -lt $First + $Count; $n++) {
    $to = "$c\testrun\c$n\WiiCompiled.exe"
    for ($k = 0; $k -lt 60 -and (Get-FileHash -Algorithm MD5 $to -ErrorAction SilentlyContinue).Hash -ne $want; $k++) { try { Copy-Item $src $to -Force -ErrorAction Stop } catch { Start-Sleep 1 } }
}
& "$c\tools\sync-volume.ps1" | Out-Null
$free = (Get-CimInstance Win32_OperatingSystem).FreePhysicalMemory / 1MB
if ($free -lt 1.8 * $Count + 0.5) { throw ("not started: {0:N1} GB of memory free" -f $free) }
$srv = Start-Process "$c\server\bin\nsmbw-server.exe" -ArgumentList '--port', "$Port", '--bubbles', 'off' -PassThru -WindowStyle Hidden -RedirectStandardOutput "$Out\server.log"
$p = @{}; $logs = @{}; $t0 = Get-Date; $next = $ShotsFrom
try {
    while (((Get-Date) - $t0).TotalSeconds -lt $Seconds) {
        $t = ((Get-Date) - $t0).TotalSeconds
        for ($i = 0; $i -lt $Count; $i++) {
            if ($p[$i] -or $t -lt $After[$i] + 1.2 * $i) { continue }
            $d = "$c\testrun\c$($First + $i)"
            $env:NSMBW_ONLINE = "server=127.0.0.1:$Port;room=cars$PID;name=p$($i + 1);$Place;ready=1;autopilot=$($Auto[$i]);trace=8;stomp=$Stomp" + $(if ($Extras.Count -gt $i -and $Extras[$i]) { ";$($Extras[$i])" }) + $(if ($Lag[$i]) { ";lag=$($Lag[$i])" }) + $(if ($Coop) { ';coop=1' })
            $p[$i] = Start-Process "$d\WiiCompiled.exe" -WorkingDirectory $d -PassThru
            Start-Sleep -Milliseconds 900
            $logs[$i] = (Get-ChildItem "$d\UserData\NewerWiiSaveData\Logs" -Directory | Sort-Object LastWriteTime | Select-Object -Last 1).FullName + '\console.log'
        }
        if ($t -ge $next) {
            foreach ($i in @($p.Keys)) { if ($p[$i].HasExited) { "p$($i + 1) CLOSED by itself at $([int]$t) s" } else { & "$c\tools\shot.ps1" -ProcessId $p[$i].Id -Out ("$Out\p{0}_{1:D3}.jpg" -f ($i + 1), [int]$next) 2>$null | Out-Null } }
            $next += $Every
        }
        Start-Sleep -Milliseconds 100
    }
} finally {
    foreach ($i in @($p.Keys)) { if (-not $p[$i].HasExited) { Stop-Process -Id $p[$i].Id } }
    Start-Sleep -Milliseconds 1200
    foreach ($i in @($logs.Keys)) { Copy-Item $logs[$i] "$Out\p$($i + 1).log" }
    Remove-Item Env:NSMBW_ONLINE, Env:SDL_AUDIO_DRIVER -ErrorAction SilentlyContinue; Stop-Process -Id $srv.Id -ErrorAction SilentlyContinue
}
"done: $Out"
