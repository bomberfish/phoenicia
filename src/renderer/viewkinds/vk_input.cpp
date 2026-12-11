#include "pch.h"
#include "../xaml_bridge.h"

using namespace Windows::UI;
using namespace Windows::UI::Xaml;
using namespace Windows::UI::Xaml::Controls;
using namespace Windows::UI::Xaml::Media;
using namespace Platform;

namespace PhoenixRenderer {

UIElement^ VK_CreateInput(view_node_t *node)
{
    const prop_t *p;

    // Secure input → PasswordBox, otherwise TextBox
    bool secure = false;
    if ((p = view_node_get_prop(node, "secure")) && p->value.b)
        secure = true;

    if (secure) {
        auto pb = ref new PasswordBox();
        ApplyCommonProps(pb, node);

        if ((p = view_node_get_prop(node, "placeholder")))
            pb->PlaceholderText = ToPlatformString(p->value.s);

        if ((p = view_node_get_prop(node, "disabled")) && p->value.b)
            pb->IsEnabled = false;

        if (node->key[0]) {
            auto key = ToPlatformString(node->key);
            pb->PasswordChanged += ref new RoutedEventHandler(
                [key](Object^ sender, RoutedEventArgs^ e) {
                    auto box = dynamic_cast<PasswordBox^>(sender);
                    if (box)
                        XamlBridge::OnTextChanged(key, box->Password);
                });
        }

        return pb;
    }

    auto tb = ref new TextBox();
    ApplyCommonProps(tb, node);

    if ((p = view_node_get_prop(node, "placeholder")))
        tb->PlaceholderText = ToPlatformString(p->value.s);

    if ((p = view_node_get_prop(node, "multiline")) && p->value.b) {
        tb->AcceptsReturn = true;
        tb->TextWrapping = TextWrapping::Wrap;
    }

    if ((p = view_node_get_prop(node, "disabled")) && p->value.b)
        tb->IsEnabled = false;

    if ((p = view_node_get_prop(node, "color")))
        tb->Foreground = BrushFromARGB(p->value.color);

    if ((p = view_node_get_prop(node, "fontSize")))
        tb->FontSize = p->value.f;

    if ((p = view_node_get_prop(node, "background")))
        tb->Background = BrushFromARGB(p->value.color);

    if ((p = view_node_get_prop(node, "text")))
        tb->Text = ToPlatformString(p->value.s);

    if (node->key[0]) {
        auto key = ToPlatformString(node->key);
        tb->TextChanged += ref new TextChangedEventHandler(
            [key](Object^ sender, TextChangedEventArgs^ e) {
                auto box = dynamic_cast<TextBox^>(sender);
                if (box)
                    XamlBridge::OnTextChanged(key, box->Text);
            });
    }

    return tb;
}

} // namespace PhoenixRenderer
