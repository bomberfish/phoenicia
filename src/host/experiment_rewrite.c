#include "msvc_compat.h"
/*
 * experiment_rewrite.c — Gateway READY experiment enrollment
 *
 * Rewrites the JSON gateway READY payload to enroll in Phoenix experiments.
 * Uses simple string scanning rather than a full JSON parser — the gateway
 * JSON is well-formed and the experiment structure is predictable.
 *
 * Legacy format: "experiments": [[hash, rev, bucket, override, pop, ...], ...]
 * Apex format:   "apex_experiments": { "assignments": { unit: { target: { "assignments": [[hash, variant, flags, ...], ...] } } } }
 */
#include "experiment_rewrite.h"

#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include <stdarg.h>

/* memmem is not available on MSVC */
static const void *phoenix_memmem(const void *hay, size_t hay_len,
                                  const void *needle, size_t needle_len)
{
    const uint8_t *h = (const uint8_t *)hay;
    const uint8_t *n = (const uint8_t *)needle;
    size_t i;
    if (needle_len == 0) return hay;
    if (needle_len > hay_len) return NULL;
    for (i = 0; i <= hay_len - needle_len; i++) {
        if (h[i] == n[0] && memcmp(h + i, n, needle_len) == 0)
            return h + i;
    }
    return NULL;
}

/* Dynamic string buffer for building the rewritten JSON */
typedef struct {
    char *buf;
    size_t len;
    size_t cap;
} Buf;

static void buf_init(Buf *b)
{
    b->cap = 4096;
    b->buf = (char *)malloc(b->cap);
    b->len = 0;
    if (b->buf) b->buf[0] = '\0';
}

static void buf_append(Buf *b, const char *data, size_t n)
{
    if (!b->buf) return;
    if (b->len + n + 1 > b->cap) {
        size_t new_cap = b->cap * 2;
        char *new_buf;
        while (new_cap < b->len + n + 1)
            new_cap *= 2;
        new_buf = (char *)realloc(b->buf, new_cap);
        if (!new_buf) { free(b->buf); b->buf = NULL; return; }
        b->buf = new_buf;
        b->cap = new_cap;
    }
    memcpy(b->buf + b->len, data, n);
    b->len += n;
    b->buf[b->len] = '\0';
}

static void buf_printf(Buf *b, const char *fmt, ...)
{
    char tmp[256];
    va_list ap;
    int n;
    va_start(ap, fmt);
    n = vsnprintf(tmp, sizeof(tmp), fmt, ap);
    va_end(ap);
    if (n > 0)
        buf_append(b, tmp, (size_t)n);
}

static void buf_free(Buf *b)
{
    free(b->buf);
    b->buf = NULL;
    b->len = 0;
    b->cap = 0;
}

/* Skip whitespace */
static const char *skip_ws(const char *p, const char *end)
{
    while (p < end && (*p == ' ' || *p == '\t' || *p == '\n' || *p == '\r'))
        p++;
    return p;
}

/* Skip a JSON value (string, number, object, array, bool, null) */
static const char *skip_value(const char *p, const char *end)
{
    int depth;
    p = skip_ws(p, end);
    if (p >= end) return end;

    if (*p == '"') {
        p++;
        while (p < end) {
            if (*p == '\\') { p += 2; continue; }
            if (*p == '"') return p + 1;
            p++;
        }
        return end;
    }
    if (*p == '{' || *p == '[') {
        char open = *p;
        char close = (open == '{') ? '}' : ']';
        depth = 1;
        p++;
        while (p < end && depth > 0) {
            if (*p == '"') {
                p++;
                while (p < end) {
                    if (*p == '\\') { p += 2; continue; }
                    if (*p == '"') { p++; break; }
                    p++;
                }
                continue;
            }
            if (*p == open) depth++;
            else if (*p == close) depth--;
            p++;
        }
        return p;
    }
    /* number, bool, null */
    while (p < end && *p != ',' && *p != '}' && *p != ']' &&
           *p != ' ' && *p != '\t' && *p != '\n' && *p != '\r')
        p++;
    return p;
}

