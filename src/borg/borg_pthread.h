/*
 * borg_pthread.h — Bionic pthread → Windows threading shim.
 */
#ifndef BORG_PTHREAD_H
#define BORG_PTHREAD_H

#include "borg_types.h"

#ifdef __cplusplus
extern "C" {
#endif

/* --- mutex --- */
int borg_pthread_mutex_init(borg_pthread_mutex_t *mutex,
                              const borg_pthread_mutexattr_t *attr);
int borg_pthread_mutex_destroy(borg_pthread_mutex_t *mutex);
int borg_pthread_mutex_lock(borg_pthread_mutex_t *mutex);
int borg_pthread_mutex_trylock(borg_pthread_mutex_t *mutex);
int borg_pthread_mutex_unlock(borg_pthread_mutex_t *mutex);

int borg_pthread_mutexattr_init(borg_pthread_mutexattr_t *attr);
int borg_pthread_mutexattr_destroy(borg_pthread_mutexattr_t *attr);
int borg_pthread_mutexattr_settype(borg_pthread_mutexattr_t *attr, int type);
int borg_pthread_mutexattr_gettype(const borg_pthread_mutexattr_t *attr, int *type);

/* --- condition variable --- */
int borg_pthread_cond_init(borg_pthread_cond_t *cond,
                             const borg_pthread_condattr_t *attr);
int borg_pthread_cond_destroy(borg_pthread_cond_t *cond);
int borg_pthread_cond_wait(borg_pthread_cond_t *cond,
                             borg_pthread_mutex_t *mutex);
int borg_pthread_cond_timedwait(borg_pthread_cond_t *cond,
                                  borg_pthread_mutex_t *mutex,
                                  const struct borg_timespec *abstime);
int borg_pthread_cond_signal(borg_pthread_cond_t *cond);
int borg_pthread_cond_broadcast(borg_pthread_cond_t *cond);

int borg_pthread_condattr_init(borg_pthread_condattr_t *attr);
int borg_pthread_condattr_destroy(borg_pthread_condattr_t *attr);

/* --- rwlock --- */
int borg_pthread_rwlock_init(borg_pthread_rwlock_t *rwlock, const void *attr);
int borg_pthread_rwlock_destroy(borg_pthread_rwlock_t *rwlock);
int borg_pthread_rwlock_rdlock(borg_pthread_rwlock_t *rwlock);
int borg_pthread_rwlock_tryrdlock(borg_pthread_rwlock_t *rwlock);
int borg_pthread_rwlock_wrlock(borg_pthread_rwlock_t *rwlock);
int borg_pthread_rwlock_trywrlock(borg_pthread_rwlock_t *rwlock);
int borg_pthread_rwlock_unlock(borg_pthread_rwlock_t *rwlock);

/* --- thread --- */
int borg_pthread_create(borg_pthread_t *thread,
                          const borg_pthread_attr_t *attr,
                          void *(*start_routine)(void*),
                          void *arg);
int borg_pthread_join(borg_pthread_t thread, void **retval);
int borg_pthread_detach(borg_pthread_t thread);
borg_pthread_t borg_pthread_self(void);
int borg_pthread_equal(borg_pthread_t t1, borg_pthread_t t2);
void borg_pthread_exit(void *retval);
int borg_pthread_setname_np(borg_pthread_t thread, const char *name);
int borg_pthread_getname_np(borg_pthread_t thread, char *name, size_t len);

int borg_pthread_attr_init(borg_pthread_attr_t *attr);
int borg_pthread_attr_destroy(borg_pthread_attr_t *attr);
int borg_pthread_attr_setstacksize(borg_pthread_attr_t *attr, size_t stacksize);
int borg_pthread_attr_getstacksize(const borg_pthread_attr_t *attr, size_t *stacksize);
int borg_pthread_attr_setdetachstate(borg_pthread_attr_t *attr, int state);
int borg_pthread_attr_getdetachstate(const borg_pthread_attr_t *attr, int *state);

/* --- once --- */
int borg_pthread_once(borg_pthread_once_t *once_control,
                        void (*init_routine)(void));

/* --- TLS keys --- */
int borg_pthread_key_create(borg_pthread_key_t *key,
                              void (*destructor)(void*));
int borg_pthread_key_delete(borg_pthread_key_t key);
void *borg_pthread_getspecific(borg_pthread_key_t key);
int borg_pthread_setspecific(borg_pthread_key_t key, const void *value);

/* --- semaphore --- */
int borg_sem_init(borg_sem_t *sem, int pshared, unsigned int value);
int borg_sem_destroy(borg_sem_t *sem);
int borg_sem_wait(borg_sem_t *sem);
int borg_sem_trywait(borg_sem_t *sem);
int borg_sem_timedwait(borg_sem_t *sem, const struct borg_timespec *abs_timeout);
int borg_sem_post(borg_sem_t *sem);
int borg_sem_getvalue(borg_sem_t *sem, int *sval);

/* --- futex (Linux-specific, used internally by Bionic) --- */
int borg___futex_wait(volatile void *ftx, int val,
                        const struct borg_timespec *timeout);
int borg___futex_wake(volatile void *ftx, int count);

/* Initialize the pthread shim layer */
void borg_pthread_init(void);

#ifdef __cplusplus
}
#endif

#endif /* BORG_PTHREAD_H */
