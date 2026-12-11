#include "msvc_compat.h"
/*
 * bionic_pthread.c — Bionic pthread → Windows threading shim.
 *
 * Maps Bionic pthread types (which have different struct layouts than POSIX)
 * to Windows synchronization primitives via an indirection table.
 *
 * Target: ARM (armv7), MSVC (VS2013), Windows Phone 8.1
 */

#include "bionic_pthread.h"
#include "bionic_libc.h"

#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <stdlib.h>
#include <string.h>

/* ======================================================================
 * Internal tracking structures
 *
 * Bionic mutex/cond/rwlock are tiny inline structs (1-10 int32s).
 * We can't fit Windows objects in there, so we use a slot table:
 * the first int32 of each bionic object stores a slot index into
 * our internal arrays.
 * ====================================================================== */

#define MAX_MUTEXES    4096
#define MAX_CONDS      2048
#define MAX_RWLOCKS    1024
#define MAX_SEMS       512
#define MAX_THREADS    512
#define MAX_TLS_KEYS   256

#define SLOT_MAGIC     0x50540000  /* "PT" + 16-bit index */
#define SLOT_MASK      0xFFFF0000
#define INDEX_MASK     0x0000FFFF

/* --- Mutex internals --- */
typedef struct {
    CRITICAL_SECTION cs;
    int              type;      /* BIONIC_MUTEX_NORMAL / RECURSIVE / ERRORCHECK */
    int              in_use;
    DWORD            owner_tid; /* for errorcheck */
    int              lock_count;
} mutex_slot_t;

static mutex_slot_t g_mutexes[MAX_MUTEXES];
static CRITICAL_SECTION g_mutex_table_lock;
static int g_next_mutex = 1;  /* 0 = invalid */

static int alloc_mutex_slot(void)
{
    int idx;
    EnterCriticalSection(&g_mutex_table_lock);
    for (idx = g_next_mutex; idx < MAX_MUTEXES; idx++) {
        if (!g_mutexes[idx].in_use) {
            g_mutexes[idx].in_use = 1;
            g_next_mutex = idx + 1;
            LeaveCriticalSection(&g_mutex_table_lock);
            return idx;
        }
    }
    for (idx = 1; idx < g_next_mutex; idx++) {
        if (!g_mutexes[idx].in_use) {
            g_mutexes[idx].in_use = 1;
            g_next_mutex = idx + 1;
            LeaveCriticalSection(&g_mutex_table_lock);
            return idx;
        }
    }
    LeaveCriticalSection(&g_mutex_table_lock);
    return -1;
}

static void free_mutex_slot(int idx)
{
    EnterCriticalSection(&g_mutex_table_lock);
    g_mutexes[idx].in_use = 0;
    LeaveCriticalSection(&g_mutex_table_lock);
}

static int get_mutex_index(bionic_pthread_mutex_t *m)
{
    int32_t val = (*m)[0];
    if ((val & SLOT_MASK) == SLOT_MAGIC)
        return val & INDEX_MASK;
    return -1;
}

static int lazy_init_mutex(bionic_pthread_mutex_t *m)
{
    int type = ((*m)[0] & BIONIC_MUTEX_TYPE_MASK) >> BIONIC_MUTEX_TYPE_SHIFT;
    int idx = alloc_mutex_slot();
    if (idx < 0) return BIONIC_ENOMEM;

    InitializeCriticalSectionEx(&g_mutexes[idx].cs, 4000, 0);
    g_mutexes[idx].type = type;
    g_mutexes[idx].owner_tid = 0;
    g_mutexes[idx].lock_count = 0;

    (*m)[0] = SLOT_MAGIC | (int32_t)idx;
    return 0;
}

/* --- Condition variable internals --- */
typedef struct {
    CONDITION_VARIABLE cv;
    int                in_use;
} cond_slot_t;

static cond_slot_t g_conds[MAX_CONDS];
static CRITICAL_SECTION g_cond_table_lock;
static int g_next_cond = 1;

