using System.ComponentModel;
using System.Diagnostics;
using System.IO;
using System.Windows;
using System.Windows.Controls;
using System.Windows.Input;
using System.Windows.Media;
using System.Windows.Threading;

namespace ClawzLauncher;

/// <summary>One line of the version list.</summary>
internal sealed class VersionEntry(Client client) : INotifyPropertyChanged
{
    private string state = "";

    public Client Client => client;
    public string Title => "Minecraft " + client.GameVersion;

    /// <summary>What it takes to play it.</summary>
    public string State
    {
        get => state;
        set
        {
            state = value;
            PropertyChanged?.Invoke(this, new PropertyChangedEventArgs(nameof(State)));
        }
    }

    /// <summary>The client's own version ("1.1.0").</summary>
    public string ClientVersion
    {
        get
        {
            if (client.Version.Length != 0) return client.Version;
            using var stream = typeof(VersionEntry).Assembly.GetManifestResourceStream("client.version");
            return stream == null ? "?" : new StreamReader(stream).ReadToEnd().Trim();
        }
    }

    public event PropertyChangedEventHandler? PropertyChanged;
}

public partial class LauncherWindow : Window
{
    private List<Client> clients = [];
    private List<VersionEntry> entries = [];
    private bool fetched, fetching; // the newest list is here / on its way
    private bool filling, picked; // the list is being filled / the user chose a version in this window
    private string listError = ""; // why there is no list
    private Installation installation = Installation.Read();
    private bool launching, checking;
    private bool updating, updateTried;
    private string launchError = "";
    private readonly Brush plain; // the window without the Christmas picture
    private Brush? picture;
    private CancellationTokenSource? opening; // set while waiting for the game: closing the window is fine then

    public LauncherWindow()
    {
        InitializeComponent();
        DirectXChoice.ItemsSource = new DirectXEntry[] { new("", "Default"), new("11", "DirectX 11"), new("12", "DirectX 12") };
        ClientVersion.Text = Catalog.Folder == null ? LauncherVersion : $"Local build · {LauncherVersion}";
        if (Catalog.Folder != null) Title = "Clawz - Local build";
        plain = Frame.Background;
        ShowScene(true);
        PackImport.KeepPath();
        ShowClients(Catalog.Known());
        Loaded += async (_, _) =>
        {
            if (Preferences.Sync && clients.Count > 1) await Task.Run(() => Sync(() => { SettingsSync.Collect(clients); return true; }));
            await FetchAsync();
        };
        Activated += async (_, _) =>
        {
            if (!IsLoaded) return;
            await RefreshAsync();
            await FetchAsync();
        };
        MouseMove += (_, e) => Scene.LookAt(e.GetPosition(Scene));
        MouseLeave += (_, _) => Scene.Center();
    }

    private CatView Scene => picture != null ? Christmas : Home;

    /// <summary>The cat's scene, or none of it behind the settings.</summary>
    private void ShowScene(bool shown)
    {
        picture = ChristmasScene.Shown ? picture ?? Christmas.Picture() : null;
        bool christmas = picture != null;
        Scene.ShowCat(white: Selected?.Client.Gdk ?? true);
        Home.Visibility = shown && !christmas ? Visibility.Visible : Visibility.Collapsed;
        Christmas.Visibility = shown && christmas ? Visibility.Visible : Visibility.Collapsed;
        Frame.Background = shown && christmas ? picture : plain;
        // Text that lies on the picture.
        StatusBox.Background = christmas ? new SolidColorBrush(Color.FromArgb(0xD8, 0x1C, 0x1B, 0x25)) : null;
        StatusBox.Padding = christmas ? new Thickness(10, 6, 10, 6) : new Thickness(4, 0, 4, 0);
        var onPicture = new SolidColorBrush(Color.FromRgb(0xE4, 0xE0, 0xEE));
        Status.Foreground = christmas ? onPicture : new SolidColorBrush(Color.FromRgb(0xA9, 0xA9, 0xBD));
        MenuHint.Foreground = christmas ? onPicture : new SolidColorBrush(Color.FromRgb(0xB7, 0xB2, 0xC6));
    }

    /// <summary>Null while there is no list.</summary>
    private VersionEntry? Selected => (VersionEntry?)Versions.SelectedItem;

    private void ShowClients(List<Client> list)
    {
        string? keep = picked ? Selected?.Client.Game : Preferences.LastVersion;
        filling = true;
        clients = list;
        entries = clients.ConvertAll(client => new VersionEntry(client) { State = installation.State(client) });
        Versions.ItemsSource = entries;
        Versions.IsEnabled = entries.Count != 0;
        if (entries.Count != 0) Versions.SelectedIndex = clients.IndexOf(clients.Find(client => picked && client.Game == keep) ?? installation.Pick(clients, keep));
        else ShowAbout();
        filling = false;
        ShowHome();
    }

