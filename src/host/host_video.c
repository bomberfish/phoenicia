#include "msvc_compat.h"
/*
 * host_video.c - the media engine's video tiles, as Leyline's Android host
 * keeps them (com.discord.media.VideoTiles, voice/a6, voice/i5).
 *
 * The engine draws remote video (and the camera's self-view) into tiles.  A
 * tile is the engine's object for one video view on screen: Azimuth makes
 * one for each node of kind "video", binds it to the node's streamId and
 * gives it a Surface.  Here the Surface is a window of borg's
 * (borg_video_window_new) over a WpVideoView, so a decoder the engine moves
 * onto it shows its frames straight in the view's SwapChainPanel.
 *
 * What the host owes the engine besides, from its events:
 *   video_demand {source, wanted}  -> engine op set_video_sink {stream_id,
 *                                     enabled}: the stream is decoded for a
 *                                     tile only when the host asks for it;
 *                                     re-sent whenever the engine starts
 *   host {state, app}              -> render rules (until the engine sends
 *                                     its own, video_presence) and whether
 *                                     the engine runs
 *   video_presence                 -> render rules, as they are
 *   video_keyframe {source}        -> nativeRequestKeyframe
 *   video_tile {tile, type, ...}   -> the view's videoSize / firstFrame
 *
 * Calls into the engine from Azimuth and the demand-driven ops go through
 * one thread of their own, in order (as Android's executors do): the UI
 * thread must not run the guest's code (see host_voice_on_guest_stack).
 */
#include "bridge_jni.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>

extern void host_log(const char *msg);
extern void *host_voice_app_lib(void);
extern void *host_voice_native(const char *name);
extern jlong host_voice_engine_handle(void);
extern const char *host_voice_engine_op(const char *op);
extern void host_video_view_event(int32_t node_id, int first_frame, int width, int height);

#ifdef _WIN32
#include <windows.h>
extern void *wp_dlsym(void *handle, const char *name);
extern void borg_video_window_release(void *w);
extern void borg_video_frames_target(const char *stream, void *window, int on);

typedef jlong    (*fn_j_o)(JNIEnv *, jclass, jobject);
typedef jint     (*fn_i_jj)(JNIEnv *, jclass, jlong, jlong);
typedef void     (*fn_v_jz)(JNIEnv *, jclass, jlong, jboolean);
typedef jint     (*fn_i_js)(JNIEnv *, jclass, jlong, jstring);
typedef jstring  (*fn_s_j)(JNIEnv *, jclass, jlong);
typedef jlong    (*fn_j_ji)(JNIEnv *, jclass, jlong, jint);
typedef jint     (*fn_i_jjsz)(JNIEnv *, jclass, jlong, jlong, jstring, jboolean);
typedef void     (*fn_v_jj)(JNIEnv *, jclass, jlong, jlong);
typedef jboolean (*fn_z_jjo)(JNIEnv *, jclass, jlong, jlong, jobject);
/* floats go in core registers: the guest is built soft-float */
typedef void     (*fn_v_jjff)(JNIEnv *, jclass, jlong, jlong, uint32_t, uint32_t);
typedef jint     (*fn_i_jjz)(JNIEnv *, jclass, jlong, jlong, jboolean);
typedef void     (*fn_v_jjz)(JNIEnv *, jclass, jlong, jlong, jboolean);
typedef void     (*fn_v_jjii)(JNIEnv *, jclass, jlong, jlong, jint, jint);

static void say(const char *fmt, ...)
{
    char lb[400];
    va_list ap;
    va_start(ap, fmt);
    _vsnprintf(lb, sizeof(lb), fmt, ap);
    va_end(ap);
    lb[sizeof(lb) - 1] = 0;
    host_log(lb);
}

static void *tiles_native(const char *name)
{
    char sym[160];
    void *fn;
    void *lib = host_voice_app_lib();
    if (!lib) return NULL;
    snprintf(sym, sizeof(sym), "Java_com_discord_media_VideoTiles_%s", name);
    fn = wp_dlsym(lib, sym);
    if (!fn) say("[video] the app library has no VideoTiles.%s", name);
    return fn;
}

static jclass tiles_class(JNIEnv *env) { return (*env)->FindClass(env, "com/discord/media/VideoTiles"); }
static jclass media_class(JNIEnv *env) { return (*env)->FindClass(env, "com/discord/media/MobileMediaHost"); }

