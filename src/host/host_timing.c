#include "msvc_compat.h"
/*
 * Host module: Timing (57) — Binary wire protocol
 *
 * Methods:
 *   234 = clearTimer {id}
 *   235 = setTimer   {id, delay ms, wake}
 *
 * When a timer runs out the guest gets the timer event, 368 {id} (Leyline
 * mh/oh.java "TimerEvent"; modules/jm.java posts it from the runnable it
 * delays).  Setting a timer that is already set replaces it.
 *
 * Until this was sent nothing the guest timed ever happened: the ack that
 * marks a channel read, for one, is queued three seconds ahead and sent by
 * a timer (libdiscord read_ack, start_ack_timer).
 *
 * One thread keeps all the timers: it sleeps until the nearest is due.
 *
 * Wire keys: id=417, delay=438
 */
#include "bridge.h"
#include "bridge_modules.h"
#include "host_events.h"
#include "wire.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define MAX_TIMERS 256
#define EV_TIMER   368

typedef struct {
    int32_t  id;
    int      active;
    uint64_t due;       /* on the clock of now_ms() */
} TimerSlot;

static TimerSlot g_timers[MAX_TIMERS];
static unsigned g_sets, g_fires;

#ifdef _WIN32
#include <windows.h>
static CRITICAL_SECTION g_timing_lock;
static volatile LONG g_lock_state;      /* 0 not made, 1 being made, 2 there */
static HANDLE g_wake;                   /* the table changed */
static int g_thread_up;

static void timing_lock(void)
{
    while (g_lock_state != 2) {
        if (InterlockedCompareExchange(&g_lock_state, 1, 0) == 0) {
            InitializeCriticalSectionEx(&g_timing_lock, 0, 0);
            g_wake = CreateEventEx(NULL, NULL, 0, EVENT_ALL_ACCESS);
            InterlockedExchange(&g_lock_state, 2);
        } else {
            Sleep(0);
        }
    }
    EnterCriticalSection(&g_timing_lock);
}
#define TIMING_LOCK()   timing_lock()
#define TIMING_UNLOCK() LeaveCriticalSection(&g_timing_lock)
static uint64_t now_ms(void) { return GetTickCount64(); }
#else
#include <pthread.h>
#include <time.h>
#include <unistd.h>
static pthread_mutex_t g_timing_lock = PTHREAD_MUTEX_INITIALIZER;
static int g_thread_up;
#define TIMING_LOCK()   pthread_mutex_lock(&g_timing_lock)
#define TIMING_UNLOCK() pthread_mutex_unlock(&g_timing_lock)
static uint64_t now_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000u + (uint64_t)(ts.tv_nsec / 1000000);
}
#endif

/* The guest is told: timer event {id}. */
static void fire(int32_t id)
{
    WireWriter w;
    uint8_t *args;
    size_t args_len;
    ww_init(&w);
    ww_object(&w, 1);
    ww_u16(&w, 417);
    ww_long_integer(&w, id);
    args = ww_take(&w, &args_len);
    if (args) {
        host_send_event(EV_TIMER, args, args_len, NULL, 0);
        free(args);
    }
    if (++g_fires <= 60 || g_fires % 1000 == 0)
        fprintf(stderr, "[timing] timer %d ran out (%u so far)\n", (int)id, g_fires);
}

/* Take the timers that are due out of the table, earliest first; how long
   until the next one after them (-1: none is set). */
static int take_due(int32_t *ids, int max, int64_t *wait_ms)
{
    uint64_t now = now_ms(), next = 0;
    int n = 0, i, any = 0;

    TIMING_LOCK();
    for (;;) {
        TimerSlot *first = NULL;
        for (i = 0; i < MAX_TIMERS; i++) {
            TimerSlot *t = &g_timers[i];
            if (!t->active || t->due > now) continue;
            if (!first || t->due < first->due || (t->due == first->due && t->id < first->id)) first = t;
        }
        if (!first || n >= max) break;
        first->active = 0;
        ids[n++] = first->id;
    }
    for (i = 0; i < MAX_TIMERS; i++) {
        TimerSlot *t = &g_timers[i];
        if (!t->active) continue;
        if (!any || t->due < next) next = t->due;
        any = 1;
    }
    TIMING_UNLOCK();
    *wait_ms = !any ? -1 : next > now ? (int64_t)(next - now) : 0;
    return n;
}

