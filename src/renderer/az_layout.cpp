/*
 * az_layout.cpp — Leyline's layout rules, as a XAML panel (see az_layout.h).
 *
 * Sizes and places are floats in dp.  A child's own numeric width and
 * height, and its minimum and maximum, are on its element (Width, MinWidth
 * and so on), so that XAML's Measure already answers with them; everything
 * else a node asks for is in its AzChild.  A child is always arranged at
 * least as large as it measured, so XAML never clips one: what does not fit
 * hangs over the edge, as on Android.
 *
 * Not done: wrapAround, fitRoom, baseline alignment in rows, and a stack
 * growing past the room it was offered (XAML cuts a panel's answer down to
 * what it offered).
 */
#include "pch.h"
#include "az_layout.h"

#include <limits>
#include <cmath>

using namespace Phoenicia;
using namespace Windows::Foundation;
using namespace Windows::UI::Xaml;

/* how much measuring a layout pass does (azimuth.cpp's timing reads them) */
extern "C" { volatile long g_az_overrides, g_az_measures, g_az_arranges, g_az_texts; }
/* the CPU time spent measuring texts, if someone is timing (azimuth.cpp) */
extern "C" { double (*g_az_clock)(void); double g_az_text_ms; }

static const float AZ_INF = std::numeric_limits<float>::infinity();

static inline bool fin(float v) { return v == v && v < 1e30f && v > -1e30f; }
static inline float pos(float v) { return v > 0 ? v : 0; }

/* How far along the free room an item goes: start 0, centre 1/2, end 1. */
static inline float along(int gravity)
{
    return gravity == 2 ? 0.5f : gravity == 3 ? 1.0f : 0.0f;
}

/* A "fill" size in a slot: the slot, unless the child's maximum is less
   (then it is aligned in the slot by its gravity). */
static inline float filled(float slot, float max_size, float min_size)
{
    if (fin(max_size) && max_size < slot) {
        float least = fin(min_size) ? min_size : 0;
        return max_size > least ? max_size : least;
    }
    return slot;
}

AzPanel::AzPanel()
{
    mode = 0;
    row = false;
    justify = 0;
    align = 0;
    gap_x = gap_y = 0;
    pad[0] = pad[1] = pad[2] = pad[3] = 0;
    own_pad = false;
    ox = oy = 0;
}

/* Minimums given as fractions, made numbers against the parent's inner size
   (bw, bh; unbounded leaves only the child's own). */
void AzPanel::ResolveMins(float bw, float bh)
{
    for (size_t i = 0; i < kids.size(); i++) {
        AzChild &c = kids[i];
        float w = c.min_own_w, h = c.min_own_h;
        if (fin(c.min_pct_w) && fin(bw)) {
            float v = c.min_pct_w * bw;
            if (!fin(w) || v > w) w = v;
        }
        if (fin(c.min_pct_h) && fin(bh)) {
            float v = c.min_pct_h * bh;
            if (!fin(h) || v > h) h = v;
        }
        c.min_w = w;
        c.min_h = h;
    }
}

/* Measures child i in a room of w by h (either may be unbounded) and
   notes what it asks for. */
void AzPanel::Measure1(size_t i, float w, float h)
{
    AzChild &c = kids[i];
    if (!(w > 0)) w = 0;
    if (!(h > 0)) h = 0;
    g_az_measures++;
    if (c.kind == 1 && g_az_clock) {
        double t0 = g_az_clock();
        els[i]->Measure(Size(w, h));
        g_az_text_ms += g_az_clock() - t0;
        g_az_texts++;
    } else {
        els[i]->Measure(Size(w, h));
    }
    Size d = els[i]->DesiredSize;
    c.mw = d.Width;
    c.mh = d.Height;
    /* its own size, whatever the element made of it; then the limits,
       the least last (it wins over the most) */
    if (fin(c.w)) c.mw = c.w;
    if (fin(c.h)) c.mh = c.h;
    if (fin(c.max_w) && c.mw > c.max_w) c.mw = c.max_w;
    if (fin(c.max_h) && c.mh > c.max_h) c.mh = c.max_h;
    if (fin(c.min_w) && c.mw < c.min_w) c.mw = c.min_w;
    if (fin(c.min_h) && c.mh < c.min_h) c.mh = c.min_h;
}

