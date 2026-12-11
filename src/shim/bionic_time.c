#include "msvc_compat.h"
/*
 * bionic_time.c — Bionic clock/time -> Windows shim.
 * Maps clock_gettime, nanosleep, etc. to Win32 APIs.
 */

#include "bionic_time.h"
#include <string.h>
#include <stdio.h>

#ifdef _WIN32
#include <windows.h>
#include <time.h>
#else
#include <time.h>
#include <sys/time.h>
#include <unistd.h>
#endif

/* Windows epoch offset: 116444736000000000 (100-ns intervals from
   1601-01-01 to 1970-01-01) */
#define EPOCH_DIFF 116444736000000000ULL

#ifdef _WIN32
static LARGE_INTEGER s_perf_freq;
static int s_perf_init = 0;

static void ensure_perf_freq(void)
{
    if (!s_perf_init) {
        QueryPerformanceFrequency(&s_perf_freq);
        s_perf_init = 1;
    }
}
#endif

int bionic_clock_gettime(bionic_clockid_t clk_id, struct bionic_timespec *tp)
{
    if (!tp) { errno = 22; return -1; }

#ifdef _WIN32
    if (clk_id == 1 || clk_id == 4) {
        /* CLOCK_MONOTONIC (1) / CLOCK_MONOTONIC_RAW (4) */
        LARGE_INTEGER count;
        ensure_perf_freq();
        QueryPerformanceCounter(&count);
        tp->tv_sec = (long)(count.QuadPart / s_perf_freq.QuadPart);
        tp->tv_nsec = (long)(((count.QuadPart % s_perf_freq.QuadPart) *
                              1000000000LL) / s_perf_freq.QuadPart);
    } else {
        /* CLOCK_REALTIME (0) and others */
        FILETIME ft;
        ULARGE_INTEGER uli;
        GetSystemTimeAsFileTime(&ft);
        uli.LowPart = ft.dwLowDateTime;
        uli.HighPart = ft.dwHighDateTime;
        uli.QuadPart -= EPOCH_DIFF;
        tp->tv_sec = (long)(uli.QuadPart / 10000000ULL);
        tp->tv_nsec = (long)((uli.QuadPart % 10000000ULL) * 100);
    }
#else
    return clock_gettime(clk_id, (struct timespec *)tp);
#endif
    return 0;
}

int bionic_clock_getres(bionic_clockid_t clk_id, struct bionic_timespec *res)
{
    if (!res) { errno = 22; return -1; }

#ifdef _WIN32
    if (clk_id == 1 || clk_id == 4) {
        ensure_perf_freq();
        res->tv_sec = 0;
        res->tv_nsec = (long)(1000000000LL / s_perf_freq.QuadPart);
        if (res->tv_nsec == 0) res->tv_nsec = 1;
    } else {
        res->tv_sec = 0;
        res->tv_nsec = 100; /* 100ns resolution for FILETIME */
    }
#else
    return clock_getres(clk_id, (struct timespec *)res);
#endif
    return 0;
}

int bionic_gettimeofday(struct bionic_timeval *tv, void *tz)
{
    if (!tv) { errno = 22; return -1; }

#ifdef _WIN32
    FILETIME ft;
    ULARGE_INTEGER uli;
    GetSystemTimeAsFileTime(&ft);
    uli.LowPart = ft.dwLowDateTime;
    uli.HighPart = ft.dwHighDateTime;
    uli.QuadPart -= EPOCH_DIFF;
    tv->tv_sec = (long)(uli.QuadPart / 10000000ULL);
    tv->tv_usec = (long)((uli.QuadPart % 10000000ULL) / 10);
#else
    return gettimeofday((struct timeval *)tv, tz);
#endif
    return 0;
}

bionic_time_t bionic_time(bionic_time_t *tloc)
{
    struct bionic_timespec ts;
    bionic_clock_gettime(0, &ts);
    if (tloc) *tloc = ts.tv_sec;
    return ts.tv_sec;
}

int bionic_nanosleep(const struct bionic_timespec *req,
                     struct bionic_timespec *rem)
{
    if (!req) { errno = 22; return -1; }

#ifdef _WIN32
    DWORD ms = (DWORD)(req->tv_sec * 1000 + req->tv_nsec / 1000000);
    if (ms == 0 && req->tv_nsec > 0) ms = 1;
    Sleep(ms);
    if (rem) { rem->tv_sec = 0; rem->tv_nsec = 0; }
#else
    return nanosleep((const struct timespec *)req, (struct timespec *)rem);
#endif
    return 0;
}

