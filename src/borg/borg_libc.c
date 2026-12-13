#include "msvc_compat.h"
/*
 * borg_libc.c — Core libc shim: errno, properties, string, math, misc.
 * Maps Bionic libc functions to Windows CRT / Win32 equivalents.
 *
 * Target: ARM (armv7), MSVC (VS2013), Windows Phone 8.1
 */

#include "borg_libc.h"
#include "borg_types.h"
#include "borg_io.h"

#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include <stdarg.h>
#include <math.h>
#include <errno.h>

/* ======================================================================
 * Per-thread errno (Linux-style: Bionic's __errno() returns int*)
 * ====================================================================== */

static __declspec(thread) int tls_bionic_errno = 0;

int *borg___errno(void)
{
    return &tls_bionic_errno;
}

int win32_to_bionic_errno(unsigned long win_err)
{
    switch (win_err) {
    case ERROR_SUCCESS:            return 0;
    case ERROR_FILE_NOT_FOUND:     return BORG_ENOENT;
    case ERROR_PATH_NOT_FOUND:     return BORG_ENOENT;
    case ERROR_ACCESS_DENIED:      return BORG_EACCES;
    case ERROR_INVALID_HANDLE:     return BORG_EBADF;
    case ERROR_NOT_ENOUGH_MEMORY:  return BORG_ENOMEM;
    case ERROR_OUTOFMEMORY:        return BORG_ENOMEM;
    case ERROR_INVALID_PARAMETER:  return BORG_EINVAL;
    case ERROR_BROKEN_PIPE:        return BORG_EPIPE;
    case ERROR_ALREADY_EXISTS:     return BORG_EEXIST;
    case ERROR_FILE_EXISTS:        return BORG_EEXIST;
    case ERROR_SHARING_VIOLATION:  return BORG_EBUSY;
    case ERROR_LOCK_VIOLATION:     return BORG_EBUSY;
    case ERROR_DISK_FULL:          return BORG_ENOSPC;
    case ERROR_DIR_NOT_EMPTY:      return BORG_ENOTEMPTY;
    case ERROR_NOT_SUPPORTED:      return BORG_ENOSYS;
    case ERROR_TIMEOUT:            return BORG_ETIMEDOUT;
    case WAIT_TIMEOUT:             return BORG_ETIMEDOUT;
    case ERROR_IO_PENDING:         return BORG_EINPROGRESS;
    default:                       return BORG_EIO;
    }
}

static void set_errno_from_win32(void)
{
    tls_bionic_errno = win32_to_bionic_errno(GetLastError());
}

/* ======================================================================
 * Android system properties
 * ====================================================================== */

/* The Android API level the guest is told.  21 from the start; the voice
   engine refuses anything under 24 and uses AAudio only from 28, so the
   host raises it before it makes the engine (borg_set_sdk_level). */
static int g_sdk_level = 21;

void borg_set_sdk_level(int level)
{
    g_sdk_level = level;
}

int __system_property_get(const char *name, char *value)
{
    if (!name || !value) return 0;

    if (strcmp(name, "ro.build.version.sdk") == 0)
        return sprintf(value, "%d", g_sdk_level);
    if (strcmp(name, "ro.build.version.release") == 0)
        return sprintf(value, "5.0");
    if (strcmp(name, "ro.product.model") == 0)
        return sprintf(value, "Lumia 1020");
    if (strcmp(name, "ro.product.manufacturer") == 0)
        return sprintf(value, "Nokia");
    if (strcmp(name, "ro.product.brand") == 0)
        return sprintf(value, "Nokia");
    if (strcmp(name, "ro.product.device") == 0)
        return sprintf(value, "elvis");
    if (strcmp(name, "ro.product.board") == 0)
        return sprintf(value, "MSM8960");
    if (strcmp(name, "ro.build.display.id") == 0)
        return sprintf(value, "LRX21T");
    if (strcmp(name, "ro.build.fingerprint") == 0)
        return sprintf(value, "Nokia/elvis/elvis:5.0/LRX21T/1:user/release-keys");
    if (strcmp(name, "ro.hardware") == 0)
        return sprintf(value, "qcom");
    if (strcmp(name, "persist.sys.language") == 0)
        return sprintf(value, "en");
    if (strcmp(name, "persist.sys.country") == 0)
        return sprintf(value, "US");
    if (strcmp(name, "ro.build.type") == 0)
        return sprintf(value, "user");
    if (strcmp(name, "ro.debuggable") == 0)
        return sprintf(value, "0");
    if (strcmp(name, "ro.secure") == 0)
        return sprintf(value, "1");
    if (strcmp(name, "ro.build.version.codename") == 0)
        return sprintf(value, "REL");
    if (strcmp(name, "ro.product.cpu.abi") == 0)
        return sprintf(value, "armeabi-v7a");
    if (strcmp(name, "ro.product.cpu.abilist") == 0)
        return sprintf(value, "armeabi-v7a,armeabi");

    value[0] = '\0';
    return 0;
}