/* The room to measure a child in along one axis: its own size if it has
   one (so that text in it wraps there), its share if it asks for a
   fraction, else what is offered. */
static inline float room_for(float own, float pct, float base, float offered)
{
    if (fin(own)) return own;
    if (fin(pct) && fin(base)) return pos(pct * base);
    return offered;
}

/* The size a child gets along one axis, after its measure. */
static inline float size_for(float measured, bool fill, float pct, float base, float slot,
                             float max_size, float min_size)
{
    if (fill && fin(slot)) return pos(filled(slot, max_size, min_size));
    if (fin(pct) && fin(base)) {
        float v = pct * base;
        if (fin(min_size) && v < min_size) v = min_size;
        return pos(v);
    }
    return measured;
}

/* ---- stack: children over one another, each where its gravity puts it ---- */

Size AzPanel::MeasureStack(float aw, float ah)
{
    float W = 0, H = 0;
    for (size_t i = 0; i < kids.size(); i++) {
        AzChild &c = kids[i];
        if (c.hidden || c.absolute) continue;
        float sw = fin(aw) ? aw - c.m[0] - c.m[2] : AZ_INF;
        float sh = fin(ah) ? ah - c.m[1] - c.m[3] : AZ_INF;
        Measure1(i, room_for(c.w, c.pct_w, aw, sw), room_for(c.h, c.pct_h, ah, sh));
        /* A child that fills does not make the stack as large as the room
           it was offered: it counts with its content, and is stretched
           when the stack's own size is settled (the arrange).  The
           composer's text box fills a stack that is only as tall as the
           text. */
        c.mw = size_for(c.mw, false, c.pct_w, aw, sw, c.max_w, c.min_w);
        c.mh = size_for(c.mh, false, c.pct_h, ah, sh, c.max_h, c.min_h);
        if (c.mw + c.m[0] + c.m[2] > W) W = c.mw + c.m[0] + c.m[2];
        if (c.mh + c.m[1] + c.m[3] > H) H = c.mh + c.m[1] + c.m[3];
    }
    return Size(pos(W), pos(H));
}

void AzPanel::ArrangeStack(float w, float h)
{
    for (size_t i = 0; i < kids.size(); i++) {
        AzChild &c = kids[i];
        if (c.hidden || c.absolute) continue;
        float sw = w - c.m[0] - c.m[2], sh = h - c.m[1] - c.m[3];
        float cw = c.fill_w ? pos(filled(sw, c.max_w, c.min_w)) : c.mw;
        float ch = c.fill_h ? pos(filled(sh, c.max_h, c.min_h)) : c.mh;
        float x = c.m[0] + along(c.gh) * (sw - cw);
        float y = c.m[1] + along(c.gv) * (sh - ch);
        els[i]->Arrange(Rect(x + ox, y + oy, pos(cw), pos(ch)));
    }
}

/* ---- view: a row or a column ---- */

#define MAIN(c)        (row ? (c).mw : (c).mh)
#define CROSS(c)       (row ? (c).mh : (c).mw)
#define M_BEFORE(c)    ((c).m[row ? 0 : 1])
#define M_AFTER(c)     ((c).m[row ? 2 : 3])
#define X_BEFORE(c)    ((c).m[row ? 1 : 0])
#define X_AFTER(c)     ((c).m[row ? 3 : 2])
#define OWN_MAIN(c)    (row ? (c).w : (c).h)
#define OWN_CROSS(c)   (row ? (c).h : (c).w)
#define PCT_MAIN(c)    (row ? (c).pct_w : (c).pct_h)
#define PCT_CROSS(c)   (row ? (c).pct_h : (c).pct_w)
#define FILL_MAIN(c)   (row ? (c).fill_w : (c).fill_h)
#define FILL_CROSS(c)  (row ? (c).fill_h : (c).fill_w)
#define MIN_MAIN(c)    (row ? (c).min_w : (c).min_h)
#define MAX_MAIN(c)    (row ? (c).max_w : (c).max_h)
#define MIN_CROSS(c)   (row ? (c).min_h : (c).min_w)
#define MAX_CROSS(c)   (row ? (c).max_h : (c).max_w)
#define G_CROSS(c)     (row ? (c).gv : (c).gh)
#define GROWS(c)       ((c).flex > 0 && !(c).shrink)
/* What a child that grows grows from: its flexBasis, its content for
   "auto" (a tag beside a name keeps its whole width, and it is the name,
   which may shrink, that gives way), else nothing; at least its minimum. */
