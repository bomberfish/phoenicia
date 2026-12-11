/*
 * Host module: WebSocket (63)
 * Discord gateway connection via WinHTTP WebSocket API.
 */
#include "host_common.h"
#include "host_registry.h"
#include <stdarg.h>

#ifdef _WIN32
#include <winhttp.h>
#pragma comment(lib, "winhttp.lib")
#endif

/* Method IDs */
#define WS_CLOSE       289
#define WS_DROP_EARLY  290
#define WS_OPEN        291
#define WS_SEND_BINARY 292
#define WS_SEND_TEXT   293
#define WS_ADOPT       440

#define MAX_WS_CONNECTIONS 4

typedef struct {
    int conn_id;
    int active;
#ifdef _WIN32
    HINTERNET h_session;
    HINTERNET h_connect;
    HINTERNET h_request;
    HINTERNET h_websocket;
    HANDLE    recv_thread;
#endif
    volatile int closing;
} ws_connection_t;

static ws_connection_t s_ws[MAX_WS_CONNECTIONS];
static CRITICAL_SECTION s_ws_lock;
static int s_next_ws_id = 1;

void host_websocket_init(void)
{
    InitializeCriticalSection(&s_ws_lock);
    memset(s_ws, 0, sizeof(s_ws));
}

void host_websocket_shutdown(void)
{
    int i;
    for (i = 0; i < MAX_WS_CONNECTIONS; i++) {
        if (s_ws[i].active) {
            s_ws[i].closing = 1;
#ifdef _WIN32
            if (s_ws[i].h_websocket) {
                WinHttpWebSocketClose(s_ws[i].h_websocket,
                    WINHTTP_WEB_SOCKET_SUCCESS_CLOSE_STATUS, NULL, 0);
                WinHttpCloseHandle(s_ws[i].h_websocket);
            }
            if (s_ws[i].h_request) WinHttpCloseHandle(s_ws[i].h_request);
            if (s_ws[i].h_connect) WinHttpCloseHandle(s_ws[i].h_connect);
            if (s_ws[i].h_session) WinHttpCloseHandle(s_ws[i].h_session);
            if (s_ws[i].recv_thread) {
                WaitForSingleObject(s_ws[i].recv_thread, 3000);
                CloseHandle(s_ws[i].recv_thread);
            }
#endif
            s_ws[i].active = 0;
        }
    }
    DeleteCriticalSection(&s_ws_lock);
}

static ws_connection_t *alloc_ws(void)
{
    int i;
    for (i = 0; i < MAX_WS_CONNECTIONS; i++) {
        if (!s_ws[i].active) {
            memset(&s_ws[i], 0, sizeof(s_ws[i]));
            s_ws[i].active = 1;
            s_ws[i].conn_id = s_next_ws_id++;
            return &s_ws[i];
        }
    }
    return NULL;
}

static ws_connection_t *find_ws(int conn_id)
{
    int i;
    for (i = 0; i < MAX_WS_CONNECTIONS; i++) {
        if (s_ws[i].active && s_ws[i].conn_id == conn_id)
            return &s_ws[i];
    }
    return NULL;
}

