#include "msvc_compat.h"
/*
 * borg_net.c — Bionic's socket calls over Winsock.
 *
 * The two agree on the shape of the calls and on little else, so what
 * crosses here is translated both ways:
 *   - address families (IPv6 is 10 there and 23 here), in the calls and
 *     inside every socket address;
 *   - option levels and names (SOL_SOCKET is 1 there and 0xffff here, and
 *     so on down the list), and the options whose values differ in shape
 *     (timeouts, linger, the pending error);
 *   - message flags, of which MSG_DONTWAIT and MSG_NOSIGNAL do not exist
 *     here;
 *   - errors, which go to the guest's errno as Linux numbers.
 *
 * A guest socket is a number from SOCK_BASE_FD up, apart from the file
 * numbers of borg_io and the event objects of borg_event; close(), read(),
 * write(), ioctl(), fcntl() and poll() on one are sorted out in
 * borg_event.c, which is also where epoll watches them.
 *
 * Until the voice engine nothing in the guest used sockets (its HTTP and
 * its gateway go through the host's modules), so this is written for what
 * a media engine does: UDP, non-blocking, a few options.
 */

#include "borg_net.h"
#include "borg_libc.h"
#include <string.h>
#include <stdio.h>

#include <winsock2.h>
#include <ws2tcpip.h>
#pragma comment(lib, "ws2_32.lib")

extern void host_log(const char *msg);
extern void borg_event_forget(int fd);

#define MAX_SOCKETS 256
#define SOCK_BASE_FD 1100

/* Linux's numbers */
#define L_AF_INET6      10
#define L_SOCK_NONBLOCK 0x800
#define L_MSG_TRUNC     0x20
#define L_MSG_DONTWAIT  0x40
#define L_MSG_WAITALL   0x100

#ifndef SIO_UDP_CONNRESET
#define SIO_UDP_CONNRESET _WSAIOW(IOC_VENDOR, 12)
#endif

typedef struct {
    SOCKET ws;
    int    in_use;
    int    family, type, protocol;      /* as the guest gave them */
    int    nonblock;
} sock_slot_t;

static sock_slot_t s_sockets[MAX_SOCKETS];
static CRITICAL_SECTION s_sock_lock;
static int s_net_ready;

static void ensure_wsa(void)
{
    if (!s_net_ready) {
        WSADATA wsa;
        WSAStartup(MAKEWORD(2, 2), &wsa);
        InitializeCriticalSectionEx(&s_sock_lock, 0, 0);
        s_net_ready = 1;
    }
}

static int alloc_slot(void)
{
    int i, got = -1;
    EnterCriticalSection(&s_sock_lock);
    for (i = 0; i < MAX_SOCKETS; i++) {
        if (!s_sockets[i].in_use) {
            memset(&s_sockets[i], 0, sizeof(s_sockets[i]));
            s_sockets[i].in_use = 1;
            s_sockets[i].ws = INVALID_SOCKET;
            got = i;
            break;
        }
    }
    LeaveCriticalSection(&s_sock_lock);
    return got;
}

static sock_slot_t *get_slot(int fd)
{
    int idx = fd - SOCK_BASE_FD;
    if (!s_net_ready || idx < 0 || idx >= MAX_SOCKETS) return NULL;
    if (!s_sockets[idx].in_use) return NULL;
    return &s_sockets[idx];
}

/* ---- errors ---- */

static int errno_of_wsa(int err)
{
    switch (err) {
    case 0:                  return 0;
    case WSAEINTR:           return 4;
    case WSAEBADF:           return 9;
    case WSAEWOULDBLOCK:     return 11;
    case WSAEACCES:          return 13;
    case WSAEFAULT:          return 14;
    case WSAEINVAL:          return 22;
    case WSAEMFILE:          return 24;
    case WSAENOTSOCK:        return 88;
    case WSAEDESTADDRREQ:    return 89;
    case WSAEMSGSIZE:        return 90;
    case WSAEPROTOTYPE:      return 91;
    case WSAENOPROTOOPT:     return 92;
    case WSAEPROTONOSUPPORT: return 93;
    case WSAESOCKTNOSUPPORT: return 94;
    case WSAEOPNOTSUPP:      return 95;
    case WSAEAFNOSUPPORT:    return 97;
    case WSAEADDRINUSE:      return 98;
    case WSAEADDRNOTAVAIL:   return 99;
    case WSAENETDOWN:        return 100;
    case WSAENETUNREACH:     return 101;
    case WSAENETRESET:       return 102;
    case WSAECONNABORTED:    return 103;
    case WSAECONNRESET:      return 104;
    case WSAENOBUFS:         return 105;
    case WSAEISCONN:         return 106;
    case WSAENOTCONN:        return 107;
    case WSAESHUTDOWN:       return 108;
    case WSAETIMEDOUT:       return 110;
    case WSAECONNREFUSED:    return 111;
    case WSAEHOSTDOWN:       return 112;
    case WSAEHOSTUNREACH:    return 113;
    case WSAEALREADY:        return 114;
    case WSAEINPROGRESS:     return 115;
    default:                 return 5;      /* EIO */
    }
}

