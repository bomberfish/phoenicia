/*
 * bridge_jni.c — Fake JNI environment for Discord Phoenix .so
 *
 * Routes the 3 bridge methods:
 *   invoke([B)[B  → bridge_invoke() → kind-2 reply byte array
 *   applyOps([BI)V → bridge_apply_ops()
 *   log(I,String)V → bridge_log()
 *
 * Uses GenArray (magic 0xBAADC0DE) for arrays, JStr (magic 0x5712C0DE)
 * for strings, Dbb (magic 0xD18EC0DE) for direct byte buffers.
 *
 * All 233 JNI 1.6 slots filled (unimpl → abort with caller info).
 * WP8.1 compatible: C89/MSVC, CRITICAL_SECTION, no GNU extensions.
 */

#include "bridge_jni.h"
#include "bridge.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>

#ifdef _WIN32
#include <windows.h>
static CRITICAL_SECTION g_jni_cs;
static int g_jni_cs_init = 0;
#define JNI_LOCK()   EnterCriticalSection(&g_jni_cs)
#define JNI_UNLOCK() LeaveCriticalSection(&g_jni_cs)
#else
#include <pthread.h>
static pthread_mutex_t g_jni_mu = PTHREAD_MUTEX_INITIALIZER;
#define JNI_LOCK()   pthread_mutex_lock(&g_jni_mu)
#define JNI_UNLOCK() pthread_mutex_unlock(&g_jni_mu)
#endif

/* ---- static tables ---- */

static struct JNINativeInterface_ g_funcs;
static JNIEnv  g_env_value;
static struct JNIInvokeInterface_ g_vm_funcs;
static JavaVM  g_vm_value;

/* Sentinel addresses for well-known objects */
static const char kBridgeObj;
static const char kRuntimeClass;
static const char kBridgeClass;
static const char kGenericClass;

JNIEnv *phoenix_jni_get_env(void) { return &g_env_value; }
JavaVM *phoenix_jni_get_vm(void)  { return &g_vm_value; }
jobject phoenix_jni_bridge_obj(void) { return (jobject)&kBridgeObj; }
jclass  phoenix_jni_runtime_class(void) { return (jclass)&kRuntimeClass; }

/* ---- unimplemented slot handler ---- */

static void jni_unimpl(void)
{
    fprintf(stderr, "[jni] UNIMPL JNI function called, aborting\n");
    abort();
}

/* ---- class registry ---- */

#define MAX_CLASSES 64
static struct { char name[128]; jclass clazz; } g_classes[MAX_CLASSES];
static int g_nclass;

static jclass intern_class(const char *name)
{
    int i;
    jclass c;
    JNI_LOCK();
    for (i = 0; i < g_nclass; i++) {
        if (strcmp(g_classes[i].name, name) == 0) {
            JNI_UNLOCK();
            return g_classes[i].clazz;
        }
    }
    c = (g_nclass < MAX_CLASSES) ? (jclass)&g_classes[g_nclass] : (jclass)&kGenericClass;
    if (g_nclass < MAX_CLASSES) {
        strncpy(g_classes[g_nclass].name, name, sizeof(g_classes[0].name) - 1);
        g_classes[g_nclass].name[sizeof(g_classes[0].name) - 1] = '\0';
        g_classes[g_nclass].clazz = c;
        g_nclass++;
    }
#ifdef PHOENIX_DEBUG
    fprintf(stderr, "[jni] FindClass: %s -> %p\n", name, (void*)c);
#endif
    JNI_UNLOCK();
    return c;
}

/* ---- method registry ---- */

typedef struct {
    jclass clazz;
    char name[96];
    char sig[160];
    jmethodID id;
} MethodEntry;

#define MAX_METHODS 256
static MethodEntry g_methods[MAX_METHODS];
static int g_nmethod;

static jmethodID intern_method(jclass c, const char *name, const char *sig)
{
    int i;
    jmethodID id;
    JNI_LOCK();
    for (i = 0; i < g_nmethod; i++) {
        if (g_methods[i].clazz == c &&
            strcmp(g_methods[i].name, name) == 0 &&
            strcmp(g_methods[i].sig, sig) == 0) {
            JNI_UNLOCK();
            return g_methods[i].id;
        }
    }
    id = (jmethodID)(uintptr_t)(g_nmethod + 1);
    if (g_nmethod < MAX_METHODS) {
        g_methods[g_nmethod].clazz = c;
        strncpy(g_methods[g_nmethod].name, name, sizeof(g_methods[0].name) - 1);
        g_methods[g_nmethod].name[sizeof(g_methods[0].name) - 1] = '\0';
        strncpy(g_methods[g_nmethod].sig, sig, sizeof(g_methods[0].sig) - 1);
        g_methods[g_nmethod].sig[sizeof(g_methods[0].sig) - 1] = '\0';
        g_methods[g_nmethod].id = id;
        g_nmethod++;
    }
#ifdef PHOENIX_DEBUG
    fprintf(stderr, "[jni] GetMethodID: %s %s -> %p\n", name, sig, (void*)id);
#endif
    JNI_UNLOCK();
    return id;
}

static const MethodEntry *lookup_method(jmethodID id)
{
    int i;
    for (i = 0; i < g_nmethod; i++)
        if (g_methods[i].id == id)
            return &g_methods[i];
    return NULL;
}

static int method_is(jmethodID id, const char *name, const char *sig)
{
    const MethodEntry *m = lookup_method(id);
    return m && strcmp(m->name, name) == 0 && strcmp(m->sig, sig) == 0;
}

/* ---- field registry ---- */

typedef struct { char name[96]; jfieldID id; } FieldEntry;
#define MAX_FIELDS 128
static FieldEntry g_fields[MAX_FIELDS];
static int g_nfield;

/* ---- GenArray: heap-allocated fake arrays ---- */

#define ARR_MAGIC 0xBAADC0DEu

typedef struct {
    uint32_t magic;
    jsize len;
    uint8_t elem;
    uint8_t is_obj;
    uint8_t data[1]; /* flexible array (C89 compat: [1] not []) */
} GenArray;

