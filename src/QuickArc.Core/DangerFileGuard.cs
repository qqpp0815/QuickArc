namespace QuickArc.Core;

public static class DangerFileGuard
{
    // 15 dangerous executable / script / shortcut extensions blocked from direct double-click launch.
    public static readonly HashSet<string> BlockedExtensions = new(StringComparer.OrdinalIgnoreCase)
    {
        ".exe", ".bat", ".cmd", ".ps1", ".vbs",
        ".js", ".jse", ".msi", ".msp", ".scr",
        ".pif", ".lnk", ".hta", ".com", ".reg"
    };

    public static bool IsDangerousEntry(string entryPath)
    {
        if (string.IsNullOrWhiteSpace(entryPath)) return true;

        // Strip trailing dots/spaces (e.g. "evil.exe.") before evaluating extension.
        string trimmed = entryPath.TrimEnd('.', ' ', '\t');
        if (trimmed.Contains(':', StringComparison.Ordinal))
        {
            // Any colon in relative archive entry path could hide ADS.
            return true;
        }
        string ext = Path.GetExtension(trimmed);
        return !string.IsNullOrEmpty(ext) && BlockedExtensions.Contains(ext);
    }

    public static bool IsReadOnlyFormat(string formatOrPath)
    {
        if (string.IsNullOrWhiteSpace(formatOrPath)) return false;
        string lower = formatOrPath.Trim().ToLowerInvariant();
        if (lower is "rar" or "rar5" or "iso" or "udf") return true;
        string ext = Path.GetExtension(lower);
        return ext is ".rar" or ".iso" or ".001" or ".002" or ".r00" or ".z01";
    }

    public static void WriteSandboxZoneIdentifier(string filePath)
    {
        try
        {
            File.WriteAllText(filePath + ":Zone.Identifier", "[ZoneTransfer]\r\nZoneId=3\r\n");
        }
        catch
        {
            // Best-effort on non-NTFS volumes; NTFS always succeeds.
        }
    }
}
