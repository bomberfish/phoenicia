/*
 * host_stderr.h -- force-included into every translation unit on the phone
 * build (see ForcedIncludeFiles in WPDiscord.vcxproj).
 *
 * A WP8.1 app has no console, so the many fprintf(stderr, ...) diagnostics
 * in the host, bridge and shim would vanish.  Route them to host_log.txt.
 */
#ifndef HOST_STDERR_H
#define HOST_STDERR_H

#if defined(_WIN32)
/* this header is seen before any other, so the CRT knobs must be set here */
#ifndef _CRT_SECURE_NO_WARNINGS
#define _CRT_SECURE_NO_WARNINGS
#endif
#ifndef _CRT_NONSTDC_NO_DEPRECATE
#define _CRT_NONSTDC_NO_DEPRECATE
#endif
#include <stdio.h>
#ifdef __cplusplus
extern "C" {
#endif
int host_fprintf(FILE *f, const char *fmt, ...);
int host_fputs(const char *str, FILE *f);
int host_fputc(int ch, FILE *f);
#ifdef __cplusplus
}
#endif
#ifndef HOST_STDERR_NO_REDIRECT
#define fprintf host_fprintf
#define fputs   host_fputs
#define fputc   host_fputc
#endif
#endif

#endif
