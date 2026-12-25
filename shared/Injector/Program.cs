using System.Diagnostics;

// Development injector: loads the client DLL next to this exe (or the path given as first argument) into the running
// game. A fresh copy is loaded, so the original can be rebuilt meanwhile; a copy that is already in the game is asked to
// unload first, so running it again hot-reloads the client.
return ConsoleInjector.Run(args);

internal static class ConsoleInjector
{
    public static int Run(string[] args)
    {
        var client = Client.Embedded()!; // each version's injector is built with its own client.json
        string source = args.Length > 0 ? Path.GetFullPath(args[0]) : Path.Combine(AppContext.BaseDirectory, client.Name + ".dll");
        if (!File.Exists(source)) return Fail($"DLL not found: {source}");

        Console.WriteLine($"Waiting for Minecraft.Windows.exe ({client.GameVersion})...");
        Process? game;
        while ((game = Process.GetProcessesByName("Minecraft.Windows").FirstOrDefault()) == null) Thread.Sleep(500);

        // Every version's exe has the same name: a client must never go into another version's game.
        string? version = null;
        try { version = game.MainModule?.FileVersionInfo.FileVersion; } catch { }
        if (version != null && !version.StartsWith(client.FileVersion)) return Fail($"This is Minecraft {version}, not {client.GameVersion}.");

        if (Injector.Inject(client, game, source, Console.WriteLine) is string error) return Fail(error);
        Console.WriteLine("Injected! Press Right Shift in-game to open the menu.");
        Thread.Sleep(1500);
        return 0;
    }

    static int Fail(string message)
    {
        Console.WriteLine("[!] " + message);
        Console.WriteLine("Press any key to close.");
        try { Console.ReadKey(true); } catch (InvalidOperationException) { }
        return 1;
    }
}
