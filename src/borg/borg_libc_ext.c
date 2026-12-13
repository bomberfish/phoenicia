#include "msvc_compat.h"
/*
 * borg_libc_ext.c — Extended libc shim implementations.
 * Fortify wrappers, OpenSSL allocators, stdio, math, wchar, misc stubs.
 *
 * Target: ARM (armv7), MSVC (VS2013), Windows Phone 8.1
 * Also compilable on POSIX (macOS/Linux) for syntax checking.
 */

#include "borg_libc_ext.h"
#include "borg_libc.h"
#include "borg_io.h"
#include "borg_time.h"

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
/* ProcessPrng (bcryptprimitives.dll): the same system generator, under
   the name it has below bcrypt.dll.  Nonzero on success. */
typedef int (__stdcall *PFN_ProcessPrng)(unsigned char *, size_t);
/* In WindowsPhoneCore.lib, but outside the headers' app partition. */
WINBASEAPI HMODULE WINAPI GetModuleHandleW(LPCWSTR lpModuleName);
WINBASEAPI HMODULE WINAPI LoadLibraryExW(LPCWSTR lpLibFileName, HANDLE hFile,
                                         DWORD dwFlags);
static PFN_BCryptGenRandom s_BCryptGenRandom;
static PFN_ProcessPrng     s_ProcessPrng;
static int bcrypt_init_done;

/* The kernel's major version (6 on Windows Phone 8.1, 10 on Windows 10
   Mobile, which runs this same package), from the page of data that NT
   maps read-only at the same address into every process: NtMajorVersion
   is at 0x26C in it.  0 if it cannot be read. */
static unsigned nt_major_version(void)
{
    unsigned v = 0;
    __try {
        v = *(const volatile ULONG *)(ULONG_PTR)0x7FFE026C;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        v = 0;
    }
    return v;
}

