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
   over its background), at the canvas's size, into out (w * h * 4 bytes;
   out NULL: only the size).  Returns 1 if it decoded. */
static int first_frame(const uint8_t *data, size_t n, uint8_t *out, int *w, int *h)
{
    WebPData wd;
    WebPAnimDecoderOptions opt;
    WebPAnimDecoder *dec;
    WebPAnimInfo info;
    uint8_t *frame = NULL;
    int ts = 0, ok = 0;

    wd.bytes = data;
    wd.size = n;
    if (!WebPAnimDecoderOptionsInit(&opt)) return 0;
    opt.color_mode = MODE_BGRA;
    opt.use_threads = 0;
    dec = WebPAnimDecoderNew(&wd, &opt);
    if (!dec) return 0;
    if (WebPAnimDecoderGetInfo(dec, &info) && info.canvas_width > 0 && info.canvas_height > 0 &&
        info.canvas_width <= 16384 && info.canvas_height <= 16384) {
        *w = (int)info.canvas_width;
        *h = (int)info.canvas_height;
        if (!out) {
            ok = 1;
        } else if (WebPAnimDecoderGetNext(dec, &frame, &ts) && frame) {
            memcpy(out, frame, (size_t)info.canvas_width * info.canvas_height * 4);  /* the frame is the decoder's */
            ok = 1;
        }
    }
    WebPAnimDecoderDelete(dec);
    return ok;
}

/* The size to decode to: the width (else the height) asked for if that is
   smaller, and never
   past WEBP_MAX_SIDE either way.  Fills cfg (features, scaling) and *w, *h,
   *anim.  Returns 0 if the file is not one that decodes. */
static int plan(const uint8_t *data, size_t n, int want_w, int want_h, WebPDecoderConfig *cfg,
                int *w, int *h, int *anim)
{
    int sw, sh;
    if (!phx_is_webp(data, n) || !WebPInitDecoderConfig(cfg)) return 0;
    if (WebPGetFeatures(data, n, &cfg->input) != VP8_STATUS_OK) return 0;
    *anim = cfg->input.has_animation;
    if (*anim) return first_frame(data, n, NULL, w, h);
    if (cfg->input.width <= 0 || cfg->input.height <= 0) return 0;
    sw = cfg->input.width;
    sh = cfg->input.height;
    if (want_w > 0 && want_w < sw) {
        sh = (int)((double)sh * want_w / sw + 0.5);
        sw = want_w;
    } else if (want_w <= 0 && want_h > 0 && want_h < sh) {
        sw = (int)((double)sw * want_h / sh + 0.5);
        sh = want_h;
    }
    if (sw > WEBP_MAX_SIDE || sh > WEBP_MAX_SIDE) {
        double k = (double)WEBP_MAX_SIDE / (sw > sh ? sw : sh);
        sw = (int)(sw * k);
        sh = (int)(sh * k);
    }
    if (sw < 1) sw = 1;
    if (sh < 1) sh = 1;
    if (sw != cfg->input.width || sh != cfg->input.height) {
        cfg->options.use_scaling = 1;
        cfg->options.scaled_width = sw;
        cfg->options.scaled_height = sh;
    }
    *w = sw;
    *h = sh;
    return 1;
}

/* Decode as planned into out, rows w * 4 bytes apart. */
static int decode_into(const uint8_t *data, size_t n, WebPDecoderConfig *cfg, int anim, uint8_t *out, int w, int h)
{
    int ok;
    if (anim) return first_frame(data, n, out, &w, &h);
    cfg->output.colorspace = MODE_BGRA;
    cfg->output.is_external_memory = 1;
    cfg->output.u.RGBA.rgba = out;
    cfg->output.u.RGBA.stride = w * 4;
    cfg->output.u.RGBA.size = (size_t)w * h * 4;
    ok = WebPDecode(data, n, cfg) == VP8_STATUS_OK;
    WebPFreeDecBuffer(&cfg->output);
    return ok;
}

uint8_t *phx_webp_decode(const uint8_t *data, size_t n, int want_w, int *w, int *h)
{
    WebPDecoderConfig cfg;
    uint8_t *out;
    int sw, sh, anim;

    if (!w || !h || !plan(data, n, want_w, 0, &cfg, &sw, &sh, &anim)) return NULL;
    out = (uint8_t *)malloc((size_t)sw * sh * 4);
    if (!out) return NULL;
    if (!decode_into(data, n, &cfg, anim, out, sw, sh)) {
        free(out);
        return NULL;
    }
    *w = sw;
    *h = sh;
    return out;
}

void phx_webp_free(uint8_t *pixels)
{
    free(pixels);
}

static void put16(uint8_t *p, unsigned v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); }
static void put32(uint8_t *p, uint32_t v) { put16(p, v & 0xffff); put16(p + 2, v >> 16); }

void phx_bmp_header(uint8_t *out, int w, int h)
{
    uint8_t *v5 = out + 14;
    uint32_t pixels = (uint32_t)w * (uint32_t)h * 4;
    memset(out, 0, PHX_BMP_HEADER);
    /* BITMAPFILEHEADER; the pixels start past a gap, 16 bytes in line */
    out[0] = 'B';
    out[1] = 'M';
    put32(out + 2, PHX_BMP_HEADER + pixels);
    put32(out + 10, PHX_BMP_HEADER);
    /* BITMAPV5HEADER */
    put32(v5 + 0, 124);
    put32(v5 + 4, (uint32_t)w);
    put32(v5 + 8, (uint32_t)-h);            /* top-down */
    put16(v5 + 12, 1);                      /* planes */
    put16(v5 + 14, 32);                     /* bits */
    put32(v5 + 16, 3);                      /* BI_BITFIELDS */
    put32(v5 + 20, pixels);
    put32(v5 + 24, 3780);                   /* 96 dpi */
    put32(v5 + 28, 3780);
    put32(v5 + 40, 0x00ff0000);             /* red */
    put32(v5 + 44, 0x0000ff00);             /* green */
    put32(v5 + 48, 0x000000ff);             /* blue */
    put32(v5 + 52, 0xff000000);             /* alpha */
    put32(v5 + 56, 0x73524742);             /* LCS_sRGB */
    put32(v5 + 108, 4);                     /* LCS_GM_IMAGES */
}

size_t phx_webp_decode_bmp(const uint8_t *data, size_t n, int want_w, int want_h,
                           uint8_t *(*alloc)(void *ctx, size_t size), void *ctx,
                           int *w, int *h, int *alpha)
{
    WebPDecoderConfig cfg;
    uint8_t *out;
    size_t size;
    int sw, sh, anim;

    if (!alloc || !w || !h || !plan(data, n, want_w, want_h, &cfg, &sw, &sh, &anim)) return 0;
    size = PHX_BMP_HEADER + (size_t)sw * sh * 4;
    out = alloc(ctx, size);
    if (!out) return 0;
    phx_bmp_header(out, sw, sh);
    if (!decode_into(data, n, &cfg, anim, out + PHX_BMP_HEADER, sw, sh)) return 0;
    *w = sw;
    *h = sh;
    if (alpha) *alpha = anim || cfg.input.has_alpha;
    return size;
}
