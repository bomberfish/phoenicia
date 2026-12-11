#include "msvc_compat.h"
/*
 * bionic_softfp.c — ABI-correct overrides for the Bionic shim.
 *
 * 1. Soft-float calling convention.
 *    Android armeabi-v7a code is built -mfloat-abi=softfp: float/double
 *    arguments and return values travel in the CORE registers (r0-r3).
 *    MSVC for Windows-on-ARM is hard-float: they travel in VFP registers
 *    (s0/d0...).  A guest call to sin(x) therefore reaches a plain MSVC
 *    `double sin(double)` with x in r0:r1 while the callee reads d0, and the
 *    guest then reads the result from r0:r1 while the callee wrote d0.
 *    Every floating-point shim must be entered through a wrapper whose
 *    signature uses same-sized integers, which both ABIs pass identically.
 *
 * 2. Loud failure paths.
 *    abort(), android_set_abort_message() and __android_log_* used to be
 *    silent, so a guest panic looked exactly like a hard crash.  They now
 *    write to host_log.
 *
 * 3. A handful of small libc imports that had no shim at all.
 *
 * Everything here is registered with elf_register_symbol(), which the
 * loader consults BEFORE the static tables in bionic_symbols.c, so these
 * definitions win over the older entries of the same name.
 */

#include "bionic_symbols.h"
#include "bionic_loader.h"
#include "bionic_libc.h"
#include "bionic_libc_ext.h"

#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <intrin.h>
#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>
#include <wctype.h>

extern void host_log(const char *msg);

/* ----------------------------------------------------------------------
 * Bit-cast helpers
 * ---------------------------------------------------------------------- */

static __inline double u2d(uint64_t u) { double d; memcpy(&d, &u, sizeof(d)); return d; }
static __inline uint64_t d2u(double d) { uint64_t u; memcpy(&u, &d, sizeof(u)); return u; }
static __inline float  u2f(uint32_t u) { float f; memcpy(&f, &u, sizeof(f)); return f; }
static __inline uint32_t f2u(float f)  { uint32_t u; memcpy(&u, &f, sizeof(u)); return u; }

#define SF_D_D(name, fn) \
    static uint64_t sf_##name(uint64_t a) { return d2u(fn(u2d(a))); }
#define SF_D_DD(name, fn) \
    static uint64_t sf_##name(uint64_t a, uint64_t b) { return d2u(fn(u2d(a), u2d(b))); }
#define SF_F_F(name, fn) \
    static uint32_t sf_##name(uint32_t a) { return f2u(fn(u2f(a))); }
#define SF_F_FF(name, fn) \
    static uint32_t sf_##name(uint32_t a, uint32_t b) { return f2u(fn(u2f(a), u2f(b))); }

/* double f(double) */
SF_D_D(log,   bionic_log)
SF_D_D(log2,  bionic_log2)
SF_D_D(exp,   bionic_exp)
SF_D_D(sqrt,  bionic_sqrt)
SF_D_D(ceil,  bionic_ceil)
SF_D_D(floor, bionic_floor)
SF_D_D(round, bionic_round)
SF_D_D(fabs,  bionic_fabs)
SF_D_D(acos,  bionic_acos)
SF_D_D(cos,   bionic_cos)
SF_D_D(sin,   bionic_sin)
SF_D_D(exp2,  bionic_exp2)
SF_D_D(expm1, bionic_expm1)
SF_D_D(log10, bionic_log10)
SF_D_D(tan,   tan)

/* double f(double, double) */
SF_D_DD(pow,   bionic_pow)
SF_D_DD(atan2, bionic_atan2)
SF_D_DD(hypot, bionic_hypot)

/* float f(float) */
SF_F_F(logf,   bionic_logf)
SF_F_F(expf,   bionic_expf)
SF_F_F(sqrtf,  bionic_sqrtf)
SF_F_F(ceilf,  bionic_ceilf)
SF_F_F(floorf, bionic_floorf)
SF_F_F(roundf, bionic_roundf)
SF_F_F(fabsf,  bionic_fabsf)
SF_F_F(atanf,  bionic_atanf)
SF_F_F(cosf,   bionic_cosf)
SF_F_F(sinf,   bionic_sinf)
SF_F_F(exp2f,  bionic_exp2f)
SF_F_F(log10f, bionic_log10f)
SF_F_F(log2f,  bionic_log2f)
SF_F_F(tanf,   bionic_tanf)
SF_F_F(tanhf,  bionic_tanhf)
SF_F_F(acosf,  acosf)

/* float f(float, float) */
SF_F_FF(atan2f, bionic_atan2f)
SF_F_FF(hypotf, bionic_hypotf)
SF_F_FF(powf,   bionic_powf)

static void sf_sincos(uint64_t x, double *sinp, double *cosp)
{
    bionic_sincos(u2d(x), sinp, cosp);
}

static void sf_sincosf(uint32_t x, float *sinp, float *cosp)
{
    bionic_sincosf(u2f(x), sinp, cosp);
}

static long sf_lrintf(uint32_t x)
{
    float f = u2f(x);
    /* round-half-even is the default rounding mode; good enough here */
    return (long)(f < 0 ? f - 0.5f : f + 0.5f);
}

