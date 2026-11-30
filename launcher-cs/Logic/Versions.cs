// SPDX-License-Identifier: GPL-3.0-or-later
// Port of uncharted_launcher.py's version switcher (Advanced > Version) and update install, 1:1 with its safety rules:
// release_choices, download_release, release_name, installed_release, backup_folder_name, version_backups,
// whole_release, prune_backups, folders_inside, folder_empty, remove_tree, folder_size, remove_backups, same_drive,
// stage_release, SwitchIncomplete, rename_retried, switch_files, switch_version, install_update.
using System.IO.Compression;
using System.Net.Http;
using System.Text.Json;
using System.Text.Json.Nodes;
using System.Text.RegularExpressions;

namespace Uncharted.Logic;

public sealed record ReleaseChoice(string Name, string Url, string Page, bool Test);

/// <summary>A switch that failed and could not move every file back: where each release's files are. Never tried again,
/// nothing of it deleted.</summary>
public sealed class SwitchIncompleteException : IOException
{
    public Exception Cause { get; }
    public Dictionary<string, List<string>> Old { get; }
    public Dictionary<string, List<string>> New { get; }
    public SwitchIncompleteException(Exception cause, Dictionary<string, List<string>> old, Dictionary<string, List<string>> @new)
        : base(cause.Message + "; not every file could be moved back", cause) { Cause = cause; Old = old; New = @new; }
}

public static class Versions
{
    /// <summary>What a switch moves out with the release (uncharted_launcher.py PROGRAM_FILES, the new launcher's own
    /// files included: an older release does not ship them, so they leave with the release they belong to).</summary>
    public static List<string> ProgramFiles => Tables.Strings("program_files");
    public static HashSet<string> SwitchKeep => Tables.Strings("switch_keep").ToHashSet(StringComparer.OrdinalIgnoreCase);
    public static List<string> WholeRelease => Tables.Strings("whole_release");
    public static string ReleaseFile => (string)Tables.Launcher["release_file"]!;
    public static List<long> OldestSwitch => Tables.Launcher["oldest_switch_version"]!.AsArray().Select(n => (long)n!).ToList();
    public static List<long> FirstSwitch => Tables.Launcher["first_switch_version"]!.AsArray().Select(n => (long)n!).ToList();
    public static int KeepBackups => (int)Tables.Launcher["keep_backups"]!;
    public const string IncomingDir = ".incoming";
    /// <summary>Tests: StageRelease copies as for a download on another drive.</summary>
    public static bool ForceStageCopy;

    /// <summary>The download URL of a GitHub release's zip (null without one). The zip is the Windows package: on Linux
    /// none (a Windows release must never be offered for installing over a Linux one; Linux releases: HasLinuxAsset).</summary>
    public static string? ReleaseZip(JsonObject release)
    {
        if (!OperatingSystem.IsWindows()) return null;
        if (release["assets"] is not JsonArray assets) return null;
        foreach (var a in assets)
            if (a is JsonObject o && (Str(o["name"]) ?? "").ToLowerInvariant().EndsWith(".zip"))
                return Str(o["browser_download_url"]);
        return null;
    }

    /// <summary>A release with a Linux package (an asset named for Linux: uncharted-linux.tar.zst, an AppImage).</summary>
    public static bool HasLinuxAsset(JsonObject release) =>
        release["assets"] is JsonArray assets &&
        assets.Any(a => a is JsonObject o && (Str(o["name"]) ?? "").Contains("linux", StringComparison.OrdinalIgnoreCase));

    static string? Str(JsonNode? n) => n is JsonValue v && v.TryGetValue<string>(out var s) ? s : null;
    static bool Truthy(JsonNode? n) => n is JsonValue v && (v.TryGetValue<bool>(out var b) ? b : v.TryGetValue<string>(out var s) ? s.Length > 0 : v.TryGetValue<double>(out var d) && d != 0);

    /// <summary>The releases Advanced > Version offers, newest first; a release before the test builds with its number.</summary>
    public static List<ReleaseChoice> ReleaseChoices(JsonArray releases, bool testBuilds = false, IReadOnlyList<long>? oldest = null, string? fallbackPage = null)
    {
        oldest ??= OldestSwitch;
        fallbackPage ??= (string)Tables.Launcher["releases_page"]!;
        var found = new List<ReleaseChoice>();
        foreach (var r in releases)
        {
            if (r is not JsonObject release) continue;
            var tag = Str(release["tag_name"]) ?? "";
            var url = ReleaseZip(release);
            var test = Truthy(release["prerelease"]);
            if (Truthy(release["draft"]) || url == null || Py.CompareTuples(Py.VersionTuple(tag), oldest) < 0 || (test && !testBuilds)) continue;
            var name = tag.Length > 0 && (tag[0] == 'v' || tag[0] == 'V') ? tag[1..] : tag;
            found.Add(new ReleaseChoice(name, url, Str(release["html_url"]) is { Length: > 0 } h ? h : fallbackPage, test));
        }
        // sorted by (version tuple, not test) descending; stable for equal keys as Python's sort
        return found.Select((c, i) => (c, i))
            .OrderByDescending(x => x.c, Comparer<ReleaseChoice>.Create((a, b) =>
            {
                var c = Py.CompareTuples(Py.VersionTuple(a.Name), Py.VersionTuple(b.Name));
                return c != 0 ? c : (!a.Test).CompareTo(!b.Test);
            }))
            .ThenBy(x => x.i).Select(x => x.c).ToList();
    }

