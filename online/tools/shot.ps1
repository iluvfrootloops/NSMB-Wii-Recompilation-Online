# Captures the main window of a running process to a picture (PrintWindow, works when covered): a .jpg name
# makes a JPEG (about a tenth of the size), any other a PNG.
#   shot.ps1 -ProcessId 1234 -Out C:\path\shot.png
param([int]$ProcessId, [string]$Out)
Add-Type -AssemblyName System.Drawing
if (-not ('ShotWin' -as [type])) {
Add-Type @'
using System;
using System.Runtime.InteropServices;
public static class ShotWin {
    [StructLayout(LayoutKind.Sequential)] public struct RECT { public int Left, Top, Right, Bottom; }
    [DllImport("user32.dll")] public static extern bool GetWindowRect(IntPtr hWnd, out RECT rect);
    public delegate bool Each(IntPtr hWnd, IntPtr l);
    [DllImport("user32.dll")] public static extern bool EnumWindows(Each each, IntPtr l);
    [DllImport("user32.dll")] public static extern bool IsWindowVisible(IntPtr hWnd);
    [DllImport("user32.dll")] public static extern uint GetWindowThreadProcessId(IntPtr hWnd, out uint pid);
    // The largest window of a process (one kept out of the taskbar is no "main window" to .NET).
    public static IntPtr Largest(int pid) {
        IntPtr best = IntPtr.Zero; long most = 0;
        EnumWindows((h, l) => { uint p; GetWindowThreadProcessId(h, out p); RECT r;
            if (p == pid && IsWindowVisible(h) && GetWindowRect(h, out r)) { long a = (long)(r.Right - r.Left) * (r.Bottom - r.Top); if (a > most) { most = a; best = h; } }
            return true; }, IntPtr.Zero);
        return best;
    }
    [DllImport("user32.dll")] public static extern bool PrintWindow(IntPtr hWnd, IntPtr hdc, uint flags);
}
'@
}
$p = Get-Process -Id $ProcessId -ErrorAction Stop
$h = $p.MainWindowHandle
if ($h -eq [IntPtr]::Zero) { $h = [ShotWin]::Largest($ProcessId) }
if ($h -eq [IntPtr]::Zero) { Write-Error "no window"; exit 1 }
$r = New-Object ShotWin+RECT
[void][ShotWin]::GetWindowRect($h, [ref]$r)
$w = $r.Right - $r.Left; $hh = $r.Bottom - $r.Top
$bmp = New-Object System.Drawing.Bitmap $w, $hh
$g = [System.Drawing.Graphics]::FromImage($bmp)
$dc = $g.GetHdc()
[void][ShotWin]::PrintWindow($h, $dc, 2)
$g.ReleaseHdc($dc); $g.Dispose()
if ($Out -like '*.jpg') {
    $codec = [System.Drawing.Imaging.ImageCodecInfo]::GetImageEncoders() | Where-Object { $_.MimeType -eq 'image/jpeg' }
    $with = New-Object System.Drawing.Imaging.EncoderParameters 1
    $with.Param[0] = New-Object System.Drawing.Imaging.EncoderParameter ([System.Drawing.Imaging.Encoder]::Quality), ([long]88)
    $bmp.Save($Out, $codec, $with)
} else {
    $bmp.Save($Out, [System.Drawing.Imaging.ImageFormat]::Png)
}
$bmp.Dispose()
"saved $Out ($w x $hh)"
