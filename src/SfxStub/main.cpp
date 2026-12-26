#include "SfxExtractor.hpp"

#include <windows.h>
#include <commctrl.h>
#include <shellapi.h>
#include <shobjidl.h>
#include <atomic>
#include <memory>
#include <string>
#include <thread>

#pragma comment(linker, "/manifestdependency:\"type='win32' name='Microsoft.Windows.Common-Controls' version='6.0.0.0' processorArchitecture='*' publicKeyToken='6595b64144ccf1df' language='*'\"")

namespace {

using namespace quickarc::sfx;

constexpr INT_PTR IDC_MSG_EDIT = 1001;
constexpr INT_PTR IDC_DEST_EDIT = 1002;
constexpr INT_PTR IDC_BROWSE_BTN = 1003;
constexpr INT_PTR IDC_OVERWRITE_CHK = 1004;
constexpr INT_PTR IDC_OPENFOLDER_CHK = 1005;
constexpr INT_PTR IDC_PROGRESS = 1006;
constexpr INT_PTR IDC_STATUS_TXT = 1007;
constexpr INT_PTR IDC_EXTRACT_BTN = 1008;
constexpr INT_PTR IDC_CANCEL_BTN = 1009;

constexpr UINT WM_SFX_PROGRESS = WM_APP + 1;
constexpr UINT WM_SFX_DONE = WM_APP + 2;

struct ProgressPayload {
    int percent = 0;
    std::wstring currentFile;
};

struct DonePayload {
    SfxExtractResult result;
    std::wstring destDir;
    bool openFolder = false;
};

struct AppState {
    std::wstring exePath;
    SfxConfig config;
    HWND hwnd = nullptr;
    HWND msgEdit = nullptr;
    HWND destEdit = nullptr;
    HWND browseBtn = nullptr;
    HWND overwriteChk = nullptr;
    HWND openFolderChk = nullptr;
    HWND progressBar = nullptr;
    HWND statusTxt = nullptr;
    HWND extractBtn = nullptr;
    HWND cancelBtn = nullptr;
    HFONT font = nullptr;
    HFONT boldFont = nullptr;
    int dpi = 96;
    std::atomic_bool extracting{false};
    std::atomic_bool cancelFlag{false};
    std::thread worker;
};

int Scale(const AppState* s, int px) {
    return MulDiv(px, s ? s->dpi : 96, 96);
}

std::wstring GetCurrentExePath() {
    std::wstring buf(MAX_PATH, L'\0');
    for (;;) {
        DWORD n = GetModuleFileNameW(nullptr, buf.data(), static_cast<DWORD>(buf.size()));
        if (n == 0) return L"";
        if (n < buf.size() - 1) {
            buf.resize(n);
            return buf;
        }
        buf.resize(buf.size() * 2);
    }
}

void EnableDpiAwareness() {
    HMODULE user32 = GetModuleHandleW(L"user32.dll");
    if (!user32) return;
    using FnSetCtx = BOOL(WINAPI*)(DPI_AWARENESS_CONTEXT);
    auto fn = reinterpret_cast<FnSetCtx>(GetProcAddress(user32, "SetProcessDpiAwarenessContext"));
    if (fn) fn(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
}

bool PickFolder(HWND owner, std::wstring& outDir) {
    IFileOpenDialog* dlg = nullptr;
    if (FAILED(CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&dlg))) || !dlg) {
        return false;
    }
    DWORD opts = 0;
    dlg->GetOptions(&opts);
    dlg->SetOptions(opts | FOS_PICKFOLDERS | FOS_FORCEFILESYSTEM);
    dlg->SetTitle(L"选择解压目标文件夹");
    bool ok = false;
    if (SUCCEEDED(dlg->Show(owner))) {
        IShellItem* item = nullptr;
        if (SUCCEEDED(dlg->GetResult(&item)) && item) {
            PWSTR path = nullptr;
            if (SUCCEEDED(item->GetDisplayName(SIGDN_FILESYSPATH, &path)) && path) {
                outDir = path;
                CoTaskMemFree(path);
                ok = true;
            }
            item->Release();
        }
    }
    dlg->Release();
    return ok;
}

