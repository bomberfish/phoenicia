/*
 * setup_app.h — what the setup page needs from the App (App.xaml.cpp).
 */
#pragma once

namespace Phoenicia
{
    /* Start the Phoenix host (idempotent).  Called once the resource store
       is ready, or the user skipped setup. */
    void StartPhoenixHost();
}
