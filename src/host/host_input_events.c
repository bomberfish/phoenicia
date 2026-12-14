#include "msvc_compat.h"
/*
 * host_input_events.c — Host-to-guest UI input event delivery.
 *
 * Builds and enqueues VIEW EVENT frames that tell the guest about user input:
 * text typed in an input field, a button press, or a form submit.
 *
 * View events use a different wire format than host dispatch events (kind=3).
 * The format, reverse-engineered from phoenix-qt ui_model.cc::dispatchView():
 *
 *   Bytes 0..3:   u32(0)           — four zero bytes (distinguishes from kind=3)
 *   Byte  4:      u8(1)            — view event marker
 *   Byte  5:      u8(1)            — version 1
 *   Bytes 6..9:   i32(node_id)     — target node (little-endian)
 *   Bytes 10..11: u16(event_key)   — schema key for event name (little-endian)
 *   Bytes 12+:    wire object      — payload (tag=8, count, then key/value pairs)
 *
 * The frame is dispatched to the guest via nativeDispatch, same as host
 * dispatch events and tick frames. Enqueued through host_enqueue_frame()
 * for thread-safe delivery on the main thread.
 *
 * Schema keys (from guest_prop_names.inc, index 0-based):
 *   changeText = 576    press = 614       submit = 628
 *   text = 499          eventCount = 811
 */
#include "host_input_events.h"
#include "host_events.h"
#include "wire.h"
#include "../renderer/view_tree.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* Schema prop keys — positional indices into guest_prop_names.inc.
 * Verified by compiling guest_schema.h and calling guest_prop_key(). */
#define KEY_TEXT          499
#define KEY_CHANGE_TEXT   576
#define KEY_PRESS         614
#define KEY_SUBMIT        628
#define KEY_EVENT_COUNT   811

/* ---- Per-node event count tracking ---- */

/*
 * Phoenix uses an incrementing eventCount on each text change to let the
 * guest reconcile racing updates (e.g. forceValue vs. user typing).
 * The phoenix-qt reference stores this on UiModel::Node::eventCount.
 *
 * We track it here with a simple linear table — the login flow has at
 * most a handful of input fields, so O(n) lookup is fine.
 */
#define MAX_TRACKED_INPUTS 32

typedef struct {
    int32_t node_id;
    int     count;
} InputCounter;

static InputCounter g_input_counters[MAX_TRACKED_INPUTS];
static int g_input_counter_count;

static int next_event_count(int32_t node_id)
{
    int i;
    for (i = 0; i < g_input_counter_count; i++) {
        if (g_input_counters[i].node_id == node_id)
            return ++g_input_counters[i].count;
    }
    /* New node — register it */
    if (g_input_counter_count < MAX_TRACKED_INPUTS) {
        g_input_counters[g_input_counter_count].node_id = node_id;
        g_input_counters[g_input_counter_count].count = 1;
        g_input_counter_count++;
        return 1;
    }
    /* Table full — return 1 and hope for the best */
    fprintf(stderr, "[input] WARNING: event counter table full (max %d)\n",
            MAX_TRACKED_INPUTS);
    return 1;
}

/* ---- View event frame builder ---- */

/*
 * Build a view event frame and enqueue it for delivery.
 *
 * The frame format matches phoenix-qt WireWriter output from dispatchView():
 *   u32(0) + u8(1) + u8(1) + i32(node_id) + u16(event_key) + payload
 *
 * The payload is a WireWriter blob that the caller has already built
 * (a wire object with key/value pairs).
 */
