/*
 * bridge_modules.h — Host module registration (binary wire protocol)
 *
 * Each host module implements bridge_module_handler_fn and registers
 * with bridge_register_module(). Module handlers receive a parsed
 * FrameHdr and return a byte array reply (GenArray* via JNI) or NULL.
 *
 * To build a reply, use WireWriter to construct args, then call
 * wire_build_reply() to create the kind-2 frame, then wrap it in a
 * GenArray byte array for the JNI return.
 */

#ifndef PHOENIX_BRIDGE_MODULES_H
#define PHOENIX_BRIDGE_MODULES_H

#include "bridge.h"
#include "wire.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Helper: build a kind-2 reply byte array from WireWriter args.
 * Returns a GenArray* (jobject) the JNI layer can return to the guest.
 * Caller passes args data + body data; this builds the frame and wraps it.
 * Returns NULL on allocation failure. */
jobject bridge_make_reply(JNIEnv *env, const FrameHdr *req,
                          const uint8_t *args, size_t args_len,
                          const uint8_t *body, size_t body_len);

/* Initialize all built-in host modules (call once at startup after bridge_init). */
void bridge_modules_init(void);

#ifdef __cplusplus
}
#endif

#endif /* PHOENIX_BRIDGE_MODULES_H */
