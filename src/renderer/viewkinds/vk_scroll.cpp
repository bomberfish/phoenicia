#include "pch.h"
#include "../xaml_bridge.h"

using namespace Windows::UI;
using namespace Windows::UI::Xaml;
using namespace Windows::UI::Xaml::Controls;
using namespace Platform;

namespace PhoenixRenderer {

UIElement^ VK_CreateScroll(view_node_t *node, bool horizontal)
{
    auto sv = ref new ScrollViewer();

    ApplyCommonProps(sv, node);

    if (horizontal) {
        sv->HorizontalScrollBarVisibility = ScrollBarVisibility::Auto;
        sv->VerticalScrollBarVisibility = ScrollBarVisibility::Disabled;
        sv->HorizontalScrollMode = ScrollMode::Enabled;
        sv->VerticalScrollMode = ScrollMode::Disabled;
    } else {
        sv->VerticalScrollBarVisibility = ScrollBarVisibility::Auto;
        sv->HorizontalScrollBarVisibility = ScrollBarVisibility::Disabled;
        sv->VerticalScrollMode = ScrollMode::Enabled;
        sv->HorizontalScrollMode = ScrollMode::Disabled;
    }

    // Scroll contains a single child or a stack of children
    if (node->child_count == 1) {
        sv->Content = XamlBridge::Realize(node->children[0]);
    } else if (node->child_count > 1) {
        auto sp = ref new StackPanel();
        if (horizontal) sp->Orientation = Orientation::Horizontal;
        for (int i = 0; i < node->child_count; i++) {
            auto child_el = XamlBridge::Realize(node->children[i]);
            if (child_el) sp->Children->Append(child_el);
        }
        sv->Content = sp;
    }

    return sv;
}

} // namespace PhoenixRenderer
