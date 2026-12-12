/*
 * wp_clipboard.h — the phone's clipboard, for the guest's Clipboard module.
 */
#ifndef WP_CLIPBOARD_H
#define WP_CLIPBOARD_H

#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Put UTF-8 text on the clipboard.  Any thread; the work is done on the UI
 * thread, and what came of it goes to the log. */
void wp_clipboard_set_text(const char *utf8, size_t len);

#ifdef __cplusplus
}
#endif

#endif /* WP_CLIPBOARD_H */
