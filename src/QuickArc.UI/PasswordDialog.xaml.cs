using System.Windows;

namespace QuickArc.UI;

public partial class PasswordDialog : Window
{
    public string Password { get; private set; } = "";
    public bool SaveToVault => SaveCheck.IsChecked == true;

    public PasswordDialog(string prompt)
    {
        InitializeComponent();
        PromptText.Text = prompt;
        SaveCheck.IsChecked = App.Settings.PasswordVaultEnabled;
        Loaded += (_, _) => PwdBox.Focus();
    }

    private void Ok_Click(object sender, RoutedEventArgs e)
    {
        Password = PwdBox.Password;
        DialogResult = true;
    }

    private void Cancel_Click(object sender, RoutedEventArgs e) => DialogResult = false;
}
