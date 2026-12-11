#include "pch.h"
#include "../xaml_bridge.h"

using namespace Windows::UI;
using namespace Windows::UI::Xaml;
using namespace Windows::UI::Xaml::Controls;
using namespace Windows::UI::Xaml::Controls::Primitives;
using namespace Windows::UI::Xaml::Media;
using namespace Platform;

namespace PhoenixRenderer {

// The "sheet" ViewKind is a bottom sheet overlay. WP8.1 doesn't have a
// native BottomSheet, so we simulate it with a Popup anchored to the bottom.

UIElement^ VK_CreateSheet(view_node_t *node)
{
    auto grid = ref new Grid();
    auto overlay = ref new Border();
    auto content = ref new Border();

    ApplyCommonProps(grid, node);

    const prop_t *p;

    // Scrim overlay behind the sheet
    if ((p = view_node_get_prop(node, "scrimColor")))
        overlay->Background = BrushFromARGB(p->value.color);
    else
        overlay->Background = BrushFromARGB(0x80000000); // default semi-transparent black

    if ((p = view_node_get_prop(node, "scrimOpacity")))
        overlay->Opacity = p->value.f;

    overlay->SetValue(Grid::RowProperty, 0);
    overlay->SetValue(Grid::RowSpanProperty, 2);

    // Sheet content
    if ((p = view_node_get_prop(node, "background")))
        content->Background = BrushFromARGB(p->value.color);
    else
        content->Background = BrushFromARGB(0xFF2B2D31); // Discord dark

    double radius = 0;
    if ((p = view_node_get_prop(node, "radius")))
        radius = p->value.f;
    if (radius > 0) {
        CornerRadius cr;
        cr.TopLeft = radius; cr.TopRight = radius;
        cr.BottomLeft = 0; cr.BottomRight = 0;
        content->CornerRadius = cr;
    }

    if ((p = view_node_get_prop(node, "sheetMaxHeight")) && p->value.f > 0)
        content->MaxHeight = p->value.f;

    // Layout: overlay fills everything, content anchored at bottom
    auto row0 = ref new RowDefinition();
    row0->Height = GridLength(1, GridUnitType::Star);
    auto row1 = ref new RowDefinition();
    row1->Height = GridLength::Auto;
    grid->RowDefinitions->Append(row0);
    grid->RowDefinitions->Append(row1);

    content->SetValue(Grid::RowProperty, 1);

    // Realize children into the content area
    if (node->child_count == 1) {
        content->Child = dynamic_cast<UIElement^>(XamlBridge::Realize(node->children[0]));
    } else if (node->child_count > 1) {
        auto sp = ref new StackPanel();
        for (int i = 0; i < node->child_count; i++) {
            auto child_el = XamlBridge::Realize(node->children[i]);
            if (child_el) sp->Children->Append(child_el);
        }
        content->Child = sp;
    }

    grid->Children->Append(overlay);
    grid->Children->Append(content);

    // Dismiss on scrim tap
    if (!((p = view_node_get_prop(node, "dismissible")) && !p->value.b)) {
        auto key = ToPlatformString(node->key);
        overlay->Tapped += ref new Windows::UI::Xaml::Input::TappedEventHandler(
            [key](Object^ sender, Windows::UI::Xaml::Input::TappedRoutedEventArgs^ e) {
                XamlBridge::OnTapped(key, "dismiss");
                e->Handled = true;
            });
    }

    return grid;
}

} // namespace PhoenixRenderer
