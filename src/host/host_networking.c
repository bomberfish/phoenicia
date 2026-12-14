#include "msvc_compat.h"
/*
 * Host module: Networking (43) — Binary wire protocol
 *
 * Methods:
 *   167 = cancel (Id)
 *   168 = request (Id, Method, Url, Headers, FollowRedirects, ResponseHeaders + body)
 *
 * Response delivered as host event 321 with wire args:
 *   Id(417), Status(430), Headers(423 as map tag 10), Error(403)
 *   body = HTTP response body
 *
 * Wire keys: Id=417, Method=421, Url=422, Headers=423,
 *            ResponseHeaders=424, FollowRedirects=425, Status=430, Error=403
 */
#include "bridge.h"
#include "bridge_modules.h"
#include "wire.h"

#include <stdlib.h>
#include <string.h>
#include <stdio.h>

extern void host_log(const char *msg);

extern void host_send_event(uint16_t event_id,
                            const uint8_t *args, size_t args_len,
                            const uint8_t *body, size_t body_len);

#define MAX_PENDING 64
#define MAX_HDRS    64
#define MAX_URL_LEN 4096

typedef struct {
    int32_t id;
    int active;
    int cancelled;
} PendingReq;

static PendingReq g_pending[MAX_PENDING];

#ifdef _WIN32
#include <windows.h>
#include "wp_http.h"
static CRITICAL_SECTION g_net_lock;
static int g_lock_init = 0;
#define NET_LOCK()   do { if (!g_lock_init) { InitializeCriticalSectionEx(&g_net_lock, 0, 0); g_lock_init = 1; } EnterCriticalSection(&g_net_lock); } while(0)
#define NET_UNLOCK() LeaveCriticalSection(&g_net_lock)
#else
#include <pthread.h>
static pthread_mutex_t g_net_lock = PTHREAD_MUTEX_INITIALIZER;
#define NET_LOCK()   pthread_mutex_lock(&g_net_lock)
#define NET_UNLOCK() pthread_mutex_unlock(&g_net_lock)
#endif

#ifndef _WIN32
#include <curl/curl.h>
#endif

static PendingReq *find_pending(int32_t id)
{
    int i;
    for (i = 0; i < MAX_PENDING; i++) {
        if (g_pending[i].active && g_pending[i].id == id)
            return &g_pending[i];
    }
    return NULL;
}

static PendingReq *alloc_pending(int32_t id)
{
    int i;
    for (i = 0; i < MAX_PENDING; i++) {
        if (!g_pending[i].active) {
            g_pending[i].id = id;
            g_pending[i].active = 1;
            g_pending[i].cancelled = 0;
            return &g_pending[i];
        }
    }
    return NULL;
}

static void fire_response(int32_t id, int status,
                          const char **hdr_names, const char **hdr_vals,
                          int nhdr,
                          const uint8_t *body, size_t body_len,
                          const char *error)
{
    WireWriter w;
    uint8_t *args;
    size_t args_len;
    int nfields;
    int i;

    nfields = 2; /* Id + Status always */
    if (nhdr > 0) nfields++;
    if (error) nfields++;

    ww_init(&w);
    ww_object(&w, nfields);

    /* Id */
    ww_u16(&w, 417);
    ww_integer(&w, id);

    /* Status */
    ww_u16(&w, 430);
    ww_integer(&w, status);

    /* Headers (map tag 10) */
    if (nhdr > 0) {
        ww_u16(&w, 423);
        ww_u8(&w, 10); /* tag MAP */
        ww_i32(&w, nhdr);
        for (i = 0; i < nhdr; i++) {
            ww_sized_bytes(&w, hdr_names[i], strlen(hdr_names[i]));
            ww_string_c(&w, hdr_vals[i]);
        }
    }

    /* Error */
    if (error) {
        ww_u16(&w, 403);
        ww_string_c(&w, error);
    }

    args = ww_take(&w, &args_len);
    host_send_event(321, args, args_len, body, body_len);
    free(args);
}

/* ---- curl-based HTTP (dev/non-WP8.1) ---- */

#ifndef _WIN32

typedef struct {
    uint8_t *data;
    size_t len;
    size_t cap;
} Buffer;

