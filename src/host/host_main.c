#include "msvc_compat.h"
/*
 * host_main.c — Phoenix host entry point.
 *
 * Initializes the bridge, JNI shim, and host modules, loads the guest .so,
 * fires initial lifecycle events, and runs the tick loop until shutdown.
 */
#include "host_main.h"
#include "bridge.h"
#include "bridge_jni.h"
#include "bridge_modules.h"
#include "wire.h"
#include "guest_runtime.h"
#include "host_events.h"
#include "view_tree.h"

#ifdef _WIN32
#include "xaml_renderer.h"
#else
#include "dev_websocket.h"
#endif

#include "mock_guest.h"
#include "text_tui.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#else
#include <unistd.h>
#include <signal.h>
#endif

/* ------------------------------------------------------------------ */
/* Shutdown flag                                                       */
/* ------------------------------------------------------------------ */

static volatile int g_running;

#ifdef _WIN32
static HANDLE g_shutdown_event;
#endif

void phoenix_host_request_shutdown(void)
{
    g_running = 0;
#ifdef _WIN32
    if (g_shutdown_event)
        SetEvent(g_shutdown_event);
#endif
}

/* ------------------------------------------------------------------ */
/* Apply-ops sink — feeds ops into the view tree                       */
/* ------------------------------------------------------------------ */

static unsigned long g_ops_batch_count;

static void apply_ops_sink(const uint8_t *ops, size_t len, void *ctx)
{
    (void)ctx;
    g_ops_batch_count++;
    view_tree_apply_ops(ops, len);

#ifdef _WIN32
    xaml_renderer_update();
#endif

    if (g_ops_batch_count <= 5 || (g_ops_batch_count % 100) == 0)
        fprintf(stderr, "[host] ops batch #%lu: %d nodes, root=%d\n",
                g_ops_batch_count, view_tree_node_count(),
                (int)view_tree_root());
}

/* ------------------------------------------------------------------ */
/* Initial lifecycle events                                            */
/* ------------------------------------------------------------------ */

static void fire_initial_events(void)
{
    /* EVENT_APP (299): app state → "active" */
    {
        WireWriter w;
        uint8_t *args;
        size_t args_len;

        ww_init(&w);
        ww_object(&w, 1);
        ww_u16(&w, 299);
        ww_string_c(&w, "active");
        args = ww_take(&w, &args_len);
        host_send_event(EVENT_APP, args, args_len, NULL, 0);
        free(args);
    }

    /* EVENT_APPEARANCE (303): theme → "dark" */
    {
        WireWriter w;
        uint8_t *args;
        size_t args_len;

        ww_init(&w);
        ww_object(&w, 1);
        ww_u16(&w, 303);
        ww_string_c(&w, "dark");
        args = ww_take(&w, &args_len);
        host_send_event(EVENT_APPEARANCE, args, args_len, NULL, 0);
        free(args);
    }

    /* EVENT_CONNECTED (312): network connected → true */
    {
        WireWriter w;
        uint8_t *args;
        size_t args_len;

        ww_init(&w);
        ww_object(&w, 1);
        ww_u16(&w, 312);
        ww_bool(&w, 1);
        args = ww_take(&w, &args_len);
        host_send_event(EVENT_CONNECTED, args, args_len, NULL, 0);
        free(args);
    }
}

/* ------------------------------------------------------------------ */
/* Tick loop — platform-specific                                       */
/* ------------------------------------------------------------------ */

#if defined(_WIN32) && (WINAPI_FAMILY == WINAPI_FAMILY_PHONE_APP)

/* WP8.1: timer-queue tick, main thread waits on shutdown event */

static GuestRuntime *g_tick_runtime;

static VOID CALLBACK tick_timer_cb(PVOID param, BOOLEAN timerFired)
{
    (void)param;
    (void)timerFired;
    if (g_running && g_tick_runtime) {
        host_events_drain();
        guest_runtime_tick(g_tick_runtime);
    }
}

static PTP_TIMER g_tp_timer;

static VOID CALLBACK tp_tick_cb(PTP_CALLBACK_INSTANCE inst, PVOID ctx, PTP_TIMER t)
{
    (void)inst; (void)ctx; (void)t;
    if (g_running && g_tick_runtime) {
        host_events_drain();
        guest_runtime_tick(g_tick_runtime);
    }
}

static void run_tick_loop(GuestRuntime *rt)
{
    FILETIME due;
    LARGE_INTEGER li;

    g_tick_runtime = rt;
    g_shutdown_event = CreateEventEx(NULL, NULL, 0, EVENT_ALL_ACCESS);

    g_tp_timer = CreateThreadpoolTimer(tp_tick_cb, NULL, NULL);
    if (g_tp_timer) {
        li.QuadPart = 0;
        due.dwLowDateTime = li.LowPart;
        due.dwHighDateTime = li.HighPart;
        SetThreadpoolTimer(g_tp_timer, &due, 16, 0);
    }

    WaitForSingleObjectEx(g_shutdown_event, INFINITE, FALSE);

    if (g_tp_timer) {
        SetThreadpoolTimer(g_tp_timer, NULL, 0, 0);
        WaitForThreadpoolTimerCallbacks(g_tp_timer, TRUE);
        CloseThreadpoolTimer(g_tp_timer);
        g_tp_timer = NULL;
    }
    CloseHandle(g_shutdown_event);
    g_shutdown_event = NULL;
    g_tick_runtime = NULL;
}