    static readonly HttpClient http = new() { Timeout = TimeSpan.FromSeconds(60) };
    /// <summary>A download that gets nothing for this long stops (Python's urlopen(timeout=60) per read).</summary>
    public static TimeSpan DownloadIdle = TimeSpan.FromSeconds(60);
    static Versions() { http.DefaultRequestHeaders.UserAgent.ParseAdd("uncharted-launcher"); }

    /// <summary>The JSON answer of a GitHub API request (15 s); any failure is an IOException.</summary>
    public static async Task<JsonNode?> GithubJson(string url)
    {
        try
        {
            using var req = new HttpRequestMessage(HttpMethod.Get, url);
            req.Headers.Accept.ParseAdd("application/vnd.github+json");
            using var cts = new CancellationTokenSource(TimeSpan.FromSeconds(15));
            using var resp = await http.SendAsync(req, cts.Token);
            resp.EnsureSuccessStatusCode();
            return JsonNode.Parse(await resp.Content.ReadAsStringAsync(cts.Token));
        }
        catch (Exception e) when (e is HttpRequestException or TaskCanceledException or JsonException)
        { throw new IOException("the answer from GitHub stopped partway or failed (" + e.Message + ")", e); }
    }

    /// <summary>Where the port's release files are (the GitHub API's browser_download_url of each): no other address is
    /// downloaded (uncharted_launcher.py RELEASE_DOWNLOADS).</summary>
    public static string ReleaseDownloads
    {
        get { var page = (string)Tables.Launcher["releases_page"]!; return page[..page.LastIndexOf("/releases/", StringComparison.Ordinal)] + "/releases/download/"; }
    }
    public const long MaxDownload = 2L << 30;   // (a release's zip is about 190 MB)
    public const long MaxUnpacked = 4L << 30;

    /// <summary>Downloads a release's zip into updateDir and unpacks it; returns the folder holding its Uncharted.exe.
    /// Every failure is an IOException and leaves nothing in updateDir. Only a file of the port's releases
    /// (ReleaseDownloads) is fetched, at most MaxDownload bytes, and unpacked only when its files come to at most
    /// MaxUnpacked.</summary>
    public static async Task<string> DownloadRelease(string url, string updateDir, Action<int> progress, Func<Stream>? source = null, long? length = null)
    {
        if (!url.StartsWith(ReleaseDownloads, StringComparison.Ordinal)) throw new IOException($"{url} is not a file of the port's releases");
        RemoveTree(updateDir, true);
        try
        {
            Directory.CreateDirectory(updateDir);
            var archive = Path.Combine(updateDir, "update.zip");
            long total = 0, done = 0; int shown = -1;
            HttpResponseMessage? resp = null;
            Stream input;
            if (source != null) { input = source(); total = length ?? 0; }
            else
            {
                resp = await http.GetAsync(url, HttpCompletionOption.ResponseHeadersRead);
                resp.EnsureSuccessStatusCode();
                total = resp.Content.Headers.ContentLength ?? 0;
                input = await resp.Content.ReadAsStreamAsync();
            }
            using (resp)
            using (input)
            using (var output = File.Create(archive))
            {
                // (each read within 60 s: HttpClient.Timeout ends at the headers, a stalled body would hang forever)
                var buf = new byte[1 << 20]; int n;
                using var idle = new CancellationTokenSource();
                while (true)
                {
                    idle.CancelAfter(DownloadIdle);
                    try { n = await input.ReadAsync(buf, idle.Token); }
                    catch (OperationCanceledException) { throw new IOException($"the download stalled (nothing for {DownloadIdle.TotalSeconds:0} s)"); }
                    if (n <= 0) break;
                    output.Write(buf, 0, n); done += n;
                    if (done > MaxDownload) throw new IOException($"the download is larger than {MaxDownload >> 30} GB: no release is");
                    var percent = total > 0 ? (int)(done * 100 / total) : 0;
                    if (percent != shown) { shown = percent; progress(percent); }
                }
            }
            if (total > 0 && done != total) throw new IOException($"the download stopped after {done >> 20} of {total >> 20} MB");
            try { Extract(archive, Path.Combine(updateDir, "new")); }
            catch (Exception e) when (e is InvalidDataException or NotSupportedException or EndOfStreamException)
            { throw new IOException($"the download is damaged ({e.Message})", e); }
            File.Delete(archive);
            var exe = Directory.EnumerateFiles(Path.Combine(updateDir, "new"), "Uncharted.exe", SearchOption.AllDirectories).FirstOrDefault();
            if (exe == null) throw new IOException("Uncharted.exe is missing from the download");
            return Path.GetDirectoryName(exe)!;
        }
        catch (HttpRequestException e) { RemoveTree(updateDir, true); throw new IOException($"the download stopped ({e.Message})", e); }
        catch { RemoveTree(updateDir, true); throw; }
    }

