using System.Diagnostics;
using System.IO;
using System.Runtime.InteropServices;
using System.Text;

// Loads the client DLL into the running game: used by the launcher and the console injector (Program.cs). What differs per
// version (names, folders, permissions) is its Client (Client.cs, <version>\client.json).
internal static class Injector
{
    /// <summary>Writes the client inside this exe to disk; null when there is none.</summary>
    public static string? UnpackEmbedded(Client client)
    {
        using var stream = typeof(Injector).Assembly.GetManifestResourceStream("client.dll");
        if (stream == null) return null;
        Directory.CreateDirectory(client.DataDir);
        using (var file = File.Create(client.Dll)) stream.CopyTo(file);
        return client.Dll;
    }

    /// <summary>Exactly this client is already in the game (another build of it doesn't count).</summary>
    public static bool IsLoaded(Client client, Process game, string dll)
    {
        try
        {
            byte[] wanted = File.ReadAllBytes(dll);
            return LoadedCopies(client, game).Any(m => m.FileName is string path && File.Exists(path) && File.ReadAllBytes(path).AsSpan().SequenceEqual(wanted));
        }
        catch (Exception ex) when (ex is IOException or UnauthorizedAccessException) { return false; }
    }

    /// <summary>Unloads a running copy, calls <paramref name="beforeLoad"/>, then loads <paramref name="source"/>. Null on success, else the error.</summary>
    public static string? Inject(Client client, Process game, string source, Action<string> status, Action? beforeLoad = null)
    {
        Directory.CreateDirectory(client.ControlDir);
        var flags = client.UnloadFlags.Select(name => Path.Combine(client.ControlDir, name)).ToList();
        if (LoadedCopies(client, game).Any())
        {
            status("Unloading the running copy...");
            flags.ForEach(flag => File.WriteAllText(flag, ""));
            var deadline = DateTime.Now.AddSeconds(8);
            while (LoadedCopies(client, game).Any() && DateTime.Now < deadline) Thread.Sleep(200);
            flags.ForEach(File.Delete);
            if (LoadedCopies(client, game).Any()) return "The running copy did not unload. Restart Minecraft and try again.";
        }
        flags.ForEach(File.Delete);
        beforeLoad?.Invoke();

        // Fresh copy per injection; old copies are deleted once nothing holds them.
        string loadedDir = Path.Combine(Path.GetDirectoryName(source)!, "loaded");
        Directory.CreateDirectory(loadedDir);
        foreach (var old in Directory.GetFiles(loadedDir, client.Name + "-*.dll"))
            try { File.Delete(old); } catch { }
        string dll = Path.Combine(loadedDir, $"{client.Name}-{DateTime.Now:HHmmss}.dll");
        File.Copy(source, dll, true);
        client.Prepare(dll);

        IntPtr process = Native.OpenProcess(Native.PROCESS_INJECT, false, game.Id);
        if (process == IntPtr.Zero) return $"OpenProcess failed ({Marshal.GetLastWin32Error()}). Minecraft could not be accessed.";
        try
        {
            byte[] path = Encoding.Unicode.GetBytes(dll + "\0");
            IntPtr remote = Native.VirtualAllocEx(process, IntPtr.Zero, (nuint)path.Length, 0x3000, 0x04);
            if (remote == IntPtr.Zero) return $"VirtualAllocEx failed ({Marshal.GetLastWin32Error()}).";
            bool canFreePath = true;
            try
            {
                if (!Native.WriteProcessMemory(process, remote, path, (nuint)path.Length, out nuint written) || written != (nuint)path.Length)
                    return $"WriteProcessMemory failed or wrote an incomplete path ({Marshal.GetLastWin32Error()}).";
                IntPtr loadLibrary = Native.GetProcAddress(Native.GetModuleHandleW("kernel32.dll"), "LoadLibraryW");
                if (loadLibrary == IntPtr.Zero) return "Windows LoadLibraryW could not be resolved.";
                IntPtr thread = Native.CreateRemoteThread(process, IntPtr.Zero, 0, loadLibrary, remote, 0, IntPtr.Zero);
                if (thread == IntPtr.Zero) return $"CreateRemoteThread failed ({Marshal.GetLastWin32Error()}).";
                canFreePath = false; // the game may still be reading it until the thread has finished
                try
                {
                    uint wait = Native.WaitForSingleObject(thread, 10000);
                    if (wait != 0)
                        return wait == 0x102 ? "Loading timed out. Restart Minecraft before trying again."
                                             : $"Waiting for the load failed ({Marshal.GetLastWin32Error()}). Restart Minecraft before trying again.";
                    canFreePath = true;
                    if (!Native.GetExitCodeThread(thread, out uint result))
                        return $"The load result could not be read ({Marshal.GetLastWin32Error()}).";
                    if (result != 0) return null;
                }
                finally { Native.CloseHandle(thread); }

                // It didn't load: again, this time watching for the reason. That can also just work, if a scan was holding the file.
                return LoadFailure.Retry(client, game, process, loadLibrary, remote, dll, out canFreePath);
            }
            finally
            {
                // On timeout the small path allocation lives until the game exits. Freeing it
                // while LoadLibrary could still read it risks crashing the game.
                if (canFreePath) Native.VirtualFreeEx(process, remote, 0, 0x8000);
            }
        }
        finally { Native.CloseHandle(process); }
    }

