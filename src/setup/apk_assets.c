/*
 * apk_assets.c — resource lookup over the store the setup screen fills.
 * See apk_assets.h.
 */
#ifdef _MSC_VER
#include "msvc_compat.h"
#endif
#include "apk_assets.h"
#include "setup_fs.h"
#include "setup_install.h"
#include "inflate.h"

#include <stdio.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#include <windows.h>
static SRWLOCK s_lock = SRWLOCK_INIT;
#define LOCK()   AcquireSRWLockExclusive(&s_lock)
#define UNLOCK() ReleaseSRWLockExclusive(&s_lock)
#define snprintf _snprintf
#else
#include <pthread.h>
static pthread_mutex_t s_lock = PTHREAD_MUTEX_INITIALIZER;
#define LOCK()   pthread_mutex_lock(&s_lock)
#define UNLOCK() pthread_mutex_unlock(&s_lock)
#endif

typedef struct { const char *name, *res; } Alias;
typedef struct { const char *name; float w, h; } Size;
typedef struct { const char *res; const char *dir; const char *ext; int dpi; } File;

static char   s_root[512];
static float  s_scale = 2.0f;
static int    s_loaded, s_ready;

static char  *s_alias_buf, *s_size_buf, *s_list_buf[3];
static Alias *s_alias; static int s_nalias;
static Size  *s_size;  static int s_nsize;
static File  *s_file;  static int s_nfile;

static char *path_in_root(const char *rel)
{
    size_t a = strlen(s_root), b = strlen(rel), i;
    char *p = (char *)malloc(a + b + 2);
    if (!p) return NULL;
    memcpy(p, s_root, a);
    p[a] = SFS_SEP;
    for (i = 0; i <= b; i++) p[a + 1 + i] = rel[i] == '/' ? SFS_SEP : rel[i];
    return p;
}

/* ---- the guest's data files: assets/data/<name> ---- */

/* A plain file name, nothing that could lead out of the folder. */
static int data_name_ok(const char *name)
{
    const char *c;
    if (!name || !name[0] || name[0] == '.' || strlen(name) > 100) return 0;
    for (c = name; *c; c++)
        if (*c == '/' || *c == '\\' || *c == ':' || (unsigned char)*c < 0x20) return 0;
    return 1;
}

static char *data_path(const char *name)
{
    char rel[128];
    if (!data_name_ok(name) || !s_root[0]) return NULL;
    snprintf(rel, sizeof(rel), "assets/data/%s", name);
    return path_in_root(rel);
}

int apk_assets_has_data(const char *name)
{
    char *p = data_path(name);
    int has = p && sfs_file_size(p) > 0;
    free(p);
    return has;
}

uint8_t *apk_assets_read_data(const char *name, size_t *len)
{
    char *p = data_path(name);
    uint8_t *d = p ? sfs_read_all(p, len) : NULL;
    free(p);
    return d;
}

int apk_assets_write_data(const char *name, const void *data, size_t len)
{
    char *p = data_path(name);
    int r = -1;
    if (p && sfs_mkdirs_for_file(p) == 0) r = sfs_write_atomic(p, data, len);
    free(p);
    return r;
}

static char *load(const char *rel)
{
    char *p = path_in_root(rel);
    char *d = p ? (char *)sfs_read_all(p, NULL) : NULL;
    free(p);
    return d;
}

/* Split buf into lines in place; calls fn for each with up to 3 fields. */
static void each_line(char *buf, void (*fn)(char **f, int nf, void *ctx), void *ctx)
{
    char *line = buf;
    while (line && *line) {
        char *nl = strchr(line, '\n'), *f[3];
        int nf = 0;
        char *p = line;
        if (nl) *nl = 0;
        while (*p && nf < 3) {
            while (*p == ' ' || *p == '\t' || *p == '\r') *p++ = 0;
            if (!*p) break;
            f[nf++] = p;
            while (*p && *p != ' ' && *p != '\t' && *p != '\r') p++;
        }
        while (*p) { if (*p == '\r') *p = 0; p++; }
        if (nf) fn(f, nf, ctx);
        line = nl ? nl + 1 : NULL;
    }
}

