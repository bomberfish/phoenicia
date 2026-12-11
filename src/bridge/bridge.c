/*
 * bridge.c — Phoenix bridge dispatch
 *
 * Routes phoenix.bridge.invoke() calls to registered host module handlers
 * and dispatches events from host back to the Rust core.
 */

#include "bridge.h"
#include "bridge_modules.h"

#include <stdlib.h>
#include <string.h>
#include <stdio.h>

/* ------------------------------------------------------------------ */
/* Module registry                                                    */
/* ------------------------------------------------------------------ */

#define MAX_MODULES 128

typedef struct {
    int module_id;
    const char *name;
    phoenix_module_handler_fn handler;
} module_entry_t;

static module_entry_t s_modules[MAX_MODULES];
static int s_module_count = 0;

int phoenix_register_module(int module_id, const char *name,
                            phoenix_module_handler_fn handler)
{
    int i;
    if (s_module_count >= MAX_MODULES)
        return -1;

    for (i = 0; i < s_module_count; i++) {
        if (s_modules[i].module_id == module_id) {
            s_modules[i].handler = handler;
            s_modules[i].name = name;
            return 0;
        }
    }

    s_modules[s_module_count].module_id = module_id;
    s_modules[s_module_count].name = name;
    s_modules[s_module_count].handler = handler;
    s_module_count++;
    return 0;
}

phoenix_module_handler_fn phoenix_find_module(int module_id)
{
    int i;
    for (i = 0; i < s_module_count; i++) {
        if (s_modules[i].module_id == module_id)
            return s_modules[i].handler;
    }
    return NULL;
}

static const char *find_module_name(int module_id)
{
    int i;
    for (i = 0; i < s_module_count; i++) {
        if (s_modules[i].module_id == module_id)
            return s_modules[i].name;
    }
    return "unknown";
}

/* ------------------------------------------------------------------ */
/* Event dispatch (host -> core)                                      */
/* ------------------------------------------------------------------ */

static phoenix_event_callback_fn s_event_callback = NULL;

void phoenix_set_event_callback(phoenix_event_callback_fn callback)
{
    s_event_callback = callback;
}

void phoenix_dispatch_event(int event_id, const char *data_json,
                            const uint8_t *body, size_t body_len)
{
    if (s_event_callback) {
        s_event_callback(event_id, data_json, body, body_len);
    }
}

/* ------------------------------------------------------------------ */
/* Stub handler for unimplemented modules                             */
/* ------------------------------------------------------------------ */

static int stub_handler(int method_id, const char *args_json,
                        const uint8_t *body, size_t body_len,
                        char **result_json, uint8_t **result_body,
                        size_t *result_body_len)
{
    (void)args_json; (void)body; (void)body_len;
    (void)result_body; (void)result_body_len;

    *result_json = _strdup("{\"error\":\"not_implemented\"}");
    *result_body = NULL;
    *result_body_len = 0;
    return PHOENIX_ERR_NOT_IMPL;
}

/* ------------------------------------------------------------------ */
/* Bridge invoke                                                      */
/* ------------------------------------------------------------------ */

int phoenix_bridge_invoke(int module_id, int method_id,
                          const char *args_json,
                          const uint8_t *body, size_t body_len,
                          char **result_json,
                          uint8_t **result_body,
                          size_t *result_body_len)
{
    phoenix_module_handler_fn handler;
    int rc;

    *result_json = NULL;
    *result_body = NULL;
    *result_body_len = 0;

    handler = phoenix_find_module(module_id);
    if (!handler) {
#ifdef PHOENIX_DEBUG
        fprintf(stderr, "[bridge] unregistered module %d, method %d\n",
                module_id, method_id);
#endif
        return stub_handler(method_id, args_json, body, body_len,
                            result_json, result_body, result_body_len);
    }

#ifdef PHOENIX_DEBUG
    fprintf(stderr, "[bridge] invoke %s(%d).%d args=%s\n",
            find_module_name(module_id), module_id, method_id,
            args_json ? args_json : "(null)");
#endif

    rc = handler(method_id, args_json, body, body_len,
                 result_json, result_body, result_body_len);

#ifdef PHOENIX_DEBUG
    fprintf(stderr, "[bridge] -> rc=%d json=%s\n",
            rc, *result_json ? *result_json : "(null)");
#endif

    return rc;
}

/* ------------------------------------------------------------------ */
/* Initialization                                                     */
/* ------------------------------------------------------------------ */

void phoenix_bridge_init(void)
{
    s_module_count = 0;
    s_event_callback = NULL;
    memset(s_modules, 0, sizeof(s_modules));
    phoenix_modules_init();
}
