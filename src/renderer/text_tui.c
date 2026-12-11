#include "msvc_compat.h"
/*
 * text_tui.c — Text-mode renderer for dev builds.
 *
 * Walks the view tree and renders to stdout. Shows hierarchy, text nodes,
 * and structural info. Used for debugging without XAML or a real GUI.
 */
#include "text_tui.h"
#include "view_tree.h"

#include <stdio.h>
#include <string.h>

/* ViewKind categories — Phoenix uses lowercase kind strings */
static int is_text_kind(const char *kind)
{
    return strcmp(kind, "text") == 0
        || strcmp(kind, "markup") == 0;
}

static int is_input_kind(const char *kind)
{
    return strcmp(kind, "input") == 0;
}

static int is_image_kind(const char *kind)
{
    return strcmp(kind, "image") == 0;
}

static int is_scroll_kind(const char *kind)
{
    return strcmp(kind, "scroll") == 0
        || strcmp(kind, "hscroll") == 0
        || strcmp(kind, "list") == 0;
}

/* Render a single node at given depth. Returns count of text nodes printed. */
static int render_node(int32_t id, int depth, int max_depth)
{
    const ViewNode *node;
    const char *text;
    const char *uri;
    const char *placeholder;
    int count = 0;
    int i;

    if (depth > max_depth)
        return 0;

    node = view_tree_get(id);
    if (!node)
        return 0;

    text = view_tree_node_str(node, PROP_TEXT);
    uri = view_tree_node_str(node, PROP_URI);
    if (!uri)
        uri = view_tree_node_str(node, PROP_SRC);
    placeholder = view_tree_node_str(node, PROP_PLACEHOLDER);

    if (is_text_kind(node->kind) && text) {
        for (i = 0; i < depth; i++)
            fputs("  ", stdout);
        printf("%s\n", text);
        count = 1;
    } else if (is_input_kind(node->kind)) {
        for (i = 0; i < depth; i++)
            fputs("  ", stdout);
        {
            const char *val = view_tree_node_str(node, PROP_VALUE);
            int is_secure = view_tree_node_bool(node, PROP_SECURE);
            if (val && val[0]) {
                if (is_secure)
                    printf("[****]\n");
                else
                    printf("[%s]\n", val);
            } else if (placeholder && placeholder[0]) {
                printf("[%s]\n", placeholder);
            } else {
                printf("[...]\n");
            }
        }
    } else if (is_image_kind(node->kind) && uri) {
        for (i = 0; i < depth; i++)
            fputs("  ", stdout);
        printf("[img: %.60s]\n", uri);
    } else if (is_scroll_kind(node->kind)) {
        for (i = 0; i < depth; i++)
            fputs("  ", stdout);
        printf("--- %s (%d items) ---\n", node->kind, node->nchildren);
    }

    for (i = 0; i < node->nchildren; i++)
        count += render_node(node->children[i], depth + 1, max_depth);

    return count;
}

int text_tui_render(void)
{
    int32_t root = view_tree_root();
    int count;

    if (root == 0) {
        printf("(empty tree)\n");
        return 0;
    }

    printf("=== Phoenix View Tree (%d nodes) ===\n", view_tree_node_count());
    count = render_node(root, 0, 64);
    printf("=== %d text nodes ===\n", count);
    return count;
}

/* Collect only the visible text from the tree in reading order. */
static int collect_text(int32_t id, int depth)
{
    const ViewNode *node;
    const char *text;
    int count = 0;
    int i;

    node = view_tree_get(id);
    if (!node)
        return 0;

    text = view_tree_node_str(node, PROP_TEXT);

    if (is_text_kind(node->kind) && text && text[0]) {
        printf("%s\n", text);
        count = 1;
    }

    for (i = 0; i < node->nchildren; i++)
        count += collect_text(node->children[i], depth + 1);

    return count;
}

int text_tui_render_text_only(void)
{
    int32_t root = view_tree_root();
    if (root == 0)
        return 0;
    return collect_text(root, 0);
}
