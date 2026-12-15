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
 * dependency chain (borg_dlopen handles NEEDED transitively on real ARM;
 * on WP8.1 our ELF loader must do the same).
 *
 * Entry points use leyline_bridge naming (current APK), with fallback to
 * the older bridge naming:
 *   Java_com_discord_nativeapp_{leyline_,}bridge_WasmRuntime_native*
 */
#include "guest_runtime.h"
#include "bridge.h"
#include "bridge_jni.h"
#include "guest_check.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

extern void host_log(const char *msg);

/* Platform-specific dynamic loader */
#ifdef _WIN32
#include <windows.h>
/* On WP8.1, our borg/borg_loader.c provides these */
extern void *wp_load_elf(const char *path);
extern void *wp_dlsym(void *handle, const char *name);
extern int elf_module_range(const char *name, uintptr_t *base, size_t *size);
extern void *wp_dlsym_suffix(void *handle, const char *suffix, const char **found);
#define DL_OPEN(path)      wp_load_elf(path)
#define DL_SYM(h, name)    wp_dlsym(h, name)
#define DL_ERROR()          "load failed"
#else
/* dev builds: use borg-translation or system dlopen */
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
    sym = DL_SYM(lib, buf);
    if (sym) return sym;
#ifdef _WIN32
    /* a build that moves WasmRuntime to another Java package */
    {
        const char *found = NULL;
        snprintf(buf, sizeof(buf), "_WasmRuntime_%s", suffix);
        sym = wp_dlsym_suffix(lib, buf, &found);
        if (sym) {
            char lb[300];
            snprintf(lb, sizeof(lb), "[guest] %s found as %s", suffix, found);
            host_log(lb);
            return sym;
        }
    }
#endif
    /* a build that registers its natives instead of exporting them */
    sym = host_jni_registered(suffix);
    if (sym) {
        snprintf(buf, sizeof(buf), "[guest] %s found among the registered natives", suffix);
        host_log(buf);
    }
    return sym;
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

    {
        char logbuf[600];
        snprintf(logbuf, sizeof(logbuf), "[guest] loading host lib: %s", so_path);
        host_log(logbuf);
    }
    rt->host_lib = DL_OPEN(so_path);
    if (!rt->host_lib) {
        host_log("[guest] LINK-FAIL (host): load failed");
        return -1;
    }
    host_log("[guest] host LINK-OK");


    /*
     * Step 2: Resolve JNI_OnLoad. Try the host lib first; if not there,
     * load libapp.so from the same directory (it exports JNI_OnLoad).
     */
    onload = (fn_onload)DL_SYM(rt->host_lib, "JNI_OnLoad");
    if (!onload) {
        derive_app_path(so_path, app_path, sizeof(app_path));
        {
            char logbuf[600];
            snprintf(logbuf, sizeof(logbuf),
                     "[guest] JNI_OnLoad not in host, loading app: %s", app_path);
            host_log(logbuf);
        }
        rt->app_lib = DL_OPEN(app_path);
        if (!rt->app_lib) {
            host_log("[guest] LINK-FAIL (app): load failed");
            return -1;
        }
        host_log("[guest] app LINK-OK");
        onload = (fn_onload)DL_SYM(rt->app_lib, "JNI_OnLoad");
    }

    if (!onload) {
        host_log("[guest] LINK-FAIL: JNI_OnLoad not found in either lib");
        return -1;
    }

    host_log("[guest] calling JNI_OnLoad");
    version = onload(host_vm(), NULL);
    {
        char logbuf[128];
        snprintf(logbuf, sizeof(logbuf), "[guest] ONLOAD: version=0x%x", (unsigned)version);
        host_log(logbuf);
    }
    if (version < 0) return -1;

    /* Resolve WasmRuntime entry points from the host lib, once JNI_OnLoad
       has run: a build may register them rather than export them */
    create       = (fn_create)resolve_entry(rt->host_lib, "nativeCreateLinked");
    start        = (fn_start)resolve_entry(rt->host_lib, "nativeStart");
    rt->dispatch = (fn_dispatch)resolve_entry(rt->host_lib, "nativeDispatch");
    rt->destroy  = (fn_destroy)resolve_entry(rt->host_lib, "nativeDestroy");

    if (!create || !start || !rt->dispatch || !rt->destroy) {
        char logbuf[256];
        snprintf(logbuf, sizeof(logbuf),
                 "[guest] LINK-FAIL: entry missing c=%p s=%p d=%p D=%p",
                 (void*)create, (void*)start,
                 (void*)rt->dispatch, (void*)rt->destroy);
        host_log(logbuf);
        return -1;
    }
    host_log("[guest] WasmRuntime symbols resolved");