static uint32_t fbits(float f) { uint32_t u; memcpy(&u, &f, 4); return u; }

/* ---- state ---- */

struct HostTile {
    struct HostTile *next;
    int32_t node;
    jlong handle;             /* the engine's tile; 0 until made */
    void *window;             /* borg's window, passed as the tile's Surface */
    int fit, mirror, visible;
    float vw, vh;             /* the view, in pixels */
    int bw, bh;               /* the window's buffers, as told */
    char *stream;
    int told_size, told_first;
};
typedef struct HostTile HostTile;

#define MAX_WANTED 16

static struct {
    CRITICAL_SECTION lock;
    CONDITION_VARIABLE cv;
    int ready;
    HANDLE worker;
    jlong tiles;              /* VideoTiles; 0: none */
    int running;              /* the engine said state "running" */
    int presence_seen;        /* the engine has sent its own render rules */
    char *wanted[MAX_WANTED]; /* streams a tile wants */
    HostTile *list;
    struct Job *head, *tail;
    int logged;
} T;

enum { J_SINK, J_KEYFRAME, J_TILE_NEW, J_TILE_BIND, J_TILE_VIEW, J_TILE_FREE };

typedef struct Job {
    struct Job *next;
    int op;
    HostTile *t;
    char *s;
    int a, b, c;
    float f1, f2;
} Job;

static void lock(void) { EnterCriticalSection(&T.lock); }
static void unlock(void) { LeaveCriticalSection(&T.lock); }

static void job_run(Job *j);

static DWORD WINAPI worker_main(LPVOID unused)
{
    (void)unused;
    for (;;) {
        Job *j;
        lock();
        while (!T.head) SleepConditionVariableCS(&T.cv, &T.lock, INFINITE);
        j = T.head;
        T.head = j->next;
        if (!T.head) T.tail = NULL;
        unlock();
        job_run(j);
        free(j->s);
        free(j);
    }
    return 0;
}

static void init_once(void)
{
    static volatile LONG s_once;
    if (InterlockedCompareExchange(&s_once, 1, 0) == 0) {
        InitializeCriticalSectionEx(&T.lock, 0, 0);
        InitializeConditionVariable(&T.cv);
        /* the guest's code wants a deep stack, committed */
        T.worker = CreateThread(NULL, 2 * 1024 * 1024, worker_main, NULL, 0, NULL);
        T.ready = 1;
    }
    while (!T.ready) Sleep(0);
}

static void post(int op, HostTile *t, const char *s, int a, int b, int c, float f1, float f2)
{
    Job *j = (Job *)calloc(1, sizeof(Job));
    if (!j) return;
    init_once();
    j->op = op; j->t = t; j->a = a; j->b = b; j->c = c; j->f1 = f1; j->f2 = f2;
    j->s = s ? _strdup(s) : NULL;
    lock();
    if (T.tail) T.tail->next = j; else T.head = j;
    T.tail = j;
    unlock();
    WakeConditionVariable(&T.cv);
}

/* ---- the engine side ---- */

/* Before nativeStart, as Android: the tiles, attached to the engine. */
void host_video_engine_made(jlong engine)
{
    JNIEnv *env = host_env();
    fn_j_o create = (fn_j_o)tiles_native("nativeCreate");
    fn_i_jj attach = (fn_i_jj)tiles_native("nativeAttachHost");
    jlong tiles;
    jint st;
    init_once();
    if (!create || !attach) return;
    tiles = create(env, tiles_class(env), host_listener_obj());
    if (!tiles) { host_log("[video] the engine's video tiles could not be made: no video will be shown"); return; }
    st = attach(env, tiles_class(env), tiles, engine);
    lock();
    T.tiles = tiles;
    unlock();
    say("[video] video tiles made and attached to the engine (%d)", (int)st);
}

static void set_rules(const char *json)
{
    JNIEnv *env = host_env();
    fn_i_js rules = (fn_i_js)tiles_native("nativeSetRenderRules");
    jlong tiles = T.tiles;
    if (rules && tiles) rules(env, tiles_class(env), tiles, (*env)->NewStringUTF(env, json));
}