static void send_view_event(int32_t node_id, uint16_t event_key,
                            const uint8_t *payload, size_t payload_len)
{
    WireWriter w;
    uint8_t *frame;
    size_t frame_len;

    ww_init(&w);

    /* View event header (12 bytes) */
    ww_i32(&w, 0);                /* 4 zero bytes — not a kind=3 event */
    ww_u8(&w, 1);                 /* view event marker */
    ww_u8(&w, 1);                 /* version 1 */
    ww_i32(&w, node_id);          /* target node */
    ww_u16(&w, event_key);        /* event name key */

    /* Append payload (wire object built by caller) */
    if (payload && payload_len)
        ww_raw(&w, payload, payload_len);

    frame = ww_take(&w, &frame_len);
    if (!frame)
        return;

    host_enqueue_frame(frame, frame_len);
    free(frame);
}

/* ---- Public API ---- */

/*
 * host_input_text_change — notify the guest that text changed in an input.
 *
 * Sends event "changeText" (key 576) with payload:
 *   { text: <string>, eventCount: <i64> }
 *
 * This matches phoenix-qt UiModel::editText() which sends:
 *   dispatchView(id, "changeText", {text: text, eventCount: count})
 */
void host_input_text_change(int32_t node_id, const char *text, size_t len)
{
    WireWriter payload;
    uint8_t *pbuf;
    size_t plen;
    int count;
    const ViewNode *node = view_tree_get(node_id);

    if (!node) {
        fprintf(stderr, "[input] WARNING: changeText node %d not found\n",
                (int)node_id);
        return;
    }
    if (strcmp(node->kind, "input") != 0) {
        fprintf(stderr, "[input] WARNING: changeText node %d is '%s', not 'input'\n",
                (int)node_id, node->kind);
        return;
    }
    if (!view_tree_node_has_event(node, "changeText")) {
        fprintf(stderr, "[input] WARNING: changeText node %d missing 'changeText' in on prop\n",
                (int)node_id);
        return;
    }

    count = next_event_count(node_id);

    ww_init(&payload);
    ww_object(&payload, 2);             /* 2 fields */
    ww_u16(&payload, KEY_TEXT);         /* key: "text" (499) */
    ww_string(&payload, text, len);     /* value: the text string */
    ww_u16(&payload, KEY_EVENT_COUNT);  /* key: "eventCount" (811) */
    ww_long_integer(&payload, (int64_t)count); /* value: i64 counter */
    pbuf = ww_take(&payload, &plen);

    if (pbuf) {
        send_view_event(node_id, KEY_CHANGE_TEXT, pbuf, plen);
        free(pbuf);
    }

    fprintf(stderr, "[input] changeText node=%d len=%u eventCount=%d\n",
            (int)node_id, (unsigned)len, count);
}

/*
 * host_input_submit — notify the guest that an input was submitted.
 *
 * Sends event "submit" (key 628) with an empty object payload.
 * This is triggered by pressing Enter/Return in an input field.
 */
void host_input_submit(int32_t node_id)
{
    WireWriter payload;
    uint8_t *pbuf;
    size_t plen;
    const ViewNode *node = view_tree_get(node_id);

    if (!node) {
        fprintf(stderr, "[input] WARNING: submit node %d not found\n",
                (int)node_id);
        return;
    }
    if (!view_tree_node_has_event(node, "submit")) {
        fprintf(stderr, "[input] WARNING: submit node %d missing 'submit' in on prop\n",
                (int)node_id);
        return;
    }

    ww_init(&payload);
    ww_object(&payload, 0);    /* empty object — no fields */
    pbuf = ww_take(&payload, &plen);

    if (pbuf) {
        send_view_event(node_id, KEY_SUBMIT, pbuf, plen);
        free(pbuf);
    }

    fprintf(stderr, "[input] submit node=%d\n", (int)node_id);
}

/*
 * host_press — notify the guest that a pressable node was pressed.
 *
 * Sends event "press" (key 614) with an empty object payload.
 * Used for buttons, links, and other tappable views.
 */
