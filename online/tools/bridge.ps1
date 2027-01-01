# Bowser's bridge (8-24 area 4), pairs side by side, into logs\bridge: bridge.ps1 -Tag name [-Which new,solo,old] (old: the two switches in one place sharing a key).
# Then: python -I tools\research\br.py logs\bridge\name\new\c1.log logs\bridge\name\new\c2.log
param([string]$Tag,[int]$Seconds=84,[string]$X1='',[string]$X2='',[string[]]$Which=@('old','new'))
$S=Join-Path (Split-Path -Parent $PSScriptRoot) 'logs\bridge'; New-Item -ItemType Directory -Force $S | Out-Null; $env:SDL_AUDIO_DRIVER='dummy'; $env:AURORA_TEST_NOACTIVATE='1'
if (Get-Process WiiCompiled,NewerSMBW-Online -ErrorAction SilentlyContinue) {"games running"; return}
$h='1:60:to1900_-640,1:230:to2400_-640,1:400:to2900_-640,1:570:to3300_-640,1:740:to3560_-640,1:900:press,1:1500:press,1:2100:press,1:2700:press'
$h2='1:60:to1860_-640,1:230:to2360_-640,1:400:to2860_-640,1:570:to3260_-640,1:740:to3500_-640,1:1200:press,1:1800:press,1:2400:press,1:3000:press'
$j=@(); $n=0
foreach ($v in $Which) { $k=if($v -eq 'old'){';onekey=1'}else{''}; $solo=if($v -eq 'solo'){'-Solo'}else{''}
  $j+=Start-Process powershell -PassThru -WindowStyle Hidden -ArgumentList '-NoProfile','-ExecutionPolicy','Bypass','-Command',"& '$PSScriptRoot\duo.ps1' -Out '$S\$Tag\$v' -First $(1+2*$n) -Port $(52151+$n) -Seconds $Seconds $solo -A 'area=3;entrance=0;autopilot=9;trace=72;stomp=100000$k;script=$h$X1' -B 'area=3;entrance=0;autopilot=9;trace=72;stomp=100000;lag=200$k;script=$h2$X2' *> '$S\$($Tag)_$v.txt'"
  $n++; Start-Sleep 1 }
$j | Wait-Process -Timeout 125 -ErrorAction SilentlyContinue; Get-Content $S\$($Tag)_*.txt
foreach($v in $Which){foreach($g in 'c1','c2'){"== $v $g"; Select-String "$S\$Tag\$v\$g.log" -Pattern 'down \(|Bowser 3|boss director|test: press|Hnswich|online: bridge ' | % { $_.Line.Substring(18,[Math]::Min(420,$_.Line.Length-18)) } | Select-Object -First 70}}