#define BASE0(c)       (fin((c).basis) ? (c).basis : (c).basis_auto ? (c).auto_main : 0.0f)
#define BASE(c)        ((fin(MIN_MAIN(c)) && BASE0(c) < MIN_MAIN(c)) ? MIN_MAIN(c) : BASE0(c))

/* Is the child as large as the panel across it?  With align: stretch,
   unless it has a gravity or a cross size of its own; and when it asks to
   fill. */
#define STRETCHES(c)   (FILL_CROSS(c) || (align == 3 && G_CROSS(c) == 0 && !fin(OWN_CROSS(c)) && !fin(PCT_CROSS(c))))

/* The main sizes of the children that grow, for a main room: each its
   basis (at least its minimum) and its share of what the others leave. */
void AzPanel::FlexSizes(float main_room, std::vector<float> &sizes)
{
    float gap = row ? gap_x : gap_y, used = 0, weight = 0, bases = 0;
    int n = 0;
    sizes.assign(kids.size(), 0.0f);
    for (size_t i = 0; i < kids.size(); i++) {
        AzChild &c = kids[i];
        if (c.hidden || c.absolute) continue;
        if (n++ > 0) used += gap;
        used += M_BEFORE(c) + M_AFTER(c);
        if (GROWS(c)) {
            float base = BASE(c);
            sizes[i] = base;
            bases += base;
            weight += c.flex;
        } else {
            used += MAIN(c);
        }
    }
    if (weight <= 0) return;
    float share = pos(main_room - used - bases);
    for (size_t i = 0; i < kids.size(); i++) {
        AzChild &c = kids[i];
        if (c.hidden || c.absolute || !GROWS(c)) continue;
        float v = sizes[i] + share * c.flex / weight;
        if (fin(MAX_MAIN(c)) && v > MAX_MAIN(c)) v = MAX_MAIN(c) > sizes[i] ? MAX_MAIN(c) : sizes[i];
        sizes[i] = v;
    }
}

