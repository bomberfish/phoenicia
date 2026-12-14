#include "msvc_compat.h"
/*
 * host_motion.c — Drives the guest's own motion engine (see host_motion.h).
 *
 * The engine is reached through the MotionNative / MotionInputNative JNI
 * exports of liblibdiscord_wasm_host.so, which forward to the driver in
 * libapp.so when nativeCreateApp finds one there.  This file is the
 * counterpart of Leyline's oh/b0.java:
 *
 *   in   MOTION ops                      nativeApply(words)
 *        worklet / panWorklet / pinchWorklet props
 *                                        nativeApply([3, view, kind, w0, n-1, w1..])
 *                                        nativeApply([4, view, kind]) to take one away
 *        viewMotion prop                 nativeViewMotion(view, words)
 *        translateX .. opacity props     nativeDeclare(view, 1..7, value)
 *        a view is deleted               nativeDropView(view)
 *        sizes, the clock                nativeSize, nativeSystem
 *   out  nativeTick(dt) every frame the engine wants one: writes for the
 *        view tree, events for the guest, and when to wake it next.
 *
 * The tree feeds this from whatever thread applies ops, possibly while the
 * guest is inside a host call, so everything is queued and reaches the
 * engine on one thread (Android does the same by posting to its main
 * thread).
 *
 * That thread is the engine's own (motion_thread, below), not the guest's.
 * Leyline runs the guest on a thread of its own ("wasm-guest") and steps
 * the engine from Android's main thread, so an animation goes on while the
 * guest works.  Stepped from the guest's tick loop, as it was here, a panel
 * following the finger stood still for as long as the guest took to build
 * the lists the panel uncovers: turns of 20 to 60 ms on the Lumia 1020,
 * with new positions 30 to 60 ms apart whatever the UI thread was doing.
 *
 * The guest is built softfp: float arguments travel in core registers and
 * stack slots.  The entry points are therefore declared with uint32_t in
 * place of float and given the bit patterns.
 */
#include "host_motion.h"
#include "host_events.h"
#include "bridge_jni.h"
#include "../renderer/view_tree.h"
#include "../renderer/azimuth.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

extern void host_log(const char *msg);

/* A named haptic effect, on the phone's motor. */
#ifdef _WIN32
#include "wp_haptics.h"
#define host_haptic(name) wp_haptic(name)
#else
#define host_haptic(name) ((void)(name))
#endif

#ifdef _WIN32
#include <windows.h>
extern void *wp_dlsym(void *handle, const char *name);
#define DL_SYM(h, name) wp_dlsym(h, name)
static CRITICAL_SECTION s_q_cs;
static volatile LONG    s_q_cs_state;   /* 0 none, 1 being made, 2 ready */
static void q_lock(void)
{
    if (s_q_cs_state != 2) {
        if (InterlockedCompareExchange(&s_q_cs_state, 1, 0) == 0) {
            InitializeCriticalSectionEx(&s_q_cs, 0, 0);
            InterlockedExchange(&s_q_cs_state, 2);
        } else {
            while (s_q_cs_state != 2) { /* a few instructions away */ }
        }
    }
    EnterCriticalSection(&s_q_cs);
}
static void q_unlock(void) { LeaveCriticalSection(&s_q_cs); }
static double now_ms(void)
{
    static LARGE_INTEGER freq;
    LARGE_INTEGER t;
    if (!freq.QuadPart) QueryPerformanceFrequency(&freq);
    QueryPerformanceCounter(&t);
    return (double)t.QuadPart * 1000.0 / (double)freq.QuadPart;
}
#else
#include <dlfcn.h>
#include <pthread.h>
#include <time.h>
#define DL_SYM(h, name) dlsym(h, name)
static pthread_mutex_t s_q_mu = PTHREAD_MUTEX_INITIALIZER;
static void q_lock(void)   { pthread_mutex_lock(&s_q_mu); }
static void q_unlock(void) { pthread_mutex_unlock(&s_q_mu); }
static double now_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec * 1000.0 + (double)ts.tv_nsec / 1e6;
}
#endif

/* ---- The engine's entry points (all take JNIEnv*, jclass first) ---- */

