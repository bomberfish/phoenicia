/*
 * bionic_libc_ext.h — Extended bionic shim declarations.
 * Fortify wrappers, OpenSSL allocators, stdio, math, wchar, misc stubs.
 */
#ifndef BIONIC_LIBC_EXT_H
#define BIONIC_LIBC_EXT_H

#include "bionic_types.h"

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

void   *bionic___memcpy_chk(void *dst, const void *src, size_t count, size_t dst_len);
void   *bionic___memset_chk(void *dst, int c, size_t count, size_t dst_len);
size_t  bionic___strlen_chk(const char *s, size_t buf_size);
int     bionic___open_2(const char *path, int flags);
ssize_t bionic___read_chk(int fd, void *buf, size_t count, size_t buf_size);
ssize_t bionic___write_chk(int fd, const void *buf, size_t count, size_t buf_size);
int     bionic___vsnprintf_chk(char *str, size_t maxlen, int flags, size_t slen,
                               const char *fmt, va_list ap);
void    bionic___stack_chk_fail(void);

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

ssize_t bionic_getrandom(void *buf, size_t buflen, unsigned int flags);

/* ======================================================================
 * 4. __assert2
 * ====================================================================== */

void bionic___assert2(const char *file, int line, const char *func, const char *expr);

/* ======================================================================
 * 5. memchr
 * ====================================================================== */

void *bionic_memchr(const void *s, int c, size_t n);

/* ======================================================================
 * 6. Additional math functions
 * ====================================================================== */

double bionic_acos(double x);
double bionic_atan2(double y, double x);
float  bionic_atan2f(float y, float x);
float  bionic_atanf(float x);
double bionic_cos(double x);
float  bionic_cosf(float x);
double bionic_exp2(double x);
float  bionic_exp2f(float x);
double bionic_expm1(double x);
double bionic_hypot(double x, double y);
float  bionic_hypotf(float x, float y);
double bionic_log10(double x);
float  bionic_log10f(float x);
float  bionic_log2f(float x);
float  bionic_powf(float base, float exponent);
double bionic_sin(double x);
float  bionic_sinf(float x);
float  bionic_tanf(float x);
float  bionic_tanhf(float x);
void   bionic_sincos(double x, double *sinp, double *cosp);
void   bionic_sincosf(float x, float *sinp, float *cosp);

/* ======================================================================
 * 7. FILE* stdio
 * ====================================================================== */

FILE  *bionic_fopen(const char *path, const char *mode);
int    bionic_fclose(FILE *fp);
size_t bionic_fread(void *ptr, size_t size, size_t nmemb, FILE *stream);
size_t bionic_fwrite(const void *ptr, size_t size, size_t nmemb, FILE *stream);
int    bionic_fseek(FILE *stream, long offset, int whence);
int    bionic_fseeko(FILE *stream, bionic_off_t offset, int whence);
bionic_off_t bionic_ftello(FILE *stream);
int    bionic_fflush(FILE *stream);
int    bionic_fputc(int c, FILE *stream);
int    bionic_getc(FILE *stream);
int    bionic_ungetc(int c, FILE *stream);
int    bionic_fputwc(int wc, FILE *stream);
int    bionic_flock(int fd, int operation);

/* ======================================================================
 * 8. Wide char + locale stubs
 * ====================================================================== */

size_t bionic_mbrlen(const char *s, size_t n, void *ps);
size_t bionic_mbrtowc(void *pwc, const char *s, size_t n, void *ps);
size_t bionic_mbsrtowcs(void *dst, const char **src, size_t len, void *ps);
int    bionic_mbtowc(void *pwc, const char *s, size_t n);
size_t bionic_wcrtomb(char *s, int wc, void *ps);
size_t bionic_wcslen(const void *s);
void  *bionic_wmemchr(const void *s, int c, size_t n);
void  *bionic_newlocale(int category_mask, const char *locale, void *base);
void   bionic_freelocale(void *loc);

/* ======================================================================
 * 9. Misc high-value stubs
 * ====================================================================== */

void   bionic_sdallocx(void *ptr, size_t size, int flags);
unsigned long bionic_getauxval(unsigned long type);
int    bionic_dl_iterate_phdr(void *callback, void *data);
void   bionic_android_set_abort_message(const char *msg);
int    bionic_clock_nanosleep(bionic_clockid_t clk_id, int flags,
                              const struct bionic_timespec *req,
                              struct bionic_timespec *rem);
int    bionic_madvise(void *addr, size_t length, int advice);
int    bionic_sched_yield(void);
int    bionic___cxa_thread_atexit_impl(void (*dtor)(void*), void *obj, void *dso);
void   bionic_openlog(const char *ident, int option, int facility);
void   bionic_closelog(void);
void   bionic_syslog(int priority, const char *fmt, ...);
int    bionic_vasprintf(char **strp, const char *fmt, va_list ap);
void   bionic_perror(const char *s);
int    bionic_strerror_r(int errnum, char *buf, size_t buflen);
int    bionic_vfprintf(FILE *stream, const char *fmt, va_list ap);
int    bionic_vsscanf(const char *str, const char *fmt, va_list ap);
float  bionic_strtof(const char *nptr, char **endptr);
int    bionic_getpriority(int which, int who);
int    bionic_setpriority(int which, int who, int prio);
int    bionic_getrusage(int who, void *usage);
int    bionic_fstatat(int dirfd, const char *pathname,
                      struct bionic_stat *buf, int flags);
size_t bionic_strftime_l(char *s, size_t max, const char *format,
                         const void *tm, void *locale);

#ifdef __cplusplus
}
#endif

#endif /* BIONIC_LIBC_EXT_H */
