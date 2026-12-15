/*
 * apk_extract.c — read Discord's resources out of an APK through a
 * random-access callback.  See apk_extract.h.
 */
#ifdef _MSC_VER
#include "msvc_compat.h"
#endif
#include "apk_extract.h"
#include "inflate.h"
#include "setup_fs.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _MSC_VER
#define snprintf _snprintf
#endif

/* Neighbouring wanted entries are fetched in one read when the gap between
   them is under APKX_GAP; a read is capped at APKX_RUN bytes (a single
   larger entry still gets its own read). */
#define APKX_GAP  (96u * 1024u)
#define APKX_RUN  (3u * 1024u * 1024u)

typedef struct {
    char    *name;
    uint64_t lho;           /* local header offset */
    uint64_t end;           /* where the next entry (or the directory) starts */
    uint32_t csize, usize, crc;
    uint16_t method, flags;
} Entry;

typedef struct Inner Inner;
struct Inner { struct ApkxZip *z; uint64_t base; uint64_t size; Inner *next; };

struct ApkxZip {
    ApkxSource src;
    ApkxSink   sink;
    Entry     *e;
    int        n;
    uint64_t   cd_off;
    Inner     *inners;      /* sources handed out by apkx_inner_source */
};

static uint16_t rd16(const uint8_t *p) { return (uint16_t)(p[0] | (p[1] << 8)); }
static uint32_t rd32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static void logf_(const ApkxSink *s, int level, const char *fmt, ...)
{
    char buf[512];
    va_list ap;
    if (!s || !s->log) return;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    buf[sizeof(buf) - 1] = 0;
    s->log(s->ctx, level, buf);
}

static void prog(const ApkxSink *s, const char *status, uint64_t done, uint64_t total)
{
    if (s && s->progress) s->progress(s->ctx, status, done, total);
}

static int cancelled(const ApkxSink *s)
{
    return s && s->cancel && *s->cancel;
}

static int ends_with(const char *s, const char *suf)
{
    size_t a = strlen(s), b = strlen(suf);
    return a >= b && memcmp(s + a - b, suf, b) == 0;
}

static int starts_with(const char *s, const char *pre)
{
    return strncmp(s, pre, strlen(pre)) == 0;
}

const char *const APKX_LIBS[APKX_NLIBS] = {
    "liblibdiscord_wasm_host.so",
    "libapp.so",
};

static int is_lib(const char *n)
{
    int i;
    if (!starts_with(n, APKX_LIB_DIR)) return 0;
    for (i = 0; i < APKX_NLIBS; i++)
        if (!strcmp(n + strlen(APKX_LIB_DIR), APKX_LIBS[i])) return 1;
    return 0;
}

int apkx_wanted(const char *n)
{
    if (strstr(n, "..") || n[0] == '/' || n[0] == '\\' || strchr(n, ':')) return 0;
    if (is_lib(n)) return 1;
    if (starts_with(n, "assets/")) {
        const char *a = n + 7;
        if (!strcmp(a, "phoenix_rn_image_sizes.txt") ||
            !strcmp(a, "phoenix_fat_client_aliases.txt") ||
            !strcmp(a, "phoenix_rn_animations.txt") ||
            !strcmp(a, "phoenix_rn_packed.txt") ||
            !strcmp(a, "build_stamp.json") ||
            !strcmp(a, "data/tzdb.bin") ||
            !strcmp(a, "data/intl-locales.bin"))
            return 1;
        if (starts_with(a, "fonts/") && a[6] && !strchr(a + 6, '/')) return 1;
        if (starts_with(a, "emoji-") && !strchr(a, '/') && ends_with(a, ".png")) return 1;
        return 0;
    }
    if (starts_with(n, "res/drawable")) {
        const char *slash = strchr(n + 4, '/');
        if (!slash || strchr(slash + 1, '/')) return 0;
        if (ends_with(n, ".9.png")) return 0;
        return ends_with(n, ".png") || ends_with(n, ".webp") || ends_with(n, ".jpg");
    }
    return 0;
}

/* ---- directory ---- */

static int cmp_lho(const void *a, const void *b)
{
    const Entry *x = (const Entry *)a, *y = (const Entry *)b;
    return x->lho < y->lho ? -1 : x->lho > y->lho;
}

