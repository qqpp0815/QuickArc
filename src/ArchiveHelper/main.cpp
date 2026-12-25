#include "NamedPipeServer.hpp"
#include "SevenZipEngine.hpp"

#include <windows.h>
#include <objbase.h>
#include <string>

int wmain(int argc, wchar_t* argv[]) {
    std::wstring pipeName;
    std::wstring dllPath;

    // Strictly only accepts --pipe and optional --dll. Passwords NEVER pass via CLI.
    for (int i = 1; i < argc; ++i) {
        std::wstring arg = argv[i];
        if (arg == L"--pipe" && i + 1 < argc) {
            pipeName = argv[++i];
        } else if (arg == L"--dll" && i + 1 < argc) {
            dllPath = argv[++i];
        } else if (arg == L"--password" || arg == L"-p") {
            return 10; // Hard refusal of CLI passwords
        }
    }

    if (pipeName.empty()) {
        return 1;
    }

    HRESULT hr = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    quickarc::SevenZipEngine engine(dllPath);
    quickarc::NamedPipeServer server(pipeName, engine);
    int code = server.Run();
    if (SUCCEEDED(hr)) {
        CoUninitialize();
    }
    return code;
}
