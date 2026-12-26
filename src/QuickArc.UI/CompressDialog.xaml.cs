using System.IO;
using System.Windows;
using System.Windows.Controls;
using Microsoft.Win32;
using QuickArc.Core;

namespace QuickArc.UI;

public partial class CompressDialog : Window
{
    private readonly List<string> _inputs;
    private readonly bool _initialized;
    private bool _syncingPwd;
    private bool _showPwd;

    public CompressDialog(IReadOnlyList<string> inputs)
    {
        // CRITICAL: Initialize _inputs BEFORE InitializeComponent(), because XAML IsSelected triggers SelectionChanged during init.
        _inputs = inputs?.Where(p => !string.IsNullOrWhiteSpace(p)).ToList() ?? new List<string>();
        InitializeComponent();
        ThemeManager.RegisterWindow(this);
        _initialized = true;

        EngineBadge.Text = $"⚡ 多线程 · {Environment.ProcessorCount} 线程";
        ApplySavedPreferences();
        UpdateTargetSummary();
        EnsureValidMultiItemFormat();
        OutputBox.Text = SmartExtractPlanner.SuggestArchiveOutputPath(_inputs, SelectedFormat);
        UpdateFormatHint();

        Loaded += (_, _) => WindowHelper.BringToFront(this);
    }

    public string CurrentOutputPath => OutputBox.Text;

    private string SelectedFormat => (FormatCombo.SelectedItem as ComboBoxItem)?.Content?.ToString() ?? "zip";
    private string SelectedLevel => (LevelCombo.SelectedItem as ComboBoxItem)?.Tag?.ToString() ?? "normal";

    private void ApplySavedPreferences()
    {
        string savedFmt = App.Settings.LastCreateFormat;
        foreach (ComboBoxItem item in FormatCombo.Items)
        {
            if (string.Equals(item.Content?.ToString(), savedFmt, StringComparison.OrdinalIgnoreCase))
            {
                FormatCombo.SelectedItem = item;
                break;
            }
        }
        string savedLvl = App.Settings.LastCreateLevel;
        foreach (ComboBoxItem item in LevelCombo.Items)
        {
            if (string.Equals(item.Tag?.ToString(), savedLvl, StringComparison.OrdinalIgnoreCase))
            {
                LevelCombo.SelectedItem = item;
                break;
            }
        }
    }

    private void EnsureValidMultiItemFormat()
    {
        bool multiOrDir = _inputs.Count > 1 || (_inputs.Count == 1 && Directory.Exists(_inputs[0]));
        if (multiOrDir && SelectedFormat == "zst")
        {
            SelectFormat("tar.zst");
        }
    }

    private void SelectFormat(string fmt)
    {
        foreach (ComboBoxItem item in FormatCombo.Items)
        {
            if (string.Equals(item.Content?.ToString(), fmt, StringComparison.OrdinalIgnoreCase))
            {
                FormatCombo.SelectedItem = item;
                break;
            }
        }
    }

    private void UpdateFormatHint()
    {
        if (FormatHintText is null || EncryptHeadersCheck is null) return;
        string fmt = SelectedFormat;
        string tag = (FormatCombo.SelectedItem as ComboBoxItem)?.Tag?.ToString() ?? "";
        bool multiOrDir = _inputs.Count > 1 || (_inputs.Count == 1 && Directory.Exists(_inputs[0]));
        FormatHintText.Text = (fmt == "zst" && multiOrDir)
            ? "多文件/目录将自动封装为 tar.zst 流式归档"
            : tag;
        EncryptHeadersCheck.IsEnabled = fmt == "7z";
        if (fmt != "7z") EncryptHeadersCheck.IsChecked = false;
    }

    private void UpdateTargetSummary()
    {
        if (_inputs.Count == 0)
        {
            TargetSummaryText.Text = "未选择文件";
            TargetDetailText.Text = "点击右侧「+ 添加」选择要压缩的文件";
            return;
        }
        ulong totalBytes = 0;
        int fileCount = 0, dirCount = 0;
        foreach (string p in _inputs)
        {
            try
            {
                if (Directory.Exists(p))
                {
                    dirCount++;
                    foreach (var f in Directory.EnumerateFiles(p, "*", SearchOption.AllDirectories))
                    {
                        totalBytes += (ulong)new FileInfo(f).Length;
                        fileCount++;
                        if (fileCount >= 5000) break;
                    }
                }
                else if (File.Exists(p))
                {
                    fileCount++;
                    totalBytes += (ulong)new FileInfo(p).Length;
                }
            }
            catch { }
        }
        string sizeStr = totalBytes < 1024 ? $"{totalBytes} B"
            : totalBytes < 1048576 ? $"{totalBytes / 1024.0:F1} KB"
            : totalBytes < 1073741824 ? $"{totalBytes / 1048576.0:F1} MB"
            : $"{totalBytes / 1073741824.0:F2} GB";
        TargetSummaryText.Text = dirCount > 0
            ? $"已选 {_inputs.Count} 项（含 {dirCount} 个文件夹）· 约 {sizeStr}"
            : $"已选 {_inputs.Count} 个文件 · 共 {sizeStr}";
        TargetDetailText.Text = _inputs.Count == 1 ? _inputs[0] : string.Join("、", _inputs.Take(3).Select(Path.GetFileName)) + (_inputs.Count > 3 ? " 等" : "");
    }

