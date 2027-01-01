using System.Diagnostics;
using System.Globalization;
using System.Runtime.InteropServices;

namespace ClawzLauncher;

/// <summary>Starts a GDK game with the DirectX version chosen in Settings. While it starts, the game gives points to its renderers and
/// takes the best one that works on this PC. Here the chosen one gets more points, in the new process's memory only: when it doesn't
/// work, the game still goes on with the next one, nothing on the disk changes and the next start is a normal one again.</summary>
internal static class DirectX
{
    private const int Apart = 0xE1; // the same code for 12, after that for 11
    private const int Points = 9;   // the number in it
    private const int Most = 2000;  // the game itself gives up to 1031

    internal static bool Wanted(Client client) => client.RendererChoice.Length != 0 && Preferences.DirectX != null;

    // cmp dword [rax], renderer; mov eax, 1001; mov edi, 1: 1001 points when the game asked for this one, else 1
    private static byte[] Code(byte renderer) => [0x83, 0x38, renderer, 0xB8, 0xE9, 0x03, 0, 0, 0xBF, 1, 0, 0, 0];

    /// <summary>False when the game isn't the one <paramref name="client"/> describes, or can't be changed: it starts as always then.</summary>
    internal static bool Use(Client client, Process game, string version)
    {
        if (!long.TryParse(client.RendererChoice.Replace("0x", ""), NumberStyles.HexNumber, CultureInfo.InvariantCulture, out long offset)) return false;
        IntPtr process = Native.OpenProcess(0x0008 /* VM_OPERATION */ | 0x0010 /* VM_READ */ | 0x0020 /* VM_WRITE */ | 0x0400 /* QUERY_INFORMATION */, false, game.Id);
        if (process == IntPtr.Zero) return false;
        try
        {
            // The module list isn't there yet in a process this new; its PEB knows where the exe is.
            var info = new IntPtr[6];
            var value = new byte[8];
            if (NtQueryInformationProcess(process, 0, info, info.Length * IntPtr.Size, out _) != 0 ||
                !ReadProcessMemory(process, info[1] + 0x10, value, (nuint)value.Length, out _)) return false;
            long eleven = BitConverter.ToInt64(value) + offset, twelve = eleven + Apart;
            if (!Is(process, eleven, Code(1)) || !Is(process, twelve, Code(2))) return false;
            var at = (IntPtr)((version == "11" ? eleven : twelve) + Points);
            if (!VirtualProtectEx(process, at, sizeof(int), 0x80 /* EXECUTE_WRITECOPY */, out uint before)) return false;
            bool written = Native.WriteProcessMemory(process, at, BitConverter.GetBytes(Most), sizeof(int), out _);
            VirtualProtectEx(process, at, sizeof(int), before, out _);
            return written;
        }
        finally { Native.CloseHandle(process); }
    }

    private static bool Is(IntPtr process, long address, byte[] code)
    {
        var now = new byte[code.Length];
        return ReadProcessMemory(process, (IntPtr)address, now, (nuint)now.Length, out _) && now.AsSpan().SequenceEqual(code);
    }

    [DllImport("ntdll")] private static extern int NtQueryInformationProcess(IntPtr process, int what, [Out] IntPtr[] info, int size, out int needed);
    [DllImport("kernel32", SetLastError = true)] private static extern bool ReadProcessMemory(IntPtr process, IntPtr address, [Out] byte[] data, nuint size, out nuint read);
    [DllImport("kernel32", SetLastError = true)] private static extern bool VirtualProtectEx(IntPtr process, IntPtr address, nuint size, uint protect, out uint before);
}
