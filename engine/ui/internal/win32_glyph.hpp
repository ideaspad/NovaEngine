#pragma once

#include "glyph_atlas.hpp"

namespace nova::ui {

enum class TextReadingDirection : uint8_t {
    LeftToRight = 0,
    RightToLeft = 1,
    Auto = 2,
};

[[nodiscard]] TextReadingDirection ResolveWin32ParagraphDirection(
    StringView utf8, TextReadingDirection requested = TextReadingDirection::Auto) noexcept;

enum class TextLayoutStatus : uint8_t {
    Ok = 0,
    NotInitialized,
    InvalidArgument,
    InsufficientBuffer,
    MissingGlyph,
    HostFailed,
};

enum class ColorGlyphFormat : uint32_t {
    None = 0u,
    TrueType = 1u << 0,
    Cff = 1u << 1,
    Colr = 1u << 2,
    Svg = 1u << 3,
    Png = 1u << 4,
    Jpeg = 1u << 5,
    Tiff = 1u << 6,
    PremultipliedB8G8R8A8 = 1u << 7,
    ColrPaintTree = 1u << 8,
};

[[nodiscard]] constexpr ColorGlyphFormat operator|(ColorGlyphFormat a, ColorGlyphFormat b) noexcept {
    return static_cast<ColorGlyphFormat>(static_cast<uint32_t>(a) | static_cast<uint32_t>(b));
}

[[nodiscard]] constexpr ColorGlyphFormat operator&(ColorGlyphFormat a, ColorGlyphFormat b) noexcept {
    return static_cast<ColorGlyphFormat>(static_cast<uint32_t>(a) & static_cast<uint32_t>(b));
}

[[nodiscard]] constexpr bool HasColorGlyphFormat(uint32_t mask, ColorGlyphFormat bit) noexcept {
    return (mask & static_cast<uint32_t>(bit)) != 0u;
}

struct ColorGlyphReport {
    bool hasColorGlyphs = false;
    bool usedColrFallback = false;
    uint32_t colorRunCount = 0;
    uint32_t colorLayerCount = 0;
    uint32_t detectedFormats = 0; // Bitmask of ColorGlyphFormat
};

struct TextLayoutRequest {
    StringView family{};
    StringView textUtf8{};
    uint16_t pixelSize = 20;
    uint16_t weight = 400;
    float scale = 1.0f;
    uint8_t style = 0;
    TextReadingDirection readingDirection = TextReadingDirection::LeftToRight;
    float maxWidth = 8192.0f;
    float maxHeight = 4096.0f;
    bool wordWrap = false;
    int32_t letterSpacingPx = 0;
    bool allowMissingGlyphs = false;
};

struct TextLineMetrics {
    uint32_t utf16Start = 0;
    uint32_t utf16Length = 0;
    uint32_t trailingWhitespaceLength = 0;
    uint32_t newlineLength = 0;
    uint32_t utf8ByteStart = 0;
    uint32_t utf8ByteLength = 0;
    float top = 0.0f;
    float height = 0.0f;
    float baseline = 0.0f;
    bool isTrimmed = false;
};

struct TextGlyphRunInfo {
    uint32_t runIndex = 0; // 0-based visual emission order from DirectWrite
    uint32_t utf16Start = 0;
    uint32_t utf16Length = 0;
    uint32_t utf8ByteStart = 0;
    uint32_t utf8ByteLength = 0;
    uint32_t glyphCount = 0;
    uint32_t lineIndex = 0;
    uint8_t bidiLevel = 0;
    bool isSideways = false;
    bool isColorRun = false;
    uint32_t colorFormats = 0; // Bitmask of ColorGlyphFormat
    uint32_t colorLayerCount = 0;
    float originX = 0.0f;
    float originY = 0.0f;
};

struct TextClusterInfo {
    uint32_t logicalIndex = 0;
    uint32_t visualIndex = 0; // Line-major, left-to-right visual order
    uint32_t lineIndex = 0;
    uint32_t runIndex = 0;   // 1-based visual run index; 0 for non-drawn newline/control
    uint32_t glyphStart = 0; // Start glyph index within run (clusterMap)
    uint32_t utf16Start = 0;
    uint32_t utf16Length = 0;
    uint32_t utf8ByteStart = 0;
    uint32_t utf8ByteLength = 0;
    uint8_t bidiLevel = 0;
    bool isRightToLeft = false;
    bool canWrapLineAfter = false;
    bool isWhitespace = false;
    bool isNewline = false;
    bool isSoftHyphen = false;
    bool hasMissingGlyph = false;
    float width = 0.0f;
    float leadingX = 0.0f;
    float trailingX = 0.0f;
    float top = 0.0f;
    float height = 0.0f;
};

struct TextUnitMapping {
    uint32_t utf16Index = 0;
    uint32_t utf8ByteStart = 0;
    uint32_t utf8ByteLength = 0;
    uint32_t clusterIndex = 0;
    uint32_t runIndex = 0;   // 1-based visual run index; 0 for non-drawn newline/control
    uint32_t glyphStart = 0; // DWRITE_GLYPH_RUN_DESCRIPTION::clusterMap entry
    uint8_t bidiLevel = 0;
};

struct TextHitTestResult {
    uint32_t utf16Position = 0;
    uint32_t utf16Length = 0;
    uint32_t utf8ByteStart = 0;
    uint32_t utf8ByteLength = 0;
    uint32_t clusterIndex = 0;
    float left = 0.0f;
    float top = 0.0f;
    float width = 0.0f;
    float height = 0.0f;
    uint8_t bidiLevel = 0;
    bool isTrailingHit = false;
    bool isInside = false;
    bool isText = false;
    bool isTrimmed = false;
};

struct TextCaretResult {
    float x = 0.0f;
    float y = 0.0f;
    TextHitTestResult metrics{};
};

struct TextSelectionRect {
    uint32_t utf16Start = 0;
    uint32_t utf16Length = 0;
    uint32_t utf8ByteStart = 0;
    uint32_t utf8ByteLength = 0;
    float left = 0.0f;
    float top = 0.0f;
    float width = 0.0f;
    float height = 0.0f;
    uint8_t bidiLevel = 0;
    bool isText = false;
    bool isTrimmed = false;
};

struct TextLayoutMetrics {
    float left = 0.0f;
    float top = 0.0f;
    float width = 0.0f;
    float widthIncludingTrailingWhitespace = 0.0f;
    float height = 0.0f;
    float layoutWidth = 0.0f;
    float layoutHeight = 0.0f;
    uint32_t maxBidiReorderingDepth = 0;
    uint32_t lineCount = 0;
    uint32_t utf16Length = 0;
    uint32_t utf8Length = 0;
    uint32_t clusterCount = 0;
    uint32_t runCount = 0;
    uint32_t glyphCount = 0;
    TextReadingDirection readingDirection = TextReadingDirection::LeftToRight;
    ColorGlyphReport colorReport{};
    bool certifiedShaping = false;
};

class Win32GlyphRasterizer;

// UI-thread RAII wrapper over a live IDWriteTextLayout with zero-STL engine data.
// Failed layout updates leave any previously published Win32TextLayout untouched.
class Win32TextLayout {
public:
    Win32TextLayout() noexcept = default;
    Win32TextLayout(const Win32TextLayout&) = delete;
    Win32TextLayout& operator=(const Win32TextLayout&) = delete;
    Win32TextLayout(Win32TextLayout&& other) noexcept;
    Win32TextLayout& operator=(Win32TextLayout&& other) noexcept;
    ~Win32TextLayout();