/* ======================================================================
 * Process / thread identity
 * ====================================================================== */

borg_pid_t borg_getpid(void)
{
    return (borg_pid_t)GetCurrentProcessId();
}

borg_pid_t borg_gettid(void)
{
    return (borg_pid_t)GetCurrentThreadId();
}

int borg_tgkill(int tgid, int tid, int sig)
{
    /* No real signal delivery on Windows — stub */
    (void)tgid; (void)tid; (void)sig;
    tls_bionic_errno = BORG_ENOSYS;
    return -1;
}

/* ======================================================================
 * stat family
 * ====================================================================== */

static void filetime_to_bionic_timespec(const FILETIME *ft,
                                        struct borg_timespec *ts)
{
    /* FILETIME: 100ns intervals since 1601-01-01
     * Unix epoch: 1970-01-01 = 11644473600 seconds later */
    uint64_t ticks = ((uint64_t)ft->dwHighDateTime << 32) | ft->dwLowDateTime;
    uint64_t unix_usec = ticks / 10 - 11644473600ULL * 1000000ULL;
    ts->tv_sec  = (borg_time_t)(unix_usec / 1000000ULL);
    ts->tv_nsec = (long)((unix_usec % 1000000ULL) * 1000);
}

static void fill_bionic_stat(struct borg_stat *out,
                             const WIN32_FILE_ATTRIBUTE_DATA *attr,
                             const wchar_t *path)
{
    memset(out, 0, sizeof(*out));
    out->st_dev = 0;
    out->st_ino = 0;
    out->__st_ino = 0;

    if (attr->dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
        out->st_mode = 0040755;  /* S_IFDIR | 0755 */
        out->st_nlink = 2;
    } else {
        out->st_mode = 0100644;  /* S_IFREG | 0644 */
        out->st_nlink = 1;
    }

    out->st_size = ((int64_t)attr->nFileSizeHigh << 32) | attr->nFileSizeLow;
    out->st_blksize = 4096;
    out->st_blocks  = (out->st_size + 511) / 512;

    filetime_to_bionic_timespec(&attr->ftLastAccessTime, &out->st_atim);
    filetime_to_bionic_timespec(&attr->ftLastWriteTime,  &out->st_mtim);
    filetime_to_bionic_timespec(&attr->ftCreationTime,   &out->st_ctim);

    (void)path;
}

int borg_stat(const char *path, struct borg_stat *buf)
{
    wchar_t wpath[MAX_PATH];
    WIN32_FILE_ATTRIBUTE_DATA attr;

    /* the guest's own files are where borg_io puts them */
    if (path && strncmp(path, "/data/data/", 11) == 0)
        borg_translate_path(path, wpath, MAX_PATH);
    else
        MultiByteToWideChar(CP_UTF8, 0, path, -1, wpath, MAX_PATH);
    if (!GetFileAttributesExW(wpath, GetFileExInfoStandard, &attr)) {
        set_errno_from_win32();
        return -1;
    }
    fill_bionic_stat(buf, &attr, wpath);
    return 0;
}

int borg_lstat(const char *path, struct borg_stat *buf)
{
    /* WP8.1 doesn't have real symlinks — treat as stat */
    return borg_stat(path, buf);
}

int borg_fstat(int fd, struct borg_stat *buf)
{
    /* TODO: implement via fd table → HANDLE → GetFileInformationByHandle */
    (void)fd; (void)buf;
    tls_bionic_errno = BORG_ENOSYS;
    return -1;
}

/* ======================================================================
 * String utilities
 * ====================================================================== */

size_t borg_strlcpy(char *dst, const char *src, size_t size)
{
    size_t srclen = strlen(src);
    if (size > 0) {
        size_t copylen = (srclen >= size) ? size - 1 : srclen;
        memcpy(dst, src, copylen);
        dst[copylen] = '\0';
    }
    return srclen;
}

