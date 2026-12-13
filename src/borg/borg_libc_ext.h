/*
 * borg_libc_ext.h — Extended borg shim declarations.
 * Fortify wrappers, OpenSSL allocators, stdio, math, wchar, misc stubs.
 */
#ifndef BORG_LIBC_EXT_H
#define BORG_LIBC_EXT_H

#include "borg_types.h"

#include <stdarg.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

#ifndef _WIN32
#include <sys/types.h>  /* ssize_t on POSIX */
#endif

#ifdef __cplusplus
extern "C" {
#endif

/* ======================================================================
 * 1. __*_chk fortified libc wrappers
 * ====================================================================== */

void   *borg___memcpy_chk(void *dst, const void *src, size_t count, size_t dst_len);
void   *borg___memset_chk(void *dst, int c, size_t count, size_t dst_len);
size_t  borg___strlen_chk(const char *s, size_t buf_size);
int     borg___open_2(const char *path, int flags);
ssize_t borg___read_chk(int fd, void *buf, size_t count, size_t buf_size);
ssize_t borg___write_chk(int fd, const void *buf, size_t count, size_t buf_size);
int     borg___vsnprintf_chk(char *str, size_t maxlen, int flags, size_t slen,
                               const char *fmt, va_list ap);
void    borg___stack_chk_fail(void);

extern uintptr_t __stack_chk_guard;

/* ======================================================================
 * 2. OPENSSL_memory / DISCORD_DAVE_BSSL allocator hooks
 * ====================================================================== */

void  *OPENSSL_memory_alloc(size_t size);
void   OPENSSL_memory_free(void *ptr);
void  *OPENSSL_memory_realloc(void *ptr, size_t size);
size_t OPENSSL_memory_get_size(void *ptr);
void  *DISCORD_DAVE_BSSL_OPENSSL_memory_alloc(size_t size);
void   DISCORD_DAVE_BSSL_OPENSSL_memory_free(void *ptr);
size_t DISCORD_DAVE_BSSL_OPENSSL_memory_get_size(void *ptr);

/* ======================================================================
 * 3. getrandom
 * ====================================================================== */

ssize_t borg_getrandom(void *buf, size_t buflen, unsigned int flags);

/* ======================================================================
 * 4. __assert2
 * ====================================================================== */

void borg___assert2(const char *file, int line, const char *func, const char *expr);

/* ======================================================================
 * 5. memchr
 * ====================================================================== */

void *borg_memchr(const void *s, int c, size_t n);

/* ======================================================================
 * 6. Additional math functions
 * ====================================================================== */

double borg_acos(double x);
double borg_atan2(double y, double x);
float  borg_atan2f(float y, float x);
float  borg_atanf(float x);
double borg_cos(double x);
float  borg_cosf(float x);
double borg_exp2(double x);
float  borg_exp2f(float x);
double borg_expm1(double x);
double borg_hypot(double x, double y);
float  borg_hypotf(float x, float y);
double borg_log10(double x);
float  borg_log10f(float x);
float  borg_log2f(float x);
float  borg_powf(float base, float exponent);
double borg_sin(double x);
float  borg_sinf(float x);
float  borg_tanf(float x);
float  borg_tanhf(float x);
void   borg_sincos(double x, double *sinp, double *cosp);
void   borg_sincosf(float x, float *sinp, float *cosp);

/* ======================================================================
 * 7. FILE* stdio
 * ====================================================================== */

FILE  *borg_fopen(const char *path, const char *mode);
int    borg_fclose(FILE *fp);
size_t borg_fread(void *ptr, size_t size, size_t nmemb, FILE *stream);
size_t borg_fwrite(const void *ptr, size_t size, size_t nmemb, FILE *stream);
int    borg_fseek(FILE *stream, long offset, int whence);
int    borg_fseeko(FILE *stream, borg_off_t offset, int whence);
borg_off_t borg_ftello(FILE *stream);
int    borg_fflush(FILE *stream);
int    borg_fputc(int c, FILE *stream);
int    borg_getc(FILE *stream);
int    borg_ungetc(int c, FILE *stream);
int    borg_fputwc(int wc, FILE *stream);
int    borg_flock(int fd, int operation);

/* ======================================================================
 * 8. Wide char + locale stubs
 * ====================================================================== */

size_t borg_mbrlen(const char *s, size_t n, void *ps);
size_t borg_mbrtowc(void *pwc, const char *s, size_t n, void *ps);
size_t borg_mbsrtowcs(void *dst, const char **src, size_t len, void *ps);
int    borg_mbtowc(void *pwc, const char *s, size_t n);
size_t borg_wcrtomb(char *s, int wc, void *ps);
size_t borg_wcslen(const void *s);
void  *borg_wmemchr(const void *s, int c, size_t n);
void  *borg_newlocale(int category_mask, const char *locale, void *base);
void   borg_freelocale(void *loc);

/* ======================================================================
 * 9. Misc high-value stubs
 * ====================================================================== */

void   borg_sdallocx(void *ptr, size_t size, int flags);
unsigned long borg_getauxval(unsigned long type);
int    borg_dl_iterate_phdr(void *callback, void *data);
void   borg_android_set_abort_message(const char *msg);
int    borg_clock_nanosleep(borg_clockid_t clk_id, int flags,
                              const struct borg_timespec *req,
                              struct borg_timespec *rem);
int    borg_madvise(void *addr, size_t length, int advice);
int    borg_sched_yield(void);
int    borg___cxa_thread_atexit_impl(void (*dtor)(void*), void *obj, void *dso);
void   borg_openlog(const char *ident, int option, int facility);
void   borg_closelog(void);
void   borg_syslog(int priority, const char *fmt, ...);
int    borg_vasprintf(char **strp, const char *fmt, va_list ap);
void   borg_perror(const char *s);
int    borg_strerror_r(int errnum, char *buf, size_t buflen);
int    borg_vfprintf(FILE *stream, const char *fmt, va_list ap);
int    borg_vsscanf(const char *str, const char *fmt, va_list ap);
float  borg_strtof(const char *nptr, char **endptr);
int    borg_getpriority(int which, int who);
int    borg_setpriority(int which, int who, int prio);
int    borg_getrusage(int who, void *usage);
int    borg_fstatat(int dirfd, const char *pathname,
                      struct borg_stat *buf, int flags);
size_t borg_strftime_l(char *s, size_t max, const char *format,
                         const void *tm, void *locale);

#ifdef __cplusplus
}
#endif

#endif /* BORG_LIBC_EXT_H */
