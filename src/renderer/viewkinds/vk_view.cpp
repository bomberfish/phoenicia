#include "pch.h"
#include "../xaml_bridge.h"

using namespace Windows::UI;
using namespace Windows::UI::Xaml;
using namespace Windows::UI::Xaml::Controls;
using namespace Windows::UI::Xaml::Media;
using namespace Windows::UI::Xaml::Input;
using namespace Platform;

namespace PhoenixRenderer {

UIElement^ VK_CreateView(view_node_t *node)
{
    auto border = ref new Border();
    auto grid = ref new Grid();

    ApplyCommonProps(border, node);

    const prop_t *p;

    if ((p = view_node_get_prop(node, "background")))
        border->Background = BrushFromARGB(p->value.color);

    if ((p = view_node_get_prop(node, "padding")))
        border->Padding = ThicknessFromRect(&p->value.rect);

    if ((p = view_node_get_prop(node, "borderColor")))
        border->BorderBrush = BrushFromARGB(p->value.color);

    if ((p = view_node_get_prop(node, "borderWidth"))) {
        double bw = p->value.f;
        border->BorderThickness = Thickness(bw, bw, bw, bw);
    }

    // Corner radius — WP8.1 Border supports CornerRadius
    double r_tl = 0, r_tr = 0, r_bl = 0, r_br = 0;
    if ((p = view_node_get_prop(node, "radius")))
        r_tl = r_tr = r_bl = r_br = p->value.f;
    if ((p = view_node_get_prop(node, "radiusTopLeft")))     r_tl = p->value.f;
    if ((p = view_node_get_prop(node, "radiusTopRight")))    r_tr = p->value.f;
    if ((p = view_node_get_prop(node, "radiusBottomLeft")))  r_bl = p->value.f;
    if ((p = view_node_get_prop(node, "radiusBottomRight"))) r_br = p->value.f;
    if (r_tl > 0 || r_tr > 0 || r_bl > 0 || r_br > 0) {
        CornerRadius cr;
        cr.TopLeft = r_tl; cr.TopRight = r_tr;
        cr.BottomLeft = r_bl; cr.BottomRight = r_br;
        border->CornerRadius = cr;
    }

    if ((p = view_node_get_prop(node, "clip")) && p->value.b) {
        // WP8.1 doesn't have direct Clip-to-bounds on Border,
        // but CornerRadius effectively clips. For rectangular clips
        // we can use a RectangleGeometry on the grid.
    }

    // Realize children into the grid
    for (int i = 0; i < node->child_count; i++) {
        auto child_el = XamlBridge::Realize(node->children[i]);
        if (child_el) grid->Children->Append(child_el);
    }

    border->Child = grid;

    // Tap handler: look for "on" prop containing "press"
    // The core uses accessibilityId or the key to route taps back
    if (node->key[0]) {
        auto key = ToPlatformString(node->key);
        border->Tapped += ref new TappedEventHandler(
            [key](Object^ sender, TappedRoutedEventArgs^ e) {
                XamlBridge::OnTapped(key, "press");
                e->Handled = true;
            });
    }

    return border;
}

} // namespace PhoenixRenderer