static int alloc_cond_slot(void)
{
    int idx;
    EnterCriticalSection(&g_cond_table_lock);
    for (idx = g_next_cond; idx < MAX_CONDS; idx++) {
        if (!g_conds[idx].in_use) {
            g_conds[idx].in_use = 1;
            g_next_cond = idx + 1;
            LeaveCriticalSection(&g_cond_table_lock);
            return idx;
        }
    }
    for (idx = 1; idx < g_next_cond; idx++) {
        if (!g_conds[idx].in_use) {
            g_conds[idx].in_use = 1;
            g_next_cond = idx + 1;
            LeaveCriticalSection(&g_cond_table_lock);
            return idx;
        }
    }
    LeaveCriticalSection(&g_cond_table_lock);
    return -1;
}

/* --- RWLock internals --- */
typedef struct {
    SRWLOCK lock;
    int     in_use;
} rwlock_slot_t;

static rwlock_slot_t g_rwlocks[MAX_RWLOCKS];
static CRITICAL_SECTION g_rwlock_table_lock;
static int g_next_rwlock = 1;

static int alloc_rwlock_slot(void)
{
    int idx;
    EnterCriticalSection(&g_rwlock_table_lock);
    for (idx = g_next_rwlock; idx < MAX_RWLOCKS; idx++) {
        if (!g_rwlocks[idx].in_use) {
            g_rwlocks[idx].in_use = 1;
            g_next_rwlock = idx + 1;
            LeaveCriticalSection(&g_rwlock_table_lock);
            return idx;
        }
    }
    LeaveCriticalSection(&g_rwlock_table_lock);
    return -1;
}

/* --- Semaphore internals --- */
typedef struct {
    HANDLE h;
    int    in_use;
} sem_slot_t;

static sem_slot_t g_sems[MAX_SEMS];
static CRITICAL_SECTION g_sem_table_lock;
static int g_next_sem = 1;

static int alloc_sem_slot(void)
{
    int idx;
    EnterCriticalSection(&g_sem_table_lock);
    for (idx = g_next_sem; idx < MAX_SEMS; idx++) {
        if (!g_sems[idx].in_use) {
            g_sems[idx].in_use = 1;
            g_next_sem = idx + 1;
            LeaveCriticalSection(&g_sem_table_lock);
            return idx;
        }
    }
    LeaveCriticalSection(&g_sem_table_lock);
    return -1;
}

/* --- Thread internals --- */
typedef struct {
    HANDLE   handle;
    DWORD    tid;
    int      in_use;
    int      detached;
    void    *retval;
    void   *(*start_routine)(void*);
    void    *arg;
} thread_slot_t;

static thread_slot_t g_threads[MAX_THREADS];
static CRITICAL_SECTION g_thread_table_lock;

/* --- TLS key internals --- */
typedef struct {
    DWORD tls_index;
    void (*destructor)(void*);
    int   in_use;
} tls_key_slot_t;

static tls_key_slot_t g_tls_keys[MAX_TLS_KEYS];
static CRITICAL_SECTION g_tls_table_lock;

/* ======================================================================
 * Mutex implementation
 * ====================================================================== */

int bionic_pthread_mutex_init(bionic_pthread_mutex_t *mutex,
                              const bionic_pthread_mutexattr_t *attr)
{
    int type = BIONIC_MUTEX_NORMAL;
    int idx;

    if (attr) type = (int)(*attr);

    idx = alloc_mutex_slot();
    if (idx < 0) return BIONIC_ENOMEM;

    InitializeCriticalSectionEx(&g_mutexes[idx].cs, 4000, 0);
    g_mutexes[idx].type = type;
    g_mutexes[idx].owner_tid = 0;
    g_mutexes[idx].lock_count = 0;

    (*mutex)[0] = SLOT_MAGIC | (int32_t)idx;
    return 0;
}

int bionic_pthread_mutex_destroy(bionic_pthread_mutex_t *mutex)
{
    int idx = get_mutex_index(mutex);
    if (idx < 0) return 0;

    DeleteCriticalSection(&g_mutexes[idx].cs);
    free_mutex_slot(idx);
    (*mutex)[0] = 0;
    return 0;
}

