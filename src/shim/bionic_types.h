/*
 * bionic_types.h — Bionic ABI type definitions for the NT shim layer.
 * These match Android's Bionic libc struct layouts exactly so we can
 * interoperate with the ARM .so without recompilation.
 */
#ifndef BIONIC_TYPES_H
#define BIONIC_TYPES_H

#include <stdint.h>

#ifdef _MSC_VER
#pragma warning(push)
#pragma warning(disable: 4200) /* zero-sized array */
#pragma warning(disable: 4201) /* nameless struct/union */
#endif

/* ---------- ssize_t (not in MSVC CRT) ---------- */

#ifdef _MSC_VER
#ifndef _SSIZE_T_DEFINED
typedef intptr_t ssize_t;
#define _SSIZE_T_DEFINED
#endif
#endif

/* ---------- basic POSIX-like types Bionic uses ---------- */

typedef int32_t  bionic_pid_t;
typedef uint32_t bionic_uid_t;
typedef uint32_t bionic_gid_t;
typedef int32_t  bionic_clockid_t;
typedef uint32_t bionic_mode_t;
typedef int32_t  bionic_off_t;
typedef int64_t  bionic_off64_t;
typedef uint32_t bionic_dev_t;     /* low 8 minor, rest major on 32-bit */
typedef uint32_t bionic_ino_t;
typedef int32_t  bionic_nlink_t;
typedef int32_t  bionic_blksize_t;
typedef int64_t  bionic_blkcnt_t;
typedef uint32_t bionic_socklen_t;

/* ---------- time ---------- */

typedef uint32_t bionic_time_t;    /* 32-bit arm Bionic uses 32-bit time_t */

struct bionic_timespec {
    bionic_time_t tv_sec;
    long          tv_nsec;         /* 32-bit long on arm */
};

struct bionic_timeval {
    bionic_time_t tv_sec;
    long          tv_usec;
};

/* ---------- stat (arm32 bionic layout) ---------- */

struct bionic_stat {
    uint64_t              st_dev;
    uint32_t              __pad0;
    uint32_t              __st_ino;    /* old 32-bit inode */
    uint32_t              st_mode;
    int32_t               st_nlink;
    int32_t               st_uid;
    int32_t               st_gid;
    uint64_t              st_rdev;
    uint32_t              __pad3;
    int64_t               st_size;
    uint32_t              st_blksize;
    uint64_t              st_blocks;
    struct bionic_timespec st_atim;
    struct bionic_timespec st_mtim;
    struct bionic_timespec st_ctim;
    uint64_t              st_ino;      /* 64-bit inode */
};

/* ---------- dirent (arm32 bionic layout) ---------- */

struct bionic_dirent {
    uint64_t       d_ino;
    int64_t        d_off;
    unsigned short d_reclen;
    unsigned char  d_type;
    char           d_name[256];
};

#define BIONIC_DT_UNKNOWN 0
#define BIONIC_DT_DIR     4
#define BIONIC_DT_REG     8
#define BIONIC_DT_LNK     10

/* ---------- pthread types (arm32 bionic ABI) ---------- */

typedef int32_t bionic_pthread_mutex_t[1];
typedef int32_t bionic_pthread_cond_t[1];
typedef int32_t bionic_pthread_rwlock_t[10];
typedef long    bionic_pthread_mutexattr_t;
typedef long    bionic_pthread_condattr_t;
typedef int32_t bionic_pthread_key_t;
typedef int32_t bionic_pthread_once_t;
typedef long    bionic_pthread_t;

typedef struct {
    uint32_t flags;
    void    *stack_base;
    uint32_t stack_size;
    uint32_t guard_size;
    int32_t  sched_policy;
    int32_t  sched_priority;
} bionic_pthread_attr_t;

typedef struct {
    uint32_t count;
} bionic_sem_t;

/* Bionic mutex type bits are at bits 14-15 of __private[0] */
#define BIONIC_MUTEX_TYPE_MASK   0x0000C000
#define BIONIC_MUTEX_TYPE_SHIFT  14
#define BIONIC_MUTEX_NORMAL      0
#define BIONIC_MUTEX_RECURSIVE   1
#define BIONIC_MUTEX_ERRORCHECK  2

/* Bionic mutex state bits */
#define BIONIC_MUTEX_SHARED_MASK 0x00002000
#define BIONIC_MUTEX_STATE_MASK  0x00001FFF

/* ---------- signal types ---------- */

typedef unsigned long bionic_sigset_t;

struct bionic_sigaction {
    union {
        void (*bsa_handler)(int);
        void (*bsa_sigaction)(int, void*, void*);
    };
    bionic_sigset_t sa_mask;
    int             sa_flags;
    void          (*sa_restorer)(void);
};

/* ---------- socket address (matches POSIX) ---------- */

struct bionic_sockaddr {
    uint16_t sa_family;
    char     sa_data[14];
};

/* ---------- iovec ---------- */

struct bionic_iovec {
    void  *iov_base;
    uint32_t iov_len;
};

/* ---------- pollfd ---------- */

struct bionic_pollfd {
    int     fd;
    int16_t events;
    int16_t revents;
};

#define BIONIC_POLLIN   0x0001
#define BIONIC_POLLOUT  0x0004
#define BIONIC_POLLERR  0x0008
#define BIONIC_POLLHUP  0x0010
#define BIONIC_POLLNVAL 0x0020

/* ---------- Bionic CLOCK constants ---------- */