#ifdef _WIN32
/* WebSocket receive loop — runs on dedicated thread */
static DWORD WINAPI ws_recv_thread(LPVOID param)
{
    ws_connection_t *ws = (ws_connection_t *)param;
    uint8_t buf[65536];
    DWORD bytes_read = 0;
    WINHTTP_WEB_SOCKET_BUFFER_TYPE buf_type;
    DWORD err;
    char event_json[512];

    /* Accumulation buffer for fragmented messages */
    uint8_t *accum = NULL;
    size_t accum_len = 0;
    size_t accum_cap = 0;

    while (!ws->closing && ws->h_websocket) {
        err = WinHttpWebSocketReceive(ws->h_websocket, buf, sizeof(buf),
                                       &bytes_read, &buf_type);
        if (err != ERROR_SUCCESS) {
            if (!ws->closing) {
                snprintf(event_json, sizeof(event_json),
                    "{\"connectionId\":%d,\"type\":\"error\",\"code\":%lu}",
                    ws->conn_id, err);
                host_fire_event(EVENT_WS, event_json, NULL, 0);
            }
            break;
        }

        if (buf_type == WINHTTP_WEB_SOCKET_CLOSE_BUFFER_TYPE) {
            USHORT close_status = 0;
            WinHttpWebSocketQueryCloseStatus(ws->h_websocket,
                &close_status, NULL, 0, NULL);
            snprintf(event_json, sizeof(event_json),
                "{\"connectionId\":%d,\"type\":\"close\",\"code\":%d}",
                ws->conn_id, (int)close_status);
            host_fire_event(EVENT_WS, event_json, NULL, 0);
            break;
        }

        /* Handle fragmented messages */
        if (buf_type == WINHTTP_WEB_SOCKET_UTF8_FRAGMENT_BUFFER_TYPE ||
            buf_type == WINHTTP_WEB_SOCKET_BINARY_FRAGMENT_BUFFER_TYPE) {
            if (accum_len + bytes_read > accum_cap) {
                accum_cap = (accum_len + bytes_read) * 2;
                if (accum_cap < 65536) accum_cap = 65536;
                accum = (uint8_t *)realloc(accum, accum_cap);
            }
            memcpy(accum + accum_len, buf, bytes_read);
            accum_len += bytes_read;
            continue;
        }

        /* Complete message */
        if (accum_len > 0) {
            /* Append final fragment */
            if (accum_len + bytes_read > accum_cap) {
                accum_cap = accum_len + bytes_read;
                accum = (uint8_t *)realloc(accum, accum_cap);
            }
            memcpy(accum + accum_len, buf, bytes_read);
            accum_len += bytes_read;

            if (buf_type == WINHTTP_WEB_SOCKET_UTF8_MESSAGE_BUFFER_TYPE) {
                snprintf(event_json, sizeof(event_json),
                    "{\"connectionId\":%d,\"type\":\"text\",\"length\":%u}",
                    ws->conn_id, (unsigned)accum_len);
                host_fire_event(EVENT_WS, event_json, accum, accum_len);
            } else {
                snprintf(event_json, sizeof(event_json),
                    "{\"connectionId\":%d,\"type\":\"binary\",\"length\":%u}",
                    ws->conn_id, (unsigned)accum_len);
                host_fire_event(EVENT_WS, event_json, accum, accum_len);
            }
            accum_len = 0;
        } else {
            if (buf_type == WINHTTP_WEB_SOCKET_UTF8_MESSAGE_BUFFER_TYPE) {
                snprintf(event_json, sizeof(event_json),
                    "{\"connectionId\":%d,\"type\":\"text\",\"length\":%lu}",
                    ws->conn_id, bytes_read);
                host_fire_event(EVENT_WS, event_json, buf, bytes_read);
            } else if (buf_type == WINHTTP_WEB_SOCKET_BINARY_MESSAGE_BUFFER_TYPE) {
                snprintf(event_json, sizeof(event_json),
                    "{\"connectionId\":%d,\"type\":\"binary\",\"length\":%lu}",
                    ws->conn_id, bytes_read);
                host_fire_event(EVENT_WS, event_json, buf, bytes_read);
            }
        }
    }

    free(accum);
    return 0;
}

