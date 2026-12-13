#include "msvc_compat.h"
/*
 * host_voicemsg.c — voice messages: the part of the Voice module (61) that
 * records one and plays one.
 *
 * Both lean on the guest's media engine (host_voice.c), so both are behind
 * the same switch.
 *
 * Recording.  The engine records: told a path, it captures the microphone
 * and writes an Ogg/Opus file there, which is the only kind of file the
 * guest will send as a voice message.  The host's part is Android's:
 *   263 recordStart {recordingId}  -> {ok}; engine op voice_recording_start;
 *                                    @voice recordStarted {recordingId, ok}
 *                                    once the engine has its first audio
 *   264 recordStop {recordingId, cancel}
 *                                  engine op voice_recording_stop; the file
 *                                  becomes a handle like a picked file's:
 *                                  @voice recorded {recordingId, durationSecs,
 *                                  file {handle, name, mime, size}}, or
 *                                  {.., cancelled: true} for a cancelled,
 *                                  empty or failed one (there is no other
 *                                  way to say "failed")
 *   265 releaseFile {handle}       the file is deleted
 *   282 watchInputLevel {on}       while on, the engine's level readings go
 *                                  to the guest as @voice inputLevel {db,
 *                                  speaking}, ten a second at most; the
 *                                  guest draws the waveform from them
 * The engine's two ops are made on a thread of their own, one after the
 * other, as on Android: stopping waits for the audio still on its way.
 *
 * Playing.  The phone's player does not know Ogg/Opus; the engine decodes
 * a message to a WAV file (nativeVoiceMessageWav), which the player plays
 * (platform/wp_voiceplay.cpp):
 *   260 playStart {id, source, positionMs}   257 playPause {id}
 *   258 playSeek {id, positionMs}            261 playStop {id}
 *   -> @voice playback {id, state, positionMs, durationMs, [reason]}
 *
 * 252 messageCapabilities says both can be done.  The sounds (playSound,
 * playBundledSound) are not played.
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

/* host_voice.c */
extern const char *host_voice_engine_op(const char *op);
extern void *host_voice_native(const char *name);
extern void host_voice_on_guest_stack(void (*fn)(void *), void *arg, int wait);

#ifdef _WIN32
#include <windows.h>
#include "../borg/borg_io.h"
#include "wp_media.h"
#include "wp_voiceplay.h"
#else
/* nothing to record or play with on the desktop build */
#define MAX_PATH 260
static int borg_mkdir(const char *p, unsigned m) { (void)p; (void)m; return 0; }
static int borg_rename(const char *a, const char *b) { (void)a; (void)b; return -1; }
static int borg_unlink(const char *p) { (void)p; return 0; }
static void borg_translate_path(const char *p, wchar_t *w, size_t n) { (void)p; (void)n; w[0] = 0; }
static int wp_media_adopt(const wchar_t *p, char *h, size_t c, int64_t *s) { (void)p; (void)h; (void)c; (void)s; return -1; }
static void wp_media_release(const char *h) { (void)h; }
typedef void (*wp_voiceplay_event_cb)(const char *, const char *, int, int, const char *);
typedef int (*wp_voiceplay_decode_cb)(const uint8_t *, size_t, int);
static void wp_voiceplay_init(wp_voiceplay_event_cb a, wp_voiceplay_decode_cb b) { (void)a; (void)b; }
static void wp_voiceplay_start(const char *i, const char *s, int p, const char *w) { (void)i; (void)s; (void)p; (void)w; }
static void wp_voiceplay_pause(const char *i) { (void)i; }
static void wp_voiceplay_seek(const char *i, int p) { (void)i; (void)p; }
static void wp_voiceplay_stop(const char *i) { (void)i; }
#endif

#define K_NAME        394
#define K_HANDLE      400
#define K_OK          410
#define K_ID          417
#define K_FILE        427
#define K_EVENT       443
#define K_REASON      448
#define K_SIZE        481
#define K_MIME        498
#define K_ON          511
#define K_STATE       548
#define K_SOURCE      579
#define K_CANCELLED   582
#define K_RECORD      933
#define K_PLAY        934
#define K_RECORDING   935
#define K_CANCEL      939
#define K_POSITION    940
#define K_DURATION_S  941
#define K_DURATION_MS 942
#define K_DB          943
#define K_SPEAKING    944