static void on_alias(char **f, int nf, void *ctx)
{
    (void)ctx;
    if (nf == 3 && !strcmp(f[0], "drawable")) {
        s_alias[s_nalias].name = f[1];
        s_alias[s_nalias].res = f[2];
        s_nalias++;
    }
}

static void on_size(char **f, int nf, void *ctx)
{
    (void)ctx;
    if (nf == 3) {
        s_size[s_nsize].name = f[0];
        s_size[s_nsize].w = (float)atof(f[1]);
        s_size[s_nsize].h = (float)atof(f[2]);
        s_nsize++;
    }
}

/* "drawable-xhdpi-v4" -> 320; plain/version-only qualifiers -> 0 (no
   density); anything else (ldrtl, watch, night...) -> -1 (skip). */
static int dir_dpi(const char *dir, size_t len)
{
    static const struct { const char *q; int dpi; } k[] = {
        { "mdpi", 160 }, { "hdpi", 240 }, { "xhdpi", 320 }, { "xxhdpi", 480 },
        { "xxxhdpi", 640 }, { "nodpi", 0 }, { "anydpi", 0 } };
    size_t i = 8; /* past "drawable" */
    int dpi = 0;
    while (i < len) {
        size_t j = i + 1, q;
        int known = 0;
        while (j < len && dir[j] != '-') j++;
        /* qualifier dir[i+1 .. j) */
        for (q = 0; q < sizeof(k) / sizeof(k[0]); q++)
            if (strlen(k[q].q) == j - i - 1 && !memcmp(dir + i + 1, k[q].q, j - i - 1)) {
                dpi = k[q].dpi;
                known = 1;
            }
        if (!known && dir[i + 1] != 'v') return -1;
        i = j;
    }
    return dpi;
}

static void on_file(char **f, int nf, void *ctx)
{
    char *path = f[0], *dir, *slash, *dot;
    int dpi;
    (void)ctx;
    if (nf < 1 || path[0] == '#' || strncmp(path, "res/drawable", 12)) return;
    dir = path + 4;
    slash = strchr(dir, '/');
    if (!slash) return;
    dpi = dir_dpi(dir, (size_t)(slash - dir));
    if (dpi < 0) return;
    *slash = 0;
    dot = strchr(slash + 1, '.');
    if (!dot) return;
    *dot = 0;
    s_file[s_nfile].res = slash + 1;
    s_file[s_nfile].dir = dir;
    s_file[s_nfile].ext = dot + 1;
    s_file[s_nfile].dpi = dpi;
    s_nfile++;
}

static size_t count_lines(const char *s)
{
    size_t n = 1;
    for (; s && *s; s++) if (*s == '\n') n++;
    return n;
}

static int cmp_alias(const void *a, const void *b)
{ return strcmp(((const Alias *)a)->name, ((const Alias *)b)->name); }
static int cmp_size(const void *a, const void *b)
{ return strcmp(((const Size *)a)->name, ((const Size *)b)->name); }
static int cmp_file(const void *a, const void *b)
{
    const File *x = (const File *)a, *y = (const File *)b;
    int c = strcmp(x->res, y->res);
    return c ? c : x->dpi - y->dpi;
}

static void unload(void)
{
    int i;
    free(s_alias_buf); free(s_size_buf);
    for (i = 0; i < 3; i++) { free(s_list_buf[i]); s_list_buf[i] = NULL; }
    free(s_alias); free(s_size); free(s_file);
    s_alias_buf = s_size_buf = NULL;
    s_alias = NULL; s_size = NULL; s_file = NULL;
    s_nalias = s_nsize = s_nfile = 0;
    s_loaded = s_ready = 0;
}

