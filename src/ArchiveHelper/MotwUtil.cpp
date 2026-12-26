#include "MotwUtil.hpp"

#include <windows.h>
#include <vector>

namespace quickarc {
namespace {

constexpr const wchar_t* kZoneStreamSuffix = L":Zone.Identifier";

bool WriteRawStream(const std::wstring& filePath, const std::string& content) {
    std::wstring adsPath = filePath + kZoneStreamSuffix;
    HANDLE h = CreateFileW(
        adsPath.c_str(),
        GENERIC_WRITE,
        FILE_SHARE_READ,
        nullptr,
        CREATE_ALWAYS,
        FILE_ATTRIBUTE_NORMAL,
        nullptr);
    if (h == INVALID_HANDLE_VALUE) {
        return false;
    }
    DWORD written = 0;
    BOOL ok = WriteFile(h, content.data(), static_cast<DWORD>(content.size()), &written, nullptr);
    CloseHandle(h);
    return ok && written == static_cast<DWORD>(content.size());
}

} // namespace

std::string MotwUtil::ReadMotw(const std::wstring& filePath) {
    std::wstring adsPath = filePath + kZoneStreamSuffix;
    HANDLE h = CreateFileW(
        adsPath.c_str(),
        GENERIC_READ,
        FILE_SHARE_READ | FILE_SHARE_WRITE,
        nullptr,
        OPEN_EXISTING,
        FILE_ATTRIBUTE_NORMAL,
        nullptr);
    if (h == INVALID_HANDLE_VALUE) {
        return {};
    }
    LARGE_INTEGER sz{};
    if (!GetFileSizeEx(h, &sz) || sz.QuadPart <= 0 || sz.QuadPart > 64 * 1024) {
        CloseHandle(h);
        return {};
    }
    std::string buf(static_cast<size_t>(sz.QuadPart), '\0');
    DWORD read = 0;
    BOOL ok = ReadFile(h, buf.data(), static_cast<DWORD>(buf.size()), &read, nullptr);
    CloseHandle(h);
    if (!ok) return {};
    buf.resize(read);
    return buf;
}

bool MotwUtil::CopyMotw(const std::wstring& sourceArchivePath, const std::wstring& targetFilePath) {
    std::string motw = ReadMotw(sourceArchivePath);
    if (motw.empty()) {
        return false;
    }
    return WriteRawStream(targetFilePath, motw);
}

bool MotwUtil::WriteRawMotw(const std::wstring& targetFilePath, const std::string& rawMotwContent) {
    if (rawMotwContent.empty()) {
        return false;
    }
    return WriteRawStream(targetFilePath, rawMotwContent);
}

bool MotwUtil::WriteSandboxMotw(const std::wstring& targetFilePath) {
    static constexpr const char* kInternetZone = "[ZoneTransfer]\r\nZoneId=3\r\n";
    return WriteRawStream(targetFilePath, kInternetZone);
}

} // namespace quickarc
