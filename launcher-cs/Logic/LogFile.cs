// SPDX-License-Identifier: GPL-3.0-or-later
namespace Uncharted.Logic;

/// <summary>The launcher's own log (launcher.log) kept small: once it is over MaxBytes at a start it becomes
/// launcher.1.log (the one before is dropped), so neither the folder nor a report zip carries every old run.</summary>
public static class LogFile
{
    public const long MaxBytes = 1024 * 1024;

    public static void Rotate(string path, long maxBytes = MaxBytes)
    {
        try
        {
            var f = new FileInfo(path);
            if (!f.Exists || f.Length <= maxBytes) return;
            File.Move(path, Path.ChangeExtension(path, null) + ".1" + Path.GetExtension(path), true);
        }
        // (another launcher writing it this moment: the next start does it)
        catch (Exception e) when (e is IOException or UnauthorizedAccessException) { }
    }
}