static void ensure_loaded(void)
{
    static const char *lists[3] = { "base.lst", "density.lst", "extra.lst" };
    size_t nf = 0;
    int i;
    char *p;
    if (s_loaded || !s_root[0]) return;
    s_loaded = 1;

    /* a store completed before the libraries came from it lacks libs.lst */
    p = path_in_root("complete");
    s_ready = p && sfs_file_size(p) >= 0;
    free(p);
    p = path_in_root("libs.lst");
    if (!p || sfs_file_size(p) < 0) s_ready = 0;
    free(p);

    s_alias_buf = load("assets/phoenix_fat_client_aliases.txt");
    if (s_alias_buf) {
        s_alias = (Alias *)malloc(sizeof(Alias) * count_lines(s_alias_buf));
        if (s_alias) {
            each_line(s_alias_buf, on_alias, NULL);
            qsort(s_alias, s_nalias, sizeof(Alias), cmp_alias);
        }
    }
    s_size_buf = load("assets/phoenix_rn_image_sizes.txt");
    if (s_size_buf) {
        s_size = (Size *)malloc(sizeof(Size) * count_lines(s_size_buf));
        if (s_size) {
            each_line(s_size_buf, on_size, NULL);
            qsort(s_size, s_nsize, sizeof(Size), cmp_size);
        }
    }
    for (i = 0; i < 3; i++) {
        s_list_buf[i] = load(lists[i]);
        nf += count_lines(s_list_buf[i]);
    }
    s_file = (File *)malloc(sizeof(File) * nf);
    if (s_file) {
        for (i = 0; i < 3; i++)
            if (s_list_buf[i]) each_line(s_list_buf[i], on_file, NULL);
        qsort(s_file, s_nfile, sizeof(File), cmp_file);
    }
}

void apk_assets_configure(const char *local_folder, float scale)
{
    LOCK();
    unload();
    snprintf(s_root, sizeof(s_root), "%s%c%s%c%s", local_folder ? local_folder : "",
             SFS_SEP, "discord", SFS_SEP, SETUP_BUILD);
    s_root[sizeof(s_root) - 1] = 0;
    if (scale > 0.1f) s_scale = scale;
    UNLOCK();
}

void apk_assets_reload(void)
{
    LOCK();
    unload();
    UNLOCK();
}

int apk_assets_ready(void)
{
    int r;
    LOCK();
    ensure_loaded();
    r = s_ready;
    UNLOCK();
    return r;
}

const char *apk_assets_root(void)
{
    return s_root;
}

int apk_assets_guest_lib(const char *name, char *out, size_t n)
{
    char rel[96];
    char *p;
    int ok;
    if (!data_name_ok(name) || !s_root[0]) return 0;
    snprintf(rel, sizeof(rel), "%s%s", APKX_LIB_DIR, name);
    p = path_in_root(rel);
    ok = p && strlen(p) < n && sfs_file_size(p) > 0;
    if (ok) memcpy(out, p, strlen(p) + 1);
    free(p);
    return ok;
}

static float nan_f(void)
{
    uint32_t u = 0x7fc00000u;
    float f;
    memcpy(&f, &u, sizeof(f));
    return f;
}

/* Lower is better. */
static int rank(int dpi, int target)
{
    if (dpi == 0) return 100000;                 /* drawable/, last */
    if (dpi == target) return 0;
    if (dpi > target) return dpi - target;       /* higher, nearest first */
    return 50000 + (target - dpi);               /* lower, nearest first */
}