    /// <summary>Unpacks a zip, every member's CRC-32 checked (a damaged member is an InvalidDataException, as Python's
    /// zlib.error / BadZipFile), never outside `to`.</summary>
    static void Extract(string archive, string to)
    {
        var root = Path.GetFullPath(to) + Path.DirectorySeparatorChar;
        using var zip = ZipFile.OpenRead(archive);
        if (zip.Entries.Sum(e => e.Length) > MaxUnpacked) throw new InvalidDataException($"its files come to more than {MaxUnpacked >> 30} GB");
        long written = 0;
        foreach (var e in zip.Entries)
        {
            var dst = Path.GetFullPath(Path.Combine(to, e.FullName));
            if (!dst.StartsWith(root, StringComparison.OrdinalIgnoreCase)) throw new InvalidDataException($"{e.FullName} points outside the folder");
            if (e.FullName.EndsWith('/') || e.FullName.EndsWith('\\')) { Directory.CreateDirectory(dst); continue; }
            Directory.CreateDirectory(Path.GetDirectoryName(dst)!);
            uint crc = 0xFFFFFFFF;
            using (var input = e.Open())
            using (var output = File.Create(dst))
            {
                var buf = new byte[1 << 16]; int n;
                while ((n = input.Read(buf, 0, buf.Length)) > 0)
                {
                    // (a member that unpacks to more than it says)
                    if ((written += n) > MaxUnpacked) throw new InvalidDataException($"its files come to more than {MaxUnpacked >> 30} GB");
                    output.Write(buf, 0, n);
                    for (int i = 0; i < n; i++) crc = CrcTable[(crc ^ buf[i]) & 0xFF] ^ (crc >> 8);
                }
            }
            if ((crc ^ 0xFFFFFFFF) != e.Crc32) throw new InvalidDataException($"{e.FullName}: bad CRC-32");
        }
    }

    static readonly uint[] CrcTable = Enumerable.Range(0, 256).Select(i =>
    {
        uint c = (uint)i;
        for (int k = 0; k < 8; k++) c = (c & 1) != 0 ? 0xEDB88320u ^ (c >> 1) : c >> 1;
        return c;
    }).ToArray();

    /// <summary>The exact release a package is, from its release.txt (the tag without its 'v'); null without one.</summary>
    public static string? ReleaseName(string folder)
    {
        string tag;
        try { tag = File.ReadAllText(Path.Combine(folder, ReleaseFile)).Trim(); }
        catch (Exception e) when (e is IOException or UnauthorizedAccessException or ArgumentException) { return null; }
        var name = tag.Length > 0 && (tag[0] == 'v' || tag[0] == 'V') ? tag[1..] : tag;
        return name.Length > 0 ? name : null;
    }

    /// <summary>The exact release installed: release.txt when it is one of `version`, else `version`.</summary>
    public static string InstalledRelease(string portDir, string version)
    {
        var name = ReleaseName(portDir);
        return name != null && (name == version || name.StartsWith(version + "-")) ? name : version;
    }

    public static string BackupFolderName(string version)
    {
        var s = Regex.Replace(version, "[^0-9A-Za-z._-]", "_");
        return s.Length > 0 ? s : "unknown";
    }

    /// <summary>Whether folder holds what a release needs to start: Uncharted.exe, _internal, bin.</summary>
    public static bool IsWholeRelease(string folder) =>
        File.Exists(Path.Combine(folder, "Uncharted.exe")) && WholeRelease.Skip(1).All(n => Directory.Exists(Path.Combine(folder, n)));

    /// <summary>[(version, path)] of the releases kept in versions/, the most recently left first; only whole ones.</summary>
    public static List<(string Version, string Path)> VersionBackups(string versionsDir)
    {
        List<string> found;
        try { found = Directory.EnumerateDirectories(versionsDir).Where(p => Path.GetFileName(p) != IncomingDir && IsWholeRelease(p)).ToList(); }
        catch (Exception e) when (e is IOException or UnauthorizedAccessException) { return new(); }
        DateTime Left(string p) { try { return Directory.GetLastWriteTimeUtc(p); } catch { return DateTime.MinValue; } }
        return found.OrderByDescending(Left).Select(p => (ReleaseName(p) ?? Path.GetFileName(p), p)).ToList();
    }

