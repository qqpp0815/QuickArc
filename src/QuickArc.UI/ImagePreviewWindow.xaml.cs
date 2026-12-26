using System.Diagnostics;
using System.IO;
using System.Windows;
using System.Windows.Controls;
using System.Windows.Input;
using System.Windows.Media.Imaging;
using Microsoft.Win32;
using QuickArc.Core;

namespace QuickArc.UI;

public partial class ImagePreviewWindow : Window
{
    private const int MaxCacheEntries = 12;

    private readonly ArchiveHelperClient _client;
    private readonly string _archivePath;
    private readonly List<ArchiveEntryItem> _allEntries;
    private readonly string _currentFolder;
    private readonly Func<List<string>> _passwordProvider;
    private readonly string _tempRoot;

    private List<ArchiveEntryItem> _playlist = new();
    private int _currentIndex = -1;
    private bool _fitMode = true;
    private double _zoom = 1.0;
    private double _angle = 0.0;
    private bool _initialized;
    private bool _isDragging;
    private Point _dragStart;
    private double _startHOff;
    private double _startVOff;
    private int _loadGeneration;

    private readonly Dictionary<uint, BitmapImage> _cache = new();
    private readonly LinkedList<uint> _lruOrder = new();
    private readonly Dictionary<uint, string> _extractedPaths = new();

    public ImagePreviewWindow(
        ArchiveHelperClient client,
        string archivePath,
        IReadOnlyList<ArchiveEntryItem> allEntries,
        string currentFolder,
        uint initialEntryIndex,
        Func<List<string>> passwordProvider)
    {
        _client = client;
        _archivePath = archivePath;
        _allEntries = allEntries.Where(e => !e.IsDir && ArchiveMediaHelper.IsImageEntry(e.Path)).ToList();
        _currentFolder = currentFolder.Replace('/', '\\').Trim('\\');
        _passwordProvider = passwordProvider;
        _tempRoot = Path.Combine(Path.GetTempPath(), "QuickArcImgPreview", Guid.NewGuid().ToString("N"));

        InitializeComponent();
        ThemeManager.RegisterWindow(this);
        _initialized = true;

        Closed += (_, _) => CleanupTemp();
        RebuildPlaylist(initialEntryIndex);
        Loaded += async (_, _) =>
        {
            if (_currentIndex >= 0) await LoadCurrentAsync();
            else ShowOverlay("当前范围内没有可预览的图片");
        };
    }

    private void RebuildPlaylist(uint? preferredEntryIndex = null)
    {
        string scope = (ScopeCombo.SelectedItem as ComboBoxItem)?.Tag?.ToString() ?? "folder";
        IEnumerable<ArchiveEntryItem> source = _allEntries;
        if (scope == "folder")
        {
            string prefix = string.IsNullOrEmpty(_currentFolder) ? "" : _currentFolder + "\\";
            source = _allEntries.Where(e =>
            {
                string norm = e.Path.Replace('/', '\\').Trim('\\');
                if (!string.IsNullOrEmpty(prefix))
                {
                    if (!norm.StartsWith(prefix, StringComparison.OrdinalIgnoreCase)) return false;
                    return !norm[prefix.Length..].Contains('\\');
                }
                return !norm.Contains('\\');
            });
        }

        _playlist = source
            .OrderBy(e => e.Path.Replace('/', '\\'), NaturalStringComparer.Instance)
            .ToList();

        if (_playlist.Count == 0 && scope == "folder" && _allEntries.Count > 0)
        {
            _playlist = _allEntries.OrderBy(e => e.Path.Replace('/', '\\'), NaturalStringComparer.Instance).ToList();
        }

        if (_playlist.Count == 0)
        {
            _currentIndex = -1;
        }
        else if (preferredEntryIndex.HasValue)
        {
            int found = _playlist.FindIndex(e => e.EntryIndex == preferredEntryIndex.Value);
            _currentIndex = found >= 0 ? found : 0;
        }
        else
        {
            _currentIndex = Math.Clamp(_currentIndex, 0, _playlist.Count - 1);
        }

        UpdateNavState();
    }

    private void UpdateNavState()
    {
        bool hasItems = _playlist.Count > 0 && _currentIndex >= 0;
        PrevBtn.IsEnabled = hasItems && _playlist.Count > 1;
        NextBtn.IsEnabled = hasItems && _playlist.Count > 1;
        IndexText.Text = hasItems ? $"{_currentIndex + 1} / {_playlist.Count}" : "0 / 0";
    }