void host_press(int32_t node_id)
{
    WireWriter payload;
    uint8_t *pbuf;
    size_t plen;
    const ViewNode *node = view_tree_get(node_id);

    if (!node) {
        fprintf(stderr, "[input] WARNING: press node %d not found\n",
                (int)node_id);
        return;
    }
    if (!view_tree_node_has_event(node, "press")) {
        fprintf(stderr, "[input] WARNING: press node %d missing 'press' in on prop\n",
                (int)node_id);
        return;
    }

    ww_init(&payload);
    ww_object(&payload, 0);    /* empty object — no fields */
    pbuf = ww_take(&payload, &plen);

    if (pbuf) {
        send_view_event(node_id, KEY_PRESS, pbuf, plen);
        free(pbuf);
    }

    fprintf(stderr, "[input] press node=%d\n", (int)node_id);
}

/*
 * host_input_get_event_count — return the current event counter for a node.
 *
 * Returns 0 if the node has never sent a text change event.
 * This is used by forceValue handling to check freshness: a forceValue
 * is only applied if its eventCount >= this counter.
 */
int host_input_get_event_count(int32_t node_id)
{
    int i;
    for (i = 0; i < g_input_counter_count; i++) {
        if (g_input_counters[i].node_id == node_id)
            return g_input_counters[i].count;
    }
    return 0;
}

/*
 * host_link_press — a link inside a text node's spans was tapped.
 * Sends "linkPress" {url} (Leyline ph/w3).
 */
void host_link_press(int32_t node_id, const char *url)
{
    WireWriter payload;
    uint8_t *pbuf;
    size_t plen;

    ww_init(&payload);
    ww_object(&payload, 1);
    ww_u16(&payload, 653);              /* url */
    ww_string_c(&payload, url ? url : "");
    pbuf = ww_take(&payload, &plen);
    if (pbuf) {
        send_view_event(node_id, 651, pbuf, plen);   /* linkPress */
        free(pbuf);
    }
    fprintf(stderr, "[input] linkPress node=%d\n", (int)node_id);
}

/* The list's "epoch" prop: which generation of rows an index refers to. */
static int64_t list_epoch(int32_t list_id)
{
    const ViewNode *n = view_tree_get(list_id);
    int32_t i;
    if (!n) return 0;
    for (i = 0; i < n->prop_count; i++) {
        if (n->props[i].key != 182) continue;       /* epoch */
        if (n->props[i].tag == WV_I32) return n->props[i].v.i32;
        if (n->props[i].tag == WV_I64) return n->props[i].v.i64;
        if (n->props[i].tag == WV_F64) return (int64_t)n->props[i].v.f64;
        break;
    }
    return 0;
}

/* Frame {u32 0, 1, 4, f32 top, bottom, left, right, keyboard}, as Leyline's
   MainActivity sends it when the window insets change. */
void host_send_insets(float top, float bottom, float left, float right, float keyboard)
{
    uint8_t frame[26];
    float v[5];
    v[0] = top; v[1] = bottom; v[2] = left; v[3] = right; v[4] = keyboard;
    memset(frame, 0, sizeof(frame));
    frame[4] = 1;
    frame[5] = 4;
    memcpy(frame + 6, v, sizeof(v));    /* little-endian floats, as the guest reads them */
    host_enqueue_frame(frame, sizeof(frame));
    fprintf(stderr, "[input] insets top=%g bottom=%g left=%g right=%g keyboard=%g\n",
            top, bottom, left, right, keyboard);
}

/* rowPress and rowLongPress: {index, epoch} */
static void send_row_event(int32_t list_id, uint16_t key, int32_t index)
{
    WireWriter payload;
    uint8_t *pbuf;
    size_t plen;
    int64_t epoch;

    view_tree_lock();
    epoch = list_epoch(list_id);
    view_tree_unlock();

    ww_init(&payload);
    ww_object(&payload, 2);
    ww_u16(&payload, 252);              /* index */
    ww_integer(&payload, index);
    ww_u16(&payload, 182);              /* epoch */
    ww_long_integer(&payload, epoch);
    pbuf = ww_take(&payload, &plen);
    if (pbuf) {
        send_view_event(list_id, key, pbuf, plen);
        free(pbuf);
    }
}