    /// <summary>Deletes all but the `keep` most recent backups in versions/, and anything else in it that is no backup.</summary>
    public static void PruneBackups(string versionsDir, int? keep = null)
    {
        if (File.Exists(Path.Combine(versionsDir, JournalName))) return;   // (a stopped switch: nothing in it deleted)
        var kept = VersionBackups(versionsDir).Take(keep ?? KeepBackups).Select(b => Norm(b.Path)).ToHashSet();
        string[] entries;
        try { entries = Directory.GetFileSystemEntries(versionsDir); } catch (Exception e) when (e is IOException or UnauthorizedAccessException) { return; }
        foreach (var path in entries)
        {
            if (kept.Contains(Norm(path))) continue;
            if (Directory.Exists(path)) RemoveTree(path, true);
            else try { File.Delete(path); } catch (Exception e) when (e is IOException or UnauthorizedAccessException) { }
        }
    }

    static string Norm(string p) => Path.GetFullPath(p).TrimEnd('\\', '/').ToLowerInvariant();

    /// <summary>The player's folders (saves, game folders) that are one of roots or inside one (case and slashes aside,
    /// links followed).</summary>
    public static List<string> FoldersInside(JsonObject settings, IEnumerable<string> roots)
    {
        string Real(string p)
        {
            try
            {
                var full = Path.GetFullPath(p);
                var info = new DirectoryInfo(full);
                var target = info.Exists ? info.ResolveLinkTarget(true)?.FullName ?? full : full;
                return target.TrimEnd('\\', '/').ToLowerInvariant().Replace('/', '\\');
            }
            catch { return p.ToLowerInvariant(); }
        }
        var rs = roots.Select(Real).ToList();
        var found = new List<string>();
        foreach (var key in Tables.Strings("player_folders"))
        {
            var value = GameFiles.Str(settings, key).Trim();
            if (value.Length == 0) continue;
            var v = Real(value);
            if (rs.Any(r => v == r || v.StartsWith(r + "\\"))) found.Add(value);
        }
        return found;
    }

    public static bool FolderEmpty(string folder)
    {
        try { return !Directory.EnumerateFileSystemEntries(folder).Any(); } catch { return true; }
    }

    /// <summary>Deletes a tree, read-only files too.</summary>
    public static void RemoveTree(string folder, bool ignoreErrors = false)
    {
        try
        {
            if (!Directory.Exists(folder)) { if (!ignoreErrors && !File.Exists(folder)) return; }
            foreach (var f in Directory.EnumerateFiles(folder, "*", SearchOption.AllDirectories))
                try { var a = File.GetAttributes(f); if ((a & FileAttributes.ReadOnly) != 0) File.SetAttributes(f, a & ~FileAttributes.ReadOnly); } catch { }
            Directory.Delete(folder, true);
        }
        catch (Exception e) when (e is IOException or UnauthorizedAccessException)
        {
            if (!ignoreErrors) throw;
        }
    }

    public static long FolderSize(string folder)
    {
        long total = 0;
        try { foreach (var f in Directory.EnumerateFiles(folder, "*", SearchOption.AllDirectories)) try { total += new FileInfo(f).Length; } catch { } }
        catch { }
        return total;
    }

    /// <summary>Deletes versions/ with every release kept in it. Refused while a version change that stopped halfway
    /// has not been undone (its journal is there): versions/ then holds the only copy of the old release's files.</summary>
    public static void RemoveBackups(string versionsDir)
    {
        if (File.Exists(Path.Combine(versionsDir, JournalName))) throw new IOException(StuckText);
        if (Directory.Exists(versionsDir)) RemoveTree(versionsDir);
    }

    /// <summary>The player's line while a stopped version change is not undone.</summary>
    public const string StuckText = "A version change that stopped halfway has not been undone yet: the versions folder holds files of the version you had. Close what may hold them and try the undo again.";

    /// <summary>Whether a version change on the installation in target stopped halfway and is not undone yet.</summary>
    public static bool SwitchStuck(string target) => File.Exists(JournalPath(target));

    /// <summary>Whether a and b are on one volume (a rename between them moves nothing).</summary>
    public static bool SameDrive(string a, string b)
    {
        try
        {
            string Root(string p) => Path.GetPathRoot(Path.GetFullPath(p))!.TrimEnd('\\').ToLowerInvariant();
            if (!Directory.Exists(a) && !File.Exists(a) || !Directory.Exists(b) && !File.Exists(b)) return false;
            return Root(a) == Root(b);
        }
        catch { return false; }
    }

