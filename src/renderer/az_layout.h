/*
 * az_layout.h — Azimuth's own layout panel.
 *
 * Leyline lays its views out by rules of its own (three Android view
 * groups: a LinearLayout for "view", a FrameLayout for "stack", a wrapping
 * group for "flow"), and they are not XAML's: a child without a size is as
 * large as its content and sits at the start, where a Grid or a StackPanel
 * would stretch it or centre it; "fill" takes what is left; overlaid
 * ("absolute") children are placed in the parent's box and take no room;
 * margins may be negative; nothing is clipped.  AzPanel does it Leyline's
 * way.  The rules are written out, with their sources in the decompiled
 * host, in the project's notes on Leyline's layout.
 *
 * A panel knows its children only by position: kids[i] describes the i-th
 * child element.  The renderer fills in kids and els and calls Changed().
 * Nothing here asks XAML for a property: what a child wants is plain data,
 * which is also why laying out costs no calls beyond Measure and Arrange.
 */
#pragma once

#include <vector>

namespace Phoenicia {

struct AzChild {
    /* what the node asks for (dp; NaN where it asks for nothing) */
    float w, h;             /* a size of its own: the element has it as Width/Height */
    float pct_w, pct_h;     /* a fraction of the parent's inner size */
    bool  fill_w, fill_h;
    float min_w, min_h, max_w, max_h;
    /* a minimum given as a fraction of the parent's inner size ("33.333%"),
       and the minimum of its own (a number) that min_w and min_h are made
       from at each measure */
    float min_pct_w, min_pct_h, min_own_w, min_own_h;
    float m[4];             /* margin: left, top, right, bottom */
    bool  auto_m[4];        /* marginAuto */
    float inset[4];         /* insetPct: fractions of the box, for an overlaid child */
    float flex;             /* grow weight; 0: none */
    float basis;            /* flexBasis, a number */
    bool  basis_auto;       /* flexBasis "auto": what it grows from is its content */
    float auto_main;        /* that content size along the main axis, once measured */
    bool  shrink;
    unsigned char gh, gv;   /* gravity on each axis: 0 none, 1 start, 2 centre, 3 end */
    bool  absolute, hidden;
    unsigned char kind;     /* 1: a text (its measures are timed apart; az_layout.cpp) */
    /* what the last measure gave it */
    float mw, mh;
    int   line;             /* flow: the line it is on */
};

ref class AzPanel sealed : public Windows::UI::Xaml::Controls::Panel {
internal:
    AzPanel();

    int   mode;             /* 0 stack, 1 view, 2 flow */
    bool  row;              /* view: children side by side */
    int   justify;          /* main axis: 0 start, 1 centre, 2 end, 3 between */
    int   align;            /* cross axis: 0 start, 1 centre, 2 end, 3 stretch */
    float gap_x, gap_y;
    float pad[4];           /* the padding around the children: overlaid children
                               are placed in the box outside it */
    bool  own_pad;          /* the panel keeps that padding itself (it is the
                               view's whole element); else a Border around it does */
    std::vector<AzChild> kids;
    std::vector<Windows::UI::Xaml::UIElement^> els;

    /* The renderer changed kids or the fields above. */
    void Changed() { InvalidateMeasure(); }

    /* An element was taken out of the panel's Children by someone other
       than the layout that fills kids and els (a node moved to another
       parent, or deleted, before this panel's own node was laid out
       again): it must leave the lists too.  The panel measures and
       arranges what is in els, and an element that is another panel's
       child by now, or nobody's, must not be laid out from here. */
    void Forget(Windows::UI::Xaml::UIElement^ el);

protected:
    virtual Windows::Foundation::Size MeasureOverride(Windows::Foundation::Size avail) override;
    virtual Windows::Foundation::Size ArrangeOverride(Windows::Foundation::Size size) override;

private:
    float ox, oy;           /* where the children's box begins in the panel (an arrange) */
    bool InStep();
    void ResolveMins(float bw, float bh);
    void Measure1(size_t i, float w, float h);
    Windows::Foundation::Size MeasureStack(float aw, float ah);
    Windows::Foundation::Size MeasureView(float aw, float ah);
    Windows::Foundation::Size MeasureFlow(float aw, float ah);
    void ArrangeStack(float w, float h);
    void ArrangeView(float w, float h);
    void ArrangeFlow(float w, float h);
    void ArrangeOverlaid(float w, float h);
    void FlexSizes(float main_room, std::vector<float> &sizes);
    void Lines(float room, std::vector<float> &line_w, std::vector<float> &line_h);
};

/* What a horizontal scroll holds: its children side by side, each measured
 * in the room it asks for.  A ScrollViewer that scrolls sideways offers its
 * content all the width there is, so a child that is "fill", "N%" wide or
 * at least "N%" wide (a tab bar at least as wide as the scroll) would have
 * nothing to take its share of: the share is of the scroll's viewport,
 * which the renderer keeps here.
 *
 * It is also where the ScrollViewer finds its snap points, a page apart
 * (Leyline's paging: a page is the viewport's width, or pageStep). */
ref class AzScrollContent sealed : public Windows::UI::Xaml::Controls::Panel,
                                   public Windows::UI::Xaml::Controls::Primitives::IScrollSnapPointsInfo {
internal:
    AzScrollContent();

    float viewport;                 /* the scroll's width; 0 not known yet */
    float page;                     /* paging: the page width (0: the viewport); <0: no paging */
    std::vector<float> frac;        /* each child's width as a fraction of the viewport, or NaN */
    std::vector<float> min_frac;    /* each child's least width so, or NaN */

    void Changed();

public:
    virtual property bool AreHorizontalSnapPointsRegular { bool get(); }
    virtual property bool AreVerticalSnapPointsRegular { bool get(); }
    virtual Windows::Foundation::Collections::IVectorView<float>^ GetIrregularSnapPoints(
        Windows::UI::Xaml::Controls::Orientation orientation,
        Windows::UI::Xaml::Controls::Primitives::SnapPointsAlignment alignment);
    virtual float GetRegularSnapPoints(Windows::UI::Xaml::Controls::Orientation orientation,
                                       Windows::UI::Xaml::Controls::Primitives::SnapPointsAlignment alignment,
                                       float *offset);
    virtual event Windows::Foundation::EventHandler<Platform::Object^>^ HorizontalSnapPointsChanged;
    virtual event Windows::Foundation::EventHandler<Platform::Object^>^ VerticalSnapPointsChanged;

protected:
    virtual Windows::Foundation::Size MeasureOverride(Windows::Foundation::Size avail) override;
    virtual Windows::Foundation::Size ArrangeOverride(Windows::Foundation::Size size) override;

private:
    std::vector<float> widths;      /* what the last measure gave each child */
    float last_page;
};

}
