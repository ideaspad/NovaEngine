#pragma once

#include "glyph_atlas.hpp"

namespace nova::ios_host {

class CoreText final : public ui::IGlyphRasterizer {
public:
    [[nodiscard]] ui::GlyphRasterizerBackend BackendKind() const noexcept override {
        return ui::GlyphRasterizerBackend::IosCoreText;
    }
    [[nodiscard]] ui::FontFaceMetrics QueryFaceMetrics(StringView family, uint16_t pixelSize, uint16_t weight,
                                                       float scale) const noexcept override;
    [[nodiscard]] bool SupportsTextRuns() const noexcept override { return true; }
    [[nodiscard]] bool RasterizeGlyph(const ui::GlyphRasterizeRequest& request, Span<uint8_t> pixels,
                                      ui::RasterizedGlyphInfo& info) noexcept override;
};

} // namespace nova::ios_host
