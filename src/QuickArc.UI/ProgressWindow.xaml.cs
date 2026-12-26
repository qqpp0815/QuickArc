using System.Diagnostics;
using System.IO;
using System.Windows;
using System.Windows.Shell;
using QuickArc.Core;

namespace QuickArc.UI;

public partial class ProgressWindow : Window
{
    private readonly CancellationTokenSource _cts = new();
    private readonly Stopwatch _sw = new();

    public ProgressWindow()
    {
        InitializeComponent();
        ThemeManager.RegisterWindow(this);
        Loaded += (_, _) => WindowHelper.BringToFront(this);
        Closing += (_, _) => _cts.Cancel();
    }

    public IProgress<ArchiveProgressEvent> CreateProgressReporter()
    {
        _sw.Restart();
        return new Progress<ArchiveProgressEvent>(UpdateProgress);
    }

    private void UpdateProgress(ArchiveProgressEvent p)
    {
        ProgressBar.Value = p.Percent;
        PercentText.Text = $"{p.Percent}%";
        DetailText.Text = p.CurrentFile;
        TaskbarProgress.ProgressState = TaskbarItemProgressState.Normal;
        TaskbarProgress.ProgressValue = Math.Clamp(p.Percent / 100.0, 0.0, 1.0);

        double elapsedSec = _sw.Elapsed.TotalSeconds;
        if (elapsedSec > 0.15 && p.CompletedBytes > 0)
        {
            double bytesPerSec = p.CompletedBytes / elapsedSec;
            SpeedText.Text = $"{FormatSize((ulong)bytesPerSec)}/s";
            if (p.TotalBytes >= p.CompletedBytes && bytesPerSec > 1024)
            {
                double remainSec = (p.TotalBytes - p.CompletedBytes) / bytesPerSec;
                EtaText.Text = remainSec < 1 ? "即将完成" : (remainSec < 60 ? $"约 {remainSec:F0} 秒" : $"约 {remainSec / 60:F1} 分钟");
            }
            else
            {
                EtaText.Text = "--";
            }
        }
        BytesText.Text = p.TotalBytes > 0
            ? $"{FormatSize(p.CompletedBytes)} / {FormatSize(p.TotalBytes)}"
            : FormatSize(p.CompletedBytes);
    }

    private void Cancel_Click(object sender, RoutedEventArgs e)
    {
        CancelBtn.IsEnabled = false;
        StatusText.Text = "正在取消…";
        TaskbarProgress.ProgressState = TaskbarItemProgressState.Paused;
        _cts.Cancel();
    }

    public async Task RunExtractBatchAsync(IReadOnlyList<string> archivePaths, string mode)
    {
        await using var client = new ArchiveHelperClient(App.Runtime.ArchiveHelperExe);
        var progress = CreateProgressReporter();

        try
        {
            foreach (string archivePath in archivePaths)
            {
                string destDir = Path.GetDirectoryName(archivePath) ?? Environment.CurrentDirectory;
                StatusText.Text = $"正在解压：{Path.GetFileName(archivePath)}";
                _sw.Restart();
                var candidates = App.Settings.PasswordVaultEnabled ? App.Vault.GetCandidates() : new List<string>();

                var res = await client.ExtractAsync(archivePath, destDir, mode, null, "overwrite", candidates, true, false, progress, _cts.Token);

                while (!res.Ok && res.Code == "ERR_BAD_PASSWORD" && !_cts.IsCancellationRequested)
                {
                    var pwdDlg = new PasswordDialog($"请输入「{Path.GetFileName(archivePath)}」的密码：");
                    if (pwdDlg.ShowDialog() != true) { Close(); return; }
                    if (pwdDlg.SaveToVault && !string.IsNullOrEmpty(pwdDlg.Password))
                    {
                        App.Vault.AddOrTouch(pwdDlg.Password, Path.GetFileName(archivePath));
                    }
                    _sw.Restart();
                    res = await client.ExtractAsync(archivePath, destDir, mode, null, "overwrite", new[] { pwdDlg.Password }, true, false, progress, _cts.Token);
                }

                if (!res.Ok)
                {
                    TaskbarProgress.ProgressState = TaskbarItemProgressState.Error;
                    MessageBox.Show($"{res.Code}\n{res.ErrorMessage}", "QuickArc 解压未完成", MessageBoxButton.OK, MessageBoxImage.Warning);
                    Close();
                    return;
                }

                if (App.Settings.OpenFolderAfterExtract && !string.IsNullOrEmpty(res.Data?.ResolvedOutputDir))
                {
                    Process.Start("explorer.exe", $"\"{res.Data.ResolvedOutputDir}\"");
                }
            }
            Close();
        }
        catch (Exception ex)
        {
            TaskbarProgress.ProgressState = TaskbarItemProgressState.Error;
            MessageBox.Show(ex.Message, "QuickArc 错误", MessageBoxButton.OK, MessageBoxImage.Error);
            Close();
        }
    }

    public async Task RunQuickZipAsync(IReadOnlyList<string> inputPaths)
    {
        string outPath = SmartExtractPlanner.SuggestArchiveOutputPath(inputPaths, "zip");
        await RunCreateAsync("zip", outPath, inputPaths, "fast", null, false);
    }

    public async Task RunCreateAsync(string format, string outputPath, IReadOnlyList<string> inputPaths, string level, string? password, bool encryptHeaders)
    {
        await using var client = new ArchiveHelperClient(App.Runtime.ArchiveHelperExe);
        var progress = CreateProgressReporter();

        StatusText.Text = $"正在压缩：{Path.GetFileName(outputPath)}";
        try
        {
            var res = await client.CreateAsync(format, outputPath, inputPaths, level, password, encryptHeaders, progress, _cts.Token);
            if (!res.Ok)
            {
                TaskbarProgress.ProgressState = TaskbarItemProgressState.Error;
                MessageBox.Show($"{res.Code}\n{res.ErrorMessage}", "QuickArc 压缩失败", MessageBoxButton.OK, MessageBoxImage.Warning);
            }
        }
        catch (Exception ex)
        {
            TaskbarProgress.ProgressState = TaskbarItemProgressState.Error;
            MessageBox.Show(ex.Message, "QuickArc 错误", MessageBoxButton.OK, MessageBoxImage.Error);
        }
        finally
        {
            Close();
        }
    }

    private static string FormatSize(ulong bytes)
    {
        if (bytes < 1024) return $"{bytes} B";
        if (bytes < 1048576) return $"{bytes / 1024.0:F1} KB";
        if (bytes < 1073741824) return $"{bytes / 1048576.0:F1} MB";
        return $"{bytes / 1073741824.0:F2} GB";
    }
}
