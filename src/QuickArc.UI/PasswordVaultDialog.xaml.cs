using System.Windows;
using QuickArc.Core;

namespace QuickArc.UI;

public partial class PasswordVaultDialog : Window
{
    public PasswordVaultDialog()
    {
        InitializeComponent();
        ThemeManager.RegisterWindow(this);
        EnableCheck.IsChecked = App.Settings.PasswordVaultEnabled;
        RefreshList();
    }

    private void RefreshList()
    {
        VaultList.ItemsSource = null;
        VaultList.ItemsSource = App.Vault.Entries;
    }

    private void EnableChanged(object sender, RoutedEventArgs e)
    {
        App.Settings.PasswordVaultEnabled = EnableCheck.IsChecked == true;
        App.Settings.Save();
    }

    private void Add_Click(object sender, RoutedEventArgs e)
    {
        if (string.IsNullOrEmpty(PwdBox.Password)) return;
        App.Vault.AddOrTouch(PwdBox.Password, LabelBox.Text.Trim());
        PwdBox.Clear();
        LabelBox.Clear();
        RefreshList();
    }

    private void Delete_Click(object sender, RoutedEventArgs e)
    {
        if (VaultList.SelectedItem is PasswordVaultEntry entry)
        {
            App.Vault.Remove(entry);
            RefreshList();
        }
    }

    private void Clear_Click(object sender, RoutedEventArgs e)
    {
        App.Vault.Clear();
        RefreshList();
    }

    private void Close_Click(object sender, RoutedEventArgs e) => Close();
}
