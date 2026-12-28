using System.ComponentModel;
using System.Diagnostics;
using System.IO;
using System.Runtime.InteropServices;

// Why the game didn't load the client. LoadLibrary only answers "no" to another process: the reason is the last error of the thread
// that called it, gone when the thread ends. It is read while the thread runs; nothing but the DLL's path is written into the game.
internal static class LoadFailure
{
    /// <summary>One LoadLibrary thread: its result, the last errors seen in order with their NT status, and if it ended.</summary>
    private readonly record struct Attempt(uint Result, List<(int Code, uint Status)> Errors, bool Ended)
    {
        public int Error => Errors.Count != 0 ? Errors[^1].Code : 0;
    }

    /// <summary>Tries again until the client loads or the reason was seen. Null when it loaded, else what to tell the player.</summary>
    internal static string? Retry(Client client, Process game, IntPtr process, IntPtr loadLibrary, IntPtr path, string dll, out bool canFreePath)
    {
        var attempts = new List<Attempt>();
        canFreePath = true;
        while (attempts.Count < 8)
        {
            // Suspended, so that watching starts before the thread does: a failed load is over in less than a millisecond.
            IntPtr thread = Native.CreateRemoteThread(process, IntPtr.Zero, 0, loadLibrary, path, 0x4 /* CREATE_SUSPENDED */, IntPtr.Zero);
            if (thread == IntPtr.Zero) break;
            try { attempts.Add(Watch(process, thread, 10000)); }
            finally { Native.CloseHandle(thread); }
            var last = attempts[^1];
            if (last.Result != 0) return null;
            canFreePath = last.Ended;
            if (!last.Ended) break;
        }
        // The final error can be missed, then an earlier step's is the last one seen: what most attempts ended with counts.
        int error = attempts.Where(a => a.Error != 0).GroupBy(a => a.Error).OrderByDescending(g => g.Count()).FirstOrDefault()?.Key ?? 0;
        string message = attempts.Count != 0 && !attempts[^1].Ended ? "Something in the game keeps the client from loading: it never finished." : Explain(game, process, dll, error);
        try { File.WriteAllText(Path.Combine(client.DataDir, "load-error.txt"), Report(game, process, message, attempts)); }
        catch (Exception ex) when (ex is IOException or UnauthorizedAccessException) { }
        return message;
    }

    /// <summary>Runs a suspended LoadLibrary thread and watches its last error.</summary>
    private static Attempt Watch(IntPtr process, IntPtr thread, uint milliseconds)
    {
        var errors = new List<(int Code, uint Status)>();
        var info = new ThreadInformation();
        bool watch = NtQueryInformationThread(thread, 0, ref info, Marshal.SizeOf<ThreadInformation>(), out _) == 0 && info.Teb != IntPtr.Zero &&
                     ReadProcessMemory(process, info.Teb + LastError, out _, 4, out _);
        Native.WaitForSingleObject(thread, 0); // every call made once before it counts
        var clock = Stopwatch.StartNew();
        ResumeThread(thread);
        // The thread's end can set it to 0 again: the last real one counts.
        while (watch && clock.ElapsedMilliseconds < milliseconds && ReadProcessMemory(process, info.Teb + LastError, out int value, 4, out _))
        {
            if (value != 0 && value != (errors.Count != 0 ? errors[^1].Code : 0) && errors.Count < 50)
                errors.Add((value, ReadProcessMemory(process, info.Teb + LastStatus, out int nt, 4, out _) ? (uint)nt : 0));
            if (Native.WaitForSingleObject(thread, 0) == 0) break;
        }
        uint left = (uint)Math.Max(0, milliseconds - clock.ElapsedMilliseconds);
        if (Native.WaitForSingleObject(thread, left) != 0) return new(0, errors, false);
        return new(Native.GetExitCodeThread(thread, out uint result) ? result : 0, errors, true);
    }

    // The same in every 64-bit Windows: TEB.LastErrorValue and TEB.LastStatusValue.
    private const int LastError = 0x68, LastStatus = 0x1250;

