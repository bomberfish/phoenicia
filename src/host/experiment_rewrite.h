/*
 * experiment_rewrite.h — Gateway READY experiment enrollment
 *
 * The Discord gateway sends JSON over WebSocket. The READY event carries
 * experiment assignments that must include Phoenix enrollment for the
 * guest to function. This module intercepts gateway messages and rewrites
 * the experiment arrays.
 *
 * Hashes are Murmur3 x86_32 of the experiment names:
 *   "2026-11-phoenix-app-access"      → 437195989
 *   "2026-11-phoenix-rollout"          → 1687437585
 *   "2026-12-phoenix-app-access-desktop" → (also patched if present)
 */

#ifndef PHOENIX_EXPERIMENT_REWRITE_H
#define PHOENIX_EXPERIMENT_REWRITE_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define EXPERIMENT_ACCESS_HASH   437195989
#define EXPERIMENT_ROLLOUT_HASH  1687437585

/*
 * Try to rewrite a gateway message body (JSON text).
 * If the message is a READY event (op:0, t:"READY"), rewrites the
 * experiment assignments to enroll in Phoenix experiments.
 *
 * Returns 1 if the body was rewritten (caller must free *out).
 * Returns 0 if no rewrite was needed (body is not READY or already enrolled).
 * On rewrite, *out points to a malloc'd JSON string, *out_len is its length.
 */
int experiment_rewrite_ready(const char *body, size_t body_len,
                             char **out, size_t *out_len);

#ifdef __cplusplus
}
#endif

#endif /* PHOENIX_EXPERIMENT_REWRITE_H */
