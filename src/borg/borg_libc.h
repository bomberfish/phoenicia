/*
 * borg_libc.h — Core libc shim: errno, properties, string, math, misc.
 */
#ifndef BORG_LIBC_H
#define BORG_LIBC_H

#include "borg_types.h"

#ifdef __cplusplus
extern "C" {
#endif

/* errno — Bionic exposes __errno() returning int* */
int *borg___errno(void);

/* Android system properties */
int __system_property_get(const char *name, char *value);
void borg_set_sdk_level(int level);     /* what ro.build.version.sdk says */

/* Process / thread identity */
borg_pid_t borg_getpid(void);
borg_pid_t borg_gettid(void);
int borg_tgkill(int tgid, int tid, int sig);

/* stat family */
int borg_stat(const char *path, struct borg_stat *buf);
int borg_lstat(const char *path, struct borg_stat *buf);
int borg_fstat(int fd, struct borg_stat *buf);

/* string.h extras Bionic exports */
size_t borg_strlcpy(char *dst, const char *src, size_t size);
size_t borg_strlcat(char *dst, const char *src, size_t size);

/* abort / exit */
void borg_abort(void);
void borg__exit(int status);

/* environment */
char *borg_getenv(const char *name);
int   borg_setenv(const char *name, const char *value, int overwrite);

/* random */
long borg_random(void);
int  borg_rand(void);
void borg_srand(unsigned int seed);

/* memory */
void *borg_malloc(size_t size);
void *borg_calloc(size_t n, size_t size);
void *borg_realloc(void *ptr, size_t size);
void  borg_free(void *ptr);
void *borg_memalign(size_t alignment, size_t size);
int   borg_posix_memalign(void **memptr, size_t alignment, size_t size);

/* string / mem ops (most map 1:1 but we export them for symbol resolution) */
void *borg_memcpy(void *dst, const void *src, size_t n);
void *borg_memmove(void *dst, const void *src, size_t n);
void *borg_memset(void *s, int c, size_t n);
int   borg_memcmp(const void *s1, const void *s2, size_t n);
size_t borg_strlen(const char *s);
char  *borg_strcpy(char *dst, const char *src);
char  *borg_strncpy(char *dst, const char *src, size_t n);
char  *borg_strcat(char *dst, const char *src);
int    borg_strcmp(const char *s1, const char *s2);
int    borg_strncmp(const char *s1, const char *s2, size_t n);
char  *borg_strchr(const char *s, int c);
char  *borg_strrchr(const char *s, int c);
char  *borg_strstr(const char *haystack, const char *needle);
char  *borg_strdup(const char *s);
char  *borg_strndup(const char *s, size_t n);
char  *borg_strerror(int errnum);
int    borg_strcasecmp(const char *s1, const char *s2);
int    borg_strncasecmp(const char *s1, const char *s2, size_t n);

/* stdio (minimal — the .so mostly uses its own I/O) */
int borg_printf(const char *fmt, ...);
int borg_fprintf(void *stream, const char *fmt, ...);
int borg_snprintf(char *str, size_t size, const char *fmt, ...);
int borg_vsnprintf(char *str, size_t size, const char *fmt, va_list ap);
int borg_sscanf(const char *str, const char *fmt, ...);

/* math — re-export CRT versions */
double borg_log(double x);
double borg_log2(double x);
double borg_exp(double x);
double borg_pow(double base, double exp);
double borg_sqrt(double x);
double borg_ceil(double x);
double borg_floor(double x);
double borg_round(double x);
double borg_fabs(double x);
float  borg_logf(float x);
float  borg_expf(float x);
float  borg_sqrtf(float x);
float  borg_ceilf(float x);
float  borg_floorf(float x);
float  borg_roundf(float x);
float  borg_fabsf(float x);

/* setjmp/longjmp — Bionic arm32 jmp_buf is 64 ints */
typedef int32_t borg_jmp_buf[64];
int  borg_setjmp(borg_jmp_buf env);
int  borg__setjmp(borg_jmp_buf env);
int  borg_sigsetjmp(borg_jmp_buf env, int savesigs);
void borg_longjmp(borg_jmp_buf env, int val);

/* locale stubs */
void *borg_setlocale(int category, const char *locale);
void *borg_uselocale(void *newloc);

/* qsort / bsearch */
void  borg_qsort(void *base, size_t nmemb, size_t size,
                   int (*compar)(const void*, const void*));
void *borg_bsearch(const void *key, const void *base, size_t nmemb,
                    size_t size, int (*compar)(const void*, const void*));

/* atoi family */
int    borg_atoi(const char *nptr);
long   borg_atol(const char *nptr);
long   borg_strtol(const char *nptr, char **endptr, int base);
unsigned long borg_strtoul(const char *nptr, char **endptr, int base);
int64_t  borg_strtoll(const char *nptr, char **endptr, int base);
uint64_t borg_strtoull(const char *nptr, char **endptr, int base);
double   borg_strtod(const char *nptr, char **endptr);

/* errno translation: Windows error → Linux errno */
int win32_to_bionic_errno(unsigned long win_err);

/* Initialize the libc shim layer */
void borg_libc_init(void);

#ifdef __cplusplus
}
#endif

#endif /* BORG_LIBC_H */
