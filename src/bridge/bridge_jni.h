/*
 * bridge_jni.h — Fake JNI environment for the Discord .so
 *
 * The Rust core expects a JNI environment (JNIEnv*, JavaVM*) to call
 * into the host. We provide minimal fakes that intercept the calls
 * the Phoenix bridge actually makes and route them to our native dispatch.
 */

#ifndef PHOENIX_BRIDGE_JNI_H
#define PHOENIX_BRIDGE_JNI_H

#include <stdint.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

/* ------------------------------------------------------------------ */
/* JNI type definitions (minimal subset)                              */
/* ------------------------------------------------------------------ */

typedef int32_t  jint;
typedef int64_t  jlong;
typedef uint8_t  jboolean;
typedef uint8_t  jbyte;
typedef uint16_t jchar;
typedef int16_t  jshort;
typedef float    jfloat;
typedef double   jdouble;
typedef jint     jsize;

typedef void    *jobject;
typedef jobject  jclass;
typedef jobject  jstring;
typedef jobject  jarray;
typedef jobject  jbyteArray;
typedef jobject  jintArray;
typedef jobject  jlongArray;
typedef jobject  jobjectArray;
typedef jobject  jthrowable;
typedef jobject  jweak;

typedef struct _jmethodID *jmethodID;
typedef struct _jfieldID  *jfieldID;

#define JNI_FALSE   0
#define JNI_TRUE    1
#define JNI_OK      0
#define JNI_ERR     (-1)
#define JNI_VERSION_1_6 0x00010006

/* va_list forward */
#include <stdarg.h>

/* ------------------------------------------------------------------ */
/* JNI value union                                                    */
/* ------------------------------------------------------------------ */

typedef union jvalue {
    jboolean z;
    jbyte    b;
    jchar    c;
    jshort   s;
    jint     i;
    jlong    j;
    jfloat   f;
    jdouble  d;
    jobject  l;
} jvalue;

/* ------------------------------------------------------------------ */
/* JNINativeMethod for RegisterNatives                                */
/* ------------------------------------------------------------------ */

typedef struct {
    const char *name;
    const char *signature;
    void       *fnPtr;
} JNINativeMethod;

/* ------------------------------------------------------------------ */
/* Forward declarations                                               */
/* ------------------------------------------------------------------ */

struct JNINativeInterface_;
struct JNIInvokeInterface_;

typedef const struct JNINativeInterface_  *JNIEnv;
typedef const struct JNIInvokeInterface_  *JavaVM;

/* ------------------------------------------------------------------ */
/* JNI function table (only the slots Phoenix actually calls)         */
/* We define the full table with 232 slots so the offsets match.      */
/* Unused slots are NULL — the .so shouldn't call them.               */
/* ------------------------------------------------------------------ */

struct JNINativeInterface_ {
    void *reserved0;
    void *reserved1;
    void *reserved2;
    void *reserved3;

    /* 4 */ jint        (*GetVersion)(JNIEnv *env);
    /* 5 */ jclass      (*DefineClass)(JNIEnv*, const char*, jobject, const jbyte*, jsize);
    /* 6 */ jclass      (*FindClass)(JNIEnv *env, const char *name);

    /* 7 */ jmethodID   (*FromReflectedMethod)(JNIEnv*, jobject);
    /* 8 */ jfieldID    (*FromReflectedField)(JNIEnv*, jobject);
    /* 9 */ jobject     (*ToReflectedMethod)(JNIEnv*, jclass, jmethodID, jboolean);

    /* 10 */ jclass     (*GetSuperclass)(JNIEnv*, jclass);
    /* 11 */ jboolean   (*IsAssignableFrom)(JNIEnv*, jclass, jclass);

    /* 12 */ jobject    (*ToReflectedField)(JNIEnv*, jclass, jfieldID, jboolean);

