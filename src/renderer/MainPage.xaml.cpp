#include "pch.h"
#include "MainPage.xaml.h"
#include "azimuth.h"
#include "host_input_events.h"
#include "settings.h"

using namespace Phoenicia;
using namespace Windows::UI::Core;
using namespace Windows::UI::Xaml;
using namespace Windows::UI::Xaml::Controls;
using namespace Platform;

MainPage::MainPage()
    : m_initialized(false)
{
    InitializeComponent();
}

void MainPage::OnPageLoaded(Object^ sender, RoutedEventArgs^ e)
{
    if (m_initialized) return;

    /* the launch screen stays, without a status bar, until the first tree
       is drawn (azimuth.cpp brings the bar back); App hides it already
       before a normal launch, this is for the way in from setup */
    try { Windows::UI::ViewManagement::StatusBar::GetForCurrentView()->HideAsync(); } catch (...) { }

    phx_settings_attach(reinterpret_cast<void *>(this), reinterpret_cast<void *>(OverlayPanel));
    azimuth_init(reinterpret_cast<void *>(RootPanel));

    /* Leaving Handled false lets the system close the app. */
    Windows::Phone::UI::Input::HardwareButtons::BackPressed +=
        ref new Windows::Foundation::EventHandler<Windows::Phone::UI::Input::BackPressedEventArgs^>(
            [](Object^, Windows::Phone::UI::Input::BackPressedEventArgs^ args) {
                /* the settings page first, then whatever Discord has open */
                if (phx_settings_back() || host_back_pressed())
                    args->Handled = true;
            });
    /* The camera button, pressed half or all the way: a picture of the
       screen and the tree behind it, for looking into a screen that is
       wrong (azimuth_snapshot_now). */
    try {
        Windows::Phone::UI::Input::HardwareButtons::CameraHalfPressed +=
            ref new Windows::Foundation::EventHandler<Windows::Phone::UI::Input::CameraEventArgs^>(
                [](Object^, Windows::Phone::UI::Input::CameraEventArgs^) { azimuth_snapshot_now(); });
        Windows::Phone::UI::Input::HardwareButtons::CameraPressed +=
            ref new Windows::Foundation::EventHandler<Windows::Phone::UI::Input::CameraEventArgs^>(
                [](Object^, Windows::Phone::UI::Input::CameraEventArgs^) { azimuth_snapshot_now(); });
    } catch (...) { }
    m_initialized = true;
}

void MainPage::HideLoadingPanel()
{
    if (LoadingPanel->Visibility == Windows::UI::Xaml::Visibility::Visible)
        LoadingPanel->Visibility = Windows::UI::Xaml::Visibility::Collapsed;
}

void MainPage::ShowError(Platform::String^ message)
{
    auto tb = ref new TextBlock();
    tb->Text = message;
    auto color = Windows::UI::Colors::Red;
    tb->Foreground = ref new Windows::UI::Xaml::Media::SolidColorBrush(color);
    tb->FontSize = 14;
    tb->HorizontalAlignment = Windows::UI::Xaml::HorizontalAlignment::Center;
    tb->VerticalAlignment = Windows::UI::Xaml::VerticalAlignment::Bottom;
    tb->Margin = Thickness(0, 0, 0, 20);

    OverlayPanel->Children->Clear();
    OverlayPanel->Children->Append(tb);
}

#include "src\renderer\MainPage.g.hpp"
