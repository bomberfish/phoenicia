#include "msvc_compat.h"
/*
 * Host module: Timing (57) — Binary wire protocol
 *
 * Methods:
 *   234 = clearTimer (Id)
 *   235 = setTimer   (Id, Delay)
 *
 * Timer expiry fires host event 321 (same as Networking) with timer ID.
 * On dev (non-WP8.1), uses pthreads + usleep. On WP8.1, uses CreateTimerQueueTimer.
 *
 * Wire keys: Id=417, Delay=438
 */
#include "bridge.h"
#include "bridge_modules.h"
#include "wire.h"

#include <stdlib.h>
#include <string.h>

#define MAX_TIMERS 256

typedef struct {
    int32_t id;
    int64_t delay_ms;
    int active;
#ifdef _WIN32
    HANDLE cancel_event;    /* owned by the timer thread; valid while set here */
#else
    int cancelled;
#endif
} TimerSlot;

static TimerSlot g_timers[MAX_TIMERS];

#ifdef _WIN32
#include <windows.h>
static CRITICAL_SECTION g_timing_lock;
static int g_lock_init = 0;
#define TIMING_LOCK()   do { if (!g_lock_init) { InitializeCriticalSectionEx(&g_timing_lock, 0, 0); g_lock_init = 1; } EnterCriticalSection(&g_timing_lock); } while(0)
#define TIMING_UNLOCK() LeaveCriticalSection(&g_timing_lock)
#else
#include <pthread.h>
#include <unistd.h>
static pthread_mutex_t g_timing_lock = PTHREAD_MUTEX_INITIALIZER;
#define TIMING_LOCK()   pthread_mutex_lock(&g_timing_lock)
#define TIMING_UNLOCK() pthread_mutex_unlock(&g_timing_lock)
#endif

/* Callback context for host event delivery */
static void (*g_timer_fire_fn)(int32_t id, void *ctx) = NULL;
static void *g_timer_fire_ctx = NULL;

void host_timing_set_callback(void (*fn)(int32_t id, void *ctx), void *ctx)
{
    g_timer_fire_fn = fn;
    g_timer_fire_ctx = ctx;
}

static TimerSlot *find_timer(int32_t id)
{
    int i;
    for (i = 0; i < MAX_TIMERS; i++) {
        if (g_timers[i].active && g_timers[i].id == id)
            return &g_timers[i];
    }
    return NULL;
}

static void clear_timer(int32_t id)
{
    TimerSlot *t;
    TIMING_LOCK();
    t = find_timer(id);
    if (t) {
#ifdef _WIN32
        /* Wake the timer thread and forget the slot.  Never wait for the
           thread here: it needs this lock to finish, so joining it while
           holding the lock deadlocks the guest's main thread (seen on
           device as a frozen tick loop inside Timing.clearTimer). */
        if (t->cancel_event)
            SetEvent(t->cancel_event);
        t->cancel_event = NULL;
#else
        t->cancelled = 1;
#endif
        t->active = 0;
    }
    TIMING_UNLOCK();
}

#ifdef _WIN32
typedef struct {
    int32_t id;
    int64_t delay_ms;
    HANDLE  evt;
} TimerArgs;

static DWORD WINAPI timer_thread_proc(LPVOID param)
{
    TimerArgs *a = (TimerArgs *)param;
    TimerSlot *t;
    int fire = 0;
    int i;

    if (a->delay_ms > 0)
        WaitForSingleObjectEx(a->evt, a->delay_ms > 0x7FFFFFFF ? 0x7FFFFFFF : (DWORD)a->delay_ms, FALSE);

    /* Still our slot (same event handle)?  Then the timer was not cleared
       or replaced, and it fires. */
    TIMING_LOCK();
    t = NULL;
    for (i = 0; i < MAX_TIMERS; i++) {
        if (g_timers[i].active && g_timers[i].cancel_event == a->evt) {
            t = &g_timers[i];
            break;
        }
    }
    if (t) {
        t->active = 0;
        t->cancel_event = NULL;
        fire = 1;
    }
    TIMING_UNLOCK();

    if (fire && g_timer_fire_fn)
        g_timer_fire_fn(a->id, g_timer_fire_ctx);
    CloseHandle(a->evt);
    free(a);
    return 0;
}
#else
static void *timer_thread(void *param)
{
    int32_t id = (int32_t)(intptr_t)param;
    int64_t delay_ms;
    TimerSlot *t;

    TIMING_LOCK();
    t = find_timer(id);
    delay_ms = t ? t->delay_ms : 0;
    TIMING_UNLOCK();

    if (delay_ms > 0)
        usleep((useconds_t)(delay_ms * 1000));

    TIMING_LOCK();
    t = find_timer(id);
    if (t && !t->cancelled) {
        t->active = 0;
        TIMING_UNLOCK();
        if (g_timer_fire_fn)
            g_timer_fire_fn(id, g_timer_fire_ctx);
    } else {
        TIMING_UNLOCK();
    }

    return NULL;
}
#endif

static void set_timer(int32_t id, int64_t delay_ms)
{
    TimerSlot *slot = NULL;
    int i;

    clear_timer(id);

    TIMING_LOCK();
    for (i = 0; i < MAX_TIMERS; i++) {
        if (!g_timers[i].active) {
            slot = &g_timers[i];
            break;
        }
    }
    if (!slot) {
        TIMING_UNLOCK();
        return;
    }

    slot->id = id;
    slot->delay_ms = delay_ms;
    slot->active = 1;

#ifdef _WIN32
    {
        TimerArgs *ta = (TimerArgs *)malloc(sizeof(*ta));
        HANDLE th = NULL;
        if (ta) {
            ta->id = id;
            ta->delay_ms = delay_ms;
            ta->evt = CreateEventEx(NULL, NULL, 0, EVENT_ALL_ACCESS);
            slot->cancel_event = ta->evt;
            th = CreateThread(NULL, 0, timer_thread_proc, ta, 0, NULL);
        }
        if (th) {
            CloseHandle(th);
        } else {
            slot->active = 0;
            slot->cancel_event = NULL;
            if (ta) { if (ta->evt) CloseHandle(ta->evt); free(ta); }
        }
    }
    TIMING_UNLOCK();
#else
    slot->cancelled = 0;
    TIMING_UNLOCK();
    {
        pthread_t th;
        pthread_attr_t attr;
        pthread_attr_init(&attr);
        pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_DETACHED);
        pthread_create(&th, &attr, timer_thread, (void *)(intptr_t)id);
        pthread_attr_destroy(&attr);
    }
#endif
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
