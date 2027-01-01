using System.ComponentModel;
using System.Diagnostics;
using System.IO;

namespace ClawzLauncher;

/// <summary>The Minecraft Bedrock version a client is for: its folders, and starting it.</summary>
internal static class Minecraft
{
    // 1.1.5's own data folder, which exists once it has been opened (else null). Clawz keeps its files there too.
    private static string? LocalState(string folder)
    {
        string path = Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.LocalApplicationData), "Packages", GamePackage.Family, "LocalState");
        return Directory.Exists(path) ? Path.Combine(path, folder) : null;
    }

    // Every version uses the same package folder: while another version is active it isn't 1.1.5's.
    private static string? LocalState(Client client, string folder) => GamePackage.IsActive(client.Package) ? LocalState(folder) : null;

    internal static string? Configs(Client client) => client.Gdk ? Path.Combine(client.DataDir, "configs") : LocalState(client, "configs");

    /// <summary>Where the client keeps clawz.cfg and configs\; null while that isn't reachable.</summary>
    internal static Func<Client, string?> SettingsFolder = client => client.Gdk ? client.DataDir : Path.GetDirectoryName(LocalState(client, "configs"));

    /// <summary>Null until the game has been opened once.</summary>
    internal static string? ResourcePacks(Client client)
    {
        return client.Gdk ? GdkResourcePacks() : LocalState(client, @"games\com.mojang\resource_packs");
    }

    /// <summary>All GDK versions use this folder; Bedrock Launcher puts the active installation's there.</summary>
    /// <param name="create">Make it when it is missing: Minecraft's folder can lack it after the last pack was deleted.</param>
    internal static string? GdkResourcePacks(bool create = false)
    {
        string path = Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.ApplicationData),
            "Minecraft Bedrock", "Users", "Shared", "games", "com.mojang", "resource_packs");
        if (create && Directory.Exists(Path.GetDirectoryName(path))) Directory.CreateDirectory(path);
        return Directory.Exists(path) ? path : null;
    }

    internal static string ExtraFolderName(Client client) => client.Gdk ? "Settings and log" : "Custom skies";
    internal static string? ExtraFolder(Client client) => client.Gdk ? client.DataDir : LocalState(client, "skyboxes");

    /// <summary>The running game, null when there is none. When another version is running: null too if
    /// <paramref name="ignoreOthers"/>, else it throws.</summary>
    private static Process? Running(Client client, bool ignoreOthers)
    {
        Process? found = null;
        bool other = false;
        foreach (var game in Process.GetProcessesByName("Minecraft.Windows"))
        {
            string name;
            try { name = GamePackage.NameOf(game); }
            catch (Exception ex) when (ex is Win32Exception or InvalidOperationException) // just closed
            {
                game.Dispose();
                continue;
            }
            if (found == null && string.Equals(name, client.Package, StringComparison.OrdinalIgnoreCase))
            {
                found = game;
                continue;
            }
            other = true;
            game.Dispose();
        }
        if (found == null && other && !ignoreOthers)
            throw new InvalidOperationException("Another Minecraft version is running. Close it, then press Play.");
        return found;
    }

    /// <summary>Starts the game, or takes the running one. When another version is active in Windows, waits until this one
    /// has been started from Bedrock Launcher; <paramref name="waiting"/> is called then.</summary>
    internal static async Task<Process> OpenAsync(Client client, Action waiting, CancellationToken cancel)
    {
        if (!await Task.Run(() => GamePackage.IsActive(client.Package)))
        {
            waiting();
            Process? started;
            // The DirectX version has to be set right after the start.
            while ((started = await Task.Run(() => Running(client, ignoreOthers: true))) == null) await Task.Delay(DirectX.Wanted(client) ? 50 : 500, cancel);
            if (DirectX.Wanted(client)) DirectX.Use(client, started, Preferences.DirectX!);
            if (client.Gdk) return await WindowAsync(client, started, null, cancel);
            // A UWP game has no window of its own to wait for, and Windows has only just created the process.
            await Task.Delay(3000, cancel);
            if (started.HasExited) throw new InvalidOperationException("Minecraft closed while starting. Try Play again.");
            return started;
        }
        if (await Task.Run(() => GamePackage.ExeProblem(client.Package, client.GameVersion)) is string problem) throw new InvalidOperationException(problem);
        if (client.Gdk)
        {
            var game = Running(client, ignoreOthers: false);
            // The process Activate returns is GameLaunchHelper.exe, which starts the game and exits.
            return await WindowAsync(client, game, game == null ? Find(await Task.Run(() => GamePackage.Activate("Game"))) : null, cancel);
        }
        return await Task.Run(() =>
        {
            // Also brings a running game to the front.
            var game = Process.GetProcessById(checked((int)GamePackage.Activate("App")));
            if (string.Equals(GamePackage.NameOf(game), client.Package, StringComparison.OrdinalIgnoreCase) &&
                game.ProcessName.Equals("Minecraft.Windows", StringComparison.OrdinalIgnoreCase)) return game;
            game.Dispose();
            throw new InvalidOperationException($"Windows started another Minecraft version than {client.GameVersion}. Try Play again.");
        }, cancel);
    }

    /// <summary>Waits for a GDK game's window.</summary>
    private static async Task<Process> WindowAsync(Client client, Process? game, Process? helper, CancellationToken cancel)
    {
        Stopwatch? helperGone = null;
        bool directX = game == null && DirectX.Wanted(client);
        for (var wait = Stopwatch.StartNew(); wait.Elapsed < TimeSpan.FromSeconds(90); await Task.Delay(directX ? 10 : 250, cancel))
        {
            game ??= await Task.Run(() => Running(client, ignoreOthers: false));
            if (directX && game != null)
            {
                DirectX.Use(client, game, Preferences.DirectX!);
                directX = false;
            }
            if (game == null)
            {
                // The helper ends right after starting the game: no game some time after that = it couldn't.
                if (helper == null || Ended(helper)) helperGone ??= Stopwatch.StartNew();
                if (helperGone?.Elapsed > TimeSpan.FromSeconds(20))
                    throw new InvalidOperationException("Windows couldn’t start Minecraft. Try opening it from the Start menu to see why.");
                continue;
            }
            game.Refresh();
            if (game.HasExited) throw new InvalidOperationException("Minecraft closed while starting. Try Play again.");
            if (game.MainWindowHandle != IntPtr.Zero) return game;
        }
        game?.Dispose();
        throw new InvalidOperationException("Minecraft didn’t open. Start it once from the Start menu, then try again.");
    }

    private static bool Ended(Process process)
    {
        try { return process.HasExited; }
        catch (Win32Exception) { return false; } // not allowed to look: the 90 s limit still applies
    }

    private static Process? Find(uint pid)
    {
        try { return Process.GetProcessById((int)pid); }
        catch (ArgumentException) { return null; } // already ended
    }
}
