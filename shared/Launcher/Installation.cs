using System.ComponentModel;
using System.IO;

namespace ClawzLauncher;

/// <summary>Which Minecraft this PC has, and what that means for each client. The Minecraft Launcher, the Microsoft Store and
/// Bedrock Launcher all install the same Windows package; only Bedrock Launcher can offer other versions than the newest.</summary>
internal sealed class Installation
{
    /// <summary>Full names of the registered packages (one at most in practice).</summary>
    public required IReadOnlyList<string> Packages { get; init; }
    public required bool BedrockLauncher { get; init; }
    /// <summary>Game versions Bedrock Launcher has downloaded.</summary>
    public required IReadOnlyCollection<string> Downloaded { get; init; }

    /// <summary>Replaced by the window test only.</summary>
    internal static Func<Installation> Read = FromWindows;

    private static Installation FromWindows()
    {
        IReadOnlyList<string> packages;
        try { packages = GamePackage.Registered(); }
        catch (Win32Exception) { packages = []; }
        string launcher = Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.ApplicationData), ".minecraft_bedrock");
        var downloaded = new List<string>();
        try
        {
            // A removed version can leave its empty folder behind.
            foreach (var folder in new DirectoryInfo(Path.Combine(launcher, "versions")).EnumerateDirectories())
                if (folder.EnumerateFileSystemInfos().Any()) downloaded.Add(folder.Name);
        }
        catch (Exception ex) when (ex is IOException or UnauthorizedAccessException) { }
        return new Installation { Packages = packages, BedrockLauncher = Directory.Exists(launcher), Downloaded = downloaded };
    }

    internal bool IsActive(Client client) => Packages.Contains(client.Package, StringComparer.OrdinalIgnoreCase);

    private bool IsDownloaded(Client client) => Downloaded.Any(name => name == client.GameVersion || name == client.GameVersion + ".0");

    /// <summary>The installed game version, null when there is none: package 1.26.7101.0 = 1.26.71.1, 1.1.500.0 = 1.1.5.0.</summary>
    internal string? Version => Packages.Count != 0 && Packages[0].Split('_') is [_, var text, ..] && System.Version.TryParse(text, out var version)
        ? $"{version.Major}.{version.Minor}.{version.Build / 100}.{version.Build % 100}" : null;

    /// <summary>Play starts the game, or waits for it to be started in Bedrock Launcher.</summary>
    internal bool CanPlay(Client client) => IsActive(client) || BedrockLauncher;

    /// <summary>The line under the version in the list.</summary>
    internal string State(Client client) =>
        IsActive(client) ? "Ready to play"
        : !BedrockLauncher ? "Not installed"
        : IsDownloaded(client) ? "Via Bedrock Launcher"
        : "Not installed";

    /// <summary>What to do before <paramref name="client"/> can be played, "" when nothing.</summary>
    internal string Hint(Client client, IReadOnlyList<Client> clients)
    {
        if (IsActive(client)) return "";
        if (BedrockLauncher)
            return IsDownloaded(client) ? "This version is started from Bedrock Launcher." : "You don’t have this version yet. You can get it in Bedrock Launcher.";
        if (clients.FirstOrDefault(IsActive) is Client installed)
            return $"You have Minecraft {installed.GameVersion}. For other versions, get Bedrock Launcher (link in Settings).";
        if (Version is string version)
            return $"Clawz doesn’t support Minecraft {version} yet. Get a supported one with Bedrock Launcher (link in Settings).";
        return "Minecraft isn’t installed. Get Minecraft for Windows from the Minecraft Launcher or the Microsoft Store.";
    }

    /// <summary>What to do once Play has been pressed for a version that isn't active.</summary>
    internal string NextStep(Client client) =>
        $"In Bedrock Launcher, {(IsDownloaded(client) ? $"start {client.GameVersion}" : $"install {client.GameVersion} and start it")}. Clawz then loads automatically.";

    /// <summary>The version to select at the start: the last played one while it can be played, else the installed one.</summary>
    internal Client Pick(IReadOnlyList<Client> clients, string? last)
    {
        var played = clients.FirstOrDefault(client => client.GameVersion == last);
        if (played != null && CanPlay(played)) return played;
        return clients.FirstOrDefault(IsActive) ?? played ?? clients[0];
    }
}
