using System.Diagnostics;
using System.IO;
using System.Windows;
using System.Windows.Controls;
using System.Windows.Input;
using Microsoft.Win32;
using QuickArc.Core;

namespace QuickArc.UI;

public partial class MainWindow : Window
{
    private readonly ArchiveHelperClient _client = new(App.Runtime.ArchiveHelperExe);
    private string? _archivePath;
    private ProbeData? _probe;
    private List<ArchiveEntryItem> _allEntries = new();
    private string _currentFolder = "";
    private string? _activePassword;
    private Point _dragStartPoint;

    private sealed class EntryRow
    {
        public bool IsDir { get; init; }
        public string FullPath { get; init; } = "";
        public string Name { get; init; } = "";
        public string Kind { get; init; } = "";
        public string SizeText { get; init; } = "";
        public string MtimeUtc { get; init; } = "";
        public string SafetyBadge { get; init; } = "";
        public uint? EntryIndex { get; init; }
    }

    public MainWindow(string? initialArchive = null)
    {
        InitializeComponent();
        Closed += async (_, _) => await _client.DisposeAsync();
        if (!string.IsNullOrEmpty(initialArchive) && File.Exists(initialArchive))
        {
            Loaded += async (_, _) => await OpenArchiveAsync(initialArchive);
        }
    }

    private async Task OpenArchiveAsync(string path)
    {
        _archivePath = path;
        _currentFolder = "";
        _activePassword = null;
        Title = $"QuickArc — {Path.GetFileName(path)}";
        PathBar.Text = path;
        StatusText.Text = "正在读取归档结构…";

        var probe = await _client.ProbeAsync(path);
        if (!probe.Ok || probe.Data is null)
        {
            MessageBox.Show($"{probe.Code}\n{probe.ErrorMessage}", "无法打开压缩包", MessageBoxButton.OK, MessageBoxImage.Warning);
            return;
        }
        _probe = probe.Data;
        ReadOnlyBadge.Visibility = _probe.IsReadOnly ? Visibility.Visible : Visibility.Collapsed;
        ReadOnlyText.Text = _probe.IsReadOnly ? $"只读 · {_probe.Format}" : _probe.Format;
        LayoutHint.Text = _probe.SmartLayout switch
        {
            "single_root_dir" => "智能解压：直出根目录",
            "single_root_file" => "智能解压：直出单文件",
            "multi_root" => $"智能解压：建「{_probe.SuggestedFolderName}\\」",
            _ => ""
        };

        var candidates = App.Settings.PasswordVaultEnabled ? App.Vault.GetCandidates() : new List<string>();
        var listRes = await _client.ListAsync(path, candidates);
        while (!listRes.Ok && listRes.Code == "ERR_BAD_PASSWORD")
        {
            var dlg = new PasswordDialog($"「{Path.GetFileName(path)}」文件头已加密，请输入密码：");
            if (dlg.ShowDialog() != true) return;
            _activePassword = dlg.Password;
            if (dlg.SaveToVault && !string.IsNullOrEmpty(dlg.Password))
                App.Vault.AddOrTouch(dlg.Password, Path.GetFileName(path));
            listRes = await _client.ListAsync(path, new[] { dlg.Password });
        }

        if (!listRes.Ok || listRes.Data is null)
        {
            MessageBox.Show($"{listRes.Code}\n{listRes.ErrorMessage}", "读取条目失败", MessageBoxButton.OK, MessageBoxImage.Warning);
            return;
        }

        if (listRes.Data.MatchedPasswordIndex is int idx && idx >= 0 && idx < candidates.Count)
        {
            _activePassword = candidates[idx];
        }

        _allEntries = listRes.Data.Entries;
        BuildFolderTree();
        RefreshEntryView();

        int blocked = _allEntries.Count(e => e.SafetyFlag != "OK");
        string collHint = listRes.Data.CaseCollisions.Count > 0 ? $" | ⚠ 大小写冲突 {listRes.Data.CaseCollisions.Count} 组" : "";
        StatusText.Text = $"共 {_allEntries.Count} 项 | 格式 {_probe.Format} | 拦截风险项 {blocked}{collHint}";
    }

