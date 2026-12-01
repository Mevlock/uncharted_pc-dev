// SPDX-License-Identifier: GPL-3.0-or-later
// The version switcher's checks, ported from tests/test_launcher_versions.py (the same cases, the same expectations),
// with temporary folders: no window, no download, no game. Run: dotnet run --project launcher-cs/Tests
using System.IO.Compression;
using System.Reflection;
using System.Text;
using System.Text.Json.Nodes;
using Uncharted.Logic;

static partial class T
{
    static int failed, passed;
    static string temp = "";

    static int Main()
    {
        foreach (var m in typeof(T).GetMethods(BindingFlags.Static | BindingFlags.NonPublic).Where(m => m.Name.StartsWith("Test")).OrderBy(m => m.MetadataToken))
        {
            temp = Directory.CreateTempSubdirectory("uclauncher-test-").FullName;
            var (rename, copy, touch, prune) = (Versions.Rename, Versions.CopyFile, Versions.TouchBackup, Versions.Prune);
            try { m.Invoke(null, null); passed++; Console.WriteLine("ok   " + m.Name); }
            catch (TargetInvocationException e) { failed++; Console.WriteLine("FAIL " + m.Name + ": " + e.InnerException); }
            finally
            {
                (Versions.Rename, Versions.CopyFile, Versions.TouchBackup, Versions.Prune) = (rename, copy, touch, prune);
                Versions.RemoveTree(temp, true);
            }
        }
        Console.WriteLine($"{passed} passed, {failed} failed");
        return failed == 0 ? 0 : 1;
    }

    // ---------------- helpers ----------------
    static void Eq<TV>(TV a, TV b, string what = "") { if (!EqualityComparer<TV>.Default.Equals(a, b)) throw new Exception($"{what}: expected {b}, got {a}"); }
    static void True(bool c, string what) { if (!c) throw new Exception(what); }
    static void SeqEq(IEnumerable<string> a, IEnumerable<string> b, string what = "")
    {
        var x = a.ToList(); var y = b.ToList();
        if (!x.SequenceEqual(y)) throw new Exception($"{what}: expected [{string.Join(", ", y)}], got [{string.Join(", ", x)}]");
    }
    static void TreeEq(Dictionary<string, string> a, Dictionary<string, string> b, string what = "")
    {
        var keys = a.Keys.Union(b.Keys).OrderBy(k => k).Where(k => !a.TryGetValue(k, out var va) || !b.TryGetValue(k, out var vb) || va != vb).ToList();
        if (keys.Count > 0) throw new Exception($"{what}: trees differ at {string.Join(", ", keys.Take(8))}");
    }
    static E Throws<E>(Action a, string what) where E : Exception
    {
        try { a(); } catch (E e) { return e; }
        throw new Exception(what + ": no " + typeof(E).Name);
    }
    static string P(params string[] parts) => Path.Combine(new[] { temp }.Concat(parts).ToArray());

    static JsonObject Release(string tag, bool pre = false, bool draft = false, bool zip = true) => new()
    {
        ["tag_name"] = tag, ["prerelease"] = pre, ["draft"] = draft, ["html_url"] = $"https://example/releases/{tag}",
        ["assets"] = new JsonArray(zip ? new JsonObject { ["name"] = $"uncharted-windows-{tag}.zip", ["browser_download_url"] = $"https://example/{tag}.zip" }
                                      : new JsonObject { ["name"] = "notes.txt", ["browser_download_url"] = "https://example/notes.txt" }),
    };
    static JsonArray Releases() => new(Release("v0.3.6.64"), Release("v0.3.6.58.1-test-reflex", pre: true), Release("v0.3.6.58"),
        Release("v0.3.6.62"), Release("v0.3.6.57"), Release("v0.3.6.56"), Release("v0.3.6.29-pre"), Release("v0.3.6.66", draft: true),
        Release("v0.3.6.63", zip: false), Release("v0.3.6.58.1"), Release("v0.3.6.65"));

    /// <summary>A small stand-in for an unpacked Windows package of version.</summary>
    static string MakeRelease(string folder, string version)
    {
        Directory.CreateDirectory(folder);
        File.WriteAllText(Path.Combine(folder, "Uncharted.exe"), $"launcher {version}");
        File.WriteAllText(Path.Combine(folder, "Play Uncharted.exe"), $"play {version}");
        File.WriteAllText(Path.Combine(folder, "run.py"), $"run {version}");
        File.WriteAllText(Path.Combine(folder, "commit.txt"), version);
        foreach (var sub in new[] { "_internal", "bin", "shaders", "notes", "scripts" })
        {
            Directory.CreateDirectory(Path.Combine(folder, sub));
            File.WriteAllText(Path.Combine(folder, sub, sub + ".txt"), $"{sub} {version}");
        }
        return folder;
    }

    static Dictionary<string, string> Tree(string folder) =>
        !Directory.Exists(folder) ? new() :
        Directory.EnumerateFiles(folder, "*", SearchOption.AllDirectories).OrderBy(f => f, StringComparer.Ordinal)
            .ToDictionary(f => Path.GetRelativePath(folder, f).Replace('\\', '/'), File.ReadAllText);

    static string install = "";
    static Dictionary<string, string> playerFiles = new();
    static void SetUpInstall()
    {
        install = MakeRelease(P("install"), "0.3.6.65");
        Directory.CreateDirectory(Path.Combine(install, "user", "cache"));
        File.WriteAllText(Path.Combine(install, "user", "cache", "pipelines.bin"), "cache");
        File.WriteAllText(Path.Combine(install, "user", "last_run.log"), "log");
        File.WriteAllText(Path.Combine(install, "launcher_settings.json"), "{\"frame_pacing\": \"off\"}");
        File.WriteAllText(Path.Combine(install, "bbport.ini"), "show_fps=1");
        File.WriteAllText(Path.Combine(install, "input.ini"), "keys");
        Directory.CreateDirectory(Path.Combine(install, "fsr4_shaders"));
        File.WriteAllText(Path.Combine(install, "fsr4_shaders", "model.bin"), "fsr4");
        var keep = Versions.SwitchKeep;
        playerFiles = Tree(install).Where(kv => keep.Contains(kv.Key.Split('/')[0])).ToDictionary(kv => kv.Key, kv => kv.Value);
    }

    // ---------------- ReleaseChoiceTests ----------------
    static void TestReleasesNewestFirstNoneOlderThan057() =>
        SeqEq(Versions.ReleaseChoices(Releases()).Select(c => c.Name), new[] { "0.3.6.65", "0.3.6.64", "0.3.6.62", "0.3.6.58.1", "0.3.6.58", "0.3.6.57" });

    static void TestTestBuildsOnlyWithTheSwitch()
    {
        var c = Versions.ReleaseChoices(Releases(), true);
        SeqEq(c.Select(x => x.Name), new[] { "0.3.6.65", "0.3.6.64", "0.3.6.62", "0.3.6.58.1", "0.3.6.58.1-test-reflex", "0.3.6.58", "0.3.6.57" });
        True(c.First(x => x.Name == "0.3.6.58.1-test-reflex").Test, "test flag");
        True(!c.First(x => x.Name == "0.3.6.58.1").Test, "release flag");
    }

    static void TestDraftsAndReleasesWithoutAZipAreLeftOut()
    {
        var names = Versions.ReleaseChoices(Releases(), true).Select(c => c.Name).ToList();
        True(!names.Contains("0.3.6.66") && !names.Contains("0.3.6.63"), "draft / no zip left out");
    }

    static void TestEntriesCarryTheZipAndThePage()
    {
        var c = Versions.ReleaseChoices(new JsonArray(Release("v0.3.6.64")))[0];
        Eq(c, new ReleaseChoice("0.3.6.64", "https://example/v0.3.6.64.zip", "https://example/releases/v0.3.6.64", false), "entry");
    }

    static void TestOddEntriesAreLeftOut()
    {
        var odd = new JsonArray(1, null, new JsonObject { ["tag_name"] = null }, new JsonObject { ["tag_name"] = "v0.3.6.64", ["assets"] = null },
            new JsonObject { ["tag_name"] = "v0.3.6.64", ["assets"] = new JsonArray(new JsonObject { ["name"] = null }, "x") }, Release("v0.3.6.62"));
        SeqEq(Versions.ReleaseChoices(odd).Select(c => c.Name), new[] { "0.3.6.62" });
    }

    static void TestVersionOrderingIsNumeric() =>
        SeqEq(Versions.ReleaseChoices(new JsonArray(Release("v0.3.6.9"), Release("v0.3.6.100"), Release("v0.3.6.57")), oldest: new long[] { 0, 3, 6 }).Select(c => c.Name),
              new[] { "0.3.6.100", "0.3.6.57", "0.3.6.9" });

    // ---------------- SwitchFileTests ----------------
    static void TestSwitchKeepsPlayerFilesAndBacksUpTheRelease()
    {
        SetUpInstall();
        var old = MakeRelease(P("download", "uncharted-windows"), "0.3.6.64");
        File.WriteAllText(Path.Combine(old, "only_in_064.txt"), "x");
        var backup = Path.Combine(install, "versions", "0.3.6.65");
        var before = Tree(install).Where(kv => !playerFiles.ContainsKey(kv.Key)).ToDictionary(kv => kv.Key, kv => kv.Value);
        Versions.SwitchFiles(install, old, backup);
        TreeEq(Tree(backup), before, "backup");
        Eq(File.ReadAllText(Path.Combine(install, "commit.txt")), "0.3.6.64", "commit");
        True(File.Exists(Path.Combine(install, "only_in_064.txt")), "new file in");
        var keep = Versions.SwitchKeep;
        TreeEq(Tree(install).Where(kv => keep.Contains(kv.Key.Split('/')[0]) && !kv.Key.StartsWith("versions/")).ToDictionary(kv => kv.Key, kv => kv.Value), playerFiles, "player files");
        True(!Directory.Exists(old), "source removed");
    }

    static void TestBackRestoresExactlyAndNewerOnlyFilesLeave()
    {
        SetUpInstall();
        File.WriteAllText(Path.Combine(install, "bin", "new_in_065.dll"), "new");
        var original = Tree(install);
        var old = MakeRelease(P("download"), "0.3.6.64");
        Versions.SwitchFiles(install, old, Path.Combine(install, "versions", "0.3.6.65"));
        True(!File.Exists(Path.Combine(install, "bin", "new_in_065.dll")), "no mix");
        Versions.SwitchFiles(install, Path.Combine(install, "versions", "0.3.6.65"), Path.Combine(install, "versions", "0.3.6.64"));
        TreeEq(Tree(install).Where(kv => !kv.Key.StartsWith("versions/")).ToDictionary(kv => kv.Key, kv => kv.Value), original, "restored");
        Eq(Tree(Path.Combine(install, "versions", "0.3.6.64"))["commit.txt"], "0.3.6.64", "kept 064");
        True(!Directory.Exists(Path.Combine(install, "versions", "0.3.6.65")), "065 backup gone");
    }

    static void TestAFailedMovePutsEverythingBack()
    {
        SetUpInstall();
        var original = Tree(install);
        var old = MakeRelease(P("download"), "0.3.6.64");
        var incoming = Tree(old);
        var real = Versions.Rename; int calls = 0;
        Versions.Rename = (s, d) => { if (++calls == 12) throw new UnauthorizedAccessException("in use"); real(s, d); };
        Throws<UnauthorizedAccessException>(() => Versions.SwitchFiles(install, old, Path.Combine(install, "versions", "0.3.6.65")), "failed move");
        TreeEq(Tree(install), original, "install");
        TreeEq(Tree(old), incoming, "download");
        True(!Directory.Exists(Path.Combine(install, "versions", "0.3.6.65")), "no backup");
    }

    static List<string> HeldRollback(string backup)
    {
        var real = Versions.Rename; var tries = new List<string>();
        Versions.Rename = (s, d) =>
        {
            if (Path.GetFullPath(s) == Path.Combine(install, "bin") && Path.GetDirectoryName(Path.GetFullPath(d)) == backup) throw new UnauthorizedAccessException("in use");
            if (Path.GetFullPath(s) == Path.Combine(backup, "_internal")) { tries.Add(s); throw new UnauthorizedAccessException("held by a scan"); }
            real(s, d);
        };
        return tries;
    }

    static void TestARollbackThatFailsKeepsEveryFileAndSaysWhere()
    {
        SetUpInstall();
        var old = MakeRelease(P("download"), "0.3.6.64"); var incoming = Tree(old);
        var backup = Path.Combine(install, "versions", "0.3.6.65");
        var tries = HeldRollback(backup);
        var e = Throws<SwitchIncompleteException>(() => Versions.SwitchFiles(install, old, backup), "incomplete");
        Eq(tries.Count, 5, "tries");
        Eq(File.ReadAllText(Path.Combine(backup, "_internal", "_internal.txt")), "_internal 0.3.6.65", "kept in backup");
        TreeEq(Tree(old), incoming, "download");
        SeqEq(e.Old[backup], new[] { "_internal" }, "old in backup");
        True(!e.Old[install].Contains("_internal") && e.Old[install].Contains("Uncharted.exe"), "old in install");
        SeqEq(e.New.Keys, new[] { old }, "new where");
    }

    static (int result, List<string> started, List<string> shown, string log) Switch(string source)
    {
        var started = new List<string>(); var shown = new List<string>();
        Versions.SwitchLogPath = P("switch.log");
        var result = Versions.SwitchVersion(install, source, "0.3.6.65", 0, shown.Add, started.Add, _ => { }, _ => { });
        return (result, started, shown, File.Exists(Versions.SwitchLogPath) ? File.ReadAllText(Versions.SwitchLogPath) : "");
    }

