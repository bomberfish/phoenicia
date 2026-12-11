#include "pch.h"
#include "App.xaml.h"

int main(Platform::Array<Platform::String^>^ args)
{
    (void)args;
    Windows::UI::Xaml::Application::Start(
        ref new Windows::UI::Xaml::ApplicationInitializationCallback(
            [](Windows::UI::Xaml::ApplicationInitializationCallbackParams^ p) {
                (void)p;
                auto app = ref new Phoenicia::App();
            }));
    return 0;
}
