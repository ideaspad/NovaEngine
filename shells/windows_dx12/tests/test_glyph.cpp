#include "internal/win32_glyph.hpp"

#include <stdio.h>

static uint8_t pixels[65536];
#define VERIFY(x) do { if (!(x)) { printf("FAIL %d %s\n", __LINE__, #x); return 1; } } while (0)

int main() {
    using namespace nova;
    using namespace nova::ui;
    Win32GlyphRasterizer glyph;
    GlyphRasterizeRequest req{};
    req.family = StringView("Microsoft YaHei");
    req.codepoint = 0x661fu;
    req.pixelSize = 64;
    req.scale = 2.0f;
    RasterizedGlyphInfo info{};
    VERIFY(!glyph.RasterizeGlyph(req, {}, info) && info.hostFailed);
    VERIFY(glyph.Open() && glyph.Open());
    VERIFY(glyph.BackendKind() == GlyphRasterizerBackend::WindowsDirectWrite);
    const auto metrics = glyph.QueryFaceMetrics(req.family, req.pixelSize, 400, req.scale);
    VERIFY(metrics.actualFontId && metrics.ascent > 0 && metrics.scale == 2.0f);
    pixels[0] = 179;
    VERIFY(!glyph.RasterizeGlyph(req, {pixels, 1}, info) && info.hostFailed && info.bitmapWidth > 0 &&
           info.bitmapHeight > 0 && pixels[0] == 179);
    const size_t bytes = static_cast<size_t>(info.bitmapWidth) * static_cast<size_t>(info.bitmapHeight);
    VERIFY(bytes > 4096 && bytes < sizeof(pixels));
    pixels[bytes] = 212;
    VERIFY(glyph.RasterizeGlyph(req, {pixels, bytes}, info) && info.found && !info.hostFailed);
    VERIFY(pixels[bytes] == 212 && info.actualFontId == metrics.actualFontId);
    unsigned opaque = 0, edge = 0, blank = 0;
    for (size_t i = 0; i < bytes; ++i) {
        if (pixels[i] == 255) { ++opaque; } else if (pixels[i]) { ++edge; } else { ++blank; }
    }
    VERIFY(opaque > 200 && edge > 50 && blank > 200);
    printf("DirectWrite CJK width=%d height=%d advance=%d opaque=%u edge=%u blank=%u\n",
           info.bitmapWidth, info.bitmapHeight, info.advancePx, opaque, edge, blank);
    req.family = StringView("nonexistent-font");
    for (uint32_t i = 0; i < 110; ++i) {
        req.codepoint = 0x4e00u + i;
        VERIFY(glyph.RasterizeGlyph(req, {pixels, sizeof(pixels)}, info) && info.actualFontId && info.found);
    }
    req.codepoint = ' ';
    VERIFY(glyph.RasterizeGlyph(req, {}, info) && info.isWhitespace && info.advancePx > 0);
    req.codepoint = 0x200bu;
    VERIFY(glyph.RasterizeGlyph(req, {}, info) && info.isWhitespace && info.advancePx == 0);
    req.codepoint = 0xd801u;
    VERIFY(!glyph.RasterizeGlyph(req, {}, info) && !info.hostFailed && !info.found);
    req.codepoint = 'A';
    req.scale = 0.0f;
    VERIFY(!glyph.RasterizeGlyph(req, {}, info) && info.hostFailed);
    req.scale = 1.0f;
    req.family = StringView("invalid\0name", 12);
    VERIFY(!glyph.RasterizeGlyph(req, {}, info) && info.hostFailed);
    puts("PASS Windows DirectWrite");
}