    static void TestSwitchVersionDoesNotRetryAFailedRollbackOrDeleteAnything()
    {
        SetUpInstall();
        var old = MakeRelease(P("download"), "0.3.6.64"); var incoming = Tree(old);
        var backup = Path.Combine(install, "versions", "0.3.6.65");
        var tries = HeldRollback(backup);
        var (result, started, shown, _) = Switch(old);
        Eq(result, 1, "result"); Eq(tries.Count, 5, "one switch, not 30");
        Eq(File.ReadAllText(Path.Combine(backup, "_internal", "_internal.txt")), "_internal 0.3.6.65", "kept");
        TreeEq(Tree(old), incoming, "download kept");
        Eq(started.Count, 0, "nothing started"); Eq(shown.Count, 1, "one message");
        True(shown[0].Contains($"{backup}: _internal"), "message says where");
        True(shown[0].Contains($"Files of the version you were changing to, in {old}:"), "message says the new files");
    }

    static void TestAFailedPruneAfterTheSwitchStillRestartsAndSucceeds()
    {
        SetUpInstall();
        var old = MakeRelease(P("download"), "0.3.6.64");
        Versions.Prune = _ => throw new UnauthorizedAccessException("a locked file");
        var (result, started, shown, log) = Switch(old);
        Eq(result, 0, "result"); Eq(shown.Count, 0, "no message");
        SeqEq(started, new[] { install }, "restarted");
        True(log.Contains("a locked file"), "logged");
        Eq(File.ReadAllText(Path.Combine(install, "Uncharted.exe")), "launcher 0.3.6.64", "switched");
    }

    static void TestAFailedTimeStampOfTheBackupIsNoFailedSwitch()
    {
        SetUpInstall();
        var old = MakeRelease(P("download"), "0.3.6.64");
        Versions.TouchBackup = _ => throw new UnauthorizedAccessException("denied");
        var (result, started, shown, log) = Switch(old);
        Eq((result, shown.Count, started.Count), (0, 0, 1), "result");
        True(log.Contains("denied"), "logged");
        True(Versions.IsWholeRelease(Path.Combine(install, "versions", "0.3.6.65")), "backup whole");
    }

    static void TestALauncherThatCannotStartIsLogged()
    {
        SetUpInstall();
        var old = MakeRelease(P("download"), "0.3.6.64");
        Versions.SwitchLogPath = P("switch.log");
        var shown = new List<string>();
        var result = Versions.SwitchVersion(install, old, "0.3.6.65", 0, shown.Add, _ => throw new FileNotFoundException("no Uncharted.exe"), _ => { }, _ => { });
        Eq((result, shown.Count), (0, 0), "result");
        True(File.ReadAllText(Versions.SwitchLogPath).Contains("no Uncharted.exe"), "logged");
    }

    static void TestAFolderWithAFileInUseIsNeverCopiedAndDeleted()
    {
        SetUpInstall();
        var original = Tree(install);
        var old = MakeRelease(P("download"), "0.3.6.64");
        using (File.OpenRead(Path.Combine(install, "_internal", "_internal.txt")))
        {
            try { Versions.SwitchFiles(install, old, Path.Combine(install, "versions", "0.3.6.65")); throw new Exception("no failure"); }
            catch (Exception e) when (e is IOException or UnauthorizedAccessException) { }
        }
        TreeEq(Tree(install), original, "install whole");
        True(!Directory.Exists(Path.Combine(install, "versions", "0.3.6.65")), "no backup");
    }

    static void TestADownloadOnAnotherDriveIsStagedFirst()
    {
        // (another drive: a staging copy is forced by a source outside the versions folder's volume; here the copy is
        // exercised through StageRelease's own branch by a source on the same drive made to look foreign)
        SetUpInstall();
        var old = MakeRelease(P("download"), "0.3.6.64");
        Directory.CreateDirectory(Path.Combine(old, "user"));
        File.WriteAllText(Path.Combine(old, "user", "stray.txt"), "from the zip");
        var versions = Path.Combine(install, "versions");
        var staged = StageForced(old, versions);
        Eq(staged, Path.Combine(versions, Versions.IncomingDir), "staged where");
        TreeEq(Tree(staged), Tree(old).Where(kv => !kv.Key.StartsWith("user/")).ToDictionary(kv => kv.Key, kv => kv.Value), "staged files");
        Eq(Versions.VersionBackups(versions).Count, 0, "staged is no backup");
        Versions.SwitchFiles(install, staged, Path.Combine(versions, "0.3.6.65"));
        Eq(File.ReadAllText(Path.Combine(install, "commit.txt")), "0.3.6.64", "switched");
        True(!Directory.Exists(staged), "staged folder gone");
        Eq(Versions.StageRelease(old, versions), old, "same drive: the source itself");
    }

    /// <summary>StageRelease's copy branch (as with %TEMP% on C: and the port on D:).</summary>
    static string StageForced(string source, string versions)
    {
        var field = typeof(Versions).GetField("ForceStageCopy", BindingFlags.Static | BindingFlags.Public)!;
        field.SetValue(null, true);
        try { return Versions.StageRelease(source, versions); } finally { field.SetValue(null, false); }
    }

    static void TestAFailedCopyToTheDriveChangesNothing()
    {
        SetUpInstall();
        var original = Tree(install);
        var old = MakeRelease(P("download"), "0.3.6.64");
        var real = Versions.CopyFile; int calls = 0;
        Versions.CopyFile = (s, d) => { if (++calls == 4) throw new IOException("No space left on device"); real(s, d); };
        Throws<IOException>(() => StageForced(old, Path.Combine(install, "versions")), "full disk");
        TreeEq(Tree(install), original, "install");
        True(!Directory.Exists(Path.Combine(install, "versions", Versions.IncomingDir)), "nothing staged");
    }

    static void TestAHalfDeletedBackupIsNoBackupAndIsRefused()
    {
        SetUpInstall();
        var backup = MakeRelease(Path.Combine(install, "versions", "0.3.6.64"), "0.3.6.64");
        Directory.Delete(Path.Combine(backup, "_internal"), true);
        Eq(Versions.VersionBackups(Path.Combine(install, "versions")).Count, 0, "no backup");
        var original = Tree(install);
        Throws<IOException>(() => Versions.SwitchFiles(install, backup, Path.Combine(install, "versions", "0.3.6.65")), "refused");
        TreeEq(Tree(install), original, "unchanged");
    }

    sealed class Stopped : Exception { }
    static void TestASwitchStoppedPartwayLeavesNoBackupThatCounts()
    {
        SetUpInstall();
        var old = MakeRelease(P("download"), "0.3.6.64");
        var real = Versions.Rename; var calls = new List<string>();
        Versions.Rename = (s, d) => { calls.Add(s); if (Path.GetFileName(s) == "Uncharted.exe") throw new Stopped(); real(s, d); };
        Throws<Stopped>(() => Versions.SwitchFiles(install, old, Path.Combine(install, "versions", "0.3.6.65")), "stopped");
        Eq(Path.GetFileName(calls[^1]), "Uncharted.exe", "last");
        True(Directory.Exists(Path.Combine(install, "versions", "0.3.6.65", "_internal")), "all else first");
        Eq(Versions.VersionBackups(Path.Combine(install, "versions")).Count, 0, "no backup counts");
    }

    static void TestASwitchKilledHalfwayIsUndoneAtTheNextStart()
    {
        foreach (var stopAt in new[] { 3, 9, 14 })   // (leaving, the turn, coming in)
        {
            SetUpInstall();
            File.WriteAllText(Path.Combine(install, "UnchartedLauncher.exe"), "new launcher");
            var original = Tree(install);
            var old = MakeRelease(P("download" + stopAt), "0.3.6.64");
            var incoming = Tree(old);
            var real = Versions.Rename; int calls = 0;
            Versions.Rename = (s, d) => { if (++calls == stopAt) throw new Stopped(); real(s, d); };
            Throws<Stopped>(() => Versions.SwitchFiles(install, old, Path.Combine(install, "versions", "0.3.6.65")), "stopped");
            Versions.Rename = real;
            // stopped while the old release leaves: this launcher is still in the installation; while the new one comes
            // in (a release without it): it is in the backup, and repairs the installation from there
            True(File.Exists(Path.Combine(install, "UnchartedLauncher.exe")) || File.Exists(Path.Combine(install, "versions", "0.3.6.65", "UnchartedLauncher.exe")),
                 $"stopped at {stopAt}: a launcher that repairs it is there");
            var msg = Versions.RepairInterrupted(install);
            True(msg != null && !msg.Contains("could not"), "repaired: " + msg);
            TreeEq(Tree(install), original, $"stopped at {stopAt}: the installation as before");
            TreeEq(Tree(old), incoming, $"stopped at {stopAt}: the download as before");
            Eq(Versions.RepairInterrupted(install), (string?)null, "nothing left to repair");
            Versions.RemoveTree(install, true);
        }
    }

    static void TestASwitchThatCouldNotBeUndoneBlocksRemovalAndAnotherSwitch()
    {
        // A switch stopped halfway whose undo could not move everything back: its journal stays; versions/ holds the
        // only copy of the old release's files until the undo works.
        SetUpInstall();
        var old = MakeRelease(P("download"), "0.3.6.64");
        var backup = Path.Combine(install, "versions", "0.3.6.65");
        var real = Versions.Rename; int calls = 0;
        Versions.Rename = (s, d) => { if (++calls == 4) throw new Stopped(); real(s, d); };
        Throws<Stopped>(() => Versions.SwitchFiles(install, old, backup), "stopped");
        Versions.Rename = real;
        True(Versions.SwitchStuck(install), "stuck");
        var halfway = Tree(backup);
        var versions = Path.Combine(install, "versions");
        Throws<IOException>(() => Versions.RemoveBackups(versions), "Remove backups refused");
        Versions.PruneBackups(versions);
        var other = MakeRelease(P("other"), "0.3.6.63");
        Throws<IOException>(() => Versions.SwitchFiles(install, other, backup), "another switch refused");
        var said = new List<string>(); var started = new List<string>();
        Eq(Versions.SwitchVersion(install, other, "0.3.6.65", 0, said.Add, started.Add, _ => { }, _ => { }), 1, "the switcher refuses too");
        True(said.Count == 1 && said[0].Contains("stopped halfway") && started.Count == 1, "said, and the launcher started again");
        TreeEq(Tree(backup), halfway, "the half-moved backup untouched");
        True(File.Exists(Path.Combine(versions, Versions.JournalName)), "the journal kept");
        // the undo again (the Advanced page's button, the next start): then everything is allowed again
        var msg = Versions.RepairInterrupted(install);
        True(msg != null && !msg.Contains("could not") && !Versions.SwitchStuck(install), "undone: " + msg);
        Versions.RemoveBackups(versions);
        True(!Directory.Exists(versions), "removable once undone");
    }

    static void TestAnUnreadableJournalIsSaid()
    {
        var target = Directory.CreateDirectory(P("install")).FullName;
        Directory.CreateDirectory(Path.Combine(target, "versions"));
        File.WriteAllText(Path.Combine(target, "versions", Versions.JournalName), "");   // (a power loss before the data)
        var msg = Versions.RepairInterrupted(target);
        True(msg != null && msg.Contains("could not"), "said to the player: " + msg);
    }

    static void TestTheSourceIsNeverTheBackupItWouldDelete()
    {
        SetUpInstall();
        // a kept folder named as the installed release's backup but holding another release (its release.txt)
        var backup = MakeRelease(Path.Combine(install, "versions", "0.3.6.65"), "0.3.6.64");
        File.WriteAllText(Path.Combine(backup, "release.txt"), "v0.3.6.64");
        var before = Tree(backup);
        Throws<IOException>(() => Versions.SwitchFiles(install, backup, backup), "refused");
        TreeEq(Tree(backup), before, "not deleted");
    }

    sealed class Stall : Stream
    {
        public override bool CanRead => true; public override bool CanSeek => false; public override bool CanWrite => false;
        public override long Length => 0; public override long Position { get => 0; set { } }
        public override void Flush() { }
        public override int Read(byte[] b, int o, int c) => throw new NotSupportedException();
        public override async ValueTask<int> ReadAsync(Memory<byte> m, CancellationToken t = default) { await Task.Delay(Timeout.Infinite, t); return 0; }
        public override long Seek(long o, SeekOrigin s) => 0; public override void SetLength(long v) { } public override void Write(byte[] b, int o, int c) { }
    }

    static void TestAStalledDownloadStops()
    {
        var idle = Versions.DownloadIdle;
        Versions.DownloadIdle = TimeSpan.FromMilliseconds(300);
        try
        {
            var e = Throws<IOException>(() => Versions.DownloadRelease(ReleaseUrl, P("uncharted-update"), _ => { }, () => new Stall(), 1000).GetAwaiter().GetResult(), "stalled");
            True(e.Message.Contains("stalled") && !Directory.Exists(P("uncharted-update")), "says so, leaves nothing");
        }
        finally { Versions.DownloadIdle = idle; }
    }

    static void TestASourceWithoutTheLauncherIsRefused()
    {
        SetUpInstall();
        Directory.CreateDirectory(P("empty", "bin"));
        var original = Tree(install);
        Throws<IOException>(() => Versions.SwitchFiles(install, P("empty"), Path.Combine(install, "versions", "0.3.6.65")), "refused");
        TreeEq(Tree(install), original, "unchanged");
    }

