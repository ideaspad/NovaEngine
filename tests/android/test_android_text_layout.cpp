#define NOVA_ANDROID_FONT_HAS_JNI 0
#include "android_font.hpp"

#include <math.h>
#include <stdio.h>
#include <string.h>

using namespace nova;
using namespace nova::android_game;

#define CHECK(expr)                                                                  \
    do {                                                                             \
        if (!(expr)) {                                                               \
            printf("test_android_text_layout failed at %d: %s\n", __LINE__, #expr);  \
            return false;                                                            \
        }                                                                            \
    } while (false)

namespace {

bool TestUtf8Utf16MappingAndValidation() {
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
    CHECK(u16ToU8[4] == 6u);
    CHECK(u16ToU8[5] == 10u);
    CHECK(u16ToU8[6] == 11u);

    // Mid-surrogate snapping (index 4 -> leading snaps to 6, trailing snaps to 10).
    bool clamped = false;
    CHECK(Utf16IndexToUtf8Byte({u16ToU8, u16Len + 1u}, u16Len, 4, false, clamped) == 6u && clamped);
    CHECK(Utf16IndexToUtf8Byte({u16ToU8, u16Len + 1u}, u16Len, 4, true, clamped) == 10u && clamped);
    CHECK(Utf16IndexToUtf8Byte({u16ToU8, u16Len + 1u}, u16Len, -3, false, clamped) == 0u && clamped);
    CHECK(Utf16IndexToUtf8Byte({u16ToU8, u16Len + 1u}, u16Len, 99, false, clamped) == 11u && clamped);
    CHECK(Utf16IndexToUtf8Byte({u16ToU8, u16Len + 1u}, u16Len, 6, false, clamped) == 11u && !clamped);

    // Reverse UTF-8 -> UTF-16 mapping + mid-scalar continuation byte clamping.
    uint32_t u16Idx = 0u;
    CHECK(Utf8ByteToUtf16Index(sv, 0u, u16Idx, clamped) && u16Idx == 0u && !clamped);
    CHECK(Utf8ByteToUtf16Index(sv, 3u, u16Idx, clamped) && u16Idx == 2u && !clamped);
    CHECK(Utf8ByteToUtf16Index(sv, 6u, u16Idx, clamped) && u16Idx == 3u && !clamped);
    CHECK(Utf8ByteToUtf16Index(sv, 8u, u16Idx, clamped) && u16Idx == 3u && clamped);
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
    return true;
}

bool TestStaticLayoutBidiAssemblyLtrAndRtl() {
    // Case 1: LTR paragraph "AB\u05D0\u05D1" (4 UTF-16 units, 6 UTF-8 bytes)
    // Visual: A[0,10], B[10,20], \u05D1[20,30] (leading=30, trailing=20), \u05D0[30,40] (leading=40, trailing=30)
    const char ltrMixed[] = "AB\xD7\x90\xD7\x91";
    const StringView sv(ltrMixed, sizeof(ltrMixed) - 1u);
    const int32_t header[6] = {1, 4, 1, 40, 22, 0};
    const int32_t lineInts[4] = {0, 4, 1, 4};
    const float lineFloats[8] = {0.0f, 40.0f, 40.0f, 0.0f, 22.0f, 16.0f, 16.0f, 4.0f};
    // Android Layout primary/secondary horizontals at offsets 0..4:
    const float primaryX[5] = {0.0f, 10.0f, 20.0f, 30.0f, 40.0f};
    const float secondaryX[5] = {0.0f, 10.0f, 40.0f, 30.0f, 20.0f};
    const int32_t charFlags[4] = {0, 0, static_cast<int32_t>(kAndroidCharFlagRtl),
                                  static_cast<int32_t>(kAndroidCharFlagRtl)};

    AndroidTextLineMetrics lines[4]{};
    AndroidTextRunInfo runs[8]{};
    AndroidTextClusterInfo clusters[16]{};
    AndroidTextParagraphMetrics metrics{};
    AndroidTextLayoutCounts counts{};
    const AndroidStaticLayoutRaw raw{{header, 6}, {lineInts, 4}, {lineFloats, 8},
                                     {primaryX, 5}, {secondaryX, 5}, {charFlags, 4}};
    CHECK(AssembleParagraphFromStaticLayout(sv, false, raw, {{lines, 4}, {runs, 8}, {clusters, 16}}, metrics, counts));
    CHECK(counts.lineCount == 1u && counts.runCount == 2u && counts.clusterCount == 4u && !counts.bufferTooSmall);
    CHECK(!metrics.paragraphRtl && fabsf(metrics.width - 40.0f) < 0.01f && fabsf(metrics.height - 22.0f) < 0.01f);
    // Run 0: LTR "AB" at x=0..20; Run 1: RTL "\u05D0\u05D1" at x=20..40.
    CHECK(!runs[0].IsRtl() && runs[0].visualOrder == 0u && fabsf(runs[0].originX - 0.0f) < 0.01f &&
          fabsf(runs[0].advanceWidth - 20.0f) < 0.01f);
    CHECK(runs[1].IsRtl() && runs[1].visualOrder == 1u && fabsf(runs[1].originX - 20.0f) < 0.01f &&
          fabsf(runs[1].advanceWidth - 20.0f) < 0.01f);
    // Clusters:
    //   c0 'A': [0,10], c1 'B': [10,20]
    //   c2 '\u05D0': leading=40 (secondary[2]), trailing=30 (primary[3]), u8=[2,4)
    //   c3 '\u05D1': leading=30 (primary[3]), trailing=20 (secondary[4]), u8=[4,6)
    CHECK(fabsf(clusters[0].leadingX - 0.0f) < 0.01f && fabsf(clusters[0].trailingX - 10.0f) < 0.01f);
    CHECK(fabsf(clusters[1].leadingX - 10.0f) < 0.01f && fabsf(clusters[1].trailingX - 20.0f) < 0.01f);
    CHECK(clusters[2].isRtl && clusters[2].utf8Start == 2u && clusters[2].utf8Length == 2u &&
          fabsf(clusters[2].leadingX - 40.0f) < 0.01f && fabsf(clusters[2].trailingX - 30.0f) < 0.01f);
    CHECK(clusters[3].isRtl && clusters[3].utf8Start == 4u && clusters[3].utf8Length == 2u &&
          fabsf(clusters[3].leadingX - 30.0f) < 0.01f && fabsf(clusters[3].trailingX - 20.0f) < 0.01f);

    // Split visual selection across LTR+RTL boundary: logical UTF-8 [1, 4) selects 'B' [10,20] and '\u05D0' [30,40].
    AndroidTextSelectionRect rects[8]{};
    uint32_t rectCount = 0u;
    CHECK(BuildSelectionRectsFromClusters({clusters, 4u}, 0u, lines[0].top, lines[0].height, 1u, 4u, {rects, 8u},
                                          rectCount));
    CHECK(rectCount == 2u);
    CHECK(fabsf(rects[0].x - 10.0f) < 0.01f && fabsf(rects[0].width - 10.0f) < 0.01f && !rects[0].isRtl);
    CHECK(fabsf(rects[1].x - 30.0f) < 0.01f && fabsf(rects[1].width - 10.0f) < 0.01f && rects[1].isRtl);

    // Case 2: RTL paragraph "\u05D0\u05D112" (4 UTF-16 units, 6 UTF-8 bytes)
    // Visual left-to-right: '1'[0,10], '2'[10,20], '\u05D1'[20,30] (leading=30,trailing=20), '\u05D0'[30,40]
    const char rtlMixed[] = "\xD7\x90\xD7\x91" "12";
    const StringView rtlSv(rtlMixed, sizeof(rtlMixed) - 1u);
    const int32_t rtlHeader[6] = {1, 4, -1, 40, 22, 0};
    const int32_t rtlLineInts[4] = {0, 4, -1, 4};
    const float rtlPrimary[5] = {40.0f, 30.0f, 20.0f, 10.0f, 0.0f};
    const float rtlSecondary[5] = {40.0f, 30.0f, 0.0f, 10.0f, 20.0f};
    const int32_t rtlFlags[4] = {
        static_cast<int32_t>(kAndroidCharFlagRtl | kAndroidCharFlagParagraphRtl),
        static_cast<int32_t>(kAndroidCharFlagRtl | kAndroidCharFlagParagraphRtl),
        static_cast<int32_t>(kAndroidCharFlagParagraphRtl),
        static_cast<int32_t>(kAndroidCharFlagParagraphRtl),
    };
    const AndroidStaticLayoutRaw rtlRaw{{rtlHeader, 6}, {rtlLineInts, 4}, {lineFloats, 8},
                                        {rtlPrimary, 5}, {rtlSecondary, 5}, {rtlFlags, 4}};
    CHECK(AssembleParagraphFromStaticLayout(rtlSv, true, rtlRaw, {{lines, 4}, {runs, 8}, {clusters, 16}}, metrics,
                                            counts));
    CHECK(metrics.paragraphRtl && counts.runCount == 2u && counts.clusterCount == 4u);
    // Visual run order must put LTR "12" (originX=0) before RTL "\u05D0\u05D1" (originX=20)!
    CHECK(!runs[0].IsRtl() && runs[0].visualOrder == 0u && runs[0].utf16Start == 2u &&
          fabsf(runs[0].originX - 0.0f) < 0.01f);
    CHECK(runs[1].IsRtl() && runs[1].visualOrder == 1u && runs[1].utf16Start == 0u &&
          fabsf(runs[1].originX - 20.0f) < 0.01f);
    // Logical sort restores utf16Start ascending.
    SortAndroidRunsLogical({runs, 2u});
    CHECK(runs[0].utf16Start == 0u && runs[1].utf16Start == 2u);
    return true;
}

bool TestMultiLineCombiningAndColorEmoji() {
    // Line 0: "e\u0301😀" (UTF-16 units: 'e'[0], '\u0301'[1], hi[2], lo[3])
    // Line 1: "👩\u200D🚀" (UTF-16 units: hi[4], lo[5], ZWJ[6], hi[7], lo[8])
    const char text[] = "e\xCC\x81\xF0\x9F\x98\x80\xF0\x9F\x91\xA9\xE2\x80\x8D\xF0\x9F\x9A\x80";
    const StringView sv(text, sizeof(text) - 1u);
    const int32_t header[6] = {2, 9, 1, 50, 44, 2};
    const int32_t lineInts[8] = {0, 4, 1, 4, 4, 9, 1, 9};
    const float lineFloats[16] = {
        0.0f, 34.0f, 34.0f, 0.0f, 22.0f, 16.0f, 16.0f, 4.0f,
        0.0f, 24.0f, 24.0f, 22.0f, 44.0f, 38.0f, 16.0f, 4.0f,
    };
    const float primaryX[10] = {0.0f, 10.0f, 10.0f, 10.0f, 34.0f, 0.0f, 0.0f, 0.0f, 0.0f, 24.0f};
    const float secondaryX[10] = {0.0f, 10.0f, 10.0f, 10.0f, 34.0f, 0.0f, 0.0f, 0.0f, 0.0f, 24.0f};
    const int32_t cfEmoji = static_cast<int32_t>(kAndroidCharFlagColorEmoji);
    const int32_t charFlags[9] = {0, 0, cfEmoji, cfEmoji, cfEmoji, cfEmoji, cfEmoji, cfEmoji, cfEmoji};

    AndroidTextLineMetrics lines[4]{};
    AndroidTextRunInfo runs[8]{};
    AndroidTextClusterInfo clusters[16]{};
    AndroidTextParagraphMetrics metrics{};
    AndroidTextLayoutCounts counts{};
    const AndroidStaticLayoutRaw raw{{header, 6}, {lineInts, 8}, {lineFloats, 16},
                                     {primaryX, 10}, {secondaryX, 10}, {charFlags, 9}};
    CHECK(AssembleParagraphFromStaticLayout(sv, false, raw, {{lines, 4}, {runs, 8}, {clusters, 16}}, metrics, counts));
    CHECK(counts.lineCount == 2u && counts.runCount == 3u && counts.clusterCount == 3u);
    CHECK(metrics.colorEmojiRunCount == 2u && lines[0].hasColorGlyphs && lines[1].hasColorGlyphs);
    // Cluster 0: "e\u0301" grouped into 1 cluster (utf16Len=2, utf8Len=3).
    CHECK(clusters[0].utf16Start == 0u && clusters[0].utf16Length == 2u && clusters[0].utf8Start == 0u &&
          clusters[0].utf8Length == 3u && !clusters[0].isColorEmoji);
    // Cluster 1: "😀" surrogate pair grouped into 1 color-emoji cluster (utf16Len=2, utf8Len=4).
    CHECK(clusters[1].utf16Start == 2u && clusters[1].utf16Length == 2u && clusters[1].utf8Start == 3u &&
          clusters[1].utf8Length == 4u && clusters[1].isColorEmoji);
    // Cluster 2: "👩\u200D🚀" ZWJ emoji sequence grouped into 1 color-emoji cluster (utf16Len=5, utf8Len=11).
    CHECK(clusters[2].lineIndex == 1u && clusters[2].utf16Start == 4u && clusters[2].utf16Length == 5u &&
          clusters[2].utf8Start == 7u && clusters[2].utf8Length == 11u && clusters[2].isColorEmoji);

    // Insufficient buffer check reports required counts and returns false.
    AndroidTextClusterInfo tinyClusters[2]{};
    CHECK(!AssembleParagraphFromStaticLayout(sv, false, raw, {{lines, 4}, {runs, 8}, {tinyClusters, 2}}, metrics,
                                             counts));
    CHECK(counts.bufferTooSmall && counts.requiredClusters == 3u && counts.clusterCount == 2u);

    // Opt-out empty runs span succeeds cleanly.
    CHECK(AssembleParagraphFromStaticLayout(sv, false, raw, {{lines, 4}, {}, {clusters, 16}}, metrics, counts));
    CHECK(!counts.bufferTooSmall && counts.runCount == 0u && counts.requiredRuns == 3u);
    return true;
}

bool TestCaretClampingHitTestingAndSelectionEdgeCases() {
    bool clamped = false;
    CHECK(ClampAndroidCaretX(NAN, 5.0f, 100.0f, clamped) == 5.0f && clamped);
    CHECK(ClampAndroidCaretX(INFINITY, 5.0f, 100.0f, clamped) == 5.0f && clamped);
    CHECK(ClampAndroidCaretX(-10.0f, 5.0f, 100.0f, clamped) == 5.0f && clamped);
    CHECK(ClampAndroidCaretX(250.0f, 5.0f, 100.0f, clamped) == 105.0f && clamped);
    CHECK(ClampAndroidCaretX(42.5f, 5.0f, 100.0f, clamped) == 42.5f && !clamped);

    // Visual tie-breaking respects baseRtl.
    AndroidTextRunInfo tied[2]{};
    tied[0].utf16Start = 0u;
    tied[0].originX = 10.0f;
    tied[1].utf16Start = 2u;
    tied[1].originX = 10.0f;
    SortAndroidRunsVisual({tied, 2u}, true);
    CHECK(tied[0].utf16Start == 2u && tied[1].utf16Start == 0u);
    SortAndroidRunsVisual({tied, 2u}, false);
    CHECK(tied[0].utf16Start == 0u && tied[1].utf16Start == 2u);

    // BiDi hit-testing on mixed clusters:
    //   c0: LTR u8=[0,1) visual [0,10]
    //   c1: RTL u8=[1,3) visual [30,20] (leading=30, trailing=20)
    //   c2: RTL u8=[3,5) visual [20,10] (leading=20, trailing=10)
    AndroidTextClusterInfo clusters[3]{};
    clusters[0] = {0u, 0u, 0u, 1u, 0u, 1u, 0u, 1u, 0.0f, 10.0f, 0.0f, false, false};
    clusters[1] = {0u, 1u, 1u, 1u, 1u, 2u, 0u, 1u, 30.0f, 20.0f, 10.0f, true, false};
    clusters[2] = {0u, 1u, 2u, 1u, 3u, 2u, 1u, 1u, 20.0f, 10.0f, 20.0f, true, false};

    AndroidTextCaretResult caret{};
    HitTestClustersAtX({clusters, 3u}, 2.5f, 0u, 0.0f, 0.0f, 20.0f, 0u, 0u, false, caret);
    CHECK(!caret.clamped && !caret.isTrailing && caret.utf8ByteOffset == 0u && fabsf(caret.x - 0.0f) < 0.01f);

    HitTestClustersAtX({clusters, 3u}, 7.5f, 0u, 0.0f, 0.0f, 20.0f, 0u, 0u, false, caret);
    CHECK(!caret.clamped && caret.isTrailing && caret.utf8ByteOffset == 1u && fabsf(caret.x - 10.0f) < 0.01f);

    HitTestClustersAtX({clusters, 3u}, 27.5f, 0u, 0.0f, 0.0f, 20.0f, 0u, 0u, false, caret);
    CHECK(!caret.clamped && caret.isRtl && !caret.isTrailing && caret.utf8ByteOffset == 1u &&
          fabsf(caret.x - 30.0f) < 0.01f);

    HitTestClustersAtX({clusters, 3u}, 22.5f, 0u, 0.0f, 0.0f, 20.0f, 0u, 0u, false, caret);
    CHECK(!caret.clamped && caret.isRtl && caret.isTrailing && caret.utf8ByteOffset == 3u &&
          fabsf(caret.x - 20.0f) < 0.01f);

    HitTestClustersAtX({clusters, 3u}, -50.0f, 0u, 0.0f, 0.0f, 20.0f, 0u, 0u, false, caret);
    CHECK(caret.clamped && caret.utf8ByteOffset == 0u && fabsf(caret.x - 0.0f) < 0.01f);

    HitTestClustersAtX({clusters, 3u}, 150.0f, 0u, 0.0f, 0.0f, 20.0f, 0u, 0u, false, caret);
    CHECK(caret.clamped && caret.isRtl && !caret.isTrailing && caret.utf8ByteOffset == 1u &&
          fabsf(caret.x - 30.0f) < 0.01f);

    HitTestClustersAtX({}, 12.0f, 2u, 4.0f, 24.0f, 18.0f, 10u, 8u, true, caret);
    CHECK(caret.clamped && caret.lineIndex == 2u && caret.utf8ByteOffset == 10u && caret.utf16Index == 8u &&
          fabsf(caret.x - 4.0f) < 0.01f);

    // Reversed logical selection and full RTL merge.
    AndroidTextSelectionRect rects[4]{};
    uint32_t rectCount = 0u;
    CHECK(BuildSelectionRectsFromClusters({clusters, 3u}, 0u, 0.0f, 20.0f, 5u, 1u, {rects, 4u}, rectCount));
    CHECK(rectCount == 1u && fabsf(rects[0].x - 10.0f) < 0.01f && fabsf(rects[0].width - 20.0f) < 0.01f &&
          rects[0].isRtl);

    // Too-small selection rect buffer returns false.
    CHECK(!BuildSelectionRectsFromClusters({clusters, 3u}, 0u, 0.0f, 20.0f, 0u, 5u, {rects, 1u}, rectCount));
    return true;
}

} // namespace

int main() {
    if (!TestUtf8Utf16MappingAndValidation()) return 1;
    if (!TestStaticLayoutBidiAssemblyLtrAndRtl()) return 1;
    if (!TestMultiLineCombiningAndColorEmoji()) return 1;
    if (!TestCaretClampingHitTestingAndSelectionEdgeCases()) return 1;
    printf("ANDROID_TEXT_LAYOUT PASS (portable zero-JNI, zero-STL StaticLayout contract)\n");
    return 0;
}