int bionic_pthread_mutex_lock(bionic_pthread_mutex_t *mutex)
{
    int idx = get_mutex_index(mutex);
    if (idx < 0) {
        int err = lazy_init_mutex(mutex);
        if (err) return err;
        idx = get_mutex_index(mutex);
    }

    if (g_mutexes[idx].type == BIONIC_MUTEX_ERRORCHECK) {
        if (g_mutexes[idx].owner_tid == GetCurrentThreadId())
            return BIONIC_EDEADLK;
    }

    EnterCriticalSection(&g_mutexes[idx].cs);
    g_mutexes[idx].owner_tid = GetCurrentThreadId();
    g_mutexes[idx].lock_count++;
    return 0;
}

int bionic_pthread_mutex_trylock(bionic_pthread_mutex_t *mutex)
{
    int idx = get_mutex_index(mutex);
    if (idx < 0) {
        int err = lazy_init_mutex(mutex);
        if (err) return err;
        idx = get_mutex_index(mutex);
    }

    if (!TryEnterCriticalSection(&g_mutexes[idx].cs))
        return BIONIC_EBUSY;

    if (g_mutexes[idx].type == BIONIC_MUTEX_NORMAL &&
        g_mutexes[idx].lock_count > 0) {
        LeaveCriticalSection(&g_mutexes[idx].cs);
        return BIONIC_EBUSY;
    }

    g_mutexes[idx].owner_tid = GetCurrentThreadId();
    g_mutexes[idx].lock_count++;
    return 0;
}

int bionic_pthread_mutex_unlock(bionic_pthread_mutex_t *mutex)
{
    int idx = get_mutex_index(mutex);
    if (idx < 0) return BIONIC_EINVAL;

    if (g_mutexes[idx].type == BIONIC_MUTEX_ERRORCHECK) {
        if (g_mutexes[idx].owner_tid != GetCurrentThreadId())
            return BIONIC_EPERM;
    }

    g_mutexes[idx].lock_count--;
    if (g_mutexes[idx].lock_count == 0)
        g_mutexes[idx].owner_tid = 0;
    LeaveCriticalSection(&g_mutexes[idx].cs);
    return 0;
}

int bionic_pthread_mutexattr_init(bionic_pthread_mutexattr_t *attr)
{
    *attr = BIONIC_MUTEX_NORMAL;
    return 0;
}

int bionic_pthread_mutexattr_destroy(bionic_pthread_mutexattr_t *attr)
{
    (void)attr;
    return 0;
}

int bionic_pthread_mutexattr_settype(bionic_pthread_mutexattr_t *attr, int type)
{
    *attr = (long)type;
    return 0;
}

int bionic_pthread_mutexattr_gettype(const bionic_pthread_mutexattr_t *attr, int *type)
{
    *type = (int)*attr;
    return 0;
}

/* ======================================================================
 * Condition variable implementation
 * ====================================================================== */

int bionic_pthread_cond_init(bionic_pthread_cond_t *cond,
                             const bionic_pthread_condattr_t *attr)
{
    int idx;
    (void)attr;

    idx = alloc_cond_slot();
    if (idx < 0) return BIONIC_ENOMEM;

    InitializeConditionVariable(&g_conds[idx].cv);
    (*cond)[0] = SLOT_MAGIC | (int32_t)idx;
    return 0;
}

int bionic_pthread_cond_destroy(bionic_pthread_cond_t *cond)
{
    int32_t val = (*cond)[0];
    if ((val & SLOT_MASK) == SLOT_MAGIC) {
        int idx = val & INDEX_MASK;
        EnterCriticalSection(&g_cond_table_lock);
        g_conds[idx].in_use = 0;
        LeaveCriticalSection(&g_cond_table_lock);
    }
    (*cond)[0] = 0;
    return 0;
}

int bionic_pthread_cond_wait(bionic_pthread_cond_t *cond,
                             bionic_pthread_mutex_t *mutex)
{
    int cidx, midx;
    int32_t val = (*cond)[0];

    if ((val & SLOT_MASK) != SLOT_MAGIC) {
        int err = bionic_pthread_cond_init(cond, NULL);
        if (err) return err;
        val = (*cond)[0];
    }

    cidx = val & INDEX_MASK;
    midx = get_mutex_index(mutex);
    if (midx < 0) return BIONIC_EINVAL;

    g_mutexes[midx].lock_count--;
    if (g_mutexes[midx].lock_count == 0)
        g_mutexes[midx].owner_tid = 0;

    SleepConditionVariableCS(&g_conds[cidx].cv, &g_mutexes[midx].cs, INFINITE);

    g_mutexes[midx].owner_tid = GetCurrentThreadId();
    g_mutexes[midx].lock_count++;
    return 0;
}

