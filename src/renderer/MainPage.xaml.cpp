#include "pch.h"
#include "MainPage.xaml.h"
#include "renderer.h"
#include "xaml_bridge.h"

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

    PhoenixRenderer::XamlBridge::Init(RootPanel);
    renderer_init();
    m_initialized = true;
}

void MainPage::UpdateViewTree(const char *json, int len)
{
    if (!m_initialized) return;

    Dispatcher->RunAsync(CoreDispatcherPriority::Normal,
        ref new DispatchedHandler([this, json, len]() {
            HideLoadingPanel();

            renderer_result_t result = renderer_update(json, len);
            if (result != RENDERER_OK) {
                ShowError("Failed to render view tree");
            }
        }));
}

void MainPage::HideLoadingPanel()
{
    if (LoadingPanel->Visibility == Windows::UI::Xaml::Visibility::Visible)
        LoadingPanel->Visibility = Windows::UI::Xaml::Visibility::Collapsed;
}

void MainPage::ShowError(String^ message)
{
    auto tb = ref new TextBlock();
    tb->Text = message;
    tb->Foreground = PhoenixRenderer::BrushFromARGB(0xFFED4245);
    tb->FontSize = 14;
    tb->HorizontalAlignment = Windows::UI::Xaml::HorizontalAlignment::Center;
    tb->VerticalAlignment = Windows::UI::Xaml::VerticalAlignment::Bottom;
    tb->Margin = Thickness(0, 0, 0, 20);

    OverlayPanel->Children->Clear();
    OverlayPanel->Children->Append(tb);
}

#include "src\renderer\MainPage.g.hpp"
