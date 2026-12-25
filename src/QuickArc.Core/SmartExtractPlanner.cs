namespace QuickArc.Core;

public static class SmartExtractPlanner
{
    public static string ResolveOutputDirectory(string baseDir, ProbeData probe, string mode)
    {
        if (mode == "to_folder" || (mode == "smart" && string.Equals(probe.SmartLayout, "multi_root", StringComparison.OrdinalIgnoreCase)))
        {
            string folder = string.IsNullOrWhiteSpace(probe.SuggestedFolderName) ? "Archive_Output" : probe.SuggestedFolderName;
            return Path.Combine(baseDir, folder);
        }
        return baseDir;
    }

    public static string SuggestArchiveOutputPath(IReadOnlyList<string> inputPaths, string format)
    {
        if (inputPaths.Count == 0) return "";
        string ext = format.StartsWith('.') ? format : "." + format;
        string first = inputPaths[0];
        string parent = Path.GetDirectoryName(first) ?? Environment.CurrentDirectory;
        string baseName;
        if (inputPaths.Count == 1)
        {
            baseName = Directory.Exists(first)
                ? Path.GetFileName(first.TrimEnd('\\', '/'))
                : Path.GetFileNameWithoutExtension(first);
        }
        else
        {
            baseName = Path.GetFileName(parent.TrimEnd('\\', '/'));
        }
        if (string.IsNullOrWhiteSpace(baseName)) baseName = "Archive";
        return Path.Combine(parent, baseName + ext);
    }

    public static List<string> ReadAndDeleteTargetsFile(string targetsFilePath)
    {
        if (string.IsNullOrWhiteSpace(targetsFilePath) || !File.Exists(targetsFilePath))
            return new List<string>();

        try
        {
            return File.ReadAllLines(targetsFilePath, System.Text.Encoding.UTF8)
                .Select(l => l.Trim())
                .Where(l => !string.IsNullOrEmpty(l))
                .ToList();
        }
        finally
        {
            try
            {
                File.Delete(targetsFilePath);
            }
            catch
            {
                // Best-effort cleanup of invoke list file.
            }
        }
    }
}