    /* 13 */ jint       (*Throw)(JNIEnv*, jthrowable);
    /* 14 */ jint       (*ThrowNew)(JNIEnv*, jclass, const char*);
    /* 15 */ jthrowable (*ExceptionOccurred)(JNIEnv*);
    /* 16 */ void       (*ExceptionDescribe)(JNIEnv*);
    /* 17 */ void       (*ExceptionClear)(JNIEnv*);
    /* 18 */ void       (*FatalError)(JNIEnv*, const char*);

    /* 19 */ jint       (*PushLocalFrame)(JNIEnv*, jint);
    /* 20 */ jobject    (*PopLocalFrame)(JNIEnv*, jobject);

    /* 21 */ jobject    (*NewGlobalRef)(JNIEnv*, jobject);
    /* 22 */ void       (*DeleteGlobalRef)(JNIEnv*, jobject);
    /* 23 */ void       (*DeleteLocalRef)(JNIEnv*, jobject);
    /* 24 */ jboolean   (*IsSameObject)(JNIEnv*, jobject, jobject);
    /* 25 */ jobject    (*NewLocalRef)(JNIEnv*, jobject);
    /* 26 */ jint       (*EnsureLocalCapacity)(JNIEnv*, jint);

    /* 27 */ jobject    (*AllocObject)(JNIEnv*, jclass);
    /* 28 */ jobject    (*NewObject)(JNIEnv*, jclass, jmethodID, ...);
    /* 29 */ jobject    (*NewObjectV)(JNIEnv*, jclass, jmethodID, va_list);
    /* 30 */ jobject    (*NewObjectA)(JNIEnv*, jclass, jmethodID, const jvalue*);

    /* 31 */ jclass     (*GetObjectClass)(JNIEnv*, jobject);
    /* 32 */ jboolean   (*IsInstanceOf)(JNIEnv*, jobject, jclass);

    /* 33 */ jmethodID  (*GetMethodID)(JNIEnv*, jclass, const char*, const char*);

    /* 34-42: Call<Type>Method, Call<Type>MethodV, Call<Type>MethodA for Object */
    /* 34 */ jobject    (*CallObjectMethod)(JNIEnv*, jobject, jmethodID, ...);
    /* 35 */ jobject    (*CallObjectMethodV)(JNIEnv*, jobject, jmethodID, va_list);
    /* 36 */ jobject    (*CallObjectMethodA)(JNIEnv*, jobject, jmethodID, const jvalue*);
    /* 37 */ jboolean   (*CallBooleanMethod)(JNIEnv*, jobject, jmethodID, ...);
    /* 38 */ jboolean   (*CallBooleanMethodV)(JNIEnv*, jobject, jmethodID, va_list);
    /* 39 */ jboolean   (*CallBooleanMethodA)(JNIEnv*, jobject, jmethodID, const jvalue*);
    /* 40 */ jbyte      (*CallByteMethod)(JNIEnv*, jobject, jmethodID, ...);
    /* 41 */ jbyte      (*CallByteMethodV)(JNIEnv*, jobject, jmethodID, va_list);
    /* 42 */ jbyte      (*CallByteMethodA)(JNIEnv*, jobject, jmethodID, const jvalue*);
    /* 43 */ jchar      (*CallCharMethod)(JNIEnv*, jobject, jmethodID, ...);
    /* 44 */ jchar      (*CallCharMethodV)(JNIEnv*, jobject, jmethodID, va_list);
    /* 45 */ jchar      (*CallCharMethodA)(JNIEnv*, jobject, jmethodID, const jvalue*);
    /* 46 */ jshort     (*CallShortMethod)(JNIEnv*, jobject, jmethodID, ...);
    /* 47 */ jshort     (*CallShortMethodV)(JNIEnv*, jobject, jmethodID, va_list);
    /* 48 */ jshort     (*CallShortMethodA)(JNIEnv*, jobject, jmethodID, const jvalue*);
    /* 49 */ jint       (*CallIntMethod)(JNIEnv*, jobject, jmethodID, ...);
    /* 50 */ jint       (*CallIntMethodV)(JNIEnv*, jobject, jmethodID, va_list);
    /* 51 */ jint       (*CallIntMethodA)(JNIEnv*, jobject, jmethodID, const jvalue*);
    /* 52 */ jlong      (*CallLongMethod)(JNIEnv*, jobject, jmethodID, ...);
    /* 53 */ jlong      (*CallLongMethodV)(JNIEnv*, jobject, jmethodID, va_list);
    /* 54 */ jlong      (*CallLongMethodA)(JNIEnv*, jobject, jmethodID, const jvalue*);
    /* 55 */ jfloat     (*CallFloatMethod)(JNIEnv*, jobject, jmethodID, ...);
    /* 56 */ jfloat     (*CallFloatMethodV)(JNIEnv*, jobject, jmethodID, va_list);
    /* 57 */ jfloat     (*CallFloatMethodA)(JNIEnv*, jobject, jmethodID, const jvalue*);
    /* 58 */ jdouble    (*CallDoubleMethod)(JNIEnv*, jobject, jmethodID, ...);
    /* 59 */ jdouble    (*CallDoubleMethodV)(JNIEnv*, jobject, jmethodID, va_list);
    /* 60 */ jdouble    (*CallDoubleMethodA)(JNIEnv*, jobject, jmethodID, const jvalue*);
    /* 61 */ void       (*CallVoidMethod)(JNIEnv*, jobject, jmethodID, ...);
    /* 62 */ void       (*CallVoidMethodV)(JNIEnv*, jobject, jmethodID, va_list);
    /* 63 */ void       (*CallVoidMethodA)(JNIEnv*, jobject, jmethodID, const jvalue*);