static int fail_wsa(void)
{
    *borg___errno() = errno_of_wsa(WSAGetLastError());
    return -1;
}

static int fail(int e)
{
    *borg___errno() = e;
    return -1;
}

/* ---- addresses ---- */

static int family_in(int f)  { return f == L_AF_INET6 ? AF_INET6 : f; }
static int family_out(int f) { return f == AF_INET6 ? L_AF_INET6 : f; }

/* The guest's address as Winsock wants it; its length, 0 for none. */
static int addr_in(const void *guest, borg_socklen_t len, SOCKADDR_STORAGE *out)
{
    int n;
    memset(out, 0, sizeof(*out));
    if (!guest || len < 2) return 0;
    n = len < sizeof(*out) ? (int)len : (int)sizeof(*out);
    memcpy(out, guest, (size_t)n);
    out->ss_family = (ADDRESS_FAMILY)family_in(out->ss_family);
    return n;
}

static void addr_out(const SOCKADDR_STORAGE *in, int in_len, void *guest, borg_socklen_t *len)
{
    SOCKADDR_STORAGE tmp;
    borg_socklen_t n;
    if (!guest || !len) return;
    if (in_len < 0) in_len = 0;
    tmp = *in;
    tmp.ss_family = (ADDRESS_FAMILY)family_out(tmp.ss_family);
    n = *len < (borg_socklen_t)in_len ? *len : (borg_socklen_t)in_len;
    memcpy(guest, &tmp, n);
    *len = (borg_socklen_t)in_len;
}

static void describe_addr(const SOCKADDR_STORAGE *a, char *out, size_t cap)
{
    if (a->ss_family == AF_INET) {
        const struct sockaddr_in *in = (const struct sockaddr_in *)a;
        const unsigned char *b = (const unsigned char *)&in->sin_addr;
        snprintf(out, cap, "%u.%u.%u.%u:%u", b[0], b[1], b[2], b[3], (unsigned)ntohs(in->sin_port));
    } else if (a->ss_family == AF_INET6) {
        snprintf(out, cap, "[ipv6]:%u", (unsigned)ntohs(((const struct sockaddr_in6 *)a)->sin6_port));
    } else {
        snprintf(out, cap, "(family %d)", (int)a->ss_family);
    }
}

/* ---- what borg_event.c needs of a socket ---- */

int borg_net_is_socket(int fd)
{
    return get_slot(fd) != NULL;
}

/* The Winsock handle behind a guest socket; all ones for none. */
uintptr_t borg_net_handle(int fd)
{
    sock_slot_t *s = get_slot(fd);
    return s ? (uintptr_t)s->ws : (uintptr_t)INVALID_SOCKET;
}

int borg_net_get_nonblock(int fd)
{
    sock_slot_t *s = get_slot(fd);
    return s ? s->nonblock : 0;
}

/* on != 0, off == 0; note_only: Winsock has already made it so */
int borg_net_set_nonblock(int fd, int on, int note_only)
{
    sock_slot_t *s = get_slot(fd);
    u_long mode = on ? 1 : 0;
    if (!s) return fail(9);
    if (!note_only && ioctlsocket(s->ws, FIONBIO, &mode) == SOCKET_ERROR) return fail_wsa();
    s->nonblock = on ? 1 : 0;
    return 0;
}

int borg_net_bytes_waiting(int fd, int *out)
{
    sock_slot_t *s = get_slot(fd);
    u_long n = 0;
    if (!s) return fail(9);
    if (ioctlsocket(s->ws, FIONREAD, &n) == SOCKET_ERROR) return fail_wsa();
    if (out) *out = (int)n;
    return 0;
}

