# Two cars-test pairs side by side, then what their logs say:  car-pairs.ps1 -A @{Out=..;Auto=..} -B @{...} -Pattern regex
param([hashtable]$A, [hashtable]$B, [string]$Pattern, [int]$Lines = 40)
$c = Split-Path $PSScriptRoot
if (Get-Process WiiCompiled -ErrorAction SilentlyContinue) { 'a game is running'; return }
$j = @(); $n = 0
foreach ($t in $A, $B) {
    if (-not $t) { continue }
    $t.Out = "$c\logs\$($t.Out)"; $t.First = 1 + 4 * $n; $t.Port = 52153 + 2 * $n; if (-not $t.ContainsKey("Count")) { $t["Count"] = 2 }
    $j += Start-Job { param($c, $t) & "$c\tools\cars-test.ps1" @t } -ArgumentList $c, $t
    $n++; Start-Sleep 3
}
Wait-Job $j -Timeout 240 | Out-Null; Receive-Job $j
foreach ($t in $A, $B) { if (-not $t) { continue }
    foreach ($g in 1..$t["Count"]) { "== $(Split-Path $t.Out -Leaf) p$g"
        Select-String "$($t.Out)\p$g.log" -Pattern $Pattern | Where-Object { $_.Line -notmatch 'hang watchdog|eaker frames|world map' } | ForEach-Object { $_.Line.Substring(10, [Math]::Min(150, $_.Line.Length - 10)) } | Select-Object -First $Lines
        (Select-String "$($t.Out)\p$g.log" -Pattern 'bowser \d+ life' | ForEach-Object { ($_.Line -split 'StateID_')[-1] } | Get-Unique) -join ' ' } }