    private async Task LoadCurrentAsync()
    {
        if (_currentIndex < 0 || _currentIndex >= _playlist.Count) return;
        var entry = _playlist[_currentIndex];
        int gen = ++_loadGeneration;

        _angle = 0;
        RotateTx.Angle = 0;
        FileNameText.Text = Path.GetFileName(entry.Path.Replace('/', '\\'));
        Title = $"QuickArc 图片预览 — {FileNameText.Text}";
        MetaText.Text = $"大小：{FormatSize(entry.Size)} | 包内路径：{entry.Path}";
        UpdateNavState();

        if (_cache.TryGetValue(entry.EntryIndex, out var cached))
        {
            TouchCache(entry.EntryIndex);
            ApplyBitmap(cached, entry);
            PrefetchNeighbors();
            return;
        }

        ShowOverlay("正在从压缩包提取图片…");
        var bmp = await ExtractAndDecodeAsync(entry);
        if (gen != _loadGeneration) return;

        if (bmp is null)
        {
            PreviewImage.Source = null;
            ShowOverlay("无法解码此图片（可能已损坏、密码错误或格式不支持）");
            return;
        }

        StoreInCache(entry.EntryIndex, bmp);
        ApplyBitmap(bmp, entry);
        PrefetchNeighbors();
    }

    private void ApplyBitmap(BitmapImage bmp, ArchiveEntryItem entry)
    {
        OverlayBadge.Visibility = Visibility.Collapsed;
        PreviewImage.Source = bmp;
        MetaText.Text = $"{bmp.PixelWidth} × {bmp.PixelHeight} px · {FormatSize(entry.Size)} · {entry.Path}";
        if (_fitMode) ApplyFitZoom();
        else ApplyZoomValue(_zoom);
        StatusText.Text = "就绪";
    }

    private async Task<BitmapImage?> ExtractAndDecodeAsync(ArchiveEntryItem entry)
    {
        string? filePath = await EnsureExtractedFileAsync(entry);
        if (filePath is null || !File.Exists(filePath)) return null;

        return await Task.Run(() =>
        {
            try
            {
                byte[] bytes = File.ReadAllBytes(filePath);
                using var ms = new MemoryStream(bytes, writable: false);
                var bmp = new BitmapImage();
                bmp.BeginInit();
                bmp.CacheOption = BitmapCacheOption.OnLoad;
                bmp.CreateOptions = BitmapCreateOptions.IgnoreColorProfile;
                bmp.StreamSource = ms;
                bmp.EndInit();
                bmp.Freeze();
                return bmp;
            }
            catch
            {
                return null;
            }
        });
    }

    private async Task<string?> EnsureExtractedFileAsync(ArchiveEntryItem entry)
    {
        if (_extractedPaths.TryGetValue(entry.EntryIndex, out var existing) && File.Exists(existing))
        {
            return existing;
        }

        string entryDir = Path.Combine(_tempRoot, entry.EntryIndex.ToString());
        Directory.CreateDirectory(entryDir);
        var res = await _client.ExtractAsync(
            _archivePath, entryDir, "selected", new[] { entry.EntryIndex }, "overwrite",
            _passwordProvider(), inheritMotw: true, sandboxMode: true);
        if (!res.Ok) return null;

        string target = Path.Combine(entryDir, entry.Path.Replace('/', '\\').TrimStart('\\'));
        if (!File.Exists(target))
        {
            target = Directory.EnumerateFiles(entryDir, "*", SearchOption.AllDirectories).FirstOrDefault() ?? "";
        }
        if (File.Exists(target))
        {
            DangerFileGuard.WriteSandboxZoneIdentifier(target);
            _extractedPaths[entry.EntryIndex] = target;
            return target;
        }
        return null;
    }

    private void PrefetchNeighbors()
    {
        if (_playlist.Count <= 1) return;
        int nextIdx = (_currentIndex + 1) % _playlist.Count;
        var nextEntry = _playlist[nextIdx];
        if (_cache.ContainsKey(nextEntry.EntryIndex)) return;

        _ = Task.Run(async () =>
        {
            try
            {
                var bmp = await ExtractAndDecodeAsync(nextEntry);
                if (bmp is not null)
                {
                    await Dispatcher.InvokeAsync(() => StoreInCache(nextEntry.EntryIndex, bmp));
                }
            }
            catch { }
        });
    }

