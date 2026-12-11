/*
 * wire.h — Phoenix binary wire codec.
 * Frame parse, kind-2 reply build, op walk, Value decode.
 * Ported from phoenix-qt for WP8.1 (C89/MSVC compatible).
 */
#ifndef WIRE_H
#define WIRE_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* ---- Frame header ---- */

typedef struct {
    uint8_t  kind;       /* 1=call, 2=reply, 3=event, 4=dispatch */
    uint16_t module;
    uint16_t method;
    int32_t  req;
    int32_t  args_len;
    const uint8_t *args;
    const uint8_t *body;
    size_t   body_len;
} FrameHdr;

/* 0 ok, -1 malformed. Validates kind 1..4 and args_len bounds. */
int wire_parse_frame(const uint8_t *f, size_t n, FrameHdr *out);

/* Kind-2 reply: 16-byte header + args + body. Caller frees with free(). */
void wire_build_reply(uint8_t **out, size_t *outn,
                      uint16_t mod, uint16_t meth, int32_t req,
                      const uint8_t *args, size_t an,
                      const uint8_t *body, size_t bn);

/* Kind-3 event frame: 4-byte zero prefix + event_id + 0 + 0 + sized-args + body */
void wire_build_event(uint8_t **out, size_t *outn,
                      uint16_t event_id,
                      const uint8_t *args, size_t an,
                      const uint8_t *body, size_t bn);

/* ---- Value decode (tags 0-12) ---- */

typedef enum {
    WV_NULL,    /* 0 */
    WV_BOOL,    /* 1=false, 2=true */
    WV_I32,     /* 3 */
    WV_I64,     /* 4 */
    WV_F64,     /* 5 */
    WV_STR,     /* 6: len-prefixed bytes, points into source */
    WV_ARR,     /* 7 */
    WV_OBJ,     /* 8: u16 keys */
    WV_RECT,    /* 9: 4x f32 */
    WV_MAP,     /* 10: string keys */
    WV_WORDS,   /* 11: i32 array */
    WV_WPATCH   /* 12: word patch */
} WvTag;

typedef struct Wv Wv;
struct Wv {
    WvTag tag;
    union {
        int boolean;
        int32_t i32;
        int64_t i64;
        double f64;
        struct { const uint8_t *data; int32_t len; } str;
        struct { Wv *items; int32_t n; } arr;
        struct { uint16_t *keys; Wv *vals; int32_t n; } obj;
        float rect[4];
        struct { Wv *keys; Wv *vals; int32_t n; } map;
        struct { int32_t *words; int32_t n; } words;
        struct { int32_t list; uint16_t *idx; int32_t *wds; uint16_t n; } wpatch;
    } v;
};

/* Bump allocator: batch lifetime, no per-value free. */
typedef struct {
    uint8_t *base, *ptr, *end;
} WireArena;

void wire_arena_init(WireArena *a, size_t cap);
void wire_arena_free(WireArena *a);
void *wire_arena_alloc(WireArena *a, size_t n);

/* Decode one Value. Strings point into [p, p+n). 0 ok, -1 bad/OOM. */
int wire_decode_value(const uint8_t *p, size_t n, WireArena *a, Wv *out);

/* Obj lookup by u16 key. NULL if absent. */
const Wv *wv_obj_get(const Wv *obj, uint16_t key);

/* Map lookup by C string key. NULL if absent. */
const Wv *wv_map_get(const Wv *map, const char *key);

/* ---- Op walk ---- */

/* Op codes */
#define OP_CREATE       1
#define OP_UPDATE       2
#define OP_CHILDREN     3
#define OP_DELETE       4
#define OP_ROOT         5
#define OP_FOCUS        6
#define OP_SCROLLTO     7
#define OP_REQUESTFRAME 8
#define OP_MOTION       9
#define OP_CHILDEDITS  10

typedef struct {
    int32_t keep, del;
    const int32_t *ins;
    int32_t nins;
} OpEdit;

typedef void (*op_callback)(uint8_t op, int32_t id,
                            const char *kind, size_t kind_len,
                            const Wv *props,
                            const int32_t *kids, int32_t nkids,
                            const OpEdit *edits, int32_t nedits,
                            void *ctx);

/* Walk an applyOps batch. Returns 0 ok, -1 on error.
 * First byte must be version==1. */
int wire_walk_ops(const uint8_t *batch, size_t n, op_callback cb, void *ctx);

/* Count ops per type. counts[1..10]. Returns 0 ok, -1 error. */
int wire_count_ops(const uint8_t *batch, size_t n,
                   unsigned long counts[11], int *version);

/* ---- Wire writer (for building args/replies) ---- */

typedef struct {
    uint8_t *buf;
    size_t len;
    size_t cap;
} WireWriter;

void ww_init(WireWriter *w);
void ww_free(WireWriter *w);
uint8_t *ww_take(WireWriter *w, size_t *out_len);

void ww_raw(WireWriter *w, const void *data, size_t n);
void ww_u8(WireWriter *w, uint8_t v);
void ww_u16(WireWriter *w, uint16_t v);
void ww_i32(WireWriter *w, int32_t v);
void ww_i64(WireWriter *w, int64_t v);
void ww_f64(WireWriter *w, double v);
void ww_real(WireWriter *w, double v);   /* tagged value: u8(5) + f64 */
void ww_object(WireWriter *w, int32_t count);
void ww_integer(WireWriter *w, int32_t v);
void ww_long_integer(WireWriter *w, int64_t v);
void ww_string(WireWriter *w, const char *s, size_t len);
void ww_string_c(WireWriter *w, const char *s);
void ww_bool(WireWriter *w, int val);
void ww_null(WireWriter *w);
void ww_sized_bytes(WireWriter *w, const void *data, size_t n);

#ifdef __cplusplus
}
#endif

#endif /* WIRE_H */
