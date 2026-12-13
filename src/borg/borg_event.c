#include "msvc_compat.h"
/*
 * borg_event.c — epoll, eventfd and timerfd, and the descriptor calls that
 * have to know what kind of descriptor they were given.
 *
 * The guest's voice engine runs its network on an event loop of the usual
 * Linux make: an epoll, a UDP socket or two registered edge-triggered, an
 * eventfd to wake the loop from other threads, and timerfds.  None of the
 * three exists here.
 *
 * Three kinds of descriptor are in play, told apart by their number:
 *   files            below 1024        borg_io.c
 *   sockets          from 1100         borg_net.c
 *   event objects    from 2000         this file (epoll, eventfd, timerfd)
 * so close(), read(), write(), readv(), writev(), ioctl(), fcntl() and
 * poll() are answered here and handed on by kind.
 *
 * How an epoll waits.  It has one Win32 event.  A socket added to it is
 * tied to that event with WSAEventSelect, which also records which of
 * "readable, writable, closed" happened since they were last asked for:
 * that record is by nature what edge-triggered epoll reports, and for a
 * socket registered level-triggered the socket's present state is looked
 * at as well.  An eventfd that is written, and a timerfd that is set, set
 * the event of every epoll watching them; a timer's expiry needs no event,
 * since the wait is never longer than the time to the nearest one.
 *
 * WSAEventSelect makes a socket non-blocking for good, which is noted on
 * the socket; an event loop wants that anyway.  A socket can be tied to
 * one event only, so one socket in two epolls is watched by the later.
 *
 * Waits are in whole milliseconds, and as coarse as the phone's timer.
 */

#include "borg_net.h"
#include "borg_io.h"
#include "borg_libc.h"
#include "borg_time.h"
#include "borg_loader.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <winsock2.h>

extern void host_log(const char *msg);
extern int borg_fd_get_type(int fd);

#define EV_BASE_FD 2000
#define EV_MAX     128

#define K_FREE     0
#define K_EVENTFD  1
#define K_TIMERFD  2
#define K_EPOLL    3

/* epoll's bits */
#define EP_IN      0x0001u
#define EP_PRI     0x0002u
#define EP_OUT     0x0004u
#define EP_ERR     0x0008u
#define EP_HUP     0x0010u
#define EP_RDHUP   0x2000u
#define EP_ONESHOT (1u << 30)
#define EP_ET      (1u << 31)
#define EP_ASKABLE (EP_IN | EP_PRI | EP_OUT | EP_RDHUP)

/* poll's bits */
#define PL_IN      0x0001
#define PL_OUT     0x0004
#define PL_ERR     0x0008
#define PL_HUP     0x0010
#define PL_NVAL    0x0020
#define PL_RDNORM  0x0040
#define PL_WRNORM  0x0100

#define L_O_NONBLOCK 0x800
#define L_EAGAIN  11
#define L_EBADF   9
#define L_EINVAL  22
#define L_EEXIST  17
#define L_ENOENT  2
#define L_EPERM   1
#define L_EFAULT  14
#define L_EMFILE  24
#define L_ENOMEM  12

/* struct epoll_event as 32-bit ARM lays it out: the 64-bit member is
   aligned, so it is 16 bytes (it is packed on x86 only) */
struct guest_epoll_event {
    uint32_t events;
    uint32_t pad;
    uint64_t data;
};

struct guest_itimerspec {
    struct borg_timespec it_interval;
    struct borg_timespec it_value;
};

typedef struct {
    int      fd;            /* the descriptor it was registered by */
    int      obj;           /* for an event object, which (see s_ev); -1 for a socket */
    uint32_t events;        /* what was asked for, with the ET and ONESHOT bits */
    uint64_t data;
    uint32_t pending;       /* seen at registration, not yet reported */
    uint32_t seen;          /* the watched object's generation when last reported */
} EpItem;

typedef struct {
    int      kind;
    int      refs;          /* descriptors that name it (dup makes more than one) */
    uint32_t serial;        /* goes up when the slot is closed: a waiter notices */
    int      nonblock;
    /* eventfd */
    uint64_t count;
    int      semaphore;
    /* timerfd; times are CLOCK_MONOTONIC nanoseconds, 0 for not armed */
    int      clock;
    int64_t  next_ns, interval_ns;
    uint64_t expirations;
    /* eventfd and timerfd */
    uint32_t gen;           /* goes up each time there is more to read */
    HANDLE   readable;      /* set while a read would not wait */
    /* epoll */
    HANDLE   wake;
    EpItem  *items;
    int      n, cap;
} EvObj;

