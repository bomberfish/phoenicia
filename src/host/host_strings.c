/*
 * Host module: RnStrings (1403)
 * String resource loading and formatting.
 * For PoC: returns English strings, minimal formatting.
 */
#include "host_common.h"
#include "host_registry.h"
#include <stdarg.h>

/* Method IDs */
#define STRINGS_LOAD        1404
#define STRINGS_ASSETS      1405
#define STRINGS_SET_LOCALE  1406
#define STRINGS_COMPOSE     1407
#define STRINGS_PLAN        1864
#define STRINGS_PACK_LOCALE 2183

static char s_locale[16] = "en";

int host_strings_handler(int method_id, const char *args_json,
                         const uint8_t *body, size_t body_len,
                         char **result_json, uint8_t **result_body,
                         size_t *result_body_len)
{
    *result_body = NULL;
    *result_body_len = 0;

    switch (method_id) {
    case STRINGS_LOAD: {
        HOST_LOG("RnStrings.load");
        /*
         * The core asks us to load a string table. In a real Android app,
         * this loads from resources. For PoC we return an empty table
         * and let the core use its built-in fallbacks (English).
         */
        *result_json = json_result("{\"ok\":true,\"locale\":\"%s\"}", s_locale);
        return 0;
    }
    case STRINGS_ASSETS: {
        HOST_LOG("RnStrings.assets");
        *result_json = json_result("{\"locales\":[\"en\"],\"default\":\"en\"}");
        return 0;
    }
    case STRINGS_SET_LOCALE: {
        char *locale = json_get_string(args_json, "locale");
        HOST_LOG("RnStrings.setLocale %s", locale ? locale : "(null)");
        if (locale) {
            strncpy(s_locale, locale, sizeof(s_locale) - 1);
            free(locale);
        }
        *result_json = json_result("{\"ok\":true}");
        return 0;
    }
    case STRINGS_COMPOSE: {
        /*
         * String formatting. The core sends a template key and arguments.
         * For PoC, return the key as-is (the core has fallback strings
         * compiled in).
         */
        char *key = json_get_string(args_json, "key");
        HOST_LOG("RnStrings.compose key=%s", key ? key : "(null)");
        if (key) {
            *result_json = json_result("{\"text\":\"%s\"}", key);
            free(key);
        } else {
            *result_json = json_result("{\"text\":\"\"}");
        }
        return 0;
    }
    case STRINGS_PLAN: {
        HOST_LOG("RnStrings.plan (no-op)");
        *result_json = json_result("{\"ok\":true}");
        return 0;
    }
    case STRINGS_PACK_LOCALE: {
        HOST_LOG("RnStrings.packLocale (no-op)");
        *result_json = json_result("{\"ok\":true,\"locale\":\"%s\"}", s_locale);
        return 0;
    }
    default:
        *result_json = json_result(
            "{\"error\":\"unknown_method\",\"module\":1403,\"method\":%d}",
            method_id);
        return -1;
    }
}