typedef jlong     (*fn_create_app)(JNIEnv *, jclass);
typedef jlong     (*fn_create_first)(JNIEnv *, jclass, jint, jstring);
typedef void      (*fn_h_bool)(JNIEnv *, jclass, jlong, jboolean);
typedef void      (*fn_system)(JNIEnv *, jclass, jlong, jint, jint, uint32_t, uint32_t);
typedef void      (*fn_h_ints)(JNIEnv *, jclass, jlong, jintArray);
typedef jintArray (*fn_tick)(JNIEnv *, jclass, jlong, uint32_t, jintArray);
typedef jboolean  (*fn_h_flag)(JNIEnv *, jclass, jlong);
typedef void      (*fn_size)(JNIEnv *, jclass, jlong, jint, uint32_t, uint32_t);
typedef void      (*fn_view_ints)(JNIEnv *, jclass, jlong, jint, jintArray);
typedef void      (*fn_declare)(JNIEnv *, jclass, jlong, jint, jint, uint32_t);
typedef void      (*fn_h_int)(JNIEnv *, jclass, jlong, jint);
typedef void      (*fn_h)(JNIEnv *, jclass, jlong);
typedef void      (*fn_pan)(JNIEnv *, jclass, jlong, jint, jint, jfloatArray);
typedef jboolean  (*fn_slot)(JNIEnv *, jclass, jlong, jint, jfloatArray);

static struct {
    jlong         handle;
    fn_system     system;
    fn_h_ints     apply;
    fn_tick       tick;
    fn_h_flag     wants_frame;
    fn_size       size;
    fn_view_ints  view_motion;
    fn_declare    declare;
    fn_h_int      drop_view;
    fn_h          destroy;
    fn_pan        pan_at;
    fn_slot       slot;         /* PortalNative.nativeSlot */
    jintArray     buf;          /* nativeTick's result buffer, reused */
    int           scheduled;    /* a frame is wanted */
    double        last_ms;      /* when the previous frame ran; 0 after idling */
    double        wake_ms;      /* when the engine asked to be woken; 0 = not */
    unsigned      frames;
    double        busy_ms;      /* the guest sent a command: every frame until then */
    double        slow_next;    /* slowed (nothing it moves can be seen): the next step */
    int           slow;
    int           asleep;       /* stopped until next_ms: tracks it gave are playing */
    int           long_dt;      /* the next step is told all the time that has passed */
} s_m;

/* ---- Tracks the platform is playing (azimuth.cpp) ----
 * Kept here only to know which writes land on one: such a write ends it. */
#define TRACKS_MAX 48
static struct { int32_t view, prop; double end_ms; } s_tracks[TRACKS_MAX];
static unsigned s_track_logs;

static void track_note(int32_t view, int32_t prop, double end_ms)
{
    int i, free_i = -1;
    for (i = 0; i < TRACKS_MAX; i++) {
        if (s_tracks[i].end_ms != 0 && s_tracks[i].view == view && s_tracks[i].prop == prop) { free_i = i; break; }
        if (free_i < 0 && s_tracks[i].end_ms == 0) free_i = i;
    }
    if (free_i < 0) free_i = 0;
    s_tracks[free_i].view = view;
    s_tracks[free_i].prop = prop;
    s_tracks[free_i].end_ms = end_ms;
}

/* A write to (view, prop): 1 if a track was playing there (it is forgotten). */
static int track_written(int32_t view, int32_t prop, double now)
{
    int i, hit = 0;
    for (i = 0; i < TRACKS_MAX; i++) {
        if (s_tracks[i].end_ms == 0) continue;
        if (s_tracks[i].end_ms + 100.0 < now) { s_tracks[i].end_ms = 0; continue; }     /* over */
        if (s_tracks[i].view == view && s_tracks[i].prop == prop) { s_tracks[i].end_ms = 0; hit = 1; }
    }
    return hit;
}

/* While nothing the engine moves can be seen (azimuth.cpp), it is stepped
   this often and not every frame.  Its clock still gets the real time. */
#define SLOW_STEP_MS 250.0
#define BUSY_MS      1000.0

#define MOTION_NS "Java_com_discord_nativeapp_leyline_motion_"

/* 0: the engine writes every animation a frame at a time, as before. */
#ifndef MOTION_OFFLOAD
#ifdef _WIN32
#define MOTION_OFFLOAD 1
#else
#define MOTION_OFFLOAD 0
#endif
#endif

static void *sym(void *lib, const char *cls, const char *name)
{
    char buf[160];
    void *p;
    snprintf(buf, sizeof(buf), MOTION_NS "%s_%s", cls, name);
    p = DL_SYM(lib, buf);
    if (!p) {
        char lb[220];
        snprintf(lb, sizeof(lb), "[motion] missing export %s", buf);
        host_log(lb);
    }
    return p;
}

static uint32_t f_bits(float f)
{
    uint32_t u;
    memcpy(&u, &f, 4);
    return u;
}

/* ---- Queue: what the engine has to be told, in order ----
 * Records are [op, view, a, b, n, n words]. */

enum { Q_APPLY = 1, Q_VIEW_MOTION, Q_DECLARE, Q_DROP, Q_SIZE, Q_PAN, Q_SYSTEM, Q_SLOT };

