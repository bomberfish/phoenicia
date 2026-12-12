/*
 * wp_clipboard.cpp — the phone's clipboard (see wp_clipboard.h).
 *
 * Windows Phone 8.1 gives a store app no clipboard to write to: the
 * Windows.ApplicationModel.DataTransfer.Clipboard class is left out of the
 * phone's metadata, and so are the Win32 clipboard functions.  Both may
 * still be on the device, which shares its lower layers with Windows 8.1,
 * so they are looked for at run time, the WinRT class first:
 *
 *   1. Clipboard.SetContent, through its activation factory, with a
 *      DataPackage (which the phone does have, for the share contract);
 *   2. OpenClipboard / SetClipboardData(CF_UNICODETEXT), wherever a
 *      system DLL exports them.
 *
 * Which one worked, or that neither is there, is logged once.
 */
#include "pch.h"
#include "wp_clipboard.h"

#include <string>
#include <roapi.h>
#include <winstring.h>
#include <inspectable.h>

using namespace Platform;

extern "C" void host_log(const char *msg);

/* In WindowsPhoneCore.lib, but outside the headers' app partition. */
extern "C" {
WINBASEAPI HMODULE WINAPI GetModuleHandleW(LPCWSTR lpModuleName);
WINBASEAPI HMODULE WINAPI LoadLibraryExW(LPCWSTR lpLibFileName, HANDLE hFile,
                                         DWORD dwFlags);
}

static void say(const char *what, long hr)
{
    char lb[160];
    _snprintf(lb, sizeof(lb), "[clipboard] %s (hr=%08lx)", what, (unsigned long)hr);
    lb[sizeof(lb) - 1] = 0;
    host_log(lb);
}

/* ---- 1. the WinRT class ---- */

/* Windows.ApplicationModel.DataTransfer.IClipboardStatics */
struct __declspec(uuid("C627E291-34E2-4963-8EED-93CBB0EA3D70")) __declspec(novtable)
IClipboardStaticsRaw : public IInspectable {
    virtual HRESULT STDMETHODCALLTYPE GetContent(IInspectable **view) = 0;
    virtual HRESULT STDMETHODCALLTYPE SetContent(IInspectable *package) = 0;
    virtual HRESULT STDMETHODCALLTYPE Flush(void) = 0;
    virtual HRESULT STDMETHODCALLTYPE Clear(void) = 0;
};

static HRESULT set_winrt(String^ text)
{
    static const wchar_t k_class[] = L"Windows.ApplicationModel.DataTransfer.Clipboard";
    HSTRING_HEADER hdr;
    HSTRING name = nullptr;
    IClipboardStaticsRaw *statics = nullptr;
    HRESULT hr = WindowsCreateStringReference(k_class, (UINT32)(sizeof(k_class) / sizeof(wchar_t) - 1),
                                              &hdr, &name);
    if (FAILED(hr)) return hr;
    hr = RoGetActivationFactory(name, __uuidof(IClipboardStaticsRaw), (void **)&statics);
    if (FAILED(hr) || !statics) return FAILED(hr) ? hr : E_NOINTERFACE;
    try {
        auto package = ref new Windows::ApplicationModel::DataTransfer::DataPackage();
        package->SetText(text);
        hr = statics->SetContent(reinterpret_cast<IInspectable *>(package));
        if (SUCCEEDED(hr)) statics->Flush();        /* keeps it after the app goes */
    } catch (Exception^ e) {
        hr = e->HResult;
    }
    statics->Release();
    return hr;
}

/* ---- 2. the Win32 functions ---- */

typedef BOOL   (WINAPI *pfn_OpenClipboard)(HWND);
typedef BOOL   (WINAPI *pfn_EmptyClipboard)(void);
typedef HANDLE (WINAPI *pfn_SetClipboardData)(UINT, HANDLE);
typedef BOOL   (WINAPI *pfn_CloseClipboard)(void);
typedef HGLOBAL (WINAPI *pfn_GlobalAlloc)(UINT, SIZE_T);
typedef LPVOID (WINAPI *pfn_GlobalLock)(HGLOBAL);
typedef BOOL   (WINAPI *pfn_GlobalUnlock)(HGLOBAL);
typedef HGLOBAL (WINAPI *pfn_GlobalFree)(HGLOBAL);

static FARPROC find_proc(const wchar_t *const *dlls, const char *name, const wchar_t **where)
{
    for (int i = 0; dlls[i]; i++) {
        HMODULE h = GetModuleHandleW(dlls[i]);
        if (!h) h = LoadLibraryExW(dlls[i], NULL, 0);
        if (!h) continue;
        FARPROC p = GetProcAddress(h, name);
        if (p) { if (where) *where = dlls[i]; return p; }
    }
    return NULL;
}

