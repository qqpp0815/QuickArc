using System.Diagnostics;
using System.IO;
using System.Windows;
using System.Windows.Controls;
using System.Windows.Input;
using System.Windows.Media;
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
    private string _sortColumn = "名称";
    private bool _sortAscending = true;

    private static readonly HashSet<string> ArchiveExts = new(StringComparer.OrdinalIgnoreCase)
    {
        ".zip", ".7z", ".rar", ".tar", ".gz", ".tgz", ".bz2", ".tbz2", ".xz", ".txz", ".zst", ".tzst", ".iso", ".001"
    };

    private sealed class EntryRow
    {
        public bool IsDir { get; init; }
        public string FullPath { get; init; } = "";
        public string Name { get; init; } = "";
        public string Kind { get; init; } = "";
        public ulong RawSize { get; init; }
        public ulong PackedSize { get; init; }
        public string SizeText { get; init; } = "";
        public string PackedSizeText { get; init; } = "";
        public string RatioText { get; init; } = "";
        public string MtimeLocal { get; init; } = "";
        public string SafetyBadge { get; init; } = "";
        public Geometry? IconGeo { get; init; }
        public Brush? IconBrush { get; init; }
        public Brush? BadgeBg { get; init; }
        public Brush? BadgeFg { get; init; }
        public uint? EntryIndex { get; init; }
    }

    public MainWindow(string? initialArchive = null)
    {
        InitializeComponent();
        ThemeManager.RegisterWindow(this);
        UpdateThemeIcon();
        UpdateShellMenuDot();
        ThreadBadge.Text = $"⚡ 多线程引擎 · {Environment.ProcessorCount} 线程";
        Closed += async (_, _) => await _client.DisposeAsync();
        if (!string.IsNullOrEmpty(initialArchive) && File.Exists(initialArchive))
        {
            Loaded += async (_, _) => await OpenArchiveAsync(initialArchive);
        }
    }

    private void UpdateThemeIcon()
    {
        ThemeIcon.Data = (Geometry)FindResource(ThemeManager.IsDark ? "IconSun" : "IconMoon");
    }

    private void UpdateShellMenuDot()
    {
        bool reg = ShellMenuRegistrar.IsClassicRegistered();
        ShellStatusDot.Fill = (Brush)FindResource(reg ? "BadgeSuccessDot" : "TextMuted");
        ShellMenuBtn.ToolTip = reg ? "右键菜单已启用（点击卸载）" : "点击为当前用户启用右键菜单（免管理员）";

        var assocCount = FileAssociationRegistrar.GetRegisteredExtensions().Count;
        AssocStatusDot.Fill = (Brush)FindResource(assocCount > 0 ? "BadgeSuccessDot" : "TextMuted");
        FileAssocBtn.ToolTip = assocCount > 0
            ? $"已关联 {assocCount} 种压缩格式并启用彩色图标"
            : "一键关联压缩包格式并恢复彩色图标（免管理员）";
    }

    private async Task OpenArchiveAsync(string path)
    {
        _archivePath = path;
        _currentFolder = "";
        _activePassword = null;
        SearchBox.Text = "";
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

        string hint = _probe.SmartLayout switch
        {
            "single_root_dir" => "智能解压：直出根目录",
            "single_root_file" => "智能解压：直出单文件",
            "multi_root" => $"智能解压：建「{_probe.SuggestedFolderName}\\」",
            _ => ""
        };
        LayoutHint.Text = hint;
        LayoutHintPill.Visibility = string.IsNullOrEmpty(hint) ? Visibility.Collapsed : Visibility.Visible;

        var candidates = App.Settings.PasswordVaultEnabled ? App.Vault.GetCandidates() : new List<string>();
        var listRes = await _client.ListAsync(path, candidates);
        while (!listRes.Ok && listRes.Code == "ERR_BAD_PASSWORD")
        {
            var dlg = new PasswordDialog($"「{Path.GetFileName(path)}」文件头已加密，请输入密码：") { Owner = this };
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
        EmptyStatePanel.Visibility = Visibility.Collapsed;
        BrowserGrid.Visibility = Visibility.Visible;
        BuildFolderTree();
        RefreshEntryView();

        ulong totalRaw = 0, totalPacked = 0;
        foreach (var e in _allEntries)
        {
            if (!e.IsDir) { totalRaw += e.Size; totalPacked += e.PackedSize; }
        }
        int blocked = _allEntries.Count(e => e.SafetyFlag != "OK");
        string ratio = totalRaw > 0 && totalPacked > 0 ? $"（{Math.Min(100, (int)Math.Round(totalPacked * 100.0 / totalRaw))}%）" : "";
        string collHint = listRes.Data.CaseCollisions.Count > 0 ? $" | ⚠ 大小写冲突 {listRes.Data.CaseCollisions.Count} 组" : "";
        StatusText.Text = $"共 {_allEntries.Count} 项 · {FormatSize(totalRaw)} → {FormatSize(totalPacked)}{ratio} | 格式 {_probe.Format} | 拦截风险项 {blocked}{collHint}";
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
        string query = SearchBox.Text.Trim();
        var rows = new List<EntryRow>();
        var folderIcon = (Geometry)FindResource("IconFolder");
        var fileIcon = (Geometry)FindResource("IconFile");
        var folderBrush = (Brush)FindResource("AccentBrush");
        var fileBrush = (Brush)FindResource("TextMuted");
        var okBg = (Brush)FindResource("BadgeSuccessBg");
        var okFg = (Brush)FindResource("BadgeSuccessFg");
        var warnBg = (Brush)FindResource("BadgeWarnBg");
        var warnFg = (Brush)FindResource("BadgeWarnFg");
        var dangerBg = (Brush)FindResource("BadgeDangerBg");
        var dangerFg = (Brush)FindResource("BadgeDangerFg");

        if (!string.IsNullOrEmpty(query))
        {
            // Flat live search across entire archive
            foreach (var e in _allEntries)
            {
                string norm = e.Path.Replace('/', '\\').Trim('\\');
                if (!norm.Contains(query, StringComparison.OrdinalIgnoreCase)) continue;
                rows.Add(CreateEntryRow(e, norm, norm, folderIcon, fileIcon, folderBrush, fileBrush, okBg, okFg, warnBg, warnFg, dangerBg, dangerFg));
            }
        }
        else
        {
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
                        bool unsafeDir = e.SafetyFlag != "OK";
                        rows.Add(new EntryRow
                        {
                            IsDir = true,
                            FullPath = string.IsNullOrEmpty(prefix) ? dirName : prefix + dirName,
                            Name = dirName,
                            Kind = "文件夹",
                            IconGeo = folderIcon,
                            IconBrush = folderBrush,
                            SafetyBadge = unsafeDir ? "⚠ 拦截" : "✓ 安全",
                            BadgeBg = unsafeDir ? dangerBg : okBg,
                            BadgeFg = unsafeDir ? dangerFg : okFg
                        });
                    }
                }
                else
                {
                    rows.Add(CreateEntryRow(e, norm, rest, folderIcon, fileIcon, folderBrush, fileBrush, okBg, okFg, warnBg, warnFg, dangerBg, dangerFg));
                }
            }
        }

        IOrderedEnumerable<EntryRow> ordered = _sortColumn switch
        {
            "类型" => _sortAscending ? rows.OrderByDescending(r => r.IsDir).ThenBy(r => r.Kind) : rows.OrderByDescending(r => r.IsDir).ThenByDescending(r => r.Kind),
            "原始大小" => _sortAscending ? rows.OrderByDescending(r => r.IsDir).ThenBy(r => r.RawSize) : rows.OrderByDescending(r => r.IsDir).ThenByDescending(r => r.RawSize),
            "压缩大小" => _sortAscending ? rows.OrderByDescending(r => r.IsDir).ThenBy(r => r.PackedSize) : rows.OrderByDescending(r => r.IsDir).ThenByDescending(r => r.PackedSize),
            "修改时间" => _sortAscending ? rows.OrderByDescending(r => r.IsDir).ThenBy(r => r.MtimeLocal) : rows.OrderByDescending(r => r.IsDir).ThenByDescending(r => r.MtimeLocal),
            _ => _sortAscending ? rows.OrderByDescending(r => r.IsDir).ThenBy(r => r.Name, StringComparer.OrdinalIgnoreCase) : rows.OrderByDescending(r => r.IsDir).ThenByDescending(r => r.Name, StringComparer.OrdinalIgnoreCase)
        };
        EntryList.ItemsSource = ordered.ToList();
        PathBar.Text = string.IsNullOrEmpty(_currentFolder) ? (_archivePath ?? "") : $"{_archivePath}\\{_currentFolder}";
    }

    private static EntryRow CreateEntryRow(
        ArchiveEntryItem e, string fullPath, string displayName,
        Geometry folderIcon, Geometry fileIcon, Brush folderBrush, Brush fileBrush,
        Brush okBg, Brush okFg, Brush warnBg, Brush warnFg, Brush dangerBg, Brush dangerFg)
    {
        bool danger = !e.IsDir && DangerFileGuard.IsDangerousEntry(fullPath);
        bool blocked = e.SafetyFlag != "OK";
        string ratio = !e.IsDir && e.Size > 0 && e.PackedSize > 0
            ? $"{Math.Min(100, (int)Math.Round(e.PackedSize * 100.0 / e.Size))}%"
            : "-";
        return new EntryRow
        {
            IsDir = e.IsDir,
            FullPath = fullPath,
            Name = displayName,
            Kind = e.IsDir ? "文件夹" : Path.GetExtension(displayName).TrimStart('.').ToUpperInvariant(),
            RawSize = e.Size,
            PackedSize = e.PackedSize,
            SizeText = e.IsDir ? "-" : FormatSize(e.Size),
            PackedSizeText = e.IsDir ? "-" : (e.PackedSize > 0 ? FormatSize(e.PackedSize) : "-"),
            RatioText = ratio,
            MtimeLocal = FormatLocalTime(e.MtimeUtc),
            IconGeo = e.IsDir ? folderIcon : fileIcon,
            IconBrush = e.IsDir ? folderBrush : fileBrush,
            SafetyBadge = blocked ? "⚠ 拦截" : (danger ? "⚠ 可执行" : "✓ 安全"),
            BadgeBg = blocked ? dangerBg : (danger ? warnBg : okBg),
            BadgeFg = blocked ? dangerFg : (danger ? warnFg : okFg),
            EntryIndex = e.EntryIndex
        };
    }

    private void EntryList_HeaderClick(object sender, RoutedEventArgs e)
    {
        if (e.OriginalSource is GridViewColumnHeader header && header.Content is string col)
        {
            if (_sortColumn == col) _sortAscending = !_sortAscending;
            else { _sortColumn = col; _sortAscending = true; }
            RefreshEntryView();
        }
    }

    private void SearchBox_TextChanged(object sender, TextChangedEventArgs e)
    {
        SearchPlaceholder.Visibility = string.IsNullOrEmpty(SearchBox.Text) ? Visibility.Visible : Visibility.Collapsed;
        if (_archivePath is not null) RefreshEntryView();
    }

    private void ThemeToggle_Click(object sender, RoutedEventArgs e)
    {
        ThemeManager.ToggleTheme();
        UpdateThemeIcon();
        UpdateShellMenuDot();
        if (_archivePath is not null) RefreshEntryView();
    }

    private async void EntryList_MouseDoubleClick(object sender, MouseButtonEventArgs e)
    {
        if (EntryList.SelectedItem is not EntryRow row) return;
        if (row.IsDir)
        {
            _currentFolder = row.FullPath;
            SearchBox.Text = "";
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
        var win = new ProgressWindow { Owner = this };
        win.Show();
        await win.RunExtractBatchAsync(new[] { _archivePath }, "smart");
    }

    private async void ExtractTo_Click(object sender, RoutedEventArgs e)
    {
        if (string.IsNullOrEmpty(_archivePath)) return;
        var dlg = new OpenFolderDialog { Title = "选择解压目标文件夹" };
        if (dlg.ShowDialog() != true) return;
        var prog = new ProgressWindow { Owner = this };
        prog.Show();
        await using var client = new ArchiveHelperClient(App.Runtime.ArchiveHelperExe);
        var res = await client.ExtractAsync(_archivePath, dlg.FolderName, "smart", null, "overwrite", BuildPasswordList(), true, false, prog.CreateProgressReporter());
        prog.Close();
        if (!res.Ok) MessageBox.Show($"{res.Code}\n{res.ErrorMessage}", "解压失败", MessageBoxButton.OK, MessageBoxImage.Warning);
        else StatusText.Text = $"已解压到：{res.Data?.ResolvedOutputDir}";
    }

    private void NewArchive_Click(object sender, RoutedEventArgs e)
    {
        var dlg = new OpenFileDialog { Multiselect = true, Title = "选择要压缩的文件" };
        if (dlg.ShowDialog() != true) return;
        new CompressDialog(dlg.FileNames) { Owner = this }.ShowDialog();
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

    private void FileAssoc_Click(object sender, RoutedEventArgs e)
    {
        new FileAssociationDialog { Owner = this }.ShowDialog();
        UpdateShellMenuDot();
        if (FileAssociationRegistrar.IsAnyRegistered())
        {
            StatusText.Text = $"已关联 {FileAssociationRegistrar.GetRegisteredExtensions().Count} 种压缩格式（彩色图标已刷新）";
        }
    }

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
            UpdateShellMenuDot();
        }
        catch (Exception ex)
        {
            MessageBox.Show(ex.Message, "右键菜单设置失败", MessageBoxButton.OK, MessageBoxImage.Warning);
        }
    }

    private void Window_DragOver(object sender, DragEventArgs e)
    {
        e.Effects = e.Data.GetDataPresent(DataFormats.FileDrop) ? DragDropEffects.Copy : DragDropEffects.None;
        e.Handled = true;
    }

    private async void Window_Drop(object sender, DragEventArgs e)
    {
        if (e.Data.GetData(DataFormats.FileDrop) is not string[] files || files.Length == 0)
            return;

        if (files.Length == 1 && File.Exists(files[0]) && IsArchiveExtension(files[0]))
        {
            await OpenArchiveAsync(files[0]);
        }
        else
        {
            var dlg = new CompressDialog(files) { Owner = this };
            dlg.Show();
            WindowHelper.BringToFront(dlg);
        }
    }

    private static bool IsArchiveExtension(string path)
    {
        string lower = path.ToLowerInvariant();
        if (lower.EndsWith(".tar.gz") || lower.EndsWith(".tar.bz2") || lower.EndsWith(".tar.xz") || lower.EndsWith(".tar.zst"))
            return true;
        return ArchiveExts.Contains(Path.GetExtension(lower));
    }

    private void Window_KeyDown(object sender, KeyEventArgs e)
    {
        if (e.Key == Key.Back && !SearchBox.IsKeyboardFocused) UpDir_Click(sender, e);
        else if (e.Key == Key.E && Keyboard.Modifiers == ModifierKeys.Control) SmartExtract_Click(sender, e);
        else if (e.Key == Key.F && Keyboard.Modifiers == ModifierKeys.Control) SearchBox.Focus();
        else if (e.Key == Key.F5 && !string.IsNullOrEmpty(_archivePath)) _ = OpenArchiveAsync(_archivePath);
    }

    private static string FormatLocalTime(string isoUtc)
    {
        if (string.IsNullOrEmpty(isoUtc)) return "";
        if (DateTimeOffset.TryParse(isoUtc, out var dto))
            return dto.ToLocalTime().ToString("yyyy-MM-dd HH:mm");
        return isoUtc;
    }

    private static string FormatSize(ulong bytes)
    {
        if (bytes < 1024) return $"{bytes} B";
        if (bytes < 1024 * 1024) return $"{bytes / 1024.0:F1} KB";
        if (bytes < 1024 * 1024 * 1024) return $"{bytes / 1048576.0:F1} MB";
        return $"{bytes / 1073741824.0:F2} GB";
    }
}