int bionic_pthread_cond_timedwait(bionic_pthread_cond_t *cond,
                                  bionic_pthread_mutex_t *mutex,
                                  const struct bionic_timespec *abstime)
{
    int cidx, midx;
    int32_t val = (*cond)[0];
    DWORD ms;
    BOOL ok;

    if ((val & SLOT_MASK) != SLOT_MAGIC) {
        int err = bionic_pthread_cond_init(cond, NULL);
        if (err) return err;
        val = (*cond)[0];
    }

    cidx = val & INDEX_MASK;
    midx = get_mutex_index(mutex);
    if (midx < 0) return BIONIC_EINVAL;

    /* Convert absolute time to relative ms */
    {
        FILETIME ft;
        ULARGE_INTEGER now_ticks;
        int64_t now_sec, diff_ms;

        GetSystemTimeAsFileTime(&ft);
        now_ticks.LowPart  = ft.dwLowDateTime;
        now_ticks.HighPart = ft.dwHighDateTime;
        now_sec = (int64_t)(now_ticks.QuadPart / 10000000ULL - 11644473600ULL);

        diff_ms = ((int64_t)abstime->tv_sec - now_sec) * 1000
                + (abstime->tv_nsec / 1000000);
        if (diff_ms < 0) diff_ms = 0;
        ms = (DWORD)diff_ms;
    }

    g_mutexes[midx].lock_count--;
    if (g_mutexes[midx].lock_count == 0)
        g_mutexes[midx].owner_tid = 0;

    ok = SleepConditionVariableCS(&g_conds[cidx].cv,
                                  &g_mutexes[midx].cs, ms);

    g_mutexes[midx].owner_tid = GetCurrentThreadId();
    g_mutexes[midx].lock_count++;

    if (!ok && GetLastError() == ERROR_TIMEOUT)
        return BIONIC_ETIMEDOUT;
    return 0;
}

int bionic_pthread_cond_signal(bionic_pthread_cond_t *cond)
{
    int32_t val = (*cond)[0];
    if ((val & SLOT_MASK) != SLOT_MAGIC) return 0;
    WakeConditionVariable(&g_conds[val & INDEX_MASK].cv);
    return 0;
}

int bionic_pthread_cond_broadcast(bionic_pthread_cond_t *cond)
{
    int32_t val = (*cond)[0];
    if ((val & SLOT_MASK) != SLOT_MAGIC) return 0;
    WakeAllConditionVariable(&g_conds[val & INDEX_MASK].cv);
    return 0;
}

int bionic_pthread_condattr_init(bionic_pthread_condattr_t *attr)
{
    *attr = 0;
    return 0;
}

int bionic_pthread_condattr_destroy(bionic_pthread_condattr_t *attr)
{
    (void)attr;
    return 0;
}

/* ======================================================================
 * RWLock implementation (uses SRWLOCK, available since Windows 8)
 * ====================================================================== */

int bionic_pthread_rwlock_init(bionic_pthread_rwlock_t *rwlock, const void *attr)
{
    int idx;
    (void)attr;

    idx = alloc_rwlock_slot();
    if (idx < 0) return BIONIC_ENOMEM;

    InitializeSRWLock(&g_rwlocks[idx].lock);
    (*rwlock)[0] = SLOT_MAGIC | (int32_t)idx;
    return 0;
}

int bionic_pthread_rwlock_destroy(bionic_pthread_rwlock_t *rwlock)
{
    int32_t val = (*rwlock)[0];
    if ((val & SLOT_MASK) == SLOT_MAGIC) {
        int idx = val & INDEX_MASK;
        EnterCriticalSection(&g_rwlock_table_lock);
        g_rwlocks[idx].in_use = 0;
        LeaveCriticalSection(&g_rwlock_table_lock);
    }
    (*rwlock)[0] = 0;
    return 0;
}

static int get_or_init_rwlock(bionic_pthread_rwlock_t *rwlock)
{
    int32_t val = (*rwlock)[0];
    if ((val & SLOT_MASK) != SLOT_MAGIC) {
        int err = bionic_pthread_rwlock_init(rwlock, NULL);
        if (err) return -1;
        val = (*rwlock)[0];
    }
    return val & INDEX_MASK;
}

