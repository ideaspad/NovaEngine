#pragma once

#include "core_text_layout.hpp"
#include "glyph_atlas.hpp"

namespace nova::ios_host {

// iOS CoreText glyph rasterizer and complex-text layout bridge.
// Public header exposes zero Objective-C++, Apple SDK, or STL types (ADR-0012).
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

    // Extracts real CoreText multi-line CTFramesetter / CTLine / CTRun metrics, BiDi run flags
    // (CTRunGetStatus), UTF-16<->UTF-8 cluster mappings (CTRunGetStringIndices + CTLineGetOffsetForStringIndex),
    // and color-emoji detection (kCTFontTraitColorGlyphs).
    [[nodiscard]] bool AnalyzeLayout(const CoreTextLayoutRequest& request, CoreTextLayoutBuffers buffers,
                                     CoreTextParagraphMetrics& outMetrics,
                                     CoreTextLayoutCounts& outCounts) const noexcept;

    // Resolves visual caret coordinates (primary + BiDi secondary split offset) for a UTF-8 byte offset.
    [[nodiscard]] bool CaretForUtf8Index(const CoreTextLayoutRequest& request, uint32_t utf8ByteOffset,
                                         CoreTextCaretResult& outCaret) const noexcept;

    // Performs point hit-testing via CTLineGetStringIndexForPosition and returns clamped UTF-8 caret info.
    [[nodiscard]] bool HitTestPosition(const CoreTextLayoutRequest& request, float xPx, float yPx,
                                       CoreTextCaretResult& outCaret) const noexcept;

    // Computes disjoint visual selection rectangles across one or multiple lines for a logical UTF-8 range.
    [[nodiscard]] bool QuerySelectionRects(const CoreTextLayoutRequest& request, uint32_t selUtf8Start,
                                           uint32_t selUtf8End, Span<CoreTextSelectionRect> outRects,
                                           uint32_t& outRectCount) const noexcept;

    // Queries whether the resolved CoreText font(s) for a glyph or run carry kCTFontTraitColorGlyphs.
    [[nodiscard]] bool HasColorEmojiGlyphs(const ui::GlyphRasterizeRequest& request,
                                           bool& outHasColorGlyphs) const noexcept;
};

} // namespace nova::ios_host
