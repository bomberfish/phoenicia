#ifdef _MSC_VER
#include "msvc_compat.h"
#endif
#include "setup_fs.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#include <windows.h>

/* Absolute paths get the \\?\ prefix: the store root on the phone is ~95
   characters and a few drawable names are ~170, past MAX_PATH. */
static wchar_t *widen(const char *s)
{
    int n = MultiByteToWideChar(CP_UTF8, 0, s, -1, NULL, 0);
    int pre = s[0] && s[1] == ':' && s[2] == '\\' ? 4 : 0;
    wchar_t *w;
    if (n <= 0) return NULL;
    w = (wchar_t *)malloc((n + pre) * sizeof(wchar_t));
    if (!w) return NULL;
    if (pre) memcpy(w, L"\\\\?\\", 4 * sizeof(wchar_t));
    MultiByteToWideChar(CP_UTF8, 0, s, -1, w + pre, n);
    return w;
}

static int mkdir_one(const char *p)
{
    wchar_t *w = widen(p);
    int ok;
    if (!w) return -1;
    ok = CreateDirectoryW(w, NULL) || GetLastError() == ERROR_ALREADY_EXISTS;
    free(w);
    return ok ? 0 : -1;
}

int64_t sfs_file_size(const char *path)
{
    WIN32_FILE_ATTRIBUTE_DATA fa;
    wchar_t *w = widen(path);
    BOOL ok;
    if (!w) return -1;
    ok = GetFileAttributesExW(w, GetFileExInfoStandard, &fa);
    free(w);
    if (!ok || (fa.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) return -1;
    return ((int64_t)fa.nFileSizeHigh << 32) | fa.nFileSizeLow;
}

int sfs_remove(const char *path)
{
    wchar_t *w = widen(path);
    BOOL ok;
    if (!w) return -1;
    ok = DeleteFileW(w);
    free(w);
    return ok ? 0 : -1;
}

static int write_file(const char *path, const void *data, size_t len)
{
    wchar_t *w = widen(path);
    HANDLE h;
    const uint8_t *p = (const uint8_t *)data;
    if (!w) return -1;
    h = CreateFile2(w, GENERIC_WRITE, 0, CREATE_ALWAYS, NULL);
    free(w);
    if (h == INVALID_HANDLE_VALUE) return -1;
    while (len > 0) {
        DWORD chunk = len > (1u << 20) ? (1u << 20) : (DWORD)len, done = 0;
        if (!WriteFile(h, p, chunk, &done, NULL) || done != chunk) {
            CloseHandle(h);
            return -1;
        }
        p += done;
        len -= done;
    }
    CloseHandle(h);
    return 0;
}

static int rename_over(const char *from, const char *to)
{
    wchar_t *wf = widen(from), *wt = widen(to);
    BOOL ok = wf && wt && MoveFileExW(wf, wt, MOVEFILE_REPLACE_EXISTING);
    free(wf);
    free(wt);
    return ok ? 0 : -1;
}

uint8_t *sfs_read_all(const char *path, size_t *len)
{
    wchar_t *w = widen(path);
    HANDLE h;
    FILE_STANDARD_INFO fi;
    uint8_t *buf;
    size_t size, got = 0;
    if (len) *len = 0;
    if (!w) return NULL;
    h = CreateFile2(w, GENERIC_READ, FILE_SHARE_READ, OPEN_EXISTING, NULL);
    free(w);
    if (h == INVALID_HANDLE_VALUE) return NULL;
    if (!GetFileInformationByHandleEx(h, FileStandardInfo, &fi, sizeof(fi)) ||
        fi.EndOfFile.QuadPart > 256 * 1024 * 1024) {
        CloseHandle(h);
        return NULL;
    }
    size = (size_t)fi.EndOfFile.QuadPart;
    buf = (uint8_t *)malloc(size + 1);
    if (!buf) { CloseHandle(h); return NULL; }
    while (got < size) {
        DWORD done = 0;
        if (!ReadFile(h, buf + got, (DWORD)(size - got), &done, NULL) || done == 0) break;
        got += done;
    }
    CloseHandle(h);
    if (got != size) { free(buf); return NULL; }
    buf[size] = 0;
    if (len) *len = size;
    return buf;
}

typedef HANDLE sfs_handle;
#define SFS_NONE INVALID_HANDLE_VALUE

static sfs_handle open_new(const char *path)
{
    wchar_t *w = widen(path);
    HANDLE h;
    if (!w) return SFS_NONE;
    h = CreateFile2(w, GENERIC_WRITE, 0, CREATE_ALWAYS, NULL);
    free(w);
    return h;
}

static int put_all(sfs_handle h, const void *data, size_t len)
{
    const uint8_t *p = (const uint8_t *)data;
    while (len > 0) {
        DWORD chunk = len > (1u << 20) ? (1u << 20) : (DWORD)len, done = 0;
        if (!WriteFile(h, p, chunk, &done, NULL) || done != chunk) return -1;
        p += done;
        len -= done;
    }
    return 0;
}

static int close_file(sfs_handle h) { return CloseHandle(h) ? 0 : -1; }

#else /* POSIX, for the desktop harness */
#include <sys/stat.h>
#include <errno.h>
#include <unistd.h>

static int mkdir_one(const char *p)
{
    return (mkdir(p, 0755) == 0 || errno == EEXIST) ? 0 : -1;
}

int64_t sfs_file_size(const char *path)
{
    struct stat st;
    if (stat(path, &st) != 0 || !S_ISREG(st.st_mode)) return -1;
    return (int64_t)st.st_size;
}

int sfs_remove(const char *path) { return unlink(path); }

static int write_file(const char *path, const void *data, size_t len)
{
    FILE *f = fopen(path, "wb");
    if (!f) return -1;
    if (len && fwrite(data, 1, len, f) != len) { fclose(f); return -1; }
    return fclose(f) == 0 ? 0 : -1;
}

static int rename_over(const char *from, const char *to) { return rename(from, to); }

typedef FILE *sfs_handle;
#define SFS_NONE NULL

static sfs_handle open_new(const char *path) { return fopen(path, "wb"); }

static int put_all(sfs_handle h, const void *data, size_t len)
{
    return len && fwrite(data, 1, len, h) != len ? -1 : 0;
}

static int close_file(sfs_handle h) { return fclose(h) == 0 ? 0 : -1; }

uint8_t *sfs_read_all(const char *path, size_t *len)
{
    FILE *f = fopen(path, "rb");
    uint8_t *buf;
    long size;
    if (len) *len = 0;
    if (!f) return NULL;
    fseek(f, 0, SEEK_END);
    size = ftell(f);
    fseek(f, 0, SEEK_SET);
    buf = (uint8_t *)malloc((size_t)size + 1);
    if (!buf || fread(buf, 1, (size_t)size, f) != (size_t)size) {
        free(buf);
        fclose(f);
        return NULL;
    }
    fclose(f);
    buf[size] = 0;
    if (len) *len = (size_t)size;
    return buf;
}
#endif

int sfs_mkdirs(const char *path)
{
    size_t n = strlen(path), i;
    char *p = (char *)malloc(n + 1);
    int rc = 0;
    if (!p) return -1;
    memcpy(p, path, n + 1);
    for (i = 1; i <= n; i++) {
        if (p[i] == '/' || p[i] == '\\' || p[i] == 0) {
            char c = p[i];
            /* skip "C:" and the root */
            if (p[i - 1] == ':' || p[i - 1] == '/' || p[i - 1] == '\\') continue;
            p[i] = 0;
            /* Ancestors such as C:\Data may refuse us; only the last
               component's result counts. */
            rc = mkdir_one(p);
            p[i] = c;
        }
    }
    free(p);
    return rc;
}

int sfs_mkdirs_for_file(const char *path)
{
    const char *a = strrchr(path, '/'), *b = strrchr(path, '\\');
    const char *slash = a > b ? a : b;
    char *dir;
    int rc;
    if (!slash) return 0;
    dir = (char *)malloc((size_t)(slash - path) + 1);
    if (!dir) return -1;
    memcpy(dir, path, (size_t)(slash - path));
    dir[slash - path] = 0;
    rc = sfs_mkdirs(dir);
    free(dir);
    return rc;
}

int sfs_write_atomic(const char *path, const void *data, size_t len)
{
    size_t n = strlen(path);
    char *tmp = (char *)malloc(n + 5);
    int rc;
    if (!tmp) return -1;
    memcpy(tmp, path, n);
    memcpy(tmp + n, ".tmp", 5);
    rc = write_file(tmp, data, len);
    if (rc == 0) rc = rename_over(tmp, path);
    if (rc != 0) sfs_remove(tmp);
    free(tmp);
    return rc;
}

struct SfsWriter {
    sfs_handle h;
    char *path, *tmp;
    int failed;
};

SfsWriter *sfs_begin(const char *path)
{
    size_t n = strlen(path);
    SfsWriter *w = (SfsWriter *)calloc(1, sizeof(*w));
    if (!w) return NULL;
    w->path = (char *)malloc(n + 1);
    w->tmp = (char *)malloc(n + 5);
    if (!w->path || !w->tmp) goto fail;
    memcpy(w->path, path, n + 1);
    memcpy(w->tmp, path, n);
    memcpy(w->tmp + n, ".tmp", 5);
    w->h = open_new(w->tmp);
    if (w->h == SFS_NONE) goto fail;
    return w;
fail:
    free(w->path);
    free(w->tmp);
    free(w);
    return NULL;
}

int sfs_put(SfsWriter *w, const void *data, size_t len)
{
    if (!w || w->failed) return -1;
    if (put_all(w->h, data, len)) w->failed = 1;
    return w->failed ? -1 : 0;
}

static void writer_free(SfsWriter *w)
{
    free(w->path);
    free(w->tmp);
    free(w);
}

int sfs_commit(SfsWriter *w)
{
    int rc;
    if (!w) return -1;
    rc = close_file(w->h) || w->failed ? -1 : 0;
    if (rc == 0) rc = rename_over(w->tmp, w->path);
    if (rc != 0) sfs_remove(w->tmp);
    writer_free(w);
    return rc;
}

void sfs_abort(SfsWriter *w)
{
    if (!w) return;
    close_file(w->h);
    sfs_remove(w->tmp);
    writer_free(w);
}