static void sink(const char *stream, int on)
{
    char op[300];
    const char *answer;
    snprintf(op, sizeof(op), "{\"set_video_sink\":{\"stream_id\":\"%s\",\"enabled\":%s}}", stream, on ? "true" : "false");
    answer = host_voice_engine_op(op);
    say("[video] set_video_sink %s %s -> %.120s", stream, on ? "on" : "off", answer ? answer : "(no engine)");
}

static int json_str(const char *json, const char *key, char *out, size_t cap)
{
    char pat[48];
    const char *p, *end;
    size_t n;
    snprintf(pat, sizeof(pat), "\"%s\"", key);
    p = strstr(json, pat);
    if (!p) return 0;
    p += strlen(pat);
    while (*p == ' ' || *p == ':') p++;
    if (*p != '"') return 0;
    end = strchr(++p, '"');
    if (!end) return 0;
    n = (size_t)(end - p);
    if (n >= cap) n = cap - 1;
    memcpy(out, p, n);
    out[n] = 0;
    return 1;
}

static int json_num(const char *json, const char *key, long long *out)
{
    char pat[48];
    const char *p;
    snprintf(pat, sizeof(pat), "\"%s\"", key);
    p = strstr(json, pat);
    if (!p) return 0;
    p += strlen(pat);
    while (*p == ' ' || *p == ':' || *p == '"') p++;
    if ((*p < '0' || *p > '9') && *p != '-') return 0;
    *out = _strtoi64(p, NULL, 10);
    return 1;
}

static int json_true(const char *json, const char *key)
{
    char pat[48];
    const char *p;
    snprintf(pat, sizeof(pat), "\"%s\"", key);
    p = strstr(json, pat);
    if (!p) return 0;
    p += strlen(pat);
    while (*p == ' ' || *p == ':') p++;
    return strncmp(p, "true", 4) == 0;
}

static void demand(const char *source, int wanted)
{
    int i, slot = -1, have = -1;
    lock();
    for (i = 0; i < MAX_WANTED; i++) {
        if (T.wanted[i] && !strcmp(T.wanted[i], source)) have = i;
        if (!T.wanted[i] && slot < 0) slot = i;
    }
    if (wanted && have < 0 && slot >= 0) {
        T.wanted[slot] = _strdup(source);
        if (T.running) post(J_SINK, NULL, source, 1, 0, 0, 0, 0);
    } else if (!wanted && have >= 0) {
        free(T.wanted[have]);
        T.wanted[have] = NULL;
        if (T.running) post(J_SINK, NULL, source, 0, 0, 0, 0, 0);
    }
    unlock();
}

/* The engine's events that are about video (host_voice.c passes them on).
   On the engine's threads: render rules and the running state are told at
   once, as Android does; anything else goes through the worker. */
