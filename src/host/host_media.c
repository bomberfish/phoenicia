#include "msvc_compat.h"
/*
 * host_media.c — the guest's MediaPicker module (41): attachments.
 *
 * The guest never sees a path.  It asks for the photo library or for the
 * system picker, gets file records {handle, name, mime, size, width,
 * height} back in an event, and later hands a handle to read, release or
 * Networking.upload.  Calls and events as in Leyline (modules/nd.java,
 * mh/c1.java); each answer is an event carrying the request's id:
 *
 *   155 capture        -> @picked 334    (the picker has the camera in it)
 *   156 library        -> @library 325   {id, status, files}
 *   157 manageLimited  -> @library 325
 *   158 pick           -> @picked 334    {id, files, [error]}
 *   159 read           -> empty reply, then @read 338 {id, [error]} + bytes
 *   160 release        (nothing)
 *   161 watch          -> @libraryChanged 326, when a listing made behind
 *                         an answer shows other pictures than the answer had
 *   470 describe       -> @described 471 {id, files}
 *
 * The files themselves are the platform's business (wp_media.h).
 */
#include "bridge.h"
#include "bridge_modules.h"
#include "host_events.h"
#include "wire.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

extern void host_log(const char *msg);

#ifdef _WIN32
#include "wp_media.h"

#define K_NAME      394
#define K_HANDLE    400
#define K_ERROR     403
#define K_ID        417
#define K_OFFSET    429
#define K_STATUS    430
#define K_KIND      449
#define K_SIZE      481
#define K_WIDTH     493
#define K_MIME      498
#define K_HEIGHT    499
#define K_MAX       509
#define K_ON        511
#define K_HANDLES   512
#define K_MAX_BYTES 513
#define K_FILES     514
#define K_DIGEST    1715

#define EV_LIBRARY   325
#define EV_CHANGED   326
#define EV_PICKED    334
#define EV_READ      338
#define EV_DESCRIBED 471

static int arg_int(const Wv *obj, uint16_t key, int64_t *out)
{
    const Wv *v = wv_obj_get(obj, key);
    if (!v) return 0;
    if (v->tag == WV_I32) { *out = v->v.i32; return 1; }
    if (v->tag == WV_I64) { *out = v->v.i64; return 1; }
    if (v->tag == WV_F64) { *out = (int64_t)v->v.f64; return 1; }
    return 0;
}

static char *arg_str(const Wv *obj, uint16_t key)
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

/* The answer to library, pick, capture and describe; ctx is the event. */
static void files_event(int32_t id, const char *status, const wp_media_file_t *files, int n,
                        const char *error, void *ctx)
{
    int event = (int)(intptr_t)ctx;
    int with_status = event == EV_LIBRARY;
    WireWriter w;
    uint8_t *args;
    size_t args_len;
    int i;
    char lb[120];

    ww_init(&w);
    ww_object(&w, 2 + (with_status ? 1 : 0) + (error ? 1 : 0));
    ww_u16(&w, K_ID);
    ww_integer(&w, id);
    if (with_status) {
        ww_u16(&w, K_STATUS);
        ww_string_c(&w, status ? status : "granted");
    }
    ww_u16(&w, K_FILES);
    ww_u8(&w, 7);
    ww_i32(&w, n);
    for (i = 0; i < n; i++) {
        const wp_media_file_t *f = &files[i];
        ww_object(&w, 4 + (f->width > 0 ? 1 : 0) + (f->height > 0 ? 1 : 0));
        ww_u16(&w, K_HANDLE);
        ww_string_c(&w, f->handle);
        ww_u16(&w, K_NAME);
        ww_string_c(&w, f->name);
        ww_u16(&w, K_MIME);
        ww_string_c(&w, f->mime);
        ww_u16(&w, K_SIZE);
        ww_long_integer(&w, f->size);
        if (f->width > 0) { ww_u16(&w, K_WIDTH); ww_integer(&w, f->width); }
        if (f->height > 0) { ww_u16(&w, K_HEIGHT); ww_integer(&w, f->height); }
    }
    if (error) {
        ww_u16(&w, K_ERROR);
        ww_string_c(&w, error);
    }
    args = ww_take(&w, &args_len);
    if (args) {
        host_send_event(event, args, args_len, NULL, 0);
        free(args);
    }
    snprintf(lb, sizeof(lb), "[media] event %d for request %d: %d file(s)%s%s", event, (int)id, n,
             error ? ", error: " : "", error ? error : "");
    host_log(lb);
}

static void read_event(int32_t id, const uint8_t *data, size_t len, int64_t total,
                       const char *error, void *ctx)
{
    WireWriter w;
    uint8_t *args;
    size_t args_len;
    (void)total;
    (void)ctx;

    ww_init(&w);
    ww_object(&w, error ? 2 : 1);
    ww_u16(&w, K_ID);
    ww_integer(&w, id);
    if (error) {
        ww_u16(&w, K_ERROR);
        ww_string_c(&w, error);
    }
    args = ww_take(&w, &args_len);
    if (args) {
        host_send_event(EV_READ, args, args_len, error ? NULL : data, error ? 0 : len);
        free(args);
    }
}

