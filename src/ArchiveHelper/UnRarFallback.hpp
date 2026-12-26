#pragma once

#include "IArchiveEngine.hpp"

#include <windows.h>
#include <string>
#include <vector>

namespace quickarc {

// Optional runtime fallback slot for RARLAB official UnRAR64.dll / UnRAR.dll.
// Zero compile-time dependency; auto-loaded ONLY if present on disk and 7z.dll fails on a RAR archive.
class UnRarFallback {
public:
    UnRarFallback();
    ~UnRarFallback();

    UnRarFallback(const UnRarFallback&) = delete;
    UnRarFallback& operator=(const UnRarFallback&) = delete;

    bool IsAvailable() const noexcept { return module_ != nullptr; }
    std::wstring LoadedDllPath() const { return loadedPath_; }

    ProbeResult Probe(const std::wstring& archivePath);
    ListResult List(const std::wstring& archivePath, const std::vector<SecureStringBuffer>& passwords);
    ExtractResult Extract(const ExtractRequest& req, ProgressCallback progress, std::atomic_bool& cancelFlag);
    TestResult Test(const std::wstring& archivePath, const std::vector<SecureStringBuffer>& passwords, ProgressCallback progress, std::atomic_bool& cancelFlag);

    static bool IsRarExtension(const std::wstring& path);

private:
    bool TryLoad();

    HMODULE module_ = nullptr;
    std::wstring loadedPath_;
    void* fnOpenArchiveEx_ = nullptr;
    void* fnCloseArchive_ = nullptr;
    void* fnReadHeaderEx_ = nullptr;
    void* fnProcessFileW_ = nullptr;
    void* fnSetCallback_ = nullptr;
};

} // namespace quickarc
