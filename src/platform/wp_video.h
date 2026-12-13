/*
 * wp_video.h - the phone's hardware H.264 decoder, for borg_mediacodec.
 *
 * Media Foundation's H.264 decoder given a D3D11 device decodes on the
 * phone's video hardware (about 5 ms of CPU a 720p frame on a Lumia 1020,
 * against 55 ms without the device).  Its frames are GPU textures in the
 * chip's own layout ("420O"); the video processor turns them into NV12, and
 * only when someone needs the pixels on the CPU are they read back.
 *
 * Not thread-safe per decoder: one thread at a time feeds and takes.
 */
#ifndef WP_VIDEO_H
#define WP_VIDEO_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct WpVideoDec WpVideoDec;

/* A decoded frame.  `cookie` is what came in with its access unit.
   `width`/`height` are the coded size (macroblock-aligned), `crop_*` the
   picture inside it (right/bottom inclusive, as Android has them).  With
   CPU output, `nv12` holds Y then interleaved UV, `stride` bytes a row,
   the UV plane starting `stride * slice_height` in. */
typedef struct WpVideoFrame {
    uint64_t cookie;
    int width, height;
    int crop_left, crop_top, crop_right, crop_bottom;
    int stride, slice_height;
    uint8_t *nv12;            /* CPU output only; owned by the decoder until the frame is released */
    size_t nv12_size;
    void *gpu;                /* the decoder's sample (an IMFSample), for presenting */
} WpVideoFrame;

/* An H.264 decoder for pictures of about w x h.  cpu_output: frames are
   wanted as NV12 bytes (Android's ByteBuffer mode); otherwise they stay on
   the GPU.  NULL if there is no decoder. */
WpVideoDec *wp_video_dec_open(int w, int h, int cpu_output);

/* One whole Annex-B access unit.  Decoded frames, if any, are queued for
   wp_video_dec_take.  0 on success, negative on a decoder error. */
int  wp_video_dec_feed(WpVideoDec *d, const uint8_t *au, size_t len, uint64_t cookie);

/* The next decoded frame, in order: 1 and *f filled, or 0 if none.  The
   frame is the caller's until wp_video_dec_release. */
int  wp_video_dec_take(WpVideoDec *d, WpVideoFrame *f);
void wp_video_dec_release(WpVideoDec *d, WpVideoFrame *f);

/* How many frames came out and how much they cost, for the log. */
void wp_video_dec_close(WpVideoDec *d);

/* A view: decoded GPU frames shown in a XAML SwapChainPanel.  Counted:
   made with one reference; wp_video_view_release drops one. */
typedef struct WpVideoView WpVideoView;
WpVideoView *wp_video_view_new(void);
void wp_video_view_retain(WpVideoView *v);
void wp_video_view_release(WpVideoView *v);
/* UI thread: give the panel (its IUnknown) a swap chain, or take it off. */
int  wp_video_view_attach(WpVideoView *v, void *panel_unknown);
void wp_video_view_detach(WpVideoView *v, void *panel_unknown);

/* The UI thread: the view's panel is in the visual tree, or not (then it
   is not drawn into). */
void wp_video_view_shown(WpVideoView *v, int shown);

/* For EGL (untested): BGRA textures on the decoder's device shared with
   ANGLE's by a share handle; a decoded frame converted into one; one
   presented into a view.  A frame can be held past its release. */
typedef struct WpShared WpShared;
WpShared *wp_video_shared_new(int w, int h, void **share);
void wp_video_shared_free(WpShared *s);
void wp_video_shared_size(const WpShared *s, int *w, int *h);
int  wp_video_frame_to_shared(const WpVideoFrame *f, WpShared *s);
int  wp_video_view_present_shared(WpVideoView *v, WpShared *s);
void wp_video_frame_hold(const WpVideoFrame *f);
void wp_video_frame_unhold(const WpVideoFrame *f);
/* Any thread: the panel's size in pixels, its composition scale, and fit
   (letterbox) or cover (crop). */
void wp_video_view_size(WpVideoView *v, int px_w, int px_h, float sx, float sy, int fit);
/* Any thread: show a frame from a decoder that keeps frames on the GPU. */
int  wp_video_view_present(WpVideoView *v, const WpVideoFrame *f);

#ifdef __cplusplus
}
#endif

#endif /* WP_VIDEO_H */