Size AzPanel::MeasureView(float aw, float ah)
{
    float main_room = row ? aw : ah, cross_room = row ? ah : aw;
    float gap = row ? gap_x : gap_y, used = 0, cross = 0;
    bool shrinks = false, grows = false;
    int n = 0;
    for (size_t i = 0; i < kids.size(); i++)
        if (!kids[i].hidden && !kids[i].absolute && kids[i].shrink) shrinks = true;

    /* the children that do not grow, each in what the ones before it left
       (or, where some may shrink, at its natural size first) */
    for (size_t i = 0; i < kids.size(); i++) {
        AzChild &c = kids[i];
        if (c.hidden || c.absolute) continue;
        if (n++ > 0) used += gap;
        used += M_BEFORE(c) + M_AFTER(c);
        if (GROWS(c)) {
            grows = true;
            if (!c.basis_auto || fin(c.basis)) continue;
        }
        float left = (fin(main_room) && !shrinks) ? pos(main_room - used) : AZ_INF;
        float xroom = fin(cross_room) ? cross_room - X_BEFORE(c) - X_AFTER(c) : AZ_INF;
        /* a numeric flexBasis is a main size, even on a child that does not grow */
        float mroom = fin(OWN_MAIN(c)) ? OWN_MAIN(c)
                    : fin(c.basis) ? c.basis
                    : room_for(OWN_MAIN(c), PCT_MAIN(c), main_room, left);
        float croom = room_for(OWN_CROSS(c), PCT_CROSS(c), cross_room, xroom);
        if (row) Measure1(i, mroom, croom); else Measure1(i, croom, mroom);
        /* (a child that fills the main axis counts with its content here,
           and takes what is left over in the arrange) */
        float m = fin(c.basis) && !fin(OWN_MAIN(c)) ? c.basis
                : size_for(MAIN(c), false, PCT_MAIN(c), main_room, left, MAX_MAIN(c), MIN_MAIN(c));
        float x = size_for(CROSS(c), false, PCT_CROSS(c), cross_room, xroom, MAX_CROSS(c), MIN_CROSS(c));
        if (row) { c.mw = m; c.mh = x; } else { c.mh = m; c.mw = x; }
        if (GROWS(c)) c.auto_main = m;      /* its content is what it grows from */
        used += m;
        if (x + X_BEFORE(c) + X_AFTER(c) > cross) cross = x + X_BEFORE(c) + X_AFTER(c);
    }

    /* too much for the room: the children that may shrink give way, each
       in proportion to its size, down to its minimum */
    if (shrinks && fin(main_room) && used > main_room + 0.01f) {
        float over = used - main_room, sum = 0;
        for (size_t i = 0; i < kids.size(); i++) {
            AzChild &c = kids[i];
            if (!c.hidden && !c.absolute && c.shrink) sum += MAIN(c);
        }
        if (sum > 0) {
            for (size_t i = 0; i < kids.size(); i++) {
                AzChild &c = kids[i];
                if (c.hidden || c.absolute || !c.shrink) continue;
                float was = MAIN(c), now = was - over * was / sum;
                float least = fin(MIN_MAIN(c)) ? MIN_MAIN(c) : 0;
                if (now < least) now = least;
                float xroom = fin(cross_room) ? cross_room - X_BEFORE(c) - X_AFTER(c) : AZ_INF;
                float croom = room_for(OWN_CROSS(c), PCT_CROSS(c), cross_room, xroom);
                if (row) Measure1(i, now, croom); else Measure1(i, croom, now);
                float x = CROSS(c);
                if (row) { c.mw = now; c.mh = x; } else { c.mh = now; c.mw = x; }
                used -= was - now;
                if (x + X_BEFORE(c) + X_AFTER(c) > cross) cross = x + X_BEFORE(c) + X_AFTER(c);
            }
        }
    }

    /* the children that grow are measured in their shares of what is left,
       so that text in them wraps where it will; but they count with their
       content, and the shares are dealt out for good in the arrange, when
       the panel's own size is known.  (A row is not as wide as the room it
       was offered just because something in it would grow.) */
    if (grows) {
        std::vector<float> sizes;
        if (fin(main_room)) FlexSizes(main_room, sizes);
        for (size_t i = 0; i < kids.size(); i++) {
            AzChild &c = kids[i];
            if (c.hidden || c.absolute || !GROWS(c)) continue;
            float xroom = fin(cross_room) ? cross_room - X_BEFORE(c) - X_AFTER(c) : AZ_INF;
            float croom = room_for(OWN_CROSS(c), PCT_CROSS(c), cross_room, xroom);
            float mroom = fin(main_room) ? sizes[i] : AZ_INF;
            if (row) Measure1(i, mroom, croom); else Measure1(i, croom, mroom);
            float m = MAIN(c);
            float x = size_for(CROSS(c), false, PCT_CROSS(c), cross_room, xroom, MAX_CROSS(c), MIN_CROSS(c));
            if (row) { c.mw = m; c.mh = x; } else { c.mh = m; c.mw = x; }
            if (c.basis_auto && !fin(c.basis)) used -= c.auto_main;     /* counted above already */
            used += m;
            if (x + X_BEFORE(c) + X_AFTER(c) > cross) cross = x + X_BEFORE(c) + X_AFTER(c);
        }
    }
    return row ? Size(pos(used), pos(cross)) : Size(pos(cross), pos(used));
}

