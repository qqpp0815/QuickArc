using System.Text.Json.Serialization;

namespace QuickArc.Core;

public sealed record IpcRequest(
    [property: JsonPropertyName("protocolVersion")] int ProtocolVersion,
    [property: JsonPropertyName("requestId")] string RequestId,
    [property: JsonPropertyName("method")] string Method,
    [property: JsonPropertyName("params")] object Params);

public sealed class ArchiveProgressEvent
{
    [JsonPropertyName("completedBytes")] public ulong CompletedBytes { get; set; }
    [JsonPropertyName("totalBytes")] public ulong TotalBytes { get; set; }
    [JsonPropertyName("percent")] public int Percent { get; set; }
    [JsonPropertyName("currentFile")] public string CurrentFile { get; set; } = "";
}

public sealed class ProbeData
{
    [JsonPropertyName("format")] public string Format { get; set; } = "";
    [JsonPropertyName("isEncrypted")] public bool IsEncrypted { get; set; }
    [JsonPropertyName("isMultiVolume")] public bool IsMultiVolume { get; set; }
    [JsonPropertyName("isSolid")] public bool IsSolid { get; set; }
    [JsonPropertyName("entryCount")] public uint EntryCount { get; set; }
    [JsonPropertyName("totalUncompressedBytes")] public ulong TotalUncompressedBytes { get; set; }
    [JsonPropertyName("smartLayout")] public string SmartLayout { get; set; } = "empty";
    [JsonPropertyName("suggestedFolderName")] public string SuggestedFolderName { get; set; } = "";
    [JsonPropertyName("readOnlyReason")] public string ReadOnlyReason { get; set; } = "";
    [JsonPropertyName("comment")] public string Comment { get; set; } = "";

    public bool IsReadOnly => !string.IsNullOrEmpty(ReadOnlyReason);
}

public sealed class ArchiveEntryItem
{
    [JsonPropertyName("entryIndex")] public uint EntryIndex { get; set; }
    [JsonPropertyName("path")] public string Path { get; set; } = "";
    [JsonPropertyName("size")] public ulong Size { get; set; }
    [JsonPropertyName("packedSize")] public ulong PackedSize { get; set; }
    [JsonPropertyName("crc32")] public uint Crc32 { get; set; }
    [JsonPropertyName("mtimeUtc")] public string MtimeUtc { get; set; } = "";
    [JsonPropertyName("isDir")] public bool IsDir { get; set; }
    [JsonPropertyName("isEncrypted")] public bool IsEncrypted { get; set; }
    [JsonPropertyName("isSymlink")] public bool IsSymlink { get; set; }
    [JsonPropertyName("safetyFlag")] public string SafetyFlag { get; set; } = "OK";
}

public sealed class CaseCollisionInfo
{
    [JsonPropertyName("directory")] public string Directory { get; set; } = "";
    [JsonPropertyName("names")] public List<string> Names { get; set; } = new();
}

public sealed class ListData
{
    [JsonPropertyName("entries")] public List<ArchiveEntryItem> Entries { get; set; } = new();
    [JsonPropertyName("caseCollisions")] public List<CaseCollisionInfo> CaseCollisions { get; set; } = new();
    [JsonPropertyName("matchedPasswordIndex")] public int? MatchedPasswordIndex { get; set; }
}

public sealed class ExtractData
{
    [JsonPropertyName("extractedCount")] public uint ExtractedCount { get; set; }
    [JsonPropertyName("resolvedOutputDir")] public string ResolvedOutputDir { get; set; } = "";
    [JsonPropertyName("matchedPasswordIndex")] public int? MatchedPasswordIndex { get; set; }
    [JsonPropertyName("motwApplied")] public bool MotwApplied { get; set; }
}

public sealed class CreateData
{
    [JsonPropertyName("outputPath")] public string OutputPath { get; set; } = "";
    [JsonPropertyName("archiveBytes")] public ulong ArchiveBytes { get; set; }
    [JsonPropertyName("entryCount")] public uint EntryCount { get; set; }
    [JsonPropertyName("volumeCount")] public uint VolumeCount { get; set; } = 1;
}

public sealed record AddFileItem(
    [property: JsonPropertyName("diskPath")] string DiskPath,
    [property: JsonPropertyName("archiveRelPath")] string ArchiveRelPath);

public sealed record ReplaceEntryItem(
    [property: JsonPropertyName("entryIndex")] uint EntryIndex,
    [property: JsonPropertyName("diskPath")] string DiskPath);

public sealed class UpdateData
{
    [JsonPropertyName("entryCount")] public uint EntryCount { get; set; }
    [JsonPropertyName("archiveBytes")] public ulong ArchiveBytes { get; set; }
}

public sealed class TestData
{
    [JsonPropertyName("testedCount")] public uint TestedCount { get; set; }
    [JsonPropertyName("passed")] public bool Passed { get; set; }
    [JsonPropertyName("matchedPasswordIndex")] public int? MatchedPasswordIndex { get; set; }
}

public sealed class SetCommentData
{
    [JsonPropertyName("commentBytes")] public uint CommentBytes { get; set; }
}

public sealed class RepairZipData
{
    [JsonPropertyName("outputPath")] public string OutputPath { get; set; } = "";
    [JsonPropertyName("recoveredCount")] public uint RecoveredCount { get; set; }
    [JsonPropertyName("skippedCount")] public uint SkippedCount { get; set; }
    [JsonPropertyName("archiveBytes")] public ulong ArchiveBytes { get; set; }
    [JsonPropertyName("summary")] public string Summary { get; set; } = "";
    [JsonPropertyName("recoveredFiles")] public List<string> RecoveredFiles { get; set; } = new();
}

public sealed class CreateSfxData
{
    [JsonPropertyName("outputPath")] public string OutputPath { get; set; } = "";
    [JsonPropertyName("exeBytes")] public ulong ExeBytes { get; set; }
    [JsonPropertyName("entryCount")] public uint EntryCount { get; set; }
}

public sealed class IpcResult<T>
{
    public bool Ok { get; init; }
    public string Code { get; init; } = "OK";
    public string ErrorMessage { get; init; } = "";
    public T? Data { get; init; }
}
