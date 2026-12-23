#pragma once

#include <math.h>
#include <stddef.h>
#include <stdint.h>
#include <type_traits>

#include "sequence/span.hpp"
#include "text/string_view.hpp"

namespace nova::ios_host {

// Portable, zero-STL, zero-ObjC++ CoreText layout contract and algorithms.
// Shared between Objective-C++ shells/ios/core_text.mm (compiled under Xcode/iPhoneOS)
// and Windows/Linux host contract unit tests (shells/ios/tests/core_text_layout_test.cpp).

inline constexpr uint32_t kCoreTextMaxRunUtf8Bytes = 4096u;
inline constexpr uint32_t kCoreTextMaxUtf16Units = 4096u;
inline constexpr uint32_t kCoreTextMaxRunsPerLine = 64u;
inline constexpr uint32_t kCoreTextMaxLines = 128u;
inline constexpr uint32_t kCoreTextMaxClusters = 512u;
inline constexpr uint32_t kCoreTextMaxSelectionRects = 64u;

// Mirrors Apple CoreText kCTFontTraitColorGlyphs / kCTFontColorGlyphsTrait (1u << 13).
inline constexpr uint32_t kCoreTextFontTraitColorGlyphs = 1u << 13u;

enum class CoreTextRunFlags : uint8_t {
    None = 0u,
    RightToLeft = 1u << 0u,
    NonMonotonic = 1u << 1u,
    HasColorGlyphs = 1u << 2u,
};

[[nodiscard]] constexpr uint8_t operator|(CoreTextRunFlags a, CoreTextRunFlags b) noexcept {
    return static_cast<uint8_t>(static_cast<uint8_t>(a) | static_cast<uint8_t>(b));
}

[[nodiscard]] constexpr bool HasCoreTextRunFlag(uint8_t flags, CoreTextRunFlags bit) noexcept {
    return (flags & static_cast<uint8_t>(bit)) != 0u;
}

[[nodiscard]] constexpr bool IsColorEmojiFontTraits(uint32_t ctFontSymbolicTraits) noexcept {
    return (ctFontSymbolicTraits & kCoreTextFontTraitColorGlyphs) != 0u;
}

struct CoreTextRunInfo {
    uint32_t lineIndex = 0u;
    uint32_t visualOrder = 0u;
    uint32_t utf16Start = 0u;
    uint32_t utf16Length = 0u;
    uint32_t utf8Start = 0u;
    uint32_t utf8Length = 0u;
    uint32_t glyphCount = 0u;
    uint32_t actualFontId = 0u;
    float originX = 0.0f;
    float advanceWidth = 0.0f;
    float ascent = 0.0f;
    float descent = 0.0f;
    float leading = 0.0f;
    uint8_t flags = 0u;

