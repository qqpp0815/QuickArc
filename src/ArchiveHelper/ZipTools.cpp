#include "ZipTools.hpp"
#include "MotwUtil.hpp"
#include "PathSanitizer.hpp"

#include <windows.h>
#include <nlohmann/json.hpp>
#include <algorithm>
#include <array>
#include <cstring>
#include <filesystem>
#include <string>
#include <vector>

namespace fs = std::filesystem;
using json = nlohmann::json;

namespace quickarc {
namespace {

constexpr uint32_t kSigLfh = 0x04034B50u;
constexpr uint32_t kSigCdh = 0x02014B50u;
constexpr uint32_t kSigEocd = 0x06054B50u;
constexpr uint32_t kSigDataDesc = 0x08074B50u;
constexpr uint16_t kFlagEncrypted = 0x0001u;
constexpr uint16_t kFlagDataDesc = 0x0008u;
constexpr uint16_t kFlagUtf8 = 0x0800u;
constexpr size_t kIoChunk = 256u * 1024u;
constexpr size_t kMaxRecoveredNames = 500u;
constexpr char kSfxMagic[8] = { 'Q', 'A', 'S', 'F', 'X', '0', '1', '\0' };

template <typename T>
T ReadLE(const uint8_t* p) noexcept {
    T v{};
    std::memcpy(&v, p, sizeof(T));
    return v;
}

template <typename T>
void WriteLE(uint8_t* p, T v) noexcept {
    std::memcpy(p, &v, sizeof(T));
}

template <typename T>
void AppendLE(std::vector<uint8_t>& out, T v) {
    const auto* b = reinterpret_cast<const uint8_t*>(&v);
    out.insert(out.end(), b, b + sizeof(T));
}

class ScopedHandle {
public:
    explicit ScopedHandle(HANDLE h = INVALID_HANDLE_VALUE) noexcept : h_(h) {}
    ~ScopedHandle() { close(); }
    ScopedHandle(const ScopedHandle&) = delete;
    ScopedHandle& operator=(const ScopedHandle&) = delete;
    HANDLE get() const noexcept { return h_; }
    bool valid() const noexcept { return h_ != INVALID_HANDLE_VALUE; }
    void close() noexcept {
        if (h_ != INVALID_HANDLE_VALUE) {
            CloseHandle(h_);
            h_ = INVALID_HANDLE_VALUE;
        }
    }
private:
    HANDLE h_ = INVALID_HANDLE_VALUE;
};

uint32_t UpdateCrc32(uint32_t crc, const uint8_t* data, size_t len) noexcept {
    static const auto table = []() {
        std::array<uint32_t, 256> t{};
        for (uint32_t i = 0; i < 256; ++i) {
            uint32_t c = i;
            for (int k = 0; k < 8; ++k) c = (c & 1u) ? (0xEDB88320u ^ (c >> 1)) : (c >> 1);
            t[i] = c;
        }
        return t;
    }();
    uint32_t c = ~crc;
    for (size_t i = 0; i < len; ++i) c = table[(c ^ data[i]) & 0xFFu] ^ (c >> 8);
    return ~c;
}

bool GetFileSizeU64(HANDLE h, uint64_t& outSize) noexcept {
    LARGE_INTEGER sz{};
    if (!GetFileSizeEx(h, &sz) || sz.QuadPart < 0) return false;
    outSize = static_cast<uint64_t>(sz.QuadPart);
    return true;
}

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

bool WriteAll(HANDLE h, const void* src, size_t len) noexcept {
    const auto* p = static_cast<const uint8_t*>(src);
    size_t done = 0;
    while (done < len) {
        DWORD chunk = static_cast<DWORD>(std::min<size_t>(len - done, 64u * 1024u * 1024u));
        DWORD written = 0;
        if (!WriteFile(h, p + done, chunk, &written, nullptr) || written == 0) return false;
        done += written;
    }
    return true;
}

bool CopyRange(HANDLE inH, uint64_t inOffset, HANDLE outH, uint64_t count, std::vector<uint8_t>& buf) {
    LARGE_INTEGER li{};
    li.QuadPart = static_cast<LONGLONG>(inOffset);
    if (!SetFilePointerEx(inH, li, nullptr, FILE_BEGIN)) return false;
    uint64_t remaining = count;
    while (remaining > 0) {
        DWORD toRead = static_cast<DWORD>(std::min<uint64_t>(buf.size(), remaining));
        DWORD got = 0;
        if (!ReadFile(inH, buf.data(), toRead, &got, nullptr) || got == 0) return false;
        if (!WriteAll(outH, buf.data(), got)) return false;
        remaining -= got;
    }
    return true;
}

std::wstring DecodeZipString(const char* bytes, size_t len, bool forceUtf8) {
    if (len == 0) return {};
    if (!forceUtf8) {
        int n = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, bytes, static_cast<int>(len), nullptr, 0);
        if (n > 0) {
            std::wstring out(static_cast<size_t>(n), L'\0');
            MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, bytes, static_cast<int>(len), out.data(), n);
            return out;
        }
        int g = MultiByteToWideChar(CP_ACP, 0, bytes, static_cast<int>(len), nullptr, 0);
        if (g <= 0) return {};
        std::wstring out(static_cast<size_t>(g), L'\0');
        MultiByteToWideChar(CP_ACP, 0, bytes, static_cast<int>(len), out.data(), g);
        return out;
    }
    int n = MultiByteToWideChar(CP_UTF8, 0, bytes, static_cast<int>(len), nullptr, 0);
    if (n <= 0) return {};
    std::wstring out(static_cast<size_t>(n), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, bytes, static_cast<int>(len), out.data(), n);
    return out;
}

