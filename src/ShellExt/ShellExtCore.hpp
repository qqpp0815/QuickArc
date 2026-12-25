#pragma once

#include <string>
#include <vector>

namespace quickarc::shell {

struct ContextMenuItem {
    std::string action;   // smart-extract | extract-here | extract-to-folder | open | quick-zip | add-to-archive
    std::wstring label;   // Localized Chinese label shown in Explorer
};

class ShellExtCore {
public:
    static bool IsArchivePath(const std::wstring& path);
    static std::wstring GetSuggestedBaseName(const std::vector<std::wstring>& paths);

    // Zero-clutter adaptive menu (max 4 items for archives, 2 items for normal files).
    static std::vector<ContextMenuItem> BuildMenuItems(const std::vector<std::wstring>& selectedPaths);

    // Writes UTF-8 (no BOM) newline-delimited paths to %LOCALAPPDATA%\QuickArc\invoke\<guid>.lst
    static bool WriteTargetsListFile(const std::vector<std::wstring>& paths, std::wstring& outFilePath);

    // Builds CreateProcessW command line: "<exePath>" --action <action> --targets-file "<listFile>"
    static std::wstring BuildLaunchCommandLine(
        const std::wstring& uiExePath,
        const std::string& action,
        const std::wstring& targetsListFile);

    // Resolves QuickArc UI executable (HKCU\Software\QuickArc\ExePath -> QuickArc.exe -> QuickArc.UI.exe).
    static std::wstring ResolveUiExePath(const std::wstring& dllDirectory);

    // Launches QuickArc.exe directly without cmd.exe.
    static bool LaunchAction(
        const std::wstring& dllDirectory,
        const std::string& action,
        const std::vector<std::wstring>& paths);
};

} // namespace quickarc::shell
