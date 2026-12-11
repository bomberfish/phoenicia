/*
 * Host module: Timing (57)
 * Timer management via Win32 timer queues.
 * Dispatches @timer:368 events when timers fire.
 */
#include "host_common.h"
#include "host_registry.h"
#include <stdarg.h>

/* Method IDs */
#define TIMING_CLEAR 234
#define TIMING_SET   235

#define MAX_TIMERS 256

typedef struct {
    int timer_id;
    int active;
    int repeating;
#ifdef _WIN32
    HANDLE h_timer;
#endif
} timer_entry_t;

static timer_entry_t s_timers[MAX_TIMERS];
static CRITICAL_SECTION s_timer_lock;
#ifdef _WIN32
static HANDLE s_timer_queue = NULL;
#endif

void host_timing_init(void)
{
    InitializeCriticalSection(&s_timer_lock);
    memset(s_timers, 0, sizeof(s_timers));
#ifdef _WIN32
    s_timer_queue = CreateTimerQueue();
#endif
}

void host_timing_shutdown(void)
{
#ifdef _WIN32
    if (s_timer_queue) {
        DeleteTimerQueueEx(s_timer_queue, INVALID_HANDLE_VALUE);
        s_timer_queue = NULL;
    }
#endif
    DeleteCriticalSection(&s_timer_lock);
}

#ifdef _WIN32
static VOID CALLBACK timer_callback(PVOID param, BOOLEAN fired)
{
    timer_entry_t *te = (timer_entry_t *)param;
    char event_json[128];

    (void)fired;
    if (!te || !te->active) return;

    snprintf(event_json, sizeof(event_json),
        "{\"timerId\":%d}", te->timer_id);
    host_fire_event(EVENT_TIMER, event_json, NULL, 0);

    if (!te->repeating) {
        EnterCriticalSection(&s_timer_lock);
        te->active = 0;
        te->h_timer = NULL;
        LeaveCriticalSection(&s_timer_lock);
    }
}
#endif

int host_timing_handler(int method_id, const char *args_json,
                        const uint8_t *body, size_t body_len,
                        char **result_json, uint8_t **result_body,
                        size_t *result_body_len)
{
    *result_body = NULL;
    *result_body_len = 0;

    switch (method_id) {
    case TIMING_SET: {
        int timer_id = json_get_int(args_json, "id", -1);
        int delay_ms = json_get_int(args_json, "delay", 0);
        int repeat = json_get_bool(args_json, "repeat", 0);
        timer_entry_t *te = NULL;
        int i;

        HOST_LOG("Timing.set id=%d delay=%d repeat=%d", timer_id, delay_ms, repeat);

        EnterCriticalSection(&s_timer_lock);
        /* Reuse slot if same timer_id, or find empty */
        for (i = 0; i < MAX_TIMERS; i++) {
            if (s_timers[i].active && s_timers[i].timer_id == timer_id) {
                /* Cancel existing timer with same ID */
#ifdef _WIN32
                if (s_timers[i].h_timer) {
                    DeleteTimerQueueTimer(s_timer_queue, s_timers[i].h_timer, NULL);
                    s_timers[i].h_timer = NULL;
                }
#endif
                te = &s_timers[i];
                break;
            }
        }
        if (!te) {
            for (i = 0; i < MAX_TIMERS; i++) {
                if (!s_timers[i].active) {
                    te = &s_timers[i];
                    break;
                }
            }
        }

        if (!te) {
            LeaveCriticalSection(&s_timer_lock);
            *result_json = json_result("{\"error\":\"too_many_timers\"}");
            return -1;
        }

        te->timer_id = timer_id;
        te->active = 1;
        te->repeating = repeat;

#ifdef _WIN32
        if (s_timer_queue) {
            DWORD period = repeat ? (DWORD)delay_ms : 0;
            CreateTimerQueueTimer(&te->h_timer, s_timer_queue,
                timer_callback, te, (DWORD)delay_ms, period,
                WT_EXECUTEDEFAULT);
        }
#endif
        LeaveCriticalSection(&s_timer_lock);

        *result_json = json_result("{\"ok\":true}");
        return 0;
    }
    case TIMING_CLEAR: {
        int timer_id = json_get_int(args_json, "id", -1);
        int i;

        HOST_LOG("Timing.clear id=%d", timer_id);

        EnterCriticalSection(&s_timer_lock);
        for (i = 0; i < MAX_TIMERS; i++) {
            if (s_timers[i].active && s_timers[i].timer_id == timer_id) {
#ifdef _WIN32
                if (s_timers[i].h_timer) {
                    DeleteTimerQueueTimer(s_timer_queue, s_timers[i].h_timer, NULL);
                    s_timers[i].h_timer = NULL;
                }
#endif
                s_timers[i].active = 0;
                break;
            }
        }
        LeaveCriticalSection(&s_timer_lock);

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