    /// <summary>The release in source on the installation's drive: source itself when it is there, else a copy of its
    /// program files in versions/.incoming. A failed copy is removed and thrown; the installation is not touched.</summary>
    public static string StageRelease(string source, string versionsDir)
    {
        Directory.CreateDirectory(versionsDir);
        if (!ForceStageCopy && SameDrive(source, versionsDir)) return source;
        var staged = Path.Combine(versionsDir, IncomingDir);
        RemoveTree(staged, true);
        try
        {
            Directory.CreateDirectory(staged);
            var keep = SwitchKeep;
            foreach (var entry in Directory.EnumerateFileSystemEntries(source))
            {
                var name = Path.GetFileName(entry);
                if (keep.Contains(name)) continue;
                if (Directory.Exists(entry)) CopyTree(entry, Path.Combine(staged, name));
                else CopyFile(entry, Path.Combine(staged, name));
            }
        }
        catch (Exception e) when (e is IOException or UnauthorizedAccessException)
        {
            RemoveTree(staged, true);
            throw;
        }
        return staged;
    }

    public static void CopyTree(string from, string to)
    {
        Directory.CreateDirectory(to);
        foreach (var d in Directory.EnumerateDirectories(from, "*", SearchOption.AllDirectories))
            Directory.CreateDirectory(Path.Combine(to, Path.GetRelativePath(from, d)));
        foreach (var f in Directory.EnumerateFiles(from, "*", SearchOption.AllDirectories))
        {
            var dst = Path.Combine(to, Path.GetRelativePath(from, f));
            CopyFile(f, dst);
        }
    }

    /// <summary>shutil.copy2 (a file with its time); a hook for the tests (a full disk).</summary>
    public static Action<string, string> CopyFile = (f, dst) =>
    {
        File.Copy(f, dst, true);
        try { File.SetLastWriteTimeUtc(dst, File.GetLastWriteTimeUtc(f)); } catch { }
    };
    /// <summary>os.utime of a backup (now): a hook for the tests.</summary>
    public static Action<string> TouchBackup = b => Directory.SetLastWriteTimeUtc(b, DateTime.UtcNow);
    /// <summary>prune_backups as switch_version calls it: a hook for the tests.</summary>
    public static Action<string> Prune = v => PruneBackups(v);

    /// <summary>A rename (a folder or a file), tried again for a moment while something holds it. Returns whether it moved.</summary>
    public static bool RenameRetried(string source, string destination, int tries = 5)
    {
        for (int attempt = 0; attempt < tries; attempt++)
        {
            try { Rename(source, destination); return true; }
            catch (Exception e) when (e is IOException or UnauthorizedAccessException) { if (attempt + 1 < tries) Thread.Sleep(200); }
        }
        return false;
    }

    /// <summary>os.rename: all or nothing, never a copy (a move between volumes is refused).</summary>
    public static Action<string, string> Rename = (s, d) =>
    {
        if (Directory.Exists(s))
        {
            if (!SameDrive(s, Path.GetDirectoryName(Path.GetFullPath(d))!)) throw new IOException($"{s} is on another drive than {d}");
            Directory.Move(s, d);
        }
        else
        {
            if (!File.Exists(s)) throw new FileNotFoundException("not found", s);
            if (File.Exists(d) || Directory.Exists(d)) throw new IOException($"{d} exists");
            if (!SameDrive(s, Path.GetDirectoryName(Path.GetFullPath(d))!)) throw new IOException($"{s} is on another drive than {d}");
            File.Move(s, d);
        }
    };

