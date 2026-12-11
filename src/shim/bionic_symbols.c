#include "msvc_compat.h"
/*
 * bionic_symbols.c — Master symbol registration for the Bionic shim.
 * Maps symbol names (as they appear in the .so's import table) to
 * our shim function addresses.
 */

#include "bionic_symbols.h"
#include "bionic_libc.h"
#include "bionic_libc_ext.h"
#include "bionic_pthread.h"
#include "bionic_io.h"
#include "bionic_net.h"
#include "bionic_time.h"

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
    SYM("__errno",              bionic___errno),

    /* properties */
    SYM("__system_property_get", __system_property_get),

    /* process/thread identity */
    SYM("getpid",   bionic_getpid),
    SYM("gettid",   bionic_gettid),
    SYM("tgkill",   bionic_tgkill),

    /* stat */
    SYM("stat",     bionic_stat),
    SYM("stat64",   bionic_stat),
    SYM("lstat",    bionic_lstat),
    SYM("lstat64",  bionic_lstat),
    SYM("fstat",    bionic_fstat),
    SYM("fstat64",  bionic_fstat),

    /* string */
    SYM("strlcpy",     bionic_strlcpy),
    SYM("strlcat",     bionic_strlcat),
    SYM("strndup",     bionic_strndup),
    SYM("memcpy",      bionic_memcpy),
    SYM("memmove",     bionic_memmove),
    SYM("memset",      bionic_memset),
    SYM("memcmp",      bionic_memcmp),
    SYM("strlen",      bionic_strlen),
    SYM("strcpy",      bionic_strcpy),
    SYM("strncpy",     bionic_strncpy),
    SYM("strcat",      bionic_strcat),
    SYM("strcmp",       bionic_strcmp),
    SYM("strncmp",     bionic_strncmp),
    SYM("strchr",      bionic_strchr),
    SYM("strrchr",     bionic_strrchr),
    SYM("strstr",      bionic_strstr),
    SYM("strdup",      bionic_strdup),
    SYM("strerror",    bionic_strerror),
    SYM("strcasecmp",  bionic_strcasecmp),
    SYM("strncasecmp", bionic_strncasecmp),

    /* memory */
    SYM("malloc",          bionic_malloc),
    SYM("calloc",          bionic_calloc),
    SYM("realloc",         bionic_realloc),
    SYM("free",            bionic_free),
    SYM("memalign",        bionic_memalign),
    SYM("posix_memalign",  bionic_posix_memalign),

    /* stdio */
    SYM("printf",          bionic_printf),
    SYM("fprintf",         bionic_fprintf),
    SYM("snprintf",        bionic_snprintf),
    SYM("vsnprintf",       bionic_vsnprintf),
    SYM("__fortify_chk",   bionic_snprintf),  /* __*_chk variants */
    SYM("sscanf",          bionic_sscanf),

    /* math */
    SYM("log",    bionic_log),
    SYM("log2",   bionic_log2),
    SYM("exp",    bionic_exp),
    SYM("pow",    bionic_pow),
    SYM("sqrt",   bionic_sqrt),
    SYM("ceil",   bionic_ceil),
    SYM("floor",  bionic_floor),
    SYM("round",  bionic_round),
    SYM("fabs",   bionic_fabs),
    SYM("logf",   bionic_logf),
    SYM("expf",   bionic_expf),
    SYM("sqrtf",  bionic_sqrtf),
    SYM("ceilf",  bionic_ceilf),
    SYM("floorf", bionic_floorf),
    SYM("roundf", bionic_roundf),
    SYM("fabsf",  bionic_fabsf),

    /* setjmp */
    SYM("setjmp",     bionic_setjmp),
    SYM("_setjmp",    bionic__setjmp),
    SYM("sigsetjmp",  bionic_sigsetjmp),
    SYM("longjmp",    bionic_longjmp),
    SYM("siglongjmp", bionic_longjmp),

    /* locale */
    SYM("setlocale",  bionic_setlocale),
    SYM("uselocale",  bionic_uselocale),

    /* sort / search / conversion */
    SYM("qsort",    bionic_qsort),
    SYM("bsearch",  bionic_bsearch),
    SYM("atoi",     bionic_atoi),
    SYM("atol",     bionic_atol),
    SYM("strtol",   bionic_strtol),
    SYM("strtoul",  bionic_strtoul),
    SYM("strtoll",  bionic_strtoll),
    SYM("strtoull", bionic_strtoull),
    SYM("strtod",   bionic_strtod),

    /* abort / exit */
    SYM("abort",   bionic_abort),
    SYM("_exit",   bionic__exit),

    /* env */
    SYM("getenv",  bionic_getenv),
    SYM("setenv",  bionic_setenv),

    /* random */
    SYM("random",  bionic_random),
    SYM("rand",    bionic_rand),
    SYM("srand",   bionic_srand),
};

