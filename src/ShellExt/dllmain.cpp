#include "ShellExtGuids.hpp"

#include <windows.h>
#include <objbase.h>
#include <filesystem>
#include <string>

namespace fs = std::filesystem;

namespace quickarc::shell {

HINSTANCE g_hInstance = nullptr;
LONG g_dllRefCount = 0;

std::wstring GetModuleDirectory() {
    wchar_t buf[MAX_PATH]{};
    DWORD n = GetModuleFileNameW(g_hInstance, buf, MAX_PATH);
    if (n == 0) return L".";
    return fs::path(std::wstring(buf, n)).parent_path().wstring();
}

namespace {

class ClassFactory final : public IClassFactory {
public:
    explicit ClassFactory(bool explorerCmd) : explorerCmd_(explorerCmd) {
        InterlockedIncrement(&g_dllRefCount);
    }
    ~ClassFactory() {
        InterlockedDecrement(&g_dllRefCount);
    }

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppv) override {
        if (!ppv) return E_POINTER;
        if (riid == IID_IUnknown || riid == IID_IClassFactory) {
            *ppv = static_cast<IClassFactory*>(this);
            AddRef();
            return S_OK;
        }
        *ppv = nullptr;
        return E_NOINTERFACE;
    }

    ULONG STDMETHODCALLTYPE AddRef() override { return static_cast<ULONG>(InterlockedIncrement(&ref_)); }
    ULONG STDMETHODCALLTYPE Release() override {
        LONG r = InterlockedDecrement(&ref_);
        if (r == 0) delete this;
        return static_cast<ULONG>(r);
    }

    HRESULT STDMETHODCALLTYPE CreateInstance(IUnknown* pUnkOuter, REFIID riid, void** ppv) override {
        if (pUnkOuter) return CLASS_E_NOAGGREGATION;
        return explorerCmd_ ? CreateExplorerCommand(riid, ppv) : CreateClassicContextMenu(riid, ppv);
    }

    HRESULT STDMETHODCALLTYPE LockServer(BOOL fLock) override {
        if (fLock) InterlockedIncrement(&g_dllRefCount);
        else InterlockedDecrement(&g_dllRefCount);
        return S_OK;
    }

private:
    LONG ref_ = 1;
    bool explorerCmd_ = false;
};

} // namespace

} // namespace quickarc::shell

BOOL APIENTRY DllMain(HMODULE hModule, DWORD ul_reason_for_call, LPVOID) {
    if (ul_reason_for_call == DLL_PROCESS_ATTACH) {
        quickarc::shell::g_hInstance = hModule;
        DisableThreadLibraryCalls(hModule);
    }
    return TRUE;
}

STDAPI DllGetClassObject(REFCLSID rclsid, REFIID riid, void** ppv) {
    if (!ppv) return E_POINTER;
    *ppv = nullptr;
    if (rclsid == quickarc::shell::CLSID_QuickArcClassicMenu) {
        auto* cf = new quickarc::shell::ClassFactory(false);
        HRESULT hr = cf->QueryInterface(riid, ppv);
        cf->Release();
        return hr;
    }
    if (rclsid == quickarc::shell::CLSID_QuickArcRootCommand ||
        rclsid == quickarc::shell::CLSID_QuickArcSmartExtractCmd) {
        auto* cf = new quickarc::shell::ClassFactory(true);
        HRESULT hr = cf->QueryInterface(riid, ppv);
        cf->Release();
        return hr;
    }
    return CLASS_E_CLASSNOTAVAILABLE;
}

STDAPI DllCanUnloadNow(void) {
    return quickarc::shell::g_dllRefCount == 0 ? S_OK : S_FALSE;
}
