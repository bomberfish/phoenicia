/*
 * Host module: Networking (43)
 * HTTP requests via WinHTTP for WP8.1.
 */
#include "host_common.h"
#include "host_registry.h"
#include <stdarg.h>

#ifdef _WIN32
#include <winhttp.h>
#pragma comment(lib, "winhttp.lib")
#endif

/* Method IDs */
#define NET_CANCEL  167
#define NET_REQUEST 168
#define NET_UPLOAD  169

#define MAX_PENDING_REQUESTS 64

typedef struct {
    int request_id;
    int active;
#ifdef _WIN32
    HINTERNET h_request;
    HINTERNET h_connect;
#endif
} pending_request_t;

static pending_request_t s_requests[MAX_PENDING_REQUESTS];
#ifdef _WIN32
static HINTERNET s_session = NULL;
#endif
static CRITICAL_SECTION s_net_lock;
static int s_next_request_id = 1;

void host_networking_init(void)
{
    InitializeCriticalSection(&s_net_lock);
    memset(s_requests, 0, sizeof(s_requests));

#ifdef _WIN32
    s_session = WinHttpOpen(
        L"Discord/356207 (Windows Phone 8.1)",
        WINHTTP_ACCESS_TYPE_DEFAULT_PROXY,
        WINHTTP_NO_PROXY_NAME,
        WINHTTP_NO_PROXY_BYPASS,
        WINHTTP_FLAG_ASYNC);

    if (s_session) {
        DWORD protocols = WINHTTP_FLAG_SECURE_PROTOCOL_TLS1_2;
        WinHttpSetOption(s_session, WINHTTP_OPTION_SECURE_PROTOCOLS,
                         &protocols, sizeof(protocols));
    }
#endif
}

void host_networking_shutdown(void)
{
#ifdef _WIN32
    int i;
    EnterCriticalSection(&s_net_lock);
    for (i = 0; i < MAX_PENDING_REQUESTS; i++) {
        if (s_requests[i].active) {
            if (s_requests[i].h_request)
                WinHttpCloseHandle(s_requests[i].h_request);
            if (s_requests[i].h_connect)
                WinHttpCloseHandle(s_requests[i].h_connect);
            s_requests[i].active = 0;
        }
    }
    if (s_session) {
        WinHttpCloseHandle(s_session);
        s_session = NULL;
    }
    LeaveCriticalSection(&s_net_lock);
#endif
    DeleteCriticalSection(&s_net_lock);
}

static pending_request_t *alloc_request(void)
{
    int i;
    for (i = 0; i < MAX_PENDING_REQUESTS; i++) {
        if (!s_requests[i].active) {
            memset(&s_requests[i], 0, sizeof(s_requests[i]));
            s_requests[i].active = 1;
            s_requests[i].request_id = s_next_request_id++;
            return &s_requests[i];
        }
    }
    return NULL;
}

static pending_request_t *find_request(int request_id)
{
    int i;
    for (i = 0; i < MAX_PENDING_REQUESTS; i++) {
        if (s_requests[i].active && s_requests[i].request_id == request_id)
            return &s_requests[i];
    }
    return NULL;
}

/* Convert UTF-8 to wide string. Caller frees. */
static wchar_t *utf8_to_wide(const char *utf8)
{
#ifdef _WIN32
    int len;
    wchar_t *wide;
    if (!utf8) return NULL;
    len = MultiByteToWideChar(CP_UTF8, 0, utf8, -1, NULL, 0);
    if (len <= 0) return NULL;
    wide = (wchar_t *)malloc(len * sizeof(wchar_t));
    MultiByteToWideChar(CP_UTF8, 0, utf8, -1, wide, len);
    return wide;
#else
    (void)utf8;
    return NULL;
#endif
}

/* HTTP request worker thread */
#ifdef _WIN32
typedef struct {
    int request_id;
    char *url;
    char *method;
    char *headers;
    uint8_t *body;
    size_t body_len;
} request_work_t;