static size_t write_cb(char *ptr, size_t size, size_t nmemb, void *userdata)
{
    Buffer *buf = (Buffer *)userdata;
    size_t total = size * nmemb;
    size_t need;
    if (buf->len + total > buf->cap) {
        need = (buf->cap == 0) ? 16384 : buf->cap;
        while (need < buf->len + total) need *= 2;
        buf->data = (uint8_t *)realloc(buf->data, need);
        if (!buf->data) return 0;
        buf->cap = need;
    }
    memcpy(buf->data + buf->len, ptr, total);
    buf->len += total;
    return total;
}

typedef struct {
    char **names;
    char **values;
    int count;
    int cap;
    /* Which headers the guest wants */
    char **wanted;
    int nwanted;
} HeaderCollector;

static size_t header_cb(char *ptr, size_t size, size_t nmemb, void *userdata)
{
    HeaderCollector *hc = (HeaderCollector *)userdata;
    size_t total = size * nmemb;
    char *colon;
    size_t nlen;
    int i;
    int match;

    colon = memchr(ptr, ':', total);
    if (!colon) return total;

    nlen = (size_t)(colon - ptr);
    match = 0;
    for (i = 0; i < hc->nwanted; i++) {
        size_t wlen = strlen(hc->wanted[i]);
        if (wlen == nlen) {
            size_t j;
            int eq = 1;
            for (j = 0; j < nlen; j++) {
                char a = ptr[j];
                char b = hc->wanted[i][j];
                if (a >= 'A' && a <= 'Z') a += 32;
                if (b >= 'A' && b <= 'Z') b += 32;
                if (a != b) { eq = 0; break; }
            }
            if (eq) { match = 1; break; }
        }
    }
    if (!match) return total;

    if (hc->count >= hc->cap) {
        hc->cap = hc->cap ? hc->cap * 2 : 16;
        hc->names = (char **)realloc(hc->names, (size_t)hc->cap * sizeof(char *));
        hc->values = (char **)realloc(hc->values, (size_t)hc->cap * sizeof(char *));
    }

    {
        char *name = (char *)malloc(nlen + 1);
        char *vstart;
        size_t vlen;
        char *val;

        memcpy(name, ptr, nlen);
        name[nlen] = '\0';

        vstart = colon + 1;
        while (vstart < ptr + total && *vstart == ' ') vstart++;
        vlen = (size_t)(ptr + total - vstart);
        while (vlen > 0 && (vstart[vlen - 1] == '\r' || vstart[vlen - 1] == '\n'))
            vlen--;

        val = (char *)malloc(vlen + 1);
        memcpy(val, vstart, vlen);
        val[vlen] = '\0';

        hc->names[hc->count] = name;
        hc->values[hc->count] = val;
        hc->count++;
    }

    return total;
}

typedef struct {
    int32_t id;
    char url[MAX_URL_LEN];
    char method[16];
    struct curl_slist *headers;
    uint8_t *req_body;
    size_t req_body_len;
    char **wanted_hdrs;
    int nwanted;
    int follow_redirects;
} CurlWork;

