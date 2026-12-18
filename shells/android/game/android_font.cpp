#include "android_font.hpp"

namespace nova::android_game {

AndroidFont::~AndroidFont() {
    if (owner) env->DeleteGlobalRef(owner);
}

bool AndroidFont::Bind(JNIEnv* thread, jclass activity) noexcept {
    env = thread;
    owner = static_cast<jclass>(env->NewGlobalRef(activity));
    if (owner) glyph = env->GetStaticMethodID(owner, "glyph", "([BIFIILjava/nio/ByteBuffer;[F)I");
    if (env->ExceptionCheck()) env->ExceptionClear();
    return glyph != nullptr;
}

jint AndroidFont::Query(StringView family, int32_t cp, float size, uint16_t weight, uint8_t style,
                        Span<uint8_t> pixels, float (&metrics)[6]) const noexcept {
    if (!(size > 0 && size <= 1024) || family.Size() > 4096 || !glyph) return -1;
    if (env->PushLocalFrame(4) != JNI_OK) {
        env->ExceptionClear();
        return -1;
    }
    jint result = -1;
    auto name = env->NewByteArray(static_cast<jsize>(family.Size()));
    if (name && !family.IsEmpty()) {
        env->SetByteArrayRegion(name, 0, static_cast<jsize>(family.Size()),
                                reinterpret_cast<const jbyte*>(family.Data()));
    }
    if (name && !env->ExceptionCheck()) {
        auto values = env->NewFloatArray(6);
        if (values) {
            auto buffer = pixels.Data() ? env->NewDirectByteBuffer(pixels.Data(), static_cast<jlong>(pixels.Size()))
                                        : nullptr;
            if (!env->ExceptionCheck()) {
                result = env->CallStaticIntMethod(owner, glyph, name, cp, static_cast<double>(size),
                                                  static_cast<int>(weight), static_cast<int>(style), buffer, values);
                if (!env->ExceptionCheck()) env->GetFloatArrayRegion(values, 0, 6, metrics);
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
    info.bitmapWidth = static_cast<int32_t>(values[1]);
    info.bitmapHeight = static_cast<int32_t>(values[2]);
    info.bearingX = static_cast<int32_t>(values[3]);
    info.bearingY = static_cast<int32_t>(values[4]);
    info.actualFontId = 1;
    info.actualScale = request.scale;
    info.hostFailed = status < 0;
    info.found = status > 0;
    info.isWhitespace = status == 2;
    return info.found;
}

} // namespace nova::android_game
