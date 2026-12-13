#include "msvc_compat.h"
/*
 * host_stubs.c — Stub handlers for modules without full implementations.
 * Binary wire protocol. Each stub registers via bridge_register_module().
 */
#include "bridge.h"
#include "bridge_modules.h"
#include "wire.h"

#include "apk_assets.h"

extern void host_log(const char *msg);
#include <stdlib.h>
#include <stdio.h>
#include <string.h>

/* ------------------------------------------------------------------ */
/* Helpers                                                            */
/* ------------------------------------------------------------------ */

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

static jobject reply_bool(JNIEnv *env, const FrameHdr *hdr,
                          uint16_t key, int val)
{
    WireWriter w;
    uint8_t *a;
    size_t al;
    jobject r;

    ww_init(&w);
    ww_object(&w, 1);
    ww_u16(&w, key);
    ww_bool(&w, val);
    a = ww_take(&w, &al);
    r = bridge_make_reply(env, hdr, a, al, NULL, 0);
    free(a);
    return r;
}

/* ------------------------------------------------------------------ */
/* HostRules (1183)                                                   */
/* ------------------------------------------------------------------ */

static jobject hostrules_handler(JNIEnv *env, const FrameHdr *hdr, void *ctx)
{
    (void)ctx;
    switch (hdr->method) {
    case 1634: /* signInRequired → false (guest owns login UI) */
        return reply_bool(env, hdr, 0, 0);
    default:
        return NULL;
    }
}

/* ------------------------------------------------------------------ */
/* Data (21)                                                          */
/* ------------------------------------------------------------------ */

/* read: one of the guest's own data files, by name.  The guest asks only
 * when the host lists "Data" among its capabilities (host_deviceinfo.c
 * does once the time zone rules are in the store): "tzdb.bin", without
 * which it shows every time in UTC, and "intl-locales.bin".  The reply is
 * {found} and, when found, the file as the body.  Language packs are asked
 * for compressed ("zstd"), which is not done here: not found, and the
 * guest keeps the English it has built in. */
static jobject data_handler(JNIEnv *env, const FrameHdr *hdr, void *ctx)
{
    (void)ctx;
    switch (hdr->method) {
    case 112: { /* read */
        WireArena arena;
        Wv args;
        WireWriter w;
        uint8_t *a, *data = NULL;
        size_t al, len = 0;
        char name[128], lb[220];
        int32_t i;
        int strings = 0, packed = 0;
        jobject r;

        name[0] = 0;
        wire_arena_init(&arena, 1024);
        if (wire_decode_value(hdr->args, hdr->args_len, &arena, &args) == 0 && args.tag == WV_OBJ) {
            /* the name is the first text among the arguments; an encoding,
               if one is asked for, the second */
            for (i = 0; i < args.v.obj.n; i++) {
                const Wv *v = &args.v.obj.vals[i];
                if (v->tag != WV_STR) continue;
                if (strings++ == 0) {
                    size_t n = (size_t)v->v.str.len < sizeof(name) - 1 ? (size_t)v->v.str.len : sizeof(name) - 1;
                    memcpy(name, v->v.str.data, n);
                    name[n] = 0;
                } else if (v->v.str.len > 0) {
                    packed = 1;
                }
            }
        }
        wire_arena_free(&arena);
        if (name[0] && !packed) data = apk_assets_read_data(name, &len);
        snprintf(lb, sizeof(lb), "[data] read %.80s%s: %s (%u bytes)", name[0] ? name : "(no name)",
                 packed ? " (compressed)" : "", data ? "served" : "not here", (unsigned)len);
        host_log(lb);

        ww_init(&w);
        ww_object(&w, 1);
        ww_u16(&w, 406);            /* found */
        ww_bool(&w, data != NULL);
        a = ww_take(&w, &al);
        r = bridge_make_reply(env, hdr, a, al, data, data ? len : 0);
        free(a);
        free(data);
        return r;
    }
    case 462: /* installLanguage → ack */
        return reply_empty(env, hdr);
    default:
        return NULL;
    }
}

/* ------------------------------------------------------------------ */
/* Clipboard (17)                                                     */
/* ------------------------------------------------------------------ */

