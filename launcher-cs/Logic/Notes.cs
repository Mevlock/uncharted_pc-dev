// SPDX-License-Identifier: GPL-3.0-or-later
namespace Uncharted.Logic;

/// <summary>The release notes this copy carries (notes/ in a package, docs/releases in a source tree): release_notes().</summary>
public static class Notes
{
    public static string? Dir(Paths p)
    {
        foreach (var d in new[] { Path.Combine(p.PortDir, "notes"), Path.Combine(p.PortDir, "docs", "releases") })
            if (Directory.Exists(d)) return d;
        return null;
    }

    /// <summary>[(version, Markdown)] of the newest notes, newest first; drafts left out.</summary>
    public static List<(string Version, string Text)> Read(Paths p, int limit = 5)
    {
        var dir = Dir(p);
        if (dir == null) return new();
        var found = Directory.EnumerateFiles(dir, "v*.md")
            .Where(f => !Path.GetFileName(f).ToUpperInvariant().Contains("DRAFT"))
            .Select(f => (v: Py.VersionTuple(Path.GetFileNameWithoutExtension(f)), f))
            .OrderByDescending(x => x.v, Comparer<List<long>>.Create(Py.CompareTuples))
            .ThenByDescending(x => x.f, StringComparer.Ordinal)
            .Take(limit);
        var notes = new List<(string, string)>();
        foreach (var (v, f) in found)
            try { notes.Add((string.Join('.', v), File.ReadAllText(f))); } catch (IOException) { }
        return notes;
    }
}
