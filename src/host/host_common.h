#ifndef HOST_COMMON_H
#define HOST_COMMON_H

#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <stdio.h>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#endif

/* Module handler function type.
 * Returns 0 on success, nonzero on error.
 * result_json is malloc'd by the handler, caller frees.
 * result_body/result_body_len are optional binary payload. */
typedef int (*host_module_handler_t)(
    int method_id,
    const char *args_json,
    const uint8_t *body,
    size_t body_len,
    char **result_json,
    uint8_t **result_body,
    size_t *result_body_len
);

/* Event dispatch callback — host modules fire events back to the Rust core.
 * event_id is from the @event table (e.g. @http=321, @ws=378, @timer=368).
 * Implemented by the bridge layer. */
typedef void (*host_event_callback_t)(
    int event_id,
    const char *payload_json,
    const uint8_t *body,
    size_t body_len
);

extern host_event_callback_t g_event_callback;

static inline void host_fire_event(int event_id, const char *json,
                                   const uint8_t *body, size_t body_len)
{
    if (g_event_callback)
        g_event_callback(event_id, json, body, body_len);
}

/* ---- Minimal JSON helpers (flat objects only) ---- */

/* Extract a string value for a given key from a flat JSON object.
 * Returns malloc'd string or NULL. Only handles simple cases. */
static inline char *json_get_string(const char *json, const char *key)
{
    char pattern[256];
    const char *p, *start, *end;
    size_t len;
    char *result;

    if (!json || !key) return NULL;
    snprintf(pattern, sizeof(pattern), "\"%s\"", key);
    p = strstr(json, pattern);
    if (!p) return NULL;
    p += strlen(pattern);
    while (*p == ' ' || *p == ':' || *p == '\t') p++;
    if (*p != '"') return NULL;
    start = ++p;
    while (*p && *p != '"') {
        if (*p == '\\') p++;
        p++;
    }
    end = p;
    len = (size_t)(end - start);
    result = (char *)malloc(len + 1);
    memcpy(result, start, len);
    result[len] = '\0';
    return result;
}

/* Extract an integer value for a given key. Returns default_val if not found. */
static inline int json_get_int(const char *json, const char *key, int default_val)
{
    char pattern[256];
    const char *p;

    if (!json || !key) return default_val;
    snprintf(pattern, sizeof(pattern), "\"%s\"", key);
    p = strstr(json, pattern);
    if (!p) return default_val;
    p += strlen(pattern);
    while (*p == ' ' || *p == ':' || *p == '\t') p++;
    if (*p == '"') return default_val;
    return atoi(p);
}

/* Extract a boolean value. Returns default_val if not found. */
static inline int json_get_bool(const char *json, const char *key, int default_val)
{
    char pattern[256];
    const char *p;

    if (!json || !key) return default_val;
    snprintf(pattern, sizeof(pattern), "\"%s\"", key);
    p = strstr(json, pattern);
    if (!p) return default_val;
    p += strlen(pattern);
    while (*p == ' ' || *p == ':' || *p == '\t') p++;
    if (*p == 't') return 1;
    if (*p == 'f') return 0;
    return default_val;
}

/* Build a simple JSON result string (printf-style). Caller frees. */
static inline char *json_result(const char *fmt, ...)
{
    va_list ap;
    int len;
    char *buf;
    va_start(ap, fmt);
    len = _vscprintf(fmt, ap);
    va_end(ap);
    if (len < 0) len = 512;
    buf = (char *)malloc((size_t)len + 1);
    va_start(ap, fmt);
    vsprintf(buf, fmt, ap);
    va_end(ap);
    return buf;
}

/* Portable _vscprintf for non-MSVC (counts chars printf would write) */
#ifndef _MSC_VER
static inline int _vscprintf(const char *fmt, va_list ap)
{
    va_list ap2;
    va_copy(ap2, ap);
    int n = vsnprintf(NULL, 0, fmt, ap2);
    va_end(ap2);
    return n;
}
#endif

/* Event IDs we use (from phoenix schema) */
#define EVENT_ACCESS        294
#define EVENT_HTTP          321
#define EVENT_WS            378
#define EVENT_TIMER         368
#define EVENT_CRYPTO        315
#define EVENT_CONNECTED     312
#define EVENT_NETWORK       331
#define EVENT_APP           299
#define EVENT_APPEARANCE    303
#define EVENT_BATCH         308
#define EVENT_RESOLUTION    342

