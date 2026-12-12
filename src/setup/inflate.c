/*
 * inflate.c — one-shot raw DEFLATE decoder for zip entries.
 *
 * Adapted from src/host/ws_inflate.c (itself after Mark Adler's puff):
 * same Huffman decoding, but no zlib header, no carried-over window, and
 * the output goes into a caller-sized buffer since a zip entry records its
 * inflated size.  Plain C89, no dependencies.
 */
#ifdef _MSC_VER
#include "msvc_compat.h"
#endif
#include "inflate.h"

#include <string.h>

#define RI_MAXBITS   15
#define RI_MAXLCODES 286
#define RI_MAXDCODES 30
#define RI_FIXLCODES 288

typedef struct {
    short count[RI_MAXBITS + 1];
    short symbol[RI_FIXLCODES];
} Huff;

typedef struct {
    const uint8_t *in;
    size_t   inlen, inpos;
    uint32_t bitbuf;
    int      bitcnt;
    uint8_t *out;
    size_t   outlen, outcap;
} St;

static int ri_bits(St *s, int need, int *val)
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

static int ri_decode(St *s, const Huff *h)
{
    int code = 0, first = 0, index = 0, len, count;
    for (len = 1; len <= RI_MAXBITS; len++) {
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

static int ri_construct(Huff *h, const short *length, int n)
{
    int symbol, len, left;
    short offs[RI_MAXBITS + 1];

    for (len = 0; len <= RI_MAXBITS; len++) h->count[len] = 0;
    for (symbol = 0; symbol < n; symbol++) h->count[length[symbol]]++;
    if (h->count[0] == n) return 0;

    left = 1;
    for (len = 1; len <= RI_MAXBITS; len++) {
        left <<= 1;
        left -= h->count[len];
        if (left < 0) return left;
    }
    offs[1] = 0;
    for (len = 1; len < RI_MAXBITS; len++)
        offs[len + 1] = (short)(offs[len] + h->count[len]);
    for (symbol = 0; symbol < n; symbol++)
        if (length[symbol] != 0)
            h->symbol[offs[length[symbol]]++] = (short)symbol;
    return left;
}

static int ri_codes(St *s, const Huff *lencode, const Huff *distcode)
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
        symbol = ri_decode(s, lencode);
        if (symbol < 0) return -1;
        if (symbol < 256) {
            if (s->outlen == s->outcap) return -1;
            s->out[s->outlen++] = (uint8_t)symbol;
        } else if (symbol == 256) {
            return 0;
        } else {
            symbol -= 257;
            if (symbol >= 29) return -1;
            if (ri_bits(s, lext[symbol], &extra)) return -1;
            len = lens[symbol] + extra;
            symbol = ri_decode(s, distcode);
            if (symbol < 0 || symbol >= 30) return -1;
            if (ri_bits(s, dext[symbol], &extra)) return -1;
            dist = (unsigned)dists[symbol] + (unsigned)extra;
            if (dist > s->outlen) return -1;
            if (s->outlen + (size_t)len > s->outcap) return -1;
            {
                uint8_t *dst = s->out + s->outlen;
                const uint8_t *src = dst - dist;
                s->outlen += (size_t)len;
                while (len--) *dst++ = *src++;
            }
        }
    }
}

static int ri_stored(St *s)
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
    if (s->outlen + len > s->outcap) return -1;
    memcpy(s->out + s->outlen, s->in + s->inpos, len);
    s->outlen += len;
    s->inpos += len;
    return 0;
}

static Huff s_fix_len, s_fix_dist;
static volatile int s_fix_built;

static int ri_fixed(St *s)
{
    if (!s_fix_built) {
        /* Idempotent: racing threads build identical tables. */
        short lengths[RI_FIXLCODES];
        int symbol;
        for (symbol = 0; symbol < 144; symbol++) lengths[symbol] = 8;
        for (; symbol < 256; symbol++) lengths[symbol] = 9;
        for (; symbol < 280; symbol++) lengths[symbol] = 7;
        for (; symbol < RI_FIXLCODES; symbol++) lengths[symbol] = 8;
        ri_construct(&s_fix_len, lengths, RI_FIXLCODES);
        for (symbol = 0; symbol < RI_MAXDCODES; symbol++) lengths[symbol] = 5;
        ri_construct(&s_fix_dist, lengths, RI_MAXDCODES);
        s_fix_built = 1;
    }
    return ri_codes(s, &s_fix_len, &s_fix_dist);
}

