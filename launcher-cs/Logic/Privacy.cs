// SPDX-License-Identifier: GPL-3.0-or-later
// The same rules as scripts/privacy.py (the game's start script and the Python launcher): keep both in step.
using System.Runtime.InteropServices;
using System.Text;
using System.Text.RegularExpressions;

namespace Uncharted.Logic;

/// <summary>Takes the Windows user name and the home folder out of text a player may post (last_run.log, the report
/// zip): the home folder (also its 8.3 short form, either slash, doubled backslashes as in JSON, any case) becomes
/// %USERPROFILE% ($HOME on Linux), the user name or the PC's name as a folder of its own elsewhere ("D:\bob\Games",
/// "\\BOBS-PC\share") becomes &lt;user&gt; / &lt;pc&gt;. A name only replaces whole folder names: "bob" leaves
/// "C:\Users\bobby" and "bob's" alone, and a generic account name ("user", "admin") is left as it is.</summary>
public sealed class Privacy
{
    static Privacy? current;
    /// <summary>This PC's (made at the first use: after the tables below).</summary>
    public static Privacy Current => current ??= FromSystem();
    public static string Clean(string text) => Current.Anonymise(text);

    readonly Regex? home, user, machine;
    readonly string homeText;
    readonly string[] binaryNames; // the user and PC names Mask overwrites in binary files (no generic ones)

    // Not names of a person: the port's own "user" folder and Windows' built-in accounts and folders.
    static readonly HashSet<string> Generic = new(StringComparer.OrdinalIgnoreCase)
    { "user", "users", "admin", "administrator", "public", "default", "guest", "owner", "windows", "system", "root", "home" };

    // (a match ends where a folder name would: not before a letter, digit, "_" or "-", nor before ".x")
    const string End = @"(?![\w\-])(?!\.\w)";

    public Privacy(IEnumerable<string?> homes, string? userName, string? machineName, string homePlaceholder)
    {
        homeText = homePlaceholder;
        var forms = homes.Where(h => !string.IsNullOrWhiteSpace(h)).Select(h => h!.TrimEnd('\\', '/'))
            // (a drive root or "/" is no home folder to take out)
            .Where(h => h.Split('\\', '/').Count(s => s.Length > 0) >= 2)
            .Distinct(StringComparer.OrdinalIgnoreCase).OrderByDescending(h => h.Length).ToList();
        if (forms.Count > 0)
            home = new Regex("(?:" + string.Join("|", forms.Select(PathPattern)) + ")" + End, RegexOptions.IgnoreCase | RegexOptions.CultureInvariant);
        user = NamePattern(userName, @"(?<=[\\/])");
        machine = NamePattern(machineName, @"(?<=[\\/]{2})");
        binaryNames = new[] { userName, machineName }
            .Where(n => !string.IsNullOrWhiteSpace(n) && n!.Length >= 2 && !Generic.Contains(n!)).Select(n => n!)
            .OrderByDescending(n => n.Length).ToArray(); // (longest first: "bob" inside "bobs-pc" after the PC's name)
    }

    /// <summary>A binary file a player may post (the game's crash dump): every copy of the user name and the PC's name,
    /// as UTF-16 (Windows' paths) and as single bytes (ASCII / UTF-8), any case of A-Z, overwritten in place with "_" of
    /// the same length, so the file keeps its layout and still opens in a debugger. Unlike Anonymise it masks the name
    /// anywhere, not only as a whole folder name.</summary>
    public static void MaskBinary(byte[] data) => Current.Mask(data);

    public void Mask(byte[] data)
    {
        foreach (var name in binaryNames)
        {
            MaskPattern(data, Encoding.UTF8.GetBytes(name), 1);
            MaskPattern(data, Encoding.Unicode.GetBytes(name), 2);
        }
    }

    static byte Fold(byte b) => b is >= (byte)'A' and <= (byte)'Z' ? (byte)(b | 0x20) : b;

    static void MaskPattern(byte[] data, byte[] pattern, int unit)
    {
        if (pattern.Length == 0) return;
        var p = pattern.Select(Fold).ToArray();
        for (int i = 0; i + p.Length <= data.Length; i++)
        {
            if (Fold(data[i]) != p[0]) continue;
            int k = 1;
            while (k < p.Length && Fold(data[i + k]) == p[k]) k++;
            if (k < p.Length) continue;
            for (int j = 0; j < p.Length; j++) data[i + j] = unit == 2 && (j & 1) == 1 ? (byte)0 : (byte)'_';
            i += p.Length - 1;
        }
    }

    /// <summary>A path as a pattern: each separator matches \, / or \\ (JSON); the rest literally.</summary>
    static string PathPattern(string path) =>
        string.Join(@"[\\/]{1,2}", Regex.Split(path, @"[\\/]+").Select(Regex.Escape));

    static Regex? NamePattern(string? name, string before)
    {
        if (string.IsNullOrWhiteSpace(name) || name.Length < 2 || Generic.Contains(name)) return null;
        return new Regex(before + Regex.Escape(name) + End, RegexOptions.IgnoreCase | RegexOptions.CultureInvariant);
    }

    public string Anonymise(string text)
    {
        if (string.IsNullOrEmpty(text)) return text;
        if (home != null) text = home.Replace(text, homeText.Replace("$", "$$"));
        if (machine != null) text = machine.Replace(text, "<pc>");
        if (user != null) text = user.Replace(text, "<user>");
        return text;
    }

    static Privacy FromSystem()
    {
        var homes = new List<string?>();
        try { homes.Add(Environment.GetFolderPath(Environment.SpecialFolder.UserProfile)); } catch { }
        homes.Add(Environment.GetEnvironmentVariable(OperatingSystem.IsWindows() ? "USERPROFILE" : "HOME"));
        foreach (var h in homes.ToList()) if (ShortPath(h) is { } s) homes.Add(s);
        string? user = null, machine = null;
        try { user = Environment.UserName; } catch { }
        try { machine = Environment.MachineName; } catch { }
        return new Privacy(homes, user, machine, OperatingSystem.IsWindows() ? "%USERPROFILE%" : "$HOME");
    }

    /// <summary>The 8.3 form of a path ("C:\Users\JOHNSM~1"), or null (none, or not Windows).</summary>
    public static string? ShortPath(string? path)
    {
        if (!OperatingSystem.IsWindows() || string.IsNullOrEmpty(path)) return null;
        try
        {
            var buf = new StringBuilder(1024);
            var n = GetShortPathNameW(path, buf, buf.Capacity);
            return n > 0 && n < buf.Capacity ? buf.ToString() : null;
        }
        catch (Exception e) when (e is DllNotFoundException or EntryPointNotFoundException) { return null; }
    }

    [DllImport("kernel32", CharSet = CharSet.Unicode, SetLastError = true)]
    static extern int GetShortPathNameW(string longPath, StringBuilder shortPath, int size);
}
