/*
 * host_events.h — Host-to-guest event delivery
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

void host_send_event(uint16_t event_id,
                     const uint8_t *args, size_t args_len,
                     const uint8_t *body, size_t body_len);

#ifdef __cplusplus
}
#endif

#endif /* HOST_EVENTS_H */
