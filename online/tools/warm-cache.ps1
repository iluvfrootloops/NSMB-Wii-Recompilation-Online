# After a graphics driver update each copy of the game rebuilds its shaders once: done here, off-screen and silent, two copies at a time.
param([int[]]$Copies = 1..8, [int]$Most = 50)
. "$PSScriptRoot\quiet.ps1"
$env:NSMBW_NO_UPDATE_CHECK = '1'
$c = Split-Path $PSScriptRoot
if (Get-Process WiiCompiled -ErrorAction SilentlyContinue) { 'a game is running'; return }
$t0 = Get-Date; $run = @{}; $todo = [Collections.Queue]::new($Copies)
while (($todo.Count -or $run.Count) -and ((Get-Date) - $t0).TotalSeconds -lt $Most) {
    while ($run.Count -lt 2 -and $todo.Count) {
        $n = $todo.Dequeue(); $d = "$c\testrun\c$n"
        $p = Start-Process "$d\WiiCompiled.exe" -WorkingDirectory $d -PassThru; Start-Sleep -Milliseconds 900
        $run[$n] = @{ P = $p; L = (Get-ChildItem "$d\UserData\NewerWiiSaveData\Logs" -Directory | Sort-Object LastWriteTime | Select-Object -Last 1).FullName + '\console.log' }
    }
    Start-Sleep -Milliseconds 500
    foreach ($n in @($run.Keys)) {
        $l = Select-String $run[$n].L -Pattern 'prewarm finished.*' -ErrorAction SilentlyContinue | Select-Object -First 1
        if ($l) { "c${n}: $($l.Matches[0].Value)"; Start-Sleep -Milliseconds 700; Stop-Process -Id $run[$n].P.Id -ErrorAction SilentlyContinue; $run.Remove($n) }
    }
}
foreach ($n in @($run.Keys)) { "c${n}: not finished yet"; Stop-Process -Id $run[$n].P.Id -ErrorAction SilentlyContinue }
if ($todo.Count) { "not started: $($todo -join ' ')" }
