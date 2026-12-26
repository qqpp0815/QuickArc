#include "ShellExtCore.hpp"
#include "ShellExtGuids.hpp"

#include <shobjidl.h>
#include <shlwapi.h>
#include <atomic>
#include <string>
#include <vector>

namespace quickarc::shell {
namespace {

std::vector<std::wstring> ReadShellItemArray(IShellItemArray* psiItemArray) {
    std::vector<std::wstring> out;
    if (!psiItemArray) return out;
    DWORD count = 0;
    if (FAILED(psiItemArray->GetCount(&count))) return out;
    for (DWORD i = 0; i < count; ++i) {
        IShellItem* item = nullptr;
        if (SUCCEEDED(psiItemArray->GetItemAt(i, &item)) && item) {
            PWSTR path = nullptr;
            if (SUCCEEDED(item->GetDisplayName(SIGDN_FILESYSPATH, &path)) && path) {
                out.emplace_back(path);
                CoTaskMemFree(path);
            }
            item->Release();
        }
    }
    return out;
}

class LeafExplorerCommand final : public IExplorerCommand {
public:
    LeafExplorerCommand(ContextMenuItem item)
        : item_(std::move(item)) {
        InterlockedIncrement(&g_dllRefCount);
    }
    ~LeafExplorerCommand() {
        InterlockedDecrement(&g_dllRefCount);
    }

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppv) override {
        if (!ppv) return E_POINTER;
        if (riid == IID_IUnknown || riid == IID_IExplorerCommand) {
            *ppv = static_cast<IExplorerCommand*>(this);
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

    HRESULT STDMETHODCALLTYPE GetTitle(IShellItemArray*, LPWSTR* ppszName) override {
        return SHStrDupW(item_.label.c_str(), ppszName);
    }
    HRESULT STDMETHODCALLTYPE GetIcon(IShellItemArray*, LPWSTR* ppszIcon) override {
        std::wstring exe = ShellExtCore::ResolveUiExePath(GetModuleDirectory()) + L",0";
        return SHStrDupW(exe.c_str(), ppszIcon);
    }
    HRESULT STDMETHODCALLTYPE GetToolTip(IShellItemArray*, LPWSTR* ppszInfotip) override {
        return SHStrDupW(item_.label.c_str(), ppszInfotip);
    }
    HRESULT STDMETHODCALLTYPE GetCanonicalName(GUID* pguidCommandName) override {
        if (!pguidCommandName) return E_POINTER;
        *pguidCommandName = CLSID_QuickArcSmartExtractCmd;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE GetState(IShellItemArray*, BOOL, EXPCMDSTATE* pCmdState) override {
        if (!pCmdState) return E_POINTER;
        *pCmdState = ECS_ENABLED;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE Invoke(IShellItemArray* psiItemArray, IBindCtx*) override {
        auto paths = ReadShellItemArray(psiItemArray);
        bool ok = ShellExtCore::LaunchAction(GetModuleDirectory(), item_.action, paths);
        return ok ? S_OK : E_FAIL;
    }
    HRESULT STDMETHODCALLTYPE GetFlags(EXPCMDFLAGS* pFlags) override {
        if (!pFlags) return E_POINTER;
        *pFlags = ECF_DEFAULT;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE EnumSubCommands(IEnumExplorerCommand** ppEnum) override {
        if (ppEnum) *ppEnum = nullptr;
        return E_NOTIMPL;
    }

private:
    std::atomic<ULONG> ref_{1};
    ContextMenuItem item_;
};

class EnumExplorerCommand final : public IEnumExplorerCommand {
public:
    explicit EnumExplorerCommand(std::vector<ContextMenuItem> items)
        : items_(std::move(items)) {
        InterlockedIncrement(&g_dllRefCount);
    }
    ~EnumExplorerCommand() {
        InterlockedDecrement(&g_dllRefCount);
    }

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppv) override {
        if (!ppv) return E_POINTER;
        if (riid == IID_IUnknown || riid == IID_IEnumExplorerCommand) {
            *ppv = static_cast<IEnumExplorerCommand*>(this);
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

    HRESULT STDMETHODCALLTYPE Next(ULONG celt, IExplorerCommand** pUICommand, ULONG* pceltFetched) override {
        ULONG fetched = 0;
        while (fetched < celt && index_ < items_.size()) {
            pUICommand[fetched++] = new LeafExplorerCommand(items_[index_++]);
        }
        if (pceltFetched) *pceltFetched = fetched;
        return fetched == celt ? S_OK : S_FALSE;
    }

    HRESULT STDMETHODCALLTYPE Skip(ULONG celt) override {
        index_ = (index_ + celt > items_.size()) ? items_.size() : (index_ + celt);
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE Reset() override {
        index_ = 0;
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE Clone(IEnumExplorerCommand** ppenum) override {
        if (!ppenum) return E_POINTER;
        auto* c = new EnumExplorerCommand(items_);
        c->index_ = index_;
        *ppenum = c;
        return S_OK;
    }

private:
    std::atomic<ULONG> ref_{1};
    std::vector<ContextMenuItem> items_;
    size_t index_ = 0;
};

// Win11 first-level entry: clicking directly executes Smart Extract (archive) or Quick Zip (files),
// while the dropdown arrow offers the full zero-clutter 2~4 adaptive commands.
class RootExplorerCommand final : public IExplorerCommand {
public:
    RootExplorerCommand() { InterlockedIncrement(&g_dllRefCount); }
    ~RootExplorerCommand() { InterlockedDecrement(&g_dllRefCount); }

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppv) override {
        if (!ppv) return E_POINTER;
        if (riid == IID_IUnknown || riid == IID_IExplorerCommand) {
            *ppv = static_cast<IExplorerCommand*>(this);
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

    HRESULT STDMETHODCALLTYPE GetTitle(IShellItemArray* psiItemArray, LPWSTR* ppszName) override {
        auto items = ShellExtCore::BuildMenuItems(ReadShellItemArray(psiItemArray));
        if (!items.empty()) {
            return SHStrDupW(items[0].label.c_str(), ppszName);
        }
        return SHStrDupW(L"QuickArc", ppszName);
    }

    HRESULT STDMETHODCALLTYPE GetIcon(IShellItemArray*, LPWSTR* ppszIcon) override {
        std::wstring exe = ShellExtCore::ResolveUiExePath(GetModuleDirectory()) + L",0";
        return SHStrDupW(exe.c_str(), ppszIcon);
    }

    HRESULT STDMETHODCALLTYPE GetToolTip(IShellItemArray*, LPWSTR* ppszInfotip) override {
        return SHStrDupW(L"QuickArc 极速智能解压缩", ppszInfotip);
    }

    HRESULT STDMETHODCALLTYPE GetCanonicalName(GUID* pguidCommandName) override {
        if (!pguidCommandName) return E_POINTER;
        *pguidCommandName = CLSID_QuickArcRootCommand;
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE GetState(IShellItemArray* psiItemArray, BOOL, EXPCMDSTATE* pCmdState) override {
        if (!pCmdState) return E_POINTER;
        *pCmdState = ReadShellItemArray(psiItemArray).empty() ? ECS_HIDDEN : ECS_ENABLED;
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE Invoke(IShellItemArray* psiItemArray, IBindCtx*) override {
        auto paths = ReadShellItemArray(psiItemArray);
        auto items = ShellExtCore::BuildMenuItems(paths);
        if (items.empty()) return E_FAIL;
        bool ok = ShellExtCore::LaunchAction(GetModuleDirectory(), items[0].action, paths);
        return ok ? S_OK : E_FAIL;
    }

    HRESULT STDMETHODCALLTYPE GetFlags(EXPCMDFLAGS* pFlags) override {
        if (!pFlags) return E_POINTER;
        *pFlags = ECF_HASSUBCOMMANDS | ECF_HASSPLITBUTTON;
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE EnumSubCommands(IEnumExplorerCommand** ppEnum) override {
        if (!ppEnum) return E_POINTER;
        *ppEnum = new EnumExplorerCommand({
            { "smart-extract", L"智能解压" },
            { "extract-here", L"解压到当前文件夹" },
            { "extract-to", L"解压到…" },
            { "batch-extract", L"批量解压向导…" },
            { "open", L"用 QuickArc 打开" },
            { "add-to-archive", L"添加到压缩文件…" },
        });
        return S_OK;
    }

private:
    std::atomic<ULONG> ref_{1};
};

} // namespace

HRESULT CreateExplorerCommand(REFIID riid, void** ppv) {
    auto* obj = new RootExplorerCommand();
    HRESULT hr = obj->QueryInterface(riid, ppv);
    obj->Release();
    return hr;
}

} // namespace quickarc::shell
