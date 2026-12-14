#include "msvc_compat.h"
/*
 * Host module: WebSocket (63) — Binary wire protocol
 *
 * Methods:
 *   289 = close    (Id, CloseCode)
 *   290 = dropEarly (no-op)
 *   291 = open     (Id, Url, Origin)
 *   292 = sendBinary (Id, body)
 *   293 = sendText   (Id, body)
 *   440 = adopt/open (same as 291)
 *
 * Socket events delivered via host_send_event(378 "@ws", args, body).
 * Wire keys: Id=417, Url=422, Origin=441, CloseCode=442, SocketEvent=443
 *
 * The actual socket I/O is done by platform callbacks registered via
 * host_websocket_set_ops(). This module handles wire decoding/encoding
 * and delegates to the platform.
 */
#include "bridge.h"
#include "bridge_modules.h"
#include "wire.h"
#include "experiment_rewrite.h"

#include <stdlib.h>
#include <string.h>
#include <stdio.h>

/* Platform callback interface */
typedef struct {
    int  (*open)(int32_t id, const char *url, size_t url_len,
                 const char *origin, size_t origin_len, void *ctx);
    void (*close)(int32_t id, int32_t code, void *ctx);
    void (*send_binary)(int32_t id, const uint8_t *data, size_t len, void *ctx);
    void (*send_text)(int32_t id, const uint8_t *data, size_t len, void *ctx);
    void *ctx;
} WsOps;

static WsOps g_ws_ops;

/* "@ws" in the guest's event table.  (374 is "@updates": socket events sent
 * there are silently ignored and the gateway never comes up.) */
#define WS_EVENT 378

extern void host_log(const char *msg);

/* Event delivery — provided by host main */
extern void host_send_event(uint16_t event_id,
                            const uint8_t *args, size_t args_len,
                            const uint8_t *body, size_t body_len);

void host_websocket_set_ops(
    int  (*open_fn)(int32_t id, const char *url, size_t url_len,
                    const char *origin, size_t origin_len, void *ctx),
    void (*close_fn)(int32_t id, int32_t code, void *ctx),
    void (*send_binary_fn)(int32_t id, const uint8_t *data, size_t len, void *ctx),
    void (*send_text_fn)(int32_t id, const uint8_t *data, size_t len, void *ctx),
    void *ctx)
{
    g_ws_ops.open = open_fn;
    g_ws_ops.close = close_fn;
    g_ws_ops.send_binary = send_binary_fn;
    g_ws_ops.send_text = send_text_fn;
    g_ws_ops.ctx = ctx;
}

/* ---- Event builders (called by platform layer) ---- */

void host_websocket_event_open(int32_t id)
{
    WireWriter w;
    uint8_t *args;
    size_t args_len;

    ww_init(&w);
    ww_object(&w, 2);
    ww_u16(&w, 417); /* Id */
    ww_integer(&w, id);
    ww_u16(&w, 443); /* SocketEvent */
    ww_string_c(&w, "open");
    args = ww_take(&w, &args_len);

    host_log("[ws] event open");
    host_send_event(WS_EVENT, args, args_len, NULL, 0);
    free(args);
}

void host_websocket_event_text(int32_t id, const uint8_t *data, size_t len)
{
    WireWriter w;
    uint8_t *args;
    size_t args_len;
    char *rewritten = NULL;
    size_t rw_len = 0;
    const uint8_t *body = data;
    size_t body_len = len;

    if (experiment_rewrite_ready((const char *)data, len, &rewritten, &rw_len)) {
        body = (const uint8_t *)rewritten;
        body_len = rw_len;
        host_log("[ws] READY rewritten (text)");
    }

    ww_init(&w);
    ww_object(&w, 2);
    ww_u16(&w, 417); /* Id */
    ww_integer(&w, id);
    ww_u16(&w, 443); /* SocketEvent */
    ww_string_c(&w, "text");
    args = ww_take(&w, &args_len);

    host_send_event(WS_EVENT, args, args_len, body, body_len);
    free(args);
    free(rewritten);
}

void host_websocket_event_binary_ex(int32_t id, const uint8_t *data, size_t len,
                                     int64_t wire_bytes, int64_t received_at,
                                     int64_t decode_ms);

void host_websocket_event_binary(int32_t id, const uint8_t *data, size_t len)
{
    host_websocket_event_binary_ex(id, data, len, -1, 0, 0);
}