static GenArray *new_gen_array(jsize len, uint8_t elem_sz, uint8_t is_obj)
{
    size_t esz = is_obj ? sizeof(jobject) : (size_t)elem_sz;
    size_t alloc = sizeof(GenArray) - 1 + (size_t)(len > 0 ? len : 1) * esz;
    GenArray *a = (GenArray *)calloc(1, alloc);
    if (!a) return NULL;
    a->magic = ARR_MAGIC;
    a->len = len;
    a->elem = elem_sz;
    a->is_obj = is_obj;
    return a;
}

static GenArray *check_array(jarray arr, uint8_t elem_sz, const char *what)
{
    GenArray *a = (GenArray *)arr;
    if (!a || a->magic != ARR_MAGIC) {
        fprintf(stderr, "[jni] %s: bad array %p\n", what, (void*)arr);
        return NULL;
    }
    if (!a->is_obj && a->elem != elem_sz) {
        fprintf(stderr, "[jni] %s: elem mismatch\n", what);
        return NULL;
    }
    return a;
}

/* ---- JStr: heap-allocated fake strings ---- */

#define STR_MAGIC 0x5712C0DEu

typedef struct {
    uint32_t magic;
    jsize ulen;
    char data[1];
} JStr;

static JStr *check_str(jstring s, const char *what)
{
    JStr *js = (JStr *)s;
    if (!js || js->magic != STR_MAGIC) {
        fprintf(stderr, "[jni] %s: bad string %p\n", what, (void*)s);
        return NULL;
    }
    return js;
}

/* ---- Dbb: direct byte buffers ---- */

#define DBB_MAGIC 0xD18EC0DEu

typedef struct {
    uint32_t magic;
    void *addr;
    jlong cap;
} Dbb;

/* ==================================================================== */
/* JNI function implementations                                         */
/* ==================================================================== */

static jint jni_GetVersion(JNIEnv *e) { (void)e; return JNI_VERSION_1_6; }

static jclass jni_FindClass(JNIEnv *e, const char *name)
{
    (void)e;
    return name ? intern_class(name) : NULL;
}

static jclass jni_GetObjectClass(JNIEnv *e, jobject o)
{
    (void)e;
    if (o == (jobject)&kBridgeObj) return (jclass)&kBridgeClass;
    return (jclass)&kGenericClass;
}

static jboolean jni_IsInstanceOf(JNIEnv *e, jobject o, jclass c)
{
    (void)e; (void)o; (void)c;
    return JNI_TRUE;
}

static jboolean jni_IsSameObject(JNIEnv *e, jobject a, jobject b)
{
    (void)e;
    return (a == b) ? JNI_TRUE : JNI_FALSE;
}

static jobject jni_NewGlobalRef(JNIEnv *e, jobject o) { (void)e; return o; }
static void jni_DeleteGlobalRef(JNIEnv *e, jobject o) { (void)e; (void)o; }
static jobject jni_NewLocalRef(JNIEnv *e, jobject o) { (void)e; return o; }
static void jni_DeleteLocalRef(JNIEnv *e, jobject o) { (void)e; (void)o; }
static jint jni_PushLocalFrame(JNIEnv *e, jint n) { (void)e; (void)n; return JNI_OK; }
static jobject jni_PopLocalFrame(JNIEnv *e, jobject r) { (void)e; return r; }
static jint jni_EnsureLocalCapacity(JNIEnv *e, jint n) { (void)e; (void)n; return JNI_OK; }

static jobject jni_AllocObject(JNIEnv *e, jclass c)
{
    (void)e; (void)c;
    return (jobject)&kGenericClass;
}

static jmethodID jni_GetMethodID(JNIEnv *e, jclass c, const char *n, const char *s)
{
    (void)e;
    return (n && s) ? intern_method(c, n, s) : NULL;
}

static jmethodID jni_GetStaticMethodID(JNIEnv *e, jclass c, const char *n, const char *s)
{
    return jni_GetMethodID(e, c, n, s);
}

static jfieldID jni_GetFieldID(JNIEnv *e, jclass c, const char *n, const char *s)
{
    jfieldID id;
    int i;
    (void)e; (void)c; (void)s;
    JNI_LOCK();
    for (i = 0; i < g_nfield; i++) {
        if (strcmp(g_fields[i].name, n) == 0) {
            JNI_UNLOCK();
            return g_fields[i].id;
        }
    }
    id = (jfieldID)(uintptr_t)(g_nfield + 1);
    if (g_nfield < MAX_FIELDS) {
        strncpy(g_fields[g_nfield].name, n, sizeof(g_fields[0].name) - 1);
        g_fields[g_nfield].name[sizeof(g_fields[0].name) - 1] = '\0';
        g_fields[g_nfield].id = id;
        g_nfield++;
    }
    JNI_UNLOCK();
    return id;
}

static jfieldID jni_GetStaticFieldID(JNIEnv *e, jclass c, const char *n, const char *s)
{
    return jni_GetFieldID(e, c, n, s);
}

/* ---- exceptions (always clear) ---- */

static jthrowable jni_ExceptionOccurred(JNIEnv *e) { (void)e; return NULL; }
static void jni_ExceptionDescribe(JNIEnv *e) { (void)e; }
static void jni_ExceptionClear(JNIEnv *e) { (void)e; }
static jboolean jni_ExceptionCheck(JNIEnv *e) { (void)e; return JNI_FALSE; }
static jint jni_Throw(JNIEnv *e, jthrowable t) { (void)e; (void)t; return JNI_OK; }
static jint jni_ThrowNew(JNIEnv *e, jclass c, const char *m)
{
    (void)e; (void)c;
    fprintf(stderr, "[jni] ThrowNew: %s\n", m ? m : "");
    return JNI_OK;
}

static void jni_FatalError(JNIEnv *e, const char *msg)
{
    (void)e;
    fprintf(stderr, "[jni] FatalError: %s\n", msg ? msg : "");
    abort();
}

/* ---- monitors ---- */
static jint jni_MonitorEnter(JNIEnv *e, jobject o) { (void)e; (void)o; return JNI_OK; }
static jint jni_MonitorExit(JNIEnv *e, jobject o)  { (void)e; (void)o; return JNI_OK; }