int bionic_pthread_rwlock_rdlock(bionic_pthread_rwlock_t *rwlock)
{
    int idx = get_or_init_rwlock(rwlock);
    if (idx < 0) return BIONIC_ENOMEM;
    AcquireSRWLockShared(&g_rwlocks[idx].lock);
    return 0;
}

int bionic_pthread_rwlock_tryrdlock(bionic_pthread_rwlock_t *rwlock)
{
    int idx = get_or_init_rwlock(rwlock);
    if (idx < 0) return BIONIC_ENOMEM;
    return TryAcquireSRWLockShared(&g_rwlocks[idx].lock) ? 0 : BIONIC_EBUSY;
}

int bionic_pthread_rwlock_wrlock(bionic_pthread_rwlock_t *rwlock)
{
    int idx = get_or_init_rwlock(rwlock);
    if (idx < 0) return BIONIC_ENOMEM;
    AcquireSRWLockExclusive(&g_rwlocks[idx].lock);
    return 0;
}

int bionic_pthread_rwlock_trywrlock(bionic_pthread_rwlock_t *rwlock)
{
    int idx = get_or_init_rwlock(rwlock);
    if (idx < 0) return BIONIC_ENOMEM;
    return TryAcquireSRWLockExclusive(&g_rwlocks[idx].lock) ? 0 : BIONIC_EBUSY;
}

int bionic_pthread_rwlock_unlock(bionic_pthread_rwlock_t *rwlock)
{
    int idx;
    int32_t val = (*rwlock)[0];
    if ((val & SLOT_MASK) != SLOT_MAGIC) return BIONIC_EINVAL;
    idx = val & INDEX_MASK;

    /*
     * TODO: SRWLOCK doesn't distinguish shared vs exclusive unlock.
     * We'd need to track the lock mode per-thread to call the right one.
     * For now, try exclusive first (it's the common case for Discord).
     * A proper fix requires per-thread lock mode tracking.
     */
    ReleaseSRWLockExclusive(&g_rwlocks[idx].lock);
    return 0;
}

/* ======================================================================
 * Thread implementation
 * ====================================================================== */

static DWORD WINAPI thread_entry(LPVOID param)
{
    thread_slot_t *slot = (thread_slot_t *)param;
    slot->retval = slot->start_routine(slot->arg);
    {
        extern void host_log(const char *msg);
        char lb[96];
        snprintf(lb, sizeof(lb), "[pthread] thread tid=%u returned", (unsigned)GetCurrentThreadId());
        host_log(lb);
    }
    return 0;
}

int bionic_pthread_create(bionic_pthread_t *thread,
                          const bionic_pthread_attr_t *attr,
                          void *(*start_routine)(void*),
                          void *arg)
{
    int idx;
    SIZE_T stack_size = 0;

    if (attr && attr->stack_size > 0)
        stack_size = attr->stack_size;

    EnterCriticalSection(&g_thread_table_lock);
    for (idx = 0; idx < MAX_THREADS; idx++) {
        if (!g_threads[idx].in_use) {
            g_threads[idx].in_use = 1;
            break;
        }
    }
    LeaveCriticalSection(&g_thread_table_lock);

    if (idx >= MAX_THREADS) return BIONIC_EAGAIN;

    g_threads[idx].start_routine = start_routine;
    g_threads[idx].arg = arg;
    g_threads[idx].detached = 0;
    g_threads[idx].retval = NULL;

    /* The stack size is passed as the COMMIT size (no
       STACK_SIZE_PARAM_IS_A_RESERVATION): guest code is built for Linux and
       does not probe the stack, so a big frame would step over the guard
       page and kill the process without any exception being delivered
       (see phoenix_host_start).  Also never go below 1 MB: host shim code
       runs on these threads too. */
    if (stack_size < 1024 * 1024) stack_size = 1024 * 1024;
    g_threads[idx].handle = CreateThread(
        NULL, stack_size, thread_entry, &g_threads[idx], 0, &g_threads[idx].tid);

    if (!g_threads[idx].handle) {
        g_threads[idx].in_use = 0;
        return BIONIC_EAGAIN;
    }

    {
        extern void host_log(const char *msg);
        char lb[120];
        snprintf(lb, sizeof(lb), "[pthread] created thread #%d tid=%u start=%p stack=%uK (asked %uK)",
                 idx, (unsigned)g_threads[idx].tid, (void*)start_routine,
                 (unsigned)(stack_size >> 10), (unsigned)(attr ? attr->stack_size >> 10 : 0));
        host_log(lb);
    }
    *thread = (bionic_pthread_t)idx;
    return 0;
}

