# Starts the server (if not running) and N test clients with the online autopilot.
#   run-clients.ps1 -Count 2 -Modes 1,2 [-Room test] [-Course 1-1] [-Seconds 120] [-Shots 60,90]
#   [-Scripts '','1:1500:goto/1:2400:pit/2:900:goto']  (per client: entry:frame:action, see online_game.cpp)
#   [-Lag 0,200]  (per client: simulated ping in ms)
#   [-First 3]  (client copies from testrun\c3 on: c1/c2 may be a session being played)
param([int]$Count = 2, [int[]]$Modes = @(1, 2, 3, 2), [string]$Room = 'test', [string]$Course = '1-1',
      [int]$Seconds = 120, [int[]]$Shots = @(), [string]$Server = '127.0.0.1:52140', [switch]$NoServer,
      [int]$CrashClient = 0, [int]$CrashAt = 0, [int]$FreezeClient = 0, [int]$FreezeAt = 0, [int]$FreezeFor = 10,
      [string[]]$Scripts = @(), [string]$Extra = "", [int[]]$Lag = @(), [string[]]$Extras = @(), [int]$First = 1)
. "$PSScriptRoot\quiet.ps1"
$c = Split-Path -Parent $PSScriptRoot
& "$c\tools\sync-volume.ps1"
$logs = Join-Path $c 'logs'
if (-not $NoServer -and -not (Get-Process nsmbw-server -ErrorAction SilentlyContinue)) {
    Start-Process -FilePath (Join-Path $c 'server\bin\nsmbw-server.exe') -RedirectStandardOutput (Join-Path $logs 'server.log') -WindowStyle Hidden
    Start-Sleep -Milliseconds 500
}
$procs = @()
for ($i = 1; $i -le $Count; $i++) {
    $d = Join-Path $c "testrun\c$($i + $First - 1)"
    # Earlier runs' logs (a played session's too) are kept: moved to logs\archive\<when>\c<i>, not deleted.
    $old = Get-ChildItem (Join-Path $d 'UserData\NewerWiiSaveData\Logs') -ErrorAction SilentlyContinue
    if ($old) {
        $keep = Join-Path $logs ("archive\" + (Get-Date -Format 'yyyyMMdd-HHmmss') + "\c$($i + $First - 1)")
        New-Item -ItemType Directory -Force $keep | Out-Null
        $old | Move-Item -Destination $keep
    }
    $env:NSMBW_ONLINE = "server=$Server;room=$Room;name=Tester$i;course=$Course;ready=1;autopilot=$($Modes[$i-1])$Extra"
    if ($Scripts.Count -ge $i -and $Scripts[$i-1]) { $env:NSMBW_ONLINE += ";script=$($Scripts[$i-1])" }
    if ($Extras.Count -ge $i -and $Extras[$i-1]) { $env:NSMBW_ONLINE += $Extras[$i-1] }   # per client (area=;entrance=...)
    if ($Lag.Count -ge $i -and $Lag[$i-1] -gt 0) { $env:NSMBW_ONLINE += ";lag=$($Lag[$i-1])" }   # simulated ping, ms
    $env:NSMBW_ONLINE_DEBUG = '1'
    $env:NSMBW_NO_UPDATE_CHECK = '1'
    $procs += Start-Process -FilePath (Join-Path $d 'WiiCompiled.exe') -WorkingDirectory $d -PassThru
    Start-Sleep -Milliseconds 800
}
Remove-Item Env:NSMBW_ONLINE, Env:NSMBW_ONLINE_DEBUG
Add-Type -Namespace T -Name Nt -MemberDefinition '[DllImport("ntdll.dll")] public static extern int NtSuspendProcess(IntPtr h); [DllImport("ntdll.dll")] public static extern int NtResumeProcess(IntPtr h);'
$start = Get-Date
$events = @()
foreach ($t in $Shots) { $events += [pscustomobject]@{ At = $t; What = 'shot' } }
if ($CrashClient -gt 0) { $events += [pscustomobject]@{ At = $CrashAt; What = 'crash' } }
if ($FreezeClient -gt 0) { $events += [pscustomobject]@{ At = $FreezeAt; What = 'freeze' }; $events += [pscustomobject]@{ At = $FreezeAt + $FreezeFor; What = 'thaw' } }
foreach ($ev in ($events | Sort-Object At)) {
    $t = $ev.At
    $wait = $t - ((Get-Date) - $start).TotalSeconds
    if ($wait -gt 0) { Start-Sleep -Seconds $wait }
    if ($ev.What -eq 'crash') { Stop-Process -Id $procs[$CrashClient-1].Id -Force; "t=$t crashed client $CrashClient"; continue }
    if ($ev.What -eq 'freeze') { [T.Nt]::NtSuspendProcess($procs[$FreezeClient-1].Handle) | Out-Null; "t=$t froze client $FreezeClient"; continue }
    if ($ev.What -eq 'thaw') { [T.Nt]::NtResumeProcess($procs[$FreezeClient-1].Handle) | Out-Null; "t=$t resumed client $FreezeClient"; continue }
    for ($i = 0; $i -lt $procs.Count; $i++) {
        if (-not $procs[$i].HasExited) { & (Join-Path $PSScriptRoot 'shot.ps1') -ProcessId $procs[$i].Id -Out (Join-Path $logs "c$($i+1)_$t.png") | Out-Null }
    }
}
$wait = $Seconds - ((Get-Date) - $start).TotalSeconds
if ($wait -gt 0) { Start-Sleep -Seconds $wait }
foreach ($p in $procs) { if (-not $p.HasExited) { Stop-Process -Id $p.Id } else { "client pid $($p.Id) exited with $($p.ExitCode)" } }
"done"
