/*
 * wp_voiceplay.h — playing a voice message.
 *
 * A voice message is Ogg/Opus, which the phone's media player does not
 * know.  The guest's media engine turns one into a WAV file (the caller's
 * decode function does that), and the phone's player plays the WAV.  One
 * message at a time.
 */
#ifndef WP_VOICEPLAY_H
#define WP_VOICEPLAY_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* state: "playing" (also every 200 ms while it plays), "paused",
 * "stopped", "ended", "error" (reason says why, or is NULL).  UI thread. */
typedef void (*wp_voiceplay_event_cb)(const char *id, const char *state, int position_ms,
                                      int duration_ms, const char *reason);

/* Ogg/Opus bytes to a WAV file named by its place in the app's local
 * folder ("guest\\cache\\..."); nonzero if it was made.  Called on a
 * worker thread. */
typedef int (*wp_voiceplay_decode_cb)(const uint8_t *ogg, size_t len, int number);

void wp_voiceplay_init(wp_voiceplay_event_cb on_event, wp_voiceplay_decode_cb decode);

/* source: a MediaPicker handle or an http(s) URL.  position_ms < 0: from
 * where it is (the start, for a new one).  The same id again resumes.
 * wav_local is where decode's file number N is, relative to the local
 * folder, with %d for N.  Any thread. */
void wp_voiceplay_start(const char *id, const char *source, int position_ms, const char *wav_local);
void wp_voiceplay_pause(const char *id);
void wp_voiceplay_seek(const char *id, int position_ms);
void wp_voiceplay_stop(const char *id);

#ifdef __cplusplus
}
#endif

#endif /* WP_VOICEPLAY_H */