    private void BuildFolderTree()
    {
        FolderTree.Items.Clear();
        var root = new TreeViewItem { Header = Path.GetFileName(_archivePath) ?? "根目录", Tag = "", IsExpanded = true };
        var nodes = new Dictionary<string, TreeViewItem>(StringComparer.OrdinalIgnoreCase) { [""] = root };

        foreach (var e in _allEntries)
        {
            string norm = e.Path.Replace('/', '\\').Trim('\\');
            if (string.IsNullOrEmpty(norm)) continue;
            string[] parts = norm.Split('\\', StringSplitOptions.RemoveEmptyEntries);
            int dirDepth = e.IsDir ? parts.Length : parts.Length - 1;
            string cur = "";
            for (int i = 0; i < dirDepth; i++)
            {
                string next = string.IsNullOrEmpty(cur) ? parts[i] : $"{cur}\\{parts[i]}";
                if (!nodes.TryGetValue(next, out var child))
                {
                    child = new TreeViewItem { Header = parts[i], Tag = next };
                    nodes[cur].Items.Add(child);
                    nodes[next] = child;
                }
                cur = next;
            }
        }
        FolderTree.Items.Add(root);
    }

    private void RefreshEntryView()
    {
        var rows = new List<EntryRow>();
        var seenDirs = new HashSet<string>(StringComparer.OrdinalIgnoreCase);
        string prefix = string.IsNullOrEmpty(_currentFolder) ? "" : _currentFolder.Trim('\\') + "\\";

        foreach (var e in _allEntries)
        {
            string norm = e.Path.Replace('/', '\\').Trim('\\');
            if (!string.IsNullOrEmpty(prefix) && !norm.StartsWith(prefix, StringComparison.OrdinalIgnoreCase))
                continue;
            string rest = norm[prefix.Length..];
            if (string.IsNullOrEmpty(rest)) continue;

            int slash = rest.IndexOf('\\');
            if (slash >= 0 || e.IsDir)
            {
                string dirName = slash >= 0 ? rest[..slash] : rest;
                if (seenDirs.Add(dirName))
                {
                    rows.Add(new EntryRow
                    {
                        IsDir = true,
                        FullPath = string.IsNullOrEmpty(prefix) ? dirName : prefix + dirName,
                        Name = "📁 " + dirName,
                        Kind = "文件夹",
                        SafetyBadge = e.SafetyFlag == "OK" ? "✓" : "⚠ " + e.SafetyFlag
                    });
                }
            }
            else
            {
                bool danger = DangerFileGuard.IsDangerousEntry(norm);
                rows.Add(new EntryRow
                {
                    IsDir = false,
                    FullPath = norm,
                    Name = rest,
                    Kind = Path.GetExtension(rest).TrimStart('.').ToUpperInvariant(),
                    SizeText = FormatSize(e.Size),
                    MtimeUtc = e.MtimeUtc,
                    SafetyBadge = e.SafetyFlag != "OK" ? "⚠ 拦截" : (danger ? "⚠ 可执行" : "✓"),
                    EntryIndex = e.EntryIndex
                });
            }
        }

        EntryList.ItemsSource = rows.OrderByDescending(r => r.IsDir).ThenBy(r => r.Name, StringComparer.OrdinalIgnoreCase).ToList();
        PathBar.Text = string.IsNullOrEmpty(_currentFolder) ? (_archivePath ?? "") : $"{_archivePath}\\{_currentFolder}";
    }

    private async void EntryList_MouseDoubleClick(object sender, MouseButtonEventArgs e)
    {
        if (EntryList.SelectedItem is not EntryRow row) return;
        if (row.IsDir)
        {
            _currentFolder = row.FullPath;
            RefreshEntryView();
            return;
        }
        await SafeSandboxPreviewAsync(row);
    }

    private async Task SafeSandboxPreviewAsync(EntryRow row)
    {
        if (_archivePath is null || row.EntryIndex is null) return;
        if (DangerFileGuard.IsDangerousEntry(row.FullPath))
        {
            MessageBox.Show(
                $"安全门禁已拦截直接运行：{row.Name}\n\n可执行脚本/安装器/快捷方式禁止从压缩包内直接双击启动，请先显式解压后自行检查。",
                "QuickArc 安全拦截", MessageBoxButton.OK, MessageBoxImage.Warning);
            return;
        }

        string tempDir = Path.Combine(Path.GetTempPath(), "QuickArcPreview", Guid.NewGuid().ToString("N"));
        var pwds = BuildPasswordList();
        var res = await _client.ExtractAsync(_archivePath, tempDir, "selected", new[] { row.EntryIndex.Value }, "overwrite", pwds, true, true);
        if (!res.Ok)
        {
            MessageBox.Show($"{res.Code}\n{res.ErrorMessage}", "预览失败", MessageBoxButton.OK, MessageBoxImage.Warning);
            return;
        }
        string targetFile = Path.Combine(tempDir, row.FullPath);
        if (File.Exists(targetFile))
        {
            DangerFileGuard.WriteSandboxZoneIdentifier(targetFile);
            Process.Start(new ProcessStartInfo(targetFile) { UseShellExecute = true });
        }
    }

