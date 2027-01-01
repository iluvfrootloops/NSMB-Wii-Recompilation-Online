# Two games by themselves through tools/entity-arena.py's levels (every sprite type of the game):
#   entity-test.ps1 -Overlay <folder with Stage\ and index.json> [-From 0] [-Count 36] [-First 7] [-Lag 0,200] [-Offline]
# Uses the test copies cFirst and cFirst+1 (not c1/c2, which are played) on a server of its own (-Port; two of these can run at once with another -Port, -First and -Out). When a game
# goes or stands still, that level is noted in result.txt, both are closed and it goes on from the next one.
# Logs: logs\arena\<level index>_cN.log (the run that began there), screenshots logs\arena\NNN_cN.jpg every -Every ms.
param([string]$Overlay, [int]$From = 0, [int]$Count = 36, [int]$First = 7, [int[]]$Lag = @(0, 200), [switch]$Offline,
      [int]$Every = 2500, [string]$Out = '', [int]$Port = 52145, [int]$Boxes = 10)
. "$PSScriptRoot\quiet.ps1"
$c = Split-Path -Parent $PSScriptRoot
& "$c\tools\sync-volume.ps1" | Out-Null
if (-not $Out) { $Out = Join-Path $c 'logs\arena' }
New-Item -ItemType Directory -Force $Out | Out-Null
$index = (Get-Content "$Overlay\index.json" -Raw | ConvertFrom-Json).levels
$games = if ($Offline) { 1 } else { 2 }
$srv = $null
if (-not $Offline) {
    $srv = Start-Process "$c\server\bin\nsmbw-server.exe" -ArgumentList '--port', "$Port", '--bubbles', 'off' -RedirectStandardOutput "$Out\server.log" -WindowStyle Hidden -PassThru
}
$cfgs = @()
for ($i = 0; $i -lt $games; $i++) {   # the overlay, in these copies' settings only while this runs
    $cfg = "$c\testrun\c$($First + $i)\UserData\NewerWiiSaveData\Config.toml"
    $t = [IO.File]::ReadAllText($cfg) -replace '(?m)^overlay_roots = .*\r?\n', ''
    $line = 'overlay_roots = ["' + ($Overlay -replace '\\', '/') + '"]' + "`n"
    $t = [regex]::Replace($t, '(?m)^\[paths\]\r?\n', "[paths]`n$line")
    [IO.File]::WriteAllText($cfg, $t, (New-Object Text.UTF8Encoding $false)); $cfgs += $cfg
}
$shot = 0
try {
    $k = $From
    while ($k -lt [Math]::Min($From + $Count, $index.Count)) {
        $start = $k; $left = [Math]::Min($From + $Count, $index.Count) - $k
        $p = @(); $logs = @()
        for ($i = 0; $i -lt $games; $i++) {
            $n = $First + $i; $d = "$c\testrun\c$n"
            $lv = $index[$k].course
            $e = "server=127.0.0.1:$Port;room=arena$start;name=Tester$($i + 1);course=$($lv[0])-$($lv[1]);ready=1;autopilot=6;trace=4;arena=$left;boxes=$Boxes"
            if ($Offline) { $e += ';offline=1' }
            if ($Lag[$i] -gt 0 -and -not $Offline) { $e += ";lag=$($Lag[$i])" }
            $env:NSMBW_ONLINE = $e; $env:NSMBW_NO_UPDATE_CHECK = '1'
            $t0 = Get-Date
            $p += Start-Process "$d\WiiCompiled.exe" -WorkingDirectory $d -PassThru
            Start-Sleep -Milliseconds 1200
            $logs += (Get-ChildItem "$d\UserData\NewerWiiSaveData\Logs" -Directory | Sort-Object LastWriteTime | Select-Object -Last 1).FullName + '\console.log'
        }
        Remove-Item Env:NSMBW_ONLINE
        $seen = $k - 1; $since = Get-Date; $why = ''; $done = $false
        while (-not $done -and $why -eq '') {
            Start-Sleep -Milliseconds $Every
            for ($i = 0; $i -lt $games; $i++) {
                if ($p[$i].HasExited) { $why += "game $($i + 1) closed by itself (code $($p[$i].ExitCode)) "; continue }
                & "$c\tools\shot.ps1" -ProcessId $p[$i].Id -Out ("$Out\{0:D4}_c{1}.jpg" -f $shot, ($i + 1)) 2>$null | Out-Null
            }
            $in = @(Select-String -Path $logs[0] -Pattern 'arena: level (\d+)-(\d+) in' -ErrorAction SilentlyContinue)
            $now = $start + $in.Count - 1
            if ($now -ne $seen) { $seen = $now; $since = Get-Date; "level $seen ($($index[$seen].types -join ' ')) shot $shot" | Tee-Object -Append "$Out\result.txt" }
            $shot++
            if (Select-String -Path $logs[0] -Pattern 'arena: every level done' -Quiet) { $done = $true }
            elseif (((Get-Date) - $since).TotalSeconds -gt 130) { $why = 'stood still ' }
        }
        for ($i = 0; $i -lt $games; $i++) { if (-not $p[$i].HasExited) { Stop-Process -Id $p[$i].Id }; }
        Start-Sleep -Milliseconds 1500
        for ($i = 0; $i -lt $games; $i++) { Copy-Item $logs[$i] ("$Out\{0:D2}_c{1}.log" -f $start, ($i + 1)) -ErrorAction SilentlyContinue }
        if ($done) { break }
        "STOPPED in level $seen ($($index[[Math]::Max($seen, $start)].types -join ' ')): $why" | Tee-Object -Append "$Out\result.txt"
        $k = [Math]::Max($seen, $start) + 1
    }
} finally {
    foreach ($cfg in $cfgs) {
        [IO.File]::WriteAllText($cfg, ([IO.File]::ReadAllText($cfg) -replace '(?m)^overlay_roots = .*\r?\n', ''), (New-Object Text.UTF8Encoding $false))
    }
    if ($srv) { Stop-Process -Id $srv.Id -ErrorAction SilentlyContinue }
}
"finished"
