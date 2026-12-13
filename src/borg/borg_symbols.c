#include "msvc_compat.h"
/*
 * borg_symbols.c — Master symbol registration for borg, the Bionic shim.
 * Maps symbol names (as they appear in the .so's import table) to
 * our shim function addresses.
 */

#include "borg_symbols.h"
#include "borg_libc.h"
#include "borg_libc_ext.h"
#include "borg_pthread.h"
#include "borg_io.h"
#include "borg_net.h"
#include "borg_time.h"

#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <string.h>
#include <stdarg.h>
#include <stdio.h>

/* Helper macro for the symbol table */
#define SYM(name, func) { name, (void*)(func) }

/* ======================================================================
 * libc symbols
 * ====================================================================== */

static const elf_symbol_entry_t libc_symbols[] = {
    /* errno */
    SYM("__errno",              borg___errno),

    /* properties */
    SYM("__system_property_get", __system_property_get),

    /* process/thread identity */
    SYM("getpid",   borg_getpid),
    SYM("gettid",   borg_gettid),
    SYM("tgkill",   borg_tgkill),

    /* stat */
    SYM("stat",     borg_stat),
    SYM("stat64",   borg_stat),
    SYM("lstat",    borg_lstat),
    SYM("lstat64",  borg_lstat),
    SYM("fstat",    borg_fstat),
    SYM("fstat64",  borg_fstat),

    /* string */
    SYM("strlcpy",     borg_strlcpy),
    SYM("strlcat",     borg_strlcat),
    SYM("strndup",     borg_strndup),
    SYM("memcpy",      borg_memcpy),
    SYM("memmove",     borg_memmove),
    SYM("memset",      borg_memset),
    SYM("memcmp",      borg_memcmp),
    SYM("strlen",      borg_strlen),
    SYM("strcpy",      borg_strcpy),
    SYM("strncpy",     borg_strncpy),
    SYM("strcat",      borg_strcat),
    SYM("strcmp",       borg_strcmp),
    SYM("strncmp",     borg_strncmp),
    SYM("strchr",      borg_strchr),
    SYM("strrchr",     borg_strrchr),
    SYM("strstr",      borg_strstr),
    SYM("strdup",      borg_strdup),
    SYM("strerror",    borg_strerror),
    SYM("strcasecmp",  borg_strcasecmp),
    SYM("strncasecmp", borg_strncasecmp),

    /* memory */
    SYM("malloc",          borg_malloc),
    SYM("calloc",          borg_calloc),
    SYM("realloc",         borg_realloc),
    SYM("free",            borg_free),
    SYM("memalign",        borg_memalign),
    SYM("posix_memalign",  borg_posix_memalign),

    /* stdio */
    SYM("printf",          borg_printf),
    SYM("fprintf",         borg_fprintf),
    SYM("snprintf",        borg_snprintf),
    SYM("vsnprintf",       borg_vsnprintf),
    SYM("__fortify_chk",   borg_snprintf),  /* __*_chk variants */
    SYM("sscanf",          borg_sscanf),

    /* math */
    SYM("log",    borg_log),
    SYM("log2",   borg_log2),
    SYM("exp",    borg_exp),
    SYM("pow",    borg_pow),
    SYM("sqrt",   borg_sqrt),
    SYM("ceil",   borg_ceil),
    SYM("floor",  borg_floor),
    SYM("round",  borg_round),
    SYM("fabs",   borg_fabs),
    SYM("logf",   borg_logf),
    SYM("expf",   borg_expf),
    SYM("sqrtf",  borg_sqrtf),
    SYM("ceilf",  borg_ceilf),
    SYM("floorf", borg_floorf),
    SYM("roundf", borg_roundf),
    SYM("fabsf",  borg_fabsf),

    /* setjmp */
    SYM("setjmp",     borg_setjmp),
    SYM("_setjmp",    borg__setjmp),
    SYM("sigsetjmp",  borg_sigsetjmp),
    SYM("longjmp",    borg_longjmp),
    SYM("siglongjmp", borg_longjmp),

    /* locale */
    SYM("setlocale",  borg_setlocale),
    SYM("uselocale",  borg_uselocale),

    /* sort / search / conversion */
    SYM("qsort",    borg_qsort),
    SYM("bsearch",  borg_bsearch),
    SYM("atoi",     borg_atoi),
    SYM("atol",     borg_atol),
    SYM("strtol",   borg_strtol),
    SYM("strtoul",  borg_strtoul),
    SYM("strtoll",  borg_strtoll),
    SYM("strtoull", borg_strtoull),
    SYM("strtod",   borg_strtod),

    /* abort / exit */
    SYM("abort",   borg_abort),
    SYM("_exit",   borg__exit),

    /* env */
    SYM("getenv",  borg_getenv),
    SYM("setenv",  borg_setenv),

    /* random */
    SYM("random",  borg_random),
    SYM("rand",    borg_rand),
    SYM("srand",   borg_srand),
};

