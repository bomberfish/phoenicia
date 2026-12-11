/*
 * ws_inflate.h — zlib-stream decoder for the Discord gateway
 * ("compress=zlib-stream": one zlib stream per connection, each message
 * flushed with Z_SYNC_FLUSH).
 */
#ifndef PHOENIX_WS_INFLATE_H
#define PHOENIX_WS_INFLATE_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct WsInflate WsInflate;

WsInflate *ws_inflate_new(void);
void       ws_inflate_free(WsInflate *z);

/*
 * Inflate one complete gateway message (the bytes up to and including the
 * 00 00 FF FF sync marker).  On success returns 0 and *out is a malloc'd
 * buffer of *out_len bytes (caller frees).  Returns -1 on corrupt input or
 * when the message would inflate past max_out; the stream is then dead.
 */
int ws_inflate_message(WsInflate *z, const uint8_t *in, size_t in_len,
                       uint8_t **out, size_t *out_len, size_t max_out);

#ifdef __cplusplus
}
#endif

#endif /* PHOENIX_WS_INFLATE_H */