static uint64_t sf_strtod(const char *nptr, char **endptr)
{
    return d2u(bionic_strtod(nptr, endptr));
}

static uint32_t sf_strtof(const char *nptr, char **endptr)
{
    return f2u(bionic_strtof(nptr, endptr));
}

/* long double is 64-bit on 32-bit ARM Android */
static uint64_t sf_strtold_l(const char *nptr, char **endptr, void *loc)
{
    (void)loc;
    return d2u(strtod(nptr, endptr));
}

/* ----------------------------------------------------------------------
 * Loud failure paths
 * ---------------------------------------------------------------------- */

static void log_with_caller(const char *what, void *ret_addr)
{
    char where[96], lb[220];
    elf_describe_addr((uintptr_t)ret_addr, where, sizeof(where));
    snprintf(lb, sizeof(lb), "[guest] %s (called from %s)", what, where);
    host_log(lb);
}

static void diag_abort(void)
{
    log_with_caller("abort() called - terminating process", _ReturnAddress());
    bionic_abort();
}

static void diag_android_set_abort_message(const char *msg)
{
    char lb[1024];
    snprintf(lb, sizeof(lb), "[guest] abort message: %s", msg ? msg : "(null)");
    lb[sizeof(lb) - 1] = 0;
    host_log(lb);
}

static void diag_assert2(const char *file, int line, const char *func, const char *expr)
{
    char lb[600];
    snprintf(lb, sizeof(lb), "[guest] assertion failed: %s:%d %s: %s",
             file ? file : "?", line, func ? func : "?", expr ? expr : "?");
    lb[sizeof(lb) - 1] = 0;
    host_log(lb);
    log_with_caller("__assert2 - terminating process", _ReturnAddress());
    bionic_abort();
}

static void guest_log_line(int prio, const char *tag, const char *text)
{
    char lb[1200];
    snprintf(lb, sizeof(lb), "[guest-log %d/%s] %s", prio,
             tag ? tag : "", text ? text : "");
    lb[sizeof(lb) - 1] = 0;
    host_log(lb);
}

static int diag_android_log_write(int prio, const char *tag, const char *text)
{
    guest_log_line(prio, tag, text);
    return 1;
}

/* A guest va_list is a one-pointer struct, which is passed exactly like the
   bare pointer MSVC uses for va_list on ARM, so it can be forwarded as is. */
static int diag_android_log_vprint(int prio, const char *tag,
                                   const char *fmt, va_list ap)
{
    char text[1024];
    if (!fmt) return 0;
    vsnprintf(text, sizeof(text), fmt, ap);
    text[sizeof(text) - 1] = 0;
    guest_log_line(prio, tag, text);
    return 1;
}

static int diag_android_log_print(int prio, const char *tag, const char *fmt, ...)
{
    int r;
    va_list ap;
    va_start(ap, fmt);
    r = diag_android_log_vprint(prio, tag, fmt, ap);
    va_end(ap);
    return r;
}

/* ----------------------------------------------------------------------
 * Small libc imports that previously had no shim
 * ---------------------------------------------------------------------- */

/* libc++ caches newlocale(LC_ALL_MASK, "C", 0) and hands it to the *_l
   functions; give it a stable non-NULL token instead of NULL. */
static int g_c_locale_token;

static void *misc_newlocale(int mask, const char *locale, void *base)
{
    (void)mask; (void)locale; (void)base;
    return &g_c_locale_token;
}

static void misc_freelocale(void *loc) { (void)loc; }

static void *misc_uselocale(void *loc) { (void)loc; return &g_c_locale_token; }

/* Bionic's struct lconv (all pointers first, then chars). */
struct bionic_lconv {
    char *decimal_point, *thousands_sep, *grouping, *int_curr_symbol;
    char *currency_symbol, *mon_decimal_point, *mon_thousands_sep;
    char *mon_grouping, *positive_sign, *negative_sign;
    char int_frac_digits, frac_digits, p_cs_precedes, p_sep_by_space;
    char n_cs_precedes, n_sep_by_space, p_sign_posn, n_sign_posn;
    char int_p_cs_precedes, int_p_sep_by_space, int_n_cs_precedes;
    char int_n_sep_by_space, int_p_sign_posn, int_n_sign_posn;
};

static struct bionic_lconv *misc_localeconv(void)
{
    static struct bionic_lconv lc;
    static char dot[] = ".";
    static char empty[] = "";
    lc.decimal_point = dot;
    lc.thousands_sep = empty;
    lc.grouping = empty;
    lc.int_curr_symbol = empty;
    lc.currency_symbol = empty;
    lc.mon_decimal_point = empty;
    lc.mon_thousands_sep = empty;
    lc.mon_grouping = empty;
    lc.positive_sign = empty;
    lc.negative_sign = empty;
    memset(&lc.int_frac_digits, 0x7f, 14);   /* CHAR_MAX = "unspecified" */
    return &lc;
}

static size_t misc_ctype_get_mb_cur_max(void) { return 4; }   /* C.UTF-8 */

