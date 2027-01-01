using System.IO;
using System.Reflection;
using System.Security.AccessControl;
using System.Security.Principal;
using System.Text.Json;

// One client and the game version it is for: <version>\client.json, or an entry of the release's clients.json (the same
// fields plus version, url and sha256).
internal sealed class Client
{
    /// <summary>The game version as people know it, "1.26.71.1".</summary>
    public required string Game { get; init; }
    /// <summary>The DLL's name without ".dll".</summary>
    public required string Name { get; init; }
    /// <summary>Its folder in %LOCALAPPDATA%\Clawz: the DLL, and for GDK versions config, log and the unload flag
    /// (gdk\Dll\src\core\paths.h).</summary>
    public required string Folder { get; init; }
    /// <summary>Full name of the game's Windows package: 1.26.71.1 = package version 1.26.7101.0.</summary>
    public required string Package { get; init; }
    /// <summary>Start of the game exe's file version.</summary>
    public required string FileVersion { get; init; }
    /// <summary>A GDK game (a normal Win32 program), else UWP.</summary>
    public required bool Gdk { get; init; }
    /// <summary>GDK: where the game gives Direct3D 11 its points when it picks a renderer (hex, from the start of the exe), for choosing
    /// the DirectX version (DirectX.cs). Empty = can't.</summary>
    public string RendererChoice { get; init; } = "";

    /// <summary>The client's own version, where its DLL is and what it has to be. Empty for the one inside this program.</summary>
    public string Version { get; init; } = "";
    public string Url { get; init; } = "";
    public string Sha256 { get; init; } = "";

    internal static readonly JsonSerializerOptions Json = new() { PropertyNamingPolicy = JsonNamingPolicy.CamelCase };
    private static readonly string LocalAppData = Environment.GetFolderPath(Environment.SpecialFolder.LocalApplicationData);
    /// <summary>Changed by tests only.</summary>
    internal static string Root = Path.Combine(LocalAppData, "Clawz");

    internal string GameVersion => Game;
    internal string DataDir => Path.Combine(Root, Folder);
    internal string Dll => Path.Combine(DataDir, Name + ".dll");
    /// <summary>A running copy unloads when it finds one of <see cref="UnloadFlags"/> here. UWP: the game's own (AppContainer) temp folder.</summary>
    internal string ControlDir => Gdk ? DataDir : Path.Combine(LocalAppData, "Packages", "Microsoft.MinecraftUWP_8wekyb3d8bbwe", "AC", "Temp");
    /// <summary>How copies of a client in the game can be called; "Nova" is the old name of the 1.1.5 one.</summary>
    internal string[] LoadedNames => Gdk ? ["Clawz"] : ["Clawz", "Nova"];
    internal string[] UnloadFlags => Gdk ? ["clawz.unload"] : ["clawz.unload", "nova.unload"];

    /// <summary>What the DLL file needs before the game can load it.</summary>
    internal void Prepare(string dll)
    {
        if (Gdk) return;
        // UWP games run in an AppContainer: the DLL must be readable by "ALL APPLICATION PACKAGES".
        var file = new FileInfo(dll);
        var acl = file.GetAccessControl();
        acl.AddAccessRule(new FileSystemAccessRule(new SecurityIdentifier("S-1-15-2-1"), FileSystemRights.ReadAndExecute, AccessControlType.Allow));
        file.SetAccessControl(acl);
    }

    /// <summary>The client.json built into this program, null when there is none.</summary>
    internal static Client? Embedded()
    {
        using var stream = Assembly.GetExecutingAssembly().GetManifestResourceStream("client.json");
        return stream == null ? null : JsonSerializer.Deserialize<Client>(stream, Json);
    }
}
