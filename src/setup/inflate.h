/*
 * inflate.h — one-shot raw DEFLATE decoder (RFC 1951, no zlib header) and
 * CRC-32, for extracting APK (zip) entries.
 */
#ifndef PHOENIX_SETUP_INFLATE_H
#define PHOENIX_SETUP_INFLATE_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/*
 * Inflate the raw deflate stream in[0..in_len) into out[0..out_len).  The
 * caller knows the exact inflated size (a zip entry's uncompressed size).
 * Returns 0 when the stream ends (final block) having produced exactly
 * out_len bytes, -1 on corrupt input, truncated input or a size mismatch.
 */
int raw_inflate(const uint8_t *in, size_t in_len, uint8_t *out, size_t out_len);

/* Standard zip CRC-32.  Start with crc = 0. */
uint32_t setup_crc32(uint32_t crc, const void *data, size_t len);

#ifdef __cplusplus
}
#endif

#endif
