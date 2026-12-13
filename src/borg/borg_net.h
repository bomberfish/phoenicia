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

/* translate Linux socket constants to Winsock equivalents */
int borg_af_to_win(int borg_af);
int borg_socktype_to_win(int borg_type);

/* Initialize Winsock */
void borg_net_init(void);

#ifdef __cplusplus
}
#endif

#endif /* BORG_NET_H */
