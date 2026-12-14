/*
 * wp_http.cpp — WP8.1 HTTP client using Windows::Web::Http::HttpClient
 *
 * C++/CX wrapper exposing a C API for host_networking.c.
 * Each request runs asynchronously via create_task; the response callback
 * fires on a threadpool thread (host_send_event is thread-safe).
 */
#include "pch.h"
#include "wp_http.h"

#include <collection.h>
#include <ppltasks.h>
#include <string.h>
#include <stdlib.h>
#include <stdio.h>

using namespace concurrency;
using namespace Platform;
using namespace Windows::Foundation;
using namespace Windows::Web::Http;
using namespace Windows::Web::Http::Headers;
using namespace Windows::Storage::Streams;

static char *strdup_safe(const char *s);
static wp_http_response_cb s_callback;
static void *s_callback_ctx;

/* Convert narrow string to Platform::String^ */
static String^ to_pstring(const char *s, size_t len)
{
    if (!s || len == 0) return ref new String();
    int wlen = MultiByteToWideChar(CP_UTF8, 0, s, (int)len, NULL, 0);
    wchar_t *buf = (wchar_t *)_alloca((wlen + 1) * sizeof(wchar_t));
    MultiByteToWideChar(CP_UTF8, 0, s, (int)len, buf, wlen);
    buf[wlen] = L'\0';
    return ref new String(buf);
}

static String^ to_pstring_c(const char *s)
{
    return s ? to_pstring(s, strlen(s)) : ref new String();
}

/* Convert Platform::String^ to malloc'd narrow string */
static char *from_pstring(String^ ps)
{
    if (!ps || ps->Length() == 0) {
        char *e = (char *)malloc(1);
        e[0] = '\0';
        return e;
    }
    int len = WideCharToMultiByte(CP_UTF8, 0, ps->Data(), ps->Length(),
                                   NULL, 0, NULL, NULL);
    char *buf = (char *)malloc(len + 1);
    WideCharToMultiByte(CP_UTF8, 0, ps->Data(), ps->Length(),
                         buf, len, NULL, NULL);
    buf[len] = '\0';
    return buf;
}

/* "hr=0x80072f8f <message>": WinRT messages are often empty, and the
   HRESULT is what tells a TLS/certificate failure from a DNS one. */
static char *describe_exception(Exception^ ex)
{
    char *m = from_pstring(ex->Message);
    size_t n = strlen(m) + 32;
    char *out = (char *)malloc(n);
    _snprintf(out, n, "hr=0x%08x %s", (unsigned)ex->HResult, m);
    out[n - 1] = 0;
    for (char *p = out; *p; p++) if (*p == '\r' || *p == '\n') *p = ' ';
    free(m);
    return out;
}

extern "C" void host_log(const char *msg);

/* Diagnostic: one plain GET, result goes to the log only.  Used to find
   out whether this phone's TLS stack and root store can reach a host. */
extern "C" void wp_http_selftest(const char *url)
{
    char *u = strdup_safe(url);
    try {
        auto client = ref new HttpClient();
        auto message = ref new HttpRequestMessage(HttpMethod::Get, ref new Uri(to_pstring_c(url)));
        create_task(client->SendRequestAsync(message, HttpCompletionOption::ResponseContentRead))
        .then([u](task<HttpResponseMessage^> t) {
            char lb[500];
            try {
                auto resp = t.get();
                auto buffer = create_task(resp->Content->ReadAsBufferAsync()).get();
                _snprintf(lb, sizeof(lb), "[net-selftest] GET %s -> status %d, %u bytes",
                          u, (int)resp->StatusCode, (unsigned)buffer->Length);
            } catch (Exception^ ex) {
                char *m = describe_exception(ex);
                _snprintf(lb, sizeof(lb), "[net-selftest] GET %s FAILED: %s", u, m);
                free(m);
            }
            lb[sizeof(lb) - 1] = 0;
            host_log(lb);
            free(u);
        }, task_continuation_context::use_arbitrary());
    } catch (Exception^ ex) {
        char lb[500];
        char *m = describe_exception(ex);
        _snprintf(lb, sizeof(lb), "[net-selftest] GET %s FAILED early: %s", url, m);
        lb[sizeof(lb) - 1] = 0;
        host_log(lb);
        free(m);
        free(u);
    }
}

void wp_http_init(wp_http_response_cb cb, void *ctx)
{
    s_callback = cb;
    s_callback_ctx = ctx;
}

static void free_request(wp_http_request_t *req)
{
    int i;
    free(req->url);
    for (i = 0; i < req->hdr_count; i++) {
        free(req->hdr_names[i]);
        free(req->hdr_values[i]);
    }
    free(req->hdr_names);
    free(req->hdr_values);
    free(req->body);
    for (i = 0; i < req->nwanted; i++)
        free(req->wanted_resp_hdrs[i]);
    free(req->wanted_resp_hdrs);
    free(req);
}

