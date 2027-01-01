using System.IO;
using System.Net.Http;
using System.Security.Cryptography;
using System.Text.Json;
using System.Text.RegularExpressions;

namespace ClawzLauncher;

/// <summary>The clients there are and their DLLs, from the newest release on GitHub (made by shared\release.bat). The list and
/// the DLLs that were played are kept in %LOCALAPPDATA%\Clawz, so they also work without internet.
/// Built with -p:Only=..., the launcher has one client inside instead and never goes online.</summary>
internal static partial class Catalog
{
    internal const string Repository = "https://github.com/Kaenzy/Clawz-Client";
    private const int Format = 1; // of clients.json; a newer one needs a newer launcher
    private const long MaxDll = 100 << 20;
    private static string Saved => Path.Combine(Client.Root, "clients.json");
    private static readonly HttpClient Http = Create();

    /// <summary>Replaced by tests only.</summary>
    internal static string ListUrl = Repository + "/releases/latest/download/clients.json";
    internal static string Downloads = Repository + "/releases/download/";

    private sealed class ClientList
    {
        public int Format { get; init; }
        public Client[] Clients { get; init; } = [];
        public LauncherFile? Launcher { get; init; }
    }

    /// <summary>The launcher of the release (Updater).</summary>
    internal sealed record LauncherFile(string Version, string Url, string Sha256);

    /// <summary>Set by <see cref="FetchAsync"/>, also when the list itself needs a newer launcher.</summary>
    internal static LauncherFile? Launcher { get; private set; }

    [GeneratedRegex(@"^[A-Za-z0-9]{1,40}$")] private static partial Regex NameRule();
    [GeneratedRegex(@"^\d{1,4}(\.\d{1,4}){1,3}$")] private static partial Regex VersionRule();
    [GeneratedRegex(@"^Microsoft\.MinecraftUWP_[0-9.]+_x64__8wekyb3d8bbwe$")] private static partial Regex PackageRule();
    [GeneratedRegex(@"^[0-9a-f]{64}$")] private static partial Regex HashRule();

    private static HttpClient Create()
    {
        var http = new HttpClient { Timeout = Timeout.InfiniteTimeSpan };
        http.DefaultRequestHeaders.UserAgent.ParseAdd("Clawz-Launcher");
        return http;
    }

    /// <summary>A built release that isn't published yet, used instead of GitHub (Clawz.exe --release folder, shared\try.bat).</summary>
    internal static string? Folder;

    /// <summary>The list as it was last time, [] when there is none.</summary>
    internal static List<Client> Known()
    {
        if (Client.Embedded() is Client inside) return [inside];
        try { return Usable(Read(File.ReadAllBytes(Folder is string folder ? Path.Combine(folder, "clients.json") : Saved))); }
        catch (Exception ex) when (ex is IOException or UnauthorizedAccessException or InvalidDataException) { return []; }
    }

    /// <summary>The newest list. Throws HttpRequestException, OperationCanceledException or InvalidDataException.</summary>
    internal static async Task<List<Client>> FetchAsync()
    {
        if (Client.Embedded() is Client inside) return [inside];
        if (Folder != null)
        {
            var local = Known();
            if (local.Count == 0) throw new InvalidDataException("Local clients.json is missing or invalid. Run release.bat again.");
            return local;
        }
        using var limit = new CancellationTokenSource(TimeSpan.FromSeconds(15));
        byte[] json = await Http.GetByteArrayAsync(ListUrl, limit.Token);
        var list = Read(json);
        Launcher = list?.Launcher is { Version: string version, Url: string url, Sha256: string hash } && VersionRule().IsMatch(version) &&
            HashRule().IsMatch(hash) && url.StartsWith(Downloads, StringComparison.Ordinal) ? list.Launcher : null;
        var clients = Usable(list);
        try
        {
            Directory.CreateDirectory(Client.Root);
            File.WriteAllBytes(Saved, json);
        }
        catch (Exception ex) when (ex is IOException or UnauthorizedAccessException) { } // only for the next time without internet
        return clients;
    }

    private static ClientList? Read(byte[] json)
    {
        try { return JsonSerializer.Deserialize<ClientList>(json, Client.Json); }
        catch (JsonException ex) { throw new InvalidDataException("The version list can’t be read.", ex); }
    }

    // Folder and Name become paths, so nothing but the expected characters is let through.
    private static List<Client> Usable(ClientList? list)
    {
        if (list?.Format > Format) throw new InvalidDataException("There is a new launcher. Get it from GitHub (link in Settings).");
        var clients = (list?.Clients ?? []).Where(client => VersionRule().IsMatch(client.Game) && NameRule().IsMatch(client.Name) && VersionRule().IsMatch(client.Folder) &&
            PackageRule().IsMatch(client.Package) && HashRule().IsMatch(client.Sha256) && client.Url.StartsWith(Downloads, StringComparison.Ordinal))
            .OrderByDescending(client => Version.Parse(client.Game)).ToList();
        return clients.Count != 0 ? clients : throw new InvalidDataException("The version list is empty.");
    }

