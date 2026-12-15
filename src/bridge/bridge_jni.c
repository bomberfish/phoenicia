#include "msvc_compat.h"
/*
 * bridge_jni.c -- Fake JNI environment for the Phoenix .so
 *
 * Provides a minimal JNIEnv/JavaVM that the Phoenix Rust core uses to
 * call bridge methods: invoke([B)[B, applyOps([BI)V, log(ILjava/lang/String;)V.
 *
 * Port of phoenix-qt's jni_shim.c for WP8.1 (C89/MSVC compatible).
 */
#include "bridge_jni.h"
#include "bridge.h"

#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#include <windows.h>
static CRITICAL_SECTION g_jni_cs;
static int g_jni_cs_init;
#define JNI_LOCK()   EnterCriticalSection(&g_jni_cs)
#define JNI_UNLOCK() LeaveCriticalSection(&g_jni_cs)
#else
#include <pthread.h>
static pthread_mutex_t g_jni_mu = PTHREAD_MUTEX_INITIALIZER;
#define JNI_LOCK()   pthread_mutex_lock(&g_jni_mu)
#define JNI_UNLOCK() pthread_mutex_unlock(&g_jni_mu)
#endif

/* ---- globals ---- */

static struct JNINativeInterface_ g_funcs;
static JNIEnv g_env_value = &g_funcs;
static struct JNIInvokeInterface_ g_vm_funcs;
static JavaVM g_vm_value = &g_vm_funcs;

JNIEnv *host_env(void)  { return &g_env_value; }
JavaVM *host_vm(void)   { return &g_vm_value; }

static const char kBridgeObj;
static const char kRuntimeClass;
static const char kBridgeClass;
static const char kGenericClass;

jobject host_bridge_obj(void)    { return (jobject)&kBridgeObj; }
jclass  host_runtime_class(void) { return (jclass)&kRuntimeClass; }

/* The media engine's two Java objects: the application Context it is
   given at nativeInit, and the Listener whose onEvent it calls.  Neither
   has anything behind it but its address; a call of
   onEvent(String, String) on any object goes to whoever listens. */
static const char kContextObj;
static const char kListenerObj;
jobject host_context_obj(void)  { return (jobject)&kContextObj; }
jobject host_listener_obj(void) { return (jobject)&kListenerObj; }

static void (*g_on_event)(const char *kind, const char *json);
void host_jni_set_listener(void (*fn)(const char *kind, const char *json)) { g_on_event = fn; }

#define SIG_ON_EVENT "(Ljava/lang/String;Ljava/lang/String;)V"

/* ---- unimplemented slots ----
 *
 * A JNI function the bridge doesn't implement used to abort, so a newer
 * build of Discord that calls one more of them simply died.  Each slot now
 * gets its own small function: it logs the slot's index in the JNI
 * function table (jni.h's order: 4 reserved, then GetVersion is 4), once,
 * and returns 0 -- NULL, JNI_FALSE or 0, which JNI callers mostly take as
 * a failure they handle.
 */

static jlong jni_unimpl_at(int slot)
{
    static uint8_t s_told[320];
    if (slot >= 0 && slot < (int)sizeof(s_told) && !s_told[slot]) {
        s_told[slot] = 1;
        fprintf(stderr, "JNI-UNIMPL: function %d of the JNI table is not implemented; it returns 0\n", slot);
    }
    return 0;
}

#define JU(a, b, c) static jlong jni_un_##a##b##c(void) { return jni_unimpl_at(a * 100 + b * 10 + c); }
#define JU10(a, b) JU(a, b, 0) JU(a, b, 1) JU(a, b, 2) JU(a, b, 3) JU(a, b, 4) \
                   JU(a, b, 5) JU(a, b, 6) JU(a, b, 7) JU(a, b, 8) JU(a, b, 9)
#define JU100(a) JU10(a, 0) JU10(a, 1) JU10(a, 2) JU10(a, 3) JU10(a, 4) \
                 JU10(a, 5) JU10(a, 6) JU10(a, 7) JU10(a, 8) JU10(a, 9)
JU100(0) JU100(1) JU100(2)
#undef JU
#define JU(a, b, c) (void *)jni_un_##a##b##c,
static void *const s_jni_unimpl[300] = { JU100(0) JU100(1) JU100(2) };
#undef JU
#undef JU10
#undef JU100

/* ---- natives the guest registers ----
 *
 * A library may hand its Java entry points to RegisterNatives instead of
 * exporting them by name; these are kept, so that the host can still find
 * them (host_jni_registered).
 */

#define MAX_NATIVES 128
static struct { char cls[96]; char name[64]; void *fn; } g_natives[MAX_NATIVES];
static int g_nnatives;

void *host_jni_registered(const char *name)
{
    int i;
    for (i = 0; i < g_nnatives; i++)
        if (strcmp(g_natives[i].name, name) == 0) return g_natives[i].fn;
    return NULL;
}

/* ---- registries: classes, methods, fields ---- */