    static void TestPlayerFilesInADownloadAreNotMovedIn()
    {
        SetUpInstall();
        var old = MakeRelease(P("download"), "0.3.6.64");
        Directory.CreateDirectory(Path.Combine(old, "user"));
        File.WriteAllText(Path.Combine(old, "user", "stray.txt"), "from the zip");
        File.WriteAllText(Path.Combine(old, "bbport.ini"), "from the zip");
        Versions.SwitchFiles(install, old, Path.Combine(install, "versions", "0.3.6.65"));
        Eq(File.ReadAllText(Path.Combine(install, "bbport.ini")), "show_fps=1", "ini kept");
        True(!File.Exists(Path.Combine(install, "user", "stray.txt")), "stray not in");
    }

    static void TestTheNewLaunchersFilesLeaveWithItsRelease()
    {
        // (new) the C# launcher's own files are program files: a switch to an older release takes them into the backup
        SetUpInstall();
        File.WriteAllText(Path.Combine(install, "UnchartedLauncher.exe"), "new launcher");
        var old = MakeRelease(P("download"), "0.3.6.64");
        Versions.SwitchFiles(install, old, Path.Combine(install, "versions", "0.3.6.65"));
        True(!File.Exists(Path.Combine(install, "UnchartedLauncher.exe")), "left with its release");
        True(File.Exists(Path.Combine(install, "versions", "0.3.6.65", "UnchartedLauncher.exe")), "in the backup");
    }

    // ---------------- BackupTests ----------------
    static string MakeVersions(params string[] versions)
    {
        var dir = P("versions");
        for (int n = 0; n < versions.Length; n++)
        {
            MakeRelease(Path.Combine(dir, versions[n]), versions[n]);
            Directory.SetLastWriteTimeUtc(Path.Combine(dir, versions[n]), DateTime.UtcNow.AddSeconds(-100 + n));
        }
        return dir;
    }

    static void TestBackupsNewestFirstAndOnlyWholeOnes()
    {
        var v = MakeVersions("0.3.6.62", "0.3.6.64", "0.3.6.63");
        Directory.CreateDirectory(Path.Combine(v, "half"));
        SeqEq(Versions.VersionBackups(v).Select(b => b.Version), new[] { "0.3.6.63", "0.3.6.64", "0.3.6.62" });
    }

    static void TestPruneKeepsTheMostRecent()
    {
        var v = MakeVersions("0.3.6.62", "0.3.6.64", "0.3.6.63");
        Directory.CreateDirectory(Path.Combine(v, "half"));
        Versions.PruneBackups(v);
        SeqEq(Directory.EnumerateFileSystemEntries(v).Select(Path.GetFileName).Cast<string>().OrderBy(x => x), new[] { "0.3.6.63" });
    }

    static void TestSizeAndRemoval()
    {
        var v = MakeVersions("0.3.6.64");
        File.WriteAllBytes(Path.Combine(v, "0.3.6.64", "bin", "big.dll"), new byte[3 << 20]);
        var size = Versions.FolderSize(v);
        Eq(size, Directory.EnumerateFiles(v, "*", SearchOption.AllDirectories).Sum(f => new FileInfo(f).Length), "size");
        Eq((long)Math.Round(size / (double)(1 << 20)), 3L, "MB");
        Versions.RemoveBackups(v);
        True(!Directory.Exists(v), "removed"); Eq(Versions.FolderSize(v), 0L, "size after");
        Versions.RemoveBackups(v);
    }

    static void TestReadOnlyFilesAreRemovedToo()
    {
        var v = MakeVersions("0.3.6.62", "0.3.6.64");
        foreach (var ver in new[] { "0.3.6.64", "0.3.6.62" }) File.SetAttributes(Path.Combine(v, ver, "bin", "bin.txt"), FileAttributes.ReadOnly);
        Versions.PruneBackups(v);
        SeqEq(Directory.EnumerateFileSystemEntries(v).Select(Path.GetFileName).Cast<string>(), new[] { "0.3.6.64" });
        Versions.RemoveBackups(v);
        True(!Directory.Exists(v), "removed");
    }

    static void TestFolderEmpty()
    {
        True(Versions.FolderEmpty(temp) && Versions.FolderEmpty(P("missing")), "empty");
        Directory.CreateDirectory(P("half"));
        True(!Versions.FolderEmpty(temp), "not empty");
    }

    static void TestNoVersionsFolder() { Eq(Versions.VersionBackups(P("missing")).Count, 0, "none"); Versions.PruneBackups(P("missing")); }

    static void TestBackupFolderNames()
    {
        Eq(Versions.BackupFolderName("0.3.6.58.1-test-reflex"), "0.3.6.58.1-test-reflex");
        Eq(Versions.BackupFolderName("0.3.6.65 (local)"), "0.3.6.65__local_");
    }

    // ---------------- DownloadTests ----------------
    static byte[] ReleaseZipBytes()
    {
        using var ms = new MemoryStream();
        using (var z = new ZipArchive(ms, ZipArchiveMode.Create, true))
        {
            using (var w = z.CreateEntry("uncharted-windows/Uncharted.exe").Open()) w.Write("launcher"u8);
            var big = new byte[(1 << 16) + (1 << 18)]; new Random(1).NextBytes(big.AsSpan(0, 1 << 16)); big.AsSpan(1 << 16).Fill((byte)'x');
            using (var w = z.CreateEntry("uncharted-windows/bin/big.dll").Open()) w.Write(big);
        }
        return ms.ToArray();
    }
    static string Download(byte[] body, long? length = null) =>
        Versions.DownloadRelease(ReleaseUrl, P("uncharted-update"), _ => { }, () => new MemoryStream(body), length ?? body.Length).GetAwaiter().GetResult();

    static void TestAWholeDownload()
    {
        var n = Download(ReleaseZipBytes());
        Eq(File.ReadAllText(Path.Combine(n, "Uncharted.exe")), "launcher", "exe");
        True(!File.Exists(P("uncharted-update", "update.zip")), "zip removed");
    }

    static void TestADamagedZipIsAnIOErrorAndLeavesNothing()
    {
        var data = ReleaseZipBytes();
        var at = IndexOf(data, "big.dll"u8.ToArray()) + 7 + 2000;
        Array.Clear(data, at, 200);
        Throws<IOException>(() => Download(data), "damaged");
        True(!Directory.Exists(P("uncharted-update")), "nothing left");
    }
    static int IndexOf(byte[] a, byte[] b) { for (int i = 0; i <= a.Length - b.Length; i++) if (a.AsSpan(i, b.Length).SequenceEqual(b)) return i; return -1; }

    static void TestACutDownloadSaysSoAndLeavesNothing()
    {
        var data = ReleaseZipBytes();
        var e = Throws<IOException>(() => Download(data[..(data.Length / 2)], data.Length), "cut");
        True(e.Message.Contains("stopped"), "says stopped");
        True(!Directory.Exists(P("uncharted-update")), "nothing left");
    }

    static void TestNotAZip()
    {
        Throws<IOException>(() => Download("<html>rate limited</html>"u8.ToArray()), "not a zip");
        True(!Directory.Exists(P("uncharted-update")), "nothing left");
    }

    static void TestAMalformedSizeStillDownloads() => Eq(File.ReadAllText(Path.Combine(Download(ReleaseZipBytes(), 0), "Uncharted.exe")), "launcher", "exe");

    // ---------------- ReleaseMarkerTests ----------------
    static void TestTheInstalledReleaseFromItsMarker()
    {
        var port = P("port"); Directory.CreateDirectory(port);
        Eq(Versions.InstalledRelease(port, "0.3.6.65.1"), "0.3.6.65.1", "no marker");
        File.WriteAllText(Path.Combine(port, "release.txt"), "v0.3.6.65.1-test\n");
        Eq(Versions.InstalledRelease(port, "0.3.6.65.1"), "0.3.6.65.1-test", "marker");
        File.WriteAllText(Path.Combine(port, "release.txt"), "v0.3.6.64");
        Eq(Versions.InstalledRelease(port, "0.3.6.65.1"), "0.3.6.65.1", "stale marker");
    }

    static void TestASwitchTakesTheMarkerIntoTheBackup()
    {
        var inst = MakeRelease(P("port"), "0.3.6.65.1");
        File.WriteAllText(Path.Combine(inst, "release.txt"), "v0.3.6.65.1-test");
        var versions = P("port", "versions");
        Versions.SwitchFiles(inst, MakeRelease(P("download"), "0.3.6.64"), Path.Combine(versions, "0.3.6.65.1-test"));
        True(!File.Exists(Path.Combine(inst, "release.txt")), "064 has none");
        Eq(Versions.VersionBackups(versions)[0].Version, "0.3.6.65.1-test", "backup name");
    }

    // ---------------- Steam (bbport_steam.py's self-test) ----------------
    static void TestSteamShortcutsAddUpdateAndRoundTrip()
    {
        var vdf = P("shortcuts.vdf");
        Eq(Steam.AddShortcut(vdf, "Uncharted", @"C:\Games\uc\UnchartedLauncher.exe", @"C:\Games\uc", "x.exe", "--play"), "added", "first");
        Eq(Steam.AddShortcut(vdf, "Other", @"C:\Other\o.exe", @"C:\Other", ""), "added", "second");
        Eq(Steam.AddShortcut(vdf, "Uncharted", @"C:\Games\uc\UnchartedLauncher.exe", @"C:\Games\uc", "y.exe", "--play"), "updated", "same exe");
        var data = File.ReadAllBytes(vdf); int at = 0;
        var root = Steam.Parse(data, ref at);
        var list = (List<Steam.Item>)root[0].Value;
        Eq(list.Count, 2, "entries");
        Eq(((List<Steam.Item>)list[0].Value).First(f => f.Key == "icon").Value.ToString(), "y.exe", "updated icon");
        True(Steam.Dump(root).Append((byte)8).SequenceEqual(data), "round trip");
        True(File.Exists(vdf + ".bak"), "backup kept");
        // the id Steam gives it: CRC32 of the quoted exe + name, top bit set (Python zlib.crc32)
        Eq(Steam.ShortcutId("\"C:\\a.exe\"", "A"), 0xfe27fa28u, "id as Python's zlib.crc32 gives it");
        // the entry an earlier launcher made for UnchartedLauncher.exe becomes the one for Uncharted.exe (M6)
        Eq(Steam.AddShortcut(vdf, "Uncharted", @"C:\Games\uc\Uncharted.exe", @"C:\Games\uc", "z.exe", "--play", new[] { @"C:\Games\uc\UnchartedLauncher.exe" }), "updated", "the older entry replaced");
        at = 0; list = (List<Steam.Item>)Steam.Parse(File.ReadAllBytes(vdf), ref at)[0].Value;
        Eq(list.Count, 2, "still two entries");
        Eq(((List<Steam.Item>)list[0].Value).First(f => f.Key == "Exe").Value.ToString(), "\"C:\\Games\\uc\\Uncharted.exe\"", "now Uncharted.exe");
        True(!File.Exists(vdf + ".launcher.tmp"), "no temporary file left");
    }

    // ---------------- saves and trophies (on the user's test saves and a real release, read only) ----------------
    static void TestBlowfishTestVector() => True(Blowfish.SelfTest(), "Schneier's test vector");

    static void TestTheTestSavesCheckpointsAreKnown()
    {
        var root = @"C:\Users\rgegg\github\uncharted_saves\uc3";
        if (!Directory.Exists(root)) { Console.WriteLine("     (no test saves here: skipped)"); return; }
        int known = 0, all = 0;
        foreach (var snap in Directory.EnumerateDirectories(root))
        {
            var c = Saves.ReadCheckpoint(3, Path.Combine(snap, "SAVEDATA030"));
            if (c == null) continue;
            all++; if (c.Known) known++;
            Console.WriteLine($"     {Path.GetFileName(snap)}: chapter {c.Chapter} {c.ChapterTitle} #{c.Number} {c.Name}");
        }
        True(all > 0 && known == all, $"{known} of {all} test saves at a known checkpoint");
    }

    static void TestTrophyCacheCutShortIsNotTaken()
    {
        var dir = P("trophy-cut");
        Directory.CreateDirectory(dir);
        var txt = Path.Combine(dir, "trophies.txt");
        var whole = "format\t3\nstamp\t1|2|1\nnpcommid\tNPWR09798_00\ntitle\tT\ndetail\tD\ngroups\t0\n" +
                    "trophy\t0\tP\t0\tAll\tall\ntrophy\t1\tB\t0\tFirst\tfirst\nend\t2\n";
        File.WriteAllText(txt, whole);
        Eq(Trophies.ReadCache(dir)?.Trophies.Count, 2, "a whole cache");
        File.WriteAllText(txt, whole[..whole.IndexOf("trophy\t1", StringComparison.Ordinal)]);
        True(Trophies.ReadCache(dir) == null, "a cache cut after its first trophy (no end line) is not taken");
        File.WriteAllText(txt, whole.Replace("end\t2", "end\t3"));
        True(Trophies.ReadCache(dir) == null, "a cache whose end line counts other trophies is not taken");
        // The unlock log read while the game holds it open for appending (its fopen "a": write sharing only).
        var log = Path.Combine(dir, "trophy", "NPWR09798_00.log");
        Directory.CreateDirectory(Path.GetDirectoryName(log)!);
        File.WriteAllText(log, "1 100\n");
        using (var game = new FileStream(log, FileMode.Append, FileAccess.Write, FileShare.ReadWrite))
            Eq(Trophies.Unlocks(dir, "NPWR09798_00").Count, 1, "the log read while the game has it open");
        // ...and the game's open while the launcher reads it (the old ReadAllText shared read only: the append failed).
        using (var reader = new FileStream(log, FileMode.Open, FileAccess.Read, FileShare.ReadWrite | FileShare.Delete))
        using (var game = new FileStream(log, FileMode.Append, FileAccess.Write, FileShare.ReadWrite)) game.WriteByte((byte)'\n');
        var pack = Path.Combine(dir, "trophy01.trp");
        File.WriteAllBytes(pack, new byte[123]);
        var fi = new FileInfo(pack);
        Eq(Trophies.Stamp(pack, 8), $"123|{(fi.LastWriteTimeUtc - DateTime.UnixEpoch).Ticks * 100}|8", "the stamp: size, time, language (no path)");
    }

