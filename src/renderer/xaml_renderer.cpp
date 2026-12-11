/*
 * xaml_renderer.cpp — WP8.1 XAML renderer for the binary-ops view tree.
 *
 * Walks the ViewNode tree and creates/updates WP8.1 XAML controls.
 * Uses u16 prop keys from view_tree.h instead of string property names.
 *
 * This file only compiles on WP8.1 (C++/CX). On dev builds, the
 * stub at the bottom provides no-op implementations.
 */

#include "pch.h"

#ifdef _WIN32
#include "xaml_renderer.h"
#include "view_tree.h"
#include "wire.h"
#include "host_input_events.h"
#include "viewkind_map.h"

#include <collection.h>
#include <string>
#include <map>

using namespace Windows::UI;
using namespace Windows::UI::Xaml;
using namespace Windows::UI::Xaml::Controls;
using namespace Windows::UI::Xaml::Media;
using namespace Windows::UI::Xaml::Input;
using namespace Platform;

/* ---- Internal state ---- */

static Panel^ s_root_panel = nullptr;
static std::map<int32_t, UIElement^> s_elements;

/* ---- Helpers ---- */

static String^ to_pstr(const char *s)
{
    if (!s || !*s) return ref new String();
    int len = (int)strlen(s);
    int wlen = MultiByteToWideChar(CP_UTF8, 0, s, len, NULL, 0);
    if (wlen <= 0) return ref new String();
    std::wstring ws(wlen, L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s, len, &ws[0], wlen);
    return ref new String(ws.c_str());
}

static std::string to_utf8(String^ ps)
{
    if (!ps || ps->Length() == 0) return std::string();
    int len = WideCharToMultiByte(CP_UTF8, 0, ps->Data(), (int)ps->Length(), NULL, 0, NULL, NULL);
    std::string out(len, '\0');
    WideCharToMultiByte(CP_UTF8, 0, ps->Data(), (int)ps->Length(), &out[0], len, NULL, NULL);
    return out;
}

static SolidColorBrush^ brush_argb(uint32_t argb)
{
    Color c;
    c.A = (argb >> 24) & 0xFF;
    c.R = (argb >> 16) & 0xFF;
    c.G = (argb >> 8) & 0xFF;
    c.B = argb & 0xFF;
    return ref new SolidColorBrush(c);
}

static uint32_t parse_hex_color(const char *s, int len)
{
    if (!s || len < 1) return 0xFFFFFFFF;
    if (s[0] == '#') { s++; len--; }
    unsigned r = 0xFF, g = 0xFF, b = 0xFF, a = 0xFF;
    if (len == 6 || len == 8) {
        unsigned v = 0;
        for (int i = 0; i < len; i++) {
            unsigned d = 0;
            char ch = s[i];
            if (ch >= '0' && ch <= '9') d = ch - '0';
            else if (ch >= 'a' && ch <= 'f') d = 10 + ch - 'a';
            else if (ch >= 'A' && ch <= 'F') d = 10 + ch - 'A';
            v = (v << 4) | d;
        }
        if (len == 8) { a = (v >> 24) & 0xFF; r = (v >> 16) & 0xFF; g = (v >> 8) & 0xFF; b = v & 0xFF; }
        else { r = (v >> 16) & 0xFF; g = (v >> 8) & 0xFF; b = v & 0xFF; }
    }
    return (a << 24) | (r << 16) | (g << 8) | b;
}

static SolidColorBrush^ color_from_prop(const VtProp *p)
{
    if (p->tag == WV_I32) return brush_argb((uint32_t)p->v.i32);
    if (p->tag == WV_I64) return brush_argb((uint32_t)p->v.i64);   /* what the real guest sends */
    if (p->tag == WV_STR && p->v.str.data)
        return brush_argb(parse_hex_color(p->v.str.data, p->v.str.len));
    return nullptr;
}

/* Apply a text prop (key 499) to a TextBlock if present. */
static void apply_text_prop(TextBlock^ tb, const ViewNode *node)
{
    const char *text = view_tree_node_str(node, PROP_TEXT);
    if (text)
        tb->Text = to_pstr(text);
}

static void apply_color_prop(Control^ ctl, const ViewNode *node)
{
    for (int32_t i = 0; i < node->prop_count; i++) {
        if (node->props[i].key == PROP_COLOR) {
            auto b = color_from_prop(&node->props[i]);
            if (b) { ctl->Foreground = b; return; }
        }
    }
}

