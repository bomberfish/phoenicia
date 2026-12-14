/*
 * settings.h — Phoenicia's own settings (not Discord's).
 *
 * Kept in the app's LocalSettings and shown on a page of their own, which
 * opens from the "Phoenicia Settings" row at the top of Discord's settings.
 */
#ifndef PHOENICIA_SETTINGS_H
#define PHOENICIA_SETTINGS_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* 1: text is set in Discord's typeface, gg sans; 0: in the phone's own,
 * Segoe WP (the default).  The page shows it the other way round, as a
 * "System font" switch that is on by default. */
int phx_setting_discord_font(void);

/* 1: the phone's accent colour stands in for Discord's blurple (the
 * default); 0: blurple. */
int phx_setting_phone_accent(void);

/* 1: an emoji the guest draws as a picture is drawn with the phone's own
 * emoji font where that has it (the default), Discord's Twemoji picture
 * otherwise; 0: always the Twemoji picture. */
int phx_setting_system_emoji(void);

/* 0: profile pictures are round whatever the corner setting says (the
 * default); 1: they take the corner setting like everything else, and
 * avatar decorations, which are drawn for a round picture, are left out
 * where that makes the pictures less than round. */
int phx_setting_avatars_follow(void);

/* 1: the gift button of the message box (the view with the test id
 * "composer.gift") is not shown.  Off by default. */
int phx_setting_no_gift(void);

/* 1: the guest's voice engine is started with the app (host_voice.c); 0:
 * it is left alone and the Voice module answers nothing (the default).
 * Read at launch; a change is for the next one. */
int phx_setting_voice(void);

/* Video through OpenGL (ANGLE), untested; read once. */
int phx_setting_egl(void);

/* A link to open outside the app: a web link is copied to the clipboard
 * (the default) or sent to the phone's browser ("Open links in the
 * browser"); any other kind goes to the phone.  Any thread; UTF-8. */
void phx_open_link(const char *utf8);

/* A line of text shown over the page for a couple of seconds.  Any thread. */
void phx_notice(const char *utf8);

/* How round corners are: 0 less than Discord draws them, 1 as Discord
 * draws them, 2 more, 3 not at all (the default). */
int phx_setting_rounding(void);

/* The phone's accent colour, ARGB. */
uint32_t phx_accent_argb(void);

/* Read the settings.  page is the Page^, overlay the Panel^ the settings
 * view is shown in.  UI thread. */
void phx_settings_attach(void *page, void *overlay);

/* Change the two settings (as the switches on the page do).  Any thread. */
void phx_settings_set(int discord_font, int phone_accent);

/* Open the settings view.  Any thread. */
void phx_settings_open(void);

/* The back button: closes the settings view if it is open (returns 1). */
int phx_settings_back(void);

#ifdef __cplusplus
}
#endif

#endif /* PHOENICIA_SETTINGS_H */