    /* 64-96: CallNonvirtual<Type>Method variants */
    /* 64 */ jobject    (*CallNonvirtualObjectMethod)(JNIEnv*, jobject, jclass, jmethodID, ...);
    /* 65 */ jobject    (*CallNonvirtualObjectMethodV)(JNIEnv*, jobject, jclass, jmethodID, va_list);
    /* 66 */ jobject    (*CallNonvirtualObjectMethodA)(JNIEnv*, jobject, jclass, jmethodID, const jvalue*);
    /* 67 */ jboolean   (*CallNonvirtualBooleanMethod)(JNIEnv*, jobject, jclass, jmethodID, ...);
    /* 68 */ jboolean   (*CallNonvirtualBooleanMethodV)(JNIEnv*, jobject, jclass, jmethodID, va_list);
    /* 69 */ jboolean   (*CallNonvirtualBooleanMethodA)(JNIEnv*, jobject, jclass, jmethodID, const jvalue*);
    /* 70 */ jbyte      (*CallNonvirtualByteMethod)(JNIEnv*, jobject, jclass, jmethodID, ...);
    /* 71 */ jbyte      (*CallNonvirtualByteMethodV)(JNIEnv*, jobject, jclass, jmethodID, va_list);
    /* 72 */ jbyte      (*CallNonvirtualByteMethodA)(JNIEnv*, jobject, jclass, jmethodID, const jvalue*);
    /* 73 */ jchar      (*CallNonvirtualCharMethod)(JNIEnv*, jobject, jclass, jmethodID, ...);
    /* 74 */ jchar      (*CallNonvirtualCharMethodV)(JNIEnv*, jobject, jclass, jmethodID, va_list);
    /* 75 */ jchar      (*CallNonvirtualCharMethodA)(JNIEnv*, jobject, jclass, jmethodID, const jvalue*);
    /* 76 */ jshort     (*CallNonvirtualShortMethod)(JNIEnv*, jobject, jclass, jmethodID, ...);
    /* 77 */ jshort     (*CallNonvirtualShortMethodV)(JNIEnv*, jobject, jclass, jmethodID, va_list);
    /* 78 */ jshort     (*CallNonvirtualShortMethodA)(JNIEnv*, jobject, jclass, jmethodID, const jvalue*);
    /* 79 */ jint       (*CallNonvirtualIntMethod)(JNIEnv*, jobject, jclass, jmethodID, ...);
    /* 80 */ jint       (*CallNonvirtualIntMethodV)(JNIEnv*, jobject, jclass, jmethodID, va_list);
    /* 81 */ jint       (*CallNonvirtualIntMethodA)(JNIEnv*, jobject, jclass, jmethodID, const jvalue*);
    /* 82 */ jlong      (*CallNonvirtualLongMethod)(JNIEnv*, jobject, jclass, jmethodID, ...);
    /* 83 */ jlong      (*CallNonvirtualLongMethodV)(JNIEnv*, jobject, jclass, jmethodID, va_list);
    /* 84 */ jlong      (*CallNonvirtualLongMethodA)(JNIEnv*, jobject, jclass, jmethodID, const jvalue*);
    /* 85 */ jfloat     (*CallNonvirtualFloatMethod)(JNIEnv*, jobject, jclass, jmethodID, ...);
    /* 86 */ jfloat     (*CallNonvirtualFloatMethodV)(JNIEnv*, jobject, jclass, jmethodID, va_list);
    /* 87 */ jfloat     (*CallNonvirtualFloatMethodA)(JNIEnv*, jobject, jclass, jmethodID, const jvalue*);
    /* 88 */ jdouble    (*CallNonvirtualDoubleMethod)(JNIEnv*, jobject, jclass, jmethodID, ...);
    /* 89 */ jdouble    (*CallNonvirtualDoubleMethodV)(JNIEnv*, jobject, jclass, jmethodID, va_list);
    /* 90 */ jdouble    (*CallNonvirtualDoubleMethodA)(JNIEnv*, jobject, jclass, jmethodID, const jvalue*);
    /* 91 */ void       (*CallNonvirtualVoidMethod)(JNIEnv*, jobject, jclass, jmethodID, ...);
    /* 92 */ void       (*CallNonvirtualVoidMethodV)(JNIEnv*, jobject, jclass, jmethodID, va_list);
    /* 93 */ void       (*CallNonvirtualVoidMethodA)(JNIEnv*, jobject, jclass, jmethodID, const jvalue*);