struct EocdInfo {
    uint64_t offset = 0;
    uint16_t entryCount = 0;
    uint32_t cdSize = 0;
    uint32_t cdOffset = 0;
    std::vector<uint8_t> commentBytes;
};

bool LocateEocd(HANDLE h, uint64_t fileSize, EocdInfo& out) {
    if (fileSize < 22) return false;
    uint64_t maxSearch = std::min<uint64_t>(fileSize, 65535ull + 22ull);
    uint64_t start = fileSize - maxSearch;
    std::vector<uint8_t> buf(static_cast<size_t>(maxSearch));
    if (!ReadAt(h, start, buf.data(), buf.size())) return false;

    for (size_t i = buf.size() - 22; ; --i) {
        if (ReadLE<uint32_t>(buf.data() + i) == kSigEocd) {
            uint16_t cmtLen = ReadLE<uint16_t>(buf.data() + i + 20);
            if (start + i + 22 + cmtLen == fileSize) {
                out.offset = start + i;
                out.entryCount = ReadLE<uint16_t>(buf.data() + i + 10);
                out.cdSize = ReadLE<uint32_t>(buf.data() + i + 12);
                out.cdOffset = ReadLE<uint32_t>(buf.data() + i + 16);
                out.commentBytes.assign(buf.data() + i + 22, buf.data() + i + 22 + cmtLen);
                return true;
            }
        }
        if (i == 0) break;
    }
    return false;
}

bool IsPlausibleZipMethod(uint16_t m) noexcept {
    return m == 0 || m == 8 || m == 9 || m == 12 || m == 14 || m == 93 || m == 99;
}

bool ParseZip64SizesFromExtra(const uint8_t* extra, size_t extraLen, uint64_t& uncomp, uint64_t& comp) noexcept {
    size_t pos = 0;
    while (pos + 4 <= extraLen) {
        uint16_t id = ReadLE<uint16_t>(extra + pos);
        uint16_t sz = ReadLE<uint16_t>(extra + pos + 2);
        pos += 4;
        if (pos + sz > extraLen) break;
        if (id == 0x0001u) {
            size_t ep = pos;
            if (uncomp == 0xFFFFFFFFull && ep + 8 <= pos + sz) {
                uncomp = ReadLE<uint64_t>(extra + ep);
                ep += 8;
            }
            if (comp == 0xFFFFFFFFull && ep + 8 <= pos + sz) {
                comp = ReadLE<uint64_t>(extra + ep);
                ep += 8;
            }
            return true;
        }
        pos += sz;
    }
    return false;
}

std::wstring GetHelperDir() {
    wchar_t buf[MAX_PATH]{};
    DWORD n = GetModuleFileNameW(nullptr, buf, MAX_PATH);
    if (n == 0) return L".";
    return fs::path(std::wstring(buf, n)).parent_path().wstring();
}

} // namespace

std::wstring ZipTools::ReadZipComment(const std::wstring& zipPath) {
    ScopedHandle h(CreateFileW(
        zipPath.c_str(), GENERIC_READ,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
        nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr));
    if (!h.valid()) return {};

    uint64_t fileSize = 0;
    if (!GetFileSizeU64(h.get(), fileSize)) return {};

    EocdInfo eocd;
    if (!LocateEocd(h.get(), fileSize, eocd) || eocd.commentBytes.empty()) return {};
    return DecodeZipString(reinterpret_cast<const char*>(eocd.commentBytes.data()), eocd.commentBytes.size(), false);
}

