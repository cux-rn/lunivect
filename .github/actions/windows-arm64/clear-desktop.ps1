# Show the desktop of a machine of GitHub that has just been set up. SPDX-License-Identifier: MIT
#
# Windows asks about privacy on the whole screen, in front of every window of a test; when that page ends, the start menu opens. Both are
# in windows that EnumWindows does not tell of, so this asks what is at a few points of the screen. Only for a machine that is thrown away.
Add-Type @'
using System; using System.Text; using System.Collections.Generic; using System.Runtime.InteropServices;
public static class Desk {
  delegate bool Each(IntPtr w, IntPtr l);
  struct P { public int x, y; }
  [DllImport("user32.dll")] static extern bool EnumWindows(Each e, IntPtr l);
  [DllImport("user32.dll")] static extern bool IsWindowVisible(IntPtr w);
  [DllImport("user32.dll")] static extern bool ShowWindow(IntPtr w, int how);
  [DllImport("user32.dll")] static extern IntPtr WindowFromPoint(P p);
  [DllImport("user32.dll")] static extern int GetSystemMetrics(int i);
  [DllImport("user32.dll")] static extern uint GetWindowThreadProcessId(IntPtr w, out uint pid);
  [DllImport("user32.dll", CharSet = CharSet.Unicode)] static extern int GetClassName(IntPtr w, StringBuilder s, int n);
  static string Class(IntPtr w) { var s = new StringBuilder(200); GetClassName(w, s, 200); return s.ToString(); }
  public static void Hide() {
    EnumWindows((w, l) => {
      string c = Class(w);
      if (IsWindowVisible(w) && (c == "Shell_OOBEProxy" || c == "ConsoleWindowClass" || c == "#32770")) ShowWindow(w, 0);
      return true;
    }, IntPtr.Zero);
  }
  public static List<string> InFront() {
    var found = new List<string>();
    for (int i = 1; i < 10; ++i) {
      P p; p.x = GetSystemMetrics(0) * (1 + (i - 1) % 3) / 4; p.y = GetSystemMetrics(1) * (1 + (i - 1) / 3) / 4;
      IntPtr w = WindowFromPoint(p);
      if (w == IntPtr.Zero) continue;
      uint pid; GetWindowThreadProcessId(w, out pid);
      string name = "?"; try { name = System.Diagnostics.Process.GetProcessById((int)pid).ProcessName; } catch {}
      if (!found.Contains(name)) found.Add(name);
    }
    return found;
  }
}
'@
$ended = @()
for ($i = 0; $i -lt 15; $i++) {
    [Desk]::Hide()
    $front = @([Desk]::InFront() | Where-Object { $_ -ne 'explorer' })
    if (-not $front) { break }
    foreach ($name in $front) {
        if ($name -in 'WWAHost', 'StartMenuExperienceHost', 'SearchHost', 'ShellExperienceHost') {
            Stop-Process -Name $name -Force -ErrorAction SilentlyContinue
            $ended += $name
        }
    }
    Start-Sleep 2
}
"ended: $(@($ended | Select-Object -Unique) -join ', '); in front now: $([Desk]::InFront() -join ', ')"
