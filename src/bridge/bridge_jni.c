/*
 * bridge_jni.c — Fake JNI environment for the Discord .so
 *
 * Provides a minimal JNIEnv/JavaVM that the Phoenix Rust core can use
 * to call phoenix.bridge.invoke() and register its event callback.
 * All JNI calls are intercepted and routed to our native bridge.
 */

#include "bridge_jni.h"
#include "bridge.h"
#include "bridge_modules.h"

#include <stdlib.h>
#include <string.h>
#include <stdio.h>

/* ------------------------------------------------------------------ */
/* Fake object handles                                                */
/* We use tagged pointers to distinguish class/method/field handles.  */
/* ------------------------------------------------------------------ */

#define FAKE_TAG_CLASS      0x10000000
#define FAKE_TAG_METHOD     0x20000000
#define FAKE_TAG_FIELD      0x30000000
#define FAKE_TAG_STRING     0x40000000
#define FAKE_TAG_BYTEARRAY  0x50000000
#define FAKE_TAG_MASK       0xF0000000
#define FAKE_ID_MASK        0x0FFFFFFF

/* Known fake class IDs */
#define CLASS_BRIDGE            1
#define CLASS_STRING            2
#define CLASS_OBJECT            3
#define CLASS_BYTE_ARRAY        4
#define CLASS_BUILD             5
#define CLASS_SYSTEM            6

/* Known fake method IDs */
#define METHOD_BRIDGE_INVOKE          1
#define METHOD_BRIDGE_SET_CALLBACK    2
#define METHOD_BRIDGE_LOG             3

static jobject make_fake_class(int id)  { return (jobject)(uintptr_t)(FAKE_TAG_CLASS | id); }
static jobject make_fake_method(int id) { return (jobject)(uintptr_t)(FAKE_TAG_METHOD | id); }

static int get_fake_tag(jobject obj)    { return (int)((uintptr_t)obj & FAKE_TAG_MASK); }
static int get_fake_id(jobject obj)     { return (int)((uintptr_t)obj & FAKE_ID_MASK); }

/* ------------------------------------------------------------------ */
/* String pool — fake jstring objects hold UTF-8 C strings            */
/* ------------------------------------------------------------------ */

#define MAX_STRINGS 4096

typedef struct {
    char *data;
    int   in_use;
} string_entry_t;

static string_entry_t s_strings[MAX_STRINGS];
static int s_string_count = 0;

static jstring alloc_jstring(const char *utf8)
{
    int i;
    int idx;
    char *copy;
    if (!utf8) utf8 = "";

    for (i = 0; i < s_string_count; i++) {
        if (!s_strings[i].in_use) {
            s_strings[i].data = _strdup(utf8);
            s_strings[i].in_use = 1;
            return (jstring)(uintptr_t)(FAKE_TAG_STRING | i);
        }
    }

    if (s_string_count >= MAX_STRINGS) {
        fprintf(stderr, "[jni] string pool exhausted\n");
        return NULL;
    }

    idx = s_string_count++;
    copy = _strdup(utf8);
    s_strings[idx].data = copy;
    s_strings[idx].in_use = 1;
    return (jstring)(uintptr_t)(FAKE_TAG_STRING | idx);
}

static const char *get_jstring_utf(jstring str)
{
    int idx;
    if (!str) return NULL;
    if (get_fake_tag(str) != FAKE_TAG_STRING) return NULL;
    idx = get_fake_id(str);
    if (idx < 0 || idx >= s_string_count) return NULL;
    return s_strings[idx].data;
}

static void free_jstring(jstring str)
{
    int idx;
    if (!str) return;
    if (get_fake_tag(str) != FAKE_TAG_STRING) return;
    idx = get_fake_id(str);
    if (idx < 0 || idx >= s_string_count) return;
    free(s_strings[idx].data);
    s_strings[idx].data = NULL;
    s_strings[idx].in_use = 0;
}

/* ------------------------------------------------------------------ */
/* Byte array pool                                                    */
/* ------------------------------------------------------------------ */

#define MAX_BYTE_ARRAYS 1024

