#pragma once

#include "PathSanitizer.hpp"
#include "SecureBuffer.hpp"

#include <atomic>
#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <vector>

namespace quickarc {

struct ProgressInfo {
    uint64_t completedBytes = 0;
    uint64_t totalBytes = 0;
    int percent = 0;
    std::wstring currentFile;
};

using ProgressCallback = std::function<void(const ProgressInfo&)>;

struct ProbeResult {
    bool ok = false;
    std::string code = "OK";
    std::string errorMessage;
    std::string format;
    bool isEncrypted = false;
    bool isMultiVolume = false;
    bool isSolid = false;
    uint32_t entryCount = 0;
    uint64_t totalUncompressedBytes = 0;
    std::string smartLayout = "empty"; // single_root_dir | single_root_file | multi_root | empty
    std::wstring suggestedFolderName;
    std::string readOnlyReason; // non-empty for rar / iso / multivolume
    std::wstring comment;
};

struct ArchiveEntry {
    uint32_t entryIndex = 0;
    std::wstring path;
    uint64_t size = 0;
    uint64_t packedSize = 0;
    uint32_t crc32 = 0;
    std::string mtimeUtc;
    bool isDir = false;
    bool isEncrypted = false;
    bool isSymlink = false;
    std::string safetyFlag = "OK"; // OK | ERR_PATH_TRAVERSAL | ERR_SYMLINK_BLOCKED
};

struct ListResult {
    bool ok = false;
    std::string code = "OK";
    std::string errorMessage;
    std::vector<ArchiveEntry> entries;
    std::vector<CaseCollision> caseCollisions;
    std::optional<int> matchedPasswordIndex;
};

struct ExtractRequest {
    std::wstring archivePath;
    std::wstring destDir;
    std::string mode = "smart"; // smart | here | to_folder | selected
    std::vector<uint32_t> entryIndices;
    std::string conflictPolicy = "overwrite"; // overwrite | skip | rename
    std::vector<SecureStringBuffer> passwords;
    bool inheritMotw = true;
    bool sandboxMode = false;
};

struct ExtractResult {
    bool ok = false;
    std::string code = "OK";
    std::string errorMessage;
    uint32_t extractedCount = 0;
    std::wstring resolvedOutputDir;
    std::optional<int> matchedPasswordIndex;
    bool motwApplied = false;
};

struct CreateRequest {
    std::string format = "zip"; // zip | 7z | zst | tar | tar.gz | tar.zst | tar.xz | tar.bz2 | xz | wim
    std::wstring outputPath;
    std::vector<std::wstring> inputPaths;
    std::string level = "normal"; // store | fast | normal | ultra
    SecureStringBuffer password;
    bool encryptHeaders = false;
    std::string zipEncryption = "zipcrypto"; // zipcrypto | aes256
    bool solid = true;
    uint32_t threadCount = 0; // 0 = auto hardware threads
    uint64_t volumeSizeBytes = 0;
    std::wstring comment;
};

struct CreateResult {
    bool ok = false;
    std::string code = "OK";
    std::string errorMessage;
    std::wstring outputPath;
    uint64_t archiveBytes = 0;
    uint32_t entryCount = 0;
    uint32_t volumeCount = 1;
};

struct AddFileSpec {
    std::wstring diskPath;
    std::wstring archiveRelPath;
};

struct ReplaceEntrySpec {
    uint32_t entryIndex = 0;
    std::wstring diskPath;
};

struct UpdateRequest {
    std::wstring archivePath;
    std::vector<AddFileSpec> addFiles;
    std::vector<uint32_t> deleteIndices;
    std::vector<ReplaceEntrySpec> replaceEntries;
    std::vector<SecureStringBuffer> passwords;
    std::string level = "normal";
};

struct UpdateResult {
    bool ok = false;
    std::string code = "OK";
    std::string errorMessage;
    uint32_t entryCount = 0;
    uint64_t archiveBytes = 0;
};

struct TestResult {
    bool ok = false;
    std::string code = "OK";
    std::string errorMessage;
    uint32_t testedCount = 0;
    bool passed = false;
    std::optional<int> matchedPasswordIndex;
};

struct SetCommentResult {
    bool ok = false;
    std::string code = "OK";
    std::string errorMessage;
    uint32_t commentBytes = 0;
};

struct RepairZipRequest {
    std::wstring sourcePath;
    std::wstring outputPath;
};

struct RepairZipResult {
    bool ok = false;
    std::string code = "OK";
    std::string errorMessage;
    std::wstring outputPath;
    uint32_t recoveredCount = 0;
    uint32_t skippedCount = 0;
    uint64_t archiveBytes = 0;
    std::string summary;
    std::vector<std::wstring> recoveredFiles;
};

struct SfxCreateRequest {
    std::wstring sourceZipPath;
    std::wstring outputExePath;
    std::wstring sfxStubPath;
    std::wstring title;
    std::wstring defaultExtractDir;
    std::wstring welcomeMessage;
    bool overwriteByDefault = true;
    bool openFolderAfterExtract = true;
};

struct SfxCreateResult {
    bool ok = false;
    std::string code = "OK";
    std::string errorMessage;
    std::wstring outputPath;
    uint64_t exeBytes = 0;
    uint32_t entryCount = 0;
};

// Abstract archive engine interface (v1: SevenZipEngine; reserved slot: UnRAR.dll fallback).
class IArchiveEngine {
public:
    virtual ~IArchiveEngine() = default;

    virtual ProbeResult Probe(const std::wstring& archivePath) = 0;
    virtual ListResult List(const std::wstring& archivePath, const std::vector<SecureStringBuffer>& passwords) = 0;
    virtual ExtractResult Extract(const ExtractRequest& req, ProgressCallback progress, std::atomic_bool& cancelFlag) = 0;
    virtual CreateResult Create(const CreateRequest& req, ProgressCallback progress, std::atomic_bool& cancelFlag) = 0;
    virtual UpdateResult Update(const UpdateRequest& req, ProgressCallback progress, std::atomic_bool& cancelFlag) = 0;
    virtual TestResult Test(const std::wstring& archivePath, const std::vector<SecureStringBuffer>& passwords, ProgressCallback progress, std::atomic_bool& cancelFlag) = 0;
    virtual SetCommentResult SetComment(const std::wstring& archivePath, const std::wstring& comment) = 0;
    virtual RepairZipResult RepairZip(const RepairZipRequest& req, ProgressCallback progress, std::atomic_bool& cancelFlag) = 0;
    virtual SfxCreateResult CreateSfx(const SfxCreateRequest& req) = 0;
};

} // namespace quickarc
