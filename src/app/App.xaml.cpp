#include "pch.h"
#include "App.xaml.h"
#include "MainPage.xaml.h"
#include "../bridge/bridge.h"
#include "../borg/borg_loader.h"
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
        /* A frame turnstiles each page in by default: the first page is
           the launch screen again, which has to be simply there, not
           swung in over the system's.  There is no other page. */
        rootFrame->ContentTransitions = nullptr;
        Window::Current->Content = rootFrame;
    }

    /* The system's launch screen has no status bar; neither has ours, from
       its first frame (azimuth.cpp brings the bar back with Discord). */
    try { Windows::UI::ViewManagement::StatusBar::GetForCurrentView()->HideAsync(); } catch (...) { }

    if (rootFrame->Content == nullptr)
    {
        rootFrame->Navigate(MainPage::typeid, e->Arguments);
    }

    /* The system takes its launch screen down at the first frame after
       Activate: MainPage activates once its copy of the logo is decoded,
       so that frame already has it.  Should the image never say, activate
       anyway shortly. */
    auto fallback = ref new DispatcherTimer();
    TimeSpan wait;
    wait.Duration = 6000000;     /* 600 ms */
    fallback->Interval = wait;
    fallback->Tick += ref new EventHandler<Object^>([fallback](Object^, Object^) {
        fallback->Stop();
        Window::Current->Activate();
    });
    fallback->Start();

    /* Initialize the Phoenix engine on a background thread */
    Windows::System::Threading::ThreadPool::RunAsync(
        ref new Windows::System::Threading::WorkItemHandler(
            [](IAsyncAction^ action) {
                /* Register all host modules */
                host_registry_init();

                /* Initialize the bridge */
                phoenix_bridge_init();

                /* Load the .so from app package */
                borg_loader_init();
                borg_load_library("Assets\\libdiscord.so");
            }));
}

void App::OnSuspending(Object^ sender, SuspendingEventArgs^ e)
{
    auto deferral = e->SuspendingOperation->GetDeferral();
    /* Save state, close gateway connection */
    deferral->Complete();
}
