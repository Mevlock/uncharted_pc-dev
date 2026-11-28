// SPDX-License-Identifier: GPL-3.0-or-later
// From the Triforce launcher (git.triforceproject.com/triforce/source, launcher/App/Log.cs, GPL-3.0-or-later),
// adapted for the Uncharted launcher; our changes are marked (Uncharted).
namespace Uncharted.Launcher;

/// <summary>A plain text log beside the launcher's data (launcher.log). Never throws.</summary>
public static class Log
{
    static readonly object gate = new();
    static string? filePath;
    /// <summary>(Uncharted) set at the start: a log over 1 MB becomes launcher.1.log first (LogFile.Rotate)</summary>
    public static string? FilePath
    {
        get => filePath;
        set { if (value != null) Uncharted.Logic.LogFile.Rotate(value); filePath = value; }
    }

    public static void Write(string line)
    {
        try
        {
            lock (gate)
            {
                var s = DateTime.Now.ToString("yyyy-MM-dd HH:mm:ss.fff") + "  " + line + Environment.NewLine;
                if (FilePath != null) File.AppendAllText(FilePath, s);
                else Console.Error.Write(s);
            }
        }
        catch { }
    }
}