int bionic_usleep(unsigned int usec)
{
    struct bionic_timespec ts;
    ts.tv_sec = usec / 1000000;
    ts.tv_nsec = (usec % 1000000) * 1000;
    return bionic_nanosleep(&ts, NULL);
}

unsigned int bionic_sleep(unsigned int seconds)
{
#ifdef _WIN32
    Sleep(seconds * 1000);
#else
    sleep(seconds);
#endif
    return 0;
}

static struct bionic_tm s_tm_buf;

struct bionic_tm *bionic_gmtime(const bionic_time_t *timep)
{
    return bionic_gmtime_r(timep, &s_tm_buf);
}

struct bionic_tm *bionic_gmtime_r(const bionic_time_t *timep,
                                  struct bionic_tm *result)
{
#ifdef _WIN32
    time_t t = (time_t)*timep;
    struct tm tmp;
    if (gmtime_s(&tmp, &t) != 0) return NULL;
    result->tm_sec = tmp.tm_sec;
    result->tm_min = tmp.tm_min;
    result->tm_hour = tmp.tm_hour;
    result->tm_mday = tmp.tm_mday;
    result->tm_mon = tmp.tm_mon;
    result->tm_year = tmp.tm_year;
    result->tm_wday = tmp.tm_wday;
    result->tm_yday = tmp.tm_yday;
    result->tm_isdst = tmp.tm_isdst;
    result->tm_gmtoff = 0;
    result->tm_zone = "UTC";
#else
    time_t t = (time_t)*timep;
    struct tm *tmp = gmtime_r(&t, (struct tm *)result);
    if (!tmp) return NULL;
#endif
    return result;
}

struct bionic_tm *bionic_localtime(const bionic_time_t *timep)
{
    static struct bionic_tm s_local_buf;
    return bionic_localtime_r(timep, &s_local_buf);
}

struct bionic_tm *bionic_localtime_r(const bionic_time_t *timep,
                                     struct bionic_tm *result)
{
#ifdef _WIN32
    time_t t = (time_t)*timep;
    struct tm tmp;
    if (localtime_s(&tmp, &t) != 0) return NULL;
    result->tm_sec = tmp.tm_sec;
    result->tm_min = tmp.tm_min;
    result->tm_hour = tmp.tm_hour;
    result->tm_mday = tmp.tm_mday;
    result->tm_mon = tmp.tm_mon;
    result->tm_year = tmp.tm_year;
    result->tm_wday = tmp.tm_wday;
    result->tm_yday = tmp.tm_yday;
    result->tm_isdst = tmp.tm_isdst;
    result->tm_gmtoff = 0;
    result->tm_zone = "local";
#else
    time_t t = (time_t)*timep;
    struct tm *tmp = localtime_r(&t, (struct tm *)result);
    if (!tmp) return NULL;
#endif
    return result;
}

bionic_time_t bionic_mktime(struct bionic_tm *tm)
{
#ifdef _WIN32
    struct tm tmp;
    memset(&tmp, 0, sizeof(tmp));
    tmp.tm_sec = tm->tm_sec;
    tmp.tm_min = tm->tm_min;
    tmp.tm_hour = tm->tm_hour;
    tmp.tm_mday = tm->tm_mday;
    tmp.tm_mon = tm->tm_mon;
    tmp.tm_year = tm->tm_year;
    tmp.tm_isdst = tm->tm_isdst;
    return (bionic_time_t)mktime(&tmp);
#else
    return (bionic_time_t)mktime((struct tm *)tm);
#endif
}

size_t bionic_strftime(char *s, size_t max, const char *format,
                       const struct bionic_tm *tm)
{
    struct tm tmp;
    memset(&tmp, 0, sizeof(tmp));
    tmp.tm_sec = tm->tm_sec;
    tmp.tm_min = tm->tm_min;
    tmp.tm_hour = tm->tm_hour;
    tmp.tm_mday = tm->tm_mday;
    tmp.tm_mon = tm->tm_mon;
    tmp.tm_year = tm->tm_year;
    tmp.tm_wday = tm->tm_wday;
    tmp.tm_yday = tm->tm_yday;
    tmp.tm_isdst = tm->tm_isdst;
    return strftime(s, max, format, &tmp);
}

size_t bionic_strftime_l(char *s, size_t max, const char *format,
                         const struct bionic_tm *tm, void *locale)
{
    (void)locale;
    return bionic_strftime(s, max, format, tm);
}

void bionic_time_init(void)
{
#ifdef _WIN32
    ensure_perf_freq();
#endif
}
