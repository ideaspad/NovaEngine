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
    EM_ASM({
        document.body.textContent += "NOVA_CANVAS_PASS rtl=" + $0 + " cluster=" + $1 + " emoji=" + $2;
    }, rtlWidth, clusterWidth, a.advancePx);
    return 0;
}