ApkxZip *apkx_open(const ApkxSource *src, const ApkxSink *sink)
{
    ApkxZip *z;
    uint8_t *tail = NULL, *cd = NULL;
    uint32_t tail_len, cd_size, i, pos;
    uint64_t tail_off, cd_off;
    int eocd = -1, count, k;

    z = (ApkxZip *)calloc(1, sizeof(*z));
    if (!z) return NULL;
    z->src = *src;
    if (sink) z->sink = *sink;

    if (src->size < 22) {
        logf_(sink, APKX_ERROR, "not a zip: only %u bytes", (unsigned)src->size);
        goto fail;
    }
    /* EOCD (22 bytes) plus at most a 64 KiB comment. */
    tail_len = src->size < 22 + 65535 ? (uint32_t)src->size : 22 + 65535;
    tail_off = src->size - tail_len;
    tail = (uint8_t *)malloc(tail_len);
    if (!tail || src->read(src->ctx, tail_off, tail_len, tail)) goto fail;
    for (k = (int)tail_len - 22; k >= 0; k--) {
        if (tail[k] == 'P' && tail[k + 1] == 'K' && tail[k + 2] == 5 && tail[k + 3] == 6) {
            eocd = k;
            break;
        }
    }
    if (eocd < 0) {
        logf_(sink, APKX_ERROR, "not a zip: no end-of-directory record");
        goto fail;
    }
    count = rd16(tail + eocd + 10);
    cd_size = rd32(tail + eocd + 12);
    cd_off = rd32(tail + eocd + 16);
    if (count == 0xffff || cd_off == 0xffffffffu) {
        logf_(sink, APKX_ERROR, "zip64 archives are not supported");
        goto fail;
    }
    if (cd_off + cd_size > src->size) {
        logf_(sink, APKX_ERROR, "zip directory lies past the end of the file");
        goto fail;
    }
    z->cd_off = cd_off;
    logf_(sink, APKX_INFO, "zip directory: %d entries, %u KB at offset %llu",
          count, (unsigned)(cd_size / 1024), (unsigned long long)cd_off);

    if (cd_off >= tail_off) {
        cd = tail + (size_t)(cd_off - tail_off);
    } else {
        prog(sink, "reading the zip directory", 0, 0);
        cd = (uint8_t *)malloc(cd_size ? cd_size : 1);
        if (!cd || src->read(src->ctx, cd_off, cd_size, cd)) {
            if (cd) free(cd);
            cd = NULL;
            goto fail;
        }
    }

    z->e = (Entry *)calloc(count ? count : 1, sizeof(Entry));
    if (!z->e) goto fail;
    pos = 0;
    for (i = 0; i < (uint32_t)count; i++) {
        Entry *e = &z->e[z->n];
        uint16_t nlen, xlen, clen;
        if (pos + 46 > cd_size || rd32(cd + pos) != 0x02014b50) {
            logf_(sink, APKX_ERROR, "zip directory is corrupt at entry %u", (unsigned)i);
            goto fail_cd;
        }
        e->flags = rd16(cd + pos + 8);
        e->method = rd16(cd + pos + 10);
        e->crc = rd32(cd + pos + 16);
        e->csize = rd32(cd + pos + 20);
        e->usize = rd32(cd + pos + 24);
        nlen = rd16(cd + pos + 28);
        xlen = rd16(cd + pos + 30);
        clen = rd16(cd + pos + 32);
        e->lho = rd32(cd + pos + 42);
        if (pos + 46 + nlen > cd_size) goto fail_cd;
        e->name = (char *)malloc(nlen + 1);
        if (!e->name) goto fail_cd;
        memcpy(e->name, cd + pos + 46, nlen);
        e->name[nlen] = 0;
        z->n++;
        pos += 46u + nlen + xlen + clen;
    }
    if (cd < tail || cd >= tail + tail_len) free(cd);
    free(tail);

    qsort(z->e, z->n, sizeof(Entry), cmp_lho);
    for (k = 0; k < z->n; k++)
        z->e[k].end = k + 1 < z->n ? z->e[k + 1].lho : z->cd_off;
    return z;

fail_cd:
    if (cd < tail || cd >= tail + tail_len) free(cd);
fail:
    free(tail);
    apkx_close(z);
    return NULL;
}

