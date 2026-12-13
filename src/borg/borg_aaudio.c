#include "msvc_compat.h"
/*
 * borg_aaudio.c — Android's AAudio, for the guest's voice engine.
 *
 * The media engine inside libapp.so does its own audio: it loads
 * libaaudio.so by name, builds an input and an output stream, and has the
 * platform call it back for every block.  There is no such library here,
 * so this is it: the functions the engine looks up (all of them: it gives
 * up on AAudio, and falls back to OpenSL ES, if one is missing), over the
 * phone's microphone and speaker (platform/wp_audio).
 *
 * A stream is given exactly what its builder asked for (rate, channels,
 * 16-bit or float); the phone's own format is wp_audio's business.  One
 * input and one output stream can run at a time, which is what a call
 * needs.  Usage, content type, input preset, session id and the like are
 * taken and ignored.
 *
 * The data callbacks are guest code, called on wp_audio's two threads:
 *     int32 cb(AAudioStream *stream, void *user, void *audioData, int32 numFrames)
 * returning 0 to go on and 1 to stop.
 *
 * What the engine asks for is logged when a stream is opened, since nobody
 * has seen it yet.
 */
#include "borg_loader.h"
#include "borg_time.h"
#include "borg_types.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

extern void host_log(const char *msg);

#ifdef _WIN32
#include "../platform/wp_audio.h"
#else
/* no audio on the desktop build: a stream opens and stays silent */
#define WP_AUDIO_MEDIA 0
#define WP_AUDIO_CALL 1
typedef void (*wp_audio_capture_cb)(const int16_t *pcm, int frames, void *ctx);
typedef int (*wp_audio_render_cb)(int16_t *pcm, int frames, void *ctx);
static int  wp_audio_capture_start(int r, int p, wp_audio_capture_cb cb, void *c) { (void)r; (void)p; (void)cb; (void)c; return 0; }
static void wp_audio_capture_stop(void) { }
static int  wp_audio_render_start(int r, int p, wp_audio_render_cb cb, void *c) { (void)r; (void)p; (void)cb; (void)c; return 0; }
static void wp_audio_render_stop(void) { }
#endif

/* AAudio's numbers (aaudio/AAudio.h) */
#define AA_OK                    0
#define AA_ERROR_ILLEGAL_ARG     (-898)
#define AA_ERROR_INTERNAL        (-896)
#define AA_ERROR_INVALID_STATE   (-895)
#define AA_ERROR_INVALID_HANDLE  (-892)
#define AA_ERROR_UNAVAILABLE     (-889)
#define AA_ERROR_NO_MEMORY       (-887)
#define AA_ERROR_NULL            (-886)
#define AA_ERROR_TIMEOUT         (-885)
#define AA_ERROR_INVALID_RATE    (-880)

#define AA_DIR_OUTPUT   0
#define AA_DIR_INPUT    1
#define AA_FMT_I16      1
#define AA_FMT_FLOAT    2

#define AA_STATE_OPEN       2
#define AA_STATE_STARTING   3
#define AA_STATE_STARTED    4
#define AA_STATE_PAUSED     6
#define AA_STATE_STOPPED    10
#define AA_STATE_CLOSED     12
#define AA_STATE_DISCONNECTED 13
#define AA_ERROR_DISCONNECTED (-899)

typedef int32_t (*aa_data_cb)(void *stream, void *user, void *audio, int32_t frames);
typedef void (*aa_error_cb)(void *stream, void *user, int32_t error);

#define AA_MAGIC_BUILDER 0x41416275u
#define AA_MAGIC_STREAM  0x41417374u

typedef struct {
    uint32_t    magic;
    int32_t     direction, rate, channels, format, sharing, perf;
    int32_t     capacity, per_callback, device, usage, content, preset, session, policy;
    aa_data_cb  on_data;
    aa_error_cb on_error;
    void       *data_user, *error_user;
} AaBuilder;

typedef struct {
    uint32_t    magic;
    AaBuilder   b;              /* what it was opened with */
    volatile long state;
    int32_t     block;          /* frames per data callback */
    int64_t     frames;         /* frames handed to or taken from the guest so far */
    /* between the device's 10 ms blocks and the guest's blocks */
    int16_t    *fifo;
    int32_t     fifo_len, fifo_cap;
    void       *scratch;        /* one guest block in the stream's own format */
} AaStream;

static AaStream *s_input, *s_output;    /* the streams that are started */
static int s_speaker = 1;               /* output: 1 the loudspeaker, 0 the earpiece */

