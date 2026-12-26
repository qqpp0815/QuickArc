using System.Runtime.InteropServices;
using System.Windows;
using System.Windows.Interop;
using Microsoft.Win32;

namespace QuickArc.UI;

public static class ThemeManager
{
    private const int DWMWA_USE_IMMERSIVE_DARK_MODE = 20;
    private const int DWMWA_WINDOW_CORNER_PREFERENCE = 33;
    private const int DWMWCP_ROUND = 2;

    [DllImport("dwmapi.dll", PreserveSig = true)]
    private static extern int DwmSetWindowAttribute(IntPtr hwnd, int attr, ref int attrValue, int attrSize);

    public static bool IsDark { get; private set; }

    public static bool DetectSystemDarkMode()
    {
        try
        {
            using var key = Registry.CurrentUser.OpenSubKey(@"Software\Microsoft\Windows\CurrentVersion\Themes\Personalize");
            if (key?.GetValue("AppsUseLightTheme") is int v)
                return v == 0;
        }
        catch
        {
            // Default light if unreadable.
        }
        return false;
    }

    public static void ApplyTheme(string themePref)
    {
        IsDark = themePref?.ToLowerInvariant() switch
        {
            "dark" => true,
            "light" => false,
            _ => DetectSystemDarkMode()
        };

        var merged = Application.Current.Resources.MergedDictionaries;
        var existing = merged.FirstOrDefault(d =>
            d.Source is not null &&
            (d.Source.OriginalString.Contains("LightTheme.xaml", StringComparison.OrdinalIgnoreCase) ||
             d.Source.OriginalString.Contains("DarkTheme.xaml", StringComparison.OrdinalIgnoreCase)));

        string targetUri = IsDark ? "Themes/DarkTheme.xaml" : "Themes/LightTheme.xaml";
        var newDict = new ResourceDictionary { Source = new Uri(targetUri, UriKind.Relative) };

        if (existing is not null)
        {
            int idx = merged.IndexOf(existing);
            merged[idx] = newDict;
        }
        else
        {
            merged.Insert(0, newDict);
        }

        foreach (Window win in Application.Current.Windows)
        {
            ApplyWindowChrome(win);
        }
    }

    public static void ToggleTheme()
    {
        string next = IsDark ? "light" : "dark";
        App.Settings.Theme = next;
        App.Settings.Save();
        ApplyTheme(next);
    }

    public static void ApplyWindowChrome(Window window)
    {
        if (PresentationSource.FromVisual(window) is HwndSource src)
        {
            int dark = IsDark ? 1 : 0;
            DwmSetWindowAttribute(src.Handle, DWMWA_USE_IMMERSIVE_DARK_MODE, ref dark, sizeof(int));
            int corner = DWMWCP_ROUND;
            DwmSetWindowAttribute(src.Handle, DWMWA_WINDOW_CORNER_PREFERENCE, ref corner, sizeof(int));
        }
    }

    public static void RegisterWindow(Window window)
    {
        window.SourceInitialized += (_, _) => ApplyWindowChrome(window);
    }
}

public static class WindowHelper
{
    public static void BringToFront(Window window)
    {
        try
        {
            if (window.WindowState == WindowState.Minimized)
                window.WindowState = WindowState.Normal;
            bool prev = window.Topmost;
            window.Topmost = true;
            window.Activate();
            window.Topmost = prev;
            window.Focus();
        }
        catch
        {
            // Non-fatal activation helper.
        }
    }
}
