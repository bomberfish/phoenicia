#pragma once

#include "App.g.h"

namespace Phoenicia
{
    ref class App sealed
    {
    public:
        App();

    protected:
        virtual void OnLaunched(
            Windows::ApplicationModel::Activation::LaunchActivatedEventArgs^ e) override;
        /* FileOpenPicker.PickMultipleFilesAndContinue comes back here. */
        virtual void OnActivated(
            Windows::ApplicationModel::Activation::IActivatedEventArgs^ e) override;

    private:
        Windows::UI::Xaml::Controls::Frame^ EnsureFrame();
        void InitPaths();
        void OnSuspending(Platform::Object^ sender,
            Windows::ApplicationModel::SuspendingEventArgs^ e);
    };
}