/* ======================================================================
 * pthread symbols
 * ====================================================================== */

static const elf_symbol_entry_t pthread_symbols[] = {
    /* mutex */
    SYM("pthread_mutex_init",        borg_pthread_mutex_init),
    SYM("pthread_mutex_destroy",     borg_pthread_mutex_destroy),
    SYM("pthread_mutex_lock",        borg_pthread_mutex_lock),
    SYM("pthread_mutex_trylock",     borg_pthread_mutex_trylock),
    SYM("pthread_mutex_unlock",      borg_pthread_mutex_unlock),
    SYM("pthread_mutexattr_init",    borg_pthread_mutexattr_init),
    SYM("pthread_mutexattr_destroy", borg_pthread_mutexattr_destroy),
    SYM("pthread_mutexattr_settype", borg_pthread_mutexattr_settype),
    SYM("pthread_mutexattr_gettype", borg_pthread_mutexattr_gettype),

    /* condvar */
    SYM("pthread_cond_init",        borg_pthread_cond_init),
    SYM("pthread_cond_destroy",     borg_pthread_cond_destroy),
    SYM("pthread_cond_wait",        borg_pthread_cond_wait),
    SYM("pthread_cond_timedwait",   borg_pthread_cond_timedwait),
    SYM("pthread_cond_signal",      borg_pthread_cond_signal),
    SYM("pthread_cond_broadcast",   borg_pthread_cond_broadcast),
    SYM("pthread_condattr_init",    borg_pthread_condattr_init),
    SYM("pthread_condattr_destroy", borg_pthread_condattr_destroy),

    /* rwlock */
    SYM("pthread_rwlock_init",       borg_pthread_rwlock_init),
    SYM("pthread_rwlock_destroy",    borg_pthread_rwlock_destroy),
    SYM("pthread_rwlock_rdlock",     borg_pthread_rwlock_rdlock),
    SYM("pthread_rwlock_tryrdlock",  borg_pthread_rwlock_tryrdlock),
    SYM("pthread_rwlock_wrlock",     borg_pthread_rwlock_wrlock),
    SYM("pthread_rwlock_trywrlock",  borg_pthread_rwlock_trywrlock),
    SYM("pthread_rwlock_unlock",     borg_pthread_rwlock_unlock),

    /* thread */
    SYM("pthread_create",          borg_pthread_create),
    SYM("pthread_join",            borg_pthread_join),
    SYM("pthread_detach",          borg_pthread_detach),
    SYM("pthread_self",            borg_pthread_self),
    SYM("pthread_equal",           borg_pthread_equal),
    SYM("pthread_exit",            borg_pthread_exit),
    SYM("pthread_setname_np",      borg_pthread_setname_np),
    SYM("pthread_getname_np",      borg_pthread_getname_np),

    /* attr */
    SYM("pthread_attr_init",           borg_pthread_attr_init),
    SYM("pthread_attr_destroy",        borg_pthread_attr_destroy),
    SYM("pthread_attr_setstacksize",   borg_pthread_attr_setstacksize),
    SYM("pthread_attr_getstacksize",   borg_pthread_attr_getstacksize),
    SYM("pthread_attr_setdetachstate", borg_pthread_attr_setdetachstate),
    SYM("pthread_attr_getdetachstate", borg_pthread_attr_getdetachstate),

    /* once */
    SYM("pthread_once",  borg_pthread_once),

    /* TLS */
    SYM("pthread_key_create",   borg_pthread_key_create),
    SYM("pthread_key_delete",   borg_pthread_key_delete),
    SYM("pthread_getspecific",  borg_pthread_getspecific),
    SYM("pthread_setspecific",  borg_pthread_setspecific),

    /* semaphore */
    SYM("sem_init",      borg_sem_init),
    SYM("sem_destroy",   borg_sem_destroy),
    SYM("sem_wait",      borg_sem_wait),
    SYM("sem_trywait",   borg_sem_trywait),
    SYM("sem_timedwait", borg_sem_timedwait),
    SYM("sem_post",      borg_sem_post),
    SYM("sem_getvalue",  borg_sem_getvalue),

    /* futex */
    SYM("__futex_wait",  borg___futex_wait),
    SYM("__futex_wake",  borg___futex_wake),
};

