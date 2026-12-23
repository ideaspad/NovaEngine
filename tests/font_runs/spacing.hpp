#pragma once

#include "glyph_atlas.hpp"
#include <stdio.h>
#include <string.h>

namespace nova::ui::spacing_tests {

#define SP_CHECK(expr) do { if (!(expr)) { printf("Spacing failure at %d %s\n", __LINE__, #expr); return false; } } while (false)

inline bool CheckRendering(IGlyphRasterizer& host) {
    static uint8_t pixels[256 * 1024];
    static uint8_t origin[256 * 1024];
    GlyphRasterizeRequest request{};
    request.family = "NovaCJK";
    request.runUtf8 = "e\u0301xy";
    request.pixelSize = 32;
    RasterizedGlyphInfo raw{};
    auto paint = [&](int32_t px) {
        request.letterSpacingPx = px;
        const bool ok = host.RasterizeGlyph(request, {pixels, sizeof(pixels)}, raw);
        printf("spacing=%d success=%d advance=%d ack=%d ink=%dx%d failed=%d\n", px, int(ok), raw.advancePx,
               raw.appliedLetterSpacingPx, raw.bitmapWidth, raw.bitmapHeight, int(raw.hostFailed));
        return ok;
    };
    SP_CHECK(paint(0) && raw.found && raw.advancePx > 0);
    const auto base = raw;
    const auto bytes = static_cast<size_t>(raw.bitmapWidth * raw.bitmapHeight);
    SP_CHECK(bytes && bytes <= sizeof(origin));
    memcpy(origin, pixels, bytes);
    SP_CHECK(paint(5) && raw.appliedLetterSpacingPx == 5 && raw.advancePx > base.advancePx && raw.bitmapWidth > base.bitmapWidth);
    SP_CHECK(paint(-2) && raw.appliedLetterSpacingPx == -2 && raw.advancePx < base.advancePx && raw.bitmapWidth < base.bitmapWidth);
    request.letterSpacingPx = 5;
    SP_CHECK(!host.RasterizeGlyph(request, {}, raw) && raw.hostFailed && raw.bitmapWidth > 0 &&
             raw.bitmapHeight > 0 && raw.appliedLetterSpacingPx == 0);
    SP_CHECK(paint(5) && raw.appliedLetterSpacingPx == 5);
    const int32_t invalid[] = {INT32_MIN, -4097, 4097, INT32_MAX};
    for (auto px : invalid) SP_CHECK(!paint(px) && raw.hostFailed && raw.appliedLetterSpacingPx == 0);
    const int32_t limits[] = {-4096, 4096};
    for (auto px : limits) {
        request.letterSpacingPx = px;
        SP_CHECK(request.IsValidRunSpacing());
        SP_CHECK(!paint(px) && raw.hostFailed && raw.appliedLetterSpacingPx == 0);
    }
    SP_CHECK(paint(0) && raw.appliedLetterSpacingPx == 0 && raw.advancePx == base.advancePx &&
             raw.bitmapWidth == base.bitmapWidth && raw.bitmapHeight == base.bitmapHeight &&
             !memcmp(origin, pixels, bytes));
    request.runUtf8 = {};
    request.codepoint = 'A';
    SP_CHECK(!paint(1) && raw.hostFailed);
    return true;
}

#undef SP_CHECK
} // namespace nova::ui::spacing_tests
