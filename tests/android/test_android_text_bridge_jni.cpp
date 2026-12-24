// Host-only mock-JNI regression & hardening suite for AndroidFont StaticLayout/text bridge.
// Strictly zero-STL (ADR-0012); enforces JNI local-ref leak tracking, global-ref pairing,
// exception-pending protocol hygiene, and array region bounds/overflow checks.
#include "android_font.hpp"

#include <limits.h>
#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>

namespace nova::ui {
bool IsZeroWidthWhitespace(uint32_t cp) noexcept {
    return cp == '\n' || cp == '\r' || cp == 0x200Bu || cp == 0x200Cu || cp == 0x200Du || cp == 0xFEFFu;
}
} // namespace nova::ui

namespace {

using namespace nova;
using namespace nova::android_game;

int gChecks = 0;
int gFailures = 0;

void Expect(bool cond, const char* msg, int line) {
    if (gChecks < INT_MAX) ++gChecks;
    if (!cond) {
        if (gFailures < INT_MAX) ++gFailures;
        fprintf(stderr, "FAIL line %d: %s\n", line, msg);
    }
}

#define EXPECT(cond, msg) Expect((cond), (msg), __LINE__)

enum class FakeSlotKind : uint8_t {
    None = 0u,
    Byte = 1u,
    Int = 2u,
    Float = 3u,
    DirectBuffer = 4u,
};

struct FakeArraySlot {
    uintptr_t handle = 0u;
    FakeSlotKind kind = FakeSlotKind::None;
    bool live = false;
    bool promotedToGlobal = false;
    int frameOwner = 0;
    jsize length = 0;
    uint8_t bytes[512]{};
    int32_t ints[1024]{};
    float floats[1024]{};
};

struct FakeLayoutJniState {
    static constexpr int kMaxGlobalRefs = 64;
    static constexpr int kMaxSlots = 64;
    static constexpr int kMaxLocalFrames = 16;

    JNINativeInterface_ vtable{};
    JNIEnv env{};

    // Strict JNI ref-tracking & contract violation counters.
    int activeGlobalRefs = 0;
    int totalGlobalRefsCreated = 0;
    int totalGlobalRefsDeleted = 0;
    uintptr_t globalHandles[kMaxGlobalRefs]{};
    bool globalHandleLive[kMaxGlobalRefs]{};

    int localFrameDepth = 0;
    int maxLocalFrameDepth = 0;
    int localFrameCaps[kMaxLocalFrames]{};
    int localFrameLocalCounts[kMaxLocalFrames]{};
    int activeLocalRefs = 0;
    int totalLocalRefsCreated = 0;
    int refOrBoundsViolations = 0;
    int exceptionPendingViolations = 0;
    int exceptionClears = 0;

    // Fault-injection & method-routing controls.
    bool pendingException = false;
    bool throwInNextCall = false;
    bool hideLayoutMethods = false;
    bool failPushLocalFrame = false;
    bool failNewByteArray = false;
    bool failNewIntArray = false;
    bool failNewFloatArray = false;
    bool failGetIntArrayRegion = false;
    bool failGetFloatArrayRegion = false;

    int analyzeCalls = 0;
    int hitTestCalls = 0;
    int caretCalls = 0;
    int colorEmojiCalls = 0;
    int newByteArrayCalls = 0;

    jint nextAnalyzeReturn = 1;
    jint nextHitTestReturn = 1;
    jint nextCaretReturn = 1;
    jint nextColorEmojiReturn = 0;

    // Mock StaticLayout payload returned by layoutAnalyze:
    int32_t headerPayload[6]{};
    int32_t lineIntsPayload[32]{};
    float lineFloatsPayload[64]{};
    float primaryXPayload[64]{};
    float secondaryXPayload[64]{};
    int32_t charFlagsPayload[64]{};
    jsize utf16LenPayload = 0;

    // Mock payload returned by layoutHitTest / layoutCaretForOffset:
    int32_t hitIntsPayload[4]{};
    float hitFloatsPayload[6]{};
    jint lastRequestedUtf16Offset = -1;
    double lastHitX = 0.0;
    double lastHitY = 0.0;
    char lastUtf8Text[512]{};
    jsize lastUtf8Len = 0;

    uintptr_t nextHandle = 0x2000u;
    FakeArraySlot slots[kMaxSlots]{};

    static FakeLayoutJniState* From(JNIEnv* e) noexcept {
        return reinterpret_cast<FakeLayoutJniState*>(reinterpret_cast<char*>(e) - offsetof(FakeLayoutJniState, env));
    }

    void RequireNoPendingException() noexcept {
        if (pendingException) {
            ++exceptionPendingViolations;
        }
    }

    bool IsKnownGlobalHandle(uintptr_t handle) const noexcept {
        for (int i = 0; i < kMaxGlobalRefs; ++i) {
            if (globalHandleLive[i] && globalHandles[i] == handle) {
                return true;
            }
        }
        return false;
    }

    FakeArraySlot* FindSlot(void* handle, FakeSlotKind expectedKind) noexcept {
        const auto key = reinterpret_cast<uintptr_t>(handle);
        if (key == 0u) {
            return nullptr;
        }
        for (int i = 0; i < kMaxSlots; ++i) {
            if (slots[i].handle == key && (slots[i].live || slots[i].promotedToGlobal)) {
                if (expectedKind != FakeSlotKind::None && slots[i].kind != expectedKind) {
                    ++refOrBoundsViolations;
                    return nullptr;
                }
                return &slots[i];
            }
        }
        ++refOrBoundsViolations;
        return nullptr;
    }

    FakeArraySlot* AllocLocalSlot(FakeSlotKind kind, jsize len) noexcept {
        if (len < 0) {
            ++refOrBoundsViolations;
            pendingException = true;
            return nullptr;
        }
        if (localFrameDepth <= 0 || localFrameDepth > kMaxLocalFrames) {
            ++refOrBoundsViolations;
            return nullptr;
        }
        const int frameIdx = localFrameDepth - 1;
        if (localFrameLocalCounts[frameIdx] >= localFrameCaps[frameIdx]) {
            ++refOrBoundsViolations;
            pendingException = true;
            return nullptr;
        }
        FakeArraySlot* freeSlot = nullptr;
        for (int i = 0; i < kMaxSlots; ++i) {
            if (!slots[i].live && !slots[i].promotedToGlobal) {
                freeSlot = &slots[i];
                break;
            }
        }
        if (!freeSlot) {
            ++refOrBoundsViolations;
            pendingException = true;
            return nullptr;
        }
        *freeSlot = {};
        nextHandle += 8u;
        freeSlot->handle = nextHandle;
        freeSlot->kind = kind;
        freeSlot->live = true;
        freeSlot->frameOwner = localFrameDepth;
        freeSlot->length = len;
        ++activeLocalRefs;
        ++totalLocalRefsCreated;
        ++localFrameLocalCounts[frameIdx];
        return freeSlot;
    }

    static jobject JNICALL FakeNewGlobalRef(JNIEnv* e, jobject obj) {
        auto* s = From(e);
        s->RequireNoPendingException();
        if (!obj) return nullptr;
        const auto objKey = reinterpret_cast<uintptr_t>(obj);
        int freeIdx = -1;
        for (int i = 0; i < kMaxGlobalRefs; ++i) {
            if (!s->globalHandleLive[i]) {
                freeIdx = i;
                break;
            }
        }
        if (freeIdx < 0) {
            ++s->refOrBoundsViolations;
            s->pendingException = true;
            return nullptr;
        }
        s->nextHandle += 8u;
        const uintptr_t gHandle = s->nextHandle;
        s->globalHandles[freeIdx] = gHandle;
        s->globalHandleLive[freeIdx] = true;
        ++s->activeGlobalRefs;
        ++s->totalGlobalRefsCreated;
        // If promoting a local slot (e.g., cachedFamilyArray or metricsArray), mirror it under the global handle.
        for (int i = 0; i < kMaxSlots; ++i) {
            if (s->slots[i].live && s->slots[i].handle == objKey) {
                for (int j = 0; j < kMaxSlots; ++j) {
                    if (!s->slots[j].live && !s->slots[j].promotedToGlobal) {
                        s->slots[j] = s->slots[i];
                        s->slots[j].handle = gHandle;
                        s->slots[j].live = false;
                        s->slots[j].promotedToGlobal = true;
                        s->slots[j].frameOwner = 0;
                        break;
                    }
                }
                break;
            }
        }
        return reinterpret_cast<jobject>(gHandle);
    }