void apkx_close(ApkxZip *z)
{
    int i;
    if (!z) return;
    for (i = 0; i < z->n; i++) free(z->e[i].name);
    free(z->e);
    while (z->inners) {
        Inner *nx = z->inners->next;
        free(z->inners);
        z->inners = nx;
    }
    free(z);
}

int apkx_count(const ApkxZip *z) { return z ? z->n : 0; }
const char *apkx_name(const ApkxZip *z, int i) { return z && i >= 0 && i < z->n ? z->e[i].name : NULL; }

void apkx_info(const ApkxZip *z, ApkxInfo *o)
{
    int i;
    memset(o, 0, sizeof(*o));
    for (i = 0; i < z->n; i++) {
        const char *n = z->e[i].name;
        if (!strcmp(n, "assets/phoenix_rn_image_sizes.txt")) o->has_base = 1;
        else if (!strcmp(n, "assets/build_stamp.json")) o->has_build_stamp = 1;
        else if (ends_with(n, ".apk") && !strchr(n, '/')) o->n_apks++;
        else if (is_lib(n)) o->n_libs++;
        if (starts_with(n, "res/drawable") && apkx_wanted(n)) {
            o->n_drawable++;
            if (strstr(n, "-xxxhdpi")) o->n_xxxhdpi++;
            else if (strstr(n, "-xxhdpi")) o->n_xxhdpi++;
            else if (strstr(n, "-xhdpi")) o->n_xhdpi++;
            else if (strstr(n, "-hdpi")) o->n_hdpi++;
            else if (strstr(n, "-mdpi")) o->n_mdpi++;
        }
    }
}

/* ---- entry data ---- */

/* Given the bytes of an entry's local header onward (buf[0..len)),
   find where its compressed data starts. */
static int data_start(const Entry *e, const uint8_t *buf, size_t len, size_t *start)
{
    size_t s;
    if (len < 30 || rd32(buf) != 0x04034b50) return -1;
    s = 30u + rd16(buf + 26) + rd16(buf + 28);
    if (s + e->csize > len) return -1;
    *start = s;
    return 0;
}

/* Decode an entry whose local header starts at buf.  Returns a malloc'd
   buffer of e->usize bytes (+1, NUL-terminated) or NULL. */
static uint8_t *decode(ApkxZip *z, const Entry *e, const uint8_t *buf, size_t len)
{
    size_t s;
    uint8_t *out;
    if (e->flags & 1) {
        logf_(&z->sink, APKX_ERROR, "%s is encrypted", e->name);
        return NULL;
    }
    if (data_start(e, buf, len, &s)) {
        logf_(&z->sink, APKX_ERROR, "%s: bad local header", e->name);
        return NULL;
    }
    out = (uint8_t *)malloc((size_t)e->usize + 1);
    if (!out) return NULL;
    out[e->usize] = 0;
    if (e->method == 0) {
        if (e->csize != e->usize) { free(out); return NULL; }
        memcpy(out, buf + s, e->usize);
    } else if (e->method == 8) {
        if (raw_inflate(buf + s, e->csize, out, e->usize)) {
            logf_(&z->sink, APKX_ERROR, "%s: corrupt deflate data", e->name);
            free(out);
            return NULL;
        }
    } else {
        logf_(&z->sink, APKX_ERROR, "%s: unsupported method %u", e->name, (unsigned)e->method);
        free(out);
        return NULL;
    }
    if (setup_crc32(0, out, e->usize) != e->crc) {
        logf_(&z->sink, APKX_ERROR, "%s: CRC mismatch", e->name);
        free(out);
        return NULL;
    }
    return out;
}

static const Entry *find(const ApkxZip *z, const char *name)
{
    int i;
    for (i = 0; i < z->n; i++)
        if (!strcmp(z->e[i].name, name)) return &z->e[i];
    return NULL;
}

