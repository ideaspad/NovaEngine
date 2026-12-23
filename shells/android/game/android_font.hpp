#pragma once

#include <math.h>
#include <stddef.h>
#include <stdint.h>

#include "sequence/span.hpp"
#include "text/string_view.hpp"

#if !defined(NOVA_ANDROID_FONT_HAS_JNI)
#if defined(__ANDROID__) || defined(NOVA_ANDROID_FONT_ENABLE_JNI)
#define NOVA_ANDROID_FONT_HAS_JNI 1
#elif defined(__has_include)
#if __has_include(<jni.h>)
#define NOVA_ANDROID_FONT_HAS_JNI 1
#else
#define NOVA_ANDROID_FONT_HAS_JNI 0
#endif
#else
#define NOVA_ANDROID_FONT_HAS_JNI 0
#endif
#endif

#if NOVA_ANDROID_FONT_HAS_JNI
#include <jni.h>
#include "glyph_atlas.hpp"
#endif

namespace nova::android_game {

// Portable, zero-STL, zero-JNI Android StaticLayout complex-text contract and algorithms.
// Mirrors shells/ios/core_text_layout.hpp so the contract compiles and tests cleanly on
// Windows/Linux without Android NDK while backing AndroidFont's JNI bridge on Android.

inline constexpr uint32_t kAndroidTextMaxRunUtf8Bytes = 4096u;
inline constexpr uint32_t kAndroidTextMaxUtf16Units = 4096u;
inline constexpr uint32_t kAndroidTextMaxRunsPerLine = 64u;
inline constexpr uint32_t kAndroidTextMaxLines = 128u;
inline constexpr uint32_t kAndroidTextMaxClusters = 512u;
inline constexpr uint32_t kAndroidTextMaxSelectionRects = 64u;

inline constexpr uint32_t kAndroidCharFlagRtl = 1u << 0u;
inline constexpr uint32_t kAndroidCharFlagColorEmoji = 1u << 1u;
inline constexpr uint32_t kAndroidCharFlagParagraphRtl = 1u << 2u;
inline constexpr uint32_t kAndroidHitFlagYClamped = 1u << 3u;
inline constexpr uint32_t kAndroidHitFlagXClamped = 1u << 4u;
inline constexpr uint32_t kAndroidHitFlagOffsetClamped = 1u << 5u;

inline constexpr uint32_t kAndroidLayoutHeaderIntCount = 6u;
inline constexpr uint32_t kAndroidLayoutLineIntStride = 4u;
inline constexpr uint32_t kAndroidLayoutLineFloatStride = 8u;
inline constexpr uint32_t kAndroidHitTestIntCount = 4u;
inline constexpr uint32_t kAndroidHitTestFloatCount = 6u;

enum class AndroidTextRunFlags : uint8_t {
    None = 0u,
    RightToLeft = 1u << 0u,
    NonMonotonic = 1u << 1u,
    HasColorGlyphs = 1u << 2u,
};

[[nodiscard]] constexpr uint8_t operator|(AndroidTextRunFlags a, AndroidTextRunFlags b) noexcept {
    return static_cast<uint8_t>(static_cast<uint8_t>(a) | static_cast<uint8_t>(b));
}

[[nodiscard]] constexpr bool HasAndroidTextRunFlag(uint8_t flags, AndroidTextRunFlags bit) noexcept {
    return (flags & static_cast<uint8_t>(bit)) != 0u;
}

[[nodiscard]] constexpr bool IsColorEmojiCharFlag(uint32_t charFlags) noexcept {
    return (charFlags & kAndroidCharFlagColorEmoji) != 0u;
}

struct AndroidTextRunInfo {
    uint32_t lineIndex = 0u;
    uint32_t visualOrder = 0u;
    uint32_t utf16Start = 0u;
    uint32_t utf16Length = 0u;
    uint32_t utf8Start = 0u;
    uint32_t utf8Length = 0u;
    uint32_t glyphCount = 0u;
    uint32_t actualFontId = 1u;
    float originX = 0.0f;
    float advanceWidth = 0.0f;
    float ascent = 0.0f;
    float descent = 0.0f;
    float leading = 0.0f;
    uint8_t flags = 0u;