SetCommentResult ZipTools::SetZipComment(const std::wstring& zipPath, const std::wstring& comment) {
    SetCommentResult res;
    if (!fs::exists(zipPath)) {
        res.code = "ERR_FILE_NOT_FOUND";
        res.errorMessage = "Archive file not found.";
        return res;
    }

    std::string utf8 = WideToUtf8(comment);
    if (utf8.size() > 65535u) {
        res.code = "ERR_COMMENT_TOO_LONG";
        res.errorMessage = "ZIP comment exceeds maximum 65535 UTF-8 bytes.";
        return res;
    }

    std::string origMotw = MotwUtil::ReadMotw(zipPath);
    std::wstring tmpPath = zipPath + L".quickarc_cmt.tmp";
    std::wstring bakPath = zipPath + L".quickarc_cmt.bak";
    std::error_code ec;

    {
        ScopedHandle inH(CreateFileW(
            zipPath.c_str(), GENERIC_READ,
            FILE_SHARE_READ, nullptr, OPEN_EXISTING,
            FILE_ATTRIBUTE_NORMAL | FILE_FLAG_SEQUENTIAL_SCAN, nullptr));
        if (!inH.valid()) {
            res.code = "ERR_FILE_LOCKED";
            res.errorMessage = "Cannot open ZIP archive for reading.";
            return res;
        }
        uint64_t fileSize = 0;
        if (!GetFileSizeU64(inH.get(), fileSize)) {
            res.code = "ERR_ARCHIVE_CORRUPT";
            res.errorMessage = "Cannot determine ZIP file size.";
            return res;
        }
        EocdInfo eocd;
        if (!LocateEocd(inH.get(), fileSize, eocd)) {
            res.code = "ERR_FORMAT_READONLY";
            res.errorMessage = "File is not a standard single-volume ZIP archive.";
            return res;
        }

        ScopedHandle outH(CreateFileW(
            tmpPath.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr));
        if (!outH.valid()) {
            res.code = "ERR_FILE_LOCKED";
            res.errorMessage = "Cannot create temporary file for comment update.";
            return res;
        }

        std::vector<uint8_t> buf(kIoChunk);
        bool copyOk = CopyRange(inH.get(), 0, outH.get(), eocd.offset + 20, buf);
        uint16_t newLen = static_cast<uint16_t>(utf8.size());
        bool lenOk = copyOk && WriteAll(outH.get(), &newLen, sizeof(newLen));
        bool bodyOk = lenOk && (newLen == 0 || WriteAll(outH.get(), utf8.data(), utf8.size()));
        if (!bodyOk) {
            outH.close();
            fs::remove(tmpPath, ec);
            res.code = "ERR_ENGINE_CRASH";
            res.errorMessage = "Failed writing updated ZIP comment.";
            return res;
        }
    }

    if (!MoveFileExW(zipPath.c_str(), bakPath.c_str(), MOVEFILE_REPLACE_EXISTING)) {
        fs::remove(tmpPath, ec);
        res.code = "ERR_FILE_LOCKED";
        res.errorMessage = "Original ZIP archive is locked by another process.";
        return res;
    }
    if (!MoveFileExW(tmpPath.c_str(), zipPath.c_str(), MOVEFILE_REPLACE_EXISTING)) {
        MoveFileExW(bakPath.c_str(), zipPath.c_str(), MOVEFILE_REPLACE_EXISTING);
        fs::remove(tmpPath, ec);
        res.code = "ERR_FILE_LOCKED";
        res.errorMessage = "Failed replacing ZIP archive; rolled back original.";
        return res;
    }
    if (!origMotw.empty()) {
        MotwUtil::WriteRawMotw(zipPath, origMotw);
    }
    fs::remove(bakPath, ec);

    res.ok = true;
    res.code = "OK";
    res.commentBytes = static_cast<uint32_t>(utf8.size());
    return res;
}

