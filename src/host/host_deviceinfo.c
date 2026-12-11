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
    uint8_t *reply;
    size_t reply_len;
    size_t i;

    ww_init(&w);

    /* Object with 7 fields: platform, variant, capabilities, viewport x4 */
    ww_object(&w, 7);

    /* key 640: platform */
    ww_u16(&w, 640);
    ww_string_c(&w, "windows");

    /* key 641: variant */
    ww_u16(&w, 641);
    ww_string_c(&w, "native");

    /* key 565: capabilities array */
    ww_u16(&w, 565);
    ww_u8(&w, 7); /* tag 7 = array */
    ww_i32(&w, (int32_t)NUM_CAPS);
    for (i = 0; i < NUM_CAPS; i++)
        ww_string_c(&w, g_capabilities[i]);

    /* key 649: smallestScreenWidth */
    ww_u16(&w, 649);
    ww_f64(&w, SCREEN_W < SCREEN_H ? SCREEN_W : SCREEN_H);

    /* key 671: density */
    ww_u16(&w, 671);
    ww_f64(&w, DENSITY);

    /* key 674: screenWidth */
    ww_u16(&w, 674);
    ww_f64(&w, SCREEN_W);

    /* key 675: screenHeight */
    ww_u16(&w, 675);
    ww_f64(&w, SCREEN_H);

    args = ww_take(&w, &args_len);

    /* Build kind-2 reply frame */
    wire_build_reply(&reply, &reply_len,
                     hdr->module, hdr->method, hdr->req,
                     args, args_len, NULL, 0);
    free(args);

    if (!reply) return NULL;

    /* Wrap in a JNI byte array */
    {
        jbyteArray ba = (*env)->NewByteArray(env, (jsize)reply_len);
        if (ba)
            (*env)->SetByteArrayRegion(env, ba, 0, (jsize)reply_len,
                                       (const jbyte *)reply);
        free(reply);
        return (jobject)ba;
    }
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
