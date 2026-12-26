#include "UnRarFallback.hpp"
#include "MotwUtil.hpp"
#include "PathSanitizer.hpp"

#include <shlobj.h>
#include <algorithm>
#include <filesystem>
#include <set>

namespace fs = std::filesystem;

namespace quickarc {
namespace {

// Minimal official RARLAB UnRAR.dll C ABI (matches UnRAR 6.x / 7.x x64)
constexpr unsigned int kRarOmList = 0;
constexpr unsigned int kRarOmExtract = 1;
constexpr int kRarSkip = 0;
constexpr int kRarTest = 1;
constexpr int kRarExtract = 2;
constexpr int kErarSuccess = 0;
constexpr int kErarEndArchive = 10;
constexpr int kErarBadPassword = 24;
constexpr unsigned int kRarHeadFlagEncrypted = 0x04;
constexpr unsigned int kRarArcFlagVolume = 0x01;
constexpr unsigned int kRarArcFlagSolid = 0x08;
constexpr unsigned int kRarArcFlagLock = 0x04;
constexpr unsigned int kRarArcFlagEncHeaders = 0x80;
constexpr unsigned int kUcmNeedPasswordW = 3;

#pragma pack(push, 1)
struct RarOpenArchiveDataEx {
    char* ArcName;
    wchar_t* ArcNameW;
    unsigned int OpenMode;
    unsigned int OpenResult;
    char* CmtBuf;
    unsigned int CmtBufSize;
    unsigned int CmtSize;
    unsigned int CmtState;
    unsigned int Flags;
    void* Callback;
    LPARAM UserData;
    unsigned int OpFlags;
    wchar_t* CmtBufW;
    unsigned int Reserved[25];
};

struct RarHeaderDataEx {
    char ArcName[1024];
    wchar_t ArcNameW[1024];
    char FileName[1024];
    wchar_t FileNameW[1024];
    unsigned int Flags;
    unsigned int PackSize;
    unsigned int PackSizeHigh;
    unsigned int UnpSize;
    unsigned int UnpSizeHigh;
    unsigned int HostOS;
    unsigned int FileCRC;
    unsigned int FileTime;
    unsigned int UnpVer;
    unsigned int Method;
    unsigned int FileAttr;
    char* CmtBuf;
    unsigned int CmtBufSize;
    unsigned int CmtSize;
    unsigned int CmtState;
    unsigned int DictSize;
    unsigned int HashType;
    char Hash[32];
    unsigned int RedirType;
    wchar_t* RedirName;
    unsigned int RedirNameSize;
    unsigned int DirTarget;
    unsigned int MtimeLow;
    unsigned int MtimeHigh;
    unsigned int CtimeLow;
    unsigned int CtimeHigh;
    unsigned int AtimeLow;
    unsigned int AtimeHigh;
    unsigned int Reserved[988];
};
#pragma pack(pop)

using FnRarOpenArchiveEx = HANDLE(PASCAL*)(RarOpenArchiveDataEx*);
using FnRarCloseArchive = int(PASCAL*)(HANDLE);
using FnRarReadHeaderEx = int(PASCAL*)(HANDLE, RarHeaderDataEx*);
using FnRarProcessFileW = int(PASCAL*)(HANDLE, int, wchar_t*, wchar_t*);
using FnRarCallback = int(CALLBACK*)(UINT, LPARAM, LPARAM, LPARAM);
using FnRarSetCallback = void(PASCAL*)(HANDLE, FnRarCallback, LPARAM);

struct CallbackCtx {
    const std::wstring* password = nullptr;
    bool passwordRequested = false;
    std::atomic_bool* cancelFlag = nullptr;
};

int CALLBACK UnRarCallback(UINT msg, LPARAM userData, LPARAM p1, LPARAM p2) {
    auto* ctx = reinterpret_cast<CallbackCtx*>(userData);
    if (!ctx) return 0;
    if (ctx->cancelFlag && ctx->cancelFlag->load()) return -1;
    if (msg == kUcmNeedPasswordW) {
        ctx->passwordRequested = true;
        if (!ctx->password || ctx->password->empty() || p1 == 0 || p2 <= 0) return -1;
        size_t maxChars = static_cast<size_t>(p2);
        std::wstring pwd = *ctx->password;
        size_t copyLen = std::min(pwd.size(), maxChars - 1);
        auto* dst = reinterpret_cast<wchar_t*>(p1);
        std::memcpy(dst, pwd.data(), copyLen * sizeof(wchar_t));
        dst[copyLen] = L'\0';
        WipeString(pwd);
        return 1;
    }
    return 0;
}

std::wstring GetHelperExeDir() {
    wchar_t buf[MAX_PATH]{};
    DWORD n = GetModuleFileNameW(nullptr, buf, MAX_PATH);
    if (n == 0) return L".";
    return fs::path(std::wstring(buf, n)).parent_path().wstring();
}

std::wstring BuildCanonicalRoot(const std::wstring& dest) {
    std::wstring canon = PathSanitizer::CanonicalizeFullPath(dest);
    while (canon.size() > 3 && (canon.back() == L'\\' || canon.back() == L'/')) canon.pop_back();
    if (!canon.empty() && canon.back() != L'\\') canon.push_back(L'\\');
    return canon;
}

std::wstring StripRarStem(const std::wstring& filename) {
    std::wstring stem = fs::path(filename).stem().wstring();
    std::wstring lower = PathSanitizer::ToLowerInvariant(stem);
    size_t partPos = lower.rfind(L".part");
    if (partPos != std::wstring::npos && partPos > 0) {
        return stem.substr(0, partPos);
    }
    return stem.empty() ? filename : stem;
}

} // namespace

UnRarFallback::UnRarFallback() {
    TryLoad();
}

UnRarFallback::~UnRarFallback() {
    if (module_) {
        FreeLibrary(module_);
        module_ = nullptr;
    }
}

bool UnRarFallback::IsRarExtension(const std::wstring& path) {
    std::wstring lower = PathSanitizer::ToLowerInvariant(fs::path(path).extension().wstring());
    return lower == L".rar" || lower == L".r00";
}

bool UnRarFallback::TryLoad() {
    std::vector<fs::path> searchDirs;
    searchDirs.emplace_back(GetHelperExeDir());

    PWSTR localAppData = nullptr;
    if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_LocalAppData, 0, nullptr, &localAppData)) && localAppData) {
        searchDirs.push_back(fs::path(localAppData) / L"QuickArc" / L"plugins");
        CoTaskMemFree(localAppData);
    }
    searchDirs.push_back(fs::path(GetHelperExeDir()) / L"plugins");

    static const wchar_t* kDllNames[] = { L"UnRAR64.dll", L"UnRAR.dll" };
    for (const auto& dir : searchDirs) {
        for (const wchar_t* name : kDllNames) {
            fs::path candidate = dir / name;
            std::error_code ec;
            if (!fs::exists(candidate, ec)) continue;
            HMODULE mod = LoadLibraryW(candidate.c_str());
            if (!mod) continue;

            auto openFn = GetProcAddress(mod, "RAROpenArchiveEx");
            auto closeFn = GetProcAddress(mod, "RARCloseArchive");
            auto readFn = GetProcAddress(mod, "RARReadHeaderEx");
            auto procFn = GetProcAddress(mod, "RARProcessFileW");
            auto cbFn = GetProcAddress(mod, "RARSetCallback");
            if (openFn && closeFn && readFn && procFn && cbFn) {
                module_ = mod;
                loadedPath_ = candidate.wstring();
                fnOpenArchiveEx_ = reinterpret_cast<void*>(openFn);
                fnCloseArchive_ = reinterpret_cast<void*>(closeFn);
                fnReadHeaderEx_ = reinterpret_cast<void*>(readFn);
                fnProcessFileW_ = reinterpret_cast<void*>(procFn);
                fnSetCallback_ = reinterpret_cast<void*>(cbFn);
                return true;
            }
            FreeLibrary(mod);
        }
    }
    return false;
}