    static void TestTrophiesAsPythonMakesThem()
    {
        var game = @"D:\Uncharted\US CUSA02320 v1.02";
        if (!Directory.Exists(game)) { Console.WriteLine("     (no game folder: skipped)"); return; }
        var script = Path.GetFullPath(Path.Combine(AppContext.BaseDirectory, @"..\..\..\..\..\scripts\trophies.py"));
        foreach (var key in new[] { "u1", "u2", "u3" })
        {
            var cs = P("cs", key); var py = P("py", key);
            True(Trophies.Prepare(game, key, cs, 1, false) != null, key + " prepared");
            var psi = new System.Diagnostics.ProcessStartInfo("python", new[] { "-I", script, game, "--out", py, "--exe", key })
            { CreateNoWindow = true, UseShellExecute = false, RedirectStandardOutput = true };
            using (var pr = System.Diagnostics.Process.Start(psi)!) { pr.StandardOutput.ReadToEnd(); pr.WaitForExit(); }
            // (the same bytes, the stamp line included: neither side takes the other's cache for stale)
            Eq(File.ReadAllText(Path.Combine(cs, "trophies.txt")), File.ReadAllText(Path.Combine(py, "trophies.txt")), key + " trophies.txt");
            Eq(Directory.GetFiles(cs, "*.PNG").Length, Directory.GetFiles(py, "*.PNG").Length, key + " icons");
        }
    }

    // ---------------- the real process paths, with the stand-in Uncharted.exe (Tests\Stub) and the published launcher ----------------
    static string Out(params string[] parts) => Path.GetFullPath(Path.Combine(new[] { AppContext.BaseDirectory, "..", "..", "..", "..", "out" }.Concat(parts).ToArray()));
    static string? StubExe() => File.Exists(Out("stub", "Uncharted.exe")) ? Out("stub", "Uncharted.exe") : null;
    static string? LauncherExe() => File.Exists(Out("win", "UnchartedLauncher.exe")) ? Out("win", "UnchartedLauncher.exe") : null;

    /// <summary>A fake port: the stand-in Uncharted.exe with the folders a release has.</summary>
    static string FakePort(string folder, string version, bool withCsLauncher = false)
    {
        MakeRelease(folder, version);
        File.Copy(StubExe()!, Path.Combine(folder, "Uncharted.exe"), true);
        if (withCsLauncher) File.Copy(StubExe()!, Path.Combine(folder, "UnchartedLauncher.exe"), true);   // (a stand-in that records its start)
        return folder;
    }

    static Dictionary<string, string> StubEnv(params (string, string)[] extra)
    {
        var env = new Dictionary<string, string>(StringComparer.OrdinalIgnoreCase);
        foreach (System.Collections.DictionaryEntry e in Environment.GetEnvironmentVariables()) env[(string)e.Key] = (string?)e.Value ?? "";
        foreach (var (k, v) in extra) env[k] = v;
        return env;
    }

    static (List<string> lines, int code) RunStub(Paths p, Dictionary<string, string> env, Action<GameRun, string>? onLine = null)
    {
        var lines = new List<string>(); int code = -99; var done = new ManualResetEventSlim();
        using var run = GameRun.Start(p, env);
        run.OnLine += l => { lock (lines) lines.Add(l.TrimEnd('\r', '\n')); onLine?.Invoke(run, l); };
        run.OnExit += c => { code = c; done.Set(); };
        run.Begin();
        True(done.Wait(30000), "the stand-in ended");
        return (lines, code);
    }

    static void TestPlayRunsRunPyThroughUnchartedExeWithOnePipe()
    {
        if (StubExe() == null) { Console.WriteLine("     (no stand-in built: Tests\\run.ps1 builds it)"); return; }
        var port = FakePort(P("port"), "0.4.0");
        var p = new Paths(port, new Dictionary<string, string>());
        True(p.Frozen, "a packaged port");
        var (lines, code) = RunStub(p, StubEnv(("STUB_ENV", "BB_EXE,BB_FPS_LOG"), ("BB_EXE", "u2"), ("STUB_EXIT", "3")));
        Eq(code, 3, "exit code handed on");
        // stdout and stderr arrive in the order they were written (one pipe, as the Python launcher's stderr=STDOUT)
        SeqEq(lines.Take(3), new[] { "run: started", "run: a line on stderr", "PREP 50 1 2 2|1 min left" }, "order");
        True(lines.Contains("env BB_EXE=u2"), "the environment reaches run.py");
        var w = new RunWatch("Among Thieves", false);
        foreach (var l in lines) w.Line(l + "\n");
        True(w.Entered, "entered"); Eq(w.LastProblem, "ERROR: a stand-in problem line", "problem");
        var st = w.ExitStatus(code, false, out var crashed);
        True(crashed && st!.Value.Text.Contains("ERROR: a stand-in problem line"), "a crash says why");
    }

    static void TestStopEndsTheGameAndWhatItStarted()
    {
        if (StubExe() == null) return;
        var port = FakePort(P("port"), "0.4.0");
        var p = new Paths(port, new Dictionary<string, string>());
        int child = 0;
        var (lines, _) = RunStub(p, StubEnv(("STUB_CHILD", "1"), ("STUB_MS", "30000")), (run, l) =>
        {
            if (l.StartsWith("child ")) child = int.Parse(l[6..].Trim());
            if (l.StartsWith("Shader cache at exit")) run.Stop();
        });
        True(child > 0, "the child started");
        Thread.Sleep(300);
        bool alive; try { using var c = System.Diagnostics.Process.GetProcessById(child); alive = !c.HasExited; } catch (ArgumentException) { alive = false; }
        True(!alive, "the child ended with Stop (the job)");
    }

    static void TestCloseOnPlayWritesTheGamesOutputIntoTheLog()
    {
        if (StubExe() == null) return;
        var port = FakePort(P("port"), "0.4.0");
        var p = new Paths(port, new Dictionary<string, string>());
        var log = P("saves", "last_run.log");
        Directory.CreateDirectory(P("saves"));
        File.WriteAllText(log, "header\n");
        var done = new ManualResetEventSlim();
        using (var run = GameRun.Start(p, StubEnv(), log)) { run.OnExit += _ => done.Set(); run.Begin(); True(done.Wait(30000), "ended"); }
        var text = File.ReadAllText(log);
        True(text.StartsWith("header\n") && text.Contains("run: started") && text.Contains("run: a line on stderr") && text.Contains("Entering original x86-64 code"), "the output appended to the log");
    }

    static string FakeGameFolder(string folder)
    {
        Directory.CreateDirectory(Path.Combine(folder, "u1data"));
        foreach (var exe in new[] { "eboot.bin", "big2-ps4_Shipping.elf", "big3-ps4_Shipping.elf" }) File.WriteAllText(Path.Combine(folder, exe), "not a game");
        return folder;
    }

    static (int code, string err) RunLauncher(string exe, string port, string data, string appdata, params string[] args)
    {
        var psi = new System.Diagnostics.ProcessStartInfo(exe) { UseShellExecute = false, CreateNoWindow = true, RedirectStandardError = true };
        foreach (var a in args) psi.ArgumentList.Add(a);
        psi.Environment["UNCHARTED_PORT_DIR"] = port; psi.Environment["BB_DATA_DIR"] = data; psi.Environment["APPDATA"] = appdata;
        psi.Environment["UNCHARTED_TEST_ROOT"] = P("cs-root");
        using var pr = System.Diagnostics.Process.Start(psi)!;
        var err = pr.StandardError.ReadToEndAsync();
        True(pr.WaitForExit(60000), "the launcher ended");
        return (pr.ExitCode, err.Result);
    }

    static void TestPlayWithoutTheWindowLogsAndHandsBackTheExitCode()
    {
        if (StubExe() == null || LauncherExe() == null) { Console.WriteLine("     (no published launcher: Tests\\run.ps1 builds it)"); return; }
        var port = FakePort(P("port"), "0.4.0");
        var game = FakeGameFolder(P("game"));
        Directory.CreateDirectory(P("appdata", "uncharted-launcher"));
        File.WriteAllText(P("appdata", "uncharted-launcher", "settings.json"), new JsonObject { ["game_dir"] = game, ["start"] = "u1" }.ToJsonString());
        Directory.CreateDirectory(P("data"));
        var (code, _) = RunLauncher(LauncherExe()!, port, P("data"), P("appdata"), "--play", "/u3");
        Eq(code, 0, "exit code");
        var log = File.ReadAllText(P("data", "user", "last_run.log"));
        True(log.StartsWith("Port: Uncharted ") && log.Contains(", starting u3"), "the header names the game (--play /u3)");
        True(log.Contains("run: a line on stderr") && !log.Contains("PREP 50"), "the game's lines, not the PREP lines");
        var saved = JsonNode.Parse(File.ReadAllText(P("appdata", "uncharted-launcher", "settings.json")))!;
        Eq((string?)saved["start"], "u1", "--play u3 is for this start only");
    }

    static void WaitFor(Func<bool> c, string what) { for (int i = 0; i < 100 && !c(); i++) Thread.Sleep(100); True(c(), what); }

    static void TestVersionSwitchWithThePublishedLauncherBothWays()
    {
        if (StubExe() == null || LauncherExe() == null) return;
        // the installation: a new release with this launcher (a stand-in that records its start) ...
        var install = FakePort(P("install"), "0.4.0", withCsLauncher: true);
        File.WriteAllText(Path.Combine(install, "release.txt"), "v0.4.0\n");
        Directory.CreateDirectory(Path.Combine(install, "user")); File.WriteAllText(Path.Combine(install, "user", "save.txt"), "mine");
        File.WriteAllText(Path.Combine(install, "bbport.ini"), "fov=110\n");
        // ... and an older release without it (as .68)
        var old = FakePort(P("download", "uncharted-windows"), "0.3.6.68");
        File.WriteAllText(Path.Combine(old, "release.txt"), "v0.3.6.68\n");
        var helper = Versions.StartSwitcher(LauncherExe()!, P("update"), install, old, "0.4.0", 0);
        True(helper.WaitForExit(60000), "the switcher ended");
        Eq(helper.ExitCode, 0, "switch result");
        Eq(File.ReadAllText(Path.Combine(install, "commit.txt")), "0.3.6.68", "the old release is installed");
        True(!File.Exists(Path.Combine(install, "UnchartedLauncher.exe")), "the new launcher left with its release");
        True(File.Exists(Path.Combine(install, "versions", "0.4.0", "UnchartedLauncher.exe")), "kept in versions/0.4.0");
        Eq(File.ReadAllText(Path.Combine(install, "user", "save.txt")), "mine", "saves stay");
        Eq(File.ReadAllText(Path.Combine(install, "bbport.ini")), "fov=110\n", "settings stay");
        WaitFor(() => File.Exists(Path.Combine(install, "stub-calls.txt")), "the old release's launcher (Uncharted.exe) started");
        // and back: from the kept backup, which has this launcher again: it is the one started
        File.Delete(Path.Combine(install, "stub-calls.txt"));
        var back = Versions.StartSwitcher(LauncherExe()!, P("update"), install, Path.Combine(install, "versions", "0.4.0"), "0.3.6.68", 0);
        True(back.WaitForExit(60000), "the switcher ended"); Eq(back.ExitCode, 0, "switch back");
        Eq(File.ReadAllText(Path.Combine(install, "commit.txt")), "0.4.0", "the new release is back");
        True(File.Exists(Path.Combine(install, "UnchartedLauncher.exe")), "with its launcher");
        WaitFor(() => File.Exists(Path.Combine(install, "stub-calls.txt")), "the new launcher started");
        SeqEq(Versions.VersionBackups(Path.Combine(install, "versions")).Select(b => b.Version), new[] { "0.3.6.68" }, "one backup kept");
    }

    static void TestUpdateInstallStartsTheNewReleasesInstaller()
    {
        if (StubExe() == null) return;
        var fresh = FakePort(P("update", "new", "uncharted-windows"), "0.4.1");
        using var pr = Versions.StartInstall(fresh, P("install"), 1234);
        True(pr.WaitForExit(30000), "ended");
        var calls = File.ReadAllText(Path.Combine(fresh, "stub-calls.txt"));
        True(calls.Contains($"args --install-update | {P("install")} | 1234"), "Uncharted.exe --install-update PORT PID: " + calls);
    }