static jint jni_GetJavaVM(JNIEnv *e, JavaVM **vm)
{
    (void)e;
    *vm = &g_vm_value;
    return JNI_OK;
}

static jint jni_RegisterNatives(JNIEnv *e, jclass c, const void *methods, jint n)
{
    (void)e; (void)c;
#ifdef PHOENIX_DEBUG
    {
        const struct { const char *name; const char *sig; void *fn; } *m = methods;
        int i;
        fprintf(stderr, "[jni] RegisterNatives: count=%d\n", (int)n);
        for (i = 0; i < n; i++)
            fprintf(stderr, "  native: %s %s -> %p\n", m[i].name, m[i].sig, m[i].fn);
    }
#else
    (void)methods; (void)n;
#endif
    return JNI_OK;
}

static jint jni_UnregisterNatives(JNIEnv *e, jclass c) { (void)e; (void)c; return JNI_OK; }
static jint jni_GetObjectRefType(JNIEnv *e, jobject o) { (void)e; (void)o; return 2; }

/* ---- arrays ---- */

static jsize jni_GetArrayLength(JNIEnv *e, jarray a)
{
    GenArray *g;
    (void)e;
    g = (GenArray *)a;
    if (!g || g->magic != ARR_MAGIC) return 0;
    return g->len;
}

/* Primitive array: New, Get/Release Elements, Get/Set Region */
#define PRIM_NEW(T, A, Name, esz)                                   \
static A jni_New##Name(JNIEnv *e, jsize n)                          \
{                                                                   \
    (void)e;                                                        \
    return (A)new_gen_array(n, esz, 0);                             \
}