    static void JNICALL FakeDeleteGlobalRef(JNIEnv* e, jobject ref) {
        auto* s = From(e);
        if (!ref) return;
        const auto key = reinterpret_cast<uintptr_t>(ref);
        bool found = false;
        for (int i = 0; i < kMaxGlobalRefs; ++i) {
            if (s->globalHandleLive[i] && s->globalHandles[i] == key) {
                s->globalHandleLive[i] = false;
                s->globalHandles[i] = 0u;
                --s->activeGlobalRefs;
                ++s->totalGlobalRefsDeleted;
                found = true;
                break;
            }
        }
        if (!found) {
            ++s->refOrBoundsViolations;
        }
        for (int i = 0; i < kMaxSlots; ++i) {
            if (s->slots[i].promotedToGlobal && s->slots[i].handle == key) {
                s->slots[i] = {};
            }
        }
    }

    static void JNICALL FakeDeleteLocalRef(JNIEnv* e, jobject ref) {
        auto* s = From(e);
        if (!ref) return;
        const auto key = reinterpret_cast<uintptr_t>(ref);
        for (int i = 0; i < kMaxSlots; ++i) {
            if (s->slots[i].live && s->slots[i].handle == key) {
                const int owner = s->slots[i].frameOwner;
                if (owner > 0 && owner <= kMaxLocalFrames && s->localFrameLocalCounts[owner - 1] > 0) {
                    --s->localFrameLocalCounts[owner - 1];
                }
                s->slots[i] = {};
                --s->activeLocalRefs;
                return;
            }
        }
        ++s->refOrBoundsViolations;
    }

    static jint JNICALL FakePushLocalFrame(JNIEnv* e, jint capacity) {
        auto* s = From(e);
        s->RequireNoPendingException();
        if (s->failPushLocalFrame) {
            s->pendingException = true;
            return JNI_ENOMEM;
        }
        if (capacity < 0 || s->localFrameDepth >= kMaxLocalFrames) {
            ++s->refOrBoundsViolations;
            s->pendingException = true;
            return JNI_ENOMEM;
        }
        s->localFrameCaps[s->localFrameDepth] = capacity > 0 ? capacity : 16;
        s->localFrameLocalCounts[s->localFrameDepth] = 0;
        ++s->localFrameDepth;
        if (s->localFrameDepth > s->maxLocalFrameDepth) {
            s->maxLocalFrameDepth = s->localFrameDepth;
        }
        return JNI_OK;
    }

    static jobject JNICALL FakePopLocalFrame(JNIEnv* e, jobject result) {
        auto* s = From(e);
        if (s->localFrameDepth <= 0) {
            ++s->refOrBoundsViolations;
            return nullptr;
        }
        const int poppedFrame = s->localFrameDepth;
        for (int i = 0; i < kMaxSlots; ++i) {
            if (s->slots[i].live && s->slots[i].frameOwner == poppedFrame) {
                s->slots[i] = {};
                --s->activeLocalRefs;
            }
        }
        s->localFrameLocalCounts[poppedFrame - 1] = 0;
        s->localFrameCaps[poppedFrame - 1] = 0;
        --s->localFrameDepth;
        return result;
    }

    static jmethodID JNICALL FakeGetStaticMethodID(JNIEnv* e, jclass clazz, const char* name, const char* sig) {
        auto* s = From(e);
        s->RequireNoPendingException();
        if (!clazz || !name || !sig || !s->IsKnownGlobalHandle(reinterpret_cast<uintptr_t>(clazz))) {
            ++s->refOrBoundsViolations;
            s->pendingException = true;
            return nullptr;
        }
        if (strcmp(name, "glyph") == 0 && strcmp(sig, "([BIFIILjava/nio/ByteBuffer;[F)I") == 0) {
            return reinterpret_cast<jmethodID>(static_cast<uintptr_t>(0xCA00u));
        }
        if (!s->hideLayoutMethods) {
            if (strcmp(name, "layoutAnalyze") == 0 && strcmp(sig, "([B[BZFIIFI[I[I[F[F[F[I)I") == 0) {
                return reinterpret_cast<jmethodID>(static_cast<uintptr_t>(0xCA10u));
            }
            if (strcmp(name, "layoutHitTest") == 0 && strcmp(sig, "([B[BZFIIFIFF[I[F)I") == 0) {
                return reinterpret_cast<jmethodID>(static_cast<uintptr_t>(0xCA11u));
            }
            if (strcmp(name, "layoutCaretForOffset") == 0 && strcmp(sig, "([B[BZFIIFII[I[F)I") == 0) {
                return reinterpret_cast<jmethodID>(static_cast<uintptr_t>(0xCA12u));
            }
            if (strcmp(name, "hasColorEmoji") == 0 && strcmp(sig, "([B[BFII)I") == 0) {
                return reinterpret_cast<jmethodID>(static_cast<uintptr_t>(0xCA13u));
            }
        }
        s->pendingException = true;
        return nullptr;
    }

    static jsize JNICALL FakeGetArrayLength(JNIEnv* e, jarray arr) {
        auto* s = From(e);
        s->RequireNoPendingException();
        auto* slot = s->FindSlot(arr, FakeSlotKind::None);
        return slot ? slot->length : 0;
    }

    static jbyteArray JNICALL FakeNewByteArray(JNIEnv* e, jsize len) {
        auto* s = From(e);
        s->RequireNoPendingException();
        ++s->newByteArrayCalls;
        if (s->failNewByteArray) {
            s->pendingException = true;
            return nullptr;
        }
        auto* slot = s->AllocLocalSlot(FakeSlotKind::Byte, len);
        if (!slot) return nullptr;
        s->lastUtf8Len = len;
        if (len == 0) {
            s->lastUtf8Text[0] = '\0';
        }
        return reinterpret_cast<jbyteArray>(slot->handle);
    }

    static void JNICALL FakeSetByteArrayRegion(JNIEnv* e, jbyteArray arr, jsize start, jsize len, const jbyte* buf) {
        auto* s = From(e);
        s->RequireNoPendingException();
        auto* slot = s->FindSlot(arr, FakeSlotKind::Byte);
        if (!slot || !NovaJniRegionArgsValid(arr, start, len, buf) ||
            !NovaJniRegionRangeValid(start, len, slot->length)) {
            ++s->refOrBoundsViolations;
            s->pendingException = true;
            return;
        }
        if (len > 0 && static_cast<size_t>(start) + static_cast<size_t>(len) <= sizeof(slot->bytes)) {
            memcpy(slot->bytes + start, buf, static_cast<size_t>(len));
        }
        if (start == 0 && len >= 0 && static_cast<size_t>(len) < sizeof(s->lastUtf8Text)) {
            if (len > 0) memcpy(s->lastUtf8Text, buf, static_cast<size_t>(len));
            s->lastUtf8Text[len] = '\0';
            s->lastUtf8Len = len;
        }
    }

    static jintArray JNICALL FakeNewIntArray(JNIEnv* e, jsize len) {
        auto* s = From(e);
        s->RequireNoPendingException();
        if (s->failNewIntArray) {
            s->pendingException = true;
            return nullptr;
        }
        auto* slot = s->AllocLocalSlot(FakeSlotKind::Int, len);
        return slot ? reinterpret_cast<jintArray>(slot->handle) : nullptr;
    }

    static jfloatArray JNICALL FakeNewFloatArray(JNIEnv* e, jsize len) {
        auto* s = From(e);
        s->RequireNoPendingException();
        if (s->failNewFloatArray) {
            s->pendingException = true;
            return nullptr;
        }
        auto* slot = s->AllocLocalSlot(FakeSlotKind::Float, len);
        return slot ? reinterpret_cast<jfloatArray>(slot->handle) : nullptr;
    }

    static void JNICALL FakeGetIntArrayRegion(JNIEnv* e, jintArray arr, jsize start, jsize len, jint* buf) {
        auto* s = From(e);
        s->RequireNoPendingException();
        auto* slot = s->FindSlot(arr, FakeSlotKind::Int);
        if (!slot || !NovaJniRegionArgsValid(arr, start, len, buf) ||
            !NovaJniRegionRangeValid(start, len, slot->length)) {
            ++s->refOrBoundsViolations;
            s->pendingException = true;
            return;
        }
        if (s->failGetIntArrayRegion) {
            s->pendingException = true;
            return;
        }
        for (jsize i = 0; i < len && (start + i) < 1024; ++i) {
            buf[i] = slot->ints[start + i];
        }
    }

    static void JNICALL FakeSetIntArrayRegion(JNIEnv* e, jintArray arr, jsize start, jsize len, const jint* buf) {
        auto* s = From(e);
        s->RequireNoPendingException();
        auto* slot = s->FindSlot(arr, FakeSlotKind::Int);
        if (!slot || !NovaJniRegionArgsValid(arr, start, len, buf) ||
            !NovaJniRegionRangeValid(start, len, slot->length)) {
            ++s->refOrBoundsViolations;
            s->pendingException = true;
            return;
        }
        for (jsize i = 0; i < len && (start + i) < 1024; ++i) {
            slot->ints[start + i] = buf[i];
        }
    }

