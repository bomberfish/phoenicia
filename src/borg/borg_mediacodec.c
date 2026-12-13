#include "msvc_compat.h"
/*
 * borg_mediacodec.c - Android's NDK media codec, for the guest's video.
 *
 * The media engine in libapp.so decodes H.264 through AMediaCodec: with no
 * codec list from Java it asks for createDecoderByType("video/avc"), and if
 * that fails it tells senders it cannot decode H.264, so they fall back to
 * VP8, which it then decodes in software on the CPU.  This is that decoder,
 * over the phone's hardware H.264 decoder (platform/wp_video).
 * The contract it honours is written up in the decomp notes,
 * leyline-video-decode.md:
 *
 *   - one whole Annex-B access unit per queueInputBuffer, SPS/PPS in band,
 *     pts a frame key that must come back unchanged on the output;
 *   - no async callback (the engine polls: dequeueInputBuffer(0) and
 *     dequeueOutputBuffer(5 ms), which must really wait);
 *   - -2 (format changed) before the first frame, the format giving width,
 *     height, color-format 21 (NV12), stride, slice-height and crop;
 *   - ByteBuffer output (configured without a window) is read through
 *     getOutputBuffer; surface output (a window, or an AImageReader's) is
 *     released with render=true and never read here;
 *   - calls come from at least three engine threads at once.
 *
 * Also here, because the decoder's surface mode needs them: AMediaFormat,
 * a do-nothing AImageReader (its images never come: frames rendered into
 * it are dropped) and ANativeWindow handles for those readers.
 *
 * Encoding (createEncoderByType) is not done yet: it returns NULL, and the
 * engine encodes VP8 in software as it did.
 */
#include "borg_loader.h"
#include "borg_symbols.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>

extern void host_log(const char *msg);

#ifdef _WIN32
#include <windows.h>
#include <objbase.h>
#include "../platform/wp_video.h"

/* NDK numbers (media/NdkMediaError.h, NdkMediaCodec.h, NdkImage.h) */
#define AMEDIA_OK                       0
#define AMEDIA_ERROR_UNKNOWN            (-10000)
#define AMEDIA_ERROR_UNSUPPORTED        (-10002)
#define AMEDIA_ERROR_INVALID_OBJECT     (-10003)
#define AMEDIA_ERROR_INVALID_PARAMETER  (-10004)
#define AMEDIA_ERROR_INVALID_OPERATION  (-10005)
#define AMEDIA_IMGREADER_NO_BUFFER_AVAILABLE (-30001)
#define AMEDIA_IMGREADER_MAX_IMAGES_ACQUIRED (-30002)
#define INFO_TRY_AGAIN_LATER            (-1)
#define INFO_OUTPUT_FORMAT_CHANGED      (-2)
#define CONFIGURE_FLAG_ENCODE           1

static void say(const char *fmt, ...)
{
    char lb[300];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(lb, sizeof(lb), fmt, ap);
    va_end(ap);
    lb[sizeof(lb) - 1] = 0;
    host_log(lb);
}

/* ================================================================ */
/* AMediaFormat                                                      */
/* ================================================================ */

#define FMT_MAGIC 0x4d466d74u
enum { FT_I32 = 1, FT_I64, FT_F32, FT_F64, FT_STR, FT_RECT, FT_BUF, FT_SIZE };

typedef struct {
    char *key;
    int type;
    union { int32_t i32; int64_t i64; uint32_t f32; uint64_t f64; char *s; int32_t r[4]; size_t sz; } v;
    void *buf;
    size_t buf_len;
} FmtEntry;

typedef struct {
    uint32_t magic;
    CRITICAL_SECTION lock;
    int n;
    FmtEntry e[48];
    char *text;
} MFmt;

static MFmt *fmt_of(void *p) { MFmt *f = (MFmt *)p; return (f && f->magic == FMT_MAGIC) ? f : NULL; }

static FmtEntry *fmt_find(MFmt *f, const char *key)
{
    int i;
    for (i = 0; i < f->n; i++)
        if (strcmp(f->e[i].key, key) == 0) return &f->e[i];
    return NULL;
}

/* Lock held. */
static FmtEntry *fmt_slot(MFmt *f, const char *key, int type)
{
    FmtEntry *e = fmt_find(f, key);
    if (e) {
        if (e->type == FT_STR) free(e->v.s);
        free(e->buf);
        e->buf = NULL;
        e->buf_len = 0;
    } else {
        if (f->n >= (int)(sizeof(f->e) / sizeof(f->e[0]))) return NULL;
        e = &f->e[f->n++];
        memset(e, 0, sizeof(*e));
        e->key = _strdup(key);
    }
    e->type = type;
    return e;
}

static void *fmt_new(void)
{
    MFmt *f = (MFmt *)calloc(1, sizeof(MFmt));
    if (!f) return NULL;
    f->magic = FMT_MAGIC;
    InitializeCriticalSectionEx(&f->lock, 0, 0);
    return f;
}

static int32_t fmt_delete(void *p)
{
    MFmt *f = fmt_of(p);
    int i;
    if (!f) return AMEDIA_ERROR_INVALID_OBJECT;
    for (i = 0; i < f->n; i++) {
        free(f->e[i].key);
        if (f->e[i].type == FT_STR) free(f->e[i].v.s);
        free(f->e[i].buf);
    }
    free(f->text);
    f->magic = 0;
    DeleteCriticalSection(&f->lock);
    free(f);
    return AMEDIA_OK;
}

#define FMT_SET(fname, T, ftype, field) \
    static void fname(void *p, const char *key, T v) { \
        MFmt *f = fmt_of(p); FmtEntry *e; \
        if (!f || !key) return; \
        EnterCriticalSection(&f->lock); \
        e = fmt_slot(f, key, ftype); \
        if (e) e->v.field = v; \
        LeaveCriticalSection(&f->lock); \
    }
FMT_SET(fmt_setInt32, int32_t, FT_I32, i32)
FMT_SET(fmt_setInt64, int64_t, FT_I64, i64)
/* The guest is soft-float: a float arrives in a core register, as its bits. */
FMT_SET(fmt_setFloat, uint32_t, FT_F32, f32)
FMT_SET(fmt_setDouble, uint64_t, FT_F64, f64)
FMT_SET(fmt_setSize, size_t, FT_SIZE, sz)

static void fmt_setString(void *p, const char *key, const char *s)
{
    MFmt *f = fmt_of(p);
    FmtEntry *e;
    if (!f || !key) return;
    EnterCriticalSection(&f->lock);
    e = fmt_slot(f, key, FT_STR);
    if (e) e->v.s = _strdup(s ? s : "");
    LeaveCriticalSection(&f->lock);
}

static void fmt_setRect(void *p, const char *key, int32_t l, int32_t t, int32_t r, int32_t b)
{
    MFmt *f = fmt_of(p);
    FmtEntry *e;
    if (!f || !key) return;
    EnterCriticalSection(&f->lock);
    e = fmt_slot(f, key, FT_RECT);
    if (e) { e->v.r[0] = l; e->v.r[1] = t; e->v.r[2] = r; e->v.r[3] = b; }
    LeaveCriticalSection(&f->lock);
}

static void fmt_setBuffer(void *p, const char *key, const void *data, size_t len)
{
    MFmt *f = fmt_of(p);
    FmtEntry *e;
    if (!f || !key) return;
    EnterCriticalSection(&f->lock);
    e = fmt_slot(f, key, FT_BUF);
    if (e && data && len) {
        e->buf = malloc(len);
        if (e->buf) { memcpy(e->buf, data, len); e->buf_len = len; }
    }
    LeaveCriticalSection(&f->lock);
}

