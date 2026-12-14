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

/* The forceValue of an input: text the guest writes into it (the composer
 * emptied after a send, a mention completed, a field cleared at sign-in).
 * Leyline applies one once, when its seq is new. */
typedef struct {
    int64_t seq;          /* changes with every write */
    int64_t serial;       /* counts the writes seen, for the renderer */
    char   *text;         /* the text to show */
    int32_t start;        /* selection to leave, or -1 */
    int32_t end;
    int64_t event_count;  /* the changeText the guest had seen */
    int     has_event_count;    /* 0: the write goes through regardless */
    int     valid;        /* nonzero once one has arrived */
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
        /* an object keeps its fields that are numbers or booleans (as 0/1):
           enough for the requests the guest makes with one ({seq, index,
           animated} and the like) */
        struct { uint16_t *keys; double *nums; int32_t n; } obj;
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
    /* What the motion engine last wrote to this view (see Motion below). */
    struct VtMotion_ *motion;
    uint32_t    motion_rev;
    uint8_t     motion_dirty;
    uint8_t     touched;        /* in the list view_tree_take_touched hands out */
    /* The last ScrollTo op for this node (a list): bring row "index" into
     * view.  serial counts the requests; 0: there has been none. */
    struct {
        uint32_t serial;
        int32_t  index;         /* the row, counted over the whole list */
        float    offset;        /* dp to leave before it (align start) */
        float    end_offset;    /* dp to leave after it (align end) */
        uint8_t  align;         /* 0 start, 1 center, 2 end, 3 visible */
        uint8_t  animated;
    } scroll_to;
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

/* Process an ops batch from the guest.  Never waits for the lock: if a
 * reader holds it, the batch is copied and applied, in order, as soon as
 * the lock is next taken (by that reader before it lets go, or by anyone
 * after).  A reader that takes the lock therefore sees every batch that
 * came before. */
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

/* A number in an object prop: field of the object at key.  Returns 1 and
 * sets *out if the node has the object and the object has the field. */
int view_tree_node_obj_num(const ViewNode *node, uint16_t key, uint16_t field, double *out);

/* Check if a node's "on" prop (PROP_ON) contains a given event name.
 * Returns 1 if found, 0 otherwise. */
int view_tree_node_has_event(const ViewNode *node, const char *event_name);

/* Extract text content (prop 499) from a node. Returns bytes written. */
int view_tree_find_text(int32_t id, char *buf, size_t bufsz);

/* Get the ForceValue for a node, or NULL if none has been set. */
const ForceValue *view_tree_node_force_value(const ViewNode *node);

/* The node that lists id among its children (the one that did so last), or
 * 0.  Known for an id that is listed before its node is made, too. */
int32_t view_tree_parent_of(int32_t id);

/* The nodes made or changed (props, children) since the last call, each
 * once; a node that lost a child to a DELETE is among them.  Returns how
 * many ids were stored; call again while it returns cap. */
int32_t view_tree_take_touched(int32_t *ids, int32_t cap);

/* Count of nodes in the tree. */
int view_tree_node_count(void);

/* ---- Motion ----
 * The guest animates views natively.  A view's worklet props (worklet,
 * panWorklet, pinchWorklet, viewMotion) are programs for the guest's own
 * motion engine, and MOTION ops are commands to it; the tree only passes
 * them on (see host_motion.c).  Each frame the engine answers with writes,
 * (view, channel, value), which are kept here for the renderer.
 *
 * Channels, as Leyline's (oh/k0.java):
 *    1 translateX dp    2 translateY dp   3 scale       4 scaleX
 *    5 scaleY           6 rotation deg    7 alpha       8 background ARGB
 *    9 corner radius dp 10 border ARGB    11 tint ARGB  12 text ARGB
 *   17 paddingBottom    18 height dp      19 width dp   27 paddingTop
 * Values are f32 bits, colours are the ARGB itself. */
#define VT_MOTION_CHANNELS 32

typedef struct VtMotion_ {
    uint32_t has;                        /* bit c: channel c has a value */
    int32_t  bits[VT_MOTION_CHANNELS];
} VtMotion;

/* Where the tree sends what the motion engine needs to know.  Called on
 * the thread that applies ops, with the tree locked. */
typedef struct {
    void (*apply)(const int32_t *words, int32_t n);            /* MOTION op */
    /* kind: 0 worklet, 1 panWorklet, 2 pinchWorklet; n == 0 takes it away */
    void (*worklet)(int32_t view, int kind, const int32_t *words, int32_t n);
    void (*view_motion)(int32_t view, const int32_t *words, int32_t n);   /* n < 0: none */
    /* prop: 1 translateX, 2 translateY, 3 scaleFactor, 4 scaleX, 5 scaleY,
       6 rotation, 7 opacity; NaN when the prop is taken away */
    void (*declare)(int32_t view, int prop, float value);
    void (*drop_view)(int32_t view);
} VtMotionSink;

void view_tree_set_motion_sink(const VtMotionSink *sink);

/* A write from the engine.  Tree locked by the caller; unknown views are
 * ignored. */
void view_tree_motion_write(int32_t view, int32_t channel, int32_t bits);

/* n writes as (view, channel, bits) triples, taking the lock itself and,
 * like view_tree_apply_ops, never waiting for it. */
void view_tree_motion_writes(const int32_t *triples, int32_t n);

/* The node's channel values, or NULL if the engine never wrote to it. */
const VtMotion *view_tree_node_motion(const ViewNode *node);

/* Changes whenever one of the node's channels does (0: never written). */
uint32_t view_tree_node_motion_rev(const ViewNode *node);

/* The views written to since the last call (each once).  Returns how many
 * ids were stored; call again while it returns cap. */
int32_t view_tree_motion_take_dirty(int32_t *ids, int32_t cap);

#ifdef __cplusplus
}
#endif

#endif /* VIEW_TREE_H */
