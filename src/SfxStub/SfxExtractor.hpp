#pragma once

#include <atomic>
#include <cstdint>
#include <functional>
#include <string>

namespace quickarc::sfx {

struct SfxConfig {
    std::wstring title = L"QuickArc 自解压程序";
    std::wstring defaultExtractDir = L".";
    std::wstring welcomeMessage;
    bool overwriteByDefault = true;
    bool openFolderAfterExtract = true;
    uint32_t entryCount = 0;
    uint64_t totalUncompressedBytes = 0;
};

struct SfxProgress {
    uint32_t completedEntries = 0;
    uint32_t totalEntries = 0;
    uint64_t completedBytes = 0;
    uint64_t totalBytes = 0;
    int percent = 0;
    std::wstring currentFile;
};

struct SfxExtractResult {
    bool ok = false;
    uint32_t extractedFiles = 0;
    uint32_t skippedFiles = 0;
    std::wstring errorMessage;
};

using SfxProgressCallback = std::function<void(const SfxProgress&)>;

// Reads embedded QASFX01 config block and/or ZIP EOCD metadata from an SFX executable.
bool LoadSfxConfig(const std::wstring& exePath, SfxConfig& outConfig, std::wstring& outError);

// Resolves default extraction directory relative to the SFX executable directory.
std::wstring ResolveDefaultDestination(const std::wstring& exePath, const SfxConfig& cfg);

// Extracts the ZIP payload appended to exePath into destDir using Store/Deflate + CRC32 + PathSanitizer.
SfxExtractResult ExtractSfxArchive(
    const std::wstring& exePath,
    const std::wstring& destDir,
    bool overwrite,
    SfxProgressCallback progress,
    std::atomic_bool& cancelFlag);

} // namespace quickarc::sfx
