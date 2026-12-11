#pragma once

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    RENDERER_OK = 0,
    RENDERER_ERR_PARSE = -1,
    RENDERER_ERR_NO_ROOT = -2,
    RENDERER_ERR_INVALID_KIND = -3,
} renderer_result_t;

void renderer_init(void);
void renderer_shutdown(void);

renderer_result_t renderer_update(const char *view_tree_json, int len);

renderer_result_t renderer_handle_event(const char *event_json, int len);

void renderer_set_tap_callback(void (*cb)(const char *key, const char *action));
void renderer_set_input_callback(void (*cb)(const char *key, const char *text));
void renderer_set_scroll_callback(void (*cb)(const char *key, double offset));

#ifdef __cplusplus
}
#endif
