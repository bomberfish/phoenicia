#pragma once

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    VK_UNKNOWN = 0,
    VK_VIEW,
    VK_TEXT,
    VK_STACK,
    VK_IMAGE,
    VK_LIST,
    VK_SCROLL,
    VK_HSCROLL,
    VK_FLOW,
    VK_NAVIGATOR,
    VK_INPUT,
    VK_SHEET,
    VK_MODAL,
    VK_BANNER,
    VK_SPINNER,
    VK_SWIPE_FILL,
    VK_CANVAS,
    VK_POPOVER,
    VK_SYSTEM_OVERLAY,
    VK_PLAYER,
    VK_LOTTIE,
    VK_RIVE,
    VK_VIDEO,
    VK_WEBFRAME,
    VK_ZOOM,
    VK_RING,
    VK_DATE_PICKER,
    VK_MARKUP,
    VK_SLIDER,
    VK_VECTOR_ANIM,
    VK_COUNT
} viewkind_t;

viewkind_t viewkind_from_string(const char *name);
const char *viewkind_to_string(viewkind_t kind);
int viewkind_is_implemented(viewkind_t kind);

#ifdef __cplusplus
}
#endif
