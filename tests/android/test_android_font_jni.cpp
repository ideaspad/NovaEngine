#include "android_font.hpp"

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

struct FakeJniState {
    JNINativeInterface_ vtable{};
    JNIEnv env{};

    int activeGlobalRefs = 0;
    int totalGlobalRefsCreated = 0;
    int totalGlobalRefsDeleted = 0;
    int localFrameDepth = 0;
    int maxLocalFrameDepth = 0;
    int newFloatArrayCalls = 0;
    int newByteArrayCalls = 0;
    int newDirectByteBufferCalls = 0;
    int callStaticIntMethodCalls = 0;
    int exceptionClears = 0;

    bool pendingException = false;
    bool failGetStaticMethodID = false;
    bool failNewFloatArray = false;
    bool failPushLocalFrame = false;
    bool throwInGlyph = false;
    jint nextGlyphReturn = 1;
    jfloat metricsToReturn[6] = {12.0f, 8.0f, 16.0f, 1.0f, 13.0f, 2.0f};

    char lastFamilyBytes[512]{};
    jsize lastFamilyLen = 0;
    jint lastCodepoint = 0;
    double lastSize = 0.0;
    void* lastBufferAddr = nullptr;

    uintptr_t nextHandle = 0x1000u;

    static FakeJniState* From(JNIEnv* e) noexcept {
        return reinterpret_cast<FakeJniState*>(reinterpret_cast<char*>(e) - offsetof(FakeJniState, env));
    }

    static jobject JNICALL FakeNewGlobalRef(JNIEnv* e, jobject obj) {
        auto* s = From(e);
        if (!obj) return nullptr;
        ++s->activeGlobalRefs;
        ++s->totalGlobalRefsCreated;
        s->nextHandle += 8u;
        return reinterpret_cast<jobject>(s->nextHandle);
    }

    static void JNICALL FakeDeleteGlobalRef(JNIEnv* e, jobject ref) {
        auto* s = From(e);
        if (ref) {
            --s->activeGlobalRefs;
            ++s->totalGlobalRefsDeleted;
        }
    }

    static jint JNICALL FakePushLocalFrame(JNIEnv* e, jint) {
        auto* s = From(e);
        if (s->failPushLocalFrame) {
            s->pendingException = true;
            return JNI_ENOMEM;
        }
        ++s->localFrameDepth;
        if (s->localFrameDepth > s->maxLocalFrameDepth) {
            s->maxLocalFrameDepth = s->localFrameDepth;
        }
        return JNI_OK;
    }

    static jobject JNICALL FakePopLocalFrame(JNIEnv* e, jobject result) {
        auto* s = From(e);
        --s->localFrameDepth;
        return result;
    }

    static jmethodID JNICALL FakeGetStaticMethodID(JNIEnv* e, jclass, const char* name, const char*) {
        auto* s = From(e);
        if (s->failGetStaticMethodID || !name || strcmp(name, "glyph") != 0) {
            s->pendingException = true;
            return nullptr;
        }
        return reinterpret_cast<jmethodID>(static_cast<uintptr_t>(0xCAFEu));
    }

    static jbyteArray JNICALL FakeNewByteArray(JNIEnv* e, jsize len) {
        auto* s = From(e);
        ++s->newByteArrayCalls;
        s->lastFamilyLen = len;
        if (len == 0) {
            s->lastFamilyBytes[0] = '\0';
        }
        s->nextHandle += 8u;
        return reinterpret_cast<jbyteArray>(s->nextHandle);
    }

    static void JNICALL FakeSetByteArrayRegion(JNIEnv* e, jbyteArray, jsize start, jsize len, const jbyte* buf) {
        auto* s = From(e);
        if (start == 0 && len >= 0 && static_cast<size_t>(len) < sizeof(s->lastFamilyBytes)) {
            if (len > 0) memcpy(s->lastFamilyBytes, buf, static_cast<size_t>(len));
            s->lastFamilyBytes[len] = '\0';
            s->lastFamilyLen = len;
        }
    }

    static jfloatArray JNICALL FakeNewFloatArray(JNIEnv* e, jsize) {
        auto* s = From(e);
        ++s->newFloatArrayCalls;
        if (s->failNewFloatArray) {
            s->pendingException = true;
            return nullptr;
        }
        s->nextHandle += 8u;
        return reinterpret_cast<jfloatArray>(s->nextHandle);
    }

    static void JNICALL FakeGetFloatArrayRegion(JNIEnv* e, jfloatArray, jsize start, jsize len, jfloat* buf) {
        auto* s = From(e);
        for (jsize i = 0; i < len && (start + i) < 6; ++i) {
            buf[i] = s->metricsToReturn[start + i];
        }
    }

    static jobject JNICALL FakeNewDirectByteBuffer(JNIEnv* e, void* address, jlong) {
        auto* s = From(e);
        ++s->newDirectByteBufferCalls;
        s->lastBufferAddr = address;
        s->nextHandle += 8u;
        return reinterpret_cast<jobject>(s->nextHandle);
    }