#define FMT_GET(fname, T, ftype, field) \
    static int fname(void *p, const char *key, T *out) { \
        MFmt *f = fmt_of(p); FmtEntry *e; int ok = 0; \
        if (!f || !key) return 0; \
        EnterCriticalSection(&f->lock); \
        e = fmt_find(f, key); \
        if (e && e->type == ftype) { if (out) *out = e->v.field; ok = 1; } \
        LeaveCriticalSection(&f->lock); \
        return ok; \
    }
FMT_GET(fmt_getInt32, int32_t, FT_I32, i32)
FMT_GET(fmt_getInt64, int64_t, FT_I64, i64)
FMT_GET(fmt_getFloat, uint32_t, FT_F32, f32)
FMT_GET(fmt_getDouble, uint64_t, FT_F64, f64)
FMT_GET(fmt_getSize, size_t, FT_SIZE, sz)

static int fmt_getString(void *p, const char *key, const char **out)
{
    MFmt *f = fmt_of(p);
    FmtEntry *e;
    int ok = 0;
    if (!f || !key) return 0;
    EnterCriticalSection(&f->lock);
    e = fmt_find(f, key);
    if (e && e->type == FT_STR) { if (out) *out = e->v.s; ok = 1; }
    LeaveCriticalSection(&f->lock);
    return ok;
}

static int fmt_getRect(void *p, const char *key, int32_t *l, int32_t *t, int32_t *r, int32_t *b)
{
    MFmt *f = fmt_of(p);
    FmtEntry *e;
    int ok = 0;
    if (!f || !key) return 0;
    EnterCriticalSection(&f->lock);
    e = fmt_find(f, key);
    if (e && e->type == FT_RECT) {
        if (l) *l = e->v.r[0];
        if (t) *t = e->v.r[1];
        if (r) *r = e->v.r[2];
        if (b) *b = e->v.r[3];
        ok = 1;
    }
    LeaveCriticalSection(&f->lock);
    return ok;
}

static int fmt_getBuffer(void *p, const char *key, void **data, size_t *len)
{
    MFmt *f = fmt_of(p);
    FmtEntry *e;
    int ok = 0;
    if (!f || !key) return 0;
    EnterCriticalSection(&f->lock);
    e = fmt_find(f, key);
    if (e && e->type == FT_BUF) { if (data) *data = e->buf; if (len) *len = e->buf_len; ok = 1; }
    LeaveCriticalSection(&f->lock);
    return ok;
}

static const char *fmt_toString(void *p)
{
    MFmt *f = fmt_of(p);
    char tmp[1024];
    size_t at = 0;
    int i;
    if (!f) return "";
    EnterCriticalSection(&f->lock);
    tmp[0] = 0;
    for (i = 0; i < f->n && at < sizeof(tmp) - 80; i++) {
        FmtEntry *e = &f->e[i];
        switch (e->type) {
        case FT_I32: at += _snprintf(tmp + at, sizeof(tmp) - at, "%s: int32(%d), ", e->key, e->v.i32); break;
        case FT_I64: at += _snprintf(tmp + at, sizeof(tmp) - at, "%s: int64(%lld), ", e->key, (long long)e->v.i64); break;
        case FT_STR: at += _snprintf(tmp + at, sizeof(tmp) - at, "%s: string(%.40s), ", e->key, e->v.s); break;
        default:     at += _snprintf(tmp + at, sizeof(tmp) - at, "%s: (type %d), ", e->key, e->type); break;
        }
    }
    free(f->text);
    f->text = _strdup(tmp);
    LeaveCriticalSection(&f->lock);
    return f->text ? f->text : "";
}

/* ================================================================ */
/* ANativeWindow and AImageReader                                    */
/* ================================================================ */

#define WIN_MAGIC 0x4e57696eu
#define READER_MAGIC 0x41497264u

enum { WIN_READER = 1, WIN_TILE = 2 };

typedef struct {
    uint32_t magic;
    int kind;
    volatile LONG refs;
    int32_t width, height, format;
    void *owner;              /* the reader, for WIN_READER */
    WpVideoView *view;        /* WIN_TILE: where its frames are shown */
} NWin;

typedef struct {
    void *context;
    void (*onImageAvailable)(void *context, void *reader);
} ImageListener;

/* ---- images (with EGL on; untested) ----
 * A frame rendered into a reader becomes an image whose hardware buffer
 * holds the decoder's sample; the engine imports it with EGL
 * (borg_egl.c), which converts it for ANGLE. */

#define AHB_MAGIC   0x41486230u
#define IMAGE_MAGIC 0x41496d67u
#define READER_QUEUE 8

typedef struct {
    uint32_t magic;
    volatile LONG refs;
    WpVideoFrame frame;       /* its sample held */
    int32_t width, height, format;
    uint64_t usage;
} Ahb;

typedef struct Reader Reader;

typedef struct {
    uint32_t magic;
    Reader *reader;           /* held */
    Ahb *ahb;                 /* held */
    int64_t ts_ns;
} Image;

struct Reader {
    uint32_t magic;
    int32_t width, height, format, max_images;
    uint64_t usage;
    NWin window;
    ImageListener listener;
    volatile LONG refs;       /* the engine's, and each image's */
    SRWLOCK lock;
    Ahb *queue[READER_QUEUE]; /* frames not acquired yet, oldest first */
    int64_t queue_ts[READER_QUEUE];
    int queued, out;          /* out: images acquired and not deleted */
    long delivered, dropped;
};

static NWin *win_of(void *p) { NWin *w = (NWin *)p; return (w && w->magic == WIN_MAGIC) ? w : NULL; }
static Reader *reader_of(void *p) { Reader *r = (Reader *)p; return (r && r->magic == READER_MAGIC) ? r : NULL; }

static void win_acquire(void *p) { NWin *w = win_of(p); if (w) InterlockedIncrement(&w->refs); }

extern int borg_egl_active(void);   /* borg_egl.c: ANGLE is up */
extern int borg_egl_wanted(void);   /* the setting is on */

static Ahb *ahb_of(void *p) { Ahb *a = (Ahb *)p; return (a && a->magic == AHB_MAGIC) ? a : NULL; }
static Image *image_of(void *p) { Image *i = (Image *)p; return (i && i->magic == IMAGE_MAGIC) ? i : NULL; }

static void ahb_acquire(void *p) { Ahb *a = ahb_of(p); if (a) InterlockedIncrement(&a->refs); }
static void ahb_release(void *p)
{
    Ahb *a = ahb_of(p);
    if (!a || InterlockedDecrement(&a->refs) != 0) return;
    a->magic = 0;
    wp_video_frame_unhold(&a->frame);
    free(a);
}

/* AHardwareBuffer_Desc, as the NDK lays it out */
typedef struct {
    uint32_t width, height, layers, format;
    uint64_t usage;
    uint32_t stride, rfu0;
    uint64_t rfu1;
} AhbDesc;

static void ahb_describe(void *p, AhbDesc *d)
{
    Ahb *a = ahb_of(p);
    if (!d) return;
    memset(d, 0, sizeof(*d));
    if (!a) return;
    d->width = a->width;
    d->height = a->height;
    d->layers = 1;
    d->format = a->format;
    d->usage = a->usage;
    d->stride = a->width;
}

