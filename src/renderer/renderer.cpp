#include "pch.h"
#include "renderer.h"
#include "xaml_bridge.h"
#include "tree_parser.h"
#include "view_node.h"

using namespace Windows::UI::Xaml;
using namespace Windows::UI::Xaml::Controls;

namespace {
    view_node_t *g_current_tree = nullptr;
    void (*g_tap_cb)(const char*, const char*) = nullptr;
    void (*g_input_cb)(const char*, const char*) = nullptr;
    void (*g_scroll_cb)(const char*, double) = nullptr;
}

extern "C" {

void renderer_init(void)
{
    g_current_tree = nullptr;
}

void renderer_shutdown(void)
{
    if (g_current_tree) {
        view_node_destroy_tree(g_current_tree);
        g_current_tree = nullptr;
    }
    PhoenixRenderer::XamlBridge::Shutdown();
}

renderer_result_t renderer_update(const char *view_tree_json, int len)
{
    if (!view_tree_json || len <= 0) return RENDERER_ERR_PARSE;

    view_node_t *new_tree = tree_parse(view_tree_json, len);
    if (!new_tree) return RENDERER_ERR_PARSE;

    // For day-1, always do a full re-render
    PhoenixRenderer::XamlBridge::Clear();

    if (g_current_tree) {
        view_node_destroy_tree(g_current_tree);
    }
    g_current_tree = new_tree;

    // Realize the tree into XAML
    auto root_el = PhoenixRenderer::XamlBridge::Realize(new_tree);
    if (!root_el) return RENDERER_ERR_NO_ROOT;

    return RENDERER_OK;
}

renderer_result_t renderer_handle_event(const char *event_json, int len)
{
    // Events from Phoenix core (e.g., navigation changes, list updates)
    // For day-1, we re-render the full tree on any event.
    // A production version would apply incremental updates.
    (void)event_json;
    (void)len;
    return RENDERER_OK;
}

void renderer_set_tap_callback(void (*cb)(const char *key, const char *action))
{
    g_tap_cb = cb;
}

void renderer_set_input_callback(void (*cb)(const char *key, const char *text))
{
    g_input_cb = cb;
}

void renderer_set_scroll_callback(void (*cb)(const char *key, double offset))
{
    g_scroll_cb = cb;
}

} // extern "C"
