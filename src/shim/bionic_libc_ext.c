#include "msvc_compat.h"
/*
 * bionic_libc_ext.c — Extended libc shim implementations.
 * Fortify wrappers, OpenSSL allocators, stdio, math, wchar, misc stubs.
 *
 * Target: ARM (armv7), MSVC (VS2013), Windows Phone 8.1
 * Also compilable on POSIX (macOS/Linux) for syntax checking.
 */

#include "bionic_libc_ext.h"
#include "bionic_libc.h"
#include "bionic_io.h"
#include "bionic_time.h"

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
/* bcrypt.h missing from WP8.1 SDK — declare what we need manually.
   bcrypt.lib is not in the WP8.1 SDK, so load bcrypt.dll at runtime. */
#ifndef BCRYPT_USE_SYSTEM_PREFERRED_RNG
#define BCRYPT_USE_SYSTEM_PREFERRED_RNG 0x00000002
#endif
typedef long NTSTATUS;
typedef NTSTATUS (__stdcall *PFN_BCryptGenRandom)(void *, unsigned char *,
                                                   unsigned long, unsigned long);
static PFN_BCryptGenRandom s_BCryptGenRandom;
static int bcrypt_init_done;
static void ensure_bcrypt(void)
{
    HMODULE h;
    if (bcrypt_init_done) return;
    bcrypt_init_done = 1;
    h = LoadPackagedLibrary(L"bcrypt.dll", 0);
    if (!h) h = GetModuleHandleW(L"bcrypt.dll");
    if (h) s_BCryptGenRandom = (PFN_BCryptGenRandom)GetProcAddress(h, "BCryptGenRandom");
}
#else
#include <sys/types.h>
#include <unistd.h>
#include <fcntl.h>
#endif

#include <stdlib.h>
#include <string.h>
#include <intrin.h>
#include <stdio.h>
#include <stdarg.h>
#include <math.h>
#include <wchar.h>
#include <locale.h>
#include <errno.h>
#include <time.h>

/* ======================================================================
 * 1. __*_chk fortified libc wrappers
 *
 * Bionic's FORTIFY_SOURCE emits calls to __*_chk variants that carry
 * a destination buffer size for runtime bounds checking.  Our shim
 * ignores the size-check parameter and forwards to the unchecked CRT
 * function — the ARM .so was already built, so the check is baked in
 * at the call site; we just need to supply the symbol.
 * ====================================================================== */

void *bionic___memcpy_chk(void *dst, const void *src, size_t count,
                          size_t dst_len)
{
    (void)dst_len;
    return memcpy(dst, src, count);
}

void *bionic___memset_chk(void *dst, int c, size_t count, size_t dst_len)
{
    (void)dst_len;
    return memset(dst, c, count);
}

size_t bionic___strlen_chk(const char *s, size_t buf_size)
{
    (void)buf_size;
    return strlen(s);
}

int bionic___open_2(const char *path, int flags)
{
    return bionic_open(path, flags);
}

ssize_t bionic___read_chk(int fd, void *buf, size_t count, size_t buf_size)
{
    (void)buf_size;
    return (ssize_t)bionic_read(fd, buf, (unsigned int)count);
}

ssize_t bionic___write_chk(int fd, const void *buf, size_t count,
                           size_t buf_size)
{
    (void)buf_size;
    return (ssize_t)bionic_write(fd, buf, (unsigned int)count);
}

int bionic___vsnprintf_chk(char *str, size_t maxlen, int flags, size_t slen,
                           const char *fmt, va_list ap)
{
    (void)flags;
    (void)slen;
    return bionic_vsnprintf(str, maxlen, fmt, ap);
}

/* Stack canary — a fixed non-zero value.  On real Android this is
 * randomized at process start; for the shim a constant suffices
 * because we're not defending against stack smashing on WP8.1. */
uintptr_t __stack_chk_guard = 0x00000AFF;