/* Nothing is drawn into or read from one with the CPU, nor made by hand. */
static int32_t ahb_allocate(const AhbDesc *d, void **out) { (void)d; if (out) *out = NULL; return -22; }
static int32_t ahb_lock(void *p, uint64_t usage, int32_t fence, const void *rect, void **out)
{
    (void)p; (void)usage; (void)fence; (void)rect;
    if (out) *out = NULL;
    return -22;
}
static int32_t ahb_unlock(void *p, int32_t *fence) { (void)p; if (fence) *fence = -1; return -22; }
static void *ahb_fromHardwareBuffer(void *env, void *obj) { (void)env; (void)obj; return NULL; }

/* For borg_egl.c: the frame a hardware buffer holds, its picture size. */
int borg_ahb_frame(void *p, WpVideoFrame *f, int *w, int *h)
{
    Ahb *a = ahb_of(p);
    if (!a) return -1;
    if (f) *f = a->frame;
    if (w) *w = a->width;
    if (h) *h = a->height;
    return 0;
}
static void win_release(void *p)
{
    NWin *w = win_of(p);
    if (!w) return;
    /* a reader's window lives in the reader; a tile's goes with its last reference */
    if (InterlockedDecrement(&w->refs) == 0 && w->kind == WIN_TILE) {
        w->magic = 0;
        wp_video_view_release(w->view);
        free(w);
    }
}
static int32_t win_getWidth(void *p) { NWin *w = win_of(p); return w ? w->width : -22; }
static int32_t win_getHeight(void *p) { NWin *w = win_of(p); return w ? w->height : -22; }
static int32_t win_getFormat(void *p) { NWin *w = win_of(p); return w ? w->format : -22; }
static int32_t win_setBuffersGeometry(void *p, int32_t w_, int32_t h_, int32_t fmt)
{
    NWin *w = win_of(p);
    if (!w) return -22;
    if (w_ > 0) w->width = w_;
    if (h_ > 0) w->height = h_;
    if (fmt > 0) w->format = fmt;
    return 0;
}

/* ---- a tile's window: the "Surface" the host gives a video tile ----
 * The jobject the host passes as the tile's Surface is the window itself,
 * so ANativeWindow_fromSurface has only to recognise it.  A codec whose
 * output is moved onto it shows its frames in the view. */

void *borg_video_window_new(WpVideoView *view, int w, int h)
{
    NWin *win = (NWin *)calloc(1, sizeof(NWin));
    if (!win) return NULL;
    win->magic = WIN_MAGIC;
    win->kind = WIN_TILE;
    win->refs = 1;
    win->width = w > 0 ? w : 16;
    win->height = h > 0 ? h : 16;
    win->format = 1;          /* RGBA_8888 */
    win->view = view;
    wp_video_view_retain(view);
    return win;
}

void borg_video_window_size(void *p, int w, int h)
{
    NWin *win = win_of(p);
    if (!win || w <= 0 || h <= 0) return;
    win->width = w;
    win->height = h;
}

void borg_video_window_release(void *p) { win_release(p); }

/* For borg_egl.c: a tile window's view and size, the window held (0), or
   -1 when it is not a tile's. */
int borg_video_window_hold(void *p, WpVideoView **view, int *w, int *h)
{
    NWin *win = win_of(p);
    if (!win || win->kind != WIN_TILE) return -1;
    win_acquire(win);
    if (view) *view = win->view;
    if (w) *w = win->width;
    if (h) *h = win->height;
    return 0;
}

/* ---- frames targets: tiles whose stream the engine decodes into a reader ----
 * A stream id that is not a remote video SSRC (a screen share, "1-<ssrc>",
 * on the stream connection) gets no decoder window: the engine decodes
 * into an image reader and draws its images with EGL, which this host does
 * not have.  The host knows which tile shows such a stream (video_surface
 * state "frames"); a decoder that renders into a reader, and has no tile
 * of its own, takes the oldest such tile no other decoder has and shows
 * its frames there, as it would on a window it had been given. */

#define N_TARGET 8
typedef struct {
    NWin *win;                /* the tile's window (held) */
    void *taker;              /* the codec showing its frames there; NULL: none yet */
    char stream[64];
    unsigned long seq;        /* order made: the oldest is taken first */
} FramesTarget;
static FramesTarget s_targets[N_TARGET];
static SRWLOCK s_targets_lock = SRWLOCK_INIT;
static unsigned long s_target_seq;

/* on: the stream's tile (window) wants frames; off: it does not any more
   (window NULL: whatever stream; stream NULL: whatever window). */
void borg_video_frames_target(const char *stream, void *window, int on)
{
    NWin *w = win_of(window);
    NWin *gone[N_TARGET];
    int i, ngone = 0;
    AcquireSRWLockExclusive(&s_targets_lock);
    for (i = 0; i < N_TARGET; i++) {
        FramesTarget *t = &s_targets[i];
        if (!t->win) continue;
        if ((stream && !strcmp(t->stream, stream)) || (!stream && w && t->win == w) || (on && w && t->win == w)) {
            gone[ngone++] = t->win;
            memset(t, 0, sizeof(*t));
        }
    }
    if (on && w && stream) {
        for (i = 0; i < N_TARGET; i++) {
            FramesTarget *t = &s_targets[i];
            if (t->win) continue;
            win_acquire(w);
            t->win = w;
            t->taker = NULL;
            t->seq = ++s_target_seq;
            snprintf(t->stream, sizeof(t->stream), "%s", stream);
            break;
        }
    }
    ReleaseSRWLockExclusive(&s_targets_lock);
    for (i = 0; i < ngone; i++) win_release(gone[i]);
    if (on && w && stream) say("[mediacodec] stream %s is decoded into a reader: its tile takes the frames", stream);
}

/* The tile window a reader-bound codec shows its frames in (held), or NULL. */
static NWin *frames_target_take(void *codec)
{
    NWin *w = NULL;
    FramesTarget *best = NULL;
    int i;
    AcquireSRWLockExclusive(&s_targets_lock);
    for (i = 0; i < N_TARGET; i++)
        if (s_targets[i].win && s_targets[i].taker == codec) { best = &s_targets[i]; break; }
    if (!best) {
        for (i = 0; i < N_TARGET; i++) {
            FramesTarget *t = &s_targets[i];
            if (t->win && !t->taker && (!best || t->seq < best->seq)) best = t;
        }
        if (best) {
            best->taker = codec;
            say("[mediacodec] a decoder with no window shows its frames in the tile of stream %s", best->stream);
        }
    }
    if (best) { w = best->win; win_acquire(w); }
    ReleaseSRWLockExclusive(&s_targets_lock);
    return w;
}

static void frames_target_drop(void *codec)
{
    int i;
    AcquireSRWLockExclusive(&s_targets_lock);
    for (i = 0; i < N_TARGET; i++)
        if (s_targets[i].taker == codec) s_targets[i].taker = NULL;
    ReleaseSRWLockExclusive(&s_targets_lock);
}

static void *win_fromSurface(void *env, void *surface)
{
    NWin *w = win_of(surface);
    (void)env;
    if (!w) {
        say("[mediacodec] ANativeWindow_fromSurface(%p): not a surface of this host", surface);
        return NULL;
    }
    win_acquire(w);
    return w;
}

/* Nothing draws into a window with the CPU here. */
static int32_t win_lock(void *p, void *buffer, void *dirty)
{
    static int told;
    (void)buffer; (void)dirty;
    if (!told++) say("[mediacodec] ANativeWindow_lock(%p) refused: no CPU drawing into a window", p);
    return -22;
}
static int32_t win_unlockAndPost(void *p) { (void)p; return -22; }

