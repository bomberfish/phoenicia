#include "pch.h"
#include "App.xaml.h"
#include "MainPage.xaml.h"
#include "host_main.h"
#include "wp_sysinfo.h"

using namespace Phoenicia;
using namespace Platform;
using namespace Windows::ApplicationModel;
using namespace Windows::ApplicationModel::Activation;
using namespace Windows::Foundation;
using namespace Windows::UI::Xaml;
using namespace Windows::UI::Xaml::Controls;

extern "C" void host_log(const char *msg);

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
        });
}

void App::OnLaunched(LaunchActivatedEventArgs^ e)
{
    write_crash_log("OnLaunched enter");

    auto rootFrame = dynamic_cast<Frame^>(Window::Current->Content);

    if (rootFrame == nullptr)
    {
        rootFrame = ref new Frame();
        Window::Current->Content = rootFrame;
    }

    write_crash_log("OnLaunched: frame created");

    if (rootFrame->Content == nullptr)
    {
        rootFrame->Navigate(MainPage::typeid, e->Arguments);
    }

    write_crash_log("OnLaunched: navigate done");

    Window::Current->Activate();
    write_crash_log("OnLaunched: activated");

    /* Resolve writable LocalFolder path for storage/database persistence */
    {
        auto localFolder = Windows::Storage::ApplicationData::Current->LocalFolder;
        auto folderPath = localFolder->Path;
        size_t len = 0;
        char pathBuf[512];
        wcstombs_s(&len, pathBuf, sizeof(pathBuf),
                    folderPath->Data(), _TRUNCATE);
        phoenix_host_set_data_path(pathBuf);
    }

    /* Device details for DeviceInfo.constants (uses WinRT, so here on the
       UI thread rather than on the host thread). */
    wp_sysinfo_init();

    write_crash_log("OnLaunched: data path set, launching host thread");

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
            write_crash_log("OnLaunched: phoenix_host_start FAILED");
    }
}

void App::OnSuspending(Object^ sender, SuspendingEventArgs^ e)
{
    /* Do NOT shut the host down here.  The phone suspends the app whenever
       it leaves the foreground (lock screen, Start); the OS freezes our
       threads and thaws them on resume.  Shutting down would leave a dead
       guest behind a stale UI after every resume. */
    auto deferral = e->SuspendingOperation->GetDeferral();
    write_crash_log("OnSuspending");
    host_log("[app] suspending (host keeps its state)");
    deferral->Complete();
}

#define DISABLE_XAML_GENERATED_MAIN
#include "App.g.hpp"