int bionic_pthread_join(bionic_pthread_t thread, void **retval)
{
    int idx = (int)thread;
    if (idx < 0 || idx >= MAX_THREADS || !g_threads[idx].in_use)
        return BIONIC_ESRCH;

    WaitForSingleObjectEx(g_threads[idx].handle, INFINITE, FALSE);

    if (retval)
        *retval = g_threads[idx].retval;

    CloseHandle(g_threads[idx].handle);
    EnterCriticalSection(&g_thread_table_lock);
    g_threads[idx].in_use = 0;
    LeaveCriticalSection(&g_thread_table_lock);
    return 0;
}

int bionic_pthread_detach(bionic_pthread_t thread)
{
    int idx = (int)thread;
    if (idx < 0 || idx >= MAX_THREADS || !g_threads[idx].in_use)
        return BIONIC_ESRCH;

    g_threads[idx].detached = 1;
    return 0;
}

bionic_pthread_t bionic_pthread_self(void)
{
    DWORD tid = GetCurrentThreadId();
    int i;
    for (i = 0; i < MAX_THREADS; i++) {
        if (g_threads[i].in_use && g_threads[i].tid == tid)
            return (bionic_pthread_t)i;
    }
    /* Main thread or external thread — return a sentinel */
    return (bionic_pthread_t)-1;
}

int bionic_pthread_equal(bionic_pthread_t t1, bionic_pthread_t t2)
{
    return t1 == t2;
}

void bionic_pthread_exit(void *retval)
{
    bionic_pthread_t self = bionic_pthread_self();
    if ((int)self >= 0 && (int)self < MAX_THREADS)
        g_threads[(int)self].retval = retval;
    ExitThread(0);
}

int bionic_pthread_setname_np(bionic_pthread_t thread, const char *name)
{
    /* TODO: SetThreadDescription is Win10+ only. Stub for WP8.1. */
    (void)thread; (void)name;
    return 0;
}

int bionic_pthread_getname_np(bionic_pthread_t thread, char *name, size_t len)
{
    (void)thread;
    if (len > 0) name[0] = '\0';
    return 0;
}

/* --- attr --- */

int bionic_pthread_attr_init(bionic_pthread_attr_t *attr)
{
    memset(attr, 0, sizeof(*attr));
    attr->stack_size = 1024 * 1024;  /* 1 MB default */
    return 0;
}

int bionic_pthread_attr_destroy(bionic_pthread_attr_t *attr)
{
    (void)attr;
    return 0;
}

int bionic_pthread_attr_setstacksize(bionic_pthread_attr_t *attr, size_t stacksize)
{
    attr->stack_size = (uint32_t)stacksize;
    return 0;
}

int bionic_pthread_attr_getstacksize(const bionic_pthread_attr_t *attr, size_t *stacksize)
{
    *stacksize = attr->stack_size;
    return 0;
}

#define BIONIC_PTHREAD_CREATE_JOINABLE 0
#define BIONIC_PTHREAD_CREATE_DETACHED 1

int bionic_pthread_attr_setdetachstate(bionic_pthread_attr_t *attr, int state)
{
    if (state == BIONIC_PTHREAD_CREATE_DETACHED)
        attr->flags |= 1;
    else
        attr->flags &= ~1u;
    return 0;
}

int bionic_pthread_attr_getdetachstate(const bionic_pthread_attr_t *attr, int *state)
{
    *state = (attr->flags & 1) ? BIONIC_PTHREAD_CREATE_DETACHED
                               : BIONIC_PTHREAD_CREATE_JOINABLE;
    return 0;
}

/* ======================================================================
 * Once
 * ====================================================================== */

static CRITICAL_SECTION g_once_lock;

