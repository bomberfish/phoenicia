/*
 * xaml_renderer.h — WP8.1 XAML renderer for the binary-ops view tree.
 *
 * Walks the ViewNode tree (view_tree.h) and creates/updates WP8.1 XAML
 * controls. Hooks up input events (text change, press, submit) to send
 * view event frames back to the guest via host_input_events.h.
 *
 * This replaces the old JSON-based renderer.cpp/xaml_bridge.cpp which
 * used view_node_t and string property names. The new renderer uses
 * ViewNode with u16 property keys from the binary ops protocol.
 */
#ifndef XAML_RENDERER_H
#define XAML_RENDERER_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/*
 * Initialize the XAML renderer. On WP8.1, root_panel is a pointer to
 * the Panel^ that serves as the root container. On dev builds (no XAML),
 * pass NULL — the renderer becomes a no-op.
 */
void xaml_renderer_init(void *root_panel);

/*
 * Re-render the XAML tree from the current view_tree state.
 * Call this after view_tree_apply_ops() to sync the XAML UI.
 *
 * The renderer diffs the view tree against its internal element map
 * and creates/updates/removes XAML elements as needed.
 */
void xaml_renderer_update(void);

/*
 * Tear down the XAML renderer and release all elements.
 */
void xaml_renderer_shutdown(void);

#ifdef __cplusplus
}
#endif

#endif /* XAML_RENDERER_H */