static AaBuilder *builder_of(void *p)
{
    AaBuilder *b = (AaBuilder *)p;
    return b && b->magic == AA_MAGIC_BUILDER ? b : NULL;
}

static AaStream *stream_of(void *p)
{
    AaStream *s = (AaStream *)p;
    return s && s->magic == AA_MAGIC_STREAM ? s : NULL;
}

/* ---- builder ---- */

static int32_t aa_createStreamBuilder(void **out)
{
    AaBuilder *b;
    if (!out) return AA_ERROR_NULL;
    b = (AaBuilder *)calloc(1, sizeof(*b));
    if (!b) return AA_ERROR_NO_MEMORY;
    b->magic = AA_MAGIC_BUILDER;
    b->direction = AA_DIR_OUTPUT;
    b->format = 0;              /* unspecified, as the rest */
    *out = b;
    return AA_OK;
}

static int32_t aa_builder_delete(void *p)
{
    AaBuilder *b = builder_of(p);
    if (!b) return AA_ERROR_INVALID_HANDLE;
    b->magic = 0;
    free(b);
    return AA_OK;
}

#define SETTER(name, field) \
    static void aa_builder_set##name(void *p, int32_t v) { AaBuilder *b = builder_of(p); if (b) b->field = v; }
SETTER(DeviceId, device)
SETTER(SampleRate, rate)
SETTER(ChannelCount, channels)
SETTER(Format, format)
SETTER(SharingMode, sharing)
SETTER(Direction, direction)
SETTER(BufferCapacityInFrames, capacity)
SETTER(PerformanceMode, perf)
SETTER(FramesPerDataCallback, per_callback)
SETTER(Usage, usage)
SETTER(ContentType, content)
SETTER(InputPreset, preset)
SETTER(SessionId, session)
SETTER(AllowedCapturePolicy, policy)

static void aa_builder_setPrivacySensitive(void *p, int v) { (void)p; (void)v; }

static void aa_builder_setDataCallback(void *p, aa_data_cb cb, void *user)
{
    AaBuilder *b = builder_of(p);
    if (b) { b->on_data = cb; b->data_user = user; }
}

static void aa_builder_setErrorCallback(void *p, aa_error_cb cb, void *user)
{
    AaBuilder *b = builder_of(p);
    if (b) { b->on_error = cb; b->error_user = user; }
}

static int32_t aa_builder_openStream(void *p, void **out)
{
    AaBuilder *b = builder_of(p);
    AaStream *s;
    char lb[260];
    if (!b) return AA_ERROR_INVALID_HANDLE;
    if (!out) return AA_ERROR_NULL;

    snprintf(lb, sizeof(lb),
             "[aaudio] open %s: asked for rate=%d channels=%d format=%d frames/callback=%d capacity=%d "
             "usage=%d preset=%d session=%d callback=%s",
             b->direction == AA_DIR_INPUT ? "input" : "output", (int)b->rate, (int)b->channels,
             (int)b->format, (int)b->per_callback, (int)b->capacity, (int)b->usage, (int)b->preset,
             (int)b->session, b->on_data ? "yes" : "no");
    host_log(lb);

    s = (AaStream *)calloc(1, sizeof(*s));
    if (!s) return AA_ERROR_NO_MEMORY;
    s->magic = AA_MAGIC_STREAM;
    s->b = *b;
    /* what was left open is filled in the way a phone would */
    if (s->b.rate <= 0) s->b.rate = 48000;
    if (s->b.channels <= 0) s->b.channels = 1;
    if (s->b.format != AA_FMT_FLOAT) s->b.format = AA_FMT_I16;
    if (s->b.rate < 8000 || s->b.rate > 48000 || s->b.channels > 2) {
        host_log("[aaudio] that rate or channel count is not one this host gives");
        free(s);
        return AA_ERROR_INVALID_RATE;
    }
    if (!s->b.on_data) {
        /* the engine uses callbacks; a stream read and written by calls is not done */
        host_log("[aaudio] a stream without a data callback: not supported");
        free(s);
        return AA_ERROR_UNAVAILABLE;
    }
    s->block = s->b.per_callback > 0 ? s->b.per_callback : s->b.rate / 100;
    if (s->b.capacity <= 0) s->b.capacity = s->block * 4;
    s->fifo_cap = s->block * 2 + s->b.rate / 50;
    s->fifo = (int16_t *)malloc((size_t)s->fifo_cap * sizeof(int16_t));
    s->scratch = malloc((size_t)s->block * (size_t)s->b.channels * 4);
    if (!s->fifo || !s->scratch) { free(s->fifo); free(s->scratch); free(s); return AA_ERROR_NO_MEMORY; }
    s->state = AA_STATE_OPEN;
    *out = s;
    return AA_OK;
}