#define MAX_CLASSES 64
static struct {
    char name[128];
    jclass clazz;
} g_classes[MAX_CLASSES];
static int g_nclass;

static jclass intern_class(const char *name)
{
    int i;
    JNI_LOCK();
    for (i = 0; i < g_nclass; i++) {
        if (!strcmp(g_classes[i].name, name)) {
            JNI_UNLOCK();
            return g_classes[i].clazz;
        }
    }
    if (g_nclass < MAX_CLASSES) {
        jclass c = (jclass)&g_classes[g_nclass];
        snprintf(g_classes[g_nclass].name, sizeof(g_classes[0].name), "%s", name);
        g_classes[g_nclass].clazz = c;
        g_nclass++;
        JNI_UNLOCK();
        return c;
    }
    JNI_UNLOCK();
    return (jclass)&kGenericClass;
}

static const char *class_name(jclass c)
{
    int i;
    if (c == (jclass)&kBridgeClass)  return "GuestHost(bridge)";
    if (c == (jclass)&kRuntimeClass) return "WasmRuntime";
    for (i = 0; i < g_nclass; i++)
        if (g_classes[i].clazz == c)
            return g_classes[i].name;
    return "?";
}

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
    JNI_LOCK();
    for (i = 0; i < g_nmethod; i++) {
        if (g_methods[i].clazz == c && !strcmp(g_methods[i].name, name) &&
            !strcmp(g_methods[i].sig, sig)) {
            JNI_UNLOCK();
            return g_methods[i].id;
        }
    }
    if (g_nmethod < MAX_METHODS) {
        jmethodID id = (jmethodID)(uintptr_t)(g_nmethod + 1);
        g_methods[g_nmethod].clazz = c;
        snprintf(g_methods[g_nmethod].name, sizeof(g_methods[0].name), "%s", name);
        snprintf(g_methods[g_nmethod].sig, sizeof(g_methods[0].sig), "%s", sig);
        g_methods[g_nmethod].id = id;
        g_nmethod++;
        JNI_UNLOCK();
        return id;
    }
    JNI_UNLOCK();
    return NULL;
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
    return m && !strcmp(m->name, name) && !strcmp(m->sig, sig);
}

typedef struct {
    char name[96];
    jfieldID id;
} FieldEntry;

#define MAX_FIELDS 128
static FieldEntry g_fields[MAX_FIELDS];
static int g_nfield;

/* ---- fake arrays: magic-tagged ---- */

#define ARR_MAGIC 0xBAADC0DEu
typedef struct {
    uint32_t magic;
    jsize len;
    uint8_t elem;
    uint8_t is_obj;
    uint8_t data[1]; /* flexible array (C89: [1]) */
} GenArray;

static GenArray *new_gen_array(jsize len, uint8_t elem, uint8_t is_obj)
{
    size_t esz = is_obj ? sizeof(jobject) : (size_t)elem;
    size_t total = sizeof(GenArray) - 1 + (size_t)(len > 0 ? len : 1) * esz;
    GenArray *a = (GenArray *)calloc(1, total);
    if (!a) return NULL;
    a->magic = ARR_MAGIC;
    a->len = len;
    a->elem = elem;
    a->is_obj = is_obj;
    return a;
}

static GenArray *check_array(jarray arr, uint8_t elem, const char *what)
{
    GenArray *a = (GenArray *)arr;
    if (!a || a->magic != ARR_MAGIC) {
        fprintf(stderr, "JNI %s: bad array %p\n", what, (void*)arr);
        return NULL;
    }
    if (!a->is_obj && a->elem != elem) {
        fprintf(stderr, "JNI %s: elem mismatch\n", what);
        return NULL;
    }
    return a;
}

/* ---- fake strings: magic-tagged ---- */

#define STR_MAGIC 0x5712C0DEu
typedef struct {
    uint32_t magic;
    jsize ulen;
    char data[1]; /* flexible array */
} JStr;

static JStr *check_str(jstring s, const char *what)
{
    JStr *js = (JStr *)s;
    if (!js || js->magic != STR_MAGIC) {
        fprintf(stderr, "JNI %s: bad string %p\n", what, (void*)s);
        return NULL;
    }
    return js;
}

/* ---- fake direct byte buffers ---- */

#define DBB_MAGIC 0xD18EC0DEu
typedef struct {
    uint32_t magic;
    void *addr;
    jlong cap;
} Dbb;

/* ---- trivial JNI slots ---- */

static jint jni_GetVersion(JNIEnv *e)
{
    (void)e;
    return JNI_VERSION_1_6;
}

static jclass jni_FindClass(JNIEnv *e, const char *name)
{
    (void)e;
    return name ? intern_class(name) : NULL;
}

static jclass jni_GetObjectClass(JNIEnv *e, jobject o)
{
    (void)e;
    if (o == host_bridge_obj()) return (jclass)&kBridgeClass;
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
    return a == b ? JNI_TRUE : JNI_FALSE;
}

