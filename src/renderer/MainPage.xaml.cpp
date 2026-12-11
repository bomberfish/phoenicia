#include "pch.h"
#include "MainPage.xaml.h"
#include "renderer.h"

using namespace WPDiscord;
using namespace Platform;
using namespace Windows::UI::Core;
using namespace Windows::UI::Xaml;
using namespace Windows::UI::Xaml::Controls;

MainPage::MainPage()
{
    InitializeComponent();
    renderer_set_root(RootContainer);
}

void MainPage::OnPhoenixReady()
{
    Dispatcher->RunAsync(CoreDispatcherPriority::Normal,
        ref new DispatchedHandler([this]() {
            LoadingOverlay->Visibility = Windows::UI::Xaml::Visibility::Collapsed;
        }));
}

void MainPage::UpdateViewTree(String^ viewTreeJson)
{
    Dispatcher->RunAsync(CoreDispatcherPriority::Normal,
        ref new DispatchedHandler([this, viewTreeJson]() {
            ApplyViewTree(viewTreeJson);
        }));
}

void MainPage::ApplyViewTree(String^ json)
{
    /* Convert Platform::String to UTF-8 for the C renderer */
    const wchar_t* wstr = json->Data();
    int len = WideCharToMultiByte(CP_UTF8, 0, wstr, -1, NULL, 0, NULL, NULL);
    char* utf8 = (char*)malloc(len);
    WideCharToMultiByte(CP_UTF8, 0, wstr, -1, utf8, len, NULL, NULL);

    renderer_update(utf8);

    free(utf8);
}