/* ---- the device's blocks to and from the guest's ---- */

/* One guest block out of mono 16-bit samples, in the stream's format. */
static void block_to_guest(AaStream *s, const int16_t *mono)
{
    int32_t i, c;
    if (s->b.format == AA_FMT_FLOAT) {
        float *o = (float *)s->scratch;
        for (i = 0; i < s->block; i++)
            for (c = 0; c < s->b.channels; c++) *o++ = mono[i] / 32768.0f;
    } else {
        int16_t *o = (int16_t *)s->scratch;
        for (i = 0; i < s->block; i++)
            for (c = 0; c < s->b.channels; c++) *o++ = mono[i];
    }
}

static void block_from_guest(AaStream *s, int16_t *mono)
{
    int32_t i, c;
    if (s->b.format == AA_FMT_FLOAT) {
        const float *in = (const float *)s->scratch;
        for (i = 0; i < s->block; i++) {
            float v = 0;
            for (c = 0; c < s->b.channels; c++) v += *in++;
            v /= (float)s->b.channels;
            if (v > 1.0f) v = 1.0f;
            if (v < -1.0f) v = -1.0f;
            mono[i] = (int16_t)(v * 32767.0f);
        }
    } else {
        const int16_t *in = (const int16_t *)s->scratch;
        for (i = 0; i < s->block; i++) {
            int32_t v = 0;
            for (c = 0; c < s->b.channels; c++) v += *in++;
            mono[i] = (int16_t)(v / s->b.channels);
        }
    }
}

/* The microphone has a block: pass it on in the guest's block size. */
static void on_capture(const int16_t *pcm, int frames, void *ctx)
{
    AaStream *s = (AaStream *)ctx;
    if (s != s_input || s->state != AA_STATE_STARTED) return;
    if (s->fifo_len + frames > s->fifo_cap) s->fifo_len = 0;       /* the guest fell behind: start afresh */
    memcpy(s->fifo + s->fifo_len, pcm, (size_t)frames * sizeof(int16_t));
    s->fifo_len += frames;
    while (s->fifo_len >= s->block && s->state == AA_STATE_STARTED) {
        block_to_guest(s, s->fifo);
        s->fifo_len -= s->block;
        memmove(s->fifo, s->fifo + s->block, (size_t)s->fifo_len * sizeof(int16_t));
        s->frames += s->block;
        if (s->b.on_data(s, s->b.data_user, s->scratch, s->block) != 0) {
            InterlockedExchange(&s->state, AA_STATE_STOPPED);
            break;
        }
    }
}

/* The speaker wants a block: ask the guest for as many of its own as it takes. */
static int on_render(int16_t *pcm, int frames, void *ctx)
{
    AaStream *s = (AaStream *)ctx;
    if (s != s_output || s->state != AA_STATE_STARTED) return 0;
    while (s->fifo_len < frames) {
        if (s->fifo_len + s->block > s->fifo_cap) return 0;
        memset(s->scratch, 0, (size_t)s->block * (size_t)s->b.channels * 4);
        if (s->b.on_data(s, s->b.data_user, s->scratch, s->block) != 0) {
            InterlockedExchange(&s->state, AA_STATE_STOPPED);
            return 0;
        }
        block_from_guest(s, s->fifo + s->fifo_len);
        s->fifo_len += s->block;
        s->frames += s->block;
    }
    memcpy(pcm, s->fifo, (size_t)frames * sizeof(int16_t));
    s->fifo_len -= frames;
    memmove(s->fifo, s->fifo + frames, (size_t)s->fifo_len * sizeof(int16_t));
    return 1;
}

/* ---- stream ---- */

