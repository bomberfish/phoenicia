#pragma once
/*
 * msvc_compat.h — MSVC 2013 (v120) compatibility for C source files.
 * Include this at the top of C files that need Win32 APIs or C99 compat.
 */

#ifdef _MSC_VER

#ifndef _CRT_SECURE_NO_WARNINGS
#define _CRT_SECURE_NO_WARNINGS
#endif
#ifndef _CRT_NONSTDC_NO_DEPRECATE
#define _CRT_NONSTDC_NO_DEPRECATE
#endif

/* MSVC 2013 C mode has no inline keyword */
#ifndef __cplusplus
#define inline __inline
#endif

/* MSVC 2013 has no snprintf in C mode */
#define snprintf _snprintf

/* POSIX strdup is _strdup on MSVC */
#define strdup _strdup

/* GCC attributes are not supported */
#define __attribute__(x)

/* Win32 headers for WP8.1 */
#include <windows.h>

#include <stdint.h>
#include <stddef.h>
#include <stdarg.h>
#include <string.h>
#include <stdlib.h>
#include <stdio.h>
#include <time.h>

#else /* !_MSC_VER — GCC/Clang */

#include <stdint.h>
#include <stddef.h>
#include <stdarg.h>
#include <string.h>
#include <stdlib.h>
#include <stdio.h>
#include <time.h>

#endif /* _MSC_VER */
