#include "host_registry.h"
#include <stdarg.h>

host_event_callback_t g_event_callback = NULL;

typedef struct {
    int module_id;
    host_module_handler_t handler;
} module_entry_t;

static module_entry_t s_modules[] = {
    { MODULE_ACCESS,          host_access_handler },
    { MODULE_ACCESS_SIGN_IN,  host_access_signin_handler },
    { MODULE_NETWORKING,      host_networking_handler },
    { MODULE_WEBSOCKET,       host_websocket_handler },
    { MODULE_DATABASE,        host_database_handler },
    { MODULE_STORAGE,         host_storage_handler },
    { MODULE_DEVICE_INFO,     host_deviceinfo_handler },
    { MODULE_CRYPTO,          host_crypto_handler },
    { MODULE_TIMING,          host_timing_handler },
    { MODULE_APP_STATE,       host_appstate_handler },
    { MODULE_RN_STRINGS,      host_strings_handler },
    { MODULE_UI_MANAGER,      host_uimanager_handler },
    { 0, NULL }
};

void host_registry_init(host_event_callback_t event_cb)
{
    g_event_callback = event_cb;
    host_networking_init();
    host_websocket_init();
    host_database_init();
    host_storage_init();
    host_crypto_init();
    host_timing_init();
}

void host_registry_shutdown(void)
{
    host_timing_shutdown();
    host_crypto_shutdown();
    host_storage_shutdown();
    host_database_shutdown();
    host_websocket_shutdown();
    host_networking_shutdown();
    g_event_callback = NULL;
}

int host_registry_dispatch(
    int module_id,
    int method_id,
    const char *args_json,
    const uint8_t *body,
    size_t body_len,
    char **result_json,
    uint8_t **result_body,
    size_t *result_body_len)
{
    int i;
    for (i = 0; s_modules[i].handler != NULL; i++) {
        if (s_modules[i].module_id == module_id) {
            HOST_LOG("dispatch module=%d method=%d", module_id, method_id);
            return s_modules[i].handler(method_id, args_json, body, body_len,
                                        result_json, result_body, result_body_len);
        }
    }
    HOST_LOG("stub module=%d method=%d", module_id, method_id);
    return host_stub_handler_ex(module_id, method_id, args_json, body, body_len,
                                result_json, result_body, result_body_len);
}
