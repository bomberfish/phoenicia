#include "msvc_compat.h"
/*
 * bridge.c — Phoenix bridge: binary frame dispatch.
 *
 * invoke([B)[B: parse kind-1 frame, route to module handler or invoke sink.
 * applyOps([BI)V: validate ops batch, forward to apply sink.
 * log(I,String)V: guest log output.
 *
 * WP8.1 compatible: uses CRITICAL_SECTION instead of pthread_mutex.
 */
#include "bridge.h"
#include "wire.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#include <windows.h>
static CRITICAL_SECTION g_cs;
static int g_cs_init = 0;
#define LOCK()   EnterCriticalSection(&g_cs)
#define UNLOCK() LeaveCriticalSection(&g_cs)
#else
#include <pthread.h>
static pthread_mutex_t g_mu = PTHREAD_MUTEX_INITIALIZER;
#define LOCK()   pthread_mutex_lock(&g_mu)
#define UNLOCK() pthread_mutex_unlock(&g_mu)
#endif

/* ---- stats ---- */
static unsigned long g_invokes, g_batches, g_ops_total;
static int g_version = -1;

/* ---- sinks ---- */
static jobject (*g_invoke_sink)(JNIEnv *, const FrameHdr *, void *) = NULL;
static void *g_invoke_ctx = NULL;
static void (*g_apply_sink)(const uint8_t *, size_t, void *) = NULL;
static void *g_apply_ctx = NULL;

/* ---- module registry ---- */
#define MAX_MODULES 128

typedef struct {
    uint16_t id;
    bridge_module_handler_fn fn;
    void *ctx;
} ModuleSlot;

static ModuleSlot g_modules[MAX_MODULES];
static int g_nmodules = 0;

/* What the guest is calling into the host right now (NULL when nothing).
   Read by the stall detector in host_main.c. */
const char *volatile g_bridge_current;
volatile unsigned g_bridge_current_module, g_bridge_current_method;

int bridge_register_module(uint16_t module_id, bridge_module_handler_fn fn, void *ctx)
{
    int i;
    /* check for existing registration */
    for (i = 0; i < g_nmodules; i++) {
        if (g_modules[i].id == module_id) {
            g_modules[i].fn = fn;
            g_modules[i].ctx = ctx;
            return 0;
        }
    }
    if (g_nmodules >= MAX_MODULES) return -1;
    g_modules[g_nmodules].id = module_id;
    g_modules[g_nmodules].fn = fn;
    g_modules[g_nmodules].ctx = ctx;
    g_nmodules++;
    return 0;
}

static bridge_module_handler_fn find_module(uint16_t id, void **ctx)
{
    int i;
    for (i = 0; i < g_nmodules; i++) {
        if (g_modules[i].id == id) {
            *ctx = g_modules[i].ctx;
            return g_modules[i].fn;
        }
    }
    return NULL;
}

/* ---- module name for logging ---- */
static const char *mod_name(uint16_t m)
{
    switch (m) {
    case 1:  return "Access";
    case 9:  return "AppState";
    case 20: return "Crypto";
    case 21: return "Data";
    case 22: return "Database";
    case 24: return "DeviceInfo";
    case 26: return "Diagnostics";
    case 43: return "Networking";
    case 44: return "Orientation";
    case 46: return "Perf";
    case 52: return "Storage";
    case 57: return "Timing";
    case 59: return "UIManager";
    case 61: return "Voice";
    case 62: return "WebFrame";
    case 63: return "WebSocket";
    case 1183: return "HostRules";
    case 1255: return "AccessSignIn";
    case 1403: return "RnStrings";
    default: return NULL;
    }
}

/* ---- bridge_invoke ---- */