int bionic_pthread_once(bionic_pthread_once_t *once_control,
                        void (*init_routine)(void))
{
    /* Bionic once: 0 = not started, 1 = done */
    if (*once_control != 0) return 0;

    EnterCriticalSection(&g_once_lock);
    if (*once_control == 0) {
        init_routine();
        *once_control = 1;
    }
    LeaveCriticalSection(&g_once_lock);
    return 0;
}

/* ======================================================================
 * TLS keys
 * ====================================================================== */

int bionic_pthread_key_create(bionic_pthread_key_t *key,
                              void (*destructor)(void*))
{
    int idx;
    EnterCriticalSection(&g_tls_table_lock);
    for (idx = 0; idx < MAX_TLS_KEYS; idx++) {
        if (!g_tls_keys[idx].in_use) {
            g_tls_keys[idx].in_use = 1;
            g_tls_keys[idx].tls_index = TlsAlloc();
            g_tls_keys[idx].destructor = destructor;
            if (g_tls_keys[idx].tls_index == TLS_OUT_OF_INDEXES) {
                g_tls_keys[idx].in_use = 0;
                LeaveCriticalSection(&g_tls_table_lock);
                return BIONIC_EAGAIN;
            }
            *key = idx;
            LeaveCriticalSection(&g_tls_table_lock);
            return 0;
        }
    }
    LeaveCriticalSection(&g_tls_table_lock);
    return BIONIC_EAGAIN;
}

int bionic_pthread_key_delete(bionic_pthread_key_t key)
{
    if (key < 0 || key >= MAX_TLS_KEYS || !g_tls_keys[key].in_use)
        return BIONIC_EINVAL;

    TlsFree(g_tls_keys[key].tls_index);

    EnterCriticalSection(&g_tls_table_lock);
    g_tls_keys[key].in_use = 0;
    LeaveCriticalSection(&g_tls_table_lock);
    return 0;
}

void *bionic_pthread_getspecific(bionic_pthread_key_t key)
{
    if (key < 0 || key >= MAX_TLS_KEYS || !g_tls_keys[key].in_use)
        return NULL;
    return TlsGetValue(g_tls_keys[key].tls_index);
}

int bionic_pthread_setspecific(bionic_pthread_key_t key, const void *value)
{
    if (key < 0 || key >= MAX_TLS_KEYS || !g_tls_keys[key].in_use)
        return BIONIC_EINVAL;
    return TlsSetValue(g_tls_keys[key].tls_index, (LPVOID)value) ? 0 : BIONIC_ENOMEM;
}

/* ======================================================================
 * Semaphore implementation
 * ====================================================================== */

int bionic_sem_init(bionic_sem_t *sem, int pshared, unsigned int value)
{
    int idx;
    (void)pshared;

    idx = alloc_sem_slot();
    if (idx < 0) return -1;

    g_sems[idx].h = CreateSemaphoreExW(NULL, (LONG)value, 0x7FFFFFFF,
                                        NULL, 0, SEMAPHORE_ALL_ACCESS);
    if (!g_sems[idx].h) {
        EnterCriticalSection(&g_sem_table_lock);
        g_sems[idx].in_use = 0;
        LeaveCriticalSection(&g_sem_table_lock);
        return -1;
    }

    sem->count = (uint32_t)(SLOT_MAGIC | idx);
    return 0;
}

int bionic_sem_destroy(bionic_sem_t *sem)
{
    uint32_t val = sem->count;
    if ((val & SLOT_MASK) == (uint32_t)SLOT_MAGIC) {
        int idx = val & INDEX_MASK;
        CloseHandle(g_sems[idx].h);
        EnterCriticalSection(&g_sem_table_lock);
        g_sems[idx].in_use = 0;
        LeaveCriticalSection(&g_sem_table_lock);
    }
    return 0;
}

int bionic_sem_wait(bionic_sem_t *sem)
{
    uint32_t val = sem->count;
    int idx;
    if ((val & SLOT_MASK) != (uint32_t)SLOT_MAGIC) return -1;
    idx = val & INDEX_MASK;

    if (WaitForSingleObjectEx(g_sems[idx].h, INFINITE, FALSE) == WAIT_OBJECT_0)
        return 0;
    return -1;
}

