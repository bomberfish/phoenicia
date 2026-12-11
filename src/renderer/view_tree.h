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
#define PROP_BACKGROUND  90
#define PROP_COLOR      129
#define PROP_ENABLED    175
#define PROP_FONT_SIZE  207
#define PROP_FORCE_VALUE 209
#define PROP_ON         320
#define PROP_PLACEHOLDER 354
#define PROP_PRESSABLE  382
#define PROP_SECURE     445
#define PROP_SRC        471
#define PROP_TEXT       499
#define PROP_TEXT_INPUT_STATE 505
#define PROP_URI        542
#define PROP_VALUE      543
#define PROP_PRESS      614
#define PROP_SUBMIT     628

/* Forward decl of Wv from wire.h */
struct Wv;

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
        struct { char **strings; int32_t count; } arr;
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
    int      event_count;
} ViewNode;

void view_tree_init(void);
void view_tree_destroy(void);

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

/* Count of nodes in the tree. */
int view_tree_node_count(void);

#ifdef __cplusplus
}
#endif

#endif /* VIEW_TREE_H */
