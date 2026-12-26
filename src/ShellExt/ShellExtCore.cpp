#include "ShellExtCore.hpp"

#include <windows.h>
#include <objbase.h>
#include <shlobj.h>
#include <algorithm>
#include <cwctype>
#include <filesystem>
#include <fstream>
#include <set>

namespace fs = std::filesystem;

namespace quickarc::shell {
namespace {

std::wstring ToLower(std::wstring s) {
    std::transform(s.begin(), s.end(), s.begin(), [](wchar_t c) {
        return static_cast<wchar_t>(std::towlower(c));
    });
    return s;
}

std::wstring StripArchiveExt(const std::wstring& filename) {
    static const std::vector<std::wstring> kMulti = { L".tar.gz", L".tar.bz2", L".tar.xz", L".tar.zst" };
    std::wstring lower = ToLower(filename);
    for (const auto& ext : kMulti) {
        if (lower.size() > ext.size() && lower.compare(lower.size() - ext.size(), ext.size(), ext) == 0) {
            return filename.substr(0, filename.size() - ext.size());
        }
    }
    fs::path p(filename);
    return p.stem().empty() ? filename : p.stem().wstring();
}

std::string WideToUtf8(const std::wstring& wide) {
    if (wide.empty()) return {};
    int n = WideCharToMultiByte(CP_UTF8, 0, wide.data(), static_cast<int>(wide.size()), nullptr, 0, nullptr, nullptr);
    if (n <= 0) return {};
    std::string out(static_cast<size_t>(n), '\0');
    WideCharToMultiByte(CP_UTF8, 0, wide.data(), static_cast<int>(wide.size()), out.data(), n, nullptr, nullptr);
    return out;
}

std::wstring Utf8ToWide(const std::string& utf8) {
    if (utf8.empty()) return {};
    int n = MultiByteToWideChar(CP_UTF8, 0, utf8.data(), static_cast<int>(utf8.size()), nullptr, 0);
    if (n <= 0) return {};
    std::wstring out(static_cast<size_t>(n), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, utf8.data(), static_cast<int>(utf8.size()), out.data(), n);
    return out;
}

std::wstring MakeGuidString() {
    GUID g{};
    CoCreateGuid(&g);
    wchar_t buf[64]{};
    StringFromGUID2(g, buf, 64);
    std::wstring s(buf);
    if (!s.empty() && s.front() == L'{') s.erase(s.begin());
    if (!s.empty() && s.back() == L'}') s.pop_back();
    return s;
}

} // namespace

bool ShellExtCore::IsArchivePath(const std::wstring& path) {
    static const std::set<std::wstring> kArchiveExts = {
        L".zip", L".7z", L".rar", L".tar", L".gz", L".tgz",
        L".bz2", L".xz", L".zst", L".tzst", L".iso", L".001"
    };
    std::wstring lower = ToLower(path);
    static const std::vector<std::wstring> kCompound = { L".tar.gz", L".tar.bz2", L".tar.xz", L".tar.zst" };
    for (const auto& c : kCompound) {
        if (lower.size() > c.size() && lower.compare(lower.size() - c.size(), c.size(), c) == 0) {
            return true;
        }
    }
    std::wstring ext = ToLower(fs::path(path).extension().wstring());
    return kArchiveExts.count(ext) > 0;
}

std::wstring ShellExtCore::GetSuggestedBaseName(const std::vector<std::wstring>& paths) {
    if (paths.empty()) return L"Archive";
    if (paths.size() == 1) {
        fs::path p(paths[0]);
        std::wstring fname = p.filename().wstring();
        if (IsArchivePath(paths[0])) {
            return StripArchiveExt(fname);
        }
        return fs::is_directory(p) ? fname : (p.stem().empty() ? fname : p.stem().wstring());
    }
    fs::path parent = fs::path(paths[0]).parent_path();
    std::wstring pname = parent.filename().wstring();
    return pname.empty() ? L"Archive" : pname;
}

std::vector<ContextMenuItem> ShellExtCore::BuildMenuItems(const std::vector<std::wstring>& selectedPaths) {
    if (selectedPaths.empty()) return {};

    bool allArchives = true;
    for (const auto& p : selectedPaths) {
        if (!IsArchivePath(p)) {
            allArchives = false;
            break;
        }
    }

    std::wstring base = GetSuggestedBaseName(selectedPaths);
    if (allArchives) {
        if (selectedPaths.size() > 1) {
            return {
                { "smart-extract", L"智能批量解压 (" + std::to_wstring(selectedPaths.size()) + L" 个)" },
                { "extract-to", L"批量解压到…" },
                { "extract-here", L"批量解压到当前文件夹" },
                { "batch-extract", L"批量解压向导…" },
            };
        }
        return {
            { "smart-extract", L"智能解压" },
            { "extract-here", L"解压到当前文件夹" },
            { "extract-to", L"解压到…" },
            { "open", L"用 QuickArc 打开" },
        };
    }

    return {
        { "quick-zip", L"一键压为 " + base + L".zip" },
        { "add-to-archive", L"添加到压缩文件…" },
    };
}

bool ShellExtCore::WriteTargetsListFile(const std::vector<std::wstring>& paths, std::wstring& outFilePath) {
    PWSTR localAppData = nullptr;
    fs::path invokeDir;
    if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_LocalAppData, 0, nullptr, &localAppData)) && localAppData) {
        invokeDir = fs::path(localAppData) / L"QuickArc" / L"invoke";
        CoTaskMemFree(localAppData);
    } else {
        invokeDir = fs::temp_directory_path() / L"QuickArc" / L"invoke";
    }

    std::error_code ec;
    fs::create_directories(invokeDir, ec);
    if (ec) return false;

    fs::path file = invokeDir / (MakeGuidString() + L".lst");
    std::ofstream out(file, std::ios::binary | std::ios::trunc);
    if (!out) return false;

    for (const auto& p : paths) {
        std::string line = WideToUtf8(p) + "\n";
        out.write(line.data(), static_cast<std::streamsize>(line.size()));
    }
    out.close();
    if (!out.good()) return false;

    outFilePath = file.wstring();
    return true;
}

