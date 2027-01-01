# Puts the windows of the running test copies (testrun\cN) side by side, all of them visible, none over another:
# waits until -Count of them have a window, then sizes them to 16:9 in a grid on the main screen, c1 first.
param([int]$Count = 8, [int]$Columns = 3, [int]$WaitSeconds = 25)
$c = Split-Path -Parent $PSScriptRoot
Add-Type -AssemblyName System.Windows.Forms
Add-Type @'
using System; using System.Runtime.InteropServices;
public static class Tile {
  [StructLayout(LayoutKind.Sequential)] public struct R { public int L, T, Ri, B; }
  [DllImport("user32.dll")] public static extern bool GetWindowRect(IntPtr h, out R r);
  [DllImport("user32.dll")] public static extern bool GetClientRect(IntPtr h, out R r);
  [DllImport("user32.dll")] public static extern bool ShowWindow(IntPtr h, int c);
  [DllImport("user32.dll")] public static extern bool SetWindowPos(IntPtr h, IntPtr a, int x, int y, int w, int t, uint f);
}
'@
$until = (Get-Date).AddSeconds($WaitSeconds)
do {
    $found = @(Get-Process WiiCompiled -ErrorAction SilentlyContinue | Where-Object { $_.MainWindowHandle -ne 0 -and $_.Path -like "$c\testrun\c*" } |
        Sort-Object { [int](($_.Path -split '\\')[-2].Substring(1)) })
    if ($found.Count -ge $Count) { break }
    Start-Sleep -Milliseconds 500
} while ((Get-Date) -lt $until)
$work = [System.Windows.Forms.Screen]::PrimaryScreen.WorkingArea
$rows = [Math]::Ceiling($found.Count / $Columns)
$cw = [int][Math]::Floor($work.Width / $Columns); $ch = [int][Math]::Floor($work.Height / $rows)
$i = 0
foreach ($p in $found) {
    $h = $p.MainWindowHandle; $o = New-Object Tile+R; $n = New-Object Tile+R
    [void][Tile]::ShowWindow($h, 4)
    [void][Tile]::GetWindowRect($h, [ref]$o); [void][Tile]::GetClientRect($h, [ref]$n)
    $bw = ($o.Ri - $o.L) - $n.Ri; $bh = ($o.B - $o.T) - $n.B      # the frame and title bar
    $side = [int]($bw / 2)                                       # (the frame's sides and bottom are invisible)
    $t = $ch - ($bh - $side); $w = [Math]::Min([int]($t * 16 / 9), $cw); $t = [int]($w * 9 / 16)
    $x = $work.X + ($i % $Columns) * $cw + [int](($cw - $w) / 2) - $side; $y = $work.Y + [int][Math]::Floor($i / $Columns) * $ch
    [void][Tile]::SetWindowPos($h, [IntPtr]::Zero, $x, $y, $w + $bw, $t + $bh, 0x0410)   # (no "may I": the game would keep to 640x480 at least)
    Start-Sleep -Milliseconds 100
    [void][Tile]::GetWindowRect($h, [ref]$o); [void][Tile]::GetClientRect($h, [ref]$n)
    "$(($p.Path -split '\\')[-2]) pid $($p.Id): at $($o.L),$($o.T) to $($o.Ri),$($o.B), picture $($n.Ri)x$($n.B)"
    $i++
}
