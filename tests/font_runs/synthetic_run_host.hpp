#pragma once

#include <stdint.h>
#include <string.h>

#include "glyph_atlas.hpp"
#include "text/utf8.hpp"

namespace nova::ui::test {

// Node/Null test double only. One solid rectangle per complete UTF-8 run,
// sized in synthetic desktop cells. No shaping or font coverage evidence.
class SyntheticRunHost final : public IGlyphRasterizer {
public:
    DesktopGlyphRasterizer scalar;
    uint32_t runs = 0;
    bool missingRuns = false;

    GlyphRasterizerBackend BackendKind() const noexcept override { return scalar.BackendKind(); }
    bool SupportsTextRuns() const noexcept override { return true; }
    FontFaceMetrics QueryFaceMetrics(StringView family, uint16_t size, uint16_t weight, float scale) const noexcept override {
        return scalar.QueryFaceMetrics(family, size, weight, scale);
    }
    bool RasterizeGlyph(const GlyphRasterizeRequest& req, Span<uint8_t> pixels, RasterizedGlyphInfo& info) noexcept override {
        if (req.runUtf8.IsEmpty()) return scalar.RasterizeGlyph(req, pixels, info);
        info = {};
        ++runs;
        const auto valid = ValidateUtf8(req.runUtf8.Data(), req.runUtf8.Size());
        if (!valid.IsValid() || req.letterSpacingPx != 0) {
            info.hostFailed = true;
            return false;
        }
        if (missingRuns) return false;
        GlyphRasterizeRequest cell = req;
        cell.runUtf8 = {};
        cell.runRtl = false;
        cell.codepoint = 'M';
        if (!scalar.RasterizeGlyph(cell, pixels, info)) return false;
        if (info.advancePx <= 0 || valid.codePointCount > static_cast<size_t>(INT32_MAX / info.advancePx)) {
            info = {};
            info.hostFailed = true;
            return false;
        }
        info.advancePx *= static_cast<int32_t>(valid.codePointCount);
        info.bitmapWidth = info.advancePx;
        const auto width = static_cast<size_t>(info.bitmapWidth);
        if (info.bitmapHeight <= 0 || width > pixels.Size() / static_cast<size_t>(info.bitmapHeight)) {
            info.found = false;
            info.hostFailed = true;
            return false;
        }
        memset(pixels.Data(), req.runRtl ? 0xd0 : 0xb0, width * static_cast<size_t>(info.bitmapHeight));
        return true;
    }
};

} // namespace nova::ui::test
