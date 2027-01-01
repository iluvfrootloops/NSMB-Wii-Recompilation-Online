# The newest build into two test copies, waiting for Windows to let go of the old one: fresh-exe.ps1 -First 5
param([int]$First = 5)
$c = Split-Path $PSScriptRoot; $src = "$c\src\native-build-newer\WiiCompiled.exe"; $want = (Get-FileHash -Algorithm MD5 $src).Hash
foreach ($n in $First, ($First + 1)) {
    # (the copies are links to one file: put aside, or it is locked while any other copy runs, and all of them would change)
    if ((Get-Item "$c\testrun\c$n\WiiCompiled.exe").LinkType -eq 'HardLink') { Remove-Item "$c\testrun\c$n\WiiCompiled.old" -Force -ErrorAction SilentlyContinue; Move-Item "$c\testrun\c$n\WiiCompiled.exe" "$c\testrun\c$n\WiiCompiled.old" -Force }
    $to = "$c\testrun\c$n\WiiCompiled.exe"
    for ($k = 0; $k -lt 60 -and (Get-FileHash -Algorithm MD5 $to -ErrorAction SilentlyContinue).Hash -ne $want; $k++) {
        try { Copy-Item $src $to -Force -ErrorAction Stop } catch { Start-Sleep 1 }
    }
    if ((Get-FileHash -Algorithm MD5 $to).Hash -ne $want) { throw "c$n still has another build" }
}
"build $($want.Substring(0, 8)) in c$First, c$($First + 1)"
