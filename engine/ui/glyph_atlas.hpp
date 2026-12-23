#pragma once

#include <stddef.h>
#include <stdint.h>

#include "device/device.hpp"
#include "device/handles.hpp"
#include "device/rhi_types.hpp"
#include "hash/flat_hash_map.hpp"
#include "hash/hash.hpp"
#include "memory/allocator.hpp"
#include "sequence/array.hpp"
#include "sequence/error.hpp"
#include "sequence/fixed_array.hpp"
#include "sequence/span.hpp"
#include "text/string_view.hpp"
#include "text/string.hpp"

namespace nova::ui {

namespace detail {
class NovaRmlFontEngine;
}

inline constexpr uint32_t kGlyphAtlasPaddingPx = 1u;
inline constexpr uint32_t kDefaultAtlasPageWidth = 1024u;
inline constexpr uint32_t kDefaultAtlasPageHeight = 1024u;
inline constexpr uint32_t kDefaultAtlasMaxPages = 2u;
inline constexpr uint32_t kMaxAtlasPagesHardLimit = 4u;
inline constexpr uint32_t kDefaultColorAtlasPageWidth = 512u;
inline constexpr uint32_t kDefaultColorAtlasPageHeight = 512u;
inline constexpr uint32_t kDefaultColorAtlasMaxPages = 2u;
inline constexpr uint32_t kMaxColorAtlasPagesHardLimit = 4u;
inline constexpr uint64_t kDefaultColorAtlasMemoryBudgetBytes = 8u * 1024u * 1024u;
inline constexpr uint16_t kMaxGlyphPixelSize = 256u;

enum class GlyphPixelFormat : uint8_t {
    R8Unorm = 0,
    RGBA8Unorm = 1,
};

// Guard synthetic DesktopGlyphRasterizer test fixture out of Shipping builds (RFC-0012 §5.1 #10).
#if !defined(NOVA_UI_ENABLE_DESKTOP_RASTERIZER)
#if defined(NOVA_SHIPPING) && (NOVA_SHIPPING != 0)
#define NOVA_UI_ENABLE_DESKTOP_RASTERIZER 0
#else
#define NOVA_UI_ENABLE_DESKTOP_RASTERIZER 1
#endif
#endif

enum class GlyphRasterizerBackend : uint8_t {
    DesktopDeterministic = 0,
    WebCanvasAdapter = 1,
    // Value 2 reserved (retired MiniGameCanvasAdapter under ADR-0020).
    // Value 3 reserved (retired under ADR-0021).
    WindowsDirectWrite = 4,
    IosCoreText = 5,
    AndroidNative = 6,
};

struct GlyphKey {
    uint32_t fontFamilyHash = 0;
    uint32_t codepoint = 0;
    uint16_t pixelSize = 20;
    uint16_t weight = 400;
    uint16_t scaleMilli = 1000;
    uint8_t style = 0;
    uint8_t fontVersion = 1;

