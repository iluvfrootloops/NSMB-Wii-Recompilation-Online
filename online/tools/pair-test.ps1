# Two silent games off-screen in one place, the second later than the first, with trace: 
#   pair-test.ps1 -Out folder -Exe exe [-First 1] [-Place 'course=8-16;area=1;entrance=0'] [-Spots 'x,y','x,y'] [-After 12] [-Extras '','']
param([string]$Out, [string]$Exe, [int]$First = 1, [int]$Port = 52141, [int]$Lag = 50, [int]$Seconds = 60, [int]$After = 12, [int]$ShotsFrom = 30, [int]$Every = 5, [string]$Trace = '6', [int]$Auto = 6,
      [string]$Place = 'course=8-16;area=1;entrance=0', [string[]]$Spots = @(), [string[]]$Extras = @('', ''))
. "$PSScriptRoot\quiet.ps1"
$c = Split-Path $PSScriptRoot; New-Item -ItemType Directory -Force $Out | Out-Null
$env:NSMBW_NO_UPDATE_CHECK = '1'
function Md5([string]$f) { try { $h = [Security.Cryptography.MD5]::Create(); $i = [IO.File]::Open($f, 'Open', 'Read', 'ReadWrite'); try { [BitConverter]::ToString($h.ComputeHash($i)) } finally { $i.Close() } } catch { "none: $($_.Exception.Message)" } }
$want = Md5 $Exe
foreach ($n in $First, ($First + 1)) {
    $to = "$c\testrun\c$n\WiiCompiled.exe"; $why = ''
    for ($k = 0; $k -lt 15 -and (Md5 $to) -ne $want; $k++) { try { [IO.File]::Copy($Exe, $to, $true) } catch { $why = $_.Exception.Message; Start-Sleep 1 } }
    if ((Md5 $to) -ne $want) { throw "c$n has not got $Exe ($want / $(Md5 $to)): $why" }
}
& "$c\tools\sync-volume.ps1" | Select-Object -Last 1
$srv = Start-Process "$c\server\bin\nsmbw-server.exe" -ArgumentList '--port', "$Port", '--bubbles', 'off' -PassThru -WindowStyle Hidden -RedirectStandardOutput "$Out\server.log"
$p = @($null, $null); $logs = @($null, $null); $t0 = Get-Date; $next = $ShotsFrom
try {
    while (($t = ((Get-Date) - $t0).TotalSeconds) -lt $Seconds) {
        for ($i = 0; $i -lt 2; $i++) {
            if ($p[$i] -or $t -lt $After * $i) { continue }
            $d = "$c\testrun\c$($First + $i)"
            $env:NSMBW_ONLINE = "server=127.0.0.1:$Port;room=pr$PID;name=Tester$($i + 1);$Place;ready=1;autopilot=$Auto;trace=$Trace" + $(if ($Spots.Count) { ";arena=1;stand=1;spots=$($Spots[$i % $Spots.Count])" }) + $(if ($Extras[$i]) { ";$($Extras[$i])" }) + $(if ($i) { ";lag=$Lag" })
            $p[$i] = Start-Process "$d\WiiCompiled.exe" -WorkingDirectory $d -PassThru
            Start-Sleep -Milliseconds 1500
            $logs[$i] = (Get-ChildItem "$d\UserData\NewerWiiSaveData\Logs" -Directory | Sort-Object LastWriteTime | Select-Object -Last 1).FullName + '\console.log'
        }
        if ($t -ge $next) {
            for ($i = 0; $i -lt 2; $i++) { if ($p[$i].HasExited) { "game $($i + 1) CLOSED by itself" } else { & "$c\tools\shot.ps1" -ProcessId $p[$i].Id -Out ("$Out\c{0}_{1:D3}.jpg" -f ($i + 1), $next) 2>$null | Out-Null } }
            $next += $Every
        }
        Start-Sleep -Milliseconds 200
    }
} finally {
    foreach ($q in $p) { if ($q -and -not $q.HasExited) { Stop-Process -Id $q.Id } }
    Stop-Process -Id $srv.Id -ErrorAction SilentlyContinue
    Start-Sleep 1; for ($i = 0; $i -lt 2; $i++) { if ($logs[$i]) { Copy-Item $logs[$i] "$Out\c$($i + 1).log" } }
}
"done: $Out"