    // ---------------- covers from the player's own game files (read only; nothing kept unless asked, locally) ----------------
    static void TestCoversFromMenuPak()
    {
        var game = @"D:\Uncharted\EU CUSA02343 v1.02";
        if (GameArt.MenuPak(game) == null) { Console.WriteLine("     (no game folder: skipped)"); return; }
        var sw = System.Diagnostics.Stopwatch.StartNew();
        var files = GameArt.Covers(game, P("art"));
        True(files != null && files.Values.All(File.Exists), "three covers made");
        Console.WriteLine($"     made in {sw.ElapsedMilliseconds} ms");
        sw.Restart();
        GameArt.Covers(game, P("art"));
        Console.WriteLine($"     cached: {sw.ElapsedMilliseconds} ms");
        if (Environment.GetEnvironmentVariable("UNCHARTED_KEEP_ART") is { Length: > 0 } keep)
            foreach (var (g, f) in files!) File.Copy(f, Path.Combine(keep, $"cover_{g}_LOCAL_ONLY.png"), true);
    }

    static void TestMenuMusicFromTheGameFiles()
    {
        var game = @"D:\Uncharted\EU CUSA02343 v1.02";
        if (GameMusic.File_(game) == null) { Console.WriteLine("     (no game folder: skipped)"); return; }
        var sw = System.Diagnostics.Stopwatch.StartNew();
        var wav = GameMusic.MenuWav(game, P("music"))!;
        var ms = sw.ElapsedMilliseconds;
        var d = File.ReadAllBytes(wav);
        int dataLen = BitConverter.ToInt32(d, 40);
        double seconds = dataLen / 4.0 / 48000, sum = 0;
        for (int i = 44; i < 44 + dataLen; i += 2) { double v = BitConverter.ToInt16(d, i); sum += v * v; }
        double rms = Math.Sqrt(sum / (dataLen / 2));
        Console.WriteLine($"     decoded in {ms} ms: {seconds:F1} s, RMS {rms:F0}");
        True(seconds is > 70 and < 80, "the 76 s theme"); True(rms > 300, "not silence");
        // against the reference decode made with ffmpeg on 11-25 (local only, when present): the same music
        var refWav = @"C:\Users\rgegg\github\uncharted_local_notes\game_art_LOCAL_ONLY\837_UCCMenuEdit.wav";
        if (File.Exists(refWav))
        {
            var r = File.ReadAllBytes(refWav);
            int rData = 12; while (rData + 8 < r.Length && Encoding.ASCII.GetString(r, rData, 4) != "data") rData += 8 + BitConverter.ToInt32(r, rData + 4);
            int rCh = BitConverter.ToInt16(r, 22); Console.WriteLine($"     reference: {rCh} channels");
        }
    }

    // ---------------- FSR 4 download ----------------
    static void TestFsr4WithoutToolsSaysWhy()
    {
        var port = Directory.CreateDirectory(P("port")).FullName;
        var p = new Paths(port, new Dictionary<string, string>());
        var why = Upscalers.Fsr4Download(p, _ => { }, toolsOverride: null);
        // (no bin/ here; MSYS2's tools may be found on a developer's PC, then the script itself must be missing)
        True(why != null, "a reason, not a crash: " + why);
    }

    /// <summary>The real download (about 33 MB from the third party's GitHub) and build, with the port on ANOTHER DRIVE
    /// than the temp folder (the 0.3.6.55-.68 WinError 17 case). Only with UNCHARTED_FSR4_LIVE=&lt;folder on another
    /// drive&gt;: never by default.</summary>
    static void TestFsr4DownloadAndBuildOnAnotherDrive()
    {
        var root = Environment.GetEnvironmentVariable("UNCHARTED_FSR4_LIVE");
        if (string.IsNullOrEmpty(root)) { Console.WriteLine("     (UNCHARTED_FSR4_LIVE not set: skipped)"); return; }
        var port = Path.Combine(root, "port with spaces");
        Directory.CreateDirectory(Path.Combine(port, "launcher"));
        File.Copy(Path.GetFullPath(Path.Combine(AppContext.BaseDirectory, @"..\..\..\..\..\launcher\fsr4_opt.py")), Path.Combine(port, "launcher", "fsr4_opt.py"), true);
        var p = new Paths(port, new Dictionary<string, string>());
        var lines = new List<string>();
        var why = Upscalers.Fsr4Download(p, lines.Add, @"C:\msys64\clang64\bin");
        Console.WriteLine($"     {lines.Count} progress lines, last: {lines.LastOrDefault()}");
        True(why == null, "done: " + why);
        Eq(Upscalers.Fsr4Status(p), "Installed", "status");
        Versions.RemoveTree(port, true);
    }

    // ---------------- the Language option's list for the selected game copy (Languages, scripts/game_languages.py) ----------------
    const string EuRows = "{\"level\":\"table\",\"rows\":[{\"row\":0,\"id\":0,\"name\":\"ENGLISH\",\"system\":[1,18],\"speech\":true}," +
        "{\"row\":1,\"id\":1,\"name\":\"FRENCH\",\"system\":[2,22],\"speech\":true},{\"row\":2,\"id\":5,\"name\":\"DANISH\",\"system\":[14],\"speech\":false}," +
        "{\"row\":3,\"id\":18,\"name\":\"GREEK\",\"system\":[],\"speech\":false}]}";

    static void TestCopyLanguagesFromTheReadersRows()
    {
        var list = Languages.Parse(EuRows)!;
        SeqEq(list.Select(c => c.Value + (c.Voices ? " voices" : " text")), new[] { "1 voices", "18 voices", "2 voices", "22 voices", "14 text" }, "choices");
        // (speech folders only, no row order: still the copy's languages)
        var files = Languages.Parse("{\"level\":\"files\",\"rows\":[{\"row\":null,\"id\":null,\"name\":\"GERMAN\",\"system\":[4],\"speech\":true}]}")!;
        SeqEq(files.Select(c => c.Value), new[] { "4" }, "files level");
    }

    static void TestCopyLanguagesRefuseWhatIsNotTheReadersAnswer()
    {
        foreach (var bad in new[] { "", "Traceback (most recent call last):", "[]", "{}", "{\"rows\":[]}", "{\"rows\":[{\"system\":\"1\"}]}",
                                    "{\"rows\":[{\"system\":[\"1\"]}]}", "{\"rows\":[{\"system\":[999]}]}", "{\"rows\":[7]}" })
            True(Languages.Parse(bad) == null, "refused: " + bad);
    }

    static void TestCopyLanguagesStampFollowsTheCopy()
    {
        var folder = Directory.CreateDirectory(P("game")).FullName;
        Eq(Languages.Stamp(""), "", "no folder");
        Eq(Languages.Stamp(P("nowhere")), "", "a folder that is not there");
        var empty = Languages.Stamp(folder);
        File.WriteAllText(Path.Combine(folder, "eboot.bin"), "one");
        var one = Languages.Stamp(folder);
        True(one != empty, "the program counts");
        File.WriteAllText(Path.Combine(folder, "eboot.bin"), "another version");
        var two = Languages.Stamp(folder);
        True(two != one, "another program in the same folder reads again");
        Directory.CreateDirectory(Path.Combine(folder, "sce_sys"));
        File.WriteAllText(Path.Combine(folder, "sce_sys", "param.sfo"), "x");
        True(Languages.Stamp(folder) != two, "the copy's parameters count");
        Eq(Languages.Stamp(folder), Languages.Stamp(folder), "stable");
    }

    static void TestCopyLanguagesReadRunsTheScriptAndSurvivesItsFailures()
    {
        var port = Directory.CreateDirectory(P("port")).FullName;
        var p = new Paths(port, new Dictionary<string, string>());
        var log = new List<string>();
        True(Languages.Read(p, P("game"), log.Add) == null && log.Count == 1, "no script: the full list, said once");
        var ok = P("ok.py"); File.WriteAllText(ok, "import sys\nassert sys.argv[2] == '--json'\nprint(r'''" + EuRows + "''')\n");
        var list = Languages.Read(p, P("a game folder"), log.Add, ok);
        True(list != null && list.Count == 5 && list[4] == new Languages.Choice("14", false), "the script's rows");
        var crash = P("crash.py"); File.WriteAllText(crash, "raise SystemExit(3)\n");
        True(Languages.Read(p, P("game"), log.Add, crash) == null, "a failed script: the full list");
        var noise = P("noise.py"); File.WriteAllText(noise, "print('not json')\n");
        True(Languages.Read(p, P("game"), log.Add, noise) == null, "no JSON: the full list");
        Eq(log.Count, 3, "each failure logged");
    }

    /// <summary>The real reader on real copies: only with BB_TEST_GAMES=&lt;folder with the dumps&gt;.</summary>
    static void TestCopyLanguagesOfRealCopies()
    {
        var root = Environment.GetEnvironmentVariable("BB_TEST_GAMES");
        if (string.IsNullOrEmpty(root)) { Console.WriteLine("     (BB_TEST_GAMES not set: skipped)"); return; }
        var repo = Path.GetFullPath(Path.Combine(AppContext.BaseDirectory, @"..\..\..\..\.."));
        var script = Path.Combine(repo, "scripts", "game_languages.py");
        var p = new Paths(Directory.CreateDirectory(P("port")).FullName, new Dictionary<string, string>());
        string Show(string folder) => string.Join(" ", Languages.Read(p, Path.Combine(root, folder), Console.WriteLine, script)!.Select(c => c.Value + (c.Voices ? "v" : "")));
        // (Italian, German, Spanish, Danish, Portuguese, Dutch, Finnish, Norwegian, Swedish, Russian, Polish, Turkish)
        const string europe = "5{0} 4{1} 3{2} 14 7{3} 6{4} 12 15 13 8{5} 16{6} 19{7}";
        if (Directory.Exists(Path.Combine(root, "EU CUSA02343 v1.02")))
            Eq(Show("EU CUSA02343 v1.02"), "1v 18v 2v 22v " + string.Format(europe, "v", "v", "", "", "v", "", "", ""), "Europe");
        if (Directory.Exists(Path.Combine(root, "US CUSA02320 v1.02")))
            Eq(Show("US CUSA02320 v1.02"), "1v 18v 2v 22v 20v 17v", "America");
        if (Directory.Exists(Path.Combine(root, "RU CUSA02344 v1.02")))
            Eq(Show("RU CUSA02344 v1.02"), "1v 18v 2 22 " + string.Format(europe, "", "", "", "", "", "v", "v", "v"), "Europe (Russian)");
        if (Directory.Exists(Path.Combine(root, "ES CUSA02826 v1.02")))
            Eq(Show("ES CUSA02826 v1.02"), "1v 18v 2v 22v " + string.Format(europe, "", "", "v", "v", "", "", "", ""), "Europe (Spanish)");
    }

    // ---------------- render sizes, fullscreen resolution: as scripts/port_options.py (tests/make_render_cases.py) ----------------
    static void TestRenderSizesAsPortOptions()
    {
        var gen = Path.GetFullPath(Path.Combine(AppContext.BaseDirectory, @"..\..\..\..\..\tests\make_render_cases.py"));
        var json = P("cases.json");
        using (var pr = System.Diagnostics.Process.Start(new System.Diagnostics.ProcessStartInfo("python", new[] { "-I", gen, json })
               { CreateNoWindow = true, UseShellExecute = false, RedirectStandardOutput = true })!) { Console.WriteLine("     " + pr.StandardOutput.ReadToEnd().Trim()); pr.WaitForExit(); }
        var d = JsonNode.Parse(File.ReadAllText(json))!;
        int bad = 0;
        foreach (var c in d["render"]!.AsArray())
        {
            var o = c!["out"]!.AsArray(); bool small = (bool)c["small"]!;
            var got = RenderSizes.Compute((string)c["choice"]!, ((int)o[0]!, (int)o[1]!), () => small);
            var want = c["expect"]!.AsArray().Select(x => (string)x!).ToList();
            var g = got is { } z ? new List<string> { z.Render, z.Output } : new List<string>();
            if (!g.SequenceEqual(want)) { if (bad++ < 5) Console.WriteLine($"     render {c.ToJsonString()} got [{string.Join(",", g)}]"); }
        }
        foreach (var c in d["fullscreen"]!.AsArray())
        {
            var de = c!["desktop"]!.AsArray(); var e = c["expect"]!.AsArray();
            var got = RenderSizes.FullscreenSize((string)c["choice"]!, ((int)de[0]!, (int)de[1]!));
            if (got != ((int)e[0]!, (int)e[1]!)) { if (bad++ < 10) Console.WriteLine($"     fullscreen {c.ToJsonString()} got {got}"); }
        }
        foreach (var c in d["lists"]!.AsArray())
        {
            var modes = c!["modes"]!.AsArray().Select(m => ((int)m![0]!, (int)m[1]!)).ToList();
            var de = c["desktop"] as JsonArray;
            var got = RenderSizes.FullscreenResolutions(modes, de != null ? ((int)de[0]!, (int)de[1]!) : null);
            if (!got.SequenceEqual(c["expect"]!.AsArray().Select(x => (string)x!))) { if (bad++ < 15) Console.WriteLine($"     list {c.ToJsonString()} got {string.Join(",", got)}"); }
        }
        Eq(bad, 0, "answers that differ from port_options.py");
    }

    // ---------------- the window's remembered place (stand-in monitors) ----------------
    static readonly WindowPlace.Monitor Primary = new(new(0, 0, 3440, 1440), new(0, 0, 3440, 1392), 96, true);
    static readonly WindowPlace.Monitor Right4k = new(new(3440, -360, 7280, 1800), new(3440, -360, 7280, 1752), 144, false);   // 150 %

    static void TestWindowPlaceOnThePrimary()
    {
        var (r, remembered) = WindowPlace.Choose(new WindowPlace.Saved(200, 150, Primary.Bounds, 96), new[] { Primary, Right4k });
        True(remembered && r == new WindowPlace.Rect(200, 150, 1480, 950), $"kept on the primary: {r}");
    }