static int ri_dynamic(St *s)
{
    static const short order[19] =
        { 16, 17, 18, 0, 8, 7, 9, 6, 10, 5, 11, 4, 12, 3, 13, 2, 14, 1, 15 };
    int nlen, ndist, ncode, index, err, v;
    short lengths[RI_MAXLCODES + RI_MAXDCODES];
    Huff lencode, distcode;

    if (ri_bits(s, 5, &nlen) || ri_bits(s, 5, &ndist) || ri_bits(s, 4, &ncode))
        return -1;
    nlen += 257;
    ndist += 1;
    ncode += 4;
    if (nlen > RI_MAXLCODES || ndist > RI_MAXDCODES) return -1;

    for (index = 0; index < ncode; index++) {
        if (ri_bits(s, 3, &v)) return -1;
        lengths[order[index]] = (short)v;
    }
    for (; index < 19; index++) lengths[order[index]] = 0;
    if (ri_construct(&lencode, lengths, 19) != 0) return -1;

    index = 0;
    while (index < nlen + ndist) {
        int symbol = ri_decode(s, &lencode);
        if (symbol < 0) return -1;
        if (symbol < 16) {
            lengths[index++] = (short)symbol;
        } else {
            int len = 0, rep;
            if (symbol == 16) {
                if (index == 0) return -1;
                len = lengths[index - 1];
                if (ri_bits(s, 2, &rep)) return -1;
                rep += 3;
            } else if (symbol == 17) {
                if (ri_bits(s, 3, &rep)) return -1;
                rep += 3;
            } else {
                if (ri_bits(s, 7, &rep)) return -1;
                rep += 11;
            }
            if (index + rep > nlen + ndist) return -1;
            while (rep--) lengths[index++] = (short)len;
        }
    }
    if (lengths[256] == 0) return -1;

    err = ri_construct(&lencode, lengths, nlen);
    if (err < 0 || (err > 0 && nlen - lencode.count[0] != 1)) return -1;
    err = ri_construct(&distcode, lengths + nlen, ndist);
    if (err < 0 || (err > 0 && ndist - distcode.count[0] != 1)) return -1;

    return ri_codes(s, &lencode, &distcode);
}

int raw_inflate(const uint8_t *in, size_t in_len, uint8_t *out, size_t out_len)
{
    St s;
    int last = 0, type, err = 0;

    memset(&s, 0, sizeof(s));
    s.in = in;
    s.inlen = in_len;
    s.out = out;
    s.outcap = out_len;

    while (!last) {
        if (ri_bits(&s, 1, &last) || ri_bits(&s, 2, &type)) return -1;
        if (type == 0)      err = ri_stored(&s);
        else if (type == 1) err = ri_fixed(&s);
        else if (type == 2) err = ri_dynamic(&s);
        else                err = -1;
        if (err) return -1;
    }
    return s.outlen == out_len ? 0 : -1;
}

static uint32_t s_crc_table[256];
static volatile int s_crc_built;

uint32_t setup_crc32(uint32_t crc, const void *data, size_t len)
{
    const uint8_t *p = (const uint8_t *)data;
    if (!s_crc_built) {
        uint32_t i, c;
        int k;
        for (i = 0; i < 256; i++) {
            c = i;
            for (k = 0; k < 8; k++)
                c = (c & 1) ? 0xEDB88320u ^ (c >> 1) : c >> 1;
            s_crc_table[i] = c;
        }
        s_crc_built = 1;
    }
    crc = ~crc;
    while (len--)
        crc = s_crc_table[(crc ^ *p++) & 0xff] ^ (crc >> 8);
    return ~crc;
}
