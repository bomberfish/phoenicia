#include "msvc_compat.h"
/*
 * bionic_net.c — Bionic socket API -> Winsock2 shim.
 * Maps Linux socket fds to Winsock SOCKET handles via a translation table.
 */

#include "bionic_net.h"
#include <string.h>
#include <stdio.h>

#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
#pragma comment(lib, "ws2_32.lib")
#else
#include <sys/socket.h>
#include <netdb.h>
#include <unistd.h>
#include <errno.h>
#endif

#define MAX_SOCKETS 256
#define SOCK_BASE_FD 1000

typedef struct {
#ifdef _WIN32
    SOCKET ws;
#else
    int    ws;
#endif
    int    in_use;
} sock_slot_t;

static sock_slot_t s_sockets[MAX_SOCKETS];
static int s_wsa_initialized = 0;

static void ensure_wsa(void)
{
#ifdef _WIN32
    if (!s_wsa_initialized) {
        WSADATA wsa;
        WSAStartup(MAKEWORD(2, 2), &wsa);
        s_wsa_initialized = 1;
    }
#endif
}

static int alloc_slot(void)
{
    int i;
    for (i = 0; i < MAX_SOCKETS; i++) {
        if (!s_sockets[i].in_use) {
            s_sockets[i].in_use = 1;
            return i;
        }
    }
    return -1;
}

static sock_slot_t *get_slot(int fd)
{
    int idx = fd - SOCK_BASE_FD;
    if (idx < 0 || idx >= MAX_SOCKETS) return NULL;
    if (!s_sockets[idx].in_use) return NULL;
    return &s_sockets[idx];
}

static void set_errno_from_wsa(void)
{
#ifdef _WIN32
    int err = WSAGetLastError();
    switch (err) {
        case WSAEWOULDBLOCK:  errno = 11; break;
        case WSAEINPROGRESS:  errno = 115; break;
        case WSAECONNREFUSED: errno = 111; break;
        case WSAETIMEDOUT:    errno = 110; break;
        case WSAENETUNREACH:  errno = 101; break;
        case WSAECONNRESET:   errno = 104; break;
        case WSAENOTCONN:     errno = 107; break;
        default:              errno = err; break;
    }
#endif
}

int bionic_socket(int domain, int type, int protocol)
{
    int slot;
    int real_type;
#ifdef _WIN32
    SOCKET ws;
#else
    int ws;
#endif

    ensure_wsa();
    slot = alloc_slot();
    if (slot < 0) { errno = 24; return -1; }

    real_type = type & 0xFF;
    ws = socket(domain, real_type, protocol);
#ifdef _WIN32
    if (ws == INVALID_SOCKET) {
        s_sockets[slot].in_use = 0;
        set_errno_from_wsa();
        return -1;
    }
    if (type & 0x800) {
        u_long mode = 1;
        ioctlsocket(ws, FIONBIO, &mode);
    }
#else
    if (ws < 0) { s_sockets[slot].in_use = 0; return -1; }
#endif

    s_sockets[slot].ws = ws;
    return SOCK_BASE_FD + slot;
}

int bionic_connect(int sockfd, const struct bionic_sockaddr *addr,
                   bionic_socklen_t addrlen)
{
    sock_slot_t *s = get_slot(sockfd);
    int ret;
    if (!s) { errno = 9; return -1; }
    ret = connect(s->ws, (const struct sockaddr *)addr, (int)addrlen);
#ifdef _WIN32
    if (ret == SOCKET_ERROR) { set_errno_from_wsa(); return -1; }
#endif
    return ret;
}

int bionic_bind(int sockfd, const struct bionic_sockaddr *addr,
                bionic_socklen_t addrlen)
{
    sock_slot_t *s = get_slot(sockfd);
    int ret;
    if (!s) { errno = 9; return -1; }
    ret = bind(s->ws, (const struct sockaddr *)addr, (int)addrlen);
#ifdef _WIN32
    if (ret == SOCKET_ERROR) { set_errno_from_wsa(); return -1; }
#endif
    return ret;
}