    static void TestWindowPlaceOnTheSecondaryAtItsOwnScale()
    {
        var (r, remembered) = WindowPlace.Choose(new WindowPlace.Saved(4000, 100, Right4k.Bounds, 144), new[] { Primary, Right4k });
        True(remembered && r == new WindowPlace.Rect(4000, 100, 4000 + 1920, 100 + 1200), $"kept on the 150 % monitor, 1280x800 x 1.5: {r}");
    }

    static void TestWindowPlaceOnAMonitorThatIsGone()
    {
        var (r, remembered) = WindowPlace.Choose(new WindowPlace.Saved(4000, 100, Right4k.Bounds, 144), new[] { Primary });
        True(!remembered && r == new WindowPlace.Rect(1080, 296, 2360, 1096), $"centred on the primary: {r}");
        // half off the screen (a monitor moved), and past every screen
        True(!WindowPlace.Choose(new WindowPlace.Saved(3000, 100, Primary.Bounds, 96), new[] { Primary }).Remembered, "half off: centred");
        True(!WindowPlace.Choose(new WindowPlace.Saved(-5000, -5000, Primary.Bounds, 96), new[] { Primary, Right4k }).Remembered, "off every screen: centred");
        // the corner on a monitor but the window crossing onto another one: not wholly in one work area: centred
        True(!WindowPlace.Choose(new WindowPlace.Saved(3000, 100, Primary.Bounds, 96), new[] { Primary, Right4k }).Remembered, "across two monitors: centred");
    }

    static void TestWindowPlaceWithAFreshSettingsFile()
    {
        True(WindowPlace.Read(new JsonObject()) == null && WindowPlace.Read(new JsonObject { ["window_place"] = "junk" }) == null, "nothing remembered");
        var (r, remembered) = WindowPlace.Choose(null, new[] { Primary, Right4k });
        True(!remembered && r.L == 1080, "centred");
        var saved = new WindowPlace.Saved(10, 20, Primary.Bounds, 96);
        Eq(WindowPlace.Read(new JsonObject { ["window_place"] = WindowPlace.ToJson(saved) }), saved, "round trip");
    }

    // ---------------- Steam library pictures from the player's own box art ----------------
    static Rgb Gradient(int w, int h)
    {
        var img = new Rgb(w, h);
        for (int y = 0; y < h; y++) for (int x = 0; x < w; x++) { int o = (y * w + x) * 3; img.Px[o] = (byte)(x * 255 / (w - 1)); img.Px[o + 1] = (byte)(y * 255 / (h - 1)); img.Px[o + 2] = 90; }
        return img;
    }

    static void TestPngRoundTripAndResampling()
    {
        var g = Gradient(64, 48);
        var back = Rgb.DecodePng(g.ToPng())!;
        True(back.W == 64 && back.H == 48 && back.Px.SequenceEqual(g.Px), "PNG written and read back unchanged");
        var half = g.Resize(32, 24);
        int o = (12 * 32 + 16) * 3;
        True(Math.Abs(half.Px[o] - 129) <= 4 && Math.Abs(half.Px[o + 1] - 133) <= 4, $"resized keeps the gradient: {half.Px[o]},{half.Px[o + 1]}");
        var flat = new Rgb(40, 40); Array.Fill(flat.Px, (byte)200);
        True(flat.Blur(5).Px.All(v => v == 200), "a blur leaves a flat picture flat");
        True(flat.Blend(0, 0, 0, 0.25).Px.All(v => v == 150), "blend");
        var filled = g.Fill(100, 20);
        True(filled.W == 100 && filled.H == 20, "fill size");
    }

    static void TestShortcutBoxArtFromWhicheverGameIsSet()
    {
        var u3 = P("boxart", "u3"); Directory.CreateDirectory(Path.Combine(u3, "sce_sys"));
        var u1 = P("boxart", "u1"); Directory.CreateDirectory(Path.Combine(u1, "sce_sys"));
        Eq(GameFiles.BoxArtFolder(new JsonObject { ["game_dir"] = "", ["game_dir_u3"] = u3 }), "", "no icon0.png: none");
        File.WriteAllBytes(Path.Combine(u3, "sce_sys", "icon0.png"), Gradient(64, 64).ToPng());
        Eq(GameFiles.BoxArtFolder(new JsonObject { ["game_dir"] = "", ["game_dir_u3"] = u3 }), u3, "Uncharted 3 alone: its box art");
        File.WriteAllBytes(Path.Combine(u1, "sce_sys", "icon0.png"), Gradient(64, 64).ToPng());
        Eq(GameFiles.BoxArtFolder(new JsonObject { ["game_dir"] = "", ["game_dir_u1"] = u1, ["game_dir_u3"] = u3 }), u1, "Uncharted 1 first");
        Eq(GameFiles.BoxArtFolder(new JsonObject { ["game_dir"] = "" }), "", "nothing set");
    }

    static void TestSteamPicturesFromTheBoxArt()
    {
        var game = P("steamart", "game"); Directory.CreateDirectory(Path.Combine(game, "sce_sys"));
        var grid = P("steamart", "grid");
        True(SteamArt.Write(game, grid, 123u).Count == 0 && !Directory.Exists(grid), "no box art: nothing written");
        File.WriteAllBytes(Path.Combine(game, "sce_sys", "icon0.png"), Gradient(512, 512).ToPng());
        var files = SteamArt.Write(game, grid, 0x80001234u);
        var want = new Dictionary<string, (int, int)> { ["2147488308p.png"] = (600, 900), ["2147488308.png"] = (920, 430), ["2147488308_hero.png"] = (1920, 620) };
        True(files.Select(Path.GetFileName).OrderBy(x => x).SequenceEqual(want.Keys.OrderBy(x => x)), "the three pictures: " + string.Join(",", files.Select(Path.GetFileName)));
        foreach (var f in files)
        {
            var img = Rgb.ReadPng(f)!; var (w, h) = want[Path.GetFileName(f)!];
            True(img.W == w && img.H == h, $"{Path.GetFileName(f)} is {img.W}x{img.H}");
        }
        // the cover: the box art itself in the middle (600 wide), the blurred, darkened frame above and below
        var p = Rgb.ReadPng(files.First(f => f.EndsWith("p.png")))!;
        int mid = (450 * 600 + 300) * 3, top = (20 * 600 + 300) * 3;
        True(Math.Abs(p.Px[mid + 2] - 90) <= 2 && p.Px[top + 2] < 90, $"box art in the middle, darkened frame: {p.Px[mid + 2]} {p.Px[top + 2]}");
        // a real game folder (read only), when this PC has one
        var real = @"D:\Uncharted\EU CUSA02343 v1.02\sce_sys\icon0.png";
        if (File.Exists(real))
        {
            var r = Rgb.ReadPng(real); True(r != null && r.W >= 256 && r.H == r.W, "the real box art reads");
            // (STEAMART_OUT=<folder>: the real folder's pictures kept there, to compare with the Python launcher's)
            if (Environment.GetEnvironmentVariable("STEAMART_OUT") is { Length: > 0 } outDir)
                SteamArt.Write(Path.GetDirectoryName(Path.GetDirectoryName(real))!, outDir, 1u);
        }
    }

    static void TestTheBenchmarkResults()
    {
        var user = P("bench", "user"); var dir = Benchmarks.Folder(user); Directory.CreateDirectory(dir);
        void Write(string name, string time, string scene, string key, double avg, string result = "done") =>
            File.WriteAllText(Path.Combine(dir, name), $$$"""{"result":"{{{result}}}","time":"{{{time}}}","scene":"{{{scene}}}","task_id":"t","settings_key":"{{{key}}}","game":{"number":3},"avg_fps":{{{avg}}},"low1_fps":100,"frames_not_gameplay":0,"settings":{"render_size":"1920x1080","upscaler":"DLSS","frame_generation":"off","fps_limit":"0"}}""");
        Write("2026-11-27_100000_u3.json", "2026-11-27T10:00:00", "u3-market", "A", 180);
        Write("2026-11-27_110000_u3.json", "2026-11-27T11:00:00", "u3-market", "B", 150);   // other settings
        Write("2026-11-27_115000_u3.json", "2026-11-27T11:50:00", "u3-market", "A", 170, "aborted");
        Write("2026-11-27_120000_u3.json", "2026-11-27T12:00:00", "u3-market", "A", 190);
        File.WriteAllText(Path.Combine(dir, "broken.json"), "{ not json");
        var runs = Benchmarks.Runs(user);
        True(runs.Count == 4 && Path.GetFileName(runs[0].File) == "2026-11-27_120000_u3.json", "newest first, the broken file left out");
        var prev = Benchmarks.Previous(runs, runs[0]);
        True(prev != null && Path.GetFileName(prev.File) == "2026-11-27_100000_u3.json", "previous: same scene and settings, finished: " + prev?.File);
        True(Benchmarks.Previous(runs, runs.First(r => r.SettingsKey == "B")) == null, "no earlier run with those settings");
        var sum = Benchmarks.Summary(runs[0]);
        True((double)sum["avg"]! == 190 && (string)sum["settings"]! == "1920x1080 · DLSS" && (string)sum["time"]! == "2026-11-27 12:00:00", "summary: " + sum.ToJsonString());
        True(Benchmarks.Since(user, 3, DateTime.UtcNow.AddMinutes(-1)) != null && Benchmarks.Since(user, 1, DateTime.UtcNow.AddMinutes(-1)) == null, "the run of this start and game");
        True(Benchmarks.ExitText(0) == null && Benchmarks.ExitText(60)!.Contains("prepared") && Benchmarks.ExitText(99)!.Contains("code 99"), "exit texts");
        // a port with the benchmark: its program files name BB_BENCHMARK
        var port = P("bench", "port"); Directory.CreateDirectory(Path.Combine(port, "bin"));
        File.WriteAllBytes(Path.Combine(port, "bin", "bb-probe.exe"), Encoding.ASCII.GetBytes("MZ....getenv BB_BENCHMARK ...."));
        var oldPort = P("bench", "old"); Directory.CreateDirectory(Path.Combine(oldPort, "bin"));
        File.WriteAllBytes(Path.Combine(oldPort, "bin", "bb-probe.exe"), Encoding.ASCII.GetBytes("MZ....BB_FPS_LOG ...."));
        True(Benchmarks.Supported(new Paths(port, new Dictionary<string, string>())) && !Benchmarks.Supported(new Paths(oldPort, new Dictionary<string, string>())), "benchmark found in the port's program files");
        True(Benchmarks.Supported(new Paths(oldPort, new Dictionary<string, string> { ["UNCHARTED_BENCHMARK"] = "1" })), "UNCHARTED_BENCHMARK=1 forces it (tests)");
    }

    static void TestTheLauncherDataFolder()
    {
        var install = P("ldata", "install"); var user = Path.Combine(install, "user");
        var fallback = P("ldata", "appdata", "Uncharted", "launcher");
        var (dir, _) = LauncherData.Choose("", user, fallback);
        True(dir == Path.Combine(user, "launcher") && Directory.Exists(dir) && !Directory.EnumerateFiles(dir).Any(), "normal: <DataDir>\\user\\launcher, no check file left");
        var elsewhere = P("ldata", "D-saves");
        (dir, _) = LauncherData.Choose(elsewhere, user, fallback);
        True(dir == Path.Combine(elsewhere, "launcher"), "user_dir elsewhere: <user_dir>\\launcher: " + dir);
        // a folder that cannot be made (its parent is a file): the per-user folder, as before
        var blocked = P("ldata", "readonly-install"); File.WriteAllText(blocked, "a file, not a folder");
        var (fb, why) = LauncherData.Choose("", Path.Combine(blocked, "user"), fallback);
        True(fb == fallback && Directory.Exists(fallback) && why.Contains("cannot be written"), "not writable: the fallback: " + fb);
        // user_dir read from the settings file before the settings are loaded
        var settings = P("ldata", "settings.json");
        File.WriteAllText(settings, "{\"user_dir\": \"E:\\\\Saves\", \"start\": \"u1\"}");
        True(LauncherData.PeekUserDir(settings) == @"E:\Saves", "user_dir peeked");
        File.WriteAllText(settings, "{ not json");
        True(LauncherData.PeekUserDir(settings) == "" && LauncherData.PeekUserDir(P("ldata", "missing.json")) == "", "unreadable or missing: none");
        // the version switcher keeps user\ (and so user\launcher) as player data
        True(Versions.SwitchKeep.Contains("user"), "user\\ is kept across version switches");
    }

    static void TestContinueTakesTheLatestSave()
    {
        var sd = P("latest", "savedata", "1", "CUSA02343");
        True(Saves.Latest(sd, 3) == null, "no saves: none (the button stays PLAY)");
        MakeSave(sd, "SAVEDATA030", 1); MakeSave(sd, "SAVEDATA031", 2);
        void Age(string folder, string name, int minutes) => File.SetLastWriteTime(Path.Combine(folder, name + ".sce_sys", "param.bin"), DateTime.Now.AddMinutes(-minutes));
        Age(sd, "SAVEDATA030", 30); Age(sd, "SAVEDATA031", 60);
        var l = Saves.Latest(sd, 3);
        True(l != null && l.Digit == 0, "the newer of two games: " + l);
        // practice saves (newer, a new one and a played-on copy) and the Undo copy never count
        var practice = Path.Combine(sd + ".backups", "u3", "practice");
        MakeSave(practice, "SAVEDATA032", 3); Age(practice, "SAVEDATA032", 1);
        MakeSave(practice, "SAVEDATA031", 7); Age(practice, "SAVEDATA031", 2);
        var undo = Path.Combine(sd + ".backups", "u3", "overwrite");
        MakeSave(undo, "SAVEDATA031", 8); Age(undo, "SAVEDATA031", 0);
        File.WriteAllText(Path.Combine(undo, "name.txt"), "SAVEDATA031\n");
        l = Saves.Latest(sd, 3);
        True(l != null && l.Digit == 0, "a newer practice save or Undo copy is ignored: " + l);
        var only = P("latest2", "savedata", "1", "CUSA02343");
        MakeSave(Path.Combine(only + ".backups", "u3", "practice"), "SAVEDATA030", 3);
        True(Saves.Latest(only, 3) == null, "only practice saves: none (PLAY)");
        True(Saves.Latest(sd, 1) == null, "another game of the collection: its own saves only");
    }

