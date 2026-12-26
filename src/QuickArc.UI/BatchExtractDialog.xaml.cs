using System.IO;
using System.Windows;
using System.Windows.Controls;
using Microsoft.Win32;
using QuickArc.Core;

namespace QuickArc.UI;

public partial class BatchExtractDialog : Window
{
    private readonly List<string> _archives = new();
    private readonly bool _initialized;

    public BatchExtractDialog(IReadOnlyList<string>? initialArchives = null)
    {
        InitializeComponent();
        ThemeManager.RegisterWindow(this);
        _initialized = true;

        foreach (ComboBoxItem item in ConflictCombo.Items)
        {
            if (string.Equals(item.Tag?.ToString(), App.Settings.ConflictPolicy, StringComparison.OrdinalIgnoreCase))
            {
                ConflictCombo.SelectedItem = item;
                break;
            }
        }
        if (ConflictCombo.SelectedItem is null) ConflictCombo.SelectedIndex = 0;

        if (initialArchives is not null)
        {
            AddPaths(initialArchives);
        }
        Loaded += (_, _) => WindowHelper.BringToFront(this);
    }

    private void AddPaths(IEnumerable<string> paths)
    {
        foreach (string p in paths)
        {
            if (File.Exists(p) && ArchiveMediaHelper.IsArchiveFile(p) &&
                !_archives.Contains(p, StringComparer.OrdinalIgnoreCase))
            {
                _archives.Add(p);
                ArchiveList.Items.Add(p);
            }
        }
        CountText.Text = $"待解压列表（{_archives.Count} 个压缩包，支持直接拖入）";
    }

    private void DestModeChanged(object sender, RoutedEventArgs e)
    {
        if (!_initialized || DestBox is null || BrowseDestBtn is null) return;
        bool unified = DestUnifiedRadio.IsChecked == true;
        DestBox.IsEnabled = unified;
        BrowseDestBtn.IsEnabled = unified;
    }

    private void AddFiles_Click(object sender, RoutedEventArgs e)
    {
        var dlg = new OpenFileDialog
        {
            Multiselect = true,
            Title = "添加要批量解压的压缩包",
            Filter = "压缩与归档文件 (*.zip;*.7z;*.rar;*.tar;*.gz;*.tgz;*.bz2;*.tbz2;*.xz;*.txz;*.zst;*.tzst;*.iso;*.cab;*.wim;*.001)|*.zip;*.7z;*.rar;*.tar;*.gz;*.tgz;*.bz2;*.tbz2;*.xz;*.txz;*.zst;*.tzst;*.iso;*.cab;*.wim;*.001|所有文件 (*.*)|*.*"
        };
        if (dlg.ShowDialog() == true) AddPaths(dlg.FileNames);
    }

    private void AddFolder_Click(object sender, RoutedEventArgs e)
    {
        var dlg = new OpenFolderDialog { Title = "扫描包含压缩包的文件夹" };
        if (dlg.ShowDialog() != true) return;
        var found = Directory.EnumerateFiles(dlg.FolderName, "*", SearchOption.TopDirectoryOnly)
            .Where(ArchiveMediaHelper.IsArchiveFile)
            .OrderBy(p => p, NaturalStringComparer.Instance)
            .ToList();
        AddPaths(found);
        if (found.Count == 0)
        {
            MessageBox.Show("所选文件夹顶层未发现支持的压缩包。", "扫描结果", MessageBoxButton.OK, MessageBoxImage.Information);
        }
    }

    private void RemoveSelected_Click(object sender, RoutedEventArgs e)
    {
        var toRemove = ArchiveList.SelectedItems.Cast<string>().ToList();
        foreach (string item in toRemove)
        {
            _archives.Remove(item);
            ArchiveList.Items.Remove(item);
        }
        CountText.Text = $"待解压列表（{_archives.Count} 个压缩包，支持直接拖入）";
    }

    private void Clear_Click(object sender, RoutedEventArgs e)
    {
        _archives.Clear();
        ArchiveList.Items.Clear();
        CountText.Text = "待解压列表（0 个压缩包，支持直接拖入）";
    }

    private void BrowseDest_Click(object sender, RoutedEventArgs e)
    {
        var dlg = new OpenFolderDialog { Title = "选择统一解压目标文件夹" };
        if (dlg.ShowDialog() == true) DestBox.Text = dlg.FolderName;
    }

    private void Window_DragOver(object sender, DragEventArgs e)
    {
        e.Effects = e.Data.GetDataPresent(DataFormats.FileDrop) ? DragDropEffects.Copy : DragDropEffects.None;
        e.Handled = true;
    }

    private void Window_Drop(object sender, DragEventArgs e)
    {
        if (e.Data.GetData(DataFormats.FileDrop) is not string[] items) return;
        var expanded = new List<string>();
        foreach (string it in items)
        {
            if (Directory.Exists(it))
            {
                expanded.AddRange(Directory.EnumerateFiles(it, "*", SearchOption.TopDirectoryOnly)
                    .Where(ArchiveMediaHelper.IsArchiveFile));
            }
            else
            {
                expanded.Add(it);
            }
        }
        AddPaths(expanded);
    }

    private void Cancel_Click(object sender, RoutedEventArgs e) => Close();

    private async void Start_Click(object sender, RoutedEventArgs e)
    {
        if (_archives.Count == 0)
        {
            MessageBox.Show("请先添加至少一个压缩包。", "提示", MessageBoxButton.OK, MessageBoxImage.Information);
            return;
        }
        string? destOverride = null;
        if (DestUnifiedRadio.IsChecked == true)
        {
            destOverride = DestBox.Text.Trim();
            if (string.IsNullOrEmpty(destOverride))
            {
                MessageBox.Show("请选择统一解压目标文件夹。", "提示", MessageBoxButton.OK, MessageBoxImage.Information);
                return;
            }
        }

        string mode = (ModeCombo.SelectedItem as ComboBoxItem)?.Tag?.ToString() ?? "smart";
        string conflict = (ConflictCombo.SelectedItem as ComboBoxItem)?.Tag?.ToString() ?? App.Settings.ConflictPolicy;
        string? sharedPwd = string.IsNullOrEmpty(SharedPwdBox.Password) ? null : SharedPwdBox.Password;

        var opts = new BatchExtractOptions
        {
            DestDirOverride = destOverride,
            ConflictPolicyOverride = conflict,
            SharedPassword = sharedPwd,
            ContinueOnError = ContinueOnErrorCheck.IsChecked == true,
            RecycleSourceOnSuccess = RecycleSourceCheck.IsChecked == true,
            OpenFolderWhenDone = OpenFolderDoneCheck.IsChecked == true,
            ShowSummaryWhenMultiple = true
        };

        var queue = _archives.ToList();
        Hide();
        var prog = new ProgressWindow();
        prog.Show();
        WindowHelper.BringToFront(prog);
        await prog.RunExtractBatchAsync(queue, mode, opts);
        Close();
    }
}
