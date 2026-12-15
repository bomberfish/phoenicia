#ifdef _MSC_VER
#include "msvc_compat.h"
#endif
#include "setup_install.h"
#include "setup_fs.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _MSC_VER
#define snprintf _snprintf
#endif

/* A density split carries ~1150 drawables; base only a few dozen above
   mdpi.  Below this many high-density files we don't count it. */
#define DENSITY_MIN_FILES 200

static void say(const ApkxSink *s, int level, const char *fmt, ...)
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

static char *store_path(const char *store, const char *name)
{
    size_t a = strlen(store), b = strlen(name);
    char *p = (char *)malloc(a + b + 2);
    if (!p) return NULL;
    memcpy(p, store, a);
    p[a] = SFS_SEP;
    memcpy(p + a + 1, name, b + 1);
    return p;
}

static int store_has(const char *store, const char *name)
{
    char *p = store_path(store, name);
    int r = p && sfs_file_size(p) >= 0;
    free(p);
    return r;
}

static int store_write(const char *store, const char *name, const char *data, size_t len)
{
    char *p = store_path(store, name);
    int r;
    if (!p) return -1;
    sfs_mkdirs(store);
    r = sfs_write_atomic(p, data, len);
    free(p);
    return r;
}

void setup_state_load(const char *store, SetupState *st)
{
    char *p;
    uint8_t *c;
    memset(st, 0, sizeof(*st));
    st->base_done = store_has(store, "base.lst");
    st->density_done = store_has(store, "density.lst");
    st->libs_done = store_has(store, "libs.lst");
    /* the density's name lives in the first line of density.lst: "# hdpi" */
    p = store_path(store, "density.lst");
    c = p ? sfs_read_all(p, NULL) : NULL;
    if (c && c[0] == '#' && c[1] == ' ') {
        size_t i = 0;
        while (i < sizeof(st->density) - 1 && c[2 + i] && c[2 + i] != '\n') {
            st->density[i] = (char)c[2 + i];
            i++;
        }
        st->density[i] = 0;
    }
    free(c);
    free(p);
}

void setup_reset_complete(const char *store)
{
    char *p = store_path(store, "complete");
    if (p) sfs_remove(p);
    free(p);
}

/* Is the commit in build_stamp.json ours?  1 yes, 0 no, -1 unreadable. */
static int check_stamp(ApkxZip *z, const ApkxSink *sink, const char *label)
{
    size_t len;
    char *js = (char *)apkx_read_entry(z, "assets/build_stamp.json", &len);
    const char *c;
    char commit[48];
    size_t i = 0;
    if (!js) {
        say(sink, APKX_WARN, "%s: no readable build_stamp.json", label);
        return -1;
    }
    c = strstr(js, "\"commit\"");
    if (c) c = strchr(c + 8, '"');
    if (!c) {
        say(sink, APKX_WARN, "%s: build_stamp.json has no commit", label);
        free(js);
        return -1;
    }
    c++;
    while (c[i] && c[i] != '"' && i < sizeof(commit) - 1) { commit[i] = c[i]; i++; }
    commit[i] = 0;
    free(js);
    if (strncmp(commit, SETUP_COMMIT, strlen(SETUP_COMMIT)) == 0) {
        say(sink, APKX_INFO, "%s: build stamp %.12s matches build " SETUP_BUILD, label, commit);
        return 1;
    }
    say(sink, APKX_WARN, "%s: build stamp %.12s is not build " SETUP_BUILD " (" SETUP_COMMIT ")",
        label, commit);
    return 0;
}

static const char *density_name(const ApkxInfo *in)
{
    int best = in->n_xhdpi;
    const char *n = "hdpi";       /* config.hdpi delivers xhdpi files */
    if (in->n_xxhdpi > best) { best = in->n_xxhdpi; n = "xxhdpi"; }
    if (in->n_xxxhdpi > best) { best = in->n_xxxhdpi; n = "xxxhdpi"; }
    if (in->n_hdpi > best) { n = "hdpi"; }
    return n;
}

static int install_one(ApkxZip *z, const char *label, const ApkxSink *sink,
                       const char *store, int strict, SetupState *st, int depth);

static int install_bundle(ApkxZip *z, const char *label, const ApkxSink *sink,
                          const char *store, int strict, SetupState *st, int depth)
{
    int i, n = apkx_count(z), useful = 0;
    say(sink, APKX_INFO, "%s is a bundle; looking at the APKs inside", label);
    for (i = 0; i < n; i++) {
        const char *name = apkx_name(z, i);
        size_t len = strlen(name);
        ApkxSource inner;
        ApkxZip *iz;
        if (len < 5 || strcmp(name + len - 4, ".apk") || strchr(name, '/')) continue;
        if (sink->cancel && *sink->cancel) return -1;
        if (apkx_inner_source(z, i, &inner)) {
            say(sink, APKX_WARN, "%s: %s is compressed inside the bundle; skipped", label, name);
            continue;
        }
        iz = apkx_open(&inner, sink);
        if (!iz) {
            say(sink, APKX_WARN, "%s: %s is not a readable APK; skipped", label, name);
            continue;
        }
        {
            int r = install_one(iz, name, sink, store, strict, st, depth + 1);
            apkx_close(iz);
            if (r < 0) return -1;
            if (r > 0) useful++;
        }
    }
    return useful;
}

