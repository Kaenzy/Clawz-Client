using System.Windows;

namespace ClawzLauncher;

public partial class App : Application
{
    private Mutex? instance;

    protected override void OnStartup(StartupEventArgs e)
    {
        if (e.Args is [var file] && PackImport.IsPack(file)) // double-clicked; also while a launcher window is open
        {
            PackImport.Open(file);
            Shutdown();
            return;
        }
        if (e.Args is ["--release", var folder]) Catalog.Folder = System.IO.Path.GetFullPath(folder);
        if (e.Args is ["--collect", var id] && int.TryParse(id, out int pid))
        {
            CollectAfter(pid);
            Shutdown();
            return;
        }
        if (e.Args is ["--replace", var old, var target] && int.TryParse(old, out int oldPid))
        {
            Updater.Replace(oldPid, target);
            Shutdown();
            return;
        }
        Updater.JustUpdated = e.Args is ["--updated"];
        instance = new Mutex(true, @"Local\Clawz.Launcher", out bool first);
        if (!first)
        {
            Shutdown();
            return;
        }
        base.OnStartup(e);
    }

    /// <summary>Bedrock Launcher takes 1.1.5's data folder away when it switches versions, so the settings are fetched as soon as
    /// the game has been closed. No window, and not the instance the mutex is about.</summary>
    internal static void StartCollector(int pid)
    {
        if (Environment.ProcessPath is string exe)
            using (System.Diagnostics.Process.Start(new System.Diagnostics.ProcessStartInfo(exe) { UseShellExecute = false, ArgumentList = { "--collect", pid.ToString() } })) { }
    }

    private static void CollectAfter(int pid)
    {
        try
        {
            using (var game = System.Diagnostics.Process.GetProcessById(pid)) game.WaitForExit();
        }
        catch (Exception ex) when (ex is ArgumentException or InvalidOperationException or System.ComponentModel.Win32Exception) { } // already closed
        if (!Preferences.Sync) return;
        try { SettingsSync.Collect(Catalog.Known()); }
        catch (Exception ex) { Preferences.SyncError = ex.Message; }
    }

    protected override void OnExit(ExitEventArgs e)
    {
        instance?.Dispose();
        base.OnExit(e);
    }
}