void host_websocket_event_binary_ex(int32_t id, const uint8_t *data, size_t len,
                                     int64_t wire_bytes, int64_t received_at,
                                     int64_t decode_ms)
{
    WireWriter w;
    uint8_t *args;
    size_t args_len;
    int has_stats = (wire_bytes >= 0);
    char *rewritten = NULL;
    size_t rw_len = 0;

    /* Decoded gateway JSON delivered as binary: enrol READY like the text path. */
    if (len > 0 && data[0] == '{' &&
        experiment_rewrite_ready((const char *)data, len, &rewritten, &rw_len)) {
        data = (const uint8_t *)rewritten;
        len = rw_len;
        host_log("[ws] READY rewritten (binary)");
    }

    ww_init(&w);
    ww_object(&w, 2 + (has_stats ? 4 : 0));
    ww_u16(&w, 417); /* Id */
    ww_integer(&w, id);
    ww_u16(&w, 443); /* SocketEvent */
    ww_string_c(&w, "binary");
    if (has_stats) {
        ww_u16(&w, 444); /* zstd decompressed flag */
        ww_u8(&w, 2);    /* true */
        ww_u16(&w, 445); /* wire bytes */
        ww_long_integer(&w, wire_bytes);
        ww_u16(&w, 446); /* received timestamp */
        ww_long_integer(&w, received_at);
        ww_u16(&w, 447); /* decode ms */
        ww_long_integer(&w, decode_ms);
    }
    args = ww_take(&w, &args_len);

    host_send_event(WS_EVENT, args, args_len, data, len);
    free(args);
    free(rewritten);
}

void host_websocket_event_close(int32_t id, int32_t code,
                                 const char *reason, size_t reason_len)
{
    WireWriter w;
    uint8_t *args;
    size_t args_len;
    int has_code = (code != 0);
    int has_reason = (reason && reason_len > 0);
    {
        char lb[400];
        snprintf(lb, sizeof(lb), "[ws] event close id=%d code=%d reason=%.*s", (int)id, (int)code,
                 (int)(reason_len > 300 ? 300 : reason_len), reason ? reason : "");
        host_log(lb);
    }

    ww_init(&w);
    ww_object(&w, 2 + has_code + has_reason);
    ww_u16(&w, 417); /* Id */
    ww_integer(&w, id);
    ww_u16(&w, 443); /* SocketEvent */
    ww_string_c(&w, "close");
    if (has_code) {
        ww_u16(&w, 442); /* CloseCode */
        ww_integer(&w, code);
    }
    if (has_reason) {
        ww_u16(&w, 448); /* close reason */
        ww_string(&w, reason, reason_len);
    }
    args = ww_take(&w, &args_len);

    host_send_event(WS_EVENT, args, args_len, NULL, 0);
    free(args);
}

void host_websocket_event_error(int32_t id, const char *message)
{
    WireWriter w;
    uint8_t *args;
    size_t args_len;
    int has_msg = (message && message[0]);
    {
        char lb[600];
        snprintf(lb, sizeof(lb), "[ws] event error id=%d msg=%.500s", (int)id, message ? message : "");
        host_log(lb);
    }

    ww_init(&w);
    ww_object(&w, 2 + has_msg);
    ww_u16(&w, 417); /* Id */
    ww_integer(&w, id);
    ww_u16(&w, 443); /* SocketEvent */
    ww_string_c(&w, "error");
    if (has_msg) {
        ww_u16(&w, 450); /* error detail */
        ww_string_c(&w, message);
    }
    args = ww_take(&w, &args_len);

    host_send_event(WS_EVENT, args, args_len, NULL, 0);
    free(args);
}

/* ---- Invoke handler ---- */

static void handle_open(const FrameHdr *hdr)
{
    WireArena arena;
    Wv decoded;
    const Wv *id_val, *url_val, *origin_val;
    int32_t id;
    const char *url_str;
    size_t url_len;
    const char *origin_str;
    size_t origin_len;

    wire_arena_init(&arena, 4096);
    if (wire_decode_value(hdr->args, hdr->args_len, &arena, &decoded) != 0) {
        wire_arena_free(&arena);
        return;
    }

    id_val = wv_obj_get(&decoded, 417);
    url_val = wv_obj_get(&decoded, 422);
    if (!id_val || id_val->tag != WV_I32 || !url_val || url_val->tag != WV_STR) {
        wire_arena_free(&arena);
        return;
    }
    id = id_val->v.i32;
    url_str = (const char *)url_val->v.str.data;
    url_len = (size_t)url_val->v.str.len;

    origin_val = wv_obj_get(&decoded, 441);
    if (origin_val && origin_val->tag == WV_STR) {
        origin_str = (const char *)origin_val->v.str.data;
        origin_len = (size_t)origin_val->v.str.len;
    } else {
        origin_str = "";
        origin_len = 0;
    }

    {
        char lb[400];
        snprintf(lb, sizeof(lb), "[ws] open id=%d method=%u url=%.*s origin=%.*s",
                 (int)id, (unsigned)hdr->method, (int)(url_len > 200 ? 200 : url_len), url_str,
                 (int)(origin_len > 80 ? 80 : origin_len), origin_str);
        host_log(lb);
    }
    if (g_ws_ops.open)
        g_ws_ops.open(id, url_str, url_len, origin_str, origin_len, g_ws_ops.ctx);

    wire_arena_free(&arena);
}

