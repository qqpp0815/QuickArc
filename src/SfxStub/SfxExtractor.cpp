#include "SfxExtractor.hpp"
#include "SfxInflate.hpp"
#include "PathSanitizer.hpp"

#include <windows.h>
#include <nlohmann/json.hpp>
#include <algorithm>
#include <cstring>
#include <filesystem>
#include <vector>

namespace fs = std::filesystem;
using json = nlohmann::json;

namespace quickarc::sfx {
namespace {

constexpr char kConfigMagic[8] = { 'Q', 'A', 'S', 'F', 'X', '0', '1', '\0' };
constexpr uint32_t kSigLfh = 0x04034B50u;
constexpr uint32_t kSigCdh = 0x02014B50u;
constexpr uint32_t kSigEocd = 0x06054B50u;
constexpr uint16_t kFlagEncrypted = 0x0001u;
constexpr uint16_t kFlagUtf8 = 0x0800u;
constexpr uint32_t kMaxConfigBytes = 65536u;
constexpr size_t kMaxInflateBytes = 512u * 1024u * 1024u; // 512 MiB per entry safety cap

template <typename T>
T ReadLE(const uint8_t* p) noexcept {
    T v{};
    std::memcpy(&v, p, sizeof(T));
    return v;
}

class ScopedHandle {
public:
    explicit ScopedHandle(HANDLE h = INVALID_HANDLE_VALUE) noexcept : h_(h) {}
    ~ScopedHandle() { if (h_ != INVALID_HANDLE_VALUE) CloseHandle(h_); }
    ScopedHandle(const ScopedHandle&) = delete;
    ScopedHandle& operator=(const ScopedHandle&) = delete;
    HANDLE get() const noexcept { return h_; }
    bool valid() const noexcept { return h_ != INVALID_HANDLE_VALUE; }
private:
    HANDLE h_ = INVALID_HANDLE_VALUE;
};

bool ReadAt(HANDLE h, uint64_t offset, void* dst, size_t len) noexcept {
    LARGE_INTEGER li{};
    li.QuadPart = static_cast<LONGLONG>(offset);
    if (!SetFilePointerEx(h, li, nullptr, FILE_BEGIN)) return false;
    auto* p = static_cast<uint8_t*>(dst);
    size_t done = 0;
    while (done < len) {
        DWORD chunk = static_cast<DWORD>(std::min<size_t>(len - done, 64u * 1024u * 1024u));
        DWORD got = 0;
        if (!ReadFile(h, p + done, chunk, &got, nullptr) || got == 0) return false;
        done += got;
    }
    return true;
}

bool GetFileSizeU64(HANDLE h, uint64_t& outSize) noexcept {
    LARGE_INTEGER sz{};
    if (!GetFileSizeEx(h, &sz) || sz.QuadPart < 0) return false;
    outSize = static_cast<uint64_t>(sz.QuadPart);
    return true;
}

std::wstring DecodeZipString(const char* bytes, size_t len, bool forceUtf8) {
    if (len == 0) return {};
    if (forceUtf8) {
        int n = MultiByteToWideChar(CP_UTF8, 0, bytes, static_cast<int>(len), nullptr, 0);
        if (n > 0) {
            std::wstring out(static_cast<size_t>(n), L'\0');
            MultiByteToWideChar(CP_UTF8, 0, bytes, static_cast<int>(len), out.data(), n);
            return out;
        }
    } else {
        int n = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, bytes, static_cast<int>(len), nullptr, 0);
        if (n > 0) {
            std::wstring out(static_cast<size_t>(n), L'\0');
            MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, bytes, static_cast<int>(len), out.data(), n);
            return out;
        }
    }
    int n = MultiByteToWideChar(CP_ACP, 0, bytes, static_cast<int>(len), nullptr, 0);
    if (n <= 0) return {};
    std::wstring out(static_cast<size_t>(n), L'\0');
    MultiByteToWideChar(CP_ACP, 0, bytes, static_cast<int>(len), out.data(), n);
    return out;
}

