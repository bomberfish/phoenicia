/*
 * dev_websocket.c — curl-based WebSocket backend for dev builds
 *
 * Uses libcurl's WebSocket API (curl 7.86+). The system curl must have
 * been built with WebSocket support (ws/wss in Protocols line).
 */
#include "dev_websocket.h"

#include <curl/curl.h>
#include <pthread.h>
#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include <stdint.h>
#include <unistd.h>

/* ---- host_websocket.c public API (no header yet) ---- */
extern void host_websocket_set_ops(
    int  (*open_fn)(int32_t id, const char *url, size_t url_len,
                    const char *origin, size_t origin_len, void *ctx),
    void (*close_fn)(int32_t id, int32_t code, void *ctx),
    void (*send_binary_fn)(int32_t id, const uint8_t *data, size_t len, void *ctx),
    void (*send_text_fn)(int32_t id, const uint8_t *data, size_t len, void *ctx),
    void *ctx);

extern void host_websocket_event_open(int32_t id);
extern void host_websocket_event_text(int32_t id, const uint8_t *data, size_t len);
extern void host_websocket_event_binary(int32_t id, const uint8_t *data, size_t len);
extern void host_websocket_event_close(int32_t id, int32_t code,
                                       const char *reason, size_t reason_len);
extern void host_websocket_event_error(int32_t id, const char *message);

#define MAX_WS_CONNS 4
#define RECV_BUF_SIZE (256 * 1024)

typedef struct {
    int32_t     id;
    CURL       *handle;
    pthread_t   thread;
    int         active;
    int         stop;
} WsConn;

static WsConn s_conns[MAX_WS_CONNS];
static pthread_mutex_t s_conn_lock = PTHREAD_MUTEX_INITIALIZER;

static WsConn *find_conn(int32_t id)
{
    int i;
    for (i = 0; i < MAX_WS_CONNS; i++) {
        if (s_conns[i].active && s_conns[i].id == id)
            return &s_conns[i];
    }
    return NULL;
}

static WsConn *alloc_conn(void)
{
    int i;
    for (i = 0; i < MAX_WS_CONNS; i++) {
        if (!s_conns[i].active)
            return &s_conns[i];
    }
    return NULL;
}

static void *recv_thread(void *arg)
{
    WsConn *conn = (WsConn *)arg;
    uint8_t *buf;
    size_t nread;
    const struct curl_ws_frame *meta;
    CURLcode rc;

    buf = malloc(RECV_BUF_SIZE);
    if (!buf) {
        host_websocket_event_error(conn->id, "recv buf alloc failed");
        return NULL;
    }

    host_websocket_event_open(conn->id);

    while (!conn->stop) {
        nread = 0;
        rc = curl_ws_recv(conn->handle, buf, RECV_BUF_SIZE, &nread, &meta);

        if (rc == CURLE_AGAIN) {
            usleep(1000);
            continue;
        }

        if (rc != CURLE_OK) {
            if (!conn->stop) {
                host_websocket_event_error(conn->id, curl_easy_strerror(rc));
                host_websocket_event_close(conn->id, 1006, NULL, 0);
            }
            break;
        }

        if (meta->flags & CURLWS_CLOSE) {
            int32_t code = 1000;
            if (nread >= 2) {
                code = (int32_t)((buf[0] << 8) | buf[1]);
                host_websocket_event_close(conn->id, code,
                                           (const char *)buf + 2, nread - 2);
            } else {
                host_websocket_event_close(conn->id, code, NULL, 0);
            }
            break;
        }

        if (meta->flags & CURLWS_PING) {
            size_t sent = 0;
            curl_ws_send(conn->handle, buf, nread, &sent, 0, CURLWS_PONG);
            continue;
        }

        if (meta->flags & CURLWS_TEXT) {
            /* Accumulate fragments for large messages */
            if (meta->offset == 0 && (size_t)meta->bytesleft == 0) {
                host_websocket_event_text(conn->id, buf, nread);
            } else {
                /* Multi-frame text message — accumulate */
                size_t total = nread + (size_t)meta->bytesleft;
                uint8_t *accum = malloc(total);
                if (!accum) {
                    host_websocket_event_error(conn->id, "accum alloc failed");
                    continue;
                }
                memcpy(accum, buf, nread);
                size_t pos = nread;
                while (pos < total && !conn->stop) {
                    nread = 0;
                    rc = curl_ws_recv(conn->handle, accum + pos,
                                      total - pos, &nread, &meta);
                    if (rc == CURLE_AGAIN) {
                        usleep(1000);
                        continue;
                    }
                    if (rc != CURLE_OK) break;
                    pos += nread;
                }
                if (pos == total)
                    host_websocket_event_text(conn->id, accum, total);
                free(accum);
            }
        } else if (meta->flags & CURLWS_BINARY) {
            if (meta->offset == 0 && (size_t)meta->bytesleft == 0) {
                host_websocket_event_binary(conn->id, buf, nread);
            } else {
                size_t total = nread + (size_t)meta->bytesleft;
                uint8_t *accum = malloc(total);
                if (!accum) {
                    host_websocket_event_error(conn->id, "accum alloc failed");
                    continue;
                }
                memcpy(accum, buf, nread);
                size_t pos = nread;
                while (pos < total && !conn->stop) {
                    nread = 0;
                    rc = curl_ws_recv(conn->handle, accum + pos,
                                      total - pos, &nread, &meta);
                    if (rc == CURLE_AGAIN) {
                        usleep(1000);
                        continue;
                    }
                    if (rc != CURLE_OK) break;
                    pos += nread;
                }
                if (pos == total)
                    host_websocket_event_binary(conn->id, accum, total);
                free(accum);
            }
        }
    }

    free(buf);
    return NULL;
}

