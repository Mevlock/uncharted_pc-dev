// SPDX-License-Identifier: GPL-3.0-or-later
// Advanced > Updates and versions, and the update offer (uncharted_launcher.py check_update / offer_update /
// install_update / build_versions / change_version / remove_backups), with the same safety rules.
using System.Diagnostics;
using System.Text.Json.Nodes;
using Uncharted.Logic;

namespace Uncharted.Launcher;

public sealed partial class Backend
{
    JsonArray? releases;
    bool releasesLoading, updating;
    long? backupsMb;
    (string Version, string? Url, string Page, string Body)? updateOffer;

    string Installed => Versions.InstalledRelease(paths.PortDir, version);
    bool Offline => Environment.GetEnvironmentVariable("UNCHARTED_OFFLINE") == "1";

    void RegisterVersions()
    {
        On("versions.load", _ =>
        {
            SendVersions(null);
            if (releases != null || releasesLoading || Offline) return;
            releasesLoading = true;
            try
            {
                var r = Versions.GithubJson((string)Tables.Launcher["releases_list_api"]!).GetAwaiter().GetResult();
                releases = r as JsonArray ?? throw new IOException("unexpected answer from GitHub");
                SendVersions(null);
            }
            catch (IOException e) { SendVersions(("Could not load the list of versions: " + e.Message, "muted")); }
            finally { releasesLoading = false; }
        });
        On("versions.change", m =>
        {
            var name = (string?)m["name"] ?? "";
            bool test; lock (gate) test = ls.On("show_test_builds");
            if (name.Length == 0 || name == Installed) { SendVersions(("Choose another version in the list first.", "muted")); return; }
            var choice = releases != null ? Versions.ReleaseChoices(releases, test).FirstOrDefault(c => c.Name == name) : null;
            // A release kept in versions/ comes back from there, without a download: only one that says it is this release.
            var backup = Versions.VersionBackups(paths.VersionsDir).FirstOrDefault(b => Versions.ReleaseName(b.Path) == name).Path;
            if (choice == null && backup == null) return;
            AskChange(name, choice?.Url, choice?.Page, backup);
        });
        On("versions.back", m =>
        {
            var path = (string?)m["path"] ?? (string?)m["ctx"] ?? "";
            if ((string?)m["id"] == "no") return;
            if ((string?)m["id"] == "log") { Go("log"); return; }
            var b = Versions.VersionBackups(paths.VersionsDir).FirstOrDefault(x => string.Equals(x.Path, path, StringComparison.OrdinalIgnoreCase));
            if (b.Path == null) return;
            if ((string?)m["id"] == "yes") { ChangeVersion(b.Version, null, null, b.Path); return; }
            AskChange(b.Version, null, null, b.Path);
        });
        On("versions.confirm", m =>
        {
            if ((string?)m["id"] != "yes" || pendingChange is not { } c) return;
            pendingChange = null;
            ChangeVersion(c.Version, c.Url, c.Page, c.Backup);
        });
        On("versions.remove", m =>
        {
            if (updating || RefusePlayerFolders(new[] { paths.VersionsDir })) return;
            backupsMb ??= Versions.FolderSize(paths.VersionsDir) >> 20;
            if ((string?)m["id"] != "yes")
            {
                Ask("Remove backups", $"Delete the kept versions? This frees {backupsMb} MB. The installed version stays as it is; going back to another one then needs a download.",
                    "versions.remove", new[] { ("yes", "Remove", true), ("no", "Cancel", false) });
                return;
            }
            try { Versions.RemoveBackups(paths.VersionsDir); SendVersions(($"Backups removed: {backupsMb} MB freed.", "muted")); backupsMb = 0; }
            catch (Exception e) when (e is IOException or UnauthorizedAccessException) { backupsMb = null; SendVersions(("Could not remove the backups: " + e.Message, "error")); }
        });
        On("noop", _ => { });
        On("update.check", m => CheckUpdate((bool?)m["manual"] ?? false));
        On("update.install", m =>
        {
            if (updateOffer is not { } u) return;
            if ((string?)m["id"] != "yes")
            {
                if (run != null) { Toast("Close the game before updating."); return; }
                if (!paths.Frozen || u.Url == null) { OpenUrl(u.Page); return; }
                Ask("Update", $"Install version {u.Version} now? The launcher closes, installs it and opens again. Saves and settings are kept.",
                    "update.install", new[] { ("yes", "Install", true), ("no", "Cancel", false) });
                return;
            }
            InstallUpdate(u.Version, u.Url!, u.Page);
        });
        On("update.notes", _ =>
        {
            if (updateOffer is not { } u) return;
            if (u.Body.Length > 0) SendNotes(new() { (u.Version, u.Body) }, false); else OpenUrl(u.Page);
        });
    }

