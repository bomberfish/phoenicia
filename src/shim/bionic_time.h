/*
 * bionic_time.h — Bionic clock/time → Windows shim.
 */
#ifndef BIONIC_TIME_H
#define BIONIC_TIME_H

#include "bionic_types.h"

#ifdef __cplusplus
extern "C" {
#endif

/* clock_gettime / clock_getres */
int bionic_clock_gettime(bionic_clockid_t clk_id, struct bionic_timespec *tp);
int bionic_clock_getres(bionic_clockid_t clk_id, struct bionic_timespec *res);

/* gettimeofday */
int bionic_gettimeofday(struct bionic_timeval *tv, void *tz);

/* time */
bionic_time_t bionic_time(bionic_time_t *tloc);

/* nanosleep */
int bionic_nanosleep(const struct bionic_timespec *req,
                     struct bionic_timespec *rem);

/* usleep */
int bionic_usleep(unsigned int usec);

/* sleep */
unsigned int bionic_sleep(unsigned int seconds);

/* gmtime / localtime / mktime / strftime */
struct bionic_tm {
    int tm_sec;
    int tm_min;
    int tm_hour;
    int tm_mday;
    int tm_mon;
    int tm_year;
    int tm_wday;
    int tm_yday;
    int tm_isdst;
    long tm_gmtoff;
    const char *tm_zone;
};

struct bionic_tm *bionic_gmtime(const bionic_time_t *timep);
struct bionic_tm *bionic_gmtime_r(const bionic_time_t *timep,
                                  struct bionic_tm *result);
struct bionic_tm *bionic_localtime(const bionic_time_t *timep);
struct bionic_tm *bionic_localtime_r(const bionic_time_t *timep,
                                     struct bionic_tm *result);
bionic_time_t bionic_mktime(struct bionic_tm *tm);
size_t bionic_strftime(char *s, size_t max, const char *format,
                       const struct bionic_tm *tm);
size_t bionic_strftime_l(char *s, size_t max, const char *format,
                         const struct bionic_tm *tm, void *locale);

/* Initialize QPC frequency etc */
void bionic_time_init(void);

#ifdef __cplusplus
}
#endif

#endif /* BIONIC_TIME_H */