#ifdef _WIN32
extern void wp_clipboard_set_text(const char *utf8, size_t len);
#else
static void wp_clipboard_set_text(const char *utf8, size_t len) { (void)utf8; (void)len; }
#endif

/* As Leyline's (mh/c1.java): the text of getString and setString travels
 * as the frame's body, not as a field.  setItem carries {type, text} and
 * the item's bytes; only its text can be put on the phone's clipboard. */
static jobject clipboard_handler(JNIEnv *env, const FrameHdr *hdr, void *ctx)
{
    (void)ctx;
    switch (hdr->method) {
    case 104: { /* getString: nothing to read back; pasting is the text box's own */
        WireWriter w;
        uint8_t *a;
        size_t al;
        jobject r;

        ww_init(&w);
        ww_object(&w, 0);
        a = ww_take(&w, &al);
        r = bridge_make_reply(env, hdr, a, al, (const uint8_t *)"", 0);
        free(a);
        return r;
    }
    case 105: { /* setItem */
        WireArena arena;
        Wv decoded;
        const char *text = NULL;
        size_t text_len = 0;
        int32_t i;

        wire_arena_init(&arena, 4096);
        if (wire_decode_value(hdr->args, hdr->args_len, &arena, &decoded) == 0 &&
            decoded.tag == WV_OBJ) {
            /* two strings, a MIME type and the text: the text is the one
               that is not shaped like a type */
            for (i = 0; i < decoded.v.obj.n; i++) {
                const Wv *v = &decoded.v.obj.vals[i];
                const char *str;
                size_t len;
                if (v->tag != WV_STR) continue;
                str = (const char *)v->v.str.data;
                len = (size_t)v->v.str.len;
                if (len < 40 && memchr(str, '/', len) && !memchr(str, ' ', len) && text)
                    continue;
                if (!text || !(len < 40 && memchr(str, '/', len) && !memchr(str, ' ', len))) {
                    text = str;
                    text_len = len;
                }
            }
        }
        fprintf(stderr, "[clipboard] setItem: %d byte text, %d byte body\n",
                (int)text_len, (int)hdr->body_len);
        if (text && text_len) wp_clipboard_set_text(text, text_len);
        wire_arena_free(&arena);
        return reply_empty(env, hdr);
    }
    case 106: /* setString */
        fprintf(stderr, "[clipboard] setString: %d bytes\n", (int)hdr->body_len);
        if (hdr->body && hdr->body_len)
            wp_clipboard_set_text((const char *)hdr->body, hdr->body_len);
        return reply_empty(env, hdr);
    default:
        return NULL;
    }
}

/* ------------------------------------------------------------------ */
/* Keyboard (36)                                                      */
/* ------------------------------------------------------------------ */

static jobject keyboard_handler(JNIEnv *env, const FrameHdr *hdr, void *ctx)
{
    (void)ctx;
    if (hdr->method == 147) /* dismiss */
        return reply_empty(env, hdr);
    return NULL;
}

/* ------------------------------------------------------------------ */
/* Linking (37)                                                       */
/* ------------------------------------------------------------------ */

#ifdef _WIN32
extern void phx_open_link(const char *utf8);
#else
static void phx_open_link(const char *utf8) { (void)utf8; }
#endif

/* The link a call names (field url, 422) is opened the way the user has
   chosen (settings.cpp: copied, or sent to the phone's browser).  The log
   gets its scheme and host and no more. */
static void open_link_of(const FrameHdr *hdr, const char *what)
{
    WireArena arena;
    Wv args;
    wire_arena_init(&arena, 2048);
    if (wire_decode_value(hdr->args, hdr->args_len, &arena, &args) == 0) {
        const Wv *u = wv_obj_get(&args, 422);
        if (u && u->tag == WV_STR && u->v.str.len > 0 && u->v.str.len < 4000) {
            char *url = (char *)malloc((size_t)u->v.str.len + 1);
            if (url) {
                char lb[160];
                const char *host, *end;
                memcpy(url, u->v.str.data, (size_t)u->v.str.len);
                url[u->v.str.len] = 0;
                host = strstr(url, "://");
                end = host ? host + 3 + strcspn(host + 3, "/?#") : url + strcspn(url, ":");
                snprintf(lb, sizeof(lb), "[link] %s: %.*s", what, (int)(end - url > 100 ? 100 : end - url), url);
                host_log(lb);
                phx_open_link(url);
                free(url);
            }
        } else {
            char lb[80];
            snprintf(lb, sizeof(lb), "[link] %s without a url", what);
            host_log(lb);
        }
    }
    wire_arena_free(&arena);
}

