#include "pch.h"
#include "xaml_bridge.h"
#include "props.h"
#include <collection.h>
#include <string>

using namespace Windows::UI;
using namespace Windows::UI::Xaml;
using namespace Windows::UI::Xaml::Controls;
using namespace Windows::UI::Xaml::Media;
using namespace Platform;

namespace PhoenixRenderer {

Panel^ XamlBridge::s_root = nullptr;

void XamlBridge::Init(Panel^ rootPanel)
{
    s_root = rootPanel;
}

void XamlBridge::Shutdown()
{
    if (s_root) {
        s_root->Children->Clear();
        s_root = nullptr;
    }
}

UIElement^ XamlBridge::Realize(view_node_t *node)
{
    if (!node) return nullptr;

    UIElement^ el = nullptr;

    switch (node->kind) {
    case PVK_VIEW:       el = VK_CreateView(node); break;
    case PVK_TEXT:        el = VK_CreateText(node); break;
    case PVK_STACK:       el = VK_CreateStack(node); break;
    case PVK_IMAGE:       el = VK_CreateImage(node); break;
    case PVK_LIST:        el = VK_CreateList(node); break;
    case PVK_SCROLL:      el = VK_CreateScroll(node, false); break;
    case PVK_HSCROLL:     el = VK_CreateScroll(node, true); break;
    case PVK_FLOW:        el = VK_CreateFlow(node); break;
    case PVK_NAVIGATOR:   el = VK_CreateNavigator(node); break;
    case PVK_INPUT:       el = VK_CreateInput(node); break;
    case PVK_SHEET:       el = VK_CreateSheet(node); break;
    case PVK_MODAL:       el = VK_CreateModal(node); break;
    case PVK_BANNER:      el = VK_CreateBanner(node); break;
    case PVK_SPINNER:     el = VK_CreateSpinner(node); break;
    default:             el = VK_CreateStub(node); break;
    }

    node->xaml_element = reinterpret_cast<void*>(el);
    node->dirty = 0;
    return el;
}

void XamlBridge::Clear()
{
    if (s_root)
        s_root->Children->Clear();
}

UIElement^ XamlBridge::FindElement(String^ key)
{
    // Linear search through root children — sufficient for day-1.
    // A proper implementation would maintain a hash map.
    if (!s_root) return nullptr;
    for (unsigned int i = 0; i < s_root->Children->Size; i++) {
        auto el = s_root->Children->GetAt(i);
        auto fe = dynamic_cast<FrameworkElement^>(el);
        if (fe && fe->Tag != nullptr) {
            auto tag = dynamic_cast<String^>(fe->Tag);
            if (tag && tag == key) return el;
        }
    }
    return nullptr;
}

void XamlBridge::OnTapped(String^ key, String^ action)
{
    // TODO: dispatch back to Phoenix core via bridge
}

void XamlBridge::OnTextChanged(String^ key, String^ text)
{
    // TODO: dispatch back to Phoenix core via bridge
}

// ----- Helpers -----

String^ ToPlatformString(const char *s)
{
    if (!s) return ref new String();
    size_t len = strlen(s);
    std::wstring ws(len, L'\0');
    for (size_t i = 0; i < len; i++)
        ws[i] = static_cast<wchar_t>(static_cast<unsigned char>(s[i]));
    return ref new String(ws.c_str());
}

SolidColorBrush^ BrushFromARGB(unsigned int argb)
{
    byte a = (argb >> 24) & 0xFF;
    byte r = (argb >> 16) & 0xFF;
    byte g = (argb >> 8)  & 0xFF;
    byte b = (argb)       & 0xFF;
    Color c;
    c.A = a; c.R = r; c.G = g; c.B = b;
    return ref new SolidColorBrush(c);
}

Thickness ThicknessFromRect(const rect_value_t *r)
{
    Thickness t;
    t.Left = r->left;
    t.Top = r->top;
    t.Right = r->right;
    t.Bottom = r->bottom;
    return t;
}

void ApplyCommonProps(FrameworkElement^ el, view_node_t *node)
{
    const prop_t *p;

    if ((p = view_node_get_prop(node, "hidden")) && p->value.b)
        el->Visibility = Visibility::Collapsed;
    else
        el->Visibility = Visibility::Visible;

    if ((p = view_node_get_prop(node, "opacity")))
        el->Opacity = p->value.f;

    if ((p = view_node_get_prop(node, "width")) && p->value.f > 0)
        el->Width = p->value.f;
    if ((p = view_node_get_prop(node, "height")) && p->value.f > 0)
        el->Height = p->value.f;
    if ((p = view_node_get_prop(node, "minWidth")))
        el->MinWidth = p->value.f;
    if ((p = view_node_get_prop(node, "maxWidth")))
        el->MaxWidth = p->value.f;
    if ((p = view_node_get_prop(node, "minHeight")))
        el->MinHeight = p->value.f;
    if ((p = view_node_get_prop(node, "maxHeight")))
        el->MaxHeight = p->value.f;

    if ((p = view_node_get_prop(node, "margin")))
        el->Margin = ThicknessFromRect(&p->value.rect);

    // Store the key as Tag for lookup
    if (node->key[0])
        el->Tag = ToPlatformString(node->key);
}

} // namespace PhoenixRenderer
