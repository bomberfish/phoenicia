#ifndef TEXT_TUI_H
#define TEXT_TUI_H

#include <stddef.h>
#include <stdint.h>

/* Render the current view tree to the terminal as a text UI.
 * Returns the number of text nodes rendered. */
int text_tui_render(void);

/* Render only the text content (chat messages, labels) to stdout.
 * Walks the tree and prints text nodes with minimal decoration. */
int text_tui_render_text_only(void);

#endif /* TEXT_TUI_H */
