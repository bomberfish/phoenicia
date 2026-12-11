#include "msvc_compat.h"
/*
 * Host module: Orientation (44)
 * Method 170: constants → { supported: false }
 * Lumia 1020 is portrait-locked for now.
 */
#include "bridge.h"
#include "bridge_modules.h"
#include "wire.h"

#include <stdlib.h>

static jobject orientation_handler(JNIEnv *env, const FrameHdr *hdr, void *ctx)
{
    WireWriter w;
    uint8_t *args;
    size_t args_len;
    (void)ctx;

    if (hdr->method != 170)
        return NULL;

    ww_init(&w);
    ww_object(&w, 1);
    ww_u16(&w, 478); /* supported */
    ww_u8(&w, 1);    /* false */
    args = ww_take(&w, &args_len);
    {
        jobject result = bridge_make_reply(env, hdr, args, args_len, NULL, 0);
        free(args);
        return result;
    }
}

void host_orientation_register(void)
{
    bridge_register_module(44, orientation_handler, NULL);
}