/* Find a key in a JSON object (p points just past the '{').
 * Returns pointer to the value start, or NULL. */
static const char *find_key(const char *p, const char *end, const char *key)
{
    size_t key_len = strlen(key);
    p = skip_ws(p, end);
    if (p >= end || *p == '}') return NULL;

    while (p < end) {
        const char *k_start, *k_end, *val;
        p = skip_ws(p, end);
        if (p >= end || *p != '"') return NULL;
        k_start = p + 1;
        k_end = k_start;
        while (k_end < end && *k_end != '"') {
            if (*k_end == '\\') { k_end += 2; continue; }
            k_end++;
        }
        if (k_end >= end) return NULL;

        /* Skip past ": " */
        val = skip_ws(k_end + 1, end);
        if (val >= end || *val != ':') return NULL;
        val = skip_ws(val + 1, end);

        if ((size_t)(k_end - k_start) == key_len &&
            memcmp(k_start, key, key_len) == 0)
            return val;

        /* Skip value */
        val = skip_value(val, end);
        val = skip_ws(val, end);
        if (val >= end) return NULL;
        if (*val == ',') { p = val + 1; continue; }
        if (*val == '}') return NULL;
        return NULL;
    }
    return NULL;
}

/* Check if body is a READY event: {"op":0,"t":"READY",...} */
static int is_ready_event(const char *body, size_t body_len)
{
    const char *end = body + body_len;
    const char *p, *val;

    p = skip_ws(body, end);
    if (p >= end || *p != '{') return 0;
    p++;

    /* Find "op" */
    val = find_key(p, end, "op");
    if (!val) return 0;
    val = skip_ws(val, end);
    if (val >= end || *val != '0') return 0;

    /* Find "t" */
    val = find_key(p, end, "t");
    if (!val) return 0;
    val = skip_ws(val, end);
    if (val >= end || *val != '"') return 0;
    if (end - val < 7) return 0;
    if (memcmp(val, "\"READY\"", 7) != 0) return 0;

    return 1;
}

/* Parse an integer from JSON text. Returns the value. */
static int64_t parse_json_int(const char *p, const char *end, const char **after)
{
    int64_t val = 0;
    int neg = 0;
    p = skip_ws(p, end);
    if (p < end && *p == '-') { neg = 1; p++; }
    while (p < end && *p >= '0' && *p <= '9') {
        val = val * 10 + (*p - '0');
        p++;
    }
    if (after) *after = p;
    return neg ? -val : val;
}

/* Build a legacy experiment enrollment entry:
 * [hash, 1, 1, 0, 1, 0, 0, 0] */
static void append_legacy_entry(Buf *b, uint32_t hash)
{
    buf_printf(b, "[%u,1,1,0,1,0,0,0]", (unsigned)hash);
}

/* Rewrite legacy "experiments" array.
 * Scans each entry [hash, ...], if hash matches, ensures bucket=1, override=0.
 * Appends missing entries. */