static jobject jni_NewGlobalRef(JNIEnv *e, jobject o)   { (void)e; return o; }
static void jni_DeleteGlobalRef(JNIEnv *e, jobject o)   { (void)e; (void)o; }
static jobject jni_NewLocalRef(JNIEnv *e, jobject o)    { (void)e; return o; }
static void jni_DeleteLocalRef(JNIEnv *e, jobject o)    { (void)e; (void)o; }

static jint jni_PushLocalFrame(JNIEnv *e, jint n)
{
    (void)e; (void)n;
    return JNI_OK;
}

static jobject jni_PopLocalFrame(JNIEnv *e, jobject r)
{
    (void)e;
    return r;
}

static jint jni_EnsureLocalCapacity(JNIEnv *e, jint n)
{
    (void)e; (void)n;
    return JNI_OK;
}

static jobject jni_AllocObject(JNIEnv *e, jclass c)
{
    (void)e; (void)c;
    return (jobject)&kGenericClass;
}

static jmethodID jni_GetMethodID(JNIEnv *e, jclass c, const char *n, const char *s)
{
    (void)e;
    if (!n || !s) return NULL;
    return intern_method(c, n, s);
}

static jmethodID jni_GetStaticMethodID(JNIEnv *e, jclass c, const char *n, const char *s)
{
    return jni_GetMethodID(e, c, n, s);
}

static jfieldID jni_GetFieldID(JNIEnv *e, jclass c, const char *n, const char *s)
{
    int i;
    (void)e; (void)c; (void)s;
    JNI_LOCK();
    for (i = 0; i < g_nfield; i++) {
        if (!strcmp(g_fields[i].name, n)) {
            JNI_UNLOCK();
            return g_fields[i].id;
        }
    }
    if (g_nfield < MAX_FIELDS) {
        jfieldID id = (jfieldID)(uintptr_t)(g_nfield + 1);
        snprintf(g_fields[g_nfield].name, sizeof(g_fields[0].name), "%s", n);
        g_fields[g_nfield].id = id;
        g_nfield++;
        JNI_UNLOCK();
        return id;
    }
    JNI_UNLOCK();
    return NULL;
}

static jfieldID jni_GetStaticFieldID(JNIEnv *e, jclass c, const char *n, const char *s)
{
    return jni_GetFieldID(e, c, n, s);
}

static jint jni_Throw(JNIEnv *e, jthrowable t)
{
    (void)e;
    fprintf(stderr, "JNI Throw: %p\n", t);
    return JNI_OK;
}

static jint jni_ThrowNew(JNIEnv *e, jclass c, const char *msg)
{
    (void)e;
    fprintf(stderr, "JNI ThrowNew: %s: %s\n", class_name(c), msg ? msg : "");
    return JNI_OK;
}

static jthrowable jni_ExceptionOccurred(JNIEnv *e) { (void)e; return NULL; }
static void jni_ExceptionDescribe(JNIEnv *e) { (void)e; }
static void jni_ExceptionClear(JNIEnv *e) { (void)e; }
static jboolean jni_ExceptionCheck(JNIEnv *e) { (void)e; return JNI_FALSE; }

static void jni_FatalError(JNIEnv *e, const char *msg)
{
    (void)e;
    fprintf(stderr, "JNI FatalError: %s\n", msg ? msg : "");
    abort();
}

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
    int i;
    typedef struct { const char *name; const char *sig; void *fn; } NativeMethod;
    const NativeMethod *m = (const NativeMethod *)methods;
    (void)e;
    fprintf(stderr, "JNI RegisterNatives: %s count=%d\n", class_name(c), (int)n);
    for (i = 0; i < n; i++) {
        fprintf(stderr, "  native: %s %s -> %p\n", m[i].name, m[i].sig, m[i].fn);
        if (g_nnatives < MAX_NATIVES && m[i].name) {
            snprintf(g_natives[g_nnatives].cls, sizeof(g_natives[0].cls), "%s", class_name(c));
            snprintf(g_natives[g_nnatives].name, sizeof(g_natives[0].name), "%s", m[i].name);
            g_natives[g_nnatives].fn = m[i].fn;
            g_nnatives++;
        }
    }
    return JNI_OK;
}

static jint jni_UnregisterNatives(JNIEnv *e, jclass c) { (void)e; (void)c; return JNI_OK; }
static jint jni_GetObjectRefType(JNIEnv *e, jobject o)  { (void)e; (void)o; return 2; }

/* ---- arrays ---- */

static jsize jni_GetArrayLength(JNIEnv *e, jarray a)
{
    GenArray *g = (GenArray *)a;
    (void)e;
    if (!g || g->magic != ARR_MAGIC) return 0;
    return g->len;
}