    /* 94 */ jfieldID   (*GetFieldID)(JNIEnv*, jclass, const char*, const char*);

    /* 95-100: Get<Type>Field */
    /* 95 */  jobject   (*GetObjectField)(JNIEnv*, jobject, jfieldID);
    /* 96 */  jboolean  (*GetBooleanField)(JNIEnv*, jobject, jfieldID);
    /* 97 */  jbyte     (*GetByteField)(JNIEnv*, jobject, jfieldID);
    /* 98 */  jchar     (*GetCharField)(JNIEnv*, jobject, jfieldID);
    /* 99 */  jshort    (*GetShortField)(JNIEnv*, jobject, jfieldID);
    /* 100 */ jint      (*GetIntField)(JNIEnv*, jobject, jfieldID);
    /* 101 */ jlong     (*GetLongField)(JNIEnv*, jobject, jfieldID);
    /* 102 */ jfloat    (*GetFloatField)(JNIEnv*, jobject, jfieldID);
    /* 103 */ jdouble   (*GetDoubleField)(JNIEnv*, jobject, jfieldID);

    /* 104-112: Set<Type>Field */
    /* 104 */ void      (*SetObjectField)(JNIEnv*, jobject, jfieldID, jobject);
    /* 105 */ void      (*SetBooleanField)(JNIEnv*, jobject, jfieldID, jboolean);
    /* 106 */ void      (*SetByteField)(JNIEnv*, jobject, jfieldID, jbyte);
    /* 107 */ void      (*SetCharField)(JNIEnv*, jobject, jfieldID, jchar);
    /* 108 */ void      (*SetShortField)(JNIEnv*, jobject, jfieldID, jshort);
    /* 109 */ void      (*SetIntField)(JNIEnv*, jobject, jfieldID, jint);
    /* 110 */ void      (*SetLongField)(JNIEnv*, jobject, jfieldID, jlong);
    /* 111 */ void      (*SetFloatField)(JNIEnv*, jobject, jfieldID, jfloat);
    /* 112 */ void      (*SetDoubleField)(JNIEnv*, jobject, jfieldID, jdouble);

    /* 113 */ jmethodID (*GetStaticMethodID)(JNIEnv*, jclass, const char*, const char*);