/* ---- sockets ---- */

int borg_socket(int domain, int type, int protocol)
{
    int slot, real_type = type & 0xF;
    SOCKET ws;
    char lb[120];

    ensure_wsa();
    /* unix and netlink sockets have nothing behind them here */
    if (domain != 2 && domain != L_AF_INET6) return fail(97);
    slot = alloc_slot();
    if (slot < 0) return fail(24);

    ws = socket(family_in(domain), real_type, protocol);
    if (ws == INVALID_SOCKET) {
        int e = WSAGetLastError();
        s_sockets[slot].in_use = 0;
        snprintf(lb, sizeof(lb), "[net] socket(family %d, type %d, protocol %d) refused (%d)",
                 domain, real_type, protocol, e);
        host_log(lb);
        return fail(errno_of_wsa(e));
    }
    s_sockets[slot].ws = ws;
    s_sockets[slot].family = domain;
    s_sockets[slot].type = real_type;
    s_sockets[slot].protocol = protocol;
    if (type & L_SOCK_NONBLOCK) {
        u_long mode = 1;
        ioctlsocket(ws, FIONBIO, &mode);
        s_sockets[slot].nonblock = 1;
    }
    if (real_type == SOCK_DGRAM) {
        /* Winsock alone fails the next receive on a UDP socket after a
           send was answered "port unreachable"; Linux does not. */
        BOOL off = FALSE;
        DWORD got = 0;
        WSAIoctl(ws, SIO_UDP_CONNRESET, &off, sizeof(off), NULL, 0, &got, NULL, NULL);
    }
    snprintf(lb, sizeof(lb), "[net] socket %d: %s over %s%s", SOCK_BASE_FD + slot,
             real_type == SOCK_DGRAM ? "UDP" : real_type == SOCK_STREAM ? "TCP" : "other",
             domain == 2 ? "IPv4" : "IPv6", (type & L_SOCK_NONBLOCK) ? ", non-blocking" : "");
    host_log(lb);
    return SOCK_BASE_FD + slot;
}

int borg_connect(int sockfd, const struct borg_sockaddr *addr, borg_socklen_t addrlen)
{
    sock_slot_t *s = get_slot(sockfd);
    SOCKADDR_STORAGE a;
    int n;
    char where[64], lb[120];
    if (!s) return fail(9);
    n = addr_in(addr, addrlen, &a);
    describe_addr(&a, where, sizeof(where));
    snprintf(lb, sizeof(lb), "[net] socket %d: connect to %s", sockfd, where);
    host_log(lb);
    if (connect(s->ws, (const struct sockaddr *)&a, n) == SOCKET_ERROR) {
        int e = WSAGetLastError();
        /* a connect under way, on a socket that does not wait */
        if (e == WSAEWOULDBLOCK) return fail(115);
        return fail(errno_of_wsa(e));
    }
    return 0;
}

int borg_bind(int sockfd, const struct borg_sockaddr *addr, borg_socklen_t addrlen)
{
    sock_slot_t *s = get_slot(sockfd);
    SOCKADDR_STORAGE a;
    int n;
    if (!s) return fail(9);
    n = addr_in(addr, addrlen, &a);
    if (bind(s->ws, (const struct sockaddr *)&a, n) == SOCKET_ERROR) {
        char lb[100];
        int e = WSAGetLastError();
        snprintf(lb, sizeof(lb), "[net] socket %d: bind refused (%d)", sockfd, e);
        host_log(lb);
        return fail(errno_of_wsa(e));
    }
    return 0;
}

int borg_listen(int sockfd, int backlog)
{
    sock_slot_t *s = get_slot(sockfd);
    if (!s) return fail(9);
    if (listen(s->ws, backlog) == SOCKET_ERROR) return fail_wsa();
    return 0;
}

