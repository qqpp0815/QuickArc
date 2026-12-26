using System.Windows;
using System.Windows.Controls;

namespace QuickArc.UI;

public partial class SettingsDialog : Window
{
    public SettingsDialog()
    {
        InitializeComponent();
        ThemeManager.RegisterWindow(this);
        SelectTag(ConflictCombo, App.Settings.ConflictPolicy);
        SelectTag(ThemeCombo, App.Settings.Theme);
        OpenAfterCheck.IsChecked = App.Settings.OpenFolderAfterExtract;
    }

    private static void SelectTag(ComboBox combo, string tag)
    {
        foreach (ComboBoxItem item in combo.Items)
        {
            if (string.Equals(item.Tag?.ToString(), tag, StringComparison.OrdinalIgnoreCase))
            {
                combo.SelectedItem = item;
                return;
            }
        }
        combo.SelectedIndex = 0;
    }

    private void Cancel_Click(object sender, RoutedEventArgs e) => Close();

    private void Save_Click(object sender, RoutedEventArgs e)
    {
        App.Settings.ConflictPolicy = (ConflictCombo.SelectedItem as ComboBoxItem)?.Tag?.ToString() ?? "overwrite";
        App.Settings.Theme = (ThemeCombo.SelectedItem as ComboBoxItem)?.Tag?.ToString() ?? "system";
        App.Settings.OpenFolderAfterExtract = OpenAfterCheck.IsChecked == true;
        App.Settings.Save();
        ThemeManager.ApplyTheme(App.Settings.Theme);
        DialogResult = true;
        Close();
    }
}