static bool header_wanted(const char *name, wp_http_request_t *req)
{
    int i;
    size_t nlen = strlen(name);
    for (i = 0; i < req->nwanted; i++) {
        if (!req->wanted_resp_hdrs[i]) continue;
        size_t wlen = strlen(req->wanted_resp_hdrs[i]);
        if (wlen != nlen) continue;
        size_t j;
        bool eq = true;
        for (j = 0; j < nlen; j++) {
            char a = name[j], b = req->wanted_resp_hdrs[i][j];
            if (a >= 'A' && a <= 'Z') a += 32;
            if (b >= 'A' && b <= 'Z') b += 32;
            if (a != b) { eq = false; break; }
        }
        if (eq) return true;
    }
    return false;
}

static char *strdup_safe(const char *s)
{
    if (!s) return NULL;
    size_t len = strlen(s);
    char *d = (char *)malloc(len + 1);
    memcpy(d, s, len + 1);
    return d;
}

static void send_attempt(wp_http_request_t *req, int attempt);

/* A request that never got as far as a connection (the phone answers a
   POST on a pooled connection the server has since closed with
   ERROR_INTERNET_CANNOT_CONNECT, where it would quietly reconnect for a
   GET) is safe to send again: nothing of it reached the server.  Requests
   that change nothing are sent again after a dropped connection too.
   Says what failed, by header names only: values carry credentials. */
static bool try_again(wp_http_request_t *req, int attempt, Exception^ ex)
{
    unsigned hr = (unsigned)ex->HResult;
    bool reads = _stricmp(req->method, "GET") == 0 || _stricmp(req->method, "HEAD") == 0;
    bool again = attempt < 2 &&
                 (hr == 0x80072EFD ||                       /* cannot connect */
                  (reads && (hr == 0x80072EFE ||            /* connection aborted */
                             hr == 0x80072EE2)));           /* timed out */
    char lb[600];
    int n = _snprintf(lb, sizeof(lb) - 1, "[net] #%d %s failed (hr=0x%08x, attempt %d)%s; headers:",
                      (int)req->id, req->method, hr, attempt + 1, again ? ", sending it again" : "");
    for (int i = 0; n > 0 && i < req->hdr_count && n < (int)sizeof(lb) - 80; i++)
        n += _snprintf(lb + n, sizeof(lb) - 1 - n, " %.60s", req->hdr_names[i] ? req->hdr_names[i] : "?");
    lb[sizeof(lb) - 1] = 0;
    host_log(lb);
    return again;
}

void wp_http_send(wp_http_request_t *req_in)
{
    /* Deep-copy the request so we own it on the async path */
    wp_http_request_t *req = (wp_http_request_t *)malloc(sizeof(*req));
    memset(req, 0, sizeof(*req));
    req->id = req_in->id;
    memcpy(req->method, req_in->method, sizeof(req->method));
    req->url = strdup_safe(req_in->url);
    req->follow_redirects = req_in->follow_redirects;

    if (req_in->hdr_count > 0 && req_in->hdr_names && req_in->hdr_values) {
        req->hdr_count = req_in->hdr_count;
        req->hdr_names = (char **)calloc(req->hdr_count, sizeof(char *));
        req->hdr_values = (char **)calloc(req->hdr_count, sizeof(char *));
        for (int i = 0; i < req->hdr_count; i++) {
            req->hdr_names[i] = strdup_safe(req_in->hdr_names[i]);
            req->hdr_values[i] = strdup_safe(req_in->hdr_values[i]);
        }
    }

    if (req_in->body && req_in->body_len > 0) {
        req->body = (uint8_t *)malloc(req_in->body_len);
        memcpy(req->body, req_in->body, req_in->body_len);
        req->body_len = req_in->body_len;
    }

    if (req_in->nwanted > 0 && req_in->wanted_resp_hdrs) {
        req->nwanted = req_in->nwanted;
        req->wanted_resp_hdrs = (char **)calloc(req->nwanted, sizeof(char *));
        for (int i = 0; i < req->nwanted; i++)
            req->wanted_resp_hdrs[i] = strdup_safe(req_in->wanted_resp_hdrs[i]);
    }

    send_attempt(req, 0);
}

