# Bowser's Keep, two pairs side by side: starting together (carA) and one coming in later (carB). Then what the logs say.
param([string]$Tag = '', [int]$Seconds = 63)
$c = Split-Path $PSScriptRoot
if (Get-Process WiiCompiled,cs2 -ErrorAction SilentlyContinue) { 'a game is running: test not started'; return }
$a = Start-Job { & "$using:c\tools\keep-test.ps1" -Out "$using:c\logs\carA$using:Tag" -Only online -Seconds $using:Seconds }
Start-Sleep 5
$b = Start-Job { & "$using:c\tools\keep-test.ps1" -Out "$using:c\logs\carB$using:Tag" -Only online -Seconds ($using:Seconds - 21) -First 1 -Port 52148 -SecondAfter 22 }
Wait-Job $a,$b -Timeout 170 | Out-Null; Receive-Job $a,$b
foreach ($d in "carA$Tag", "carB$Tag") { foreach ($g in 'on1','on2') { "== $d $g"; Select-String "$c\logs\$d\$g.log" -Pattern 'place \d of the row|in our clown car|come in by|begins|run on|is over|-> daCaptainBowser::StateID_Intro|our player dies|jumps into sight|past its|seat is at|HANG|CRASH|hit here|hit in player' | ForEach-Object { $_.Line.Substring(10,[Math]::Min(135,$_.Line.Length-10)) } | Select-Object -First 16 } }