/* Module IDs */
#define MODULE_ACCESS           1
#define MODULE_ADVERTISING_ID   2
#define MODULE_AGE_SIGNALS      3
#define MODULE_ANNOUNCER        4
#define MODULE_APP_ATTEST       5
#define MODULE_APP_ICON         6
#define MODULE_APP_REVIEW       7
#define MODULE_APP_SHORTCUTS    8
#define MODULE_APP_STATE        9
#define MODULE_BACKGROUND_SYNC  10
#define MODULE_BACKGROUND_TASK  11
#define MODULE_BACKGROUND_UPLOADS 12
#define MODULE_BROWSER          13
#define MODULE_BUG_REPORTER     14
#define MODULE_BUNDLED_MUSIC    15
#define MODULE_CLIENT_SWITCH    16
#define MODULE_CLIPBOARD        17
#define MODULE_CONTACTS         18
#define MODULE_CRASH_REPORTS    19
#define MODULE_CRYPTO           20
#define MODULE_DATA             21
#define MODULE_DATABASE         22
#define MODULE_DEBUG_LOGS       23
#define MODULE_DEVICE_INFO      24
#define MODULE_DEVICE_SILENT    25
#define MODULE_DIAGNOSTICS      26
#define MODULE_DISCORD_VARIANTS 27
#define MODULE_FOLDABLE         28
#define MODULE_FRAME_TRACE      29
#define MODULE_GOOGLE_BILLING   30
#define MODULE_HAPTICS          31
#define MODULE_IMAGE_LOADS      32
#define MODULE_IMAGES           33
#define MODULE_IOS_ATTRIBUTION  34
#define MODULE_KEY_COMMANDS     35
#define MODULE_KEYBOARD         36
#define MODULE_LINKING          37
#define MODULE_LIVE_ACTIVITY    38
#define MODULE_LOTTIE           39
#define MODULE_MEDIA            40
#define MODULE_MEDIA_PICKER     41
#define MODULE_MEDIA_TRANSCODER 42
#define MODULE_NETWORKING       43
#define MODULE_ORIENTATION      44
#define MODULE_PASSKEYS         45
#define MODULE_PERF             46
#define MODULE_PUSH             47
#define MODULE_SCANNER          48
#define MODULE_SCREEN_WAKE      49
#define MODULE_SHARE            50
#define MODULE_SMS_CONSENT      51
#define MODULE_STORAGE          52
#define MODULE_STOREKIT         53
#define MODULE_SYSTEM_OVERLAY   54
#define MODULE_TELEMETRY_RING   55
#define MODULE_TEXT_METRICS     56
#define MODULE_TIMING           57
#define MODULE_TRACKING         58
#define MODULE_UI_MANAGER       59
#define MODULE_UPDATES          60
#define MODULE_VOICE            61
#define MODULE_WEB_FRAME        62
#define MODULE_WEBSOCKET        63
#define MODULE_HOST_RULES       1183
#define MODULE_ACCESS_SIGN_IN   1255
#define MODULE_CRASH_REPORTER   1281
#define MODULE_OTA              1323
#define MODULE_PUSH_CONTENT     1395
#define MODULE_RN_STRINGS       1403
#define MODULE_PLAY_INTEGRITY   1439
#define MODULE_DIGITAL_CREDS    1445
#define MODULE_ON_DEMAND_RES    1473
#define MODULE_PRODUCTION_WRITE 1738
#define MODULE_APP_TRANSACTION  2010
#define MODULE_PLAYBACK_SESSION 2402
#define MODULE_DATE_PICKER      2465
#define MODULE_COMPANION_AUTH   2745
#define MODULE_BG_SPANS         3222
#define MODULE_USER_ACTIVITY    3459

/* Debug logging */
#ifdef _DEBUG
#define HOST_LOG(fmt, ...) do { \
    char _buf[512]; \
    snprintf(_buf, sizeof(_buf), "[HOST] " fmt "\n", ##__VA_ARGS__); \
    OutputDebugStringA(_buf); \
} while(0)
#else
#define HOST_LOG(fmt, ...) ((void)0)
#endif

#endif /* HOST_COMMON_H */