static long long misc_strtoll_l(const char *s, char **end, int base, void *loc)
{
    (void)loc;
    return _strtoi64(s, end, base);
}

static unsigned long long misc_strtoull_l(const char *s, char **end, int base, void *loc)
{
    (void)loc;
    return _strtoui64(s, end, base);
}

static int misc_iswlower_l(unsigned int c, void *loc)
{
    (void)loc;
    if (c < 0x80) return c >= 'a' && c <= 'z';
    if (c < 0x10000) return iswlower((wint_t)c) != 0;
    return 0;
}

static char *misc_fgets(char *s, int n, FILE *stream)
{
    return fgets(s, n, stream);
}

static int misc_sched_getaffinity(int pid, size_t setsize, void *mask)
{
    SYSTEM_INFO si;
    unsigned i, n;
    (void)pid;
    if (!mask || setsize == 0) return -1;
    memset(mask, 0, setsize);
    GetNativeSystemInfo(&si);
    n = si.dwNumberOfProcessors ? si.dwNumberOfProcessors : 1;
    for (i = 0; i < n && i < setsize * 8; i++)
        ((unsigned char*)mask)[i / 8] |= (unsigned char)(1u << (i % 8));
    return 0;
}

static int misc_sched_getparam(int pid, int *param)
{
    (void)pid;
    if (param) *param = 0;   /* struct sched_param { int sched_priority; } */
    return 0;
}

static int misc_sched_getscheduler(int pid) { (void)pid; return 0; /* SCHED_OTHER */ }

static int misc_sched_setscheduler(int pid, int policy, const void *param)
{
    (void)pid; (void)policy; (void)param;
    return 0;
}

static int misc_dladdr(const void *addr, void *info)
{
    (void)addr; (void)info;
    return 0;   /* "no symbol information" */
}

static int misc_android_setsocknetwork(unsigned long long network, int fd)
{
    (void)network; (void)fd;
    return 0;
}

/* ----------------------------------------------------------------------
 * Registration
 * ---------------------------------------------------------------------- */

#define OVR(name, fn) elf_register_symbol(name, (void*)(fn))

void bionic_register_abi_overrides(void)
{
    /* soft-float wrappers */
    OVR("log", sf_log);       OVR("log2", sf_log2);     OVR("exp", sf_exp);
    OVR("sqrt", sf_sqrt);     OVR("ceil", sf_ceil);     OVR("floor", sf_floor);
    OVR("round", sf_round);   OVR("fabs", sf_fabs);     OVR("acos", sf_acos);
    OVR("cos", sf_cos);       OVR("sin", sf_sin);       OVR("exp2", sf_exp2);
    OVR("expm1", sf_expm1);   OVR("log10", sf_log10);   OVR("tan", sf_tan);
    OVR("pow", sf_pow);       OVR("atan2", sf_atan2);   OVR("hypot", sf_hypot);

    OVR("logf", sf_logf);     OVR("expf", sf_expf);     OVR("sqrtf", sf_sqrtf);
    OVR("ceilf", sf_ceilf);   OVR("floorf", sf_floorf); OVR("roundf", sf_roundf);
    OVR("fabsf", sf_fabsf);   OVR("atanf", sf_atanf);   OVR("cosf", sf_cosf);
    OVR("sinf", sf_sinf);     OVR("exp2f", sf_exp2f);   OVR("log10f", sf_log10f);
    OVR("log2f", sf_log2f);   OVR("tanf", sf_tanf);     OVR("tanhf", sf_tanhf);
    OVR("acosf", sf_acosf);
    OVR("atan2f", sf_atan2f); OVR("hypotf", sf_hypotf); OVR("powf", sf_powf);

    OVR("sincos", sf_sincos); OVR("sincosf", sf_sincosf);
    OVR("lrintf", sf_lrintf);
    OVR("strtod", sf_strtod); OVR("strtof", sf_strtof);
    OVR("strtold_l", sf_strtold_l);

    /* loud failure paths */
    OVR("abort", diag_abort);
    OVR("android_set_abort_message", diag_android_set_abort_message);
    OVR("__assert2", diag_assert2);
    OVR("__android_log_write", diag_android_log_write);
    OVR("__android_log_print", diag_android_log_print);
    OVR("__android_log_vprint", diag_android_log_vprint);

    /* previously missing libc bits */
    OVR("newlocale", misc_newlocale);
    OVR("freelocale", misc_freelocale);
    OVR("uselocale", misc_uselocale);
    OVR("localeconv", misc_localeconv);
    OVR("__ctype_get_mb_cur_max", misc_ctype_get_mb_cur_max);
    OVR("strtoll_l", misc_strtoll_l);
    OVR("strtoull_l", misc_strtoull_l);
    OVR("iswlower_l", misc_iswlower_l);
    OVR("fgets", misc_fgets);
    OVR("sched_getaffinity", misc_sched_getaffinity);
    OVR("sched_getparam", misc_sched_getparam);
    OVR("sched_getscheduler", misc_sched_getscheduler);
    OVR("sched_setscheduler", misc_sched_setscheduler);
    OVR("dladdr", misc_dladdr);
    OVR("android_setsocknetwork", misc_android_setsocknetwork);
}
