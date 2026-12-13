#include "msvc_compat.h"
/*
 * host_voice.c — the Voice module (61), and the guest's own media engine.
 *
 * Voice in Leyline is not the host's doing.  The engine ("PhoenixMediaEngine":
 * Opus, echo cancelling, the RTP transport, and DAVE, Discord's end-to-end
 * encryption, with libdave and MLS inside) is part of libapp.so, the same
 * library the guest is in, and on Android the guest drives it in-process
 * ("linked").  The guest speaks to the voice gateway itself, through the
 * host's ordinary WebSocket module.  What is left to a host:
 *
 *   - to make and start the engine, through the JNI functions libapp.so
 *     exports for com.discord.media.MobileMediaHost, in Android's order:
 *       before the guest is made   nativeAbiVersion, nativeInit, nativeRegisterLinked
 *       at the first voice call    nativeCreate(listener), nativeConfigure,
 *                                  nativeStart, nativeUseLinked
 *   - the platform under it: AAudio (borg_aaudio.c over wp_audio.cpp), UDP
 *     sockets and an event loop (borg_net.c, borg_event.c), a folder for
 *     the encryption identity it keeps (borg_io.c);
 *   - the module's calls: what the engine can do (capabilities), the
 *     microphone permission, the audio route, a session's start and end.
 *
 * End-to-end encryption needs nothing more of a host than that, in linked
 * mode: the guest and the engine settle it between them.  Two answers here
 * matter to it all the same.  capabilities.maxDaveProtocolVersion is what
 * the guest offers the voice gateway, so it is asked of the engine and
 * never made up (0 would switch the encryption off without a word); and
 * persistedKeys says the identity key survives a restart, which it does
 * once the engine has its folder.
 *
 * Voice messages, recorded and played, are the same module's and use the
 * same engine: host_voicemsg.c.
 *
 * Not done here: the JSON pipe (connect/op/close and the engine's events
 * back), which Android has as the other transport and does not use: a call
 * of one of those is logged, so that a guest that did not link is seen at
 * once.  Rings and the system's call screen: an app of this kind is not
 * let at them on Windows Phone 8.1, and it is frozen in the background, so
 * a call lives while the app is in front.
 *
 * All of it is behind a switch in Phoenicia's settings, off by default:
 * none of this has run on a phone yet, and with the switch off the module
 * answers nothing, as it did before, and the engine is never touched.
 */
#include "bridge.h"
#include "bridge_jni.h"
#include "bridge_modules.h"
#include "host_events.h"
#include "wire.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

extern void host_log(const char *msg);
extern int phx_setting_voice(void);
extern const char *phoenix_host_data_path(void);

/* host_voicemsg.c: recording and playing voice messages, on the same engine */
extern jobject host_voicemsg_call(JNIEnv *env, const FrameHdr *hdr, const Wv *args);
extern void host_voicemsg_engine_event(const char *kind, const char *json);

/* host_video.c: the engine's video tiles */
extern void host_video_engine_made(jlong engine);
extern void host_video_engine_event(const char *kind, const char *json);

#ifdef _WIN32
#include <windows.h>
extern void *wp_dlsym(void *handle, const char *name);
extern void borg_set_sdk_level(int level);
extern void borg_set_guest_data_dir(const char *utf8_dir);
extern void borg_aaudio_set_speaker(int on);
#else
static void *wp_dlsym(void *h, const char *n) { (void)h; (void)n; return NULL; }
static void borg_set_sdk_level(int l) { (void)l; }
static void borg_set_guest_data_dir(const char *d) { (void)d; }
static void borg_aaudio_set_speaker(int on) { (void)on; }
#endif

/* field ids */
#define K_ERROR      403
#define K_OK         410
#define K_ID         417
#define K_EVENT      443
#define K_KIND       449
#define K_AVAILABLE  485
#define K_GRANTED    489
#define K_SOURCE     579
#define K_CHANNEL    630
#define K_CONN       881
#define K_LISTEN     889
#define K_ROUTE      902
#define K_PENDING    932
#define K_CAUSE      953
#define K_RTTS       2547
#define K_PINGS      2711

#define EV_VOICE        376
#define EV_RTC_LATENCY  2507