static void apply_color_prop_tb(TextBlock^ tb, const ViewNode *node)
{
    for (int32_t i = 0; i < node->prop_count; i++) {
        if (node->props[i].key == PROP_COLOR) {
            auto b = color_from_prop(&node->props[i]);
            if (b) { tb->Foreground = b; return; }
        }
    }
}

static void apply_bg_prop(Panel^ panel, const ViewNode *node)
{
    for (int32_t i = 0; i < node->prop_count; i++) {
        if (node->props[i].key == PROP_BACKGROUND) {
            auto b = color_from_prop(&node->props[i]);
            if (b) { panel->Background = b; return; }
        }
    }
}

static void apply_bg_border(Border^ border, const ViewNode *node)
{
    for (int32_t i = 0; i < node->prop_count; i++) {
        if (node->props[i].key == PROP_BACKGROUND) {
            auto b = color_from_prop(&node->props[i]);
            if (b) { border->Background = b; return; }
        }
    }
}

/* Apply font size prop (key 207). */
static void apply_font_size_tb(TextBlock^ tb, const ViewNode *node)
{
    for (int32_t i = 0; i < node->prop_count; i++) {
        if (node->props[i].key == PROP_FONT_SIZE) {
            if (node->props[i].tag == WV_F64) /* f64 */
                tb->FontSize = node->props[i].v.f64;
            else if (node->props[i].tag == WV_I32) /* i32 */
                tb->FontSize = (double)node->props[i].v.i32;
            return;
        }
    }
}

/* Prop keys the real guest uses that view_tree.h has no name for yet
   (indices into guest_prop_names.inc). */
#define RK_ALIGN          63
#define RK_DIRECTION      147
#define RK_GRAVITY        227
#define RK_JUSTIFY        260
#define RK_MAX_WIDTH      296
#define RK_MIN_HEIGHT     299
#define RK_RADIUS         388
#define RK_TEXT_ALIGN     500
#define RK_TEXT_TRANSFORM 508

static bool prop_number(const ViewNode *node, uint16_t key, double *out)
{
    for (int32_t i = 0; i < node->prop_count; i++) {
        const VtProp *p = &node->props[i];
        if (p->key != key) continue;
        if (p->tag == WV_F64) { *out = p->v.f64; return true; }
        if (p->tag == WV_I32) { *out = (double)p->v.i32; return true; }
        if (p->tag == WV_I64) { *out = (double)p->v.i64; return true; }
        return false;
    }
    return false;
}

static bool prop_is(const ViewNode *node, uint16_t key, const char *value)
{
    const char *s = view_tree_node_str(node, key);
    return s && strcmp(s, value) == 0;
}

/* ---- ViewKind → XAML element factories ---- */

static UIElement^ realize_node(const ViewNode *node);

static double get_gap(const ViewNode *node)
{
    for (int32_t i = 0; i < node->prop_count; i++) {
        if (node->props[i].key == PROP_GAP) {
            if (node->props[i].tag == WV_F64) return node->props[i].v.f64;
            if (node->props[i].tag == WV_I32) return (double)node->props[i].v.i32;
        }
    }
    return 0;
}

static void realize_children_into(Panel^ panel, const ViewNode *node)
{
    for (int32_t i = 0; i < node->nchildren; i++) {
        const ViewNode *child = view_tree_get(node->children[i]);
        if (!child) continue;
        UIElement^ child_el = realize_node(child);
        if (child_el)
            panel->Children->Append(child_el);
    }
}

static void realize_children_gap(StackPanel^ sp, const ViewNode *node, double gap)
{
    bool is_horiz = (sp->Orientation == Orientation::Horizontal);
    int added = 0;
    for (int32_t i = 0; i < node->nchildren; i++) {
        const ViewNode *child = view_tree_get(node->children[i]);
        if (!child) continue;
        UIElement^ child_el = realize_node(child);
        if (!child_el) continue;
        if (gap > 0 && added > 0) {
            auto fe = dynamic_cast<FrameworkElement^>(child_el);
            if (fe) {
                Thickness m = fe->Margin;
                if (is_horiz) m.Left += gap;
                else m.Top += gap;
                fe->Margin = m;
            }
        }
        sp->Children->Append(child_el);
        added++;
    }
}