static jobject linking_handler(JNIEnv *env, const FrameHdr *hdr, void *ctx)
{
    (void)ctx;
    switch (hdr->method) {
    case 150:  /* openURL */
    case 3061: /* openURLChecked */
        open_link_of(hdr, "Linking.openURL");
        return reply_empty(env, hdr);
    case 148: /* openAccessibilitySettings */
    case 149: /* openSettings */
    case 2141: /* openNotificationSettings */
        return reply_empty(env, hdr);
    default:
        return NULL;
    }
}

/* ------------------------------------------------------------------ */
/* Browser (13): Android's in-app browser tab.  There is none here, so  */
/* a link meant for it is opened like any other.                        */
/* ------------------------------------------------------------------ */

static jobject browser_handler(JNIEnv *env, const FrameHdr *hdr, void *ctx)
{
    (void)env; (void)ctx;
    if (hdr->method == 96 || hdr->method == 2410)   /* open, openTracked */
        open_link_of(hdr, "Browser.open");
    return NULL;
}

/* ------------------------------------------------------------------ */
/* TextMetrics (56)                                                   */
/* ------------------------------------------------------------------ */

static jobject textmetrics_handler(JNIEnv *env, const FrameHdr *hdr, void *ctx)
{
    (void)ctx;
    if (hdr->method == 466) { /* textWidth */
        WireWriter w;
        uint8_t *a;
        size_t al;
        jobject r;
        double width = 100.0;

        if (hdr->args && hdr->args_len > 0) {
            WireArena arena;
            Wv decoded;
            wire_arena_init(&arena, 4096);
            if (wire_decode_value(hdr->args, hdr->args_len, &arena, &decoded) == 0
                && decoded.tag == WV_OBJ) {
                const Wv *text_v = wv_obj_get(&decoded, 499);  /* text */
                const Wv *size_v = wv_obj_get(&decoded, 207);  /* fontSize */
                double font_size = 16.0;
                int text_len = 0;

                if (size_v) {
                    if (size_v->tag == WV_F64) font_size = size_v->v.f64;
                    else if (size_v->tag == WV_I32) font_size = (double)size_v->v.i32;
                }
                if (text_v && text_v->tag == WV_STR)
                    text_len = text_v->v.str.len;

                /* ~0.55 em-width is a reasonable average for Latin text */
                width = (double)text_len * font_size * 0.55;
                if (width < 1.0) width = 1.0;
            }
            wire_arena_free(&arena);
        }

        ww_init(&w);
        ww_object(&w, 1);
        ww_u16(&w, 0);
        ww_real(&w, width);
        a = ww_take(&w, &al);
        r = bridge_make_reply(env, hdr, a, al, NULL, 0);
        free(a);
        return r;
    }
    return reply_empty(env, hdr);
}

/* ------------------------------------------------------------------ */
/* Null handler — returns NULL (no reply) for unsupported modules     */
/* ------------------------------------------------------------------ */

/* ------------------------------------------------------------------ */
/* Haptics (31)                                                       */
/* ------------------------------------------------------------------ */

#ifdef _WIN32
#include "wp_haptics.h"
#else
static void wp_haptic(const char *name) { (void)name; }
static void wp_haptic_pattern(const int *a, const int *f, const double *s, int n)
{ (void)a; (void)f; (void)s; (void)n; }
#endif

/* perform {name}: one of Leyline's named effects.  pattern {events}: a
 * list of {time ms, intensity 0..1, duration ms (50 when left out)}, as
 * modules/m0.java plays it.  Neither is answered. */