void bionic___stack_chk_fail(void)
{
    /* Almost always means a shim function wrote more into a guest buffer
       than bionic would have (struct layout mismatch).  Say who noticed. */
    extern void host_log(const char *msg);
    extern int elf_describe_addr(uintptr_t addr, char *buf, size_t bufsz);
    char lb[200], d[96];
    uintptr_t ra = (uintptr_t)_ReturnAddress();
    elf_describe_addr(ra, d, sizeof(d));
    snprintf(lb, sizeof(lb), "[shim] __stack_chk_fail: stack canary smashed, detected in %s (tid %u)",
             d, (unsigned)GetCurrentThreadId());
    host_log(lb);
    bionic_abort();
}

/* ======================================================================
 * 2. OPENSSL_memory_* and DISCORD_DAVE_BSSL_* allocator hooks
 *
 * BoringSSL (and Discord's Dave fork) let the embedder override the
 * allocator.  The .so imports these symbols; we just forward to CRT.
 * ====================================================================== */

void *OPENSSL_memory_alloc(size_t size)            { return malloc(size); }
void  OPENSSL_memory_free(void *ptr)               { free(ptr); }
void *OPENSSL_memory_realloc(void *ptr, size_t s)  { return realloc(ptr, s); }
size_t OPENSSL_memory_get_size(void *ptr)           { (void)ptr; return 0; }

void  *DISCORD_DAVE_BSSL_OPENSSL_memory_alloc(size_t size) { return malloc(size); }
void   DISCORD_DAVE_BSSL_OPENSSL_memory_free(void *ptr)    { free(ptr); }
size_t DISCORD_DAVE_BSSL_OPENSSL_memory_get_size(void *ptr){ (void)ptr; return 0; }

/* ======================================================================
 * 3. getrandom — entropy source for BoringSSL / TLS
 * ====================================================================== */

ssize_t bionic_getrandom(void *buf, size_t buflen, unsigned int flags)
{
    (void)flags;
#ifdef _WIN32
    ensure_bcrypt();
    if (s_BCryptGenRandom) {
        NTSTATUS status = s_BCryptGenRandom(NULL, (unsigned char *)buf,
                                            (unsigned long)buflen,
                                            BCRYPT_USE_SYSTEM_PREFERRED_RNG);
        return (status >= 0) ? (ssize_t)buflen : -1;
    }
    return -1;
#else
    /* Dev build: use /dev/urandom */
    int fd = open("/dev/urandom", O_RDONLY);
    ssize_t ret;
    if (fd < 0) return -1;
    ret = read(fd, buf, buflen);
    close(fd);
    return ret;
#endif
}

/* ======================================================================
 * 4. __assert2 — bionic assertion failure handler
 * ====================================================================== */

void bionic___assert2(const char *file, int line, const char *func,
                      const char *expr)
{
    fprintf(stderr, "%s:%d: %s: assertion \"%s\" failed\n",
            file, line, func, expr);
    bionic_abort();
}

/* ======================================================================
 * 5. memchr — forward to CRT
 * ====================================================================== */

void *bionic_memchr(const void *s, int c, size_t n)
{
    return (void *)memchr(s, c, n);
}

/* ======================================================================
 * 6. Additional math functions — CRT forwards + sincos wrappers
 * ====================================================================== */

double bionic_acos(double x)                    { return acos(x); }
double bionic_atan2(double y, double x)         { return atan2(y, x); }
float  bionic_atan2f(float y, float x)          { return atan2f(y, x); }
float  bionic_atanf(float x)                    { return atanf(x); }
double bionic_cos(double x)                     { return cos(x); }
float  bionic_cosf(float x)                     { return cosf(x); }
double bionic_exp2(double x)                    { return exp2(x); }
float  bionic_exp2f(float x)                    { return exp2f(x); }
double bionic_expm1(double x)                   { return expm1(x); }
double bionic_hypot(double x, double y)         { return hypot(x, y); }
float  bionic_hypotf(float x, float y)          { return hypotf(x, y); }
double bionic_log10(double x)                   { return log10(x); }
float  bionic_log10f(float x)                   { return log10f(x); }
float  bionic_log2f(float x)                    { return log2f(x); }
float  bionic_powf(float b, float e)            { return powf(b, e); }
double bionic_sin(double x)                     { return sin(x); }
float  bionic_sinf(float x)                     { return sinf(x); }
float  bionic_tanf(float x)                     { return tanf(x); }
float  bionic_tanhf(float x)                    { return tanhf(x); }