    (string Version, string? Url, string? Page, string? Backup)? pendingChange;

    void AskChange(string name, string? url, string? page, string? backup)
    {
        if (run != null) { Toast("Close the game before changing the version."); return; }
        if (updating) return;
        if (!paths.Frozen) { OpenUrl(page ?? (string)Tables.Launcher["releases_page"]!); return; }   // a source tree changes versions with git
        if (RefusePlayerFolders(Versions.ProgramFiles.Select(n => Path.Combine(paths.PortDir, n)).Append(paths.VersionsDir))) return;
        var text = $"Change to version {name}? The launcher closes, changes the version and opens again. Saves, settings and the shader cache are kept. Version {Installed} is kept in the versions folder, so you can come back to it.\n\nThis version may prepare its shaders once more.";
        if (Py.CompareTuples(Py.VersionTuple(name), Versions.FirstSwitch) < 0)
            text += $"\n\nVersion {name} has no version choice: its Update button brings you back to the newest version.";
        pendingChange = (name, url, page, backup);
        Ask("Change version", text, "versions.confirm", new[] { ("yes", "Change version", true), ("no", "Cancel", false) });
    }

    bool RefusePlayerFolders(IEnumerable<string> roots)
    {
        List<string> inside;
        lock (gate) inside = Versions.FoldersInside(ls.S, roots);
        if (inside.Count == 0) return false;
        Ask("Version", $"This folder is inside the port's program files or its versions folder, which a version change moves and Remove backups deletes: {inside[0]}. Move it somewhere else and choose it again in the launcher first.",
            "noop", new[] { ("ok", "OK", true) });
        return true;
    }

    /// <summary>change_version: the release comes from the download or the backup; a copy of this launcher outside the
    /// installation does the switch once this window has closed.</summary>
    void ChangeVersion(string name, string? url, string? page, string? backup)
    {
        if (run != null) { Toast("Close the game before changing the version."); return; }
        if (updating) return;
        updating = true;
        SendVersions(($"{(backup != null ? "Getting" : "Downloading")} version {name}…", "gold"));
        try
        {
            var source = backup ?? Versions.DownloadRelease(url!, paths.UpdateDir, p => SendVersions(($"Downloading version {name}… {p}%", "gold"))).GetAwaiter().GetResult();
            var helper = Path.Combine(paths.UpdateDir, "switcher");
            Versions.RemoveTree(helper, true);
            Directory.CreateDirectory(helper);
            var self = Environment.ProcessPath!;
            File.Copy(self, Path.Combine(helper, Path.GetFileName(self)), true);
            if (run != null) throw new IOException("Close the game before changing the version.");
            Process.Start(new ProcessStartInfo(Path.Combine(helper, Path.GetFileName(self)))
            {
                ArgumentList = { "--switch-version", paths.PortDir, source, Installed, Environment.ProcessId.ToString() },
                WorkingDirectory = helper, UseShellExecute = false, CreateNoWindow = true,
            });
            RequestClose();
        }
        catch (Exception e)
        {
            Versions.RemoveTree(paths.UpdateDir, true);
            updating = false;
            SendVersions(("Could not change the version: " + e.Message, "error"));
        }
    }

