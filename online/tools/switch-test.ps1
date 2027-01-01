# Two games on the skull blocks of Bowser's Keep (area 2): one on a block that fires a statue, the other beside it, and the other way round.
#   switch-test.ps1 -Out folder [-First 5] [-Lag 200]
param([string]$Out, [int]$First = 5, [int]$Port = 52147, [int]$Lag = 200, [int]$Seconds = 50, [string[]]$Spots = @('840,-540/1224,-540/960,-540', '960,-540/1310,-540/840,-540'))
. "$PSScriptRoot\quiet.ps1"
$c = Split-Path $PSScriptRoot; New-Item -ItemType Directory -Force $Out | Out-Null
& "$c\tools\fresh-exe.ps1" -First $First; & "$c\tools\sync-volume.ps1" | Select-Object -Last 1
$srv = Start-Process "$c\server\bin\nsmbw-server.exe" -ArgumentList '--port', "$Port", '--bubbles', 'off' -PassThru -WindowStyle Hidden -RedirectStandardOutput "$Out\server.log"
$p = @(); $logs = @()
try {
    for ($i = 0; $i -lt 2; $i++) {
        $d = "$c\testrun\c$($First + $i)"; $env:NSMBW_NO_UPDATE_CHECK = '1'
        $env:NSMBW_ONLINE = "server=127.0.0.1:$Port;room=sw$PID;name=Tester$($i + 1);course=8-24;area=1;entrance=0;ready=1;autopilot=6;trace=4;arena=1;stand=1;spots=$($Spots[$i])" + $(if ($i) { ";lag=$Lag" })
        $p += Start-Process "$d\WiiCompiled.exe" -WorkingDirectory $d -PassThru
        Start-Sleep -Milliseconds 1500
        $logs += (Get-ChildItem "$d\UserData\NewerWiiSaveData\Logs" -Directory | Sort-Object LastWriteTime | Select-Object -Last 1).FullName + '\console.log'
    }
    for ($t = 0; $t -lt $Seconds; $t++) {
        Start-Sleep 1
        for ($i = 0; $i -lt 2; $i++) {
            if ($p[$i].HasExited) { "game $($i + 1) CLOSED by itself (code $($p[$i].ExitCode))" }
            elseif ($t -gt 20) { & "$c\tools\shot.ps1" -ProcessId $p[$i].Id -Out ("$Out\c{0}_{1:D3}.jpg" -f ($i + 1), $t) 2>$null | Out-Null }
        }
    }
} finally {
    foreach ($q in $p) { if (-not $q.HasExited) { Stop-Process -Id $q.Id } }
    Remove-Item Env:NSMBW_ONLINE -ErrorAction SilentlyContinue; Stop-Process -Id $srv.Id -ErrorAction SilentlyContinue
    Start-Sleep 1; for ($i = 0; $i -lt $logs.Count; $i++) { Copy-Item $logs[$i] "$Out\c$($i + 1).log" }
}
