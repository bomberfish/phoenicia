/*
 * view_tree.h — In-memory view tree built from Phoenix ops batches.
 *
 * Nodes are created/updated/deleted by the guest via binary ops.
 * The tree is walked for rendering (XAML on WP8.1, dump on dev).
 */
#ifndef VIEW_TREE_H
#define VIEW_TREE_H

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Prop keys: 0-indexed into guest_prop_names.inc (verified with extract script) */
#define PROP_AXIS        86
#define PROP_BACKGROUND  90
#define PROP_BORDER_COLOR 104
#define PROP_BORDER_WIDTH 107
#define PROP_COLOR      129
#define PROP_ENABLED    175
#define PROP_FIRST      194
#define PROP_FLEX       198
#define PROP_FONT_SIZE  207
#define PROP_FONT_WEIGHT 208
#define PROP_FORCE_VALUE 209
#define PROP_GAP        220
#define PROP_HEIGHT     235
#define PROP_INDEX      252
#define PROP_MARGIN     287
#define PROP_MAX_LINES  293
#define PROP_MULTILINE  311
#define PROP_ON         320
#define PROP_OPACITY    322
#define PROP_PADDING    332
#define PROP_PLACEHOLDER 354
#define PROP_POSITION   371
#define PROP_PRESSABLE  382
#define PROP_SECURE     445
#define PROP_SRC        471
#define PROP_TEXT       499
#define PROP_TEXT_INPUT_STATE 505
#define PROP_URI        542
#define PROP_VALUE      543
#define PROP_WIDTH      553
#define PROP_ZINDEX     562
#define PROP_WORKLET    733
#define PROP_PRESS      614
#define PROP_SUBMIT     628

/* Forward decl of Wv from wire.h */
struct Wv;

/* Extracted forceValue object from guest UPDATE ops.
 * The guest sends forceValue to programmatically set input field content
 * (e.g. clearing the email field during the login flow).
 * Fields are extracted by type since we only know text(499) and eventCount(811)
 * key indices; seq/start/end are identified by their wire types. */
typedef struct {
    int64_t seq;          /* i64: sequence number — only apply when changed */
    char   *text;         /* string at key 499: replacement text */
    int32_t start;        /* i32: selection start */
    int32_t end;          /* i32: selection end */
    int64_t event_count;  /* i64 at key 811: must be >= host's lastEdit */
    int     valid;        /* nonzero if a forceValue has been extracted */
} ForceValue;

/* One element of a text node's "spans": a run of text with its styles. */
#define VT_SPAN_BOLD       0x01
#define VT_SPAN_ITALIC     0x02
#define VT_SPAN_UNDERLINE  0x04
#define VT_SPAN_STRIKE     0x08
#define VT_SPAN_CODE       0x10
#define VT_SPAN_HAS_COLOR  0x20
typedef struct {
    char     *text;
    char     *link;       /* url, or NULL */
    uint32_t  color;      /* ARGB, if VT_SPAN_HAS_COLOR */
    uint32_t  flags;
} VtSpan;

/* A single property: u16 key + deep-copied value */
typedef struct {
    uint16_t key;
    uint8_t  tag;
    union {
        int         boolean;
        int32_t     i32;
        int64_t     i64;
        double      f64;
        struct { char *data; int32_t len; } str;
        /* an array keeps its strings, and every element as a 32-bit word
           too (f64 as f32 bits), which is what worklets are made of */
        struct { char **strings; int32_t count; int32_t *words; int32_t nwords;
                 VtSpan *spans; int32_t nspans; } arr;   /* spans: the object elements */
        float rect[4];
    } v;
} VtProp;

typedef struct {
    int32_t  id;
    char     kind[64];
    VtProp  *props;
    int32_t  prop_count;
    int32_t  prop_cap;
    int32_t *children;
    int32_t  nchildren;
    int32_t  cap_children;
    int         event_count;
    ForceValue  force_value;
    /* Change tracking for incremental renderers.  All three are taken from
     * one counter that only grows:
     *   gen           set when the node is CREATEd (a re-created id differs)
     *   props_rev     set whenever its props change (CREATE, UPDATE)
     *   children_rev  set whenever its child list changes */
    uint32_t    gen;
    uint32_t    props_rev;
    uint32_t    children_rev;
} ViewNode;

void view_tree_init(void);
void view_tree_destroy(void);

/* The tree is written by the host thread (ops batches) and read by the UI
 * thread (renderer).  view_tree_apply_ops takes this lock itself; a reader
 * on another thread holds it for as long as it uses ViewNode pointers.
 * Recursive. */
void view_tree_lock(void);
void view_tree_unlock(void);

/* The node the guest last asked to focus (FOCUS op), once: returns the id
 * and forgets the request.  0 if there is none pending. */
int32_t view_tree_take_focus_request(void);

/* Process an ops batch from the guest. */
void view_tree_apply_ops(const uint8_t *batch, size_t len);

/* Dump the tree to a FILE (stderr for debug). */
void view_tree_dump(FILE *out);

/* Get the root node id. Returns 0 if no root set. */
int32_t view_tree_root(void);

/* Look up a node by id. Returns NULL if not found. */
const ViewNode *view_tree_get(int32_t id);

/* Get a string property value from a node. Returns NULL if not found. */
const char *view_tree_node_str(const ViewNode *node, uint16_t key);

/* Get a boolean property value from a node. Returns 0 if not found or false. */
int view_tree_node_bool(const ViewNode *node, uint16_t key);

/* Check if a node's "on" prop (PROP_ON) contains a given event name.
 * Returns 1 if found, 0 otherwise. */
int view_tree_node_has_event(const ViewNode *node, const char *event_name);

/* Extract text content (prop 499) from a node. Returns bytes written. */
int view_tree_find_text(int32_t id, char *buf, size_t bufsz);

/* Get the ForceValue for a node, or NULL if none has been set. */
const ForceValue *view_tree_node_force_value(const ViewNode *node);

/* Count of nodes in the tree. */
int view_tree_node_count(void);

/* ---- Motion ----
 * The guest animates views natively: a view's worklet prop binds some of its
 * properties to numbered slots, and MOTION ops set the slots (or spring them
 * to a target).  This is the state of the slots as it affects one view. */
enum {
    VT_MOTION_TX    = 1 << 0,
    VT_MOTION_TY    = 1 << 1,
    VT_MOTION_SCALE = 1 << 2,
    VT_MOTION_ROT   = 1 << 3,
    VT_MOTION_ALPHA = 1 << 4,
    VT_MOTION_BG    = 1 << 5
};

typedef struct {
    unsigned has;         /* VT_MOTION_* for the channels the slots drive */
    float    tx, ty, scale, rotation, alpha;
    uint32_t background;  /* ARGB */
} VtMotion;

/* Nonzero if the node has a worklet. */
int view_tree_node_has_worklet(const ViewNode *node);

/* Evaluates the node's worklet against the current slots. */
void view_tree_node_motion(const ViewNode *node, VtMotion *out);

/* Grows whenever a MOTION op changes a slot. */
uint32_t view_tree_motion_rev(void);

#ifdef __cplusplus
}
#endif

#endif /* VIEW_TREE_H */