/* methods */
#define M_CAPABILITIES   246
#define M_CLOSE          248
#define M_CONNECT        249
#define M_ENGINE         250
#define M_MUTE_STATE     253
#define M_OP             254
#define M_PERMISSION     255
#define M_REQUEST_PERM   266
#define M_RING           268
#define M_SESSION        270
#define M_SET_ROUTE      272
#define M_ROUTE_PICKER   277
#define M_RANK_REGIONS   2920

typedef jint     (*fn_i)(JNIEnv *, jclass);
typedef jboolean (*fn_z)(JNIEnv *, jclass);
typedef jboolean (*fn_z_o)(JNIEnv *, jclass, jobject);
typedef jlong    (*fn_j_o)(JNIEnv *, jclass, jobject);
typedef jstring  (*fn_s_j)(JNIEnv *, jclass, jlong);
typedef jstring  (*fn_s_js)(JNIEnv *, jclass, jlong, jstring);
typedef jboolean (*fn_z_j)(JNIEnv *, jclass, jlong);
typedef jint     (*fn_i_j)(JNIEnv *, jclass, jlong);
typedef jint     (*fn_i_ji)(JNIEnv *, jclass, jlong, jint);
typedef jint     (*fn_i_jz)(JNIEnv *, jclass, jlong, jboolean);
typedef jint     (*fn_i_js)(JNIEnv *, jclass, jlong, jstring);

static struct {
    void  *lib;             /* libapp.so */
    int    on;              /* the switch, as read when the guest was loaded */
    int    usable;          /* the engine's natives are there and of the right version */
    int    tried;           /* the engine was made, or could not be */
    jlong  engine;          /* 0 for none */
    int    linked;          /* the guest's own link to the engine attached */
    int    in_session;
    int    speaker;         /* the route: 1 loudspeaker, 0 earpiece */
    int    told_pipe;       /* the "not served" line was logged */
} V;

/* The engine is made once, by whoever comes first: the thread that starts
   it when the guest first calls the module, or a call that needs it. */
#ifdef _WIN32
static CRITICAL_SECTION s_make_lock;
static int s_make_lock_ready;
#define MAKE_LOCK()   do { if (s_make_lock_ready) EnterCriticalSection(&s_make_lock); } while (0)
#define MAKE_UNLOCK() do { if (s_make_lock_ready) LeaveCriticalSection(&s_make_lock); } while (0)
#else
#define MAKE_LOCK()
#define MAKE_UNLOCK()
#endif

static void say(const char *fmt, long a, long b)
{
    char lb[240];
    snprintf(lb, sizeof(lb), fmt, a, b);
    host_log(lb);
}

static jlong engine(void);

static void *native(const char *name)
{
    char sym[160];
    void *fn;
    if (!V.lib) return NULL;
    snprintf(sym, sizeof(sym), "Java_com_discord_media_MobileMediaHost_%s", name);
    fn = wp_dlsym(V.lib, sym);
    if (!fn) {
        char lb[220];
        snprintf(lb, sizeof(lb), "[voice] the app library has no %s", name);
        host_log(lb);
    }
    return fn;
}

static jclass media_class(JNIEnv *env)
{
    return (*env)->FindClass(env, "com/discord/media/MobileMediaHost");
}

/* ---- events to the guest ---- */

/* @voice with `event` and up to three more text or yes/no fields.  A key
   of 0 ends the list; a value of NULL means the flag after it is the value. */
static void voice_event(const char *event, int k1, const char *s1, int b1,
                        int k2, const char *s2, int b2, int k3, const char *s3, int b3)
{
    WireWriter w;
    uint8_t *args;
    size_t args_len;
    int keys[3], flags[3], i, n = 0;
    const char *strs[3];
    keys[0] = k1; strs[0] = s1; flags[0] = b1;
    keys[1] = k2; strs[1] = s2; flags[1] = b2;
    keys[2] = k3; strs[2] = s3; flags[2] = b3;
    while (n < 3 && keys[n]) n++;

    ww_init(&w);
    ww_object(&w, 1 + n);
    ww_u16(&w, K_EVENT);
    ww_string_c(&w, event);
    for (i = 0; i < n; i++) {
        ww_u16(&w, (uint16_t)keys[i]);
        if (strs[i]) ww_string_c(&w, strs[i]);
        else ww_bool(&w, flags[i]);
    }
    args = ww_take(&w, &args_len);
    if (args) {
        host_send_event(EV_VOICE, args, args_len, NULL, 0);
        free(args);
    }
}