    /// <summary>For whoever helps the player: file names only, no folders (they contain the user's name).</summary>
    private static string Report(Process game, IntPtr process, string message, List<Attempt> attempts)
    {
        var text = new System.Text.StringBuilder(message).AppendLine().AppendLine();
        text.AppendLine($"Windows {Environment.OSVersion.Version}, {DateTime.Now:yyyy-MM-dd HH:mm}");
        foreach (var a in attempts) text.AppendLine($"attempt: result {a.Result:X}, errors {string.Join(" ", a.Errors.Select(e => $"{e.Code}/{e.Status:X8}"))}, {(a.Ended ? "ended" : "still running")}");
        foreach (int policy in new[] { 0, 1, 2, 3, 6, 7, 8, 10, 13, 14, 15 })
            if (GetProcessMitigationPolicy(process, policy, out ulong flags, policy == 0 ? 8u : 4u) && (uint)flags != 0) text.AppendLine($"policy {policy}: {(uint)flags:X}");
        text.AppendLine("Files in the game that aren't part of Windows:");
        try
        {
            string windows = Environment.GetFolderPath(Environment.SpecialFolder.Windows) + "\\";
            foreach (ProcessModule module in game.Modules)
                if (module.FileName is string file && !file.StartsWith(windows, StringComparison.OrdinalIgnoreCase)) text.AppendLine("  " + module.ModuleName);
        }
        catch (Exception ex) when (ex is Win32Exception or InvalidOperationException) { text.AppendLine("  not readable: " + ex.Message); }
        return text.ToString();
    }

    /// <summary>One or two sentences for the player, with Windows' error number for whoever helps them.</summary>
    private static string Explain(Process game, IntPtr process, string dll, int gameError)
    {
        if (!File.Exists(dll)) return Text("Something deleted the client while it was loading, usually an antivirus.", AllowFolder, gameError);
        if (GetProcessMitigationPolicy(process, 8, out ulong signature, 4) && (signature & 3) != 0)
            return Text("Windows only lets this game load files signed by Microsoft.", "Look for Minecraft in Windows Security > App & browser control > Exploit protection.", gameError);

        // The same file in this program, without running it: what fails here too has nothing to do with the game.
        int ownError = 0;
        IntPtr module = LoadLibraryExW(dll, IntPtr.Zero, 0x1 /* DONT_RESOLVE_DLL_REFERENCES */);
        if (module == IntPtr.Zero) ownError = Marshal.GetLastWin32Error();
        else
        {
            string? missing = null;
            try { missing = MissingImport(module); }
            finally { FreeLibrary(module); }
            // The client itself is fine: Windows gave the game a bad copy of a file it needs, one the game hasn't loaded before.
            if (missing == null && gameError == 193) return Text($"Windows gives the game a damaged copy of {string.Join(" or ", NotLoaded(game, dll))}, which Clawz needs.", "", gameError);
            if (missing != null) return Text($"This Windows is missing {missing}, which Clawz needs.", "", gameError);
        }
        int error = ownError != 0 ? ownError : gameError;
        return error switch
        {
            225 or 226 => Text("Your antivirus blocks the client.", AllowFolder, error),
            577 or 1260 or 4551 => Text("Windows doesn’t allow the client: Smart App Control or another rule blocks unsigned files.", "", error),
            193 => Text("The client file is damaged.", "Press Play to try again.", error),
            5 or 32 => Text("Another program keeps the game from opening the client, usually an antivirus.", AllowFolder, error),
            1114 => Text("The client couldn’t start inside the game.", "", error),
            0 => Text("The game didn’t load the client, but Windows gave no reason.", "An antivirus can cause this. " + AllowFolder, 0),
            _ => Text("The game couldn’t load the client: " + new Win32Exception(error).Message.TrimEnd('.', ' ') + ".", "", error),
        };
    }

    private const string AllowFolder = @"Allow the folder %LOCALAPPDATA%\Clawz there and press Play again.";

