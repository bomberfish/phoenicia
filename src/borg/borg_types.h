/*
 * borg_types.h — Bionic ABI type definitions for the NT shim layer.
 * These match Android's Bionic libc struct layouts exactly so we can
 * interoperate with the ARM .so without recompilation.
 */
#ifndef BORG_TYPES_H
#define BORG_TYPES_H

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

typedef int32_t  borg_pid_t;
typedef uint32_t borg_uid_t;
typedef uint32_t borg_gid_t;
typedef int32_t  borg_clockid_t;
typedef uint32_t borg_mode_t;
typedef int32_t  borg_off_t;
typedef int64_t  borg_off64_t;
typedef uint32_t borg_dev_t;     /* low 8 minor, rest major on 32-bit */
typedef uint32_t borg_ino_t;
typedef int32_t  borg_nlink_t;
typedef int32_t  borg_blksize_t;
typedef int64_t  borg_blkcnt_t;
typedef uint32_t borg_socklen_t;

/* ---------- time ---------- */

typedef uint32_t borg_time_t;    /* 32-bit arm Bionic uses 32-bit time_t */

struct borg_timespec {
    borg_time_t tv_sec;
    long          tv_nsec;         /* 32-bit long on arm */
};

struct borg_timeval {
    borg_time_t tv_sec;
    long          tv_usec;
};

/* ---------- stat (arm32 borg layout) ---------- */

struct borg_stat {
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
    struct borg_timespec st_atim;
    struct borg_timespec st_mtim;
    struct borg_timespec st_ctim;
    uint64_t              st_ino;      /* 64-bit inode */
};

/* ---------- dirent (arm32 borg layout) ---------- */

struct borg_dirent {
    uint64_t       d_ino;
    int64_t        d_off;
    unsigned short d_reclen;
    unsigned char  d_type;
    char           d_name[256];
};

#define BORG_DT_UNKNOWN 0
#define BORG_DT_DIR     4
#define BORG_DT_REG     8
#define BORG_DT_LNK     10

/* ---------- pthread types (arm32 borg ABI) ---------- */

typedef int32_t borg_pthread_mutex_t[1];
typedef int32_t borg_pthread_cond_t[1];
typedef int32_t borg_pthread_rwlock_t[10];
typedef long    borg_pthread_mutexattr_t;
typedef long    borg_pthread_condattr_t;
typedef int32_t borg_pthread_key_t;
typedef int32_t borg_pthread_once_t;
typedef long    borg_pthread_t;

typedef struct {
    uint32_t flags;
    void    *stack_base;
    uint32_t stack_size;
    uint32_t guard_size;
    int32_t  sched_policy;
    int32_t  sched_priority;
} borg_pthread_attr_t;

typedef struct {
    uint32_t count;
} borg_sem_t;

/* Bionic mutex type bits are at bits 14-15 of __private[0] */
#define BORG_MUTEX_TYPE_MASK   0x0000C000
#define BORG_MUTEX_TYPE_SHIFT  14
#define BORG_MUTEX_NORMAL      0
#define BORG_MUTEX_RECURSIVE   1
#define BORG_MUTEX_ERRORCHECK  2

/* Bionic mutex state bits */
#define BORG_MUTEX_SHARED_MASK 0x00002000
#define BORG_MUTEX_STATE_MASK  0x00001FFF

/* ---------- signal types ---------- */

typedef unsigned long borg_sigset_t;

struct borg_sigaction {
    union {
        void (*bsa_handler)(int);
        void (*bsa_sigaction)(int, void*, void*);
    };
    borg_sigset_t sa_mask;
    int             sa_flags;
    void          (*sa_restorer)(void);
};

/* ---------- socket address (matches POSIX) ---------- */

struct borg_sockaddr {
    uint16_t sa_family;
    char     sa_data[14];
};

/* ---------- iovec ---------- */

struct borg_iovec {
    void  *iov_base;
    uint32_t iov_len;
};

/* ---------- pollfd ---------- */

struct borg_pollfd {
    int     fd;
    int16_t events;
    int16_t revents;
};

#define BORG_POLLIN   0x0001
#define BORG_POLLOUT  0x0004
#define BORG_POLLERR  0x0008
#define BORG_POLLHUP  0x0010
#define BORG_POLLNVAL 0x0020

/* ---------- Bionic CLOCK constants ---------- */

#define BORG_CLOCK_REALTIME           0
#define BORG_CLOCK_MONOTONIC          1
#define BORG_CLOCK_PROCESS_CPUTIME_ID 2
#define BORG_CLOCK_THREAD_CPUTIME_ID  3
#define BORG_CLOCK_MONOTONIC_RAW      4
#define BORG_CLOCK_REALTIME_COARSE    5
#define BORG_CLOCK_MONOTONIC_COARSE   6
#define BORG_CLOCK_BOOTTIME           7

