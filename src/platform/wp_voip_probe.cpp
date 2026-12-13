/*
 * wp_voip_probe.cpp — does the phone's call screen take a call from this app?
 *
 * Windows.Phone.Networking.Voip.VoipCallCoordinator is what a Windows Phone
 * VoIP app shows the system's call screen with.  It is documented for
 * Silverlight packages only and is not in the 8.1 Runtime SDK's metadata,
 * but the class is on the device.  Others found that it activates from a
 * Runtime app and then refuses every request.  This asks it on this phone,
 * once, a few seconds after launch, and logs each answer:
 *
 *   1. an outgoing call, which is ended again at once if it is granted;
 *   2. an incoming call ringing for six seconds, likewise.
 *
 * The layouts are those of the Windows 10 SDK's
 * windows.phone.networking.voip.h, which kept the 8.x ones.
 *
 * DIAGNOSTIC: not part of the product; called from App::OnLaunched.
 */
#include "pch.h"

#include <roapi.h>
#include <winstring.h>
#include <inspectable.h>
#include <eventtoken.h>
#include <string>
#include <stdio.h>

using namespace Platform;

extern "C" void host_log(const char *msg);
extern "C" WINBASEAPI VOID WINAPI Sleep(DWORD dwMilliseconds);

struct TimeSpanAbi { long long Duration; };

struct __declspec(uuid("716654be-28e8-495e-b657-8053074b4150")) __declspec(novtable)
IVoipPhoneCallRaw : public IInspectable {
    virtual HRESULT STDMETHODCALLTYPE add_EndRequested(IUnknown *h, EventRegistrationToken *t) = 0;
    virtual HRESULT STDMETHODCALLTYPE remove_EndRequested(EventRegistrationToken t) = 0;
    virtual HRESULT STDMETHODCALLTYPE add_HoldRequested(IUnknown *h, EventRegistrationToken *t) = 0;
    virtual HRESULT STDMETHODCALLTYPE remove_HoldRequested(EventRegistrationToken t) = 0;
    virtual HRESULT STDMETHODCALLTYPE add_ResumeRequested(IUnknown *h, EventRegistrationToken *t) = 0;
    virtual HRESULT STDMETHODCALLTYPE remove_ResumeRequested(EventRegistrationToken t) = 0;
    virtual HRESULT STDMETHODCALLTYPE add_AnswerRequested(IUnknown *h, EventRegistrationToken *t) = 0;
    virtual HRESULT STDMETHODCALLTYPE remove_AnswerRequested(EventRegistrationToken t) = 0;
    virtual HRESULT STDMETHODCALLTYPE add_RejectRequested(IUnknown *h, EventRegistrationToken *t) = 0;
    virtual HRESULT STDMETHODCALLTYPE remove_RejectRequested(EventRegistrationToken t) = 0;
    virtual HRESULT STDMETHODCALLTYPE NotifyCallHeld(void) = 0;
    virtual HRESULT STDMETHODCALLTYPE NotifyCallActive(void) = 0;
    virtual HRESULT STDMETHODCALLTYPE NotifyCallEnded(void) = 0;
};

struct __declspec(uuid("0d5f3579-f6dd-4e10-9f25-3d8c91376ee8")) __declspec(novtable)
IVoipCallCoordinatorRaw : public IInspectable {
    virtual HRESULT STDMETHODCALLTYPE add_MuteRequested(IUnknown *h, EventRegistrationToken *t) = 0;
    virtual HRESULT STDMETHODCALLTYPE remove_MuteRequested(EventRegistrationToken t) = 0;
    virtual HRESULT STDMETHODCALLTYPE add_UnmuteRequested(IUnknown *h, EventRegistrationToken *t) = 0;
    virtual HRESULT STDMETHODCALLTYPE remove_UnmuteRequested(EventRegistrationToken t) = 0;
    virtual HRESULT STDMETHODCALLTYPE RequestNewIncomingCall(
        HSTRING context, HSTRING contactName, HSTRING contactNumber, IUnknown *contactImage,
        HSTRING serviceName, IUnknown *brandingImage, HSTRING callDetails, IUnknown *ringtone,
        unsigned int media, TimeSpanAbi ringTimeout, IVoipPhoneCallRaw **call) = 0;
    virtual HRESULT STDMETHODCALLTYPE RequestNewOutgoingCall(
        HSTRING context, HSTRING contactName, HSTRING serviceName, unsigned int media,
        IVoipPhoneCallRaw **call) = 0;
};