/* ======================================================================
 * I/O symbols
 * ====================================================================== */

static const elf_symbol_entry_t io_symbols[] = {
    SYM("open",       borg_open),
    SYM("open64",     borg_open),
    SYM("close",      borg_close),
    SYM("read",       borg_read),
    SYM("write",      borg_write),
    SYM("lseek",      borg_lseek),
    SYM("lseek64",    borg_lseek64),
    SYM("ftruncate",  borg_ftruncate),
    SYM("fsync",      borg_fsync),
    SYM("fdatasync",  borg_fdatasync),
    SYM("dup",        borg_dup),
    SYM("dup2",       borg_dup2),
    SYM("fcntl",      borg_fcntl),
    SYM("ioctl",      borg_ioctl),
    SYM("pipe",       borg_pipe),
    SYM("pipe2",      borg_pipe),  /* pipe2 flags ignored */
    SYM("writev",     borg_writev),
    SYM("readv",      borg_readv),

    SYM("access",     borg_access),
    SYM("unlink",     borg_unlink),
    SYM("rename",     borg_rename),
    SYM("mkdir",      borg_mkdir),
    SYM("rmdir",      borg_rmdir),
    SYM("getcwd",     borg_getcwd),
    SYM("chdir",      borg_chdir),
    SYM("chmod",      borg_chmod),
    SYM("link",       borg_link),
    SYM("symlink",    borg_symlink),
    SYM("readlink",   borg_readlink),
    SYM("realpath",   borg_realpath),

    SYM("opendir",    borg_opendir),
    SYM("readdir",    borg_readdir),
    SYM("closedir",   borg_closedir),
    SYM("rewinddir",  borg_rewinddir),

    SYM("mmap",       borg_mmap),
    SYM("mmap2",      borg_mmap),
    SYM("mmap64",     borg_mmap64),
    SYM("munmap",     borg_munmap),
    SYM("mprotect",   borg_mprotect),
    SYM("msync",      borg_msync),

    SYM("poll",       borg_poll),
    SYM("isatty",     borg_isatty),
};

/* ======================================================================
 * Network symbols
 * ====================================================================== */

static const elf_symbol_entry_t net_symbols[] = {
    SYM("socket",       borg_socket),
    SYM("connect",      borg_connect),
    SYM("bind",         borg_bind),
    SYM("listen",       borg_listen),
    SYM("accept",       borg_accept),
    SYM("send",         borg_send),
    SYM("recv",         borg_recv),
    SYM("sendto",       borg_sendto),
    SYM("recvfrom",     borg_recvfrom),
    SYM("shutdown",     borg_shutdown),
    SYM("setsockopt",   borg_setsockopt),
    SYM("getsockopt",   borg_getsockopt),
    SYM("getsockname",  borg_getsockname),
    SYM("getpeername",  borg_getpeername),
    SYM("getaddrinfo",  borg_getaddrinfo),
    SYM("freeaddrinfo", borg_freeaddrinfo),
    SYM("gai_strerror", borg_gai_strerror),
    SYM("gethostbyname",borg_gethostbyname),
    SYM("htonl",        borg_htonl),
    SYM("htons",        borg_htons),
    SYM("ntohl",        borg_ntohl),
    SYM("ntohs",        borg_ntohs),
    SYM("inet_pton",    borg_inet_pton),
    SYM("inet_ntop",    borg_inet_ntop),
};

/* ======================================================================
 * Time symbols
 * ====================================================================== */

