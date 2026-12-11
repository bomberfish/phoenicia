#pragma once

#include "src\renderer\MainPage.g.h"

namespace Phoenicia
{
    public ref class MainPage sealed
    {
    public:
        MainPage();

    internal:
        void UpdateViewTree(const char *json, int len);

    private:
        void OnPageLoaded(Platform::Object^ sender, Windows::UI::Xaml::RoutedEventArgs^ e);
        void HideLoadingPanel();
        void ShowError(Platform::String^ message);

        bool m_initialized;
    };
}
