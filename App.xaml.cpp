#include "pch.h"
#include "App.xaml.h"
#include "MainPage.xaml.h"
#include "host_main.h"
#include "wp_sysinfo.h"
#include "SetupPage.xaml.h"
#include "setup_app.h"
#include "apk_assets.h"
#include "wp_media.h"

extern "C" void host_send_appearance(int dark);
extern "C" void host_send_app_state(int active);

using namespace Phoenicia;
using namespace Platform;
using namespace Windows::ApplicationModel;
using namespace Windows::ApplicationModel::Activation;
using namespace Windows::Foundation;
using namespace Windows::UI::Xaml;
using namespace Windows::UI::Xaml::Controls;

extern "C" void host_log(const char *msg);
extern "C" void wp_haptics_stop(void);
extern "C" void wp_voip_probe(void);
extern "C" void wp_h264_probe(void);

/* The window is shown once, when Discord's first screen is drawn
   (azimuth.cpp) or, failing that, a few seconds after launch.  Until then
   the system's own launch screen stays up: the system swings the app's
   window in over it when the window is activated, so this way it swings
   straight into Discord rather than into a copy of the launch screen. */
static ULONGLONG s_launched_at;
static bool s_window_shown;

extern "C" void phx_show_window(const char *why)
{
    if (s_window_shown) return;
    s_window_shown = true;
    Window::Current->Activate();
    char lb[160];
    _snprintf_s(lb, sizeof(lb), _TRUNCATE, "[app] window shown %u ms after launch (%s)",
                (unsigned)(GetTickCount64() - s_launched_at), why);
    host_log(lb);
}

static void write_crash_log(const char *msg)
{
    auto folder = Windows::Storage::ApplicationData::Current->LocalFolder;
    auto path = folder->Path + "\\crash_log.txt";
    char pathBuf[512];
    size_t len = 0;
    wcstombs_s(&len, pathBuf, sizeof(pathBuf), path->Data(), _TRUNCATE);
    FILE *f = fopen(pathBuf, "a");
    if (f) { fprintf(f, "%s\n", msg); fclose(f); }
}

App::App()
{
    UnhandledException += ref new UnhandledExceptionEventHandler(
        [](Object^ sender, UnhandledExceptionEventArgs^ e) {
            auto folder = Windows::Storage::ApplicationData::Current->LocalFolder;
            auto path = folder->Path + "\\crash_log.txt";
            char pathBuf[512];
            size_t len = 0;
            wcstombs_s(&len, pathBuf, sizeof(pathBuf), path->Data(), _TRUNCATE);
            FILE *f = fopen(pathBuf, "a");
            if (f) {
                char msgBuf[1024];
                wcstombs_s(&len, msgBuf, sizeof(msgBuf),
                           e->Message->Data(), _TRUNCATE);
                fprintf(f, "UNHANDLED: hr=0x%08x msg=%s\n",
                        (unsigned)e->Exception.Value, msgBuf);
                fclose(f);
            }
        });
    Suspending += ref new SuspendingEventHandler(this, &App::OnSuspending);
    Resuming += ref new Windows::Foundation::EventHandler<Object^>(
        [](Object^ sender, Object^ args) {
            host_log("[app] resuming");
            host_voice_app_state(1);
            host_send_app_state(1);
            /* a photo may have been taken while the app was away */
            wp_media_library_stale();
            /* the theme may have been changed in the phone's settings */
            try {
                Windows::ApplicationModel::Core::CoreApplication::MainView->CoreWindow->Dispatcher->RunAsync(
                    Windows::UI::Core::CoreDispatcherPriority::Normal,
                    ref new Windows::UI::Core::DispatchedHandler([]() {
                        const wp_sysinfo_t *si = wp_sysinfo();
                        int was = si ? si->dark : 1;
                        int now = wp_sysinfo_refresh_dark();
                        if (now != was) host_send_appearance(now);
                    }));
            } catch (Platform::Exception^) {
            }
        });
}