    [[nodiscard]] constexpr bool operator==(const GlyphKey& other) const noexcept {
        return fontFamilyHash == other.fontFamilyHash && codepoint == other.codepoint &&
               pixelSize == other.pixelSize && weight == other.weight && scaleMilli == other.scaleMilli &&
               style == other.style && fontVersion == other.fontVersion;
    }
    [[nodiscard]] constexpr bool operator!=(const GlyphKey& other) const noexcept { return !(*this == other); }
};

[[nodiscard]] inline uint64_t HashKey(const GlyphKey& key) noexcept {
    const uint64_t words[2] = {
        (static_cast<uint64_t>(key.fontFamilyHash) << 32u) | static_cast<uint64_t>(key.codepoint),
        (static_cast<uint64_t>(key.pixelSize) << 48u) | (static_cast<uint64_t>(key.weight) << 32u) |
            (static_cast<uint64_t>(key.scaleMilli) << 16u) | (static_cast<uint64_t>(key.style) << 8u) |
            static_cast<uint64_t>(key.fontVersion),
    };
    return Hash64(words, sizeof(words), UINT64_C(0x474C5950));
}

struct FontFaceMetrics {
    int32_t pixelSize = 20;
    float scale = 1.0f;
    float ascent = 16.0f;
    float descent = 4.0f;
    float lineSpacing = 24.0f;
    float xHeight = 11.0f;
    float underlinePosition = 2.0f;
    float underlineThickness = 1.0f;
    uint32_t actualFontId = 1;
};

struct GlyphRasterizeRequest {
    StringView family{};
    uint32_t fontFamilyHash = 0;
    uint32_t codepoint = 0;
    uint16_t pixelSize = 20;
    uint16_t weight = 400;
    float scale = 1.0f;
    uint8_t style = 0;
    // Borrowed for this call only. When present the host must shape, reorder
    // and fall back using the complete UTF-8 run, never individual scalars.
    StringView runUtf8{};
    bool runRtl = false;
    // Signed backing pixels on a complete run. Zero preserves native defaults.
    int32_t letterSpacingPx = 0;
    [[nodiscard]] bool IsValidRunSpacing() const noexcept {
        // Reject values wider than the maximum atlas page before host conversion.
        return !letterSpacingPx || (!runUtf8.IsEmpty() && letterSpacingPx >= -4096 && letterSpacingPx <= 4096);
    }
};

struct RasterizedGlyphInfo {
    int32_t advancePx = 0;
    int32_t bitmapWidth = 0;
    int32_t bitmapHeight = 0;
    int32_t bearingX = 0;
    int32_t bearingY = 0;
    uint32_t actualFontId = 0;
    float actualScale = 1.0f;
    bool found = false;
    bool hostFailed = false;
    bool isWhitespace = false;
    // A non-zero request must be acknowledged after successful host layout.
    int32_t appliedLetterSpacingPx = 0;
    GlyphPixelFormat pixelFormat = GlyphPixelFormat::R8Unorm;
    bool isColorGlyph = false;
    bool colorFallbackUsed = false;
    uint32_t colorFormatsDetected = 0;
};

// Host-pluggable glyph rasterizer interface (FONT-02 / FONT-03).
class IGlyphRasterizer {
public:
    virtual ~IGlyphRasterizer() = default;
    [[nodiscard]] virtual bool SupportsTextRuns() const noexcept { return false; }
    [[nodiscard]] virtual bool SupportsColorGlyphs() const noexcept { return false; }

    [[nodiscard]] virtual GlyphRasterizerBackend BackendKind() const noexcept = 0;
    [[nodiscard]] virtual FontFaceMetrics QueryFaceMetrics(StringView family, uint16_t pixelSize, uint16_t weight,
                                                           float scale) const noexcept = 0;
    // Writes R8 coverage pixels row-major into outR8Pixels (width * height bytes).
    // Returns true if glyph metrics & bitmap were produced (even for whitespace where width==0);
    // returns false when missing (found=false) or host failed (hostFailed=true).
    [[nodiscard]] virtual bool RasterizeGlyph(const GlyphRasterizeRequest& request, Span<uint8_t> outR8Pixels,
                                              RasterizedGlyphInfo& outInfo) noexcept = 0;
    // Writes premultiplied RGBA8 pixels row-major into outRgba8Pixels (width * height * 4 bytes).
    // Returns true when a color glyph/run bitmap was produced (outInfo.pixelFormat == RGBA8Unorm).
    // Returns false with outInfo.hostFailed == false when the glyph is monochrome or absent.
    [[nodiscard]] virtual bool RasterizeColorGlyph(const GlyphRasterizeRequest& request, Span<uint8_t> outRgba8Pixels,
                                                   RasterizedGlyphInfo& outInfo) noexcept {
        (void)request;
        (void)outRgba8Pixels;
        outInfo = RasterizedGlyphInfo{};
        return false;
    }
};

[[nodiscard]] bool IsCjkCodepoint(uint32_t cp) noexcept;
[[nodiscard]] bool IsAsciiPrintable(uint32_t cp) noexcept;
[[nodiscard]] bool IsZeroWidthWhitespace(uint32_t cp) noexcept;
[[nodiscard]] bool IsLineBreakableAfter(uint32_t cp) noexcept;

#if NOVA_UI_ENABLE_DESKTOP_RASTERIZER
// Synthetic test fixture. The generated patterns have no relationship to real glyph outlines.
// Excluded from Shipping builds (zero symbols when NOVA_SHIPPING=1).
class DesktopGlyphRasterizer final : public IGlyphRasterizer {
public:
    static constexpr size_t kMaxBlockedCodepoints = 128;

    DesktopGlyphRasterizer() noexcept = default;
    ~DesktopGlyphRasterizer() override = default;

    [[nodiscard]] GlyphRasterizerBackend BackendKind() const noexcept override {
        return GlyphRasterizerBackend::DesktopDeterministic;
    }
    [[nodiscard]] FontFaceMetrics QueryFaceMetrics(StringView family, uint16_t pixelSize, uint16_t weight,
                                                   float scale) const noexcept override;
    [[nodiscard]] bool RasterizeGlyph(const GlyphRasterizeRequest& request, Span<uint8_t> outR8Pixels,
                                      RasterizedGlyphInfo& outInfo) noexcept override;

