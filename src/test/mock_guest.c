#include "msvc_compat.h"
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
#include "host_input_events.h"
#include "host_events.h"
#include "view_tree.h"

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

/* Write a tagged wire bool value: tag 1=false, 2=true (single byte). */
static void ops_wire_bool(OpsBuf *b, int val)
{
    ops_u8(b, val ? 2 : 1);
}

/* Write a tagged wire array of strings: tag(7) + i32 count + [str...] */
static void ops_wire_str_array(OpsBuf *b, const char **strs, int count)
{
    int i;
    ops_u8(b, 7); /* WV_ARR */
    ops_i32(b, count);
    for (i = 0; i < count; i++)
        ops_wire_str(b, strs[i]);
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

/* Create a TextInput node with a placeholder string prop.
 * If secure is non-zero, also sets the secure(448) bool prop. */
static void ops_create_input(OpsBuf *b, int32_t id,
                             const char *placeholder, int secure)
{
    const char *kind = "input";
    size_t klen = strlen(kind);
    static const char *input_events[] = {"changeText", "submit", "focus", "blur"};
    ops_u8(b, OP_CREATE);
    ops_i32(b, id);
    ops_u16(b, (uint16_t)klen);
    ops_bytes(b, (const uint8_t *)kind, klen);
    ops_u16(b, secure ? 3 : 2); /* prop count: placeholder + on + maybe secure */
    ops_u16(b, 354);            /* placeholder key */
    ops_wire_str(b, placeholder);
    ops_u16(b, 320);            /* on key */
    ops_wire_str_array(b, input_events, 4);
    if (secure) {
        ops_u16(b, 445);        /* secure key */
        ops_wire_bool(b, 1);
    }
}

/* Create a View node with pressable=true and on=["press"]. */
static void ops_create_pressable(OpsBuf *b, int32_t id)
{
    const char *kind = "view";
    size_t klen = strlen(kind);
    static const char *press_events[] = {"press"};
    ops_u8(b, OP_CREATE);
    ops_i32(b, id);
    ops_u16(b, (uint16_t)klen);
    ops_bytes(b, (const uint8_t *)kind, klen);
    ops_u16(b, 2);    /* 2 props: pressable + on */
    ops_u16(b, 382);  /* pressable key */
    ops_wire_bool(b, 1);
    ops_u16(b, 320);  /* on key */
    ops_wire_str_array(b, press_events, 1);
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

/*
 * OP_CREATE with N props — writes the header; caller appends props inline.
 */
static void ops_create_begin(OpsBuf *b, int32_t id, const char *kind,
                             uint16_t nprops)
{
    size_t klen = strlen(kind);
    ops_u8(b, OP_CREATE);
    ops_i32(b, id);
    ops_u16(b, (uint16_t)klen);
    ops_bytes(b, (const uint8_t *)kind, klen);
    ops_u16(b, nprops);
}

/* Write a tagged wire i32 value: tag(3) + i32 */
static void ops_wire_i32(OpsBuf *b, int32_t v)
{
    ops_u8(b, 3); /* WV_I32 */
    ops_i32(b, v);
}

/* Write a tagged wire i64 value: tag(4) + i64 (little-endian) */
static void ops_wire_i64(OpsBuf *b, int64_t v)
{
    uint64_t u = (uint64_t)v;
    ops_u8(b, 4); /* WV_I64 */
    ops_ensure(b, 8);
    b->buf[b->len++] = (uint8_t)(u);
    b->buf[b->len++] = (uint8_t)(u >> 8);
    b->buf[b->len++] = (uint8_t)(u >> 16);
    b->buf[b->len++] = (uint8_t)(u >> 24);
    b->buf[b->len++] = (uint8_t)(u >> 32);
    b->buf[b->len++] = (uint8_t)(u >> 40);
    b->buf[b->len++] = (uint8_t)(u >> 48);
    b->buf[b->len++] = (uint8_t)(u >> 56);
}

/* Write a tagged wire object header: tag(8) + i32 count
 * Caller appends key(u16)/value pairs inline. */
static void ops_wire_obj(OpsBuf *b, int32_t count)
{
    ops_u8(b, 8); /* WV_OBJ */
    ops_i32(b, count);
}

/*
 * OP_UPDATE: op(2), id(i32), then inline props: count(u16), [key(u16), tagged_value]...
 * Writes header; caller appends props.
 */
static void ops_update_begin(OpsBuf *b, int32_t id, uint16_t nprops)
{
    ops_u8(b, OP_UPDATE);
    ops_i32(b, id);
    ops_u16(b, nprops);
}

/* OP_DELETE: op(4), count(i32), [ids(i32)...] */
static void ops_delete(OpsBuf *b, int32_t id)
{
    ops_u8(b, OP_DELETE);
    ops_i32(b, 1);
    ops_i32(b, id);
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

static void make_storage_set_args(const char *key, const char *val,
                                  uint8_t **out, size_t *out_len)
{
    WireWriter w;
    ww_init(&w);
    ww_object(&w, 2);
    ww_u16(&w, 405); /* StorageKey */
    ww_string_c(&w, key);
    ww_u16(&w, 630); /* value */
    ww_string_c(&w, val);
    *out = ww_take(&w, out_len);
}

static void make_networking_request_args(int32_t id, const char *method,
                                         const char *url,
                                         uint8_t **out, size_t *out_len)
{
    WireWriter w;
    ww_init(&w);
    ww_object(&w, 4);
    ww_u16(&w, 417); /* Id */
    ww_integer(&w, id);
    ww_u16(&w, 421); /* Method */
    ww_string_c(&w, method);
    ww_u16(&w, 422); /* Url */
    ww_string_c(&w, url);
    ww_u16(&w, 425); /* FollowRedirects */
    ww_bool(&w, 1);
    *out = ww_take(&w, out_len);
}

/* ================================================================== */

/*
 * Build login screen view tree.
 *
 * navigator (200)
 *   +-- stack (201)
 *       +-- text "Discord" (202)       — title
 *       +-- text "Log in to continue" (203) — subtitle
 *       +-- input (204)                — email, placeholder "Email"
 *       +-- input (205)                — password, secure + placeholder "Password"
 *       +-- view (206)                 — login button (pressable)
 *       |   +-- text "Log In" (207)
 *       +-- text "" (208)              — error message area
 */
static void build_login_tree(OpsBuf *ops)
{
    /* Navigator root */
    ops_create_empty(ops, 200, "navigator");

    /* Stack container */
    ops_create_empty(ops, 201, "stack");

    /* Title */
    ops_create_text(ops, 202, "text", "Discord");

    /* Subtitle */
    ops_create_text(ops, 203, "text", "Log in to continue");

    /* Email input with placeholder + enabled + on */
    {
        static const char *input_ev[] = {"changeText", "submit", "focus", "blur"};
        ops_create_begin(ops, 204, "input", 3);
        ops_u16(ops, 354);  /* placeholder */
        ops_wire_str(ops, "Email");
        ops_u16(ops, 175);  /* enabled */
        ops_wire_bool(ops, 1);
        ops_u16(ops, 320);  /* on */
        ops_wire_str_array(ops, input_ev, 4);
    }

    /* Password input: placeholder + secure + enabled + on */
    {
        static const char *input_ev[] = {"changeText", "submit", "focus", "blur"};
        ops_create_begin(ops, 205, "input", 4);
        ops_u16(ops, 354);  /* placeholder */
        ops_wire_str(ops, "Password");
        ops_u16(ops, 445);  /* secure */
        ops_wire_bool(ops, 1);
        ops_u16(ops, 175);  /* enabled */
        ops_wire_bool(ops, 1);
        ops_u16(ops, 320);  /* on */
        ops_wire_str_array(ops, input_ev, 4);
    }

    /* Login button (view with pressable + press + on) */
    {
        static const char *press_ev[] = {"press"};
        ops_create_begin(ops, 206, "view", 3);
        ops_u16(ops, 614);  /* press */
        ops_wire_bool(ops, 1);
        ops_u16(ops, 382);  /* pressable */
        ops_wire_bool(ops, 1);
        ops_u16(ops, 320);  /* on */
        ops_wire_str_array(ops, press_ev, 1);
    }

    ops_create_text(ops, 207, "text", "Log In");

    /* Error text (empty initially) */
    ops_create_text(ops, 208, "text", "");

    /* Wire up children */
    {
        int32_t nav_kids[]   = {201};
        int32_t stack_kids[] = {202, 203, 204, 205, 206, 208};
        int32_t btn_kids[]   = {207};

        ops_children(ops, 200, nav_kids, 1);
        ops_children(ops, 201, stack_kids, 6);
        ops_children(ops, 206, btn_kids, 1);
    }

    ops_root(ops, 200);
}

/*
 * Build chat view tree — replaces login screen after auth.
 *
 *   1 view (root)
 *   +-- 10 view (sidebar)
 *   |   +-- 11 text "# general"
 *   |   +-- 12 text "# random"
 *   |   +-- 13 text "# announcements"
 *   +-- 20 view (main panel)
 *       +-- 21 text "general"
 *       +-- 30 scroll (message list)
 *       |   +-- 100..122 (messages)
 *       +-- 40 input (compose box)
 */
static void build_chat_tree(OpsBuf *ops)
{
    ops_create_empty(ops, 1, "view");
    ops_create_empty(ops, 10, "view");
    ops_create_text(ops, 11, "text", "# general");
    ops_create_text(ops, 12, "text", "# random");
    ops_create_text(ops, 13, "text", "# announcements");
    ops_create_empty(ops, 20, "view");
    ops_create_text(ops, 21, "text", "general");
    ops_create_empty(ops, 30, "scroll");
    ops_create_empty(ops, 100, "view");
    ops_create_text(ops, 101, "text", "Alice");
    ops_create_text(ops, 102, "text", "Hey everyone!");
    ops_create_empty(ops, 110, "view");
    ops_create_text(ops, 111, "text", "Bob");
    ops_create_text(ops, 112, "text", "What's up?");
    ops_create_empty(ops, 120, "view");
    ops_create_text(ops, 121, "text", "Alice");
    ops_create_text(ops, 122, "text", "Working on the Phoenicia client :)");

    /* Compose box with placeholder */
    ops_create_begin(ops, 40, "input", 1);
    ops_u16(ops, 354);  /* placeholder */
    ops_wire_str(ops, "Message #general");

    {
        int32_t root_kids[]    = {10, 20};
        int32_t sidebar_kids[] = {11, 12, 13};
        int32_t main_kids[]    = {21, 30, 40};
        int32_t scroll_kids[]  = {100, 110, 120};
        int32_t msg1_kids[]    = {101, 102};
        int32_t msg2_kids[]    = {111, 112};
        int32_t msg3_kids[]    = {121, 122};

        ops_children(ops, 1, root_kids, 2);
        ops_children(ops, 10, sidebar_kids, 3);
        ops_children(ops, 20, main_kids, 3);
        ops_children(ops, 30, scroll_kids, 3);
        ops_children(ops, 100, msg1_kids, 2);
        ops_children(ops, 110, msg2_kids, 2);
        ops_children(ops, 120, msg3_kids, 2);
    }

    ops_root(ops, 1);
}

/*
 * mock_guest_run_login -- Exercises the login flow only.
 *
 * Makes the same initial invocations the real guest does on cold start
 * (HostRules.signInRequired, DeviceInfo, Storage.get("token")),
 * then builds an ops batch for the Discord login screen and stops.
 */
int mock_guest_run_login(void (*apply_ops)(const uint8_t *, size_t, void *),
                         void *ctx)
{
    uint8_t *args;
    size_t args_len;
    OpsBuf ops;

    fprintf(stderr, "\n[mock] === Mock guest starting (login flow) ===\n\n");

    /* 1. HostRules.signInRequired (mod=1183, meth=1634)
     *    Real guest checks this first; reply is false (no forced sign-in). */
    make_empty_args(&args, &args_len);
    mock_invoke("HostRules.signInRequired", 1183, 1634, 1, args, args_len);
    free(args);

    /* 2. DeviceInfo.constants (mod=24, meth=114) */
    make_empty_args(&args, &args_len);
    mock_invoke("DeviceInfo.constants", 24, 114, 2, args, args_len);
    free(args);

    /* 3. Storage.get("token") (mod=52, meth=214)
     *    Reply is "not found" -> triggers login UI. */
    make_storage_get_args("token", &args, &args_len);
    mock_invoke("Storage.get(token)", 52, 214, 3, args, args_len);
    free(args);

    /* 4. Build ops batch for the Discord login screen.
     *
     * Tree structure:
     *   1 View (root container)
     *   +-- 2 Text "Welcome back!"
     *   +-- 3 Text "Log in to continue"
     *   +-- 4 TextInput (email, placeholder="Email")
     *   +-- 5 TextInput (password, placeholder="Password", secure=true)
     *   +-- 6 View (login button, pressable=true)
     *   |   +-- 7 Text "Log In"
     */
    fprintf(stderr, "\n[mock] Building ops batch (login screen)...\n");
    ops_init(&ops);

    ops_create_empty(&ops, 1, "view");
    ops_create_text(&ops, 2, "text", "Welcome back!");
    ops_create_text(&ops, 3, "text", "Log in to continue");
    ops_create_input(&ops, 4, "Email", 0);
    ops_create_input(&ops, 5, "Password", 1);
    ops_create_pressable(&ops, 6);
    ops_create_text(&ops, 7, "text", "Log In");

    {
        int32_t root_kids[] = {2, 3, 4, 5, 6};
        int32_t btn_kids[] = {7};

        ops_children(&ops, 1, root_kids, 5);
        ops_children(&ops, 6, btn_kids, 1);
    }

    ops_root(&ops, 1);

    /* Deliver the ops batch */
    fprintf(stderr, "[mock] Sending ops batch (%zu bytes, version=%d)\n",
            ops.len, ops.buf[0]);
    apply_ops(ops.buf, ops.len, ctx);
    ops_free(&ops);

    fprintf(stderr, "\n[mock] Login view tree:\n");
    fprintf(stderr, "  1 View (root)\n");
    fprintf(stderr, "  +-- 2 Text \"Welcome back!\"\n");
    fprintf(stderr, "  +-- 3 Text \"Log in to continue\"\n");
    fprintf(stderr, "  +-- 4 TextInput [placeholder=\"Email\"]\n");
    fprintf(stderr, "  +-- 5 TextInput [placeholder=\"Password\", secure]\n");
    fprintf(stderr, "  +-- 6 View [pressable] (login button)\n");
    fprintf(stderr, "      +-- 7 Text \"Log In\"\n");
    /* 5. Simulate user input: type email, type password, press Log In.
     *    These enqueue view event frames via host_input_events, then
     *    host_events_drain() delivers them on the main thread. */
    fprintf(stderr, "\n[mock] Simulating user input...\n");

    fprintf(stderr, "[mock] Typing email: user@example.com\n");
    host_input_text_change(4, "user@example.com", 16);
    host_events_drain();

    fprintf(stderr, "[mock] Typing password: ********\n");
    host_input_text_change(5, "hunter2", 7);
    host_events_drain();

    fprintf(stderr, "[mock] Pressing Log In button\n");
    host_press(6);
    host_events_drain();

    fprintf(stderr, "[mock] Input events delivered successfully.\n");

    /* 6. Test forceValue: guest sends UPDATE with PROP_FORCE_VALUE to clear
     *    the email field programmatically. This exercises the extraction path
     *    in view_tree.c and would set TextBox.Text on WP8.1. */
    fprintf(stderr, "\n[mock] Testing forceValue: clearing email field (node 4)...\n");
    {
        OpsBuf fv_ops;
        ops_init(&fv_ops);

        /*
         * OP_UPDATE node 4 with 1 prop: PROP_FORCE_VALUE(209) = object {
         *   key_100: i64 seq = (1LL << 40) + 1,
         *   key_499: string text = "",
         *   key_200: i32 start = 0,
         *   key_201: i32 end = 0,
         *   key_811: i64 eventCount = 2
         * }
         *
         * We use arbitrary key indices for seq(100), start(200), end(201)
         * since the extraction identifies them by wire type, not key.
         */
        ops_update_begin(&fv_ops, 4, 1);       /* UPDATE node 4, 1 prop */
        ops_u16(&fv_ops, 209);                   /* PROP_FORCE_VALUE key */
        ops_wire_obj(&fv_ops, 5);                /* object with 5 fields */

        /* seq (i64, not key 811 → identified as seq) */
        ops_u16(&fv_ops, 100);                   /* arbitrary key for seq */
        ops_wire_i64(&fv_ops, (1LL << 40) + 1);

        /* text (string at key 499) */
        ops_u16(&fv_ops, 499);                   /* PROP_TEXT */
        ops_wire_str(&fv_ops, "");                /* clear the field */

        /* start (i32, first → start) */
        ops_u16(&fv_ops, 200);
        ops_wire_i32(&fv_ops, 0);

        /* end (i32, second → end) */
        ops_u16(&fv_ops, 201);
        ops_wire_i32(&fv_ops, 0);

        /* eventCount (i64 at key 811) */
        ops_u16(&fv_ops, 811);
        ops_wire_i64(&fv_ops, 2);

        /* Apply the ops batch */
        apply_ops(fv_ops.buf, fv_ops.len, ctx);
        ops_free(&fv_ops);

        /* Verify extraction */
        {
            const ViewNode *email_node = view_tree_get(4);
            const ForceValue *fv = email_node
                                   ? view_tree_node_force_value(email_node)
                                   : NULL;
            if (fv) {
                fprintf(stderr, "[mock] forceValue OK: seq=%lld text=\"%s\" "
                        "start=%d end=%d eventCount=%lld\n",
                        (long long)fv->seq,
                        fv->text ? fv->text : "(null)",
                        (int)fv->start,
                        (int)fv->end,
                        (long long)fv->event_count);
            } else {
                fprintf(stderr, "[mock] ERROR: forceValue not extracted!\n");
            }
        }
    }

    fprintf(stderr, "\n[mock] === Mock guest finished (login flow) ===\n\n");
    return 0;
}

/* ================================================================== */

/*
 * mock_guest_run_chat -- Full login-to-chat mock scenario.
 *
 * Runs bootstrap queries, displays the login screen, simulates
 * credential entry and auth, then transitions to the chat view.
 * Accessible via --mock-chat.
 */
int mock_guest_run_chat(void (*apply_ops)(const uint8_t *, size_t, void *),
                        void *ctx)
{
    uint8_t *args;
    size_t args_len;
    OpsBuf ops;
    int32_t req_id = 1;

    fprintf(stderr, "\n[mock] === Mock guest starting (chat flow) ===\n\n");

    /* ---- Phase 1: Bootstrap queries ---- */

    make_empty_args(&args, &args_len);
    mock_invoke("DeviceInfo.getDeviceInfo", 24, 114, req_id++, args, args_len);
    free(args);

    make_storage_get_args("token", &args, &args_len);
    mock_invoke("Storage.get(token)", 52, 214, req_id++, args, args_len);
    free(args);

    make_empty_args(&args, &args_len);
    mock_invoke("Orientation.getOrientation", 44, 170, req_id++, args, args_len);
    free(args);

    make_empty_args(&args, &args_len);
    mock_invoke("HostRules.signInRequired", 1183, 1634, req_id++, args, args_len);
    free(args);

    /* ---- Phase 2: Login flow ---- */

    fprintf(stderr, "\n[mock] --- Login flow ---\n");

    /* AccessSignIn.needsSignIn (module 1255, method 1261) */
    make_empty_args(&args, &args_len);
    mock_invoke("AccessSignIn.needsSignIn", 1255, 1261, req_id++, args, args_len);
    free(args);

    /* AccessSignIn.metadata (module 1255, method 1256) */
    make_empty_args(&args, &args_len);
    mock_invoke("AccessSignIn.metadata", 1255, 1256, req_id++, args, args_len);
    free(args);

    /* Build and display login screen */
    fprintf(stderr, "\n[mock] Building login screen view tree...\n");
    ops_init(&ops);
    build_login_tree(&ops);
    fprintf(stderr, "[mock] Sending login ops (%zu bytes)\n", ops.len);
    apply_ops(ops.buf, ops.len, ctx);
    ops_free(&ops);

    /* Simulate user typing email and password, then pressing Log In.
     * These view events would come from the XAML renderer on WP8.1. */
    fprintf(stderr, "\n[mock] Simulating user input...\n");
    host_input_text_change(204, "user@example.com", 16);
    host_input_text_change(205, "hunter2", 7);
    host_press(206);

    /* The real guest sends a Networking.request to Discord's auth endpoint;
     * host_networking handles it via libcurl (or mock returns a canned reply). */
    fprintf(stderr, "\n[mock] Simulating login POST...\n");
    make_networking_request_args(1, "POST",
        "https://discord.com/api/v9/auth/login", &args, &args_len);
    mock_invoke("Networking.request(auth/login)", 43, 168, req_id++, args, args_len);
    free(args);

    /* Store the token (as the guest would after a successful auth response) */
    make_storage_set_args("token", "mock_token_abc123", &args, &args_len);
    mock_invoke("Storage.set(token)", 52, 217, req_id++, args, args_len);
    free(args);

    /* AccessSignIn.login -- tell host we have a token */
    {
        WireWriter w;
        ww_init(&w);
        ww_object(&w, 1);
        ww_u16(&w, 525); /* token */
        ww_string_c(&w, "mock_token_abc123");
        args = ww_take(&w, &args_len);
    }
    mock_invoke("AccessSignIn.login(token)", 1255, 1257, req_id++, args, args_len);
    free(args);

    /* Poll for completion */
    make_empty_args(&args, &args_len);
    mock_invoke("AccessSignIn.poll", 1255, 1258, req_id++, args, args_len);
    free(args);

    /* Confirm sign-in no longer needed */
    make_empty_args(&args, &args_len);
    mock_invoke("AccessSignIn.needsSignIn", 1255, 1261, req_id++, args, args_len);
    free(args);

    /* ---- Phase 3: Transition to chat view ---- */

    fprintf(stderr, "\n[mock] Login complete, building chat view...\n");

    /* Delete login nodes, build chat tree */
    ops_init(&ops);
    ops_delete(&ops, 200);
    build_chat_tree(&ops);
    fprintf(stderr, "[mock] Sending chat ops (%zu bytes)\n", ops.len);
    apply_ops(ops.buf, ops.len, ctx);
    ops_free(&ops);

    /* ---- Phase 4: Simulate ongoing activity ---- */

    /* Networking.request to fetch guild list */
    make_networking_request_args(2, "GET",
        "https://discord.com/api/v9/users/@me/guilds", &args, &args_len);
    mock_invoke("Networking.request(guilds)", 43, 168, req_id++, args, args_len);
    free(args);

    fprintf(stderr, "\n[mock] === Mock guest finished (req_id=%d) ===\n\n",
            req_id);
    return 0;
}

/* ================================================================== */

/* Default mock entry point: runs the login flow. */
int mock_guest_run(void (*apply_ops)(const uint8_t *, size_t, void *), void *ctx)
{
    return mock_guest_run_login(apply_ops, ctx);
}
