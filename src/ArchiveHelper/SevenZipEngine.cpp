#include "SevenZipEngine.hpp"
#include "MotwUtil.hpp"
#include "ZipTools.hpp"

#include <shlwapi.h>
#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <cstring>
#include <deque>
#include <filesystem>
#include <iomanip>
#include <mutex>
#include <set>
#include <sstream>
#include <thread>
#include <unordered_map>
#include <unordered_set>

namespace fs = std::filesystem;

namespace quickarc {
namespace {

constexpr uint32_t kPosixSymlinkMask = 0170000u;
constexpr uint32_t kPosixSymlinkVal = 0120000u;

class ComRefBase {
protected:
    std::atomic<ULONG> ref_{1};
};

// Buffered COM read stream over Win32 HANDLE (256 KB sequential read-ahead, > 4 GiB).
class FileInStream final : public szabi::IInStream, public szabi::IStreamGetSize {
public:
    static constexpr size_t kBufSize = 256u * 1024u;

    explicit FileInStream(HANDLE h) : handle_(h) {}
    ~FileInStream() {
        if (handle_ != INVALID_HANDLE_VALUE) {
            CloseHandle(handle_);
        }
    }

    static bool Open(const std::wstring& path, FileInStream** outStream) {
        HANDLE h = CreateFileW(
            path.c_str(),
            GENERIC_READ,
            FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
            nullptr,
            OPEN_EXISTING,
            FILE_ATTRIBUTE_NORMAL | FILE_FLAG_SEQUENTIAL_SCAN,
            nullptr);
        if (h == INVALID_HANDLE_VALUE) {
            return false;
        }
        *outStream = new FileInStream(h);
        return true;
    }

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppv) override {
        if (!ppv) return E_POINTER;
        if (riid == IID_IUnknown || riid == szabi::IID_ISequentialInStream || riid == szabi::IID_IInStream) {
            *ppv = static_cast<szabi::IInStream*>(this);
            AddRef();
            return S_OK;
        }
        if (riid == szabi::IID_IStreamGetSize) {
            *ppv = static_cast<szabi::IStreamGetSize*>(this);
            AddRef();
            return S_OK;
        }
        *ppv = nullptr;
        return E_NOINTERFACE;
    }

    ULONG STDMETHODCALLTYPE AddRef() override { return ++ref_; }
    ULONG STDMETHODCALLTYPE Release() override {
        ULONG r = --ref_;
        if (r == 0) delete this;
        return r;
    }

