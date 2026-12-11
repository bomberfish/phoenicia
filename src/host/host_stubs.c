/*
 * Stub handler for all unimplemented host modules.
 * Logs the call and returns a standard not_implemented error.
 * Covers: Voice(61), Push(47), PlayIntegrity(1439), AppAttest(5),
 * GooglePlayBilling(30), StoreKit(53), MediaTranscoder(42),
 * MediaPicker(41), and all other unregistered modules.
 */
#include "host_common.h"
#include "host_registry.h"
#include <stdarg.h>

/* Some stubs need to return specific shapes to avoid core crashes */

static int stub_voice(int method_id, char **result_json)
{
    switch (method_id) {
    case 246: /* capabilities */
        *result_json = json_result(
            "{\"supported\":false,\"canSpeak\":false,"
            "\"canListen\":false,\"canVideo\":false,"
            "\"canScreenShare\":false}");
        return 0;
    case 255: /* permissionState */
        *result_json = json_result("{\"state\":\"denied\"}");
        return 0;
    case 250: /* engine */
        *result_json = json_result("{\"engine\":\"none\"}");
        return 0;
    default:
        return -1;
    }
}

static int stub_push(int method_id, char **result_json)
{
    switch (method_id) {
    case 194: /* permission */
        *result_json = json_result("{\"status\":\"denied\"}");
        return 0;
    case 196: /* requestToken */
        *result_json = json_result("{\"token\":null,\"error\":\"unsupported\"}");
        return 0;
    case 189: /* channels */
        *result_json = json_result("{\"channels\":[]}");
        return 0;
    case 188: /* channelStates */
        *result_json = json_result("{\"states\":{}}");
        return 0;
    case 187: /* channelImportances */
        *result_json = json_result("{\"importances\":{}}");
        return 0;
    default:
        return -1;
    }
}

static int stub_attestation(int method_id, char **result_json)
{
    /* AppAttest(5) and PlayIntegrity(1439) — report unsupported */
    switch (method_id) {
    case 71:   /* AppAttest.isSupported */
        *result_json = json_result("{\"supported\":false}");
        return 0;
    case 1440: /* PlayIntegrity.prepare */
        *result_json = json_result("{\"ok\":false,\"error\":\"unsupported\"}");
        return 0;
    case 1441: /* PlayIntegrity.request */
        *result_json = json_result("{\"error\":\"unsupported\"}");
        return 0;
    default:
        return -1;
    }
}

static int stub_billing(int method_id, char **result_json)
{
    /* GooglePlayBilling(30) and StoreKit(53) */
    switch (method_id) {
    case 131: /* open */
        *result_json = json_result("{\"ok\":false,\"error\":\"unsupported\"}");
        return 0;
    case 132: /* products */
    case 223:
        *result_json = json_result("{\"products\":[]}");
        return 0;
    case 130: /* loadPurchases */
    case 225:
        *result_json = json_result("{\"purchases\":[]}");
        return 0;
    case 218: /* canMakePayments */
        *result_json = json_result("{\"canMakePayments\":false}");
        return 0;
    default:
        return -1;
    }
}

static int stub_tracking(int method_id, char **result_json)
{
    switch (method_id) {
    case 237: /* status */
        *result_json = json_result("{\"status\":\"denied\"}");
        return 0;
    case 236: /* request */
        *result_json = json_result("{\"status\":\"denied\"}");
        return 0;
    default:
        return -1;
    }
}

static int stub_orientation(int method_id, char **result_json)
{
    switch (method_id) {
    case 170: /* info */
        *result_json = json_result("{\"orientation\":\"portrait\",\"locked\":false}");
        return 0;
    default:
        return -1;
    }
}

static int stub_perf(int method_id, char **result_json)
{
    switch (method_id) {
    case 177: /* lastExit */
        *result_json = json_result("{\"reason\":\"normal\"}");
        return 0;
    case 176: /* drainFrames */
        *result_json = json_result("{\"frames\":[]}");
        return 0;
    case 180: /* measureCaches */
        *result_json = json_result("{\"caches\":{}}");
        return 0;
    case 181: /* processStats */
        *result_json = json_result("{\"memory\":0,\"cpu\":0}");
        return 0;
    default:
        return -1;
    }
}

static int stub_clipboard(int method_id, char **result_json)
{
    switch (method_id) {
    case 104: /* getString */
        *result_json = json_result("{\"string\":null}");
        return 0;
    case 105: /* setItem */
    case 106: /* setString */
        *result_json = json_result("{\"ok\":true}");
        return 0;
    default:
        return -1;
    }
}