    private void TouchCache(uint idx)
    {
        _lruOrder.Remove(idx);
        _lruOrder.AddFirst(idx);
    }

    private void StoreInCache(uint idx, BitmapImage bmp)
    {
        if (_cache.ContainsKey(idx))
        {
            _cache[idx] = bmp;
            TouchCache(idx);
            return;
        }
        _cache[idx] = bmp;
        _lruOrder.AddFirst(idx);
        while (_lruOrder.Count > MaxCacheEntries)
        {
            uint evict = _lruOrder.Last!.Value;
            _lruOrder.RemoveLast();
            _cache.Remove(evict);
        }
    }

    private void ApplyFitZoom()
    {
        if (PreviewImage.Source is not BitmapSource src) return;
        double vw = Math.Max(64, Viewport.ActualWidth - 40);
        double vh = Math.Max(64, Viewport.ActualHeight - 40);
        bool swapped = Math.Abs(((int)Math.Round(_angle) % 180)) == 90;
        double iw = swapped ? src.PixelHeight : src.PixelWidth;
        double ih = swapped ? src.PixelWidth : src.PixelHeight;
        if (iw <= 0 || ih <= 0) return;

        double fitScale = Math.Min(1.0, Math.Min(vw / iw, vh / ih));
        _zoom = fitScale;
        ScaleTx.ScaleX = _zoom;
        ScaleTx.ScaleY = _zoom;
        ZoomTextBtn.Content = "适应";
    }

    private void ApplyZoomValue(double scale)
    {
        _zoom = Math.Clamp(scale, 0.05, 8.0);
        ScaleTx.ScaleX = _zoom;
        ScaleTx.ScaleY = _zoom;
        ZoomTextBtn.Content = $"{Math.Round(_zoom * 100)}%";
    }

    private void ShowOverlay(string text)
    {
        OverlayText.Text = text;
        OverlayBadge.Visibility = Visibility.Visible;
    }

    private async void Prev_Click(object sender, RoutedEventArgs e)
    {
        if (_playlist.Count <= 1) return;
        _currentIndex = (_currentIndex - 1 + _playlist.Count) % _playlist.Count;
        await LoadCurrentAsync();
    }

    private async void Next_Click(object sender, RoutedEventArgs e)
    {
        if (_playlist.Count <= 1) return;
        _currentIndex = (_currentIndex + 1) % _playlist.Count;
        await LoadCurrentAsync();
    }

    private async void ScopeCombo_SelectionChanged(object sender, SelectionChangedEventArgs e)
    {
        if (!_initialized) return;
        uint? keep = (_currentIndex >= 0 && _currentIndex < _playlist.Count) ? _playlist[_currentIndex].EntryIndex : null;
        RebuildPlaylist(keep);
        await LoadCurrentAsync();
    }

    private void ZoomIn_Click(object sender, RoutedEventArgs e) { _fitMode = false; ApplyZoomValue(_zoom * 1.25); }
    private void ZoomOut_Click(object sender, RoutedEventArgs e) { _fitMode = false; ApplyZoomValue(_zoom / 1.25); }
    private void ToggleFit_Click(object sender, RoutedEventArgs e)
    {
        _fitMode = !_fitMode;
        if (_fitMode) ApplyFitZoom();
        else ApplyZoomValue(1.0);
    }

    private void RotateLeft_Click(object sender, RoutedEventArgs e)
    {
        _angle = (_angle - 90) % 360;
        RotateTx.Angle = _angle;
        if (_fitMode) ApplyFitZoom();
    }

    private void RotateRight_Click(object sender, RoutedEventArgs e)
    {
        _angle = (_angle + 90) % 360;
        RotateTx.Angle = _angle;
        if (_fitMode) ApplyFitZoom();
    }

    private void CopyImage_Click(object sender, RoutedEventArgs e)
    {
        if (PreviewImage.Source is BitmapSource bmp)
        {
            Clipboard.SetImage(bmp);
            StatusText.Text = "已复制图片到剪贴板";
        }
    }