static UIElement^ make_text(const ViewNode *node)
{
    auto tb = ref new TextBlock();
    apply_text_prop(tb, node);
    apply_color_prop_tb(tb, node);
    apply_font_size_tb(tb, node);
    tb->TextWrapping = TextWrapping::Wrap;
    if (prop_is(node, RK_TEXT_ALIGN, "center")) {
        tb->TextAlignment = TextAlignment::Center;
        tb->HorizontalAlignment = HorizontalAlignment::Center;
    }
    if (prop_is(node, RK_TEXT_TRANSFORM, "uppercase")) {
        std::wstring up(tb->Text->Data());
        for (size_t ci = 0; ci < up.size(); ci++) up[ci] = towupper(up[ci]);
        tb->Text = ref new String(up.c_str());
    }
    {
        double v;
        if (prop_number(node, PROP_FONT_SIZE, &v) && v > 0) tb->FontSize = v;
        if (prop_number(node, RK_MAX_WIDTH, &v) && v > 0) tb->MaxWidth = v;
        if (prop_number(node, PROP_MAX_LINES, &v) && v > 0) tb->MaxLines = (int)v;
        if (prop_number(node, PROP_FONT_WEIGHT, &v)) {
            if (v >= 700) tb->FontWeight = Windows::UI::Text::FontWeights::Bold;
            else if (v >= 500) tb->FontWeight = Windows::UI::Text::FontWeights::SemiBold;
        }
    }

    for (int32_t i = 0; i < node->prop_count; i++) {
        if (node->props[i].key == PROP_MAX_LINES && node->props[i].tag == WV_I32) {
            tb->MaxLines = node->props[i].v.i32;
        } else if (node->props[i].key == PROP_FONT_WEIGHT && node->props[i].tag == WV_I32) {
            int32_t w = node->props[i].v.i32;
            if (w >= 700)
                tb->FontWeight = Windows::UI::Text::FontWeights::Bold;
            else if (w >= 500)
                tb->FontWeight = Windows::UI::Text::FontWeights::SemiBold;
        } else if (node->props[i].key == PROP_OPACITY) {
            double op = (node->props[i].tag == WV_F64) ? node->props[i].v.f64
                      : (node->props[i].tag == WV_I32) ? (double)node->props[i].v.i32
                      : 1.0;
            tb->Opacity = op;
        }
    }

    return tb;
}

/* ---- Text inputs ----
 * The tree is rebuilt from scratch on every render, but an input control
 * must survive that: recreating a TextBox drops the focus, closes the
 * on-screen keyboard and loses the caret.  So input controls are kept per
 * node id and moved into the new tree.  s_setting_text suppresses the
 * change handlers while the host itself writes into a control. */
static std::map<int32_t, Control^> s_inputs;
static bool s_setting_text = false;

extern "C" void host_log(const char *msg);

/* Each input control lives in a wrapper Border made for the current tree.
   The wrapper of the previous tree is remembered so the control can be
   taken out of it explicitly: once a tree is no longer on screen XAML
   does not report parents any more, so looking the old parent up fails
   (and adding the control elsewhere then throws). */
static std::map<int32_t, Border^> s_input_wrappers;

static UIElement^ wrap_input(int32_t nid, Control^ ctl)
{
    auto old = s_input_wrappers.find(nid);
    if (old != s_input_wrappers.end())
        old->second->Child = nullptr;
    auto wrapper = ref new Border();
    wrapper->Child = ctl;
    s_input_wrappers[nid] = wrapper;
    return wrapper;
}

/* The text the guest wants shown, if it insists on one (forceValue newer
   than the user's last edit), else NULL. */
static const char *forced_text(const ViewNode *node)
{
    const ForceValue *fv = view_tree_node_force_value(node);
    if (fv && fv->text && fv->event_count >= (int64_t)host_input_get_event_count(node->id))
        return fv->text;
    return NULL;
}

static void sync_input(Control^ ctl, const ViewNode *node, bool fresh)
{
    const char *want = forced_text(node);
    if (!want && fresh) want = view_tree_node_str(node, PROP_VALUE);
    if (!want) return;
    String^ w = to_pstr(want);
    s_setting_text = true;
    auto pb = dynamic_cast<PasswordBox^>(ctl);
    auto tb = dynamic_cast<TextBox^>(ctl);
    if (pb && String::CompareOrdinal(pb->Password, w) != 0) pb->Password = w;
    if (tb && String::CompareOrdinal(tb->Text, w) != 0) {
        tb->Text = w;
        tb->SelectionStart = w->Length();
    }
    s_setting_text = false;
}