#define PRIM_GET(T, A, Name, esz)                                   \
static T *jni_Get##Name##Elements(JNIEnv *e, A a, jboolean *c)     \
{                                                                   \
    GenArray *g;                                                    \
    (void)e;                                                        \
    if (c) *c = JNI_FALSE;                                          \
    g = check_array((jarray)a, esz, "Get" #Name "Elements");       \
    return g ? (T *)g->data : NULL;                                 \
}

#define PRIM_REL(T, A, Name)                                        \
static void jni_Release##Name##Elements(JNIEnv *e, A a, T *p, jint m) \
{ (void)e; (void)a; (void)p; (void)m; }

#define PRIM_GETR(T, A, Name, esz)                                  \
static void jni_Get##Name##Region(JNIEnv *e, A a, jsize s, jsize n, T *b) \
{                                                                   \
    GenArray *g;                                                    \
    (void)e;                                                        \
    g = check_array((jarray)a, esz, "Get" #Name "Region");         \
    if (g && s >= 0 && n >= 0 && s + n <= g->len)                   \
        memcpy(b, g->data + (size_t)s * esz, (size_t)n * esz);     \
}

#define PRIM_SETR(T, A, Name, esz)                                  \
static void jni_Set##Name##Region(JNIEnv *e, A a, jsize s, jsize n, const T *b) \
{                                                                   \
    GenArray *g;                                                    \
    (void)e;                                                        \
    g = check_array((jarray)a, esz, "Set" #Name "Region");         \
    if (g && s >= 0 && n >= 0 && s + n <= g->len)                   \
        memcpy(g->data + (size_t)s * esz, b, (size_t)n * esz);     \
}

#define DEF_PRIM_ARRAY(T, A, Name, esz)  \
    PRIM_NEW(T, A, Name, esz)            \
    PRIM_GET(T, A, Name, esz)            \
    PRIM_REL(T, A, Name)                 \
    PRIM_GETR(T, A, Name, esz)           \
    PRIM_SETR(T, A, Name, esz)

DEF_PRIM_ARRAY(jboolean, jbooleanArray, BooleanArray, 1)
DEF_PRIM_ARRAY(jbyte,    jbyteArray,    ByteArray,    1)
DEF_PRIM_ARRAY(jchar,    jcharArray,    CharArray,    2)
DEF_PRIM_ARRAY(jshort,   jshortArray,   ShortArray,   2)
DEF_PRIM_ARRAY(jint,     jintArray,     IntArray,     4)
DEF_PRIM_ARRAY(jlong,    jlongArray,    LongArray,    8)
DEF_PRIM_ARRAY(jfloat,   jfloatArray,   FloatArray,   4)
DEF_PRIM_ARRAY(jdouble,  jdoubleArray,  DoubleArray,  8)

static jobjectArray jni_NewObjectArray(JNIEnv *e, jsize n, jclass c, jobject init)
{
    GenArray *a;
    jsize i;
    (void)e; (void)c;
    a = new_gen_array(n, (uint8_t)sizeof(jobject), 1);
    if (a) {
        for (i = 0; i < n; i++)
            ((jobject *)a->data)[i] = init;
    }
    return (jobjectArray)a;
}

static jobject jni_GetObjectArrayElement(JNIEnv *e, jobjectArray a, jsize i)
{
    GenArray *g;
    (void)e;
    g = (GenArray *)a;
    if (!g || g->magic != ARR_MAGIC || !g->is_obj || i < 0 || i >= g->len)
        return NULL;
    return ((jobject *)g->data)[i];
}

static void jni_SetObjectArrayElement(JNIEnv *e, jobjectArray a, jsize i, jobject v)
{
    GenArray *g;
    (void)e;
    g = (GenArray *)a;
    if (!g || g->magic != ARR_MAGIC || !g->is_obj || i < 0 || i >= g->len)
        return;
    ((jobject *)g->data)[i] = v;
}

/* ---- strings ---- */

static jstring jni_NewStringUTF(JNIEnv *e, const char *s)
{
    size_t n;
    JStr *js;
    (void)e;
    if (!s) return NULL;
    n = strlen(s);
    js = (JStr *)malloc(sizeof(JStr) - 1 + n + 1);
    if (!js) return NULL;
    js->magic = STR_MAGIC;
    js->ulen = (jsize)n;
    memcpy(js->data, s, n + 1);
    return (jstring)js;
}

static jstring jni_NewString(JNIEnv *e, const jchar *u, jsize n)
{
    char tmp[1024];
    size_t pos = 0;
    jsize i;
    (void)e;
    if (!u) return NULL;
    for (i = 0; i < n && pos + 4 < sizeof(tmp); i++) {
        uint16_t c = u[i];
        if (c < 0x80)
            tmp[pos++] = (char)c;
        else if (c < 0x800) {
            tmp[pos++] = (char)(0xC0 | (c >> 6));
            tmp[pos++] = (char)(0x80 | (c & 0x3F));
        } else {
            tmp[pos++] = (char)(0xE0 | (c >> 12));
            tmp[pos++] = (char)(0x80 | ((c >> 6) & 0x3F));
            tmp[pos++] = (char)(0x80 | (c & 0x3F));
        }
    }
    tmp[pos] = 0;
    return jni_NewStringUTF(e, tmp);
}

static jsize jni_GetStringLength(JNIEnv *e, jstring s)
{
    JStr *js;
    jsize n = 0, i;
    (void)e;
    js = check_str(s, "GetStringLength");
    if (!js) return 0;
    for (i = 0; i < js->ulen; i++)
        if ((js->data[i] & 0xC0) != 0x80)
            n++;
    return n;
}

static const jchar *jni_GetStringChars(JNIEnv *e, jstring s, jboolean *c)
{
    JStr *js;
    jsize n, j = 0, i;
    jchar *out;
    (void)e;
    if (c) *c = JNI_TRUE;
    js = check_str(s, "GetStringChars");
    if (!js) return NULL;
    n = jni_GetStringLength(e, s);
    out = (jchar *)malloc(((size_t)n + 1) * sizeof(jchar));
    if (!out) return NULL;
    for (i = 0; i < js->ulen && j < n;) {
        unsigned char ch = (unsigned char)js->data[i];
        if (ch < 0x80) {
            out[j++] = ch;
            i++;
        } else if ((ch & 0xE0) == 0xC0 && i + 1 < js->ulen) {
            out[j++] = (jchar)(((ch & 0x1F) << 6) | (js->data[i+1] & 0x3F));
            i += 2;
        } else if (i + 2 < js->ulen) {
            out[j++] = (jchar)(((ch & 0x0F) << 12) |
                        ((js->data[i+1] & 0x3F) << 6) |
                        (js->data[i+2] & 0x3F));
            i += 3;
        } else { i++; }
    }
    out[j] = 0;
    return out;
}

static void jni_ReleaseStringChars(JNIEnv *e, jstring s, const jchar *p)
{
    (void)e; (void)s;
    free((void *)p);
}

static jsize jni_GetStringUTFLength(JNIEnv *e, jstring s)
{
    JStr *js;
    (void)e;
    js = check_str(s, "GetStringUTFLength");
    return js ? js->ulen : 0;
}

static const char *jni_GetStringUTFChars(JNIEnv *e, jstring s, jboolean *c)
{
    JStr *js;
    (void)e;
    if (c) *c = JNI_FALSE;
    js = check_str(s, "GetStringUTFChars");
    return js ? js->data : NULL;
}

static void jni_ReleaseStringUTFChars(JNIEnv *e, jstring s, const char *p)
{
    (void)e; (void)s; (void)p;
}

static void jni_GetStringRegion(JNIEnv *e, jstring s, jsize st, jsize n, jchar *b)
{
    const jchar *all = jni_GetStringChars(e, s, NULL);
    jsize len;
    if (!all) return;
    len = jni_GetStringLength(e, s);
    if (st >= 0 && n >= 0 && st + n <= len)
        memcpy(b, all + st, (size_t)n * sizeof(jchar));
    free((void *)all);
}

static void jni_GetStringUTFRegion(JNIEnv *e, jstring s, jsize st, jsize n, char *b)
{
    JStr *js;
    (void)e;
    js = check_str(s, "GetStringUTFRegion");
    if (js && st >= 0 && n >= 0 && st + n <= js->ulen)
        memcpy(b, js->data + st, (size_t)n);
}

/* ---- critical / direct buffers ---- */

static void *jni_GetPrimitiveArrayCritical(JNIEnv *e, jarray a, jboolean *c)
{
    GenArray *g;
    (void)e;
    if (c) *c = JNI_FALSE;
    g = (GenArray *)a;
    if (!g || g->magic != ARR_MAGIC) return NULL;
    return g->data;
}

static void jni_ReleasePrimitiveArrayCritical(JNIEnv *e, jarray a, void *p, jint m)
{
    (void)e; (void)a; (void)p; (void)m;
}

static const jchar *jni_GetStringCritical(JNIEnv *e, jstring s, jboolean *c)
{
    return jni_GetStringChars(e, s, c);
}

static void jni_ReleaseStringCritical(JNIEnv *e, jstring s, const jchar *p)
{
    jni_ReleaseStringChars(e, s, p);
}

static jobject jni_NewDirectByteBuffer(JNIEnv *e, void *addr, jlong cap)
{
    Dbb *d;
    (void)e;
    d = (Dbb *)malloc(sizeof(Dbb));
    if (!d) return NULL;
    d->magic = DBB_MAGIC;
    d->addr = addr;
    d->cap = cap;
    return (jobject)d;
}

static void *jni_GetDirectBufferAddress(JNIEnv *e, jobject b)
{
    Dbb *d;
    (void)e;
    d = (Dbb *)b;
    if (!d || d->magic != DBB_MAGIC) return NULL;
    return d->addr;
}

static jlong jni_GetDirectBufferCapacity(JNIEnv *e, jobject b)
{
    Dbb *d;
    (void)e;
    d = (Dbb *)b;
    if (!d || d->magic != DBB_MAGIC) return -1;
    return d->cap;
}

static jweak jni_NewWeakGlobalRef(JNIEnv *e, jobject o) { (void)e; return (jweak)o; }
static void jni_DeleteWeakGlobalRef(JNIEnv *e, jweak w) { (void)e; (void)w; }

/* ---- field get/set: log-and-default ---- */

#define DEF_FIELD_OPS(T, tname, zero)                                       \
static T jni_Get##tname##Field(JNIEnv *e, jobject o, jfieldID f)            \
{ (void)e; (void)o; (void)f; return zero; }                                \
static T jni_GetStatic##tname##Field(JNIEnv *e, jclass c, jfieldID f)       \
{ (void)e; (void)c; (void)f; return zero; }                                \
static void jni_Set##tname##Field(JNIEnv *e, jobject o, jfieldID f, T v)    \
{ (void)e; (void)o; (void)f; (void)v; }                                    \
static void jni_SetStatic##tname##Field(JNIEnv *e, jclass c, jfieldID f, T v) \
{ (void)e; (void)c; (void)f; (void)v; }

DEF_FIELD_OPS(jobject,  Object,  NULL)
DEF_FIELD_OPS(jboolean, Boolean, JNI_FALSE)
DEF_FIELD_OPS(jbyte,    Byte,    0)
DEF_FIELD_OPS(jchar,    Char,    0)
DEF_FIELD_OPS(jshort,   Short,   0)
DEF_FIELD_OPS(jint,     Int,     0)
DEF_FIELD_OPS(jlong,    Long,    0)
DEF_FIELD_OPS(jfloat,   Float,   0)
DEF_FIELD_OPS(jdouble,  Double,  0)

/* ==================================================================== */
/* Call dispatch: route bridge methods, default the rest                 */
/* ==================================================================== */

static jobject route_object(JNIEnv *e, jobject o, jmethodID m, const jvalue *a)
{
    (void)o;
    if (!lookup_method(m)) {
        fprintf(stderr, "[jni] CallObject: unknown id=%p\n", (void*)m);
        return NULL;
    }
    if (method_is(m, "invoke", "([B)[B")) {
        GenArray *ba = check_array((jarray)a[0].l, 1, "invoke frame");
        if (!ba) return NULL;
        return bridge_invoke(e, ba->data, (size_t)ba->len);
    }
    return NULL;
}

static void route_void(JNIEnv *e, jobject o, jmethodID m, const jvalue *a)
{
    (void)o;
    if (!lookup_method(m)) return;

    if (method_is(m, "applyOps", "([BI)V")) {
        GenArray *ba = check_array((jarray)a[0].l, 1, "applyOps ops");
        if (!ba) return;
        bridge_apply_ops(e, ba->data, (size_t)a[1].i);
        return;
    }
    if (method_is(m, "log", "(ILjava/lang/String;)V")) {
        JStr *js = check_str((jstring)a[1].l, "log msg");
        bridge_log(e, a[0].i, js ? js->data : "");
        return;
    }
}

/* Variadic → jvalue unpack for known bridge methods */
static jobject call_object_var(JNIEnv *e, jobject o, jmethodID m, va_list ap)
{
    if (method_is(m, "invoke", "([B)[B")) {
        jvalue a[1];
        a[0].l = va_arg(ap, jobject);
        return route_object(e, o, m, a);
    }
    return route_object(e, o, m, NULL);
}

static void call_void_var(JNIEnv *e, jobject o, jmethodID m, va_list ap)
{
    jvalue a[2];
    if (method_is(m, "applyOps", "([BI)V")) {
        a[0].l = va_arg(ap, jobject);
        a[1].i = va_arg(ap, jint);
        route_void(e, o, m, a);
        return;
    }
    if (method_is(m, "log", "(ILjava/lang/String;)V")) {
        a[0].i = va_arg(ap, jint);
        a[1].l = va_arg(ap, jobject);
        route_void(e, o, m, a);
        return;
    }
    route_void(e, o, m, NULL);
}

static jobject jni_CallObjectMethod(JNIEnv *e, jobject o, jmethodID m, ...)
{
    jobject r;
    va_list ap;
    va_start(ap, m);
    r = call_object_var(e, o, m, ap);
    va_end(ap);
    return r;
}
static jobject jni_CallObjectMethodV(JNIEnv *e, jobject o, jmethodID m, va_list ap)
{
    return call_object_var(e, o, m, ap);
}
static jobject jni_CallObjectMethodA(JNIEnv *e, jobject o, jmethodID m, const jvalue *a)
{
    return route_object(e, o, m, a);
}

static void jni_CallVoidMethod(JNIEnv *e, jobject o, jmethodID m, ...)
{
    va_list ap;
    va_start(ap, m);
    call_void_var(e, o, m, ap);
    va_end(ap);
}
static void jni_CallVoidMethodV(JNIEnv *e, jobject o, jmethodID m, va_list ap)
{
    call_void_var(e, o, m, ap);
}
static void jni_CallVoidMethodA(JNIEnv *e, jobject o, jmethodID m, const jvalue *a)
{
    route_void(e, o, m, a);
}

/* Nonvirtual/static share routing */
static jobject jni_CallNonvirtualObjectMethodA(JNIEnv *e, jobject o, jclass c,
                                               jmethodID m, const jvalue *a)
{
    (void)c;
    return route_object(e, o, m, a);
}
static void jni_CallNonvirtualVoidMethodA(JNIEnv *e, jobject o, jclass c,
                                          jmethodID m, const jvalue *a)
{
    (void)c;
    route_void(e, o, m, a);
}
static jobject jni_CallStaticObjectMethodA(JNIEnv *e, jclass c, jmethodID m,
                                           const jvalue *a)
{
    (void)c;
    return route_object(e, NULL, m, a);
}
static void jni_CallStaticVoidMethodA(JNIEnv *e, jclass c, jmethodID m, const jvalue *a)
{
    (void)c;
    route_void(e, NULL, m, a);
}

/* Scalar calls: log-and-zero */
#define DEF_CALL_SCALAR(T, tname, zero)                                     \
static T jni_Call##tname##MethodA(JNIEnv *e, jobject o, jmethodID m,        \
                                  const jvalue *a)                          \
{ (void)e; (void)o; (void)m; (void)a; return zero; }                       \
static T jni_CallNonvirtual##tname##MethodA(JNIEnv *e, jobject o, jclass c, \
                                            jmethodID m, const jvalue *a)   \
{ (void)e; (void)o; (void)c; (void)m; (void)a; return zero; }              \
static T jni_CallStatic##tname##MethodA(JNIEnv *e, jclass c, jmethodID m,   \
                                        const jvalue *a)                    \
{ (void)e; (void)c; (void)m; (void)a; return zero; }

