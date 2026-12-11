#include "msvc_compat.h"
#include "viewkind_map.h"
#include <string.h>

static const struct {
    const char *name;
    viewkind_t kind;
    int implemented;
} vk_table[] = {
    { "view",          PVK_VIEW,           1 },
    { "text",          PVK_TEXT,           1 },
    { "stack",         PVK_STACK,          1 },
    { "image",         PVK_IMAGE,          1 },
    { "list",          PVK_LIST,           1 },
    { "scroll",        PVK_SCROLL,         1 },
    { "hscroll",       PVK_HSCROLL,        1 },
    { "flow",          PVK_FLOW,           1 },
    { "navigator",     PVK_NAVIGATOR,      1 },
    { "input",         PVK_INPUT,          1 },
    { "sheet",         PVK_SHEET,          1 },
    { "modal",         PVK_MODAL,          1 },
    { "banner",        PVK_BANNER,         1 },
    { "spinner",       PVK_SPINNER,        1 },
    { "swipeFill",     PVK_SWIPE_FILL,     0 },
    { "canvas",        PVK_CANVAS,         0 },
    { "popover",       PVK_POPOVER,        0 },
    { "systemOverlay", PVK_SYSTEM_OVERLAY, 0 },
    { "player",        PVK_PLAYER,         0 },
    { "lottie",        PVK_LOTTIE,         0 },
    { "rive",          PVK_RIVE,           0 },
    { "video",         PVK_VIDEO,          0 },
    { "webframe",      PVK_WEBFRAME,       0 },
    { "zoom",          PVK_ZOOM,           0 },
    { "ring",          PVK_RING,           0 },
    { "datePicker",    PVK_DATE_PICKER,    0 },
    { "markup",        PVK_MARKUP,         0 },
    { "slider",        PVK_SLIDER,         0 },
    { "vector_anim",   PVK_VECTOR_ANIM,    0 },
    { NULL, PVK_UNKNOWN, 0 }
};

viewkind_t viewkind_from_string(const char *name)
{
    if (!name) return PVK_UNKNOWN;
    for (int i = 0; vk_table[i].name; i++) {
        if (strcmp(vk_table[i].name, name) == 0)
            return vk_table[i].kind;
    }
    return PVK_UNKNOWN;
}

const char *viewkind_to_string(viewkind_t kind)
{
    for (int i = 0; vk_table[i].name; i++) {
        if (vk_table[i].kind == kind)
            return vk_table[i].name;
    }
    return "unknown";
}

int viewkind_is_implemented(viewkind_t kind)
{
    for (int i = 0; vk_table[i].name; i++) {
        if (vk_table[i].kind == kind)
            return vk_table[i].implemented;
    }
    return 0;
}
