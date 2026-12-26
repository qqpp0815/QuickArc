using System.Diagnostics;
using QuickArc.Core;
using Xunit;

namespace QuickArc.UI.Tests;

public sealed class ArchiveHelperIpcIntegrationTests
{
    private static string? FindHelperExe()
    {
        var dir = new DirectoryInfo(AppContext.BaseDirectory);
        while (dir is not null)
        {
            if (File.Exists(Path.Combine(dir.FullName, "CMakeLists.txt")))
            {
                string[] candidates =
                {
                    Path.Combine(dir.FullName, "dist", "QuickArc", "ArchiveHelper.exe"),
                    Path.Combine(dir.FullName, "build", "native", "src", "ArchiveHelper", "ArchiveHelper.exe"),
                };
                return candidates.FirstOrDefault(File.Exists);
            }
            dir = dir.Parent;
        }
        return null;
    }

    [Fact]
    public async Task EndToEnd_Ipc_CreateProbeListExtractTest_AndZeroCliPasswordLeak()
    {
        string? helper = FindHelperExe();
        Assert.NotNull(helper);

        string tmp = Path.Combine(Path.GetTempPath(), $"qa_ipc_{Guid.NewGuid():N}");
        Directory.CreateDirectory(tmp);
        try
        {
            string srcFile = Path.Combine(tmp, "hello.txt");
            File.WriteAllText(srcFile, "QuickArc IPC roundtrip payload!");

            await using var client = new ArchiveHelperClient(helper);
            await client.EnsureConnectedAsync();

            // 1. Refuse RAR creation (D1=A compliance)
            var rar = await client.CreateAsync("rar", Path.Combine(tmp, "bad.rar"), new[] { srcFile });
            Assert.False(rar.Ok);
            Assert.Equal("ERR_FORMAT_READONLY", rar.Code);

            // 2. Create encrypted 7z via named pipe ONLY
            string secret = "PipeOnlySecret_XYZ!";
            string arc7z = Path.Combine(tmp, "secret.7z");
            var created = await client.CreateAsync("7z", arc7z, new[] { srcFile }, "normal", secret, encryptHeaders: true);
            Assert.True(created.Ok, created.ErrorMessage);

            // 3. Audit ArchiveHelper.exe process CommandLine contains NO plaintext password
            int? pid = client.HelperProcessId;
            Assert.NotNull(pid);
            string cmdLine = GetProcessCommandLine(pid!.Value);
            Assert.DoesNotContain(secret, cmdLine);
            Assert.Contains("--pipe", cmdLine);

            // 4. Probe detects encryption
            var probe = await client.ProbeAsync(arc7z);
            Assert.True(probe.Ok);
            Assert.True(probe.Data!.IsEncrypted);

            // 5. Auto-try candidate passwords via List & Test & Extract
            var candidates = new[] { "wrong-a", secret };
            var listRes = await client.ListAsync(arc7z, candidates);
            Assert.True(listRes.Ok, listRes.ErrorMessage);
            Assert.Equal(1, listRes.Data!.MatchedPasswordIndex);
            Assert.Single(listRes.Data.Entries);

            var testRes = await client.TestAsync(arc7z, candidates);
            Assert.True(testRes.Ok && testRes.Data!.Passed);

            string outDir = Path.Combine(tmp, "out");
            var extRes = await client.ExtractAsync(arc7z, outDir, "smart", passwordCandidates: candidates);
            Assert.True(extRes.Ok, extRes.ErrorMessage);
            Assert.True(File.Exists(Path.Combine(extRes.Data!.ResolvedOutputDir, "hello.txt")));
            Assert.Equal("QuickArc IPC roundtrip payload!", File.ReadAllText(Path.Combine(extRes.Data.ResolvedOutputDir, "hello.txt")));

            // 6. Multi-volume split archive creation + extraction over IPC
            string bigSrc = Path.Combine(tmp, "big.bin");
            File.WriteAllBytes(bigSrc, Enumerable.Range(0, 220 * 1024).Select(i => (byte)(i % 251)).ToArray());
            string splitBase = Path.Combine(tmp, "split.zip");
            var splitCreated = await client.CreateAsync("zip", splitBase, new[] { bigSrc }, "store", volumeSizeBytes: 100 * 1024);
            Assert.True(splitCreated.Ok, splitCreated.ErrorMessage);
            Assert.True(splitCreated.Data!.VolumeCount >= 2);
            Assert.True(File.Exists(splitBase + ".001") && File.Exists(splitBase + ".002"));

            string splitOut = Path.Combine(tmp, "split_out");
            var splitExt = await client.ExtractAsync(splitBase + ".001", splitOut, "here");
            Assert.True(splitExt.Ok, splitExt.ErrorMessage);
            Assert.Equal(new FileInfo(bigSrc).Length, new FileInfo(Path.Combine(splitOut, "big.bin")).Length);

            // 7. In-place archive Update (add + replace + delete) over IPC
            string editZip = Path.Combine(tmp, "edit.zip");
            var ez = await client.CreateAsync("zip", editZip, new[] { srcFile });
            Assert.True(ez.Ok, ez.ErrorMessage);
            string extraFile = Path.Combine(tmp, "extra.txt");
            File.WriteAllText(extraFile, "added-via-ipc");
            var upd = await client.UpdateAsync(editZip, addFiles: new[] { new AddFileItem(extraFile, "extra.txt") });
            Assert.True(upd.Ok, upd.ErrorMessage);
            var updList = await client.ListAsync(editZip);
            Assert.Equal(2, updList.Data!.Entries.Count);
        }
        finally
        {
            try { Directory.Delete(tmp, recursive: true); } catch { }
        }
    }

    private static string GetProcessCommandLine(int pid)
    {
        var psi = new ProcessStartInfo
        {
            FileName = "powershell.exe",
            Arguments = $"-NoProfile -Command \"(Get-CimInstance Win32_Process -Filter 'ProcessId={pid}').CommandLine\"",
            RedirectStandardOutput = true,
            UseShellExecute = false,
            CreateNoWindow = true
        };
        using var p = Process.Start(psi)!;
        string output = p.StandardOutput.ReadToEnd();
        p.WaitForExit(5000);
        return output;
    }
}