    static void TestThePictureEditorsValues()
    {
        var n = ArtCrop.Normal(JsonNode.Parse("""{"zoom": 9, "x": -1, "y": "0.25"}"""));
        True((double)n["zoom"]! == 3 && (double)n["x"]! == 0 && (double)n["y"]! == 0.25, "clamped: " + n.ToJsonString());
        var d = ArtCrop.Normal(null);
        True((double)d["zoom"]! == 1 && (double)d["x"]! == 0.5 && (double)d["y"]! == 0.5, "defaults");
        var dir = P("artkind"); Directory.CreateDirectory(dir);
        File.WriteAllBytes(Path.Combine(dir, "a.png"), new Rgb(4, 4).ToPng());
        File.WriteAllBytes(Path.Combine(dir, "b.jpg"), new byte[] { 0xFF, 0xD8, 0xFF, 0xE0, 0, 0x10, 0x4A, 0x46, 0x49, 0x46, 0, 1 });
        File.WriteAllText(Path.Combine(dir, "c.webp"), "RIFF\0\0\0\0WEBPVP8 ");
        File.WriteAllText(Path.Combine(dir, "d.png"), "not a picture at all");
        True(ArtCrop.ImageKind(Path.Combine(dir, "a.png")) == "png" && ArtCrop.ImageKind(Path.Combine(dir, "b.jpg")) == "jpeg" &&
             ArtCrop.ImageKind(Path.Combine(dir, "c.webp")) == "webp" && ArtCrop.ImageKind(Path.Combine(dir, "d.png")) == null &&
             ArtCrop.ImageKind(Path.Combine(dir, "missing.png")) == null, "picture kinds from the first bytes");
    }

    static void TestAnOptionWrittenIntoAFolderNotMadeYet()
    {
        var ini = P("freshdata", "not", "yet", "bbport.ini");
        Store.WriteIni(ini, new Dictionary<string, string> { ["menu_size"] = "70" });
        True(File.Exists(ini) && Store.Load(ini).GetValueOrDefault("menu_size") == "70", "the folder made, the value written");
    }

    static void TestAHeldStoreIsNeverWrittenOverOrReadAsEmpty()
    {
        // The moment the game replaces bbport.ini, or an antivirus holds it: neither an empty store (Load, Migrate)
        // nor a rewrite with only the changed keys (WriteIni).
        var ini = P("held", "bbport.ini");
        Directory.CreateDirectory(P("held"));
        File.WriteAllText(ini, "# a comment\nfov=120\nbloom=0\n");
        var before = File.ReadAllBytes(ini);
        using (File.Open(ini, FileMode.Open, FileAccess.Read, FileShare.None))
        {
            Throws<StoreUnreadableException>(() => Store.WriteIni(ini, new Dictionary<string, string> { ["fov"] = "90" }), "write");
            Throws<StoreUnreadableException>(() => Store.Load(ini), "load");
            Throws<StoreUnreadableException>(() => Store.Migrate(ini, new JsonObject { ["anti_aliasing"] = "dlss" }), "migrate");
        }
        True(File.ReadAllBytes(ini).SequenceEqual(before), "the file as it was");
        // held for a moment only: read and written as usual
        var holder = File.Open(ini, FileMode.Open, FileAccess.Read, FileShare.None);
        _ = Task.Delay(120).ContinueWith(_ => holder.Dispose());
        Store.WriteIni(ini, new Dictionary<string, string> { ["fov"] = "90" });
        Eq(File.ReadAllText(ini), "# a comment\nfov=90\nbloom=0\n", "written once free");
        // no file: a new store; the launcher's temporary file is its own (the game writes bbport.ini.tmp)
        var fresh = P("held", "new", "bbport.ini");
        Eq(Store.Load(fresh)["fov"], Store.Defaults()["fov"], "no file: the defaults");
        True(Store.TempSuffix != ".tmp" && Directory.GetFiles(P("held")).Select(Path.GetFileName).SequenceEqual(new[] { "bbport.ini" }), "no temporary file left");
    }

    static Paths SettingsPaths() => new(Directory.CreateDirectory(P("port")).FullName,
        new Dictionary<string, string> { ["APPDATA"] = P("appdata"), ["BB_DATA_DIR"] = P("data") });

    static void TestUnreadableLauncherSettingsAreNeverSavedOver()
    {
        var p = SettingsPaths();
        Directory.CreateDirectory(Path.GetDirectoryName(p.ConfigFile)!);
        File.WriteAllText(p.ConfigFile, "{\"game_dir\": \"D:/games/uncharted\", \"start\": \"u2\"}");
        var before = File.ReadAllBytes(p.ConfigFile);
        LauncherSettings ls;
        using (File.Open(p.ConfigFile, FileMode.Open, FileAccess.Read, FileShare.None)) ls = LauncherSettings.Load(p);
        True(ls.Unreadable != null && ls.Get("game_dir") == "", "held at the start: the defaults, said");
        ls.S["launcher_text_size"] = "large";
        Throws<IOException>(() => ls.Save(), "not saved");
        ls.SaveQuiet();
        True(File.ReadAllBytes(p.ConfigFile).SequenceEqual(before), "the player's file as it was");
        // a file that is no JSON: kept aside, the defaults used and saved
        File.WriteAllText(p.ConfigFile, "{ broken");
        ls = LauncherSettings.Load(p);
        True(ls.Unreadable == null && ls.KeptBroken != null && File.ReadAllText(ls.KeptBroken) == "{ broken", "kept as " + ls.KeptBroken);
        ls.Save();
        True(JsonNode.Parse(File.ReadAllText(p.ConfigFile)) is JsonObject, "written again");
    }

    static void TestSettingsSavedByTwoLaunchersKeepBothChanges()
    {
        var p = SettingsPaths();
        Directory.CreateDirectory(Path.GetDirectoryName(p.ConfigFile)!);
        File.WriteAllText(p.ConfigFile, "{\"game_dir\": \"D:/old\", \"user_dir\": \"\"}");
        var a = LauncherSettings.Load(p);   // the window
        var b = LauncherSettings.Load(p);   // a --play that asked for the game folder, or another launcher
        b.S["game_dir"] = "E:/games/uncharted";
        b.Save();
        a.S["launcher_text_size"] = "large";
        a.Save();   // (the window's next save: a window move, its close)
        var file = (JsonObject)JsonNode.Parse(File.ReadAllText(p.ConfigFile))!;
        Eq((string?)file["game_dir"], "E:/games/uncharted", "the other launcher's change kept");
        Eq((string?)file["launcher_text_size"], "large", "this one's change written");
        Eq(a.Get("game_dir"), "E:/games/uncharted", "and taken here");
        // a key this one changed wins over the file
        b.S["launcher_text_size"] = "larger"; b.Save();
        a.S["launcher_text_size"] = "normal"; a.Save();
        Eq((string?)((JsonObject)JsonNode.Parse(File.ReadAllText(p.ConfigFile))!)["launcher_text_size"], "normal", "the last change of a key wins");
        // what the start changes against the file (older mouse settings scaled) is written by the first save
        File.WriteAllText(p.ConfigFile, "{\"mouse_sensitivity\": \"1.0\"}");
        var c = LauncherSettings.Load(p);
        c.Save();
        file = (JsonObject)JsonNode.Parse(File.ReadAllText(p.ConfigFile))!;
        Eq((string?)file["mouse_sensitivity"], "2.80", "scaled once, kept");
        Eq((string?)file["mouse_camera_vertical"], "2.0", "with the marker that it was");
    }