static int32_t aa_stream_requestStart(void *p)
{
    AaStream *s = stream_of(p);
    int r;
    if (!s) return AA_ERROR_INVALID_HANDLE;
    if (s->state == AA_STATE_STARTED) return AA_OK;
    s->fifo_len = 0;
    InterlockedExchange(&s->state, AA_STATE_STARTED);
    if (s->b.direction == AA_DIR_INPUT) {
        s_input = s;
        r = wp_audio_capture_start(s->b.rate, WP_AUDIO_CALL, on_capture, s);
    } else {
        s_output = s;
        r = wp_audio_render_start(s->b.rate, s_speaker ? WP_AUDIO_MEDIA : WP_AUDIO_CALL, on_render, s);
    }
    if (r != 0) {
        /* For the microphone the engine reads this code as "not permitted
           (probably)" and waits to be told to try again, which is the
           right thing after a refusal here too. */
        InterlockedExchange(&s->state, AA_STATE_OPEN);
        if (s->b.direction == AA_DIR_INPUT) s_input = NULL; else s_output = NULL;
        host_log(s->b.direction == AA_DIR_INPUT ? "[aaudio] the microphone did not start"
                                                : "[aaudio] the speaker did not start");
        return AA_ERROR_INTERNAL;
    }
    return AA_OK;
}

static int32_t stream_halt(AaStream *s, long state)
{
    if (s->b.direction == AA_DIR_INPUT) {
        if (s_input == s) { wp_audio_capture_stop(); s_input = NULL; }
    } else {
        if (s_output == s) { wp_audio_render_stop(); s_output = NULL; }
    }
    InterlockedExchange(&s->state, state);
    return AA_OK;
}

static int32_t aa_stream_requestStop(void *p)
{
    AaStream *s = stream_of(p);
    return s ? stream_halt(s, AA_STATE_STOPPED) : AA_ERROR_INVALID_HANDLE;
}

static int32_t aa_stream_requestPause(void *p)
{
    AaStream *s = stream_of(p);
    return s ? stream_halt(s, AA_STATE_PAUSED) : AA_ERROR_INVALID_HANDLE;
}

static int32_t aa_stream_requestFlush(void *p)
{
    AaStream *s = stream_of(p);
    if (!s) return AA_ERROR_INVALID_HANDLE;
    s->fifo_len = 0;
    return AA_OK;
}

static int32_t aa_stream_close(void *p)
{
    AaStream *s = stream_of(p);
    if (!s) return AA_ERROR_INVALID_HANDLE;
    stream_halt(s, AA_STATE_CLOSED);
    s->magic = 0;
    free(s->fifo);
    free(s->scratch);
    free(s);
    return AA_OK;
}

static int32_t aa_stream_getState(void *p)
{
    AaStream *s = stream_of(p);
    return s ? (int32_t)s->state : AA_STATE_CLOSED;
}

/* Changes of state happen at once here, so there is never one to wait for
   beyond a state that has already been left. */
static int32_t aa_stream_waitForStateChange(void *p, int32_t input_state, int32_t *next, int64_t timeout_ns)
{
    AaStream *s = stream_of(p);
    int64_t waited = 0;
    if (!s) return AA_ERROR_INVALID_HANDLE;
    while ((int32_t)s->state == input_state && waited < timeout_ns) {
#ifdef _WIN32
        Sleep(5);
#endif
        waited += 5000000;
    }
    if (next) *next = (int32_t)s->state;
    return (int32_t)s->state == input_state ? AA_ERROR_TIMEOUT : AA_OK;
}

#define GETTER(name, expr) \
    static int32_t aa_stream_get##name(void *p) { AaStream *s = stream_of(p); return s ? (expr) : AA_ERROR_INVALID_HANDLE; }
GETTER(SampleRate, s->b.rate)
GETTER(ChannelCount, s->b.channels)
GETTER(Format, s->b.format)
GETTER(SharingMode, s->b.sharing)
GETTER(PerformanceMode, s->b.perf)
GETTER(FramesPerBurst, s->block)
GETTER(FramesPerDataCallback, s->block)
GETTER(BufferSizeInFrames, s->block * 2)
GETTER(BufferCapacityInFrames, s->b.capacity)
GETTER(XRunCount, 0)
GETTER(DeviceId, s->b.device)
GETTER(SessionId, s->b.session)
GETTER(InputPreset, s->b.preset)
GETTER(Usage, s->b.usage)
GETTER(ContentType, s->b.content)
GETTER(Direction, s->b.direction)

static int32_t aa_stream_setBufferSizeInFrames(void *p, int32_t frames)
{
    AaStream *s = stream_of(p);
    (void)frames;
    return s ? s->block * 2 : AA_ERROR_INVALID_HANDLE;
}

static int aa_stream_isMMapUsed(void *p) { (void)p; return 0; }
static int aa_stream_isPrivacySensitive(void *p) { (void)p; return 0; }

static int64_t aa_stream_getFramesWritten(void *p)
{
    AaStream *s = stream_of(p);
    return s ? s->frames : 0;
}