/* Where the sound goes, and where it could: this phone has a loudspeaker
   and an earpiece, and that is all the host can choose between. */
static void route_event(void)
{
    WireWriter w;
    uint8_t *args;
    size_t args_len;
    ww_init(&w);
    ww_object(&w, 3);
    ww_u16(&w, K_EVENT);
    ww_string_c(&w, "route");
    ww_u16(&w, K_ROUTE);
    ww_string_c(&w, V.speaker ? "speaker" : "earpiece");
    ww_u16(&w, K_AVAILABLE);
    ww_u8(&w, 7);
    ww_i32(&w, 2);
    ww_string_c(&w, "speaker");
    ww_string_c(&w, "earpiece");
    args = ww_take(&w, &args_len);
    if (args) {
        host_send_event(EV_VOICE, args, args_len, NULL, 0);
        free(args);
    }
}

/* ---- the engine's listener ---- */

/* "key":"value" or "key":true out of a flat JSON object; enough for the
   two events read here. */
static int json_text(const char *json, const char *key, char *out, size_t cap)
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
    p++;
    end = strchr(p, '"');
    if (!end) return 0;
    n = (size_t)(end - p);
    if (n >= cap) n = cap - 1;
    memcpy(out, p, n);
    out[n] = 0;
    return 1;
}

static int json_flag(const char *json, const char *key)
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

/* Called on the engine's threads.  What an event carries is logged for
   the kinds that are about the engine's own state; the others (the pipe's
   events, levels, video) are logged by kind and size alone. */
static void on_engine_event(const char *kind, const char *json)
{
    char lb[400];
    /* the video tiles' and the engine's state, whatever is logged below */
    if (!strcmp(kind, "host") || !strncmp(kind, "video_", 6))
        host_video_engine_event(kind, json);
    int plain = !strcmp(kind, "linked_media") || !strcmp(kind, "voice_permission") ||
                !strcmp(kind, "audio_restarted") || !strcmp(kind, "host") ||
                !strcmp(kind, "other_audio_ducking") || !strcmp(kind, "effects");
    if (plain) snprintf(lb, sizeof(lb), "[voice] engine: %s %.300s", kind, json);
    else {
        static volatile long s_quiet;
        if (s_quiet > 200) return;
        s_quiet++;
        snprintf(lb, sizeof(lb), "[voice] engine: %s (%u bytes)", kind, (unsigned)strlen(json));
    }
    host_log(lb);

    if (!strcmp(kind, "voice_permission")) {
        char what[32] = "microphone", source[32] = "engine";
        json_text(json, "kind", what, sizeof(what));
        json_text(json, "source", source, sizeof(source));
        voice_event("permission", K_KIND, what, 0, K_GRANTED, NULL, json_flag(json, "granted"),
                    K_SOURCE, source, 0);
    } else if (!strcmp(kind, "audio_restarted")) {
        char cause[48] = "device_rebuilt";
        json_text(json, "cause", cause, sizeof(cause));
        voice_event("audioRestarted", K_CAUSE, cause, 0, 0, NULL, 0, 0, NULL, 0);
    }
    if (!strncmp(kind, "voice_recording_", 16)) {
        host_voicemsg_engine_event(kind, json);
    } else if (!strcmp(kind, "host_event") && !V.told_pipe) {
        V.told_pipe = 1;
        host_log("[voice] the engine is sending the JSON pipe's events: the guest did not link to it, "
                 "and the pipe is not served by this host yet");
    }
}

/* ---- the engine ---- */

static const char *text_of(JNIEnv *env, jstring s)
{
    return s ? (*env)->GetStringUTFChars(env, s, NULL) : NULL;
}

