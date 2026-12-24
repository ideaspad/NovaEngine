#include "internal/win32_glyph.hpp"
#include "memory/allocator.hpp"

#include <limits>
#include <stdio.h>
#include <string.h>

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

    // Unopened rasterizer must fail closed on rasterization, metrics, and layout creation.
    VERIFY(!glyph.RasterizeGlyph(req, {}, info) && info.hostFailed);
    {
        const auto unopenedMetrics = glyph.QueryFaceMetrics(req.family, req.pixelSize, 400, req.scale);
        VERIFY(unopenedMetrics.actualFontId == 0u);
        HeapAllocator preHeap;
        Win32TextLayout unopenedLayout;
        TextLayoutRequest preLayoutReq{};
        preLayoutReq.family = StringView("Segoe UI");
        preLayoutReq.textUtf8 = StringView("hello");
        VERIFY(glyph.CreateTextLayout(preHeap.Context(), preLayoutReq, unopenedLayout) ==
               TextLayoutStatus::NotInitialized);
        VERIFY(!unopenedLayout.IsValid());
        VERIFY(preHeap.ActiveBytes() == 0u && preHeap.ActiveCount() == 0u);
    }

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

    // Fallback & face cache eviction across 110 CJK codepoints.
    req.family = StringView("nonexistent-font");
    for (uint32_t i = 0; i < 110; ++i) {
        req.codepoint = 0x4e00u + i;
        VERIFY(glyph.RasterizeGlyph(req, {pixels, sizeof(pixels)}, info) && info.actualFontId && info.found);
    }

    // Whitespace variants (space, tab, NBSP, ideographic space, zero-width space).
    req.codepoint = ' ';
    VERIFY(glyph.RasterizeGlyph(req, {}, info) && info.isWhitespace && info.advancePx > 0);
    req.codepoint = '\t';
    VERIFY(glyph.RasterizeGlyph(req, {}, info) && info.isWhitespace && info.advancePx > 0);
    req.codepoint = 0x00A0u;
    VERIFY(glyph.RasterizeGlyph(req, {}, info) && info.isWhitespace && info.advancePx > 0);
    req.codepoint = 0x3000u;
    VERIFY(glyph.RasterizeGlyph(req, {}, info) && info.isWhitespace && info.advancePx > 0);
    req.codepoint = 0x200bu;
    VERIFY(glyph.RasterizeGlyph(req, {}, info) && info.isWhitespace && info.advancePx == 0);

    // Invalid codepoints (NUL, high/low surrogates, above Unicode max 0x10FFFF).
    req.codepoint = 0u;
    VERIFY(!glyph.RasterizeGlyph(req, {}, info) && !info.hostFailed && !info.found);
    req.codepoint = 0xd801u;
    VERIFY(!glyph.RasterizeGlyph(req, {}, info) && !info.hostFailed && !info.found);
    req.codepoint = 0xdfffu;
    VERIFY(!glyph.RasterizeGlyph(req, {}, info) && !info.hostFailed && !info.found);
    req.codepoint = 0x110000u;
    VERIFY(!glyph.RasterizeGlyph(req, {}, info) && !info.hostFailed && !info.found);

    // Scale & pixelSize boundary validation (including NaN, Inf, negative, out-of-range, and exact bounds).
    req.family = StringView("Segoe UI");
    req.codepoint = 'A';
    req.pixelSize = 24;
    req.scale = 0.0f;
    VERIFY(!glyph.RasterizeGlyph(req, {pixels, sizeof(pixels)}, info) && info.hostFailed);
    req.scale = 0.24f;
    VERIFY(!glyph.RasterizeGlyph(req, {pixels, sizeof(pixels)}, info) && info.hostFailed);
    req.scale = -1.0f;
    VERIFY(!glyph.RasterizeGlyph(req, {pixels, sizeof(pixels)}, info) && info.hostFailed);
    req.scale = 4.01f;
    VERIFY(!glyph.RasterizeGlyph(req, {pixels, sizeof(pixels)}, info) && info.hostFailed);
    req.scale = std::numeric_limits<float>::quiet_NaN();
    VERIFY(!glyph.RasterizeGlyph(req, {pixels, sizeof(pixels)}, info) && info.hostFailed);
    req.scale = std::numeric_limits<float>::infinity();
    VERIFY(!glyph.RasterizeGlyph(req, {pixels, sizeof(pixels)}, info) && info.hostFailed);
    req.scale = 0.25f;
    VERIFY(glyph.RasterizeGlyph(req, {pixels, sizeof(pixels)}, info) && info.found && !info.hostFailed);
    req.scale = 4.0f;
    VERIFY(glyph.RasterizeGlyph(req, {pixels, sizeof(pixels)}, info) && info.found && !info.hostFailed);

    req.scale = 1.0f;
    req.pixelSize = 0;
    VERIFY(!glyph.RasterizeGlyph(req, {pixels, sizeof(pixels)}, info) && info.hostFailed);
    req.pixelSize = static_cast<uint16_t>(kMaxGlyphPixelSize + 1u);
    VERIFY(!glyph.RasterizeGlyph(req, {pixels, sizeof(pixels)}, info) && info.hostFailed);
    req.pixelSize = 24;

    // QueryFaceMetrics invalid argument checks.
    VERIFY(glyph.QueryFaceMetrics(StringView("Segoe UI"), 0, 400, 1.0f).actualFontId == 0u);
    VERIFY(glyph.QueryFaceMetrics(StringView("Segoe UI"), 24, 400, 0.0f).actualFontId == 0u);
    VERIFY(glyph.QueryFaceMetrics(StringView("Segoe UI"), 24, 400, std::numeric_limits<float>::quiet_NaN()).actualFontId == 0u);
    VERIFY(glyph.QueryFaceMetrics(StringView("bad\0fam", 7), 24, 400, 1.0f).actualFontId == 0u);

    // Embedded NUL, invalid UTF-8, and overlong family names must fail closed.
    req.family = StringView("invalid\0name", 12);
    VERIFY(!glyph.RasterizeGlyph(req, {}, info) && info.hostFailed);
    const char badUtf8Family[] = {static_cast<char>(0xFF), static_cast<char>(0xFE), '\0'};
    req.family = StringView(badUtf8Family, 2);
    VERIFY(!glyph.RasterizeGlyph(req, {pixels, sizeof(pixels)}, info) && info.hostFailed);
    char longFamily[600]{};
    memset(longFamily, 'A', sizeof(longFamily) - 1u);
    req.family = StringView(longFamily, sizeof(longFamily) - 1u);
    VERIFY(!glyph.RasterizeGlyph(req, {pixels, sizeof(pixels)}, info) && info.hostFailed);

    // Null output buffer with non-zero length must fail closed safely.
    req.family = StringView("Segoe UI");
    req.codepoint = 'M';
    VERIFY(!glyph.RasterizeGlyph(req, Span<uint8_t>(nullptr, 4096u), info) && info.hostFailed);

    // Shaped text runs (LTR, too-small buffer sentinel preservation + retry recovery, invalid UTF-8, RTL).
    {
        GlyphRasterizeRequest runReq{};
        runReq.family = StringView("Segoe UI");
        runReq.pixelSize = 28;
        runReq.scale = 1.0f;
        runReq.runUtf8 = StringView("Hello");
        pixels[0] = 0xA5u;
        VERIFY(!glyph.RasterizeGlyph(runReq, {pixels, 1}, info) && info.hostFailed && info.bitmapWidth > 0 &&
               info.bitmapHeight > 0 && pixels[0] == 0xA5u);
        const size_t runBytes =
            static_cast<size_t>(info.bitmapWidth) * static_cast<size_t>(info.bitmapHeight);
        VERIFY(runBytes > 0u && runBytes < sizeof(pixels));
        pixels[runBytes] = 0x5Au;
        VERIFY(glyph.RasterizeGlyph(runReq, {pixels, runBytes}, info) && info.found && !info.hostFailed &&
               pixels[runBytes] == 0x5Au);

        // Invalid UTF-8 in runUtf8 must fail closed.
        const char badUtf8Run[] = {static_cast<char>(0xC0), static_cast<char>(0xAF), '\0'};
        runReq.runUtf8 = StringView(badUtf8Run, 2);
        VERIFY(!glyph.RasterizeGlyph(runReq, {pixels, sizeof(pixels)}, info) && info.hostFailed);

        // Standalone space in explicit RTL run produces whitespace without host error.
        runReq.runUtf8 = StringView(" ");
        runReq.runRtl = true;
        VERIFY(glyph.RasterizeGlyph(runReq, {}, info) && info.found && info.isWhitespace && !info.hostFailed);
    }

    // Win32TextLayout multi-line buffer-retry & atomic failure-recovery (zero heap leaks).
    {
        HeapAllocator heap;
        {
            Win32TextLayout layout;
            TextLayoutRequest lr{};
            lr.family = StringView("Segoe UI");
            lr.textUtf8 = StringView("Line one wraps\nLine two here");
            lr.pixelSize = 20;
            lr.scale = 1.0f;
            lr.maxWidth = 320.0f;
            lr.maxHeight = 240.0f;
            lr.wordWrap = true;
            VERIFY(glyph.CreateTextLayout(heap.Context(), lr, layout) == TextLayoutStatus::Ok);
            VERIFY(layout.IsValid());
            VERIFY(layout.Metrics().lineCount >= 2u && layout.Metrics().clusterCount >= 10u);
            const uint32_t savedLines = layout.Metrics().lineCount;
            const uint32_t savedClusters = layout.Metrics().clusterCount;

            // CopyLineMetrics & CopyClusters insufficient-buffer retry leaves caller untouched.
            TextLineMetrics oneLine{};
            oneLine.utf16Length = 0xBEEFu;
            uint32_t reqLines = 0u;
            VERIFY(layout.CopyLineMetrics(Span<TextLineMetrics>(&oneLine, 1u), reqLines) ==
                   TextLayoutStatus::InsufficientBuffer);
            VERIFY(reqLines == savedLines && oneLine.utf16Length == 0xBEEFu);

            TextClusterInfo oneCluster{};
            oneCluster.logicalIndex = 0xCAFEu;
            uint32_t reqClusters = 0u;
            VERIFY(layout.CopyClusters(Span<TextClusterInfo>(&oneCluster, 1u), reqClusters) ==
                   TextLayoutStatus::InsufficientBuffer);
            VERIFY(reqClusters == savedClusters && oneCluster.logicalIndex == 0xCAFEu);

            // HitTestTextRange buffer-retry check across multi-line span.
            TextSelectionRect tinyRect{};
            uint32_t reqRects = 0u;
            const TextLayoutStatus rangeSt =
                layout.HitTestTextRange(0u, layout.Metrics().utf16Length, 0.0f, 0.0f,
                                        Span<TextSelectionRect>(&tinyRect, 1u), reqRects);
            VERIFY(rangeSt == TextLayoutStatus::InsufficientBuffer && reqRects >= 2u);
            TextSelectionRect rects[16]{};
            uint32_t gotRects = 0u;
            VERIFY(layout.HitTestTextRange(0u, layout.Metrics().utf16Length, 0.0f, 0.0f,
                                           Span<TextSelectionRect>(rects, 16u), gotRects) ==
                   TextLayoutStatus::Ok);
            VERIFY(gotRects == reqRects);

            // Failed CreateTextLayout (bad args, bad UTF-8, maxLines=1, maxClusters=1) preserves valid layout!
            TextLayoutRequest badLr = lr;
            badLr.textUtf8 = StringView();
            VERIFY(glyph.CreateTextLayout(heap.Context(), badLr, layout) == TextLayoutStatus::InvalidArgument);
            VERIFY(layout.IsValid() && layout.Metrics().lineCount == savedLines);

            const char badUtf8Text[] = {static_cast<char>(0xED), static_cast<char>(0xA0), static_cast<char>(0x80)};
            badLr = lr;
            badLr.textUtf8 = StringView(badUtf8Text, 3u);
            VERIFY(glyph.CreateTextLayout(heap.Context(), badLr, layout) == TextLayoutStatus::InvalidArgument);
            VERIFY(layout.IsValid() && layout.Metrics().clusterCount == savedClusters);

            VERIFY(glyph.CreateTextLayout(heap.Context(), lr, layout, 0u, 1u) ==
                   TextLayoutStatus::InsufficientBuffer);
            VERIFY(layout.IsValid() && layout.Metrics().lineCount == savedLines);

            VERIFY(glyph.CreateTextLayout(heap.Context(), lr, layout, 1u, 0u) ==
                   TextLayoutStatus::InsufficientBuffer);
            VERIFY(layout.IsValid() && layout.Metrics().clusterCount == savedClusters);

            // Move semantics & Reset.
            Win32TextLayout moved(std::move(layout));
            VERIFY(!layout.IsValid() && moved.IsValid() && moved.Metrics().lineCount == savedLines);
            moved.Reset();
            VERIFY(!moved.IsValid());
        }
        VERIFY(heap.ActiveBytes() == 0u && heap.ActiveCount() == 0u);
    }

    // Recovery check: valid ASCII & CJK rasterization succeeds cleanly after all error paths.
    req = GlyphRasterizeRequest{};
    req.family = StringView("Microsoft YaHei");
    req.codepoint = 0x661fu;
    req.pixelSize = 32;
    req.scale = 1.0f;
    VERIFY(glyph.RasterizeGlyph(req, {pixels, sizeof(pixels)}, info) && info.found && !info.hostFailed);
    req.codepoint = 'Z';
    VERIFY(glyph.RasterizeGlyph(req, {pixels, sizeof(pixels)}, info) && info.found && !info.hostFailed);

    puts("PASS Windows DirectWrite");
}
