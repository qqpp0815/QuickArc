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

    public CompressDialog(IReadOnlyList<string> inputs, bool startAsSfx = false)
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
        if (startAsSfx)
        {
            CreateSfxCheck.IsChecked = true;
        }

        Loaded += (_, _) => WindowHelper.BringToFront(this);
    }

    public string CurrentOutputPath => OutputBox.Text;
    public int FormatCount => FormatCombo.Items.Count;

    private string SelectedFormat => (FormatCombo.SelectedItem as ComboBoxItem)?.Content?.ToString() ?? "zip";
    private string SelectedLevel => (LevelCombo.SelectedItem as ComboBoxItem)?.Tag?.ToString() ?? "normal";
    private string SelectedZipEnc => (ZipEncCombo.SelectedItem as ComboBoxItem)?.Tag?.ToString() ?? "zipcrypto";

    private uint SelectedThreadCount
    {
        get
        {
            string tag = (ThreadCombo.SelectedItem as ComboBoxItem)?.Tag?.ToString() ?? "0";
            return tag switch
            {
                "half" => (uint)Math.Max(1, Environment.ProcessorCount / 2),
                "2" => 2u,
                _ => 0u
            };
        }
    }

    private ulong ComputeVolumeSizeBytes()
    {
        string tag = (VolumeCombo.SelectedItem as ComboBoxItem)?.Tag?.ToString() ?? "0";
        if (tag == "custom")
        {
            if (double.TryParse(CustomVolBox.Text.Trim(), out double mb) && mb > 0)
                return (ulong)Math.Max(65536.0, mb * 1024.0 * 1024.0);
            throw new InvalidOperationException("请输入有效的自定义分卷大小（正数，单位 MB）。");
        }
        return ulong.TryParse(tag, out ulong presetMb) && presetMb > 0
            ? presetMb * 1024ul * 1024ul
            : 0ul;
    }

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
        foreach (ComboBoxItem item in ZipEncCombo.Items)
        {
            if (string.Equals(item.Tag?.ToString(), App.Settings.LastZipEncryption, StringComparison.OrdinalIgnoreCase))
            {
                ZipEncCombo.SelectedItem = item;
                break;
            }
        }
        SolidCheck.IsChecked = App.Settings.LastSolid;
    }

    private void EnsureValidMultiItemFormat()
    {
        bool multiOrDir = _inputs.Count > 1 || (_inputs.Count == 1 && Directory.Exists(_inputs[0]));
        if (multiOrDir && SelectedFormat == "zst") SelectFormat("tar.zst");
        else if (multiOrDir && SelectedFormat == "xz") SelectFormat("tar.xz");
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
        if (FormatHintText is null || EncryptHeadersCheck is null || SolidCheck is null || ZipEncCombo is null) return;
        string fmt = SelectedFormat;
        string tag = (FormatCombo.SelectedItem as ComboBoxItem)?.Tag?.ToString() ?? "";
        bool multiOrDir = _inputs.Count > 1 || (_inputs.Count == 1 && Directory.Exists(_inputs[0]));
        FormatHintText.Text = (fmt is "zst" or "xz") && multiOrDir
            ? $"多文件/目录将自动封装为 tar.{fmt} 流式归档"
            : tag;
        EncryptHeadersCheck.IsEnabled = fmt == "7z";
        SolidCheck.IsEnabled = fmt == "7z";
        ZipEncCombo.IsEnabled = fmt == "zip";
        if (CommentBox is not null) CommentBox.IsEnabled = fmt == "zip";
        if (fmt != "7z") EncryptHeadersCheck.IsChecked = false;
    }

    private void CreateSfxChanged(object sender, RoutedEventArgs e)
    {
        if (!_initialized || OutputBox is null) return;
        bool isSfx = CreateSfxCheck.IsChecked == true;
        SfxOptionsPanel.Visibility = isSfx ? Visibility.Visible : Visibility.Collapsed;
        SfxPwdHint.Visibility = isSfx ? Visibility.Visible : Visibility.Collapsed;
        FormatCombo.IsEnabled = !isSfx;
        VolumeCombo.IsEnabled = !isSfx;
        PwdBox.IsEnabled = !isSfx;
        PwdVisibleBox.IsEnabled = !isSfx;
        VerifyAfterCheck.IsEnabled = !isSfx;

        if (isSfx)
        {
            SelectFormat("zip");
            VolumeCombo.SelectedIndex = 0;
            CustomVolPanel.Visibility = Visibility.Collapsed;
            string suggested = SmartExtractPlanner.SuggestArchiveOutputPath(_inputs, "exe");
            if (!string.IsNullOrEmpty(suggested))
            {
                OutputBox.Text = suggested;
                string stem = Path.GetFileNameWithoutExtension(suggested);
                SfxTitleBox.Text = $"{stem} — 自解压安装";
                SfxDirBox.Text = $".\\{stem}";
            }
        }
        else
        {
            string suggested = SmartExtractPlanner.SuggestArchiveOutputPath(_inputs, SelectedFormat);
            if (!string.IsNullOrEmpty(suggested)) OutputBox.Text = suggested;
        }
        UpdateFormatHint();
    }

    private void UpdateTargetSummary()
    {
        if (_inputs.Count == 0)
        {
            TargetSummaryText.Text = "未选择文件";
            TargetDetailText.Text = "点击右侧「+ 文件」或「+ 文件夹」选择待压缩内容";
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

    private void VolumeChanged(object sender, SelectionChangedEventArgs e)
    {
        if (!_initialized || CustomVolPanel is null) return;
        string tag = (VolumeCombo.SelectedItem as ComboBoxItem)?.Tag?.ToString() ?? "0";
        CustomVolPanel.Visibility = tag == "custom" ? Visibility.Visible : Visibility.Collapsed;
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

    private void AddFolder_Click(object sender, RoutedEventArgs e)
    {
        var dlg = new OpenFolderDialog { Title = "追加要压缩的文件夹" };
        if (dlg.ShowDialog() != true) return;
        if (!_inputs.Contains(dlg.FolderName, StringComparer.OrdinalIgnoreCase))
            _inputs.Add(dlg.FolderName);
        UpdateTargetSummary();
        EnsureValidMultiItemFormat();
        OutputBox.Text = SmartExtractPlanner.SuggestArchiveOutputPath(_inputs, SelectedFormat);
    }

    private void ClearTargets_Click(object sender, RoutedEventArgs e)
    {
        _inputs.Clear();
        UpdateTargetSummary();
        OutputBox.Text = "";
    }

    private void Browse_Click(object sender, RoutedEventArgs e)
    {
        var dlg = new SaveFileDialog
        {
            FileName = OutputBox.Text,
            Filter = "压缩文件 (*.zip;*.7z;*.zst;*.tar.zst;*.tar.gz;*.tar.xz;*.tar.bz2;*.tar;*.xz;*.wim)|*.zip;*.7z;*.zst;*.tar.zst;*.tar.gz;*.tar.xz;*.tar.bz2;*.tar;*.xz;*.wim"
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
            MessageBox.Show("受 RAR 商业专利协议限制（D1=A），不支持创建 .rar 格式，请改用 zip / 7z / zst / tar.zst / tar.xz。", "只读格式", MessageBoxButton.OK, MessageBoxImage.Warning);
            return;
        }

        ulong volumeBytes;
        try
        {
            volumeBytes = ComputeVolumeSizeBytes();
        }
        catch (Exception ex)
        {
            MessageBox.Show(ex.Message, "分卷大小无效", MessageBoxButton.OK, MessageBoxImage.Warning);
            return;
        }

        string fmt = SelectedFormat;
        string lvl = SelectedLevel;
        string zipEnc = SelectedZipEnc;
        bool solid = SolidCheck.IsChecked == true;
        uint threads = SelectedThreadCount;
        bool verifyAfter = VerifyAfterCheck.IsChecked == true;
        bool recycleAfter = RecycleSourceCheck.IsChecked == true;
        bool isSfx = CreateSfxCheck.IsChecked == true;
        bool isSplit = !isSfx && volumeBytes > 0;
        bool targetExists = isSplit ? File.Exists(outPath + ".001") : File.Exists(outPath);
        if (targetExists)
        {
            string renamedPath = SmartExtractPlanner.MakeUniqueArchivePath(outPath, isSplit);
            var choice = PromptExistingArchiveConflict(outPath, renamedPath, isSplit);
            if (choice == ConflictChoice.Cancel)
            {
                return;
            }
            if (choice == ConflictChoice.AutoRename)
            {
                outPath = renamedPath;
                OutputBox.Text = outPath;
            }
            else if (choice == ConflictChoice.Overwrite && isSplit)
            {
                CleanupExistingSplitSequence(outPath);
            }
        }

        string rawPwd = _showPwd ? PwdVisibleBox.Text : PwdBox.Password;
        string? pwd = string.IsNullOrEmpty(rawPwd) ? null : rawPwd;
        bool encHeaders = EncryptHeadersCheck.IsChecked == true;
        string? comment = (fmt == "zip" && !string.IsNullOrEmpty(CommentBox.Text)) ? CommentBox.Text : null;

        if (!isSfx)
        {
            App.Settings.LastCreateFormat = fmt;
            App.Settings.LastCreateLevel = lvl;
            App.Settings.LastZipEncryption = zipEnc;
            App.Settings.LastSolid = solid;
            App.Settings.Save();
        }

        Hide();
        var prog = new ProgressWindow();
        prog.Show();
        WindowHelper.BringToFront(prog);
        if (isSfx)
        {
            await prog.RunCreateSfxAsync(
                outPath, _inputs, lvl,
                SfxTitleBox.Text.Trim(), SfxDirBox.Text.Trim(),
                comment, SfxOpenFolderCheck.IsChecked == true, recycleAfter);
        }
        else
        {
            await prog.RunCreateAsync(fmt, outPath, _inputs, lvl, pwd, encHeaders, volumeBytes, zipEnc, solid, threads, verifyAfter, recycleAfter, comment);
        }
        Close();
    }

    private enum ConflictChoice { Cancel, Overwrite, AutoRename }

    private ConflictChoice PromptExistingArchiveConflict(string existingPath, string renamedPath, bool isSplit)
    {
        var result = ConflictChoice.Cancel;
        string existingName = Path.GetFileName(existingPath) + (isSplit ? ".001" : "");
        string renamedName = Path.GetFileName(renamedPath) + (isSplit ? ".001" : "");

        var dlg = new Window
        {
            Owner = this,
            Title = "目标压缩包已存在",
            Width = 460,
            SizeToContent = SizeToContent.Height,
            WindowStartupLocation = WindowStartupLocation.CenterOwner,
            ResizeMode = ResizeMode.NoResize
        };
        dlg.SetResourceReference(BackgroundProperty, "BgCanvas");
        ThemeManager.RegisterWindow(dlg);

        var root = new StackPanel { Margin = new Thickness(22) };
        var titleBlock = new TextBlock
        {
            Text = $"目标文件「{existingName}」已存在",
            FontSize = 14.5,
            FontWeight = FontWeights.SemiBold,
            TextWrapping = TextWrapping.Wrap,
            Margin = new Thickness(0, 0, 0, 8)
        };
        titleBlock.SetResourceReference(TextBlock.ForegroundProperty, "TextPrimary");

        var descBlock = new TextBlock
        {
            Text = $"请选择如何处理：覆盖会替换原{(isSplit ? "分卷序列" : "压缩包")}，自动改名将保留原文件并生成「{renamedName}」。",
            FontSize = 12.5,
            TextWrapping = TextWrapping.Wrap,
            Margin = new Thickness(0, 0, 0, 18)
        };
        descBlock.SetResourceReference(TextBlock.ForegroundProperty, "TextSecondary");

        var btnRow = new WrapPanel { HorizontalAlignment = HorizontalAlignment.Right };
        var cancelBtn = new Button { Content = "取消", Width = 78, Margin = new Thickness(0, 0, 8, 0), IsCancel = true };
        cancelBtn.SetResourceReference(StyleProperty, "ModernBtn");
        cancelBtn.Click += (_, _) => { result = ConflictChoice.Cancel; dlg.Close(); };

        var overwriteBtn = new Button { Content = "覆盖原文件", Padding = new Thickness(12, 7, 12, 7), Margin = new Thickness(0, 0, 8, 0) };
        overwriteBtn.SetResourceReference(StyleProperty, "ModernBtn");
        overwriteBtn.Click += (_, _) => { result = ConflictChoice.Overwrite; dlg.Close(); };

        var renameBtn = new Button { Content = $"自动改名为 {Path.GetFileName(renamedPath)}", Padding = new Thickness(14, 7, 14, 7), IsDefault = true };
        renameBtn.SetResourceReference(StyleProperty, "PrimaryBtn");
        renameBtn.Click += (_, _) => { result = ConflictChoice.AutoRename; dlg.Close(); };

        btnRow.Children.Add(cancelBtn);
        btnRow.Children.Add(overwriteBtn);
        btnRow.Children.Add(renameBtn);

        root.Children.Add(titleBlock);
        root.Children.Add(descBlock);
        root.Children.Add(btnRow);
        dlg.Content = root;
        dlg.ShowDialog();
        return result;
    }

    private static void CleanupExistingSplitSequence(string basePath)
    {
        for (int i = 1; i <= 9999; i++)
        {
            string part = $"{basePath}.{i:D3}";
            if (!File.Exists(part)) break;
            try { File.Delete(part); } catch { break; }
        }
    }
}
