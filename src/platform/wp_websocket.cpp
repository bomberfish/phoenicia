/*
 * wp_websocket.cpp — WP8.1 WebSocket using MessageWebSocket
 *
 * Implements the host_websocket_set_ops() platform interface.
 * Each socket ID maps to a MessageWebSocket^ with event handlers.
 */
#include "pch.h"
#include "wp_websocket.h"
#include "host_websocket.h"
#include "ws_inflate.h"

#include <collection.h>
#include <ppltasks.h>
#include <stdlib.h>
#include <string.h>
#include <stdio.h>

using namespace concurrency;
using namespace Platform;
using namespace Windows::Foundation;
using namespace Windows::Networking::Sockets;
using namespace Windows::Storage::Streams;

extern "C" void host_log(const char *msg);

#define MAX_SOCKETS 16

/* Log the first few received frames of each kind (size + leading bytes). */
static void log_rx(int32_t id, const char *kind, const uint8_t *p, size_t len)
{
    static volatile LONG s_n = 0;
    char lb[200];
    int n, i;
    if (s_n >= 60) return;
    InterlockedIncrement(&s_n);
    n = _snprintf_s(lb, sizeof(lb), _TRUNCATE, "[ws] rx id=%d %s %u bytes:", (int)id, kind, (unsigned)len);
    for (i = 0; i < 16 && (size_t)i < len && n > 0 && n < (int)sizeof(lb) - 4; i++)
        n += _snprintf_s(lb + n, sizeof(lb) - n, _TRUNCATE, " %02x", p[i]);
    host_log(lb);
}

struct WpSocket {
    int32_t id;
    int active;
    MessageWebSocket^ socket;
    DataWriter^ writer;
    /* "compress=zlib-stream": the host inflates, as the guest expects. */
    int open_sent;          /* the guest has been told the socket is open */
    WsInflate *inflater;
    uint8_t *pending;
    size_t pending_len, pending_cap;
};

#define WS_MAX_MESSAGE (64u * 1024u * 1024u)

static WpSocket s_sockets[MAX_SOCKETS];
static CRITICAL_SECTION s_ws_lock;
static int s_lock_init = 0;

#define WS_LOCK()   do { if (!s_lock_init) { InitializeCriticalSectionEx(&s_ws_lock, 0, 0); s_lock_init = 1; } EnterCriticalSection(&s_ws_lock); } while(0)
#define WS_UNLOCK() LeaveCriticalSection(&s_ws_lock)

static WpSocket *find_socket(int32_t id)
{
    int i;
    for (i = 0; i < MAX_SOCKETS; i++) {
        if (s_sockets[i].active && s_sockets[i].id == id)
            return &s_sockets[i];
    }
    return NULL;
}

static WpSocket *alloc_socket(int32_t id)
{
    int i;
    for (i = 0; i < MAX_SOCKETS; i++) {
        if (!s_sockets[i].active) {
            memset(&s_sockets[i], 0, sizeof(WpSocket));
            s_sockets[i].id = id;
            s_sockets[i].active = 1;
            return &s_sockets[i];
        }
    }
    return NULL;
}

static void free_socket(WpSocket *ws)
{
    ws->writer = nullptr;
    ws->socket = nullptr;
    ws_inflate_free(ws->inflater);
    ws->inflater = NULL;
    free(ws->pending);
    ws->pending = NULL;
    ws->pending_len = ws->pending_cap = 0;
    ws->active = 0;
}

static String^ narrow_to_wide(const char *s, size_t len)
{
    if (!s || len == 0) return ref new String();
    int wlen = MultiByteToWideChar(CP_UTF8, 0, s, (int)len, NULL, 0);
    wchar_t *buf = (wchar_t *)_alloca((wlen + 1) * sizeof(wchar_t));
    MultiByteToWideChar(CP_UTF8, 0, s, (int)len, buf, wlen);
    buf[wlen] = L'\0';
    return ref new String(buf);
}

/* The guest must hear "open" before the first message.  The gateway's
 * Hello can reach MessageReceived before the ConnectAsync continuation
 * runs, so whichever comes first announces the socket. */