    private void EntryList_PreviewMouseLeftButtonDown(object sender, MouseButtonEventArgs e)
    {
        _dragStartPoint = e.GetPosition(null);
    }

    private void EntryList_MouseMove(object sender, MouseEventArgs e)
    {
        if (e.LeftButton != MouseButtonState.Pressed || _archivePath is null) return;
        Vector diff = _dragStartPoint - e.GetPosition(null);
        if (Math.Abs(diff.X) < SystemParameters.MinimumHorizontalDragDistance &&
            Math.Abs(diff.Y) < SystemParameters.MinimumVerticalDragDistance)
            return;

        var selected = EntryList.SelectedItems.Cast<EntryRow>().Where(r => !r.IsDir && r.EntryIndex.HasValue).ToList();
        if (selected.Count == 0) return;

        var dataObj = new AsyncArchiveDataObject(async () =>
        {
            string tempDir = Path.Combine(Path.GetTempPath(), "QuickArcDrag", Guid.NewGuid().ToString("N"));
            var indices = selected.Select(r => r.EntryIndex!.Value).ToList();
            var res = await _client.ExtractAsync(_archivePath, tempDir, "selected", indices, "overwrite", BuildPasswordList(), true, false);
            if (!res.Ok) return Array.Empty<string>();
            return selected.Select(r => Path.Combine(tempDir, r.FullPath)).Where(File.Exists).ToList();
        });
        DragDrop.DoDragDrop(EntryList, dataObj, DragDropEffects.Copy);
    }

    private List<string> BuildPasswordList()
    {
        var list = new List<string>();
        if (!string.IsNullOrEmpty(_activePassword)) list.Add(_activePassword);
        if (App.Settings.PasswordVaultEnabled) list.AddRange(App.Vault.GetCandidates());
        return list.Distinct().ToList();
    }

    private void FolderTree_SelectedItemChanged(object sender, RoutedPropertyChangedEventArgs<object> e)
    {
        if (e.NewValue is TreeViewItem item && item.Tag is string folder)
        {
            _currentFolder = folder;
            RefreshEntryView();
        }
    }

    private void UpDir_Click(object sender, RoutedEventArgs e)
    {
        if (string.IsNullOrEmpty(_currentFolder)) return;
        int idx = _currentFolder.LastIndexOf('\\');
        _currentFolder = idx > 0 ? _currentFolder[..idx] : "";
        RefreshEntryView();
    }

    private async void OpenArchive_Click(object sender, RoutedEventArgs e)
    {
        var dlg = new OpenFileDialog
        {
            Filter = "压缩文件 (*.zip;*.7z;*.rar;*.tar;*.gz;*.tgz;*.bz2;*.xz;*.zst;*.tzst;*.iso;*.001)|*.zip;*.7z;*.rar;*.tar;*.gz;*.tgz;*.bz2;*.xz;*.zst;*.tzst;*.iso;*.001|所有文件 (*.*)|*.*"
        };
        if (dlg.ShowDialog() == true) await OpenArchiveAsync(dlg.FileName);
    }

    private async void SmartExtract_Click(object sender, RoutedEventArgs e)
    {
        if (string.IsNullOrEmpty(_archivePath)) return;
        var win = new ProgressWindow();
        win.Show();
        await win.RunExtractBatchAsync(new[] { _archivePath }, "smart");
    }

    private async void ExtractTo_Click(object sender, RoutedEventArgs e)
    {
        if (string.IsNullOrEmpty(_archivePath)) return;
        var dlg = new OpenFolderDialog { Title = "选择解压目标文件夹" };
        if (dlg.ShowDialog() != true) return;
        var prog = new ProgressWindow();
        prog.Show();
        await using var client = new ArchiveHelperClient(App.Runtime.ArchiveHelperExe);
        var res = await client.ExtractAsync(_archivePath, dlg.FolderName, "smart", null, "overwrite", BuildPasswordList(), true, false);
        prog.Close();
        if (!res.Ok) MessageBox.Show($"{res.Code}\n{res.ErrorMessage}", "解压失败", MessageBoxButton.OK, MessageBoxImage.Warning);
        else StatusText.Text = $"已解压到：{res.Data?.ResolvedOutputDir}";
    }

