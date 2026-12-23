#pragma once

// C13 complex-text layout contract & zero-STL Unicode helpers.
// Shared canonical layout, cluster mapping, BiDi run ordering, line breaking,
// caret navigation, and selection geometry contract for host bridges
// (DirectWrite / CoreText / StaticLayout / Web) and UI text editors.
//
// Zero-STL; includes only <foundation.hpp> and links only nova_foundation.
// NOTE: Pure Unicode segmentation and BiDi level helpers do NOT certify
// platform font shaping or glyph rendering; ComplexTextCapabilities::certified
// and ParagraphLayoutResult::certified remain honestly false until verified on
// target renderers.

#include <foundation.hpp>

namespace nova::i18n {

enum class TextDirection : uint8_t {
    Auto = 0,
    Ltr = 1,
    Rtl = 2,
};

enum class ScriptRunKind : uint8_t {
    Common = 0,
    Latin,
    Cjk,
    Arabic,
    Hebrew,
    Devanagari,
    Thai,
    Emoji,
    BidiControl,
    Other,
};

enum class ClusterFlags : uint16_t {
    None = 0,
    HasCombiningMarks = 1u << 0,
    HasZwj = 1u << 1,
    HasVariationSelector = 1u << 2,
    ColorEmoji = 1u << 3,
    RegionalIndicator = 1u << 4,
    SurrogatePair = 1u << 5,
    LineBreak = 1u << 6,
    Whitespace = 1u << 7,
    BidiControl = 1u << 8,
    IsRtl = 1u << 9,
};

[[nodiscard]] constexpr uint16_t ClusterFlagBits(ClusterFlags flag) noexcept {
    return static_cast<uint16_t>(flag);
}

[[nodiscard]] constexpr bool HasClusterFlag(uint16_t flags, ClusterFlags flag) noexcept {
    return (flags & static_cast<uint16_t>(flag)) != 0;
}

enum class LineBreakKind : uint8_t {
    None = 0,
    Mandatory,
    WordSpace,
    CjkOpportunity,
    Hyphen,
};

enum class CaretAffinity : uint8_t {
    Leading = 0,
    Trailing = 1,
};

struct GraphemeClusterSpan {
    uint32_t clusterIndex = 0;
    uint32_t byteOffset = 0;
    uint32_t byteLength = 0;
    uint32_t utf16Offset = 0;
    uint32_t utf16Length = 0;
    uint32_t baseCodePoint = 0;
    uint16_t codePointCount = 0;
    uint16_t combiningMarkCount = 0;
    uint32_t visualOrderIndex = 0;
    uint32_t lineIndex = 0;
    uint32_t runIndex = 0;
    float advance = 0.0f;
    float leadingX = 0.0f;
    float trailingX = 0.0f;
    uint16_t flags = 0;
    uint8_t bidiLevel = 0;
    ScriptRunKind script = ScriptRunKind::Common;

    [[nodiscard]] constexpr uint32_t ByteEnd() const noexcept { return byteOffset + byteLength; }
    [[nodiscard]] constexpr uint32_t Utf16End() const noexcept { return utf16Offset + utf16Length; }
    [[nodiscard]] constexpr bool IsRtl() const noexcept { return (bidiLevel & 1u) != 0; }
    [[nodiscard]] constexpr bool IsColorEmoji() const noexcept {
        return HasClusterFlag(flags, ClusterFlags::ColorEmoji);
    }
    [[nodiscard]] constexpr bool IsLineBreak() const noexcept {
        return HasClusterFlag(flags, ClusterFlags::LineBreak);
    }
    [[nodiscard]] constexpr bool IsWhitespace() const noexcept {
        return HasClusterFlag(flags, ClusterFlags::Whitespace);
    }
    [[nodiscard]] constexpr bool HasFlag(ClusterFlags flag) const noexcept { return HasClusterFlag(flags, flag); }
    [[nodiscard]] constexpr float VisualMinX() const noexcept { return leadingX < trailingX ? leadingX : trailingX; }
    [[nodiscard]] constexpr float VisualMaxX() const noexcept { return leadingX > trailingX ? leadingX : trailingX; }
};

struct VisualRun {
    uint32_t lineIndex = 0;
    uint32_t runIndexInLine = 0;
    uint32_t logicalClusterStart = 0;
    uint32_t logicalClusterCount = 0;
    uint32_t byteOffset = 0;
    uint32_t byteLength = 0;
    uint32_t utf16Offset = 0;
    uint32_t utf16Length = 0;
    float x = 0.0f;
    float width = 0.0f;
    uint8_t bidiLevel = 0;
    TextDirection direction = TextDirection::Ltr;
    ScriptRunKind script = ScriptRunKind::Common;
    bool hasColorEmoji = false;

