#include "pch.h"
#include "../xaml_bridge.h"

using namespace Windows::UI;
using namespace Windows::UI::Xaml;
using namespace Windows::UI::Xaml::Controls;
using namespace Windows::UI::Xaml::Media;
using namespace Windows::UI::Xaml::Media::Imaging;
using namespace Platform;

namespace PhoenixRenderer {

UIElement^ VK_CreateImage(view_node_t *node)
{
    auto img = ref new Image();

    ApplyCommonProps(img, node);

    const prop_t *p;

    // Source URL — the core provides image URLs via the "source" or "uri" prop
    if ((p = view_node_get_prop(node, "source"))) {
        auto uri = ref new Windows::Foundation::Uri(ToPlatformString(p->value.s));
        auto bmp = ref new BitmapImage(uri);
        img->Source = bmp;
    } else if ((p = view_node_get_prop(node, "uri"))) {
        auto uri = ref new Windows::Foundation::Uri(ToPlatformString(p->value.s));
        auto bmp = ref new BitmapImage(uri);
        img->Source = bmp;
    }

    // Scale / stretch mode
    img->Stretch = Stretch::UniformToFill;
    if ((p = view_node_get_prop(node, "scale"))) {
        if (p->value.f <= 0.0)
            img->Stretch = Stretch::None;
    }

    return img;
}

} // namespace PhoenixRenderer
