#include "android_font.hpp"

#include <string.h>

namespace nova::android_game {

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
        if (!local) return nullptr;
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
    if (!local) return nullptr;
    env->SetByteArrayRegion(local, 0, static_cast<jsize>(size),
                            reinterpret_cast<const jbyte*>(family.Data()));
    return env->ExceptionCheck() ? nullptr : local;
}

jint AndroidFont::Query(StringView family, int32_t cp, float size, uint16_t weight, uint8_t style,
                        Span<uint8_t> pixels, float (&metrics)[6]) const noexcept {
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
                result = env->CallStaticIntMethod(owner, glyph, name, cp, static_cast<double>(size),
                                                  static_cast<int>(weight), static_cast<int>(style), buffer,
                                                  metricsArray);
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
    const auto cp = request.codepoint;
    if (cp == 0 || cp > 0x10FFFF || (cp >= 0xD800 && cp <= 0xDFFF)) return false;
    float values[6]{};
    const auto status = ui::IsZeroWidthWhitespace(cp) ? 2 : Query(request.family, static_cast<int32_t>(cp),
        request.pixelSize * request.scale, request.weight, request.style, pixels, values);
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

} // namespace nova::android_game
