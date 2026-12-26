using System.Diagnostics;
using System.IO;
using System.Windows;
using Microsoft.Win32;
using QuickArc.Core;

namespace QuickArc.UI;

public partial class SfxConfigDialog : Window
{
    private readonly string _sourceZip;

    public SfxConfigDialog(string sourceZipPath, string? initialComment = null)
    {
        _sourceZip = sourceZipPath;
        InitializeComponent();
        ThemeManager.RegisterWindow(this);

        string dir = Path.GetDirectoryName(sourceZipPath) ?? Environment.CurrentDirectory;
        string stem = Path.GetFileNameWithoutExtension(sourceZipPath);
        SourceBox.Text = sourceZipPath;
        OutputBox.Text = SmartExtractPlanner.MakeUniqueArchivePath(Path.Combine(dir, stem + ".exe"));
        TitleBox.Text = $"{stem} — 自解压安装";
        DefaultDirBox.Text = $".\\{stem}";
        WelcomeBox.Text = initialComment ?? "";
    }

    private void Browse_Click(object sender, RoutedEventArgs e)
    {
        var dlg = new SaveFileDialog
        {
            FileName = OutputBox.Text,
            Filter = "自解压可执行程序 (*.exe)|*.exe"
        };
        if (dlg.ShowDialog() == true) OutputBox.Text = dlg.FileName;
    }

    private async void Create_Click(object sender, RoutedEventArgs e)
    {
        string outExe = OutputBox.Text.Trim();
        if (string.IsNullOrEmpty(outExe))
        {
            MessageBox.Show("请指定输出 EXE 路径。", "提示", MessageBoxButton.OK, MessageBoxImage.Information);
            return;
        }
        CreateBtn.IsEnabled = false;
        try
        {
            await using var client = new ArchiveHelperClient(App.Runtime.ArchiveHelperExe);
            var res = await client.CreateSfxAsync(
                _sourceZip,
                outExe,
                App.Runtime.SfxStubExe,
                TitleBox.Text.Trim(),
                DefaultDirBox.Text.Trim(),
                WelcomeBox.Text,
                OverwriteCheck.IsChecked == true,
                OpenFolderCheck.IsChecked == true);
            if (!res.Ok || res.Data is null)
            {
                MessageBox.Show($"{res.Code}\n{res.ErrorMessage}", "生成自解压包失败", MessageBoxButton.OK, MessageBoxImage.Warning);
                return;
            }
            var r = MessageBox.Show(
                $"自解压包生成成功！\n\n文件：{res.Data.OutputPath}\n大小：{res.Data.ExeBytes / 1024.0:F1} KB（{res.Data.EntryCount} 项）\n\n是否在资源管理器中定位该文件？",
                "QuickArc 自解压包",
                MessageBoxButton.YesNo,
                MessageBoxImage.Information);
            if (r == MessageBoxResult.Yes)
            {
                Process.Start("explorer.exe", $"/select,\"{res.Data.OutputPath}\"");
            }
            DialogResult = true;
            Close();
        }
        catch (Exception ex)
        {
            MessageBox.Show(ex.Message, "生成自解压包异常", MessageBoxButton.OK, MessageBoxImage.Error);
        }
        finally
        {
            CreateBtn.IsEnabled = true;
        }
    }

    private void Cancel_Click(object sender, RoutedEventArgs e) => Close();
}