ProbeResult UnRarFallback::Probe(const std::wstring& archivePath) {
    ProbeResult res;
    if (!IsAvailable()) {
        res.code = "ERR_FORMAT_UNSUPPORTED";
        res.errorMessage = "UnRAR64.dll plugin not installed.";
        return res;
    }

    auto openFn = reinterpret_cast<FnRarOpenArchiveEx>(fnOpenArchiveEx_);
    auto closeFn = reinterpret_cast<FnRarCloseArchive>(fnCloseArchive_);
    auto readFn = reinterpret_cast<FnRarReadHeaderEx>(fnReadHeaderEx_);
    auto procFn = reinterpret_cast<FnRarProcessFileW>(fnProcessFileW_);

    wchar_t cmtBuf[4096]{};
    RarOpenArchiveDataEx data{};
    data.ArcNameW = const_cast<wchar_t*>(archivePath.c_str());
    data.OpenMode = kRarOmList;
    data.CmtBufW = cmtBuf;
    data.CmtBufSize = static_cast<unsigned int>(std::size(cmtBuf));
    HANDLE hArc = openFn(&data);
    if (!hArc || data.OpenResult != kErarSuccess) {
        res.code = (data.OpenResult == kErarBadPassword) ? "ERR_BAD_PASSWORD" : "ERR_FORMAT_UNSUPPORTED";
        res.errorMessage = "UnRAR64.dll failed to open archive.";
        return res;
    }
    if (data.CmtState == 1 && cmtBuf[0] != L'\0') {
        res.comment = cmtBuf;
    }

    bool multiVol = (data.Flags & kRarArcFlagVolume) != 0;
    bool solid = (data.Flags & kRarArcFlagSolid) != 0;
    bool encHeaders = (data.Flags & kRarArcFlagEncHeaders) != 0;

    uint32_t count = 0;
    uint64_t totalSize = 0;
    bool anyEnc = encHeaders;
    RarHeaderDataEx hdr{};
    while (readFn(hArc, &hdr) == kErarSuccess) {
        count++;
        totalSize += (static_cast<uint64_t>(hdr.UnpSizeHigh) << 32) | hdr.UnpSize;
        if (hdr.Flags & kRarHeadFlagEncrypted) anyEnc = true;
        procFn(hArc, kRarSkip, nullptr, nullptr);
    }
    closeFn(hArc);

    res.ok = true;
    res.code = "OK";
    res.format = "rar (UnRAR.dll)";
    res.isEncrypted = anyEnc;
    res.isMultiVolume = multiVol;
    res.isSolid = solid;
    res.entryCount = count;
    res.totalUncompressedBytes = totalSize;
    res.smartLayout = "multi_root";
    res.suggestedFolderName = PathSanitizer::MakeSafeFolderName(StripRarStem(fs::path(archivePath).filename().wstring()));
    res.readOnlyReason = "RAR archives are read-only (D1=A compliance).";
    return res;
}

