#include "viewkind_map.h"
#include <string.h>

static const struct {
    const char *name;
    viewkind_t kind;
    int implemented;
} vk_table[] = {
    { "view",          VK_VIEW,           1 },
    { "text",          VK_TEXT,           1 },
    { "stack",         VK_STACK,          1 },
    { "image",         VK_IMAGE,          1 },
    { "list",          VK_LIST,           1 },
    { "scroll",        VK_SCROLL,         1 },
    { "hscroll",       VK_HSCROLL,        1 },
    { "flow",          VK_FLOW,           1 },
    { "navigator",     VK_NAVIGATOR,      1 },
    { "input",         VK_INPUT,          1 },
    { "sheet",         VK_SHEET,          1 },
    { "modal",         VK_MODAL,          1 },
    { "banner",        VK_BANNER,         1 },
    { "spinner",       VK_SPINNER,        1 },
    { "swipeFill",     VK_SWIPE_FILL,     0 },
    { "canvas",        VK_CANVAS,         0 },
    { "popover",       VK_POPOVER,        0 },
    { "systemOverlay", VK_SYSTEM_OVERLAY, 0 },
    { "player",        VK_PLAYER,         0 },
    { "lottie",        VK_LOTTIE,         0 },
    { "rive",          VK_RIVE,           0 },
    { "video",         VK_VIDEO,          0 },
    { "webframe",      VK_WEBFRAME,       0 },
    { "zoom",          VK_ZOOM,           0 },
    { "ring",          VK_RING,           0 },
    { "datePicker",    VK_DATE_PICKER,    0 },
    { "markup",        VK_MARKUP,         0 },
    { "slider",        VK_SLIDER,         0 },
    { "vector_anim",   VK_VECTOR_ANIM,    0 },
    { NULL, VK_UNKNOWN, 0 }
};

viewkind_t viewkind_from_string(const char *name)
{
    if (!name) return VK_UNKNOWN;
    for (int i = 0; vk_table[i].name; i++) {
        if (strcmp(vk_table[i].name, name) == 0)
            return vk_table[i].kind;
    }
    return VK_UNKNOWN;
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
