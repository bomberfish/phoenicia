/*
 * mock_guest.c -- Simulates the Phoenix guest for dev testing.
 *
 * Exercises host modules via bridge_invoke() and sends ops batches
 * to populate the view tree, without loading the real ARM .so.
 */
#include "mock_guest.h"
#include "bridge.h"
#include "bridge_jni.h"
#include "wire.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ---- Little-endian helpers ---- */

static void wr_u8(uint8_t **p, uint8_t v)
{
    *(*p)++ = v;
}

static void wr_u16(uint8_t **p, uint16_t v)
{
    *(*p)++ = (uint8_t)(v);
    *(*p)++ = (uint8_t)(v >> 8);
}

static void wr_i32(uint8_t **p, int32_t v)
{
    uint32_t u = (uint32_t)v;
    *(*p)++ = (uint8_t)(u);
    *(*p)++ = (uint8_t)(u >> 8);
    *(*p)++ = (uint8_t)(u >> 16);
    *(*p)++ = (uint8_t)(u >> 24);
}

/* Build a kind-1 invoke frame. Caller frees returned buffer. */
static uint8_t *build_invoke(uint16_t module, uint16_t method, int32_t req,
                             const uint8_t *args, size_t args_len,
                             size_t *out_len)
{
    size_t total = 16 + args_len;
    uint8_t *buf = (uint8_t *)malloc(total);
    uint8_t *p = buf;

    wr_u8(&p, 1);            /* kind = call */
    wr_u8(&p, 0);            /* pad */
    wr_u16(&p, module);
    wr_u16(&p, method);
    wr_u16(&p, 0);           /* reserved */
    wr_i32(&p, req);
    wr_i32(&p, (int32_t)args_len);
    if (args_len)
        memcpy(p, args, args_len);

    *out_len = total;
    return buf;
}

/* Send an invoke and print info about the reply. */
static void mock_invoke(const char *label, uint16_t module, uint16_t method,
                        int32_t req, const uint8_t *args, size_t args_len)
{
    size_t frame_len;
    uint8_t *frame;
    jobject reply;

    frame = build_invoke(module, method, req, args, args_len, &frame_len);
    fprintf(stderr, "[mock] invoke %s: mod=%u meth=%u req=%d args=%zu\n",
            label, module, method, req, args_len);

    reply = bridge_invoke(host_env(), frame, frame_len);
    if (reply) {
        fprintf(stderr, "[mock]   -> got reply (%p)\n", (void *)reply);
        free(reply);
    } else {
        fprintf(stderr, "[mock]   -> NULL (fire-and-forget)\n");
    }
    free(frame);
}

/* ---- Ops batch builder ---- */

typedef struct {
    uint8_t *buf;
    size_t len;
    size_t cap;
} OpsBuf;

static void ops_init(OpsBuf *b)
{
    b->cap = 4096;
    b->buf = (uint8_t *)malloc(b->cap);
    b->len = 0;
    /* version byte */
    b->buf[b->len++] = 1;
}

static void ops_ensure(OpsBuf *b, size_t need)
{
    while (b->len + need > b->cap) {
        b->cap *= 2;
        b->buf = (uint8_t *)realloc(b->buf, b->cap);
    }
}

static void ops_u8(OpsBuf *b, uint8_t v)
{
    ops_ensure(b, 1);
    b->buf[b->len++] = v;
}

static void ops_u16(OpsBuf *b, uint16_t v)
{
    ops_ensure(b, 2);
    uint8_t *p = b->buf + b->len;
    wr_u16(&p, v);
    b->len += 2;
}

static void ops_i32(OpsBuf *b, int32_t v)
{
    ops_ensure(b, 4);
    uint8_t *p = b->buf + b->len;
    wr_i32(&p, v);
    b->len += 4;
}

static void ops_bytes(OpsBuf *b, const uint8_t *data, size_t n)
{
    ops_ensure(b, n);
    memcpy(b->buf + b->len, data, n);
    b->len += n;
}

/* Write a tagged wire string value: tag(6) + i32 len + bytes */
static void ops_wire_str(OpsBuf *b, const char *s)
{
    size_t slen = strlen(s);
    ops_u8(b, 6); /* WV_STR */
    ops_i32(b, (int32_t)slen);
    ops_bytes(b, (const uint8_t *)s, slen);
}

/*
 * OP_CREATE: op(1), id(i32), kind_len(u16), kind(bytes),
 *            then inline props: count(u16), [key(u16), tagged_value]...
 * No WV_OBJ tag — wire_walk_ops reads the u16 count directly.
 */