static int64_t aa_stream_getFramesRead(void *p)
{
    AaStream *s = stream_of(p);
    return s ? s->frames : 0;
}

/* Where the stream is, and when: the frames that have passed between the
   guest and here, at the present time on the given clock.  The device's
   own delay is not known and not included. */
static int32_t aa_stream_getTimestamp(void *p, int32_t clock, int64_t *frames, int64_t *time_ns)
{
    AaStream *s = stream_of(p);
    struct borg_timespec ts;
    if (!s) return AA_ERROR_INVALID_HANDLE;
    if (s->state != AA_STATE_STARTED) return AA_ERROR_INVALID_STATE;
    ts.tv_sec = 0;
    ts.tv_nsec = 0;
    borg_clock_gettime((borg_clockid_t)clock, &ts);
    if (frames) *frames = s->frames;
    if (time_ns) *time_ns = (int64_t)ts.tv_sec * 1000000000LL + (int64_t)ts.tv_nsec;
    return AA_OK;
}

static const char *aa_convertResultToText(int32_t r)
{
    switch (r) {
    case AA_OK:                    return "AAUDIO_OK";
    case AA_ERROR_ILLEGAL_ARG:     return "AAUDIO_ERROR_ILLEGAL_ARGUMENT";
    case AA_ERROR_INTERNAL:        return "AAUDIO_ERROR_INTERNAL";
    case AA_ERROR_INVALID_STATE:   return "AAUDIO_ERROR_INVALID_STATE";
    case AA_ERROR_INVALID_HANDLE:  return "AAUDIO_ERROR_INVALID_HANDLE";
    case AA_ERROR_UNAVAILABLE:     return "AAUDIO_ERROR_UNAVAILABLE";
    case AA_ERROR_NO_MEMORY:       return "AAUDIO_ERROR_NO_MEMORY";
    case AA_ERROR_NULL:            return "AAUDIO_ERROR_NULL";
    case AA_ERROR_TIMEOUT:         return "AAUDIO_ERROR_TIMEOUT";
    case AA_ERROR_INVALID_RATE:    return "AAUDIO_ERROR_INVALID_RATE";
    default:                       return "AAUDIO_ERROR";
    }
}

static const char *aa_convertStreamStateToText(int32_t s)
{
    switch (s) {
    case AA_STATE_OPEN:     return "AAUDIO_STREAM_STATE_OPEN";
    case AA_STATE_STARTING: return "AAUDIO_STREAM_STATE_STARTING";
    case AA_STATE_STARTED:  return "AAUDIO_STREAM_STATE_STARTED";
    case AA_STATE_PAUSED:   return "AAUDIO_STREAM_STATE_PAUSED";
    case AA_STATE_STOPPED:  return "AAUDIO_STREAM_STATE_STOPPED";
    case AA_STATE_CLOSED:   return "AAUDIO_STREAM_STATE_CLOSED";
    default:                return "AAUDIO_STREAM_STATE_UNKNOWN";
    }
}

/* ---- the route ---- */

#ifdef _WIN32
static DWORD WINAPI tell_disconnected(LPVOID p)
{
    AaStream *s = stream_of(p);
    if (s && s->b.on_error) s->b.on_error(s, s->b.error_user, AA_ERROR_DISCONNECTED);
    return 0;
}
#endif

/* The loudspeaker or the earpiece.  On this phone that is a matter of how
   the output stream is opened (as media, or as a call's audio), so a
   stream that is playing has to be opened again: it is stopped and its
   owner told the device has gone, as AAudio tells it when a headset is
   pulled, and the engine builds a new stream, which opens the other way.
   The telling is done on a thread of its own, as AAudio does it. */
void borg_aaudio_set_speaker(int on)
{
    AaStream *s = s_output;
    s_speaker = on != 0;
    host_log(s_speaker ? "[aaudio] output: the loudspeaker" : "[aaudio] output: the earpiece");
    if (!s || s->state != AA_STATE_STARTED) return;
    stream_halt(s, AA_STATE_DISCONNECTED);
#ifdef _WIN32
    {
        HANDLE t = CreateThread(NULL, 1024 * 1024, tell_disconnected, s, 0, NULL);
        if (t) CloseHandle(t);
    }
#endif
}

