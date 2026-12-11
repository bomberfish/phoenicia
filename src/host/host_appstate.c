/*
 * Host module: AppState (9)
 * App lifecycle and preferences.
 */
#include "host_common.h"
#include "host_registry.h"
#include <stdarg.h>

#define APPSTATE_EXIT               78
#define APPSTATE_HIDE               79
#define APPSTATE_RESTART            80
#define APPSTATE_SET_BACK_HANDLER   81
#define APPSTATE_SET_HOME_INDICATOR 82
#define APPSTATE_SET_REDUCE_MOTION  83
#define APPSTATE_SET_THEME          84

static char s_theme[32] = "dark";
static int s_back_handler_set = 0;

int host_appstate_handler(int method_id, const char *args_json,
                          const uint8_t *body, size_t body_len,
                          char **result_json, uint8_t **result_body,
                          size_t *result_body_len)
{
    *result_body = NULL;
    *result_body_len = 0;

    switch (method_id) {
    case APPSTATE_SET_THEME: {
        char *theme = json_get_string(args_json, "theme");
        HOST_LOG("AppState.setTheme theme=%s", theme ? theme : "(null)");
        if (theme) {
            strncpy(s_theme, theme, sizeof(s_theme) - 1);
            s_theme[sizeof(s_theme) - 1] = '\0';
            free(theme);
        }
        host_fire_event(EVENT_APPEARANCE,
            "{\"theme\":\"dark\",\"colorScheme\":\"dark\"}", NULL, 0);
        *result_json = json_result("{\"ok\":true}");
        return 0;
    }
    case APPSTATE_SET_BACK_HANDLER: {
        int enabled = json_get_bool(args_json, "enabled", 1);
        HOST_LOG("AppState.setBackHandler enabled=%d", enabled);
        s_back_handler_set = enabled;
        *result_json = json_result("{\"ok\":true}");
        return 0;
    }
    case APPSTATE_SET_HOME_INDICATOR:
        HOST_LOG("AppState.setHomeIndicator (no-op)");
        *result_json = json_result("{\"ok\":true}");
        return 0;
    case APPSTATE_SET_REDUCE_MOTION:
        HOST_LOG("AppState.setReduceMotion (no-op)");
        *result_json = json_result("{\"ok\":true}");
        return 0;
    case APPSTATE_EXIT:
        HOST_LOG("AppState.exit");
        *result_json = json_result("{\"ok\":true}");
        return 0;
    case APPSTATE_HIDE:
        HOST_LOG("AppState.hide");
        *result_json = json_result("{\"ok\":true}");
        return 0;
    case APPSTATE_RESTART:
        HOST_LOG("AppState.restart");
        *result_json = json_result("{\"ok\":true}");
        return 0;
    default:
        *result_json = json_result(
            "{\"error\":\"unknown_method\",\"module\":9,\"method\":%d}",
            method_id);
        return -1;
    }
}
