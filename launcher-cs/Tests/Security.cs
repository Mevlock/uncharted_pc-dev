// SPDX-License-Identifier: GPL-3.0-or-later
// The security and privacy review's checks (2026-11-27b): the user name and home folder out of the logs and the report
// zip, the shortcut without a script, folder names from game files, the switch journal, the page bridge. The same cases
// as tests/test_launcher_security.py where the Python launcher has the same code.
using System.IO.Compression;
using System.Text.Json.Nodes;
using Uncharted.Logic;

static partial class T
{
    /// <summary>A release file's address as the GitHub API gives it (DownloadRelease takes no other).</summary>
    static string ReleaseUrl => Versions.ReleaseDownloads + "v0.3.6.64/uncharted-windows-v0.3.6.64.zip";

    // ---------------- the user name and home folder (Privacy, scripts/privacy.py) ----------------
    static readonly Privacy Bob = new(new[] { @"C:\Users\Bob Smith", @"C:\Users\BOBSMI~1" }, "bob", "BOBS-PC", "%USERPROFILE%");

    static void TestPrivacyTakesTheHomeFolderOutInEveryForm()
    {
        Eq(Bob.Anonymise(@"Port: Uncharted 0.3.6.68 in C:\Users\Bob Smith\Downloads\uncharted-windows, starting u1"),
           @"Port: Uncharted 0.3.6.68 in %USERPROFILE%\Downloads\uncharted-windows, starting u1", "backslashes");
        Eq(Bob.Anonymise("saves c:/users/bob smith/Documents/x"), "saves %USERPROFILE%/Documents/x", "forward slashes, any case");
        Eq(Bob.Anonymise(@"{""user_dir"": ""C:\\Users\\Bob Smith\\Saved Games""}"), @"{""user_dir"": ""%USERPROFILE%\\Saved Games""}", "JSON");
        Eq(Bob.Anonymise(@"cache C:\Users\BOBSMI~1\AppData\Local\Temp"), @"cache %USERPROFILE%\AppData\Local\Temp", "8.3 form");
        Eq(Bob.Anonymise(@"in C:\Users\Bob Smith."), @"in %USERPROFILE%.", "at the end of a sentence");
        // (another folder that starts the same is no home folder; the user name as a word in it still goes)
        Eq(Bob.Anonymise(@"C:\Users\Bob Smithers\x"), @"C:\Users\<user> Smithers\x", "another folder that starts the same");
    }

