// SPDX-License-Identifier: GPL-3.0-or-later
using System.ComponentModel;
using System.Diagnostics;
using System.Runtime.InteropServices;
using System.Text;
using Microsoft.Win32.SafeHandles;

namespace Uncharted.Logic;

/// <summary>CreateProcess with stdout and stderr on ONE handle (a pipe, or a file), stdin empty, no console window, in a
/// new job: what the Python launcher's subprocess.Popen(stdout=PIPE, stderr=STDOUT, stdin=DEVNULL,
/// creationflags=CREATE_NO_WINDOW) + GameJob did. .NET's Process can only give two separate pipes, which would change
/// the order of the lines in the log.
/// Linux: setsid sh -c 'exec ... 2>&amp;1 &lt;/dev/null' (the same one stream, stdin empty); the process group of its own
/// (setsid) is what the job is on Windows: Terminate ends everything the game started.</summary>
public sealed class WinProcess : IDisposable
{
    public int Pid { get; private set; }
    public SafeWaitHandle? ProcessHandle { get; private set; }
    public IntPtr Job { get; private set; }
    /// <summary>The reading end of the output pipe (null when the output went to a file).</summary>
    public Stream? Output { get; private set; }
    Process? unix;

    public static WinProcess Start(string file, string args, string cwd, IDictionary<string, string> env, string? outputFile)
    {
        if (!OperatingSystem.IsWindows()) return StartUnix(file, args, cwd, env, outputFile);
        var sa = new SECURITY_ATTRIBUTES { nLength = Marshal.SizeOf<SECURITY_ATTRIBUTES>(), bInheritHandle = true };
        IntPtr readEnd = IntPtr.Zero, writeEnd, nul;
        if (outputFile == null)
        {
            if (!CreatePipe(out readEnd, out writeEnd, ref sa, 0)) throw new Win32Exception();
            SetHandleInformation(readEnd, 1 /*HANDLE_FLAG_INHERIT*/, 0);
        }
        else
        {
            writeEnd = CreateFileW(outputFile, 0x40000000 /*GENERIC_WRITE*/ | 0x4 /*FILE_APPEND_DATA*/, 7 /*read|write|delete: the next run's log rotation can move it*/, ref sa, 4 /*OPEN_ALWAYS*/, 0x80, IntPtr.Zero);
            if (writeEnd == new IntPtr(-1)) throw new Win32Exception();
            SetFilePointerEx(writeEnd, 0, IntPtr.Zero, 2 /*FILE_END*/);
        }
        nul = CreateFileW("NUL", 0x80000000 /*GENERIC_READ*/, 3, ref sa, 3 /*OPEN_EXISTING*/, 0, IntPtr.Zero);
        var si = new STARTUPINFO
        {
            cb = Marshal.SizeOf<STARTUPINFO>(), dwFlags = 0x100 /*STARTF_USESTDHANDLES*/,
            hStdInput = nul, hStdOutput = writeEnd, hStdError = writeEnd,
        };
        var block = new StringBuilder();
        foreach (var (k, v) in env.OrderBy(kv => kv.Key, StringComparer.OrdinalIgnoreCase)) block.Append(k).Append('=').Append(v).Append('\0');
        block.Append('\0');
        var cmd = new StringBuilder(Quote(file) + (args.Length > 0 ? " " + args : ""));
        const uint CREATE_NO_WINDOW = 0x08000000, CREATE_UNICODE_ENVIRONMENT = 0x400, CREATE_SUSPENDED = 0x4;
        bool ok = CreateProcessW(null, cmd, IntPtr.Zero, IntPtr.Zero, true, CREATE_NO_WINDOW | CREATE_UNICODE_ENVIRONMENT | CREATE_SUSPENDED,
                                 block.ToString(), cwd, ref si, out var pi);
        var err = Marshal.GetLastWin32Error();
        CloseHandle(writeEnd); CloseHandle(nul);
        if (!ok)
        {
            if (readEnd != IntPtr.Zero) CloseHandle(readEnd);
            throw new Win32Exception(err);
        }
        var w = new WinProcess { Pid = pi.dwProcessId, ProcessHandle = new SafeWaitHandle(pi.hProcess, true) };
        // In the job before it runs a single instruction: nothing it starts can slip out of Stop.
        w.Job = CreateJobObjectW(IntPtr.Zero, null);
        if (w.Job != IntPtr.Zero && !AssignProcessToJobObject(w.Job, pi.hProcess)) { CloseHandle(w.Job); w.Job = IntPtr.Zero; }
        ResumeThread(pi.hThread); CloseHandle(pi.hThread);
        if (readEnd != IntPtr.Zero) w.Output = new FileStream(new SafeFileHandle(readEnd, true), FileAccess.Read, 1);
        return w;
    }