static int32_t *s_q;
static int32_t  s_q_len, s_q_cap;

void host_motion_wake(void);

static int32_t *q_put(int32_t op, int32_t view, int32_t a, int32_t b, int32_t n)
{
    int32_t need = s_q_len + 5 + (n > 0 ? n : 0);
    int32_t *rec;
    host_motion_wake();         /* the engine's thread takes it at once */
    if (need > s_q_cap) {
        int32_t cap = s_q_cap ? s_q_cap : 4096;
        int32_t *nq;
        while (cap < need) cap *= 2;
        nq = (int32_t *)realloc(s_q, (size_t)cap * sizeof(int32_t));
        if (!nq) return NULL;
        s_q = nq;
        s_q_cap = cap;
    }
    rec = s_q + s_q_len;
    rec[0] = op; rec[1] = view; rec[2] = a; rec[3] = b; rec[4] = n;
    s_q_len = need;
    return rec + 5;
}

static void sink_apply(const int32_t *words, int32_t n)
{
    int32_t *dst;
    if (n <= 0) return;
    q_lock();
    dst = q_put(Q_APPLY, 0, 0, 0, n);
    if (dst) memcpy(dst, words, (size_t)n * sizeof(int32_t));
    q_unlock();
}

static void sink_worklet(int32_t view, int kind, const int32_t *words, int32_t n)
{
    int32_t *dst;
    q_lock();
    if (n <= 0) {
        dst = q_put(Q_APPLY, 0, 0, 0, 3);
        if (dst) { dst[0] = 4; dst[1] = view; dst[2] = kind; }
    } else {
        dst = q_put(Q_APPLY, 0, 0, 0, n + 4);
        if (dst) {
            dst[0] = 3; dst[1] = view; dst[2] = kind;
            dst[3] = words[0];
            dst[4] = n - 1;
            memcpy(dst + 5, words + 1, (size_t)(n - 1) * sizeof(int32_t));
        }
    }
    q_unlock();
}

static void sink_view_motion(int32_t view, const int32_t *words, int32_t n)
{
    int32_t *dst;
    q_lock();
    dst = q_put(Q_VIEW_MOTION, view, 0, 0, n);
    if (dst && n > 0) memcpy(dst, words, (size_t)n * sizeof(int32_t));
    q_unlock();
}

static void sink_declare(int32_t view, int prop, float value)
{
    q_lock();
    q_put(Q_DECLARE, view, prop, (int32_t)f_bits(value), 0);
    q_unlock();
}

static void sink_drop_view(int32_t view)
{
    q_lock();
    q_put(Q_DROP, view, 0, 0, 0);
    q_unlock();
}

void host_motion_size(int32_t view, float w_dp, float h_dp)
{
    q_lock();
    q_put(Q_SIZE, view, (int32_t)f_bits(w_dp), (int32_t)f_bits(h_dp), 0);
    q_unlock();
}

void host_motion_system(int kind, int32_t key, float value)
{
    q_lock();
    q_put(Q_SYSTEM, key, kind, (int32_t)f_bits(value), 0);
    q_unlock();
}

/* Where a portal slot is: x, y, w, h and its corner radius, in dp from the
   top left of the window.  Any thread. */
void host_motion_slot(int32_t slot, const float rect[5])
{
    int32_t *dst;
    q_lock();
    dst = q_put(Q_SLOT, slot, 0, 0, 5);
    if (dst) memcpy(dst, rect, 5 * sizeof(float));
    q_unlock();
}

void host_motion_pan(int32_t view, int state, const float f[11])
{
    int32_t *dst;
    q_lock();
    dst = q_put(Q_PAN, view, state, 0, 11);
    if (dst) memcpy(dst, f, 11 * sizeof(float));
    q_unlock();
}

static const VtMotionSink s_sink = {
    sink_apply, sink_worklet, sink_view_motion, sink_declare, sink_drop_view
};

static jintArray ints_array(JNIEnv *env, const int32_t *words, int32_t n)
{
    jintArray a = (*env)->NewIntArray(env, n);
    if (a && n > 0)
        (*env)->SetIntArrayRegion(env, a, 0, n, (const jint *)words);
    return a;
}

static unsigned s_n_worklet_set, s_n_worklet_gone, s_n_apply, s_n_drop;    /* what the engine has been told */
static int s_last_active, s_last_wants;

