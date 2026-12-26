using System.Diagnostics;
using System.Runtime.InteropServices;
using Microsoft.Win32;

namespace QuickArc.Core;

public sealed record ArchiveFormatAssociation(
    string Extension,
    string ProgId,
    string FriendlyName,
    int IconResourceId,
    bool DefaultSelected);

public sealed record AssociationResult(
    IReadOnlyList<string> Registered,
    IReadOnlyList<string> CleanedDeadUserChoice,
    IReadOnlyList<string> LockedByWindows);

public static class FileAssociationRegistrar
{
    private const string CapabilitiesPath = @"Software\QuickArc\Capabilities";
    private const string FileAssocCapPath = CapabilitiesPath + @"\FileAssociations";
    private const string RegisteredAppsPath = @"Software\RegisteredApplications";
    private const string RegisteredAppName = "QuickArc";
    private const int SHCNE_ASSOCCHANGED = 0x08000000;
    private const uint SHCNF_IDLIST = 0x0000;

    [DllImport("shell32.dll")]
    private static extern void SHChangeNotify(int wEventId, uint uFlags, IntPtr dwItem1, IntPtr dwItem2);

    public static readonly IReadOnlyList<ArchiveFormatAssociation> AllFormats =
    [
        new(".zip",  "QuickArc.zip",  "QuickArc ZIP 压缩文件",   101, true),
        new(".7z",   "QuickArc.7z",   "QuickArc 7Z 压缩文件",    102, true),
        new(".rar",  "QuickArc.rar",  "QuickArc RAR 压缩文件",   103, true),
        new(".tar",  "QuickArc.tar",  "QuickArc TAR 归档文件",   105, true),
        new(".gz",   "QuickArc.gz",   "QuickArc GZIP 压缩文件",  105, true),
        new(".tgz",  "QuickArc.tgz",  "QuickArc TGZ 压缩归档",   105, true),
        new(".bz2",  "QuickArc.bz2",  "QuickArc BZIP2 压缩文件", 105, true),
        new(".xz",   "QuickArc.xz",   "QuickArc XZ 压缩文件",    105, true),
        new(".zst",  "QuickArc.zst",  "QuickArc ZSTD 压缩文件",  104, true),
        new(".tzst", "QuickArc.tzst", "QuickArc TZST 压缩归档",  104, true),
        new(".001",  "QuickArc.001",  "QuickArc 分卷压缩文件",   106, true),
        new(".iso",  "QuickArc.iso",  "QuickArc ISO 光盘镜像",   106, false),
    ];

    public static IReadOnlyList<string> DefaultExtensions =>
        AllFormats.Where(f => f.DefaultSelected).Select(f => f.Extension).ToList();

    public static ArchiveFormatAssociation? FindFormat(string extension)
    {
        if (string.IsNullOrWhiteSpace(extension)) return null;
        string norm = extension.StartsWith('.') ? extension.ToLowerInvariant() : "." + extension.ToLowerInvariant();
        return AllFormats.FirstOrDefault(f => string.Equals(f.Extension, norm, StringComparison.OrdinalIgnoreCase));
    }

    public static List<string> GetRegisteredExtensions()
    {
        var result = new List<string>();
        foreach (var fmt in AllFormats)
        {
            using var key = Registry.CurrentUser.OpenSubKey($@"Software\Classes\{fmt.Extension}");
            if (string.Equals(key?.GetValue(null) as string, fmt.ProgId, StringComparison.OrdinalIgnoreCase))
            {
                result.Add(fmt.Extension);
            }
        }
        return result;
    }

    public static bool IsAnyRegistered() => GetRegisteredExtensions().Count > 0;