static EvObj s_ev[EV_MAX];
/* Descriptor to object: s_fd_obj[fd - EV_BASE_FD] is the object's index
   plus one, 0 for a descriptor not in use.  Several descriptors can name
   one object (dup, F_DUPFD: an event loop clones its epoll that way), and
   the object lives until the last of them is closed. */
static int s_fd_obj[EV_MAX];
static CRITICAL_SECTION s_lock;
static int s_ready;

static int fail(int e)
{
    *borg___errno() = e;
    return -1;
}

static int64_t clock_ns(int clock)
{
    struct borg_timespec ts;
    ts.tv_sec = 0;
    ts.tv_nsec = 0;
    borg_clock_gettime((borg_clockid_t)clock, &ts);
    return (int64_t)ts.tv_sec * 1000000000LL + (int64_t)ts.tv_nsec;
}

static int64_t now_ns(void) { return clock_ns(1); }

static int is_ev(int fd) { return fd >= EV_BASE_FD && fd < EV_BASE_FD + EV_MAX; }

/* with the lock held */
static EvObj *ev_get(int fd)
{
    int k;
    if (!s_ready || !is_ev(fd)) return NULL;
    k = s_fd_obj[fd - EV_BASE_FD];
    return k && s_ev[k - 1].kind != K_FREE ? &s_ev[k - 1] : NULL;
}

static int ev_index(const EvObj *o) { return (int)(o - s_ev); }

/* A descriptor not in use, to name object number obj; -1 for none.  With
   the lock held. */
static int fd_for(int obj)
{
    int i;
    for (i = 0; i < EV_MAX; i++) {
        if (!s_fd_obj[i]) {
            s_fd_obj[i] = obj + 1;
            return EV_BASE_FD + i;
        }
    }
    return -1;
}

/* A new object of that kind; its descriptor, or -1.  The slot's two Win32
   events are made once and kept for the next object in the slot, so that a
   thread still waiting on a closed object waits on something that exists. */
static int ev_new(int kind)
{
    int i, fd = -1;
    EnterCriticalSection(&s_lock);
    for (i = 0; i < EV_MAX; i++) {
        EvObj *o = &s_ev[i];
        if (o->kind != K_FREE) continue;
        if (!o->readable) o->readable = CreateEventEx(NULL, NULL, CREATE_EVENT_MANUAL_RESET, EVENT_ALL_ACCESS);
        if (!o->wake) o->wake = CreateEventEx(NULL, NULL, 0, EVENT_ALL_ACCESS);
        if (!o->readable || !o->wake) break;
        fd = fd_for(i);
        if (fd < 0) break;
        o->refs = 1;
        ResetEvent(o->readable);
        ResetEvent(o->wake);
        o->kind = kind;
        o->nonblock = 0;
        o->count = 0;
        o->semaphore = 0;
        o->clock = 1;
        o->next_ns = o->interval_ns = 0;
        o->expirations = 0;
        o->gen = 0;
        o->n = 0;
        break;
    }
    LeaveCriticalSection(&s_lock);
    return fd;
}

/* Every epoll that watches the event object looks again.  With the lock held. */
static void wake_watchers(const EvObj *o)
{
    int i, k, obj = ev_index(o);
    for (i = 0; i < EV_MAX; i++) {
        EvObj *ep = &s_ev[i];
        if (ep->kind != K_EPOLL) continue;
        for (k = 0; k < ep->n; k++) {
            if (ep->items[k].obj == obj) {
                SetEvent(ep->wake);
                break;
            }
        }
    }
}

/* A socket (by its descriptor, obj -1) or an event object (by its number)
   is going away: no epoll watches it any more.  With the lock held. */
static void forget_locked(int fd, int obj)
{
    int i, k;
    for (i = 0; i < EV_MAX; i++) {
        EvObj *ep = &s_ev[i];
        if (ep->kind != K_EPOLL) continue;
        for (k = 0; k < ep->n; k++) {
            if (obj >= 0 ? ep->items[k].obj == obj : (ep->items[k].obj < 0 && ep->items[k].fd == fd)) {
                ep->items[k] = ep->items[ep->n - 1];
                ep->n--;
                break;
            }
        }
    }
}

void borg_event_forget(int fd)
{
    if (!s_ready) return;
    EnterCriticalSection(&s_lock);
    forget_locked(fd, -1);
    LeaveCriticalSection(&s_lock);
}

/* ---- timerfd ---- */