    /// <summary>Moves the release in target (its program files, never SWITCH_KEEP) into backup, then the release in
    /// source into target. Renames only; on a failure everything moved goes back and the error is thrown; when a move
    /// back fails too, SwitchIncompleteException says where each release's files are and nothing is deleted.</summary>
    public static void SwitchFiles(string target, string source, string backup)
    {
        // (a switch that stopped halfway and is not undone: its journal and its backup are the only record of where
        // the old release's files are; a new switch would overwrite the one and delete the other)
        if (SwitchStuck(target)) throw new IOException(StuckText);
        if (Norm(source) == Norm(backup)) throw new IOException($"{source} is the folder the installed version would be kept in");
        if (!IsWholeRelease(source))
        {
            var missing = WholeRelease.Where(n => !File.Exists(Path.Combine(source, n)) && !Directory.Exists(Path.Combine(source, n))).ToList();
            throw new IOException($"{(missing.Count > 0 ? string.Join(", ", missing) : "Uncharted.exe")} is missing from {source}");
        }
        var keep = SwitchKeep;
        // Uncharted.exe moves last: a backup a stopped switch left half made has none.
        // (new) This launcher's exe leaves second to last and comes in first: whenever a switch stops halfway (the
        // process killed, the power gone) a launcher that can repair it is in the installation (RepairInterrupted).
        static int Rank(string n, bool leavingList) => n == "Uncharted.exe" ? 2 : n == "UnchartedLauncher.exe" ? (leavingList ? 1 : -1) : 0;
        Comparer<string> Order(bool leavingList) => Comparer<string>.Create((a, b) =>
        { var c = Rank(a, leavingList).CompareTo(Rank(b, leavingList)); return c != 0 ? c : string.CompareOrdinal(a, b); });
        var incoming = Directory.EnumerateFileSystemEntries(source).Select(Path.GetFileName).Cast<string>().Where(n => !keep.Contains(n)).ToList();
        incoming.Sort(Order(false));
        var leaving = ProgramFiles.Concat(incoming).Distinct()
            .Where(n => !keep.Contains(n) && (File.Exists(Path.Combine(target, n)) || Directory.Exists(Path.Combine(target, n)))).ToList();
        leaving.Sort(Order(true));
        if (Directory.Exists(backup)) RemoveTree(backup);
        Directory.CreateDirectory(backup);
        var moved = new List<string>(); var arrived = new List<string>();
        WriteJournal(target, source, backup, leaving, incoming);
        try
        {
            foreach (var n in leaving) { Rename(Path.Combine(target, n), Path.Combine(backup, n)); moved.Add(n); }
            foreach (var n in incoming) { Rename(Path.Combine(source, n), Path.Combine(target, n)); arrived.Add(n); }
            DeleteJournal(target);
        }
        catch (Exception failure) when (failure is IOException or UnauthorizedAccessException)
        {
            // (a rollback that cannot move everything back throws SwitchIncomplete and keeps the journal: the next
            // start of this launcher tries again, RepairInterrupted)
            SwitchFilesRollback(target, source, backup, leaving, incoming, moved, arrived, failure);
            DeleteJournal(target);
            throw;
        }
        try { TouchBackup(backup); }
        catch (Exception e) { SwitchLog($"could not set the time of {backup}: {e.Message}"); }
        try { Directory.Delete(source); } catch { }
    }

    static void SwitchFilesRollback(string target, string source, string backup, List<string> leaving, List<string> incoming,
                                    List<string> moved, List<string> arrived, Exception failure)
    {
        var newStuck = Enumerable.Reverse(arrived).Where(n => !RenameRetried(Path.Combine(target, n), Path.Combine(source, n))).ToList();
        var oldStuck = Enumerable.Reverse(moved).Where(n => !RenameRetried(Path.Combine(backup, n), Path.Combine(target, n))).ToList();
        if (newStuck.Count > 0 || oldStuck.Count > 0)
        {
            Dictionary<string, List<string>> Where(params (string folder, IEnumerable<string> names)[] parts) =>
                parts.Select(p => (p.folder, list: p.names.OrderBy(x => x, StringComparer.Ordinal).ToList())).Where(p => p.list.Count > 0).ToDictionary(p => p.folder, p => p.list);
            throw new SwitchIncompleteException(failure,
                Where((target, leaving.Where(n => !oldStuck.Contains(n))), (backup, oldStuck)),
                Where((target, newStuck), (source, incoming.Where(n => !newStuck.Contains(n)))));
        }
        try { Directory.Delete(backup); } catch { }   // empty again (never a tree delete: it held the release a moment ago)
    }

    // ---- the switch journal: what a switch moves, kept until it is done, so one stopped halfway can be undone ----
    public const string JournalName = ".switch-journal.json";
    static string JournalPath(string target) => Path.Combine(target, "versions", JournalName);

    static void WriteJournal(string target, string source, string backup, List<string> leaving, List<string> incoming)
    {
        var j = new JsonObject
        {
            ["target"] = target, ["source"] = source, ["backup"] = backup,
            ["leaving"] = new JsonArray(leaving.Select(n => (JsonNode)n).ToArray()), ["incoming"] = new JsonArray(incoming.Select(n => (JsonNode)n).ToArray()),
        };
        Directory.CreateDirectory(Path.Combine(target, "versions"));
        // (on the disk before the first move: a power loss must never leave the moves without their record)
        var path = JournalPath(target); var tmp = path + ".tmp";
        using (var f = new FileStream(tmp, FileMode.Create, FileAccess.Write, FileShare.None))
        {
            f.Write(System.Text.Encoding.UTF8.GetBytes(j.ToJsonString()));
            f.Flush(true);
        }
        File.Move(tmp, path, true);
    }

    static void DeleteJournal(string target) { try { File.Delete(JournalPath(target)); } catch { } }

