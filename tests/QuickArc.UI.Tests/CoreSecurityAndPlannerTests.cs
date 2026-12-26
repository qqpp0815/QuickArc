using System.Text;
using QuickArc.Core;
using Xunit;

namespace QuickArc.UI.Tests;

public sealed class CoreSecurityAndPlannerTests
{
    [Theory]
    [InlineData("a.exe")]
    [InlineData("A.EXE")]
    [InlineData("evil.exe.")]
    [InlineData("evil.exe ")]
    [InlineData("run.bat")]
    [InlineData("run.cmd")]
    [InlineData("s.ps1")]
    [InlineData("s.vbs")]
    [InlineData("s.js")]
    [InlineData("s.jse")]
    [InlineData("setup.msi")]
    [InlineData("patch.msp")]
    [InlineData("x.scr")]
    [InlineData("x.pif")]
    [InlineData("x.lnk")]
    [InlineData("x.hta")]
    [InlineData("x.com")]
    [InlineData("x.reg")]
    [InlineData("doc.txt:hidden")]
    public void DangerFileGuard_BlocksAllDangerousExtensionsAndAds(string path)
    {
        Assert.True(DangerFileGuard.IsDangerousEntry(path));
    }

    [Theory]
    [InlineData("notes.txt")]
    [InlineData("report.pdf")]
    [InlineData("photo.png")]
    [InlineData("data.json")]
    public void DangerFileGuard_AllowsSafeExtensions(string path)
    {
        Assert.False(DangerFileGuard.IsDangerousEntry(path));
    }

    [Fact]
    public void DangerFileGuard_MarksRarIsoAndMultiVolumeReadOnly()
    {
        Assert.True(DangerFileGuard.IsReadOnlyFormat("rar"));
        Assert.True(DangerFileGuard.IsReadOnlyFormat("C:\\a\\b.rar"));
        Assert.True(DangerFileGuard.IsReadOnlyFormat("C:\\a\\b.iso"));
        Assert.True(DangerFileGuard.IsReadOnlyFormat("C:\\a\\b.7z.001"));
        Assert.False(DangerFileGuard.IsReadOnlyFormat("zip"));
        Assert.False(DangerFileGuard.IsReadOnlyFormat("7z"));
    }

    [Fact]
    public void SmartExtractPlanner_ResolvesWithoutDoubleNestingOrScattering()
    {
        var singleDir = new ProbeData { SmartLayout = "single_root_dir", SuggestedFolderName = "pkg" };
        var singleFile = new ProbeData { SmartLayout = "single_root_file", SuggestedFolderName = "pkg" };
        var multiRoot = new ProbeData { SmartLayout = "multi_root", SuggestedFolderName = "pkg" };

        Assert.Equal(@"C:\Out", SmartExtractPlanner.ResolveOutputDirectory(@"C:\Out", singleDir, "smart"));
        Assert.Equal(@"C:\Out", SmartExtractPlanner.ResolveOutputDirectory(@"C:\Out", singleFile, "smart"));
        Assert.Equal(@"C:\Out\pkg", SmartExtractPlanner.ResolveOutputDirectory(@"C:\Out", multiRoot, "smart"));
        Assert.Equal(@"C:\Out\pkg", SmartExtractPlanner.ResolveOutputDirectory(@"C:\Out", singleDir, "to_folder"));
    }

    [Fact]
    public void TargetsFileReader_ReadsUtf8AndDeletesListFile()
    {
        string tmp = Path.Combine(Path.GetTempPath(), $"qa_lst_{Guid.NewGuid():N}.lst");
        File.WriteAllLines(tmp, new[] { @"C:\中文\a.zip", @"D:\b.txt" }, new UTF8Encoding(false));

        var list = SmartExtractPlanner.ReadAndDeleteTargetsFile(tmp);
        Assert.Equal(2, list.Count);
        Assert.Equal(@"C:\中文\a.zip", list[0]);
        Assert.False(File.Exists(tmp));
    }

    [Fact]
    public void PasswordVault_EncryptsWithDpapiNoPlaintextAndCapsAt20()
    {
        string tmp = Path.Combine(Path.GetTempPath(), $"qa_vault_{Guid.NewGuid():N}.dat");
        try
        {
            var vault = new PasswordVault(tmp);
            string marker = "SuperUniquePwd_987654!";
            vault.AddOrTouch(marker, "secret-1");
            for (int i = 0; i < 25; i++)
            {
                vault.AddOrTouch($"pwd_{i}", $"lbl_{i}");
            }
            Assert.Equal(PasswordVault.MaxEntries, vault.Entries.Count);

            byte[] rawBytes = File.ReadAllBytes(tmp);
            string rawUtf8 = Encoding.UTF8.GetString(rawBytes);
            Assert.DoesNotContain(marker, rawUtf8);
            Assert.DoesNotContain("pwd_24", rawUtf8);

            var reloaded = new PasswordVault(tmp);
            Assert.Equal(PasswordVault.MaxEntries, reloaded.Entries.Count);
            Assert.Contains("pwd_24", reloaded.GetCandidates());
        }
        finally
        {
            if (File.Exists(tmp)) File.Delete(tmp);
        }
    }