/* What has run out by now is counted.  With the lock held. */
static void timer_update(EvObj *o, int64_t now)
{
    if (!o->next_ns || now < o->next_ns) return;
    if (o->interval_ns > 0) {
        int64_t times = 1 + (now - o->next_ns) / o->interval_ns;
        o->expirations += (uint64_t)times;
        o->next_ns += times * o->interval_ns;
    } else {
        o->expirations += 1;
        o->next_ns = 0;
    }
    o->gen++;
    SetEvent(o->readable);
}

static int64_t ts_ns(const struct borg_timespec *ts)
{
    return (int64_t)ts->tv_sec * 1000000000LL + (int64_t)ts->tv_nsec;
}

static void ns_ts(int64_t ns, struct borg_timespec *ts)
{
    if (ns < 0) ns = 0;
    ts->tv_sec = (borg_time_t)(ns / 1000000000LL);
    ts->tv_nsec = (long)(ns % 1000000000LL);
}

/* with the lock held */
static void timer_read_setting(EvObj *o, struct guest_itimerspec *out)
{
    int64_t now = now_ns();
    timer_update(o, now);
    ns_ts(o->interval_ns, &out->it_interval);
    ns_ts(o->next_ns ? (o->next_ns > now ? o->next_ns - now : 1) : 0, &out->it_value);
}

static int ev_timerfd_create(int clockid, int flags)
{
    int fd = ev_new(K_TIMERFD);
    if (fd < 0) return fail(L_EMFILE);
    EnterCriticalSection(&s_lock);
    ev_get(fd)->clock = clockid;
    ev_get(fd)->nonblock = (flags & L_O_NONBLOCK) != 0;
    LeaveCriticalSection(&s_lock);
    return fd;
}

static int ev_timerfd_settime(int fd, int flags, const struct guest_itimerspec *set, struct guest_itimerspec *old)
{
    EvObj *o;
    int64_t value, now;
    if (!set) return fail(L_EFAULT);
    EnterCriticalSection(&s_lock);
    o = ev_get(fd);
    if (!o || o->kind != K_TIMERFD) {
        LeaveCriticalSection(&s_lock);
        return fail(o ? L_EINVAL : L_EBADF);
    }
    if (old) timer_read_setting(o, old);
    value = ts_ns(&set->it_value);
    now = now_ns();
    if (value == 0) {
        o->next_ns = 0;
        o->interval_ns = 0;
    } else {
        if (flags & 1) {
            /* an absolute time on the timer's own clock; the real-time
               clocks are 0 and 8, the rest count as this one */
            int64_t there = (o->clock == 0 || o->clock == 8) ? clock_ns(0) : now;
            o->next_ns = now + (value - there);
        } else {
            o->next_ns = now + value;
        }
        if (o->next_ns <= 0) o->next_ns = 1;
        o->interval_ns = ts_ns(&set->it_interval);
    }
    o->expirations = 0;
    ResetEvent(o->readable);
    wake_watchers(o);       /* their waits were measured against the old setting */
    LeaveCriticalSection(&s_lock);
    return 0;
}

static int ev_timerfd_gettime(int fd, struct guest_itimerspec *cur)
{
    EvObj *o;
    if (!cur) return fail(L_EFAULT);
    EnterCriticalSection(&s_lock);
    o = ev_get(fd);
    if (!o || o->kind != K_TIMERFD) {
        LeaveCriticalSection(&s_lock);
        return fail(o ? L_EINVAL : L_EBADF);
    }
    timer_read_setting(o, cur);
    LeaveCriticalSection(&s_lock);
    return 0;
}

/* ---- eventfd ---- */

static int ev_eventfd(unsigned initval, int flags)
{
    int fd = ev_new(K_EVENTFD);
    EvObj *o;
    if (fd < 0) return fail(L_EMFILE);
    EnterCriticalSection(&s_lock);
    o = ev_get(fd);
    o->count = initval;
    o->semaphore = (flags & 1) != 0;
    o->nonblock = (flags & L_O_NONBLOCK) != 0;
    if (o->count) SetEvent(o->readable);
    LeaveCriticalSection(&s_lock);
    return fd;
}

