using System.Windows;
using System.Windows.Controls;
using QuickArc.UI;
using Xunit;

namespace QuickArc.UI.Tests;

public sealed class CompressDialogRegressionTests
{
    [Fact]
    public void CompressDialog_ConstructsWithoutNullReference_AndSwitchesFormats()
    {
        Exception? captured = null;
        string? initialOut = null;
        string? after7zOut = null;
        string? afterTzstOut = null;
        int formatCount = 0;
        bool closedAfterCancel = false;

        var thread = new Thread(() =>
        {
            try
            {
                if (Application.Current is null)
                {
                    var app = new Application();
                    app.Resources.MergedDictionaries.Add(new ResourceDictionary
                    {
                        Source = new Uri("pack://application:,,,/QuickArc;component/Themes/LightTheme.xaml", UriKind.Absolute)
                    });
                    app.Resources.MergedDictionaries.Add(new ResourceDictionary
                    {
                        Source = new Uri("pack://application:,,,/QuickArc;component/Themes/ModernControls.xaml", UriKind.Absolute)
                    });
                }

                string sample = Path.Combine(Path.GetTempPath(), $"qa_dlg_{Guid.NewGuid():N}.txt");
                File.WriteAllText(sample, "regression test");
                try
                {
                    var dlg = new CompressDialog(new[] { sample });
                    initialOut = dlg.CurrentOutputPath;
                    formatCount = dlg.FormatCount;

                    var fmtCombo = (ComboBox)dlg.FindName("FormatCombo")!;
                    fmtCombo.SelectedIndex = 1; // 7z
                    after7zOut = dlg.CurrentOutputPath;

                    fmtCombo.SelectedIndex = 3; // tar.zst
                    afterTzstOut = dlg.CurrentOutputPath;

                    dlg.Closed += (_, _) => closedAfterCancel = true;
                    dlg.Close();
                }
                finally
                {
                    if (File.Exists(sample)) File.Delete(sample);
                }
            }
            catch (Exception ex)
            {
                captured = ex;
            }
        });
        thread.SetApartmentState(ApartmentState.STA);
        thread.Start();
        thread.Join();

        Assert.Null(captured);
        Assert.Equal(10, formatCount);
        Assert.NotNull(initialOut);
        Assert.EndsWith(".zip", initialOut, StringComparison.OrdinalIgnoreCase);
        Assert.EndsWith(".7z", after7zOut, StringComparison.OrdinalIgnoreCase);
        Assert.EndsWith(".tar.zst", afterTzstOut, StringComparison.OrdinalIgnoreCase);
        Assert.True(closedAfterCancel);
    }

    [Fact]
    public void CompressDialog_TogglesSfxModeCleanly()
    {
        Exception? captured = null;
        string? sfxOut = null;
        string? revertedOut = null;

        var thread = new Thread(() =>
        {
            try
            {
                if (Application.Current is null)
                {
                    var app = new Application();
                    app.Resources.MergedDictionaries.Add(new ResourceDictionary
                    {
                        Source = new Uri("pack://application:,,,/QuickArc;component/Themes/LightTheme.xaml", UriKind.Absolute)
                    });
                    app.Resources.MergedDictionaries.Add(new ResourceDictionary
                    {
                        Source = new Uri("pack://application:,,,/QuickArc;component/Themes/ModernControls.xaml", UriKind.Absolute)
                    });
                }

                string sample = Path.Combine(Path.GetTempPath(), $"qa_sfx_{Guid.NewGuid():N}.txt");
                File.WriteAllText(sample, "sfx toggle test");
                try
                {
                    var dlg = new CompressDialog(new[] { sample });
                    var sfxChk = (CheckBox)dlg.FindName("CreateSfxCheck")!;
                    sfxChk.IsChecked = true;
                    sfxOut = dlg.CurrentOutputPath;
                    sfxChk.IsChecked = false;
                    revertedOut = dlg.CurrentOutputPath;
                    dlg.Close();
                }
                finally
                {
                    if (File.Exists(sample)) File.Delete(sample);
                }
            }
            catch (Exception ex)
            {
                captured = ex;
            }
        });
        thread.SetApartmentState(ApartmentState.STA);
        thread.Start();
        thread.Join();

        Assert.Null(captured);
        Assert.EndsWith(".exe", sfxOut, StringComparison.OrdinalIgnoreCase);
        Assert.EndsWith(".zip", revertedOut, StringComparison.OrdinalIgnoreCase);
    }
}