#define BIONIC_CLOCK_REALTIME           0
#define BIONIC_CLOCK_MONOTONIC          1
#define BIONIC_CLOCK_PROCESS_CPUTIME_ID 2
#define BIONIC_CLOCK_THREAD_CPUTIME_ID  3
#define BIONIC_CLOCK_MONOTONIC_RAW      4
#define BIONIC_CLOCK_REALTIME_COARSE    5
#define BIONIC_CLOCK_MONOTONIC_COARSE   6
#define BIONIC_CLOCK_BOOTTIME           7

/* ---------- errno constants (Linux values) ---------- */

#define BIONIC_EPERM        1
#define BIONIC_ENOENT       2
#define BIONIC_ESRCH        3
#define BIONIC_EINTR        4
#define BIONIC_EIO          5
#define BIONIC_ENXIO        6
#define BIONIC_E2BIG        7
#define BIONIC_ENOEXEC      8
#define BIONIC_EBADF        9
#define BIONIC_ECHILD       10
#define BIONIC_EAGAIN       11
#define BIONIC_ENOMEM       12
#define BIONIC_EACCES       13
#define BIONIC_EFAULT       14
#define BIONIC_EBUSY        16
#define BIONIC_EEXIST       17
#define BIONIC_EXDEV        18
#define BIONIC_ENODEV       19
#define BIONIC_ENOTDIR      20
#define BIONIC_EISDIR       21
#define BIONIC_EINVAL       22
#define BIONIC_ENFILE       23
#define BIONIC_EMFILE       24
#define BIONIC_ENOTTY       25
#define BIONIC_EFBIG        27
#define BIONIC_ENOSPC       28
#define BIONIC_ESPIPE       29
#define BIONIC_EROFS        30
#define BIONIC_EMLINK       31
#define BIONIC_EPIPE        32
#define BIONIC_EDOM         33
#define BIONIC_ERANGE       34
#define BIONIC_EDEADLK      35
#define BIONIC_ENAMETOOLONG 36
#define BIONIC_ENOLCK       37
#define BIONIC_ENOSYS       38
#define BIONIC_ENOTEMPTY    39
#define BIONIC_ELOOP        40
#define BIONIC_EWOULDBLOCK  BIONIC_EAGAIN
#define BIONIC_ENOTSOCK     88
#define BIONIC_EADDRINUSE   98
#define BIONIC_EADDRNOTAVAIL 99
#define BIONIC_ENETUNREACH  101
#define BIONIC_ECONNABORTED 103
#define BIONIC_ECONNRESET   104
#define BIONIC_ENOBUFS      105
#define BIONIC_EISCONN      106
#define BIONIC_ENOTCONN     107
#define BIONIC_ETIMEDOUT    110
#define BIONIC_ECONNREFUSED 111
#define BIONIC_EINPROGRESS  115
#define BIONIC_EALREADY     114
#define BIONIC_ECANCELED    125

/* ---------- fcntl constants (Linux values) ---------- */

#define BIONIC_O_RDONLY   0x0000
#define BIONIC_O_WRONLY   0x0001
#define BIONIC_O_RDWR     0x0002
#define BIONIC_O_CREAT    0x0040
#define BIONIC_O_EXCL     0x0080
#define BIONIC_O_TRUNC    0x0200
#define BIONIC_O_APPEND   0x0400
#define BIONIC_O_NONBLOCK 0x0800
#define BIONIC_O_CLOEXEC  0x80000
#define BIONIC_O_DIRECTORY 0x10000

/* ---------- mmap constants (Linux values) ---------- */

#define BIONIC_PROT_NONE    0x0
#define BIONIC_PROT_READ    0x1
#define BIONIC_PROT_WRITE   0x2
#define BIONIC_PROT_EXEC    0x4

#define BIONIC_MAP_SHARED   0x01
#define BIONIC_MAP_PRIVATE  0x02
#define BIONIC_MAP_FIXED    0x10
#define BIONIC_MAP_ANONYMOUS 0x20
#define BIONIC_MAP_ANON     BIONIC_MAP_ANONYMOUS
#define BIONIC_MAP_FAILED   ((void*)-1)

/* ---------- socket constants (Linux values) ---------- */

#define BIONIC_AF_UNSPEC    0
#define BIONIC_AF_UNIX      1
#define BIONIC_AF_INET      2
#define BIONIC_AF_INET6     10

#define BIONIC_SOCK_STREAM  1
#define BIONIC_SOCK_DGRAM   2

#define BIONIC_SOL_SOCKET   1
#define BIONIC_SO_REUSEADDR 2
#define BIONIC_SO_ERROR     4
#define BIONIC_SO_KEEPALIVE 9
#define BIONIC_SO_RCVTIMEO  20
#define BIONIC_SO_SNDTIMEO  21

#define BIONIC_IPPROTO_TCP  6
#define BIONIC_TCP_NODELAY  1

#define BIONIC_MSG_NOSIGNAL 0x4000

/* ---------- futex constants ---------- */

#define BIONIC_FUTEX_WAIT         0
#define BIONIC_FUTEX_WAKE         1
#define BIONIC_FUTEX_PRIVATE_FLAG 128
#define BIONIC_FUTEX_WAIT_PRIVATE (BIONIC_FUTEX_WAIT | BIONIC_FUTEX_PRIVATE_FLAG)
#define BIONIC_FUTEX_WAKE_PRIVATE (BIONIC_FUTEX_WAKE | BIONIC_FUTEX_PRIVATE_FLAG)

/* ---------- Android system property limits ---------- */

#define BIONIC_PROP_NAME_MAX  32
#define BIONIC_PROP_VALUE_MAX 92

#ifdef _MSC_VER
#pragma warning(pop)
#endif

#endif /* BIONIC_TYPES_H */
