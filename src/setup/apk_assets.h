/*
 * apk_assets.h — find Discord's APK resources in the local store that the
 * setup screen fills (LocalCacheFolder\discord\359201\).
 *
 * The tables load on first use; lookups after that are binary searches.
 * Safe to call from any thread.
 */
#ifndef PHOENIX_APK_ASSETS_H
#define PHOENIX_APK_ASSETS_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Set once at startup, before any other call: the app's LocalCacheFolder
   path (the store is <cache>\discord\359201) and the device's raw pixels per
   view pixel (2.0 on a Lumia 1020), which picks the density bucket. */
void apk_assets_configure(const char *local_folder, float scale);

/* 1 when the store holds a complete install: its "complete" marker, and
   Discord's libraries (a store made before they came from it has none). */
int apk_assets_ready(void);

/* The store's directory, without a trailing separator ("" before
   apk_assets_configure). */
const char *apk_assets_root(void);

/* The stored path of one of Discord's libraries (APKX_LIBS), which the
   host loads from there: 1, or 0 when it isn't stored. */
int apk_assets_guest_lib(const char *name, char *out, size_t n);

/*
 * Resolve a res:// drawable.  name is what follows "res://", e.g.
 * "ic_mana_chat".  It goes through phoenix_fat_client_aliases.txt
 * ("drawable <name> <resource>"), or is used as is when not aliased, and
 * the best density present is chosen: the device's own, then higher ones
 * (nearest first), then lower ones, then density-independent drawable/.
 *
 * On success returns 1, writes the absolute file path to out_path, and
 * the size in dp from phoenix_rn_image_sizes.txt to *w_dp and *h_dp (NaN
 * when the name isn't listed; either pointer may be NULL).  Returns 0 when not
 * found (or out_path is too small).
 */
int apk_assets_resolve_drawable(const char *name, char *out_path, size_t n,
                                float *w_dp, float *h_dp);

/*
 * Decode a PNG file of the store (a drawable, an emoji) into premultiplied
 * BGRA, top row first, 4 bytes a pixel: *out_bgra is malloc'd, the caller
 * frees it.  Returns 1, or 0 for a file that is not there, not a PNG, larger
 * than 2048 pixels a side or interlaced (the system's decoder can be tried
 * then).  Any thread.
 */
int apk_assets_decode_png(const char *path, uint8_t **out_bgra, unsigned *out_w, unsigned *out_h);

/* Drop the loaded tables; the next call reloads them (after setup). */
void apk_assets_reload(void);

/* The guest's own data files (assets/data/<name> in Discord's package:
   "tzdb.bin", the time zone rules, and "intl-locales.bin", how each
   locale writes dates and numbers).  The guest asks for them by name
   through the Data module.  read gives a malloc'd copy, or NULL. */
int      apk_assets_has_data(const char *name);
uint8_t *apk_assets_read_data(const char *name, size_t *len);
int      apk_assets_write_data(const char *name, const void *data, size_t len);

/* Fetch the data files a store made by an earlier version lacks, in the
   background (setup_topup.cpp).  They are there from the next launch. */
void apk_assets_top_up(void);

#ifdef __cplusplus
}
#endif

#endif