    /* 114-143: CallStatic<Type>Method variants */
    /* 114 */ jobject   (*CallStaticObjectMethod)(JNIEnv*, jclass, jmethodID, ...);
    /* 115 */ jobject   (*CallStaticObjectMethodV)(JNIEnv*, jclass, jmethodID, va_list);
    /* 116 */ jobject   (*CallStaticObjectMethodA)(JNIEnv*, jclass, jmethodID, const jvalue*);
    /* 117 */ jboolean  (*CallStaticBooleanMethod)(JNIEnv*, jclass, jmethodID, ...);
    /* 118 */ jboolean  (*CallStaticBooleanMethodV)(JNIEnv*, jclass, jmethodID, va_list);
    /* 119 */ jboolean  (*CallStaticBooleanMethodA)(JNIEnv*, jclass, jmethodID, const jvalue*);
    /* 120 */ jbyte     (*CallStaticByteMethod)(JNIEnv*, jclass, jmethodID, ...);
    /* 121 */ jbyte     (*CallStaticByteMethodV)(JNIEnv*, jclass, jmethodID, va_list);
    /* 122 */ jbyte     (*CallStaticByteMethodA)(JNIEnv*, jclass, jmethodID, const jvalue*);
    /* 123 */ jchar     (*CallStaticCharMethod)(JNIEnv*, jclass, jmethodID, ...);
    /* 124 */ jchar     (*CallStaticCharMethodV)(JNIEnv*, jclass, jmethodID, va_list);
    /* 125 */ jchar     (*CallStaticCharMethodA)(JNIEnv*, jclass, jmethodID, const jvalue*);
    /* 126 */ jshort    (*CallStaticShortMethod)(JNIEnv*, jclass, jmethodID, ...);
    /* 127 */ jshort    (*CallStaticShortMethodV)(JNIEnv*, jclass, jmethodID, va_list);
    /* 128 */ jshort    (*CallStaticShortMethodA)(JNIEnv*, jclass, jmethodID, const jvalue*);
    /* 129 */ jint      (*CallStaticIntMethod)(JNIEnv*, jclass, jmethodID, ...);
    /* 130 */ jint      (*CallStaticIntMethodV)(JNIEnv*, jclass, jmethodID, va_list);
    /* 131 */ jint      (*CallStaticIntMethodA)(JNIEnv*, jclass, jmethodID, const jvalue*);
    /* 132 */ jlong     (*CallStaticLongMethod)(JNIEnv*, jclass, jmethodID, ...);
    /* 133 */ jlong     (*CallStaticLongMethodV)(JNIEnv*, jclass, jmethodID, va_list);
    /* 134 */ jlong     (*CallStaticLongMethodA)(JNIEnv*, jclass, jmethodID, const jvalue*);
    /* 135 */ jfloat    (*CallStaticFloatMethod)(JNIEnv*, jclass, jmethodID, ...);
    /* 136 */ jfloat    (*CallStaticFloatMethodV)(JNIEnv*, jclass, jmethodID, va_list);
    /* 137 */ jfloat    (*CallStaticFloatMethodA)(JNIEnv*, jclass, jmethodID, const jvalue*);
    /* 138 */ jdouble   (*CallStaticDoubleMethod)(JNIEnv*, jclass, jmethodID, ...);
    /* 139 */ jdouble   (*CallStaticDoubleMethodV)(JNIEnv*, jclass, jmethodID, va_list);
    /* 140 */ jdouble   (*CallStaticDoubleMethodA)(JNIEnv*, jclass, jmethodID, const jvalue*);
    /* 141 */ void      (*CallStaticVoidMethod)(JNIEnv*, jclass, jmethodID, ...);
    /* 142 */ void      (*CallStaticVoidMethodV)(JNIEnv*, jclass, jmethodID, va_list);
    /* 143 */ void      (*CallStaticVoidMethodA)(JNIEnv*, jclass, jmethodID, const jvalue*);

    /* 144 */ jfieldID  (*GetStaticFieldID)(JNIEnv*, jclass, const char*, const char*);

