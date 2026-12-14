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
#include "host_motion.h"
#include "host_input_events.h"
#include "view_tree.h"

#ifdef _WIN32
#include "azimuth.h"
#include "wp_websocket.h"
#include "wp_sysinfo.h"
#else
#include "dev_websocket.h"
#endif

#include "mock_guest.h"
#include "text_tui.h"
#include "borg_symbols.h"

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

const char *phoenix_host_data_path(void)
{
    return g_data_path;
}

/* ------------------------------------------------------------------ */
/* Shutdown flag                                                       */
/* ------------------------------------------------------------------ */

static volatile int g_running;

#ifdef _WIN32
static HANDLE g_shutdown_event;
static HANDLE g_display_frame;      /* set at each display frame (azimuth.cpp) */

/* UI thread, at the start of each frame XAML composes: the engine's next
   frame is stepped now, so its animation moves once per screen refresh. */
void host_display_frame(void)
{
    HANDLE e = g_display_frame;
    if (e) SetEvent(e);
}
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
    azimuth_update();
#endif

    if (g_ops_batch_count <= 12 || (g_ops_batch_count % 100) == 0)
        fprintf(stderr, "[host] ops batch #%lu: %d nodes, root=%d\n",
                g_ops_batch_count, view_tree_node_count(),
                (int)view_tree_root());
#ifdef _WIN32
    /* show what the guest asked for, for the first few batches */
    if (g_ops_batch_count <= 1)
        view_tree_dump(stderr);