size_t borg_strlcat(char *dst, const char *src, size_t size)
{
    size_t dstlen = strlen(dst);
    size_t srclen = strlen(src);
    if (dstlen < size) {
        size_t room = size - dstlen - 1;
        size_t copylen = (srclen < room) ? srclen : room;
        memcpy(dst + dstlen, src, copylen);
        dst[dstlen + copylen] = '\0';
    }
    return dstlen + srclen;
}

char *borg_strndup(const char *s, size_t n)
{
    size_t len = strlen(s);
    char *dup;
    if (len > n) len = n;
    dup = (char *)malloc(len + 1);
    if (dup) {
        memcpy(dup, s, len);
        dup[len] = '\0';
    }
    return dup;
}

/* ======================================================================
 * abort / exit
 * ====================================================================== */

void borg_abort(void)
{
    {
        extern void host_log(const char *msg);
        char lb[96];
        snprintf(lb, sizeof(lb), "[shim] abort path reached on tid %u - terminating process",
                 (unsigned)GetCurrentThreadId());
        host_log(lb);
    }
    /* TerminateProcess is available on WP8.1 */
    TerminateProcess(GetCurrentProcess(), 3);
}

void borg__exit(int status)
{
    {
        extern void host_log(const char *msg);
        char lb[96];
        snprintf(lb, sizeof(lb), "[shim] exit(%d) called by guest - terminating process", status);
        host_log(lb);
    }
    TerminateProcess(GetCurrentProcess(), (UINT)status);
}

/* ======================================================================
 * Memory.
 *
 * malloc/calloc/realloc/free forward to the CRT heap.  Over-aligned blocks
 * (memalign / posix_memalign with alignment > 8) need care: borg lets
 * the caller release them with plain free(), and Rust's allocator does
 * exactly that, but a CRT _aligned_malloc() pointer passed to free()
 * corrupts the heap and the process is fail-fasted without any exception
 * being reported.  So over-aligned blocks are carved out of a larger
 * malloc() block and remembered in a side table that free()/realloc()
 * consult.
 * ====================================================================== */

#define ALIGNED_BUCKETS 1024
typedef struct aligned_node {
    struct aligned_node *next;
    void   *user;
    void   *base;
    size_t  size;
} aligned_node_t;

static aligned_node_t *g_aligned[ALIGNED_BUCKETS];
static volatile LONG   g_aligned_live;
static SRWLOCK         g_aligned_lock = SRWLOCK_INIT;

static unsigned aligned_hash(const void *p)
{
    return (unsigned)(((uintptr_t)p >> 4) * 2654435761u) >> 22;     /* 10 bits */
}

/* Remove and return the node for an over-aligned block (NULL if p is an
   ordinary malloc block). */
static aligned_node_t *aligned_take(void *p)
{
    aligned_node_t **pp, *n = NULL;
    if (!g_aligned_live) return NULL;
    AcquireSRWLockExclusive(&g_aligned_lock);
    for (pp = &g_aligned[aligned_hash(p)]; *pp; pp = &(*pp)->next) {
        if ((*pp)->user == p) {
            n = *pp;
            *pp = n->next;
            InterlockedDecrement(&g_aligned_live);
            break;
        }
    }
    ReleaseSRWLockExclusive(&g_aligned_lock);
    return n;
}

void *borg_malloc(size_t size)             { return malloc(size); }
void *borg_calloc(size_t n, size_t size)   { return calloc(n, size); }

void borg_free(void *ptr)
{
    aligned_node_t *n;
    if (!ptr) return;
    n = aligned_take(ptr);
    if (n) {
        free(n->base);
        free(n);
        return;
    }
    free(ptr);
}

void *borg_realloc(void *ptr, size_t size)
{
    aligned_node_t *n = ptr ? aligned_take(ptr) : NULL;
    if (n) {
        /* borg gives no alignment guarantee for the result either */
        void *q = malloc(size ? size : 1);
        if (q) memcpy(q, ptr, n->size < size ? n->size : size);
        free(n->base);
        free(n);
        return q;
    }
    return realloc(ptr, size);
}