    private void FormatChanged(object sender, SelectionChangedEventArgs e)
    {
        if (!_initialized || OutputBox is null) return;
        UpdateFormatHint();
        if (_inputs.Count > 0)
        {
            OutputBox.Text = SmartExtractPlanner.SuggestArchiveOutputPath(_inputs, SelectedFormat);
        }
    }

    private void AddFiles_Click(object sender, RoutedEventArgs e)
    {
        var dlg = new OpenFileDialog { Multiselect = true, Title = "追加要压缩的文件" };
        if (dlg.ShowDialog() != true) return;
        foreach (string f in dlg.FileNames)
        {
            if (!_inputs.Contains(f, StringComparer.OrdinalIgnoreCase))
                _inputs.Add(f);
        }
        UpdateTargetSummary();
        EnsureValidMultiItemFormat();
        OutputBox.Text = SmartExtractPlanner.SuggestArchiveOutputPath(_inputs, SelectedFormat);
    }

    private void Browse_Click(object sender, RoutedEventArgs e)
    {
        var dlg = new SaveFileDialog
        {
            FileName = OutputBox.Text,
            Filter = "压缩文件 (*.zip;*.7z;*.zst;*.tar.zst;*.tar.gz)|*.zip;*.7z;*.zst;*.tar.zst;*.tar.gz"
        };
        if (dlg.ShowDialog() == true)
        {
            OutputBox.Text = dlg.FileName;
        }
    }

    private void TogglePwd_Click(object sender, RoutedEventArgs e)
    {
        _showPwd = !_showPwd;
        if (_showPwd)
        {
            PwdVisibleBox.Text = PwdBox.Password;
            PwdBox.Visibility = Visibility.Collapsed;
            PwdVisibleBox.Visibility = Visibility.Visible;
            PwdVisibleBox.Focus();
            PwdVisibleBox.CaretIndex = PwdVisibleBox.Text.Length;
        }
        else
        {
            PwdBox.Password = PwdVisibleBox.Text;
            PwdVisibleBox.Visibility = Visibility.Collapsed;
            PwdBox.Visibility = Visibility.Visible;
            PwdBox.Focus();
        }
    }

    private void PwdBox_PasswordChanged(object sender, RoutedEventArgs e)
    {
        if (_syncingPwd || !_initialized) return;
        _syncingPwd = true;
        PwdVisibleBox.Text = PwdBox.Password;
        _syncingPwd = false;
    }

    private void PwdVisibleBox_TextChanged(object sender, TextChangedEventArgs e)
    {
        if (_syncingPwd || !_initialized) return;
        _syncingPwd = true;
        PwdBox.Password = PwdVisibleBox.Text;
        _syncingPwd = false;
    }

    private void Cancel_Click(object sender, RoutedEventArgs e) => Close();

    private async void Start_Click(object sender, RoutedEventArgs e)
    {
        string outPath = OutputBox.Text.Trim();
        if (string.IsNullOrEmpty(outPath) || _inputs.Count == 0)
        {
            MessageBox.Show("请选择要压缩的文件和输出路径。", "提示", MessageBoxButton.OK, MessageBoxImage.Information);
            return;
        }
        if (DangerFileGuard.IsReadOnlyFormat(outPath))
        {
            MessageBox.Show("D1=A 合规约束：不支持创建 RAR 格式，请改用 zip / 7z / zst / tar.zst。", "只读格式", MessageBoxButton.OK, MessageBoxImage.Warning);
            return;
        }

        string fmt = SelectedFormat;
        string lvl = SelectedLevel;
        string rawPwd = _showPwd ? PwdVisibleBox.Text : PwdBox.Password;
        string? pwd = string.IsNullOrEmpty(rawPwd) ? null : rawPwd;
        bool encHeaders = EncryptHeadersCheck.IsChecked == true;

        App.Settings.LastCreateFormat = fmt;
        App.Settings.LastCreateLevel = lvl;
        App.Settings.Save();

        Hide();
        var prog = new ProgressWindow();
        prog.Show();
        WindowHelper.BringToFront(prog);
        await prog.RunCreateAsync(fmt, outPath, _inputs, lvl, pwd, encHeaders);
        Close();
    }
}