    [[nodiscard]] constexpr bool IsRtl() const noexcept { return direction == TextDirection::Rtl; }
};

struct ParagraphLine {
    uint32_t lineIndex = 0;
    uint32_t logicalClusterStart = 0;
    uint32_t logicalClusterCount = 0;
    uint32_t visualClusterStart = 0;
    uint32_t visualClusterCount = 0;
    uint32_t visualRunStart = 0;
    uint32_t visualRunCount = 0;
    uint32_t byteOffset = 0;
    uint32_t byteLength = 0;
    uint32_t utf16Offset = 0;
    uint32_t utf16Length = 0;
    float y = 0.0f;
    float width = 0.0f;
    float height = 0.0f;
    float baseline = 0.0f;
    bool endedByHardBreak = false;
};

struct CaretPosition {
    uint32_t byteOffset = 0;
    uint32_t utf16Offset = 0;
    uint32_t clusterIndex = 0;
    uint32_t lineIndex = 0;
    float x = 0.0f;
    float y = 0.0f;
    float height = 0.0f;
    uint8_t bidiLevel = 0;
    CaretAffinity affinity = CaretAffinity::Leading;
    bool isRtl = false;
};

struct SelectionRange {
    uint32_t anchorByteOffset = 0;
    uint32_t focusByteOffset = 0;

    [[nodiscard]] constexpr uint32_t StartByteOffset() const noexcept {
        return anchorByteOffset < focusByteOffset ? anchorByteOffset : focusByteOffset;
    }
    [[nodiscard]] constexpr uint32_t EndByteOffset() const noexcept {
        return anchorByteOffset > focusByteOffset ? anchorByteOffset : focusByteOffset;
    }
    [[nodiscard]] constexpr bool IsEmpty() const noexcept { return anchorByteOffset == focusByteOffset; }
};

struct SelectionRect {
    uint32_t lineIndex = 0;
    float x = 0.0f;
    float y = 0.0f;
    float width = 0.0f;
    float height = 0.0f;
    uint8_t bidiLevel = 0;
    bool isRtl = false;
};

struct LineBreakOpportunity {
    uint32_t byteOffset = 0;
    uint32_t clusterIndex = 0;
    LineBreakKind kind = LineBreakKind::None;
};

struct ParagraphLayoutOptions {
    TextDirection baseDirection = TextDirection::Auto;
    float maxWidth = 0.0f; // <= 0 disables soft line wrapping
    float lineHeight = 20.0f;
    float baselineOffset = 16.0f;
    float defaultClusterAdvance = 10.0f;
    float wideClusterAdvance = 16.0f;
    float spaceAdvance = 6.0f;
};

// Zero-allocation streaming extended grapheme cluster boundary iterator (UAX #29 subset).
// Handles combining marks, variation selectors (VS1..VS16, IVS), ZWJ emoji sequences,
// skin-tone modifiers, regional indicator flag pairs, Hangul Jamo, and CRLF.
class GraphemeClusterIterator {
public:
    explicit GraphemeClusterIterator(StringView utf8) noexcept;

    [[nodiscard]] bool Next(GraphemeClusterSpan& outCluster) noexcept;
    [[nodiscard]] bool AtEnd() const noexcept { return m_byteOffset >= m_utf8.Size() || m_hasError; }
    [[nodiscard]] bool HasError() const noexcept { return m_hasError; }
    [[nodiscard]] Error LastError() const noexcept { return m_error; }
    [[nodiscard]] uint32_t CurrentByteOffset() const noexcept { return m_byteOffset; }
    [[nodiscard]] uint32_t CurrentUtf16Offset() const noexcept { return m_utf16Offset; }

private:
    StringView m_utf8;
    uint32_t m_byteOffset = 0;
    uint32_t m_utf16Offset = 0;
    uint32_t m_clusterIndex = 0;
    bool m_hasError = false;
    Error m_error{};
};

// Reusable paragraph layout result mapping UTF-8 logical byte offsets <-> UTF-16 code units
// <-> grapheme clusters <-> BiDi visual order <-> caret & selection geometry.
struct ParagraphLayoutResult {
    static constexpr uint32_t kInvalidIndex = UINT32_MAX;

    uint32_t textByteLength = 0;
    uint32_t textUtf16Length = 0;
    TextDirection resolvedDirection = TextDirection::Ltr;
    float totalWidth = 0.0f;
    float totalHeight = 0.0f;
    float lineHeight = 20.0f;
    // Always false for uncertified pure Unicode layout; never spoof renderer certification.
    bool certified = false;

    Array<GraphemeClusterSpan> clusters;
    Array<uint32_t> visualToLogicalClusters;
    Array<uint32_t> logicalToVisualClusters;
    Array<VisualRun> visualRuns;
    Array<ParagraphLine> lines;

    ParagraphLayoutResult() noexcept = default;
    explicit ParagraphLayoutResult(AllocatorContext allocator) noexcept
        : clusters(allocator),
          visualToLogicalClusters(allocator),
          logicalToVisualClusters(allocator),
          visualRuns(allocator),
          lines(allocator) {}

    ParagraphLayoutResult(ParagraphLayoutResult&&) noexcept = default;
    ParagraphLayoutResult& operator=(ParagraphLayoutResult&&) noexcept = default;
    ParagraphLayoutResult(const ParagraphLayoutResult&) = delete;
    ParagraphLayoutResult& operator=(const ParagraphLayoutResult&) = delete;