static const elf_symbol_entry_t time_symbols[] = {
    SYM("clock_gettime",  borg_clock_gettime),
    SYM("clock_getres",   borg_clock_getres),
    SYM("gettimeofday",   borg_gettimeofday),
    SYM("time",           borg_time),
    SYM("nanosleep",      borg_nanosleep),
    SYM("usleep",         borg_usleep),
    SYM("sleep",          borg_sleep),
    SYM("gmtime",         borg_gmtime),
    SYM("gmtime_r",       borg_gmtime_r),
    SYM("localtime",      borg_localtime),
    SYM("localtime_r",    borg_localtime_r),
    SYM("mktime",         borg_mktime),
    SYM("strftime",       borg_strftime),
};

/* ======================================================================
 * Signal stubs (Linux signals don't exist on Windows)
 * ====================================================================== */

static int stub_sigaction(int sig, const void *act, void *oldact)
{
    (void)sig; (void)act; (void)oldact;
    return 0;
}

static int stub_sigprocmask(int how, const void *set, void *oldset)
{
    (void)how; (void)set; (void)oldset;
    return 0;
}

static void *stub_signal(int sig, void *handler)
{
    (void)sig; (void)handler;
    return NULL;
}

static int stub_raise(int sig)
{
    (void)sig;
    return 0;
}

static int stub_kill(int pid, int sig)
{
    (void)pid; (void)sig;
    return 0;
}

static const elf_symbol_entry_t signal_symbols[] = {
    SYM("sigaction",    stub_sigaction),
    SYM("sigprocmask",  stub_sigprocmask),
    SYM("signal",       stub_signal),
    SYM("raise",        stub_raise),
    SYM("kill",         stub_kill),
};

/* ======================================================================
 * dl* stubs (the .so may call dlopen/dlsym for optional deps)
 * ====================================================================== */

static void *stub_dlopen(const char *fn, int flags)
{
    (void)fn; (void)flags;
    return NULL;
}

static void *stub_dlsym_fn(void *handle, const char *symbol)
{
    (void)handle; (void)symbol;
    return NULL;
}

static int stub_dlclose(void *handle)
{
    (void)handle;
    return 0;
}

static const char *stub_dlerror_fn(void)
{
    return "dlopen not supported";
}

static const elf_symbol_entry_t dl_symbols[] = {
    SYM("dlopen",   stub_dlopen),
    SYM("dlsym",    stub_dlsym_fn),
    SYM("dlclose",  stub_dlclose),
    SYM("dlerror",  stub_dlerror_fn),
};

/* ======================================================================
 * Android log stubs
 * ====================================================================== */

static int stub_android_log_print(int prio, const char *tag, const char *fmt, ...)
{
    (void)prio; (void)tag; (void)fmt;
    /* TODO: route to OutputDebugString with formatting */
    return 0;
}

static int stub_android_log_write(int prio, const char *tag, const char *text)
{
    (void)prio; (void)tag;
    OutputDebugStringA(text);
    return 0;
}

static int stub_android_log_vprint(int prio, const char *tag,
                                    const char *fmt, void *ap)
{
    (void)prio; (void)tag; (void)fmt; (void)ap;
    return 0;
}

static const elf_symbol_entry_t log_symbols[] = {
    SYM("__android_log_print",  stub_android_log_print),
    SYM("__android_log_write",  stub_android_log_write),
    SYM("__android_log_vprint", stub_android_log_vprint),
};

/* ======================================================================
 * ARM EABI runtime helpers
 * The .so calls these for optimised memcpy/memset/memmove.
 * ====================================================================== */

static void __aeabi_memcpy(void *d, const void *s, unsigned n)  { memcpy(d, s, n); }
static void __aeabi_memmove(void *d, const void *s, unsigned n) { memmove(d, s, n); }
static void __aeabi_memset(void *d, unsigned n, int c)          { memset(d, c, n); }
static void __aeabi_memclr(void *d, unsigned n)                 { memset(d, 0, n); }

static const elf_symbol_entry_t eabi_symbols[] = {
    SYM("__aeabi_memcpy",    __aeabi_memcpy),
    SYM("__aeabi_memcpy4",   __aeabi_memcpy),
    SYM("__aeabi_memcpy8",   __aeabi_memcpy),
    SYM("__aeabi_memmove",   __aeabi_memmove),
    SYM("__aeabi_memmove4",  __aeabi_memmove),
    SYM("__aeabi_memmove8",  __aeabi_memmove),
    SYM("__aeabi_memset",    __aeabi_memset),
    SYM("__aeabi_memset4",   __aeabi_memset),
    SYM("__aeabi_memset8",   __aeabi_memset),
    SYM("__aeabi_memclr",    __aeabi_memclr),
    SYM("__aeabi_memclr4",   __aeabi_memclr),
    SYM("__aeabi_memclr8",   __aeabi_memclr),
};

