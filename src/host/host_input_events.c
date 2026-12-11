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