/* ======================================================================
 * pthread symbols
 * ====================================================================== */

static const elf_symbol_entry_t pthread_symbols[] = {
    /* mutex */
    SYM("pthread_mutex_init",        bionic_pthread_mutex_init),
    SYM("pthread_mutex_destroy",     bionic_pthread_mutex_destroy),
    SYM("pthread_mutex_lock",        bionic_pthread_mutex_lock),
    SYM("pthread_mutex_trylock",     bionic_pthread_mutex_trylock),
    SYM("pthread_mutex_unlock",      bionic_pthread_mutex_unlock),
    SYM("pthread_mutexattr_init",    bionic_pthread_mutexattr_init),
    SYM("pthread_mutexattr_destroy", bionic_pthread_mutexattr_destroy),
    SYM("pthread_mutexattr_settype", bionic_pthread_mutexattr_settype),
    SYM("pthread_mutexattr_gettype", bionic_pthread_mutexattr_gettype),

    /* condvar */
    SYM("pthread_cond_init",        bionic_pthread_cond_init),
    SYM("pthread_cond_destroy",     bionic_pthread_cond_destroy),
    SYM("pthread_cond_wait",        bionic_pthread_cond_wait),
    SYM("pthread_cond_timedwait",   bionic_pthread_cond_timedwait),
    SYM("pthread_cond_signal",      bionic_pthread_cond_signal),
    SYM("pthread_cond_broadcast",   bionic_pthread_cond_broadcast),
    SYM("pthread_condattr_init",    bionic_pthread_condattr_init),
    SYM("pthread_condattr_destroy", bionic_pthread_condattr_destroy),

    /* rwlock */
    SYM("pthread_rwlock_init",       bionic_pthread_rwlock_init),
    SYM("pthread_rwlock_destroy",    bionic_pthread_rwlock_destroy),
    SYM("pthread_rwlock_rdlock",     bionic_pthread_rwlock_rdlock),
    SYM("pthread_rwlock_tryrdlock",  bionic_pthread_rwlock_tryrdlock),
    SYM("pthread_rwlock_wrlock",     bionic_pthread_rwlock_wrlock),
    SYM("pthread_rwlock_trywrlock",  bionic_pthread_rwlock_trywrlock),
    SYM("pthread_rwlock_unlock",     bionic_pthread_rwlock_unlock),

    /* thread */
    SYM("pthread_create",          bionic_pthread_create),
    SYM("pthread_join",            bionic_pthread_join),
    SYM("pthread_detach",          bionic_pthread_detach),
    SYM("pthread_self",            bionic_pthread_self),
    SYM("pthread_equal",           bionic_pthread_equal),
    SYM("pthread_exit",            bionic_pthread_exit),
    SYM("pthread_setname_np",      bionic_pthread_setname_np),
    SYM("pthread_getname_np",      bionic_pthread_getname_np),

    /* attr */
    SYM("pthread_attr_init",           bionic_pthread_attr_init),
    SYM("pthread_attr_destroy",        bionic_pthread_attr_destroy),
    SYM("pthread_attr_setstacksize",   bionic_pthread_attr_setstacksize),
    SYM("pthread_attr_getstacksize",   bionic_pthread_attr_getstacksize),
    SYM("pthread_attr_setdetachstate", bionic_pthread_attr_setdetachstate),
    SYM("pthread_attr_getdetachstate", bionic_pthread_attr_getdetachstate),

    /* once */
    SYM("pthread_once",  bionic_pthread_once),

    /* TLS */
    SYM("pthread_key_create",   bionic_pthread_key_create),
    SYM("pthread_key_delete",   bionic_pthread_key_delete),
    SYM("pthread_getspecific",  bionic_pthread_getspecific),
    SYM("pthread_setspecific",  bionic_pthread_setspecific),

    /* semaphore */
    SYM("sem_init",      bionic_sem_init),
    SYM("sem_destroy",   bionic_sem_destroy),
    SYM("sem_wait",      bionic_sem_wait),
    SYM("sem_trywait",   bionic_sem_trywait),
    SYM("sem_timedwait", bionic_sem_timedwait),
    SYM("sem_post",      bionic_sem_post),
    SYM("sem_getvalue",  bionic_sem_getvalue),

    /* futex */
    SYM("__futex_wait",  bionic___futex_wait),
    SYM("__futex_wake",  bionic___futex_wake),
};