bool ComputePeEndOffset(HANDLE h, uint64_t fileSize, uint64_t& outPeEnd) {
    outPeEnd = 0;
    if (fileSize < sizeof(IMAGE_DOS_HEADER)) return false;

    IMAGE_DOS_HEADER dos{};
    if (!ReadAt(h, 0, &dos, sizeof(dos))) return false;
    if (dos.e_magic != IMAGE_DOS_SIGNATURE || dos.e_lfanew <= 0) return false;

    uint64_t ntOff = static_cast<uint64_t>(dos.e_lfanew);
    if (ntOff + sizeof(DWORD) + sizeof(IMAGE_FILE_HEADER) > fileSize) return false;

    DWORD ntSig = 0;
    IMAGE_FILE_HEADER fh{};
    if (!ReadAt(h, ntOff, &ntSig, sizeof(ntSig)) || ntSig != IMAGE_NT_SIGNATURE) return false;
    if (!ReadAt(h, ntOff + sizeof(DWORD), &fh, sizeof(fh))) return false;

    uint64_t secOff = ntOff + sizeof(DWORD) + sizeof(IMAGE_FILE_HEADER) + fh.SizeOfOptionalHeader;
    if (secOff + static_cast<uint64_t>(fh.NumberOfSections) * sizeof(IMAGE_SECTION_HEADER) > fileSize) {
        return false;
    }

    uint64_t maxEnd = 0;
    for (WORD i = 0; i < fh.NumberOfSections; ++i) {
        IMAGE_SECTION_HEADER sec{};
        if (!ReadAt(h, secOff + static_cast<uint64_t>(i) * sizeof(sec), &sec, sizeof(sec))) return false;
        uint64_t end = static_cast<uint64_t>(sec.PointerToRawData) + static_cast<uint64_t>(sec.SizeOfRawData);
        if (end > maxEnd) maxEnd = end;
    }
    outPeEnd = maxEnd;
    return maxEnd > 0 && maxEnd <= fileSize;
}

struct EocdInfo {
    uint64_t eocdOffset = 0;
    uint16_t entryCount = 0;
    uint32_t cdSize = 0;
    uint32_t cdOffset = 0;
    std::wstring comment;
};

bool FindEocd(HANDLE h, uint64_t fileSize, EocdInfo& out) {
    if (fileSize < 22) return false;
    uint64_t maxSearch = std::min<uint64_t>(fileSize, 65535ull + 22ull);
    uint64_t start = fileSize - maxSearch;
    std::vector<uint8_t> buf(static_cast<size_t>(maxSearch));
    if (!ReadAt(h, start, buf.data(), buf.size())) return false;

    for (size_t i = buf.size() - 22; ; --i) {
        if (ReadLE<uint32_t>(buf.data() + i) == kSigEocd) {
            uint16_t cmtLen = ReadLE<uint16_t>(buf.data() + i + 20);
            if (start + i + 22 + cmtLen == fileSize) {
                out.eocdOffset = start + i;
                out.entryCount = ReadLE<uint16_t>(buf.data() + i + 10);
                out.cdSize = ReadLE<uint32_t>(buf.data() + i + 12);
                out.cdOffset = ReadLE<uint32_t>(buf.data() + i + 16);
                if (cmtLen > 0) {
                    out.comment = DecodeZipString(
                        reinterpret_cast<const char*>(buf.data() + i + 22),
                        cmtLen,
                        false);
                }
                return true;
            }
        }
        if (i == 0) break;
    }
    return false;
}

struct CdEntry {
    std::wstring path;
    uint16_t flags = 0;
    uint16_t method = 0;
    uint32_t crc32 = 0;
    uint32_t compSize = 0;
    uint32_t uncompSize = 0;
    uint32_t localHeaderOffset = 0;
    uint32_t externalAttr = 0;
    uint8_t versionMadeByHigh = 0;
};