static int stub_keyboard(int method_id, char **result_json)
{
    switch (method_id) {
    case 147: /* dismiss */
        *result_json = json_result("{\"ok\":true}");
        return 0;
    default:
        return -1;
    }
}

static int stub_crash_reports(int method_id, char **result_json)
{
    switch (method_id) {
    case 111: /* setConsent */
    case 110: /* noteFeature */
    case 109: /* keepLogs */
        *result_json = json_result("{\"ok\":true}");
        return 0;
    default:
        return -1;
    }
}

static int stub_crash_reporter(int method_id, char **result_json)
{
    switch (method_id) {
    case 1282: /* launch */
    case 1283: /* report */
    case 1284: /* reportTrap */
    case 1285: /* setNonFatalTarget */
    case 1286: /* noteFeature */
    case 1681: /* setUser */
        *result_json = json_result("{\"ok\":true}");
        return 0;
    case 1287: /* outbox */
        *result_json = json_result("{\"reports\":[]}");
        return 0;
    default:
        return -1;
    }
}

static int stub_updates(int method_id, char **result_json)
{
    switch (method_id) {
    case 244: /* status */
        *result_json = json_result("{\"status\":\"upToDate\",\"version\":\"356207\"}");
        return 0;
    case 240: /* branches */
        *result_json = json_result("{\"branches\":[]}");
        return 0;
    case 241: /* developerMode */
        *result_json = json_result("{\"enabled\":false}");
        return 0;
    case 461: /* check */
        *result_json = json_result("{\"available\":false}");
        return 0;
    default:
        return -1;
    }
}

static int stub_host_rules(int method_id, char **result_json)
{
    switch (method_id) {
    case 1184: /* classify */
        *result_json = json_result("{\"class\":\"default\"}");
        return 0;
    case 1190: /* offeredRoutes */
        *result_json = json_result("{\"routes\":[]}");
        return 0;
    case 1194: /* imageBudgets */
        *result_json = json_result(
            "{\"maxConcurrent\":4,\"maxBytes\":67108864}");
        return 0;
    case 1195: /* cachePolicy */
        *result_json = json_result("{\"maxAge\":86400}");
        return 0;
    case 1196: /* imageVariants */
        *result_json = json_result("{\"formats\":[\"webp\",\"png\",\"jpg\"]}");
        return 0;
    default:
        return -1;
    }
}

static int stub_data(int method_id, char **result_json)
{
    switch (method_id) {
    case 112: /* read */
        *result_json = json_result("{\"data\":null}");
        return 0;
    default:
        return -1;
    }
}

static int stub_diagnostics(int method_id, char **result_json)
{
    switch (method_id) {
    case 123: /* snapshot */
        *result_json = json_result(
            "{\"memory\":0,\"images\":0,\"views\":0}");
        return 0;
    default:
        *result_json = json_result("{\"ok\":true}");
        return 0;
    }
}

static int stub_image_loads(int method_id, char **result_json)
{
    switch (method_id) {
    case 467: /* load */
    case 138: /* schedule */
    case 415: /* fetch */
        *result_json = json_result("{\"ok\":true,\"loading\":true}");
        return 0;
    case 468: /* cancel */
    case 1435: /* evict */
        *result_json = json_result("{\"ok\":true}");
        return 0;
    default:
        return -1;
    }
}