DEF_CALL_SCALAR(jboolean, Boolean, JNI_FALSE)
DEF_CALL_SCALAR(jbyte,    Byte,    0)
DEF_CALL_SCALAR(jchar,    Char,    0)
DEF_CALL_SCALAR(jshort,   Short,   0)
DEF_CALL_SCALAR(jint,     Int,     0)
DEF_CALL_SCALAR(jlong,    Long,    0)
DEF_CALL_SCALAR(jfloat,   Float,   0)
DEF_CALL_SCALAR(jdouble,  Double,  0)

static jobject jni_NewObject(JNIEnv *e, jclass c, jmethodID m, ...)
{
    (void)e; (void)c; (void)m;
    return (jobject)&kGenericClass;
}
static jobject jni_NewObjectV(JNIEnv *e, jclass c, jmethodID m, va_list ap)
{
    (void)e; (void)c; (void)m; (void)ap;
    return (jobject)&kGenericClass;
}
static jobject jni_NewObjectA(JNIEnv *e, jclass c, jmethodID m, const jvalue *a)
{
    (void)e; (void)c; (void)m; (void)a;
    return (jobject)&kGenericClass;
}

static jclass jni_DefineClass(JNIEnv *e, const char *n, jobject l, const jbyte *b, jsize s)
{
    (void)e; (void)l; (void)b; (void)s;
    return n ? intern_class(n) : (jclass)&kGenericClass;
}