static void announce_open(int32_t id)
{
    WS_LOCK();
    WpSocket *ws = find_socket(id);
    if (ws && !ws->open_sent) {
        ws->open_sent = 1;
        if (ws->socket && !ws->writer)
            ws->writer = ref new DataWriter(ws->socket->OutputStream);
        /* queued before the lock is let go: the other caller (the connect
           continuation or the first message) must not get its own event
           into the queue ahead of this one */
        host_websocket_event_open(id);
    }
    WS_UNLOCK();
}

/* Compressed transport: collect frames until the zlib sync marker, inflate,
 * and hand the guest the decoded message.  Returns 0 if this socket is not
 * compressed (the caller forwards the bytes untouched). */
static int rx_compressed(int32_t id, const uint8_t *data, size_t len)
{
    uint8_t *out = NULL;
    size_t out_len = 0, wire = 0;
    int rc = 1, bad = 0;
    ULONGLONG t0 = GetTickCount64(), t1;

    WS_LOCK();
    WpSocket *ws = find_socket(id);
    if (!ws || !ws->inflater) {
        WS_UNLOCK();
        return 0;
    }
    if (len > WS_MAX_MESSAGE - ws->pending_len) {
        bad = 1;
    } else {
        if (ws->pending_len + len > ws->pending_cap) {
            size_t cap = ws->pending_cap ? ws->pending_cap : 16384;
            while (cap < ws->pending_len + len) cap *= 2;
            uint8_t *p = (uint8_t *)realloc(ws->pending, cap);
            if (p) { ws->pending = p; ws->pending_cap = cap; } else bad = 1;
        }
        if (!bad) {
            memcpy(ws->pending + ws->pending_len, data, len);
            ws->pending_len += len;
            if (ws->pending_len >= 4 &&
                memcmp(ws->pending + ws->pending_len - 4, "\x00\x00\xff\xff", 4) == 0) {
                wire = ws->pending_len;
                if (ws_inflate_message(ws->inflater, ws->pending, ws->pending_len,
                                       &out, &out_len, WS_MAX_MESSAGE) != 0)
                    bad = 1;
                else
                    rc = 2;
                ws->pending_len = 0;
            }
        }
    }
    if (bad) {
        host_log("[ws] inflate failed, closing socket");
        try { if (ws->socket) ws->socket->Close(1007, ""); } catch (Exception^) {}
    }
    WS_UNLOCK();

    if (rc == 2) {
        static volatile LONG s_n = 0;
        t1 = GetTickCount64();
        if (s_n < 40) {
            char lb[240];
            InterlockedIncrement(&s_n);
            _snprintf_s(lb, sizeof(lb), _TRUNCATE, "[ws] inflated id=%d %u -> %u bytes in %u ms: %.120s",
                        (int)id, (unsigned)wire, (unsigned)out_len, (unsigned)(t1 - t0), "");
            {
                size_t n = strlen(lb), k = out_len < 100 ? out_len : 100, i;
                for (i = 0; i < k && n + 1 < sizeof(lb); i++) {
                    unsigned char ch = out[i];
                    lb[n++] = (ch >= 32 && ch < 127) ? (char)ch : '.';
                }
                lb[n] = 0;
            }
            host_log(lb);
        }
        host_websocket_event_binary_ex(id, out, out_len, (int64_t)wire,
                                       (int64_t)t0, (int64_t)(t1 - t0));
        free(out);
    }
    return 1;
}

/* Platform callbacks for host_websocket_set_ops() */