static int32_t reader_make(int32_t w, int32_t h, int32_t format, uint64_t usage, int32_t max_images, void **out)
{
    Reader *r;
    if (!out) return AMEDIA_ERROR_INVALID_PARAMETER;
    r = (Reader *)calloc(1, sizeof(Reader));
    if (!r) return AMEDIA_ERROR_UNKNOWN;
    r->magic = READER_MAGIC;
    r->width = w; r->height = h; r->format = format; r->usage = usage; r->max_images = max_images;
    r->window.magic = WIN_MAGIC;
    r->window.kind = WIN_READER;
    r->window.refs = 1;
    r->window.width = w; r->window.height = h; r->window.format = format;
    r->window.owner = r;
    r->refs = 1;
    InitializeSRWLock(&r->lock);
    *out = r;
    say("[mediacodec] image reader %dx%d format %#x usage %#llx, %d images: %s",
        w, h, format, (unsigned long long)usage, max_images,
        borg_egl_active() ? "its images come (EGL)" : "its images will not come");
    return AMEDIA_OK;
}

static int32_t reader_new(int32_t w, int32_t h, int32_t format, int32_t max_images, void **out)
{
    return reader_make(w, h, format, 0, max_images, out);
}

static int32_t reader_newWithUsage(int32_t w, int32_t h, int32_t format, uint64_t usage, int32_t max_images, void **out)
{
    return reader_make(w, h, format, usage, max_images, out);
}

static void reader_unref(Reader *r)
{
    int i;
    if (!r || InterlockedDecrement(&r->refs) != 0) return;
    for (i = 0; i < r->queued; i++) ahb_release(r->queue[i]);
    if (r->delivered || r->dropped)
        say("[mediacodec] image reader %dx%d gone: %ld images, %ld dropped", r->width, r->height,
            r->delivered, r->dropped);
    free(r);
}

static void reader_delete(void *p)
{
    Reader *r = reader_of(p);
    if (!r) return;
    AcquireSRWLockExclusive(&r->lock);
    r->magic = 0;
    r->window.magic = 0;
    memset(&r->listener, 0, sizeof(r->listener));
    ReleaseSRWLockExclusive(&r->lock);
    reader_unref(r);
}

static int32_t reader_getWindow(void *p, void **out)
{
    Reader *r = reader_of(p);
    if (!r || !out) return AMEDIA_ERROR_INVALID_PARAMETER;
    *out = &r->window;
    return AMEDIA_OK;
}

static int32_t reader_setImageListener(void *p, const ImageListener *l)
{
    Reader *r = reader_of(p);
    if (!r) return AMEDIA_ERROR_INVALID_PARAMETER;
    AcquireSRWLockExclusive(&r->lock);
    if (l) r->listener = *l; else memset(&r->listener, 0, sizeof(r->listener));
    ReleaseSRWLockExclusive(&r->lock);
    return AMEDIA_OK;
}

/* ---- telling listeners, on a thread of their own (Android's looper) ---- */

#define NOTIFY_MAX 64
static Reader *s_notify[NOTIFY_MAX];
static int s_notify_n;
static CRITICAL_SECTION s_notify_lock;
static CONDITION_VARIABLE s_notify_cv;
static volatile LONG s_notify_started;

static DWORD WINAPI notify_main(LPVOID unused)
{
    (void)unused;
    for (;;) {
        Reader *r;
        ImageListener l;
        int i;
        EnterCriticalSection(&s_notify_lock);
        while (!s_notify_n) SleepConditionVariableCS(&s_notify_cv, &s_notify_lock, INFINITE);
        r = s_notify[0];
        for (i = 1; i < s_notify_n; i++) s_notify[i - 1] = s_notify[i];
        s_notify_n--;
        LeaveCriticalSection(&s_notify_lock);
        AcquireSRWLockShared(&r->lock);
        l = r->listener;
        i = r->magic == READER_MAGIC;
        ReleaseSRWLockShared(&r->lock);
        if (i && l.onImageAvailable) l.onImageAvailable(l.context, r);
        reader_unref(r);
    }
    return 0;
}

static void notify(Reader *r)
{
    if (InterlockedCompareExchange(&s_notify_started, 1, 0) == 0) {
        HANDLE t;
        InitializeCriticalSectionEx(&s_notify_lock, 0, 0);
        InitializeConditionVariable(&s_notify_cv);
        t = CreateThread(NULL, 1024 * 1024, notify_main, NULL, 0, NULL);
        if (t) CloseHandle(t);
        InterlockedExchange(&s_notify_started, 2);
    }
    while (s_notify_started != 2) Sleep(0);
    InterlockedIncrement(&r->refs);
    EnterCriticalSection(&s_notify_lock);
    if (s_notify_n < NOTIFY_MAX) {
        s_notify[s_notify_n++] = r;
        WakeConditionVariable(&s_notify_cv);
        r = NULL;
    }
    LeaveCriticalSection(&s_notify_lock);
    if (r) reader_unref(r);      /* full: it will hear of the next one */
}

/* A frame rendered into a reader: an image to acquire. */
static void reader_push(Reader *r, const WpVideoFrame *f)
{
    Ahb *a, *old = NULL;
    int pw, ph;
    if (!f->gpu) return;
    a = (Ahb *)calloc(1, sizeof(Ahb));
    if (!a) return;
    pw = f->crop_right - f->crop_left + 1;
    ph = f->crop_bottom - f->crop_top + 1;
    a->magic = AHB_MAGIC;
    a->refs = 1;
    a->frame = *f;
    a->frame.nv12 = NULL;
    a->width = pw > 0 ? pw : f->width;
    a->height = ph > 0 ? ph : f->height;
    a->format = r->format;
    a->usage = r->usage;
    wp_video_frame_hold(&a->frame);
    AcquireSRWLockExclusive(&r->lock);
    if (r->queued == READER_QUEUE) {          /* nobody is taking them: the oldest goes */
        int i;
        old = r->queue[0];
        for (i = 1; i < r->queued; i++) { r->queue[i - 1] = r->queue[i]; r->queue_ts[i - 1] = r->queue_ts[i]; }
        r->queued--;
        r->dropped++;
    }
    r->queue[r->queued] = a;
    r->queue_ts[r->queued] = (int64_t)f->cookie * 1000;
    r->queued++;
    ReleaseSRWLockExclusive(&r->lock);
    if (old) ahb_release(old);
    notify(r);
}

static int32_t reader_take(void *p, void **image, int latest)
{
    Reader *r = reader_of(p);
    Image *img;
    Ahb *a = NULL, *drop[READER_QUEUE];
    int64_t ts = 0;
    int ndrop = 0, i, max_out;
    if (image) *image = NULL;
    if (!r || !image) return AMEDIA_ERROR_INVALID_PARAMETER;
    AcquireSRWLockExclusive(&r->lock);
    max_out = r->max_images > 0 ? r->max_images : 1;
    if (r->queued == 0) {
        ReleaseSRWLockExclusive(&r->lock);
        return AMEDIA_IMGREADER_NO_BUFFER_AVAILABLE;
    }
    if (r->out >= max_out) {
        ReleaseSRWLockExclusive(&r->lock);
        return AMEDIA_IMGREADER_MAX_IMAGES_ACQUIRED;
    }
    if (latest) {
        for (i = 0; i < r->queued - 1; i++) drop[ndrop++] = r->queue[i];
        a = r->queue[r->queued - 1];
        ts = r->queue_ts[r->queued - 1];
        r->queued = 0;
    } else {
        a = r->queue[0];
        ts = r->queue_ts[0];
        for (i = 1; i < r->queued; i++) { r->queue[i - 1] = r->queue[i]; r->queue_ts[i - 1] = r->queue_ts[i]; }
        r->queued--;
    }
    r->out++;
    r->delivered++;
    r->dropped += ndrop;
    InterlockedIncrement(&r->refs);
    ReleaseSRWLockExclusive(&r->lock);
    for (i = 0; i < ndrop; i++) ahb_release(drop[i]);
    img = (Image *)calloc(1, sizeof(Image));
    if (!img) {
        ahb_release(a);
        AcquireSRWLockExclusive(&r->lock);
        r->out--;
        ReleaseSRWLockExclusive(&r->lock);
        reader_unref(r);
        return AMEDIA_ERROR_UNKNOWN;
    }
    img->magic = IMAGE_MAGIC;
    img->reader = r;
    img->ahb = a;             /* the queue's reference is the image's now */
    img->ts_ns = ts;
    *image = img;
    return AMEDIA_OK;
}