    /// <summary>The path of the client's DLL, downloaded first when it isn't here or there is a newer one.
    /// Without internet the one from last time is used.</summary>
    internal static async Task<string> GetDllAsync(Client client, Action<int> percent, CancellationToken cancel)
    {
        if (client.Url.Length == 0)
            return Injector.UnpackEmbedded(client) ?? throw new InvalidOperationException("The client is missing from this file. Download the launcher again.");
        if (Folder is string folder)
        {
            // Keep local tests separate from the published client and its offline fallback.
            string source = Path.Combine(folder, client.Name + ".dll");
            string local = Path.Combine(client.DataDir, "local", client.Name + ".dll");
            return await Task.Run(() =>
            {
                if (HashOf(source) != client.Sha256)
                    throw new InvalidOperationException($"Local {client.Name}.dll is missing or differs from clients.json. Rebuild the release.");
                Directory.CreateDirectory(Path.GetDirectoryName(local)!);
                File.Copy(source, local, overwrite: true);
                if (HashOf(local) != client.Sha256)
                    throw new InvalidOperationException("The local client copy failed verification.");
                return local;
            }, cancel);
        }
        if (await Task.Run(() => HashOf(client.Dll), cancel) == client.Sha256) return client.Dll;
        string part = client.Dll + ".part";
        try
        {
            Directory.CreateDirectory(client.DataDir);
            for (bool again = false; ; again = true)
            {
                await DownloadAsync(client.Url, part, percent, cancel);
                if (await HashOfDownloadAsync(part, cancel) == client.Sha256) break;
                if (again) throw new InvalidOperationException("The download was damaged. Press Play to try again.");
                // The list may be from before a new release: once more with the newest one.
                try { client = (await FetchAsync()).Find(newest => newest.Game == client.Game) ?? client; }
                catch (Exception ex) when (ex is HttpRequestException or OperationCanceledException or InvalidDataException) { }
                if (await Task.Run(() => HashOf(client.Dll), cancel) == client.Sha256) return client.Dll;
            }
            File.Move(part, client.Dll, overwrite: true);
            return client.Dll;
        }
        catch (Exception ex) when (IsBlocked(ex)) { throw new InvalidOperationException(Blocked, ex); }
        catch (Exception ex) when (ex is HttpRequestException or IOException || ex is OperationCanceledException && !cancel.IsCancellationRequested)
        {
            if (File.Exists(client.Dll)) return client.Dll;
            throw new InvalidOperationException("Clawz couldn’t be downloaded. Check your internet connection, then press Play again.", ex);
        }
        finally
        {
            try { File.Delete(part); } catch (Exception ex) when (ex is IOException or UnauthorizedAccessException) { }
        }
    }

    private const string Blocked = "Your antivirus seems to block Clawz. Add %LOCALAPPDATA%\\Clawz to its exclusions.";

    // Access denied, gone right after the download, or Windows' own "contains a virus" (225) and "deleted because of a virus" (226).
    private static bool IsBlocked(Exception ex) => ex is UnauthorizedAccessException || ex is FileNotFoundException && Folder == null || ex is IOException && (ex.HResult & 0xFFFF) is 225 or 226;

    // A virus scanner looks at a new file first: it may hold it for a moment, or take it away.
    private static async Task<string> HashOfDownloadAsync(string path, CancellationToken cancel)
    {
        for (int i = 0; i < 20; i++)
        {
            string hash = await Task.Run(() => HashOf(path), cancel);
            if (hash.Length != 0) return hash;
            if (!File.Exists(path)) break;
            await Task.Delay(250, cancel);
        }
        throw new InvalidOperationException(Blocked);
    }

    internal static async Task DownloadAsync(string url, string path, Action<int> percent, CancellationToken cancel)
    {
        // The limit is for silence, not for the whole download: slow lines are fine.
        using var limit = CancellationTokenSource.CreateLinkedTokenSource(cancel);
        limit.CancelAfter(TimeSpan.FromSeconds(20));
        using var answer = await Http.GetAsync(url, HttpCompletionOption.ResponseHeadersRead, limit.Token);
        answer.EnsureSuccessStatusCode();
        long size = answer.Content.Headers.ContentLength ?? 0, done = 0;
        await using var from = await answer.Content.ReadAsStreamAsync(limit.Token);
        await using var to = File.Create(path);
        var buffer = new byte[1 << 16];
        for (int read; (read = await from.ReadAsync(buffer, limit.Token)) != 0;)
        {
            limit.CancelAfter(TimeSpan.FromSeconds(20));
            if ((done += read) > MaxDll) throw new IOException("The download is too large.");
            await to.WriteAsync(buffer.AsMemory(0, read), limit.Token);
            if (size > 0) percent((int)Math.Min(100, done * 100 / size));
        }
    }

    internal static string HashOf(string path)
    {
        try
        {
            using var file = File.OpenRead(path);
            return Convert.ToHexString(SHA256.HashData(file)).ToLowerInvariant();
        }
        catch (Exception ex) when (ex is IOException or UnauthorizedAccessException) { return ""; }
    }
}