static void ops_create_empty(OpsBuf *b, int32_t id, const char *kind)
{
    size_t klen = strlen(kind);
    ops_u8(b, OP_CREATE);
    ops_i32(b, id);
    ops_u16(b, (uint16_t)klen);
    ops_bytes(b, (const uint8_t *)kind, klen);
    ops_u16(b, 0); /* 0 props */
}

static void ops_create_text(OpsBuf *b, int32_t id, const char *kind,
                            const char *text)
{
    size_t klen = strlen(kind);
    ops_u8(b, OP_CREATE);
    ops_i32(b, id);
    ops_u16(b, (uint16_t)klen);
    ops_bytes(b, (const uint8_t *)kind, klen);
    ops_u16(b, 1);    /* 1 prop */
    ops_u16(b, 499);  /* text key */
    ops_wire_str(b, text);
}

/* OP_CHILDREN: op(3), id(i32), nkids(i32), kid_ids(i32[]) */
static void ops_children(OpsBuf *b, int32_t id,
                         const int32_t *kids, int32_t nkids)
{
    int32_t i;
    ops_u8(b, OP_CHILDREN);
    ops_i32(b, id);
    ops_i32(b, nkids);
    for (i = 0; i < nkids; i++)
        ops_i32(b, kids[i]);
}

/* OP_ROOT: op(5), id(i32) */
static void ops_root(OpsBuf *b, int32_t id)
{
    ops_u8(b, OP_ROOT);
    ops_i32(b, id);
}

static void ops_free(OpsBuf *b)
{
    free(b->buf);
    b->buf = NULL;
    b->len = b->cap = 0;
}

/* ---- Build wire args for invoke ---- */

static void make_empty_args(uint8_t **out, size_t *out_len)
{
    WireWriter w;
    ww_init(&w);
    ww_object(&w, 0);
    *out = ww_take(&w, out_len);
}

static void make_storage_get_args(const char *key, uint8_t **out, size_t *out_len)
{
    WireWriter w;
    ww_init(&w);
    ww_object(&w, 1);
    ww_u16(&w, 405); /* StorageKey */
    ww_string_c(&w, key);
    *out = ww_take(&w, out_len);
}

/* ================================================================== */

int mock_guest_run(void (*apply_ops)(const uint8_t *, size_t, void *), void *ctx)
{
    uint8_t *args;
    size_t args_len;
    OpsBuf ops;
    int32_t kids12[] = {2};
    int32_t kids23[] = {3, 4};
    int32_t kids45[] = {5};

    fprintf(stderr, "\n[mock] === Mock guest starting ===\n\n");

    /* 1. Query DeviceInfo (module 24, method 114) */
    make_empty_args(&args, &args_len);
    mock_invoke("DeviceInfo.getDeviceInfo", 24, 114, 1, args, args_len);
    free(args);

    /* 2. Query Storage (module 52, method 198=get) for saved token */
    make_storage_get_args("token", &args, &args_len);
    mock_invoke("Storage.get(token)", 52, 198, 2, args, args_len);
    free(args);

    /* 3. Query Orientation (module 44, method 170) */
    make_empty_args(&args, &args_len);
    mock_invoke("Orientation.getOrientation", 44, 170, 3, args, args_len);
    free(args);

    /* 4. Query HostRules signInRequired (module 1183, method 1634) */
    make_empty_args(&args, &args_len);
    mock_invoke("HostRules.signInRequired", 1183, 1634, 4, args, args_len);
    free(args);

    /* 5. Build ops batch to create a simple view tree */
    fprintf(stderr, "\n[mock] Building ops batch...\n");

    ops_init(&ops);

    /* Create root View (id=1) */
    ops_create_empty(&ops, 1, "View");

    /* Create app container View (id=2) */
    ops_create_empty(&ops, 2, "View");

    /* Create title Text (id=3, text="WP Discord Mock") */
    ops_create_text(&ops, 3, "Text", "WP Discord Mock");

    /* Create message list View (id=4) */
    ops_create_empty(&ops, 4, "View");

    /* Create message Text (id=5, text="Hello from mock guest!") */
    ops_create_text(&ops, 5, "Text", "Hello from mock guest!");

    /* Set children: 1->[2], 2->[3,4], 4->[5] */
    ops_children(&ops, 1, kids12, 1);
    ops_children(&ops, 2, kids23, 2);
    ops_children(&ops, 4, kids45, 1);

    /* Set root */
    ops_root(&ops, 1);

    /* Deliver the ops batch */
    fprintf(stderr, "[mock] Sending ops batch (%zu bytes, version=%d)\n",
            ops.len, ops.buf[0]);
    apply_ops(ops.buf, ops.len, ctx);
    ops_free(&ops);

    fprintf(stderr, "\n[mock] === Mock guest finished ===\n\n");
    return 0;
}
