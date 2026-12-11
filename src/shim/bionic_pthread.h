/*
 * bionic_pthread.h — Bionic pthread → Windows threading shim.
 */
#ifndef BIONIC_PTHREAD_H
#define BIONIC_PTHREAD_H

#include "bionic_types.h"

#ifdef __cplusplus
extern "C" {
#endif

/* --- mutex --- */
int bionic_pthread_mutex_init(bionic_pthread_mutex_t *mutex,
                              const bionic_pthread_mutexattr_t *attr);
int bionic_pthread_mutex_destroy(bionic_pthread_mutex_t *mutex);
int bionic_pthread_mutex_lock(bionic_pthread_mutex_t *mutex);
int bionic_pthread_mutex_trylock(bionic_pthread_mutex_t *mutex);
int bionic_pthread_mutex_unlock(bionic_pthread_mutex_t *mutex);

int bionic_pthread_mutexattr_init(bionic_pthread_mutexattr_t *attr);
int bionic_pthread_mutexattr_destroy(bionic_pthread_mutexattr_t *attr);
int bionic_pthread_mutexattr_settype(bionic_pthread_mutexattr_t *attr, int type);
int bionic_pthread_mutexattr_gettype(const bionic_pthread_mutexattr_t *attr, int *type);

/* --- condition variable --- */
int bionic_pthread_cond_init(bionic_pthread_cond_t *cond,
                             const bionic_pthread_condattr_t *attr);
int bionic_pthread_cond_destroy(bionic_pthread_cond_t *cond);
int bionic_pthread_cond_wait(bionic_pthread_cond_t *cond,
                             bionic_pthread_mutex_t *mutex);
int bionic_pthread_cond_timedwait(bionic_pthread_cond_t *cond,
                                  bionic_pthread_mutex_t *mutex,
                                  const struct bionic_timespec *abstime);
int bionic_pthread_cond_signal(bionic_pthread_cond_t *cond);
int bionic_pthread_cond_broadcast(bionic_pthread_cond_t *cond);

int bionic_pthread_condattr_init(bionic_pthread_condattr_t *attr);
int bionic_pthread_condattr_destroy(bionic_pthread_condattr_t *attr);

/* --- rwlock --- */
int bionic_pthread_rwlock_init(bionic_pthread_rwlock_t *rwlock, const void *attr);
int bionic_pthread_rwlock_destroy(bionic_pthread_rwlock_t *rwlock);
int bionic_pthread_rwlock_rdlock(bionic_pthread_rwlock_t *rwlock);
int bionic_pthread_rwlock_tryrdlock(bionic_pthread_rwlock_t *rwlock);
int bionic_pthread_rwlock_wrlock(bionic_pthread_rwlock_t *rwlock);
int bionic_pthread_rwlock_trywrlock(bionic_pthread_rwlock_t *rwlock);
int bionic_pthread_rwlock_unlock(bionic_pthread_rwlock_t *rwlock);

/* --- thread --- */
int bionic_pthread_create(bionic_pthread_t *thread,
                          const bionic_pthread_attr_t *attr,
                          void *(*start_routine)(void*),
                          void *arg);
int bionic_pthread_join(bionic_pthread_t thread, void **retval);
int bionic_pthread_detach(bionic_pthread_t thread);
bionic_pthread_t bionic_pthread_self(void);
int bionic_pthread_equal(bionic_pthread_t t1, bionic_pthread_t t2);
void bionic_pthread_exit(void *retval);
int bionic_pthread_setname_np(bionic_pthread_t thread, const char *name);
int bionic_pthread_getname_np(bionic_pthread_t thread, char *name, size_t len);

int bionic_pthread_attr_init(bionic_pthread_attr_t *attr);
int bionic_pthread_attr_destroy(bionic_pthread_attr_t *attr);
int bionic_pthread_attr_setstacksize(bionic_pthread_attr_t *attr, size_t stacksize);
int bionic_pthread_attr_getstacksize(const bionic_pthread_attr_t *attr, size_t *stacksize);
int bionic_pthread_attr_setdetachstate(bionic_pthread_attr_t *attr, int state);
int bionic_pthread_attr_getdetachstate(const bionic_pthread_attr_t *attr, int *state);

/* --- once --- */
int bionic_pthread_once(bionic_pthread_once_t *once_control,
                        void (*init_routine)(void));

/* --- TLS keys --- */
int bionic_pthread_key_create(bionic_pthread_key_t *key,
                              void (*destructor)(void*));
int bionic_pthread_key_delete(bionic_pthread_key_t key);
void *bionic_pthread_getspecific(bionic_pthread_key_t key);
int bionic_pthread_setspecific(bionic_pthread_key_t key, const void *value);

/* --- semaphore --- */
int bionic_sem_init(bionic_sem_t *sem, int pshared, unsigned int value);
int bionic_sem_destroy(bionic_sem_t *sem);
int bionic_sem_wait(bionic_sem_t *sem);
int bionic_sem_trywait(bionic_sem_t *sem);
int bionic_sem_timedwait(bionic_sem_t *sem, const struct bionic_timespec *abs_timeout);
int bionic_sem_post(bionic_sem_t *sem);
int bionic_sem_getvalue(bionic_sem_t *sem, int *sval);

/* --- futex (Linux-specific, used internally by Bionic) --- */
int bionic___futex_wait(volatile void *ftx, int val,
                        const struct bionic_timespec *timeout);
int bionic___futex_wake(volatile void *ftx, int count);

/* Initialize the pthread shim layer */
void bionic_pthread_init(void);

#ifdef __cplusplus
}
#endif

#endif /* BIONIC_PTHREAD_H */
