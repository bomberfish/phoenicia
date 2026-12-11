/*
 * guest_runtime.c — Guest .so loader and runtime.
 *
 * Entry points (tries leyline_bridge first, then bridge naming):
 *   Java_com_discord_nativeapp_{leyline_,}bridge_WasmRuntime_nativeCreateLinked
 *   Java_com_discord_nativeapp_{leyline_,}bridge_WasmRuntime_nativeStart
 *   Java_com_discord_nativeapp_{leyline_,}bridge_WasmRuntime_nativeDispatch
 *   Java_com_discord_nativeapp_{leyline_,}bridge_WasmRuntime_nativeDestroy
 *
 * Loading on WP8.1: we use our bionic_loader shim (LoadLibraryExW for
 * the ELF-in-PE wrapper or direct ELF loader). On Linux/macOS dev:
 * use bionic-translation's bionic_dlopen.
 */
#include "guest_runtime.h"
#include "bridge.h"
#include "bridge_jni.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* Platform-specific dynamic loader */
#ifdef _WIN32
#include <windows.h>
/* On WP8.1, our shim/bionic_loader.c provides these */
extern void *wp_load_elf(const char *path);
extern void *wp_dlsym(void *handle, const char *name);
#define DL_OPEN(path)      wp_load_elf(path)
#define DL_SYM(h, name)    wp_dlsym(h, name)
#define DL_ERROR()          "load failed"
#else
/* dev builds: use bionic-translation or system dlopen */
#include <dlfcn.h>
#define DL_OPEN(path)      dlopen(path, RTLD_NOW)
#define DL_SYM(h, name)    dlsym(h, name)
#define DL_ERROR()          dlerror()
#endif

typedef jint     (*fn_onload)(JavaVM *, void *);
typedef jlong    (*fn_create)(JNIEnv *, jclass, jobject);
typedef jboolean (*fn_start)(JNIEnv *, jclass, jlong);
typedef jboolean (*fn_dispatch)(JNIEnv *, jclass, jlong, jbyteArray);
typedef void     (*fn_destroy)(JNIEnv *, jclass, jlong);

/* Try both old (bridge_WasmRuntime) and new (leyline_bridge_WasmRuntime) naming */
static void *resolve_entry(void *lib, const char *suffix)
{
    char buf[256];
    void *sym;
    snprintf(buf, sizeof(buf),
             "Java_com_discord_nativeapp_leyline_bridge_WasmRuntime_%s", suffix);
    sym = DL_SYM(lib, buf);
    if (sym) return sym;
    snprintf(buf, sizeof(buf),
             "Java_com_discord_nativeapp_bridge_WasmRuntime_%s", suffix);
    return DL_SYM(lib, buf);
}

struct GuestRuntime {
    void *lib;
    jlong handle;
    fn_dispatch dispatch;
    fn_destroy  destroy;
};

GuestRuntime *guest_runtime_create(void)
{
    GuestRuntime *rt = (GuestRuntime *)calloc(1, sizeof(GuestRuntime));
    return rt;
}

int guest_runtime_start(GuestRuntime *rt, const char *so_path,
                        void (*apply_sink)(const uint8_t *ops, size_t len, void *ctx),
                        void *apply_sink_ctx)
{
    fn_onload  onload;
    fn_create  create;
    fn_start   start;
    jint version;

    if (!rt || !so_path) return -1;

    fprintf(stderr, "[guest] loading: %s\n", so_path);
    rt->lib = DL_OPEN(so_path);
    if (!rt->lib) {
        fprintf(stderr, "[guest] LINK-FAIL: %s\n", DL_ERROR());
        return -1;
    }
    fprintf(stderr, "[guest] LINK-OK\n");

    /* Resolve entry points (try leyline_bridge naming first, fall back to bridge) */
    onload       = (fn_onload)DL_SYM(rt->lib, "JNI_OnLoad");
    create       = (fn_create)resolve_entry(rt->lib, "nativeCreateLinked");
    start        = (fn_start)resolve_entry(rt->lib, "nativeStart");
    rt->dispatch = (fn_dispatch)resolve_entry(rt->lib, "nativeDispatch");
    rt->destroy  = (fn_destroy)resolve_entry(rt->lib, "nativeDestroy");

    if (!onload || !create || !start || !rt->dispatch || !rt->destroy) {
        fprintf(stderr, "[guest] LINK-FAIL: entry point missing "
                "(onload=%p create=%p start=%p dispatch=%p destroy=%p)\n",
                (void*)onload, (void*)create, (void*)start,
                (void*)rt->dispatch, (void*)rt->destroy);
        return -1;
    }

    /* JNI_OnLoad */
    version = onload(host_vm(), NULL);
    fprintf(stderr, "[guest] ONLOAD: version=0x%x\n", (unsigned)version);
    if (version < 0) return -1;

    /* Hook up the apply-ops sink (renderer) before creating */
    bridge_set_apply_sink(apply_sink, apply_sink_ctx);

    /* nativeCreateLinked(env, cls, bridge_obj) → jlong handle */
    rt->handle = create(host_env(),
                        host_runtime_class(),
                        host_bridge_obj());
    fprintf(stderr, "[guest] CREATE: handle=%ld\n", (long)rt->handle);
    if (!rt->handle) {
        fprintf(stderr, "[guest] HOST-FAIL: null handle\n");
        return -1;
    }

    /* nativeStart(env, cls, handle) → bool */
    {
        jboolean started = start(host_env(),
                                 host_runtime_class(),
                                 rt->handle);
        fprintf(stderr, "[guest] START: %s\n", started ? "ok" : "FAILED");
        if (!started) return -1;
    }

    return 0;
}

int guest_runtime_dispatch(GuestRuntime *rt, const uint8_t *frame, size_t len)
{
    JNIEnv *env;
    jbyteArray array;
    jboolean accepted;

    if (!rt || !rt->handle || !rt->dispatch) return 0;

    env = host_env();
    array = (*env)->NewByteArray(env, (jsize)len);
    if (!array) return 0;
    (*env)->SetByteArrayRegion(env, array, 0, (jsize)len, (const jbyte *)frame);

    accepted = rt->dispatch(env, host_runtime_class(), rt->handle, array);
    free(array); /* GenArray is heap-allocated */
    return accepted ? 1 : 0;
}

int guest_runtime_tick(GuestRuntime *rt)
{
    static const uint8_t tick_frame[] = {0, 0, 0, 0, 1, 7};
    return guest_runtime_dispatch(rt, tick_frame, sizeof(tick_frame));
}

void guest_runtime_destroy(GuestRuntime *rt)
{
    if (!rt) return;
    if (rt->handle && rt->destroy) {
        rt->destroy(host_env(),
                    host_runtime_class(),
                    rt->handle);
        rt->handle = 0;
    }
    bridge_set_apply_sink(NULL, NULL);
    free(rt);
}

jlong guest_runtime_handle(const GuestRuntime *rt)
{
    return rt ? rt->handle : 0;
}
