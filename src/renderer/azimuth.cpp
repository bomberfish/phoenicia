/*
 * azimuth.cpp — Azimuth, the WP8.1 XAML renderer for the guest's view tree.
 *
 * Keeps one XAML element per view-tree node and updates it in place
 * (incremental: see "Retained elements" below).
 * Uses u16 prop keys from view_tree.h instead of string property names.
 *
 * This file only compiles on WP8.1 (C++/CX). On dev builds, the
 * stub at the bottom provides no-op implementations.
 */

#include "pch.h"
/* #define AZIMUTH_SELFTEST 1 */   /* drives the sign-in form by itself: see below */   /* drive the sign-in form by itself: see below */

#ifdef _WIN32
#include "azimuth.h"
#include "view_tree.h"
#include "wire.h"
#include "host_input_events.h"
#include "host_motion.h"
#include "viewkind_map.h"
#include "apk_assets.h"
#include "settings.h"
#include "wp_media.h"
#include "az_layout.h"
#include "../platform/wp_video.h"
#include "../platform/webp_decode.h"

#include <collection.h>
#include <string>
#include <map>
#include <set>
#include <deque>
#include <limits>
#include <memory>
#include <vector>
#include <algorithm>
#include <math.h>
#include <stddef.h>
#include <ppltasks.h>
#include <robuffer.h>
#include <dwrite.h>
#include <wrl/client.h>

using namespace Windows::UI;
using namespace Windows::UI::Xaml;
using namespace Windows::UI::Xaml::Controls;
using namespace Windows::UI::Xaml::Media;

/* What the UI thread is doing, for the stall watch (AZIMUTH_PERF): the
   handler of ours it is in, or NULL for none (XAML's own work). */
extern "C" { const char *volatile g_ui_phase; DWORD g_ui_tid; }
/* Something that changes the screen is going on (a pass, a touch, a
   scroll, a write that shows): what only runs while there is something to
   see is kept running a little longer (the frame counter, the visibility
   check).  When nothing is, the UI thread is left to sleep. */
static void ui_busy(void);
struct UiPhase {
    const char *was;
    explicit UiPhase(const char *p, bool busy = true) : was(g_ui_phase) { g_ui_phase = p; if (busy) ui_busy(); }
    ~UiPhase() { g_ui_phase = was; }
};
using namespace Windows::UI::Xaml::Input;
using namespace Platform;

/* ---- Internal state ---- */

static Panel^ s_root_panel = nullptr;
static bool   s_dark = true;        /* the guest's theme (azimuth_set_theme) */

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

/* ---- The phone's accent in place of blurple (a setting) ----
 * Discord's brand colour comes in a family: #5865F2 itself, darker when
 * pressed, lighter on dark surfaces.  A colour of that hue is given the
 * accent's hue and saturation and keeps its distance in lightness from
 * the brand colour, so the whole family follows the accent. */
static void rgb_to_hsl(uint32_t rgb, double *h, double *s, double *l)
{
    double r = ((rgb >> 16) & 0xFF) / 255.0, g = ((rgb >> 8) & 0xFF) / 255.0, b = (rgb & 0xFF) / 255.0;
    double mx = r > g ? (r > b ? r : b) : (g > b ? g : b);
    double mn = r < g ? (r < b ? r : b) : (g < b ? g : b);
    double d = mx - mn;
    *l = (mx + mn) / 2;
    *h = 0;
    *s = 0;
    if (d <= 0) return;
    *s = *l > 0.5 ? d / (2 - mx - mn) : d / (mx + mn);
    if (mx == r) *h = (g - b) / d + (g < b ? 6 : 0);
    else if (mx == g) *h = (b - r) / d + 2;
    else *h = (r - g) / d + 4;
    *h *= 60;
}

static double hue_part(double p, double q, double t)
{
    if (t < 0) t += 1;
    if (t > 1) t -= 1;
    if (t < 1.0 / 6) return p + (q - p) * 6 * t;
    if (t < 1.0 / 2) return q;
    if (t < 2.0 / 3) return p + (q - p) * (2.0 / 3 - t) * 6;
    return p;
}

static uint32_t hsl_to_rgb(double h, double s, double l)
{
    double r = l, g = l, b = l;
    if (s > 0) {
        double q = l < 0.5 ? l * (1 + s) : l + s - l * s, p = 2 * l - q;
        r = hue_part(p, q, h / 360 + 1.0 / 3);
        g = hue_part(p, q, h / 360);
        b = hue_part(p, q, h / 360 - 1.0 / 3);
    }
    return ((uint32_t)(r * 255 + 0.5) << 16) | ((uint32_t)(g * 255 + 0.5) << 8) | (uint32_t)(b * 255 + 0.5);
}

static uint32_t themed(uint32_t argb)
{
    if (!phx_setting_phone_accent()) return argb;
    double h, s, l, ah, as, al;
    rgb_to_hsl(argb, &h, &s, &l);
    /* the brand colour is hue 235, saturation 0.86, lightness 0.65 */
    if (h < 227 || h > 243 || s < 0.4 || l < 0.25 || l > 0.9) return argb;
    rgb_to_hsl(phx_accent_argb(), &ah, &as, &al);
    double ns = as * (s / 0.86), nl = al + (l - 0.65);
    if (ns > 1) ns = 1;
    if (nl < 0.08) nl = 0.08;
    if (nl > 0.92) nl = 0.92;
    return (argb & 0xFF000000u) | hsl_to_rgb(ah, ns, nl);
}

/* One brush per colour, shared by everything painted in it: making a brush
   and giving it its colour are two calls into XAML, and a screen has a
   handful of colours on hundreds of elements.  Nothing changes a brush
   once it is made. */
static SolidColorBrush^ brush_argb(uint32_t argb)
{
    static std::map<uint32_t, SolidColorBrush^> s_brushes;
    argb = themed(argb);
    auto hit = s_brushes.find(argb);
    if (hit != s_brushes.end()) return hit->second;
    Color c;
    c.A = (argb >> 24) & 0xFF;
    c.R = (argb >> 16) & 0xFF;
    c.G = (argb >> 8) & 0xFF;
    c.B = argb & 0xFF;
    auto brush = ref new SolidColorBrush(c);
    if (s_brushes.size() > 3000) s_brushes.clear();     /* animated colours come by here too */
    s_brushes[argb] = brush;
    return brush;
}

/* The colours that are not the guest's: 0 clear, 1 white, 2 black. */
static SolidColorBrush^ plain_brush(int which)
{
    static SolidColorBrush^ s_plain[3];
    if (!s_plain[which])
        s_plain[which] = ref new SolidColorBrush(which == 0 ? Windows::UI::Colors::Transparent :
                                                 which == 1 ? Windows::UI::Colors::White
                                                            : Windows::UI::Colors::Black);
    return s_plain[which];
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

/* Prop keys the real guest uses that view_tree.h has no name for yet
   (indices into guest_prop_names.inc). */
#define RK_ALIGN          63
#define RK_DIRECTION      147
#define RK_GRAVITY        227
#define RK_ABSOLUTE       0
#define RK_POINTER_EVENTS 363
#define RK_ZINDEX         562
#define RK_JUSTIFY        260
#define RK_MAX_WIDTH      296
#define RK_MIN_HEIGHT     299
#define RK_MIN_WIDTH      301
#define RK_RADIUS         388
#define RK_RADIUS_BL      389
#define RK_RADIUS_BR      390
#define RK_RADIUS_TL      391
#define RK_RADIUS_TR      392
#define RK_MAX_HEIGHT     292
#define RK_SCALE          428
#define RK_TEXT_ALIGN     500
#define RK_TEXT_TRANSFORM 508
#define RK_SPANS          468
#define RK_TRANSITION     533
#define RK_TINT           522
#define RK_HIDDEN         236
#define RK_PLACEHOLDER_COLOR 355
#define RK_KEYBOARD       263
#define RK_CHAT_INPUT     912
#define RK_AUTO_CORRECT   80
#define RK_PRESS_FEEDBACK 376
#define RK_CLIP           123
#define RK_TRANSLATE_X    535
#define RK_TRANSLATE_Y    536
#define RK_ROTATION       417
#define RK_SCALE_X        430
#define RK_SCALE_Y        431
#define RK_SCALE_FACTOR   429
#define RK_ELLIPSIZE      174
#define RK_LINE_HEIGHT    278
#define RK_LETTER_SPACING 277
#define RK_ITALIC         257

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
/* ---- Retained elements ----
 *
 * The renderer is incremental.  Every view-tree node keeps the XAML element
 * that was made for it when the guest CREATEd it; later renders only touch
 * what changed:
 *
 *   CREATE              -> a new element (the node's "gen" is new)
 *   UPDATE              -> props re-applied to the SAME element (props_rev)
 *   CHILDREN/CHILDEDITS -> existing child elements added to / removed from /
 *                          reordered in the parent's panel (children_rev)
 *   DELETE              -> the element is taken out and forgotten
 *   FOCUS               -> Focus() on the node's control
 *
 * The invariant that matters most: an element is never destroyed, replaced
 * or re-parented because one of its props (or a prop of anything else)
 * changed.  A TextBox the user is typing into stays where it is, keeps the
 * focus and keeps the on-screen keyboard up.
 */

struct Realized {
    UIElement^ el;          /* the node's element: what its parent places */
    Panel^     container;   /* where its children go; null for a leaf */
    Phoenicia::AzPanel^ az; /* container, when it is Azimuth's own panel */
    Panel^     parent;      /* the panel currently holding el, or null */
    Control^   input;       /* input: the TextBox/PasswordBox inside el */
    TextBlock^ label;       /* text with a background: the TextBlock inside el */
    viewkind_t vk;
    bool       secure;      /* input: it is a PasswordBox */
    uint32_t   gen;
    uint32_t   props_rev;
    uint32_t   children_rev;
    uint32_t   motion_rev;  /* the node's motion_rev its motion was applied at */
    uint32_t   visit;       /* the last pass that had to look at it (s_pass) */
    int32_t    parent_id;   /* the node whose container holds el; 0: none, or no node's */
    float      msize_w, msize_h;   /* the size last told to the motion engine */
    /* What the element and its container were last given.  A call into
       XAML costs tens of microseconds on the phone, most values are the
       defaults or what they were already, and setting everything every
       time came to some sixty calls an element.  So only what differs
       from these is set. */
    uint8_t    at_ha, at_va;        /* alignment, as the XAML enums */
    bool       at_hidden, at_hit;
    int        at_z;
    float      at_m[4];             /* margin: left, top, right, bottom */
    bool       is_box;              /* a kind that has children */
    bool       flat;                /* el is the panel itself: there is no Border around it */
    bool       remake;              /* flat, and it has come to need a Border: made again */
    Windows::Foundation::EventRegistrationToken clip_token;   /* SizeChanged, while clipped */
    std::vector<int32_t> placed;   /* ids of the children in container, in order */
};

/* A new element is as XAML makes it. */
static void realized_defaults(Realized &r)
{
    r.parent_id = 0;
    r.at_ha = r.at_va = 3;          /* Stretch */
    r.at_hidden = false;
    r.at_hit = true;
    r.at_z = 0;
    r.at_m[0] = r.at_m[1] = r.at_m[2] = r.at_m[3] = 0;
    r.is_box = false;
    r.az = nullptr;
    r.flat = r.remake = false;
}

struct Kid {
    int32_t         id;
    const ViewNode *node;
    UIElement^      el;
    viewkind_t      vk;
};

static std::map<int32_t, Realized> s_nodes;
static int32_t s_root_id = 0;

/* A pass over the tree looks only at the nodes that changed since the last
   one and at the nodes above them; whatever is under an untouched node is
   as it was and is not walked.  (Walking all of a chat screen, some 800
   elements, took 60 to 100 ms on a Lumia 1020, and the guest sends a
   batch for every typing indicator and timestamp.) */
static uint32_t s_pass = 0;         /* the number of the pass being made */
static bool s_walk_all = true;      /* this pass looks at every node */

/* What the guest knows (or itself asked) each input to contain.  A change
   event whose text equals this is not the user's doing and is not sent. */
static std::map<int32_t, std::wstring> s_known_text;
static bool s_setting_text = false;

static int s_stat_created, s_stat_updated, s_stat_relaid, s_stat_removed;
/* where a pass's time went (diagnostic): ms waiting for the tree, making
   elements, applying props, placing children; and the nodes looked at */
static double s_t_lock, s_t_create, s_t_props, s_t_layout, s_t_begin, s_t_sync, s_t_gone, s_t_freed;
static double s_t_append, s_t_append_max;   /* putting children into panels: all of it, and the longest one */
static int s_n_append;
static int s_stat_visited, s_stat_touched, s_stat_steps;
static double perf_now_ms(void);
static double perf_cpu_ms(void);
#define AZIMUTH_PERF 1        /* time the parts of each pass, and log them */
#ifdef AZIMUTH_PERF
/* the parts of a pass are timed in the UI thread's own CPU time (see
   perf_cpu_ms): the other threads' share of the two cores is not in them */
#define PERF_T0()        double perf_t0 = perf_cpu_ms()
#define PERF_AGAIN()     (perf_t0 = perf_cpu_ms())
#define PERF_ADD(sum)    ((sum) += perf_cpu_ms() - perf_t0)
#else
#define PERF_T0()        ((void)0)
#define PERF_AGAIN()     ((void)0)
#define PERF_ADD(sum)    ((void)0)
#endif

extern "C" void host_log(const char *msg);
extern "C" void phx_show_window(const char *why);     /* App.xaml.cpp */

/* not declared for phone apps, but in kernel32 (borg_loader.c does the same) */
extern "C" {
WINBASEAPI BOOL WINAPI GetThreadContext(HANDLE hThread, LPCONTEXT lpContext);
WINBASEAPI BOOL WINAPI GetThreadTimes(HANDLE, LPFILETIME, LPFILETIME, LPFILETIME, LPFILETIME);
WINBASEAPI BOOL WINAPI GetProcessTimes(HANDLE, LPFILETIME, LPFILETIME, LPFILETIME, LPFILETIME);
}
static double ft_ms(const FILETIME &f) { return (double)(((ULONGLONG)f.dwHighDateTime << 32) | f.dwLowDateTime) / 10000.0; }

/* CPU time, in ms, of the calling thread and of the whole app.  The system
   counts it a clock tick (15.6 ms) at a time: good for a pass of a hundred
   milliseconds, noise for one of ten. */
static double this_thread_cpu_ms(void)
{
    FILETIME a, b, k, u;
    return GetThreadTimes(GetCurrentThread(), &a, &b, &k, &u) ? ft_ms(k) + ft_ms(u) : 0;
}

static double app_cpu_ms(void)
{
    FILETIME a, b, k, u;
    return GetProcessTimes(GetCurrentProcess(), &a, &b, &k, &u) ? ft_ms(k) + ft_ms(u) : 0;
}

struct ThreadCpu { DWORD tid; double ms; int prio, base; };
struct ProcCpu { DWORD pid; double ms; char name[20]; };
#define THREADS_MAX 96
#define PROCS_MAX 96
static int threads_cpu(ThreadCpu *out, ProcCpu *procs, int *nprocs);
extern "C" { WINBASEAPI DWORD WINAPI GetThreadId(HANDLE Thread); }

extern "C" void *host_thread_handle(void);      /* host_main.c: the guest's thread */
static double host_cpu_ms(void)
{
    FILETIME a, b, k, u;
    HANDLE h = (HANDLE)host_thread_handle();
    return h && GetThreadTimes(h, &a, &b, &k, &u) ? ft_ms(k) + ft_ms(u) : 0;
}

static bool is_layer_kind(viewkind_t vk)
{
    /* a sheet too: what is in it (a scroll, as a rule) fills it, and so
       has a height to scroll within */
    return vk == PVK_STACK || vk == PVK_FLOW || vk == PVK_SHEET;
}

/* The kinds whose children Azimuth's own panel lays out, by Leyline's
   rules (az_layout.h): rows and columns, z-stacks, wrapping rows. */
static bool is_az_kind(viewkind_t vk)
{
    return vk == PVK_VIEW || vk == PVK_MODAL || vk == PVK_BANNER || vk == PVK_STACK || vk == PVK_FLOW ||
           vk == PVK_POPOVER;       /* what is in a popover is stacked in it */
}

static bool is_scroll_kind(viewkind_t vk)
{
    return vk == PVK_SCROLL || vk == PVK_HSCROLL || vk == PVK_LIST;
}

static bool is_text_kind(viewkind_t vk)
{
    return vk == PVK_TEXT || vk == PVK_MARKUP;
}

static SolidColorBrush^ prop_brush(const ViewNode *node, uint16_t key)
{
    for (int32_t i = 0; i < node->prop_count; i++)
        if (node->props[i].key == key)
            return color_from_prop(&node->props[i]);
    return nullptr;
}

static bool node_pressable(const ViewNode *node)
{
    return view_tree_node_bool(node, PROP_PRESSABLE) ||
           view_tree_node_has_event(node, "press");
}

static double get_gap(const ViewNode *node)
{
    double v = 0;
    if (prop_number(node, PROP_GAP, &v)) return v;
    return 0;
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

static bool flow_is_horizontal(const ViewNode *node)
{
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
    return horizontal;
}

/* ---- Applying a node's own props to its element (idempotent) ---- */

static String^ upper(String^ s)
{
    std::wstring up(s->Data());
    for (size_t ci = 0; ci < up.size(); ci++) up[ci] = towupper(up[ci]);
    return ref new String(up.c_str());
}

static const VtProp *find_prop(const ViewNode *node, uint16_t key)
{
    for (int32_t i = 0; i < node->prop_count; i++)
        if (node->props[i].key == key) return &node->props[i];
    return nullptr;
}

/* A hash of the spans, to rebuild the Inlines only when they change. */
static uint32_t spans_hash(const VtProp *p, bool caps)
{
    uint32_t h = caps ? 7u : 3u;
    for (int32_t i = 0; i < p->v.arr.nspans; i++) {
        const VtSpan *sp = &p->v.arr.spans[i];
        for (const char *c = sp->text; c && *c; c++) h = h * 31u + (uint8_t)*c;
        for (const char *c = sp->link; c && *c; c++) h = h * 37u + (uint8_t)*c;
        h = h * 41u + sp->flags;
        h = h * 43u + sp->color;
        h = h * 47u + 1u;
    }
    return h;
}

/* "spans": runs of styled text that replace "text".  Links are drawn as
   Hyperlinks that send linkPress {url}. */
/* ---- Discord's typeface ----
 * gg sans comes with the resource store (assets/fonts), one file per
 * weight and slant.  Each FontFamily names one file, so the weight is
 * chosen by choosing the file, and the text is then set at normal weight:
 * asking a single-face family for bold would have it emboldened by
 * machine.  Null when the setting is off or the store has no fonts (the
 * phone's own face is used, with real weights).
 *
 * XAML on 8.1 loads fonts from ms-appdata:///local, /roaming and /temp
 * only, and the store is in LocalCacheFolder, which has no such address
 * there.  So each file is copied to the temporary folder the first time
 * it is wanted (and again whenever the system has cleaned it away). */
static bool copy_font(const char *from, const char *to)
{
    FILE *in = fopen(from, "rb");
    if (!in) return false;
    fseek(in, 0, SEEK_END);
    long size = ftell(in);
    fseek(in, 0, SEEK_SET);
    FILE *have = fopen(to, "rb");
    if (have) {
        fseek(have, 0, SEEK_END);
        long have_size = ftell(have);
        fclose(have);
        if (have_size == size) { fclose(in); return true; }
    }
    FILE *out = fopen(to, "wb");
    bool ok = out != NULL;
    char buf[8192];
    size_t n;
    while (ok && (n = fread(buf, 1, sizeof(buf), in)) > 0)
        ok = fwrite(buf, 1, n, out) == n;
    if (out) fclose(out);
    fclose(in);
    return ok;
}

static FontFamily^ gg_family(const char *file, const char *family)
{
    static std::map<std::string, FontFamily^> s_fonts;
    if (!phx_setting_discord_font()) return nullptr;
    auto hit = s_fonts.find(file);
    if (hit != s_fonts.end()) return hit->second;
    FontFamily^ ff = nullptr;
    const char *root = apk_assets_root();
    if (root[0] && apk_assets_ready()) {
        static std::string s_temp;
        if (s_temp.empty()) {
            try {
                s_temp = to_utf8(Windows::Storage::ApplicationData::Current->TemporaryFolder->Path) + "\\ggfonts";
                CreateDirectoryW(to_pstr(s_temp.c_str())->Data(), NULL);
            } catch (...) { }
        }
        char from[400], to[400], uri[200];
        _snprintf(from, sizeof(from), "%s\\assets\\fonts\\%s", root, file);
        from[sizeof(from) - 1] = 0;
        _snprintf(to, sizeof(to), "%s\\%s", s_temp.c_str(), file);
        to[sizeof(to) - 1] = 0;
        if (!s_temp.empty() && copy_font(from, to)) {
            _snprintf(uri, sizeof(uri), "ms-appdata:///temp/ggfonts/%s#%s", file, family);
            uri[sizeof(uri) - 1] = 0;
            try { ff = ref new FontFamily(to_pstr(uri)); } catch (...) { ff = nullptr; }
        }
    }
    s_fonts[file] = ff;
    return ff;
}

static FontFamily^ gg_sans(double weight, bool italic)
{
    char file[64];
    const char *w = weight >= 800 ? "ExtraBold" : weight >= 700 ? "Bold" :
                    weight >= 600 ? "Semibold" : weight >= 500 ? "Medium" : "Normal";
    _snprintf(file, sizeof(file), "ggsans-%s%s.ttf", w, italic ? "Italic" : "");
    file[sizeof(file) - 1] = 0;
    return gg_family(file, "gg sans");
}

static void apply_spans(TextBlock^ tb, const VtProp *p, int32_t nid, bool caps, double base_weight)
{
    uint32_t h = spans_hash(p, caps);
    auto tag = dynamic_cast<Windows::Foundation::IPropertyValue^>(tb->Tag);
    if (tag && tag->Type == Windows::Foundation::PropertyType::UInt32 && tag->GetUInt32() == h)
        return;
    tb->Tag = Windows::Foundation::PropertyValue::CreateUInt32(h);
    tb->Inlines->Clear();
    using namespace Windows::UI::Xaml::Documents;
    for (int32_t i = 0; i < p->v.arr.nspans; i++) {
        const VtSpan *sp = &p->v.arr.spans[i];
        if (!sp->text || !*sp->text) continue;
        auto run = ref new Run();
        String^ t = to_pstr(sp->text);
        run->Text = caps ? upper(t) : t;
        bool bold = (sp->flags & VT_SPAN_BOLD) != 0, italic = (sp->flags & VT_SPAN_ITALIC) != 0;
        FontFamily^ face = nullptr;
        if (sp->flags & VT_SPAN_CODE) {
            face = gg_family(bold ? "ggmono-Bold.ttf" : "ggmono-Normal.ttf", "gg sans mono");
            if (!face) face = ref new FontFamily(L"Consolas");
            run->FontFamily = face;
        } else if (bold || italic) {
            face = gg_sans(bold ? 700 : base_weight, italic);
            if (face) run->FontFamily = face;
        }
        if (bold && !face) run->FontWeight = Windows::UI::Text::FontWeights::Bold;
        if (italic) run->FontStyle = Windows::UI::Text::FontStyle::Italic;
        if (sp->flags & VT_SPAN_HAS_COLOR) run->Foreground = brush_argb(sp->color);
        Inline^ in = run;
        if (sp->flags & VT_SPAN_UNDERLINE) {
            auto u = ref new Underline();
            u->Inlines->Append(in);
            in = u;
        }
        if (sp->link) {
            auto link = ref new Hyperlink();
            link->Inlines->Append(in);
            std::string url(sp->link);
            link->Click += ref new Windows::Foundation::TypedEventHandler<Hyperlink^, HyperlinkClickEventArgs^>(
                [nid, url](Hyperlink^, HyperlinkClickEventArgs^) {
                    host_link_press(nid, url.c_str());
                });
            in = link;
        }
        tb->Inlines->Append(in);
    }
}

static bool text_boxed(const ViewNode *node);

/* Leyline's text defaults: white, 14, weight 400, no line limit.
   fresh: the TextBlock is new, and what XAML already has is not set. */
static void apply_text(TextBlock^ tb, const ViewNode *node, bool fresh)
{
    bool caps = prop_is(node, RK_TEXT_TRANSFORM, "uppercase");
    const VtProp *spans = find_prop(node, RK_SPANS);
    if (spans && spans->tag == WV_ARR && spans->v.arr.nspans > 0) {
        double base_weight = 400;
        prop_number(node, PROP_FONT_WEIGHT, &base_weight);
        apply_spans(tb, spans, node->id, caps, base_weight);
    } else {
        String^ s = to_pstr(view_tree_node_str(node, PROP_TEXT));
        if (caps) s = upper(s);
        if (fresh) {
            if (s != nullptr && s->Length()) tb->Text = s;
        } else {
            if (tb->Tag != nullptr) { tb->Tag = nullptr; tb->Inlines->Clear(); }
            if (String::CompareOrdinal(tb->Text, s) != 0) tb->Text = s;
        }
    }

    SolidColorBrush^ fg = prop_brush(node, PROP_COLOR);
    tb->Foreground = fg ? fg : plain_brush(s_dark ? 1 : 2);

    if (fresh) tb->TextWrapping = TextWrapping::Wrap;
    TextAlignment ta = TextAlignment::Left;
    if (prop_is(node, RK_TEXT_ALIGN, "center")) ta = TextAlignment::Center;
    else if (prop_is(node, RK_TEXT_ALIGN, "end") || prop_is(node, RK_TEXT_ALIGN, "right"))
        ta = TextAlignment::Right;
    if (!fresh || ta != TextAlignment::Left) tb->TextAlignment = ta;

    double v;
    tb->FontSize = (prop_number(node, PROP_FONT_SIZE, &v) && v > 0) ? v : 14;
    if (prop_number(node, RK_MAX_WIDTH, &v) && v > 0) tb->MaxWidth = v;
    else if (!fresh) tb->ClearValue(FrameworkElement::MaxWidthProperty);
    int lines = (prop_number(node, PROP_MAX_LINES, &v) && v > 0) ? (int)v : 0;
    if (!fresh || lines) tb->MaxLines = lines;
    tb->TextTrimming = prop_is(node, RK_ELLIPSIZE, "clip") ? TextTrimming::Clip
                                                          : TextTrimming::CharacterEllipsis;
    if (prop_number(node, RK_LINE_HEIGHT, &v) && v > 0) {
        tb->LineHeight = v;
        tb->LineStackingStrategy = LineStackingStrategy::BlockLineHeight;
    } else if (!fresh) {
        tb->ClearValue(TextBlock::LineHeightProperty);
        tb->ClearValue(TextBlock::LineStackingStrategyProperty);
    }
    /* em, as Android's setLetterSpacing; XAML counts 1/1000 em */
    int spacing = prop_number(node, RK_LETTER_SPACING, &v) ? (int)(v * 1000) : 0;
    if (!fresh || spacing) tb->CharacterSpacing = spacing;
    bool italic = view_tree_node_bool(node, RK_ITALIC) != 0;
    if (!fresh || italic)
        tb->FontStyle = italic ? Windows::UI::Text::FontStyle::Italic
                               : Windows::UI::Text::FontStyle::Normal;

    double wt = 400;
    prop_number(node, PROP_FONT_WEIGHT, &wt);
    FontFamily^ face = gg_sans(wt, italic);
    if (face) {
        tb->FontFamily = face;
        if (!fresh) tb->FontWeight = Windows::UI::Text::FontWeights::Normal;
    } else {
        if (!fresh) tb->ClearValue(TextBlock::FontFamilyProperty);
        if (wt >= 800) tb->FontWeight = Windows::UI::Text::FontWeights::ExtraBold;
        else if (wt >= 700) tb->FontWeight = Windows::UI::Text::FontWeights::Bold;
        else if (wt >= 600) tb->FontWeight = Windows::UI::Text::FontWeights::SemiBold;
        else if (wt >= 500) tb->FontWeight = Windows::UI::Text::FontWeights::Medium;
        else if (!fresh) tb->FontWeight = Windows::UI::Text::FontWeights::Normal;
    }
    double opacity = prop_number(node, PROP_OPACITY, &v) ? v : 1.0;
    if (!fresh || opacity != 1.0) tb->Opacity = opacity;
    /* its padding, unless it is in a box that takes it */
    if (!text_boxed(node)) {
        Thickness pad = get_thickness(node, PROP_PADDING);
        if (!fresh || pad.Left > 0 || pad.Top > 0 || pad.Right > 0 || pad.Bottom > 0) tb->Padding = pad;
    }
}

/* A text may have a background, with rounded corners and padding: a
   mention count is the number on a red pill.  (Leyline's text view draws
   its own.) */
static bool text_boxed(const ViewNode *node)
{
    return find_prop(node, PROP_BACKGROUND) != NULL;
}

static double corner(double r, const ViewNode *node);

/* The box of such a text: the node's background, corners, padding and
   size, which a plain text leaves alone. */
static void apply_text_box(Border^ box, TextBlock^ tb, const ViewNode *node, bool fresh)
{
    double v;
    box->Background = prop_brush(node, PROP_BACKGROUND);
    double radius = (prop_number(node, RK_RADIUS, &v) && v > 0) ? corner(v, node) : 0;
    if (!fresh || radius > 0) {
        CornerRadius cr;
        cr.TopLeft = cr.TopRight = cr.BottomRight = cr.BottomLeft = radius;
        box->CornerRadius = cr;
    }
    Thickness pad = get_thickness(node, PROP_PADDING);
    if (!fresh || pad.Left > 0 || pad.Top > 0 || pad.Right > 0 || pad.Bottom > 0) box->Padding = pad;
    if (prop_number(node, PROP_WIDTH, &v) && v > 0) box->Width = v;
    else if (!fresh) box->ClearValue(FrameworkElement::WidthProperty);
    if (prop_number(node, PROP_HEIGHT, &v) && v > 0) box->Height = v;
    else if (!fresh) box->ClearValue(FrameworkElement::HeightProperty);
    double least = (prop_number(node, RK_MIN_WIDTH, &v) && v > 0) ? v : 0;
    if (!fresh || least > 0) box->MinWidth = least;
    least = (prop_number(node, RK_MIN_HEIGHT, &v) && v > 0) ? v : 0;
    if (!fresh || least > 0) box->MinHeight = least;
    /* the text's own opacity is the box's */
    double opacity = prop_number(node, PROP_OPACITY, &v) ? v : 1.0;
    if (opacity != 1.0) tb->Opacity = 1.0;
    if (!fresh || opacity != 1.0) box->Opacity = opacity;
    HorizontalAlignment ha = HorizontalAlignment::Left;
    if (prop_is(node, RK_TEXT_ALIGN, "center")) ha = HorizontalAlignment::Center;
    else if (prop_is(node, RK_TEXT_ALIGN, "end") || prop_is(node, RK_TEXT_ALIGN, "right"))
        ha = HorizontalAlignment::Right;
    tb->HorizontalAlignment = ha;
}

/* ---- How round corners are (a setting) ----
 * None at all, less, as Discord draws them, or more.  With less or more,
 * a view drawn as a circle or a pill (a radius of half its size or
 * beyond) stays one: an avatar with its corners merely clipped would be
 * neither shape.  With none, everything is square. */
static double corner(double r, const ViewNode *node)
{
    int mode = phx_setting_rounding();
    if (mode == 3) return 0;                /* none: everything square */
    if (mode == 1 || !(r > 0)) return r;
    if (r >= 1000) return r;
    double w = 0, h = 0;
    bool sized_w = prop_number(node, PROP_WIDTH, &w) && w > 0;
    bool sized_h = prop_number(node, PROP_HEIGHT, &h) && h > 0;
    if (sized_w || sized_h) {
        double least = sized_w && sized_h ? (w < h ? w : h) : sized_w ? w : h;
        if (r >= least / 2 - 0.5) return r;
    }
    return r * (mode == 0 ? 0.4 : 1.6);
}

/* fresh: the Border is new, and what XAML already has is not set. */
static void apply_view(Border^ border, const ViewNode *node, bool fresh)
{
    double v;
    CornerRadius cr;
    double radius = (prop_number(node, RK_RADIUS, &v) && v > 0) ? corner(v, node) : 0;
    cr.TopLeft     = (prop_number(node, RK_RADIUS_TL, &v) && v > 0) ? corner(v, node) : radius;
    cr.TopRight    = (prop_number(node, RK_RADIUS_TR, &v) && v > 0) ? corner(v, node) : radius;
    cr.BottomRight = (prop_number(node, RK_RADIUS_BR, &v) && v > 0) ? corner(v, node) : radius;
    cr.BottomLeft  = (prop_number(node, RK_RADIUS_BL, &v) && v > 0) ? corner(v, node) : radius;
    if (!fresh || cr.TopLeft > 0 || cr.TopRight > 0 || cr.BottomRight > 0 || cr.BottomLeft > 0)
        border->CornerRadius = cr;
    double least = (prop_number(node, RK_MIN_HEIGHT, &v) && v > 0) ? v : 0;
    if (!fresh || least > 0) border->MinHeight = least;
    least = (prop_number(node, RK_MIN_WIDTH, &v) && v > 0) ? v : 0;
    if (!fresh || least > 0) border->MinWidth = least;
    if (prop_number(node, RK_MAX_WIDTH, &v) && v > 0) border->MaxWidth = v;
    else if (!fresh) border->ClearValue(FrameworkElement::MaxWidthProperty);
    if (prop_number(node, RK_MAX_HEIGHT, &v) && v > 0) border->MaxHeight = v;
    else if (!fresh) border->ClearValue(FrameworkElement::MaxHeightProperty);

    /* Android draws the border over the edge of the background, inside the
       view's bounds; XAML's takes room from the content, so the padding
       gives that room back */
    double bw = (prop_number(node, PROP_BORDER_WIDTH, &v) && v > 0) ? v : 0;
    SolidColorBrush^ bc = bw > 0 ? prop_brush(node, PROP_BORDER_COLOR) : nullptr;
    if (!bc) bw = 0;
    if (!fresh || bc) {
        border->BorderBrush = bc;
        border->BorderThickness = Thickness(bw);
    }

    /* a pressable panel needs a brush to be hit-testable */
    SolidColorBrush^ bg = prop_brush(node, PROP_BACKGROUND);
    if (!bg && node_pressable(node))
        bg = plain_brush(0);
    if (!fresh || bg) border->Background = bg;
    Thickness pad = get_thickness(node, PROP_PADDING);
    pad.Left = pad.Left > bw ? pad.Left - bw : 0;
    pad.Top = pad.Top > bw ? pad.Top - bw : 0;
    pad.Right = pad.Right > bw ? pad.Right - bw : 0;
    pad.Bottom = pad.Bottom > bw ? pad.Bottom - bw : 0;
    if (!fresh || pad.Left > 0 || pad.Top > 0 || pad.Right > 0 || pad.Bottom > 0)
        border->Padding = pad;

    /* nought is a size too: a clipped box of no size hides what is in it
       (the icon a server folder shows only while it is being opened) */
    if (prop_number(node, PROP_WIDTH, &v) && v >= 0) border->Width = v;
    else if (!fresh) border->ClearValue(FrameworkElement::WidthProperty);
    if (prop_number(node, PROP_HEIGHT, &v) && v >= 0) border->Height = v;
    else if (!fresh) border->ClearValue(FrameworkElement::HeightProperty);
    double opacity = prop_number(node, PROP_OPACITY, &v) ? v : 1.0;
    if (!fresh || opacity != 1.0) border->Opacity = opacity;
}

/* ---- A view that is its panel ----
 * A view, a stack or a flow was a Border (corners, border, background,
 * padding) holding the panel that lays its children out: two elements a
 * node, each made, entered into the page, measured, arranged and at last
 * freed by XAML.  Four in five of the containers of a Discord screen have
 * neither round corners nor a border, and a panel can paint a background
 * and keep a padding itself: such a node is the panel alone (flat).  A node
 * that comes to need the Border (its props change, or the motion engine
 * writes a radius or a border colour to it) is made again with one; its
 * children are moved over, not remade. */
static bool wants_border(const ViewNode *node)
{
    double v;
    for (int32_t i = 0; i < node->prop_count; i++) {
        uint16_t k = node->props[i].key;
        if (k >= RK_RADIUS && k <= RK_RADIUS_TR) return true;      /* 388..392 */
    }
    if (prop_number(node, PROP_BORDER_WIDTH, &v) && v > 0) return true;
    const VtMotion *m = view_tree_node_motion(node);
    if (m && (m->has & ((1u << 9) | (1u << 10)))) return true;       /* radius, border colour */
    return false;
}

static bool az_flat(const ViewNode *node, viewkind_t vk)
{
    if (vk != PVK_VIEW && vk != PVK_STACK && vk != PVK_FLOW) return false;
    /* a childless view stays a bare Border, which is cheaper still; one
       that pans keeps the element its touch handling was proved on */
    if (node->nchildren <= 0) return false;
    for (int32_t i = 0; i < node->prop_count; i++)
        if (node->props[i].key == 734 || node->props[i].key == 738) return false;   /* panWorklet, pinchWorklet */
    return !wants_border(node);
}

/* The padding of a flat view: its prop, with what the motion engine drives. */
static void flat_padding(const ViewNode *node, float pad[4])
{
    Thickness t = get_thickness(node, PROP_PADDING);
    const VtMotion *m = view_tree_node_motion(node);
    if (m) {
        float f;
        if ((m->has >> 27) & 1) { memcpy(&f, &m->bits[27], 4); if (f == f) t.Top = f > 0 ? f : 0; }
        if ((m->has >> 17) & 1) { memcpy(&f, &m->bits[17], 4); if (f == f) t.Bottom = f > 0 ? f : 0; }
    }
    pad[0] = (float)t.Left; pad[1] = (float)t.Top; pad[2] = (float)t.Right; pad[3] = (float)t.Bottom;
}

static void flat_set_padding(Phoenicia::AzPanel^ p, const ViewNode *node)
{
    float pad[4];
    flat_padding(node, pad);
    if (pad[0] == p->pad[0] && pad[1] == p->pad[1] && pad[2] == p->pad[2] && pad[3] == p->pad[3]) return;
    p->pad[0] = pad[0]; p->pad[1] = pad[1]; p->pad[2] = pad[2]; p->pad[3] = pad[3];
    p->Changed();
}

/* apply_view for a flat view.  fresh: the panel is new, and what XAML
   already has is not set. */
static void apply_view_flat(Phoenicia::AzPanel^ p, const ViewNode *node, bool fresh)
{
    double v;
    double least = (prop_number(node, RK_MIN_HEIGHT, &v) && v > 0) ? v : 0;
    if (!fresh || least > 0) p->MinHeight = least;
    least = (prop_number(node, RK_MIN_WIDTH, &v) && v > 0) ? v : 0;
    if (!fresh || least > 0) p->MinWidth = least;
    if (prop_number(node, RK_MAX_WIDTH, &v) && v > 0) p->MaxWidth = v;
    else if (!fresh) p->ClearValue(FrameworkElement::MaxWidthProperty);
    if (prop_number(node, RK_MAX_HEIGHT, &v) && v > 0) p->MaxHeight = v;
    else if (!fresh) p->ClearValue(FrameworkElement::MaxHeightProperty);

    /* a pressable panel needs a brush to be hit-testable */
    SolidColorBrush^ bg = prop_brush(node, PROP_BACKGROUND);
    if (!bg && node_pressable(node))
        bg = plain_brush(0);
    if (!fresh || bg) p->Background = bg;
    flat_set_padding(p, node);

    if (prop_number(node, PROP_WIDTH, &v) && v >= 0) p->Width = v;
    else if (!fresh) p->ClearValue(FrameworkElement::WidthProperty);
    if (prop_number(node, PROP_HEIGHT, &v) && v >= 0) p->Height = v;
    else if (!fresh) p->ClearValue(FrameworkElement::HeightProperty);
    double opacity = prop_number(node, PROP_OPACITY, &v) ? v : 1.0;
    if (!fresh || opacity != 1.0) p->Opacity = opacity;
}

static void apply_panel_bg(Panel^ panel, const ViewNode *node)
{
    SolidColorBrush^ bg = prop_brush(node, PROP_BACKGROUND);
    if (!bg && node_pressable(node))
        bg = plain_brush(0);
    panel->Background = bg;
}

/* Screen pixels per dp (2.0 on a 768x1280 phone). */
static double view_scale(void)
{
    static double s_scale = 0;
    if (s_scale <= 0) {
        try {
            s_scale = Windows::Graphics::Display::DisplayInformation::GetForCurrentView()
                          ->RawPixelsPerViewPixel;
        } catch (...) { }
        if (s_scale <= 0) s_scale = 1;
    }
    return s_scale;
}

static bool res_into(Border^ box, const char *src, bool has_tint, uint32_t tint,
                     bool nat_w, bool nat_h);

/* ---- The phone's own emoji (a setting) ----
 * An emoji the guest draws as a picture (emoji://<codepoints>) can be a
 * glyph of the phone's emoji font instead of Discord's Twemoji picture.
 * The phone's font is from 2014 and has a fraction of today's emoji, so
 * the font itself is asked, through DirectWrite, whether it has the
 * glyph; sequences (flags, skin tones, joined people) are left to
 * Twemoji, which draws them as one picture. */
#pragma comment(lib, "dwrite.lib")

static Microsoft::WRL::ComPtr<IDWriteFontFace> s_face;     /* the phone's emoji font */
static const wchar_t *s_family = L"Segoe UI Emoji";

static bool phone_font_has(uint32_t codepoint)
{
    static bool s_tried;
    if (!s_tried) {
        s_tried = true;
        Microsoft::WRL::ComPtr<IDWriteFactory> factory;
        Microsoft::WRL::ComPtr<IDWriteFontCollection> fonts;
        HRESULT hr = DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory),
                                         reinterpret_cast<IUnknown **>(factory.GetAddressOf()));
        if (SUCCEEDED(hr)) hr = factory->GetSystemFontCollection(&fonts, FALSE);
        /* the emoji font by its name on the phone, then by the desktop's,
           then the symbol font, which has the older emoji in one colour */
        static const wchar_t *const names[] = { L"Segoe WP Emoji", L"Segoe UI Emoji", L"Segoe UI Symbol" };
        for (int i = 0; SUCCEEDED(hr) && !s_face && i < 3; i++) {
            Microsoft::WRL::ComPtr<IDWriteFontFamily> family;
            Microsoft::WRL::ComPtr<IDWriteFont> font;
            UINT32 index = 0;
            BOOL exists = FALSE;
            if (SUCCEEDED(fonts->FindFamilyName(names[i], &index, &exists)) && exists &&
                SUCCEEDED(fonts->GetFontFamily(index, &family)) &&
                SUCCEEDED(family->GetFirstMatchingFont(DWRITE_FONT_WEIGHT_NORMAL, DWRITE_FONT_STRETCH_NORMAL,
                                                       DWRITE_FONT_STYLE_NORMAL, &font)) &&
                SUCCEEDED(font->CreateFontFace(&s_face)))
                s_family = names[i];
        }
        char lb[200];
        _snprintf(lb, sizeof(lb), s_face ? "[azimuth] emoji glyphs come from %ls" :
                  "[azimuth] no emoji font found (hr=%08x, %u font families): Twemoji throughout",
                  s_face ? (const void *)s_family : (const void *)(uintptr_t)(unsigned)hr,
                  fonts ? fonts->GetFontFamilyCount() : 0);
        lb[sizeof(lb) - 1] = 0;
        host_log(lb);
    }
    if (!s_face) return false;
    UINT16 glyph = 0;
    return SUCCEEDED(s_face->GetGlyphIndices(&codepoint, 1, &glyph)) && glyph != 0;
}

/* The text of emoji://<name> if the phone can draw it: one code point,
   with or without the emoji variation selector. */
static bool phone_emoji(const char *name, std::wstring *text)
{
    char *end = NULL;
    unsigned long cp = strtoul(name, &end, 16);
    if (end == name || cp == 0 || cp > 0x10FFFF) return false;
    if (*end && _stricmp(end, "-fe0f") != 0) return false;
    if (!phone_font_has((uint32_t)cp)) return false;
    text->clear();
    if (cp >= 0x10000) {
        cp -= 0x10000;
        text->push_back((wchar_t)(0xD800 + (cp >> 10)));
        text->push_back((wchar_t)(0xDC00 + (cp & 0x3FF)));
    } else {
        text->push_back((wchar_t)cp);
    }
    return true;
}

/* A node's res:// or emoji:// source, in the node's tint. */
static bool apply_res_image(Border^ box, const ViewNode *node, const char *src,
                            bool nat_w, bool nat_h)
{
    bool has_tint = false;
    uint32_t tint = 0;
    for (int32_t i = 0; i < node->prop_count; i++) {
        const VtProp *p = &node->props[i];
        if (p->key != RK_TINT) continue;
        if (p->tag == WV_I32) { tint = (uint32_t)p->v.i32; has_tint = true; }
        else if (p->tag == WV_I64) { tint = (uint32_t)p->v.i64; has_tint = true; }
        break;
    }
    return res_into(box, src, has_tint, tint, nat_w, nat_h);
}

/* The phone has no WebP decoder, and Discord asks its CDN for WebP.  The
   CDN serves the same picture as PNG under the other extension, and its
   media proxy takes a format parameter. */
static std::string decodable_url(const char *src)
{
    std::string url(src);
    if (url.find("discordapp.") == std::string::npos && url.find("discord.com") == std::string::npos)
        return url;
    size_t q = url.find('?');
    size_t path_end = q == std::string::npos ? url.size() : q;
    if (path_end >= 5 && url.compare(path_end - 5, 5, ".webp") == 0)
        url.replace(path_end - 5, 5, ".png");
    size_t f = url.find("format=webp");
    if (f != std::string::npos)
        url.replace(f, 11, "format=png");
    return url;
}

/* ---- Discord's own drawables: res://<name> and emoji://<codepoints> ----
 * PNG files in the store the setup page fills (apk_assets.h).  A drawable
 * with a tint is an alpha mask painted in that colour, as Android's
 * ImageView tint (SRC_IN); XAML has no such thing, so the pixels are
 * recoloured once per (file, tint) and the bitmap is shared by every
 * image that shows it. */

/* ---- How much to keep ----
 * A phone with 512 MB lets an app have 185 MB, one with 2 GB 825 MB, and
 * the guest alone is 150 MB.  The picture caches are sized by that limit,
 * and let go altogether when the app comes near it (memory_watch). */
static unsigned mem_limit_mb(void)
{
    static unsigned mb;
    static bool asked;
    if (!asked) {
        asked = true;
        try { mb = (unsigned)(Windows::System::MemoryManager::AppMemoryUsageLimit >> 20); } catch (...) { }
    }
    return mb;
}

static size_t kept(unsigned per_mb_x100, size_t least, size_t most)
{
    unsigned mb = mem_limit_mb();
    if (!mb) return most;
    size_t n = (size_t)mb * per_mb_x100 / 100;
    return n < least ? least : n > most ? most : n;
}

static size_t pics_kept(void)   { return kept(50, 80, 400); }      /* pictures from the web: 92 of 185 MB */
static size_t res_kept(void)    { return kept(200, 300, 1500); }    /* drawables and emoji, some 20 KB each */
static size_t thumbs_kept(void) { return kept(20, 32, 160); }       /* the phone's own pictures */

struct ResWaiter {
    Platform::WeakReference box;
    bool nat_w, nat_h;          /* take the width / height from the bitmap */
};
static std::map<std::string, Imaging::WriteableBitmap^> s_res_cache;   /* null: could not be loaded */
static std::map<std::string, std::vector<ResWaiter>> s_res_waiting;

static uint8_t *buffer_bytes(Windows::Storage::Streams::IBuffer^ buf)
{
    Microsoft::WRL::ComPtr<Windows::Storage::Streams::IBufferByteAccess> access;
    uint8_t *bytes = nullptr;
    if (buf && SUCCEEDED(reinterpret_cast<IInspectable *>(buf)->QueryInterface(IID_PPV_ARGS(&access))))
        access->Buffer(&bytes);
    return bytes;
}

static void res_show(Border^ box, Imaging::WriteableBitmap^ bmp, bool nat_w, bool nat_h)
{
    auto brush = dynamic_cast<ImageBrush^>(box->Background);
    if (!brush || !bmp) return;
    brush->ImageSource = bmp;
    if (nat_w) box->Width = bmp->PixelWidth / view_scale();
    if (nat_h) box->Height = bmp->PixelHeight / view_scale();
}

static void res_loaded(const std::string &key, Imaging::WriteableBitmap^ bmp)
{
    if (s_res_cache.size() >= res_kept()) s_res_cache.clear();     /* what is shown stays with its brush */
    s_res_cache[key] = bmp;
    ui_busy();
    auto it = s_res_waiting.find(key);
    if (it == s_res_waiting.end()) return;
    String^ tag = to_pstr(key.c_str());
    for (size_t i = 0; i < it->second.size(); i++) {
        auto box = it->second[i].box.Resolve<Border>();
        /* still showing this drawable? */
        if (!box || String::CompareOrdinal(dynamic_cast<String^>(box->Tag), tag) != 0) continue;
        res_show(box, bmp, it->second[i].nat_w, it->second[i].nat_h);
    }
    s_res_waiting.erase(it);
}

/* The file is read, decoded and tinted on a worker: each of those calls
   goes to the system's image decoder in another process, and made from
   the UI thread (as the continuations of a task begun there are) they held
   it up for most of a slow frame.  Only the bitmap itself, which has to be
   made on the UI thread, is. */
static void res_load(const std::string &key, const std::string &path, bool has_tint, uint32_t tint)
{
    using namespace Windows::Storage;
    using namespace Windows::Storage::Streams;
    namespace gi = Windows::Graphics::Imaging;
    if (!s_root_panel) return;
    auto dispatcher = s_root_panel->Dispatcher;
    Windows::System::Threading::ThreadPool::RunAsync(
        ref new Windows::System::Threading::WorkItemHandler(
            [key, path, has_tint, tint, dispatcher](Windows::Foundation::IAsyncAction^) {
        Platform::Array<unsigned char>^ px = nullptr;
        unsigned w = 0, h = 0;
        try {
            /* the store's files are plain PNGs, decoded here (apk_assets.c);
               the system's decoder, four calls through other threads and
               another process, only for what that does not take */
            uint8_t *own = nullptr;
            if (apk_assets_decode_png(path.c_str(), &own, &w, &h)) {
                px = ref new Platform::Array<unsigned char>(own, w * h * 4);
                free(own);
            } else {
                auto f = concurrency::create_task(StorageFile::GetFileFromPathAsync(to_pstr(path.c_str()))).get();
                auto stream = concurrency::create_task(f->OpenAsync(FileAccessMode::Read)).get();
                auto dec = concurrency::create_task(gi::BitmapDecoder::CreateAsync(stream)).get();
                w = dec->PixelWidth;
                h = dec->PixelHeight;
                auto data = concurrency::create_task(dec->GetPixelDataAsync(
                    gi::BitmapPixelFormat::Bgra8, gi::BitmapAlphaMode::Premultiplied,
                    ref new gi::BitmapTransform(),
                    gi::ExifOrientationMode::IgnoreExifOrientation,
                    gi::ColorManagementMode::DoNotColorManage)).get();
                px = data->DetachPixelData();
            }
            unsigned count = w * h;
            if (!w || !h || w > 2048 || h > 2048 || !px || px->Length < count * 4) {
                px = nullptr;
            } else if (has_tint) {
                unsigned ta = (tint >> 24) & 0xFF, tr = (tint >> 16) & 0xFF,
                         tg = (tint >> 8) & 0xFF, tb = tint & 0xFF;
                uint8_t *d = px->Data;
                for (unsigned i = 0; i < count; i++) {
                    unsigned a = d[i * 4 + 3] * ta / 255;       /* premultiplied BGRA */
                    d[i * 4 + 0] = (uint8_t)(tb * a / 255);
                    d[i * 4 + 1] = (uint8_t)(tg * a / 255);
                    d[i * 4 + 2] = (uint8_t)(tr * a / 255);
                    d[i * 4 + 3] = (uint8_t)a;
                }
            }
        } catch (...) {
            px = nullptr;
        }
        dispatcher->RunAsync(Windows::UI::Core::CoreDispatcherPriority::Normal,
            ref new Windows::UI::Core::DispatchedHandler([key, px, w, h]() {
                Imaging::WriteableBitmap^ bmp = nullptr;
                try {
                    if (px) {
                        bmp = ref new Imaging::WriteableBitmap((int)w, (int)h);
                        uint8_t *dst = buffer_bytes(bmp->PixelBuffer);
                        if (dst) { memcpy(dst, px->Data, w * h * 4); bmp->Invalidate(); }
                        else bmp = nullptr;
                    }
                } catch (...) {
                    bmp = nullptr;
                }
                if (!bmp) {
                    char lb[200];
                    _snprintf(lb, sizeof(lb), "[azimuth] drawable not loaded: %.150s", key.c_str());
                    lb[sizeof(lb) - 1] = 0;
                    host_log(lb);
                }
                try { res_loaded(key, bmp); } catch (...) { }
            }));
    }),
    /* behind the guest and everything else that is not a picture: an icon
       may come a moment later, the screen it is on may not */
    Windows::System::Threading::WorkItemPriority::Low);
}

/* Drawables the store does not hold.  It holds bitmaps only, and some of
   Discord's icons are Android vector drawables; the few that matter are
   drawn here from their outlines, in a 24 x 24 box as theirs.  The shape
   is the image's child, filled with the tint. */
static const struct { const char *name; const wchar_t *data; } k_vectors[] = {
    { "ic_circle_fill",  L"M12,0 A12,12 0 1 1 11.99,0 Z" },
    /* the arrow of swipe to reply */
    { "ic_swipe_reply",  L"M10,9 V5 L3,12 L10,19 V14.9 C15,14.9 18.5,16.5 21,20 C20,15 17,10 10,9 Z" },
};

static Shapes::Path^ vector_of(Border^ box)
{
    auto vb = dynamic_cast<Viewbox^>(box->Child);
    auto canvas = vb ? dynamic_cast<Canvas^>(vb->Child) : nullptr;
    return canvas && canvas->Children->Size ? dynamic_cast<Shapes::Path^>(canvas->Children->GetAt(0)) : nullptr;
}

static void res_missing(Border^ box, const char *src, bool has_tint, uint32_t tint)
{
    static std::set<std::string> s_told;
    const wchar_t *data = nullptr;
    if (strncmp(src, "res://", 6) == 0)
        for (size_t i = 0; i < sizeof(k_vectors) / sizeof(k_vectors[0]); i++)
            if (strcmp(src + 6, k_vectors[i].name) == 0) data = k_vectors[i].data;
    if (!data) {
        if (s_told.size() < 200 && s_told.insert(src).second) {
            char lb[200];
            _snprintf(lb, sizeof(lb), "[azimuth] drawable not in the store: %.150s", src);
            lb[sizeof(lb) - 1] = 0;
            host_log(lb);
        }
        return;
    }
    try {
        std::wstring xaml =
            L"<Viewbox xmlns='http://schemas.microsoft.com/winfx/2006/xaml/presentation' Stretch='Uniform'>"
            L"<Canvas Width='24' Height='24'><Path Data='";
        xaml += data;
        xaml += L"'/></Canvas></Viewbox>";
        auto vb = safe_cast<Viewbox^>(Windows::UI::Xaml::Markup::XamlReader::Load(ref new String(xaml.c_str())));
        box->Child = vb;
        if (auto path = vector_of(box)) path->Fill = brush_argb(has_tint ? tint : 0xFFFFFFFFu);
    } catch (...) {
        host_log("[azimuth] vector drawable not made");
    }
}

/* Shows a res:// or emoji:// source in the image's brush.  Returns false
   if src is neither. */
static bool res_into(Border^ box, const char *src, bool has_tint, uint32_t tint,
                     bool nat_w, bool nat_h)
{
    char path[600];
    float w_dp = 0, h_dp = 0;
    path[0] = 0;
    if (strncmp(src, "res://", 6) == 0) {
        apk_assets_resolve_drawable(src + 6, path, sizeof(path), &w_dp, &h_dp);
    } else if (strncmp(src, "emoji://", 8) == 0) {
        const char *root = apk_assets_root();
        if (root[0] && strlen(src + 8) < 80 && !strpbrk(src + 8, "/\\.:"))
            _snprintf(path, sizeof(path), "%s\\assets\\emoji-%s.png", root, src + 8);
        path[sizeof(path) - 1] = 0;
    } else {
        return false;
    }

    if (has_tint) tint = themed(tint);

    char tail[24];
    _snprintf(tail, sizeof(tail), has_tint ? "|%08x" : "|", (unsigned)tint);
    tail[sizeof(tail) - 1] = 0;
    std::string key = std::string(path[0] ? path : src) + tail;
    String^ tag = to_pstr(key.c_str());
    if (String::CompareOrdinal(dynamic_cast<String^>(box->Tag), tag) == 0)
        return true;
    box->Tag = tag;
    auto brush = dynamic_cast<ImageBrush^>(box->Background);
    if (brush) brush->ImageSource = nullptr;

    /* the size the guest's tables give it, until the bitmap says otherwise */
    if (nat_w) box->Width = w_dp > 0 ? w_dp : 0;
    if (nat_h) box->Height = h_dp > 0 ? h_dp : 0;
    if (nat_w && w_dp > 0) nat_w = false;
    if (nat_h && h_dp > 0) nat_h = false;
    if (box->Child) box->Child = nullptr;
    if (!path[0]) {         /* not in the store */
        res_missing(box, src, has_tint, tint);
        return true;
    }

    auto hit = s_res_cache.find(key);
    if (hit != s_res_cache.end()) {
        res_show(box, hit->second, nat_w, nat_h);
        return true;
    }
    ResWaiter waiter;
    waiter.box = Platform::WeakReference(box);
    waiter.nat_w = nat_w;
    waiter.nat_h = nat_h;
    auto &list = s_res_waiting[key];
    list.push_back(waiter);
    if (list.size() == 1)
        res_load(key, path, has_tint, tint);
    return true;
}

/* ---- Pictures from the phone: picked://<handle> ----
 * The system's own thumbnail of the file behind a MediaPicker handle
 * (wp_media.h).  A grid of them is heavy for the phone.  Measured on the
 * Lumia 1020: a thumbnail at the size of a grid tile (about 360 px asked
 * for) took half a second, three at a time, since the phone has to open
 * the photo to make one that large.  So a tile is filled twice:
 *  - first with the thumbnail the phone's own picture grids show, at the
 *    size it keeps them in (190 px wide), which it mostly has ready;
 *  - then, once every tile waiting has had that, with one at the tile's
 *    real size, one picture at a time, for the tiles still on screen.
 * A picture that is not a grid tile, and a tile for which the phone has
 * no such thumbnail, is asked for whole, in its own shape, as before.
 * Only a few are being made at a time, in the order they were asked for,
 * and one whose cell has gone or shows another picture by its turn is not
 * made at all.  Those made are kept, so a cell that scrolls back has its
 * picture at once.  All of it runs on the UI thread. */

struct ThumbWait {
    std::string handle;
    unsigned    px;
    unsigned    sharp_px;       /* the tile's real size, to follow a quick one; 0 for none */
    bool        plain;          /* the whole picture, in its own shape */
    bool        later;          /* the second filling */
    Platform::WeakReference box;
    String^     tag;
    ULONGLONG   asked;
};
static std::map<std::string, Imaging::BitmapImage^> s_thumbs;
static std::deque<std::string> s_thumb_keys;        /* of s_thumbs, oldest first */
static std::deque<ThumbWait>   s_thumb_queue;
static std::deque<ThumbWait>   s_thumb_later;       /* second fillings, when the queue is empty */
static int s_thumb_busy;
/* since the queues were last empty, for the log: how many of each kind,
   and how long they took in all */
static int s_thumb_made[3];
static ULONGLONG s_thumb_ms[3], s_thumb_since;
#define THUMBS_AT_ONCE 3
/* (how many are kept: thumbs_kept(); about 100 KB a quick one, 250 KB a sharp one) */
#define THUMB_QUICK_PX 190      /* what the phone keeps for its own grids */

static std::string thumb_key(const std::string &handle, unsigned px)
{
    char tail[16];
    _snprintf(tail, sizeof(tail), "|%u", px);
    tail[sizeof(tail) - 1] = 0;
    return handle + tail;
}

static void thumb_show(const ThumbWait &w, Imaging::BitmapImage^ bmp)
{
    auto box = w.box.Resolve<Border>();
    /* still there, and still showing this picture? */
    if (!box || String::CompareOrdinal(dynamic_cast<String^>(box->Tag), w.tag) != 0) return;
    if (auto brush = dynamic_cast<ImageBrush^>(box->Background)) brush->ImageSource = bmp;
}

static void thumb_keep(const std::string &key, Imaging::BitmapImage^ bmp)
{
    if (s_thumbs.find(key) == s_thumbs.end()) s_thumb_keys.push_back(key);
    s_thumbs[key] = bmp;
    while (s_thumb_keys.size() > thumbs_kept()) {
        s_thumbs.erase(s_thumb_keys.front());
        s_thumb_keys.pop_front();
    }
}

static void thumb_pump(void);

static void thumb_report(void)
{
    if (s_thumb_busy != 0 || !s_thumb_queue.empty() || !s_thumb_later.empty()) return;
    int all = s_thumb_made[0] + s_thumb_made[1] + s_thumb_made[2];
    if (all == 0) return;
    char lb[220];
    _snprintf(lb, sizeof(lb),
              "[media] thumbnails in %u ms: %d quick (%u ms each), %d sharp (%u ms each), %d whole pictures (%u ms each)",
              (unsigned)(GetTickCount64() - s_thumb_since),
              s_thumb_made[0], s_thumb_made[0] ? (unsigned)(s_thumb_ms[0] / s_thumb_made[0]) : 0,
              s_thumb_made[1], s_thumb_made[1] ? (unsigned)(s_thumb_ms[1] / s_thumb_made[1]) : 0,
              s_thumb_made[2], s_thumb_made[2] ? (unsigned)(s_thumb_ms[2] / s_thumb_made[2]) : 0);
    lb[sizeof(lb) - 1] = 0;
    host_log(lb);
    for (int k = 0; k < 3; k++) { s_thumb_made[k] = 0; s_thumb_ms[k] = 0; }
}

/* Ask the phone for one thumbnail.  False if it was not asked for after all. */
static bool thumb_start(const ThumbWait &w)
{
    auto box = w.box.Resolve<Border>();
    if (!box || String::CompareOrdinal(dynamic_cast<String^>(box->Tag), w.tag) != 0)
        return false;                   /* scrolled away since it was asked for */
    std::string key = thumb_key(w.handle, w.px);
    auto hit = s_thumbs.find(key);
    if (hit != s_thumbs.end()) {        /* made for another cell in the meantime */
        thumb_show(w, hit->second);
        return false;
    }
    auto file = wp_media_storage_file(w.handle.c_str());
    if (!file) return false;
    Windows::Foundation::IAsyncOperation<Windows::Storage::FileProperties::StorageItemThumbnail^>^ asked = nullptr;
    try {
        if (w.plain)
            asked = file->GetThumbnailAsync(Windows::Storage::FileProperties::ThumbnailMode::SingleItem, w.px);
        else
            /* "resize": at the size asked for, not that size times the
               screen's scale, which is what the phone does unasked */
            asked = file->GetThumbnailAsync(Windows::Storage::FileProperties::ThumbnailMode::PicturesView, w.px,
                                            Windows::Storage::FileProperties::ThumbnailOptions::ResizeThumbnail);
    } catch (...) {
        asked = nullptr;
    }
    if (asked == nullptr) return false;
    s_thumb_busy++;
    ThumbWait job = w;
    job.asked = GetTickCount64();
    concurrency::create_task(asked)
    .then([job, key](concurrency::task<Windows::Storage::FileProperties::StorageItemThumbnail^> t) {
        s_thumb_busy--;
        bool made = false;
        try {
            auto thumb = t.get();
            /* an icon is what the phone gives when it has no picture of
               that kind for the file */
            if (thumb != nullptr && thumb->Size > 0 &&
                (job.plain || thumb->Type == Windows::Storage::FileProperties::ThumbnailType::Image)) {
                auto bmp = ref new Imaging::BitmapImage();
                bmp->SetSource(thumb);
                thumb_keep(key, bmp);
                thumb_show(job, bmp);
                made = true;
                int kind = job.plain ? 2 : job.later ? 1 : 0;
                s_thumb_made[kind]++;
                s_thumb_ms[kind] += GetTickCount64() - job.asked;
            }
        } catch (...) {
        }
        if (made && !job.plain && !job.later && job.sharp_px > job.px) {
            /* the quick one is up: a sharp one in its own time */
            ThumbWait again = job;
            again.px = job.sharp_px;
            again.sharp_px = 0;
            again.later = true;
            s_thumb_later.push_back(again);
        } else if (!made && !job.plain) {
            ThumbWait again = job;
            again.plain = true;
            again.later = false;
            again.px = job.sharp_px > job.px ? job.sharp_px : job.px;
            again.sharp_px = 0;
            s_thumb_queue.push_front(again);
        }
        thumb_pump();
        thumb_report();
    }, concurrency::task_continuation_context::use_current());
    return true;
}

static void thumb_pump(void)
{
    while (s_thumb_busy < THUMBS_AT_ONCE && !s_thumb_queue.empty()) {
        ThumbWait w = s_thumb_queue.front();
        s_thumb_queue.pop_front();
        thumb_start(w);
    }
    /* the second fillings: when nothing waits for its first, one at a time */
    while (s_thumb_busy == 0 && s_thumb_queue.empty() && !s_thumb_later.empty()) {
        ThumbWait w = s_thumb_later.front();
        s_thumb_later.pop_front();
        thumb_start(w);
    }
}

/* ---- Pictures from the web ----
 * Given a UriSource, XAML sets each download up on the UI thread through
 * the system's network broker (urlmon, RPC), and the stall watch found the
 * UI thread waiting there for much of a slow frame.  So a picture from the
 * web is fetched by HttpClient, whose work is off the UI thread, and
 * decoded with SetSourceAsync; and there is one BitmapImage per address
 * and decode size, shared by every brush that shows it (an avatar or an
 * emoji is on the screen many times over). */
struct WebPic { Imaging::BitmapImage^ bmp; ULONGLONG used; };
static std::map<std::string, WebPic> s_web_pics;

static void web_pics_trim(void)
{
    size_t most = pics_kept();
    if (s_web_pics.size() <= most) return;
    /* the least lately asked for go, a quarter of them; a brush that shows
       one keeps it */
    std::vector<std::pair<ULONGLONG, std::string> > by_age;
    for (auto it = s_web_pics.begin(); it != s_web_pics.end(); ++it)
        by_age.push_back(std::make_pair(it->second.used, it->first));
    std::sort(by_age.begin(), by_age.end());
    for (size_t i = 0; i < most / 4 + 1 && i < by_age.size(); i++) s_web_pics.erase(by_age[i].second);
}

/* The app is near what the phone allows it: everything kept only to be
   quick the next time goes.  What is on the screen stays, held by its
   brush. */
static void caches_let_go(void)
{
    s_web_pics.clear();
    s_res_cache.clear();
    s_thumbs.clear();
    s_thumb_keys.clear();
}

/* ---- Pictures wait for the screen they are on ----
 * A screen that opens asks for dozens of pictures in the pass that makes
 * it, and each fetch (the connection's cryptography, the copy, the decode)
 * ran at once on pool threads: while the UI thread made the screen and
 * XAML laid it out, they had the phone's other core and part of this one.
 * The fetches now wait in a queue.  After a pass that made a screen's
 * worth of elements they start two frames later, when the screen has been
 * laid out and drawn; six run at a time. */
struct PicJob {
    Windows::Web::Http::HttpClient^ http;
    Windows::Foundation::Uri^ uri;
    Imaging::BitmapImage^ bmp;
    int want_w, want_h;                 /* the width, else the height, it is shown at (0: its own) */
};
static std::deque<PicJob> s_pic_queue;
static int s_pic_busy;
static int s_pic_hold;                  /* frames still to wait before starting any */
static bool s_in_pass;                  /* a render pass is running */
static ULONGLONG s_pic_done_at;         /* when one last finished */
static ULONGLONG s_pic_waiting_since;   /* when the queue last began to fill */
#define PICS_WAIT_MS 300                /* the longest the pictures wait for passes that keep coming */
#define PICS_AT_ONCE 6
#define PICS_HOLD_FROM 20               /* elements made by a pass, for the pictures to wait */

static void pic_pump(void);

static void pic_done(void)
{
    if (s_pic_busy > 0) s_pic_busy--;
    s_pic_done_at = GetTickCount64();
    pic_pump();
}

/* A picture from the web that did not come: where from (no query: the
   media proxy's carries signed tokens), and what came back instead. */
static void pic_failed(Windows::Foundation::Uri^ uri, int status, const char *what, const char *how)
{
    static int s_said = 0;
    if (s_said >= 80) return;
    s_said++;
    std::string where;
    try { where = to_utf8(uri->Host) + to_utf8(uri->Path); } catch (...) { where = "?"; }
    if (where.size() > 110) where = where.substr(0, 60) + "..." + where.substr(where.size() - 40);
    char lb[300];
    _snprintf(lb, sizeof(lb), "[pic] %s: %s (status %d; %s)", how, where.c_str(), status, what && *what ? what : "nothing");
    lb[sizeof(lb) - 1] = 0;
    host_log(lb);
}

static Windows::Storage::Streams::InMemoryRandomAccessStream^ webp_shown(Windows::Storage::Streams::IBuffer^ buf,
                                                                         int want_w, int want_h,
                                                                         char *what, size_t what_size);

/* What XAML made of a WebP given it (a BitmapImage can take a source and
   fail only when it draws it): its size, or its error, for the first few. */
static void webp_told(const char *when, Imaging::BitmapImage^ bmp, const char *err)
{
    static int s_said;
    if (s_said >= 24) return;
    s_said++;
    char lb[200];
    _snprintf(lb, sizeof(lb), "[pic] WebP %s: XAML has it at %dx%d (asked for %dx%d)%s%s", when,
              bmp->PixelWidth, bmp->PixelHeight, bmp->DecodePixelWidth, bmp->DecodePixelHeight,
              err ? ": " : "", err ? err : "");
    lb[sizeof(lb) - 1] = 0;
    host_log(lb);
}

static void webp_watch(Imaging::BitmapImage^ bmp)
{
    bmp->ImageOpened += ref new RoutedEventHandler([bmp](Object^, RoutedEventArgs^) {
        webp_told("opened", bmp, nullptr);
    });
    bmp->ImageFailed += ref new ExceptionRoutedEventHandler([bmp](Object^, ExceptionRoutedEventArgs^ e) {
        std::string m;
        try { m = to_utf8(e->ErrorMessage); } catch (...) { m = "?"; }
        webp_told("failed", bmp, m.c_str());
    });
}

static void pic_start(const PicJob &job)
{
    auto http = job.http;
    auto uri = job.uri;
    auto bmp = job.bmp;
    int want_w = job.want_w, want_h = job.want_h;
    auto dispatcher = s_root_panel->Dispatcher;
    s_pic_busy++;
    /* the request and the copy into a stream on a worker; the UI
       thread only hands the stream to the bitmap */
    Windows::System::Threading::ThreadPool::RunAsync(
        ref new Windows::System::Threading::WorkItemHandler(
            [http, uri, bmp, want_w, want_h, dispatcher](Windows::Foundation::IAsyncAction^) {
        Windows::Storage::Streams::InMemoryRandomAccessStream^ ms = nullptr;
        /* what came back, for the log if it does not decode: the status,
           the type and the first bytes (the format's magic) */
        int status = 0;
        bool webp = false;
        char what[160];
        what[0] = 0;
        try {
            auto resp = concurrency::create_task(http->GetAsync(uri)).get();
            status = (int)resp->StatusCode;
            auto buf = concurrency::create_task(resp->Content->ReadAsBufferAsync()).get();
            {
                std::string ct;
                try {
                    auto h = resp->Content->Headers->ContentType;
                    if (h) ct = to_utf8(h->MediaType);
                } catch (...) { }
                unsigned char head[12] = { 0 };
                unsigned int nhead = buf->Length < 12 ? buf->Length : 12;
                if (nhead) {
                    auto rd = Windows::Storage::Streams::DataReader::FromBuffer(buf);
                    for (unsigned int i = 0; i < nhead; i++) head[i] = rd->ReadByte();
                }
                char hex[40];
                int at = 0;
                for (unsigned int i = 0; i < nhead && at < 36; i++)
                    at += _snprintf(hex + at, sizeof(hex) - at, "%02x", head[i]);
                hex[at] = 0;
                _snprintf(what, sizeof(what), "%s, %u bytes, %s", ct.empty() ? "no type" : ct.c_str(),
                          (unsigned)buf->Length, hex);
                what[sizeof(what) - 1] = 0;
            }
            uint8_t *bytes = buffer_bytes(buf);
            if (status < 400 && bytes && phx_is_webp(bytes, buf->Length)) {
                webp = true;
                ms = webp_shown(buf, want_w, want_h, what, sizeof(what));
            } else {
                ms = ref new Windows::Storage::Streams::InMemoryRandomAccessStream();
                concurrency::create_task(ms->WriteAsync(buf)).get();
                ms->Seek(0);
            }
        } catch (Platform::Exception ^e) {
            ms = nullptr;
            if (!what[0]) _snprintf(what, sizeof(what), "failed: hr=0x%08x", (unsigned)e->HResult);
        } catch (...) {
            ms = nullptr;
        }
        std::string say(what);
        dispatcher->RunAsync(Windows::UI::Core::CoreDispatcherPriority::Normal,
            ref new Windows::UI::Core::DispatchedHandler([bmp, ms, uri, status, say, webp]() {
                bool decoding = false;
                try {
                    if (ms) {
                        if (webp) {
                            /* already decoded at the size it is shown at, or
                               smaller: XAML would scale a small one up to
                               the width asked (a 96 x 73 sticker became
                               616 x 468, 40 times the memory) */
                            bmp->DecodePixelWidth = 0;
                            bmp->DecodePixelHeight = 0;
                            webp_watch(bmp);
                        }
                        concurrency::create_task(bmp->SetSourceAsync(ms)).then([bmp, uri, status, say, webp](concurrency::task<void> d) {
                            bool ok = true;
                            try { d.get(); } catch (...) { ok = false; }
                            if (webp) webp_told("taken", bmp, ok ? nullptr : "SetSourceAsync failed");
                            if (!ok || status >= 400) pic_failed(uri, status, say.c_str(), ok ? "refused" : "did not decode");
                            pic_done();
                        });
                        decoding = true;
                    } else {
                        pic_failed(uri, status, say.c_str(), "not fetched");
                        bmp->UriSource = uri;       /* the fetch failed: let XAML try it its own way */
                    }
                } catch (...) { }
                if (!decoding) pic_done();
            }));
    }), Windows::System::Threading::WorkItemPriority::Low);
}

/* WebP, which the phone does not decode: decoded here (webp_decode.c),
   straight into a BMP file, which the BitmapImage reads with a copy.  It
   stays one shared bitmap like every other picture.  Worker thread.  Null
   if it does not decode. */
struct BmpOut { Windows::Storage::Streams::Buffer^ buf; };

static uint8_t *bmp_alloc(void *ctx, size_t size)
{
    BmpOut *o = (BmpOut *)ctx;
    if (size > 0x7fffffff) return nullptr;
    try {
        o->buf = ref new Windows::Storage::Streams::Buffer((unsigned)size);
        o->buf->Length = (unsigned)size;
    } catch (...) {
        o->buf = nullptr;
        return nullptr;
    }
    return buffer_bytes(o->buf);
}

static Windows::Storage::Streams::InMemoryRandomAccessStream^ stream_of(Windows::Storage::Streams::IBuffer^ buf)
{
    auto ms = ref new Windows::Storage::Streams::InMemoryRandomAccessStream();
    concurrency::create_task(ms->WriteAsync(buf)).get();
    ms->Seek(0);
    return ms;
}

/* What the phone's BMP decoder makes of these BMPs, tried once, on a 1 x 2
   one (red over transparent), before the first WebP: 2 it reads them,
   alpha and all; 1 it reads them the right way up but loses the alpha; 0
   it does not read them right.  The pictures it would not show right go
   as PNG. */
static int bmp_reading(void)
{
    namespace gi = Windows::Graphics::Imaging;
    static volatile LONG s_known;               /* 0 not tried, else the answer + 1 */
    if (s_known) return (int)s_known - 1;
    int level = 0;
    char lb[160];
    lb[0] = 0;
    try {
        BmpOut o;
        uint8_t *p = bmp_alloc(&o, PHX_BMP_HEADER + 8);
        if (p) {
            phx_bmp_header(p, 1, 2);
            const uint8_t px[8] = { 0, 0, 255, 255,  0, 0, 0, 0 };
            memcpy(p + PHX_BMP_HEADER, px, 8);
            auto dec = concurrency::create_task(gi::BitmapDecoder::CreateAsync(stream_of(o.buf))).get();
            auto data = concurrency::create_task(dec->GetPixelDataAsync(gi::BitmapPixelFormat::Bgra8,
                gi::BitmapAlphaMode::Straight, ref new gi::BitmapTransform(),
                gi::ExifOrientationMode::IgnoreExifOrientation, gi::ColorManagementMode::DoNotColorManage)).get();
            auto got = data->DetachPixelData();
            if (got->Length >= 8) {
                if (got[2] == 255 && got[6] == 0) level = (got[3] == 255 && got[7] == 0) ? 2 : 1;
                _snprintf(lb, sizeof(lb), " (read back %02x%02x%02x%02x %02x%02x%02x%02x)",
                          got[0], got[1], got[2], got[3], got[4], got[5], got[6], got[7]);
            }
        }
    } catch (Platform::Exception ^e) {
        _snprintf(lb, sizeof(lb), " (hr=0x%08x)", (unsigned)e->HResult);
    } catch (...) { }
    lb[sizeof(lb) - 1] = 0;
    s_known = level + 1;
    char line[256];
    _snprintf(line, sizeof(line), "[pic] the phone's BMP decoder %s%s",
              level == 2 ? "reads ours, alpha and all: WebP pictures go to it as BMP"
              : level == 1 ? "loses alpha: WebP pictures with transparency go to it as PNG"
              : "does not read ours: WebP pictures go to it as PNG", lb);
    line[sizeof(line) - 1] = 0;
    host_log(line);
    return level;
}

static Windows::Storage::Streams::InMemoryRandomAccessStream^ webp_shown(Windows::Storage::Streams::IBuffer^ buf,
                                                                         int want_w, int want_h,
                                                                         char *what, size_t what_size)
{
    namespace gi = Windows::Graphics::Imaging;
    uint8_t *data = buffer_bytes(buf);
    size_t at = strlen(what);
    LARGE_INTEGER t0, t1, f;
    QueryPerformanceCounter(&t0);
    BmpOut o;
    int w = 0, h = 0, alpha = 0;
    size_t size = data ? phx_webp_decode_bmp(data, buf->Length, want_w, want_h, bmp_alloc, &o, &w, &h, &alpha) : 0;
    if (!size) {
        _snprintf(what + at, what_size - at, "; WebP, did not decode here");
        what[what_size - 1] = 0;
        return nullptr;
    }
    QueryPerformanceCounter(&t1);
    Windows::Storage::Streams::InMemoryRandomAccessStream^ ms = nullptr;
    const char *as = "BMP";
    try {
        int reads = bmp_reading();
        if (reads == 2 || (reads == 1 && !alpha)) {
            ms = stream_of(o.buf);
        } else {
            as = "PNG";
            ms = ref new Windows::Storage::Streams::InMemoryRandomAccessStream();
            auto enc = concurrency::create_task(gi::BitmapEncoder::CreateAsync(gi::BitmapEncoder::PngEncoderId, ms)).get();
            enc->SetPixelData(gi::BitmapPixelFormat::Bgra8, gi::BitmapAlphaMode::Straight, (unsigned)w, (unsigned)h, 96, 96,
                              Platform::ArrayReference<unsigned char>(buffer_bytes(o.buf) + PHX_BMP_HEADER,
                                                                      (unsigned)(w * h * 4)));
            concurrency::create_task(enc->FlushAsync()).get();
            ms->Seek(0);
        }
    } catch (...) {
        ms = nullptr;
        _snprintf(what + at, what_size - at, "; WebP %dx%d, not made a %s", w, h, as);
        what[what_size - 1] = 0;
    }
    o.buf = nullptr;
    /* how long the decode took, for the first few: libwebp's flags are
       chosen by it */
    static volatile LONG s_told;
    if (ms && InterlockedIncrement(&s_told) <= 12) {
        LARGE_INTEGER t2;
        QueryPerformanceCounter(&t2);
        QueryPerformanceFrequency(&f);
        char lb[160];
        _snprintf(lb, sizeof(lb), "[pic] WebP %ux%u%s from %u bytes: decoded here in %.1f ms, given as %s in %.1f ms",
                  (unsigned)w, (unsigned)h, alpha ? " (alpha)" : "", (unsigned)buf->Length,
                  (t1.QuadPart - t0.QuadPart) * 1000.0 / f.QuadPart, as,
                  (t2.QuadPart - t1.QuadPart) * 1000.0 / f.QuadPart);
        lb[sizeof(lb) - 1] = 0;
        host_log(lb);
    }
    return ms;
}

/* UI thread: start as many as may run. */
static void pic_pump(void)
{
    if (!s_root_panel || s_pic_hold > 0 || s_in_pass) return;
    /* one that never came back must not hold the rest up for ever */
    if (s_pic_busy >= PICS_AT_ONCE && !s_pic_queue.empty() && GetTickCount64() - s_pic_done_at > 20000) {
        s_pic_busy = 0;
        s_pic_done_at = GetTickCount64();
    }
    while (s_pic_busy < PICS_AT_ONCE && !s_pic_queue.empty()) {
        PicJob job = s_pic_queue.front();
        s_pic_queue.pop_front();
        pic_start(job);
    }
}

static Imaging::BitmapImage^ web_pic(const std::string &url, int dw, int dh)
{
    char sz[32];
    _snprintf(sz, sizeof(sz), "|%dx%d", dw, dh);
    sz[sizeof(sz) - 1] = 0;
    std::string key = url + sz;
    auto hit = s_web_pics.find(key);
    if (hit != s_web_pics.end()) {
        hit->second.used = GetTickCount64();
        return hit->second.bmp;
    }
    auto bmp = ref new Imaging::BitmapImage();
    if (dw > 0) bmp->DecodePixelWidth = dw;
    else if (dh > 0) bmp->DecodePixelHeight = dh;
    auto uri = ref new Windows::Foundation::Uri(to_pstr(url.c_str()));
    if ((url.compare(0, 7, "http://") == 0 || url.compare(0, 8, "https://") == 0) && s_root_panel) {
        static Windows::Web::Http::HttpClient^ s_http;
        if (!s_http) s_http = ref new Windows::Web::Http::HttpClient();
        PicJob job;
        job.http = s_http;
        job.uri = uri;
        job.bmp = bmp;
        job.want_w = dw;
        job.want_h = dh;
        if (s_pic_queue.empty()) {
            s_pic_waiting_since = GetTickCount64();
            if (s_pic_busy == 0) s_pic_done_at = s_pic_waiting_since;
        }
        s_pic_queue.push_back(job);
        pic_pump();             /* (not from inside a pass: when it is over) */
    } else {
        bmp->UriSource = uri;       /* the package's or the app's own files: no broker */
    }
    WebPic p;
    p.bmp = bmp;
    p.used = GetTickCount64();
    web_pics_trim();
    s_web_pics[key] = p;
    return bmp;
}

/* An image is a Border painted with an ImageBrush: the brush gives the
   fit modes, and the border's corner radius rounds it (avatars are
   radius 9999), which a bare Image cannot do on 8.1.
   Leyline: "fit" is FIT_CENTER, "stretch" FIT_XY, anything else (also
   absent) CENTER_CROP.  An absent width/height is the bitmap's own size,
   1 bitmap px = 1 screen px, and 0 until it has loaded. */
static void apply_image(Border^ box, const ViewNode *node, bool fresh)
{
    double v;
    bool has_w = prop_number(node, PROP_WIDTH, &v) && v >= 0;
    double w = has_w ? v : 0;
    bool has_h = prop_number(node, PROP_HEIGHT, &v) && v >= 0;
    double h = has_h ? v : 0;
    bool fill_w = prop_is(node, PROP_WIDTH, "fill");
    bool fill_h = prop_is(node, PROP_HEIGHT, "fill");

    /* fresh: the Border is new, and what XAML already has is not set */
    if (has_w) box->Width = w; else if (!fresh) box->ClearValue(FrameworkElement::WidthProperty);
    if (has_h) box->Height = h; else if (!fresh) box->ClearValue(FrameworkElement::HeightProperty);
    if (prop_number(node, RK_MAX_WIDTH, &v) && v > 0) box->MaxWidth = v;
    else if (!fresh) box->ClearValue(FrameworkElement::MaxWidthProperty);
    if (prop_number(node, RK_MAX_HEIGHT, &v) && v > 0) box->MaxHeight = v;
    else if (!fresh) box->ClearValue(FrameworkElement::MaxHeightProperty);

    CornerRadius cr;
    double all = 0;
    if (prop_number(node, RK_RADIUS, &v) && v > 0) {
        double least = has_w && has_h ? (w < h ? w : h) : has_w ? w : h;
        bool circle = v >= 1000 || (least > 0 && v >= least / 2 - 0.5);
        if (!circle) {
            all = corner(v, node);
        } else if (!phx_setting_avatars_follow()) {
            all = v;                        /* a round picture stays round */
        } else {
            /* as the corner setting has it: square, a rounded square, or
               the circle it was */
            int mode = phx_setting_rounding();
            all = mode == 3 ? 0 : mode == 0 && least > 0 ? least / 2 * 0.4 : v;
        }
    }
    cr.TopLeft     = (prop_number(node, RK_RADIUS_TL, &v) && v > 0) ? corner(v, node) : all;
    cr.TopRight    = (prop_number(node, RK_RADIUS_TR, &v) && v > 0) ? corner(v, node) : all;
    cr.BottomRight = (prop_number(node, RK_RADIUS_BR, &v) && v > 0) ? corner(v, node) : all;
    cr.BottomLeft  = (prop_number(node, RK_RADIUS_BL, &v) && v > 0) ? corner(v, node) : all;
    if (!fresh || cr.TopLeft > 0 || cr.TopRight > 0 || cr.BottomRight > 0 || cr.BottomLeft > 0)
        box->CornerRadius = cr;
    double opacity = prop_number(node, PROP_OPACITY, &v) ? v : 1.0;
    if (!fresh || opacity != 1.0) box->Opacity = opacity;

    ImageBrush^ brush = fresh ? nullptr : dynamic_cast<ImageBrush^>(box->Background);
    if (!brush) {
        brush = ref new ImageBrush();       /* centred, as a brush is made */
        box->Background = brush;
        fresh = true;
    }
    Stretch st = Stretch::UniformToFill;
    if (prop_is(node, RK_SCALE, "fit")) st = Stretch::Uniform;
    else if (prop_is(node, RK_SCALE, "stretch")) st = Stretch::Fill;
    if (!fresh || st != Stretch::Fill) brush->Stretch = st;

    const char *src = view_tree_node_str(node, PROP_SRC);
    if (!src)
        src = view_tree_node_str(node, PROP_URI);
    /* An avatar decoration is drawn to sit around a round picture: where
       the pictures are not round, it is left out. */
    if (src && phx_setting_avatars_follow() &&
        (phx_setting_rounding() == 3 || phx_setting_rounding() == 0) &&
        (strstr(src, "avatar-decoration") || strstr(src, "/collectibles-shop/"))) {
        String^ tag = L"(no decoration)";
        if (String::CompareOrdinal(dynamic_cast<String^>(box->Tag), tag) != 0) {
            box->Tag = tag;
            brush->ImageSource = nullptr;
            if (box->Child != nullptr) box->Child = nullptr;
        }
        return;
    }
    /* an emoji as the phone's own glyph, in the picture's box */
    std::wstring glyph;
    if (src && strncmp(src, "emoji://", 8) == 0 && phx_setting_system_emoji() &&
        phone_emoji(src + 8, &glyph)) {
        double size = has_h && h > 0 ? h : has_w && w > 0 ? w : 20;
        char key[120];
        _snprintf(key, sizeof(key), "glyph|%.80s|%.1f", src, size);
        key[sizeof(key) - 1] = 0;
        String^ tag = to_pstr(key);
        if (String::CompareOrdinal(dynamic_cast<String^>(box->Tag), tag) == 0) return;
        box->Tag = tag;
        brush->ImageSource = nullptr;
        if (!has_w && !fill_w) box->Width = size;
        if (!has_h && !fill_h) box->Height = size;
        auto tb = ref new TextBlock();
        tb->Text = ref new String(glyph.c_str());
        tb->FontFamily = ref new FontFamily(ref new String(s_family));
        tb->FontSize = size * 0.8;            /* the glyph about fills its line: this fits it in the box */
        tb->Foreground = plain_brush(s_dark ? 1 : 2);
        tb->HorizontalAlignment = HorizontalAlignment::Center;
        tb->VerticalAlignment = VerticalAlignment::Center;
        tb->IsHitTestVisible = false;
        box->Child = tb;
        return;
    }
    /* a glyph goes; a drawn shape stays while the source is a drawable */
    if (box->Child != nullptr && (!vector_of(box) || !src || strncmp(src, "res://", 6) != 0))
        box->Child = nullptr;
    if (src && apply_res_image(box, node, src, !has_w && !fill_w, !has_h && !fill_h))
        return;
    if (src && strncmp(src, "picked://", 9) == 0) {
        /* a picture from the phone, known by its MediaPicker handle: the
           system's own thumbnail of it, at about the size shown (see
           "Pictures from the phone") */
        String^ tag = to_pstr(src);
        if (String::CompareOrdinal(dynamic_cast<String^>(box->Tag), tag) == 0) return;
        box->Tag = tag;
        brush->ImageSource = nullptr;
        /* The size shown, in dp.  A tile of the photo grid fills the view
           it is in, both ways: then that view's size is the picture's. */
        double bw = w, bh = h;
        if ((fill_w && bw <= 0) || (fill_h && bh <= 0)) {
            const ViewNode *around = view_tree_get(view_tree_parent_of(node->id));
            if (around && fill_w && bw <= 0 && prop_number(around, PROP_WIDTH, &v) && v > 0) bw = v;
            if (around && fill_h && bh <= 0 && prop_number(around, PROP_HEIGHT, &v) && v > 0) bh = v;
        }
        double side = (bw > bh ? bw : bh) * view_scale();
        /* a small, about square picture that is cut to fill its box */
        bool tile = st == Stretch::UniformToFill && bw > 0 && bh > 0 && bw <= 160 && bh <= 160 &&
                    bw <= bh * 1.4 && bh <= bw * 1.4;
        ThumbWait ask;
        ask.handle = src;
        ask.plain = !tile;
        ask.later = false;
        ask.sharp_px = 0;
        ask.asked = 0;
        ask.box = Platform::WeakReference(box);
        ask.tag = tag;
        if (tile) {
            /* that kind of thumbnail is about 190 wide and 130 high whatever
               the picture's shape: its short side has to cover the tile */
            unsigned sharp = (unsigned)(side * 190 / 130 + 0.5);
            auto best = s_thumbs.find(thumb_key(ask.handle, sharp));
            if (best != s_thumbs.end()) {
                brush->ImageSource = best->second;
                return;
            }
            ask.px = sharp < THUMB_QUICK_PX ? sharp : THUMB_QUICK_PX;
            ask.sharp_px = sharp;
            auto quick = s_thumbs.find(thumb_key(ask.handle, ask.px));
            if (quick != s_thumbs.end()) {
                /* the quick one is kept: up at once, and the sharp one follows */
                brush->ImageSource = quick->second;
                if (sharp > ask.px) {
                    ask.px = sharp;
                    ask.sharp_px = 0;
                    ask.later = true;
                    s_thumb_later.push_back(ask);
                    thumb_pump();
                }
                return;
            }
        } else {
            ask.px = side >= 64 ? (unsigned)side : 256;
            auto hit = s_thumbs.find(thumb_key(ask.handle, ask.px));
            if (hit != s_thumbs.end()) {
                brush->ImageSource = hit->second;
                return;
            }
        }
        if (s_thumb_busy == 0 && s_thumb_queue.empty() && s_thumb_later.empty() &&
            s_thumb_made[0] + s_thumb_made[1] + s_thumb_made[2] == 0)
            s_thumb_since = GetTickCount64();
        s_thumb_queue.push_back(ask);
        thumb_pump();
        return;
    }
    String^ want = to_pstr(src);
    String^ have = dynamic_cast<String^>(box->Tag);
    if (have != nullptr && String::CompareOrdinal(have, want) == 0)
        return;
    box->Tag = want;
    brush->ImageSource = nullptr;
    if (!src || !*src)
        return;
    if (strncmp(src, "http://", 7) != 0 && strncmp(src, "https://", 8) != 0 &&
        strncmp(src, "ms-appx:", 8) != 0 && strncmp(src, "ms-appdata:", 11) != 0)
        return;     /* data: and the like: not loadable yet */

    try {
        /* decode no larger than shown: the 1020 has little memory to spare */
        double scale = view_scale();
        int dw = 0, dh = 0;
        if (has_w && has_h && w > 0 && h > 0 && !fill_w && !fill_h) {
            if (w >= h) dw = (int)(w * scale + 0.5);
            else dh = (int)(h * scale + 0.5);
        }
        auto bmp = web_pic(decodable_url(src), dw, dh);
        if (!has_w || !has_h) {
            /* natural size, in dp, once the bitmap is known */
            bool nat_w = !has_w && !fill_w, nat_h = !has_h && !fill_h;
            Platform::WeakReference wb(box);
            bmp->ImageOpened += ref new RoutedEventHandler(
                [wb, bmp, nat_w, nat_h, scale](Object^, RoutedEventArgs^) {
                    auto b = wb.Resolve<Border>();
                    if (!b) return;
                    if (nat_w) b->Width = bmp->PixelWidth / scale;
                    if (nat_h) b->Height = bmp->PixelHeight / scale;
                });
            if (nat_w) box->Width = bmp->PixelWidth > 0 ? bmp->PixelWidth / scale : 0;   /* shared: it may be in */
            if (nat_h) box->Height = bmp->PixelHeight > 0 ? bmp->PixelHeight / scale : 0;
        }
        brush->ImageSource = bmp;
    } catch (...) {
    }
}

/* The text the guest writes into an input, if it has a write the control
   has not had yet (see view_tree.c), else NULL.  One that was made for an
   older text than the user has typed by now is dropped, as the user's
   typing is never rewritten; Leyline would rebase it. */
static std::map<int32_t, int64_t> s_forced_serial;

static const ForceValue *forced_value(const ViewNode *node)
{
    const ForceValue *fv = view_tree_node_force_value(node);
    if (!fv || !fv->text) return NULL;
    auto had = s_forced_serial.find(node->id);
    if (had != s_forced_serial.end() && had->second == fv->serial) return NULL;
    s_forced_serial[node->id] = fv->serial;
    if (fv->has_event_count && fv->event_count < (int64_t)host_input_get_event_count(node->id))
        return NULL;
    return fv;
}

/* Never rewrites the text the user is typing: the control's content is
   only replaced when the guest forces a value, or once when it is made. */
static void apply_input(Control^ ctl, const ViewNode *node, bool fresh)
{
    const char *placeholder = view_tree_node_str(node, PROP_PLACEHOLDER);
    String^ ph = to_pstr(placeholder);
    auto pb = dynamic_cast<PasswordBox^>(ctl);
    auto tb = dynamic_cast<TextBox^>(ctl);
    if (pb && String::CompareOrdinal(pb->PlaceholderText, ph) != 0) pb->PlaceholderText = ph;
    if (tb && String::CompareOrdinal(tb->PlaceholderText, ph) != 0) tb->PlaceholderText = ph;

    if (tb) {
        double v;
        if (SolidColorBrush^ fg = prop_brush(node, PROP_COLOR)) tb->Foreground = fg;
        if (SolidColorBrush^ hint = prop_brush(node, RK_PLACEHOLDER_COLOR)) tb->BorderBrush = hint;
        tb->FontSize = (prop_number(node, PROP_FONT_SIZE, &v) && v > 0) ? v : 16;
        double weight = 400;
        prop_number(node, PROP_FONT_WEIGHT, &weight);
        if (FontFamily^ face = gg_sans(weight, false)) tb->FontFamily = face;
        else tb->ClearValue(Control::FontFamilyProperty);
        tb->Padding = get_thickness(node, PROP_PADDING);
        bool multiline = view_tree_node_bool(node, PROP_MULTILINE) != 0;
        if (tb->AcceptsReturn != multiline) {
            tb->AcceptsReturn = multiline;
            tb->TextWrapping = multiline ? TextWrapping::Wrap : TextWrapping::NoWrap;
        }
        /* The keyboard: an e-mail one where the guest asks for it, the chat
           one (word flow, emoji) for message boxes, else the plain one.
           Only set when it changes: setting it takes the keyboard down. */
        const char *kb = view_tree_node_str(node, RK_KEYBOARD);
        InputScopeNameValue want_scope = InputScopeNameValue::Default;
        if (kb && strstr(kb, "email")) want_scope = InputScopeNameValue::EmailSmtpAddress;
        else if (kb && (strstr(kb, "number") || strstr(kb, "numeric"))) want_scope = InputScopeNameValue::Number;
        else if (kb && strstr(kb, "url")) want_scope = InputScopeNameValue::Url;
        else if (multiline || view_tree_node_bool(node, RK_CHAT_INPUT)) want_scope = InputScopeNameValue::Chat;
        /* word flow and autocorrect only in message boxes, unless the guest
           says otherwise: never by default on a field that may hold a login */
        bool plain = want_scope != InputScopeNameValue::Chat;
        for (int32_t i = 0; i < node->prop_count; i++)
            if (node->props[i].key == RK_AUTO_CORRECT && node->props[i].tag == WV_BOOL)
                plain = !node->props[i].v.boolean;
        InputScope^ have = tb->InputScope;
        if (!have || have->Names->Size != 1 || have->Names->GetAt(0)->NameValue != want_scope) {
            auto scope = ref new InputScope();
            auto name = ref new InputScopeName();
            name->NameValue = want_scope;
            scope->Names->Append(name);
            tb->InputScope = scope;
            tb->IsSpellCheckEnabled = !plain;
            tb->IsTextPredictionEnabled = !plain;
        }
    }

    const ForceValue *fv = forced_value(node);
    const char *want = fv ? fv->text : NULL;
    if (!want && fresh) want = view_tree_node_str(node, PROP_VALUE);
    if (!want) return;

    String^ w = to_pstr(want);
    bool differs = (pb && String::CompareOrdinal(pb->Password, w) != 0) ||
                   (tb && String::CompareOrdinal(tb->Text, w) != 0);
    if (!differs) return;
    s_known_text[node->id] = std::wstring(w->Data());
    s_setting_text = true;
    if (pb) pb->Password = w;
    if (tb) {
        tb->Text = w;
        int len = (int)w->Length();
        int from = fv && fv->start >= 0 && fv->start <= len ? fv->start : len;
        int to = fv && fv->end >= from && fv->end <= len ? fv->end : from;
        tb->SelectionStart = from;
        tb->SelectionLength = to - from;
    }
    s_setting_text = false;
}

/* A change event from an input control: tell the guest, unless the text is
   what the guest already has (the echo of a value the host wrote). */
static void input_changed(int32_t nid, String^ text)
{
    if (s_setting_text) return;
    std::wstring now(text ? text->Data() : L"");
    auto known = s_known_text.find(nid);
    if (known != s_known_text.end() && known->second == now) return;
    if (known == s_known_text.end() && now.empty()) return;
    s_known_text[nid] = now;
    std::string u = to_utf8(text);
    host_input_text_change(nid, u.c_str(), u.size());
}

/* The phone's own TextBox is a white box with a border that turns its
   background white again when focused.  The guest draws the field itself
   (the composer's rounded card) and wants only the text: this template is
   the phone's without the chrome.  The placeholder takes its colour from
   BorderBrush, which nothing else uses here, and stays while the box is
   focused and empty, as an Android hint does. */
static Style^ input_style(void)
{
    static Style^ s_style;
    if (s_style) return s_style;
    try {
        s_style = safe_cast<Style^>(Windows::UI::Xaml::Markup::XamlReader::Load(
            L"<Style xmlns='http://schemas.microsoft.com/winfx/2006/xaml/presentation'"
            L"       xmlns:x='http://schemas.microsoft.com/winfx/2006/xaml' TargetType='TextBox'>"
            L"  <Setter Property='MinWidth' Value='0'/>"
            L"  <Setter Property='MinHeight' Value='0'/>"
            L"  <Setter Property='Margin' Value='0'/>"
            L"  <Setter Property='Padding' Value='0'/>"
            L"  <Setter Property='BorderThickness' Value='0'/>"
            L"  <Setter Property='Background' Value='Transparent'/>"
            L"  <Setter Property='Foreground' Value='White'/>"
            L"  <Setter Property='BorderBrush' Value='#FF818491'/>"
            L"  <Setter Property='Template'><Setter.Value>"
            L"    <ControlTemplate TargetType='TextBox'>"
            L"      <Grid Background='{TemplateBinding Background}'>"
            L"        <VisualStateManager.VisualStateGroups>"
            L"          <VisualStateGroup x:Name='CommonStates'>"
            L"            <VisualState x:Name='Disabled'/>"
            L"            <VisualState x:Name='Normal'/>"
            L"            <VisualState x:Name='Focused'/>"
            L"          </VisualStateGroup>"
            L"        </VisualStateManager.VisualStateGroups>"
            L"        <ScrollViewer x:Name='ContentElement' MinHeight='0'"
            L"            HorizontalScrollMode='{TemplateBinding ScrollViewer.HorizontalScrollMode}'"
            L"            HorizontalScrollBarVisibility='{TemplateBinding ScrollViewer.HorizontalScrollBarVisibility}'"
            L"            VerticalScrollMode='{TemplateBinding ScrollViewer.VerticalScrollMode}'"
            L"            VerticalScrollBarVisibility='{TemplateBinding ScrollViewer.VerticalScrollBarVisibility}'"
            L"            IsDeferredScrollingEnabled='False' Padding='{TemplateBinding Padding}'"
            L"            IsTabStop='False' ZoomMode='Disabled'/>"
            L"        <ContentControl x:Name='PlaceholderTextContentPresenter' IsHitTestVisible='False'"
            L"            Foreground='{TemplateBinding BorderBrush}' FontSize='{TemplateBinding FontSize}'"
            L"            Padding='{TemplateBinding Padding}' IsTabStop='False'"
            L"            Content='{TemplateBinding PlaceholderText}'/>"
            L"      </Grid>"
            L"    </ControlTemplate>"
            L"  </Setter.Value></Setter>"
            L"</Style>"));
    } catch (...) {
        host_log("[azimuth] input style did not load; inputs keep the phone's look");
    }
    return s_style;
}

static Control^ create_input(int32_t nid, bool secure)
{
    Control^ ctl;
    if (secure) {
        auto pb = ref new PasswordBox();
        pb->PasswordChanged += ref new RoutedEventHandler(
            [nid](Object^ sender, RoutedEventArgs^) {
                auto box = dynamic_cast<PasswordBox^>(sender);
                if (box) input_changed(nid, box->Password);
            });
        ctl = pb;
    } else {
        auto tb = ref new TextBox();
        if (Style^ st = input_style()) tb->Style = st;
        tb->TextChanged += ref new TextChangedEventHandler(
            [nid](Object^ sender, TextChangedEventArgs^) {
                auto box = dynamic_cast<TextBox^>(sender);
                if (box) input_changed(nid, box->Text);
            });
        ctl = tb;
    }
    ctl->KeyDown += ref new KeyEventHandler(
        [nid](Object^ sender, Windows::UI::Xaml::Input::KeyRoutedEventArgs^ e) {
            /* the search box takes a filter away with Backspace in an
               empty box: the guest hears of the key (keyPress) */
            if (e->Key == Windows::System::VirtualKey::Back) {
                host_key_press(nid, "Backspace");
                return;
            }
            if (e->Key != Windows::System::VirtualKey::Enter) return;
            /* in a multi-line box Enter is a line break */
            auto box = dynamic_cast<TextBox^>(sender);
            if (box && box->AcceptsReturn) return;
            host_input_submit(nid);
            e->Handled = true;
        });
    ctl->HorizontalAlignment = HorizontalAlignment::Stretch;
    if (secure) ctl->MinWidth = 280;
    return ctl;
}

/* ---- Press feedback ----
 * Leyline gives a pressable view a ripple of 0x3397979F unless its
 * pressFeedback is "none".  Here: one shared rectangle on a click-through
 * canvas above the tree, laid over the deepest pressable element under the
 * finger while it is down. */
static Canvas^ s_press_layer = nullptr;
static Windows::UI::Xaml::Shapes::Rectangle^ s_press_rect = nullptr;
static unsigned int s_press_pointer = 0xFFFFFFFF;

static void press_hide(void)
{
    s_press_pointer = 0xFFFFFFFF;
    if (s_press_rect) s_press_rect->Visibility = Windows::UI::Xaml::Visibility::Collapsed;
}

static void press_show(FrameworkElement^ fe)
{
    if (!s_press_layer || !fe) return;
    if (!s_press_rect) {
        s_press_rect = ref new Windows::UI::Xaml::Shapes::Rectangle();
        s_press_rect->Fill = brush_argb(0x3397979F);
        s_press_rect->IsHitTestVisible = false;
        s_press_layer->Children->Append(s_press_rect);
    }
    try {
        auto pt = fe->TransformToVisual(s_press_layer)->TransformPoint(Windows::Foundation::Point(0, 0));
        Canvas::SetLeft(s_press_rect, pt.X);
        Canvas::SetTop(s_press_rect, pt.Y);
    } catch (...) { return; }
    s_press_rect->Width = fe->ActualWidth;
    s_press_rect->Height = fe->ActualHeight;
    double r = 0;
    if (auto b = dynamic_cast<Border^>(fe)) r = b->CornerRadius.TopLeft;
    if (r > fe->ActualWidth / 2) r = fe->ActualWidth / 2;
    if (r > fe->ActualHeight / 2) r = fe->ActualHeight / 2;
    s_press_rect->RadiusX = r;
    s_press_rect->RadiusY = r;
    s_press_rect->Visibility = Windows::UI::Xaml::Visibility::Visible;
}

static void press_layer_attach(void)
{
    if (!s_press_layer) {
        s_press_layer = ref new Canvas();
        s_press_layer->IsHitTestVisible = false;
        auto hide = ref new PointerEventHandler([](Object^, PointerRoutedEventArgs^) { press_hide(); });
        s_root_panel->AddHandler(UIElement::PointerReleasedEvent, hide, true);
        s_root_panel->AddHandler(UIElement::PointerCanceledEvent, hide, true);
        s_root_panel->AddHandler(UIElement::PointerCaptureLostEvent, hide, true);
        s_root_panel->AddHandler(UIElement::PointerExitedEvent, hide, true);
    }
    unsigned int idx;
    if (!s_root_panel->Children->IndexOf(s_press_layer, &idx))
        s_root_panel->Children->Append(s_press_layer);
}

/* ---- Lists ----
 * A list has "count" rows, of which the guest sends a window: its children
 * are rows first .. first+n-1.  As the view moves, the list reports the
 * range of rows on screen ("range" {start, end, epoch, ...}) and the guest
 * moves the window (Leyline: a RecyclerView whose adapter has count items
 * and placeholders outside the window; modules/wm.java reports the range).
 *
 * Here the rows sit in a StackPanel between two spacers that stand in for
 * the rows before and after the window, each as tall as the average row
 * that is present, so the scroll extent is that of the whole list.  When
 * the window moves, one row that was on screen is held where it was: by
 * making the spacer above as much taller or shorter as the rows above it
 * came to, not by moving the view.  The view is the finger's while it
 * drags, and moving it then (ChangeView) is what made the list jump about
 * as it was scrolled; the spacer above is a guess anyway, and is put right
 * (with the view moved to match) only at the top, when the finger is off.
 *
 * The spacers are as tall as the rows they stand for were when last seen:
 * each row's height is kept by its place in the list (and the places moved
 * along when rows come in or go above, which a row in the window before and
 * after tells), and only a row never seen is the average.  Taken from the
 * average of the window alone, every move of the window changed the length
 * of the whole list by tens of rows' worth of rounding: the scroll bar
 * jumped and the end of the list was never where it had been.
 *
 * Nothing moves the view while a finger (or its fling, or one of our own
 * animated moves) does: what would have is kept for when it stops.  When
 * the rows above the held one come to more than the spacer above has room
 * for, they reach above the top for that long (a negative margin). */

struct ListState {
    ScrollViewer^ sv;
    StackPanel^   outer;
    Border^       lead;         /* the rows before the window */
    Border^       trail;        /* the rows after it */
    int32_t       first, count, nrows;
    int32_t       skip;         /* rows of the window that are not made yet, above the ones that are */
    uint32_t      goto_serial;  /* the node's ScrollTo request that was last taken up */
    bool          goto_due;     /* it is still to be carried out */
    int           goto_tries;   /* times it was carried out on a guess, its row not being laid out */
    ULONGLONG     goto_at;      /* when it was asked for: one left over is dropped */
    bool          at_top;       /* when the rows last changed, the view was at the very top */
    bool          tracked;      /* the motion engine follows this list's scrolling (viewMotion) */
    float         told_offset;  /* the offset it was last told, or -1 */
    double        est;          /* height assumed for a row that is not here */
    bool          stick_end;    /* stickToEnd: starts at its end and follows it */
    bool          pinned;       /* the view is at the end */
    bool          settle;       /* layout changed: spacers, anchor, range are due */
    bool          has_anchor;
    Platform::WeakReference anchor;     /* the row to hold still */
    double        anchor_top;
    bool          sent;         /* a range has been sent */
    int32_t       sent_start, sent_end;
    bool          sent_at_end;
    bool          near_start;
    bool          lead_abs;     /* the spacer above is set from the guess (not held to the rows) */
    bool          manip;        /* a finger (or what it set going) moves the view */
    bool          fix_due;      /* the spacer above is to be put right when it stops */
    StackPanel^   rows;
    std::map<int32_t, double> hc;       /* row heights seen, by place in the list */
    double        hsum;                 /* their sum and number: the average */
    int           hn;
    std::map<void *, int32_t> was_at;   /* the rows' places when last looked at */
    int32_t       last_count;
    bool          going;        /* an animated move of ours is under way */
    double        going_to;
    ULONGLONG     going_until;
    double        last_off;     /* the offset of the last view change */
    double        last_x, last_w, last_rw;  /* where the list was across the screen, its width and its rows' */
};
static std::map<int32_t, ListState> s_lists;

#define RK_STICK_TO_END     482
#define RK_COUNT            136
#define RK_SCROLL_INDICATOR 435

static double fe_outer_height(FrameworkElement^ fe)
{
    Thickness m = fe->Margin;
    return fe->ActualHeight + m.Top + m.Bottom;
}

/* Top of the rows in the list's viewport (0 = top edge of the view).  From
   the scroll offset and the sizes, not from the visual tree: when the view
   has just changed, an element's transform still tells the old place. */
static double list_rows_top(ListState &L)
{
    return L.outer->Margin.Top + L.lead->ActualHeight + L.rows->Margin.Top - L.sv->VerticalOffset;
}

/* A row's height: as it was seen, or the average for one never seen. */
static double list_row_h(const ListState &L, int32_t idx)
{
    auto f = L.hc.find(idx);
    return f != L.hc.end() ? f->second : L.est;
}

/* The height of the rows [a, b), by list_row_h. */
static double list_span(const ListState &L, int32_t a, int32_t b)
{
    if (b <= a) return 0;
    double known = 0;
    int32_t nknown = 0;
    for (auto it = L.hc.lower_bound(a); it != L.hc.end() && it->first < b; ++it) {
        known += it->second;
        nknown++;
    }
    return known + (double)(b - a - nknown) * L.est;
}

/* The room above the rows: the spacer, or (below zero) how far the rows
   reach above the top while the view may not be moved. */
static double list_above(ListState &L)
{
    return L.lead->Height + L.rows->Margin.Top;
}

static void list_put_above(ListState &L, double want)
{
    Thickness m = L.rows->Margin;
    if (want >= 0) {
        L.lead->Height = want;
        if (m.Top != 0) { m.Top = 0; L.rows->Margin = m; }
    } else {
        L.lead->Height = 0;
        m.Top = want;
        L.rows->Margin = m;
        L.fix_due = true;               /* folded in when the view is free */
    }
}

/* Moves the view, and says so (a list that jumps is otherwise a mystery). */
static void list_move(int32_t id, ListState &L, double to, bool instant, const char *why)
{
    static int s_said = 0;
    if (s_said < 300) {
        char lb[160];
        s_said++;
        _snprintf(lb, sizeof(lb), "[azimuth] list %d moves the view %.0f -> %.0f (%s)%s",
                  (int)id, L.sv->VerticalOffset, to, why, L.manip ? " while it moved" : "");
        lb[sizeof(lb) - 1] = 0;
        host_log(lb);
    }
    L.sv->ChangeView(nullptr, to, nullptr, instant);
}

/* Notes the heights of the rows here by their places, after moving the
   heights already noted along with the rows, if rows came in or went
   above them since. */
static void list_note_heights(ListState &L, Panel^ rows)
{
    unsigned int n = rows->Children->Size;
    /* the places moved by what most of the rows that were here before
       moved by */
    std::map<int32_t, int> deltas;
    for (unsigned int i = 0; i < n; i++) {
        auto was = L.was_at.find((void *)rows->Children->GetAt(i));
        if (was != L.was_at.end()) deltas[L.first + (int32_t)i - was->second]++;
    }
    int32_t delta = 0;
    int best = 0;
    for (auto it = deltas.begin(); it != deltas.end(); ++it)
        if (it->second > best) { best = it->second; delta = it->first; }
    if (best > 0 && delta != 0) {
        std::map<int32_t, double> moved;
        for (auto it = L.hc.begin(); it != L.hc.end(); ++it)
            if (it->first + delta >= 0) moved[it->first + delta] = it->second;
        L.hc.swap(moved);
    } else if (best == 0 && L.count != L.last_count && !L.hc.empty()) {
        L.hc.clear();                   /* a different list: nothing to go by */
    }
    if (L.hc.size() > 4000) L.hc.clear();
    L.last_count = L.count;
    L.was_at.clear();
    /* a row that changed height after it was seen, and the guess for the
       rows not here when it moves: either changes the length of the list
       (and the scroll can jump), so for now they are said */
    static int s_said;
    for (unsigned int i = 0; i < n; i++) {
        auto el = rows->Children->GetAt(i);
        int32_t at = L.first + (int32_t)i;
        L.was_at[(void *)el] = at;
        auto fe = dynamic_cast<FrameworkElement^>(el);
        if (fe && fe->ActualHeight > 0) {
            double h = fe_outer_height(fe);
            auto had = L.hc.find(at);
            if (had != L.hc.end() && fabs(had->second - h) >= 2 && s_said < 120) {
                s_said++;
                char lb[160];
                _snprintf(lb, sizeof(lb), "[list] row %d changed height %.0f -> %.0f (view %.0f%s)", (int)at,
                          had->second, h, L.sv->VerticalOffset, L.manip ? ", a finger on it" : "");
                lb[sizeof(lb) - 1] = 0;
                host_log(lb);
            }
            L.hc[at] = h;
        }
    }
    double sum = 0;
    for (auto it = L.hc.begin(); it != L.hc.end(); ++it) sum += it->second;
    L.hsum = sum;
    L.hn = (int)L.hc.size();
    if (L.hn > 0) {
        double was = L.est;
        L.est = L.hsum / L.hn;
        int unseen = L.count - L.hn;
        if (fabs(was - L.est) * (unseen > 0 ? unseen : 0) >= 40 && s_said < 120) {
            s_said++;
            char lb[200];
            _snprintf(lb, sizeof(lb), "[list] the guess for a row not seen went %.1f -> %.1f (%d rows seen, %d not: "
                      "%.0f px on the list)", was, L.est, L.hn, unseen, (L.est - was) * unseen);
            lb[sizeof(lb) - 1] = 0;
            host_log(lb);
        }
    }
}

/* Top of one row in the viewport.  False if it is not among the rows. */
static bool list_row_top(ListState &L, Panel^ rows, FrameworkElement^ row, double *top)
{
    double y = list_rows_top(L);
    unsigned int n = rows->Children->Size;
    for (unsigned int i = 0; i < n; i++) {
        auto fe = dynamic_cast<FrameworkElement^>(rows->Children->GetAt(i));
        if (!fe) continue;
        if (fe == row) { *top = y; return true; }
        y += fe_outer_height(fe);
    }
    return false;
}

/* Sizes the two spacers from the node's first/count: the one below always,
   the one above only with lead (else it is held to the rows, list_settle).
   True if one changed. */
static bool list_spacers(const ViewNode *node, Realized &r, ListState &L, bool lead_too)
{
    double v = 0;
    L.first = (prop_number(node, PROP_FIRST, &v) && v > 0 ? (int32_t)v : 0) + L.skip;
    L.nrows = (int32_t)r.container->Children->Size;
    L.count = prop_number(node, RK_COUNT, &v) ? (int32_t)v : L.first + L.nrows;
    if (L.count < L.first + L.nrows) L.count = L.first + L.nrows;
    list_note_heights(L, r.container);
    double lead = list_span(L, 0, L.first);
    double trail = list_span(L, L.first + L.nrows, L.count);
    bool changed = false;
    if (lead_too && (fabs(list_above(L) - lead) >= 0.5 || L.lead->Height != L.lead->Height)) {
        list_put_above(L, lead);
        changed = true;
    }
    if (fabs(L.trail->Height - trail) >= 0.5 || L.trail->Height != L.trail->Height) {
        L.trail->Height = trail;
        changed = true;
    }
    return changed;
}

/* Before the rows change: remember the first row on screen and where it is. */
static void list_take_anchor(int32_t id, Realized &r)
{
    auto it = s_lists.find(id);
    if (it == s_lists.end()) return;
    ListState &L = it->second;
    if (L.settle) return;       /* the last change is not laid out yet: what was noted then stands */
    L.has_anchor = false;
    /* A view at the very top stays there: rows that come in above the ones
       on screen (the guest fills a list in from the middle, and so does
       the making of rows a few at a time) are then simply the new top, as
       in a list that was never scrolled.  Holding a row still is for a
       view that has been moved. */
    L.at_top = L.sv->VerticalOffset < 1.0;
    if (L.stick_end && L.pinned) return;        /* it follows its end instead */
    double top = list_rows_top(L);
    unsigned int n = r.container->Children->Size;
    for (unsigned int i = 0; i < n; i++) {
        auto fe = dynamic_cast<FrameworkElement^>(r.container->Children->GetAt(i));
        if (!fe) continue;
        double h = fe_outer_height(fe);
        if (top + h > 0) {
            L.anchor = Platform::WeakReference(fe);
            L.anchor_top = top;
            L.has_anchor = true;
            return;
        }
        top += h;
    }
}

/* Reports the rows on screen, when they are not the ones last reported. */
static void list_report(int32_t id, bool scrolling, bool force)
{
    auto it = s_lists.find(id);
    auto rit = s_nodes.find(id);
    if (it == s_lists.end() || rit == s_nodes.end()) return;
    ListState &L = it->second;
    Realized &r = rit->second;
    double vh = L.sv->ViewportHeight;
    if (!(vh > 0) || L.count <= 0) return;

    bool wants_range = false, wants_start = false;
    view_tree_lock();
    const ViewNode *node = view_tree_get(id);
    if (node) {
        wants_range = view_tree_node_has_event(node, "range") != 0;
        wants_start = view_tree_node_has_event(node, "startReached") != 0;
    }
    view_tree_unlock();
    if (!node || (!wants_range && !wants_start)) return;

    double rows_top = list_rows_top(L);
    double est = L.est > 1 ? L.est : 1;
    int32_t start = -1, end = -1;
    double top = rows_top, last_top = 0, last_h = 0;
    unsigned int n = r.container->Children->Size;
    for (unsigned int i = 0; i < n; i++) {
        auto fe = dynamic_cast<FrameworkElement^>(r.container->Children->GetAt(i));
        /* a row not laid out yet is as tall as it was, not nothing */
        double h = fe && fe->ActualHeight > 0 ? fe_outer_height(fe)
                 : fe && fe->Visibility == Visibility::Collapsed ? 0 : list_row_h(L, L.first + (int32_t)i);
        if (top + h > 0 && top < vh) {
            if (start < 0) start = L.first + (int32_t)i;
            end = L.first + (int32_t)i + 1;
        }
        last_top = top;
        last_h = h;
        top += h;
    }
    double rows_bottom = top;
    /* the view reaches into the rows that are not here */
    if (rows_top > 0 && L.first > 0) {
        int32_t s = L.first - (int32_t)ceil(rows_top / est);
        if (s < 0) s = 0;
        if (start < 0 || s < start) start = s;
        if (end < 0) {
            int32_t e = L.first - (int32_t)floor((rows_top - vh) / est);
            end = e > L.first ? L.first : e;
        }
    }
    if (rows_bottom < vh && L.first + L.nrows < L.count) {
        int32_t e = L.first + L.nrows + (int32_t)ceil((vh - rows_bottom) / est);
        if (e > L.count) e = L.count;
        if (e > end) end = e;
        if (start < 0) {
            int32_t s = L.first + L.nrows + (int32_t)floor((0 - rows_bottom) / est);
            start = s < L.first + L.nrows ? L.first + L.nrows : s;
        }
    }
    if (start < 0 || end <= start) return;
    if (start >= L.count) start = L.count - 1;
    if (end > L.count) end = L.count;

    /* As Leyline has it (e0.x): the last row laid out is a tenth or more
       on screen.  Requiring the very end of the scroll range as well
       (within 1.5 px) left the chat, whose bottom padding keeps it short
       of that, never at its end: the guest then never marked a channel
       read by its having been scrolled to the bottom. */
    bool at_end = false;
    if (n > 0 && last_h > 0 && end >= L.count && L.first + (int32_t)n >= L.count) {
        double seen = (last_top + last_h < vh ? last_top + last_h : vh) - (last_top > 0 ? last_top : 0);
        at_end = seen > 0 && seen * 10 >= last_h;
    }
    if (wants_range && (force || !L.sent || L.sent_start != start || L.sent_end != end ||
                        L.sent_at_end != at_end)) {
        L.sent = true;
        L.sent_start = start;
        L.sent_end = end;
        L.sent_at_end = at_end;
        host_list_range(id, start, end, scrolling ? 1 : 0, at_end ? 1 : 0);
    }
    bool near_start = start < 3;
    if (wants_start && near_start && !L.near_start)
        host_list_event(id, "startReached");
    L.near_start = near_start;
}

#define RK_VIEW_MOTION 740

/* A view whose motion follows a scroll (a server's banner and header, which
   tuck away as the channel list moves) reads how far the scrolling view is
   scrolled from the motion engine, and the engine has it from the host:
   Leyline tells it on every frame the offset changed (oh/v1.java), for the
   scrolling views that carry a viewMotion. */
static void list_tell_offset(int32_t id, ListState &L)
{
    if (!L.tracked) return;
    float off = (float)L.sv->VerticalOffset;
    if (off < 0) off = 0;
    if (fabs(off - L.told_offset) < 0.25f) return;
    L.told_offset = off;
    host_motion_system(4, id, off);
}

/* Carries out the node's ScrollTo, if the list has its sizes.  The row may
   be one the guest has not sent: then the place is reckoned from the
   height of the rows that are here, the guest sends the rows for it, and
   the view is held on them as on any other change of window. */
/* The guest's ScrollTo for a list: a row, and where in the view it is to
   be ("start", "center", "end", or "visible": moved no further than it
   takes).  It is carried out on a layout that is current: after the pass
   that brought it if that pass changed nothing in the list, otherwise
   after the layout that follows (list_settle).  Carried out before, it
   measured the new rows by what the old ones had left behind, and a jump
   to the newest message could land anywhere, upwards included.

   A row that is not laid out yet is aimed at by the average row's height;
   the request then stays, and is carried out again after the next layouts
   until its row is there (Leyline too scrolls first and aligns "after
   layout").  The last row of a list that keeps to its end is simply the
   end: the list is pinned there again, as when it was opened, and stays
   so while its rows are made. */
static void list_goto(int32_t id, Realized &r, ListState &L)
{
    if (!L.goto_due) return;
    if (GetTickCount64() - L.goto_at > 3000) {  /* its moment has passed */
        L.goto_due = false;
        return;
    }
    double vh = L.sv->ViewportHeight;
    if (!(vh > 0)) return;                  /* not laid out yet: later */
    int32_t index = -1;
    int align = 0;
    bool animated = false;
    double before = 0, after = 0;
    view_tree_lock();
    const ViewNode *node = view_tree_get(id);
    if (node) {
        index = node->scroll_to.index;
        align = node->scroll_to.align;
        animated = node->scroll_to.animated != 0;
        before = node->scroll_to.offset;
        after = node->scroll_to.end_offset;
    }
    view_tree_unlock();
    if (index < 0) {
        L.goto_due = false;
        return;
    }
    char lb[160];
    double now = L.sv->VerticalOffset, to;

    if (L.stick_end && index >= L.count - 1 && align != 1) {
        L.goto_due = false;
        L.pinned = true;
        L.has_anchor = false;
        to = L.sv->ScrollableHeight;
        /* at once, not by an animation: while one runs the view is not at
           its end, and rows arriving then would unpin it */
        if (now < to - 0.5) list_move(id, L, to, true, "to its last row");
        _snprintf(lb, sizeof(lb), "[azimuth] list %d scrolls to its last row %d: to the end, offset %.0f -> %.0f",
                  (int)id, (int)index, now, to);
        lb[sizeof(lb) - 1] = 0;
        host_log(lb);
        return;
    }

    double est = L.est > 1 ? L.est : 48, top, height = est;
    bool laid = false;                      /* the row is here, with a size */
    if (index < L.first) {
        /* the spacer above stands for rows first-1 back to 0, from its bottom */
        top = L.outer->Margin.Top + L.lead->ActualHeight + L.rows->Margin.Top - list_span(L, index, L.first);
        if (top < L.outer->Margin.Top) top = L.outer->Margin.Top;
    } else {
        /* past the rows before the window, and the rows here up to it */
        top = L.outer->Margin.Top + L.lead->ActualHeight + L.rows->Margin.Top;
        int32_t here = (int32_t)r.container->Children->Size;
        for (int32_t i = 0; i < here && L.first + i <= index; i++) {
            auto fe = dynamic_cast<FrameworkElement^>(r.container->Children->GetAt((unsigned)i));
            double h = fe && fe->ActualHeight > 0 ? fe_outer_height(fe) : list_row_h(L, L.first + i);
            if (L.first + i == index) {
                height = h;
                laid = fe && fe->ActualHeight > 0;
            } else {
                top += h;
            }
        }
        if (index >= L.first + here) top += list_span(L, L.first + here, index);
    }
    /* done with once its row has been aimed at for what it is, or after a
       few guesses */
    if (laid || ++L.goto_tries >= 6) L.goto_due = false;

    if (align == 1) to = top - (vh - height) / 2;
    else if (align == 2) to = top + height + after - vh;
    else if (align == 3) {
        if (top - before < now) to = top - before;
        else if (top + height + after > now + vh) to = top + height + after - vh;
        else return;                        /* in view already */
    } else to = top - before;
    if (to < 0) to = 0;
    L.pinned = false;
    L.has_anchor = false;
    if (fabs(to - now) >= 0.5) {
        /* while it runs the view is on its way, not at its end: it is not
           pinned there again by passing it, nor moved by a settle */
        L.at_top = false;               /* it is leaving the top, not kept there */
        if (animated) {
            L.going = true;
            L.going_to = to;
            L.going_until = GetTickCount64() + 1500;
        }
        L.sv->ChangeView(nullptr, to, nullptr, !animated);
    }
    _snprintf(lb, sizeof(lb), "[azimuth] list %d scrolls to row %d (%s): offset %.0f -> %.0f", (int)id, (int)index,
              laid ? "laid out" : "by a guess", now, to);
    lb[sizeof(lb) - 1] = 0;
    host_log(lb);
}

/* After a layout pass that changed the list: spacers first (they move
   everything, so that takes another pass), then the anchor row goes back
   where it was, or the view back to the end. */
static void list_settle(int32_t id)
{
    auto it = s_lists.find(id);
    auto rit = s_nodes.find(id);
    if (it == s_lists.end() || rit == s_nodes.end()) return;
    ListState &L = it->second;
    Realized &r = rit->second;

    bool changed = false;
    view_tree_lock();
    const ViewNode *node = view_tree_get(id);
    if (node) changed = list_spacers(node, r, L, L.lead_abs);
    view_tree_unlock();
    if (!node || changed) return;           /* laid out again shortly */

    bool busy = L.manip || L.going;     /* the view is not ours to move */
    if (L.stick_end && L.pinned) {
        if (L.sv->VerticalOffset < L.sv->ScrollableHeight - 0.5) {
            if (busy) L.fix_due = true;
            else list_move(id, L, L.sv->ScrollableHeight, true, "kept to its end");
        }
    } else if (L.at_top && !L.goto_due) {
        if (L.sv->VerticalOffset > 0.5) {
            if (busy) L.fix_due = true;
            else list_move(id, L, 0.0, true, "kept at its top");
        }
    } else if (L.has_anchor) {
        auto row = L.anchor.Resolve<FrameworkElement>();
        double top = 0;
        if (row && list_row_top(L, r.container, row, &top) && fabs(top - L.anchor_top) >= 0.5) {
            /* the rows above it came to more or less than before: the
               spacer above gives or takes the difference, and the row is
               where it was with the view unmoved (reaching above the top,
               if there is not room enough, while the view may not move) */
            double want = list_above(L) - (top - L.anchor_top);
            if (want >= 0 || busy) {
                list_put_above(L, want);
                return;                     /* laid out again shortly, then the rest */
            }
            /* not room enough above: the spacer goes, and the view moves
               by the rest */
            list_put_above(L, 0);
            list_move(id, L, L.sv->VerticalOffset - want, true, "more above than room");
        } else if (!row || !list_row_top(L, r.container, row, &top)) {
            /* the row held is gone (the window jumped far): the spacer
               above is what the rows before the window were */
            L.has_anchor = false;
            L.lead_abs = true;
            double lead = list_span(L, 0, L.first);
            if (fabs(list_above(L) - lead) >= 0.5) {
                list_put_above(L, lead);
                return;                     /* laid out again shortly */
            }
        }
    }
    L.settle = false;
    L.has_anchor = false;
    L.lead_abs = false;
    /* rows reaching above the top: folded in, the view moving down as much */
    if (L.rows->Margin.Top < -0.5) {
        if (busy) L.fix_due = true;
        else {
            double m = L.rows->Margin.Top;
            list_put_above(L, 0);
            list_move(id, L, L.sv->VerticalOffset - m, true, "rows above the top let in");
            return;
        }
    }
    /* every row from the first is here, and the spacer above still holds
       room for rows that are not: it goes, the view moving up as much
       (when the finger is off: the view is its while it drags) */
    if (L.first == 0 && L.lead->Height > 0.5) {
        if (busy) L.fix_due = true;
        else {
            double lead = L.lead->Height, off = L.sv->VerticalOffset - lead;
            L.lead->Height = 0;
            if (off < 0) off = 0;
            list_move(id, L, off, true, "no rows above the first");
        }
    }
    list_goto(id, r, L);
    list_tell_offset(id, L);
    list_report(id, L.manip, false);
}

/* The rows or the list's own props changed. */
static void list_changed(const ViewNode *node, Realized &r, bool fresh)
{
    auto it = s_lists.find(node->id);
    if (it == s_lists.end()) return;
    ListState &L = it->second;
    L.outer->Margin = get_thickness(node, PROP_PADDING);
    L.stick_end = view_tree_node_bool(node, RK_STICK_TO_END) != 0;
    if (fresh) L.pinned = L.stick_end;
    bool hide_bar = false;
    for (int32_t i = 0; i < node->prop_count; i++)
        if (node->props[i].key == RK_SCROLL_INDICATOR && node->props[i].tag == WV_BOOL)
            hide_bar = !node->props[i].v.boolean;
    L.sv->VerticalScrollBarVisibility = hide_bar ? ScrollBarVisibility::Hidden : ScrollBarVisibility::Auto;
    L.tracked = find_prop(node, RK_VIEW_MOTION) != NULL;
    /* the spacer above is set from the guess when no row is held: a new
       list, one at its top or kept to its end, a view that was jumped */
    if (fresh || L.at_top || (L.stick_end && L.pinned) || !L.has_anchor) L.lead_abs = true;
    list_spacers(node, r, L, L.lead_abs);
    if (!L.lead_abs && L.has_anchor) {
        /* Now, before the layout: the spacer above is made what keeps the
           held row where it was, by the heights of the rows above it as
           they are (the average for rows not laid out yet).  Left to after
           the layout, rows taken away above shortened the list first, and
           the view, clamped to its new end, jumped there. */
        auto row = L.anchor.Resolve<FrameworkElement>();
        unsigned int n = r.container->Children->Size;
        double above = 0;
        bool found = false;
        for (unsigned int i = 0; row && i < n; i++) {
            auto fe = dynamic_cast<FrameworkElement^>(r.container->Children->GetAt(i));
            if (!fe) continue;
            if (fe == row) { found = true; break; }
            above += fe->ActualHeight > 0 ? fe_outer_height(fe) : list_row_h(L, L.first + (int32_t)i);
        }
        if (found) {
            double lead = L.anchor_top - L.outer->Margin.Top + L.sv->VerticalOffset - above;
            if (fabs(lead - list_above(L)) >= 0.5) list_put_above(L, lead);
        }
    }
    L.settle = true;
}

static void list_watch_x(int32_t id, ListState &L);

static void list_view_changed(int32_t id, bool intermediate)
{
    auto it = s_lists.find(id);
    if (it == s_lists.end()) return;
    ListState &L = it->second;
    double off = L.sv->VerticalOffset;
    if (L.going && ((!intermediate && fabs(off - L.going_to) < 2) || GetTickCount64() > L.going_until))
        L.going = false;
    if (!L.settle && !L.going)
        L.pinned = off >= L.sv->ScrollableHeight - 2;
    /* a view that comes to rest far from where it last was: moved by
       something other than a finger */
    if (!intermediate && fabs(off - L.last_off) > 150) {
        static int s_said = 0;
        if (s_said < 100) {
            char lb[140];
            s_said++;
            _snprintf(lb, sizeof(lb), "[azimuth] list %d: the view came to rest at %.0f, last seen at %.0f (extent %.0f)",
                      (int)id, off, L.last_off, L.sv->ExtentHeight);
            lb[sizeof(lb) - 1] = 0;
            host_log(lb);
        }
    }
    L.last_off = off;
    /* (8.1 on the phone has no DirectManipulationStarted: a view that
       tells of in-between places is moving, a finger's or its fling's) */
    L.manip = intermediate;
    list_watch_x(id, L);
    if (!intermediate && L.fix_due) {
        L.fix_due = false;
        L.settle = true;                /* list_settle puts the spacer above right */
        L.outer->InvalidateMeasure();
    }
    list_tell_offset(id, L);
    /* Rows that changed and are not laid out yet tell nothing true of what
       is on screen: the report waits for list_settle.  Made from them, a
       window that had grown by sixty rows read as the view being at the
       end, the guest moved its window there, and the rows on screen were
       taken away and brought back: the list jumped as it was flung. */
    if (!L.settle) list_report(id, intermediate, !intermediate);
    if (!intermediate)
        host_list_event(id, "scrollSettle");
}

/* The elements of a list: ScrollViewer > StackPanel > lead, rows, trail. */
static void list_create(int32_t id, Realized &r)
{
    ListState L;
    L.sv = ref new ScrollViewer();
    L.outer = ref new StackPanel();
    L.lead = ref new Border();
    L.trail = ref new Border();
    auto rows = ref new StackPanel();
    L.lead->Height = 0;
    L.trail->Height = 0;
    L.outer->Children->Append(L.lead);
    L.outer->Children->Append(rows);
    L.outer->Children->Append(L.trail);
    L.sv->Content = L.outer;
    /* a sideways drag on the rows is not the list's: hand it back as a
       manipulation, for a pan around the list (the chat's panels) */
    L.outer->ManipulationMode = Windows::UI::Xaml::Input::ManipulationModes::TranslateX |
                                Windows::UI::Xaml::Input::ManipulationModes::System;
    L.sv->VerticalScrollBarVisibility = ScrollBarVisibility::Auto;
    /* up and down only.  Left to its default, the phone's scroller also
       pans across: a row wider than the screen (or the bounce past an
       edge) let a finger's drift move the whole list from side to side
       as it scrolled. */
    L.sv->HorizontalScrollMode = ScrollMode::Disabled;
    L.sv->HorizontalScrollBarVisibility = ScrollBarVisibility::Disabled;
    L.sv->IsVerticalRailEnabled = true;
    L.first = L.count = L.nrows = 0;
    L.skip = 0;
    L.goto_serial = 0;
    L.goto_due = false;
    L.goto_tries = 0;
    L.goto_at = 0;
    L.at_top = true;
    L.tracked = false;
    L.told_offset = -1;
    L.est = 48;
    L.stick_end = L.pinned = false;
    L.settle = false;
    L.has_anchor = false;
    L.anchor_top = 0;
    L.sent = false;
    L.sent_start = L.sent_end = 0;
    L.sent_at_end = false;
    L.near_start = false;
    L.lead_abs = true;
    L.manip = false;
    L.fix_due = false;
    L.rows = rows;
    L.hsum = 0;
    L.hn = 0;
    L.last_count = 0;
    L.going = false;
    L.going_to = 0;
    L.going_until = 0;
    L.last_off = 0;
    L.last_x = L.last_w = L.last_rw = -1;

    L.sv->ViewChanged += ref new Windows::Foundation::EventHandler<ScrollViewerViewChangedEventArgs^>(
        [id](Object^, ScrollViewerViewChangedEventArgs^ e) {
            UiPhase ph("list-scroll");
            try { list_view_changed(id, e->IsIntermediate); }
            catch (...) { host_log("[azimuth] list view change threw"); }
        });
    /* rows growing or shrinking by themselves (an image arrives, text wraps) */
    rows->SizeChanged += ref new SizeChangedEventHandler(
        [id](Object^, SizeChangedEventArgs^) {
            auto it = s_lists.find(id);
            if (it != s_lists.end()) it->second.settle = true;
        });
    L.sv->SizeChanged += ref new SizeChangedEventHandler(
        [id](Object^, SizeChangedEventArgs^) {
            auto it = s_lists.find(id);
            if (it != s_lists.end()) it->second.settle = true;
        });
    L.sv->LayoutUpdated += ref new Windows::Foundation::EventHandler<Object^>(
        [id](Object^, Object^) {
            auto it = s_lists.find(id);
            if (it == s_lists.end() || !it->second.settle) return;
            UiPhase ph("list-settle");
            try { list_settle(id); }
            catch (...) { host_log("[azimuth] list settle threw"); }
        });

    r.el = L.sv;
    r.container = rows;
    s_lists[id] = L;
}

/* ---- Pans: dragging a view that has a panWorklet ----
 * The guest's motion engine moves the views; the host only recognises the
 * drag and reports it (nativePanAt): began, changed, ended or cancelled,
 * with the travel, the velocity and where the finger went down.  When a
 * drag begins is the view's panWorkletConfig's business: ranges the travel
 * has to leave to begin or to fail, a "decide" axis, a hold time, hit
 * rects.  This follows Leyline's recogniser (oh/z1.java) for one finger;
 * its dealings with nested scrollers and with other gestures are left to
 * XAML, which takes the pointer away when one of its scrollers claims it. */

struct PanRange { bool present; double lo, hi; };

struct PanState {
    /* the config */
    int      axis;                  /* 1 x, 2 y, 0 free */
    PanRange active_x, active_y, fail_x, fail_y;
    std::vector<Windows::Foundation::Rect> hit;
    double   hold_ms;
    int      decide;                /* 0 none, 1 along x, 2 along y */
    double   decide_distance;
    bool     count_moves;
    /* a hold-then-drag: the timer for the hold, the finger, what it went
       down on, and the scrollers kept still while the drag has the touch */
    Windows::UI::Xaml::DispatcherTimer^ hold_timer;
    Windows::UI::Xaml::Input::Pointer^ held;
    Platform::WeakReference src;
    std::vector<ScrollViewer^> locked;
    std::vector<ScrollMode> locked_v, locked_h;
    /* the scrollers the finger went down in, and where each stood then:
       one that has moved since has the touch, whatever the travel says */
    std::vector<ScrollViewer^> under;
    std::vector<double> under_x, under_y;
    /* the touch */
    bool     tracking, active, failed, hold_pending;
    unsigned pointer;
    double   last_x, last_y;        /* window position of the previous event */
    double   tr_x, tr_y;            /* travel since the finger went down */
    double   off_x, off_y;          /* travel used up before the drag began */
    float    down[4];               /* down point: in the view, in the window */
    double   down_ms;
    ULONGLONG down_tick;            /* the same moment by the tick count */
    bool     by_manip;              /* a sideways drag, followed by manipulation events */
    int      moves, begin_moves;
    /* velocity: the last samples of (time, travel) */
    double   vt[20], vx[20], vy[20];
    int      vn;
    bool     hooked;
};
static std::map<int32_t, PanState> s_pans;

#define RK_PAN_WORKLET        734
#define RK_PAN_WORKLET_AXIS   735
#define RK_PAN_WORKLET_CONFIG 739
#define PAN_SLOP              8.0

static bool range_left(const PanRange &r, double v) { return r.present && (v < r.lo || v > r.hi); }

/* One number of the config list.  The tree keeps list elements as 32-bit
   words: a double as its float's bits, an integer as itself.  No float
   used here has bits that read as a small integer, so that tells them
   apart. */
static double pan_number(const VtProp *p, int i)
{
    if (!p || i < 0 || i >= p->v.arr.nwords) return -1;
    int32_t w = p->v.arr.words[i];
    if (w > -65536 && w < 65536) return (double)w;
    float f;
    memcpy(&f, &w, 4);
    return f;
}

static PanRange pan_range(const VtProp *p, int i, int fallback)
{
    PanRange r;
    r.present = false;
    r.lo = r.hi = 0;
    bool have = p && i + 1 < p->v.arr.nwords;
    double lo = pan_number(p, i), hi = pan_number(p, i + 1);
    if (have && lo == lo && hi == hi && lo <= hi) {
        r.present = true;
        r.lo = lo;
        r.hi = hi;
    } else {
        double sym = pan_number(p, fallback);       /* a symmetric offset instead */
        if (sym >= 0) { r.present = true; r.lo = -sym; r.hi = sym; }
    }
    return r;
}

static void pan_configure(PanState &P, const ViewNode *node)
{
    const char *axis = view_tree_node_str(node, RK_PAN_WORKLET_AXIS);
    P.axis = axis && strcmp(axis, "x") == 0 ? 1 : axis && strcmp(axis, "y") == 0 ? 2 : 0;
    const VtProp *cfg = find_prop(node, RK_PAN_WORKLET_CONFIG);
    if (cfg && (cfg->tag != WV_ARR || cfg->v.arr.nwords <= 0)) cfg = NULL;
    P.active_x = pan_range(cfg, 9, 0);
    P.active_y = pan_range(cfg, 11, 1);
    P.fail_x = pan_range(cfg, 13, 2);
    P.fail_y = pan_range(cfg, 15, 3);
    P.hit.clear();
    int n = cfg ? (int)pan_number(cfg, 17) : 0;
    if (n < 0) n = 0;
    for (int i = 0; cfg && i < n && 21 + 4 * i < cfg->v.arr.nwords; i++)
        P.hit.push_back(Windows::Foundation::Rect(
            (float)pan_number(cfg, 18 + 4 * i), (float)pan_number(cfg, 19 + 4 * i),
            (float)pan_number(cfg, 20 + 4 * i), (float)pan_number(cfg, 21 + 4 * i)));
    double hold = cfg ? pan_number(cfg, 18 + 4 * n) : 0;
    P.hold_ms = hold > 0 && hold < 1e7 ? hold : 0;
    double along = cfg ? pan_number(cfg, 19 + 4 * n) : 0;
    double dist = cfg ? pan_number(cfg, 20 + 4 * n) : -1;
    P.decide = (along == 1 || along == 2) && dist >= 0 && dist < 1e7 ? (int)along : 0;
    P.decide_distance = dist;
    P.count_moves = cfg && pan_number(cfg, 23 + 4 * n) == 1;
}

/* A drag that only ever goes sideways.  Inside a list that scrolls up and
   down the phone stops reporting a finger's moves as soon as it travels
   (the list takes the touch), but hands a sideways drag back as a
   manipulation to an element that asks for TranslateX: such pans follow
   those events instead. */
static bool pan_sideways(const PanState &P)
{
    if (P.hold_ms > 0) return false;        /* a hold-then-drag needs the first moves */
    if (P.axis == 1 || P.decide == 1) return true;
    return P.axis == 0 && P.active_x.present && !P.active_y.present;
}

static void pan_sample(PanState &P, double ms)
{
    if (P.vn > 0 && P.vt[P.vn - 1] == ms) {
        P.vx[P.vn - 1] = P.tr_x;
        P.vy[P.vn - 1] = P.tr_y;
        return;
    }
    if (P.vn == 20) {
        memmove(P.vt, P.vt + 1, 19 * sizeof(double));
        memmove(P.vx, P.vx + 1, 19 * sizeof(double));
        memmove(P.vy, P.vy + 1, 19 * sizeof(double));
        P.vn = 19;
    }
    P.vt[P.vn] = ms;
    P.vx[P.vn] = P.tr_x;
    P.vy[P.vn] = P.tr_y;
    P.vn++;
}

/* dp per second: the slope of a line through the last 100 ms of samples,
   or the last segment alone when the finger had paused (a gap over 40 ms) */
static void pan_velocity(const PanState &P, double *vx, double *vy)
{
    *vx = *vy = 0;
    if (P.vn < 2) return;
    int last = P.vn - 1;
    double dt = P.vt[last] - P.vt[last - 1];
    if (dt > 40) {
        *vx = (P.vx[last] - P.vx[last - 1]) * 1000 / dt;
        *vy = (P.vy[last] - P.vy[last - 1]) * 1000 / dt;
        return;
    }
    double n = 0, st = 0, stt = 0, sx = 0, sy = 0, sxt = 0, syt = 0;
    for (int i = last; i >= 0; i--) {
        double age = P.vt[last] - P.vt[i];
        if (age > 100) break;
        double t = -age;
        n++; st += t; stt += t * t;
        sx += P.vx[i]; sy += P.vy[i];
        sxt += P.vx[i] * t; syt += P.vy[i] * t;
    }
    double den = n * stt - st * st;
    if (n >= 2 && den > 0) {
        *vx = (n * sxt - sx * st) / den * 1000;
        *vy = (n * syt - st * sy) / den * 1000;
    }
}

static void pan_send(int32_t id, PanState &P, int state)
{
    float f[11];
    double vx, vy;
    pan_velocity(P, &vx, &vy);
    f[0] = (float)(P.tr_x - P.off_x);
    f[1] = (float)(P.tr_y - P.off_y);
    f[2] = (float)vx;
    f[3] = (float)vy;
    f[4] = P.down[0]; f[5] = P.down[1]; f[6] = P.down[2]; f[7] = P.down[3];
    f[8] = (float)P.off_x;
    f[9] = (float)P.off_y;
    if (P.count_moves) {
        f[10] = (float)P.begin_moves;
    } else {
        uint32_t nan = 0x7fc00000u;
        memcpy(&f[10], &nan, 4);
    }
    host_motion_pan(id, state, f);
}

/* 0 wait, 1 begin, -1 fail: what the travel so far says (z1's decide) */
static int pan_decide(const PanState &P, double dx, double dy)
{
    if (range_left(P.fail_x, dx) || range_left(P.fail_y, dy)) return -1;
    bool along_x = P.decide != 2;
    double along = fabs(along_x ? dx : dy), cross = fabs(along_x ? dy : dx);
    if (P.decide && (along > cross ? along : cross) >= P.decide_distance && cross > along) return -1;
    if (P.active_x.present || P.active_y.present) {
        bool left = range_left(P.active_x, dx) || range_left(P.active_y, dy);
        return left && (!P.decide || along > cross) ? 1 : 0;
    }
    if (P.axis == 1) return fabs(dx) > PAN_SLOP && fabs(dx) > fabs(dy) ? 1 : 0;
    if (P.axis == 2) return fabs(dy) > PAN_SLOP && fabs(dy) > fabs(dx) ? 1 : 0;
    return sqrt(dx * dx + dy * dy) > PAN_SLOP ? 1 : 0;
}

/* How far the scrollers the finger went down in have moved since. */
static double pan_scrolled(const PanState &P)
{
    double most = 0;
    for (size_t i = 0; i < P.under.size(); i++) {
        try {
            double d = fabs(P.under[i]->VerticalOffset - P.under_y[i]);
            double e = fabs(P.under[i]->HorizontalOffset - P.under_x[i]);
            if (d > most) most = d;
            if (e > most) most = e;
        } catch (...) { }
    }
    return most;
}

/* The scrollers between where the finger went down and the window, and
   where each stands now. */
static void pan_note_scrollers(PanState &P, Object^ source)
{
    P.under.clear();
    P.under_x.clear();
    P.under_y.clear();
    auto at = dynamic_cast<DependencyObject^>(source);
    for (int guard = 0; at != nullptr && guard < 200; guard++) {
        if (auto sv = dynamic_cast<ScrollViewer^>(at)) {
            P.under.push_back(sv);
            P.under_x.push_back(sv->HorizontalOffset);
            P.under_y.push_back(sv->VerticalOffset);
        }
        at = VisualTreeHelper::GetParent(at);
    }
}

/* The travel is in P.tr_x/y as of ms: wait, fail, begin the drag or carry
   it on.  True while the drag is on. */
static bool pan_travel(int32_t id, PanState &P, double ms)
{
    pan_sample(P, ms);
    double dx = P.tr_x - P.off_x, dy = P.tr_y - P.off_y;
    if (P.active) {
        pan_send(id, P, 2);
        return true;
    }
    if (P.failed) return false;
    if (P.hold_pending) {
        if (ms - P.down_ms < P.hold_ms) {
            if (dx * dx + dy * dy > PAN_SLOP * PAN_SLOP) P.failed = true;   /* moved before the hold */
            return false;
        }
        P.hold_pending = false;
    }
    /* A scroller under the finger that has moved has the touch.  A
       sideways drag is followed by the phone's manipulation, and while a
       list scrolls that hears the finger's drift across but little of
       the travel along, which the list took: by the travel alone the
       drift would begin the drag, and the panels would wobble beside the
       scrolling list. */
    double scrolled = pan_scrolled(P);
    if (scrolled > PAN_SLOP) {
        static int s_said = 0;
        if (s_said < 20) {
            char lb[140];
            s_said++;
            _snprintf(lb, sizeof(lb), "[pan] node %d: a scroller moved %.0f under the finger (travel %.0f,%.0f): not a drag",
                      (int)id, scrolled, dx, dy);
            lb[sizeof(lb) - 1] = 0;
            host_log(lb);
        }
        P.failed = true;
        return false;
    }
    int verdict = pan_decide(P, dx, dy);
    if (verdict < 0) { P.failed = true; return false; }
    if (verdict == 0) return false;
    {
        static int s_said = 0;
        if (s_said < 40) {
            char lb[140];
            s_said++;
            _snprintf(lb, sizeof(lb), "[pan] node %d: a drag begins at %.0f,%.0f after %d moves%s",
                      (int)id, dx, dy, P.moves, P.by_manip ? " (manipulation)" : "");
            lb[sizeof(lb) - 1] = 0;
            host_log(lb);
        }
    }

    /* the drag begins: the travel so far is set aside, unless it took a hold */
    P.active = true;
    P.begin_moves = P.moves;
    if (P.hold_ms > 0) { P.off_x = P.off_y = 0; }
    else { P.off_x = P.tr_x; P.off_y = P.tr_y; }
    press_hide();
    pan_send(id, P, 1);
    return true;
}

/* The touch a hold-then-drag had is over (or never became one): its
   scrollers scroll again. */
static void pan_unlock(PanState &P)
{
    for (size_t i = 0; i < P.locked.size(); i++) {
        try {
            P.locked[i]->VerticalScrollMode = P.locked_v[i];
            P.locked[i]->HorizontalScrollMode = P.locked_h[i];
        } catch (...) { }
    }
    P.locked.clear();
    P.locked_v.clear();
    P.locked_h.clear();
    if (P.hold_timer) P.hold_timer->Stop();
    P.held = nullptr;
}

/* The hold time of a hold-then-drag is up and the finger has stayed put.
   As Leyline's recogniser does at its timeout (oh/y1 case 0, z1.a,
   p3.takeTouch): the pan takes the touch from the scrollers under it, and
   with no ranges for the travel to leave it begins at once, at no travel.
   No move comes while a finger rests, so this cannot wait for one; and by
   the first move the phone's scroller would have the finger for good.
   (The server bar: hold a server, and the drag that follows moves it.) */
static void pan_hold_due(int32_t id)
{
    auto it = s_pans.find(id);
    auto rit = s_nodes.find(id);
    if (it == s_pans.end() || rit == s_nodes.end()) return;
    PanState &P = it->second;
    if (!P.tracking || !P.hold_pending || P.failed || P.active) return;
    P.hold_pending = false;
    UIElement^ el = rit->second.el;
    UIElement^ first = nullptr;
    bool cancelled = false, captured = false;
    DependencyObject^ at = P.src.Resolve<DependencyObject>();
    for (int guard = 0; at != nullptr && guard < 200; guard++) {
        if (at == static_cast<DependencyObject^>(el)) break;
        if (!first) first = dynamic_cast<UIElement^>(at);
        if (auto sv = dynamic_cast<ScrollViewer^>(at)) {
            P.locked.push_back(sv);
            P.locked_v.push_back(sv->VerticalScrollMode);
            P.locked_h.push_back(sv->HorizontalScrollMode);
            sv->VerticalScrollMode = ScrollMode::Disabled;
            sv->HorizontalScrollMode = ScrollMode::Disabled;
        }
        at = VisualTreeHelper::GetParent(at);
    }
    try { if (first) cancelled = first->CancelDirectManipulations(); } catch (...) { }
    try { if (P.held) captured = el->CapturePointer(P.held); } catch (...) { }
    bool ranged = P.active_x.present || P.active_y.present || P.fail_x.present || P.fail_y.present;
    if (!ranged) {
        P.active = true;
        P.begin_moves = P.moves;
        P.off_x = P.off_y = 0;
        press_hide();
        pan_send(id, P, 1);
    }
    char lb[200];
    _snprintf(lb, sizeof(lb), "[pan] node %d: held %.0f ms; %s; %u scrollers stilled, manipulation %s, pointer %s",
              (int)id, P.hold_ms, ranged ? "waits for the travel to leave its ranges" : "begins",
              (unsigned)P.locked.size(), cancelled ? "cancelled" : "not cancelled", captured ? "captured" : "not captured");
    lb[sizeof(lb) - 1] = 0;
    host_log(lb);
}

static void pan_pressed(int32_t id, UIElement^ el, PointerRoutedEventArgs^ e)
{
    auto it = s_pans.find(id);
    if (it == s_pans.end()) return;
    PanState &P = it->second;
    /* one finger: a second one is not followed.  (A sideways pan is not
       told when a touch it was watching came to nothing, so a new press
       starts it afresh.) */
    if (P.tracking && (P.active || !P.by_manip)) return;
    auto in_view = e->GetCurrentPoint(el);
    auto in_window = e->GetCurrentPoint(nullptr);
    if (P.active) pan_send(id, P, 4);
    P.tracking = true;
    P.active = false;
    P.pointer = e->Pointer->PointerId;
    P.last_x = in_window->Position.X;
    P.last_y = in_window->Position.Y;
    P.tr_x = P.tr_y = P.off_x = P.off_y = 0;
    P.down[0] = in_view->Position.X;
    P.down[1] = in_view->Position.Y;
    P.down[2] = in_window->Position.X;
    P.down[3] = in_window->Position.Y;
    P.down_ms = in_window->Timestamp / 1000.0;
    P.down_tick = GetTickCount64();
    P.moves = P.begin_moves = 0;
    bool inside = P.hit.empty();
    for (size_t i = 0; !inside && i < P.hit.size(); i++) {
        const auto &r = P.hit[i];
        inside = P.down[0] >= r.X && P.down[0] <= r.X + r.Width &&
                 P.down[1] >= r.Y && P.down[1] <= r.Y + r.Height;
    }
    P.failed = !inside;
    P.hold_pending = !P.failed && P.hold_ms > 0;
    P.vn = 0;
    pan_sample(P, P.down_ms);
    pan_unlock(P);
    pan_note_scrollers(P, e->OriginalSource);
    if (P.hold_pending) {
        P.held = e->Pointer;
        P.src = Platform::WeakReference(e->OriginalSource);
        if (!P.hold_timer) {
            P.hold_timer = ref new DispatcherTimer();
            P.hold_timer->Tick += ref new Windows::Foundation::EventHandler<Object^>(
                [id](Object^, Object^) {
                    auto p = s_pans.find(id);
                    if (p != s_pans.end() && p->second.hold_timer) p->second.hold_timer->Stop();
                    try { pan_hold_due(id); } catch (...) { host_log("[pan] the hold threw"); }
                });
        }
        Windows::Foundation::TimeSpan ts;
        ts.Duration = (long long)(P.hold_ms * 10000.0);
        P.hold_timer->Interval = ts;
        P.hold_timer->Start();
    }
}

static void pan_moved(int32_t id, UIElement^ el, PointerRoutedEventArgs^ e)
{
    auto it = s_pans.find(id);
    if (it == s_pans.end()) return;
    PanState &P = it->second;
    if (!P.tracking || P.by_manip || e->Pointer->PointerId != P.pointer) return;
    auto pt = e->GetCurrentPoint(nullptr);
    double ms = pt->Timestamp / 1000.0;
    P.moves++;
    P.tr_x += pt->Position.X - P.last_x;
    P.tr_y += pt->Position.Y - P.last_y;
    P.last_x = pt->Position.X;
    P.last_y = pt->Position.Y;
    bool was_active = P.active;
    if (!pan_travel(id, P, ms)) return;
    if (!was_active) {
        try { el->CapturePointer(e->Pointer); } catch (...) { }
    }
    e->Handled = true;
}

/* A sideways pan's drag, as the phone's manipulation reports it: the
   travel since the manipulation began, or (ended) that it is over. */
static void pan_manipulated(int32_t id, double tx, double ty, bool ended)
{
    auto it = s_pans.find(id);
    if (it == s_pans.end()) return;
    PanState &P = it->second;
    if (!P.by_manip || !P.tracking) return;
    double ms = P.down_ms + (double)(GetTickCount64() - P.down_tick);
    if (!ended) {
        P.moves++;
        P.tr_x = tx;
        P.tr_y = ty;
        pan_travel(id, P, ms);
        return;
    }
    if (P.active) {
        pan_sample(P, ms);
        pan_send(id, P, 3);
    }
    P.active = P.tracking = false;
    P.vn = 0;
}

static void pan_released(int32_t id, UIElement^ el, PointerRoutedEventArgs^ e, bool up)
{
    auto it = s_pans.find(id);
    if (it == s_pans.end()) return;
    PanState &P = it->second;
    if (!P.tracking || e->Pointer->PointerId != P.pointer) return;
    /* while the drag holds the pointer, a child losing its own capture
       (to us) is not the end of the touch */
    if (!up && P.active && e->OriginalSource != static_cast<Object^>(el)) return;
    /* nor is the phone taking the touch for a manipulation: that is how a
       sideways pan gets its drag */
    if (!up && P.by_manip) return;
    if (P.active) {
        if (up) {
            auto pt = e->GetCurrentPoint(nullptr);
            P.tr_x += pt->Position.X - P.last_x;
            P.tr_y += pt->Position.Y - P.last_y;
            pan_sample(P, pt->Timestamp / 1000.0);
        }
        pan_send(id, P, up ? 3 : 4);
        e->Handled = true;
        if (P.hold_ms > 0) {
            char lb[120];
            _snprintf(lb, sizeof(lb), "[pan] node %d: the held drag %s at %.0f,%.0f", (int)id,
                      up ? "ended" : "was cancelled", P.tr_x - P.off_x, P.tr_y - P.off_y);
            lb[sizeof(lb) - 1] = 0;
            host_log(lb);
        }
    }
    bool was_active = P.active;
    P.active = false;
    P.tracking = false;
    P.vn = 0;
    pan_unlock(P);
    if (up || !P.by_manip) P.under.clear();
    if (was_active) {
        try { el->ReleasePointerCapture(e->Pointer); } catch (...) { }
    }
}

/* The node has (or no longer has) a panWorklet. */
static void pan_update(const ViewNode *node, Realized &r)
{
    const VtProp *prog = find_prop(node, RK_PAN_WORKLET);
    bool wants = prog && prog->tag == WV_ARR && prog->v.arr.nwords > 0;
    auto it = s_pans.find(node->id);
    if (!wants) {
        if (it != s_pans.end()) {
            if (it->second.active) pan_send(node->id, it->second, 4);
            pan_unlock(it->second);
            it->second.tracking = it->second.active = false;
            it->second.failed = true;       /* the hooks stay on the element, with nothing to do */
        }
        return;
    }
    if (it == s_pans.end()) {
        PanState fresh;
        memset(&fresh.tracking, 0, sizeof(PanState) - offsetof(PanState, tracking));
        it = s_pans.insert(std::make_pair(node->id, fresh)).first;
    }
    PanState &P = it->second;
    pan_configure(P, node);
    if (P.hold_ms > 0) {
        static std::set<int32_t> s_said;
        if (s_said.size() < 20 && s_said.insert(node->id).second) {
            char lb[200];
            _snprintf(lb, sizeof(lb), "[pan] node %d is a hold-then-drag: %.0f ms, axis %d, ranges x%d y%d fail x%d y%d, %u hit rects",
                      (int)node->id, P.hold_ms, P.axis, (int)P.active_x.present, (int)P.active_y.present,
                      (int)P.fail_x.present, (int)P.fail_y.present, (unsigned)P.hit.size());
            lb[sizeof(lb) - 1] = 0;
            host_log(lb);
        }
    }
    bool sideways = pan_sideways(P);
    if (sideways != P.by_manip || !P.hooked) {
        if (!P.tracking) P.by_manip = sideways;
        using Windows::UI::Xaml::Input::ManipulationModes;
        r.el->ManipulationMode = sideways ? (ManipulationModes::TranslateX | ManipulationModes::System)
                                          : ManipulationModes::System;
    }
    if (P.hooked) return;
    P.hooked = true;
    int32_t id = node->id;
    UIElement^ el = r.el;
    Platform::WeakReference weak(el);
    /* a sideways drag; one that began on a row with a pan of its own
       comes by here too, as the touch does on its way up */
    el->AddHandler(UIElement::ManipulationDeltaEvent, ref new ManipulationDeltaEventHandler(
        [id](Object^, ManipulationDeltaRoutedEventArgs^ e) {
            try { pan_manipulated(id, e->Cumulative.Translation.X, e->Cumulative.Translation.Y, false); } catch (...) { }
        }), true);
    el->AddHandler(UIElement::ManipulationCompletedEvent, ref new ManipulationCompletedEventHandler(
        [id](Object^, ManipulationCompletedRoutedEventArgs^ e) {
            try { pan_manipulated(id, e->Cumulative.Translation.X, e->Cumulative.Translation.Y, true); } catch (...) { }
        }), true);
    /* handled events too: a child that takes the press must not hide the
       touch from the pan around it */
    el->AddHandler(UIElement::PointerPressedEvent, ref new PointerEventHandler(
        [id, weak](Object^, PointerRoutedEventArgs^ e) {
            auto self = weak.Resolve<UIElement>();
            UiPhase ph("input");
            if (self) { try { pan_pressed(id, self, e); } catch (...) { } }
        }), true);
    el->AddHandler(UIElement::PointerMovedEvent, ref new PointerEventHandler(
        [id, weak](Object^, PointerRoutedEventArgs^ e) {
            auto self = weak.Resolve<UIElement>();
            UiPhase ph("input");
            if (self) { try { pan_moved(id, self, e); } catch (...) { } }
        }), true);
    el->AddHandler(UIElement::PointerReleasedEvent, ref new PointerEventHandler(
        [id, weak](Object^, PointerRoutedEventArgs^ e) {
            auto self = weak.Resolve<UIElement>();
            UiPhase ph("input");
            if (self) { try { pan_released(id, self, e, true); } catch (...) { } }
        }), true);
    el->AddHandler(UIElement::PointerCanceledEvent, ref new PointerEventHandler(
        [id, weak](Object^, PointerRoutedEventArgs^ e) {
            auto self = weak.Resolve<UIElement>();
            if (self) { try { pan_released(id, self, e, false); } catch (...) { } }
        }), true);
    el->AddHandler(UIElement::PointerCaptureLostEvent, ref new PointerEventHandler(
        [id, weak](Object^, PointerRoutedEventArgs^ e) {
            auto self = weak.Resolve<UIElement>();
            if (self) { try { pan_released(id, self, e, false); } catch (...) { } }
        }), true);
}

/* A tap that reached a list unclaimed belongs to the row it landed in, if
   the guest listens for rowPress (the server list does: its rows have no
   press of their own). */
/* The position in the whole list of the row that source lies in, if
   list_id is a list listening for the event; else -1. */
static int32_t row_index_at(int32_t list_id, Object^ source, const char *event);

static bool row_tap(int32_t list_id, TappedRoutedEventArgs^ e)
{
    int32_t index = row_index_at(list_id, e->OriginalSource, "rowPress");
    if (index < 0) return false;
    press_hide();
    host_row_press(list_id, index);
    return true;
}

static int32_t row_index_at(int32_t list_id, Object^ source, const char *event)
{
    auto it = s_nodes.find(list_id);
    if (it == s_nodes.end() || it->second.vk != PVK_LIST || !it->second.container)
        return -1;
    DependencyObject^ rows = it->second.container;
    DependencyObject^ row = nullptr;
    auto at = dynamic_cast<DependencyObject^>(source);
    for (int guard = 0; at && guard < 200; guard++) {
        auto parent = VisualTreeHelper::GetParent(at);
        if (parent == rows) { row = at; break; }
        at = parent;
    }
    if (!row) return -1;

    int32_t index = -1;
    view_tree_lock();
    const ViewNode *n = view_tree_get(list_id);
    if (n && view_tree_node_has_event(n, event)) {
        for (int32_t i = 0; i < n->nchildren; i++) {
            auto c = s_nodes.find(n->children[i]);
            if (c == s_nodes.end() || static_cast<DependencyObject^>(c->second.el) != row) continue;
            double first = 0;
            prop_number(n, PROP_FIRST, &first);
            index = (int32_t)first + i;
            break;
        }
    }
    view_tree_unlock();
    return index;
}

/* ---- Creating the element for a node (once per CREATE) ---- */

/* ---- Taps, holds and presses ----
 * The events bubble, so the root panel hears them all: three handlers
 * there instead of three on every element (a delegate and a call into
 * XAML each, on hundreds of elements a screen).  The elements on the way
 * up from where the finger is are asked in turn, deepest first, as their
 * own handlers were. */
static std::map<void *, int32_t> s_by_element;

static void *element_key(DependencyObject^ el)
{
    return reinterpret_cast<void *>(el);
}

static void element_remember(UIElement^ el, int32_t id)
{
    if (el) s_by_element[element_key(el)] = id;
}

static void element_forget(UIElement^ el)
{
    if (el) s_by_element.erase(element_key(el));
}

/* A list that moves across the screen while it scrolls, and what above it
   has a sideways transform: the list is said to nudge to one side as it is
   flung, and nothing in the log said why. */
static void list_watch_x(int32_t id, ListState &L)
{
    static int s_said = 0;
    if (!s_root_panel) return;
    double x = 0, w = L.sv->ActualWidth, rw = L.rows->ActualWidth;
    try {
        x = L.sv->TransformToVisual(s_root_panel)->TransformPoint(Windows::Foundation::Point(0, 0)).X;
    } catch (...) { return; }
    bool moved = L.last_x >= 0 && (fabs(x - L.last_x) >= 1 || fabs(w - L.last_w) >= 1 || fabs(rw - L.last_rw) >= 1);
    double was_x = L.last_x, was_w = L.last_w, was_rw = L.last_rw;
    L.last_x = x;
    L.last_w = w;
    L.last_rw = rw;
    if (!moved || !L.manip || s_said >= 60) return;     /* while it scrolls only */
    s_said++;
    char lb[400];
    int at = _snprintf(lb, sizeof(lb), "[azimuth] list %d moved across: x %.1f -> %.1f, width %.0f -> %.0f, rows %.0f -> %.0f wide; turned:",
                       (int)id, was_x, x, was_w, w, was_rw, rw);
    DependencyObject^ p = L.sv;
    for (int guard = 0; p && guard < 60 && at > 0 && at < (int)sizeof(lb) - 40; guard++) {
        auto ui = dynamic_cast<UIElement^>(p);
        auto ct = ui ? dynamic_cast<CompositeTransform^>(ui->RenderTransform) : nullptr;
        if (ct && (fabs(ct->TranslateX) >= 0.5 || fabs(ct->ScaleX - 1) > 0.001)) {
            auto f = s_by_element.find(element_key(p));
            at += _snprintf(lb + at, sizeof(lb) - at, " #%d tx %.1f sx %.3f",
                            f != s_by_element.end() ? (int)f->second : -1, ct->TranslateX, ct->ScaleX);
        }
        p = VisualTreeHelper::GetParent(p);
    }
    lb[sizeof(lb) - 1] = 0;
    host_log(lb);
}

/* The nodes from the event's source up to the root, deepest first. */
static void nodes_under(Object^ source, std::vector<int32_t> &ids)
{
    auto at = dynamic_cast<DependencyObject^>(source);
    for (int guard = 0; at && guard < 300; guard++) {
        if (at == static_cast<DependencyObject^>(s_root_panel)) break;
        auto hit = s_by_element.find(element_key(at));
        if (hit != s_by_element.end()) {
            auto r = s_nodes.find(hit->second);
            if (r != s_nodes.end() && r->second.vk != PVK_INPUT) ids.push_back(hit->second);
        }
        at = VisualTreeHelper::GetParent(at);
    }
}

/* (The three handlers are kept out of line: inlined into the lambdas that
   call them, root_holding kills the release build's whole-program
   optimiser, C1001 in ptinl.c.) */
static __declspec(noinline) void root_tapped(Object^, TappedRoutedEventArgs^ e)
{
    std::vector<int32_t> ids;
    nodes_under(e->OriginalSource, ids);
    for (size_t i = 0; i < ids.size(); i++) {
        int32_t nid = ids[i];
        /* The real guest marks pressable nodes of any kind by listing
           "press" in "on", and may do so in a later UPDATE: decide now. */
        bool pressable;
        view_tree_lock();
        const ViewNode *n = view_tree_get(nid);
        pressable = n && node_pressable(n);
        view_tree_unlock();
        if (pressable) {
            press_hide();
            host_press(nid);
            e->Handled = true;
            return;
        }
        if (row_tap(nid, e)) {
            e->Handled = true;
            return;
        }
    }
}

/* a finger held down: the view's own longPress, else the row's (a
   message's context menu comes from its list's rowLongPress) */
static __declspec(noinline) void root_holding(Object^, HoldingRoutedEventArgs^ e)
{
    if (e->HoldingState != Windows::UI::Input::HoldingState::Started) return;
    std::vector<int32_t> ids;
    nodes_under(e->OriginalSource, ids);
    for (size_t i = 0; i < ids.size(); i++) {
        int32_t nid = ids[i];
        bool listens;
        view_tree_lock();
        const ViewNode *n = view_tree_get(nid);
        listens = n && view_tree_node_has_event(n, "longPress");
        view_tree_unlock();
        if (listens) {
            press_hide();
            host_long_press(nid);
            e->Handled = true;
            return;
        }
        int32_t index = row_index_at(nid, e->OriginalSource, "rowLongPress");
        if (index >= 0) {
            press_hide();
            host_row_long_press(nid, index);
            e->Handled = true;
            return;
        }
    }
}

/* A press on a row of a list that listens for rowPressDown, until it is
   released (see host_row_press_release). */
struct RowPress { int32_t list; unsigned int pointer; double x, y; bool release; };
static RowPress s_row_press;

static void row_press_end(const char *why)
{
    if (!s_row_press.list) return;
    int32_t list = s_row_press.list;
    bool release = s_row_press.release;
    s_row_press.list = 0;
    if (release) host_row_press_release(list, why);
}

static void row_press_begin(const std::vector<int32_t> &ids, PointerRoutedEventArgs^ e)
{
    row_press_end("another press");
    for (size_t i = 0; i < ids.size(); i++) {
        int32_t index = row_index_at(ids[i], e->OriginalSource, "rowPressDown");
        if (index < 0) continue;
        bool release;
        view_tree_lock();
        const ViewNode *n = view_tree_get(ids[i]);
        release = n && view_tree_node_has_event(n, "rowPressRelease");
        view_tree_unlock();
        auto pt = e->GetCurrentPoint(s_root_panel)->Position;
        s_row_press.list = ids[i];
        s_row_press.pointer = e->Pointer->PointerId;
        s_row_press.x = pt.X;
        s_row_press.y = pt.Y;
        s_row_press.release = release;
        host_row_press_down(ids[i], index);
        return;
    }
}

static __declspec(noinline) void root_pointer_moved(Object^, PointerRoutedEventArgs^ e)
{
    if (!s_row_press.list || e->Pointer->PointerId != s_row_press.pointer) return;
    auto pt = e->GetCurrentPoint(s_root_panel)->Position;
    double dx = pt.X - s_row_press.x, dy = pt.Y - s_row_press.y;
    if (dx * dx + dy * dy > 8.0 * 8.0) row_press_end("moved");      /* Android's touch slop, 8 dp */
}

static __declspec(noinline) void root_pointer_up(PointerRoutedEventArgs^ e, const char *why)
{
    if (s_row_press.list && e->Pointer->PointerId == s_row_press.pointer) row_press_end(why);
}

/* the deepest pressable element shows the press */
static __declspec(noinline) void root_pressed(Object^, PointerRoutedEventArgs^ e)
{
    if (s_press_pointer == e->Pointer->PointerId) return;
    std::vector<int32_t> ids;
    nodes_under(e->OriginalSource, ids);
    row_press_begin(ids, e);
    for (size_t i = 0; i < ids.size(); i++) {
        int32_t nid = ids[i];
        bool pressable, quiet;
        view_tree_lock();
        const ViewNode *n = view_tree_get(nid);
        pressable = n && (node_pressable(n) || view_tree_node_has_event(n, "longPress"));
        quiet = n && prop_is(n, RK_PRESS_FEEDBACK, "none");
        view_tree_unlock();
        if (!pressable) continue;
        s_press_pointer = e->Pointer->PointerId;
        auto r = s_nodes.find(nid);
        if (!quiet && r != s_nodes.end()) press_show(dynamic_cast<FrameworkElement^>(r->second.el));
        return;
    }
}

static void root_listen(void)
{
    static bool listening = false;
    if (listening || !s_root_panel) return;
    listening = true;
    s_root_panel->Tapped += ref new TappedEventHandler(
        [](Object^ o, TappedRoutedEventArgs^ e) { try { root_tapped(o, e); } catch (...) { } });
    s_root_panel->Holding += ref new HoldingEventHandler(
        [](Object^ o, HoldingRoutedEventArgs^ e) { try { root_holding(o, e); } catch (...) { } });
    /* handled presses too: a control that takes the press for itself did
       not keep it from the elements inside it */
    s_root_panel->AddHandler(UIElement::PointerPressedEvent, ref new PointerEventHandler(
        [](Object^ o, PointerRoutedEventArgs^ e) { UiPhase ph("input"); try { root_pressed(o, e); } catch (...) { } }), true);
    s_root_panel->AddHandler(UIElement::PointerMovedEvent, ref new PointerEventHandler(
        [](Object^ o, PointerRoutedEventArgs^ e) { try { root_pointer_moved(o, e); } catch (...) { } }), true);
    s_root_panel->AddHandler(UIElement::PointerReleasedEvent, ref new PointerEventHandler(
        [](Object^, PointerRoutedEventArgs^ e) { try { root_pointer_up(e, "lifted"); } catch (...) { } }), true);
    s_root_panel->AddHandler(UIElement::PointerCanceledEvent, ref new PointerEventHandler(
        [](Object^, PointerRoutedEventArgs^ e) { try { root_pointer_up(e, "cancelled"); } catch (...) { } }), true);
    s_root_panel->AddHandler(UIElement::PointerCaptureLostEvent, ref new PointerEventHandler(
        [](Object^, PointerRoutedEventArgs^ e) { try { root_pointer_up(e, "capture lost"); } catch (...) { } }), true);
}

/* ---- portals ----
 * Leyline lets a view be shown somewhere other than where it is in the
 * tree: a node with portalKey (the content, e.g. a call's video) is drawn
 * over a node with portalSlot (e.g. a participant's tile), wherever the
 * motion engine places it.  The host tells the engine where each slot is
 * (PortalNative.nativeSlot: x, y, w, h, radius in dp) and the engine
 * answers with placements: key, x, y, w, h, radius, visible.  Android lays
 * the content out over the rect in an overlay; here the content becomes
 * the first child of the slot whose rect the placement is (so it is clipped
 * and rounded with the tile, under its name and icons), and stays where it
 * is in the tree while it is in no slot. */
#define RK_PORTAL_KEY     736
#define RK_PORTAL_SLOT    737

extern "C" void host_motion_slot(int32_t slot, const float rect[5]);

struct PortalSlot { int32_t node; float x, y, w, h; bool told; };
static std::map<int32_t, PortalSlot> s_pslots;        /* slot id -> its node and rect */
static std::map<int32_t, int32_t> s_portal_content;   /* key -> content node */
static std::map<int32_t, int32_t> s_portal_at;        /* key -> slot node it is in */
static std::set<int32_t> s_portal_dirty;              /* nodes whose children changed by it */
static Windows::UI::Xaml::DispatcherTimer^ s_portal_timer;

/* An array prop's first word, as it is: slot ids and portal keys are
   32-bit hashes (0x700004ec), not numbers to convert. */
static bool prop_first_word(const ViewNode *node, uint16_t key, int32_t *out)
{
    for (int32_t i = 0; i < node->prop_count; i++) {
        const auto &p = node->props[i];
        if (p.key != key) continue;
        if (p.tag == WV_I32) { *out = p.v.i32; return true; }
        if (p.tag == WV_F64) { *out = (int32_t)(int64_t)p.v.f64; return true; }
        if (p.tag != WV_ARR || p.v.arr.nwords < 1 || !p.v.arr.words) return false;
        *out = p.v.arr.words[0];
        return true;
    }
    return false;
}

static void portal_report_slots(void)
{
    if (!s_root_panel) return;
    for (auto it = s_pslots.begin(); it != s_pslots.end(); ++it) {
        auto n = s_nodes.find(it->second.node);
        if (n == s_nodes.end()) continue;
        auto fe = dynamic_cast<FrameworkElement^>(n->second.el);
        if (!fe) continue;
        float x = 0, y = 0, w = (float)fe->ActualWidth, h = (float)fe->ActualHeight;
        try {
            auto pt = fe->TransformToVisual(s_root_panel)->TransformPoint(Windows::Foundation::Point(0, 0));
            x = pt.X; y = pt.Y;
        } catch (...) { continue; }   /* not in the visual tree */
        if (w <= 0 || h <= 0) continue;     /* not laid out yet */
        PortalSlot &S = it->second;
        if (S.told && fabsf(S.x - x) < 0.5f && fabsf(S.y - y) < 0.5f && fabsf(S.w - w) < 0.5f && fabsf(S.h - h) < 0.5f)
            continue;
        S.x = x; S.y = y; S.w = w; S.h = h; S.told = true;
        float r[5] = { x, y, w, h, 0 };
        {
            static int s_slot_logs = 0;
            if (s_slot_logs < 200) {
                char lb[160];
                s_slot_logs++;
                _snprintf(lb, sizeof(lb), "[azimuth] portal slot %d (node %d) at %.0f,%.0f %.0fx%.0f",
                          (int)it->first, (int)S.node, x, y, w, h);
                lb[sizeof(lb) - 1] = 0;
                host_log(lb);
            }
        }
        host_motion_slot(it->first, r);
    }
}

static void portal_slot_seen(int32_t nid, const ViewNode *node)
{
    int32_t slot;
    if (!prop_first_word(node, RK_PORTAL_SLOT, &slot)) return;
    auto it = s_pslots.find(slot);
    if (it != s_pslots.end() && it->second.node == nid) return;
    PortalSlot S;
    S.node = nid; S.x = S.y = S.w = S.h = 0; S.told = false;
    s_pslots[slot] = S;
    /* told the moment it has a place, so the content is not late into it */
    auto n = s_nodes.find(nid);
    auto fe = n != s_nodes.end() ? dynamic_cast<FrameworkElement^>(n->second.el) : nullptr;
    if (fe)
        fe->SizeChanged += ref new SizeChangedEventHandler(
            [](Object^, SizeChangedEventArgs^) { try { portal_report_slots(); } catch (...) { } });
    if (!s_portal_timer) {
        /* slots move without a render (a scroll, a sheet sliding): looked at a few times a second */
        s_portal_timer = ref new Windows::UI::Xaml::DispatcherTimer();
        Windows::Foundation::TimeSpan ts;
        ts.Duration = 2000000;      /* 200 ms */
        s_portal_timer->Interval = ts;
        s_portal_timer->Tick += ref new Windows::Foundation::EventHandler<Object^>(
            [](Object^, Object^) { try { portal_report_slots(); } catch (...) { } });
        s_portal_timer->Start();
    }
}

/* A content node is never shown under its parent: only in the slot the
   engine places it over, and nowhere while it is placed nowhere (Leyline
   keeps it in the portal host, hidden, until then). */
static bool portal_elsewhere(int32_t cid, const ViewNode *node)
{
    int32_t key;
    if (!prop_first_word(node, RK_PORTAL_KEY, &key)) return false;
    s_portal_content[key] = cid;
    return true;
}

static void portal_forget(int32_t id)
{
    for (auto it = s_pslots.begin(); it != s_pslots.end(); )
        if (it->second.node == id) it = s_pslots.erase(it); else ++it;
    for (auto it = s_portal_content.begin(); it != s_portal_content.end(); )
        if (it->second == id) it = s_portal_content.erase(it); else ++it;
    for (auto it = s_portal_at.begin(); it != s_portal_at.end(); )
        if (it->second == id) it = s_portal_at.erase(it); else ++it;
}

static void do_render(void);

static void portal_place(const std::vector<int32_t> &words)
{
    bool moved = false;
    for (size_t i = 0; i + 7 <= words.size(); i += 7) {
        int32_t key = words[i];
        float f[5];
        memcpy(f, &words[i + 1], sizeof(f));
        bool visible = words[i + 6] != 0;
        /* the slot whose rect this is (by overlap: it may be on its way) */
        int32_t best = 0;
        float best_iou = 0.5f;
        if (visible && f[2] > 0 && f[3] > 0) {
            for (auto it = s_pslots.begin(); it != s_pslots.end(); ++it) {
                const PortalSlot &S = it->second;
                if (!S.told || S.w <= 0 || S.h <= 0) continue;
                float ix = (std::min)(f[0] + f[2], S.x + S.w) - (std::max)(f[0], S.x);
                float iy = (std::min)(f[1] + f[3], S.y + S.h) - (std::max)(f[1], S.y);
                if (ix <= 0 || iy <= 0) continue;
                float inter = ix * iy, iou = inter / (f[2] * f[3] + S.w * S.h - inter);
                if (iou > best_iou) { best_iou = iou; best = S.node; }
            }
        }
        auto at = s_portal_at.find(key);
        int32_t old = at != s_portal_at.end() ? at->second : 0;
        {
            static int s_place_logs = 0;
            if (s_place_logs < 60 && (!best || best != old)) {
                char lb[200];
                s_place_logs++;
                _snprintf(lb, sizeof(lb), "[azimuth] placement key %d: %.0f,%.0f %.0fx%.0f r%.0f vis=%d; %d slots, best node %d (content node %d)",
                          (int)key, f[0], f[1], f[2], f[3], f[4], (int)visible, (int)s_pslots.size(), (int)best,
                          s_portal_content.count(key) ? (int)s_portal_content[key] : 0);
                lb[sizeof(lb) - 1] = 0;
                host_log(lb);
            }
        }
        if (best == old) continue;
        {
            char lb[200];
            _snprintf(lb, sizeof(lb), "[azimuth] portal %d: %.0f,%.0f %.0fx%.0f %s -> %s node %d (was %d)",
                      (int)key, f[0], f[1], f[2], f[3], visible ? "shown" : "hidden",
                      best ? "slot" : "its own place,", (int)best, (int)old);
            lb[sizeof(lb) - 1] = 0;
            host_log(lb);
        }
        if (best) s_portal_at[key] = best; else s_portal_at.erase(key);
        if (old) s_portal_dirty.insert(old);
        if (best) s_portal_dirty.insert(best);
        auto c = s_portal_content.find(key);
        if (c != s_portal_content.end()) {
            int32_t parent = view_tree_parent_of(c->second);
            if (parent) s_portal_dirty.insert(parent);
        }
        moved = true;
    }
    if (moved) {
        s_walk_all = true;
        do_render();
    }
}

/* The content a slot node shows, first among its children. */
static void portal_into_slot(int32_t id, std::vector<Kid> &kids, int depth);

/* ---- video ----
 * A node of kind "video" is a SwapChainPanel.  Its frames come from the
 * phone's decoder through the media engine's tile for it (host_video.c):
 * the panel's WpVideoView is wrapped in a window of borg's, which the tile
 * takes as its Surface, and a decoder the engine moves onto that window
 * draws into the panel's swap chain.  streamId says which stream the tile
 * shows ("camera": this phone's own); scale "fit" letterboxes, anything
 * else covers; faded counts as not seen. */
#define RK_STREAM_ID      486
#define RK_MIRROR         302
#define RK_FADED          785

struct HostTile;
extern "C" void *borg_video_window_new(WpVideoView *view, int w, int h);
extern "C" void borg_video_window_size(void *w, int px_w, int px_h);
extern "C" HostTile *host_video_tile_new(int32_t node, int fit, int mirror, void *window);
extern "C" void host_video_tile_bind(HostTile *t, const char *stream);
extern "C" void host_video_tile_view(HostTile *t, float w, float h, int buf_w, int buf_h, int visible);
extern "C" void host_video_tile_free(HostTile *t);

struct VideoUi {
    WpVideoView *view;
    void *window;
    HostTile *tile;
    std::string stream;
    int fit;
    bool faded;
    int px_w, px_h;
    bool seen;
};
static std::map<int32_t, VideoUi> s_videos;

static int video_fit(const ViewNode *node)
{
    const char *sc = view_tree_node_str(node, RK_SCALE);
    return sc && strcmp(sc, "fit") == 0;
}

/* The panel's size or scale changed, or whether it is seen. */
static void video_resized(int32_t nid)
{
    auto v = s_videos.find(nid);
    auto n = s_nodes.find(nid);
    if (v == s_videos.end() || n == s_nodes.end()) return;
    auto panel = dynamic_cast<SwapChainPanel^>(n->second.el);
    if (!panel) return;
    float sx = panel->CompositionScaleX, sy = panel->CompositionScaleY;
    if (sx <= 0) sx = 1;
    if (sy <= 0) sy = 1;
    int w = (int)(panel->ActualWidth * sx + 0.5), h = (int)(panel->ActualHeight * sy + 0.5);
    bool seen = w > 0 && h > 0 && !v->second.faded;
    if (w == v->second.px_w && h == v->second.px_h && seen == v->second.seen) return;
    v->second.px_w = w;
    v->second.px_h = h;
    v->second.seen = seen;
    if (w > 0 && h > 0) {
        wp_video_view_size(v->second.view, w, h, sx, sy, v->second.fit);
        borg_video_window_size(v->second.window, w, h);
    }
    host_video_tile_view(v->second.tile, (float)w, (float)h, w, h, seen ? 1 : 0);
}

static void video_create(const ViewNode *node, SwapChainPanel^ panel)
{
    int32_t nid = node->id;
    VideoUi v;
    v.view = wp_video_view_new();
    v.window = NULL;
    v.tile = NULL;
    v.fit = video_fit(node);
    v.faded = view_tree_node_bool(node, RK_FADED) != 0;
    v.px_w = v.px_h = 0;
    v.seen = false;
    if (!v.view) return;
    wp_video_view_attach(v.view, reinterpret_cast<IUnknown *>(panel));
    v.window = borg_video_window_new(v.view, 16, 16);
    /* the window's reference is the tile's from here */
    v.tile = host_video_tile_new(nid, v.fit, view_tree_node_bool(node, RK_MIRROR) != 0, v.window);
    s_videos[nid] = v;
    panel->SizeChanged += ref new SizeChangedEventHandler(
        [nid](Object^, SizeChangedEventArgs^) { video_resized(nid); });
    /* drawn into only while it is in the tree (a portal's content is out
       of it until the engine places it) */
    panel->Loaded += ref new RoutedEventHandler([nid](Object^, RoutedEventArgs^) {
        auto it = s_videos.find(nid);
        if (it != s_videos.end()) wp_video_view_shown(it->second.view, 1);
    });
    panel->Unloaded += ref new RoutedEventHandler([nid](Object^ sender, RoutedEventArgs^) {
        /* moved (into a slot), XAML may say Loaded there before Unloaded here */
        auto it = s_videos.find(nid);
        auto el = dynamic_cast<DependencyObject^>(sender);
        bool still = el && Windows::UI::Xaml::Media::VisualTreeHelper::GetParent(el) != nullptr;
        if (it != s_videos.end()) wp_video_view_shown(it->second.view, still ? 1 : 0);
    });
    panel->CompositionScaleChanged += ref new Windows::Foundation::TypedEventHandler<SwapChainPanel^, Object^>(
        [nid](SwapChainPanel^, Object^) { video_resized(nid); });
}

static void video_props(const ViewNode *node)
{
    auto v = s_videos.find(node->id);
    if (v == s_videos.end()) return;
    const char *sid = view_tree_node_str(node, RK_STREAM_ID);
    std::string stream = sid ? sid : "";
    if (stream != v->second.stream) {
        v->second.stream = stream;
        host_video_tile_bind(v->second.tile, sid);
    }
    int fit = video_fit(node);
    bool faded = view_tree_node_bool(node, RK_FADED) != 0;
    if (fit != v->second.fit || faded != v->second.faded) {
        v->second.fit = fit;
        v->second.faded = faded;
        v->second.px_w = -1;            /* tell it all again */
        video_resized(node->id);
    }
}

static void video_discard(int32_t nid, UIElement^ el)
{
    auto v = s_videos.find(nid);
    if (v == s_videos.end()) return;
    wp_video_view_detach(v->second.view, el ? reinterpret_cast<IUnknown *>(el) : NULL);
    wp_video_view_release(v->second.view);
    host_video_tile_free(v->second.tile);
    s_videos.erase(v);
}

/* ---- Players: GIFs and videos in messages ----
 * Discord sends a GIF as a short MP4 (and a video embed as one): a
 * "player" node, with src, poster, playing, muted and looping.  It is a
 * Border painted with the poster (through the picture loader: WebP and
 * all) and, while it is in the page, a MediaElement over it, which plays
 * on the phone's H.264 hardware.  The decoder has room for few at once,
 * and each costs memory: PLAYERS_AT_ONCE play, and the rest show their
 * poster until one goes.  The guest listens for nothing from it.
 *
 * A list's rows are each a cached bitmap (BitmapCache); a video in one
 * would make the whole row be drawn again every frame, or stay still.
 * A player that plays takes the cache off the elements above it. */
#define RK_LOOPING              285
#define RK_MUTED                312
#define RK_PLAYING              361
#define RK_POSTER               372
#define RK_START_AFTER_SCROLL   752
#define PLAYERS_AT_ONCE         3

struct PlayerState {
    Border^ box;
    MediaElement^ me;           /* null while it has no turn */
    std::string src, poster;
    bool playing, muted, looping;
    bool in_page;
    ULONGLONG asked;            /* when it last wanted a turn: the oldest gets the next */
};
static std::map<int32_t, PlayerState> s_players;
static int s_players_live;

static void player_log(const char *fmt, int32_t id, const char *what)
{
    static int s_said;
    if (s_said >= 60) return;
    s_said++;
    char lb[256];
    _snprintf(lb, sizeof(lb), fmt, (int)id, what ? what : "");
    lb[sizeof(lb) - 1] = 0;
    host_log(lb);
}

static void player_uncache_above(UIElement^ el)
{
    DependencyObject^ p = el;
    for (int depth = 0; p && depth < 64; depth++) {
        auto u = dynamic_cast<UIElement^>(p);
        if (u && u->CacheMode != nullptr) u->CacheMode = nullptr;
        p = Windows::UI::Xaml::Media::VisualTreeHelper::GetParent(p);
    }
}

static void player_release(int32_t id, PlayerState &P);

static void player_start(int32_t id, PlayerState &P)
{
    if (P.me || !P.in_page || P.src.empty()) return;
    if (s_players_live >= PLAYERS_AT_ONCE) {
        if (!P.asked) P.asked = GetTickCount64();
        return;
    }
    Windows::Foundation::Uri^ uri;
    try { uri = ref new Windows::Foundation::Uri(to_pstr(P.src.c_str())); } catch (...) { return; }
    auto me = ref new MediaElement();
    me->Stretch = Stretch::UniformToFill;
    me->IsMuted = P.muted;
    me->IsLooping = P.looping;
    me->AutoPlay = P.playing;
    me->AreTransportControlsEnabled = false;
    /* a muted one must not stop the music the phone is playing */
    me->AudioCategory = P.muted ? AudioCategory::SoundEffects : AudioCategory::ForegroundOnlyMedia;
    me->MediaOpened += ref new RoutedEventHandler([id, me](Object^, RoutedEventArgs^) {
        char what[64];
        _snprintf(what, sizeof(what), "%dx%d", me->NaturalVideoWidth, me->NaturalVideoHeight);
        what[sizeof(what) - 1] = 0;
        player_log("[player] %d plays (%s)", id, what);
    });
    me->MediaFailed += ref new ExceptionRoutedEventHandler([id](Object^, ExceptionRoutedEventArgs^ e) {
        std::string m;
        try { m = to_utf8(e->ErrorMessage); } catch (...) { m = "?"; }
        player_log("[player] %d did not play: %s (its poster stays)", id, m.c_str());
        auto it = s_players.find(id);
        if (it == s_players.end()) return;
        it->second.src.clear();             /* not tried again until it changes */
        player_release(id, it->second);
    });
    P.me = me;
    P.asked = 0;
    s_players_live++;
    player_uncache_above(P.box);
    me->Source = uri;
    P.box->Child = me;
}

/* Its turn goes back, to the player that has waited longest. */
static void player_release(int32_t id, PlayerState &P)
{
    if (P.me) {
        auto me = P.me;
        P.me = nullptr;
        try {
            me->Stop();
            me->Source = nullptr;
        } catch (...) { }
        if (P.box->Child == me) P.box->Child = nullptr;
        if (s_players_live > 0) s_players_live--;
    }
    auto next = s_players.end();
    for (auto it = s_players.begin(); it != s_players.end(); ++it) {
        if (it->first == id || it->second.me || !it->second.asked || !it->second.in_page) continue;
        if (next == s_players.end() || it->second.asked < next->second.asked) next = it;
    }
    if (next != s_players.end()) player_start(next->first, next->second);
}

static void player_create(int32_t id, Border^ box)
{
    PlayerState P;
    P.box = box;
    P.me = nullptr;
    P.playing = true;
    P.muted = true;
    P.looping = true;
    P.in_page = false;
    P.asked = 0;
    s_players[id] = P;
    box->Background = plain_brush(0);   /* the guest's box behind it has the colour */
    box->Loaded += ref new RoutedEventHandler([id](Object^, RoutedEventArgs^) {
        auto it = s_players.find(id);
        if (it == s_players.end()) return;
        it->second.in_page = true;
        player_start(id, it->second);
    });
    box->Unloaded += ref new RoutedEventHandler([id](Object^, RoutedEventArgs^) {
        auto it = s_players.find(id);
        if (it == s_players.end()) return;
        it->second.in_page = false;
        it->second.asked = 0;
        player_release(id, it->second);
    });
}

static void player_props(const ViewNode *node, Border^ box)
{
    auto it = s_players.find(node->id);
    if (it == s_players.end()) return;
    PlayerState &P = it->second;
    const char *src = view_tree_node_str(node, PROP_SRC);
    const char *poster = view_tree_node_str(node, RK_POSTER);
    bool playing = find_prop(node, RK_PLAYING) ? view_tree_node_bool(node, RK_PLAYING) != 0 : true;
    bool muted = find_prop(node, RK_MUTED) ? view_tree_node_bool(node, RK_MUTED) != 0 : true;
    bool looping = view_tree_node_bool(node, RK_LOOPING) != 0;

    std::string ps = poster ? poster : "";
    if (ps != P.poster) {
        P.poster = ps;
        if ((ps.compare(0, 8, "https://") == 0 || ps.compare(0, 7, "http://") == 0)) {
            double v, scale = view_scale();
            int dw = prop_number(node, PROP_WIDTH, &v) && v > 0 ? (int)(v * scale + 0.5) : 0;
            try {
                auto brush = ref new ImageBrush();
                brush->Stretch = Stretch::UniformToFill;
                brush->ImageSource = web_pic(decodable_url(ps.c_str()), dw, 0);
                box->Background = brush;
            } catch (...) { }
        }
    }
    std::string ss = src ? src : "";
    bool fresh_src = ss != P.src && !(ss.empty() && P.src.empty());
    if (fresh_src) {
        if (P.me) player_release(node->id, P);
        P.src = (ss.compare(0, 8, "https://") == 0 || ss.compare(0, 7, "http://") == 0) ? ss : std::string();
    }
    P.muted = muted;
    P.looping = looping;
    if (P.me) {
        P.me->IsMuted = muted;
        P.me->IsLooping = looping;
        if (playing != P.playing) {
            if (playing) P.me->Play(); else P.me->Pause();
        }
    }
    P.playing = playing;
    if (fresh_src) player_start(node->id, P);
}

static void player_discard(int32_t id)
{
    auto it = s_players.find(id);
    if (it == s_players.end()) return;
    it->second.in_page = false;
    it->second.asked = 0;
    player_release(id, it->second);
    s_players.erase(it);
}

/* ---- Horizontal scrolls ----
 * Leyline's hscroll (leyline/v1.java) is a HorizontalScrollView: its one
 * child, as wide as it likes, scrolls sideways.  The content is an
 * AzScrollContent (az_layout.h), which gives "fill" and "N%" their share of
 * the viewport.  With "paging" each child of that one child is a page as
 * wide as the scroll (v1.onMeasure), the scroll snaps from page to page,
 * and the guest hears of it: pageScroll {offset in pages}, pageSelect
 * {page} while the finger moves it, pageSettle {page} where it comes to
 * rest.  "page" {seq, index, animated} is the guest asking for a page (a
 * tab pressed).  Notes: leyline-lists-events.md, section 3. */
#define RK_PAGE          334
#define RK_PAGE_STEP     336
#define RK_PAGING        337
#define RK_SEQ           450
#define RK_INDEX_F       252
#define RK_ANIMATED      73
struct HScroll {
    ScrollViewer^ sv;
    Phoenicia::AzScrollContent^ content;
    float vp;               /* the viewport's width, 0 until laid out */
    bool  paging;
    float page_step;        /* pageStep's width; 0: a page is the viewport */
    double page_seq;        /* the "page" request last seen (NaN: none) */
    bool  page_due;         /* ... and it is still to be carried out */
    int   page_index;
    bool  page_animated;
    int   sel_page;         /* the page last told as selected */
    uint32_t goto_serial;   /* the ScrollTo request last taken up */
    bool  goto_due;
};
static std::map<int32_t, HScroll> s_hscrolls;

static float hscroll_page_w(const HScroll &h)
{
    return h.page_step > 0 ? h.page_step : h.vp;
}

/* The pages (the children of the scroll's one child) are as wide as a page. */
static void hscroll_page_widths(int32_t id)
{
    auto it = s_hscrolls.find(id);
    auto n = s_nodes.find(id);
    if (it == s_hscrolls.end() || n == s_nodes.end() || !it->second.paging) return;
    float pw = hscroll_page_w(it->second);
    if (!(pw > 0)) return;
    for (size_t i = 0; i < n->second.placed.size(); i++) {
        auto c = s_nodes.find(n->second.placed[i]);
        if (c == s_nodes.end() || !c->second.az) continue;
        Phoenicia::AzPanel^ p = c->second.az;
        bool changed = false;
        for (size_t k = 0; k < p->kids.size(); k++) {
            if (p->kids[k].absolute) continue;
            if (p->kids[k].w != pw) { p->kids[k].w = pw; changed = true; }
        }
        if (changed) p->Changed();
    }
}

static void hscroll_try_page(int32_t id)
{
    auto it = s_hscrolls.find(id);
    if (it == s_hscrolls.end()) return;
    HScroll &h = it->second;
    if (!h.page_due) return;
    float pw = hscroll_page_w(h);
    if (!(pw > 0)) return;
    double x = h.page_index * (double)pw;
    if (x > h.sv->ScrollableWidth + 0.5) return;        /* not laid out that far yet */
    h.page_due = false;
    h.sel_page = h.page_index;
    h.sv->ChangeView(ref new Platform::Box<double>(x), nullptr, nullptr, !h.page_animated);
}

/* A ScrollTo for the scroll: child "index" of its one child into view. */
static void hscroll_try_goto(int32_t id)
{
    auto it = s_hscrolls.find(id);
    auto n = s_nodes.find(id);
    if (it == s_hscrolls.end() || n == s_nodes.end()) return;
    HScroll &h = it->second;
    if (!h.goto_due || !(h.vp > 0) || n->second.placed.empty()) return;
    const ViewNode *node = view_tree_get(id);
    auto c = s_nodes.find(n->second.placed[0]);
    if (!node || c == s_nodes.end()) return;
    int32_t idx = node->scroll_to.index;
    if (idx < 0 || idx >= (int32_t)c->second.placed.size()) { h.goto_due = false; return; }
    auto t = s_nodes.find(c->second.placed[idx]);
    auto fe = t == s_nodes.end() ? nullptr : dynamic_cast<FrameworkElement^>(t->second.el);
    if (!fe || fe->ActualWidth <= 0) return;           /* not laid out yet */
    h.goto_due = false;
    double left;
    try {
        left = fe->TransformToVisual(h.content)->TransformPoint(Windows::Foundation::Point(0, 0)).X;
    } catch (...) { return; }
    double off = h.sv->HorizontalOffset, x = off;
    double before = node->scroll_to.offset;
    if (node->scroll_to.align == 0) x = left - before;
    else if (node->scroll_to.align == 1) x = left + fe->ActualWidth / 2 - h.vp / 2;
    else if (node->scroll_to.align == 2) x = left + fe->ActualWidth - h.vp + node->scroll_to.end_offset;
    else if (left - before < off) x = left - before;
    else if (left + fe->ActualWidth > off + h.vp) x = left + fe->ActualWidth - h.vp;
    if (x < 0) x = 0;
    if (x > h.sv->ScrollableWidth) x = h.sv->ScrollableWidth;
    if (fabs(x - off) < 0.5) return;
    h.sv->ChangeView(ref new Platform::Box<double>(x), nullptr, nullptr, !node->scroll_to.animated);
}

static void hscroll_viewed(int32_t id, bool intermediate)
{
    auto it = s_hscrolls.find(id);
    if (it == s_hscrolls.end()) return;
    HScroll &h = it->second;
    double off = h.sv->HorizontalOffset;
    {
        uint16_t k[3] = { 317, 635, 578 };      /* offset, viewport, content */
        double v[3] = { off, h.sv->ViewportWidth, h.sv->ExtentWidth };
        unsigned char ints[3] = { 0, 0, 0 };
        host_view_event_nums(id, "scrollOffset", 440, 3, k, v, ints);
    }
    float pw = hscroll_page_w(h);
    if (h.paging && pw > 0) {
        uint16_t kp = 317, kg = 334;
        double pages = off / pw;
        unsigned char f = 0, i1 = 1;
        host_view_event_nums(id, "pageScroll", 661, 1, &kp, &pages, &f);
        int pg = (int)floor(pages + 0.5);
        double dpg = pg;
        if (intermediate && pg != h.sel_page) {
            h.sel_page = pg;
            host_view_event_nums(id, "pageSelect", 609, 1, &kg, &dpg, &i1);
        }
        if (!intermediate) {
            h.sel_page = pg;
            host_view_event_nums(id, "pageSettle", 610, 1, &kg, &dpg, &i1);
        }
    }
    if (!intermediate) {
        uint16_t k = 317;
        unsigned char f = 0;
        host_view_event_nums(id, "scrollSettle", 441, 1, &k, &off, &f);
    }
}

static void hscroll_create(int32_t nid, Realized &r)
{
    auto sv = ref new ScrollViewer();
    sv->HorizontalScrollMode = ScrollMode::Enabled;
    sv->HorizontalScrollBarVisibility = ScrollBarVisibility::Hidden;
    sv->VerticalScrollMode = ScrollMode::Disabled;
    sv->VerticalScrollBarVisibility = ScrollBarVisibility::Disabled;
    sv->ZoomMode = ZoomMode::Disabled;
    sv->IsHorizontalRailEnabled = true;
    auto content = ref new Phoenicia::AzScrollContent();
    sv->Content = content;
    HScroll h;
    h.sv = sv;
    h.content = content;
    h.vp = 0;
    h.paging = false;
    h.page_step = 0;
    h.page_seq = std::numeric_limits<double>::quiet_NaN();
    h.page_due = false;
    h.page_index = 0;
    h.page_animated = false;
    h.sel_page = -1;
    h.goto_serial = 0;
    h.goto_due = false;
    s_hscrolls[nid] = h;
    sv->SizeChanged += ref new SizeChangedEventHandler([nid](Object^, SizeChangedEventArgs^ e) {
        auto it = s_hscrolls.find(nid);
        if (it == s_hscrolls.end()) return;
        float w = (float)e->NewSize.Width;
        if (w == it->second.vp) return;
        it->second.vp = w;
        it->second.content->viewport = w;
        it->second.content->Changed();
        hscroll_page_widths(nid);
    });
    content->SizeChanged += ref new SizeChangedEventHandler([nid](Object^, SizeChangedEventArgs^) {
        hscroll_try_page(nid);
        hscroll_try_goto(nid);
    });
    sv->ViewChanged += ref new Windows::Foundation::EventHandler<ScrollViewerViewChangedEventArgs^>(
        [nid](Object^, ScrollViewerViewChangedEventArgs^ e) {
            UiPhase ph("list-scroll", e->IsIntermediate);
            try { hscroll_viewed(nid, e->IsIntermediate); } catch (...) { }
        });
    r.el = sv;
    r.container = content;
}

/* Its props: paging, pageStep, a page asked for, a ScrollTo. */
static void hscroll_props(const ViewNode *node)
{
    auto it = s_hscrolls.find(node->id);
    if (it == s_hscrolls.end()) return;
    HScroll &h = it->second;
    bool paging = view_tree_node_bool(node, RK_PAGING) != 0;
    double step = 0, seq, v;
    view_tree_node_obj_num(node, RK_PAGE_STEP, PROP_WIDTH, &step);
    if (paging != h.paging || (float)step != h.page_step) {
        h.paging = paging;
        h.page_step = step > 0 ? (float)step : 0;
        h.content->page = paging ? h.page_step : -1;
        h.sv->HorizontalSnapPointsType = paging ? SnapPointsType::MandatorySingle : SnapPointsType::None;
        h.sv->HorizontalSnapPointsAlignment = Windows::UI::Xaml::Controls::Primitives::SnapPointsAlignment::Near;
        h.content->Changed();
    }
    if (view_tree_node_obj_num(node, RK_PAGE, RK_SEQ, &seq) && !(seq == h.page_seq)) {
        h.page_seq = seq;
        h.page_index = view_tree_node_obj_num(node, RK_PAGE, RK_INDEX_F, &v) ? (int)v : 0;
        h.page_animated = view_tree_node_obj_num(node, RK_PAGE, RK_ANIMATED, &v) && v != 0;
        h.page_due = true;
        char lb[120];
        _snprintf(lb, sizeof(lb), "[azimuth] hscroll %d: page %d asked for (seq %.0f%s)",
                  (int)node->id, h.page_index, seq, h.page_animated ? ", animated" : "");
        lb[sizeof(lb) - 1] = 0;
        host_log(lb);
    }
    if (node->scroll_to.serial && node->scroll_to.serial != h.goto_serial) {
        h.goto_serial = node->scroll_to.serial;
        h.goto_due = true;
    }
    if (h.page_due || h.goto_due) {
        int32_t id = node->id;
        s_root_panel->Dispatcher->RunAsync(Windows::UI::Core::CoreDispatcherPriority::Low,
            ref new Windows::UI::Core::DispatchedHandler([id]() {
                try { hscroll_try_page(id); hscroll_try_goto(id); } catch (...) { }
            }));
    }
}

/* Its children: what share of the viewport each asks for. */
static void hscroll_children(Realized &r, const std::vector<Kid> &kids);

static bool is_hscroll(const ViewNode *node, viewkind_t vk)
{
    return vk == PVK_HSCROLL || (vk == PVK_LIST && flow_is_horizontal(node));
}

static void create_element(const ViewNode *node, viewkind_t vk, Realized &r)
{
    int32_t nid = node->id;
    realized_defaults(r);
    r.el = nullptr;
    r.container = nullptr;
    r.parent = nullptr;
    r.input = nullptr;
    r.label = nullptr;
    r.vk = vk;
    r.secure = false;
    r.clip_token.Value = 0;
    r.placed.clear();

    if (is_text_kind(vk)) {
        auto tb = ref new TextBlock();
        if (text_boxed(node)) {
            /* a TextBlock paints nothing behind its text: the box is a
               Border around it */
            auto box = ref new Border();
            tb->VerticalAlignment = VerticalAlignment::Center;
            box->Child = tb;
            r.label = tb;
            r.el = box;
        } else {
            r.el = tb;
        }
    } else if (is_az_kind(vk)) {
        if (az_flat(node, vk)) {
            auto p = ref new Phoenicia::AzPanel();
            p->own_pad = true;
            r.el = p;
            r.az = p;
            r.container = p;
            r.flat = true;
        } else {
            r.el = ref new Border();    /* its panel comes with its first children */
        }
    } else if (is_layer_kind(vk)) {
        /* a sheet: a Grid for what is in it, in a Border for what a Grid
           cannot have (padding, rounded corners, a border) */
        auto border = ref new Border();
        auto grid = ref new Grid();
        border->Child = grid;
        r.el = border;
        r.container = grid;
    } else if (vk == PVK_NAVIGATOR) {
        auto grid = ref new Grid();
        r.el = grid;
        r.container = grid;
    } else if (vk == PVK_LIST && !flow_is_horizontal(node)) {
        list_create(nid, r);
    } else if (is_hscroll(node, vk)) {
        hscroll_create(nid, r);
    } else if (is_scroll_kind(vk)) {
        auto sv = ref new ScrollViewer();
        auto sp = ref new StackPanel();
        sv->Content = sp;
        /* as a list's rows: a sideways drag goes to a pan around it */
        sp->ManipulationMode = Windows::UI::Xaml::Input::ManipulationModes::TranslateX |
                               Windows::UI::Xaml::Input::ManipulationModes::System;
        sv->VerticalScrollBarVisibility = ScrollBarVisibility::Auto;
        sv->HorizontalScrollMode = ScrollMode::Disabled;      /* as a list's: up and down only */
        sv->HorizontalScrollBarVisibility = ScrollBarVisibility::Disabled;
        sv->IsVerticalRailEnabled = true;
        r.el = sv;
        r.container = sp;
    } else if (vk == PVK_IMAGE) {
        r.el = ref new Border();
    } else if (vk == PVK_INPUT) {
        /* The control sits in a Border of its own for good, so that it
           keeps the margins of its phone style whatever the parent does
           with the slot. */
        r.secure = view_tree_node_bool(node, PROP_SECURE) != 0;
        r.input = create_input(nid, r.secure);
        auto wrapper = ref new Border();
        wrapper->Child = r.input;
        r.el = wrapper;
    } else if (vk == PVK_VIDEO) {
        auto panel = ref new SwapChainPanel();
        r.el = panel;
        video_create(node, panel);
    } else if (vk == PVK_PLAYER) {
        auto box = ref new Border();
        r.el = box;
        player_create(nid, box);
    } else if (vk == PVK_SPINNER) {
        auto pr = ref new ProgressRing();
        pr->IsActive = true;
        pr->MinWidth = 0;               /* the phone's style would not let it be small */
        pr->MinHeight = 0;
        r.el = pr;
    } else {
        /* A kind Azimuth does not draw yet (swipeFill, lottie, canvas, ...):
           it keeps its place in the layout and shows nothing. */
        r.el = ref new Border();
    }

    r.is_box = r.container != nullptr || is_az_kind(vk);
    /* taps, holds and presses reach it through the root's handlers */
    element_remember(r.el, nid);
    s_stat_created++;
}

/* translateX/Y (dp), rotation (degrees), scaleX/Y times scaleFactor, all
   about the centre and render-only, as Android's View transforms. */
static void apply_transform(const ViewNode *node, Realized &r, bool fresh)
{
    double tx = 0, ty = 0, rot = 0, sx = 1, sy = 1, sf = 1;
    prop_number(node, RK_TRANSLATE_X, &tx);
    prop_number(node, RK_TRANSLATE_Y, &ty);
    prop_number(node, RK_ROTATION, &rot);
    prop_number(node, RK_SCALE_X, &sx);
    prop_number(node, RK_SCALE_Y, &sy);
    prop_number(node, RK_SCALE_FACTOR, &sf);
    sx *= sf;
    sy *= sf;
    bool none = tx == 0 && ty == 0 && rot == 0 && sx == 1 && sy == 1;
    if (fresh && none) return;          /* a new element has no transform */
    auto ct = dynamic_cast<CompositeTransform^>(r.el->RenderTransform);
    if (!ct) {
        if (none) return;
        ct = ref new CompositeTransform();
        r.el->RenderTransform = ct;
        r.el->RenderTransformOrigin = Windows::Foundation::Point(0.5f, 0.5f);
    }
    ct->TranslateX = tx;
    ct->TranslateY = ty;
    ct->Rotation = rot;
    ct->ScaleX = sx;
    ct->ScaleY = sy;
}

/* clip: children (and what they translate) are cut at the bounds.  XAML
   only clips to a geometry, which has to follow the size. */
static void apply_clip(const ViewNode *node, Realized &r)
{
    bool want = view_tree_node_bool(node, RK_CLIP) != 0;
    bool have = r.clip_token.Value != 0;
    if (want == have) return;
    auto fe = dynamic_cast<FrameworkElement^>(r.el);
    if (!fe) return;
    if (!want) {
        fe->SizeChanged -= r.clip_token;
        r.clip_token.Value = 0;
        fe->Clip = nullptr;
        return;
    }
    auto geo = ref new RectangleGeometry();
    geo->Rect = Windows::Foundation::Rect(0, 0, (float)fe->ActualWidth, (float)fe->ActualHeight);
    fe->Clip = geo;
    r.clip_token = fe->SizeChanged += ref new SizeChangedEventHandler(
        [geo](Object^, SizeChangedEventArgs^ e) {
            geo->Rect = Windows::Foundation::Rect(0, 0, e->NewSize.Width, e->NewSize.Height);
        });
}

static void events_seen(const ViewNode *node);

static void apply_props(const ViewNode *node, Realized &r, bool fresh)
{
    viewkind_t vk = r.vk;
    double opacity;
    if (r.flat) {
        apply_view_flat(r.az, node, fresh);
    } else if (is_az_kind(vk) || is_layer_kind(vk)) {
        apply_view(safe_cast<Border^>(r.el), node, fresh);
    } else if (is_text_kind(vk)) {
        if (r.label) {
            apply_text(r.label, node, fresh);
            apply_text_box(safe_cast<Border^>(r.el), r.label, node, fresh);
        } else {
            apply_text(safe_cast<TextBlock^>(r.el), node, fresh);
        }
    } else if (vk == PVK_NAVIGATOR) {
        apply_panel_bg(safe_cast<Panel^>(r.el), node);
        r.el->Opacity = prop_number(node, PROP_OPACITY, &opacity) ? opacity : 1.0;
    } else if (vk == PVK_IMAGE) {
        apply_image(safe_cast<Border^>(r.el), node, fresh);
    } else if (vk == PVK_INPUT) {
        apply_input(r.input, node, fresh);
        /* the box around the control takes the node's size limits */
        auto wrap = safe_cast<FrameworkElement^>(r.el);
        wrap->MinHeight = (prop_number(node, RK_MIN_HEIGHT, &opacity) && opacity > 0) ? opacity : 0;
        if (prop_number(node, RK_MAX_HEIGHT, &opacity) && opacity > 0) wrap->MaxHeight = opacity;
        else wrap->ClearValue(FrameworkElement::MaxHeightProperty);
    } else if (is_scroll_kind(vk)) {
        auto fe = safe_cast<FrameworkElement^>(r.el);
        double v;
        if (prop_number(node, PROP_WIDTH, &v) && v > 0) fe->Width = v;
        else fe->ClearValue(FrameworkElement::WidthProperty);
        if (prop_number(node, PROP_HEIGHT, &v) && v > 0) fe->Height = v;
        else fe->ClearValue(FrameworkElement::HeightProperty);
        if (vk == PVK_LIST && !is_hscroll(node, vk)) {
            /* where the view is, before anything moves (the rows may be
               about to change too: what is noted here then stands) */
            if (!fresh) list_take_anchor(node->id, r);
            list_changed(node, r, fresh);
        }
        if (is_hscroll(node, vk)) hscroll_props(node);
        r.el->Opacity = prop_number(node, PROP_OPACITY, &opacity) ? opacity : 1.0;
    } else if (vk != PVK_INPUT) {
        auto fe = dynamic_cast<FrameworkElement^>(r.el);
        double v;
        bool has_w = prop_number(node, PROP_WIDTH, &v) && v >= 0;
        if (vk == PVK_SPINNER) {
            /* Android's ring is 48 dp unless told otherwise, and white */
            double w = has_w ? v : 48;
            double h = prop_number(node, PROP_HEIGHT, &v) && v >= 0 ? v : w;
            fe->Width = w;
            fe->Height = h;
            SolidColorBrush^ ink = prop_brush(node, PROP_COLOR);
            if (auto ring = dynamic_cast<ProgressRing^>(r.el))
                ring->Foreground = ink ? ink : plain_brush(s_dark ? 1 : 2);
        } else if (fe) {
            if (has_w) fe->Width = v; else if (!fresh) fe->ClearValue(FrameworkElement::WidthProperty);
            if (prop_number(node, PROP_HEIGHT, &v) && v >= 0) fe->Height = v;
            else if (!fresh) fe->ClearValue(FrameworkElement::HeightProperty);
        }
        r.el->Opacity = prop_number(node, PROP_OPACITY, &opacity) ? opacity : 1.0;
    }
    if (vk == PVK_VIDEO) video_props(node);
    if (vk == PVK_PLAYER) player_props(node, safe_cast<Border^>(r.el));
    apply_transform(node, r, fresh);
    if (r.is_box) apply_clip(node, r);
    if (vk != PVK_INPUT) pan_update(node, r);
    events_seen(node);
    if (!fresh) s_stat_updated++;
}

/* ---- What the guest listens for ----
 * Each event name is logged the first time a view asks for it, to see
 * what the host is expected to send.  And "visibility" is kept: a view
 * that listens for it is told when it comes on the screen and when it
 * goes (Leyline's wc.java): it is on while it is in the page, shown, has
 * a size and overlaps the window; with visibleFraction, while that much
 * of it is inside the window and the scrollers around it (and 0.05 more
 * to come on than to stay on).  Leyline looks again once a second, four
 * times with a fraction; here, after every render pass and twice a
 * second while any view listens. */
#define RK_VISIBLE_FRACTION 818

struct VisWatch { int told; double frac; };     /* told: -1 nothing yet */
static std::map<int32_t, VisWatch> s_vis;
static Windows::UI::Xaml::DispatcherTimer^ s_vis_timer;
static bool s_vis_resting;              /* the timer was stopped for want of anything happening */
static ULONGLONG s_busy_at;             /* when something last went on (ui_busy) */
#define VIS_REST_MS 3000

static void perf_frames_on(void);

static void ui_busy(void)
{
    s_busy_at = GetTickCount64();
    if (s_vis_resting && s_vis_timer) {
        s_vis_resting = false;
        try { s_vis_timer->Start(); } catch (...) { }
    }
#ifdef AZIMUTH_PERF
    perf_frames_on();
#endif
}

static void events_seen(const ViewNode *node)
{
    static std::set<std::string> s_names;
    const VtProp *on = find_prop(node, PROP_ON);
    bool vis = false;
    if (on && on->tag == WV_ARR && on->v.arr.strings) {
        for (int32_t j = 0; j < on->v.arr.count; j++) {
            const char *name = on->v.arr.strings[j];
            if (!name) continue;
            if (strcmp(name, "visibility") == 0) vis = true;
            if (s_names.size() < 200 && s_names.insert(name).second) {
                char lb[160];
                _snprintf(lb, sizeof(lb), "[events] a %.24s (node %d) listens for \"%.40s\"", node->kind, (int)node->id, name);
                lb[sizeof(lb) - 1] = 0;
                host_log(lb);
            }
        }
    }
    if (!vis) { s_vis.erase(node->id); return; }
    double v;
    VisWatch w;
    w.told = -1;
    auto it = s_vis.find(node->id);
    if (it != s_vis.end()) w.told = it->second.told;
    w.frac = prop_number(node, RK_VISIBLE_FRACTION, &v) && v > 0 ? v : -1;
    s_vis[node->id] = w;
}

static bool vis_now(UIElement^ el, const VisWatch &w)
{
    auto fe = dynamic_cast<FrameworkElement^>(el);
    if (!fe) return false;
    double ew = fe->ActualWidth, eh = fe->ActualHeight;
    if (!(ew > 0) || !(eh > 0)) return false;
    auto win = Window::Current->Bounds;
    double x0 = 0, y0 = 0, x1 = win.Width, y1 = win.Height;
    Windows::Foundation::Rect box;
    try {
        box = fe->TransformToVisual(nullptr)->TransformBounds(Windows::Foundation::Rect(0, 0, (float)ew, (float)eh));
    } catch (...) { return false; }             /* not in the page */
    DependencyObject^ at = fe;
    DependencyObject^ content = Window::Current->Content;
    bool rooted = false;        /* the phone has elements of its own above the app's */
    for (int guard = 0; at != nullptr && guard < 300; guard++) {
        auto ue = dynamic_cast<UIElement^>(at);
        if (ue && ue->Visibility != Windows::UI::Xaml::Visibility::Visible) return false;
        if (at == content) rooted = true;
        if (w.frac >= 0 && guard > 0) {
            if (auto sv = dynamic_cast<ScrollViewer^>(at)) {
                try {
                    auto b = sv->TransformToVisual(nullptr)->TransformBounds(
                        Windows::Foundation::Rect(0, 0, (float)sv->ActualWidth, (float)sv->ActualHeight));
                    if (b.X > x0) x0 = b.X;
                    if (b.Y > y0) y0 = b.Y;
                    if (b.X + b.Width < x1) x1 = b.X + b.Width;
                    if (b.Y + b.Height < y1) y1 = b.Y + b.Height;
                } catch (...) { }
            }
        }
        at = VisualTreeHelper::GetParent(at);
    }
    if (!rooted) return false;
    double ix = (box.X + box.Width < x1 ? box.X + box.Width : x1) - (box.X > x0 ? box.X : x0);
    double iy = (box.Y + box.Height < y1 ? box.Y + box.Height : y1) - (box.Y > y0 ? box.Y : y0);
    if (!(ix > 0) || !(iy > 0)) return false;
    if (w.frac < 0) return true;
    double part = (ix * iy) / ((double)box.Width * box.Height);
    return w.told == 1 ? part >= w.frac - 1e-4 : part >= w.frac + 0.05 - 1e-4;
}

static void vis_check(void)
{
    if (s_vis.empty()) {
        if (s_vis_timer) s_vis_timer->Stop();
        return;
    }
    std::vector<std::pair<int32_t, int> > tell;
    for (auto it = s_vis.begin(); it != s_vis.end(); ++it) {
        auto r = s_nodes.find(it->first);
        bool now = false;
        try { now = r != s_nodes.end() && vis_now(r->second.el, it->second); } catch (...) { }
        if ((now ? 1 : 0) == it->second.told) continue;
        it->second.told = now ? 1 : 0;
        tell.push_back(std::make_pair(it->first, now ? 1 : 0));
    }
    for (size_t i = 0; i < tell.size(); i++) host_view_visibility(tell[i].first, tell[i].second);
    if (!s_vis_timer) {
        s_vis_timer = ref new DispatcherTimer();
        Windows::Foundation::TimeSpan ts;
        ts.Duration = 5000000;      /* 500 ms */
        s_vis_timer->Interval = ts;
        s_vis_timer->Tick += ref new Windows::Foundation::EventHandler<Object^>(
            [](Object^, Object^) {
                UiPhase ph("visibility", false);
                /* nothing has happened for a while: nothing has come on or
                   gone off the screen either (ui_busy starts it again) */
                if (GetTickCount64() - s_busy_at > VIS_REST_MS) {
                    s_vis_timer->Stop();
                    s_vis_resting = true;
                    return;
                }
                try { vis_check(); } catch (...) { }
            });
    }
    if (!s_vis_timer->IsEnabled) s_vis_timer->Start();
    s_vis_resting = false;
}

/* A navigator's page that came into view: told to the guest when the pass
   is over (appeared {index}; Leyline's f8.settle).  A "layers" navigator
   shows all its pages and tells nothing. */
static std::map<int32_t, long long> s_nav_shown;            /* navigator -> the page shown and its index */
static std::vector<std::pair<int32_t, int32_t> > s_appeared;

/* ---- Rows as bitmaps ----
 * XAML draws every text and shape of the scene again for each frame in
 * which anything moves, and on the Lumia 1020 that is 20 to 60 ms for a
 * chat screen; a text under a transform that changes is rasterised again
 * on the UI thread as well.  A row of a list is small, changes seldom, and
 * there are a few dozen of them on a screen, so each is cached as a bitmap
 * for as long as it lives: a panel sliding, or the list scrolling, then
 * moves textures.  Caching the whole panel when a slide starts did the
 * same for the slide, at the price of 70 to 200 ms for the first frame,
 * which is how long the phone takes to make a bitmap that size.
 *
 * Each row costs its size in memory (a message some 300 KB), so this is
 * for phones that allow the app room; and a row with a video in it is
 * left alone, a swap chain not being something a bitmap can hold. */
static int s_row_cache = -1;
static bool row_cache_on(void)
{
    if (s_row_cache < 0) {
        unsigned long long limit = 0;
        try { limit = Windows::System::MemoryManager::AppMemoryUsageLimit; } catch (...) { }
        s_row_cache = limit >= 400ull * 1024 * 1024 ? 1 : 0;
        host_log(s_row_cache ? "[azimuth] list rows are cached as bitmaps"
                             : "[azimuth] list rows are not cached: the app is allowed too little memory");
    }
    return s_row_cache == 1;
}

/* An element that holds a video: no bitmap cache on it or above it. */
static void uncache_above(UIElement^ el)
{
    DependencyObject^ at = el;
    for (int guard = 0; at && guard < 60; guard++) {
        auto ue = dynamic_cast<UIElement^>(at);
        if (ue && ue->CacheMode != nullptr) ue->CacheMode = nullptr;
        at = VisualTreeHelper::GetParent(at);
    }
}

/* After a pass: nothing a video sits in is left cached. */
static void video_uncache(void)
{
    if (s_videos.empty() || !row_cache_on()) return;
    for (auto it = s_videos.begin(); it != s_videos.end(); ++it) {
        auto n = s_nodes.find(it->first);
        if (n == s_nodes.end()) continue;
        try { uncache_above(n->second.el); } catch (...) { }
    }
}

/* ---- Slides ----
 * A slide is the engine moving something big -- a panel, a page -- a frame
 * at a time: Discord's panels following the finger.  The engine writes a
 * translation, the element's RenderTransform takes it, and XAML composes
 * the frame.  What that costs is measured per slide (frames, the worst,
 * where the UI thread was).
 *
 * While it lasts the moved view is cached as a bitmap, and so are the big
 * views beside it, the ones it slides over: a cached element is one
 * texture to the compositor.  Measured on the Lumia 1020 with every other
 * slide cached: 21 to 31 ms a frame and the UI thread a third busy, against
 * 20 to 108 ms and two thirds to four fifths without. */
static volatile LONG s_slide_on;
static bool s_in_motion_pass;           /* apply_motion is called for a write of the engine's, not by a render pass */
static int s_slide_n;
static bool s_slide_cache;
static ULONGLONG s_slide_last;          /* the last write that moved something big */
static double s_slide_began, s_slide_wrote, s_slide_frame_at, s_slide_worst, s_slide_cpu0, s_slide_cpu;
static int s_slide_frames, s_slide_late33, s_slide_late50;
extern "C" { extern volatile long g_motion_steps; }
static long s_slide_steps0, s_slide_steps;
static std::vector<int32_t> s_slide_nodes;
static std::vector<UIElement^> s_slide_cached;          /* what this slide put a bitmap cache on */
static std::map<int32_t, char> s_slide_kind;            /* 1 big, 2 not */
static std::map<unsigned long long, std::pair<int, int32_t> > s_slide_writes;   /* (kind, channels) -> times, a node */
static DispatcherTimer^ s_slide_timer;

static void slide_end(void)
{
    char lb[400];
    for (size_t i = 0; i < s_slide_cached.size(); i++) {
        try { s_slide_cached[i]->CacheMode = nullptr; } catch (...) { }
    }
    int ncached = (int)s_slide_cached.size();
    s_slide_cached.clear();
    double ms = s_slide_wrote - s_slide_began;
    _snprintf(lb, sizeof(lb), "[slide] #%d (%d cached): %.0f ms, %ld engine steps, %d frames (%.1f ms each), worst %.0f ms, over 33 ms: %d, over 50 ms: %d, ui cpu %.0f ms | writes:",
              s_slide_n, ncached, ms, s_slide_steps - s_slide_steps0, s_slide_frames,
              s_slide_frames ? ms / s_slide_frames : 0.0, s_slide_worst, s_slide_late33, s_slide_late50,
              s_slide_cpu - s_slide_cpu0);
    lb[sizeof(lb) - 1] = 0;
    int shown = 0;
    for (auto it = s_slide_writes.begin(); it != s_slide_writes.end() && shown < 8; ++it, ++shown) {
        size_t len = strlen(lb);
        _snprintf(lb + len, sizeof(lb) - len, " kind%u ch=%x x%d (#%d)", (unsigned)(it->first >> 32),
                  (unsigned)(it->first & 0xFFFFFFFFu), it->second.first, (int)it->second.second);
        lb[sizeof(lb) - 1] = 0;
    }
    host_log(lb);
    s_slide_nodes.clear();
    s_slide_writes.clear();
    InterlockedExchange(&s_slide_on, 0);
    if (s_slide_timer) s_slide_timer->Stop();
}

/* Every frame XAML composes while a slide is on. */
static void slide_frame(double now)
{
    if (GetTickCount64() - s_slide_last > 60) { s_slide_frame_at = 0; return; }    /* the engine has stopped writing */
    if (s_slide_frame_at > 0) {
        double gap = now - s_slide_frame_at;
        s_slide_frames++;
        if (gap > 33) s_slide_late33++;
        if (gap > 50) s_slide_late50++;
        if (gap > s_slide_worst) s_slide_worst = gap;
    }
    s_slide_frame_at = now;
}

/* The engine moved this view (channels 1 and 2 of its motion). */
static void slide_touch(int32_t id, Realized &r, FrameworkElement^ fe, uint32_t has)
{
    char &k = s_slide_kind[id];
    if (!k) {
        double W = s_root_panel->ActualWidth, H = s_root_panel->ActualHeight;
        double w = fe->ActualWidth, h = fe->ActualHeight;
        if (W > 0 && H > 0 && w > 0 && h > 0) k = w * h >= 0.3 * W * H ? 1 : 2;
        if (s_slide_kind.size() > 600) { s_slide_kind.clear(); return; }
    }
    if (k != 1) return;
    if (!s_slide_on) {
        s_slide_n++;
        s_slide_cache = true;
        s_slide_began = perf_now_ms();
        s_slide_cpu0 = perf_cpu_ms();
        s_slide_steps0 = g_motion_steps;
        s_slide_frames = s_slide_late33 = s_slide_late50 = 0;
        s_slide_worst = 0;
        s_slide_frame_at = 0;
        InterlockedExchange(&s_slide_on, 1);
        if (!s_slide_timer) {
            s_slide_timer = ref new DispatcherTimer();
            Windows::Foundation::TimeSpan ts;
            ts.Duration = 1000000;      /* 100 ms */
            s_slide_timer->Interval = ts;
            s_slide_timer->Tick += ref new Windows::Foundation::EventHandler<Object^>(
                [](Object^, Object^) {
                    if (s_slide_on && GetTickCount64() - s_slide_last > 300) slide_end();
                });
        }
        s_slide_timer->Start();
    }
    s_slide_last = GetTickCount64();
    s_slide_wrote = perf_now_ms();
    s_slide_cpu = perf_cpu_ms();
    s_slide_steps = g_motion_steps;
    if (std::find(s_slide_nodes.begin(), s_slide_nodes.end(), id) == s_slide_nodes.end()) {
        char lb[200];
        s_slide_nodes.push_back(id);
        int beside = 0;
        try {
            /* with the lists' rows cached one by one there is little left
               to draw again, and no big bitmap to make as the slide starts */
            if (!row_cache_on() && r.el->CacheMode == nullptr) {
                r.el->CacheMode = ref new BitmapCache();
                s_slide_cached.push_back(r.el);
            }
            /* the big views beside it: what it slides over, or what slides with it */
            if (!row_cache_on() && r.parent) {
                double W = s_root_panel->ActualWidth, H = s_root_panel->ActualHeight;
                for (unsigned i = 0; i < r.parent->Children->Size; i++) {
                    auto sib = r.parent->Children->GetAt(i);
                    auto sf = dynamic_cast<FrameworkElement^>(sib);
                    if (!sf || sib == r.el || sib->CacheMode != nullptr) continue;
                    if (sf->Visibility != Windows::UI::Xaml::Visibility::Visible) continue;
                    if (sf->ActualWidth * sf->ActualHeight < 0.3 * W * H) continue;
                    sib->CacheMode = ref new BitmapCache();
                    s_slide_cached.push_back(sib);
                    beside++;
                }
            }
        } catch (...) { }
        _snprintf(lb, sizeof(lb), "[slide] #%d moves node %d: kind %u, %.0fx%.0f, channels %x, %s, %d beside it cached",
                  s_slide_n, (int)id, (unsigned)r.vk,
                  fe->ActualWidth, fe->ActualHeight, (unsigned)has, r.flat ? "a panel alone" : "in a border", beside);
        lb[sizeof(lb) - 1] = 0;
        host_log(lb);
    }
}

/* ---- Motion ----
 * What the guest's motion engine last wrote to a view (view_tree.h, Motion)
 * overrides the view's own opacity, colours, size and transform. */

static bool m_has(const VtMotion *m, int ch) { return ((m->has >> ch) & 1) != 0; }

static std::vector<int32_t> s_remake;       /* flat views to be made again with a Border */

static double m_val(const VtMotion *m, int ch)
{
    float f;
    memcpy(&f, &m->bits[ch], 4);
    return f;
}

static void apply_motion(const ViewNode *node, Realized &r)
{
    const VtMotion *m = view_tree_node_motion(node);
    if (!m) return;
    auto fe = dynamic_cast<FrameworkElement^>(r.el);
    auto border = dynamic_cast<Border^>(r.el);

    if (m_has(m, 7)) {
        double a = m_val(m, 7);
        r.el->Opacity = !(a > 0) ? 0 : a > 1 ? 1 : a;
    }
    bool box = is_az_kind(r.vk) || is_layer_kind(r.vk);        /* a Border with a background */
    if (m_has(m, 8)) {
        if (border) {
            if (box) border->Background = brush_argb((uint32_t)m->bits[8]);
        } else if (auto panel = dynamic_cast<Panel^>(r.el)) {
            panel->Background = brush_argb((uint32_t)m->bits[8]);
        }
    }
    if (m_has(m, 9) && border) {
        double rad = corner(m_val(m, 9), node);
        CornerRadius cr;
        cr.TopLeft = cr.TopRight = cr.BottomLeft = cr.BottomRight = rad > 0 ? rad : 0;
        border->CornerRadius = cr;
    }
    if (m_has(m, 12)) {
        if (auto tb = r.label ? r.label : dynamic_cast<TextBlock^>(r.el))
            tb->Foreground = brush_argb((uint32_t)m->bits[12]);
    }
    /* a tint: only shapes take one a frame at a time, a bitmap keeps the
       tint it was coloured with */
    if (m_has(m, 11) && border && r.vk == PVK_IMAGE) {
        if (auto path = vector_of(border))
            path->Fill = brush_argb(themed((uint32_t)m->bits[11]));
    }
    if (m_has(m, 10) && border && box)
        border->BorderBrush = brush_argb((uint32_t)m->bits[10]);
    if (r.flat) {
        if (m_has(m, 17) || m_has(m, 27)) flat_set_padding(r.az, node);
        /* corners or a border colour: it is made again with a Border, by
           the next pass (which the caller asks for) */
        if ((m_has(m, 9) || m_has(m, 10)) && !r.remake) {
            r.remake = true;
            s_remake.push_back(node->id);
        }
    }
    if ((m_has(m, 17) || m_has(m, 27)) && border && box) {
        Thickness pad = get_thickness(node, PROP_PADDING);
        double v;
        if (m_has(m, 27) && (v = m_val(m, 27)) == v) pad.Top = v > 0 ? v : 0;
        if (m_has(m, 17) && (v = m_val(m, 17)) == v) pad.Bottom = v > 0 ? v : 0;
        border->Padding = pad;
    }
    /* width and height: NaN hands the size back to the view's own props */
    for (int ch = 18; ch <= 19 && fe; ch++) {
        if (!m_has(m, ch)) continue;
        double v = m_val(m, ch), own;
        auto dp = ch == 19 ? FrameworkElement::WidthProperty : FrameworkElement::HeightProperty;
        if (!(v == v)) {
            if (prop_number(node, ch == 19 ? PROP_WIDTH : PROP_HEIGHT, &own) && own > 0) v = own;
            else { fe->ClearValue(dp); continue; }
        }
        if (v < 0) v = 0;
        if (ch == 19) fe->Width = v; else fe->Height = v;
    }
    if (m->has & 0x7e) {            /* channels 1..6 */
        /* the engine's value where it drives the channel, else the view's own */
        double tx = 0, ty = 0, rot = 0, sx = 1, sy = 1, sf = 1;
        prop_number(node, RK_TRANSLATE_X, &tx);
        prop_number(node, RK_TRANSLATE_Y, &ty);
        prop_number(node, RK_ROTATION, &rot);
        prop_number(node, RK_SCALE_X, &sx);
        prop_number(node, RK_SCALE_Y, &sy);
        prop_number(node, RK_SCALE_FACTOR, &sf);
        sx *= sf;
        sy *= sf;
        if (m_has(m, 1)) tx = m_val(m, 1);
        if (m_has(m, 2)) ty = m_val(m, 2);
        if (m_has(m, 3)) sx = sy = m_val(m, 3);
        if (m_has(m, 4)) sx = m_val(m, 4);
        if (m_has(m, 5)) sy = m_val(m, 5);
        if (m_has(m, 6)) rot = m_val(m, 6);
        auto ct = dynamic_cast<CompositeTransform^>(r.el->RenderTransform);
        if (!ct) {
            ct = ref new CompositeTransform();
            r.el->RenderTransform = ct;
            r.el->RenderTransformOrigin = Windows::Foundation::Point(0.5f, 0.5f);
        }
        ct->TranslateX = tx == tx ? tx : 0;
        ct->TranslateY = ty == ty ? ty : 0;
        ct->ScaleX = sx == sx ? sx : 1;
        ct->ScaleY = sy == sy ? sy : 1;
        ct->Rotation = rot == rot ? rot : 0;
        if ((m->has & 0x06) && fe && s_in_motion_pass) slide_touch(node->id, r, fe, m->has);
        /* the engine scales about a view's centre and asks for its size (Leyline b0.p()) */
        if ((m->has & 0x38) && fe && fe->ActualWidth > 0 && fe->ActualHeight > 0 &&
            ((float)fe->ActualWidth != r.msize_w || (float)fe->ActualHeight != r.msize_h)) {
            r.msize_w = (float)fe->ActualWidth;
            r.msize_h = (float)fe->ActualHeight;
            host_motion_size(node->id, r.msize_w, r.msize_h);
        }
    }
}

/* ---- Tracks: animations the engine hands to the platform ----
 * With offload on (host_motion.c) the engine does not write an animation
 * whose course it knows a frame at a time: it gives the whole of it, the
 * values 8.33 ms apart, and sleeps until it is over.  Leyline plays such a
 * track with an Android animator on a hardware layer (oh/h0.java); here it
 * is a Storyboard on the element's transform or opacity, which XAML runs
 * on its compositor: sixty frames a second whatever the UI thread and the
 * guest are doing, as the phone's own animations are.
 *
 * A write to the same view and channel ends a track where it is, a new
 * track replaces it, and when one runs out the view keeps its last value.
 * The engine is told nothing when a track ends: it keeps its own time. */
struct Track {
    Windows::UI::Xaml::Media::Animation::Storyboard^ sb;
    float last;
    int flags;
    bool layer;         /* this track put the bitmap cache on the element */
    double dur_ms;
};
static std::map<long long, Track> s_tracks;         /* view << 8 | channel */
static unsigned s_track_logs;

static long long track_key(int32_t view, int prop) { return ((long long)view << 8) | (prop & 0xFF); }

static CompositeTransform^ track_transform(UIElement^ el, bool make)
{
    auto ct = dynamic_cast<CompositeTransform^>(el->RenderTransform);
    if (!ct && make) {
        ct = ref new CompositeTransform();
        el->RenderTransform = ct;
        el->RenderTransformOrigin = Windows::Foundation::Point(0.5f, 0.5f);
    }
    return ct;
}

static double track_get(UIElement^ el, int prop)
{
    if (prop == 7) return el->Opacity;
    auto ct = track_transform(el, false);
    if (!ct) return prop >= 3 && prop <= 5 ? 1 : 0;
    switch (prop) {
    case 1: return ct->TranslateX;
    case 2: return ct->TranslateY;
    case 3: case 4: return ct->ScaleX;
    case 5: return ct->ScaleY;
    default: return ct->Rotation;
    }
}

static void track_set(UIElement^ el, int prop, double v)
{
    if (!(v == v)) return;
    if (prop == 7) { el->Opacity = v < 0 ? 0 : v > 1 ? 1 : v; return; }
    auto ct = track_transform(el, true);
    switch (prop) {
    case 1: ct->TranslateX = v; break;
    case 2: ct->TranslateY = v; break;
    case 3: ct->ScaleX = v; ct->ScaleY = v; break;
    case 4: ct->ScaleX = v; break;
    case 5: ct->ScaleY = v; break;
    case 6: ct->Rotation = v; break;
    }
}

/* The tree's own record of the channel: what later passes give the element. */
static void track_keep(int32_t view, int prop, float v)
{
    int32_t t[3];
    t[0] = view;
    t[1] = prop;
    memcpy(&t[2], &v, 4);
    view_tree_motion_writes(t, 1);
}

/* End a track.  where: 0 leave the element where the animation has it (a
   write follows), 1 at the track's last value. */
static void track_end(long long key, int where)
{
    auto it = s_tracks.find(key);
    if (it == s_tracks.end()) return;
    Track t = it->second;
    s_tracks.erase(it);
    int32_t view = (int32_t)(key >> 8);
    int prop = (int)(key & 0xFF);
    auto n = s_nodes.find(view);
    try {
        if (n != s_nodes.end()) {
            double v = where == 1 ? t.last : track_get(n->second.el, prop);
            t.sb->Stop();
            track_set(n->second.el, prop, v);
            if (t.layer) n->second.el->CacheMode = nullptr;
        } else {
            t.sb->Stop();
        }
    } catch (...) { }
}

static void track_forget(int32_t view)
{
    for (int prop = 1; prop <= 7; prop++) {
        auto it = s_tracks.find(track_key(view, prop));
        if (it == s_tracks.end()) continue;
        try { it->second.sb->Stop(); } catch (...) { }
        s_tracks.erase(it);
    }
}

static void track_begin(int32_t view, int prop, int flags, const std::vector<float> &s, double emit_ms)
{
    using namespace Windows::UI::Xaml::Media::Animation;
    int n = (int)s.size();
    float last = s[n - 1];
    long long key = track_key(view, prop);
    track_end(key, 0);
    auto it = s_nodes.find(view);
    /* no element (its view is under a hidden one, or gone), or a channel
       no storyboard can run: the view simply has the last value */
    if (it == s_nodes.end() || prop < 1 || prop > 7 || n < 2) {
        track_keep(view, prop, last);
        azimuth_motion_update();
        return;
    }
    Realized &r = it->second;
    const double step = 8.333333;
    double dur = (n - 1) * step;
    auto sb = ref new Storyboard();
    DependencyObject^ target = r.el;
    Platform::String^ paths[2] = { nullptr, nullptr };
    if (prop == 7) {
        paths[0] = L"Opacity";
    } else {
        target = track_transform(r.el, true);
        paths[0] = prop == 1 ? L"TranslateX" : prop == 2 ? L"TranslateY" : prop == 5 ? L"ScaleY" :
                   prop == 6 ? L"Rotation" : L"ScaleX";
        if (prop == 3) paths[1] = L"ScaleY";
    }
    for (int p = 0; p < 2 && paths[p]; p++) {
        auto an = ref new DoubleAnimationUsingKeyFrames();
        /* every other value (a frame apart), and the last */
        for (int k = 0; k < n; k = (k + 2 < n ? k + 2 : (k == n - 1 ? n : n - 1))) {
            auto kf = ref new LinearDoubleKeyFrame();
            KeyTime kt;
            Windows::Foundation::TimeSpan ts;
            ts.Duration = (long long)(k * step * 10000.0);
            kt.TimeSpan = ts;
            kf->KeyTime = kt;
            double v = s[k];
            if (prop == 7) v = v < 0 ? 0 : v > 1 ? 1 : v;
            kf->Value = v == v ? v : 0;
            an->KeyFrames->Append(kf);
        }
        Storyboard::SetTarget(an, target);
        Storyboard::SetTargetProperty(an, paths[p]);
        sb->Children->Append(an);
    }
    sb->Completed += ref new Windows::Foundation::EventHandler<Object^>([key, sb](Object^, Object^) {
        auto t = s_tracks.find(key);
        if (t == s_tracks.end() || t->second.sb != sb) return;      /* replaced meanwhile */
        float last = t->second.last;
        track_end(key, 1);
        track_keep((int32_t)(key >> 8), (int)(key & 0xFF), last);
    });
    Track t;
    t.sb = sb;
    t.last = last;
    t.flags = flags;
    t.dur_ms = dur;
    t.layer = false;
    /* Leyline's hardware layer: a view with children that is being moved
       (no bigger than the screen) or faded becomes one texture meanwhile */
    auto fe = dynamic_cast<FrameworkElement^>(r.el);
    double w = fe ? fe->ActualWidth : 0, h = fe ? fe->ActualHeight : 0;
    if (r.container && r.container->Children->Size > 0 && r.el->CacheMode == nullptr) {
        bool fits = w >= 1 && h >= 1 && s_root_panel && w <= s_root_panel->ActualWidth + 1 &&
                    h <= s_root_panel->ActualHeight + 1;
        if (prop == 7 || ((prop == 1 || prop == 2) && fits)) {
            r.el->CacheMode = ref new BitmapCache();
            t.layer = true;
        }
    }
    s_tracks[key] = t;
    sb->Begin();
    /* the engine's clock has been running since it gave the track */
    double late = perf_now_ms() - emit_ms;
    if (late > 2) {
        Windows::Foundation::TimeSpan ts;
        ts.Duration = (long long)((late < dur ? late : dur) * 10000.0);
        sb->Seek(ts);
    }
    if (s_track_logs++ < 120) {
        char lb[220];
        _snprintf(lb, sizeof(lb), "[track] view %d channel %d: %d values, %.0f ms, %.1f -> %.1f, flags %x, %.0fx%.0f%s, begun %.0f ms late",
                  (int)view, prop, n, dur, s[0], last, (unsigned)flags, w, h, t.layer ? ", cached" : "", late);
        lb[sizeof(lb) - 1] = 0;
        host_log(lb);
    }
}

/* Any thread: the engine gave a track for this view and channel. */
extern "C" void azimuth_motion_track(int32_t view, int prop, int flags, const float *samples, int count, double emit_ms)
{
    if (!s_root_panel || count < 1) return;
    std::vector<float> s(samples, samples + count);
    s_root_panel->Dispatcher->RunAsync(Windows::UI::Core::CoreDispatcherPriority::Normal,
        ref new Windows::UI::Core::DispatchedHandler([view, prop, flags, s, emit_ms]() {
            try { track_begin(view, prop, flags, s, emit_ms); }
            catch (...) { host_log("[track] starting a track threw"); }
        }));
}

/* Any thread: the engine wrote to a channel a track is running on. */
extern "C" void azimuth_motion_track_cancel(int32_t view, int prop)
{
    if (!s_root_panel) return;
    long long key = track_key(view, prop);
    s_root_panel->Dispatcher->RunAsync(Windows::UI::Core::CoreDispatcherPriority::Normal,
        ref new Windows::UI::Core::DispatchedHandler([key]() { track_end(key, 0); }));
}

/* Any thread: the engine's clock fell behind by this much: the tracks that
   keep its time (flag 2 and not flag 1) go back as far. */
extern "C" void azimuth_motion_tracks_rewind(float ms)
{
    if (!s_root_panel || !(ms > 0)) return;
    s_root_panel->Dispatcher->RunAsync(Windows::UI::Core::CoreDispatcherPriority::Normal,
        ref new Windows::UI::Core::DispatchedHandler([ms]() {
            for (auto it = s_tracks.begin(); it != s_tracks.end(); ++it) {
                if (!(it->second.flags & 2) || (it->second.flags & 1)) continue;
                try {
                    auto at = it->second.sb->GetCurrentTime();
                    at.Duration -= (long long)(ms * 10000.0);
                    if (at.Duration < 0) at.Duration = 0;
                    it->second.sb->Seek(at);
                } catch (...) { }
            }
        }));
}

/* ---- Animations nobody can see ----
 * Discord keeps "skeleton" rows, each pulsing by a worklet, under a view it
 * has hidden, for as long as the screen above them is up: the engine then
 * has an animation running for ever, writes fourteen opacities a frame,
 * and with them the host steps it sixty times a second and XAML composes
 * sixty frames a second, of a still picture.  That took a sixth of a core
 * on the UI thread alone (measured on the Lumia 1020, idle on a chat
 * screen: 750 to 850 ms of UI thread CPU in every 5 s).
 *
 * So the renderer says whether anything the engine moves can be seen: a
 * view under a collapsed one (hidden, or a page its navigator does not
 * show) cannot.  When nothing has shown for two seconds, the host steps
 * the engine four times a second (host_motion.c); the first write to a
 * view that shows, any new command from the guest and any pass that makes
 * or places an element bring every frame back at once. */
static volatile LONG s_motion_unseen;
static ULONGLONG s_motion_seen_at;
#define MOTION_UNSEEN_MS 2000

extern "C" int azimuth_motion_unseen(void) { return s_motion_unseen != 0; }

/* Can the view be seen, as far as its place in the tree goes?  Only what
   the renderer itself knows is asked (no call into XAML): whether it or a
   view above it was collapsed when it was placed. */
static bool motion_shows(int32_t id, const ViewNode *node)
{
    /* a size or a padding the engine drives may be opening it from nothing */
    const VtMotion *m = view_tree_node_motion(node);
    if (m && (m->has & ((1u << 17) | (1u << 18) | (1u << 19) | (1u << 27)))) return true;
    int32_t cur = id;
    for (int guard = 0; guard < 300; guard++) {
        auto it = s_nodes.find(cur);
        if (it == s_nodes.end()) return false;      /* no element: nothing to see */
        if (it->second.at_hidden) return false;
        if (cur == s_root_id || !it->second.parent_id) return true;    /* the root, a sheet, or not known */
        cur = it->second.parent_id;
    }
    return true;
}

/* Views the engine has written to while they could not be seen: their
   elements have not had those writes.  A pass that un-hides anything has
   them looked at again. */
static std::set<int32_t> s_motion_held;
static bool s_unhidden;

static void apply_motion(const ViewNode *node, Realized &r);

static void motion_release(void)
{
    for (auto it = s_motion_held.begin(); it != s_motion_held.end(); ) {
        const ViewNode *node = view_tree_get(*it);
        auto n = s_nodes.find(*it);
        if (!node || n == s_nodes.end()) { it = s_motion_held.erase(it); continue; }
        if (!motion_shows(*it, node)) { ++it; continue; }
        if (n->second.gen == node->gen && view_tree_node_motion(node) &&
            n->second.motion_rev != view_tree_node_motion_rev(node)) {
            apply_motion(node, n->second);
            n->second.motion_rev = view_tree_node_motion_rev(node);
        }
        it = s_motion_held.erase(it);
    }
}

static void motion_seen(bool seen)
{
    ULONGLONG now = GetTickCount64();
    if (seen || !s_motion_seen_at) s_motion_seen_at = now;
    LONG unseen = now - s_motion_seen_at >= MOTION_UNSEEN_MS ? 1 : 0;
    if (InterlockedExchange(&s_motion_unseen, unseen) != unseen)
        host_log(unseen ? "[motion] nothing that moves can be seen: the engine steps four times a second"
                        : "[motion] something that moves can be seen: the engine steps every frame");
}

/* The views the engine wrote to since the last time, and nothing else:
   an animation frame must not cost a render pass. */
static volatile LONG s_motion_pending;
static double perf_now_ms(void);
static void perf_motion(double ms);

static void do_motion(void)
{
    UiPhase ph("motion", s_motion_unseen == 0);
    InterlockedExchange(&s_motion_pending, 0);
    if (!s_root_panel) return;
#ifdef AZIMUTH_PERF
    double began = perf_now_ms();
#endif
    view_tree_lock();
    try {
        int32_t ids[256], n;
        bool seen = false;      /* does anything of what moved show? */
        do {
            n = view_tree_motion_take_dirty(ids, 256);
            for (int32_t i = 0; i < n; i++) {
                auto it = s_nodes.find(ids[i]);
                const ViewNode *node = view_tree_get(ids[i]);
                if (it == s_nodes.end() || !node) continue;
                Realized &r = it->second;
                /* an element the next render is going to remake or re-prop
                   gets its motion there */
                if (r.gen != node->gen || r.props_rev != node->props_rev) continue;
                if (view_tree_node_motion(node)) {
                    /* A view that cannot be seen is not written to: every
                       write to an element has XAML compose a frame, shown
                       or not (20 writes a second to hidden views cost the
                       UI thread 75 ms a second on the Lumia 1020).  It
                       gets what the engine last wrote when it shows
                       (motion_release). */
                    if (!motion_shows(ids[i], node)) {
                        s_motion_held.insert(ids[i]);
                        continue;
                    }
                    seen = true;
                    s_in_motion_pass = true;
                    apply_motion(node, r);
                    s_in_motion_pass = false;
                    if (s_slide_on) {
                        const VtMotion *vm = view_tree_node_motion(node);
                        auto &w = s_slide_writes[((unsigned long long)(unsigned)r.vk << 32) | (vm ? vm->has : 0)];
                        if (!w.first++) w.second = ids[i];
                    }
                } else {
                    apply_props(node, r, false);     /* its worklet is gone */
                }
                r.motion_rev = view_tree_node_motion_rev(node);
            }
        } while (n == 256);
        motion_seen(seen);
    } catch (...) {
        host_log("[azimuth] motion update threw");
    }
    view_tree_unlock();
    if (!s_remake.empty()) azimuth_update();    /* this thread: a pass, now */
#ifdef AZIMUTH_PERF
    perf_motion(perf_now_ms() - began);
#endif
}

/* ---- Placing children: existing elements are moved, never remade ---- */

static void remove_from_panel(Panel^ panel, UIElement^ el)
{
    unsigned int idx = 0;
    if (panel && el && panel->Children->IndexOf(el, &idx))
        panel->Children->RemoveAt(idx);
    /* a panel of ours lays out from a list of its own: the element leaves that too */
    if (auto az = dynamic_cast<Phoenicia::AzPanel^>(panel)) az->Forget(el);
}

/* Empty a container (it is about to be replaced). */
static void release_children(Realized &r)
{
    for (size_t i = 0; i < r.placed.size(); i++) {
        auto it = s_nodes.find(r.placed[i]);
        if (it != s_nodes.end() && it->second.parent == r.container) {
            it->second.parent = nullptr;
            it->second.parent_id = 0;
        }
    }
    if (r.container) r.container->Children->Clear();
    r.placed.clear();
}

/* Make r.container hold exactly the kids, in order.  Children that are
   already in the right place are not touched at all. */
static void place_children(int32_t parent_id, Realized &r, const std::vector<Kid> &kids)
{
    Panel^ container = r.container;
    bool same = r.placed.size() == kids.size();
    for (size_t i = 0; same && i < kids.size(); i++) {
        auto it = s_nodes.find(kids[i].id);
        if (r.placed[i] != kids[i].id || it == s_nodes.end() ||
            it->second.parent != container)
            same = false;
    }
    if (same) return;

    auto children = container->Children;

    /* take out what is no longer a child */
    for (size_t i = 0; i < r.placed.size(); i++) {
        int32_t old = r.placed[i];
        bool keep = false;
        for (size_t k = 0; k < kids.size(); k++)
            if (kids[k].id == old) { keep = true; break; }
        if (keep) continue;
        auto it = s_nodes.find(old);
        if (it != s_nodes.end() && it->second.parent == container) {
            unsigned int idx = 0;
            if (children->IndexOf(it->second.el, &idx)) children->RemoveAt(idx);
            it->second.parent = nullptr;
            it->second.parent_id = 0;
        }
    }

    /* put each child at its index */
    unsigned int size = children->Size;
    bool is_list = row_cache_on() && s_lists.find(parent_id) != s_lists.end();
    for (size_t i = 0; i < kids.size(); i++) {
        auto it = s_nodes.find(kids[i].id);
        if (it == s_nodes.end()) continue;
        Realized &c = it->second;
        unsigned int at = (unsigned int)i < size ? (unsigned int)i : size;
        if (c.parent != container) {
            if (c.parent) remove_from_panel(c.parent, c.el);
            {
                PERF_T0();
                if (at >= size) children->Append(c.el);
                else children->InsertAt(at, c.el);
#ifdef AZIMUTH_PERF
                double took = perf_cpu_ms() - perf_t0;
                s_t_append += took;
                s_n_append++;
                if (took > s_t_append_max) s_t_append_max = took;
#endif
            }
            size++;
            c.parent = container;
            /* a row of a list: a bitmap from here on */
            if (is_list && c.vk != PVK_VIDEO && c.el->CacheMode == nullptr) {
                try { c.el->CacheMode = ref new BitmapCache(); } catch (...) { }
            }
        } else {
            unsigned int idx = 0;
            if (!children->IndexOf(c.el, &idx)) {
                if (at >= size) children->Append(c.el);
                else children->InsertAt(at, c.el);
                size++;
            } else if (idx != at && at < size) {
                children->RemoveAt(idx);
                at = (unsigned int)i < size - 1 ? (unsigned int)i : size - 1;
                if (at >= size - 1) children->Append(c.el);
                else children->InsertAt(at, c.el);
            }
        }
        c.parent_id = parent_id;
    }

    r.placed.clear();
    for (size_t i = 0; i < kids.size(); i++)
        r.placed.push_back(kids[i].id);
}

/* The part of an element's placement that comes from its own props:
   alignment (text-align, gravity) and margin.  "extra" is what the parent
   adds to the margin (gap, padding). */
struct SlotWant {
    HorizontalAlignment ha;
    VerticalAlignment   va;
    Thickness           m;
    bool                hidden;
    int                 z;
    bool                hit;
};

static SlotWant slot_want(const ViewNode *c, viewkind_t vk, Thickness extra)
{
    SlotWant w;
    HorizontalAlignment ha = HorizontalAlignment::Stretch;
    VerticalAlignment va = VerticalAlignment::Stretch;
    if (is_text_kind(vk) && prop_is(c, RK_TEXT_ALIGN, "center"))
        ha = HorizontalAlignment::Center;

    const char *gravity = view_tree_node_str(c, RK_GRAVITY);
    if (gravity) {
        if (strstr(gravity, "bottom")) va = VerticalAlignment::Bottom;
        else if (strstr(gravity, "top")) va = VerticalAlignment::Top;
        else if (strstr(gravity, "center_vertical")) va = VerticalAlignment::Center;
        if (strstr(gravity, "center_horizontal")) ha = HorizontalAlignment::Center;
        else if (strstr(gravity, "right") || strstr(gravity, "end")) ha = HorizontalAlignment::Right;
        else if (strstr(gravity, "left") || strstr(gravity, "start")) ha = HorizontalAlignment::Left;
        if (strcmp(gravity, "center") == 0) {
            va = VerticalAlignment::Center;
            ha = HorizontalAlignment::Center;
        }
    }

    Thickness m = get_thickness(c, PROP_MARGIN);        /* every kind has one */
    m.Left += extra.Left; m.Top += extra.Top;
    m.Right += extra.Right; m.Bottom += extra.Bottom;

    double z = 0;
    w.ha = ha;
    w.va = va;
    w.m = m;
    w.hidden = view_tree_node_bool(c, RK_HIDDEN) != 0;
    /* Phoenicia's own setting: no gift button in the message box (9 is the test id) */
    if (!w.hidden && phx_setting_no_gift() && prop_is(c, 9, "composer.gift")) w.hidden = true;
    /* paint/hit order among overlapping siblings, and click-through layers */
    w.z = prop_number(c, RK_ZINDEX, &z) ? (int)z : 0;
    w.hit = !prop_is(c, RK_POINTER_EVENTS, "none");
    return w;
}

/* Give the element the placement, setting only what it does not have. */
static void slot_apply(int32_t id, UIElement^ el, const SlotWant &w)
{
    auto it = s_nodes.find(id);
    if (it == s_nodes.end()) return;
    Realized &r = it->second;
    float m[4] = { (float)w.m.Left, (float)w.m.Top, (float)w.m.Right, (float)w.m.Bottom };
    bool margin = m[0] != r.at_m[0] || m[1] != r.at_m[1] || m[2] != r.at_m[2] || m[3] != r.at_m[3];
    uint8_t ha = (uint8_t)(int)w.ha, va = (uint8_t)(int)w.va;
    if (ha == r.at_ha && va == r.at_va && !margin && w.hidden == r.at_hidden &&
        w.z == r.at_z && w.hit == r.at_hit)
        return;
    auto fe = dynamic_cast<FrameworkElement^>(el);
    if (!fe) return;
    if (ha != r.at_ha) { fe->HorizontalAlignment = w.ha; r.at_ha = ha; }
    if (va != r.at_va) { fe->VerticalAlignment = w.va; r.at_va = va; }
    if (margin) {
        fe->Margin = w.m;
        r.at_m[0] = m[0]; r.at_m[1] = m[1]; r.at_m[2] = m[2]; r.at_m[3] = m[3];
    }
    if (w.hidden != r.at_hidden) {
        fe->Visibility = w.hidden ? Windows::UI::Xaml::Visibility::Collapsed
                                  : Windows::UI::Xaml::Visibility::Visible;
        r.at_hidden = w.hidden;
        if (!w.hidden) s_unhidden = true;       /* what is under it may have writes waiting */
    }
    if (w.z != r.at_z) { Canvas::SetZIndex(fe, w.z); r.at_z = w.z; }
    if (w.hit != r.at_hit) { fe->IsHitTestVisible = w.hit; r.at_hit = w.hit; }
}

static void base_slot(int32_t id, UIElement^ el, const ViewNode *c, viewkind_t vk, Thickness extra)
{
    slot_apply(id, el, slot_want(c, vk, extra));
}

/* ---- Children of a view, a stack or a flow: Azimuth's own panel ---- */
#define PHX_ROW_ID      (-7001)     /* Phoenicia's row in Discord's settings (below) */
#define RK_GAP_X        221
#define RK_GAP_Y        222
#define RK_FLEX_BASIS   199
#define RK_SHRINK       460
#define RK_MARGIN_AUTO  288
#define RK_INSET_PCT    254
#define RK_HAIRLINE     228

static float az_nan(void) { return std::numeric_limits<float>::quiet_NaN(); }
static bool fin_f(float v) { return v == v && v < 1e30f && v > -1e30f; }

/* A size prop: a number, "fill", or "N%". */
static void az_size(const ViewNode *c, uint16_t key, float *own, float *pct, bool *fill)
{
    *own = *pct = az_nan();
    *fill = false;
    for (int32_t i = 0; i < c->prop_count; i++) {
        const VtProp *p = &c->props[i];
        if (p->key != key) continue;
        if (p->tag == WV_F64) { if (p->v.f64 >= 0) *own = (float)p->v.f64; }
        else if (p->tag == WV_I32) { if (p->v.i32 >= 0) *own = (float)p->v.i32; }
        else if (p->tag == WV_STR && p->v.str.data) {
            const char *t = p->v.str.data;
            size_t n = strlen(t);
            if (strcmp(t, "fill") == 0) *fill = true;
            else if (n > 1 && t[n - 1] == '%') *pct = (float)(atof(t) / 100.0);
        }
        return;
    }
}

static float az_number(const ViewNode *c, uint16_t key)
{
    double v;
    return prop_number(c, key, &v) ? (float)v : az_nan();
}

/* What a child asks of its parent's layout. */
static void az_child(const ViewNode *c, viewkind_t vk, Phoenicia::AzChild &a)
{
    az_size(c, PROP_WIDTH, &a.w, &a.pct_w, &a.fill_w);
    az_size(c, PROP_HEIGHT, &a.h, &a.pct_h, &a.fill_h);
    if (view_tree_node_bool(c, RK_HAIRLINE)) a.h = 0.5f;        /* one screen pixel */
    if (vk == PVK_SPINNER) {
        if (!(a.w == a.w)) a.w = 48;
        if (!(a.h == a.h)) a.h = a.w;
    }
    {
        /* a minimum may be a fraction of the parent ("33.333%": each of
           three tabs takes a third) */
        bool f1;
        float own;
        az_size(c, RK_MIN_WIDTH, &own, &a.min_pct_w, &f1);
        a.min_own_w = a.min_w = fin_f(own) ? own : az_number(c, RK_MIN_WIDTH);
        az_size(c, RK_MIN_HEIGHT, &own, &a.min_pct_h, &f1);
        a.min_own_h = a.min_h = fin_f(own) ? own : az_number(c, RK_MIN_HEIGHT);
    }
    a.max_w = az_number(c, RK_MAX_WIDTH);
    a.max_h = az_number(c, RK_MAX_HEIGHT);
    if (!(a.max_w > 0)) a.max_w = az_nan();
    if (!(a.max_h > 0)) a.max_h = az_nan();
    Thickness m = get_thickness(c, PROP_MARGIN);
    a.m[0] = (float)m.Left; a.m[1] = (float)m.Top; a.m[2] = (float)m.Right; a.m[3] = (float)m.Bottom;
    a.auto_m[0] = a.auto_m[1] = a.auto_m[2] = a.auto_m[3] = false;
    a.inset[0] = a.inset[1] = a.inset[2] = a.inset[3] = az_nan();
    a.gh = a.gv = 0;
    a.shrink = false;
    a.absolute = a.hidden = false;
    a.basis = az_nan();
    a.basis_auto = false;
    a.auto_main = 0;
    a.flex = 0;
    for (int32_t i = 0; i < c->prop_count; i++) {
        const VtProp *p = &c->props[i];
        switch (p->key) {
        case RK_MARGIN_AUTO:
            if (p->tag == WV_ARR)
                for (int32_t k = 0; k < 4 && k < p->v.arr.nwords; k++) a.auto_m[k] = p->v.arr.words[k] != 0;
            break;
        case RK_INSET_PCT:
            if (p->tag == WV_RECT)
                for (int k = 0; k < 4; k++) a.inset[k] = p->v.rect[k];
            else if (p->tag == WV_ARR && p->v.arr.words && p->v.arr.nwords >= 4)
                /* as an array: four floats, kept as their bits (the GIF
                   grid's right column is insetPct [0.5, 0, 0, 0]) */
                for (int k = 0; k < 4; k++) memcpy(&a.inset[k], &p->v.arr.words[k], 4);
            break;
        case RK_SHRINK:   a.shrink = p->tag == WV_BOOL && p->v.boolean; break;
        case RK_ABSOLUTE: a.absolute = p->tag == WV_BOOL && p->v.boolean; break;
        case RK_HIDDEN:   a.hidden = p->tag == WV_BOOL && p->v.boolean; break;
        case PROP_FLEX:
            if (p->tag == WV_F64 && p->v.f64 > 0) a.flex = (float)p->v.f64;
            else if (p->tag == WV_I32 && p->v.i32 > 0) a.flex = (float)p->v.i32;
            break;
        case RK_FLEX_BASIS:
            if (p->tag == WV_F64) a.basis = (float)p->v.f64;
            else if (p->tag == WV_I32) a.basis = (float)p->v.i32;
            else if (p->tag == WV_STR && p->v.str.data && strcmp(p->v.str.data, "auto") == 0) a.basis_auto = true;
            break;
        case RK_GRAVITY:
            if (p->tag == WV_STR && p->v.str.data) {
                /* tokens joined by '|'; "center" alone is both axes */
                const char *t = p->v.str.data;
                while (*t) {
                    const char *e = strchr(t, '|');
                    size_t n = e ? (size_t)(e - t) : strlen(t);
                    if (n == 3 && !strncmp(t, "top", 3)) a.gv = 1;
                    else if (n == 6 && !strncmp(t, "bottom", 6)) a.gv = 3;
                    else if (n == 15 && !strncmp(t, "center_vertical", 15)) a.gv = 2;
                    else if (n == 17 && !strncmp(t, "center_horizontal", 17)) a.gh = 2;
                    else if ((n == 5 && !strncmp(t, "start", 5)) || (n == 4 && !strncmp(t, "left", 4))) a.gh = 1;
                    else if ((n == 3 && !strncmp(t, "end", 3)) || (n == 5 && !strncmp(t, "right", 5))) a.gh = 3;
                    else if (n == 6 && !strncmp(t, "center", 6)) a.gh = a.gv = 2;
                    t += n;
                    if (*t == '|') t++;
                }
            }
            break;
        }
    }
    a.mw = a.mh = 0;
    a.line = 0;
    a.kind = is_text_kind(vk) ? 1 : 0;
}

/* An hscroll's children: what share of its viewport each asks for. */
static void hscroll_children(Realized &r, const std::vector<Kid> &kids)
{
    auto content = dynamic_cast<Phoenicia::AzScrollContent^>(r.container);
    if (!content) return;
    content->frac.resize(kids.size());
    content->min_frac.resize(kids.size());
    for (size_t i = 0; i < kids.size(); i++) {
        float own, pct, mown, mpct;
        bool fill, mfill;
        az_size(kids[i].node, PROP_WIDTH, &own, &pct, &fill);
        az_size(kids[i].node, RK_MIN_WIDTH, &mown, &mpct, &mfill);
        content->frac[i] = fill ? 1.0f : pct;
        content->min_frac[i] = mfill ? 1.0f : mpct;
    }
    content->Changed();
}

static void layout_az(const ViewNode *node, Realized &r, const std::vector<Kid> &kids)
{
    if (!r.az) {
        if (kids.empty()) return;           /* nothing to hold yet */
        r.az = ref new Phoenicia::AzPanel();
        safe_cast<Border^>(r.el)->Child = r.az;
        r.container = r.az;
    }
    place_children(node->id, r, kids);

    Phoenicia::AzPanel^ p = r.az;
    float pad_was[4] = { p->pad[0], p->pad[1], p->pad[2], p->pad[3] };
    p->mode = (r.vk == PVK_STACK || r.vk == PVK_POPOVER) ? 0 : r.vk == PVK_FLOW ? 2 : 1;
    p->row = r.vk == PVK_FLOW || flow_is_horizontal(node);
    p->align = prop_is(node, RK_ALIGN, "center") ? 1 : prop_is(node, RK_ALIGN, "end") ? 2 :
               prop_is(node, RK_ALIGN, "stretch") ? 3 : 0;
    p->justify = prop_is(node, RK_JUSTIFY, "center") ? 1 : prop_is(node, RK_JUSTIFY, "end") ? 2 :
                 prop_is(node, RK_JUSTIFY, "between") ? 3 : 0;
    double v, gap = get_gap(node);
    p->gap_x = prop_number(node, RK_GAP_X, &v) ? (float)v : (float)gap;
    p->gap_y = prop_number(node, RK_GAP_Y, &v) ? (float)v : (float)gap;
    if (p->gap_x < 0) p->gap_x = 0;
    if (p->gap_y < 0) p->gap_y = 0;
    /* overlaid children are placed in the box inside the border, which is
       the panel and the padding around it */
    double bw = (prop_number(node, PROP_BORDER_WIDTH, &v) && v > 0 && find_prop(node, PROP_BORDER_COLOR)) ? v : 0;
    Thickness pad = get_thickness(node, PROP_PADDING);
    p->pad[0] = (float)(pad.Left > bw ? pad.Left - bw : 0);
    p->pad[1] = (float)(pad.Top > bw ? pad.Top - bw : 0);
    p->pad[2] = (float)(pad.Right > bw ? pad.Right - bw : 0);
    p->pad[3] = (float)(pad.Bottom > bw ? pad.Bottom - bw : 0);
    /* a flat view's padding is the panel's own, and may be the engine's */
    if (r.flat) { p->pad[0] = pad_was[0]; p->pad[1] = pad_was[1]; p->pad[2] = pad_was[2]; p->pad[3] = pad_was[3]; }

    p->kids.resize(kids.size());
    p->els.resize(kids.size());
    for (size_t i = 0; i < kids.size(); i++) {
        az_child(kids[i].node, kids[i].vk, p->kids[i]);
        if (kids[i].id == PHX_ROW_ID) p->kids[i].fill_w = true;
        p->els[i] = kids[i].el;
        /* the panel has the margin and the place: the element keeps
           neither, only whether it shows and takes touches */
        SlotWant w;
        double z = 0;
        w.ha = HorizontalAlignment::Stretch;
        w.va = VerticalAlignment::Stretch;
        w.m = Thickness(0);
        w.hidden = p->kids[i].hidden;
        w.z = prop_number(kids[i].node, RK_ZINDEX, &z) ? (int)z : 0;
        w.hit = !prop_is(kids[i].node, RK_POINTER_EVENTS, "none");
        slot_apply(kids[i].id, kids[i].el, w);
    }
    /* the one child of a paging hscroll: its children are pages, each as
       wide as the scroll (Leyline v1.onMeasure) */
    {
        auto hs = s_hscrolls.find(view_tree_parent_of(node->id));
        if (hs != s_hscrolls.end() && hs->second.paging) {
            float pw = hscroll_page_w(hs->second);
            if (pw > 0)
                for (size_t i = 0; i < p->kids.size(); i++)
                    if (!p->kids[i].absolute) p->kids[i].w = pw;
        }
    }
    p->Changed();
}

static void layout_children(const ViewNode *node, Realized &r, const std::vector<Kid> &kids)
{
    viewkind_t vk = r.vk;
    s_stat_relaid++;

    if (is_az_kind(vk)) {
        layout_az(node, r, kids);
        return;
    }

    if (vk == PVK_LIST && !is_hscroll(node, vk)) list_take_anchor(node->id, r);
    place_children(node->id, r, kids);

    if (is_layer_kind(vk)) {
        /* a z-stack: children are layered on top of each other (background
           image, content, overlays); the padding is its Border's */
        for (size_t i = 0; i < kids.size(); i++) {
            base_slot(kids[i].id, kids[i].el, kids[i].node, kids[i].vk, Thickness(0));
        }
    } else if (vk == PVK_NAVIGATOR) {
        /* only the indexed child shows (the last one without an index) */
        int32_t idx = -1;
        for (int32_t i = 0; i < node->prop_count; i++) {
            if (node->props[i].key == PROP_INDEX && node->props[i].tag == WV_I32) {
                idx = node->props[i].v.i32;
                break;
            }
        }
        /* "layers" (Discord's home/chat panels) shows every page, stacked in
           order; the guest slides them with worklets. */
        bool layers = prop_is(node, RK_TRANSITION, "layers");
        /* idx counts the node's children; kids may have skipped missing ones */
        for (size_t i = 0; i < kids.size(); i++) {
            int32_t pos = -1;
            for (int32_t k = 0; k < node->nchildren; k++)
                if (node->children[k] == kids[i].id) { pos = k; break; }
            bool show = layers || ((idx >= 0) ? (pos == idx) : (pos == node->nchildren - 1));
            SlotWant w = slot_want(kids[i].node, kids[i].vk, Thickness(0));
            w.hidden = !show;
            slot_apply(kids[i].id, kids[i].el, w);
        }
        if (!layers && node->nchildren > 0 && view_tree_node_has_event(node, "appeared")) {
            int32_t shown = idx >= 0 ? idx : node->nchildren - 1;
            if (shown > node->nchildren - 1) shown = node->nchildren - 1;
            long long key = ((long long)node->children[shown] << 32) | (unsigned int)shown;
            auto was = s_nav_shown.find(node->id);
            if (was == s_nav_shown.end() || was->second != key) {
                s_nav_shown[node->id] = key;
                s_appeared.push_back(std::make_pair(node->id, shown));
            }
        }
    } else {
        for (size_t i = 0; i < kids.size(); i++)
            base_slot(kids[i].id, kids[i].el, kids[i].node, kids[i].vk, Thickness(0));
        if (is_hscroll(node, vk)) hscroll_children(r, kids);
        else if (vk == PVK_LIST) list_changed(node, r, false);
    }
}

/* The elements of nodes that are gone, off the screen already, waiting to
   be let go. */
static std::deque<UIElement^> s_grave;
#define GRAVE_A_FRAME 40

static void grave_drain(void)
{
    for (int i = 0; i < GRAVE_A_FRAME && !s_grave.empty(); i++) s_grave.pop_front();
}

/* Forget a node's element and take it off the screen.  with_parent: the
   node above it is being forgotten too, and its element goes with that
   one's, without a call of its own. */
static void discard_node(int32_t id, bool with_parent = false)
{
    auto it = s_nodes.find(id);
    if (it == s_nodes.end()) return;
    try {
        if (it->second.parent && !with_parent)
            remove_from_panel(it->second.parent, it->second.el);
    } catch (...) { }
    element_forget(it->second.el);
    if (it->second.vk == PVK_VIDEO) video_discard(id, it->second.el);
    if (it->second.vk == PVK_PLAYER) player_discard(id);
    portal_forget(id);
    track_forget(id);
    {
        PERF_T0();
        /* Its element is not let go here: the last hold on an element is
           where XAML frees it, some 30 us each on the Lumia 1020, and a
           screen that closes has hundreds.  They are kept a little longer
           and let go a few a frame (grave_drain). */
        if (s_root_panel) s_grave.push_back(it->second.el);
        s_nodes.erase(it);
        PERF_ADD(s_t_freed);
    }
    s_known_text.erase(id);
    s_forced_serial.erase(id);
    s_lists.erase(id);
    s_hscrolls.erase(id);
    {
        auto pan = s_pans.find(id);
        if (pan != s_pans.end()) { pan_unlock(pan->second); s_pans.erase(pan); }
    }
    s_vis.erase(id);
    s_nav_shown.erase(id);
    if (!s_motion_held.empty()) s_motion_held.erase(id);
    s_stat_removed++;
}

/* ---- "Phoenicia Settings", in Discord's own settings ----
 * Discord's settings screen is the guest's, and the guest knows nothing of
 * Phoenicia.  So the renderer adds a card of its own above the first
 * section, with one row that opens Phoenicia's settings page: when the
 * "Account" row (testID settings.row.account) is realized, the section
 * around it is remembered, and the card is placed before that section
 * among its parent's children.  The card is no node of the view tree; it
 * has an id no guest node has, and wears the Account row's colours, so it
 * follows Discord's theme. */
#define RK_TEST_ID      9

static int32_t   s_sync_path[260];          /* the nodes above the one being synced */
static int32_t   s_settings_section = 0;    /* the section the card goes before */
static int32_t   s_settings_account = 0;    /* the row whose look it copies */
static ViewNode  s_phx_row_node;            /* what layout sees: a plain view */

static bool first_color(int32_t id, const char *kind, uint16_t key, uint32_t *out, int depth)
{
    const ViewNode *n = view_tree_get(id);
    if (!n || depth > 8) return false;
    if (strcmp(n->kind, kind) == 0) {
        for (int32_t i = 0; i < n->prop_count; i++) {
            if (n->props[i].key != key) continue;
            if (n->props[i].tag == WV_I32) { *out = (uint32_t)n->props[i].v.i32; return true; }
            if (n->props[i].tag == WV_I64) { *out = (uint32_t)n->props[i].v.i64; return true; }
        }
    }
    for (int32_t i = 0; i < n->nchildren; i++)
        if (first_color(n->children[i], kind, key, out, depth + 1)) return true;
    return false;
}

static Border^ phx_icon(const char *src, double w, double h, uint32_t tint)
{
    auto box = ref new Border();
    box->Width = w;
    box->Height = h;
    auto brush = ref new ImageBrush();
    brush->Stretch = Stretch::Uniform;
    box->Background = brush;
    res_into(box, src, true, tint, false, false);
    return box;
}

/* The card, made once; its look is redone when what it depends on changes. */
static UIElement^ phx_settings_row(void)
{
    static Border^ s_card;
    if (!s_card) {
        s_card = ref new Border();
        s_card->Tapped += ref new TappedEventHandler([](Object^, TappedRoutedEventArgs^ e) {
            press_hide();
            phx_settings_open();
            e->Handled = true;
        });
    }
    uint32_t back = 0x1497979F, text = 0xFFDCDDDE, dim = 0xFF96989D;
    const ViewNode *account = view_tree_get(s_settings_account);
    if (account) {
        first_color(s_settings_account, "view", PROP_BACKGROUND, &back, 0);
        first_color(s_settings_account, "text", PROP_COLOR, &text, 0);
        /* the chevron is the row's last picture: the dimmer of its two tints */
        uint32_t tint = 0;
        if (first_color(s_settings_account, "image", RK_TINT, &tint, 0)) dim = tint;
    }
    char sig[96];
    _snprintf(sig, sizeof(sig), "%08x %08x %08x %d %d %d %08x", (unsigned)back, (unsigned)text, (unsigned)dim,
              phx_setting_discord_font(), phx_setting_rounding(), phx_setting_phone_accent(),
              (unsigned)phx_accent_argb());
    sig[sizeof(sig) - 1] = 0;
    String^ tag = to_pstr(sig);
    if (String::CompareOrdinal(dynamic_cast<String^>(s_card->Tag), tag) == 0)
        return s_card;
    s_card->Tag = tag;

    double radius = 12;
    int rounding = phx_setting_rounding();
    if (rounding == 0) radius *= 0.4;
    else if (rounding == 2) radius *= 1.6;
    else if (rounding == 3) radius = 0;
    CornerRadius cr;
    cr.TopLeft = cr.TopRight = cr.BottomLeft = cr.BottomRight = radius;
    s_card->CornerRadius = cr;
    s_card->Background = brush_argb(back);

    auto row = ref new Grid();
    row->MinHeight = 32;               /* 56 with the padding, as Discord's rows */
    row->Margin = Thickness(12, 12, 12, 12);
    for (int i = 0; i < 3; i++) {
        auto col = ref new ColumnDefinition();
        col->Width = i == 1 ? GridLength(1, GridUnitType::Star) : GridLength(1, GridUnitType::Auto);
        row->ColumnDefinitions->Append(col);
    }
    auto icon = phx_icon("res://ic_mana_settings", 24, 24, text);
    icon->Margin = Thickness(4, 4, 16, 4);
    icon->VerticalAlignment = VerticalAlignment::Center;
    Grid::SetColumn(icon, 0);
    row->Children->Append(icon);

    auto label = ref new TextBlock();
    label->Text = "Phoenicia Settings";
    label->FontSize = 16;
    label->Foreground = brush_argb(text);
    label->VerticalAlignment = VerticalAlignment::Center;
    label->TextTrimming = TextTrimming::CharacterEllipsis;
    if (FontFamily^ face = gg_sans(500, false)) label->FontFamily = face;
    else label->FontWeight = Windows::UI::Text::FontWeights::Medium;
    Grid::SetColumn(label, 1);
    row->Children->Append(label);

    auto chevron = phx_icon("res://ic_mana_chevron_small_right", 12, 24, dim);
    chevron->Margin = Thickness(8, 0, 8, 0);
    chevron->VerticalAlignment = VerticalAlignment::Center;
    Grid::SetColumn(chevron, 2);
    row->Children->Append(chevron);

    s_card->Child = row;
    return s_card;
}

/* The card as a child for its parent's layout to place. */
static void phx_row_kid(std::vector<Kid> &kids)
{
    UIElement^ el = phx_settings_row();
    if (s_phx_row_node.id != PHX_ROW_ID) {
        /* a plain view as wide as its parent, like the sections below it */
        static VtProp s_props[1];
        static char s_fill[] = "fill";
        memset(&s_phx_row_node, 0, sizeof(s_phx_row_node));
        memset(s_props, 0, sizeof(s_props));
        s_props[0].key = PROP_WIDTH;
        s_props[0].tag = WV_STR;
        s_props[0].v.str.data = s_fill;
        s_props[0].v.str.len = 4;
        s_phx_row_node.id = PHX_ROW_ID;
        s_phx_row_node.props = s_props;
        s_phx_row_node.prop_count = 1;
        strcpy_s(s_phx_row_node.kind, sizeof(s_phx_row_node.kind), "view");
    }
    auto it = s_nodes.find(PHX_ROW_ID);
    if (it == s_nodes.end()) {
        Realized made;
        realized_defaults(made);
        made.el = el;
        made.container = nullptr;
        made.parent = nullptr;
        made.input = nullptr;
        made.label = nullptr;
        made.vk = PVK_VIEW;
        made.secure = false;
        made.gen = made.props_rev = made.children_rev = made.motion_rev = 0;
        made.visit = 0;
        made.msize_w = made.msize_h = 0;
        made.clip_token.Value = 0;
        s_nodes.insert(std::make_pair((int32_t)PHX_ROW_ID, made));
    }
    Kid kid;
    kid.id = PHX_ROW_ID;
    kid.node = &s_phx_row_node;
    kid.el = el;
    kid.vk = PVK_VIEW;
    kids.push_back(kid);
}

static UIElement^ sync_node(int32_t id, bool *changed, int depth);

static void portal_into_slot(int32_t id, std::vector<Kid> &kids, int depth)
{
    for (auto at = s_portal_at.begin(); at != s_portal_at.end(); ++at) {
        if (at->second != id) continue;
        auto c = s_portal_content.find(at->first);
        if (c == s_portal_content.end()) continue;
        bool ch = false;
        UIElement^ el = sync_node(c->second, &ch, depth + 1);
        const ViewNode *cn = view_tree_get(c->second);
        if (!el || !cn) continue;
        Kid kid;
        kid.id = c->second;
        kid.node = cn;
        kid.el = el;
        kid.vk = s_nodes[c->second].vk;
        kids.insert(kids.begin(), kid);
    }
}

/* Bring the element of node `id` (and everything under it) up to date.
 * Returns the element; *changed says whether the node itself was made or
 * had its props re-applied, which means its parent must place it again. */
/* ---- Sheets ----
 * A sheet is the child of whichever view asked for it, but is not laid out
 * there.  Leyline shows it in a window of its own over everything: risen
 * from the bottom edge, as tall as what is in it up to most of the
 * screen, over a scrim that dismisses it when tapped.  (A message's
 * context menu is one.)  Here: a layer above the tree, with a Grid per
 * sheet holding its scrim and, at the bottom, its element. */
#define RK_SCRIM_COLOR 433
#define RK_HIDDEN      236

struct SheetHost {
    Grid^ host;
    Windows::UI::Xaml::Shapes::Rectangle^ scrim;
    int32_t  parent_id;     /* the node whose child the sheet is */
    uint32_t pass;          /* the pass it was last met in */
    bool     panel;         /* it is a panel (the voice panel) */
    bool     banner;        /* a banner (a toast): over everything at the top, taps go past it */
    bool     popover;       /* a popover (a menu): beside the view it is a child of */
    int      pop_place;     /* 0 right, 1 left, 2 bottom, 3 top, 4 auto */
    int      pop_align;     /* 0 auto, 1 start, 2 end, 3 centre */
    double   pop_offset, pop_inset, pop_ai[4];
    std::string msg;        /* banner: what it says, so a new message shows again */
    Windows::UI::Xaml::DispatcherTimer^ timer;  /* banner: when it goes */
};
static std::map<int32_t, SheetHost> s_sheets;
static Grid^ s_sheet_layer = nullptr;
static void sheet_snap_request(void);

/* The sheet's element goes into its host rather than into its parent. */
/* ---- Popovers ----
 * A popover (a server's long-press menu) is a child of the view it is
 * about, its anchor, and is shown over everything beside it (Leyline's
 * overlays/o1): to the right or left of the anchor, or under or over it,
 * "offset" away; along the other axis its start or its end is the
 * anchor's ("auto": the start if it fits that way); and it stays
 * "edgeInset" inside the screen's edges.  anchorInset takes that much off
 * the anchor's box first.  Its scrim, if it has a colour, dims the rest,
 * and a tap on it dismisses the popover. */
#define RK_SCRIM          432
#define RK_PLACEMENT      357
#define RK_OFFSET         317
#define RK_EDGE_INSET     172
#define RK_ANCHOR_INSET   941

static int32_t s_pop_check;         /* the popover to look at again shortly */
static Windows::UI::Xaml::DispatcherTimer^ s_pop_timer;

static void popover_position(int32_t id)
{
    auto it = s_sheets.find(id);
    auto n = s_nodes.find(id);
    if (it == s_sheets.end() || n == s_nodes.end() || !s_root_panel) return;
    SheetHost &H = it->second;
    if (!H.popover) return;
    auto fe = dynamic_cast<FrameworkElement^>(n->second.el);
    if (!fe) return;
    double W = s_root_panel->ActualWidth, Hh = s_root_panel->ActualHeight;
    if (!(W > 0) || !(Hh > 0)) return;
    double inset = H.pop_inset, off = H.pop_offset;
    double al = W / 2, at = Hh / 2, ar = W / 2, ab = Hh / 2;       /* the anchor, if it cannot be found */
    auto an = s_nodes.find(H.parent_id);
    auto afe = an != s_nodes.end() ? dynamic_cast<FrameworkElement^>(an->second.el) : nullptr;
    if (afe && afe->ActualWidth > 0 && afe->ActualHeight > 0) {
        try {
            auto b = afe->TransformToVisual(s_root_panel)->TransformBounds(
                Windows::Foundation::Rect(0, 0, (float)afe->ActualWidth, (float)afe->ActualHeight));
            al = b.X + H.pop_ai[0];
            at = b.Y + H.pop_ai[1];
            ar = b.X + b.Width - H.pop_ai[2];
            ab = b.Y + b.Height - H.pop_ai[3];
        } catch (...) { }
    }
    bool side = H.pop_place == 0 || H.pop_place == 1;
    double maxw = !side ? W - 2 * inset : H.pop_place == 0 ? W - inset - (ar + off) : (al - off) - inset;
    if (maxw < 120) maxw = W - 2 * inset;
    double maxh = Hh - 2 * inset;
    if (maxw > 0 && fe->MaxWidth != maxw) fe->MaxWidth = maxw;
    if (maxh > 0 && fe->MaxHeight != maxh) fe->MaxHeight = maxh;
    double w = fe->ActualWidth, h = fe->ActualHeight;
    if (!(w > 0) || !(h > 0)) {
        try {
            fe->Margin = Thickness(0);
            fe->Measure(Windows::Foundation::Size((float)maxw, (float)maxh));
            w = fe->DesiredSize.Width;
            h = fe->DesiredSize.Height;
        } catch (...) { }
    }
    double x, y;
    if (side) {
        x = H.pop_place == 0 ? ar + off : al - off - w;
        int align = H.pop_align ? H.pop_align : (at + h <= Hh - inset ? 1 : 2);
        y = align == 1 ? at : align == 2 ? ab - h : at + ((ab - at) - h) / 2;
    } else {
        bool below = H.pop_place == 2 ||
                     (H.pop_place == 4 && (ab + off + h <= Hh - inset || Hh - ab >= at));
        y = below ? ab + off : at - off - h;
        int align = H.pop_align ? H.pop_align : (al + w <= W - inset ? 1 : 2);
        x = align == 1 ? al : align == 2 ? ar - w : al + ((ar - al) - w) / 2;
    }
    double xmax = W - inset - w, ymax = Hh - inset - h;
    if (x > xmax) x = xmax;
    if (x < inset) x = inset;
    if (y > ymax) y = ymax;
    if (y < inset) y = inset;
    fe->HorizontalAlignment = HorizontalAlignment::Left;
    fe->VerticalAlignment = VerticalAlignment::Top;
    Thickness m = fe->Margin;
    if (fabs(m.Left - x) > 0.5 || fabs(m.Top - y) > 0.5 || m.Right != 0 || m.Bottom != 0)
        fe->Margin = Thickness(x, y, 0, 0);
}

static void popover_place(int32_t id, SheetHost &H, const ViewNode *node, Realized &r)
{
    H.popover = true;
    auto scrim = prop_brush(node, RK_SCRIM);
    H.scrim->Fill = scrim ? scrim : brush_argb(0x00000000);     /* clear, and still takes the tap */
    const char *pl = view_tree_node_str(node, RK_PLACEMENT);
    H.pop_place = !pl ? 4 : !strcmp(pl, "right") ? 0 : !strcmp(pl, "left") ? 1 :
                  !strcmp(pl, "bottom") ? 2 : !strcmp(pl, "top") ? 3 : 4;
    const char *al = view_tree_node_str(node, RK_ALIGN);
    H.pop_align = !al ? 0 : !strcmp(al, "start") ? 1 : !strcmp(al, "end") ? 2 : !strcmp(al, "center") ? 3 : 0;
    double v;
    H.pop_offset = prop_number(node, RK_OFFSET, &v) ? v : 0;
    H.pop_inset = prop_number(node, RK_EDGE_INSET, &v) ? v : 8;
    Thickness ai = get_thickness(node, RK_ANCHOR_INSET);
    H.pop_ai[0] = ai.Left;
    H.pop_ai[1] = ai.Top;
    H.pop_ai[2] = ai.Right;
    H.pop_ai[3] = ai.Bottom;
    if (r.parent != H.host) {
        if (r.parent) remove_from_panel(r.parent, r.el);
        H.host->Children->Append(r.el);
        r.parent = H.host;
        r.parent_id = 0;
        if (auto fe = dynamic_cast<FrameworkElement^>(r.el))
            fe->SizeChanged += ref new SizeChangedEventHandler(
                [id](Object^, SizeChangedEventArgs^) { try { popover_position(id); } catch (...) { } });
        /* The guest gives it no opacity and has its motion engine bring
           it in.  Should the engine leave it clear, it is shown anyway. */
        s_pop_check = id;
        if (!s_pop_timer) {
            s_pop_timer = ref new DispatcherTimer();
            Windows::Foundation::TimeSpan ts;
            ts.Duration = 4000000;      /* 400 ms */
            s_pop_timer->Interval = ts;
            s_pop_timer->Tick += ref new Windows::Foundation::EventHandler<Object^>([](Object^, Object^) {
                s_pop_timer->Stop();
                auto n = s_nodes.find(s_pop_check);
                if (n == s_nodes.end() || s_sheets.find(s_pop_check) == s_sheets.end()) return;
                char lb[120];
                double o = n->second.el->Opacity;
                if (o < 0.05) n->second.el->Opacity = 1.0;
                _snprintf(lb, sizeof(lb), "[azimuth] popover %d: opacity %.2f after 400 ms%s", (int)s_pop_check, o,
                          o < 0.05 ? ", shown anyway" : "");
                lb[sizeof(lb) - 1] = 0;
                host_log(lb);
            });
        }
        s_pop_timer->Stop();
        s_pop_timer->Start();
        fprintf(stderr, "[azimuth] popover %d opened: placement %d align %d offset %.0f inset %.0f\n",
                (int)id, H.pop_place, H.pop_align, H.pop_offset, H.pop_inset);
    }
    popover_position(id);
    H.host->Visibility = Windows::UI::Xaml::Visibility::Visible;
}

/* Close a sheet as a tap on its scrim does: the guest's dismiss, or, for a
   sheet whose node is gone, just take it off the layer. */
static void sheet_dismiss(int32_t id)
{
    if (host_overlay_dismiss(id) >= 0) return;
    auto gone = s_sheets.find(id);
    unsigned int idx = 0;
    if (gone != s_sheets.end()) {
        if (s_sheet_layer && s_sheet_layer->Children->IndexOf(gone->second.host, &idx))
            s_sheet_layer->Children->RemoveAt(idx);
        s_sheets.erase(gone);
    }
}

/* ---- Swiping a sheet down ----
 * A sheet closes when it is pulled down: from anywhere in it that does not
 * scroll, or from a scroll that stands at its top.  A drag in a scroll is
 * the phone's own (its touch goes to the system's panning, and XAML hears
 * no more of the finger), so there the pull is seen in the scroll's
 * content: past the top, the phone draws it lower than the scroll's
 * offset puts it, and that is looked at each frame while the touch lasts.
 * Elsewhere the finger's own travel is followed. */
#define SHEET_SWIPE_TRAVEL  96.0    /* px the finger travels down */
#define SHEET_SWIPE_PULL    48.0    /* px the content is drawn past the top */

struct SheetSwipe {
    int32_t  id;
    unsigned pointer;
    bool     tracking;      /* the finger is down on the sheet */
    bool     done;          /* this touch closed it, or will not */
    double   down_x, down_y;
    ScrollViewer^ sv;       /* the scroll it went down in, at its top */
    double   base;          /* sheet_pull of that scroll when the finger went down */
    double   most;          /* the most it was pulled, this touch */
    ULONGLONG down_tick;
    bool     watching;
    Windows::Foundation::EventRegistrationToken tok;
};
static SheetSwipe s_swipe;

static void sheet_swipe_unwatch(void)
{
    if (!s_swipe.watching) return;
    s_swipe.watching = false;
    try { Windows::UI::Xaml::Media::CompositionTarget::Rendering -= s_swipe.tok; } catch (...) { }
}

static void sheet_swipe_close(const char *how, double by)
{
    char lb[120];
    int32_t id = s_swipe.id;
    s_swipe.done = true;
    s_swipe.sv = nullptr;
    sheet_swipe_unwatch();
    _snprintf(lb, sizeof(lb), "[sheet] %d swiped down (%s %.0f): closing", (int)id, how, by);
    lb[sizeof(lb) - 1] = 0;
    host_log(lb);
    sheet_dismiss(id);
}

/* How far a scroll's content is drawn below where its offset puts it. */
static double sheet_pull(ScrollViewer^ sv)
{
    auto content = dynamic_cast<UIElement^>(sv->Content);
    if (!content) return 0;
    auto at = content->TransformToVisual(sv)->TransformPoint(Windows::Foundation::Point(0, 0));
    auto fe = dynamic_cast<FrameworkElement^>(content);
    double top = fe ? fe->Margin.Top : 0;
    return at.Y - top + sv->VerticalOffset;
}

static void sheet_swipe_frame(void)
{
    if (!s_swipe.watching || s_swipe.done || !s_swipe.sv) { sheet_swipe_unwatch(); return; }
    ULONGLONG age = GetTickCount64() - s_swipe.down_tick;
    if (s_sheets.find(s_swipe.id) == s_sheets.end()) { sheet_swipe_unwatch(); return; }
    double pull = 0, off = 0;
    try {
        off = s_swipe.sv->VerticalOffset;
        pull = sheet_pull(s_swipe.sv) - s_swipe.base;
    } catch (...) { sheet_swipe_unwatch(); return; }
    if (off > 2) { s_swipe.done = true; sheet_swipe_unwatch(); return; }     /* it scrolled: not a pull */
    if (pull > s_swipe.most) s_swipe.most = pull;
    if (pull > SHEET_SWIPE_PULL) { sheet_swipe_close("pulled past the top by", pull); return; }
    /* the finger is up and the content is back: nothing came of it */
    if ((!s_swipe.tracking && age > 400 && pull < 1) || age > 4000) {
        static int s_said = 0;
        if (s_said < 30) {
            char lb[120];
            s_said++;
            _snprintf(lb, sizeof(lb), "[sheet] %d: a touch at the top of its scroll pulled it %.0f px (closes past %.0f)",
                      (int)s_swipe.id, s_swipe.most, SHEET_SWIPE_PULL);
            lb[sizeof(lb) - 1] = 0;
            host_log(lb);
        }
        sheet_swipe_unwatch();
    }
}

static void sheet_swipe_pressed(int32_t id, Object^ host, PointerRoutedEventArgs^ e)
{
    auto it = s_sheets.find(id);
    if (it == s_sheets.end() || !s_root_panel) return;
    SheetHost &H = it->second;
    if (H.panel || H.banner || H.popover) return;
    if (e->OriginalSource == static_cast<Object^>(H.scrim)) return;     /* the scrim's tap does that */
    sheet_swipe_unwatch();
    auto pt = e->GetCurrentPoint(s_root_panel)->Position;
    s_swipe.id = id;
    s_swipe.pointer = e->Pointer->PointerId;
    s_swipe.tracking = true;
    s_swipe.done = false;
    s_swipe.down_x = pt.X;
    s_swipe.down_y = pt.Y;
    s_swipe.down_tick = GetTickCount64();
    s_swipe.sv = nullptr;
    s_swipe.most = 0;
    /* the nearest scroll that goes up and down, between the finger and the sheet */
    auto at = dynamic_cast<DependencyObject^>(e->OriginalSource);
    for (int guard = 0; at != nullptr && guard < 200; guard++) {
        if (at == host) break;
        auto sv = dynamic_cast<ScrollViewer^>(at);
        if (sv && sv->VerticalScrollMode != ScrollMode::Disabled) {
            if (sv->VerticalOffset > 2) { s_swipe.done = true; return; }    /* not at its top */
            s_swipe.sv = sv;
            s_swipe.base = sheet_pull(sv);
            break;
        }
        at = VisualTreeHelper::GetParent(at);
    }
    if (s_swipe.sv) {
        s_swipe.watching = true;
        s_swipe.tok = Windows::UI::Xaml::Media::CompositionTarget::Rendering +=
            ref new Windows::Foundation::EventHandler<Object^>([](Object^, Object^) {
                try { sheet_swipe_frame(); } catch (...) { sheet_swipe_unwatch(); }
            });
    }
}

static void sheet_swipe_moved(int32_t id, PointerRoutedEventArgs^ e)
{
    if (!s_swipe.tracking || s_swipe.done || s_swipe.id != id || !s_root_panel ||
        e->Pointer->PointerId != s_swipe.pointer)
        return;
    auto pt = e->GetCurrentPoint(s_root_panel)->Position;
    double dx = pt.X - s_swipe.down_x, dy = pt.Y - s_swipe.down_y;
    if (dy < -PAN_SLOP || fabs(dx) > 2 * PAN_SLOP + (dy > 0 ? dy : 0)) {  /* up, or across */
        s_swipe.done = !s_swipe.sv;
        return;
    }
    if (dy > SHEET_SWIPE_TRAVEL && dy > 2 * fabs(dx)) sheet_swipe_close("the finger travelled", dy);
}

static void sheet_swipe_up(int32_t id, PointerRoutedEventArgs^ e)
{
    if (s_swipe.id != id || e->Pointer->PointerId != s_swipe.pointer) return;
    s_swipe.tracking = false;
}

static void sheet_swipe_listen(int32_t id, Grid^ host)
{
    host->AddHandler(UIElement::PointerPressedEvent, ref new PointerEventHandler(
        [id](Object^ o, PointerRoutedEventArgs^ e) { try { sheet_swipe_pressed(id, o, e); } catch (...) { } }), true);
    host->AddHandler(UIElement::PointerMovedEvent, ref new PointerEventHandler(
        [id](Object^, PointerRoutedEventArgs^ e) { try { sheet_swipe_moved(id, e); } catch (...) { } }), true);
    host->AddHandler(UIElement::PointerReleasedEvent, ref new PointerEventHandler(
        [id](Object^, PointerRoutedEventArgs^ e) { try { sheet_swipe_up(id, e); } catch (...) { } }), true);
    host->AddHandler(UIElement::PointerCanceledEvent, ref new PointerEventHandler(
        [id](Object^, PointerRoutedEventArgs^ e) { try { sheet_swipe_up(id, e); } catch (...) { } }), true);
    /* the capture lost when the phone's panning takes the finger is not
       the end of the touch: the pull is watched until it is let go */
}

static void sheet_place(int32_t id, int32_t parent_id, const ViewNode *node, Realized &r)
{
    auto it = s_sheets.find(id);
    if (it == s_sheets.end()) {
        SheetHost H;
        H.host = ref new Grid();
        H.scrim = ref new Windows::UI::Xaml::Shapes::Rectangle();
        H.scrim->Tapped += ref new TappedEventHandler(
            [id](Object^, TappedRoutedEventArgs^ e) {
                e->Handled = true;
                sheet_dismiss(id);
            });
        H.host->Children->Append(H.scrim);
        sheet_swipe_listen(id, H.host);
        H.parent_id = parent_id;
        H.pass = 0;
        H.panel = H.banner = H.popover = false;
        H.pop_place = H.pop_align = 0;
        H.pop_offset = H.pop_inset = 0;
        H.pop_ai[0] = H.pop_ai[1] = H.pop_ai[2] = H.pop_ai[3] = 0;
        it = s_sheets.insert(std::make_pair(id, H)).first;
        fprintf(stderr, "[azimuth] sheet %d opened under %d: %d children, hidden=%d fullscreen=%d panel=%d\n",
                (int)id, (int)parent_id, (int)node->nchildren, view_tree_node_bool(node, RK_HIDDEN),
                view_tree_node_bool(node, 219), view_tree_node_bool(node, 340));
    }
    SheetHost &H = it->second;
    H.parent_id = parent_id;
    H.pass = s_pass;
    H.panel = view_tree_node_bool(node, 340) != 0;
    H.banner = r.vk == PVK_BANNER;
    if (r.vk == PVK_POPOVER) {
        popover_place(id, H, node, r);
        return;
    }
    if (H.banner) {
        /* Leyline's banners are their own window over the app (overlays/d1):
           nothing dims, nothing under them stops taking taps, and a banner
           (a toast) comes down from the top like the phone's own
           notifications do, over sheets and the call panel too. */
        H.scrim->Visibility = Windows::UI::Xaml::Visibility::Collapsed;
        H.scrim->IsHitTestVisible = false;
        H.host->Background = nullptr;
        const char *said = view_tree_node_str(node, 74);    /* announce: the message */
        std::string msg = said ? said : "";
        bool fresh_msg = H.msg != msg || !H.timer;
        H.msg = msg;
        if (fresh_msg && r.parent == H.host) {
            /* the same banner with something new to say: down it comes again */
            H.host->Opacity = 1.0;
            H.host->IsHitTestVisible = true;
            auto tt0 = dynamic_cast<Windows::UI::Xaml::Media::TranslateTransform^>(H.host->RenderTransform);
            if (tt0) tt0->Y = 0;
        }
        if (fresh_msg) {
            /* The guest never takes a toast away here (on Android its exit
               comes by a path this host does not have yet), so it goes
               after five seconds, as the phone's own notifications do. */
            if (H.timer) H.timer->Stop();
            H.timer = ref new Windows::UI::Xaml::DispatcherTimer();
            Windows::Foundation::TimeSpan five;
            five.Duration = 50000000;
            H.timer->Interval = five;
            Grid^ host = H.host;
            auto timer = H.timer;
            H.timer->Tick += ref new Windows::Foundation::EventHandler<Object^>(
                [host, timer](Object^, Object^) {
                    timer->Stop();
                    auto tt = dynamic_cast<Windows::UI::Xaml::Media::TranslateTransform^>(host->RenderTransform);
                    if (!tt) { tt = ref new Windows::UI::Xaml::Media::TranslateTransform(); host->RenderTransform = tt; }
                    using namespace Windows::UI::Xaml::Media::Animation;
                    Windows::Foundation::TimeSpan d;
                    d.Duration = 2500000;
                    auto up = ref new DoubleAnimation();
                    up->To = -80.0;
                    up->Duration = Windows::UI::Xaml::Duration(d);
                    auto ease = ref new CubicEase();
                    ease->EasingMode = EasingMode::EaseIn;
                    up->EasingFunction = ease;
                    auto fade = ref new DoubleAnimation();
                    fade->To = 0.0;
                    fade->Duration = Windows::UI::Xaml::Duration(d);
                    auto sb = ref new Storyboard();
                    Storyboard::SetTarget(up, tt);
                    Storyboard::SetTargetProperty(up, "Y");
                    Storyboard::SetTarget(fade, host);
                    Storyboard::SetTargetProperty(fade, "Opacity");
                    up->FillBehavior = FillBehavior::Stop;
                    fade->FillBehavior = FillBehavior::Stop;
                    sb->Children->Append(up);
                    sb->Children->Append(fade);
                    sb->Completed += ref new Windows::Foundation::EventHandler<Object^>(
                        [host, tt](Object^, Object^) {
                            host->Opacity = 0;
                            host->IsHitTestVisible = false;
                            tt->Y = -80;
                        });
                    sb->Begin();
                });
            H.timer->Start();
        }
        if (r.parent != H.host) {
            if (r.parent) remove_from_panel(r.parent, r.el);
            H.host->Children->Append(r.el);
            r.parent = H.host;
            r.parent_id = 0;
            /* it slides down into place */
            auto tt = ref new Windows::UI::Xaml::Media::TranslateTransform();
            tt->Y = 0;
            H.host->RenderTransform = tt;
            auto anim = ref new Windows::UI::Xaml::Media::Animation::DoubleAnimation();
            anim->From = -80.0;
            anim->To = 0.0;
            Windows::Foundation::TimeSpan d;
            d.Duration = 2500000;   /* 250 ms */
            anim->Duration = Windows::UI::Xaml::Duration(d);
            auto ease = ref new Windows::UI::Xaml::Media::Animation::CubicEase();
            ease->EasingMode = Windows::UI::Xaml::Media::Animation::EasingMode::EaseOut;
            anim->EasingFunction = ease;
            anim->FillBehavior = Windows::UI::Xaml::Media::Animation::FillBehavior::Stop;
            auto sb = ref new Windows::UI::Xaml::Media::Animation::Storyboard();
            Windows::UI::Xaml::Media::Animation::Storyboard::SetTarget(anim, tt);
            Windows::UI::Xaml::Media::Animation::Storyboard::SetTargetProperty(anim, "Y");
            sb->Children->Append(anim);
            sb->Begin();
        }
        auto bfe = dynamic_cast<FrameworkElement^>(r.el);
        if (bfe) {
            bfe->HorizontalAlignment = HorizontalAlignment::Stretch;
            bfe->VerticalAlignment = VerticalAlignment::Top;
            bfe->Height = std::numeric_limits<double>::quiet_NaN();
            bfe->Margin = Thickness(0, 8, 0, 0);
        }
        H.host->Visibility = view_tree_node_bool(node, RK_HIDDEN) ? Windows::UI::Xaml::Visibility::Collapsed
                                                                 : Windows::UI::Xaml::Visibility::Visible;
        return;
    }
    /* A panel (the voice panel) fills the screen with its own background and
       keeps a clear scrim that still catches taps so the screen under it is
       not touched; an ordinary sheet dims what is behind it.  (Leyline:
       overlays/l2.java, t2.java:357.) */
    if (H.panel) {
        H.scrim->Fill = brush_argb(0x00000000);
    } else {
        auto scrim = prop_brush(node, RK_SCRIM_COLOR);
        H.scrim->Fill = scrim ? scrim : brush_argb(0x99000000);
    }
    if (r.parent != H.host) {
        if (r.parent) remove_from_panel(r.parent, r.el);
        H.host->Children->Append(r.el);
        r.parent = H.host;
        r.parent_id = 0;
    }
    auto fe = dynamic_cast<FrameworkElement^>(r.el);
    if (fe) {
        fe->HorizontalAlignment = HorizontalAlignment::Stretch;
        double room = s_root_panel ? s_root_panel->ActualHeight : 0;
        if (H.panel) {
            /* the panel's content is a column that fills: it needs a definite
               height, not just a cap, or it collapses to nothing (which left
               the call screen blank).  maxH = screen, no 56 px gap. */
            fe->VerticalAlignment = VerticalAlignment::Stretch;
            if (room > 100) { fe->Height = room; fe->MaxHeight = room; }
        } else {
            fe->VerticalAlignment = VerticalAlignment::Bottom;
            fe->Height = std::numeric_limits<double>::quiet_NaN();   /* wrap */
            if (room > 100) fe->MaxHeight = room - 56;      /* the screen under it still shows at the top */
        }
    }
    H.host->Visibility = view_tree_node_bool(node, RK_HIDDEN) ? Windows::UI::Xaml::Visibility::Collapsed
                                                             : Windows::UI::Xaml::Visibility::Visible;
}

/* Is the node still in the tree under the root? */
static bool node_reachable(int32_t id, int32_t root_id)
{
    for (int guard = 0; id && guard < 300; guard++) {
        if (id == root_id) return true;
        id = view_tree_parent_of(id);
    }
    return false;
}

/* After a pass over the tree: the sheets that are still some node's child
   are on the layer, the others are gone from it.  A sheet whose parent the
   pass did not look at is as it was. */
static void sheets_settle(int32_t root_id)
{
    std::vector<int32_t> closed;
    for (auto it = s_sheets.begin(); it != s_sheets.end(); ++it) {
        SheetHost &H = it->second;
        unsigned int idx = 0;
        bool open = H.pass == s_pass;
        if (!open && !s_walk_all) {
            auto parent = s_nodes.find(H.parent_id);
            open = parent != s_nodes.end() && parent->second.visit != s_pass &&
                   view_tree_get(it->first) != NULL && node_reachable(it->first, root_id);
        }
        if (!open) {
            auto n = s_nodes.find(it->first);
            if (n != s_nodes.end() && n->second.parent == H.host) {
                remove_from_panel(H.host, n->second.el);
                n->second.parent = nullptr;
            }
            if (s_sheet_layer && s_sheet_layer->Children->IndexOf(H.host, &idx))
                s_sheet_layer->Children->RemoveAt(idx);
            fprintf(stderr, "[azimuth] sheet %d closed\n", (int)it->first);
            closed.push_back(it->first);
            continue;
        }
        if (!s_sheet_layer) s_sheet_layer = ref new Grid();
        if (!s_sheet_layer->Children->IndexOf(H.host, &idx))
            s_sheet_layer->Children->Append(H.host);
    }
    /* banners stay over the sheets, even ones opened after them */
    if (s_sheet_layer) {
        for (auto it = s_sheets.begin(); it != s_sheets.end(); ++it) {
            unsigned int idx = 0, n = s_sheet_layer->Children->Size;
            if (!it->second.banner || !s_sheet_layer->Children->IndexOf(it->second.host, &idx)) continue;
            if (idx + 1 < n) {
                s_sheet_layer->Children->RemoveAt(idx);
                s_sheet_layer->Children->Append(it->second.host);
            }
        }
    }
    for (size_t i = 0; i < closed.size(); i++) s_sheets.erase(closed[i]);
    for (auto it = s_sheets.begin(); it != s_sheets.end(); ++it)
        if (it->second.panel) { sheet_snap_request(); break; }
    /* the layer sits over the tree, under the press feedback */
    if (s_sheet_layer && s_root_panel) {
        unsigned int idx = 0;
        if (!s_root_panel->Children->IndexOf(s_sheet_layer, &idx)) {
            if (s_root_panel->Children->Size >= 1) s_root_panel->Children->InsertAt(1, s_sheet_layer);
            else s_root_panel->Children->Append(s_sheet_layer);
        }
    }
}

/* ---- A pass does not hold the UI thread for long ----
 * Opening a chat or scrolling into new rows means hundreds of elements,
 * and making them all in one pass kept the UI thread, and so every touch
 * and every frame, waiting for a third of a second or more.  Nearly all
 * of them are list rows.  So a pass makes only as many new rows as fit in
 * SLICE_MS, nearest the rows that are there first, and the rest in the
 * passes that follow, each queued behind whatever else the UI thread has
 * to do.  The rows not made yet are stood in for by the list's spacers,
 * exactly as the rows outside the guest's window are. */
#define SLICE_MS 7.0     /* of a 16.7 ms frame: XAML lays out and draws what was made in the rest */
static double s_pass_began;             /* perf_now_ms() when the pass began */
static double s_row_ms = 8.0;           /* what making one list row has cost lately */
static int s_rows_made = 0;             /* rows made since the last list finished */
static std::set<int32_t> s_more;        /* lists with rows still to make */
static bool s_more_queued = false;

/* Which of the list's rows [*lo, *hi) this pass has: the ones that are
   made already, and as many more next to them as there is time for. */
static void list_slice(const ViewNode *node, int32_t *lo, int32_t *hi)
{
    int32_t n = node->nchildren, a = -1, b = -1;
    auto lit = s_lists.find(node->id);
    if (lit == s_lists.end() || n <= 0) { *lo = 0; *hi = n; return; }
    ListState &L = lit->second;
    for (int32_t i = 0; i < n; i++) {
        auto it = s_nodes.find(node->children[i]);
        if (it == s_nodes.end()) continue;
        const ViewNode *c = view_tree_get(node->children[i]);
        if (!c || c->gen != it->second.gen) continue;
        if (a < 0) a = i;
        b = i + 1;
    }
    if (a < 0) a = b = L.stick_end ? n : 0;     /* a chat begins at its end */
    double left = SLICE_MS - (perf_now_ms() - s_pass_began);
    int32_t room = s_row_ms > 0.1 ? (int32_t)(left / s_row_ms) : 8;
    if (room < 1) room = 1;                     /* every pass gets somewhere */
    /* downwards first, unless the list keeps to its end */
    while (room > 0 && (a > 0 || b < n)) {
        if (b < n && (!L.stick_end || a == 0)) b++;
        else a--;
        room--;
    }
    *lo = a;
    *hi = b;
    L.skip = a;
    if (a > 0 || b < n) s_more.insert(node->id);
    else s_more.erase(node->id);
}

static std::vector<int32_t> s_goto;     /* lists with a ScrollTo to carry out after this pass */

static UIElement^ sync_node(int32_t id, bool *changed, int depth)
{
    *changed = false;
    if (depth > 256) return nullptr;
    const ViewNode *node = view_tree_get(id);
    if (!node) return nullptr;
    auto it = s_nodes.find(id);
    /* nothing in it or under it changed: it is as the last pass left it */
    if (!s_walk_all && it != s_nodes.end() && it->second.visit != s_pass &&
        it->second.gen == node->gen)
        return it->second.el;
    s_sync_path[depth] = id;
    viewkind_t vk = viewkind_from_string(node->kind);

    if (it != s_nodes.end()) {
        Realized &old = it->second;
        bool stale = old.gen != node->gen || old.vk != vk;
        /* a TextBox cannot turn into a PasswordBox */
        if (!stale && vk == PVK_INPUT && old.props_rev != node->props_rev &&
            old.secure != (view_tree_node_bool(node, PROP_SECURE) != 0))
            stale = true;
        /* a flat view that needs a Border by now */
        if (!stale && old.flat && (old.remake || (old.props_rev != node->props_rev && wants_border(node))))
            stale = true;
        /* nor a TextBlock into a text in a box */
        if (!stale && is_text_kind(vk) && old.props_rev != node->props_rev &&
            (old.label != nullptr) != text_boxed(node))
            stale = true;
        if (stale) {
            discard_node(id);
            it = s_nodes.end();
        }
    }

    bool fresh = false;
    s_stat_visited++;
    if (it == s_nodes.end()) {
        Realized made;
        PERF_T0();
        create_element(node, vk, made);
        PERF_ADD(s_t_create);
        if (!made.el) return nullptr;
        made.gen = node->gen;
        made.props_rev = 0;
        made.children_rev = 0;
        made.motion_rev = 0;
        made.visit = s_pass;
        made.msize_w = made.msize_h = 0;
        it = s_nodes.insert(std::make_pair(id, made)).first;
        fresh = true;
    }
    Realized &r = it->second;       /* stays valid: std::map, and only
                                       other ids are inserted below */

    if (fresh || r.props_rev != node->props_rev) {
        PERF_T0();
        apply_props(node, r, fresh);
        PERF_ADD(s_t_props);
        r.props_rev = node->props_rev;
        *changed = true;
        r.motion_rev = 0;
        /* Discord's settings: the section around the Account row */
        if (depth >= 3 && prop_is(node, RK_TEST_ID, "settings.row.account")) {
            s_settings_account = id;
            s_settings_section = s_sync_path[depth - 2];
        }
    }
    if (r.motion_rev != view_tree_node_motion_rev(node)) {
        apply_motion(node, r);
        r.motion_rev = view_tree_node_motion_rev(node);
    }
    if (vk == PVK_LIST && node->scroll_to.serial) {
        auto lit = s_lists.find(id);
        if (lit != s_lists.end() && lit->second.goto_serial != node->scroll_to.serial) {
            lit->second.goto_serial = node->scroll_to.serial;
            lit->second.goto_due = true;
            lit->second.goto_tries = 0;
            lit->second.goto_at = GetTickCount64();
            s_goto.push_back(id);           /* carried out when the pass is over */
        }
    }

    if (r.is_box) {
        bool relay = *changed || r.children_rev != node->children_rev;
        std::vector<Kid> kids;
        int32_t from = 0, to = node->nchildren, made_before = s_stat_created;
        double rows_began = 0;
        if (r.vk == PVK_LIST) {
            list_slice(node, &from, &to);
            rows_began = perf_now_ms();
        }
        /* What is in a view the guest has hidden is not made until it
           shows: Discord keeps whole panes that way (a list of skeleton
           rows under every loaded screen, 72 nodes of the 264 the first
           screen has), and making them cost as much as the ones that
           show.  The pass that un-hides the view looks at it anyway, its
           props having changed, and makes them then.  Children it has
           already stay as they are. */
        bool hidden_here = view_tree_node_bool(node, RK_HIDDEN) != 0;
        for (int32_t i = from; i < to; i++) {
            bool child_changed = false;
            int32_t cid = node->children[i];
            if (cid == id) continue;
            bool was_there = s_nodes.find(cid) != s_nodes.end();
            if (hidden_here && !was_there) continue;
            UIElement^ cel = sync_node(cid, &child_changed, depth + 1);
            if (r.vk == PVK_LIST && !was_there && cel) s_rows_made++;
            if (!cel) continue;
            bool dup = false;
            for (size_t k = 0; k < kids.size(); k++)
                if (kids[k].id == cid) { dup = true; break; }
            if (dup) continue;
            Kid kid;
            kid.id = cid;
            kid.node = view_tree_get(cid);
            kid.el = cel;
            kid.vk = s_nodes[cid].vk;
            if (!kid.node) continue;
            if (kid.vk == PVK_SHEET || kid.vk == PVK_BANNER || kid.vk == PVK_POPOVER) {   /* shown over everything, not here */
                sheet_place(cid, id, kid.node, s_nodes[cid]);
                continue;
            }
            portal_slot_seen(cid, kid.node);
            if (portal_elsewhere(cid, kid.node)) continue;     /* shown in its slot */
            if (cid == s_settings_section) phx_row_kid(kids);     /* Phoenicia's row goes first */
            kids.push_back(kid);
            if (child_changed) relay = true;
        }
        portal_into_slot(id, kids, depth);
        if (s_portal_dirty.erase(id)) relay = true;
        /* a child that sits somewhere else by now has to be fetched back */
        if (!relay) {
            if (r.placed.size() != kids.size()) relay = true;
            for (size_t k = 0; !relay && k < kids.size(); k++)
                if (s_nodes[kids[k].id].parent != r.container) relay = true;
        }
        if (relay) {
            PERF_T0();
            layout_children(node, r, kids);
            PERF_ADD(s_t_layout);
        }
        r.children_rev = node->children_rev;
        /* what a row costs, from the rows this list just had made (a list
           inside a row counts with it) */
        if (r.vk == PVK_LIST && s_rows_made > 0 && s_stat_created > made_before) {
            double each = (perf_now_ms() - rows_began) / s_rows_made;
            s_row_ms = s_row_ms * 0.7 + each * 0.3;
            if (s_row_ms < 0.5) s_row_ms = 0.5;
            if (s_row_ms > 40) s_row_ms = 40;
            s_rows_made = 0;
        }
    }
    return r.el;
}

static void reset_all(void)
{
    while (!s_videos.empty()) {
        auto n = s_nodes.find(s_videos.begin()->first);
        video_discard(s_videos.begin()->first, n != s_nodes.end() ? n->second.el : nullptr);
    }
    try { s_root_panel->Children->Clear(); } catch (...) { }
    s_grave.clear();
    s_sheets.clear();
    s_sheet_layer = nullptr;
    s_nodes.clear();
    s_by_element.clear();
    s_more.clear();
    s_lists.clear();
    s_hscrolls.clear();
    for (auto it = s_pans.begin(); it != s_pans.end(); ++it) pan_unlock(it->second);
    s_pans.clear();
    s_vis.clear();
    s_nav_shown.clear();
    s_appeared.clear();
    s_known_text.clear();
    s_forced_serial.clear();
    s_root_id = 0;
    s_walk_all = true;
    press_hide();
}

/* FOCUS op: give the keyboard to the node's control.  A control made in
   this very render is not in the live tree yet and refuses the focus, so
   try again shortly. */
static void focus_node(int32_t id, int tries_left)
{
    auto it = s_nodes.find(id);
    if (it == s_nodes.end()) return;
    Control^ ctl = it->second.input;
    if (!ctl) ctl = dynamic_cast<Control^>(it->second.el);
    if (!ctl) return;
    bool ok = false;
    try { ok = ctl->Focus(FocusState::Programmatic); } catch (...) { }
    {
        char lb[96];
        _snprintf(lb, sizeof(lb), "[azimuth] focus node=%d %s", (int)id,
                  ok ? "ok" : (tries_left > 0 ? "not yet" : "refused"));
        lb[sizeof(lb) - 1] = 0;
        host_log(lb);
    }
    if (ok || tries_left <= 0) return;
    auto timer = ref new DispatcherTimer();
    Windows::Foundation::TimeSpan ts;
    ts.Duration = 1500000;    /* 150 ms */
    timer->Interval = ts;
    timer->Tick += ref new Windows::Foundation::EventHandler<Object^>(
        [timer, id, tries_left](Object^, Object^) {
            timer->Stop();
            focus_node(id, tries_left - 1);
        });
    timer->Start();
}

/* Begin a pass: every node the tree says was touched, and every node on
   the way from it up to the root, is one the pass has to look at. */
static void pass_mark(int32_t cur, int32_t root_id)
{
    int guard = 0;
    for (; cur && guard < 300; guard++) {
        s_stat_steps++;
        auto it = s_nodes.find(cur);
        if (it != s_nodes.end()) {
            if (it->second.visit == s_pass) break;      /* and so is all above it */
            it->second.visit = s_pass;
        }
        if (cur == root_id) break;
        int32_t up = view_tree_parent_of(cur);
        /* The way up ends short of the root.  For a subtree that is not
           shown that is as it should be; but if the element is on a panel,
           the tree's links do not tell where it belongs, and everything
           is looked at. */
        if (!up && it != s_nodes.end() && it->second.parent != nullptr)
            s_walk_all = true;
        cur = up;
    }
    if (guard >= 300) s_walk_all = true;
}

static bool node_reachable(int32_t id, int32_t root_id);

static void pass_begin(int32_t root_id)
{
    if (!++s_pass) { s_pass = 1; s_walk_all = true; }
    if (root_id != s_root_id) s_walk_all = true;
    s_pass_began = perf_now_ms();
    s_rows_made = 0;
    int32_t ids[512], n;
    do {
        n = view_tree_take_touched(ids, 512);
        s_stat_touched += n;
        for (int32_t i = 0; i < n && !s_walk_all; i++)
            pass_mark(ids[i], root_id);
    } while (n == 512);
    /* flat views the motion engine wants corners or a border colour on */
    if (!s_remake.empty()) {
        std::vector<int32_t> ids;
        ids.swap(s_remake);
        for (size_t i = 0; i < ids.size() && !s_walk_all; i++)
            if (view_tree_get(ids[i])) pass_mark(ids[i], root_id);
    }
    /* the lists that still have rows to make; one that left the tree has not */
    for (auto it = s_more.begin(); it != s_more.end(); ) {
        if (!view_tree_get(*it) || s_nodes.find(*it) == s_nodes.end() || !node_reachable(*it, root_id)) {
            it = s_more.erase(it);
            continue;
        }
        if (!s_walk_all) pass_mark(*it, root_id);
        ++it;
    }
}

static void do_render_inner(void)
{
    PERF_T0();
    view_tree_lock();
    PERF_ADD(s_t_lock);
    try {
        int32_t root_id = view_tree_root();
        const ViewNode *root = root_id ? view_tree_get(root_id) : NULL;
        PERF_AGAIN();
        pass_begin(root_id);
        PERF_ADD(s_t_begin);
        if (root) {
            bool changed = false;
            PERF_AGAIN();
            UIElement^ root_el = sync_node(root_id, &changed, 0);
            PERF_ADD(s_t_sync);
            auto rit = s_nodes.find(root_id);
            if (root_el && rit != s_nodes.end()) {
                Realized &rr = rit->second;
                if (rr.parent != s_root_panel || s_root_id != root_id) {
                    if (s_root_id != root_id) {
                        auto old = s_nodes.find(s_root_id);
                        if (old != s_nodes.end() && old->second.parent == s_root_panel)
                            old->second.parent = nullptr;
                    }
                    if (rr.parent && rr.parent != s_root_panel)
                        remove_from_panel(rr.parent, rr.el);
                    s_root_panel->Children->Clear();
                    s_root_panel->Children->Append(root_el);
                    press_layer_attach();
                    rr.parent = s_root_panel;
                    rr.parent_id = 0;
                    s_root_id = root_id;
                    changed = true;
                }
                if (changed)
                    base_slot(root_id, root_el, root, rr.vk, Thickness(0));
            }
            sheets_settle(root_id);
            s_walk_all = false;
            if (!s_pslots.empty()) portal_report_slots();

            /* DELETE: forget the elements of nodes that are gone */
            PERF_AGAIN();
            std::vector<int32_t> gone;
            for (auto it = s_nodes.begin(); it != s_nodes.end(); ++it)
                if (it->first != PHX_ROW_ID && !view_tree_get(it->first)) gone.push_back(it->first);
            /* a whole screen goes at once: only the top of each part that
               went has to be taken out of its panel */
            std::vector<bool> under(gone.size(), false);
            if (gone.size() > 1) {
                std::set<int32_t> all(gone.begin(), gone.end());
                for (size_t i = 0; i < gone.size(); i++) {
                    auto it = s_nodes.find(gone[i]);
                    under[i] = it != s_nodes.end() && it->second.parent_id &&
                               all.count(it->second.parent_id) != 0;
                }
            }
            for (size_t i = 0; i < gone.size(); i++)
                discard_node(gone[i], under[i]);
            PERF_ADD(s_t_gone);
        }
    } catch (...) {
        view_tree_unlock();
        throw;
    }
    view_tree_unlock();
}

/* ---- Self-test (off unless AZIMUTH_SELFTEST is defined) ----
 * Drives the sign-in form without a finger: presses "Log In" on the welcome
 * screen, focuses the e-mail box, types into it one character at a time and
 * reports after every guest round trip whether the TextBox is still the
 * same object and still has the keyboard focus.  Then the same for the
 * password box.  Nothing is submitted; the fields are emptied at the end. */
#ifdef AZIMUTH_SELFTEST
static int s_st_step = 0;
static int s_st_wait = 0;
static int32_t s_st_input[2];
static Object^ s_st_obj[2];

static int32_t st_find_press_target(const char *label)
{
    int32_t found = 0;
    view_tree_lock();
    for (auto it = s_nodes.begin(); it != s_nodes.end() && !found; ++it) {
        const ViewNode *n = view_tree_get(it->first);
        if (!n || !node_pressable(n)) continue;
        for (int32_t i = 0; i < n->nchildren; i++) {
            const ViewNode *c = view_tree_get(n->children[i]);
            const char *t = c ? view_tree_node_str(c, PROP_TEXT) : NULL;
            if (t && strcmp(t, label) == 0) { found = n->id; break; }
        }
    }
    view_tree_unlock();
    return found;
}

static void st_log(const char *what, int idx)
{
    char lb[240];
    auto it = s_nodes.find(s_st_input[idx]);
    Object^ now = it != s_nodes.end() ? (Object^)it->second.input : nullptr;
    Object^ focused = FocusManager::GetFocusedElement();
    auto tb = dynamic_cast<TextBox^>(now);
    auto pb = dynamic_cast<PasswordBox^>(now);
    unsigned len = tb ? tb->Text->Length() : pb ? pb->Password->Length() : 0;
    _snprintf(lb, sizeof(lb),
              "[selftest] %s: node=%d same_control=%s has_focus=%s text_len=%u guest_events=%d",
              what, (int)s_st_input[idx],
              (now != nullptr && dynamic_cast<Control^>(now) == dynamic_cast<Control^>(s_st_obj[idx])) ? "YES" : "NO",
              (now != nullptr && dynamic_cast<Control^>(focused) != nullptr &&
               dynamic_cast<Control^>(focused) == dynamic_cast<Control^>(now)) ? "YES" : "NO",
              len, host_input_get_event_count(s_st_input[idx]));
    lb[sizeof(lb) - 1] = 0;
    host_log(lb);
}

static void st_tick(DispatcherTimer^ timer)
{
    char lb[160];
    if (s_st_step == 0) {
        int32_t target = st_find_press_target("Log In");
        if (!target) { if (++s_st_wait > 40) { host_log("[selftest] no Log In button"); timer->Stop(); } return; }
        _snprintf(lb, sizeof(lb), "[selftest] pressing Log In (node %d)", (int)target);
        host_log(lb);
        host_press(target);
        s_st_step = 1; s_st_wait = 0;
        return;
    }
    if (s_st_step == 1) {
        s_st_input[0] = s_st_input[1] = 0;
        for (auto it = s_nodes.begin(); it != s_nodes.end(); ++it) {
            if (it->second.vk != PVK_INPUT) continue;
            int k = it->second.secure ? 1 : 0;
            if (!s_st_input[k]) { s_st_input[k] = it->first; s_st_obj[k] = it->second.input; }
        }
        if (!s_st_input[0] || !s_st_input[1]) {
            if (++s_st_wait > 40) { host_log("[selftest] inputs never appeared"); timer->Stop(); }
            return;
        }
        if (++s_st_wait < 4) return;       /* let the screen settle */
        bool ok = safe_cast<Control^>(s_st_obj[0])->Focus(FocusState::Programmatic);
        _snprintf(lb, sizeof(lb), "[selftest] focus e-mail box (node %d): %s",
                  (int)s_st_input[0], ok ? "ok" : "refused");
        host_log(lb);
        s_st_step = 2;
        return;
    }
    if (s_st_step >= 2 && s_st_step < 8) {
        auto tb = safe_cast<TextBox^>(s_st_obj[0]);
        if (s_st_step > 2) st_log("e-mail after keystroke", 0);
        if (s_st_step < 7) {
            tb->Text = tb->Text + "a";
            tb->SelectionStart = tb->Text->Length();
        }
        s_st_step++;
        return;
    }
    if (s_st_step == 8) {
        bool ok = safe_cast<Control^>(s_st_obj[1])->Focus(FocusState::Programmatic);
        _snprintf(lb, sizeof(lb), "[selftest] focus password box (node %d): %s",
                  (int)s_st_input[1], ok ? "ok" : "refused");
        host_log(lb);
        s_st_step = 9;
        return;
    }
    if (s_st_step >= 9 && s_st_step < 15) {
        auto pb = safe_cast<PasswordBox^>(s_st_obj[1]);
        if (s_st_step > 9) st_log("password after keystroke", 1);
        if (s_st_step < 14) pb->Password = pb->Password + "b";
        s_st_step++;
        return;
    }
    st_log("e-mail at the end", 0);
    safe_cast<TextBox^>(s_st_obj[0])->Text = "";
    safe_cast<PasswordBox^>(s_st_obj[1])->Password = "";
    host_log("[selftest] done, fields emptied");
    timer->Stop();
}

static void st_start(void)
{
    static bool started = false;
    if (started) return;
    started = true;
    auto timer = ref new DispatcherTimer();
    Windows::Foundation::TimeSpan ts;
    ts.Duration = 7000000;    /* 0.7 s */
    timer->Interval = ts;
    timer->Tick += ref new Windows::Foundation::EventHandler<Object^>(
        [timer](Object^, Object^) {
            try { st_tick(timer); }
            catch (...) { host_log("[selftest] threw"); timer->Stop(); }
        });
    timer->Start();
}
#endif /* AZIMUTH_SELFTEST */

/* ---- Snapshots (diagnostic) ----
 * A screenshot (snap_N.bmp) and a view tree dump (tree_N.txt) in
 * LocalFolder, to see what is on screen.  Taken while a panel sheet (the
 * voice panel) is up; with AZIMUTH_SNAPSHOTS also every 20 s for the first
 * two minutes. */
/* #define AZIMUTH_SNAPSHOTS 1 */
static std::string local_path(const char *name)
{
    std::string p = to_utf8(Windows::Storage::ApplicationData::Current->LocalFolder->Path);
    p += "\\";
    p += name;
    return p;
}

static void put_le(uint8_t *p, uint32_t v, int n)
{
    for (int i = 0; i < n; i++) p[i] = (uint8_t)(v >> (8 * i));
}

static void write_bmp(const char *path, const uint8_t *px, int w, int h)
{
    uint8_t hdr[54];
    memset(hdr, 0, sizeof(hdr));
    hdr[0] = 'B'; hdr[1] = 'M';
    put_le(hdr + 2, 54 + (uint32_t)w * h * 4, 4);
    put_le(hdr + 10, 54, 4);
    put_le(hdr + 14, 40, 4);
    put_le(hdr + 18, (uint32_t)w, 4);
    put_le(hdr + 22, (uint32_t)(-h), 4);       /* top-down */
    put_le(hdr + 26, 1, 2);
    put_le(hdr + 28, 32, 2);
    FILE *f = fopen(path, "wb");
    if (!f) return;
    fwrite(hdr, 1, sizeof(hdr), f);
    fwrite(px, 1, (size_t)w * h * 4, f);
    fclose(f);
}

static void snapshot(int n)
{
    char name[64];
    _snprintf(name, sizeof(name), "tree_%02d.txt", n);
    name[sizeof(name) - 1] = 0;
    FILE *f = fopen(local_path(name).c_str(), "w");
    if (f) {
        view_tree_lock();
        fprintf(f, "renderer root=%d elements=%u\n", (int)s_root_id, (unsigned)s_nodes.size());
        view_tree_dump(f);
        /* what the nodes of each sheet came to on screen */
        for (auto sh = s_sheets.begin(); sh != s_sheets.end(); ++sh) {
            fprintf(f, "\nsheet %d: its layer is %.0fx%.0f\n", (int)sh->first,
                    sh->second.host->ActualWidth, sh->second.host->ActualHeight);
            for (auto it = s_nodes.begin(); it != s_nodes.end(); ++it) {
                if (!node_reachable(it->first, sh->first)) continue;
                auto fe = dynamic_cast<FrameworkElement^>(it->second.el);
                if (!fe) continue;
                fprintf(f, "  %d: %.0fx%.0f%s opacity %.2f\n", (int)it->first, fe->ActualWidth, fe->ActualHeight,
                        fe->Visibility == Windows::UI::Xaml::Visibility::Collapsed ? " collapsed" : "", fe->Opacity);
            }
        }
        /* where each node's element is on screen (from the root's top left),
           for what is laid out: "id x,y wxh" */
        fprintf(f, "\n--- Geometry ---\n");
        for (auto it = s_nodes.begin(); it != s_nodes.end(); ++it) {
            auto fe = dynamic_cast<FrameworkElement^>(it->second.el);
            if (!fe || (fe->ActualWidth <= 0 && fe->ActualHeight <= 0)) continue;
            Windows::Foundation::Point p(0, 0);
            try {
                p = fe->TransformToVisual(s_root_panel)->TransformPoint(Windows::Foundation::Point(0, 0));
            } catch (...) { continue; }
            fprintf(f, "%d %.0f,%.0f %.0fx%.0f%s\n", (int)it->first, p.X, p.Y, fe->ActualWidth, fe->ActualHeight,
                    fe->Visibility == Windows::UI::Xaml::Visibility::Collapsed ? " collapsed" : "");
        }
        view_tree_unlock();
        fclose(f);
    }

    auto content = dynamic_cast<UIElement^>(Window::Current->Content);
    if (!content) return;
    auto rtb = ref new Imaging::RenderTargetBitmap();
    concurrency::create_task(rtb->RenderAsync(content, 384, 640)).then([rtb]() {
        return rtb->GetPixelsAsync();
    }).then([rtb, n](concurrency::task<Windows::Storage::Streams::IBuffer^> t) {
        try {
            auto buf = t.get();
            auto reader = Windows::Storage::Streams::DataReader::FromBuffer(buf);
            std::vector<uint8_t> px(buf->Length);
            if (px.empty()) return;
            reader->ReadBytes(ArrayReference<uint8_t>(px.data(), (unsigned)px.size()));
            char bname[64];
            _snprintf(bname, sizeof(bname), "snap_%02d.bmp", n);
            bname[sizeof(bname) - 1] = 0;
            write_bmp(local_path(bname).c_str(), px.data(), rtb->PixelWidth, rtb->PixelHeight);
            char lb[96];
            _snprintf(lb, sizeof(lb), "[azimuth] snapshot %d: %dx%d", n, rtb->PixelWidth, rtb->PixelHeight);
            lb[sizeof(lb) - 1] = 0;
            host_log(lb);
        } catch (...) {
            host_log("[azimuth] snapshot failed");
        }
    });
}

/* The camera button: the screen as it is and the tree behind it are
   written out (snap_NN.bmp, tree_NN.txt; 70 to 89, then round again), to
   show what a screen that looks wrong is made of. */
extern "C" void azimuth_snapshot_now(void)
{
    static int n = 0;
    static ULONGLONG last = 0;
    ULONGLONG now = GetTickCount64();
    if (last && now - last < 1500) return;      /* the half press and the press of one push */
    last = now;
    int at = 70 + (n++ % 20);
    char lb[80];
    _snprintf(lb, sizeof(lb), "[azimuth] the camera button: snapshot %d", at);
    host_log(lb);
    try { snapshot(at); } catch (...) { host_log("[azimuth] snapshot threw"); }
    /* said a moment later, so that the notice is not in the picture */
    auto timer = ref new DispatcherTimer();
    Windows::Foundation::TimeSpan ts;
    ts.Duration = 9000000;
    timer->Interval = ts;
    timer->Tick += ref new Windows::Foundation::EventHandler<Object^>([timer, at](Object^, Object^) {
        timer->Stop();
        char msg[64];
        _snprintf(msg, sizeof(msg), "Snapshot %d saved", at);
        try { phx_notice(msg); } catch (...) { }
    });
    timer->Start();
}

/* A panel sheet is up: picture it shortly, and again as it changes (at most
   ten a launch, four seconds apart). */
static void sheet_snap_request(void)
{
    static int taken = 0;
    static bool pending = false;
    static ULONGLONG last = 0;
    ULONGLONG now = GetTickCount64();
    if (pending || taken >= 10 || (last && now - last < 4000)) return;
    pending = true;
    auto timer = ref new DispatcherTimer();
    Windows::Foundation::TimeSpan ts;
    ts.Duration = 12000000;     /* 1.2 s: after the pass has been laid out and drawn */
    timer->Interval = ts;
    timer->Tick += ref new Windows::Foundation::EventHandler<Object^>(
        [timer](Object^, Object^) {
            timer->Stop();
            pending = false;
            last = GetTickCount64();
            try { snapshot(50 + ++taken); } catch (...) { host_log("[azimuth] snapshot threw"); }
        });
    timer->Start();
}

#ifdef AZIMUTH_SNAPSHOTS
static void snapshots_start(void)
{
    static bool started = false;
    if (started) return;
    started = true;
    host_log("[azimuth] snapshots on");
    auto timer = ref new DispatcherTimer();
    Windows::Foundation::TimeSpan ts;
    ts.Duration = 200000000;    /* 20 s */
    timer->Interval = ts;
    auto count = std::make_shared<int>(0);
    timer->Tick += ref new Windows::Foundation::EventHandler<Object^>(
        [timer, count](Object^, Object^) {
            int n = ++*count;
            if (n >= 6) timer->Stop();
            try { snapshot(n); } catch (...) { host_log("[azimuth] snapshot threw"); }
        });
    timer->Start();
}
#endif /* AZIMUTH_SNAPSHOTS */

/* The on-screen keyboard.  Left alone, the phone slides the whole page up
   to keep the focused box in sight, and does not always slide it back when
   the keyboard goes (the back key hides it but leaves the box focused).
   Instead the page is made shorter by the keyboard's height while it is
   up, as an Android window resizes: the composer sits on the keyboard and
   the list above it gets shorter. */
static void keyboard_room(double height)
{
    if (!s_root_panel) return;
    if (height < 0) height = 0;
    Thickness m = s_root_panel->Margin;
    if (m.Bottom == height) return;
    m.Bottom = height;
    s_root_panel->Margin = m;
    ui_busy();
    char lb[80];
    _snprintf(lb, sizeof(lb), "[azimuth] keyboard takes %.0f", height);
    lb[sizeof(lb) - 1] = 0;
    host_log(lb);
}

static void keyboard_watch(void)
{
    static bool watching = false;
    if (watching) return;
    watching = true;
    try {
        using namespace Windows::UI::ViewManagement;
        auto pane = InputPane::GetForCurrentView();
        pane->Showing += ref new Windows::Foundation::TypedEventHandler<InputPane^, InputPaneVisibilityEventArgs^>(
            [](InputPane^, InputPaneVisibilityEventArgs^ a) {
                a->EnsuredFocusedElementInView = true;      /* no slide */
                keyboard_room(a->OccludedRect.Height);
            });
        pane->Hiding += ref new Windows::Foundation::TypedEventHandler<InputPane^, InputPaneVisibilityEventArgs^>(
            [](InputPane^, InputPaneVisibilityEventArgs^ a) {
                a->EnsuredFocusedElementInView = true;
                keyboard_room(0);
            });
    } catch (...) {
        host_log("[azimuth] no input pane to watch");
    }
}

/* How much memory the app holds, against what the phone allows it: a line
   every half minute, and at once when it is within a tenth of the limit.
   An app over its limit is closed by the system without a word, which in
   the log looks like a launch that follows no suspend and no crash. */
static void memory_watch(void)
{
    static bool watching = false;
    if (watching) return;
    watching = true;
    auto timer = ref new DispatcherTimer();
    Windows::Foundation::TimeSpan ts;
    ts.Duration = 50000000;     /* 5 s */
    timer->Interval = ts;
    timer->Tick += ref new Windows::Foundation::EventHandler<Object^>([](Object^, Object^) {
        static int ticks = 0;
        try {
            unsigned long long used = Windows::System::MemoryManager::AppMemoryUsage;
            unsigned long long limit = Windows::System::MemoryManager::AppMemoryUsageLimit;
            bool near_limit = limit > 0 && used > limit - limit / 10;
            /* past four fifths: the caches go (and again each time it is
               still there half a minute later) */
            static int let_go_at = -100;
            bool tight = limit > 0 && used > limit - limit / 5;
            if (tight && ticks - let_go_at >= 6) {
                let_go_at = ticks;
                char lb[160];
                _snprintf(lb, sizeof(lb), "[mem] app %u MB of %u MB allowed: %u pictures, %u drawables and %u thumbnails let go",
                          (unsigned)(used >> 20), (unsigned)(limit >> 20), (unsigned)s_web_pics.size(),
                          (unsigned)s_res_cache.size(), (unsigned)s_thumbs.size());
                lb[sizeof(lb) - 1] = 0;
                host_log(lb);
                caches_let_go();
                s_grave.clear();
            }
            if (ticks++ % 6 != 0 && !near_limit) return;
            char lb[160];
            _snprintf(lb, sizeof(lb), "[mem] app %u MB of %u MB allowed, %u elements%s",
                      (unsigned)(used >> 20), (unsigned)(limit >> 20), (unsigned)s_nodes.size(),
                      near_limit ? " (NEAR THE LIMIT)" : "");
            lb[sizeof(lb) - 1] = 0;
            host_log(lb);
        } catch (...) {
        }
    });
    timer->Start();
}

/* ---- Public API ---- */

extern "C" void host_display_frame(void);   /* host_main.c */

/* ---- Frames from the screen, while they are wanted ----
 * While the engine animates, it steps once per frame XAML composes
 * (host_main.c), and rows still to be made are made a slice per frame.
 * Listening for every frame keeps XAML composing 60 a second even when
 * nothing on the screen moves, so the handler is there only while one of
 * the two needs it. */
static volatile LONG s_engine_animating;
static bool s_pace_on;
static Windows::Foundation::EventRegistrationToken s_pace_token;

static void pace_update(void)
{
    bool want = s_engine_animating != 0 || s_more_queued || !s_grave.empty() || s_pic_hold > 0;
    if (want == s_pace_on) return;
    s_pace_on = want;
    if (want) {
        s_pace_token = Windows::UI::Xaml::Media::CompositionTarget::Rendering +=
            ref new Windows::Foundation::EventHandler<Object^>([](Object^, Object^) {
                UiPhase ph("pace");
                host_display_frame();
                if (s_pic_hold > 0 && --s_pic_hold == 0) pic_pump();
                if (s_more_queued) {
                    s_more_queued = false;
                    do_render();
                } else if (!s_grave.empty()) {
                    grave_drain();          /* in a frame that makes nothing */
                }
                pace_update();
            });
    } else {
        Windows::UI::Xaml::Media::CompositionTarget::Rendering -= s_pace_token;
    }
}

/* Host thread: the engine started or stopped animating. */
extern "C" void azimuth_engine_animating(int on)
{
    if (InterlockedExchange(&s_engine_animating, on ? 1 : 0) == (on ? 1 : 0)) return;
    if (!s_root_panel) return;
    s_root_panel->Dispatcher->RunAsync(Windows::UI::Core::CoreDispatcherPriority::High,
        ref new Windows::UI::Core::DispatchedHandler([]() { pace_update(); }));
}

extern "C" void azimuth_init(void *root_panel)
{
    s_root_panel = reinterpret_cast<Panel^>(root_panel);
    pace_update();
    keyboard_watch();
    root_listen();
    memory_watch();
    s_nodes.clear();
    s_by_element.clear();
    s_more.clear();
    s_known_text.clear();
    s_forced_serial.clear();
    s_root_id = 0;
    s_walk_all = true;
    s_press_layer = nullptr;
    s_press_rect = nullptr;
    s_sheets.clear();
    s_sheet_layer = nullptr;
}

/* Diagnostic: sizes and positions of the realized elements after layout. */
static void log_layout(void)
{
    char lb[300];
    int total = 0, sized = 0, shown = 0;
    view_tree_lock();
    try {
        _snprintf(lb, sizeof(lb), "[azimuth] layout: root panel %.0fx%.0f, window %.0fx%.0f",
                  s_root_panel->ActualWidth, s_root_panel->ActualHeight,
                  Window::Current->Bounds.Width, Window::Current->Bounds.Height);
        lb[sizeof(lb) - 1] = 0;
        host_log(lb);
        for (auto it = s_nodes.begin(); it != s_nodes.end(); ++it) {
            auto fe = dynamic_cast<FrameworkElement^>(it->second.el);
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
                _snprintf(lb, sizeof(lb), "[azimuth]   #%d %s at (%.0f,%.0f) size %.0fx%.0f%s%s%.40s",
                          (int)node->id, node->kind, x, y, fe->ActualWidth, fe->ActualHeight,
                          fe->Visibility == Windows::UI::Xaml::Visibility::Visible ? "" : " COLLAPSED",
                          text ? " text=" : "", text ? text : "");
                lb[sizeof(lb) - 1] = 0;
                host_log(lb);
                shown++;
            }
        }
        _snprintf(lb, sizeof(lb), "[azimuth] layout: %d of %d elements have a non-zero size", sized, total);
        lb[sizeof(lb) - 1] = 0;
        host_log(lb);
    } catch (...) {
        host_log("[azimuth] layout report failed");
    }
    view_tree_unlock();
}

static void log_render_failure(int n, const char *what, unsigned hr)
{
    char lb[300];
    _snprintf(lb, sizeof(lb), "[azimuth] render #%d FAILED: %s hr=%08x", n, what, hr);
    lb[sizeof(lb) - 1] = 0;
    host_log(lb);
}

/* One guarded pass.  Returns false if it threw. */
/* ---- Where the UI thread's time goes (diagnostic) ----
 * Every five seconds in which something happened, one line: the frames the
 * UI thread got through and how many came late, the time spent in render
 * passes and in motion passes. */
static double perf_now_ms(void)
{
    static LARGE_INTEGER freq;
    LARGE_INTEGER t;
    if (!freq.QuadPart) QueryPerformanceFrequency(&freq);
    QueryPerformanceCounter(&t);
    return (double)t.QuadPart * 1000.0 / (double)freq.QuadPart;
}

/* The calling thread's CPU time in ms, to the microsecond: the system's
   cycle count for the thread (not declared for phone apps), scaled by a
   count taken over a few milliseconds of spinning.  The clock time where
   the phone has no such count. */
extern "C" { WINBASEAPI HMODULE WINAPI GetModuleHandleW(LPCWSTR lpModuleName); }
typedef BOOL (WINAPI *pfn_cycles)(HANDLE, PULONG64);
static pfn_cycles s_thread_cycles, s_process_cycles;
static double s_cycles_per_ms;      /* 0: the phone has no cycle counts */

/* Another thread's CPU time, or (thread NULL) the whole app's, by the same
   count; -1 where there is none.  The times the system keeps a clock tick
   at a time (GetThreadTimes) charge a thread that wakes on the tick a
   whole 15.6 ms for a few microseconds of work: an app at rest whose UI
   thread woke four times a second showed 300 ms of CPU in every 5 s. */
static double cycles_ms(HANDLE thread)
{
    ULONG64 c = 0;
    if (!(s_cycles_per_ms > 0)) return -1;
    if (thread) { if (!s_thread_cycles(thread, &c)) return -1; }
    else if (!s_process_cycles || !s_process_cycles(GetCurrentProcess(), &c)) return -1;
    return (double)c / s_cycles_per_ms;
}

static double perf_cpu_ms(void)
{
    static pfn_cycles query;
    static double per_ms;
    static int state;           /* 0 not tried, 1 cycles, 2 clock */
    if (state == 0) {
        state = 2;
        HMODULE kb = GetModuleHandleW(L"kernelbase.dll");
        query = kb ? (pfn_cycles)GetProcAddress(kb, "QueryThreadCycleTime") : nullptr;
        s_process_cycles = kb ? (pfn_cycles)GetProcAddress(kb, "QueryProcessCycleTime") : nullptr;
        ULONG64 c0 = 0, c1 = 0;
        if (query && query(GetCurrentThread(), &c0)) {
            for (int tries = 0; tries < 3; tries++) {
                double t0 = perf_now_ms(), t1;
                volatile unsigned spin = 0;
                query(GetCurrentThread(), &c0);
                do { for (int i = 0; i < 2000; i++) spin++; t1 = perf_now_ms(); } while (t1 - t0 < 2.0);
                query(GetCurrentThread(), &c1);
                double rate = (double)(c1 - c0) / (t1 - t0);
                if (rate > per_ms) per_ms = rate;      /* a spin that was interrupted counts too few */
            }
            if (per_ms > 1000) {
                state = 1;
                s_thread_cycles = query;
                s_cycles_per_ms = per_ms;
            }
        }
        char lb[120];
        _snprintf(lb, sizeof(lb), state == 1 ? "[perf] CPU times are the thread's cycle count, %.0f cycles a ms"
                                             : "[perf] no cycle count for threads: CPU times are clock times", per_ms);
        lb[sizeof(lb) - 1] = 0;
        host_log(lb);
    }
    if (state != 1) return perf_now_ms();
    ULONG64 c = 0;
    query(GetCurrentThread(), &c);
    return (double)c / per_ms;
}

extern "C" { extern volatile long g_az_overrides, g_az_measures, g_az_arranges, g_az_texts; }
extern "C" { extern double (*g_az_clock)(void); extern double g_az_text_ms; }

struct Perf {
    int layouts, layout_overrides, layout_measures;
    double layout_ms, layout_max;
    int renders, motions, frames, late50, late100, late250;
    double render_ms, render_max, motion_ms, motion_max, frame_max, last_frame, active_ms;
    int created, updated, relaid;
};
static Perf s_perf;
static double s_render_acc;     /* render time, for the layout timing to leave out */
static double s_render_cpu, s_render_cpu0;      /* and its CPU time */

static void perf_render(double ms)
{
    s_perf.renders++;
    s_perf.render_ms += ms;
    s_render_acc += ms;
    if (ms > s_perf.render_max) s_perf.render_max = ms;
    s_perf.created += s_stat_created;
    s_perf.updated += s_stat_updated;
    s_perf.relaid += s_stat_relaid;
}

static void perf_motion(double ms)
{
    s_perf.motions++;
    s_perf.motion_ms += ms;
    if (ms > s_perf.motion_max) s_perf.motion_max = ms;
}

#ifdef AZIMUTH_PERF
/* ---- Stall watch ----
 * A thread of its own notices the UI thread going 100 ms without a frame,
 * and while it lasts samples where that thread is (its pc, by module, and
 * which handler of ours it is in), and how much CPU it and the whole app
 * got.  A stall with little UI CPU was waiting or crowded out; one in
 * Windows.UI.Xaml with no handler of ours is XAML's own work. */
extern "C" int elf_describe_addr(uintptr_t addr, char *buf, size_t bufsz);
static volatile double s_ui_beat;
static HANDLE s_ui_thread;
static uintptr_t s_app_lo, s_app_hi, s_xaml_lo, s_xaml_hi;     /* known once seen */

static uintptr_t image_size(uintptr_t base)
{
    const IMAGE_DOS_HEADER *dos = (const IMAGE_DOS_HEADER *)base;
    if (dos->e_magic != IMAGE_DOS_SIGNATURE) return 0;
    const IMAGE_NT_HEADERS32 *nt = (const IMAGE_NT_HEADERS32 *)(base + dos->e_lfanew);
    return nt->Signature == IMAGE_NT_SIGNATURE ? nt->OptionalHeader.SizeOfImage : 0;
}

static void module_of_slow(uintptr_t pc, char *out, size_t n, uintptr_t *base_out);

/* Which module pc is in.  The modules it has named are remembered: asking
   the system each time made the watch thread one of the busier threads of
   the stalls it watches. */
static void module_of(uintptr_t pc, char *out, size_t n, uintptr_t *base_out)
{
    struct Known { uintptr_t lo, hi; char name[48]; };
    static Known known[24];
    static int nknown;
    for (int i = 0; i < nknown; i++)
        if (pc >= known[i].lo && pc < known[i].hi) {
            _snprintf(out, n, "%s", known[i].name);
            out[n - 1] = 0;
            *base_out = known[i].lo;
            return;
        }
    module_of_slow(pc, out, n, base_out);
    /* only what has a name is a loaded image, with a header to read the
       size from: memory of any other kind may not even be readable there */
    if (!*base_out || nknown >= 24 || !strcmp(out, "?") || !strcmp(out, "anon") || !strncmp(out, "img@", 4)) return;
    uintptr_t size = image_size(*base_out);
    if (size) {
        known[nknown].lo = *base_out;
        known[nknown].hi = *base_out + size;
        _snprintf(known[nknown].name, sizeof(known[nknown].name), "%s", out);
        known[nknown].name[sizeof(known[nknown].name) - 1] = 0;
        nknown++;
    }
}

static void module_of_slow(uintptr_t pc, char *out, size_t n, uintptr_t *base_out)
{
    MEMORY_BASIC_INFORMATION mbi;
    *base_out = 0;
    if (elf_describe_addr(pc, out, n)) {            /* the guest's */
        char *plus = strchr(out, '+');
        if (plus) *plus = 0;
        return;
    }
    _snprintf(out, n, "?");
    out[n - 1] = 0;
    if (!VirtualQuery((void *)pc, &mbi, sizeof(mbi)) || mbi.State != MEM_COMMIT) return;
    uintptr_t base = (uintptr_t)mbi.AllocationBase;
    *base_out = base;
    {
        MEMORY_BASIC_INFORMATION self;
        if (VirtualQuery((void *)&module_of, &self, sizeof(self)) && (uintptr_t)self.AllocationBase == base) {
            if (!s_app_lo) { s_app_lo = base; s_app_hi = base + image_size(base); }
            _snprintf(out, n, "app");
            return;
        }
    }
    if (mbi.Type != MEM_IMAGE) { _snprintf(out, n, "anon"); return; }
    const IMAGE_DOS_HEADER *dos = (const IMAGE_DOS_HEADER *)base;
    if (dos->e_magic != IMAGE_DOS_SIGNATURE) return;
    const IMAGE_NT_HEADERS32 *nt = (const IMAGE_NT_HEADERS32 *)(base + dos->e_lfanew);
    if (nt->Signature != IMAGE_NT_SIGNATURE) return;
    const IMAGE_DATA_DIRECTORY &ed = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_EXPORT];
    if (!ed.VirtualAddress) { _snprintf(out, n, "img@%08x", (unsigned)base); return; }
    const IMAGE_EXPORT_DIRECTORY *ex = (const IMAGE_EXPORT_DIRECTORY *)(base + ed.VirtualAddress);
    _snprintf(out, n, "%s", (const char *)(base + ex->Name));
    out[n - 1] = 0;
    if (!s_xaml_lo && !_stricmp(out, "windows.ui.xaml.dll")) { s_xaml_lo = base; s_xaml_hi = base + image_size(base); }
}

static double ui_cpu_ms(void)
{
    FILETIME a, b, k, u;
    return GetThreadTimes(s_ui_thread, &a, &b, &k, &u) ? ft_ms(k) + ft_ms(u) : 0;
}

struct Tally { char name[80]; int n; };
static void tally(Tally *t, int max, int *used, const char *name)
{
    for (int i = 0; i < *used; i++)
        if (!strcmp(t[i].name, name)) { t[i].n++; return; }
    if (*used >= max) return;
    _snprintf(t[*used].name, sizeof(t[*used].name), "%s", name);
    t[*used].name[sizeof(t[*used].name) - 1] = 0;
    t[*used].n = 1;
    (*used)++;
}

static void tally_text(char *out, size_t n, Tally *t, int used, int top)
{
    size_t len = strlen(out);
    for (int k = 0; k < top; k++) {
        int best = -1;
        for (int i = 0; i < used; i++)
            if (t[i].n > 0 && (best < 0 || t[i].n > t[best].n)) best = i;
        if (best < 0) break;
        _snprintf(out + len, n - len, " %s %d", t[best].name, t[best].n);
        out[n - 1] = 0;
        len = strlen(out);
        t[best].n = -t[best].n;
    }
    for (int i = 0; i < used; i++) if (t[i].n < 0) t[i].n = -t[i].n;
}

/* Which of the app's threads had the CPU: every thread's time, from the
   system's own table (not declared for phone apps; in ntdll all the same). */
typedef LONG (NTAPI *pfn_NtQuerySystemInformation)(ULONG, PVOID, ULONG, PULONG);
typedef LONG (NTAPI *pfn_NtQueryInformationThread)(HANDLE, ULONG, PVOID, ULONG, PULONG);
typedef HANDLE (WINAPI *pfn_OpenThread)(DWORD, BOOL, DWORD);

/* The app's threads, and (procs) the CPU time of every other process. */
static int threads_cpu(ThreadCpu *out, ProcCpu *procs, int *nprocs)
{
    static pfn_NtQuerySystemInformation query;
    static uint8_t *buf;
    static ULONG room = 512 * 1024;
    static bool tried, told;
    if (!tried) {
        tried = true;
        HMODULE nt = GetModuleHandleW(L"ntdll.dll");
        query = nt ? (pfn_NtQuerySystemInformation)GetProcAddress(nt, "NtQuerySystemInformation") : nullptr;
        buf = (uint8_t *)malloc(room);
    }
    if (!query || !buf) return 0;
    ULONG got = 0;
    LONG st = query(5 /* SystemProcessInformation */, buf, room, &got);
    if (st < 0) {
        if (!told) {
            char lb[120];
            told = true;
            _snprintf(lb, sizeof(lb), "[ui-stall] no thread table: status %08x, %u bytes wanted", (unsigned)st, (unsigned)got);
            lb[sizeof(lb) - 1] = 0;
            host_log(lb);
        }
        return 0;
    }
    DWORD pid = GetCurrentProcessId();
    int n = 0, np = 0;
    for (uint8_t *p = buf;;) {
        ULONG next = *(ULONG *)p, count = *(ULONG *)(p + 4);
        DWORD its = (DWORD)*(uintptr_t *)(p + 0x44);
        if (its == pid) {
            const uint8_t *t = p + 0xB8;
            for (ULONG i = 0; i < count && n < THREADS_MAX; i++, t += 0x40) {
                out[n].tid = (DWORD)*(uintptr_t *)(t + 0x24);
                out[n].ms = (double)(*(LONGLONG *)t + *(LONGLONG *)(t + 8)) / 10000.0;
                out[n].prio = *(LONG *)(t + 0x28);
                out[n].base = *(LONG *)(t + 0x2C);
                n++;
            }
        } else if (procs && its != 0 && np < PROCS_MAX) {      /* (0 is the idle process) */
            procs[np].pid = its;
            procs[np].ms = (double)(*(LONGLONG *)(p + 0x28) + *(LONGLONG *)(p + 0x30)) / 10000.0;
            USHORT len = *(USHORT *)(p + 0x38);
            const wchar_t *name = *(const wchar_t **)(p + 0x3C);
            int k = 0;
            for (; name && k < (int)(len / 2) && k < (int)sizeof(procs[np].name) - 1; k++)
                procs[np].name[k] = name[k] < 127 ? (char)name[k] : '?';
            procs[np].name[k] = 0;
            np++;
        }
        if (!next) break;
        p += next;
    }
    if (nprocs) *nprocs = np;
    return n;
}

/* Where a thread began, as module+offset: tells the kinds of thread apart. */
static void thread_origin(DWORD tid, char *out, size_t n)
{
    static pfn_OpenThread open_thread;
    static pfn_NtQueryInformationThread query;
    static bool tried;
    if (!tried) {
        tried = true;
        HMODULE kb = GetModuleHandleW(L"kernelbase.dll"), nt = GetModuleHandleW(L"ntdll.dll");
        open_thread = kb ? (pfn_OpenThread)GetProcAddress(kb, "OpenThread") : nullptr;
        query = nt ? (pfn_NtQueryInformationThread)GetProcAddress(nt, "NtQueryInformationThread") : nullptr;
    }
    _snprintf(out, n, "?");
    if (!open_thread || !query) return;
    HANDLE h = open_thread(0x0040 /* THREAD_QUERY_INFORMATION */, FALSE, tid);
    if (!h) return;
    uintptr_t start = 0, base = 0;
    if (query(h, 9 /* ThreadQuerySetWin32StartAddress */, &start, sizeof(start), NULL) >= 0 && start) {
        char m[48];
        module_of(start, m, sizeof(m), &base);
        _snprintf(out, n, "%.20s+%x", m, (unsigned)(start - base));
        out[n - 1] = 0;
    }
    CloseHandle(h);
}

/* " | threads: ui 250 (9/8), guest 141 (8/8), app+1234 90 (8/8), ..." */
static void threads_text(char *out, size_t n, const ThreadCpu *t0, int n0, const ProcCpu *p0, int np0)
{
    static ThreadCpu now[THREADS_MAX];
    static ProcCpu procs[PROCS_MAX];
    int np1 = 0;
    int n1 = threads_cpu(now, procs, &np1);
    if (!n1) return;
    DWORD guest = GetThreadId((HANDLE)host_thread_handle());
    size_t len = strlen(out);
    _snprintf(out + len, n - len, " | threads (ms, priority now/base):");
    out[n - 1] = 0;
    for (int k = 0; k < 7; k++) {
        int best = -1;
        double most = 4;        /* a clock tick is 15.6 ms */
        for (int i = 0; i < n1; i++) {
            double was = 0;
            for (int j = 0; j < n0; j++) if (t0[j].tid == now[i].tid) { was = t0[j].ms; break; }
            if (now[i].ms - was > most) { most = now[i].ms - was; best = i; }
        }
        if (best < 0) break;
        char who[64];
        if (now[best].tid == g_ui_tid) _snprintf(who, sizeof(who), "ui");
        else if (now[best].tid == guest) _snprintf(who, sizeof(who), "guest");
        else thread_origin(now[best].tid, who, sizeof(who));
        who[sizeof(who) - 1] = 0;
        len = strlen(out);
        _snprintf(out + len, n - len, " %s %.0f (%d/%d)", who, most, now[best].prio, now[best].base);
        out[n - 1] = 0;
        now[best].ms = -1e9;
    }
    /* and what the rest of the phone was doing meanwhile */
    double all = 0;
    for (int i = 0; i < np1; i++) {
        double was = procs[i].ms;       /* one that began since: nothing counted */
        for (int j = 0; j < np0; j++) if (p0[j].pid == procs[i].pid) { was = p0[j].ms; break; }
        procs[i].ms -= was;
        all += procs[i].ms;
    }
    len = strlen(out);
    _snprintf(out + len, n - len, " | other processes %.0f ms:", all);
    out[n - 1] = 0;
    for (int k = 0; k < 4; k++) {
        int best = -1;
        for (int i = 0; i < np1; i++)
            if (procs[i].ms > 4 && (best < 0 || procs[i].ms > procs[best].ms)) best = i;
        if (best < 0) break;
        len = strlen(out);
        _snprintf(out + len, n - len, " %s %.0f", procs[best].name[0] ? procs[best].name : "system", procs[best].ms);
        out[n - 1] = 0;
        procs[best].ms = 0;
    }
}

/* The nearest export at or below pc in a system module: it gives the
   D3DKMT and Nt calls a thread sits in a name. */
static bool export_near(uintptr_t base, uintptr_t pc, char *out, size_t n)
{
    struct Hit { uintptr_t key; char name[40]; };
    static Hit hits[64];
    static unsigned next;
    uintptr_t key = pc >> 5;
    for (int i = 0; i < 64; i++)
        if (hits[i].key == key) {
            if (!hits[i].name[0]) return false;
            _snprintf(out, n, "%s", hits[i].name);
            out[n - 1] = 0;
            return true;
        }
    Hit &h = hits[next++ & 63];
    h.key = key;
    h.name[0] = 0;
    const IMAGE_DOS_HEADER *dos = (const IMAGE_DOS_HEADER *)base;
    if (!base || dos->e_magic != IMAGE_DOS_SIGNATURE) return false;
    const IMAGE_NT_HEADERS32 *nt = (const IMAGE_NT_HEADERS32 *)(base + dos->e_lfanew);
    if (nt->Signature != IMAGE_NT_SIGNATURE) return false;
    const IMAGE_DATA_DIRECTORY &ed = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_EXPORT];
    if (!ed.VirtualAddress) return false;
    const IMAGE_EXPORT_DIRECTORY *ex = (const IMAGE_EXPORT_DIRECTORY *)(base + ed.VirtualAddress);
    const DWORD *names = (const DWORD *)(base + ex->AddressOfNames);
    const WORD *ords = (const WORD *)(base + ex->AddressOfNameOrdinals);
    const DWORD *funcs = (const DWORD *)(base + ex->AddressOfFunctions);
    DWORD rva = (DWORD)(pc - base), best = 0;
    const char *bn = NULL;
    for (DWORD i = 0; i < ex->NumberOfNames; i++) {
        if (ords[i] >= ex->NumberOfFunctions) continue;
        DWORD f = funcs[ords[i]] & ~1u;
        if (f <= rva && f > best) { best = f; bn = (const char *)(base + names[i]); }
    }
    if (!bn || rva - best > 0x300) return false;
    _snprintf(h.name, sizeof(h.name), "%s", bn);
    h.name[sizeof(h.name) - 1] = 0;
    _snprintf(out, n, "%s", h.name);
    out[n - 1] = 0;
    return true;
}

/* Where the UI thread was, over a stall, a slow frame or a slide. */
struct Prof {
    Tally phase[12], mod[16], pcs[48], waits[32];
    int nphase, nmod, npc, nwait, samples;
};
static void prof_reset(Prof &p) { p.nphase = p.nmod = p.npc = p.nwait = p.samples = 0; }
static void prof_text(char *lb, size_t n, Prof &p)
{
    strncat_s(lb, n, " | in:", _TRUNCATE);
    tally_text(lb, n, p.phase, p.nphase, 6);
    strncat_s(lb, n, " | modules:", _TRUNCATE);
    tally_text(lb, n, p.mod, p.nmod, 6);
    strncat_s(lb, n, " | at:", _TRUNCATE);
    tally_text(lb, n, p.pcs, p.npc, 8);
    if (p.nwait) {
        strncat_s(lb, n, " | waits from:", _TRUNCATE);
        tally_text(lb, n, p.waits, p.nwait, 6);
    }
}

static DWORD WINAPI ui_watch_proc(LPVOID)
{
    static ThreadCpu t0[THREADS_MAX];
    static ProcCpu p0[PROCS_MAX];
    static Prof stall, frame, slide;
    int nt0 = 0, np0 = 0;
    bool stalled = false;
    double began = 0, beat0 = 0, cpu0 = 0, app0 = 0, host0 = 0, fbeat = 0;
    int logs = 0, slow_logs = 0, slide_logs = 0;
    LONG was_slide = 0;
    prof_reset(stall);
    prof_reset(frame);
    prof_reset(slide);
    for (;;) {
        Sleep(s_ui_beat > 0 ? 4 : 50);
        double beat = s_ui_beat, now = perf_now_ms();
        LONG sliding = s_slide_on;
        if (was_slide && !sliding) {
            /* the slide is over: where the UI thread was while it lasted */
            if (slide.samples && slide_logs++ < 60) {
                char lb[1200];
                _snprintf(lb, sizeof(lb), "[slide] #%d the UI thread, %d samples", s_slide_n, slide.samples);
                lb[sizeof(lb) - 1] = 0;
                prof_text(lb, sizeof(lb), slide);
                host_log(lb);
            }
            prof_reset(slide);
        }
        was_slide = sliding;
        if (!(beat > 0)) { fbeat = 0; continue; }
        if (beat != fbeat) {
            /* a frame is over: one that took long says where it went */
            double ms = fbeat > 0 ? beat - fbeat : 0;
            if (ms >= 40 && ms < 150 && frame.samples && slow_logs < 200) {
                char lb[1200];
                slow_logs++;
                _snprintf(lb, sizeof(lb), "[ui-slow] %.0f ms%s, %d samples", ms, sliding ? " (in a slide)" : "", frame.samples);
                lb[sizeof(lb) - 1] = 0;
                prof_text(lb, sizeof(lb), frame);
                host_log(lb);
            }
            fbeat = beat;
            prof_reset(frame);
        }
        if (!stalled && now - beat >= 100) {
            stalled = true;
            began = beat;
            beat0 = beat;
            cpu0 = ui_cpu_ms();
            app0 = app_cpu_ms();
            host0 = host_cpu_ms();
            nt0 = threads_cpu(t0, p0, &np0);
            prof_reset(stall);
        }
        if (stalled && beat != beat0) {
            double ms = beat - began;
            stalled = false;
            if (ms >= 150 && ms <= 15000 && logs < 80) {
                logs++;
                char lb[1200];
                _snprintf(lb, sizeof(lb), "[ui-stall] %.0f ms: ui cpu %.0f ms, guest cpu %.0f ms, app cpu %.0f ms, %d samples",
                          ms, ui_cpu_ms() - cpu0, host_cpu_ms() - host0, app_cpu_ms() - app0, stall.samples);
                lb[sizeof(lb) - 1] = 0;
                prof_text(lb, sizeof(lb), stall);
                threads_text(lb, sizeof(lb), t0, nt0, p0, np0);
                host_log(lb);
            }
        }
        /* one sample of where the UI thread is */
        CONTEXT c;
        memset(&c, 0, sizeof(c));
        c.ContextFlags = CONTEXT_CONTROL | CONTEXT_INTEGER;
        const char *ph = g_ui_phase;
        uint32_t stack[256];
        int nstack = 0;
        if (SuspendThread(s_ui_thread) == (DWORD)-1) continue;
        BOOL got = GetThreadContext(s_ui_thread, &c);
        if (got) {
            /* copied while it is frozen; the scan for callers comes after */
            MEMORY_BASIC_INFORMATION smb;
            const uint32_t *sp = (const uint32_t *)(uintptr_t)(c.Sp & ~3u);
            if (VirtualQuery(sp, &smb, sizeof(smb)) && smb.State == MEM_COMMIT) {
                const uint32_t *end = (const uint32_t *)((const uint8_t *)smb.BaseAddress + smb.RegionSize);
                while (nstack < 256 && sp + nstack < end) { stack[nstack] = sp[nstack]; nstack++; }
            }
        }
        ResumeThread(s_ui_thread);
        if (!got) continue;
        char m[48], ml[48], at[80], wk[48], ex[40];
        uintptr_t base = 0, lbase = 0;
        module_of((uintptr_t)c.Pc, m, sizeof(m), &base);
        module_of((uintptr_t)c.Lr, ml, sizeof(ml), &lbase);
        /* where in the module: the export it is in, or to the 256 bytes;
           and who called (for a pc in ntdll or kernelbase, the lr says
           what waits) */
        bool inner = !strcmp(m, "app") || !_stricmp(m, "windows.ui.xaml.dll");
        if (!inner && base && strcmp(m, "?") && strcmp(m, "anon") && strncmp(m, "img@", 4) &&
            export_near(base, (uintptr_t)c.Pc, ex, sizeof(ex)))
            _snprintf(at, sizeof(at), "%.12s!%.30s<%.10s+%x", m, ex, ml, (unsigned)(((uintptr_t)c.Lr - lbase) & ~0xFFu));
        else
            _snprintf(at, sizeof(at), "%.14s+%x<%.10s+%x", m, (unsigned)(((uintptr_t)c.Pc - base) & ~0xFFu),
                      ml, (unsigned)(((uintptr_t)c.Lr - lbase) & ~0xFFu));
        at[sizeof(at) - 1] = 0;
        /* outside the app and XAML (a wait, a call to another process):
           the nearest return into the app, and into XAML, on its stack */
        wk[0] = 0;
        if (!inner) {
            uint32_t in_app = 0, in_xaml = 0;
            for (int k = 0; k < nstack && (!in_app || !in_xaml); k++) {
                uint32_t v = stack[k];
                if (!in_app && s_app_lo && v > s_app_lo && v < s_app_hi && (v & 1)) in_app = v;
                if (!in_xaml && s_xaml_lo && v > s_xaml_lo && v < s_xaml_hi && (v & 1)) in_xaml = v;
            }
            if (in_app) _snprintf(wk, sizeof(wk), "app+%x", (unsigned)((in_app - s_app_lo) & ~0xFu));
            else if (in_xaml) _snprintf(wk, sizeof(wk), "xaml+%x", (unsigned)((in_xaml - s_xaml_lo) & ~0xFu));
            else _snprintf(wk, sizeof(wk), "neither");
            wk[sizeof(wk) - 1] = 0;
        }
        Prof *into[3] = { &frame, stalled ? &stall : NULL, sliding ? &slide : NULL };
        for (int k = 0; k < 3; k++) {
            Prof *pr = into[k];
            if (!pr) continue;
            pr->samples++;
            tally(pr->phase, 12, &pr->nphase, ph ? ph : "none");
            tally(pr->mod, 16, &pr->nmod, m);
            tally(pr->pcs, 48, &pr->npc, at);
            if (wk[0]) tally(pr->waits, 32, &pr->nwait, wk);
        }
    }
    return 0;
}

/* The frame counter: a handler for every frame XAML composes.  Having one
   keeps XAML composing sixty frames a second whether or not anything
   changes, which on the Lumia 1020 took an eighth of a core on the UI
   thread of an app at rest.  So it is there while something goes on
   (ui_busy) and for a second after, and frames are counted only then; the
   five-second line says for how long that was ("active"). */
static double s_frame_t0, s_render0, s_text0, s_cpu0;
static long s_ov0, s_me0, s_ar0, s_tx0;
static bool s_perf_ready, s_frames_on;
static Windows::Foundation::EventRegistrationToken s_frames_token;
#define FRAMES_REST_MS 1000

static void perf_frames_on(void)
{
    if (!s_perf_ready || s_frames_on) return;
    s_frames_on = true;
    s_perf.last_frame = 0;
    s_ui_beat = perf_now_ms();          /* a stall that begins here is one too */
    s_frames_token = Windows::UI::Xaml::Media::CompositionTarget::Rendering +=
        ref new Windows::Foundation::EventHandler<Object^>([](Object^, Object^) {
            double now = perf_now_ms();
            s_ui_beat = now;
            s_frame_t0 = now;
            s_render0 = s_render_acc;
            s_ov0 = g_az_overrides;
            s_me0 = g_az_measures;
            s_ar0 = g_az_arranges;
            s_tx0 = g_az_texts;
            s_text0 = g_az_text_ms;
            s_cpu0 = perf_cpu_ms();
            s_render_cpu0 = s_render_cpu;
            if (s_slide_on) slide_frame(now);
            if (s_perf.last_frame > 0) {
                double gap = now - s_perf.last_frame;
                s_perf.frames++;
                s_perf.active_ms += gap;
                if (gap > 50) s_perf.late50++;
                if (gap > 100) s_perf.late100++;
                if (gap > 250) s_perf.late250++;
                if (gap > s_perf.frame_max) s_perf.frame_max = gap;
            }
            s_perf.last_frame = now;
            /* nothing going on, and nobody else wants the frames either */
            if (GetTickCount64() - s_busy_at > FRAMES_REST_MS && !s_pace_on) {
                Windows::UI::Xaml::Media::CompositionTarget::Rendering -= s_frames_token;
                s_frames_on = false;
                s_ui_beat = 0;
                s_perf.last_frame = 0;
            }
        });
}

static void perf_start(void)
{
    static bool started = false;
    if (started) return;
    started = true;
    g_ui_tid = GetCurrentThreadId();
    {
        char m[48];
        uintptr_t base;
        module_of((uintptr_t)&perf_start, m, sizeof(m), &base);     /* notes the app's range */
    }
    if (DuplicateHandle(GetCurrentProcess(), GetCurrentThread(), GetCurrentProcess(), &s_ui_thread,
                        0, FALSE, DUPLICATE_SAME_ACCESS)) {
        HANDLE w = CreateThread(NULL, 64 * 1024, ui_watch_proc, NULL, 0, NULL);
        if (w) CloseHandle(w);
    }
    /* XAML's own layout: from the frame's start (Rendering comes first)
       to the end of its layout pass, with how much AzPanel measured */
    g_az_clock = perf_cpu_ms;
    s_root_panel->LayoutUpdated += ref new Windows::Foundation::EventHandler<Object^>([](Object^, Object^) {
        if (!(s_frame_t0 > 0)) return;
        double ms = perf_now_ms() - s_frame_t0 - (s_render_acc - s_render0);
        long ov = g_az_overrides - s_ov0, me = g_az_measures - s_me0, ar = g_az_arranges - s_ar0;
        s_frame_t0 = 0;
        s_perf.layouts++;
        s_perf.layout_ms += ms;
        if (ms > s_perf.layout_max) s_perf.layout_max = ms;
        s_perf.layout_overrides += ov;
        s_perf.layout_measures += me;
        if (ms > 40) {
            char lb[200];
            _snprintf(lb, sizeof(lb), "[perf] xaml layout %.0f ms (cpu %.0f): %ld panel measures, %ld child measures (%ld texts in %.0f ms), %ld arranges, %u elements",
                      ms, perf_cpu_ms() - s_cpu0 - (s_render_cpu - s_render_cpu0), ov, me, g_az_texts - s_tx0, g_az_text_ms - s_text0,
                      ar, (unsigned)s_nodes.size());
            lb[sizeof(lb) - 1] = 0;
            host_log(lb);
        }
    });
    s_perf_ready = true;
    perf_frames_on();
    auto timer = ref new DispatcherTimer();
    Windows::Foundation::TimeSpan ts;
    ts.Duration = 50000000;     /* 5 s */
    timer->Interval = ts;
    timer->Tick += ref new Windows::Foundation::EventHandler<Object^>([](Object^, Object^) {
        char lb[500];
        static double s_ui_cpu, s_app_cpu, s_host_cpu;
        double ui_cpu = perf_cpu_ms(), app_cpu = cycles_ms(NULL), host_cpu = cycles_ms((HANDLE)host_thread_handle());
        if (app_cpu < 0) app_cpu = app_cpu_ms();
        if (host_cpu < 0) host_cpu = host_cpu_ms();
        _snprintf(lb, sizeof(lb),
                  "[perf] t=%.0f frames=%d active=%.0fms late>50ms=%d >100ms=%d >250ms=%d worst=%.0fms | "
                  "renders=%d %.0fms worst=%.0fms created=%d updated=%d relaid=%d | "
                  "motion=%d %.0fms worst=%.1fms | elements=%u | "
                  "layout=%d %.0fms worst=%.0fms panel-measures=%d child-measures=%d | "
                  "cpu ui=%.0fms guest=%.0fms app=%.0fms",
                  perf_now_ms(), s_perf.frames, s_perf.active_ms, s_perf.late50, s_perf.late100, s_perf.late250,
                  s_perf.frame_max, s_perf.renders, s_perf.render_ms, s_perf.render_max,
                  s_perf.created, s_perf.updated, s_perf.relaid,
                  s_perf.motions, s_perf.motion_ms, s_perf.motion_max, (unsigned)s_nodes.size(),
                  s_perf.layouts, s_perf.layout_ms, s_perf.layout_max,
                  s_perf.layout_overrides, s_perf.layout_measures,
                  ui_cpu - s_ui_cpu, host_cpu - s_host_cpu, app_cpu - s_app_cpu);
        s_ui_cpu = ui_cpu;
        s_app_cpu = app_cpu;
        s_host_cpu = host_cpu;
        lb[sizeof(lb) - 1] = 0;
        host_log(lb);
        double last = s_perf.last_frame;
        memset(&s_perf, 0, sizeof(s_perf));
        s_perf.last_frame = last;
    });
    timer->Start();
}
#endif

static bool render_pass(int n)
{
    try {
        do_render_inner();
        video_uncache();
        return true;
    } catch (Platform::Exception^ e) {
        char msg[160];
        size_t len = 0;
        msg[0] = 0;
        wcstombs_s(&len, msg, sizeof(msg), e->Message->Data(), _TRUNCATE);
        log_render_failure(n, msg, (unsigned)e->HResult);
    } catch (const std::exception &e) {
        log_render_failure(n, e.what(), 0);
    } catch (...) {
        log_render_failure(n, "unknown exception", 0);
    }
    return false;
}

/* Runs on the UI thread.  An exception escaping a dispatched handler would
   take the whole app down, so report it and keep going. */
static void do_render(void)
{
    static int s_renders = 0;
    static bool s_in_render = false;
    static bool s_again = false;
    char lb[400];

    /* a XAML call made by a render can come back in here: finish first */
    if (s_in_render) { s_again = true; return; }
    UiPhase ph("render");
    s_in_render = true;
    s_in_pass = true;

    do {
        s_again = false;
        s_stat_created = s_stat_updated = s_stat_relaid = s_stat_removed = 0;
        s_stat_visited = s_stat_touched = s_stat_steps = 0;
        s_t_lock = s_t_create = s_t_props = s_t_layout = s_t_begin = s_t_sync = s_t_gone = s_t_freed = 0;
        s_t_append = s_t_append_max = 0;
        s_n_append = 0;

#ifdef AZIMUTH_PERF
        double began = perf_now_ms(), cpu_began = perf_cpu_ms();
#endif
        if (!render_pass(s_renders + 1)) {
            /* the retained elements can no longer be trusted: start over
               (this loses the keyboard focus, but keeps the UI alive) */
            host_log("[azimuth] rebuilding every element from scratch");
            reset_all();
            render_pass(s_renders + 1);
        }
#ifdef AZIMUTH_PERF
        double took = perf_now_ms() - began;
        s_render_cpu += perf_cpu_ms() - cpu_began;
        perf_render(took);
        perf_start();
        if (took > 8 || s_stat_created || s_stat_relaid) {
            _snprintf(lb, sizeof(lb),
                      "[perf] t=%.0f render #%d took %.1fms (cpu %.1f): touched=%d steps=%d visited=%d created=%d updated=%d relaid=%d removed=%d"
                      " | cpu: begin %.1f sync %.1f (create %.1f props %.1f layout %.1f, of it %d appends %.1f worst %.1f) gone %.1f (freed %.1f) ms",
                      began, s_renders + 1, took, perf_cpu_ms() - cpu_began,
                      s_stat_touched, s_stat_steps, s_stat_visited, s_stat_created, s_stat_updated,
                      s_stat_relaid, s_stat_removed, s_t_begin, s_t_sync, s_t_create, s_t_props, s_t_layout,
                      s_n_append, s_t_append, s_t_append_max, s_t_gone, s_t_freed);
            lb[sizeof(lb) - 1] = 0;
            host_log(lb);
        }
#endif

        /* the pictures a new screen asks for wait until it is drawn */
        if (s_stat_created >= PICS_HOLD_FROM && !s_pic_queue.empty() &&
            GetTickCount64() - s_pic_waiting_since < PICS_WAIT_MS)
            s_pic_hold = 2;

        /* what was hidden may show now: the engine steps every frame again,
           and what it wrote meanwhile to a view that shows now is applied */
        if (s_stat_created || s_stat_relaid) motion_seen(true);
        if (s_unhidden) {
            s_unhidden = false;
            if (!s_motion_held.empty()) {
                view_tree_lock();
                try { motion_release(); } catch (...) { }
                view_tree_unlock();
            }
        }

        try {
            bool have_tree = !s_nodes.empty();
            if (s_renders == 0 && have_tree) {
                /* first tree is up: take the "Loading..." indicator away
                   (it sits on top of RootPanel in MainPage.xaml) */
                auto host = dynamic_cast<FrameworkElement^>(s_root_panel->Parent);
                auto lp = host ? dynamic_cast<UIElement^>(host->FindName("LoadingPanel")) : nullptr;
                if (lp) lp->Visibility = Windows::UI::Xaml::Visibility::Collapsed;
                try { Windows::UI::ViewManagement::StatusBar::GetForCurrentView()->ShowAsync(); } catch (...) { }
                host_log(lp ? "[azimuth] loading panel hidden" : "[azimuth] loading panel NOT FOUND");
                /* the system's launch screen gives way straight to this (App.xaml.cpp) */
                phx_show_window("first screen drawn");
            }
            if (s_renders < 4 && have_tree) {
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
            if (s_stat_created || s_stat_updated || s_stat_relaid || s_stat_removed) {
                if (s_renders < 200 || (s_renders % 50) == 0) {
                    _snprintf(lb, sizeof(lb),
                              "[azimuth] render #%d: created=%d updated=%d relaid=%d removed=%d (elements=%u)",
                              s_renders + 1, s_stat_created, s_stat_updated, s_stat_relaid,
                              s_stat_removed, (unsigned)s_nodes.size());
                    lb[sizeof(lb) - 1] = 0;
                    host_log(lb);
                }
            }
#ifdef AZIMUTH_SELFTEST
            if (have_tree) st_start();
#endif
#ifdef AZIMUTH_SNAPSHOTS
            if (have_tree) snapshots_start();
#endif
            int32_t focus_id = view_tree_take_focus_request();
            if (focus_id) focus_node(focus_id, 5);
        } catch (...) {
            host_log("[azimuth] post-render step failed");
        }
        if (!s_nodes.empty()) s_renders++;
        /* pages that came into view, and views that came on or went off the screen */
        if (!s_appeared.empty()) {
            std::vector<std::pair<int32_t, int32_t> > told;
            told.swap(s_appeared);
            for (size_t i = 0; i < told.size(); i++) host_nav_appeared(told[i].first, told[i].second);
        }
        try { vis_check(); } catch (...) { }
        /* the lists the guest wants scrolled somewhere */
        if (!s_goto.empty()) {
            std::vector<int32_t> ids;
            ids.swap(s_goto);
            for (size_t i = 0; i < ids.size(); i++) {
                auto lit = s_lists.find(ids[i]);
                auto rit = s_nodes.find(ids[i]);
                try {
                    /* now, if this pass left the list's layout as it was;
                       else after the layout to come (list_settle) */
                    if (lit != s_lists.end() && rit != s_nodes.end() && !lit->second.settle)
                        list_goto(ids[i], rit->second, lit->second);
                } catch (...) { }
            }
        }
        /* rows left to make: after the UI thread has done what else it has */
        /* the next slice of rows at the start of the next frame
           (azimuth_init's Rendering handler): one slice a frame, laid out
           and drawn in it.  Queued at low priority, slices ran one after
           another before XAML had composed a frame between them. */
        if (!s_more.empty() && s_root_panel) s_more_queued = true;
        pace_update();
        if (!s_remake.empty()) s_again = true;      /* a flat view to be made again with a Border */
    } while (s_again);

    s_in_render = false;
    s_in_pass = false;
    pic_pump();
}

static volatile LONG s_render_pending;

extern "C" void azimuth_update(void)
{
    if (!s_root_panel) return;

    /* Must dispatch to UI thread since XAML controls are thread-affinitive */
    auto dispatcher = s_root_panel->Dispatcher;
    if (dispatcher->HasThreadAccess) {
        do_render();
    } else {
        /* One pass waiting is enough: it takes the tree as it is when it
           starts, every batch so far included (view_tree.c applies those
           that came during a pass as the lock is next taken).  Batches
           that came while a long pass ran used to queue a pass each, run
           back to back after it. */
        if (InterlockedCompareExchange(&s_render_pending, 1, 0) != 0) return;
        dispatcher->RunAsync(
            Windows::UI::Core::CoreDispatcherPriority::Normal,
            ref new Windows::UI::Core::DispatchedHandler([]() {
                InterlockedExchange(&s_render_pending, 0);
                do_render();
            }));
    }
}

/* Any thread: the motion engine's portal placements, 7 words each. */
extern "C" void azimuth_portal_placements(const int32_t *words, int32_t n)
{
    if (!s_root_panel || n <= 0) return;
    auto copy = std::make_shared<std::vector<int32_t>>(words, words + (size_t)n * 7);
    s_root_panel->Dispatcher->RunAsync(
        Windows::UI::Core::CoreDispatcherPriority::Normal,
        ref new Windows::UI::Core::DispatchedHandler([copy]() {
            try { portal_place(*copy); } catch (...) { }
        }));
}

extern "C" void azimuth_motion_update(void)
{
    if (!s_root_panel) return;
    /* one pass takes every write there is: no need to queue a second */
    if (InterlockedCompareExchange(&s_motion_pending, 1, 0) != 0) return;
    s_root_panel->Dispatcher->RunAsync(
        Windows::UI::Core::CoreDispatcherPriority::Normal,
        ref new Windows::UI::Core::DispatchedHandler([]() {
            do_motion();
        }));
}

extern "C" void azimuth_set_theme(int dark)
{
    if (!s_root_panel) return;
    bool want = dark != 0;
    s_root_panel->Dispatcher->RunAsync(
        Windows::UI::Core::CoreDispatcherPriority::Normal,
        ref new Windows::UI::Core::DispatchedHandler([want]() {
            s_dark = want;
            Color back = want ? Windows::UI::Colors::Black : Windows::UI::Colors::White;
            Color fore = want ? Windows::UI::Colors::White : Windows::UI::Colors::Black;
            try {
                /* the page shows above the guest's views, under the status bar */
                if (auto host = dynamic_cast<Panel^>(s_root_panel->Parent))
                    host->Background = ref new SolidColorBrush(back);
                auto bar = Windows::UI::ViewManagement::StatusBar::GetForCurrentView();
                bar->BackgroundColor = back;
                bar->BackgroundOpacity = 1;
                bar->ForegroundColor = fore;
            } catch (...) {
            }
        }));
}

/* A setting that changes how things look was changed: every element takes
   its props again (the elements themselves stay). */
extern "C" void azimuth_restyle(void)
{
    if (!s_root_panel) return;
    s_root_panel->Dispatcher->RunAsync(
        Windows::UI::Core::CoreDispatcherPriority::Normal,
        ref new Windows::UI::Core::DispatchedHandler([]() {
            for (auto it = s_nodes.begin(); it != s_nodes.end(); ++it) {
                it->second.props_rev = 0;
                /* spans and drawables are skipped when unchanged: forget what they show */
                if (auto fe = dynamic_cast<FrameworkElement^>(it->second.el)) fe->Tag = nullptr;
                if (it->second.label) it->second.label->Tag = nullptr;
            }
            s_walk_all = true;      /* nothing in the tree changed, and everything is to be looked at */
            do_render();
        }));
}

extern "C" void azimuth_shutdown(void)
{
    if (s_root_panel) {
        s_root_panel->Children->Clear();
        s_root_panel = nullptr;
    }
    s_nodes.clear();
    s_by_element.clear();
    s_more.clear();
    s_known_text.clear();
    s_forced_serial.clear();
    s_root_id = 0;
    s_walk_all = true;
    s_press_layer = nullptr;
    s_press_rect = nullptr;
    s_sheets.clear();
    s_sheet_layer = nullptr;
}

#else /* !_WIN32 — dev build stubs */

#include "azimuth.h"

void azimuth_init(void *root_panel)   { (void)root_panel; }
void azimuth_update(void)             { }
void azimuth_engine_animating(int on) { (void)on; }
void azimuth_motion_update(void)      { }
int  azimuth_motion_unseen(void)      { return 0; }
void azimuth_portal_placements(const int32_t *words, int32_t n) { (void)words; (void)n; }
void azimuth_restyle(void)            { }
void azimuth_set_theme(int dark)      { (void)dark; }
void azimuth_shutdown(void)           { }

#endif /* _WIN32 */
