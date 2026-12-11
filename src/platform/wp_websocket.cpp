/*
 * wp_websocket.cpp — WP8.1 WebSocket using MessageWebSocket
 *
 * Implements the host_websocket_set_ops() platform interface.
 * Each socket ID maps to a MessageWebSocket^ with event handlers.
 */
#include "pch.h"
#include "wp_websocket.h"
#include "host_websocket.h"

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

#define MAX_SOCKETS 16

struct WpSocket {
    int32_t id;
    int active;
    MessageWebSocket^ socket;
    DataWriter^ writer;
};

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

/* Platform callbacks for host_websocket_set_ops() */

static int wp_ws_open(int32_t id, const char *url, size_t url_len,
                       const char *origin, size_t origin_len, void *ctx)
{
    (void)ctx;

    WS_LOCK();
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
                            host_websocket_event_text(sock_id,
                                (const uint8_t *)buf, (size_t)blen);
                            free(buf);
                        } else {
                            auto arr = ref new Array<uint8_t>(len);
                            reader->ReadBytes(arr);
                            host_websocket_event_binary(sock_id,
                                arr->Data, (size_t)len);
                        }
                    } catch (Exception^) {
                        /* Ignore read errors during close */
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

        /* Build URI — ensure wss:// */
        char *url_z = (char *)malloc(url_len + 1);
        memcpy(url_z, url, url_len);
        url_z[url_len] = '\0';
        auto uri = ref new Uri(narrow_to_wide(url_z, url_len));
        free(url_z);

        create_task(ws->socket->ConnectAsync(uri))
        .then([ws, sock_id](task<void> prev) {
            try {
                prev.get();
                /* Connected — set up writer */
                WS_LOCK();
                WpSocket *s = find_socket(sock_id);
                if (s && s->socket) {
                    s->writer = ref new DataWriter(s->socket->OutputStream);
                }
                WS_UNLOCK();

                host_websocket_event_open(sock_id);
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