    private async void ExtractOne_Click(object sender, RoutedEventArgs e)
    {
        if (_currentIndex < 0 || _currentIndex >= _playlist.Count) return;
        var entry = _playlist[_currentIndex];
        var dlg = new SaveFileDialog
        {
            FileName = Path.GetFileName(entry.Path.Replace('/', '\\')),
            Filter = "图片文件 (*.*)|*.*"
        };
        if (dlg.ShowDialog() != true) return;
        string? src = await EnsureExtractedFileAsync(entry);
        if (src is not null && File.Exists(src))
        {
            File.Copy(src, dlg.FileName, overwrite: true);
            StatusText.Text = $"已提取到：{dlg.FileName}";
        }
    }

    private async void ExternalOpen_Click(object sender, RoutedEventArgs e)
    {
        if (_currentIndex < 0 || _currentIndex >= _playlist.Count) return;
        string? path = await EnsureExtractedFileAsync(_playlist[_currentIndex]);
        if (path is not null && File.Exists(path))
        {
            Process.Start(new ProcessStartInfo(path) { UseShellExecute = true });
        }
    }

    private void Viewport_PreviewMouseWheel(object sender, MouseWheelEventArgs e)
    {
        _fitMode = false;
        ApplyZoomValue(e.Delta > 0 ? _zoom * 1.15 : _zoom / 1.15);
        e.Handled = true;
    }

    private void Viewport_MouseLeftButtonDown(object sender, MouseButtonEventArgs e)
    {
        if (e.ClickCount == 2)
        {
            ToggleFit_Click(sender, e);
            return;
        }
        _isDragging = true;
        _dragStart = e.GetPosition(Viewport);
        _startHOff = Viewport.HorizontalOffset;
        _startVOff = Viewport.VerticalOffset;
        Viewport.CaptureMouse();
    }

    private void Viewport_MouseLeftButtonUp(object sender, MouseButtonEventArgs e)
    {
        if (_isDragging)
        {
            _isDragging = false;
            Viewport.ReleaseMouseCapture();
        }
    }

    private void Viewport_MouseMove(object sender, MouseEventArgs e)
    {
        if (!_isDragging) return;
        Point cur = e.GetPosition(Viewport);
        Viewport.ScrollToHorizontalOffset(_startHOff - (cur.X - _dragStart.X));
        Viewport.ScrollToVerticalOffset(_startVOff - (cur.Y - _dragStart.Y));
    }

    private void Viewport_SizeChanged(object sender, SizeChangedEventArgs e)
    {
        if (_fitMode && PreviewImage.Source is not null) ApplyFitZoom();
    }

    private void Window_PreviewKeyDown(object sender, KeyEventArgs e)
    {
        if (e.Key == Key.Left || e.Key == Key.PageUp) { Prev_Click(sender, e); e.Handled = true; }
        else if (e.Key == Key.Right || e.Key == Key.PageDown || e.Key == Key.Space) { Next_Click(sender, e); e.Handled = true; }
        else if (e.Key == Key.OemPlus || e.Key == Key.Add) { ZoomIn_Click(sender, e); e.Handled = true; }
        else if (e.Key == Key.OemMinus || e.Key == Key.Subtract) { ZoomOut_Click(sender, e); e.Handled = true; }
        else if (e.Key == Key.D0 || e.Key == Key.NumPad0) { _fitMode = true; ApplyFitZoom(); e.Handled = true; }
        else if (e.Key == Key.D1 || e.Key == Key.NumPad1) { _fitMode = false; ApplyZoomValue(1.0); e.Handled = true; }
        else if (e.Key == Key.R) { RotateRight_Click(sender, e); e.Handled = true; }
        else if (e.Key == Key.L) { RotateLeft_Click(sender, e); e.Handled = true; }
        else if (e.Key == Key.C && Keyboard.Modifiers == ModifierKeys.Control) { CopyImage_Click(sender, e); e.Handled = true; }
        else if (e.Key == Key.Escape) { Close(); e.Handled = true; }
    }

    private void CleanupTemp()
    {
        try
        {
            if (Directory.Exists(_tempRoot))
                Directory.Delete(_tempRoot, recursive: true);
        }
        catch
        {
            // Ignore temp files held briefly by external viewers.
        }
    }

    private static string FormatSize(ulong bytes)
    {
        if (bytes < 1024) return $"{bytes} B";
        if (bytes < 1048576) return $"{bytes / 1024.0:F1} KB";
        return $"{bytes / 1048576.0:F2} MB";
    }
}
