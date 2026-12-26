using System.Buffers.Binary;
using System.Collections.Concurrent;
using System.Diagnostics;
using System.IO.Pipes;
using System.Security.Cryptography;
using System.Text;
using System.Text.Json;

namespace QuickArc.Core;

public sealed class ArchiveHelperClient : IAsyncDisposable
{
    private const int MaxFrameBytes = 32 * 1024 * 1024;
    private readonly string _helperExePath;
    private Process? _process;
    private NamedPipeClientStream? _pipe;
    private readonly SemaphoreSlim _writeLock = new(1, 1);
    private readonly ConcurrentDictionary<string, PendingCall> _pending = new();
    private CancellationTokenSource? _readerCts;
    private Task? _readerTask;

    public int? HelperProcessId => _process is { HasExited: false } ? _process.Id : null;

    private sealed class PendingCall
    {
        public TaskCompletionSource<JsonDocument> Tcs { get; } = new(TaskCreationOptions.RunContinuationsAsynchronously);
        public IProgress<ArchiveProgressEvent>? Progress { get; init; }
    }

    public ArchiveHelperClient(string? helperExePath = null)
    {
        _helperExePath = helperExePath ?? Path.Combine(AppContext.BaseDirectory, "ArchiveHelper.exe");
    }

    public async Task EnsureConnectedAsync(CancellationToken ct = default)
    {
        if (_pipe is { IsConnected: true } && _process is { HasExited: false }) return;
        await DisposeConnectionAsync();

        if (!File.Exists(_helperExePath))
            throw new FileNotFoundException("ArchiveHelper.exe not found.", _helperExePath);

        string randomHex = Convert.ToHexString(RandomNumberGenerator.GetBytes(16)).ToLowerInvariant();
        string pipeName = $"QuickArc.Helper.{Environment.ProcessId}.{randomHex}";
        string fullPipePath = $@"\\.\pipe\{pipeName}";

        // Strictly pass ONLY --pipe; passwords NEVER pass via CLI.
        var psi = new ProcessStartInfo
        {
            FileName = _helperExePath,
            Arguments = $"--pipe \"{fullPipePath}\"",
            UseShellExecute = false,
            CreateNoWindow = true,
            WorkingDirectory = Path.GetDirectoryName(_helperExePath) ?? AppContext.BaseDirectory
        };

        _process = Process.Start(psi) ?? throw new InvalidOperationException("Failed to start ArchiveHelper.exe");
        _pipe = new NamedPipeClientStream(".", pipeName, PipeDirection.InOut, PipeOptions.Asynchronous);
        await _pipe.ConnectAsync(5000, ct);

        _readerCts = new CancellationTokenSource();
        _readerTask = Task.Run(() => ReadLoopAsync(_readerCts.Token));
    }

    public Task<IpcResult<ProbeData>> ProbeAsync(string archivePath, CancellationToken ct = default)
        => SendAsync<ProbeData>("probe", new { archivePath }, null, ct);

    public Task<IpcResult<ListData>> ListAsync(string archivePath, IEnumerable<string>? passwordCandidates = null, CancellationToken ct = default)
        => SendAsync<ListData>("list", new { archivePath, passwordCandidates = passwordCandidates?.ToList() ?? new List<string>() }, null, ct);

    public Task<IpcResult<ExtractData>> ExtractAsync(
        string archivePath,
        string destDir,
        string mode = "smart",
        IReadOnlyList<uint>? entryIndices = null,
        string conflictPolicy = "overwrite",
        IEnumerable<string>? passwordCandidates = null,
        bool inheritMotw = true,
        bool sandboxMode = false,
        IProgress<ArchiveProgressEvent>? progress = null,
        CancellationToken ct = default)
        => SendAsync<ExtractData>("extract", new
        {
            archivePath,
            destDir,
            mode,
            entryIndices = entryIndices ?? Array.Empty<uint>(),
            conflictPolicy,
            passwordCandidates = passwordCandidates?.ToList() ?? new List<string>(),
            inheritMotw,
            sandboxMode
        }, progress, ct);

