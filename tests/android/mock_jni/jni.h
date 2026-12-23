#pragma once

// Minimal zero-STL host-only JNI ABI stub for compiling and testing
// shells/android/game/android_font.cpp on Windows/Linux without Android NDK or JDK.

#include <stdarg.h>
#include <stddef.h>
#include <stdint.h>

#if defined(_WIN32)
#define JNICALL __stdcall
#else
#define JNICALL
#endif

typedef uint8_t jboolean;
typedef int8_t jbyte;
typedef uint16_t jchar;
typedef int16_t jshort;
typedef int32_t jint;
typedef int64_t jlong;
typedef float jfloat;
typedef double jdouble;
typedef jint jsize;

static const jboolean JNI_FALSE = 0u;
static const jboolean JNI_TRUE = 1u;
static const jint JNI_OK = 0;
static const jint JNI_ERR = -1;
static const jint JNI_ENOMEM = -4;

struct _jobject {};
struct _jclass : _jobject {};
struct _jarray : _jobject {};
struct _jbyteArray : _jarray {};
struct _jintArray : _jarray {};
struct _jfloatArray : _jarray {};
struct _jmethodID;

typedef _jobject* jobject;
typedef _jclass* jclass;
typedef _jarray* jarray;
typedef _jbyteArray* jbyteArray;
typedef _jintArray* jintArray;
typedef _jfloatArray* jfloatArray;
typedef _jmethodID* jmethodID;

struct JNIEnv_;
typedef JNIEnv_ JNIEnv;

struct JNINativeInterface_ {
    jobject(JNICALL* NewGlobalRef)(JNIEnv* env, jobject obj);
    void(JNICALL* DeleteGlobalRef)(JNIEnv* env, jobject ref);
    jint(JNICALL* PushLocalFrame)(JNIEnv* env, jint capacity);
    jobject(JNICALL* PopLocalFrame)(JNIEnv* env, jobject result);
    jmethodID(JNICALL* GetStaticMethodID)(JNIEnv* env, jclass clazz, const char* name, const char* sig);
    jint(JNICALL* CallStaticIntMethodV)(JNIEnv* env, jclass clazz, jmethodID methodID, va_list args);
    jbyteArray(JNICALL* NewByteArray)(JNIEnv* env, jsize len);
    jintArray(JNICALL* NewIntArray)(JNIEnv* env, jsize len);
    jfloatArray(JNICALL* NewFloatArray)(JNIEnv* env, jsize len);
    void(JNICALL* SetByteArrayRegion)(JNIEnv* env, jbyteArray array, jsize start, jsize len, const jbyte* buf);
    void(JNICALL* GetIntArrayRegion)(JNIEnv* env, jintArray array, jsize start, jsize len, jint* buf);
    void(JNICALL* SetIntArrayRegion)(JNIEnv* env, jintArray array, jsize start, jsize len, const jint* buf);
    void(JNICALL* SetFloatArrayRegion)(JNIEnv* env, jfloatArray array, jsize start, jsize len, const jfloat* buf);
    void(JNICALL* GetFloatArrayRegion)(JNIEnv* env, jfloatArray array, jsize start, jsize len, jfloat* buf);
    jobject(JNICALL* NewDirectByteBuffer)(JNIEnv* env, void* address, jlong capacity);
    jboolean(JNICALL* ExceptionCheck)(JNIEnv* env);
    void(JNICALL* ExceptionClear)(JNIEnv* env);
};

struct JNIEnv_ {
    const JNINativeInterface_* functions;

    jobject NewGlobalRef(jobject obj) { return functions->NewGlobalRef(this, obj); }
    void DeleteGlobalRef(jobject ref) { functions->DeleteGlobalRef(this, ref); }
    jint PushLocalFrame(jint capacity) { return functions->PushLocalFrame(this, capacity); }
    jobject PopLocalFrame(jobject result) { return functions->PopLocalFrame(this, result); }
    jmethodID GetStaticMethodID(jclass clazz, const char* name, const char* sig) {
        return functions->GetStaticMethodID(this, clazz, name, sig);
    }
    jint CallStaticIntMethod(jclass clazz, jmethodID methodID, ...) {
        va_list args;
        va_start(args, methodID);
        const jint result = functions->CallStaticIntMethodV(this, clazz, methodID, args);
        va_end(args);
        return result;
    }
    jbyteArray NewByteArray(jsize len) { return functions->NewByteArray(this, len); }
    jintArray NewIntArray(jsize len) { return functions->NewIntArray(this, len); }
    jfloatArray NewFloatArray(jsize len) { return functions->NewFloatArray(this, len); }
    void SetByteArrayRegion(jbyteArray array, jsize start, jsize len, const jbyte* buf) {
        functions->SetByteArrayRegion(this, array, start, len, buf);
    }
    void GetIntArrayRegion(jintArray array, jsize start, jsize len, jint* buf) {
        functions->GetIntArrayRegion(this, array, start, len, buf);
    }
    void SetIntArrayRegion(jintArray array, jsize start, jsize len, const jint* buf) {
        functions->SetIntArrayRegion(this, array, start, len, buf);
    }
    void SetFloatArrayRegion(jfloatArray array, jsize start, jsize len, const jfloat* buf) {
        functions->SetFloatArrayRegion(this, array, start, len, buf);
    }
    void GetFloatArrayRegion(jfloatArray array, jsize start, jsize len, jfloat* buf) {
        functions->GetFloatArrayRegion(this, array, start, len, buf);
    }
    jobject NewDirectByteBuffer(void* address, jlong capacity) {
        return functions->NewDirectByteBuffer(this, address, capacity);
    }
    jboolean ExceptionCheck() { return functions->ExceptionCheck(this); }
    void ExceptionClear() { functions->ExceptionClear(this); }
};