void AzPanel::ArrangeView(float w, float h)
{
    float main_size = row ? w : h, cross_size = row ? h : w;
    float gap = row ? gap_x : gap_y;
    /* The sizes along the main axis, now that the panel's own is known.
       (Kept apart from what the measure found: an arrange may come again
       without a measure, and nothing is measured from here, or a child
       that answered differently would have the layout run in circles.) */
    std::vector<float> mains(kids.size(), 0.0f), sizes;
    bool grows = false;
    int fills = -1;
    float fixed = 0;
    int n = 0, autos = 0;
    for (size_t i = 0; i < kids.size(); i++) {
        AzChild &c = kids[i];
        if (c.hidden || c.absolute) continue;
        if (n++ > 0) fixed += gap;
        fixed += M_BEFORE(c) + M_AFTER(c);
        if (GROWS(c)) {
            fixed += BASE(c);
            grows = true;
        } else {
            mains[i] = MAIN(c);
            fixed += mains[i];
            if (fills < 0 && FILL_MAIN(c) && !fin(OWN_MAIN(c))) fills = (int)i;
        }
        if (c.auto_m[row ? 0 : 1]) autos++;
        if (c.auto_m[row ? 2 : 3]) autos++;
    }
    if (fills >= 0 && main_size - fixed > 0.01f) {
        /* a child that fills the main axis takes what the others leave;
           one that would grow, coming after it, is left with its basis */
        float v = mains[fills] + (main_size - fixed);
        AzChild &f = kids[fills];
        if (fin(MAX_MAIN(f)) && v > MAX_MAIN(f)) v = MAX_MAIN(f) > mains[fills] ? MAX_MAIN(f) : mains[fills];
        mains[fills] = v;
        for (size_t i = 0; i < kids.size(); i++) {
            AzChild &c = kids[i];
            if (c.hidden || c.absolute || !GROWS(c)) continue;
            mains[i] = BASE(c);
        }
    } else if (grows) {
        /* the children that grow share it by weight */
        FlexSizes(main_size, sizes);
        for (size_t i = 0; i < kids.size(); i++)
            if (!kids[i].hidden && !kids[i].absolute && GROWS(kids[i])) mains[i] = sizes[i];
    }

    float used = 0;
    n = 0;
    for (size_t i = 0; i < kids.size(); i++) {
        AzChild &c = kids[i];
        if (c.hidden || c.absolute) continue;
        if (n++ > 0) used += gap;
        used += M_BEFORE(c) + M_AFTER(c) + mains[i];
    }
    float slack = main_size - used, at = 0, each_auto = 0, between = 0;
    if (autos > 0) each_auto = pos(slack) / autos;
    else if (justify == 3) { if (n > 1 && slack > 0) between = slack / (n - 1); }
    else at = along(justify == 1 ? 2 : justify == 2 ? 3 : 0) * slack;

    for (size_t i = 0; i < kids.size(); i++) {
        AzChild &c = kids[i];
        if (c.hidden || c.absolute) continue;
        at += M_BEFORE(c) + (c.auto_m[row ? 0 : 1] ? each_auto : 0);
        float xroom = cross_size - X_BEFORE(c) - X_AFTER(c);
        float xs = STRETCHES(c) ? pos(filled(xroom, MAX_CROSS(c), MIN_CROSS(c))) : CROSS(c);
        float free = xroom - xs, off;
        bool a0 = c.auto_m[row ? 1 : 0], a1 = c.auto_m[row ? 3 : 2];
        if (a0 && a1) off = pos(free) / 2;
        else if (a0) off = pos(free);
        else if (a1) off = 0;
        else off = along(G_CROSS(c) ? G_CROSS(c) : (align == 1 ? 2 : align == 2 ? 3 : 0)) * free;
        float m = mains[i], x = X_BEFORE(c) + off;
        if (row) els[i]->Arrange(Rect(at + ox, x + oy, pos(m), pos(xs)));
        else     els[i]->Arrange(Rect(x + ox, at + oy, pos(xs), pos(m)));
        at += m + M_AFTER(c) + (c.auto_m[row ? 2 : 3] ? each_auto : 0) + gap + between;
    }
}