/* An engine op with no answer wanted (the answer is logged if it is an error). */
static void engine_call(const char *op)
{
    JNIEnv *env = host_env();
    fn_s_js call = (fn_s_js)native("nativeCall");
    const char *answer;
    if (!call || !V.engine) return;
    answer = text_of(env, call(env, media_class(env), V.engine, (*env)->NewStringUTF(env, op)));
    if (answer && strstr(answer, "\"code\"")) {
        char lb[300];
        snprintf(lb, sizeof(lb), "[voice] engine op %.60s answered %.200s", op, answer);
        host_log(lb);
    }
}

/* ---- for host_voicemsg.c ---- */

/* An engine op and its answer (JSON text), the engine being made first if
   it has to be; NULL without an engine.  For a thread whose stack is
   committed (see host_voice_on_guest_stack). */
const char *host_voice_engine_op(const char *op)
{
    JNIEnv *env = host_env();
    fn_s_js call = (fn_s_js)native("nativeCall");
    jlong h = engine();
    if (!call || !h) return NULL;
    return text_of(env, call(env, media_class(env), h, (*env)->NewStringUTF(env, op)));
}

/* The engine's functions are there and the switch is on. */
int host_voice_usable(void)
{
    return V.usable;
}

void *host_voice_app_lib(void) { return V.usable ? V.lib : NULL; }
jlong host_voice_engine_handle(void) { return V.engine; }

void *host_voice_native(const char *name)
{
    return V.usable ? native(name) : NULL;
}

/* Runs fn(arg) on a thread fit for the guest's code.  That code is built
   for Linux and does not probe its stack, so on a thread whose stack grows
   a guard page at a time (the UI thread, the thread pool) a big frame
   steps over the guard and the process is gone: such callers send their
   call into the guest's library through here.  wait: until it has run. */
#ifdef _WIN32
typedef struct { void (*fn)(void *); void *arg; } Job;

static DWORD WINAPI job_main(LPVOID p)
{
    Job job = *(Job *)p;
    free(p);
    job.fn(job.arg);
    return 0;
}
#endif

void host_voice_on_guest_stack(void (*fn)(void *), void *arg, int wait)
{
#ifdef _WIN32
    Job *job = (Job *)malloc(sizeof(Job));
    HANDLE t;
    if (!job) return;
    job->fn = fn;
    job->arg = arg;
    t = CreateThread(NULL, 2 * 1024 * 1024, job_main, job, 0, NULL);
    if (!t) {
        free(job);
        return;
    }
    if (wait) WaitForSingleObjectEx(t, INFINITE, FALSE);
    CloseHandle(t);
#else
    (void)wait;
    fn(arg);
#endif
}

/* Before the guest is made, as on Android: the engine is told of the
   "application" and registers itself as the one the guest links to. */
void host_voice_before_guest(void *app_lib)
{
    JNIEnv *env = host_env();
    fn_i abi;
    fn_z_o init;
    fn_z reg;
    int version;

    V.lib = app_lib;
    V.speaker = 1;
#ifdef _WIN32
    if (!s_make_lock_ready) {
        InitializeCriticalSectionEx(&s_make_lock, 0, 0);
        s_make_lock_ready = 1;
    }
#endif
    V.on = phx_setting_voice();
    if (!V.on) {
        host_log("[voice] off (Phoenicia Settings): the media engine is left alone");
        return;
    }
    if (!app_lib) {
        host_log("[voice] no app library to find the media engine in");
        return;
    }
    abi = (fn_i)native("nativeAbiVersion");
    init = (fn_z_o)native("nativeInit");
    reg = (fn_z)native("nativeRegisterLinked");
    if (!abi || !init || !reg) return;
    version = abi(env, media_class(env));
    if (version != 1) {
        say("[voice] the engine's interface is version %ld, not the 1 this host knows", version, 0);
        return;
    }
    /* the engine keeps its encryption identity under the "app's" folder */
    borg_set_guest_data_dir(phoenix_host_data_path());
    host_jni_set_listener(on_engine_event);
    {
        /* in this order */
        int inited = init(env, media_class(env), host_context_obj()) ? 1 : 0;
        int registered = reg(env, media_class(env)) ? 1 : 0;
        say("[voice] engine: init %ld, registered as the guest's linked engine %ld", inited, registered);
    }
    V.usable = 1;
}

static jlong engine_make(void);