void host_row_press(int32_t list_id, int32_t index)
{
    send_row_event(list_id, 620, index);            /* rowPress */
    fprintf(stderr, "[input] rowPress list=%d index=%d\n", (int)list_id, (int)index);
}

/* host_main.c dumps the view tree when this time (GetTickCount64) comes */
volatile unsigned long long g_tree_dump_at;

void host_row_long_press(int32_t list_id, int32_t index)
{
    static int s_dumps;
    if (s_dumps < 2) {          /* what the guest makes of a long press, to see */
        s_dumps++;
        g_tree_dump_at = GetTickCount64() + 600;
    }
    send_row_event(list_id, 672, index);            /* rowLongPress */
    fprintf(stderr, "[input] rowLongPress list=%d index=%d\n", (int)list_id, (int)index);
}

/* A finger came down on a row (Leyline's ja.java: rowPressDown {index,
   epoch}), and the press is over: lifted, cancelled, or moved past the
   slop (rowPressRelease {}).  The guest holds a long-pressed row (the
   server bar's drag mode) until the release; its menu comes after it. */
void host_row_press_down(int32_t list_id, int32_t index)
{
    send_row_event(list_id, 671, index);            /* rowPressDown */
    fprintf(stderr, "[input] rowPressDown list=%d index=%d\n", (int)list_id, (int)index);
}

void host_row_press_release(int32_t list_id, const char *why)
{
    WireWriter payload;
    uint8_t *pbuf;
    size_t plen;
    ww_init(&payload);
    ww_object(&payload, 0);
    pbuf = ww_take(&payload, &plen);
    if (pbuf) {
        send_view_event(list_id, 670, pbuf, plen);  /* rowPressRelease */
        free(pbuf);
    }
    fprintf(stderr, "[input] rowPressRelease list=%d (%s)\n", (int)list_id, why);
}

/* A navigator's page came to rest in view (Leyline's f8.settle: appeared
   {index}), and a view that listens for "visibility" came on or went off
   the screen (leyline/wc: visibility {visible}). */
void host_nav_appeared(int32_t nav_id, int32_t index)
{
    WireWriter payload;
    uint8_t *pbuf;
    size_t plen;
    ww_init(&payload);
    ww_object(&payload, 1);
    ww_u16(&payload, 252);              /* index */
    ww_integer(&payload, index);
    pbuf = ww_take(&payload, &plen);
    if (pbuf) {
        send_view_event(nav_id, 570, pbuf, plen);   /* appeared */
        free(pbuf);
    }
    fprintf(stderr, "[input] appeared navigator=%d index=%d\n", (int)nav_id, (int)index);
}

void host_view_visibility(int32_t node_id, int visible)
{
    WireWriter payload;
    uint8_t *pbuf;
    size_t plen;
    static int s_logged;
    ww_init(&payload);
    ww_object(&payload, 1);
    ww_u16(&payload, 550);              /* visible */
    ww_bool(&payload, visible);
    pbuf = ww_take(&payload, &plen);
    if (pbuf) {
        send_view_event(node_id, 678, pbuf, plen);  /* visibility */
        free(pbuf);
    }
    if (s_logged < 200) {
        s_logged++;
        fprintf(stderr, "[input] visibility node=%d visible=%d\n", (int)node_id, visible);
    }
}

void host_long_press(int32_t node_id)
{
    WireWriter payload;
    uint8_t *pbuf;
    size_t plen;
    ww_init(&payload);
    ww_object(&payload, 0);
    pbuf = ww_take(&payload, &plen);
    if (pbuf) {
        send_view_event(node_id, 642, pbuf, plen);  /* longPress */
        free(pbuf);
    }
    fprintf(stderr, "[input] longPress node=%d\n", (int)node_id);
}