static void *curl_thread(void *arg)
{
    CurlWork *work = (CurlWork *)arg;
    CURL *curl;
    CURLcode res;
    long status = 0;
    Buffer resp_buf;
    HeaderCollector hc;
    PendingReq *pr;
    int was_cancelled;
    int i;

    memset(&resp_buf, 0, sizeof(resp_buf));
    memset(&hc, 0, sizeof(hc));
    hc.wanted = work->wanted_hdrs;
    hc.nwanted = work->nwanted;

    curl = curl_easy_init();
    if (!curl) {
        fire_response(work->id, 0, NULL, NULL, 0, NULL, 0,
                      "curl init failed");
        goto done;
    }

    curl_easy_setopt(curl, CURLOPT_URL, work->url);
    curl_easy_setopt(curl, CURLOPT_CUSTOMREQUEST, work->method);
    curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, write_cb);
    curl_easy_setopt(curl, CURLOPT_WRITEDATA, &resp_buf);
    curl_easy_setopt(curl, CURLOPT_HEADERFUNCTION, header_cb);
    curl_easy_setopt(curl, CURLOPT_HEADERDATA, &hc);
    curl_easy_setopt(curl, CURLOPT_TIMEOUT, 30L);
    curl_easy_setopt(curl, CURLOPT_NOSIGNAL, 1L);

    if (work->follow_redirects)
        curl_easy_setopt(curl, CURLOPT_FOLLOWLOCATION, 1L);

    if (work->headers)
        curl_easy_setopt(curl, CURLOPT_HTTPHEADER, work->headers);

    if (work->req_body && work->req_body_len > 0) {
        curl_easy_setopt(curl, CURLOPT_POSTFIELDS, work->req_body);
        curl_easy_setopt(curl, CURLOPT_POSTFIELDSIZE, (long)work->req_body_len);
    }

    res = curl_easy_perform(curl);

    NET_LOCK();
    pr = find_pending(work->id);
    was_cancelled = (!pr || pr->cancelled);
    if (pr) pr->active = 0;
    NET_UNLOCK();

    if (was_cancelled) goto done;

    if (res != CURLE_OK) {
        fire_response(work->id, 0, NULL, NULL, 0, NULL, 0,
                      "HTTP transport failed");
    } else {
        curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &status);
        fire_response(work->id, (int)status,
                      (const char **)hc.names, (const char **)hc.values,
                      hc.count,
                      resp_buf.data, resp_buf.len, NULL);
    }

done:
    if (curl) curl_easy_cleanup(curl);
    if (work->headers) curl_slist_free_all(work->headers);
    free(work->req_body);
    for (i = 0; i < work->nwanted; i++)
        free(work->wanted_hdrs[i]);
    free(work->wanted_hdrs);
    for (i = 0; i < hc.count; i++) {
        free(hc.names[i]);
        free(hc.values[i]);
    }
    free(hc.names);
    free(hc.values);
    free(resp_buf.data);
    free(work);
    return NULL;
}

#endif /* !_WIN32 */

/* Extract a NUL-terminated copy from a Wv string. Caller frees. */
static char *wv_strdup(const Wv *v)
{
    char *s;
    if (!v || v->tag != WV_STR) return NULL;
    s = (char *)malloc((size_t)v->v.str.len + 1);
    if (!s) return NULL;
    memcpy(s, v->v.str.data, (size_t)v->v.str.len);
    s[v->v.str.len] = '\0';
    return s;
}

/* Starts the request a frame describes.  body is what to send (the
   frame's own body for request, the file's bytes for upload);
   content_type, when given, is added unless the guest set one. */
