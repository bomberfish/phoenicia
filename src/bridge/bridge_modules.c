/*
 * bridge_modules.c — Module init + reply helper
 */
#include "bridge_modules.h"
#include "bridge_jni.h"

#include <stdlib.h>

jobject bridge_make_reply(JNIEnv *env, const FrameHdr *req,
                          const uint8_t *args, size_t args_len,
                          const uint8_t *body, size_t body_len)
{
    uint8_t *frame;
    size_t frame_len;
    jobject ba;

    wire_build_reply(&frame, &frame_len,
                     req->module, req->method, req->req,
                     args, args_len, body, body_len);
    if (!frame)
        return NULL;

    ba = (*env)->NewByteArray(env, (jsize)frame_len);
    if (ba)
        (*env)->SetByteArrayRegion(env, (jbyteArray)ba, 0, (jsize)frame_len,
                                   (const jbyte *)frame);
    free(frame);
    return ba;
}

/* Forward declarations for module registration functions */
extern void host_deviceinfo_register(void);
extern void host_orientation_register(void);
extern void host_storage_register(void);
extern void host_timing_register(void);
extern void host_networking_register(void);
extern void host_websocket_register(void);
extern void host_access_register(void);
extern void host_appstate_register(void);
extern void host_crypto_register(void);
extern void host_database_register(void);
extern void host_strings_register(void);
extern void host_uimanager_register(void);
extern void host_stubs_register(void);

void bridge_modules_init(void)
{
    /* Day-1 modules with real implementations */
    host_deviceinfo_register();
    host_orientation_register();
    host_storage_register();
    host_timing_register();
    host_networking_register();
    host_websocket_register();

    /* Access (1) + AccessSignIn (1255) deliberately NOT registered.
     * phoenix-qt returns NULL for these — the guest owns the entire
     * login state machine via its own UI, HTTP (Networking 43), and
     * Storage (52) for token persistence. Registering Access handlers
     * risks steering the guest into an OAuth/platform path we can't
     * support. Code kept in host_access.c for future reference. */
    /* host_access_register(); */

    host_appstate_register();
    host_crypto_register();
    host_database_register();
    host_strings_register();
    host_uimanager_register();

    /* Stubs for everything else */
    host_stubs_register();
}