    /* 145-153: GetStatic<Type>Field */
    /* 145 */ jobject   (*GetStaticObjectField)(JNIEnv*, jclass, jfieldID);
    /* 146 */ jboolean  (*GetStaticBooleanField)(JNIEnv*, jclass, jfieldID);
    /* 147 */ jbyte     (*GetStaticByteField)(JNIEnv*, jclass, jfieldID);
    /* 148 */ jchar     (*GetStaticCharField)(JNIEnv*, jclass, jfieldID);
    /* 149 */ jshort    (*GetStaticShortField)(JNIEnv*, jclass, jfieldID);
    /* 150 */ jint      (*GetStaticIntField)(JNIEnv*, jclass, jfieldID);
    /* 151 */ jlong     (*GetStaticLongField)(JNIEnv*, jclass, jfieldID);
    /* 152 */ jfloat    (*GetStaticFloatField)(JNIEnv*, jclass, jfieldID);
    /* 153 */ jdouble   (*GetStaticDoubleField)(JNIEnv*, jclass, jfieldID);

    /* 154-162: SetStatic<Type>Field */
    /* 154 */ void      (*SetStaticObjectField)(JNIEnv*, jclass, jfieldID, jobject);
    /* 155 */ void      (*SetStaticBooleanField)(JNIEnv*, jclass, jfieldID, jboolean);
    /* 156 */ void      (*SetStaticByteField)(JNIEnv*, jclass, jfieldID, jbyte);
    /* 157 */ void      (*SetStaticCharField)(JNIEnv*, jclass, jfieldID, jchar);
    /* 158 */ void      (*SetStaticShortField)(JNIEnv*, jclass, jfieldID, jshort);
    /* 159 */ void      (*SetStaticIntField)(JNIEnv*, jclass, jfieldID, jint);
    /* 160 */ void      (*SetStaticLongField)(JNIEnv*, jclass, jfieldID, jlong);
    /* 161 */ void      (*SetStaticFloatField)(JNIEnv*, jclass, jfieldID, jfloat);
    /* 162 */ void      (*SetStaticDoubleField)(JNIEnv*, jclass, jfieldID, jdouble);

    /* 163 */ jstring   (*NewString)(JNIEnv*, const jchar*, jsize);
    /* 164 */ jsize     (*GetStringLength)(JNIEnv*, jstring);
    /* 165 */ const jchar* (*GetStringChars)(JNIEnv*, jstring, jboolean*);
    /* 166 */ void      (*ReleaseStringChars)(JNIEnv*, jstring, const jchar*);

    /* 167 */ jstring   (*NewStringUTF)(JNIEnv*, const char*);
    /* 168 */ jsize     (*GetStringUTFLength)(JNIEnv*, jstring);
    /* 169 */ const char* (*GetStringUTFChars)(JNIEnv*, jstring, jboolean*);
    /* 170 */ void      (*ReleaseStringUTFChars)(JNIEnv*, jstring, const char*);

    /* 171 */ jsize     (*GetArrayLength)(JNIEnv*, jarray);

    /* 172 */ jobjectArray (*NewObjectArray)(JNIEnv*, jsize, jclass, jobject);
    /* 173 */ jobject   (*GetObjectArrayElement)(JNIEnv*, jobjectArray, jsize);
    /* 174 */ void      (*SetObjectArrayElement)(JNIEnv*, jobjectArray, jsize, jobject);

    /* 175-181: New<PrimitiveType>Array */
    /* 175 */ jarray    (*NewBooleanArray)(JNIEnv*, jsize);
    /* 176 */ jbyteArray(*NewByteArray)(JNIEnv*, jsize);
    /* 177 */ jarray    (*NewCharArray)(JNIEnv*, jsize);
    /* 178 */ jarray    (*NewShortArray)(JNIEnv*, jsize);
    /* 179 */ jarray    (*NewIntArray)(JNIEnv*, jsize);
    /* 180 */ jarray    (*NewLongArray)(JNIEnv*, jsize);
    /* 181 */ jarray    (*NewFloatArray)(JNIEnv*, jsize);
    /* 182 */ jarray    (*NewDoubleArray)(JNIEnv*, jsize);

