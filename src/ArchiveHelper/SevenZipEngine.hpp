#pragma once

#include "IArchiveEngine.hpp"
#include "SevenZipAbi.hpp"
#include "UnRarFallback.hpp"

#include <windows.h>
#include <string>
#include <vector>

namespace quickarc {

struct FormatDescriptor {
    std::string name;
    GUID classId{};
    std::vector<std::wstring> extensions;
    bool canUpdate = false;
};

class SevenZipEngine final : public IArchiveEngine {
public:
    explicit SevenZipEngine(const std::wstring& dllPath = L"");
    ~SevenZipEngine() override;

    SevenZipEngine(const SevenZipEngine&) = delete;
    SevenZipEngine& operator=(const SevenZipEngine&) = delete;

    bool IsLoaded() const noexcept { return module_ != nullptr; }
    std::string LoadError() const { return loadError_; }
    const std::vector<FormatDescriptor>& Formats() const noexcept { return formats_; }

    ProbeResult Probe(const std::wstring& archivePath) override;
    ListResult List(const std::wstring& archivePath, const std::vector<SecureStringBuffer>& passwords) override;
    ExtractResult Extract(const ExtractRequest& req, ProgressCallback progress, std::atomic_bool& cancelFlag) override;
    CreateResult Create(const CreateRequest& req, ProgressCallback progress, std::atomic_bool& cancelFlag) override;
    UpdateResult Update(const UpdateRequest& req, ProgressCallback progress, std::atomic_bool& cancelFlag) override;
    TestResult Test(const std::wstring& archivePath, const std::vector<SecureStringBuffer>& passwords, ProgressCallback progress, std::atomic_bool& cancelFlag) override;
    SetCommentResult SetComment(const std::wstring& archivePath, const std::wstring& comment) override;
    RepairZipResult RepairZip(const RepairZipRequest& req, ProgressCallback progress, std::atomic_bool& cancelFlag) override;
    SfxCreateResult CreateSfx(const SfxCreateRequest& req) override;

private:
    bool LoadDll(const std::wstring& dllPath);
    const FormatDescriptor* FindFormatByExtension(const std::wstring& filePath) const;
    const FormatDescriptor* FindFormatByName(const std::string& formatName) const;
    std::vector<const FormatDescriptor*> GetCandidateFormats(const std::wstring& filePath) const;

    CreateResult CreateSingleStage(
        const FormatDescriptor& fmt,
        const std::wstring& outputPath,
        const std::vector<std::wstring>& inputPaths,
        const std::string& level,
        const SecureStringBuffer& password,
        bool encryptHeaders,
        const std::string& zipEncryption,
        bool solid,
        uint32_t threadCount,
        uint64_t volumeSizeBytes,
        ProgressCallback progress,
        std::atomic_bool& cancelFlag);

    CreateResult CreateTarCompoundStreaming(
        const FormatDescriptor& tarFmt,
        const FormatDescriptor& compFmt,
        const std::wstring& outputPath,
        const std::vector<std::wstring>& inputPaths,
        const std::string& level,
        uint32_t threadCount,
        uint64_t volumeSizeBytes,
        ProgressCallback progress,
        std::atomic_bool& cancelFlag);

    ExtractResult ExtractInternal(
        const ExtractRequest& req,
        const std::wstring& outerArchiveForMotw,
        const std::wstring& suggestedFolderOverride,
        bool allowCompoundUnwrap,
        ProgressCallback progress,
        std::atomic_bool& cancelFlag);

    HMODULE module_ = nullptr;
    szabi::FnCreateObject createObject_ = nullptr;
    szabi::FnGetNumberOfFormats getNumberOfFormats_ = nullptr;
    szabi::FnGetHandlerProperty2 getHandlerProperty2_ = nullptr;
    std::vector<FormatDescriptor> formats_;
    std::string loadError_;
    UnRarFallback unRarFallback_;
};

} // namespace quickarc
