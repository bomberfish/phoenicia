/*
 * host_input_events.h — Host-to-guest UI input event delivery.
 *
 * These send VIEW EVENT frames (not host dispatch events) back to the guest
 * when the user interacts with the UI — typing in an input field, pressing
 * a button, or submitting a form.
 *
 * View event frames use a different wire format than host dispatch events:
 *   {u32(0), u8(1), u8(1), i32(node_id), u16(event_key), wire_object(payload)}
 * This was reverse-engineered from phoenix-qt ui_model.cc::dispatchView().
 *
 * Schema keys (from guest_prop_names.inc, verified against phoenix-qt):
 *   changeText = 576, text = 499, eventCount = 811
 *   press = 614, submit = 628
 */
#ifndef HOST_INPUT_EVENTS_H
#define HOST_INPUT_EVENTS_H

#include <stdint.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

/*
 * Send a text change event for an input node.
 *
 * This mimics the phoenix-qt UiModel::editText flow:
 * - Increments a per-node event counter
 * - Dispatches a "changeText" view event with {text, eventCount}
 *
 * The guest uses eventCount to reconcile stale updates (e.g. if the
 * guest pushes a forceValue while the user is typing).
 */
void host_input_text_change(int32_t node_id, const char *text, size_t len);

/*
 * Send a submit event for an input node (e.g. pressing Enter/Return).
 *
 * Dispatches a "submit" view event with an empty payload.
 * The node must have "submit" in its "on" prop array.
 */
void host_input_submit(int32_t node_id);

/*
 * Send a press event for a pressable node (button, link, etc.).
 *
 * Dispatches a "press" view event with an empty payload.
 * The node must have "press" in its "on" prop array.
 */
void host_press(int32_t node_id);

/* A link in a text node's spans was tapped: "linkPress" {url}. */
void host_link_press(int32_t node_id, const char *url);

/* A list row was tapped and nothing inside it took the tap: Leyline's
 * rowPress {index, epoch}.  index is the row's position in the whole list
 * (the list's "first" plus its place among the rows the guest has sent). */
void host_row_press(int32_t list_id, int32_t index);

/* The window's insets in dp: how much of each edge is taken by system
 * bars, and by the on-screen keyboard at the bottom.  Until told, the
 * guest keeps room at the top for an Android status bar. */
void host_send_insets(float top, float bottom, float left, float right, float keyboard);

/* The scrim around a sheet was tapped.  The guest hears "scrimTap" if it
 * asked to, otherwise "dismiss" if the sheet may be dismissed (it then
 * deletes the node).  Returns 1 when it was told, 0 when the sheet stays,
 * -1 when the node no longer exists. */
int host_overlay_dismiss(int32_t node_id);

/* A finger held down on a view that listens for longPress, or on a list
 * row with nothing of its own to hold (rowLongPress {index, epoch}): how a
 * message's context menu is asked for. */
void host_long_press(int32_t node_id);
void host_row_long_press(int32_t list_id, int32_t index);
void host_row_press_down(int32_t list_id, int32_t index);
void host_row_press_release(int32_t list_id, const char *why);
void host_nav_appeared(int32_t nav_id, int32_t index);
void host_view_visibility(int32_t node_id, int visible);

/* The rows of a list now on screen: Leyline's range {start, end, epoch,
 * scrolling, atEnd, screenStart, screenEnd}; end is one past the last. */
void host_list_range(int32_t list_id, int32_t start, int32_t end, int scrolling, int at_end);

/* An event without a payload ("scrollSettle", "startReached"), sent if the
 * node listens for it. */
void host_list_event(int32_t list_id, const char *name);

/* An event with numbers for fields, if the node listens for it: name is its
 * name in the node's "on", event_key its number; each field is keys[i] =
 * vals[i], an integer where is_int[i], else a real. */
void host_view_event_nums(int32_t node_id, const char *name, uint16_t event_key, int n,
                          const uint16_t *keys, const double *vals, const unsigned char *is_int);

/* keyPress {key}: a key the text box does not turn into text ("Backspace"),
 * if the node listens for it (Leyline q8.onKeyDown, m8). */
void host_key_press(int32_t node_id, const char *key);

/*
 * Get the current event counter for a node. Returns 0 if the node has
 * no tracked counter yet. Used by forceValue to check freshness:
 * forceValue.eventCount must be >= host's lastEdit (this counter).
 */
int host_input_get_event_count(int32_t node_id);

/*
 * Route a hardware back press: the top sheet/modal, then the deepest
 * navigator that can go back, then the guest's setBackHandler.
 * Returns nonzero if it was handled; 0 means let the app exit.
 */
int host_back_pressed(void);

#ifdef __cplusplus
}
#endif

#endif /* HOST_INPUT_EVENTS_H */