    /* 183-190: Get<PrimitiveType>ArrayElements */
    /* 183 */ jboolean* (*GetBooleanArrayElements)(JNIEnv*, jarray, jboolean*);
    /* 184 */ jbyte*    (*GetByteArrayElements)(JNIEnv*, jbyteArray, jboolean*);
    /* 185 */ jchar*    (*GetCharArrayElements)(JNIEnv*, jarray, jboolean*);
    /* 186 */ jshort*   (*GetShortArrayElements)(JNIEnv*, jarray, jboolean*);
    /* 187 */ jint*     (*GetIntArrayElements)(JNIEnv*, jarray, jboolean*);
    /* 188 */ jlong*    (*GetLongArrayElements)(JNIEnv*, jarray, jboolean*);
    /* 189 */ jfloat*   (*GetFloatArrayElements)(JNIEnv*, jarray, jboolean*);
    /* 190 */ jdouble*  (*GetDoubleArrayElements)(JNIEnv*, jarray, jboolean*);

    /* 191-198: Release<PrimitiveType>ArrayElements */
    /* 191 */ void      (*ReleaseBooleanArrayElements)(JNIEnv*, jarray, jboolean*, jint);
    /* 192 */ void      (*ReleaseByteArrayElements)(JNIEnv*, jbyteArray, jbyte*, jint);
    /* 193 */ void      (*ReleaseCharArrayElements)(JNIEnv*, jarray, jchar*, jint);
    /* 194 */ void      (*ReleaseShortArrayElements)(JNIEnv*, jarray, jshort*, jint);
    /* 195 */ void      (*ReleaseIntArrayElements)(JNIEnv*, jarray, jint*, jint);
    /* 196 */ void      (*ReleaseLongArrayElements)(JNIEnv*, jarray, jlong*, jint);
    /* 197 */ void      (*ReleaseFloatArrayElements)(JNIEnv*, jarray, jfloat*, jint);
    /* 198 */ void      (*ReleaseDoubleArrayElements)(JNIEnv*, jarray, jdouble*, jint);

    /* 199-206: Get<PrimitiveType>ArrayRegion */
    /* 199 */ void      (*GetBooleanArrayRegion)(JNIEnv*, jarray, jsize, jsize, jboolean*);
    /* 200 */ void      (*GetByteArrayRegion)(JNIEnv*, jbyteArray, jsize, jsize, jbyte*);
    /* 201 */ void      (*GetCharArrayRegion)(JNIEnv*, jarray, jsize, jsize, jchar*);
    /* 202 */ void      (*GetShortArrayRegion)(JNIEnv*, jarray, jsize, jsize, jshort*);
    /* 203 */ void      (*GetIntArrayRegion)(JNIEnv*, jarray, jsize, jsize, jint*);
    /* 204 */ void      (*GetLongArrayRegion)(JNIEnv*, jarray, jsize, jsize, jlong*);
    /* 205 */ void      (*GetFloatArrayRegion)(JNIEnv*, jarray, jsize, jsize, jfloat*);
    /* 206 */ void      (*GetDoubleArrayRegion)(JNIEnv*, jarray, jsize, jsize, jdouble*);

    /* 207-214: Set<PrimitiveType>ArrayRegion */
    /* 207 */ void      (*SetBooleanArrayRegion)(JNIEnv*, jarray, jsize, jsize, const jboolean*);
    /* 208 */ void      (*SetByteArrayRegion)(JNIEnv*, jbyteArray, jsize, jsize, const jbyte*);
    /* 209 */ void      (*SetCharArrayRegion)(JNIEnv*, jarray, jsize, jsize, const jchar*);
    /* 210 */ void      (*SetShortArrayRegion)(JNIEnv*, jarray, jsize, jsize, const jshort*);
    /* 211 */ void      (*SetIntArrayRegion)(JNIEnv*, jarray, jsize, jsize, const jint*);
    /* 212 */ void      (*SetLongArrayRegion)(JNIEnv*, jarray, jsize, jsize, const jlong*);
    /* 213 */ void      (*SetFloatArrayRegion)(JNIEnv*, jarray, jsize, jsize, const jfloat*);
    /* 214 */ void      (*SetDoubleArrayRegion)(JNIEnv*, jarray, jsize, jsize, const jdouble*);

