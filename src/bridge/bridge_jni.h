/*
 * bridge_jni.h -- Fake JNI environment for the Phoenix .so
 *
 * Provides JNIEnv and JavaVM that the guest's JNI_OnLoad and bridge
 * methods use. All calls are routed to our native bridge dispatch.
 */
#ifndef PHOENIX_BRIDGE_JNI_H
#define PHOENIX_BRIDGE_JNI_H

#include "jni_types.h"

#ifdef __cplusplus
extern "C" {
#endif

JNIEnv *host_env(void);
JavaVM *host_vm(void);

jobject host_bridge_obj(void);
jclass  host_runtime_class(void);

/* For the media engine (host_voice.c): the Context it is given, the
 * Listener it calls, and who hears the Listener's onEvent(kind, json).
 * The listener is called on the engine's threads; the strings are the
 * engine's and are not kept. */
jobject host_context_obj(void);
jobject host_listener_obj(void);
void host_jni_set_listener(void (*fn)(const char *kind, const char *json));

/* A native the guest handed to RegisterNatives, by method name; NULL if none. */
void *host_jni_registered(const char *name);

void jni_shim_init(void);

#ifdef __cplusplus
}
#endif

#endif /* PHOENIX_BRIDGE_JNI_H */