static DWORD WINAPI http_request_thread(LPVOID param)
{
    request_work_t *work = (request_work_t *)param;
    URL_COMPONENTS url_comp;
    wchar_t host_name[256] = {0};
    wchar_t url_path[2048] = {0};
    wchar_t *wide_url = NULL;
    wchar_t *wide_method = NULL;
    HINTERNET h_connect = NULL;
    HINTERNET h_request = NULL;
    DWORD status_code = 0;
    DWORD status_size = sizeof(status_code);
    char *response_buf = NULL;
    DWORD response_len = 0;
    DWORD bytes_read = 0;
    DWORD total_read = 0;
    DWORD buf_size = 0;
    char event_json[4096];
    int is_https;

    wide_url = utf8_to_wide(work->url);
    wide_method = utf8_to_wide(work->method ? work->method : "GET");

    memset(&url_comp, 0, sizeof(url_comp));
    url_comp.dwStructSize = sizeof(url_comp);
    url_comp.lpszHostName = host_name;
    url_comp.dwHostNameLength = 256;
    url_comp.lpszUrlPath = url_path;
    url_comp.dwUrlPathLength = 2048;

    if (!wide_url || !WinHttpCrackUrl(wide_url, 0, 0, &url_comp)) {
        snprintf(event_json, sizeof(event_json),
            "{\"requestId\":%d,\"error\":\"invalid_url\",\"url\":\"%s\"}",
            work->request_id, work->url ? work->url : "");
        host_fire_event(EVENT_HTTP, event_json, NULL, 0);
        goto cleanup;
    }

    is_https = (url_comp.nScheme == INTERNET_SCHEME_HTTPS);

    h_connect = WinHttpConnect(s_session, host_name, url_comp.nPort, 0);
    if (!h_connect) {
        snprintf(event_json, sizeof(event_json),
            "{\"requestId\":%d,\"error\":\"connect_failed\",\"code\":%lu}",
            work->request_id, GetLastError());
        host_fire_event(EVENT_HTTP, event_json, NULL, 0);
        goto cleanup;
    }

    h_request = WinHttpOpenRequest(h_connect, wide_method, url_path,
        NULL, WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES,
        is_https ? WINHTTP_FLAG_SECURE : 0);
    if (!h_request) {
        snprintf(event_json, sizeof(event_json),
            "{\"requestId\":%d,\"error\":\"request_failed\",\"code\":%lu}",
            work->request_id, GetLastError());
        host_fire_event(EVENT_HTTP, event_json, NULL, 0);
        goto cleanup;
    }

    /* Add custom headers */
    if (work->headers && work->headers[0]) {
        wchar_t *wide_headers = utf8_to_wide(work->headers);
        if (wide_headers) {
            WinHttpAddRequestHeaders(h_request, wide_headers, (DWORD)-1,
                WINHTTP_ADDREQ_FLAG_ADD | WINHTTP_ADDREQ_FLAG_REPLACE);
            free(wide_headers);
        }
    }

    /* Track in pending requests */
    EnterCriticalSection(&s_net_lock);
    {
        pending_request_t *pr = find_request(work->request_id);
        if (pr) {
            pr->h_connect = h_connect;
            pr->h_request = h_request;
        }
    }
    LeaveCriticalSection(&s_net_lock);

    if (!WinHttpSendRequest(h_request,
            WINHTTP_NO_ADDITIONAL_HEADERS, 0,
            work->body, (DWORD)work->body_len,
            (DWORD)work->body_len, 0)) {
        snprintf(event_json, sizeof(event_json),
            "{\"requestId\":%d,\"error\":\"send_failed\",\"code\":%lu}",
            work->request_id, GetLastError());
        host_fire_event(EVENT_HTTP, event_json, NULL, 0);
        goto cleanup;
    }

    if (!WinHttpReceiveResponse(h_request, NULL)) {
        snprintf(event_json, sizeof(event_json),
            "{\"requestId\":%d,\"error\":\"receive_failed\",\"code\":%lu}",
            work->request_id, GetLastError());
        host_fire_event(EVENT_HTTP, event_json, NULL, 0);
        goto cleanup;
    }

    WinHttpQueryHeaders(h_request,
        WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
        WINHTTP_HEADER_NAME_BY_INDEX, &status_code, &status_size, NULL);

    /* Read response body */
    buf_size = 16384;
    response_buf = (char *)malloc(buf_size);
    total_read = 0;

    for (;;) {
        DWORD available = 0;
        if (!WinHttpQueryDataAvailable(h_request, &available) || available == 0)
            break;
        if (total_read + available > buf_size) {
            buf_size = (total_read + available) * 2;
            response_buf = (char *)realloc(response_buf, buf_size);
        }
        if (!WinHttpReadData(h_request, response_buf + total_read,
                             available, &bytes_read))
            break;
        total_read += bytes_read;
    }

    response_len = total_read;

    /* Fire @http event with result */
    snprintf(event_json, sizeof(event_json),
        "{\"requestId\":%d,\"status\":%lu,\"ok\":true,\"bodyLength\":%lu}",
        work->request_id, status_code, response_len);
    host_fire_event(EVENT_HTTP, event_json,
                    (const uint8_t *)response_buf, response_len);

cleanup:
    /* Remove from pending */
    EnterCriticalSection(&s_net_lock);
    {
        pending_request_t *pr = find_request(work->request_id);
        if (pr) {
            pr->active = 0;
            pr->h_request = NULL;
            pr->h_connect = NULL;
        }
    }
    LeaveCriticalSection(&s_net_lock);

    if (h_request) WinHttpCloseHandle(h_request);
    if (h_connect) WinHttpCloseHandle(h_connect);
    free(response_buf);
    free(wide_url);
    free(wide_method);
    free(work->url);
    free(work->method);
    free(work->headers);
    free(work->body);
    free(work);
    return 0;
}
#endif /* _WIN32 */