#ifdef _WIN32
    /* libapp.so is in memory now: check that its wire tables are the ones
       the host's numbers were written against (guest_check.c) */
    {
        uintptr_t base;
        size_t size;
        if (elf_module_range("libapp.so", &base, &size))
            guest_check_tables((const uint8_t *)base, size, (uint32_t)base);
        else
            host_log("[schema] libapp.so is not loaded: the host's numbers are not checked");
    }
#endif

    /*
     * On Android, Kotlin's AppLibrary loads lib/<abi>/libapp.so and then
     * tells the host library about it through AppLibrary.nativeLoaded(path).
     * The host dlopen()s that path itself (our loader hands back the already
     * loaded image) and binds the ld_* entry points.  Without this call
     * nativeStart fails with "no app library: Kotlin didn't load ...".
     */
    if (rt->app_lib) {
        typedef jobject (*fn_app_loaded)(JNIEnv *, jclass, jstring);
        fn_app_loaded app_loaded = (fn_app_loaded)DL_SYM(rt->host_lib,
            "Java_com_discord_nativeapp_leyline_bridge_AppLibrary_nativeLoaded");
#ifdef _WIN32
        if (!app_loaded) {
            const char *found = NULL;
            app_loaded = (fn_app_loaded)wp_dlsym_suffix(rt->host_lib, "_AppLibrary_nativeLoaded", &found);
            if (app_loaded) {
                char lb[300];
                snprintf(lb, sizeof(lb), "[guest] AppLibrary.nativeLoaded found as %s", found);
                host_log(lb);
            }
        }
#endif
        if (app_loaded) {
            JNIEnv *env = host_env();
            jstring jpath = (*env)->NewStringUTF(env, app_path);
            jobject err;
            host_log("[guest] calling AppLibrary.nativeLoaded");
            err = app_loaded(env, host_runtime_class(), jpath);
            if (err) {
                char logbuf[700];
                const char *msg = (*env)->GetStringUTFChars(env, (jstring)err, NULL);
                snprintf(logbuf, sizeof(logbuf), "[guest] APPLIB: nativeLoaded reported: %s",
                         msg ? msg : "(non-string result)");
                host_log(logbuf);
            } else {
                host_log("[guest] APPLIB: nativeLoaded ok");
            }
        } else {
            host_log("[guest] APPLIB: host has no AppLibrary.nativeLoaded export");
        }
    }

    /* The media engine is in the app library too, and is told of the
       "application" before the guest is made (host_voice.c). */
    {
        extern void host_voice_before_guest(void *app_lib);
        host_voice_before_guest(rt->app_lib);
    }

    /* Hook up the apply-ops sink (renderer) before creating */
    bridge_set_apply_sink(apply_sink, apply_sink_ctx);

    /* nativeCreateLinked(env, cls, bridge_obj) → jlong handle */
    host_log("[guest] calling nativeCreateLinked");
    rt->handle = create(host_env(),
                        host_runtime_class(),
                        host_bridge_obj());
    {
        char logbuf[128];
        snprintf(logbuf, sizeof(logbuf), "[guest] CREATE: handle=%ld", (long)rt->handle);
        host_log(logbuf);
    }
    if (!rt->handle) {
        host_log("[guest] HOST-FAIL: null handle");
        return -1;
    }

    host_log("[guest] calling nativeStart");
    {
        jboolean started;
#ifdef _WIN32
        { extern void elf_watch_begin(const char *); elf_watch_begin("nativeStart"); }
#endif
        started = start(host_env(),
                        host_runtime_class(),
                        rt->handle);
#ifdef _WIN32
        { extern void elf_watch_end(void); elf_watch_end(); }
#endif
        host_log(started ? "[guest] START: ok" : "[guest] START: FAILED");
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

void *guest_runtime_host_lib(const GuestRuntime *rt)
{
    return rt ? rt->host_lib : NULL;
}