static int rewrite_legacy(const char *arr_start, const char *arr_end,
                          Buf *out, int *changed)
{
    const char *p = arr_start;
    const char *end = arr_end;
    int access_found = 0, rollout_found = 0;
    int first = 1;

    p = skip_ws(p, end);
    if (p >= end || *p != '[') return 0;
    p++; /* skip '[' */

    buf_append(out, "[", 1);

    while (1) {
        const char *entry_start, *entry_end;
        int64_t hash;
        p = skip_ws(p, end);
        if (p >= end) break;
        if (*p == ']') break;
        if (*p == ',') { p++; continue; }

        entry_start = p;
        entry_end = skip_value(p, end);

        /* Parse the first element (hash) of the array entry */
        if (*p == '[') {
            const char *inner = p + 1;
            hash = parse_json_int(inner, entry_end, NULL);

            if (hash == EXPERIMENT_ACCESS_HASH || hash == EXPERIMENT_ROLLOUT_HASH) {
                /* Rewrite this entry to enrolled values */
                if (!first) buf_append(out, ",", 1);
                first = 0;
                buf_printf(out, "[%u,1,1,0,1,0,0,0]", (unsigned)(uint32_t)hash);
                *changed = 1;
                if (hash == EXPERIMENT_ACCESS_HASH) access_found = 1;
                else rollout_found = 1;
            } else {
                /* Copy entry verbatim */
                if (!first) buf_append(out, ",", 1);
                first = 0;
                buf_append(out, entry_start, (size_t)(entry_end - entry_start));
            }
        } else {
            /* Not an array entry, copy verbatim */
            if (!first) buf_append(out, ",", 1);
            first = 0;
            buf_append(out, entry_start, (size_t)(entry_end - entry_start));
        }
        p = entry_end;
    }

    /* Append missing entries */
    if (!access_found) {
        if (!first) buf_append(out, ",", 1);
        first = 0;
        append_legacy_entry(out, EXPERIMENT_ACCESS_HASH);
        *changed = 1;
    }
    if (!rollout_found) {
        if (!first) buf_append(out, ",", 1);
        append_legacy_entry(out, EXPERIMENT_ROLLOUT_HASH);
        *changed = 1;
    }

    buf_append(out, "]", 1);
    return 1;
}

/*
 * Rewrite apex experiment assignments.
 * Walk through the nested structure and fix any matching hash entries.
 * This is simpler: just find all arrays of assignments and patch matching hashes.
 */
static int rewrite_apex_assignments(const char *p, const char *end,
                                    Buf *out, int *changed)
{
    /* For apex, we do a simpler approach: scan for the hash values as numbers
     * in the JSON text and rewrite the surrounding array entries. */
    const char *search;
    char access_str[32], rollout_str[32];
    int found = 0;

    snprintf(access_str, sizeof(access_str), "%u", (unsigned)EXPERIMENT_ACCESS_HASH);
    snprintf(rollout_str, sizeof(rollout_str), "%u", (unsigned)EXPERIMENT_ROLLOUT_HASH);

    /* Copy the entire apex object, doing targeted replacements */
    search = p;
    while (search < end) {
        const char *match_a = NULL, *match_r = NULL;
        const char *next_match;
        uint32_t match_hash;
        size_t match_str_len;

        /* Find next occurrence of either hash */
        {
            const char *s;
            for (s = search; s < end - strlen(access_str); s++) {
                if (memcmp(s, access_str, strlen(access_str)) == 0) {
                    match_a = s;
                    break;
                }
            }
            for (s = search; s < end - strlen(rollout_str); s++) {
                if (memcmp(s, rollout_str, strlen(rollout_str)) == 0) {
                    if (!match_a || s < match_a) {
                        match_r = s;
                        break;
                    }
                }
            }
        }

        if (!match_a && !match_r) {
            buf_append(out, search, (size_t)(end - search));
            break;
        }

        if (match_a && (!match_r || match_a <= match_r)) {
            next_match = match_a;
            match_hash = EXPERIMENT_ACCESS_HASH;
            match_str_len = strlen(access_str);
        } else {
            next_match = match_r;
            match_hash = EXPERIMENT_ROLLOUT_HASH;
            match_str_len = strlen(rollout_str);
        }

        /* Copy up to the match */
        buf_append(out, search, (size_t)(next_match - search));

        /* Check if this is inside an array: [hash, variant, flags, ...] */
        /* Look backwards for '[' */
        {
            const char *before = next_match - 1;
            while (before >= p && (*before == ' ' || *before == '\t' || *before == '\n' || *before == '\r'))
                before--;
            if (before >= p && *before == '[') {
                /* This is the start of an assignment entry. Rewrite it. */
                const char *arr_end_ptr = skip_value(before, end);
                buf_printf(out, "%u,1,1", (unsigned)match_hash);
                /* Skip past "hash,variant,flags" in the original */
                {
                    const char *orig = next_match + match_str_len;
                    int commas = 0;
                    while (orig < arr_end_ptr && commas < 2) {
                        if (*orig == ',') commas++;
                        orig++;
                    }
                    /* Skip the third field value */
                    if (commas == 2) {
                        const char *field_end = orig;
                        while (field_end < arr_end_ptr && *field_end != ',' && *field_end != ']')
                            field_end++;
                        buf_append(out, field_end, (size_t)(arr_end_ptr - field_end));
                    } else {
                        buf_append(out, orig, (size_t)(arr_end_ptr - orig));
                    }
                }
                search = arr_end_ptr;
                *changed = 1;
                found = 1;
                continue;
            }
        }

        /* Not in an assignment context, copy the hash string verbatim */
        buf_append(out, next_match, match_str_len);
        search = next_match + match_str_len;
    }

    return found;
}