typedef struct {
    jbyte *data;
    jsize  length;
    int    in_use;
} bytearray_entry_t;

static bytearray_entry_t s_bytearrays[MAX_BYTE_ARRAYS];
static int s_bytearray_count = 0;

static jbyteArray alloc_jbytearray(jsize len)
{
    int i;
    int idx;
    for (i = 0; i < s_bytearray_count; i++) {
        if (!s_bytearrays[i].in_use) {
            s_bytearrays[i].data = (jbyte *)calloc(len, 1);
            s_bytearrays[i].length = len;
            s_bytearrays[i].in_use = 1;
            return (jbyteArray)(uintptr_t)(FAKE_TAG_BYTEARRAY | i);
        }
    }

    if (s_bytearray_count >= MAX_BYTE_ARRAYS) {
        fprintf(stderr, "[jni] byte array pool exhausted\n");
        return NULL;
    }

    idx = s_bytearray_count++;
    s_bytearrays[idx].data = (jbyte *)calloc(len, 1);
    s_bytearrays[idx].length = len;
    s_bytearrays[idx].in_use = 1;
    return (jbyteArray)(uintptr_t)(FAKE_TAG_BYTEARRAY | idx);
}

static jbyte *get_jbytearray_data(jbyteArray arr)
{
    int idx;
    if (!arr) return NULL;
    if (get_fake_tag(arr) != FAKE_TAG_BYTEARRAY) return NULL;
    idx = get_fake_id(arr);
    if (idx < 0 || idx >= s_bytearray_count) return NULL;
    return s_bytearrays[idx].data;
}

static jsize get_jbytearray_len(jbyteArray arr)
{
    int idx;
    if (!arr) return 0;
    if (get_fake_tag(arr) != FAKE_TAG_BYTEARRAY) return 0;
    idx = get_fake_id(arr);
    if (idx < 0 || idx >= s_bytearray_count) return 0;
    return s_bytearrays[idx].length;
}

/* ------------------------------------------------------------------ */
/* RegisterNatives tracking                                           */
/* ------------------------------------------------------------------ */

static registered_native_t s_natives[MAX_REGISTERED_NATIVES];
static int s_native_count = 0;

registered_native_t *phoenix_jni_get_registered_natives(int *count)
{
    *count = s_native_count;
    return s_natives;
}

/* ------------------------------------------------------------------ */
/* JNI function implementations                                       */
/* ------------------------------------------------------------------ */

static jint fake_GetVersion(JNIEnv *env)
{
    (void)env;
    return JNI_VERSION_1_6;
}

static jclass fake_FindClass(JNIEnv *env, const char *name)
{
    (void)env;
#ifdef PHOENIX_DEBUG
    fprintf(stderr, "[jni] FindClass: %s\n", name);
#endif

    if (strstr(name, "phoenix/Bridge") || strstr(name, "discord/phoenix"))
        return (jclass)make_fake_class(CLASS_BRIDGE);
    if (strstr(name, "java/lang/String"))
        return (jclass)make_fake_class(CLASS_STRING);
    if (strstr(name, "java/lang/Object"))
        return (jclass)make_fake_class(CLASS_OBJECT);
    if (strstr(name, "android/os/Build"))
        return (jclass)make_fake_class(CLASS_BUILD);
    if (strstr(name, "java/lang/System"))
        return (jclass)make_fake_class(CLASS_SYSTEM);
    if (strstr(name, "[B"))
        return (jclass)make_fake_class(CLASS_BYTE_ARRAY);

    return (jclass)make_fake_class(CLASS_OBJECT);
}

static jmethodID fake_GetMethodID(JNIEnv *env, jclass clazz,
                                   const char *name, const char *sig)
{
    (void)env; (void)clazz; (void)sig;
#ifdef PHOENIX_DEBUG
    fprintf(stderr, "[jni] GetMethodID: %s %s\n", name, sig);
#endif
    return (jmethodID)make_fake_method(0);
}