static int32_t reader_acquireLatest(void *p, void **image) { return reader_take(p, image, 1); }
static int32_t reader_acquireNext(void *p, void **image) { return reader_take(p, image, 0); }

static int32_t reader_getWidth(void *p, int32_t *v) { Reader *r = reader_of(p); if (!r || !v) return AMEDIA_ERROR_INVALID_PARAMETER; *v = r->width; return 0; }
static int32_t reader_getHeight(void *p, int32_t *v) { Reader *r = reader_of(p); if (!r || !v) return AMEDIA_ERROR_INVALID_PARAMETER; *v = r->height; return 0; }
static int32_t reader_getFormat(void *p, int32_t *v) { Reader *r = reader_of(p); if (!r || !v) return AMEDIA_ERROR_INVALID_PARAMETER; *v = r->format; return 0; }
static int32_t reader_getMaxImages(void *p, int32_t *v) { Reader *r = reader_of(p); if (!r || !v) return AMEDIA_ERROR_INVALID_PARAMETER; *v = r->max_images; return 0; }

static void image_delete(void *p)
{
    Image *img = image_of(p);
    Reader *r;
    if (!img) return;
    img->magic = 0;
    r = img->reader;
    ahb_release(img->ahb);
    AcquireSRWLockExclusive(&r->lock);
    r->out--;
    ReleaseSRWLockExclusive(&r->lock);
    reader_unref(r);
    free(img);
}
static void image_deleteAsync(void *p, int fence) { (void)fence; image_delete(p); }

typedef struct { int32_t left, top, right, bottom; } ImageCrop;

static int32_t image_getTimestamp(void *p, int64_t *ts)
{
    Image *img = image_of(p);
    if (!img || !ts) return AMEDIA_ERROR_INVALID_PARAMETER;
    *ts = img->ts_ns;
    return AMEDIA_OK;
}
static int32_t image_getCropRect(void *p, ImageCrop *c)
{
    Image *img = image_of(p);
    if (!img || !c) return AMEDIA_ERROR_INVALID_PARAMETER;
    /* the buffer is the picture: converted from the crop on import */
    c->left = 0; c->top = 0; c->right = img->ahb->width; c->bottom = img->ahb->height;
    return AMEDIA_OK;
}
static int32_t image_getWidth(void *p, int32_t *v) { Image *i = image_of(p); if (!i || !v) return AMEDIA_ERROR_INVALID_PARAMETER; *v = i->ahb->width; return 0; }
static int32_t image_getHeight(void *p, int32_t *v) { Image *i = image_of(p); if (!i || !v) return AMEDIA_ERROR_INVALID_PARAMETER; *v = i->ahb->height; return 0; }
static int32_t image_getFormat(void *p, int32_t *v) { Image *i = image_of(p); if (!i || !v) return AMEDIA_ERROR_INVALID_PARAMETER; *v = i->ahb->format; return 0; }
static int32_t image_getNumberOfPlanes(void *p, int32_t *v) { Image *i = image_of(p); if (!i || !v) return AMEDIA_ERROR_INVALID_PARAMETER; *v = 0; return 0; }
/* the image's buffer, which stays the image's (the caller acquires it to keep it) */
static int32_t image_getHardwareBuffer(void *p, void **out)
{
    Image *img = image_of(p);
    if (!img || !out) return AMEDIA_ERROR_INVALID_PARAMETER;
    *out = img->ahb;
    return AMEDIA_OK;
}

/* ================================================================ */
/* AMediaCodec                                                       */
/* ================================================================ */

#define CODEC_MAGIC 0x4d436f64u
#define N_IN  4
#define N_OUT 8

enum { IN_FREE = 0, IN_APP, IN_QUEUED, IN_DECODING };
enum { OUT_FREE = 0, OUT_READY, OUT_APP };

typedef struct {
    int width, height, cl, ct, cr, cb, stride, slice;
} Layout;

typedef struct {
    int32_t offset;
    int32_t size;
    int64_t presentationTimeUs;
    uint32_t flags;
} BufferInfo;   /* AMediaCodecBufferInfo */

typedef struct Codec {
    uint32_t magic;
    CRITICAL_SECTION lock;
    CONDITION_VARIABLE cv;
    char name[64];
    int width, height;
    int cpu;                  /* ByteBuffer output */
    void *window;
    int configured, started, stopping, opened, open_failed;
    HANDLE worker;
    WpVideoDec *dec;

    uint8_t *in_buf[N_IN];
    size_t in_cap;
    int in_state[N_IN];
    size_t in_len[N_IN];
    uint64_t in_pts[N_IN];
    int in_fifo[N_IN], in_head, in_count;

    WpVideoFrame out[N_OUT];
    Layout out_layout[N_OUT];
    int out_state[N_OUT];
    int out_fifo[N_OUT], out_head, out_count;

    Layout told;              /* the layout the engine was last given (-2) */
    int told_any;

    long frames_in, frames_out, rendered, dropped, shown;
} Codec;

static Codec *codec_of(void *p) { Codec *c = (Codec *)p; return (c && c->magic == CODEC_MAGIC) ? c : NULL; }

static Codec *codec_new(const char *why)
{
    Codec *c = (Codec *)calloc(1, sizeof(Codec));
    if (!c) return NULL;
    c->magic = CODEC_MAGIC;
    InitializeCriticalSectionEx(&c->lock, 0, 0);
    InitializeConditionVariable(&c->cv);
    strcpy(c->name, "c2.phoenicia.avc.decoder");
    say("[mediacodec] H.264 decoder made (%s)", why);
    return c;
}

static void *mc_createDecoderByType(const char *mime)
{
    if (mime && strcmp(mime, "video/avc") == 0) return codec_new("by type");
    say("[mediacodec] no decoder for %s", mime ? mime : "(null)");
    return NULL;
}

static void *mc_createCodecByName(const char *name)
{
    if (name && strstr(name, "avc") && !strstr(name, "encoder")) return codec_new(name);
    say("[mediacodec] no codec named %s", name ? name : "(null)");
    return NULL;
}

static void *mc_createEncoderByType(const char *mime)
{
    say("[mediacodec] no encoder for %s (yet): the engine encodes in software", mime ? mime : "(null)");
    return NULL;
}

static int32_t mc_configure(void *p, void *format, void *window, void *crypto, uint32_t flags)
{
    Codec *c = codec_of(p);
    int32_t w = 0, h = 0, cf = -1;
    (void)crypto;
    if (!c) return AMEDIA_ERROR_INVALID_OBJECT;
    if (flags & CONFIGURE_FLAG_ENCODE) return AMEDIA_ERROR_UNSUPPORTED;
    fmt_getInt32(format, "width", &w);
    fmt_getInt32(format, "height", &h);
    fmt_getInt32(format, "color-format", &cf);
    EnterCriticalSection(&c->lock);
    c->width = w > 0 ? w : 1280;
    c->height = h > 0 ? h : 720;
    win_acquire(window);
    win_release(c->window);
    c->window = window;
    c->cpu = window == NULL;
    c->configured = 1;
    LeaveCriticalSection(&c->lock);
    say("[mediacodec] configure %dx%d, color-format %d, %s (%s)", w, h, cf,
        window ? "onto a window: frames stay on the GPU" : "no window: frames read back as NV12",
        fmt_toString(format));
    return AMEDIA_OK;
}

