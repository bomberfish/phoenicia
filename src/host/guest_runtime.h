/*
 * guest_runtime.h — Guest .so loader and runtime interface.
 *
 * Loads liblibdiscord_wasm_host.so (the Phoenix host library), resolves
 * JNI entry points (nativeCreateLinked/Start/Dispatch/Destroy), and
 * provides dispatch/tick for the host loop. libapp.so (the WASM binary)
 * is loaded internally by the host .so during nativeCreateLinked.
 */
#ifndef GUEST_RUNTIME_H
#define GUEST_RUNTIME_H

#include <stdint.h>
#include <stddef.h>
#include "bridge_jni.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Opaque runtime handle */
typedef struct GuestRuntime GuestRuntime;

/* Create a runtime (does not load yet). */
GuestRuntime *guest_runtime_create(void);

/* Load the .so, call JNI_OnLoad, nativeCreateLinked, nativeStart.
 * apply_sink_ctx is forwarded to bridge_set_apply_sink (usually a renderer).
 * Returns 0 on success, -1 on failure. */
int guest_runtime_start(GuestRuntime *rt, const char *so_path,
                        void (*apply_sink)(const uint8_t *ops, size_t len, void *ctx),
                        void *apply_sink_ctx);

/* Send a binary frame to the guest via nativeDispatch.
 * Returns 1 if accepted, 0 on failure. */
int guest_runtime_dispatch(GuestRuntime *rt, const uint8_t *frame, size_t len);

/* Send a tick frame (the 6-byte heartbeat: {0,0,0,0, 1,7}). */
int guest_runtime_tick(GuestRuntime *rt);

/* Stop and free. Calls nativeDestroy if started. */
void guest_runtime_destroy(GuestRuntime *rt);

/* Get the raw jlong handle (for debug). Returns 0 if not started. */
jlong guest_runtime_handle(const GuestRuntime *rt);

/* The loaded liblibdiscord_wasm_host.so (for its other JNI exports). */
void *guest_runtime_host_lib(const GuestRuntime *rt);

#ifdef __cplusplus
}
#endif

#endif /* GUEST_RUNTIME_H */