static int ws_do_open(ws_connection_t *ws, const char *url)
{
    URL_COMPONENTS url_comp;
    wchar_t host_name[256] = {0};
    wchar_t url_path[2048] = {0};
    wchar_t *wide_url;
    int is_secure;
    BOOL ok;
    DWORD protocols;
    char event_json[512];

    wide_url = (wchar_t *)malloc(4096 * sizeof(wchar_t));
    MultiByteToWideChar(CP_UTF8, 0, url, -1, wide_url, 4096);

    memset(&url_comp, 0, sizeof(url_comp));
    url_comp.dwStructSize = sizeof(url_comp);
    url_comp.lpszHostName = host_name;
    url_comp.dwHostNameLength = 256;
    url_comp.lpszUrlPath = url_path;
    url_comp.dwUrlPathLength = 2048;

    if (!WinHttpCrackUrl(wide_url, 0, 0, &url_comp)) {
        free(wide_url);
        return -1;
    }
    free(wide_url);

    is_secure = (url_comp.nScheme == INTERNET_SCHEME_HTTPS);

    ws->h_session = WinHttpOpen(
        L"Discord/356207",
        WINHTTP_ACCESS_TYPE_DEFAULT_PROXY,
        WINHTTP_NO_PROXY_NAME,
        WINHTTP_NO_PROXY_BYPASS, 0);
    if (!ws->h_session) return -1;

    protocols = WINHTTP_FLAG_SECURE_PROTOCOL_TLS1_2;
    WinHttpSetOption(ws->h_session, WINHTTP_OPTION_SECURE_PROTOCOLS,
                     &protocols, sizeof(protocols));

    ws->h_connect = WinHttpConnect(ws->h_session, host_name,
                                    url_comp.nPort, 0);
    if (!ws->h_connect) return -1;

    ws->h_request = WinHttpOpenRequest(ws->h_connect, L"GET", url_path,
        NULL, WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES,
        is_secure ? WINHTTP_FLAG_SECURE : 0);
    if (!ws->h_request) return -1;

    ok = WinHttpSetOption(ws->h_request,
        WINHTTP_OPTION_UPGRADE_TO_WEB_SOCKET, NULL, 0);
    if (!ok) return -1;

    ok = WinHttpSendRequest(ws->h_request,
        WINHTTP_NO_ADDITIONAL_HEADERS, 0,
        WINHTTP_NO_REQUEST_DATA, 0, 0, 0);
    if (!ok) return -1;

    ok = WinHttpReceiveResponse(ws->h_request, NULL);
    if (!ok) return -1;

    ws->h_websocket = WinHttpWebSocketCompleteUpgrade(ws->h_request, 0);
    if (!ws->h_websocket) return -1;

    /* Close the request handle — not needed after upgrade */
    WinHttpCloseHandle(ws->h_request);
    ws->h_request = NULL;

    /* Fire connected event */
    snprintf(event_json, sizeof(event_json),
        "{\"connectionId\":%d,\"type\":\"open\"}", ws->conn_id);
    host_fire_event(EVENT_WS, event_json, NULL, 0);

    /* Start receive thread */
    ws->recv_thread = CreateThread(NULL, 0, ws_recv_thread, ws, 0, NULL);

    return 0;
}
#endif /* _WIN32 */

