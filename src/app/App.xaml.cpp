#include "pch.h"
#include "App.xaml.h"
#include "MainPage.xaml.h"
#include "../bridge/bridge.h"
#include "../shim/bionic_loader.h"
#include "../host/host_registry.h"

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

    /* Initialize the Phoenix engine on a background thread */
    Windows::System::Threading::ThreadPool::RunAsync(
        ref new Windows::System::Threading::WorkItemHandler(
            [](IAsyncAction^ action) {
                /* Register all host modules */
                host_registry_init();

                /* Initialize the bridge */
                phoenix_bridge_init();

                /* Load the .so from app package */
                bionic_loader_init();
                bionic_load_library("Assets\\libdiscord.so");
            }));
}

void App::OnSuspending(Object^ sender, SuspendingEventArgs^ e)
{
    auto deferral = e->SuspendingOperation->GetDeferral();
    /* Save state, close gateway connection */
    deferral->Complete();
}
