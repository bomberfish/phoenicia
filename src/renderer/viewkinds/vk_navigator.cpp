#include "pch.h"
#include "../xaml_bridge.h"

using namespace Windows::UI;
using namespace Windows::UI::Xaml;
using namespace Windows::UI::Xaml::Controls;
using namespace Platform;

namespace PhoenixRenderer {

// The "navigator" ViewKind manages a navigation stack — login screen,
// channel list, chat view. On WP8.1 we render it as a Grid that shows
// only the topmost child (the "index" prop selects which screen is active).

UIElement^ VK_CreateNavigator(view_node_t *node)
{
    auto grid = ref new Grid();

    ApplyCommonProps(grid, node);

    const prop_t *p;
    int active_index = -1;
    if ((p = view_node_get_prop(node, "index")))
        active_index = p->value.i;

    // Realize all children but only show the active one.
    // If no index is set, show the last child (top of stack).
    for (int i = 0; i < node->child_count; i++) {
        auto child_el = XamlBridge::Realize(node->children[i]);
        if (!child_el) continue;

        auto fe = dynamic_cast<FrameworkElement^>(child_el);
        if (fe) {
            bool visible = (active_index >= 0)
                ? (i == active_index)
                : (i == node->child_count - 1);
            fe->Visibility = visible ? Visibility::Visible : Visibility::Collapsed;
        }

        grid->Children->Append(child_el);
    }

    return grid;
}

} // namespace PhoenixRenderer
