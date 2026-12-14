#include "msvc_compat.h"
/*
 * Host module: AppState (9)
 * App lifecycle and preferences using binary wire protocol.
 */
#include "bridge.h"
#include "bridge_modules.h"
#include "host_events.h"
#include "wire.h"
#ifdef _WIN32
#include "../renderer/azimuth.h"
#endif

#include <stdlib.h>
#include <string.h>

/* setBackHandler(enabled): the guest wants the back button even when no
   navigator can go back. */
static volatile int s_back_handler;

/* @appearance {dark}: whether the phone's own theme is dark.  The guest
   follows it when its "sync with device" appearance is chosen.  (Leyline
   mh/d3.java; the field is 583 in the event's own numbering.) */
void host_send_appearance(int dark)
{
    WireWriter w;
    uint8_t *args;
    size_t args_len;
    ww_init(&w);
    ww_object(&w, 1);
    ww_u16(&w, 583);
    ww_bool(&w, dark ? 1 : 0);
    args = ww_take(&w, &args_len);
    if (args) {
        host_send_event(303, args, args_len, NULL, 0);
        free(args);
    }
    fprintf(stderr, "[appstate] the phone's theme is %s\n", dark ? "dark" : "light");
}

/* @app {state, onScreen}: whether the app is in front.  The guest holds
   back what only makes sense while somebody is looking -- marking a channel
   read when its end is reached, for one -- until it has been told "active".
   (Leyline mh/j0.java; MainActivity sends "background" from onPause.) */
void host_send_app_state(int active)
{
    WireWriter w;
    uint8_t *args;
    size_t args_len;
    ww_init(&w);
    ww_object(&w, 2);
    ww_u16(&w, 548);
    ww_string_c(&w, active ? "active" : "background");
    ww_u16(&w, 5858);
    ww_bool(&w, active ? 1 : 0);
    args = ww_take(&w, &args_len);
    if (args) {
        host_send_event(299, args, args_len, NULL, 0);
        free(args);
    }
    fprintf(stderr, "[appstate] the app is %s\n", active ? "active" : "in the background");
}

int host_appstate_back_handler(void)
{
    return s_back_handler;
}

static jobject appstate_handler(JNIEnv *env, const FrameHdr *hdr, void *ctx)
{
    (void)env;
    (void)ctx;

    switch (hdr->method) {
    case 84: { /* setTheme: the theme the guest has settled on */
        WireArena arena;
        Wv decoded;
        wire_arena_init(&arena, 1024);
        if (wire_decode_value(hdr->args, hdr->args_len, &arena, &decoded) == 0) {
            const Wv *dark = wv_obj_get(&decoded, 583);
            if (dark && dark->tag == WV_BOOL) {
                fprintf(stderr, "[appstate] the guest's theme is %s\n", dark->v.boolean ? "dark" : "light");
#ifdef _WIN32
                azimuth_set_theme(dark->v.boolean ? 1 : 0);
#endif
            }
        }
        wire_arena_free(&arena);
        return NULL;
    }
    case 78: /* exit */
    case 79: /* hide */
    case 80: /* restart */
        return NULL;
    case 81: { /* setBackHandler */
        WireArena arena;
        Wv decoded;
        wire_arena_init(&arena, 256);
        if (wire_decode_value(hdr->args, hdr->args_len, &arena, &decoded) == 0) {
            /* the field is numbered 607 in the call's own schema (Leyline
               modules/c.java), not "enabled" among the view props */
            const Wv *en = wv_obj_get(&decoded, 607);
            if (en && en->tag == WV_BOOL)
                s_back_handler = en->v.boolean ? 1 : 0;
        }
        wire_arena_free(&arena);
        return NULL;
    }
    case 82: /* setHomeIndicator */
    case 83: /* setReduceMotion */
        return NULL;
    default:
        return NULL;
    }
}

void host_appstate_register(void)
{
    bridge_register_module(9, appstate_handler, NULL);
}