static int stub_text_metrics(int method_id, char **result_json)
{
    switch (method_id) {
    case 466: /* textWidth */
        *result_json = json_result("{\"width\":0}");
        return 0;
    case 233: /* emojiNickNudge */
        *result_json = json_result("{\"nudge\":0}");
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
    int module_id;
    int handled = 0;

    (void)args_json;
    (void)body;
    (void)body_len;
    *result_body = NULL;
    *result_body_len = 0;

    /*
     * The stub handler doesn't get the module_id directly (it's called
     * as a fallback from the registry). We rely on method_id ranges
     * being unique across modules (they are in Phoenix — each method
     * has a globally unique ID).
     */

    /* Voice module methods: 245-282, 1472-1493, 2108, 2196, 2920, 2949, 3090, 3310 */
    if ((method_id >= 245 && method_id <= 282) ||
        (method_id >= 1472 && method_id <= 1493) ||
        method_id == 2108 || method_id == 2196 ||
        method_id == 2920 || method_id == 2949 ||
        method_id == 3090 || method_id == 3310) {
        handled = (stub_voice(method_id, result_json) == 0);
    }

    /* Push: 182-200, 1419, 1437, 1988, 2794 */
    if (!handled && ((method_id >= 182 && method_id <= 200) ||
        method_id == 1419 || method_id == 1437 ||
        method_id == 1988 || method_id == 2794)) {
        handled = (stub_push(method_id, result_json) == 0);
    }

    /* Attestation: AppAttest(71,451,452) PlayIntegrity(1440,1441) */
    if (!handled && (method_id == 71 || method_id == 451 || method_id == 452 ||
        method_id == 1440 || method_id == 1441)) {
        handled = (stub_attestation(method_id, result_json) == 0);
    }

    /* Billing: 129-134, 456, 218-227 */
    if (!handled && ((method_id >= 129 && method_id <= 134) ||
        method_id == 456 || (method_id >= 218 && method_id <= 227))) {
        handled = (stub_billing(method_id, result_json) == 0);
    }

    /* Tracking: 236-237 */
    if (!handled && (method_id == 236 || method_id == 237)) {
        handled = (stub_tracking(method_id, result_json) == 0);
    }

    /* Orientation: 170-171 */
    if (!handled && (method_id == 170 || method_id == 171)) {
        handled = (stub_orientation(method_id, result_json) == 0);
    }

    /* Perf: 175-181, 1762, 1979, 2175 */
    if (!handled && ((method_id >= 175 && method_id <= 181) ||
        method_id == 1762 || method_id == 1979 || method_id == 2175)) {
        handled = (stub_perf(method_id, result_json) == 0);
    }

    /* Clipboard: 104-106 */
    if (!handled && (method_id >= 104 && method_id <= 106)) {
        handled = (stub_clipboard(method_id, result_json) == 0);
    }

    /* Keyboard: 147 */
    if (!handled && method_id == 147) {
        handled = (stub_keyboard(method_id, result_json) == 0);
    }

    /* CrashReports: 109-111, 1686, 3026, 3229 */
    if (!handled && ((method_id >= 109 && method_id <= 111) ||
        method_id == 1686 || method_id == 3026 || method_id == 3229)) {
        handled = (stub_crash_reports(method_id, result_json) == 0);
    }

    /* CrashReporter: 1281-1291, 1681, 3202, 3343, 3517 */
    if (!handled && ((method_id >= 1281 && method_id <= 1291) ||
        method_id == 1681 || method_id == 3202 ||
        method_id == 3343 || method_id == 3517)) {
        handled = (stub_crash_reporter(method_id, result_json) == 0);
    }

    /* Updates/Ota: 239-244, 461, 1469, 3257, 1323-1344, 1466, ... */
    if (!handled && ((method_id >= 239 && method_id <= 244) ||
        method_id == 461 || method_id == 1469 || method_id == 3257)) {
        handled = (stub_updates(method_id, result_json) == 0);
    }

    /* HostRules: 1184-1202, 1453-1454, ... */
    if (!handled && ((method_id >= 1184 && method_id <= 1202) ||
        method_id == 1453 || method_id == 1454)) {
        handled = (stub_host_rules(method_id, result_json) == 0);
    }

    /* Data: 112, 462 */
    if (!handled && (method_id == 112 || method_id == 462)) {
        handled = (stub_data(method_id, result_json) == 0);
    }

    /* Diagnostics: 117-123 */
    if (!handled && (method_id >= 117 && method_id <= 123)) {
        handled = (stub_diagnostics(method_id, result_json) == 0);
    }

    /* ImageLoads: 137-138, 415-416, 467-468, 1435, 1876, 3337 */
    if (!handled && ((method_id >= 137 && method_id <= 138) ||
        (method_id >= 415 && method_id <= 416) ||
        (method_id >= 467 && method_id <= 468) ||
        method_id == 1435 || method_id == 1876 || method_id == 3337)) {
        handled = (stub_image_loads(method_id, result_json) == 0);
    }

    /* TextMetrics: 233, 466 */
    if (!handled && (method_id == 233 || method_id == 466)) {
        handled = (stub_text_metrics(method_id, result_json) == 0);
    }

    if (!handled) {
        HOST_LOG("STUB: unhandled method %d", method_id);
        *result_json = json_result(
            "{\"error\":\"not_implemented\",\"method\":%d}",
            method_id);
    }

    return 0;
}
