#pragma once

// Minimal zero-STL host-only JNI ABI stub for compiling and testing
// shells/android/game/android_font.cpp on Windows/Linux without Android NDK or JDK.
// Strictly host-only: provides JNI primitive ABI checks and fail-closed vtable guards,
// never claiming physical Android ART/NDK runtime execution.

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

// Compile-time JNI primitive ABI width and signedness checks (zero-STL, ADR-0012 compliant).
static_assert(sizeof(jboolean) == 1u && static_cast<jboolean>(-1) > 0u, "jboolean must be unsigned 8-bit");
static_assert(sizeof(jbyte) == 1u && static_cast<jbyte>(-1) < 0, "jbyte must be signed 8-bit");
static_assert(sizeof(jchar) == 2u && static_cast<jchar>(-1) > 0u, "jchar must be unsigned 16-bit");
static_assert(sizeof(jshort) == 2u && static_cast<jshort>(-1) < 0, "jshort must be signed 16-bit");
static_assert(sizeof(jint) == 4u && static_cast<jint>(-1) < 0, "jint must be signed 32-bit");
static_assert(sizeof(jlong) == 8u && static_cast<jlong>(-1) < 0, "jlong must be signed 64-bit");
static_assert(sizeof(jfloat) == 4u, "jfloat must be 32-bit IEEE 754");
static_assert(sizeof(jdouble) == 8u, "jdouble must be 64-bit IEEE 754");
static_assert(sizeof(jsize) == 4u && static_cast<jsize>(-1) < 0, "jsize must be signed 32-bit");

static const jboolean JNI_FALSE = 0u;
static const jboolean JNI_TRUE = 1u;

static const jint JNI_OK = 0;
static const jint JNI_ERR = -1;
static const jint JNI_EDETACHED = -2;
static const jint JNI_EVERSION = -3;
static const jint JNI_ENOMEM = -4;
static const jint JNI_EEXIST = -5;
static const jint JNI_EINVAL = -6;

static const jint JNI_COMMIT = 1;
static const jint JNI_ABORT = 2;

static const jint JNI_VERSION_1_6 = 0x00010006;

struct _jobject {};
struct _jclass : _jobject {};
struct _jstring : _jobject {};
struct _jthrowable : _jobject {};
struct _jarray : _jobject {};
struct _jbyteArray : _jarray {};
struct _jintArray : _jarray {};
struct _jfloatArray : _jarray {};
struct _jmethodID;

typedef _jobject* jobject;
typedef _jclass* jclass;
typedef _jstring* jstring;
typedef _jthrowable* jthrowable;
typedef _jarray* jarray;
typedef _jbyteArray* jbyteArray;
typedef _jintArray* jintArray;
typedef _jfloatArray* jfloatArray;
typedef _jmethodID* jmethodID;

// Overflow-safe JNI array region bounds helpers (zero-STL).
[[nodiscard]] inline bool NovaJniRegionRangeValid(jsize start, jsize len, jsize arrayLen) noexcept {
    if (start < 0 || len < 0 || arrayLen < 0) {
        return false;
    }
    const int64_t end = static_cast<int64_t>(start) + static_cast<int64_t>(len);
    return end <= static_cast<int64_t>(arrayLen);
}

[[nodiscard]] inline bool NovaJniRegionArgsValid(const void* array, jsize start, jsize len,
                                                 const void* buf) noexcept {
    if (array == nullptr || start < 0 || len < 0) {
        return false;
    }
    if (static_cast<int64_t>(start) + static_cast<int64_t>(len) > static_cast<int64_t>(INT32_MAX)) {
        return false;
    }
    return len == 0 || buf != nullptr;
}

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
    // Optional extended hooks; value-initialized to nullptr by minimal mocks.
    void(JNICALL* DeleteLocalRef)(JNIEnv* env, jobject localRef);
    jint(JNICALL* EnsureLocalCapacity)(JNIEnv* env, jint capacity);
    jsize(JNICALL* GetArrayLength)(JNIEnv* env, jarray array);
};

struct JNIEnv_ {
    const JNINativeInterface_* functions;