uint8_t *apkx_read_entry(ApkxZip *z, const char *name, size_t *len)
{
    const Entry *e = find(z, name);
    uint8_t *buf, *out;
    uint32_t span;
    if (len) *len = 0;
    if (!e || e->end <= e->lho || e->end - e->lho > 64u * 1024u * 1024u) return NULL;
    span = (uint32_t)(e->end - e->lho);
    buf = (uint8_t *)malloc(span);
    if (!buf) return NULL;
    if (z->src.read(z->src.ctx, e->lho, span, buf)) { free(buf); return NULL; }
    out = decode(z, e, buf, span);
    free(buf);
    if (out && len) *len = e->usize;
    return out;
}

static int inner_read(void *ctx, uint64_t off, uint32_t len, uint8_t *dst)
{
    Inner *in = (Inner *)ctx;
    if (off + len > in->size) return -1;
    return in->z->src.read(in->z->src.ctx, in->base + off, len, dst);
}

int apkx_inner_source(ApkxZip *z, int i, ApkxSource *out)
{
    Entry *e;
    uint8_t hdr[30];
    Inner *in;
    if (!z || i < 0 || i >= z->n) return -1;
    e = &z->e[i];
    if (e->method != 0 || e->csize != e->usize) return -1;
    if (z->src.read(z->src.ctx, e->lho, 30, hdr) || rd32(hdr) != 0x04034b50) return -1;
    in = (Inner *)malloc(sizeof(*in));
    if (!in) return -1;
    in->next = z->inners;
    z->inners = in;
    in->z = z;
    in->base = e->lho + 30u + rd16(hdr + 26) + rd16(hdr + 28);
    in->size = e->usize;
    out->read = inner_read;
    out->ctx = in;
    out->size = e->usize;
    return 0;
}

/* ---- extraction ---- */

static char *join(const char *root, const char *name)
{
    size_t a = strlen(root), b = strlen(name), i;
    char *p = (char *)malloc(a + b + 2);
    if (!p) return NULL;
    memcpy(p, root, a);
    p[a] = SFS_SEP;
    for (i = 0; i <= b; i++)
        p[a + 1 + i] = name[i] == '/' ? SFS_SEP : name[i];
    return p;
}

static void index_add(char **index, size_t *ilen, const char *name)
{
    size_t n = strlen(name);
    char *p;
    if (!index || !starts_with(name, "res/")) return;
    p = (char *)realloc(*index, *ilen + n + 2);
    if (!p) return;
    memcpy(p + *ilen, name, n);
    p[*ilen + n] = '\n';
    p[*ilen + n + 1] = 0;
    *index = p;
    *ilen += n + 1;
}

/* A stored entry too large to hold twice in memory (libapp.so is 62 MB)
   goes to its file APKX_RUN bytes at a time, its CRC checked on the way. */
static int stream_entry(ApkxZip *z, const Entry *e, const char *path,
                        uint64_t *fetched, uint64_t total)
{
    const ApkxSink *sk = &z->sink;
    uint8_t hdr[30], *buf;
    uint64_t at;
    uint32_t left, crc = 0;
    SfsWriter *w;
    if (e->flags & 1) {
        logf_(sk, APKX_ERROR, "%s is encrypted", e->name);
        return -1;
    }
    if (z->src.read(z->src.ctx, e->lho, 30, hdr) || rd32(hdr) != 0x04034b50) {
        logf_(sk, APKX_ERROR, "%s: bad local header", e->name);
        return -1;
    }
    at = e->lho + 30u + rd16(hdr + 26) + rd16(hdr + 28);
    if (at + e->csize > e->end) {
        logf_(sk, APKX_ERROR, "%s: bad local header", e->name);
        return -1;
    }
    buf = (uint8_t *)malloc(APKX_RUN);
    w = buf ? sfs_begin(path) : NULL;
    if (!w) {
        logf_(sk, APKX_ERROR, "could not write %s", e->name);
        free(buf);
        return -1;
    }
    logf_(sk, APKX_INFO, "%s: %u KB", e->name, (unsigned)(e->usize / 1024));
    for (left = e->usize; left > 0; ) {
        uint32_t n = left < APKX_RUN ? left : APKX_RUN;
        if (cancelled(sk) || z->src.read(z->src.ctx, at, n, buf)) goto fail;
        crc = setup_crc32(crc, buf, n);
        if (sfs_put(w, buf, n)) {
            logf_(sk, APKX_ERROR, "could not write %s", e->name);
            goto fail;
        }
        at += n;
        left -= n;
        *fetched += n;
        prog(sk, "entries", *fetched, total);
    }
    if (crc != e->crc) {
        logf_(sk, APKX_ERROR, "%s: CRC mismatch", e->name);
        goto fail;
    }
    free(buf);
    if (sfs_commit(w)) {
        logf_(sk, APKX_ERROR, "could not write %s", e->name);
        return -1;
    }
    return 0;
fail:
    free(buf);
    sfs_abort(w);
    return -1;
}

