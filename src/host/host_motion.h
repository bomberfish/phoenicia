/*
 * host_motion.h — Drives the guest's own motion engine.
 *
 * Discord animates natively: views carry worklet programs, MOTION ops are
 * commands, and an engine inside the guest libraries turns them into
 * per-frame writes (view, channel, value).  On Android, Leyline's
 * oh/b0.java owns that engine through the MotionNative JNI exports of
 * liblibdiscord_wasm_host.so; this is the same driver for Phoenicia.
 */
#ifndef HOST_MOTION_H
#define HOST_MOTION_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Start collecting what the view tree has for the engine.  Call before
 * the guest starts, so that nothing it sends early is missed. */
void host_motion_install(void);

/* Create the engine.  host_lib is the loaded liblibdiscord_wasm_host.so.
 * Call on the host thread once the guest has started.  Returns 0 if the
 * engine is up; otherwise the tree stops collecting. */
int host_motion_start(void *host_lib);

/* One frame: hand the engine what the tree queued for it, step it, store
 * its writes in the view tree and send its events to the guest.  Call on
 * the host thread every tick; it does nothing while the engine is idle. */
void host_motion_frame(void);

/* A view's size in dp, which the engine needs for scales.  Any thread. */
void host_motion_size(int32_t view, float w_dp, float h_dp);

/* A drag on a view with a panWorklet: state 1 began, 2 changed, 3 ended,
 * 4 cancelled; f is nativePanAt's eleven floats (travel x, y in dp,
 * velocity x, y in dp/s, the down point in the view and in the window, the
 * travel used up before the drag began, the move count or NaN).  Any thread. */
void host_motion_pan(int32_t view, int state, const float f[11]);

/* An input of the engine's (nativeSystem), as Leyline feeds them; key is 0
 * where the kind has none.  The kinds used here:
 *    3, 4   how far a scrolling view is scrolled, sideways and down, in dp
 *           from the start of its content; key is the view.  Views whose
 *           viewMotion follows a scroll (a header that tucks away as its
 *           list moves) read it.
 * Any thread; the engine runs a frame for it. */
void host_motion_system(int kind, int32_t key, float value);

void host_motion_stop(void);

#ifdef __cplusplus
}
#endif

#endif /* HOST_MOTION_H */
