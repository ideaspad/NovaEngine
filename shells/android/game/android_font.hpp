#pragma once

#include <jni.h>
#include "glyph_atlas.hpp"

namespace nova::android_game {

// Called only on the Activity's Looper, including destruction of the class reference.
class AndroidFont final : public ui::IGlyphRasterizer {
public:
    ~AndroidFont() override;
    [[nodiscard]] bool Bind(JNIEnv* thread, jclass activity) noexcept;
    [[nodiscard]] ui::GlyphRasterizerBackend BackendKind() const noexcept override {
        return ui::GlyphRasterizerBackend::AndroidNative;
    }
    [[nodiscard]] ui::FontFaceMetrics QueryFaceMetrics(StringView family, uint16_t size, uint16_t weight,
                                                       float scale) const noexcept override;
    [[nodiscard]] bool RasterizeGlyph(const ui::GlyphRasterizeRequest& request, Span<uint8_t> pixels,
                                      ui::RasterizedGlyphInfo& info) noexcept override;
private:
    [[nodiscard]] jint Query(StringView family, int32_t cp, float size, uint16_t weight, uint8_t style,
                             Span<uint8_t> pixels, float (&metrics)[6]) const noexcept;
    JNIEnv* env = nullptr;
    jclass owner = nullptr;
    jmethodID glyph = nullptr;
};

} // namespace nova::android_game