    static jint JNICALL FakeCallStaticIntMethodV(JNIEnv* e, jclass, jmethodID, va_list args) {
        auto* s = From(e);
        ++s->callStaticIntMethodCalls;
        (void)va_arg(args, jbyteArray);
        s->lastCodepoint = va_arg(args, jint);
        s->lastSize = va_arg(args, double);
        (void)va_arg(args, jint);
        (void)va_arg(args, jint);
        jobject buf = va_arg(args, jobject);
        (void)va_arg(args, jfloatArray);
        if (!buf) {
            s->lastBufferAddr = nullptr;
        }
        if (s->throwInGlyph) {
            s->pendingException = true;
            return -1;
        }
        return s->nextGlyphReturn;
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

    FakeJniState() {
        vtable.NewGlobalRef = FakeNewGlobalRef;
        vtable.DeleteGlobalRef = FakeDeleteGlobalRef;
        vtable.PushLocalFrame = FakePushLocalFrame;
        vtable.PopLocalFrame = FakePopLocalFrame;
        vtable.GetStaticMethodID = FakeGetStaticMethodID;
        vtable.NewByteArray = FakeNewByteArray;
        vtable.SetByteArrayRegion = FakeSetByteArrayRegion;
        vtable.NewFloatArray = FakeNewFloatArray;
        vtable.GetFloatArrayRegion = FakeGetFloatArrayRegion;
        vtable.NewDirectByteBuffer = FakeNewDirectByteBuffer;
        vtable.CallStaticIntMethodV = FakeCallStaticIntMethodV;
        vtable.ExceptionCheck = FakeExceptionCheck;
        vtable.ExceptionClear = FakeExceptionClear;
        env.functions = &vtable;
    }
};

jclass FakeActivityClass() noexcept {
    return reinterpret_cast<jclass>(static_cast<uintptr_t>(0xBEEFu));
}

void TestNormalAndZeroSteadyStateAllocations() {
    FakeJniState jni;
    {
        AndroidFont font;
        EXPECT(font.Bind(&jni.env, FakeActivityClass()), "bind succeeds");
        EXPECT(jni.activeGlobalRefs == 2, "owner + cached metricsArray global refs");
        EXPECT(jni.newFloatArrayCalls == 1, "one float[6] created in Bind");
        EXPECT(jni.localFrameDepth == 0, "local frame balanced after Bind");

        const auto fm = font.QueryFaceMetrics(StringView("sans-serif"), 20, 400, 1.5f);
        EXPECT(fm.actualFontId == 1u && fm.ascent == 12.0f && fm.descent == 8.0f, "face metrics returned");
        EXPECT(jni.newByteArrayCalls == 1, "first family query caches byte[]");
        EXPECT(jni.newFloatArrayCalls == 1, "no new float[] in QueryFaceMetrics");
        EXPECT(jni.newDirectByteBufferCalls == 0, "no DirectByteBuffer for metrics");
        EXPECT(jni.activeGlobalRefs == 3, "owner + metricsArray + cachedFamilyArray");

        // Steady-state 10,000 repeated calls with same family: ZERO Java float[] / byte[] allocations.
        const int floatBefore = jni.newFloatArrayCalls;
        const int byteBefore = jni.newByteArrayCalls;
        const int bufBefore = jni.newDirectByteBufferCalls;
        for (int i = 0; i < 10000; ++i) {
            const auto m = font.QueryFaceMetrics(StringView("sans-serif"), 20, 400, 1.0f);
            EXPECT(m.actualFontId == 1u, "steady metrics ok");
        }
        EXPECT(jni.newFloatArrayCalls == floatBefore, "zero float[] allocations across 10k calls");
        EXPECT(jni.newByteArrayCalls == byteBefore, "zero byte[] allocations across 10k same-family calls");
        EXPECT(jni.newDirectByteBufferCalls == bufBefore, "zero DirectByteBuffer allocations");
        EXPECT(jni.localFrameDepth == 0, "local frame balanced after 10k calls");

        // Rasterize with empty span (non-null data, size 0) must NOT create DirectByteBuffer.
        uint8_t dummy = 0;
        ui::GlyphRasterizeRequest req{};
        req.family = StringView("sans-serif");
        req.codepoint = 'A';
        req.pixelSize = 24;
        req.weight = 400;
        req.scale = 1.0f;
        ui::RasterizedGlyphInfo info{};
        EXPECT(font.RasterizeGlyph(req, Span<uint8_t>(&dummy, 0), info), "rasterize empty span ok");
        EXPECT(jni.newDirectByteBufferCalls == 0, "zero DirectByteBuffer when span is empty");

        // Rasterize with non-empty span creates DirectByteBuffer inside Push/PopLocalFrame.
        uint8_t scratch[64]{};
        EXPECT(font.RasterizeGlyph(req, Span<uint8_t>(scratch, sizeof(scratch)), info), "rasterize with buffer ok");
        EXPECT(jni.newDirectByteBufferCalls == 1, "DirectByteBuffer created for non-empty scratch");
        EXPECT(jni.lastBufferAddr == scratch, "buffer points to caller scratch");
        EXPECT(jni.localFrameDepth == 0, "local frame balanced after rasterize");
    }
    EXPECT(jni.activeGlobalRefs == 0, "all global refs freed on destruction");
}

void TestBoundaryFamilyLengthsAndRebind() {
    FakeJniState jni;
    {
        AndroidFont font;
        EXPECT(font.Bind(&jni.env, FakeActivityClass()), "initial bind");
        EXPECT(font.Bind(&jni.env, FakeActivityClass()), "rebind releases previous refs");
        EXPECT(jni.activeGlobalRefs == 2, "rebind leaves exactly 2 global refs");

        // Empty family string
        const auto m0 = font.QueryFaceMetrics(StringView(""), 16, 400, 1.0f);
        EXPECT(m0.actualFontId == 1u, "empty family ok");

        // Exact 128-byte cached boundary
        char fam128[129]{};
        memset(fam128, 'a', 128);
        const int before128 = jni.newByteArrayCalls;
        (void)font.QueryFaceMetrics(StringView(fam128, 128), 16, 400, 1.0f);
        (void)font.QueryFaceMetrics(StringView(fam128, 128), 16, 400, 1.0f);
        EXPECT(jni.newByteArrayCalls == before128 + 1, "128-byte family cached on second call");

        // 129-byte uncached fallback path
        char fam129[130]{};
        memset(fam129, 'b', 129);
        const int before129 = jni.newByteArrayCalls;
        (void)font.QueryFaceMetrics(StringView(fam129, 129), 16, 400, 1.0f);
        (void)font.QueryFaceMetrics(StringView(fam129, 129), 16, 400, 1.0f);
        EXPECT(jni.newByteArrayCalls == before129 + 2, "129-byte family uses local byte[] without growing cache");
        EXPECT(jni.activeGlobalRefs == 3, "uncached family does not leak global refs");

        // Over-limit family > 4096 rejected cleanly
        char famTooBig[4097]{};
        memset(famTooBig, 'c', 4097);
        const auto mBig = font.QueryFaceMetrics(StringView(famTooBig, 4097), 16, 400, 1.0f);
        EXPECT(mBig.actualFontId == 0u, "over-limit family rejected");
    }
    EXPECT(jni.activeGlobalRefs == 0 && jni.localFrameDepth == 0, "clean teardown after boundary tests");
}

void TestFailureAndRecovery() {
    FakeJniState jni;
    AndroidFont font;

    // Null args rejected
    EXPECT(!font.Bind(nullptr, FakeActivityClass()), "null env rejected");
    EXPECT(!font.Bind(&jni.env, nullptr), "null class rejected");
    EXPECT(jni.activeGlobalRefs == 0, "zero refs on null bind");

    // GetStaticMethodID failure cleans up owner global ref
    jni.failGetStaticMethodID = true;
    EXPECT(!font.Bind(&jni.env, FakeActivityClass()), "missing glyph method rejected");
    EXPECT(jni.activeGlobalRefs == 0 && !jni.pendingException, "owner ref freed and exception cleared");
    jni.failGetStaticMethodID = false;

    // NewFloatArray OOM during Bind cleans up owner global ref
    jni.failNewFloatArray = true;
    EXPECT(!font.Bind(&jni.env, FakeActivityClass()), "OOM float[] in Bind rejected");
    EXPECT(jni.activeGlobalRefs == 0 && jni.localFrameDepth == 0 && !jni.pendingException,
           "OOM in Bind cleans all refs and local frame");
    jni.failNewFloatArray = false;

    // Recovery: valid Bind succeeds after failures
    EXPECT(font.Bind(&jni.env, FakeActivityClass()), "recovery Bind succeeds");

    // Exception during CallStaticIntMethod is cleared and local frame popped
    jni.throwInGlyph = true;
    const auto failed = font.QueryFaceMetrics(StringView("sans-serif"), 16, 400, 1.0f);
    EXPECT(failed.actualFontId == 0u, "exception reported as invalid metrics");
    EXPECT(!jni.pendingException && jni.localFrameDepth == 0, "exception cleared and local frame popped");
    jni.throwInGlyph = false;

    // Recovery query after exception succeeds cleanly
    const auto recovered = font.QueryFaceMetrics(StringView("sans-serif"), 16, 400, 1.0f);
    EXPECT(recovered.actualFontId == 1u && recovered.ascent == 12.0f, "post-exception query recovered");

    font.Unbind();
    EXPECT(jni.activeGlobalRefs == 0 && jni.localFrameDepth == 0, "Unbind releases all global refs");
}

} // namespace

int main() {
    TestNormalAndZeroSteadyStateAllocations();
    TestBoundaryFamilyLengthsAndRebind();
    TestFailureAndRecovery();
    printf("ANDROID_FONT_JNI %s checks=%d failures=%d\n",
           gFailures == 0 ? "PASS" : "FAIL", gChecks, gFailures);
    return gFailures == 0 ? 0 : 1;
}
