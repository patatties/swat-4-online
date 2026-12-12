# Maakt een schermafdruk van alleen het spelvenster, zonder het naar voren te halen.
#   shot.ps1 -ProcessId <pid> -Out <bestand.png>
param([int]$ProcessId, [string]$Out)
Add-Type -AssemblyName System.Drawing
Add-Type @'
using System; using System.Runtime.InteropServices;
public static class Shot {
  public delegate bool E(IntPtr h, IntPtr l);
  [DllImport("user32.dll")] public static extern bool EnumWindows(E e, IntPtr l);
  [DllImport("user32.dll")] public static extern uint GetWindowThreadProcessId(IntPtr h, out uint p);
  [DllImport("user32.dll")] public static extern bool IsWindowVisible(IntPtr h);
  [DllImport("user32.dll")] public static extern bool GetWindowRect(IntPtr h, out R r);
  [DllImport("user32.dll")] public static extern bool PrintWindow(IntPtr h, IntPtr dc, uint f);
  [DllImport("user32.dll")] public static extern IntPtr GetForegroundWindow();
  [DllImport("user32.dll", CharSet=CharSet.Unicode)] public static extern int GetWindowText(IntPtr h, System.Text.StringBuilder s, int n);
  public struct R { public int L, T, Ri, B; }
}
'@
$i = 0
[Shot]::EnumWindows({ param($h, $l)
    $p = 0; [void][Shot]::GetWindowThreadProcessId($h, [ref]$p)
    if ($p -eq $ProcessId -and [Shot]::IsWindowVisible($h)) {
        $r = New-Object Shot+R; [void][Shot]::GetWindowRect($h, [ref]$r); $w = $r.Ri - $r.L; $q = $r.B - $r.T
        $s = New-Object Text.StringBuilder 200; [void][Shot]::GetWindowText($h, $s, 200)
        Write-Host "venster '$s' ${w}x$q op $($r.L),$($r.T) voorgrond=$([Shot]::GetForegroundWindow() -eq $h)"
        if ($w -gt 50 -and $q -gt 50) {
            $b = New-Object Drawing.Bitmap $w, $q; $g = [Drawing.Graphics]::FromImage($b); $dc = $g.GetHdc()
            [void][Shot]::PrintWindow($h, $dc, 2); $g.ReleaseHdc($dc); $b.Save(($Out -replace '\.png$', "-$script:i.png")); $script:i++
        }
    }
    $true }, [IntPtr]::Zero) | Out-Null