/* ======================================================================
 * C++ runtime stubs (__cxa_*, __sF)
 * ====================================================================== */

static int stub_cxa_atexit(void (*func)(void*), void *arg, void *dso)
{
    (void)func; (void)arg; (void)dso;
    return 0;
}

static void stub_cxa_finalize(void *dso)
{
    (void)dso;
}

static int stub_register_atfork(void (*prepare)(void),
                                void (*parent)(void),
                                void (*child)(void))
{
    (void)prepare; (void)parent; (void)child;
    return 0;
}

static FILE g_sF[3];
static FILE *g_bionic_stderr = NULL;  /* set to real stderr in init */

static const elf_symbol_entry_t cxx_symbols[] = {
    SYM("__cxa_atexit",        stub_cxa_atexit),
    SYM("__cxa_finalize",      stub_cxa_finalize),
    SYM("__register_atfork",   stub_register_atfork),
    SYM("exit",                borg__exit),
    SYM("__sF",                g_sF),
};

/* ======================================================================
 * Additional POSIX I/O (openat, unlinkat, etc.)
 * ====================================================================== */

static int stub_openat(int dirfd, const char *path, int flags, ...)
{
    (void)dirfd; (void)flags;
    return borg_open(path, flags);
}

static int stub_unlinkat(int dirfd, const char *path, int flags)
{
    (void)dirfd; (void)flags;
    return borg_unlink(path);
}

static int stub_dirfd(void *dir)
{
    (void)dir;
    return -1;
}

static int stub_pread64(int fd, void *buf, unsigned count, long long off)
{
    (void)fd; (void)buf; (void)count; (void)off;
    return -1;
}

static long stub_sysconf(int name)
{
    (void)name;
    return 4096;
}

static int stub_prctl(int option, ...)
{
    (void)option;
    return 0;
}

/* ----------------------------------------------------------------------
 * syscall(2).  Rust's std does not go through libc wrappers for futexes
 * (thread parking, Mutex, Condvar, Once, RwLock all use SYS_futex), so
 * returning -1 for everything makes the guest spin forever.
 * Numbers are the ARM EABI ones.
 * ---------------------------------------------------------------------- */
#define SYS_ARM_getpid     20
#define SYS_ARM_gettid     224
#define SYS_ARM_futex      240
#define SYS_ARM_getrandom  384

extern void host_log(const char *msg);

static long sys_futex(volatile int *uaddr, int op, int val,
                      const struct borg_timespec *ts)
{
    int cmd = op & 0x7F;                 /* strip FUTEX_PRIVATE_FLAG */
    int realtime = (op & 0x100) != 0;    /* FUTEX_CLOCK_REALTIME */

    if (cmd == 0 || cmd == 9) {          /* FUTEX_WAIT / FUTEX_WAIT_BITSET */
        DWORD ms = INFINITE;
        int expected = val;
        if (*uaddr != val) {
            *borg___errno() = BORG_EAGAIN;
            return -1;
        }
        if (ts) {
            double rel_ms;
            if (cmd == 9) {              /* absolute deadline */
                struct borg_timespec now;
                borg_clock_gettime(realtime ? 0 : 1, &now);
                rel_ms = ((double)ts->tv_sec - (double)now.tv_sec) * 1000.0 +
                         ((double)ts->tv_nsec - (double)now.tv_nsec) / 1000000.0;
            } else {
                rel_ms = (double)ts->tv_sec * 1000.0 + (double)ts->tv_nsec / 1000000.0;
            }
            if (rel_ms <= 0.0) {
                *borg___errno() = BORG_ETIMEDOUT;
                return -1;
            }
            ms = rel_ms > 4000000000.0 ? 0xFFFFFFFEu : (DWORD)(rel_ms + 0.999);
        }
        if (!WaitOnAddress((volatile VOID*)uaddr, &expected, sizeof(int), ms)) {
            if (GetLastError() == ERROR_TIMEOUT) {
                *borg___errno() = BORG_ETIMEDOUT;
                return -1;
            }
        }
        return 0;                        /* woken (possibly spuriously) */
    }
    if (cmd == 1 || cmd == 10) {         /* FUTEX_WAKE / FUTEX_WAKE_BITSET */
        if (val == 1) WakeByAddressSingle((PVOID)uaddr);
        else          WakeByAddressAll((PVOID)uaddr);
        /* The number of woken threads is unknowable here.  0 is the safe
           answer: callers that look at it only use it to decide whether to
           wake more waiters. */
        return 0;
    }
    *borg___errno() = BORG_ENOSYS;
    return -1;
}

