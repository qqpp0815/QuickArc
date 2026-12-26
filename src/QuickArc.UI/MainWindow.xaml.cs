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
    private readonly List<FileSystemWatcher> _previewWatchers = new();

    private bool _commentPanelOpen;

    private bool CanModifyCurrentArchive =>
        !string.IsNullOrEmpty(_archivePath) &&
        _probe is not null &&
        !_probe.IsReadOnly &&
        !_probe.IsMultiVolume &&
        _probe.Format.ToLowerInvariant() is "zip" or "7z" or "tar" or "wim";

    private bool IsEditableZipArchive =>
        !string.IsNullOrEmpty(_archivePath) &&
        _probe is not null &&
        !_probe.IsMultiVolume &&
        string.Equals(_probe.Format, "zip", StringComparison.OrdinalIgnoreCase);

    private bool HasAnyImageEntry =>
        _allEntries.Any(e => !e.IsDir && ArchiveMediaHelper.IsImageEntry(e.Path));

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
        UpdateArchiveActionStates();
        ThreadBadge.Text = $"⚡ 多线程引擎 · {Environment.ProcessorCount} 线程";
        Closed += async (_, _) =>
        {
            DisposeWatchers();
            await _client.DisposeAsync();
        };
        if (!string.IsNullOrEmpty(initialArchive) && File.Exists(initialArchive))
        {
            Loaded += async (_, _) => await OpenArchiveAsync(initialArchive);
        }
    }

    private void UpdateThemeIcon()
    {
        ThemeIcon.Data = (Geometry)FindResource(ThemeManager.IsDark ? "IconSun" : "IconMoon");
    }

    private void DisposeWatchers()
    {
        foreach (var w in _previewWatchers)
        {
            try { w.EnableRaisingEvents = false; w.Dispose(); } catch { }
        }
        _previewWatchers.Clear();
    }

    private void UpdateArchiveActionStates()
    {
        bool hasArc = !string.IsNullOrEmpty(_archivePath);
        bool canMod = CanModifyCurrentArchive;
        bool editableZip = IsEditableZipArchive;
        ExtractSelBtn.IsEnabled = hasArc;
        AddEntryBtn.IsEnabled = canMod;
        DeleteEntryBtn.IsEnabled = canMod;
        ImagePreviewBtn.IsEnabled = hasArc && HasAnyImageEntry;
        CommentToggleBtn.IsEnabled = hasArc;
        ConvertToSfxMenuItem.IsEnabled = editableZip;
        SaveCommentBtn.IsEnabled = editableZip;
        CommentTextBox.IsReadOnly = !editableZip;
        CommentHintText.Text = editableZip
            ? "ZIP 格式支持直接编辑保存（原子替换 + 保留 MOTW）。"
            : "当前格式仅支持查看注释，不可编辑。";
    }

    private void SetCommentPanelOpen(bool open)
    {
        _commentPanelOpen = open;
        CommentPanel.Visibility = open ? Visibility.Visible : Visibility.Collapsed;
        CommentSplitter.Visibility = open ? Visibility.Visible : Visibility.Collapsed;
        CommentSplitterCol.Width = open ? new GridLength(1) : new GridLength(0);
        CommentPanelCol.Width = open ? new GridLength(250) : new GridLength(0);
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
        CommentTextBox.Text = _probe.Comment ?? "";
        bool hasComment = !string.IsNullOrEmpty(_probe.Comment);
        CommentDot.Visibility = hasComment ? Visibility.Visible : Visibility.Collapsed;
        SetCommentPanelOpen(hasComment);
        UpdateArchiveActionStates();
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
        if (row.EntryIndex.HasValue && ArchiveMediaHelper.IsImageEntry(row.FullPath))
        {
            OpenImagePreview(row.EntryIndex.Value);
            return;
        }
        await SafeSandboxPreviewAsync(row);
    }

    private void OpenImagePreview(uint entryIndex)
    {
        if (string.IsNullOrEmpty(_archivePath)) return;
        var win = new ImagePreviewWindow(_client, _archivePath, _allEntries, _currentFolder, entryIndex, BuildPasswordList)
        {
            Owner = this
        };
        win.Show();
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
            if (CanModifyCurrentArchive)
            {
                WatchPreviewFileForRepack(_archivePath, row.EntryIndex.Value, row.Name, targetFile);
            }
            Process.Start(new ProcessStartInfo(targetFile) { UseShellExecute = true });
        }
    }

    private void WatchPreviewFileForRepack(string archivePath, uint entryIndex, string displayName, string tempFilePath)
    {
        try
        {
            string? dir = Path.GetDirectoryName(tempFilePath);
            string file = Path.GetFileName(tempFilePath);
            if (string.IsNullOrEmpty(dir) || string.IsNullOrEmpty(file)) return;

            DateTime lastWrite = File.GetLastWriteTimeUtc(tempFilePath);
            int pendingPrompt = 0;

            var watcher = new FileSystemWatcher(dir, file)
            {
                NotifyFilter = NotifyFilters.LastWrite | NotifyFilters.Size,
                EnableRaisingEvents = true
            };
            watcher.Changed += async (_, _) =>
            {
                await Task.Delay(800);
                if (!File.Exists(tempFilePath)) return;
                DateTime nowWrite = File.GetLastWriteTimeUtc(tempFilePath);
                if (nowWrite <= lastWrite) return;
                if (Interlocked.Exchange(ref pendingPrompt, 1) != 0) return;
                lastWrite = nowWrite;

                await Dispatcher.InvokeAsync(async () =>
                {
                    try
                    {
                        var r = MessageBox.Show(
                            this,
                            $"检测到「{displayName}」已在编辑器中保存修改。\n\n是否安全写回压缩包？（自动执行 .bak 原子替换与 MOTW 保留）",
                            "QuickArc 写回确认",
                            MessageBoxButton.YesNo,
                            MessageBoxImage.Question);
                        if (r == MessageBoxResult.Yes)
                        {
                            var upd = await _client.UpdateAsync(
                                archivePath,
                                replaceEntries: new[] { new ReplaceEntryItem(entryIndex, tempFilePath) },
                                passwordCandidates: BuildPasswordList());
                            if (!upd.Ok)
                                MessageBox.Show($"{upd.Code}\n{upd.ErrorMessage}", "写回失败", MessageBoxButton.OK, MessageBoxImage.Warning);
                            else
                            {
                                StatusText.Text = $"已写回：{displayName}";
                                await OpenArchiveAsync(archivePath);
                            }
                        }
                    }
                    finally
                    {
                        Interlocked.Exchange(ref pendingPrompt, 0);
                    }
                });
            };
            _previewWatchers.Add(watcher);
        }
        catch
        {
            // Non-fatal watcher setup.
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
            Filter = "压缩与归档文件 (*.zip;*.7z;*.rar;*.tar;*.gz;*.tgz;*.bz2;*.tbz2;*.xz;*.txz;*.zst;*.tzst;*.iso;*.cab;*.wim;*.lzma;*.arj;*.lzh;*.rpm;*.deb;*.dmg;*.vhd;*.vhdx;*.001;*.r00;*.z01)|*.zip;*.7z;*.rar;*.tar;*.gz;*.tgz;*.bz2;*.tbz2;*.xz;*.txz;*.zst;*.tzst;*.iso;*.cab;*.wim;*.lzma;*.arj;*.lzh;*.rpm;*.deb;*.dmg;*.vhd;*.vhdx;*.001;*.r00;*.z01|所有文件 (*.*)|*.*"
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
        var res = await client.ExtractAsync(_archivePath, dlg.FolderName, "smart", null, App.Settings.ConflictPolicy, BuildPasswordList(), true, false, prog.CreateProgressReporter());
        prog.Close();
        if (!res.Ok) MessageBox.Show($"{res.Code}\n{res.ErrorMessage}", "解压失败", MessageBoxButton.OK, MessageBoxImage.Warning);
        else StatusText.Text = $"已解压到：{res.Data?.ResolvedOutputDir}";
    }

    private async void ExtractSelected_Click(object sender, RoutedEventArgs e)
    {
        if (string.IsNullOrEmpty(_archivePath)) return;
        var selectedRows = EntryList.SelectedItems.Cast<EntryRow>().ToList();
        if (selectedRows.Count == 0)
        {
            MessageBox.Show("请先选中要提取的文件或文件夹。", "提示", MessageBoxButton.OK, MessageBoxImage.Information);
            return;
        }
        var indices = CollectEntryIndices(selectedRows);
        if (indices.Count == 0) return;

        var dlg = new OpenFolderDialog { Title = "选择提取目标文件夹" };
        if (dlg.ShowDialog() != true) return;
        var prog = new ProgressWindow { Owner = this };
        prog.Show();
        await using var client = new ArchiveHelperClient(App.Runtime.ArchiveHelperExe);
        var res = await client.ExtractAsync(_archivePath, dlg.FolderName, "selected", indices, App.Settings.ConflictPolicy, BuildPasswordList(), true, false, prog.CreateProgressReporter());
        prog.Close();
        if (!res.Ok) MessageBox.Show($"{res.Code}\n{res.ErrorMessage}", "提取失败", MessageBoxButton.OK, MessageBoxImage.Warning);
        else StatusText.Text = $"已提取 {indices.Count} 项到：{dlg.FolderName}";
    }

    private List<uint> CollectEntryIndices(IEnumerable<EntryRow> rows)
    {
        var set = new HashSet<uint>();
        foreach (var row in rows)
        {
            if (row.IsDir)
            {
                string prefix = row.FullPath.Trim('\\') + "\\";
                foreach (var entry in _allEntries)
                {
                    string norm = entry.Path.Replace('/', '\\').Trim('\\');
                    if (string.Equals(norm, row.FullPath, StringComparison.OrdinalIgnoreCase) ||
                        norm.StartsWith(prefix, StringComparison.OrdinalIgnoreCase))
                    {
                        set.Add(entry.EntryIndex);
                    }
                }
            }
            else if (row.EntryIndex.HasValue)
            {
                set.Add(row.EntryIndex.Value);
            }
        }
        return set.ToList();
    }

    private async void AddEntry_Click(object sender, RoutedEventArgs e)
    {
        if (!CanModifyCurrentArchive || string.IsNullOrEmpty(_archivePath))
        {
            MessageBox.Show("当前压缩包为只读或分卷格式，不支持直接添加文件。", "提示", MessageBoxButton.OK, MessageBoxImage.Information);
            return;
        }
        var dlg = new OpenFileDialog { Multiselect = true, Title = "选择要添加到压缩包的文件" };
        if (dlg.ShowDialog() != true) return;

        var items = dlg.FileNames.Select(f =>
        {
            string name = Path.GetFileName(f);
            string rel = string.IsNullOrEmpty(_currentFolder) ? name : $"{_currentFolder}\\{name}";
            return new AddFileItem(f, rel);
        }).ToList();

        StatusText.Text = $"正在添加 {items.Count} 个文件…";
        var res = await _client.UpdateAsync(_archivePath, addFiles: items, passwordCandidates: BuildPasswordList());
        if (!res.Ok) MessageBox.Show($"{res.Code}\n{res.ErrorMessage}", "添加失败", MessageBoxButton.OK, MessageBoxImage.Warning);
        else await OpenArchiveAsync(_archivePath);
    }

    private async void DeleteEntry_Click(object sender, RoutedEventArgs e)
    {
        if (!CanModifyCurrentArchive || string.IsNullOrEmpty(_archivePath))
        {
            MessageBox.Show("当前压缩包为只读或分卷格式，不支持删除条目。", "提示", MessageBoxButton.OK, MessageBoxImage.Information);
            return;
        }
        var selectedRows = EntryList.SelectedItems.Cast<EntryRow>().ToList();
        if (selectedRows.Count == 0) return;
        var indices = CollectEntryIndices(selectedRows);
        if (indices.Count == 0) return;

        var confirm = MessageBox.Show(
            $"确定从压缩包内永久删除选中的 {indices.Count} 项吗？\n（执行过程会自动使用 .bak 原子替换保护原包）",
            "删除确认",
            MessageBoxButton.YesNo,
            MessageBoxImage.Warning);
        if (confirm != MessageBoxResult.Yes) return;

        StatusText.Text = $"正在删除 {indices.Count} 项…";
        var res = await _client.UpdateAsync(_archivePath, deleteIndices: indices, passwordCandidates: BuildPasswordList());
        if (!res.Ok) MessageBox.Show($"{res.Code}\n{res.ErrorMessage}", "删除失败", MessageBoxButton.OK, MessageBoxImage.Warning);
        else await OpenArchiveAsync(_archivePath);
    }

    private void Info_Click(object sender, RoutedEventArgs e)
    {
        if (string.IsNullOrEmpty(_archivePath) || _probe is null) return;
        ulong raw = 0, packed = 0;
        int files = 0, dirs = 0;
        foreach (var it in _allEntries)
        {
            if (it.IsDir) dirs++;
            else { files++; raw += it.Size; packed += it.PackedSize; }
        }
        string ratio = raw > 0 && packed > 0 ? $"{packed * 100.0 / raw:F1}%" : "-";
        MessageBox.Show(
            $"文件：{_archivePath}\n" +
            $"格式：{_probe.Format}\n" +
            $"内容：{files} 个文件，{dirs} 个文件夹\n" +
            $"原始大小：{FormatSize(raw)}\n" +
            $"压缩大小：{FormatSize(packed)}（压缩率 {ratio}）\n" +
            $"固实：{(_probe.IsSolid ? "是" : "否")} | 加密：{(_probe.IsEncrypted ? "是" : "否")} | 分卷：{(_probe.IsMultiVolume ? "是" : "否")}\n" +
            $"可修改：{(CanModifyCurrentArchive ? "是（原子替换 + MOTW 保留）" : $"否（{_probe.ReadOnlyReason}）")}",
            "压缩包属性",
            MessageBoxButton.OK,
            MessageBoxImage.Information);
    }

    private void EntryContextMenu_Opened(object sender, RoutedEventArgs e)
    {
        CtxImagePreviewItem.Visibility =
            EntryList.SelectedItem is EntryRow row && !row.IsDir && row.EntryIndex.HasValue && ArchiveMediaHelper.IsImageEntry(row.FullPath)
                ? Visibility.Visible
                : Visibility.Collapsed;
    }

    private void CtxImagePreview_Click(object sender, RoutedEventArgs e)
    {
        if (EntryList.SelectedItem is EntryRow row && !row.IsDir && row.EntryIndex.HasValue)
            OpenImagePreview(row.EntryIndex.Value);
    }

    private void ImagePreview_Click(object sender, RoutedEventArgs e)
    {
        var firstImg = _allEntries
            .Where(it => !it.IsDir && ArchiveMediaHelper.IsImageEntry(it.Path))
            .OrderBy(it => it.Path.Replace('/', '\\'), NaturalStringComparer.Instance)
            .FirstOrDefault();
        if (firstImg is null)
        {
            MessageBox.Show("当前压缩包中未发现可预览的图片。", "图片预览", MessageBoxButton.OK, MessageBoxImage.Information);
            return;
        }
        OpenImagePreview(firstImg.EntryIndex);
    }

    private void BatchExtract_Click(object sender, RoutedEventArgs e)
    {
        var dlg = new BatchExtractDialog { Owner = this };
        dlg.Show();
        WindowHelper.BringToFront(dlg);
    }

    private void CommentToggle_Click(object sender, RoutedEventArgs e)
    {
        SetCommentPanelOpen(!_commentPanelOpen);
    }

    private async void SaveComment_Click(object sender, RoutedEventArgs e)
    {
        if (!IsEditableZipArchive || string.IsNullOrEmpty(_archivePath)) return;
        SaveCommentBtn.IsEnabled = false;
        try
        {
            string newComment = CommentTextBox.Text ?? "";
            var res = await _client.SetCommentAsync(_archivePath, newComment);
            if (!res.Ok)
            {
                MessageBox.Show($"{res.Code}\n{res.ErrorMessage}", "保存注释失败", MessageBoxButton.OK, MessageBoxImage.Warning);
                return;
            }
            if (_probe is not null) _probe.Comment = newComment;
            CommentDot.Visibility = string.IsNullOrEmpty(newComment) ? Visibility.Collapsed : Visibility.Visible;
            StatusText.Text = string.IsNullOrEmpty(newComment) ? "已清空压缩包注释" : $"已保存压缩包注释（{res.Data?.CommentBytes ?? 0} 字节）";
        }
        finally
        {
            SaveCommentBtn.IsEnabled = IsEditableZipArchive;
        }
    }

    private void ToolsMenu_Click(object sender, RoutedEventArgs e)
    {
        if (ToolsMenuBtn.ContextMenu is not null)
        {
            ToolsMenuBtn.ContextMenu.PlacementTarget = ToolsMenuBtn;
            ToolsMenuBtn.ContextMenu.IsOpen = true;
        }
    }

    private async void RepairZip_Click(object sender, RoutedEventArgs e)
    {
        string? initial = (!string.IsNullOrEmpty(_archivePath) && _archivePath.EndsWith(".zip", StringComparison.OrdinalIgnoreCase))
            ? _archivePath
            : null;
        var dlg = new RepairZipDialog(initial) { Owner = this };
        if (dlg.ShowDialog() == true && !string.IsNullOrEmpty(dlg.RepairedArchiveToOpen))
        {
            await OpenArchiveAsync(dlg.RepairedArchiveToOpen);
        }
    }

    private void ConvertToSfx_Click(object sender, RoutedEventArgs e)
    {
        if (!IsEditableZipArchive || string.IsNullOrEmpty(_archivePath))
        {
            MessageBox.Show("请先打开一个非分卷的标准 ZIP 压缩包。", "制作自解压包", MessageBoxButton.OK, MessageBoxImage.Information);
            return;
        }
        new SfxConfigDialog(_archivePath, _probe?.Comment) { Owner = this }.ShowDialog();
    }

    private void NewSfx_Click(object sender, RoutedEventArgs e)
    {
        var dlg = new OpenFileDialog { Multiselect = true, Title = "选择要打包为自解压程序 (.exe) 的文件" };
        if (dlg.ShowDialog() != true) return;
        new CompressDialog(dlg.FileNames, startAsSfx: true) { Owner = this }.ShowDialog();
    }

    private async void CtxPreview_Click(object sender, RoutedEventArgs e)
    {
        if (EntryList.SelectedItem is EntryRow row && !row.IsDir)
            await SafeSandboxPreviewAsync(row);
    }

    private void CtxCopyPath_Click(object sender, RoutedEventArgs e)
    {
        if (EntryList.SelectedItem is EntryRow row)
        {
            Clipboard.SetText(row.FullPath);
            StatusText.Text = $"已复制路径：{row.FullPath}";
        }
    }

    private void Settings_Click(object sender, RoutedEventArgs e)
    {
        if (new SettingsDialog { Owner = this }.ShowDialog() == true)
        {
            UpdateThemeIcon();
            UpdateShellMenuDot();
            if (_archivePath is not null) RefreshEntryView();
        }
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
        else if (files.Length > 1 && files.All(f => File.Exists(f) && IsArchiveExtension(f)))
        {
            var dlg = new BatchExtractDialog(files) { Owner = this };
            dlg.Show();
            WindowHelper.BringToFront(dlg);
        }
        else
        {
            var dlg = new CompressDialog(files) { Owner = this };
            dlg.Show();
            WindowHelper.BringToFront(dlg);
        }
    }

    private static bool IsArchiveExtension(string path) => ArchiveMediaHelper.IsArchiveFile(path);

    private void Window_KeyDown(object sender, KeyEventArgs e)
    {
        if (e.Key == Key.Back && !SearchBox.IsKeyboardFocused) UpDir_Click(sender, e);
        else if (e.Key == Key.Delete && !SearchBox.IsKeyboardFocused && CanModifyCurrentArchive) DeleteEntry_Click(sender, e);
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
