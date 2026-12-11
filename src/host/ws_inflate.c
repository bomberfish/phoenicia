#include "msvc_compat.h"
/*
 * ws_inflate.c — zlib-stream decoder for the Discord gateway.
 *
 * With "compress=zlib-stream" the gateway sends ONE zlib stream for the
 * whole connection; every message ends at a Z_SYNC_FLUSH boundary (an empty
 * stored block, i.e. the bytes 00 00 FF FF).  Each call here takes one such
 * complete message and returns its inflated bytes; the 32 KiB history window
 * is carried over to the next call.
 *
 * Plain C89, no dependencies: WP8.1 has no zlib we may link against.
 */
#include "ws_inflate.h"

#include <stdlib.h>
#include <string.h>

#define WSI_WINDOW   32768u
#define WSI_MAXBITS  15
#define WSI_MAXLCODES 286
#define WSI_MAXDCODES 30
#define WSI_FIXLCODES 288

struct WsInflate {
    uint8_t  window[WSI_WINDOW];
    size_t   window_len;
    int      header_done;
    int      finished;      /* a BFINAL block was seen */
    int      failed;
};

typedef struct {
    short count[WSI_MAXBITS + 1];
    short symbol[WSI_FIXLCODES];
} Huff;

typedef struct {
    const uint8_t *in;
    size_t   inlen, inpos;
    uint32_t bitbuf;
    int      bitcnt;
    uint8_t *out;
    size_t   outlen, outcap, maxout;
} St;

static int wsi_bits(St *s, int need, int *val)
{
    uint32_t v = s->bitbuf;
    while (s->bitcnt < need) {
        if (s->inpos == s->inlen) return -1;
        v |= (uint32_t)s->in[s->inpos++] << s->bitcnt;
        s->bitcnt += 8;
    }
    s->bitbuf = v >> need;
    s->bitcnt -= need;
    *val = (int)(v & ((1u << need) - 1u));
    return 0;
}

static int wsi_reserve(St *s, size_t extra)
{
    size_t want = s->outlen + extra, cap;
    uint8_t *p;
    if (want <= s->outcap) return 0;
    if (want > s->maxout) return -1;
    cap = s->outcap ? s->outcap : 65536;
    while (cap < want) cap *= 2;
    p = (uint8_t *)realloc(s->out, cap);
    if (!p) return -1;
    s->out = p;
    s->outcap = cap;
    return 0;
}

static int wsi_decode(St *s, const Huff *h)
{
    int code = 0, first = 0, index = 0, len, count;
    for (len = 1; len <= WSI_MAXBITS; len++) {
        /* inline single-bit read */
        if (s->bitcnt == 0) {
            if (s->inpos == s->inlen) return -1;
            s->bitbuf = s->in[s->inpos++];
            s->bitcnt = 8;
        }
        code |= (int)(s->bitbuf & 1u);
        s->bitbuf >>= 1;
        s->bitcnt--;
        count = h->count[len];
        if (code - count < first)
            return h->symbol[index + (code - first)];
        index += count;
        first += count;
        first <<= 1;
        code <<= 1;
    }
    return -2;
}

static int wsi_construct(Huff *h, const short *length, int n)
{
    int symbol, len, left;
    short offs[WSI_MAXBITS + 1];

    for (len = 0; len <= WSI_MAXBITS; len++) h->count[len] = 0;
    for (symbol = 0; symbol < n; symbol++) h->count[length[symbol]]++;
    if (h->count[0] == n) return 0;

    left = 1;
    for (len = 1; len <= WSI_MAXBITS; len++) {
        left <<= 1;
        left -= h->count[len];
        if (left < 0) return left;
    }
    offs[1] = 0;
    for (len = 1; len < WSI_MAXBITS; len++)
        offs[len + 1] = (short)(offs[len] + h->count[len]);
    for (symbol = 0; symbol < n; symbol++)
        if (length[symbol] != 0)
            h->symbol[offs[length[symbol]]++] = (short)symbol;
    return left;
}