/* The engine; 0 if there is none.  It is made when the guest first calls
   the module, on a thread of its own (host_voice_start_engine), as Android
   makes it when its main screen starts: a guest that is linked to the
   engine calls it directly and expects the host's half to be there, and
   asks the host for nothing first.  A call that needs it before then
   makes it there and then. */
static jlong engine(void)
{
    jlong h;
    MAKE_LOCK();
    h = engine_make();
    MAKE_UNLOCK();
    return h;
}

static void engine_job(void *unused)
{
    (void)unused;
    engine();
}

static jlong engine_make(void)
{
    JNIEnv *env = host_env();
    fn_j_o create;
    fn_s_js configure;
    fn_s_j start;
    fn_z_j use_linked;
    const char *err;
    jlong h;

    if (V.engine || V.tried || !V.usable) return V.engine;
    V.tried = 1;
    create = (fn_j_o)native("nativeCreate");
    configure = (fn_s_js)native("nativeConfigure");
    start = (fn_s_j)native("nativeStart");
    use_linked = (fn_z_j)native("nativeUseLinked");
    if (!create || !configure || !start || !use_linked) return 0;

    /* The engine reads the Android version when it opens audio: under 24
       it refuses, under 28 it wants OpenSL ES, which this host has not. */
    borg_set_sdk_level(28);

    host_log("[voice] making the media engine");
    h = create(env, media_class(env), host_listener_obj());
    if (!h) {
        host_log("[voice] the media engine could not be made");
        return 0;
    }
    /* Leyline's Java reports the phone's audio effects before configuring
       (voice/y2.b, i5 L434).  Unreported, the engine guesses that the OS
       probably cancels echo on a call (os_echo=Likely) and runs AEC3 as
       a backstop.  This phone has no echo canceller the engine can rely on,
       so say so. */
    {
        fn_i_js effects = (fn_i_js)native("nativeSetDeviceEffects");
        if (effects) {
            jint st = effects(env, media_class(env), h, (*env)->NewStringUTF(env,
                "{\"low_latency_feature\":false,\"aec_available\":false,"
                "\"ns_available\":false,\"agc_available\":false,\"unprocessed_mic\":false}"));
            if (st) {
                char lb[80];
                snprintf(lb, sizeof(lb), "[voice] the device effects were refused: %d", (int)st);
                host_log(lb);
            }
        }
    }
    err = text_of(env, configure(env, media_class(env), h,
                  (*env)->NewStringUTF(env, "{\"devices\":\"system\",\"app_state\":\"foreground\"}")));
    if (err) {
        char lb[300];
        snprintf(lb, sizeof(lb), "[voice] the engine did not take its configuration: %.220s", err);
        host_log(lb);
    }
    /* the video tiles, before the engine starts, as Android makes them */
    host_video_engine_made(h);
    err = text_of(env, start(env, media_class(env), h));
    if (err) {
        char lb[300];
        fn_s_j stop = (fn_s_j)native("nativeStop");
        snprintf(lb, sizeof(lb), "[voice] the engine did not start: %.220s", err);
        host_log(lb);
        if (stop) stop(env, media_class(env), h);
        return 0;
    }
    V.engine = h;
    V.linked = use_linked(env, media_class(env), h) ? 1 : 0;
    host_log(V.linked ? "[voice] the media engine runs, and the guest is linked to it"
                      : "[voice] the media engine runs, but the guest's link did not attach: "
                        "it will want the JSON pipe, which is not served yet");

    /* "the engine is up": conn = the largest int, nothing else */
    {
        WireWriter w;
        uint8_t *args;
        size_t args_len;
        ww_init(&w);
        ww_object(&w, 1);
        ww_u16(&w, K_CONN);
        ww_integer(&w, 2147483647);
        args = ww_take(&w, &args_len);
        if (args) {
            host_send_event(EV_VOICE, args, args_len, NULL, 0);
            free(args);
        }
    }
    return h;
}

static void app_state_job(void *arg)
{
    JNIEnv *env = host_env();
    fn_i_ji set = (fn_i_ji)native("nativeSetAppState");
    if (set && V.engine) set(env, media_class(env), V.engine, arg ? 0 : 1);
}

/* The app went to the background or came back.  Any thread. */
void host_voice_app_state(int foreground)
{
    if (!V.engine) return;
    host_voice_on_guest_stack(app_state_job, foreground ? (void *)1 : NULL, 0);
}