ListResult UnRarFallback::List(const std::wstring& archivePath, const std::vector<SecureStringBuffer>& passwords) {
    ListResult res;
    if (!IsAvailable()) {
        res.code = "ERR_FORMAT_UNSUPPORTED";
        res.errorMessage = "UnRAR64.dll plugin not installed.";
        return res;
    }

    auto openFn = reinterpret_cast<FnRarOpenArchiveEx>(fnOpenArchiveEx_);
    auto closeFn = reinterpret_cast<FnRarCloseArchive>(fnCloseArchive_);
    auto readFn = reinterpret_cast<FnRarReadHeaderEx>(fnReadHeaderEx_);
    auto procFn = reinterpret_cast<FnRarProcessFileW>(fnProcessFileW_);
    auto setCbFn = reinterpret_cast<FnRarSetCallback>(fnSetCallback_);

    std::vector<std::optional<std::wstring>> attempts;
    attempts.push_back(std::nullopt);
    for (const auto& p : passwords) {
        if (!p.empty()) attempts.push_back(p.copy_wide());
    }

    bool sawBadPwd = false;
    for (size_t ai = 0; ai < attempts.size(); ++ai) {
        CallbackCtx ctx;
        ctx.password = attempts[ai].has_value() ? &(*attempts[ai]) : nullptr;

        RarOpenArchiveDataEx data{};
        data.ArcNameW = const_cast<wchar_t*>(archivePath.c_str());
        data.OpenMode = kRarOmList;
        data.Callback = reinterpret_cast<void*>(UnRarCallback);
        data.UserData = reinterpret_cast<LPARAM>(&ctx);
        HANDLE hArc = openFn(&data);
        if (!hArc) continue;
        setCbFn(hArc, UnRarCallback, reinterpret_cast<LPARAM>(&ctx));

        res.entries.clear();
        RarHeaderDataEx hdr{};
        uint32_t idx = 0;
        int rc = kErarSuccess;
        while ((rc = readFn(hArc, &hdr)) == kErarSuccess) {
            ArchiveEntry e;
            e.entryIndex = idx++;
            e.path = hdr.FileNameW;
            e.size = (static_cast<uint64_t>(hdr.UnpSizeHigh) << 32) | hdr.UnpSize;
            e.packedSize = (static_cast<uint64_t>(hdr.PackSizeHigh) << 32) | hdr.PackSize;
            e.crc32 = hdr.FileCRC;
            e.isDir = (hdr.FileAttr & FILE_ATTRIBUTE_DIRECTORY) != 0;
            e.isEncrypted = (hdr.Flags & kRarHeadFlagEncrypted) != 0;
            e.isSymlink = (hdr.FileAttr & FILE_ATTRIBUTE_REPARSE_POINT) != 0 || hdr.RedirType != 0;
            auto san = PathSanitizer::ValidateRelativeEntryPath(e.path);
            e.safetyFlag = e.isSymlink ? "ERR_SYMLINK_BLOCKED" : (san.ok() ? "OK" : san.code);
            res.entries.push_back(std::move(e));
            procFn(hArc, kRarSkip, nullptr, nullptr);
        }
        closeFn(hArc);

        if (rc == kErarEndArchive) {
            res.ok = true;
            res.code = "OK";
            if (ai > 0) res.matchedPasswordIndex = static_cast<int>(ai - 1);
            goto cleanup;
        }
        if (rc == kErarBadPassword || ctx.passwordRequested) sawBadPwd = true;
    }

    res.code = sawBadPwd ? "ERR_BAD_PASSWORD" : "ERR_ARCHIVE_CORRUPT";
    res.errorMessage = sawBadPwd ? "Password required or incorrect." : "UnRAR64.dll failed to list archive.";

cleanup:
    for (auto& a : attempts) {
        if (a.has_value()) WipeString(*a);
    }
    return res;
}

