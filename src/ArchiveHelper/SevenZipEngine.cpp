#include "SevenZipEngine.hpp"
#include "MotwUtil.hpp"

#include <shlwapi.h>
#include <algorithm>
#include <chrono>
#include <filesystem>
#include <iomanip>
#include <set>
#include <sstream>

namespace fs = std::filesystem;

namespace quickarc {
namespace {

constexpr uint32_t kPosixSymlinkMask = 0170000u;
constexpr uint32_t kPosixSymlinkVal = 0120000u;

class ComRefBase {
protected:
    std::atomic<ULONG> ref_{1};
};

// Minimal COM read stream over Win32 HANDLE (supports large files > 4 GiB).
class FileInStream final : public szabi::IInStream, public szabi::IStreamGetSize {
public:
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
            FILE_ATTRIBUTE_NORMAL,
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
        DWORD read = 0;
        BOOL ok = ReadFile(handle_, data, size, &read, nullptr);
        if (processedSize) *processedSize = read;
        return ok ? S_OK : HRESULT_FROM_WIN32(GetLastError());
    }

    HRESULT STDMETHODCALLTYPE Seek(szabi::Int64 offset, szabi::UInt32 seekOrigin, szabi::UInt64* newPosition) override {
        LARGE_INTEGER dist{};
        dist.QuadPart = offset;
        LARGE_INTEGER pos{};
        BOOL ok = SetFilePointerEx(handle_, dist, &pos, seekOrigin);
        if (!ok) return HRESULT_FROM_WIN32(GetLastError());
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
};

class FileOutStream final : public szabi::IOutStream {
public:
    explicit FileOutStream(HANDLE h) : handle_(h) {}
    ~FileOutStream() {
        if (handle_ != INVALID_HANDLE_VALUE) {
            CloseHandle(handle_);
        }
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

    void CloseNow() {
        if (handle_ != INVALID_HANDLE_VALUE) {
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
        DWORD written = 0;
        BOOL ok = WriteFile(handle_, data, size, &written, nullptr);
        if (processedSize) *processedSize = written;
        return ok ? S_OK : HRESULT_FROM_WIN32(GetLastError());
    }

    HRESULT STDMETHODCALLTYPE Seek(szabi::Int64 offset, szabi::UInt32 seekOrigin, szabi::UInt64* newPosition) override {
        LARGE_INTEGER dist{};
        dist.QuadPart = offset;
        LARGE_INTEGER pos{};
        BOOL ok = SetFilePointerEx(handle_, dist, &pos, seekOrigin);
        if (!ok) return HRESULT_FROM_WIN32(GetLastError());
        if (newPosition) *newPosition = static_cast<szabi::UInt64>(pos.QuadPart);
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE SetSize(szabi::UInt64 newSize) override {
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
        while (!norm.empty() && norm.back() == L'\\') norm.pop_back();
        if (norm.empty()) continue;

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
        std::atomic_bool& cancelFlag)
        : arc_(arc),
          archivePath_(std::move(archivePath)),
          destRoot_(std::move(destRoot)),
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
            if (now - lastProgress_ >= std::chrono::milliseconds(50) || *completeValue >= totalBytes_) {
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

        auto san = PathSanitizer::ResolveInsideDestination(destRoot_, rawPath);
        if (!san.ok()) {
            securityErrorCode_ = san.code;
            securityErrorMsg_ = "Blocked unsafe path '" + WideToUtf8(rawPath) + "': " + san.reason;
            return E_ABORT;
        }

        if (askExtractMode != szabi::ExtractAskMode::kExtract || testOnly_) {
            return S_OK;
        }

        bool isDir = GetPropBool(arc_, index, szabi::PropID::kIsDir);
        if (isDir) {
            std::error_code ec;
            fs::create_directories(san.resolvedFullPath, ec);
            return ec ? E_FAIL : S_OK;
        }

        std::wstring target = san.resolvedFullPath;
        if (fs::exists(target)) {
            if (conflictPolicy_ == "skip") {
                return S_OK;
            }
            if (conflictPolicy_ == "rename") {
                target = MakeUniqueFilePath(target);
            }
        }

        std::error_code ec;
        fs::create_directories(fs::path(target).parent_path(), ec);
        if (ec) {
            return E_FAIL;
        }

        FileOutStream* fsOut = nullptr;
        if (!FileOutStream::Create(target, &fsOut)) {
            return HRESULT_FROM_WIN32(GetLastError());
        }
        currentStream_ = fsOut;
        currentTargetFile_ = target;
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
            } else if (inheritMotw_) {
                if (MotwUtil::CopyMotw(archivePath_, currentTargetFile_)) {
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
    bool testOnly_ = false;
    std::string conflictPolicy_;
    SecureStringBuffer password_;
    bool hasPassword_ = false;
    bool inheritMotw_ = true;
    bool sandboxMode_ = false;
    ProgressCallback progress_;
    std::atomic_bool& cancelFlag_;

    FileOutStream* currentStream_ = nullptr;
    std::wstring currentTargetFile_;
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
            if (now - lastProgress_ >= std::chrono::milliseconds(50) || *completeValue >= totalBytes_) {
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
        FileInStream* stream = nullptr;
        if (!FileInStream::Open(archivePath, &stream)) {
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
            bool multiVol = IsMultiVolumeFilename(archivePath) ||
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
            FileInStream* stream = nullptr;
            if (!FileInStream::Open(archivePath, &stream)) {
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

ExtractResult SevenZipEngine::Extract(const ExtractRequest& req, ProgressCallback progress, std::atomic_bool& cancelFlag) {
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

    ProbeResult probe = Probe(req.archivePath);
    if (!probe.ok) {
        res.code = probe.code;
        res.errorMessage = probe.errorMessage;
        return res;
    }

    std::wstring resolvedDest = req.destDir;
    if (req.mode == "to_folder" || (req.mode == "smart" && probe.smartLayout == "multi_root")) {
        resolvedDest = (fs::path(req.destDir) / probe.suggestedFolderName).wstring();
    }
    std::error_code ec;
    fs::create_directories(resolvedDest, ec);
    if (ec) {
        res.code = "ERR_FILE_LOCKED";
        res.errorMessage = "Cannot create destination directory.";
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
    for (const auto& p : req.passwords) {
        if (!p.empty()) attempts.push_back(p.copy_wide());
    }

    bool sawBadPwd = false;
    for (size_t ai = 0; ai < attempts.size(); ++ai) {
        if (cancelFlag.load()) {
            res.code = "ERR_CANCELLED";
            res.errorMessage = "Operation cancelled.";
            break;
        }
        const std::wstring* pwdPtr = attempts[ai].has_value() ? &(*attempts[ai]) : nullptr;

        szabi::IInArchive* arc = nullptr;
        if (FAILED(createObject_(&fmt->classId, &szabi::IID_IInArchive, reinterpret_cast<void**>(&arc))) || !arc) {
            res.code = "ERR_ENGINE_CRASH";
            res.errorMessage = "Failed to instantiate archive handler.";
            break;
        }

        FileInStream* stream = nullptr;
        if (!FileInStream::Open(req.archivePath, &stream)) {
            arc->Release();
            res.code = "ERR_FILE_NOT_FOUND";
            res.errorMessage = "Cannot open archive file.";
            break;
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
                continue;
            }
            res.code = "ERR_ARCHIVE_CORRUPT";
            res.errorMessage = "Failed to open archive.";
            break;
        }

        auto* extCb = new ExtractCallback(
            arc, req.archivePath, resolvedDest, false, req.conflictPolicy,
            pwdPtr, req.inheritMotw, req.sandboxMode, progress, cancelFlag);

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
            break;
        }
        if (cancelFlag.load()) {
            res.code = "ERR_CANCELLED";
            res.errorMessage = "Operation cancelled.";
            break;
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
            continue;
        }
        res.code = dataErr ? "ERR_ARCHIVE_CORRUPT" : "ERR_ENGINE_CRASH";
        res.errorMessage = "Extraction failed.";
        break;
    }

    if (!res.ok && res.code == "OK") {
        if (sawBadPwd) {
            res.code = "ERR_BAD_PASSWORD";
            res.errorMessage = "Password required or incorrect.";
        } else {
            res.code = "ERR_ENGINE_CRASH";
            res.errorMessage = "Extraction failed.";
        }
    }

cleanup:
    for (auto& a : attempts) {
        if (a.has_value()) WipeString(*a);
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

    // Configure compression level & header encryption via ISetProperties.
    szabi::ISetProperties* setProps = nullptr;
    if (SUCCEEDED(outArc->QueryInterface(szabi::IID_ISetProperties, reinterpret_cast<void**>(&setProps))) && setProps) {
        std::vector<const wchar_t*> names;
        std::vector<PROPVARIANT> vals;

        int lvl = 5;
        if (level == "fast") lvl = 1;
        else if (level == "ultra") lvl = 9;
        if (LowerAscii(fmt.name) != "tar") {
            PROPVARIANT vx{};
            PropVariantInit(&vx);
            vx.vt = VT_UI4;
            vx.ulVal = static_cast<ULONG>(lvl);
            names.push_back(L"x");
            vals.push_back(vx);
        }
        if (encryptHeaders && LowerAscii(fmt.name) == "7z" && !password.empty()) {
            PROPVARIANT vhe{};
            PropVariantInit(&vhe);
            vhe.vt = VT_BOOL;
            vhe.boolVal = VARIANT_TRUE;
            names.push_back(L"he");
            vals.push_back(vhe);
        }
        if (!names.empty()) {
            setProps->SetProperties(names.data(), vals.data(), static_cast<szabi::UInt32>(names.size()));
        }
        setProps->Release();
    }

    std::error_code ec;
    auto parent = fs::path(outputPath).parent_path();
    if (!parent.empty()) fs::create_directories(parent, ec);

    FileOutStream* outStream = nullptr;
    if (!FileOutStream::Create(outputPath, &outStream)) {
        outArc->Release();
        res.code = "ERR_FILE_LOCKED";
        res.errorMessage = "Cannot create output archive file.";
        return res;
    }

    auto* cb = new UpdateCallback(items, password, progress, cancelFlag);
    HRESULT hr = outArc->UpdateItems(outStream, static_cast<szabi::UInt32>(items.size()), cb);
    cb->Release();
    outStream->CloseNow();
    outStream->Release();
    outArc->Release();

    if (cancelFlag.load()) {
        fs::remove(outputPath, ec);
        res.code = "ERR_CANCELLED";
        res.errorMessage = "Operation cancelled.";
        return res;
    }
    if (FAILED(hr)) {
        fs::remove(outputPath, ec);
        res.code = "ERR_ENGINE_CRASH";
        res.errorMessage = "Archive creation failed.";
        return res;
    }

    res.ok = true;
    res.code = "OK";
    res.outputPath = outputPath;
    res.entryCount = static_cast<uint32_t>(items.size());
    res.archiveBytes = fs::file_size(outputPath, ec);
    return res;
}

CreateResult SevenZipEngine::Create(const CreateRequest& req, ProgressCallback progress, std::atomic_bool& cancelFlag) {
    CreateResult res;
    std::string fmtLower = LowerAscii(req.format);

    // D1=A hard compliance boundary: NEVER create RAR archives.
    if (fmtLower == "rar" || fmtLower == "rar5" || HasExtensionInsensitive(req.outputPath, L".rar")) {
        res.code = "ERR_FORMAT_READONLY";
        res.errorMessage = "Creating RAR archives is forbidden (D1=A compliance). Use zip, 7z, or zst.";
        return res;
    }

    if (!IsLoaded()) {
        res.code = "ERR_ENGINE_CRASH";
        res.errorMessage = loadError_;
        return res;
    }

    // Two-stage pipeline for tar.gz / tar.zst
    if (fmtLower == "tar.gz" || fmtLower == "tar.zst") {
        auto* tarFmt = FindFormatByName("tar");
        auto* compFmt = FindFormatByName(fmtLower == "tar.gz" ? "gzip" : "zstd");
        if (!tarFmt || !compFmt) {
            res.code = "ERR_FORMAT_UNSUPPORTED";
            res.errorMessage = "Required tar/codec handler unavailable in 7z.dll.";
            return res;
        }
        std::wstring tempTar = req.outputPath + L".quickarc_tmp.tar";
        SecureStringBuffer emptyPwd;
        auto s1 = CreateSingleStage(*tarFmt, tempTar, req.inputPaths, "normal", emptyPwd, false, progress, cancelFlag);
        if (!s1.ok) {
            std::error_code ec;
            fs::remove(tempTar, ec);
            return s1;
        }
        auto s2 = CreateSingleStage(*compFmt, req.outputPath, { tempTar }, req.level, emptyPwd, false, progress, cancelFlag);
        std::error_code ec;
        fs::remove(tempTar, ec);
        s2.entryCount = s1.entryCount;
        return s2;
    }

    const FormatDescriptor* fmt = FindFormatByName(fmtLower);
    if (!fmt || !fmt->canUpdate) {
        res.code = "ERR_FORMAT_UNSUPPORTED";
        res.errorMessage = "Unsupported writable archive format: " + req.format;
        return res;
    }

    return CreateSingleStage(*fmt, req.outputPath, req.inputPaths, req.level, req.password, req.encryptHeaders, progress, cancelFlag);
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
        FileInStream* stream = nullptr;
        if (!FileInStream::Open(archivePath, &stream)) {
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
    return res;
}

} // namespace quickarc