static jmethodID fake_GetStaticMethodID(JNIEnv *env, jclass clazz,
                                         const char *name, const char *sig)
{
    (void)env; (void)sig;
#ifdef PHOENIX_DEBUG
    fprintf(stderr, "[jni] GetStaticMethodID: %s %s\n", name, sig);
#endif

    if (get_fake_id(clazz) == CLASS_BRIDGE) {
        if (strcmp(name, "invoke") == 0)
            return (jmethodID)make_fake_method(METHOD_BRIDGE_INVOKE);
        if (strcmp(name, "setCallback") == 0 ||
            strcmp(name, "setEventCallback") == 0)
            return (jmethodID)make_fake_method(METHOD_BRIDGE_SET_CALLBACK);
        if (strcmp(name, "log") == 0)
            return (jmethodID)make_fake_method(METHOD_BRIDGE_LOG);
    }

    return (jmethodID)make_fake_method(0);
}

/*
 * The main intercept: CallStaticVoidMethod on Bridge.invoke dispatches
 * to our phoenix_bridge_invoke(). The .so calls:
 *   Bridge.invoke(int moduleId, int methodId, String args, byte[] body)
 */
static void fake_CallStaticVoidMethod(JNIEnv *env, jclass clazz,
                                       jmethodID methodID, ...)
{
    int mid;
    va_list ap;
    (void)env; (void)clazz;

    mid = get_fake_id((jobject)methodID);
    va_start(ap, methodID);

    if (mid == METHOD_BRIDGE_INVOKE) {
        jint module_id = va_arg(ap, jint);
        jint method_id = va_arg(ap, jint);
        jstring args_str = va_arg(ap, jstring);
        jbyteArray body_arr = va_arg(ap, jbyteArray);

        const char *args_json = get_jstring_utf(args_str);
        const uint8_t *body = (const uint8_t *)get_jbytearray_data(body_arr);
        size_t body_len = (size_t)get_jbytearray_len(body_arr);

        char *result_json = NULL;
        uint8_t *result_body = NULL;
        size_t result_body_len = 0;

        phoenix_bridge_invoke(module_id, method_id, args_json,
                              body, body_len,
                              &result_json, &result_body, &result_body_len);

        free(result_json);
        free(result_body);
    }
#ifdef PHOENIX_DEBUG
    else {
        fprintf(stderr, "[jni] CallStaticVoidMethod: unknown method %d\n", mid);
    }
#endif

    va_end(ap);
}

static void fake_CallStaticVoidMethodV(JNIEnv *env, jclass clazz,
                                        jmethodID methodID, va_list args)
{
    (void)env; (void)clazz; (void)methodID; (void)args;
}

static void fake_CallStaticVoidMethodA(JNIEnv *env, jclass clazz,
                                        jmethodID methodID, const jvalue *args)
{
    (void)env; (void)clazz; (void)methodID; (void)args;
}

/*
 * CallStaticObjectMethod — used when invoke returns a result string.
 */
static jobject fake_CallStaticObjectMethod(JNIEnv *env, jclass clazz,
                                            jmethodID methodID, ...)
{
    int mid;
    va_list ap;
    (void)env; (void)clazz;

    mid = get_fake_id((jobject)methodID);
    va_start(ap, methodID);

    if (mid == METHOD_BRIDGE_INVOKE) {
        jint module_id = va_arg(ap, jint);
        jint method_id = va_arg(ap, jint);
        jstring args_str = va_arg(ap, jstring);
        jbyteArray body_arr = va_arg(ap, jbyteArray);

        const char *args_json = get_jstring_utf(args_str);
        const uint8_t *body = (const uint8_t *)get_jbytearray_data(body_arr);
        size_t body_len = (size_t)get_jbytearray_len(body_arr);

        char *result_json = NULL;
        uint8_t *result_body = NULL;
        size_t result_body_len = 0;
        jstring result;

        phoenix_bridge_invoke(module_id, method_id, args_json,
                              body, body_len,
                              &result_json, &result_body, &result_body_len);

        result = alloc_jstring(result_json ? result_json : "{}");
        free(result_json);
        free(result_body);
        va_end(ap);
        return (jobject)result;
    }

    va_end(ap);
    return NULL;
}

