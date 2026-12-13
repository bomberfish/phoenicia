/*
 * wp_toast.h — the phone's toasts and the tile's badge.
 *
 * A toast is two lines of text and one string, which comes back as the
 * launch argument when it is tapped (App::OnLaunched).  It also stays in
 * the phone's action centre until tapped or taken back.
 */
#ifndef WP_TOAST_H
#define WP_TOAST_H

#ifdef __cplusplus
extern "C" {
#endif

/* Show a toast.  tag names it for wp_toast_remove (any length: it is
 * shortened here to what the phone takes); launch may be NULL.  UTF-8.
 * Any thread. */
void wp_toast_show(const char *tag, const char *title, const char *body, const char *launch);

/* Take a toast back from the action centre; NULL for all of this app's. */
void wp_toast_remove(const char *tag);

/* The number on the app's tile; 0 for none. */
void wp_badge(int count);

#ifdef __cplusplus
}
#endif

#endif /* WP_TOAST_H */
