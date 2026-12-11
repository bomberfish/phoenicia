/*
 * bionic_libc.h — Core libc shim: errno, properties, string, math, misc.
 */
#ifndef BIONIC_LIBC_H
#define BIONIC_LIBC_H

#include "bionic_types.h"

#ifdef __cplusplus
extern "C" {
#endif

/* errno — Bionic exposes __errno() returning int* */
int *bionic___errno(void);

/* Android system properties */
int __system_property_get(const char *name, char *value);

/* Process / thread identity */
bionic_pid_t bionic_getpid(void);
bionic_pid_t bionic_gettid(void);
int bionic_tgkill(int tgid, int tid, int sig);

/* stat family */
int bionic_stat(const char *path, struct bionic_stat *buf);
int bionic_lstat(const char *path, struct bionic_stat *buf);
int bionic_fstat(int fd, struct bionic_stat *buf);

/* string.h extras Bionic exports */
size_t bionic_strlcpy(char *dst, const char *src, size_t size);
size_t bionic_strlcat(char *dst, const char *src, size_t size);

/* abort / exit */
void bionic_abort(void);
void bionic__exit(int status);

/* environment */
char *bionic_getenv(const char *name);
int   bionic_setenv(const char *name, const char *value, int overwrite);

/* random */
long bionic_random(void);
int  bionic_rand(void);
void bionic_srand(unsigned int seed);

/* memory */
void *bionic_malloc(size_t size);
void *bionic_calloc(size_t n, size_t size);
void *bionic_realloc(void *ptr, size_t size);
void  bionic_free(void *ptr);
void *bionic_memalign(size_t alignment, size_t size);
int   bionic_posix_memalign(void **memptr, size_t alignment, size_t size);

/* string / mem ops (most map 1:1 but we export them for symbol resolution) */
void *bionic_memcpy(void *dst, const void *src, size_t n);
void *bionic_memmove(void *dst, const void *src, size_t n);
void *bionic_memset(void *s, int c, size_t n);
int   bionic_memcmp(const void *s1, const void *s2, size_t n);
size_t bionic_strlen(const char *s);
char  *bionic_strcpy(char *dst, const char *src);
char  *bionic_strncpy(char *dst, const char *src, size_t n);
char  *bionic_strcat(char *dst, const char *src);
int    bionic_strcmp(const char *s1, const char *s2);
int    bionic_strncmp(const char *s1, const char *s2, size_t n);
char  *bionic_strchr(const char *s, int c);
char  *bionic_strrchr(const char *s, int c);
char  *bionic_strstr(const char *haystack, const char *needle);
char  *bionic_strdup(const char *s);
char  *bionic_strndup(const char *s, size_t n);
char  *bionic_strerror(int errnum);
int    bionic_strcasecmp(const char *s1, const char *s2);
int    bionic_strncasecmp(const char *s1, const char *s2, size_t n);

/* stdio (minimal — the .so mostly uses its own I/O) */
int bionic_printf(const char *fmt, ...);
int bionic_fprintf(void *stream, const char *fmt, ...);
int bionic_snprintf(char *str, size_t size, const char *fmt, ...);
int bionic_vsnprintf(char *str, size_t size, const char *fmt, va_list ap);
int bionic_sscanf(const char *str, const char *fmt, ...);

/* math — re-export CRT versions */
double bionic_log(double x);
double bionic_log2(double x);
double bionic_exp(double x);
double bionic_pow(double base, double exp);
double bionic_sqrt(double x);
double bionic_ceil(double x);
double bionic_floor(double x);
double bionic_round(double x);
double bionic_fabs(double x);
float  bionic_logf(float x);
float  bionic_expf(float x);
float  bionic_sqrtf(float x);
float  bionic_ceilf(float x);
float  bionic_floorf(float x);
float  bionic_roundf(float x);
float  bionic_fabsf(float x);

/* setjmp/longjmp — Bionic arm32 jmp_buf is 64 ints */
typedef int32_t bionic_jmp_buf[64];
int  bionic_setjmp(bionic_jmp_buf env);
int  bionic__setjmp(bionic_jmp_buf env);
int  bionic_sigsetjmp(bionic_jmp_buf env, int savesigs);
void bionic_longjmp(bionic_jmp_buf env, int val);

/* locale stubs */
void *bionic_setlocale(int category, const char *locale);
void *bionic_uselocale(void *newloc);

/* qsort / bsearch */
void  bionic_qsort(void *base, size_t nmemb, size_t size,
                   int (*compar)(const void*, const void*));
void *bionic_bsearch(const void *key, const void *base, size_t nmemb,
                    size_t size, int (*compar)(const void*, const void*));

/* atoi family */
int    bionic_atoi(const char *nptr);
long   bionic_atol(const char *nptr);
long   bionic_strtol(const char *nptr, char **endptr, int base);
unsigned long bionic_strtoul(const char *nptr, char **endptr, int base);
int64_t  bionic_strtoll(const char *nptr, char **endptr, int base);
uint64_t bionic_strtoull(const char *nptr, char **endptr, int base);
double   bionic_strtod(const char *nptr, char **endptr);

/* errno translation: Windows error → Linux errno */
int win32_to_bionic_errno(unsigned long win_err);

/* Initialize the libc shim layer */
void bionic_libc_init(void);

#ifdef __cplusplus
}
#endif

#endif /* BIONIC_LIBC_H */
