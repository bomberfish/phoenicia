/*
 * Host module: AppState (9)
 * Application lifecycle and state management.
 */
#include "host_common.h"
#include "host_registry.h"
#include <stdarg.h>

/* Method IDs */
#define APPSTATE_EXIT              78
#define APPSTATE_HIDE              79
#define APPSTATE_RESTART           80
#define APPSTATE_SET_BACK_HANDLER  81
#define APPSTATE_SET_HOME_INDICATOR 82
#define APPSTATE_SET_REDUCE_MOTION 83
#define APPSTATE_SET_THEME         84

static int s_back_handler_enabled = 0;
static int s_reduce_motion = 0;
static char s_theme[32] = "dark";

int host_appstate_handler(int method_id, const char *args_json,
                          const uint8_t *body, size_t body_len,
                          char **result_json, uint8_t **result_body,
                          size_t *result_body_len)
{
    *result_body = NULL;
    *result_body_len = 0;

    switch (method_id) {
    case APPSTATE_EXIT: {
        HOST_LOG("AppState.exit");
        /* On real WP8.1 we'd call Application.Current.Terminate()
         * For now, fire event and let the app handle it */
        host_fire_event(EVENT_APP, "{\"type\":\"exit\"}", NULL, 0);
        *result_json = json_result("{\"ok\":true}");
        return 0;
    }
    case APPSTATE_HIDE: {
        HOST_LOG("AppState.hide");
        *result_json = json_result("{\"ok\":true}");
        return 0;
    }
    case APPSTATE_RESTART: {
        HOST_LOG("AppState.restart");
        host_fire_event(EVENT_APP, "{\"type\":\"restart\"}", NULL, 0);
        *result_json = json_result("{\"ok\":true}");
        return 0;
    }
    case APPSTATE_SET_BACK_HANDLER: {
        s_back_handler_enabled = json_get_bool(args_json, "enabled", 0);
        HOST_LOG("AppState.setBackHandler enabled=%d", s_back_handler_enabled);
        *result_json = json_result("{\"ok\":true}");
        return 0;
    }
    case APPSTATE_SET_HOME_INDICATOR: {
        HOST_LOG("AppState.setHomeIndicator (no-op on WP)");
        *result_json = json_result("{\"ok\":true}");
        return 0;
    }
    case APPSTATE_SET_REDUCE_MOTION: {
        s_reduce_motion = json_get_bool(args_json, "enabled", 0);
        HOST_LOG("AppState.setReduceMotion %d", s_reduce_motion);
        host_fire_event(341, /* @reduceMotion */
            s_reduce_motion ? "{\"enabled\":true}" : "{\"enabled\":false}",
            NULL, 0);
        *result_json = json_result("{\"ok\":true}");
        return 0;
    }
    case APPSTATE_SET_THEME: {
        char *theme = json_get_string(args_json, "theme");
        HOST_LOG("AppState.setTheme %s", theme ? theme : "(null)");
        if (theme) {
            strncpy(s_theme, theme, sizeof(s_theme) - 1);
            free(theme);
        }
        {
            char ev[128];
            snprintf(ev, sizeof(ev), "{\"theme\":\"%s\"}", s_theme);
            host_fire_event(EVENT_APPEARANCE, ev, NULL, 0);
        }
        *result_json = json_result("{\"ok\":true}");
        return 0;
    }
    default:
        *result_json = json_result(
            "{\"error\":\"unknown_method\",\"module\":9,\"method\":%d}",
            method_id);
        return -1;
    }
}
