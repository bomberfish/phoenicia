#include "msvc_compat.h"
/*
 * Host module: RnStrings (1403)
 * String resource loading and formatting using binary wire protocol.
 * Mostly no-ops — the guest handles its own string formatting.
 */
#include "bridge.h"
#include "bridge_modules.h"
#include "wire.h"

#include <stdlib.h>

static jobject strings_handler(JNIEnv *env, const FrameHdr *hdr, void *ctx)
{
    (void)ctx;

    switch (hdr->method) {
    case 1404: /* load */
    case 1406: /* setLocale */
    case 1864: /* plan */
    case 2183: /* packLocale */
        return NULL;

    case 1405: { /* assets — return empty array */
        WireWriter w;
        uint8_t *args;
        size_t args_len;
        jobject result;
        ww_init(&w);
        ww_object(&w, 1);
        ww_u16(&w, 0);
        ww_u8(&w, 7); /* array tag */
        ww_i32(&w, 0);
        args = ww_take(&w, &args_len);
        result = bridge_make_reply(env, hdr, args, args_len, NULL, 0);
        free(args);
        return result;
    }

    case 1407: { /* compose — echo key back as text */
        WireArena arena;
        Wv decoded;
        const char *text = "";
        int32_t text_len = 0;
        WireWriter w;
        uint8_t *args;
        size_t args_len;
        jobject result;

        wire_arena_init(&arena, 4096);
        if (wire_decode_value(hdr->args, hdr->args_len, &arena, &decoded) == 0 &&
            decoded.tag == WV_OBJ && decoded.v.obj.n > 0 &&
            decoded.v.obj.vals[0].tag == WV_STR) {
            text = (const char *)decoded.v.obj.vals[0].v.str.data;
            text_len = decoded.v.obj.vals[0].v.str.len;
        }

        ww_init(&w);
        ww_object(&w, 1);
        ww_u16(&w, 0);
        ww_string(&w, text, (size_t)text_len);
        args = ww_take(&w, &args_len);
        result = bridge_make_reply(env, hdr, args, args_len, NULL, 0);
        free(args);
        wire_arena_free(&arena);
        return result;
    }

    default:
        return NULL;
    }
}

void host_strings_register(void)
{
    bridge_register_module(1403, strings_handler, NULL);
}
