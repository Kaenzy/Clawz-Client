using System.ComponentModel;
using System.Diagnostics;
using System.IO;
using System.Net.Http;

namespace ClawzLauncher;

/// <summary>Replaces this launcher with the one of the newest release. The new one is downloaded to %LOCALAPPDATA%\Clawz\update and
/// started from there; only when it runs does this one close, and the new one takes its place and starts there. So a launcher that
/// doesn't run on this PC (blocked, needs a newer .NET) never replaces one that does.</summary>
internal static class Updater
{
    private static string Folder => Path.Combine(Client.Root, "update");
    private static string Ready(int pid) => @"Local\Clawz.Update." + pid;

    /// <summary>Started by an update: if it is still not the newest one, trying again right away would never end.</summary>
    internal static bool JustUpdated;

    internal static bool HasNewer => Catalog.Launcher is Catalog.LauncherFile newest && Version.Parse(newest.Version) > typeof(Updater).Assembly.GetName().Version;

    /// <summary>True: the new launcher waits for this one to close. False: there is none, or it can't be used; nothing has changed.</summary>
    internal static async Task<bool> PrepareAsync()
    {
        if (!HasNewer)
        {
            Try(() => { if (Directory.Exists(Folder)) Directory.Delete(Folder, recursive: true); });
            return false;
        }
        var newest = Catalog.Launcher!;
        if (JustUpdated || Preferences.FailedLauncher == newest.Version || Environment.ProcessPath is not string self || SeveralRun(self)) return false;
        string exe = Path.Combine(Folder, "Clawz.exe"), next = self + ".new";
        try
        {
            using var limit = new CancellationTokenSource(TimeSpan.FromSeconds(30)); // Play waits for this
            Directory.CreateDirectory(Folder);
            if (await Task.Run(() => Catalog.HashOf(exe)) != newest.Sha256)
            {
                await Catalog.DownloadAsync(newest.Url, exe, _ => { }, limit.Token);
                if (await Task.Run(() => Catalog.HashOf(exe)) != newest.Sha256) return false;
            }
            File.Copy(exe, next, overwrite: true); // fails here, not later, where this folder can't be written to
            using var ready = new EventWaitHandle(false, EventResetMode.ManualReset, Ready(Environment.ProcessId));
            using var process = Process.Start(new ProcessStartInfo(exe) { UseShellExecute = false, ArgumentList = { "--replace", Environment.ProcessId.ToString(), self } });
            if (await Task.Run(() => ready.WaitOne(TimeSpan.FromSeconds(15)))) return true;
            Try(() => process?.Kill());
            Preferences.FailedLauncher = newest.Version;
        }
        catch (Win32Exception) { Preferences.FailedLauncher = newest.Version; } // Windows doesn't let it start
        catch (Exception ex) when (ex is IOException or UnauthorizedAccessException or HttpRequestException or OperationCanceledException) { }
        Try(() => File.Delete(next));
        return false;
    }

    /// <summary>The new launcher, started by the old one: takes its place once it has closed, then starts there.</summary>
    internal static void Replace(int pid, string target)
    {
        string next = target + ".new";
        try
        {
            using var old = Process.GetProcessById(pid);
            using (var ready = EventWaitHandle.OpenExisting(Ready(pid))) ready.Set();
            old.WaitForExit(TimeSpan.FromSeconds(20));
        }
        catch (Exception ex) when (ex is ArgumentException or InvalidOperationException or WaitHandleCannotBeOpenedException) { } // already closed
        for (int i = 0; i < 20 && File.Exists(next); i++) // a virus scanner may still hold the file
        {
            Try(() => File.Move(next, target, overwrite: true));
            if (File.Exists(next)) Thread.Sleep(250);
        }
        Try(() => File.Delete(next));
        Try(() => { using (Process.Start(new ProcessStartInfo(target) { UseShellExecute = false, ArgumentList = { "--updated" } })) { } });
    }

    // One that waits for 1.1.5 to close (App.StartCollector) keeps the file in use.
    private static bool SeveralRun(string self)
    {
        var all = Process.GetProcessesByName(Path.GetFileNameWithoutExtension(self));
        foreach (var process in all) process.Dispose();
        return all.Length > 1;
    }

    private static void Try(Action action)
    {
        try { action(); }
        catch (Exception ex) when (ex is IOException or UnauthorizedAccessException or Win32Exception or InvalidOperationException) { }
    }
}