int borg_accept(int sockfd, struct borg_sockaddr *addr, borg_socklen_t *addrlen)
{
    sock_slot_t *s = get_slot(sockfd);
    SOCKADDR_STORAGE a;
    int alen = (int)sizeof(a), slot;
    SOCKET got;
    if (!s) return fail(9);
    memset(&a, 0, sizeof(a));
    got = accept(s->ws, (struct sockaddr *)&a, &alen);
    if (got == INVALID_SOCKET) return fail_wsa();
    slot = alloc_slot();
    if (slot < 0) {
        closesocket(got);
        return fail(24);
    }
    s_sockets[slot].ws = got;
    s_sockets[slot].family = s->family;
    s_sockets[slot].type = s->type;
    s_sockets[slot].protocol = s->protocol;
    s_sockets[slot].nonblock = s->nonblock;     /* Winsock hands the mode down */
    addr_out(&a, alen, addr, addrlen);
    return SOCK_BASE_FD + slot;
}

/* ---- data ---- */

/* A receive that must not wait, on a socket that would: is there anything? */
static int nothing_to_read(sock_slot_t *s)
{
    fd_set rd;
    struct timeval none;
    none.tv_sec = 0;
    none.tv_usec = 0;
    FD_ZERO(&rd);
    FD_SET(s->ws, &rd);
    return select(0, &rd, NULL, NULL, &none) <= 0;
}

static int flags_in(int flags)
{
    int f = flags & 7;      /* MSG_OOB, MSG_PEEK and MSG_DONTROUTE are the same numbers */
    if (flags & L_MSG_WAITALL) f |= MSG_WAITALL;
    return f;
}

int borg_send(int sockfd, const void *buf, size_t len, int flags)
{
    sock_slot_t *s = get_slot(sockfd);
    int ret;
    if (!s) return fail(9);
    ret = send(s->ws, (const char *)buf, (int)len, flags_in(flags));
    if (ret == SOCKET_ERROR) return fail_wsa();
    return ret;
}

int borg_recv(int sockfd, void *buf, size_t len, int flags)
{
    return borg_recvfrom(sockfd, buf, len, flags, NULL, NULL);
}

int borg_sendto(int sockfd, const void *buf, size_t len, int flags,
                const struct borg_sockaddr *dest, borg_socklen_t addrlen)
{
    sock_slot_t *s = get_slot(sockfd);
    SOCKADDR_STORAGE a;
    int n, ret;
    if (!s) return fail(9);
    n = addr_in(dest, addrlen, &a);
    ret = sendto(s->ws, (const char *)buf, (int)len, flags_in(flags),
                 n ? (const struct sockaddr *)&a : NULL, n);
    if (ret == SOCKET_ERROR) return fail_wsa();
    return ret;
}

int borg_recvfrom(int sockfd, void *buf, size_t len, int flags,
                  struct borg_sockaddr *src, borg_socklen_t *addrlen)
{
    sock_slot_t *s = get_slot(sockfd);
    SOCKADDR_STORAGE a;
    int alen = (int)sizeof(a), ret;
    if (!s) return fail(9);
    if ((flags & L_MSG_DONTWAIT) && !s->nonblock && nothing_to_read(s)) return fail(11);
    memset(&a, 0, sizeof(a));
    ret = recvfrom(s->ws, (char *)buf, (int)len, flags_in(flags), (struct sockaddr *)&a, &alen);
    if (ret == SOCKET_ERROR) {
        /* a datagram longer than the buffer: Linux gives what fits */
        if (WSAGetLastError() != WSAEMSGSIZE) return fail_wsa();
        ret = (int)len;
    }
    if (src && addrlen) addr_out(&a, alen, src, addrlen);
    return ret;
}

#define MAX_IOV 32

static int iov_in(const struct borg_iovec *iov, uint32_t count, WSABUF *out, size_t *total)
{
    uint32_t i;
    if (count > MAX_IOV) return -1;
    *total = 0;
    for (i = 0; i < count; i++) {
        out[i].buf = (char *)iov[i].iov_base;
        out[i].len = (ULONG)iov[i].iov_len;
        *total += iov[i].iov_len;
    }
    return (int)count;
}

/* Control messages (the type of service, segment sizes) are not passed on. */
int borg_sendmsg(int sockfd, const struct borg_msghdr *msg, int flags)
{
    sock_slot_t *s = get_slot(sockfd);
    WSABUF bufs[MAX_IOV];
    SOCKADDR_STORAGE a;
    DWORD sent = 0;
    size_t total;
    int n, count;
    if (!s) return fail(9);
    if (!msg) return fail(14);
    count = iov_in(msg->msg_iov, msg->msg_iovlen, bufs, &total);
    if (count < 0) return fail(90);
    n = addr_in(msg->msg_name, msg->msg_namelen, &a);
    if (WSASendTo(s->ws, bufs, (DWORD)count, &sent, (DWORD)flags_in(flags),
                  n ? (const struct sockaddr *)&a : NULL, n, NULL, NULL) == SOCKET_ERROR)
        return fail_wsa();
    return (int)sent;
}