/* The setup screen calls this once resources are in place (or skipped);
   with a complete store OnLaunched calls it straight away. */
void Phoenicia::StartPhoenixHost()
{
    write_crash_log("StartPhoenixHost: launching host thread");

    /* Build absolute path to the .so — WP8.1 cwd is NOT the package dir */
    Platform::String^ installPath = Windows::ApplicationModel::Package::Current->InstalledLocation->Path;
    Platform::String^ soFullPath = installPath + "\\Assets\\liblibdiscord_wasm_host.so";
    {
        char soPathBuf[512];
        size_t solen = 0;
        wcstombs_s(&solen, soPathBuf, sizeof(soPathBuf), soFullPath->Data(), _TRUNCATE);

        /* Copy to static buffer so the lambda can capture it */
        static char s_so_path[512];
        strncpy(s_so_path, soPathBuf, sizeof(s_so_path) - 1);

        /* Dedicated thread with a fully committed 8 MB stack (the guest's
           "main thread"); see phoenix_host_start for why. */
        if (phoenix_host_start(s_so_path) != 0)
            write_crash_log("StartPhoenixHost: phoenix_host_start FAILED");
    }
}

Frame^ App::EnsureFrame()
{
    auto rootFrame = dynamic_cast<Frame^>(Window::Current->Content);

    if (rootFrame == nullptr)
    {
        rootFrame = ref new Frame();
        /* A frame turnstiles each page in by default, and the first page
           opens on a copy of the system's launch screen: the logo turned
           away and swung back in.  Pages are simply there. */
        rootFrame->ContentTransitions = nullptr;
        Window::Current->Content = rootFrame;
    }
    return rootFrame;
}

void App::InitPaths()
{
    static bool s_done = false;
    if (s_done) return;
    s_done = true;

    /* Resolve writable LocalFolder path for storage/database persistence */
    {
        auto localFolder = Windows::Storage::ApplicationData::Current->LocalFolder;
        auto folderPath = localFolder->Path;
        size_t len = 0;
        char pathBuf[512];
        wcstombs_s(&len, pathBuf, sizeof(pathBuf),
                    folderPath->Data(), _TRUNCATE);
        phoenix_host_set_data_path(pathBuf);

        /* The APK resource store (src/setup) and the density it serves.
           It lives in LocalCacheFolder: thousands of re-downloadable files
           that shouldn't be backed up, and that ISETool snapshots of the
           local store (the login, see deploy.sh) can't cope with. */
        float scale = 2.0f;
        try {
            scale = (float)Windows::Graphics::Display::DisplayInformation::GetForCurrentView()
                        ->RawPixelsPerViewPixel;
        } catch (Platform::Exception^) {
        }
        char cacheBuf[512];
        wcstombs_s(&len, cacheBuf, sizeof(cacheBuf),
                   Windows::Storage::ApplicationData::Current->LocalCacheFolder->Path->Data(),
                   _TRUNCATE);
        apk_assets_configure(cacheBuf, scale);

        /* Early setup builds kept the store in LocalFolder\discord. */
        concurrency::create_task(localFolder->GetFolderAsync(L"discord"))
            .then([](Windows::Storage::StorageFolder^ old) {
                return old->DeleteAsync(Windows::Storage::StorageDeleteOption::PermanentDelete);
            })
            .then([](concurrency::task<void> t) {
                try { t.get(); } catch (Platform::Exception^) {}
            });
    }

    /* Device details for DeviceInfo.constants (uses WinRT, so here on the
       UI thread rather than on the host thread). */
    wp_sysinfo_init();

    write_crash_log("OnLaunched: data path set");
}

