/*
 * wp_audio.h — the phone's microphone and speaker, as plain PCM.
 *
 * One capture stream and one render stream, each mono 16-bit at a rate of
 * the caller's choosing, in blocks of 10 ms: what a voice engine and a
 * voice-message recorder both want.  The phone itself only ever offers its
 * mixer's own format; the conversion is done here.
 */
#ifndef WP_AUDIO_H
#define WP_AUDIO_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* What the streams are for: a call (the phone treats the stream as a call's
 * audio: the earpiece, and priority over other sound) or anything else
 * (recording a voice message, playing one: the loudspeaker). */
#define WP_AUDIO_MEDIA  0
#define WP_AUDIO_CALL   1

/* One block from the microphone: `frames` samples (rate / 100 of them).
 * Called on the capture thread. */
typedef void (*wp_audio_capture_cb)(const int16_t *pcm, int frames, void *ctx);

/* The speaker wants one block: fill `frames` samples (rate / 100) and
 * return 1, or return 0 for silence.  Called on the render thread. */
typedef int (*wp_audio_render_cb)(int16_t *pcm, int frames, void *ctx);

/* Start capturing at `rate` Hz (8000..48000).  0 on success.  A capture
 * that is already running is stopped first.  Not from the UI thread: it
 * waits for the device to open. */
int  wp_audio_capture_start(int rate, int purpose, wp_audio_capture_cb cb, void *ctx);
void wp_audio_capture_stop(void);

/* The same for the speaker. */
int  wp_audio_render_start(int rate, int purpose, wp_audio_render_cb cb, void *ctx);
void wp_audio_render_stop(void);

/* Both off: the app is being suspended. */
void wp_audio_stop_all(void);

#ifdef __cplusplus
}
#endif

#endif /* WP_AUDIO_H */
