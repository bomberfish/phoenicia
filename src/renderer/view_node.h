#pragma once

#include "viewkind_map.h"

#ifdef __cplusplus
extern "C" {
#endif

#define VN_MAX_CHILDREN 256
#define VN_MAX_PROPS    64
#define VN_KEY_MAX      128

typedef enum {
    PROP_NONE = 0,
    PROP_FLOAT,
    PROP_INT,
    PROP_BOOL,
    PROP_STRING,
    PROP_COLOR,
    PROP_RECT,
    PROP_ARRAY,
} prop_type_t;

typedef struct {
    double left, top, right, bottom;
} rect_value_t;

typedef struct {
    char name[64];
    prop_type_t type;
    union {
        double f;
        int i;
        int b;
        char s[256];
        unsigned int color; /* ARGB */
        rect_value_t rect;
    } value;
} prop_t;

typedef struct view_node {
    viewkind_t kind;
    char key[VN_KEY_MAX];
    prop_t props[VN_MAX_PROPS];
    int prop_count;
    struct view_node *children[VN_MAX_CHILDREN];
    int child_count;
    void *xaml_element; /* opaque pointer to the C++/CX UIElement */
    int dirty;
} view_node_t;

view_node_t *view_node_create(viewkind_t kind, const char *key);
void view_node_destroy(view_node_t *node);
void view_node_destroy_tree(view_node_t *node);

void view_node_set_prop_float(view_node_t *node, const char *name, double val);
void view_node_set_prop_int(view_node_t *node, const char *name, int val);
void view_node_set_prop_bool(view_node_t *node, const char *name, int val);
void view_node_set_prop_string(view_node_t *node, const char *name, const char *val);
void view_node_set_prop_color(view_node_t *node, const char *name, unsigned int argb);
void view_node_set_prop_rect(view_node_t *node, const char *name, double l, double t, double r, double b);

const prop_t *view_node_get_prop(const view_node_t *node, const char *name);

void view_node_add_child(view_node_t *parent, view_node_t *child);
void view_node_clear_children(view_node_t *node);

view_node_t *view_node_find_by_key(view_node_t *root, const char *key);

#ifdef __cplusplus
}
#endif