    public static AssociationResult Register(string uiExePath, string shellExtDllPath, IEnumerable<string> extensions)
    {
        if (string.IsNullOrWhiteSpace(uiExePath) || !File.Exists(uiExePath))
            throw new FileNotFoundException("QuickArc.exe not found.", uiExePath);
        if (string.IsNullOrWhiteSpace(shellExtDllPath) || !File.Exists(shellExtDllPath))
            throw new FileNotFoundException("QuickArcShellExt.dll not found.", shellExtDllPath);

        var targetExts = extensions
            .Select(FindFormat)
            .Where(f => f is not null)
            .Cast<ArchiveFormatAssociation>()
            .DistinctBy(f => f.Extension)
            .ToList();

        var registered = new List<string>();
        var cleanedDead = new List<string>();
        var locked = new List<string>();

        if (targetExts.Count == 0)
        {
            return new AssociationResult(registered, cleanedDead, locked);
        }

        using (var capKey = Registry.CurrentUser.CreateSubKey(CapabilitiesPath))
        {
            capKey.SetValue("ApplicationName", RegisteredAppName, RegistryValueKind.String);
            capKey.SetValue("ApplicationDescription", "QuickArc 极速智能解压缩", RegistryValueKind.String);
            capKey.SetValue("ApplicationIcon", $"\"{uiExePath}\",0", RegistryValueKind.String);
        }

        using (var appReg = Registry.CurrentUser.CreateSubKey(RegisteredAppsPath))
        {
            appReg.SetValue(RegisteredAppName, CapabilitiesPath, RegistryValueKind.String);
        }

        using (var capAssoc = Registry.CurrentUser.CreateSubKey(FileAssocCapPath))
        {
            foreach (var fmt in targetExts)
            {
                // 1. ProgId with color-coded icon inside QuickArcShellExt.dll and open command
                using (var progKey = Registry.CurrentUser.CreateSubKey($@"Software\Classes\{fmt.ProgId}"))
                {
                    progKey.SetValue(null, fmt.FriendlyName, RegistryValueKind.String);
                    progKey.SetValue("FriendlyTypeName", fmt.FriendlyName, RegistryValueKind.String);

                    using var iconKey = progKey.CreateSubKey("DefaultIcon");
                    iconKey.SetValue(null, $"\"{shellExtDllPath}\",-{fmt.IconResourceId}", RegistryValueKind.String);

                    using var cmdKey = progKey.CreateSubKey(@"shell\open\command");
                    cmdKey.SetValue(null, $"\"{uiExePath}\" \"%1\"", RegistryValueKind.String);
                }

                // 2. Extension association & OpenWithProgids
                using (var extKey = Registry.CurrentUser.CreateSubKey($@"Software\Classes\{fmt.Extension}"))
                {
                    extKey.SetValue(null, fmt.ProgId, RegistryValueKind.String);
                    using var owp = extKey.CreateSubKey("OpenWithProgids");
                    owp.SetValue(fmt.ProgId, "", RegistryValueKind.String);
                }

                // 3. Windows Default Apps Capability mapping
                capAssoc.SetValue(fmt.Extension, fmt.ProgId, RegistryValueKind.String);
                registered.Add(fmt.Extension);

                // 4. Clean strictly orphaned UserChoice pointing to a deleted ProgId (no ACL/hash tampering!)
                HandleOrphanedUserChoice(fmt, cleanedDead, locked);
            }
        }

        NotifyShellIconsChanged();
        return new AssociationResult(registered, cleanedDead, locked);
    }

    private static void HandleOrphanedUserChoice(
        ArchiveFormatAssociation fmt,
        List<string> cleanedDead,
        List<string> locked)
    {
        string fileExtPath = $@"Software\Microsoft\Windows\CurrentVersion\Explorer\FileExts\{fmt.Extension}";
        string userChoicePath = fileExtPath + @"\UserChoice";
        string? existingProgId;

        using (var uc = Registry.CurrentUser.OpenSubKey(userChoicePath, writable: false))
        {
            if (uc is null) return;
            existingProgId = (uc.GetValue("ProgId") ?? uc.GetValue("Progid")) as string;
        }

        if (string.IsNullOrWhiteSpace(existingProgId)) return;
        if (string.Equals(existingProgId, fmt.ProgId, StringComparison.OrdinalIgnoreCase)) return;

        bool targetExists = false;
        using (var check = Registry.ClassesRoot.OpenSubKey(existingProgId, writable: false))
        {
            targetExists = check is not null;
        }

        if (targetExists)
        {
            // Valid UserChoice owned by another installed app — respect it, list for user visibility.
            locked.Add($"{fmt.Extension}（当前：{existingProgId}）");
            return;
        }

        // Attempt standard HKCU delete ONLY for dead/orphaned ProgIDs (never touch ACLs/UCPD/hashes).
        try
        {
            using var parent = Registry.CurrentUser.OpenSubKey(fileExtPath, writable: true);
            if (parent is not null)
            {
                parent.DeleteSubKey("UserChoice", throwOnMissingSubKey: false);
                cleanedDead.Add(fmt.Extension);
            }
        }
        catch
        {
            locked.Add($"{fmt.Extension}（残留：{existingProgId}，被系统保护）");
        }
    }