/* The library is not what the guest was last told: an empty record, and
   the guest asks for the library again. */
static void library_changed(void *ctx)
{
    WireWriter w;
    uint8_t *args;
    size_t args_len;
    (void)ctx;

    ww_init(&w);
    ww_object(&w, 0);
    args = ww_take(&w, &args_len);
    if (args) {
        host_send_event(EV_CHANGED, args, args_len, NULL, 0);
        free(args);
    }
}

static jobject reply_empty(JNIEnv *env, const FrameHdr *hdr)
{
    WireWriter w;
    uint8_t *a;
    size_t al;
    jobject r;

    ww_init(&w);
    ww_object(&w, 0);
    a = ww_take(&w, &al);
    r = bridge_make_reply(env, hdr, a, al, NULL, 0);
    free(a);
    return r;
}

static jobject media_handler(JNIEnv *env, const FrameHdr *hdr, void *ctx)
{
    WireArena arena;
    Wv args;
    int64_t id = 0, max = 0;
    int have_id;
    jobject reply = NULL;
    (void)ctx;

    wire_arena_init(&arena, 4096);
    if (wire_decode_value(hdr->args, hdr->args_len, &arena, &args) != 0) {
        wire_arena_free(&arena);
        return NULL;
    }
    have_id = arg_int(&args, K_ID, &id);
    arg_int(&args, K_MAX, &max);

    switch (hdr->method) {
    case 156:   /* library */
    case 157:   /* manageLimited */
        if (have_id)
            wp_media_library((int32_t)id, (int)max, files_event, (void *)(intptr_t)EV_LIBRARY);
        break;
    case 155:   /* capture: the phone's picture picker has the camera in it */
        if (have_id)
            wp_media_pick((int32_t)id, "images", 1, files_event, (void *)(intptr_t)EV_PICKED);
        break;
    case 158: { /* pick */
        char *kind = arg_str(&args, K_KIND);
        if (have_id)
            wp_media_pick((int32_t)id, kind, max > 0 ? (int)max : 10, files_event,
                          (void *)(intptr_t)EV_PICKED);
        free(kind);
        break;
    }
    case 159: { /* read */
        char *handle = arg_str(&args, K_HANDLE);
        char *digest = arg_str(&args, K_DIGEST);
        int64_t offset = 0, max_bytes = -1;
        int ranged = arg_int(&args, K_OFFSET, &offset);
        arg_int(&args, K_MAX_BYTES, &max_bytes);
        reply = reply_empty(env, hdr);
        if (!have_id) {
            /* nothing to answer to */
        } else if (!handle) {
            read_event((int32_t)id, NULL, 0, 0, "no handle", NULL);
        } else if (digest) {
            read_event((int32_t)id, NULL, 0, 0, "no digest on this host", NULL);
        } else {
            wp_media_read((int32_t)id, handle, ranged ? offset : 0, max_bytes, read_event, NULL);
        }
        free(handle);
        free(digest);
        break;
    }
    case 160: { /* release */
        const Wv *list = wv_obj_get(&args, K_HANDLES);
        int32_t i;
        for (i = 0; list && list->tag == WV_ARR && i < list->v.arr.n; i++) {
            const Wv *h = &list->v.arr.items[i];
            if (h->tag == WV_STR && h->v.str.len < 64) {
                char buf[64];
                memcpy(buf, h->v.str.data, (size_t)h->v.str.len);
                buf[h->v.str.len] = 0;
                wp_media_release(buf);
            }
        }
        break;
    }
    case 470: { /* describe */
        const Wv *list = wv_obj_get(&args, K_HANDLES);
        const char *handles[64];
        char bufs[64][40];
        int n = 0;
        int32_t i;
        for (i = 0; list && list->tag == WV_ARR && i < list->v.arr.n && n < 64; i++) {
            const Wv *h = &list->v.arr.items[i];
            if (h->tag != WV_STR || h->v.str.len >= (int32_t)sizeof(bufs[0])) continue;
            memcpy(bufs[n], h->v.str.data, (size_t)h->v.str.len);
            bufs[n][h->v.str.len] = 0;
            handles[n] = bufs[n];
            n++;
        }
        if (have_id)
            wp_media_describe((int32_t)id, handles, n, files_event, (void *)(intptr_t)EV_DESCRIBED);
        break;
    }
    case 161: { /* watch */
        const Wv *on = wv_obj_get(&args, K_ON);
        if (on && on->tag == WV_BOOL && on->v.boolean)
            wp_media_watch(library_changed, NULL);
        else
            wp_media_watch(NULL, NULL);
        break;
    }
    default:
        break;
    }
    wire_arena_free(&arena);
    return reply;
}

void host_media_register(void)
{
    bridge_register_module(41, media_handler, NULL);
}

#else  /* dev builds have no media */

static jobject media_handler(JNIEnv *env, const FrameHdr *hdr, void *ctx)
{
    (void)env; (void)hdr; (void)ctx;
    return NULL;
}

void host_media_register(void)
{
    bridge_register_module(41, media_handler, NULL);
}

#endif