/* Sends req, which it owns, and answers the callback once. */
static void send_attempt(wp_http_request_t *req, int attempt)
{
    try {
        auto client = ref new HttpClient();
        auto uri = ref new Uri(to_pstring_c(req->url));

        HttpMethod^ method = HttpMethod::Get;
        if (_stricmp(req->method, "POST") == 0) method = HttpMethod::Post;
        else if (_stricmp(req->method, "PUT") == 0) method = HttpMethod::Put;
        else if (_stricmp(req->method, "DELETE") == 0) method = HttpMethod::Delete;
        else if (_stricmp(req->method, "PATCH") == 0) method = HttpMethod::Patch;
        else if (_stricmp(req->method, "HEAD") == 0) method = HttpMethod::Head;

        auto message = ref new HttpRequestMessage(method, uri);

        /* Set request headers */
        for (int i = 0; i < req->hdr_count; i++) {
            auto name = to_pstring_c(req->hdr_names[i]);
            auto val = to_pstring_c(req->hdr_values[i]);
            if (!message->Headers->TryAppendWithoutValidation(name, val)) {
                if (message->Content)
                    message->Content->Headers->TryAppendWithoutValidation(name, val);
            }
        }

        /* Set request body */
        if (req->body && req->body_len > 0) {
            auto writer = ref new DataWriter();
            writer->WriteBytes(ref new Array<uint8_t>(req->body, (unsigned)req->body_len));
            auto buf = writer->DetachBuffer();
            message->Content = ref new HttpBufferContent(buf);

            /* Re-apply content headers */
            for (int i = 0; i < req->hdr_count; i++) {
                if (_stricmp(req->hdr_names[i], "content-type") == 0) {
                    message->Content->Headers->TryAppendWithoutValidation(
                        to_pstring_c(req->hdr_names[i]),
                        to_pstring_c(req->hdr_values[i]));
                }
            }
        }

        int32_t req_id = req->id;
        ULONGLONG began = GetTickCount64();

        create_task(client->SendRequestAsync(message,
                    HttpCompletionOption::ResponseContentRead))
        .then([req, req_id, attempt, began](task<HttpResponseMessage^> sendTask) {
            HttpResponseMessage^ response;
            try {
                response = sendTask.get();
                {
                    char lb[96];
                    _snprintf_s(lb, sizeof(lb), _TRUNCATE, "[net] #%d answered after %u ms", (int)req_id,
                                (unsigned)(GetTickCount64() - began));
                    host_log(lb);
                }
            } catch (Exception^ ex) {
                if (try_again(req, attempt, ex)) {
                    Sleep(250 * (attempt + 1));
                    send_attempt(req, attempt + 1);
                    return;
                }
                char *msg = describe_exception(ex);
                if (s_callback)
                    s_callback(req_id, 0, NULL, NULL, 0, NULL, 0, msg, s_callback_ctx);
                free(msg);
                free_request(req);
                return;
            }

            IBuffer^ buffer;
            try {
                buffer = create_task(response->Content->ReadAsBufferAsync()).get();
            } catch (Exception^ ex) {
                char *msg = describe_exception(ex);
                if (s_callback)
                    s_callback(req_id, 0, NULL, NULL, 0, NULL, 0, msg, s_callback_ctx);
                free(msg);
                free_request(req);
                return;
            }

            int status = (int)response->StatusCode;
            auto reader = DataReader::FromBuffer(buffer);
            auto bodyArr = ref new Array<uint8_t>(reader->UnconsumedBufferLength);
            reader->ReadBytes(bodyArr);

            int nhdr = 0;
            const int MAX_RESP_HDRS = 64;
            char *hdr_names[64];
            char *hdr_vals[64];

            auto iter_resp = response->Headers->First();
            while (iter_resp->HasCurrent && nhdr < MAX_RESP_HDRS) {
                char *name = from_pstring(iter_resp->Current->Key);
                if (req->nwanted == 0 || header_wanted(name, req)) {
                    hdr_names[nhdr] = name;
                    hdr_vals[nhdr] = from_pstring(iter_resp->Current->Value);
                    nhdr++;
                } else {
                    free(name);
                }
                iter_resp->MoveNext();
            }

            if (response->Content) {
                auto iter_content = response->Content->Headers->First();
                while (iter_content->HasCurrent && nhdr < MAX_RESP_HDRS) {
                    char *name = from_pstring(iter_content->Current->Key);
                    if (req->nwanted == 0 || header_wanted(name, req)) {
                        hdr_names[nhdr] = name;
                        hdr_vals[nhdr] = from_pstring(iter_content->Current->Value);
                        nhdr++;
                    } else {
                        free(name);
                    }
                    iter_content->MoveNext();
                }
            }

            if (s_callback) {
                s_callback(req_id, status,
                           (const char **)hdr_names, (const char **)hdr_vals, nhdr,
                           bodyArr->Data, bodyArr->Length,
                           NULL, s_callback_ctx);
            }

            for (int i = 0; i < nhdr; i++) {
                free(hdr_names[i]);
                free(hdr_vals[i]);
            }

            free_request(req);
        }, task_continuation_context::use_arbitrary());

    } catch (Exception^ ex) {
        char *msg = describe_exception(ex);
        if (s_callback) {
            s_callback(req->id, 0, NULL, NULL, 0, NULL, 0,
                       msg, s_callback_ctx);
        }
        free(msg);
        free_request(req);
    }
}

void wp_http_cancel(int32_t id)
{
    /* WinRT HttpClient doesn't expose per-request cancellation easily.
       The fire_response callback checks cancelled flag in host_networking. */
    (void)id;
}

void wp_http_shutdown(void)
{
    s_callback = NULL;
    s_callback_ctx = NULL;
}
