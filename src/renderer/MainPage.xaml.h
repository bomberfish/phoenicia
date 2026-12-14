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

        bool m_initialized;
    };
}