bool ReadCentralDirectory(HANDLE h, const EocdInfo& eocd, uint64_t& outDelta, std::vector<CdEntry>& outEntries, std::wstring& outError) {
    if (eocd.cdSize > eocd.eocdOffset) {
        outError = L"自解压包中央目录大小异常。";
        return false;
    }
    uint64_t actualCdPos = eocd.eocdOffset - eocd.cdSize;
    outDelta = actualCdPos - eocd.cdOffset;

    std::vector<uint8_t> cd(eocd.cdSize);
    if (eocd.cdSize > 0 && !ReadAt(h, actualCdPos, cd.data(), cd.size())) {
        outError = L"读取自解压包目录失败。";
        return false;
    }

    outEntries.clear();
    outEntries.reserve(eocd.entryCount);
    size_t pos = 0;
    while (pos + 46 <= cd.size()) {
        if (ReadLE<uint32_t>(cd.data() + pos) != kSigCdh) {
            outError = L"自解压包目录结构损坏。";
            return false;
        }
        uint16_t versionMadeBy = ReadLE<uint16_t>(cd.data() + pos + 4);
        uint16_t flags = ReadLE<uint16_t>(cd.data() + pos + 8);
        uint16_t method = ReadLE<uint16_t>(cd.data() + pos + 10);
        uint32_t crc32 = ReadLE<uint32_t>(cd.data() + pos + 16);
        uint32_t compSize = ReadLE<uint32_t>(cd.data() + pos + 20);
        uint32_t uncompSize = ReadLE<uint32_t>(cd.data() + pos + 24);
        uint16_t nameLen = ReadLE<uint16_t>(cd.data() + pos + 28);
        uint16_t extraLen = ReadLE<uint16_t>(cd.data() + pos + 30);
        uint16_t commentLen = ReadLE<uint16_t>(cd.data() + pos + 32);
        uint32_t extAttr = ReadLE<uint32_t>(cd.data() + pos + 38);
        uint32_t localOff = ReadLE<uint32_t>(cd.data() + pos + 42);

        if (pos + 46 + nameLen + extraLen + commentLen > cd.size()) {
            outError = L"自解压包目录条目被截断。";
            return false;
        }

        CdEntry entry;
        entry.flags = flags;
        entry.method = method;
        entry.crc32 = crc32;
        entry.compSize = compSize;
        entry.uncompSize = uncompSize;
        entry.localHeaderOffset = localOff;
        entry.externalAttr = extAttr;
        entry.versionMadeByHigh = static_cast<uint8_t>((versionMadeBy >> 8) & 0xFFu);
        entry.path = DecodeZipString(
            reinterpret_cast<const char*>(cd.data() + pos + 46),
            nameLen,
            (flags & kFlagUtf8) != 0);
        outEntries.push_back(std::move(entry));

        pos += 46 + nameLen + extraLen + commentLen;
    }
    return true;
}

std::wstring BuildCanonicalRoot(const std::wstring& destDir) {
    std::wstring canon = PathSanitizer::CanonicalizeFullPath(destDir);
    while (canon.size() > 3 && (canon.back() == L'\\' || canon.back() == L'/')) canon.pop_back();
    if (!canon.empty() && canon.back() != L'\\') canon.push_back(L'\\');
    return canon;
}

bool WriteAllToFile(const std::wstring& fullPath, const std::vector<uint8_t>& data) {
    ScopedHandle fh(CreateFileW(
        fullPath.c_str(),
        GENERIC_WRITE,
        0,
        nullptr,
        CREATE_ALWAYS,
        FILE_ATTRIBUTE_NORMAL,
        nullptr));
    if (!fh.valid()) return false;
    size_t writtenTotal = 0;
    while (writtenTotal < data.size()) {
        DWORD chunk = static_cast<DWORD>(std::min<size_t>(data.size() - writtenTotal, 64u * 1024u * 1024u));
        DWORD written = 0;
        if (!WriteFile(fh.get(), data.data() + writtenTotal, chunk, &written, nullptr) || written == 0) {
            return false;
        }
        writtenTotal += written;
    }
    return true;
}

} // namespace

bool LoadSfxConfig(const std::wstring& exePath, SfxConfig& outConfig, std::wstring& outError) {
    outConfig = SfxConfig{};
    ScopedHandle h(CreateFileW(
        exePath.c_str(),
        GENERIC_READ,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
        nullptr,
        OPEN_EXISTING,
        FILE_ATTRIBUTE_NORMAL,
        nullptr));
    if (!h.valid()) {
        outError = L"无法打开自解压程序文件。";
        return false;
    }

    uint64_t fileSize = 0;
    if (!GetFileSizeU64(h.get(), fileSize)) {
        outError = L"无法读取文件大小。";
        return false;
    }

    uint64_t peEnd = 0;
    if (ComputePeEndOffset(h.get(), fileSize, peEnd) && peEnd + 12 <= fileSize) {
        uint8_t hdr[12]{};
        if (ReadAt(h.get(), peEnd, hdr, sizeof(hdr)) && std::memcmp(hdr, kConfigMagic, 8) == 0) {
            uint32_t jsonLen = ReadLE<uint32_t>(hdr + 8);
            if (jsonLen > 0 && jsonLen < kMaxConfigBytes && peEnd + 12 + jsonLen <= fileSize) {
                std::string raw(jsonLen, '\0');
                if (ReadAt(h.get(), peEnd + 12, raw.data(), jsonLen)) {
                    try {
                        auto j = json::parse(raw);
                        if (j.contains("title") && j["title"].is_string()) {
                            std::string t = j["title"].get<std::string>();
                            if (!t.empty()) outConfig.title = DecodeZipString(t.data(), t.size(), true);
                        }
                        if (j.contains("defaultExtractDir") && j["defaultExtractDir"].is_string()) {
                            std::string d = j["defaultExtractDir"].get<std::string>();
                            if (!d.empty()) outConfig.defaultExtractDir = DecodeZipString(d.data(), d.size(), true);
                        }
                        if (j.contains("welcomeMessage") && j["welcomeMessage"].is_string()) {
                            std::string m = j["welcomeMessage"].get<std::string>();
                            outConfig.welcomeMessage = DecodeZipString(m.data(), m.size(), true);
                        }
                        if (j.contains("overwriteByDefault") && j["overwriteByDefault"].is_boolean()) {
                            outConfig.overwriteByDefault = j["overwriteByDefault"].get<bool>();
                        }
                        if (j.contains("openFolderAfterExtract") && j["openFolderAfterExtract"].is_boolean()) {
                            outConfig.openFolderAfterExtract = j["openFolderAfterExtract"].get<bool>();
                        }
                    } catch (...) {
                        // Ignore malformed optional config block and use defaults.
                    }
                }
            }
        }
    }

    EocdInfo eocd;
    if (!FindEocd(h.get(), fileSize, eocd)) {
        outError = L"此自解压程序中未找到有效的 ZIP 数据负载。";
        return false;
    }

    if (outConfig.welcomeMessage.empty() && !eocd.comment.empty()) {
        outConfig.welcomeMessage = eocd.comment;
    }

    uint64_t delta = 0;
    std::vector<CdEntry> entries;
    if (!ReadCentralDirectory(h.get(), eocd, delta, entries, outError)) {
        return false;
    }

    outConfig.entryCount = static_cast<uint32_t>(entries.size());
    uint64_t totalBytes = 0;
    for (const auto& e : entries) {
        if (!e.path.empty() && e.path.back() != L'/' && e.path.back() != L'\\') {
            totalBytes += e.uncompSize;
        }
    }
    outConfig.totalUncompressedBytes = totalBytes;
    return true;
}