    void SetCodepointBlocked(uint32_t codepoint, bool blocked) noexcept;
    [[nodiscard]] bool IsCodepointBlocked(uint32_t codepoint) const noexcept;
    void ClearBlockedCodepoints() noexcept { m_blockedCount = 0; }
    void SetFontMissing(bool missing) noexcept { m_fontMissing = missing; }
    [[nodiscard]] bool IsFontMissing() const noexcept { return m_fontMissing; }

private:
    FixedArray<uint32_t, kMaxBlockedCodepoints> m_blocked{};
    size_t m_blockedCount = 0;
    bool m_fontMissing = false;
};
#endif // NOVA_UI_ENABLE_DESKTOP_RASTERIZER

using CanvasHostRasterizeFn = bool (*)(void* userData, const GlyphRasterizeRequest& request,
                                       Span<uint8_t> outR8Pixels, RasterizedGlyphInfo& outInfo) noexcept;

// Browser Canvas 2D scale-aware glyph rasterizer adapter (FONT-03).
class CanvasGlyphRasterizer final : public IGlyphRasterizer {
public:
    static constexpr size_t kMaxFailingCodepoints = 64;

    explicit CanvasGlyphRasterizer(GlyphRasterizerBackend kind = GlyphRasterizerBackend::WebCanvasAdapter,
                                   float canvasScale = 1.0f) noexcept
        : m_backendKind(kind), m_canvasScale(canvasScale > 0.25f ? canvasScale : 1.0f) {}
    ~CanvasGlyphRasterizer() override = default;

    [[nodiscard]] GlyphRasterizerBackend BackendKind() const noexcept override {
        return m_hostFn ? m_backendKind : GlyphRasterizerBackend::DesktopDeterministic;
    }
    [[nodiscard]] FontFaceMetrics QueryFaceMetrics(StringView family, uint16_t pixelSize, uint16_t weight,
                                                   float scale) const noexcept override;
    [[nodiscard]] bool RasterizeGlyph(const GlyphRasterizeRequest& request, Span<uint8_t> outR8Pixels,
                                      RasterizedGlyphInfo& outInfo) noexcept override;

    void SetCanvasScale(float scale) noexcept {
        m_canvasScale = (scale >= 0.25f && scale <= 4.0f) ? scale : 1.0f;
    }
    [[nodiscard]] float CanvasScale() const noexcept { return m_canvasScale; }
    void SetHostCallback(CanvasHostRasterizeFn fn, void* userData) noexcept {
        m_hostFn = fn;
        m_hostUserData = userData;
    }
    void SetCodepointHostFailure(uint32_t codepoint, bool fail) noexcept;
    void SetForceEmptyBitmap(bool empty) noexcept { m_forceEmptyBitmap = empty; }
    [[nodiscard]] uint64_t HostCallCount() const noexcept { return m_hostCallCount; }

private:
    GlyphRasterizerBackend m_backendKind = GlyphRasterizerBackend::WebCanvasAdapter;
    float m_canvasScale = 1.0f;
    CanvasHostRasterizeFn m_hostFn = nullptr;
    void* m_hostUserData = nullptr;
    FixedArray<uint32_t, kMaxFailingCodepoints> m_failingCodepoints{};
    size_t m_failingCount = 0;
    bool m_forceEmptyBitmap = false;
    uint64_t m_hostCallCount = 0;
};

// Browser Canvas 2D host callback & rasterizer adapter (FONT-03, Emscripten Web).
// Public header exposes zero Emscripten, RmlUi, or STL dependencies (ADR-0012).
// On non-Emscripten targets or JS runtimes without OffscreenCanvas/HTMLCanvasElement,
// IsWebCanvasGlyphAvailable() returns false and callbacks report hostFailed cleanly.
[[nodiscard]] bool IsWebCanvasGlyphAvailable() noexcept;

[[nodiscard]] bool WebCanvasHostRasterizeCallback(void* userData, const GlyphRasterizeRequest& request,
                                                  Span<uint8_t> outR8Pixels,
                                                  RasterizedGlyphInfo& outInfo) noexcept;

// Attaches WebCanvasHostRasterizeCallback to an existing CanvasGlyphRasterizer via SetHostCallback.
// Returns true when the browser Canvas 2D host is available and attached.
[[nodiscard]] bool AttachWebCanvasGlyphCallback(CanvasGlyphRasterizer& rasterizer) noexcept;

// Registers a font binary or URL via browser FontFace API on Emscripten Web.
// Returns false cleanly on non-Web or headless JS hosts without FontFace support.
[[nodiscard]] bool RegisterWebFontFace(StringView family, Span<const uint8_t> fontBytes, uint16_t weight = 400u,
                                       uint8_t style = 0u) noexcept;
[[nodiscard]] bool RegisterWebFontFaceFromUrl(StringView family, StringView url, uint16_t weight = 400u,
                                              uint8_t style = 0u) noexcept;
[[nodiscard]] uint32_t GetWebFontLoadGeneration() noexcept;

// Browser Canvas 2D glyph rasterizer (OffscreenCanvas / HTMLCanvasElement) backed by
// CanvasGlyphRasterizer + WebCanvasHostRasterizeCallback, with cached FaceMetrics.
// Supply via UiSystemConfig::rasterizer before initialization. The owner must outlive UiSystem.
class WebCanvasGlyphRasterizer final : public IGlyphRasterizer {
public:
    [[nodiscard]] bool SupportsTextRuns() const noexcept override { return IsHostAvailable(); }
    static constexpr size_t kFaceMetricsCacheCapacity = 32u;