void host_video_engine_event(const char *kind, const char *json)
{
    init_once();
    if (!strcmp(kind, "host")) {
        char state[24] = "", app[24] = "";
        int running, was, i;
        JNIEnv *env = host_env();
        fn_v_jz set_running = (fn_v_jz)tiles_native("nativeSetEngineRunning");
        json_str(json, "state", state, sizeof(state));
        json_str(json, "app", app, sizeof(app));
        running = !strcmp(state, "running");
        if (!T.presence_seen) {
            int drawn = !strcmp(app, "foreground") || !strcmp(app, "pip");
            set_rules(drawn ? "{\"decode\":{\"kind\":\"drawn\"},\"render\":{\"kind\":\"drawn\"},\"target\":null}"
                            : "{\"decode\":{\"kind\":\"none\"},\"render\":{\"kind\":\"none\"},\"target\":null}");
        }
        if (set_running && T.tiles) set_running(env, tiles_class(env), T.tiles, running ? JNI_TRUE : JNI_FALSE);
        lock();
        was = T.running;
        T.running = running;
        if (running && !was)
            for (i = 0; i < MAX_WANTED; i++)
                if (T.wanted[i]) post(J_SINK, NULL, T.wanted[i], 1, 0, 0, 0, 0);
        unlock();
    } else if (!strcmp(kind, "video_presence")) {
        T.presence_seen = 1;
        set_rules(json);
    } else if (!strcmp(kind, "video_demand")) {
        char source[160];
        if (T.logged++ < 60) say("[video] engine: %s %.300s", kind, json);
        if (json_str(json, "source", source, sizeof(source))) demand(source, json_true(json, "wanted"));
    } else if (!strcmp(kind, "video_keyframe")) {
        char source[160];
        if (json_str(json, "source", source, sizeof(source)) && source[0] && strcmp(source, "camera"))
            post(J_KEYFRAME, NULL, source, 0, 0, 0, 0, 0);
    } else if (!strcmp(kind, "video_tile") || !strcmp(kind, "video_direct")) {
        long long tile = 0, w = 0, h = 0;
        char type[32] = "";
        HostTile *t;
        int32_t node = 0;
        if (T.logged++ < 60) say("[video] engine: %s %.300s", kind, json);
        json_num(json, "tile", &tile);
        json_str(json, "type", type, sizeof(type));
        lock();
        for (t = T.list; t; t = t->next) if (t->handle && t->handle == (jlong)tile) { node = t->node; break; }
        unlock();
        if (!node) return;
        if (!strcmp(type, "resolution") && json_num(json, "width", &w) && json_num(json, "height", &h))
            host_video_view_event(node, 0, (int)w, (int)h);
        else if (!strcmp(type, "first_frame"))
            host_video_view_event(node, 1, 0, 0);
    } else if (!strcmp(kind, "video_surface")) {
        char stream[160], state[32];
        if (T.logged++ < 60) say("[video] engine: %s %.300s", kind, json);
        if (!json_str(json, "stream_id", stream, sizeof(stream)) || !json_str(json, "state", state, sizeof(state)))
            return;
        if (!strcmp(state, "frames")) {
            /* no decoder window for it (a screen share): its tile takes the
               frames of the decoder that has none */
            HostTile *t;
            void *window = NULL;
            lock();
            for (t = T.list; t; t = t->next)
                if (t->stream && !strcmp(t->stream, stream)) { window = t->window; break; }
            if (window) borg_video_frames_target(stream, window, 1);
            unlock();
        } else if (!strcmp(state, "window") || !strcmp(state, "sink_off") || !strcmp(state, "released")) {
            borg_video_frames_target(stream, NULL, 0);
        }
    }
}

/* ---- tiles, for Azimuth ---- */