#define EV_VOICE 376

/* The guest's names for where these files are; borg puts them under the
   app's local folder, in "guest". */
#define CACHE_DIR  "/data/data/com.discord/cache"
#define REC_DIR    CACHE_DIR "/voice-messages-recording"
#define OUT_DIR    CACHE_DIR "/voice-messages"
#define WAV_LOCAL  "guest\\cache\\voice-messages\\play-%d.wav"

static void send_take(WireWriter *w)
{
    size_t len;
    uint8_t *args = ww_take(w, &len);
    if (args) {
        host_send_event(EV_VOICE, args, len, NULL, 0);
        free(args);
    }
}

static void make_dirs(void)
{
    static int made;
    if (made) return;
    made = 1;
    borg_mkdir(CACHE_DIR, 0700);
    borg_mkdir(REC_DIR, 0700);
    borg_mkdir(OUT_DIR, 0700);
}

/* ---- recording ---- */

#define NO_RECORDING (-1)

typedef struct {
    int     stop;           /* 0 start, 1 stop */
    int32_t id;
    int     cancel;
} RecCmd;

static struct {
    RecCmd  queue[8];
    int     queued;
    int32_t active;         /* the recordingId being recorded */
    int     announced;      /* recordStarted was sent for it */
    int     watching;       /* watchInputLevel is on */
    int     files;          /* how many recordings so far: their files take turns */
    int     kept;
    char    path[160];      /* the active recording's file */
    struct { char handle[40]; char path[160]; } out[16];    /* finished ones the guest still holds */
#ifdef _WIN32
    CRITICAL_SECTION lock;
    HANDLE  wake, thread;
    ULONGLONG last_level;
#endif
    int     ready;
} R;

#ifdef _WIN32
#define R_LOCK()   EnterCriticalSection(&R.lock)
#define R_UNLOCK() LeaveCriticalSection(&R.lock)
#else
#define R_LOCK()
#define R_UNLOCK()
#endif

static void started_event(int32_t id, int ok)
{
    WireWriter w;
    ww_init(&w);
    ww_object(&w, 3);
    ww_u16(&w, K_EVENT);     ww_string_c(&w, "recordStarted");
    ww_u16(&w, K_RECORDING); ww_integer(&w, id);
    ww_u16(&w, K_OK);        ww_bool(&w, ok);
    send_take(&w);
}

/* handle NULL: not kept */
static void recorded_event(int32_t id, double secs, const char *handle, int64_t size)
{
    WireWriter w;
    ww_init(&w);
    ww_object(&w, 4);
    ww_u16(&w, K_EVENT);      ww_string_c(&w, "recorded");
    ww_u16(&w, K_RECORDING);  ww_integer(&w, id);
    ww_u16(&w, K_DURATION_S); ww_real(&w, secs);
    if (handle) {
        ww_u16(&w, K_FILE);
        ww_object(&w, 4);
        ww_u16(&w, K_HANDLE); ww_string_c(&w, handle);
        ww_u16(&w, K_NAME);   ww_string_c(&w, "voice-message.ogg");
        ww_u16(&w, K_MIME);   ww_string_c(&w, "audio/ogg");
        ww_u16(&w, K_SIZE);   ww_long_integer(&w, size);
    } else {
        ww_u16(&w, K_CANCELLED);
        ww_bool(&w, 1);
    }
    send_take(&w);
}

/* The engine has the recording's first audio (or said it would not tell). */
static void announce(void)
{
    int32_t id = NO_RECORDING;
    R_LOCK();
    if (R.active != NO_RECORDING && !R.announced) {
        R.announced = 1;
        id = R.active;
    }
    R_UNLOCK();
    if (id != NO_RECORDING) started_event(id, 1);
}

static double json_number(const char *json, const char *key, double fallback)
{
    char pat[48];
    const char *p;
    snprintf(pat, sizeof(pat), "\"%s\"", key);
    p = json ? strstr(json, pat) : NULL;
    if (!p) return fallback;
    p += strlen(pat);
    while (*p == ' ' || *p == ':') p++;
    if (!((*p >= '0' && *p <= '9') || *p == '-')) return fallback;
    return atof(p);
}

