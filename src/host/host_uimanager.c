/*
 * Host module: UIManager (59)
 * Receives batched UI update events from the Rust core and forwards to renderer.
 */
#include "host_common.h"
#include "host_registry.h"
#include <stdarg.h>

#define UIMANAGER_BATCH_EVENTS  238
#define UIMANAGER_WARM_UP       1428

typedef void (*ui_update_callback_t)(const char *json, int json_len,
                                     const uint8_t *body, size_t body_len);

static ui_update_callback_t s_ui_callback = NULL;
static CRITICAL_SECTION s_ui_lock;
static int s_initialized = 0;
static int s_batch_count = 0;

void host_uimanager_set_callback(ui_update_callback_t cb)
{
    if (!s_initialized) {
        InitializeCriticalSectionEx(&s_ui_lock, 0, 0);
        s_initialized = 1;
    }
    EnterCriticalSection(&s_ui_lock);
    s_ui_callback = cb;
    LeaveCriticalSection(&s_ui_lock);
}

int host_uimanager_handler(int method_id, const char *args_json,
                           const uint8_t *body, size_t body_len,
                           char **result_json, uint8_t **result_body,
                           size_t *result_body_len)
{
    *result_body = NULL;
    *result_body_len = 0;

    switch (method_id) {
    case UIMANAGER_BATCH_EVENTS: {
        int args_len;
        s_batch_count++;
        HOST_LOG("UIManager.batchEvents #%d argsLen=%d bodyLen=%zu",
                 s_batch_count,
                 args_json ? (int)strlen(args_json) : 0,
                 body_len);

        args_len = args_json ? (int)strlen(args_json) : 0;

        if (s_initialized) {
            EnterCriticalSection(&s_ui_lock);
            if (s_ui_callback) {
                s_ui_callback(args_json, args_len, body, body_len);
            }
            LeaveCriticalSection(&s_ui_lock);
        }

        host_fire_event(EVENT_BATCH, "{\"ok\":true}", NULL, 0);
        *result_json = json_result("{\"ok\":true}");
        return 0;
    }
    case UIMANAGER_WARM_UP:
        HOST_LOG("UIManager.warmUp (no-op)");
        *result_json = json_result("{\"ok\":true}");
        return 0;
    default:
        *result_json = json_result(
            "{\"error\":\"unknown_method\",\"module\":59,\"method\":%d}",
            method_id);
        return -1;
    }
}
