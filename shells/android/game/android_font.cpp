#include "android_font.hpp"

#include <stdlib.h>
#include <string.h>

namespace nova::android_game {

#if NOVA_ANDROID_FONT_HAS_JNI

namespace {

template <typename T>
struct ScopedZeroBuffer {
    T* data = nullptr;
    size_t count = 0u;

    ScopedZeroBuffer() noexcept = default;
    ~ScopedZeroBuffer() noexcept {
        if (data) {
            free(data);
        }
    }
    ScopedZeroBuffer(const ScopedZeroBuffer&) = delete;
    ScopedZeroBuffer& operator=(const ScopedZeroBuffer&) = delete;

    [[nodiscard]] bool Allocate(size_t elements) noexcept {
        if (data) {
            free(data);
            data = nullptr;
            count = 0u;
        }
        if (elements == 0u) {
            return true;
        }
        if (elements > SIZE_MAX / sizeof(T)) {
            return false;
        }
        void* raw = calloc(elements, sizeof(T));
        if (!raw) {
            return false;
        }
        data = static_cast<T*>(raw);
        count = elements;
        return true;
    }
};

[[nodiscard]] bool MeasureValidUtf16Length(StringView utf8, uint32_t& outUtf16Length) noexcept {
    outUtf16Length = 0u;
    if (utf8.Size() > kAndroidTextMaxRunUtf8Bytes || (utf8.Size() > 0u && utf8.Data() == nullptr)) {
        return false;
    }
    size_t bytePos = 0u;
    uint32_t u16Pos = 0u;
    while (bytePos < utf8.Size()) {
        uint32_t cp = 0u;
        size_t len = 0u;
        if (!DecodeUtf8Scalar(utf8, bytePos, cp, len)) {
            return false;
        }
        const uint32_t u16Units = cp > 0xFFFFu ? 2u : 1u;
        if (u16Pos + u16Units > kAndroidTextMaxUtf16Units) {
            return false;
        }
        u16Pos += u16Units;
        bytePos += len;
    }
    outUtf16Length = u16Pos;
    return true;
}

[[nodiscard]] bool IsValidLayoutRequest(const AndroidTextLayoutRequest& request, float& outScaledSize) noexcept {
    outScaledSize = static_cast<float>(request.pixelSize) * request.scale;
    if (!isfinite(outScaledSize) || !(outScaledSize > 0.0f && outScaledSize <= 1024.0f)) {
        return false;
    }
    if (request.family.Size() > 4096u || request.textUtf8.Size() > kAndroidTextMaxRunUtf8Bytes) {
        return false;
    }
    if (request.letterSpacingPx < -4096 || request.letterSpacingPx > 4096) {
        return false;
    }
    if (request.maxWidthPx > 0.0f && (!isfinite(request.maxWidthPx) || request.maxWidthPx > 16384.0f)) {
        return false;
    }
    return true;
}

[[nodiscard]] jbyteArray MakeUtf8ByteArray(JNIEnv* env, StringView utf8) noexcept {
    const auto len = static_cast<jsize>(utf8.Size());
    jbyteArray arr = env->NewByteArray(len);
    if (!arr || env->ExceptionCheck()) {
        return nullptr;
    }
    if (len > 0) {
        env->SetByteArrayRegion(arr, 0, len, reinterpret_cast<const jbyte*>(utf8.Data()));
        if (env->ExceptionCheck()) {
            return nullptr;
        }
    }
    return arr;
}

} // namespace

AndroidFont::~AndroidFont() {
    Unbind();
}

void AndroidFont::Unbind() noexcept {
    if (env) {
        if (cachedFamilyArray) env->DeleteGlobalRef(cachedFamilyArray);
        if (metricsArray) env->DeleteGlobalRef(metricsArray);
        if (owner) env->DeleteGlobalRef(owner);
    }
    cachedFamilyArray = nullptr;
    cachedFamilySize = 0;
    hasCachedFamily = false;
    metricsArray = nullptr;
    owner = nullptr;
    glyph = nullptr;
    env = nullptr;
}

bool AndroidFont::Bind(JNIEnv* thread, jclass activity) noexcept {
    Unbind();
    if (!thread || !activity) return false;
    env = thread;
    owner = static_cast<jclass>(env->NewGlobalRef(activity));
    if (!owner) {
        if (env->ExceptionCheck()) env->ExceptionClear();
        Unbind();
        return false;
    }
    glyph = env->GetStaticMethodID(owner, "glyph", "([BIFIILjava/nio/ByteBuffer;[F)I");
    if (!glyph || env->ExceptionCheck()) {
        if (env->ExceptionCheck()) env->ExceptionClear();
        Unbind();
        return false;
    }
    if (env->PushLocalFrame(2) != JNI_OK) {
        env->ExceptionClear();
        Unbind();
        return false;
    }
    jfloatArray localMetrics = env->NewFloatArray(6);
    if (localMetrics && !env->ExceptionCheck()) {
        metricsArray = static_cast<jfloatArray>(env->NewGlobalRef(localMetrics));
    }
    if (env->ExceptionCheck()) env->ExceptionClear();
    env->PopLocalFrame(nullptr);
    if (!metricsArray) {
        Unbind();
        return false;
    }
    return true;
}

jbyteArray AndroidFont::AcquireFamilyArray(StringView family) const noexcept {
    const size_t size = family.Size();
    if (size <= kCachedFamilyCapacity) {
        if (hasCachedFamily && cachedFamilyArray && cachedFamilySize == size &&
            (size == 0 || memcmp(cachedFamily, family.Data(), size) == 0)) {
            return cachedFamilyArray;
        }
        jbyteArray local = env->NewByteArray(static_cast<jsize>(size));
        if (!local || env->ExceptionCheck()) return nullptr;
        if (size > 0) {
            env->SetByteArrayRegion(local, 0, static_cast<jsize>(size),
                                    reinterpret_cast<const jbyte*>(family.Data()));
            if (env->ExceptionCheck()) return nullptr;
        }
        auto global = static_cast<jbyteArray>(env->NewGlobalRef(local));
        if (!global || env->ExceptionCheck()) return nullptr;
        if (cachedFamilyArray) env->DeleteGlobalRef(cachedFamilyArray);
        cachedFamilyArray = global;
        if (size > 0) memcpy(cachedFamily, family.Data(), size);
        cachedFamilySize = size;
        hasCachedFamily = true;
        return cachedFamilyArray;
    }
    jbyteArray local = env->NewByteArray(static_cast<jsize>(size));
    if (!local || env->ExceptionCheck()) return nullptr;
    env->SetByteArrayRegion(local, 0, static_cast<jsize>(size),
                            reinterpret_cast<const jbyte*>(family.Data()));
    return env->ExceptionCheck() ? nullptr : local;
}

jint AndroidFont::Query(StringView family, int32_t cp, float size, uint16_t weight, uint8_t style,
                        Span<uint8_t> pixels, float (&metrics)[6], StringView run, bool rtl,
                        int32_t letterSpacingPx) const noexcept {
    if (run.Size() > 16384u) return -1;
    if (!(size > 0 && size <= 1024) || family.Size() > 4096 || !env || !owner || !glyph || !metricsArray) return -1;
    if (env->PushLocalFrame(4) != JNI_OK) {
        env->ExceptionClear();
        return -1;
    }
    jint result = -1;
    jbyteArray name = AcquireFamilyArray(family);
    if (name && !env->ExceptionCheck()) {
        const float zeros[6]{};
        env->SetFloatArrayRegion(metricsArray, 0, 6, zeros);
        if (!env->ExceptionCheck()) {
            jobject buffer = (pixels.Data() && !pixels.IsEmpty())
                                 ? env->NewDirectByteBuffer(pixels.Data(), static_cast<jlong>(pixels.Size()))
                                 : nullptr;
            if (!env->ExceptionCheck()) {
                if (run.IsEmpty()) {
                    result = env->CallStaticIntMethod(owner, glyph, name, cp, static_cast<double>(size),
                                                      static_cast<int>(weight), static_cast<int>(style), buffer,
                                                      metricsArray);
                } else {
                    const jmethodID method = letterSpacingPx == 0
                        ? env->GetStaticMethodID(owner, "glyphRun", "([B[BZFIILjava/nio/ByteBuffer;[F)I")
                        : env->GetStaticMethodID(owner, "spacedGlyphRun", "([B[BZFIIILjava/nio/ByteBuffer;[F)I");
                    if (method && !env->ExceptionCheck()) {
                        const auto length = static_cast<jsize>(run.Size());
                        jbyteArray text = env->NewByteArray(length);
                        if (text && !env->ExceptionCheck()) {
                            env->SetByteArrayRegion(text, 0, length, reinterpret_cast<const jbyte*>(run.Data()));
                            if (!env->ExceptionCheck() && letterSpacingPx != 0) {
                                result = env->CallStaticIntMethod(owner, method, name, text, rtl ? JNI_TRUE : JNI_FALSE,
                                    static_cast<double>(size), static_cast<int>(weight), static_cast<int>(style),
                                    static_cast<jint>(letterSpacingPx), buffer, metricsArray);
                            } else if (!env->ExceptionCheck()) {
                                result = env->CallStaticIntMethod(owner, method, name, text, rtl ? JNI_TRUE : JNI_FALSE,
                                    static_cast<double>(size), static_cast<int>(weight), static_cast<int>(style),
                                    buffer, metricsArray);
                            }
                        }
                    }
                }
                if (!env->ExceptionCheck()) env->GetFloatArrayRegion(metricsArray, 0, 6, metrics);
            }
        }
    }
    if (env->ExceptionCheck()) {
        env->ExceptionClear();
        result = -1;
    }
    env->PopLocalFrame(nullptr);
    return result;
}

ui::FontFaceMetrics AndroidFont::QueryFaceMetrics(StringView family, uint16_t size, uint16_t weight,
                                                  float scale) const noexcept {
    float m[6]{};
    const bool valid = Query(family, -1, size * scale, weight, 0, {}, m) == 1;
    return {size, scale, m[0], m[1], m[2], m[3], m[4], m[5], valid ? 1u : 0u};
}

bool AndroidFont::RasterizeGlyph(const ui::GlyphRasterizeRequest& request, Span<uint8_t> pixels,
                                 ui::RasterizedGlyphInfo& info) noexcept {
    info = {};
    if (!request.IsValidRunSpacing()) {
        info.hostFailed = true;
        return false;
    }
    const auto cp = request.runUtf8.IsEmpty() ? request.codepoint : 0xFFFCu;
    if (cp == 0 || cp > 0x10FFFF || (cp >= 0xD800 && cp <= 0xDFFF)) return false;
    float values[6]{};
    const auto status = ui::IsZeroWidthWhitespace(cp) ? 2 : Query(request.family, static_cast<int32_t>(cp),
        request.pixelSize * request.scale, request.weight, request.style, pixels, values, request.runUtf8,
        request.runRtl, request.letterSpacingPx);
    if (request.letterSpacingPx != 0 && status > 0) {
        if (values[5] != static_cast<float>(request.letterSpacingPx) || (status != 2 && !(values[0] > 0.0f))) {
            info.hostFailed = true;
            return false;
        }
        info.appliedLetterSpacingPx = request.letterSpacingPx;
    }
    // Return dimensions even on insufficient scratch space. The atlas grows and retries once.
    info.advancePx = static_cast<int32_t>(values[0]);
    info.isWhitespace = status == 2;
    if (info.isWhitespace) {
        info.bitmapWidth = 0;
        info.bitmapHeight = 0;
        info.bearingX = 0;
        info.bearingY = 0;
    } else {
        info.bitmapWidth = static_cast<int32_t>(values[1]);
        info.bitmapHeight = static_cast<int32_t>(values[2]);
        info.bearingX = static_cast<int32_t>(values[3]);
        info.bearingY = static_cast<int32_t>(values[4]);
    }
    info.actualFontId = 1;
    info.actualScale = request.scale;
    info.hostFailed = status < 0;
    info.found = status > 0;
    return info.found;
}

bool AndroidFont::AnalyzeLayout(const AndroidTextLayoutRequest& request, AndroidTextLayoutBuffers buffers,
                                AndroidTextParagraphMetrics& outMetrics,
                                AndroidTextLayoutCounts& outCounts) const noexcept {
    outMetrics = {};
    outCounts = {};
    outMetrics.baseRtl = request.baseRtl;
    outMetrics.utf8ByteLength = static_cast<uint32_t>(request.textUtf8.Size());

    float scaledSize = 0.0f;
    if (!IsValidLayoutRequest(request, scaledSize) || !env || !owner) {
        return false;
    }

    uint32_t utf16Length = 0u;
    if (!MeasureValidUtf16Length(request.textUtf8, utf16Length)) {
        return false;
    }
    outMetrics.utf16UnitLength = utf16Length;
    if (utf16Length == 0u) {
        outMetrics.paragraphRtl = request.baseRtl;
        return true;
    }

    const size_t lineIntCount = static_cast<size_t>(kAndroidTextMaxLines) * kAndroidLayoutLineIntStride;
    const size_t lineFloatCount = static_cast<size_t>(kAndroidTextMaxLines) * kAndroidLayoutLineFloatStride;
    const size_t charEdgeCount = static_cast<size_t>(utf16Length) + 1u;

    ScopedZeroBuffer<int32_t> lineInts;
    ScopedZeroBuffer<float> lineFloats;
    ScopedZeroBuffer<float> charPrimaryX;
    ScopedZeroBuffer<float> charSecondaryX;
    ScopedZeroBuffer<int32_t> charFlags;
    if (!lineInts.Allocate(lineIntCount) || !lineFloats.Allocate(lineFloatCount) ||
        !charPrimaryX.Allocate(charEdgeCount) || !charSecondaryX.Allocate(charEdgeCount) ||
        !charFlags.Allocate(utf16Length)) {
        return false;
    }

    if (env->PushLocalFrame(12) != JNI_OK) {
        env->ExceptionClear();
        return false;
    }

    int32_t header[kAndroidLayoutHeaderIntCount]{};
    jint status = -1;
    const jmethodID method = env->GetStaticMethodID(owner, "layoutAnalyze", "([B[BZFIIFI[I[I[F[F[F[I)I");
    if (method && !env->ExceptionCheck()) {
        jbyteArray name = AcquireFamilyArray(request.family);
        jbyteArray text = (name && !env->ExceptionCheck()) ? MakeUtf8ByteArray(env, request.textUtf8) : nullptr;
        jintArray headerArr =
            (text && !env->ExceptionCheck()) ? env->NewIntArray(static_cast<jsize>(kAndroidLayoutHeaderIntCount))
                                             : nullptr;
        jintArray lineIntsArr =
            (headerArr && !env->ExceptionCheck()) ? env->NewIntArray(static_cast<jsize>(lineIntCount)) : nullptr;
        jfloatArray lineFloatsArr =
            (lineIntsArr && !env->ExceptionCheck()) ? env->NewFloatArray(static_cast<jsize>(lineFloatCount)) : nullptr;
        jfloatArray primaryArr =
            (lineFloatsArr && !env->ExceptionCheck()) ? env->NewFloatArray(static_cast<jsize>(charEdgeCount))
                                                      : nullptr;
        jfloatArray secondaryArr =
            (primaryArr && !env->ExceptionCheck()) ? env->NewFloatArray(static_cast<jsize>(charEdgeCount)) : nullptr;
        jintArray flagsArr =
            (secondaryArr && !env->ExceptionCheck()) ? env->NewIntArray(static_cast<jsize>(utf16Length)) : nullptr;

        if (name && text && headerArr && lineIntsArr && lineFloatsArr && primaryArr && secondaryArr && flagsArr &&
            !env->ExceptionCheck()) {
            status = env->CallStaticIntMethod(
                owner, method, name, text, request.baseRtl ? JNI_TRUE : JNI_FALSE, static_cast<double>(scaledSize),
                static_cast<jint>(request.weight), static_cast<jint>(request.style),
                static_cast<double>(request.maxWidthPx), static_cast<jint>(request.letterSpacingPx), headerArr,
                lineIntsArr, lineFloatsArr, primaryArr, secondaryArr, flagsArr);
            if (!env->ExceptionCheck() && (status == 1 || status == -2)) {
                env->GetIntArrayRegion(headerArr, 0, static_cast<jsize>(kAndroidLayoutHeaderIntCount), header);
                const uint32_t linesToRead =
                    (!env->ExceptionCheck() && header[0] > 0)
                        ? (static_cast<uint32_t>(header[0]) > kAndroidTextMaxLines
                               ? kAndroidTextMaxLines
                               : static_cast<uint32_t>(header[0]))
                        : 0u;
                if (!env->ExceptionCheck() && linesToRead > 0u) {
                    env->GetIntArrayRegion(lineIntsArr, 0,
                                           static_cast<jsize>(linesToRead * kAndroidLayoutLineIntStride),
                                           lineInts.data);
                    if (!env->ExceptionCheck()) {
                        env->GetFloatArrayRegion(lineFloatsArr, 0,
                                                 static_cast<jsize>(linesToRead * kAndroidLayoutLineFloatStride),
                                                 lineFloats.data);
                    }
                }
                if (!env->ExceptionCheck()) {
                    env->GetFloatArrayRegion(primaryArr, 0, static_cast<jsize>(charEdgeCount), charPrimaryX.data);
                }
                if (!env->ExceptionCheck()) {
                    env->GetFloatArrayRegion(secondaryArr, 0, static_cast<jsize>(charEdgeCount), charSecondaryX.data);
                }
                if (!env->ExceptionCheck()) {
                    env->GetIntArrayRegion(flagsArr, 0, static_cast<jsize>(utf16Length), charFlags.data);
                }
            }
        }
    }

    if (env->ExceptionCheck()) {
        env->ExceptionClear();
        status = -1;
    }
    env->PopLocalFrame(nullptr);

    if (status != 1 && status != -2) {
        return false;
    }
    const AndroidStaticLayoutRaw raw{
        {header, kAndroidLayoutHeaderIntCount},
        {lineInts.data, lineInts.count},
        {lineFloats.data, lineFloats.count},
        {charPrimaryX.data, charPrimaryX.count},
        {charSecondaryX.data, charSecondaryX.count},
        {charFlags.data, charFlags.count},
    };
    return AssembleParagraphFromStaticLayout(request.textUtf8, request.baseRtl, raw, buffers, outMetrics, outCounts);
}

bool AndroidFont::CaretForUtf8Index(const AndroidTextLayoutRequest& request, uint32_t utf8ByteOffset,
                                    AndroidTextCaretResult& outCaret) const noexcept {
    outCaret = {};
    float scaledSize = 0.0f;
    if (!IsValidLayoutRequest(request, scaledSize) || !env || !owner) {
        return false;
    }

    uint32_t utf16Index = 0u;
    bool indexClamped = false;
    if (!Utf8ByteToUtf16Index(request.textUtf8, utf8ByteOffset, utf16Index, indexClamped)) {
        return false;
    }
    bool utf8SnapClamped = false;
    const uint32_t clampedUtf8 = ClampAndroidCaretUtf8Index(request.textUtf8, utf8ByteOffset, utf8SnapClamped);
    if (request.textUtf8.IsEmpty()) {
        outCaret.isRtl = request.baseRtl;
        outCaret.clamped = indexClamped || utf8SnapClamped;
        return true;
    }

    if (env->PushLocalFrame(8) != JNI_OK) {
        env->ExceptionClear();
        return false;
    }

    int32_t outInts[kAndroidHitTestIntCount]{};
    float outFloats[kAndroidHitTestFloatCount]{};
    jint status = -1;
    const jmethodID method = env->GetStaticMethodID(owner, "layoutCaretForOffset", "([B[BZFIIFII[I[F)I");
    if (method && !env->ExceptionCheck()) {
        jbyteArray name = AcquireFamilyArray(request.family);
        jbyteArray text = (name && !env->ExceptionCheck()) ? MakeUtf8ByteArray(env, request.textUtf8) : nullptr;
        jintArray intsArr =
            (text && !env->ExceptionCheck()) ? env->NewIntArray(static_cast<jsize>(kAndroidHitTestIntCount)) : nullptr;
        jfloatArray floatsArr =
            (intsArr && !env->ExceptionCheck()) ? env->NewFloatArray(static_cast<jsize>(kAndroidHitTestFloatCount))
                                                : nullptr;
        if (name && text && intsArr && floatsArr && !env->ExceptionCheck()) {
            status = env->CallStaticIntMethod(
                owner, method, name, text, request.baseRtl ? JNI_TRUE : JNI_FALSE, static_cast<double>(scaledSize),
                static_cast<jint>(request.weight), static_cast<jint>(request.style),
                static_cast<double>(request.maxWidthPx), static_cast<jint>(request.letterSpacingPx),
                static_cast<jint>(utf16Index), intsArr, floatsArr);
            if (!env->ExceptionCheck() && status == 1) {
                env->GetIntArrayRegion(intsArr, 0, static_cast<jsize>(kAndroidHitTestIntCount), outInts);
                if (!env->ExceptionCheck()) {
                    env->GetFloatArrayRegion(floatsArr, 0, static_cast<jsize>(kAndroidHitTestFloatCount), outFloats);
                }
            }
        }
    }
    if (env->ExceptionCheck()) {
        env->ExceptionClear();
        status = -1;
    }
    env->PopLocalFrame(nullptr);

    if (status != 1 || outInts[0] < 0 || outInts[1] < 0) {
        return false;
    }
    bool xClamped = false;
    bool secClamped = false;
    const uint32_t flags = static_cast<uint32_t>(outInts[2]);
    outCaret.lineIndex = static_cast<uint32_t>(outInts[0]);
    outCaret.utf16Index = static_cast<uint32_t>(outInts[1]);
    outCaret.utf8ByteOffset = clampedUtf8;
    outCaret.x = ClampAndroidCaretX(outFloats[0], outFloats[4], outFloats[5], xClamped);
    outCaret.secondaryX = ClampAndroidCaretX(outFloats[1], outFloats[4], outFloats[5], secClamped);
    outCaret.top = isfinite(outFloats[2]) ? outFloats[2] : 0.0f;
    outCaret.height = (isfinite(outFloats[3]) && outFloats[3] > 0.0f) ? outFloats[3] : 0.0f;
    outCaret.isRtl = (flags & kAndroidCharFlagRtl) != 0u;
    outCaret.clamped = indexClamped || utf8SnapClamped || xClamped || ((flags & kAndroidHitFlagOffsetClamped) != 0u);
    return true;
}

bool AndroidFont::HitTestPosition(const AndroidTextLayoutRequest& request, float xPx, float yPx,
                                  AndroidTextCaretResult& outCaret) const noexcept {
    outCaret = {};
    float scaledSize = 0.0f;
    if (!IsValidLayoutRequest(request, scaledSize) || !env || !owner) {
        return false;
    }

    ScopedZeroBuffer<uint32_t> utf16ToUtf8;
    const size_t mapCapacity = request.textUtf8.Size() + 1u;
    if (!utf16ToUtf8.Allocate(mapCapacity)) {
        return false;
    }
    uint32_t utf16Length = 0u;
    if (!BuildUtf8Utf16Map(request.textUtf8, {utf16ToUtf8.data, utf16ToUtf8.count}, utf16Length)) {
        return false;
    }
    if (utf16Length == 0u) {
        outCaret.isRtl = request.baseRtl;
        outCaret.clamped = true;
        return true;
    }

    if (env->PushLocalFrame(8) != JNI_OK) {
        env->ExceptionClear();
        return false;
    }

    int32_t outInts[kAndroidHitTestIntCount]{};
    float outFloats[kAndroidHitTestFloatCount]{};
    jint status = -1;
    const jmethodID method = env->GetStaticMethodID(owner, "layoutHitTest", "([B[BZFIIFIFF[I[F)I");
    if (method && !env->ExceptionCheck()) {
        jbyteArray name = AcquireFamilyArray(request.family);
        jbyteArray text = (name && !env->ExceptionCheck()) ? MakeUtf8ByteArray(env, request.textUtf8) : nullptr;
        jintArray intsArr =
            (text && !env->ExceptionCheck()) ? env->NewIntArray(static_cast<jsize>(kAndroidHitTestIntCount)) : nullptr;
        jfloatArray floatsArr =
            (intsArr && !env->ExceptionCheck()) ? env->NewFloatArray(static_cast<jsize>(kAndroidHitTestFloatCount))
                                                : nullptr;
        if (name && text && intsArr && floatsArr && !env->ExceptionCheck()) {
            status = env->CallStaticIntMethod(
                owner, method, name, text, request.baseRtl ? JNI_TRUE : JNI_FALSE, static_cast<double>(scaledSize),
                static_cast<jint>(request.weight), static_cast<jint>(request.style),
                static_cast<double>(request.maxWidthPx), static_cast<jint>(request.letterSpacingPx),
                static_cast<double>(xPx), static_cast<double>(yPx), intsArr, floatsArr);
            if (!env->ExceptionCheck() && status == 1) {
                env->GetIntArrayRegion(intsArr, 0, static_cast<jsize>(kAndroidHitTestIntCount), outInts);
                if (!env->ExceptionCheck()) {
                    env->GetFloatArrayRegion(floatsArr, 0, static_cast<jsize>(kAndroidHitTestFloatCount), outFloats);
                }
            }
        }
    }
    if (env->ExceptionCheck()) {
        env->ExceptionClear();
        status = -1;
    }
    env->PopLocalFrame(nullptr);

    if (status != 1 || outInts[0] < 0) {
        return false;
    }
    bool u8Clamped = false;
    const uint32_t u8Offset =
        Utf16IndexToUtf8Byte({utf16ToUtf8.data, utf16Length + 1u}, utf16Length, outInts[1], false, u8Clamped);
    uint32_t snappedU16 = 0u;
    if (outInts[1] <= 0) {
        snappedU16 = 0u;
    } else if (static_cast<uint32_t>(outInts[1]) >= utf16Length) {
        snappedU16 = utf16Length;
    } else {
        snappedU16 = static_cast<uint32_t>(outInts[1]);
        if (utf16ToUtf8.data[snappedU16] == utf16ToUtf8.data[snappedU16 - 1u]) {
            --snappedU16;
        }
    }

    bool pxClamped = false;
    bool secClamped = false;
    const uint32_t flags = static_cast<uint32_t>(outInts[2]);
    outCaret.lineIndex = static_cast<uint32_t>(outInts[0]);
    outCaret.utf16Index = snappedU16;
    outCaret.utf8ByteOffset = u8Offset;
    outCaret.x = ClampAndroidCaretX(outFloats[0], outFloats[4], outFloats[5], pxClamped);
    outCaret.secondaryX = ClampAndroidCaretX(outFloats[1], outFloats[4], outFloats[5], secClamped);
    outCaret.top = isfinite(outFloats[2]) ? outFloats[2] : 0.0f;
    outCaret.height = (isfinite(outFloats[3]) && outFloats[3] > 0.0f) ? outFloats[3] : 0.0f;
    outCaret.isRtl = (flags & kAndroidCharFlagRtl) != 0u;
    outCaret.clamped = u8Clamped || pxClamped || ((flags & (kAndroidHitFlagXClamped | kAndroidHitFlagYClamped)) != 0u);
    return true;
}

bool AndroidFont::QuerySelectionRects(const AndroidTextLayoutRequest& request, uint32_t selUtf8Start,
                                      uint32_t selUtf8End, Span<AndroidTextSelectionRect> outRects,
                                      uint32_t& outRectCount) const noexcept {
    outRectCount = 0u;
    if (selUtf8Start == selUtf8End || request.textUtf8.IsEmpty()) {
        return true;
    }
    float scaledSize = 0.0f;
    if (!IsValidLayoutRequest(request, scaledSize) || !env || !owner) {
        return false;
    }
    ScopedZeroBuffer<AndroidTextLineMetrics> lines;
    ScopedZeroBuffer<AndroidTextClusterInfo> clusters;
    if (!lines.Allocate(kAndroidTextMaxLines) || !clusters.Allocate(kAndroidTextMaxClusters)) {
        return false;
    }
    AndroidTextParagraphMetrics metrics{};
    AndroidTextLayoutCounts counts{};
    const AndroidTextLayoutBuffers buffers{
        {lines.data, lines.count},
        {},
        {clusters.data, clusters.count},
    };
    if (!AnalyzeLayout(request, buffers, metrics, counts)) {
        return false;
    }
    uint32_t totalWritten = 0u;
    for (uint32_t li = 0u; li < counts.lineCount; ++li) {
        const AndroidTextLineMetrics& lm = lines.data[li];
        if (lm.clusterCount == 0u || lm.firstClusterIndex + lm.clusterCount > counts.clusterCount) {
            continue;
        }
        uint32_t lineRects = 0u;
        const size_t remaining = outRects.Size() > totalWritten ? (outRects.Size() - totalWritten) : 0u;
        Span<AndroidTextSelectionRect> dst =
            (remaining > 0u && outRects.Data())
                ? Span<AndroidTextSelectionRect>{outRects.Data() + totalWritten, remaining}
                : Span<AndroidTextSelectionRect>{};
        if (!BuildSelectionRectsFromClusters({clusters.data + lm.firstClusterIndex, lm.clusterCount}, li, lm.top,
                                             lm.height, selUtf8Start, selUtf8End, dst, lineRects)) {
            return false;
        }
        totalWritten += lineRects;
    }
    outRectCount = totalWritten;
    return true;
}

bool AndroidFont::HasColorEmojiGlyphs(const ui::GlyphRasterizeRequest& request,
                                      bool& outHasColorGlyphs) const noexcept {
    outHasColorGlyphs = false;
    const float scaledSize = static_cast<float>(request.pixelSize) * request.scale;
    if (!isfinite(scaledSize) || !(scaledSize > 0.0f && scaledSize <= 1024.0f) || request.family.Size() > 4096u ||
        !env || !owner) {
        return false;
    }

    char singleUtf8[4]{};
    StringView targetUtf8 = request.runUtf8;
    if (targetUtf8.IsEmpty()) {
        const uint32_t cp = request.codepoint;
        if (cp == 0u || cp > 0x10FFFFu || (cp >= 0xD800u && cp <= 0xDFFFu)) {
            return false;
        }
        size_t len = 0u;
        if (cp < 0x80u) {
            singleUtf8[0] = static_cast<char>(cp);
            len = 1u;
        } else if (cp < 0x800u) {
            singleUtf8[0] = static_cast<char>(0xC0u | (cp >> 6u));
            singleUtf8[1] = static_cast<char>(0x80u | (cp & 0x3Fu));
            len = 2u;
        } else if (cp < 0x10000u) {
            singleUtf8[0] = static_cast<char>(0xE0u | (cp >> 12u));
            singleUtf8[1] = static_cast<char>(0x80u | ((cp >> 6u) & 0x3Fu));
            singleUtf8[2] = static_cast<char>(0x80u | (cp & 0x3Fu));
            len = 3u;
        } else {
            singleUtf8[0] = static_cast<char>(0xF0u | (cp >> 18u));
            singleUtf8[1] = static_cast<char>(0x80u | ((cp >> 12u) & 0x3Fu));
            singleUtf8[2] = static_cast<char>(0x80u | ((cp >> 6u) & 0x3Fu));
            singleUtf8[3] = static_cast<char>(0x80u | (cp & 0x3Fu));
            len = 4u;
        }
        targetUtf8 = StringView(singleUtf8, len);
    } else if (targetUtf8.Size() > kAndroidTextMaxRunUtf8Bytes) {
        return false;
    }

    if (env->PushLocalFrame(4) != JNI_OK) {
        env->ExceptionClear();
        return false;
    }

    jint status = -1;
    const jmethodID method = env->GetStaticMethodID(owner, "hasColorEmoji", "([B[BFII)I");
    if (method && !env->ExceptionCheck()) {
        jbyteArray name = AcquireFamilyArray(request.family);
        jbyteArray text = (name && !env->ExceptionCheck()) ? MakeUtf8ByteArray(env, targetUtf8) : nullptr;
        if (name && text && !env->ExceptionCheck()) {
            status = env->CallStaticIntMethod(owner, method, name, text, static_cast<double>(scaledSize),
                                              static_cast<jint>(request.weight), static_cast<jint>(request.style));
        }
    }
    if (env->ExceptionCheck()) {
        env->ExceptionClear();
        status = -1;
    }
    env->PopLocalFrame(nullptr);

    if (status < 0) {
        return false;
    }
    outHasColorGlyphs = status > 0;
    return true;
}

#endif // NOVA_ANDROID_FONT_HAS_JNI

} // namespace nova::android_game
