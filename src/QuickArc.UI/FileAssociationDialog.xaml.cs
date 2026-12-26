using System.IO;
using System.Windows;
using QuickArc.Core;

namespace QuickArc.UI;

public partial class FileAssociationDialog : Window
{
    public sealed class ExtOption
    {
        public string Extension { get; init; } = "";
        public string Display { get; init; } = "";
        public bool DefaultSelected { get; init; }
        public bool IsChecked { get; set; }
    }

    private readonly List<ExtOption> _options;

    public FileAssociationDialog()
    {
        InitializeComponent();
        ThemeManager.RegisterWindow(this);

        var current = new HashSet<string>(FileAssociationRegistrar.GetRegisteredExtensions(), StringComparer.OrdinalIgnoreCase);
        bool useDefaults = current.Count == 0;

        _options = FileAssociationRegistrar.AllFormats.Select(f => new ExtOption
        {
            Extension = f.Extension,
            Display = f.Extension.ToUpperInvariant(),
            DefaultSelected = f.DefaultSelected,
            IsChecked = useDefaults ? f.DefaultSelected : current.Contains(f.Extension)
        }).ToList();

        ExtList.ItemsSource = _options;
    }

    private void SelectDefault_Click(object sender, RoutedEventArgs e)
    {
        foreach (var o in _options) o.IsChecked = o.DefaultSelected;
        ExtList.Items.Refresh();
    }

    private void ClearAll_Click(object sender, RoutedEventArgs e)
    {
        foreach (var o in _options) o.IsChecked = false;
        ExtList.Items.Refresh();
    }

    private void OpenSettings_Click(object sender, RoutedEventArgs e)
    {
        FileAssociationRegistrar.OpenDefaultAppsSettings();
    }

    private void Cancel_Click(object sender, RoutedEventArgs e) => Close();

    private void Apply_Click(object sender, RoutedEventArgs e)
    {
        try
        {
            var selected = _options.Where(o => o.IsChecked).Select(o => o.Extension).ToList();
            var unselected = _options.Where(o => !o.IsChecked).Select(o => o.Extension).ToList();

            if (unselected.Count > 0)
                FileAssociationRegistrar.Unregister(unselected);

            if (selected.Count == 0)
            {
                MessageBox.Show("已取消全部 QuickArc 文件关联。", "文件关联", MessageBoxButton.OK, MessageBoxImage.Information);
                Close();
                return;
            }

            string exePath = Environment.ProcessPath ?? Path.Combine(AppContext.BaseDirectory, "QuickArc.exe");
            var res = FileAssociationRegistrar.Register(exePath, App.Runtime.ShellExtDll, selected);

            if (res.LockedByWindows.Count > 0)
            {
                HintBanner.Visibility = Visibility.Visible;
                HintText.Text =
                    $"已注册 {res.Registered.Count} 种格式的 QuickArc 图标与打开方式。\n" +
                    $"以下格式仍被系统默认选择锁定：{string.Join("、", res.LockedByWindows)}。\n" +
                    "请点击下方按钮，在 Windows「默认应用 → QuickArc」中点一下对应格式即可立即换上彩色图标。";
                return;
            }

            MessageBox.Show(
                $"已为 {res.Registered.Count} 种压缩格式启用 QuickArc 彩色图标与双击打开！\n" +
                (res.CleanedDeadUserChoice.Count > 0
                    ? $"已顺手清理 {res.CleanedDeadUserChoice.Count} 个已卸载软件的失效残留关联（{string.Join("、", res.CleanedDeadUserChoice)}）。"
                    : ""),
                "文件关联已生效",
                MessageBoxButton.OK,
                MessageBoxImage.Information);
            Close();
        }
        catch (Exception ex)
        {
            MessageBox.Show(ex.Message, "文件关联设置失败", MessageBoxButton.OK, MessageBoxImage.Warning);
        }
    }
}
