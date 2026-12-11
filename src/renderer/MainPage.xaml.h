#pragma once

#include "MainPage.g.h"

namespace WPDiscord
{
    public ref class MainPage sealed
    {
    public:
        MainPage();

        void OnPhoenixReady();
        void UpdateViewTree(Platform::String^ viewTreeJson);

    private:
        void ApplyViewTree(Platform::String^ json);
    };
}
