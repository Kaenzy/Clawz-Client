using System.IO;
using System.Text;
using System.Text.Json;

namespace ClawzLauncher;

/// <summary>"Same settings in all versions": every client keeps its own clawz.cfg and configs\*.cfg; the launcher holds one
/// complete copy with all settings of all versions. Collect takes over what was changed in a version since it was last here;
/// Apply puts the copy next to a version's clawz.cfg as shared.cfg just before its client is loaded.
/// Nothing here knows what a version has: the clients write what a value means behind it ("1|c:Flux" a choice, "90.000|s:%" a
/// slider and its unit: Kind in shared\src\core\config.cpp) and take only what fits them. The rest stays in the copy, one
/// value per kind, for the versions it is for.</summary>
internal static class SettingsSync
{
    private const string Main = "clawz.cfg", Shared = "shared.cfg", Taken = "# taken", ActiveConfig = "client|activeConfig", SharedId = "client|shared";

    internal sealed class Entry
    {
        public string Value { get; set; } = "";
        public DateTime Time { get; set; } // when it was changed: the newest change wins
    }

    internal sealed class State
    {
        /// <summary>File ("clawz.cfg", "configs\name.cfg") -> name ("section|key", see Name) -> value.</summary>
        public Dictionary<string, Dictionary<string, Entry>> Files { get; set; } = [];
        /// <summary>Game version -> file -> name -> value, as it was at the last Collect or Apply.</summary>
        public Dictionary<string, Dictionary<string, Dictionary<string, string>>> Seen { get; set; } = [];
        /// <summary>Game version -> the shared.cfg it got last.</summary>
        public Dictionary<string, GivenFile> Given { get; set; } = [];
    }

    internal sealed class GivenFile
    {
        public string Id { get; set; } = "";
        public Dictionary<string, string> Values { get; set; } = [];
    }

    private static string StatePath => Path.Combine(Client.Root, "settings.json");
    private static readonly object Lock = new();

    /// <summary>The versions with settings that can be read now.</summary>
    internal static List<Client> WithSettings(IEnumerable<Client> clients) =>
        clients.Where(client => Minecraft.SettingsFolder(client) is string folder && File.Exists(Path.Combine(folder, Main))).ToList();

    /// <summary>Turned on: the copy starts with the settings of <paramref name="source"/> (null: there are none yet).</summary>
    internal static void Start(IReadOnlyList<Client> clients, Client? source)
    {
        lock (Lock)
        {
            foreach (var client in WithSettings(clients)) Backup(client);
            var state = new State();
            if (source != null) state.Seen[source.Game] = [];
            CollectInto(state, clients);
            Save(state);
        }
    }

    /// <summary>Takes over what was changed in the versions.</summary>
    internal static void Collect(IReadOnlyList<Client> clients)
    {
        lock (Lock)
        {
            var state = Load();
            CollectInto(state, clients);
            Save(state);
        }
    }

    /// <summary>Collects, then gives <paramref name="client"/> the settings. True when that changes something in its files;
    /// <paramref name="write"/> = false only looks.</summary>
    internal static bool Apply(IReadOnlyList<Client> clients, Client client, bool write = true)
    {
        lock (Lock)
        {
            var state = Load();
            CollectInto(state, clients);
            bool changed = ApplyTo(state, client, write);
            if (write) Save(state);
            return changed;
        }
    }

    private static void CollectInto(State state, IEnumerable<Client> clients)
    {
        foreach (var client in WithSettings(clients))
        {
            if (!state.Seen.TryGetValue(client.Game, out var seen)) continue; // never got the shared settings: its own don't count yet
            string folder = Minecraft.SettingsFolder(client)!;
            var files = FilesIn(folder);
            // What the client made of the shared settings when it loaded them: everything else in there was changed since.
            string shared = Path.Combine(folder, Shared);
            if (File.Exists(shared) && Read(shared) is string taken && taken.StartsWith(Taken, StringComparison.Ordinal))
            {
                seen[Main] = Parse(client, taken);
                foreach (var (name, value) in seen[Main]) Add(state, Main, name, value, File.GetLastWriteTimeUtc(shared));
                File.Delete(shared);
            }
            foreach (string file in files)
            {
                string path = Path.Combine(folder, file);
                var now = Parse(client, Read(path));
                var before = seen.GetValueOrDefault(file) ?? [];
                var time = File.GetLastWriteTimeUtc(path);
                var changes = now.Where(pair => !Same(before.GetValueOrDefault(pair.Key), pair.Value)).ToList();
                if (changes.Count != 0 && !state.Files.ContainsKey(file)) changes = [.. now]; // new, or deleted in another version but changed here
                foreach (var (name, value) in changes)
                    if (file == Main && before.Count != 0 && !before.ContainsKey(name) && !OlderNames(name).Any(old => before.TryGetValue(old, out string? was) && was != value.Split('|')[0]))
                        Add(state, file, name, value, time); // new in this version, or only written in the new way: nobody changed it
                    else Set(state, file, name, value, time);
                if (before.ContainsKey(ActiveConfig) && !now.ContainsKey(ActiveConfig)) state.Files.GetValueOrDefault(file)?.Remove(ActiveConfig);
                seen[file] = now;
            }
            foreach (string file in seen.Keys.Except(files).ToList()) // a config deleted in this version
            {
                seen.Remove(file);
                state.Files.Remove(file);
            }
        }
    }

