#include "msvc_compat.h"
/*
 * wire.c — Phoenix binary wire codec implementation.
 * All integers little-endian. Ported from phoenix-qt for C89/MSVC.
 */
#include "wire.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ---- Reader ---- */

typedef struct {
    const uint8_t *p, *end;
    int depth;
} Reader;

static int need(Reader *r, size_t n)
{
    return (r->p + n > r->end) ? -1 : 0;
}

static int rd_u8(Reader *r, uint8_t *v)
{
    if (need(r, 1)) return -1;
    *v = *r->p++;
    return 0;
}

static int rd_u16(Reader *r, uint16_t *v)
{
    if (need(r, 2)) return -1;
    *v = (uint16_t)(r->p[0] | (r->p[1] << 8));
    r->p += 2;
    return 0;
}

static int rd_i32(Reader *r, int32_t *v)
{
    if (need(r, 4)) return -1;
    *v = (int32_t)((uint32_t)r->p[0] | ((uint32_t)r->p[1] << 8) |
                   ((uint32_t)r->p[2] << 16) | ((uint32_t)r->p[3] << 24));
    r->p += 4;
    return 0;
}

static int rd_bytes(Reader *r, size_t n) __attribute__((unused));
static int rd_bytes(Reader *r, size_t n)
{
    return need(r, n) ? -1 : (r->p += n, 0);
}

static int rd_count(Reader *r, int32_t *v)
{
    if (rd_i32(r, v) || *v < 0) return -1;
    return 0;
}

/* ---- Arena ---- */

void wire_arena_init(WireArena *a, size_t cap)
{
    a->base = a->ptr = (uint8_t *)malloc(cap ? cap : 1);
    a->end = a->base + (cap ? cap : 1);
    if (!a->base) a->end = NULL;
}

void wire_arena_free(WireArena *a)
{
    free(a->base);
    a->base = a->ptr = a->end = NULL;
}

void *wire_arena_alloc(WireArena *a, size_t n)
{
    void *p;
    n = (n + 7) & ~(size_t)7;
    if (!a->base || a->ptr + n > a->end) return NULL;
    p = a->ptr;
    a->ptr += n;
    return p;
}

/* ---- Value decode ---- */