/* None come back either: msg_controllen is 0 on return. */
int borg_recvmsg(int sockfd, struct borg_msghdr *msg, int flags)
{
    sock_slot_t *s = get_slot(sockfd);
    WSABUF bufs[MAX_IOV];
    SOCKADDR_STORAGE a;
    DWORD got = 0, wflags = (DWORD)flags_in(flags);
    size_t total;
    int alen = (int)sizeof(a), count;
    if (!s) return fail(9);
    if (!msg) return fail(14);
    count = iov_in(msg->msg_iov, msg->msg_iovlen, bufs, &total);
    if (count < 0) return fail(90);
    if ((flags & L_MSG_DONTWAIT) && !s->nonblock && nothing_to_read(s)) return fail(11);
    memset(&a, 0, sizeof(a));
    msg->msg_flags = 0;
    if (WSARecvFrom(s->ws, bufs, (DWORD)count, &got, &wflags, (struct sockaddr *)&a, &alen, NULL, NULL) == SOCKET_ERROR) {
        if (WSAGetLastError() != WSAEMSGSIZE) return fail_wsa();
        got = (DWORD)total;
        msg->msg_flags |= L_MSG_TRUNC;
    }
    if (msg->msg_name) addr_out(&a, alen, msg->msg_name, &msg->msg_namelen);
    msg->msg_controllen = 0;
    return (int)got;
}

int borg_shutdown(int sockfd, int how)
{
    sock_slot_t *s = get_slot(sockfd);
    if (!s) return fail(9);
    if (shutdown(s->ws, how) == SOCKET_ERROR) return fail_wsa();
    return 0;
}

/* ---- options ---- */

#define OPT_NONE    0
#define OPT_PLAIN   1       /* an int here as there */
#define OPT_TIMEOUT 2       /* a timeval there, milliseconds here */
#define OPT_LINGER  3       /* two ints there, two shorts here */
#define OPT_ERROR   4       /* an error number, to translate */

static int opt_map(int level, int name, int *wl, int *wn)
{
    if (level == 1) {                   /* SOL_SOCKET */
        *wl = SOL_SOCKET;
        switch (name) {
        case 2:  *wn = SO_REUSEADDR; return OPT_PLAIN;
        case 3:  *wn = SO_TYPE;      return OPT_PLAIN;
        case 4:  *wn = SO_ERROR;     return OPT_ERROR;
        case 5:  *wn = SO_DONTROUTE; return OPT_PLAIN;
        case 6:  *wn = SO_BROADCAST; return OPT_PLAIN;
        case 7:  *wn = SO_SNDBUF;    return OPT_PLAIN;
        case 8:  *wn = SO_RCVBUF;    return OPT_PLAIN;
        case 9:  *wn = SO_KEEPALIVE; return OPT_PLAIN;
        case 10: *wn = SO_OOBINLINE; return OPT_PLAIN;
        case 13: *wn = SO_LINGER;    return OPT_LINGER;
        case 20: *wn = SO_RCVTIMEO;  return OPT_TIMEOUT;
        case 21: *wn = SO_SNDTIMEO;  return OPT_TIMEOUT;
        }
    } else if (level == 0) {            /* IPPROTO_IP */
        *wl = IPPROTO_IP;
        switch (name) {
        case 1:  *wn = IP_TOS;            return OPT_PLAIN;
        case 2:  *wn = IP_TTL;            return OPT_PLAIN;
        case 33: *wn = IP_MULTICAST_TTL;  return OPT_PLAIN;
        case 34: *wn = IP_MULTICAST_LOOP; return OPT_PLAIN;
        }
    } else if (level == 41) {           /* IPPROTO_IPV6 */
        *wl = IPPROTO_IPV6;
        switch (name) {
        case 16: *wn = IPV6_UNICAST_HOPS; return OPT_PLAIN;
        case 26: *wn = IPV6_V6ONLY;       return OPT_PLAIN;
        }
    } else if (level == 6) {            /* IPPROTO_TCP */
        *wl = IPPROTO_TCP;
        if (name == 1) { *wn = TCP_NODELAY; return OPT_PLAIN; }
    }
    return OPT_NONE;
}