/* ---- the module ---- */

static jobject reply_take(JNIEnv *env, const FrameHdr *hdr, WireWriter *w, const char *body)
{
    size_t al;
    uint8_t *a = ww_take(w, &al);
    jobject r = bridge_make_reply(env, hdr, a, al, (const uint8_t *)body, body ? strlen(body) : 0);
    free(a);
    return r;
}

static jobject capabilities(JNIEnv *env, const FrameHdr *hdr)
{
    WireWriter w;
    jlong h = engine();
    fn_i compiled = (fn_i)native("nativeCompiledDaveProtocolVersion");
    fn_i_j max_dave = h ? (fn_i_j)native("nativeMaxDaveProtocolVersion") : NULL;
    fn_z persisted = (fn_z)native("nativePersistedKeysAvailable");
    fn_i_j features = h ? (fn_i_j)native("nativeMediaFeatures") : NULL;
    int dave = max_dave ? max_dave(env, media_class(env), h) : compiled ? compiled(env, media_class(env)) : 0;
    int keys = persisted ? persisted(env, media_class(env)) != 0 : 0;
    int feat = features ? features(env, media_class(env), h) : 0;

    say("[voice] capabilities: end-to-end encryption (DAVE) version %ld, identity key kept: %ld", dave, keys);
    if (dave == 0)
        host_log("[voice] DAVE version 0: calls would not be end-to-end encrypted");

    ww_init(&w);
    ww_object(&w, 10);
    ww_u16(&w, 872); ww_long_integer(&w, dave);     /* maxDaveProtocolVersion */
    ww_u16(&w, 873); ww_integer(&w, 2);             /* engineOptions */
    ww_u16(&w, 874); ww_bool(&w, 0);                /* noiseCancellation: Krisp, whose models are not here */
    ww_u16(&w, 875); ww_bool(&w, 1);                /* inputLevel */
    ww_u16(&w, 876); ww_bool(&w, 1);                /* micTestLoopback */
    ww_u16(&w, 877); ww_bool(&w, keys);             /* persistedKeys */
    ww_u16(&w, 878); ww_string_c(&w, "always_on");  /* capturePolicy */
    ww_u16(&w, 879); ww_bool(&w, feat & 1);         /* sidechainCompression */
    ww_u16(&w, 880); ww_bool(&w, 0);                /* videoBackgroundFilter */
    ww_u16(&w, 6049); ww_bool(&w, 0);               /* videoBackgroundAnimated */
    /* the body is the video codec list: the engine's own, now that it can
       decode H.264 on this phone */
    {
        fn_s_j codecs = h ? (fn_s_j)native("nativeCodecCapabilities") : NULL;
        const char *list = codecs ? text_of(env, codecs(env, media_class(env), h)) : NULL;
        char lb[300];
        snprintf(lb, sizeof(lb), "[voice] video codecs: %.240s", list ? list : "(none)");
        host_log(lb);
        return reply_take(env, hdr, &w, list ? list : "[]");
    }
}

static char *arg_text(const Wv *obj, uint16_t key)
{
    const Wv *v = wv_obj_get(obj, key);
    char *s;
    if (!v || v->tag != WV_STR) return NULL;
    s = (char *)malloc((size_t)v->v.str.len + 1);
    if (!s) return NULL;
    memcpy(s, v->v.str.data, (size_t)v->v.str.len);
    s[v->v.str.len] = 0;
    return s;
}

/* The microphone needs no asking on this phone: the app has it by its
   manifest or not at all.  The camera is not offered. */
static void permission_event(void)
{
    voice_event("permission", K_KIND, "microphone", 0, K_GRANTED, NULL, 1, K_SOURCE, "shell", 0);
}

