using System.Windows;

namespace QuickArc.UI;

public partial class PasswordDialog : Window
{
    private bool _showPwd;
    public string Password { get; private set; } = "";
    public bool SaveToVault => SaveCheck.IsChecked == true;

    public PasswordDialog(string prompt)
    {
        InitializeComponent();
        ThemeManager.RegisterWindow(this);
        PromptText.Text = prompt;
        SaveCheck.IsChecked = App.Settings.PasswordVaultEnabled;
        Loaded += (_, _) =>
        {
            WindowHelper.BringToFront(this);
            PwdBox.Focus();
        };
    }

    private void TogglePwd_Click(object sender, RoutedEventArgs e)
    {
        _showPwd = !_showPwd;
        if (_showPwd)
        {
            PwdVisibleBox.Text = PwdBox.Password;
            PwdBox.Visibility = Visibility.Collapsed;
            PwdVisibleBox.Visibility = Visibility.Visible;
            PwdVisibleBox.Focus();
        }
        else
        {
            PwdBox.Password = PwdVisibleBox.Text;
            PwdVisibleBox.Visibility = Visibility.Collapsed;
            PwdBox.Visibility = Visibility.Visible;
            PwdBox.Focus();
        }
    }

    private void Ok_Click(object sender, RoutedEventArgs e)
    {
        Password = _showPwd ? PwdVisibleBox.Text : PwdBox.Password;
        DialogResult = true;
    }

    private void Cancel_Click(object sender, RoutedEventArgs e)
    {
        DialogResult = false;
        Close();
    }
}