static void start_request(const FrameHdr *hdr, const uint8_t *body, size_t body_len,
                          const char *content_type)
{
    WireArena arena;
    Wv decoded;
    const Wv *id_val, *method_val, *url_val, *headers_val;
    const Wv *follow_val, *resp_hdrs_val;
    int32_t id;
    PendingReq *pr;

    wire_arena_init(&arena, 8192);
    if (wire_decode_value(hdr->args, hdr->args_len, &arena, &decoded) != 0) {
        wire_arena_free(&arena);
        return;
    }

    id_val = wv_obj_get(&decoded, 417);
    if (!id_val || id_val->tag != WV_I32) {
        wire_arena_free(&arena);
        return;
    }
    id = id_val->v.i32;

    method_val = wv_obj_get(&decoded, 421);
    url_val = wv_obj_get(&decoded, 422);
    headers_val = wv_obj_get(&decoded, 423);
    follow_val = wv_obj_get(&decoded, 425);
    resp_hdrs_val = wv_obj_get(&decoded, 424);

    if (!url_val || url_val->tag != WV_STR) {
        fire_response(id, 0, NULL, NULL, 0, NULL, 0, "Invalid HTTP request");
        wire_arena_free(&arena);
        return;
    }

    NET_LOCK();
    pr = alloc_pending(id);
    NET_UNLOCK();

    if (!pr) {
        fire_response(id, 0, NULL, NULL, 0, NULL, 0, "Too many pending requests");
        wire_arena_free(&arena);
        return;
    }

#ifndef _WIN32
    {
        CurlWork *work;
        char *mstr;
        int32_t i;
        pthread_t th;
        pthread_attr_t attr;

        work = (CurlWork *)calloc(1, sizeof(CurlWork));
        work->id = id;

        /* URL */
        {
            size_t ulen = (size_t)url_val->v.str.len;
            if (ulen >= MAX_URL_LEN) ulen = MAX_URL_LEN - 1;
            memcpy(work->url, url_val->v.str.data, ulen);
            work->url[ulen] = '\0';
        }

        /* Method */
        mstr = wv_strdup(method_val);
        if (mstr) {
            size_t mlen = strlen(mstr);
            if (mlen >= sizeof(work->method)) mlen = sizeof(work->method) - 1;
            memcpy(work->method, mstr, mlen);
            work->method[mlen] = '\0';
            free(mstr);
        } else {
            memcpy(work->method, "GET", 4);
        }

        /* FollowRedirects (default true) */
        work->follow_redirects = 1;
        if (follow_val && follow_val->tag == WV_BOOL && !follow_val->v.boolean)
            work->follow_redirects = 0;

        /* Request headers: array of [name, value] pairs */
        work->headers = NULL;
        if (headers_val && headers_val->tag == WV_ARR) {
            for (i = 0; i < headers_val->v.arr.n; i++) {
                const Wv *pair = &headers_val->v.arr.items[i];
                char *hname, *hval;
                char *line;
                size_t line_len;
                if (pair->tag != WV_ARR || pair->v.arr.n != 2) continue;
                hname = wv_strdup(&pair->v.arr.items[0]);
                hval = wv_strdup(&pair->v.arr.items[1]);
                if (hname && hval) {
                    line_len = strlen(hname) + 2 + strlen(hval) + 1;
                    line = (char *)malloc(line_len);
                    sprintf(line, "%s: %s", hname, hval);
                    work->headers = curl_slist_append(work->headers, line);
                    free(line);
                }
                free(hname);
                free(hval);
            }
        }

        /* Wanted response headers */
        work->wanted_hdrs = NULL;
        work->nwanted = 0;
        if (resp_hdrs_val && resp_hdrs_val->tag == WV_ARR &&
            resp_hdrs_val->v.arr.n > 0) {
            work->nwanted = resp_hdrs_val->v.arr.n;
            work->wanted_hdrs = (char **)calloc((size_t)work->nwanted,
                                                 sizeof(char *));
            for (i = 0; i < resp_hdrs_val->v.arr.n; i++) {
                char *s = wv_strdup(&resp_hdrs_val->v.arr.items[i]);
                if (s) {
                    /* lowercase for comparison */
                    char *p;
                    for (p = s; *p; p++) {
                        if (*p >= 'A' && *p <= 'Z') *p += 32;
                    }
                }
                work->wanted_hdrs[i] = s;
            }
        }

        /* Request body */
        if (body && body_len > 0) {
            work->req_body = (uint8_t *)malloc(body_len);
            if (work->req_body) {
                memcpy(work->req_body, body, body_len);
                work->req_body_len = body_len;
            }
        }

        pthread_attr_init(&attr);
        pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_DETACHED);
        pthread_create(&th, &attr, curl_thread, work);
        pthread_attr_destroy(&attr);
    }