static void session(const Wv *args)
{
    JNIEnv *env = host_env();
    const Wv *channel = wv_obj_get(args, K_CHANNEL);
    const Wv *listen = wv_obj_get(args, K_LISTEN);
    int active = channel && (channel->tag == WV_STR || channel->tag == WV_I64 || channel->tag == WV_I32);
    jlong h;
    fn_i_jz audio_active, call_active;

    if (active == V.in_session) return;
    V.in_session = active;
    host_log(active ? "[voice] a session begins" : "[voice] the session is over");
    h = active ? engine() : V.engine;
    if (!h) return;
    audio_active = (fn_i_jz)native("nativeSetAudioSessionActive");
    call_active = (fn_i_jz)native("nativeSetCallActive");
    if (active) {
        engine_call("{\"set_engine_events\":{\"enabled\":true}}");
        if (audio_active) audio_active(env, media_class(env), h, JNI_TRUE);
        if (call_active) call_active(env, media_class(env), h, JNI_TRUE);
        route_event();
        if (!(listen && listen->tag == WV_BOOL && listen->v.boolean)) permission_event();
    } else {
        if (call_active) call_active(env, media_class(env), h, JNI_FALSE);
        if (audio_active) audio_active(env, media_class(env), h, JNI_FALSE);
    }
}

/* No pinging is done here (Android leaves it to a rule of the guest's):
   every region is answered "no time", and the guest takes its default. */
static void rank_regions(const Wv *args)
{
    const Wv *id = wv_obj_get(args, K_ID);
    const Wv *pings = wv_obj_get(args, K_PINGS);
    int32_t n = pings && pings->tag == WV_ARR ? pings->v.arr.n : 0, i;
    WireWriter w;
    uint8_t *a;
    size_t al;
    ww_init(&w);
    ww_object(&w, 2);
    ww_u16(&w, K_ID);
    ww_integer(&w, id && id->tag == WV_I32 ? id->v.i32 : id && id->tag == WV_I64 ? (int32_t)id->v.i64 : 0);
    ww_u16(&w, K_RTTS);
    ww_u8(&w, 7);
    ww_i32(&w, n);
    for (i = 0; i < n; i++) ww_long_integer(&w, -1);
    a = ww_take(&w, &al);
    if (a) {
        host_send_event(EV_RTC_LATENCY, a, al, NULL, 0);
        free(a);
    }
}

/* Voice.engine: an engine op the guest sends through the host, answered
   at once (Leyline's voice/g6.u).  The render rules for video
   (set_video_presence) go to the engine's own setter; anything else is an
   engine op, whose answer is the reply's body. */
static jobject engine_pipe(JNIEnv *env, const FrameHdr *hdr)
{
    WireWriter w;
    char *body;
    const char *answer = "{}";
    jlong h = engine();
    body = (char *)malloc(hdr->body_len + 1);
    if (!body) return NULL;
    if (hdr->body_len) memcpy(body, hdr->body, hdr->body_len);
    body[hdr->body_len] = 0;
    {
        static int s_told;
        if (s_told++ < 20) {
            char lb[260];
            snprintf(lb, sizeof(lb), "[voice] Voice.engine %.200s", body);
            host_log(lb);
        }
    }
    if (h && strstr(body, "\"set_video_presence\"")) {
        const char *rules = strstr(body, "\"rules\"");
        fn_i_js presence = (fn_i_js)native("nativeSetVideoPresence");
        if (rules && presence) {
            /* the value after "rules": up to the object's last brace */
            /* {"set_video_presence":{"rules":R}}: R is what is left once
               the two objects' closing braces are cut off */
            const char *v = strchr(rules + 7, ':');
            char *end = strrchr(body, '}');
            if (end) *end = 0;
            end = strrchr(body, '}');
            if (v && end && end > v) {
                *end = 0;
                v++;
                while (*v == ' ') v++;
                presence(env, media_class(env), h, (*env)->NewStringUTF(env, v));
            }
        }
    } else if (h && !strstr(body, "\"set_voice_monitor\"")) {
        fn_s_js call = (fn_s_js)native("nativeCall");
        const char *a = call ? text_of(env, call(env, media_class(env), h, (*env)->NewStringUTF(env, body))) : NULL;
        if (a) answer = a;
    }
    free(body);
    ww_init(&w);
    ww_object(&w, 0);
    return reply_take(env, hdr, &w, answer);
}