    explicit WebCanvasGlyphRasterizer(float canvasScale = 1.0f) noexcept;
    ~WebCanvasGlyphRasterizer() override = default;
    WebCanvasGlyphRasterizer(const WebCanvasGlyphRasterizer&) = delete;
    WebCanvasGlyphRasterizer& operator=(const WebCanvasGlyphRasterizer&) = delete;

    [[nodiscard]] GlyphRasterizerBackend BackendKind() const noexcept override;
    [[nodiscard]] FontFaceMetrics QueryFaceMetrics(StringView family, uint16_t pixelSize, uint16_t weight,
                                                   float scale) const noexcept override;
    [[nodiscard]] bool RasterizeGlyph(const GlyphRasterizeRequest& request, Span<uint8_t> outR8Pixels,
                                      RasterizedGlyphInfo& outInfo) noexcept override;

    void SetCanvasScale(float scale) noexcept;
    [[nodiscard]] float CanvasScale() const noexcept;
    [[nodiscard]] bool IsHostAvailable() const noexcept;
    [[nodiscard]] uint64_t HostCallCount() const noexcept;
    void ClearMetricsCache() noexcept;
    void SyncAsyncWebFontGeneration() noexcept;
    [[nodiscard]] uint64_t MetricsJsCallCount() const noexcept;

private:
    struct CachedMetricsEntry {
        bool valid = false;
        uint32_t familyHash = 0u;
        uint16_t pixelSize = 0u;
        uint16_t weight = 0u;
        uint16_t scaleMilli = 0u;
        FontFaceMetrics metrics{};
    };