    [Fact]
    public void RuntimeBootstrapper_ExtractsGzipPayloadsIntoHashedDirIdempotently()
    {
        string tmp = Path.Combine(Path.GetTempPath(), $"qa_rt_{Guid.NewGuid():N}");
        try
        {
            byte[] GzipBytes(string text)
            {
                using var ms = new MemoryStream();
                using (var gz = new System.IO.Compression.GZipStream(ms, System.IO.Compression.CompressionLevel.Fastest, leaveOpen: true))
                {
                    byte[] raw = Encoding.UTF8.GetBytes(text);
                    gz.Write(raw, 0, raw.Length);
                }
                return ms.ToArray();
            }

            var streams1 = new Dictionary<string, Stream>
            {
                ["ArchiveHelper.exe"] = new MemoryStream(GzipBytes("helper-bin")),
                ["7z.dll"] = new MemoryStream(GzipBytes("sevenzip-bin")),
                ["QuickArcShellExt.dll"] = new MemoryStream(GzipBytes("shellext-bin")),
                ["QuickArcSfx.exe"] = new MemoryStream(GzipBytes("sfx-bin")),
            };
            var p1 = RuntimeBootstrapper.ExtractFromStreams(streams1, tmp);
            Assert.True(p1.IsEmbeddedMode);
            Assert.Equal("helper-bin", File.ReadAllText(p1.ArchiveHelperExe));
            Assert.Equal("sevenzip-bin", File.ReadAllText(p1.SevenZipDll));
            Assert.Equal("shellext-bin", File.ReadAllText(p1.ShellExtDll));
            Assert.Equal("sfx-bin", File.ReadAllText(p1.SfxStubExe));

            // Second call with identical payloads must reuse exact same hashed directory
            var streams2 = new Dictionary<string, Stream>
            {
                ["ArchiveHelper.exe"] = new MemoryStream(GzipBytes("helper-bin")),
                ["7z.dll"] = new MemoryStream(GzipBytes("sevenzip-bin")),
                ["QuickArcShellExt.dll"] = new MemoryStream(GzipBytes("shellext-bin")),
                ["QuickArcSfx.exe"] = new MemoryStream(GzipBytes("sfx-bin")),
            };
            var p2 = RuntimeBootstrapper.ExtractFromStreams(streams2, tmp);
            Assert.Equal(p1.RuntimeDir, p2.RuntimeDir);
        }
        finally
        {
            if (Directory.Exists(tmp)) Directory.Delete(tmp, recursive: true);
        }
    }

    [Fact]
    public void FileAssociationRegistrar_MapsFormatsToUniqueProgIdsAndIcons()
    {
        Assert.True(FileAssociationRegistrar.AllFormats.Count >= 12);
        Assert.Equal(101, FileAssociationRegistrar.FindFormat(".zip")!.IconResourceId);
        Assert.Equal(102, FileAssociationRegistrar.FindFormat("7z")!.IconResourceId);
        Assert.Equal(103, FileAssociationRegistrar.FindFormat(".RAR")!.IconResourceId);
        Assert.Equal(104, FileAssociationRegistrar.FindFormat(".zst")!.IconResourceId);
        Assert.Equal(105, FileAssociationRegistrar.FindFormat(".tar")!.IconResourceId);
        Assert.Equal(106, FileAssociationRegistrar.FindFormat(".iso")!.IconResourceId);
        Assert.Contains(".zip", FileAssociationRegistrar.DefaultExtensions);
        Assert.DoesNotContain(".iso", FileAssociationRegistrar.DefaultExtensions);

        var uniqueProgIds = FileAssociationRegistrar.AllFormats.Select(f => f.ProgId).Distinct().Count();
        Assert.Equal(FileAssociationRegistrar.AllFormats.Count, uniqueProgIds);
    }

    [Fact]
    public void MakeUniqueArchivePath_IncrementsSimpleCompoundAndSplitPaths()
    {
        string tmp = Path.Combine(Path.GetTempPath(), $"qa_uniq_{Guid.NewGuid():N}");
        Directory.CreateDirectory(tmp);
        try
        {
            // Free path stays unchanged
            string freeZip = Path.Combine(tmp, "fresh.zip");
            Assert.Equal(freeZip, SmartExtractPlanner.MakeUniqueArchivePath(freeZip));

            // Simple .zip increments past existing (1)
            string baseZip = Path.Combine(tmp, "src.zip");
            File.WriteAllText(baseZip, "old");
            File.WriteAllText(Path.Combine(tmp, "src (1).zip"), "old1");
            Assert.Equal(Path.Combine(tmp, "src (2).zip"), SmartExtractPlanner.MakeUniqueArchivePath(baseZip));

            // Compound .tar.zst keeps compound extension intact
            string baseTzst = Path.Combine(tmp, "bundle.tar.zst");
            File.WriteAllText(baseTzst, "old");
            Assert.Equal(Path.Combine(tmp, "bundle (1).tar.zst"), SmartExtractPlanner.MakeUniqueArchivePath(baseTzst));

            // Split volume checks .001
            string base7z = Path.Combine(tmp, "pkg.7z");
            File.WriteAllText(base7z + ".001", "part1");
            Assert.Equal(Path.Combine(tmp, "pkg (1).7z"), SmartExtractPlanner.MakeUniqueArchivePath(base7z, isSplitVolume: true));
        }
        finally
        {
            Directory.Delete(tmp, recursive: true);
        }
    }

    [Theory]
    [InlineData("cover.png", true)]
    [InlineData("dir/photo.JPG", true)]
    [InlineData("anim.webp", true)]
    [InlineData("scan.gif", true)]
    [InlineData("notes.txt", false)]
    [InlineData("evil.exe", false)]
    [InlineData("fake.png.exe", false)]
    public void ArchiveMediaHelper_IdentifiesSafeImages(string path, bool expected)
    {
        Assert.Equal(expected, ArchiveMediaHelper.IsImageEntry(path));
    }

    [Fact]
    public void NaturalStringComparer_SortsNumericSequencesNaturally()
    {
        var list = new List<string> { "page10.png", "page2.png", "page1.png", "第10页.jpg", "第2页.jpg" };
        list.Sort(NaturalStringComparer.Instance);
        Assert.Equal(new[] { "page1.png", "page2.png", "page10.png", "第2页.jpg", "第10页.jpg" }, list);
    }
}