#define DEF_PRIM_ARRAY(T, A, N, esz)                                         \
    static A jni_New##N(JNIEnv *e, jsize n)                                  \
    {                                                                        \
        (void)e;                                                             \
        return (A)new_gen_array(n, esz, 0);                                  \
    }                                                                        \
    static T *jni_Get##N##Elements(JNIEnv *e, A a, jboolean *c)              \
    {                                                                        \
        GenArray *g;                                                         \
        (void)e;                                                             \
        if (c) *c = JNI_FALSE;                                               \
        g = check_array((jarray)a, esz, "Get" #N "Elements");               \
        return g ? (T *)g->data : NULL;                                      \
    }                                                                        \
    static void jni_Release##N##Elements(JNIEnv *e, A a, T *p, jint m)       \
    {                                                                        \
        (void)e; (void)a; (void)p; (void)m;                                 \
    }                                                                        \
    static void jni_Get##N##Region(JNIEnv *e, A a, jsize s, jsize n, T *b)   \
    {                                                                        \
        GenArray *g;                                                         \
        (void)e;                                                             \
        g = check_array((jarray)a, esz, "Get" #N "Region");                 \
        if (!g || s < 0 || n < 0 || s + n > g->len) return;                 \
        memcpy(b, g->data + (size_t)s * esz, (size_t)n * esz);              \
    }                                                                        \
    static void jni_Set##N##Region(JNIEnv *e, A a, jsize s, jsize n,         \
                                   const T *b)                               \
    {                                                                        \
        GenArray *g;                                                         \
        (void)e;                                                             \
        g = check_array((jarray)a, esz, "Set" #N "Region");                 \
        if (!g || s < 0 || n < 0 || s + n > g->len) return;                 \
        memcpy(g->data + (size_t)s * esz, b, (size_t)n * esz);              \
    }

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
    jsize i;
    GenArray *a;
    (void)e; (void)c;
    a = new_gen_array(n, (uint8_t)sizeof(jobject), 1);
    if (!a) return NULL;
    for (i = 0; i < n; i++)
        ((jobject *)a->data)[i] = init;
    return (jobjectArray)a;
}

static jobject jni_GetObjectArrayElement(JNIEnv *e, jobjectArray a, jsize i)
{
    GenArray *g = (GenArray *)a;
    (void)e;
    if (!g || g->magic != ARR_MAGIC || !g->is_obj || i < 0 || i >= g->len)
        return NULL;
    return ((jobject *)g->data)[i];
}

static void jni_SetObjectArrayElement(JNIEnv *e, jobjectArray a, jsize i, jobject v)
{
    GenArray *g = (GenArray *)a;
    (void)e;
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
    jsize i;
    char tmp[1024];
    size_t pos = 0;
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
    jsize n = 0, i;
    JStr *js;
    (void)e;
    js = check_str(s, "GetStringLength");
    if (!js) return 0;
    for (i = 0; i < js->ulen; i++)
        if ((js->data[i] & 0xC0) != 0x80) n++;
    return n;
}

static const jchar *jni_GetStringChars(JNIEnv *e, jstring s, jboolean *c)
{
    JStr *js;
    jsize n, j, i;
    jchar *out;
    (void)e;
    if (c) *c = JNI_TRUE;
    js = check_str(s, "GetStringChars");
    if (!js) return NULL;
    n = jni_GetStringLength(e, s);
    out = (jchar *)malloc(((size_t)n + 1) * sizeof(jchar));
    if (!out) return NULL;
    j = 0;
    for (i = 0; i < js->ulen && j < n;) {
        unsigned char ch = (unsigned char)js->data[i];
        if (ch < 0x80) {
            out[j++] = ch; i++;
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
    jsize len;
    const jchar *all = jni_GetStringChars(e, s, NULL);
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
    if (!js || st < 0 || n < 0 || st + n > js->ulen) return;
    memcpy(b, js->data + st, (size_t)n);
}

/* ---- critical / direct buffers ---- */

static void *jni_GetPrimitiveArrayCritical(JNIEnv *e, jarray a, jboolean *c)
{
    GenArray *g = (GenArray *)a;
    (void)e;
    if (c) *c = JNI_FALSE;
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
    Dbb *d = (Dbb *)b;
    (void)e;
    if (!d || d->magic != DBB_MAGIC) return NULL;
    return d->addr;
}

static jlong jni_GetDirectBufferCapacity(JNIEnv *e, jobject b)
{
    Dbb *d = (Dbb *)b;
    (void)e;
    if (!d || d->magic != DBB_MAGIC) return -1;
    return d->cap;
}

static jweak jni_NewWeakGlobalRef(JNIEnv *e, jobject o) { (void)e; return (jweak)o; }
static void jni_DeleteWeakGlobalRef(JNIEnv *e, jweak w) { (void)e; (void)w; }

/* ---- fields: log-and-default ---- */

#define DEF_GET_FIELD(T, tname, zero)                                        \
    static T jni_Get##tname##Field(JNIEnv *e, jobject o, jfieldID f)         \
    { (void)e; (void)o; (void)f; return zero; }                             \
    static T jni_GetStatic##tname##Field(JNIEnv *e, jclass c, jfieldID f)    \
    { (void)e; (void)c; (void)f; return zero; }                             \
    static void jni_Set##tname##Field(JNIEnv *e, jobject o, jfieldID f, T v) \
    { (void)e; (void)o; (void)f; (void)v; }                                 \
    static void jni_SetStatic##tname##Field(JNIEnv *e, jclass c, jfieldID f, \
                                            T v)                             \
    { (void)e; (void)c; (void)f; (void)v; }

DEF_GET_FIELD(jobject,  Object,  NULL)
DEF_GET_FIELD(jboolean, Boolean, JNI_FALSE)
DEF_GET_FIELD(jbyte,    Byte,    0)
DEF_GET_FIELD(jchar,    Char,    0)
DEF_GET_FIELD(jshort,   Short,   0)
DEF_GET_FIELD(jint,     Int,     0)
DEF_GET_FIELD(jlong,    Long,    0)
DEF_GET_FIELD(jfloat,   Float,   0)
DEF_GET_FIELD(jdouble,  Double,  0)

/* ---- Call dispatch: route bridge methods ---- */

static jobject route_object(JNIEnv *e, jobject o, jmethodID m, const jvalue *a)
{
    GenArray *ba;
    (void)o;
    if (!lookup_method(m)) return NULL;
    if (method_is(m, "invoke", "([B)[B")) {
        if (!a) return NULL;
        ba = check_array((jarray)a[0].l, 1, "invoke frame");
        if (!ba) return NULL;
        return bridge_invoke(e, ba->data, (size_t)ba->len);
    }
    return NULL;
}

static void route_void(JNIEnv *e, jobject o, jmethodID m, const jvalue *a)
{
    GenArray *ba;
    JStr *js;
    (void)o;
    if (!lookup_method(m)) return;
    if (method_is(m, "applyOps", "([BI)V")) {
        if (!a) return;
        ba = check_array((jarray)a[0].l, 1, "applyOps ops");
        if (!ba) return;
        bridge_apply_ops(e, ba->data, (size_t)a[1].i);
        return;
    }
    if (method_is(m, "log", "(ILjava/lang/String;)V")) {
        if (!a) return;
        js = check_str((jstring)a[1].l, "log msg");
        bridge_log(e, a[0].i, js ? js->data : "");
        return;
    }
    if (method_is(m, "onEvent", SIG_ON_EVENT)) {
        /* MobileMediaHost.Listener.onEvent(kind, json), from an engine thread */
        JStr *kind, *json;
        if (!a) return;
        kind = check_str((jstring)a[0].l, "onEvent kind");
        json = check_str((jstring)a[1].l, "onEvent json");
        if (g_on_event) g_on_event(kind ? kind->data : "", json ? json->data : "");
        return;
    }
}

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
    if (method_is(m, "onEvent", SIG_ON_EVENT)) {
        a[0].l = va_arg(ap, jobject);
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

/* Scalar calls: log-and-zero */
#define DEF_CALL_SCALAR(T, tname, zero)                                      \
    static T jni_Call##tname##MethodA(JNIEnv *e, jobject o, jmethodID m,     \
                                     const jvalue *a)                        \
    { (void)e; (void)o; (void)m; (void)a; return zero; }                    \
    static T jni_CallNonvirtual##tname##MethodA(JNIEnv *e, jobject o,        \
        jclass c, jmethodID m, const jvalue *a)                              \
    { (void)e; (void)o; (void)c; (void)m; (void)a; return zero; }           \
    static T jni_CallStatic##tname##MethodA(JNIEnv *e, jclass c,             \
        jmethodID m, const jvalue *a)                                        \
    { (void)e; (void)c; (void)m; (void)a; return zero; }

