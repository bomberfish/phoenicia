#include "pch.h"
#include "App.xaml.h"
#include "MainPage.xaml.h"
#include "host_main.h"

using namespace Phoenicia;
using namespace Platform;
using namespace Windows::ApplicationModel;
using namespace Windows::ApplicationModel::Activation;
using namespace Windows::Foundation;
using namespace Windows::UI::Xaml;
using namespace Windows::UI::Xaml::Controls;

App::App()
{
    Suspending += ref new SuspendingEventHandler(this, &App::OnSuspending);
}

void App::OnLaunched(LaunchActivatedEventArgs^ e)
{
    auto rootFrame = dynamic_cast<Frame^>(Window::Current->Content);

    if (rootFrame == nullptr)
    {
        rootFrame = ref new Frame();
        Window::Current->Content = rootFrame;
    }

    if (rootFrame->Content == nullptr)
    {
        rootFrame->Navigate(MainPage::typeid, e->Arguments);
    }

    Window::Current->Activate();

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

    Windows::System::Threading::ThreadPool::RunAsync(
        ref new Windows::System::Threading::WorkItemHandler(
            [](IAsyncAction^ action) {
                phoenix_host_main("Assets\\liblibdiscord_wasm_host.so");
            }));
}

void App::OnSuspending(Object^ sender, SuspendingEventArgs^ e)
{
    auto deferral = e->SuspendingOperation->GetDeferral();
    phoenix_host_request_shutdown();
    deferral->Complete();
}

#define DISABLE_XAML_GENERATED_MAIN
#include "App.g.hpp"