    /// <summary>Only when the shared settings don't have it yet.</summary>
    private static void Add(State state, string file, string name, string value, DateTime time)
    {
        string key = name.Split('\t')[0];
        if (name == ActiveConfig || state.Files.GetValueOrDefault(file) is { } entries &&
            (entries.ContainsKey(name) || name[^4..] is "?gdk" or "?uwp" && entries.Keys.Any(other => other.Split('\t')[0] == key))) return;
        Set(state, file, name, value, time);
    }

    private static void Set(State state, string file, string name, string value, DateTime time)
    {
        if (name is SharedId or "client|activeHash") return; // each version's own
        if (!state.Files.TryGetValue(file, out var entries)) state.Files[file] = entries = [];
        if (entries.TryGetValue(name, out var entry) && (entry.Time > time || Same(entry.Value, value))) return;
        entries[name] = new Entry { Value = value, Time = time };
        foreach (string old in OlderNames(name)) entries.Remove(old);
    }

    private static bool ApplyTo(State state, Client client, bool write)
    {
        if (Minecraft.SettingsFolder(client) is not string folder) return false;
        var files = FilesIn(folder);
        if (!state.Seen.TryGetValue(client.Game, out var seen))
        {
            if (write) Backup(client);
            state.Seen[client.Game] = seen = [];
            // What only this version has joins the shared settings.
            foreach (string file in files)
            {
                string path = Path.Combine(folder, file);
                seen[file] = Parse(client, Read(path));
                foreach (var (name, value) in seen[file])
                    Add(state, file, name, value, File.GetLastWriteTimeUtc(path));
            }
        }
        bool changed = GiveMain(state, client, folder, files.Contains(Main), write);
        foreach (var (file, entries) in state.Files.Where(pair => pair.Key != Main))
        {
            string path = Path.Combine(folder, file);
            var before = files.Contains(file) ? Parse(client, Read(path)) : [];
            var after = new Dictionary<string, string>(before);
            foreach (var (name, entry) in entries.Where(pair => IsFor(client, pair.Key)))
            {
                after[name] = entry.Value;
                foreach (string old in OlderNames(name)) after.Remove(old);
            }
            seen[file] = after;
            if (after.Count == before.Count && after.All(pair => Same(before.GetValueOrDefault(pair.Key), pair.Value))) continue;
            changed = true;
            if (write) WriteFile(path, $"# Clawz config: {Path.GetFileNameWithoutExtension(file)}", after);
        }
        foreach (string file in files.Where(file => file != Main && !state.Files.ContainsKey(file))) // a config deleted in another version
        {
            changed = true;
            seen.Remove(file);
            if (write) File.Delete(Path.Combine(folder, file));
        }
        return changed;
    }

    /// <summary>shared.cfg: the client puts it over its own settings and notes the id in clawz.cfg.</summary>
    private static bool GiveMain(State state, Client client, string folder, bool played, bool write)
    {
        if (!state.Files.TryGetValue(Main, out var entries)) return false;
        var now = played ? Parse(client, Read(Path.Combine(folder, Main))) : [];
        var values = entries.Where(pair => IsFor(client, pair.Key)).ToDictionary(pair => pair.Key, pair => pair.Value.Value);
        if (now.ContainsKey(ActiveConfig)) values.TryAdd(ActiveConfig, ""); // none is active any more
        // What the client got last time and didn't take isn't for it.
        var given = state.Given.GetValueOrDefault(client.Game) is GivenFile last && now.GetValueOrDefault(SharedId) == last.Id ? last.Values : [];
        if (played && values.All(pair => Same(now.GetValueOrDefault(pair.Key), pair.Value) || Same(given.GetValueOrDefault(pair.Key), pair.Value)))
        {
            if (write) File.Delete(Path.Combine(folder, Shared)); // one that no client took
            return false;
        }
        if (!write) return true;
        string id = DateTime.UtcNow.Ticks.ToString();
        WriteFile(Path.Combine(folder, Shared), "# " + id, values);
        state.Given[client.Game] = new GivenFile { Id = id, Values = values };
        return true;
    }