    void Reset() noexcept;
    [[nodiscard]] bool IsValid() const noexcept { return m_layout != nullptr; }
    [[nodiscard]] const TextLayoutMetrics& Metrics() const noexcept { return m_metrics; }
    [[nodiscard]] Span<const TextLineMetrics> Lines() const noexcept { return m_lines.AsSpan(); }
    [[nodiscard]] Span<const TextGlyphRunInfo> Runs() const noexcept { return m_runs.AsSpan(); }
    [[nodiscard]] Span<const TextClusterInfo> Clusters() const noexcept { return m_clusters.AsSpan(); }
    [[nodiscard]] Span<const TextUnitMapping> Units() const noexcept { return m_units.AsSpan(); }
    [[nodiscard]] Span<const uint32_t> VisualToLogicalClusters() const noexcept {
        return m_visualToLogical.AsSpan();
    }

    [[nodiscard]] bool LogicalToVisualCluster(uint32_t logicalClusterIndex,
                                              uint32_t& outVisualIndex) const noexcept;
    [[nodiscard]] bool VisualToLogicalCluster(uint32_t visualClusterIndex,
                                              uint32_t& outLogicalIndex) const noexcept;
    [[nodiscard]] uint32_t ClampUtf8ToClusterBoundary(uint32_t byteOffset, bool roundUp = false) const noexcept;

