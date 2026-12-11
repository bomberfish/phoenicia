#include "pch.h"
#include "../xaml_bridge.h"

using namespace Windows::UI;
using namespace Windows::UI::Xaml;
using namespace Windows::UI::Xaml::Controls;
using namespace Windows::UI::Xaml::Media;
using namespace Platform;

namespace PhoenixRenderer {

UIElement^ VK_CreateSpinner(view_node_t *node)
{
    auto ring = ref new ProgressRing();

    ApplyCommonProps(ring, node);

    ring->IsActive = true;

    const prop_t *p;
    if ((p = view_node_get_prop(node, "color")))
        ring->Foreground = BrushFromARGB(p->value.color);

    if ((p = view_node_get_prop(node, "width")) && p->value.f > 0)
        ring->Width = p->value.f;
    else
        ring->Width = 24;

    if ((p = view_node_get_prop(node, "height")) && p->value.f > 0)
        ring->Height = p->value.f;
    else
        ring->Height = 24;

    return ring;
}

} // namespace PhoenixRenderer
