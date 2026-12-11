#ifndef WP_HTTP_H
#define WP_HTTP_H

#include <stdint.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    int32_t  id;
    char     method[16];
    char    *url;
    char   **hdr_names;
    char   **hdr_values;
    int      hdr_count;
    uint8_t *body;
    size_t   body_len;
    char   **wanted_resp_hdrs;
    int      nwanted;
    int      follow_redirects;
} wp_http_request_t;

typedef void (*wp_http_response_cb)(
    int32_t id, int status,
    const char **hdr_names, const char **hdr_vals, int nhdr,
    const uint8_t *body, size_t body_len,
    const char *error, void *ctx);

void wp_http_init(wp_http_response_cb cb, void *ctx);
void wp_http_send(wp_http_request_t *req);
void wp_http_cancel(int32_t id);
void wp_http_shutdown(void);

#ifdef __cplusplus
}
#endif

#endif