void borg_aaudio_register(void)
{
#define REG(name, fn) elf_register_symbol(name, (void *)(fn))
    REG("AAudio_createStreamBuilder", aa_createStreamBuilder);
    REG("AAudio_convertResultToText", aa_convertResultToText);
    REG("AAudio_convertStreamStateToText", aa_convertStreamStateToText);
    REG("AAudioStreamBuilder_delete", aa_builder_delete);
    REG("AAudioStreamBuilder_openStream", aa_builder_openStream);
    REG("AAudioStreamBuilder_setDeviceId", aa_builder_setDeviceId);
    REG("AAudioStreamBuilder_setSampleRate", aa_builder_setSampleRate);
    REG("AAudioStreamBuilder_setChannelCount", aa_builder_setChannelCount);
    REG("AAudioStreamBuilder_setSamplesPerFrame", aa_builder_setChannelCount);
    REG("AAudioStreamBuilder_setFormat", aa_builder_setFormat);
    REG("AAudioStreamBuilder_setSharingMode", aa_builder_setSharingMode);
    REG("AAudioStreamBuilder_setDirection", aa_builder_setDirection);
    REG("AAudioStreamBuilder_setBufferCapacityInFrames", aa_builder_setBufferCapacityInFrames);
    REG("AAudioStreamBuilder_setPerformanceMode", aa_builder_setPerformanceMode);
    REG("AAudioStreamBuilder_setFramesPerDataCallback", aa_builder_setFramesPerDataCallback);
    REG("AAudioStreamBuilder_setDataCallback", aa_builder_setDataCallback);
    REG("AAudioStreamBuilder_setErrorCallback", aa_builder_setErrorCallback);
    REG("AAudioStreamBuilder_setUsage", aa_builder_setUsage);
    REG("AAudioStreamBuilder_setContentType", aa_builder_setContentType);
    REG("AAudioStreamBuilder_setInputPreset", aa_builder_setInputPreset);
    REG("AAudioStreamBuilder_setSessionId", aa_builder_setSessionId);
    REG("AAudioStreamBuilder_setAllowedCapturePolicy", aa_builder_setAllowedCapturePolicy);
    REG("AAudioStreamBuilder_setPrivacySensitive", aa_builder_setPrivacySensitive);
    REG("AAudioStream_close", aa_stream_close);
    REG("AAudioStream_requestStart", aa_stream_requestStart);
    REG("AAudioStream_requestStop", aa_stream_requestStop);
    REG("AAudioStream_requestPause", aa_stream_requestPause);
    REG("AAudioStream_requestFlush", aa_stream_requestFlush);
    REG("AAudioStream_waitForStateChange", aa_stream_waitForStateChange);
    REG("AAudioStream_getState", aa_stream_getState);
    REG("AAudioStream_getSampleRate", aa_stream_getSampleRate);
    REG("AAudioStream_getChannelCount", aa_stream_getChannelCount);
    REG("AAudioStream_getSamplesPerFrame", aa_stream_getChannelCount);
    REG("AAudioStream_getFormat", aa_stream_getFormat);
    REG("AAudioStream_getSharingMode", aa_stream_getSharingMode);
    REG("AAudioStream_getPerformanceMode", aa_stream_getPerformanceMode);
    REG("AAudioStream_getDirection", aa_stream_getDirection);
    REG("AAudioStream_getFramesPerBurst", aa_stream_getFramesPerBurst);
    REG("AAudioStream_getFramesPerDataCallback", aa_stream_getFramesPerDataCallback);
    REG("AAudioStream_getBufferSizeInFrames", aa_stream_getBufferSizeInFrames);
    REG("AAudioStream_setBufferSizeInFrames", aa_stream_setBufferSizeInFrames);
    REG("AAudioStream_getBufferCapacityInFrames", aa_stream_getBufferCapacityInFrames);
    REG("AAudioStream_getXRunCount", aa_stream_getXRunCount);
    REG("AAudioStream_getDeviceId", aa_stream_getDeviceId);
    REG("AAudioStream_getSessionId", aa_stream_getSessionId);
    REG("AAudioStream_getInputPreset", aa_stream_getInputPreset);
    REG("AAudioStream_getUsage", aa_stream_getUsage);
    REG("AAudioStream_getContentType", aa_stream_getContentType);
    REG("AAudioStream_getFramesWritten", aa_stream_getFramesWritten);
    REG("AAudioStream_getFramesRead", aa_stream_getFramesRead);
    REG("AAudioStream_getTimestamp", aa_stream_getTimestamp);
    REG("AAudioStream_isMMapUsed", aa_stream_isMMapUsed);
    REG("AAudioStream_isPrivacySensitive", aa_stream_isPrivacySensitive);
#undef REG
}
