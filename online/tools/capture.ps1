# A test run with screenshots taken when something happens (not at a guessed time):
#   capture.ps1 -Scripts 's1','s2' [-Modes 6,6] [-Seconds 60] [-WaitFor 'test step: entry 1 frame 300']
#               [-WaitClient 1] [-Delay 0.5] [-Shots 24] [-Every 150] [-Extra ';trace=3'] [-Lag 0,200]
# Runs its own server on port 52141 (a server you are playing on is left alone), waits for the line
# WaitFor in client WaitClient's log, then takes Shots pairs of screenshots (logs\fast_a*.png from client 1,
# fast_b*.png from client 2), Every ms apart. Prints the clients' online log lines matching -Grep.
param([string[]]$Scripts = @(), [int[]]$Modes = @(6, 6), [int]$Seconds = 60, [string]$WaitFor = '',
      [int]$WaitClient = 1, [double]$Delay = 0, [int]$Shots = 24, [int]$Every = 150, [string]$Extra = '',
      [int[]]$Lag = @(), [string]$Grep = '', [int]$Count = 2, [switch]$Coop)
# -Coop: client 1 is a couch co-op game (coop=1: Luigi on a second, scripted remote; see online_game.cpp)
$c = Split-Path -Parent $PSScriptRoot
$srv = Start-Process -FilePath "$c\server\bin\nsmbw-server.exe" -ArgumentList '--port', '52141' `
    -RedirectStandardOutput "$c\logs\server.log" -WindowStyle Hidden -PassThru
Remove-Item "$c\logs\fast_*.png" -ErrorAction SilentlyContinue
if ($Coop) {
    $env:NSMBW_INPUT_SCRIPT = '99999999:A:1:2'   # remote 2 connected (and idle: the test script plays it)
    $env:NSMBW_SCRIPT_REMOTES = '2'
    $Extra += ';coop=1'
}
$job = Start-Job -ScriptBlock {
    param($c, $Scripts, $Modes, $Seconds, $Extra, $Lag, $Count)
    & "$c\tools\run-clients.ps1" -Count $Count -Modes $Modes -NoServer -Server '127.0.0.1:52141' -Scripts $Scripts `
        -Extra $Extra -Lag $Lag -Seconds $Seconds | Out-Null
} -ArgumentList $c, $Scripts, $Modes, $Seconds, $Extra, $Lag, $Count
if ($Coop) { Start-Sleep 3; Remove-Item Env:NSMBW_INPUT_SCRIPT, Env:NSMBW_SCRIPT_REMOTES }
$deadline = (Get-Date).AddSeconds($Seconds)
$found = $WaitFor -eq ''
Start-Sleep 5
while (-not $found -and (Get-Date) -lt $deadline) {
    $l = Get-ChildItem "$c\testrun\c$WaitClient\UserData\NewerWiiSaveData\Logs" -ErrorAction SilentlyContinue |
        Sort-Object LastWriteTime | Select-Object -Last 1
    if ($l -and (Select-String -Path "$($l.FullName)\console.log" -Pattern $WaitFor -SimpleMatch -Quiet)) { $found = $true; break }
    Start-Sleep -Milliseconds 100
}
if ($found) {
    if ($Delay -gt 0) { Start-Sleep -Milliseconds ([int]($Delay * 1000)) }
    $p = @()
    foreach ($i in 1, 2) {
        $p += Get-Process WiiCompiled -ErrorAction SilentlyContinue | Where-Object { $_.Path -like "*online\testrun\c$i\*" } |
            Select-Object -First 1
    }
    for ($i = 0; $i -lt $Shots; $i++) {
        if ($p[0]) { & "$c\tools\shot.ps1" -ProcessId $p[0].Id -Out "$c\logs\fast_a$i.png" | Out-Null }
        if ($p[1]) { & "$c\tools\shot.ps1" -ProcessId $p[1].Id -Out "$c\logs\fast_b$i.png" | Out-Null }
        Start-Sleep -Milliseconds $Every
    }
} else { "never saw '$WaitFor'" }
Wait-Job $job | Out-Null
Remove-Job $job
Stop-Process -Id $srv.Id -ErrorAction SilentlyContinue
if ($Grep) {
    foreach ($i in 1..$Count) {
        "== c$i"
        $l = Get-ChildItem "$c\testrun\c$i\UserData\NewerWiiSaveData\Logs" | Sort-Object LastWriteTime | Select-Object -Last 1
        Select-String -Path "$($l.FullName)\console.log" -Pattern $Grep | ForEach-Object { $_.Line -replace '\[runtime\] online: ', '' }
    }
}