#else
    /* WP8.1: use Windows::Web::Http via wp_http.cpp */
    {
        wp_http_request_t req;
        char *mstr;
        int32_t i;

        memset(&req, 0, sizeof(req));
        req.id = id;

        /* URL */
        {
            size_t ulen = (size_t)url_val->v.str.len;
            req.url = (char *)malloc(ulen + 1);
            memcpy(req.url, url_val->v.str.data, ulen);
            req.url[ulen] = '\0';
        }

        /* Method */
        mstr = wv_strdup(method_val);
        if (mstr) {
            size_t mlen = strlen(mstr);
            if (mlen >= sizeof(req.method)) mlen = sizeof(req.method) - 1;
            memcpy(req.method, mstr, mlen);
            req.method[mlen] = '\0';
            free(mstr);
        } else {
            memcpy(req.method, "GET", 4);
        }

        /* FollowRedirects */
        req.follow_redirects = 1;
        if (follow_val && follow_val->tag == WV_BOOL && !follow_val->v.boolean)
            req.follow_redirects = 0;

        /* Request headers: array of [name, value] pairs */
        req.hdr_names = NULL;
        req.hdr_values = NULL;
        req.hdr_count = 0;
        if (headers_val && headers_val->tag == WV_ARR && headers_val->v.arr.n > 0) {
            int max_hdrs = headers_val->v.arr.n;
            if (max_hdrs > MAX_HDRS) max_hdrs = MAX_HDRS;
            req.hdr_names = (char **)calloc(max_hdrs, sizeof(char *));
            req.hdr_values = (char **)calloc(max_hdrs, sizeof(char *));
            for (i = 0; i < headers_val->v.arr.n && req.hdr_count < max_hdrs; i++) {
                const Wv *pair = &headers_val->v.arr.items[i];
                if (pair->tag != WV_ARR || pair->v.arr.n != 2) continue;
                char *hname = wv_strdup(&pair->v.arr.items[0]);
                char *hval = wv_strdup(&pair->v.arr.items[1]);
                if (hname && hval) {
                    req.hdr_names[req.hdr_count] = hname;
                    req.hdr_values[req.hdr_count] = hval;
                    req.hdr_count++;
                } else {
                    free(hname);
                    free(hval);
                }
            }
        }

        if (content_type) {
            int has = 0;
            for (i = 0; i < req.hdr_count; i++)
                if (_stricmp(req.hdr_names[i], "content-type") == 0) has = 1;
            if (!has) {
                char **nn = (char **)realloc(req.hdr_names, (size_t)(req.hdr_count + 1) * sizeof(char *));
                char **nv = nn ? (char **)realloc(req.hdr_values, (size_t)(req.hdr_count + 1) * sizeof(char *)) : NULL;
                if (nn) req.hdr_names = nn;
                if (nv) {
                    req.hdr_values = nv;
                    req.hdr_names[req.hdr_count] = _strdup("Content-Type");
                    req.hdr_values[req.hdr_count] = _strdup(content_type);
                    req.hdr_count++;
                }
            }
        }

        /* Wanted response headers */
        req.wanted_resp_hdrs = NULL;
        req.nwanted = 0;
        if (resp_hdrs_val && resp_hdrs_val->tag == WV_ARR &&
            resp_hdrs_val->v.arr.n > 0) {
            req.nwanted = resp_hdrs_val->v.arr.n;
            req.wanted_resp_hdrs = (char **)calloc(req.nwanted, sizeof(char *));
            for (i = 0; i < resp_hdrs_val->v.arr.n; i++) {
                char *s = wv_strdup(&resp_hdrs_val->v.arr.items[i]);
                if (s) {
                    char *p;
                    for (p = s; *p; p++)
                        if (*p >= 'A' && *p <= 'Z') *p += 32;
                }
                req.wanted_resp_hdrs[i] = s;
            }
        }

        /* Request body */
        req.body = NULL;
        req.body_len = 0;
        if (body && body_len > 0) {
            req.body = (uint8_t *)malloc(body_len);
            if (req.body) {
                memcpy(req.body, body, body_len);
                req.body_len = body_len;
            }
        }

        /* Log the request line only: never headers or bodies, they carry
           credentials and tokens. */
        {
            char lb[400];
            const char *q = strchr(req.url, '?');
            int ulen = q ? (int)(q - req.url) : (int)strlen(req.url);
            if (ulen > 300) ulen = 300;
            snprintf(lb, sizeof(lb), "[net] #%d %s %.*s%s (%d headers, %u byte body)",
                     (int)id, req.method, ulen, req.url, q ? "?..." : "",
                     req.hdr_count, (unsigned)req.body_len);
            host_log(lb);
        }
        /* A message search's body (its filters and tabs, no credentials):
           the tabs request is refused for a value in it, and the log has to
           show what the guest put there. */
        if (req.body && req.body_len > 1 && strstr(req.url, "/messages/search")) {
            char lb[1100];
            size_t i, n = req.body_len < 1000 ? req.body_len : 1000;
            int at = snprintf(lb, sizeof(lb), "[net] #%d search body: ", (int)id);
            for (i = 0; i < n && at < (int)sizeof(lb) - 1; i++)
                lb[at++] = (req.body[i] >= 32 && req.body[i] < 127) ? (char)req.body[i] : '.';
            lb[at] = 0;
            host_log(lb);
            {
                /* The guest asks for the Files tab with has ["init"],
                   which the server refuses (ENUM_TYPE_COERCE), and with
                   it the whole tabs request: every tab shows its error.
                   The value is "file".  Where "init" comes from is not
                   known yet: the library's has-name table and its string
                   read "file" in memory at every search.  Same length,
                   so it is put right in place. */
                static const char bad[] = "\"has\":[\"init\"]";
                size_t blen = sizeof(bad) - 1, k;
                int fixed = 0;
                for (k = 0; k + blen <= req.body_len; k++) {
                    if (req.body[k] == '"' && memcmp(req.body + k, bad, blen) == 0) {
                        memcpy(req.body + k + 8, "file", 4);   /* after "has":[" */
                        fixed++;
                        k += blen - 1;
                    }
                }
                if (fixed) {
                    snprintf(lb, sizeof(lb), "[net] #%d search: has \"init\" sent as \"file\" (%d)", (int)id, fixed);
                    host_log(lb);
                }
            }
        }
        wp_http_send(&req);
        /* wp_http_send takes a shallow copy — its async callback
           owns the malloc'd data and calls free_request(). Do NOT
           free here or the async path hits use-after-free. */
    }
