using System.Diagnostics;
using QuickArc.Core;
using Xunit;

namespace QuickArc.UI.Tests;

public sealed class ArchiveHelperIpcIntegrationTests
{
    private static string? FindHelperExe()
    {
        string[] candidates =
        {
            @"E:\workplace\antigravity\quickarc\dist\QuickArc\ArchiveHelper.exe",
            @"E:\workplace\antigravity\quickarc\build\native\src\ArchiveHelper\ArchiveHelper.exe",
        };
        return candidates.FirstOrDefault(File.Exists);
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