void host_list_range(int32_t list_id, int32_t start, int32_t end, int scrolling, int at_end)
{
    WireWriter payload;
    uint8_t *pbuf;
    size_t plen;
    int64_t epoch;

    view_tree_lock();
    epoch = list_epoch(list_id);
    view_tree_unlock();

    ww_init(&payload);
    ww_object(&payload, 7);
    ww_u16(&payload, 474);              /* start */
    ww_integer(&payload, start);
    ww_u16(&payload, 176);              /* end */
    ww_integer(&payload, end);
    ww_u16(&payload, 182);              /* epoch */
    ww_long_integer(&payload, epoch);
    ww_u16(&payload, 625);              /* scrolling */
    ww_bool(&payload, scrolling);
    ww_u16(&payload, 571);              /* atEnd */
    ww_bool(&payload, at_end);
    ww_u16(&payload, 623);              /* screenStart */
    ww_integer(&payload, start);
    ww_u16(&payload, 622);              /* screenEnd */
    ww_integer(&payload, end);
    pbuf = ww_take(&payload, &plen);
    if (pbuf) {
        send_view_event(list_id, 618, pbuf, plen);   /* range */
        free(pbuf);
    }
    {
        /* every one at rest or at the end; the rest while scrolling, a few */
        static int s_logged;
        if (s_logged < 60 || !scrolling || at_end) {
            s_logged++;
            fprintf(stderr, "[input] range list=%d %d..%d epoch=%d scrolling=%d atEnd=%d\n",
                    (int)list_id, (int)start, (int)end, (int)epoch, scrolling, at_end);
        }
    }
}

void host_list_event(int32_t list_id, const char *name)
{
    uint16_t key = 0;
    int listens;
    WireWriter payload;
    uint8_t *pbuf;
    size_t plen;

    if (strcmp(name, "scrollSettle") == 0) key = 441;
    else if (strcmp(name, "startReached") == 0) key = 676;
    if (!key) return;
    view_tree_lock();
    listens = view_tree_node_has_event(view_tree_get(list_id), name);
    view_tree_unlock();
    if (!listens) return;
    ww_init(&payload);
    ww_object(&payload, 0);
    pbuf = ww_take(&payload, &plen);
    if (pbuf) {
        send_view_event(list_id, key, pbuf, plen);
        free(pbuf);
    }
}

void host_view_event_nums(int32_t node_id, const char *name, uint16_t event_key, int n,
                          const uint16_t *keys, const double *vals, const unsigned char *is_int)
{
    int listens, i;
    WireWriter payload;
    uint8_t *pbuf;
    size_t plen;

    view_tree_lock();
    listens = view_tree_node_has_event(view_tree_get(node_id), name);
    view_tree_unlock();
    if (!listens) return;
    ww_init(&payload);
    ww_object(&payload, n);
    for (i = 0; i < n; i++) {
        ww_u16(&payload, keys[i]);
        if (is_int[i]) ww_integer(&payload, (int32_t)vals[i]);
        else ww_real(&payload, vals[i]);
    }
    pbuf = ww_take(&payload, &plen);
    if (pbuf) {
        send_view_event(node_id, event_key, pbuf, plen);
        free(pbuf);
    }
}

#define KEY_KEY_PRESS     594
#define KEY_KEY           593

void host_key_press(int32_t node_id, const char *key)
{
    int listens;
    WireWriter payload;
    uint8_t *pbuf;
    size_t plen;

    view_tree_lock();
    listens = view_tree_node_has_event(view_tree_get(node_id), "keyPress");
    view_tree_unlock();
    if (!listens) return;
    ww_init(&payload);
    ww_object(&payload, 1);
    ww_u16(&payload, KEY_KEY);
    ww_string_c(&payload, key);
    pbuf = ww_take(&payload, &plen);
    if (pbuf) {
        send_view_event(node_id, KEY_KEY_PRESS, pbuf, plen);
        free(pbuf);
    }
    fprintf(stderr, "[input] keyPress node=%d key=%s\n", (int)node_id, key);
}

