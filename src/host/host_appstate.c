#include "msvc_compat.h"
/*
 * Host module: AppState (9)
 * App lifecycle and preferences using binary wire protocol.
 */
#include "bridge.h"
#include "bridge_modules.h"
#include "host_events.h"
#include "wire.h"

#include <stdlib.h>
#include <string.h>

static jobject appstate_handler(JNIEnv *env, const FrameHdr *hdr, void *ctx)
{
    (void)env;
    (void)ctx;

    switch (hdr->method) {
    case 84: { /* setTheme */
        WireWriter ew;
        uint8_t *eargs;
        size_t eargs_len;
        ww_init(&ew);
        ww_object(&ew, 2);
        ww_u16(&ew, 509); /* theme */
        ww_string_c(&ew, "dark");
        ww_u16(&ew, 0);
        ww_string_c(&ew, "dark"); /* colorScheme */
        eargs = ww_take(&ew, &eargs_len);
        host_send_event(303, eargs, eargs_len, NULL, 0);
        free(eargs);
        return NULL;
    }
    case 78: /* exit */
    case 79: /* hide */
    case 80: /* restart */
    case 81: /* setBackHandler */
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
