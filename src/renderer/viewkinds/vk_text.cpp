#include "pch.h"
#include "../xaml_bridge.h"

using namespace Windows::UI;
using namespace Windows::UI::Xaml;
using namespace Windows::UI::Xaml::Controls;
using namespace Windows::UI::Xaml::Media;
using namespace Platform;

namespace PhoenixRenderer {

UIElement^ VK_CreateText(view_node_t *node)
{
    auto tb = ref new TextBlock();

    ApplyCommonProps(tb, node);

    const prop_t *p;

    if ((p = view_node_get_prop(node, "text")))
        tb->Text = ToPlatformString(p->value.s);
    else if ((p = view_node_get_prop(node, "content")))
        tb->Text = ToPlatformString(p->value.s);

    if ((p = view_node_get_prop(node, "color")))
        tb->Foreground = BrushFromARGB(p->value.color);

    if ((p = view_node_get_prop(node, "fontSize")))
        tb->FontSize = p->value.f;

    if ((p = view_node_get_prop(node, "fontWeight"))) {
        Windows::UI::Text::FontWeight fw;
        fw.Weight = static_cast<unsigned short>(p->value.i);
        tb->FontWeight = fw;
    }

    if ((p = view_node_get_prop(node, "maxLines")) && p->value.i > 0) {
        tb->MaxLines = p->value.i;
        tb->TextTrimming = TextTrimming::CharacterEllipsis;
    }

    if ((p = view_node_get_prop(node, "lineHeight")) && p->value.f > 0)
        tb->LineHeight = p->value.f;

    if ((p = view_node_get_prop(node, "selectable")) && p->value.b)
        tb->IsTextSelectionEnabled = true;

    tb->TextWrapping = TextWrapping::Wrap;

    return tb;
}

} // namespace PhoenixRenderer