    static WinProcess StartUnix(string file, string args, string cwd, IDictionary<string, string> env, string? outputFile)
    {
        var psi = new ProcessStartInfo("setsid") { UseShellExecute = false, WorkingDirectory = cwd, RedirectStandardOutput = outputFile == null };
        psi.ArgumentList.Add("sh");
        psi.ArgumentList.Add("-c");
        psi.ArgumentList.Add("exec " + Quote(file) + (args.Length > 0 ? " " + args : "") +
                             (outputFile != null ? " >>" + Quote(outputFile) : "") + " 2>&1 </dev/null");
        psi.Environment.Clear();
        foreach (var (k, v) in env) psi.Environment[k] = v;
        var proc = Process.Start(psi) ?? throw new Win32Exception("setsid could not be started");
        var w = new WinProcess { Pid = proc.Id, unix = proc };
        if (outputFile == null) w.Output = proc.StandardOutput.BaseStream;
        return w;
    }

    /// <summary>One argument for the command line: Windows' CreateProcess quoting, sh's on Linux.</summary>
    public static string Quote(string a) => OperatingSystem.IsWindows()
        ? (a.Length > 0 && !a.Any(c => c is ' ' or '\t' or '"') ? a : "\"" + a.Replace("\"", "\\\"") + "\"")
        : (a.Length > 0 && a.All(c => char.IsAsciiLetterOrDigit(c) || c is '/' or '.' or '_' or '-' or '=' or ':' or ',' or '+')
            ? a : "'" + a.Replace("'", "'\\''") + "'");

    public int WaitForExit()
    {
        if (unix != null) { unix.WaitForExit(); return unix.ExitCode; }
        WaitForSingleObject(ProcessHandle!.DangerousGetHandle(), 0xFFFFFFFF);
        GetExitCodeProcess(ProcessHandle.DangerousGetHandle(), out var code);
        return unchecked((int)code);
    }

    public void Terminate()
    {
        if (unix != null)
        {
            if (kill(-Pid, 9 /*SIGKILL*/) != 0) { try { unix.Kill(true); } catch (InvalidOperationException) { } }
            return;
        }
        if (Job != IntPtr.Zero) TerminateJobObject(Job, 1);
        else if (ProcessHandle != null) TerminateProcess(ProcessHandle.DangerousGetHandle(), 1);
    }

    public void Dispose()
    {
        if (Job != IntPtr.Zero) { CloseHandle(Job); Job = IntPtr.Zero; }
        ProcessHandle?.Dispose();
        Output?.Dispose();
        unix?.Dispose();
    }

    [DllImport("libc", SetLastError = true)] static extern int kill(int pid, int sig);

    [StructLayout(LayoutKind.Sequential)] struct SECURITY_ATTRIBUTES { public int nLength; public IntPtr lpSecurityDescriptor; public bool bInheritHandle; }
    [StructLayout(LayoutKind.Sequential, CharSet = CharSet.Unicode)]
    struct STARTUPINFO
    {
        public int cb; public string? lpReserved, lpDesktop, lpTitle;
        public int dwX, dwY, dwXSize, dwYSize, dwXCountChars, dwYCountChars, dwFillAttribute, dwFlags;
        public short wShowWindow, cbReserved2; public IntPtr lpReserved2, hStdInput, hStdOutput, hStdError;
    }
    [StructLayout(LayoutKind.Sequential)] struct PROCESS_INFORMATION { public IntPtr hProcess, hThread; public int dwProcessId, dwThreadId; }

    [DllImport("kernel32", SetLastError = true)] static extern bool CreatePipe(out IntPtr r, out IntPtr w, ref SECURITY_ATTRIBUTES sa, int size);
    [DllImport("kernel32", SetLastError = true)] static extern bool SetHandleInformation(IntPtr h, int mask, int flags);
    [DllImport("kernel32", SetLastError = true, CharSet = CharSet.Unicode)]
    static extern IntPtr CreateFileW(string name, uint access, uint share, ref SECURITY_ATTRIBUTES sa, uint disp, uint flags, IntPtr template);
    [DllImport("kernel32")] static extern bool SetFilePointerEx(IntPtr h, long dist, IntPtr newPos, uint method);
    [DllImport("kernel32", SetLastError = true, CharSet = CharSet.Unicode)]
    static extern bool CreateProcessW(string? app, StringBuilder cmd, IntPtr pa, IntPtr ta, bool inherit, uint flags,
                                      string env, string cwd, ref STARTUPINFO si, out PROCESS_INFORMATION pi);
    [DllImport("kernel32")] static extern uint ResumeThread(IntPtr t);
    [DllImport("kernel32")] static extern bool CloseHandle(IntPtr h);
    [DllImport("kernel32")] static extern uint WaitForSingleObject(IntPtr h, uint ms);
    [DllImport("kernel32")] static extern bool GetExitCodeProcess(IntPtr h, out uint code);
    [DllImport("kernel32")] static extern bool TerminateProcess(IntPtr h, uint code);
    [DllImport("kernel32", CharSet = CharSet.Unicode)] static extern IntPtr CreateJobObjectW(IntPtr a, string? name);
    [DllImport("kernel32")] static extern bool AssignProcessToJobObject(IntPtr job, IntPtr proc);
    [DllImport("kernel32")] static extern bool TerminateJobObject(IntPtr job, uint code);
}
