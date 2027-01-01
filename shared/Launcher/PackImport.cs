using System.Diagnostics;
using System.IO;
using System.IO.Compression;
using System.Runtime.InteropServices;
using System.Text.Json;
using System.Windows;
using Microsoft.Win32;

namespace ClawzLauncher;

/// <summary>Double-clicked .mcpack files. The GDK versions of Minecraft do nothing with them while the game runs, so Clawz unpacks
/// resource packs itself; the client (gdk\Dll\src\game\packrefresh.cpp) makes the game read its list of packs again.</summary>
internal static class PackImport
{
    private const string Extension = ".mcpack", ProgId = "Clawz.mcpack", Classes = @"Software\Classes\";

    /// <summary>Whether Windows offers this launcher for .mcpack files. Which program opens them is chosen in Windows' own window.</summary>
    internal static bool Registered
    {
        get
        {
            using var key = Registry.CurrentUser.OpenSubKey(Classes + ProgId + @"\shell\open\command");
            return key != null;
        }
        set
        {
            if (value)
            {
                using (var name = Registry.CurrentUser.CreateSubKey(Classes + ProgId)) name.SetValue(null, "Minecraft resource pack");
                using (var icon = Registry.CurrentUser.CreateSubKey(Classes + ProgId + @"\DefaultIcon")) icon.SetValue(null, $"\"{Environment.ProcessPath}\",0");
                using (var with = Registry.CurrentUser.CreateSubKey(Classes + Extension + @"\OpenWithProgids")) with.SetValue(ProgId, "");
                using var command = Registry.CurrentUser.CreateSubKey(Classes + ProgId + @"\shell\open\command");
                command.SetValue(null, $"\"{Environment.ProcessPath}\" \"%1\"");
            }
            else
            {
                Registry.CurrentUser.DeleteSubKeyTree(Classes + ProgId, throwOnMissingSubKey: false);
                using var with = Registry.CurrentUser.OpenSubKey(Classes + Extension + @"\OpenWithProgids", writable: true);
                with?.DeleteValue(ProgId, throwOnMissingValue: false);
            }
            SHChangeNotify(0x08000000, 0, 0, 0); // SHCNE_ASSOCCHANGED
        }
    }

    /// <summary>The launcher's file may have been moved since.</summary>
    internal static void KeepPath()
    {
        try { if (Registered) Registered = true; }
        catch (Exception ex) when (ex is IOException or UnauthorizedAccessException or System.Security.SecurityException) { }
    }

    internal static bool IsPack(string file) => file.EndsWith(Extension, StringComparison.OrdinalIgnoreCase);

    /// <summary>The whole double-click: installs the pack and shows the game, or says what is wrong.</summary>
    internal static void Open(string file)
    {
        try
        {
            string? package = GamePackage.Registered().FirstOrDefault();
            if (package == null) throw new InvalidOperationException("Minecraft isn’t installed.");
            if (!IsGdk(package) || !IsResourcePack(file))
            {
                GamePackage.OpenFile(file, IsGdk(package) ? "Game" : "App"); // as without Clawz
                return;
            }
            string root = Minecraft.GdkResourcePacks(create: true) ?? throw new InvalidOperationException("Open Minecraft once, then try again.");
            bool added = Install(file, root);
            if (Refresh())
            {
                ShowGame(); // the client says it there
                return;
            }
            MessageBox.Show((added ? "Pack installed." : "This pack is already installed.") + "\nYou find it in Minecraft: Settings > Global Resources > My Packs." +
                (added && GameWindow() != 0 ? "\n\nMinecraft is open without Clawz: it shows up the next time it starts." : ""), "Clawz");
        }
        catch (Exception ex) { MessageBox.Show("The pack couldn’t be installed.\n" + ex.Message, "Clawz", MessageBoxButton.OK, MessageBoxImage.Warning); }
    }

    /// <summary>Before 1.21.120 the game was a UWP app, which imports files itself (TODO-VERIFY the exact version: 1.1.5 and 1.26 are certain).</summary>
    internal static bool IsGdk(string package) =>
        package.Split('_') is [_, var number, ..] && Version.TryParse(number, out var version) && version >= new Version(1, 21, 12000);

    /// <summary>A running client of any GDK version waits for this event.</summary>
    private static bool Refresh()
    {
        if (!EventWaitHandle.TryOpenExisting(@"Local\Clawz.PackRefresh", out var signal)) return false;
        using (signal) return signal.Set();
    }

    private static nint GameWindow()
    {
        nint window = 0;
        foreach (var game in Process.GetProcessesByName("Minecraft.Windows"))
            using (game)
                if (window == 0) window = game.MainWindowHandle;
        return window;
    }

    private static void ShowGame()
    {
        nint window = GameWindow();
        if (window == 0) return;
        if (IsIconic(window)) ShowWindow(window, 9); // SW_RESTORE
        SetForegroundWindow(window);
    }