    CanvasGlyphRasterizer m_inner;
    bool m_hostAttached = false;
    mutable FixedArray<CachedMetricsEntry, kFaceMetricsCacheCapacity> m_metricsCache{};
    mutable uint32_t m_metricsCacheCursor = 0u;
    mutable uint32_t m_cachedFontGeneration = 0u;
    mutable uint64_t m_metricsJsCalls = 0u;
};

struct AtlasDirtyRect {
    uint32_t pageIndex = 0;
    uint32_t x = 0;
    uint32_t y = 0;
    uint32_t width = 0;
    uint32_t height = 0;
};

struct AtlasGlyphEntry {
    GlyphKey key{};
    uint32_t pageIndex = 0;
    uint32_t pageGeneration = 0;
    uint32_t atlasX = 0;
    uint32_t atlasY = 0;
    int32_t advancePx = 0;
    int32_t bitmapWidth = 0;
    int32_t bitmapHeight = 0;
    int32_t bearingX = 0;
    int32_t bearingY = 0;
    uint32_t actualFontId = 0;
    float actualScale = 1.0f;
    bool isPlaceholder = false;
    bool isWhitespace = false;
    bool uploadComplete = false;
    GlyphPixelFormat pixelFormat = GlyphPixelFormat::R8Unorm;
    bool isColorGlyph = false;
};

struct GlyphAtlasConfig {
    uint32_t pageWidth = kDefaultAtlasPageWidth;
    uint32_t pageHeight = kDefaultAtlasPageHeight;
    uint32_t maxPages = kDefaultAtlasMaxPages;
    uint32_t paddingPx = kGlyphAtlasPaddingPx;
    uint32_t colorPageWidth = kDefaultColorAtlasPageWidth;
    uint32_t colorPageHeight = kDefaultColorAtlasPageHeight;
    uint32_t colorMaxPages = kDefaultColorAtlasMaxPages;
    uint64_t colorMemoryBudgetBytes = kDefaultColorAtlasMemoryBudgetBytes;
};

struct GlyphAtlasStats {
    uint32_t pageWidth = 0;
    uint32_t pageHeight = 0;
    uint32_t maxPages = 0;
    uint32_t activePageCount = 0;
    uint32_t paddingPx = 0;
    uint32_t liveGlyphCount = 0;
    uint32_t peakGlyphCount = 0;
    uint64_t glyphsRasterized = 0;
    uint64_t missingCodepointCount = 0;
    uint64_t atlasFullCount = 0;
    uint64_t hostRasterizeFailureCount = 0;
    uint64_t uploadPendingCount = 0;
    uint64_t placeholderFallbackCount = 0;
    uint64_t pagesEvicted = 0;
    uint64_t pageGenerationBumps = 0;
    uint64_t inFlightEvictionBlockedCount = 0;
    uint64_t dirtyUploadCount = 0;
    uint64_t dirtyUploadBytes = 0;
    uint64_t lastDirtyUploadBytes = 0;
    uint64_t refilledGlyphCount = 0;
    uint64_t atlasVersion = 1;
    uint64_t pageSampleSubmissions = 0;
    uint64_t rejectedPageSubmissions = 0;
    uint64_t readerEvictionBlockedCount = 0;
    uint32_t colorPageWidth = 0;
    uint32_t colorPageHeight = 0;
    uint32_t colorMaxPages = 0;
    uint32_t activeColorPageCount = 0;
    uint32_t liveColorGlyphCount = 0;
    uint32_t peakColorGlyphCount = 0;
    uint64_t colorGlyphsRasterized = 0;
    uint64_t colorPagesEvicted = 0;
    uint64_t colorPageGenerationBumps = 0;
    uint64_t colorInFlightEvictionBlockedCount = 0;
    uint64_t colorReaderEvictionBlockedCount = 0;
    uint64_t colorAtlasFullCount = 0;
    uint64_t colorMemoryBytesAllocated = 0;
    uint64_t colorMemoryBudgetBytes = 0;
    uint64_t colorDirtyUploadCount = 0;
    uint64_t colorDirtyUploadBytes = 0;
};

struct AtlasPageInfo {
    uint32_t pageIndex = 0;
    uint32_t pageGeneration = 0;
    uint64_t lastUsedFrame = 0;
    rhi::TextureHandle rhiTexture{};
    rhi::SubmissionToken lastSubmittedToken{};
    bool active = false;
    bool pinnedInFrame = false;
    bool dirty = false;
    AtlasDirtyRect dirtyRect{};
    uint32_t glyphCount = 0;
    // lastSubmittedToken tracks sampling. Uploads have an independent fence.
    rhi::SubmissionToken lastUploadToken{};
    uint32_t pendingReaders = 0;
    GlyphPixelFormat pixelFormat = GlyphPixelFormat::R8Unorm;
};

// Multi-page R8Unorm Shelf-Skyline dynamic glyph atlas with 1px padding,
// dirty-rect partial upload tracking, and in-flight-safe LRU eviction (FONT-04, FONT-05).
class DynamicGlyphAtlas {
public:
    static constexpr size_t kMaxShelvesPerPage = 256;
    static constexpr size_t kMaxRgbaDirtyRectsPerPage = 64u;

    DynamicGlyphAtlas() noexcept = default;
    ~DynamicGlyphAtlas();
    DynamicGlyphAtlas(const DynamicGlyphAtlas&) = delete;
    DynamicGlyphAtlas& operator=(const DynamicGlyphAtlas&) = delete;

    [[nodiscard]] Result<void> Initialize(AllocatorContext allocator, const GlyphAtlasConfig& config,
                                          rhi::IDevice* device = nullptr) noexcept;
    void Shutdown() noexcept;

    // Rebinds RHI textures after device epoch change/rebuild (GEOM-03 / FONT-05).
    [[nodiscard]] Result<void> RebindDevice(rhi::IDevice* newDevice) noexcept;

    void BeginFrame(uint64_t frameIndex) noexcept;
    // UI owner thread. Retain a layout or recorded draw until it is discarded or
    // all of its successful submits have been reported. Pins survive BeginFrame.
    [[nodiscard]] bool PinPage(uint32_t pageIndex, uint32_t pageGeneration) noexcept;
    void UnpinPage(uint32_t pageIndex, uint32_t pageGeneration) noexcept;
    // A successful submit does not release a pin. Report every submitted chunk
    // even on partial failure. Out-of-order delivery cannot shorten the fence.
    [[nodiscard]] bool NotifyPageSubmitted(uint32_t pageIndex, uint32_t pageGeneration,
                                           rhi::SubmissionToken token) noexcept;
    // For synchronous callers that own the current generation only.
    void NotifyPageSubmitted(uint32_t pageIndex, rhi::SubmissionToken token) noexcept;