static void opt_log(const char *what, int fd, int level, int name, int code)
{
    static volatile LONG s_said;
    char lb[140];
    if (s_said >= 40) return;
    InterlockedIncrement(&s_said);
    snprintf(lb, sizeof(lb), "[net] socket %d: %s level %d option %d (%d)", fd, what, level, name, code);
    host_log(lb);
}

/* An option this side does not have, or will not take, is reported set:
   none of them is one the guest can do without being told so. */
int borg_setsockopt(int sockfd, int level, int optname, const void *optval, borg_socklen_t optlen)
{
    sock_slot_t *s = get_slot(sockfd);
    int wl = 0, wn = 0, kind, ret;
    if (!s) return fail(9);
    kind = opt_map(level, optname, &wl, &wn);
    if (kind == OPT_NONE || kind == OPT_ERROR) {
        opt_log("no such option to set here:", sockfd, level, optname, 0);
        return 0;
    }
    if (kind == OPT_TIMEOUT) {
        const struct borg_timeval *tv = (const struct borg_timeval *)optval;
        DWORD ms;
        if (!tv || optlen < sizeof(*tv)) return fail(22);
        ms = (DWORD)tv->tv_sec * 1000 + (DWORD)tv->tv_usec / 1000;
        ret = setsockopt(s->ws, wl, wn, (const char *)&ms, sizeof(ms));
    } else if (kind == OPT_LINGER) {
        const int *v = (const int *)optval;
        struct linger l;
        if (!v || optlen < 8) return fail(22);
        l.l_onoff = (u_short)v[0];
        l.l_linger = (u_short)v[1];
        ret = setsockopt(s->ws, wl, wn, (const char *)&l, sizeof(l));
    } else {
        ret = setsockopt(s->ws, wl, wn, (const char *)optval, (int)optlen);
    }
    if (ret == SOCKET_ERROR) opt_log("not taken:", sockfd, level, optname, WSAGetLastError());
    return 0;
}

int borg_getsockopt(int sockfd, int level, int optname, void *optval, borg_socklen_t *optlen)
{
    sock_slot_t *s = get_slot(sockfd);
    int wl = 0, wn = 0, kind, len;
    if (!s) return fail(9);
    if (!optval || !optlen) return fail(14);
    kind = opt_map(level, optname, &wl, &wn);
    if (kind == OPT_NONE) {
        int v;
        if (level == 1 && optname == 39) v = s->family;            /* SO_DOMAIN */
        else if (level == 1 && optname == 38) v = s->protocol;     /* SO_PROTOCOL */
        else if (level == 1 && optname == 30) v = 0;               /* SO_ACCEPTCONN */
        else {
            opt_log("no such option to read here:", sockfd, level, optname, 0);
            return fail(92);
        }
        if (*optlen < sizeof(int)) return fail(22);
        *(int *)optval = v;
        *optlen = sizeof(int);
        return 0;
    }
    if (kind == OPT_TIMEOUT) {
        struct borg_timeval *tv = (struct borg_timeval *)optval;
        DWORD ms = 0;
        len = (int)sizeof(ms);
        if (*optlen < sizeof(*tv)) return fail(22);
        if (getsockopt(s->ws, wl, wn, (char *)&ms, &len) == SOCKET_ERROR) return fail_wsa();
        tv->tv_sec = ms / 1000;
        tv->tv_usec = (ms % 1000) * 1000;
        *optlen = sizeof(*tv);
        return 0;
    }
    if (kind == OPT_LINGER) {
        struct linger l;
        int *v = (int *)optval;
        len = (int)sizeof(l);
        if (*optlen < 8) return fail(22);
        if (getsockopt(s->ws, wl, wn, (char *)&l, &len) == SOCKET_ERROR) return fail_wsa();
        v[0] = l.l_onoff;
        v[1] = l.l_linger;
        *optlen = 8;
        return 0;
    }
    len = (int)*optlen;
    if (getsockopt(s->ws, wl, wn, (char *)optval, &len) == SOCKET_ERROR) return fail_wsa();
    if (kind == OPT_ERROR && len >= (int)sizeof(int)) *(int *)optval = errno_of_wsa(*(int *)optval);
    *optlen = (borg_socklen_t)len;
    return 0;
}