    public Task<IpcResult<CreateData>> CreateAsync(
        string format,
        string outputPath,
        IReadOnlyList<string> inputPaths,
        string level = "normal",
        string? password = null,
        bool encryptHeaders = false,
        IProgress<ArchiveProgressEvent>? progress = null,
        CancellationToken ct = default,
        ulong volumeSizeBytes = 0,
        string zipEncryption = "zipcrypto",
        bool solid = true,
        uint threadCount = 0,
        string? comment = null)
        => SendAsync<CreateData>("create", new
        {
            format,
            outputPath,
            inputPaths,
            level,
            password = password ?? "",
            encryptHeaders,
            volumeSizeBytes,
            zipEncryption,
            solid,
            threadCount,
            comment = comment ?? ""
        }, progress, ct);

    public Task<IpcResult<UpdateData>> UpdateAsync(
        string archivePath,
        IReadOnlyList<AddFileItem>? addFiles = null,
        IReadOnlyList<uint>? deleteIndices = null,
        IReadOnlyList<ReplaceEntryItem>? replaceEntries = null,
        IEnumerable<string>? passwordCandidates = null,
        string level = "normal",
        IProgress<ArchiveProgressEvent>? progress = null,
        CancellationToken ct = default)
        => SendAsync<UpdateData>("update", new
        {
            archivePath,
            addFiles = addFiles ?? Array.Empty<AddFileItem>(),
            deleteIndices = deleteIndices ?? Array.Empty<uint>(),
            replaceEntries = replaceEntries ?? Array.Empty<ReplaceEntryItem>(),
            passwordCandidates = passwordCandidates?.ToList() ?? new List<string>(),
            level
        }, progress, ct);

    public Task<IpcResult<TestData>> TestAsync(
        string archivePath,
        IEnumerable<string>? passwordCandidates = null,
        IProgress<ArchiveProgressEvent>? progress = null,
        CancellationToken ct = default)
        => SendAsync<TestData>("test", new
        {
            archivePath,
            passwordCandidates = passwordCandidates?.ToList() ?? new List<string>()
        }, progress, ct);

    public Task<IpcResult<SetCommentData>> SetCommentAsync(
        string archivePath,
        string comment,
        CancellationToken ct = default)
        => SendAsync<SetCommentData>("set_comment", new
        {
            archivePath,
            comment
        }, null, ct);

    public Task<IpcResult<RepairZipData>> RepairZipAsync(
        string archivePath,
        string outputPath,
        IProgress<ArchiveProgressEvent>? progress = null,
        CancellationToken ct = default)
        => SendAsync<RepairZipData>("repair_zip", new
        {
            sourcePath = archivePath,
            outputPath
        }, progress, ct);

    public Task<IpcResult<CreateSfxData>> CreateSfxAsync(
        string sourceZipPath,
        string outputExePath,
        string? sfxStubPath = null,
        string? title = null,
        string? defaultExtractDir = null,
        string? welcomeMessage = null,
        bool overwriteByDefault = true,
        bool openFolderAfterExtract = true,
        CancellationToken ct = default)
        => SendAsync<CreateSfxData>("create_sfx", new
        {
            sourceZipPath,
            outputExePath,
            sfxStubPath = sfxStubPath ?? "",
            title = title ?? "",
            defaultExtractDir = defaultExtractDir ?? ".",
            welcomeMessage = welcomeMessage ?? "",
            overwriteByDefault,
            openFolderAfterExtract
        }, null, ct);

    private async Task<IpcResult<T>> SendAsync<T>(
        string method,
        object parameters,
        IProgress<ArchiveProgressEvent>? progress,
        CancellationToken ct)
    {
        await EnsureConnectedAsync(ct);

        string requestId = Guid.NewGuid().ToString("N");
        var pending = new PendingCall { Progress = progress };
        _pending[requestId] = pending;

        using var reg = ct.Register(() =>
        {
            _ = SendCancelFireAndForgetAsync(requestId);
        });

        try
        {
            var req = new IpcRequest(1, requestId, method, parameters);
            byte[] payload = JsonSerializer.SerializeToUtf8Bytes(req);
            await WriteFrameAsync(payload, ct);

            using JsonDocument doc = await pending.Tcs.Task;
            var root = doc.RootElement;
            bool ok = root.TryGetProperty("ok", out var okEl) && okEl.GetBoolean();
            string code = root.TryGetProperty("code", out var cEl) ? cEl.GetString() ?? "OK" : "OK";
            string err = root.TryGetProperty("errorMessage", out var eEl) ? eEl.GetString() ?? "" : "";
            T? data = default;
            if (ok && root.TryGetProperty("data", out var dEl))
            {
                data = dEl.Deserialize<T>();
            }
            return new IpcResult<T> { Ok = ok, Code = code, ErrorMessage = err, Data = data };
        }
        finally
        {
            _pending.TryRemove(requestId, out _);
        }
    }