    /// <summary>"section|key"; a module's setting with the kind of its value behind it, so values of different kinds don't replace each other.
    /// Clients from before the kinds wrote none: such a value is only for versions of the same family.</summary>
    private static string Name(Client client, string section, string key, string value)
    {
        string name = section + "|" + key;
        if (!key.StartsWith("set:", StringComparison.Ordinal)) return name;
        int at = value.IndexOf('|');
        return name + "\t" + (at < 0 ? client.Gdk ? "?gdk" : "?uwp" : value[(at + 1)..].StartsWith("c:", StringComparison.Ordinal) ? "c" : value[(at + 1)..]);
    }

    private static bool IsFor(Client client, string name) => !name.EndsWith(client.Gdk ? "\t?uwp" : "\t?gdk", StringComparison.Ordinal);

    private static string[] OlderNames(string name) =>
        name.Split('\t') is [var key, var kind] && kind[0] != '?' ? [key + "\t?gdk", key + "\t?uwp"] : [];

    /// <summary>A choice is its name, the number in front can be another one in each version.</summary>
    private static bool Same(string? a, string? b) =>
        a == b || a != null && b != null && a.IndexOf("|c:", StringComparison.Ordinal) is >= 0 and int x && b.IndexOf("|c:", StringComparison.Ordinal) is >= 0 and int y && a[x..] == b[y..];

    private static List<string> FilesIn(string folder)
    {
        var files = new List<string>();
        if (File.Exists(Path.Combine(folder, Main))) files.Add(Main);
        else return files; // emptied by a reinstall or by Bedrock Launcher: that doesn't mean the configs were deleted
        string configs = Path.Combine(folder, "configs");
        if (Directory.Exists(configs)) files.AddRange(Directory.GetFiles(configs, "*.cfg").Select(path => @"configs\" + Path.GetFileName(path)));
        return files;
    }

    // Byte for byte: names of resource packs can hold bytes that are no UTF-8.
    private static string Read(string path) => File.ReadAllText(path, Encoding.Latin1);

    /// <summary>The format of shared\src\core\config.cpp: name -> value.</summary>
    private static Dictionary<string, string> Parse(Client client, string text)
    {
        var values = new Dictionary<string, string>();
        string section = "";
        foreach (string line in text.Replace("\r", "").Split('\n'))
        {
            if (line.Length == 0 || line[0] == '#') continue;
            int at = line.IndexOf('=');
            if (line[0] == '[') section = line.Trim('[', ']');
            else if (at > 0) values[Name(client, section, line[..at], line[(at + 1)..])] = line[(at + 1)..];
        }
        return values;
    }

    private static void WriteFile(string path, string header, Dictionary<string, string> values)
    {
        var text = new StringBuilder(header + "\n");
        foreach (var section in values.GroupBy(pair => pair.Key[..pair.Key.IndexOf('|')]))
        {
            text.Append("\n[").Append(section.Key).Append("]\n");
            foreach (var (name, value) in section) text.Append(name.Split('\t')[0].AsSpan(section.Key.Length + 1)).Append('=').Append(value).Append('\n');
        }
        Directory.CreateDirectory(Path.GetDirectoryName(path)!);
        File.WriteAllText(path, text.ToString(), Encoding.Latin1); // in place: a UWP game's file keeps its permissions
    }

    private static void Backup(Client client)
    {
        string folder = Minecraft.SettingsFolder(client)!, to = Path.Combine(Client.Root, "backup", $"{DateTime.Now:yyyy-MM-dd HH-mm-ss}", client.Folder);
        foreach (string file in FilesIn(folder))
        {
            string path = Path.Combine(to, file);
            Directory.CreateDirectory(Path.GetDirectoryName(path)!);
            File.Copy(Path.Combine(folder, file), path, overwrite: true);
        }
    }

    private static State Load()
    {
        // Unreadable or gone: not the moment to guess which version is right. The switch then starts it over.
        try { return JsonSerializer.Deserialize<State>(File.ReadAllBytes(StatePath)) ?? throw new JsonException(); }
        catch (Exception ex) when (ex is JsonException or FileNotFoundException) { throw new InvalidDataException("The shared settings can’t be read. Turn this off and on again.", ex); }
    }

    private static void Save(State state)
    {
        Directory.CreateDirectory(Client.Root);
        File.WriteAllBytes(StatePath + ".tmp", JsonSerializer.SerializeToUtf8Bytes(state));
        File.Move(StatePath + ".tmp", StatePath, overwrite: true);
    }
}