static jobject haptics_handler(JNIEnv *env, const FrameHdr *hdr, void *ctx)
{
    WireArena arena;
    Wv decoded;
    int32_t i, k;
    (void)env; (void)ctx;

    wire_arena_init(&arena, 4096);
    if (wire_decode_value(hdr->args, hdr->args_len, &arena, &decoded) != 0 || decoded.tag != WV_OBJ) {
        wire_arena_free(&arena);
        return NULL;
    }
    for (i = 0; i < decoded.v.obj.n; i++) {
        const Wv *v = &decoded.v.obj.vals[i];
        if (hdr->method == 136 && v->tag == WV_STR) {
            char name[64];
            int32_t len = v->v.str.len < 63 ? v->v.str.len : 63;
            memcpy(name, v->v.str.data, (size_t)len);
            name[len] = 0;
            wp_haptic(name);
            break;
        }
        if (hdr->method == 135 && v->tag == WV_ARR) {
            int at[32], dur[32], n = 0;
            double strength[32];
            for (k = 0; k < v->v.arr.n && n < 32; k++) {
                const Wv *e = &v->v.arr.items[k];
                int32_t j, ints = 0;
                if (e->tag != WV_OBJ) continue;
                at[n] = 0; dur[n] = 50; strength[n] = 1.0;
                for (j = 0; j < e->v.obj.n; j++) {
                    const Wv *f = &e->v.obj.vals[j];
                    /* the fields by their types: the time comes first of the
                       whole numbers, the duration second */
                    if (f->tag == WV_F64) strength[n] = f->v.f64;
                    else if (f->tag == WV_I32 || f->tag == WV_I64) {
                        int val = f->tag == WV_I32 ? f->v.i32 : (int)f->v.i64;
                        if (ints++ == 0) at[n] = val; else dur[n] = val;
                    }
                }
                n++;
            }
            wp_haptic_pattern(at, dur, strength, n);
            break;
        }
    }
    wire_arena_free(&arena);
    return NULL;
}

static jobject null_handler(JNIEnv *env, const FrameHdr *hdr, void *ctx)
{
    (void)env; (void)hdr; (void)ctx;
    return NULL;
}

/* ------------------------------------------------------------------ */
/* Empty-reply handler — returns empty object for ack-only modules    */
/* ------------------------------------------------------------------ */

static jobject ack_handler(JNIEnv *env, const FrameHdr *hdr, void *ctx)
{
    (void)ctx;
    return reply_empty(env, hdr);
}

/* ------------------------------------------------------------------ */
/* Registration                                                       */
/* ------------------------------------------------------------------ */