std::wstring ShellExtCore::BuildLaunchCommandLine(
    const std::wstring& uiExePath,
    const std::string& action,
    const std::wstring& targetsListFile) {
    return L"\"" + uiExePath + L"\" --action " + Utf8ToWide(action) + L" --targets-file \"" + targetsListFile + L"\"";
}

std::wstring ShellExtCore::ResolveUiExePath(const std::wstring& dllDirectory) {
    // 1. Prefer registered single-file QuickArc.exe path in HKCU
    wchar_t buf[MAX_PATH * 2]{};
    DWORD bytes = sizeof(buf);
    if (RegGetValueW(
            HKEY_CURRENT_USER,
            L"Software\\QuickArc",
            L"ExePath",
            RRF_RT_REG_SZ,
            nullptr,
            buf,
            &bytes) == ERROR_SUCCESS) {
        std::wstring regPath(buf);
        if (!regPath.empty() && fs::exists(regPath)) {
            return regPath;
        }
    }

    // 2. Fallback beside the DLL (single-file or unpacked dev layout)
    fs::path single = fs::path(dllDirectory) / L"QuickArc.exe";
    if (fs::exists(single)) return single.wstring();

    fs::path legacy = fs::path(dllDirectory) / L"QuickArc.UI.exe";
    if (fs::exists(legacy)) return legacy.wstring();

    return single.wstring();
}

bool ShellExtCore::LaunchAction(
    const std::wstring& dllDirectory,
    const std::string& action,
    const std::vector<std::wstring>& paths) {
    if (paths.empty()) return false;
    std::wstring listFile;
    if (!WriteTargetsListFile(paths, listFile)) return false;

    std::wstring uiExePath = ResolveUiExePath(dllDirectory);
    fs::path uiExe(uiExePath);
    std::wstring workDir = uiExe.parent_path().empty() ? dllDirectory : uiExe.parent_path().wstring();
    std::wstring cmdLine = BuildLaunchCommandLine(uiExePath, action, listFile);

    STARTUPINFOW si{};
    si.cb = sizeof(si);
    PROCESS_INFORMATION pi{};
    BOOL ok = CreateProcessW(
        uiExePath.c_str(),
        cmdLine.data(),
        nullptr,
        nullptr,
        FALSE,
        0,
        nullptr,
        workDir.c_str(),
        &si,
        &pi);
    if (!ok) {
        std::error_code ec;
        fs::remove(listFile, ec);
        return false;
    }
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    return true;
}

} // namespace quickarc::shell