    /* 215 */ jint      (*RegisterNatives)(JNIEnv*, jclass, const JNINativeMethod*, jint);
    /* 216 */ jint      (*UnregisterNatives)(JNIEnv*, jclass);

    /* 217 */ jint      (*MonitorEnter)(JNIEnv*, jobject);
    /* 218 */ jint      (*MonitorExit)(JNIEnv*, jobject);

    /* 219 */ jint      (*GetJavaVM)(JNIEnv*, JavaVM**);

    /* 220 */ void      (*GetStringRegion)(JNIEnv*, jstring, jsize, jsize, jchar*);
    /* 221 */ void      (*GetStringUTFRegion)(JNIEnv*, jstring, jsize, jsize, char*);

    /* 222 */ void*     (*GetPrimitiveArrayCritical)(JNIEnv*, jarray, jboolean*);
    /* 223 */ void      (*ReleasePrimitiveArrayCritical)(JNIEnv*, jarray, void*, jint);

    /* 224 */ const jchar* (*GetStringCritical)(JNIEnv*, jstring, jboolean*);
    /* 225 */ void      (*ReleaseStringCritical)(JNIEnv*, jstring, const jchar*);

    /* 226 */ jweak     (*NewWeakGlobalRef)(JNIEnv*, jobject);
    /* 227 */ void      (*DeleteWeakGlobalRef)(JNIEnv*, jweak);

    /* 228 */ jboolean  (*ExceptionCheck)(JNIEnv*);

    /* 229 */ jobject   (*NewDirectByteBuffer)(JNIEnv*, void*, jlong);
    /* 230 */ void*     (*GetDirectBufferAddress)(JNIEnv*, jobject);
    /* 231 */ jlong     (*GetDirectBufferCapacity)(JNIEnv*, jobject);

    /* 232 */ jint      (*GetObjectRefType)(JNIEnv*, jobject);
};

/* ------------------------------------------------------------------ */
/* JavaVM invoke interface (minimal — only GetEnv, AttachCurrentThread)*/
/* ------------------------------------------------------------------ */

struct JNIInvokeInterface_ {
    void *reserved0;
    void *reserved1;
    void *reserved2;

    /* 3 */ jint (*DestroyJavaVM)(JavaVM*);
    /* 4 */ jint (*AttachCurrentThread)(JavaVM*, void **penv, void *args);
    /* 5 */ jint (*DetachCurrentThread)(JavaVM*);
    /* 6 */ jint (*GetEnv)(JavaVM*, void **penv, jint version);
    /* 7 */ jint (*AttachCurrentThreadAsDaemon)(JavaVM*, void **penv, void *args);
};

/* ------------------------------------------------------------------ */
/* Public API                                                         */
/* ------------------------------------------------------------------ */

/*
 * Get the fake JNIEnv and JavaVM pointers. These are what
 * JNI_OnLoad receives, and what we pass to the .so's functions.
 */
JNIEnv *phoenix_jni_get_env(void);
JavaVM *phoenix_jni_get_vm(void);

/*
 * Initialize the fake JNI environment. Call once before loading the .so.
 */
void phoenix_jni_init(void);

/*
 * Call after loading the .so: looks up and calls JNI_OnLoad.
 */
jint phoenix_jni_on_load(void);

/*
 * Store a native function pointer registered by the .so via RegisterNatives.
 * This is how the Rust core registers its event dispatch callback.
 */
typedef struct {
    char name[128];
    char signature[256];
    void *fnPtr;
} registered_native_t;

#define MAX_REGISTERED_NATIVES 64

registered_native_t *phoenix_jni_get_registered_natives(int *count);

#ifdef __cplusplus
}
#endif

#endif /* PHOENIX_BRIDGE_JNI_H */