static void wake(Codec *c) { WakeAllConditionVariable(&c->cv); }

static int same_layout(const Layout *a, const Layout *b)
{
    return memcmp(a, b, sizeof(*a)) == 0;
}

/* The decoder's thread: opens the decoder (COM wants a thread of its own
   making), then feeds it whatever was queued and files what comes out. */
static DWORD WINAPI worker_main(LPVOID arg)
{
    Codec *c = (Codec *)arg;
    CoInitializeEx(NULL, COINIT_MULTITHREADED);
    {
        WpVideoDec *d = wp_video_dec_open(c->width, c->height, c->cpu);
        EnterCriticalSection(&c->lock);
        c->dec = d;
        c->opened = 1;
        c->open_failed = d == NULL;
        LeaveCriticalSection(&c->lock);
        wake(c);
        if (!d) { CoUninitialize(); return 0; }
    }
    for (;;) {
        int idx;
        WpVideoFrame f;
        EnterCriticalSection(&c->lock);
        while (!c->stopping && c->in_count == 0)
            SleepConditionVariableCS(&c->cv, &c->lock, INFINITE);
        if (c->stopping) { LeaveCriticalSection(&c->lock); break; }
        idx = c->in_fifo[c->in_head];
        c->in_head = (c->in_head + 1) % N_IN;
        c->in_count--;
        c->in_state[idx] = IN_DECODING;
        LeaveCriticalSection(&c->lock);

        wp_video_dec_feed(c->dec, c->in_buf[idx], c->in_len[idx], c->in_pts[idx]);

        EnterCriticalSection(&c->lock);
        c->in_state[idx] = IN_FREE;
        c->frames_in++;
        while (wp_video_dec_take(c->dec, &f)) {
            int o = -1, i;
            while (!c->stopping) {
                for (i = 0; i < N_OUT; i++) if (c->out_state[i] == OUT_FREE) { o = i; break; }
                if (o >= 0) break;
                SleepConditionVariableCS(&c->cv, &c->lock, 100);
            }
            if (o < 0) { wp_video_dec_release(c->dec, &f); c->dropped++; continue; }
            c->out[o] = f;
            c->out_layout[o].width = f.width;
            c->out_layout[o].height = f.height;
            c->out_layout[o].cl = f.crop_left;
            c->out_layout[o].ct = f.crop_top;
            c->out_layout[o].cr = f.crop_right;
            c->out_layout[o].cb = f.crop_bottom;
            c->out_layout[o].stride = f.stride;
            c->out_layout[o].slice = f.slice_height;
            c->out_state[o] = OUT_READY;
            c->out_fifo[(c->out_head + c->out_count) % N_OUT] = o;
            c->out_count++;
        }
        LeaveCriticalSection(&c->lock);
        wake(c);
    }
    CoUninitialize();
    return 0;
}

static int32_t mc_start(void *p)
{
    Codec *c = codec_of(p);
    size_t cap;
    int i;
    if (!c) return AMEDIA_ERROR_INVALID_OBJECT;
    if (!c->configured) return AMEDIA_ERROR_INVALID_OPERATION;
    if (c->started) return AMEDIA_OK;
    cap = (size_t)c->width * c->height * 3 / 2;
    if (cap < 1024 * 1024) cap = 1024 * 1024;
    for (i = 0; i < N_IN; i++) {
        if (!c->in_buf[i] || c->in_cap < cap) {
            free(c->in_buf[i]);
            c->in_buf[i] = (uint8_t *)malloc(cap);
            if (!c->in_buf[i]) return AMEDIA_ERROR_UNKNOWN;
        }
        c->in_state[i] = IN_FREE;
    }
    c->in_cap = cap;
    c->in_head = c->in_count = 0;
    c->out_head = c->out_count = 0;
    memset(c->out_state, 0, sizeof(c->out_state));
    c->told_any = 0;
    c->stopping = 0;
    c->opened = 0;
    c->open_failed = 0;
    c->worker = CreateThread(NULL, 256 * 1024, worker_main, c, 0, NULL);
    if (!c->worker) return AMEDIA_ERROR_UNKNOWN;
    EnterCriticalSection(&c->lock);
    while (!c->opened) SleepConditionVariableCS(&c->cv, &c->lock, INFINITE);
    LeaveCriticalSection(&c->lock);
    if (c->open_failed) {
        WaitForSingleObjectEx(c->worker, INFINITE, FALSE);
        CloseHandle(c->worker);
        c->worker = NULL;
        say("[mediacodec] start: the phone's decoder did not open");
        return AMEDIA_ERROR_UNKNOWN;
    }
    c->started = 1;
    say("[mediacodec] started");
    return AMEDIA_OK;
}

static int32_t mc_stop(void *p)
{
    Codec *c = codec_of(p);
    int i;
    if (!c) return AMEDIA_ERROR_INVALID_OBJECT;
    if (!c->started) return AMEDIA_OK;
    EnterCriticalSection(&c->lock);
    c->stopping = 1;
    LeaveCriticalSection(&c->lock);
    wake(c);
    if (c->worker) {
        WaitForSingleObjectEx(c->worker, INFINITE, FALSE);
        CloseHandle(c->worker);
        c->worker = NULL;
    }
    for (i = 0; i < N_OUT; i++)
        if (c->out_state[i] != OUT_FREE) { wp_video_dec_release(c->dec, &c->out[i]); c->out_state[i] = OUT_FREE; }
    wp_video_dec_close(c->dec);
    c->dec = NULL;
    c->started = 0;
    say("[mediacodec] stopped: %ld access units in, %ld frames out (%ld rendered, %ld shown, %ld dropped)",
        c->frames_in, c->frames_out, c->rendered, c->shown, c->dropped);
    return AMEDIA_OK;
}

static int32_t mc_delete(void *p)
{
    Codec *c = codec_of(p);
    int i;
    if (!c) return AMEDIA_ERROR_INVALID_OBJECT;
    mc_stop(c);
    for (i = 0; i < N_IN; i++) free(c->in_buf[i]);
    win_release(c->window);
    c->window = NULL;
    frames_target_drop(c);
    c->magic = 0;
    DeleteCriticalSection(&c->lock);
    free(c);
    return AMEDIA_OK;
}

static int32_t mc_flush(void *p) { return codec_of(p) ? AMEDIA_OK : AMEDIA_ERROR_INVALID_OBJECT; }

static DWORD wait_ms(int64_t timeout_us)
{
    if (timeout_us < 0) return INFINITE;
    if (timeout_us == 0) return 0;
    return (DWORD)((timeout_us + 999) / 1000);
}

static int32_t mc_dequeueInputBuffer(void *p, int64_t timeout_us)
{
    Codec *c = codec_of(p);
    DWORD ms = wait_ms(timeout_us);
    ULONGLONG until = GetTickCount64() + (ms == INFINITE ? 0 : ms);
    int i, r = INFO_TRY_AGAIN_LATER;
    if (!c) return AMEDIA_ERROR_INVALID_OBJECT;
    EnterCriticalSection(&c->lock);
    for (;;) {
        if (c->started && !c->stopping)
            for (i = 0; i < N_IN; i++) if (c->in_state[i] == IN_FREE) { c->in_state[i] = IN_APP; r = i; break; }
        if (r >= 0 || ms == 0) break;
        if (ms != INFINITE) {
            ULONGLONG now = GetTickCount64();
            if (now >= until) break;
            SleepConditionVariableCS(&c->cv, &c->lock, (DWORD)(until - now));
        } else {
            SleepConditionVariableCS(&c->cv, &c->lock, INFINITE);
        }
    }
    LeaveCriticalSection(&c->lock);
    return r;
}

