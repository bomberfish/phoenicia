#pragma once
// C++/CX bridge between the C view_node tree and WP8.1 XAML elements.
// Each ViewKind factory takes a view_node and returns a UIElement^.
// The bridge owns the mapping from view_node* -> UIElement^ via a lookup table.

#include "view_node.h"
#include "viewkind_map.h"

#ifdef __cplusplus

namespace PhoenixRenderer {

ref class XamlBridge sealed {
internal:
    static void Init(Windows::UI::Xaml::Controls::Panel^ rootPanel);
    static void Shutdown();

    // Build or update XAML tree from a view_node tree.
    static Windows::UI::Xaml::UIElement^ Realize(view_node_t *node);

    // Remove all XAML children from root and destroy node tree.
    static void Clear();

    // Retrieve the XAML element for a node key.
    static Windows::UI::Xaml::UIElement^ FindElement(Platform::String^ key);

    // Dispatch a tap event back to the core.
    static void OnTapped(Platform::String^ key, Platform::String^ action);

    // Dispatch input text change back to the core.
    static void OnTextChanged(Platform::String^ key, Platform::String^ text);

private:
    static Windows::UI::Xaml::Controls::Panel^ s_root;
};

// Per-ViewKind factory: creates/updates a XAML element from a view_node.
Windows::UI::Xaml::UIElement^ VK_CreateView(view_node_t *node);
Windows::UI::Xaml::UIElement^ VK_CreateText(view_node_t *node);
Windows::UI::Xaml::UIElement^ VK_CreateStack(view_node_t *node);
Windows::UI::Xaml::UIElement^ VK_CreateImage(view_node_t *node);
Windows::UI::Xaml::UIElement^ VK_CreateList(view_node_t *node);
Windows::UI::Xaml::UIElement^ VK_CreateScroll(view_node_t *node, bool horizontal);
Windows::UI::Xaml::UIElement^ VK_CreateFlow(view_node_t *node);
Windows::UI::Xaml::UIElement^ VK_CreateNavigator(view_node_t *node);
Windows::UI::Xaml::UIElement^ VK_CreateInput(view_node_t *node);
Windows::UI::Xaml::UIElement^ VK_CreateSheet(view_node_t *node);
Windows::UI::Xaml::UIElement^ VK_CreateModal(view_node_t *node);
Windows::UI::Xaml::UIElement^ VK_CreateBanner(view_node_t *node);
Windows::UI::Xaml::UIElement^ VK_CreateSpinner(view_node_t *node);
Windows::UI::Xaml::UIElement^ VK_CreateStub(view_node_t *node);

// Helpers for applying common props to any FrameworkElement.
void ApplyCommonProps(Windows::UI::Xaml::FrameworkElement^ el, view_node_t *node);
Windows::UI::Xaml::Media::SolidColorBrush^ BrushFromARGB(unsigned int argb);
Windows::UI::Xaml::Thickness ThicknessFromRect(const rect_value_t *r);
Platform::String^ ToPlatformString(const char *s);

} // namespace PhoenixRenderer

#endif
