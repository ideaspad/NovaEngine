#include "android_font.hpp"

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
    ++gChecks;
    if (!cond) {
        ++gFailures;
        fprintf(stderr, "FAIL line %d: %s\n", line, msg);
    }
}

#define EXPECT(cond, msg) Expect((cond), (msg), __LINE__)

struct FakeArraySlot {
    uintptr_t handle = 0;
    bool isInt = false;
    jsize length = 0;
    int32_t ints[1024]{};
    float floats[1024]{};
};

struct FakeLayoutJniState {
    JNINativeInterface_ vtable{};
    JNIEnv env{};

    int activeGlobalRefs = 0;
    int localFrameDepth = 0;
    bool pendingException = false;
    bool throwInNextCall = false;
    bool hideLayoutMethods = false;

    int analyzeCalls = 0;
    int hitTestCalls = 0;
    int caretCalls = 0;
    int colorEmojiCalls = 0;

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
    char lastUtf8Text[256]{};
    jsize lastUtf8Len = 0;

    uintptr_t nextHandle = 0x2000u;
    FakeArraySlot slots[32]{};
    int slotCount = 0;

    static FakeLayoutJniState* From(JNIEnv* e) noexcept {
        return reinterpret_cast<FakeLayoutJniState*>(reinterpret_cast<char*>(e) - offsetof(FakeLayoutJniState, env));
    }

    FakeArraySlot* FindSlot(void* handle) noexcept {
        const auto key = reinterpret_cast<uintptr_t>(handle);
        for (int i = 0; i < slotCount; ++i) {
            if (slots[i].handle == key) return &slots[i];
        }
        return nullptr;
    }

    FakeArraySlot* AllocSlot(bool isInt, jsize len) noexcept {
        if (slotCount >= 32) slotCount = 0;
        FakeArraySlot& slot = slots[slotCount++];
        slot = {};
        nextHandle += 8u;
        slot.handle = nextHandle;
        slot.isInt = isInt;
        slot.length = len;
        return &slot;
    }

    static jobject JNICALL FakeNewGlobalRef(JNIEnv* e, jobject obj) {
        auto* s = From(e);
        if (!obj) return nullptr;
        ++s->activeGlobalRefs;
        s->nextHandle += 8u;
        return reinterpret_cast<jobject>(s->nextHandle);
    }

    static void JNICALL FakeDeleteGlobalRef(JNIEnv* e, jobject ref) {
        auto* s = From(e);
        if (ref) --s->activeGlobalRefs;
    }

    static jint JNICALL FakePushLocalFrame(JNIEnv* e, jint) {
        ++From(e)->localFrameDepth;
        return JNI_OK;
    }

    static jobject JNICALL FakePopLocalFrame(JNIEnv* e, jobject result) {
        auto* s = From(e);
        --s->localFrameDepth;
        if (s->localFrameDepth == 0) {
            s->slotCount = 0;
        }
        return result;
    }