static int dec_value(Reader *r, WireArena *a, Wv *out)
{
    uint8_t tag;
    int32_t n;
    int rc = -1;

    if (rd_u8(r, &tag) || ++r->depth > 128) return -1;

    switch (tag) {
    case 0:
        out->tag = WV_NULL; rc = 0; break;
    case 1:
    case 2:
        out->tag = WV_BOOL; out->v.boolean = tag - 1; rc = 0; break;
    case 3:
        out->tag = WV_I32; rc = rd_i32(r, &out->v.i32); break;
    case 4: {
        uint64_t u = 0; int i;
        if (need(r, 8)) break;
        for (i = 7; i >= 0; i--) u = (u << 8) | r->p[i];
        r->p += 8;
        out->tag = WV_I64; out->v.i64 = (int64_t)u; rc = 0;
        break;
    }
    case 5: {
        uint64_t bits = 0; int i;
        if (need(r, 8)) break;
        for (i = 7; i >= 0; i--) bits = (bits << 8) | r->p[i];
        r->p += 8;
        out->tag = WV_F64; memcpy(&out->v.f64, &bits, 8); rc = 0;
        break;
    }
    case 6:
        out->tag = WV_STR;
        if (!rd_count(r, &n) && !need(r, (size_t)n)) {
            out->v.str.data = r->p;
            out->v.str.len = n;
            r->p += n;
            rc = 0;
        }
        break;
    case 7: {
        int32_t i;
        out->tag = WV_ARR;
        if (rd_count(r, &n)) break;
        out->v.arr.items = (Wv *)wire_arena_alloc(a, (size_t)(n ? n : 1) * sizeof(Wv));
        out->v.arr.n = n;
        rc = out->v.arr.items ? 0 : -1;
        for (i = 0; i < n && !rc; i++)
            rc = dec_value(r, a, &out->v.arr.items[i]);
        break;
    }
    case 8: {
        int32_t i;
        out->tag = WV_OBJ;
        if (rd_count(r, &n)) break;
        out->v.obj.keys = (uint16_t *)wire_arena_alloc(a, (size_t)(n ? n : 1) * sizeof(uint16_t));
        out->v.obj.vals = (Wv *)wire_arena_alloc(a, (size_t)(n ? n : 1) * sizeof(Wv));
        out->v.obj.n = n;
        rc = (out->v.obj.keys && out->v.obj.vals) ? 0 : -1;
        for (i = 0; i < n && !rc; i++)
            rc = rd_u16(r, &out->v.obj.keys[i]) || dec_value(r, a, &out->v.obj.vals[i]);
        break;
    }
    case 9: {
        int i;
        if (need(r, 16)) break;
        out->tag = WV_RECT;
        for (i = 0; i < 4; i++) {
            uint32_t b = (uint32_t)r->p[0] | ((uint32_t)r->p[1] << 8) |
                         ((uint32_t)r->p[2] << 16) | ((uint32_t)r->p[3] << 24);
            memcpy(&out->v.rect[i], &b, 4);
            r->p += 4;
        }
        rc = 0;
        break;
    }
    case 10: {
        int32_t i;
        out->tag = WV_MAP;
        if (rd_count(r, &n)) break;
        out->v.map.keys = (Wv *)wire_arena_alloc(a, (size_t)(n ? n : 1) * sizeof(Wv));
        out->v.map.vals = (Wv *)wire_arena_alloc(a, (size_t)(n ? n : 1) * sizeof(Wv));
        out->v.map.n = n;
        rc = (out->v.map.keys && out->v.map.vals) ? 0 : -1;
        for (i = 0; i < n && !rc; i++) {
            int32_t sl;
            if ((rc = rd_count(r, &sl)) || (rc = need(r, (size_t)sl))) break;
            out->v.map.keys[i].tag = WV_STR;
            out->v.map.keys[i].v.str.data = r->p;
            out->v.map.keys[i].v.str.len = sl;
            r->p += sl;
            rc = dec_value(r, a, &out->v.map.vals[i]);
        }
        break;
    }
    case 11: {
        int32_t i;
        out->tag = WV_WORDS;
        if (rd_count(r, &n)) break;
        out->v.words.words = (int32_t *)wire_arena_alloc(a, (size_t)(n ? n : 1) * sizeof(int32_t));
        out->v.words.n = n;
        rc = out->v.words.words ? 0 : -1;
        for (i = 0; i < n && !rc; i++)
            rc = rd_i32(r, &out->v.words.words[i]);
        break;
    }
    case 12: {
        uint16_t pc, i;
        int32_t li;
        out->tag = WV_WPATCH;
        if (rd_i32(r, &li) || rd_u16(r, &pc)) break;
        out->v.wpatch.list = li;
        out->v.wpatch.idx = (uint16_t *)wire_arena_alloc(a, (size_t)(pc ? pc : 1) * sizeof(uint16_t));
        out->v.wpatch.wds = (int32_t *)wire_arena_alloc(a, (size_t)(pc ? pc : 1) * sizeof(int32_t));
        out->v.wpatch.n = pc;
        rc = (out->v.wpatch.idx && out->v.wpatch.wds) ? 0 : -1;
        for (i = 0; i < pc && !rc; i++)
            rc = rd_u16(r, &out->v.wpatch.idx[i]) || rd_i32(r, &out->v.wpatch.wds[i]);
        break;
    }
    default: break;
    }

    r->depth--;
    return rc;
}

int wire_decode_value(const uint8_t *p, size_t n, WireArena *a, Wv *out)
{
    Reader r;
    r.p = p; r.end = p + n; r.depth = 0;
    if (dec_value(&r, a, out)) return -1;
    return (r.p == r.end) ? 0 : -1;
}

const Wv *wv_obj_get(const Wv *obj, uint16_t key)
{
    int32_t i;
    if (!obj || obj->tag != WV_OBJ) return NULL;
    for (i = 0; i < obj->v.obj.n; i++)
        if (obj->v.obj.keys[i] == key)
            return &obj->v.obj.vals[i];
    return NULL;
}

const Wv *wv_map_get(const Wv *map, const char *key)
{
    int32_t i;
    size_t klen;
    if (!map || map->tag != WV_MAP) return NULL;
    klen = strlen(key);
    for (i = 0; i < map->v.map.n; i++) {
        const Wv *k = &map->v.map.keys[i];
        if (k->tag == WV_STR && (size_t)k->v.str.len == klen &&
            memcmp(k->v.str.data, key, klen) == 0)
            return &map->v.map.vals[i];
    }
    return NULL;
}

