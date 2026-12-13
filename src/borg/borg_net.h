/*
 * borg_net.h — Bionic socket API → Winsock2 shim.
 */
#ifndef BORG_NET_H
#define BORG_NET_H

#include "borg_types.h"

#ifdef __cplusplus
extern "C" {
#endif

/* --- socket operations --- */
int borg_socket(int domain, int type, int protocol);
int borg_connect(int sockfd, const struct borg_sockaddr *addr,
                   borg_socklen_t addrlen);
int borg_bind(int sockfd, const struct borg_sockaddr *addr,
                borg_socklen_t addrlen);
int borg_listen(int sockfd, int backlog);
int borg_accept(int sockfd, struct borg_sockaddr *addr,
                  borg_socklen_t *addrlen);

int borg_send(int sockfd, const void *buf, size_t len, int flags);
int borg_recv(int sockfd, void *buf, size_t len, int flags);
int borg_sendto(int sockfd, const void *buf, size_t len, int flags,
                  const struct borg_sockaddr *dest_addr,
                  borg_socklen_t addrlen);
int borg_recvfrom(int sockfd, void *buf, size_t len, int flags,
                    struct borg_sockaddr *src_addr,
                    borg_socklen_t *addrlen);

int borg_shutdown(int sockfd, int how);

int borg_setsockopt(int sockfd, int level, int optname,
                      const void *optval, borg_socklen_t optlen);
int borg_getsockopt(int sockfd, int level, int optname,
                      void *optval, borg_socklen_t *optlen);
int borg_getsockname(int sockfd, struct borg_sockaddr *addr,
                       borg_socklen_t *addrlen);
int borg_getpeername(int sockfd, struct borg_sockaddr *addr,
                       borg_socklen_t *addrlen);

/* --- DNS --- */
struct borg_hostent {
    char  *h_name;
    char **h_aliases;
    int    h_addrtype;
    int    h_length;
    char **h_addr_list;
};

struct borg_addrinfo {
    int                       ai_flags;
    int                       ai_family;
    int                       ai_socktype;
    int                       ai_protocol;
    borg_socklen_t          ai_addrlen;
    struct borg_sockaddr   *ai_addr;
    char                     *ai_canonname;
    struct borg_addrinfo   *ai_next;
};

int borg_getaddrinfo(const char *node, const char *service,
                       const struct borg_addrinfo *hints,
                       struct borg_addrinfo **res);
void borg_freeaddrinfo(struct borg_addrinfo *res);
const char *borg_gai_strerror(int errcode);

struct borg_hostent *borg_gethostbyname(const char *name);

/* --- inet utilities --- */
uint32_t borg_htonl(uint32_t hostlong);
uint16_t borg_htons(uint16_t hostshort);
uint32_t borg_ntohl(uint32_t netlong);
uint16_t borg_ntohs(uint16_t netshort);

int borg_inet_pton(int af, const char *src, void *dst);
const char *borg_inet_ntop(int af, const void *src, char *dst, borg_socklen_t size);

/* --- messages (struct msghdr as 32-bit Bionic has it) --- */
struct borg_msghdr {
    void              *msg_name;
    borg_socklen_t     msg_namelen;
    struct borg_iovec *msg_iov;
    uint32_t           msg_iovlen;
    void              *msg_control;
    uint32_t           msg_controllen;
    int                msg_flags;
};
int borg_sendmsg(int sockfd, const struct borg_msghdr *msg, int flags);
int borg_recvmsg(int sockfd, struct borg_msghdr *msg, int flags);

int borg_close_socket(int sockfd);
int borg_net_dup(int sockfd);       /* another descriptor for the same socket */

/* --- for borg_event.c, which sorts out close/read/write/ioctl/fcntl/poll
 *     by the kind of descriptor, and watches sockets for epoll --- */
int       borg_net_is_socket(int fd);
uintptr_t borg_net_handle(int fd);          /* the SOCKET; all ones for none */
int       borg_net_get_nonblock(int fd);
int       borg_net_set_nonblock(int fd, int on, int note_only);
int       borg_net_bytes_waiting(int fd, int *out);

/* Initialize Winsock */
void borg_net_init(void);
void borg_net_shutdown(void);

/* --- borg_event.c: epoll, eventfd, timerfd --- */
void borg_event_init(void);
void borg_event_register(void);     /* the symbols, over the plain ones */
void borg_event_forget(int fd);     /* a descriptor is closing: no epoll watches it any more */

#ifdef __cplusplus
}
#endif

#endif /* BORG_NET_H */