struct __declspec(uuid("10fb55bb-e07d-407e-bc39-f7cc3641d979")) __declspec(novtable)
IVoipCallCoordinatorStaticsRaw : public IInspectable {
    virtual HRESULT STDMETHODCALLTYPE GetDefault(IVoipCallCoordinatorRaw **coordinator) = 0;
};

static void say(const char *what, long hr)
{
    char lb[200];
    _snprintf(lb, sizeof(lb), "[voip-probe] %s: hr=%08lx%s", what, (unsigned long)hr,
              hr == 0 ? " (granted)" :
              hr == (long)0x80070005 ? " (access denied)" :
              hr == (long)0x80070006 ? " (invalid handle)" :
              hr == (long)0x80070057 ? " (invalid argument)" :
              hr == (long)0x800706EF ? " (no context handle with the phone service)" :
              hr == (long)0x80040154 ? " (class not registered)" : "");
    lb[sizeof(lb) - 1] = 0;
    host_log(lb);
}

static HSTRING hs(String^ s) { return reinterpret_cast<HSTRING>(s); }

extern "C" {
WINBASEAPI HMODULE WINAPI GetModuleHandleW(LPCWSTR lpModuleName);
}

/* Which system module implements the object, and a copy of it in LocalFolder
   (voip_module.bin) to read on a desk: the file if it can be opened, else
   the image as it is mapped here (voip_module_mapped.bin). */
static void keep_module_of(void *object, const char *what)
{
    typedef DWORD (WINAPI *pfn_name)(HMODULE, LPWSTR, DWORD);
    void **vtable = *(void ***)object;
    MEMORY_BASIC_INFORMATION mbi;
    WCHAR path[260];
    char lb[420], narrow[260];
    DWORD n = 0, i;
    HMODULE k = GetModuleHandleW(L"kernelbase.dll");
    pfn_name name = k ? (pfn_name)GetProcAddress(k, "GetModuleFileNameW") : nullptr;
    if (!VirtualQuery(vtable[6], &mbi, sizeof(mbi))) { host_log("[voip-probe] no module for the object"); return; }
    if (name) n = name((HMODULE)mbi.AllocationBase, path, 259);
    path[n < 259 ? n : 259] = 0;
    for (i = 0; i <= n && i < 259; i++) narrow[i] = path[i] < 128 ? (char)path[i] : '?';
    narrow[259] = 0;
    _snprintf(lb, sizeof(lb), "[voip-probe] %s is implemented by %s (base %p, method %p)", what, narrow,
              mbi.AllocationBase, vtable[6]);
    lb[sizeof(lb) - 1] = 0;
    host_log(lb);

    std::wstring out = Windows::Storage::ApplicationData::Current->LocalFolder->Path->Data();
    HANDLE in = n ? CreateFile2(path, GENERIC_READ, FILE_SHARE_READ, OPEN_EXISTING, nullptr) : INVALID_HANDLE_VALUE;
    if (in != INVALID_HANDLE_VALUE) {
        FILE *f = _wfopen((out + L"\\voip_module.bin").c_str(), L"wb");
        unsigned char buf[16384];
        DWORD got = 0, total = 0;
        while (f && ReadFile(in, buf, sizeof(buf), &got, nullptr) && got) { fwrite(buf, 1, got, f); total += got; }
        if (f) fclose(f);
        CloseHandle(in);
        _snprintf(lb, sizeof(lb), "[voip-probe] copied the file: %lu bytes", (unsigned long)total);
        host_log(lb);
        return;
    }
    _snprintf(lb, sizeof(lb), "[voip-probe] the file could not be opened (error %lu): keeping the mapped image",
              (unsigned long)GetLastError());
    host_log(lb);
    {
        const unsigned char *base = (const unsigned char *)mbi.AllocationBase;
        DWORD pe = *(const DWORD *)(base + 0x3c);
        DWORD size = *(const DWORD *)(base + pe + 0x50);        /* SizeOfImage */
        FILE *f = _wfopen((out + L"\\voip_module_mapped.bin").c_str(), L"wb");
        DWORD off, kept = 0;
        for (off = 0; f && off < size; off += 4096) {
            static const unsigned char zero[4096] = { 0 };
            MEMORY_BASIC_INFORMATION page;
            bool readable = VirtualQuery(base + off, &page, sizeof(page)) && page.State == MEM_COMMIT &&
                            !(page.Protect & (PAGE_NOACCESS | PAGE_GUARD));
            fwrite(readable ? base + off : zero, 1, 4096, f);
            if (readable) kept += 4096;
        }
        if (f) fclose(f);
        _snprintf(lb, sizeof(lb), "[voip-probe] kept %lu of %lu bytes of the image", (unsigned long)kept, (unsigned long)size);
        host_log(lb);
    }
}

