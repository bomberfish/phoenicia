/*
 * Host module: DeviceInfo (24)
 * Reports device constants spoofed as Android to Discord servers.
 */
#include "host_common.h"
#include "host_registry.h"
#include <stdarg.h>

/* Method IDs */
#define DEVINFO_CONSTANTS     114
#define DEVINFO_SET_TEXT_ZOOM 1699

static int s_text_zoom = 100;

int host_deviceinfo_handler(int method_id, const char *args_json,
                            const uint8_t *body, size_t body_len,
                            char **result_json, uint8_t **result_body,
                            size_t *result_body_len)
{
    *result_body = NULL;
    *result_body_len = 0;

    switch (method_id) {
    case DEVINFO_CONSTANTS: {
        HOST_LOG("DeviceInfo.constants");
        *result_json = json_result(
            "{"
            "\"os\":\"android\","
            "\"osVersion\":\"5.0\","
            "\"device\":\"Lumia 1020\","
            "\"model\":\"Nokia Lumia 1020\","
            "\"manufacturer\":\"Nokia\","
            "\"brand\":\"Nokia\","
            "\"sdkInt\":21,"
            "\"densityDpi\":332,"
            "\"widthPixels\":768,"
            "\"heightPixels\":1280,"
            "\"locale\":\"en_US\","
            "\"timezone\":\"America/New_York\","
            "\"appVersion\":\"356207\","
            "\"appVersionName\":\"256.5\","
            "\"buildNumber\":\"356207\","
            "\"codePushVersion\":null,"
            "\"isEmulator\":false,"
            "\"isTablet\":false,"
            "\"hasFoldSeam\":false,"
            "\"systemName\":\"Android\","
            "\"fingerprint\":\"Nokia/Lumia1020/lumia1020:5.0/LRX21M/356207:user/release-keys\","
            "\"supportedAbis\":[\"armeabi-v7a\",\"armeabi\"],"
            "\"textZoom\":%d"
            "}", s_text_zoom);
        return 0;
    }
    case DEVINFO_SET_TEXT_ZOOM: {
        s_text_zoom = json_get_int(args_json, "zoom", 100);
        HOST_LOG("DeviceInfo.setTextZoom %d", s_text_zoom);
        *result_json = json_result("{\"ok\":true}");
        return 0;
    }
    default:
        *result_json = json_result(
            "{\"error\":\"unknown_method\",\"module\":24,\"method\":%d}",
            method_id);
        return -1;
    }
}