static uint8_t *mc_getInputBuffer(void *p, size_t idx, size_t *out_size)
{
    Codec *c = codec_of(p);
    if (!c || idx >= N_IN || c->in_state[idx] != IN_APP) { if (out_size) *out_size = 0; return NULL; }
    if (out_size) *out_size = c->in_cap;
    return c->in_buf[idx];
}

static int32_t mc_queueInputBuffer(void *p, size_t idx, int32_t offset, size_t size, uint64_t pts, uint32_t flags)
{
    Codec *c = codec_of(p);
    (void)flags;
    if (!c) return AMEDIA_ERROR_INVALID_OBJECT;
    if (idx >= N_IN || offset < 0 || (size_t)offset + size > c->in_cap) return AMEDIA_ERROR_INVALID_PARAMETER;
    EnterCriticalSection(&c->lock);
    if (c->in_state[idx] != IN_APP) { LeaveCriticalSection(&c->lock); return AMEDIA_ERROR_INVALID_OPERATION; }
    if (offset) memmove(c->in_buf[idx], c->in_buf[idx] + offset, size);
    c->in_len[idx] = size;
    c->in_pts[idx] = pts;
    if (size == 0) {
        c->in_state[idx] = IN_FREE;       /* an empty buffer (end of stream): nothing to decode */
    } else {
        c->in_state[idx] = IN_QUEUED;
        c->in_fifo[(c->in_head + c->in_count) % N_IN] = (int)idx;
        c->in_count++;
    }
    LeaveCriticalSection(&c->lock);
    wake(c);
    return AMEDIA_OK;
}

static int32_t mc_dequeueOutputBuffer(void *p, BufferInfo *info, int64_t timeout_us)
{
    Codec *c = codec_of(p);
    DWORD ms = wait_ms(timeout_us);
    ULONGLONG until = GetTickCount64() + (ms == INFINITE ? 0 : ms);
    int r = INFO_TRY_AGAIN_LATER;
    if (!c) return AMEDIA_ERROR_INVALID_OBJECT;
    EnterCriticalSection(&c->lock);
    for (;;) {
        if (c->started && c->out_count > 0) {
            int o = c->out_fifo[c->out_head];
            if (!c->told_any || !same_layout(&c->told, &c->out_layout[o])) {
                c->told = c->out_layout[o];
                c->told_any = 1;
                r = INFO_OUTPUT_FORMAT_CHANGED;
                say("[mediacodec] output format: %dx%d, picture %d,%d-%d,%d, stride %d, slice height %d",
                    c->told.width, c->told.height, c->told.cl, c->told.ct, c->told.cr, c->told.cb,
                    c->told.stride, c->told.slice);
                break;
            }
            c->out_head = (c->out_head + 1) % N_OUT;
            c->out_count--;
            c->out_state[o] = OUT_APP;
            if (info) {
                info->offset = 0;
                info->size = c->cpu ? (int32_t)c->out[o].nv12_size : 0;
                info->presentationTimeUs = (int64_t)c->out[o].cookie;
                info->flags = 0;
            }
            if (c->frames_out++ == 0) say("[mediacodec] the first frame is out");
            r = o;
            break;
        }
        if (ms == 0) break;
        if (ms != INFINITE) {
            ULONGLONG now = GetTickCount64();
            if (now >= until) break;
            SleepConditionVariableCS(&c->cv, &c->lock, (DWORD)(until - now));
        } else {
            SleepConditionVariableCS(&c->cv, &c->lock, INFINITE);
        }
    }
    LeaveCriticalSection(&c->lock);
    return r;
}

static void *mc_getOutputFormat(void *p)
{
    Codec *c = codec_of(p);
    void *f;
    Layout l;
    if (!c) return NULL;
    f = fmt_new();
    if (!f) return NULL;
    EnterCriticalSection(&c->lock);
    if (c->told_any) {
        l = c->told;
    } else {
        l.width = c->width; l.height = c->height;
        l.cl = 0; l.ct = 0; l.cr = c->width - 1; l.cb = c->height - 1;
        l.stride = c->width; l.slice = c->height;
    }
    LeaveCriticalSection(&c->lock);
    fmt_setString(f, "mime", "video/raw");
    fmt_setInt32(f, "width", l.width);
    fmt_setInt32(f, "height", l.height);
    fmt_setInt32(f, "color-format", 21);
    fmt_setInt32(f, "stride", l.stride);
    fmt_setInt32(f, "slice-height", l.slice);
    fmt_setInt32(f, "crop-left", l.cl);
    fmt_setInt32(f, "crop-top", l.ct);
    fmt_setInt32(f, "crop-right", l.cr);
    fmt_setInt32(f, "crop-bottom", l.cb);
    fmt_setRect(f, "crop", l.cl, l.ct, l.cr, l.cb);
    return f;
}

static void *mc_getInputFormat(void *p) { (void)p; return NULL; }

static uint8_t *mc_getOutputBuffer(void *p, size_t idx, size_t *out_size)
{
    Codec *c = codec_of(p);
    if (!c || idx >= N_OUT || c->out_state[idx] != OUT_APP || !c->out[idx].nv12) {
        if (out_size) *out_size = 0;
        return NULL;
    }
    if (out_size) *out_size = c->out[idx].nv12_size;
    return c->out[idx].nv12;
}

static int32_t mc_releaseOutputBuffer(void *p, size_t idx, int render)
{
    Codec *c = codec_of(p);
    NWin *w = NULL;
    if (!c) return AMEDIA_ERROR_INVALID_OBJECT;
    if (idx >= N_OUT) return AMEDIA_ERROR_INVALID_PARAMETER;
    EnterCriticalSection(&c->lock);
    if (c->out_state[idx] != OUT_APP) { LeaveCriticalSection(&c->lock); return AMEDIA_ERROR_INVALID_OPERATION; }
    /* Rendered into a tile's window, the frame is shown; into a reader's it
       goes nowhere (its images are never read here). */
    int to_reader = 0;
    Reader *reader = NULL;
    if (render) {
        c->rendered++;
        w = win_of(c->window);
        if (w && w->kind == WIN_TILE && c->out[idx].gpu) win_acquire(w);
        else {
            /* a decoder reader (not the 16x16 placeholder a codec is parked on) */
            to_reader = w && w->kind == WIN_READER && w->width >= 64 && c->out[idx].gpu;
            if (to_reader && borg_egl_active()) {
                /* with EGL, the engine reads the reader's images and draws them itself */
                reader = (Reader *)w->owner;
                InterlockedIncrement(&reader->refs);
                to_reader = 0;
            }
            w = NULL;
        }
    }
    LeaveCriticalSection(&c->lock);
    if (reader) {
        if (reader->magic == READER_MAGIC) reader_push(reader, &c->out[idx]);
        reader_unref(reader);
    }
    if (to_reader) w = frames_target_take(c);
    if (w) {
        /* the frame stays the engine's (OUT_APP) while it is drawn */
        if (wp_video_view_present(w->view, &c->out[idx]) == 0) c->shown++;
        win_release(w);
    }
    EnterCriticalSection(&c->lock);
    wp_video_dec_release(c->dec, &c->out[idx]);
    c->out_state[idx] = OUT_FREE;
    LeaveCriticalSection(&c->lock);
    wake(c);
    return AMEDIA_OK;
}