int host_websocket_handler(int method_id, const char *args_json,
                           const uint8_t *body, size_t body_len,
                           char **result_json, uint8_t **result_body,
                           size_t *result_body_len)
{
    *result_body = NULL;
    *result_body_len = 0;

    switch (method_id) {
    case WS_OPEN: {
        char *url = json_get_string(args_json, "url");
        HOST_LOG("WebSocket.open %s", url ? url : "(null)");

#ifdef _WIN32
        {
            ws_connection_t *ws;
            int rc;

            if (!url) {
                *result_json = json_result("{\"error\":\"missing_url\"}");
                return -1;
            }

            EnterCriticalSection(&s_ws_lock);
            ws = alloc_ws();
            LeaveCriticalSection(&s_ws_lock);

            if (!ws) {
                free(url);
                *result_json = json_result("{\"error\":\"too_many_connections\"}");
                return -1;
            }

            rc = ws_do_open(ws, url);
            free(url);

            if (rc != 0) {
                ws->active = 0;
                *result_json = json_result(
                    "{\"error\":\"connect_failed\",\"code\":%lu}",
                    GetLastError());
                return -1;
            }

            *result_json = json_result("{\"connectionId\":%d}", ws->conn_id);
        }
#else
        free(url);
        *result_json = json_result("{\"error\":\"not_available\"}");
#endif
        return 0;
    }
    case WS_SEND_TEXT: {
        int conn_id = json_get_int(args_json, "connectionId", -1);
        HOST_LOG("WebSocket.sendText conn=%d len=%zu", conn_id, body_len);
#ifdef _WIN32
        {
            ws_connection_t *ws;
            EnterCriticalSection(&s_ws_lock);
            ws = find_ws(conn_id);
            LeaveCriticalSection(&s_ws_lock);

            if (ws && ws->h_websocket && body && body_len > 0) {
                DWORD err = WinHttpWebSocketSend(ws->h_websocket,
                    WINHTTP_WEB_SOCKET_UTF8_MESSAGE_BUFFER_TYPE,
                    (PVOID)body, (DWORD)body_len);
                if (err != ERROR_SUCCESS) {
                    *result_json = json_result(
                        "{\"error\":\"send_failed\",\"code\":%lu}", err);
                    return -1;
                }
            }
        }
#endif
        *result_json = json_result("{\"ok\":true}");
        return 0;
    }
    case WS_SEND_BINARY: {
        int conn_id = json_get_int(args_json, "connectionId", -1);
        HOST_LOG("WebSocket.sendBinary conn=%d len=%zu", conn_id, body_len);
#ifdef _WIN32
        {
            ws_connection_t *ws;
            EnterCriticalSection(&s_ws_lock);
            ws = find_ws(conn_id);
            LeaveCriticalSection(&s_ws_lock);

            if (ws && ws->h_websocket && body && body_len > 0) {
                DWORD err = WinHttpWebSocketSend(ws->h_websocket,
                    WINHTTP_WEB_SOCKET_BINARY_MESSAGE_BUFFER_TYPE,
                    (PVOID)body, (DWORD)body_len);
                if (err != ERROR_SUCCESS) {
                    *result_json = json_result(
                        "{\"error\":\"send_failed\",\"code\":%lu}", err);
                    return -1;
                }
            }
        }
#endif
        *result_json = json_result("{\"ok\":true}");
        return 0;
    }
    case WS_CLOSE: {
        int conn_id = json_get_int(args_json, "connectionId", -1);
        int code = json_get_int(args_json, "code", 1000);
        HOST_LOG("WebSocket.close conn=%d code=%d", conn_id, code);
#ifdef _WIN32
        {
            ws_connection_t *ws;
            EnterCriticalSection(&s_ws_lock);
            ws = find_ws(conn_id);
            if (ws) {
                ws->closing = 1;
                if (ws->h_websocket) {
                    WinHttpWebSocketClose(ws->h_websocket,
                        (USHORT)code, NULL, 0);
                }
            }
            LeaveCriticalSection(&s_ws_lock);

            if (ws && ws->recv_thread) {
                WaitForSingleObject(ws->recv_thread, 5000);
                CloseHandle(ws->recv_thread);
                ws->recv_thread = NULL;
            }
            if (ws) {
                if (ws->h_websocket) WinHttpCloseHandle(ws->h_websocket);
                if (ws->h_connect) WinHttpCloseHandle(ws->h_connect);
                if (ws->h_session) WinHttpCloseHandle(ws->h_session);
                ws->active = 0;
            }
        }
#endif
        *result_json = json_result("{\"ok\":true}");
        return 0;
    }
    case WS_DROP_EARLY: {
        HOST_LOG("WebSocket.dropEarly (no-op)");
        *result_json = json_result("{\"ok\":true}");
        return 0;
    }
    case WS_ADOPT: {
        HOST_LOG("WebSocket.adopt (stub)");
        *result_json = json_result("{\"error\":\"not_implemented\"}");
        return 0;
    }
    default:
        *result_json = json_result(
            "{\"error\":\"unknown_method\",\"module\":63,\"method\":%d}",
            method_id);
        return -1;
    }
}
