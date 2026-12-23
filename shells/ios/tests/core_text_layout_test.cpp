#include "core_text_layout.hpp"

#include <math.h>
#include <stdio.h>
#include <string.h>

using namespace nova;
using namespace nova::ios_host;

#define CHECK(expr)                                                               \
    do {                                                                          \
        if (!(expr)) {                                                            \
            printf("core_text_layout_test failed at %d: %s\n", __LINE__, #expr);  \
            return false;                                                         \
        }                                                                         \
    } while (false)

namespace {

bool TestUtf8Utf16ClusterMapping() {
    // 1. ASCII + combining mark + CJK + astral Color Emoji (U+1F600 = 4 UTF-8 bytes, 2 UTF-16 units).
    // "e\u0301中😀A"
    // Byte offsets: 'e'[0], '\u0301'[1..2], '中'[3..5], '😀'[6..9], 'A'[10], end=11
    // UTF-16 units: 'e'[0], '\u0301'[1], '中'[2], hi[3], lo[4], 'A'[5], len=6
    const char mixed[] = "e\xCC\x81\xE4\xB8\xAD\xF0\x9F\x98\x80" "A";
    const StringView sv(mixed, sizeof(mixed) - 1u);
    CHECK(sv.Size() == 11u);

    uint32_t u16ToU8[32]{};
    uint32_t u16Len = 0u;
    CHECK(BuildUtf8Utf16Map(sv, {u16ToU8, 32u}, u16Len));
    CHECK(u16Len == 6u);
    CHECK(u16ToU8[0] == 0u);
    CHECK(u16ToU8[1] == 1u);
    CHECK(u16ToU8[2] == 3u);
    CHECK(u16ToU8[3] == 6u);
    CHECK(u16ToU8[4] == 6u); // Low surrogate maps to lead UTF-8 byte of scalar.
    CHECK(u16ToU8[5] == 10u);
    CHECK(u16ToU8[6] == 11u);

    // Mid-surrogate snapping (index 4 -> leading snaps to 6, trailing snaps to 10).
    bool clamped = false;
    CHECK(Utf16IndexToUtf8Byte({u16ToU8, u16Len + 1u}, u16Len, 4, false, clamped) == 6u && clamped);
    CHECK(Utf16IndexToUtf8Byte({u16ToU8, u16Len + 1u}, u16Len, 4, true, clamped) == 10u && clamped);
    // Out-of-range UTF-16 indices clamp cleanly.
    CHECK(Utf16IndexToUtf8Byte({u16ToU8, u16Len + 1u}, u16Len, -5, false, clamped) == 0u && clamped);
    CHECK(Utf16IndexToUtf8Byte({u16ToU8, u16Len + 1u}, u16Len, 99, false, clamped) == 11u && clamped);
    CHECK(Utf16IndexToUtf8Byte({u16ToU8, u16Len + 1u}, u16Len, 6, false, clamped) == 11u && !clamped);

    // Reverse UTF-8 -> UTF-16 mapping + mid-scalar continuation byte clamping.
    uint32_t u16Idx = 0u;
    CHECK(Utf8ByteToUtf16Index(sv, 0u, u16Idx, clamped) && u16Idx == 0u && !clamped);
    CHECK(Utf8ByteToUtf16Index(sv, 3u, u16Idx, clamped) && u16Idx == 2u && !clamped);
    CHECK(Utf8ByteToUtf16Index(sv, 6u, u16Idx, clamped) && u16Idx == 3u && !clamped);
    CHECK(Utf8ByteToUtf16Index(sv, 8u, u16Idx, clamped) && u16Idx == 3u && clamped); // Inside 4-byte emoji.
    CHECK(Utf8ByteToUtf16Index(sv, 10u, u16Idx, clamped) && u16Idx == 5u && !clamped);
    CHECK(Utf8ByteToUtf16Index(sv, 11u, u16Idx, clamped) && u16Idx == 6u && !clamped);
    CHECK(Utf8ByteToUtf16Index(sv, 500u, u16Idx, clamped) && u16Idx == 6u && clamped);

    // Reject invalid UTF-8 (overlong, lone surrogate, truncated, > U+10FFFF).
    uint32_t badBuf[8]{};
    uint32_t badLen = 99u;
    CHECK(!BuildUtf8Utf16Map(StringView("\xC0\xAF", 2u), {badBuf, 8u}, badLen) && badLen == 0u);
    CHECK(!BuildUtf8Utf16Map(StringView("\xED\xA0\x80", 3u), {badBuf, 8u}, badLen) && badLen == 0u);
    CHECK(!BuildUtf8Utf16Map(StringView("\xF0\x9F\x98", 3u), {badBuf, 8u}, badLen) && badLen == 0u);
    CHECK(!BuildUtf8Utf16Map(StringView("\xF4\x90\x80\x80", 4u), {badBuf, 8u}, badLen) && badLen == 0u);

    // ExtractClustersFromRunIndices on combining mark + surrogate pair (LTR run):
    // CoreText emits glyph indices [0, 0, 2, 3, 5] (2 glyphs for e+combining at 0, 1 for '中' at 2,
    // 1 color glyph for '😀' at 3 spanning [3,5), 1 for 'A' at 5).
    const int64_t ltrIndices[] = {0, 0, 2, 3, 5};
    CoreTextClusterInfo clusters[16]{};
    uint32_t clusterCount = 0u, required = 0u;
    CHECK(ExtractClustersFromRunIndices({ltrIndices, 5u}, 0u, 0u, 0u, 6u, false, false,
                                        {u16ToU8, u16Len + 1u}, u16Len, {clusters, 16u}, clusterCount, required));
    CHECK(clusterCount == 4u && required == 4u);
    CHECK(clusters[0].utf16Start == 0u && clusters[0].utf16Length == 2u && clusters[0].utf8Start == 0u &&
          clusters[0].utf8Length == 3u && clusters[0].glyphStart == 0u && clusters[0].glyphCount == 2u);
    CHECK(clusters[1].utf16Start == 2u && clusters[1].utf16Length == 1u && clusters[1].utf8Start == 3u &&
          clusters[1].utf8Length == 3u && clusters[1].glyphStart == 2u && clusters[1].glyphCount == 1u);
    CHECK(clusters[2].utf16Start == 3u && clusters[2].utf16Length == 2u && clusters[2].utf8Start == 6u &&
          clusters[2].utf8Length == 4u && clusters[2].glyphStart == 3u && clusters[2].glyphCount == 1u);
    CHECK(clusters[3].utf16Start == 5u && clusters[3].utf16Length == 1u && clusters[3].utf8Start == 10u &&
          clusters[3].utf8Length == 1u && clusters[3].glyphStart == 4u && clusters[3].glyphCount == 1u);

    // ExtractClustersFromRunIndices on RTL Arabic run ("سعر", 3 UTF-16 units, 6 UTF-8 bytes)
    // where CoreText CTRunGetStringIndices emits glyphs in visual order [2, 1, 0].
    const char arabic[] = "\xD8\xB3\xD8\xB9\xD8\xB1";
    const StringView arSv(arabic, sizeof(arabic) - 1u);
    CHECK(BuildUtf8Utf16Map(arSv, {u16ToU8, 32u}, u16Len) && u16Len == 3u);
    const int64_t rtlIndices[] = {2, 1, 0};
    CHECK(ExtractClustersFromRunIndices({rtlIndices, 3u}, 0u, 1u, 0u, 3u, true, false,
                                        {u16ToU8, u16Len + 1u}, u16Len, {clusters, 16u}, clusterCount, required));
    CHECK(clusterCount == 3u && required == 3u);
    CHECK(clusters[0].utf16Start == 0u && clusters[0].utf8Start == 0u && clusters[0].utf8Length == 2u &&
          clusters[0].glyphStart == 2u && clusters[0].isRtl);
    CHECK(clusters[1].utf16Start == 1u && clusters[1].utf8Start == 2u && clusters[1].utf8Length == 2u &&
          clusters[1].glyphStart == 1u && clusters[1].isRtl);
    CHECK(clusters[2].utf16Start == 2u && clusters[2].utf8Start == 4u && clusters[2].utf8Length == 2u &&
          clusters[2].glyphStart == 0u && clusters[2].isRtl);

    // Out-of-range glyph string index rejected cleanly.
    const int64_t badIndices[] = {0, 9};
    CHECK(!ExtractClustersFromRunIndices({badIndices, 2u}, 0u, 1u, 0u, 3u, false, false,
                                         {u16ToU8, u16Len + 1u}, u16Len, {clusters, 16u}, clusterCount, required));
    // Insufficient output cluster buffer reports required count and returns false.
    CHECK(!ExtractClustersFromRunIndices({rtlIndices, 3u}, 0u, 1u, 0u, 3u, true, false,
                                         {u16ToU8, u16Len + 1u}, u16Len, {clusters, 2u}, clusterCount, required));
    CHECK(required == 3u && clusterCount == 0u);

    // Color-emoji symbolic trait detection matches Apple kCTFontTraitColorGlyphs (1 << 13).
    CHECK(IsColorEmojiFontTraits(kCoreTextFontTraitColorGlyphs));
    CHECK(IsColorEmojiFontTraits(kCoreTextFontTraitColorGlyphs | 0x03u));
    CHECK(!IsColorEmojiFontTraits(0u));
    CHECK(!IsColorEmojiFontTraits(0x03u));
    return true;
}

bool TestBidiRunSortingAndSelection() {
    // Mixed BiDi paragraph "ABC אבג 123" in base RTL mode:
    // Logical runs: [0..4) "ABC " LTR, [4..8) "אבג " RTL, [8..11) "123" LTR
    // Visual left-to-right order in RTL paragraph: "123" (x=0), "אבג " (x=30), "ABC " (x=70)
    CoreTextRunInfo runs[3]{};
    runs[0].utf16Start = 0u;
    runs[0].utf16Length = 4u;
    runs[0].originX = 70.0f;
    runs[0].advanceWidth = 40.0f;
    runs[0].flags = static_cast<uint8_t>(CoreTextRunFlags::None);

    runs[1].utf16Start = 4u;
    runs[1].utf16Length = 4u;
    runs[1].originX = 30.0f;
    runs[1].advanceWidth = 40.0f;
    runs[1].flags = static_cast<uint8_t>(CoreTextRunFlags::RightToLeft);

    runs[2].utf16Start = 8u;
    runs[2].utf16Length = 3u;
    runs[2].originX = 0.0f;
    runs[2].advanceWidth = 30.0f;
    runs[2].flags = static_cast<uint8_t>(CoreTextRunFlags::HasColorGlyphs);

    SortCoreTextRunsVisual({runs, 3u}, /*baseRtl=*/true);
    CHECK(runs[0].utf16Start == 8u && runs[0].visualOrder == 0u && runs[0].HasColorGlyphs());
    CHECK(runs[1].utf16Start == 4u && runs[1].visualOrder == 1u && runs[1].IsRtl());
    CHECK(runs[2].utf16Start == 0u && runs[2].visualOrder == 2u && !runs[2].IsRtl());

    SortCoreTextRunsLogical({runs, 3u});
    CHECK(runs[0].utf16Start == 0u && runs[1].utf16Start == 4u && runs[2].utf16Start == 8u);

    // Visual tie-breaking respects baseRtl when two zero-width runs share identical originX.
    CoreTextRunInfo tied[2]{};
    tied[0].utf16Start = 0u;
    tied[0].originX = 10.0f;
    tied[1].utf16Start = 2u;
    tied[1].originX = 10.0f;
    SortCoreTextRunsVisual({tied, 2u}, /*baseRtl=*/true);
    CHECK(tied[0].utf16Start == 2u && tied[1].utf16Start == 0u);
    SortCoreTextRunsVisual({tied, 2u}, /*baseRtl=*/false);
    CHECK(tied[0].utf16Start == 0u && tied[1].utf16Start == 2u);

    // BiDi selection rects across mixed LTR + RTL clusters:
    // Logical clusters:
    //   c0: LTR u8=[0,1) visual [0, 10]
    //   c1: LTR u8=[1,2) visual [10, 20]
    //   c2: RTL u8=[2,4) visual [40, 30] (leading=40, trailing=30)
    //   c3: RTL u8=[4,6) visual [30, 20] (leading=30, trailing=20)
    CoreTextClusterInfo clusters[4]{};
    clusters[0] = {0u, 0u, 0u, 1u, 0u, 1u, 0u, 1u, 0.0f, 10.0f, false, false};
    clusters[1] = {0u, 0u, 1u, 1u, 1u, 1u, 1u, 1u, 10.0f, 20.0f, false, false};
    clusters[2] = {0u, 1u, 2u, 1u, 2u, 2u, 1u, 1u, 40.0f, 30.0f, true, false};
    clusters[3] = {0u, 1u, 3u, 1u, 4u, 2u, 0u, 1u, 30.0f, 20.0f, true, false};

    // Logical selection [1, 4) selects c1 (visual [10,20] LTR) and c2 (visual [30,40] RTL) -> 2 disjoint visual rects!
    CoreTextSelectionRect rects[8]{};
    uint32_t rectCount = 0u;
    CHECK(BuildSelectionRectsFromClusters({clusters, 4u}, 0u, 4.0f, 20.0f, 1u, 4u, {rects, 8u}, rectCount));
    CHECK(rectCount == 2u);
    CHECK(fabsf(rects[0].x - 10.0f) < 0.01f && fabsf(rects[0].width - 10.0f) < 0.01f && !rects[0].isRtl);
    CHECK(fabsf(rects[1].x - 30.0f) < 0.01f && fabsf(rects[1].width - 10.0f) < 0.01f && rects[1].isRtl);

    // Reversed logical selection [4, 1) produces identical rects.
    uint32_t revCount = 0u;
    CHECK(BuildSelectionRectsFromClusters({clusters, 4u}, 0u, 4.0f, 20.0f, 4u, 1u, {rects, 8u}, revCount));
    CHECK(revCount == 2u);

    // Full RTL selection [2, 6) merges c2+c3 into one contiguous visual rect [20, 40].
    CHECK(BuildSelectionRectsFromClusters({clusters, 4u}, 0u, 4.0f, 20.0f, 2u, 6u, {rects, 8u}, rectCount));
    CHECK(rectCount == 1u && fabsf(rects[0].x - 20.0f) < 0.01f && fabsf(rects[0].width - 20.0f) < 0.01f &&
          rects[0].isRtl);
    return true;
}

bool TestCaretClampingAndHitTesting() {
    // 1. Caret X clamping (NaN, -Inf, +Inf, negative, past line width).
    bool clamped = false;
    CHECK(ClampCoreTextCaretX(NAN, 5.0f, 100.0f, clamped) == 5.0f && clamped);
    CHECK(ClampCoreTextCaretX(INFINITY, 5.0f, 100.0f, clamped) == 5.0f && clamped);
    CHECK(ClampCoreTextCaretX(-10.0f, 5.0f, 100.0f, clamped) == 5.0f && clamped);
    CHECK(ClampCoreTextCaretX(250.0f, 5.0f, 100.0f, clamped) == 105.0f && clamped);
    CHECK(ClampCoreTextCaretX(42.5f, 5.0f, 100.0f, clamped) == 42.5f && !clamped);

    // 2. Multi-line CTFrame bottom-up -> top-down UI coordinate conversion.
    float top = 0.0f, baseY = 0.0f, lineH = 0.0f;
    ConvertCoreTextLineOriginToTopDown(/*frameHeight=*/100.0f, /*ctOriginY=*/80.0f, /*ascent=*/16.0f,
                                       /*descent=*/4.0f, /*leading=*/2.0f, top, baseY, lineH);
    CHECK(fabsf(baseY - 20.0f) < 0.01f && fabsf(top - 4.0f) < 0.01f && fabsf(lineH - 22.0f) < 0.01f);

    // 3. BiDi-aware HitTestClustersAtX:
    //   c0: LTR u8=[0,1) visual [0, 10]
    //   c1: RTL u8=[1,3) visual [30, 20] (leading=30, trailing=20)
    //   c2: RTL u8=[3,5) visual [20, 10] (leading=20, trailing=10)
    CoreTextClusterInfo clusters[3]{};
    clusters[0] = {0u, 0u, 0u, 1u, 0u, 1u, 0u, 1u, 0.0f, 10.0f, false, false};
    clusters[1] = {0u, 1u, 1u, 1u, 1u, 2u, 1u, 1u, 30.0f, 20.0f, true, false};
    clusters[2] = {0u, 1u, 2u, 1u, 3u, 2u, 0u, 1u, 20.0f, 10.0f, true, false};

    CoreTextCaretResult caret{};
    // Left half of LTR c0 (x=2.5) -> leading edge (u8=0, x=0).
    HitTestClustersAtX({clusters, 3u}, 2.5f, 0u, 0.0f, 0.0f, 20.0f, 0u, 0u, false, caret);
    CHECK(!caret.clamped && !caret.isTrailing && caret.utf8ByteOffset == 0u && fabsf(caret.x - 0.0f) < 0.01f);

    // Right half of LTR c0 (x=7.5) -> trailing edge (u8=1, x=10).
    HitTestClustersAtX({clusters, 3u}, 7.5f, 0u, 0.0f, 0.0f, 20.0f, 0u, 0u, false, caret);
    CHECK(!caret.clamped && caret.isTrailing && caret.utf8ByteOffset == 1u && fabsf(caret.x - 10.0f) < 0.01f);

    // Right half of RTL c1 (x=27.5, closer to leading=30) -> leading edge (u8=1, x=30).
    HitTestClustersAtX({clusters, 3u}, 27.5f, 0u, 0.0f, 0.0f, 20.0f, 0u, 0u, false, caret);
    CHECK(!caret.clamped && caret.isRtl && !caret.isTrailing && caret.utf8ByteOffset == 1u &&
          fabsf(caret.x - 30.0f) < 0.01f);

    // Left half of RTL c1 (x=22.5, closer to trailing=20) -> trailing edge (u8=3, x=20).
    HitTestClustersAtX({clusters, 3u}, 22.5f, 0u, 0.0f, 0.0f, 20.0f, 0u, 0u, false, caret);
    CHECK(!caret.clamped && caret.isRtl && caret.isTrailing && caret.utf8ByteOffset == 3u &&
          fabsf(caret.x - 20.0f) < 0.01f);

    // Far left out-of-bounds clamps to visual left edge (c0 leading = 0).
    HitTestClustersAtX({clusters, 3u}, -50.0f, 0u, 0.0f, 0.0f, 20.0f, 0u, 0u, false, caret);
    CHECK(caret.clamped && caret.utf8ByteOffset == 0u && fabsf(caret.x - 0.0f) < 0.01f);

    // Far right out-of-bounds clamps to visual right edge (c1 RTL leading = u8=1, x=30).
    HitTestClustersAtX({clusters, 3u}, 150.0f, 0u, 0.0f, 0.0f, 20.0f, 0u, 0u, false, caret);
    CHECK(caret.clamped && caret.isRtl && !caret.isTrailing && caret.utf8ByteOffset == 1u &&
          fabsf(caret.x - 30.0f) < 0.01f);

    // Empty cluster span clamps safely to line origin.
    HitTestClustersAtX({}, 12.0f, 2u, 4.0f, 24.0f, 18.0f, 10u, 8u, true, caret);
    CHECK(caret.clamped && caret.lineIndex == 2u && caret.utf8ByteOffset == 10u && caret.utf16Index == 8u &&
          fabsf(caret.x - 4.0f) < 0.01f);
    return true;
}

} // namespace

int main() {
    if (!TestUtf8Utf16ClusterMapping()) return 1;
    if (!TestBidiRunSortingAndSelection()) return 1;
    if (!TestCaretClampingAndHitTesting()) return 1;
    printf("iOS CoreText portable layout contract PASS (UTF-16<->UTF-8 clusters, BiDi sorting, selection rects, caret clamping, color-emoji traits; HOST CONTRACT ONLY)\n");
    return 0;
}