static void do_start(int32_t id)
{
    char op[260], lb[300];
    const char *answer;
    int busy;

    R_LOCK();
    busy = R.active != NO_RECORDING;
    if (!busy) {
        R.active = id;
        R.announced = 0;
        snprintf(R.path, sizeof(R.path), REC_DIR "/recording-%d.ogg", R.files++ % 5);
    }
    R_UNLOCK();
    if (busy) {
        started_event(id, 0);
        return;
    }
    make_dirs();
    snprintf(op, sizeof(op), "{\"voice_recording_start\":{\"path\":\"%s\"}}", R.path);
    answer = host_voice_engine_op(op);
    if (!answer || !strstr(answer, "\"ok\":true")) {
        snprintf(lb, sizeof(lb), "[voice] the recording did not start: %.200s", answer ? answer : "no engine");
        host_log(lb);
        R_LOCK();
        R.active = NO_RECORDING;
        R_UNLOCK();
        started_event(id, 0);
        return;
    }
    host_log("[voice] recording a voice message");
    /* with a recording number in the answer, the engine says when the
       first audio is in; without one it will not, and this is the start */
    if (!strstr(answer, "\"recording\"")) announce();
}

static void do_stop(int32_t id, int cancel)
{
    const char *answer;
    char out[160], handle[40], lb[200];
    wchar_t wout[MAX_PATH];
    double ms;
    int64_t size = 0;
    int mine, i;

    R_LOCK();
    mine = R.active == id;
    R_UNLOCK();
    if (!mine) {
        recorded_event(id, 0, NULL, 0);
        return;
    }
    /* a cancelled recording is stopped like any other and thrown away */
    answer = host_voice_engine_op("{\"voice_recording_stop\":{\"cancel\":false}}");
    R_LOCK();
    R.active = NO_RECORDING;
    R_UNLOCK();
    ms = answer && !strstr(answer, "\"error\"") ? json_number(answer, "duration_ms", 0) : 0;
    snprintf(lb, sizeof(lb), "[voice] the recording stopped: %d ms%s", (int)ms,
             cancel ? ", cancelled" : ms > 0 ? "" : ", nothing to keep");
    host_log(lb);
    if (cancel || ms <= 0) {
        borg_unlink(R.path);
        recorded_event(id, ms / 1000.0, NULL, 0);
        return;
    }
    /* out of the recorder's way, and into the guest's hands */
    snprintf(out, sizeof(out), OUT_DIR "/voice-message-%d.ogg", R.kept++);
    borg_unlink(out);
    handle[0] = 0;
    if (borg_rename(R.path, out) == 0) {
        borg_translate_path(out, wout, MAX_PATH);
        if (wp_media_adopt(wout, handle, sizeof(handle), &size) != 0 || size <= 0) handle[0] = 0;
    }
    if (!handle[0]) {
        host_log("[voice] the recorded file could not be handed over");
        borg_unlink(out);
        borg_unlink(R.path);
        recorded_event(id, ms / 1000.0, NULL, 0);
        return;
    }
    R_LOCK();
    for (i = 0; i < 16; i++) {
        if (!R.out[i].handle[0]) {
            strncpy(R.out[i].handle, handle, sizeof(R.out[i].handle) - 1);
            strncpy(R.out[i].path, out, sizeof(R.out[i].path) - 1);
            break;
        }
    }
    R_UNLOCK();
    recorded_event(id, ms / 1000.0, handle, size);
}

#ifdef _WIN32
static DWORD WINAPI recorder_main(LPVOID unused)
{
    (void)unused;
    for (;;) {
        RecCmd cmd;
        int have = 0;
        R_LOCK();
        if (R.queued > 0) {
            cmd = R.queue[0];
            memmove(&R.queue[0], &R.queue[1], (size_t)(R.queued - 1) * sizeof(RecCmd));
            R.queued--;
            have = 1;
        }
        R_UNLOCK();
        if (!have) {
            WaitForSingleObjectEx(R.wake, INFINITE, FALSE);
            continue;
        }
        if (cmd.stop) do_stop(cmd.id, cmd.cancel);
        else do_start(cmd.id);
    }
}
#endif

