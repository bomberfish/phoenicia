#ifndef PHOENIX_HOST_WEBSOCKET_H
#define PHOENIX_HOST_WEBSOCKET_H

#include <stdint.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

void host_websocket_set_ops(
    int  (*open_fn)(int32_t id, const char *url, size_t url_len,
                    const char *origin, size_t origin_len, void *ctx),
    void (*close_fn)(int32_t id, int32_t code, void *ctx),
    void (*send_binary_fn)(int32_t id, const uint8_t *data, size_t len, void *ctx),
    void (*send_text_fn)(int32_t id, const uint8_t *data, size_t len, void *ctx),
    void *ctx);

void host_websocket_event_open(int32_t id);
void host_websocket_event_text(int32_t id, const uint8_t *data, size_t len);
void host_websocket_event_binary(int32_t id, const uint8_t *data, size_t len);
void host_websocket_event_binary_ex(int32_t id, const uint8_t *data, size_t len,
                                     int64_t wire_bytes, int64_t received_at,
                                     int64_t decode_ms);
void host_websocket_event_close(int32_t id, int32_t code,
                                 const char *reason, size_t reason_len);
void host_websocket_event_error(int32_t id, const char *message);

void host_websocket_register(void);

#ifdef __cplusplus
}
#endif

#endif
