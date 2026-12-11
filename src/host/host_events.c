/*
 * host_events.c — Host-to-guest event delivery
 *
 * Builds wire event frames and dispatches them to the guest runtime.
 * This bridges the gap between host modules (which call host_send_event)
 * and the guest runtime (which accepts binary frames via nativeDispatch).
 */
#include "wire.h"
#include "guest_runtime.h"

#include <stdlib.h>

static GuestRuntime *g_runtime = NULL;

void host_events_set_runtime(GuestRuntime *rt)
{
    g_runtime = rt;
}

void host_send_event(uint16_t event_id,
                     const uint8_t *args, size_t args_len,
                     const uint8_t *body, size_t body_len)
{
    uint8_t *frame;
    size_t frame_len;

    if (!g_runtime)
        return;

    wire_build_event(&frame, &frame_len, event_id,
                     args, args_len, body, body_len);
    if (!frame)
        return;

    guest_runtime_dispatch(g_runtime, frame, frame_len);
    free(frame);
}
