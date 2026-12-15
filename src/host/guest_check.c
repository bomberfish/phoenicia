/*
 * guest_check.c — compare the loaded guest's wire tables with the host's.
 * See guest_check.h, and tools/guest_tables.py for the same on the Mac.
 *
 * The tables hold pointers, so they sit in the image's writable segment
 * (.data.rel.ro), already relocated: a few megabytes to scan, found by
 * their first records rather than by any offset.
 *   ids:   {name ptr, name len, id} sorted by name; Access is 1 and
 *          Access.signIn 64
 *   props: {name ptr, name len} in key order, from absolute and
 *          accessibilityActions
 */
#include "guest_check.h"
#include "guest_schema.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

extern void host_log(const char *msg);

typedef struct { const char *name; uint16_t id; } RefId;

/* The names behind the host's numbers (tools/guest_tables.py ref). */
static const RefId s_ref[] = {
#include "guest_ids_ref.inc"
};
#define NREF ((int)(sizeof(s_ref) / sizeof(s_ref[0])))
#define NPROPS ((int)(sizeof(g_guest_prop_names) / sizeof(g_guest_prop_names[0])))

static int s_checked;
static uint8_t s_known[65536 / 8];

/* The image as read, and the address its pointers count from (where it
   is loaded, on the phone). */
typedef struct { const uint8_t *base; size_t size; uint32_t va; } Img;

/* The name at ptr if it lies in the image and looks like one. */
static const char *name_at(const Img *m, uint32_t ptr, uint32_t len)
{
    uint32_t i;
    const char *s;
    if (len == 0 || len > 96 || ptr < m->va || ptr - m->va > m->size || m->size - (ptr - m->va) < len)
        return NULL;
    s = (const char *)(m->base + (ptr - m->va));
    for (i = 0; i < len; i++) {
        char c = s[i];
        if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
              c == '_' || c == '$' || c == '.' || c == ':' || c == '@' || c == '-'))
            return NULL;
    }
    return s;
}

static int name_is(const Img *m, uint32_t ptr, uint32_t len, const char *want)
{
    const char *s = name_at(m, ptr, len);
    return s && strlen(want) == len && memcmp(s, want, len) == 0;
}

/* The writable segments of the image, from its own program headers; the
   whole image when they can't be read. */
static int data_ranges(const Img *m, const uint32_t **lo, const uint32_t **hi, int max)
{
    const uint8_t *e = m->base;
    uint32_t phoff, minva = 0xFFFFFFFFu;
    uint16_t phnum, phent;
    int i, n = 0;
    if (m->size < 52 || memcmp(e, "\x7f" "ELF", 4) != 0 || e[4] != 1) goto whole;
    memcpy(&phoff, e + 28, 4);
    memcpy(&phent, e + 42, 2);
    memcpy(&phnum, e + 44, 2);
    if (phent < 32 || phoff > m->size || (size_t)phnum * phent > m->size - phoff) goto whole;
    for (i = 0; i < phnum; i++) {
        uint32_t ph[8];
        memcpy(ph, e + phoff + (size_t)i * phent, 32);
        if (ph[0] == 1 && ph[2] < minva) minva = ph[2];
    }
    for (i = 0; i < phnum && n < max; i++) {
        uint32_t ph[8], at, len;
        memcpy(ph, e + phoff + (size_t)i * phent, 32);
        if (ph[0] != 1 || !(ph[6] & 2)) continue;        /* PT_LOAD, PF_W */
        at = (ph[2] - minva + 3) & ~3u;
        len = ph[4] > 3 ? ph[4] - 3 : 0;
        if (at > m->size || len > m->size - at) continue;
        lo[n] = (const uint32_t *)(m->base + at);
        hi[n] = (const uint32_t *)(m->base + at + (len & ~3u));
        n++;
    }
    if (n) return n;
whole:
    lo[0] = (const uint32_t *)m->base;
    hi[0] = (const uint32_t *)(m->base + (m->size & ~(size_t)3));
    return 1;
}

/* The id table's Access record; *r is the range it lies in. */
static const uint32_t *find_ids(const Img *m, const uint32_t **lo, const uint32_t **hi, int n, int *r)
{
    for (*r = 0; *r < n; (*r)++) {
        const uint32_t *w;
        for (w = lo[*r]; w + 6 <= hi[*r]; w++)
            if (w[1] == 6 && w[2] == 1 && w[4] == 13 && w[5] == 64 &&
                name_is(m, w[0], 6, "Access") && name_is(m, w[3], 13, "Access.signIn"))
                return w;
    }
    return NULL;
}

