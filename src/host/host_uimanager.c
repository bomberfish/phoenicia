/*
 * Host module: UIManager (59)
 * Receives batched UI update events from the Phoenix Rust core.
 * This is the main UI update path — the core sends ViewKind tree diffs here.
 *
 * The UIManager receives serialized view tree operations (create, update,
 * delete nodes) and forwards them to the XAML renderer. For day-1 PoC,
 * we parse the batch and pass it to the renderer callback.
 */
#include "host_common.h"
#include "host_registry.h"
#include <stdarg.h>

/* Method IDs */
#define UI_BATCH_EVENTS 238
#define UI_WARM_UP      1428

/*
 * Callback for UI updates — set by the renderer layer.
 * The renderer implements this to receive view tree diffs.
 *
 * batch_json: JSON array of operations like:
 *   [{"op":"create","id":1,"kind":"view","props":{...},"parent":0,"index":0},
 *    {"op":"update","id":1,"props":{"text":"hello"}},
 *    {"op":"delete","id":1}]
 *
 * body may contain binary data (e.g. images) referenced by the batch.
 */
typedef void (*ui_batch_callback_t)(
    const char *batch_json,
    const uint8_t *body,
    size_t body_len
);

static ui_batch_callback_t s_ui_callback = NULL;

void host_uimanager_set_callback(ui_batch_callback_t cb)
{
    s_ui_callback = cb;
}

int host_uimanager_handler(int method_id, const char *args_json,
                           const uint8_t *body, size_t body_len,
                           char **result_json, uint8_t **result_body,
                           size_t *result_body_len)
{
    *result_body = NULL;
    *result_body_len = 0;

    switch (method_id) {
    case UI_BATCH_EVENTS: {
        HOST_LOG("UIManager.batchEvents len=%zu",
                 args_json ? strlen(args_json) : 0);

        if (s_ui_callback && args_json) {
            s_ui_callback(args_json, body, body_len);
        }

        /* Fire @batch event to acknowledge */
        host_fire_event(EVENT_BATCH, "{\"ok\":true}", NULL, 0);

        *result_json = json_result("{\"ok\":true}");
        return 0;
    }
    case UI_WARM_UP: {
        HOST_LOG("UIManager.warmUp (no-op)");
        *result_json = json_result("{\"ok\":true}");
        return 0;
    }
    default:
        *result_json = json_result(
            "{\"error\":\"unknown_method\",\"module\":59,\"method\":%d}",
            method_id);
        return -1;
    }
}
