/*
 * webp_decode.h — WebP pictures, for a phone that has no decoder for them.
 *
 * Windows Phone 8.1 decodes PNG, JPEG, GIF and BMP but not WebP, and some
 * of what Discord shows is WebP whatever is asked for (an upload that was
 * one, passed through by the media proxy).  The picture is decoded here,
 * with libwebp (third_party/libwebp), and handed to the phone as pixels.
 */
#ifndef WEBP_DECODE_H
#define WEBP_DECODE_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* 1 if the bytes are a WebP file (RIFF....WEBP). */
int phx_is_webp(const uint8_t *data, size_t n);

/* Decode a WebP file's picture (an animation's first frame) to BGRA
   pixels, straight alpha, rows w * 4 bytes apart.  With want_w > 0 and a
   wider picture, it is scaled to that width as it is decoded.  Returns the
   pixels (free them with phx_webp_free) and sets *w, *h; NULL if the file
   does not decode. */
uint8_t *phx_webp_decode(const uint8_t *data, size_t n, int want_w, int *w, int *h);

void phx_webp_free(uint8_t *pixels);

/* The same picture as a BMP file (32-bit BGRA, top-down, the alpha in a
   BITMAPV5HEADER's mask), decoded straight into memory that alloc gives
   (alloc(ctx, size) returns size bytes, or NULL).  A BMP costs the phone a
   copy to show, where a PNG would cost an encode and a decode.  It is
   scaled to want_w wide, or else to want_h high, if smaller (0: neither).
   Returns the file's size, 0 if it did not decode; sets *w, *h and *alpha
   (1 if the picture has transparency). */
size_t phx_webp_decode_bmp(const uint8_t *data, size_t n, int want_w, int want_h,
                           uint8_t *(*alloc)(void *ctx, size_t size), void *ctx,
                           int *w, int *h, int *alpha);

/* A BMP header for w x h such pixels, rows w * 4 bytes apart, into out
   (PHX_BMP_HEADER bytes); the pixels follow it. */
#define PHX_BMP_HEADER 144
void phx_bmp_header(uint8_t *out, int w, int h);

#ifdef __cplusplus
}
#endif

#endif
