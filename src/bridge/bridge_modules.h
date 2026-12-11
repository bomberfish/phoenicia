/*
 * bridge_modules.h — Host module registration interface
 *
 * Each host module implements a handler with this signature and registers
 * it via phoenix_register_module(). The bridge dispatch calls the matching
 * handler when the Rust core invokes phoenix.bridge.invoke().
 */

#ifndef PHOENIX_BRIDGE_MODULES_H
#define PHOENIX_BRIDGE_MODULES_H

#include <stdint.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Return codes from module handlers */
#define PHOENIX_OK              0
#define PHOENIX_ERR_UNKNOWN     (-1)
#define PHOENIX_ERR_NOT_IMPL    (-2)
#define PHOENIX_ERR_BAD_ARGS    (-3)
#define PHOENIX_ERR_INTERNAL    (-4)

/*
 * Module handler callback.
 *
 * method_id      — numeric method within the module
 * args_json      — JSON-encoded arguments string (may be NULL)
 * body           — binary body payload (may be NULL)
 * body_len       — length of body
 * result_json    — OUT: handler allocates with malloc(); caller frees
 * result_body    — OUT: handler allocates with malloc(); caller frees
 * result_body_len— OUT: length of result_body
 *
 * Return PHOENIX_OK on success, negative on error.
 */
typedef int (*phoenix_module_handler_fn)(
    int method_id,
    const char *args_json,
    const uint8_t *body,
    size_t body_len,
    char **result_json,
    uint8_t **result_body,
    size_t *result_body_len
);

/*
 * Register a host module handler for the given module_id.
 * Returns 0 on success, -1 if the table is full.
 */
int phoenix_register_module(int module_id, const char *name,
                            phoenix_module_handler_fn handler);

/*
 * Look up a registered handler by module_id.
 * Returns NULL if not registered.
 */
phoenix_module_handler_fn phoenix_find_module(int module_id);

/*
 * Initialize all built-in host modules (call once at startup).
 */
void phoenix_modules_init(void);

#ifdef __cplusplus
}
#endif

#endif /* PHOENIX_BRIDGE_MODULES_H */