    jobject NewGlobalRef(jobject obj) {
        if (!functions || !functions->NewGlobalRef) return nullptr;
        return functions->NewGlobalRef(this, obj);
    }
    void DeleteGlobalRef(jobject ref) {
        if (!functions || !functions->DeleteGlobalRef) return;
        functions->DeleteGlobalRef(this, ref);
    }
    void DeleteLocalRef(jobject localRef) {
        if (!functions || !functions->DeleteLocalRef) return;
        functions->DeleteLocalRef(this, localRef);
    }
    jint EnsureLocalCapacity(jint capacity) {
        if (capacity < 0) return JNI_EINVAL;
        if (!functions || !functions->EnsureLocalCapacity) return JNI_ERR;
        return functions->EnsureLocalCapacity(this, capacity);
    }
    jint PushLocalFrame(jint capacity) {
        if (capacity < 0) return JNI_EINVAL;
        if (!functions || !functions->PushLocalFrame) return JNI_ERR;
        return functions->PushLocalFrame(this, capacity);
    }
    jobject PopLocalFrame(jobject result) {
        if (!functions || !functions->PopLocalFrame) return nullptr;
        return functions->PopLocalFrame(this, result);
    }
    jmethodID GetStaticMethodID(jclass clazz, const char* name, const char* sig) {
        if (!functions || !functions->GetStaticMethodID) return nullptr;
        return functions->GetStaticMethodID(this, clazz, name, sig);
    }
    jint CallStaticIntMethod(jclass clazz, jmethodID methodID, ...) {
        if (!functions || !functions->CallStaticIntMethodV) return JNI_ERR;
        va_list args;
        va_start(args, methodID);
        const jint result = functions->CallStaticIntMethodV(this, clazz, methodID, args);
        va_end(args);
        return result;
    }
    jsize GetArrayLength(jarray array) {
        if (!array || !functions || !functions->GetArrayLength) return 0;
        return functions->GetArrayLength(this, array);
    }
    jbyteArray NewByteArray(jsize len) {
        if (!functions || !functions->NewByteArray) return nullptr;
        return functions->NewByteArray(this, len);
    }
    jintArray NewIntArray(jsize len) {
        if (!functions || !functions->NewIntArray) return nullptr;
        return functions->NewIntArray(this, len);
    }
    jfloatArray NewFloatArray(jsize len) {
        if (!functions || !functions->NewFloatArray) return nullptr;
        return functions->NewFloatArray(this, len);
    }
    void SetByteArrayRegion(jbyteArray array, jsize start, jsize len, const jbyte* buf) {
        if (!functions || !functions->SetByteArrayRegion) return;
        functions->SetByteArrayRegion(this, array, start, len, buf);
    }
    void GetIntArrayRegion(jintArray array, jsize start, jsize len, jint* buf) {
        if (!functions || !functions->GetIntArrayRegion) return;
        functions->GetIntArrayRegion(this, array, start, len, buf);
    }
    void SetIntArrayRegion(jintArray array, jsize start, jsize len, const jint* buf) {
        if (!functions || !functions->SetIntArrayRegion) return;
        functions->SetIntArrayRegion(this, array, start, len, buf);
    }
    void SetFloatArrayRegion(jfloatArray array, jsize start, jsize len, const jfloat* buf) {
        if (!functions || !functions->SetFloatArrayRegion) return;
        functions->SetFloatArrayRegion(this, array, start, len, buf);
    }
    void GetFloatArrayRegion(jfloatArray array, jsize start, jsize len, jfloat* buf) {
        if (!functions || !functions->GetFloatArrayRegion) return;
        functions->GetFloatArrayRegion(this, array, start, len, buf);
    }
    jobject NewDirectByteBuffer(void* address, jlong capacity) {
        if (!address || capacity < 0 || !functions || !functions->NewDirectByteBuffer) return nullptr;
        return functions->NewDirectByteBuffer(this, address, capacity);
    }
    jboolean ExceptionCheck() {
        if (!functions || !functions->ExceptionCheck) return JNI_FALSE;
        return functions->ExceptionCheck(this);
    }
    void ExceptionClear() {
        if (!functions || !functions->ExceptionClear) return;
        functions->ExceptionClear(this);
    }
};