static jmethodID jni_FromReflectedMethod(JNIEnv *e, jobject m) { (void)e; return (jmethodID)m; }
static jfieldID jni_FromReflectedField(JNIEnv *e, jobject f) { (void)e; return (jfieldID)f; }
static jobject jni_ToReflected(JNIEnv *e, jclass c, void *id, jboolean s)
{
    (void)e; (void)c; (void)s;
    return (jobject)id;
}
static jclass jni_GetSuperclass(JNIEnv *e, jclass c) { (void)e; (void)c; return NULL; }
static jboolean jni_IsAssignableFrom(JNIEnv *e, jclass a, jclass b)
{
    (void)e; (void)a; (void)b;
    return JNI_TRUE;
}

/* ==================================================================== */
/* JavaVM invoke interface                                              */
/* ==================================================================== */

static jint vm_DestroyJavaVM(JavaVM *vm) { (void)vm; return JNI_OK; }

static jint vm_AttachCurrentThread(JavaVM *vm, void **env, void *args)
{
    (void)vm; (void)args;
    *env = &g_env_value;
    return JNI_OK;
}

static jint vm_DetachCurrentThread(JavaVM *vm) { (void)vm; return JNI_OK; }

static jint vm_GetEnv(JavaVM *vm, void **env, jint version)
{
    (void)vm; (void)version;
    *env = &g_env_value;
    return JNI_OK;
}

static jint vm_AttachCurrentThreadAsDaemon(JavaVM *vm, void **env, void *args)
{
    return vm_AttachCurrentThread(vm, env, args);
}

/* ==================================================================== */
/* Table init                                                           */
/* ==================================================================== */

