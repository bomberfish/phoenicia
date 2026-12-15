/*
 * setup_install.h — fill the resource store from APKs.
 *
 * Store layout (LocalCacheFolder\discord\359201\):
 *   assets\...  res\drawable-*\...   files mirrored from the zips
 *   base.lst      written when base's files are all in place: the
 *                 res/ paths it holds, one per line
 *   density.lst   the same for a density split (or a merged APK)
 *   lib\armeabi-v7a\*.so  Discord's code, from the config.armeabi_v7a split
 *   libs.lst      written when both libraries are in place: their names
 *   complete      written last: "build", "split" and "source" lines
 *
 * Every file is written to a temp name and renamed, and files already
 * present with the right size are skipped, so an interrupted run resumes.
 */
#ifndef PHOENIX_SETUP_INSTALL_H
#define PHOENIX_SETUP_INSTALL_H

#include "apk_extract.h"

#ifdef __cplusplus
extern "C" {
#endif

#define SETUP_BUILD        "359201"
#define SETUP_COMMIT       "423c725"

typedef struct {
    int  base_done;         /* base.lst is (now) in the store */
    int  density_done;      /* density.lst is (now) in the store */
    int  libs_done;         /* libs.lst: Discord's libraries are stored */
    char density[16];       /* "hdpi", "xxhdpi", ... what was installed */
    int  stamp_mismatch;    /* a base APK's build_stamp didn't match */
} SetupState;

/* Read which parts the store already holds. */
void setup_state_load(const char *store, SetupState *st);

/*
 * Install whatever src holds: a base APK, a density split, a merged APK
 * or an .apks/.xapk bundle (whose inner APKs are classified in turn).
 * strict: a build-stamp mismatch is an error (downloads) rather than a
 * warning (the user's own files).  Returns 0 if something useful was
 * installed, -1 on error or when the file held nothing we use.
 */
int setup_install_zip(const ApkxSource *src, const char *label, const ApkxSink *sink,
                      const char *store, int strict, SetupState *st);

/* All three parts present: write "complete".  0 on success. */
int setup_finish(const char *store, const SetupState *st, const char *source);

/* Remove "complete" (before a run that changes the store). */
void setup_reset_complete(const char *store);

#ifdef __cplusplus
}
#endif

#endif
