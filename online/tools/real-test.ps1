# Two games by themselves in the game's real levels, from sprite to sprite: real-test.ps1 -Visits visits.json [-From 0] [-Count 99] [-First 5] [-Port 52145] [-Out folder]
param([string]$Visits, [int]$From = 0, [int]$Count = 99, [int]$First = 5, [int]$Port = 52145, [string]$Out = '', [int[]]$Lag = @(0, 200), [switch]$Offline)
. "$PSScriptRoot\quiet.ps1"
$c = Split-Path $PSScriptRoot; if (-not $Out) { $Out = "$c\logs\real" }
New-Item -ItemType Directory -Force $Out | Out-Null
& "$c\tools\fresh-exe.ps1" -First $First
& "$c\tools\sync-volume.ps1" | Select-Object -Last 1
$all = Get-Content $Visits -Raw | ConvertFrom-Json
$srv = Start-Process "$c\server\bin\nsmbw-server.exe" -ArgumentList '--port', "$Port", '--bubbles', 'off' -PassThru -WindowStyle Hidden -RedirectStandardOutput "$Out\server$Port.log"
try {
    for ($k = $From; $k -lt [Math]::Min($From + $Count, $all.Count); $k++) {
        $q = $all[$k]; $p = @(); $logs = @(); $d0 = "$Out\$($q.name)"; New-Item -ItemType Directory -Force $d0 | Out-Null
        for ($i = 0; $i -lt 2; $i++) {
            $d = "$c\testrun\c$($First + $i)"; $env:NSMBW_NO_UPDATE_CHECK = '1'
            $env:NSMBW_ONLINE = "server=127.0.0.1:$Port;room=real$k;name=Tester$($i + 1);course=$($q.course[0])-$($q.course[1]);area=$($q.area - 1);entrance=$($q.entrance);ready=1;autopilot=9;trace=4;arena=1;spots=$(if ($i -eq 1 -and $q.behind) { $q.behind } else { $q.spots })" + $(if ($q.ride) { ';ride=1' }) + $(if ($q.set) { ";set=$($q.set)" }) + $(if ($Lag[$i]) { ";lag=$($Lag[$i])" }) + $(if ($Offline) { ';offline=1' })
            $p += Start-Process "$d\WiiCompiled.exe" -WorkingDirectory $d -PassThru
            Start-Sleep -Milliseconds 1200
            $logs += (Get-ChildItem "$d\UserData\NewerWiiSaveData\Logs" -Directory | Sort-Object LastWriteTime | Select-Object -Last 1).FullName + '\console.log'
        }
        $why = 'time up'
        for ($t = 0; $t -lt 60 + 6 * $q.types.Count; $t += 3) {
            Start-Sleep 3
            for ($i = 0; $i -lt 2; $i++) {
                if ($p[$i].HasExited) { $why = "game $($i + 1) CLOSED by itself (code $($p[$i].ExitCode))" }
                elseif ($t -gt 24) { & "$c\tools\shot.ps1" -ProcessId $p[$i].Id -Out ("$d0\{0:D4}_c{1}.jpg" -f $t, ($i + 1)) 2>$null | Out-Null }
            }
            if ($why -ne 'time up') { Start-Sleep 3; break }
            if ((Select-String -Path $logs[0] -Pattern 'arena: (level \S+|every level) done' -Quiet) -and (Select-String -Path $logs[1] -Pattern 'arena: (level \S+|every level) done' -Quiet)) { $why = 'done'; break }
        }
        $in = @(Select-String -Path $logs[1] -Pattern 'online: course (\d+-\d+) area (\d+)' -ErrorAction SilentlyContinue | Select-Object -First 1)
        $got = $(if ($in.Count) { "$($in[0].Matches[0].Groups[1].Value) area $($in[0].Matches[0].Groups[2].Value)" } else { 'never in' })
        if ($got -ne "$($q.course[0])-$($q.course[1]) area $($q.area)") { $why += "; WRONG PLACE: $got" }
        for ($i = 0; $i -lt 2; $i++) { if (-not $p[$i].HasExited) { Stop-Process -Id $p[$i].Id } }
        Start-Sleep -Milliseconds 1500
        for ($i = 0; $i -lt 2; $i++) { Copy-Item $logs[$i] "$d0\00_c$($i + 1).log" }
        "$($q.name) ($($q.types -join ' ')): $why" | Tee-Object -Append "$Out\result.txt"
    }
} finally { Remove-Item Env:NSMBW_ONLINE -ErrorAction SilentlyContinue; Stop-Process -Id $srv.Id -ErrorAction SilentlyContinue }