void phoenix_jni_init(void)
{
    size_t n, i;

#ifdef _WIN32
    if (!g_jni_cs_init) {
        InitializeCriticalSection(&g_jni_cs);
        g_jni_cs_init = 1;
    }
#endif

    g_nclass = 0;
    g_nmethod = 0;
    g_nfield = 0;

    /* Fill all 233 slots with unimpl handler */
    n = sizeof(g_funcs) / sizeof(void *);
    for (i = 0; i < n; i++)
        ((void **)&g_funcs)[i] = (void *)jni_unimpl;

    /* 4 reserved slots stay as unimpl (indices 0-3) */

    g_funcs.GetVersion              = jni_GetVersion;
    g_funcs.DefineClass             = jni_DefineClass;
    g_funcs.FindClass               = jni_FindClass;
    g_funcs.FromReflectedMethod     = jni_FromReflectedMethod;
    g_funcs.FromReflectedField      = jni_FromReflectedField;
    g_funcs.ToReflectedMethod       = (jobject (*)(JNIEnv*, jclass, jmethodID, jboolean))jni_ToReflected;
    g_funcs.GetSuperclass           = jni_GetSuperclass;
    g_funcs.IsAssignableFrom        = jni_IsAssignableFrom;
    g_funcs.ToReflectedField        = (jobject (*)(JNIEnv*, jclass, jfieldID, jboolean))jni_ToReflected;
    g_funcs.Throw                   = jni_Throw;
    g_funcs.ThrowNew                = jni_ThrowNew;
    g_funcs.ExceptionOccurred       = jni_ExceptionOccurred;
    g_funcs.ExceptionDescribe       = jni_ExceptionDescribe;
    g_funcs.ExceptionClear          = jni_ExceptionClear;
    g_funcs.FatalError              = jni_FatalError;
    g_funcs.PushLocalFrame          = jni_PushLocalFrame;
    g_funcs.PopLocalFrame           = jni_PopLocalFrame;
    g_funcs.NewGlobalRef            = jni_NewGlobalRef;
    g_funcs.DeleteGlobalRef         = jni_DeleteGlobalRef;
    g_funcs.DeleteLocalRef          = jni_DeleteLocalRef;
    g_funcs.IsSameObject            = jni_IsSameObject;
    g_funcs.NewLocalRef             = jni_NewLocalRef;
    g_funcs.EnsureLocalCapacity     = jni_EnsureLocalCapacity;
    g_funcs.AllocObject             = jni_AllocObject;
    g_funcs.NewObject               = jni_NewObject;
    g_funcs.NewObjectV              = jni_NewObjectV;
    g_funcs.NewObjectA              = jni_NewObjectA;
    g_funcs.GetObjectClass          = jni_GetObjectClass;
    g_funcs.IsInstanceOf            = jni_IsInstanceOf;
    g_funcs.GetMethodID             = jni_GetMethodID;

    g_funcs.CallObjectMethod        = jni_CallObjectMethod;
    g_funcs.CallObjectMethodV       = jni_CallObjectMethodV;
    g_funcs.CallObjectMethodA       = jni_CallObjectMethodA;
    g_funcs.CallBooleanMethodA      = jni_CallBooleanMethodA;
    g_funcs.CallByteMethodA         = jni_CallByteMethodA;
    g_funcs.CallCharMethodA         = jni_CallCharMethodA;
    g_funcs.CallShortMethodA        = jni_CallShortMethodA;
    g_funcs.CallIntMethodA          = jni_CallIntMethodA;
    g_funcs.CallLongMethodA         = jni_CallLongMethodA;
    g_funcs.CallFloatMethodA        = jni_CallFloatMethodA;
    g_funcs.CallDoubleMethodA       = jni_CallDoubleMethodA;
    g_funcs.CallVoidMethod          = jni_CallVoidMethod;
    g_funcs.CallVoidMethodV         = jni_CallVoidMethodV;
    g_funcs.CallVoidMethodA         = jni_CallVoidMethodA;

    g_funcs.CallNonvirtualObjectMethodA = jni_CallNonvirtualObjectMethodA;
    g_funcs.CallNonvirtualBooleanMethodA = jni_CallNonvirtualBooleanMethodA;
    g_funcs.CallNonvirtualByteMethodA   = jni_CallNonvirtualByteMethodA;
    g_funcs.CallNonvirtualCharMethodA   = jni_CallNonvirtualCharMethodA;
    g_funcs.CallNonvirtualShortMethodA  = jni_CallNonvirtualShortMethodA;
    g_funcs.CallNonvirtualIntMethodA    = jni_CallNonvirtualIntMethodA;
    g_funcs.CallNonvirtualLongMethodA   = jni_CallNonvirtualLongMethodA;
    g_funcs.CallNonvirtualFloatMethodA  = jni_CallNonvirtualFloatMethodA;
    g_funcs.CallNonvirtualDoubleMethodA = jni_CallNonvirtualDoubleMethodA;
    g_funcs.CallNonvirtualVoidMethodA   = jni_CallNonvirtualVoidMethodA;

    g_funcs.GetFieldID              = jni_GetFieldID;
    g_funcs.GetObjectField          = jni_GetObjectField;
    g_funcs.GetBooleanField         = jni_GetBooleanField;
    g_funcs.GetByteField            = jni_GetByteField;
    g_funcs.GetCharField            = jni_GetCharField;
    g_funcs.GetShortField           = jni_GetShortField;
    g_funcs.GetIntField             = jni_GetIntField;
    g_funcs.GetLongField            = jni_GetLongField;
    g_funcs.GetFloatField           = jni_GetFloatField;
    g_funcs.GetDoubleField          = jni_GetDoubleField;
    g_funcs.SetObjectField          = jni_SetObjectField;
    g_funcs.SetBooleanField         = jni_SetBooleanField;
    g_funcs.SetByteField            = jni_SetByteField;
    g_funcs.SetCharField            = jni_SetCharField;
    g_funcs.SetShortField           = jni_SetShortField;
    g_funcs.SetIntField             = jni_SetIntField;
    g_funcs.SetLongField            = jni_SetLongField;
    g_funcs.SetFloatField           = jni_SetFloatField;
    g_funcs.SetDoubleField          = jni_SetDoubleField;

    g_funcs.GetStaticMethodID       = jni_GetStaticMethodID;
    g_funcs.CallStaticObjectMethodA = jni_CallStaticObjectMethodA;
    g_funcs.CallStaticBooleanMethodA = jni_CallStaticBooleanMethodA;
    g_funcs.CallStaticByteMethodA   = jni_CallStaticByteMethodA;
    g_funcs.CallStaticCharMethodA   = jni_CallStaticCharMethodA;
    g_funcs.CallStaticShortMethodA  = jni_CallStaticShortMethodA;
    g_funcs.CallStaticIntMethodA    = jni_CallStaticIntMethodA;
    g_funcs.CallStaticLongMethodA   = jni_CallStaticLongMethodA;
    g_funcs.CallStaticFloatMethodA  = jni_CallStaticFloatMethodA;
    g_funcs.CallStaticDoubleMethodA = jni_CallStaticDoubleMethodA;
    g_funcs.CallStaticVoidMethodA   = jni_CallStaticVoidMethodA;

    g_funcs.GetStaticFieldID        = jni_GetStaticFieldID;
    g_funcs.GetStaticObjectField    = jni_GetStaticObjectField;
    g_funcs.GetStaticBooleanField   = jni_GetStaticBooleanField;
    g_funcs.GetStaticByteField      = jni_GetStaticByteField;
    g_funcs.GetStaticCharField      = jni_GetStaticCharField;
    g_funcs.GetStaticShortField     = jni_GetStaticShortField;
    g_funcs.GetStaticIntField       = jni_GetStaticIntField;
    g_funcs.GetStaticLongField      = jni_GetStaticLongField;
    g_funcs.GetStaticFloatField     = jni_GetStaticFloatField;
    g_funcs.GetStaticDoubleField    = jni_GetStaticDoubleField;
    g_funcs.SetStaticObjectField    = jni_SetStaticObjectField;
    g_funcs.SetStaticBooleanField   = jni_SetStaticBooleanField;
    g_funcs.SetStaticByteField      = jni_SetStaticByteField;
    g_funcs.SetStaticCharField      = jni_SetStaticCharField;
    g_funcs.SetStaticShortField     = jni_SetStaticShortField;
    g_funcs.SetStaticIntField       = jni_SetStaticIntField;
    g_funcs.SetStaticLongField      = jni_SetStaticLongField;
    g_funcs.SetStaticFloatField     = jni_SetStaticFloatField;
    g_funcs.SetStaticDoubleField    = jni_SetStaticDoubleField;

    g_funcs.NewString               = jni_NewString;
    g_funcs.GetStringLength         = jni_GetStringLength;
    g_funcs.GetStringChars          = jni_GetStringChars;
    g_funcs.ReleaseStringChars      = jni_ReleaseStringChars;
    g_funcs.NewStringUTF            = jni_NewStringUTF;
    g_funcs.GetStringUTFLength      = jni_GetStringUTFLength;
    g_funcs.GetStringUTFChars       = jni_GetStringUTFChars;
    g_funcs.ReleaseStringUTFChars   = jni_ReleaseStringUTFChars;

    g_funcs.GetArrayLength          = jni_GetArrayLength;
    g_funcs.NewObjectArray          = jni_NewObjectArray;
    g_funcs.GetObjectArrayElement   = jni_GetObjectArrayElement;
    g_funcs.SetObjectArrayElement   = jni_SetObjectArrayElement;

    g_funcs.NewBooleanArray         = jni_NewBooleanArray;
    g_funcs.NewByteArray            = jni_NewByteArray;
    g_funcs.NewCharArray            = jni_NewCharArray;
    g_funcs.NewShortArray           = jni_NewShortArray;
    g_funcs.NewIntArray             = jni_NewIntArray;
    g_funcs.NewLongArray            = jni_NewLongArray;
    g_funcs.NewFloatArray           = jni_NewFloatArray;
    g_funcs.NewDoubleArray          = jni_NewDoubleArray;

    g_funcs.GetBooleanArrayElements = jni_GetBooleanArrayElements;
    g_funcs.GetByteArrayElements    = jni_GetByteArrayElements;
    g_funcs.GetCharArrayElements    = jni_GetCharArrayElements;
    g_funcs.GetShortArrayElements   = jni_GetShortArrayElements;
    g_funcs.GetIntArrayElements     = jni_GetIntArrayElements;
    g_funcs.GetLongArrayElements    = jni_GetLongArrayElements;
    g_funcs.GetFloatArrayElements   = jni_GetFloatArrayElements;
    g_funcs.GetDoubleArrayElements  = jni_GetDoubleArrayElements;

    g_funcs.ReleaseBooleanArrayElements = jni_ReleaseBooleanArrayElements;
    g_funcs.ReleaseByteArrayElements    = jni_ReleaseByteArrayElements;
    g_funcs.ReleaseCharArrayElements    = jni_ReleaseCharArrayElements;
    g_funcs.ReleaseShortArrayElements   = jni_ReleaseShortArrayElements;
    g_funcs.ReleaseIntArrayElements     = jni_ReleaseIntArrayElements;
    g_funcs.ReleaseLongArrayElements    = jni_ReleaseLongArrayElements;
    g_funcs.ReleaseFloatArrayElements   = jni_ReleaseFloatArrayElements;
    g_funcs.ReleaseDoubleArrayElements  = jni_ReleaseDoubleArrayElements;

    g_funcs.GetBooleanArrayRegion   = jni_GetBooleanArrayRegion;
    g_funcs.GetByteArrayRegion      = jni_GetByteArrayRegion;
    g_funcs.GetCharArrayRegion      = jni_GetCharArrayRegion;
    g_funcs.GetShortArrayRegion     = jni_GetShortArrayRegion;
    g_funcs.GetIntArrayRegion       = jni_GetIntArrayRegion;
    g_funcs.GetLongArrayRegion      = jni_GetLongArrayRegion;
    g_funcs.GetFloatArrayRegion     = jni_GetFloatArrayRegion;
    g_funcs.GetDoubleArrayRegion    = jni_GetDoubleArrayRegion;

    g_funcs.SetBooleanArrayRegion   = jni_SetBooleanArrayRegion;
    g_funcs.SetByteArrayRegion      = jni_SetByteArrayRegion;
    g_funcs.SetCharArrayRegion      = jni_SetCharArrayRegion;
    g_funcs.SetShortArrayRegion     = jni_SetShortArrayRegion;
    g_funcs.SetIntArrayRegion       = jni_SetIntArrayRegion;
    g_funcs.SetLongArrayRegion      = jni_SetLongArrayRegion;
    g_funcs.SetFloatArrayRegion     = jni_SetFloatArrayRegion;
    g_funcs.SetDoubleArrayRegion    = jni_SetDoubleArrayRegion;

    g_funcs.RegisterNatives         = jni_RegisterNatives;
    g_funcs.UnregisterNatives       = jni_UnregisterNatives;
    g_funcs.MonitorEnter            = jni_MonitorEnter;
    g_funcs.MonitorExit             = jni_MonitorExit;
    g_funcs.GetJavaVM               = jni_GetJavaVM;
    g_funcs.GetStringRegion         = jni_GetStringRegion;
    g_funcs.GetStringUTFRegion      = jni_GetStringUTFRegion;
    g_funcs.GetPrimitiveArrayCritical       = jni_GetPrimitiveArrayCritical;
    g_funcs.ReleasePrimitiveArrayCritical   = jni_ReleasePrimitiveArrayCritical;
    g_funcs.GetStringCritical       = jni_GetStringCritical;
    g_funcs.ReleaseStringCritical   = jni_ReleaseStringCritical;
    g_funcs.NewWeakGlobalRef        = jni_NewWeakGlobalRef;
    g_funcs.DeleteWeakGlobalRef     = jni_DeleteWeakGlobalRef;
    g_funcs.ExceptionCheck          = jni_ExceptionCheck;
    g_funcs.NewDirectByteBuffer     = jni_NewDirectByteBuffer;
    g_funcs.GetDirectBufferAddress  = jni_GetDirectBufferAddress;
    g_funcs.GetDirectBufferCapacity = jni_GetDirectBufferCapacity;
    g_funcs.GetObjectRefType        = jni_GetObjectRefType;

    /* Wire up double indirection */
    g_env_value = &g_funcs;
    g_vm_value  = &g_vm_funcs;

    /* JavaVM table */
    g_vm_funcs.DestroyJavaVM                = vm_DestroyJavaVM;
    g_vm_funcs.AttachCurrentThread          = vm_AttachCurrentThread;
    g_vm_funcs.DetachCurrentThread          = vm_DetachCurrentThread;
    g_vm_funcs.GetEnv                       = vm_GetEnv;
    g_vm_funcs.AttachCurrentThreadAsDaemon  = vm_AttachCurrentThreadAsDaemon;
}

/* Convenience: create a byte array with data for bridge replies */
jobject phoenix_jni_new_byte_array_with(const uint8_t *data, size_t len)
{
    GenArray *a = new_gen_array((jsize)len, 1, 0);
    if (!a) return NULL;
    if (len) memcpy(a->data, data, len);
    return (jobject)a;
}