    // Buffer-retry queries: return InsufficientBuffer and set outCount = required without writing partial data.
    [[nodiscard]] TextLayoutStatus CopyClusters(Span<TextClusterInfo> outClusters,
                                                uint32_t& outCount) const noexcept;
    [[nodiscard]] TextLayoutStatus CopyLineMetrics(Span<TextLineMetrics> outLines,
                                                   uint32_t& outCount) const noexcept;

    [[nodiscard]] TextLayoutStatus HitTestPoint(float x, float y, TextHitTestResult& outResult) const noexcept;
    [[nodiscard]] TextLayoutStatus HitTestTextPosition(uint32_t utf16Position, bool isTrailingHit,
                                                       TextCaretResult& outResult) const noexcept;
    // Wraps IDWriteTextLayout::HitTestTextRange directly. On InsufficientBuffer, outCount holds the exact
    // rectangle count required and outRects is not modified.
    [[nodiscard]] TextLayoutStatus HitTestTextRange(uint32_t utf16Start, uint32_t utf16Length, float originX,
                                                    float originY, Span<TextSelectionRect> outRects,
                                                    uint32_t& outCount) const noexcept;

private:
    friend class Win32GlyphRasterizer;
    void MapUtf16SpanToUtf8(uint32_t utf16Start, uint32_t utf16Length, uint32_t& outUtf8Start,
                            uint32_t& outUtf8Length) const noexcept;

    AllocatorContext m_allocator{};
    void* m_layout = nullptr;
    TextLayoutMetrics m_metrics{};
    Array<TextLineMetrics> m_lines;
    Array<TextGlyphRunInfo> m_runs;
    Array<TextClusterInfo> m_clusters;
    Array<TextUnitMapping> m_units;
    Array<uint32_t> m_visualToLogical;
};

// Owned by the UI thread. All platform COM types stay in the implementation.
class Win32GlyphRasterizer final : public IGlyphRasterizer {
public:
    Win32GlyphRasterizer() noexcept = default;
    Win32GlyphRasterizer(const Win32GlyphRasterizer&) = delete;
    Win32GlyphRasterizer& operator=(const Win32GlyphRasterizer&) = delete;
    ~Win32GlyphRasterizer() override;

    [[nodiscard]] bool SupportsTextRuns() const noexcept override { return true; }
    [[nodiscard]] bool SupportsColorGlyphs() const noexcept override { return true; }
    [[nodiscard]] bool Open() noexcept;
    [[nodiscard]] GlyphRasterizerBackend BackendKind() const noexcept override {
        return GlyphRasterizerBackend::WindowsDirectWrite;
    }
    [[nodiscard]] FontFaceMetrics QueryFaceMetrics(StringView family, uint16_t pixelSize, uint16_t weight,
                                                   float scale) const noexcept override;
    [[nodiscard]] bool RasterizeGlyph(const GlyphRasterizeRequest& request, Span<uint8_t> pixels,
                                      RasterizedGlyphInfo& info) noexcept override;
    [[nodiscard]] bool RasterizeColorGlyph(const GlyphRasterizeRequest& request, Span<uint8_t> outRgba8Pixels,
                                           RasterizedGlyphInfo& outInfo) noexcept override;
    [[nodiscard]] bool RasterizeColorGlyph(const GlyphRasterizeRequest& request, Span<uint8_t> outRgba8Pixels,
                                           RasterizedGlyphInfo& outInfo, ColorGlyphReport* outReport) noexcept;
    [[nodiscard]] bool InspectColorGlyphs(const GlyphRasterizeRequest& request,
                                          ColorGlyphReport& outReport) const noexcept;

    // Builds a formal multi-line DirectWrite layout with clusterMap, BiDi levels, hit-testing,
    // selection rects, and color-glyph inspection. Optional maxClusters/maxLines caps (0 = auto-retry)
    // trigger genuine DirectWrite ERROR_INSUFFICIENT_BUFFER handling while preserving outLayout on failure.
    [[nodiscard]] TextLayoutStatus CreateTextLayout(AllocatorContext allocator, const TextLayoutRequest& request,
                                                    Win32TextLayout& outLayout, uint32_t maxClusters = 0,
                                                    uint32_t maxLines = 0) const noexcept;

private:
    struct Face {
        void* object = nullptr;
        uint32_t identity = 0;
    };
    [[nodiscard]] const Face* Resolve(StringView family, uint16_t weight, uint8_t style, uint32_t cp,
                                      uint16_t& glyph, bool& failed) const noexcept;
    void* m_factory = nullptr;
    void* m_collection = nullptr;
    mutable Face m_faces[8]{};
    mutable uint32_t m_cursor = 0;
};

} // namespace nova::ui
