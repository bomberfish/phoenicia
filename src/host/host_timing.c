/*
 * Host module: Timing (57)
 * Timer management — set/clear timers, dispatch @timer events.
 */
#include "host_common.h"
#include "host_registry.h"
#include <stdarg.h>

#define TIMING_CLEAR    234
#define TIMING_SET      235

#define MAX_TIMERS      256

typedef struct {
    int timer_id;
    HANDLE hTimer;
    int active;
} timer_entry_t;

static timer_entry_t s_timers[MAX_TIMERS];
static HANDLE s_timer_queue = NULL;
static CRITICAL_SECTION s_timing_lock;
static int s_initialized = 0;

static void CALLBACK timer_callback(PVOID lpParam, BOOLEAN TimerOrWaitFired)
{
    int timer_id = (int)(intptr_t)lpParam;
    char payload[128];
    (void)TimerOrWaitFired;
    snprintf(payload, sizeof(payload), "{\"id\":%d}", timer_id);
    host_fire_event(EVENT_TIMER, payload, NULL, 0);
}

static timer_entry_t *find_timer(int id)
{
    int i;
    for (i = 0; i < MAX_TIMERS; i++) {
        if (s_timers[i].active && s_timers[i].timer_id == id)
            return &s_timers[i];
    }
    return NULL;
}

void host_timing_init(void)
{
    if (s_initialized) return;
    InitializeCriticalSectionEx(&s_timing_lock, 0, 0);
    memset(s_timers, 0, sizeof(s_timers));
    s_timer_queue = CreateTimerQueue();
    s_initialized = 1;
}

void host_timing_shutdown(void)
{
    if (!s_initialized) return;
    EnterCriticalSection(&s_timing_lock);
    if (s_timer_queue) {
        DeleteTimerQueueEx(s_timer_queue, INVALID_HANDLE_VALUE);
        s_timer_queue = NULL;
    }
    memset(s_timers, 0, sizeof(s_timers));
    LeaveCriticalSection(&s_timing_lock);
    DeleteCriticalSection(&s_timing_lock);
    s_initialized = 0;
}

int host_timing_handler(int method_id, const char *args_json,
                        const uint8_t *body, size_t body_len,
                        char **result_json, uint8_t **result_body,
                        size_t *result_body_len)
{
    *result_body = NULL;
    *result_body_len = 0;

    switch (method_id) {
    case TIMING_SET: {
        int id = json_get_int(args_json, "id", -1);
        int delay = json_get_int(args_json, "delay", 0);
        int repeat = json_get_bool(args_json, "repeat", 0);
        int i;
        DWORD period;

        HOST_LOG("Timing.set id=%d delay=%d repeat=%d", id, delay, repeat);
        if (id < 0 || delay < 0) {
            *result_json = json_result("{\"error\":\"invalid_args\"}");
            return -1;
        }

        period = repeat ? (DWORD)delay : 0;

        EnterCriticalSection(&s_timing_lock);
        for (i = 0; i < MAX_TIMERS; i++) {
            if (!s_timers[i].active) {
                s_timers[i].timer_id = id;
                s_timers[i].active = 1;
                CreateTimerQueueTimer(
                    &s_timers[i].hTimer,
                    s_timer_queue,
                    timer_callback,
                    (PVOID)(intptr_t)id,
                    (DWORD)delay,
                    period,
                    WT_EXECUTEDEFAULT);
                LeaveCriticalSection(&s_timing_lock);
                *result_json = json_result("{\"ok\":true}");
                return 0;
            }
        }
        LeaveCriticalSection(&s_timing_lock);
        *result_json = json_result("{\"error\":\"timer_table_full\"}");
        return -1;
    }
    case TIMING_CLEAR: {
        int id = json_get_int(args_json, "id", -1);
        timer_entry_t *t;
        HOST_LOG("Timing.clear id=%d", id);
        EnterCriticalSection(&s_timing_lock);
        t = find_timer(id);
        if (t) {
            DeleteTimerQueueTimer(s_timer_queue, t->hTimer, NULL);
            t->active = 0;
            t->hTimer = NULL;
        }
        LeaveCriticalSection(&s_timing_lock);
        *result_json = json_result("{\"ok\":true}");
        return 0;
    }
    default:
        *result_json = json_result(
            "{\"error\":\"unknown_method\",\"module\":57,\"method\":%d}",
            method_id);
        return -1;
    }
}
