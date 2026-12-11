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
#include "wp_websocket.h"
#else
#include "dev_websocket.h"
#endif

#include "mock_guest.h"
#include "text_tui.h"
#include "bionic_symbols.h"

#include <stdio.h>
#include <stdarg.h>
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
/* Data path (writable local folder, set before main)                  */
/* ------------------------------------------------------------------ */

static char g_data_path[512];

void phoenix_host_set_data_path(const char *path)
{
    if (path)
        strncpy(g_data_path, path, sizeof(g_data_path) - 1);
}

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

static HANDLE g_tick_thread;

static DWORD WINAPI tick_thread_proc(LPVOID param)
{
    (void)param;
    while (WaitForSingleObjectEx(g_shutdown_event, 16, FALSE) == WAIT_TIMEOUT) {
        if (g_running && g_tick_runtime) {
            host_events_drain();
            guest_runtime_tick(g_tick_runtime);
        }
    }
    return 0;
}

static void run_tick_loop(GuestRuntime *rt)
{
    g_tick_runtime = rt;
    g_shutdown_event = CreateEventEx(NULL, NULL, 0, EVENT_ALL_ACCESS);

    g_tick_thread = CreateThread(NULL, 0, tick_thread_proc, NULL, 0, NULL);

    WaitForSingleObjectEx(g_shutdown_event, INFINITE, FALSE);

    if (g_tick_thread) {
        WaitForSingleObjectEx(g_tick_thread, INFINITE, FALSE);
        CloseHandle(g_tick_thread);
        g_tick_thread = NULL;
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

void host_log(const char *msg)
{
    char path[512];
    FILE *f;
    snprintf(path, sizeof(path), "%s\\host_log.txt", g_data_path);
    f = fopen(path, "a");
    if (f) { fputs(msg, f); fputc('\n', f); fclose(f); }
#ifndef _WIN32
    fputs(msg, stderr); fputc('\n', stderr);
#endif
}

#ifdef _WIN32
/* fprintf replacement (see host_stderr.h): stderr output goes to the log. */
int host_fprintf(FILE *f, const char *fmt, ...)
{
    va_list ap;
    int n;
    va_start(ap, fmt);
    if (f == stderr) {
        char buf[1024];
        size_t len;
        n = vsnprintf(buf, sizeof(buf), fmt, ap);
        buf[sizeof(buf) - 1] = 0;
        len = strlen(buf);
        while (len && (buf[len - 1] == '\n' || buf[len - 1] == '\r')) buf[--len] = 0;
        host_log(buf);
    } else {
        n = vfprintf(f, fmt, ap);
    }
    va_end(ap);
    return n;
}
#endif

int phoenix_host_main(const char *so_path);

#ifdef _WIN32
/*
 * Run the host (and with it the guest's "main thread") on a dedicated
 * thread whose 8 MB stack is committed up front.
 *
 * Windows grows a stack one guard page at a time, and code built for
 * Linux does not probe: libapp.so has functions that drop SP by 100 KB
 * and store at the far end straight away (seen at libapp.so+0x1e36310).
 * That touches reserved-but-uncommitted stack beyond the guard page; the
 * kernel cannot even deliver the fault (no stack to put it on) and the
 * process just disappears.  A fully committed stack has no such gap.
 */
#include <windows.h>
#define HOST_MAIN_STACK (8u * 1024u * 1024u)
static char g_host_so_path[600];

static DWORD WINAPI host_main_thread(LPVOID p)
{
    (void)p;
    phoenix_host_main(g_host_so_path);
    return 0;
}

int phoenix_host_start(const char *so_path)
{
    HANDLE th;
    strncpy(g_host_so_path, so_path ? so_path : "", sizeof(g_host_so_path) - 1);
    /* no STACK_SIZE_PARAM_IS_A_RESERVATION: the size is the commit size */
    th = CreateThread(NULL, HOST_MAIN_STACK, host_main_thread, NULL, 0, NULL);
    if (!th) return -1;
    CloseHandle(th);
    return 0;
}
#endif

int phoenix_host_main(const char *so_path)
{
    GuestRuntime *rt;
    int mock_mode = (so_path && strcmp(so_path, "--mock") == 0);
    int mock_chat = (so_path && strcmp(so_path, "--mock-chat") == 0);

    if (!mock_mode && !mock_chat && (!so_path || !so_path[0])) {
        fprintf(stderr, "[host] ERROR: no .so path\n");
        return -1;
    }

    host_log("[host] --- Phoenix host starting ---");

    /* Initialize the bionic shim (locks, fd table, symbol tables, ELF loader) */
    host_log("[host] calling bionic_shim_init");
    bionic_shim_init();
    host_log("[host] bionic_shim_init OK");

    fprintf(stderr, "[host] --- Phoenix host starting ---\n");
    if (mock_mode)
        fprintf(stderr, "[host] mode: MOCK GUEST (login)\n");
    else if (mock_chat)
        fprintf(stderr, "[host] mode: MOCK GUEST (chat)\n");
    else
        fprintf(stderr, "[host] guest library: %s\n", so_path);

    /* 0. Set up writable data paths for storage and database */
    if (g_data_path[0]) {
        char storage_file[512];
        extern void host_storage_set_path(const char *path);
        extern void host_database_set_base_path(const char *path);
        snprintf(storage_file, sizeof(storage_file), "%s\\phoenicia_kv.dat",
                 g_data_path);
        host_storage_set_path(storage_file);
        host_database_set_base_path(g_data_path);
        fprintf(stderr, "[host] data path: %s\n", g_data_path);
    }

    /* 1. Initialize view tree and bridge frame dispatcher */
    host_log("[host] calling view_tree_init");
    view_tree_init();
    host_log("[host] calling bridge_init");
    bridge_init();
    host_log("[host] bridge_init OK");

    /* 2. Initialize JNI shim (vtable, env, vm, bridge object) */
    host_log("[host] calling jni_shim_init");
    jni_shim_init();
    host_log("[host] jni_shim_init OK");

    /* 3. Register all host module handlers */
    host_log("[host] calling bridge_modules_init");
    bridge_modules_init();
    host_log("[host] bridge_modules_init OK");

    /* 3b. Initialize platform backends */
#ifdef _WIN32
    host_log("[host] calling wp_websocket_init");
    wp_websocket_init();
    host_log("[host] wp_websocket_init OK");
#else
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
    host_log("[host] calling guest_runtime_create");
    rt = guest_runtime_create();
    if (!rt) {
        host_log("[host] ERROR: guest_runtime_create failed");
        return -1;
    }
    host_log("[host] guest_runtime_create OK");

    /* 6. Connect event delivery to guest */
    host_events_set_runtime(rt);
    host_log("[host] host_events_set_runtime OK");

    /* 7. Load .so, run JNI_OnLoad, nativeCreateLinked, nativeStart */
    host_log("[host] calling guest_runtime_start");
    if (guest_runtime_start(rt, so_path, apply_ops_sink, NULL) != 0) {
        host_log("[host] ERROR: guest_runtime_start failed");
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
