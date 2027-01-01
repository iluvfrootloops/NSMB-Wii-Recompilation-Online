# Manual flagpole test in Newer 1-1: starts the local server and N clients that you play yourself
# (the autopilot only takes the menus), all put into 1-1 together; a few seconds in, each player glides
# high over the course to just before the flagpole (x 6704), then the game is yours: walk right to the pole.
#   flagpole-test.ps1 [-Count 2] [-Room goaltest]
# Close the game windows when done; the server is stopped when the last one closes.
param([int]$Count = 2, [string]$Room = 'goaltest', [string]$Server = '127.0.0.1:52140')
. "$PSScriptRoot\quiet.ps1"
$c = Split-Path -Parent $PSScriptRoot
& "$c\tools\sync-volume.ps1"
$logs = Join-Path $c 'logs'
New-Item -ItemType Directory -Force $logs | Out-Null
$server = $null
if (-not (Get-Process nsmbw-server -ErrorAction SilentlyContinue | Where-Object { $_.Path -like "$c\server\*" })) {
    $server = Start-Process -FilePath (Join-Path $c 'server\bin\nsmbw-server.exe') -ArgumentList '--port', ($Server -split ':')[1] `
        -RedirectStandardOutput (Join-Path $logs 'server.log') -WindowStyle Hidden -PassThru
    Start-Sleep -Milliseconds 500
}
$procs = @()
for ($i = 1; $i -le $Count; $i++) {
    $d = Join-Path $c "testrun\c$i"
    $x = 6420 + 40 * $i
    $env:NSMBW_ONLINE = "server=$Server;room=$Room;name=Player$i;course=1-1;ready=1;autopilot=9;trace=3;script=1:90:to4760_-60/1:300:to${x}_-60/1:520:to${x}_-540"
    $env:NSMBW_NO_UPDATE_CHECK = '1'
    $procs += Start-Process -FilePath (Join-Path $d 'WiiCompiled.exe') -WorkingDirectory $d -PassThru
    Start-Sleep -Milliseconds 800
}
Remove-Item Env:NSMBW_ONLINE -ErrorAction SilentlyContinue
Write-Host "Started $Count clients in room '$Room'. Logs: testrun\cN\UserData\NewerWiiSaveData\Logs"
$procs | Wait-Process
if ($server) { Stop-Process -Id $server.Id -ErrorAction SilentlyContinue }