int apk_assets_resolve_drawable(const char *name, char *out_path, size_t n,
                                float *w_dp, float *h_dp)
{
    const char *res = name;
    const Alias *a;
    const Size *sz;
    Alias akey;
    Size skey;
    int lo, hi, best = -1, best_rank = 0x7fffffff, target, found = 0;

    if (w_dp) *w_dp = nan_f();
    if (h_dp) *h_dp = nan_f();
    if (!name || !*name) return 0;

    LOCK();
    ensure_loaded();

    skey.name = name;
    sz = s_size ? (const Size *)bsearch(&skey, s_size, s_nsize, sizeof(Size), cmp_size) : NULL;
    if (sz) {
        if (w_dp) *w_dp = sz->w;
        if (h_dp) *h_dp = sz->h;
    }

    akey.name = name;
    a = s_alias ? (const Alias *)bsearch(&akey, s_alias, s_nalias, sizeof(Alias), cmp_alias) : NULL;
    if (a) res = a->res;
    else if (!strncmp(name, "ic_mana_", 8) && strlen(name) < 120) {
        /* Not every ic_mana_ icon is in the alias table (the microphone of
           the voice message button is not), but 385 of the 417 that are
           follow one rule: ic_mana_x_y is the redesign's "xyicon", and
           ic_mana_x__secondary its "xiconsecondary". */
        static char made[200];
        const char *p = name + 8, *sec = strstr(p, "__secondary");
        size_t k = 0, end = sec ? (size_t)(sec - p) : strlen(p);
        int n = snprintf(made, sizeof(made), "design_components_icon_native_redesign_generated_images_");
        k = (size_t)(n > 0 ? n : 0);
        for (size_t i = 0; i < end && k + 16 < sizeof(made); i++)
            if (p[i] != '_') made[k++] = p[i];
        made[k] = 0;
        strncat(made, sec ? "iconsecondary" : "icon", sizeof(made) - strlen(made) - 1);
        res = made;
    }

    /* smallest bucket at or above the device's density */
    {
        float dpi = s_scale * 160.0f * 0.98f;
        target = dpi <= 160 ? 160 : dpi <= 240 ? 240 : dpi <= 320 ? 320 : dpi <= 480 ? 480 : 640;
    }

    /* lower bound of res in s_file */
    lo = 0; hi = s_nfile;
    while (lo < hi) {
        int mid = (lo + hi) / 2;
        if (strcmp(s_file[mid].res, res) < 0) lo = mid + 1; else hi = mid;
    }
    for (; lo < s_nfile && !strcmp(s_file[lo].res, res); lo++) {
        int r = rank(s_file[lo].dpi, target);
        if (r < best_rank) { best_rank = r; best = lo; }
    }
    if (best >= 0 && out_path && n) {
        int w = snprintf(out_path, n, "%s%cres%c%s%c%s.%s", s_root, SFS_SEP, SFS_SEP,
                         s_file[best].dir, SFS_SEP, s_file[best].res, s_file[best].ext);
        found = w > 0 && (size_t)w < n;
        if (!found) out_path[0] = 0;
    } else if (out_path && n) {
        out_path[0] = 0;
    }
    UNLOCK();
    return found;
}

/* ---- A drawable's pixels ----
 * The store's drawables and emoji are small PNG files.  Read through the
 * system (a StorageFile, a stream, a BitmapDecoder, its pixel data: four
 * asynchronous calls, each of them handed between pool threads and partly
 * to another process), an icon cost a few milliseconds of CPU on threads
 * that compete with the UI thread for the phone's two cores, and a screen
 * has dozens.  Read here it is a file read, an inflate and a loop.
 *
 * Every PNG kind but the interlaced: grey, RGB, palette, grey with alpha
 * and RGBA, at any depth, with a tRNS chunk.  16-bit samples are cut to 8.
 */
static uint32_t be32(const uint8_t *p)
{
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | p[3];
}

static int paeth(int a, int b, int c)
{
    int p = a + b - c, pa = p > a ? p - a : a - p, pb = p > b ? p - b : b - p, pc = p > c ? p - c : c - p;
    return (pa <= pb && pa <= pc) ? a : (pb <= pc ? b : c);
}