#else

/* Dev builds (Linux/macOS): simple polling loop */

#ifndef _WIN32
static void sigint_handler(int sig)
{
    (void)sig;
    phoenix_host_request_shutdown();
}
#endif

static void run_tick_loop(GuestRuntime *rt)
{
#ifndef _WIN32
    struct sigaction sa;
    memset(&sa, 0, sizeof(sa));
    sa.sa_handler = sigint_handler;
    sigaction(SIGINT, &sa, NULL);
    sigaction(SIGTERM, &sa, NULL);
#endif

    while (g_running) {
        host_events_drain();
        guest_runtime_tick(rt);
#ifdef _WIN32
        Sleep(16);
#else
        usleep(16000);
#endif
    }
}

#endif /* WP8.1 vs dev */

/* ------------------------------------------------------------------ */
/* Entry point                                                         */
/* ------------------------------------------------------------------ */

int phoenix_host_main(const char *so_path)
{
    GuestRuntime *rt;
    int mock_mode = (so_path && strcmp(so_path, "--mock") == 0);
    int mock_chat = (so_path && strcmp(so_path, "--mock-chat") == 0);

    if (!mock_mode && !mock_chat && (!so_path || !so_path[0])) {
        fprintf(stderr, "[host] ERROR: no .so path\n");
        return -1;
    }

    fprintf(stderr, "[host] --- Phoenix host starting ---\n");
    if (mock_mode)
        fprintf(stderr, "[host] mode: MOCK GUEST (login)\n");
    else if (mock_chat)
        fprintf(stderr, "[host] mode: MOCK GUEST (chat)\n");
    else
        fprintf(stderr, "[host] guest library: %s\n", so_path);

    /* 1. Initialize view tree and bridge frame dispatcher */
    view_tree_init();
    bridge_init();
    fprintf(stderr, "[host] bridge_init OK\n");

    /* 2. Initialize JNI shim (vtable, env, vm, bridge object) */
    jni_shim_init();
    fprintf(stderr, "[host] jni_shim_init OK\n");

    /* 3. Register all host module handlers */
    bridge_modules_init();
    fprintf(stderr, "[host] bridge_modules_init OK\n");

    /* 3b. Initialize platform backends */
#ifndef _WIN32
    dev_websocket_init();
    fprintf(stderr, "[host] dev_websocket_init OK\n");
#endif

    /* 4. Set up ops delivery */
    bridge_set_apply_sink(apply_ops_sink, NULL);

    if (mock_mode || mock_chat) {
        /* Run mock guest (no .so, no tick loop) */
        if (mock_chat)
            mock_guest_run_chat(apply_ops_sink, NULL);
        else
            mock_guest_run_login(apply_ops_sink, NULL);
        fprintf(stderr, "\n[host] View tree after mock:\n");
        view_tree_dump(stderr);
        fprintf(stderr, "\n");
        text_tui_render();
        view_tree_destroy();
        fprintf(stderr, "[host] --- Phoenix host stopped ---\n");
        return 0;
    }

    /* 5. Create guest runtime */
    rt = guest_runtime_create();
    if (!rt) {
        fprintf(stderr, "[host] ERROR: guest_runtime_create failed\n");
        return -1;
    }

    /* 6. Connect event delivery to guest */
    host_events_set_runtime(rt);
    fprintf(stderr, "[host] host_events_set_runtime OK\n");

    /* 7. Load .so, run JNI_OnLoad, nativeCreateLinked, nativeStart */
    if (guest_runtime_start(rt, so_path, apply_ops_sink, NULL) != 0) {
        fprintf(stderr, "[host] ERROR: guest_runtime_start failed\n");
        guest_runtime_destroy(rt);
        return -1;
    }
    fprintf(stderr, "[host] guest started, handle=%ld\n",
            (long)guest_runtime_handle(rt));

    /* 8. Fire initial lifecycle events */
    fire_initial_events();
    fprintf(stderr, "[host] initial events fired\n");

    /* 9. Enter tick loop (blocks until shutdown) */
    g_running = 1;
    fprintf(stderr, "[host] entering tick loop\n");
    run_tick_loop(rt);

    /* 10. Shutdown */
    fprintf(stderr, "[host] shutting down...\n");
    view_tree_dump(stderr);
    host_events_set_runtime(NULL);
    guest_runtime_destroy(rt);
    view_tree_destroy();
    fprintf(stderr, "[host] --- Phoenix host stopped ---\n");

    return 0;
}