void App::OnLaunched(LaunchActivatedEventArgs^ e)
{
    write_crash_log("OnLaunched enter");

    /* a tapped toast brings its launch string (host_push.c) */
    if (e->Arguments != nullptr && e->Arguments->Length() > 0) {
        char arg[1024];
        int n = WideCharToMultiByte(CP_UTF8, 0, e->Arguments->Data(), -1, arg, sizeof(arg), NULL, NULL);
        if (n > 0) host_push_launch(arg);
    }

    auto rootFrame = EnsureFrame();

    write_crash_log("OnLaunched: frame created");

    InitPaths();

    /* Without Discord's APK resources, show the setup screen first; it
       starts the host when it is done. */
    bool ready = apk_assets_ready() != 0;
    if (rootFrame->Content == nullptr)
    {
        if (ready)
            rootFrame->Navigate(MainPage::typeid, e->Arguments);
        else
            rootFrame->Navigate(SetupPage::typeid, e->Arguments);
    }

    write_crash_log(ready ? "OnLaunched: navigate done" : "OnLaunched: navigate done (setup)");

    if (ready) {
        /* shown when Discord's first screen is drawn (phx_show_window), or
           after 5 s at the latest, well inside the time the system gives an
           app to show its window; MainPage's copy of the launch screen is
           what shows then */
        try { Windows::UI::ViewManagement::StatusBar::GetForCurrentView()->HideAsync(); } catch (...) { }
        s_launched_at = GetTickCount64();
        auto fallback = ref new DispatcherTimer();
        TimeSpan wait;
        wait.Duration = 50000000;    /* 5 s */
        fallback->Interval = wait;
        fallback->Tick += ref new EventHandler<Object^>([fallback](Object^, Object^) {
            fallback->Stop();
            phx_show_window("Discord had drawn nothing yet");
        });
        fallback->Start();
    } else {
        Window::Current->Activate();
    }
    write_crash_log("OnLaunched: activated");

    if (ready) {
        StartPhoenixHost();
        /* files a store set up by an earlier version lacks */
        apk_assets_top_up();
        /* the photo drawer's listing, before it is first opened */
        wp_media_prewarm();
        /* DIAGNOSTIC (off): does the phone's call screen take a call from this
           app?  Answered on a Lumia 1020: the capability is honoured, but the
           phone's VoIP host won't grant a Runtime app a call context.  See
           wp_voip_probe.cpp. */
        /* wp_voip_probe(); */
        /* wp_h264_probe(); */
    }
}

void App::OnActivated(IActivatedEventArgs^ e)
{
    write_crash_log("OnActivated enter");

    if (e->Kind == ActivationKind::PickFileContinuation)
    {
        auto args = dynamic_cast<FileOpenPickerContinuationEventArgs^>(e);
        auto rootFrame = EnsureFrame();
        InitPaths();

        /* an attachment picked for Discord, not an APK for the setup page */
        if (args != nullptr && wp_media_continue(args->Files, args->ContinuationData))
        {
            if (rootFrame->Content == nullptr)
                rootFrame->Navigate(MainPage::typeid);
            Window::Current->Activate();
            return;
        }

        /* If the app was killed while the picker was open, nothing is
           showing yet: bring the setup page back to take the files. */
        auto page = dynamic_cast<SetupPage^>(rootFrame->Content);
        if (page == nullptr)
        {
            rootFrame->Navigate(SetupPage::typeid);
            page = dynamic_cast<SetupPage^>(rootFrame->Content);
        }
        if (page != nullptr && args != nullptr)
            page->ContinueWithFiles(args->Files, args->ContinuationData);
        else
            write_crash_log("OnActivated: no setup page for the picked files");
    }

    Window::Current->Activate();
}

void App::OnSuspending(Object^ sender, SuspendingEventArgs^ e)
{
    /* Do NOT shut the host down here.  The phone suspends the app whenever
       it leaves the foreground (lock screen, Start); the OS freezes our
       threads and thaws them on resume.  Shutting down would leave a dead
       guest behind a stale UI after every resume. */
    auto deferral = e->SuspendingOperation->GetDeferral();
    write_crash_log("OnSuspending");
    wp_haptics_stop();
    host_voice_app_state(0);
    host_send_app_state(0);
    host_log("[app] suspending (host keeps its state)");
    deferral->Complete();
}

#define DISABLE_XAML_GENERATED_MAIN
#include "App.g.hpp"