    /// <summary>The Version row: the list (test builds with the switch on), the kept backups, a note.</summary>
    void SendVersions((string Text, string Kind)? note)
    {
        bool test; lock (gate) test = ls.On("show_test_builds");
        var installed = Installed;
        var list = new JsonArray();
        if (releases != null)
            foreach (var c in Versions.ReleaseChoices(releases, test))
                list.Add(new JsonObject { ["name"] = c.Name, ["test"] = c.Test, ["installed"] = c.Name == installed });
        var kept = new JsonArray();
        foreach (var (v, p) in Versions.VersionBackups(paths.VersionsDir).Where(b => b.Version != installed && b.Version != Versions.BackupFolderName(installed)).Take(Versions.KeepBackups))
            kept.Add(new JsonObject { ["version"] = v, ["path"] = p });
        var any = kept.Count > 0 || !Versions.FolderEmpty(paths.VersionsDir);
        if (any) backupsMb ??= Versions.FolderSize(paths.VersionsDir) >> 20;
        Send(new JsonObject
        {
            ["t"] = "versions", ["installed"] = installed, ["list"] = list, ["loading"] = releasesLoading, ["kept"] = kept,
            ["removable"] = any, ["mb"] = any ? backupsMb : null, ["note"] = note?.Text, ["kind"] = note?.Kind, ["updating"] = updating,
        });
    }

    void CheckUpdate(bool manual)
    {
        if (Offline) return;
        try
        {
            var r = Versions.GithubJson((string)Tables.Launcher["releases_api"]!).GetAwaiter().GetResult() as JsonObject
                    ?? throw new IOException("unexpected answer from GitHub");
            var tag = (string?)r["tag_name"] ?? "";
            var v = string.Join('.', Py.VersionTuple(tag));
            if (Py.CompareTuples(Py.VersionTuple(v), Py.VersionTuple(version)) > 0)
            {
                updateOffer = (v, Versions.ReleaseZip(r), (string?)r["html_url"] ?? (string)Tables.Launcher["releases_page"]!, (string?)r["body"] ?? "");
                Send(new JsonObject { ["t"] = "update", ["version"] = v });
            }
            else if (manual) Toast($"You have the latest version ({version}).", "gold");
        }
        catch (IOException e) { if (manual) Toast("Could not check for updates: " + e.Message, "error"); }
    }

    void InstallUpdate(string v, string url, string page)
    {
        if (updating) return;
        if (run != null) { Toast("Close the game before updating."); return; }
        updating = true;
        try
        {
            var dir = Versions.DownloadRelease(url, paths.UpdateDir, p => Send(new JsonObject { ["t"] = "update", ["version"] = v, ["progress"] = p })).GetAwaiter().GetResult();
            if (run != null) throw new IOException("Close the game before updating.");
            // The new release's own installer copies it over this installation once this one has closed.
            Process.Start(new ProcessStartInfo(Path.Combine(dir, "Uncharted.exe"))
            {
                ArgumentList = { "--install-update", paths.PortDir, Environment.ProcessId.ToString() },
                WorkingDirectory = dir, UseShellExecute = false, CreateNoWindow = true,
            });
            RequestClose();
        }
        catch (Exception e)
        {
            Versions.RemoveTree(paths.UpdateDir, true);
            updating = false;
            Send(new JsonObject { ["t"] = "update", ["version"] = v });
            Toast("Update failed: " + e.Message, "error");
        }
    }

    /// <summary>After a start that failed before the game ran: the offer to go back to the version used before.</summary>
    void OfferRollback()
    {
        var b = Versions.VersionBackups(paths.VersionsDir).FirstOrDefault(x => x.Version != Installed);
        if (b.Path == null || !paths.Frozen) return;
        Ask("The game didn't start", $"Version {Installed} stopped before the game ran. Go back to {b.Version}, the version you used before? Your saves and settings stay as they are.",
            "versions.back", new[] { ("yes", $"Back to {b.Version}", true), ("log", "Open the log", false), ("no", "Not now", false) }, b.Path);
    }
}