static int wsi_codes(St *s, const Huff *lencode, const Huff *distcode)
{
    static const short lens[29] = {
        3, 4, 5, 6, 7, 8, 9, 10, 11, 13, 15, 17, 19, 23, 27, 31,
        35, 43, 51, 59, 67, 83, 99, 115, 131, 163, 195, 227, 258 };
    static const short lext[29] = {
        0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2, 2,
        3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 0 };
    static const short dists[30] = {
        1, 2, 3, 4, 5, 7, 9, 13, 17, 25, 33, 49, 65, 97, 129, 193,
        257, 385, 513, 769, 1025, 1537, 2049, 3073, 4097, 6145,
        8193, 12289, 16385, 24577 };
    static const short dext[30] = {
        0, 0, 0, 0, 1, 1, 2, 2, 3, 3, 4, 4, 5, 5, 6, 6,
        7, 7, 8, 8, 9, 9, 10, 10, 11, 11, 12, 12, 13, 13 };
    int symbol, len, extra;
    unsigned dist;

    for (;;) {
        symbol = wsi_decode(s, lencode);
        if (symbol < 0) return -1;
        if (symbol < 256) {
            if (s->outlen == s->outcap && wsi_reserve(s, 1)) return -1;
            s->out[s->outlen++] = (uint8_t)symbol;
        } else if (symbol == 256) {
            return 0;
        } else {
            symbol -= 257;
            if (symbol >= 29) return -1;
            if (wsi_bits(s, lext[symbol], &extra)) return -1;
            len = lens[symbol] + extra;
            symbol = wsi_decode(s, distcode);
            if (symbol < 0 || symbol >= 30) return -1;
            if (wsi_bits(s, dext[symbol], &extra)) return -1;
            dist = (unsigned)dists[symbol] + (unsigned)extra;
            if (dist > s->outlen) return -1;
            if (wsi_reserve(s, (size_t)len)) return -1;
            {
                uint8_t *dst = s->out + s->outlen;
                const uint8_t *src = dst - dist;
                s->outlen += (size_t)len;
                while (len--) *dst++ = *src++;
            }
        }
    }
}

static int wsi_stored(St *s)
{
    unsigned len;
    s->bitbuf = 0;
    s->bitcnt = 0;
    if (s->inpos + 4 > s->inlen) return -1;
    len = (unsigned)s->in[s->inpos] | ((unsigned)s->in[s->inpos + 1] << 8);
    if (s->in[s->inpos + 2] != (uint8_t)(~len & 0xff) ||
        s->in[s->inpos + 3] != (uint8_t)((~len >> 8) & 0xff))
        return -1;
    s->inpos += 4;
    if (s->inpos + len > s->inlen) return -1;
    if (wsi_reserve(s, len)) return -1;
    memcpy(s->out + s->outlen, s->in + s->inpos, len);
    s->outlen += len;
    s->inpos += len;
    return 0;
}

static int wsi_fixed(St *s)
{
    static int built = 0;
    static Huff lencode, distcode;
    if (!built) {
        short lengths[WSI_FIXLCODES];
        int symbol;
        for (symbol = 0; symbol < 144; symbol++) lengths[symbol] = 8;
        for (; symbol < 256; symbol++) lengths[symbol] = 9;
        for (; symbol < 280; symbol++) lengths[symbol] = 7;
        for (; symbol < WSI_FIXLCODES; symbol++) lengths[symbol] = 8;
        wsi_construct(&lencode, lengths, WSI_FIXLCODES);
        for (symbol = 0; symbol < WSI_MAXDCODES; symbol++) lengths[symbol] = 5;
        wsi_construct(&distcode, lengths, WSI_MAXDCODES);
        built = 1;
    }
    return wsi_codes(s, &lencode, &distcode);
}

