#pragma once

#include <windows.h>
#include <objbase.h>
#include <oleauto.h>
#include <cstdint>

// Minimal, self-contained 7-Zip COM ABI definitions matching 7z.dll v24/v25/v26 (and 7-Zip-zstd).
namespace quickarc::szabi {

using UInt32 = uint32_t;
using Int32 = int32_t;
using UInt64 = uint64_t;
using Int64 = int64_t;

// Base GUID: {23170F69-40C1-278A-0000-00xx00yy0000}
constexpr GUID Make7zGuid(uint32_t groupId, uint32_t subId) noexcept {
    return GUID{
        0x23170F69u,
        0x40C1u,
        0x278Au,
        {
            0x00, 0x00, 0x00, static_cast<unsigned char>(groupId),
            0x00, static_cast<unsigned char>(subId), 0x00, 0x00
        }
    };
}

inline constexpr GUID IID_ISequentialInStream = Make7zGuid(0x03, 0x01);
inline constexpr GUID IID_ISequentialOutStream = Make7zGuid(0x03, 0x02);
inline constexpr GUID IID_IInStream = Make7zGuid(0x03, 0x03);
inline constexpr GUID IID_IOutStream = Make7zGuid(0x03, 0x04);
inline constexpr GUID IID_IStreamGetSize = Make7zGuid(0x03, 0x06);

inline constexpr GUID IID_ICryptoGetTextPassword = Make7zGuid(0x05, 0x10);
inline constexpr GUID IID_ICryptoGetTextPassword2 = Make7zGuid(0x05, 0x11);

inline constexpr GUID IID_IArchiveOpenCallback = Make7zGuid(0x06, 0x10);
inline constexpr GUID IID_IArchiveExtractCallback = Make7zGuid(0x06, 0x20);
inline constexpr GUID IID_IArchiveOpenVolumeCallback = Make7zGuid(0x06, 0x30);
inline constexpr GUID IID_IInArchive = Make7zGuid(0x06, 0x60);
inline constexpr GUID IID_IArchiveUpdateCallback = Make7zGuid(0x06, 0x80);
inline constexpr GUID IID_IOutArchive = Make7zGuid(0x06, 0xA0);
inline constexpr GUID IID_ISetProperties = Make7zGuid(0x06, 0x03);

inline constexpr GUID IID_IProgress = Make7zGuid(0x00, 0x05);

// NArchive::NHandlerPropID
namespace HandlerPropID {
    inline constexpr PROPID kName = 0;
    inline constexpr PROPID kClassID = 1;
    inline constexpr PROPID kExtension = 2;
    inline constexpr PROPID kAddExtension = 3;
    inline constexpr PROPID kUpdate = 4;
}

// kpid property IDs (PropID.h)
namespace PropID {
    inline constexpr PROPID kPath = 3;
    inline constexpr PROPID kName = 4;
    inline constexpr PROPID kExtension = 5;
    inline constexpr PROPID kIsDir = 6;
    inline constexpr PROPID kSize = 7;
    inline constexpr PROPID kPackSize = 8;
    inline constexpr PROPID kAttrib = 9;
    inline constexpr PROPID kCTime = 10;
    inline constexpr PROPID kATime = 11;
    inline constexpr PROPID kMTime = 12;
    inline constexpr PROPID kSolid = 13;
    inline constexpr PROPID kEncrypted = 15;
    inline constexpr PROPID kSplitBefore = 16;
    inline constexpr PROPID kSplitAfter = 17;
    inline constexpr PROPID kCRC = 19;
    inline constexpr PROPID kMethod = 22;
    inline constexpr PROPID kComment = 28;
    inline constexpr PROPID kSymLink = 41;
    inline constexpr PROPID kHardLink = 42;
    inline constexpr PROPID kPosixAttrib = 53;
    inline constexpr PROPID kNumVolumes = 76;
    inline constexpr PROPID kArcIsVolume = 77;
    inline constexpr PROPID kUnpackSize = 80;
}

// Archive-level property IDs match kpid*
namespace ExtractAskMode {
    inline constexpr Int32 kExtract = 0;
    inline constexpr Int32 kTest = 1;
    inline constexpr Int32 kSkip = 2;
}

namespace ExtractOpResult {
    inline constexpr Int32 kOK = 0;
    inline constexpr Int32 kUnsupportedMethod = 1;
    inline constexpr Int32 kDataError = 2;
    inline constexpr Int32 kCRCError = 3;
    inline constexpr Int32 kUnavailable = 4;
    inline constexpr Int32 kUnexpectedEnd = 5;
    inline constexpr Int32 kDataAfterEnd = 6;
    inline constexpr Int32 kIsNotArc = 7;
    inline constexpr Int32 kHeadersError = 8;
    inline constexpr Int32 kWrongPassword = 9;
}

namespace UpdateOpResult {
    inline constexpr Int32 kOK = 0;
    inline constexpr Int32 kError = 1;
}

namespace FileTimeType {
    inline constexpr UInt32 kWindows = 0;
}

struct IProgress : public IUnknown {
    virtual HRESULT STDMETHODCALLTYPE SetTotal(UInt64 total) = 0;
    virtual HRESULT STDMETHODCALLTYPE SetCompleted(const UInt64* completeValue) = 0;
};

struct ISequentialInStream : public IUnknown {
    virtual HRESULT STDMETHODCALLTYPE Read(void* data, UInt32 size, UInt32* processedSize) = 0;
};

struct ISequentialOutStream : public IUnknown {
    virtual HRESULT STDMETHODCALLTYPE Write(const void* data, UInt32 size, UInt32* processedSize) = 0;
};

struct IInStream : public ISequentialInStream {
    virtual HRESULT STDMETHODCALLTYPE Seek(Int64 offset, UInt32 seekOrigin, UInt64* newPosition) = 0;
};

struct IOutStream : public ISequentialOutStream {
    virtual HRESULT STDMETHODCALLTYPE Seek(Int64 offset, UInt32 seekOrigin, UInt64* newPosition) = 0;
    virtual HRESULT STDMETHODCALLTYPE SetSize(UInt64 newSize) = 0;
};

struct IStreamGetSize : public IUnknown {
    virtual HRESULT STDMETHODCALLTYPE GetSize(UInt64* size) = 0;
};

struct ICryptoGetTextPassword : public IUnknown {
    virtual HRESULT STDMETHODCALLTYPE CryptoGetTextPassword(BSTR* password) = 0;
};

struct ICryptoGetTextPassword2 : public IUnknown {
    virtual HRESULT STDMETHODCALLTYPE CryptoGetTextPassword2(Int32* passwordIsDefined, BSTR* password) = 0;
};

struct IArchiveOpenCallback : public IUnknown {
    virtual HRESULT STDMETHODCALLTYPE SetTotal(const UInt64* files, const UInt64* bytes) = 0;
    virtual HRESULT STDMETHODCALLTYPE SetCompleted(const UInt64* files, const UInt64* bytes) = 0;
};

struct IArchiveOpenVolumeCallback : public IUnknown {
    virtual HRESULT STDMETHODCALLTYPE GetProperty(PROPID propID, PROPVARIANT* value) = 0;
    virtual HRESULT STDMETHODCALLTYPE GetStream(const wchar_t* name, IInStream** inStream) = 0;
};

struct IArchiveExtractCallback : public IProgress {
    virtual HRESULT STDMETHODCALLTYPE GetStream(UInt32 index, ISequentialOutStream** outStream, Int32 askExtractMode) = 0;
    virtual HRESULT STDMETHODCALLTYPE PrepareOperation(Int32 askExtractMode) = 0;
    virtual HRESULT STDMETHODCALLTYPE SetOperationResult(Int32 opRes) = 0;
};

struct IArchiveUpdateCallback : public IProgress {
    virtual HRESULT STDMETHODCALLTYPE GetUpdateItemInfo(UInt32 index, Int32* newData, Int32* newProperties, UInt32* indexInArchive) = 0;
    virtual HRESULT STDMETHODCALLTYPE GetProperty(UInt32 index, PROPID propID, PROPVARIANT* value) = 0;
    virtual HRESULT STDMETHODCALLTYPE GetStream(UInt32 index, ISequentialInStream** inStream) = 0;
    virtual HRESULT STDMETHODCALLTYPE SetOperationResult(Int32 operationResult) = 0;
};

struct IInArchive : public IUnknown {
    virtual HRESULT STDMETHODCALLTYPE Open(IInStream* stream, const UInt64* maxCheckStartPosition, IArchiveOpenCallback* openCallback) = 0;
    virtual HRESULT STDMETHODCALLTYPE Close() = 0;
    virtual HRESULT STDMETHODCALLTYPE GetNumberOfItems(UInt32* numItems) = 0;
    virtual HRESULT STDMETHODCALLTYPE GetProperty(UInt32 index, PROPID propID, PROPVARIANT* value) = 0;
    virtual HRESULT STDMETHODCALLTYPE Extract(const UInt32* indices, UInt32 numItems, Int32 testMode, IArchiveExtractCallback* extractCallback) = 0;
    virtual HRESULT STDMETHODCALLTYPE GetArchiveProperty(PROPID propID, PROPVARIANT* value) = 0;
    virtual HRESULT STDMETHODCALLTYPE GetNumberOfProperties(UInt32* numProps) = 0;
    virtual HRESULT STDMETHODCALLTYPE GetPropertyInfo(UInt32 index, BSTR* name, PROPID* propID, VARTYPE* varType) = 0;
    virtual HRESULT STDMETHODCALLTYPE GetNumberOfArchiveProperties(UInt32* numProps) = 0;
    virtual HRESULT STDMETHODCALLTYPE GetArchivePropertyInfo(UInt32 index, BSTR* name, PROPID* propID, VARTYPE* varType) = 0;
};

struct IOutArchive : public IUnknown {
    virtual HRESULT STDMETHODCALLTYPE UpdateItems(ISequentialOutStream* outStream, UInt32 numItems, IArchiveUpdateCallback* updateCallback) = 0;
    virtual HRESULT STDMETHODCALLTYPE GetFileTimeType(UInt32* type) = 0;
};

struct ISetProperties : public IUnknown {
    virtual HRESULT STDMETHODCALLTYPE SetProperties(const wchar_t* const* names, const PROPVARIANT* values, UInt32 numProps) = 0;
};

// Exported function signatures from 7z.dll
using FnCreateObject = HRESULT(WINAPI*)(const GUID* clsID, const GUID* iid, void** outObject);
using FnGetNumberOfFormats = HRESULT(WINAPI*)(UInt32* numFormats);
using FnGetHandlerProperty2 = HRESULT(WINAPI*)(UInt32 index, PROPID propID, PROPVARIANT* value);

} // namespace quickarc::szabi