static UIElement^ make_input(const ViewNode *node)
{
    bool secure = view_tree_node_bool(node, PROP_SECURE);
    const char *placeholder = view_tree_node_str(node, PROP_PLACEHOLDER);
    int32_t nid = node->id;

    auto found = s_inputs.find(nid);
    if (found != s_inputs.end()) {
        Control^ old = found->second;
        bool was_secure = dynamic_cast<PasswordBox^>(old) != nullptr;
        if (was_secure == secure) {
            sync_input(old, node, false);
            return wrap_input(nid, old);
        }
        s_inputs.erase(found);
    }

    Control^ ctl;
    if (secure) {
        auto pb = ref new PasswordBox();
        if (placeholder) pb->PlaceholderText = to_pstr(placeholder);
        pb->PasswordChanged += ref new RoutedEventHandler(
            [nid](Object^ sender, RoutedEventArgs^) {
                auto box = dynamic_cast<PasswordBox^>(sender);
                if (box && !s_setting_text) {
                    std::string u = to_utf8(box->Password);
                    host_input_text_change(nid, u.c_str(), u.size());
                }
            });
        pb->KeyDown += ref new KeyEventHandler(
            [nid](Object^, Windows::UI::Xaml::Input::KeyRoutedEventArgs^ e) {
                if (e->Key == Windows::System::VirtualKey::Enter) {
                    host_input_submit(nid);
                    e->Handled = true;
                }
            });
        ctl = pb;
    } else {
        auto tb = ref new TextBox();
        if (placeholder) tb->PlaceholderText = to_pstr(placeholder);
        /* e-mail style keyboard, no autocorrect on credentials */
        auto scope = ref new InputScope();
        auto name = ref new InputScopeName();
        name->NameValue = InputScopeNameValue::EmailSmtpAddress;
        scope->Names->Append(name);
        tb->InputScope = scope;
        tb->IsSpellCheckEnabled = false;
        tb->IsTextPredictionEnabled = false;
        tb->TextChanged += ref new TextChangedEventHandler(
            [nid](Object^ sender, TextChangedEventArgs^) {
                auto box = dynamic_cast<TextBox^>(sender);
                if (box && !s_setting_text) {
                    std::string u = to_utf8(box->Text);
                    host_input_text_change(nid, u.c_str(), u.size());
                }
            });
        tb->KeyDown += ref new KeyEventHandler(
            [nid](Object^, Windows::UI::Xaml::Input::KeyRoutedEventArgs^ e) {
                if (e->Key == Windows::System::VirtualKey::Enter) {
                    host_input_submit(nid);
                    e->Handled = true;
                }
            });
        ctl = tb;
    }
    ctl->HorizontalAlignment = HorizontalAlignment::Stretch;
    ctl->MinWidth = 280;
    s_inputs[nid] = ctl;
    sync_input(ctl, node, true);
    return wrap_input(nid, ctl);
}

static Thickness get_thickness(const ViewNode *node, uint16_t prop_key)
{
    for (int32_t i = 0; i < node->prop_count; i++) {
        if (node->props[i].key == prop_key) {
            if (node->props[i].tag == WV_RECT) {
                const float *r = node->props[i].v.rect;
                /* left, top, right, bottom (checked against the welcome
                   screen: padding 16,80,16,24; margins 0,0,0,8) */
                return Thickness((double)r[0], (double)r[1],
                                 (double)r[2], (double)r[3]);
            }
            double p = 0;
            if (node->props[i].tag == WV_F64) p = node->props[i].v.f64;
            else if (node->props[i].tag == WV_I32) p = (double)node->props[i].v.i32;
            if (p > 0) return Thickness(p);
        }
    }
    return Thickness(0);
}

static Thickness get_padding(const ViewNode *node)
{
    return get_thickness(node, PROP_PADDING);
}

static Thickness get_margin(const ViewNode *node)
{
    return get_thickness(node, PROP_MARGIN);
}

static void apply_layout_props(FrameworkElement^ el, const ViewNode *node)
{
    for (int32_t i = 0; i < node->prop_count; i++) {
        double dval = 0;
        if (node->props[i].tag == WV_F64) dval = node->props[i].v.f64;
        else if (node->props[i].tag == WV_I32) dval = (double)node->props[i].v.i32;

        switch (node->props[i].key) {
        case PROP_WIDTH:
            if (dval > 0) el->Width = dval;
            break;
        case PROP_HEIGHT:
            if (dval > 0) el->Height = dval;
            break;
        case PROP_OPACITY:
            el->Opacity = dval;
            break;
        }
    }
    Thickness m = get_margin(node);
    if (m.Left != 0 || m.Top != 0 || m.Right != 0 || m.Bottom != 0)
        el->Margin = m;
}

/* Lay the children of a row/column container out.
 * Without flexible children a StackPanel does it.  With them (flex > 0:
 * spacers, "take the rest" areas) a Grid is used, with star-sized
 * rows/columns for the flexible children and auto-sized ones for the rest. */
/* How much of the leftover main-axis space a child takes: its flex, or 1
   when its main-axis size is "fill". */