/* The prop table's first entry; *r is the range it lies in. */
static const uint32_t *find_props(const Img *m, const uint32_t **lo, const uint32_t **hi, int n, int *r)
{
    for (*r = 0; *r < n; (*r)++) {
        const uint32_t *w;
        for (w = lo[*r]; w + 4 <= hi[*r]; w++)
            if (w[1] == 8 && w[3] == 20 && name_is(m, w[0], 8, "absolute") &&
                name_is(m, w[2], 20, "accessibilityActions"))
                return w;
    }
    return NULL;
}

/* The host's reference entry for a guest name, or -1. */
static int ref_find(const char *s, uint32_t len)
{
    int lo = 0, hi = NREF - 1;
    while (lo <= hi) {
        int mid = (lo + hi) / 2, c;
        const char *r = s_ref[mid].name;
        size_t rl = strlen(r);
        c = memcmp(r, s, rl < len ? rl : len);
        if (c == 0) c = rl < len ? -1 : rl > len ? 1 : 0;
        if (c == 0) return mid;
        if (c < 0) lo = mid + 1;
        else hi = mid - 1;
    }
    return -1;
}

static void say(const char *fmt, ...)
{
    char lb[300];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(lb, sizeof(lb), fmt, ap);
    va_end(ap);
    lb[sizeof(lb) - 1] = 0;
    host_log(lb);
}

int guest_check_tables(const uint8_t *base, size_t size, uint32_t va)
{
    Img m;
    const uint32_t *lo[8], *hi[8], *w, *t;
    int nr, r, nids = 0, moved = 0, unknown = 0, gone = 0, nprops = 0, renamed = 0, i;
    uint8_t *seen;

    m.base = base;
    m.size = size;
    m.va = va;
    if (!base || size < 4096) return 0;
    nr = data_ranges(&m, lo, hi, 8);

    t = find_ids(&m, lo, hi, nr, &r);
    if (!t) {
        host_log("[schema] libapp.so has no id table where one was looked for: the host's numbers are not checked");
        return 0;
    }
    /* back to the table's first record, then through it */
    while (t - 3 >= lo[r] && t[-1] <= 0xFFFF && name_at(&m, t[-3], t[-2])) t -= 3;
    seen = (uint8_t *)calloc(NREF, 1);
    memset(s_known, 0, sizeof(s_known));
    for (w = t; w + 3 <= hi[r] && name_at(&m, w[0], w[1]) && w[2] <= 0xFFFF; w += 3) {
        const char *s = name_at(&m, w[0], w[1]);
        int r = ref_find(s, w[1]);
        nids++;
        s_known[w[2] >> 3] |= (uint8_t)(1u << (w[2] & 7));
        if (r < 0) { unknown++; continue; }
        if (seen) seen[r] = 1;
        if (s_ref[r].id != w[2] && moved++ < 16)
            say("[schema] %.*s is %u in this build, %u to the host", (int)w[1], s, (unsigned)w[2],
                (unsigned)s_ref[r].id);
    }
    for (i = 0; i < NREF; i++) {
        if (seen && seen[i]) continue;
        if (gone++ < 12) say("[schema] not in this build: %s (%u)", s_ref[i].name, (unsigned)s_ref[i].id);
    }
    free(seen);
    s_checked = 1;

    t = find_props(&m, lo, hi, nr, &r);
    if (t) {
        for (w = t; w + 2 <= hi[r] && name_at(&m, w[0], w[1]); w += 2, nprops++) {
            if (nprops < NPROPS && (strlen(g_guest_prop_names[nprops]) != w[1] ||
                memcmp(g_guest_prop_names[nprops], name_at(&m, w[0], w[1]), w[1]) != 0) &&
                renamed++ < 16)
                say("[schema] prop %d is %.*s in this build, %s to the host", nprops, (int)w[1],
                    name_at(&m, w[0], w[1]), g_guest_prop_names[nprops]);
        }
    } else {
        host_log("[schema] libapp.so has no prop table where one was looked for: prop keys are not checked");
    }

    say("[schema] ids: %d here (%d new to the host), the host's %d (%d not here), %d renumbered; "
        "props: %d here, the host's %d, %d renamed", nids, unknown, NREF, gone, moved,
        nprops, NPROPS, renamed);
    if (moved || renamed)
        host_log("[schema] WARNING: this Discord build renumbers what the host uses; "
                 "expect it to misbehave (tools/guest_tables.py check lists all)");
    else if (t && nprops < NPROPS)
        say("[schema] this build lacks %d prop keys the host knows", NPROPS - nprops);
    return moved + renamed;
}

int guest_knows_id(uint16_t id)
{
    if (!s_checked) return 1;
    return (s_known[id >> 3] >> (id & 7)) & 1;
}