#endif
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

    /* No window insets: the page is laid out below the phone's status bar
       already, and nothing else covers it.  Unless told so, the guest
       leaves 24 dp at the top of every screen for Android's. */
    host_send_insets(0, 0, 0, 0, 0);

    /* the phone's theme, light or dark */
    {
        extern void host_send_appearance(int dark);
        int dark = 1;
#ifdef _WIN32
        if (wp_sysinfo()) dark = wp_sysinfo()->dark;
#endif
        host_send_appearance(dark);
    }

    /* the app is in front */
    {
        extern void host_send_app_state(int active);
        host_send_app_state(1);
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

/* WP8.1: the host thread ticks the guest until shutdown is requested */

static GuestRuntime *g_tick_runtime;


/* #define PHOENICIA_AUTOTEST 1 */   /* uncomment for the scripted smoke test */
#if defined(_WIN32) && defined(PHOENICIA_AUTOTEST)
/* ------------------------------------------------------------------ */
/* Scripted smoke test (debug builds only): drive the real guest       */
/* without anyone touching the phone, and log what it shows.           */
/* ------------------------------------------------------------------ */
#include "host_input_events.h"

/* Depth-first search for a node whose text equals `text`; returns the id
 * of its nearest ancestor-or-self that accepts `event` (0 if none). */
static int32_t autotest_find(int32_t id, const char *text, const char *event, int32_t target)
{
    const ViewNode *n = view_tree_get(id);
    const char *t;
    int i;
    if (!n) return 0;
    if (view_tree_node_has_event(n, event)) target = id;
    t = view_tree_node_str(n, PROP_TEXT);
    if (t && strcmp(t, text) == 0) return target;
    for (i = 0; i < n->nchildren; i++) {
        int32_t r = autotest_find(n->children[i], text, event, target);
        if (r) return r;
    }
    return 0;
}

static int32_t autotest_first_input(int32_t id)
{
    const ViewNode *n = view_tree_get(id);
    int i;
    if (!n) return 0;
    if (view_tree_node_has_event(n, "changeText")) return id;
    for (i = 0; i < n->nchildren; i++) {
        int32_t r = autotest_first_input(n->children[i]);
        if (r) return r;
    }
    return 0;
}

static void autotest_step(unsigned tick)
{
    static const struct { unsigned at_tick; const char *action; const char *arg; } script[] = {
        { 60,   "http",  "https://discord.com/api/v9/gateway" },   /* public, unauthenticated */
        { 61,   "http",  "https://gateway.discord.gg/" },
        { 62,   "http",  "https://cdn.discordapp.com/" },
        { 63,   "http",  "https://www.microsoft.com/" },
        { 190,  "dump",  NULL },          /* ~3 s  */
        { 250,  "press", "Log In" },      /* ~4 s  */
        { 440,  "dump",  NULL },          /* ~7 s  */
        { 500,  "type",  "phoenicia-smoke-test" },   /* first input field; nothing is submitted */
        { 620,  "dump",  NULL },
    };
    size_t i;
    for (i = 0; i < sizeof(script) / sizeof(script[0]); i++) {
        if (script[i].at_tick != tick) continue;
        if (strcmp(script[i].action, "dump") == 0) {
            fprintf(stderr, "[autotest] tick %u: tree dump\n", tick);
            view_tree_dump(stderr);
        } else if (strcmp(script[i].action, "press") == 0) {
            int32_t id = autotest_find(view_tree_root(), script[i].arg, "press", 0);
            fprintf(stderr, "[autotest] tick %u: press \"%s\" -> node %d\n",
                    tick, script[i].arg, (int)id);
            if (id) host_press(id);
        } else if (strcmp(script[i].action, "http") == 0) {
            extern void wp_http_selftest(const char *url);
            wp_http_selftest(script[i].arg);
        } else if (strcmp(script[i].action, "type") == 0) {
            int32_t id = autotest_first_input(view_tree_root());
            fprintf(stderr, "[autotest] tick %u: type \"%s\" into node %d\n",
                    tick, script[i].arg, (int)id);
            if (id) host_input_text_change(id, script[i].arg, strlen(script[i].arg));
        }
    }
}
#else
#define autotest_step(tick) ((void)0)
#endif

void host_log(const char *msg);

/* Stall detector: if the tick loop stops advancing, say where the host
   thread is (see elf_log_thread_sample in borg_loader.c). */
static volatile LONG g_tick_count;
static HANDLE g_host_thread_dup;

/* The host thread (the guest's main thread), for whoever counts its CPU time. */
void *host_thread_handle(void) { return g_host_thread_dup; }

static DWORD WINAPI stall_watch_proc(LPVOID p)
{
    extern void elf_log_thread_sample(HANDLE th, const char *label);
    LONG last = -1;
    int reports = 0;
    (void)p;
    for (;;) {
        Sleep(3000);
        if (g_tick_count == last && g_running) {
            if (reports < 6) {
                char lb[200];
                extern const char *volatile g_bridge_current;
                extern volatile unsigned g_bridge_current_module, g_bridge_current_method;
                const char *cur = g_bridge_current;
                snprintf(lb, sizeof(lb), "[stall] tick loop stuck at tick %ld, inside host call: %s (module %u method %u)",
                         (long)last, cur ? cur : "none", g_bridge_current_module, g_bridge_current_method);
                host_log(lb);
                elf_log_thread_sample(g_host_thread_dup, "host thread");
                reports++;
            }
        } else if (reports) {
            host_log("[stall] tick loop moving again");
            reports = 0;
        }
        last = g_tick_count;
    }
    return 0;
}

static void run_tick_loop(GuestRuntime *rt)
{
    g_tick_runtime = rt;
    g_shutdown_event = CreateEventEx(NULL, NULL, 0, EVENT_ALL_ACCESS);
    g_display_frame = CreateEventEx(NULL, NULL, 0, EVENT_ALL_ACCESS);

    if (DuplicateHandle(GetCurrentProcess(), GetCurrentThread(), GetCurrentProcess(),
                        &g_host_thread_dup, 0, FALSE, DUPLICATE_SAME_ACCESS)) {
        HANDLE w = CreateThread(NULL, 0, stall_watch_proc, NULL, 0, NULL);
        if (w) CloseHandle(w);
    }

    /* Tick on THIS thread, the one that called nativeStart.  On Android
       nativeStart and nativeDispatch come from the same thread, and this
       one has the committed 8 MB stack that unprobed guest frames need
       (see phoenix_host_start); a default-stack tick thread does not. */
    /* One engine frame per display frame.  A 16 ms sleep after each frame
       gave 56-57 frames a second, beating against the 60 Hz screen: every
       animation the engine drives skipped a frame every few dozen.  When
       the UI thread is too busy to compose a frame, the engine still steps
       every 20 ms. */
    for (;;) {
        HANDLE waits[2];
        DWORD w;
        waits[0] = g_shutdown_event;
        waits[1] = g_display_frame;
        /* paced by the screen only while the engine animates: listening
           for every frame keeps XAML composing 60 a second even when
           nothing moves, which costs battery; otherwise the old timer */
        {
            extern int host_motion_animating(void);
            extern void azimuth_engine_animating(int on);
            static int s_animating = -1;
            int a = host_motion_animating();
            if (a != s_animating) { s_animating = a; azimuth_engine_animating(a); }
            w = WaitForMultipleObjectsEx(g_display_frame ? 2 : 1, waits, FALSE, a ? 20 : 16, FALSE);
        }
        {
            extern volatile unsigned long long g_tree_dump_at;
            if (g_tree_dump_at && GetTickCount64() >= g_tree_dump_at) {
                g_tree_dump_at = 0;
                fprintf(stderr, "[tree] dump after a long press\n");
                view_tree_dump(stderr);
            }
        }
        if (w == WAIT_OBJECT_0) break;          /* shutdown */
        if (g_running && g_tick_runtime) {
            static unsigned s_tick = 0;
            host_events_drain();
            guest_runtime_tick(g_tick_runtime);
            host_motion_frame();
            ++s_tick;
            InterlockedIncrement(&g_tick_count);
            autotest_step(s_tick);
            /* how much is ARM-state recovery costing?  (10 s in, then every minute) */
            if (s_tick == 600 || (s_tick % 3750) == 0) {
                extern void elf_a2t_log_stats(void);
                elf_a2t_log_stats();
            }
        }
    }

    CloseHandle(g_shutdown_event);
    g_shutdown_event = NULL;
    if (g_display_frame) {
        HANDLE e = g_display_frame;
        g_display_frame = NULL;
        CloseHandle(e);
    }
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
        host_motion_frame();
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

static void log_write(const char *text, size_t len)
{
    char path[512];
    FILE *f;
    snprintf(path, sizeof(path), "%s\\host_log.txt", g_data_path);
    f = fopen(path, "a");
    if (f) { fwrite(text, 1, len, f); fclose(f); }
}

#if defined(_WIN32) && !defined(_DEBUG)
/*
 * The log, in a release build.  The file cannot stay open (the tool that
 * fetches it from the phone fails on open files), so a line written at
 * once costs an open, an append and a close: milliseconds of flash and
 * file system, on whichever thread said it, and the UI thread says a line
 * for every keystroke and every step of a scroll.  Lines are kept in
 * memory instead and written out about once a second by a thread of their
 * own, and at once when a crash is being reported or the app is being
 * suspended.  A debug build still writes each line as it comes, so that
 * nothing is lost when the process dies without a word.
 */
#define LOG_ROOM 65536
static CRITICAL_SECTION s_log_lock, s_log_io;
static volatile LONG s_log_state;       /* 0 none, 1 being made, 2 ready */
static char   s_log_text[LOG_ROOM];
static size_t s_log_len;

void host_log_flush(void)
{
    static char out[LOG_ROOM];
    size_t n;
    if (s_log_state != 2) return;
    EnterCriticalSection(&s_log_io);        /* keeps what is written in order */
    EnterCriticalSection(&s_log_lock);
    n = s_log_len;
    memcpy(out, s_log_text, n);
    s_log_len = 0;
    LeaveCriticalSection(&s_log_lock);
    if (n) log_write(out, n);
    LeaveCriticalSection(&s_log_io);
}

static DWORD WINAPI log_writer(LPVOID p)
{
    (void)p;
    for (;;) {
        Sleep(1000);
        host_log_flush();
    }
    return 0;
}

void host_log(const char *msg)
{
    size_t n = strlen(msg);
    int urgent = strncmp(msg, "[crash]", 7) == 0 || strncmp(msg, "[app]", 5) == 0;
    if (s_log_state != 2) {
        if (InterlockedCompareExchange(&s_log_state, 1, 0) == 0) {
            HANDLE th;
            InitializeCriticalSectionEx(&s_log_lock, 0, 0);
            InitializeCriticalSectionEx(&s_log_io, 0, 0);
            InterlockedExchange(&s_log_state, 2);
            th = CreateThread(NULL, 0, log_writer, NULL, 0, NULL);
            if (th) CloseHandle(th);
        } else {
            while (s_log_state != 2) Sleep(0);
        }
    }
    if (n > LOG_ROOM - 2) n = LOG_ROOM - 2;
    EnterCriticalSection(&s_log_lock);
    if (s_log_len + n + 1 > LOG_ROOM) {
        LeaveCriticalSection(&s_log_lock);
        host_log_flush();
        EnterCriticalSection(&s_log_lock);
        if (s_log_len + n + 1 > LOG_ROOM) s_log_len = 0;   /* cannot be: it was just emptied */
    }
    memcpy(s_log_text + s_log_len, msg, n);
    s_log_len += n;
    s_log_text[s_log_len++] = '\n';
    LeaveCriticalSection(&s_log_lock);
    if (urgent) host_log_flush();
}
#else
void host_log_flush(void) { }

void host_log(const char *msg)
{
    char line[1100];
    size_t n = strlen(msg);
    if (n > sizeof(line) - 2) n = sizeof(line) - 2;
    memcpy(line, msg, n);
    line[n] = '\n';
    log_write(line, n + 1);
#ifndef _WIN32
    fputs(msg, stderr); fputc('\n', stderr);
#endif
}
#endif

#ifdef _WIN32
/* stdio replacements (see host_stderr.h): what is written to stderr goes
 * to the log, one log line per text line (pieces are collected per thread
 * until the newline arrives). */
#undef fprintf
#undef fputs
#undef fputc
static __declspec(thread) char t_errline[1024];
static __declspec(thread) int  t_errlen;

static void errline_append(const char *s, size_t n)
{
    size_t i;
    for (i = 0; i < n; i++) {
        char ch = s[i];
        if (ch == '\r') continue;
        if (ch == '\n' || t_errlen >= (int)sizeof(t_errline) - 1) {
            t_errline[t_errlen] = 0;
            host_log(t_errline);
            t_errlen = 0;
            if (ch == '\n') continue;
        }
        t_errline[t_errlen++] = ch;
    }
}

int host_fprintf(FILE *f, const char *fmt, ...)
{
    va_list ap;
    int n;
    va_start(ap, fmt);
    if (f == stderr) {
        char buf[1024];
        n = vsnprintf(buf, sizeof(buf), fmt, ap);
        buf[sizeof(buf) - 1] = 0;
        errline_append(buf, strlen(buf));
    } else {
        n = vfprintf(f, fmt, ap);
    }
    va_end(ap);
    return n;
}

int host_fputs(const char *str, FILE *f)
{
    if (f != stderr) return fputs(str, f);
    errline_append(str, strlen(str));
    return 0;
}

int host_fputc(int ch, FILE *f)
{
    char c = (char)ch;
    if (f != stderr) return fputc(ch, f);
    errline_append(&c, 1);
    return ch;
}
/* back to the redirected versions for the rest of this file */
#define fprintf host_fprintf
#define fputs   host_fputs
#define fputc   host_fputc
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
    static volatile LONG s_started = 0;
    HANDLE th;

    /* OnLaunched runs again when the app is launched while it is already
       running (tile tapped twice, a second /launch).  Starting a second
       host in the same process re-runs JNI_OnLoad on live guest state and
       crashes, so only the first call does anything. */
    if (InterlockedCompareExchange(&s_started, 1, 0) != 0)
        return 0;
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

    /* Initialize the borg shim (locks, fd table, symbol tables, ELF loader) */
    host_log("[host] calling borg_shim_init");
    borg_shim_init();
    host_log("[host] borg_shim_init OK");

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
    host_motion_install();
    if (guest_runtime_start(rt, so_path, apply_ops_sink, NULL) != 0) {
        host_log("[host] ERROR: guest_runtime_start failed");
        host_motion_stop();
        guest_runtime_destroy(rt);
        return -1;
    }
    if (host_motion_start(guest_runtime_host_lib(rt)) != 0)
        host_log("[host] no motion engine: the guest's animations will not run");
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
    host_motion_stop();
    guest_runtime_destroy(rt);
    view_tree_destroy();
    fprintf(stderr, "[host] --- Phoenix host stopped ---\n");

    return 0;
}