    static List<ProcessModule> LoadedCopies(Client client, Process game)
    {
        try
        {
            game.Refresh();
            return game.Modules.Cast<ProcessModule>()
                .Where(m => m.ModuleName.EndsWith(".dll", StringComparison.OrdinalIgnoreCase) &&
                            client.LoadedNames.Any(name => m.ModuleName.StartsWith(name, StringComparison.OrdinalIgnoreCase)))
                .ToList();
        }
        catch { return []; }
    }
}

internal static class Native
{
    // Only what LoadLibrary injection needs (not PROCESS_ALL_ACCESS).
    public const int PROCESS_INJECT = 0x0002 /* CREATE_THREAD */ | 0x0008 /* VM_OPERATION */ | 0x0010 /* VM_READ */ |
                                      0x0020 /* VM_WRITE */ | 0x0400 /* QUERY_INFORMATION */;
    [DllImport("kernel32", SetLastError = true)] public static extern IntPtr OpenProcess(int access, bool inherit, int pid);
    [DllImport("kernel32", SetLastError = true)] public static extern IntPtr VirtualAllocEx(IntPtr h, IntPtr addr, nuint size, uint type, uint protect);
    [DllImport("kernel32", SetLastError = true)] public static extern bool VirtualFreeEx(IntPtr h, IntPtr addr, nuint size, uint type);
    [DllImport("kernel32", SetLastError = true)] public static extern bool WriteProcessMemory(IntPtr h, IntPtr addr, byte[] buf, nuint size, out nuint written);
    [DllImport("kernel32", CharSet = CharSet.Unicode)] public static extern IntPtr GetModuleHandleW(string name);
    [DllImport("kernel32", CharSet = CharSet.Ansi, SetLastError = true)] public static extern IntPtr GetProcAddress(IntPtr module, string name);
    [DllImport("kernel32", SetLastError = true)] public static extern IntPtr CreateRemoteThread(IntPtr h, IntPtr attr, nuint stack, IntPtr start, IntPtr param, uint flags, IntPtr id);
    [DllImport("kernel32", SetLastError = true)] public static extern uint WaitForSingleObject(IntPtr h, uint ms);
    [DllImport("kernel32", SetLastError = true)] public static extern bool GetExitCodeThread(IntPtr h, out uint code);
    [DllImport("kernel32")] public static extern bool CloseHandle(IntPtr h);
}