/* Undo the row filters in place.  raw: h rows of 1 + stride bytes. */
static int png_unfilter(uint8_t *raw, uint32_t h, size_t stride, size_t bpp)
{
    uint32_t y;
    size_t i;
    uint8_t *prev = NULL;
    for (y = 0; y < h; y++) {
        uint8_t *row = raw + (size_t)y * (stride + 1), f = row[0];
        uint8_t *cur = row + 1;
        switch (f) {
        case 0:
            break;
        case 1:
            for (i = bpp; i < stride; i++) cur[i] = (uint8_t)(cur[i] + cur[i - bpp]);
            break;
        case 2:
            if (prev) for (i = 0; i < stride; i++) cur[i] = (uint8_t)(cur[i] + prev[i]);
            break;
        case 3:
            for (i = 0; i < stride; i++) {
                int a = i >= bpp ? cur[i - bpp] : 0, b = prev ? prev[i] : 0;
                cur[i] = (uint8_t)(cur[i] + ((a + b) >> 1));
            }
            break;
        case 4:
            for (i = 0; i < stride; i++) {
                int a = i >= bpp ? cur[i - bpp] : 0, b = prev ? prev[i] : 0;
                int c = (prev && i >= bpp) ? prev[i - bpp] : 0;
                cur[i] = (uint8_t)(cur[i] + paeth(a, b, c));
            }
            break;
        default:
            return -1;
        }
        prev = cur;
    }
    return 0;
}