/* ---- flow: a row that wraps ---- */

/* Puts the children on lines for a room; the width and height of each
   line (margins included). */
void AzPanel::Lines(float room, std::vector<float> &line_w, std::vector<float> &line_h)
{
    float x = 0, hmax = 0;
    int line = 0, on_line = 0;
    line_w.clear();
    line_h.clear();
    for (size_t i = 0; i < kids.size(); i++) {
        AzChild &c = kids[i];
        if (c.hidden || c.absolute) continue;
        float ow = c.mw + c.m[0] + c.m[2], oh = c.mh + c.m[1] + c.m[3];
        if (on_line > 0 && fin(room) && x + gap_x + ow > room + 0.001f) {
            line_w.push_back(x);
            line_h.push_back(hmax);
            line++;
            x = 0;
            hmax = 0;
            on_line = 0;
        }
        x += (on_line > 0 ? gap_x : 0) + ow;
        if (oh > hmax) hmax = oh;
        c.line = line;
        on_line++;
    }
    if (on_line > 0) {
        line_w.push_back(x);
        line_h.push_back(hmax);
    }
}

Size AzPanel::MeasureFlow(float aw, float ah)
{
    (void)ah;
    for (size_t i = 0; i < kids.size(); i++) {
        AzChild &c = kids[i];
        if (c.hidden || c.absolute) continue;
        float sw = fin(aw) ? aw - c.m[0] - c.m[2] : AZ_INF;
        Measure1(i, room_for(c.w, c.pct_w, aw, sw), AZ_INF);
        c.mw = size_for(c.mw, c.fill_w, c.pct_w, aw, sw, c.max_w, c.min_w);
    }
    std::vector<float> lw, lh;
    Lines(aw, lw, lh);
    float W = 0, H = 0;
    for (size_t k = 0; k < lw.size(); k++) {
        if (lw[k] > W) W = lw[k];
        H += lh[k] + (k > 0 ? gap_y : 0);
    }
    return Size(pos(W), pos(H));
}

void AzPanel::ArrangeFlow(float w, float h)
{
    (void)h;
    std::vector<float> lw, lh;
    Lines(w, lw, lh);
    std::vector<float> top(lw.size(), 0.0f);
    std::vector<int> count(lw.size(), 0);
    float y = 0;
    for (size_t k = 0; k < lw.size(); k++) {
        top[k] = y;
        y += lh[k] + gap_y;
    }
    for (size_t i = 0; i < kids.size(); i++)
        if (!kids[i].hidden && !kids[i].absolute && kids[i].line < (int)count.size()) count[kids[i].line]++;
    int line = -1;
    float x = 0, spread = 0;
    for (size_t i = 0; i < kids.size(); i++) {
        AzChild &c = kids[i];
        if (c.hidden || c.absolute || c.line >= (int)lw.size()) continue;
        if (c.line != line) {
            line = c.line;
            float slack = w - lw[line];
            x = justify == 1 ? slack / 2 : 0;
            spread = (justify == 3 && count[line] > 1 && slack > 0) ? slack / (count[line] - 1) : 0;
        } else {
            x += gap_x + spread;
        }
        float oh = c.mh + c.m[1] + c.m[3];
        float off = align == 1 ? (lh[line] - oh) / 2 : align == 2 ? lh[line] - oh : 0;
        els[i]->Arrange(Rect(x + c.m[0] + ox, top[line] + off + c.m[1] + oy, pos(c.mw), pos(c.mh)));
        x += c.mw + c.m[0] + c.m[2];
    }
}

/* ---- overlaid children: in the parent's box, outside its flow ---- */

