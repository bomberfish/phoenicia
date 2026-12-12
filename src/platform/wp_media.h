/*
 * wp_media.h — the phone's pictures and files, for the guest's MediaPicker.
 *
 * A file the user picked, or one listed from the photo library, is known
 * to the guest only by a handle ("picked://p12").  The handles and the
 * StorageFiles behind them live here; everything is asynchronous and the
 * callbacks may arrive on any thread.
 */
#ifndef WP_MEDIA_H
#define WP_MEDIA_H

#include <stdint.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    char    handle[32];
    char    name[260];
    char    mime[80];
    int64_t size;
    int32_t width, height;      /* 0 when not known */
} wp_media_file_t;

/* status: "granted" or "denied" (library); error: NULL unless the request
 * could not be carried out.  files/n may be empty. */
typedef void (*wp_media_files_cb)(int32_t id, const char *status,
                                  const wp_media_file_t *files, int n,
                                  const char *error, void *ctx);

typedef void (*wp_media_read_cb)(int32_t id, const uint8_t *data, size_t len,
                                 int64_t total_size, const char *error, void *ctx);

/* The newest pictures of the phone's photo library, at most max. */
void wp_media_library(int32_t id, int max, wp_media_files_cb cb, void *ctx);

/* The system picker.  kind: "files" for any file, "images" for pictures,
 * else pictures and videos.  The app is suspended while the picker is up
 * (and may be closed by the system; then the callback never comes). */
void wp_media_pick(int32_t id, const char *kind, int max, wp_media_files_cb cb, void *ctx);

/* The records of some handles again; unknown ones are left out. */
void wp_media_describe(int32_t id, const char **handles, int n, wp_media_files_cb cb, void *ctx);

/* Bytes of a file from offset on, at most max_bytes (negative: to the
 * end).  An offset at or past the end gives an empty result. */
void wp_media_read(int32_t id, const char *handle, int64_t offset, int64_t max_bytes,
                   wp_media_read_cb cb, void *ctx);

void wp_media_release(const char *handle);

#ifdef __cplusplus
}
#endif

#ifdef __cplusplus_winrt
/* The file behind a handle, or null. */
Windows::Storage::StorageFile^ wp_media_storage_file(const char *handle);

/* App::OnActivated hands the picker's result back here.  Returns false if
 * the continuation is not one of ours. */
bool wp_media_continue(Windows::Foundation::Collections::IVectorView<Windows::Storage::StorageFile^>^ files,
                       Windows::Foundation::Collections::ValueSet^ data);
#endif

#endif /* WP_MEDIA_H */