static void recorder_post(int stop, int32_t id, int cancel)
{
#ifdef _WIN32
    if (!R.ready) {
        InitializeCriticalSectionEx(&R.lock, 0, 0);
        R.wake = CreateEventEx(NULL, NULL, 0, EVENT_ALL_ACCESS);
        R.active = NO_RECORDING;
        /* it calls into the guest's library: a stack committed up front,
           as guest code does not probe its stack */
        R.thread = CreateThread(NULL, 2 * 1024 * 1024, recorder_main, NULL, 0, NULL);
        R.ready = 1;
    }
    R_LOCK();
    if (R.queued < 8) {
        R.queue[R.queued].stop = stop;
        R.queue[R.queued].id = id;
        R.queue[R.queued].cancel = cancel;
        R.queued++;
    }
    R_UNLOCK();
    SetEvent(R.wake);
#else
    (void)stop; (void)id; (void)cancel;
#endif
}

/* What the engine says while it records.  On the engine's threads. */
void host_voicemsg_engine_event(const char *kind, const char *json)
{
    if (!R.ready) return;
    if (!strcmp(kind, "voice_recording_started")) {
        announce();
    } else if (!strcmp(kind, "voice_recording_level")) {
#ifdef _WIN32
        ULONGLONG now = GetTickCount64();
        WireWriter w;
        if (!R.watching || R.active == NO_RECORDING || now - R.last_level < 100) return;
        R.last_level = now;
        ww_init(&w);
        ww_object(&w, 3);
        ww_u16(&w, K_EVENT);    ww_string_c(&w, "inputLevel");
        ww_u16(&w, K_DB);       ww_real(&w, json_number(json, "level_db", -100.0));
        ww_u16(&w, K_SPEAKING); ww_bool(&w, strstr(json, "\"speaking\":true") != NULL);
        send_take(&w);
#else
        (void)json;
#endif
    }
}

/* ---- playing ---- */

static void on_play_event(const char *id, const char *state, int position_ms, int duration_ms, const char *reason)
{
    WireWriter w;
    ww_init(&w);
    ww_object(&w, 5 + (reason ? 1 : 0));
    ww_u16(&w, K_EVENT);       ww_string_c(&w, "playback");
    ww_u16(&w, K_ID);          ww_string_c(&w, id);
    ww_u16(&w, K_STATE);       ww_string_c(&w, state);
    ww_u16(&w, K_POSITION);    ww_integer(&w, position_ms);
    ww_u16(&w, K_DURATION_MS); ww_integer(&w, duration_ms);
    if (reason) { ww_u16(&w, K_REASON); ww_string_c(&w, reason); }
    send_take(&w);
    if (strcmp(state, "playing") != 0) {
        char lb[160];
        snprintf(lb, sizeof(lb), "[voice] playback: %s%s%.90s", state, reason ? ": " : "", reason ? reason : "");
        host_log(lb);
    }
}

typedef struct {
    const uint8_t *ogg;
    size_t len;
    int number;
    long long frames;
} Decode;

typedef jlong (*fn_wav)(JNIEnv *, jclass, jbyteArray, jstring);

static void decode_on_guest_stack(void *p)
{
    Decode *d = (Decode *)p;
    JNIEnv *env = host_env();
    fn_wav wav = (fn_wav)host_voice_native("nativeVoiceMessageWav");
    jbyteArray bytes;
    char path[160];
    if (!wav) return;
    bytes = (*env)->NewByteArray(env, (jsize)d->len);
    if (!bytes) return;
    (*env)->SetByteArrayRegion(env, bytes, 0, (jsize)d->len, (const jbyte *)d->ogg);
    snprintf(path, sizeof(path), OUT_DIR "/play-%d.wav", d->number);
    d->frames = (long long)wav(env, (*env)->FindClass(env, "com/discord/media/MobileMediaHost"),
                               bytes, (*env)->NewStringUTF(env, path));
    free(bytes);    /* the fake JNI's arrays are plain heap blocks */
}