ExtractResult UnRarFallback::Extract(const ExtractRequest& req, ProgressCallback progress, std::atomic_bool& cancelFlag) {
    ExtractResult res;
    if (!IsAvailable()) {
        res.code = "ERR_FORMAT_UNSUPPORTED";
        res.errorMessage = "UnRAR64.dll plugin not installed.";
        return res;
    }

    auto openFn = reinterpret_cast<FnRarOpenArchiveEx>(fnOpenArchiveEx_);
    auto closeFn = reinterpret_cast<FnRarCloseArchive>(fnCloseArchive_);
    auto readFn = reinterpret_cast<FnRarReadHeaderEx>(fnReadHeaderEx_);
    auto procFn = reinterpret_cast<FnRarProcessFileW>(fnProcessFileW_);
    auto setCbFn = reinterpret_cast<FnRarSetCallback>(fnSetCallback_);

    std::wstring resolvedDest = req.destDir;
    if (req.mode == "to_folder" || req.mode == "smart") {
        std::wstring folder = PathSanitizer::MakeSafeFolderName(StripRarStem(fs::path(req.archivePath).filename().wstring()));
        resolvedDest = (fs::path(req.destDir) / folder).wstring();
    }
    std::error_code ec;
    fs::create_directories(resolvedDest, ec);
    std::wstring canonRoot = BuildCanonicalRoot(resolvedDest);
    std::string cachedMotw = (req.inheritMotw && !req.sandboxMode) ? MotwUtil::ReadMotw(req.archivePath) : "";

    std::vector<std::optional<std::wstring>> attempts;
    attempts.push_back(std::nullopt);
    for (const auto& p : req.passwords) {
        if (!p.empty()) attempts.push_back(p.copy_wide());
    }

    bool sawBadPwd = false;
    for (size_t ai = 0; ai < attempts.size(); ++ai) {
        if (cancelFlag.load()) { res.code = "ERR_CANCELLED"; res.errorMessage = "Cancelled."; break; }
        CallbackCtx ctx;
        ctx.password = attempts[ai].has_value() ? &(*attempts[ai]) : nullptr;
        ctx.cancelFlag = &cancelFlag;

        RarOpenArchiveDataEx data{};
        data.ArcNameW = const_cast<wchar_t*>(req.archivePath.c_str());
        data.OpenMode = kRarOmExtract;
        data.Callback = reinterpret_cast<void*>(UnRarCallback);
        data.UserData = reinterpret_cast<LPARAM>(&ctx);
        HANDLE hArc = openFn(&data);
        if (!hArc) continue;
        setCbFn(hArc, UnRarCallback, reinterpret_cast<LPARAM>(&ctx));

        uint32_t extracted = 0;
        RarHeaderDataEx hdr{};
        int rc = kErarSuccess;
        while ((rc = readFn(hArc, &hdr)) == kErarSuccess) {
            if (cancelFlag.load()) { closeFn(hArc); res.code = "ERR_CANCELLED"; goto cleanup; }
            std::wstring relPath = hdr.FileNameW;
            if ((hdr.FileAttr & FILE_ATTRIBUTE_REPARSE_POINT) != 0 || hdr.RedirType != 0) {
                closeFn(hArc);
                res.code = "ERR_SYMLINK_BLOCKED";
                res.errorMessage = "Blocked symlink/redirect entry in RAR.";
                goto cleanup;
            }
            auto san = PathSanitizer::ResolveInsideCanonicalDestination(canonRoot, relPath);
            if (!san.ok()) {
                closeFn(hArc);
                res.code = san.code;
                res.errorMessage = "Blocked unsafe path in RAR.";
                goto cleanup;
            }
            if ((hdr.FileAttr & FILE_ATTRIBUTE_DIRECTORY) != 0) {
                fs::create_directories(san.resolvedFullPath, ec);
                procFn(hArc, kRarSkip, nullptr, nullptr);
                continue;
            }
            fs::create_directories(fs::path(san.resolvedFullPath).parent_path(), ec);
            int pRc = procFn(hArc, kRarExtract, nullptr, const_cast<wchar_t*>(san.resolvedFullPath.c_str()));
            if (pRc != kErarSuccess) {
                rc = pRc;
                break;
            }
            if (req.sandboxMode) MotwUtil::WriteSandboxMotw(san.resolvedFullPath);
            else if (!cachedMotw.empty()) MotwUtil::WriteRawMotw(san.resolvedFullPath, cachedMotw);
            extracted++;
            if (progress) progress({ extracted, 0, 0, relPath });
        }
        closeFn(hArc);

        if (rc == kErarEndArchive) {
            res.ok = true;
            res.code = "OK";
            res.extractedCount = extracted;
            res.resolvedOutputDir = resolvedDest;
            res.motwApplied = req.sandboxMode || !cachedMotw.empty();
            if (ai > 0) res.matchedPasswordIndex = static_cast<int>(ai - 1);
            goto cleanup;
        }
        if (rc == kErarBadPassword || ctx.passwordRequested) sawBadPwd = true;
    }

    if (!res.ok && res.code == "OK") {
        res.code = sawBadPwd ? "ERR_BAD_PASSWORD" : "ERR_ARCHIVE_CORRUPT";
        res.errorMessage = sawBadPwd ? "Password required or incorrect." : "UnRAR64.dll extraction failed.";
    }

cleanup:
    for (auto& a : attempts) {
        if (a.has_value()) WipeString(*a);
    }
    return res;
}

