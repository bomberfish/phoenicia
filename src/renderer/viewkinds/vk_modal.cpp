#include "pch.h"
#include "../xaml_bridge.h"

using namespace Windows::UI;
using namespace Windows::UI::Xaml;
using namespace Windows::UI::Xaml::Controls;
using namespace Windows::UI::Xaml::Media;
using namespace Platform;

namespace PhoenixRenderer {

// The "modal" ViewKind is a centered overlay dialog with optional scrim.
// We render it as a Grid overlay with centered content.

UIElement^ VK_CreateModal(view_node_t *node)
{
    auto grid = ref new Grid();
    auto scrim = ref new Border();
    auto content_wrapper = ref new Border();

    ApplyCommonProps(grid, node);

    const prop_t *p;

    // Scrim
    bool show_scrim = true;
    if ((p = view_node_get_prop(node, "scrim")) && !p->value.b)
        show_scrim = false;

    if (show_scrim) {
        if ((p = view_node_get_prop(node, "scrimColor")))
            scrim->Background = BrushFromARGB(p->value.color);
        else
            scrim->Background = BrushFromARGB(0x80000000);

        if ((p = view_node_get_prop(node, "scrimOpacity")))
            scrim->Opacity = p->value.f;
    }

    // Content centered
    content_wrapper->HorizontalAlignment = HorizontalAlignment::Center;
    content_wrapper->VerticalAlignment = VerticalAlignment::Center;

    if ((p = view_node_get_prop(node, "background")))
        content_wrapper->Background = BrushFromARGB(p->value.color);
    else
        content_wrapper->Background = BrushFromARGB(0xFF313338);

    // Corner radius
    double radius = 0;
    if ((p = view_node_get_prop(node, "radius")))
        radius = p->value.f;
    if (radius > 0) {
        CornerRadius cr;
        cr.TopLeft = radius; cr.TopRight = radius;
        cr.BottomLeft = radius; cr.BottomRight = radius;
        content_wrapper->CornerRadius = cr;
    }

    content_wrapper->Padding = Thickness(16, 16, 16, 16);

    // Realize children
    if (node->child_count == 1) {
        content_wrapper->Child = dynamic_cast<UIElement^>(XamlBridge::Realize(node->children[0]));
    } else if (node->child_count > 1) {
        auto sp = ref new StackPanel();
        for (int i = 0; i < node->child_count; i++) {
            auto child_el = XamlBridge::Realize(node->children[i]);
            if (child_el) sp->Children->Append(child_el);
        }
        content_wrapper->Child = sp;
    }

    grid->Children->Append(scrim);
    grid->Children->Append(content_wrapper);

    // Dismiss on scrim tap
    if (!((p = view_node_get_prop(node, "dismissible")) && !p->value.b)) {
        auto key = ToPlatformString(node->key);
        scrim->Tapped += ref new Windows::UI::Xaml::Input::TappedEventHandler(
            [key](Object^ sender, Windows::UI::Xaml::Input::TappedRoutedEventArgs^ e) {
                XamlBridge::OnTapped(key, "dismiss");
                e->Handled = true;
            });
    }

    return grid;
}

} // namespace PhoenixRenderer