RepairZipResult ZipTools::RepairZip(
    const std::wstring& sourcePath,
    const std::wstring& outputPath,
    ProgressCallback progress,
    std::atomic_bool& cancelFlag) {
    RepairZipResult res;
    res.outputPath = outputPath;

    if (!fs::exists(sourcePath)) {
        res.code = "ERR_FILE_NOT_FOUND";
        res.errorMessage = "Source ZIP file not found.";
        return res;
    }

    ScopedHandle inH(CreateFileW(
        sourcePath.c_str(), GENERIC_READ,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
        nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL | FILE_FLAG_SEQUENTIAL_SCAN, nullptr));
    if (!inH.valid()) {
        res.code = "ERR_FILE_LOCKED";
        res.errorMessage = "Cannot open source ZIP file.";
        return res;
    }

    uint64_t fileSize = 0;
    if (!GetFileSizeU64(inH.get(), fileSize) || fileSize < 30) {
        res.code = "ERR_REPAIR_NOTHING_RECOVERED";
        res.errorMessage = "Source file is too small to contain any ZIP entries.";
        return res;
    }

    std::vector<uint8_t> origComment;
    {
        EocdInfo origEocd;
        if (LocateEocd(inH.get(), fileSize, origEocd)) {
            origComment = std::move(origEocd.commentBytes);
        }
    }

    std::error_code ec;
    fs::path outParent = fs::path(outputPath).parent_path();
    if (!outParent.empty()) fs::create_directories(outParent, ec);

    ScopedHandle outH(CreateFileW(
        outputPath.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr));
    if (!outH.valid()) {
        res.code = "ERR_FILE_LOCKED";
        res.errorMessage = "Cannot create output repaired ZIP file.";
        return res;
    }

    std::vector<uint8_t> scanBuf(kIoChunk);
    std::vector<uint8_t> ioBuf(kIoChunk);
    std::vector<uint8_t> cdBuf;
    uint64_t outPos = 0;
    uint64_t cursor = 0;

    auto findNextSignature = [&](uint64_t from, const std::vector<uint32_t>& sigs, uint64_t& outHit) -> bool {
        uint64_t pos = from;
        uint64_t overlap = 0;
        while (pos < fileSize) {
            if (cancelFlag.load()) return false;
            size_t avail = static_cast<size_t>(std::min<uint64_t>(scanBuf.size() - overlap, fileSize - pos));
            if (avail == 0) break;
            if (!ReadAt(inH.get(), pos, scanBuf.data() + overlap, avail)) break;
            size_t total = static_cast<size_t>(overlap) + avail;
            if (total < 4) break;
            for (size_t i = 0; i + 4 <= total; ++i) {
                uint32_t s = ReadLE<uint32_t>(scanBuf.data() + i);
                for (uint32_t target : sigs) {
                    if (s == target) {
                        outHit = (pos - overlap) + i;
                        return true;
                    }
                }
            }
            std::memmove(scanBuf.data(), scanBuf.data() + total - 3, 3);
            overlap = 3;
            pos += avail;
        }
        return false;
    };

    const std::vector<uint32_t> kLfhSig = { kSigLfh };
    const std::vector<uint32_t> kBoundarySigs = { kSigLfh, kSigCdh, kSigEocd };

    while (cursor + 30 <= fileSize) {
        if (cancelFlag.load()) {
            outH.close();
            fs::remove(outputPath, ec);
            res.code = "ERR_CANCELLED";
            res.errorMessage = "ZIP repair cancelled.";
            return res;
        }

        uint64_t lfhOff = 0;
        if (!findNextSignature(cursor, kLfhSig, lfhOff)) break;
        if (lfhOff + 30 > fileSize) break;

        uint8_t lfh[30]{};
        if (!ReadAt(inH.get(), lfhOff, lfh, sizeof(lfh))) break;

        uint16_t verNeed = ReadLE<uint16_t>(lfh + 4);
        uint16_t flags = ReadLE<uint16_t>(lfh + 6);
        uint16_t method = ReadLE<uint16_t>(lfh + 8);
        uint16_t modTime = ReadLE<uint16_t>(lfh + 10);
        uint16_t modDate = ReadLE<uint16_t>(lfh + 12);
        uint32_t crc32 = ReadLE<uint32_t>(lfh + 14);
        uint64_t compSize = ReadLE<uint32_t>(lfh + 18);
        uint64_t uncompSize = ReadLE<uint32_t>(lfh + 22);
        uint16_t nameLen = ReadLE<uint16_t>(lfh + 26);
        uint16_t extraLen = ReadLE<uint16_t>(lfh + 28);

        if (verNeed > 63 || !IsPlausibleZipMethod(method) || nameLen == 0 || nameLen > 4096 ||
            lfhOff + 30 + nameLen + extraLen > fileSize) {
            cursor = lfhOff + 4;
            continue;
        }

        std::vector<uint8_t> nameBytes(nameLen);
        std::vector<uint8_t> extraBytes(extraLen);
        if (!ReadAt(inH.get(), lfhOff + 30, nameBytes.data(), nameLen) ||
            (extraLen > 0 && !ReadAt(inH.get(), lfhOff + 30 + nameLen, extraBytes.data(), extraLen))) {
            cursor = lfhOff + 4;
            continue;
        }

        std::wstring entryPath = DecodeZipString(
            reinterpret_cast<const char*>(nameBytes.data()),
            nameBytes.size(),
            (flags & kFlagUtf8) != 0);

        bool isDir = !entryPath.empty() && (entryPath.back() == L'/' || entryPath.back() == L'\\');
        std::wstring checkPath = entryPath;
        while (!checkPath.empty() && (checkPath.back() == L'/' || checkPath.back() == L'\\')) checkPath.pop_back();
        if (!checkPath.empty() && checkPath != L".") {
            auto san = PathSanitizer::ValidateRelativeEntryPath(checkPath);
            if (!san.ok()) {
                res.skippedCount++;
                cursor = lfhOff + 30 + nameLen + extraLen;
                continue;
            }
        }

        uint64_t dataStart = lfhOff + 30 + nameLen + extraLen;
        uint64_t nextCursor = dataStart;

        if ((flags & kFlagDataDesc) != 0) {
            // Scan forward for a matching Data Descriptor (16-byte PK\x07\x08 or 12-byte headerless)
            bool foundDd = false;
            uint64_t searchFrom = dataStart;
            while (searchFrom + 4 <= fileSize) {
                uint64_t hit = 0;
                if (!findNextSignature(searchFrom, kBoundarySigs, hit)) break;
                if (hit >= dataStart + 16) {
                    uint8_t dd16[16]{};
                    if (ReadAt(inH.get(), hit - 16, dd16, 16) && ReadLE<uint32_t>(dd16) == kSigDataDesc) {
                        uint32_t dCrc = ReadLE<uint32_t>(dd16 + 4);
                        uint32_t dComp = ReadLE<uint32_t>(dd16 + 8);
                        uint32_t dUncomp = ReadLE<uint32_t>(dd16 + 12);
                        if (dComp == (hit - 16) - dataStart) {
                            crc32 = dCrc;
                            compSize = dComp;
                            uncompSize = dUncomp;
                            nextCursor = hit;
                            foundDd = true;
                            break;
                        }
                    }
                }
                if (hit >= dataStart + 12) {
                    uint8_t dd12[12]{};
                    if (ReadAt(inH.get(), hit - 12, dd12, 12)) {
                        uint32_t dCrc = ReadLE<uint32_t>(dd12);
                        uint32_t dComp = ReadLE<uint32_t>(dd12 + 4);
                        uint32_t dUncomp = ReadLE<uint32_t>(dd12 + 8);
                        if (dComp == (hit - 12) - dataStart) {
                            crc32 = dCrc;
                            compSize = dComp;
                            uncompSize = dUncomp;
                            nextCursor = hit;
                            foundDd = true;
                            break;
                        }
                    }
                }
                searchFrom = hit + 4;
            }
            if (!foundDd) {
                res.skippedCount++;
                cursor = lfhOff + 4;
                continue;
            }
        } else {
            if ((compSize == 0xFFFFFFFFull || uncompSize == 0xFFFFFFFFull) && !extraBytes.empty()) {
                ParseZip64SizesFromExtra(extraBytes.data(), extraBytes.size(), uncompSize, compSize);
            }
            if (compSize == 0xFFFFFFFFull || dataStart + compSize > fileSize) {
                res.skippedCount++;
                cursor = lfhOff + 4;
                continue;
            }
            nextCursor = dataStart + compSize;
        }

        // Skip entries larger than 4 GiB-1 for standard non-ZIP64 rebuilt Central Directory
        if (compSize > 0xFFFFFFFEull || uncompSize > 0xFFFFFFFEull || outPos > 0xFFFFFFFEull) {
            res.skippedCount++;
            cursor = nextCursor;
            continue;
        }

        // Verify CRC-32 for unencrypted Store entries before accepting
        if (method == 0 && (flags & kFlagEncrypted) == 0 && !isDir) {
            uint32_t calc = 0;
            uint64_t rem = compSize;
            uint64_t rp = dataStart;
            bool readOk = true;
            while (rem > 0) {
                DWORD chunk = static_cast<DWORD>(std::min<uint64_t>(ioBuf.size(), rem));
                if (!ReadAt(inH.get(), rp, ioBuf.data(), chunk)) { readOk = false; break; }
                calc = UpdateCrc32(calc, ioBuf.data(), chunk);
                rp += chunk;
                rem -= chunk;
            }
            if (!readOk || calc != crc32) {
                res.skippedCount++;
                cursor = lfhOff + 4;
                continue;
            }
        }

        uint16_t cleanFlags = static_cast<uint16_t>(flags & ~kFlagDataDesc);
        uint32_t newLfhOffset = static_cast<uint32_t>(outPos);
        uint16_t cleanExtraLen = 0; // Omit stale ZIP64 extra from concrete 32-bit header

        uint8_t outLfh[30]{};
        WriteLE<uint32_t>(outLfh + 0, kSigLfh);
        WriteLE<uint16_t>(outLfh + 4, verNeed);
        WriteLE<uint16_t>(outLfh + 6, cleanFlags);
        WriteLE<uint16_t>(outLfh + 8, method);
        WriteLE<uint16_t>(outLfh + 10, modTime);
        WriteLE<uint16_t>(outLfh + 12, modDate);
        WriteLE<uint32_t>(outLfh + 14, crc32);
        WriteLE<uint32_t>(outLfh + 18, static_cast<uint32_t>(compSize));
        WriteLE<uint32_t>(outLfh + 22, static_cast<uint32_t>(uncompSize));
        WriteLE<uint16_t>(outLfh + 26, nameLen);
        WriteLE<uint16_t>(outLfh + 28, cleanExtraLen);

        if (!WriteAll(outH.get(), outLfh, sizeof(outLfh)) ||
            !WriteAll(outH.get(), nameBytes.data(), nameBytes.size()) ||
            !CopyRange(inH.get(), dataStart, outH.get(), compSize, ioBuf)) {
            outH.close();
            fs::remove(outputPath, ec);
            res.code = "ERR_ENGINE_CRASH";
            res.errorMessage = "Failed writing recovered entry to repaired ZIP.";
            return res;
        }
        outPos += 30 + nameBytes.size() + compSize;

        // Append matching Central Directory Header
        AppendLE<uint32_t>(cdBuf, kSigCdh);
        AppendLE<uint16_t>(cdBuf, 20); // version made by
        AppendLE<uint16_t>(cdBuf, verNeed);
        AppendLE<uint16_t>(cdBuf, cleanFlags);
        AppendLE<uint16_t>(cdBuf, method);
        AppendLE<uint16_t>(cdBuf, modTime);
        AppendLE<uint16_t>(cdBuf, modDate);
        AppendLE<uint32_t>(cdBuf, crc32);
        AppendLE<uint32_t>(cdBuf, static_cast<uint32_t>(compSize));
        AppendLE<uint32_t>(cdBuf, static_cast<uint32_t>(uncompSize));
        AppendLE<uint16_t>(cdBuf, nameLen);
        AppendLE<uint16_t>(cdBuf, 0); // extra len
        AppendLE<uint16_t>(cdBuf, 0); // comment len
        AppendLE<uint16_t>(cdBuf, 0); // disk start
        AppendLE<uint16_t>(cdBuf, 0); // internal attr
        AppendLE<uint32_t>(cdBuf, isDir ? FILE_ATTRIBUTE_DIRECTORY : FILE_ATTRIBUTE_NORMAL);
        AppendLE<uint32_t>(cdBuf, newLfhOffset);
        cdBuf.insert(cdBuf.end(), nameBytes.begin(), nameBytes.end());

        res.recoveredCount++;
        if (res.recoveredFiles.size() < kMaxRecoveredNames) {
            res.recoveredFiles.push_back(std::move(entryPath));
        }

        cursor = nextCursor;
        if (progress) {
            int pct = fileSize > 0 ? static_cast<int>(std::min<uint64_t>(99, (cursor * 100) / fileSize)) : 50;
            progress({ cursor, fileSize, pct, checkPath });
        }
    }

    if (res.recoveredCount == 0) {
        outH.close();
        fs::remove(outputPath, ec);
        res.code = "ERR_REPAIR_NOTHING_RECOVERED";
        res.errorMessage = "No intact ZIP entries could be recovered from the damaged archive.";
        return res;
    }

    uint32_t cdOffset = static_cast<uint32_t>(outPos);
    uint32_t cdSize = static_cast<uint32_t>(cdBuf.size());
    if (!cdBuf.empty() && !WriteAll(outH.get(), cdBuf.data(), cdBuf.size())) {
        outH.close();
        fs::remove(outputPath, ec);
        res.code = "ERR_ENGINE_CRASH";
        res.errorMessage = "Failed writing rebuilt Central Directory.";
        return res;
    }

    uint16_t count16 = static_cast<uint16_t>(std::min<uint32_t>(res.recoveredCount, 0xFFFFu));
    uint16_t cmtLen = static_cast<uint16_t>(std::min<size_t>(origComment.size(), 65535u));
    uint8_t eocd[22]{};
    WriteLE<uint32_t>(eocd + 0, kSigEocd);
    WriteLE<uint16_t>(eocd + 8, count16);
    WriteLE<uint16_t>(eocd + 10, count16);
    WriteLE<uint32_t>(eocd + 12, cdSize);
    WriteLE<uint32_t>(eocd + 16, cdOffset);
    WriteLE<uint16_t>(eocd + 20, cmtLen);

    if (!WriteAll(outH.get(), eocd, sizeof(eocd)) ||
        (cmtLen > 0 && !WriteAll(outH.get(), origComment.data(), cmtLen))) {
        outH.close();
        fs::remove(outputPath, ec);
        res.code = "ERR_ENGINE_CRASH";
        res.errorMessage = "Failed writing rebuilt EOCD.";
        return res;
    }

    outH.close();
    res.ok = true;
    res.code = "OK";
    res.archiveBytes = fs::file_size(outputPath, ec);
    res.summary = "已恢复 " + std::to_string(res.recoveredCount) + " 个条目";
    if (res.skippedCount > 0) {
        res.summary += "，跳过 " + std::to_string(res.skippedCount) + " 个损坏/不安全条目";
    }
    if (progress) {
        progress({ fileSize, fileSize, 100, L"修复完成" });
    }
    return res;
}

