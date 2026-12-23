#pragma once

#include "../core_text.hpp"

namespace nova::ios_host::test {

// Only compiled into the Arena caller. Return the first failing case to the device log.
[[nodiscard]] inline unsigned CheckSpacing() noexcept {
    CoreText core;
    ui::GlyphRasterizeRequest req{};
    ui::RasterizedGlyphInfo info{};
    req.pixelSize = 32;
    req.codepoint = 0xFFFCu;
    req.runUtf8 = "MMMMMM";
    static uint8_t pixels[512u * 128u];
    auto draw = [&](int32_t spacing, uint64_t& fingerprint) noexcept {
        req.letterSpacingPx = spacing;
        if (!core.RasterizeGlyph(req, {pixels, sizeof(pixels)}, info) ||
            info.hostFailed || !info.found || info.isWhitespace ||
            info.advancePx <= 0 || info.appliedLetterSpacingPx != spacing ||
            info.bitmapWidth <= 0 || info.bitmapHeight <= 0 ||
            static_cast<size_t>(info.bitmapWidth) > sizeof(pixels) / static_cast<size_t>(info.bitmapHeight)) {
            return false;
        }
        const size_t count = static_cast<size_t>(info.bitmapWidth) * static_cast<size_t>(info.bitmapHeight);
        bool ink = false;
        uint64_t digest = UINT64_C(14695981039346656037);
        for (size_t i = 0; i < count; ++i) {
            ink |= pixels[i] != 0;
            digest = (digest ^ pixels[i]) * UINT64_C(1099511628211);
        }
        fingerprint = digest;
        return ink;
    };
    auto refused = [&](int32_t spacing) noexcept {
        req.letterSpacingPx = spacing;
        return !core.RasterizeGlyph(req, {pixels, sizeof(pixels)}, info) &&
               info.hostFailed && !info.found && !info.appliedLetterSpacingPx;
    };

    uint64_t baseline = 0;
    uint64_t expanded = 0;
    uint64_t digest = 0;
    if (!draw(0, baseline)) return 1;
    const auto normal = info;
    if (!draw(5, expanded) || expanded == baseline || info.advancePx <= normal.advancePx ||
        info.bitmapWidth <= normal.bitmapWidth) return 2;
    const auto wide = info;
    if (!draw(-1, digest) || digest == baseline || info.advancePx >= normal.advancePx ||
        info.bitmapWidth >= normal.bitmapWidth) return 3;
    if (!draw(0, digest) || digest != baseline || info.advancePx != normal.advancePx) return 4;

    // Identical physical font and spacing. Scaling the spacing twice must fail this check.
    req.pixelSize = 16;
    req.scale = 2.0f;
    if (!draw(5, digest) || digest != expanded || info.advancePx != wide.advancePx ||
        info.bitmapWidth != wide.bitmapWidth || info.bitmapHeight != wide.bitmapHeight ||
        info.bearingX != wide.bearingX || info.bearingY != wide.bearingY) return 5;

    pixels[0] = 0xAB;
    if (core.RasterizeGlyph(req, {pixels, 1}, info) || !info.hostFailed || info.found ||
        info.appliedLetterSpacingPx || info.bitmapWidth != wide.bitmapWidth ||
        info.bitmapHeight != wide.bitmapHeight || pixels[0] != 0xAB) return 6;
    if (!draw(5, digest) || digest != expanded) return 7;

    if (!refused(4097) || !refused(-4097) || !refused(INT32_MIN) || !refused(INT32_MAX)) return 8;
    req.runUtf8 = {};
    req.codepoint = 'M';
    if (!refused(1) || !draw(0, digest)) return 9;
    req.runUtf8 = "   ";
    req.letterSpacingPx = 2;
    if (!core.RasterizeGlyph(req, {}, info) || !info.found || info.hostFailed || !info.isWhitespace ||
        info.appliedLetterSpacingPx != 2 || info.advancePx <= 0) return 10;
    req.runUtf8 = "e\xCC\x81" "中文";
    if (!draw(2, digest)) return 11;
    req.runUtf8 = "مرحبا";
    req.runRtl = true;
    if (!draw(2, digest)) return 12;
    req.runUtf8 = "\xC0\xAF";
    if (!refused(2)) return 13;
    return 0;
}

} // namespace nova::ios_host::test