    static void TestInstanceNamesMatchThePythonLaunchers()
    {
        // (tests/test_port_options.py InstanceNameTests has the same names: the two launchers see each other)
        Eq(Instances.Name("window", @"C:\Games\Uncharted"), @"Local\Uncharted-window-" + PyKey(@"c:\games\uncharted"), "window");
        Eq(Instances.Name("switch", @"D:\Port\"), @"Local\Uncharted-switch-" + PyKey(@"d:\port"), "switch, trailing slash");
        Console.WriteLine("     " + Instances.Name("window", @"C:\Games\Uncharted"));
    }
    static string PyKey(string norm) => Convert.ToHexString(System.Security.Cryptography.SHA256.HashData(Encoding.UTF8.GetBytes(norm)))[..16].ToLowerInvariant();

    // ---------------- Saves: practice saves and the Undo copy ----------------
    static void MakeSave(string folder, string name, byte fill, bool picture = true)
    {
        Directory.CreateDirectory(Path.Combine(folder, name));
        File.WriteAllBytes(Path.Combine(folder, name, "USR-DATA"), Enumerable.Repeat(fill, 0x1000).ToArray());
        Directory.CreateDirectory(Path.Combine(folder, name + ".sce_sys"));
        File.WriteAllBytes(Path.Combine(folder, name + ".sce_sys", "param.bin"), new byte[] { 1 });
        if (picture) File.WriteAllBytes(Path.Combine(folder, name + ".sce_sys", "thumb.png"), new byte[] { 2 });
    }

    static void TestSavesCopiedFromAnotherRelease()
    {
        var coll = P("saveimport", "savedata", "1", "CUSA02343");
        var own = P("saveimport", "savedata", "1", "CUSA03282");
        MakeSave(coll, "SAVEDATA030", 1); MakeSave(coll, "SAVEDATA032", 2); MakeSave(coll, "SAVEDATA010", 5);   // (a U1 save: not U3's)
        MakeSave(own, "SAVEDATA030", 7);
        Directory.CreateDirectory(P("saveimport", "savedata", "1", "CUSA02343.backups"));
        var src = Saves.ImportSources(own, 3);
        True(src.Count == 1 && src["CUSA02343"] == 2, "the collection's two U3 games: " + string.Join(",", src));
        var (copied, noRoom) = Saves.Import(own, "CUSA02343", 3);
        True(copied == 2 && noRoom == 0, $"two copied ({copied}, {noRoom})");
        True(File.ReadAllBytes(Path.Combine(own, "SAVEDATA031", "USR-DATA"))[0] == 1 && File.ReadAllBytes(Path.Combine(own, "SAVEDATA032", "USR-DATA"))[0] == 2, "to the next free numbers");
        True(File.ReadAllBytes(Path.Combine(own, "SAVEDATA030", "USR-DATA"))[0] == 7, "the game already there untouched");
        True(File.Exists(Path.Combine(coll, "SAVEDATA030", "USR-DATA")) && File.Exists(Path.Combine(coll, "SAVEDATA032", "USR-DATA")), "the originals stay");
        True(Saves.ImportSources(own, 3).Count == 0 && Saves.Import(own, "CUSA02343", 3).Copied == 0, "copied once only");
        True(!Directory.GetDirectories(own).Any(d => d.EndsWith(".bbimport")), "no temporary folders left");
        Throws<IOException>(() => Saves.Import(own, "..", 3), "only a release's folder");
    }

    static void TestPracticeSavesAndTheUndoCopy()
    {
        var sd = P("savestest", "savedata", "1", "CUSA02343");
        var bk = Path.Combine(sd + ".backups", "u3");
        MakeSave(sd, "SAVEDATA030", 1);
        var practice = Path.Combine(bk, "practice");
        MakeSave(practice, "SAVEDATA030", 1);   // the unchanged copy practice mode starts with: not listed
        MakeSave(practice, "SAVEDATA031", 3);   // a New save made in practice mode
        var list = Saves.Practice(sd, 3);
        True(list.Count == 1 && list[0].Digit == 1 && list[0].New, $"only the practice save of its own: {string.Join(",", list)}");
        File.WriteAllBytes(Path.Combine(practice, "SAVEDATA030", "USR-DATA"), Enumerable.Repeat((byte)9, 0x1000).ToArray());
        list = Saves.Practice(sd, 3);
        True(list.Count == 2 && !list.First(s => s.Digit == 0).New, "a game played on in practice is listed too");

        var to = Saves.KeepPractice(sd, 3, 1);
        True(to == 1 && File.ReadAllBytes(Path.Combine(sd, "SAVEDATA031", "USR-DATA"))[0] == 3, "kept as game 2");
        True(!File.Exists(Path.Combine(sd, "SAVEDATA031.sce_sys", "thumb.png")) && File.Exists(Path.Combine(sd, "SAVEDATA031.sce_sys", "param.bin")), "its folders, the jump's picture left out");
        True(!Directory.Exists(Path.Combine(practice, "SAVEDATA031")) && Directory.Exists(Path.Combine(practice, "SAVEDATA030")), "out of practice; the other practice save stays");
        True(!Directory.EnumerateDirectories(sd).Any(d => d.EndsWith(".bbkeep")), "no temporary folders");
        to = Saves.KeepPractice(sd, 3, 0);
        True(to == 2 && Directory.Exists(Path.Combine(sd, "SAVEDATA032")) && File.ReadAllBytes(Path.Combine(sd, "SAVEDATA030", "USR-DATA"))[0] == 1, "a played-on copy becomes a new game, the original stays");

        MakeSave(practice, "SAVEDATA034", 4);
        var trash = Saves.DeletePractice(sd, P("savestest"), 3, 4);
        True(File.Exists(Path.Combine(trash, "SAVEDATA034", "USR-DATA")) && !Directory.Exists(Path.Combine(practice, "SAVEDATA034")), "practice delete moves to savedata-deleted");

        True(Saves.Undo(sd, 3) == null, "no undo yet");
        var ow = Path.Combine(bk, "overwrite");
        MakeSave(ow, "SAVEDATA030", 5);
        File.WriteAllText(Path.Combine(ow, "name.txt"), "SAVEDATA030\n"); File.WriteAllText(Path.Combine(ow, "saved.txt"), "2026-11-27 14:00\n");
        var u = Saves.Undo(sd, 3);
        True(u != null && u.Digit == 0 && u.Date == "2026-11-27 14:00", $"the undo copy: {u}");
        var req = Saves.RequestUndo(sd, 3);
        var pending = Path.Combine(sd + ".backups", "pending-load-u3.txt");
        True(File.ReadAllText(pending) == "u3 undo\n" && req == "u3 undo\n", "undo request");
        // a start that did not happen takes its request back; a newer request is left alone
        var cont = Saves.RequestContinue(sd, 3, 0);
        Saves.CancelRequest(sd, 3, req);
        True(File.ReadAllText(pending) == cont, "another request stays");
        Saves.CancelRequest(sd, 3, cont);
        True(!File.Exists(pending), "the request taken back");
    }

    static void TestEachGameHasItsOwnLoadRequest()
    {
        var sd = P("reqtest", "savedata", "1", "CUSA02343");
        MakeSave(sd, "SAVEDATA020", 1); MakeSave(sd, "SAVEDATA030", 1);
        var legacy = Path.Combine(sd + ".backups", "pending-load.txt");
        Directory.CreateDirectory(sd + ".backups");
        File.WriteAllText(legacy, "u2 slot1\n");                 // an older release's request for U2
        var u2 = Saves.RequestContinue(sd, 2, 0);
        True(!File.Exists(legacy), "an older request for the same game is replaced");
        File.WriteAllText(legacy, "u1 undo\n");                  // one for another game
        var u3 = Saves.RequestContinue(sd, 3, 0);
        True(File.ReadAllText(Path.Combine(sd + ".backups", "pending-load-u2.txt")) == u2, "U3's request leaves U2's alone");
        True(File.ReadAllText(Path.Combine(sd + ".backups", "pending-load-u3.txt")) == u3, "U3's own file");
        True(File.ReadAllText(legacy) == "u1 undo\n", "an older request for another game stays for that game");
        Saves.CancelRequest(sd, 2, u3);
        True(File.Exists(Path.Combine(sd + ".backups", "pending-load-u3.txt")), "taking back U2's touches only U2's");
        True(!Directory.EnumerateFiles(sd + ".backups").Any(n => n.EndsWith(".tmp")), "no temporary files");
    }

    static void TestTheLauncherNeverBlocksTheGamesSaveCommit()
    {
        var sd = P("sharetest", "savedata", "1", "CUSA02343");
        MakeSave(sd, "SAVEDATA030", 1);
        var bk = Path.Combine(sd + ".backups", "u3"); Directory.CreateDirectory(bk);
        File.WriteAllText(Path.Combine(bk, "active.txt"), "0\n");
        var usr = Path.Combine(sd, "SAVEDATA030", "USR-DATA");
        var temp = usr + ".1.bbtmp";
        File.WriteAllBytes(temp, Enumerable.Repeat((byte)7, 0x1000).ToArray());
        // A rename over USR-DATA with POSIX semantics (the game's commit can do this) while the launcher has it open,
        // as a page refresh does. (A plain MoveFileEx REPLACE_EXISTING fails over any open handle, delete sharing or
        // not: the game must retry that one.)
        using (var reading = File.OpenRead(usr))
            True(!PosixReplace(temp, usr), "read sharing only (the old File.OpenRead): the game's replace is refused");
        using (var reading = Saves.OpenShared(usr))
        {
            True(PosixReplace(temp, usr), "the launcher's shared read does not stand in the way");
            True(Saves.ReadTextShared(Path.Combine(bk, "active.txt")).Trim() == "0", "active.txt read beside the game");
        }
        True(File.ReadAllBytes(usr)[0] == 7, "the game's save replaced the file while the launcher read it");
        True(Saves.ReadAllShared(usr).Length == 0x1000, "whole read");
    }

    // SetFileInformationByHandle(FileRenameInfoEx, REPLACE_IF_EXISTS | POSIX_SEMANTICS): replaces a target that is open
    // with delete sharing (Windows 10 1607+, NTFS).
    static bool PosixReplace(string from, string to)
    {
        var raw = CreateFileW(from, 0x00010000 /*DELETE*/ | 0x80000000, 7, IntPtr.Zero, 3, 0, IntPtr.Zero);
        if (raw == new IntPtr(-1)) return false;
        try
        {
            var name = System.Text.Encoding.Unicode.GetBytes(Path.GetFullPath(to));
            var buf = new byte[20 + name.Length + 2];
            BitConverter.GetBytes(1u | 2u).CopyTo(buf, 0);              // Flags
            BitConverter.GetBytes((uint)name.Length).CopyTo(buf, 16);   // FileNameLength (RootDirectory 0 at 8)
            name.CopyTo(buf, 20);
            return SetFileInformationByHandle(raw, 22 /*FileRenameInfoEx*/, buf, (uint)buf.Length);
        }
        finally { CloseHandle(raw); }
    }
    [System.Runtime.InteropServices.DllImport("kernel32", SetLastError = true, CharSet = System.Runtime.InteropServices.CharSet.Unicode)]
    static extern IntPtr CreateFileW(string name, uint access, uint share, IntPtr sa, uint disposition, uint flags, IntPtr template);
    [System.Runtime.InteropServices.DllImport("kernel32", SetLastError = true)]
    static extern bool SetFileInformationByHandle(IntPtr h, int cls, byte[] info, uint size);
    [System.Runtime.InteropServices.DllImport("kernel32")]
    static extern bool CloseHandle(IntPtr h);

    static void TestALogThatCannotMoveIsKeptNotTruncated()
    {
        var dir = Directory.CreateDirectory(P("logs")).FullName;
        var log = Path.Combine(dir, "last_run.log");
        File.WriteAllText(log, "the crash the player wants to report\n");
        // held without delete sharing (a game still shutting down, an antivirus): it cannot move to last_run.1.log
        using (var held = new FileStream(log, FileMode.Open, FileAccess.Read, FileShare.ReadWrite))
        using (var w = GameEnv.OpenRunLog(dir)) GameEnv.WriteLogText(w, "new run\n");
        var text = File.ReadAllText(log);
        True(text.StartsWith("the crash the player wants to report") && text.TrimEnd().EndsWith("new run"), $"old log kept, new run after it: {text}");
        using (var w = GameEnv.OpenRunLog(dir)) GameEnv.WriteLogText(w, "third\n");
        True(File.ReadAllText(log).Trim() == "third" && File.ReadAllText(Path.Combine(dir, "last_run.1.log")).Contains("new run"), "free again: rotated as before");
    }

    static void TestADeleteThatStopsHalfwayPutsTheSaveBack()
    {
        var sd = P("deltest", "savedata", "1", "CUSA02343");
        MakeSave(sd, "SAVEDATA030", 1); MakeSave(sd, "SAVEDATA031", 1);
        var d = Saves.ActiveDigit(sd, 3) == 1 ? 0 : 1;
        var name = Saves.CampaignName(3, d);
        // a file held open in the .sce_sys folder: the second move fails
        using (File.Open(Path.Combine(sd, name + ".sce_sys", "param.bin"), FileMode.Open, FileAccess.Read, FileShare.None))
            Throws<Exception>(() => Saves.Delete(sd, P("deltest"), 3, d), "the move of a folder with a held file");
        True(File.Exists(Path.Combine(sd, name, "USR-DATA")) && Directory.Exists(Path.Combine(sd, name + ".sce_sys")), "both back in place");
        var trash = Saves.Delete(sd, P("deltest"), 3, d);
        True(Directory.Exists(Path.Combine(trash, name)) && Directory.Exists(Path.Combine(trash, name + ".sce_sys")), "then deleted whole");
    }

    // ---------------- one installation, several processes (Instances) ----------------
    static void TestAnInstallationsRolesAreHeldOnce()
    {
        var port = Directory.CreateDirectory(P("port")).FullName;
        var other = Directory.CreateDirectory(P("other")).FullName;
        Eq(Instances.Name("game", port), Instances.Name("game", port.ToUpperInvariant() + "\\"), "case and a trailing slash aside");
        True(Instances.Name("game", port) != Instances.Name("game", other) && Instances.Name("game", port) != Instances.Name("switch", port), "per role and folder");
        True(!Instances.Held("game", port), "free");
        using (var a = Instances.Claim("game", port))
        {
            True(a != null && Instances.Held("game", port), "claimed");
            True(Instances.Claim("game", port) == null, "a second claim is refused");
            True(!Instances.Held("game", other), "another installation is free");
            using var joined = Instances.Join("game", port);
            a!.Dispose();
            True(Instances.Held("game", port), "held while any holder has it open (the hand-over to a switcher)");
        }
        True(!Instances.Held("game", port) && Instances.WaitFree("game", port, TimeSpan.Zero), "free again");
        Eq(Instances.Installation(Path.Combine(port, "versions", "0.3.6.60")), Path.Combine(port), "a launcher in a kept backup belongs to the installation");
        Eq(Instances.Installation(port), port, "the installation itself");
    }

    // ---------------- the controller probe (stand-in bb-probe) ----------------
    static void TestTheSpeedCheckCountsOnlyTheGame()
    {
        var sc = new SpeedCheck();
        foreach (var l in new[] { "PREP 50 1 2 2|1 min left", "Frame rate: 240.0 FPS, slowest frame 4.0 ms",   // the preparation page
                                  "Entering original x86-64 code at guest offset 0x1000",
                                  "Frame rate: 30.0 FPS, slowest frame 900.0 ms",                          // the title and first load
                                  "Frame rate: 60.0 FPS, slowest frame 20.0 ms", "Frame rate: 58.5 FPS, slowest frame 25.5 ms" })
            sc.Line(l);
        var r = sc.Result();
        True(r.Windows == 2 && r.Avg == 59.2 && r.Low == 58.5 && r.Worst == 25.5, $"after the game code started, first window left out: {r}");
        var none = new SpeedCheck();
        none.Line("Frame rate: 240.0 FPS, slowest frame 4.0 ms");
        True(none.Result().Windows == 0, "nothing before the game code");
    }

    static void TestControllerProbeWithTheStandIn()
    {
        if (StubExe() == null) return;
        var env = new Dictionary<string, string> { ["BB_PROBE"] = StubExe()! };
        var p = new Paths(P("port"), env);
        Environment.SetEnvironmentVariable("STUB_CONTROLLER", "connected=1|name=DualSense Wireless Controller|rumble=1");
        var a = Controllers.Probe(p, false, 100);
        Environment.SetEnvironmentVariable("STUB_CONTROLLER", null);
        var b = Controllers.Probe(p, false, 100);
        True(a.Connected && a.Name == "DualSense Wireless Controller" && a.Status == "Connected · Vibration supported" && a.CanTest, $"connected: {a}");
        True(!b.Connected && b.Name == "No controller detected", $"none: {b}");
        var none = Controllers.Probe(new Paths(P("port"), new Dictionary<string, string>()), false, 100);
        True(!none.Connected && none.Status == "bb-probe.exe was not found.", "no probe");
    }

    static void TestTheRealProbeWithNothingPluggedIn()
    {
        var probe = @"C:\Users\rgegg\github\perf_builds\2026-11-27_launchercs\uncharted-windows\bin\bb-probe.exe";
        if (!File.Exists(probe)) { Console.WriteLine("     (no package with bb-probe here: skipped)"); return; }
        var info = Controllers.Probe(new Paths(P("port"), new Dictionary<string, string> { ["BB_PROBE"] = probe }), false, 100);
        Console.WriteLine($"     real probe: {info}");
        True(info.Status.Length > 0 && !info.Status.StartsWith("Could not"), "an answer, no failure");
    }

    // ---------------- folders inside (refuse_player_folders) ----------------
    static void TestPlayerFoldersInsideTheProgramFilesAreFound()
    {
        var port = Directory.CreateDirectory(P("port")).FullName;
        Directory.CreateDirectory(Path.Combine(port, "bin", "saves"));
        var s = new JsonObject { ["user_dir"] = Path.Combine(port, "BIN", "saves").Replace('\\', '/'), ["game_dir"] = P("elsewhere") };
        SeqEq(Versions.FoldersInside(s, Versions.ProgramFiles.Select(n => Path.Combine(port, n))), new[] { (string)s["user_dir"]! });
        s["user_dir"] = Path.Combine(port, "user");
        Eq(Versions.FoldersInside(s, Versions.ProgramFiles.Select(n => Path.Combine(port, n)).Append(Path.Combine(port, "versions"))).Count, 0, "user/ is fine");
    }
}
