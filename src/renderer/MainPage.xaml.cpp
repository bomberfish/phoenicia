#include "pch.h"
#include "MainPage.xaml.h"
#include "xaml_renderer.h"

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

    xaml_renderer_init(reinterpret_cast<void *>(RootPanel));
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
