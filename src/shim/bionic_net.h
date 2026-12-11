/*
 * bionic_net.h — Bionic socket API → Winsock2 shim.
 */
#ifndef BIONIC_NET_H
#define BIONIC_NET_H

#include "bionic_types.h"

#ifdef __cplusplus
extern "C" {
#endif

/* --- socket operations --- */
int bionic_socket(int domain, int type, int protocol);
int bionic_connect(int sockfd, const struct bionic_sockaddr *addr,
                   bionic_socklen_t addrlen);
int bionic_bind(int sockfd, const struct bionic_sockaddr *addr,
                bionic_socklen_t addrlen);
int bionic_listen(int sockfd, int backlog);
int bionic_accept(int sockfd, struct bionic_sockaddr *addr,
                  bionic_socklen_t *addrlen);

int bionic_send(int sockfd, const void *buf, size_t len, int flags);
int bionic_recv(int sockfd, void *buf, size_t len, int flags);
int bionic_sendto(int sockfd, const void *buf, size_t len, int flags,
                  const struct bionic_sockaddr *dest_addr,
                  bionic_socklen_t addrlen);
int bionic_recvfrom(int sockfd, void *buf, size_t len, int flags,
                    struct bionic_sockaddr *src_addr,
                    bionic_socklen_t *addrlen);

int bionic_shutdown(int sockfd, int how);

int bionic_setsockopt(int sockfd, int level, int optname,
                      const void *optval, bionic_socklen_t optlen);
int bionic_getsockopt(int sockfd, int level, int optname,
                      void *optval, bionic_socklen_t *optlen);
int bionic_getsockname(int sockfd, struct bionic_sockaddr *addr,
                       bionic_socklen_t *addrlen);
int bionic_getpeername(int sockfd, struct bionic_sockaddr *addr,
                       bionic_socklen_t *addrlen);

/* --- DNS --- */
struct bionic_hostent {
    char  *h_name;
    char **h_aliases;
    int    h_addrtype;
    int    h_length;
    char **h_addr_list;
};

struct bionic_addrinfo {
    int                       ai_flags;
    int                       ai_family;
    int                       ai_socktype;
    int                       ai_protocol;
    bionic_socklen_t          ai_addrlen;
    struct bionic_sockaddr   *ai_addr;
    char                     *ai_canonname;
    struct bionic_addrinfo   *ai_next;
};

int bionic_getaddrinfo(const char *node, const char *service,
                       const struct bionic_addrinfo *hints,
                       struct bionic_addrinfo **res);
void bionic_freeaddrinfo(struct bionic_addrinfo *res);
const char *bionic_gai_strerror(int errcode);

struct bionic_hostent *bionic_gethostbyname(const char *name);

/* --- inet utilities --- */
uint32_t bionic_htonl(uint32_t hostlong);
uint16_t bionic_htons(uint16_t hostshort);
uint32_t bionic_ntohl(uint32_t netlong);
uint16_t bionic_ntohs(uint16_t netshort);

int bionic_inet_pton(int af, const char *src, void *dst);
const char *bionic_inet_ntop(int af, const void *src, char *dst, bionic_socklen_t size);

/* translate Linux socket constants to Winsock equivalents */
int bionic_af_to_win(int bionic_af);
int bionic_socktype_to_win(int bionic_type);

/* Initialize Winsock */
void bionic_net_init(void);

#ifdef __cplusplus
}
#endif

#endif /* BIONIC_NET_H */