/* read() of an eventfd or a timerfd: eight bytes, the count */
static int evobj_read(int fd, void *buf, unsigned count)
{
    uint32_t serial = 0;
    int first = 1;
    if (!buf || count < 8) return fail(L_EINVAL);
    for (;;) {
        EvObj *o;
        uint64_t v = 0;
        HANDLE h;
        DWORD ms = 200;
        EnterCriticalSection(&s_lock);
        o = ev_get(fd);
        if (!o || (!first && o->serial != serial)) {
            LeaveCriticalSection(&s_lock);
            return fail(L_EBADF);
        }
        first = 0;
        serial = o->serial;
        if (o->kind == K_EVENTFD && o->count > 0) {
            v = o->semaphore ? 1 : o->count;
            o->count -= v;
            if (!o->count) ResetEvent(o->readable);
        } else if (o->kind == K_TIMERFD) {
            int64_t now = now_ns();
            timer_update(o, now);
            if (o->expirations > 0) {
                v = o->expirations;
                o->expirations = 0;
                ResetEvent(o->readable);
            } else if (o->next_ns) {
                int64_t left = (o->next_ns - now + 999999) / 1000000;
                ms = left < 1 ? 1 : left > 200 ? 200 : (DWORD)left;
            }
        } else if (o->kind == K_EPOLL) {
            LeaveCriticalSection(&s_lock);
            return fail(L_EINVAL);
        }
        if (!v && o->nonblock) {
            LeaveCriticalSection(&s_lock);
            return fail(L_EAGAIN);
        }
        h = o->readable;
        LeaveCriticalSection(&s_lock);
        if (v) {
            memcpy(buf, &v, 8);
            return 8;
        }
        WaitForSingleObjectEx(h, ms, FALSE);
    }
}

/* write() of an eventfd: eight bytes, added to the count */
static int evobj_write(int fd, const void *buf, unsigned count)
{
    EvObj *o;
    uint64_t v;
    if (!buf || count < 8) return fail(L_EINVAL);
    memcpy(&v, buf, 8);
    EnterCriticalSection(&s_lock);
    o = ev_get(fd);
    if (!o || o->kind != K_EVENTFD || v == ~(uint64_t)0) {
        LeaveCriticalSection(&s_lock);
        return fail(o ? L_EINVAL : L_EBADF);
    }
    /* a count that would overflow makes a real eventfd wait or refuse; no
       waker comes near it */
    if (o->count > ~(uint64_t)0 - 1 - v) o->count = ~(uint64_t)0 - 1;
    else o->count += v;
    o->gen++;
    SetEvent(o->readable);
    wake_watchers(o);
    LeaveCriticalSection(&s_lock);
    return 8;
}

static int evobj_close(int fd)
{
    EvObj *o;
    int k;
    EnterCriticalSection(&s_lock);
    o = ev_get(fd);
    if (!o) {
        LeaveCriticalSection(&s_lock);
        return fail(L_EBADF);
    }
    s_fd_obj[fd - EV_BASE_FD] = 0;
    if (--o->refs > 0) {
        /* another descriptor still names it */
        LeaveCriticalSection(&s_lock);
        return 0;
    }
    if (o->kind == K_EPOLL) {
        for (k = 0; k < o->n; k++) {
            SOCKET ws = (SOCKET)borg_net_handle(o->items[k].fd);
            if (ws != INVALID_SOCKET) WSAEventSelect(ws, NULL, 0);
        }
        o->n = 0;
    } else {
        forget_locked(fd, ev_index(o));
    }
    o->kind = K_FREE;
    o->serial++;
    /* whoever waits on it wakes, and finds it gone */
    SetEvent(o->wake);
    SetEvent(o->readable);
    LeaveCriticalSection(&s_lock);
    return 0;
}

/* Another descriptor for the same object. */
static int evobj_dup(int fd)
{
    EvObj *o;
    int nfd = -1;
    EnterCriticalSection(&s_lock);
    o = ev_get(fd);
    if (o) {
        nfd = fd_for(ev_index(o));
        if (nfd >= 0) o->refs++;
    }
    LeaveCriticalSection(&s_lock);
    if (!o) return fail(L_EBADF);
    if (nfd < 0) return fail(L_EMFILE);
    return nfd;
}

/* ---- epoll ---- */

/* What a socket is ready for at this moment. */
static uint32_t sock_probe(SOCKET ws)
{
    fd_set r, w, e;
    struct timeval none;
    uint32_t got = 0;
    none.tv_sec = 0;
    none.tv_usec = 0;
    FD_ZERO(&r);
    FD_ZERO(&w);
    FD_ZERO(&e);
    FD_SET(ws, &r);
    FD_SET(ws, &w);
    FD_SET(ws, &e);
    if (select(0, &r, &w, &e, &none) > 0) {
        if (FD_ISSET(ws, &r)) got |= EP_IN;
        if (FD_ISSET(ws, &w)) got |= EP_OUT;
        if (FD_ISSET(ws, &e)) got |= EP_ERR;
    }
    return got;
}