int host_networking_handler(int method_id, const char *args_json,
                            const uint8_t *body, size_t body_len,
                            char **result_json, uint8_t **result_body,
                            size_t *result_body_len)
{
    *result_body = NULL;
    *result_body_len = 0;

    switch (method_id) {
    case NET_REQUEST: {
#ifdef _WIN32
        pending_request_t *pr;
        request_work_t *work;
        HANDLE thread;

        char *url = json_get_string(args_json, "url");
        char *method = json_get_string(args_json, "method");
        char *headers = json_get_string(args_json, "headers");

        HOST_LOG("Networking.request %s %s", method ? method : "GET",
                 url ? url : "(null)");

        if (!s_session || !url) {
            free(url);
            free(method);
            free(headers);
            *result_json = json_result("{\"error\":\"no_session\"}");
            return -1;
        }

        EnterCriticalSection(&s_net_lock);
        pr = alloc_request();
        LeaveCriticalSection(&s_net_lock);

        if (!pr) {
            free(url);
            free(method);
            free(headers);
            *result_json = json_result("{\"error\":\"too_many_requests\"}");
            return -1;
        }

        work = (request_work_t *)calloc(1, sizeof(request_work_t));
        work->request_id = pr->request_id;
        work->url = url;
        work->method = method;
        work->headers = headers;
        if (body && body_len > 0) {
            work->body = (uint8_t *)malloc(body_len);
            memcpy(work->body, body, body_len);
            work->body_len = body_len;
        }

        thread = CreateThread(NULL, 0, http_request_thread, work, 0, NULL);
        if (thread) CloseHandle(thread);

        *result_json = json_result("{\"requestId\":%d}", pr->request_id);
#else
        HOST_LOG("Networking.request (no-op on non-Windows)");
        *result_json = json_result("{\"error\":\"not_available\"}");
#endif
        return 0;
    }
    case NET_CANCEL: {
        int req_id = json_get_int(args_json, "requestId", -1);
        HOST_LOG("Networking.cancel %d", req_id);
#ifdef _WIN32
        EnterCriticalSection(&s_net_lock);
        {
            pending_request_t *pr = find_request(req_id);
            if (pr && pr->h_request) {
                WinHttpCloseHandle(pr->h_request);
                pr->h_request = NULL;
                pr->active = 0;
            }
        }
        LeaveCriticalSection(&s_net_lock);
#endif
        *result_json = json_result("{\"ok\":true}");
        return 0;
    }
    case NET_UPLOAD: {
        HOST_LOG("Networking.upload (stub)");
        *result_json = json_result("{\"error\":\"not_implemented\"}");
        return 0;
    }
    default:
        *result_json = json_result(
            "{\"error\":\"unknown_method\",\"module\":43,\"method\":%d}",
            method_id);
        return -1;
    }
}