static int wp_ws_open(int32_t id, const char *url, size_t url_len,
                       const char *origin, size_t origin_len, void *ctx)
{
    (void)ctx;

    WS_LOCK();
    /* Reopening an id replaces the old connection. */
    WpSocket *old = find_socket(id);
    if (old) {
        try { if (old->socket) old->socket->Close(1000, ""); } catch (Exception^) {}
        free_socket(old);
    }
    WpSocket *ws = alloc_socket(id);
    WS_UNLOCK();

    if (!ws) {
        host_websocket_event_error(id, "too many sockets");
        return -1;
    }

    try {
        ws->socket = ref new MessageWebSocket();
        ws->socket->Control->MessageType = SocketMessageType::Utf8;

        /* Set origin header if provided */
        if (origin && origin_len > 0) {
            /* MessageWebSocket doesn't expose Origin directly;
               we set it via SetRequestHeader */
            ws->socket->SetRequestHeader("Origin", narrow_to_wide(origin, origin_len));
        }

        int32_t sock_id = id;

        /* MessageReceived handler */
        ws->socket->MessageReceived +=
            ref new TypedEventHandler<MessageWebSocket^,
                                      MessageWebSocketMessageReceivedEventArgs^>(
                [sock_id](MessageWebSocket^ sender,
                          MessageWebSocketMessageReceivedEventArgs^ args) {
                    try {
                        announce_open(sock_id);
                        auto reader = args->GetDataReader();
                        unsigned int len = reader->UnconsumedBufferLength;

                        if (args->MessageType == SocketMessageType::Utf8) {
                            auto str = reader->ReadString(len);
                            int blen = WideCharToMultiByte(CP_UTF8, 0,
                                str->Data(), str->Length(),
                                NULL, 0, NULL, NULL);
                            char *buf = (char *)malloc(blen);
                            WideCharToMultiByte(CP_UTF8, 0,
                                str->Data(), str->Length(),
                                buf, blen, NULL, NULL);
                            log_rx(sock_id, "text", (const uint8_t *)buf, (size_t)blen);
                            host_websocket_event_text(sock_id,
                                (const uint8_t *)buf, (size_t)blen);
                            free(buf);
                        } else {
                            auto arr = ref new Array<uint8_t>(len);
                            reader->ReadBytes(arr);
                            log_rx(sock_id, "binary", arr->Data, (size_t)len);
                            if (!rx_compressed(sock_id, arr->Data, (size_t)len))
                                host_websocket_event_binary(sock_id,
                                    arr->Data, (size_t)len);
                        }
                    } catch (Exception^ ex) {
                        /* Read errors happen when the connection drops. */
                        char eb[120];
                        _snprintf_s(eb, sizeof(eb), _TRUNCATE, "[ws] rx id=%d failed hr=%08x", (int)sock_id, (unsigned)ex->HResult);
                        host_log(eb);
                    }
                });

        /* Closed handler */
        ws->socket->Closed +=
            ref new TypedEventHandler<IWebSocket^,
                                      WebSocketClosedEventArgs^>(
                [sock_id](IWebSocket^ sender,
                          WebSocketClosedEventArgs^ args) {
                    char reason_buf[256];
                    int rlen = 0;
                    if (args->Reason && args->Reason->Length() > 0) {
                        rlen = WideCharToMultiByte(CP_UTF8, 0,
                            args->Reason->Data(), args->Reason->Length(),
                            reason_buf, sizeof(reason_buf) - 1, NULL, NULL);
                    }
                    reason_buf[rlen] = '\0';

                    host_websocket_event_close(sock_id,
                        (int32_t)args->Code,
                        reason_buf, (size_t)rlen);

                    WS_LOCK();
                    WpSocket *s = find_socket(sock_id);
                    if (s) free_socket(s);
                    WS_UNLOCK();
                });

        /* Build URI.  The host has an inflate but no Zstandard decoder, so a
           request for zstd-stream is turned into zlib-stream; either way the
           guest receives decoded messages. */
        char *url_z = (char *)malloc(url_len + 16);
        memcpy(url_z, url, url_len);
        url_z[url_len] = '\0';
        {
            char *z = strstr(url_z, "compress=zstd-stream");
            if (z) memcpy(z, "compress=zlib-stream", 20);
            if (strstr(url_z, "compress=zlib-stream")) {
                WS_LOCK();
                ws->inflater = ws_inflate_new();
                WS_UNLOCK();
                host_log(z ? "[ws] transport compression: zstd-stream requested, using zlib-stream"
                           : "[ws] transport compression: zlib-stream");
            }
        }
        auto uri = ref new Uri(narrow_to_wide(url_z, strlen(url_z)));
        free(url_z);

        create_task(ws->socket->ConnectAsync(uri))
        .then([ws, sock_id](task<void> prev) {
            try {
                prev.get();
                /* Connected: set up the writer and tell the guest */
                announce_open(sock_id);
            } catch (Exception^ ex) {
                char buf[512];
                int len = WideCharToMultiByte(CP_UTF8, 0,
                    ex->Message->Data(), ex->Message->Length(),
                    buf, sizeof(buf) - 1, NULL, NULL);
                buf[len] = '\0';

                host_websocket_event_error(sock_id, buf);

                WS_LOCK();
                WpSocket *s = find_socket(sock_id);
                if (s) free_socket(s);
                WS_UNLOCK();
            }
        }, task_continuation_context::use_arbitrary());

    } catch (Exception^ ex) {
        char buf[512];
        int len = WideCharToMultiByte(CP_UTF8, 0,
            ex->Message->Data(), ex->Message->Length(),
            buf, sizeof(buf) - 1, NULL, NULL);
        buf[len] = '\0';

        host_websocket_event_error(id, buf);

        WS_LOCK();
        if (ws) free_socket(ws);
        WS_UNLOCK();
        return -1;
    }

    return 0;
}

