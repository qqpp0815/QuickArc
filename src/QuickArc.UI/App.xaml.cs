using System.IO;
using System.Windows;
using System.Windows.Threading;
using QuickArc.Core;

namespace QuickArc.UI;

public partial class App : Application
{
    public static AppSettings Settings { get; private set; } = new();
    public static PasswordVault Vault { get; private set; } = new();
    public static RuntimePaths Runtime { get; private set; } = new("", "", "", "", "", false);

    private static string CrashLogPath => Path.Combine(
        Environment.GetFolderPath(Environment.SpecialFolder.LocalApplicationData),
        "QuickArc", "logs", "crash.log");

    protected override async void OnStartup(StartupEventArgs e)
    {
        DispatcherUnhandledException += OnDispatcherUnhandledException;
        AppDomain.CurrentDomain.UnhandledException += OnDomainUnhandledException;

        base.OnStartup(e);
        try
        {
            Runtime = RuntimeBootstrapper.EnsureReady();
            Settings = AppSettings.Load();
            Vault = new PasswordVault();
            ThemeManager.ApplyTheme(Settings.Theme);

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

            if (action == "extract-to")
            {
                if (targets.Count == 0) { Shutdown(0); return; }
                var dlg = new Microsoft.Win32.OpenFolderDialog
                {
                    Title = targets.Count > 1
                        ? $"选择批量解压目标文件夹（共 {targets.Count} 个压缩包）"
                        : $"选择「{Path.GetFileName(targets[0])}」的解压目标文件夹",
                    InitialDirectory = Path.GetDirectoryName(targets[0]) ?? Environment.CurrentDirectory
                };
                if (dlg.ShowDialog() != true) { Shutdown(0); return; }
                var win = new ProgressWindow();
                win.Show();
                WindowHelper.BringToFront(win);
                await win.RunExtractBatchAsync(targets, "smart", new BatchExtractOptions
                {
                    DestDirOverride = dlg.FolderName,
                    ContinueOnError = targets.Count > 1,
                    ShowSummaryWhenMultiple = targets.Count > 1
                });
                return;
            }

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
                WindowHelper.BringToFront(win);
                await win.RunExtractBatchAsync(targets, mode);
                return;
            }

            if (action == "batch-extract")
            {
                var dlg = new BatchExtractDialog(targets);
                dlg.Show();
                WindowHelper.BringToFront(dlg);
                return;
            }

            if (action == "quick-zip")
            {
                if (targets.Count == 0) { Shutdown(0); return; }
                var win = new ProgressWindow();
                win.Show();
                WindowHelper.BringToFront(win);
                await win.RunQuickZipAsync(targets);
                return;
            }

            if (action == "add-to-archive")
            {
                var dlg = new CompressDialog(targets);
                dlg.Show();
                WindowHelper.BringToFront(dlg);
                return;
            }

            if (action == "associate-files")
            {
                string exePath = Environment.ProcessPath ?? Path.Combine(AppContext.BaseDirectory, "QuickArc.exe");
                var exts = targets.Count > 0 ? targets : FileAssociationRegistrar.DefaultExtensions;
                var res = FileAssociationRegistrar.Register(exePath, Runtime.ShellExtDll, exts);
                try
                {
                    string logPath = Path.Combine(
                        Environment.GetFolderPath(Environment.SpecialFolder.LocalApplicationData),
                        "QuickArc", "logs", "assoc.log");
                    Directory.CreateDirectory(Path.GetDirectoryName(logPath)!);
                    File.WriteAllText(logPath,
                        $"Registered: {string.Join(", ", res.Registered)}\n" +
                        $"CleanedDeadUserChoice: {string.Join(", ", res.CleanedDeadUserChoice)}\n" +
                        $"LockedByWindows: {string.Join(", ", res.LockedByWindows)}\n");
                }
                catch { }
                Shutdown(0);
                return;
            }

            var main = new MainWindow(targets.FirstOrDefault());
            main.Show();
            WindowHelper.BringToFront(main);
        }
        catch (Exception ex)
        {
            LogAndShowError("QuickArc 启动异常", ex);
            Shutdown(1);
        }
    }

    private void OnDispatcherUnhandledException(object sender, DispatcherUnhandledExceptionEventArgs e)
    {
        LogAndShowError("QuickArc 运行异常", e.Exception);
        e.Handled = true;
    }

    private void OnDomainUnhandledException(object sender, UnhandledExceptionEventArgs e)
    {
        if (e.ExceptionObject is Exception ex)
        {
            LogCrash(ex);
        }
    }

    private static void LogAndShowError(string title, Exception ex)
    {
        LogCrash(ex);
        try
        {
            MessageBox.Show(
                $"{ex.Message}\n\n详细日志已写入：\n{CrashLogPath}",
                title,
                MessageBoxButton.OK,
                MessageBoxImage.Error);
        }
        catch
        {
            // Swallow secondary UI errors.
        }
    }

    private static void LogCrash(Exception ex)
    {
        try
        {
            Directory.CreateDirectory(Path.GetDirectoryName(CrashLogPath)!);
            File.AppendAllText(CrashLogPath, $"[{DateTime.Now:yyyy-MM-dd HH:mm:ss}] {ex}\n\n");
        }
        catch
        {
            // Best-effort crash logging.
        }
    }
}