static double child_flex(const ViewNode *c, bool horizontal)
{
    double f = 0;
    if (prop_number(c, PROP_FLEX, &f) && f > 0) return f;
    if (prop_is(c, horizontal ? PROP_WIDTH : PROP_HEIGHT, "fill")) return 1;
    return 0;
}

static Panel^ build_flow(const ViewNode *node, bool horizontal)
{
    double gap = get_gap(node);
    bool any_flex = false;
    for (int32_t i = 0; i < node->nchildren; i++) {
        const ViewNode *c = view_tree_get(node->children[i]);
        if (c && child_flex(c, horizontal) > 0) { any_flex = true; break; }
    }
    bool centre  = prop_is(node, RK_ALIGN, "center");
    bool start   = prop_is(node, RK_ALIGN, "start");
    bool end     = prop_is(node, RK_ALIGN, "end");

    Grid^ grid = any_flex ? ref new Grid() : nullptr;
    StackPanel^ sp = any_flex ? nullptr : ref new StackPanel();
    if (sp && horizontal) sp->Orientation = Orientation::Horizontal;

    int added = 0;
    for (int32_t i = 0; i < node->nchildren; i++) {
        const ViewNode *c = view_tree_get(node->children[i]);
        if (!c) continue;
        UIElement^ el = realize_node(c);
        if (!el) continue;
        auto fe = dynamic_cast<FrameworkElement^>(el);

        if (fe) {
            /* cross-axis alignment, unless the child asks to fill */
            bool fill_w = prop_is(c, PROP_WIDTH, "fill");
            bool fill_h = prop_is(c, PROP_HEIGHT, "fill");
            if (!horizontal && !fill_w) {
                if (centre) fe->HorizontalAlignment = HorizontalAlignment::Center;
                else if (start) fe->HorizontalAlignment = HorizontalAlignment::Left;
                else if (end) fe->HorizontalAlignment = HorizontalAlignment::Right;
            } else if (horizontal && !fill_h) {
                if (centre) fe->VerticalAlignment = VerticalAlignment::Center;
                else if (start) fe->VerticalAlignment = VerticalAlignment::Top;
                else if (end) fe->VerticalAlignment = VerticalAlignment::Bottom;
            }
            if (gap > 0 && added > 0) {
                Thickness m = fe->Margin;
                if (horizontal) m.Left += gap; else m.Top += gap;
                fe->Margin = m;
            }
        }

        if (grid) {
            double f = child_flex(c, horizontal);
            bool flex = f > 0;
            GridLength len = GridLengthHelper::FromValueAndType(
                flex ? f : 1, flex ? GridUnitType::Star : GridUnitType::Auto);
            if (horizontal) {
                auto cd = ref new ColumnDefinition();
                cd->Width = len;
                grid->ColumnDefinitions->Append(cd);
                if (fe) Grid::SetColumn(fe, added);
            } else {
                auto rd = ref new RowDefinition();
                rd->Height = len;
                grid->RowDefinitions->Append(rd);
                if (fe) Grid::SetRow(fe, added);
            }
            grid->Children->Append(el);
        } else {
            sp->Children->Append(el);
        }
        added++;
    }
    if (grid) return grid;
    return sp;
}

static UIElement^ make_view(const ViewNode *node)
{
    auto border = ref new Border();
    bool horizontal = prop_is(node, RK_DIRECTION, "row");

    for (int32_t i = 0; i < node->prop_count; i++) {
        if (node->props[i].key == PROP_AXIS) {
            if (node->props[i].tag == WV_I32 && node->props[i].v.i32 == 1)
                horizontal = true;
            else if (node->props[i].tag == WV_STR && node->props[i].v.str.data &&
                     strncmp(node->props[i].v.str.data, "horizontal", 10) == 0)
                horizontal = true;
            break;
        }
    }

    {
        double v;
        if (prop_number(node, RK_RADIUS, &v) && v > 0) {
            CornerRadius cr;
            cr.TopLeft = cr.TopRight = cr.BottomLeft = cr.BottomRight = v;
            border->CornerRadius = cr;
        }
        if (prop_number(node, RK_MIN_HEIGHT, &v) && v > 0)
            border->MinHeight = v;
    }

    apply_bg_border(border, node);
    border->Padding = get_padding(node);
    apply_layout_props(border, node);

    Panel^ flow = build_flow(node, horizontal);
    /* main-axis centring (buttons: a row with justify=center) */
    if (prop_is(node, RK_JUSTIFY, "center") && dynamic_cast<StackPanel^>(flow)) {
        if (horizontal) flow->HorizontalAlignment = HorizontalAlignment::Center;
        else            flow->VerticalAlignment = VerticalAlignment::Center;
    }
    border->Child = flow;
    return border;
}