SfxCreateResult ZipTools::CreateSfxFromZip(const SfxCreateRequest& req) {
    SfxCreateResult res;
    res.outputPath = req.outputExePath;

    if (!fs::exists(req.sourceZipPath)) {
        res.code = "ERR_FILE_NOT_FOUND";
        res.errorMessage = "Source ZIP archive not found.";
        return res;
    }

    std::wstring stubPath = req.sfxStubPath.empty()
        ? (fs::path(GetHelperDir()) / L"QuickArcSfx.exe").wstring()
        : req.sfxStubPath;
    if (!fs::exists(stubPath)) {
        res.code = "ERR_SFX_STUB_MISSING";
        res.errorMessage = "QuickArcSfx.exe stub not found.";
        return res;
    }

    ScopedHandle zipH(CreateFileW(
        req.sourceZipPath.c_str(), GENERIC_READ,
        FILE_SHARE_READ, nullptr, OPEN_EXISTING,
        FILE_ATTRIBUTE_NORMAL | FILE_FLAG_SEQUENTIAL_SCAN, nullptr));
    if (!zipH.valid()) {
        res.code = "ERR_FILE_LOCKED";
        res.errorMessage = "Cannot open source ZIP archive.";
        return res;
    }
    uint64_t zipSize = 0;
    if (!GetFileSizeU64(zipH.get(), zipSize)) {
        res.code = "ERR_ARCHIVE_CORRUPT";
        res.errorMessage = "Cannot determine source ZIP size.";
        return res;
    }

    EocdInfo eocd;
    if (!LocateEocd(zipH.get(), zipSize, eocd)) {
        res.code = "ERR_SFX_UNSUPPORTED_ZIP";
        res.errorMessage = "Source file is not a standard single-volume ZIP archive.";
        return res;
    }
    if (eocd.cdOffset == 0xFFFFFFFFu || eocd.cdSize == 0xFFFFFFFFu || eocd.entryCount == 0xFFFFu) {
        res.code = "ERR_SFX_TOO_LARGE";
        res.errorMessage = "ZIP64 archives (>4 GB or >65535 entries) are not supported for SFX yet.";
        return res;
    }
    if (static_cast<uint64_t>(eocd.cdOffset) + eocd.cdSize != eocd.offset) {
        res.code = "ERR_SFX_UNSUPPORTED_ZIP";
        res.errorMessage = "Source ZIP has unexpected Central Directory offset.";
        return res;
    }

    std::vector<uint8_t> cd(eocd.cdSize);
    if (!cd.empty() && !ReadAt(zipH.get(), eocd.cdOffset, cd.data(), cd.size())) {
        res.code = "ERR_ARCHIVE_CORRUPT";
        res.errorMessage = "Failed reading source ZIP Central Directory.";
        return res;
    }

    // Validate all entries are unencrypted Store/Deflate
    uint32_t entryCount = 0;
    size_t pos = 0;
    while (pos + 46 <= cd.size()) {
        if (ReadLE<uint32_t>(cd.data() + pos) != kSigCdh) {
            res.code = "ERR_ARCHIVE_CORRUPT";
            res.errorMessage = "Invalid Central Directory signature in source ZIP.";
            return res;
        }
        uint16_t flags = ReadLE<uint16_t>(cd.data() + pos + 8);
        uint16_t method = ReadLE<uint16_t>(cd.data() + pos + 10);
        uint16_t nameLen = ReadLE<uint16_t>(cd.data() + pos + 28);
        uint16_t extraLen = ReadLE<uint16_t>(cd.data() + pos + 30);
        uint16_t cmtLen = ReadLE<uint16_t>(cd.data() + pos + 32);
        if ((flags & kFlagEncrypted) != 0) {
            res.code = "ERR_SFX_UNSUPPORTED_ZIP";
            res.errorMessage = "Self-extracting EXE does not support encrypted ZIP entries yet.";
            return res;
        }
        if (method != 0 && method != 8) {
            res.code = "ERR_SFX_UNSUPPORTED_ZIP";
            res.errorMessage = "Self-extracting EXE supports only Store and Deflate ZIP entries.";
            return res;
        }
        if (pos + 46 + nameLen + extraLen + cmtLen > cd.size()) {
            res.code = "ERR_ARCHIVE_CORRUPT";
            res.errorMessage = "Truncated Central Directory entry.";
            return res;
        }
        entryCount++;
        pos += 46 + nameLen + extraLen + cmtLen;
    }

    ScopedHandle stubH(CreateFileW(
        stubPath.c_str(), GENERIC_READ,
        FILE_SHARE_READ, nullptr, OPEN_EXISTING,
        FILE_ATTRIBUTE_NORMAL | FILE_FLAG_SEQUENTIAL_SCAN, nullptr));
    if (!stubH.valid()) {
        res.code = "ERR_SFX_STUB_MISSING";
        res.errorMessage = "Failed opening QuickArcSfx.exe stub.";
        return res;
    }
    uint64_t stubSize = 0;
    if (!GetFileSizeU64(stubH.get(), stubSize)) {
        res.code = "ERR_SFX_STUB_MISSING";
        res.errorMessage = "Failed reading QuickArcSfx.exe stub size.";
        return res;
    }

    json cfg = {
        { "title", WideToUtf8(req.title.empty() ? L"QuickArc 自解压程序" : req.title) },
        { "defaultExtractDir", WideToUtf8(req.defaultExtractDir.empty() ? L"." : req.defaultExtractDir) },
        { "welcomeMessage", WideToUtf8(req.welcomeMessage) },
        { "overwriteByDefault", req.overwriteByDefault },
        { "openFolderAfterExtract", req.openFolderAfterExtract }
    };
    std::string cfgJson = cfg.dump();
    uint64_t zipBase = stubSize + 12 + cfgJson.size();
    if (zipBase + eocd.cdOffset + eocd.cdSize >= 0xFFFFFFFFull) {
        res.code = "ERR_SFX_TOO_LARGE";
        res.errorMessage = "Resulting SFX executable exceeds 4 GB standard ZIP limit.";
        return res;
    }

    std::error_code ec;
    fs::path outParent = fs::path(req.outputExePath).parent_path();
    if (!outParent.empty()) fs::create_directories(outParent, ec);
    std::wstring tmpExe = req.outputExePath + L".quickarc_sfx.tmp";

    {
        ScopedHandle outH(CreateFileW(
            tmpExe.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr));
        if (!outH.valid()) {
            res.code = "ERR_FILE_LOCKED";
            res.errorMessage = "Cannot create output SFX executable.";
            return res;
        }

        std::vector<uint8_t> ioBuf(kIoChunk);
        uint32_t cfgLen = static_cast<uint32_t>(cfgJson.size());
        bool ok = CopyRange(stubH.get(), 0, outH.get(), stubSize, ioBuf) &&
                  WriteAll(outH.get(), kSfxMagic, sizeof(kSfxMagic)) &&
                  WriteAll(outH.get(), &cfgLen, sizeof(cfgLen)) &&
                  WriteAll(outH.get(), cfgJson.data(), cfgJson.size()) &&
                  CopyRange(zipH.get(), 0, outH.get(), eocd.cdOffset, ioBuf);
        if (!ok) {
            outH.close();
            fs::remove(tmpExe, ec);
            res.code = "ERR_ENGINE_CRASH";
            res.errorMessage = "Failed writing SFX executable payload.";
            return res;
        }

        // Patch every CDH local header offset += zipBase
        uint32_t delta = static_cast<uint32_t>(zipBase);
        pos = 0;
        while (pos + 46 <= cd.size()) {
            uint32_t oldOff = ReadLE<uint32_t>(cd.data() + pos + 42);
            WriteLE<uint32_t>(cd.data() + pos + 42, oldOff + delta);
            uint16_t nameLen = ReadLE<uint16_t>(cd.data() + pos + 28);
            uint16_t extraLen = ReadLE<uint16_t>(cd.data() + pos + 30);
            uint16_t cmtLen = ReadLE<uint16_t>(cd.data() + pos + 32);
            pos += 46 + nameLen + extraLen + cmtLen;
        }

        std::vector<uint8_t> tail(static_cast<size_t>(zipSize - eocd.offset));
        if (!ReadAt(zipH.get(), eocd.offset, tail.data(), tail.size())) {
            outH.close();
            fs::remove(tmpExe, ec);
            res.code = "ERR_ARCHIVE_CORRUPT";
            res.errorMessage = "Failed reading source ZIP EOCD.";
            return res;
        }
        uint32_t oldCdOff = ReadLE<uint32_t>(tail.data() + 16);
        WriteLE<uint32_t>(tail.data() + 16, oldCdOff + delta);

        if ((!cd.empty() && !WriteAll(outH.get(), cd.data(), cd.size())) ||
            !WriteAll(outH.get(), tail.data(), tail.size())) {
            outH.close();
            fs::remove(tmpExe, ec);
            res.code = "ERR_ENGINE_CRASH";
            res.errorMessage = "Failed writing patched ZIP directory into SFX executable.";
            return res;
        }
    }

    if (!MoveFileExW(tmpExe.c_str(), req.outputExePath.c_str(), MOVEFILE_REPLACE_EXISTING)) {
        fs::remove(tmpExe, ec);
        res.code = "ERR_FILE_LOCKED";
        res.errorMessage = "Failed finalizing SFX executable (target may be locked).";
        return res;
    }

    res.ok = true;
    res.code = "OK";
    res.entryCount = entryCount;
    res.exeBytes = fs::file_size(req.outputExePath, ec);
    return res;
}

} // namespace quickarc