/* ---- Hardware back button ---- */

#define KEY_BACK          87
#define KEY_DISMISS       149
#define KEY_DISMISSIBLE   152
#define KEY_SCRIM_TAP     656
#define KEY_INDEX         252
#define KEY_NAVIGATE      604
#define KEY_BLOCKS_BACK   843
#define KEY_PASS_BACK     881

extern int host_appstate_back_handler(void);

static void send_empty_view_event(int32_t node_id, uint16_t key)
{
    WireWriter payload;
    uint8_t *pbuf;
    size_t plen;
    ww_init(&payload);
    ww_object(&payload, 0);
    pbuf = ww_take(&payload, &plen);
    if (pbuf) {
        send_view_event(node_id, key, pbuf, plen);
        free(pbuf);
    }
}

static int32_t node_index(const ViewNode *n)
{
    int32_t i;
    for (i = 0; i < n->prop_count; i++)
        if (n->props[i].key == KEY_INDEX && n->props[i].tag == WV_I32)
            return n->props[i].v.i32;
    return -1;
}

typedef struct {
    int32_t overlay;        /* last sheet/modal in tree order */
    int32_t nav;            /* deepest navigator that can go back */
    int32_t nav_depth;
    int32_t nav_index;
} BackTarget;

/* Walk only what is on screen: a navigator shows just its indexed child. */
static void back_walk(int32_t id, int depth, BackTarget *t)
{
    const ViewNode *n = view_tree_get(id);
    int32_t i;
    if (!n || depth > 200)
        return;
    if (strcmp(n->kind, "sheet") == 0 || strcmp(n->kind, "modal") == 0 || strcmp(n->kind, "popover") == 0)
        t->overlay = id;
    if (strcmp(n->kind, "navigator") == 0) {
        int32_t idx = node_index(n);
        const char *tr = view_tree_node_str(n, 533);    /* transition */
        int layers = tr && strcmp(tr, "layers") == 0;
        if (layers) {
            /* every page is on screen and it never pops on back (Leyline
               f8.i()); walk them all, in order, for overlays */
            for (i = 0; i < n->nchildren; i++)
                back_walk(n->children[i], depth + 1, t);
            return;
        }
        if (idx > 0 && depth >= t->nav_depth) {
            t->nav = id;
            t->nav_depth = depth;
            t->nav_index = idx;
        }
        if (idx < 0)
            idx = n->nchildren - 1;
        if (idx >= 0 && idx < n->nchildren)
            back_walk(n->children[idx], depth + 1, t);
        return;
    }
    for (i = 0; i < n->nchildren; i++)
        back_walk(n->children[i], depth + 1, t);
}

/*
 * Route a hardware back press the way Leyline's MainActivity does:
 * the top overlay first, then the deepest navigator that can go back,
 * then the guest's own back handler.  Returns 0 when nobody wants it
 * and the app should exit.
 */
/* Leyline's overlays are dismissible unless they say they are not. */
static int overlay_dismissible(const ViewNode *o)
{
    int32_t i;
    for (i = 0; i < o->prop_count; i++)
        if (o->props[i].key == KEY_DISMISSIBLE)
            return view_tree_node_bool(o, KEY_DISMISSIBLE);
    return 1;
}

int host_overlay_dismiss(int32_t node_id)
{
    const ViewNode *o;
    const char *what;
    int told = 0;
    view_tree_lock();
    o = view_tree_get(node_id);
    if (!o) {
        what = "the node is gone";
        told = -1;
    } else if (view_tree_node_has_event(o, "scrimTap")) {
        /* the guest asked to hear of the tap and decides for itself */
        send_empty_view_event(node_id, KEY_SCRIM_TAP);
        what = "scrimTap";
        told = 1;
    } else if (overlay_dismissible(o)) {
        send_empty_view_event(node_id, KEY_DISMISS);
        what = "dismiss";
        told = 1;
    } else {
        what = "not dismissible";
    }
    view_tree_unlock();
    fprintf(stderr, "[input] scrim of overlay %d tapped: %s\n", (int)node_id, what);
    return told;
}