/* Ogg/Opus to play-<number>.wav, by the engine.  On a worker thread. */
static int decode(const uint8_t *ogg, size_t len, int number)
{
    Decode d;
    char lb[120];
    d.ogg = ogg;
    d.len = len;
    d.number = number;
    d.frames = 0;
    make_dirs();
    host_voice_on_guest_stack(decode_on_guest_stack, &d, 1);
    snprintf(lb, sizeof(lb), "[voice] a voice message of %u bytes decoded to %ld frames", (unsigned)len, (long)d.frames);
    host_log(lb);
    return d.frames > 0;
}

/* ---- the calls ---- */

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

static int arg_int(const Wv *obj, uint16_t key, int fallback)
{
    const Wv *v = wv_obj_get(obj, key);
    if (v && v->tag == WV_I32) return v->v.i32;
    if (v && v->tag == WV_I64) return (int)v->v.i64;
    if (v && v->tag == WV_F64) return (int)v->v.f64;
    return fallback;
}

static int arg_flag(const Wv *obj, uint16_t key)
{
    const Wv *v = wv_obj_get(obj, key);
    return v && v->tag == WV_BOOL && v->v.boolean;
}

static jobject reply_take(JNIEnv *env, const FrameHdr *hdr, WireWriter *w)
{
    size_t al;
    uint8_t *a = ww_take(w, &al);
    jobject r = bridge_make_reply(env, hdr, a, al, NULL, 0);
    free(a);
    return r;
}

/* The Voice calls that are about voice messages; the reply, or NULL.
   Called by host_voice.c for a method it does not know, with the engine
   usable. */
jobject host_voicemsg_call(JNIEnv *env, const FrameHdr *hdr, const Wv *args)
{
    static int player_ready;
    WireWriter w;
    char *id, *source;

    switch (hdr->method) {
    case 252:   /* messageCapabilities */
        ww_init(&w);
        ww_object(&w, 2);
        ww_u16(&w, K_RECORD); ww_bool(&w, 1);
        ww_u16(&w, K_PLAY);   ww_bool(&w, 1);
        return reply_take(env, hdr, &w);
    case 263:   /* recordStart: the microphone needs no asking, so it is on its way */
        recorder_post(0, arg_int(args, K_RECORDING, 0), 0);
        ww_init(&w);
        ww_object(&w, 1);
        ww_u16(&w, K_OK); ww_bool(&w, 1);
        return reply_take(env, hdr, &w);
    case 264:   /* recordStop */
        recorder_post(1, arg_int(args, K_RECORDING, 0), arg_flag(args, K_CANCEL));
        break;
    case 265: { /* releaseFile */
        char *handle = arg_text(args, K_HANDLE);
        int i;
        if (handle && R.ready) {
            R_LOCK();
            for (i = 0; i < 16; i++) {
                if (R.out[i].handle[0] && !strcmp(R.out[i].handle, handle)) {
                    borg_unlink(R.out[i].path);
                    R.out[i].handle[0] = 0;
                    break;
                }
            }
            R_UNLOCK();
            wp_media_release(handle);
        }
        free(handle);
        break;
    }
    case 282:   /* watchInputLevel */
        R.watching = arg_flag(args, K_ON);
        break;
    case 260:   /* playStart */
        if (!player_ready) {
            player_ready = 1;
            wp_voiceplay_init(on_play_event, decode);
        }
        id = arg_text(args, K_ID);
        source = arg_text(args, K_SOURCE);
        if (id && source) wp_voiceplay_start(id, source, arg_int(args, K_POSITION, -1), WAV_LOCAL);
        free(id);
        free(source);
        break;
    case 257:   /* playPause */
        id = arg_text(args, K_ID);
        if (id) wp_voiceplay_pause(id);
        free(id);
        break;
    case 258:   /* playSeek */
        id = arg_text(args, K_ID);
        if (id) wp_voiceplay_seek(id, arg_int(args, K_POSITION, 0));
        free(id);
        break;
    case 261:   /* playStop */
        id = arg_text(args, K_ID);
        if (id) wp_voiceplay_stop(id);
        free(id);
        break;
    default:
        break;
    }
    return NULL;
}