    [[nodiscard]] constexpr bool IsRtl() const noexcept {
        return HasAndroidTextRunFlag(flags, AndroidTextRunFlags::RightToLeft);
    }
    [[nodiscard]] constexpr bool IsNonMonotonic() const noexcept {
        return HasAndroidTextRunFlag(flags, AndroidTextRunFlags::NonMonotonic);
    }
    [[nodiscard]] constexpr bool HasColorGlyphs() const noexcept {
        return HasAndroidTextRunFlag(flags, AndroidTextRunFlags::HasColorGlyphs);
    }
};

struct AndroidTextClusterInfo {
    uint32_t lineIndex = 0u;
    uint32_t runIndex = 0u;
    uint32_t utf16Start = 0u;
    uint32_t utf16Length = 0u;
    uint32_t utf8Start = 0u;
    uint32_t utf8Length = 0u;
    uint32_t glyphStart = 0u;
    uint32_t glyphCount = 0u;
    // leadingX is the logical start edge, trailingX is the logical end edge.
    // For LTR clusters leadingX <= trailingX; for RTL clusters leadingX >= trailingX.
    float leadingX = 0.0f;
    float trailingX = 0.0f;
    float secondaryLeadingX = 0.0f;
    bool isRtl = false;
    bool isColorEmoji = false;
};

struct AndroidTextLineMetrics {
    uint32_t lineIndex = 0u;
    uint32_t utf16Start = 0u;
    uint32_t utf16Length = 0u;
    uint32_t utf16VisibleEnd = 0u;
    uint32_t utf8Start = 0u;
    uint32_t utf8Length = 0u;
    uint32_t firstRunIndex = 0u;
    uint32_t runCount = 0u;
    uint32_t firstClusterIndex = 0u;
    uint32_t clusterCount = 0u;
    float originX = 0.0f;
    float top = 0.0f;
    float bottom = 0.0f;
    float baselineY = 0.0f;
    float width = 0.0f;
    float height = 0.0f;
    float ascent = 0.0f;
    float descent = 0.0f;
    float leading = 0.0f;
    bool paragraphRtl = false;
    bool hasColorGlyphs = false;
};

struct AndroidTextParagraphMetrics {
    float width = 0.0f;
    float height = 0.0f;
    uint32_t utf8ByteLength = 0u;
    uint32_t utf16UnitLength = 0u;
    uint32_t lineCount = 0u;
    uint32_t totalRunCount = 0u;
    uint32_t totalClusterCount = 0u;
    uint32_t totalGlyphCount = 0u;
    uint32_t colorEmojiRunCount = 0u;
    bool baseRtl = false;
    bool paragraphRtl = false;
    bool truncated = false;
};

struct AndroidTextCaretResult {
    uint32_t lineIndex = 0u;
    uint32_t utf16Index = 0u;
    uint32_t utf8ByteOffset = 0u;
    float x = 0.0f;
    float secondaryX = 0.0f;
    float top = 0.0f;
    float height = 0.0f;
    bool isRtl = false;
    bool isTrailing = false;
    bool clamped = false;
};

struct AndroidTextSelectionRect {
    uint32_t lineIndex = 0u;
    float x = 0.0f;
    float y = 0.0f;
    float width = 0.0f;
    float height = 0.0f;
    uint32_t utf8Start = 0u;
    uint32_t utf8Length = 0u;
    bool isRtl = false;
};

struct AndroidTextLayoutRequest {
    StringView family{};
    StringView textUtf8{};
    uint16_t pixelSize = 20u;
    uint16_t weight = 400u;
    float scale = 1.0f;
    uint8_t style = 0u;
    bool baseRtl = false;
    // <= 0 selects unconstrained layout; > 0 enables StaticLayout wrapping at maxWidthPx.
    float maxWidthPx = 0.0f;
    int32_t letterSpacingPx = 0;
};

struct AndroidTextLayoutBuffers {
    Span<AndroidTextLineMetrics> lines{};
    Span<AndroidTextRunInfo> runs{};
    Span<AndroidTextClusterInfo> clusters{};
};

struct AndroidTextLayoutCounts {
    uint32_t lineCount = 0u;
    uint32_t runCount = 0u;
    uint32_t clusterCount = 0u;
    uint32_t requiredLines = 0u;
    uint32_t requiredRuns = 0u;
    uint32_t requiredClusters = 0u;
    bool bufferTooSmall = false;
};

struct AndroidStaticLayoutRaw {
    Span<const int32_t> header{};
    Span<const int32_t> lineInts{};
    Span<const float> lineFloats{};
    Span<const float> charPrimaryX{};
    Span<const float> charSecondaryX{};
    Span<const int32_t> charFlags{};
};

#if defined(__clang__) || defined(__GNUC__) || defined(_MSC_VER)
static_assert(__is_trivially_copyable(AndroidTextRunInfo));
static_assert(__is_trivially_copyable(AndroidTextClusterInfo));
static_assert(__is_trivially_copyable(AndroidTextLineMetrics));
static_assert(__is_trivially_copyable(AndroidTextParagraphMetrics));
static_assert(__is_trivially_copyable(AndroidTextCaretResult));
static_assert(__is_trivially_copyable(AndroidTextSelectionRect));
#endif

// Decodes one RFC-3629 UTF-8 scalar at offset. Rejects overlongs, surrogates, > U+10FFFF, and truncation.
[[nodiscard]] inline bool DecodeUtf8Scalar(StringView utf8, size_t offset, uint32_t& outCodepoint,
                                           size_t& outByteLen) noexcept {
    outCodepoint = 0u;
    outByteLen = 0u;
    if (offset >= utf8.Size() || utf8.Data() == nullptr) {
        return false;
    }
    const auto* bytes = reinterpret_cast<const uint8_t*>(utf8.Data());
    const size_t remaining = utf8.Size() - offset;
    const uint8_t b0 = bytes[offset];
    if (b0 < 0x80u) {
        outCodepoint = b0;
        outByteLen = 1u;
        return true;
    }
    if ((b0 & 0xE0u) == 0xC0u) {
        if (remaining < 2u) return false;
        const uint8_t b1 = bytes[offset + 1u];
        if ((b1 & 0xC0u) != 0x80u) return false;
        const uint32_t cp = (static_cast<uint32_t>(b0 & 0x1Fu) << 6u) | static_cast<uint32_t>(b1 & 0x3Fu);
        if (cp < 0x80u) return false;
        outCodepoint = cp;
        outByteLen = 2u;
        return true;
    }
    if ((b0 & 0xF0u) == 0xE0u) {
        if (remaining < 3u) return false;
        const uint8_t b1 = bytes[offset + 1u];
        const uint8_t b2 = bytes[offset + 2u];
        if ((b1 & 0xC0u) != 0x80u || (b2 & 0xC0u) != 0x80u) return false;
        const uint32_t cp = (static_cast<uint32_t>(b0 & 0x0Fu) << 12u) |
                            (static_cast<uint32_t>(b1 & 0x3Fu) << 6u) | static_cast<uint32_t>(b2 & 0x3Fu);
        if (cp < 0x800u || (cp >= 0xD800u && cp <= 0xDFFFu)) return false;
        outCodepoint = cp;
        outByteLen = 3u;
        return true;
    }
    if ((b0 & 0xF8u) == 0xF0u) {
        if (remaining < 4u) return false;
        const uint8_t b1 = bytes[offset + 1u];
        const uint8_t b2 = bytes[offset + 2u];
        const uint8_t b3 = bytes[offset + 3u];
        if ((b1 & 0xC0u) != 0x80u || (b2 & 0xC0u) != 0x80u || (b3 & 0xC0u) != 0x80u) return false;
        const uint32_t cp = (static_cast<uint32_t>(b0 & 0x07u) << 18u) |
                            (static_cast<uint32_t>(b1 & 0x3Fu) << 12u) |
                            (static_cast<uint32_t>(b2 & 0x3Fu) << 6u) | static_cast<uint32_t>(b3 & 0x3Fu);
        if (cp < 0x10000u || cp > 0x10FFFFu) return false;
        outCodepoint = cp;
        outByteLen = 4u;
        return true;
    }
    return false;
}

// Returns true for common Unicode combining marks, variation selectors, emoji modifiers, and keycap combiners
// that attach to the preceding base scalar in a grapheme cluster.
[[nodiscard]] constexpr bool IsClusterExtendCodepoint(uint32_t cp) noexcept {
    return (cp >= 0x0300u && cp <= 0x036Fu) || // Combining Diacritical Marks
           (cp >= 0x0483u && cp <= 0x0489u) || // Cyrillic combining marks
           (cp >= 0x0591u && cp <= 0x05BDu) || // Hebrew accents/points
           (cp >= 0x064Bu && cp <= 0x065Fu) || // Arabic harakat/combining marks
           (cp == 0x0670u) ||
           (cp >= 0x0900u && cp <= 0x0903u) || // Devanagari signs
           (cp >= 0x093Au && cp <= 0x094Fu) || // Devanagari vowel signs & virama
           (cp >= 0x0E31u && cp <= 0x0E3Au) || // Thai combining marks
           (cp >= 0x0E47u && cp <= 0x0E4Eu) ||
           (cp >= 0x1AB0u && cp <= 0x1AFFu) || // Combining Diacritical Marks Extended
           (cp >= 0x1DC0u && cp <= 0x1DFFu) || // Combining Diacritical Marks Supplement
           (cp >= 0x20D0u && cp <= 0x20FFu) || // Combining Diacritical Marks for Symbols (incl. U+20E3 keycap)
           (cp >= 0xFE00u && cp <= 0xFE0Fu) || // Variation Selectors (incl. U+FE0F emoji VS16)
           (cp >= 0xFE20u && cp <= 0xFE2Fu) || // Combining Half Marks
           (cp >= 0x1F3FBu && cp <= 0x1F3FFu); // Emoji Fitzpatrick skin-tone modifiers
}

// Builds a UTF-16 code-unit index -> UTF-8 byte offset table of length (outUtf16Length + 1).
// Entry [outUtf16Length] holds utf8.Size(). Both units of a surrogate pair map to the scalar's UTF-8 lead byte.
[[nodiscard]] inline bool BuildUtf8Utf16Map(StringView utf8, Span<uint32_t> outUtf16ToUtf8,
                                            uint32_t& outUtf16Length) noexcept {
    outUtf16Length = 0u;
    if (utf8.Size() > kAndroidTextMaxRunUtf8Bytes || (utf8.Size() > 0u && utf8.Data() == nullptr)) {
        return false;
    }
    if (outUtf16ToUtf8.IsEmpty() || outUtf16ToUtf8.Data() == nullptr) {
        return false;
    }
    size_t bytePos = 0u;
    uint32_t u16Pos = 0u;
    while (bytePos < utf8.Size()) {
        uint32_t cp = 0u;
        size_t len = 0u;
        if (!DecodeUtf8Scalar(utf8, bytePos, cp, len)) {
            return false;
        }
        const uint32_t u16Units = cp > 0xFFFFu ? 2u : 1u;
        if (static_cast<size_t>(u16Pos) + static_cast<size_t>(u16Units) >= outUtf16ToUtf8.Size() ||
            u16Pos + u16Units > kAndroidTextMaxUtf16Units) {
            return false;
        }
        outUtf16ToUtf8.Data()[u16Pos] = static_cast<uint32_t>(bytePos);
        if (u16Units == 2u) {
            outUtf16ToUtf8.Data()[u16Pos + 1u] = static_cast<uint32_t>(bytePos);
        }
        u16Pos += u16Units;
        bytePos += len;
    }
    outUtf16ToUtf8.Data()[u16Pos] = static_cast<uint32_t>(utf8.Size());
    outUtf16Length = u16Pos;
    return true;
}

// Converts an Android StaticLayout UTF-16 index to a valid UTF-8 scalar boundary byte offset.
// Never splits a UTF-16 surrogate pair; outClamped is set when index was out-of-range or mid-surrogate.
[[nodiscard]] inline uint32_t Utf16IndexToUtf8Byte(Span<const uint32_t> utf16ToUtf8, uint32_t utf16Length,
                                                   int64_t utf16Index, bool snapTrailingOnMidSurrogate,
                                                   bool& outClamped) noexcept {
    outClamped = false;
    if (utf16ToUtf8.Data() == nullptr || static_cast<size_t>(utf16Length) >= utf16ToUtf8.Size()) {
        outClamped = true;
        return 0u;
    }
    if (utf16Index <= 0) {
        outClamped = (utf16Index < 0);
        return utf16ToUtf8.Data()[0];
    }
    if (static_cast<uint64_t>(utf16Index) >= static_cast<uint64_t>(utf16Length)) {
        outClamped = (static_cast<uint64_t>(utf16Index) > static_cast<uint64_t>(utf16Length));
        return utf16ToUtf8.Data()[utf16Length];
    }
    const uint32_t idx = static_cast<uint32_t>(utf16Index);
    if (idx > 0u && utf16ToUtf8.Data()[idx] == utf16ToUtf8.Data()[idx - 1u]) {
        outClamped = true;
        return snapTrailingOnMidSurrogate ? utf16ToUtf8.Data()[idx + 1u] : utf16ToUtf8.Data()[idx];
    }
    return utf16ToUtf8.Data()[idx];
}

// Clamps a requested UTF-8 byte offset to [0, utf8.Size()] and snaps mid-scalar continuation bytes
// back to the lead byte boundary so carets never split a UTF-8 sequence.
[[nodiscard]] inline uint32_t ClampAndroidCaretUtf8Index(StringView utf8, uint32_t requestedByteOffset,
                                                         bool& outClamped) noexcept {
    outClamped = false;
    const uint32_t size = static_cast<uint32_t>(utf8.Size());
    if (size == 0u || utf8.Data() == nullptr) {
        outClamped = (requestedByteOffset != 0u);
        return 0u;
    }
    uint32_t pos = requestedByteOffset;
    if (pos > size) {
        pos = size;
        outClamped = true;
    }
    if (pos == size) {
        return pos;
    }
    const auto* bytes = reinterpret_cast<const uint8_t*>(utf8.Data());
    while (pos > 0u && (bytes[pos] & 0xC0u) == 0x80u) {
        --pos;
        outClamped = true;
    }
    return pos;
}

// Converts a UTF-8 byte offset to an Android StaticLayout UTF-16 code unit index, clamping out-of-range
// or mid-scalar offsets to the nearest valid scalar start. Returns false only on invalid UTF-8.
[[nodiscard]] inline bool Utf8ByteToUtf16Index(StringView utf8, uint32_t requestedByteOffset,
                                               uint32_t& outUtf16Index, bool& outClamped) noexcept {
    outUtf16Index = 0u;
    outClamped = false;
    if (utf8.Size() > kAndroidTextMaxRunUtf8Bytes || (utf8.Size() > 0u && utf8.Data() == nullptr)) {
        return false;
    }
    const uint32_t clampedByte = ClampAndroidCaretUtf8Index(utf8, requestedByteOffset, outClamped);
    size_t bytePos = 0u;
    uint32_t u16Pos = 0u;
    uint32_t targetU16 = 0u;
    bool matched = (clampedByte == 0u);
    while (bytePos < utf8.Size()) {
        uint32_t cp = 0u;
        size_t len = 0u;
        if (!DecodeUtf8Scalar(utf8, bytePos, cp, len)) {
            return false;
        }
        const uint32_t u16Units = cp > 0xFFFFu ? 2u : 1u;
        if (!matched && bytePos == clampedByte) {
            targetU16 = u16Pos;
            matched = true;
        }
        u16Pos += u16Units;
        bytePos += len;
    }
    outUtf16Index = matched ? targetU16 : u16Pos;
    return true;
}

// Clamps a caret X coordinate cleanly into [lineOriginX, lineOriginX + max(0, lineWidth)],
// guarding against NaN/Inf.
[[nodiscard]] inline float ClampAndroidCaretX(float rawX, float lineOriginX, float lineWidth,
                                              bool& outClamped) noexcept {
    outClamped = false;
    const float safeOrigin = isfinite(lineOriginX) ? lineOriginX : 0.0f;
    const float safeWidth = (isfinite(lineWidth) && lineWidth > 0.0f) ? lineWidth : 0.0f;
    const float maxX = safeOrigin + safeWidth;
    if (!isfinite(rawX)) {
        outClamped = true;
        return safeOrigin;
    }
    if (rawX < safeOrigin) {
        outClamped = true;
        return safeOrigin;
    }
    if (rawX > maxX) {
        outClamped = true;
        return maxX;
    }
    return rawX;
}

// Stable in-place visual sort for BiDi runs on a line (left-to-right by originX).
// Breaks exact originX ties deterministically by base writing direction.
inline void SortAndroidRunsVisual(Span<AndroidTextRunInfo> runs, bool baseRtl) noexcept {
    if (runs.Data() == nullptr || runs.Size() == 0u) {
        return;
    }
    const size_t n = runs.Size();
    for (size_t i = 1u; i < n; ++i) {
        const AndroidTextRunInfo key = runs.Data()[i];
        size_t j = i;
        while (j > 0u) {
            const AndroidTextRunInfo& prev = runs.Data()[j - 1u];
            const bool swap = (prev.originX > key.originX) ||
                              (prev.originX == key.originX &&
                               (baseRtl ? (prev.utf16Start < key.utf16Start) : (prev.utf16Start > key.utf16Start)));
            if (!swap) {
                break;
            }
            runs.Data()[j] = prev;
            --j;
        }
        runs.Data()[j] = key;
    }
    for (size_t i = 0u; i < n; ++i) {
        runs.Data()[i].visualOrder = static_cast<uint32_t>(i);
    }
}

// Stable in-place logical sort for BiDi runs (ascending by UTF-16 string offset).
inline void SortAndroidRunsLogical(Span<AndroidTextRunInfo> runs) noexcept {
    if (runs.Data() == nullptr || runs.Size() == 0u) {
        return;
    }
    const size_t n = runs.Size();
    for (size_t i = 1u; i < n; ++i) {
        const AndroidTextRunInfo key = runs.Data()[i];
        size_t j = i;
        while (j > 0u) {
            const AndroidTextRunInfo& prev = runs.Data()[j - 1u];
            const bool swap = (prev.utf16Start > key.utf16Start) ||
                              (prev.utf16Start == key.utf16Start && prev.utf16Length > key.utf16Length);
            if (!swap) {
                break;
            }
            runs.Data()[j] = prev;
            --j;
        }
        runs.Data()[j] = key;
    }
}

// Resolves a StaticLayout cluster's horizontal edge X for a UTF-16 boundary offset inside a BiDi run.
// When the run direction differs from the line's paragraph direction, Android Layout.getSecondaryHorizontal
// supplies the exact embedded-run edge at BiDi run entry/exit boundaries.
[[nodiscard]] inline float ResolveStaticLayoutEdgeX(uint32_t offset, bool atBidiBoundary, bool runRtl,
                                                    bool paragraphRtl, Span<const float> charPrimaryX,
                                                    Span<const float> charSecondaryX) noexcept {
    const float prim = (offset < charPrimaryX.Size() && isfinite(charPrimaryX.Data()[offset]))
                           ? charPrimaryX.Data()[offset]
                           : 0.0f;
    if (atBidiBoundary && runRtl != paragraphRtl && offset < charSecondaryX.Size() &&
        isfinite(charSecondaryX.Data()[offset])) {
        return charSecondaryX.Data()[offset];
    }
    return prim;
}

// Assembles deterministic lines, visually-sorted BiDi runs, and UTF-16<->UTF-8 clusters from
// Android StaticLayout's raw line/character arrays (zero heap allocations, zero STL).
[[nodiscard]] inline bool AssembleParagraphFromStaticLayout(
    StringView textUtf8, bool baseRtl, const AndroidStaticLayoutRaw& raw, AndroidTextLayoutBuffers buffers,
    AndroidTextParagraphMetrics& outMetrics, AndroidTextLayoutCounts& outCounts) noexcept {
    outMetrics = {};
    outCounts = {};
    outMetrics.baseRtl = baseRtl;
    outMetrics.utf8ByteLength = static_cast<uint32_t>(textUtf8.Size());

    uint32_t utf16ToUtf8[kAndroidTextMaxUtf16Units + 1u]{};
    uint32_t utf16Length = 0u;
    if (!BuildUtf8Utf16Map(textUtf8, {utf16ToUtf8, kAndroidTextMaxUtf16Units + 1u}, utf16Length)) {
        return false;
    }
    outMetrics.utf16UnitLength = utf16Length;
    if (utf16Length == 0u) {
        outMetrics.paragraphRtl = baseRtl;
        return true;
    }

    if (raw.header.Size() < kAndroidLayoutHeaderIntCount || raw.header.Data() == nullptr ||
        raw.charPrimaryX.Size() < static_cast<size_t>(utf16Length) + 1u || raw.charPrimaryX.Data() == nullptr ||
        raw.charSecondaryX.Size() < static_cast<size_t>(utf16Length) + 1u || raw.charSecondaryX.Data() == nullptr ||
        raw.charFlags.Size() < static_cast<size_t>(utf16Length) || raw.charFlags.Data() == nullptr) {
        return false;
    }
    if (raw.header.Data()[0] < 0 || raw.header.Data()[1] != static_cast<int32_t>(utf16Length)) {
        return false;
    }
    const uint32_t totalLines = static_cast<uint32_t>(raw.header.Data()[0]);
    outMetrics.paragraphRtl = raw.header.Data()[2] < 0;
    outCounts.requiredLines = totalLines;
    if (totalLines == 0u) {
        return true;
    }

    const uint32_t clampedLines = totalLines > kAndroidTextMaxLines ? kAndroidTextMaxLines : totalLines;
    if (totalLines > kAndroidTextMaxLines) {
        outMetrics.truncated = true;
    }
    const size_t availableLineInts = raw.lineInts.Data() ? (raw.lineInts.Size() / kAndroidLayoutLineIntStride) : 0u;
    const size_t availableLineFloats =
        raw.lineFloats.Data() ? (raw.lineFloats.Size() / kAndroidLayoutLineFloatStride) : 0u;
    if (availableLineInts < clampedLines || availableLineFloats < clampedLines) {
        return false;
    }

    uint32_t runCursor = 0u;
    uint32_t clusterCursor = 0u;
    float maxLineW = 0.0f;
    float totalBottom = 0.0f;
    outMetrics.lineCount = clampedLines;

    for (uint32_t li = 0u; li < clampedLines; ++li) {
        const size_t ib = static_cast<size_t>(li) * kAndroidLayoutLineIntStride;
        const size_t fb = static_cast<size_t>(li) * kAndroidLayoutLineFloatStride;
        const int32_t rawStart = raw.lineInts.Data()[ib + 0u];
        const int32_t rawEnd = raw.lineInts.Data()[ib + 1u];
        const int32_t rawParaDir = raw.lineInts.Data()[ib + 2u];
        const int32_t rawVisEnd = raw.lineInts.Data()[ib + 3u];
        if (rawStart < 0 || rawEnd < rawStart || rawEnd > static_cast<int32_t>(utf16Length)) {
            return false;
        }
        const uint32_t lineU16Start = static_cast<uint32_t>(rawStart);
        const uint32_t lineU16End = static_cast<uint32_t>(rawEnd);
        const uint32_t lineVisEnd =
            (rawVisEnd >= rawStart && rawVisEnd <= rawEnd) ? static_cast<uint32_t>(rawVisEnd) : lineU16End;
        const bool lineParaRtl = rawParaDir < 0;

        bool clamped = false;
        const uint32_t lineU8Start = Utf16IndexToUtf8Byte({utf16ToUtf8, utf16Length + 1u}, utf16Length,
                                                          lineU16Start, false, clamped);
        const uint32_t lineU8End =
            Utf16IndexToUtf8Byte({utf16ToUtf8, utf16Length + 1u}, utf16Length, lineU16End, true, clamped);

        const float lineLeft = isfinite(raw.lineFloats.Data()[fb + 0u]) ? raw.lineFloats.Data()[fb + 0u] : 0.0f;
        const float lineWidth =
            (isfinite(raw.lineFloats.Data()[fb + 2u]) && raw.lineFloats.Data()[fb + 2u] > 0.0f)
                ? raw.lineFloats.Data()[fb + 2u]
                : 0.0f;
        const float lineTop = isfinite(raw.lineFloats.Data()[fb + 3u]) ? raw.lineFloats.Data()[fb + 3u] : 0.0f;
        const float lineBottom = isfinite(raw.lineFloats.Data()[fb + 4u]) ? raw.lineFloats.Data()[fb + 4u] : lineTop;
        const float lineBaseline =
            isfinite(raw.lineFloats.Data()[fb + 5u]) ? raw.lineFloats.Data()[fb + 5u] : lineBottom;
        const float lineAscent =
            (isfinite(raw.lineFloats.Data()[fb + 6u]) && raw.lineFloats.Data()[fb + 6u] > 0.0f)
                ? raw.lineFloats.Data()[fb + 6u]
                : 0.0f;
        const float lineDescent =
            (isfinite(raw.lineFloats.Data()[fb + 7u]) && raw.lineFloats.Data()[fb + 7u] > 0.0f)
                ? raw.lineFloats.Data()[fb + 7u]
                : 0.0f;
        const float lineHeight = lineBottom >= lineTop ? (lineBottom - lineTop) : (lineAscent + lineDescent);
        const float lineLeading =
            lineHeight > (lineAscent + lineDescent) ? (lineHeight - lineAscent - lineDescent) : 0.0f;

        AndroidTextLineMetrics lm{};
        lm.lineIndex = li;
        lm.utf16Start = lineU16Start;
        lm.utf16Length = lineU16End - lineU16Start;
        lm.utf16VisibleEnd = lineVisEnd;
        lm.utf8Start = lineU8Start;
        lm.utf8Length = lineU8End >= lineU8Start ? (lineU8End - lineU8Start) : 0u;
        lm.firstRunIndex = runCursor;
        lm.firstClusterIndex = clusterCursor;
        lm.originX = lineLeft;
        lm.top = lineTop;
        lm.bottom = lineTop + lineHeight;
        lm.baselineY = lineBaseline;
        lm.width = lineWidth;
        lm.height = lineHeight;
        lm.ascent = lineAscent;
        lm.descent = lineDescent;
        lm.leading = lineLeading;
        lm.paragraphRtl = lineParaRtl;

        uint32_t writtenRuns = 0u;
        uint32_t writtenClusters = 0u;

        // Partition the line into maximal contiguous BiDi runs first so embedded run boundaries are exact,
        // then split sub-runs whenever color-emoji status changes.
        uint32_t bidiPos = lineU16Start;
        while (bidiPos < lineU16End) {
            const uint32_t bidiFlags = static_cast<uint32_t>(raw.charFlags.Data()[bidiPos]);
            const bool bidiRtl = (bidiFlags & kAndroidCharFlagRtl) != 0u;
            uint32_t bidiEnd = bidiPos + 1u;
            while (bidiEnd < lineU16End &&
                   ((static_cast<uint32_t>(raw.charFlags.Data()[bidiEnd]) & kAndroidCharFlagRtl) != 0u) == bidiRtl) {
                ++bidiEnd;
            }

            uint32_t runPos = bidiPos;
            while (runPos < bidiEnd) {
                const bool runColor = IsColorEmojiCharFlag(static_cast<uint32_t>(raw.charFlags.Data()[runPos]));
                uint32_t runEnd = runPos + 1u;
                while (runEnd < bidiEnd &&
                       IsColorEmojiCharFlag(static_cast<uint32_t>(raw.charFlags.Data()[runEnd])) == runColor) {
                    ++runEnd;
                }
                // Never split a UTF-16 surrogate pair across runs.
                if (runEnd < bidiEnd && utf16ToUtf8[runEnd] == utf16ToUtf8[runEnd - 1u]) {
                    ++runEnd;
                }

                const uint32_t logicalRunIdx = outMetrics.totalRunCount;
                uint32_t runClusterCount = 0u;
                float runMinX = 1e30f;
                float runMaxX = -1e30f;
                bool hasClusterBounds = false;

                // Extract clusters within [runPos, runEnd), grouping surrogate pairs, combining marks,
                // variation selectors, skin-tone modifiers, and ZWJ emoji sequences.
                uint32_t cPos = runPos;
                while (cPos < runEnd) {
                    uint32_t cEnd = cPos + 1u;
                    if (cEnd < runEnd && utf16ToUtf8[cEnd] == utf16ToUtf8[cPos]) {
                        ++cEnd; // Surrogate pair.
                    }
                    while (cEnd < runEnd) {
                        const uint32_t nextByte = utf16ToUtf8[cEnd];
                        uint32_t nextCp = 0u;
                        size_t nextLen = 0u;
                        if (!DecodeUtf8Scalar(textUtf8, nextByte, nextCp, nextLen)) {
                            break;
                        }
                        const uint32_t nextUnits = nextCp > 0xFFFFu ? 2u : 1u;
                        if (nextCp == 0x200Du) {
                            // ZWJ joins following scalar into the same grapheme/emoji cluster.
                            cEnd += nextUnits;
                            if (cEnd < runEnd) {
                                uint32_t joinedCp = 0u;
                                size_t joinedLen = 0u;
                                if (DecodeUtf8Scalar(textUtf8, utf16ToUtf8[cEnd], joinedCp, joinedLen)) {
                                    const uint32_t joinedUnits = joinedCp > 0xFFFFu ? 2u : 1u;
                                    cEnd = (cEnd + joinedUnits <= runEnd) ? (cEnd + joinedUnits) : runEnd;
                                }
                            }
                            continue;
                        }
                        if (IsClusterExtendCodepoint(nextCp)) {
                            cEnd = (cEnd + nextUnits <= runEnd) ? (cEnd + nextUnits) : runEnd;
                            continue;
                        }
                        break;
                    }

                    const bool startAtBidiBoundary = (cPos == bidiPos);
                    const bool endAtBidiBoundary = (cEnd == bidiEnd);
                    const float leadX = ResolveStaticLayoutEdgeX(cPos, startAtBidiBoundary, bidiRtl, lineParaRtl,
                                                                 raw.charPrimaryX, raw.charSecondaryX);
                    const float trailX = ResolveStaticLayoutEdgeX(cEnd, endAtBidiBoundary, bidiRtl, lineParaRtl,
                                                                  raw.charPrimaryX, raw.charSecondaryX);
                    const float secLeadX =
                        (cPos < raw.charSecondaryX.Size() && isfinite(raw.charSecondaryX.Data()[cPos]))
                            ? raw.charSecondaryX.Data()[cPos]
                            : leadX;

                    const float lo = fminf(leadX, trailX);
                    const float hi = fmaxf(leadX, trailX);
                    if (!hasClusterBounds) {
                        runMinX = lo;
                        runMaxX = hi;
                        hasClusterBounds = true;
                    } else {
                        if (lo < runMinX) runMinX = lo;
                        if (hi > runMaxX) runMaxX = hi;
                    }

                    const uint32_t u8Start = Utf16IndexToUtf8Byte({utf16ToUtf8, utf16Length + 1u}, utf16Length, cPos,
                                                                  false, clamped);
                    const uint32_t u8End = Utf16IndexToUtf8Byte({utf16ToUtf8, utf16Length + 1u}, utf16Length, cEnd,
                                                                true, clamped);

                    AndroidTextClusterInfo cl{};
                    cl.lineIndex = li;
                    cl.runIndex = logicalRunIdx;
                    cl.utf16Start = cPos;
                    cl.utf16Length = cEnd - cPos;
                    cl.utf8Start = u8Start;
                    cl.utf8Length = u8End >= u8Start ? (u8End - u8Start) : 0u;
                    cl.glyphStart = runClusterCount;
                    cl.glyphCount = 1u;
                    cl.leadingX = leadX;
                    cl.trailingX = trailX;
                    cl.secondaryLeadingX = secLeadX;
                    cl.isRtl = bidiRtl;
                    cl.isColorEmoji = runColor;

                    ++runClusterCount;
                    ++outCounts.requiredClusters;
                    ++outMetrics.totalClusterCount;
                    ++outMetrics.totalGlyphCount;
                    if (clusterCursor < buffers.clusters.Size() && buffers.clusters.Data()) {
                        buffers.clusters.Data()[clusterCursor++] = cl;
                        ++writtenClusters;
                    } else if (buffers.clusters.Data() != nullptr) {
                        outCounts.bufferTooSmall = true;
                    }

                    cPos = cEnd;
                }

                const uint32_t runU8Start = Utf16IndexToUtf8Byte({utf16ToUtf8, utf16Length + 1u}, utf16Length, runPos,
                                                                 false, clamped);
                const uint32_t runU8End = Utf16IndexToUtf8Byte({utf16ToUtf8, utf16Length + 1u}, utf16Length, runEnd,
                                                               true, clamped);

                AndroidTextRunInfo runInfo{};
                runInfo.lineIndex = li;
                runInfo.visualOrder = writtenRuns;
                runInfo.utf16Start = runPos;
                runInfo.utf16Length = runEnd - runPos;
                runInfo.utf8Start = runU8Start;
                runInfo.utf8Length = runU8End >= runU8Start ? (runU8End - runU8Start) : 0u;
                runInfo.glyphCount = runClusterCount;
                runInfo.actualFontId = 1u;
                runInfo.originX = hasClusterBounds ? runMinX : lineLeft;
                runInfo.advanceWidth = hasClusterBounds ? fmaxf(0.0f, runMaxX - runMinX) : 0.0f;
                runInfo.ascent = lineAscent;
                runInfo.descent = lineDescent;
                runInfo.leading = lineLeading;
                uint8_t runFlags = 0u;
                if (bidiRtl) runFlags |= static_cast<uint8_t>(AndroidTextRunFlags::RightToLeft);
                if (runColor) runFlags |= static_cast<uint8_t>(AndroidTextRunFlags::HasColorGlyphs);
                runInfo.flags = runFlags;

                ++outCounts.requiredRuns;
                ++outMetrics.totalRunCount;
                if (runColor) {
                    ++outMetrics.colorEmojiRunCount;
                    lm.hasColorGlyphs = true;
                }
                if (runCursor < buffers.runs.Size() && buffers.runs.Data()) {
                    buffers.runs.Data()[runCursor++] = runInfo;
                    ++writtenRuns;
                } else if (buffers.runs.Data() != nullptr) {
                    outCounts.bufferTooSmall = true;
                }

                runPos = runEnd;
            }
            bidiPos = bidiEnd;
        }

        lm.runCount = writtenRuns;
        lm.clusterCount = writtenClusters;
        if (writtenRuns > 1u && buffers.runs.Data()) {
            SortAndroidRunsVisual({buffers.runs.Data() + lm.firstRunIndex, writtenRuns}, lineParaRtl);
        }

        if (lm.width > maxLineW) maxLineW = lm.width;
        if (lm.bottom > totalBottom) totalBottom = lm.bottom;
        if (li < buffers.lines.Size() && buffers.lines.Data()) {
            buffers.lines.Data()[li] = lm;
            outCounts.lineCount = li + 1u;
        } else if (buffers.lines.Data() != nullptr) {
            outCounts.bufferTooSmall = true;
        }
    }

    outMetrics.width = maxLineW;
    outMetrics.height = totalBottom;
    outCounts.runCount = runCursor;
    outCounts.clusterCount = clusterCursor;
    return !outCounts.bufferTooSmall;
}

// Portable BiDi-aware cluster hit-testing at horizontal coordinate queryX on a single line.
// Resolves leading vs trailing half per cluster direction (LTR vs RTL) and clamps out-of-bounds hits.
inline void HitTestClustersAtX(Span<const AndroidTextClusterInfo> clusters, float queryX, uint32_t lineIndex,
                               float lineOriginX, float lineTop, float lineHeight, uint32_t lineUtf8Start,
                               uint32_t lineUtf16Start, bool baseRtl, AndroidTextCaretResult& outCaret) noexcept {
    outCaret = {};
    outCaret.lineIndex = lineIndex;
    outCaret.top = lineTop;
    outCaret.height = lineHeight;
    outCaret.isRtl = baseRtl;

    if (clusters.IsEmpty() || clusters.Data() == nullptr) {
        outCaret.x = isfinite(lineOriginX) ? lineOriginX : 0.0f;
        outCaret.secondaryX = outCaret.x;
        outCaret.utf8ByteOffset = lineUtf8Start;
        outCaret.utf16Index = lineUtf16Start;
        outCaret.clamped = true;
        return;
    }

    size_t leftmostIdx = 0u;
    size_t rightmostIdx = 0u;
    float minLineX = fminf(clusters.Data()[0].leadingX, clusters.Data()[0].trailingX);
    float maxLineX = fmaxf(clusters.Data()[0].leadingX, clusters.Data()[0].trailingX);

    for (size_t i = 1u; i < clusters.Size(); ++i) {
        const AndroidTextClusterInfo& c = clusters.Data()[i];
        const float lo = fminf(c.leadingX, c.trailingX);
        const float hi = fmaxf(c.leadingX, c.trailingX);
        if (lo < minLineX) {
            minLineX = lo;
            leftmostIdx = i;
        }
        if (hi > maxLineX) {
            maxLineX = hi;
            rightmostIdx = i;
        }
    }

    auto setFromClusterEdge = [&](const AndroidTextClusterInfo& c, bool trailing, bool clamped) noexcept {
        outCaret.isRtl = c.isRtl;
        outCaret.isTrailing = trailing;
        outCaret.clamped = clamped;
        outCaret.utf16Index = trailing ? (c.utf16Start + c.utf16Length) : c.utf16Start;
        outCaret.utf8ByteOffset = trailing ? (c.utf8Start + c.utf8Length) : c.utf8Start;
        outCaret.x = trailing ? c.trailingX : c.leadingX;
        outCaret.secondaryX = trailing ? c.trailingX : c.secondaryLeadingX;
    };

    if (!isfinite(queryX) || queryX <= minLineX) {
        const AndroidTextClusterInfo& leftC = clusters.Data()[leftmostIdx];
        setFromClusterEdge(leftC, leftC.isRtl, !isfinite(queryX) || queryX < minLineX);
        return;
    }
    if (queryX >= maxLineX) {
        const AndroidTextClusterInfo& rightC = clusters.Data()[rightmostIdx];
        setFromClusterEdge(rightC, !rightC.isRtl, queryX > maxLineX);
        return;
    }

    size_t bestIdx = 0u;
    float bestDist = 1e30f;
    for (size_t i = 0u; i < clusters.Size(); ++i) {
        const AndroidTextClusterInfo& c = clusters.Data()[i];
        const float lo = fminf(c.leadingX, c.trailingX);
        const float hi = fmaxf(c.leadingX, c.trailingX);
        if (queryX >= lo && queryX <= hi) {
            bestIdx = i;
            break;
        }
        const float mid = 0.5f * (lo + hi);
        const float dist = fabsf(queryX - mid);
        if (dist < bestDist) {
            bestDist = dist;
            bestIdx = i;
        }
    }

    const AndroidTextClusterInfo& hit = clusters.Data()[bestIdx];
    const float midX = 0.5f * (hit.leadingX + hit.trailingX);
    const bool trailing = hit.isRtl ? (queryX < midX) : (queryX >= midX);
    setFromClusterEdge(hit, trailing, false);
}

// Builds merged, disjoint visual selection rectangles for logical UTF-8 range [selUtf8Start, selUtf8End)
// across a single line's clusters (supporting split BiDi visual ranges).
[[nodiscard]] inline bool BuildSelectionRectsFromClusters(Span<const AndroidTextClusterInfo> clusters,
                                                          uint32_t lineIndex, float lineTop, float lineHeight,
                                                          uint32_t selUtf8Start, uint32_t selUtf8End,
                                                          Span<AndroidTextSelectionRect> outRects,
                                                          uint32_t& outRectCount) noexcept {
    outRectCount = 0u;
    if (selUtf8Start > selUtf8End) {
        const uint32_t tmp = selUtf8Start;
        selUtf8Start = selUtf8End;
        selUtf8End = tmp;
    }
    if (selUtf8Start == selUtf8End || clusters.IsEmpty() || clusters.Data() == nullptr) {
        return true;
    }

    struct VisualSeg {
        float x0;
        float x1;
        uint32_t u8Start;
        uint32_t u8End;
        bool isRtl;
    };
    VisualSeg segs[kAndroidTextMaxClusters]{};
    uint32_t segCount = 0u;

    for (size_t i = 0u; i < clusters.Size(); ++i) {
        const AndroidTextClusterInfo& c = clusters.Data()[i];
        const uint32_t cEnd = c.utf8Start + c.utf8Length;
        if (cEnd <= selUtf8Start || c.utf8Start >= selUtf8End) {
            continue;
        }
        if (segCount >= kAndroidTextMaxClusters) {
            return false;
        }
        const float lo = fminf(c.leadingX, c.trailingX);
        const float hi = fmaxf(c.leadingX, c.trailingX);
        if (!isfinite(lo) || !isfinite(hi) || hi < lo) {
            continue;
        }
        segs[segCount++] = {lo, hi, c.utf8Start, cEnd, c.isRtl};
    }

    if (segCount == 0u) {
        return true;
    }

    for (uint32_t i = 1u; i < segCount; ++i) {
        const VisualSeg key = segs[i];
        uint32_t j = i;
        while (j > 0u && segs[j - 1u].x0 > key.x0) {
            segs[j] = segs[j - 1u];
            --j;
        }
        segs[j] = key;
    }

    constexpr float kMergeEpsilonPx = 0.5f;
    uint32_t written = 0u;
    VisualSeg cur = segs[0];
    for (uint32_t i = 1u; i < segCount; ++i) {
        if (segs[i].x0 <= cur.x1 + kMergeEpsilonPx && segs[i].isRtl == cur.isRtl) {
            if (segs[i].x1 > cur.x1) cur.x1 = segs[i].x1;
            if (segs[i].u8Start < cur.u8Start) cur.u8Start = segs[i].u8Start;
            if (segs[i].u8End > cur.u8End) cur.u8End = segs[i].u8End;
        } else {
            if (written >= outRects.Size() || outRects.Data() == nullptr) {
                return false;
            }
            outRects.Data()[written++] = {lineIndex, cur.x0, lineTop, cur.x1 - cur.x0, lineHeight, cur.u8Start,
                                          cur.u8End - cur.u8Start, cur.isRtl};
            cur = segs[i];
        }
    }
    if (written >= outRects.Size() || outRects.Data() == nullptr) {
        return false;
    }
    outRects.Data()[written++] = {lineIndex, cur.x0, lineTop, cur.x1 - cur.x0, lineHeight, cur.u8Start,
                                  cur.u8End - cur.u8Start, cur.isRtl};
    outRectCount = written;
    return true;
}

#if NOVA_ANDROID_FONT_HAS_JNI

// Called only on the Activity's Looper, including destruction of the class reference.
class AndroidFont final : public ui::IGlyphRasterizer {
public:
    [[nodiscard]] bool SupportsTextRuns() const noexcept override { return true; }
    ~AndroidFont() override;
    [[nodiscard]] bool Bind(JNIEnv* thread, jclass activity) noexcept;
    void Unbind() noexcept;
    [[nodiscard]] ui::GlyphRasterizerBackend BackendKind() const noexcept override {
        return ui::GlyphRasterizerBackend::AndroidNative;
    }
    [[nodiscard]] ui::FontFaceMetrics QueryFaceMetrics(StringView family, uint16_t size, uint16_t weight,
                                                       float scale) const noexcept override;
    [[nodiscard]] bool RasterizeGlyph(const ui::GlyphRasterizeRequest& request, Span<uint8_t> pixels,
                                      ui::RasterizedGlyphInfo& info) noexcept override;

