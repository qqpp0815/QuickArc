using System.Diagnostics;
using System.IO;
using System.Windows;
using Microsoft.Win32;
using QuickArc.Core;

namespace QuickArc.UI;

public partial class RepairZipDialog : Window
{
    private CancellationTokenSource? _cts;
    private string? _lastOutputPath;

    public string? RepairedArchiveToOpen { get; private set; }

    public RepairZipDialog(string? initialZipPath = null)
    {
        InitializeComponent();
        ThemeManager.RegisterWindow(this);
        if (!string.IsNullOrEmpty(initialZipPath))
        {
            SourceBox.Text = initialZipPath;
            SuggestOutput(initialZipPath);
        }
        Closing += (_, _) => _cts?.Cancel();
    }

    private void SuggestOutput(string sourceZip)
    {
        string dir = Path.GetDirectoryName(sourceZip) ?? Environment.CurrentDirectory;
        string stem = Path.GetFileNameWithoutExtension(sourceZip);
        string candidate = Path.Combine(dir, $"{stem}_repaired.zip");
        OutputBox.Text = SmartExtractPlanner.MakeUniqueArchivePath(candidate);
    }

    private void BrowseSource_Click(object sender, RoutedEventArgs e)
    {
        var dlg = new OpenFileDialog
        {
            Title = "选择损坏的 ZIP 文件",
            Filter = "ZIP 压缩包 (*.zip)|*.zip|所有文件 (*.*)|*.*"
        };
        if (dlg.ShowDialog() == true)
        {
            SourceBox.Text = dlg.FileName;
            SuggestOutput(dlg.FileName);
        }
    }

    private void BrowseOutput_Click(object sender, RoutedEventArgs e)
    {
        var dlg = new SaveFileDialog
        {
            FileName = OutputBox.Text,
            Filter = "ZIP 压缩包 (*.zip)|*.zip"
        };
        if (dlg.ShowDialog() == true) OutputBox.Text = dlg.FileName;
    }

    private async void Start_Click(object sender, RoutedEventArgs e)
    {
        string src = SourceBox.Text.Trim();
        string dst = OutputBox.Text.Trim();
        if (string.IsNullOrEmpty(src) || !File.Exists(src))
        {
            MessageBox.Show("请选择存在的 ZIP 文件。", "提示", MessageBoxButton.OK, MessageBoxImage.Information);
            return;
        }
        if (string.IsNullOrEmpty(dst))
        {
            MessageBox.Show("请指定修复后的输出路径。", "提示", MessageBoxButton.OK, MessageBoxImage.Information);
            return;
        }
        if (string.Equals(Path.GetFullPath(src), Path.GetFullPath(dst), StringComparison.OrdinalIgnoreCase))
        {
            MessageBox.Show("为保护原始文件，输出路径不能与源损坏文件相同。", "提示", MessageBoxButton.OK, MessageBoxImage.Warning);
            return;
        }

        StartBtn.IsEnabled = false;
        ResultCard.Visibility = Visibility.Collapsed;
        OpenFolderBtn.Visibility = Visibility.Collapsed;
        OpenRepairedBtn.Visibility = Visibility.Collapsed;
        RepairProgress.Value = 0;
        StatusText.Text = "正在扫描本地文件头并重建目录…";
        _cts = new CancellationTokenSource();

        try
        {
            await using var client = new ArchiveHelperClient(App.Runtime.ArchiveHelperExe);
            var prog = new Progress<ArchiveProgressEvent>(p =>
            {
                RepairProgress.Value = p.Percent;
                StatusText.Text = $"{p.Percent}% — {p.CurrentFile}";
            });
            var res = await client.RepairZipAsync(src, dst, prog, _cts.Token);
            if (!res.Ok || res.Data is null)
            {
                StatusText.Text = $"修复未成功：{res.Code}";
                MessageBox.Show($"{res.Code}\n{res.ErrorMessage}", "ZIP 修复失败", MessageBoxButton.OK, MessageBoxImage.Warning);
                return;
            }

            _lastOutputPath = res.Data.OutputPath;
            RepairProgress.Value = 100;
            StatusText.Text = "修复完成";
            ResultSummaryText.Text = res.Data.Summary;
            ResultDetailText.Text = $"输出：{res.Data.OutputPath}（{res.Data.ArchiveBytes / 1024.0:F1} KB）";
            ResultCard.Visibility = Visibility.Visible;
            OpenFolderBtn.Visibility = Visibility.Visible;
            OpenRepairedBtn.Visibility = Visibility.Visible;
        }
        catch (Exception ex)
        {
            StatusText.Text = ex.Message;
            MessageBox.Show(ex.Message, "ZIP 修复异常", MessageBoxButton.OK, MessageBoxImage.Error);
        }
        finally
        {
            StartBtn.IsEnabled = true;
        }
    }

    private void OpenRepaired_Click(object sender, RoutedEventArgs e)
    {
        if (!string.IsNullOrEmpty(_lastOutputPath) && File.Exists(_lastOutputPath))
        {
            RepairedArchiveToOpen = _lastOutputPath;
            DialogResult = true;
            Close();
        }
    }

    private void OpenFolder_Click(object sender, RoutedEventArgs e)
    {
        if (!string.IsNullOrEmpty(_lastOutputPath) && File.Exists(_lastOutputPath))
        {
            Process.Start("explorer.exe", $"/select,\"{_lastOutputPath}\"");
        }
    }

    private void Close_Click(object sender, RoutedEventArgs e) => Close();
}