static long stub_syscall(long number, ...)
{
    static volatile LONG s_logged = 0;
    va_list ap;
    long a[6];
    int i;

    va_start(ap, number);
    for (i = 0; i < 6; i++) a[i] = va_arg(ap, long);
    va_end(ap);

    switch (number) {
    case SYS_ARM_futex:
        return sys_futex((volatile int*)a[0], (int)a[1], (int)a[2],
                         (const struct borg_timespec*)a[3]);
    case SYS_ARM_gettid:
        return (long)borg_gettid();
    case SYS_ARM_getpid:
        return (long)GetCurrentProcessId();
    case SYS_ARM_getrandom:
        return (long)borg_getrandom((void*)a[0], (size_t)a[1], (unsigned int)a[2]);
    default:
        if (s_logged < 40) {
            char lb[160];
            InterlockedIncrement(&s_logged);
            snprintf(lb, sizeof(lb), "[shim] syscall(%ld, %lx, %lx, %lx) -> ENOSYS",
                     number, a[0], a[1], a[2]);
            host_log(lb);
        }
        *borg___errno() = BORG_ENOSYS;
        return -1;
    }
}

static int stub_sendfile(int out_fd, int in_fd, void *off, unsigned count)
{
    (void)out_fd; (void)in_fd; (void)off; (void)count;
    return -1;
}

static int stub_eventfd(unsigned initval, int flags)
{
    (void)initval; (void)flags;
    return -1;
}

static const elf_symbol_entry_t posix_extra_symbols[] = {
    SYM("openat",     stub_openat),
    SYM("openat64",   stub_openat),
    SYM("unlinkat",   stub_unlinkat),
    SYM("dirfd",      stub_dirfd),
    SYM("pread64",    stub_pread64),
    SYM("sysconf",    stub_sysconf),
    SYM("prctl",      stub_prctl),
    SYM("syscall",    stub_syscall),
    SYM("sendfile",   stub_sendfile),
    SYM("eventfd",    stub_eventfd),
};

/* ======================================================================
 * Android native API stubs (ALooper, AndroidBitmap)
 * ====================================================================== */

static void *stub_ALooper_prepare(int opts)
{
    (void)opts;
    return (void*)1;
}

static int stub_ALooper_addFd(void *l, int fd, int ident, int events,
                               void *cb, void *data)
{
    (void)l; (void)fd; (void)ident; (void)events; (void)cb; (void)data;
    return 1;
}

static int stub_ALooper_removeFd(void *l, int fd)
{
    (void)l; (void)fd;
    return 1;
}

static int stub_ALooper_pollAll(int timeout, int *outFd, int *outEvents,
                                 void **outData)
{
    (void)outFd; (void)outEvents; (void)outData;
    if (timeout > 0) borg_usleep((unsigned)(timeout * 1000));
    return -3;
}

static void stub_ALooper_wake(void *l)
{
    (void)l;
}

static int stub_AndroidBitmap_getInfo(void *env, void *bitmap, void *info)
{
    (void)env; (void)bitmap; (void)info;
    return -1;
}

static int stub_AndroidBitmap_lockPixels(void *env, void *bitmap, void **pixels)
{
    (void)env; (void)bitmap; (void)pixels;
    return -1;
}

static int stub_AndroidBitmap_unlockPixels(void *env, void *bitmap)
{
    (void)env; (void)bitmap;
    return -1;
}

static const elf_symbol_entry_t android_symbols[] = {
    SYM("ALooper_prepare",          stub_ALooper_prepare),
    SYM("ALooper_addFd",            stub_ALooper_addFd),
    SYM("ALooper_removeFd",         stub_ALooper_removeFd),
    SYM("ALooper_pollAll",           stub_ALooper_pollAll),
    SYM("ALooper_wake",             stub_ALooper_wake),
    SYM("AndroidBitmap_getInfo",    stub_AndroidBitmap_getInfo),
    SYM("AndroidBitmap_lockPixels", stub_AndroidBitmap_lockPixels),
    SYM("AndroidBitmap_unlockPixels",stub_AndroidBitmap_unlockPixels),
};