    /// <summary>Gets the newest list once. If that didn't work: again when the window is activated, and every few seconds while there is none.</summary>
    private async Task FetchAsync()
    {
        if (fetched || fetching || launching) return;
        fetching = true;
        try
        {
            var list = await Catalog.FetchAsync();
            while (Versions.IsDropDownOpen) await Task.Delay(200);
            if (!launching) // PlayClick gets it itself
            {
                fetched = true;
                ShowClients(list);
            }
        }
        catch (InvalidDataException ex) { listError = ex.Message; }
        catch (Exception ex) when (ex is System.Net.Http.HttpRequestException or OperationCanceledException)
        {
            listError = "The versions couldn’t be loaded. Check your internet connection.";
        }
        fetching = false;
        if (launching) return;
        ShowHome();
        await UpdateAsync();
        if (clients.Count != 0) return;
        await Task.Delay(5000);
        if (IsVisible) await FetchAsync();
    }

    private static string LauncherVersion => "Launcher " + typeof(LauncherWindow).Assembly.GetName().Version?.ToString(3);

    /// <summary>Once per start: the launcher of the newest release takes this one's place. If that doesn't work, this one just goes on.</summary>
    private async Task UpdateAsync()
    {
        if (updateTried || launching || Catalog.Launcher == null) return;
        updateTried = true;
        updating = Updater.HasNewer;
        ShowHome();
        bool ready = await Updater.PrepareAsync();
        updating = false;
        if (ready)
        {
            Close();
            return;
        }
        if (Updater.HasNewer) ClientVersion.Text = $"{LauncherVersion} ({Catalog.Launcher.Version} is on GitHub)";
        ShowHome();
    }

    private void DragHeader(object sender, MouseButtonEventArgs e)
    {
        if (e.ButtonState == MouseButtonState.Pressed) DragMove();
    }

    private void CloseClick(object sender, RoutedEventArgs e) => Close();

    /// <summary>Minecraft may have been installed, updated or switched meanwhile.</summary>
    private async Task RefreshAsync()
    {
        if (checking || launching) return;
        checking = true;
        try { installation = await Task.Run(Installation.Read); }
        finally { checking = false; }
        foreach (var entry in entries) entry.State = installation.State(entry.Client);
        if (!launching) ShowHome();
    }

    /// <summary>The hint and the Play button for the selected version.</summary>
    private void ShowHome()
    {
        if (updating)
        {
            ShowStatus("Updating the launcher…");
            Play.IsEnabled = false;
            return;
        }
        if (Selected is not VersionEntry selected)
        {
            ShowStatus(listError.Length != 0 ? listError : "Loading the versions…");
            Play.IsEnabled = false;
            return;
        }
        ShowStatus(launchError.Length != 0 ? launchError : installation.Hint(selected.Client, clients));
        Play.IsEnabled = installation.CanPlay(selected.Client);
    }

    private void ShowStatus(string text)
    {
        Status.Text = text;
        Status.Visibility = HomeActions.Visibility == Visibility.Visible && text.Length != 0 ? Visibility.Visible : Visibility.Collapsed;
    }

    private void VersionChanged(object sender, SelectionChangedEventArgs e)
    {
        if (Selected is not VersionEntry selected) return;
        picked |= !filling;
        var client = selected.Client;
        launchError = "";
        Scene.ShowCat(white: client.Gdk);
        ShowAbout();
        ExtraFolder.Content = Minecraft.ExtraFolderName(client);
        ShowHome();
    }

    private void ShowAbout()
    {
        string from = Catalog.Folder != null ? "Using local clients from " + Catalog.Folder : Client.Embedded() != null ? "Your settings stay on your PC." : "Clawz comes from GitHub, your settings stay on your PC.";
        About.Text = (Selected is VersionEntry selected ? $"Clawz {selected.ClientVersion} for Minecraft {selected.Client.GameVersion}\n" : "") + "Free, no account. " + from;
    }

    private string FolderTitle => Selected is VersionEntry selected ? "Folders of " + selected.Client.GameVersion : "Folders";

    private void SettingsClick(object sender, RoutedEventArgs e)
    {
        if (launching) return;
        ShowScene(false);
        HomeActions.Visibility = Status.Visibility = Visibility.Collapsed;
        SettingsPanel.Visibility = SettingsHeader.Visibility = Visibility.Visible;
        FolderHeading.Text = FolderTitle;
        LinkHeading.Text = LinkTitle;
        FolderButtons.IsEnabled = Selected != null;
        ShowSync();
        DiscordSwitch.IsChecked = Preferences.Discord;
        PacksSwitch.IsChecked = PackImport.Registered;
        DirectXChoice.SelectedValue = Preferences.DirectX ?? "";
        ChristmasSwitch.IsChecked = Preferences.Christmas;
        Play.IsDefault = false;
        Back.Focus();
    }

