#include "pch.h"
#include "../xaml_bridge.h"

using namespace Windows::UI;
using namespace Windows::UI::Xaml;
using namespace Windows::UI::Xaml::Controls;
using namespace Platform;

namespace PhoenixRenderer {

// The "list" ViewKind is the message list / channel list — a virtualized
// scrolling container. On WP8.1 we use ItemsControl inside a ScrollViewer
// for day-1. A production version would use a proper VirtualizingStackPanel
// with data binding for performance.

UIElement^ VK_CreateList(view_node_t *node)
{
    auto sv = ref new ScrollViewer();
    auto sp = ref new StackPanel();

    ApplyCommonProps(sv, node);

    sv->VerticalScrollBarVisibility = ScrollBarVisibility::Auto;
    sv->HorizontalScrollBarVisibility = ScrollBarVisibility::Disabled;

    const prop_t *p;

    if ((p = view_node_get_prop(node, "padding")))
        sp->Padding = ThicknessFromRect(&p->value.rect);

    // Realize all children as list items
    for (int i = 0; i < node->child_count; i++) {
        auto child_el = XamlBridge::Realize(node->children[i]);
        if (child_el) sp->Children->Append(child_el);
    }

    sv->Content = sp;

    // Auto-scroll to bottom for message lists
    if ((p = view_node_get_prop(node, "first"))) {
        // "first" prop hints the scroll position
        // For now, scroll to bottom after layout
        sv->Loaded += ref new RoutedEventHandler(
            [](Object^ sender, RoutedEventArgs^ e) {
                auto s = dynamic_cast<ScrollViewer^>(sender);
                if (s) s->ChangeView(nullptr, s->ScrollableHeight, nullptr);
            });
    }

    return sv;
}

} // namespace PhoenixRenderer