static void ensure_bcrypt(void)
{
    extern void host_log(const char *msg);
    HMODULE h;
    const char *how = "none";
    char lb[160];
    if (bcrypt_init_done) return;
    bcrypt_init_done = 1;
    h = LoadPackagedLibrary(L"bcrypt.dll", 0);
    if (h) how = "bcrypt.dll (LoadPackagedLibrary)";
    if (!h) {
        h = GetModuleHandleW(L"bcrypt.dll");
        if (h) how = "bcrypt.dll (already loaded)";
    }
    if (h) s_BCryptGenRandom = (PFN_BCryptGenRandom)GetProcAddress(h, "BCryptGenRandom");
    if (!s_BCryptGenRandom) how = "none";

    /* Windows 10 Mobile only, and only when the above found nothing there
       (LoadPackagedLibrary is for DLLs of the package, and may not hand
       out a system one as the 8.1 phone does): load bcrypt.dll by name,
       then take the generator from the DLL underneath it.  On 8.1 nothing
       more is tried, so that getrandom() answers there as it always has. */
    if (!s_BCryptGenRandom && nt_major_version() >= 10) {
        h = LoadLibraryExW(L"bcrypt.dll", NULL, 0);
        if (h) s_BCryptGenRandom = (PFN_BCryptGenRandom)GetProcAddress(h, "BCryptGenRandom");
        if (s_BCryptGenRandom) {
            how = "bcrypt.dll (LoadLibraryExW)";
        } else {
            h = GetModuleHandleW(L"bcryptprimitives.dll");
            if (!h) h = LoadLibraryExW(L"bcryptprimitives.dll", NULL, 0);
            if (h) s_ProcessPrng = (PFN_ProcessPrng)GetProcAddress(h, "ProcessPrng");
            if (s_ProcessPrng) how = "ProcessPrng (bcryptprimitives.dll)";
        }
    }
    snprintf(lb, sizeof(lb), "[borg] getrandom source: %s%s (NT %u)", how,
             (s_BCryptGenRandom || s_ProcessPrng) ? "" : ": getrandom() will fail",
             nt_major_version());
    host_log(lb);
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

void *borg___memcpy_chk(void *dst, const void *src, size_t count,
                          size_t dst_len)
{
    (void)dst_len;
    return memcpy(dst, src, count);
}

void *borg___memset_chk(void *dst, int c, size_t count, size_t dst_len)
{
    (void)dst_len;
    return memset(dst, c, count);
}

size_t borg___strlen_chk(const char *s, size_t buf_size)
{
    (void)buf_size;
    return strlen(s);
}

int borg___open_2(const char *path, int flags)
{
    return borg_open(path, flags);
}

ssize_t borg___read_chk(int fd, void *buf, size_t count, size_t buf_size)
{
    (void)buf_size;
    return (ssize_t)borg_read(fd, buf, (unsigned int)count);
}

ssize_t borg___write_chk(int fd, const void *buf, size_t count,
                           size_t buf_size)
{
    (void)buf_size;
    return (ssize_t)borg_write(fd, buf, (unsigned int)count);
}

int borg___vsnprintf_chk(char *str, size_t maxlen, int flags, size_t slen,
                           const char *fmt, va_list ap)
{
    (void)flags;
    (void)slen;
    return borg_vsnprintf(str, maxlen, fmt, ap);
}

/* Stack canary — a fixed non-zero value.  On real Android this is
 * randomized at process start; for the shim a constant suffices
 * because we're not defending against stack smashing on WP8.1. */
uintptr_t __stack_chk_guard = 0x00000AFF;

void borg___stack_chk_fail(void)
{
    /* Almost always means a shim function wrote more into a guest buffer
       than borg would have (struct layout mismatch).  Say who noticed. */
    extern void host_log(const char *msg);
    extern int elf_describe_addr(uintptr_t addr, char *buf, size_t bufsz);
    char lb[200], d[96];
    uintptr_t ra = (uintptr_t)_ReturnAddress();
    elf_describe_addr(ra, d, sizeof(d));
    snprintf(lb, sizeof(lb), "[shim] __stack_chk_fail: stack canary smashed, detected in %s (tid %u)",
             d, (unsigned)GetCurrentThreadId());
    host_log(lb);
    borg_abort();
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

ssize_t borg_getrandom(void *buf, size_t buflen, unsigned int flags)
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
    /* the Windows 10 Mobile fallback of ensure_bcrypt() */
    if (s_ProcessPrng)
        return s_ProcessPrng((unsigned char *)buf, buflen) ? (ssize_t)buflen : -1;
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
 * 4. __assert2 — borg assertion failure handler
 * ====================================================================== */

void borg___assert2(const char *file, int line, const char *func,
                      const char *expr)
{
    fprintf(stderr, "%s:%d: %s: assertion \"%s\" failed\n",
            file, line, func, expr);
    borg_abort();
}

/* ======================================================================
 * 5. memchr — forward to CRT
 * ====================================================================== */

void *borg_memchr(const void *s, int c, size_t n)
{
    return (void *)memchr(s, c, n);
}

/* ======================================================================
 * 6. Additional math functions — CRT forwards + sincos wrappers
 * ====================================================================== */

double borg_acos(double x)                    { return acos(x); }
double borg_atan2(double y, double x)         { return atan2(y, x); }
float  borg_atan2f(float y, float x)          { return atan2f(y, x); }
float  borg_atanf(float x)                    { return atanf(x); }
double borg_cos(double x)                     { return cos(x); }
float  borg_cosf(float x)                     { return cosf(x); }
double borg_exp2(double x)                    { return exp2(x); }
float  borg_exp2f(float x)                    { return exp2f(x); }
double borg_expm1(double x)                   { return expm1(x); }
double borg_hypot(double x, double y)         { return hypot(x, y); }
float  borg_hypotf(float x, float y)          { return hypotf(x, y); }
double borg_log10(double x)                   { return log10(x); }
float  borg_log10f(float x)                   { return log10f(x); }
float  borg_log2f(float x)                    { return log2f(x); }
float  borg_powf(float b, float e)            { return powf(b, e); }
double borg_sin(double x)                     { return sin(x); }
float  borg_sinf(float x)                     { return sinf(x); }
float  borg_tanf(float x)                     { return tanf(x); }
float  borg_tanhf(float x)                    { return tanhf(x); }

/* sincos / sincosf — not in MSVC CRT, so we compose from sin+cos */
void borg_sincos(double x, double *sinp, double *cosp)
{
    *sinp = sin(x);
    *cosp = cos(x);
}

void borg_sincosf(float x, float *sinp, float *cosp)
{
    *sinp = sinf(x);
    *cosp = cosf(x);
}

/* ======================================================================
 * 7. FILE* stdio — forward to CRT
 * ====================================================================== */

FILE *borg_fopen(const char *path, const char *mode)
{
    return fopen(path, mode);
}

int borg_fclose(FILE *fp)
{
    return fclose(fp);
}

size_t borg_fread(void *ptr, size_t size, size_t nmemb, FILE *stream)
{
    return fread(ptr, size, nmemb, stream);
}

size_t borg_fwrite(const void *ptr, size_t size, size_t nmemb, FILE *stream)
{
    return fwrite(ptr, size, nmemb, stream);
}

int borg_fseek(FILE *stream, long offset, int whence)
{
    return fseek(stream, offset, whence);
}

int borg_fseeko(FILE *stream, borg_off_t offset, int whence)
{
    return fseek(stream, (long)offset, whence);
}

borg_off_t borg_ftello(FILE *stream)
{
    return (borg_off_t)ftell(stream);
}

int borg_fflush(FILE *stream)
{
    return fflush(stream);
}

int borg_fputc(int c, FILE *stream)
{
    return fputc(c, stream);
}

int borg_getc(FILE *stream)
{
    return getc(stream);
}

int borg_ungetc(int c, FILE *stream)
{
    return ungetc(c, stream);
}

int borg_fputwc(int wc, FILE *stream)
{
    return (int)fputwc((wchar_t)wc, stream);
}

/* flock — advisory locking; stub on Windows */
int borg_flock(int fd, int operation)
{
    (void)fd;
    (void)operation;
    return 0;
}

/* ======================================================================
 * 8. Wide char + locale stubs
 * ====================================================================== */

size_t borg_mbrlen(const char *s, size_t n, void *ps)
{
    return mbrlen(s, n, (mbstate_t *)ps);
}

size_t borg_mbrtowc(void *pwc, const char *s, size_t n, void *ps)
{
    return mbrtowc((wchar_t *)pwc, s, n, (mbstate_t *)ps);
}

size_t borg_mbsrtowcs(void *dst, const char **src, size_t len, void *ps)
{
    return mbsrtowcs((wchar_t *)dst, src, len, (mbstate_t *)ps);
}

int borg_mbtowc(void *pwc, const char *s, size_t n)
{
    return mbtowc((wchar_t *)pwc, s, n);
}

size_t borg_wcrtomb(char *s, int wc, void *ps)
{
    return wcrtomb(s, (wchar_t)wc, (mbstate_t *)ps);
}

size_t borg_wcslen(const void *s)
{
    return wcslen((const wchar_t *)s);
}

void *borg_wmemchr(const void *s, int c, size_t n)
{
    return (void *)wmemchr((const wchar_t *)s, (wchar_t)c, n);
}

/* locale stubs — WP8.1 has minimal locale support */
void *borg_newlocale(int category_mask, const char *locale, void *base)
{
    (void)category_mask;
    (void)locale;
    (void)base;
    return NULL;
}

void borg_freelocale(void *loc)
{
    (void)loc;
}

/* ======================================================================
 * 9. Misc high-value stubs
 * ====================================================================== */

/* sdallocx — jemalloc sized deallocation; just free */
void borg_sdallocx(void *ptr, size_t size, int flags)
{
    (void)size;
    (void)flags;
    free(ptr);
}

/* getauxval — Linux aux vector; stub returns 0 */
unsigned long borg_getauxval(unsigned long type)
{
    (void)type;
    return 0;
}

/* dl_iterate_phdr — enumerates loaded ELF objects; stub */
int borg_dl_iterate_phdr(void *callback, void *data)
{
    (void)callback;
    (void)data;
    return 0;
}

/* android_set_abort_message — log the message before crash */
void borg_android_set_abort_message(const char *msg)
{
    if (msg)
        fprintf(stderr, "abort: %s\n", msg);
}

/* clock_nanosleep — forward to borg_nanosleep, ignore clock/flags */
int borg_clock_nanosleep(borg_clockid_t clk_id, int flags,
                           const struct borg_timespec *req,
                           struct borg_timespec *rem)
{
    (void)clk_id;
    (void)flags;
    return borg_nanosleep(req, rem);
}

/* madvise — memory advice; no-op on Windows */
int borg_madvise(void *addr, size_t length, int advice)
{
    (void)addr;
    (void)length;
    (void)advice;
    return 0;
}

/* sched_yield — yield the current thread's timeslice */
int borg_sched_yield(void)
{
#ifdef _WIN32
    SwitchToThread();
#endif
    return 0;
}

/* __cxa_thread_atexit_impl — thread-local destructor registration; stub */
int borg___cxa_thread_atexit_impl(void (*dtor)(void *), void *obj, void *dso)
{
    (void)dtor;
    (void)obj;
    (void)dso;
    return 0;
}

/* syslog stubs — no syslog on WP8.1 */
void borg_openlog(const char *ident, int option, int facility)
{
    (void)ident;
    (void)option;
    (void)facility;
}

void borg_closelog(void)
{
}

void borg_syslog(int priority, const char *fmt, ...)
{
    (void)priority;
    (void)fmt;
}

/* vasprintf — allocating sprintf */
int borg_vasprintf(char **strp, const char *fmt, va_list ap)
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

/* perror — print error message using borg errno */
void borg_perror(const char *s)
{
    int err = *borg___errno();
    if (s && *s)
        fprintf(stderr, "%s: %s\n", s, strerror(err));
    else
        fprintf(stderr, "%s\n", strerror(err));
}

/* strerror_r — thread-safe strerror */
int borg_strerror_r(int errnum, char *buf, size_t buflen)
{
    snprintf(buf, buflen, "%s", strerror(errnum));
    return 0;
}

/* vfprintf / vsscanf — CRT forwards */
int borg_vfprintf(FILE *stream, const char *fmt, va_list ap)
{
    return vfprintf(stream, fmt, ap);
}

int borg_vsscanf(const char *str, const char *fmt, va_list ap)
{
    return vsscanf(str, fmt, ap);
}

/* strtof — CRT forward */
float borg_strtof(const char *nptr, char **endptr)
{
    return strtof(nptr, endptr);
}

/* getpriority / setpriority — stubs */
int borg_getpriority(int which, int who)
{
    (void)which;
    (void)who;
    return 0;
}

int borg_setpriority(int which, int who, int prio)
{
    (void)which;
    (void)who;
    (void)prio;
    return 0;
}

/* getrusage — stub returning zeroed struct */
int borg_getrusage(int who, void *usage)
{
    (void)who;
    /* struct rusage on 32-bit ARM is 2 timevals + 14 longs = 72 bytes.
       Clearing more overruns the caller's stack buffer (this used to wipe
       the guest's saved registers and make it return to address 0). */
    if (usage) memset(usage, 0, 72);
    return 0;
}

/* fstatat — forward to borg_stat, ignore dirfd/flags */
int borg_fstatat(int dirfd, const char *pathname,
                   struct borg_stat *buf, int flags)
{
    (void)dirfd;
    (void)flags;
    return borg_stat(pathname, buf);
}