static int ev_epoll_create1(int flags)
{
    int fd = ev_new(K_EPOLL);
    char lb[60];
    (void)flags;
    if (fd < 0) return fail(L_EMFILE);
    snprintf(lb, sizeof(lb), "[event] epoll %d made", fd);
    host_log(lb);
    return fd;
}

static int ev_epoll_create(int size)
{
    if (size <= 0) return fail(L_EINVAL);
    return ev_epoll_create1(0);
}

static int ev_epoll_ctl(int epfd, int op, int fd, const struct guest_epoll_event *ev)
{
    EvObj *ep, *target;
    EpItem *it = NULL;
    SOCKET ws;
    int k, is_sock;

    EnterCriticalSection(&s_lock);
    ep = ev_get(epfd);
    if (!ep || ep->kind != K_EPOLL) {
        LeaveCriticalSection(&s_lock);
        return fail(ep ? L_EINVAL : L_EBADF);
    }
    is_sock = borg_net_is_socket(fd);
    ws = is_sock ? (SOCKET)borg_net_handle(fd) : INVALID_SOCKET;
    target = ev_get(fd);
    if (!is_sock && (!target || target->kind == K_EPOLL)) {
        /* a file cannot be watched (EPERM, as on Linux); an epoll inside
           an epoll is not done */
        int e = borg_fd_get_type(fd) != 0 || target ? L_EPERM : L_EBADF;
        LeaveCriticalSection(&s_lock);
        return fail(e);
    }
    for (k = 0; k < ep->n; k++) {
        if (target ? ep->items[k].obj == ev_index(target)
                   : (ep->items[k].obj < 0 && ep->items[k].fd == fd)) {
            it = &ep->items[k];
            break;
        }
    }

    if (op == 2) {                              /* EPOLL_CTL_DEL */
        if (!it) {
            LeaveCriticalSection(&s_lock);
            return fail(L_ENOENT);
        }
        if (is_sock) WSAEventSelect(ws, NULL, 0);
        *it = ep->items[ep->n - 1];
        ep->n--;
        LeaveCriticalSection(&s_lock);
        return 0;
    }
    if ((op != 1 && op != 3) || !ev) {
        LeaveCriticalSection(&s_lock);
        return fail(ev ? L_EINVAL : L_EFAULT);
    }
    if (op == 1) {                              /* EPOLL_CTL_ADD */
        if (it) {
            LeaveCriticalSection(&s_lock);
            return fail(L_EEXIST);
        }
        if (ep->n == ep->cap) {
            int cap = ep->cap ? ep->cap * 2 : 8;
            EpItem *grown = (EpItem *)realloc(ep->items, (size_t)cap * sizeof(EpItem));
            if (!grown) {
                LeaveCriticalSection(&s_lock);
                return fail(L_ENOMEM);
            }
            ep->items = grown;
            ep->cap = cap;
        }
        it = &ep->items[ep->n++];
        it->fd = fd;
        it->obj = target ? ev_index(target) : -1;
        if (is_sock) {
            char lb[100];
            if (WSAEventSelect(ws, ep->wake, FD_READ | FD_WRITE | FD_ACCEPT | FD_CONNECT | FD_CLOSE) == SOCKET_ERROR) {
                int e = WSAGetLastError();
                ep->n--;
                LeaveCriticalSection(&s_lock);
                snprintf(lb, sizeof(lb), "[event] epoll %d: socket %d could not be watched (%d)", epfd, fd, e);
                host_log(lb);
                return fail(L_EINVAL);
            }
            borg_net_set_nonblock(fd, 1, 1);
            snprintf(lb, sizeof(lb), "[event] epoll %d watches socket %d (%s)", epfd, fd,
                     (ev->events & EP_ET) ? "edge-triggered" : "level-triggered");
            host_log(lb);
        }
    } else if (!it) {                           /* EPOLL_CTL_MOD */
        LeaveCriticalSection(&s_lock);
        return fail(L_ENOENT);
    }
    it->events = ev->events;
    it->data = ev->data;
    /* What already holds is reported once, as epoll does on registering. */
    it->pending = 0;
    if (is_sock) it->pending = sock_probe(ws);
    else if (target->kind == K_EVENTFD) it->pending = EP_OUT;
    it->seen = target ? target->gen - 1 : 0;
    SetEvent(ep->wake);
    LeaveCriticalSection(&s_lock);
    return 0;
}

/* What there is to report, into out; how many.  *next_timer is left at the
   nearest time a watched timer runs out, 0 for none.  With the lock held. */