void AzPanel::ArrangeOverlaid(float w, float h)
{
    /* the box is the element's, padding and all; the panel sits inside it */
    float bw = w + pad[0] + pad[2], bh = h + pad[1] + pad[3];
    /* an axis the child's gravity leaves open takes the parent's: a view's
       align and justify, the start for a stack or a flow */
    int ph = 1, pv = 1;
    if (mode == 1) {
        int j = justify == 1 ? 2 : justify == 2 ? 3 : 1, a = align == 1 ? 2 : align == 2 ? 3 : 1;
        ph = row ? j : a;
        pv = row ? a : j;
    }
    for (size_t i = 0; i < kids.size(); i++) {
        AzChild &c = kids[i];
        if (c.hidden || !c.absolute) continue;
        float m0 = c.m[0] + (fin(c.inset[0]) ? c.inset[0] * bw : 0);
        float m1 = c.m[1] + (fin(c.inset[1]) ? c.inset[1] * bh : 0);
        float m2 = c.m[2] + (fin(c.inset[2]) ? c.inset[2] * bw : 0);
        float m3 = c.m[3] + (fin(c.inset[3]) ? c.inset[3] * bh : 0);
        float sw = bw - m0 - m2, sh = bh - m1 - m3;
        float cw = size_for(c.mw, c.fill_w, c.pct_w, bw, sw, c.max_w, c.min_w);
        float ch = size_for(c.mh, c.fill_h, c.pct_h, bh, sh, c.max_h, c.min_h);
        float x = m0 + along(c.gh ? c.gh : ph) * (sw - cw) - pad[0];
        float y = m1 + along(c.gv ? c.gv : pv) * (sh - ch) - pad[1];
        els[i]->Arrange(Rect(x + ox, y + oy, pos(cw), pos(ch)));
    }
}

/* ---- */

void AzPanel::Forget(UIElement^ el)
{
    for (size_t i = 0; i < els.size(); i++) {
        if (els[i] != el) continue;
        els.erase(els.begin() + i);
        if (i < kids.size()) kids.erase(kids.begin() + i);
        InvalidateMeasure();
        return;
    }
}

/* The lists describe the panel's children one for one, or nothing is laid
   out: better a panel that shows nothing for a moment than a layout run
   over elements that are not its own. */
extern "C" void host_log(const char *msg);

bool AzPanel::InStep()
{
    static int s_said = 0;
    unsigned int have = Children->Size;
    if (els.size() == kids.size() && have == (unsigned int)els.size()) return true;
    if (s_said < 8) {
        char lb[120];
        s_said++;
        _snprintf(lb, sizeof(lb), "[azimuth] a panel is out of step: %u children, %u listed, %u described",
                  have, (unsigned)els.size(), (unsigned)kids.size());
        lb[sizeof(lb) - 1] = 0;
        host_log(lb);
    }
    return false;
}

Size AzPanel::MeasureOverride(Size avail)
{
    if (!InStep()) return Size(0, 0);
    g_az_overrides++;
    float aw = avail.Width, ah = avail.Height;
    /* its own padding comes off the room, and goes on what it asks for */
    float px = own_pad ? pad[0] + pad[2] : 0, py = own_pad ? pad[1] + pad[3] : 0;
    if (fin(aw)) aw = pos(aw - px);
    if (fin(ah)) ah = pos(ah - py);
    ResolveMins(aw, ah);
    Size want = mode == 1 ? MeasureView(aw, ah) : mode == 2 ? MeasureFlow(aw, ah) : MeasureStack(aw, ah);
    /* the overlaid children, in the box as far as it is known by now */
    for (size_t i = 0; i < kids.size(); i++) {
        AzChild &c = kids[i];
        if (c.hidden || !c.absolute) continue;
        float bw = (fin(aw) ? aw : want.Width) + pad[0] + pad[2];
        float bh = (fin(ah) ? ah : want.Height) + pad[1] + pad[3];
        float sw = bw - c.m[0] - c.m[2], sh = bh - c.m[1] - c.m[3];
        Measure1(i, fin(c.w) ? c.w : c.fill_w ? pos(sw) : fin(c.pct_w) ? pos(c.pct_w * bw) : pos(sw),
                    fin(c.h) ? c.h : c.fill_h ? pos(sh) : fin(c.pct_h) ? pos(c.pct_h * bh) : AZ_INF);
    }
    return Size(want.Width + px, want.Height + py);
}