/* Hands the queued records to the engine.  Returns how many there were. */
static int q_flush(void)
{
    JNIEnv *env = host_env();
    jclass cls = host_runtime_class();
    int32_t *q, len, i, count = 0;

    q_lock();
    q = s_q; len = s_q_len;
    s_q = NULL; s_q_len = s_q_cap = 0;
    q_unlock();

    /* Something for the engine while it sleeps on its tracks: it is told
       first how long it has slept (kind 65536; Leyline b0.c()). */
    if (len >= 5 && s_m.asleep && s_m.last_ms != 0) {
        float slept = (float)(now_ms() - s_m.last_ms);
        s_m.asleep = 0;
        s_m.system(env, cls, s_m.handle, 65536, 0, f_bits(slept), f_bits(slept));
    }
    for (i = 0; i + 5 <= len; ) {
        const int32_t *r = q + i;
        int32_t n = r[4];
        const int32_t *words = r + 5;
        i += 5 + (n > 0 ? n : 0);
        count++;
        switch (r[0]) {
        case Q_APPLY: {
            jintArray a = ints_array(env, words, n);
            if (n > 0 && words[0] == 3) s_n_worklet_set++;
            else if (n > 0 && words[0] == 4) s_n_worklet_gone++;
            else s_n_apply++;
            if (a) { s_m.apply(env, cls, s_m.handle, a); free(a); }
            break;
        }
        case Q_VIEW_MOTION: {
            jintArray a = n >= 0 ? ints_array(env, words, n) : NULL;
            s_m.view_motion(env, cls, s_m.handle, r[1], a);
            free(a);
            break;
        }
        case Q_DECLARE:
            s_m.declare(env, cls, s_m.handle, r[1], r[2], (uint32_t)r[3]);
            break;
        case Q_DROP:
            s_n_drop++;
            s_m.drop_view(env, cls, s_m.handle, r[1]);
            break;
        case Q_SIZE:
            s_m.size(env, cls, s_m.handle, r[1], (uint32_t)r[2], (uint32_t)r[3]);
            break;
        case Q_SYSTEM:
            s_m.system(env, cls, s_m.handle, r[2], r[1], (uint32_t)r[3], f_bits(0));
            break;
        case Q_PAN:
            if (s_m.pan_at && n == 11) {
                jfloatArray a = (*env)->NewFloatArray(env, 11);
                if (a) {
                    (*env)->SetFloatArrayRegion(env, a, 0, 11, (const jfloat *)words);
                    s_m.pan_at(env, cls, s_m.handle, r[1], r[2], a);
                    free(a);
                }
            }
            break;
        case Q_SLOT:
            if (s_m.slot && n == 5) {
                jfloatArray a = (*env)->NewFloatArray(env, 5);
                if (a) {
                    (*env)->SetFloatArrayRegion(env, a, 0, 5, (const jfloat *)words);
                    if (s_m.slot(env, cls, s_m.handle, r[1], a)) s_m.scheduled = 1;
                    free(a);
                }
            }
            break;
        default:
            break;
        }
    }
    free(q);
    return count;
}

/* ---- One frame ---- */

volatile long g_motion_steps;       /* steps that wrote something (the renderer's slide timing reads it) */

/* The engine's events for the guest: frame {u32 0, 1, 8, i32 count,
   (i32, i32) * count}, as b0.p() builds it and GuestHost.f() sends it. */
static void send_events(const int32_t *pairs, int32_t count)
{
    size_t len = 10 + (size_t)count * 8;
    uint8_t *f = (uint8_t *)calloc(1, len);
    if (!f) return;
    f[4] = 1;
    f[5] = 8;
    memcpy(f + 6, &count, 4);
    memcpy(f + 10, pairs, (size_t)count * 8);
    host_enqueue_frame(f, len);
    free(f);
}

#define AT(i) ((i) >= 0 && (i) < n ? r[(i)] : 0)

/* Reads a nativeTick result (layout from Leyline's overlays/c.java case 3
   and b0.p()).  Returns nonzero if the engine wants the next frame. */