#ifdef _WIN32
static DWORD WINAPI timing_thread(LPVOID param)
{
    (void)param;
    for (;;) {
        int32_t ids[32];
        int64_t wait;
        int n = take_due(ids, 32, &wait), i;
        for (i = 0; i < n; i++) fire(ids[i]);
        if (n == 32) continue;                      /* there may be more */
        WaitForSingleObjectEx(g_wake, wait < 0 ? INFINITE : wait > 0x7FFFFFF ? 0x7FFFFFF : (DWORD)wait, FALSE);
    }
    return 0;
}

static void timing_changed(void)        /* with the lock held */
{
    if (!g_thread_up) {
        HANDLE th = CreateThread(NULL, 64 * 1024, timing_thread, NULL, 0, NULL);
        if (th) { CloseHandle(th); g_thread_up = 1; }
    }
    SetEvent(g_wake);
}
#else
static void *timing_thread(void *param)
{
    (void)param;
    for (;;) {
        int32_t ids[32];
        int64_t wait;
        int n = take_due(ids, 32, &wait), i;
        for (i = 0; i < n; i++) fire(ids[i]);
        if (n == 32) continue;
        usleep(wait < 0 || wait > 5 ? 5000 : (useconds_t)(wait * 1000));    /* the table is looked at again */
    }
    return NULL;
}

static void timing_changed(void)
{
    if (!g_thread_up) {
        pthread_t th;
        pthread_attr_t attr;
        pthread_attr_init(&attr);
        pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_DETACHED);
        if (pthread_create(&th, &attr, timing_thread, NULL) == 0) g_thread_up = 1;
        pthread_attr_destroy(&attr);
    }
}
#endif

static void clear_timer(int32_t id)
{
    int i;
    TIMING_LOCK();
    for (i = 0; i < MAX_TIMERS; i++)
        if (g_timers[i].active && g_timers[i].id == id) g_timers[i].active = 0;
    TIMING_UNLOCK();
}

static void set_timer(int32_t id, int64_t delay_ms)
{
    TimerSlot *slot = NULL;
    int i;

    if (delay_ms < 0) delay_ms = 0;
    TIMING_LOCK();
    for (i = 0; i < MAX_TIMERS; i++) {
        if (g_timers[i].active && g_timers[i].id == id) { slot = &g_timers[i]; break; }
        if (!g_timers[i].active && !slot) slot = &g_timers[i];
    }
    if (slot) {
        slot->id = id;
        slot->due = now_ms() + (uint64_t)delay_ms;
        slot->active = 1;
        timing_changed();
    }
    TIMING_UNLOCK();
    if (!slot)
        fprintf(stderr, "[timing] no room for timer %d\n", (int)id);
    else if (++g_sets <= 60 || g_sets % 1000 == 0)
        fprintf(stderr, "[timing] timer %d set for %lld ms (%u so far)\n", (int)id, (long long)delay_ms, g_sets);
}

static jobject timing_handler(JNIEnv *env, const FrameHdr *hdr, void *ctx)
{
    WireArena arena;
    Wv decoded;
    const Wv *id_val, *delay_val;
    int32_t id;
    int64_t delay;
    (void)env;
    (void)ctx;

    wire_arena_init(&arena, 4096);
    if (wire_decode_value(hdr->args, hdr->args_len, &arena, &decoded) != 0) {
        wire_arena_free(&arena);
        return NULL;
    }

    id_val = wv_obj_get(&decoded, 417);
    if (!id_val || id_val->tag != WV_I32) {
        wire_arena_free(&arena);
        return NULL;
    }
    id = id_val->v.i32;

    if (hdr->method == 234) {
        clear_timer(id);
    } else if (hdr->method == 235) {
        delay_val = wv_obj_get(&decoded, 438);
        delay = 0;
        if (delay_val) {
            if (delay_val->tag == WV_I64) delay = delay_val->v.i64;
            else if (delay_val->tag == WV_I32) delay = delay_val->v.i32;
        }
        set_timer(id, delay);
    }

    wire_arena_free(&arena);
    return NULL;
}

void host_timing_register(void)
{
    bridge_register_module(57, timing_handler, NULL);
}