static int wsi_dynamic(St *s)
{
    static const short order[19] =
        { 16, 17, 18, 0, 8, 7, 9, 6, 10, 5, 11, 4, 12, 3, 13, 2, 14, 1, 15 };
    int nlen, ndist, ncode, index, err, v;
    short lengths[WSI_MAXLCODES + WSI_MAXDCODES];
    Huff lencode, distcode;

    if (wsi_bits(s, 5, &nlen) || wsi_bits(s, 5, &ndist) || wsi_bits(s, 4, &ncode))
        return -1;
    nlen += 257;
    ndist += 1;
    ncode += 4;
    if (nlen > WSI_MAXLCODES || ndist > WSI_MAXDCODES) return -1;

    for (index = 0; index < ncode; index++) {
        if (wsi_bits(s, 3, &v)) return -1;
        lengths[order[index]] = (short)v;
    }
    for (; index < 19; index++) lengths[order[index]] = 0;
    if (wsi_construct(&lencode, lengths, 19) != 0) return -1;

    index = 0;
    while (index < nlen + ndist) {
        int symbol = wsi_decode(s, &lencode);
        if (symbol < 0) return -1;
        if (symbol < 16) {
            lengths[index++] = (short)symbol;
        } else {
            int len = 0, rep;
            if (symbol == 16) {
                if (index == 0) return -1;
                len = lengths[index - 1];
                if (wsi_bits(s, 2, &rep)) return -1;
                rep += 3;
            } else if (symbol == 17) {
                if (wsi_bits(s, 3, &rep)) return -1;
                rep += 3;
            } else {
                if (wsi_bits(s, 7, &rep)) return -1;
                rep += 11;
            }
            if (index + rep > nlen + ndist) return -1;
            while (rep--) lengths[index++] = (short)len;
        }
    }
    if (lengths[256] == 0) return -1;

    err = wsi_construct(&lencode, lengths, nlen);
    if (err < 0 || (err > 0 && nlen - lencode.count[0] != 1)) return -1;
    err = wsi_construct(&distcode, lengths + nlen, ndist);
    if (err < 0 || (err > 0 && ndist - distcode.count[0] != 1)) return -1;

    return wsi_codes(s, &lencode, &distcode);
}

WsInflate *ws_inflate_new(void)
{
    return (WsInflate *)calloc(1, sizeof(WsInflate));
}

void ws_inflate_free(WsInflate *z)
{
    free(z);
}

int ws_inflate_message(WsInflate *z, const uint8_t *in, size_t in_len,
                       uint8_t **out, size_t *out_len, size_t max_out)
{
    St s;
    size_t prefix, produced;
    int err = 0;

    *out = NULL;
    *out_len = 0;
    if (!z || z->failed) return -1;

    memset(&s, 0, sizeof(s));
    s.in = in;
    s.inlen = in_len;
    s.maxout = max_out + WSI_WINDOW;

    if (!z->header_done) {
        if (in_len < 2 || (in[0] & 0x0f) != 8 || ((in[0] << 8) | in[1]) % 31 != 0) {
            z->failed = 1;
            return -1;
        }
        s.inpos = 2;
        z->header_done = 1;
    }

    /* The output buffer starts with the history so that matches can reach
       back into earlier messages. */
    prefix = z->window_len;
    if (wsi_reserve(&s, prefix + 4096)) { z->failed = 1; return -1; }
    memcpy(s.out, z->window, prefix);
    s.outlen = prefix;

    while (!z->finished && (s.inpos < s.inlen || s.bitcnt > 0)) {
        int last, type;
        /* Leftover bits of the final byte with no further input: done. */
        if (s.inpos == s.inlen && s.bitcnt < 3) break;
        if (wsi_bits(&s, 1, &last) || wsi_bits(&s, 2, &type)) { err = -1; break; }
        if (type == 0)      err = wsi_stored(&s);
        else if (type == 1) err = wsi_fixed(&s);
        else if (type == 2) err = wsi_dynamic(&s);
        else                err = -1;
        if (err) break;
        if (last) z->finished = 1;
    }

    if (err) {
        free(s.out);
        z->failed = 1;
        return -1;
    }

    produced = s.outlen - prefix;

    /* Keep the last 32 KiB as the next message's history. */
    if (s.outlen >= WSI_WINDOW) {
        memcpy(z->window, s.out + s.outlen - WSI_WINDOW, WSI_WINDOW);
        z->window_len = WSI_WINDOW;
    } else {
        memcpy(z->window, s.out, s.outlen);
        z->window_len = s.outlen;
    }

    if (prefix) memmove(s.out, s.out + prefix, produced);
    *out = s.out;
    *out_len = produced;
    return 0;
}
