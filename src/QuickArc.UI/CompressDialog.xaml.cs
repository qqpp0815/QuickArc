using System.Windows;
using System.Windows.Controls;
using Microsoft.Win32;
using QuickArc.Core;

namespace QuickArc.UI;

public partial class CompressDialog : Window
{
    private readonly IReadOnlyList<string> _inputs;

    public CompressDialog(IReadOnlyList<string> inputs)
    {
        InitializeComponent();
        _inputs = inputs;
        OutputBox.Text = SmartExtractPlanner.SuggestArchiveOutputPath(inputs, App.Settings.LastCreateFormat);
        foreach (ComboBoxItem item in FormatCombo.Items)
        {
            if (item.Content?.ToString() == App.Settings.LastCreateFormat)
            {
                FormatCombo.SelectedItem = item;
                break;
            }
        }
    }

    private string SelectedFormat => (FormatCombo.SelectedItem as ComboBoxItem)?.Content?.ToString() ?? "zip";
    private string SelectedLevel => (LevelCombo.SelectedItem as ComboBoxItem)?.Tag?.ToString() ?? "normal";

    private void FormatChanged(object sender, SelectionChangedEventArgs e)
    {
        if (OutputBox is null || _inputs.Count == 0) return;
        OutputBox.Text = SmartExtractPlanner.SuggestArchiveOutputPath(_inputs, SelectedFormat);
    }

    private void Browse_Click(object sender, RoutedEventArgs e)
    {
        var dlg = new SaveFileDialog
        {
            FileName = OutputBox.Text,
            Filter = "压缩文件 (*.zip;*.7z;*.zst;*.tar.zst)|*.zip;*.7z;*.zst;*.tar.zst"
        };
        if (dlg.ShowDialog() == true)
        {
            OutputBox.Text = dlg.FileName;
        }
    }

    private async void Start_Click(object sender, RoutedEventArgs e)
    {
        string outPath = OutputBox.Text.Trim();
        if (string.IsNullOrEmpty(outPath) || _inputs.Count == 0)
        {
            MessageBox.Show("请选择要压缩的文件和输出路径。", "提示");
            return;
        }
        if (DangerFileGuard.IsReadOnlyFormat(outPath))
        {
            MessageBox.Show("D1=A 合规约束：不支持创建 RAR 格式，请改用 zip / 7z / zst。", "只读格式");
            return;
        }

        string fmt = SelectedFormat;
        string lvl = SelectedLevel;
        string? pwd = string.IsNullOrEmpty(PwdBox.Password) ? null : PwdBox.Password;
        bool encHeaders = EncryptHeadersCheck.IsChecked == true;

        App.Settings.LastCreateFormat = fmt;
        App.Settings.LastCreateLevel = lvl;
        App.Settings.Save();

        Hide();
        var prog = new ProgressWindow();
        prog.Show();
        await prog.RunCreateAsync(fmt, outPath, _inputs, lvl, pwd, encHeaders);
        Close();
    }
}
