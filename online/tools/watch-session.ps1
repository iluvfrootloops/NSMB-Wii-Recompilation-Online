# Games that only you play (-Count of them, in one room): no autopilot, no script, no automatic ready or
# course (they start at the title screen). Online to a local server, logged and screenshotted
# every -Every ms into logs\watch\ until you close every game window. Each game's remote, in courses, is
# recorded to logs\watch\cN.inputs (play it back: replay=<file>).
# -Server host:port: join a server already running there (none started), in room -Room as -Name (N added
# for more than one game).
# -Lag 0,200: simulated ping of each game, ms.
# -Couch: they start in Couch, the file select's Online window filled in with that server, room and name (no
# remote recordings: those are asked for with NSMBW_ONLINE).
param([int]$Every = 1000, [int]$Count = 1, [string]$Server = '', [string]$Room = 'watch', [string]$Name = 'Player', [string]$Extra = '', [int[]]$Lag = @(), [switch]$Couch)
$c = Split-Path -Parent $PSScriptRoot
& "$c\tools\sync-volume.ps1"
$out = Join-Path $c 'logs\watch'
if (Test-Path $out) {   # the last session's, kept
    $stamp = (Get-Item $out).LastWriteTime.ToString('yyyyMMdd_HHmmss')
    Move-Item $out (Join-Path $c "logs\watch_$stamp") -ErrorAction SilentlyContinue
    Remove-Item -Recurse -Force $out -ErrorAction SilentlyContinue
}
New-Item -ItemType Directory -Force $out | Out-Null
$srv = $null
if (-not $Server) {
    $srv = Start-Process -FilePath "$c\server\bin\nsmbw-server.exe" -ArgumentList '--port', '52144' `
        -RedirectStandardOutput "$out\server.log" -WindowStyle Hidden -PassThru
    $Server = '127.0.0.1:52144'
    Start-Sleep -Milliseconds 500
}
$procs = @()
for ($i = 1; $i -le $Count; $i++) {
    $who = if ($Count -gt 1 -or $Name -eq 'Player') { "$Name$i" } else { $Name }
    if ($Couch) {
        Remove-Item Env:NSMBW_ONLINE -ErrorAction SilentlyContinue
        $cfg = "$c\testrun\c$i\UserData\NewerWiiSaveData\Config.toml"
        $text = [regex]::Replace([IO.File]::ReadAllText($cfg), '(?ms)^\[online\].*?(?=^\[|\z)', '').TrimEnd()
        $text += "`n`n[online]`nserver = `"$Server`"`nroom = `"$Room`"`nname = `"$who`"`n"
        [IO.File]::WriteAllText($cfg, $text, (New-Object Text.UTF8Encoding $false))
    } else {
        $env:NSMBW_ONLINE = "server=$Server;room=$Room;name=$who;record=$out\c$i.inputs$Extra"
        if ($Lag.Count -ge $i -and $Lag[$i-1] -gt 0) { $env:NSMBW_ONLINE += ";lag=$($Lag[$i-1])" }
    }
    $env:NSMBW_NO_UPDATE_CHECK = '1'
    $procs += Start-Process -FilePath "$c\testrun\c$i\WiiCompiled.exe" -WorkingDirectory "$c\testrun\c$i" -PassThru
    Start-Sleep -Milliseconds 800
}
Remove-Item Env:NSMBW_ONLINE -ErrorAction SilentlyContinue
"started games $($procs.Id -join ', ') on $Server room $Room"
$n = 0
while ($procs | Where-Object { -not $_.HasExited }) {
    for ($i = 0; $i -lt $procs.Count; $i++) {
        if (-not $procs[$i].HasExited) {
            & "$c\tools\shot.ps1" -ProcessId $procs[$i].Id -Out ("$out\c{0}_{1:D5}.jpg" -f ($i + 1), $n) 2>$null | Out-Null
        }
    }
    $n++
    Start-Sleep -Milliseconds $Every
}
if ($srv) { Stop-Process -Id $srv.Id -ErrorAction SilentlyContinue }
for ($i = 1; $i -le $Count; $i++) {
    $l = Get-ChildItem "$c\testrun\c$i\UserData\NewerWiiSaveData\Logs" -Directory | Sort-Object LastWriteTime | Select-Object -Last 1
    Copy-Item (Join-Path $l.FullName 'console.log') "$out\c$i.log" -ErrorAction SilentlyContinue
}
"games closed: $n screenshot rounds, logs in $out"