static int32_t mc_releaseOutputBufferAtTime(void *p, size_t idx, int64_t ns)
{
    (void)ns;
    return mc_releaseOutputBuffer(p, idx, 1);
}

static int32_t mc_setOutputSurface(void *p, void *window)
{
    Codec *c = codec_of(p);
    NWin *w = win_of(window);
    if (!c) return AMEDIA_ERROR_INVALID_OBJECT;
    win_acquire(window);
    EnterCriticalSection(&c->lock);
    win_release(c->window);
    c->window = window;
    LeaveCriticalSection(&c->lock);
    frames_target_drop(c);      /* a window of its own now, or parked */
    say("[mediacodec] output moved to %s window %dx%d",
        w ? (w->kind == WIN_READER ? "a reader's" : "a tile's") : "an unknown",
        w ? w->width : 0, w ? w->height : 0);
    return AMEDIA_OK;
}

static int32_t mc_getName(void *p, char **out)
{
    Codec *c = codec_of(p);
    if (!c || !out) return AMEDIA_ERROR_INVALID_PARAMETER;
    *out = _strdup(c->name);
    return *out ? AMEDIA_OK : AMEDIA_ERROR_UNKNOWN;
}

static void mc_releaseName(void *p, char *name) { (void)p; free(name); }
static int mc_actionIsRecoverable(int32_t code) { (void)code; return 0; }
static int mc_actionIsTransient(int32_t code) { (void)code; return 0; }
static int32_t mc_signalEndOfInputStream(void *p) { return codec_of(p) ? AMEDIA_OK : AMEDIA_ERROR_INVALID_OBJECT; }

void borg_mediacodec_register(void)
{
#define REG(name, fn) elf_register_symbol(name, (void *)(fn))
    REG("AMediaFormat_new", fmt_new);
    REG("AMediaFormat_delete", fmt_delete);
    REG("AMediaFormat_toString", fmt_toString);
    REG("AMediaFormat_setInt32", fmt_setInt32);
    REG("AMediaFormat_setInt64", fmt_setInt64);
    REG("AMediaFormat_setFloat", fmt_setFloat);
    REG("AMediaFormat_setDouble", fmt_setDouble);
    REG("AMediaFormat_setSize", fmt_setSize);
    REG("AMediaFormat_setString", fmt_setString);
    REG("AMediaFormat_setRect", fmt_setRect);
    REG("AMediaFormat_setBuffer", fmt_setBuffer);
    REG("AMediaFormat_getInt32", fmt_getInt32);
    REG("AMediaFormat_getInt64", fmt_getInt64);
    REG("AMediaFormat_getFloat", fmt_getFloat);
    REG("AMediaFormat_getDouble", fmt_getDouble);
    REG("AMediaFormat_getSize", fmt_getSize);
    REG("AMediaFormat_getString", fmt_getString);
    REG("AMediaFormat_getRect", fmt_getRect);
    REG("AMediaFormat_getBuffer", fmt_getBuffer);

    REG("AMediaCodec_createDecoderByType", mc_createDecoderByType);
    REG("AMediaCodec_createCodecByName", mc_createCodecByName);
    REG("AMediaCodec_createEncoderByType", mc_createEncoderByType);
    REG("AMediaCodec_configure", mc_configure);
    REG("AMediaCodec_start", mc_start);
    REG("AMediaCodec_stop", mc_stop);
    REG("AMediaCodec_delete", mc_delete);
    REG("AMediaCodec_flush", mc_flush);
    REG("AMediaCodec_dequeueInputBuffer", mc_dequeueInputBuffer);
    REG("AMediaCodec_getInputBuffer", mc_getInputBuffer);
    REG("AMediaCodec_queueInputBuffer", mc_queueInputBuffer);
    REG("AMediaCodec_dequeueOutputBuffer", mc_dequeueOutputBuffer);
    REG("AMediaCodec_getOutputFormat", mc_getOutputFormat);
    REG("AMediaCodec_getInputFormat", mc_getInputFormat);
    REG("AMediaCodec_getOutputBuffer", mc_getOutputBuffer);
    REG("AMediaCodec_releaseOutputBuffer", mc_releaseOutputBuffer);
    REG("AMediaCodec_releaseOutputBufferAtTime", mc_releaseOutputBufferAtTime);
    REG("AMediaCodec_setOutputSurface", mc_setOutputSurface);
    REG("AMediaCodec_signalEndOfInputStream", mc_signalEndOfInputStream);
    REG("AMediaCodec_getName", mc_getName);
    REG("AMediaCodec_releaseName", mc_releaseName);
    REG("AMediaCodecActionCode_isRecoverable", mc_actionIsRecoverable);
    REG("AMediaCodecActionCode_isTransient", mc_actionIsTransient);
    /* AMediaCodec_setAsyncNotifyCallback is left out on purpose: without
       it the engine polls, which is what this is built for. */

    REG("AImageReader_new", reader_new);
    REG("AImageReader_newWithUsage", reader_newWithUsage);
    REG("AImageReader_delete", reader_delete);
    REG("AImageReader_getWindow", reader_getWindow);
    REG("AImageReader_setImageListener", reader_setImageListener);
    REG("AImageReader_acquireLatestImage", reader_acquireLatest);
    REG("AImageReader_acquireNextImage", reader_acquireNext);
    REG("AImageReader_getWidth", reader_getWidth);
    REG("AImageReader_getHeight", reader_getHeight);
    REG("AImageReader_getFormat", reader_getFormat);
    REG("AImageReader_getMaxImages", reader_getMaxImages);
    REG("AImage_delete", image_delete);
    REG("AImage_getTimestamp", image_getTimestamp);
    REG("AImage_getCropRect", image_getCropRect);
    REG("AImage_getHardwareBuffer", image_getHardwareBuffer);
    /* the rest only with EGL wanted: without it, the engine is better off
       not finding hardware buffers at all (it then never tries them) */
    if (borg_egl_wanted()) {
        REG("AImage_getWidth", image_getWidth);
        REG("AImage_getHeight", image_getHeight);
        REG("AImage_getFormat", image_getFormat);
        REG("AImage_getNumberOfPlanes", image_getNumberOfPlanes);
        REG("AImage_deleteAsync", image_deleteAsync);
        REG("AHardwareBuffer_acquire", ahb_acquire);
        REG("AHardwareBuffer_release", ahb_release);
        REG("AHardwareBuffer_describe", ahb_describe);
        REG("AHardwareBuffer_allocate", ahb_allocate);
        REG("AHardwareBuffer_lock", ahb_lock);
        REG("AHardwareBuffer_unlock", ahb_unlock);
        REG("AHardwareBuffer_fromHardwareBuffer", ahb_fromHardwareBuffer);
    }

    REG("ANativeWindow_acquire", win_acquire);
    REG("ANativeWindow_release", win_release);
    REG("ANativeWindow_getWidth", win_getWidth);
    REG("ANativeWindow_getHeight", win_getHeight);
    REG("ANativeWindow_getFormat", win_getFormat);
    REG("ANativeWindow_setBuffersGeometry", win_setBuffersGeometry);
    REG("ANativeWindow_fromSurface", win_fromSurface);
    REG("ANativeWindow_lock", win_lock);
    REG("ANativeWindow_unlockAndPost", win_unlockAndPost);
#undef REG
}

#else /* !_WIN32 */

void borg_mediacodec_register(void) { }

#endif
