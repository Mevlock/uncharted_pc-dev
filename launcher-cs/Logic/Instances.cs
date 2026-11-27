// SPDX-License-Identifier: GPL-3.0-or-later
// What runs on one installation, between processes: named mutexes per installation folder (the same names as
// uncharted_launcher.py's instance_name, so the Python launcher and this one see each other).
//   window  the launcher's window (one per installation; a second start brings the first one forward)
//   game    a game started by a launcher (the window, --play), held while it runs
//   switch  a version change or an update installing: held by the switcher / installer from its start to its end;
//           while it exists nothing else touches the installation (no clean-up of the update folder, no repair of
//           a stopped switch, no window, no game)
// A role is held while a process has the named mutex open (the object exists): owning it is not needed, so a holder
// can hand it to a process it starts (the switcher opens it before its parent closes) without a gap.
using System.Runtime.InteropServices;
using System.Security.Cryptography;
using System.Text;

namespace Uncharted.Logic;

public static class Instances
{
    /// <summary>The mutex name of a role on the installation in portDir (uncharted_launcher.py instance_name).</summary>
    public static string Name(string role, string portDir)
    {
        var norm = Path.GetFullPath(portDir).TrimEnd('\\', '/').Replace('/', '\\').ToLowerInvariant();
        var key = Convert.ToHexString(SHA256.HashData(Encoding.UTF8.GetBytes(norm)))[..16].ToLowerInvariant();
        return $"Local\\Uncharted-{role}-{key}";
    }

    /// <summary>A role held: the mutex open until Dispose.</summary>
    public sealed class Lease : IDisposable
    {
        Mutex? m;
        internal Lease(Mutex? m) { this.m = m; }
        public void Dispose() { var x = Interlocked.Exchange(ref m, null); try { x?.Dispose(); } catch { } }
        /// <summary>The handle inherited by processes started while this is on (the game's run.py holds the role
        /// while the game runs, also after the launcher closed: close_on_play).</summary>
        public void Inheritable(bool on)
        {
            if (m == null || !OperatingSystem.IsWindows()) return;
            try { SetHandleInformation(m.SafeWaitHandle.DangerousGetHandle(), 1, on ? 1u : 0u); } catch { }
        }
    }

    /// <summary>The role for this process alone: null when another process (or another lease here) holds it. Where named
    /// mutexes cannot be made, a lease without one (nothing to coordinate with).</summary>
    public static Lease? Claim(string role, string portDir)
    {
        Mutex m;
        try { m = new Mutex(false, Name(role, portDir), out var created); if (!created) { m.Dispose(); return null; } }
        catch (Exception e) when (e is IOException or UnauthorizedAccessException or PlatformNotSupportedException or WaitHandleCannotBeOpenedException)
        {
            // (access denied: the mutex exists in another security context, so it is held)
            if (e is UnauthorizedAccessException) return null;
            return new Lease(null);
        }
        return new Lease(m);
    }

    /// <summary>The role held as well (the switcher: opened while its parent still holds it, kept until it ends).</summary>
    public static Lease Join(string role, string portDir)
    {
        try { return new Lease(new Mutex(false, Name(role, portDir))); }
        catch (Exception e) when (e is IOException or UnauthorizedAccessException or PlatformNotSupportedException or WaitHandleCannotBeOpenedException)
        { return new Lease(null); }
    }

    /// <summary>Whether some process holds the role.</summary>
    public static bool Held(string role, string portDir)
    {
        try
        {
            if (!Mutex.TryOpenExisting(Name(role, portDir), out var m)) return false;
            m.Dispose();
            return true;
        }
        catch (UnauthorizedAccessException) { return true; }
        catch (Exception e) when (e is IOException or PlatformNotSupportedException) { return false; }
    }

    /// <summary>Waits until nobody holds the role (true), at most `timeout`.</summary>
    public static bool WaitFree(string role, string portDir, TimeSpan timeout)
    {
        var until = DateTime.UtcNow + timeout;
        while (Held(role, portDir))
        {
            if (DateTime.UtcNow >= until) return false;
            Thread.Sleep(250);
        }
        return true;
    }

    // ---- the hand-over between a holder and the process it starts: the child says once it holds the role ----
    static string ReadyName(string role, string portDir, int parentPid) => Name(role, portDir) + "-ready-" + parentPid;

    /// <summary>The parent's side: made before the child starts; Wait for the child's signal.</summary>
    public static EventWaitHandle? ReadySignal(string role, string portDir)
    {
        if (!OperatingSystem.IsWindows()) return null;
        try { return new EventWaitHandle(false, EventResetMode.ManualReset, ReadyName(role, portDir, Environment.ProcessId)); }
        catch (Exception e) when (e is IOException or UnauthorizedAccessException or PlatformNotSupportedException or WaitHandleCannotBeOpenedException) { return null; }
    }

    /// <summary>The child's side, once it holds the role: the parent may close.</summary>
    public static void SignalReady(string role, string portDir, int parentPid)
    {
        if (!OperatingSystem.IsWindows()) return;
        try { if (EventWaitHandle.TryOpenExisting(ReadyName(role, portDir, parentPid), out var e)) { e.Set(); e.Dispose(); } }
        catch (Exception e) when (e is IOException or UnauthorizedAccessException or PlatformNotSupportedException) { }
    }

    /// <summary>The installation a launcher in portDir belongs to: portDir, or two folders up for a launcher started
    /// from a kept backup (versions\&lt;release&gt;).</summary>
    public static string Installation(string portDir)
    {
        var up = Directory.GetParent(Path.GetFullPath(portDir).TrimEnd('\\', '/'));
        return up?.Name.Equals("versions", StringComparison.OrdinalIgnoreCase) == true && up.Parent != null ? up.Parent.FullName : portDir;
    }

    [DllImport("kernel32", SetLastError = true)] static extern bool SetHandleInformation(IntPtr h, uint mask, uint flags);
}
