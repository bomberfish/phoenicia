/*
 * guest_schema.h — Phoenix prop name table (C89 compatible).
 *
 * 871 positional u16 keys: 855 from sunbird + 16 build-357200 extras.
 * Props are positional — index IS the key. Never reorder.
 */
#ifndef GUEST_SCHEMA_H
#define GUEST_SCHEMA_H

#include <stdint.h>
#include <string.h>

#ifdef __cplusplus
extern "C" {
#endif

static const char *const g_guest_prop_names[] = {
#include "guest_prop_names.inc"
    /* Build 357200 appends these 16 keys to the sunbird table. */
    "measureFontPadding",
    "topBarShown",
    "expandedRest",
    "scrollOffsetLayout",
    "roundEachLine",
    "sheetKeyboardCovers",
    "firstTop",
    "user",
    "closeAtOnce",
    "borderCurve",
    "openSpring",
    "below",
    "linkLongPressEnd",
    "sheetOpenAtLayout",
    "drawLineHeight",
    "uiFontMetrics",
};

#define GUEST_PROP_COUNT (sizeof(g_guest_prop_names) / sizeof(g_guest_prop_names[0]))

/* Reverse lookup: name → u16 key. Returns -1 if not found. */
static int guest_prop_key(const char *name)
{
    uint16_t i;
    for (i = 0; i < (uint16_t)GUEST_PROP_COUNT; i++) {
        if (strcmp(g_guest_prop_names[i], name) == 0)
            return (int)i;
    }
    return -1;
}

/* Forward lookup: u16 key → name. Returns NULL if out of range. */
static const char *guest_prop_name(uint16_t key)
{
    if (key >= GUEST_PROP_COUNT) return NULL;
    return g_guest_prop_names[key];
}

#ifdef __cplusplus
}
#endif

#endif /* GUEST_SCHEMA_H */
