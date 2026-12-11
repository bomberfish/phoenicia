#include "pch.h"
#include "../xaml_bridge.h"

using namespace Windows::UI;
using namespace Windows::UI::Xaml;
using namespace Windows::UI::Xaml::Controls;
using namespace Platform;

namespace PhoenixRenderer {

// Stub for unimplemented ViewKinds — renders as an empty, collapsed element.
// Day-1 stubs: swipeFill, canvas, popover, systemOverlay, player, lottie,
// rive, video, webframe, zoom, ring, datePicker, markup, slider, vector_anim.

UIElement^ VK_CreateStub(view_node_t *node)
{
    auto border = ref new Border();
    border->Visibility = Visibility::Collapsed;

    if (node->key[0])
        border->Tag = ToPlatformString(node->key);

    return border;
}

} // namespace PhoenixRenderer
