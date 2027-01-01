# Two games by themselves in real boss rooms, one pair per room: players unhurt, on the boss's head by turns.
#   boss-test.ps1 -Rooms 3-22:2:1,6-22:2:1 [-First 5] [-Port 52145] [-Seconds 75]     (course:area:entrance)
param([string[]]$Rooms, [int]$First = 5, [int]$Port = 52145, [int]$Seconds = 75, [int]$SecondAfter = 0, [int[]]$Stomp = @(420, 420), [int[]]$Pilot = @(9, 9), [string]$Out = '')
. "$PSScriptRoot\quiet.ps1"
$c = Split-Path $PSScriptRoot; if (-not $Out) { $Out = "$c\logs\boss" }
New-Item -ItemType Directory -Force $Out | Out-Null
& "$c\tools\fresh-exe.ps1" -First $First
& "$c\tools\sync-volume.ps1" | Select-Object -Last 1
$srv = Start-Process "$c\server\bin\nsmbw-server.exe" -ArgumentList '--port', "$Port", '--bubbles', 'off' -PassThru -WindowStyle Hidden -RedirectStandardOutput "$Out\server$Port.log"
try {
    foreach ($room in $Rooms) {
        $q = $room -split ':'; $p = @(); $logs = @(); $name = $room -replace ':', '_'
        for ($i = 0; $i -lt 2; $i++) {
            if ($i -and $SecondAfter) { Start-Sleep $SecondAfter }   # (coming into the fight later)
            $d = "$c\testrun\c$($First + $i)"
            $env:NSMBW_NO_UPDATE_CHECK = '1'
            $env:NSMBW_ONLINE = "server=127.0.0.1:$Port;room=boss$name$PID;name=Tester$($i + 1);course=$($q[0]);area=$([int]$q[1] - 1);entrance=$($q[2]);ready=1;autopilot=$($Pilot[$i]);trace=4;stomp=$($Stomp[$i])" + $(if ($i) { ';lag=200' })
            $p += Start-Process "$d\WiiCompiled.exe" -WorkingDirectory $d -PassThru
            Start-Sleep -Milliseconds 1200
            $logs += (Get-ChildItem "$d\UserData\NewerWiiSaveData\Logs" -Directory | Sort-Object LastWriteTime | Select-Object -Last 1).FullName + '\console.log'
        }
        $why = 'time up'
        for ($t = 0; $t -lt $Seconds; $t += 3) {
            Start-Sleep 3
            for ($i = 0; $i -lt 2; $i++) {
                if ($p[$i].HasExited) { $why = "game $($i + 1) CLOSED by itself (code $($p[$i].ExitCode))" }
                else { & "$c\tools\shot.ps1" -ProcessId $p[$i].Id -Out ("$Out\{0}_{1:D3}_c{2}.jpg" -f $name, $t, ($i + 1)) 2>$null | Out-Null }
            }
            if ($why -ne 'time up') { break }
        }
        $in = @(Select-String -Path $logs[1] -Pattern 'online: course (\d+-\d+) area (\d+)' -ErrorAction SilentlyContinue | Select-Object -First 1)
        $got = $(if ($in.Count) { "$($in[0].Matches[0].Groups[1].Value) area $($in[0].Matches[0].Groups[2].Value)" } else { 'never in' })
        if ($got -ne "$($q[0]) area $($q[1])") { $why += "; WRONG PLACE: $got" }
        for ($i = 0; $i -lt 2; $i++) { if (-not $p[$i].HasExited) { Stop-Process -Id $p[$i].Id } }
        Start-Sleep -Milliseconds 1200
        for ($i = 0; $i -lt 2; $i++) { Copy-Item $logs[$i] "$Out\${name}_c$($i + 1).log" }
        "$room $why"
    }
} finally { Remove-Item Env:NSMBW_ONLINE -ErrorAction SilentlyContinue; Stop-Process -Id $srv.Id -ErrorAction SilentlyContinue }