#endif

    wire_arena_free(&arena);
}

static void handle_request(const FrameHdr *hdr)
{
    start_request(hdr, hdr->body, hdr->body_len, NULL);
}

#ifdef _WIN32
/* ---- upload (169): a request whose body is a picked file ----
 * {id, method, url, headers, file: handle, contentType, offset,
 * responseHeaders}: the same fields as request plus the file.  The bytes
 * come from the media layer, then it is an ordinary request; the guest
 * hears @upload {id, sent, total} and, when the server has answered, the
 * usual @http. */
#include "wp_media.h"

typedef struct {
    uint8_t *args;
    int32_t  args_len;
    char    *content_type;
    int64_t  offset;
} UploadCtx;

static void upload_progress(int32_t id, int64_t sent, int64_t total)
{
    WireWriter w;
    uint8_t *args;
    size_t args_len;
    ww_init(&w);
    ww_object(&w, 3);
    ww_u16(&w, 417);            /* id */
    ww_integer(&w, id);
    ww_u16(&w, 432);            /* sent */
    ww_long_integer(&w, sent);
    ww_u16(&w, 412);            /* total */
    ww_long_integer(&w, total);
    args = ww_take(&w, &args_len);
    if (args) {
        host_send_event(EVENT_UPLOAD, args, args_len, NULL, 0);
        free(args);
    }
}

static void upload_bytes(int32_t id, const uint8_t *data, size_t len, int64_t total,
                         const char *error, void *ctx)
{
    UploadCtx *u = (UploadCtx *)ctx;
    if (error) {
        fire_response(id, 0, NULL, NULL, 0, NULL, 0, error);
    } else {
        FrameHdr h;
        char lb[120];
        memset(&h, 0, sizeof(h));
        h.kind = 1;
        h.module = 43;
        h.method = 168;
        h.args = u->args;
        h.args_len = u->args_len;
        snprintf(lb, sizeof(lb), "[net] #%d upload: %u bytes of a picked file", (int)id, (unsigned)len);
        host_log(lb);
        upload_progress(id, u->offset, total);
        start_request(&h, data, len, u->content_type ? u->content_type : "application/octet-stream");
        /* the request layer does not report as it sends: say it is all on
           its way, the @http that follows says how it went */
        upload_progress(id, total, total);
    }
    free(u->args);
    free(u->content_type);
    free(u);
}