static int streamed(const Entry *e)
{
    return e->method == 0 && e->usize > APKX_RUN;
}

int apkx_extract(ApkxZip *z, const char *root, char **index, size_t *ilen)
{
    int *todo = NULL, ntodo = 0, i, j, done_files = 0, skipped = 0;
    uint64_t total = 0, fetched = 0;
    const ApkxSink *sk = &z->sink;

    todo = (int *)malloc(sizeof(int) * (z->n ? z->n : 1));
    if (!todo) return -1;

    /* Entries are sorted by offset, so runs of todo are runs in the file. */
    for (i = 0; i < z->n; i++) {
        Entry *e = &z->e[i];
        char *path;
        int64_t have;
        if (!apkx_wanted(e->name)) continue;
        path = join(root, e->name);
        if (!path) continue;
        have = sfs_file_size(path);
        free(path);
        if (have == (int64_t)e->usize) {
            skipped++;
            index_add(index, ilen, e->name);
            continue;
        }
        todo[ntodo++] = i;
        total += e->end - e->lho;
    }
    logf_(sk, APKX_INFO, "%d files wanted: %d already stored, %d to fetch (%llu KB)",
          ntodo + skipped, skipped, ntodo, (unsigned long long)(total / 1024));

    for (i = 0; i < ntodo; ) {
        /* Grow a run while the next entry is close and the run is small. */
        uint64_t start = z->e[todo[i]].lho, end = z->e[todo[i]].end;
        uint8_t *buf;
        uint32_t span;
        if (streamed(&z->e[todo[i]])) {
            const Entry *e = &z->e[todo[i]];
            char *path = join(root, e->name);
            int r = path && !sfs_mkdirs_for_file(path) ? stream_entry(z, e, path, &fetched, total) : -1;
            free(path);
            if (r) { free(todo); return -1; }
            index_add(index, ilen, e->name);
            done_files++;
            i++;
            continue;
        }
        j = i + 1;
        while (j < ntodo) {
            const Entry *nx = &z->e[todo[j]];
            if (streamed(nx) || nx->lho - end > APKX_GAP || nx->end - start > APKX_RUN) break;
            end = nx->end;
            j++;
        }
        if (cancelled(sk)) { free(todo); return -1; }
        prog(sk, "entries", fetched, total);
        span = (uint32_t)(end - start);
        buf = (uint8_t *)malloc(span ? span : 1);
        if (!buf) {
            logf_(sk, APKX_ERROR, "out of memory for a %u KB read", (unsigned)(span / 1024));
            free(todo);
            return -1;
        }
        if (z->src.read(z->src.ctx, start, span, buf)) {
            free(buf);
            free(todo);
            return -1;
        }
        for (; i < j; i++) {
            const Entry *e = &z->e[todo[i]];
            size_t off = (size_t)(e->lho - start);
            uint8_t *data = decode(z, e, buf + off, (size_t)(e->end - e->lho));
            char *path;
            if (!data) { free(buf); free(todo); return -1; }
            path = join(root, e->name);
            if (!path || sfs_mkdirs_for_file(path) || sfs_write_atomic(path, data, e->usize)) {
                logf_(sk, APKX_ERROR, "could not write %s", e->name);
                free(path);
                free(data);
                free(buf);
                free(todo);
                return -1;
            }
            free(path);
            free(data);
            index_add(index, ilen, e->name);
            done_files++;
            fetched += e->end - e->lho;
        }
        free(buf);
        prog(sk, "entries", fetched, total);
    }
    free(todo);
    logf_(sk, APKX_INFO, "wrote %d files", done_files);
    return done_files + skipped;
}
