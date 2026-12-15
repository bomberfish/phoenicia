/*
 * webp_decode.c — see webp_decode.h.
 */
#include "webp_decode.h"

#include <stdlib.h>
#include <string.h>

#include "src/webp/decode.h"
#include "src/webp/demux.h"

/* The largest picture decoded at full size; past it, scaled to fit. */
#define WEBP_MAX_SIDE 2048

int phx_is_webp(const uint8_t *data, size_t n)
{
    return data && n >= 12 && memcmp(data, "RIFF", 4) == 0 && memcmp(data + 8, "WEBP", 4) == 0;
}

/* An animation: its first frame as the animation draws it (on its canvas,
   over its background), at the canvas's size. */
static uint8_t *first_frame(const uint8_t *data, size_t n, int *w, int *h)
{
    WebPData wd;
    WebPAnimDecoderOptions opt;
    WebPAnimDecoder *dec;
    WebPAnimInfo info;
    uint8_t *frame = NULL, *out = NULL;
    int ts = 0;

    wd.bytes = data;
    wd.size = n;
    if (!WebPAnimDecoderOptionsInit(&opt)) return NULL;
    opt.color_mode = MODE_BGRA;
    opt.use_threads = 0;
    dec = WebPAnimDecoderNew(&wd, &opt);
    if (!dec) return NULL;
    if (WebPAnimDecoderGetInfo(dec, &info) && info.canvas_width > 0 && info.canvas_height > 0 &&
        info.canvas_width <= 16384 && info.canvas_height <= 16384 &&
        WebPAnimDecoderGetNext(dec, &frame, &ts) && frame) {
        size_t bytes = (size_t)info.canvas_width * info.canvas_height * 4;
        out = (uint8_t *)malloc(bytes);
        if (out) {
            memcpy(out, frame, bytes);      /* the frame belongs to the decoder */
            *w = (int)info.canvas_width;
            *h = (int)info.canvas_height;
        }
    }
    WebPAnimDecoderDelete(dec);
    return out;
}

uint8_t *phx_webp_decode(const uint8_t *data, size_t n, int want_w, int *w, int *h)
{
    WebPDecoderConfig cfg;
    uint8_t *out;
    int sw, sh;

    if (!phx_is_webp(data, n) || !w || !h) return NULL;
    if (!WebPInitDecoderConfig(&cfg)) return NULL;
    if (WebPGetFeatures(data, n, &cfg.input) != VP8_STATUS_OK) return NULL;
    if (cfg.input.has_animation) return first_frame(data, n, w, h);
    if (cfg.input.width <= 0 || cfg.input.height <= 0) return NULL;

    /* the size to decode to: the width asked for if that is smaller, and
       never past WEBP_MAX_SIDE either way */
    sw = cfg.input.width;
    sh = cfg.input.height;
    if (want_w > 0 && want_w < sw) {
        sh = (int)((double)sh * want_w / sw + 0.5);
        sw = want_w;
    }
    if (sw > WEBP_MAX_SIDE || sh > WEBP_MAX_SIDE) {
        double k = (double)WEBP_MAX_SIDE / (sw > sh ? sw : sh);
        sw = (int)(sw * k);
        sh = (int)(sh * k);
    }
    if (sw < 1) sw = 1;
    if (sh < 1) sh = 1;
    if (sw != cfg.input.width || sh != cfg.input.height) {
        cfg.options.use_scaling = 1;
        cfg.options.scaled_width = sw;
        cfg.options.scaled_height = sh;
    }

    out = (uint8_t *)malloc((size_t)sw * sh * 4);
    if (!out) return NULL;
    cfg.output.colorspace = MODE_BGRA;
    cfg.output.is_external_memory = 1;
    cfg.output.u.RGBA.rgba = out;
    cfg.output.u.RGBA.stride = sw * 4;
    cfg.output.u.RGBA.size = (size_t)sw * sh * 4;
    if (WebPDecode(data, n, &cfg) != VP8_STATUS_OK) {
        WebPFreeDecBuffer(&cfg.output);
        free(out);
        return NULL;
    }
    WebPFreeDecBuffer(&cfg.output);
    *w = sw;
    *h = sh;
    return out;
}

void phx_webp_free(uint8_t *pixels)
{
    free(pixels);
}