/* sincos / sincosf — not in MSVC CRT, so we compose from sin+cos */
void bionic_sincos(double x, double *sinp, double *cosp)
{
    *sinp = sin(x);
    *cosp = cos(x);
}

void bionic_sincosf(float x, float *sinp, float *cosp)
{
    *sinp = sinf(x);
    *cosp = cosf(x);
}

/* ======================================================================
 * 7. FILE* stdio — forward to CRT
 * ====================================================================== */

FILE *bionic_fopen(const char *path, const char *mode)
{
    return fopen(path, mode);
}

int bionic_fclose(FILE *fp)
{
    return fclose(fp);
}

size_t bionic_fread(void *ptr, size_t size, size_t nmemb, FILE *stream)
{
    return fread(ptr, size, nmemb, stream);
}

size_t bionic_fwrite(const void *ptr, size_t size, size_t nmemb, FILE *stream)
{
    return fwrite(ptr, size, nmemb, stream);
}

int bionic_fseek(FILE *stream, long offset, int whence)
{
    return fseek(stream, offset, whence);
}

int bionic_fseeko(FILE *stream, bionic_off_t offset, int whence)
{
    return fseek(stream, (long)offset, whence);
}

bionic_off_t bionic_ftello(FILE *stream)
{
    return (bionic_off_t)ftell(stream);
}

int bionic_fflush(FILE *stream)
{
    return fflush(stream);
}

int bionic_fputc(int c, FILE *stream)
{
    return fputc(c, stream);
}

int bionic_getc(FILE *stream)
{
    return getc(stream);
}

int bionic_ungetc(int c, FILE *stream)
{
    return ungetc(c, stream);
}

int bionic_fputwc(int wc, FILE *stream)
{
    return (int)fputwc((wchar_t)wc, stream);
}

/* flock — advisory locking; stub on Windows */
int bionic_flock(int fd, int operation)
{
    (void)fd;
    (void)operation;
    return 0;
}

/* ======================================================================
 * 8. Wide char + locale stubs
 * ====================================================================== */

size_t bionic_mbrlen(const char *s, size_t n, void *ps)
{
    return mbrlen(s, n, (mbstate_t *)ps);
}

size_t bionic_mbrtowc(void *pwc, const char *s, size_t n, void *ps)
{
    return mbrtowc((wchar_t *)pwc, s, n, (mbstate_t *)ps);
}

size_t bionic_mbsrtowcs(void *dst, const char **src, size_t len, void *ps)
{
    return mbsrtowcs((wchar_t *)dst, src, len, (mbstate_t *)ps);
}

int bionic_mbtowc(void *pwc, const char *s, size_t n)
{
    return mbtowc((wchar_t *)pwc, s, n);
}

size_t bionic_wcrtomb(char *s, int wc, void *ps)
{
    return wcrtomb(s, (wchar_t)wc, (mbstate_t *)ps);
}

size_t bionic_wcslen(const void *s)
{
    return wcslen((const wchar_t *)s);
}

void *bionic_wmemchr(const void *s, int c, size_t n)
{
    return (void *)wmemchr((const wchar_t *)s, (wchar_t)c, n);
}

/* locale stubs — WP8.1 has minimal locale support */
void *bionic_newlocale(int category_mask, const char *locale, void *base)
{
    (void)category_mask;
    (void)locale;
    (void)base;
    return NULL;
}

void bionic_freelocale(void *loc)
{
    (void)loc;
}

/* ======================================================================
 * 9. Misc high-value stubs
 * ====================================================================== */

/* sdallocx — jemalloc sized deallocation; just free */
void bionic_sdallocx(void *ptr, size_t size, int flags)
{
    (void)size;
    (void)flags;
    free(ptr);
}

/* getauxval — Linux aux vector; stub returns 0 */
unsigned long bionic_getauxval(unsigned long type)
{
    (void)type;
    return 0;
}