DEF_CALL_SCALAR(jboolean, Boolean, JNI_FALSE)
DEF_CALL_SCALAR(jbyte,    Byte,    0)
DEF_CALL_SCALAR(jchar,    Char,    0)
DEF_CALL_SCALAR(jshort,   Short,   0)
DEF_CALL_SCALAR(jint,     Int,     0)
DEF_CALL_SCALAR(jlong,    Long,    0)
DEF_CALL_SCALAR(jfloat,   Float,   0)
DEF_CALL_SCALAR(jdouble,  Double,  0)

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

static void jni_CallStaticVoidMethodA(JNIEnv *e, jclass c, jmethodID m,
                                      const jvalue *a)
{
    (void)c;
    route_void(e, NULL, m, a);
}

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

static jclass jni_DefineClass(JNIEnv *e, const char *n, jobject l,
                              const jbyte *b, jsize s)
{
    (void)e; (void)l; (void)b; (void)s;
    return n ? intern_class(n) : (jclass)&kGenericClass;
}

static jmethodID jni_FromReflectedMethod(JNIEnv *e, jobject m)
{
    (void)e;
    return (jmethodID)m;
}

static jfieldID jni_FromReflectedField(JNIEnv *e, jobject f)
{
    (void)e;
    return (jfieldID)f;
}

static jobject jni_ToReflectedMethod(JNIEnv *e, jclass c, jmethodID id, jboolean s)
{
    (void)e; (void)c; (void)s;
    return (jobject)id;
}

