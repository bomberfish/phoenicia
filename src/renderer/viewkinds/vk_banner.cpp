#include "pch.h"
#include "../xaml_bridge.h"

using namespace Windows::UI;
using namespace Windows::UI::Xaml;
using namespace Windows::UI::Xaml::Controls;
using namespace Windows::UI::Xaml::Media;
using namespace Platform;

namespace PhoenixRenderer {

// The "banner" ViewKind is a toast-like notification at the top or bottom
// of the screen. We render it as a Border with content, positioned at the
// edge specified by the "edge" prop.

UIElement^ VK_CreateBanner(view_node_t *node)
{
    auto border = ref new Border();

    ApplyCommonProps(border, node);

    const prop_t *p;

    border->Background = BrushFromARGB(0xFF313338); // default Discord dark
    if ((p = view_node_get_prop(node, "background")))
        border->Background = BrushFromARGB(p->value.color);

    border->Padding = Thickness(12, 8, 12, 8);

    CornerRadius cr;
    cr.TopLeft = 8; cr.TopRight = 8;
    cr.BottomLeft = 8; cr.BottomRight = 8;
    border->CornerRadius = cr;

    // Edge positioning
    if ((p = view_node_get_prop(node, "edge"))) {
        if (strcmp(p->value.s, "bottom") == 0)
            border->VerticalAlignment = VerticalAlignment::Bottom;
        else
            border->VerticalAlignment = VerticalAlignment::Top;
    } else {
        border->VerticalAlignment = VerticalAlignment::Top;
    }

    border->HorizontalAlignment = HorizontalAlignment::Stretch;
    border->Margin = Thickness(8, 8, 8, 8);

    // Realize children
    if (node->child_count == 1) {
        border->Child = dynamic_cast<UIElement^>(XamlBridge::Realize(node->children[0]));
    } else if (node->child_count > 1) {
        auto sp = ref new StackPanel();
        for (int i = 0; i < node->child_count; i++) {
            auto child_el = XamlBridge::Realize(node->children[i]);
            if (child_el) sp->Children->Append(child_el);
        }
        border->Child = sp;
    }

    // Passthrough tap: if passthrough is true, don't intercept
    if (!((p = view_node_get_prop(node, "passthrough")) && p->value.b)) {
        auto key = ToPlatformString(node->key);
        border->Tapped += ref new Windows::UI::Xaml::Input::TappedEventHandler(
            [key](Object^ sender, Windows::UI::Xaml::Input::TappedRoutedEventArgs^ e) {
                XamlBridge::OnTapped(key, "press");
                e->Handled = true;
            });
    }

    return border;
}

} // namespace PhoenixRenderer