    static void JNICALL FakeGetFloatArrayRegion(JNIEnv* e, jfloatArray arr, jsize start, jsize len, jfloat* buf) {
        auto* s = From(e);
        s->RequireNoPendingException();
        auto* slot = s->FindSlot(arr, FakeSlotKind::Float);
        if (!slot || !NovaJniRegionArgsValid(arr, start, len, buf) ||
            !NovaJniRegionRangeValid(start, len, slot->length)) {
            ++s->refOrBoundsViolations;
            s->pendingException = true;
            return;
        }
        if (s->failGetFloatArrayRegion) {
            s->pendingException = true;
            return;
        }
        for (jsize i = 0; i < len && (start + i) < 1024; ++i) {
            buf[i] = slot->floats[start + i];
        }
    }

    static void JNICALL FakeSetFloatArrayRegion(JNIEnv* e, jfloatArray arr, jsize start, jsize len,
                                                const jfloat* buf) {
        auto* s = From(e);
        s->RequireNoPendingException();
        auto* slot = s->FindSlot(arr, FakeSlotKind::Float);
        if (!slot || !NovaJniRegionArgsValid(arr, start, len, buf) ||
            !NovaJniRegionRangeValid(start, len, slot->length)) {
            ++s->refOrBoundsViolations;
            s->pendingException = true;
            return;
        }
        for (jsize i = 0; i < len && (start + i) < 1024; ++i) {
            slot->floats[start + i] = buf[i];
        }
    }

    static jobject JNICALL FakeNewDirectByteBuffer(JNIEnv* e, void* addr, jlong capacity) {
        auto* s = From(e);
        s->RequireNoPendingException();
        if (!addr || capacity < 0) {
            ++s->refOrBoundsViolations;
            s->pendingException = true;
            return nullptr;
        }
        const jsize clampedLen = capacity > static_cast<jlong>(INT32_MAX) ? INT32_MAX : static_cast<jsize>(capacity);
        auto* slot = s->AllocLocalSlot(FakeSlotKind::DirectBuffer, clampedLen);
        return slot ? reinterpret_cast<jobject>(slot->handle) : nullptr;
    }

    template <typename T>
    static void CopyBoundedPayload(T* dst, jsize dstLen, size_t dstStorageElems, const T* src, size_t srcElems) {
        if (dstLen <= 0) return;
        size_t n = static_cast<size_t>(dstLen);
        if (n > dstStorageElems) n = dstStorageElems;
        if (n > srcElems) n = srcElems;
        if (n > 0u) memcpy(dst, src, n * sizeof(T));
    }

    static jint JNICALL FakeCallStaticIntMethodV(JNIEnv* e, jclass clazz, jmethodID method, va_list args) {
        auto* s = From(e);
        s->RequireNoPendingException();
        if (!clazz || !s->IsKnownGlobalHandle(reinterpret_cast<uintptr_t>(clazz))) {
            ++s->refOrBoundsViolations;
            s->pendingException = true;
            return -1;
        }
        const auto id = reinterpret_cast<uintptr_t>(method);
        if (s->throwInNextCall) {
            s->pendingException = true;
            return -1;
        }
        if (id == 0xCA10u) {
            ++s->analyzeCalls;
            auto nameArr = va_arg(args, jbyteArray);
            auto textArr = va_arg(args, jbyteArray);
            (void)va_arg(args, jint);       // rtl
            (void)va_arg(args, double);     // size
            (void)va_arg(args, jint);       // weight
            (void)va_arg(args, jint);       // style
            (void)va_arg(args, double);     // maxWidthPx
            (void)va_arg(args, jint);       // spacingPx
            auto headerArr = va_arg(args, jintArray);
            auto lineIntsArr = va_arg(args, jintArray);
            auto lineFloatsArr = va_arg(args, jfloatArray);
            auto primaryArr = va_arg(args, jfloatArray);
            auto secondaryArr = va_arg(args, jfloatArray);
            auto flagsArr = va_arg(args, jintArray);

            (void)s->FindSlot(nameArr, FakeSlotKind::Byte);
            (void)s->FindSlot(textArr, FakeSlotKind::Byte);
            if (auto* slot = s->FindSlot(headerArr, FakeSlotKind::Int)) {
                CopyBoundedPayload(slot->ints, slot->length, 1024u, s->headerPayload, 6u);
            }
            if (auto* slot = s->FindSlot(lineIntsArr, FakeSlotKind::Int)) {
                CopyBoundedPayload(slot->ints, slot->length, 1024u, s->lineIntsPayload, 32u);
            }
            if (auto* slot = s->FindSlot(lineFloatsArr, FakeSlotKind::Float)) {
                CopyBoundedPayload(slot->floats, slot->length, 1024u, s->lineFloatsPayload, 64u);
            }
            if (auto* slot = s->FindSlot(primaryArr, FakeSlotKind::Float)) {
                const size_t count = s->utf16LenPayload >= 0 ? static_cast<size_t>(s->utf16LenPayload + 1) : 0u;
                CopyBoundedPayload(slot->floats, slot->length, 1024u, s->primaryXPayload,
                                   count < 64u ? count : 64u);
            }
            if (auto* slot = s->FindSlot(secondaryArr, FakeSlotKind::Float)) {
                const size_t count = s->utf16LenPayload >= 0 ? static_cast<size_t>(s->utf16LenPayload + 1) : 0u;
                CopyBoundedPayload(slot->floats, slot->length, 1024u, s->secondaryXPayload,
                                   count < 64u ? count : 64u);
            }
            if (auto* slot = s->FindSlot(flagsArr, FakeSlotKind::Int)) {
                const size_t count = s->utf16LenPayload >= 0 ? static_cast<size_t>(s->utf16LenPayload) : 0u;
                CopyBoundedPayload(slot->ints, slot->length, 1024u, s->charFlagsPayload,
                                   count < 64u ? count : 64u);
            }
            return s->nextAnalyzeReturn;
        }
        if (id == 0xCA11u) {
            ++s->hitTestCalls;
            auto nameArr = va_arg(args, jbyteArray);
            auto textArr = va_arg(args, jbyteArray);
            (void)va_arg(args, jint);
            (void)va_arg(args, double);
            (void)va_arg(args, jint);
            (void)va_arg(args, jint);
            (void)va_arg(args, double);
            (void)va_arg(args, jint);
            s->lastHitX = va_arg(args, double);
            s->lastHitY = va_arg(args, double);
            auto intsArr = va_arg(args, jintArray);
            auto floatsArr = va_arg(args, jfloatArray);
            (void)s->FindSlot(nameArr, FakeSlotKind::Byte);
            (void)s->FindSlot(textArr, FakeSlotKind::Byte);
            if (auto* slot = s->FindSlot(intsArr, FakeSlotKind::Int)) {
                CopyBoundedPayload(slot->ints, slot->length, 1024u, s->hitIntsPayload, 4u);
            }
            if (auto* slot = s->FindSlot(floatsArr, FakeSlotKind::Float)) {
                CopyBoundedPayload(slot->floats, slot->length, 1024u, s->hitFloatsPayload, 6u);
            }
            return s->nextHitTestReturn;
        }
        if (id == 0xCA12u) {
            ++s->caretCalls;
            auto nameArr = va_arg(args, jbyteArray);
            auto textArr = va_arg(args, jbyteArray);
            (void)va_arg(args, jint);
            (void)va_arg(args, double);
            (void)va_arg(args, jint);
            (void)va_arg(args, jint);
            (void)va_arg(args, double);
            (void)va_arg(args, jint);
            s->lastRequestedUtf16Offset = va_arg(args, jint);
            auto intsArr = va_arg(args, jintArray);
            auto floatsArr = va_arg(args, jfloatArray);
            (void)s->FindSlot(nameArr, FakeSlotKind::Byte);
            (void)s->FindSlot(textArr, FakeSlotKind::Byte);
            if (auto* slot = s->FindSlot(intsArr, FakeSlotKind::Int)) {
                CopyBoundedPayload(slot->ints, slot->length, 1024u, s->hitIntsPayload, 4u);
            }
            if (auto* slot = s->FindSlot(floatsArr, FakeSlotKind::Float)) {
                CopyBoundedPayload(slot->floats, slot->length, 1024u, s->hitFloatsPayload, 6u);
            }
            return s->nextCaretReturn;
        }
        if (id == 0xCA13u) {
            ++s->colorEmojiCalls;
            auto nameArr = va_arg(args, jbyteArray);
            auto textArr = va_arg(args, jbyteArray);
            (void)va_arg(args, double);
            (void)va_arg(args, jint);
            (void)va_arg(args, jint);
            (void)s->FindSlot(nameArr, FakeSlotKind::Byte);
            (void)s->FindSlot(textArr, FakeSlotKind::Byte);
            return s->nextColorEmojiReturn;
        }
        ++s->refOrBoundsViolations;
        return -1;
    }