    // Extracts Android StaticLayout multi-line metrics, paragraph direction, BiDi runs,
    // UTF-16<->UTF-8 clusters, and color-emoji flags via GameActivity.layoutAnalyze.
    [[nodiscard]] bool AnalyzeLayout(const AndroidTextLayoutRequest& request, AndroidTextLayoutBuffers buffers,
                                     AndroidTextParagraphMetrics& outMetrics,
                                     AndroidTextLayoutCounts& outCounts) const noexcept;

    // Resolves visual caret coordinates (primary + BiDi secondary split offset) for a UTF-8 byte offset
    // via GameActivity.layoutCaretForOffset.
    [[nodiscard]] bool CaretForUtf8Index(const AndroidTextLayoutRequest& request, uint32_t utf8ByteOffset,
                                         AndroidTextCaretResult& outCaret) const noexcept;

    // Performs point hit-testing via Layout.getLineForVertical + Layout.getOffsetForHorizontal
    // and returns clamped UTF-8 caret info.
    [[nodiscard]] bool HitTestPosition(const AndroidTextLayoutRequest& request, float xPx, float yPx,
                                       AndroidTextCaretResult& outCaret) const noexcept;

    // Computes disjoint visual selection rectangles across one or multiple lines for a logical UTF-8 range.
    [[nodiscard]] bool QuerySelectionRects(const AndroidTextLayoutRequest& request, uint32_t selUtf8Start,
                                           uint32_t selUtf8End, Span<AndroidTextSelectionRect> outRects,
                                           uint32_t& outRectCount) const noexcept;

    // Queries whether the resolved Android font(s) for a glyph or run render color emoji glyphs.
    [[nodiscard]] bool HasColorEmojiGlyphs(const ui::GlyphRasterizeRequest& request,
                                           bool& outHasColorGlyphs) const noexcept;

private:
    static constexpr size_t kCachedFamilyCapacity = 128;
    [[nodiscard]] jbyteArray AcquireFamilyArray(StringView family) const noexcept;
    [[nodiscard]] jint Query(StringView family, int32_t cp, float size, uint16_t weight, uint8_t style,
                             Span<uint8_t> pixels, float (&metrics)[6], StringView run = {}, bool rtl = false,
                             int32_t letterSpacingPx = 0) const noexcept;
    JNIEnv* env = nullptr;
    jclass owner = nullptr;
    jmethodID glyph = nullptr;
    jfloatArray metricsArray = nullptr;
    mutable jbyteArray cachedFamilyArray = nullptr;
    mutable char cachedFamily[kCachedFamilyCapacity]{};
    mutable size_t cachedFamilySize = 0;
    mutable bool hasCachedFamily = false;
};

#endif // NOVA_ANDROID_FONT_HAS_JNI

} // namespace nova::android_game
