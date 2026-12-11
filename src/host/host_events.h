/*
 * host_events.h — Host-to-guest event delivery (thread-safe)
 *
 * host_send_event() is safe to call from any thread — it enqueues events.
 * host_events_drain() must be called from the main thread to deliver them.
 */
#ifndef HOST_EVENTS_H
#define HOST_EVENTS_H

#include <stdint.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

struct GuestRuntime;

void host_events_set_runtime(struct GuestRuntime *rt);

/* Enqueue an event for delivery. Thread-safe — may be called from workers. */
void host_send_event(uint16_t event_id,
                     const uint8_t *args, size_t args_len,
                     const uint8_t *body, size_t body_len);

/* Enqueue a pre-built frame for delivery. Thread-safe. The frame is copied.
 * Used by host_input_events for view-event frames (kind=1) which bypass
 * the kind=3 wire_build_event wrapper. */
void host_enqueue_frame(const uint8_t *frame, size_t frame_len);

/* Deliver all queued events to the guest. MAIN THREAD ONLY. */
void host_events_drain(void);

#ifdef __cplusplus
}
#endif

#endif /* HOST_EVENTS_H */
