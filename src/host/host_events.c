#include "msvc_compat.h"
/*
 * host_events.c — Host-to-guest event delivery (thread-safe)
 *
 * Builds wire event frames and queues them for delivery on the main thread.
 * Worker threads (curl, websocket) call host_send_event() which enqueues;
 * the main tick loop calls host_events_drain() which delivers to the guest.
 *
 * This ensures the guest runtime is only called from the main thread,
 * matching the phoenix-qt contract: "decode on workers, mutate only on
 * main/GUI thread."
 */
#include "wire.h"
#include "guest_runtime.h"
#include "host_events.h"
#include "guest_check.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

extern void host_log(const char *msg);

#ifdef _WIN32
#include <windows.h>
static CRITICAL_SECTION g_eq_cs;
static int g_eq_cs_init = 0;
#define EQ_LOCK()   do { if (!g_eq_cs_init) { InitializeCriticalSectionEx(&g_eq_cs, 0, 0); g_eq_cs_init = 1; } EnterCriticalSection(&g_eq_cs); } while(0)
#define EQ_UNLOCK() LeaveCriticalSection(&g_eq_cs)
#else
#include <pthread.h>
static pthread_mutex_t g_eq_mu = PTHREAD_MUTEX_INITIALIZER;
#define EQ_LOCK()   pthread_mutex_lock(&g_eq_mu)
#define EQ_UNLOCK() pthread_mutex_unlock(&g_eq_mu)
#endif

static GuestRuntime *g_runtime = NULL;

/* ---- Event queue (singly-linked list) ---- */

typedef struct QueuedEvent {
    struct QueuedEvent *next;
    uint8_t *frame;
    size_t   frame_len;
} QueuedEvent;

static QueuedEvent *g_eq_head = NULL;
static QueuedEvent *g_eq_tail = NULL;

void host_events_set_runtime(GuestRuntime *rt)
{
    g_runtime = rt;
}

/*
 * host_send_event — called from ANY thread (worker or main).
 *
 * Builds the wire event frame and enqueues it for delivery.
 * The actual dispatch to the guest happens in host_events_drain(),
 * which must be called from the main thread only.
 */
void host_send_event(uint16_t event_id,
                     const uint8_t *args, size_t args_len,
                     const uint8_t *body, size_t body_len)
{
    QueuedEvent *ev;
    uint8_t *frame;
    size_t frame_len;

    if (!g_runtime)
        return;
    /* an event this build of Discord doesn't declare: its number may mean
       nothing to it, or something else (guest_check.c) */
    if (!guest_knows_id(event_id)) {
        static uint8_t s_told[65536 / 8];
        if (!(s_told[event_id >> 3] & (1u << (event_id & 7)))) {
            char lb[96];
            s_told[event_id >> 3] |= (uint8_t)(1u << (event_id & 7));
            snprintf(lb, sizeof(lb), "[events] event %u is not in this build of Discord: not sent",
                     (unsigned)event_id);
            host_log(lb);
        }
        return;
    }

    wire_build_event(&frame, &frame_len, event_id,
                     args, args_len, body, body_len);
    if (!frame)
        return;

    ev = (QueuedEvent *)malloc(sizeof(QueuedEvent));
    if (!ev) {
        free(frame);
        return;
    }
    ev->frame = frame;
    ev->frame_len = frame_len;
    ev->next = NULL;

    EQ_LOCK();
    if (g_eq_tail) {
        g_eq_tail->next = ev;
        g_eq_tail = ev;
    } else {
        g_eq_head = g_eq_tail = ev;
    }
    EQ_UNLOCK();
}

/*
 * host_enqueue_frame — enqueue a pre-built frame for delivery.
 *
 * The frame bytes are copied. Thread-safe.
 * Used by host_input_events for view-event frames that use
 * a different wire format (kind=1) than host dispatch events (kind=3).
 */
void host_enqueue_frame(const uint8_t *frame, size_t frame_len)
{
    QueuedEvent *ev;
    uint8_t *copy;

    if (!g_runtime || !frame || !frame_len)
        return;

    copy = (uint8_t *)malloc(frame_len);
    if (!copy)
        return;
    memcpy(copy, frame, frame_len);

    ev = (QueuedEvent *)malloc(sizeof(QueuedEvent));
    if (!ev) {
        free(copy);
        return;
    }
    ev->frame = copy;
    ev->frame_len = frame_len;
    ev->next = NULL;

    EQ_LOCK();
    if (g_eq_tail) {
        g_eq_tail->next = ev;
        g_eq_tail = ev;
    } else {
        g_eq_head = g_eq_tail = ev;
    }
    EQ_UNLOCK();
}

/*
 * host_events_drain — called from the MAIN THREAD only.
 *
 * Atomically detaches the entire queue, then delivers each event
 * to the guest runtime. This is O(n) in the number of queued events
 * but the lock is held only for the pointer swap.
 */
void host_events_drain(void)
{
    QueuedEvent *batch;
    QueuedEvent *ev;
    QueuedEvent *next;

    if (!g_runtime)
        return;

    /* Detach the queue under lock */
    EQ_LOCK();
    batch = g_eq_head;
    g_eq_head = NULL;
    g_eq_tail = NULL;
    EQ_UNLOCK();

    /* Deliver outside the lock (main thread only) */
    for (ev = batch; ev; ev = next) {
        next = ev->next;
        guest_runtime_dispatch(g_runtime, ev->frame, ev->frame_len);
        free(ev->frame);
        free(ev);
    }
}
