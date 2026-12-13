#include "msvc_compat.h"
/*
 * host_push.c — the Push module (47): notifications, as far as this phone
 * goes without a push service.
 *
 * What cannot be had.  Discord sends message notifications to a device
 * through Google's or Apple's push service, and the guest turns such a
 * payload into a notification (Push.show); it does not make them from the
 * gateway.  There is no push service Discord will deliver to here, so no
 * token is ever given to the guest (requestToken is answered with nothing,
 * as Leyline answers it on a phone without Google's services), and the
 * guest registers no device.  While the app is in front, the guest shows
 * its own banner for a new message, as a view; that needs nothing here.
 *
 * What can.  The guest makes some notifications itself, from its own
 * state: a message that failed to send, a server verification that
 * finished, and the like.  Those come through Push.show and are shown as
 * toasts, which also stay in the action centre.  A tap brings the app up
 * with the toast's launch string, from which the guest is told what was
 * tapped: "localTapped" with the notification's own record for a local
 * one, the deep link (@link) for another.  A toast is two lines of text:
 * buttons, pictures and inline replies have no counterpart.  The count
 * for the tile is set as the guest gives it.
 *
 *   184 badge {count}              the tile's number
 *   185 cancel {tag}               the toast is taken back
 *   187 channelImportances         -> {states: []}   (the one call with an answer of its own)
 *   188 channelStates, 189 channels  -> @push channelStates {disabled: []}
 *   190 dismiss {tags}             those toasts are taken back
 *   194 permission, 195 requestProvisional  -> @push permission {status: "granted"}
 *   196 requestToken               nothing
 *   197 reset                      all toasts are taken back
 *   200 show {notification}        a toast
 *   1437 withdraw {tag}            the toast is taken back
 * Everything is acknowledged with an empty record, as it was before this
 * file (Leyline sends no reply at all; the guest takes either).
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
#include "wp_toast.h"
#else
static void wp_toast_show(const char *t, const char *a, const char *b, const char *l) { (void)t; (void)a; (void)b; (void)l; }
static void wp_toast_remove(const char *t) { (void)t; }
static void wp_badge(int n) { (void)n; }
#endif

#define K_COUNT         409
#define K_URL           422
#define K_STATUS        430
#define K_EVENT         443
#define K_TITLE         476
#define K_TYPE          519
#define K_BODY          629
#define K_CHANNEL       630
#define K_TAG           870
#define K_NOTIFICATION  882
#define K_MESSAGE       1022
#define K_GUILD         1023
#define K_STATES        1027
#define K_STYLE         1032
#define K_DEEP_LINK     1052
#define K_LOCAL_TAP     1060
#define K_TAGS          1067
#define K_DATA          1073
#define K_DISABLED      1080
#define K_RECEIVING     1400
#define K_COLD_START    2644

#define EV_LINK  327
#define EV_PUSH  337

/* What a launch string begins with.  After it: "L|type|channel|message|
   guild|user" for a local notification, "D|" and the deep link otherwise. */
#define LAUNCH_MARK "phx1|"

static int  s_guest_up;             /* the guest has called this module: events reach it */
static char s_pending[1024];        /* a tap that came before that */
static int  s_pending_cold;

static void text_of(const Wv *obj, uint16_t key, char *out, size_t cap)
{
    const Wv *v = obj && obj->tag == WV_OBJ ? wv_obj_get(obj, key) : NULL;
    size_t n;
    out[0] = 0;
    if (!v || v->tag != WV_STR) return;
    n = (size_t)v->v.str.len < cap - 1 ? (size_t)v->v.str.len : cap - 1;
    memcpy(out, v->v.str.data, n);
    out[n] = 0;
}

static void send_take(uint16_t event, WireWriter *w)
{
    size_t len;
    uint8_t *args = ww_take(w, &len);
    if (args) {
        host_send_event(event, args, len, NULL, 0);
        free(args);
    }
}

static void status_event(void)
{
    WireWriter w;
    ww_init(&w);
    ww_object(&w, 2);
    ww_u16(&w, K_EVENT);
    ww_string_c(&w, "permission");
    ww_u16(&w, K_STATUS);
    ww_string_c(&w, "granted");
    send_take(EV_PUSH, &w);
}

