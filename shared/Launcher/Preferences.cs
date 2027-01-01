using System.IO;

namespace ClawzLauncher;

/// <summary>What the launcher remembers: %LOCALAPPDATA%\Clawz\launcher.cfg, one key=value per line.</summary>
internal static class Preferences
{
    private static string FilePath => Path.Combine(Client.Root, "launcher.cfg");

    /// <summary>The Minecraft version played last.</summary>
    internal static string? LastVersion { get => Read("version"); set => Write("version", value); }
    /// <summary>Same settings in all versions (SettingsSync).</summary>
    internal static bool Sync { get => Read("sync") == "1"; set => Write("sync", value ? "1" : null); }
    /// <summary>Why the last sync didn't work.</summary>
    internal static string? SyncError { get => Read("syncError"); set => Write("syncError", value?.ReplaceLineEndings(" ")); }

    /// <summary>"Playing Clawz" on Discord. The clients read this line themselves, also while playing (gdk\Dll\src\core\discord.cpp).</summary>
    internal static bool Discord { get => Read("discord") != "0"; set => Write("discord", value ? null : "0"); }

    /// <summary>"11", "12" or null = what the game takes by itself (DirectX). The clients have the same choice (gdk\Dll\src\core\graphicsapi.cpp).</summary>
    internal static string? DirectX { get => Read("directx") is "11" or "12" ? Read("directx") : null; set => Write("directx", value); }

    /// <summary>The Christmas picture in its season (ChristmasScene).</summary>
    internal static bool Christmas { get => Read("christmas") != "0"; set => Write("christmas", value ? null : "0"); }

    /// <summary>A newer launcher that doesn't start on this PC: not tried again.</summary>
    internal static string? FailedLauncher { get => Read("failedLauncher"); set => Write("failedLauncher", value); }

    private static string? Read(string key) => Lines().FirstOrDefault(line => line.StartsWith(key + "=", StringComparison.Ordinal))?[(key.Length + 1)..].Trim();

    private static void Write(string key, string? value)
    {
        if (Read(key) == value) return;
        var lines = Lines().Where(line => !line.StartsWith(key + "=", StringComparison.Ordinal));
        try
        {
            Directory.CreateDirectory(Client.Root);
            File.WriteAllLines(FilePath, (value == null ? lines : lines.Append(key + "=" + value)).ToList());
        }
        catch (Exception ex) when (ex is IOException or UnauthorizedAccessException) { } // only a convenience
    }

    private static string[] Lines()
    {
        try { return File.ReadAllLines(FilePath); }
        catch (Exception ex) when (ex is IOException or UnauthorizedAccessException) { return []; }
    }
}
