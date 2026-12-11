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

/* Known prop keys (from phoenix-qt guest_schema.h) */
#define PROP_TEXT       499
#define PROP_URI        460
#define PROP_ENABLED    612
#define PROP_ON         617
#define PROP_PRESS      614
#define PROP_COLOR      497
#define PROP_BG_COLOR    79
#define PROP_FONT_SIZE  165
#define PROP_PLACEHOLDER 489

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

/* Extract text content (prop 499) from a node. Returns bytes written. */
int view_tree_find_text(int32_t id, char *buf, size_t bufsz);

/* Count of nodes in the tree. */
int view_tree_node_count(void);

#ifdef __cplusplus
}
#endif

#endif /* VIEW_TREE_H */