    // Color-glyph (RGBA8Unorm) page reader pins and GPU submission fences.
    [[nodiscard]] bool PinColorPage(uint32_t pageIndex, uint32_t pageGeneration) noexcept;
    void UnpinColorPage(uint32_t pageIndex, uint32_t pageGeneration) noexcept;
    [[nodiscard]] bool NotifyColorPageSubmitted(uint32_t pageIndex, uint32_t pageGeneration,
                                                rhi::SubmissionToken token) noexcept;
    void NotifyColorPageSubmitted(uint32_t pageIndex, rhi::SubmissionToken token) noexcept;

    // Resolves or rasterizes a glyph. Never evicts a page pinned in the current frame or in-flight on GPU.
    // Sets outPageEvicted = true when an idle LRU page was evicted and its pageGeneration incremented.
    [[nodiscard]] AtlasGlyphEntry ResolveGlyph(const GlyphKey& key, StringView family, IGlyphRasterizer& rasterizer,
                                               bool* outPageEvicted = nullptr) noexcept;

    // Cache and retire a shaped run using the same page fences as ordinary glyphs.
    [[nodiscard]] AtlasGlyphEntry ResolveRun(GlyphKey key, StringView family, IGlyphRasterizer& rasterizer,
                                            StringView text, bool rtl, bool* outPageEvicted = nullptr,
                                            int32_t letterSpacingPx = 0) noexcept;

    // Resolves an RGBA8 color glyph (e.g. color emoji) into the bounded color page pool.
    // Falls back to ResolveGlyph (R8Unorm) when the rasterizer reports a non-color glyph.
    [[nodiscard]] AtlasGlyphEntry ResolveColorGlyph(const GlyphKey& key, StringView family,
                                                    IGlyphRasterizer& rasterizer,
                                                    bool* outPageEvicted = nullptr) noexcept;

    // Resolves an RGBA8 color text run into the bounded color page pool.
    // Falls back to ResolveRun (R8Unorm) when the rasterizer reports a non-color run.
    [[nodiscard]] AtlasGlyphEntry ResolveColorRun(GlyphKey key, StringView family, IGlyphRasterizer& rasterizer,
                                                  StringView text, bool rtl, bool* outPageEvicted = nullptr,
                                                  int32_t letterSpacingPx = 0) noexcept;

    // Invalidates cached entries matching a codepoint (e.g., when recovering from missing/host failure).
    // Returns number of entries removed.
    [[nodiscard]] uint32_t InvalidateCodepoint(uint32_t codepoint) noexcept;

    // Uploads ONLY dirty sub-rectangles to RHI R8Unorm textures via staging buffer + CopyBufferToTexture.
    // Returns the number of dirty pages and a distinct upload token when submitted.
    [[nodiscard]] Result<uint32_t> FlushDirtyUploads(rhi::SubmissionToken* outToken = nullptr) noexcept;