void StartExtraction(AppState* s) {
    if (s->extracting.load()) return;

    wchar_t destBuf[MAX_PATH * 4]{};
    GetWindowTextW(s->destEdit, destBuf, static_cast<int>(std::size(destBuf)));
    std::wstring destDir(destBuf);
    if (destDir.empty()) {
        MessageBoxW(s->hwnd, L"请选择解压目标文件夹。", s->config.title.c_str(), MB_OK | MB_ICONWARNING);
        return;
    }

    bool overwrite = SendMessageW(s->overwriteChk, BM_GETCHECK, 0, 0) == BST_CHECKED;
    bool openFolder = SendMessageW(s->openFolderChk, BM_GETCHECK, 0, 0) == BST_CHECKED;

    s->extracting.store(true);
    s->cancelFlag.store(false);
    EnableWindow(s->extractBtn, FALSE);
    EnableWindow(s->browseBtn, FALSE);
    EnableWindow(s->destEdit, FALSE);
    EnableWindow(s->overwriteChk, FALSE);
    EnableWindow(s->openFolderChk, FALSE);
    SetWindowTextW(s->statusTxt, L"正在解压…");
    SendMessageW(s->progressBar, PBM_SETPOS, 0, 0);

    if (s->worker.joinable()) s->worker.join();
    s->worker = std::thread([s, destDir, overwrite, openFolder]() {
        auto res = ExtractSfxArchive(
            s->exePath,
            destDir,
            overwrite,
            [s](const SfxProgress& p) {
                auto* payload = new ProgressPayload{ p.percent, p.currentFile };
                if (!PostMessageW(s->hwnd, WM_SFX_PROGRESS, 0, reinterpret_cast<LPARAM>(payload))) {
                    delete payload;
                }
            },
            s->cancelFlag);
        auto* done = new DonePayload{ std::move(res), destDir, openFolder };
        if (!PostMessageW(s->hwnd, WM_SFX_DONE, 0, reinterpret_cast<LPARAM>(done))) {
            delete done;
        }
    });
}

void ApplyFont(HWND ctrl, HFONT font) {
    if (ctrl && font) SendMessageW(ctrl, WM_SETFONT, reinterpret_cast<WPARAM>(font), TRUE);
}

LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    auto* s = reinterpret_cast<AppState*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    switch (msg) {
        case WM_CREATE: {
            auto* cs = reinterpret_cast<CREATESTRUCTW*>(lp);
            s = static_cast<AppState*>(cs->lpCreateParams);
            SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(s));
            s->hwnd = hwnd;

            HDC hdc = GetDC(hwnd);
            if (hdc) {
                s->dpi = GetDeviceCaps(hdc, LOGPIXELSY);
                ReleaseDC(hwnd, hdc);
            }
            s->font = CreateFontW(-Scale(s, 13), 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE,
                DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
                DEFAULT_PITCH | FF_SWISS, L"Microsoft YaHei UI");
            s->boldFont = CreateFontW(-Scale(s, 14), 0, 0, 0, FW_SEMIBOLD, FALSE, FALSE, FALSE,
                DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
                DEFAULT_PITCH | FF_SWISS, L"Microsoft YaHei UI");

            int pad = Scale(s, 18);
            int w = Scale(s, 500) - pad * 2;
            int y = Scale(s, 14);

            HWND hdr = CreateWindowExW(0, L"STATIC", s->config.title.c_str(),
                WS_CHILD | WS_VISIBLE, pad, y, w, Scale(s, 24), hwnd, nullptr, nullptr, nullptr);
            ApplyFont(hdr, s->boldFont);
            y += Scale(s, 28);

            if (!s->config.welcomeMessage.empty()) {
                s->msgEdit = CreateWindowExW(WS_EX_CLIENTEDGE, L"EDIT", s->config.welcomeMessage.c_str(),
                    WS_CHILD | WS_VISIBLE | ES_MULTILINE | ES_READONLY | WS_VSCROLL | ES_AUTOVSCROLL,
                    pad, y, w, Scale(s, 72), hwnd, reinterpret_cast<HMENU>(IDC_MSG_EDIT), nullptr, nullptr);
                ApplyFont(s->msgEdit, s->font);
                y += Scale(s, 82);
            }

            HWND destLbl = CreateWindowExW(0, L"STATIC", L"解压目标文件夹：",
                WS_CHILD | WS_VISIBLE, pad, y, w, Scale(s, 20), hwnd, nullptr, nullptr, nullptr);
            ApplyFont(destLbl, s->font);
            y += Scale(s, 22);

            std::wstring defaultDir = ResolveDefaultDestination(s->exePath, s->config);
            int browseW = Scale(s, 76);
            s->destEdit = CreateWindowExW(WS_EX_CLIENTEDGE, L"EDIT", defaultDir.c_str(),
                WS_CHILD | WS_VISIBLE | ES_AUTOHSCROLL,
                pad, y, w - browseW - Scale(s, 8), Scale(s, 26), hwnd, reinterpret_cast<HMENU>(IDC_DEST_EDIT), nullptr, nullptr);
            ApplyFont(s->destEdit, s->font);

            s->browseBtn = CreateWindowExW(0, L"BUTTON", L"浏览…",
                WS_CHILD | WS_VISIBLE | BS_PUSHBUTTON,
                pad + w - browseW, y, browseW, Scale(s, 26), hwnd, reinterpret_cast<HMENU>(IDC_BROWSE_BTN), nullptr, nullptr);
            ApplyFont(s->browseBtn, s->font);
            y += Scale(s, 36);

            s->overwriteChk = CreateWindowExW(0, L"BUTTON", L"覆盖已存在文件",
                WS_CHILD | WS_VISIBLE | BS_AUTOCHECKBOX,
                pad, y, Scale(s, 180), Scale(s, 22), hwnd, reinterpret_cast<HMENU>(IDC_OVERWRITE_CHK), nullptr, nullptr);
            ApplyFont(s->overwriteChk, s->font);
            SendMessageW(s->overwriteChk, BM_SETCHECK, s->config.overwriteByDefault ? BST_CHECKED : BST_UNCHECKED, 0);

            s->openFolderChk = CreateWindowExW(0, L"BUTTON", L"解压完成后打开目标文件夹",
                WS_CHILD | WS_VISIBLE | BS_AUTOCHECKBOX,
                pad + Scale(s, 190), y, Scale(s, 240), Scale(s, 22), hwnd, reinterpret_cast<HMENU>(IDC_OPENFOLDER_CHK), nullptr, nullptr);
            ApplyFont(s->openFolderChk, s->font);
            SendMessageW(s->openFolderChk, BM_SETCHECK, s->config.openFolderAfterExtract ? BST_CHECKED : BST_UNCHECKED, 0);
            y += Scale(s, 32);

            s->progressBar = CreateWindowExW(0, PROGRESS_CLASSW, nullptr,
                WS_CHILD | WS_VISIBLE | PBS_SMOOTH,
                pad, y, w, Scale(s, 18), hwnd, reinterpret_cast<HMENU>(IDC_PROGRESS), nullptr, nullptr);
            SendMessageW(s->progressBar, PBM_SETRANGE, 0, MAKELPARAM(0, 100));
            y += Scale(s, 24);

            std::wstring readyTxt = L"就绪 · 共 " + std::to_wstring(s->config.entryCount) + L" 个条目";
            s->statusTxt = CreateWindowExW(0, L"STATIC", readyTxt.c_str(),
                WS_CHILD | WS_VISIBLE | SS_PATHELLIPSIS,
                pad, y, w, Scale(s, 20), hwnd, reinterpret_cast<HMENU>(IDC_STATUS_TXT), nullptr, nullptr);
            ApplyFont(s->statusTxt, s->font);
            y += Scale(s, 30);

            int btnW = Scale(s, 96);
            int btnH = Scale(s, 30);
            s->cancelBtn = CreateWindowExW(0, L"BUTTON", L"取消",
                WS_CHILD | WS_VISIBLE | BS_PUSHBUTTON,
                pad + w - btnW, y, btnW, btnH, hwnd, reinterpret_cast<HMENU>(IDC_CANCEL_BTN), nullptr, nullptr);
            ApplyFont(s->cancelBtn, s->font);

            s->extractBtn = CreateWindowExW(0, L"BUTTON", L"立即解压",
                WS_CHILD | WS_VISIBLE | BS_DEFPUSHBUTTON,
                pad + w - btnW * 2 - Scale(s, 10), y, btnW, btnH, hwnd, reinterpret_cast<HMENU>(IDC_EXTRACT_BTN), nullptr, nullptr);
            ApplyFont(s->extractBtn, s->font);
            return 0;
        }
        case WM_COMMAND: {
            if (!s) break;
            int id = LOWORD(wp);
            if (id == IDC_BROWSE_BTN) {
                std::wstring chosen;
                if (PickFolder(hwnd, chosen)) {
                    SetWindowTextW(s->destEdit, chosen.c_str());
                }
            } else if (id == IDC_EXTRACT_BTN) {
                StartExtraction(s);
            } else if (id == IDC_CANCEL_BTN) {
                if (s->extracting.load()) {
                    s->cancelFlag.store(true);
                    SetWindowTextW(s->statusTxt, L"正在取消…");
                } else {
                    DestroyWindow(hwnd);
                }
            }
            return 0;
        }
        case WM_SFX_PROGRESS: {
            std::unique_ptr<ProgressPayload> p(reinterpret_cast<ProgressPayload*>(lp));
            if (s && p) {
                SendMessageW(s->progressBar, PBM_SETPOS, static_cast<WPARAM>(p->percent), 0);
                std::wstring txt = std::to_wstring(p->percent) + L"% — " + p->currentFile;
                SetWindowTextW(s->statusTxt, txt.c_str());
            }
            return 0;
        }
        case WM_SFX_DONE: {
            std::unique_ptr<DonePayload> d(reinterpret_cast<DonePayload*>(lp));
            if (s && d) {
                if (s->worker.joinable()) s->worker.join();
                s->extracting.store(false);
                if (d->result.ok) {
                    SendMessageW(s->progressBar, PBM_SETPOS, 100, 0);
                    SetWindowTextW(s->statusTxt, L"解压完成");
                    if (d->openFolder) {
                        ShellExecuteW(nullptr, L"open", d->destDir.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
                    }
                    std::wstring msgText = L"解压完成！共提取 " + std::to_wstring(d->result.extractedFiles) + L" 个文件。";
                    if (d->result.skippedFiles > 0) {
                        msgText += L"\n跳过已存在文件：" + std::to_wstring(d->result.skippedFiles) + L" 个。";
                    }
                    MessageBoxW(hwnd, msgText.c_str(), s->config.title.c_str(), MB_OK | MB_ICONINFORMATION);
                    DestroyWindow(hwnd);
                } else {
                    EnableWindow(s->extractBtn, TRUE);
                    EnableWindow(s->browseBtn, TRUE);
                    EnableWindow(s->destEdit, TRUE);
                    EnableWindow(s->overwriteChk, TRUE);
                    EnableWindow(s->openFolderChk, TRUE);
                    SetWindowTextW(s->statusTxt, d->result.errorMessage.c_str());
                    MessageBoxW(hwnd, d->result.errorMessage.c_str(), s->config.title.c_str(), MB_OK | MB_ICONERROR);
                }
            }
            return 0;
        }
        case WM_CTLCOLORSTATIC: {
            HDC hdc = reinterpret_cast<HDC>(wp);
            SetBkMode(hdc, TRANSPARENT);
            return reinterpret_cast<LRESULT>(GetSysColorBrush(COLOR_WINDOW));
        }
        case WM_CLOSE: {
            if (s && s->extracting.load()) {
                s->cancelFlag.store(true);
                return 0;
            }
            DestroyWindow(hwnd);
            return 0;
        }
        case WM_DESTROY: {
            if (s) {
                if (s->worker.joinable()) s->worker.join();
                if (s->font) DeleteObject(s->font);
                if (s->boldFont) DeleteObject(s->boldFont);
            }
            PostQuitMessage(0);
            return 0;
        }
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

} // namespace