static int take_result(const int32_t *r, int32_t n, int32_t *next_ms)
{
    int32_t i, nlocks, nexits, nrows, wants, off, nwrites, nev, active;
    int32_t nplace, nhap, ntracks, k;
    int logit = s_m.frames < 30 || (s_m.frames % 600) == 0;

    *next_ms = 0;
    if (n < 2) return 0;

    /* header: scroll locks, finished exits, finished rows, flags */
    nlocks = AT(1);
    if (nlocks < 0) return 0;
    i = 2 + nlocks;
    nexits = AT(i);
    if (nexits < 0) return 0;
    i += 1 + nexits;
    nrows = AT(i);
    if (nrows < 0) return 0;
    i += 1 + nrows;
    wants = AT(i) != 0;

    /* writes */
    off = r[0] + 1;
    nwrites = AT(off);
    if (nwrites < 0 || off + 1 + nwrites * 3 > n) return wants;
    i = off + 1;
    if (nwrites > 0) {
#ifdef _WIN32
        /* a write to a channel a track is playing on ends the track (h0.a) */
        {
            double t = now_ms();
            for (k = 0; k < nwrites; k++)
                if (track_written(r[i + k * 3], r[i + k * 3 + 1], t))
                    azimuth_motion_track_cancel(r[i + k * 3], r[i + k * 3 + 1]);
        }
#endif
        /* in order after any batch still waiting; never waits for a render */
        view_tree_motion_writes(r + i, nwrites);
        g_motion_steps++;
        i += nwrites * 3;
#ifdef _WIN32
        azimuth_motion_update();
#endif
    }

    /* events for the guest */
    nev = AT(i);
    i++;
    if (nev < 0 || i + nev * 2 > n) return wants;
    if (nev > 0)
        send_events(r + i, nev);
    i += nev * 2;

    active = AT(i) != 0;
    s_last_active = active;
    s_last_wants = wants;
    nplace = AT(i + 2);                 /* portal placements, 7 words each */
    if (nplace < 0) nplace = 0;
    if (nplace > 0 && i + 3 + nplace * 7 <= n) {
#ifdef _WIN32
        azimuth_portal_placements(r + i + 3, nplace);
#endif
    }
    i += 3 + nplace * 7;
    nhap = AT(i);                       /* haptics: indices into the names of oh/b0.java */
    if (nhap < 0) nhap = 0;
    for (k = 0; k < nhap && i + 1 + k < n; k++) {
        static const char *const names[] = {
            "impactLight", "impactMedium", "impactHeavy", "notificationError", "dragAndDropStart",
            "dragAndDropEnd", "dragAndDropMove", "soft", "selection", "rigid", "notificationSuccess",
            "notificationWarning", "confirm", "reject", "gestureStart", "gestureEnd", "segmentTick",
            "segmentFrequentTick", "toggleOn", "toggleOff", "clockTick", "contextClick",
            "keyboardPress", "keyboardRelease", "keyboardTap", "longPress", "textHandleMove",
            "virtualKey", "virtualKeyRelease", "effectClick", "effectDoubleClick",
            "effectHeavyClick", "effectTick", "threshold"
        };
        int32_t which = AT(i + 1 + k);
        if (which >= 0 && which < (int32_t)(sizeof(names) / sizeof(names[0])))
            host_haptic(names[which]);
    }
    i += 1 + nhap;
    /* r[i]: repeated writes the engine skipped */
    ntracks = AT(i + 1);                /* keyframe tracks for the platform (offload) */
    i += 2;
    {
        /* Each track is view, channel, count and count values 8.33 ms
           apart; after the last comes next_ms, then (if there were tracks)
           a token for the batch and a word of flags per track, then how far
           the engine's clock has fallen behind (Leyline b0.p(); see
           notes/leyline-motion-offload.md). */
        int32_t t0 = i, e, token, x;
        float rewind = 0;
        double now = now_ms();
        if (ntracks < 0) ntracks = 0;
        for (k = 0; k < ntracks && i < n; k++)
            i += AT(i + 2) + 3;
        e = i;
        *next_ms = AT(e);
        token = ntracks > 0 ? AT(e + 1) : 0;
        x = ntracks > 0 ? e + 2 + ntracks : e + 1;
        if (x >= 0 && x < n) memcpy(&rewind, &r[x], 4);
#ifdef _WIN32
        if (rewind > 0) {
            azimuth_motion_tracks_rewind(rewind);
            if (s_track_logs < 200) {
                char lb[120];
                s_track_logs++;
                snprintf(lb, sizeof(lb), "[motion] tracks go back %.1f ms", rewind);
                host_log(lb);
            }
        }
        for (k = 0, i = t0; k < ntracks && i + 2 < n; k++) {
            int32_t view = r[i], prop = r[i + 1], count = r[i + 2];
            int32_t flags = AT(e + 2 + k);
            if (count > 0 && i + 3 + count <= n) {
                track_note(view, prop, now + (count - 1) * 8.333333);
                azimuth_motion_track(view, prop, flags, (const float *)(r + i + 3), count, now);
            }
            i += 3 + (count > 0 ? count : 0);
        }
        if (ntracks > 0) {
            if (s_track_logs < 200) {
                char lb[160];
                s_track_logs++;
                snprintf(lb, sizeof(lb), "[motion] frame %u: %d tracks, token %d, next in %d ms, active=%d wants=%d",
                         s_m.frames, (int)ntracks, (int)token, (int)*next_ms, (int)active, (int)wants);
                host_log(lb);
            }
            /* the batch has begun: the engine is told, as Leyline tells it
               when the result did not come from a frame of the screen
               (kind 18: token, how late in engine time, how late in real) */
            if (token != 0)
                s_m.system(host_env(), host_runtime_class(), s_m.handle, 18, token, f_bits(0), f_bits(0));
        }
#endif
        i = e;
    }

    if (logit || nexits || nrows || nplace || ntracks) {
        char lb[240];
        snprintf(lb, sizeof(lb),
                 "[motion] frame %u: writes=%d events=%d active=%d wants=%d next=%dms"
                 " locks=%d exits=%d rows=%d placements=%d tracks=%d",
                 s_m.frames, (int)nwrites, (int)nev, (int)active, (int)wants, (int)*next_ms,
                 (int)nlocks, (int)nexits, (int)nrows, (int)nplace, (int)ntracks);
        host_log(lb);
    }
    return active || wants;
}