static void channel_states_event(void)
{
    WireWriter w;
    ww_init(&w);
    ww_object(&w, 2);
    ww_u16(&w, K_EVENT);
    ww_string_c(&w, "channelStates");
    ww_u16(&w, K_DISABLED);
    ww_u8(&w, 7);
    ww_i32(&w, 0);
    send_take(EV_PUSH, &w);
}

/* ---- taps ---- */

static void map_entry(WireWriter *w, const char *key, const char *value)
{
    ww_i32(w, (int32_t)strlen(key));
    ww_raw(w, key, strlen(key));
    ww_string_c(w, value);
}

/* The guest is told of a tapped toast.  arg is the launch string past its mark. */
static void deliver_tap(const char *arg, int cold)
{
    WireWriter w;
    if (arg[0] == 'D' && arg[1] == '|') {
        ww_init(&w);
        ww_object(&w, 2);
        ww_u16(&w, K_URL);
        ww_string_c(&w, arg + 2);
        ww_u16(&w, K_COLD_START);
        ww_bool(&w, cold);
        send_take(EV_LINK, &w);
        host_log("[push] a toast was tapped: its link goes to the guest");
    } else if (arg[0] == 'L' && arg[1] == '|') {
        static const char *const names[5] = { "type", "channelId", "messageId", "guildId", "receivingUserId" };
        char copy[1024], *field[5], *p;
        int i, n = 0;
        strncpy(copy, arg + 2, sizeof(copy) - 1);
        copy[sizeof(copy) - 1] = 0;
        p = copy;
        for (i = 0; i < 5; i++) {
            char *bar = p ? strchr(p, '|') : NULL;
            field[i] = p ? p : "";
            if (bar) { *bar = 0; p = bar + 1; } else p = NULL;
            if (field[i][0]) n++;
        }
        ww_init(&w);
        ww_object(&w, 2);
        ww_u16(&w, K_EVENT);
        ww_string_c(&w, "localTapped");
        ww_u16(&w, K_DATA);
        ww_u8(&w, 10);
        ww_i32(&w, n);
        for (i = 0; i < 5; i++)
            if (field[i][0]) map_entry(&w, names[i], field[i]);
        send_take(EV_PUSH, &w);
        host_log("[push] a toast was tapped: the guest is told which of its own notifications");
    }
}

/* The app was started or brought up with a launch string.  Any thread. */
void host_push_launch(const char *arg)
{
    if (!arg || strncmp(arg, LAUNCH_MARK, strlen(LAUNCH_MARK)) != 0) return;
    arg += strlen(LAUNCH_MARK);
    if (s_guest_up) {
        deliver_tap(arg, 0);
    } else {
        /* the guest is not running yet: it hears of it at its first call here */
        strncpy(s_pending, arg, sizeof(s_pending) - 1);
        s_pending[sizeof(s_pending) - 1] = 0;
        s_pending_cold = 1;
    }
}

/* ---- show ---- */

static void show(const Wv *args)
{
    const Wv *n = wv_obj_get(args, K_NOTIFICATION);
    const Wv *local;
    char tag[200], title[200], body[400], style[32], launch[1024], lb[200];
    if (!n || n->tag != WV_OBJ) return;
    text_of(n, K_TAG, tag, sizeof(tag));
    text_of(n, K_TITLE, title, sizeof(title));
    text_of(n, K_BODY, body, sizeof(body));
    text_of(n, K_STYLE, style, sizeof(style));
    local = wv_obj_get(n, K_LOCAL_TAP);

    snprintf(lb, sizeof(lb), "[push] show: style \"%s\", %s, title %u byte(s), body %u byte(s)",
             style, local && local->tag == WV_OBJ ? "the guest's own" : "from a payload",
             (unsigned)strlen(title), (unsigned)strlen(body));
    host_log(lb);
    if (!strcmp(style, "incoming_call")) return;    /* a ring, which is Voice's */
    if (!title[0] && !body[0]) return;

    if (local && local->tag == WV_OBJ) {
        char type[64], channel[32], message[32], guild[32], user[32];
        text_of(local, K_TYPE, type, sizeof(type));
        text_of(local, K_CHANNEL, channel, sizeof(channel));
        text_of(local, K_MESSAGE, message, sizeof(message));
        text_of(local, K_GUILD, guild, sizeof(guild));
        text_of(local, K_RECEIVING, user, sizeof(user));
        snprintf(launch, sizeof(launch), LAUNCH_MARK "L|%s|%s|%s|%s|%s", type, channel, message, guild, user);
    } else {
        char link[900];
        text_of(n, K_DEEP_LINK, link, sizeof(link));
        snprintf(launch, sizeof(launch), LAUNCH_MARK "D|%s", link[0] ? link : "discord://");
    }
    wp_toast_show(tag, title, body, launch);
}