/* ======================================================================
 * Fortified libc wrappers (__*_chk, stack guard)
 * ====================================================================== */

static const elf_symbol_entry_t fortify_symbols[] = {
    SYM("__memcpy_chk",      borg___memcpy_chk),
    SYM("__memset_chk",      borg___memset_chk),
    SYM("__strlen_chk",      borg___strlen_chk),
    SYM("__open_2",           borg___open_2),
    SYM("__read_chk",         borg___read_chk),
    SYM("__write_chk",        borg___write_chk),
    SYM("__vsnprintf_chk",    borg___vsnprintf_chk),
    SYM("__stack_chk_fail",   borg___stack_chk_fail),
    SYM("__stack_chk_guard",  &__stack_chk_guard),
};

/* ======================================================================
 * OpenSSL / BoringSSL memory allocator hooks
 * ====================================================================== */

static const elf_symbol_entry_t openssl_symbols[] = {
    SYM("OPENSSL_memory_alloc",                       OPENSSL_memory_alloc),
    SYM("OPENSSL_memory_free",                        OPENSSL_memory_free),
    SYM("OPENSSL_memory_realloc",                     OPENSSL_memory_realloc),
    SYM("OPENSSL_memory_get_size",                    OPENSSL_memory_get_size),
    SYM("DISCORD_DAVE_BSSL_OPENSSL_memory_alloc",     DISCORD_DAVE_BSSL_OPENSSL_memory_alloc),
    SYM("DISCORD_DAVE_BSSL_OPENSSL_memory_free",      DISCORD_DAVE_BSSL_OPENSSL_memory_free),
    SYM("DISCORD_DAVE_BSSL_OPENSSL_memory_get_size",  DISCORD_DAVE_BSSL_OPENSSL_memory_get_size),
};

/* ======================================================================
 * Additional math symbols
 * ====================================================================== */

static const elf_symbol_entry_t math_ext_symbols[] = {
    SYM("acos",     borg_acos),
    SYM("atan2",    borg_atan2),
    SYM("atan2f",   borg_atan2f),
    SYM("atanf",    borg_atanf),
    SYM("cos",      borg_cos),
    SYM("cosf",     borg_cosf),
    SYM("exp2",     borg_exp2),
    SYM("exp2f",    borg_exp2f),
    SYM("expm1",    borg_expm1),
    SYM("hypot",    borg_hypot),
    SYM("hypotf",   borg_hypotf),
    SYM("log10",    borg_log10),
    SYM("log10f",   borg_log10f),
    SYM("log2f",    borg_log2f),
    SYM("powf",     borg_powf),
    SYM("sin",      borg_sin),
    SYM("sinf",     borg_sinf),
    SYM("tanf",     borg_tanf),
    SYM("tanhf",    borg_tanhf),
    SYM("sincos",   borg_sincos),
    SYM("sincosf",  borg_sincosf),
};

/* ======================================================================
 * FILE* stdio extensions
 * ====================================================================== */

static const elf_symbol_entry_t stdio_ext_symbols[] = {
    SYM("fopen",    borg_fopen),
    SYM("fclose",   borg_fclose),
    SYM("fread",    borg_fread),
    SYM("fwrite",   borg_fwrite),
    SYM("fseek",    borg_fseek),
    SYM("fseeko",   borg_fseeko),
    SYM("ftello",   borg_ftello),
    SYM("fflush",   borg_fflush),
    SYM("fputc",    borg_fputc),
    SYM("getc",     borg_getc),
    SYM("ungetc",   borg_ungetc),
    SYM("fputwc",   borg_fputwc),
    SYM("flock",    borg_flock),
};

/* ======================================================================
 * Wide char + locale
 * ====================================================================== */

static const elf_symbol_entry_t wchar_symbols[] = {
    SYM("mbrlen",     borg_mbrlen),
    SYM("mbrtowc",    borg_mbrtowc),
    SYM("mbsrtowcs",  borg_mbsrtowcs),
    SYM("mbtowc",     borg_mbtowc),
    SYM("wcrtomb",    borg_wcrtomb),
    SYM("wcslen",     borg_wcslen),
    SYM("wmemchr",    borg_wmemchr),
    SYM("newlocale",  borg_newlocale),
    SYM("freelocale", borg_freelocale),
};