int experiment_rewrite_ready(const char *body, size_t body_len,
                             char **out, size_t *out_len)
{
    const char *end = body + body_len;
    const char *p, *d_val, *d_start, *d_end;
    const char *exp_val, *exp_end;
    const char *apex_val, *apex_end;
    Buf result;
    int changed = 0;

    *out = NULL;
    *out_len = 0;

    if (body_len == 0 || body_len > 16 * 1024 * 1024)
        return 0;

    /* Quick check */
    if (!phoenix_memmem(body, body_len, "experiments", 11))
        return 0;
    if (!is_ready_event(body, body_len))
        return 0;

    /* Find "d" object */
    p = skip_ws(body, end);
    if (p >= end || *p != '{') return 0;
    d_val = find_key(p + 1, end, "d");
    if (!d_val) return 0;
    d_val = skip_ws(d_val, end);
    if (d_val >= end || *d_val != '{') return 0;
    d_start = d_val;
    d_end = skip_value(d_val, end);

    buf_init(&result);

    /* Copy everything before "d" value, then rebuild "d" */
    buf_append(&result, body, (size_t)(d_start - body));

    /* Find experiments and apex_experiments within "d" */
    exp_val = find_key(d_start + 1, d_end, "experiments");
    apex_val = find_key(d_start + 1, d_end, "apex_experiments");

    if (exp_val) {
        exp_end = skip_value(exp_val, d_end);
        /* Copy "d" up to experiments value, rewrite it, copy rest */
        buf_append(&result, d_start, (size_t)(exp_val - d_start));
        rewrite_legacy(exp_val, exp_end, &result, &changed);

        if (apex_val && apex_val > exp_end) {
            apex_end = skip_value(apex_val, d_end);
            buf_append(&result, exp_end, (size_t)(apex_val - exp_end));
            {
                Buf apex_buf;
                buf_init(&apex_buf);
                rewrite_apex_assignments(apex_val, apex_end, &apex_buf, &changed);
                if (apex_buf.buf)
                    buf_append(&result, apex_buf.buf, apex_buf.len);
                buf_free(&apex_buf);
            }
            buf_append(&result, apex_end, (size_t)(d_end - apex_end));
        } else {
            buf_append(&result, exp_end, (size_t)(d_end - exp_end));
        }
    } else if (apex_val) {
        apex_end = skip_value(apex_val, d_end);
        buf_append(&result, d_start, (size_t)(apex_val - d_start));
        {
            Buf apex_buf;
            buf_init(&apex_buf);
            rewrite_apex_assignments(apex_val, apex_end, &apex_buf, &changed);
            if (apex_buf.buf)
                buf_append(&result, apex_buf.buf, apex_buf.len);
            buf_free(&apex_buf);
        }
        buf_append(&result, apex_end, (size_t)(d_end - apex_end));
    } else {
        /* No experiments found, copy d verbatim */
        buf_append(&result, d_start, (size_t)(d_end - d_start));
    }

    /* Copy everything after "d" value */
    buf_append(&result, d_end, (size_t)(end - d_end));

    if (changed && result.buf) {
        *out = result.buf;
        *out_len = result.len;
        return 1;
    }

    buf_free(&result);
    return 0;
}