/* ---- Frame parse/build ---- */

int wire_parse_frame(const uint8_t *f, size_t n, FrameHdr *out)
{
    Reader r;
    uint8_t kind, pad;
    uint16_t u16;

    if (n < 16) return -1;
    r.p = f; r.end = f + n; r.depth = 0;

    if (rd_u8(&r, &kind) || rd_u8(&r, &pad) || kind < 1 || kind > 4)
        return -1;
    out->kind = kind;
    if (rd_u16(&r, &out->module) || rd_u16(&r, &out->method) ||
        rd_u16(&r, &u16) || rd_i32(&r, &out->req) ||
        rd_i32(&r, &out->args_len) || out->args_len < 0 ||
        (size_t)out->args_len > n - 16)
        return -1;
    out->args = f + 16;
    out->body = f + 16 + out->args_len;
    out->body_len = n - 16 - (size_t)out->args_len;
    return 0;
}

static void put_u16(uint8_t *p, uint16_t v)
{
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
}

static void put_i32(uint8_t *p, int32_t v)
{
    p[0] = (uint8_t)(unsigned)v;
    p[1] = (uint8_t)((unsigned)v >> 8);
    p[2] = (uint8_t)((unsigned)v >> 16);
    p[3] = (uint8_t)((unsigned)v >> 24);
}

void wire_build_reply(uint8_t **out, size_t *outn,
                      uint16_t mod, uint16_t meth, int32_t req,
                      const uint8_t *args, size_t an,
                      const uint8_t *body, size_t bn)
{
    uint8_t *b = (uint8_t *)malloc(16 + an + bn);
    if (!b) { *out = NULL; *outn = 0; return; }
    b[0] = 2; b[1] = 0;
    put_u16(b + 2, mod);
    put_u16(b + 4, meth);
    put_u16(b + 6, 0);
    put_i32(b + 8, req);
    put_i32(b + 12, (int32_t)an);
    if (an) memcpy(b + 16, args, an);
    if (bn) memcpy(b + 16 + an, body, bn);
    *out = b;
    *outn = 16 + an + bn;
}

void wire_build_event(uint8_t **out, size_t *outn,
                      uint16_t event_id,
                      const uint8_t *args, size_t an,
                      const uint8_t *body, size_t bn)
{
    size_t total = 4 + 2 + 2 + 4 + 4 + an + bn;
    uint8_t *b = (uint8_t *)malloc(total);
    if (!b) { *out = NULL; *outn = 0; return; }
    /* 4-byte zero prefix (kind-3 smuggled as dispatch) */
    put_i32(b, 3);
    put_u16(b + 4, event_id);
    put_u16(b + 6, 0);
    put_i32(b + 8, 0);
    put_i32(b + 12, (int32_t)an);
    if (an) memcpy(b + 16, args, an);
    if (bn) memcpy(b + 16 + an, body, bn);
    *out = b;
    *outn = total;
}

/* ---- Op walk ---- */