static void job_run(Job *j)
{
    JNIEnv *env = host_env();
    HostTile *t = j->t;
    jlong tiles = T.tiles;
    switch (j->op) {
    case J_SINK:
        sink(j->s, j->a);
        return;
    case J_KEYFRAME: {
        fn_i_js kf = (fn_i_js)host_voice_native("nativeRequestKeyframe");
        jlong h = host_voice_engine_handle();
        if (kf && h) kf(env, media_class(env), h, (*env)->NewStringUTF(env, j->s));
        return;
    }
    default:
        break;
    }
    if (!tiles && j->op != J_TILE_FREE) {
        if (j->op == J_TILE_NEW) say("[video] a video view (node %d) without the engine's tiles: it stays black", t->node);
        return;
    }
    switch (j->op) {
    case J_TILE_NEW: {
        fn_j_ji create = (fn_j_ji)tiles_native("nativeVideoTileCreate");
        fn_z_jjo surface = (fn_z_jjo)tiles_native("nativeVideoTileSetSurface");
        jboolean ok = 0;
        if (!create) return;
        t->handle = create(env, tiles_class(env), tiles, t->fit ? 0 : 1);
        if (!t->handle) { say("[video] the engine made no tile for node %d", t->node); return; }
        if (surface) ok = surface(env, tiles_class(env), tiles, t->handle, (jobject)t->window);
        say("[video] tile %lld for node %d (%s), its surface %s", (long long)t->handle, t->node,
            t->fit ? "fit" : "cover", ok ? "taken" : "refused");
        /* what came before the tile existed */
        if (t->stream) {
            fn_i_jjsz bind = (fn_i_jjsz)tiles_native("nativeVideoTileBind");
            if (bind) bind(env, tiles_class(env), tiles, t->handle, (*env)->NewStringUTF(env, t->stream),
                           !strcmp(t->stream, "camera"));
        }
        if (t->vw > 0 && t->vh > 0) {
            fn_v_jjff vs = (fn_v_jjff)tiles_native("nativeVideoTileSetViewSize");
            fn_v_jjii sc = (fn_v_jjii)tiles_native("nativeVideoTileSurfaceChanged");
            if (vs) vs(env, tiles_class(env), tiles, t->handle, fbits(t->vw), fbits(t->vh));
            if (sc) sc(env, tiles_class(env), tiles, t->handle, t->bw, t->bh);
        }
        {
            fn_i_jjz vis = (fn_i_jjz)tiles_native("nativeVideoTileSetVisible");
            if (vis) vis(env, tiles_class(env), tiles, t->handle, t->visible ? JNI_TRUE : JNI_FALSE);
        }
        lock();
        t->next = T.list;
        T.list = t;
        unlock();
        return;
    }
    case J_TILE_BIND: {
        fn_i_jjsz bind = (fn_i_jjsz)tiles_native("nativeVideoTileBind");
        {
            char *old, *now = j->s ? _strdup(j->s) : NULL;
            lock();                 /* the engine's events read it */
            old = t->stream;
            t->stream = now;
            unlock();
            free(old);
        }
        if (!t->handle || !bind) return;
        say("[video] tile %lld shows stream %s", (long long)t->handle, t->stream ? t->stream : "(none)");
        bind(env, tiles_class(env), tiles, t->handle, t->stream ? (*env)->NewStringUTF(env, t->stream) : NULL,
             t->stream && !strcmp(t->stream, "camera"));
        return;
    }
    case J_TILE_VIEW: {
        int changed_view = j->f1 != t->vw || j->f2 != t->vh;
        int changed_vis = j->c != t->visible;
        t->vw = j->f1; t->vh = j->f2;
        t->bw = j->a; t->bh = j->b;
        t->visible = j->c;
        if (!t->handle) return;
        if (changed_view && t->vw > 0 && t->vh > 0) {
            fn_v_jjff vs = (fn_v_jjff)tiles_native("nativeVideoTileSetViewSize");
            fn_v_jjii sc = (fn_v_jjii)tiles_native("nativeVideoTileSurfaceChanged");
            if (vs) vs(env, tiles_class(env), tiles, t->handle, fbits(t->vw), fbits(t->vh));
            if (sc) sc(env, tiles_class(env), tiles, t->handle, t->bw, t->bh);
        }
        if (changed_vis) {
            fn_i_jjz vis = (fn_i_jjz)tiles_native("nativeVideoTileSetVisible");
            if (vis) vis(env, tiles_class(env), tiles, t->handle, t->visible ? JNI_TRUE : JNI_FALSE);
        }
        return;
    }
    case J_TILE_FREE: {
        HostTile **pp;
        lock();
        for (pp = &T.list; *pp; pp = &(*pp)->next) if (*pp == t) { *pp = t->next; break; }
        unlock();
        if (t->handle && tiles) {
            fn_z_jjo surface = (fn_z_jjo)tiles_native("nativeVideoTileSetSurface");
            fn_v_jj destroy = (fn_v_jj)tiles_native("nativeVideoTileDestroy");
            if (surface) surface(env, tiles_class(env), tiles, t->handle, NULL);
            if (destroy) destroy(env, tiles_class(env), tiles, t->handle);
            say("[video] tile %lld (node %d) gone", (long long)t->handle, t->node);
        }
        borg_video_frames_target(NULL, t->window, 0);
        borg_video_window_release(t->window);
        free(t->stream);
        free(t);
        return;
    }
    }
}

/* A video view appeared.  window: borg's, whose reference passes to the tile. */
HostTile *host_video_tile_new(int32_t node, int fit, int mirror, void *window)
{
    HostTile *t = (HostTile *)calloc(1, sizeof(HostTile));
    if (!t) { borg_video_window_release(window); return NULL; }
    t->node = node;
    t->fit = fit;
    t->mirror = mirror;
    t->window = window;
    post(J_TILE_NEW, t, NULL, 0, 0, 0, 0, 0);
    return t;
}

void host_video_tile_bind(HostTile *t, const char *stream)
{
    if (t) post(J_TILE_BIND, t, stream, 0, 0, 0, 0, 0);
}

/* The view's size in pixels and whether it is seen; the window's buffers. */
void host_video_tile_view(HostTile *t, float w, float h, int buf_w, int buf_h, int visible)
{
    if (t) post(J_TILE_VIEW, t, NULL, buf_w, buf_h, visible, w, h);
}

void host_video_tile_free(HostTile *t)
{
    if (t) post(J_TILE_FREE, t, NULL, 0, 0, 0, 0, 0);
}

#else /* !_WIN32 */

void host_video_engine_made(jlong engine) { (void)engine; }
void host_video_engine_event(const char *kind, const char *json) { (void)kind; (void)json; }

#endif