static void motion_frame(void)
{
    JNIEnv *env;
    jclass cls;
    jintArray res;
    double now, real;
    float dt;
    int32_t n, next_ms = 0;
    int more;

    if (!s_m.handle)
        return;
    now = now_ms();
    if (q_flush() > 0) {
        s_m.scheduled = 1;
        s_m.busy_ms = now + BUSY_MS;        /* the guest is at something */
    }
    if (!s_m.scheduled) {
        if (s_m.wake_ms == 0 || now < s_m.wake_ms)
            return;
    }
#ifdef _WIN32
    /* an animation that runs where nobody sees it: a few steps a second */
    if (now >= s_m.busy_ms && azimuth_motion_unseen()) {
        s_m.slow = 1;
        if (now < s_m.slow_next)
            return;
        s_m.slow_next = now + SLOW_STEP_MS;
    } else {
        s_m.slow = 0;
    }
#endif
    s_m.wake_ms = 0;

    env = host_env();
    cls = host_runtime_class();

    /* the step: the time since the last frame, or one 60 Hz frame when the
       engine was idle; what a long stall adds goes in as clock time only */
    real = s_m.last_ms != 0 ? now - s_m.last_ms : 0;
    dt = s_m.last_ms != 0 ? (float)real : 16.666666f;
    /* waking from a sleep on its tracks, the step is all the time that has
       passed: the engine's clock must come out where the tracks ended
       (Leyline keeps its last frame time across that sleep) */
    if (dt > 64.0f && !s_m.long_dt) dt = 64.0f;
    if (dt < 1.0f) dt = 1.0f;
    s_m.long_dt = 0;
    s_m.asleep = 0;
    if (real > dt)
        s_m.system(env, cls, s_m.handle, 15, 0, f_bits((float)real), f_bits(0));
    s_m.last_ms = now;

    res = s_m.tick(env, cls, s_m.handle, f_bits(dt), s_m.buf);
    s_m.frames++;
    if (!res) {
        s_m.scheduled = 0;
        s_m.last_ms = 0;
        return;
    }
    if (res != s_m.buf) {
        free(s_m.buf);
        s_m.buf = res;
    }
    n = (*env)->GetArrayLength(env, res);
    more = take_result((const int32_t *)(*env)->GetIntArrayElements(env, res, NULL), n, &next_ms);
    if (!more && s_m.wants_frame)
        more = s_m.wants_frame(env, cls, s_m.handle) != 0;
    if (more) {
        s_m.scheduled = 1;
    } else {
        static int s_said;
        if (s_said++ < 40) {
            char lb[200];
            snprintf(lb, sizeof(lb), "[motion] nothing to step after frame %u: active=%d wants=%d next=%d ms; told so far: %u worklets set, %u taken away, %u other ops, %u views dropped",
                     s_m.frames, s_last_active, s_last_wants, (int)next_ms,
                     s_n_worklet_set, s_n_worklet_gone, s_n_apply, s_n_drop);
            host_log(lb);
        }
        s_m.scheduled = 0;
        if (next_ms > 0) {
            /* asleep until its tracks are over: the clock is kept */
            s_m.asleep = 1;
            s_m.long_dt = 1;
        } else {
            s_m.last_ms = 0;
        }
        s_m.wake_ms = next_ms > 0 ? now + next_ms : 0;
    }
}

/* The engine has frames to step (an animation is running). */
int host_motion_animating(void)
{
    return s_m.handle && s_m.scheduled && !s_m.slow;
}

/* ---- Start / stop ---- */

static void motion_teardown(void);

