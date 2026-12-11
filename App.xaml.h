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

    private:
        void OnSuspending(Platform::Object^ sender,
            Windows::ApplicationModel::SuspendingEventArgs^ e);
    };
}