static int ep_collect(EvObj *ep, struct guest_epoll_event *out, int max, int64_t *next_timer)
{
    int i, n = 0;
    int64_t now = now_ns();
    *next_timer = 0;
    for (i = 0; i < ep->n; i++) {
        EpItem *it = &ep->items[i];
        uint32_t got = 0, want = it->events;
        EvObj *o = it->obj >= 0 && s_ev[it->obj].kind != K_FREE ? &s_ev[it->obj] : NULL;
        if (o && o->kind == K_TIMERFD) {
            timer_update(o, now);
            if (o->next_ns && (!*next_timer || o->next_ns < *next_timer)) *next_timer = o->next_ns;
        }
        if (n >= max) continue;         /* the rest wait for the next call; timers are still looked at */
        if (o && (o->kind == K_TIMERFD || o->kind == K_EVENTFD)) {
            int more = o->kind == K_TIMERFD ? o->expirations > 0 : o->count > 0;
            if (more && (!(want & EP_ET) || it->seen != o->gen)) got |= EP_IN;
            it->seen = o->gen;
            got |= it->pending;
            it->pending = 0;
        } else if (it->obj < 0 && borg_net_is_socket(it->fd)) {
            SOCKET ws = (SOCKET)borg_net_handle(it->fd);
            WSANETWORKEVENTS ne;
            memset(&ne, 0, sizeof(ne));
            if (WSAEnumNetworkEvents(ws, NULL, &ne) == 0) {
                long ev = ne.lNetworkEvents;
                if (ev & (FD_READ | FD_ACCEPT)) got |= EP_IN;
                if (ev & FD_WRITE) got |= EP_OUT;
                if (ev & FD_CONNECT) got |= ne.iErrorCode[FD_CONNECT_BIT] ? (EP_ERR | EP_HUP) : EP_OUT;
                if (ev & FD_CLOSE) got |= EP_IN | EP_RDHUP | EP_HUP;
            }
            got |= it->pending;
            it->pending = 0;
            if (!(want & EP_ET)) got |= sock_probe(ws);
        } else {
            continue;                   /* closed behind the epoll's back */
        }
        got &= (want & EP_ASKABLE) | EP_ERR | EP_HUP;
        if (!got) continue;
        out[n].events = got;
        out[n].pad = 0;
        out[n].data = it->data;
        n++;
        if (want & EP_ONESHOT) it->events &= ~EP_ASKABLE;
    }
    return n;
}

static int ev_epoll_wait(int epfd, struct guest_epoll_event *out, int max, int timeout)
{
    EvObj *ep;
    uint32_t serial;
    HANDLE wake;
    int64_t deadline;

    if (!out || max <= 0) return fail(L_EINVAL);
    EnterCriticalSection(&s_lock);
    ep = ev_get(epfd);
    if (!ep || ep->kind != K_EPOLL) {
        LeaveCriticalSection(&s_lock);
        return fail(ep ? L_EINVAL : L_EBADF);
    }
    serial = ep->serial;
    wake = ep->wake;
    LeaveCriticalSection(&s_lock);
    deadline = timeout < 0 ? -1 : now_ns() + (int64_t)timeout * 1000000LL;

    for (;;) {
        int64_t next_timer = 0, now, until;
        DWORD ms;
        int n;
        EnterCriticalSection(&s_lock);
        if (ep->kind != K_EPOLL || ep->serial != serial) {
            LeaveCriticalSection(&s_lock);
            return fail(L_EBADF);
        }
        n = ep_collect(ep, out, max, &next_timer);
        LeaveCriticalSection(&s_lock);
        if (n > 0) return n;
        if (timeout == 0) return 0;
        now = now_ns();
        if (deadline >= 0 && now >= deadline) return 0;
        until = deadline;
        if (next_timer && (until < 0 || next_timer < until)) until = next_timer;
        /* Never longer than half a second: what a socket has to say is
           kept until it is asked, so a wake-up that went missing costs
           that much and no more. */
        if (until < 0) ms = 500;
        else if (until <= now) continue;
        else {
            int64_t left = (until - now + 999999) / 1000000;
            ms = left > 500 ? 500 : (DWORD)left;
        }
        WaitForSingleObjectEx(wake, ms, FALSE);
    }
}

static int ev_epoll_pwait(int epfd, struct guest_epoll_event *out, int max, int timeout, const void *sigmask)
{
    (void)sigmask;
    return ev_epoll_wait(epfd, out, max, timeout);
}

/* ---- poll ---- */