static jobject fake_CallStaticObjectMethodV(JNIEnv *env, jclass clazz,
                                             jmethodID mid, va_list args)
{
    (void)env; (void)clazz; (void)mid; (void)args;
    return NULL;
}

static jobject fake_CallStaticObjectMethodA(JNIEnv *env, jclass clazz,
                                             jmethodID mid, const jvalue *args)
{
    (void)env; (void)clazz; (void)mid; (void)args;
    return NULL;
}

/* String operations */

static jstring fake_NewStringUTF(JNIEnv *env, const char *utf)
{
    (void)env;
    return alloc_jstring(utf);
}

static jsize fake_GetStringUTFLength(JNIEnv *env, jstring str)
{
    const char *s;
    (void)env;
    s = get_jstring_utf(str);
    return s ? (jsize)strlen(s) : 0;
}

static const char *fake_GetStringUTFChars(JNIEnv *env, jstring str,
                                           jboolean *isCopy)
{
    (void)env;
    if (isCopy) *isCopy = JNI_FALSE;
    return get_jstring_utf(str);
}

static void fake_ReleaseStringUTFChars(JNIEnv *env, jstring str,
                                        const char *chars)
{
    (void)env; (void)str; (void)chars;
    /* Our strings are pooled; nothing to release */
}

/* Byte array operations */

static jbyteArray fake_NewByteArray(JNIEnv *env, jsize len)
{
    (void)env;
    return alloc_jbytearray(len);
}

static jsize fake_GetArrayLength(JNIEnv *env, jarray array)
{
    (void)env;
    if (get_fake_tag(array) == FAKE_TAG_BYTEARRAY)
        return get_jbytearray_len(array);
    return 0;
}

static jbyte *fake_GetByteArrayElements(JNIEnv *env, jbyteArray array,
                                         jboolean *isCopy)
{
    (void)env;
    if (isCopy) *isCopy = JNI_FALSE;
    return get_jbytearray_data(array);
}

static void fake_ReleaseByteArrayElements(JNIEnv *env, jbyteArray array,
                                           jbyte *elems, jint mode)
{
    (void)env; (void)array; (void)elems; (void)mode;
}

static void fake_GetByteArrayRegion(JNIEnv *env, jbyteArray array,
                                     jsize start, jsize len, jbyte *buf)
{
    jbyte *data;
    (void)env;
    data = get_jbytearray_data(array);
    if (data && buf)
        memcpy(buf, data + start, len);
}

static void fake_SetByteArrayRegion(JNIEnv *env, jbyteArray array,
                                     jsize start, jsize len, const jbyte *buf)
{
    jbyte *data;
    (void)env;
    data = get_jbytearray_data(array);
    if (data && buf)
        memcpy(data + start, buf, len);
}

/* Ref management — all no-ops with our fake handles */

static jobject fake_NewGlobalRef(JNIEnv *env, jobject obj)
{
    (void)env;
    return obj;
}

static void fake_DeleteGlobalRef(JNIEnv *env, jobject obj)
{
    (void)env; (void)obj;
}

static void fake_DeleteLocalRef(JNIEnv *env, jobject obj)
{
    (void)env; (void)obj;
}

static jobject fake_NewLocalRef(JNIEnv *env, jobject obj)
{
    (void)env;
    return obj;
}

static jint fake_PushLocalFrame(JNIEnv *env, jint capacity)
{
    (void)env; (void)capacity;
    return JNI_OK;
}

static jobject fake_PopLocalFrame(JNIEnv *env, jobject result)
{
    (void)env;
    return result;
}

static jint fake_EnsureLocalCapacity(JNIEnv *env, jint capacity)
{
    (void)env; (void)capacity;
    return JNI_OK;
}

/* Exception stubs — the .so checks for exceptions after some calls */

static jthrowable fake_ExceptionOccurred(JNIEnv *env)
{
    (void)env;
    return NULL;
}

static void fake_ExceptionDescribe(JNIEnv *env) { (void)env; }
static void fake_ExceptionClear(JNIEnv *env) { (void)env; }
static jboolean fake_ExceptionCheck(JNIEnv *env) { (void)env; return JNI_FALSE; }