void *borg_memalign(size_t alignment, size_t size)
{
    aligned_node_t *n;
    uint8_t *base;
    void *user;
    unsigned h;

    if (alignment <= 8)                  /* the CRT heap aligns to 8 already */
        return malloc(size);
    if (alignment & (alignment - 1))     /* not a power of two */
        return NULL;
    if (size + alignment < size)
        return NULL;
    base = (uint8_t*)malloc(size + alignment);
    n = (aligned_node_t*)malloc(sizeof(*n));
    if (!base || !n) {
        free(base);
        free(n);
        return NULL;
    }
    user = (void*)(((uintptr_t)base + alignment - 1) & ~(uintptr_t)(alignment - 1));
    n->user = user;
    n->base = base;
    n->size = size;
    h = aligned_hash(user);
    AcquireSRWLockExclusive(&g_aligned_lock);
    n->next = g_aligned[h];
    g_aligned[h] = n;
    InterlockedIncrement(&g_aligned_live);
    ReleaseSRWLockExclusive(&g_aligned_lock);
    return user;
}

int borg_posix_memalign(void **memptr, size_t alignment, size_t size)
{
    void *p;
    if (alignment < sizeof(void*) || (alignment & (alignment - 1)))
        return BORG_EINVAL;
    p = borg_memalign(alignment, size);
    if (!p) return BORG_ENOMEM;
    *memptr = p;
    return 0;
}

/* ======================================================================
 * String/mem ops — forward to CRT (exported for symbol resolution)
 * ====================================================================== */

void  *borg_memcpy(void *d, const void *s, size_t n)  { return memcpy(d, s, n); }
void  *borg_memmove(void *d, const void *s, size_t n) { return memmove(d, s, n); }
void  *borg_memset(void *s, int c, size_t n)           { return memset(s, c, n); }
int    borg_memcmp(const void *a, const void *b, size_t n) { return memcmp(a, b, n); }
size_t borg_strlen(const char *s)                      { return strlen(s); }
char  *borg_strcpy(char *d, const char *s)             { return strcpy(d, s); }
char  *borg_strncpy(char *d, const char *s, size_t n)  { return strncpy(d, s, n); }
char  *borg_strcat(char *d, const char *s)             { return strcat(d, s); }
int    borg_strcmp(const char *a, const char *b)        { return strcmp(a, b); }
int    borg_strncmp(const char *a, const char *b, size_t n) { return strncmp(a, b, n); }
char  *borg_strchr(const char *s, int c)               { return (char*)strchr(s, c); }
char  *borg_strrchr(const char *s, int c)              { return (char*)strrchr(s, c); }
char  *borg_strstr(const char *h, const char *n)       { return (char*)strstr(h, n); }
char  *borg_strdup(const char *s)                      { return _strdup(s); }
char  *borg_strerror(int errnum)                       { return strerror(errnum); }
int    borg_strcasecmp(const char *a, const char *b)   { return _stricmp(a, b); }
int    borg_strncasecmp(const char *a, const char *b, size_t n) { return _strnicmp(a, b, n); }

/* ======================================================================
 * stdio (minimal)
 * ====================================================================== */

int borg_printf(const char *fmt, ...)
{
    int ret;
    va_list ap;
    va_start(ap, fmt);
    ret = vprintf(fmt, ap);
    va_end(ap);
    return ret;
}

int borg_fprintf(void *stream, const char *fmt, ...)
{
    int ret;
    va_list ap;
    va_start(ap, fmt);
    ret = vfprintf((FILE*)stream, fmt, ap);
    va_end(ap);
    return ret;
}

int borg_snprintf(char *str, size_t size, const char *fmt, ...)
{
    int ret;
    va_list ap;
    va_start(ap, fmt);
    ret = _vsnprintf(str, size, fmt, ap);
    va_end(ap);
    if (ret < 0 && size > 0) str[size - 1] = '\0';
    return ret;
}

int borg_vsnprintf(char *str, size_t size, const char *fmt, va_list ap)
{
    int ret = _vsnprintf(str, size, fmt, ap);
    if (ret < 0 && size > 0) str[size - 1] = '\0';
    return ret;
}

int borg_sscanf(const char *str, const char *fmt, ...)
{
    int ret;
    va_list ap;
    va_start(ap, fmt);
    ret = vsscanf(str, fmt, ap);
    va_end(ap);
    return ret;
}

/* ======================================================================
 * Math — forward to CRT
 * ====================================================================== */

