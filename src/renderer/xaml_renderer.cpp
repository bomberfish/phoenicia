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
    if (!s) return ref new String();
    size_t len = strlen(s);
    std::wstring ws(len, L'\0');
    for (size_t i = 0; i < len; i++)
        ws[i] = static_cast<wchar_t>(static_cast<unsigned char>(s[i]));
    return ref new String(ws.c_str());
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

static UIElement^ make_input(const ViewNode *node)
{
    bool secure = view_tree_node_bool(node, PROP_SECURE);
    const char *placeholder = view_tree_node_str(node, PROP_PLACEHOLDER);
    const char *value = view_tree_node_str(node, PROP_VALUE);

    int32_t nid = node->id;

    if (secure) {
        auto pb = ref new PasswordBox();
        if (placeholder)
            pb->PlaceholderText = to_pstr(placeholder);
        if (value)
            pb->Password = to_pstr(value);

        /* forceValue overrides PROP_VALUE when present and fresh */
        {
            const ForceValue *fv = view_tree_node_force_value(node);
            if (fv && fv->text) {
                int last_edit = host_input_get_event_count(nid);
                if (fv->event_count >= (int64_t)last_edit)
                    pb->Password = to_pstr(fv->text);
            }
        }

        pb->PasswordChanged += ref new RoutedEventHandler(
            [nid](Object^ sender, RoutedEventArgs^) {
                auto box = dynamic_cast<PasswordBox^>(sender);
                if (box) {
                    std::wstring ws(box->Password->Data());
                    std::string s(ws.begin(), ws.end());
                    host_input_text_change(nid, s.c_str(), s.size());
                }
            });
        return pb;
    }

    auto tb = ref new TextBox();
    if (placeholder)
        tb->PlaceholderText = to_pstr(placeholder);
    if (value)
        tb->Text = to_pstr(value);

    /* forceValue overrides PROP_VALUE when present and fresh */
    {
        const ForceValue *fv = view_tree_node_force_value(node);
        if (fv && fv->text) {
            int last_edit = host_input_get_event_count(nid);
            if (fv->event_count >= (int64_t)last_edit)
                tb->Text = to_pstr(fv->text);
        }
    }

    tb->TextChanged += ref new TextChangedEventHandler(
        [nid](Object^ sender, TextChangedEventArgs^) {
            auto box = dynamic_cast<TextBox^>(sender);
            if (box) {
                std::wstring ws(box->Text->Data());
                std::string s(ws.begin(), ws.end());
                host_input_text_change(nid, s.c_str(), s.size());
            }
        });

    /* Enter key sends submit */
    tb->KeyDown += ref new KeyEventHandler(
        [nid](Object^, Windows::UI::Xaml::Input::KeyRoutedEventArgs^ e) {
            if (e->Key == Windows::System::VirtualKey::Enter) {
                host_input_submit(nid);
                e->Handled = true;
            }
        });

    return tb;
}

static Thickness get_thickness(const ViewNode *node, uint16_t prop_key)
{
    for (int32_t i = 0; i < node->prop_count; i++) {
        if (node->props[i].key == prop_key) {
            if (node->props[i].tag == WV_RECT) {
                const float *r = node->props[i].v.rect;
                return Thickness((double)r[3], (double)r[0],
                                 (double)r[1], (double)r[2]);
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

static UIElement^ make_view(const ViewNode *node)
{
    auto border = ref new Border();
    auto sp = ref new StackPanel();

    for (int32_t i = 0; i < node->prop_count; i++) {
        if (node->props[i].key == PROP_AXIS) {
            if (node->props[i].tag == WV_I32 && node->props[i].v.i32 == 1)
                sp->Orientation = Orientation::Horizontal;
            else if (node->props[i].tag == WV_STR && node->props[i].v.str.data &&
                     strncmp(node->props[i].v.str.data, "horizontal", 10) == 0)
                sp->Orientation = Orientation::Horizontal;
            break;
        }
    }

    if (prop_is(node, RK_DIRECTION, "row"))
        sp->Orientation = Orientation::Horizontal;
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
    /* centre the content of row containers (buttons) */
    if (sp->Orientation == Orientation::Horizontal) {
        if (prop_is(node, RK_JUSTIFY, "center"))
            sp->HorizontalAlignment = HorizontalAlignment::Center;
        if (prop_is(node, RK_ALIGN, "center"))
            sp->VerticalAlignment = VerticalAlignment::Center;
    }

    apply_bg_border(border, node);
    border->Padding = get_padding(node);
    apply_layout_props(border, node);
    double gap = get_gap(node);
    if (gap > 0)
        realize_children_gap(sp, node, gap);
    else
        realize_children_into(sp, node);
    border->Child = sp;

    /* the real guest marks pressable nodes by listing "press" in "on" */
    bool pressable = view_tree_node_bool(node, PROP_PRESSABLE) ||
                     view_tree_node_has_event(node, "press");
    if (pressable) {
        int32_t nid = node->id;
        border->Tapped += ref new TappedEventHandler(
            [nid](Object^, TappedRoutedEventArgs^ e) {
                host_press(nid);
                e->Handled = true;
            });
    }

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

static UIElement^ make_stack(const ViewNode *node)
{
    auto sp = ref new StackPanel();
    apply_bg_prop(sp, node);

    for (int32_t i = 0; i < node->prop_count; i++) {
        if (node->props[i].key == PROP_AXIS) {
            if (node->props[i].tag == WV_I32 && node->props[i].v.i32 == 1)
                sp->Orientation = Orientation::Horizontal;
            else if (node->props[i].tag == WV_STR && node->props[i].v.str.data &&
                     strncmp(node->props[i].v.str.data, "horizontal", 10) == 0)
                sp->Orientation = Orientation::Horizontal;
            break;
        }
    }

    double gap = get_gap(node);
    if (gap > 0)
        realize_children_gap(sp, node, gap);
    else
        realize_children_into(sp, node);
    return sp;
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

    if (el)
        s_elements[node->id] = el;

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
            if (shown < 40) {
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

    s_root_panel->Children->Clear();
    s_elements.clear();

    UIElement^ root_el = realize_node(root);
    if (root_el)
        s_root_panel->Children->Append(root_el);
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