/* RegisterNatives — the .so registers its native dispatch callback */

static jint fake_RegisterNatives(JNIEnv *env, jclass clazz,
                                  const JNINativeMethod *methods, jint nMethods)
{
    int i;
    (void)env; (void)clazz;

    for (i = 0; i < nMethods && s_native_count < MAX_REGISTERED_NATIVES; i++) {
#ifdef PHOENIX_DEBUG
        fprintf(stderr, "[jni] RegisterNatives: %s %s\n",
                methods[i].name, methods[i].signature);
#endif
        strncpy(s_natives[s_native_count].name,
                methods[i].name, sizeof(s_natives[0].name) - 1);
        strncpy(s_natives[s_native_count].signature,
                methods[i].signature, sizeof(s_natives[0].signature) - 1);
        s_natives[s_native_count].fnPtr = methods[i].fnPtr;
        s_native_count++;
    }

    return JNI_OK;
}

static jint fake_UnregisterNatives(JNIEnv *env, jclass clazz)
{
    (void)env; (void)clazz;
    return JNI_OK;
}

/* Monitor stubs */
static jint fake_MonitorEnter(JNIEnv *e, jobject o) { (void)e; (void)o; return JNI_OK; }
static jint fake_MonitorExit(JNIEnv *e, jobject o)  { (void)e; (void)o; return JNI_OK; }

/* GetJavaVM */
static JavaVM *s_fake_vm;

static jint fake_GetJavaVM(JNIEnv *env, JavaVM **vm)
{
    (void)env;
    *vm = s_fake_vm;
    return JNI_OK;
}

/* IsSameObject */
static jboolean fake_IsSameObject(JNIEnv *env, jobject a, jobject b)
{
    (void)env;
    return (a == b) ? JNI_TRUE : JNI_FALSE;
}

/* GetObjectClass */
static jclass fake_GetObjectClass(JNIEnv *env, jobject obj)
{
    (void)env; (void)obj;
    return (jclass)make_fake_class(CLASS_OBJECT);
}

/* Void/int call stubs for instance methods the .so might probe */
static void fake_CallVoidMethod(JNIEnv *e, jobject o, jmethodID m, ...)
{
    (void)e; (void)o; (void)m;
}

static void fake_CallVoidMethodV(JNIEnv *e, jobject o, jmethodID m, va_list a)
{
    (void)e; (void)o; (void)m; (void)a;
}

static void fake_CallVoidMethodA(JNIEnv *e, jobject o, jmethodID m, const jvalue *a)
{
    (void)e; (void)o; (void)m; (void)a;
}

static jint fake_CallIntMethod(JNIEnv *e, jobject o, jmethodID m, ...)
{
    (void)e; (void)o; (void)m;
    return 0;
}

static jboolean fake_CallBooleanMethod(JNIEnv *e, jobject o, jmethodID m, ...)
{
    (void)e; (void)o; (void)m;
    return JNI_FALSE;
}

static jobject fake_CallObjectMethod(JNIEnv *e, jobject o, jmethodID m, ...)
{
    (void)e; (void)o; (void)m;
    return NULL;
}

/* Static field stubs */
static jfieldID fake_GetStaticFieldID(JNIEnv *e, jclass c, const char *n, const char *s)
{
    (void)e; (void)c; (void)s;
#ifdef PHOENIX_DEBUG
    fprintf(stderr, "[jni] GetStaticFieldID: %s %s\n", n, s);
#endif
    return (jfieldID)make_fake_method(0);
}

static jobject fake_GetStaticObjectField(JNIEnv *e, jclass c, jfieldID f)
{
    (void)e; (void)c; (void)f;
    return alloc_jstring("");
}

static jint fake_GetStaticIntField(JNIEnv *e, jclass c, jfieldID f)
{
    (void)e; (void)c; (void)f;
    return 0;
}

/* NewDirectByteBuffer / GetDirectBufferAddress */
static jobject fake_NewDirectByteBuffer(JNIEnv *e, void *addr, jlong capacity)
{
    (void)e; (void)capacity;
    return (jobject)addr;
}