static UIElement^ make_scroll(const ViewNode *node)
{
    auto sv = ref new ScrollViewer();
    auto sp = ref new StackPanel();

    realize_children_into(sp, node);
    sv->Content = sp;
    sv->VerticalScrollBarVisibility = ScrollBarVisibility::Auto;

    return sv;
}

/* "stack" is a z-stack: children are layered on top of each other
 * (background image, content, overlays); "gravity" places a child. */
static UIElement^ make_stack(const ViewNode *node)
{
    auto grid = ref new Grid();
    apply_bg_prop(grid, node);
    grid->Margin = get_margin(node);
    {
        Thickness pad = get_padding(node);
        /* Grid has no Padding on 8.1: give it to the children as margin */
        for (int32_t i = 0; i < node->nchildren; i++) {
            const ViewNode *c = view_tree_get(node->children[i]);
            if (!c) continue;
            UIElement^ el = realize_node(c);
            if (!el) continue;
            auto fe = dynamic_cast<FrameworkElement^>(el);
            if (fe) {
                Thickness m = fe->Margin;
                m.Left += pad.Left; m.Top += pad.Top; m.Right += pad.Right; m.Bottom += pad.Bottom;
                fe->Margin = m;
            }
            grid->Children->Append(el);
        }
    }
    return grid;
}

static UIElement^ make_navigator(const ViewNode *node)
{
    auto grid = ref new Grid();
    int32_t idx = -1;

    /* Read index prop to determine which child to show */
    for (int32_t i = 0; i < node->prop_count; i++) {
        if (node->props[i].key == PROP_INDEX && node->props[i].tag == WV_I32) {
            idx = node->props[i].v.i32;
            break;
        }
    }

    /* Show only the indexed child (or last child if no index) */
    for (int32_t i = 0; i < node->nchildren; i++) {
        const ViewNode *child = view_tree_get(node->children[i]);
        if (!child) continue;
        UIElement^ child_el = realize_node(child);
        if (!child_el) continue;

        if (idx >= 0) {
            child_el->Visibility = (i == idx)
                ? Visibility::Visible : Visibility::Collapsed;
        } else {
            child_el->Visibility = (i == node->nchildren - 1)
                ? Visibility::Visible : Visibility::Collapsed;
        }
        grid->Children->Append(child_el);
    }
    return grid;
}

static UIElement^ make_image(const ViewNode *node)
{
    auto img = ref new Image();
    const char *src = view_tree_node_str(node, PROP_SRC);
    if (!src)
        src = view_tree_node_str(node, PROP_URI);
    if (src) {
        auto uri = ref new Windows::Foundation::Uri(to_pstr(src));
        img->Source = ref new Imaging::BitmapImage(uri);
    }
    return img;
}

static UIElement^ make_stub(const ViewNode *node)
{
    auto tb = ref new TextBlock();
    char label[128];
    _snprintf(label, sizeof(label), "[%s #%d]", node->kind, (int)node->id);
    tb->Text = to_pstr(label);
    tb->FontSize = 10;
    tb->Opacity = 0.5;
    return tb;
}

/* ---- Main realize dispatch ---- */

