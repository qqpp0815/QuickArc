using System.IO.Compression;
using System.Reflection;
using System.Security.Cryptography;
using Microsoft.Win32;

namespace QuickArc.Core;

public sealed record RuntimePaths(
    string ArchiveHelperExe,
    string SevenZipDll,
    string ShellExtDll,
    string SfxStubExe,
    string RuntimeDir,
    bool IsEmbeddedMode);

public static class RuntimeBootstrapper
{
    public const string ResourcePrefix = "QuickArc.Embedded.";
    private static readonly string[] PayloadNames =
    {
        "ArchiveHelper.exe",
        "7z.dll",
        "QuickArcShellExt.dll",
        "QuickArcSfx.exe"
    };

    public static RuntimePaths EnsureReady(Assembly? resourceAssembly = null, string? runtimeBaseDir = null)
    {
        var asm = resourceAssembly ?? Assembly.GetEntryAssembly() ?? Assembly.GetExecutingAssembly();
        var present = new Dictionary<string, Stream>(StringComparer.Ordinal);
        try
        {
            foreach (string name in PayloadNames)
            {
                Stream? s = asm.GetManifestResourceStream(ResourcePrefix + name + ".gz");
                if (s is not null) present[name] = s;
            }

            if (present.Count == PayloadNames.Length)
            {
                string baseDir = runtimeBaseDir ?? Path.Combine(
                    Environment.GetFolderPath(Environment.SpecialFolder.LocalApplicationData),
                    "QuickArc",
                    "runtime");

                var paths = ExtractFromStreams(present, baseDir);
                TryRecordCurrentExePath();
                string? currentExe = Environment.ProcessPath;
                if (!string.IsNullOrEmpty(currentExe))
                {
                    ShellMenuRegistrar.SyncIfRegistered(paths.ShellExtDll, currentExe);
                    FileAssociationRegistrar.SyncIfRegistered(currentExe, paths.ShellExtDll);
                }
                return paths;
            }
        }
        finally
        {
            foreach (var s in present.Values) s.Dispose();
        }

        string fallbackDir = AppContext.BaseDirectory;
        return new RuntimePaths(
            Path.Combine(fallbackDir, "ArchiveHelper.exe"),
            Path.Combine(fallbackDir, "7z.dll"),
            Path.Combine(fallbackDir, "QuickArcShellExt.dll"),
            Path.Combine(fallbackDir, "QuickArcSfx.exe"),
            fallbackDir,
            IsEmbeddedMode: false);
    }

    public static RuntimePaths ExtractFromStreams(IReadOnlyDictionary<string, Stream> gzStreams, string targetBaseDir)
    {
        // Compute composite SHA-256 prefix over sorted resource names + bytes for deterministic cache versioning.
        using var sha = IncrementalHash.CreateHash(HashAlgorithmName.SHA256);
        var buffered = new Dictionary<string, byte[]>(StringComparer.Ordinal);
        foreach (string name in PayloadNames)
        {
            if (!gzStreams.TryGetValue(name, out var stream))
                throw new InvalidDataException($"Missing embedded payload stream: {name}");
            using var ms = new MemoryStream();
            stream.CopyTo(ms);
            byte[] bytes = ms.ToArray();
            buffered[name] = bytes;
            sha.AppendData(System.Text.Encoding.UTF8.GetBytes(name));
            sha.AppendData(bytes);
        }

        string hashHex = Convert.ToHexString(sha.GetHashAndReset())[..12].ToLowerInvariant();
        string versionDir = Path.Combine(targetBaseDir, hashHex);
        Directory.CreateDirectory(versionDir);

        foreach (string name in PayloadNames)
        {
            string dest = Path.Combine(versionDir, name);
            string marker = dest + ".ok";
            if (File.Exists(dest) && File.Exists(marker))
            {
                continue;
            }

            string tmp = dest + $".{Environment.ProcessId}.tmp";
            using (var input = new MemoryStream(buffered[name], writable: false))
            using (var gz = new GZipStream(input, CompressionMode.Decompress))
            using (var output = new FileStream(tmp, FileMode.Create, FileAccess.Write, FileShare.None))
            {
                gz.CopyTo(output);
            }

            try
            {
                File.Move(tmp, dest, overwrite: true);
                File.WriteAllText(marker, hashHex);
            }
            catch (IOException) when (File.Exists(dest))
            {
                // Another instance extracted or locked the same immutable hashed runtime file.
                try { File.Delete(tmp); } catch { }
            }
        }

        return new RuntimePaths(
            Path.Combine(versionDir, "ArchiveHelper.exe"),
            Path.Combine(versionDir, "7z.dll"),
            Path.Combine(versionDir, "QuickArcShellExt.dll"),
            Path.Combine(versionDir, "QuickArcSfx.exe"),
            versionDir,
            IsEmbeddedMode: true);
    }

    private static void TryRecordCurrentExePath()
    {
        try
        {
            string? exe = Environment.ProcessPath;
            if (string.IsNullOrEmpty(exe) || !File.Exists(exe)) return;
            using var key = Registry.CurrentUser.CreateSubKey(@"Software\QuickArc");
            key?.SetValue("ExePath", exe, RegistryValueKind.String);
        }
        catch
        {
            // Non-fatal: runtime still works without registry entry.
        }
    }
}