std::wstring ResolveDefaultDestination(const std::wstring& exePath, const SfxConfig& cfg) {
    fs::path ep(exePath);
    fs::path exeDir = ep.parent_path();
    if (exeDir.empty()) exeDir = fs::current_path();
    std::wstring stem = ep.stem().wstring();
    if (stem.empty()) stem = L"Extracted";

    if (cfg.defaultExtractDir.empty() || cfg.defaultExtractDir == L".") {
        return (exeDir / stem).wstring();
    }
    fs::path rel(cfg.defaultExtractDir);
    if (rel.is_absolute()) {
        return rel.wstring();
    }
    return (exeDir / rel).lexically_normal().wstring();
}

SfxExtractResult ExtractSfxArchive(
    const std::wstring& exePath,
    const std::wstring& destDir,
    bool overwrite,
    SfxProgressCallback progress,
    std::atomic_bool& cancelFlag) {
    SfxExtractResult res;
    if (destDir.empty()) {
        res.errorMessage = L"目标解压目录不能为空。";
        return res;
    }

    ScopedHandle h(CreateFileW(
        exePath.c_str(),
        GENERIC_READ,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
        nullptr,
        OPEN_EXISTING,
        FILE_ATTRIBUTE_NORMAL,
        nullptr));
    if (!h.valid()) {
        res.errorMessage = L"无法打开自解压程序文件。";
        return res;
    }

    uint64_t fileSize = 0;
    if (!GetFileSizeU64(h.get(), fileSize)) {
        res.errorMessage = L"无法获取文件大小。";
        return res;
    }

    EocdInfo eocd;
    if (!FindEocd(h.get(), fileSize, eocd)) {
        res.errorMessage = L"未找到有效的 ZIP 数据负载。";
        return res;
    }

    uint64_t delta = 0;
    std::vector<CdEntry> entries;
    if (!ReadCentralDirectory(h.get(), eocd, delta, entries, res.errorMessage)) {
        return res;
    }

    std::error_code ec;
    fs::create_directories(destDir, ec);
    std::wstring canonRoot = BuildCanonicalRoot(destDir);

    uint64_t totalBytes = 0;
    for (const auto& e : entries) {
        if (!e.path.empty() && e.path.back() != L'/' && e.path.back() != L'\\') {
            totalBytes += e.uncompSize;
        }
    }

    uint64_t completedBytes = 0;
    uint32_t completedEntries = 0;
    uint32_t totalEntries = static_cast<uint32_t>(entries.size());
    std::vector<uint8_t> compBuf;
    std::vector<uint8_t> rawBuf;

    for (const auto& e : entries) {
        if (cancelFlag.load()) {
            res.errorMessage = L"用户已取消解压。";
            return res;
        }
        if ((e.flags & kFlagEncrypted) != 0) {
            res.errorMessage = L"自解压包暂不支持加密条目：" + e.path;
            return res;
        }
        if (e.method != 0 && e.method != 8) {
            res.errorMessage = L"不支持的压缩算法（仅支持 Store/Deflate）：" + e.path;
            return res;
        }

        // Block POSIX symlinks
        if (e.versionMadeByHigh == 3) {
            uint32_t mode = (e.externalAttr >> 16) & 0170000u;
            if (mode == 0120000u) {
                res.errorMessage = L"安全拦截：已阻止符号链接条目 " + e.path;
                return res;
            }
        }

        bool isDir = (!e.path.empty() && (e.path.back() == L'/' || e.path.back() == L'\\')) ||
                     ((e.externalAttr & FILE_ATTRIBUTE_DIRECTORY) != 0 && e.uncompSize == 0);
        std::wstring cleanRel = e.path;
        while (!cleanRel.empty() && (cleanRel.back() == L'/' || cleanRel.back() == L'\\')) {
            cleanRel.pop_back();
        }
        if (cleanRel.empty() || cleanRel == L".") {
            completedEntries++;
            continue;
        }

        auto san = PathSanitizer::ResolveInsideCanonicalDestination(canonRoot, cleanRel);
        if (!san.ok()) {
            res.errorMessage = L"安全拦截：检测到危险路径 " + e.path;
            return res;
        }

        if (isDir) {
            fs::create_directories(san.resolvedFullPath, ec);
            completedEntries++;
            continue;
        }

        if (!overwrite && fs::exists(san.resolvedFullPath, ec)) {
            res.skippedFiles++;
            completedBytes += e.uncompSize;
            completedEntries++;
            continue;
        }

        uint64_t lfhOff = static_cast<uint64_t>(e.localHeaderOffset) + delta;
        uint8_t lfh[30]{};
        if (lfhOff + 30 > fileSize || !ReadAt(h.get(), lfhOff, lfh, sizeof(lfh)) ||
            ReadLE<uint32_t>(lfh) != kSigLfh) {
            res.errorMessage = L"本地文件头损坏：" + e.path;
            return res;
        }

        uint16_t lfhNameLen = ReadLE<uint16_t>(lfh + 26);
        uint16_t lfhExtraLen = ReadLE<uint16_t>(lfh + 28);
        uint64_t dataOff = lfhOff + 30 + lfhNameLen + lfhExtraLen;
        if (dataOff + e.compSize > fileSize) {
            res.errorMessage = L"压缩数据被截断：" + e.path;
            return res;
        }

        if (e.uncompSize > kMaxInflateBytes) {
            res.errorMessage = L"单个文件超过自解压安全上限（512 MB）：" + e.path;
            return res;
        }

        compBuf.resize(e.compSize);
        if (e.compSize > 0 && !ReadAt(h.get(), dataOff, compBuf.data(), e.compSize)) {
            res.errorMessage = L"读取压缩数据失败：" + e.path;
            return res;
        }

        if (e.method == 0) {
            if (e.compSize != e.uncompSize) {
                res.errorMessage = L"Store 条目长度不一致：" + e.path;
                return res;
            }
            rawBuf.swap(compBuf);
        } else {
            if (e.uncompSize == 0) {
                rawBuf.clear();
            } else if (!InflateRaw(compBuf.data(), compBuf.size(), rawBuf, e.uncompSize)) {
                res.errorMessage = L"Deflate 解压失败：" + e.path;
                return res;
            }
        }

        if (rawBuf.size() != e.uncompSize) {
            res.errorMessage = L"解压后大小校验失败：" + e.path;
            return res;
        }
        uint32_t crc = ComputeCrc32(rawBuf.data(), rawBuf.size());
        if (crc != e.crc32) {
            res.errorMessage = L"CRC-32 校验失败：" + e.path;
            return res;
        }

        fs::create_directories(fs::path(san.resolvedFullPath).parent_path(), ec);
        if (!WriteAllToFile(san.resolvedFullPath, rawBuf)) {
            res.errorMessage = L"写入文件失败：" + san.resolvedFullPath;
            return res;
        }

        res.extractedFiles++;
        completedEntries++;
        completedBytes += e.uncompSize;
        if (progress) {
            int pct = totalBytes > 0
                ? static_cast<int>(std::min<uint64_t>(100, (completedBytes * 100) / totalBytes))
                : (totalEntries > 0 ? static_cast<int>((completedEntries * 100) / totalEntries) : 100);
            progress({ completedEntries, totalEntries, completedBytes, totalBytes, pct, cleanRel });
        }
    }

    res.ok = true;
    return res;
}

} // namespace quickarc::sfx