static int write_part(const char *store, const char *file, const char *head,
                      const char *index, size_t index_len)
{
    size_t hl = strlen(head);
    char *buf = (char *)malloc(hl + index_len + 1);
    int r;
    if (!buf) return -1;
    memcpy(buf, head, hl);
    if (index_len) memcpy(buf + hl, index, index_len);
    r = store_write(store, file, buf, hl + index_len);
    free(buf);
    return r;
}

/* Returns 1 if z gave us a part, 0 if it held nothing we use, -1 on error. */
static int install_one(ApkxZip *z, const char *label, const ApkxSink *sink,
                       const char *store, int strict, SetupState *st, int depth)
{
    ApkxInfo in;
    char *index = NULL;
    size_t index_len = 0;
    int hi, r, is_density;

    apkx_info(z, &in);
    hi = in.n_hdpi + in.n_xhdpi + in.n_xxhdpi + in.n_xxxhdpi;
    is_density = hi >= DENSITY_MIN_FILES;

    if (!in.has_base && !in.n_drawable && !in.n_libs) {
        if (in.n_apks && depth == 0)
            return install_bundle(z, label, sink, store, strict, st, depth) > 0 ? 1 : 0;
        say(sink, APKX_INFO, "%s: no resources we use; skipped", label);
        return 0;
    }

    if (in.has_base) {
        int s = check_stamp(z, sink, label);
        if (s == 0) {
            st->stamp_mismatch = 1;
            if (strict) {
                say(sink, APKX_ERROR, "%s is the wrong Discord build", label);
                return -1;
            }
        }
        say(sink, APKX_INFO, "%s: base APK%s (%d drawables, %d high-density)",
            label, is_density ? " with densities merged in" : "", in.n_drawable, hi);
    } else if (is_density) {
        say(sink, APKX_INFO, "%s: %s density split (%d drawables)", label,
            density_name(&in), in.n_drawable);
    } else if (in.n_libs) {
        say(sink, APKX_INFO, "%s: Discord's libraries for armeabi-v7a (%d of %d)", label,
            in.n_libs, APKX_NLIBS);
    } else {
        say(sink, APKX_INFO, "%s: %d drawables, too few for a density split", label, in.n_drawable);
    }

    r = apkx_extract(z, store, &index, &index_len);
    if (r < 0) {
        free(index);
        return -1;
    }

    if (in.n_libs == APKX_NLIBS) {
        char list[160];
        size_t at = 0;
        int i;
        for (i = 0; i < APKX_NLIBS; i++)
            at += snprintf(list + at, sizeof(list) - at, "%s%s\n", APKX_LIB_DIR, APKX_LIBS[i]);
        if (store_write(store, "libs.lst", list, at)) goto write_fail;
        st->libs_done = 1;
    } else if (in.n_libs) {
        say(sink, APKX_WARN, "%s lacks some of Discord's libraries", label);
    }
    if (in.has_base) {
        if (write_part(store, "base.lst", "# base\n", index, index_len)) goto write_fail;
        st->base_done = 1;
    }
    if (is_density) {
        char head[32];
        const char *dn = density_name(&in);
        snprintf(head, sizeof(head), "# %s\n", dn);
        head[sizeof(head) - 1] = 0;
        /* a merged APK lists its files in base.lst already */
        if (write_part(store, "density.lst", head, in.has_base ? NULL : index,
                       in.has_base ? 0 : index_len))
            goto write_fail;
        st->density_done = 1;
        strncpy(st->density, dn, sizeof(st->density) - 1);
    } else if (!in.has_base && !in.n_libs && index_len) {
        /* a handful of extra drawables: keep them findable */
        char *p = store_path(store, "extra.lst");
        size_t ol = 0;
        uint8_t *old = p ? sfs_read_all(p, &ol) : NULL;
        char *buf = (char *)malloc(ol + index_len + 1);
        if (buf) {
            if (ol) memcpy(buf, old, ol);
            memcpy(buf + ol, index, index_len);
            store_write(store, "extra.lst", buf, ol + index_len);
            free(buf);
        }
        free(old);
        free(p);
    }
    free(index);
    return 1;

write_fail:
    say(sink, APKX_ERROR, "could not write the store index");
    free(index);
    return -1;
}

int setup_install_zip(const ApkxSource *src, const char *label, const ApkxSink *sink,
                      const char *store, int strict, SetupState *st)
{
    ApkxZip *z;
    int r;
    if (sfs_mkdirs(store)) {
        say(sink, APKX_ERROR, "could not create %s", store);
        return -1;
    }
    z = apkx_open(src, sink);
    if (!z) {
        say(sink, APKX_ERROR, "%s is not a readable zip/APK", label);
        return -1;
    }
    r = install_one(z, label, sink, store, strict, st, 0);
    apkx_close(z);
    if (r == 0) say(sink, APKX_WARN, "%s held nothing Phoenicia uses", label);
    return r > 0 ? 0 : -1;
}

int setup_finish(const char *store, const SetupState *st, const char *source)
{
    char buf[160];
    if (!st->base_done || !st->density_done || !st->libs_done) return -1;
    snprintf(buf, sizeof(buf), "build " SETUP_BUILD "\nsplit config.%s\nsource %s\n",
             st->density[0] ? st->density : "unknown", source ? source : "unknown");
    buf[sizeof(buf) - 1] = 0;
    return store_write(store, "complete", buf, strlen(buf));
}