    [[nodiscard]] bool IsInitialized() const noexcept { return m_initialized; }
    [[nodiscard]] const GlyphAtlasStats& Stats() const noexcept { return m_stats; }
    [[nodiscard]] AtlasPageInfo GetPageInfo(uint32_t pageIndex) const noexcept;
    [[nodiscard]] Span<const uint8_t> PagePixelsR8(uint32_t pageIndex) const noexcept;
    [[nodiscard]] Span<const AtlasDirtyRect> LastFlushedDirtyRects() const noexcept {
        return m_lastFlushedRects.AsSpan();
    }
    [[nodiscard]] AtlasPageInfo GetColorPageInfo(uint32_t pageIndex) const noexcept;
    [[nodiscard]] Span<const uint8_t> PagePixelsRgba8(uint32_t pageIndex) const noexcept;
    [[nodiscard]] Span<const AtlasDirtyRect> LastFlushedColorDirtyRects() const noexcept {
        return m_lastFlushedColorRects.AsSpan();
    }
    [[nodiscard]] uint32_t ColorPageGeneration(uint32_t pageIndex) const noexcept;
    [[nodiscard]] bool IsColorPageInFlight(uint32_t pageIndex) const noexcept;
    [[nodiscard]] uint32_t InFlightColorPageCount() const noexcept;
    // Independent dirty-rect tracking for premultiplied RGBA8 UI page consumers (G11 / WP-08).
    // Decoupled from R8 FlushDirtyUploads() so callers can flush in either order without losing dirty rects.
    [[nodiscard]] bool HasRgbaDirtyRects(uint32_t pageIndex) const noexcept;
    [[nodiscard]] bool IsRgbaFullPageDirty(uint32_t pageIndex) const noexcept;
    [[nodiscard]] Span<const AtlasDirtyRect> RgbaDirtyRects(uint32_t pageIndex) const noexcept;
    void ClearRgbaDirtyRects(uint32_t pageIndex) noexcept;
    void MarkRgbaFullPageDirty(uint32_t pageIndex) noexcept;
    [[nodiscard]] uint32_t PageGeneration(uint32_t pageIndex) const noexcept;
    [[nodiscard]] bool IsPageInFlight(uint32_t pageIndex) const noexcept;
    [[nodiscard]] uint32_t InFlightPageCount() const noexcept;
    [[nodiscard]] uint64_t AtlasVersion() const noexcept { return m_stats.atlasVersion; }
    [[nodiscard]] uint32_t PlaceholderPageIndex() const noexcept { return 0; }
    [[nodiscard]] AtlasGlyphEntry MakePlaceholderEntry(const GlyphKey& key, uint16_t pixelSize,
                                                       float scale) const noexcept;

private:
    friend class detail::NovaRmlFontEngine;
    void ForgetKeysOnFontVersionWrap() noexcept;

    // Only the font bridge can draw multiple adjacent quads for one run.
    // Public lookups always require a single contiguous bitmap.
    [[nodiscard]] AtlasGlyphEntry ResolveRunImpl(GlyphKey key, StringView family, IGlyphRasterizer& rasterizer,
                                                 StringView text, bool rtl, bool* outPageEvicted,
                                                 int32_t letterSpacingPx, bool allowStrips, bool pinForDraw = true) noexcept;
    [[nodiscard]] uint32_t RunStripWidth(uint32_t width) const noexcept;

    struct Shelf {
        uint32_t y = 0;
        uint32_t height = 0;
        uint32_t cursorX = 0;
    };

    struct Page {
        uint32_t pageIndex = 0;
        uint32_t pageGeneration = 0;
        uint64_t lastUsedFrame = 0;
        rhi::TextureHandle rhiTexture{};
        rhi::SubmissionToken lastSubmittedToken{};
        rhi::SubmissionToken lastUploadToken{};
        uint32_t pendingReaders = 0;
        bool active = false;
        bool pinnedInFrame = false;
        bool dirty = false;
        uint32_t dirtyMinX = 0;
        uint32_t dirtyMinY = 0;
        uint32_t dirtyMaxX = 0;
        uint32_t dirtyMaxY = 0;
        uint32_t nextShelfY = 0;
        uint32_t glyphCount = 0;
        bool rgbaFullPageDirty = false;
        Array<AtlasDirtyRect> rgbaDirtyRects;
        Array<Shelf> shelves;
        Array<uint8_t> pixelsR8;
    };

    struct ColorPage {
        uint32_t pageIndex = 0;
        uint32_t pageGeneration = 0;
        uint64_t lastUsedFrame = 0;
        rhi::TextureHandle rhiTexture{};
        rhi::SubmissionToken lastSubmittedToken{};
        rhi::SubmissionToken lastUploadToken{};
        uint32_t pendingReaders = 0;
        bool active = false;
        bool pinnedInFrame = false;
        bool dirty = false;
        uint32_t dirtyMinX = 0;
        uint32_t dirtyMinY = 0;
        uint32_t dirtyMaxX = 0;
        uint32_t dirtyMaxY = 0;
        uint32_t nextShelfY = 0;
        uint32_t glyphCount = 0;
        Array<Shelf> shelves;
        Array<uint8_t> pixelsRgba8;
    };

    struct RetiredStagingBuffer {
        rhi::BufferHandle buffer{};
        rhi::SubmissionToken retireAfter{};
    };

    void RecordRgbaDirtyRect(Page& page, uint32_t minX, uint32_t minY, uint32_t maxX, uint32_t maxY) noexcept;
    void ReclaimRetiredStagingBuffers() noexcept;