int bionic_listen(int sockfd, int backlog)
{
    sock_slot_t *s = get_slot(sockfd);
    int ret;
    if (!s) { errno = 9; return -1; }
    ret = listen(s->ws, backlog);
#ifdef _WIN32
    if (ret == SOCKET_ERROR) { set_errno_from_wsa(); return -1; }
#endif
    return ret;
}

int bionic_accept(int sockfd, struct bionic_sockaddr *addr,
                  bionic_socklen_t *addrlen)
{
    sock_slot_t *s = get_slot(sockfd);
    int slot, ret;
#ifdef _WIN32
    SOCKET new_ws;
#else
    int new_ws;
#endif
    if (!s) { errno = 9; return -1; }

    new_ws = accept(s->ws, (struct sockaddr *)addr, (int *)addrlen);
#ifdef _WIN32
    if (new_ws == INVALID_SOCKET) { set_errno_from_wsa(); return -1; }
#else
    if (new_ws < 0) return -1;
#endif

    slot = alloc_slot();
    if (slot < 0) {
#ifdef _WIN32
        closesocket(new_ws);
#else
        close(new_ws);
#endif
        errno = 24;
        return -1;
    }
    s_sockets[slot].ws = new_ws;
    return SOCK_BASE_FD + slot;
}

int bionic_send(int sockfd, const void *buf, size_t len, int flags)
{
    sock_slot_t *s = get_slot(sockfd);
    int ret;
    if (!s) { errno = 9; return -1; }
    ret = send(s->ws, (const char *)buf, (int)len, flags);
#ifdef _WIN32
    if (ret == SOCKET_ERROR) { set_errno_from_wsa(); return -1; }
#endif
    return ret;
}

int bionic_recv(int sockfd, void *buf, size_t len, int flags)
{
    sock_slot_t *s = get_slot(sockfd);
    int ret;
    if (!s) { errno = 9; return -1; }
    ret = recv(s->ws, (char *)buf, (int)len, flags);
#ifdef _WIN32
    if (ret == SOCKET_ERROR) { set_errno_from_wsa(); return -1; }
#endif
    return ret;
}

int bionic_sendto(int sockfd, const void *buf, size_t len, int flags,
                  const struct bionic_sockaddr *dest, bionic_socklen_t addrlen)
{
    sock_slot_t *s = get_slot(sockfd);
    int ret;
    if (!s) { errno = 9; return -1; }
    ret = sendto(s->ws, (const char *)buf, (int)len, flags,
                 (const struct sockaddr *)dest, (int)addrlen);
#ifdef _WIN32
    if (ret == SOCKET_ERROR) { set_errno_from_wsa(); return -1; }
#endif
    return ret;
}

int bionic_recvfrom(int sockfd, void *buf, size_t len, int flags,
                    struct bionic_sockaddr *src, bionic_socklen_t *addrlen)
{
    sock_slot_t *s = get_slot(sockfd);
    int ret;
    if (!s) { errno = 9; return -1; }
    ret = recvfrom(s->ws, (char *)buf, (int)len, flags,
                   (struct sockaddr *)src, (int *)addrlen);
#ifdef _WIN32
    if (ret == SOCKET_ERROR) { set_errno_from_wsa(); return -1; }
#endif
    return ret;
}

int bionic_shutdown(int sockfd, int how)
{
    sock_slot_t *s = get_slot(sockfd);
    int ret;
    if (!s) { errno = 9; return -1; }
    ret = shutdown(s->ws, how);
#ifdef _WIN32
    if (ret == SOCKET_ERROR) { set_errno_from_wsa(); return -1; }
#endif
    return ret;
}

int bionic_setsockopt(int sockfd, int level, int optname,
                      const void *optval, bionic_socklen_t optlen)
{
    sock_slot_t *s = get_slot(sockfd);
    int ret;
    if (!s) { errno = 9; return -1; }
    ret = setsockopt(s->ws, level, optname, (const char *)optval, (int)optlen);
#ifdef _WIN32
    if (ret == SOCKET_ERROR) { set_errno_from_wsa(); return -1; }
#endif
    return ret;
}

