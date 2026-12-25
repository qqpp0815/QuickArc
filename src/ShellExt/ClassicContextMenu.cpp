#include "ShellExtCore.hpp"
#include "ShellExtGuids.hpp"

#include <shlobj.h>
#include <shlwapi.h>
#include <shellapi.h>
#include <atomic>
#include <string>
#include <vector>

namespace quickarc::shell {
namespace {

class ClassicContextMenu final : public IShellExtInit, public IContextMenu {
public:
    ClassicContextMenu() { InterlockedIncrement(&g_dllRefCount); }
    ~ClassicContextMenu() { InterlockedDecrement(&g_dllRefCount); }

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppv) override {
        if (!ppv) return E_POINTER;
        if (riid == IID_IUnknown || riid == IID_IShellExtInit) {
            *ppv = static_cast<IShellExtInit*>(this);
            AddRef();
            return S_OK;
        }
        if (riid == IID_IContextMenu) {
            *ppv = static_cast<IContextMenu*>(this);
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

    HRESULT STDMETHODCALLTYPE Initialize(PCIDLIST_ABSOLUTE, IDataObject* pDataObj, HKEY) override {
        selectedPaths_.clear();
        if (!pDataObj) return E_INVALIDARG;

        FORMATETC fe{ CF_HDROP, nullptr, DVASPECT_CONTENT, -1, TYMED_HGLOBAL };
        STGMEDIUM stg{};
        if (FAILED(pDataObj->GetData(&fe, &stg))) {
            return E_FAIL;
        }

        HDROP hDrop = static_cast<HDROP>(GlobalLock(stg.hGlobal));
        if (hDrop) {
            UINT count = DragQueryFileW(hDrop, 0xFFFFFFFFu, nullptr, 0);
            for (UINT i = 0; i < count; ++i) {
                UINT len = DragQueryFileW(hDrop, i, nullptr, 0);
                std::wstring path(len + 1, L'\0');
                DragQueryFileW(hDrop, i, path.data(), len + 1);
                path.resize(len);
                if (!path.empty()) selectedPaths_.push_back(std::move(path));
            }
            GlobalUnlock(stg.hGlobal);
        }
        ReleaseStgMedium(&stg);
        return selectedPaths_.empty() ? E_FAIL : S_OK;
    }

    HRESULT STDMETHODCALLTYPE QueryContextMenu(
        HMENU hMenu, UINT indexMenu, UINT idCmdFirst, UINT, UINT uFlags) override {
        if (uFlags & CMF_DEFAULTONLY) return MAKE_HRESULT(SEVERITY_SUCCESS, 0, 0);

        items_ = ShellExtCore::BuildMenuItems(selectedPaths_);
        if (items_.empty()) return MAKE_HRESULT(SEVERITY_SUCCESS, 0, 0);

        // Insert zero-clutter top-level items directly (no nested submenu friction).
        UINT offset = 0;
        for (const auto& it : items_) {
            std::wstring label = L"QuickArc: " + it.label;
            InsertMenuW(hMenu, indexMenu + offset, MF_STRING | MF_BYPOSITION, idCmdFirst + offset, label.c_str());
            offset++;
        }
        return MAKE_HRESULT(SEVERITY_SUCCESS, 0, offset);
    }

    HRESULT STDMETHODCALLTYPE InvokeCommand(CMINVOKECOMMANDINFO* pici) override {
        if (!pici || IS_INTRESOURCE(pici->lpVerb) == FALSE) return E_FAIL;
        UINT cmdOffset = LOWORD(pici->lpVerb);
        if (cmdOffset >= items_.size()) return E_INVALIDARG;
        bool ok = ShellExtCore::LaunchAction(GetModuleDirectory(), items_[cmdOffset].action, selectedPaths_);
        return ok ? S_OK : E_FAIL;
    }

    HRESULT STDMETHODCALLTYPE GetCommandString(UINT_PTR idCmd, UINT uType, UINT*, CHAR* pszName, UINT cchMax) override {
        if (idCmd >= items_.size() || !pszName || cchMax == 0) return E_INVALIDARG;
        if (uType == GCS_VERBW) {
            std::wstring verb(items_[idCmd].action.begin(), items_[idCmd].action.end());
            lstrcpynW(reinterpret_cast<LPWSTR>(pszName), verb.c_str(), static_cast<int>(cchMax));
            return S_OK;
        }
        return E_NOTIMPL;
    }

private:
    std::atomic<ULONG> ref_{1};
    std::vector<std::wstring> selectedPaths_;
    std::vector<ContextMenuItem> items_;
};

} // namespace

HRESULT CreateClassicContextMenu(REFIID riid, void** ppv) {
    auto* obj = new ClassicContextMenu();
    HRESULT hr = obj->QueryInterface(riid, ppv);
    obj->Release();
    return hr;
}

} // namespace quickarc::shell