static jobject jni_ToReflectedField(JNIEnv *e, jclass c, jfieldID id, jboolean s)
{
    (void)e; (void)c; (void)s;
    return (jobject)id;
}

static jclass jni_GetSuperclass(JNIEnv *e, jclass c)
{
    (void)e; (void)c;
    return NULL;
}

static jboolean jni_IsAssignableFrom(JNIEnv *e, jclass c1, jclass c2)
{
    (void)e; (void)c1; (void)c2;
    return JNI_TRUE;
}

/* ---- JavaVM ---- */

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

/* ---- table init ---- */

void jni_shim_init(void)
{
    size_t i, n;

#ifdef _WIN32
    if (!g_jni_cs_init) {
        InitializeCriticalSectionEx(&g_jni_cs, 0, 0);
        g_jni_cs_init = 1;
    }
#endif

    n = sizeof(g_funcs) / sizeof(void *);
    for (i = 0; i < n && i < (int)(sizeof(s_jni_unimpl) / sizeof(s_jni_unimpl[0])); i++)
        ((void **)&g_funcs)[i] = s_jni_unimpl[i];

    g_funcs.GetVersion = jni_GetVersion;
    g_funcs.DefineClass = jni_DefineClass;
    g_funcs.FindClass = jni_FindClass;
    g_funcs.FromReflectedMethod = jni_FromReflectedMethod;
    g_funcs.FromReflectedField = jni_FromReflectedField;
    g_funcs.ToReflectedMethod = jni_ToReflectedMethod;
    g_funcs.GetSuperclass = jni_GetSuperclass;
    g_funcs.IsAssignableFrom = jni_IsAssignableFrom;
    g_funcs.ToReflectedField = jni_ToReflectedField;
    g_funcs.Throw = jni_Throw;
    g_funcs.ThrowNew = jni_ThrowNew;
    g_funcs.ExceptionOccurred = jni_ExceptionOccurred;
    g_funcs.ExceptionDescribe = jni_ExceptionDescribe;
    g_funcs.ExceptionClear = jni_ExceptionClear;
    g_funcs.FatalError = jni_FatalError;
    g_funcs.PushLocalFrame = jni_PushLocalFrame;
    g_funcs.PopLocalFrame = jni_PopLocalFrame;
    g_funcs.NewGlobalRef = jni_NewGlobalRef;
    g_funcs.DeleteGlobalRef = jni_DeleteGlobalRef;
    g_funcs.DeleteLocalRef = jni_DeleteLocalRef;
    g_funcs.IsSameObject = jni_IsSameObject;
    g_funcs.NewLocalRef = jni_NewLocalRef;
    g_funcs.EnsureLocalCapacity = jni_EnsureLocalCapacity;
    g_funcs.AllocObject = jni_AllocObject;
    g_funcs.NewObject = jni_NewObject;
    g_funcs.NewObjectV = jni_NewObjectV;
    g_funcs.NewObjectA = jni_NewObjectA;
    g_funcs.GetObjectClass = jni_GetObjectClass;
    g_funcs.IsInstanceOf = jni_IsInstanceOf;
    g_funcs.GetMethodID = jni_GetMethodID;
    g_funcs.CallObjectMethod = jni_CallObjectMethod;
    g_funcs.CallObjectMethodV = jni_CallObjectMethodV;
    g_funcs.CallObjectMethodA = jni_CallObjectMethodA;
    g_funcs.CallBooleanMethodA = jni_CallBooleanMethodA;
    g_funcs.CallByteMethodA = jni_CallByteMethodA;
    g_funcs.CallCharMethodA = jni_CallCharMethodA;
    g_funcs.CallShortMethodA = jni_CallShortMethodA;
    g_funcs.CallIntMethodA = jni_CallIntMethodA;
    g_funcs.CallLongMethodA = jni_CallLongMethodA;
    g_funcs.CallFloatMethodA = jni_CallFloatMethodA;
    g_funcs.CallDoubleMethodA = jni_CallDoubleMethodA;
    g_funcs.CallVoidMethod = jni_CallVoidMethod;
    g_funcs.CallVoidMethodV = jni_CallVoidMethodV;
    g_funcs.CallVoidMethodA = jni_CallVoidMethodA;
    g_funcs.CallNonvirtualObjectMethodA = jni_CallNonvirtualObjectMethodA;
    g_funcs.CallNonvirtualBooleanMethodA = jni_CallNonvirtualBooleanMethodA;
    g_funcs.CallNonvirtualByteMethodA = jni_CallNonvirtualByteMethodA;
    g_funcs.CallNonvirtualCharMethodA = jni_CallNonvirtualCharMethodA;
    g_funcs.CallNonvirtualShortMethodA = jni_CallNonvirtualShortMethodA;
    g_funcs.CallNonvirtualIntMethodA = jni_CallNonvirtualIntMethodA;
    g_funcs.CallNonvirtualLongMethodA = jni_CallNonvirtualLongMethodA;
    g_funcs.CallNonvirtualFloatMethodA = jni_CallNonvirtualFloatMethodA;
    g_funcs.CallNonvirtualDoubleMethodA = jni_CallNonvirtualDoubleMethodA;
    g_funcs.CallNonvirtualVoidMethodA = jni_CallNonvirtualVoidMethodA;
    g_funcs.GetFieldID = jni_GetFieldID;
    g_funcs.GetObjectField = jni_GetObjectField;
    g_funcs.GetBooleanField = jni_GetBooleanField;
    g_funcs.GetByteField = jni_GetByteField;
    g_funcs.GetCharField = jni_GetCharField;
    g_funcs.GetShortField = jni_GetShortField;
    g_funcs.GetIntField = jni_GetIntField;
    g_funcs.GetLongField = jni_GetLongField;
    g_funcs.GetFloatField = jni_GetFloatField;
    g_funcs.GetDoubleField = jni_GetDoubleField;
    g_funcs.SetObjectField = jni_SetObjectField;
    g_funcs.SetBooleanField = jni_SetBooleanField;
    g_funcs.SetByteField = jni_SetByteField;
    g_funcs.SetCharField = jni_SetCharField;
    g_funcs.SetShortField = jni_SetShortField;
    g_funcs.SetIntField = jni_SetIntField;
    g_funcs.SetLongField = jni_SetLongField;
    g_funcs.SetFloatField = jni_SetFloatField;
    g_funcs.SetDoubleField = jni_SetDoubleField;
    g_funcs.GetStaticMethodID = jni_GetStaticMethodID;
    g_funcs.CallStaticObjectMethodA = jni_CallStaticObjectMethodA;
    g_funcs.CallStaticBooleanMethodA = jni_CallStaticBooleanMethodA;
    g_funcs.CallStaticByteMethodA = jni_CallStaticByteMethodA;
    g_funcs.CallStaticCharMethodA = jni_CallStaticCharMethodA;
    g_funcs.CallStaticShortMethodA = jni_CallStaticShortMethodA;
    g_funcs.CallStaticIntMethodA = jni_CallStaticIntMethodA;
    g_funcs.CallStaticLongMethodA = jni_CallStaticLongMethodA;
    g_funcs.CallStaticFloatMethodA = jni_CallStaticFloatMethodA;
    g_funcs.CallStaticDoubleMethodA = jni_CallStaticDoubleMethodA;
    g_funcs.CallStaticVoidMethodA = jni_CallStaticVoidMethodA;
    g_funcs.GetStaticFieldID = jni_GetStaticFieldID;
    g_funcs.GetStaticObjectField = jni_GetStaticObjectField;
    g_funcs.GetStaticBooleanField = jni_GetStaticBooleanField;
    g_funcs.GetStaticByteField = jni_GetStaticByteField;
    g_funcs.GetStaticCharField = jni_GetStaticCharField;
    g_funcs.GetStaticShortField = jni_GetStaticShortField;
    g_funcs.GetStaticIntField = jni_GetStaticIntField;
    g_funcs.GetStaticLongField = jni_GetStaticLongField;
    g_funcs.GetStaticFloatField = jni_GetStaticFloatField;
    g_funcs.GetStaticDoubleField = jni_GetStaticDoubleField;
    g_funcs.SetStaticObjectField = jni_SetStaticObjectField;
    g_funcs.SetStaticBooleanField = jni_SetStaticBooleanField;
    g_funcs.SetStaticByteField = jni_SetStaticByteField;
    g_funcs.SetStaticCharField = jni_SetStaticCharField;
    g_funcs.SetStaticShortField = jni_SetStaticShortField;
    g_funcs.SetStaticIntField = jni_SetStaticIntField;
    g_funcs.SetStaticLongField = jni_SetStaticLongField;
    g_funcs.SetStaticFloatField = jni_SetStaticFloatField;
    g_funcs.SetStaticDoubleField = jni_SetStaticDoubleField;
    g_funcs.NewString = jni_NewString;
    g_funcs.GetStringLength = jni_GetStringLength;
    g_funcs.GetStringChars = jni_GetStringChars;
    g_funcs.ReleaseStringChars = jni_ReleaseStringChars;
    g_funcs.NewStringUTF = jni_NewStringUTF;
    g_funcs.GetStringUTFLength = jni_GetStringUTFLength;
    g_funcs.GetStringUTFChars = jni_GetStringUTFChars;
    g_funcs.ReleaseStringUTFChars = jni_ReleaseStringUTFChars;
    g_funcs.GetArrayLength = jni_GetArrayLength;
    g_funcs.NewObjectArray = jni_NewObjectArray;
    g_funcs.GetObjectArrayElement = jni_GetObjectArrayElement;
    g_funcs.SetObjectArrayElement = jni_SetObjectArrayElement;
    g_funcs.NewBooleanArray = jni_NewBooleanArray;
    g_funcs.NewByteArray = jni_NewByteArray;
    g_funcs.NewCharArray = jni_NewCharArray;
    g_funcs.NewShortArray = jni_NewShortArray;
    g_funcs.NewIntArray = jni_NewIntArray;
    g_funcs.NewLongArray = jni_NewLongArray;
    g_funcs.NewFloatArray = jni_NewFloatArray;
    g_funcs.NewDoubleArray = jni_NewDoubleArray;
    g_funcs.GetBooleanArrayElements = jni_GetBooleanArrayElements;
    g_funcs.GetByteArrayElements = jni_GetByteArrayElements;
    g_funcs.GetCharArrayElements = jni_GetCharArrayElements;
    g_funcs.GetShortArrayElements = jni_GetShortArrayElements;
    g_funcs.GetIntArrayElements = jni_GetIntArrayElements;
    g_funcs.GetLongArrayElements = jni_GetLongArrayElements;
    g_funcs.GetFloatArrayElements = jni_GetFloatArrayElements;
    g_funcs.GetDoubleArrayElements = jni_GetDoubleArrayElements;
    g_funcs.ReleaseBooleanArrayElements = jni_ReleaseBooleanArrayElements;
    g_funcs.ReleaseByteArrayElements = jni_ReleaseByteArrayElements;
    g_funcs.ReleaseCharArrayElements = jni_ReleaseCharArrayElements;
    g_funcs.ReleaseShortArrayElements = jni_ReleaseShortArrayElements;
    g_funcs.ReleaseIntArrayElements = jni_ReleaseIntArrayElements;
    g_funcs.ReleaseLongArrayElements = jni_ReleaseLongArrayElements;
    g_funcs.ReleaseFloatArrayElements = jni_ReleaseFloatArrayElements;
    g_funcs.ReleaseDoubleArrayElements = jni_ReleaseDoubleArrayElements;
    g_funcs.GetBooleanArrayRegion = jni_GetBooleanArrayRegion;
    g_funcs.GetByteArrayRegion = jni_GetByteArrayRegion;
    g_funcs.GetCharArrayRegion = jni_GetCharArrayRegion;
    g_funcs.GetShortArrayRegion = jni_GetShortArrayRegion;
    g_funcs.GetIntArrayRegion = jni_GetIntArrayRegion;
    g_funcs.GetLongArrayRegion = jni_GetLongArrayRegion;
    g_funcs.GetFloatArrayRegion = jni_GetFloatArrayRegion;
    g_funcs.GetDoubleArrayRegion = jni_GetDoubleArrayRegion;
    g_funcs.SetBooleanArrayRegion = jni_SetBooleanArrayRegion;
    g_funcs.SetByteArrayRegion = jni_SetByteArrayRegion;
    g_funcs.SetCharArrayRegion = jni_SetCharArrayRegion;
    g_funcs.SetShortArrayRegion = jni_SetShortArrayRegion;
    g_funcs.SetIntArrayRegion = jni_SetIntArrayRegion;
    g_funcs.SetLongArrayRegion = jni_SetLongArrayRegion;
    g_funcs.SetFloatArrayRegion = jni_SetFloatArrayRegion;
    g_funcs.SetDoubleArrayRegion = jni_SetDoubleArrayRegion;
    g_funcs.RegisterNatives = jni_RegisterNatives;
    g_funcs.UnregisterNatives = jni_UnregisterNatives;
    g_funcs.MonitorEnter = jni_MonitorEnter;
    g_funcs.MonitorExit = jni_MonitorExit;
    g_funcs.GetJavaVM = jni_GetJavaVM;
    g_funcs.GetStringRegion = jni_GetStringRegion;
    g_funcs.GetStringUTFRegion = jni_GetStringUTFRegion;
    g_funcs.GetPrimitiveArrayCritical = jni_GetPrimitiveArrayCritical;
    g_funcs.ReleasePrimitiveArrayCritical = jni_ReleasePrimitiveArrayCritical;
    g_funcs.GetStringCritical = jni_GetStringCritical;
    g_funcs.ReleaseStringCritical = jni_ReleaseStringCritical;
    g_funcs.NewWeakGlobalRef = jni_NewWeakGlobalRef;
    g_funcs.DeleteWeakGlobalRef = jni_DeleteWeakGlobalRef;
    g_funcs.ExceptionCheck = jni_ExceptionCheck;
    g_funcs.NewDirectByteBuffer = jni_NewDirectByteBuffer;
    g_funcs.GetDirectBufferAddress = jni_GetDirectBufferAddress;
    g_funcs.GetDirectBufferCapacity = jni_GetDirectBufferCapacity;
    g_funcs.GetObjectRefType = jni_GetObjectRefType;

    /* JNI 1.6 table = 4 reserved + 229 functions = 233 slots */

    g_vm_funcs.DestroyJavaVM = vm_DestroyJavaVM;
    g_vm_funcs.AttachCurrentThread = vm_AttachCurrentThread;
    g_vm_funcs.DetachCurrentThread = vm_DetachCurrentThread;
    g_vm_funcs.GetEnv = vm_GetEnv;
    g_vm_funcs.AttachCurrentThreadAsDaemon = vm_AttachCurrentThreadAsDaemon;
}