static HRESULT set_win32(String^ text)
{
    static const wchar_t *const k_user[] = {
        L"user32.dll", L"minuser.dll", L"coredll.dll",
        L"ext-ms-win-ntuser-misc-l1-1-0.dll", L"ext-ms-win-ntuser-misc-l1-2-0.dll",
        L"api-ms-win-ntuser-ie-clipboard-l1-1-0.dll", L"clipboardserver.dll", NULL
    };
    static const wchar_t *const k_kernel[] = {
        L"kernelbase.dll", L"kernel32.dll", L"kernel32legacy.dll", NULL
    };
    const wchar_t *where = L"";
    auto open  = (pfn_OpenClipboard)find_proc(k_user, "OpenClipboard", &where);
    auto empty = (pfn_EmptyClipboard)find_proc(k_user, "EmptyClipboard", NULL);
    auto set   = (pfn_SetClipboardData)find_proc(k_user, "SetClipboardData", NULL);
    auto close = (pfn_CloseClipboard)find_proc(k_user, "CloseClipboard", NULL);
    auto galloc  = (pfn_GlobalAlloc)find_proc(k_kernel, "GlobalAlloc", NULL);
    auto glock   = (pfn_GlobalLock)find_proc(k_kernel, "GlobalLock", NULL);
    auto gunlock = (pfn_GlobalUnlock)find_proc(k_kernel, "GlobalUnlock", NULL);
    auto gfree   = (pfn_GlobalFree)find_proc(k_kernel, "GlobalFree", NULL);
    {
        char lb[200];
        _snprintf(lb, sizeof(lb), "[clipboard] Win32: OpenClipboard %s (%ls), SetClipboardData %s, GlobalAlloc %s",
                  open ? "found" : "absent", where, set ? "found" : "absent", galloc ? "found" : "absent");
        lb[sizeof(lb) - 1] = 0;
        host_log(lb);
    }
    if (!open || !empty || !set || !close || !galloc || !glock || !gunlock)
        return HRESULT_FROM_WIN32(ERROR_PROC_NOT_FOUND);

    size_t bytes = ((size_t)text->Length() + 1) * sizeof(wchar_t);
    HGLOBAL mem = galloc(0x0002 /* GMEM_MOVEABLE */, bytes);
    if (!mem) return E_OUTOFMEMORY;
    void *p = glock(mem);
    if (!p) { if (gfree) gfree(mem); return E_OUTOFMEMORY; }
    memcpy(p, text->Data(), bytes);
    gunlock(mem);

    if (!open(NULL)) {
        HRESULT hr = HRESULT_FROM_WIN32(GetLastError());
        if (gfree) gfree(mem);
        return FAILED(hr) ? hr : E_FAIL;
    }
    empty();
    HRESULT hr = S_OK;
    if (!set(13 /* CF_UNICODETEXT */, mem)) {
        hr = HRESULT_FROM_WIN32(GetLastError());
        if (SUCCEEDED(hr)) hr = E_FAIL;
        if (gfree) gfree(mem);
    }
    close();
    return hr;
}

/* ---- */

static void set_on_ui(String^ text)
{
    static int s_way = 0;       /* 0 not known, 1 WinRT, 2 Win32, -1 none */
    HRESULT hr;
    if (s_way == 0 || s_way == 1) {
        hr = set_winrt(text);
        if (SUCCEEDED(hr)) {
            if (s_way == 0) say("text set through the WinRT class", hr);
            s_way = 1;
            return;
        }
        say("the WinRT class did not take it", hr);
    }
    if (s_way == 0 || s_way == 2) {
        hr = set_win32(text);
        if (SUCCEEDED(hr)) {
            if (s_way == 0) say("text set through the Win32 functions", hr);
            s_way = 2;
            return;
        }
        say("the Win32 functions did not take it", hr);
    }
    if (s_way == 0) s_way = -1;
}

extern "C" void wp_clipboard_set_text(const char *utf8, size_t len)
{
    if (!utf8) return;
    int wlen = len ? MultiByteToWideChar(CP_UTF8, 0, utf8, (int)len, NULL, 0) : 0;
    std::wstring w((size_t)(wlen > 0 ? wlen : 0), L'\0');
    if (wlen > 0) MultiByteToWideChar(CP_UTF8, 0, utf8, (int)len, &w[0], wlen);
    String^ text = ref new String(w.c_str(), (unsigned)w.size());
    try {
        auto dispatcher = Windows::ApplicationModel::Core::CoreApplication::MainView->CoreWindow->Dispatcher;
        dispatcher->RunAsync(Windows::UI::Core::CoreDispatcherPriority::Normal,
            ref new Windows::UI::Core::DispatchedHandler([text]() {
                try { set_on_ui(text); } catch (...) { host_log("[clipboard] setting the text threw"); }
            }));
    } catch (...) {
        host_log("[clipboard] no UI thread to set the text on");
    }
}
