#pragma once

#include <windows.h>
#include <string>

namespace quickarc::shell {

// Unique CLSIDs for QuickArc dual-track Shell COM extension.
// Classic IContextMenu: {E7B42A10-8C9E-4F12-9A3B-5C6D7E8F9001}
inline constexpr GUID CLSID_QuickArcClassicMenu = {
    0xE7B42A10, 0x8C9E, 0x4F12, { 0x9A, 0x3B, 0x5C, 0x6D, 0x7E, 0x8F, 0x90, 0x01 }
};

// Win11 IExplorerCommand (root menu with 4 zero-clutter adaptive subcommands)
// {E7B42A10-8C9E-4F12-9A3B-5C6D7E8F9002}
inline constexpr GUID CLSID_QuickArcSmartExtractCmd = {
    0xE7B42A10, 0x8C9E, 0x4F12, { 0x9A, 0x3B, 0x5C, 0x6D, 0x7E, 0x8F, 0x90, 0x02 }
};
// {E7B42A10-8C9E-4F12-9A3B-5C6D7E8F9003}
inline constexpr GUID CLSID_QuickArcRootCommand = {
    0xE7B42A10, 0x8C9E, 0x4F12, { 0x9A, 0x3B, 0x5C, 0x6D, 0x7E, 0x8F, 0x90, 0x03 }
};

extern HINSTANCE g_hInstance;
extern LONG g_dllRefCount;

std::wstring GetModuleDirectory();
HRESULT CreateClassicContextMenu(REFIID riid, void** ppv);
HRESULT CreateExplorerCommand(REFIID riid, void** ppv);

} // namespace quickarc::shell
