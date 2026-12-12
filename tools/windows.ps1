# Toont alle vensters (met tekst van knoppen en labels) op het onzichtbare testbureaublad.
Add-Type @'
using System; using System.Text; using System.Collections.Generic; using System.Runtime.InteropServices;
public static class TestDesk {
  delegate bool E(IntPtr h, IntPtr l);
  [DllImport("user32.dll", CharSet=CharSet.Unicode, SetLastError=true)] static extern IntPtr OpenDesktop(string n, uint f, bool i, uint a);
  [DllImport("user32.dll")] static extern bool EnumDesktopWindows(IntPtr d, E e, IntPtr l);
  [DllImport("user32.dll")] static extern bool EnumChildWindows(IntPtr h, E e, IntPtr l);
  [DllImport("user32.dll")] static extern bool CloseDesktop(IntPtr d);
  [DllImport("user32.dll")] static extern bool IsWindowVisible(IntPtr h);
  [DllImport("user32.dll")] static extern uint GetWindowThreadProcessId(IntPtr h, out uint p);
  [DllImport("user32.dll", CharSet=CharSet.Unicode)] static extern int GetClassName(IntPtr h, StringBuilder s, int n);
  [DllImport("user32.dll", CharSet=CharSet.Unicode)] static extern IntPtr SendMessageTimeout(IntPtr h, uint m, IntPtr w, StringBuilder l, uint f, uint t, out IntPtr r);
  [DllImport("user32.dll")] static extern bool GetWindowRect(IntPtr h, out R r);
  public struct R { public int L, T, Ri, B; }
  static string Describe(IntPtr h) {
    var c = new StringBuilder(100); GetClassName(h, c, 100); var t = new StringBuilder(2000); IntPtr x; uint p;
    SendMessageTimeout(h, 0x0D, (IntPtr)2000, t, 2, 300, out x); R r; GetWindowRect(h, out r); GetWindowThreadProcessId(h, out p);
    return h + " pid=" + p + " [" + c + "] '" + t + "' " + (r.Ri-r.L) + "x" + (r.B-r.T) + " zichtbaar=" + IsWindowVisible(h);
  }
  public static string[] List(string name) {
    var o = new List<string>(); IntPtr d = OpenDesktop(name, 0, false, 0x10000000);
    if (d == IntPtr.Zero) return new[]{ "geen testbureaublad (" + Marshal.GetLastWin32Error() + ")" };
    EnumDesktopWindows(d, (h, l) => { if (IsWindowVisible(h)) { o.Add(Describe(h)); EnumChildWindows(h, (k, m) => { o.Add("    " + Describe(k)); return true; }, IntPtr.Zero); } return true; }, IntPtr.Zero);
    CloseDesktop(d); return o.ToArray();
  }
}
'@
[TestDesk]::List("swat4-online-test")
