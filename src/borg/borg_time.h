/*
 * borg_time.h — Bionic clock/time → Windows shim.
 */
#ifndef BORG_TIME_H
#define BORG_TIME_H

#include "borg_types.h"

#ifdef __cplusplus
extern "C" {
#endif

/* clock_gettime / clock_getres */
int borg_clock_gettime(borg_clockid_t clk_id, struct borg_timespec *tp);
int borg_clock_getres(borg_clockid_t clk_id, struct borg_timespec *res);

/* gettimeofday */
int borg_gettimeofday(struct borg_timeval *tv, void *tz);

/* time */
borg_time_t borg_time(borg_time_t *tloc);

/* nanosleep */
int borg_nanosleep(const struct borg_timespec *req,
                     struct borg_timespec *rem);

/* usleep */
int borg_usleep(unsigned int usec);

/* sleep */
unsigned int borg_sleep(unsigned int seconds);

/* gmtime / localtime / mktime / strftime */
struct borg_tm {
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

struct borg_tm *borg_gmtime(const borg_time_t *timep);
struct borg_tm *borg_gmtime_r(const borg_time_t *timep,
                                  struct borg_tm *result);
struct borg_tm *borg_localtime(const borg_time_t *timep);
struct borg_tm *borg_localtime_r(const borg_time_t *timep,
                                     struct borg_tm *result);
borg_time_t borg_mktime(struct borg_tm *tm);
size_t borg_strftime(char *s, size_t max, const char *format,
                       const struct borg_tm *tm);
size_t borg_strftime_l(char *s, size_t max, const char *format,
                         const struct borg_tm *tm, void *locale);

/* Initialize QPC frequency etc */
void borg_time_init(void);

#ifdef __cplusplus
}
#endif

#endif /* BORG_TIME_H */
