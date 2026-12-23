#pragma once

#include <jni.h>
#include "glyph_atlas.hpp"

namespace nova::android_game {

// Called only on the Activity's Looper, including destruction of the class reference.
class AndroidFont final : public ui::IGlyphRasterizer {
public:
    [[nodiscard]] bool SupportsTextRuns() const noexcept override { return true; }
    ~AndroidFont() override;
    [[nodiscard]] bool Bind(JNIEnv* thread, jclass activity) noexcept;
    void Unbind() noexcept;
    [[nodiscard]] ui::GlyphRasterizerBackend BackendKind() const noexcept override {
        return ui::GlyphRasterizerBackend::AndroidNative;
    }
    [[nodiscard]] ui::FontFaceMetrics QueryFaceMetrics(StringView family, uint16_t size, uint16_t weight,
                                                       float scale) const noexcept override;
    [[nodiscard]] bool RasterizeGlyph(const ui::GlyphRasterizeRequest& request, Span<uint8_t> pixels,
                                      ui::RasterizedGlyphInfo& info) noexcept override;
private:
    static constexpr size_t kCachedFamilyCapacity = 128;
    [[nodiscard]] jbyteArray AcquireFamilyArray(StringView family) const noexcept;
    [[nodiscard]] jint Query(StringView family, int32_t cp, float size, uint16_t weight, uint8_t style,
                             Span<uint8_t> pixels, float (&metrics)[6], StringView run = {}, bool rtl = false,
                             int32_t letterSpacingPx = 0) const noexcept;
    JNIEnv* env = nullptr;
    jclass owner = nullptr;
    jmethodID glyph = nullptr;
    jfloatArray metricsArray = nullptr;
    mutable jbyteArray cachedFamilyArray = nullptr;
    mutable char cachedFamily[kCachedFamilyCapacity]{};
    mutable size_t cachedFamilySize = 0;
    mutable bool hasCachedFamily = false;
};

} // namespace nova::android_game