static void *fake_GetDirectBufferAddress(JNIEnv *e, jobject buf)
{
    (void)e;
    return (void *)buf;
}

static jlong fake_GetDirectBufferCapacity(JNIEnv *e, jobject buf)
{
    (void)e; (void)buf;
    return 0;
}

/* Weak ref stubs */
static jweak fake_NewWeakGlobalRef(JNIEnv *e, jobject o)
{
    (void)e;
    return o;
}

static void fake_DeleteWeakGlobalRef(JNIEnv *e, jweak w)
{
    (void)e; (void)w;
}

/* FatalError */
static void fake_FatalError(JNIEnv *env, const char *msg)
{
    (void)env;
    fprintf(stderr, "[jni] FatalError: %s\n", msg);
    abort();
}

/* ------------------------------------------------------------------ */
/* JavaVM invoke interface                                            */
/* ------------------------------------------------------------------ */

static JNIEnv *s_fake_env;

static jint vm_DestroyJavaVM(JavaVM *vm)
{
    (void)vm;
    return JNI_OK;
}

static jint vm_AttachCurrentThread(JavaVM *vm, void **penv, void *args)
{
    (void)vm; (void)args;
    *penv = (void *)s_fake_env;
    return JNI_OK;
}

static jint vm_DetachCurrentThread(JavaVM *vm)
{
    (void)vm;
    return JNI_OK;
}

static jint vm_GetEnv(JavaVM *vm, void **penv, jint version)
{
    (void)vm; (void)version;
    *penv = (void *)s_fake_env;
    return JNI_OK;
}

static jint vm_AttachCurrentThreadAsDaemon(JavaVM *vm, void **penv, void *args)
{
    (void)vm; (void)args;
    *penv = (void *)s_fake_env;
    return JNI_OK;
}

/* ------------------------------------------------------------------ */
/* Static tables                                                      */
/* ------------------------------------------------------------------ */

static struct JNINativeInterface_ s_jni_table;
static struct JNIInvokeInterface_ s_vm_table;
static JNIEnv  s_env_ptr;
static JavaVM  s_vm_ptr;

