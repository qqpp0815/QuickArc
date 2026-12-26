#include "ShellExtCore.hpp"

#include <objbase.h>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>

namespace fs = std::filesystem;
using namespace quickarc::shell;

static int g_passed = 0;
static int g_failed = 0;

#define CHECK(expr, msg) do { \
    if (expr) { g_passed++; } \
    else { g_failed++; std::cerr << "[FAIL] " << msg << " (" << __LINE__ << ")\n"; } \
} while (0)

int main() {
    CoInitializeEx(nullptr, COINIT_MULTITHREADED);

    CHECK(ShellExtCore::IsArchivePath(L"C:\\a\\b.zip"), "zip detected");
    CHECK(ShellExtCore::IsArchivePath(L"C:\\a\\b.tar.zst"), "tar.zst detected");
    CHECK(ShellExtCore::IsArchivePath(L"C:\\a\\b.rar"), "rar detected");
    CHECK(ShellExtCore::IsArchivePath(L"C:\\a\\b.7z.001"), "001 detected");
    CHECK(!ShellExtCore::IsArchivePath(L"C:\\a\\notes.txt"), "txt not archive");

    auto arcMenu = ShellExtCore::BuildMenuItems({ L"C:\\data\\资料包.7z" });
    CHECK(arcMenu.size() == 4, "Archive menu has exactly 4 zero-clutter items");
    CHECK(arcMenu[0].action == "smart-extract", "First item is smart-extract");
    CHECK(arcMenu[2].action == "extract-to" && arcMenu[2].label == L"解压到…", "Third item prompts user with 解压到…");

    auto multiArcMenu = ShellExtCore::BuildMenuItems({ L"C:\\data\\a.zip", L"C:\\data\\b.7z" });
    CHECK(multiArcMenu.size() == 4, "Multi-archive menu has 4 batch items");
    CHECK(multiArcMenu[0].action == "smart-extract" && multiArcMenu[0].label.find(L"2") != std::wstring::npos, "Multi-archive smart-extract shows count");
    CHECK(multiArcMenu[1].action == "extract-to", "Multi-archive menu lets user pick destination folder");
    CHECK(multiArcMenu[3].action == "batch-extract", "Multi-archive menu includes batch-extract wizard");

    auto fileMenu = ShellExtCore::BuildMenuItems({ L"C:\\data\\report.docx" });
    CHECK(fileMenu.size() == 2, "Normal file menu has 2 direct items");
    CHECK(fileMenu[0].action == "quick-zip", "First item is quick-zip");
    CHECK(fileMenu[0].label.find(L"report.zip") != std::wstring::npos, "Quick-zip label matches file name");

    std::wstring lstPath;
    CHECK(ShellExtCore::WriteTargetsListFile({ L"C:\\中文\\a.zip", L"D:\\b.txt" }, lstPath), "WriteTargetsListFile succeeds");
    CHECK(fs::exists(lstPath), "Targets list file exists");
    {
        std::ifstream f(lstPath, std::ios::binary);
        std::string content((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
        CHECK(content.find("a.zip") != std::string::npos && content.find("b.txt") != std::string::npos, "UTF-8 paths persisted");
    }

    auto cmd = ShellExtCore::BuildLaunchCommandLine(L"C:\\QuickArc\\QuickArc.exe", "smart-extract", lstPath);
    CHECK(cmd.find(L"--action smart-extract --targets-file") != std::wstring::npos, "Command line matches contract");

    auto resolvedFallback = ShellExtCore::ResolveUiExePath(L"C:\\NonExistentQuickArcDir");
    CHECK(!resolvedFallback.empty(), "ResolveUiExePath returns non-empty path");

    // Verify local QuickArc.exe fallback resolution in temp dir
    fs::path tmpDir = fs::temp_directory_path() / "quickarc_shellext_resolve";
    std::error_code rec;
    fs::remove_all(tmpDir, rec);
    fs::create_directories(tmpDir, rec);
    {
        std::ofstream(tmpDir / "QuickArc.exe") << "stub";
    }
    auto resolvedLocal = ShellExtCore::ResolveUiExePath(tmpDir.wstring());
    CHECK(resolvedLocal.find(L"QuickArc.exe") != std::wstring::npos, "ResolveUiExePath resolves QuickArc.exe");
    fs::remove_all(tmpDir, rec);

    std::error_code ec;
    fs::remove(lstPath, ec);
    CoUninitialize();

    std::cout << "ShellExtTests: " << g_passed << " passed, " << g_failed << " failed.\n";
    return g_failed == 0 ? 0 : 1;
}