static int motion_start(void *host_lib)
{
    JNIEnv *env = host_env();
    jclass cls = host_runtime_class();
    fn_create_app   create_app;
    fn_create_first create_first;
    fn_h_bool       set_reduced;
    jlong h = 0;
    char lb[160];

    if (!host_lib || s_m.handle)
        return -1;

    create_app    = (fn_create_app)sym(host_lib, "MotionNative", "nativeCreateApp");
    create_first  = (fn_create_first)sym(host_lib, "MotionNative", "nativeCreateNativeFirst");
    set_reduced   = (fn_h_bool)sym(host_lib, "MotionInputNative", "nativeSetReduced");
    s_m.system      = (fn_system)sym(host_lib, "MotionInputNative", "nativeSystem");
    s_m.apply       = (fn_h_ints)sym(host_lib, "MotionNative", "nativeApply");
    s_m.tick        = (fn_tick)sym(host_lib, "MotionNative", "nativeTick");
    s_m.wants_frame = (fn_h_flag)sym(host_lib, "MotionNative", "nativeWantsFrame");
    s_m.size        = (fn_size)sym(host_lib, "MotionInputNative", "nativeSize");
    s_m.view_motion = (fn_view_ints)sym(host_lib, "MotionInputNative", "nativeViewMotion");
    s_m.declare     = (fn_declare)sym(host_lib, "MotionInputNative", "nativeDeclare");
    s_m.drop_view   = (fn_h_int)sym(host_lib, "MotionNative", "nativeDropView");
    s_m.destroy     = (fn_h)sym(host_lib, "MotionNative", "nativeDestroy");
    s_m.pan_at      = (fn_pan)sym(host_lib, "MotionNative", "nativePanAt");
    s_m.slot        = (fn_slot)sym(host_lib, "PortalNative", "nativeSlot");
    if (!create_first || !set_reduced || !s_m.system || !s_m.apply || !s_m.tick ||
        !s_m.size || !s_m.view_motion || !s_m.declare || !s_m.drop_view) {
        motion_teardown();
        return -1;
    }

    /* b0.e(): the driver in the app library if it has one, else the host's */
    if (create_app)
        h = create_app(env, cls);
    if (h) {
        host_log("[motion] worklet driver in the app library");
    } else {
        host_log("[motion] worklet driver in the host library");
        h = create_first(env, cls, 0, NULL);
    }
    if (!h) {
        host_log("[motion] no worklet driver");
        motion_teardown();
        return -1;
    }

    set_reduced(env, cls, h, 0);
    s_m.system(env, cls, h, 9, 0, f_bits(2.0f), f_bits(0));     /* density */
    s_m.system(env, cls, h, 22, 0, f_bits(1.0f), f_bits(0));
    /* platform offload: animations the engine knows the whole course of
       come as tracks, which run as storyboards on XAML's compositor */
    s_m.system(env, cls, h, 10, 0, f_bits(MOTION_OFFLOAD ? 1.0f : 0.0f), f_bits(0));
    /* the keyboard: height 0, closed, at rest, target 0 */
    s_m.system(env, cls, h, 1, 0, f_bits(0), f_bits(0));
    s_m.system(env, cls, h, 6, 0, f_bits(0), f_bits(0));
    s_m.system(env, cls, h, 14, 0, f_bits(1.0f), f_bits(0));
    s_m.system(env, cls, h, 17, 0, f_bits(0), f_bits(0));

    s_m.buf = (*env)->NewIntArray(env, 256);
    s_m.handle = h;
    s_m.scheduled = 1;
    snprintf(lb, sizeof(lb), "[motion] engine up, handle=%08x:%08x",
             (unsigned)((uint64_t)h >> 32), (unsigned)(uint64_t)h);
    host_log(lb);
    return 0;
}

void host_motion_install(void)
{
    view_tree_set_motion_sink(&s_sink);
}

static void motion_teardown(void)
{
    view_tree_set_motion_sink(NULL);
    if (s_m.handle && s_m.destroy)
        s_m.destroy(host_env(), host_runtime_class(), s_m.handle);
    free(s_m.buf);
    memset(&s_m, 0, sizeof(s_m));
    q_lock();
    free(s_q);
    s_q = NULL;
    s_q_len = s_q_cap = 0;
    q_unlock();
}

/* ---- The engine's thread ----
 * It makes the engine, steps it and takes it down: every call into the
 * engine comes from here.  It wakes on a frame from the screen (while the
 * engine animates the renderer listens for them), on anything queued for
 * the engine, and otherwise when the engine asked to be woken. */
/* 0 steps the engine from the guest's tick loop, as before: to compare. */
#ifndef MOTION_OWN_THREAD
#define MOTION_OWN_THREAD 1
#endif
#if defined(_WIN32) && MOTION_OWN_THREAD
/* guest code does not probe its stack: all of it is committed, as for the
   guest's own thread (CreateThread's size is the commit size) */
#define MOTION_STACK (2u * 1024u * 1024u)

extern void azimuth_engine_animating(int on);      /* azimuth.cpp: listen for the screen's frames */