int borg_getsockname(int sockfd, struct borg_sockaddr *addr, borg_socklen_t *addrlen)
{
    sock_slot_t *s = get_slot(sockfd);
    SOCKADDR_STORAGE a;
    int alen = (int)sizeof(a);
    if (!s) return fail(9);
    memset(&a, 0, sizeof(a));
    if (getsockname(s->ws, (struct sockaddr *)&a, &alen) == SOCKET_ERROR) {
        /* a socket not yet bound has no name here; there it is all zeros */
        if (WSAGetLastError() != WSAEINVAL) return fail_wsa();
        memset(&a, 0, sizeof(a));
        a.ss_family = (ADDRESS_FAMILY)family_in(s->family);
        alen = s->family == L_AF_INET6 ? (int)sizeof(struct sockaddr_in6) : (int)sizeof(struct sockaddr_in);
    }
    addr_out(&a, alen, addr, addrlen);
    return 0;
}

int borg_getpeername(int sockfd, struct borg_sockaddr *addr, borg_socklen_t *addrlen)
{
    sock_slot_t *s = get_slot(sockfd);
    SOCKADDR_STORAGE a;
    int alen = (int)sizeof(a);
    if (!s) return fail(9);
    memset(&a, 0, sizeof(a));
    if (getpeername(s->ws, (struct sockaddr *)&a, &alen) == SOCKET_ERROR) return fail_wsa();
    addr_out(&a, alen, addr, addrlen);
    return 0;
}

/* Another descriptor for the same socket (dup, F_DUPFD: how a socket is
   "cloned").  The two share the Winsock socket, which is closed with the
   last of them. */
int borg_net_dup(int sockfd)
{
    sock_slot_t *s = get_slot(sockfd);
    int slot;
    char lb[80];
    if (!s) return fail(9);
    slot = alloc_slot();
    if (slot < 0) return fail(24);
    s_sockets[slot].ws = s->ws;
    s_sockets[slot].family = s->family;
    s_sockets[slot].type = s->type;
    s_sockets[slot].protocol = s->protocol;
    s_sockets[slot].nonblock = s->nonblock;
    snprintf(lb, sizeof(lb), "[net] socket %d: also known as %d", sockfd, SOCK_BASE_FD + slot);
    host_log(lb);
    return SOCK_BASE_FD + slot;
}

int borg_close_socket(int sockfd)
{
    sock_slot_t *s = get_slot(sockfd);
    int ret = 0, i, shared = 0;
    char lb[60];
    if (!s) return fail(9);
    borg_event_forget(sockfd);
    EnterCriticalSection(&s_sock_lock);
    s->in_use = 0;
    for (i = 0; i < MAX_SOCKETS; i++)
        if (s_sockets[i].in_use && s_sockets[i].ws == s->ws) shared = 1;
    LeaveCriticalSection(&s_sock_lock);
    if (!shared && closesocket(s->ws) == SOCKET_ERROR) ret = fail_wsa();
    snprintf(lb, sizeof(lb), "[net] socket %d: closed%s", sockfd, shared ? " (its socket lives on under another number)" : "");
    host_log(lb);
    return ret;
}

/* ---- names ---- */

/* The record is the same shape on both sides (Bionic keeps the BSD order
   of its last fields, as Winsock does); only the families inside differ. */
int borg_getaddrinfo(const char *node, const char *service,
                     const struct borg_addrinfo *hints, struct borg_addrinfo **res)
{
    struct addrinfo h, *got = NULL, *p;
    int r;
    ensure_wsa();
    if (hints) {
        memcpy(&h, hints, sizeof(h));
        h.ai_family = family_in(h.ai_family);
        h.ai_addrlen = 0;
        h.ai_canonname = NULL;
        h.ai_addr = NULL;
        h.ai_next = NULL;
    }
    r = getaddrinfo(node, service, hints ? &h : NULL, &got);
    if (r != 0) {
        switch (r) {
        case WSATRY_AGAIN:          return 2;   /* EAI_AGAIN */
        case WSAEINVAL:             return 3;   /* EAI_BADFLAGS */
        case WSANO_RECOVERY:        return 4;   /* EAI_FAIL */
        case WSAEAFNOSUPPORT:       return 5;   /* EAI_FAMILY */
        case WSA_NOT_ENOUGH_MEMORY: return 6;   /* EAI_MEMORY */
        case WSATYPE_NOT_FOUND:     return 9;   /* EAI_SERVICE */
        case WSAESOCKTNOSUPPORT:    return 10;  /* EAI_SOCKTYPE */
        default:                    return 8;   /* EAI_NONAME */
        }
    }
    for (p = got; p; p = p->ai_next) {
        p->ai_family = family_out(p->ai_family);
        if (p->ai_addr && p->ai_addrlen >= 2)
            p->ai_addr->sa_family = (ADDRESS_FAMILY)family_out(p->ai_addr->sa_family);
    }
    if (res) *res = (struct borg_addrinfo *)got;
    return 0;
}

