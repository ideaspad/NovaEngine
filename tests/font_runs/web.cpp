#include "glyph_atlas.hpp"
#include "spacing.hpp"
#include <emscripten.h>

using namespace nova;
using namespace nova::ui;

namespace {
uint8_t pixels[1024 * 256]{};
uint8_t reference[1024 * 256]{};

bool Render(WebCanvasGlyphRasterizer& host, StringView run, bool rtl, RasterizedGlyphInfo& result) {
    GlyphRasterizeRequest request{};
    request.family = "NovaCJK";
    request.pixelSize = 40;
    request.runUtf8 = run;
    request.runRtl = rtl;
    return host.RasterizeGlyph(request, {pixels, sizeof(pixels)}, result) &&
           result.found && !result.hostFailed && result.advancePx > 0 && result.bitmapWidth > 0 &&
           result.bitmapHeight > 0;
}
}

int main() {
    WebCanvasGlyphRasterizer host;
    if (!host.SupportsTextRuns()) return 1;
    if (!spacing_tests::CheckRendering(host)) return 7;
    EM_ASM({
        const cx = globalThis.__novaWebCanvasGlyphState.ctx;
        Object.defineProperty(cx, "letterSpacing", {
            get: function() { return "0px"; }, set: function() {}, configurable: true
        });
    });
    GlyphRasterizeRequest ignored{};
    ignored.family = "NovaCJK";
    ignored.runUtf8 = "e\u0301xy";
    ignored.pixelSize = 32;
    ignored.letterSpacingPx = 5;
    RasterizedGlyphInfo unsupported{};
    const bool silentlyIgnored = host.RasterizeGlyph(ignored, {pixels, sizeof(pixels)}, unsupported);
    EM_ASM({ delete globalThis.__novaWebCanvasGlyphState.ctx.letterSpacing; });
    if (silentlyIgnored || !unsupported.hostFailed || unsupported.appliedLetterSpacingPx != 0) return 8;
    if (!host.RasterizeGlyph(ignored, {pixels, sizeof(pixels)}, unsupported) ||
        unsupported.appliedLetterSpacingPx != 5) return 9;
    RasterizedGlyphInfo a{}, b{};
    const StringView mixed("سعر 123 A");
    if (!Render(host, mixed, true, a)) return 2;
    const size_t bytes = static_cast<size_t>(a.bitmapWidth * a.bitmapHeight);
    memcpy(reference, pixels, bytes);
    if (!Render(host, mixed, false, b)) return 3;
    if (a.bitmapWidth == b.bitmapWidth && a.bitmapHeight == b.bitmapHeight &&
        memcmp(reference, pixels, bytes) == 0) return 4;
    const int rtlWidth = a.advancePx;
    if (!Render(host, "a\u0302\u0323", false, a) || !Render(host, "ậ", false, b) ||
        a.advancePx != b.advancePx) return 5;
    const int clusterWidth = a.advancePx;
    if (!Render(host, "👨‍💻", false, a)) return 6;
    const int emojiWidth = a.advancePx;

    // CORE-42 / CORE-43: Zero-width Word Joiner & BiDi controls must return zero-width whitespace cleanly.
    const uint32_t zwControls[] = {0x2060u, 0x061Cu, 0x200Eu, 0x200Fu, 0x2066u, 0x2067u, 0x2068u, 0x2069u};
    for (uint32_t cp : zwControls) {
        GlyphRasterizeRequest zreq{};
        zreq.family = "NovaCJK";
        zreq.pixelSize = 32;
        zreq.codepoint = cp;
        RasterizedGlyphInfo zinfo{};
        if (!host.RasterizeGlyph(zreq, {pixels, sizeof(pixels)}, zinfo) || !zinfo.found || zinfo.hostFailed ||
            !zinfo.isWhitespace || zinfo.advancePx != 0) {
            return 10;
        }
    }
    // CORE-42: No-break glue spaces (U+202F NNBSP, U+2007 Figure Space) must rasterize as whitespace, not tofu.
    const uint32_t glueSpaces[] = {0x202Fu, 0x2007u};
    for (uint32_t cp : glueSpaces) {
        GlyphRasterizeRequest sreq{};
        sreq.family = "NovaCJK";
        sreq.pixelSize = 32;
        sreq.codepoint = cp;
        RasterizedGlyphInfo sinfo{};
        if (!host.RasterizeGlyph(sreq, {pixels, sizeof(pixels)}, sinfo) || !sinfo.found || sinfo.hostFailed ||
            !sinfo.isWhitespace || sinfo.advancePx <= 0) {
            return 11;
        }
    }
    // CORE-42 / CORE-43: Arabic-Indic mixed run, LRI/PDI isolated run, and NBSP/NNBSP/WJ glue runs.
    if (!Render(host, "سعر ١٢٣ ABC", true, a) || !Render(host, "سعر ١٢٣ ABC", false, b)) return 12;
    if (!Render(host, "سعر \u2066Nova 2026\u2069 شلوم", true, a)) return 13;
    if (!Render(host, "100\u00A0km", false, a) || !Render(host, "100\u202F%", false, b) ||
        !Render(host, "你\u2060好", false, b)) {
        return 14;
    }

    EM_ASM({
        document.body.textContent += "NOVA_CANVAS_PASS rtl=" + $0 + " cluster=" + $1 + " emoji=" + $2;
    }, rtlWidth, clusterWidth, emojiWidth);
    return 0;
}