int host_back_pressed(void)
{
    BackTarget t;
    int32_t root;

    memset(&t, 0, sizeof(t));
    t.nav_depth = -1;

    view_tree_lock();
    root = view_tree_root();
    if (root)
        back_walk(root, 0, &t);

    if (t.overlay) {
        const ViewNode *o = view_tree_get(t.overlay);
        if (o && !view_tree_node_bool(o, KEY_PASS_BACK)) {
            if (overlay_dismissible(o) &&
                !view_tree_node_bool(o, KEY_BLOCKS_BACK)) {
                send_empty_view_event(t.overlay, KEY_DISMISS);
                fprintf(stderr, "[back] dismiss overlay %d\n", (int)t.overlay);
            } else if (view_tree_node_has_event(o, "back")) {
                send_empty_view_event(t.overlay, KEY_BACK);
                fprintf(stderr, "[back] back to overlay %d\n", (int)t.overlay);
            } else {
                fprintf(stderr, "[back] overlay %d swallows back\n", (int)t.overlay);
            }
            view_tree_unlock();
            return 1;
        }
    }
    view_tree_unlock();

    if (t.nav) {
        WireWriter payload;
        uint8_t *pbuf;
        size_t plen;
        ww_init(&payload);
        ww_object(&payload, 1);
        ww_u16(&payload, KEY_INDEX);
        ww_integer(&payload, t.nav_index - 1);
        pbuf = ww_take(&payload, &plen);
        if (pbuf) {
            send_view_event(t.nav, KEY_NAVIGATE, pbuf, plen);
            free(pbuf);
        }
        fprintf(stderr, "[back] navigator %d -> %d\n", (int)t.nav, (int)(t.nav_index - 1));
        return 1;
    }

    if (host_appstate_back_handler()) {
        WireWriter w;
        uint8_t *frame;
        size_t frame_len;
        ww_init(&w);
        ww_i32(&w, 0);
        ww_u8(&w, 1);
        ww_u8(&w, 2);
        frame = ww_take(&w, &frame_len);
        if (frame) {
            host_enqueue_frame(frame, frame_len);
            free(frame);
        }
        fprintf(stderr, "[back] global back\n");
        return 1;
    }
    return 0;
}

/* ---- a video view's events (host_video.c) ----
 * videoSize {width, height} when the engine's tile learns the picture's
 * size, firstFrame {} when it first shows one; each only if the node
 * asked for it, as Leyline's video view does. */
#define KEY_VIDEO_SIZE    677
#define KEY_FIRST_FRAME   749
#define KEY_WIDTH         553
#define KEY_HEIGHT        235

void host_video_view_event(int32_t node_id, int first_frame, int width, int height)
{
    const ViewNode *o;
    int wanted;
    view_tree_lock();
    o = view_tree_get(node_id);
    wanted = o && view_tree_node_has_event(o, first_frame ? "firstFrame" : "videoSize");
    view_tree_unlock();
    if (!wanted) return;
    if (first_frame) {
        send_empty_view_event(node_id, KEY_FIRST_FRAME);
    } else {
        WireWriter payload;
        uint8_t *pbuf;
        size_t plen;
        ww_init(&payload);
        ww_object(&payload, 2);
        ww_u16(&payload, KEY_WIDTH);
        ww_integer(&payload, width);
        ww_u16(&payload, KEY_HEIGHT);
        ww_integer(&payload, height);
        pbuf = ww_take(&payload, &plen);
        if (pbuf) {
            send_view_event(node_id, KEY_VIDEO_SIZE, pbuf, plen);
            free(pbuf);
        }
    }
}
