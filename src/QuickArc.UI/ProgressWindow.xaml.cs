using System.Diagnostics;
using System.IO;
using System.Windows;
using System.Windows.Shell;
using QuickArc.Core;

namespace QuickArc.UI;

public sealed class BatchExtractOptions
{
    public string? DestDirOverride { get; set; }
    public string? ConflictPolicyOverride { get; set; }
    public string? SharedPassword { get; set; }
    public bool ContinueOnError { get; set; } = true;
    public bool RecycleSourceOnSuccess { get; set; }
    public bool OpenFolderWhenDone { get; set; }
    public bool ShowSummaryWhenMultiple { get; set; }
}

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

    public async Task RunExtractBatchAsync(IReadOnlyList<string> archivePaths, string mode, BatchExtractOptions? options = null)
    {
        await using var client = new ArchiveHelperClient(App.Runtime.ArchiveHelperExe);
        var progress = CreateProgressReporter();
        string conflict = !string.IsNullOrWhiteSpace(options?.ConflictPolicyOverride)
            ? options!.ConflictPolicyOverride!
            : (string.IsNullOrWhiteSpace(App.Settings.ConflictPolicy) ? "overwrite" : App.Settings.ConflictPolicy);
        bool continueOnError = options?.ContinueOnError ?? false;
        int succeeded = 0;
        var failures = new List<string>();
        string? lastOutDir = null;

        try
        {
            for (int i = 0; i < archivePaths.Count; i++)
            {
                if (_cts.IsCancellationRequested) break;
                string archivePath = archivePaths[i];
                string fileName = Path.GetFileName(archivePath);
                string destDir = !string.IsNullOrWhiteSpace(options?.DestDirOverride)
                    ? options!.DestDirOverride!
                    : (Path.GetDirectoryName(archivePath) ?? Environment.CurrentDirectory);
                string prefix = archivePaths.Count > 1 ? $"[{i + 1}/{archivePaths.Count}] " : "";
                Title = $"{prefix}QuickArc 正在解压";
                StatusText.Text = $"{prefix}正在解压：{fileName}";
                _sw.Restart();

                var candidates = new List<string>();
                if (!string.IsNullOrEmpty(options?.SharedPassword))
                    candidates.Add(options!.SharedPassword!);
                if (App.Settings.PasswordVaultEnabled)
                    candidates.AddRange(App.Vault.GetCandidates());
                candidates = candidates.Distinct().ToList();

                var res = await client.ExtractAsync(archivePath, destDir, mode, null, conflict, candidates, true, false, progress, _cts.Token);

                while (!res.Ok && res.Code == "ERR_BAD_PASSWORD" && !_cts.IsCancellationRequested)
                {
                    var pwdDlg = new PasswordDialog($"请输入「{fileName}」的密码：");
                    if (pwdDlg.ShowDialog() != true)
                    {
                        if (continueOnError)
                        {
                            failures.Add($"{fileName}：已跳过（未提供密码）");
                            break;
                        }
                        Close();
                        return;
                    }
                    if (pwdDlg.SaveToVault && !string.IsNullOrEmpty(pwdDlg.Password))
                    {
                        App.Vault.AddOrTouch(pwdDlg.Password, fileName);
                    }
                    _sw.Restart();
                    res = await client.ExtractAsync(archivePath, destDir, mode, null, conflict, new[] { pwdDlg.Password }, true, false, progress, _cts.Token);
                }

                if (!res.Ok)
                {
                    if (continueOnError)
                    {
                        if (!failures.Any(f => f.StartsWith(fileName + "：", StringComparison.Ordinal)))
                            failures.Add($"{fileName}：{res.Code} {res.ErrorMessage}".Trim());
                        continue;
                    }
                    TaskbarProgress.ProgressState = TaskbarItemProgressState.Error;
                    MessageBox.Show($"{res.Code}\n{res.ErrorMessage}", "QuickArc 解压未完成", MessageBoxButton.OK, MessageBoxImage.Warning);
                    Close();
                    return;
                }

                succeeded++;
                lastOutDir = res.Data?.ResolvedOutputDir ?? destDir;
                if (options?.RecycleSourceOnSuccess == true)
                {
                    RecycleBinHelper.MoveToRecycleBin(new[] { archivePath });
                }
                if (archivePaths.Count == 1 && App.Settings.OpenFolderAfterExtract && !string.IsNullOrEmpty(lastOutDir))
                {
                    Process.Start("explorer.exe", $"\"{lastOutDir}\"");
                }
            }

            if (options?.OpenFolderWhenDone == true && succeeded > 0)
            {
                string folderToOpen = !string.IsNullOrWhiteSpace(options.DestDirOverride)
                    ? options.DestDirOverride!
                    : (lastOutDir ?? "");
                if (!string.IsNullOrEmpty(folderToOpen) && Directory.Exists(folderToOpen))
                    Process.Start("explorer.exe", $"\"{folderToOpen}\"");
            }

            if (archivePaths.Count > 1 && (failures.Count > 0 || options?.ShowSummaryWhenMultiple == true))
            {
                string summary = $"批量解压完成：成功 {succeeded} 个，失败/跳过 {failures.Count} 个。";
                if (failures.Count > 0)
                {
                    summary += "\n\n未成功项：\n" + string.Join("\n", failures.Take(10));
                    if (failures.Count > 10) summary += $"\n… 等共 {failures.Count} 项";
                }
                MessageBox.Show(summary, "QuickArc 批量解压结果", MessageBoxButton.OK,
                    failures.Count > 0 ? MessageBoxImage.Warning : MessageBoxImage.Information);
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
        string desired = SmartExtractPlanner.SuggestArchiveOutputPath(inputPaths, "zip");
        string outPath = SmartExtractPlanner.MakeUniqueArchivePath(desired);
        await RunCreateAsync("zip", outPath, inputPaths, "fast", null, false);
    }

    public async Task RunCreateAsync(
        string format,
        string outputPath,
        IReadOnlyList<string> inputPaths,
        string level,
        string? password,
        bool encryptHeaders,
        ulong volumeSizeBytes = 0,
        string zipEncryption = "zipcrypto",
        bool solid = true,
        uint threadCount = 0,
        bool verifyAfter = false,
        bool recycleSourceAfter = false,
        string? comment = null)
    {
        await using var client = new ArchiveHelperClient(App.Runtime.ArchiveHelperExe);
        var progress = CreateProgressReporter();

        StatusText.Text = volumeSizeBytes > 0
            ? $"正在分卷压缩：{Path.GetFileName(outputPath)}"
            : $"正在压缩：{Path.GetFileName(outputPath)}";
        try
        {
            var res = await client.CreateAsync(
                format, outputPath, inputPaths, level, password, encryptHeaders,
                progress, _cts.Token, volumeSizeBytes, zipEncryption, solid, threadCount, comment);
            if (!res.Ok)
            {
                TaskbarProgress.ProgressState = TaskbarItemProgressState.Error;
                MessageBox.Show($"{res.Code}\n{res.ErrorMessage}", "QuickArc 压缩失败", MessageBoxButton.OK, MessageBoxImage.Warning);
                return;
            }

            string finalArchive = res.Data?.OutputPath ?? outputPath;
            if (verifyAfter && !_cts.IsCancellationRequested)
            {
                StatusText.Text = "正在校验完整性…";
                _sw.Restart();
                var pwds = string.IsNullOrEmpty(password) ? null : new[] { password };
                var testRes = await client.TestAsync(finalArchive, pwds, progress, _cts.Token);
                if (!testRes.Ok || testRes.Data?.Passed != true)
                {
                    TaskbarProgress.ProgressState = TaskbarItemProgressState.Error;
                    MessageBox.Show($"压缩包已生成但完整性校验未通过：{testRes.Code}\n{testRes.ErrorMessage}", "校验警告", MessageBoxButton.OK, MessageBoxImage.Warning);
                    return;
                }
            }

            if (recycleSourceAfter && !_cts.IsCancellationRequested)
            {
                StatusText.Text = "正在将源文件移入回收站…";
                RecycleBinHelper.MoveToRecycleBin(inputPaths);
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

    public async Task RunCreateSfxAsync(
        string outputExePath,
        IReadOnlyList<string> inputPaths,
        string level,
        string title,
        string defaultExtractDir,
        string? welcomeMessage,
        bool openFolderAfterExtract,
        bool recycleSourceAfter)
    {
        string tempZip = outputExePath + ".quickarc_sfx_src.tmp.zip";
        await using var client = new ArchiveHelperClient(App.Runtime.ArchiveHelperExe);
        var progress = CreateProgressReporter();
        StatusText.Text = $"正在打包自解压源数据：{Path.GetFileName(outputExePath)}";
        try
        {
            var cr = await client.CreateAsync("zip", tempZip, inputPaths, level, null, false, progress, _cts.Token, comment: welcomeMessage);
            if (!cr.Ok)
            {
                TaskbarProgress.ProgressState = TaskbarItemProgressState.Error;
                MessageBox.Show($"{cr.Code}\n{cr.ErrorMessage}", "创建自解压包失败", MessageBoxButton.OK, MessageBoxImage.Warning);
                return;
            }
            StatusText.Text = "正在封装为自解压 EXE…";
            var sfx = await client.CreateSfxAsync(
                tempZip, outputExePath, App.Runtime.SfxStubExe,
                title, defaultExtractDir, welcomeMessage, true, openFolderAfterExtract, _cts.Token);
            if (!sfx.Ok)
            {
                TaskbarProgress.ProgressState = TaskbarItemProgressState.Error;
                MessageBox.Show($"{sfx.Code}\n{sfx.ErrorMessage}", "封装自解压 EXE 失败", MessageBoxButton.OK, MessageBoxImage.Warning);
                return;
            }
            if (recycleSourceAfter && !_cts.IsCancellationRequested)
            {
                StatusText.Text = "正在将源文件移入回收站…";
                RecycleBinHelper.MoveToRecycleBin(inputPaths);
            }
        }
        catch (Exception ex)
        {
            TaskbarProgress.ProgressState = TaskbarItemProgressState.Error;
            MessageBox.Show(ex.Message, "QuickArc 错误", MessageBoxButton.OK, MessageBoxImage.Error);
        }
        finally
        {
            try { if (File.Exists(tempZip)) File.Delete(tempZip); } catch { }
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
