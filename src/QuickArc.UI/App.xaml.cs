using System.IO;
using System.Windows;
using QuickArc.Core;

namespace QuickArc.UI;

public partial class App : Application
{
    public static AppSettings Settings { get; private set; } = new();
    public static PasswordVault Vault { get; private set; } = new();
    public static RuntimePaths Runtime { get; private set; } = new("", "", "", "", false);

    protected override async void OnStartup(StartupEventArgs e)
    {
        base.OnStartup(e);
        Runtime = RuntimeBootstrapper.EnsureReady();
        Settings = AppSettings.Load();
        Vault = new PasswordVault();

        string action = "";
        string targetsFile = "";
        var positional = new List<string>();

        for (int i = 0; i < e.Args.Length; i++)
        {
            switch (e.Args[i])
            {
                case "--action" when i + 1 < e.Args.Length:
                    action = e.Args[++i].ToLowerInvariant();
                    break;
                case "--targets-file" when i + 1 < e.Args.Length:
                    targetsFile = e.Args[++i];
                    break;
                default:
                    positional.Add(e.Args[i]);
                    break;
            }
        }

        var targets = !string.IsNullOrEmpty(targetsFile)
            ? SmartExtractPlanner.ReadAndDeleteTargetsFile(targetsFile)
            : positional;

        if (action is "smart-extract" or "extract-here" or "extract-to-folder")
        {
            if (targets.Count == 0) { Shutdown(0); return; }
            string mode = action switch
            {
                "extract-here" => "here",
                "extract-to-folder" => "to_folder",
                _ => "smart"
            };
            var win = new ProgressWindow();
            win.Show();
            await win.RunExtractBatchAsync(targets, mode);
            return;
        }

        if (action == "quick-zip")
        {
            if (targets.Count == 0) { Shutdown(0); return; }
            var win = new ProgressWindow();
            win.Show();
            await win.RunQuickZipAsync(targets);
            return;
        }

        if (action == "add-to-archive")
        {
            var dlg = new CompressDialog(targets);
            dlg.Show();
            return;
        }

        var main = new MainWindow(targets.FirstOrDefault());
        main.Show();
    }
}
