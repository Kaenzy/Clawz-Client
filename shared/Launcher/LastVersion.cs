using System.IO;

namespace ClawzLauncher;

/// <summary>The version played last, in %LOCALAPPDATA%\Clawz\launcher.cfg.</summary>
internal static class LastVersion
{
    private const string Key = "version=";
    private static readonly string FilePath = Path.Combine(
        Environment.GetFolderPath(Environment.SpecialFolder.LocalApplicationData), "Clawz", "launcher.cfg");

    internal static string? Read()
    {
        try { return File.ReadLines(FilePath).FirstOrDefault(line => line.StartsWith(Key, StringComparison.Ordinal))?[Key.Length..].Trim(); }
        catch (Exception ex) when (ex is IOException or UnauthorizedAccessException) { return null; }
    }

    internal static void Write(string version)
    {
        try
        {
            Directory.CreateDirectory(Path.GetDirectoryName(FilePath)!);
            File.WriteAllText(FilePath, Key + version + Environment.NewLine);
        }
        catch (Exception ex) when (ex is IOException or UnauthorizedAccessException) { } // only a convenience
    }
}
