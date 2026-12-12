#pragma once

#include "src\setup\SetupPage.g.h"

#include <memory>
#include <string>

namespace Phoenicia
{
    struct SetupRun;

    /* First-launch screen that fills the resource store (src/setup) from
       Discord's APKs, downloaded or picked by the user. */
    public ref class SetupPage sealed
    {
    public:
        SetupPage();

    internal:
        /* Files from FileOpenPicker.PickMultipleFilesAndContinue, routed
           here by App::OnActivated (possibly into a re-created page). */
        void ContinueWithFiles(Windows::Foundation::Collections::IVectorView<Windows::Storage::StorageFile^>^ files,
                               Windows::Foundation::Collections::ValueSet^ data);

        /* Called on the UI thread by the worker. */
        void Log(int level, const std::string &msg);
        void SetStatus(Platform::String^ status, Platform::String^ detail, double fraction);
        void RunFinished(int result, Platform::String^ message);

    private:
        enum class Action { None, Download, DownloadDensity, Files };
        enum class UiState { Choice, Running, Failed };

        void OnLoaded(Platform::Object^ sender, Windows::UI::Xaml::RoutedEventArgs^ e);
        void OnDensityChecked(Platform::Object^ sender, Windows::UI::Xaml::RoutedEventArgs^ e);
        void OnDownloadClick(Platform::Object^ sender, Windows::UI::Xaml::RoutedEventArgs^ e);
        void OnChooseClick(Platform::Object^ sender, Windows::UI::Xaml::RoutedEventArgs^ e);
        void OnSkipClick(Platform::Object^ sender, Windows::UI::Xaml::RoutedEventArgs^ e);
        void OnPrimaryActionClick(Platform::Object^ sender, Windows::UI::Xaml::RoutedEventArgs^ e);
        void OnSecondaryActionClick(Platform::Object^ sender, Windows::UI::Xaml::RoutedEventArgs^ e);

        void DetectDensity();
        void ShowState(UiState s);
        void StartRun(Action a);
        void PickFiles();
        void Finish();
        void LeaveForMain();

        std::string m_density;          /* "hdpi" or "xxhdpi" */
        std::string m_store;            /* LocalCacheFolder\discord\359201 */
        Action m_lastAction;
        Action m_failAction;            /* what "retry"/primary does after a failure */
        UiState m_state;
        std::shared_ptr<SetupRun> m_run;
        Windows::Foundation::Collections::IVectorView<Windows::Storage::StorageFile^>^ m_files;
        bool m_loaded;
        bool m_left;
    };
}