static jobject voice_handler(JNIEnv *env, const FrameHdr *hdr, void *ctx)
{
    WireArena arena;
    Wv args;
    WireWriter w;
    jobject reply = NULL;
    char *text;
    (void)ctx;

    /* off, or no engine in this library: nothing is answered, as before */
    if (!V.usable) return NULL;

    {
        char lb[80];
        snprintf(lb, sizeof(lb), "[voice] call %u (%u bytes of arguments)", (unsigned)hdr->method, (unsigned)hdr->args_len);
        host_log(lb);
    }

    /* the guest is up and using the module: the engine's turn */
    {
        static int s_kicked;
        if (!s_kicked) {
            s_kicked = 1;
            host_voice_on_guest_stack(engine_job, NULL, 0);
        }
    }

    wire_arena_init(&arena, 2048);
    if (wire_decode_value(hdr->args, hdr->args_len, &arena, &args) != 0) {
        wire_arena_free(&arena);
        return NULL;
    }

    switch (hdr->method) {
    case M_CAPABILITIES:
        reply = capabilities(env, hdr);
        break;
    case M_PERMISSION:
        text = arg_text(&args, K_KIND);
        if (text && !strcmp(text, "microphone")) {
            ww_init(&w);
            ww_object(&w, 1);
            ww_u16(&w, K_GRANTED); ww_bool(&w, 1);
            reply = reply_take(env, hdr, &w, NULL);
        } else if (text && !strcmp(text, "camera")) {
            ww_init(&w);
            ww_object(&w, 1);
            ww_u16(&w, K_GRANTED); ww_bool(&w, 0);
            reply = reply_take(env, hdr, &w, NULL);
        }
        free(text);
        break;
    case M_REQUEST_PERM: {
        int mic;
        text = arg_text(&args, K_KIND);
        mic = text && !strcmp(text, "microphone");
        if (mic) {
            fn_i_j retry = V.engine ? (fn_i_j)native("nativeRetryCapture") : NULL;
            if (retry) retry(env, media_class(env), V.engine);
            permission_event();
        } else {
            voice_event("permission", K_KIND, text ? text : "camera", 0, K_GRANTED, NULL, 0, K_SOURCE, "shell", 0);
        }
        ww_init(&w);
        ww_object(&w, 2);
        ww_u16(&w, K_GRANTED); ww_bool(&w, mic);
        ww_u16(&w, K_PENDING); ww_bool(&w, 0);
        reply = reply_take(env, hdr, &w, NULL);
        free(text);
        break;
    }
    case M_SESSION:
        session(&args);
        break;
    case M_SET_ROUTE:
        text = arg_text(&args, K_ROUTE);
        if (text) {
            /* "default" is the loudspeaker: a voice channel is listened to
               with the phone on the table */
            int speaker = strcmp(text, "earpiece") != 0;
            char lb[100];
            snprintf(lb, sizeof(lb), "[voice] route asked for: %.40s", text);
            host_log(lb);
            if (speaker != V.speaker) {
                V.speaker = speaker;
                borg_aaudio_set_speaker(speaker);
            }
        }
        route_event();
        free(text);
        break;
    case M_RANK_REGIONS:
        rank_regions(&args);
        break;
    case M_ROUTE_PICKER:
        ww_init(&w);
        ww_object(&w, 1);
        ww_u16(&w, K_ERROR); ww_string_c(&w, "unsupported");
        reply = reply_take(env, hdr, &w, NULL);
        break;
    case M_RING:
        text = arg_text(&args, K_KIND);
        {
            char lb[100];
            snprintf(lb, sizeof(lb), "[voice] ring: %.30s (the guest draws it; the system is not told)",
                     text ? text : "off");
            host_log(lb);
        }
        free(text);
        break;
    case M_ENGINE:
        reply = engine_pipe(env, hdr);
        break;
    case M_CONNECT:
    case M_OP:
    case M_CLOSE:
        if (!V.told_pipe) {
            V.told_pipe = 1;
            say("[voice] the guest called the JSON pipe (method %ld): it did not link to the engine, "
                "and the pipe is not served by this host yet", hdr->method, 0);
        }
        break;
    case M_MUTE_STATE:      /* for a system call screen, which there is not */
        break;
    default:                /* voice messages */
        reply = host_voicemsg_call(env, hdr, &args);
        break;
    }
    wire_arena_free(&arena);
    return reply;
}

void host_voice_register(void)
{
    bridge_register_module(MODULE_VOICE, voice_handler, NULL);
}