int borg_poll(struct borg_pollfd *fds, unsigned int nfds, int timeout)
{
    int64_t deadline = timeout < 0 ? -1 : now_ns() + (int64_t)timeout * 1000000LL;
    if (!fds && nfds) return fail(L_EFAULT);
    for (;;) {
        fd_set r, w, e;
        struct timeval none;
        unsigned i;
        int ready = 0, socks = 0, objects = 0;
        int64_t now;

        FD_ZERO(&r);
        FD_ZERO(&w);
        FD_ZERO(&e);
        EnterCriticalSection(&s_lock);
        for (i = 0; i < nfds; i++) {
            int fd = fds[i].fd;
            int want_in = fds[i].events & (PL_IN | PL_RDNORM), want_out = fds[i].events & (PL_OUT | PL_WRNORM);
            EvObj *o;
            fds[i].revents = 0;
            if (fd < 0) continue;
            if ((o = ev_get(fd)) != NULL) {
                objects++;
                if (o->kind == K_TIMERFD) timer_update(o, now_ns());
                if ((o->kind == K_EVENTFD && o->count > 0) || (o->kind == K_TIMERFD && o->expirations > 0))
                    fds[i].revents |= (int16_t)want_in;
                if (o->kind == K_EVENTFD) fds[i].revents |= (int16_t)want_out;
            } else if (borg_net_is_socket(fd)) {
                SOCKET ws = (SOCKET)borg_net_handle(fd);
                if (socks < FD_SETSIZE) {
                    if (want_in) FD_SET(ws, &r);
                    if (want_out) FD_SET(ws, &w);
                    FD_SET(ws, &e);
                    socks++;
                }
            } else if (borg_fd_get_type(fd) != 0) {
                /* a file is always ready */
                fds[i].revents = (int16_t)(want_in | want_out);
            } else {
                fds[i].revents = PL_NVAL;
            }
        }
        LeaveCriticalSection(&s_lock);

        if (socks) {
            none.tv_sec = 0;
            none.tv_usec = 0;
            if (select(0, &r, &w, &e, &none) > 0) {
                for (i = 0; i < nfds; i++) {
                    SOCKET ws;
                    if (fds[i].fd < 0 || !borg_net_is_socket(fds[i].fd)) continue;
                    ws = (SOCKET)borg_net_handle(fds[i].fd);
                    if (FD_ISSET(ws, &r)) fds[i].revents |= (int16_t)(fds[i].events & (PL_IN | PL_RDNORM));
                    if (FD_ISSET(ws, &w)) fds[i].revents |= (int16_t)(fds[i].events & (PL_OUT | PL_WRNORM));
                    if (FD_ISSET(ws, &e)) fds[i].revents |= PL_ERR;
                }
            }
        }
        for (i = 0; i < nfds; i++)
            if (fds[i].revents) ready++;
        if (ready || timeout == 0) return ready;
        now = now_ns();
        if (deadline >= 0 && now >= deadline) return 0;
        if (!socks && !objects && deadline < 0) {
            /* nothing that could ever become ready */
            Sleep(50);
            continue;
        }
        /* Nothing here is tied to an event, so the wait is a short sleep
           and another look.  The engine's loop is an epoll; this is for
           the odd poll() beside it. */
        Sleep(2);
    }
}

/* ---- the descriptor calls, by kind ---- */

static int fd_close(int fd)
{
    if (is_ev(fd)) return evobj_close(fd);
    if (borg_net_is_socket(fd)) return borg_close_socket(fd);
    return borg_close(fd);
}

static int fd_read(int fd, void *buf, unsigned int count)
{
    if (is_ev(fd)) return evobj_read(fd, buf, count);
    if (borg_net_is_socket(fd)) return borg_recv(fd, buf, count, 0);
    return borg_read(fd, buf, count);
}

static int fd_write(int fd, const void *buf, unsigned int count)
{
    if (is_ev(fd)) return evobj_write(fd, buf, count);
    if (borg_net_is_socket(fd)) return borg_send(fd, buf, count, 0);
    return borg_write(fd, buf, count);
}

static int fd_readv(int fd, struct borg_iovec *iov, int iovcnt)
{
    if (borg_net_is_socket(fd)) {
        struct borg_msghdr m;
        memset(&m, 0, sizeof(m));
        m.msg_iov = iov;
        m.msg_iovlen = (uint32_t)iovcnt;
        return borg_recvmsg(fd, &m, 0);
    }
    if (is_ev(fd)) return iovcnt > 0 ? evobj_read(fd, iov[0].iov_base, iov[0].iov_len) : fail(L_EINVAL);
    return borg_readv(fd, iov, iovcnt);
}