int bionic_getsockopt(int sockfd, int level, int optname,
                      void *optval, bionic_socklen_t *optlen)
{
    sock_slot_t *s = get_slot(sockfd);
    int ret;
    if (!s) { errno = 9; return -1; }
    ret = getsockopt(s->ws, level, optname, (char *)optval, (int *)optlen);
#ifdef _WIN32
    if (ret == SOCKET_ERROR) { set_errno_from_wsa(); return -1; }
#endif
    return ret;
}

int bionic_getsockname(int sockfd, struct bionic_sockaddr *addr,
                       bionic_socklen_t *addrlen)
{
    sock_slot_t *s = get_slot(sockfd);
    int ret;
    if (!s) { errno = 9; return -1; }
    ret = getsockname(s->ws, (struct sockaddr *)addr, (int *)addrlen);
#ifdef _WIN32
    if (ret == SOCKET_ERROR) { set_errno_from_wsa(); return -1; }
#endif
    return ret;
}

int bionic_getpeername(int sockfd, struct bionic_sockaddr *addr,
                       bionic_socklen_t *addrlen)
{
    sock_slot_t *s = get_slot(sockfd);
    int ret;
    if (!s) { errno = 9; return -1; }
    ret = getpeername(s->ws, (struct sockaddr *)addr, (int *)addrlen);
#ifdef _WIN32
    if (ret == SOCKET_ERROR) { set_errno_from_wsa(); return -1; }
#endif
    return ret;
}

int bionic_close_socket(int sockfd)
{
    sock_slot_t *s = get_slot(sockfd);
    int ret = 0;
    if (!s) { errno = 9; return -1; }
#ifdef _WIN32
    ret = closesocket(s->ws);
    if (ret == SOCKET_ERROR) { set_errno_from_wsa(); ret = -1; }
#else
    ret = close(s->ws);
#endif
    s->in_use = 0;
    return ret;
}

int bionic_getaddrinfo(const char *node, const char *service,
                       const struct bionic_addrinfo *hints,
                       struct bionic_addrinfo **res)
{
    ensure_wsa();
    return getaddrinfo(node, service,
                       (const struct addrinfo *)hints,
                       (struct addrinfo **)res);
}

void bionic_freeaddrinfo(struct bionic_addrinfo *res)
{
    freeaddrinfo((struct addrinfo *)res);
}

const char *bionic_gai_strerror(int errcode)
{
#ifdef _WIN32
    static char buf[128];
    snprintf(buf, sizeof(buf), "getaddrinfo error %d", errcode);
    return buf;
#else
    return gai_strerror(errcode);
#endif
}

int bionic_poll(struct bionic_pollfd *fds, int nfds, int timeout)
{
#ifdef _WIN32
    WSAPOLLFD *wfds;
    int i, ret;
    if (nfds <= 0) return 0;
    wfds = (WSAPOLLFD *)malloc(nfds * sizeof(WSAPOLLFD));
    if (!wfds) { errno = 12; return -1; }
    for (i = 0; i < nfds; i++) {
        sock_slot_t *s = get_slot(fds[i].fd);
        wfds[i].fd = s ? s->ws : INVALID_SOCKET;
        wfds[i].events = fds[i].events;
        wfds[i].revents = 0;
    }
    ret = WSAPoll(wfds, nfds, timeout);
    if (ret == SOCKET_ERROR) { free(wfds); set_errno_from_wsa(); return -1; }
    for (i = 0; i < nfds; i++) fds[i].revents = (short)wfds[i].revents;
    free(wfds);
    return ret;
#else
    return poll((struct pollfd *)fds, nfds, timeout);
#endif
}

/* ======================================================================
 * Byte-order functions
 * ====================================================================== */