static UIElement^ realize_node(const ViewNode *node)
{
    if (!node) return nullptr;

    UIElement^ el = nullptr;
    viewkind_t vk = viewkind_from_string(node->kind);

    switch (vk) {
    case PVK_VIEW:       el = make_view(node); break;
    case PVK_TEXT:        el = make_text(node); break;
    case PVK_STACK:       el = make_stack(node); break;
    case PVK_IMAGE:       el = make_image(node); break;
    case PVK_SCROLL:
    case PVK_HSCROLL:     el = make_scroll(node); break;
    case PVK_NAVIGATOR:   el = make_navigator(node); break;
    case PVK_INPUT:       el = make_input(node); break;
    case PVK_LIST:        el = make_scroll(node); break;
    case PVK_FLOW:        el = make_stack(node); break;
    case PVK_SHEET:
    case PVK_MODAL:
    case PVK_BANNER:      el = make_view(node); break;
    case PVK_MARKUP:      el = make_text(node); break;
    case PVK_SPINNER: {
        auto pr = ref new ProgressRing();
        pr->IsActive = true;
        el = pr;
        break;
    }
    default:             el = make_stub(node); break;
    }

    if (el) {
        auto fe = dynamic_cast<FrameworkElement^>(el);
        const char *gravity = view_tree_node_str(node, RK_GRAVITY);
        if (fe && gravity) {
            if (strstr(gravity, "bottom")) fe->VerticalAlignment = VerticalAlignment::Bottom;
            else if (strstr(gravity, "top")) fe->VerticalAlignment = VerticalAlignment::Top;
            else if (strstr(gravity, "center_vertical")) fe->VerticalAlignment = VerticalAlignment::Center;
            if (strstr(gravity, "center_horizontal")) fe->HorizontalAlignment = HorizontalAlignment::Center;
            else if (strstr(gravity, "right") || strstr(gravity, "end")) fe->HorizontalAlignment = HorizontalAlignment::Right;
            else if (strstr(gravity, "left") || strstr(gravity, "start")) fe->HorizontalAlignment = HorizontalAlignment::Left;
            if (strcmp(gravity, "center") == 0) {
                fe->VerticalAlignment = VerticalAlignment::Center;
                fe->HorizontalAlignment = HorizontalAlignment::Center;
            }
        }

        /* The real guest marks pressable nodes of any kind by listing
           "press" in "on".  A panel needs a brush to be hit-testable. */
        if (view_tree_node_bool(node, PROP_PRESSABLE) ||
            view_tree_node_has_event(node, "press")) {
            int32_t nid = node->id;
            auto panel = dynamic_cast<Panel^>(el);
            auto border = dynamic_cast<Border^>(el);
            if (panel && !panel->Background)
                panel->Background = ref new SolidColorBrush(Windows::UI::Colors::Transparent);
            if (border && !border->Background)
                border->Background = ref new SolidColorBrush(Windows::UI::Colors::Transparent);
            el->Tapped += ref new TappedEventHandler(
                [nid](Object^, TappedRoutedEventArgs^ e) {
                    host_press(nid);
                    e->Handled = true;
                });
        }
        s_elements[node->id] = el;
    }

    return el;
}

/* ---- Public API ---- */

extern "C" void xaml_renderer_init(void *root_panel)
{
    s_root_panel = reinterpret_cast<Panel^>(root_panel);
    s_elements.clear();
}

extern "C" void host_log(const char *msg);

static void do_render_inner(void);

/* Diagnostic: sizes and positions of the realized elements after layout. */
static void log_layout(void)
{
    char lb[300];
    int total = 0, sized = 0, shown = 0;
    try {
        _snprintf(lb, sizeof(lb), "[xaml] layout: root panel %.0fx%.0f, window %.0fx%.0f",
                  s_root_panel->ActualWidth, s_root_panel->ActualHeight,
                  Window::Current->Bounds.Width, Window::Current->Bounds.Height);
        lb[sizeof(lb) - 1] = 0;
        host_log(lb);
        for (auto it = s_elements.begin(); it != s_elements.end(); ++it) {
            auto fe = dynamic_cast<FrameworkElement^>(it->second);
            const ViewNode *node = view_tree_get(it->first);
            if (!fe || !node) continue;
            total++;
            if (fe->ActualWidth > 0 && fe->ActualHeight > 0) sized++;
            if (shown < 90) {
                const char *text = view_tree_node_str(node, PROP_TEXT);
                double x = -1, y = -1;
                try {
                    auto pt = fe->TransformToVisual(s_root_panel)->TransformPoint(
                        Windows::Foundation::Point(0, 0));
                    x = pt.X; y = pt.Y;
                } catch (...) { }
                _snprintf(lb, sizeof(lb), "[xaml]   #%d %s at (%.0f,%.0f) size %.0fx%.0f%s%s%.40s",
                          (int)node->id, node->kind, x, y, fe->ActualWidth, fe->ActualHeight,
                          fe->Visibility == Windows::UI::Xaml::Visibility::Visible ? "" : " COLLAPSED",
                          text ? " text=" : "", text ? text : "");
                lb[sizeof(lb) - 1] = 0;
                host_log(lb);
                shown++;
            }
        }
        _snprintf(lb, sizeof(lb), "[xaml] layout: %d of %d elements have a non-zero size", sized, total);
        lb[sizeof(lb) - 1] = 0;
        host_log(lb);
    } catch (...) {
        host_log("[xaml] layout report failed");
    }
}

/* Runs on the UI thread.  An exception escaping a dispatched handler would
   take the whole app down, so report it and keep going. */