    [[nodiscard]] bool IsEmpty() const noexcept { return clusters.IsEmpty(); }
    [[nodiscard]] uint32_t ClusterCount() const noexcept { return static_cast<uint32_t>(clusters.Size()); }
    [[nodiscard]] uint32_t LineCount() const noexcept { return static_cast<uint32_t>(lines.Size()); }
    [[nodiscard]] uint32_t VisualRunCount() const noexcept { return static_cast<uint32_t>(visualRuns.Size()); }

    // Clamps any byte offset (including mid-UTF-8 or mid-cluster or out-of-range)
    // onto a valid grapheme cluster boundary within [0..textByteLength].
    [[nodiscard]] uint32_t ClampToClusterBoundary(size_t byteOffset, bool roundUp = false) const noexcept;

    // Maps a UTF-8 byte offset to its containing logical cluster index,
    // or ClusterCount() when byteOffset >= textByteLength.
    [[nodiscard]] uint32_t LogicalClusterFromByteOffset(size_t byteOffset) const noexcept;

    // Lossless logical <-> visual cluster index mapping (returns kInvalidIndex if out of range).
    [[nodiscard]] uint32_t LogicalToVisualCluster(uint32_t logicalClusterIndex) const noexcept;
    [[nodiscard]] uint32_t VisualToLogicalCluster(uint32_t visualSlotIndex) const noexcept;

    // Resolves caret geometry for a logical UTF-8 byte offset (clamped to a cluster boundary).
    [[nodiscard]] CaretPosition ResolveCaret(size_t byteOffset,
                                             CaretAffinity affinity = CaretAffinity::Leading) const noexcept;

    // Navigates caret in logical grapheme cluster order.
    [[nodiscard]] CaretPosition MoveCaretLogical(const CaretPosition& current,
                                                 int32_t clusterDelta) const noexcept;

    // Navigates caret in visual left-to-right order across mixed BiDi runs and lines.
    [[nodiscard]] CaretPosition MoveCaretVisual(const CaretPosition& current,
                                                int32_t visualDelta) const noexcept;

    // Maps a paragraph-local (x, y) point to the nearest caret position (RTL-aware).
    [[nodiscard]] CaretPosition HitTestPoint(float x, float y) const noexcept;

    // Clamps selection anchor & focus onto valid grapheme cluster boundaries.
    [[nodiscard]] SelectionRange ClampSelection(SelectionRange range) const noexcept;

    // Computes visual selection rectangles for the clamped selection range.
    // Fails with ErrorCode::OutOfMemory if outRects cannot reserve required storage.
    [[nodiscard]] Result<void> ComputeSelectionRects(SelectionRange range,
                                                     Array<SelectionRect>& outRects) const noexcept;
};

// ---- Pure zero-STL UTF-8 <-> UTF-16 offset conversion helpers ----
[[nodiscard]] Result<uint32_t> MeasureUtf16Length(StringView utf8) noexcept;
[[nodiscard]] Result<uint32_t> Utf8ByteOffsetToUtf16Offset(StringView utf8, size_t utf8ByteOffset) noexcept;
[[nodiscard]] Result<uint32_t> Utf16OffsetToUtf8ByteOffset(StringView utf8, size_t utf16UnitOffset) noexcept;
[[nodiscard]] Result<void> BuildUtf8ToUtf16Map(StringView utf8, Array<uint32_t>& outUtf8ToUtf16) noexcept;

// ---- Extended grapheme cluster segmentation ----
[[nodiscard]] Result<void> SegmentGraphemeClusters(StringView utf8,
                                                   Array<GraphemeClusterSpan>& outClusters) noexcept;

// ---- Line-break opportunity scanner ----
[[nodiscard]] Result<void> ScanLineBreakOpportunities(StringView utf8,
                                                      Array<LineBreakOpportunity>& outOpportunities) noexcept;

// ---- BiDi direction, embedding levels & visual-run ordering helpers ----
[[nodiscard]] TextDirection ResolveParagraphDirection(StringView utf8,
                                                      TextDirection requested = TextDirection::Auto) noexcept;
[[nodiscard]] Result<void> ResolveBidiLevels(Span<const GraphemeClusterSpan> clusters, TextDirection baseDirection,
                                             Array<uint8_t>& outLevels) noexcept;
[[nodiscard]] Result<void> OrderVisualClusters(Span<const uint8_t> levels, Span<const GraphemeClusterSpan> clusters,
                                               uint32_t startCluster, uint32_t clusterCount,
                                               TextDirection baseDirection,
                                               Array<uint32_t>& outVisualToLogical) noexcept;

// ---- Canonical paragraph layout builder ----
// Optional clusterAdvances supplies caller-measured horizontal advances per logical
// grapheme cluster (must be either empty or match the segmented cluster count).
[[nodiscard]] Result<ParagraphLayoutResult> LayoutParagraph(AllocatorContext allocator, StringView utf8,
                                                            const ParagraphLayoutOptions& options = {},
                                                            Span<const float> clusterAdvances = {}) noexcept;

} // namespace nova::i18n