TestResult UnRarFallback::Test(
    const std::wstring& archivePath,
    const std::vector<SecureStringBuffer>& passwords,
    ProgressCallback,
    std::atomic_bool& cancelFlag) {
    TestResult res;
    if (!IsAvailable()) {
        res.code = "ERR_FORMAT_UNSUPPORTED";
        res.errorMessage = "UnRAR64.dll plugin not installed.";
        return res;
    }

    auto openFn = reinterpret_cast<FnRarOpenArchiveEx>(fnOpenArchiveEx_);
    auto closeFn = reinterpret_cast<FnRarCloseArchive>(fnCloseArchive_);
    auto readFn = reinterpret_cast<FnRarReadHeaderEx>(fnReadHeaderEx_);
    auto procFn = reinterpret_cast<FnRarProcessFileW>(fnProcessFileW_);
    auto setCbFn = reinterpret_cast<FnRarSetCallback>(fnSetCallback_);

    std::vector<std::optional<std::wstring>> attempts;
    attempts.push_back(std::nullopt);
    for (const auto& p : passwords) {
        if (!p.empty()) attempts.push_back(p.copy_wide());
    }

    bool sawBadPwd = false;
    for (size_t ai = 0; ai < attempts.size(); ++ai) {
        CallbackCtx ctx;
        ctx.password = attempts[ai].has_value() ? &(*attempts[ai]) : nullptr;
        ctx.cancelFlag = &cancelFlag;

        RarOpenArchiveDataEx data{};
        data.ArcNameW = const_cast<wchar_t*>(archivePath.c_str());
        data.OpenMode = kRarOmExtract;
        data.Callback = reinterpret_cast<void*>(UnRarCallback);
        data.UserData = reinterpret_cast<LPARAM>(&ctx);
        HANDLE hArc = openFn(&data);
        if (!hArc) continue;
        setCbFn(hArc, UnRarCallback, reinterpret_cast<LPARAM>(&ctx));

        uint32_t tested = 0;
        RarHeaderDataEx hdr{};
        int rc = kErarSuccess;
        while ((rc = readFn(hArc, &hdr)) == kErarSuccess) {
            if (cancelFlag.load()) { closeFn(hArc); res.code = "ERR_CANCELLED"; goto cleanup; }
            int pRc = procFn(hArc, kRarTest, nullptr, nullptr);
            if (pRc != kErarSuccess) { rc = pRc; break; }
            tested++;
        }
        closeFn(hArc);

        if (rc == kErarEndArchive) {
            res.ok = true;
            res.code = "OK";
            res.testedCount = tested;
            res.passed = true;
            if (ai > 0) res.matchedPasswordIndex = static_cast<int>(ai - 1);
            goto cleanup;
        }
        if (rc == kErarBadPassword || ctx.passwordRequested) sawBadPwd = true;
    }

    res.code = sawBadPwd ? "ERR_BAD_PASSWORD" : "ERR_ARCHIVE_CORRUPT";
    res.errorMessage = sawBadPwd ? "Password required or incorrect." : "UnRAR64.dll test failed.";

cleanup:
    for (auto& a : attempts) {
        if (a.has_value()) WipeString(*a);
    }
    return res;
}

} // namespace quickarc
