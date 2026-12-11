#include "msvc_compat.h"
#include "props.h"
#include <string.h>

static const char *float_props[] = {
    "opacity", "scrimOpacity", "width", "height", "minWidth", "maxWidth",
    "minHeight", "maxHeight", "radius", "radiusTopLeft", "radiusTopRight",
    "radiusBottomLeft", "radiusBottomRight", "fontSize", "lineHeight",
    "gap", "gapX", "gapY", "flex", "scale", "scaleX", "scaleY",
    "translateX", "translateY", "rotation", "elevation", "borderWidth",
    "hitSlop", "offset", "edgeInset", "sheetMaxHeight", "backdropBlur",
    NULL
};

static const char *rect_props[] = {
    "padding", "margin", "activePadding", "activeMargin",
    "rangeInsets", "scrollIndicatorInsets",
    NULL
};

static const char *color_props[] = {
    "color", "background", "activeBackground", "borderColor", "tint",
    "scrimColor", "navScrimColor", "handleColor", "placeholderColor",
    "focusBorderColor", "minTrackTint", "maxTrackTint", "thumbTint",
    "elevationColor", "bg", "bgBorder",
    NULL
};

static const char *int_props[] = {
    "fontWeight", "maxLines", "index", "first", "seq", "expandSeq",
    NULL
};

static const char *bool_props[] = {
    "hidden", "clip", "selectable", "multiline", "secure", "disabled",
    "passthrough", "announcePolite", "dismissible", "expanded",
    "handleHidden", "underSheets", "lineHeightExact", "includeFontPadding",
    "handleOverlay", "sheetClip", "scrim",
    NULL
};

static int in_list(const char *name, const char **list)
{
    for (int i = 0; list[i]; i++) {
        if (strcmp(name, list[i]) == 0) return 1;
    }
    return 0;
}

int prop_is_float(const char *name) { return in_list(name, float_props); }
int prop_is_rect(const char *name)  { return in_list(name, rect_props); }
int prop_is_color(const char *name) { return in_list(name, color_props); }
int prop_is_int(const char *name)   { return in_list(name, int_props); }
int prop_is_bool(const char *name)  { return in_list(name, bool_props); }

prop_type_t prop_classify(const char *prop_name)
{
    if (!prop_name) return PROP_NONE;
    if (prop_is_float(prop_name)) return PROP_FLOAT;
    if (prop_is_rect(prop_name))  return PROP_RECT;
    if (prop_is_color(prop_name)) return PROP_COLOR;
    if (prop_is_int(prop_name))   return PROP_INT;
    if (prop_is_bool(prop_name))  return PROP_BOOL;
    return PROP_STRING;
}
