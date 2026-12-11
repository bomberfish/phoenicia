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

void jni_shim_init(void);

#ifdef __cplusplus
}
#endif

#endif /* PHOENIX_BRIDGE_JNI_H */
