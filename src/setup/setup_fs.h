/*
 * setup_fs.h — the few file operations the resource store needs, on Win32
 * (CreateFile2 / MoveFileExW, usable from a WP8.1 app) or POSIX for the
 * desktop test harness.  Paths are UTF-8.
 */
#ifndef PHOENIX_SETUP_FS_H
#define PHOENIX_SETUP_FS_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#ifdef _WIN32
#define SFS_SEP '\\'
#else
#define SFS_SEP '/'
#endif

/* Create every missing directory of path (which names a directory). */
int      sfs_mkdirs(const char *path);
/* Create the directories leading up to the file path. */
int      sfs_mkdirs_for_file(const char *path);
/* Write path.tmp, then rename it over path.  0 on success. */
int      sfs_write_atomic(const char *path, const void *data, size_t len);
/* Size of a regular file, or -1 when it does not exist. */
int64_t  sfs_file_size(const char *path);
int      sfs_remove(const char *path);
/* Whole file, NUL-terminated, malloc'd; NULL when it can't be read. */
uint8_t *sfs_read_all(const char *path, size_t *len);

/* A file written piece by piece (a library too large to hold whole):
   the pieces go to path.tmp, which sfs_commit renames over path and
   sfs_abort deletes.  Both free w. */
typedef struct SfsWriter SfsWriter;
SfsWriter *sfs_begin(const char *path);
int        sfs_put(SfsWriter *w, const void *data, size_t len);
int        sfs_commit(SfsWriter *w);
void       sfs_abort(SfsWriter *w);

#ifdef __cplusplus
}
#endif

#endif
