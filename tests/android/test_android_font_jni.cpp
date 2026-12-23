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
    int setFloatArrayRegionCalls = 0;
    int callStaticIntMethodCalls = 0;
    int exceptionClears = 0;

    bool pendingException = false;
    bool failGetStaticMethodID = false;
    bool failNewFloatArray = false;
    bool failPushLocalFrame = false;
    bool failSetFloatArrayRegion = false;
    bool throwInGlyph = false;
    jint nextGlyphReturn = 1;
    int metricsWriteCount = 6;
    jfloat metricsToReturn[6] = {12.0f, 8.0f, 16.0f, 1.0f, 13.0f, 2.0f};
    jfloat metricsBuffer[6]{};
    jfloat metricsObservedAtCall[6]{};

    char lastFamilyBytes[512]{};
    jsize lastFamilyLen = 0;
    jint lastCodepoint = 0;
    jint lastSpacing = 0;
    jint lastRtl = 0;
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

    static jmethodID JNICALL FakeGetStaticMethodID(JNIEnv* e, jclass, const char* name, const char* signature) {
        auto* s = From(e);
        if (!s->failGetStaticMethodID && name && signature) {
            if (strcmp(name, "glyphRun") == 0 && strcmp(signature, "([B[BZFIILjava/nio/ByteBuffer;[F)I") == 0)
                return reinterpret_cast<jmethodID>(static_cast<uintptr_t>(0xCA01u));
            if (strcmp(name, "spacedGlyphRun") == 0 && strcmp(signature, "([B[BZFIIILjava/nio/ByteBuffer;[F)I") == 0)
                return reinterpret_cast<jmethodID>(static_cast<uintptr_t>(0xCA02u));
        }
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
        for (int i = 0; i < 6; ++i) {
            s->metricsBuffer[i] = 0.0f;
        }
        s->nextHandle += 8u;
        return reinterpret_cast<jfloatArray>(s->nextHandle);
    }

    static void JNICALL FakeSetFloatArrayRegion(JNIEnv* e, jfloatArray, jsize start, jsize len, const jfloat* buf) {
        auto* s = From(e);
        ++s->setFloatArrayRegionCalls;
        if (s->failSetFloatArrayRegion) {
            s->pendingException = true;
            return;
        }
        for (jsize i = 0; i < len && (start + i) < 6; ++i) {
            s->metricsBuffer[start + i] = buf[i];
        }
    }

    static void JNICALL FakeGetFloatArrayRegion(JNIEnv* e, jfloatArray, jsize start, jsize len, jfloat* buf) {
        auto* s = From(e);
        for (jsize i = 0; i < len && (start + i) < 6; ++i) {
            buf[i] = s->metricsBuffer[start + i];
        }
    }

    static jobject JNICALL FakeNewDirectByteBuffer(JNIEnv* e, void* address, jlong) {
        auto* s = From(e);
        ++s->newDirectByteBufferCalls;
        s->lastBufferAddr = address;
        s->nextHandle += 8u;
        return reinterpret_cast<jobject>(s->nextHandle);
    }

    static jint JNICALL FakeCallStaticIntMethodV(JNIEnv* e, jclass, jmethodID method, va_list args) {
        auto* s = From(e);
        ++s->callStaticIntMethodCalls;
        (void)va_arg(args, jbyteArray);
        const auto id = reinterpret_cast<uintptr_t>(method);
        if (id == 0xCAFEu) {
            s->lastCodepoint = va_arg(args, jint);
        } else {
            (void)va_arg(args, jbyteArray);
            s->lastRtl = va_arg(args, jint);
        }
        s->lastSize = va_arg(args, double);
        (void)va_arg(args, jint);
        (void)va_arg(args, jint);
        s->lastSpacing = id == 0xCA02u ? va_arg(args, jint) : 0;
        jobject buf = va_arg(args, jobject);
        (void)va_arg(args, jfloatArray);
        if (!buf) {
            s->lastBufferAddr = nullptr;
        }
        for (int i = 0; i < 6; ++i) {
            s->metricsObservedAtCall[i] = s->metricsBuffer[i];
        }
        if (s->throwInGlyph) {
            s->pendingException = true;
            return -1;
        }
        const int count = s->metricsWriteCount < 6 ? s->metricsWriteCount : 6;
        for (int i = 0; i < count; ++i) {
            s->metricsBuffer[i] = s->metricsToReturn[i];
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
        vtable.SetFloatArrayRegion = FakeSetFloatArrayRegion;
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

    // Exception during SetFloatArrayRegion is cleared, skips JNI call, and pops local frame
    const int callsBeforeSetFail = jni.callStaticIntMethodCalls;
    jni.failSetFloatArrayRegion = true;
    const auto failedZero = font.QueryFaceMetrics(StringView("sans-serif"), 16, 400, 1.0f);
    EXPECT(failedZero.actualFontId == 0u, "SetFloatArrayRegion failure reported as invalid metrics");
    EXPECT(jni.callStaticIntMethodCalls == callsBeforeSetFail, "glyph not invoked after SetFloatArrayRegion exception");
    EXPECT(!jni.pendingException && jni.localFrameDepth == 0,
           "SetFloatArrayRegion exception cleared and local frame popped");
    jni.failSetFloatArrayRegion = false;

    // Recovery query after SetFloatArrayRegion exception succeeds cleanly
    const auto recoveredZero = font.QueryFaceMetrics(StringView("sans-serif"), 16, 400, 1.0f);
    EXPECT(recoveredZero.actualFontId == 1u && recoveredZero.ascent == 12.0f,
           "post-SetFloatArrayRegion-exception query recovered");

    font.Unbind();
    EXPECT(jni.activeGlobalRefs == 0 && jni.localFrameDepth == 0, "Unbind releases all global refs");
}

void TestWhitespaceDoesNotLeakStaleMetrics() {
    FakeJniState jni;
    {
        AndroidFont font;
        EXPECT(font.Bind(&jni.env, FakeActivityClass()), "bind succeeds for whitespace regression");

        // Step 1: Query a non-whitespace glyph ('A') writing non-zero metrics[0..5] into reusable metricsArray.
        jni.metricsToReturn[0] = 14.0f; // advance
        jni.metricsToReturn[1] = 11.0f; // width
        jni.metricsToReturn[2] = 16.0f; // height
        jni.metricsToReturn[3] = 2.0f;  // bearingX
        jni.metricsToReturn[4] = 15.0f; // bearingY
        jni.metricsToReturn[5] = 3.0f;  // extra
        jni.metricsWriteCount = 6;
        jni.nextGlyphReturn = 1;

        uint8_t scratch[256]{};
        memset(scratch, 0xA5, sizeof(scratch));
        ui::GlyphRasterizeRequest reqA{};
        reqA.family = StringView("sans-serif");
        reqA.codepoint = 'A';
        reqA.pixelSize = 24;
        reqA.weight = 400;
        reqA.scale = 1.0f;
        ui::RasterizedGlyphInfo infoA{};
        EXPECT(font.RasterizeGlyph(reqA, Span<uint8_t>(scratch, sizeof(scratch)), infoA), "glyph 'A' rasterizes");
        EXPECT(infoA.found && !infoA.isWhitespace && !infoA.hostFailed, "'A' is non-whitespace glyph");
        EXPECT(infoA.advancePx == 14 && infoA.bitmapWidth == 11 && infoA.bitmapHeight == 16 &&
                   infoA.bearingX == 2 && infoA.bearingY == 15,
               "'A' reports expected non-zero bitmap metrics");
        EXPECT(jni.metricsBuffer[1] == 11.0f && jni.metricsBuffer[2] == 16.0f && jni.metricsBuffer[5] == 3.0f,
               "metricsArray retains non-zero values after 'A' before next call");

        // Record steady-state JNI allocation counters before whitespace query.
        const int floatBefore = jni.newFloatArrayCalls;
        const int byteBefore = jni.newByteArrayCalls;
        const int globalBefore = jni.totalGlobalRefsCreated;
        const int setFloatBefore = jni.setFloatArrayRegionCalls;

        // Step 2: Immediately query whitespace (' ') where GameActivity.glyph writes ONLY out[0] = advance and returns 2.
        jni.metricsToReturn[0] = 7.0f;
        jni.metricsWriteCount = 1;
        jni.nextGlyphReturn = 2;

        ui::GlyphRasterizeRequest reqSpace{};
        reqSpace.family = StringView("sans-serif");
        reqSpace.codepoint = ' ';
        reqSpace.pixelSize = 24;
        reqSpace.weight = 400;
        reqSpace.scale = 1.0f;
        ui::RasterizedGlyphInfo infoSpace{};
        EXPECT(font.RasterizeGlyph(reqSpace, Span<uint8_t>(scratch, sizeof(scratch)), infoSpace),
               "whitespace ' ' rasterizes as found");
        EXPECT(infoSpace.found && !infoSpace.hostFailed && infoSpace.isWhitespace,
               "whitespace ' ' sets isWhitespace=true");
        EXPECT(infoSpace.advancePx == 7 && infoSpace.advancePx > 0, "whitespace ' ' keeps positive advance");
        EXPECT(infoSpace.bitmapWidth == 0 && infoSpace.bitmapHeight == 0 &&
                   infoSpace.bearingX == 0 && infoSpace.bearingY == 0,
               "whitespace ' ' must have zero bitmap dimensions and bearings");
        EXPECT(jni.setFloatArrayRegionCalls == setFloatBefore + 1,
               "Query calls SetFloatArrayRegion to clear metricsArray before glyph");
        EXPECT(jni.metricsObservedAtCall[0] == 0.0f && jni.metricsObservedAtCall[1] == 0.0f &&
                   jni.metricsObservedAtCall[2] == 0.0f && jni.metricsObservedAtCall[3] == 0.0f &&
                   jni.metricsObservedAtCall[4] == 0.0f && jni.metricsObservedAtCall[5] == 0.0f,
               "metricsArray[0..5] was zeroed before CallStaticIntMethod");
        EXPECT(jni.metricsBuffer[0] == 7.0f && jni.metricsBuffer[1] == 0.0f && jni.metricsBuffer[2] == 0.0f &&
                   jni.metricsBuffer[3] == 0.0f && jni.metricsBuffer[4] == 0.0f && jni.metricsBuffer[5] == 0.0f,
               "metricsArray[1..5] remains zero after partial whitespace write");
        EXPECT(jni.newFloatArrayCalls == floatBefore, "zero float[] allocations on whitespace query");
        EXPECT(jni.newByteArrayCalls == byteBefore, "zero byte[] allocations on whitespace query");
        EXPECT(jni.totalGlobalRefsCreated == globalBefore, "zero global ref allocations on whitespace query");
        EXPECT(jni.localFrameDepth == 0, "local frame balanced after whitespace query");

        // Step 3: Defensive check: even if JNI wrote non-zero out[1..5] alongside status==2,
        // RasterizeGlyph forces bitmapWidth/bitmapHeight/bearingX/bearingY to 0 with zero JNI allocations.
        const int bufBefore = jni.newDirectByteBufferCalls;
        jni.metricsToReturn[0] = 6.0f;
        jni.metricsToReturn[1] = 20.0f;
        jni.metricsToReturn[2] = 18.0f;
        jni.metricsToReturn[3] = 3.0f;
        jni.metricsToReturn[4] = 14.0f;
        jni.metricsToReturn[5] = 9.0f;
        jni.metricsWriteCount = 6;
        jni.nextGlyphReturn = 2;

        ui::RasterizedGlyphInfo infoDefensive{};
        EXPECT(font.RasterizeGlyph(reqSpace, Span<uint8_t>{}, infoDefensive),
               "whitespace with empty span succeeds");
        EXPECT(infoDefensive.isWhitespace && infoDefensive.advancePx == 6 &&
                   infoDefensive.bitmapWidth == 0 && infoDefensive.bitmapHeight == 0 &&
                   infoDefensive.bearingX == 0 && infoDefensive.bearingY == 0,
               "status==2 defensively forces bitmapWidth/Height and bearings to zero");
        EXPECT(jni.metricsObservedAtCall[0] == 0.0f && jni.metricsObservedAtCall[1] == 0.0f &&
                   jni.metricsObservedAtCall[2] == 0.0f && jni.metricsObservedAtCall[3] == 0.0f &&
                   jni.metricsObservedAtCall[4] == 0.0f && jni.metricsObservedAtCall[5] == 0.0f,
               "metricsArray[0..5] zeroed again before defensive whitespace call");
        EXPECT(jni.newFloatArrayCalls == floatBefore && jni.newByteArrayCalls == byteBefore &&
                   jni.newDirectByteBufferCalls == bufBefore && jni.totalGlobalRefsCreated == globalBefore,
               "zero steady-state JNI allocations across whitespace query with empty span");
        EXPECT(jni.localFrameDepth == 0, "local frame balanced after defensive whitespace query");
    }
    EXPECT(jni.activeGlobalRefs == 0, "all global refs freed after whitespace regression test");
}

void TestRunSpacing() {
    FakeJniState jni;
    AndroidFont font;
    EXPECT(font.Bind(&jni.env, FakeActivityClass()), "font bound");
    ui::GlyphRasterizeRequest request{};
    request.family = "sans-serif";
    request.pixelSize = 18;
    request.scale = 1.5f;
    request.codepoint = 65;
    request.letterSpacingPx = 3;
    ui::RasterizedGlyphInfo info;
    EXPECT(!font.RasterizeGlyph(request, {}, info) && info.hostFailed && !jni.callStaticIntMethodCalls,
           "reject nonzero spacing on scalar before JNI");
    request.runUtf8 = "ABC";
    request.runRtl = true;
    request.letterSpacingPx = -4097;
    EXPECT(!font.RasterizeGlyph(request, {}, info) && info.hostFailed && !jni.callStaticIntMethodCalls,
           "reject oversized run spacing before JNI");
    request.letterSpacingPx = -2;
    jni.metricsToReturn[5] = -2;
    EXPECT(font.RasterizeGlyph(request, {}, info) && info.found && info.appliedLetterSpacingPx == -2 &&
           jni.lastSpacing == -2 && jni.lastRtl == 1 && jni.lastSize == 27.0,
           "signed physical spacing remains unscaled across RTL call");
    jni.metricsToReturn[5] = 0;
    EXPECT(!font.RasterizeGlyph(request, {}, info) && info.hostFailed && !info.found && !info.appliedLetterSpacingPx,
           "host ignoring requested spacing fails");
    request.letterSpacingPx = 3;
    jni.metricsToReturn[5] = 3;
    jni.metricsToReturn[0] = 0;
    EXPECT(!font.RasterizeGlyph(request, {}, info) && info.hostFailed && !info.appliedLetterSpacingPx,
           "collapsed run rejected");
    jni.metricsToReturn[0] = 16;
    jni.nextGlyphReturn = -2;
    EXPECT(!font.RasterizeGlyph(request, {}, info) && info.hostFailed && info.bitmapWidth == 8 &&
           info.bitmapHeight == 16 && info.appliedLetterSpacingPx == 0, "scratch retry retains dimensions");
    jni.nextGlyphReturn = 1;
    EXPECT(font.RasterizeGlyph(request, {}, info) && info.appliedLetterSpacingPx == 3 &&
           jni.lastSpacing == 3 && !info.hostFailed, "retry succeeds");
    jni.failGetStaticMethodID = true;
    EXPECT(!font.RasterizeGlyph(request, {}, info) && info.hostFailed && !jni.pendingException &&
           jni.localFrameDepth == 0, "missing newer template fails cleanly");
    jni.failGetStaticMethodID = false;
    request.letterSpacingPx = 0;
    EXPECT(font.RasterizeGlyph(request, {}, info) && !info.appliedLetterSpacingPx && !jni.lastSpacing,
           "zero spacing keeps previous run path");
}
} // namespace

int main() {
    TestRunSpacing();
    TestNormalAndZeroSteadyStateAllocations();
    TestBoundaryFamilyLengthsAndRebind();
    TestFailureAndRecovery();
    TestWhitespaceDoesNotLeakStaleMetrics();
    printf("ANDROID_FONT_JNI %s checks=%d failures=%d\n",
           gFailures == 0 ? "PASS" : "FAIL", gChecks, gFailures);
    return gFailures == 0 ? 0 : 1;
}