jobject bridge_invoke(JNIEnv *env, const uint8_t *frame, size_t len)
{
    FrameHdr h;
    jobject (*sink)(JNIEnv *, const FrameHdr *, void *);
    void *sctx;
    bridge_module_handler_fn handler;
    void *mctx;
    const char *name;

    LOCK();
    g_invokes++;
    sink = g_invoke_sink;
    sctx = g_invoke_ctx;
    UNLOCK();

    if (len < 4) {
        fprintf(stderr, "[bridge] invoke: short frame (%zu)\n", len);
        return NULL;
    }

    /* 4 zero bytes = smuggled ops batch */
    if (!frame[0] && !frame[1] && !frame[2] && !frame[3]) {
        g_bridge_current = "ops batch";
        bridge_apply_ops(env, frame + 4, len - 4);
        g_bridge_current = NULL;
        return NULL;
    }

    if (wire_parse_frame(frame, len, &h) || h.kind != 1) {
        fprintf(stderr, "[bridge] invoke: malformed frame (%zu bytes)\n", len);
        return NULL;
    }

    name = mod_name(h.module);
#ifdef PHOENIX_DEBUG
    if (name)
        fprintf(stderr, "[bridge] invoke: %s.%u req=%d args=%d body=%zu\n",
                name, h.method, h.req, h.args_len, h.body_len);
    else
        fprintf(stderr, "[bridge] invoke: mod%u.%u req=%d args=%d body=%zu\n",
                h.module, h.method, h.req, h.args_len, h.body_len);
#else
    (void)name;
#endif

    /* Log each distinct module.method the guest calls, once. */
    {
        static uint32_t s_seen[256];
        static int s_nseen = 0;
        uint32_t key = ((uint32_t)h.module << 16) | (uint32_t)(h.method & 0xFFFF);
        int k, found = 0;
        extern void host_log(const char *msg);
        for (k = 0; k < s_nseen; k++) if (s_seen[k] == key) { found = 1; break; }
        if (!found && s_nseen < 256) {
            char lb[160];
            void *tmpctx;
            s_seen[s_nseen++] = key;
            snprintf(lb, sizeof(lb), "[bridge] first invoke %s(%u).%u req=%d args=%d body=%u%s",
                     name ? name : "mod", (unsigned)h.module, (unsigned)h.method,
                     (int)h.req, (int)h.args_len, (unsigned)h.body_len,
                     find_module(h.module, &tmpctx) ? "" : " [NO HANDLER]");
            host_log(lb);
        }
    }

    /* Invoke sink gets first crack */
    if (sink)
        return sink(env, &h, sctx);

    /* Module dispatch */
    handler = find_module(h.module, &mctx);
    if (handler) {
        jobject r;
        g_bridge_current = name ? name : "module";
        g_bridge_current_module = h.module;
        g_bridge_current_method = h.method;
        r = handler(env, &h, mctx);
        g_bridge_current = NULL;
        return r;
    }

    return NULL;
}

/* ---- bridge_apply_ops ---- */

void bridge_apply_ops(JNIEnv *env, const uint8_t *ops, size_t len)
{
    unsigned long counts[11];
    int version = -1;
    int rc;
    void (*sink)(const uint8_t *, size_t, void *);
    void *sctx;

    (void)env;
    memset(counts, 0, sizeof(counts));
    rc = wire_count_ops(ops, len, counts, &version);

    LOCK();
    g_batches++;
    if (!rc) {
        int i;
        for (i = 1; i <= 10; i++)
            g_ops_total += counts[i];
        g_version = version;
    }
    sink = g_apply_sink;
    sctx = g_apply_ctx;
    UNLOCK();

    if (rc) {
        fprintf(stderr, "[bridge] applyOps: decode fail version=%d len=%zu\n",
                version, len);
        return;
    }

#ifdef PHOENIX_DEBUG
    fprintf(stderr,
            "[bridge] applyOps: v=%d len=%zu create=%lu update=%lu "
            "children=%lu delete=%lu root=%lu\n",
            version, len, counts[1], counts[2], counts[3],
            counts[4], counts[5]);
#endif

    if (sink)
        sink(ops, len, sctx);
}

/* ---- bridge_log ---- */

void bridge_log(JNIEnv *env, int level, const char *msg)
{
    (void)env;
    fprintf(stderr, "[guest %d] %s\n", level, msg ? msg : "");
}

/* ---- sink setters ---- */

void bridge_set_invoke_sink(jobject (*fn)(JNIEnv *, const FrameHdr *, void *),
                            void *ctx)
{
    LOCK();
    g_invoke_sink = fn;
    g_invoke_ctx = ctx;
    UNLOCK();
}

void bridge_set_apply_sink(void (*fn)(const uint8_t *ops, size_t len, void *ctx),
                           void *ctx)
{
    LOCK();
    g_apply_sink = fn;
    g_apply_ctx = ctx;
    UNLOCK();
}

void bridge_stats(unsigned long *invokes, unsigned long *batches,
                  unsigned long *ops, int *version_seen)
{
    LOCK();
    *invokes = g_invokes;
    *batches = g_batches;
    *ops = g_ops_total;
    *version_seen = g_version;
    UNLOCK();
}

void bridge_init(void)
{
#ifdef _WIN32
    if (!g_cs_init) {
        InitializeCriticalSectionEx(&g_cs, 0, 0);
        g_cs_init = 1;
    }
#endif
    g_invokes = g_batches = g_ops_total = 0;
    g_version = -1;
    g_nmodules = 0;
    g_invoke_sink = NULL;
    g_apply_sink = NULL;
}