    HRESULT STDMETHODCALLTYPE Read(void* data, szabi::UInt32 size, szabi::UInt32* processedSize) override {
        if (processedSize) *processedSize = 0;
        if (size == 0) return S_OK;

        auto* dst = static_cast<BYTE*>(data);
        size_t totalCopied = 0;

        while (totalCopied < size) {
            size_t avail = bufLen_ - bufPos_;
            if (avail > 0) {
                size_t take = std::min<size_t>(avail, size - totalCopied);
                std::memcpy(dst + totalCopied, buf_.data() + bufPos_, take);
                bufPos_ += take;
                totalCopied += take;
                continue;
            }

            size_t remaining = size - totalCopied;
            if (remaining >= kBufSize) {
                DWORD directRead = 0;
                BOOL ok = ReadFile(handle_, dst + totalCopied, static_cast<DWORD>(remaining), &directRead, nullptr);
                if (!ok) {
                    if (totalCopied > 0) break;
                    return HRESULT_FROM_WIN32(GetLastError());
                }
                filePos_ += directRead;
                totalCopied += directRead;
                break;
            }

            if (buf_.empty()) buf_.resize(kBufSize);
            DWORD filled = 0;
            BOOL ok = ReadFile(handle_, buf_.data(), static_cast<DWORD>(kBufSize), &filled, nullptr);
            if (!ok) {
                if (totalCopied > 0) break;
                return HRESULT_FROM_WIN32(GetLastError());
            }
            bufPos_ = 0;
            bufLen_ = filled;
            filePos_ += filled;
            if (filled == 0) break;
        }

        if (processedSize) *processedSize = static_cast<szabi::UInt32>(totalCopied);
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE Seek(szabi::Int64 offset, szabi::UInt32 seekOrigin, szabi::UInt64* newPosition) override {
        // Compute logical position from buffer window
        int64_t logicalPos = filePos_ - static_cast<int64_t>(bufLen_ - bufPos_);
        int64_t bufStart = filePos_ - static_cast<int64_t>(bufLen_);

        if (seekOrigin == FILE_CURRENT && bufLen_ > 0) {
            int64_t target = logicalPos + offset;
            if (target >= bufStart && target <= filePos_) {
                bufPos_ = static_cast<size_t>(target - bufStart);
                if (newPosition) *newPosition = static_cast<szabi::UInt64>(target);
                return S_OK;
            }
            LARGE_INTEGER dist{};
            dist.QuadPart = target;
            LARGE_INTEGER pos{};
            if (!SetFilePointerEx(handle_, dist, &pos, FILE_BEGIN)) return HRESULT_FROM_WIN32(GetLastError());
            bufPos_ = bufLen_ = 0;
            filePos_ = pos.QuadPart;
            if (newPosition) *newPosition = static_cast<szabi::UInt64>(pos.QuadPart);
            return S_OK;
        }
        if (seekOrigin == FILE_BEGIN && bufLen_ > 0 && offset >= bufStart && offset <= filePos_) {
            bufPos_ = static_cast<size_t>(offset - bufStart);
            if (newPosition) *newPosition = static_cast<szabi::UInt64>(offset);
            return S_OK;
        }

        LARGE_INTEGER dist{};
        dist.QuadPart = offset;
        LARGE_INTEGER pos{};
        if (!SetFilePointerEx(handle_, dist, &pos, seekOrigin)) return HRESULT_FROM_WIN32(GetLastError());
        bufPos_ = bufLen_ = 0;
        filePos_ = pos.QuadPart;
        if (newPosition) *newPosition = static_cast<szabi::UInt64>(pos.QuadPart);
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE GetSize(szabi::UInt64* size) override {
        if (!size) return E_POINTER;
        LARGE_INTEGER sz{};
        if (!GetFileSizeEx(handle_, &sz)) return HRESULT_FROM_WIN32(GetLastError());
        *size = static_cast<szabi::UInt64>(sz.QuadPart);
        return S_OK;
    }

private:
    std::atomic<ULONG> ref_{1};
    HANDLE handle_ = INVALID_HANDLE_VALUE;
    std::vector<BYTE> buf_;
    size_t bufPos_ = 0;
    size_t bufLen_ = 0;
    int64_t filePos_ = 0;
};

// Buffered COM write stream (512 KB write coalescing + preallocation + inline mtime).
class FileOutStream final : public szabi::IOutStream {
public:
    static constexpr size_t kBufSize = 512u * 1024u;

    explicit FileOutStream(HANDLE h) : handle_(h) {}
    ~FileOutStream() {
        CloseNow();
    }

    static bool Create(const std::wstring& path, FileOutStream** outStream) {
        HANDLE h = CreateFileW(
            path.c_str(),
            GENERIC_WRITE,
            0,
            nullptr,
            CREATE_ALWAYS,
            FILE_ATTRIBUTE_NORMAL,
            nullptr);
        if (h == INVALID_HANDLE_VALUE) {
            return false;
        }
        *outStream = new FileOutStream(h);
        return true;
    }

    void Preallocate(uint64_t expectedSize) {
        if (handle_ == INVALID_HANDLE_VALUE || expectedSize < 65536ull) return;
        FILE_ALLOCATION_INFO info{};
        info.AllocationSize.QuadPart = static_cast<LONGLONG>(expectedSize);
        SetFileInformationByHandle(handle_, FileAllocationInfo, &info, sizeof(info));
    }

    void SetModifiedTime(const FILETIME& ft) {
        if (ft.dwLowDateTime != 0 || ft.dwHighDateTime != 0) {
            pendingMtime_ = ft;
            hasMtime_ = true;
        }
    }

    HRESULT FlushBuffer() {
        if (used_ == 0 || handle_ == INVALID_HANDLE_VALUE) return S_OK;
        size_t offset = 0;
        while (offset < used_) {
            DWORD written = 0;
            BOOL ok = WriteFile(handle_, buf_.data() + offset, static_cast<DWORD>(used_ - offset), &written, nullptr);
            if (!ok) return HRESULT_FROM_WIN32(GetLastError());
            if (written == 0) return E_FAIL;
            offset += written;
        }
        used_ = 0;
        return S_OK;
    }

    void CloseNow() {
        if (handle_ != INVALID_HANDLE_VALUE) {
            FlushBuffer();
            if (hasMtime_) {
                SetFileTime(handle_, nullptr, nullptr, &pendingMtime_);
                hasMtime_ = false;
            }
            CloseHandle(handle_);
            handle_ = INVALID_HANDLE_VALUE;
        }
    }

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppv) override {
        if (!ppv) return E_POINTER;
        if (riid == IID_IUnknown || riid == szabi::IID_ISequentialOutStream || riid == szabi::IID_IOutStream) {
            *ppv = static_cast<szabi::IOutStream*>(this);
            AddRef();
            return S_OK;
        }
        *ppv = nullptr;
        return E_NOINTERFACE;
    }

    ULONG STDMETHODCALLTYPE AddRef() override { return ++ref_; }
    ULONG STDMETHODCALLTYPE Release() override {
        ULONG r = --ref_;
        if (r == 0) delete this;
        return r;
    }

    HRESULT STDMETHODCALLTYPE Write(const void* data, szabi::UInt32 size, szabi::UInt32* processedSize) override {
        if (processedSize) *processedSize = 0;
        if (size == 0) return S_OK;

        const auto* src = static_cast<const BYTE*>(data);
        if (size >= kBufSize) {
            HRESULT fhr = FlushBuffer();
            if (FAILED(fhr)) return fhr;
            DWORD written = 0;
            BOOL ok = WriteFile(handle_, src, size, &written, nullptr);
            if (processedSize) *processedSize = written;
            return ok ? S_OK : HRESULT_FROM_WIN32(GetLastError());
        }

        if (buf_.empty()) buf_.resize(kBufSize);
        if (used_ + size > kBufSize) {
            HRESULT fhr = FlushBuffer();
            if (FAILED(fhr)) return fhr;
        }
        std::memcpy(buf_.data() + used_, src, size);
        used_ += size;
        if (processedSize) *processedSize = size;
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE Seek(szabi::Int64 offset, szabi::UInt32 seekOrigin, szabi::UInt64* newPosition) override {
        HRESULT fhr = FlushBuffer();
        if (FAILED(fhr)) return fhr;
        LARGE_INTEGER dist{};
        dist.QuadPart = offset;
        LARGE_INTEGER pos{};
        BOOL ok = SetFilePointerEx(handle_, dist, &pos, seekOrigin);
        if (!ok) return HRESULT_FROM_WIN32(GetLastError());
        if (newPosition) *newPosition = static_cast<szabi::UInt64>(pos.QuadPart);
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE SetSize(szabi::UInt64 newSize) override {
        HRESULT fhr = FlushBuffer();
        if (FAILED(fhr)) return fhr;
        LARGE_INTEGER cur{};
        LARGE_INTEGER zero{};
        if (!SetFilePointerEx(handle_, zero, &cur, FILE_CURRENT)) return HRESULT_FROM_WIN32(GetLastError());
        LARGE_INTEGER pos{};
        pos.QuadPart = static_cast<LONGLONG>(newSize);
        if (!SetFilePointerEx(handle_, pos, nullptr, FILE_BEGIN)) return HRESULT_FROM_WIN32(GetLastError());
        BOOL ok = SetEndOfFile(handle_);
        DWORD err = ok ? 0 : GetLastError();
        SetFilePointerEx(handle_, cur, nullptr, FILE_BEGIN);
        return ok ? S_OK : HRESULT_FROM_WIN32(err);
    }

private:
    std::atomic<ULONG> ref_{1};
    HANDLE handle_ = INVALID_HANDLE_VALUE;
    std::vector<BYTE> buf_;
    size_t used_ = 0;
    FILETIME pendingMtime_{};
    bool hasMtime_ = false;
};

// Multi-volume split output stream (.001, .002, ...) with bounded 32-handle cache.
class MultiVolumeOutStream final : public szabi::IOutStream {
public:
    static constexpr size_t kMaxOpenHandles = 32;

    MultiVolumeOutStream(std::wstring basePath, uint64_t volumeSize)
        : basePath_(std::move(basePath)),
          volumeSize_(std::max<uint64_t>(volumeSize, 64ull * 1024ull)) {}

    ~MultiVolumeOutStream() { CloseNow(); }

    std::wstring FormatVolumePath(uint32_t volIndexZeroBased) const {
        std::wostringstream oss;
        oss << basePath_ << L"." << std::setw(3) << std::setfill(L'0') << (volIndexZeroBased + 1);
        return oss.str();
    }

    std::wstring FirstVolumePath() const { return FormatVolumePath(0); }

    uint32_t VolumeCount() const noexcept {
        if (totalSize_ == 0) return 1;
        return static_cast<uint32_t>((totalSize_ + volumeSize_ - 1) / volumeSize_);
    }

    uint64_t TotalBytes() const noexcept { return totalSize_; }

    void CloseNow() {
        for (auto& [idx, h] : openHandles_) {
            if (h != INVALID_HANDLE_VALUE) CloseHandle(h);
        }
        openHandles_.clear();
        lru_.clear();
    }

    void CleanupAll() {
        CloseNow();
        std::error_code ec;
        for (uint32_t i = 0; i <= maxVolCreated_; ++i) {
            fs::remove(FormatVolumePath(i), ec);
        }
    }

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppv) override {
        if (!ppv) return E_POINTER;
        if (riid == IID_IUnknown || riid == szabi::IID_ISequentialOutStream || riid == szabi::IID_IOutStream) {
            *ppv = static_cast<szabi::IOutStream*>(this);
            AddRef();
            return S_OK;
        }
        *ppv = nullptr;
        return E_NOINTERFACE;
    }

    ULONG STDMETHODCALLTYPE AddRef() override { return ++ref_; }
    ULONG STDMETHODCALLTYPE Release() override {
        ULONG r = --ref_;
        if (r == 0) delete this;
        return r;
    }

    HRESULT STDMETHODCALLTYPE Write(const void* data, szabi::UInt32 size, szabi::UInt32* processedSize) override {
        if (processedSize) *processedSize = 0;
        const auto* src = static_cast<const BYTE*>(data);
        size_t offset = 0;
        while (offset < size) {
            uint32_t volIdx = static_cast<uint32_t>(pos_ / volumeSize_);
            uint64_t volOff = pos_ % volumeSize_;
            uint64_t spaceInVol = volumeSize_ - volOff;
            DWORD chunk = static_cast<DWORD>(std::min<uint64_t>(spaceInVol, size - offset));

            HANDLE h = EnsureVolumeHandle(volIdx, true);
            if (h == INVALID_HANDLE_VALUE) return HRESULT_FROM_WIN32(GetLastError());

            LARGE_INTEGER li{};
            li.QuadPart = static_cast<LONGLONG>(volOff);
            if (!SetFilePointerEx(h, li, nullptr, FILE_BEGIN)) return HRESULT_FROM_WIN32(GetLastError());

            DWORD written = 0;
            if (!WriteFile(h, src + offset, chunk, &written, nullptr)) return HRESULT_FROM_WIN32(GetLastError());
            if (written == 0) return E_FAIL;

            pos_ += written;
            offset += written;
            if (pos_ > totalSize_) totalSize_ = pos_;
            if (volIdx > maxVolCreated_) maxVolCreated_ = volIdx;
        }
        if (processedSize) *processedSize = static_cast<szabi::UInt32>(offset);
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE Seek(szabi::Int64 offset, szabi::UInt32 seekOrigin, szabi::UInt64* newPosition) override {
        int64_t target = 0;
        if (seekOrigin == FILE_BEGIN) target = offset;
        else if (seekOrigin == FILE_CURRENT) target = static_cast<int64_t>(pos_) + offset;
        else if (seekOrigin == FILE_END) target = static_cast<int64_t>(totalSize_) + offset;
        else return E_INVALIDARG;
        if (target < 0) return HRESULT_FROM_WIN32(ERROR_NEGATIVE_SEEK);
        pos_ = static_cast<uint64_t>(target);
        if (newPosition) *newPosition = pos_;
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE SetSize(szabi::UInt64 newSize) override {
        if (newSize < totalSize_) {
            uint32_t lastVol = (newSize == 0) ? 0 : static_cast<uint32_t>((newSize - 1) / volumeSize_);
            uint64_t lastVolSize = (newSize == 0) ? 0 : (((newSize - 1) % volumeSize_) + 1);
            HANDLE h = EnsureVolumeHandle(lastVol, true);
            if (h != INVALID_HANDLE_VALUE) {
                LARGE_INTEGER li{};
                li.QuadPart = static_cast<LONGLONG>(lastVolSize);
                SetFilePointerEx(h, li, nullptr, FILE_BEGIN);
                SetEndOfFile(h);
            }
            for (uint32_t i = lastVol + 1; i <= maxVolCreated_; ++i) {
                auto it = openHandles_.find(i);
                if (it != openHandles_.end()) {
                    CloseHandle(it->second);
                    openHandles_.erase(it);
                }
                std::error_code ec;
                fs::remove(FormatVolumePath(i), ec);
            }
            maxVolCreated_ = lastVol;
        }
        totalSize_ = newSize;
        return S_OK;
    }

private:
    HANDLE EnsureVolumeHandle(uint32_t volIdx, bool create) {
        auto it = openHandles_.find(volIdx);
        if (it != openHandles_.end()) return it->second;

        if (openHandles_.size() >= kMaxOpenHandles) {
            uint32_t oldIdx = lru_.front();
            lru_.pop_front();
            auto oldIt = openHandles_.find(oldIdx);
            if (oldIt != openHandles_.end()) {
                CloseHandle(oldIt->second);
                openHandles_.erase(oldIt);
            }
        }

        std::wstring path = FormatVolumePath(volIdx);
        DWORD disp = create ? OPEN_ALWAYS : OPEN_EXISTING;
        HANDLE h = CreateFileW(path.c_str(), GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ, nullptr, disp, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (h != INVALID_HANDLE_VALUE) {
            openHandles_[volIdx] = h;
            lru_.push_back(volIdx);
        }
        return h;
    }

    std::atomic<ULONG> ref_{1};
    std::wstring basePath_;
    uint64_t volumeSize_ = 0;
    uint64_t pos_ = 0;
    uint64_t totalSize_ = 0;
    uint32_t maxVolCreated_ = 0;
    std::unordered_map<uint32_t, HANDLE> openHandles_;
    std::deque<uint32_t> lru_;
};

// Multi-volume contiguous read stream for .001, .002, ... archives.
class MultiVolumeInStream final : public szabi::IInStream, public szabi::IStreamGetSize {
public:
    struct VolPart {
        std::wstring path;
        uint64_t startOffset = 0;
        uint64_t size = 0;
    };

    explicit MultiVolumeInStream(std::vector<VolPart> parts, uint64_t totalSize)
        : parts_(std::move(parts)), totalSize_(totalSize) {}

    ~MultiVolumeInStream() {
        if (curHandle_ != INVALID_HANDLE_VALUE) CloseHandle(curHandle_);
    }

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppv) override {
        if (!ppv) return E_POINTER;
        if (riid == IID_IUnknown || riid == szabi::IID_ISequentialInStream || riid == szabi::IID_IInStream) {
            *ppv = static_cast<szabi::IInStream*>(this);
            AddRef();
            return S_OK;
        }
        if (riid == szabi::IID_IStreamGetSize) {
            *ppv = static_cast<szabi::IStreamGetSize*>(this);
            AddRef();
            return S_OK;
        }
        *ppv = nullptr;
        return E_NOINTERFACE;
    }

    ULONG STDMETHODCALLTYPE AddRef() override { return ++ref_; }
    ULONG STDMETHODCALLTYPE Release() override {
        ULONG r = --ref_;
        if (r == 0) delete this;
        return r;
    }

    HRESULT STDMETHODCALLTYPE Read(void* data, szabi::UInt32 size, szabi::UInt32* processedSize) override {
        if (processedSize) *processedSize = 0;
        if (pos_ >= totalSize_ || size == 0) return S_OK;

        auto* dst = static_cast<BYTE*>(data);
        size_t copied = 0;
        while (copied < size && pos_ < totalSize_) {
            size_t idx = FindPartIndex(pos_);
            if (idx >= parts_.size()) break;
            if (!OpenPart(idx)) return HRESULT_FROM_WIN32(GetLastError());

            uint64_t partOff = pos_ - parts_[idx].startOffset;
            uint64_t partRemain = parts_[idx].size - partOff;
            DWORD toRead = static_cast<DWORD>(std::min<uint64_t>(partRemain, size - copied));

            LARGE_INTEGER li{};
            li.QuadPart = static_cast<LONGLONG>(partOff);
            if (!SetFilePointerEx(curHandle_, li, nullptr, FILE_BEGIN)) return HRESULT_FROM_WIN32(GetLastError());

            DWORD got = 0;
            if (!ReadFile(curHandle_, dst + copied, toRead, &got, nullptr)) return HRESULT_FROM_WIN32(GetLastError());
            if (got == 0) break;
            pos_ += got;
            copied += got;
        }
        if (processedSize) *processedSize = static_cast<szabi::UInt32>(copied);
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE Seek(szabi::Int64 offset, szabi::UInt32 seekOrigin, szabi::UInt64* newPosition) override {
        int64_t target = 0;
        if (seekOrigin == FILE_BEGIN) target = offset;
        else if (seekOrigin == FILE_CURRENT) target = static_cast<int64_t>(pos_) + offset;
        else if (seekOrigin == FILE_END) target = static_cast<int64_t>(totalSize_) + offset;
        else return E_INVALIDARG;
        if (target < 0) return HRESULT_FROM_WIN32(ERROR_NEGATIVE_SEEK);
        pos_ = static_cast<uint64_t>(target);
        if (newPosition) *newPosition = pos_;
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE GetSize(szabi::UInt64* size) override {
        if (!size) return E_POINTER;
        *size = totalSize_;
        return S_OK;
    }

private:
    size_t FindPartIndex(uint64_t pos) const {
        for (size_t i = 0; i < parts_.size(); ++i) {
            if (pos >= parts_[i].startOffset && pos < parts_[i].startOffset + parts_[i].size) return i;
        }
        return parts_.size();
    }

    bool OpenPart(size_t idx) {
        if (curIdx_ == idx && curHandle_ != INVALID_HANDLE_VALUE) return true;
        if (curHandle_ != INVALID_HANDLE_VALUE) {
            CloseHandle(curHandle_);
            curHandle_ = INVALID_HANDLE_VALUE;
        }
        curHandle_ = CreateFileW(
            parts_[idx].path.c_str(), GENERIC_READ,
            FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
            nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL | FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
        curIdx_ = idx;
        return curHandle_ != INVALID_HANDLE_VALUE;
    }

    std::atomic<ULONG> ref_{1};
    std::vector<VolPart> parts_;
    uint64_t totalSize_ = 0;
    uint64_t pos_ = 0;
    HANDLE curHandle_ = INVALID_HANDLE_VALUE;
    size_t curIdx_ = static_cast<size_t>(-1);
};

bool OpenArchiveInStream(const std::wstring& archivePath, szabi::IInStream** outStream, bool& outIsMultiVol) {
    outIsMultiVol = false;
    *outStream = nullptr;

    std::wstring lower = PathSanitizer::ToLowerInvariant(archivePath);
    if (lower.size() > 4 && lower.compare(lower.size() - 4, 4, L".001") == 0) {
        std::wstring base = archivePath.substr(0, archivePath.size() - 4);
        std::wstring vol2 = base + L".002";
        if (fs::exists(vol2)) {
            std::vector<MultiVolumeInStream::VolPart> parts;
            uint64_t total = 0;
            for (uint32_t i = 1; i <= 9999; ++i) {
                std::wostringstream oss;
                oss << base << L"." << std::setw(3) << std::setfill(L'0') << i;
                std::wstring p = oss.str();
                std::error_code ec;
                if (!fs::exists(p, ec)) break;
                uint64_t sz = fs::file_size(p, ec);
                if (ec) break;
                parts.push_back({ p, total, sz });
                total += sz;
            }
            if (parts.size() >= 2) {
                outIsMultiVol = true;
                *outStream = new MultiVolumeInStream(std::move(parts), total);
                return true;
            }
        }
    }

    FileInStream* fsIn = nullptr;
    if (!FileInStream::Open(archivePath, &fsIn)) return false;
    *outStream = fsIn;
    return true;
}

// Bounded thread-safe 8 MB in-memory ring buffer for zero-temp-file tar.zst / tar.gz streaming.
class MemoryPipe {
public:
    static constexpr size_t kCapacity = 8u * 1024u * 1024u;

    explicit MemoryPipe(std::atomic_bool& cancelFlag)
        : buf_(kCapacity), cancel_(cancelFlag) {}

    bool Write(const void* data, size_t len, size_t& writtenOut) {
        writtenOut = 0;
        const auto* src = static_cast<const BYTE*>(data);
        std::unique_lock<std::mutex> lock(mu_);
        while (writtenOut < len) {
            cvSpace_.wait(lock, [&]() {
                return size_ < kCapacity || consumerClosed_ || failed_ || cancel_.load();
            });
            if (consumerClosed_ || failed_ || cancel_.load()) {
                return false;
            }
            size_t avail = kCapacity - size_;
            size_t chunk = std::min(avail, len - writtenOut);
            size_t first = std::min(chunk, kCapacity - head_);
            std::memcpy(buf_.data() + head_, src + writtenOut, first);
            if (chunk > first) {
                std::memcpy(buf_.data(), src + writtenOut + first, chunk - first);
            }
            head_ = (head_ + chunk) % kCapacity;
            size_ += chunk;
            writtenOut += chunk;
            cvData_.notify_one();
        }
        return true;
    }

    size_t Read(void* data, size_t len, bool& okOut) {
        okOut = true;
        auto* dst = static_cast<BYTE*>(data);
        std::unique_lock<std::mutex> lock(mu_);
        cvData_.wait(lock, [&]() {
            return size_ > 0 || eof_ || failed_ || cancel_.load();
        });
        if (cancel_.load()) {
            okOut = false;
            return 0;
        }
        if (size_ == 0) {
            if (failed_) okOut = false;
            return 0; // EOF or producer error
        }
        size_t chunk = std::min(size_, len);
        size_t first = std::min(chunk, kCapacity - tail_);
        std::memcpy(dst, buf_.data() + tail_, first);
        if (chunk > first) {
            std::memcpy(dst + first, buf_.data(), chunk - first);
        }
        tail_ = (tail_ + chunk) % kCapacity;
        size_ -= chunk;
        cvSpace_.notify_one();
        return chunk;
    }

    void CloseWriter(bool failed) {
        std::lock_guard<std::mutex> lock(mu_);
        if (failed) failed_ = true;
        eof_ = true;
        cvData_.notify_all();
        cvSpace_.notify_all();
    }

    void CloseReader(bool failed) {
        std::lock_guard<std::mutex> lock(mu_);
        if (failed) failed_ = true;
        consumerClosed_ = true;
        cvData_.notify_all();
        cvSpace_.notify_all();
    }

    void WakeAll() {
        cvData_.notify_all();
        cvSpace_.notify_all();
    }

private:
    std::vector<BYTE> buf_;
    std::atomic_bool& cancel_;
    std::mutex mu_;
    std::condition_variable cvData_;
    std::condition_variable cvSpace_;
    size_t head_ = 0;
    size_t tail_ = 0;
    size_t size_ = 0;
    bool eof_ = false;
    bool consumerClosed_ = false;
    bool failed_ = false;
};

class MemoryPipeOutStream final : public szabi::ISequentialOutStream {
public:
    explicit MemoryPipeOutStream(std::shared_ptr<MemoryPipe> pipe) : pipe_(std::move(pipe)) {}

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppv) override {
        if (!ppv) return E_POINTER;
        if (riid == IID_IUnknown || riid == szabi::IID_ISequentialOutStream) {
            *ppv = static_cast<szabi::ISequentialOutStream*>(this);
            AddRef();
            return S_OK;
        }
        *ppv = nullptr;
        return E_NOINTERFACE;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return ++ref_; }
    ULONG STDMETHODCALLTYPE Release() override {
        ULONG r = --ref_;
        if (r == 0) delete this;
        return r;
    }
    HRESULT STDMETHODCALLTYPE Write(const void* data, szabi::UInt32 size, szabi::UInt32* processedSize) override {
        size_t written = 0;
        bool ok = pipe_->Write(data, size, written);
        if (processedSize) *processedSize = static_cast<szabi::UInt32>(written);
        return ok ? S_OK : E_ABORT;
    }
private:
    std::atomic<ULONG> ref_{1};
    std::shared_ptr<MemoryPipe> pipe_;
};

class MemoryPipeInStream final : public szabi::ISequentialInStream {
public:
    explicit MemoryPipeInStream(std::shared_ptr<MemoryPipe> pipe) : pipe_(std::move(pipe)) {}

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppv) override {
        if (!ppv) return E_POINTER;
        if (riid == IID_IUnknown || riid == szabi::IID_ISequentialInStream) {
            *ppv = static_cast<szabi::ISequentialInStream*>(this);
            AddRef();
            return S_OK;
        }
        *ppv = nullptr;
        return E_NOINTERFACE;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return ++ref_; }
    ULONG STDMETHODCALLTYPE Release() override {
        ULONG r = --ref_;
        if (r == 0) delete this;
        return r;
    }
    HRESULT STDMETHODCALLTYPE Read(void* data, szabi::UInt32 size, szabi::UInt32* processedSize) override {
        bool ok = true;
        size_t got = pipe_->Read(data, size, ok);
        if (processedSize) *processedSize = static_cast<szabi::UInt32>(got);
        return ok ? S_OK : E_ABORT;
    }
private:
    std::atomic<ULONG> ref_{1};
    std::shared_ptr<MemoryPipe> pipe_;
};

class PipeSingleItemUpdateCallback final : public szabi::IArchiveUpdateCallback {
public:
    PipeSingleItemUpdateCallback(
        std::wstring innerName,
        uint64_t approxTotalBytes,
        std::shared_ptr<MemoryPipe> pipe,
        ProgressCallback progress,
        std::atomic_bool& cancelFlag)
        : innerName_(std::move(innerName)),
          approxTotalBytes_(approxTotalBytes),
          pipe_(std::move(pipe)),
          progress_(std::move(progress)),
          cancelFlag_(cancelFlag) {}

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppv) override {
        if (!ppv) return E_POINTER;
        if (riid == IID_IUnknown || riid == szabi::IID_IProgress || riid == szabi::IID_IArchiveUpdateCallback) {
            *ppv = static_cast<szabi::IArchiveUpdateCallback*>(this);
            AddRef();
            return S_OK;
        }
        *ppv = nullptr;
        return E_NOINTERFACE;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return ++ref_; }
    ULONG STDMETHODCALLTYPE Release() override {
        ULONG r = --ref_;
        if (r == 0) delete this;
        return r;
    }
    HRESULT STDMETHODCALLTYPE SetTotal(szabi::UInt64 total) override {
        if (total > 0) approxTotalBytes_ = total;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE SetCompleted(const szabi::UInt64* completeValue) override {
        if (cancelFlag_.load()) { pipe_->WakeAll(); return E_ABORT; }
        if (completeValue && progress_) {
            auto now = std::chrono::steady_clock::now();
            if (now - lastProgress_ >= std::chrono::milliseconds(80) || *completeValue >= approxTotalBytes_) {
                lastProgress_ = now;
                ProgressInfo info;
                info.completedBytes = *completeValue;
                info.totalBytes = approxTotalBytes_;
                info.percent = approxTotalBytes_ > 0
                    ? static_cast<int>(std::min<uint64_t>(99, (*completeValue * 100) / approxTotalBytes_))
                    : 0;
                info.currentFile = innerName_;
                progress_(info);
            }
        }
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE GetUpdateItemInfo(szabi::UInt32, szabi::Int32* newData, szabi::Int32* newProperties, szabi::UInt32* indexInArchive) override {
        if (newData) *newData = 1;
        if (newProperties) *newProperties = 1;
        if (indexInArchive) *indexInArchive = static_cast<szabi::UInt32>(-1);
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE GetProperty(szabi::UInt32, PROPID propID, PROPVARIANT* value) override {
        PropVariantInit(value);
        switch (propID) {
            case szabi::PropID::kPath:
                value->vt = VT_BSTR;
                value->bstrVal = SysAllocString(innerName_.c_str());
                break;
            case szabi::PropID::kIsDir:
                value->vt = VT_BOOL;
                value->boolVal = VARIANT_FALSE;
                break;
            case szabi::PropID::kAttrib:
                value->vt = VT_UI4;
                value->ulVal = FILE_ATTRIBUTE_NORMAL;
                break;
            default:
                break;
        }
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE GetStream(szabi::UInt32, szabi::ISequentialInStream** inStream) override {
        if (cancelFlag_.load()) return E_ABORT;
        *inStream = new MemoryPipeInStream(pipe_);
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE SetOperationResult(szabi::Int32) override {
        return cancelFlag_.load() ? E_ABORT : S_OK;
    }

private:
    std::atomic<ULONG> ref_{1};
    std::wstring innerName_;
    uint64_t approxTotalBytes_ = 0;
    std::shared_ptr<MemoryPipe> pipe_;
    ProgressCallback progress_;
    std::atomic_bool& cancelFlag_;
    std::chrono::steady_clock::time_point lastProgress_{};
};

std::wstring GetPropString(szabi::IInArchive* arc, uint32_t idx, PROPID pid) {
    PROPVARIANT prop{};
    PropVariantInit(&prop);
    std::wstring res;
    if (SUCCEEDED(arc->GetProperty(idx, pid, &prop)) && prop.vt == VT_BSTR && prop.bstrVal) {
        res.assign(prop.bstrVal, SysStringLen(prop.bstrVal));
    }
    PropVariantClear(&prop);
    return res;
}

bool GetPropBool(szabi::IInArchive* arc, uint32_t idx, PROPID pid, bool defaultVal = false) {
    PROPVARIANT prop{};
    PropVariantInit(&prop);
    bool res = defaultVal;
    if (SUCCEEDED(arc->GetProperty(idx, pid, &prop)) && prop.vt == VT_BOOL) {
        res = (prop.boolVal != VARIANT_FALSE);
    }
    PropVariantClear(&prop);
    return res;
}

uint64_t GetPropUInt64(szabi::IInArchive* arc, uint32_t idx, PROPID pid) {
    PROPVARIANT prop{};
    PropVariantInit(&prop);
    uint64_t res = 0;
    if (SUCCEEDED(arc->GetProperty(idx, pid, &prop))) {
        switch (prop.vt) {
            case VT_UI8: res = prop.uhVal.QuadPart; break;
            case VT_UI4: res = prop.ulVal; break;
            case VT_UI2: res = prop.uiVal; break;
            case VT_UI1: res = prop.bVal; break;
            case VT_I8: res = prop.hVal.QuadPart >= 0 ? static_cast<uint64_t>(prop.hVal.QuadPart) : 0; break;
            case VT_I4: res = prop.lVal >= 0 ? static_cast<uint64_t>(prop.lVal) : 0; break;
            default: break;
        }
    }
    PropVariantClear(&prop);
    return res;
}

uint32_t GetPropUInt32(szabi::IInArchive* arc, uint32_t idx, PROPID pid) {
    return static_cast<uint32_t>(GetPropUInt64(arc, idx, pid));
}

bool GetArchiveBool(szabi::IInArchive* arc, PROPID pid) {
    PROPVARIANT prop{};
    PropVariantInit(&prop);
    bool res = false;
    if (SUCCEEDED(arc->GetArchiveProperty(pid, &prop)) && prop.vt == VT_BOOL) {
        res = (prop.boolVal != VARIANT_FALSE);
    }
    PropVariantClear(&prop);
    return res;
}

uint64_t GetArchiveUInt64(szabi::IInArchive* arc, PROPID pid) {
    PROPVARIANT prop{};
    PropVariantInit(&prop);
    uint64_t res = 0;
    if (SUCCEEDED(arc->GetArchiveProperty(pid, &prop))) {
        if (prop.vt == VT_UI8) res = prop.uhVal.QuadPart;
        else if (prop.vt == VT_UI4) res = prop.ulVal;
    }
    PropVariantClear(&prop);
    return res;
}

std::wstring GetArchiveString(szabi::IInArchive* arc, PROPID pid) {
    PROPVARIANT prop{};
    PropVariantInit(&prop);
    std::wstring res;
    if (SUCCEEDED(arc->GetArchiveProperty(pid, &prop)) && prop.vt == VT_BSTR && prop.bstrVal) {
        res.assign(prop.bstrVal, SysStringLen(prop.bstrVal));
    }
    PropVariantClear(&prop);
    return res;
}

std::string FileTimeToIsoUtc(const FILETIME& ft) {
    if (ft.dwLowDateTime == 0 && ft.dwHighDateTime == 0) return {};
    SYSTEMTIME st{};
    if (!FileTimeToSystemTime(&ft, &st)) return {};
    std::ostringstream oss;
    oss << std::setfill('0')
        << std::setw(4) << st.wYear << '-'
        << std::setw(2) << st.wMonth << '-'
        << std::setw(2) << st.wDay << 'T'
        << std::setw(2) << st.wHour << ':'
        << std::setw(2) << st.wMinute << ':'
        << std::setw(2) << st.wSecond << 'Z';
    return oss.str();
}

std::string GetPropMTimeIso(szabi::IInArchive* arc, uint32_t idx) {
    PROPVARIANT prop{};
    PropVariantInit(&prop);
    std::string res;
    if (SUCCEEDED(arc->GetProperty(idx, szabi::PropID::kMTime, &prop)) && prop.vt == VT_FILETIME) {
        res = FileTimeToIsoUtc(prop.filetime);
    }
    PropVariantClear(&prop);
    return res;
}

bool IsEntrySymlink(szabi::IInArchive* arc, uint32_t idx) {
    if (!GetPropString(arc, idx, szabi::PropID::kSymLink).empty()) return true;
    if (!GetPropString(arc, idx, szabi::PropID::kHardLink).empty()) return true;

    PROPVARIANT posix{};
    PropVariantInit(&posix);
    bool isPosixLink = false;
    if (SUCCEEDED(arc->GetProperty(idx, szabi::PropID::kPosixAttrib, &posix))) {
        uint32_t mode = 0;
        if (posix.vt == VT_UI4) mode = posix.ulVal;
        else if (posix.vt == VT_I4) mode = static_cast<uint32_t>(posix.lVal);
        if ((mode & kPosixSymlinkMask) == kPosixSymlinkVal) {
            isPosixLink = true;
        }
    }
    PropVariantClear(&posix);
    if (isPosixLink) return true;

    uint32_t winAttrib = GetPropUInt32(arc, idx, szabi::PropID::kAttrib);
    if ((winAttrib & FILE_ATTRIBUTE_REPARSE_POINT) != 0) {
        return true;
    }
    // Some zip writers pack POSIX mode in the upper 16 bits of kAttrib (external file attributes).
    uint32_t highMode = (winAttrib >> 16) & 0xFFFFu;
    if ((highMode & kPosixSymlinkMask) == kPosixSymlinkVal) {
        return true;
    }
    return false;
}

class OpenCallback final : public szabi::IArchiveOpenCallback,
                           public szabi::IArchiveOpenVolumeCallback,
                           public szabi::ICryptoGetTextPassword {
public:
    OpenCallback(std::wstring archivePath, const std::wstring* password)
        : archivePath_(std::move(archivePath)) {
        if (password) {
            password_.assign(*password);
            hasPassword_ = true;
        }
    }

    bool PasswordRequested() const noexcept { return passwordRequested_; }

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppv) override {
        if (!ppv) return E_POINTER;
        if (riid == IID_IUnknown || riid == szabi::IID_IArchiveOpenCallback) {
            *ppv = static_cast<szabi::IArchiveOpenCallback*>(this);
            AddRef();
            return S_OK;
        }
        if (riid == szabi::IID_IArchiveOpenVolumeCallback) {
            *ppv = static_cast<szabi::IArchiveOpenVolumeCallback*>(this);
            AddRef();
            return S_OK;
        }
        if (riid == szabi::IID_ICryptoGetTextPassword) {
            *ppv = static_cast<szabi::ICryptoGetTextPassword*>(this);
            AddRef();
            return S_OK;
        }
        *ppv = nullptr;
        return E_NOINTERFACE;
    }

    ULONG STDMETHODCALLTYPE AddRef() override { return ++ref_; }
    ULONG STDMETHODCALLTYPE Release() override {
        ULONG r = --ref_;
        if (r == 0) delete this;
        return r;
    }

    HRESULT STDMETHODCALLTYPE SetTotal(const szabi::UInt64*, const szabi::UInt64*) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE SetCompleted(const szabi::UInt64*, const szabi::UInt64*) override { return S_OK; }

    HRESULT STDMETHODCALLTYPE GetProperty(PROPID propID, PROPVARIANT* value) override {
        PropVariantInit(value);
        fs::path p(archivePath_);
        if (propID == szabi::PropID::kName) {
            value->vt = VT_BSTR;
            value->bstrVal = SysAllocString(p.filename().c_str());
            return S_OK;
        }
        if (propID == szabi::PropID::kAttrib) {
            WIN32_FILE_ATTRIBUTE_DATA fad{};
            if (GetFileAttributesExW(archivePath_.c_str(), GetFileExInfoStandard, &fad)) {
                value->vt = VT_UI4;
                value->ulVal = fad.dwFileAttributes;
                return S_OK;
            }
        }
        if (propID == szabi::PropID::kSize) {
            std::error_code ec;
            auto sz = fs::file_size(p, ec);
            if (!ec) {
                value->vt = VT_UI8;
                value->uhVal.QuadPart = sz;
                return S_OK;
            }
        }
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE GetStream(const wchar_t* name, szabi::IInStream** inStream) override {
        if (!name || !inStream) return E_INVALIDARG;
        fs::path volPath = fs::path(archivePath_).parent_path() / name;
        FileInStream* s = nullptr;
        if (!FileInStream::Open(volPath.wstring(), &s)) {
            return S_FALSE;
        }
        *inStream = s;
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE CryptoGetTextPassword(BSTR* password) override {
        passwordRequested_ = true;
        if (!password) return E_POINTER;
        if (!hasPassword_) {
            *password = nullptr;
            return E_ABORT;
        }
        std::wstring tmp = password_.copy_wide();
        *password = SysAllocStringLen(tmp.data(), static_cast<UINT>(tmp.size()));
        WipeString(tmp);
        return *password ? S_OK : E_OUTOFMEMORY;
    }

private:
    std::atomic<ULONG> ref_{1};
    std::wstring archivePath_;
    SecureStringBuffer password_;
    bool hasPassword_ = false;
    bool passwordRequested_ = false;
};

std::wstring StripKnownArchiveExtensions(const std::wstring& filename) {
    static const std::vector<std::wstring> kMulti = { L".tar.gz", L".tar.bz2", L".tar.xz", L".tar.zst" };
    std::wstring lower = PathSanitizer::ToLowerInvariant(filename);
    for (const auto& ext : kMulti) {
        if (lower.size() > ext.size() && lower.compare(lower.size() - ext.size(), ext.size(), ext) == 0) {
            return filename.substr(0, filename.size() - ext.size());
        }
    }
    fs::path p(filename);
    std::wstring ext = PathSanitizer::ToLowerInvariant(p.extension().wstring());
    if (ext == L".tgz" || ext == L".tbz2" || ext == L".txz" || ext == L".tzst") {
        return p.stem().empty() ? filename : p.stem().wstring();
    }
    std::wstring stem = p.stem().wstring();
    // Handle .part1.rar
    std::wstring stemLower = PathSanitizer::ToLowerInvariant(stem);
    size_t partPos = stemLower.rfind(L".part");
    if (partPos != std::wstring::npos && partPos > 0) {
        bool allDigits = true;
        for (size_t i = partPos + 5; i < stemLower.size(); ++i) {
            if (stemLower[i] < L'0' || stemLower[i] > L'9') { allDigits = false; break; }
        }
        if (allDigits && partPos + 5 < stemLower.size()) {
            return stem.substr(0, partPos);
        }
    }
    return stem.empty() ? filename : stem;
}

bool HasCompoundTarExtension(const std::wstring& filename) {
    static const std::vector<std::wstring> kCompound = {
        L".tar.gz", L".tar.bz2", L".tar.xz", L".tar.zst",
        L".tgz", L".tbz2", L".txz", L".tzst"
    };
    std::wstring lower = PathSanitizer::ToLowerInvariant(filename);
    for (const auto& ext : kCompound) {
        if (lower.size() > ext.size() && lower.compare(lower.size() - ext.size(), ext.size(), ext) == 0) {
            return true;
        }
    }
    return false;
}

std::wstring BuildCanonicalRootWithSep(const std::wstring& destRoot) {
    std::wstring canon = PathSanitizer::CanonicalizeFullPath(destRoot);
    while (canon.size() > 3 && (canon.back() == L'\\' || canon.back() == L'/')) {
        canon.pop_back();
    }
    if (!canon.empty() && canon.back() != L'\\') {
        canon.push_back(L'\\');
    }
    return canon;
}

uint32_t GetHardwareThreads() {
    unsigned n = std::thread::hardware_concurrency();
    return n > 0 ? static_cast<uint32_t>(n) : 4u;
}

void ApplyInArchiveThreadProperty(szabi::IInArchive* arc, uint32_t threads) {
    szabi::ISetProperties* setProps = nullptr;
    if (SUCCEEDED(arc->QueryInterface(szabi::IID_ISetProperties, reinterpret_cast<void**>(&setProps))) && setProps) {
        const wchar_t* names[1] = { L"mt" };
        PROPVARIANT vals[1]{};
        PropVariantInit(&vals[0]);
        vals[0].vt = VT_UI4;
        vals[0].ulVal = threads;
        setProps->SetProperties(names, vals, 1);
        PropVariantClear(&vals[0]);
        setProps->Release();
    }
}

std::wstring MakeUniqueFilePath(const std::wstring& path) {
    if (!fs::exists(path)) return path;
    fs::path p(path);
    auto parent = p.parent_path();
    auto stem = p.stem().wstring();
    auto ext = p.extension().wstring();
    for (int i = 1; i < 10000; ++i) {
        fs::path candidate = parent / (stem + L" (" + std::to_wstring(i) + L")" + ext);
        if (!fs::exists(candidate)) return candidate.wstring();
    }
    return path;
}

std::string ComputeSmartLayout(szabi::IInArchive* arc, uint32_t count) {
    if (count == 0) return "empty";
    std::set<std::wstring> topItems;
    bool topIsFile = false;
    uint32_t validItems = 0;

    for (uint32_t i = 0; i < count; ++i) {
        std::wstring raw = GetPropString(arc, i, szabi::PropID::kPath);
        if (raw.empty()) continue;
        bool isDir = GetPropBool(arc, i, szabi::PropID::kIsDir);
        auto norm = PathSanitizer::NormalizeSlashesToBackslash(raw);
        while (!norm.empty() && norm.front() == L'\\') norm.erase(norm.begin());
        while (norm.size() >= 2 && norm[0] == L'.' && norm[1] == L'\\') norm.erase(0, 2);
        while (!norm.empty() && norm.back() == L'\\') norm.pop_back();
        if (norm.empty() || norm == L".") continue;

        validItems++;
        size_t sep = norm.find(L'\\');
        if (sep == std::wstring::npos) {
            topItems.insert(PathSanitizer::ToLowerInvariant(norm));
            if (!isDir) topIsFile = true;
        } else {
            topItems.insert(PathSanitizer::ToLowerInvariant(norm.substr(0, sep)));
        }
        if (topItems.size() > 1) return "multi_root";
    }
    if (validItems == 0 || topItems.empty()) return "empty";
    if (topItems.size() == 1) {
        return (validItems == 1 && topIsFile) ? "single_root_file" : "single_root_dir";
    }
    return "multi_root";
}

class ExtractCallback final : public szabi::IArchiveExtractCallback,
                              public szabi::ICryptoGetTextPassword {
public:
    ExtractCallback(
        szabi::IInArchive* arc,
        std::wstring archivePath,
        std::wstring destRoot,
        bool testOnly,
        std::string conflictPolicy,
        const std::wstring* password,
        bool inheritMotw,
        bool sandboxMode,
        ProgressCallback progress,
        std::atomic_bool& cancelFlag,
        const std::wstring& motwSourceOverride = L"")
        : arc_(arc),
          archivePath_(std::move(archivePath)),
          destRoot_(std::move(destRoot)),
          canonDestRootWithSep_(testOnly ? L"" : BuildCanonicalRootWithSep(destRoot_)),
          testOnly_(testOnly),
          conflictPolicy_(std::move(conflictPolicy)),
          inheritMotw_(inheritMotw),
          sandboxMode_(sandboxMode),
          progress_(std::move(progress)),
          cancelFlag_(cancelFlag) {
        if (password) {
            password_.assign(*password);
            hasPassword_ = true;
        }
        if (!testOnly_ && inheritMotw_ && !sandboxMode_) {
            const std::wstring& src = motwSourceOverride.empty() ? archivePath_ : motwSourceOverride;
            cachedMotw_ = MotwUtil::ReadMotw(src);
        }
    }

    ~ExtractCallback() {
        FinishCurrentFile();
    }

    std::string SecurityErrorCode() const { return securityErrorCode_; }
    std::string SecurityErrorMessage() const { return securityErrorMsg_; }
    bool WrongPassword() const noexcept { return wrongPassword_; }
    bool DataError() const noexcept { return dataError_; }
    bool PasswordRequested() const noexcept { return passwordRequested_; }
    uint32_t ExtractedCount() const noexcept { return extractedCount_; }
    bool MotwApplied() const noexcept { return motwApplied_; }
    std::wstring LastExtractedFile() const { return lastExtractedFile_; }

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppv) override {
        if (!ppv) return E_POINTER;
        if (riid == IID_IUnknown || riid == szabi::IID_IProgress || riid == szabi::IID_IArchiveExtractCallback) {
            *ppv = static_cast<szabi::IArchiveExtractCallback*>(this);
            AddRef();
            return S_OK;
        }
        if (riid == szabi::IID_ICryptoGetTextPassword) {
            *ppv = static_cast<szabi::ICryptoGetTextPassword*>(this);
            AddRef();
            return S_OK;
        }
        *ppv = nullptr;
        return E_NOINTERFACE;
    }

    ULONG STDMETHODCALLTYPE AddRef() override { return ++ref_; }
    ULONG STDMETHODCALLTYPE Release() override {
        ULONG r = --ref_;
        if (r == 0) delete this;
        return r;
    }

    HRESULT STDMETHODCALLTYPE SetTotal(szabi::UInt64 total) override {
        totalBytes_ = total;
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE SetCompleted(const szabi::UInt64* completeValue) override {
        if (cancelFlag_.load()) return E_ABORT;
        if (completeValue && progress_) {
            auto now = std::chrono::steady_clock::now();
            if (now - lastProgress_ >= std::chrono::milliseconds(80) || *completeValue >= totalBytes_) {
                lastProgress_ = now;
                ProgressInfo info;
                info.completedBytes = *completeValue;
                info.totalBytes = totalBytes_;
                info.percent = totalBytes_ > 0
                    ? static_cast<int>(std::min<uint64_t>(100, (*completeValue * 100) / totalBytes_))
                    : 0;
                info.currentFile = currentRelPath_;
                progress_(info);
            }
        }
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE GetStream(szabi::UInt32 index, szabi::ISequentialOutStream** outStream, szabi::Int32 askExtractMode) override {
        if (cancelFlag_.load()) return E_ABORT;
        *outStream = nullptr;
        FinishCurrentFile();
        currentTargetFile_.clear();

        std::wstring rawPath = GetPropString(arc_, index, szabi::PropID::kPath);
        if (rawPath.empty()) {
            // Single-stream containers (.gz, .zst, .bz2, .xz) may not store an internal filename.
            rawPath = StripKnownArchiveExtensions(fs::path(archivePath_).filename().wstring());
            if (rawPath.empty()) rawPath = L"output.bin";
        }
        currentRelPath_ = rawPath;

        // Enforce symlink & path security BEFORE opening any output stream!
        if (IsEntrySymlink(arc_, index)) {
            securityErrorCode_ = "ERR_SYMLINK_BLOCKED";
            securityErrorMsg_ = "Blocked symlink/hardlink/reparse entry: " + WideToUtf8(rawPath);
            return E_ABORT;
        }

        auto san = testOnly_
            ? PathSanitizer::ResolveInsideDestination(destRoot_, rawPath)
            : PathSanitizer::ResolveInsideCanonicalDestination(canonDestRootWithSep_, rawPath);
        if (!san.ok()) {
            securityErrorCode_ = san.code;
            securityErrorMsg_ = "Blocked unsafe path '" + WideToUtf8(rawPath) + "': " + san.reason;
            return E_ABORT;
        }

        if (askExtractMode != szabi::ExtractAskMode::kExtract || testOnly_) {
            return S_OK;
        }

        // Skip harmless archive root marker ('.' / './' from bsdtar/GNU tar/Python tarfile).
        if (san.normalizedRelative.empty()) {
            return S_OK;
        }

        bool isDir = GetPropBool(arc_, index, szabi::PropID::kIsDir);
        if (isDir) {
            if (createdDirs_.insert(san.resolvedFullPath).second) {
                std::error_code ec;
                fs::create_directories(san.resolvedFullPath, ec);
                if (ec) return E_FAIL;
            }
            return S_OK;
        }

        std::wstring target = san.resolvedFullPath;
        if (conflictPolicy_ == "skip" && fs::exists(target)) {
            return S_OK;
        }
        if (conflictPolicy_ == "rename" && fs::exists(target)) {
            target = MakeUniqueFilePath(target);
        }

        std::wstring parentDir = fs::path(target).parent_path().wstring();
        if (!parentDir.empty() && createdDirs_.insert(parentDir).second) {
            std::error_code ec;
            fs::create_directories(parentDir, ec);
            if (ec) {
                return E_FAIL;
            }
        }

        FileOutStream* fsOut = nullptr;
        if (!FileOutStream::Create(target, &fsOut)) {
            return HRESULT_FROM_WIN32(GetLastError());
        }

        uint64_t expectedSize = GetPropUInt64(arc_, index, szabi::PropID::kSize);
        if (expectedSize >= 65536ull) {
            fsOut->Preallocate(expectedSize);
        }

        PROPVARIANT mtimeProp{};
        PropVariantInit(&mtimeProp);
        if (SUCCEEDED(arc_->GetProperty(index, szabi::PropID::kMTime, &mtimeProp)) && mtimeProp.vt == VT_FILETIME) {
            fsOut->SetModifiedTime(mtimeProp.filetime);
        }
        PropVariantClear(&mtimeProp);

        currentStream_ = fsOut;
        currentTargetFile_ = target;
        lastExtractedFile_ = target;
        *outStream = fsOut;
        fsOut->AddRef();
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE PrepareOperation(szabi::Int32) override {
        return cancelFlag_.load() ? E_ABORT : S_OK;
    }

    HRESULT STDMETHODCALLTYPE SetOperationResult(szabi::Int32 opRes) override {
        FinishCurrentFile();
        if (opRes == szabi::ExtractOpResult::kOK) {
            extractedCount_++;
        } else if (opRes == szabi::ExtractOpResult::kWrongPassword) {
            wrongPassword_ = true;
            return E_ABORT;
        } else if (opRes == szabi::ExtractOpResult::kCRCError ||
                   opRes == szabi::ExtractOpResult::kDataError ||
                   opRes == szabi::ExtractOpResult::kUnexpectedEnd ||
                   opRes == szabi::ExtractOpResult::kHeadersError ||
                   opRes == szabi::ExtractOpResult::kIsNotArc) {
            dataError_ = true;
            return E_FAIL;
        }
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE CryptoGetTextPassword(BSTR* password) override {
        passwordRequested_ = true;
        if (!password) return E_POINTER;
        if (!hasPassword_) {
            wrongPassword_ = true;
            *password = nullptr;
            return E_ABORT;
        }
        std::wstring tmp = password_.copy_wide();
        *password = SysAllocStringLen(tmp.data(), static_cast<UINT>(tmp.size()));
        WipeString(tmp);
        return *password ? S_OK : E_OUTOFMEMORY;
    }

private:
    void FinishCurrentFile() {
        if (currentStream_) {
            currentStream_->CloseNow();
            currentStream_->Release();
            currentStream_ = nullptr;
        }
        if (!currentTargetFile_.empty() && !testOnly_) {
            if (sandboxMode_) {
                if (MotwUtil::WriteSandboxMotw(currentTargetFile_)) {
                    motwApplied_ = true;
                }
            } else if (inheritMotw_ && !cachedMotw_.empty()) {
                if (MotwUtil::WriteRawMotw(currentTargetFile_, cachedMotw_)) {
                    motwApplied_ = true;
                }
            }
            currentTargetFile_.clear();
        }
    }

    std::atomic<ULONG> ref_{1};
    szabi::IInArchive* arc_ = nullptr;
    std::wstring archivePath_;
    std::wstring destRoot_;
    std::wstring canonDestRootWithSep_;
    bool testOnly_ = false;
    std::string conflictPolicy_;
    SecureStringBuffer password_;
    bool hasPassword_ = false;
    bool inheritMotw_ = true;
    bool sandboxMode_ = false;
    std::string cachedMotw_;
    std::unordered_set<std::wstring> createdDirs_;
    ProgressCallback progress_;
    std::atomic_bool& cancelFlag_;

    FileOutStream* currentStream_ = nullptr;
    std::wstring currentTargetFile_;
    std::wstring lastExtractedFile_;
    std::wstring currentRelPath_;
    uint64_t totalBytes_ = 0;
    std::chrono::steady_clock::time_point lastProgress_{};

    std::string securityErrorCode_;
    std::string securityErrorMsg_;
    bool wrongPassword_ = false;
    bool dataError_ = false;
    bool passwordRequested_ = false;
    uint32_t extractedCount_ = 0;
    bool motwApplied_ = false;
};

struct InputItem {
    std::wstring fullPath;
    std::wstring relPath;
    bool isDir = false;
    uint64_t size = 0;
    uint32_t attrib = 0;
    FILETIME ctime{};
    FILETIME atime{};
    FILETIME mtime{};
};

void CollectInputItems(const std::vector<std::wstring>& inputPaths, std::vector<InputItem>& outItems) {
    bool singleFileMode = (inputPaths.size() == 1 && !fs::is_directory(inputPaths[0]));
    for (const auto& raw : inputPaths) {
        fs::path p(raw);
        if (!fs::exists(p)) continue;

        auto pushItem = [&](const fs::path& itemPath, const std::wstring& rel) {
            WIN32_FILE_ATTRIBUTE_DATA fad{};
            if (!GetFileAttributesExW(itemPath.c_str(), GetFileExInfoStandard, &fad)) return;
            InputItem it;
            it.fullPath = itemPath.wstring();
            it.relPath = rel;
            it.isDir = (fad.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
            it.attrib = fad.dwFileAttributes;
            it.ctime = fad.ftCreationTime;
            it.atime = fad.ftLastAccessTime;
            it.mtime = fad.ftLastWriteTime;
            if (!it.isDir) {
                ULARGE_INTEGER sz{};
                sz.LowPart = fad.nFileSizeLow;
                sz.HighPart = fad.nFileSizeHigh;
                it.size = sz.QuadPart;
            }
            outItems.push_back(std::move(it));
        };

        if (fs::is_directory(p)) {
            std::wstring rootName = p.filename().wstring();
            pushItem(p, rootName);
            std::error_code ec;
            for (const auto& entry : fs::recursive_directory_iterator(p, fs::directory_options::skip_permission_denied, ec)) {
                auto rel = fs::relative(entry.path(), p.parent_path(), ec);
                if (!ec) {
                    pushItem(entry.path(), PathSanitizer::NormalizeSlashesToBackslash(rel.wstring()));
                }
            }
        } else {
            std::wstring rel = singleFileMode ? p.filename().wstring() : p.filename().wstring();
            pushItem(p, rel);
        }
    }
}

class UpdateCallback final : public szabi::IArchiveUpdateCallback,
                             public szabi::ICryptoGetTextPassword2 {
public:
    UpdateCallback(
        std::vector<InputItem> items,
        const SecureStringBuffer& password,
        ProgressCallback progress,
        std::atomic_bool& cancelFlag)
        : items_(std::move(items)),
          progress_(std::move(progress)),
          cancelFlag_(cancelFlag) {
        if (!password.empty()) {
            password_.assign(password.copy_wide());
            hasPassword_ = true;
        }
    }

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppv) override {
        if (!ppv) return E_POINTER;
        if (riid == IID_IUnknown || riid == szabi::IID_IProgress || riid == szabi::IID_IArchiveUpdateCallback) {
            *ppv = static_cast<szabi::IArchiveUpdateCallback*>(this);
            AddRef();
            return S_OK;
        }
        if (riid == szabi::IID_ICryptoGetTextPassword2) {
            *ppv = static_cast<szabi::ICryptoGetTextPassword2*>(this);
            AddRef();
            return S_OK;
        }
        *ppv = nullptr;
        return E_NOINTERFACE;
    }

    ULONG STDMETHODCALLTYPE AddRef() override { return ++ref_; }
    ULONG STDMETHODCALLTYPE Release() override {
        ULONG r = --ref_;
        if (r == 0) delete this;
        return r;
    }

    HRESULT STDMETHODCALLTYPE SetTotal(szabi::UInt64 total) override {
        totalBytes_ = total;
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE SetCompleted(const szabi::UInt64* completeValue) override {
        if (cancelFlag_.load()) return E_ABORT;
        if (completeValue && progress_) {
            auto now = std::chrono::steady_clock::now();
            if (now - lastProgress_ >= std::chrono::milliseconds(80) || *completeValue >= totalBytes_) {
                lastProgress_ = now;
                ProgressInfo info;
                info.completedBytes = *completeValue;
                info.totalBytes = totalBytes_;
                info.percent = totalBytes_ > 0
                    ? static_cast<int>(std::min<uint64_t>(100, (*completeValue * 100) / totalBytes_))
                    : 0;
                info.currentFile = currentFile_;
                progress_(info);
            }
        }
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE GetUpdateItemInfo(szabi::UInt32, szabi::Int32* newData, szabi::Int32* newProperties, szabi::UInt32* indexInArchive) override {
        if (newData) *newData = 1;
        if (newProperties) *newProperties = 1;
        if (indexInArchive) *indexInArchive = static_cast<szabi::UInt32>(-1);
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE GetProperty(szabi::UInt32 index, PROPID propID, PROPVARIANT* value) override {
        PropVariantInit(value);
        if (index >= items_.size()) return E_INVALIDARG;
        const auto& it = items_[index];
        switch (propID) {
            case szabi::PropID::kPath:
                value->vt = VT_BSTR;
                value->bstrVal = SysAllocString(it.relPath.c_str());
                break;
            case szabi::PropID::kIsDir:
                value->vt = VT_BOOL;
                value->boolVal = it.isDir ? VARIANT_TRUE : VARIANT_FALSE;
                break;
            case szabi::PropID::kSize:
                value->vt = VT_UI8;
                value->uhVal.QuadPart = it.isDir ? 0 : it.size;
                break;
            case szabi::PropID::kAttrib:
                value->vt = VT_UI4;
                value->ulVal = it.attrib;
                break;
            case szabi::PropID::kCTime:
                value->vt = VT_FILETIME;
                value->filetime = it.ctime;
                break;
            case szabi::PropID::kATime:
                value->vt = VT_FILETIME;
                value->filetime = it.atime;
                break;
            case szabi::PropID::kMTime:
                value->vt = VT_FILETIME;
                value->filetime = it.mtime;
                break;
            default:
                break;
        }
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE GetStream(szabi::UInt32 index, szabi::ISequentialInStream** inStream) override {
        if (cancelFlag_.load()) return E_ABORT;
        *inStream = nullptr;
        if (index >= items_.size()) return E_INVALIDARG;
        const auto& it = items_[index];
        currentFile_ = it.relPath;
        if (it.isDir) return S_OK;

        FileInStream* s = nullptr;
        if (!FileInStream::Open(it.fullPath, &s)) {
            return HRESULT_FROM_WIN32(GetLastError());
        }
        *inStream = s;
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE SetOperationResult(szabi::Int32) override {
        return cancelFlag_.load() ? E_ABORT : S_OK;
    }

    HRESULT STDMETHODCALLTYPE CryptoGetTextPassword2(szabi::Int32* passwordIsDefined, BSTR* password) override {
        if (passwordIsDefined) *passwordIsDefined = hasPassword_ ? 1 : 0;
        if (!password) return E_POINTER;
        if (!hasPassword_) {
            *password = nullptr;
            return S_OK;
        }
        std::wstring tmp = password_.copy_wide();
        *password = SysAllocStringLen(tmp.data(), static_cast<UINT>(tmp.size()));
        WipeString(tmp);
        return *password ? S_OK : E_OUTOFMEMORY;
    }

private:
    std::atomic<ULONG> ref_{1};
    std::vector<InputItem> items_;
    SecureStringBuffer password_;
    bool hasPassword_ = false;
    ProgressCallback progress_;
    std::atomic_bool& cancelFlag_;
    uint64_t totalBytes_ = 0;
    std::wstring currentFile_;
    std::chrono::steady_clock::time_point lastProgress_{};
};

std::wstring GetExeDirectory() {
    wchar_t buf[MAX_PATH]{};
    DWORD n = GetModuleFileNameW(nullptr, buf, MAX_PATH);
    if (n == 0) return L".";
    return fs::path(std::wstring(buf, n)).parent_path().wstring();
}

std::string LowerAscii(std::string s) {
    std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) {
        return static_cast<char>(std::tolower(c));
    });
    return s;
}

bool HasExtensionInsensitive(const std::wstring& path, const std::wstring& extWithDot) {
    std::wstring lower = PathSanitizer::ToLowerInvariant(path);
    std::wstring ext = PathSanitizer::ToLowerInvariant(extWithDot);
    return lower.size() >= ext.size() && lower.compare(lower.size() - ext.size(), ext.size(), ext) == 0;
}

bool IsMultiVolumeFilename(const std::wstring& path) {
    std::wstring lower = PathSanitizer::ToLowerInvariant(path);
    if (HasExtensionInsensitive(lower, L".001") || HasExtensionInsensitive(lower, L".002")) return true;
    if (lower.find(L".part") != std::wstring::npos && HasExtensionInsensitive(lower, L".rar")) return true;
    if (HasExtensionInsensitive(lower, L".r00") || HasExtensionInsensitive(lower, L".z01")) return true;
    return false;
}

std::string ReadOnlyReasonForFormat(const std::string& fmtLower, bool isMultiVolume) {
    if (isMultiVolume) return "Multi-volume archives are read-only in QuickArc.";
    if (fmtLower == "rar" || fmtLower == "rar5") return "RAR archives are read-only (D1=A compliance).";
    if (fmtLower == "iso" || fmtLower == "udf") return "ISO/UDF disk images are read-only.";
    return {};
}

} // namespace

SevenZipEngine::SevenZipEngine(const std::wstring& dllPath) {
    LoadDll(dllPath);
}

SevenZipEngine::~SevenZipEngine() {
    if (module_) {
        FreeLibrary(module_);
        module_ = nullptr;
    }
}

bool SevenZipEngine::LoadDll(const std::wstring& explicitPath) {
    std::vector<std::wstring> candidates;
    if (!explicitPath.empty()) {
        candidates.push_back(explicitPath);
    } else {
        candidates.push_back((fs::path(GetExeDirectory()) / L"7z.dll").wstring());
    }

    for (const auto& c : candidates) {
        if (!fs::exists(c)) continue;
        module_ = LoadLibraryW(c.c_str());
        if (module_) break;
    }
    if (!module_) {
        loadError_ = "Failed to load 7z.dll beside ArchiveHelper.exe.";
        return false;
    }

    createObject_ = reinterpret_cast<szabi::FnCreateObject>(GetProcAddress(module_, "CreateObject"));
    getNumberOfFormats_ = reinterpret_cast<szabi::FnGetNumberOfFormats>(GetProcAddress(module_, "GetNumberOfFormats"));
    getHandlerProperty2_ = reinterpret_cast<szabi::FnGetHandlerProperty2>(GetProcAddress(module_, "GetHandlerProperty2"));
    if (!createObject_ || !getNumberOfFormats_ || !getHandlerProperty2_) {
        loadError_ = "7z.dll is missing required COM exports.";
        FreeLibrary(module_);
        module_ = nullptr;
        return false;
    }

    szabi::UInt32 numFormats = 0;
    if (FAILED(getNumberOfFormats_(&numFormats))) {
        loadError_ = "GetNumberOfFormats failed.";
        return false;
    }

    for (szabi::UInt32 i = 0; i < numFormats; ++i) {
        FormatDescriptor desc;
        PROPVARIANT prop{};

        PropVariantInit(&prop);
        if (SUCCEEDED(getHandlerProperty2_(i, szabi::HandlerPropID::kName, &prop)) &&
            prop.vt == VT_BSTR && prop.bstrVal) {
            desc.name = WideToUtf8(std::wstring(prop.bstrVal, SysStringLen(prop.bstrVal)));
        }
        PropVariantClear(&prop);

        PropVariantInit(&prop);
        bool hasGuid = false;
        if (SUCCEEDED(getHandlerProperty2_(i, szabi::HandlerPropID::kClassID, &prop)) &&
            prop.vt == VT_BSTR && prop.bstrVal && SysStringByteLen(prop.bstrVal) == sizeof(GUID)) {
            std::memcpy(&desc.classId, prop.bstrVal, sizeof(GUID));
            hasGuid = true;
        }
        PropVariantClear(&prop);

        PropVariantInit(&prop);
        if (SUCCEEDED(getHandlerProperty2_(i, szabi::HandlerPropID::kExtension, &prop)) &&
            prop.vt == VT_BSTR && prop.bstrVal) {
            std::wistringstream iss(std::wstring(prop.bstrVal, SysStringLen(prop.bstrVal)));
            std::wstring ext;
            while (iss >> ext) {
                desc.extensions.push_back(PathSanitizer::ToLowerInvariant(ext));
            }
        }
        PropVariantClear(&prop);

        PropVariantInit(&prop);
        if (SUCCEEDED(getHandlerProperty2_(i, szabi::HandlerPropID::kUpdate, &prop)) && prop.vt == VT_BOOL) {
            desc.canUpdate = (prop.boolVal != VARIANT_FALSE);
        }
        PropVariantClear(&prop);

        if (hasGuid && !desc.name.empty()) {
            formats_.push_back(std::move(desc));
        }
    }
    return !formats_.empty();
}

const FormatDescriptor* SevenZipEngine::FindFormatByExtension(const std::wstring& filePath) const {
    std::wstring ext = fs::path(filePath).extension().wstring();
    if (!ext.empty() && ext[0] == L'.') ext.erase(ext.begin());
    ext = PathSanitizer::ToLowerInvariant(ext);
    if (ext == L"001") {
        // Look at inner extension before .001 (e.g. foo.7z.001)
        std::wstring stemExt = fs::path(fs::path(filePath).stem()).extension().wstring();
        if (!stemExt.empty() && stemExt[0] == L'.') stemExt.erase(stemExt.begin());
        if (!stemExt.empty()) ext = PathSanitizer::ToLowerInvariant(stemExt);
    }
    for (const auto& f : formats_) {
        for (const auto& fe : f.extensions) {
            if (fe == ext) return &f;
        }
    }
    return nullptr;
}

const FormatDescriptor* SevenZipEngine::FindFormatByName(const std::string& formatName) const {
    std::string target = LowerAscii(formatName);
    if (target == "gz") target = "gzip";
    if (target == "bz2") target = "bzip2";
    if (target == "zst") target = "zstd";
    for (const auto& f : formats_) {
        if (LowerAscii(f.name) == target) return &f;
    }
    return nullptr;
}

std::vector<const FormatDescriptor*> SevenZipEngine::GetCandidateFormats(const std::wstring& filePath) const {
    std::vector<const FormatDescriptor*> out;
    if (auto* byExt = FindFormatByExtension(filePath)) {
        out.push_back(byExt);
    }
    // Common fallbacks (handles misnamed archives like .zip that's actually 7z or rar5)
    static const char* kCommon[] = { "7z", "zip", "rar5", "rar", "tar", "zstd", "gzip", "bzip2", "xz", "iso" };
    for (const char* name : kCommon) {
        if (auto* f = FindFormatByName(name)) {
            if (std::find(out.begin(), out.end(), f) == out.end()) {
                out.push_back(f);
            }
        }
    }
    return out;
}

ProbeResult SevenZipEngine::Probe(const std::wstring& archivePath) {
    ProbeResult res;
    if (!IsLoaded()) {
        res.code = "ERR_ENGINE_CRASH";
        res.errorMessage = loadError_;
        return res;
    }
    if (!fs::exists(archivePath)) {
        res.code = "ERR_FILE_NOT_FOUND";
        res.errorMessage = "Archive file not found.";
        return res;
    }

    auto candidates = GetCandidateFormats(archivePath);
    for (const auto* fmt : candidates) {
        szabi::IInArchive* arc = nullptr;
        if (FAILED(createObject_(&fmt->classId, &szabi::IID_IInArchive, reinterpret_cast<void**>(&arc))) || !arc) {
            continue;
        }
        szabi::IInStream* stream = nullptr;
        bool isMultiVolSeq = false;
        if (!OpenArchiveInStream(archivePath, &stream, isMultiVolSeq)) {
            arc->Release();
            res.code = "ERR_FILE_NOT_FOUND";
            res.errorMessage = "Cannot open archive file.";
            return res;
        }

        auto* cb = new OpenCallback(archivePath, nullptr);
        szabi::UInt64 maxCheck = 4ull * 1024ull * 1024ull;
        HRESULT hr = arc->Open(stream, &maxCheck, cb);
        bool askedPwd = cb->PasswordRequested();
        cb->Release();
        stream->Release();

        if (hr == S_OK) {
            szabi::UInt32 numItems = 0;
            arc->GetNumberOfItems(&numItems);
            uint64_t totalSize = 0;
            bool anyEncrypted = false;
            for (szabi::UInt32 i = 0; i < numItems; ++i) {
                totalSize += GetPropUInt64(arc, i, szabi::PropID::kSize);
                if (GetPropBool(arc, i, szabi::PropID::kEncrypted)) anyEncrypted = true;
            }
            bool multiVol = isMultiVolSeq ||
                            IsMultiVolumeFilename(archivePath) ||
                            GetArchiveBool(arc, szabi::PropID::kArcIsVolume) ||
                            GetArchiveUInt64(arc, szabi::PropID::kNumVolumes) > 1;
            bool solid = GetArchiveBool(arc, szabi::PropID::kSolid);
            res.ok = true;
            res.code = "OK";
            res.format = fmt->name;
            res.isEncrypted = anyEncrypted || askedPwd;
            res.isMultiVolume = multiVol;
            res.isSolid = solid;
            res.entryCount = numItems;
            res.totalUncompressedBytes = totalSize;
            res.smartLayout = ComputeSmartLayout(arc, numItems);
            res.suggestedFolderName = PathSanitizer::MakeSafeFolderName(
                StripKnownArchiveExtensions(fs::path(archivePath).filename().wstring()));
            res.readOnlyReason = ReadOnlyReasonForFormat(LowerAscii(fmt->name), multiVol);
            if (!multiVol && LowerAscii(fmt->name) == "zip") {
                res.comment = ZipTools::ReadZipComment(archivePath);
            }
            if (res.comment.empty()) {
                res.comment = GetArchiveString(arc, szabi::PropID::kComment);
            }
            arc->Close();
            arc->Release();
            return res;
        }

        arc->Release();
        if (askedPwd) {
            // Encrypted headers (e.g. 7z -mhe=on or RAR5 -hp)
            bool multiVol = IsMultiVolumeFilename(archivePath);
            res.ok = true;
            res.code = "OK";
            res.format = fmt->name;
            res.isEncrypted = true;
            res.isMultiVolume = multiVol;
            res.suggestedFolderName = PathSanitizer::MakeSafeFolderName(
                StripKnownArchiveExtensions(fs::path(archivePath).filename().wstring()));
            res.readOnlyReason = ReadOnlyReasonForFormat(LowerAscii(fmt->name), multiVol);
            return res;
        }
    }

    if (UnRarFallback::IsRarExtension(archivePath) && unRarFallback_.IsAvailable()) {
        return unRarFallback_.Probe(archivePath);
    }

    res.code = "ERR_FORMAT_UNSUPPORTED";
    res.errorMessage = "Unsupported or corrupted archive format.";
    return res;
}

ListResult SevenZipEngine::List(const std::wstring& archivePath, const std::vector<SecureStringBuffer>& passwords) {
    ListResult res;
    if (!IsLoaded()) {
        res.code = "ERR_ENGINE_CRASH";
        res.errorMessage = loadError_;
        return res;
    }
    if (!fs::exists(archivePath)) {
        res.code = "ERR_FILE_NOT_FOUND";
        res.errorMessage = "Archive file not found.";
        return res;
    }

    // Try no-password first, then each candidate password.
    std::vector<std::optional<std::wstring>> attempts;
    attempts.push_back(std::nullopt);
    for (const auto& p : passwords) {
        if (!p.empty()) attempts.push_back(p.copy_wide());
    }

    auto candidates = GetCandidateFormats(archivePath);
    bool sawPasswordError = false;

    for (size_t ai = 0; ai < attempts.size(); ++ai) {
        const std::wstring* pwdPtr = attempts[ai].has_value() ? &(*attempts[ai]) : nullptr;
        for (const auto* fmt : candidates) {
            szabi::IInArchive* arc = nullptr;
            if (FAILED(createObject_(&fmt->classId, &szabi::IID_IInArchive, reinterpret_cast<void**>(&arc))) || !arc) {
                continue;
            }
            szabi::IInStream* stream = nullptr;
            bool isMv = false;
            if (!OpenArchiveInStream(archivePath, &stream, isMv)) {
                arc->Release();
                res.code = "ERR_FILE_NOT_FOUND";
                res.errorMessage = "Cannot open archive file.";
                goto cleanup;
            }
            auto* cb = new OpenCallback(archivePath, pwdPtr);
            szabi::UInt64 maxCheck = 4ull * 1024ull * 1024ull;
            HRESULT hr = arc->Open(stream, &maxCheck, cb);
            bool askedPwd = cb->PasswordRequested();
            cb->Release();
            stream->Release();

            if (hr == S_OK) {
                szabi::UInt32 numItems = 0;
                arc->GetNumberOfItems(&numItems);
                std::vector<std::wstring> relPaths;
                relPaths.reserve(numItems);
                for (szabi::UInt32 i = 0; i < numItems; ++i) {
                    ArchiveEntry e;
                    e.entryIndex = i;
                    e.path = GetPropString(arc, i, szabi::PropID::kPath);
                    if (e.path.empty()) {
                        e.path = StripKnownArchiveExtensions(fs::path(archivePath).filename().wstring());
                    }
                    e.size = GetPropUInt64(arc, i, szabi::PropID::kSize);
                    e.packedSize = GetPropUInt64(arc, i, szabi::PropID::kPackSize);
                    e.crc32 = GetPropUInt32(arc, i, szabi::PropID::kCRC);
                    e.mtimeUtc = GetPropMTimeIso(arc, i);
                    e.isDir = GetPropBool(arc, i, szabi::PropID::kIsDir);
                    e.isEncrypted = GetPropBool(arc, i, szabi::PropID::kEncrypted);
                    e.isSymlink = IsEntrySymlink(arc, i);

                    if (e.isSymlink) {
                        e.safetyFlag = "ERR_SYMLINK_BLOCKED";
                    } else {
                        auto san = PathSanitizer::ValidateRelativeEntryPath(e.path);
                        e.safetyFlag = san.ok() ? "OK" : san.code;
                        if (san.ok()) relPaths.push_back(san.normalizedRelative);
                    }
                    res.entries.push_back(std::move(e));
                }
                res.caseCollisions = PathSanitizer::DetectCaseCollisions(relPaths);
                res.ok = true;
                res.code = "OK";
                if (ai > 0) res.matchedPasswordIndex = static_cast<int>(ai - 1);
                arc->Close();
                arc->Release();
                goto cleanup;
            }
            arc->Release();
            if (askedPwd) sawPasswordError = true;
        }
    }

    if (sawPasswordError) {
        res.code = "ERR_BAD_PASSWORD";
        res.errorMessage = "Archive headers require a valid password.";
    } else if (UnRarFallback::IsRarExtension(archivePath) && unRarFallback_.IsAvailable()) {
        for (auto& a : attempts) { if (a.has_value()) WipeString(*a); }
        return unRarFallback_.List(archivePath, passwords);
    } else {
        res.code = "ERR_FORMAT_UNSUPPORTED";
        res.errorMessage = "Unsupported or corrupted archive format.";
    }

cleanup:
    for (auto& a : attempts) {
        if (a.has_value()) WipeString(*a);
    }
    return res;
}

namespace {

void ApplyOutArchiveProperties(
    szabi::IOutArchive* outArc,
    const std::string& fmtLower,
    const std::string& level,
    bool encryptHeaders,
    bool hasPassword,
    const std::string& zipEncryption,
    bool solid,
    uint32_t threads) {
    szabi::ISetProperties* setProps = nullptr;
    if (FAILED(outArc->QueryInterface(szabi::IID_ISetProperties, reinterpret_cast<void**>(&setProps))) || !setProps) {
        return;
    }

    auto makeU32 = [](ULONG v) {
        PROPVARIANT p{};
        PropVariantInit(&p);
        p.vt = VT_UI4;
        p.ulVal = v;
        return p;
    };
    auto makeBool = [](bool v) {
        PROPVARIANT p{};
        PropVariantInit(&p);
        p.vt = VT_BOOL;
        p.boolVal = v ? VARIANT_TRUE : VARIANT_FALSE;
        return p;
    };
    auto makeStr = [](const wchar_t* s) {
        PROPVARIANT p{};
        PropVariantInit(&p);
        p.vt = VT_BSTR;
        p.bstrVal = SysAllocString(s);
        return p;
    };
    auto clearAll = [](std::vector<PROPVARIANT>& vals) {
        for (auto& v : vals) PropVariantClear(&v);
        vals.clear();
    };

    if (fmtLower == "tar") {
        // Single SetProperties call ONLY: a second call invokes Init() inside 7z.dll TarHandlerOut
        // and resets m=pax back to GNU tar without UTF-8 PAX headers.
        const wchar_t* nPax[1] = { L"m" };
        PROPVARIANT vPax[1]{};
        vPax[0] = makeStr(L"pax");
        HRESULT paxHr = setProps->SetProperties(nPax, vPax, 1);
        PropVariantClear(&vPax[0]);
        if (FAILED(paxHr)) {
            vPax[0] = makeStr(L"posix");
            setProps->SetProperties(nPax, vPax, 1);
            PropVariantClear(&vPax[0]);
        }
        setProps->Release();
        return;
    }

    ULONG xLevel = 5;
    if (level == "store") xLevel = 0;
    else if (level == "fast") xLevel = 1;
    else if (level == "ultra") xLevel = 9;

    std::vector<const wchar_t*> names;
    std::vector<PROPVARIANT> vals;

    if (fmtLower == "zip") {
        names.push_back(L"x");  vals.push_back(makeU32(xLevel));
        names.push_back(L"mt"); vals.push_back(makeU32(threads));
        names.push_back(L"mm"); vals.push_back(makeStr(L"Deflate"));
        names.push_back(L"cu"); vals.push_back(makeBool(true)); // UTF-8 filenames for cross-platform interop
        if (hasPassword && LowerAscii(zipEncryption) == "aes256") {
            names.push_back(L"em"); vals.push_back(makeStr(L"AES256"));
        }
    } else if (fmtLower == "7z") {
        names.push_back(L"x");  vals.push_back(makeU32(xLevel));
        names.push_back(L"mt"); vals.push_back(makeU32(threads));
        if (!solid || level == "store") {
            names.push_back(L"s"); vals.push_back(makeBool(false));
        } else if (level == "fast") {
            names.push_back(L"s"); vals.push_back(makeStr(L"64m"));
        }
        if (encryptHeaders && hasPassword) {
            names.push_back(L"he"); vals.push_back(makeBool(true));
        }
    } else if (fmtLower == "wim") {
        // WIM uses its own clean default flags (no x=9 LZMA error).
        setProps->Release();
        return;
    } else if (fmtLower == "zstd" || fmtLower == "zst") {
        ULONG zLevel = 3;
        if (level == "store" || level == "fast") zLevel = 1;
        else if (level == "ultra") zLevel = 19;
        names.push_back(L"x");  vals.push_back(makeU32(zLevel));
        names.push_back(L"mt"); vals.push_back(makeU32(threads));
    } else if (fmtLower == "xz" || fmtLower == "bzip2") {
        ULONG cLevel = (xLevel == 0) ? 1 : xLevel;
        names.push_back(L"x");  vals.push_back(makeU32(cLevel));
        names.push_back(L"mt"); vals.push_back(makeU32(threads));
    } else {
        ULONG gLevel = (xLevel == 0) ? 1 : xLevel;
        names.push_back(L"x"); vals.push_back(makeU32(gLevel));
    }

    HRESULT hr = setProps->SetProperties(names.data(), vals.data(), static_cast<szabi::UInt32>(names.size()));
    clearAll(vals);

    if (FAILED(hr)) {
        // Safe fallback: apply only compression level (and header encryption for 7z).
        names.clear();
        ULONG fbLevel = (fmtLower == "zstd" || fmtLower == "zst")
            ? ((level == "store" || level == "fast") ? 1u : (level == "ultra" ? 19u : 3u))
            : ((fmtLower == "gzip" && xLevel == 0) ? 1u : xLevel);
        names.push_back(L"x"); vals.push_back(makeU32(fbLevel));
        if (encryptHeaders && fmtLower == "7z" && hasPassword) {
            names.push_back(L"he"); vals.push_back(makeBool(true));
        }
        setProps->SetProperties(names.data(), vals.data(), static_cast<szabi::UInt32>(names.size()));
        clearAll(vals);
    }

    setProps->Release();
}

} // namespace

ExtractResult SevenZipEngine::Extract(const ExtractRequest& req, ProgressCallback progress, std::atomic_bool& cancelFlag) {
    return ExtractInternal(req, L"", L"", true, progress, cancelFlag);
}

ExtractResult SevenZipEngine::ExtractInternal(
    const ExtractRequest& req,
    const std::wstring& outerArchiveForMotw,
    const std::wstring& suggestedFolderOverride,
    bool allowCompoundUnwrap,
    ProgressCallback progress,
    std::atomic_bool& cancelFlag) {
    ExtractResult res;
    if (!IsLoaded()) {
        res.code = "ERR_ENGINE_CRASH";
        res.errorMessage = loadError_;
        return res;
    }
    if (!fs::exists(req.archivePath)) {
        res.code = "ERR_FILE_NOT_FOUND";
        res.errorMessage = "Archive file not found.";
        return res;
    }

    // Single-open path: discover format + open archive + compute smart layout on the SAME handle.
    std::vector<std::optional<std::wstring>> attempts;
    attempts.push_back(std::nullopt);
    for (const auto& p : req.passwords) {
        if (!p.empty()) attempts.push_back(p.copy_wide());
    }

    auto candidates = GetCandidateFormats(req.archivePath);
    const uint32_t hwThreads = GetHardwareThreads();
    bool sawBadPwd = false;
    bool openedAnyFormat = false;
    std::wstring motwSrc = outerArchiveForMotw.empty() ? req.archivePath : outerArchiveForMotw;

    for (size_t ai = 0; ai < attempts.size(); ++ai) {
        if (cancelFlag.load()) {
            res.code = "ERR_CANCELLED";
            res.errorMessage = "Operation cancelled.";
            break;
        }
        const std::wstring* pwdPtr = attempts[ai].has_value() ? &(*attempts[ai]) : nullptr;

        for (const auto* fmt : candidates) {
            szabi::IInArchive* arc = nullptr;
            if (FAILED(createObject_(&fmt->classId, &szabi::IID_IInArchive, reinterpret_cast<void**>(&arc))) || !arc) {
                continue;
            }
            szabi::IInStream* stream = nullptr;
            bool isMv = false;
            if (!OpenArchiveInStream(req.archivePath, &stream, isMv)) {
                arc->Release();
                res.code = "ERR_FILE_NOT_FOUND";
                res.errorMessage = "Cannot open archive file.";
                goto cleanup;
            }

            auto* openCb = new OpenCallback(req.archivePath, pwdPtr);
            szabi::UInt64 maxCheck = 4ull * 1024ull * 1024ull;
            HRESULT openHr = arc->Open(stream, &maxCheck, openCb);
            bool openAskedPwd = openCb->PasswordRequested();
            openCb->Release();
            stream->Release();

            if (openHr != S_OK) {
                arc->Release();
                if (openAskedPwd) {
                    sawBadPwd = true;
                    openedAnyFormat = true;
                    break; // Retry with next password candidate
                }
                continue; // Try next format candidate
            }

            openedAnyFormat = true;
            ApplyInArchiveThreadProperty(arc, hwThreads);

            szabi::UInt32 numItems = 0;
            arc->GetNumberOfItems(&numItems);

            // Transparent compound-tar unwrap (.tar.zst, .tzst, .tar.gz, .tgz, .tar.bz2, .tbz2, .tar.xz, .txz)
            std::string fmtLower = LowerAscii(fmt->name);
            bool isOuterStreamFmt = (fmtLower == "zstd" || fmtLower == "gzip" || fmtLower == "bzip2" || fmtLower == "xz");
            if (allowCompoundUnwrap && req.entryIndices.empty() && isOuterStreamFmt &&
                numItems == 1 && HasCompoundTarExtension(req.archivePath)) {
                fs::path tmpDir = fs::temp_directory_path() / L"QuickArcTarTmp";
                std::error_code tec;
                fs::create_directories(tmpDir, tec);
                static std::atomic<uint64_t> tmpSeq{0};
                std::wstring uniqueDir = (tmpDir / (std::to_wstring(GetCurrentProcessId()) + L"_" + std::to_wstring(++tmpSeq))).wstring();
                fs::create_directories(uniqueDir, tec);

                struct TempDirGuard {
                    std::wstring dir;
                    ~TempDirGuard() { std::error_code ec; fs::remove_all(dir, ec); }
                } guard{ uniqueDir };

                auto* outerCb = new ExtractCallback(
                    arc, req.archivePath, uniqueDir, false, "overwrite",
                    pwdPtr, false, false, progress, cancelFlag);
                HRESULT extHr = arc->Extract(nullptr, static_cast<szabi::UInt32>(-1), 0, outerCb);
                std::string secCode = outerCb->SecurityErrorCode();
                std::string secMsg = outerCb->SecurityErrorMessage();
                bool dataErr = outerCb->DataError();
                std::wstring innerTarPath = outerCb->LastExtractedFile();
                outerCb->Release();
                arc->Close();
                arc->Release();

                if (!secCode.empty()) {
                    res.code = secCode;
                    res.errorMessage = secMsg;
                    goto cleanup;
                }
                if (cancelFlag.load()) {
                    res.code = "ERR_CANCELLED";
                    res.errorMessage = "Operation cancelled.";
                    goto cleanup;
                }
                if (extHr != S_OK || dataErr || innerTarPath.empty() || !fs::exists(innerTarPath)) {
                    res.code = dataErr ? "ERR_ARCHIVE_CORRUPT" : "ERR_ENGINE_CRASH";
                    res.errorMessage = "Failed to decompress outer stream of compound tar archive.";
                    goto cleanup;
                }

                ExtractRequest innerReq;
                innerReq.archivePath = innerTarPath;
                innerReq.destDir = req.destDir;
                innerReq.mode = req.mode;
                innerReq.conflictPolicy = req.conflictPolicy;
                innerReq.inheritMotw = req.inheritMotw;
                innerReq.sandboxMode = req.sandboxMode;
                std::wstring origFolder = PathSanitizer::MakeSafeFolderName(
                    StripKnownArchiveExtensions(fs::path(req.archivePath).filename().wstring()));
                res = ExtractInternal(innerReq, req.archivePath, origFolder, false, progress, cancelFlag);
                goto cleanup;
            }

            std::wstring resolvedDest = req.destDir;
            if (req.mode == "to_folder" || req.mode == "smart") {
                std::string layout = ComputeSmartLayout(arc, numItems);
                if (req.mode == "to_folder" || layout == "multi_root") {
                    std::wstring folderName = !suggestedFolderOverride.empty()
                        ? suggestedFolderOverride
                        : PathSanitizer::MakeSafeFolderName(
                            StripKnownArchiveExtensions(fs::path(req.archivePath).filename().wstring()));
                    resolvedDest = (fs::path(req.destDir) / folderName).wstring();
                }
            }
            std::error_code ec;
            fs::create_directories(resolvedDest, ec);
            if (ec) {
                arc->Close();
                arc->Release();
                res.code = "ERR_FILE_LOCKED";
                res.errorMessage = "Cannot create destination directory.";
                goto cleanup;
            }

            auto* extCb = new ExtractCallback(
                arc, req.archivePath, resolvedDest, false, req.conflictPolicy,
                pwdPtr, req.inheritMotw, req.sandboxMode, progress, cancelFlag, motwSrc);

            const szabi::UInt32* indicesPtr = req.entryIndices.empty() ? nullptr : req.entryIndices.data();
            szabi::UInt32 numIndices = req.entryIndices.empty()
                ? static_cast<szabi::UInt32>(-1)
                : static_cast<szabi::UInt32>(req.entryIndices.size());

            HRESULT extHr = arc->Extract(indicesPtr, numIndices, 0, extCb);
            std::string secCode = extCb->SecurityErrorCode();
            std::string secMsg = extCb->SecurityErrorMessage();
            bool wrongPwd = extCb->WrongPassword() || (extCb->PasswordRequested() && (extHr != S_OK || extCb->DataError()));
            bool dataErr = extCb->DataError();
            uint32_t count = extCb->ExtractedCount();
            bool motw = extCb->MotwApplied();
            extCb->Release();
            arc->Close();
            arc->Release();

            if (!secCode.empty()) {
                res.code = secCode;
                res.errorMessage = secMsg;
                goto cleanup;
            }
            if (cancelFlag.load()) {
                res.code = "ERR_CANCELLED";
                res.errorMessage = "Operation cancelled.";
                goto cleanup;
            }
            if (extHr == S_OK && !dataErr && !wrongPwd) {
                res.ok = true;
                res.code = "OK";
                res.extractedCount = count;
                res.resolvedOutputDir = resolvedDest;
                res.motwApplied = motw;
                if (ai > 0) res.matchedPasswordIndex = static_cast<int>(ai - 1);
                goto cleanup;
            }
            if (wrongPwd) {
                sawBadPwd = true;
                break; // Try next password candidate
            }
            res.code = dataErr ? "ERR_ARCHIVE_CORRUPT" : "ERR_ENGINE_CRASH";
            res.errorMessage = "Extraction failed.";
            goto cleanup;
        }
        // Only lock to next candidate password if we saw a password error on a valid format.
        if (!sawBadPwd && !openedAnyFormat) {
            break;
        }
        sawBadPwd = true;
    }

    if (!res.ok && res.code == "OK") {
        if (sawBadPwd) {
            res.code = "ERR_BAD_PASSWORD";
            res.errorMessage = "Password required or incorrect.";
        } else if (!openedAnyFormat) {
            res.code = "ERR_FORMAT_UNSUPPORTED";
            res.errorMessage = "Unsupported or corrupted archive format.";
        } else {
            res.code = "ERR_ENGINE_CRASH";
            res.errorMessage = "Extraction failed.";
        }
    }

cleanup:
    for (auto& a : attempts) {
        if (a.has_value()) WipeString(*a);
    }
    if (!res.ok && allowCompoundUnwrap &&
        (res.code == "ERR_FORMAT_UNSUPPORTED" || res.code == "ERR_ARCHIVE_CORRUPT" || res.code == "ERR_ENGINE_CRASH") &&
        UnRarFallback::IsRarExtension(req.archivePath) && unRarFallback_.IsAvailable()) {
        return unRarFallback_.Extract(req, progress, cancelFlag);
    }
    return res;
}

CreateResult SevenZipEngine::CreateSingleStage(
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
    std::atomic_bool& cancelFlag) {
    CreateResult res;
    std::vector<InputItem> items;
    CollectInputItems(inputPaths, items);
    if (items.empty()) {
        res.code = "ERR_FILE_NOT_FOUND";
        res.errorMessage = "No valid input files found.";
        return res;
    }

    szabi::IOutArchive* outArc = nullptr;
    if (FAILED(createObject_(&fmt.classId, &szabi::IID_IOutArchive, reinterpret_cast<void**>(&outArc))) || !outArc) {
        res.code = "ERR_FORMAT_UNSUPPORTED";
        res.errorMessage = "Target format does not support archive creation.";
        return res;
    }

    uint32_t hwThreads = GetHardwareThreads();
    uint32_t threads = (threadCount > 0) ? std::min(threadCount, hwThreads) : hwThreads;
    std::string fmtLower = LowerAscii(fmt.name);
    ApplyOutArchiveProperties(outArc, fmtLower, level, encryptHeaders, !password.empty(), zipEncryption, solid, threads);

    std::error_code ec;
    auto parent = fs::path(outputPath).parent_path();
    if (!parent.empty()) fs::create_directories(parent, ec);

    bool useSplit = (volumeSizeBytes > 0);
    FileOutStream* singleOut = nullptr;
    MultiVolumeOutStream* multiOut = nullptr;
    szabi::IOutStream* outStream = nullptr;

    if (useSplit) {
        multiOut = new MultiVolumeOutStream(outputPath, volumeSizeBytes);
        outStream = multiOut;
    } else {
        if (!FileOutStream::Create(outputPath, &singleOut)) {
            outArc->Release();
            res.code = "ERR_FILE_LOCKED";
            res.errorMessage = "Cannot create output archive file.";
            return res;
        }
        outStream = singleOut;
    }

    auto* cb = new UpdateCallback(items, password, progress, cancelFlag);
    HRESULT hr = outArc->UpdateItems(outStream, static_cast<szabi::UInt32>(items.size()), cb);
    cb->Release();

    uint32_t volCount = 1;
    uint64_t totalBytes = 0;
    std::wstring finalOutPath = outputPath;
    if (useSplit) {
        multiOut->CloseNow();
        volCount = multiOut->VolumeCount();
        totalBytes = multiOut->TotalBytes();
        finalOutPath = multiOut->FirstVolumePath();
    } else {
        singleOut->CloseNow();
        totalBytes = fs::file_size(outputPath, ec);
    }

    if (cancelFlag.load() || FAILED(hr)) {
        if (useSplit) multiOut->CleanupAll();
        else fs::remove(outputPath, ec);
        outStream->Release();
        outArc->Release();
        res.code = cancelFlag.load() ? "ERR_CANCELLED" : "ERR_ENGINE_CRASH";
        res.errorMessage = cancelFlag.load() ? "Operation cancelled." : "Archive creation failed.";
        return res;
    }

    outStream->Release();
    outArc->Release();

    res.ok = true;
    res.code = "OK";
    res.outputPath = finalOutPath;
    res.entryCount = static_cast<uint32_t>(items.size());
    res.archiveBytes = totalBytes;
    res.volumeCount = volCount;
    return res;
}

namespace {

bool WritePipeAll(MemoryPipe& pipe, const void* data, size_t len) {
    size_t written = 0;
    return pipe.Write(data, len, written) && written == len;
}

bool WriteZeroPad(MemoryPipe& pipe, uint64_t size) {
    size_t rem = static_cast<size_t>(size % 512ull);
    if (rem == 0) return true;
    static constexpr char kZeros[512]{};
    return WritePipeAll(pipe, kZeros, 512u - rem);
}

void FormatOctal(char* dst, size_t width, uint64_t val) {
    if (width == 0) return;
    dst[width - 1] = '\0';
    for (size_t i = width - 1; i > 0; --i) {
        dst[i - 1] = static_cast<char>('0' + (val & 7u));
        val >>= 3;
    }
}

void FillTarChecksum(char hdr[512]) {
    std::memset(hdr + 148, ' ', 8);
    unsigned int sum = 0;
    for (size_t i = 0; i < 512; ++i) {
        sum += static_cast<unsigned char>(hdr[i]);
    }
    char chk[8]{};
    FormatOctal(chk, 7, sum);
    chk[7] = ' ';
    std::memcpy(hdr + 148, chk, 8);
}

std::string BuildPaxRecord(const std::string& key, const std::string& value) {
    std::string kv = key + "=" + value + "\n";
    size_t len = kv.size() + 2; // minimal digit + space
    while (true) {
        std::string lenStr = std::to_string(len);
        size_t actual = lenStr.size() + 1 + kv.size();
        if (actual == len) {
            return lenStr + " " + kv;
        }
        len = actual;
    }
}

uint64_t FileTimeToUnixSeconds(const FILETIME& ft) {
    uint64_t ft100 = (static_cast<uint64_t>(ft.dwHighDateTime) << 32) | ft.dwLowDateTime;
    constexpr uint64_t kEpochDiff = 116444736000000000ull;
    if (ft100 <= kEpochDiff) return 0;
    return (ft100 - kEpochDiff) / 10000000ull;
}

std::string MakeAsciiUstarFallback(const std::string& utf8Path) {
    std::string out;
    out.reserve(std::min<size_t>(utf8Path.size(), 99u));
    for (unsigned char c : utf8Path) {
        if (out.size() >= 99) break;
        out.push_back((c >= 0x20 && c < 0x80) ? static_cast<char>(c) : '_');
    }
    return out;
}

bool WritePaxTar(
    const std::vector<InputItem>& items,
    const std::function<bool(const void*, size_t)>& writeAll,
    std::atomic_bool& cancelFlag) {
    auto writeZeroPad = [&](uint64_t size) -> bool {
        size_t rem = static_cast<size_t>(size % 512ull);
        if (rem == 0) return true;
        static constexpr char kZeros[512]{};
        return writeAll(kZeros, 512u - rem);
    };

    std::vector<BYTE> readBuf(256u * 1024u);

    for (const auto& it : items) {
        if (cancelFlag.load()) return false;

        std::wstring relSlash = it.relPath;
        for (auto& ch : relSlash) {
            if (ch == L'\\') ch = L'/';
        }
        std::string utf8Path = WideToUtf8(relSlash);
        while (!utf8Path.empty() && utf8Path.front() == '/') utf8Path.erase(utf8Path.begin());
        if (utf8Path.empty()) continue;
        if (it.isDir && utf8Path.back() != '/') utf8Path.push_back('/');

        bool hasNonAscii = false;
        for (unsigned char c : utf8Path) {
            if (c >= 0x80) { hasNonAscii = true; break; }
        }
        bool bigFile = (!it.isDir && it.size >= 077777777777ull);
        bool needsPax = hasNonAscii || utf8Path.size() > 99 || bigFile;
        uint64_t mtimeUnix = FileTimeToUnixSeconds(it.mtime);

        if (needsPax) {
            std::string paxBody = BuildPaxRecord("path", utf8Path);
            if (bigFile) {
                paxBody += BuildPaxRecord("size", std::to_string(it.size));
            }
            char paxHdr[512]{};
            std::string paxName = "PaxHeader/" + MakeAsciiUstarFallback(
                utf8Path.substr(utf8Path.find_last_of('/') == std::string::npos ? 0 : utf8Path.find_last_of('/') + 1));
            if (paxName.size() > 99) paxName.resize(99);
            std::memcpy(paxHdr, paxName.data(), paxName.size());
            FormatOctal(paxHdr + 100, 8, 0644);
            FormatOctal(paxHdr + 108, 8, 0);
            FormatOctal(paxHdr + 116, 8, 0);
            FormatOctal(paxHdr + 124, 12, paxBody.size());
            FormatOctal(paxHdr + 136, 12, mtimeUnix);
            paxHdr[156] = 'x'; // POSIX.1-2001 PAX extended header (UTF-8 by specification)
            std::memcpy(paxHdr + 257, "ustar", 6);
            std::memcpy(paxHdr + 263, "00", 2);
            FillTarChecksum(paxHdr);

            if (!writeAll(paxHdr, 512) ||
                !writeAll(paxBody.data(), paxBody.size()) ||
                !writeZeroPad(paxBody.size())) {
                return false;
            }
        }

        char hdr[512]{};
        std::string ustarName = needsPax ? MakeAsciiUstarFallback(utf8Path) : utf8Path;
        if (ustarName.size() > 99) ustarName.resize(99);
        std::memcpy(hdr, ustarName.data(), ustarName.size());
        FormatOctal(hdr + 100, 8, it.isDir ? 0755 : 0644);
        FormatOctal(hdr + 108, 8, 0);
        FormatOctal(hdr + 116, 8, 0);
        FormatOctal(hdr + 124, 12, (it.isDir || bigFile) ? 0 : it.size);
        FormatOctal(hdr + 136, 12, mtimeUnix);
        hdr[156] = it.isDir ? '5' : '0';
        std::memcpy(hdr + 257, "ustar", 6);
        std::memcpy(hdr + 263, "00", 2);
        FillTarChecksum(hdr);

        if (!writeAll(hdr, 512)) return false;

        if (!it.isDir && it.size > 0) {
            HANDLE h = CreateFileW(
                it.fullPath.c_str(),
                GENERIC_READ,
                FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                nullptr,
                OPEN_EXISTING,
                FILE_ATTRIBUTE_NORMAL | FILE_FLAG_SEQUENTIAL_SCAN,
                nullptr);
            if (h == INVALID_HANDLE_VALUE) return false;

            uint64_t remaining = it.size;
            while (remaining > 0) {
                if (cancelFlag.load()) { CloseHandle(h); return false; }
                DWORD toRead = static_cast<DWORD>(std::min<uint64_t>(readBuf.size(), remaining));
                DWORD got = 0;
                if (!ReadFile(h, readBuf.data(), toRead, &got, nullptr) || got == 0) {
                    CloseHandle(h);
                    return false;
                }
                if (!writeAll(readBuf.data(), got)) {
                    CloseHandle(h);
                    return false;
                }
                remaining -= got;
            }
            CloseHandle(h);
            if (!writeZeroPad(it.size)) return false;
        }
    }

    static constexpr char kEof[1024]{};
    return writeAll(kEof, sizeof(kEof));
}

bool WritePaxTarToPipe(const std::vector<InputItem>& items, MemoryPipe& pipe, std::atomic_bool& cancelFlag) {
    return WritePaxTar(items, [&](const void* data, size_t len) {
        return WritePipeAll(pipe, data, len);
    }, cancelFlag);
}

bool WritePaxTarToFile(const std::vector<InputItem>& items, const std::wstring& tarPath, std::atomic_bool& cancelFlag) {
    FileOutStream* out = nullptr;
    if (!FileOutStream::Create(tarPath, &out)) return false;
    bool ok = WritePaxTar(items, [&](const void* data, size_t len) {
        szabi::UInt32 written = 0;
        return SUCCEEDED(out->Write(data, static_cast<szabi::UInt32>(len), &written)) && written == len;
    }, cancelFlag);
    out->CloseNow();
    out->Release();
    return ok;
}

} // namespace

CreateResult SevenZipEngine::CreateTarCompoundStreaming(
    const FormatDescriptor&,
    const FormatDescriptor& compFmt,
    const std::wstring& outputPath,
    const std::vector<std::wstring>& inputPaths,
    const std::string& level,
    uint32_t threadCount,
    uint64_t volumeSizeBytes,
    ProgressCallback progress,
    std::atomic_bool& cancelFlag) {
    CreateResult res;
    std::vector<InputItem> items;
    CollectInputItems(inputPaths, items);
    if (items.empty()) {
        res.code = "ERR_FILE_NOT_FOUND";
        res.errorMessage = "No valid input files found.";
        return res;
    }

    uint64_t totalBytes = 0;
    for (const auto& it : items) totalBytes += it.size;
    uint32_t entryCount = static_cast<uint32_t>(items.size());
    uint32_t hwThreads = GetHardwareThreads();
    uint32_t threads = (threadCount > 0) ? std::min(threadCount, hwThreads) : hwThreads;

    std::error_code ec;
    auto parent = fs::path(outputPath).parent_path();
    if (!parent.empty()) fs::create_directories(parent, ec);

    std::wstring innerTarName = StripKnownArchiveExtensions(fs::path(outputPath).filename().wstring()) + L".tar";
    auto pipe = std::make_shared<MemoryPipe>(cancelFlag);
    HRESULT tarHr = E_FAIL;

    std::thread producer([&]() {
        bool ok = WritePaxTarToPipe(items, *pipe, cancelFlag);
        tarHr = ok ? S_OK : E_FAIL;
        pipe->CloseWriter(!ok);
    });

    bool useSplit = (volumeSizeBytes > 0);
    HRESULT compHr = E_FAIL;
    uint32_t volCount = 1;
    uint64_t arcBytes = 0;
    std::wstring finalOutPath = outputPath;

    szabi::IOutArchive* compArc = nullptr;
    if (SUCCEEDED(createObject_(&compFmt.classId, &szabi::IID_IOutArchive, reinterpret_cast<void**>(&compArc))) && compArc) {
        ApplyOutArchiveProperties(compArc, LowerAscii(compFmt.name), level, false, false, "zipcrypto", false, threads);
        FileOutStream* singleOut = nullptr;
        MultiVolumeOutStream* multiOut = nullptr;
        szabi::IOutStream* outStream = nullptr;
        if (useSplit) {
            multiOut = new MultiVolumeOutStream(outputPath, volumeSizeBytes);
            outStream = multiOut;
        } else if (FileOutStream::Create(outputPath, &singleOut)) {
            outStream = singleOut;
        }
        if (outStream) {
            auto* compCb = new PipeSingleItemUpdateCallback(innerTarName, totalBytes, pipe, progress, cancelFlag);
            compHr = compArc->UpdateItems(outStream, 1, compCb);
            compCb->Release();
            if (useSplit) {
                multiOut->CloseNow();
                volCount = multiOut->VolumeCount();
                arcBytes = multiOut->TotalBytes();
                finalOutPath = multiOut->FirstVolumePath();
                if (FAILED(compHr) || cancelFlag.load()) multiOut->CleanupAll();
            } else {
                singleOut->CloseNow();
            }
            outStream->Release();
        }
        compArc->Release();
    }
    pipe->CloseReader(FAILED(compHr));
    producer.join();

    if (cancelFlag.load()) {
        if (!useSplit) fs::remove(outputPath, ec);
        res.code = "ERR_CANCELLED";
        res.errorMessage = "Operation cancelled.";
        return res;
    }
    if (FAILED(tarHr) || FAILED(compHr)) {
        if (!useSplit) fs::remove(outputPath, ec);
        // Fallback: write POSIX.1-2001 PAX UTF-8 tar to temp file, then compress with 7z.dll codec.
        std::wstring tempTar = outputPath + L".quickarc_tmp.tar";
        if (!WritePaxTarToFile(items, tempTar, cancelFlag)) {
            fs::remove(tempTar, ec);
            res.code = cancelFlag.load() ? "ERR_CANCELLED" : "ERR_ENGINE_CRASH";
            res.errorMessage = "Failed to build POSIX PAX tar stream.";
            return res;
        }
        SecureStringBuffer emptyPwd;
        auto s2 = CreateSingleStage(compFmt, outputPath, { tempTar }, level, emptyPwd, false, "zipcrypto", false, threads, volumeSizeBytes, progress, cancelFlag);
        fs::remove(tempTar, ec);
        s2.entryCount = entryCount;
        return s2;
    }

    if (progress) {
        ProgressInfo done{ totalBytes, totalBytes, 100, innerTarName };
        progress(done);
    }

    res.ok = true;
    res.code = "OK";
    res.outputPath = finalOutPath;
    res.entryCount = entryCount;
    res.volumeCount = volCount;
    res.archiveBytes = useSplit ? arcBytes : fs::file_size(outputPath, ec);
    return res;
}

CreateResult SevenZipEngine::Create(const CreateRequest& req, ProgressCallback progress, std::atomic_bool& cancelFlag) {
    CreateResult res;
    std::string fmtLower = LowerAscii(req.format);

    // D1=A hard compliance boundary: NEVER create RAR archives.
    if (fmtLower == "rar" || fmtLower == "rar5" || HasExtensionInsensitive(req.outputPath, L".rar")) {
        res.code = "ERR_FORMAT_READONLY";
        res.errorMessage = "Creating RAR archives is forbidden (D1=A compliance). Use zip, 7z, zst, or tar.*.";
        return res;
    }

    if (!IsLoaded()) {
        res.code = "ERR_ENGINE_CRASH";
        res.errorMessage = loadError_;
        return res;
    }

    // Smart guard: single-stream zst/xz with directory or multiple inputs auto-routes to tar.zst/tar.xz.
    bool multiOrDir = (req.inputPaths.size() > 1 || (!req.inputPaths.empty() && fs::is_directory(req.inputPaths[0])));
    if ((fmtLower == "zst" || fmtLower == "zstd") && multiOrDir) {
        fmtLower = "tar.zst";
    } else if (fmtLower == "xz" && multiOrDir) {
        fmtLower = "tar.xz";
    }

    // Streaming POSIX PAX compound tar pipeline for tar.gz / tar.zst / tar.xz / tar.bz2
    if (fmtLower == "tar.gz" || fmtLower == "tar.zst" || fmtLower == "tar.xz" || fmtLower == "tar.bz2") {
        auto* tarFmt = FindFormatByName("tar");
        std::string codec = (fmtLower == "tar.gz") ? "gzip"
            : (fmtLower == "tar.zst") ? "zstd"
            : (fmtLower == "tar.xz") ? "xz" : "bzip2";
        auto* compFmt = FindFormatByName(codec);
        if (!tarFmt || !compFmt) {
            res.code = "ERR_FORMAT_UNSUPPORTED";
            res.errorMessage = "Required tar/codec handler unavailable in 7z.dll.";
            return res;
        }
        return CreateTarCompoundStreaming(*tarFmt, *compFmt, req.outputPath, req.inputPaths, req.level, req.threadCount, req.volumeSizeBytes, progress, cancelFlag);
    }

    const FormatDescriptor* fmt = FindFormatByName(fmtLower);
    if (!fmt || !fmt->canUpdate) {
        res.code = "ERR_FORMAT_UNSUPPORTED";
        res.errorMessage = "Unsupported writable archive format: " + req.format;
        return res;
    }

    CreateResult cr = CreateSingleStage(*fmt, req.outputPath, req.inputPaths, req.level, req.password, req.encryptHeaders, req.zipEncryption, req.solid, req.threadCount, req.volumeSizeBytes, progress, cancelFlag);
    if (cr.ok && fmtLower == "zip" && req.volumeSizeBytes == 0 && !req.comment.empty()) {
        auto cmtRes = ZipTools::SetZipComment(cr.outputPath, req.comment);
        if (cmtRes.ok) {
            std::error_code ec;
            cr.archiveBytes = fs::file_size(cr.outputPath, ec);
        }
    }
    return cr;
}

namespace {

struct PlanItem {
    bool isExisting = false;
    bool replaceData = false;
    uint32_t oldIndex = static_cast<uint32_t>(-1);
    std::wstring diskPath;
    std::wstring relPath;
    bool isDir = false;
    uint64_t size = 0;
    uint32_t attrib = FILE_ATTRIBUTE_NORMAL;
    FILETIME ctime{};
    FILETIME atime{};
    FILETIME mtime{};
};

class ArchivePatchUpdateCallback final : public szabi::IArchiveUpdateCallback,
                                         public szabi::ICryptoGetTextPassword2 {
public:
    ArchivePatchUpdateCallback(
        std::vector<PlanItem> items,
        const std::wstring* password,
        ProgressCallback progress,
        std::atomic_bool& cancelFlag)
        : items_(std::move(items)), progress_(std::move(progress)), cancelFlag_(cancelFlag) {
        if (password && !password->empty()) {
            password_.assign(*password);
            hasPassword_ = true;
        }
    }

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppv) override {
        if (!ppv) return E_POINTER;
        if (riid == IID_IUnknown || riid == szabi::IID_IProgress || riid == szabi::IID_IArchiveUpdateCallback) {
            *ppv = static_cast<szabi::IArchiveUpdateCallback*>(this);
            AddRef();
            return S_OK;
        }
        if (riid == szabi::IID_ICryptoGetTextPassword2) {
            *ppv = static_cast<szabi::ICryptoGetTextPassword2*>(this);
            AddRef();
            return S_OK;
        }
        *ppv = nullptr;
        return E_NOINTERFACE;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return ++ref_; }
    ULONG STDMETHODCALLTYPE Release() override {
        ULONG r = --ref_;
        if (r == 0) delete this;
        return r;
    }
    HRESULT STDMETHODCALLTYPE SetTotal(szabi::UInt64 total) override { totalBytes_ = total; return S_OK; }
    HRESULT STDMETHODCALLTYPE SetCompleted(const szabi::UInt64* completeValue) override {
        if (cancelFlag_.load()) return E_ABORT;
        if (completeValue && progress_) {
            auto now = std::chrono::steady_clock::now();
            if (now - lastProgress_ >= std::chrono::milliseconds(80) || *completeValue >= totalBytes_) {
                lastProgress_ = now;
                ProgressInfo info;
                info.completedBytes = *completeValue;
                info.totalBytes = totalBytes_;
                info.percent = totalBytes_ > 0
                    ? static_cast<int>(std::min<uint64_t>(100, (*completeValue * 100) / totalBytes_))
                    : 0;
                info.currentFile = currentFile_;
                progress_(info);
            }
        }
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE GetUpdateItemInfo(szabi::UInt32 index, szabi::Int32* newData, szabi::Int32* newProperties, szabi::UInt32* indexInArchive) override {
        if (index >= items_.size()) return E_INVALIDARG;
        const auto& it = items_[index];
        if (it.isExisting && !it.replaceData) {
            if (newData) *newData = 0;
            if (newProperties) *newProperties = 0;
            if (indexInArchive) *indexInArchive = it.oldIndex;
        } else if (it.isExisting && it.replaceData) {
            if (newData) *newData = 1;
            if (newProperties) *newProperties = 1;
            if (indexInArchive) *indexInArchive = it.oldIndex;
        } else {
            if (newData) *newData = 1;
            if (newProperties) *newProperties = 1;
            if (indexInArchive) *indexInArchive = static_cast<szabi::UInt32>(-1);
        }
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE GetProperty(szabi::UInt32 index, PROPID propID, PROPVARIANT* value) override {
        PropVariantInit(value);
        if (index >= items_.size()) return E_INVALIDARG;
        const auto& it = items_[index];
        switch (propID) {
            case szabi::PropID::kPath:
                value->vt = VT_BSTR;
                value->bstrVal = SysAllocString(it.relPath.c_str());
                break;
            case szabi::PropID::kIsDir:
                value->vt = VT_BOOL;
                value->boolVal = it.isDir ? VARIANT_TRUE : VARIANT_FALSE;
                break;
            case szabi::PropID::kSize:
                value->vt = VT_UI8;
                value->uhVal.QuadPart = it.isDir ? 0 : it.size;
                break;
            case szabi::PropID::kAttrib:
                value->vt = VT_UI4;
                value->ulVal = it.attrib;
                break;
            case szabi::PropID::kCTime:
                value->vt = VT_FILETIME; value->filetime = it.ctime; break;
            case szabi::PropID::kATime:
                value->vt = VT_FILETIME; value->filetime = it.atime; break;
            case szabi::PropID::kMTime:
                value->vt = VT_FILETIME; value->filetime = it.mtime; break;
            default:
                break;
        }
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE GetStream(szabi::UInt32 index, szabi::ISequentialInStream** inStream) override {
        if (cancelFlag_.load()) return E_ABORT;
        *inStream = nullptr;
        if (index >= items_.size()) return E_INVALIDARG;
        const auto& it = items_[index];
        currentFile_ = it.relPath;
        if (it.isDir || (it.isExisting && !it.replaceData)) return S_OK;
        FileInStream* s = nullptr;
        if (!FileInStream::Open(it.diskPath, &s)) return HRESULT_FROM_WIN32(GetLastError());
        *inStream = s;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE SetOperationResult(szabi::Int32) override {
        return cancelFlag_.load() ? E_ABORT : S_OK;
    }
    HRESULT STDMETHODCALLTYPE CryptoGetTextPassword2(szabi::Int32* passwordIsDefined, BSTR* password) override {
        if (passwordIsDefined) *passwordIsDefined = hasPassword_ ? 1 : 0;
        if (!password) return E_POINTER;
        if (!hasPassword_) { *password = nullptr; return S_OK; }
        std::wstring tmp = password_.copy_wide();
        *password = SysAllocStringLen(tmp.data(), static_cast<UINT>(tmp.size()));
        WipeString(tmp);
        return *password ? S_OK : E_OUTOFMEMORY;
    }

private:
    std::atomic<ULONG> ref_{1};
    std::vector<PlanItem> items_;
    SecureStringBuffer password_;
    bool hasPassword_ = false;
    ProgressCallback progress_;
    std::atomic_bool& cancelFlag_;
    uint64_t totalBytes_ = 0;
    std::wstring currentFile_;
    std::chrono::steady_clock::time_point lastProgress_{};
};

} // namespace

UpdateResult SevenZipEngine::Update(const UpdateRequest& req, ProgressCallback progress, std::atomic_bool& cancelFlag) {
    UpdateResult res;
    if (!IsLoaded()) {
        res.code = "ERR_ENGINE_CRASH";
        res.errorMessage = loadError_;
        return res;
    }
    if (!fs::exists(req.archivePath)) {
        res.code = "ERR_FILE_NOT_FOUND";
        res.errorMessage = "Archive file not found.";
        return res;
    }
    if (IsMultiVolumeFilename(req.archivePath)) {
        res.code = "ERR_FORMAT_READONLY";
        res.errorMessage = "Multi-volume archives are read-only.";
        return res;
    }

    ProbeResult probe = Probe(req.archivePath);
    if (!probe.ok) {
        res.code = probe.code;
        res.errorMessage = probe.errorMessage;
        return res;
    }
    if (!probe.readOnlyReason.empty()) {
        res.code = "ERR_FORMAT_READONLY";
        res.errorMessage = probe.readOnlyReason;
        return res;
    }
    const FormatDescriptor* fmt = FindFormatByName(probe.format);
    if (!fmt || !fmt->canUpdate) {
        res.code = "ERR_FORMAT_READONLY";
        res.errorMessage = "Format does not support in-place modification: " + probe.format;
        return res;
    }

    // ADR P1-E: Solid 7z free disk space precheck
    std::error_code ec;
    uint64_t arcFileBytes = fs::file_size(req.archivePath, ec);
    if (probe.isSolid) {
        fs::path parentDir = fs::path(req.archivePath).parent_path();
        ULARGE_INTEGER freeAvail{};
        if (GetDiskFreeSpaceExW(parentDir.empty() ? L"." : parentDir.c_str(), &freeAvail, nullptr, nullptr)) {
            uint64_t needBytes = std::max<uint64_t>((arcFileBytes * 5ull) / 2ull, probe.totalUncompressedBytes + arcFileBytes);
            if (freeAvail.QuadPart < needBytes) {
                res.code = "ERR_DISK_SPACE_LOW";
                res.errorMessage = "Insufficient free disk space to safely repack solid 7z archive.";
                return res;
            }
        }
    }

    std::vector<std::optional<std::wstring>> attempts;
    attempts.push_back(std::nullopt);
    for (const auto& p : req.passwords) {
        if (!p.empty()) attempts.push_back(p.copy_wide());
    }

    std::string origMotw = MotwUtil::ReadMotw(req.archivePath);
    std::wstring origComment = (LowerAscii(probe.format) == "zip") ? ZipTools::ReadZipComment(req.archivePath) : L"";
    std::wstring tmpPath = req.archivePath + L".quickarc_new.tmp";
    std::wstring bakPath = req.archivePath + L".quickarc.bak";
    bool sawBadPwd = false;

    for (size_t ai = 0; ai < attempts.size(); ++ai) {
        const std::wstring* pwdPtr = attempts[ai].has_value() ? &(*attempts[ai]) : nullptr;

        szabi::IInArchive* inArc = nullptr;
        if (FAILED(createObject_(&fmt->classId, &szabi::IID_IInArchive, reinterpret_cast<void**>(&inArc))) || !inArc) {
            res.code = "ERR_ENGINE_CRASH";
            res.errorMessage = "Failed to instantiate archive handler.";
            break;
        }
        FileInStream* inStream = nullptr;
        if (!FileInStream::Open(req.archivePath, &inStream)) {
            inArc->Release();
            res.code = "ERR_FILE_NOT_FOUND";
            res.errorMessage = "Cannot open archive.";
            break;
        }
        auto* openCb = new OpenCallback(req.archivePath, pwdPtr);
        szabi::UInt64 maxCheck = 4ull * 1024ull * 1024ull;
        HRESULT openHr = inArc->Open(inStream, &maxCheck, openCb);
        bool asked = openCb->PasswordRequested();
        openCb->Release();
        if (openHr != S_OK) {
            inStream->Release();
            inArc->Release();
            if (asked) { sawBadPwd = true; continue; }
            res.code = "ERR_ARCHIVE_CORRUPT";
            res.errorMessage = "Failed to open archive for update.";
            break;
        }

        szabi::IOutArchive* outArc = nullptr;
        if (FAILED(inArc->QueryInterface(szabi::IID_IOutArchive, reinterpret_cast<void**>(&outArc))) || !outArc) {
            inArc->Close();
            inStream->Release();
            inArc->Release();
            res.code = "ERR_FORMAT_READONLY";
            res.errorMessage = "Format handler does not support IOutArchive update.";
            break;
        }

        std::unordered_set<uint32_t> delSet(req.deleteIndices.begin(), req.deleteIndices.end());
        std::unordered_map<uint32_t, std::wstring> repMap;
        for (const auto& rp : req.replaceEntries) {
            repMap[rp.entryIndex] = rp.diskPath;
        }

        std::vector<PlanItem> plan;
        szabi::UInt32 numItems = 0;
        inArc->GetNumberOfItems(&numItems);
        for (szabi::UInt32 i = 0; i < numItems; ++i) {
            if (delSet.count(i)) continue;
            auto repIt = repMap.find(i);
            if (repIt != repMap.end()) {
                WIN32_FILE_ATTRIBUTE_DATA fad{};
                if (!GetFileAttributesExW(repIt->second.c_str(), GetFileExInfoStandard, &fad)) continue;
                PlanItem pi;
                pi.isExisting = true;
                pi.replaceData = true;
                pi.oldIndex = i;
                pi.diskPath = repIt->second;
                pi.relPath = GetPropString(inArc, i, szabi::PropID::kPath);
                pi.isDir = false;
                pi.attrib = fad.dwFileAttributes;
                pi.ctime = fad.ftCreationTime;
                pi.atime = fad.ftLastAccessTime;
                pi.mtime = fad.ftLastWriteTime;
                ULARGE_INTEGER sz{}; sz.LowPart = fad.nFileSizeLow; sz.HighPart = fad.nFileSizeHigh;
                pi.size = sz.QuadPart;
                plan.push_back(std::move(pi));
            } else {
                PlanItem pi;
                pi.isExisting = true;
                pi.replaceData = false;
                pi.oldIndex = i;
                plan.push_back(std::move(pi));
            }
        }

        for (const auto& add : req.addFiles) {
            fs::path p(add.diskPath);
            if (!fs::exists(p, ec)) continue;
            WIN32_FILE_ATTRIBUTE_DATA fad{};
            if (!GetFileAttributesExW(p.c_str(), GetFileExInfoStandard, &fad)) continue;
            PlanItem pi;
            pi.isExisting = false;
            pi.diskPath = p.wstring();
            pi.relPath = PathSanitizer::NormalizeSlashesToBackslash(
                add.archiveRelPath.empty() ? p.filename().wstring() : add.archiveRelPath);
            pi.isDir = (fad.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
            pi.attrib = fad.dwFileAttributes;
            pi.ctime = fad.ftCreationTime;
            pi.atime = fad.ftLastAccessTime;
            pi.mtime = fad.ftLastWriteTime;
            if (!pi.isDir) {
                ULARGE_INTEGER sz{}; sz.LowPart = fad.nFileSizeLow; sz.HighPart = fad.nFileSizeHigh;
                pi.size = sz.QuadPart;
            }
            plan.push_back(std::move(pi));
        }

        ApplyOutArchiveProperties(outArc, LowerAscii(fmt->name), req.level, false, pwdPtr != nullptr, "zipcrypto", probe.isSolid, GetHardwareThreads());

        FileOutStream* outStream = nullptr;
        if (!FileOutStream::Create(tmpPath, &outStream)) {
            outArc->Release();
            inArc->Close();
            inStream->Release();
            inArc->Release();
            res.code = "ERR_FILE_LOCKED";
            res.errorMessage = "Cannot create temporary archive for update.";
            break;
        }

        auto* updCb = new ArchivePatchUpdateCallback(plan, pwdPtr, progress, cancelFlag);
        HRESULT updHr = outArc->UpdateItems(outStream, static_cast<szabi::UInt32>(plan.size()), updCb);
        updCb->Release();
        outStream->CloseNow();
        outStream->Release();
        outArc->Release();
        inArc->Close();
        inStream->Release();
        inArc->Release();

        if (cancelFlag.load() || FAILED(updHr)) {
            fs::remove(tmpPath, ec);
            res.code = cancelFlag.load() ? "ERR_CANCELLED" : "ERR_ENGINE_CRASH";
            res.errorMessage = cancelFlag.load() ? "Update cancelled." : "Archive update failed.";
            break;
        }

        // Atomic .bak swap with immediate rollback on failure (ADR P1-E)
        if (!MoveFileExW(req.archivePath.c_str(), bakPath.c_str(), MOVEFILE_REPLACE_EXISTING)) {
            fs::remove(tmpPath, ec);
            res.code = "ERR_FILE_LOCKED";
            res.errorMessage = "Original archive is locked by another process.";
            break;
        }
        if (!MoveFileExW(tmpPath.c_str(), req.archivePath.c_str(), MOVEFILE_REPLACE_EXISTING)) {
            MoveFileExW(bakPath.c_str(), req.archivePath.c_str(), MOVEFILE_REPLACE_EXISTING);
            fs::remove(tmpPath, ec);
            res.code = "ERR_FILE_LOCKED";
            res.errorMessage = "Failed to replace archive; rolled back original from .bak.";
            break;
        }
        if (!origMotw.empty()) {
            MotwUtil::WriteRawMotw(req.archivePath, origMotw);
        }
        if (!origComment.empty() && LowerAscii(probe.format) == "zip") {
            ZipTools::SetZipComment(req.archivePath, origComment);
        }
        fs::remove(bakPath, ec);

        res.ok = true;
        res.code = "OK";
        res.entryCount = static_cast<uint32_t>(plan.size());
        res.archiveBytes = fs::file_size(req.archivePath, ec);
        goto cleanup;
    }

    if (!res.ok && res.code == "OK" && sawBadPwd) {
        res.code = "ERR_BAD_PASSWORD";
        res.errorMessage = "Password required or incorrect.";
    }

cleanup:
    for (auto& a : attempts) {
        if (a.has_value()) WipeString(*a);
    }
    return res;
}

TestResult SevenZipEngine::Test(
    const std::wstring& archivePath,
    const std::vector<SecureStringBuffer>& passwords,
    ProgressCallback progress,
    std::atomic_bool& cancelFlag) {
    TestResult res;
    if (!IsLoaded()) {
        res.code = "ERR_ENGINE_CRASH";
        res.errorMessage = loadError_;
        return res;
    }
    if (!fs::exists(archivePath)) {
        res.code = "ERR_FILE_NOT_FOUND";
        res.errorMessage = "Archive file not found.";
        return res;
    }

    ProbeResult probe = Probe(archivePath);
    if (!probe.ok) {
        res.code = probe.code;
        res.errorMessage = probe.errorMessage;
        return res;
    }
    const FormatDescriptor* fmt = FindFormatByName(probe.format);
    if (!fmt) {
        res.code = "ERR_FORMAT_UNSUPPORTED";
        res.errorMessage = "Format handler unavailable.";
        return res;
    }

    std::vector<std::optional<std::wstring>> attempts;
    attempts.push_back(std::nullopt);
    for (const auto& p : passwords) {
        if (!p.empty()) attempts.push_back(p.copy_wide());
    }

    bool sawBadPwd = false;
    for (size_t ai = 0; ai < attempts.size(); ++ai) {
        const std::wstring* pwdPtr = attempts[ai].has_value() ? &(*attempts[ai]) : nullptr;
        szabi::IInArchive* arc = nullptr;
        if (FAILED(createObject_(&fmt->classId, &szabi::IID_IInArchive, reinterpret_cast<void**>(&arc))) || !arc) {
            res.code = "ERR_ENGINE_CRASH";
            res.errorMessage = "Failed to instantiate handler.";
            break;
        }
        szabi::IInStream* stream = nullptr;
        bool isMv = false;
        if (!OpenArchiveInStream(archivePath, &stream, isMv)) {
            arc->Release();
            res.code = "ERR_FILE_NOT_FOUND";
            res.errorMessage = "Cannot open archive.";
            break;
        }
        auto* openCb = new OpenCallback(archivePath, pwdPtr);
        szabi::UInt64 maxCheck = 4ull * 1024ull * 1024ull;
        HRESULT openHr = arc->Open(stream, &maxCheck, openCb);
        bool asked = openCb->PasswordRequested();
        openCb->Release();
        stream->Release();

        if (openHr != S_OK) {
            arc->Release();
            if (asked) { sawBadPwd = true; continue; }
            res.code = "ERR_ARCHIVE_CORRUPT";
            res.errorMessage = "Failed to open archive.";
            break;
        }

        ApplyInArchiveThreadProperty(arc, GetHardwareThreads());
        auto* extCb = new ExtractCallback(arc, archivePath, L"C:\\QuickArcTestPlaceholder", true, "skip", pwdPtr, false, false, progress, cancelFlag);
        HRESULT hr = arc->Extract(nullptr, static_cast<szabi::UInt32>(-1), 1, extCb);
        std::string secCode = extCb->SecurityErrorCode();
        bool wrongPwd = extCb->WrongPassword() || (extCb->PasswordRequested() && (hr != S_OK || extCb->DataError()));
        bool dataErr = extCb->DataError();
        uint32_t tested = extCb->ExtractedCount();
        extCb->Release();
        arc->Close();
        arc->Release();

        if (cancelFlag.load()) {
            res.code = "ERR_CANCELLED";
            res.errorMessage = "Operation cancelled.";
            break;
        }
        if (hr == S_OK && !dataErr && !wrongPwd) {
            res.ok = true;
            res.code = "OK";
            res.testedCount = tested;
            res.passed = true;
            if (ai > 0) res.matchedPasswordIndex = static_cast<int>(ai - 1);
            goto cleanup;
        }
        if (wrongPwd) { sawBadPwd = true; continue; }
        res.code = !secCode.empty() ? secCode : (dataErr ? "ERR_ARCHIVE_CORRUPT" : "ERR_ENGINE_CRASH");
        res.errorMessage = "Archive integrity test failed.";
        break;
    }

    if (!res.ok && res.code == "OK" && sawBadPwd) {
        res.code = "ERR_BAD_PASSWORD";
        res.errorMessage = "Password required or incorrect.";
    }

cleanup:
    for (auto& a : attempts) {
        if (a.has_value()) WipeString(*a);
    }
    if (!res.ok &&
        (res.code == "ERR_FORMAT_UNSUPPORTED" || res.code == "ERR_ARCHIVE_CORRUPT" || res.code == "ERR_ENGINE_CRASH") &&
        UnRarFallback::IsRarExtension(archivePath) && unRarFallback_.IsAvailable()) {
        return unRarFallback_.Test(archivePath, passwords, progress, cancelFlag);
    }
    return res;
}

SetCommentResult SevenZipEngine::SetComment(const std::wstring& archivePath, const std::wstring& comment) {
    SetCommentResult res;
    if (!fs::exists(archivePath)) {
        res.code = "ERR_FILE_NOT_FOUND";
        res.errorMessage = "Archive file not found.";
        return res;
    }
    if (IsMultiVolumeFilename(archivePath)) {
        res.code = "ERR_FORMAT_READONLY";
        res.errorMessage = "Multi-volume archives do not support editing comments.";
        return res;
    }
    ProbeResult probe = Probe(archivePath);
    if (!probe.ok) {
        res.code = probe.code;
        res.errorMessage = probe.errorMessage;
        return res;
    }
    if (LowerAscii(probe.format) != "zip") {
        res.code = "ERR_FORMAT_READONLY";
        res.errorMessage = "Only single-volume ZIP archives support editing comments.";
        return res;
    }
    return ZipTools::SetZipComment(archivePath, comment);
}

RepairZipResult SevenZipEngine::RepairZip(const RepairZipRequest& req, ProgressCallback progress, std::atomic_bool& cancelFlag) {
    return ZipTools::RepairZip(req.sourcePath, req.outputPath, progress, cancelFlag);
}

SfxCreateResult SevenZipEngine::CreateSfx(const SfxCreateRequest& req) {
    return ZipTools::CreateSfxFromZip(req);
}

} // namespace quickarc