    public static void Unregister(IEnumerable<string>? extensions = null)
    {
        var targets = extensions is null
            ? AllFormats.ToList()
            : extensions.Select(FindFormat).Where(f => f is not null).Cast<ArchiveFormatAssociation>().ToList();

        foreach (var fmt in targets)
        {
            Registry.CurrentUser.DeleteSubKeyTree($@"Software\Classes\{fmt.ProgId}", throwOnMissingSubKey: false);

            using (var extKey = Registry.CurrentUser.OpenSubKey($@"Software\Classes\{fmt.Extension}", writable: true))
            {
                if (extKey is not null)
                {
                    if (string.Equals(extKey.GetValue(null) as string, fmt.ProgId, StringComparison.OrdinalIgnoreCase))
                    {
                        extKey.SetValue(null, "", RegistryValueKind.String);
                    }
                    using var owp = extKey.OpenSubKey("OpenWithProgids", writable: true);
                    owp?.DeleteValue(fmt.ProgId, throwOnMissingValue: false);
                }
            }

            using var capAssoc = Registry.CurrentUser.OpenSubKey(FileAssocCapPath, writable: true);
            capAssoc?.DeleteValue(fmt.Extension, throwOnMissingValue: false);
        }

        if (GetRegisteredExtensions().Count == 0)
        {
            using var appReg = Registry.CurrentUser.OpenSubKey(RegisteredAppsPath, writable: true);
            appReg?.DeleteValue(RegisteredAppName, throwOnMissingValue: false);
            Registry.CurrentUser.DeleteSubKeyTree(CapabilitiesPath, throwOnMissingSubKey: false);
        }

        NotifyShellIconsChanged();
    }

    public static void SyncIfRegistered(string uiExePath, string shellExtDllPath)
    {
        try
        {
            var current = GetRegisteredExtensions();
            if (current.Count == 0) return;
            if (!File.Exists(uiExePath) || !File.Exists(shellExtDllPath)) return;

            foreach (string ext in current)
            {
                var fmt = FindFormat(ext);
                if (fmt is null) continue;
                using var progKey = Registry.CurrentUser.CreateSubKey($@"Software\Classes\{fmt.ProgId}");
                using var iconKey = progKey.CreateSubKey("DefaultIcon");
                iconKey.SetValue(null, $"\"{shellExtDllPath}\",-{fmt.IconResourceId}", RegistryValueKind.String);
                using var cmdKey = progKey.CreateSubKey(@"shell\open\command");
                cmdKey.SetValue(null, $"\"{uiExePath}\" \"%1\"", RegistryValueKind.String);
            }
            using var capKey = Registry.CurrentUser.CreateSubKey(CapabilitiesPath);
            capKey.SetValue("ApplicationIcon", $"\"{uiExePath}\",0", RegistryValueKind.String);
            NotifyShellIconsChanged();
        }
        catch
        {
            // Non-fatal sync helper.
        }
    }

    public static void NotifyShellIconsChanged()
    {
        try
        {
            SHChangeNotify(SHCNE_ASSOCCHANGED, SHCNF_IDLIST, IntPtr.Zero, IntPtr.Zero);
        }
        catch
        {
            // Ignore on non-shell environments.
        }
    }

    public static void OpenDefaultAppsSettings()
    {
        try
        {
            Process.Start(new ProcessStartInfo("ms-settings:defaultapps?registeredAppUser=QuickArc")
            {
                UseShellExecute = true
            });
        }
        catch
        {
            Process.Start(new ProcessStartInfo("ms-settings:defaultapps") { UseShellExecute = true });
        }
    }
}
