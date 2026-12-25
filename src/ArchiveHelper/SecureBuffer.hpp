#pragma once

#include <windows.h>
#include <string>
#include <vector>
#include <cstring>

namespace quickarc {

// Security-sensitive string buffer that wipes backing memory on clear/destruction.
class SecureStringBuffer {
public:
    SecureStringBuffer() = default;

    explicit SecureStringBuffer(const std::wstring& value) {
        assign(value);
    }

    ~SecureStringBuffer() {
        clear();
    }

    SecureStringBuffer(const SecureStringBuffer&) = delete;
    SecureStringBuffer& operator=(const SecureStringBuffer&) = delete;

    SecureStringBuffer(SecureStringBuffer&& other) noexcept
        : data_(std::move(other.data_)) {
        other.clear();
    }

    SecureStringBuffer& operator=(SecureStringBuffer&& other) noexcept {
        if (this != &other) {
            clear();
            data_ = std::move(other.data_);
            other.clear();
        }
        return *this;
    }

    void assign(const std::wstring& value) {
        clear();
        data_.assign(value.begin(), value.end());
    }

    void assign_utf8(const std::string& utf8) {
        clear();
        if (utf8.empty()) {
            return;
        }
        int needed = MultiByteToWideChar(CP_UTF8, 0, utf8.data(), static_cast<int>(utf8.size()), nullptr, 0);
        if (needed <= 0) {
            return;
        }
        data_.resize(static_cast<size_t>(needed));
        MultiByteToWideChar(CP_UTF8, 0, utf8.data(), static_cast<int>(utf8.size()), data_.data(), needed);
    }

    void clear() noexcept {
        if (!data_.empty()) {
            SecureZeroMemory(data_.data(), data_.size() * sizeof(wchar_t));
            data_.clear();
            data_.shrink_to_fit();
        }
    }

    bool empty() const noexcept { return data_.empty(); }
    size_t size() const noexcept { return data_.size(); }
    const wchar_t* data() const noexcept { return data_.data(); }

    // Exposes raw mutable pointer ONLY for verification tests (e.g. checking wiped memory).
    const wchar_t* raw_ptr_for_test() const noexcept { return data_.empty() ? nullptr : data_.data(); }

    std::wstring copy_wide() const {
        return std::wstring(data_.begin(), data_.end());
    }

private:
    std::vector<wchar_t> data_;
};

// Helper to wipe a temporary std::wstring or std::string in-place before exit.
inline void WipeString(std::wstring& s) noexcept {
    if (!s.empty()) {
        SecureZeroMemory(s.data(), s.size() * sizeof(wchar_t));
        s.clear();
    }
}

inline void WipeString(std::string& s) noexcept {
    if (!s.empty()) {
        SecureZeroMemory(s.data(), s.size());
        s.clear();
    }
}

inline std::wstring Utf8ToWide(const std::string& utf8) {
    if (utf8.empty()) return {};
    int needed = MultiByteToWideChar(CP_UTF8, 0, utf8.data(), static_cast<int>(utf8.size()), nullptr, 0);
    if (needed <= 0) return {};
    std::wstring out(static_cast<size_t>(needed), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, utf8.data(), static_cast<int>(utf8.size()), out.data(), needed);
    return out;
}

inline std::string WideToUtf8(const std::wstring& wide) {
    if (wide.empty()) return {};
    int needed = WideCharToMultiByte(CP_UTF8, 0, wide.data(), static_cast<int>(wide.size()), nullptr, 0, nullptr, nullptr);
    if (needed <= 0) return {};
    std::string out(static_cast<size_t>(needed), '\0');
    WideCharToMultiByte(CP_UTF8, 0, wide.data(), static_cast<int>(wide.size()), out.data(), needed, nullptr, nullptr);
    return out;
}

} // namespace quickarc