uint32_t bionic_htonl(uint32_t hostlong)
{
#ifdef _WIN32
    return htonl(hostlong);
#else
    return htonl(hostlong);
#endif
}

uint16_t bionic_htons(uint16_t hostshort)
{
#ifdef _WIN32
    return htons(hostshort);
#else
    return htons(hostshort);
#endif
}

uint32_t bionic_ntohl(uint32_t netlong)
{
#ifdef _WIN32
    return ntohl(netlong);
#else
    return ntohl(netlong);
#endif
}

uint16_t bionic_ntohs(uint16_t netshort)
{
#ifdef _WIN32
    return ntohs(netshort);
#else
    return ntohs(netshort);
#endif
}

/* ======================================================================
 * Address conversion
 * ====================================================================== */

int bionic_inet_pton(int af, const char *src, void *dst)
{
#ifdef _WIN32
    if (af == AF_INET) {
        unsigned int a, b, c, d;
        unsigned char *out = (unsigned char *)dst;
        if (sscanf(src, "%u.%u.%u.%u", &a, &b, &c, &d) != 4)
            return 0;
        if (a > 255 || b > 255 || c > 255 || d > 255)
            return 0;
        out[0] = (unsigned char)a;
        out[1] = (unsigned char)b;
        out[2] = (unsigned char)c;
        out[3] = (unsigned char)d;
        return 1;
    } else if (af == AF_INET6) {
        struct sockaddr_in6 sa6;
        INT addrlen = (INT)sizeof(sa6);
        wchar_t wsrc[64];
        int i;
        for (i = 0; src[i] && i < 63; i++) wsrc[i] = (wchar_t)src[i];
        wsrc[i] = 0;
        memset(&sa6, 0, sizeof(sa6));
        sa6.sin6_family = AF_INET6;
        if (WSAStringToAddressW(wsrc, AF_INET6, NULL,
                                (struct sockaddr *)&sa6, &addrlen) == 0) {
            memcpy(dst, &sa6.sin6_addr, 16);
            return 1;
        }
        return 0;
    }
    return -1;
#else
    return inet_pton(af, src, dst);
#endif
}

const char *bionic_inet_ntop(int af, const void *src, char *dst, bionic_socklen_t size)
{
#ifdef _WIN32
    if (af == AF_INET) {
        const unsigned char *s = (const unsigned char *)src;
        snprintf(dst, size, "%u.%u.%u.%u", s[0], s[1], s[2], s[3]);
        return dst;
    } else if (af == AF_INET6) {
        struct sockaddr_in6 sa6;
        DWORD slen = (DWORD)size;
        wchar_t wdst[64];
        int i;
        memset(&sa6, 0, sizeof(sa6));
        sa6.sin6_family = AF_INET6;
        memcpy(&sa6.sin6_addr, src, 16);
        if (WSAAddressToStringW((struct sockaddr *)&sa6, sizeof(sa6),
                                NULL, wdst, &slen) == 0) {
            for (i = 0; wdst[i] && i < (int)size - 1; i++)
                dst[i] = (char)wdst[i];
            dst[i] = '\0';
            return dst;
        }
        return NULL;
    }
    return NULL;
#else
    return inet_ntop(af, src, dst, size);
#endif
}

/* ======================================================================
 * gethostbyname (stub — real resolution done by host networking module)
 * ====================================================================== */

struct bionic_hostent *bionic_gethostbyname(const char *name)
{
    (void)name;
    return NULL;
}

void bionic_net_init(void)
{
    ensure_wsa();
    memset(s_sockets, 0, sizeof(s_sockets));
}

void bionic_net_shutdown(void)
{
    int i;
    for (i = 0; i < MAX_SOCKETS; i++) {
        if (s_sockets[i].in_use) {
#ifdef _WIN32
            closesocket(s_sockets[i].ws);
#else
            close(s_sockets[i].ws);
#endif
            s_sockets[i].in_use = 0;
        }
    }
#ifdef _WIN32
    if (s_wsa_initialized) { WSACleanup(); s_wsa_initialized = 0; }
#endif
}