int wire_walk_ops(const uint8_t *batch, size_t n, op_callback cb, void *ctx)
{
    Reader r;
    WireArena a;
    uint8_t op, fb;
    int32_t id, ec, nk, ne;
    int32_t *kids;
    OpEdit *edits;
    uint16_t nl;
    const char *kind;
    size_t klen;
    Wv props;
    int has_props;

    if (n < 1 || batch[0] != 1) return -1;
    r.p = batch + 1; r.end = batch + n; r.depth = 0;
    wire_arena_init(&a, 1 << 22); /* 4 MB */

    while (r.p < r.end) {
        if (rd_u8(&r, &op) || op < 1 || op > 10) goto fail;

        id = 0; kind = NULL; klen = 0; has_props = 0;
        kids = NULL; nk = 0; edits = NULL; ne = 0;

        switch (op) {
        case OP_CREATE:
            if (rd_i32(&r, &id) || rd_u16(&r, &nl) || need(&r, nl)) goto fail;
            kind = (const char *)r.p; klen = nl; r.p += nl;
            if (rd_u16(&r, &nl)) goto fail;
            props.tag = WV_OBJ; props.v.obj.n = nl;
            props.v.obj.keys = (uint16_t *)wire_arena_alloc(&a, (size_t)(nl ? nl : 1) * sizeof(uint16_t));
            props.v.obj.vals = (Wv *)wire_arena_alloc(&a, (size_t)(nl ? nl : 1) * sizeof(Wv));
            if (nl && (!props.v.obj.keys || !props.v.obj.vals)) goto fail;
            { uint16_t i; for (i = 0; i < nl; i++)
                if (rd_u16(&r, &props.v.obj.keys[i]) || dec_value(&r, &a, &props.v.obj.vals[i]))
                    goto fail;
            }
            has_props = 1;
            break;

        case OP_UPDATE:
            if (rd_i32(&r, &id) || rd_u16(&r, &nl)) goto fail;
            props.tag = WV_OBJ; props.v.obj.n = nl;
            props.v.obj.keys = (uint16_t *)wire_arena_alloc(&a, (size_t)(nl ? nl : 1) * sizeof(uint16_t));
            props.v.obj.vals = (Wv *)wire_arena_alloc(&a, (size_t)(nl ? nl : 1) * sizeof(Wv));
            if (nl && (!props.v.obj.keys || !props.v.obj.vals)) goto fail;
            { uint16_t i; for (i = 0; i < nl; i++)
                if (rd_u16(&r, &props.v.obj.keys[i]) || dec_value(&r, &a, &props.v.obj.vals[i]))
                    goto fail;
            }
            has_props = 1;
            break;

        case OP_CHILDREN:
            if (rd_i32(&r, &id) || rd_count(&r, &nk)) goto fail;
            kids = (int32_t *)wire_arena_alloc(&a, (size_t)(nk ? nk : 1) * sizeof(int32_t));
            if (nk && !kids) goto fail;
            { int32_t i; for (i = 0; i < nk; i++)
                if (rd_i32(&r, &kids[i])) goto fail;
            }
            break;

        case OP_DELETE:
            if (rd_count(&r, &nk)) goto fail;
            kids = (int32_t *)wire_arena_alloc(&a, (size_t)(nk ? nk : 1) * sizeof(int32_t));
            if (nk && !kids) goto fail;
            { int32_t i; for (i = 0; i < nk; i++)
                if (rd_i32(&r, &kids[i])) goto fail;
            }
            break;

        case OP_ROOT:
            if (rd_i32(&r, &id)) goto fail;
            break;

        case OP_FOCUS:
            if (rd_u8(&r, &fb) || (fb && rd_i32(&r, &id))) goto fail;
            break;

        case OP_SCROLLTO:
            /* the node and where to scroll it: an object, passed on as
               the op's props */
            if (rd_i32(&r, &id)) goto fail;
            if (dec_value(&r, &a, &props)) goto fail;
            has_props = props.tag == WV_OBJ;
            break;

        case OP_REQUESTFRAME:
            break;

        case OP_MOTION:
            if (rd_count(&r, &nk)) goto fail;
            kids = (int32_t *)wire_arena_alloc(&a, (size_t)(nk ? nk : 1) * sizeof(int32_t));
            if (nk && !kids) goto fail;
            { int32_t i; for (i = 0; i < nk; i++)
                if (rd_i32(&r, &kids[i])) goto fail;
            }
            break;

        case OP_CHILDEDITS:
            if (rd_i32(&r, &id) || rd_count(&r, &ec)) goto fail;
            edits = (OpEdit *)wire_arena_alloc(&a, (size_t)(ec ? ec : 1) * sizeof(OpEdit));
            if (ec && !edits) goto fail;
            nk = 0;
            for (ne = 0; ne < ec; ne++) {
                int32_t keep, del, ins_count, j;
                if (rd_i32(&r, &keep) || rd_i32(&r, &del) || rd_count(&r, &ins_count))
                    goto fail;
                edits[ne].keep = keep;
                edits[ne].del = del;
                edits[ne].ins = NULL;
                edits[ne].nins = ins_count;
                if (ins_count) {
                    int32_t *ins = (int32_t *)wire_arena_alloc(&a, (size_t)ins_count * sizeof(int32_t));
                    if (!ins) goto fail;
                    for (j = 0; j < ins_count; j++)
                        if (rd_i32(&r, &ins[j])) goto fail;
                    edits[ne].ins = ins;
                }
            }
            break;
        }

        cb(op, id, kind, klen, has_props ? &props : NULL,
           kids, nk, edits, ne, ctx);
    }

    wire_arena_free(&a);
    return 0;

fail:
    wire_arena_free(&a);
    return -1;
}

