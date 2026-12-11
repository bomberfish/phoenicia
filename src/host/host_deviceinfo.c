#include "msvc_compat.h"
/*
 * Host module: DeviceInfo (24)
 * Returns device constants using binary wire protocol.
 *
 * DeviceInfo.constants (method 114):
 *   key 640: platform string ("windows")
 *   key 641: variant string ("native")
 *   key 565: capabilities array (host module names)
 *   key 649: smallestScreenWidth (f64)
 *   key 671: density (f64)
 *   key 674: screenWidth (f64)
 *   key 675: screenHeight (f64)
 */
#include "bridge.h"
#include "bridge_modules.h"
#include "wire.h"

#include <stdlib.h>
#include <string.h>

/* Lumia 1020: 768x1280 @ 332 DPI (WXGA, ~2.075 density) */
#define SCREEN_W  768.0
#define SCREEN_H  1280.0
#define DENSITY   2.075

static const char *g_capabilities[] = {
    "DeviceInfo",
    "Networking",
    "Orientation",
    "Storage",
    "Timing",
    "WebSocket",
};
#define NUM_CAPS (sizeof(g_capabilities) / sizeof(g_capabilities[0]))

static jobject handle_constants(JNIEnv *env, const FrameHdr *hdr)
{
    WireWriter w;
    uint8_t *args;
    size_t args_len;
    jobject result;
    size_t i;

    ww_init(&w);

    ww_object(&w, 7);

    ww_u16(&w, 640); /* platform */
    ww_string_c(&w, "windows");

    ww_u16(&w, 641); /* variant */
    ww_string_c(&w, "native");

    ww_u16(&w, 565); /* capabilities array */
    ww_u8(&w, 7);
    ww_i32(&w, (int32_t)NUM_CAPS);
    for (i = 0; i < NUM_CAPS; i++)
        ww_string_c(&w, g_capabilities[i]);

    ww_u16(&w, 649); /* smallestScreenWidth */
    ww_f64(&w, SCREEN_W < SCREEN_H ? SCREEN_W : SCREEN_H);

    ww_u16(&w, 671); /* density */
    ww_f64(&w, DENSITY);

    ww_u16(&w, 674); /* screenWidth */
    ww_f64(&w, SCREEN_W);

    ww_u16(&w, 675); /* screenHeight */
    ww_f64(&w, SCREEN_H);

    args = ww_take(&w, &args_len);
    result = bridge_make_reply(env, hdr, args, args_len, NULL, 0);
    free(args);
    return result;
}

static jobject deviceinfo_handler(JNIEnv *env, const FrameHdr *hdr, void *ctx)
{
    (void)ctx;

    if (hdr->method == 114)
        return handle_constants(env, hdr);

    /* setTextZoom (1699) and others: no reply needed */
    return NULL;
}

void host_deviceinfo_register(void)
{
    bridge_register_module(24, deviceinfo_handler, NULL);
}