    [[nodiscard]] bool IsUploadComplete(const Page& page) const noexcept;
    [[nodiscard]] bool IsColorUploadComplete(const ColorPage& page) const noexcept;
    [[nodiscard]] Result<rhi::TextureHandle> AllocatePageTexture(rhi::IDevice& device) const noexcept;
    [[nodiscard]] Result<rhi::TextureHandle> AllocateColorPageTexture(rhi::IDevice& device) const noexcept;
    [[nodiscard]] Result<void> CreatePageTexture(Page& page) noexcept;
    [[nodiscard]] Result<void> CreateColorPageTexture(ColorPage& page) noexcept;
    void DestroyPageTexture(Page& page) noexcept;
    void DestroyColorPageTexture(ColorPage& page) noexcept;
    void ResetPageLayout(Page& page, bool reservePlaceholder) noexcept;
    void ResetColorPageLayout(ColorPage& page) noexcept;
    void WritePlaceholderIntoPage0() noexcept;
    [[nodiscard]] bool TryPackInPage(Page& page, uint32_t width, uint32_t height, uint32_t& outX,
                                     uint32_t& outY) noexcept;
    [[nodiscard]] bool TryPackInColorPage(ColorPage& page, uint32_t width, uint32_t height, uint32_t& outX,
                                          uint32_t& outY) noexcept;
    void BlitGlyphToPage(Page& page, uint32_t dstX, uint32_t dstY, uint32_t width, uint32_t height,
                         Span<const uint8_t> srcR8, uint32_t sourceWidth) noexcept;
    void BlitColorGlyphToPage(ColorPage& page, uint32_t dstX, uint32_t dstY, uint32_t width, uint32_t height,
                              Span<const uint8_t> srcRgba8) noexcept;
    [[nodiscard]] int32_t FindEvictablePage(uint32_t width, uint32_t height, bool& inFlight) const noexcept;
    [[nodiscard]] int32_t FindEvictableColorPage(bool& inFlight) const noexcept;
    void EvictPage(uint32_t pageIndex) noexcept;
    void EvictColorPage(uint32_t pageIndex) noexcept;
    [[nodiscard]] AtlasGlyphEntry ResolveColorImpl(const GlyphKey& key, StringView family, IGlyphRasterizer& rasterizer,
                                                   bool* outPageEvicted, StringView run, bool rtl,
                                                   int32_t letterSpacingPx, bool& outFellBackToMonochrome) noexcept;

    AllocatorContext m_allocator{};
    GlyphAtlasConfig m_config{};
    rhi::IDevice* m_device = nullptr;
    uint32_t m_deviceEpoch = 0;
    bool m_initialized = false;
    bool m_polledForEviction = false;
    uint64_t m_currentFrame = 1;

    FixedArray<Page, kMaxAtlasPagesHardLimit> m_pages{};
    FixedArray<ColorPage, kMaxColorAtlasPagesHardLimit> m_colorPages{};
    struct RunIdentity {
        explicit RunIdentity(AllocatorContext context) noexcept : text(context) {}
        String text;
        int32_t letterSpacingPx = 0;
        uint16_t id = 0;
        bool rtl = false;
    };
    static constexpr uint16_t kMaxRunIdentities = 128;
    Array<RunIdentity> m_runs;
    uint16_t m_runCursor = 0;
    uint16_t m_spareRun = kMaxRunIdentities;
    Array<RunIdentity> m_colorRuns;
    uint16_t m_colorRunCursor = 0;
    uint16_t m_colorSpareRun = kMaxRunIdentities;
    [[nodiscard]] AtlasGlyphEntry ResolveImpl(const GlyphKey& key, StringView family, IGlyphRasterizer& rasterizer,
                                             bool* outPageEvicted, StringView run, bool rtl,
                                             int32_t letterSpacingPx = 0, bool allowStrips = false, bool pinForDraw = true) noexcept;
    FlatHashMap<GlyphKey, AtlasGlyphEntry> m_glyphMap;
    Array<GlyphKey> m_liveKeys;
    Array<uint8_t> m_scratchPixels;
    Array<AtlasDirtyRect> m_lastFlushedRects;
    FlatHashMap<GlyphKey, AtlasGlyphEntry> m_colorGlyphMap;
    Array<GlyphKey> m_liveColorKeys;
    Array<uint8_t> m_colorScratchPixels;
    Array<AtlasDirtyRect> m_lastFlushedColorRects;
    rhi::BufferHandle m_stagingBuffer{};
    uint64_t m_stagingCapacity = 0;
    rhi::SubmissionToken m_stagingLastUploadToken{};
    Array<RetiredStagingBuffer> m_retiredStaging;

    // Reserved placeholder slot in page 0 (never overwritten by shelf packing).
    uint32_t m_placeholderX = 1;
    uint32_t m_placeholderY = 1;
    uint32_t m_placeholderW = 14;
    uint32_t m_placeholderH = 14;

    GlyphAtlasStats m_stats{};
};

} // namespace nova::ui