static void remove_by(const Wv *args, uint16_t key)
{
    char tag[200];
    text_of(args, key, tag, sizeof(tag));
    if (tag[0]) wp_toast_remove(tag);
}

/* ---- the module ---- */

static jobject reply_take(JNIEnv *env, const FrameHdr *hdr, WireWriter *w)
{
    size_t al;
    uint8_t *a = ww_take(w, &al);
    jobject r = bridge_make_reply(env, hdr, a, al, NULL, 0);
    free(a);
    return r;
}

static jobject push_handler(JNIEnv *env, const FrameHdr *hdr, void *ctx)
{
    WireArena arena;
    Wv args;
    WireWriter w;
    int decoded;
    (void)ctx;

    if (!s_guest_up) {
        s_guest_up = 1;
        if (s_pending[0]) {
            deliver_tap(s_pending, s_pending_cold);
            s_pending[0] = 0;
        }
    }

    wire_arena_init(&arena, 4096);
    decoded = wire_decode_value(hdr->args, hdr->args_len, &arena, &args) == 0;

    switch (hdr->method) {
    case 187: { /* channelImportances */
        jobject r;
        ww_init(&w);
        ww_object(&w, 1);
        ww_u16(&w, K_STATES);
        ww_u8(&w, 7);
        ww_i32(&w, 0);
        r = reply_take(env, hdr, &w);
        wire_arena_free(&arena);
        return r;
    }
    case 188:   /* channelStates */
    case 189:   /* channels: there are none to make on this phone */
        channel_states_event();
        break;
    case 194:   /* permission */
    case 195:   /* requestProvisional */
        status_event();
        break;
    case 196:   /* requestToken: there is no push service to have one from */
        break;
    case 200:   /* show */
        if (decoded) show(&args);
        break;
    case 185:   /* cancel */
    case 1437:  /* withdraw: a toast cannot be edited, so it goes */
        if (decoded) remove_by(&args, K_TAG);
        break;
    case 190:   /* dismiss */
        if (decoded) {
            const Wv *tags = wv_obj_get(&args, K_TAGS);
            int32_t i;
            for (i = 0; tags && tags->tag == WV_ARR && i < tags->v.arr.n; i++) {
                const Wv *t = &tags->v.arr.items[i];
                if (t->tag == WV_STR && t->v.str.len < 200) {
                    char tag[200];
                    memcpy(tag, t->v.str.data, (size_t)t->v.str.len);
                    tag[t->v.str.len] = 0;
                    wp_toast_remove(tag);
                }
            }
        }
        break;
    case 197:   /* reset */
        wp_toast_remove(NULL);
        break;
    case 184:   /* badge */
        if (decoded) {
            const Wv *c = wv_obj_get(&args, K_COUNT);
            if (c && c->tag == WV_I32) wp_badge(c->v.i32);
            else if (c && c->tag == WV_I64) wp_badge((int)c->v.i64);
        }
        break;
    default:
        break;
    }
    wire_arena_free(&arena);

    ww_init(&w);
    ww_object(&w, 0);
    return reply_take(env, hdr, &w);
}

void host_push_register(void)
{
    bridge_register_module(MODULE_PUSH, push_handler, NULL);
}