double borg_log(double x)       { return log(x); }
double borg_log2(double x)      { return log(x) / log(2.0); }
double borg_exp(double x)       { return exp(x); }
double borg_pow(double b, double e) { return pow(b, e); }
double borg_sqrt(double x)      { return sqrt(x); }
double borg_ceil(double x)      { return ceil(x); }
double borg_floor(double x)     { return floor(x); }
double borg_round(double x)     { return floor(x + 0.5); }
double borg_fabs(double x)      { return fabs(x); }
float  borg_logf(float x)       { return logf(x); }
float  borg_expf(float x)       { return expf(x); }
float  borg_sqrtf(float x)      { return sqrtf(x); }
float  borg_ceilf(float x)      { return ceilf(x); }
float  borg_floorf(float x)     { return floorf(x); }
float  borg_roundf(float x)     { return floorf(x + 0.5f); }
float  borg_fabsf(float x)      { return fabsf(x); }

/* ======================================================================
 * setjmp / longjmp
 * ====================================================================== */

/*
 * TODO: Bionic arm32 jmp_buf stores VFP regs and differs from MSVC's.
 * For now, map to MSVC setjmp. This requires the .so to only use
 * setjmp/longjmp for error recovery (not for context switching),
 * which is true for Discord's Phoenix core.
 */
int borg_setjmp(borg_jmp_buf env)
{
    /* MSVC's setjmp stores to a jmp_buf that is typically smaller.
     * We just use the first portion of the 64-int buffer. */
    return setjmp((jmp_buf*)env);
}

int borg__setjmp(borg_jmp_buf env)
{
    return setjmp((jmp_buf*)env);
}

int borg_sigsetjmp(borg_jmp_buf env, int savesigs)
{
    (void)savesigs;
    return setjmp((jmp_buf*)env);
}

void borg_longjmp(borg_jmp_buf env, int val)
{
    longjmp((jmp_buf*)env, val);
}

/* ======================================================================
 * Locale stubs
 * ====================================================================== */

void *borg_setlocale(int category, const char *locale)
{
    (void)category; (void)locale;
    return NULL;
}

void *borg_uselocale(void *newloc)
{
    (void)newloc;
    return NULL;
}

/* ======================================================================
 * Environment — simple in-process storage (getenv/_putenv unavailable on WP8.1)
 * ====================================================================== */

#define ENV_MAX 128
static struct { char *key; char *val; } s_env[ENV_MAX];
static int s_env_count = 0;

char *borg_getenv(const char *name)
{
    int i;
    if (!name) return NULL;
    for (i = 0; i < s_env_count; i++) {
        if (s_env[i].key && strcmp(s_env[i].key, name) == 0)
            return s_env[i].val;
    }
    return NULL;
}

int borg_setenv(const char *name, const char *value, int overwrite)
{
    int i;
    if (!name) return -1;
    for (i = 0; i < s_env_count; i++) {
        if (s_env[i].key && strcmp(s_env[i].key, name) == 0) {
            if (!overwrite) return 0;
            free(s_env[i].val);
            s_env[i].val = strdup(value ? value : "");
            return 0;
        }
    }
    if (s_env_count >= ENV_MAX) return -1;
    s_env[s_env_count].key = strdup(name);
    s_env[s_env_count].val = strdup(value ? value : "");
    s_env_count++;
    return 0;
}

/* ======================================================================
 * Random
 * ====================================================================== */

static unsigned int rand_state = 1;

long borg_random(void) { return (long)rand(); }
int  borg_rand(void)   { return rand(); }
void borg_srand(unsigned int seed) { srand(seed); }

/* ======================================================================
 * Sort / search / conversion — forward to CRT
 * ====================================================================== */

void borg_qsort(void *base, size_t nmemb, size_t size,
                  int (*compar)(const void*, const void*))
{
    qsort(base, nmemb, size, compar);
}

void *borg_bsearch(const void *key, const void *base, size_t nmemb,
                     size_t size, int (*compar)(const void*, const void*))
{
    return bsearch(key, base, nmemb, size, compar);
}

int      borg_atoi(const char *s)                           { return atoi(s); }
long     borg_atol(const char *s)                           { return atol(s); }
long     borg_strtol(const char *s, char **e, int b)        { return strtol(s, e, b); }
unsigned long borg_strtoul(const char *s, char **e, int b)  { return strtoul(s, e, b); }
int64_t  borg_strtoll(const char *s, char **e, int b)       { return _strtoi64(s, e, b); }
uint64_t borg_strtoull(const char *s, char **e, int b)      { return _strtoui64(s, e, b); }
double   borg_strtod(const char *s, char **e)               { return strtod(s, e); }

/* ======================================================================
 * Initialization
 * ====================================================================== */

void borg_libc_init(void)
{
    /* Nothing needed yet — TLS errno is automatic */
}
