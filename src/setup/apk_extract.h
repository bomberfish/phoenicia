/*
 * apk_extract.h — pull Discord's resources out of an APK (a zip) through a
 * random-access read callback, so the same code serves HTTP Range requests
 * against Google's CDN and a file the user picked.
 *
 * Only the zip's End Of Central Directory, the central directory and the
 * wanted entries are read; nearby entries are fetched together in one read.
 */
#ifndef PHOENIX_APK_EXTRACT_H
#define PHOENIX_APK_EXTRACT_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Read len bytes at off into dst.  0 on success, -1 on failure (the
   callback logs the reason itself). */
typedef int (*apkx_read_fn)(void *ctx, uint64_t off, uint32_t len, uint8_t *dst);

typedef struct {
    apkx_read_fn read;
    void        *ctx;
    uint64_t     size;
} ApkxSource;

enum { APKX_INFO = 0, APKX_WARN = 1, APKX_ERROR = 2 };

typedef struct {
    void (*log)(void *ctx, int level, const char *msg);
    /* total == 0 means "unknown length" (show an indeterminate bar). */
    void (*progress)(void *ctx, const char *status, uint64_t done, uint64_t total);
    volatile long *cancel;          /* non-zero: stop at the next entry */
    void *ctx;
} ApkxSink;

/* Discord's own code, which the app does not ship: the armeabi-v7a
   split's two libraries the host loads (guest_runtime.c). */
#define APKX_LIB_DIR  "lib/armeabi-v7a/"
#define APKX_NLIBS    2
extern const char *const APKX_LIBS[APKX_NLIBS];

typedef struct ApkxZip ApkxZip;

/* What an archive holds, from its directory (not its file name). */
typedef struct {
    int has_base;           /* assets/phoenix_rn_image_sizes.txt */
    int has_build_stamp;
    int n_apks;             /* *.apk entries: an .apks/.xapk bundle */
    int n_drawable;         /* res/drawable*.png|webp we would extract */
    int n_libs;             /* of APKX_LIBS, from the armeabi-v7a split */
    int n_mdpi, n_hdpi, n_xhdpi, n_xxhdpi, n_xxxhdpi;
} ApkxInfo;

ApkxZip *apkx_open(const ApkxSource *src, const ApkxSink *sink);
void     apkx_close(ApkxZip *z);
void     apkx_info(const ApkxZip *z, ApkxInfo *out);

/* Number of entries and their names, for walking a bundle. */
int         apkx_count(const ApkxZip *z);
const char *apkx_name(const ApkxZip *z, int i);

/* A source over entry i of z, which must be stored (method 0): an APK
   inside an .apks/.xapk.  Returns 0 and fills *out (valid while z lives);
   -1 if the entry is compressed or its header is bad. */
int apkx_inner_source(ApkxZip *z, int i, ApkxSource *out);

/* Read a small entry fully into memory (NUL-terminated, malloc'd). */
uint8_t *apkx_read_entry(ApkxZip *z, const char *name, size_t *len);

/*
 * Extract every wanted entry into root (a directory; zip paths are
 * mirrored below it).  Entries already present with the right size are
 * skipped, so an interrupted run resumes.  Each extracted drawable's zip
 * path is appended to *index (a growing '\n'-separated list; may be NULL).
 * Returns the number of files written or skipped, or -1 on failure/cancel.
 */
int apkx_extract(ApkxZip *z, const char *root, char **index, size_t *index_len);

/* Is this zip path one we keep?  (Exposed for the test harness.) */
int apkx_wanted(const char *name);

#ifdef __cplusplus
}
#endif

#endif
