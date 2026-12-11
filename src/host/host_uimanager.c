#include "msvc_compat.h"
/*
 * Host module: UIManager (59)
 * Receives batched UI update events using binary wire protocol.
 * For now just acknowledges; the renderer hooks into bridge_set_apply_sink.
 */
#include "bridge.h"
#include "bridge_modules.h"
#include "host_events.h"
#include "wire.h"

#include <stdlib.h>

static jobject uimanager_handler(JNIEnv *env, const FrameHdr *hdr, void *ctx)
{
    (void)env;
    (void)ctx;

    switch (hdr->method) {
    case 238: { /* batchEvents */
        WireWriter ew;
        uint8_t *eargs;
        size_t eargs_len;
        ww_init(&ew);
        ww_object(&ew, 1);
        ww_u16(&ew, 0);
        ww_bool(&ew, 1);
        eargs = ww_take(&ew, &eargs_len);
        host_send_event(308, eargs, eargs_len, NULL, 0);
        free(eargs);
        return NULL;
    }
    case 1428: /* warmUp — no-op */
        return NULL;
    default:
        return NULL;
    }
}

void host_uimanager_register(void)
{
    bridge_register_module(59, uimanager_handler, NULL);
}
