using System.ComponentModel;
using System.Diagnostics;
using System.IO;
using System.Runtime.InteropServices;
using System.Text;
using Microsoft.Win32.SafeHandles;

namespace ClawzLauncher;

/// <summary>The registered Minecraft Bedrock package. Every version has the same family; the full name holds the version.</summary>
internal static class GamePackage
{
    internal const string Family = "Microsoft.MinecraftUWP_8wekyb3d8bbwe";
    private const int MoreSpace = 122;

    [DllImport("kernel32.dll", CharSet = CharSet.Unicode)]
    private static extern int GetPackagesByPackageFamily(string family, ref uint count, [Out] IntPtr[]? names, ref uint length, IntPtr buffer);

    [DllImport("kernel32.dll", CharSet = CharSet.Unicode)]
    private static extern int GetPackageFullName(SafeProcessHandle process, ref uint length, StringBuilder? name);

    [DllImport("kernel32.dll", CharSet = CharSet.Unicode)]
    private static extern int GetPackagePathByFullName(string name, ref uint length, StringBuilder? path);

    [ComImport, Guid("45BA127D-10A8-46EA-8AB7-56EA9078943C")]
    private class ActivationManager { }

    [ComImport, InterfaceType(ComInterfaceType.InterfaceIsIUnknown), Guid("2E941141-7F97-4756-BA1D-9DECDE894A3D")]
    private interface IActivationManager
    {
        void ActivateApplication([MarshalAs(UnmanagedType.LPWStr)] string id, [MarshalAs(UnmanagedType.LPWStr)] string? args, uint options, out uint pid);
        void ActivateForFile([MarshalAs(UnmanagedType.LPWStr)] string id, IntPtr items, [MarshalAs(UnmanagedType.LPWStr)] string? verb, out uint pid);
    }

    /// <summary>Starts the registered game; the id of the process Windows started.</summary>
    internal static uint Activate(string app)
    {
        var manager = (IActivationManager)new ActivationManager();
        try { manager.ActivateApplication(Family + "!" + app, null, 0, out uint pid); return pid; }
        finally { Marshal.ReleaseComObject(manager); }
    }

    [DllImport("shell32.dll", CharSet = CharSet.Unicode, PreserveSig = false)]
    private static extern void SHCreateItemFromParsingName(string path, IntPtr context, in Guid type, out IntPtr item);

    [DllImport("shell32.dll", PreserveSig = false)]
    private static extern void SHCreateShellItemArrayFromShellItem(IntPtr item, in Guid type, out IntPtr items);

    /// <summary>Gives a file to the registered game, as Explorer does.</summary>
    internal static void OpenFile(string file, string app)
    {
        IntPtr item = 0, items = 0;
        var manager = (IActivationManager)new ActivationManager();
        try
        {
            SHCreateItemFromParsingName(Path.GetFullPath(file), 0, new Guid("43826D1E-E718-42EE-BC55-A1E261C37BFE"), out item); // IShellItem
            SHCreateShellItemArrayFromShellItem(item, new Guid("B63EA76D-1F85-456F-A19C-48159EFA858B"), out items); // IShellItemArray
            manager.ActivateForFile(Family + "!" + app, items, null, out _);
        }
        finally
        {
            if (items != 0) Marshal.Release(items);
            if (item != 0) Marshal.Release(item);
            Marshal.ReleaseComObject(manager);
        }
    }

    /// <summary>Whether <paramref name="package"/> is the version registered in Windows. Only one can be; Bedrock Launcher switches.</summary>
    internal static bool IsActive(string package) => Registered().Contains(package, StringComparer.OrdinalIgnoreCase);

    /// <summary>What is wrong with the exe of the active <paramref name="package"/>, null when nothing is (or it is unknown: let Windows try).</summary>
    internal static string? ExeProblem(string package, string version) =>
        Folder(package) is string folder ? FileProblem(Path.Combine(folder, "Minecraft.Windows.exe"), version) : null;

    /// <summary>An antivirus can remove the game's exe. An installed one often can't be read by other programs; a copy
    /// restored from quarantine can, and is still encrypted: Windows then reports an "unsupported 16-bit application".</summary>
    private static string? FileProblem(string exe, string version)
    {
        try
        {
            using var file = new FileStream(exe, FileMode.Open, FileAccess.Read, FileShare.ReadWrite | FileShare.Delete);
            return file.ReadByte() == 'M' && file.ReadByte() == 'Z' ? null
                : $"Minecraft.Windows.exe is damaged (restored from quarantine?). Reinstall Minecraft {version}.";
        }
        catch (Exception ex) when (ex is FileNotFoundException or DirectoryNotFoundException)
        {
            return $"Minecraft.Windows.exe is missing from the game, maybe removed by your antivirus. Reinstall Minecraft {version}.";
        }
        catch (Exception ex) when (ex is IOException or UnauthorizedAccessException) { return null; }
    }

    /// <summary>Package full name of a process, "" when it has none. Throws when the process is gone.</summary>
    internal static string NameOf(Process process)
    {
        uint length = 0;
        if (GetPackageFullName(process.SafeHandle, ref length, null) != MoreSpace) return "";
        var name = new StringBuilder(checked((int)length));
        return GetPackageFullName(process.SafeHandle, ref length, name) == 0 ? name.ToString() : "";
    }

    internal static List<string> Registered()
    {
        uint count = 0, length = 0;
        int result = GetPackagesByPackageFamily(Family, ref count, null, ref length, IntPtr.Zero);
        if (result == 0 && count == 0) return [];
        if (result != MoreSpace) throw new Win32Exception(result);
        var names = new IntPtr[count];
        IntPtr buffer = Marshal.AllocHGlobal(checked((int)length * sizeof(char)));
        try
        {
            result = GetPackagesByPackageFamily(Family, ref count, names, ref length, buffer);
            if (result != 0) throw new Win32Exception(result);
            return names.Select(n => Marshal.PtrToStringUni(n) ?? "").ToList();
        }
        finally { Marshal.FreeHGlobal(buffer); }
    }

    private static string? Folder(string package)
    {
        uint length = 0;
        if (GetPackagePathByFullName(package, ref length, null) != MoreSpace) return null;
        var folder = new StringBuilder(checked((int)length));
        return GetPackagePathByFullName(package, ref length, folder) == 0 ? folder.ToString() : null;
    }
}
