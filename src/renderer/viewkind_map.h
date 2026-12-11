#pragma once

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    PVK_UNKNOWN = 0,
    PVK_VIEW,
    PVK_TEXT,
    PVK_STACK,
    PVK_IMAGE,
    PVK_LIST,
    PVK_SCROLL,
    PVK_HSCROLL,
    PVK_FLOW,
    PVK_NAVIGATOR,
    PVK_INPUT,
    PVK_SHEET,
    PVK_MODAL,
    PVK_BANNER,
    PVK_SPINNER,
    PVK_SWIPE_FILL,
    PVK_CANVAS,
    PVK_POPOVER,
    PVK_SYSTEM_OVERLAY,
    PVK_PLAYER,
    PVK_LOTTIE,
    PVK_RIVE,
    PVK_VIDEO,
    PVK_WEBFRAME,
    PVK_ZOOM,
    PVK_RING,
    PVK_DATE_PICKER,
    PVK_MARKUP,
    PVK_SLIDER,
    PVK_VECTOR_ANIM,
    PVK_COUNT
} viewkind_t;

viewkind_t viewkind_from_string(const char *name);
const char *viewkind_to_string(viewkind_t kind);
int viewkind_is_implemented(viewkind_t kind);

#ifdef __cplusplus
}
#endif