static HANDLE s_mt_wake, s_mt_ready, s_mt_thread;
static volatile LONG s_mt_stop, s_mt_loops;
static void *s_mt_lib;
static int s_mt_result;

void host_motion_wake(void)
{
    HANDLE e = s_mt_wake;
    if (e) SetEvent(e);
}

static DWORD WINAPI motion_thread(LPVOID p)
{
    int animating = -1;
    (void)p;
    s_mt_result = motion_start(s_mt_lib);
    SetEvent(s_mt_ready);
    if (s_mt_result != 0) return 0;
    host_log("[motion] the engine is stepped on a thread of its own");
    while (!s_mt_stop) {
        int a = host_motion_animating();
        DWORD wait = 50;
        static double s_said;
        InterlockedIncrement(&s_mt_loops);
        if (now_ms() - s_said > 10000.0) {
            char lb[160];
            s_said = now_ms();
            snprintf(lb, sizeof(lb), "[motion] thread: %u frames, scheduled=%d slow=%d, wake in %d ms; %u worklets set, %u taken away, %u other ops, %u views dropped",
                     s_m.frames, s_m.scheduled, s_m.slow, s_m.wake_ms != 0 ? (int)(s_m.wake_ms - s_said) : -1,
                     s_n_worklet_set, s_n_worklet_gone, s_n_apply, s_n_drop);
            host_log(lb);
        }
        if (a != animating) { animating = a; azimuth_engine_animating(a); }
        if (a) {
            wait = 20;          /* the screen's frames; this if the UI thread composes none */
        } else if (s_m.wake_ms != 0) {
            double left = s_m.wake_ms - now_ms();
            wait = left < 1 ? 1 : left > 50 ? 50 : (DWORD)left;
        }
        WaitForSingleObjectEx(s_mt_wake, wait, FALSE);
        if (s_mt_stop) break;
        motion_frame();
    }
    if (s_m.handle && s_m.destroy)
        s_m.destroy(host_env(), host_runtime_class(), s_m.handle);
    s_m.handle = 0;
    return 0;
}

int host_motion_start(void *host_lib)
{
    if (!host_lib || s_mt_thread) return -1;
    s_mt_lib = host_lib;
    InterlockedExchange(&s_mt_stop, 0);
    if (!s_mt_wake) s_mt_wake = CreateEventEx(NULL, NULL, 0, EVENT_ALL_ACCESS);
    if (!s_mt_ready) s_mt_ready = CreateEventEx(NULL, NULL, 0, EVENT_ALL_ACCESS);
    s_mt_thread = CreateThread(NULL, MOTION_STACK, motion_thread, NULL, 0, NULL);
    if (!s_mt_thread) return -1;
    WaitForSingleObjectEx(s_mt_ready, INFINITE, FALSE);
    if (s_mt_result != 0) {
        WaitForSingleObjectEx(s_mt_thread, INFINITE, FALSE);
        CloseHandle(s_mt_thread);
        s_mt_thread = NULL;
    }
    return s_mt_result;
}

/* Every few seconds, from the tick loop's watch: is the engine's thread
   going round?  Stuck inside the engine, it says where. */
void host_motion_watch(void)
{
    extern void elf_log_thread_sample(HANDLE th, const char *label);
    static LONG last = -1;
    static int reports;
    LONG now = s_mt_loops;
    if (!s_mt_thread || s_mt_stop) return;
    if (now == last) {
        if (reports++ < 4) {
            host_log("[motion] the engine's thread has not come round in three seconds");
            elf_log_thread_sample(s_mt_thread, "motion thread");
        }
    } else if (reports) {
        host_log("[motion] the engine's thread is going round again");
        reports = 0;
    }
    last = now;
}

/* The guest's tick loop still calls this: there is nothing left for it to do. */
void host_motion_frame(void)
{
}

void host_motion_stop(void)
{
    if (s_mt_thread) {
        InterlockedExchange(&s_mt_stop, 1);
        host_motion_wake();
        WaitForSingleObjectEx(s_mt_thread, 3000, FALSE);
        CloseHandle(s_mt_thread);
        s_mt_thread = NULL;
    }
    motion_teardown();
}
#else
void host_motion_wake(void) { }
void host_motion_watch(void) { }
int host_motion_start(void *host_lib) { return motion_start(host_lib); }
void host_motion_frame(void)
{
#ifdef _WIN32
    extern void azimuth_engine_animating(int on);
    static int s_animating = -1;
    int a;
#endif
    motion_frame();
#ifdef _WIN32
    a = host_motion_animating();
    if (a != s_animating) { s_animating = a; azimuth_engine_animating(a); }
#endif
}
void host_motion_stop(void) { motion_teardown(); }
#endif
