/*
 * azimuth.h — Azimuth, the WP8.1 XAML renderer for the guest's view tree.
 *
 * Walks the ViewNode tree (view_tree.h) and creates/updates WP8.1 XAML
 * controls. Hooks up input events (text change, press, submit) to send
 * view event frames back to the guest via host_input_events.h.
 * (Discord's own Android counterpart is called Leyline.)
 */
#ifndef AZIMUTH_H
#define AZIMUTH_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/*
 * Initialize Azimuth. On WP8.1, root_panel is a pointer to
 * the Panel^ that serves as the root container. On dev builds (no XAML),
 * pass NULL — the renderer becomes a no-op.
 */
void azimuth_init(void *root_panel);

/* Write the screen and the tree behind it to the app's folder now (the
   camera button).  UI thread. */
void azimuth_snapshot_now(void);

/*
 * Re-render the XAML tree from the current view_tree state.
 * Call this after view_tree_apply_ops() to sync the XAML UI.
 *
 * The renderer diffs the view tree against its internal element map
 * and creates/updates/removes XAML elements as needed.
 */
void azimuth_update(void);

/*
 * The motion engine wrote to some views (view_tree_motion_write): apply
 * just those values to their elements, without a render pass. Any thread.
 */
void azimuth_motion_update(void);

/*
 * Nonzero while nothing the motion engine has moved lately can be seen
 * (every view it writes to is under a hidden one): the host then steps the
 * engine a few times a second, not once a frame. Any thread.
 */
int azimuth_motion_unseen(void);

/* A track from the motion engine (an animation it hands to the platform):
   count values 8.33 ms apart for one channel of a view, given at emit_ms on
   the clock of QueryPerformanceCounter.  It runs as a storyboard; a write
   to the same channel cancels it, and tracks that keep the engine's time
   are put back when its clock falls behind.  Any thread. */
void azimuth_motion_track(int32_t view, int prop, int flags, const float *samples, int count, double emit_ms);
void azimuth_motion_track_cancel(int32_t view, int prop);
void azimuth_motion_tracks_rewind(float ms);

/* The motion engine's portal placements (key, x, y, w, h, radius, visible;
   n of them).  Any thread. */
void azimuth_portal_placements(const int32_t *words, int32_t n);

/*
 * The guest's theme is dark (1) or light (0): the page behind its views,
 * the status bar and text without a colour of its own follow. Any thread.
 */
void azimuth_set_theme(int dark);

/*
 * A setting that changes the look (typeface, accent colour) was changed:
 * re-apply every element's props. Any thread.
 */
void azimuth_restyle(void);

/*
 * Tear down Azimuth and release all elements.
 */
void azimuth_shutdown(void);

#ifdef __cplusplus
}
#endif

#endif /* AZIMUTH_H */