void phoenix_jni_init(void)
{
    memset(&s_jni_table, 0, sizeof(s_jni_table));
    memset(&s_vm_table, 0, sizeof(s_vm_table));
    memset(s_strings, 0, sizeof(s_strings));
    memset(s_bytearrays, 0, sizeof(s_bytearrays));
    memset(s_natives, 0, sizeof(s_natives));
    s_string_count = 0;
    s_bytearray_count = 0;
    s_native_count = 0;

    /* JNIEnv function table */
    s_jni_table.GetVersion              = fake_GetVersion;
    s_jni_table.FindClass               = fake_FindClass;
    s_jni_table.GetMethodID             = fake_GetMethodID;
    s_jni_table.GetStaticMethodID       = fake_GetStaticMethodID;

    s_jni_table.CallStaticVoidMethod    = fake_CallStaticVoidMethod;
    s_jni_table.CallStaticVoidMethodV   = fake_CallStaticVoidMethodV;
    s_jni_table.CallStaticVoidMethodA   = fake_CallStaticVoidMethodA;
    s_jni_table.CallStaticObjectMethod  = fake_CallStaticObjectMethod;
    s_jni_table.CallStaticObjectMethodV = fake_CallStaticObjectMethodV;
    s_jni_table.CallStaticObjectMethodA = fake_CallStaticObjectMethodA;

    s_jni_table.CallVoidMethod          = fake_CallVoidMethod;
    s_jni_table.CallVoidMethodV         = fake_CallVoidMethodV;
    s_jni_table.CallVoidMethodA         = fake_CallVoidMethodA;
    s_jni_table.CallIntMethod           = fake_CallIntMethod;
    s_jni_table.CallBooleanMethod       = fake_CallBooleanMethod;
    s_jni_table.CallObjectMethod        = fake_CallObjectMethod;

    s_jni_table.NewStringUTF            = fake_NewStringUTF;
    s_jni_table.GetStringUTFLength      = fake_GetStringUTFLength;
    s_jni_table.GetStringUTFChars       = fake_GetStringUTFChars;
    s_jni_table.ReleaseStringUTFChars   = fake_ReleaseStringUTFChars;

    s_jni_table.NewByteArray            = fake_NewByteArray;
    s_jni_table.GetArrayLength          = fake_GetArrayLength;
    s_jni_table.GetByteArrayElements    = fake_GetByteArrayElements;
    s_jni_table.ReleaseByteArrayElements = fake_ReleaseByteArrayElements;
    s_jni_table.GetByteArrayRegion      = fake_GetByteArrayRegion;
    s_jni_table.SetByteArrayRegion      = fake_SetByteArrayRegion;

    s_jni_table.NewGlobalRef            = fake_NewGlobalRef;
    s_jni_table.DeleteGlobalRef         = fake_DeleteGlobalRef;
    s_jni_table.DeleteLocalRef          = fake_DeleteLocalRef;
    s_jni_table.NewLocalRef             = fake_NewLocalRef;
    s_jni_table.PushLocalFrame          = fake_PushLocalFrame;
    s_jni_table.PopLocalFrame           = fake_PopLocalFrame;
    s_jni_table.EnsureLocalCapacity     = fake_EnsureLocalCapacity;
    s_jni_table.IsSameObject            = fake_IsSameObject;
    s_jni_table.GetObjectClass          = fake_GetObjectClass;

    s_jni_table.ExceptionOccurred       = fake_ExceptionOccurred;
    s_jni_table.ExceptionDescribe       = fake_ExceptionDescribe;
    s_jni_table.ExceptionClear          = fake_ExceptionClear;
    s_jni_table.ExceptionCheck          = fake_ExceptionCheck;
    s_jni_table.FatalError              = fake_FatalError;

    s_jni_table.RegisterNatives         = fake_RegisterNatives;
    s_jni_table.UnregisterNatives       = fake_UnregisterNatives;

    s_jni_table.MonitorEnter            = fake_MonitorEnter;
    s_jni_table.MonitorExit             = fake_MonitorExit;
    s_jni_table.GetJavaVM               = fake_GetJavaVM;

    s_jni_table.GetStaticFieldID        = fake_GetStaticFieldID;
    s_jni_table.GetStaticObjectField    = fake_GetStaticObjectField;
    s_jni_table.GetStaticIntField       = fake_GetStaticIntField;

    s_jni_table.NewDirectByteBuffer     = fake_NewDirectByteBuffer;
    s_jni_table.GetDirectBufferAddress  = fake_GetDirectBufferAddress;
    s_jni_table.GetDirectBufferCapacity = fake_GetDirectBufferCapacity;

    s_jni_table.NewWeakGlobalRef        = fake_NewWeakGlobalRef;
    s_jni_table.DeleteWeakGlobalRef     = fake_DeleteWeakGlobalRef;

    /* JavaVM table */
    s_vm_table.DestroyJavaVM                = vm_DestroyJavaVM;
    s_vm_table.AttachCurrentThread          = vm_AttachCurrentThread;
    s_vm_table.DetachCurrentThread          = vm_DetachCurrentThread;
    s_vm_table.GetEnv                       = vm_GetEnv;
    s_vm_table.AttachCurrentThreadAsDaemon  = vm_AttachCurrentThreadAsDaemon;

    /* Wire up the double-indirection pointers */
    s_env_ptr = &s_jni_table;
    s_vm_ptr = &s_vm_table;

    s_fake_env = &s_env_ptr;
    s_fake_vm = &s_vm_ptr;
}

JNIEnv *phoenix_jni_get_env(void)
{
    return s_fake_env;
}

JavaVM *phoenix_jni_get_vm(void)
{
    return s_fake_vm;
}

jint phoenix_jni_on_load(void)
{
    /*
     * After the .so is loaded, find its JNI_OnLoad and call it.
     * The loader (shim layer) should call this — here we just
     * define the expected signature. The actual dlsym + call
     * happens in the loader.
     */
    return JNI_VERSION_1_6;
}