/* ======================================================================
 * I/O symbols
 * ====================================================================== */

static const elf_symbol_entry_t io_symbols[] = {
    SYM("open",       bionic_open),
    SYM("open64",     bionic_open),
    SYM("close",      bionic_close),
    SYM("read",       bionic_read),
    SYM("write",      bionic_write),
    SYM("lseek",      bionic_lseek),
    SYM("lseek64",    bionic_lseek64),
    SYM("ftruncate",  bionic_ftruncate),
    SYM("fsync",      bionic_fsync),
    SYM("fdatasync",  bionic_fdatasync),
    SYM("dup",        bionic_dup),
    SYM("dup2",       bionic_dup2),
    SYM("fcntl",      bionic_fcntl),
    SYM("ioctl",      bionic_ioctl),
    SYM("pipe",       bionic_pipe),
    SYM("pipe2",      bionic_pipe),  /* pipe2 flags ignored */
    SYM("writev",     bionic_writev),
    SYM("readv",      bionic_readv),

    SYM("access",     bionic_access),
    SYM("unlink",     bionic_unlink),
    SYM("rename",     bionic_rename),
    SYM("mkdir",      bionic_mkdir),
    SYM("rmdir",      bionic_rmdir),
    SYM("getcwd",     bionic_getcwd),
    SYM("chdir",      bionic_chdir),
    SYM("chmod",      bionic_chmod),
    SYM("link",       bionic_link),
    SYM("symlink",    bionic_symlink),
    SYM("readlink",   bionic_readlink),
    SYM("realpath",   bionic_realpath),

    SYM("opendir",    bionic_opendir),
    SYM("readdir",    bionic_readdir),
    SYM("closedir",   bionic_closedir),
    SYM("rewinddir",  bionic_rewinddir),

    SYM("mmap",       bionic_mmap),
    SYM("mmap2",      bionic_mmap),
    SYM("mmap64",     bionic_mmap64),
    SYM("munmap",     bionic_munmap),
    SYM("mprotect",   bionic_mprotect),
    SYM("msync",      bionic_msync),

    SYM("poll",       bionic_poll),
    SYM("isatty",     bionic_isatty),
};

/* ======================================================================
 * Network symbols
 * ====================================================================== */

static const elf_symbol_entry_t net_symbols[] = {
    SYM("socket",       bionic_socket),
    SYM("connect",      bionic_connect),
    SYM("bind",         bionic_bind),
    SYM("listen",       bionic_listen),
    SYM("accept",       bionic_accept),
    SYM("send",         bionic_send),
    SYM("recv",         bionic_recv),
    SYM("sendto",       bionic_sendto),
    SYM("recvfrom",     bionic_recvfrom),
    SYM("shutdown",     bionic_shutdown),
    SYM("setsockopt",   bionic_setsockopt),
    SYM("getsockopt",   bionic_getsockopt),
    SYM("getsockname",  bionic_getsockname),
    SYM("getpeername",  bionic_getpeername),
    SYM("getaddrinfo",  bionic_getaddrinfo),
    SYM("freeaddrinfo", bionic_freeaddrinfo),
    SYM("gai_strerror", bionic_gai_strerror),
    SYM("gethostbyname",bionic_gethostbyname),
    SYM("htonl",        bionic_htonl),
    SYM("htons",        bionic_htons),
    SYM("ntohl",        bionic_ntohl),
    SYM("ntohs",        bionic_ntohs),
    SYM("inet_pton",    bionic_inet_pton),
    SYM("inet_ntop",    bionic_inet_ntop),
};

/* ======================================================================
 * Time symbols
 * ====================================================================== */

static const elf_symbol_entry_t time_symbols[] = {
    SYM("clock_gettime",  bionic_clock_gettime),
    SYM("clock_getres",   bionic_clock_getres),
    SYM("gettimeofday",   bionic_gettimeofday),
    SYM("time",           bionic_time),
    SYM("nanosleep",      bionic_nanosleep),
    SYM("usleep",         bionic_usleep),
    SYM("sleep",          bionic_sleep),
    SYM("gmtime",         bionic_gmtime),
    SYM("gmtime_r",       bionic_gmtime_r),
    SYM("localtime",      bionic_localtime),
    SYM("localtime_r",    bionic_localtime_r),
    SYM("mktime",         bionic_mktime),
    SYM("strftime",       bionic_strftime),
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
    SYM("exit",                bionic__exit),
    SYM("__sF",                g_sF),
};

/* ======================================================================
 * Additional POSIX I/O (openat, unlinkat, etc.)
 * ====================================================================== */