static void count_cb(uint8_t op, int32_t id, const char *kind, size_t klen,
                     const Wv *props, const int32_t *kids, int32_t nk,
                     const OpEdit *edits, int32_t nedits, void *ctx)
{
    (void)id; (void)kind; (void)klen; (void)props;
    (void)kids; (void)nk; (void)edits; (void)nedits;
    ((unsigned long *)ctx)[op]++;
}

int wire_count_ops(const uint8_t *batch, size_t n,
                   unsigned long counts[11], int *version)
{
    if (n < 1) return -1;
    *version = batch[0];
    if (batch[0] != 1) return -1;
    return wire_walk_ops(batch, n, count_cb, counts);
}

/* ---- Wire writer ---- */

void ww_init(WireWriter *w)
{
    w->cap = 256;
    w->len = 0;
    w->buf = (uint8_t *)malloc(w->cap);
}

void ww_free(WireWriter *w)
{
    free(w->buf);
    w->buf = NULL;
    w->len = w->cap = 0;
}

uint8_t *ww_take(WireWriter *w, size_t *out_len)
{
    uint8_t *p = w->buf;
    *out_len = w->len;
    w->buf = NULL;
    w->len = w->cap = 0;
    return p;
}

static void ww_ensure(WireWriter *w, size_t n)
{
    if (w->len + n <= w->cap) return;
    while (w->cap < w->len + n) w->cap *= 2;
    w->buf = (uint8_t *)realloc(w->buf, w->cap);
}

void ww_raw(WireWriter *w, const void *data, size_t n)
{
    ww_ensure(w, n);
    memcpy(w->buf + w->len, data, n);
    w->len += n;
}

void ww_u8(WireWriter *w, uint8_t v)
{
    ww_ensure(w, 1);
    w->buf[w->len++] = v;
}

void ww_u16(WireWriter *w, uint16_t v)
{
    uint8_t b[2];
    b[0] = (uint8_t)v; b[1] = (uint8_t)(v >> 8);
    ww_raw(w, b, 2);
}

void ww_i32(WireWriter *w, int32_t v)
{
    uint8_t b[4];
    put_i32(b, v);
    ww_raw(w, b, 4);
}

void ww_i64(WireWriter *w, int64_t v)
{
    uint8_t b[8]; int i;
    uint64_t u;
    memcpy(&u, &v, 8);
    for (i = 0; i < 8; i++) b[i] = (uint8_t)(u >> (i * 8));
    ww_raw(w, b, 8);
}

void ww_f64(WireWriter *w, double v)
{
    uint64_t bits;
    uint8_t b[8]; int i;
    memcpy(&bits, &v, 8);
    for (i = 0; i < 8; i++) b[i] = (uint8_t)(bits >> (i * 8));
    ww_raw(w, b, 8);
}

/* A double as a wire VALUE: tag 5, then the 8 bytes (ww_f64 alone writes
   only the bytes, which is not a decodable value). */
void ww_real(WireWriter *w, double v)
{
    ww_u8(w, 5);
    ww_f64(w, v);
}

void ww_object(WireWriter *w, int32_t count)
{
    ww_u8(w, 8);
    ww_i32(w, count);
}

void ww_integer(WireWriter *w, int32_t v)
{
    ww_u8(w, 3);
    ww_i32(w, v);
}

void ww_long_integer(WireWriter *w, int64_t v)
{
    ww_u8(w, 4);
    ww_i64(w, v);
}

void ww_string(WireWriter *w, const char *s, size_t len)
{
    ww_u8(w, 6);
    ww_i32(w, (int32_t)len);
    ww_raw(w, s, len);
}

void ww_string_c(WireWriter *w, const char *s)
{
    ww_string(w, s, strlen(s));
}

void ww_bool(WireWriter *w, int val)
{
    ww_u8(w, val ? 2 : 1);
}

void ww_null(WireWriter *w)
{
    ww_u8(w, 0);
}

void ww_sized_bytes(WireWriter *w, const void *data, size_t n)
{
    ww_i32(w, (int32_t)n);
    ww_raw(w, data, n);
}