static void probe(void)
{
    static const wchar_t k_class[] = L"Windows.Phone.Networking.Voip.VoipCallCoordinator";
    HSTRING_HEADER hdr;
    HSTRING name = nullptr;
    IVoipCallCoordinatorStaticsRaw *statics = nullptr;
    IVoipCallCoordinatorRaw *coord = nullptr;
    IVoipPhoneCallRaw *call = nullptr;
    HRESULT hr;

    host_log("[voip-probe] asking the phone's call coordinator (diagnostic)");
    hr = WindowsCreateStringReference(k_class, (UINT32)(sizeof(k_class) / sizeof(wchar_t) - 1), &hdr, &name);
    if (FAILED(hr)) { say("class name", hr); return; }
    hr = RoGetActivationFactory(name, __uuidof(IVoipCallCoordinatorStaticsRaw), (void **)&statics);
    say("activation factory", hr);
    if (FAILED(hr) || !statics) return;
    hr = statics->GetDefault(&coord);
    say("GetDefault", hr);
    statics->Release();
    if (FAILED(hr) || !coord) return;
    try { keep_module_of(coord, "the coordinator"); } catch (...) { host_log("[voip-probe] keeping the module threw"); }

    try {
        String^ context = L"/call";
        String^ who = L"Phoenicia probe";
        String^ service = L"Phoenicia";
        String^ number = L"voice channel";
        String^ details = L"probe";

        hr = coord->RequestNewOutgoingCall(hs(context), hs(who), hs(service), 1 /* audio */, &call);
        say("RequestNewOutgoingCall", hr);
        if (SUCCEEDED(hr) && call) {
            say("  NotifyCallActive", call->NotifyCallActive());
            Sleep(3000);
            say("  NotifyCallEnded", call->NotifyCallEnded());
            call->Release();
            call = nullptr;
            Sleep(1500);
        }

        auto image = ref new Windows::Foundation::Uri(L"ms-appx:///Assets/Logo.scale-240.png");
        TimeSpanAbi ring;
        ring.Duration = 6 * 10000000LL;
        hr = coord->RequestNewIncomingCall(hs(context), hs(who), hs(number),
                                           reinterpret_cast<IUnknown *>(image), hs(service),
                                           reinterpret_cast<IUnknown *>(image), hs(details),
                                           reinterpret_cast<IUnknown *>(image), 1 /* audio */, ring, &call);
        say("RequestNewIncomingCall", hr);
        if (SUCCEEDED(hr) && call) {
            Sleep(7000);
            say("  NotifyCallEnded", call->NotifyCallEnded());
            call->Release();
        }
    } catch (Exception^ e) {
        say("threw", e->HResult);
    }
    coord->Release();
    host_log("[voip-probe] done");
}

extern "C" void wp_voip_probe(void)
{
    Windows::Foundation::TimeSpan delay;
    delay.Duration = 8 * 10000000LL;
    Windows::System::Threading::ThreadPoolTimer::CreateTimer(
        ref new Windows::System::Threading::TimerElapsedHandler(
            [](Windows::System::Threading::ThreadPoolTimer^) {
                try { probe(); } catch (...) { host_log("[voip-probe] threw"); }
            }),
        delay);
}
