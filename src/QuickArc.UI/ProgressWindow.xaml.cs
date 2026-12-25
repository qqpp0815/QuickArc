using System.Diagnostics;
using System.IO;
using System.Windows;
using QuickArc.Core;

namespace QuickArc.UI;

public partial class ProgressWindow : Window
{
    private CancellationTokenSource _cts = new();

    public ProgressWindow()
    {
        InitializeComponent();
        Closing += (_, _) => _cts.Cancel();
    }

    private void Cancel_Click(object sender, RoutedEventArgs e)
    {
        CancelBtn.IsEnabled = false;
        StatusText.Text = "正在取消…";
        _cts.Cancel();
    }

    public async Task RunExtractBatchAsync(IReadOnlyList<string> archivePaths, string mode)
    {
        await using var client = new ArchiveHelperClient(App.Runtime.ArchiveHelperExe);
        var progress = new Progress<ArchiveProgressEvent>(p =>
        {
            ProgressBar.Value = p.Percent;
            DetailText.Text = p.CurrentFile;
        });

        try
        {
            foreach (string archivePath in archivePaths)
            {
                string destDir = Path.GetDirectoryName(archivePath) ?? Environment.CurrentDirectory;
                StatusText.Text = $"正在解压：{Path.GetFileName(archivePath)}";
                var candidates = App.Settings.PasswordVaultEnabled ? App.Vault.GetCandidates() : new List<string>();

                var res = await client.ExtractAsync(archivePath, destDir, mode, null, "overwrite", candidates, true, false, progress, _cts.Token);

                // Prompt password only when needed (zero needless popups otherwise).
                while (!res.Ok && res.Code == "ERR_BAD_PASSWORD" && !_cts.IsCancellationRequested)
                {
                    var pwdDlg = new PasswordDialog($"请输入「{Path.GetFileName(archivePath)}」的密码：");
                    if (pwdDlg.ShowDialog() != true) { Close(); return; }
                    if (pwdDlg.SaveToVault && !string.IsNullOrEmpty(pwdDlg.Password))
                    {
                        App.Vault.AddOrTouch(pwdDlg.Password, Path.GetFileName(archivePath));
                    }
                    res = await client.ExtractAsync(archivePath, destDir, mode, null, "overwrite", new[] { pwdDlg.Password }, true, false, progress, _cts.Token);
                }

                if (!res.Ok)
                {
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
            MessageBox.Show(ex.Message, "QuickArc 错误", MessageBoxButton.OK, MessageBoxImage.Error);
            Close();
        }
    }

    public async Task RunQuickZipAsync(IReadOnlyList<string> inputPaths)
    {
        string outPath = SmartExtractPlanner.SuggestArchiveOutputPath(inputPaths, "zip");
        await RunCreateAsync("zip", outPath, inputPaths, "normal", null, false);
    }

    public async Task RunCreateAsync(string format, string outputPath, IReadOnlyList<string> inputPaths, string level, string? password, bool encryptHeaders)
    {
        await using var client = new ArchiveHelperClient(App.Runtime.ArchiveHelperExe);
        var progress = new Progress<ArchiveProgressEvent>(p =>
        {
            ProgressBar.Value = p.Percent;
            DetailText.Text = p.CurrentFile;
        });

        StatusText.Text = $"正在压缩：{Path.GetFileName(outputPath)}";
        try
        {
            var res = await client.CreateAsync(format, outputPath, inputPaths, level, password, encryptHeaders, progress, _cts.Token);
            if (!res.Ok)
            {
                MessageBox.Show($"{res.Code}\n{res.ErrorMessage}", "QuickArc 压缩失败", MessageBoxButton.OK, MessageBoxImage.Warning);
            }
        }
        catch (Exception ex)
        {
            MessageBox.Show(ex.Message, "QuickArc 错误", MessageBoxButton.OK, MessageBoxImage.Error);
        }
        finally
        {
            Close();
        }
    }
}