static void handle_upload(const FrameHdr *hdr)
{
    WireArena arena;
    Wv decoded;
    const Wv *id_val, *file_val, *ct_val, *off_val;
    UploadCtx *u;
    char handle[64];

    wire_arena_init(&arena, 8192);
    if (wire_decode_value(hdr->args, hdr->args_len, &arena, &decoded) != 0) {
        wire_arena_free(&arena);
        return;
    }
    id_val = wv_obj_get(&decoded, 417);
    file_val = wv_obj_get(&decoded, 427);
    ct_val = wv_obj_get(&decoded, 428);
    off_val = wv_obj_get(&decoded, 429);
    if (!id_val || id_val->tag != WV_I32) {
        wire_arena_free(&arena);
        return;
    }
    if (!file_val || file_val->tag != WV_STR || file_val->v.str.len >= (int32_t)sizeof(handle)) {
        fire_response(id_val->v.i32, 0, NULL, NULL, 0, NULL, 0, "bad request: no file");
        wire_arena_free(&arena);
        return;
    }
    memcpy(handle, file_val->v.str.data, (size_t)file_val->v.str.len);
    handle[file_val->v.str.len] = 0;

    u = (UploadCtx *)calloc(1, sizeof(UploadCtx));
    u->args = (uint8_t *)malloc((size_t)hdr->args_len);
    memcpy(u->args, hdr->args, (size_t)hdr->args_len);
    u->args_len = hdr->args_len;
    u->content_type = wv_strdup(ct_val);
    if (off_val && off_val->tag == WV_I32) u->offset = off_val->v.i32;
    else if (off_val && off_val->tag == WV_I64) u->offset = off_val->v.i64;
    if (u->offset < 0) u->offset = 0;
    wp_media_read(id_val->v.i32, handle, u->offset, -1, upload_bytes, u);
    wire_arena_free(&arena);
}
#endif

extern void host_log(const char *msg);

static void handle_cancel(const FrameHdr *hdr)
{
    WireArena arena;
    Wv decoded;
    const Wv *id_val;
    PendingReq *pr;

    wire_arena_init(&arena, 4096);
    if (wire_decode_value(hdr->args, hdr->args_len, &arena, &decoded) != 0) {
        wire_arena_free(&arena);
        return;
    }

    id_val = wv_obj_get(&decoded, 417);
    if (id_val && id_val->tag == WV_I32) {
        NET_LOCK();
        pr = find_pending(id_val->v.i32);
        if (pr) {
            pr->cancelled = 1;
            pr->active = 0;
        }
        NET_UNLOCK();
    }
    wire_arena_free(&arena);
}

static jobject networking_handler(JNIEnv *env, const FrameHdr *hdr, void *ctx)
{
    (void)env;
    (void)ctx;

    switch (hdr->method) {
    case 167: handle_cancel(hdr); break;
    case 168: handle_request(hdr); break;
#ifdef _WIN32
    case 169: handle_upload(hdr); break;
#endif
    default: break;
    }
    return NULL;
}

#ifdef _WIN32
static void wp_http_response_handler(int32_t id, int status,
                                      const char **hdr_names,
                                      const char **hdr_vals, int nhdr,
                                      const uint8_t *body, size_t body_len,
                                      const char *error, void *ctx)
{
    PendingReq *pr;
    (void)ctx;

    NET_LOCK();
    pr = find_pending(id);
    if (pr) {
        if (pr->cancelled) {
            pr->active = 0;
            NET_UNLOCK();
            return;
        }
        pr->active = 0;
    }
    NET_UNLOCK();

    {
        char lb[300];
        snprintf(lb, sizeof(lb), "[net] #%d -> status %d, %u byte body%s%.160s",
                 (int)id, status, (unsigned)body_len,
                 error ? ", error: " : "", error ? error : "");
        host_log(lb);
    }
    /* A refusal (4xx) with a JSON body: Discord's reason, {"message", "code",
       "errors"}, which names fields and says what is wrong with them.  It
       carries no credentials; a success's body (the user's data) is never
       logged. */
    if (status >= 400 && status < 500 && body && body_len > 1 && body[0] == '{') {
        char lb[420];
        size_t i, n = body_len < 360 ? body_len : 360;
        int at = snprintf(lb, sizeof(lb), "[net] #%d refused: ", (int)id);
        for (i = 0; i < n && at < (int)sizeof(lb) - 1; i++)
            lb[at++] = (body[i] >= 32 && body[i] < 127) ? (char)body[i] : '.';
        lb[at] = 0;
        host_log(lb);
    }
    fire_response(id, status, hdr_names, hdr_vals, nhdr, body, body_len, error);
}
#endif

void host_networking_register(void)
{
#ifndef _WIN32
    curl_global_init(CURL_GLOBAL_DEFAULT);
#else
    wp_http_init(wp_http_response_handler, NULL);
#endif
    bridge_register_module(43, networking_handler, NULL);
}
