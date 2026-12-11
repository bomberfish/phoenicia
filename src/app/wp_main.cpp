#include "pch.h"
#include "App.xaml.h"

int main(Platform::Array<Platform::String^>^ args)
{
    (void)args;

    /* DIAGNOSTIC: breadcrumb file to know we got past PE import resolution */
    {
        auto folder = Windows::Storage::ApplicationData::Current->LocalFolder;
        auto path = folder->Path + "\\crash_breadcrumb.txt";
        FILE *f = nullptr;
        size_t len = 0;
        char pathBuf[512];
        wcstombs_s(&len, pathBuf, sizeof(pathBuf), path->Data(), _TRUNCATE);
        f = fopen(pathBuf, "w");
        if (f) { fprintf(f, "main() reached\n"); fclose(f); }
    }

    Windows::UI::Xaml::Application::Start(
        ref new Windows::UI::Xaml::ApplicationInitializationCallback(
            [](Windows::UI::Xaml::ApplicationInitializationCallbackParams^ p) {
                (void)p;
                auto app = ref new Phoenicia::App();
            }));
    return 0;
}