    [[nodiscard]] constexpr bool IsRtl() const noexcept {
        return HasCoreTextRunFlag(flags, CoreTextRunFlags::RightToLeft);
    }
    [[nodiscard]] constexpr bool IsNonMonotonic() const noexcept {
        return HasCoreTextRunFlag(flags, CoreTextRunFlags::NonMonotonic);
    }
    [[nodiscard]] constexpr bool HasColorGlyphs() const noexcept {
        return HasCoreTextRunFlag(flags, CoreTextRunFlags::HasColorGlyphs);
    }
};

struct CoreTextClusterInfo {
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
    bool isRtl = false;
    bool isColorEmoji = false;
};

struct CoreTextLineMetrics {
    uint32_t lineIndex = 0u;
    uint32_t utf16Start = 0u;
    uint32_t utf16Length = 0u;
    uint32_t utf8Start = 0u;
    uint32_t utf8Length = 0u;
    uint32_t firstRunIndex = 0u;
    uint32_t runCount = 0u;
    uint32_t firstClusterIndex = 0u;
    uint32_t clusterCount = 0u;
    float originX = 0.0f;
    float top = 0.0f;
    float baselineY = 0.0f;
    float width = 0.0f;
    float height = 0.0f;
    float ascent = 0.0f;
    float descent = 0.0f;
    float leading = 0.0f;
    bool hasColorGlyphs = false;
};

struct CoreTextParagraphMetrics {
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
    bool truncated = false;
};

struct CoreTextCaretResult {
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

struct CoreTextSelectionRect {
    uint32_t lineIndex = 0u;
    float x = 0.0f;
    float y = 0.0f;
    float width = 0.0f;
    float height = 0.0f;
    uint32_t utf8Start = 0u;
    uint32_t utf8Length = 0u;
    bool isRtl = false;
};

struct CoreTextLayoutRequest {
    StringView family{};
    StringView textUtf8{};
    uint16_t pixelSize = 20u;
    uint16_t weight = 400u;
    float scale = 1.0f;
    uint8_t style = 0u;
    bool baseRtl = false;
    // <= 0 selects unconstrained single-line layout; > 0 enables CTFramesetter wrapping.
    float maxWidthPx = 0.0f;
    int32_t letterSpacingPx = 0;
};

struct CoreTextLayoutBuffers {
    Span<CoreTextLineMetrics> lines{};
    Span<CoreTextRunInfo> runs{};
    Span<CoreTextClusterInfo> clusters{};
};

struct CoreTextLayoutCounts {
    uint32_t lineCount = 0u;
    uint32_t runCount = 0u;
    uint32_t clusterCount = 0u;
    uint32_t requiredLines = 0u;
    uint32_t requiredRuns = 0u;
    uint32_t requiredClusters = 0u;
    bool bufferTooSmall = false;
};

static_assert(std::is_trivially_copyable_v<CoreTextRunInfo>);
static_assert(std::is_trivially_copyable_v<CoreTextClusterInfo>);
static_assert(std::is_trivially_copyable_v<CoreTextLineMetrics>);
static_assert(std::is_trivially_copyable_v<CoreTextParagraphMetrics>);
static_assert(std::is_trivially_copyable_v<CoreTextCaretResult>);
static_assert(std::is_trivially_copyable_v<CoreTextSelectionRect>);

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

// Builds a UTF-16 code-unit index -> UTF-8 byte offset table of length (outUtf16Length + 1).
// Entry [outUtf16Length] holds utf8.Size(). Both units of a surrogate pair map to the scalar's UTF-8 lead byte.
[[nodiscard]] inline bool BuildUtf8Utf16Map(StringView utf8, Span<uint32_t> outUtf16ToUtf8,
                                            uint32_t& outUtf16Length) noexcept {
    outUtf16Length = 0u;
    if (utf8.Size() > kCoreTextMaxRunUtf8Bytes || (utf8.Size() > 0u && utf8.Data() == nullptr)) {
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
            u16Pos + u16Units > kCoreTextMaxUtf16Units) {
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

// Converts a CoreText UTF-16 index to a valid UTF-8 scalar boundary byte offset.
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
    // Mid-surrogate detection: low surrogate shares identical UTF-8 lead offset with preceding high surrogate.
    if (idx > 0u && utf16ToUtf8.Data()[idx] == utf16ToUtf8.Data()[idx - 1u]) {
        outClamped = true;
        return snapTrailingOnMidSurrogate ? utf16ToUtf8.Data()[idx + 1u] : utf16ToUtf8.Data()[idx];
    }
    return utf16ToUtf8.Data()[idx];
}

// Clamps a requested UTF-8 byte offset to [0, utf8.Size()] and snaps mid-scalar continuation bytes
// back to the lead byte boundary so carets never split a UTF-8 sequence.
[[nodiscard]] inline uint32_t ClampCoreTextCaretUtf8Index(StringView utf8, uint32_t requestedByteOffset,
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

// Converts a UTF-8 byte offset to a CoreText UTF-16 code unit index, clamping out-of-range
// or mid-scalar offsets to the nearest valid scalar start. Returns false only on invalid UTF-8.
[[nodiscard]] inline bool Utf8ByteToUtf16Index(StringView utf8, uint32_t requestedByteOffset,
                                               uint32_t& outUtf16Index, bool& outClamped) noexcept {
    outUtf16Index = 0u;
    outClamped = false;
    if (utf8.Size() > kCoreTextMaxRunUtf8Bytes || (utf8.Size() > 0u && utf8.Data() == nullptr)) {
        return false;
    }
    const uint32_t clampedByte = ClampCoreTextCaretUtf8Index(utf8, requestedByteOffset, outClamped);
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
[[nodiscard]] inline float ClampCoreTextCaretX(float rawX, float lineOriginX, float lineWidth,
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

// Converts CoreText bottom-up Quartz line origin Y (from CTFrameGetLineOrigins) to top-down UI Y coordinates.
inline void ConvertCoreTextLineOriginToTopDown(float frameHeight, float ctOriginY, float ascent, float descent,
                                               float leading, float& outTop, float& outBaselineY,
                                               float& outLineHeight) noexcept {
    const float safeHeight = (isfinite(frameHeight) && frameHeight > 0.0f) ? frameHeight : 0.0f;
    const float safeOriginY = isfinite(ctOriginY) ? ctOriginY : 0.0f;
    const float safeAscent = (isfinite(ascent) && ascent > 0.0f) ? ascent : 0.0f;
    const float safeDescent = (isfinite(descent) && descent > 0.0f) ? descent : 0.0f;
    const float safeLeading = (isfinite(leading) && leading > 0.0f) ? leading : 0.0f;
    outBaselineY = safeHeight - safeOriginY;
    outTop = outBaselineY - safeAscent;
    outLineHeight = safeAscent + safeDescent + safeLeading;
}

// Stable in-place visual sort for BiDi runs on a line (left-to-right by originX).
// Breaks exact originX ties deterministically by base writing direction.
inline void SortCoreTextRunsVisual(Span<CoreTextRunInfo> runs, bool baseRtl) noexcept {
    if (runs.Data() == nullptr || runs.Size() == 0u) {
        return;
    }
    const size_t n = runs.Size();
    for (size_t i = 1u; i < n; ++i) {
        const CoreTextRunInfo key = runs.Data()[i];
        size_t j = i;
        while (j > 0u) {
            const CoreTextRunInfo& prev = runs.Data()[j - 1u];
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
inline void SortCoreTextRunsLogical(Span<CoreTextRunInfo> runs) noexcept {
    if (runs.Data() == nullptr || runs.Size() == 0u) {
        return;
    }
    const size_t n = runs.Size();
    for (size_t i = 1u; i < n; ++i) {
        const CoreTextRunInfo key = runs.Data()[i];
        size_t j = i;
        while (j > 0u) {
            const CoreTextRunInfo& prev = runs.Data()[j - 1u];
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

// Extracts deterministic logical UTF-16 & UTF-8 clusters from raw CTRunGetStringIndices output.
// Handles LTR runs, RTL runs (decreasing glyph string indices), non-monotonic runs (reordered
// Indic/ligature glyphs), combining marks, and astral surrogate pairs without heap allocations.
[[nodiscard]] inline bool ExtractClustersFromRunIndices(
    Span<const int64_t> glyphStringIndices, uint32_t lineIndex, uint32_t runIndex, uint32_t runUtf16Start,
    uint32_t runUtf16End, bool isRtl, bool isColorEmoji, Span<const uint32_t> utf16ToUtf8, uint32_t totalUtf16Length,
    Span<CoreTextClusterInfo> outClusters, uint32_t& outClusterCount, uint32_t& outRequiredClusters) noexcept {
    outClusterCount = 0u;
    outRequiredClusters = 0u;
    if (runUtf16End < runUtf16Start || runUtf16End > totalUtf16Length ||
        utf16ToUtf8.Data() == nullptr || static_cast<size_t>(totalUtf16Length) >= utf16ToUtf8.Size()) {
        return false;
    }
    if (glyphStringIndices.IsEmpty()) {
        return runUtf16Start == runUtf16End;
    }
    if (glyphStringIndices.Data() == nullptr) {
        return false;
    }

    // Gather unique sorted UTF-16 cluster starts present in this run (fixed stack buffer, zero STL).
    uint32_t starts[kCoreTextMaxClusters]{};
    uint32_t uniqueCount = 0u;
    for (size_t g = 0u; g < glyphStringIndices.Size(); ++g) {
        const int64_t raw = glyphStringIndices.Data()[g];
        if (raw < static_cast<int64_t>(runUtf16Start) || raw >= static_cast<int64_t>(runUtf16End)) {
            return false;
        }
        uint32_t s = static_cast<uint32_t>(raw);
        // Snap a mid-surrogate index back to its high surrogate so a cluster never splits a scalar.
        if (s > runUtf16Start && utf16ToUtf8.Data()[s] == utf16ToUtf8.Data()[s - 1u]) {
            --s;
        }
        bool exists = false;
        for (uint32_t k = 0u; k < uniqueCount; ++k) {
            if (starts[k] == s) {
                exists = true;
                break;
            }
        }
        if (!exists) {
            if (uniqueCount >= kCoreTextMaxClusters) {
                return false;
            }
            // Insert sorted ascending.
            uint32_t pos = uniqueCount;
            while (pos > 0u && starts[pos - 1u] > s) {
                starts[pos] = starts[pos - 1u];
                --pos;
            }
            starts[pos] = s;
            ++uniqueCount;
        }
    }

    // Ensure the first cluster covers from runUtf16Start (handles leading dropped/ignorable code units).
    if (uniqueCount > 0u && starts[0] > runUtf16Start) {
        starts[0] = runUtf16Start;
    }

    outRequiredClusters = uniqueCount;
    if (outClusters.Size() < uniqueCount || (uniqueCount > 0u && outClusters.Data() == nullptr)) {
        return false;
    }

    for (uint32_t i = 0u; i < uniqueCount; ++i) {
        const uint32_t cStart = starts[i];
        const uint32_t cEnd = (i + 1u < uniqueCount) ? starts[i + 1u] : runUtf16End;
        uint32_t firstGlyph = UINT32_MAX;
        uint32_t glyphCount = 0u;
        for (size_t g = 0u; g < glyphStringIndices.Size(); ++g) {
            uint32_t s = static_cast<uint32_t>(glyphStringIndices.Data()[g]);
            if (s > runUtf16Start && utf16ToUtf8.Data()[s] == utf16ToUtf8.Data()[s - 1u]) {
                --s;
            }
            if (s >= cStart && s < cEnd) {
                if (firstGlyph == UINT32_MAX) {
                    firstGlyph = static_cast<uint32_t>(g);
                }
                ++glyphCount;
            }
        }
        bool dummyClamped = false;
        const uint32_t u8Start = Utf16IndexToUtf8Byte(utf16ToUtf8, totalUtf16Length, cStart, false, dummyClamped);
        const uint32_t u8End = Utf16IndexToUtf8Byte(utf16ToUtf8, totalUtf16Length, cEnd, true, dummyClamped);
        CoreTextClusterInfo info{};
        info.lineIndex = lineIndex;
        info.runIndex = runIndex;
        info.utf16Start = cStart;
        info.utf16Length = cEnd - cStart;
        info.utf8Start = u8Start;
        info.utf8Length = u8End >= u8Start ? (u8End - u8Start) : 0u;
        info.glyphStart = (firstGlyph == UINT32_MAX) ? 0u : firstGlyph;
        info.glyphCount = glyphCount;
        info.isRtl = isRtl;
        info.isColorEmoji = isColorEmoji;
        outClusters.Data()[i] = info;
    }
    outClusterCount = uniqueCount;
    return true;
}

// Portable BiDi-aware cluster hit-testing at horizontal coordinate queryX on a single line.
// Resolves leading vs trailing half per cluster direction (LTR vs RTL) and clamps out-of-bounds hits.
inline void HitTestClustersAtX(Span<const CoreTextClusterInfo> clusters, float queryX, uint32_t lineIndex,
                               float lineOriginX, float lineTop, float lineHeight, uint32_t lineUtf8Start,
                               uint32_t lineUtf16Start, bool baseRtl, CoreTextCaretResult& outCaret) noexcept {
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

    // Find visual leftmost, rightmost, and best matching cluster.
    size_t leftmostIdx = 0u;
    size_t rightmostIdx = 0u;
    float minLineX = fminf(clusters.Data()[0].leadingX, clusters.Data()[0].trailingX);
    float maxLineX = fmaxf(clusters.Data()[0].leadingX, clusters.Data()[0].trailingX);

    for (size_t i = 1u; i < clusters.Size(); ++i) {
        const CoreTextClusterInfo& c = clusters.Data()[i];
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

    auto setFromClusterEdge = [&](const CoreTextClusterInfo& c, bool trailing, bool clamped) noexcept {
        outCaret.isRtl = c.isRtl;
        outCaret.isTrailing = trailing;
        outCaret.clamped = clamped;
        outCaret.utf16Index = trailing ? (c.utf16Start + c.utf16Length) : c.utf16Start;
        outCaret.utf8ByteOffset = trailing ? (c.utf8Start + c.utf8Length) : c.utf8Start;
        outCaret.x = trailing ? c.trailingX : c.leadingX;
        outCaret.secondaryX = outCaret.x;
    };

    if (!isfinite(queryX) || queryX <= minLineX) {
        const CoreTextClusterInfo& leftC = clusters.Data()[leftmostIdx];
        // For LTR cluster, left edge is leading; for RTL cluster, left edge is trailing.
        setFromClusterEdge(leftC, leftC.isRtl, !isfinite(queryX) || queryX < minLineX);
        return;
    }
    if (queryX >= maxLineX) {
        const CoreTextClusterInfo& rightC = clusters.Data()[rightmostIdx];
        // For LTR cluster, right edge is trailing; for RTL cluster, right edge is leading.
        setFromClusterEdge(rightC, !rightC.isRtl, queryX > maxLineX);
        return;
    }

    // Inside visual span: prefer cluster strictly enclosing queryX, else nearest cluster center.
    size_t bestIdx = 0u;
    float bestDist = 1e30f;
    for (size_t i = 0u; i < clusters.Size(); ++i) {
        const CoreTextClusterInfo& c = clusters.Data()[i];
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

    const CoreTextClusterInfo& hit = clusters.Data()[bestIdx];
    const float midX = 0.5f * (hit.leadingX + hit.trailingX);
    const bool trailing = hit.isRtl ? (queryX < midX) : (queryX >= midX);
    setFromClusterEdge(hit, trailing, false);
}

// Builds merged, disjoint visual selection rectangles for logical UTF-8 range [selUtf8Start, selUtf8End)
// across a single line's clusters (supporting split BiDi visual ranges).
[[nodiscard]] inline bool BuildSelectionRectsFromClusters(Span<const CoreTextClusterInfo> clusters, uint32_t lineIndex,
                                                          float lineTop, float lineHeight, uint32_t selUtf8Start,
                                                          uint32_t selUtf8End, Span<CoreTextSelectionRect> outRects,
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
    VisualSeg segs[kCoreTextMaxClusters]{};
    uint32_t segCount = 0u;

    for (size_t i = 0u; i < clusters.Size(); ++i) {
        const CoreTextClusterInfo& c = clusters.Data()[i];
        const uint32_t cEnd = c.utf8Start + c.utf8Length;
        if (cEnd <= selUtf8Start || c.utf8Start >= selUtf8End) {
            continue;
        }
        if (segCount >= kCoreTextMaxClusters) {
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

    // Sort visual segments ascending by x0.
    for (uint32_t i = 1u; i < segCount; ++i) {
        const VisualSeg key = segs[i];
        uint32_t j = i;
        while (j > 0u && segs[j - 1u].x0 > key.x0) {
            segs[j] = segs[j - 1u];
            --j;
        }
        segs[j] = key;
    }

    // Merge touching / overlapping visual segments into disjoint rects.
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

} // namespace nova::ios_host
