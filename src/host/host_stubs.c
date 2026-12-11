/*
 * Host module: Stubs (catch-all)
 * Handles any module/method not covered by a specific implementation.
 * Returns not_implemented for most, with special responses for known modules.
 */
#include "host_common.h"
#include "host_registry.h"
#include <stdarg.h>

/* HostRules module has many methods that the core queries for configuration.
 * Return sane defaults for the ones that matter. */
static int handle_host_rules(int method_id, const char *args_json,
                             char **result_json)
{
    switch (method_id) {
    case 1184: /* classify */
        *result_json = json_result("{\"classification\":\"default\"}");
        return 0;
    case 1185: /* post */
        *result_json = json_result("{\"ok\":true}");
        return 0;
    case 1186: /* readClears */
        *result_json = json_result("{\"clearType\":\"focused\"}");
        return 0;
    case 1192: /* sharedFileCap */
        *result_json = json_result("{\"maxSize\":26214400}");
        return 0;
    case 1193: /* retryWait */
        *result_json = json_result("{\"base\":1000,\"max\":30000}");
        return 0;
    case 1194: /* imageBudgets */
        *result_json = json_result("{\"memory\":134217728,\"disk\":268435456}");
        return 0;
    case 1195: /* cachePolicy */
        *result_json = json_result("{\"maxAge\":86400}");
        return 0;
    case 1196: /* imageVariants */
        *result_json = json_result("{\"variants\":[\"webp\",\"png\",\"jpg\"]}");
        return 0;
    case 1453: /* stackLaunch */
        *result_json = json_result("{\"stack\":\"main\"}");
        return 0;
    case 1634: /* signInRequired */
        *result_json = json_result("{\"required\":true}");
        return 0;
    default:
        return -1;
    }
}

/* Data module — read bundled data, language install */
static int handle_data(int method_id, const char *args_json,
                       char **result_json)
{
    switch (method_id) {
    case 112: /* read */
        HOST_LOG("Data.read");
        *result_json = json_result("{\"data\":null}");
        return 0;
    case 462: /* installLanguage */
        HOST_LOG("Data.installLanguage (no-op)");
        *result_json = json_result("{\"ok\":true}");
        return 0;
    default:
        return -1;
    }
}

/* Clipboard module */
static int handle_clipboard(int method_id, const char *args_json,
                            char **result_json)
{
    switch (method_id) {
    case 104: /* getString */
        *result_json = json_result("{\"text\":\"\"}");
        return 0;
    case 105: /* setItem */
    case 106: /* setString */
        HOST_LOG("Clipboard.set");
        *result_json = json_result("{\"ok\":true}");
        return 0;
    default:
        return -1;
    }
}

/* Keyboard module */
static int handle_keyboard(int method_id, const char *args_json,
                           char **result_json)
{
    if (method_id == 147) { /* dismiss */
        *result_json = json_result("{\"ok\":true}");
        return 0;
    }
    return -1;
}

/* Linking module */
static int handle_linking(int method_id, const char *args_json,
                          char **result_json)
{
    switch (method_id) {
    case 148: /* openAccessibilitySettings */
    case 149: /* openSettings */
    case 150: /* openURL */
    case 2141: /* openNotificationSettings */
        HOST_LOG("Linking method=%d (stubbed)", method_id);
        *result_json = json_result("{\"ok\":true}");
        return 0;
    default:
        return -1;
    }
}

int host_stub_handler(int method_id, const char *args_json,
                      const uint8_t *body, size_t body_len,
                      char **result_json, uint8_t **result_body,
                      size_t *result_body_len)
{
    /* This is called from registry_dispatch with the original module_id
     * unavailable. We only get method_id. The method IDs are globally unique
     * in the Phoenix schema so we can still route. But for the catch-all
     * we just log and return not_implemented. */
    *result_body = NULL;
    *result_body_len = 0;

    HOST_LOG("STUB method=%d (not implemented)", method_id);
    *result_json = json_result("{\"error\":\"not_implemented\",\"method\":%d}",
                               method_id);
    return 0;
}

/* Extended stub handler that receives module_id — called from registry for
 * modules that have no registered handler. */
int host_stub_handler_ex(int module_id, int method_id, const char *args_json,
                         const uint8_t *body, size_t body_len,
                         char **result_json, uint8_t **result_body,
                         size_t *result_body_len)
{
    *result_body = NULL;
    *result_body_len = 0;

    /* Try specific stub handlers first */
    switch (module_id) {
    case MODULE_HOST_RULES:
        if (handle_host_rules(method_id, args_json, result_json) == 0)
            return 0;
        break;
    case MODULE_DATA:
        if (handle_data(method_id, args_json, result_json) == 0)
            return 0;
        break;
    case MODULE_CLIPBOARD:
        if (handle_clipboard(method_id, args_json, result_json) == 0)
            return 0;
        break;
    case MODULE_KEYBOARD:
        if (handle_keyboard(method_id, args_json, result_json) == 0)
            return 0;
        break;
    case MODULE_LINKING:
        if (handle_linking(method_id, args_json, result_json) == 0)
            return 0;
        break;

    /* Modules that report unsupported */
    case MODULE_VOICE:
        HOST_LOG("Voice module=%d method=%d (unsupported)", module_id, method_id);
        *result_json = json_result("{\"supported\":false}");
        return 0;
    case MODULE_PUSH:
        HOST_LOG("Push module=%d method=%d (stubbed)", module_id, method_id);
        *result_json = json_result("{\"ok\":true}");
        return 0;
    case MODULE_PLAY_INTEGRITY:
        HOST_LOG("PlayIntegrity method=%d (unsupported)", method_id);
        *result_json = json_result("{\"supported\":false}");
        return 0;
    case MODULE_APP_ATTEST:
        HOST_LOG("AppAttest method=%d (unsupported)", method_id);
        *result_json = json_result("{\"supported\":false}");
        return 0;
    case MODULE_GOOGLE_BILLING:
    case MODULE_STOREKIT:
        *result_json = json_result("{\"supported\":false}");
        return 0;
    case MODULE_MEDIA_TRANSCODER:
    case MODULE_MEDIA_PICKER:
        *result_json = json_result("{\"error\":\"not_available\"}");
        return 0;
    case MODULE_CRASH_REPORTS:
    case MODULE_CRASH_REPORTER:
    case MODULE_BUG_REPORTER:
        *result_json = json_result("{\"ok\":true}");
        return 0;
    case MODULE_PERF:
        *result_json = json_result("{\"ok\":true}");
        return 0;
    case MODULE_DIAGNOSTICS:
        *result_json = json_result("{\"ok\":true}");
        return 0;
    case MODULE_UPDATES:
    case MODULE_OTA:
        *result_json = json_result("{\"status\":\"upToDate\"}");
        return 0;
    case MODULE_IMAGE_LOADS:
        *result_json = json_result("{\"ok\":true}");
        return 0;
    case MODULE_TEXT_METRICS:
        if (method_id == 466) /* textWidth */
            *result_json = json_result("{\"width\":100.0}");
        else
            *result_json = json_result("{\"ok\":true}");
        return 0;
    }

    HOST_LOG("STUB module=%d method=%d", module_id, method_id);
    *result_json = json_result(
        "{\"error\":\"not_implemented\",\"module\":%d,\"method\":%d}",
        module_id, method_id);
    return 0;
}