    private static string Text(string what, string advice, int error) =>
        what + (advice.Length != 0 ? " " + advice : "") + (error != 0 ? $" (Windows error {error})" : "");

    /// <summary>The first system file, or function in it, that a mapped DLL needs and Windows doesn't have.</summary>
    private static string? MissingImport(IntPtr module)
    {
        IntPtr headers = module + Marshal.ReadInt32(module, 0x3C);
        int table = Marshal.ReadInt32(headers, 0x18 + 0x78); // import directory of a 64-bit image
        if (table == 0) return null;
        for (IntPtr entry = module + table; Marshal.ReadInt32(entry, 12) != 0; entry += 20)
        {
            string name = Marshal.PtrToStringAnsi(module + Marshal.ReadInt32(entry, 12))!;
            IntPtr library = LoadLibraryExW(name, IntPtr.Zero, 0x800 /* LOAD_LIBRARY_SEARCH_SYSTEM32 */);
            if (library == IntPtr.Zero) return name;
            try
            {
                for (IntPtr thunk = module + Marshal.ReadInt32(entry, 0); Marshal.ReadInt64(thunk) is long import and not 0; thunk += 8)
                {
                    bool byNumber = import < 0;
                    IntPtr symbol = byNumber ? (IntPtr)(import & 0xFFFF) : module + (int)import + 2;
                    if (GetProcAddress(library, symbol) == IntPtr.Zero) return $"{(byNumber ? "#" + (import & 0xFFFF) : Marshal.PtrToStringAnsi(symbol))} in {name}";
                }
            }
            finally { FreeLibrary(library); }
        }
        return null;
    }

    /// <summary>The files a DLL needs that aren't in the game yet: only those are looked for on the disk.</summary>
    private static List<string> NotLoaded(Process game, string dll)
    {
        var needed = new List<string>();
        IntPtr module = LoadLibraryExW(dll, IntPtr.Zero, 0x1);
        if (module != IntPtr.Zero)
        {
            int table = Marshal.ReadInt32(module + Marshal.ReadInt32(module, 0x3C), 0x18 + 0x78);
            for (IntPtr entry = module + table; table != 0 && Marshal.ReadInt32(entry, 12) != 0; entry += 20)
                needed.Add(Marshal.PtrToStringAnsi(module + Marshal.ReadInt32(entry, 12))!);
            FreeLibrary(module);
        }
        try
        {
            var loaded = game.Modules.Cast<ProcessModule>().Select(m => m.ModuleName).ToHashSet(StringComparer.OrdinalIgnoreCase);
            needed.RemoveAll(name => loaded.Contains(name) || name.StartsWith("api-ms-", StringComparison.OrdinalIgnoreCase));
        }
        catch (Exception ex) when (ex is Win32Exception or InvalidOperationException) { }
        return needed.Count != 0 ? needed : ["a Windows file"];
    }

    [StructLayout(LayoutKind.Sequential)]
    private struct ThreadInformation { public IntPtr ExitStatus, Teb, Process, Thread, Affinity; public int Priority, BasePriority; }

    [DllImport("ntdll")] private static extern int NtQueryInformationThread(IntPtr thread, int kind, ref ThreadInformation info, int size, out int written);
    [DllImport("kernel32", SetLastError = true)] private static extern bool ReadProcessMemory(IntPtr process, IntPtr address, out int value, nuint size, out nuint read);
    [DllImport("kernel32", SetLastError = true)] private static extern bool GetProcessMitigationPolicy(IntPtr process, int policy, out ulong flags, nuint size);
    [DllImport("kernel32", CharSet = CharSet.Unicode, SetLastError = true)] private static extern IntPtr LoadLibraryExW(string path, IntPtr file, uint flags);
    [DllImport("kernel32", SetLastError = true)] private static extern uint ResumeThread(IntPtr thread);
    [DllImport("kernel32")] private static extern bool FreeLibrary(IntPtr module);
    [DllImport("kernel32", SetLastError = true)] private static extern IntPtr GetProcAddress(IntPtr module, IntPtr name);
}