int WINAPI wWinMain(HINSTANCE hInst, HINSTANCE, PWSTR, int nCmdShow) {
    EnableDpiAwareness();
    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);

    INITCOMMONCONTROLSEX icc{ sizeof(icc), ICC_PROGRESS_CLASS | ICC_STANDARD_CLASSES };
    InitCommonControlsEx(&icc);

    AppState state;
    state.exePath = GetCurrentExePath();

    bool silent = false;
    bool noOverwrite = false;
    std::wstring cliOutDir;

    int argc = 0;
    LPWSTR* argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    if (argv) {
        for (int i = 1; i < argc; ++i) {
            std::wstring arg = argv[i];
            if (arg == L"-y" || arg == L"-s" || arg == L"--silent") {
                silent = true;
            } else if (arg == L"--no-overwrite") {
                noOverwrite = true;
            } else if ((arg == L"-o" || arg == L"-d") && i + 1 < argc) {
                cliOutDir = argv[++i];
            } else if (arg.size() > 2 && (arg.rfind(L"-o", 0) == 0 || arg.rfind(L"-d", 0) == 0)) {
                cliOutDir = arg.substr(2);
            }
        }
        LocalFree(argv);
    }

    std::wstring err;
    if (!LoadSfxConfig(state.exePath, state.config, err)) {
        if (!silent) {
            MessageBoxW(nullptr, err.c_str(), L"QuickArc 自解压程序", MB_OK | MB_ICONERROR);
        }
        CoUninitialize();
        return 2;
    }

    if (silent) {
        std::wstring dest = cliOutDir.empty() ? ResolveDefaultDestination(state.exePath, state.config) : cliOutDir;
        bool overwrite = noOverwrite ? false : state.config.overwriteByDefault;
        std::atomic_bool cancel{false};
        auto res = ExtractSfxArchive(state.exePath, dest, overwrite, nullptr, cancel);
        CoUninitialize();
        return res.ok ? 0 : 1;
    }

    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.hInstance = hInst;
    wc.lpszClassName = L"QuickArcSfxWindow";
    wc.lpfnWndProc = WndProc;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.hIcon = LoadIconW(nullptr, IDI_APPLICATION);
    wc.hbrBackground = GetSysColorBrush(COLOR_WINDOW);
    RegisterClassExW(&wc);

    HDC screenDc = GetDC(nullptr);
    int dpi = screenDc ? GetDeviceCaps(screenDc, LOGPIXELSY) : 96;
    if (screenDc) ReleaseDC(nullptr, screenDc);
    state.dpi = dpi;

    int winW = MulDiv(516, dpi, 96);
    int winH = MulDiv(state.config.welcomeMessage.empty() ? 275 : 355, dpi, 96);
    int x = (GetSystemMetrics(SM_CXSCREEN) - winW) / 2;
    int y = (GetSystemMetrics(SM_CYSCREEN) - winH) / 2;

    HWND hwnd = CreateWindowExW(
        0,
        wc.lpszClassName,
        state.config.title.c_str(),
        WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX,
        x, y, winW, winH,
        nullptr, nullptr, hInst, &state);
    if (!hwnd) {
        CoUninitialize();
        return 3;
    }

    if (!cliOutDir.empty() && state.destEdit) {
        SetWindowTextW(state.destEdit, cliOutDir.c_str());
    }

    ShowWindow(hwnd, nCmdShow);
    UpdateWindow(hwnd);

    MSG msg{};
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
        if (!IsDialogMessageW(hwnd, &msg)) {
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
    }

    CoUninitialize();
    return 0;
}