/* ======================================================================
 * Misc extended symbols (entropy, stubs, stdio extras)
 * ====================================================================== */

static const elf_symbol_entry_t misc_ext_symbols[] = {
    /* entropy */
    SYM("getrandom",                borg_getrandom),

    /* assert */
    SYM("__assert2",                borg___assert2),

    /* memchr */
    SYM("memchr",                   borg_memchr),

    /* stderr data symbol */
    SYM("stderr",                   &g_bionic_stderr),

    /* jemalloc sized dealloc */
    SYM("sdallocx",                 borg_sdallocx),

    /* aux vector / ELF iteration */
    SYM("getauxval",                borg_getauxval),
    SYM("dl_iterate_phdr",          borg_dl_iterate_phdr),

    /* android abort message */
    SYM("android_set_abort_message", borg_android_set_abort_message),

    /* time */
    SYM("clock_nanosleep",          borg_clock_nanosleep),

    /* memory advice */
    SYM("madvise",                  borg_madvise),

    /* scheduler */
    SYM("sched_yield",              borg_sched_yield),

    /* C++ thread-local atexit */
    SYM("__cxa_thread_atexit_impl", borg___cxa_thread_atexit_impl),

    /* syslog */
    SYM("openlog",                  borg_openlog),
    SYM("closelog",                 borg_closelog),
    SYM("syslog",                   borg_syslog),

    /* stdio extras */
    SYM("vasprintf",                borg_vasprintf),
    SYM("perror",                   borg_perror),
    SYM("strerror_r",               borg_strerror_r),
    SYM("vfprintf",                 borg_vfprintf),
    SYM("vsscanf",                  borg_vsscanf),
    SYM("strtof",                   borg_strtof),

    /* priority / resource */
    SYM("getpriority",              borg_getpriority),
    SYM("setpriority",              borg_setpriority),
    SYM("getrusage",                borg_getrusage),

    /* stat with dirfd */
    SYM("fstatat",                  borg_fstatat),
    SYM("fstatat64",                borg_fstatat),

    /* strftime with locale */
    SYM("strftime_l",               borg_strftime_l),
};

/* ======================================================================
 * Registration & initialization
 * ====================================================================== */

#define REGISTER_TABLE(t) \
    elf_register_symbols(t, sizeof(t) / sizeof(t[0]))

void borg_register_all_symbols(void)
{
    REGISTER_TABLE(libc_symbols);
    REGISTER_TABLE(pthread_symbols);
    REGISTER_TABLE(io_symbols);
    REGISTER_TABLE(net_symbols);
    REGISTER_TABLE(time_symbols);
    REGISTER_TABLE(signal_symbols);
    REGISTER_TABLE(dl_symbols);
    REGISTER_TABLE(log_symbols);
    REGISTER_TABLE(eabi_symbols);
    REGISTER_TABLE(cxx_symbols);
    REGISTER_TABLE(posix_extra_symbols);
    REGISTER_TABLE(android_symbols);

    /* Extended symbol tables (borg_libc_ext.c) */
    REGISTER_TABLE(fortify_symbols);
    REGISTER_TABLE(openssl_symbols);
    REGISTER_TABLE(math_ext_symbols);
    REGISTER_TABLE(stdio_ext_symbols);
    REGISTER_TABLE(wchar_symbols);
    REGISTER_TABLE(misc_ext_symbols);
}

void borg_shim_init(void)
{
    /* Point stderr data symbol at the real CRT stderr */
    g_bionic_stderr = stderr;

    /* Initialize all subsystems */
    borg_libc_init();
    borg_time_init();
    borg_pthread_init();
    borg_io_init();
    borg_net_init();
    elf_loader_init();

    /* Register all symbols with the ELF loader */
    borg_register_all_symbols();

    /* Overrides that must win over the tables above (soft-float ABI
       wrappers, logging abort paths, previously missing imports). */
    borg_register_abi_overrides();

    /* The descriptor calls that know sockets and event objects from files,
       with epoll, eventfd and timerfd (borg_event.c); and AAudio, which
       the voice engine looks up by name (borg_aaudio.c). */
    borg_event_register();
    borg_aaudio_register();
}