static void do_render(void)
{
    static int s_renders = 0;
    char lb[300];
    try {
        do_render_inner();
        if (s_renders == 0) {
            /* first tree is up: take the "Loading..." indicator away
               (it sits on top of RootPanel in MainPage.xaml) */
            auto host = dynamic_cast<FrameworkElement^>(s_root_panel->Parent);
            auto lp = host ? dynamic_cast<UIElement^>(host->FindName("LoadingPanel")) : nullptr;
            if (lp) lp->Visibility = Windows::UI::Xaml::Visibility::Collapsed;
            host_log(lp ? "[xaml] loading panel hidden" : "[xaml] loading panel NOT FOUND");
        }
        if (s_renders < 4) {
            /* once layout has certainly run, report what actually got a size */
            auto timer = ref new DispatcherTimer();
            Windows::Foundation::TimeSpan ts;
            ts.Duration = 8000000;    /* 0.8 s in 100 ns units */
            timer->Interval = ts;
            timer->Tick += ref new Windows::Foundation::EventHandler<Object^>(
                [timer](Object^, Object^) {
                    timer->Stop();
                    log_layout();
                });
            timer->Start();
        }
        if (s_renders < 5) {
            _snprintf(lb, sizeof(lb), "[xaml] render #%d ok: %u elements realized, root panel children=%u",
                      s_renders + 1, (unsigned)s_elements.size(),
                      (unsigned)s_root_panel->Children->Size);
            lb[sizeof(lb) - 1] = 0;
            host_log(lb);
        }
    } catch (Platform::Exception^ e) {
        char msg[160];
        size_t n = 0;
        msg[0] = 0;
        wcstombs_s(&n, msg, sizeof(msg), e->Message->Data(), _TRUNCATE);
        _snprintf(lb, sizeof(lb), "[xaml] render #%d FAILED: WinRT exception hr=%08x %s",
                  s_renders + 1, (unsigned)e->HResult, msg);
        lb[sizeof(lb) - 1] = 0;
        host_log(lb);
    } catch (const std::exception &e) {
        _snprintf(lb, sizeof(lb), "[xaml] render #%d FAILED: C++ exception %s", s_renders + 1, e.what());
        lb[sizeof(lb) - 1] = 0;
        host_log(lb);
    } catch (...) {
        _snprintf(lb, sizeof(lb), "[xaml] render #%d FAILED: unknown exception", s_renders + 1);
        lb[sizeof(lb) - 1] = 0;
        host_log(lb);
    }
    s_renders++;
}

static void do_render_inner(void)
{
    int32_t root_id = view_tree_root();
    if (root_id == 0) return;

    const ViewNode *root = view_tree_get(root_id);
    if (!root) return;

    /* which input has the keyboard? */
    int32_t focused_id = 0;
    {
        auto focused = dynamic_cast<Control^>(FocusManager::GetFocusedElement());
        if (focused) {
            for (auto it = s_inputs.begin(); it != s_inputs.end(); ++it)
                if (it->second == focused) { focused_id = it->first; break; }
        }
    }

    s_root_panel->Children->Clear();
    s_elements.clear();

    UIElement^ root_el = realize_node(root);
    if (root_el)
        s_root_panel->Children->Append(root_el);

    /* forget inputs whose node is gone; give the keyboard back */
    for (auto it = s_inputs.begin(); it != s_inputs.end(); ) {
        if (!view_tree_get(it->first)) {
            auto w = s_input_wrappers.find(it->first);
            if (w != s_input_wrappers.end()) {
                w->second->Child = nullptr;
                s_input_wrappers.erase(w);
            }
            it = s_inputs.erase(it);
        } else {
            ++it;
        }
    }
    if (focused_id) {
        auto it = s_inputs.find(focused_id);
        if (it != s_inputs.end())
            it->second->Focus(FocusState::Programmatic);
    }
}

extern "C" void xaml_renderer_update(void)
{
    if (!s_root_panel) return;

    /* Must dispatch to UI thread since XAML controls are thread-affinitive */
    auto dispatcher = s_root_panel->Dispatcher;
    if (dispatcher->HasThreadAccess) {
        do_render();
    } else {
        dispatcher->RunAsync(
            Windows::UI::Core::CoreDispatcherPriority::Normal,
            ref new Windows::UI::Core::DispatchedHandler([]() {
                do_render();
            }));
    }
}

extern "C" void xaml_renderer_shutdown(void)
{
    if (s_root_panel) {
        s_root_panel->Children->Clear();
        s_root_panel = nullptr;
    }
    s_elements.clear();
}

#else /* !_WIN32 — dev build stubs */

#include "xaml_renderer.h"

void xaml_renderer_init(void *root_panel)   { (void)root_panel; }
void xaml_renderer_update(void)             { }
void xaml_renderer_shutdown(void)           { }

#endif /* _WIN32 */