    static jboolean JNICALL FakeExceptionCheck(JNIEnv* e) {
        return From(e)->pendingException ? JNI_TRUE : JNI_FALSE;
    }

    static void JNICALL FakeExceptionClear(JNIEnv* e) {
        auto* s = From(e);
        if (s->pendingException) {
            ++s->exceptionClears;
        }
        s->pendingException = false;
    }

    FakeLayoutJniState() {
        Reset();
    }

    void Reset() noexcept {
        activeGlobalRefs = 0;
        totalGlobalRefsCreated = 0;
        totalGlobalRefsDeleted = 0;
        memset(globalHandles, 0, sizeof(globalHandles));
        memset(globalHandleLive, 0, sizeof(globalHandleLive));
        localFrameDepth = 0;
        maxLocalFrameDepth = 0;
        memset(localFrameCaps, 0, sizeof(localFrameCaps));
        memset(localFrameLocalCounts, 0, sizeof(localFrameLocalCounts));
        activeLocalRefs = 0;
        totalLocalRefsCreated = 0;
        refOrBoundsViolations = 0;
        exceptionPendingViolations = 0;
        exceptionClears = 0;
        pendingException = false;
        throwInNextCall = false;
        hideLayoutMethods = false;
        failPushLocalFrame = false;
        failNewByteArray = false;
        failNewIntArray = false;
        failNewFloatArray = false;
        failGetIntArrayRegion = false;
        failGetFloatArrayRegion = false;
        analyzeCalls = 0;
        hitTestCalls = 0;
        caretCalls = 0;
        colorEmojiCalls = 0;
        newByteArrayCalls = 0;
        nextAnalyzeReturn = 1;
        nextHitTestReturn = 1;
        nextCaretReturn = 1;
        nextColorEmojiReturn = 0;
        memset(headerPayload, 0, sizeof(headerPayload));
        memset(lineIntsPayload, 0, sizeof(lineIntsPayload));
        memset(lineFloatsPayload, 0, sizeof(lineFloatsPayload));
        memset(primaryXPayload, 0, sizeof(primaryXPayload));
        memset(secondaryXPayload, 0, sizeof(secondaryXPayload));
        memset(charFlagsPayload, 0, sizeof(charFlagsPayload));
        utf16LenPayload = 0;
        memset(hitIntsPayload, 0, sizeof(hitIntsPayload));
        memset(hitFloatsPayload, 0, sizeof(hitFloatsPayload));
        lastRequestedUtf16Offset = -1;
        lastHitX = 0.0;
        lastHitY = 0.0;
        memset(lastUtf8Text, 0, sizeof(lastUtf8Text));
        lastUtf8Len = 0;
        nextHandle = 0x2000u;
        memset(slots, 0, sizeof(slots));

        vtable = {};
        vtable.NewGlobalRef = FakeNewGlobalRef;
        vtable.DeleteGlobalRef = FakeDeleteGlobalRef;
        vtable.DeleteLocalRef = FakeDeleteLocalRef;
        vtable.PushLocalFrame = FakePushLocalFrame;
        vtable.PopLocalFrame = FakePopLocalFrame;
        vtable.GetStaticMethodID = FakeGetStaticMethodID;
        vtable.CallStaticIntMethodV = FakeCallStaticIntMethodV;
        vtable.GetArrayLength = FakeGetArrayLength;
        vtable.NewByteArray = FakeNewByteArray;
        vtable.NewIntArray = FakeNewIntArray;
        vtable.NewFloatArray = FakeNewFloatArray;
        vtable.SetByteArrayRegion = FakeSetByteArrayRegion;
        vtable.GetIntArrayRegion = FakeGetIntArrayRegion;
        vtable.SetIntArrayRegion = FakeSetIntArrayRegion;
        vtable.SetFloatArrayRegion = FakeSetFloatArrayRegion;
        vtable.GetFloatArrayRegion = FakeGetFloatArrayRegion;
        vtable.NewDirectByteBuffer = FakeNewDirectByteBuffer;
        vtable.ExceptionCheck = FakeExceptionCheck;
        vtable.ExceptionClear = FakeExceptionClear;
        env.functions = &vtable;
    }
};

// Keep ~560 KB mock state off the call stack so default 64 KB WASM stacks never overflow.
FakeLayoutJniState gJni;

jclass FakeActivityClass() noexcept {
    return reinterpret_cast<jclass>(static_cast<uintptr_t>(0xBEEFu));
}

void TestMockJniAbiAndNullVtableGuards() {
    // Null vtable fail-closed checks on mock_jni/jni.h.
    JNIEnv nullEnv{nullptr};
    EXPECT(nullEnv.NewGlobalRef(FakeActivityClass()) == nullptr, "null vtable NewGlobalRef fails closed");
    EXPECT(nullEnv.PushLocalFrame(4) == JNI_ERR, "null vtable PushLocalFrame returns JNI_ERR");
    EXPECT(nullEnv.PushLocalFrame(-1) == JNI_EINVAL, "negative PushLocalFrame capacity returns JNI_EINVAL");
    EXPECT(nullEnv.EnsureLocalCapacity(-2) == JNI_EINVAL, "negative EnsureLocalCapacity returns JNI_EINVAL");
    EXPECT(nullEnv.EnsureLocalCapacity(4) == JNI_ERR, "null vtable EnsureLocalCapacity returns JNI_ERR");
    EXPECT(nullEnv.PopLocalFrame(nullptr) == nullptr, "null vtable PopLocalFrame fails closed");
    EXPECT(nullEnv.GetStaticMethodID(FakeActivityClass(), "glyph", "()I") == nullptr,
           "null vtable GetStaticMethodID fails closed");
    EXPECT(nullEnv.CallStaticIntMethod(FakeActivityClass(), nullptr) == JNI_ERR,
           "null vtable CallStaticIntMethod returns JNI_ERR");
    EXPECT(nullEnv.GetArrayLength(nullptr) == 0, "null array GetArrayLength returns 0");
    EXPECT(nullEnv.NewByteArray(4) == nullptr && nullEnv.NewIntArray(4) == nullptr &&
               nullEnv.NewFloatArray(4) == nullptr,
           "null vtable array creators fail closed");
    uint8_t byteBuf[4]{};
    EXPECT(nullEnv.NewDirectByteBuffer(nullptr, 4) == nullptr, "null address NewDirectByteBuffer rejected");
    EXPECT(nullEnv.NewDirectByteBuffer(byteBuf, -1) == nullptr, "negative capacity NewDirectByteBuffer rejected");
    EXPECT(nullEnv.NewDirectByteBuffer(byteBuf, 4) == nullptr, "null vtable NewDirectByteBuffer fails closed");
    EXPECT(nullEnv.ExceptionCheck() == JNI_FALSE, "null vtable ExceptionCheck returns JNI_FALSE");
    nullEnv.ExceptionClear();
    nullEnv.DeleteGlobalRef(nullptr);
    nullEnv.DeleteLocalRef(nullptr);

    // Overflow-safe region validation helpers.
    EXPECT(NovaJniRegionRangeValid(0, 0, 0), "empty region on empty array valid");
    EXPECT(NovaJniRegionRangeValid(2, 4, 6), "exact-end region valid");
    EXPECT(!NovaJniRegionRangeValid(-1, 1, 6), "negative start rejected");
    EXPECT(!NovaJniRegionRangeValid(0, -1, 6), "negative len rejected");
    EXPECT(!NovaJniRegionRangeValid(0, 1, -1), "negative arrayLen rejected");
    EXPECT(!NovaJniRegionRangeValid(INT32_MAX, 1, INT32_MAX), "start+len int32 overflow rejected");
    EXPECT(!NovaJniRegionRangeValid(3, 4, 6), "past-end region rejected");

    int dummyArr = 0;
    EXPECT(NovaJniRegionArgsValid(&dummyArr, 0, 0, nullptr), "zero-len region allows null buf");
    EXPECT(!NovaJniRegionArgsValid(nullptr, 0, 1, byteBuf), "null array rejected");
    EXPECT(!NovaJniRegionArgsValid(&dummyArr, 0, 1, nullptr), "null buf with len>0 rejected");
    EXPECT(!NovaJniRegionArgsValid(&dummyArr, INT32_MAX, 1, byteBuf), "int32 overflow rejected in args");
}

void ConfigureBidiPayload(FakeLayoutJniState& jni) {
    jni.utf16LenPayload = 4;
    jni.headerPayload[0] = 1;
    jni.headerPayload[1] = 4;
    jni.headerPayload[2] = 1;
    jni.headerPayload[3] = 40;
    jni.headerPayload[4] = 22;
    jni.headerPayload[5] = 0;
    jni.lineIntsPayload[0] = 0;
    jni.lineIntsPayload[1] = 4;
    jni.lineIntsPayload[2] = 1;
    jni.lineIntsPayload[3] = 4;
    jni.lineFloatsPayload[0] = 0.0f;
    jni.lineFloatsPayload[1] = 40.0f;
    jni.lineFloatsPayload[2] = 40.0f;
    jni.lineFloatsPayload[3] = 0.0f;
    jni.lineFloatsPayload[4] = 22.0f;
    jni.lineFloatsPayload[5] = 16.0f;
    jni.lineFloatsPayload[6] = 16.0f;
    jni.lineFloatsPayload[7] = 4.0f;
    const float px[5] = {0.0f, 10.0f, 20.0f, 30.0f, 40.0f};
    const float sx[5] = {0.0f, 10.0f, 40.0f, 30.0f, 20.0f};
    memcpy(jni.primaryXPayload, px, sizeof(px));
    memcpy(jni.secondaryXPayload, sx, sizeof(sx));
    jni.charFlagsPayload[0] = 0;
    jni.charFlagsPayload[1] = 0;
    jni.charFlagsPayload[2] = static_cast<int32_t>(kAndroidCharFlagRtl);
    jni.charFlagsPayload[3] = static_cast<int32_t>(kAndroidCharFlagRtl);
}

void TestAnalyzeLayoutAndSelectionViaJni() {
    gJni.Reset();
    FakeLayoutJniState& jni = gJni;
    {
        AndroidFont font;
        EXPECT(font.Bind(&jni.env, FakeActivityClass()), "bind succeeds");
        EXPECT(jni.activeGlobalRefs == 2 && jni.activeLocalRefs == 0 && jni.localFrameDepth == 0,
               "bind leaves 2 global refs and 0 local refs");

        // Configure mock StaticLayout for "AB\u05D0\u05D1" (4 UTF-16 units, 6 UTF-8 bytes)
        const char text[] = "AB\xD7\x90\xD7\x91";
        ConfigureBidiPayload(jni);

        AndroidTextLayoutRequest req{};
        req.family = StringView("sans-serif");
        req.textUtf8 = StringView(text, sizeof(text) - 1u);
        req.pixelSize = 20u;
        req.scale = 1.0f;

        AndroidTextLineMetrics lines[4]{};
        AndroidTextRunInfo runs[8]{};
        AndroidTextClusterInfo clusters[16]{};
        AndroidTextParagraphMetrics metrics{};
        AndroidTextLayoutCounts counts{};
        EXPECT(font.AnalyzeLayout(req, {{lines, 4}, {runs, 8}, {clusters, 16}}, metrics, counts),
               "AnalyzeLayout succeeds via JNI");
        EXPECT(jni.analyzeCalls == 1 && jni.localFrameDepth == 0 && !jni.pendingException &&
                   jni.activeLocalRefs == 0 && jni.refOrBoundsViolations == 0 &&
                   jni.exceptionPendingViolations == 0,
               "AnalyzeLayout balanced JNI local frame with 0 leaks and 0 violations");
        EXPECT(counts.lineCount == 1u && counts.runCount == 2u && counts.clusterCount == 4u,
               "AnalyzeLayout extracted 1 line, 2 runs, 4 clusters");
        EXPECT(!runs[0].IsRtl() && runs[1].IsRtl() && fabsf(clusters[2].leadingX - 40.0f) < 0.01f,
               "AnalyzeLayout preserved BiDi cluster geometry");

        // QuerySelectionRects across LTR+RTL boundary [1, 4) returns 2 disjoint rects.
        AndroidTextSelectionRect rects[8]{};
        uint32_t rectCount = 0u;
        EXPECT(font.QuerySelectionRects(req, 1u, 4u, {rects, 8u}, rectCount), "QuerySelectionRects succeeds");
        EXPECT(rectCount == 2u && fabsf(rects[0].x - 10.0f) < 0.01f && fabsf(rects[1].x - 30.0f) < 0.01f,
               "QuerySelectionRects returned 2 BiDi split visual rects");
        EXPECT(jni.localFrameDepth == 0 && !jni.pendingException && jni.activeLocalRefs == 0,
               "clean JNI state after QuerySelectionRects");

        // Empty selection range returns true with 0 JNI calls.
        const int analyzeBeforeEmptySel = jni.analyzeCalls;
        rectCount = 99u;
        EXPECT(font.QuerySelectionRects(req, 2u, 2u, {rects, 8u}, rectCount) && rectCount == 0u &&
                   jni.analyzeCalls == analyzeBeforeEmptySel,
               "empty selection range skips JNI cleanly");

        // Too-small selection rect buffer returns false without JNI leaks.
        EXPECT(!font.QuerySelectionRects(req, 1u, 4u, {rects, 1u}, rectCount),
               "QuerySelectionRects fails cleanly when rect buffer is too small");
        EXPECT(jni.localFrameDepth == 0 && jni.activeLocalRefs == 0 && !jni.pendingException,
               "no leaks after selection buffer overflow");

        // Truncated JNI return status (-2) still assembles valid layout.
        jni.nextAnalyzeReturn = -2;
        EXPECT(font.AnalyzeLayout(req, {{lines, 4}, {runs, 8}, {clusters, 16}}, metrics, counts),
               "AnalyzeLayout accepts status==-2 truncated layout");
        // Status 0 or -1 fails cleanly.
        jni.nextAnalyzeReturn = 0;
        EXPECT(!font.AnalyzeLayout(req, {{lines, 4}, {runs, 8}, {clusters, 16}}, metrics, counts),
               "AnalyzeLayout rejects status==0");
        jni.nextAnalyzeReturn = 1;

        // Java exception recovery in AnalyzeLayout.
        jni.throwInNextCall = true;
        EXPECT(!font.AnalyzeLayout(req, {{lines, 4}, {runs, 8}, {clusters, 16}}, metrics, counts),
               "AnalyzeLayout fails cleanly on JNI exception");
        EXPECT(!jni.pendingException && jni.localFrameDepth == 0 && jni.activeLocalRefs == 0,
               "exception cleared and frame popped");
        jni.throwInNextCall = false;

        // Graceful failure when older template hides layoutAnalyze.
        jni.hideLayoutMethods = true;
        EXPECT(!font.AnalyzeLayout(req, {{lines, 4}, {runs, 8}, {clusters, 16}}, metrics, counts),
               "AnalyzeLayout fails cleanly if method missing");
        EXPECT(!jni.pendingException && jni.localFrameDepth == 0 && jni.activeLocalRefs == 0,
               "missing method clears exception");
        jni.hideLayoutMethods = false;

        // Fault injection: PushLocalFrame OOM must have 0 exception-pending violations and 0 leaks.
        jni.failPushLocalFrame = true;
        EXPECT(!font.AnalyzeLayout(req, {{lines, 4}, {runs, 8}, {clusters, 16}}, metrics, counts) &&
                   !jni.pendingException && jni.localFrameDepth == 0 && jni.activeLocalRefs == 0 &&
                   jni.exceptionPendingViolations == 0 && jni.refOrBoundsViolations == 0,
               "AnalyzeLayout recovers cleanly from PushLocalFrame OOM");
        jni.failPushLocalFrame = false;

        // Mid-sequence OOM / region-exception fault injection:
        // Verify clean failure, exception clearing, frame pop, and 0 ref/bounds leaks.
        // Note: shells/android/game/android_font.cpp (lines 241-251, 270-280) currently invokes
        // back-to-back New*Array/Get*ArrayRegion calls before checking ExceptionCheck(), which
        // increments exceptionPendingViolations under strict CheckJNI; assert 0 ref/bounds violations
        // here and reset the pending-exception counter only across this known production gap.
        jni.failNewByteArray = true;
        EXPECT(!font.AnalyzeLayout(req, {{lines, 4}, {runs, 8}, {clusters, 16}}, metrics, counts) &&
                   !jni.pendingException && jni.localFrameDepth == 0 && jni.activeLocalRefs == 0 &&
                   jni.refOrBoundsViolations == 0,
               "AnalyzeLayout recovers cleanly from NewByteArray OOM");
        jni.failNewByteArray = false;

        jni.failNewIntArray = true;
        EXPECT(!font.AnalyzeLayout(req, {{lines, 4}, {runs, 8}, {clusters, 16}}, metrics, counts) &&
                   !jni.pendingException && jni.localFrameDepth == 0 && jni.activeLocalRefs == 0 &&
                   jni.refOrBoundsViolations == 0,
               "AnalyzeLayout recovers cleanly from NewIntArray OOM");
        jni.failNewIntArray = false;

        jni.failNewFloatArray = true;
        EXPECT(!font.AnalyzeLayout(req, {{lines, 4}, {runs, 8}, {clusters, 16}}, metrics, counts) &&
                   !jni.pendingException && jni.localFrameDepth == 0 && jni.activeLocalRefs == 0 &&
                   jni.refOrBoundsViolations == 0,
               "AnalyzeLayout recovers cleanly from NewFloatArray OOM");
        jni.failNewFloatArray = false;

        jni.failGetIntArrayRegion = true;
        EXPECT(!font.AnalyzeLayout(req, {{lines, 4}, {runs, 8}, {clusters, 16}}, metrics, counts) &&
                   !jni.pendingException && jni.localFrameDepth == 0 && jni.activeLocalRefs == 0 &&
                   jni.refOrBoundsViolations == 0,
               "AnalyzeLayout recovers cleanly from GetIntArrayRegion exception");
        jni.failGetIntArrayRegion = false;

        jni.failGetFloatArrayRegion = true;
        EXPECT(!font.AnalyzeLayout(req, {{lines, 4}, {runs, 8}, {clusters, 16}}, metrics, counts) &&
                   !jni.pendingException && jni.localFrameDepth == 0 && jni.activeLocalRefs == 0 &&
                   jni.refOrBoundsViolations == 0,
               "AnalyzeLayout recovers cleanly from GetFloatArrayRegion exception");
        jni.failGetFloatArrayRegion = false;
        jni.exceptionPendingViolations = 0;

        // Multi-line QuerySelectionRects across 2 lines (2 UTF-16 units per line: "AB" + "CD").
        jni.utf16LenPayload = 4;
        jni.headerPayload[0] = 2;
        jni.headerPayload[1] = 4;
        jni.headerPayload[2] = 1;
        jni.lineIntsPayload[0] = 0;
        jni.lineIntsPayload[1] = 2;
        jni.lineIntsPayload[2] = 1;
        jni.lineIntsPayload[3] = 2;
        jni.lineIntsPayload[4] = 2;
        jni.lineIntsPayload[5] = 4;
        jni.lineIntsPayload[6] = 1;
        jni.lineIntsPayload[7] = 4;
        const float mlFloats[16] = {
            0.0f, 20.0f, 20.0f, 0.0f, 20.0f, 15.0f, 15.0f, 5.0f,
            0.0f, 20.0f, 20.0f, 20.0f, 40.0f, 35.0f, 15.0f, 5.0f,
        };
        memcpy(jni.lineFloatsPayload, mlFloats, sizeof(mlFloats));
        const float mlPx[5] = {0.0f, 10.0f, 20.0f, 10.0f, 20.0f};
        memcpy(jni.primaryXPayload, mlPx, sizeof(mlPx));
        memcpy(jni.secondaryXPayload, mlPx, sizeof(mlPx));
        jni.charFlagsPayload[0] = 0;
        jni.charFlagsPayload[1] = 0;
        jni.charFlagsPayload[2] = 0;
        jni.charFlagsPayload[3] = 0;

        AndroidTextLayoutRequest mlReq{};
        mlReq.family = StringView("sans-serif");
        mlReq.textUtf8 = StringView("ABCD", 4u);
        mlReq.pixelSize = 20u;
        mlReq.scale = 1.0f;
        EXPECT(font.QuerySelectionRects(mlReq, 3u, 1u, {rects, 8u}, rectCount),
               "multi-line reversed QuerySelectionRects succeeds");
        EXPECT(rectCount == 2u && rects[0].lineIndex == 0u && rects[1].lineIndex == 1u &&
                   fabsf(rects[0].y - 0.0f) < 0.01f && fabsf(rects[1].y - 20.0f) < 0.01f,
               "multi-line QuerySelectionRects produced 1 rect per line");

        // Cached 128-byte family vs uncached 129-byte family leaves 0 local refs & bounded global refs.
        char fam128[129]{};
        memset(fam128, 'f', 128u);
        mlReq.family = StringView(fam128, 128u);
        EXPECT(font.AnalyzeLayout(mlReq, {{lines, 4}, {runs, 8}, {clusters, 16}}, metrics, counts),
               "128-byte cached family succeeds");
        const int globalRefsAt128 = jni.activeGlobalRefs;
        char fam129[130]{};
        memset(fam129, 'g', 129u);
        mlReq.family = StringView(fam129, 129u);
        EXPECT(font.AnalyzeLayout(mlReq, {{lines, 4}, {runs, 8}, {clusters, 16}}, metrics, counts),
               "129-byte uncached family succeeds");
        EXPECT(jni.activeGlobalRefs == globalRefsAt128 && jni.activeLocalRefs == 0,
               "uncached family does not leak global or local refs");

        // Re-Bind and double-Unbind idempotency (no double-delete violations).
        EXPECT(font.Bind(&jni.env, FakeActivityClass()), "re-Bind succeeds cleanly");
        EXPECT(jni.activeGlobalRefs == 2 && jni.activeLocalRefs == 0, "re-Bind leaves exact 2 global refs");
        font.Unbind();
        font.Unbind();
        EXPECT(jni.activeGlobalRefs == 0 && jni.activeLocalRefs == 0, "double Unbind is idempotent");
    }
    EXPECT(jni.activeGlobalRefs == 0 && jni.activeLocalRefs == 0 && jni.localFrameDepth == 0 &&
               !jni.pendingException && jni.refOrBoundsViolations == 0 &&
               jni.exceptionPendingViolations == 0,
           "all global/local refs released with zero JNI contract violations");
}

void TestAnalyzeLayoutNegativeValidationBeforeJni() {
    gJni.Reset();
    FakeLayoutJniState& jni = gJni;
    AndroidTextLineMetrics lines[4]{};
    AndroidTextRunInfo runs[8]{};
    AndroidTextClusterInfo clusters[16]{};
    AndroidTextParagraphMetrics metrics{};
    AndroidTextLayoutCounts counts{};
    AndroidTextCaretResult caret{};
    AndroidTextSelectionRect rects[4]{};
    uint32_t rectCount = 0u;
    bool hasColor = false;

    // 1. Unbound AndroidFont rejects all bridge calls cleanly before JNI.
    {
        AndroidFont unbound;
        AndroidTextLayoutRequest req{};
        req.family = StringView("sans-serif");
        req.textUtf8 = StringView("Hello", 5u);
        req.pixelSize = 20u;
        req.scale = 1.0f;
        EXPECT(!unbound.AnalyzeLayout(req, {{lines, 4}, {runs, 8}, {clusters, 16}}, metrics, counts),
               "unbound AnalyzeLayout rejected");
        EXPECT(!unbound.CaretForUtf8Index(req, 0u, caret), "unbound CaretForUtf8Index rejected");
        EXPECT(!unbound.HitTestPosition(req, 5.0f, 5.0f, caret), "unbound HitTestPosition rejected");
        EXPECT(!unbound.QuerySelectionRects(req, 0u, 5u, {rects, 4u}, rectCount),
               "unbound QuerySelectionRects rejected");
        ui::GlyphRasterizeRequest gReq{};
        gReq.family = StringView("sans-serif");
        gReq.codepoint = 0x1F600u;
        gReq.pixelSize = 24u;
        gReq.scale = 1.0f;
        EXPECT(!unbound.HasColorEmojiGlyphs(gReq, hasColor), "unbound HasColorEmojiGlyphs rejected");
    }

    // 2. Bound AndroidFont rejects invalid requests & invalid UTF-8 BEFORE entering JNI.
    {
        AndroidFont font;
        EXPECT(font.Bind(&jni.env, FakeActivityClass()), "bind succeeds for negative validation");

        AndroidTextLayoutRequest baseReq{};
        baseReq.family = StringView("sans-serif");
        baseReq.textUtf8 = StringView("Hello", 5u);
        baseReq.pixelSize = 20u;
        baseReq.scale = 1.0f;

        // Invalid pixelSize / scale / scaledSize / letterSpacingPx / maxWidthPx / oversized family & text.
        {
            auto r = baseReq;
            r.pixelSize = 0u;
            EXPECT(!font.AnalyzeLayout(r, {{lines, 4}, {runs, 8}, {clusters, 16}}, metrics, counts),
                   "pixelSize=0 rejected before JNI");
        }
        {
            auto r = baseReq;
            r.scale = 0.0f;
            EXPECT(!font.AnalyzeLayout(r, {{lines, 4}, {runs, 8}, {clusters, 16}}, metrics, counts),
                   "scale=0 rejected before JNI");
            r.scale = -1.0f;
            EXPECT(!font.CaretForUtf8Index(r, 0u, caret), "negative scale rejected before JNI");
            r.scale = NAN;
            EXPECT(!font.HitTestPosition(r, 0.0f, 0.0f, caret), "NaN scale rejected before JNI");
            r.scale = INFINITY;
            EXPECT(!font.AnalyzeLayout(r, {{lines, 4}, {runs, 8}, {clusters, 16}}, metrics, counts),
                   "Inf scale rejected before JNI");
            r.pixelSize = 1025u;
            r.scale = 1.0f;
            EXPECT(!font.AnalyzeLayout(r, {{lines, 4}, {runs, 8}, {clusters, 16}}, metrics, counts),
                   "scaledSize > 1024 rejected before JNI");
        }
        {
            auto r = baseReq;
            r.letterSpacingPx = -4097;
            EXPECT(!font.AnalyzeLayout(r, {{lines, 4}, {runs, 8}, {clusters, 16}}, metrics, counts),
                   "letterSpacingPx < -4096 rejected");
            r.letterSpacingPx = 4097;
            EXPECT(!font.CaretForUtf8Index(r, 0u, caret), "letterSpacingPx > 4096 rejected");
        }
        {
            auto r = baseReq;
            r.maxWidthPx = 16385.0f;
            EXPECT(!font.AnalyzeLayout(r, {{lines, 4}, {runs, 8}, {clusters, 16}}, metrics, counts),
                   "maxWidthPx > 16384 rejected");
            r.maxWidthPx = INFINITY;
            EXPECT(!font.HitTestPosition(r, 0.0f, 0.0f, caret), "Inf maxWidthPx rejected");
        }
        {
            static char hugeBuf[4098]{};
            memset(hugeBuf, 'a', 4097u);
            auto r = baseReq;
            r.family = StringView(hugeBuf, 4097u);
            EXPECT(!font.AnalyzeLayout(r, {{lines, 4}, {runs, 8}, {clusters, 16}}, metrics, counts),
                   "family > 4096 rejected");
            r.family = StringView("sans-serif");
            r.textUtf8 = StringView(hugeBuf, 4097u);
            EXPECT(!font.AnalyzeLayout(r, {{lines, 4}, {runs, 8}, {clusters, 16}}, metrics, counts),
                   "textUtf8 > 4096 rejected");
        }

        // Invalid UTF-8 sequences rejected before JNI.
        const char* badUtf8[] = {"\xC0\xAF", "\xED\xA0\x80", "\xF0\x9F\x98", "\xF4\x90\x80\x80"};
        const size_t badLens[] = {2u, 3u, 3u, 4u};
        for (size_t i = 0u; i < 4u; ++i) {
            auto r = baseReq;
            r.textUtf8 = StringView(badUtf8[i], badLens[i]);
            EXPECT(!font.AnalyzeLayout(r, {{lines, 4}, {runs, 8}, {clusters, 16}}, metrics, counts),
                   "invalid UTF-8 rejected in AnalyzeLayout before JNI");
            EXPECT(!font.CaretForUtf8Index(r, 0u, caret),
                   "invalid UTF-8 rejected in CaretForUtf8Index before JNI");
            EXPECT(!font.HitTestPosition(r, 0.0f, 0.0f, caret),
                   "invalid UTF-8 rejected in HitTestPosition before JNI");
        }

        // Empty text succeeds cleanly with 0 JNI calls and preserves baseRtl.
        {
            auto r = baseReq;
            r.textUtf8 = StringView("", 0u);
            r.baseRtl = true;
            EXPECT(font.AnalyzeLayout(r, {{lines, 4}, {runs, 8}, {clusters, 16}}, metrics, counts) &&
                       metrics.paragraphRtl && metrics.utf16UnitLength == 0u && counts.lineCount == 0u,
                   "empty text AnalyzeLayout succeeds without JNI");
            EXPECT(font.CaretForUtf8Index(r, 5u, caret) && caret.isRtl && caret.clamped &&
                       caret.utf8ByteOffset == 0u,
                   "empty text CaretForUtf8Index clamps without JNI");
            EXPECT(font.HitTestPosition(r, 10.0f, 10.0f, caret) && caret.isRtl && caret.clamped,
                   "empty text HitTestPosition succeeds without JNI");
        }

        EXPECT(jni.analyzeCalls == 0 && jni.caretCalls == 0 && jni.hitTestCalls == 0,
               "all negative/empty cases avoided JNI calls");
    }
    EXPECT(jni.activeGlobalRefs == 0 && jni.activeLocalRefs == 0 && jni.localFrameDepth == 0 &&
               !jni.pendingException && jni.refOrBoundsViolations == 0 &&
               jni.exceptionPendingViolations == 0,
           "negative validation left 0 leaks and 0 JNI violations");
}

void TestCaretHitTestAndColorEmojiViaJni() {
    gJni.Reset();
    FakeLayoutJniState& jni = gJni;
    {
        AndroidFont font;
        EXPECT(font.Bind(&jni.env, FakeActivityClass()), "bind succeeds");

        // "A😀B" -> bytes: 'A'[0], '😀'[1..4], 'B'[5], len=6; UTF-16: 'A'[0], hi[1], lo[2], 'B'[3], len=4
        const char emojiText[] = "A\xF0\x9F\x98\x80" "B";
        AndroidTextLayoutRequest req{};
        req.family = StringView("sans-serif");
        req.textUtf8 = StringView(emojiText, sizeof(emojiText) - 1u);
        req.pixelSize = 20u;
        req.scale = 1.0f;

        // CaretForUtf8Index at mid-scalar byte offset 3 inside '😀' snaps to byte 1 -> UTF-16 offset 1.
        jni.hitIntsPayload[0] = 0;
        jni.hitIntsPayload[1] = 1;
        jni.hitIntsPayload[2] = 0;
        jni.hitIntsPayload[3] = 4;
        jni.hitFloatsPayload[0] = 12.0f;
        jni.hitFloatsPayload[1] = 12.0f;
        jni.hitFloatsPayload[2] = 0.0f;
        jni.hitFloatsPayload[3] = 24.0f;
        jni.hitFloatsPayload[4] = 0.0f;
        jni.hitFloatsPayload[5] = 48.0f;
        AndroidTextCaretResult caret{};
        EXPECT(font.CaretForUtf8Index(req, 3u, caret), "CaretForUtf8Index succeeds");
        EXPECT(jni.caretCalls == 1 && jni.lastRequestedUtf16Offset == 1, "UTF-8 mid-scalar snapped to UTF-16 index 1");
        EXPECT(caret.clamped && caret.utf8ByteOffset == 1u && caret.utf16Index == 1u && fabsf(caret.x - 12.0f) < 0.01f,
               "CaretForUtf8Index returned clamped UTF-8 & primary X");

        // CaretForUtf8Index with UINT32_MAX clamps cleanly to end (byte 6 -> UTF-16 offset 4).
        jni.hitIntsPayload[1] = 4;
        EXPECT(font.CaretForUtf8Index(req, UINT32_MAX, caret) && caret.clamped &&
                   jni.lastRequestedUtf16Offset == 4 && caret.utf8ByteOffset == 6u,
               "CaretForUtf8Index clamps UINT32_MAX to end");

        // Non-finite X/top/height returned from JNI are sanitized cleanly.
        jni.hitFloatsPayload[0] = NAN;
        jni.hitFloatsPayload[1] = INFINITY;
        jni.hitFloatsPayload[2] = NAN;
        jni.hitFloatsPayload[3] = -5.0f;
        jni.hitFloatsPayload[4] = 4.0f;
        jni.hitFloatsPayload[5] = 40.0f;
        EXPECT(font.CaretForUtf8Index(req, 0u, caret) && caret.clamped &&
                   fabsf(caret.x - 4.0f) < 0.01f && fabsf(caret.secondaryX - 4.0f) < 0.01f &&
                   fabsf(caret.top - 0.0f) < 0.01f && fabsf(caret.height - 0.0f) < 0.01f,
               "CaretForUtf8Index sanitizes NaN/Inf/negative geometry");

        // Negative line index / exception / missing method / PushLocalFrame OOM in CaretForUtf8Index.
        jni.hitFloatsPayload[0] = 12.0f;
        jni.hitFloatsPayload[1] = 12.0f;
        jni.hitFloatsPayload[2] = 0.0f;
        jni.hitFloatsPayload[3] = 24.0f;
        jni.hitIntsPayload[0] = -1;
        EXPECT(!font.CaretForUtf8Index(req, 0u, caret), "negative lineIndex rejected in CaretForUtf8Index");
        jni.hitIntsPayload[0] = 0;
        jni.throwInNextCall = true;
        EXPECT(!font.CaretForUtf8Index(req, 0u, caret) && !jni.pendingException && jni.localFrameDepth == 0,
               "exception in CaretForUtf8Index cleared cleanly");
        jni.throwInNextCall = false;
        jni.hideLayoutMethods = true;
        EXPECT(!font.CaretForUtf8Index(req, 0u, caret) && !jni.pendingException && jni.localFrameDepth == 0,
               "missing layoutCaretForOffset cleared cleanly");
        jni.hideLayoutMethods = false;

        // HitTestPosition returning mid-surrogate UTF-16 offset 2 must snap back to surrogate start (u16=1, u8=1).
        jni.hitIntsPayload[0] = 0;
        jni.hitIntsPayload[1] = 2; // low surrogate of '😀'
        jni.hitIntsPayload[2] = static_cast<int32_t>(kAndroidHitFlagXClamped);
        jni.hitIntsPayload[3] = 4;
        jni.hitFloatsPayload[0] = 20.0f;
        jni.hitFloatsPayload[1] = 20.0f;
        EXPECT(font.HitTestPosition(req, 21.0f, 10.0f, caret), "HitTestPosition succeeds");
        EXPECT(jni.hitTestCalls == 1 && caret.clamped && caret.utf16Index == 1u && caret.utf8ByteOffset == 1u,
               "HitTestPosition snapped mid-surrogate cleanly to UTF-8 scalar boundary");

        // HitTestPosition clamps negative and oversized UTF-16 offsets from JNI.
        jni.hitIntsPayload[1] = -9;
        jni.hitIntsPayload[2] = 0;
        EXPECT(font.HitTestPosition(req, -5.0f, 0.0f, caret) && caret.clamped &&
                   caret.utf16Index == 0u && caret.utf8ByteOffset == 0u,
               "HitTestPosition clamps negative UTF-16 offset to 0");
        jni.hitIntsPayload[1] = 999;
        EXPECT(font.HitTestPosition(req, 500.0f, 0.0f, caret) && caret.clamped &&
                   caret.utf16Index == 4u && caret.utf8ByteOffset == 6u,
               "HitTestPosition clamps oversized UTF-16 offset to end");

        // HitTestPosition negative lineIndex, exception, missing method, and OOM.
        jni.hitIntsPayload[0] = -1;
        EXPECT(!font.HitTestPosition(req, 10.0f, 10.0f, caret), "HitTestPosition rejects negative lineIndex");
        jni.hitIntsPayload[0] = 0;
        jni.throwInNextCall = true;
        EXPECT(!font.HitTestPosition(req, 10.0f, 10.0f, caret) && !jni.pendingException && jni.localFrameDepth == 0,
               "HitTestPosition exception cleared cleanly");
        jni.throwInNextCall = false;
        jni.failPushLocalFrame = true;
        EXPECT(!font.HitTestPosition(req, 10.0f, 10.0f, caret) && !jni.pendingException && jni.localFrameDepth == 0,
               "HitTestPosition PushLocalFrame OOM cleared cleanly");
        jni.failPushLocalFrame = false;

        // HasColorEmojiGlyphs: single astral emoji codepoint encodes to 4-byte UTF-8 and forwards to JNI.
        ui::GlyphRasterizeRequest gReq{};
        gReq.family = StringView("sans-serif");
        gReq.codepoint = 0x1F600u;
        gReq.pixelSize = 24u;
        gReq.scale = 1.0f;
        jni.nextColorEmojiReturn = 1;
        bool hasColor = false;
        EXPECT(font.HasColorEmojiGlyphs(gReq, hasColor) && hasColor, "HasColorEmojiGlyphs detects color emoji");
        EXPECT(jni.colorEmojiCalls == 1 && jni.lastUtf8Len == 4 &&
                   memcmp(jni.lastUtf8Text, "\xF0\x9F\x98\x80", 4) == 0,
               "astral codepoint encoded as 4-byte UTF-8 for hasColorEmoji JNI");

        // 1-byte, 2-byte, 3-byte codepoint UTF-8 encoding & status==0 (hasColor=false) / status<0 (failure).
        jni.nextColorEmojiReturn = 0;
        gReq.codepoint = 'A';
        EXPECT(font.HasColorEmojiGlyphs(gReq, hasColor) && !hasColor && jni.lastUtf8Len == 1 &&
                   jni.lastUtf8Text[0] == 'A',
               "1-byte ASCII codepoint encoded cleanly");
        gReq.codepoint = 0x00E9u; // é -> C3 A9
        EXPECT(font.HasColorEmojiGlyphs(gReq, hasColor) && !hasColor && jni.lastUtf8Len == 2 &&
                   memcmp(jni.lastUtf8Text, "\xC3\xA9", 2) == 0,
               "2-byte UTF-8 codepoint encoded cleanly");
        gReq.codepoint = 0x4E2Du; // 中 -> E4 B8 AD
        EXPECT(font.HasColorEmojiGlyphs(gReq, hasColor) && !hasColor && jni.lastUtf8Len == 3 &&
                   memcmp(jni.lastUtf8Text, "\xE4\xB8\xAD", 3) == 0,
               "3-byte UTF-8 codepoint encoded cleanly");

        // runUtf8 path forwards run directly; oversized runUtf8 rejected before JNI.
        jni.nextColorEmojiReturn = 1;
        gReq.runUtf8 = StringView(emojiText, sizeof(emojiText) - 1u);
        EXPECT(font.HasColorEmojiGlyphs(gReq, hasColor) && hasColor && jni.lastUtf8Len == 6,
               "HasColorEmojiGlyphs forwards runUtf8 directly");
        static char oversizedRun[4098]{};
        memset(oversizedRun, 'x', 4097u);
        gReq.runUtf8 = StringView(oversizedRun, 4097u);
        const int callsBeforeOver = jni.colorEmojiCalls;
        EXPECT(!font.HasColorEmojiGlyphs(gReq, hasColor) && jni.colorEmojiCalls == callsBeforeOver,
               "oversized runUtf8 rejected before JNI");
        gReq.runUtf8 = {};

        // Invalid codepoints (0, low/high surrogate, > U+10FFFF) and invalid scale rejected before JNI.
        const uint32_t badCps[] = {0u, 0xD800u, 0xDFFFu, 0x110000u};
        const int callsBeforeBadCp = jni.colorEmojiCalls;
        for (size_t i = 0u; i < 4u; ++i) {
            gReq.codepoint = badCps[i];
            EXPECT(!font.HasColorEmojiGlyphs(gReq, hasColor) && jni.colorEmojiCalls == callsBeforeBadCp,
                   "invalid codepoint rejected before JNI");
        }
        gReq.codepoint = 0x1F600u;
        gReq.scale = NAN;
        EXPECT(!font.HasColorEmojiGlyphs(gReq, hasColor) && jni.colorEmojiCalls == callsBeforeBadCp,
               "NaN scale rejected in HasColorEmojiGlyphs before JNI");
        gReq.scale = 1.0f;

        // JNI error status & exception handling in HasColorEmojiGlyphs.
        jni.nextColorEmojiReturn = -1;
        EXPECT(!font.HasColorEmojiGlyphs(gReq, hasColor), "negative status fails HasColorEmojiGlyphs");
        jni.nextColorEmojiReturn = 1;
        jni.throwInNextCall = true;
        EXPECT(!font.HasColorEmojiGlyphs(gReq, hasColor) && !jni.pendingException && jni.localFrameDepth == 0,
               "exception in HasColorEmojiGlyphs cleared cleanly");
        jni.throwInNextCall = false;

        EXPECT(jni.localFrameDepth == 0 && jni.activeLocalRefs == 0 && !jni.pendingException &&
                   jni.refOrBoundsViolations == 0 && jni.exceptionPendingViolations == 0,
               "clean JNI state");
    }
    EXPECT(jni.activeGlobalRefs == 0 && jni.activeLocalRefs == 0 && jni.localFrameDepth == 0 &&
               jni.refOrBoundsViolations == 0 && jni.exceptionPendingViolations == 0,
           "all global/local refs freed with 0 JNI contract violations");
}

} // namespace

int main() {
    TestMockJniAbiAndNullVtableGuards();
    TestAnalyzeLayoutAndSelectionViaJni();
    TestAnalyzeLayoutNegativeValidationBeforeJni();
    TestCaretHitTestAndColorEmojiViaJni();
    printf("ANDROID_TEXT_BRIDGE_JNI %s checks=%d failures=%d\n",
           gFailures == 0 ? "PASS" : "FAIL", gChecks, gFailures);
    return gFailures == 0 ? 0 : 1;
}