    static jmethodID JNICALL FakeGetStaticMethodID(JNIEnv* e, jclass, const char* name, const char* sig) {
        auto* s = From(e);
        if (!name || !sig) {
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

    static jbyteArray JNICALL FakeNewByteArray(JNIEnv* e, jsize len) {
        auto* s = From(e);
        s->nextHandle += 8u;
        s->lastUtf8Len = len;
        return reinterpret_cast<jbyteArray>(s->nextHandle);
    }

    static void JNICALL FakeSetByteArrayRegion(JNIEnv* e, jbyteArray, jsize start, jsize len, const jbyte* buf) {
        auto* s = From(e);
        if (start == 0 && len >= 0 && static_cast<size_t>(len) < sizeof(s->lastUtf8Text)) {
            if (len > 0) memcpy(s->lastUtf8Text, buf, static_cast<size_t>(len));
            s->lastUtf8Text[len] = '\0';
            s->lastUtf8Len = len;
        }
    }

    static jintArray JNICALL FakeNewIntArray(JNIEnv* e, jsize len) {
        auto* slot = From(e)->AllocSlot(true, len);
        return reinterpret_cast<jintArray>(slot->handle);
    }

    static jfloatArray JNICALL FakeNewFloatArray(JNIEnv* e, jsize len) {
        auto* slot = From(e)->AllocSlot(false, len);
        return reinterpret_cast<jfloatArray>(slot->handle);
    }

    static void JNICALL FakeGetIntArrayRegion(JNIEnv* e, jintArray arr, jsize start, jsize len, jint* buf) {
        auto* slot = From(e)->FindSlot(arr);
        if (!slot) return;
        for (jsize i = 0; i < len && (start + i) < 1024; ++i) buf[i] = slot->ints[start + i];
    }

    static void JNICALL FakeSetIntArrayRegion(JNIEnv* e, jintArray arr, jsize start, jsize len, const jint* buf) {
        auto* slot = From(e)->FindSlot(arr);
        if (!slot) return;
        for (jsize i = 0; i < len && (start + i) < 1024; ++i) slot->ints[start + i] = buf[i];
    }

    static void JNICALL FakeGetFloatArrayRegion(JNIEnv* e, jfloatArray arr, jsize start, jsize len, jfloat* buf) {
        auto* slot = From(e)->FindSlot(arr);
        if (!slot) return;
        for (jsize i = 0; i < len && (start + i) < 1024; ++i) buf[i] = slot->floats[start + i];
    }

    static void JNICALL FakeSetFloatArrayRegion(JNIEnv* e, jfloatArray arr, jsize start, jsize len,
                                                const jfloat* buf) {
        auto* slot = From(e)->FindSlot(arr);
        if (!slot) return;
        for (jsize i = 0; i < len && (start + i) < 1024; ++i) slot->floats[start + i] = buf[i];
    }

    static jobject JNICALL FakeNewDirectByteBuffer(JNIEnv* e, void*, jlong) {
        auto* s = From(e);
        s->nextHandle += 8u;
        return reinterpret_cast<jobject>(s->nextHandle);
    }

    static jint JNICALL FakeCallStaticIntMethodV(JNIEnv* e, jclass, jmethodID method, va_list args) {
        auto* s = From(e);
        const auto id = reinterpret_cast<uintptr_t>(method);
        if (s->throwInNextCall) {
            s->pendingException = true;
            return -1;
        }
        if (id == 0xCA10u) {
            ++s->analyzeCalls;
            (void)va_arg(args, jbyteArray); // name
            (void)va_arg(args, jbyteArray); // text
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

            if (auto* slot = s->FindSlot(headerArr)) memcpy(slot->ints, s->headerPayload, sizeof(s->headerPayload));
            if (auto* slot = s->FindSlot(lineIntsArr))
                memcpy(slot->ints, s->lineIntsPayload, sizeof(s->lineIntsPayload));
            if (auto* slot = s->FindSlot(lineFloatsArr))
                memcpy(slot->floats, s->lineFloatsPayload, sizeof(s->lineFloatsPayload));
            if (auto* slot = s->FindSlot(primaryArr))
                memcpy(slot->floats, s->primaryXPayload, static_cast<size_t>(s->utf16LenPayload + 1) * sizeof(float));
            if (auto* slot = s->FindSlot(secondaryArr))
                memcpy(slot->floats, s->secondaryXPayload,
                       static_cast<size_t>(s->utf16LenPayload + 1) * sizeof(float));
            if (auto* slot = s->FindSlot(flagsArr))
                memcpy(slot->ints, s->charFlagsPayload, static_cast<size_t>(s->utf16LenPayload) * sizeof(int32_t));
            return s->nextAnalyzeReturn;
        }
        if (id == 0xCA11u) {
            ++s->hitTestCalls;
            (void)va_arg(args, jbyteArray);
            (void)va_arg(args, jbyteArray);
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
            if (auto* slot = s->FindSlot(intsArr)) memcpy(slot->ints, s->hitIntsPayload, sizeof(s->hitIntsPayload));
            if (auto* slot = s->FindSlot(floatsArr))
                memcpy(slot->floats, s->hitFloatsPayload, sizeof(s->hitFloatsPayload));
            return s->nextHitTestReturn;
        }
        if (id == 0xCA12u) {
            ++s->caretCalls;
            (void)va_arg(args, jbyteArray);
            (void)va_arg(args, jbyteArray);
            (void)va_arg(args, jint);
            (void)va_arg(args, double);
            (void)va_arg(args, jint);
            (void)va_arg(args, jint);
            (void)va_arg(args, double);
            (void)va_arg(args, jint);
            s->lastRequestedUtf16Offset = va_arg(args, jint);
            auto intsArr = va_arg(args, jintArray);
            auto floatsArr = va_arg(args, jfloatArray);
            if (auto* slot = s->FindSlot(intsArr)) memcpy(slot->ints, s->hitIntsPayload, sizeof(s->hitIntsPayload));
            if (auto* slot = s->FindSlot(floatsArr))
                memcpy(slot->floats, s->hitFloatsPayload, sizeof(s->hitFloatsPayload));
            return s->nextCaretReturn;
        }
        if (id == 0xCA13u) {
            ++s->colorEmojiCalls;
            (void)va_arg(args, jbyteArray);
            (void)va_arg(args, jbyteArray);
            (void)va_arg(args, double);
            (void)va_arg(args, jint);
            (void)va_arg(args, jint);
            return s->nextColorEmojiReturn;
        }
        return -1;
    }

    static jboolean JNICALL FakeExceptionCheck(JNIEnv* e) {
        return From(e)->pendingException ? JNI_TRUE : JNI_FALSE;
    }
    static void JNICALL FakeExceptionClear(JNIEnv* e) { From(e)->pendingException = false; }

    FakeLayoutJniState() {
        vtable.NewGlobalRef = FakeNewGlobalRef;
        vtable.DeleteGlobalRef = FakeDeleteGlobalRef;
        vtable.PushLocalFrame = FakePushLocalFrame;
        vtable.PopLocalFrame = FakePopLocalFrame;
        vtable.GetStaticMethodID = FakeGetStaticMethodID;
        vtable.CallStaticIntMethodV = FakeCallStaticIntMethodV;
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

jclass FakeActivityClass() noexcept {
    return reinterpret_cast<jclass>(static_cast<uintptr_t>(0xBEEFu));
}

void TestAnalyzeLayoutAndSelectionViaJni() {
    FakeLayoutJniState jni;
    {
        AndroidFont font;
        EXPECT(font.Bind(&jni.env, FakeActivityClass()), "bind succeeds");

        // Configure mock StaticLayout for "AB\u05D0\u05D1" (4 UTF-16 units, 6 UTF-8 bytes)
        const char text[] = "AB\xD7\x90\xD7\x91";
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
        EXPECT(jni.analyzeCalls == 1 && jni.localFrameDepth == 0 && !jni.pendingException,
               "AnalyzeLayout balanced JNI local frame");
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
        EXPECT(jni.localFrameDepth == 0 && !jni.pendingException, "clean JNI state after QuerySelectionRects");

        // Java exception recovery in AnalyzeLayout.
        jni.throwInNextCall = true;
        EXPECT(!font.AnalyzeLayout(req, {{lines, 4}, {runs, 8}, {clusters, 16}}, metrics, counts),
               "AnalyzeLayout fails cleanly on JNI exception");
        EXPECT(!jni.pendingException && jni.localFrameDepth == 0, "exception cleared and frame popped");
        jni.throwInNextCall = false;

        // Graceful failure when older template hides layoutAnalyze.
        jni.hideLayoutMethods = true;
        EXPECT(!font.AnalyzeLayout(req, {{lines, 4}, {runs, 8}, {clusters, 16}}, metrics, counts),
               "AnalyzeLayout fails cleanly if method missing");
        EXPECT(!jni.pendingException && jni.localFrameDepth == 0, "missing method clears exception");
        jni.hideLayoutMethods = false;
    }
    EXPECT(jni.activeGlobalRefs == 0, "all global refs released");
}

void TestCaretHitTestAndColorEmojiViaJni() {
    FakeLayoutJniState jni;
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

        // Invalid lone surrogate codepoint rejected before JNI.
        gReq.codepoint = 0xD800u;
        EXPECT(!font.HasColorEmojiGlyphs(gReq, hasColor) && jni.colorEmojiCalls == 1,
               "lone surrogate rejected before JNI");
        EXPECT(jni.localFrameDepth == 0 && !jni.pendingException, "clean JNI state");
    }
    EXPECT(jni.activeGlobalRefs == 0, "all global refs freed");
}

} // namespace

int main() {
    TestAnalyzeLayoutAndSelectionViaJni();
    TestCaretHitTestAndColorEmojiViaJni();
    printf("ANDROID_TEXT_BRIDGE_JNI %s checks=%d failures=%d\n",
           gFailures == 0 ? "PASS" : "FAIL", gChecks, gFailures);
    return gFailures == 0 ? 0 : 1;
}