    static void TestPrivacyTakesTheUserNameOutOnlyAsAFolderName()
    {
        Eq(Bob.Anonymise(@"D:\bob\Games\Uncharted"), @"D:\<user>\Games\Uncharted", "a folder named so");
        Eq(Bob.Anonymise(@"\\BOBS-PC\share\Uncharted"), @"\\<pc>\share\Uncharted", "the PC's name in a network path");
        Eq(Bob.Anonymise("bob's game, D:/bobby/x, Runtime: UserService initialized (user 1 logged in)"),
           "bob's game, D:/bobby/x, Runtime: UserService initialized (user 1 logged in)", "not in words or other names");
        var generic = new Privacy(new[] { @"C:\Users\user" }, "user", "PC", "%USERPROFILE%");
        Eq(generic.Anonymise(@"C:\Users\user\x and D:\Uncharted\user\cache"), @"%USERPROFILE%\x and D:\Uncharted\user\cache", "a generic account name stays");
        var root = new Privacy(new[] { @"C:\" }, null, null, "%USERPROFILE%");
        Eq(root.Anonymise(@"C:\Games"), @"C:\Games", "a drive root is no home folder");
    }

    static void TestTheShortcutIconComesFromThePlayersOwnBoxArt()
    {
        var game = Directory.CreateDirectory(P("icongame", "sce_sys")).Parent!.FullName;
        var px = new byte[64 * 64 * 3];
        for (int i = 0; i < px.Length; i += 3) { px[i] = 200; px[i + 1] = 150; px[i + 2] = 50; }
        File.WriteAllBytes(Path.Combine(game, "sce_sys", "icon0.png"), GameArt.Png(px, 64, 64));
        var ico = P("Uncharted.ico");
        True(ShortcutIcon.Write(game, ico), "made from icon0.png");
        var b = File.ReadAllBytes(ico);
        Eq($"{BitConverter.ToUInt16(b, 0)} {BitConverter.ToUInt16(b, 2)} {BitConverter.ToUInt16(b, 4)}", "0 1 6", "ICONDIR: an icon with six images");
        Eq($"{b[6]} {b[7]} {BitConverter.ToUInt16(b, 12)}", "0 0 32", "the first is 256x256 (0), 32-bit");
        int size16 = BitConverter.ToInt32(b, 6 + 16 * 5 + 8), at16 = BitConverter.ToInt32(b, 6 + 16 * 5 + 12);
        Eq((at16 + size16).ToString(), b.Length.ToString(), "the last image ends the file");
        var bmp = BitConverter.ToInt32(b, 6 + 12);
        Eq($"{BitConverter.ToInt32(b, bmp)} {BitConverter.ToInt32(b, bmp + 4)} {BitConverter.ToInt32(b, bmp + 8)}", "40 256 512", "BITMAPINFOHEADER, height doubled");
        Eq($"{b[bmp + 40]} {b[bmp + 41]} {b[bmp + 42]} {b[bmp + 43]}", "50 150 200 255", "BGRA, opaque");
        True(!ShortcutIcon.Write(P("nogame"), P("none.ico")) && !File.Exists(P("none.ico")), "no box art: no icon");
    }

    static void TestPrivacyMasksNamesInACrashDump()
    {
        // (a dump keeps its layout: same length, the names as "_" in UTF-16 and in single bytes, any case)
        var text = @"C:\Users\BOB\x" + "\0" + @"\\bobs-pc\s";
        var wide = System.Text.Encoding.Unicode.GetBytes(@"C:\Users\Bob\AppData");
        var data = System.Text.Encoding.ASCII.GetBytes(text).Concat(wide).ToArray();
        var length = data.Length;
        Bob.Mask(data);
        Eq(data.Length.ToString(), length.ToString(), "the same length");
        var narrow = System.Text.Encoding.ASCII.GetString(data, 0, text.Length);
        Eq(narrow, @"C:\Users\___\x" + "\0" + @"\\_______\s", "single bytes, any case, the PC's name too");
        Eq(System.Text.Encoding.Unicode.GetString(data, text.Length, wide.Length), @"C:\Users\___\AppData", "UTF-16");
        var generic = new Privacy(new[] { @"C:\Users\user" }, "user", null, "%USERPROFILE%");
        var g = System.Text.Encoding.ASCII.GetBytes(@"C:\Users\user\x");
        generic.Mask(g);
        Eq(System.Text.Encoding.ASCII.GetString(g), @"C:\Users\user\x", "a generic account name stays");
    }

    static void TestTheLogHeaderHasNoHomeFolder()
    {
        var home = Environment.GetFolderPath(Environment.SpecialFolder.UserProfile);
        var port = Directory.CreateDirectory(P("port")).FullName;
        var p = new Paths(port, new Dictionary<string, string> { ["BB_DATA_DIR"] = port });
        var s = new JsonObject { ["user_dir"] = Path.Combine(home, "Saved Games", "Uncharted"), ["start"] = "u1" };
        var header = GameEnv.LogHeader(p, s, "0.3.6.68");
        True(!header.Contains(home, StringComparison.OrdinalIgnoreCase), "no home folder: " + header);
        True(header.Contains(@"%USERPROFILE%\Saved Games\Uncharted"), "the placeholder: " + header);
        var w = new StringWriter();
        GameEnv.WriteLogText(w, $"Runtime: controls from {home}\\input.ini\n");
        True(!w.ToString().Contains(home, StringComparison.OrdinalIgnoreCase) && w.ToString().Contains("%USERPROFILE%"), "a game line: " + w);
    }

    static void TestTheReportZipHasNoHomeFolderNorPicturePaths()
    {
        var home = Environment.GetFolderPath(Environment.SpecialFolder.UserProfile);
        var port = Directory.CreateDirectory(P("port")).FullName;
        var p = new Paths(port, new Dictionary<string, string> { ["BB_DATA_DIR"] = port });
        Directory.CreateDirectory(p.UserDir);
        File.WriteAllText(Path.Combine(p.UserDir, "last_run.log"), $"Port: Uncharted in {home}\\Desktop\\uc\nSettings: {home.Replace('\\', '/')}/x/bbport.ini\n");
        var settings = new JsonObject
        {
            ["game_dir"] = Path.Combine(home, "Games", "CUSA02343"), ["art_u1"] = Path.Combine(home, "Pictures", "drake.png"), ["art_u2"] = "",
            ["art_crops"] = new JsonObject { ["u1"] = new JsonObject { ["zoom"] = 1.5 } }, ["window_place"] = new JsonObject { ["x"] = 10 },
        };
        p.ConfigFile = Path.Combine(port, "launcher_settings.json");
        File.WriteAllText(p.ConfigFile, settings.ToJsonString());
        var launcherLog = Path.Combine(port, "launcher.log");
        File.WriteAllText(launcherLog, $"launcher data: {home}\\AppData\\Local\\Uncharted\\launcher\n");
        var zipPath = Report.Make(p, new JsonObject(), "0.3.6.68", launcherLog, 0, P("out"));
        using var zip = ZipFile.OpenRead(zipPath);
        foreach (var e in zip.Entries)
        {
            var text = new StreamReader(e.Open()).ReadToEnd();
            True(!text.Contains(home, StringComparison.OrdinalIgnoreCase) && !text.Contains(home.Replace('\\', '/'), StringComparison.OrdinalIgnoreCase)
                 && !text.Contains(home.Replace("\\", "\\\\"), StringComparison.OrdinalIgnoreCase), $"{e.Name}: no home folder: {text}");
        }
        var json = JsonNode.Parse(new StreamReader(zip.GetEntry("launcher_settings.json")!.Open()).ReadToEnd())!.AsObject();
        Eq((string?)json["art_u1"], "(a picture of your own)", "the picture's path left out");
        Eq((string?)json["art_u2"], "", "no picture: as it was");
        True(!json.ContainsKey("window_place"), "no window place");
        Eq((double?)json["art_crops"]?["u1"]?["zoom"], 1.5, "the crops kept");
        True(((string?)json["game_dir"])!.StartsWith(@"%USERPROFILE%\Games"), "the game folder with the placeholder");
        True(new StreamReader(zip.GetEntry("system.txt")!.Open()).ReadToEnd().StartsWith("Port: 0.3.6.68 in "), "system.txt");
    }

    // ---------------- the Desktop shortcut (ShellLink, create_shortcut) ----------------
    static void TestAFolderNameThatWouldBeCodeInAScriptIsOnlyAName()
    {
        if (!OperatingSystem.IsWindows()) return;
        var name = $"uc_shortcut_ran_{Environment.ProcessId}.txt";
        var marker = Path.Combine(Environment.CurrentDirectory, name);   // (where PowerShell would make it: a folder name holds no path)
        // PowerShell would run "$(...)" in a double-quoted string and end a single-quoted one at ’ (U+2019)
        var odd = Directory.CreateDirectory(P($"Drake’s $(ni {name}) x';y `z")).FullName;
        var target = Path.Combine(odd, "Uncharted.exe");
        File.WriteAllText(target, "");
        var link = P("Uncharted.lnk");
        ShellLink.Create(link, target, "", odd, target, 0);
        var (t, a, w, i) = ShellLink.Read(link);
        Eq(t, target, "target"); Eq(a, "", "arguments"); Eq(w, odd, "working folder"); Eq(i, target, "icon");
        True(!File.Exists(marker), "nothing ran");
    }

    // ---------------- folder names from game files (param.sfo TITLE_ID) ----------------
    /// <summary>A param.sfo with these string values (tests/test_launcher_cs_env.py sfo).</summary>
    static byte[] SfoBytes(Dictionary<string, string> values)
    {
        var keys = new List<byte>(); var data = new List<byte>(); var entries = new List<(int k, int len, int cap, int off)>();
        foreach (var (name, value) in values)
        {
            var raw = System.Text.Encoding.UTF8.GetBytes(value).Append((byte)0).ToArray();
            var size = (raw.Length + 3) / 4 * 4;
            entries.Add((keys.Count, raw.Length, size, data.Count));
            keys.AddRange(System.Text.Encoding.ASCII.GetBytes(name)); keys.Add(0);
            data.AddRange(raw); data.AddRange(new byte[size - raw.Length]);
        }
        while (keys.Count % 4 != 0) keys.Add(0);
        int keyOff = 20 + 16 * entries.Count;
        var o = new List<byte>(new byte[] { 0, (byte)'P', (byte)'S', (byte)'F' });
        foreach (var v in new[] { 0x101, keyOff, keyOff + keys.Count, entries.Count }) o.AddRange(BitConverter.GetBytes(v));
        foreach (var (k, len, cap, off) in entries)
        {
            o.AddRange(BitConverter.GetBytes((ushort)k)); o.AddRange(BitConverter.GetBytes((ushort)0x0204));
            o.AddRange(BitConverter.GetBytes(len)); o.AddRange(BitConverter.GetBytes(cap)); o.AddRange(BitConverter.GetBytes(off));
        }
        return o.Concat(keys).Concat(data).ToArray();
    }

    static string GameFolderWith(string name, string? titleId)
    {
        var folder = Directory.CreateDirectory(P(name)).FullName;
        File.WriteAllText(Path.Combine(folder, "eboot.bin"), "");
        if (titleId != null)
        {
            Directory.CreateDirectory(Path.Combine(folder, "sce_sys"));
            File.WriteAllBytes(Path.Combine(folder, "sce_sys", "param.sfo"), SfoBytes(new() { ["TITLE"] = "Uncharted", ["TITLE_ID"] = titleId, ["APP_VER"] = "01.02" }));
        }
        return folder;
    }

    static void TestOnlyARealTitleIdNamesTheSavesFolder()
    {
        Eq(GameFiles.Info(GameFolderWith("real", "CUSA02343"))!.Id, "CUSA02343", "a real title id");
        foreach (var bad in new[] { @"..\..\..\Somewhere", @"C:\Users\X\Documents", "CUSA0234*", "../x", "cusa02343", "CUSA023431" })
        {
            var folder = GameFolderWith("game " + bad.Length + bad.GetHashCode().ToString("x"), bad);
            var info = GameFiles.Info(folder)!;
            Eq(info.Id, GameFiles.FolderId(Path.GetFileName(folder)), $"{bad}: the folder's name instead");
            var user = P("saves");
            var dir = Saves.SavedataDir(new Paths(P("port"), new Dictionary<string, string>()), new JsonObject { ["game_dir"] = folder, ["user_dir"] = user }, "u1")!;
            Eq(Path.GetDirectoryName(dir), Path.Combine(user, "savedata", "1"), $"{bad}: right inside savedata/1");
        }
        Eq(GameFiles.FolderId("Game [EU] *?"), "Game__EU____", "a folder name as an id");
        Eq(GameFiles.Info(GameFolderWith("no sfo here", null))!.Id, "no_sfo_here", "no param.sfo");
        // (the shader cache's folders are looked up by the id: no wildcard reaches the search)
        Directory.CreateDirectory(P("port", "user", "cache", "CUSA02343-0102"));
        Eq(Shaders.CacheDirs(new Paths(P("port"), new Dictionary<string, string>()), new JsonObject { ["game_dir"] = GameFolderWith("wild", "CUSA*") }, "u1").Count, 0, "no cache");
    }

    // ---------------- trophy packs (Trophies.ReadTrp, trophies.py read_trp) ----------------
    static byte[] TrpHeader(uint count, uint size, int extra)
    {
        var d = new byte[0x60 + extra];
        void BE(int at, uint v) { d[at] = (byte)(v >> 24); d[at + 1] = (byte)(v >> 16); d[at + 2] = (byte)(v >> 8); d[at + 3] = (byte)v; }
        BE(0, 0xDCA24D00); BE(16, count); BE(20, size);
        return d;
    }

    static void TestABrokenTrophyPackIsAnErrorNotAnEndlessLoop()
    {
        foreach (var (count, size) in new (uint, uint)[] { (0xFFFFFFFF, 0), (0xFFFFFFFF, 64), (2, 51), (3, 64) })
        {
            var data = TrpHeader(count, size, 2 * 64);
            var t = Task.Run(() => Throws<InvalidDataException>(() => Trophies.ReadTrp(data, "trophy01.trp"), $"{count} x {size}"));
            True(t.Wait(5000), $"{count} x {size}: ends");
            t.GetAwaiter().GetResult();
        }
        // an entry past the file's end (an offset that would wrap round included) is left out, the pack still read
        foreach (var offset in new ulong[] { 0x1000, ulong.MaxValue - 4 })
        {
            var d = TrpHeader(1, 64, 64);
            System.Text.Encoding.ASCII.GetBytes("TROPCONF.ESFM").CopyTo(d, 0x60);
            for (int b = 0; b < 8; b++) { d[0x60 + 32 + b] = (byte)(offset >> (56 - 8 * b)); d[0x60 + 40 + b] = (byte)(16UL >> (56 - 8 * b)); }
            Eq(Trophies.ReadTrp(d, "trophy01.trp").Count, 0, $"offset {offset:x}: left out");
        }
    }

    // ---------------- the switch journal (RepairInterrupted) ----------------
    static void WriteJournal(string target, JsonObject j)
    {
        Directory.CreateDirectory(Path.Combine(target, "versions"));
        File.WriteAllText(Path.Combine(target, "versions", Versions.JournalName), j.ToJsonString());
    }

    static void TestACraftedSwitchJournalMovesNothing()
    {
        var documents = Directory.CreateDirectory(P("Documents")).FullName;
        File.WriteAllText(Path.Combine(documents, "letter.txt"), "mine");
        var elsewhere = P("elsewhere");
        var cases = new (string what, Func<string, JsonObject> journal)[]
        {
            ("a name outside", t => new() { ["source"] = elsewhere, ["backup"] = Path.Combine(t, "versions", "0.3.6.65"), ["incoming"] = new JsonArray(@"..\Documents"), ["leaving"] = new JsonArray() }),
            ("a full path as a name", t => new() { ["source"] = elsewhere, ["backup"] = Path.Combine(t, "versions", "0.3.6.65"), ["incoming"] = new JsonArray(), ["leaving"] = new JsonArray(documents) }),
            ("the saves folder", t => new() { ["source"] = elsewhere, ["backup"] = Path.Combine(t, "versions", "0.3.6.65"), ["incoming"] = new JsonArray("user"), ["leaving"] = new JsonArray() }),
            ("a backup outside versions", t => new() { ["source"] = elsewhere, ["backup"] = documents, ["incoming"] = new JsonArray(), ["leaving"] = new JsonArray("letter.txt") }),
            ("the installation as the source", t => new() { ["source"] = t, ["backup"] = Path.Combine(t, "versions", "0.3.6.65"), ["incoming"] = new JsonArray("bin"), ["leaving"] = new JsonArray() }),
            ("no lists", t => new() { ["source"] = elsewhere, ["backup"] = Path.Combine(t, "versions", "0.3.6.65") }),
        };
        foreach (var (what, journal) in cases)
        {
            SetUpInstall();
            var before = Tree(install); var docs = Tree(documents);
            WriteJournal(install, journal(install));
            var msg = Versions.RepairInterrupted(install);
            True(msg != null && msg.Contains("was not used"), $"{what}: said: {msg}");
            TreeEq(Tree(documents), docs, $"{what}: the documents untouched");
            True(!Directory.Exists(elsewhere), $"{what}: nothing moved out");
            var now = Tree(install).Where(kv => !kv.Key.StartsWith("versions/")).ToDictionary(kv => kv.Key, kv => kv.Value);
            TreeEq(now, before, $"{what}: the installation untouched");
            True(!Versions.SwitchStuck(install), $"{what}: no longer blocks switches");
            True(Directory.EnumerateFiles(Path.Combine(install, "versions"), Versions.JournalName + ".refused-*").Any(), $"{what}: kept aside");
            Versions.RemoveTree(install, true);
        }
    }

    // ---------------- the page's "set" (PageSettings) ----------------
    static void TestThePageSetsOnlyItsOwnSettings()
    {
        // every key the page's rows set (app.js, music.js) is taken, with a value as the row sends it
        var ui = Path.GetFullPath(Path.Combine(AppContext.BaseDirectory, "..", "..", "..", "..", "ui"));
        var js = string.Concat(new[] { "app.js", "music.js", "pages.js", "help.js" }.Select(f => File.ReadAllText(Path.Combine(ui, f))));
        var keys = System.Text.RegularExpressions.Regex.Matches(js, @"(?:lsToggle|lsSlider|lsText|lsFolder)\(\w+, '(\w+)'|setLs\('(\w+)'|cmd\('set', \{ key: '(\w+)'")
            .Select(m => m.Groups[1].Success ? m.Groups[1].Value : m.Groups[2].Success ? m.Groups[2].Value : m.Groups[3].Value)
            .Where(k => k != "portable" && !Store.ByLauncher.ContainsKey(k)).ToHashSet();
        True(keys.Count > 15, $"the page's keys found: {keys.Count} in {ui}");
        var known = PageSettings.Keys.ToHashSet();
        foreach (var k in keys) True(known.Contains(k) || k == "game_dir_", $"{k}: a page row's key is taken");
        True(PageSettings.Accept("mouse_sensitivity", JsonValue.Create("2.80"), out _), "a slider's text");
        True(PageSettings.Accept("walk_speed", JsonValue.Create("65"), out _), "a percent");
        True(PageSettings.Accept("rail_wide", JsonValue.Create(true), out _), "a toggle");
        True(PageSettings.Accept("start", JsonValue.Create("u2"), out _), "a game");
        True(PageSettings.Accept("game_dir_u3", JsonValue.Create(@"D:\Games\CUSA02343"), out _), "a typed folder");
        True(PageSettings.Accept("user_dir", JsonValue.Create(""), out _), "an emptied folder");
        True(PageSettings.Accept("key_bindings", new JsonObject { ["jump"] = "Space|J" }, out _), "bindings");
        True(PageSettings.Accept("extra_env", JsonValue.Create("BB_FPS_LOG=1 BB_X=2"), out _), "variables");
        // and nothing else
        foreach (var (k, v) in new (string, JsonNode?)[]
        {
            ("art_u1", JsonValue.Create(@"C:\Windows\win.ini")), ("window_place", new JsonObject()), ("whatever", JsonValue.Create(1)),
            ("game_dir", JsonValue.Create(@"..\x")), ("game_dir", JsonValue.Create(1)), ("start", JsonValue.Create("calc")),
            ("mouse_sensitivity", JsonValue.Create("1e9")), ("rail_wide", JsonValue.Create("yes")), ("extra_env", JsonValue.Create("A=1\nB=2")),
            ("key_bindings", new JsonObject { ["jump"] = new JsonObject() }), ("launcher_text_size", JsonValue.Create("huge")),
        })
            True(!PageSettings.Accept(k, v, out var why) && why != null, $"{k} = {v?.ToJsonString()}: refused");
    }

    // ---------------- settings.json written by hand (ParseObject) ----------------
    static void TestARepeatedKeyInTheSettingsTakesItsLastValue()
    {
        var o = LauncherSettings.ParseObject("{\"start\": \"u1\", \"art_crops\": {\"u1\": 1, \"u1\": 2}, \"start\": \"u3\"}");
        Eq((string?)o["start"], "u3", "the last one");
        Eq((int?)o["art_crops"]?["u1"], 2, "nested too");
        Eq(o.Count, 2, "once each");
        Throws<System.Text.Json.JsonException>(() => LauncherSettings.ParseObject("[1]"), "no object");
        var port = Directory.CreateDirectory(P("port")).FullName;
        File.WriteAllText(Path.Combine(port, "launcher_settings.json"), "{\"user_dir\": \"\", \"user_dir\": \"D:\\\\saves\", \"start\": \"u2\", \"start\": \"u3\"}");
        var p = new Paths(port, new Dictionary<string, string> { ["BB_DATA_DIR"] = port });
        Eq(LauncherData.PeekUserDir(p.ConfigFile), @"D:\saves", "peeked");
        Eq(GameFiles.Str(LauncherSettings.Load(p).S, "start"), "u3", "the launcher starts with it");
    }

    // ---------------- launcher.log (LogFile) ----------------
    static void TestTheLauncherLogIsKeptSmall()
    {
        var log = P("launcher.log");
        File.WriteAllText(log, "small");
        LogFile.Rotate(log, 100);
        Eq(File.ReadAllText(log), "small", "small: kept");
        File.WriteAllText(log, new string('x', 200));
        LogFile.Rotate(log, 100);
        True(!File.Exists(log) && File.ReadAllText(P("launcher.1.log")).Length == 200, "over the size: launcher.1.log");
    }

    // ---------------- shortcuts.vdf (Steam) ----------------
    static void TestABrokenShortcutsFileIsNeverWritten()
    {
        var vdf = P("shortcuts.vdf");
        var deep = new List<byte>();
        for (int i = 0; i < 5000; i++) { deep.Add(0); deep.Add((byte)'a'); deep.Add(0); }
        foreach (var bad in new[] { new byte[] { 0, (byte)'s', 0, 2, (byte)'n', 0, 1, 2 }, new byte[] { 0, (byte)'s', 0, 7, (byte)'n', 0, 1 }, deep.ToArray() })
        {
            File.WriteAllBytes(vdf, bad);
            Throws<InvalidDataException>(() => Steam.AddShortcut(vdf, "Uncharted", @"C:\uc\Uncharted.exe", @"C:\uc", "", "--play"), "refused");
            True(File.ReadAllBytes(vdf).SequenceEqual(bad), "the file as it was");
        }
    }

    static void TestOtherShortcutsBytesAndTheFirstBackupStay()
    {
        var vdf = P("shortcuts.vdf");
        // another program's entry with a name that is no UTF-8 (Latin-1 "é")
        var other = new List<byte> { 0 }; other.AddRange("shortcuts"u8.ToArray()); other.Add(0);
        other.Add(0); other.Add((byte)'0'); other.Add(0);
        other.Add(1); other.AddRange("AppName"u8.ToArray()); other.Add(0); other.AddRange(new byte[] { (byte)'C', 0xE9, (byte)'z' }); other.Add(0);
        other.Add(1); other.AddRange("Exe"u8.ToArray()); other.Add(0); other.AddRange("\"C:\\o.exe\""u8.ToArray()); other.Add(0);
        other.Add(8); other.Add(8); other.Add(8);
        File.WriteAllBytes(vdf, other.ToArray());
        Steam.AddShortcut(vdf, "Uncharted", @"C:\uc\Uncharted.exe", @"C:\uc", "", "--play");
        var data = File.ReadAllBytes(vdf);
        True(data.AsSpan().IndexOf(new byte[] { (byte)'C', 0xE9, (byte)'z', 0 }) >= 0, "the other entry's bytes as they were");
        True(File.ReadAllBytes(vdf + ".bak").SequenceEqual(other), "the backup: the file before");
        Steam.AddShortcut(vdf, "Uncharted", @"C:\uc\Uncharted.exe", @"C:\uc", "x", "--play");
        True(File.ReadAllBytes(vdf + ".bak").SequenceEqual(other), "a second add keeps the first backup");
    }

    // ---------------- downloads (DownloadRelease) ----------------
    static void TestOnlyTheReleasesFilesAreDownloaded()
    {
        foreach (var url in new[] { "https://example/release.zip", "http://github.com/Mevlock/uncharted_pc-dev/releases/download/v1/a.zip",
                                    "https://github.com/someone/else/releases/download/v1/a.zip", "file:///C:/x.zip" })
        {
            var e = Throws<IOException>(() => Versions.DownloadRelease(url, P("uncharted-update"), _ => { }, () => new MemoryStream(new byte[] { 1 }), 1).GetAwaiter().GetResult(), url);
            True(e.Message.Contains("not a file of the port's releases"), url + ": " + e.Message);
        }
        Eq(Versions.ReleaseDownloads, "https://github.com/Mevlock/uncharted_pc-dev/releases/download/", "the prefix");
    }

    // ---------------- FSR 4 tools (Fsr4Tools) ----------------
    static void TestAPackageRunsOnlyItsOwnTools()
    {
        var port = Directory.CreateDirectory(P("port")).FullName;
        File.WriteAllText(Path.Combine(port, "Uncharted.exe"), "");   // (a package)
        var p = new Paths(port, new Dictionary<string, string>());
        Eq(Upscalers.Fsr4Tools(p), (string?)null, "no bin: none, never C:\\msys64");
        Directory.CreateDirectory(Path.Combine(port, "bin"));
        File.WriteAllText(Path.Combine(port, "bin", "spirv-cross.exe"), ""); File.WriteAllText(Path.Combine(port, "bin", "glslangValidator.exe"), "");
        Eq(Upscalers.Fsr4Tools(p), Path.Combine(port, "bin"), "its own bin");
    }
}