    [DllImport("user32.dll")] private static extern bool SetForegroundWindow(nint window);
    [DllImport("user32.dll")] private static extern bool IsIconic(nint window);
    [DllImport("user32.dll")] private static extern bool ShowWindow(nint window, int how);
    [DllImport("shell32.dll")] private static extern void SHChangeNotify(int what, uint flags, nint a, nint b);

    private sealed record Identity(Guid Id, string Version, bool Resources);

    private static Identity Read(string json)
    {
        using var doc = JsonDocument.Parse(json, new JsonDocumentOptions { AllowTrailingCommas = true, CommentHandling = JsonCommentHandling.Skip });
        var header = doc.RootElement.GetProperty("header");
        if (!Guid.TryParse(header.GetProperty("uuid").GetString(), out var id)) throw new InvalidDataException("Its manifest.json has no valid id.");
        var version = header.GetProperty("version"); // [1, 0, 0], or "1.0.0" in newer packs
        string number = version.ValueKind == JsonValueKind.Array ? string.Join('.', version.EnumerateArray()) : version.ToString();
        var modules = doc.RootElement.GetProperty("modules").EnumerateArray().Select(module => module.GetProperty("type").GetString()).ToList();
        return new(id, number, modules.Count > 0 && modules.All(type => type == "resources"));
    }

    private static Identity ReadFile(string path)
    {
        try { return Read(File.ReadAllText(path)); }
        catch (Exception ex) when (ex is JsonException or KeyNotFoundException or InvalidOperationException or FormatException)
        {
            throw new InvalidDataException("Its manifest.json is damaged.", ex);
        }
    }

    private static ZipArchive OpenZip(string file)
    {
        try { return ZipFile.OpenRead(file); }
        catch (InvalidDataException ex) { throw new InvalidDataException("The file is damaged. Download it again.", ex); }
    }

    /// <summary>The pack's manifest.json, which is in the first folder that has one.</summary>
    private static ZipArchiveEntry Manifest(ZipArchive zip) =>
        zip.Entries.Where(entry => entry.Name.Equals("manifest.json", StringComparison.OrdinalIgnoreCase) && !entry.FullName.StartsWith("__MACOSX"))
            .MinBy(entry => Name(entry).Count(c => c == '/')) ?? throw new InvalidDataException("It has no manifest.json.");

    private static string Name(ZipArchiveEntry entry) => entry.FullName.Replace('\\', '/');

    private static bool IsResourcePack(string file)
    {
        using var zip = OpenZip(file);
        using var reader = new StreamReader(Manifest(zip).Open());
        try { return Read(reader.ReadToEnd()).Resources; }
        catch (Exception ex) when (ex is JsonException or KeyNotFoundException or InvalidOperationException or FormatException)
        {
            throw new InvalidDataException("Its manifest.json is damaged.", ex);
        }
    }

    /// <summary>Unpacks <paramref name="file"/> into the folder <paramref name="root"/>; false = the same version is there already.</summary>
    internal static bool Install(string file, string root)
    {
        using var zip = OpenZip(file);
        if (zip.Entries.Count > 100000 || zip.Entries.Sum(entry => entry.Length) > 4L << 30) throw new InvalidDataException("It is too big.");
        string inside = Name(Manifest(zip))[..^"manifest.json".Length];

        // Unpacked beside the folder Minecraft looks into: it never sees half a pack.
        string stage = Path.Combine(Path.GetDirectoryName(root)!, ".clawz-import-" + Guid.NewGuid().ToString("N"));
        try
        {
            string start = Directory.CreateDirectory(stage).FullName + Path.DirectorySeparatorChar;
            foreach (var entry in zip.Entries)
            {
                string name = Name(entry);
                if (!name.StartsWith(inside, StringComparison.Ordinal) || name.EndsWith('/')) continue;
                string path = Path.GetFullPath(Path.Combine(stage, name[inside.Length..]));
                if (!path.StartsWith(start, StringComparison.OrdinalIgnoreCase)) throw new InvalidDataException("It has files outside of its folder.");
                Directory.CreateDirectory(Path.GetDirectoryName(path)!);
                entry.ExtractToFile(path, overwrite: true);
            }
            var pack = ReadFile(Path.Combine(stage, "manifest.json"));
            foreach (string folder in Directory.EnumerateDirectories(root))
            {
                string manifest = Path.Combine(folder, "manifest.json");
                if (!File.Exists(manifest)) continue;
                try { if (ReadFile(manifest) == pack) return false; }
                catch (Exception ex) when (ex is IOException or InvalidDataException or UnauthorizedAccessException) { } // somebody else's broken pack
            }
            string target = Path.Combine(root, pack.Id.ToString());
            for (int n = 2; Directory.Exists(target); n++) target = Path.Combine(root, $"{pack.Id} ({n})"); // another version of it
            Directory.Move(stage, target);
            return true;
        }
        finally
        {
            if (Directory.Exists(stage)) Directory.Delete(stage, recursive: true);
        }
    }
}
