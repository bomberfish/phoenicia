#include "msvc_compat.h"
/*
 * guest_runtime.c — Guest .so loader and runtime.
 *
 * Load chain: liblibdiscord_wasm_host.so is the entry library. It exports
 * the WasmRuntime JNI symbols (nativeCreateLinked/Start/Dispatch/Destroy).
 * libapp.so (the Phoenix WASM binary) is loaded internally by the host .so
 * during nativeCreateLinked — we do NOT dlopen it ourselves.
 *
 * JNI_OnLoad is exported by libapp.so but resolved through the host .so's
 * dependency chain (bionic_dlopen handles NEEDED transitively on real ARM;
 * on WP8.1 our ELF loader must do the same).
 *
 * Entry points use leyline_bridge naming (current APK), with fallback to
 * the older bridge naming:
 *   Java_com_discord_nativeapp_{leyline_,}bridge_WasmRuntime_native*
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
    void *host_lib;   /* liblibdiscord_wasm_host.so */
    void *app_lib;    /* libapp.so (may be NULL if host loads it internally) */
    jlong handle;
    fn_dispatch dispatch;
    fn_destroy  destroy;
};

GuestRuntime *guest_runtime_create(void)
{
    GuestRuntime *rt = (GuestRuntime *)calloc(1, sizeof(GuestRuntime));
    return rt;
}

/*
 * Derive the libapp.so path from the host .so path.
 * Both live in the same directory (e.g., apk-armeabi/lib/armeabi-v7a/).
 */
static void derive_app_path(const char *host_path, char *buf, size_t bufsz)
{
    const char *fwd = strrchr(host_path, '/');
    const char *bck = strrchr(host_path, '\\');
    const char *slash = (fwd && bck) ? (fwd > bck ? fwd : bck)
                                     : (fwd ? fwd : bck);
    if (slash) {
        size_t dirlen = (size_t)(slash - host_path + 1);
        if (dirlen + 10 < bufsz) {
            memcpy(buf, host_path, dirlen);
            memcpy(buf + dirlen, "libapp.so", 10);
            return;
        }
    }
    snprintf(buf, bufsz, "libapp.so");
}

int guest_runtime_start(GuestRuntime *rt, const char *so_path,
                        void (*apply_sink)(const uint8_t *ops, size_t len, void *ctx),
                        void *apply_sink_ctx)
{
    fn_onload  onload;
    fn_create  create;
    fn_start   start;
    jint version;
    char app_path[512];

    if (!rt || !so_path) return -1;

    /*
     * Step 1: Load liblibdiscord_wasm_host.so — this has all WasmRuntime
     * entry points (nativeCreateLinked/Start/Dispatch/Destroy).
     */
    fprintf(stderr, "[guest] loading host lib: %s\n", so_path);
    rt->host_lib = DL_OPEN(so_path);
    if (!rt->host_lib) {
        fprintf(stderr, "[guest] LINK-FAIL (host): %s\n", DL_ERROR());
        return -1;
    }
    fprintf(stderr, "[guest] host LINK-OK\n");

    /* Resolve WasmRuntime entry points from the host lib */
    create       = (fn_create)resolve_entry(rt->host_lib, "nativeCreateLinked");
    start        = (fn_start)resolve_entry(rt->host_lib, "nativeStart");
    rt->dispatch = (fn_dispatch)resolve_entry(rt->host_lib, "nativeDispatch");
    rt->destroy  = (fn_destroy)resolve_entry(rt->host_lib, "nativeDestroy");

    if (!create || !start || !rt->dispatch || !rt->destroy) {
        fprintf(stderr, "[guest] LINK-FAIL: WasmRuntime entry missing "
                "(create=%p start=%p dispatch=%p destroy=%p)\n",
                (void*)create, (void*)start,
                (void*)rt->dispatch, (void*)rt->destroy);
        return -1;
    }
    fprintf(stderr, "[guest] WasmRuntime symbols resolved\n");

    /*
     * Step 2: Resolve JNI_OnLoad. Try the host lib first; if not there,
     * load libapp.so from the same directory (it exports JNI_OnLoad).
     */
    onload = (fn_onload)DL_SYM(rt->host_lib, "JNI_OnLoad");
    if (!onload) {
        derive_app_path(so_path, app_path, sizeof(app_path));
        fprintf(stderr, "[guest] JNI_OnLoad not in host lib, loading app: %s\n",
                app_path);
        rt->app_lib = DL_OPEN(app_path);
        if (!rt->app_lib) {
            fprintf(stderr, "[guest] LINK-FAIL (app): %s\n", DL_ERROR());
            return -1;
        }
        fprintf(stderr, "[guest] app LINK-OK\n");
        onload = (fn_onload)DL_SYM(rt->app_lib, "JNI_OnLoad");
    }

    if (!onload) {
        fprintf(stderr, "[guest] LINK-FAIL: JNI_OnLoad not found in either lib\n");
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
    /* Note: we don't dlclose the libs — they may have atexit handlers
     * and the process is about to exit anyway. */
    free(rt);
}

jlong guest_runtime_handle(const GuestRuntime *rt)
{
    return rt ? rt->handle : 0;
}
