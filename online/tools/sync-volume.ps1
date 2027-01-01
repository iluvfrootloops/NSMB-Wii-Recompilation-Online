# One master volume for all the test copies (testrun\c1..cN), each of which has settings of its own: what
# the player last set in any of them is what every one starts with. Called before games are started.
# testrun\volume.txt is the volume they were all given last; a copy that differs was changed by the player.
$run = Join-Path (Split-Path -Parent $PSScriptRoot) 'testrun'
$kept = Join-Path $run 'volume.txt'
$volume = if (Test-Path $kept) { (Get-Content $kept -TotalCount 1).Trim() } else { '0.03' }
$find = '(?m)(^\[audio\][^\[]*?^volume = )([0-9.]+)'
$inv = [Globalization.CultureInfo]::InvariantCulture
$files = @(Get-ChildItem "$run\c*\UserData\NewerWiiSaveData\Config.toml" -ErrorAction SilentlyContinue | Sort-Object LastWriteTime)
if (Test-Path $kept) {
    foreach ($f in $files) {   # oldest first: the newest change is the one that stays
        $m = [regex]::Match([IO.File]::ReadAllText($f.FullName), $find)
        if ($m.Success -and [double]::Parse($m.Groups[2].Value, $inv) -gt 0 -and   # (0: one window silenced for a while)
            [double]::Parse($m.Groups[2].Value, $inv) -ne [double]::Parse($volume, $inv)) { $new = $m.Groups[2].Value }
    }
    if ($new) { $volume = $new }
}
foreach ($f in $files) {
    $text = [IO.File]::ReadAllText($f.FullName)
    $now = [regex]::Replace($text, $find, { param($m) $m.Groups[1].Value + $volume })
    if ($now -ne $text) { [IO.File]::WriteAllText($f.FullName, $now, (New-Object Text.UTF8Encoding $false)) }
}
Set-Content $kept $volume -Encoding ascii
"volume of the test copies: $volume"