void host_stubs_register(void)
{
    /* Modules with specific behavior */
    bridge_register_module(MODULE_HOST_RULES,       hostrules_handler,   NULL);
    bridge_register_module(MODULE_DATA,             data_handler,        NULL);
    bridge_register_module(MODULE_CLIPBOARD,        clipboard_handler,   NULL);
    bridge_register_module(MODULE_KEYBOARD,         keyboard_handler,    NULL);
    bridge_register_module(MODULE_LINKING,          linking_handler,     NULL);
    bridge_register_module(MODULE_TEXT_METRICS,      textmetrics_handler, NULL);

    /* Unsupported modules — NULL reply, guest uses defaults */
    bridge_register_module(MODULE_PLAY_INTEGRITY,   null_handler, NULL);
    bridge_register_module(MODULE_APP_ATTEST,       null_handler, NULL);
    bridge_register_module(MODULE_GOOGLE_PLAY_BILLING, null_handler, NULL);
    bridge_register_module(MODULE_STORE_KIT,        null_handler, NULL);
    bridge_register_module(MODULE_MEDIA_TRANSCODER, null_handler, NULL);
    bridge_register_module(MODULE_DIGITAL_CREDENTIALS, null_handler, NULL);
    bridge_register_module(MODULE_ON_DEMAND_RESOURCE,  null_handler, NULL);
    bridge_register_module(MODULE_COMPANION_AUTH,   null_handler, NULL);
    bridge_register_module(MODULE_PASSKEYS,         null_handler, NULL);
    bridge_register_module(MODULE_SCANNER,          null_handler, NULL);
    bridge_register_module(MODULE_SHARE,            null_handler, NULL);
    bridge_register_module(MODULE_SMS_CONSENT,      null_handler, NULL);
    bridge_register_module(MODULE_CONTACTS,         null_handler, NULL);
    bridge_register_module(MODULE_HAPTICS,          haptics_handler, NULL);
    bridge_register_module(MODULE_LIVE_ACTIVITY,    null_handler, NULL);
    bridge_register_module(MODULE_LOTTIE,           null_handler, NULL);
    bridge_register_module(MODULE_MEDIA,            null_handler, NULL);
    bridge_register_module(MODULE_WEB_FRAME,        null_handler, NULL);
    bridge_register_module(MODULE_SCREEN_WAKE_LOCK, null_handler, NULL);
    bridge_register_module(MODULE_SYSTEM_OVERLAY,   null_handler, NULL);
    bridge_register_module(MODULE_TRACKING,         null_handler, NULL);
    bridge_register_module(MODULE_ADVERTISING_ID,   null_handler, NULL);
    bridge_register_module(MODULE_AGE_SIGNALS,      null_handler, NULL);
    bridge_register_module(MODULE_IOS_ATTRIBUTION,  null_handler, NULL);
    bridge_register_module(MODULE_KEY_COMMANDS,     null_handler, NULL);
    bridge_register_module(MODULE_FOLDABLE_LAYOUT,  null_handler, NULL);
    bridge_register_module(MODULE_DEVICE_SILENT_MODE, null_handler, NULL);
    bridge_register_module(MODULE_BUNDLED_MUSIC,    null_handler, NULL);
    bridge_register_module(MODULE_APP_ICON,         null_handler, NULL);
    bridge_register_module(MODULE_APP_REVIEW,       null_handler, NULL);
    bridge_register_module(MODULE_APP_SHORTCUTS,    null_handler, NULL);
    bridge_register_module(MODULE_CLIENT_SWITCH,    null_handler, NULL);
    bridge_register_module(MODULE_BROWSER,          browser_handler, NULL);
    bridge_register_module(MODULE_ANNOUNCER,        null_handler, NULL);
    bridge_register_module(MODULE_USER_ACTIVITY,    null_handler, NULL);
    bridge_register_module(MODULE_DATE_PICKER_DIALOG, null_handler, NULL);
    bridge_register_module(MODULE_PLAYBACK_SESSION, null_handler, NULL);
    bridge_register_module(MODULE_APP_TRANSACTION,  null_handler, NULL);
    bridge_register_module(MODULE_PRODUCTION_WRITE, null_handler, NULL);
    bridge_register_module(MODULE_BACKGROUND_SPANS, null_handler, NULL);
    bridge_register_module(MODULE_BACKGROUND_SYNC,  null_handler, NULL);
    bridge_register_module(MODULE_BACKGROUND_TASK,  null_handler, NULL);
    bridge_register_module(MODULE_BACKGROUND_UPLOADS, null_handler, NULL);

    /* Ack-only modules — empty reply so the guest knows we received it */
    bridge_register_module(MODULE_PUSH_CONTENT,     ack_handler, NULL);
    bridge_register_module(MODULE_CRASH_REPORTS,    ack_handler, NULL);
    bridge_register_module(MODULE_CRASH_REPORTER,   ack_handler, NULL);
    bridge_register_module(MODULE_BUG_REPORTER,     ack_handler, NULL);
    bridge_register_module(MODULE_PERF,             ack_handler, NULL);
    bridge_register_module(MODULE_DIAGNOSTICS,      ack_handler, NULL);
    bridge_register_module(MODULE_FRAME_TRACE,      ack_handler, NULL);
    bridge_register_module(MODULE_TELEMETRY_RING,   ack_handler, NULL);
    bridge_register_module(MODULE_DEBUG_LOGS,       ack_handler, NULL);
    bridge_register_module(MODULE_UPDATES,          ack_handler, NULL);
    bridge_register_module(MODULE_OTA,              ack_handler, NULL);
    bridge_register_module(MODULE_IMAGE_LOADS,      ack_handler, NULL);
    bridge_register_module(MODULE_IMAGES,           ack_handler, NULL);
    bridge_register_module(MODULE_DISCORD_VARIANTS, ack_handler, NULL);
}