    private async Task SendCancelFireAndForgetAsync(string targetRequestId)
    {
        try
        {
            if (_pipe is { IsConnected: true })
            {
                var req = new IpcRequest(1, Guid.NewGuid().ToString("N"), "cancel", new { targetRequestId });
                byte[] payload = JsonSerializer.SerializeToUtf8Bytes(req);
                await WriteFrameAsync(payload, CancellationToken.None);
            }
        }
        catch
        {
            // Ignore errors during cancellation.
        }
    }

    private async Task WriteFrameAsync(byte[] payload, CancellationToken ct)
    {
        if (payload.Length == 0 || payload.Length > MaxFrameBytes)
            throw new InvalidOperationException($"Invalid frame size: {payload.Length}");

        await _writeLock.WaitAsync(ct);
        try
        {
            if (_pipe is null || !_pipe.IsConnected)
                throw new IOException("Pipe is not connected.");
            byte[] header = new byte[4];
            BinaryPrimitives.WriteUInt32LittleEndian(header, (uint)payload.Length);
            await _pipe.WriteAsync(header, ct);
            await _pipe.WriteAsync(payload, ct);
            await _pipe.FlushAsync(ct);
        }
        finally
        {
            _writeLock.Release();
        }
    }

    private async Task ReadLoopAsync(CancellationToken ct)
    {
        byte[] header = new byte[4];
        try
        {
            while (!ct.IsCancellationRequested && _pipe is { IsConnected: true })
            {
                if (!await ReadExactAsync(_pipe, header, ct)) break;
                uint len = BinaryPrimitives.ReadUInt32LittleEndian(header);
                if (len == 0 || len > MaxFrameBytes) break;

                byte[] body = new byte[len];
                if (!await ReadExactAsync(_pipe, body, ct)) break;

                var doc = JsonDocument.Parse(body);
                var root = doc.RootElement;
                string reqId = root.TryGetProperty("requestId", out var idEl) ? idEl.GetString() ?? "" : "";

                if (root.TryGetProperty("event", out var evEl) && evEl.GetString() == "progress")
                {
                    if (_pending.TryGetValue(reqId, out var call) && call.Progress is not null &&
                        root.TryGetProperty("data", out var dataEl))
                    {
                        var evt = dataEl.Deserialize<ArchiveProgressEvent>();
                        if (evt is not null) call.Progress.Report(evt);
                    }
                    doc.Dispose();
                    continue;
                }

                if (_pending.TryGetValue(reqId, out var target))
                {
                    target.Tcs.TrySetResult(doc);
                }
                else
                {
                    doc.Dispose();
                }
            }
        }
        catch
        {
            // Pipe closed or helper exited.
        }
        finally
        {
            foreach (var kv in _pending)
            {
                kv.Value.Tcs.TrySetException(new IOException("ArchiveHelper disconnected unexpectedly."));
            }
            _pending.Clear();
        }
    }

    private static async Task<bool> ReadExactAsync(Stream stream, byte[] buffer, CancellationToken ct)
    {
        int offset = 0;
        while (offset < buffer.Length)
        {
            int n = await stream.ReadAsync(buffer.AsMemory(offset, buffer.Length - offset), ct);
            if (n == 0) return false;
            offset += n;
        }
        return true;
    }

    private async Task DisposeConnectionAsync()
    {
        if (_readerCts is not null)
        {
            _readerCts.Cancel();
            _readerCts.Dispose();
            _readerCts = null;
        }
        if (_pipe is not null)
        {
            await _pipe.DisposeAsync();
            _pipe = null;
        }
        if (_readerTask is not null)
        {
            try { await _readerTask; } catch { }
            _readerTask = null;
        }
        if (_process is not null)
        {
            try
            {
                if (!_process.HasExited)
                {
                    if (!_process.WaitForExit(1500)) _process.Kill(entireProcessTree: true);
                }
            }
            catch { }
            _process.Dispose();
            _process = null;
        }
    }

    public async ValueTask DisposeAsync()
    {
        await DisposeConnectionAsync();
        _writeLock.Dispose();
    }
}