    private void NewArchive_Click(object sender, RoutedEventArgs e)
    {
        var dlg = new OpenFileDialog { Multiselect = true, Title = "选择要压缩的文件" };
        if (dlg.ShowDialog() != true) return;
        new CompressDialog(dlg.FileNames).ShowDialog();
    }

    private async void Test_Click(object sender, RoutedEventArgs e)
    {
        if (string.IsNullOrEmpty(_archivePath)) return;
        StatusText.Text = "正在测试完整性…";
        var res = await _client.TestAsync(_archivePath, BuildPasswordList());
        if (res.Ok && res.Data?.Passed == true)
        {
            StatusText.Text = $"测试通过（{res.Data.TestedCount} 项无错误）";
            MessageBox.Show($"压缩包完整性测试通过，共校验 {res.Data.TestedCount} 项。", "测试通过", MessageBoxButton.OK, MessageBoxImage.Information);
        }
        else
        {
            StatusText.Text = $"测试失败：{res.Code}";
            MessageBox.Show($"{res.Code}\n{res.ErrorMessage}", "测试失败", MessageBoxButton.OK, MessageBoxImage.Warning);
        }
    }

    private void Vault_Click(object sender, RoutedEventArgs e) => new PasswordVaultDialog { Owner = this }.ShowDialog();

    private void ShellMenu_Click(object sender, RoutedEventArgs e)
    {
        try
        {
            if (ShellMenuRegistrar.IsClassicRegistered())
            {
                var r = MessageBox.Show(
                    "当前已启用 QuickArc 经典右键菜单（HKCU 免管理员）。\n\n是否卸载右键菜单？",
                    "右键菜单集成",
                    MessageBoxButton.YesNo,
                    MessageBoxImage.Question);
                if (r == MessageBoxResult.Yes)
                {
                    ShellMenuRegistrar.UnregisterClassic();
                    StatusText.Text = "已卸载 QuickArc 右键菜单";
                }
            }
            else
            {
                string exePath = Environment.ProcessPath ?? Path.Combine(AppContext.BaseDirectory, "QuickArc.exe");
                var r = MessageBox.Show(
                    $"将为当前用户注册 QuickArc 右键菜单（无需管理员权限，立即生效）。\n\n程序：{exePath}\n组件：{App.Runtime.ShellExtDll}\n\n是否立即启用？",
                    "右键菜单集成",
                    MessageBoxButton.YesNo,
                    MessageBoxImage.Question);
                if (r == MessageBoxResult.Yes)
                {
                    ShellMenuRegistrar.RegisterClassic(App.Runtime.ShellExtDll, exePath);
                    StatusText.Text = "已启用 QuickArc 右键菜单（Win10 直接可用，Win11 在「显示更多选项」中）";
                }
            }
        }
        catch (Exception ex)
        {
            MessageBox.Show(ex.Message, "右键菜单设置失败", MessageBoxButton.OK, MessageBoxImage.Warning);
        }
    }

    private async void Window_Drop(object sender, DragEventArgs e)
    {
        if (e.Data.GetData(DataFormats.FileDrop) is string[] files && files.Length > 0)
        {
            await OpenArchiveAsync(files[0]);
        }
    }

    private void Window_KeyDown(object sender, KeyEventArgs e)
    {
        if (e.Key == Key.Back) UpDir_Click(sender, e);
        else if (e.Key == Key.E && Keyboard.Modifiers == ModifierKeys.Control) SmartExtract_Click(sender, e);
        else if (e.Key == Key.F5 && !string.IsNullOrEmpty(_archivePath)) _ = OpenArchiveAsync(_archivePath);
    }

    private static string FormatSize(ulong bytes)
    {
        if (bytes < 1024) return $"{bytes} B";
        if (bytes < 1024 * 1024) return $"{bytes / 1024.0:F1} KB";
        if (bytes < 1024 * 1024 * 1024) return $"{bytes / 1048576.0:F1} MB";
        return $"{bytes / 1073741824.0:F2} GB";
    }
}