    private void BackClick(object sender, RoutedEventArgs e)
    {
        SettingsPanel.Visibility = SettingsHeader.Visibility = Visibility.Collapsed;
        ShowScene(true);
        HomeActions.Visibility = Visibility.Visible;
        ShowHome();
        Play.IsDefault = true;
        SettingsButton.Focus();
    }

    protected override void OnPreviewKeyDown(KeyEventArgs e)
    {
        if (e.Key == Key.Escape && SettingsPanel.Visibility == Visibility.Visible)
        {
            BackClick(this, e);
            e.Handled = true;
        }
        base.OnPreviewKeyDown(e);
    }

    private void OpenFolderClick(object sender, RoutedEventArgs e)
    {
        if (Selected?.Client is not Client client) return;
        try
        {
            string? path = sender == ConfigsFolder ? Minecraft.Configs(client) : sender == PacksFolder ? Minecraft.ResourcePacks(client) : Minecraft.ExtraFolder(client);
            if (path == null)
            {
                FolderHeading.Text = installation.IsActive(client) || client.Gdk ? $"Open Minecraft {client.GameVersion} once to set up its folders."
                    : $"This folder only exists while {client.GameVersion} is the active version.";
                return;
            }
            var folder = Directory.CreateDirectory(path);
            var explorer = Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.Windows), "explorer.exe");
            using var process = Process.Start(new ProcessStartInfo(explorer) { UseShellExecute = false, ArgumentList = { folder.FullName } });
            FolderHeading.Text = FolderTitle;
        }
        catch (Exception ex) when (ex is IOException or Win32Exception or UnauthorizedAccessException)
        {
            FolderHeading.Text = "Windows couldn’t open that folder.";
        }
    }

    /// <summary>A problem with the settings must not keep anybody from playing: it is shown in Settings.</summary>
    private static bool Sync(Func<bool> action)
    {
        try
        {
            bool changed = action();
            Preferences.SyncError = null;
            return changed;
        }
        catch (Exception ex)
        {
            Preferences.SyncError = ex.Message;
            return false;
        }
    }

    private void ShowSync(List<Client>? choice = null)
    {
        static Visibility When(bool shown) => shown ? Visibility.Visible : Visibility.Collapsed;
        bool sync = clients.Count > 1, discord = clients.Exists(client => client.Gdk), christmas = ChristmasScene.IsSeason(DateTime.Now);
        SyncRow.Visibility = When(sync);
        DiscordSwitch.Visibility = PacksSwitch.Visibility = PacksLine.Visibility = When(discord);
        DirectXLine.Visibility = DirectXRow.Visibility = When(clients.Exists(client => client.RendererChoice.Length != 0));
        GeneralLine.Visibility = When(sync && discord);
        ChristmasSwitch.Visibility = When(christmas);
        ChristmasLine.Visibility = When(christmas && (sync || discord));
        General.Visibility = When(sync || discord || christmas);
        SyncSwitch.IsChecked = choice != null || Preferences.Sync;
        SyncChoice.ItemsSource = choice;
        SyncText.Text = choice != null ? "Start with the settings of"
            : Preferences.Sync && Preferences.SyncError is string error ? error
            : "Keybinds, features, HUD and configs. What a version doesn’t have is skipped.";
    }

    private void SyncClick(object sender, RoutedEventArgs e)
    {
        if (SyncChoice.ItemsSource != null || Preferences.Sync) // changed their mind, or off: every version keeps what it has
        {
            Preferences.Sync = false;
            ShowSync();
            return;
        }
        var choice = SettingsSync.WithSettings(clients);
        if (choice.Count > 1) ShowSync(choice);
        else StartSync(choice.FirstOrDefault());
    }

    private void SyncChoiceClick(object sender, RoutedEventArgs e) => StartSync((Client)((Button)sender).DataContext);

    private void StartSync(Client? source)
    {
        Preferences.Sync = Sync(() => { SettingsSync.Start(clients, source); return true; });
        string? error = Preferences.SyncError;
        ShowSync();
        if (error != null) SyncText.Text = error;
    }

    private void DiscordChanged(object sender, RoutedEventArgs e)
    {
        Preferences.Discord = DiscordSwitch.IsChecked == true;
        DiscordSwitch.IsChecked = Preferences.Discord; // what was saved
    }

    private void PacksChanged(object sender, RoutedEventArgs e)
    {
        bool on = PacksSwitch.IsChecked == true;
        if (on == PackImport.Registered) return;
        try { PackImport.Registered = on; }
        catch (Exception ex) when (ex is IOException or UnauthorizedAccessException or System.Security.SecurityException) { PacksText.Text = "Windows didn’t allow it."; }
        PacksSwitch.IsChecked = PackImport.Registered;
    }

    private sealed record DirectXEntry(string Value, string Title, string State = "");

    private void DirectXChanged(object sender, SelectionChangedEventArgs e)
    {
        if (DirectXChoice.SelectedValue is not string chosen) return;
        Preferences.DirectX = chosen.Length != 0 ? chosen : null;
        DirectXChoice.SelectedValue = Preferences.DirectX ?? ""; // what was saved
    }

    private void ChristmasChanged(object sender, RoutedEventArgs e)
    {
        Preferences.Christmas = ChristmasSwitch.IsChecked == true;
        ChristmasSwitch.IsChecked = Preferences.Christmas; // what was saved
    }

    private const string LinkTitle = "Links";

    private void OpenLinkClick(object sender, RoutedEventArgs e)
    {
        string link = sender == ClawzLink ? Catalog.Repository : "https://github.com/BedrockLauncher/BedrockLauncher/releases/latest";
        try
        {
            using var browser = Process.Start(new ProcessStartInfo(link) { UseShellExecute = true });
            LinkHeading.Text = LinkTitle;
        }
        catch (Win32Exception) { LinkHeading.Text = "Windows couldn’t open the link."; }
    }

    protected override void OnClosing(CancelEventArgs e)
    {
        base.OnClosing(e);
        if (opening != null) opening.Cancel();
        else if (launching) e.Cancel = true; // loading the client takes a moment
    }

    private void SetPlay(string text, bool enabled)
    {
        PlayText.Text = text;
        PlayIcon.Visibility = text == "Play" ? Visibility.Visible : Visibility.Collapsed;
        System.Windows.Automation.AutomationProperties.SetName(Play, text);
        Play.IsEnabled = enabled;
    }

    private async void PlayClick(object sender, RoutedEventArgs e)
    {
        if (launching)
        {
            opening?.Cancel(); // the button says Cancel while it waits for Bedrock Launcher
            return;
        }
        if (Selected?.Client is not Client client) return;
        launching = true;
        launchError = "";
        Preferences.LastVersion = client.GameVersion;
        bool sync = Preferences.Sync && clients.Count > 1;
        Scene.MotionEnabled = false;
        Versions.IsEnabled = SettingsButton.IsEnabled = false;
        SetPlay("Starting…", false);
        ShowStatus(Catalog.Folder == null ? "Checking Clawz…" : "Checking local build…");
        try
        {
            await Dispatcher.Yield(DispatcherPriority.Background); // repaint before Windows activates the game
            opening = new CancellationTokenSource();
            // Before the game: a failed download shouldn't leave it open without Clawz.
            if (!fetched)
            {
                try { client = (await Catalog.FetchAsync()).Find(newest => newest.Game == client.Game) ?? client; }
                catch (Exception ex) when (ex is System.Net.Http.HttpRequestException or OperationCanceledException or InvalidDataException) { }
            }
            string dll = await Catalog.GetDllAsync(client, percent => ShowStatus($"Downloading Clawz… {percent}%"), opening.Token);
            ShowStatus("Opening Minecraft…");
            using Process game = await Minecraft.OpenAsync(client, () =>
            {
                SetPlay("Cancel", true);
                ShowStatus(installation.NextStep(client));
            }, opening.Token);
            opening.Token.ThrowIfCancellationRequested();
            opening = null;
            SetPlay("Starting…", false);
            ShowStatus("Loading Clawz…");
            // A game that is already running is fine: a copy in it is taken out first (its settings are saved).
            string? error = await Task.Run(() =>
                Injector.IsLoaded(client, game, dll) && !(sync && Sync(() => SettingsSync.Apply(clients, client, write: false))) ? null
                : Injector.Inject(client, game, dll, _ => { }, () => { if (sync) Sync(() => SettingsSync.Apply(clients, client)); }));
            if (error != null) throw new InvalidOperationException(error);
            if (sync && !client.Gdk) App.StartCollector(game.Id);
            launching = false;
            Close();
            return;
        }
        catch (OperationCanceledException) { } // Cancel, or the window was closed
        catch (Exception ex) { launchError = ex.Message; }
        opening = null;
        launching = false;
        Scene.MotionEnabled = true;
        Versions.IsEnabled = SettingsButton.IsEnabled = true;
        SetPlay("Play", true);
        await RefreshAsync();
    }
}