    /// <summary>A switch that stopped halfway (the process killed, the power gone, or files held so that not all could
    /// be moved back) is undone from its journal: what came in goes back to where it came from, what left comes back
    /// from the backup. Run at the launcher's start. Returns a line for the player, or null when there was nothing.</summary>
    public static string? RepairInterrupted(string target)
    {
        var path = JournalPath(target);
        if (!File.Exists(path)) return null;
        JsonObject j;
        try { j = (JsonObject)JsonNode.Parse(File.ReadAllText(path))!; }
        catch (Exception e)
        {
            SwitchLog($"unreadable switch journal {path}: {e.Message}");
            return $"A version change that stopped halfway could not be undone: its record ({path}) could not be read ({e.Message}). If the port does not start, download it again; your saves and settings are not in its program files.";
        }
        if (JournalProblem(target, j) is { } problem)
        {
            // (not one this launcher wrote: nothing is moved; it is kept aside for a look and no longer blocks switches)
            var aside = path + $".refused-{DateTime.Now:yyyyMMdd-HHmmss}";
            try { File.Move(path, aside, true); } catch (Exception e) when (e is IOException or UnauthorizedAccessException) { aside = path; }
            SwitchLog($"switch journal {path} refused ({problem}): nothing moved; kept as {aside}");
            return $"A record of a version change ({path}) was not used: {problem}. Nothing was moved.";
        }
        string src = (string)j["source"]!, bak = (string)j["backup"]!;
        var stuck = new List<string>();
        bool Exists(string p) => File.Exists(p) || Directory.Exists(p);
        foreach (var n in j["incoming"]!.AsArray().Select(x => (string)x!).Reverse())
        {
            var at = Path.Combine(target, n); var home = Path.Combine(src, n);
            if (!Exists(at) || Exists(home)) continue;
            Directory.CreateDirectory(src);
            if (!RenameRetried(at, home)) stuck.Add(at);
        }
        foreach (var n in j["leaving"]!.AsArray().Select(x => (string)x!).Reverse())
        {
            var at = Path.Combine(bak, n); var home = Path.Combine(target, n);
            if (!Exists(at) || Exists(home)) continue;
            if (!RenameRetried(at, home)) stuck.Add(at);
        }
        if (stuck.Count > 0)
        {
            SwitchLog("repair of a stopped switch left: " + string.Join(", ", stuck));
            return "A version change that stopped halfway could not be undone completely: " + string.Join(", ", stuck);
        }
        try { if (FolderEmpty(bak)) Directory.Delete(bak); } catch { }
        DeleteJournal(target);
        SwitchLog($"a version change that stopped halfway was undone in {target}");
        return "A version change that stopped halfway was undone: the version you had is back.";
    }

    /// <summary>Why a switch journal is not one SwitchFiles wrote for this installation (null: it is): the backup must be a
    /// folder right inside target\versions, the source a folder outside the installation or inside versions\, and every
    /// name one entry of the installation's own (one folder name, never a player's folder such as user\ or versions\).
    /// A journal from a package or a hand edit can then never move anything but the release's own files.</summary>
    static string? JournalProblem(string target, JsonObject j)
    {
        if (j["source"] is not JsonValue sv || !sv.TryGetValue<string>(out var src) || j["backup"] is not JsonValue bv || !bv.TryGetValue<string>(out var bak))
            return "no source or backup folder";
        if (j["incoming"] is not JsonArray incoming || j["leaving"] is not JsonArray leaving) return "no lists of names";
        if (!Path.IsPathFullyQualified(src) || !Path.IsPathFullyQualified(bak)) return "a folder that is no full path";
        var versions = Norm(Path.Combine(target, "versions"));
        if (!string.Equals(Path.GetDirectoryName(Norm(bak)), versions, StringComparison.OrdinalIgnoreCase))
            return $"the backup {bak} is not in {versions}";
        var source = Norm(src);
        if (source == Norm(target) || (Inside(source, Norm(target)) && !Inside(source, versions)) || source == versions)
            return $"the source {src} is the installation itself";
        var keep = SwitchKeep;
        foreach (var n in incoming.Concat(leaving))
        {
            if (n is not JsonValue nv || !nv.TryGetValue<string>(out var name)) return "a name that is no text";
            if (name.Length == 0 || name is "." or ".." || Path.GetFileName(name) != name || name.IndexOfAny(Path.GetInvalidFileNameChars()) >= 0)
                return $"\"{name}\" is not one file name";
            if (keep.Contains(name)) return $"\"{name}\" is a folder of yours, never part of a release";
        }
        return null;
    }

    static bool Inside(string path, string folder) =>
        path.StartsWith(folder.TrimEnd('\\', '/') + Path.DirectorySeparatorChar, StringComparison.OrdinalIgnoreCase);