Size AzPanel::ArrangeOverride(Size size)
{
    if (!InStep()) return size;
    g_az_arranges++;
    float w = size.Width, h = size.Height;
    ox = oy = 0;
    if (own_pad) {
        ox = pad[0];
        oy = pad[1];
        w = pos(w - pad[0] - pad[2]);
        h = pos(h - pad[1] - pad[3]);
    }
    ResolveMins(w, h);
    if (mode == 1) ArrangeView(w, h);
    else if (mode == 2) ArrangeFlow(w, h);
    else ArrangeStack(w, h);
    ArrangeOverlaid(w, h);
    return size;
}

/* ---- AzScrollContent ---- */

AzScrollContent::AzScrollContent()
{
    viewport = 0;
    page = -1;
    last_page = -1;
}

void AzScrollContent::Changed()
{
    InvalidateMeasure();
    float p = page < 0 ? -1 : page > 0 ? page : viewport;
    if (p != last_page) {
        last_page = p;
        HorizontalSnapPointsChanged(this, nullptr);
    }
}

Size AzScrollContent::MeasureOverride(Size avail)
{
    unsigned n = Children->Size;
    float W = 0, H = 0;
    float h = avail.Height;
    widths.resize(n);
    for (unsigned i = 0; i < n; i++) {
        UIElement^ el = Children->GetAt(i);
        float f = i < frac.size() ? frac[i] : std::numeric_limits<float>::quiet_NaN();
        float mf = i < min_frac.size() ? min_frac[i] : std::numeric_limits<float>::quiet_NaN();
        float w;
        g_az_measures++;
        if (fin(f) && viewport > 0) {
            w = f * viewport;
            el->Measure(Size(w, h));
        } else {
            el->Measure(Size(AZ_INF, h));
            w = el->DesiredSize.Width;
            if (fin(mf) && viewport > 0 && w < mf * viewport) {
                /* measured again in the room it is to have: what fills it
                   then has a width to fill */
                w = mf * viewport;
                el->Measure(Size(w, h));
            }
        }
        widths[i] = w;
        W += w;
        if (el->DesiredSize.Height > H) H = el->DesiredSize.Height;
    }
    return Size(W, H);
}

Size AzScrollContent::ArrangeOverride(Size size)
{
    unsigned n = Children->Size;
    float x = 0;
    for (unsigned i = 0; i < n; i++) {
        UIElement^ el = Children->GetAt(i);
        float w = i < widths.size() ? widths[i] : el->DesiredSize.Width;
        el->Arrange(Rect(x, 0, w, size.Height));
        x += w;
    }
    return size;
}

bool AzScrollContent::AreHorizontalSnapPointsRegular::get()
{
    return page >= 0;
}

bool AzScrollContent::AreVerticalSnapPointsRegular::get()
{
    return false;
}

Windows::Foundation::Collections::IVectorView<float>^ AzScrollContent::GetIrregularSnapPoints(
    Windows::UI::Xaml::Controls::Orientation, Windows::UI::Xaml::Controls::Primitives::SnapPointsAlignment)
{
    /* the children's edges */
    auto v = ref new Platform::Collections::Vector<float>();
    float x = 0;
    for (size_t i = 0; i < widths.size(); i++) {
        v->Append(x);
        x += widths[i];
    }
    return v->GetView();
}

float AzScrollContent::GetRegularSnapPoints(Windows::UI::Xaml::Controls::Orientation orientation,
                                            Windows::UI::Xaml::Controls::Primitives::SnapPointsAlignment,
                                            float *offset)
{
    if (offset) *offset = 0;
    if (orientation != Windows::UI::Xaml::Controls::Orientation::Horizontal) return 0;
    float p = page > 0 ? page : viewport;
    return p > 0 ? p : 0;
}
