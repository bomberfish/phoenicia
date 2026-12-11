#include "pch.h"
#include "../xaml_bridge.h"

using namespace Windows::UI;
using namespace Windows::UI::Xaml;
using namespace Windows::UI::Xaml::Controls;
using namespace Platform;

namespace PhoenixRenderer {

// The "flow" ViewKind is a flex-wrap layout. WP8.1 doesn't have a built-in
// WrapPanel, but the WinRT Toolkit includes one. For day-1, we approximate
// with a horizontally-wrapping ItemsWrapGrid inside an ItemsControl.
// Fallback: just use a StackPanel with horizontal orientation — items that
// overflow will be clipped, but it's functional for day-1.

UIElement^ VK_CreateFlow(view_node_t *node)
{
    // Use a simple horizontal StackPanel wrapped in a scroll as a day-1 approximation.
    // A proper WrapPanel would need a custom Panel subclass.
    auto sp = ref new StackPanel();
    sp->Orientation = Orientation::Horizontal;

    ApplyCommonProps(sp, node);

    const prop_t *p;
    double gap = 0;
    if ((p = view_node_get_prop(node, "gap")))
        gap = p->value.f;

    for (int i = 0; i < node->child_count; i++) {
        auto child_el = XamlBridge::Realize(node->children[i]);
        if (!child_el) continue;

        if (i > 0 && gap > 0) {
            auto fe = dynamic_cast<FrameworkElement^>(child_el);
            if (fe) {
                auto m = fe->Margin;
                m.Left += gap;
                fe->Margin = m;
            }
        }

        sp->Children->Append(child_el);
    }

    return sp;
}

} // namespace PhoenixRenderer