static int stub_openat(int dirfd, const char *path, int flags, ...)
{
    (void)dirfd; (void)flags;
    return bionic_open(path, flags);
}

static int stub_unlinkat(int dirfd, const char *path, int flags)
{
    (void)dirfd; (void)flags;
    return bionic_unlink(path);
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
                      const struct bionic_timespec *ts)
{
    int cmd = op & 0x7F;                 /* strip FUTEX_PRIVATE_FLAG */
    int realtime = (op & 0x100) != 0;    /* FUTEX_CLOCK_REALTIME */

    if (cmd == 0 || cmd == 9) {          /* FUTEX_WAIT / FUTEX_WAIT_BITSET */
        DWORD ms = INFINITE;
        int expected = val;
        if (*uaddr != val) {
            *bionic___errno() = BIONIC_EAGAIN;
            return -1;
        }
        if (ts) {
            double rel_ms;
            if (cmd == 9) {              /* absolute deadline */
                struct bionic_timespec now;
                bionic_clock_gettime(realtime ? 0 : 1, &now);
                rel_ms = ((double)ts->tv_sec - (double)now.tv_sec) * 1000.0 +
                         ((double)ts->tv_nsec - (double)now.tv_nsec) / 1000000.0;
            } else {
                rel_ms = (double)ts->tv_sec * 1000.0 + (double)ts->tv_nsec / 1000000.0;
            }
            if (rel_ms <= 0.0) {
                *bionic___errno() = BIONIC_ETIMEDOUT;
                return -1;
            }
            ms = rel_ms > 4000000000.0 ? 0xFFFFFFFEu : (DWORD)(rel_ms + 0.999);
        }
        if (!WaitOnAddress((volatile VOID*)uaddr, &expected, sizeof(int), ms)) {
            if (GetLastError() == ERROR_TIMEOUT) {
                *bionic___errno() = BIONIC_ETIMEDOUT;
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
    *bionic___errno() = BIONIC_ENOSYS;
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
                         (const struct bionic_timespec*)a[3]);
    case SYS_ARM_gettid:
        return (long)bionic_gettid();
    case SYS_ARM_getpid:
        return (long)GetCurrentProcessId();
    case SYS_ARM_getrandom:
        return (long)bionic_getrandom((void*)a[0], (size_t)a[1], (unsigned int)a[2]);
    default:
        if (s_logged < 40) {
            char lb[160];
            InterlockedIncrement(&s_logged);
            snprintf(lb, sizeof(lb), "[shim] syscall(%ld, %lx, %lx, %lx) -> ENOSYS",
                     number, a[0], a[1], a[2]);
            host_log(lb);
        }
        *bionic___errno() = BIONIC_ENOSYS;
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
    if (timeout > 0) bionic_usleep((unsigned)(timeout * 1000));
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
    SYM("__memcpy_chk",      bionic___memcpy_chk),
    SYM("__memset_chk",      bionic___memset_chk),
    SYM("__strlen_chk",      bionic___strlen_chk),
    SYM("__open_2",           bionic___open_2),
    SYM("__read_chk",         bionic___read_chk),
    SYM("__write_chk",        bionic___write_chk),
    SYM("__vsnprintf_chk",    bionic___vsnprintf_chk),
    SYM("__stack_chk_fail",   bionic___stack_chk_fail),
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
    SYM("acos",     bionic_acos),
    SYM("atan2",    bionic_atan2),
    SYM("atan2f",   bionic_atan2f),
    SYM("atanf",    bionic_atanf),
    SYM("cos",      bionic_cos),
    SYM("cosf",     bionic_cosf),
    SYM("exp2",     bionic_exp2),
    SYM("exp2f",    bionic_exp2f),
    SYM("expm1",    bionic_expm1),
    SYM("hypot",    bionic_hypot),
    SYM("hypotf",   bionic_hypotf),
    SYM("log10",    bionic_log10),
    SYM("log10f",   bionic_log10f),
    SYM("log2f",    bionic_log2f),
    SYM("powf",     bionic_powf),
    SYM("sin",      bionic_sin),
    SYM("sinf",     bionic_sinf),
    SYM("tanf",     bionic_tanf),
    SYM("tanhf",    bionic_tanhf),
    SYM("sincos",   bionic_sincos),
    SYM("sincosf",  bionic_sincosf),
};

/* ======================================================================
 * FILE* stdio extensions
 * ====================================================================== */

static const elf_symbol_entry_t stdio_ext_symbols[] = {
    SYM("fopen",    bionic_fopen),
    SYM("fclose",   bionic_fclose),
    SYM("fread",    bionic_fread),
    SYM("fwrite",   bionic_fwrite),
    SYM("fseek",    bionic_fseek),
    SYM("fseeko",   bionic_fseeko),
    SYM("ftello",   bionic_ftello),
    SYM("fflush",   bionic_fflush),
    SYM("fputc",    bionic_fputc),
    SYM("getc",     bionic_getc),
    SYM("ungetc",   bionic_ungetc),
    SYM("fputwc",   bionic_fputwc),
    SYM("flock",    bionic_flock),
};

/* ======================================================================
 * Wide char + locale
 * ====================================================================== */

static const elf_symbol_entry_t wchar_symbols[] = {
    SYM("mbrlen",     bionic_mbrlen),
    SYM("mbrtowc",    bionic_mbrtowc),
    SYM("mbsrtowcs",  bionic_mbsrtowcs),
    SYM("mbtowc",     bionic_mbtowc),
    SYM("wcrtomb",    bionic_wcrtomb),
    SYM("wcslen",     bionic_wcslen),
    SYM("wmemchr",    bionic_wmemchr),
    SYM("newlocale",  bionic_newlocale),
    SYM("freelocale", bionic_freelocale),
};

/* ======================================================================
 * Misc extended symbols (entropy, stubs, stdio extras)
 * ====================================================================== */

static const elf_symbol_entry_t misc_ext_symbols[] = {
    /* entropy */
    SYM("getrandom",                bionic_getrandom),

    /* assert */
    SYM("__assert2",                bionic___assert2),

    /* memchr */
    SYM("memchr",                   bionic_memchr),

    /* stderr data symbol */
    SYM("stderr",                   &g_bionic_stderr),

    /* jemalloc sized dealloc */
    SYM("sdallocx",                 bionic_sdallocx),

    /* aux vector / ELF iteration */
    SYM("getauxval",                bionic_getauxval),
    SYM("dl_iterate_phdr",          bionic_dl_iterate_phdr),

    /* android abort message */
    SYM("android_set_abort_message", bionic_android_set_abort_message),

    /* time */
    SYM("clock_nanosleep",          bionic_clock_nanosleep),

    /* memory advice */
    SYM("madvise",                  bionic_madvise),

    /* scheduler */
    SYM("sched_yield",              bionic_sched_yield),

    /* C++ thread-local atexit */
    SYM("__cxa_thread_atexit_impl", bionic___cxa_thread_atexit_impl),

    /* syslog */
    SYM("openlog",                  bionic_openlog),
    SYM("closelog",                 bionic_closelog),
    SYM("syslog",                   bionic_syslog),

    /* stdio extras */
    SYM("vasprintf",                bionic_vasprintf),
    SYM("perror",                   bionic_perror),
    SYM("strerror_r",               bionic_strerror_r),
    SYM("vfprintf",                 bionic_vfprintf),
    SYM("vsscanf",                  bionic_vsscanf),
    SYM("strtof",                   bionic_strtof),

    /* priority / resource */
    SYM("getpriority",              bionic_getpriority),
    SYM("setpriority",              bionic_setpriority),
    SYM("getrusage",                bionic_getrusage),

    /* stat with dirfd */
    SYM("fstatat",                  bionic_fstatat),
    SYM("fstatat64",                bionic_fstatat),

    /* strftime with locale */
    SYM("strftime_l",               bionic_strftime_l),
};

/* ======================================================================
 * Registration & initialization
 * ====================================================================== */

#define REGISTER_TABLE(t) \
    elf_register_symbols(t, sizeof(t) / sizeof(t[0]))

void bionic_register_all_symbols(void)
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

    /* Extended symbol tables (bionic_libc_ext.c) */
    REGISTER_TABLE(fortify_symbols);
    REGISTER_TABLE(openssl_symbols);
    REGISTER_TABLE(math_ext_symbols);
    REGISTER_TABLE(stdio_ext_symbols);
    REGISTER_TABLE(wchar_symbols);
    REGISTER_TABLE(misc_ext_symbols);
}

void bionic_shim_init(void)
{
    /* Point stderr data symbol at the real CRT stderr */
    g_bionic_stderr = stderr;

    /* Initialize all subsystems */
    bionic_libc_init();
    bionic_time_init();
    bionic_pthread_init();
    bionic_io_init();
    bionic_net_init();
    elf_loader_init();

    /* Register all symbols with the ELF loader */
    bionic_register_all_symbols();

    /* Overrides that must win over the tables above (soft-float ABI
       wrappers, logging abort paths, previously missing imports). */
    bionic_register_abi_overrides();
}
