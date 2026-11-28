// SPDX-License-Identifier: GPL-3.0-or-later
// The security and privacy review's checks (2026-11-27b): the user name and home folder out of the logs and the report
// zip, the shortcut without a script, folder names from game files, the switch journal, the page bridge. The same cases
// as tests/test_launcher_security.py where the Python launcher has the same code.
using System.IO.Compression;
using System.Text.Json.Nodes;
using Uncharted.Logic;

static partial class T
{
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
}