int apk_assets_decode_png(const char *path, uint8_t **out_bgra, unsigned *out_w, unsigned *out_h)
{
    FILE *f;
    long size;
    uint8_t *file = NULL, *idat = NULL, *raw = NULL, *px = NULL;
    const uint8_t *plte = NULL, *trns = NULL;
    size_t pos, idat_len = 0, plte_len = 0, trns_len = 0, stride, bpp, raw_len;
    uint32_t w = 0, h = 0, x, y;
    int depth = 0, type = 0, channels, have_ihdr = 0, ok = 0;

    *out_bgra = NULL;
    *out_w = *out_h = 0;
    f = fopen(path, "rb");
    if (!f) return 0;
    fseek(f, 0, SEEK_END);
    size = ftell(f);
    fseek(f, 0, SEEK_SET);
    if (size < 57 || size > 8 * 1024 * 1024) { fclose(f); return 0; }
    file = (uint8_t *)malloc((size_t)size);
    idat = (uint8_t *)malloc((size_t)size);
    if (!file || !idat || fread(file, 1, (size_t)size, f) != (size_t)size) { fclose(f); goto done; }
    fclose(f);
    if (memcmp(file, "\x89PNG\r\n\x1a\n", 8) != 0) goto done;

    for (pos = 8; pos + 12 <= (size_t)size; ) {
        uint32_t len = be32(file + pos);
        const uint8_t *tag = file + pos + 4, *body = file + pos + 8;
        if (len > (size_t)size - pos - 12) goto done;
        if (!memcmp(tag, "IHDR", 4) && len >= 13) {
            w = be32(body);
            h = be32(body + 4);
            depth = body[8];
            type = body[9];
            if (body[10] != 0 || body[11] != 0 || body[12] != 0) goto done;     /* interlaced: not here */
            have_ihdr = 1;
        } else if (!memcmp(tag, "PLTE", 4)) {
            plte = body; plte_len = len;
        } else if (!memcmp(tag, "tRNS", 4)) {
            trns = body; trns_len = len;
        } else if (!memcmp(tag, "IDAT", 4)) {
            memcpy(idat + idat_len, body, len);
            idat_len += len;
        } else if (!memcmp(tag, "IEND", 4)) {
            break;
        }
        pos += (size_t)len + 12;
    }
    if (!have_ihdr || w == 0 || h == 0 || w > 2048 || h > 2048 || idat_len < 6) goto done;
    switch (type) {
    case 0: channels = 1; if (depth != 1 && depth != 2 && depth != 4 && depth != 8 && depth != 16) goto done; break;
    case 2: channels = 3; if (depth != 8 && depth != 16) goto done; break;
    case 3: channels = 1; if (depth != 1 && depth != 2 && depth != 4 && depth != 8) goto done;
            if (!plte || plte_len < 3) goto done; break;
    case 4: channels = 2; if (depth != 8 && depth != 16) goto done; break;
    case 6: channels = 4; if (depth != 8 && depth != 16) goto done; break;
    default: goto done;
    }
    stride = ((size_t)w * channels * depth + 7) / 8;
    bpp = ((size_t)channels * depth + 7) / 8;
    raw_len = (size_t)h * (stride + 1);
    raw = (uint8_t *)malloc(raw_len);
    px = (uint8_t *)malloc((size_t)w * h * 4);
    if (!raw || !px) goto done;
    /* a zlib stream: two bytes of header, the deflate data, a checksum */
    if ((idat[0] & 0x0F) != 8 || (idat[1] & 0x20)) goto done;
    if (raw_inflate(idat + 2, idat_len - 2, raw, raw_len) != 0) goto done;
    if (png_unfilter(raw, h, stride, bpp) != 0) goto done;

    for (y = 0; y < h; y++) {
        const uint8_t *row = raw + (size_t)y * (stride + 1) + 1;
        uint8_t *d = px + (size_t)y * w * 4;
        size_t step = depth == 16 ? 2 : 1;          /* the high byte of a 16-bit sample */
        for (x = 0; x < w; x++, d += 4) {
            unsigned r, g, b, a = 255;
            if (type == 6) {
                r = row[x * 4 * step]; g = row[(x * 4 + 1) * step]; b = row[(x * 4 + 2) * step]; a = row[(x * 4 + 3) * step];
            } else if (type == 2) {
                r = row[x * 3 * step]; g = row[(x * 3 + 1) * step]; b = row[(x * 3 + 2) * step];
                if (trns && trns_len >= 6) {
                    if (depth == 8 ? (r == trns[1] && g == trns[3] && b == trns[5])
                                   : (!memcmp(row + x * 6, trns, 6)))
                        a = 0;
                }
            } else if (type == 4) {
                r = g = b = row[x * 2 * step]; a = row[(x * 2 + 1) * step];
            } else {
                /* one sample: a grey level or a palette index, 1 to 16 bits */
                unsigned v;
                if (depth == 16) v = row[x * 2];
                else if (depth == 8) v = row[x];
                else v = (row[(x * depth) >> 3] >> (8 - depth - ((x * depth) & 7))) & ((1u << depth) - 1);
                if (type == 3) {
                    if ((size_t)v * 3 + 2 >= plte_len) { r = g = b = 0; }
                    else { r = plte[v * 3]; g = plte[v * 3 + 1]; b = plte[v * 3 + 2]; }
                    if (trns && v < trns_len) a = trns[v];
                } else {
                    if (trns && trns_len >= 2) {
                        unsigned key = depth == 16 ? (unsigned)((trns[0] << 8) | trns[1]) : trns[1];
                        unsigned full = depth == 16 ? (unsigned)((row[x * 2] << 8) | row[x * 2 + 1]) : v;
                        if (full == key) a = 0;
                    }
                    /* a grey of fewer than 8 bits, spread over the whole range */
                    r = g = b = depth >= 8 ? v : v * 255u / ((1u << depth) - 1);
                }
            }
            /* premultiplied BGRA, as XAML's bitmaps are */
            d[0] = (uint8_t)((b * a + 127) / 255);
            d[1] = (uint8_t)((g * a + 127) / 255);
            d[2] = (uint8_t)((r * a + 127) / 255);
            d[3] = (uint8_t)a;
        }
    }
    *out_bgra = px;
    *out_w = w;
    *out_h = h;
    px = NULL;
    ok = 1;
done:
    free(file);
    free(idat);
    free(raw);
    free(px);
    return ok;
}
