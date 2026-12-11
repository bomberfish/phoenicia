#include "msvc_compat.h"
#include "view_node.h"
#include <stdlib.h>
#include <string.h>

view_node_t *view_node_create(viewkind_t kind, const char *key)
{
    view_node_t *n = (view_node_t *)calloc(1, sizeof(view_node_t));
    if (!n) return NULL;
    n->kind = kind;
    if (key) {
        strncpy(n->key, key, VN_KEY_MAX - 1);
        n->key[VN_KEY_MAX - 1] = '\0';
    }
    n->dirty = 1;
    return n;
}

void view_node_destroy(view_node_t *node)
{
    if (!node) return;
    free(node);
}

void view_node_destroy_tree(view_node_t *node)
{
    if (!node) return;
    for (int i = 0; i < node->child_count; i++)
        view_node_destroy_tree(node->children[i]);
    view_node_destroy(node);
}

static prop_t *find_or_add_prop(view_node_t *node, const char *name)
{
    for (int i = 0; i < node->prop_count; i++) {
        if (strcmp(node->props[i].name, name) == 0)
            return &node->props[i];
    }
    if (node->prop_count >= VN_MAX_PROPS) return NULL;
    prop_t *p = &node->props[node->prop_count++];
    strncpy(p->name, name, sizeof(p->name) - 1);
    return p;
}

void view_node_set_prop_float(view_node_t *node, const char *name, double val)
{
    prop_t *p = find_or_add_prop(node, name);
    if (!p) return;
    p->type = PROP_FLOAT;
    p->value.f = val;
    node->dirty = 1;
}

void view_node_set_prop_int(view_node_t *node, const char *name, int val)
{
    prop_t *p = find_or_add_prop(node, name);
    if (!p) return;
    p->type = PROP_INT;
    p->value.i = val;
    node->dirty = 1;
}

void view_node_set_prop_bool(view_node_t *node, const char *name, int val)
{
    prop_t *p = find_or_add_prop(node, name);
    if (!p) return;
    p->type = PROP_BOOL;
    p->value.b = val;
    node->dirty = 1;
}

void view_node_set_prop_string(view_node_t *node, const char *name, const char *val)
{
    prop_t *p = find_or_add_prop(node, name);
    if (!p) return;
    p->type = PROP_STRING;
    if (val)
        strncpy(p->value.s, val, sizeof(p->value.s) - 1);
    else
        p->value.s[0] = '\0';
    node->dirty = 1;
}

void view_node_set_prop_color(view_node_t *node, const char *name, unsigned int argb)
{
    prop_t *p = find_or_add_prop(node, name);
    if (!p) return;
    p->type = PROP_COLOR;
    p->value.color = argb;
    node->dirty = 1;
}

void view_node_set_prop_rect(view_node_t *node, const char *name,
                             double l, double t, double r, double b)
{
    prop_t *p = find_or_add_prop(node, name);
    if (!p) return;
    p->type = PROP_RECT;
    p->value.rect.left = l;
    p->value.rect.top = t;
    p->value.rect.right = r;
    p->value.rect.bottom = b;
    node->dirty = 1;
}

const prop_t *view_node_get_prop(const view_node_t *node, const char *name)
{
    if (!node || !name) return NULL;
    for (int i = 0; i < node->prop_count; i++) {
        if (strcmp(node->props[i].name, name) == 0)
            return &node->props[i];
    }
    return NULL;
}

void view_node_add_child(view_node_t *parent, view_node_t *child)
{
    if (!parent || !child) return;
    if (parent->child_count >= VN_MAX_CHILDREN) return;
    parent->children[parent->child_count++] = child;
}

void view_node_clear_children(view_node_t *node)
{
    if (!node) return;
    for (int i = 0; i < node->child_count; i++) {
        view_node_destroy_tree(node->children[i]);
        node->children[i] = NULL;
    }
    node->child_count = 0;
}

view_node_t *view_node_find_by_key(view_node_t *root, const char *key)
{
    if (!root || !key) return NULL;
    if (strcmp(root->key, key) == 0) return root;
    for (int i = 0; i < root->child_count; i++) {
        view_node_t *found = view_node_find_by_key(root->children[i], key);
        if (found) return found;
    }
    return NULL;
}