/* ---------- errno constants (Linux values) ---------- */

#define BORG_EPERM        1
#define BORG_ENOENT       2
#define BORG_ESRCH        3
#define BORG_EINTR        4
#define BORG_EIO          5
#define BORG_ENXIO        6
#define BORG_E2BIG        7
#define BORG_ENOEXEC      8
#define BORG_EBADF        9
#define BORG_ECHILD       10
#define BORG_EAGAIN       11
#define BORG_ENOMEM       12
#define BORG_EACCES       13
#define BORG_EFAULT       14
#define BORG_EBUSY        16
#define BORG_EEXIST       17
#define BORG_EXDEV        18
#define BORG_ENODEV       19
#define BORG_ENOTDIR      20
#define BORG_EISDIR       21
#define BORG_EINVAL       22
#define BORG_ENFILE       23
#define BORG_EMFILE       24
#define BORG_ENOTTY       25
#define BORG_EFBIG        27
#define BORG_ENOSPC       28
#define BORG_ESPIPE       29
#define BORG_EROFS        30
#define BORG_EMLINK       31
#define BORG_EPIPE        32
#define BORG_EDOM         33
#define BORG_ERANGE       34
#define BORG_EDEADLK      35
#define BORG_ENAMETOOLONG 36
#define BORG_ENOLCK       37
#define BORG_ENOSYS       38
#define BORG_ENOTEMPTY    39
#define BORG_ELOOP        40
#define BORG_EWOULDBLOCK  BORG_EAGAIN
#define BORG_ENOTSOCK     88
#define BORG_EADDRINUSE   98
#define BORG_EADDRNOTAVAIL 99
#define BORG_ENETUNREACH  101
#define BORG_ECONNABORTED 103
#define BORG_ECONNRESET   104
#define BORG_ENOBUFS      105
#define BORG_EISCONN      106
#define BORG_ENOTCONN     107
#define BORG_ETIMEDOUT    110
#define BORG_ECONNREFUSED 111
#define BORG_EINPROGRESS  115
#define BORG_EALREADY     114
#define BORG_ECANCELED    125

/* ---------- fcntl constants (Linux values) ---------- */

#define BORG_O_RDONLY   0x0000
#define BORG_O_WRONLY   0x0001
#define BORG_O_RDWR     0x0002
#define BORG_O_CREAT    0x0040
#define BORG_O_EXCL     0x0080
#define BORG_O_TRUNC    0x0200
#define BORG_O_APPEND   0x0400
#define BORG_O_NONBLOCK 0x0800
#define BORG_O_CLOEXEC  0x80000
#define BORG_O_DIRECTORY 0x10000

/* ---------- mmap constants (Linux values) ---------- */

#define BORG_PROT_NONE    0x0
#define BORG_PROT_READ    0x1
#define BORG_PROT_WRITE   0x2
#define BORG_PROT_EXEC    0x4

#define BORG_MAP_SHARED   0x01
#define BORG_MAP_PRIVATE  0x02
#define BORG_MAP_FIXED    0x10
#define BORG_MAP_ANONYMOUS 0x20
#define BORG_MAP_ANON     BORG_MAP_ANONYMOUS
#define BORG_MAP_FAILED   ((void*)-1)

/* ---------- socket constants (Linux values) ---------- */

#define BORG_AF_UNSPEC    0
#define BORG_AF_UNIX      1
#define BORG_AF_INET      2
#define BORG_AF_INET6     10

#define BORG_SOCK_STREAM  1
#define BORG_SOCK_DGRAM   2

#define BORG_SOL_SOCKET   1
#define BORG_SO_REUSEADDR 2
#define BORG_SO_ERROR     4
#define BORG_SO_KEEPALIVE 9
#define BORG_SO_RCVTIMEO  20
#define BORG_SO_SNDTIMEO  21

#define BORG_IPPROTO_TCP  6
#define BORG_TCP_NODELAY  1

#define BORG_MSG_NOSIGNAL 0x4000

/* ---------- futex constants ---------- */

#define BORG_FUTEX_WAIT         0
#define BORG_FUTEX_WAKE         1
#define BORG_FUTEX_PRIVATE_FLAG 128
#define BORG_FUTEX_WAIT_PRIVATE (BORG_FUTEX_WAIT | BORG_FUTEX_PRIVATE_FLAG)
#define BORG_FUTEX_WAKE_PRIVATE (BORG_FUTEX_WAKE | BORG_FUTEX_PRIVATE_FLAG)

/* ---------- Android system property limits ---------- */

#define BORG_PROP_NAME_MAX  32
#define BORG_PROP_VALUE_MAX 92

#ifdef _MSC_VER
#pragma warning(pop)
#endif

#endif /* BORG_TYPES_H */