int bionic_sem_trywait(bionic_sem_t *sem)
{
    uint32_t val = sem->count;
    int idx;
    if ((val & SLOT_MASK) != (uint32_t)SLOT_MAGIC) return -1;
    idx = val & INDEX_MASK;

    if (WaitForSingleObjectEx(g_sems[idx].h, 0, FALSE) == WAIT_OBJECT_0)
        return 0;

    *bionic___errno() = BIONIC_EAGAIN;
    return -1;
}

int bionic_sem_timedwait(bionic_sem_t *sem,
                         const struct bionic_timespec *abs_timeout)
{
    uint32_t val = sem->count;
    int idx;
    DWORD ms;
    FILETIME ft;
    ULARGE_INTEGER now_ticks;
    int64_t now_sec, diff_ms;

    if ((val & SLOT_MASK) != (uint32_t)SLOT_MAGIC) return -1;
    idx = val & INDEX_MASK;

    GetSystemTimeAsFileTime(&ft);
    now_ticks.LowPart  = ft.dwLowDateTime;
    now_ticks.HighPart = ft.dwHighDateTime;
    now_sec = (int64_t)(now_ticks.QuadPart / 10000000ULL - 11644473600ULL);

    diff_ms = ((int64_t)abs_timeout->tv_sec - now_sec) * 1000
            + (abs_timeout->tv_nsec / 1000000);
    if (diff_ms < 0) diff_ms = 0;
    ms = (DWORD)diff_ms;

    if (WaitForSingleObjectEx(g_sems[idx].h, ms, FALSE) == WAIT_OBJECT_0)
        return 0;

    *bionic___errno() = BIONIC_ETIMEDOUT;
    return -1;
}

int bionic_sem_post(bionic_sem_t *sem)
{
    uint32_t val = sem->count;
    int idx;
    if ((val & SLOT_MASK) != (uint32_t)SLOT_MAGIC) return -1;
    idx = val & INDEX_MASK;

    return ReleaseSemaphore(g_sems[idx].h, 1, NULL) ? 0 : -1;
}

int bionic_sem_getvalue(bionic_sem_t *sem, int *sval)
{
    /* No direct way to query semaphore count on Windows */
    (void)sem;
    *sval = 0;
    return 0;
}

/* ======================================================================
 * Futex (Linux-specific, used by Bionic internally)
 * Uses WaitOnAddress (available since Windows 8 / WP8.1)
 * ====================================================================== */

int bionic___futex_wait(volatile void *ftx, int val,
                        const struct bionic_timespec *timeout)
{
    DWORD ms = INFINITE;
    BOOL ok;

    if (timeout) {
        ms = (DWORD)(timeout->tv_sec * 1000 + timeout->tv_nsec / 1000000);
    }

    ok = WaitOnAddress((volatile VOID*)ftx, &val, sizeof(int), ms);
    if (!ok) {
        if (GetLastError() == ERROR_TIMEOUT)
            return BIONIC_ETIMEDOUT;
    }
    return 0;
}

int bionic___futex_wake(volatile void *ftx, int count)
{
    if (count == 1)
        WakeByAddressSingle((PVOID)ftx);
    else
        WakeByAddressAll((PVOID)ftx);
    return 0;
}

/* ======================================================================
 * Initialization
 * ====================================================================== */

void bionic_pthread_init(void)
{
    InitializeCriticalSectionEx(&g_mutex_table_lock, 0, 0);
    InitializeCriticalSectionEx(&g_cond_table_lock, 0, 0);
    InitializeCriticalSectionEx(&g_rwlock_table_lock, 0, 0);
    InitializeCriticalSectionEx(&g_sem_table_lock, 0, 0);
    InitializeCriticalSectionEx(&g_thread_table_lock, 0, 0);
    InitializeCriticalSectionEx(&g_tls_table_lock, 0, 0);
    InitializeCriticalSectionEx(&g_once_lock, 0, 0);

    memset(g_mutexes, 0, sizeof(g_mutexes));
    memset(g_conds, 0, sizeof(g_conds));
    memset(g_rwlocks, 0, sizeof(g_rwlocks));
    memset(g_sems, 0, sizeof(g_sems));
    memset(g_threads, 0, sizeof(g_threads));
    memset(g_tls_keys, 0, sizeof(g_tls_keys));
}