static void handle_close(const FrameHdr *hdr)
{
    WireArena arena;
    Wv decoded;
    const Wv *id_val, *code_val;
    int32_t id;
    int32_t code = 1000;

    wire_arena_init(&arena, 4096);
    if (wire_decode_value(hdr->args, hdr->args_len, &arena, &decoded) != 0) {
        wire_arena_free(&arena);
        return;
    }

    id_val = wv_obj_get(&decoded, 417);
    if (!id_val || id_val->tag != WV_I32) {
        wire_arena_free(&arena);
        return;
    }
    id = id_val->v.i32;

    code_val = wv_obj_get(&decoded, 442);
    if (code_val && code_val->tag == WV_I32)
        code = code_val->v.i32;

    {
        char lb[100];
        snprintf(lb, sizeof(lb), "[ws] close id=%d code=%d", (int)id, (int)code);
        host_log(lb);
    }
    if (g_ws_ops.close)
        g_ws_ops.close(id, code, g_ws_ops.ctx);

    wire_arena_free(&arena);
}

static void handle_send(const FrameHdr *hdr, int is_text)
{
    WireArena arena;
    Wv decoded;
    const Wv *id_val;
    int32_t id;

    wire_arena_init(&arena, 4096);
    if (wire_decode_value(hdr->args, hdr->args_len, &arena, &decoded) != 0) {
        wire_arena_free(&arena);
        return;
    }

    id_val = wv_obj_get(&decoded, 417);
    if (!id_val || id_val->tag != WV_I32) {
        wire_arena_free(&arena);
        return;
    }
    id = id_val->v.i32;

    {
        /* The size, and of a text frame the number after "op" (the kind
           of gateway message): never anything else of what is sent. */
        static int s_sends = 0;
        if (s_sends < 3000) {
            char lb[100];
            int op = -1;
            size_t i, n = hdr->body_len < 96 ? hdr->body_len : 96;
            const char *b = (const char *)hdr->body;
            s_sends++;
            for (i = 0; is_text && b && i + 5 < n; i++) {
                if (memcmp(b + i, "\"op\":", 5) == 0) {
                    size_t k = i + 5;
                    op = 0;
                    while (k < n && b[k] == ' ') k++;
                    while (k < n && b[k] >= '0' && b[k] <= '9') op = op * 10 + (b[k++] - '0');
                    break;
                }
            }
            snprintf(lb, sizeof(lb), "[ws] send id=%d %s %u bytes op=%d", (int)id,
                     is_text ? "text" : "binary", (unsigned)hdr->body_len, op);
            host_log(lb);
        }
    }
    if (is_text) {
        if (g_ws_ops.send_text)
            g_ws_ops.send_text(id, hdr->body, hdr->body_len, g_ws_ops.ctx);
    } else {
        if (g_ws_ops.send_binary)
            g_ws_ops.send_binary(id, hdr->body, hdr->body_len, g_ws_ops.ctx);
    }

    wire_arena_free(&arena);
}

static jobject websocket_handler(JNIEnv *env, const FrameHdr *hdr, void *ctx)
{
    (void)env;
    (void)ctx;

    switch (hdr->method) {
    case 291: /* open */
    case 440: /* adopt/open */
        handle_open(hdr);
        break;
    case 289: /* close */
        handle_close(hdr);
        break;
    case 292: /* sendBinary */
        handle_send(hdr, 0);
        break;
    case 293: /* sendText */
        handle_send(hdr, 1);
        break;
    case 290: /* dropEarly — no-op */
        break;
    default:
        break;
    }

    return NULL;
}

void host_websocket_register(void)
{
    bridge_register_module(63, websocket_handler, NULL);
}
