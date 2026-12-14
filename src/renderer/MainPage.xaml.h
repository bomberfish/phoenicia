#pragma once

#include "src\renderer\MainPage.g.h"

namespace Phoenicia
{
    public ref class MainPage sealed
    {
    public:
        MainPage();

    internal:
        void HideLoadingPanel();
        void ShowError(Platform::String^ message);

    private:
        void OnPageLoaded(Platform::Object^ sender, Windows::UI::Xaml::RoutedEventArgs^ e);
        void OnSplashReady(Platform::Object^ sender, Windows::UI::Xaml::RoutedEventArgs^ e);
        void OnSplashFailed(Platform::Object^ sender, Windows::UI::Xaml::ExceptionRoutedEventArgs^ e);

        bool m_initialized;
    };
}
