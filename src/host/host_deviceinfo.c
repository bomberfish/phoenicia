/*
 * Host module: DeviceInfo (24)
 * Returns device constants spoofed as an Android device.
 */
#include "host_common.h"
#include "host_registry.h"
#include <stdarg.h>

#define DEVICEINFO_CONSTANTS    114
#define DEVICEINFO_SET_ZOOM     1699

static const char *DEVICE_CONSTANTS_JSON =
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
    "\"isEmulator\":false,"
    "\"isTablet\":false,"
    "\"hasNotch\":false,"
    "\"statusBarHeight\":24,"
    "\"navigationBarHeight\":48,"
    "\"safeAreaInsets\":{\"top\":24,\"bottom\":0,\"left\":0,\"right\":0},"
    "\"fontScale\":1.0,"
    "\"screenWidth\":768,"
    "\"screenHeight\":1280"
    "}";

int host_deviceinfo_handler(int method_id, const char *args_json,
                            const uint8_t *body, size_t body_len,
                            char **result_json, uint8_t **result_body,
                            size_t *result_body_len)
{
    *result_body = NULL;
    *result_body_len = 0;

    switch (method_id) {
    case DEVICEINFO_CONSTANTS:
        HOST_LOG("DeviceInfo.constants");
        *result_json = json_result("%s", DEVICE_CONSTANTS_JSON);
        return 0;
    case DEVICEINFO_SET_ZOOM:
        HOST_LOG("DeviceInfo.setTextZoom (no-op)");
        *result_json = json_result("{\"ok\":true}");
        return 0;
    default:
        *result_json = json_result(
            "{\"error\":\"unknown_method\",\"module\":24,\"method\":%d}",
            method_id);
        return -1;
    }
}
