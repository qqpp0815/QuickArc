using Microsoft.Win32;

namespace QuickArc.Core;

public static class ShellMenuRegistrar
{
    public const string ClassicClsid = "{E7B42A10-8C9E-4F12-9A3B-5C6D7E8F9001}";
    private const string AppRegPath = @"Software\QuickArc";
    private const string ClsidRegPath = @"Software\Classes\CLSID\" + ClassicClsid;
    private const string FileHandlerPath = @"Software\Classes\*\shellex\ContextMenuHandlers\QuickArc";
    private const string DirHandlerPath = @"Software\Classes\Directory\shellex\ContextMenuHandlers\QuickArc";

    public static bool IsClassicRegistered()
    {
        using var key = Registry.CurrentUser.OpenSubKey(FileHandlerPath);
        return key?.GetValue(null) as string == ClassicClsid;
    }

    public static void SyncIfRegistered(string shellExtDllPath, string uiExePath)
    {
        try
        {
            if (!IsClassicRegistered()) return;
            if (!File.Exists(shellExtDllPath)) return;

            using (var appKey = Registry.CurrentUser.CreateSubKey(AppRegPath))
            {
                if (!string.IsNullOrEmpty(uiExePath) && File.Exists(uiExePath))
                    appKey?.SetValue("ExePath", uiExePath, RegistryValueKind.String);
            }

            using var inproc = Registry.CurrentUser.CreateSubKey(ClsidRegPath + @"\InprocServer32");
            inproc?.SetValue(null, shellExtDllPath, RegistryValueKind.String);
            inproc?.SetValue("ThreadingModel", "Apartment", RegistryValueKind.String);
        }
        catch
        {
            // Best-effort sync; do not block app startup.
        }
    }

    public static void RegisterClassic(string shellExtDllPath, string uiExePath)
    {
        if (!File.Exists(shellExtDllPath))
            throw new FileNotFoundException("QuickArcShellExt.dll not found.", shellExtDllPath);

        using (var appKey = Registry.CurrentUser.CreateSubKey(AppRegPath))
        {
            appKey.SetValue("ExePath", uiExePath, RegistryValueKind.String);
        }

        using (var clsidKey = Registry.CurrentUser.CreateSubKey(ClsidRegPath))
        {
            clsidKey.SetValue(null, "QuickArc Classic Context Menu", RegistryValueKind.String);
            using var inproc = clsidKey.CreateSubKey("InprocServer32");
            inproc.SetValue(null, shellExtDllPath, RegistryValueKind.String);
            inproc.SetValue("ThreadingModel", "Apartment", RegistryValueKind.String);
        }

        using (var fh = Registry.CurrentUser.CreateSubKey(FileHandlerPath))
        {
            fh.SetValue(null, ClassicClsid, RegistryValueKind.String);
        }

        using (var dh = Registry.CurrentUser.CreateSubKey(DirHandlerPath))
        {
            dh.SetValue(null, ClassicClsid, RegistryValueKind.String);
        }
    }

    public static void UnregisterClassic()
    {
        Registry.CurrentUser.DeleteSubKeyTree(ClsidRegPath, throwOnMissingSubKey: false);
        Registry.CurrentUser.DeleteSubKeyTree(FileHandlerPath, throwOnMissingSubKey: false);
        Registry.CurrentUser.DeleteSubKeyTree(DirHandlerPath, throwOnMissingSubKey: false);
    }
}