/* dl_iterate_phdr — enumerates loaded ELF objects; stub */
int bionic_dl_iterate_phdr(void *callback, void *data)
{
    (void)callback;
    (void)data;
    return 0;
}

/* android_set_abort_message — log the message before crash */
void bionic_android_set_abort_message(const char *msg)
{
    if (msg)
        fprintf(stderr, "abort: %s\n", msg);
}

/* clock_nanosleep — forward to bionic_nanosleep, ignore clock/flags */
int bionic_clock_nanosleep(bionic_clockid_t clk_id, int flags,
                           const struct bionic_timespec *req,
                           struct bionic_timespec *rem)
{
    (void)clk_id;
    (void)flags;
    return bionic_nanosleep(req, rem);
}

/* madvise — memory advice; no-op on Windows */
int bionic_madvise(void *addr, size_t length, int advice)
{
    (void)addr;
    (void)length;
    (void)advice;
    return 0;
}

/* sched_yield — yield the current thread's timeslice */
int bionic_sched_yield(void)
{
#ifdef _WIN32
    SwitchToThread();
#endif
    return 0;
}

/* __cxa_thread_atexit_impl — thread-local destructor registration; stub */
int bionic___cxa_thread_atexit_impl(void (*dtor)(void *), void *obj, void *dso)
{
    (void)dtor;
    (void)obj;
    (void)dso;
    return 0;
}

/* syslog stubs — no syslog on WP8.1 */
void bionic_openlog(const char *ident, int option, int facility)
{
    (void)ident;
    (void)option;
    (void)facility;
}

void bionic_closelog(void)
{
}

void bionic_syslog(int priority, const char *fmt, ...)
{
    (void)priority;
    (void)fmt;
}

/* vasprintf — allocating sprintf */
int bionic_vasprintf(char **strp, const char *fmt, va_list ap)
{
    int len;
    char *buf;
    va_list ap2;

    va_copy(ap2, ap);
    len = vsnprintf(NULL, 0, fmt, ap2);
    va_end(ap2);

    if (len < 0) return -1;

    buf = (char *)malloc((size_t)len + 1);
    if (!buf) return -1;

    vsnprintf(buf, (size_t)len + 1, fmt, ap);
    *strp = buf;
    return len;
}

/* perror — print error message using bionic errno */
void bionic_perror(const char *s)
{
    int err = *bionic___errno();
    if (s && *s)
        fprintf(stderr, "%s: %s\n", s, strerror(err));
    else
        fprintf(stderr, "%s\n", strerror(err));
}

/* strerror_r — thread-safe strerror */
int bionic_strerror_r(int errnum, char *buf, size_t buflen)
{
    snprintf(buf, buflen, "%s", strerror(errnum));
    return 0;
}

/* vfprintf / vsscanf — CRT forwards */
int bionic_vfprintf(FILE *stream, const char *fmt, va_list ap)
{
    return vfprintf(stream, fmt, ap);
}

int bionic_vsscanf(const char *str, const char *fmt, va_list ap)
{
    return vsscanf(str, fmt, ap);
}

/* strtof — CRT forward */
float bionic_strtof(const char *nptr, char **endptr)
{
    return strtof(nptr, endptr);
}

/* getpriority / setpriority — stubs */
int bionic_getpriority(int which, int who)
{
    (void)which;
    (void)who;
    return 0;
}

int bionic_setpriority(int which, int who, int prio)
{
    (void)which;
    (void)who;
    (void)prio;
    return 0;
}

/* getrusage — stub returning zeroed struct */
int bionic_getrusage(int who, void *usage)
{
    (void)who;
    /* struct rusage on 32-bit ARM is 2 timevals + 14 longs = 72 bytes.
       Clearing more overruns the caller's stack buffer (this used to wipe
       the guest's saved registers and make it return to address 0). */
    if (usage) memset(usage, 0, 72);
    return 0;
}

/* fstatat — forward to bionic_stat, ignore dirfd/flags */
int bionic_fstatat(int dirfd, const char *pathname,
                   struct bionic_stat *buf, int flags)
{
    (void)dirfd;
    (void)flags;
    return bionic_stat(pathname, buf);
}