    /// <summary>change_version's last step: a copy of this launcher in &lt;update dir&gt;/switcher (outside the
    /// installation, whose files it moves) started with --switch-version PORT SOURCE VERSION PID. The caller closes.</summary>
    public static System.Diagnostics.Process StartSwitcher(string selfExe, string updateDir, string portDir, string source, string installed, int pid)
    {
        var helper = Path.Combine(updateDir, "switcher");
        RemoveTree(helper, true);
        Directory.CreateDirectory(helper);
        var copy = Path.Combine(helper, Path.GetFileName(selfExe));
        File.Copy(selfExe, copy, true);
        return System.Diagnostics.Process.Start(new System.Diagnostics.ProcessStartInfo(copy)
        {
            ArgumentList = { "--switch-version", portDir, source, installed, pid.ToString() },
            WorkingDirectory = helper, UseShellExecute = false, CreateNoWindow = true,
        })!;
    }

    /// <summary>install_update's start: the downloaded release's own Uncharted.exe --install-update PORT PID (it copies
    /// itself over the installation once this launcher has closed).</summary>
    public static System.Diagnostics.Process StartInstall(string newDir, string portDir, int pid) =>
        System.Diagnostics.Process.Start(new System.Diagnostics.ProcessStartInfo(Path.Combine(newDir, "Uncharted.exe"))
        {
            ArgumentList = { "--install-update", portDir, pid.ToString() },
            WorkingDirectory = newDir, UseShellExecute = false, CreateNoWindow = true,
        })!;

    public static string SwitchLogPath = Path.Combine(Path.GetTempPath(), "uncharted-switch.log");
    public static void SwitchLog(string text)
    {
        try { File.AppendAllText(SwitchLogPath, $"{DateTime.Now:yyyy-MM-dd HH:mm:ss} {text}\n"); } catch { }
    }

    /// <summary>The switcher's message for SwitchIncomplete: which folder holds which release's files.</summary>
    public static string IncompleteMessage(SwitchIncompleteException f, string version, string target)
    {
        var lines = new List<string> { $"Could not change the version, and not every file could be moved back: {f.Cause.Message}", "" };
        lines.AddRange(f.Old.Select(kv => $"Files of version {version} (the one installed before), in {kv.Key}: {string.Join(", ", kv.Value)}"));
        lines.AddRange(f.New.Select(kv => $"Files of the version you were changing to, in {kv.Key}: {string.Join(", ", kv.Value)}"));
        lines.Add(""); lines.Add($"Nothing was deleted. To use version {version} again, move its files back into {target}.");
        return string.Join("\n", lines);
    }

    /// <summary>--switch-version TARGET SOURCE VERSION PID (run from a copy outside the installation): waits for the
    /// launcher to close, moves the installed release into TARGET/versions/VERSION and the one in SOURCE into TARGET,
    /// keeps the most recent backup and starts the launcher in TARGET. message: shows an error to the player;
    /// start: starts the launcher in a folder; waitPid: waits for a process to end.</summary>
    public static int SwitchVersion(string target, string source, string version, int waitPid, Action<string> message,
                                    Action<string> start, Action<int> waitPid_, Action<int>? sleep = null)
    {
        sleep ??= Thread.Sleep;
        waitPid_(waitPid);
        // (a stopped switch not undone: nothing staged (.incoming may hold its files), nothing moved)
        if (SwitchStuck(target)) { message($"Could not change the version: {StuckText}"); StartLauncher(target, start); return 1; }
        var backup = Path.Combine(target, "versions", BackupFolderName(version));
        Exception? error = null; string? staged = null;
        try { staged = StageRelease(source, Path.Combine(target, "versions")); }
        catch (Exception e) when (e is IOException or UnauthorizedAccessException) { error = e; }
        for (int attempt = 0; attempt < (staged != null ? 30 : 0); attempt++)
        {
            try
            {
                SwitchFiles(target, staged!, backup);
                error = null;
                if (Norm(staged!) != Norm(source)) RemoveTree(source, true);
                break;
            }
            catch (SwitchIncompleteException f) { message(IncompleteMessage(f, version, target)); return 1; }
            catch (UnauthorizedAccessException e) { error = e; sleep(1000); }
            catch (IOException e) when (IsInUse(e)) { error = e; sleep(1000); }
            catch (IOException e) { error = e; break; }
        }
        if (error != null)
        {
            if (staged != null && Norm(staged) != Norm(source)) RemoveTree(staged, true);
            message($"Could not change the version: {error.Message}");
            StartLauncher(target, start);
            return 1;
        }
        try { Prune(Path.Combine(target, "versions")); } catch (Exception e) { SwitchLog($"could not remove the older backups: {e.Message}"); }
        StartLauncher(target, start);
        return 0;
    }

    /// <summary>A sharing or lock violation (PermissionError in the Python: the closing launcher still holds a file).</summary>
    static bool IsInUse(IOException e) => (e.HResult & 0xFFFF) is 32 or 33 or 5;

    static void StartLauncher(string target, Action<string> start)
    {
        try { start(target); } catch (Exception e) { SwitchLog($"could not start {Path.Combine(target, "Uncharted.exe")}: {e.Message}"); }
    }
}