static int fd_writev(int fd, const struct borg_iovec *iov, int iovcnt)
{
    if (borg_net_is_socket(fd)) {
        struct borg_msghdr m;
        memset(&m, 0, sizeof(m));
        m.msg_iov = (struct borg_iovec *)iov;
        m.msg_iovlen = (uint32_t)iovcnt;
        return borg_sendmsg(fd, &m, 0);
    }
    if (is_ev(fd)) return iovcnt > 0 ? evobj_write(fd, iov[0].iov_base, iov[0].iov_len) : fail(L_EINVAL);
    return borg_writev(fd, iov, iovcnt);
}

static int ev_set_nonblock(int fd, int on)
{
    EvObj *o;
    EnterCriticalSection(&s_lock);
    o = ev_get(fd);
    if (o) o->nonblock = on != 0;
    LeaveCriticalSection(&s_lock);
    return o ? 0 : fail(L_EBADF);
}

static int fd_ioctl(int fd, unsigned long request, ...)
{
    va_list ap;
    int *arg;
    va_start(ap, request);
    arg = va_arg(ap, int *);
    va_end(ap);
    if (request == 0x5421 && arg) {             /* FIONBIO */
        if (borg_net_is_socket(fd)) return borg_net_set_nonblock(fd, *arg, 0);
        if (is_ev(fd)) return ev_set_nonblock(fd, *arg);
    }
    if (request == 0x541B && arg && borg_net_is_socket(fd))    /* FIONREAD */
        return borg_net_bytes_waiting(fd, arg);
    return borg_ioctl(fd, request, arg);
}

static int fd_fcntl(int fd, int cmd, ...)
{
    va_list ap;
    long arg;
    int sock = borg_net_is_socket(fd);
    va_start(ap, cmd);
    arg = va_arg(ap, long);
    va_end(ap);
    if (!sock && !is_ev(fd)) return borg_fcntl(fd, cmd, arg);
    switch (cmd) {
    case 1:                                     /* F_GETFD */
    case 2:                                     /* F_SETFD */
        return 0;
    case 3: {                                   /* F_GETFL */
        int nb;
        if (sock) nb = borg_net_get_nonblock(fd);
        else {
            EvObj *o;
            EnterCriticalSection(&s_lock);
            o = ev_get(fd);
            nb = o ? o->nonblock : 0;
            LeaveCriticalSection(&s_lock);
        }
        return 2 | (nb ? L_O_NONBLOCK : 0);     /* O_RDWR */
    }
    case 4:                                     /* F_SETFL */
        if (sock) return borg_net_set_nonblock(fd, (arg & L_O_NONBLOCK) != 0, 0);
        return ev_set_nonblock(fd, (arg & L_O_NONBLOCK) != 0);
    case 0:                                     /* F_DUPFD */
    case 1030:                                  /* F_DUPFD_CLOEXEC */
        return sock ? borg_net_dup(fd) : evobj_dup(fd);
    default:
        return 0;
    }
}

static int fd_dup(int fd)
{
    if (is_ev(fd)) return evobj_dup(fd);
    if (borg_net_is_socket(fd)) return borg_net_dup(fd);
    return borg_dup(fd);
}

void borg_event_init(void)
{
    if (s_ready) return;
    InitializeCriticalSectionEx(&s_lock, 0, 0);
    s_ready = 1;
}

/* These go in as single symbols, which are looked up before the tables:
   the plain close(), read() and the rest in the tables know files only. */
void borg_event_register(void)
{
    borg_event_init();
#define REG(name, fn) elf_register_symbol(name, (void *)(fn))
    REG("close", fd_close);
    REG("dup", fd_dup);
    REG("read", fd_read);
    REG("write", fd_write);
    REG("readv", fd_readv);
    REG("writev", fd_writev);
    REG("ioctl", fd_ioctl);
    REG("fcntl", fd_fcntl);
    REG("poll", borg_poll);
    REG("eventfd", ev_eventfd);
    REG("timerfd_create", ev_timerfd_create);
    REG("timerfd_settime", ev_timerfd_settime);
    REG("timerfd_gettime", ev_timerfd_gettime);
    REG("epoll_create", ev_epoll_create);
    REG("epoll_create1", ev_epoll_create1);
    REG("epoll_ctl", ev_epoll_ctl);
    REG("epoll_wait", ev_epoll_wait);
    REG("epoll_pwait", ev_epoll_pwait);
    REG("sendmsg", borg_sendmsg);
    REG("recvmsg", borg_recvmsg);
#undef REG
}