typedef struct {
    WsConn *conn;
    char    *url;
} ConnectArg;

static void *connect_thread(void *arg)
{
    ConnectArg *ca = (ConnectArg *)arg;
    WsConn *conn = ca->conn;
    CURLcode rc;

    curl_easy_setopt(conn->handle, CURLOPT_URL, ca->url);
    curl_easy_setopt(conn->handle, CURLOPT_CONNECT_ONLY, 2L);
    curl_easy_setopt(conn->handle, CURLOPT_NOSIGNAL, 1L);

    rc = curl_easy_perform(conn->handle);
    free(ca->url);
    free(ca);

    if (rc != CURLE_OK) {
        host_websocket_event_error(conn->id, curl_easy_strerror(rc));
        host_websocket_event_close(conn->id, 1006, NULL, 0);
        pthread_mutex_lock(&s_conn_lock);
        curl_easy_cleanup(conn->handle);
        conn->handle = NULL;
        conn->active = 0;
        pthread_mutex_unlock(&s_conn_lock);
        return NULL;
    }

    recv_thread(conn);
    return NULL;
}

static int ws_open(int32_t id, const char *url, size_t url_len,
                   const char *origin, size_t origin_len, void *ctx)
{
    WsConn *conn;
    ConnectArg *ca;

    (void)origin;
    (void)origin_len;
    (void)ctx;

    pthread_mutex_lock(&s_conn_lock);
    conn = alloc_conn();
    if (!conn) {
        pthread_mutex_unlock(&s_conn_lock);
        host_websocket_event_error(id, "too many websocket connections");
        return -1;
    }

    memset(conn, 0, sizeof(*conn));
    conn->id = id;
    conn->active = 1;
    conn->stop = 0;
    conn->handle = curl_easy_init();
    if (!conn->handle) {
        conn->active = 0;
        pthread_mutex_unlock(&s_conn_lock);
        host_websocket_event_error(id, "curl_easy_init failed");
        return -1;
    }
    pthread_mutex_unlock(&s_conn_lock);

    ca = malloc(sizeof(*ca));
    ca->conn = conn;
    ca->url = malloc(url_len + 1);
    memcpy(ca->url, url, url_len);
    ca->url[url_len] = '\0';

    if (pthread_create(&conn->thread, NULL, connect_thread, ca) != 0) {
        free(ca->url);
        free(ca);
        pthread_mutex_lock(&s_conn_lock);
        curl_easy_cleanup(conn->handle);
        conn->handle = NULL;
        conn->active = 0;
        pthread_mutex_unlock(&s_conn_lock);
        host_websocket_event_error(id, "thread create failed");
        return -1;
    }
    pthread_detach(conn->thread);

    return 0;
}

static void ws_close(int32_t id, int32_t code, void *ctx)
{
    WsConn *conn;
    (void)ctx;

    pthread_mutex_lock(&s_conn_lock);
    conn = find_conn(id);
    if (!conn) {
        pthread_mutex_unlock(&s_conn_lock);
        return;
    }

    conn->stop = 1;

    if (conn->handle) {
        uint8_t close_payload[2];
        size_t sent = 0;
        close_payload[0] = (uint8_t)((code >> 8) & 0xFF);
        close_payload[1] = (uint8_t)(code & 0xFF);
        curl_ws_send(conn->handle, close_payload, 2, &sent, 0, CURLWS_CLOSE);

        usleep(50000);
        curl_easy_cleanup(conn->handle);
        conn->handle = NULL;
    }

    conn->active = 0;
    pthread_mutex_unlock(&s_conn_lock);
}

static void ws_send_text(int32_t id, const uint8_t *data, size_t len, void *ctx)
{
    WsConn *conn;
    size_t sent = 0;
    (void)ctx;

    pthread_mutex_lock(&s_conn_lock);
    conn = find_conn(id);
    if (conn && conn->handle) {
        curl_ws_send(conn->handle, data, len, &sent, 0, CURLWS_TEXT);
    }
    pthread_mutex_unlock(&s_conn_lock);
}

static void ws_send_binary(int32_t id, const uint8_t *data, size_t len, void *ctx)
{
    WsConn *conn;
    size_t sent = 0;
    (void)ctx;

    pthread_mutex_lock(&s_conn_lock);
    conn = find_conn(id);
    if (conn && conn->handle) {
        curl_ws_send(conn->handle, data, len, &sent, 0, CURLWS_BINARY);
    }
    pthread_mutex_unlock(&s_conn_lock);
}

void dev_websocket_init(void)
{
    memset(s_conns, 0, sizeof(s_conns));
    host_websocket_set_ops(ws_open, ws_close, ws_send_binary, ws_send_text, NULL);
    fprintf(stderr, "[ws] dev websocket backend initialized (curl)\n");
}

void dev_websocket_shutdown(void)
{
    int i;
    pthread_mutex_lock(&s_conn_lock);
    for (i = 0; i < MAX_WS_CONNS; i++) {
        if (s_conns[i].active) {
            s_conns[i].stop = 1;
            if (s_conns[i].handle) {
                curl_easy_cleanup(s_conns[i].handle);
                s_conns[i].handle = NULL;
            }
            s_conns[i].active = 0;
        }
    }
    pthread_mutex_unlock(&s_conn_lock);
}
