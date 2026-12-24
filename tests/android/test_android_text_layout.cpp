// Host-only portable zero-JNI, zero-STL (ADR-0012) unit test suite for Android StaticLayout
// UTF-8/UTF-16 mapping, BiDi run/cluster assembly, caret clamping, hit-testing, and selection rects.
#define NOVA_ANDROID_FONT_HAS_JNI 0
#include "android_font.hpp"

#include <limits.h>
#include <math.h>
#include <stdio.h>
#include <string.h>

using namespace nova;
using namespace nova::android_game;

namespace {

int gChecks = 0;
int gFailures = 0;

bool CheckImpl(bool expr, const char* text, int line) {
    if (gChecks < INT_MAX) ++gChecks;
    if (!expr) {
        if (gFailures < INT_MAX) ++gFailures;
        fprintf(stderr, "test_android_text_layout failed at %d: %s\n", line, text);
        return false;
    }
    return true;
}

#define CHECK(expr)                             \
    do {                                        \
        if (!CheckImpl((expr), #expr, __LINE__)) return false; \
    } while (false)

bool TestRunFlagsAndStructAbi() {
    const uint8_t combined = AndroidTextRunFlags::RightToLeft | AndroidTextRunFlags::HasColorGlyphs;
    CHECK(HasAndroidTextRunFlag(combined, AndroidTextRunFlags::RightToLeft));
    CHECK(HasAndroidTextRunFlag(combined, AndroidTextRunFlags::HasColorGlyphs));
    CHECK(!HasAndroidTextRunFlag(combined, AndroidTextRunFlags::NonMonotonic));
    CHECK(IsColorEmojiCharFlag(kAndroidCharFlagColorEmoji));
    CHECK(!IsColorEmojiCharFlag(kAndroidCharFlagRtl));

    AndroidTextRunInfo info{};
    info.flags = combined | static_cast<uint8_t>(AndroidTextRunFlags::NonMonotonic);
    CHECK(info.IsRtl() && info.HasColorGlyphs() && info.IsNonMonotonic());
    info.flags = 0u;
    CHECK(!info.IsRtl() && !info.HasColorGlyphs() && !info.IsNonMonotonic());
    return true;
}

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
    CHECK(Utf16IndexToUtf8Byte({u16ToU8, u16Len + 1u}, u16Len, INT64_MIN, false, clamped) == 0u && clamped);
    CHECK(Utf16IndexToUtf8Byte({u16ToU8, u16Len + 1u}, u16Len, INT64_MAX, false, clamped) == 11u && clamped);
    CHECK(Utf16IndexToUtf8Byte({}, u16Len, 0, false, clamped) == 0u && clamped);
    CHECK(Utf16IndexToUtf8Byte({u16ToU8, u16Len}, u16Len, 0, false, clamped) == 0u && clamped);

    // Reverse UTF-8 -> UTF-16 mapping + mid-scalar continuation byte clamping.
    uint32_t u16Idx = 0u;
    CHECK(Utf8ByteToUtf16Index(sv, 0u, u16Idx, clamped) && u16Idx == 0u && !clamped);
    CHECK(Utf8ByteToUtf16Index(sv, 3u, u16Idx, clamped) && u16Idx == 2u && !clamped);
    CHECK(Utf8ByteToUtf16Index(sv, 6u, u16Idx, clamped) && u16Idx == 3u && !clamped);
    CHECK(Utf8ByteToUtf16Index(sv, 8u, u16Idx, clamped) && u16Idx == 3u && clamped);
    CHECK(Utf8ByteToUtf16Index(sv, 9u, u16Idx, clamped) && u16Idx == 3u && clamped);
    CHECK(Utf8ByteToUtf16Index(sv, 10u, u16Idx, clamped) && u16Idx == 5u && !clamped);
    CHECK(Utf8ByteToUtf16Index(sv, 11u, u16Idx, clamped) && u16Idx == 6u && !clamped);
    CHECK(Utf8ByteToUtf16Index(sv, 500u, u16Idx, clamped) && u16Idx == 6u && clamped);
    CHECK(Utf8ByteToUtf16Index(sv, UINT32_MAX, u16Idx, clamped) && u16Idx == 6u && clamped);

    // Empty string mapping & caret clamping boundaries.
    CHECK(BuildUtf8Utf16Map(StringView("", 0u), {u16ToU8, 32u}, u16Len) && u16Len == 0u && u16ToU8[0] == 0u);
    CHECK(ClampAndroidCaretUtf8Index(StringView("", 0u), 0u, clamped) == 0u && !clamped);
    CHECK(ClampAndroidCaretUtf8Index(StringView("", 0u), 7u, clamped) == 0u && clamped);
    CHECK(ClampAndroidCaretUtf8Index(sv, 7u, clamped) == 6u && clamped);
    CHECK(ClampAndroidCaretUtf8Index(sv, 9u, clamped) == 6u && clamped);
    CHECK(ClampAndroidCaretUtf8Index(sv, UINT32_MAX, clamped) == 11u && clamped);

    // DecodeUtf8Scalar exact RFC-3629 valid boundary codepoints.
    struct ValidCase {
        const char* bytes;
        size_t len;
        uint32_t expectedCp;
    };
    const ValidCase validCases[] = {
        {"\x00", 1u, 0x0000u},
        {"\x7F", 1u, 0x007Fu},
        {"\xC2\x80", 2u, 0x0080u},
        {"\xDF\xBF", 2u, 0x07FFu},
        {"\xE0\xA0\x80", 3u, 0x0800u},
        {"\xED\x9F\xBF", 3u, 0xD7FFu},
        {"\xEE\x80\x80", 3u, 0xE000u},
        {"\xEF\xBF\xBF", 3u, 0xFFFFu},
        {"\xF0\x90\x80\x80", 4u, 0x10000u},
        {"\xF4\x8F\xBF\xBF", 4u, 0x10FFFFu},
    };
    for (size_t i = 0u; i < sizeof(validCases) / sizeof(validCases[0]); ++i) {
        uint32_t cp = 0u;
        size_t bLen = 0u;
        CHECK(DecodeUtf8Scalar(StringView(validCases[i].bytes, validCases[i].len), 0u, cp, bLen));
        CHECK(cp == validCases[i].expectedCp && bLen == validCases[i].len);
    }

    // DecodeUtf8Scalar null/OOB rejection.
    {
        uint32_t cp = 99u;
        size_t bLen = 99u;
        CHECK(!DecodeUtf8Scalar(StringView(nullptr, 4u), 0u, cp, bLen) && cp == 0u && bLen == 0u);
        CHECK(!DecodeUtf8Scalar(sv, sv.Size(), cp, bLen) && cp == 0u && bLen == 0u);
    }

    // Reject invalid UTF-8 (overlong, lone surrogate, truncated, > U+10FFFF, bare continuation, bad lead).
    struct InvalidCase {
        const char* bytes;
        size_t len;
    };
    const InvalidCase invalidCases[] = {
        {"\x80", 1u},                  // bare continuation
        {"\xBF", 1u},                  // bare continuation
        {"\xC0\x80", 2u},              // overlong NUL
        {"\xC0\xAF", 2u},              // overlong '/'
        {"\xC1\xBF", 2u},              // overlong 2-byte max
        {"\xC2", 1u},                  // truncated 2-byte
        {"\xC2\x41", 2u},              // non-continuation in 2-byte
        {"\xE0\x80\x80", 3u},          // overlong 3-byte
        {"\xE0\x9F\xBF", 3u},          // overlong 3-byte boundary
        {"\xED\xA0\x80", 3u},          // U+D800 high surrogate
        {"\xED\xBF\xBF", 3u},          // U+DFFF low surrogate
        {"\xE2\x82", 2u},              // truncated 3-byte
        {"\xE2\x82\x28", 3u},          // bad continuation in 3-byte
        {"\xF0\x80\x80\x80", 4u},      // overlong 4-byte
        {"\xF0\x8F\xBF\xBF", 4u},      // overlong 4-byte boundary
        {"\xF0\x9F\x98", 3u},          // truncated 4-byte
        {"\xF0\x9F\x98\x20", 4u},      // bad continuation in 4-byte
        {"\xF4\x90\x80\x80", 4u},      // > U+10FFFF
        {"\xF5\x80\x80\x80", 4u},      // invalid 5-byte lead
        {"\xFF", 1u},                  // 0xFF invalid byte
    };
    uint32_t badBuf[8]{};
    for (size_t i = 0u; i < sizeof(invalidCases) / sizeof(invalidCases[0]); ++i) {
        uint32_t badLen = 99u;
        const StringView badSv(invalidCases[i].bytes, invalidCases[i].len);
        CHECK(!BuildUtf8Utf16Map(badSv, {badBuf, 8u}, badLen) && badLen == 0u);
        CHECK(!Utf8ByteToUtf16Index(badSv, 0u, u16Idx, clamped));
    }

    // Null/empty/off-by-one map buffer & max-run-size boundary (4096 passes, 4097 rejected).
    CHECK(!BuildUtf8Utf16Map(sv, {}, u16Len));
    CHECK(!BuildUtf8Utf16Map(sv, {u16ToU8, 6u}, u16Len)); // needs u16Len + 1 == 7 slots
    CHECK(BuildUtf8Utf16Map(sv, {u16ToU8, 7u}, u16Len) && u16Len == 6u);
    static char exactMaxBuf[kAndroidTextMaxRunUtf8Bytes + 2u]{};
    memset(exactMaxBuf, 'A', kAndroidTextMaxRunUtf8Bytes + 1u);
    static uint32_t maxMap[kAndroidTextMaxUtf16Units + 1u]{};
    CHECK(BuildUtf8Utf16Map(StringView(exactMaxBuf, kAndroidTextMaxRunUtf8Bytes),
                            {maxMap, kAndroidTextMaxUtf16Units + 1u}, u16Len) &&
          u16Len == kAndroidTextMaxUtf16Units && maxMap[u16Len] == kAndroidTextMaxRunUtf8Bytes);
    CHECK(!BuildUtf8Utf16Map(StringView(exactMaxBuf, kAndroidTextMaxRunUtf8Bytes + 1u),
                             {maxMap, kAndroidTextMaxUtf16Units + 1u}, u16Len));

    // Cluster extension codepoint classification matrix.
    CHECK(IsClusterExtendCodepoint(0x0301u));  // Latin combining acute
    CHECK(IsClusterExtendCodepoint(0x0591u));  // Hebrew accent
    CHECK(IsClusterExtendCodepoint(0x064Bu));  // Arabic harakat
    CHECK(IsClusterExtendCodepoint(0x093Eu));  // Devanagari vowel sign
    CHECK(IsClusterExtendCodepoint(0x0E31u));  // Thai combining mark
    CHECK(IsClusterExtendCodepoint(0x20E3u));  // Keycap combiner
    CHECK(IsClusterExtendCodepoint(0xFE0Fu));  // Variation selector-16
    CHECK(IsClusterExtendCodepoint(0x1F3FBu)); // Light skin-tone modifier
    CHECK(IsClusterExtendCodepoint(0x1F3FFu)); // Dark skin-tone modifier
    CHECK(!IsClusterExtendCodepoint('A'));
    CHECK(!IsClusterExtendCodepoint(0x1F600u));
    CHECK(!IsClusterExtendCodepoint(0x200Du)); // ZWJ handled separately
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

bool TestAssemblyNegativeTruncationAndSanitization() {
    static AndroidTextLineMetrics lines[kAndroidTextMaxLines]{};
    memset(lines, 0, sizeof(lines));
    AndroidTextRunInfo runs[8]{};
    AndroidTextClusterInfo clusters[16]{};
    AndroidTextParagraphMetrics metrics{};
    AndroidTextLayoutCounts counts{};

    // Empty text succeeds cleanly with paragraphRtl == baseRtl even with empty raw spans.
    CHECK(AssembleParagraphFromStaticLayout(StringView("", 0u), true, {}, {{lines, 4}, {runs, 8}, {clusters, 16}},
                                            metrics, counts));
    CHECK(metrics.paragraphRtl && metrics.utf16UnitLength == 0u && counts.lineCount == 0u);

    // Invalid UTF-8 rejected.
    CHECK(!AssembleParagraphFromStaticLayout(StringView("\xC0\xAF", 2u), false, {},
                                             {{lines, 4}, {runs, 8}, {clusters, 16}}, metrics, counts));

    // Malformed raw spans / negative header / mismatched utf16Len / bad line bounds.
    const StringView ab("AB", 2u);
    const int32_t okHeader[6] = {1, 2, 1, 20, 20, 0};
    const int32_t okLineInts[4] = {0, 2, 1, 2};
    const float okLineFloats[8] = {0.0f, 20.0f, 20.0f, 0.0f, 20.0f, 15.0f, 15.0f, 5.0f};
    const float okPrimary[3] = {0.0f, 10.0f, 20.0f};
    const int32_t okFlags[2] = {0, 0};

    // Short header / short primary / short flags / short lineInts / short lineFloats.
    CHECK(!AssembleParagraphFromStaticLayout(ab, false,
                                             {{okHeader, 5}, {okLineInts, 4}, {okLineFloats, 8},
                                              {okPrimary, 3}, {okPrimary, 3}, {okFlags, 2}},
                                             {{lines, 4}, {runs, 8}, {clusters, 16}}, metrics, counts));
    CHECK(!AssembleParagraphFromStaticLayout(ab, false,
                                             {{okHeader, 6}, {okLineInts, 4}, {okLineFloats, 8},
                                              {okPrimary, 2}, {okPrimary, 3}, {okFlags, 2}},
                                             {{lines, 4}, {runs, 8}, {clusters, 16}}, metrics, counts));
    CHECK(!AssembleParagraphFromStaticLayout(ab, false,
                                             {{okHeader, 6}, {okLineInts, 3}, {okLineFloats, 8},
                                              {okPrimary, 3}, {okPrimary, 3}, {okFlags, 2}},
                                             {{lines, 4}, {runs, 8}, {clusters, 16}}, metrics, counts));
    CHECK(!AssembleParagraphFromStaticLayout(ab, false,
                                             {{okHeader, 6}, {okLineInts, 4}, {okLineFloats, 7},
                                              {okPrimary, 3}, {okPrimary, 3}, {okFlags, 2}},
                                             {{lines, 4}, {runs, 8}, {clusters, 16}}, metrics, counts));

    const int32_t negHeader[6] = {-1, 2, 1, 20, 20, 0};
    const int32_t badLenHeader[6] = {1, 3, 1, 20, 20, 0};
    const int32_t zeroLineHeader[6] = {0, 2, -1, 0, 0, 0};
    CHECK(!AssembleParagraphFromStaticLayout(ab, false,
                                             {{negHeader, 6}, {okLineInts, 4}, {okLineFloats, 8},
                                              {okPrimary, 3}, {okPrimary, 3}, {okFlags, 2}},
                                             {{lines, 4}, {runs, 8}, {clusters, 16}}, metrics, counts));
    CHECK(!AssembleParagraphFromStaticLayout(ab, false,
                                             {{badLenHeader, 6}, {okLineInts, 4}, {okLineFloats, 8},
                                              {okPrimary, 3}, {okPrimary, 3}, {okFlags, 2}},
                                             {{lines, 4}, {runs, 8}, {clusters, 16}}, metrics, counts));
    CHECK(AssembleParagraphFromStaticLayout(ab, false,
                                            {{zeroLineHeader, 6}, {}, {},
                                             {okPrimary, 3}, {okPrimary, 3}, {okFlags, 2}},
                                            {{lines, 4}, {runs, 8}, {clusters, 16}}, metrics, counts));
    CHECK(metrics.paragraphRtl && counts.lineCount == 0u);

    // Invalid line bounds: negative start, end < start, end > utf16Len.
    const int32_t badLines[3][4] = {{-1, 2, 1, 2}, {2, 1, 1, 2}, {0, 3, 1, 3}};
    for (size_t i = 0u; i < 3u; ++i) {
        CHECK(!AssembleParagraphFromStaticLayout(ab, false,
                                                 {{okHeader, 6}, {badLines[i], 4}, {okLineFloats, 8},
                                                  {okPrimary, 3}, {okPrimary, 3}, {okFlags, 2}},
                                                 {{lines, 4}, {runs, 8}, {clusters, 16}}, metrics, counts));
    }

    // NaN/Inf floats sanitized cleanly without propagating non-finite geometry.
    const float nanLineFloats[8] = {NAN, INFINITY, -5.0f, NAN, INFINITY, NAN, -1.0f, NAN};
    const float nanPrimary[3] = {NAN, INFINITY, -INFINITY};
    CHECK(AssembleParagraphFromStaticLayout(ab, false,
                                            {{okHeader, 6}, {okLineInts, 4}, {nanLineFloats, 8},
                                             {nanPrimary, 3}, {nanPrimary, 3}, {okFlags, 2}},
                                            {{lines, 4}, {runs, 8}, {clusters, 16}}, metrics, counts));
    CHECK(isfinite(metrics.width) && isfinite(metrics.height) && isfinite(lines[0].originX) &&
          isfinite(lines[0].top) && isfinite(lines[0].height) && isfinite(runs[0].originX) &&
          isfinite(clusters[0].leadingX) && isfinite(clusters[0].trailingX));

    // Line count exceeding kAndroidTextMaxLines (128) truncates cleanly and sets metrics.truncated.
    static int32_t manyLineInts[kAndroidTextMaxLines * kAndroidLayoutLineIntStride]{};
    static float manyLineFloats[kAndroidTextMaxLines * kAndroidLayoutLineFloatStride]{};
    for (uint32_t i = 0u; i < kAndroidTextMaxLines; ++i) {
        manyLineInts[i * 4u + 0u] = 0;
        manyLineInts[i * 4u + 1u] = 0; // empty lines valid
        manyLineInts[i * 4u + 2u] = 1;
        manyLineInts[i * 4u + 3u] = 0;
        manyLineFloats[i * 8u + 3u] = static_cast<float>(i * 10u);
        manyLineFloats[i * 8u + 4u] = static_cast<float>((i + 1u) * 10u);
    }
    const int32_t truncHeader[6] = {static_cast<int32_t>(kAndroidTextMaxLines + 2u), 2, 1, 20, 1300, 0};
    CHECK(AssembleParagraphFromStaticLayout(
        ab, false,
        {{truncHeader, 6}, {manyLineInts, kAndroidTextMaxLines * 4u},
         {manyLineFloats, kAndroidTextMaxLines * 8u}, {okPrimary, 3}, {okPrimary, 3}, {okFlags, 2}},
        {{lines, kAndroidTextMaxLines}, {runs, 8}, {clusters, 16}}, metrics, counts));
    CHECK(metrics.truncated && metrics.lineCount == kAndroidTextMaxLines &&
          counts.requiredLines == kAndroidTextMaxLines + 2u && counts.lineCount == kAndroidTextMaxLines);

    // Insufficient lines buffer sets bufferTooSmall and reports requiredLines.
    AndroidTextLineMetrics oneLine[1]{};
    const int32_t twoLineHeader[6] = {2, 2, 1, 20, 40, 0};
    const int32_t twoLineInts[8] = {0, 1, 1, 1, 1, 2, 1, 2};
    const float twoLineFloats[16] = {
        0.0f, 10.0f, 10.0f, 0.0f, 20.0f, 15.0f, 15.0f, 5.0f,
        0.0f, 10.0f, 10.0f, 20.0f, 40.0f, 35.0f, 15.0f, 5.0f,
    };
    CHECK(!AssembleParagraphFromStaticLayout(ab, false,
                                             {{twoLineHeader, 6}, {twoLineInts, 8}, {twoLineFloats, 16},
                                              {okPrimary, 3}, {okPrimary, 3}, {okFlags, 2}},
                                             {{oneLine, 1}, {runs, 8}, {clusters, 16}}, metrics, counts));
    CHECK(counts.bufferTooSmall && counts.requiredLines == 2u && counts.lineCount == 1u);

    // Insufficient runs buffer sets bufferTooSmall and reports requiredRuns.
    AndroidTextRunInfo oneRun[1]{};
    CHECK(!AssembleParagraphFromStaticLayout(ab, false,
                                             {{twoLineHeader, 6}, {twoLineInts, 8}, {twoLineFloats, 16},
                                              {okPrimary, 3}, {okPrimary, 3}, {okFlags, 2}},
                                             {{lines, 2}, {oneRun, 1}, {clusters, 16}}, metrics, counts));
    CHECK(counts.bufferTooSmall && counts.requiredRuns == 2u && counts.runCount == 1u);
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

    // Skin-tone modifier ("👍🏽": U+1F44D + U+1F3FD, 4 UTF-16 units, 8 UTF-8 bytes) + VS16 ("❤️": U+2764 + U+FE0F,
    // 2 UTF-16 units, 6 UTF-8 bytes). Also verify mid-surrogate color-flag toggle never splits a surrogate pair.
    const char modText[] = "\xF0\x9F\x91\x8D\xF0\x9F\x8F\xBD\xE2\x9D\xA4\xEF\xB8\x8F";
    const StringView modSv(modText, sizeof(modText) - 1u);
    const int32_t modHeader[6] = {1, 6, 1, 48, 22, 1};
    const int32_t modLineInts[4] = {0, 6, 1, 6};
    const float modPx[7] = {0.0f, 0.0f, 0.0f, 0.0f, 24.0f, 24.0f, 48.0f};
    // Intentionally toggle color flag on low surrogate index 1 to test surrogate-pair boundary guard.
    const int32_t modFlags[6] = {cfEmoji, 0, cfEmoji, cfEmoji, cfEmoji, cfEmoji};
    const AndroidStaticLayoutRaw modRaw{{modHeader, 6}, {modLineInts, 4}, {lineFloats, 8},
                                        {modPx, 7}, {modPx, 7}, {modFlags, 6}};
    CHECK(AssembleParagraphFromStaticLayout(modSv, false, modRaw, {{lines, 4}, {runs, 8}, {clusters, 16}}, metrics,
                                            counts));
    // First run covers indices [0, 2) without splitting the surrogate pair at index 1.
    CHECK(runs[0].utf16Start == 0u && runs[0].utf16Length == 2u && runs[0].utf8Length == 4u);
    // When flags are consistent, skin-tone + VS16 each form a single cluster.
    const int32_t uniformFlags[6] = {cfEmoji, cfEmoji, cfEmoji, cfEmoji, cfEmoji, cfEmoji};
    const AndroidStaticLayoutRaw modRaw2{{modHeader, 6}, {modLineInts, 4}, {lineFloats, 8},
                                         {modPx, 7}, {modPx, 7}, {uniformFlags, 6}};
    CHECK(AssembleParagraphFromStaticLayout(modSv, false, modRaw2, {{lines, 4}, {runs, 8}, {clusters, 16}}, metrics,
                                            counts));
    CHECK(counts.runCount == 1u && counts.clusterCount == 2u);
    CHECK(clusters[0].utf16Start == 0u && clusters[0].utf16Length == 4u && clusters[0].utf8Length == 8u);
    CHECK(clusters[1].utf16Start == 4u && clusters[1].utf16Length == 2u && clusters[1].utf8Length == 6u);
    return true;
}

bool TestCaretClampingHitTestingAndSelectionEdgeCases() {
    bool clamped = false;
    CHECK(ClampAndroidCaretX(NAN, 5.0f, 100.0f, clamped) == 5.0f && clamped);
    CHECK(ClampAndroidCaretX(-NAN, 5.0f, 100.0f, clamped) == 5.0f && clamped);
    CHECK(ClampAndroidCaretX(INFINITY, 5.0f, 100.0f, clamped) == 5.0f && clamped);
    CHECK(ClampAndroidCaretX(-INFINITY, 5.0f, 100.0f, clamped) == 5.0f && clamped);
    CHECK(ClampAndroidCaretX(-10.0f, 5.0f, 100.0f, clamped) == 5.0f && clamped);
    CHECK(ClampAndroidCaretX(250.0f, 5.0f, 100.0f, clamped) == 105.0f && clamped);
    CHECK(ClampAndroidCaretX(5.0f, 5.0f, 100.0f, clamped) == 5.0f && !clamped);
    CHECK(ClampAndroidCaretX(105.0f, 5.0f, 100.0f, clamped) == 105.0f && !clamped);
    CHECK(ClampAndroidCaretX(42.5f, 5.0f, 100.0f, clamped) == 42.5f && !clamped);
    CHECK(ClampAndroidCaretX(12.0f, NAN, -5.0f, clamped) == 0.0f && clamped);

    // ResolveStaticLayoutEdgeX OOB and NaN safety.
    const float primArr[2] = {NAN, 10.0f};
    const float secArr[2] = {20.0f, INFINITY};
    CHECK(ResolveStaticLayoutEdgeX(0u, false, false, false, {primArr, 2}, {secArr, 2}) == 0.0f);
    CHECK(ResolveStaticLayoutEdgeX(0u, true, true, false, {primArr, 2}, {secArr, 2}) == 20.0f);
    CHECK(ResolveStaticLayoutEdgeX(1u, true, true, false, {primArr, 2}, {secArr, 2}) == 10.0f);
    CHECK(ResolveStaticLayoutEdgeX(99u, true, true, false, {primArr, 2}, {secArr, 2}) == 0.0f);

    // SortAndroidRunsVisual / Logical on empty and null spans must be no-op.
    SortAndroidRunsVisual({}, false);
    SortAndroidRunsLogical({});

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

    HitTestClustersAtX({clusters, 3u}, NAN, 0u, 0.0f, 0.0f, 20.0f, 0u, 0u, false, caret);
    CHECK(caret.clamped && caret.utf8ByteOffset == 0u && fabsf(caret.x - 0.0f) < 0.01f);

    HitTestClustersAtX({clusters, 3u}, 150.0f, 0u, 0.0f, 0.0f, 20.0f, 0u, 0u, false, caret);
    CHECK(caret.clamped && caret.isRtl && !caret.isTrailing && caret.utf8ByteOffset == 1u &&
          fabsf(caret.x - 30.0f) < 0.01f);

    HitTestClustersAtX({}, 12.0f, 2u, 4.0f, 24.0f, 18.0f, 10u, 8u, true, caret);
    CHECK(caret.clamped && caret.lineIndex == 2u && caret.utf8ByteOffset == 10u && caret.utf16Index == 8u &&
          fabsf(caret.x - 4.0f) < 0.01f);

    // Gap between disjoint clusters picks nearest midpoint.
    AndroidTextClusterInfo gapped[2]{};
    gapped[0] = {0u, 0u, 0u, 1u, 0u, 1u, 0u, 1u, 0.0f, 10.0f, 0.0f, false, false};
    gapped[1] = {0u, 0u, 1u, 1u, 1u, 1u, 1u, 1u, 30.0f, 40.0f, 30.0f, false, false};
    HitTestClustersAtX({gapped, 2u}, 24.0f, 0u, 0.0f, 0.0f, 20.0f, 0u, 0u, false, caret);
    CHECK(!caret.clamped && !caret.isTrailing && caret.utf8ByteOffset == 1u && fabsf(caret.x - 30.0f) < 0.01f);

    // Reversed logical selection and full RTL merge.
    AndroidTextSelectionRect rects[4]{};
    uint32_t rectCount = 0u;
    CHECK(BuildSelectionRectsFromClusters({clusters, 3u}, 0u, 0.0f, 20.0f, 5u, 1u, {rects, 4u}, rectCount));
    CHECK(rectCount == 1u && fabsf(rects[0].x - 10.0f) < 0.01f && fabsf(rects[0].width - 20.0f) < 0.01f &&
          rects[0].isRtl);

    // Empty and non-overlapping selection ranges succeed with rectCount == 0.
    rectCount = 7u;
    CHECK(BuildSelectionRectsFromClusters({clusters, 3u}, 0u, 0.0f, 20.0f, 2u, 2u, {rects, 4u}, rectCount) &&
          rectCount == 0u);
    CHECK(BuildSelectionRectsFromClusters({clusters, 3u}, 0u, 0.0f, 20.0f, 50u, 60u, {rects, 4u}, rectCount) &&
          rectCount == 0u);

    // Adjacent opposite-direction clusters [0,10] (LTR) and [10,20] (RTL) must NOT merge into 1 rect.
    CHECK(BuildSelectionRectsFromClusters({clusters, 3u}, 0u, 0.0f, 20.0f, 0u, 5u, {rects, 4u}, rectCount));
    CHECK(rectCount == 2u && !rects[0].isRtl && rects[1].isRtl);

    // NaN cluster skipped safely; null outRects on non-empty match returns false.
    AndroidTextClusterInfo nanCl[2]{};
    nanCl[0] = {0u, 0u, 0u, 1u, 0u, 1u, 0u, 1u, NAN, 10.0f, 0.0f, false, false};
    nanCl[1] = {0u, 0u, 1u, 1u, 1u, 1u, 1u, 1u, 10.0f, 20.0f, 10.0f, false, false};
    CHECK(BuildSelectionRectsFromClusters({nanCl, 2u}, 0u, 0.0f, 20.0f, 0u, 2u, {rects, 4u}, rectCount));
    CHECK(rectCount == 1u && fabsf(rects[0].x - 10.0f) < 0.01f && fabsf(rects[0].width - 10.0f) < 0.01f);
    CHECK(!BuildSelectionRectsFromClusters({nanCl, 2u}, 0u, 0.0f, 20.0f, 0u, 2u, {}, rectCount));

    // Too-small selection rect buffer returns false.
    CHECK(!BuildSelectionRectsFromClusters({clusters, 3u}, 0u, 0.0f, 20.0f, 0u, 5u, {rects, 1u}, rectCount));
    return true;
}

} // namespace

int main() {
    if (!TestRunFlagsAndStructAbi()) return 1;
    if (!TestUtf8Utf16MappingAndValidation()) return 1;
    if (!TestStaticLayoutBidiAssemblyLtrAndRtl()) return 1;
    if (!TestAssemblyNegativeTruncationAndSanitization()) return 1;
    if (!TestMultiLineCombiningAndColorEmoji()) return 1;
    if (!TestCaretClampingHitTestingAndSelectionEdgeCases()) return 1;
    printf("ANDROID_TEXT_LAYOUT PASS checks=%d failures=%d (portable zero-JNI, zero-STL StaticLayout contract)\n",
           gChecks, gFailures);
    return gFailures == 0 ? 0 : 1;
}
