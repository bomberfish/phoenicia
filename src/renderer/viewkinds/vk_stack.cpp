#include "pch.h"
#include "../xaml_bridge.h"

using namespace Windows::UI;
using namespace Windows::UI::Xaml;
using namespace Windows::UI::Xaml::Controls;
using namespace Platform;

namespace PhoenixRenderer {

UIElement^ VK_CreateStack(view_node_t *node)
{
    auto sp = ref new StackPanel();

    ApplyCommonProps(sp, node);

    const prop_t *p;

    // Phoenix "axis" or layout direction: 0 = vertical (default), 1 = horizontal
    if ((p = view_node_get_prop(node, "axis")) && p->value.i == 1)
        sp->Orientation = Orientation::Horizontal;
    else
        sp->Orientation = Orientation::Vertical;

    // Gap between children: apply as margin on each child after the first.
    double gap = 0;
    if ((p = view_node_get_prop(node, "gap")))
        gap = p->value.f;
    if ((p = view_node_get_prop(node, "gapX")) && sp->Orientation == Orientation::Horizontal)
        gap = p->value.f;
    if ((p = view_node_get_prop(node, "gapY")) && sp->Orientation == Orientation::Vertical)
        gap = p->value.f;

    if ((p = view_node_get_prop(node, "background"))) {
        // StackPanel doesn't directly support Background in WP8.1,
        // so we wrap it. For day-1, skip this complexity — the parent
        // view usually provides the background.
    }

    if ((p = view_node_get_prop(node, "padding"))) {
        sp->Padding = ThicknessFromRect(&p->value.rect);
    }

    for (int i = 0; i < node->child_count; i++) {
        auto child_el = XamlBridge::Realize(node->children[i]);
        if (!child_el) continue;

        if (i > 0 && gap > 0) {
            auto fe = dynamic_cast<FrameworkElement^>(child_el);
            if (fe) {
                auto m = fe->Margin;
                if (sp->Orientation == Orientation::Vertical)
                    m.Top += gap;
                else
                    m.Left += gap;
                fe->Margin = m;
            }
        }

        sp->Children->Append(child_el);
    }

    return sp;
}

} // namespace PhoenixRenderer