void borg_freeaddrinfo(struct borg_addrinfo *res)
{
    if (res) freeaddrinfo((struct addrinfo *)res);
}

const char *borg_gai_strerror(int errcode)
{
    static char buf[64];
    snprintf(buf, sizeof(buf), "getaddrinfo error %d", errcode);
    return buf;
}

/* ---- byte order ---- */

uint32_t borg_htonl(uint32_t hostlong)  { return htonl(hostlong); }
uint16_t borg_htons(uint16_t hostshort) { return htons(hostshort); }
uint32_t borg_ntohl(uint32_t netlong)   { return ntohl(netlong); }
uint16_t borg_ntohs(uint16_t netshort)  { return ntohs(netshort); }

/* ---- addresses as text (af is the guest's number) ---- */

int borg_inet_pton(int af, const char *src, void *dst)
{
    if (af == 2) {
        unsigned int a, b, c, d;
        unsigned char *out = (unsigned char *)dst;
        char tail;
        if (sscanf(src, "%u.%u.%u.%u%c", &a, &b, &c, &d, &tail) != 4)
            return 0;
        if (a > 255 || b > 255 || c > 255 || d > 255)
            return 0;
        out[0] = (unsigned char)a;
        out[1] = (unsigned char)b;
        out[2] = (unsigned char)c;
        out[3] = (unsigned char)d;
        return 1;
    } else if (af == L_AF_INET6) {
        struct sockaddr_in6 sa6;
        INT addrlen = (INT)sizeof(sa6);
        wchar_t wsrc[64];
        int i;
        ensure_wsa();
        for (i = 0; src[i] && i < 63; i++) wsrc[i] = (wchar_t)src[i];
        wsrc[i] = 0;
        memset(&sa6, 0, sizeof(sa6));
        sa6.sin6_family = AF_INET6;
        if (WSAStringToAddressW(wsrc, AF_INET6, NULL, (struct sockaddr *)&sa6, &addrlen) == 0) {
            memcpy(dst, &sa6.sin6_addr, 16);
            return 1;
        }
        return 0;
    }
    *borg___errno() = 97;
    return -1;
}

const char *borg_inet_ntop(int af, const void *src, char *dst, borg_socklen_t size)
{
    if (af == 2) {
        const unsigned char *s = (const unsigned char *)src;
        snprintf(dst, size, "%u.%u.%u.%u", s[0], s[1], s[2], s[3]);
        return dst;
    } else if (af == L_AF_INET6) {
        struct sockaddr_in6 sa6;
        wchar_t wdst[64];
        DWORD slen = 64;
        int i;
        ensure_wsa();
        memset(&sa6, 0, sizeof(sa6));
        sa6.sin6_family = AF_INET6;
        memcpy(&sa6.sin6_addr, src, 16);
        if (WSAAddressToStringW((struct sockaddr *)&sa6, sizeof(sa6), NULL, wdst, &slen) == 0) {
            for (i = 0; wdst[i] && i < (int)size - 1; i++)
                dst[i] = (char)wdst[i];
            dst[i] = '\0';
            return dst;
        }
        return NULL;
    }
    *borg___errno() = 97;
    return NULL;
}

/* Names are resolved by the host's own networking; nothing asks here. */
struct borg_hostent *borg_gethostbyname(const char *name)
{
    (void)name;
    return NULL;
}

void borg_net_init(void)
{
    ensure_wsa();
}

void borg_net_shutdown(void)
{
    int i;
    if (!s_net_ready) return;
    for (i = 0; i < MAX_SOCKETS; i++) {
        if (s_sockets[i].in_use) {
            closesocket(s_sockets[i].ws);
            s_sockets[i].in_use = 0;
        }
    }
}
