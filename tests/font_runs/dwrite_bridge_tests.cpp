// Formal C13/C15 tests for the Windows DirectWrite complex text layout bridge
// and RGBA8 color-glyph dynamic atlas support (zero-STL).
#include "backends/null/null_device.hpp"
#include "foundation.hpp"
#include "internal/win32_glyph.hpp"

#include <math.h>
#include <stdio.h>
#include <string.h>

using namespace nova;
using namespace nova::ui;

#define TEST_CHECK(expr)                                                               \
    do {                                                                               \
        if (!(expr)) {                                                                 \
            fprintf(stderr, "dwrite_bridge_tests failure at line %d: %s\n", __LINE__, \
                    #expr);                                                            \
            return false;                                                              \
        }                                                                              \
    } while (false)

namespace {

[[nodiscard]] bool VerifyClusterHitRoundTrip(const Win32TextLayout& layout, const TextClusterInfo& c,
                                             bool trailing) noexcept {
    if (c.isNewline || !(c.width > 0.0f) || !(c.height > 0.0f)) {
        return true;
    }
    const float fraction = trailing ? 0.75f : 0.25f;
    const float x = c.leadingX + fraction * (c.trailingX - c.leadingX);
    const float y = c.top + c.height * 0.5f;
    TextHitTestResult hit{};
    TEST_CHECK(layout.HitTestPoint(x, y, hit) == TextLayoutStatus::Ok);
    TEST_CHECK(hit.isInside && hit.isText && hit.isTrailingHit == trailing);
    TEST_CHECK(hit.utf16Position == c.utf16Start && hit.utf16Length == c.utf16Length);
    TEST_CHECK(hit.utf8ByteStart == c.utf8ByteStart && hit.utf8ByteLength == c.utf8ByteLength);
    TEST_CHECK(hit.clusterIndex == c.logicalIndex && hit.bidiLevel == c.bidiLevel);
    return true;
}

[[nodiscard]] bool VerifyVisualBijection(const Win32TextLayout& layout) noexcept {
    const auto clusters = layout.Clusters();
    const auto v2l = layout.VisualToLogicalClusters();
    TEST_CHECK(clusters.Size() == v2l.Size());
    for (uint32_t i = 0u; i < static_cast<uint32_t>(clusters.Size()); ++i) {
        uint32_t visualIdx = UINT32_MAX;
        uint32_t roundTripLogical = UINT32_MAX;
        TEST_CHECK(layout.LogicalToVisualCluster(i, visualIdx));
        TEST_CHECK(visualIdx == clusters[i].visualIndex);
        TEST_CHECK(layout.VisualToLogicalCluster(visualIdx, roundTripLogical));
        TEST_CHECK(roundTripLogical == i);
    }
    // Verify line-major, non-decreasing visual X across clusters on each line.
    for (uint32_t v = 1u; v < static_cast<uint32_t>(v2l.Size()); ++v) {
        const TextClusterInfo& prev = clusters[v2l[v - 1u]];
        const TextClusterInfo& curr = clusters[v2l[v]];
        TEST_CHECK(prev.lineIndex <= curr.lineIndex);
        if (prev.lineIndex == curr.lineIndex && !prev.isNewline && !curr.isNewline) {
            const float prevLeft = prev.leadingX < prev.trailingX ? prev.leadingX : prev.trailingX;
            const float currLeft = curr.leadingX < curr.trailingX ? curr.leadingX : curr.trailingX;
            TEST_CHECK(prevLeft <= currLeft + 0.05f);
        }
    }
    return true;
}

[[nodiscard]] bool TestCombiningSurrogateEmoji(Win32GlyphRasterizer& host, AllocatorContext alloc) noexcept {
    // 1. Combining mark sequence "e\u0301X" -> 3 UTF-16 units, 4 UTF-8 bytes, 2 clusters.
    {
        TextLayoutRequest req{};
        req.family = "Segoe UI";
        req.textUtf8 = "e\xCC\x81X";
        req.pixelSize = 32;
        Win32TextLayout layout;
        TEST_CHECK(host.CreateTextLayout(alloc, req, layout) == TextLayoutStatus::Ok);
        TEST_CHECK(layout.IsValid());
        TEST_CHECK(layout.Metrics().lineCount == 1u);
        TEST_CHECK(layout.Metrics().utf16Length == 3u);
        TEST_CHECK(layout.Metrics().utf8Length == 4u);
        TEST_CHECK(layout.Metrics().clusterCount == 2u);
        TEST_CHECK(!layout.Metrics().colorReport.hasColorGlyphs);
        TEST_CHECK(layout.Metrics().colorReport.colorRunCount == 0u);
        TEST_CHECK(layout.Metrics().colorReport.detectedFormats == 0u);

        const auto clusters = layout.Clusters();
        const auto units = layout.Units();
        TEST_CHECK(clusters[0].utf16Start == 0u && clusters[0].utf16Length == 2u);
        TEST_CHECK(clusters[0].utf8ByteStart == 0u && clusters[0].utf8ByteLength == 3u);
        TEST_CHECK(clusters[1].utf16Start == 2u && clusters[1].utf16Length == 1u);
        TEST_CHECK(clusters[1].utf8ByteStart == 3u && clusters[1].utf8ByteLength == 1u);
        TEST_CHECK(layout.Metrics().runCount >= 1u && layout.Metrics().glyphCount >= 2u);
        TEST_CHECK(units[0].clusterIndex == 0u && units[1].clusterIndex == 0u && units[2].clusterIndex == 1u);
        TEST_CHECK(units[0].runIndex > 0u && units[0].runIndex == units[1].runIndex &&
                   units[0].glyphStart == units[1].glyphStart);
        TEST_CHECK(VerifyVisualBijection(layout));
        TEST_CHECK(VerifyClusterHitRoundTrip(layout, clusters[0], false));
        TEST_CHECK(VerifyClusterHitRoundTrip(layout, clusters[0], true));
        TEST_CHECK(VerifyClusterHitRoundTrip(layout, clusters[1], false));
        TEST_CHECK(VerifyClusterHitRoundTrip(layout, clusters[1], true));
    }

    // 2. Surrogate pair emoji + ASCII: "😀Z" (U+1F600 + 'Z').
    {
        TextLayoutRequest req{};
        req.family = "Segoe UI";
        req.textUtf8 = "\xF0\x9F\x98\x80Z";
        req.pixelSize = 32;
        Win32TextLayout layout;
        TEST_CHECK(host.CreateTextLayout(alloc, req, layout) == TextLayoutStatus::Ok);
        TEST_CHECK(layout.Metrics().utf16Length == 3u);
        TEST_CHECK(layout.Metrics().utf8Length == 5u);
        TEST_CHECK(layout.Metrics().clusterCount == 2u);
        TEST_CHECK(layout.Clusters()[0].utf16Start == 0u && layout.Clusters()[0].utf16Length == 2u);
        TEST_CHECK(layout.Clusters()[0].utf8ByteStart == 0u && layout.Clusters()[0].utf8ByteLength == 4u);
        TEST_CHECK(layout.Units()[0].utf8ByteStart == 0u && layout.Units()[0].utf8ByteLength == 4u);
        TEST_CHECK(layout.Units()[1].utf8ByteStart == 0u && layout.Units()[1].utf8ByteLength == 4u);
        TEST_CHECK(layout.Metrics().colorReport.hasColorGlyphs);
        TEST_CHECK(layout.Metrics().colorReport.colorRunCount >= 1u);
        TEST_CHECK(layout.Metrics().colorReport.colorLayerCount >= 2u);
        TEST_CHECK(HasColorGlyphFormat(layout.Metrics().colorReport.detectedFormats, ColorGlyphFormat::Colr));
        TEST_CHECK(VerifyVisualBijection(layout));
        TEST_CHECK(VerifyClusterHitRoundTrip(layout, layout.Clusters()[0], false));
        TEST_CHECK(VerifyClusterHitRoundTrip(layout, layout.Clusters()[0], true));

        // Direct color inspection API must agree with layout capture.
        GlyphRasterizeRequest inspectReq{};
        inspectReq.family = "Segoe UI";
        inspectReq.codepoint = 0x1F600u;
        inspectReq.pixelSize = 32;
        ColorGlyphReport inspected{};
        TEST_CHECK(host.InspectColorGlyphs(inspectReq, inspected));
        TEST_CHECK(inspected.hasColorGlyphs && inspected.colorLayerCount >= 2u);
        TEST_CHECK(HasColorGlyphFormat(inspected.detectedFormats, ColorGlyphFormat::Colr));
    }

    // 3. ZWJ emoji sequence "👨‍💻" (U+1F468 U+200D U+1F4BB).
    {
        TextLayoutRequest req{};
        req.family = "Segoe UI";
        req.textUtf8 = "\xF0\x9F\x91\xA8\xE2\x80\x8D\xF0\x9F\x92\xBB";
        req.pixelSize = 32;
        Win32TextLayout layout;
        TEST_CHECK(host.CreateTextLayout(alloc, req, layout) == TextLayoutStatus::Ok);
        TEST_CHECK(layout.Metrics().utf16Length == 5u);
        TEST_CHECK(layout.Metrics().colorReport.hasColorGlyphs);
        TEST_CHECK(layout.Metrics().colorReport.colorLayerCount >= 2u);
        TEST_CHECK(VerifyVisualBijection(layout));
    }

    printf("dwrite_bridge: combining + surrogate + color emoji inspection passed\n");
    return true;
}

[[nodiscard]] bool TestMixedBidiDirections(Win32GlyphRasterizer& host, AllocatorContext alloc) noexcept {
    struct Sample {
        const char* name;
        const char* text;
        TextReadingDirection dir;
    };
    const Sample samples[] = {
        {"he-LTR", "ABC \xD7\x90\xD7\x91\xD7\x92 123", TextReadingDirection::LeftToRight},
        {"he-RTL", "ABC \xD7\x90\xD7\x91\xD7\x92 123", TextReadingDirection::RightToLeft},
        {"ar-LTR", "ABC \xD8\xB3\xD8\xB9\xD8\xB1 123", TextReadingDirection::LeftToRight},
        {"ar-RTL", "ABC \xD8\xB3\xD8\xB9\xD8\xB1 123", TextReadingDirection::RightToLeft},
    };

    for (const Sample& s : samples) {
        TextLayoutRequest req{};
        req.family = "Segoe UI";
        req.textUtf8 = s.text;
        req.pixelSize = 32;
        req.readingDirection = s.dir;
        Win32TextLayout layout;
        TEST_CHECK(host.CreateTextLayout(alloc, req, layout) == TextLayoutStatus::Ok);
        const TextLayoutMetrics& m = layout.Metrics();
        const bool isRtl = (s.dir == TextReadingDirection::RightToLeft);
        TEST_CHECK(m.readingDirection == s.dir);
        TEST_CHECK(m.lineCount == 1u);
        TEST_CHECK(m.utf16Length == 11u);
        TEST_CHECK(m.runCount >= 3u);
        TEST_CHECK(VerifyVisualBijection(layout));

        const auto clusters = layout.Clusters();
        const auto units = layout.Units();
        for (uint32_t i = 0u; i < static_cast<uint32_t>(clusters.Size()); ++i) {
            const TextClusterInfo& c = clusters[i];
            TEST_CHECK(c.isRightToLeft == ((c.bidiLevel & 1u) != 0u));
            TEST_CHECK((c.trailingX < c.leadingX) == c.isRightToLeft);
            TEST_CHECK(fabsf(fabsf(c.trailingX - c.leadingX) - c.width) < 0.05f);
            TEST_CHECK(VerifyClusterHitRoundTrip(layout, c, false));
            TEST_CHECK(VerifyClusterHitRoundTrip(layout, c, true));

            TextCaretResult leadCaret{};
            TextCaretResult trailCaret{};
            TEST_CHECK(layout.HitTestTextPosition(c.utf16Start, false, leadCaret) == TextLayoutStatus::Ok);
            TEST_CHECK(layout.HitTestTextPosition(c.utf16Start, true, trailCaret) == TextLayoutStatus::Ok);
            TEST_CHECK(fabsf(leadCaret.x - c.leadingX) < 0.05f);
            TEST_CHECK(fabsf(trailCaret.x - c.trailingX) < 0.05f);
        }

        // Latin span [0..2] runs LTR, RTL span [4..6] runs RTL, digits [8..10] run LTR.
        const auto& cA = clusters[units[0].clusterIndex];
        const auto& cC = clusters[units[2].clusterIndex];
        const auto& cRtlFirst = clusters[units[4].clusterIndex];
        const auto& cRtlLast = clusters[units[6].clusterIndex];
        const auto& cDig1 = clusters[units[8].clusterIndex];
        const auto& cDig3 = clusters[units[10].clusterIndex];

        TEST_CHECK((cA.bidiLevel & 1u) == 0u && cA.leadingX < cC.leadingX);
        TEST_CHECK((cRtlFirst.bidiLevel & 1u) == 1u && cRtlFirst.leadingX > cRtlLast.leadingX);
        TEST_CHECK((cDig1.bidiLevel & 1u) == 0u && cDig1.leadingX < cDig3.leadingX);
        // Base direction flips relative visual ordering of Latin vs RTL vs Digits.
        TEST_CHECK((cA.leadingX > cRtlFirst.leadingX) == isRtl);
        TEST_CHECK((cA.visualIndex > cRtlFirst.visualIndex) == isRtl);
        TEST_CHECK((cDig1.visualIndex < cA.visualIndex) == isRtl);

        // Outside bounds hit-test must report isInside == false and valid position.
        const float midY = clusters[0].top + clusters[0].height * 0.5f;
        const float outsideX[2] = {m.left - 4.0f, m.left + m.widthIncludingTrailingWhitespace + 4.0f};
        for (float ox : outsideX) {
            TextHitTestResult outsideHit{};
            TEST_CHECK(layout.HitTestPoint(ox, midY, outsideHit) == TextLayoutStatus::Ok);
            TEST_CHECK(!outsideHit.isInside && outsideHit.utf16Position < m.utf16Length);
        }

        // Full range selection must produce >= 3 disjoint visual rects covering every UTF-16 unit once.
        TextSelectionRect rects[32]{};
        uint32_t rectCount = 0u;
        TEST_CHECK(layout.HitTestTextRange(0u, m.utf16Length, 0.0f, 0.0f, Span<TextSelectionRect>(rects, 32u),
                                           rectCount) == TextLayoutStatus::Ok);
        TEST_CHECK(rectCount >= 3u && rectCount <= 32u);
        bool covered[16]{};
        for (uint32_t r = 0u; r < rectCount; ++r) {
            TEST_CHECK(rects[r].utf16Start < m.utf16Length && rects[r].utf16Length > 0u);
            TEST_CHECK(rects[r].utf16Length <= m.utf16Length - rects[r].utf16Start);
            TEST_CHECK(rects[r].utf8ByteLength > 0u && rects[r].height > 0.0f);
            for (uint32_t k = 0u; k < rects[r].utf16Length; ++k) {
                const uint32_t idx = rects[r].utf16Start + k;
                TEST_CHECK(!covered[idx]);
                covered[idx] = true;
            }
        }
        for (uint32_t i = 0u; i < m.utf16Length; ++i) {
            TEST_CHECK(covered[i]);
        }
    }

    printf("dwrite_bridge: mixed LTR/RTL + digits + reading direction passed (4 cases)\n");
    return true;
}

[[nodiscard]] bool TestMultiLineLayout(Win32GlyphRasterizer& host, AllocatorContext alloc) noexcept {
    // 1. Explicit 3-line paragraph combining LTR, combining mark, Hebrew, Arabic, digits, and emoji.
    {
        TextLayoutRequest req{};
        req.family = "Segoe UI";
        req.textUtf8 = "Hello e\xCC\x81 123\nABC \xD7\x90\xD7\x91\xD7\x92 456\n\xF0\x9F\x98\x80 \xD8\xB3\xD8\xB9\xD8\xB1 789";
        req.pixelSize = 28;
        req.wordWrap = false;

        Win32TextLayout layout;
        TEST_CHECK(host.CreateTextLayout(alloc, req, layout) == TextLayoutStatus::Ok);
        TEST_CHECK(layout.Metrics().lineCount == 3u);
        TEST_CHECK(layout.Lines().Size() == 3u);
        TEST_CHECK(layout.Metrics().colorReport.hasColorGlyphs);
        TEST_CHECK(VerifyVisualBijection(layout));

        const auto lines = layout.Lines();
        TEST_CHECK(lines[0].utf16Start == 0u && lines[0].newlineLength == 1u);
        TEST_CHECK(lines[1].utf16Start == lines[0].utf16Length && lines[1].newlineLength == 1u);
        TEST_CHECK(lines[2].utf16Start == lines[1].utf16Start + lines[1].utf16Length && lines[2].newlineLength == 0u);
        TEST_CHECK(lines[0].top < lines[1].top && lines[1].top < lines[2].top);
        for (uint32_t i = 0u; i < 3u; ++i) {
            TEST_CHECK(lines[i].height > 0.0f && lines[i].baseline > 0.0f && lines[i].baseline < lines[i].height);
            TEST_CHECK(lines[i].utf8ByteLength > 0u);
        }

        // Hit-test a cluster on each of the 3 lines.
        bool hitLine[3]{};
        for (uint32_t i = 0u; i < static_cast<uint32_t>(layout.Clusters().Size()); ++i) {
            const TextClusterInfo& c = layout.Clusters()[i];
            if (!c.isNewline && c.width > 0.0f) {
                TEST_CHECK(VerifyClusterHitRoundTrip(layout, c, false));
                TEST_CHECK(VerifyClusterHitRoundTrip(layout, c, true));
                if (c.lineIndex < 3u) {
                    hitLine[c.lineIndex] = true;
                }
            }
        }
        TEST_CHECK(hitLine[0] && hitLine[1] && hitLine[2]);

        // Multi-line selection range spans all 3 vertical line bands.
        TextSelectionRect rects[64]{};
        uint32_t rectCount = 0u;
        TEST_CHECK(layout.HitTestTextRange(0u, layout.Metrics().utf16Length, 0.0f, 0.0f,
                                           Span<TextSelectionRect>(rects, 64u), rectCount) == TextLayoutStatus::Ok);
        TEST_CHECK(rectCount >= 5u);
        bool sawBand[3]{};
        for (uint32_t r = 0u; r < rectCount; ++r) {
            for (uint32_t l = 0u; l < 3u; ++l) {
                if (rects[r].top >= lines[l].top - 1.0f && rects[r].top < lines[l].top + lines[l].height) {
                    sawBand[l] = true;
                }
            }
        }
        TEST_CHECK(sawBand[0] && sawBand[1] && sawBand[2]);
    }

    // 2. Soft word-wrapped multi-line paragraph without explicit newlines.
    {
        TextLayoutRequest req{};
        req.family = "Segoe UI";
        req.textUtf8 = "NovaEngine mixed \xD8\xB3\xD8\xB9\xD8\xB1 2026 \xF0\x9F\x98\x80 layout wrapping check";
        req.pixelSize = 24;
        req.maxWidth = 180.0f;
        req.maxHeight = 1024.0f;
        req.wordWrap = true;

        Win32TextLayout layout;
        TEST_CHECK(host.CreateTextLayout(alloc, req, layout) == TextLayoutStatus::Ok);
        TEST_CHECK(layout.Metrics().lineCount >= 2u);
        TEST_CHECK(layout.Lines().Size() == layout.Metrics().lineCount);
        TEST_CHECK(layout.Metrics().colorReport.hasColorGlyphs);
        TEST_CHECK(VerifyVisualBijection(layout));
        for (uint32_t i = 1u; i < layout.Metrics().lineCount; ++i) {
            TEST_CHECK(layout.Lines()[i].top > layout.Lines()[i - 1u].top);
            TEST_CHECK(layout.Lines()[i].utf16Start ==
                       layout.Lines()[i - 1u].utf16Start + layout.Lines()[i - 1u].utf16Length);
        }
    }

    printf("dwrite_bridge: multi-line explicit + word-wrapped layout passed\n");
    return true;
}

[[nodiscard]] bool TestBufferRetryPaths(Win32GlyphRasterizer& host, AllocatorContext alloc) noexcept {
    // Establish a live layout first.
    TextLayoutRequest baseReq{};
    baseReq.family = "Segoe UI";
    baseReq.textUtf8 = "e\xCC\x81X";
    baseReq.pixelSize = 32;
    Win32TextLayout active;
    TEST_CHECK(host.CreateTextLayout(alloc, baseReq, active) == TextLayoutStatus::Ok);
    const TextClusterInfo savedCluster0 = active.Clusters()[0];

    // 1. Candidate fails with real DirectWrite GetClusterMetrics ERROR_INSUFFICIENT_BUFFER (maxClusters=1).
    TextLayoutRequest candidateReq{};
    candidateReq.family = "Segoe UI";
    candidateReq.textUtf8 = "ABC \xD7\x90\xD7\x91\xD7\x92 123\nLine 2\nLine 3";
    candidateReq.pixelSize = 28;
    TEST_CHECK(host.CreateTextLayout(alloc, candidateReq, active, /*maxClusters=*/1u, /*maxLines=*/0u) ==
               TextLayoutStatus::InsufficientBuffer);
    // Existing layout must remain 100% intact and live for hit-testing!
    TEST_CHECK(active.IsValid() && active.Metrics().clusterCount == 2u);
    TEST_CHECK(active.Clusters()[0].leadingX == savedCluster0.leadingX &&
               active.Clusters()[0].trailingX == savedCluster0.trailingX);
    TEST_CHECK(VerifyClusterHitRoundTrip(active, active.Clusters()[0], false));

    // 2. Candidate fails with real DirectWrite GetLineMetrics ERROR_INSUFFICIENT_BUFFER (maxLines=1).
    TEST_CHECK(host.CreateTextLayout(alloc, candidateReq, active, /*maxClusters=*/0u, /*maxLines=*/1u) ==
               TextLayoutStatus::InsufficientBuffer);
    TEST_CHECK(active.IsValid() && active.Metrics().clusterCount == 2u);
    TEST_CHECK(VerifyClusterHitRoundTrip(active, active.Clusters()[0], true));

    // 3. Invalid UTF-8 and missing glyph fail cleanly without clobbering active layout.
    TextLayoutRequest badUtf8Req = baseReq;
    badUtf8Req.textUtf8 = StringView("\xFF\xFE", 2u);
    TEST_CHECK(host.CreateTextLayout(alloc, badUtf8Req, active) == TextLayoutStatus::InvalidArgument);
    TEST_CHECK(active.IsValid() && active.Metrics().clusterCount == 2u);

    TextLayoutRequest missingReq = baseReq;
    missingReq.textUtf8 = "\xCD\xB8"; // U+0378 unassigned codepoint -> .notdef
    TEST_CHECK(host.CreateTextLayout(alloc, missingReq, active) == TextLayoutStatus::MissingGlyph);
    TEST_CHECK(active.IsValid() && active.Metrics().clusterCount == 2u);

    // 4. Auto-retry CreateTextLayout (maxClusters=0, maxLines=0) succeeds on the multi-line candidate.
    TEST_CHECK(host.CreateTextLayout(alloc, candidateReq, active) == TextLayoutStatus::Ok);
    TEST_CHECK(active.Metrics().lineCount == 3u && active.Metrics().clusterCount > 16u);

    // 5. CopyClusters & CopyLineMetrics buffer-retry contract.
    TextClusterInfo tinyClusters[2]{};
    tinyClusters[0].logicalIndex = 0xDEADBEEFu;
    uint32_t neededClusters = 0u;
    TEST_CHECK(active.CopyClusters(Span<TextClusterInfo>(tinyClusters, 2u), neededClusters) ==
               TextLayoutStatus::InsufficientBuffer);
    TEST_CHECK(neededClusters == active.Metrics().clusterCount);
    TEST_CHECK(tinyClusters[0].logicalIndex == 0xDEADBEEFu); // Untouched on failure.

    Array<TextClusterInfo> fullClusters(alloc);
    TEST_CHECK(fullClusters.Reserve(neededClusters));
    for (uint32_t i = 0u; i < neededClusters; ++i) {
        TEST_CHECK(fullClusters.TryPushBack(TextClusterInfo{}));
    }
    uint32_t copiedClusters = 0u;
    TEST_CHECK(active.CopyClusters(fullClusters.AsSpan(), copiedClusters) == TextLayoutStatus::Ok);
    TEST_CHECK(copiedClusters == neededClusters && fullClusters[0].utf16Start == 0u);

    TextLineMetrics tinyLines[1]{};
    uint32_t neededLines = 0u;
    TEST_CHECK(active.CopyLineMetrics(Span<TextLineMetrics>(tinyLines, 1u), neededLines) ==
               TextLayoutStatus::InsufficientBuffer);
    TEST_CHECK(neededLines == 3u);
    TextLineMetrics fullLines[4]{};
    uint32_t copiedLines = 0u;
    TEST_CHECK(active.CopyLineMetrics(Span<TextLineMetrics>(fullLines, 4u), copiedLines) == TextLayoutStatus::Ok);
    TEST_CHECK(copiedLines == 3u && fullLines[2].top > fullLines[0].top);

    // 6. HitTestTextRange genuine DirectWrite ERROR_INSUFFICIENT_BUFFER + retry.
    uint32_t neededRects = 0u;
    TEST_CHECK(active.HitTestTextRange(0u, active.Metrics().utf16Length, 0.0f, 0.0f, Span<TextSelectionRect>{},
                                       neededRects) == TextLayoutStatus::InsufficientBuffer);
    TEST_CHECK(neededRects >= 5u);
    TextSelectionRect sentinel[1]{};
    sentinel[0].utf16Start = 0xCAFEu;
    uint32_t neededRects2 = 0u;
    TEST_CHECK(active.HitTestTextRange(0u, active.Metrics().utf16Length, 0.0f, 0.0f,
                                       Span<TextSelectionRect>(sentinel, 1u),
                                       neededRects2) == TextLayoutStatus::InsufficientBuffer);
    TEST_CHECK(neededRects2 == neededRects && sentinel[0].utf16Start == 0xCAFEu);

    Array<TextSelectionRect> fullRects(alloc);
    TEST_CHECK(fullRects.Reserve(neededRects));
    for (uint32_t i = 0u; i < neededRects; ++i) {
        TEST_CHECK(fullRects.TryPushBack(TextSelectionRect{}));
    }
    uint32_t actualRects = 0u;
    TEST_CHECK(active.HitTestTextRange(0u, active.Metrics().utf16Length, 0.0f, 0.0f, fullRects.AsSpan(),
                                       actualRects) == TextLayoutStatus::Ok);
    TEST_CHECK(actualRects == neededRects);

    printf("dwrite_bridge: buffer-retry & transactional preservation passed (clusters=%u lines=%u rects=%u)\n",
           neededClusters, neededLines, neededRects);
    return true;
}

// Deterministic synthetic RGBA8 color-glyph rasterizer for testing bounded-memory
// color-page packing, pinning, GPU fence protection, and LRU generation eviction.
class SyntheticColorRasterizer final : public IGlyphRasterizer {
public:
    uint32_t glyphSide = 30u;
    uint32_t colorCalls = 0u;
    uint32_t monoCalls = 0u;

    [[nodiscard]] bool SupportsTextRuns() const noexcept override { return true; }
    [[nodiscard]] bool SupportsColorGlyphs() const noexcept override { return true; }
    [[nodiscard]] GlyphRasterizerBackend BackendKind() const noexcept override {
        return GlyphRasterizerBackend::DesktopDeterministic;
    }
    [[nodiscard]] FontFaceMetrics QueryFaceMetrics(StringView, uint16_t pixelSize, uint16_t,
                                                   float scale) const noexcept override {
        FontFaceMetrics fm{};
        fm.pixelSize = pixelSize;
        fm.scale = scale;
        return fm;
    }
    [[nodiscard]] bool RasterizeGlyph(const GlyphRasterizeRequest& request, Span<uint8_t> outR8Pixels,
                                      RasterizedGlyphInfo& outInfo) noexcept override {
        ++monoCalls;
        outInfo = {};
        const uint32_t side = 12u;
        if (outR8Pixels.Size() < side * side) {
            outInfo.bitmapWidth = static_cast<int32_t>(side);
            outInfo.bitmapHeight = static_cast<int32_t>(side);
            outInfo.hostFailed = true;
            return false;
        }
        memset(outR8Pixels.Data(), 200, side * side);
        outInfo.advancePx = static_cast<int32_t>(side);
        outInfo.bitmapWidth = static_cast<int32_t>(side);
        outInfo.bitmapHeight = static_cast<int32_t>(side);
        outInfo.bearingX = 1;
        outInfo.bearingY = static_cast<int32_t>(side);
        outInfo.actualFontId = 7u;
        outInfo.actualScale = request.scale;
        outInfo.found = true;
        return true;
    }
    [[nodiscard]] bool RasterizeColorGlyph(const GlyphRasterizeRequest& request, Span<uint8_t> outRgba8Pixels,
                                           RasterizedGlyphInfo& outInfo) noexcept override {
        ++colorCalls;
        outInfo = {};
        // Treat ASCII as monochrome so fallback path is exercised.
        if (request.runUtf8.IsEmpty() && request.codepoint < 0x1F000u) {
            outInfo.isColorGlyph = false;
            outInfo.hostFailed = false;
            return false;
        }
        const uint32_t side = glyphSide;
        const size_t bytes = static_cast<size_t>(side) * static_cast<size_t>(side) * 4u;
        outInfo.advancePx = static_cast<int32_t>(side);
        outInfo.bitmapWidth = static_cast<int32_t>(side);
        outInfo.bitmapHeight = static_cast<int32_t>(side);
        outInfo.bearingX = 0;
        outInfo.bearingY = static_cast<int32_t>(side);
        outInfo.actualFontId = 99u;
        outInfo.actualScale = request.scale;
        outInfo.pixelFormat = GlyphPixelFormat::RGBA8Unorm;
        outInfo.isColorGlyph = true;
        outInfo.colorFormatsDetected = static_cast<uint32_t>(ColorGlyphFormat::Colr);
        if (outRgba8Pixels.Size() < bytes) {
            outInfo.hostFailed = true;
            return false;
        }
        const uint8_t r = static_cast<uint8_t>(64u + ((request.codepoint * 37u) & 0xBFu));
        const uint8_t g = static_cast<uint8_t>(32u + ((request.codepoint * 73u) & 0xBFu));
        const uint8_t b = static_cast<uint8_t>(16u + ((request.codepoint * 113u) & 0xBFu));
        for (size_t i = 0u; i < static_cast<size_t>(side) * static_cast<size_t>(side); ++i) {
            outRgba8Pixels[i * 4u + 0u] = r;
            outRgba8Pixels[i * 4u + 1u] = g;
            outRgba8Pixels[i * 4u + 2u] = b;
            outRgba8Pixels[i * 4u + 3u] = 255u;
        }
        outInfo.appliedLetterSpacingPx = request.letterSpacingPx;
        outInfo.found = true;
        return true;
    }
};

[[nodiscard]] bool TestColorGlyphAtlasRealDirectWrite(Win32GlyphRasterizer& host, AllocatorContext alloc) noexcept {
    rhi::DeviceDesc devDesc{};
    devDesc.backend = rhi::BackendType::Null;
    auto devRes = rhi::NullDevice::Create(alloc, devDesc);
    TEST_CHECK(devRes.IsOk());
    Unique<rhi::NullDevice> device = std::move(devRes.Value());

    GlyphAtlasConfig cfg{};
    cfg.pageWidth = 256u;
    cfg.pageHeight = 256u;
    cfg.maxPages = 2u;
    cfg.colorPageWidth = 256u;
    cfg.colorPageHeight = 256u;
    cfg.colorMaxPages = 2u;
    cfg.colorMemoryBudgetBytes = 256u * 256u * 4u * 2u;

    DynamicGlyphAtlas atlas;
    TEST_CHECK(atlas.Initialize(alloc, cfg, device.Get()).IsOk());
    // Lazy color page allocation: zero color memory before first color glyph.
    TEST_CHECK(atlas.Stats().activeColorPageCount == 0u);
    TEST_CHECK(atlas.Stats().colorMemoryBytesAllocated == 0u);

    // 1. Real DirectWrite COLR emoji codepoint U+1F600 -> RGBA8 color page.
    GlyphKey emojiKey{};
    emojiKey.fontFamilyHash = 1u;
    emojiKey.codepoint = 0x1F600u;
    emojiKey.pixelSize = 36u;
    const AtlasGlyphEntry emojiEntry = atlas.ResolveColorGlyph(emojiKey, "Segoe UI", host);
    TEST_CHECK(!emojiEntry.isPlaceholder);
    TEST_CHECK(emojiEntry.isColorGlyph && emojiEntry.pixelFormat == GlyphPixelFormat::RGBA8Unorm);
    TEST_CHECK(emojiEntry.bitmapWidth > 0 && emojiEntry.bitmapHeight > 0);
    TEST_CHECK(atlas.Stats().activeColorPageCount == 1u);
    TEST_CHECK(atlas.Stats().colorMemoryBytesAllocated == 256u * 256u * 4u);

    // Verify genuine multi-channel color pixels (R != G or G != B) & clean 1px padding border.
    const Span<const uint8_t> rgbaPage = atlas.PagePixelsRgba8(emojiEntry.pageIndex);
    TEST_CHECK(rgbaPage.Size() == 256u * 256u * 4u);
    uint32_t nonZeroAlpha = 0u;
    uint32_t chromaticPixels = 0u;
    for (int32_t y = 0; y < emojiEntry.bitmapHeight; ++y) {
        for (int32_t x = 0; x < emojiEntry.bitmapWidth; ++x) {
            const size_t off =
                (static_cast<size_t>(emojiEntry.atlasY + static_cast<uint32_t>(y)) * 256u +
                 static_cast<size_t>(emojiEntry.atlasX + static_cast<uint32_t>(x))) *
                4u;
            const uint8_t r = rgbaPage[off + 0u];
            const uint8_t g = rgbaPage[off + 1u];
            const uint8_t b = rgbaPage[off + 2u];
            const uint8_t a = rgbaPage[off + 3u];
            if (a > 0u) {
                ++nonZeroAlpha;
                if (r != g || g != b) {
                    ++chromaticPixels;
                }
            }
        }
    }
    TEST_CHECK(nonZeroAlpha > 0u && chromaticPixels > 0u);
    // Top padding row above glyph must be zeroed to prevent bilinear bleed.
    if (emojiEntry.atlasY > 0u) {
        const size_t padRowOff =
            (static_cast<size_t>(emojiEntry.atlasY - 1u) * 256u + static_cast<size_t>(emojiEntry.atlasX)) * 4u;
        for (int32_t x = 0; x < emojiEntry.bitmapWidth; ++x) {
            TEST_CHECK(rgbaPage[padRowOff + static_cast<size_t>(x) * 4u + 3u] == 0u);
        }
    }

    // 2. Real DirectWrite ZWJ color emoji run "👨‍💻" -> RGBA8 color page.
    GlyphKey runKey{};
    runKey.fontFamilyHash = 1u;
    runKey.pixelSize = 36u;
    const AtlasGlyphEntry zwjEntry =
        atlas.ResolveColorRun(runKey, "Segoe UI", host, "\xF0\x9F\x91\xA8\xE2\x80\x8D\xF0\x9F\x92\xBB", false);
    TEST_CHECK(!zwjEntry.isPlaceholder && zwjEntry.isColorGlyph &&
               zwjEntry.pixelFormat == GlyphPixelFormat::RGBA8Unorm);

    // 3. Monochrome ASCII 'A' via ResolveColorGlyph must fall back cleanly to R8Unorm.
    GlyphKey asciiKey{};
    asciiKey.fontFamilyHash = 1u;
    asciiKey.codepoint = 'A';
    asciiKey.pixelSize = 32u;
    const AtlasGlyphEntry asciiEntry = atlas.ResolveColorGlyph(asciiKey, "Segoe UI", host);
    TEST_CHECK(!asciiEntry.isPlaceholder && !asciiEntry.isColorGlyph &&
               asciiEntry.pixelFormat == GlyphPixelFormat::R8Unorm);

    // 4. FlushDirtyUploads uploads both R8 page 0 and RGBA8 color page 0 through NullDevice.
    rhi::SubmissionToken uploadToken{};
    const auto flushRes = atlas.FlushDirtyUploads(&uploadToken);
    TEST_CHECK(flushRes.IsOk() && flushRes.Value() == 2u && uploadToken.IsValid());
    TEST_CHECK(atlas.LastFlushedDirtyRects().Size() == 1u);
    TEST_CHECK(atlas.LastFlushedColorDirtyRects().Size() == 1u);
    TEST_CHECK(atlas.Stats().colorDirtyUploadCount == 1u && atlas.Stats().colorDirtyUploadBytes > 0u);
    TEST_CHECK(atlas.GetColorPageInfo(0u).rhiTexture.IsValid());
    TEST_CHECK(atlas.GetColorPageInfo(0u).pixelFormat == GlyphPixelFormat::RGBA8Unorm);
    TEST_CHECK(atlas.IsColorPageInFlight(0u));
    device->CompleteAllSubmissions();
    TEST_CHECK(!atlas.IsColorPageInFlight(0u));

    // 5. RebindDevice preserves color page CPU pixels and marks color page dirty for re-upload.
    TEST_CHECK(atlas.RebindDevice(device.Get()).IsOk());
    TEST_CHECK(atlas.GetColorPageInfo(0u).dirty);
    const auto reuploadRes = atlas.FlushDirtyUploads();
    TEST_CHECK(reuploadRes.IsOk() && reuploadRes.Value() == 2u);
    device->CompleteAllSubmissions();

    atlas.Shutdown();
    printf("dwrite_bridge: real DirectWrite COLR RGBA8 atlas packing & RHI upload passed (chromaticPx=%u)\n",
           chromaticPixels);
    return true;
}

[[nodiscard]] bool TestColorGlyphAtlasEvictionAndBudget(AllocatorContext alloc) noexcept {
    rhi::DeviceDesc devDesc{};
    devDesc.backend = rhi::BackendType::Null;
    auto devRes = rhi::NullDevice::Create(alloc, devDesc);
    TEST_CHECK(devRes.IsOk());
    Unique<rhi::NullDevice> device = std::move(devRes.Value());

    // Configure 4 max color pages, but cap memory budget to exactly 2 pages (128x128x4 * 2 = 131072 B).
    // Each 30x30 glyph with 1px padding takes 31x31 -> 4x4 = 16 glyphs per 128x128 page.
    GlyphAtlasConfig cfg{};
    cfg.pageWidth = 128u;
    cfg.pageHeight = 128u;
    cfg.maxPages = 2u;
    cfg.colorPageWidth = 128u;
    cfg.colorPageHeight = 128u;
    cfg.colorMaxPages = 4u;
    cfg.colorMemoryBudgetBytes = 128u * 128u * 4u * 2u;

    DynamicGlyphAtlas atlas;
    TEST_CHECK(atlas.Initialize(alloc, cfg, device.Get()).IsOk());
    SyntheticColorRasterizer synth;
    synth.glyphSide = 30u;

    auto makeColorKey = [](uint32_t idx) noexcept {
        GlyphKey k{};
        k.fontFamilyHash = 5u;
        k.codepoint = 0x1F300u + idx;
        k.pixelSize = 30u;
        return k;
    };

    // Frame 1: fill color page 0 (16 glyphs).
    atlas.BeginFrame(1u);
    for (uint32_t i = 0u; i < 16u; ++i) {
        bool evicted = false;
        const auto e = atlas.ResolveColorGlyph(makeColorKey(i), "Emoji", synth, &evicted);
        TEST_CHECK(!e.isPlaceholder && e.isColorGlyph && e.pageIndex == 0u && !evicted);
    }
    TEST_CHECK(atlas.Stats().activeColorPageCount == 1u);
    TEST_CHECK(atlas.Stats().colorMemoryBytesAllocated == 128u * 128u * 4u);

    // Frame 2: fill color page 1 (16 more glyphs).
    atlas.BeginFrame(2u);
    for (uint32_t i = 16u; i < 32u; ++i) {
        bool evicted = false;
        const auto e = atlas.ResolveColorGlyph(makeColorKey(i), "Emoji", synth, &evicted);
        TEST_CHECK(!e.isPlaceholder && e.isColorGlyph && e.pageIndex == 1u && !evicted);
    }
    TEST_CHECK(atlas.Stats().activeColorPageCount == 2u);
    TEST_CHECK(atlas.Stats().colorMemoryBytesAllocated == cfg.colorMemoryBudgetBytes);

    // Flush uploads and keep the upload token IN-FLIGHT on NullDevice.
    rhi::SubmissionToken uploadToken{};
    TEST_CHECK(atlas.FlushDirtyUploads(&uploadToken).IsOk());
    TEST_CHECK(atlas.IsColorPageInFlight(0u) && atlas.IsColorPageInFlight(1u));

    // Frame 3: both color pages are in-flight on GPU -> eviction MUST be blocked (placeholder fallback),
    // and memory budget MUST NOT be exceeded by allocating color page 2!
    atlas.BeginFrame(3u);
    {
        bool evicted = false;
        const auto blocked = atlas.ResolveColorGlyph(makeColorKey(32u), "Emoji", synth, &evicted);
        TEST_CHECK(blocked.isPlaceholder && !evicted);
        TEST_CHECK(atlas.Stats().colorInFlightEvictionBlockedCount >= 1u);
        TEST_CHECK(atlas.Stats().colorAtlasFullCount >= 1u);
        TEST_CHECK(atlas.Stats().activeColorPageCount == 2u);
        TEST_CHECK(atlas.Stats().colorMemoryBytesAllocated <= cfg.colorMemoryBudgetBytes);
    }

    // Complete GPU uploads, then protect both pages with reader pins.
    device->CompleteAllSubmissions();
    const uint32_t gen0 = atlas.ColorPageGeneration(0u);
    const uint32_t gen1 = atlas.ColorPageGeneration(1u);
    TEST_CHECK(atlas.PinColorPage(0u, gen0));
    TEST_CHECK(atlas.PinColorPage(1u, gen1));

    // Stale generation notify must be rejected; valid generation notify accepted.
    TEST_CHECK(!atlas.NotifyColorPageSubmitted(0u, gen0 + 99u, uploadToken));
    TEST_CHECK(atlas.Stats().rejectedPageSubmissions >= 1u);
    TEST_CHECK(atlas.NotifyColorPageSubmitted(0u, gen0, uploadToken));

    // Frame 4: both pages pinned by readers -> eviction MUST be blocked!
    atlas.BeginFrame(4u);
    {
        bool evicted = false;
        const auto blocked = atlas.ResolveColorGlyph(makeColorKey(33u), "Emoji", synth, &evicted);
        TEST_CHECK(blocked.isPlaceholder && !evicted);
        TEST_CHECK(atlas.Stats().colorReaderEvictionBlockedCount >= 1u);
        TEST_CHECK(atlas.ColorPageGeneration(0u) == gen0 && atlas.ColorPageGeneration(1u) == gen1);
    }

    // Unpin page 0 (keeping page 1 pinned). Frame 5 must evict LRU page 0 and bump page 0 generation!
    atlas.UnpinColorPage(0u, gen0);
    atlas.BeginFrame(5u);
    {
        bool evicted = false;
        const auto entry = atlas.ResolveColorGlyph(makeColorKey(34u), "Emoji", synth, &evicted);
        TEST_CHECK(!entry.isPlaceholder && entry.isColorGlyph);
        TEST_CHECK(evicted);
        TEST_CHECK(entry.pageIndex == 0u);
        TEST_CHECK(entry.pageGeneration == gen0 + 1u);
        TEST_CHECK(atlas.ColorPageGeneration(0u) == gen0 + 1u);
        TEST_CHECK(atlas.ColorPageGeneration(1u) == gen1);
        TEST_CHECK(atlas.Stats().colorPagesEvicted == 1u);
        TEST_CHECK(atlas.Stats().colorPageGenerationBumps == 1u);
        TEST_CHECK(atlas.Stats().colorMemoryBytesAllocated <= cfg.colorMemoryBudgetBytes);
        // R8 pages must be completely unaffected by color-page eviction.
        TEST_CHECK(atlas.Stats().pagesEvicted == 0u);
        // Color page 1 entries (16) + 1 newly packed entry on page 0 = 17 live color glyphs.
        TEST_CHECK(atlas.Stats().liveColorGlyphCount == 17u);
    }

    // InvalidateCodepoint removes color glyph entries cleanly.
    TEST_CHECK(atlas.InvalidateCodepoint(makeColorKey(34u).codepoint) == 1u);
    TEST_CHECK(atlas.Stats().liveColorGlyphCount == 16u);

    atlas.UnpinColorPage(1u, gen1);
    atlas.Shutdown();
    printf("dwrite_bridge: color-glyph atlas budget, fencing & LRU generation eviction passed\n");
    return true;
}

} // namespace

#define MAIN_CHECK(expr)                                                               \
    do {                                                                               \
        if (!(expr)) {                                                                 \
            fprintf(stderr, "dwrite_bridge_tests failure at line %d: %s\n", __LINE__, \
                    #expr);                                                            \
            return 1;                                                                  \
        }                                                                              \
    } while (false)

int main() {
    HeapAllocator heap;
    {
        Win32GlyphRasterizer host;
        MAIN_CHECK(host.Open() && host.SupportsTextRuns() && host.SupportsColorGlyphs());
        MAIN_CHECK(TestCombiningSurrogateEmoji(host, heap.Context()));
        MAIN_CHECK(TestMixedBidiDirections(host, heap.Context()));
        MAIN_CHECK(TestMultiLineLayout(host, heap.Context()));
        MAIN_CHECK(TestBufferRetryPaths(host, heap.Context()));
        MAIN_CHECK(TestColorGlyphAtlasRealDirectWrite(host, heap.Context()));
        MAIN_CHECK(TestColorGlyphAtlasEvictionAndBudget(heap.Context()));
    }
    MAIN_CHECK(heap.ActiveCount() == 0u && heap.InvalidDeallocationCount() == 0u);
    printf("NOVA_DWRITE_BRIDGE_TESTS_PASS\n");
    return 0;
}
