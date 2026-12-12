/*
 * guest_schema.h — Phoenix prop name table (C89 compatible).
 *
 * 1006 positional u16 keys: 855 from sunbird + 151 build-359201 extras.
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
    /* Build 359201 appends these 151 keys to the sunbird table
       (from the Android host's own table, ph/q2 in the APK). */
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
    "focusWithoutKeyboard",
    "textRounding",
    "fitFontSize",
    "disableTextTracks",
    "spaceWidth",
    "accessibilityTapUnmarked",
    "inkCentred",
    "linkPressLook",
    "linkHoldless",
    "inTree",
    "passBack",
    "popoverLayer",
    "inLayer",
    "caretBottom",
    "stickyHeader",
    "thumbImage",
    "thumbPressedSize",
    "bgHeight",
    "bgLabelScale",
    "borderOffGrid",
    "gridOrigin",
    "statusBarSystem",
    "stopInBackground",
    "onTint",
    "flips",
    "linkBackdrop",
    "linkInBackdrop",
    "accessibilityLeads",
    "keepScreenFocus",
    "drawDistance",
    "resourceDensity",
    "accessibilityNoStop",
    "runsUnderKeyboard",
    "minHeightHold",
    "opensAtMinHeight",
    "corners",
    "sharedPresenter",
    "unraisedLines",
    "drawOffsetY",
    "bgBand",
    "rise",
    "chatInput",
    "focusHidesKeyboard",
    "endAt",
    "accessibilityItem",
    "rowActionsOmit",
    "oblique",
    "emoji",
    "textGradientWidth",
    "gradientWidth",
    "swipeShape",
    "disableFullscreenUi",
    "spaceRoundUp",
    "viewRoundUp",
    "strut",
    "accessibilityTraversalAfter",
    "accessibilityTraversalBefore",
    "hintedCode",
    "textEmoji",
    "hintedSize",
    "unitSpace",
    "bgLineStart",
    "fetched",
    "voiceOverLeads",
    "voiceOverFocusLead",
    "fontless",
    "advanceLine",
    "boxRounding",
    "firstItemOffset",
    "footerRows",
    "anchorInset",
    "nativeFrame",
    "decelerate",
    "keyboardFocusable",
    "voiceOverRanks",
    "voiceOverRank",
    "nativeStroke",
    "revealEndInset",
    "marker",
    "nestedLongPress",
    "voiceOverTrails",
    "accessibilityDisabledNoClick",
    "splitContent",
    "runsUnderNavBar",
    "keyboardFocusTarget",
    "androidResourceName",
    "notKeyboardFocusable",
    "horizontalScrollIndicator",
    "backgroundInsetY",
    "bgYyTextFill",
    "drawer",
    "dismissShare",
    "offsetKey",
    "sheetMarginInScroll",
    "edgeShare",
    "edgesOver",
    "errorOnFailedEnd",
    "inkLineBreaks",
    "edgeEndInset",
    "releaseHold",
    "estimated",
    "accessibilityClipsBounds",
    "noCache",
    "estimatedHeight",
    "engaged",
    "grayscale",
    "surfaceView",
    "progressInterval",
    "accessibilityMessageReading",
    "accessibilityTextElement",
    "rowUnder",
    "sheetFooterRidesKeyboard",
    "controlTap",
    "drawnMark",
    "markdownPreviewEnabled",
    "exitRevive",
    "replyKeyboard",
    "replyKeyboardTop",
    "overScrollIfContentScrolls",
    "decelerationRate",
    "refreshTint",
    "linkStaticText",
    "scrollOffsetJump",
    "actionSheet",
    "cancelLabel",
    "screenAnimation",
    "fitRoom",
    "edgeCover",
    "pinnedEditor",
    "pageInterval",
    "quietTextChanges",
    "wrapAround",
    "wrapText",
    "lines",
    "nativeFade",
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