static void wp_ws_close(int32_t id, int32_t code, void *ctx)
{
    (void)ctx;

    WS_LOCK();
    WpSocket *ws = find_socket(id);
    if (ws && ws->socket) {
        try {
            ws->socket->Close((unsigned short)code, "");
        } catch (Exception^) {
            /* Already closed */
        }
        free_socket(ws);
    }
    WS_UNLOCK();
}

static void wp_ws_send_text(int32_t id, const uint8_t *data, size_t len, void *ctx)
{
    (void)ctx;

    WS_LOCK();
    WpSocket *ws = find_socket(id);
    if (!ws || !ws->writer) {
        WS_UNLOCK();
        return;
    }

    try {
        ws->socket->Control->MessageType = SocketMessageType::Utf8;
        ws->writer->WriteBytes(ref new Array<uint8_t>((uint8_t *)data, (unsigned)len));
        create_task(ws->writer->StoreAsync())
        .then([](task<unsigned int> prev) {
            try { prev.get(); } catch (Exception^) {}
        }, task_continuation_context::use_arbitrary());
    } catch (Exception^) {
        /* Send failure */
    }
    WS_UNLOCK();
}

static void wp_ws_send_binary(int32_t id, const uint8_t *data, size_t len, void *ctx)
{
    (void)ctx;

    WS_LOCK();
    WpSocket *ws = find_socket(id);
    if (!ws || !ws->writer) {
        WS_UNLOCK();
        return;
    }

    try {
        ws->socket->Control->MessageType = SocketMessageType::Binary;
        ws->writer->WriteBytes(ref new Array<uint8_t>((uint8_t *)data, (unsigned)len));
        create_task(ws->writer->StoreAsync())
        .then([](task<unsigned int> prev) {
            try { prev.get(); } catch (Exception^) {}
        }, task_continuation_context::use_arbitrary());
    } catch (Exception^) {
        /* Send failure */
    }
    WS_UNLOCK();
}

void wp_websocket_init(void)
{
    if (!s_lock_init) {
        InitializeCriticalSectionEx(&s_ws_lock, 0, 0);
        s_lock_init = 1;
    }
    memset(s_sockets, 0, sizeof(s_sockets));

    host_websocket_set_ops(wp_ws_open, wp_ws_close,
                            wp_ws_send_binary, wp_ws_send_text, NULL);
}

void wp_websocket_shutdown(void)
{
    int i;
    WS_LOCK();
    for (i = 0; i < MAX_SOCKETS; i++) {
        if (s_sockets[i].active) {
            try {
                if (s_sockets[i].socket)
                    s_sockets[i].socket->Close(1000, "shutdown");
            } catch (Exception^) {}
            free_socket(&s_sockets[i]);
        }
    }
    WS_UNLOCK();
}
