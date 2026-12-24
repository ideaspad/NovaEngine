#include "glyph_atlas.hpp"

#include <cmath>
#include <string.h>

#include "commands/command_encoder.hpp"

namespace nova::ui {

namespace {

// Whitespace owns no pixels, so page eviction cannot bound its metadata.
// Use at most the initially reserved number of reverse keys for those metrics.
constexpr size_t kInitialGlyphKeys = 256u;

#if defined(__GNUC__) || defined(__clang__)
#define NOVA_ATLAS_NOINLINE __attribute__((noinline))
#elif defined(_MSC_VER)
#define NOVA_ATLAS_NOINLINE __declspec(noinline)
#else
#define NOVA_ATLAS_NOINLINE
#endif

#if defined(NOVA_SHIPPING) && NOVA_SHIPPING
#define NOVA_ATLAS_LABEL(lit) StringView{}
[[nodiscard]] NOVA_ATLAS_NOINLINE Error MakeAtlasErrorCode(ErrorCode code, uint32_t position = 0u) noexcept {
    return Error{code, StringView{}, StringView{}, position};
}
[[nodiscard]] inline Error MakeAtlasError(ErrorCode code, const char*, uint32_t position = 0u) noexcept {
    return MakeAtlasErrorCode(code, position);
}
#else
#define NOVA_ATLAS_LABEL(lit) StringView(lit)
[[nodiscard]] NOVA_ATLAS_NOINLINE Error MakeAtlasError(ErrorCode code, const char* message,
                                                       uint32_t position = 0u) noexcept {
    return Error{code, StringView("UI.GlyphAtlas"), StringView(message), position};
}
#endif

[[nodiscard]] uint16_t ClampPixelSize(uint16_t sizePx) noexcept {
    if (sizePx < 8u) {
        return 8u;
    }
    if (sizePx > kMaxGlyphPixelSize) {
        return kMaxGlyphPixelSize;
    }
    return sizePx;
}

[[nodiscard]] float ClampScale(float scale) noexcept {
    if (!std::isfinite(scale) || !(scale >= 0.25f)) {
        return 1.0f;
    }
    if (scale > 4.0f) {
        return 4.0f;
    }
    return scale;
}

[[nodiscard]] int32_t RoundToInt32(float v) noexcept {
    if (!std::isfinite(v)) {
        return 0;
    }
    if (v >= 2147483520.0f) {
        return 2147483520;
    }
    if (v <= -2147483520.0f) {
        return -2147483520;
    }
    return static_cast<int32_t>(floorf(v + 0.5f));
}

#if NOVA_UI_ENABLE_DESKTOP_RASTERIZER
[[nodiscard]] bool IsUpperAscii(uint32_t cp) noexcept { return cp >= 'A' && cp <= 'Z'; }

[[nodiscard]] bool IsDigitAscii(uint32_t cp) noexcept { return cp >= '0' && cp <= '9'; }

[[nodiscard]] bool IsDescenderAscii(uint32_t cp) noexcept {
    return cp == 'g' || cp == 'j' || cp == 'p' || cp == 'q' || cp == 'y';
}

[[nodiscard]] bool IsPunctuationAscii(uint32_t cp) noexcept {
    return (cp >= 0x21u && cp <= 0x2Fu) || (cp >= 0x3Au && cp <= 0x40u) || (cp >= 0x5Bu && cp <= 0x60u) ||
           (cp >= 0x7Bu && cp <= 0x7Eu);
}
#endif

void FillDeterministicGlyphR8(uint32_t codepoint, int32_t width, int32_t height, bool isFallback,
                              Span<uint8_t> outPixels) noexcept {
    if (width <= 0 || height <= 0) {
        return;
    }
    const size_t total = static_cast<size_t>(width) * static_cast<size_t>(height);
    if (outPixels.Size() < total) {
        return;
    }
    for (int32_t py = 0; py < height; ++py) {
        for (int32_t px = 0; px < width; ++px) {
            uint8_t coverage = 0u;
            if (isFallback) {
                const bool border = (px == 0 || py == 0 || px == width - 1 || py == height - 1);
                const bool diag = (px == py || px == (width - 1 - py));
                coverage = (border || diag) ? 255u : 0u;
            } else {
                const bool border = (px == 0 || py == 0 || px == width - 1 || py == height - 1);
                const uint32_t hash =
                    (codepoint * 2654435761u) ^ static_cast<uint32_t>(px * 31 + py * 17 + width * 7);
                if (border) {
                    coverage = 255u;
                } else if ((hash & 3u) != 0u) {
                    coverage = static_cast<uint8_t>(160u + ((hash >> 2u) & 0x5Fu));
                }
            }
            outPixels[static_cast<size_t>(py) * static_cast<size_t>(width) + static_cast<size_t>(px)] = coverage;
        }
    }
}

[[nodiscard]] uint64_t AlignUpU64(uint64_t value, uint64_t alignment) noexcept {
    if (alignment <= 1u) {
        return value;
    }
    const uint64_t mask = alignment - 1u;
    if (value > UINT64_MAX - mask) {
        return UINT64_MAX & ~mask;
    }
    return (value + mask) & ~mask;
}

[[nodiscard]] bool ResizeBytes(Array<uint8_t>& arr, size_t count) noexcept {
    if (!arr.Reserve(count)) {
        return false;
    }
    while (arr.Size() > count) {
        arr.PopBack();
    }
    while (arr.Size() < count) {
        if (!arr.TryPushBack(0u)) {
            return false;
        }
    }
    return true;
}

} // namespace

bool IsCjkCodepoint(uint32_t cp) noexcept {
    return (cp >= 0x4E00u && cp <= 0x9FFFu) || (cp >= 0x3400u && cp <= 0x4DBFu) ||
           (cp >= 0x3000u && cp <= 0x303Fu) || (cp >= 0xFF00u && cp <= 0xFFEFu);
}

bool IsAsciiPrintable(uint32_t cp) noexcept { return cp >= 0x20u && cp <= 0x7Eu; }

bool IsZeroWidthWhitespace(uint32_t cp) noexcept {
    return cp == '\n' || cp == '\r' || cp == 0x200Bu || cp == 0x200Cu || cp == 0x200Du || cp == 0xFEFFu;
}

bool IsLineBreakableAfter(uint32_t cp) noexcept {
    return IsCjkCodepoint(cp) || cp == ' ' || cp == '\t' || cp == '\n' || cp == 0x200Bu || cp == '-' || cp == '/' ||
           cp == ',' || cp == '.' || cp == 0x3001u || cp == 0x3002u || cp == 0xFF0Cu;
}

#if NOVA_UI_ENABLE_DESKTOP_RASTERIZER
FontFaceMetrics DesktopGlyphRasterizer::QueryFaceMetrics(StringView family, uint16_t pixelSize, uint16_t /*weight*/,
                                                         float scale) const noexcept {
    const int32_t clamped = static_cast<int32_t>(ClampPixelSize(pixelSize));
    const float effectiveScale = ClampScale(scale);
    const int32_t scaledSize = RoundToInt32(static_cast<float>(clamped) * effectiveScale);
    const int32_t ascent = (scaledSize * 4) / 5;
    const int32_t descent = scaledSize - ascent;
    const int32_t lineSpacing = scaledSize + RoundToInt32(4.0f * effectiveScale);

    FontFaceMetrics metrics;
    metrics.pixelSize = clamped;
    metrics.scale = effectiveScale;
    metrics.ascent = static_cast<float>(ascent);
    metrics.descent = static_cast<float>(descent);
    metrics.lineSpacing = static_cast<float>(lineSpacing);
    metrics.xHeight = static_cast<float>((scaledSize * 11) / 20);
    metrics.underlinePosition = 2.0f * effectiveScale;
    metrics.underlineThickness = 1.0f * effectiveScale;
    const uint32_t familyHash = family.IsEmpty() ? 1u : static_cast<uint32_t>(Hash64(family.Data(), family.Size(), 0x11u));
    metrics.actualFontId = m_fontMissing ? 0xFFFF0001u : (familyHash == 0u ? 1u : familyHash);
    return metrics;
}

bool DesktopGlyphRasterizer::RasterizeGlyph(const GlyphRasterizeRequest& request, Span<uint8_t> outR8Pixels,
                                            RasterizedGlyphInfo& outInfo) noexcept {
    outInfo = RasterizedGlyphInfo{};
    const FontFaceMetrics fm = QueryFaceMetrics(request.family, request.pixelSize, request.weight, request.scale);
    const int32_t scaledSize = RoundToInt32(static_cast<float>(fm.pixelSize) * fm.scale);
    const int32_t ascent = static_cast<int32_t>(fm.ascent);
    const int32_t descent = static_cast<int32_t>(fm.descent);
    const uint32_t cp = request.codepoint;

    outInfo.actualFontId = fm.actualFontId;
    outInfo.actualScale = fm.scale;

    if (m_fontMissing || IsCodepointBlocked(cp) || cp == 0xFFFDu) {
        outInfo.found = false;
        outInfo.hostFailed = false;
        return false;
    }

    if (IsZeroWidthWhitespace(cp)) {
        outInfo.found = true;
        outInfo.hostFailed = false;
        outInfo.isWhitespace = true;
        outInfo.advancePx = 0;
        outInfo.bitmapWidth = 0;
        outInfo.bitmapHeight = 0;
        outInfo.bearingX = 0;
        outInfo.bearingY = 0;
        return true;
    }

    if (cp == '\t') {
        outInfo.found = true;
        outInfo.hostFailed = false;
        outInfo.isWhitespace = true;
        outInfo.advancePx = scaledSize * 2;
        outInfo.bitmapWidth = 0;
        outInfo.bitmapHeight = 0;
        outInfo.bearingX = 0;
        outInfo.bearingY = 0;
        return true;
    }

    if (!IsCjkCodepoint(cp) && !IsAsciiPrintable(cp)) {
        outInfo.found = false;
        outInfo.hostFailed = false;
        return false;
    }

    outInfo.found = true;
    outInfo.hostFailed = false;

    if (cp == ' ') {
        outInfo.isWhitespace = true;
        outInfo.advancePx = scaledSize / 2;
        outInfo.bitmapWidth = 0;
        outInfo.bitmapHeight = 0;
        outInfo.bearingX = 0;
        outInfo.bearingY = 0;
        return true;
    }

    if (IsCjkCodepoint(cp)) {
        outInfo.advancePx = scaledSize;
        outInfo.bitmapWidth = scaledSize > 4 ? (scaledSize - 2) : scaledSize;
        outInfo.bitmapHeight = scaledSize > 4 ? (scaledSize - 2) : scaledSize;
        outInfo.bearingX = 1;
        // Baseline aligns consistently: top = baselineY - bearingY, bottom = baselineY + (descent - 1).
        outInfo.bearingY = ascent - 1;
    } else if (IsUpperAscii(cp) || IsDigitAscii(cp)) {
        const int32_t adv = (scaledSize * 3) / 5;
        outInfo.advancePx = adv > 0 ? adv : 1;
        outInfo.bitmapWidth = adv > 3 ? (adv - 2) : adv;
        outInfo.bitmapHeight = ascent > 3 ? (ascent - 2) : ascent;
        outInfo.bearingX = 1;
        // Sits on baseline: bearingY == bitmapHeight -> bottom == baselineY.
        outInfo.bearingY = outInfo.bitmapHeight;
    } else if (IsPunctuationAscii(cp)) {
        const int32_t adv = (scaledSize * 2) / 5;
        outInfo.advancePx = adv > 2 ? adv : 3;
        outInfo.bitmapWidth = outInfo.advancePx > 2 ? (outInfo.advancePx - 2) : 1;
        outInfo.bitmapHeight = (ascent / 2) > 2 ? (ascent / 2) : 2;
        outInfo.bearingX = 1;
        outInfo.bearingY = outInfo.bitmapHeight;
    } else if (IsDescenderAscii(cp)) {
        const int32_t adv = scaledSize / 2;
        outInfo.advancePx = adv > 0 ? adv : 1;
        outInfo.bitmapWidth = adv > 3 ? (adv - 2) : adv;
        const int32_t xH = (ascent * 3) / 4;
        const int32_t descPart = descent > 1 ? (descent - 1) : 1;
        outInfo.bitmapHeight = xH + descPart;
        outInfo.bearingX = 1;
        // x-height above baseline, descPart below baseline.
        outInfo.bearingY = xH;
    } else {
        const int32_t adv = scaledSize / 2;
        outInfo.advancePx = adv > 0 ? adv : 1;
        outInfo.bitmapWidth = adv > 3 ? (adv - 2) : adv;
        outInfo.bitmapHeight = (ascent * 3) / 4;
        if (outInfo.bitmapHeight < 2) {
            outInfo.bitmapHeight = 2;
        }
        outInfo.bearingX = 1;
        // Lowercase non-descender sits cleanly on baseline.
        outInfo.bearingY = outInfo.bitmapHeight;
    }

    const size_t needed = static_cast<size_t>(outInfo.bitmapWidth) * static_cast<size_t>(outInfo.bitmapHeight);
    if (outR8Pixels.Size() < needed) {
        outInfo.found = false;
        outInfo.hostFailed = true;
        return false;
    }
    FillDeterministicGlyphR8(cp, outInfo.bitmapWidth, outInfo.bitmapHeight, false, outR8Pixels);
    return true;
}

void DesktopGlyphRasterizer::SetCodepointBlocked(uint32_t codepoint, bool blocked) noexcept {
    if (blocked) {
        if (!IsCodepointBlocked(codepoint) && m_blockedCount < kMaxBlockedCodepoints) {
            m_blocked[m_blockedCount++] = codepoint;
        }
        return;
    }
    for (size_t i = 0; i < m_blockedCount; ++i) {
        if (m_blocked[i] == codepoint) {
            m_blocked[i] = m_blocked[m_blockedCount - 1u];
            --m_blockedCount;
            return;
        }
    }
}

bool DesktopGlyphRasterizer::IsCodepointBlocked(uint32_t codepoint) const noexcept {
    for (size_t i = 0; i < m_blockedCount; ++i) {
        if (m_blocked[i] == codepoint) {
            return true;
        }
    }
    return false;
}
#endif // NOVA_UI_ENABLE_DESKTOP_RASTERIZER

FontFaceMetrics CanvasGlyphRasterizer::QueryFaceMetrics(StringView family, uint16_t pixelSize, uint16_t /*weight*/,
                                                        float scale) const noexcept {
    const int32_t clamped = static_cast<int32_t>(ClampPixelSize(pixelSize));
    const float effectiveScale = ClampScale(scale > 0.0f ? (scale * m_canvasScale) : m_canvasScale);
    const int32_t scaledSize = RoundToInt32(static_cast<float>(clamped) * effectiveScale);
    const int32_t ascent = (scaledSize * 4) / 5;
    const int32_t descent = scaledSize - ascent;
    const int32_t lineSpacing = scaledSize + RoundToInt32(4.0f * effectiveScale);

    FontFaceMetrics metrics;
    metrics.pixelSize = clamped;
    metrics.scale = effectiveScale;
    metrics.ascent = static_cast<float>(ascent);
    metrics.descent = static_cast<float>(descent);
    metrics.lineSpacing = static_cast<float>(lineSpacing);
    metrics.xHeight = static_cast<float>((scaledSize * 11) / 20);
    metrics.underlinePosition = 2.0f * effectiveScale;
    metrics.underlineThickness = 1.0f * effectiveScale;
    const uint32_t familyHash = family.IsEmpty() ? 2u : static_cast<uint32_t>(Hash64(family.Data(), family.Size(), 0x22u));
    metrics.actualFontId = familyHash == 0u ? 2u : familyHash;
    return metrics;
}

bool CanvasGlyphRasterizer::RasterizeGlyph(const GlyphRasterizeRequest& request, Span<uint8_t> outR8Pixels,
                                           RasterizedGlyphInfo& outInfo) noexcept {
    ++m_hostCallCount;
    outInfo = RasterizedGlyphInfo{};
    const float effectiveScale = ClampScale(request.scale > 0.0f ? request.scale : m_canvasScale);
    outInfo.actualScale = effectiveScale;

    if (!request.IsValidRunSpacing() || m_forceEmptyBitmap) {
        outInfo.found = false;
        outInfo.hostFailed = true;
        return false;
    }
    for (size_t i = 0; i < m_failingCount; ++i) {
        if (m_failingCodepoints[i] == request.codepoint) {
            outInfo.found = false;
            outInfo.hostFailed = true;
            return false;
        }
    }

    if (request.runUtf8.IsEmpty() && IsZeroWidthWhitespace(request.codepoint)) {
        outInfo.found = true;
        outInfo.hostFailed = false;
        outInfo.isWhitespace = true;
        outInfo.advancePx = 0;
        outInfo.bitmapWidth = 0;
        outInfo.bitmapHeight = 0;
        outInfo.bearingX = 0;
        outInfo.bearingY = 0;
        outInfo.actualFontId = QueryFaceMetrics(request.family, request.pixelSize, request.weight, request.scale).actualFontId;
        return true;
    }

    if (m_hostFn != nullptr) {
        GlyphRasterizeRequest scaledReq = request;
        scaledReq.scale = effectiveScale;
        const bool ok = m_hostFn(m_hostUserData, scaledReq, outR8Pixels, outInfo);
        if (!ok) {
            // The host distinguishes absence of ink from an unavailable Canvas.
            outInfo.found = false;
            return false;
        }
        if (outInfo.appliedLetterSpacingPx != request.letterSpacingPx ||
            (!outInfo.isWhitespace && (outInfo.bitmapWidth <= 0 || outInfo.bitmapHeight <= 0 ||
                                       (request.letterSpacingPx && outInfo.advancePx <= 0)))) {
            outInfo.found = false;
            outInfo.hostFailed = true;
            return false;
        }
        outInfo.actualScale = effectiveScale;
        return true;
    }

#if NOVA_UI_ENABLE_DESKTOP_RASTERIZER
    // Default deterministic Canvas 2D simulation sharing exact effectiveScale for pixels and metrics.
    DesktopGlyphRasterizer fallback;
    GlyphRasterizeRequest scaledReq = request;
    scaledReq.scale = effectiveScale;
    const bool ok = fallback.RasterizeGlyph(scaledReq, outR8Pixels, outInfo);
    if (!ok) {
        return false;
    }
    outInfo.actualScale = effectiveScale;
    const FontFaceMetrics fm = QueryFaceMetrics(request.family, request.pixelSize, request.weight, request.scale);
    outInfo.actualFontId = fm.actualFontId;
    return true;
#else
    (void)outR8Pixels;
    outInfo.found = false;
    outInfo.hostFailed = true;
    return false;
#endif
}

void CanvasGlyphRasterizer::SetCodepointHostFailure(uint32_t codepoint, bool fail) noexcept {
    if (fail) {
        for (size_t i = 0; i < m_failingCount; ++i) {
            if (m_failingCodepoints[i] == codepoint) {
                return;
            }
        }
        if (m_failingCount < kMaxFailingCodepoints) {
            m_failingCodepoints[m_failingCount++] = codepoint;
        }
        return;
    }
    for (size_t i = 0; i < m_failingCount; ++i) {
        if (m_failingCodepoints[i] == codepoint) {
            m_failingCodepoints[i] = m_failingCodepoints[m_failingCount - 1u];
            --m_failingCount;
            return;
        }
    }
}

DynamicGlyphAtlas::~DynamicGlyphAtlas() { Shutdown(); }

Result<void> DynamicGlyphAtlas::Initialize(AllocatorContext allocator, const GlyphAtlasConfig& config,
                                           rhi::IDevice* device) noexcept {
    Shutdown();
    if (!allocator.IsValid()) {
        return Result<void>::Failure(MakeAtlasError(ErrorCode::InvalidArgument, "invalid allocator for glyph atlas", 1));
    }
    if (config.pageWidth < 64u || config.pageHeight < 64u || config.pageWidth > 4096u || config.pageHeight > 4096u ||
        config.maxPages == 0u || config.maxPages > kMaxAtlasPagesHardLimit ||
        config.pageWidth > SIZE_MAX / config.pageHeight || config.paddingPx > 16u ||
        config.paddingPx > (config.pageWidth - 14u) / 2u || config.paddingPx > (config.pageHeight - 14u) / 2u) {
        return Result<void>::Failure(
            MakeAtlasError(ErrorCode::InvalidArgument, "atlas page dimensions or page count out of range", 2));
    }
    const uint32_t effectivePadding = config.paddingPx == 0u ? kGlyphAtlasPaddingPx : config.paddingPx;
    if (config.colorMaxPages > kMaxColorAtlasPagesHardLimit) {
        return Result<void>::Failure(
            MakeAtlasError(ErrorCode::InvalidArgument, "color atlas page count out of range", 5));
    }
    if (config.colorMaxPages > 0u) {
        if (config.colorPageWidth < 64u || config.colorPageHeight < 64u || config.colorPageWidth > 4096u ||
            config.colorPageHeight > 4096u || config.colorPageWidth > (SIZE_MAX / 4u) / config.colorPageHeight ||
            effectivePadding > (config.colorPageWidth - 14u) / 2u ||
            effectivePadding > (config.colorPageHeight - 14u) / 2u) {
            return Result<void>::Failure(
                MakeAtlasError(ErrorCode::InvalidArgument, "color atlas page dimensions out of range", 6));
        }
    }

    m_allocator = allocator;
    m_config = config;
    if (m_config.paddingPx == 0u) {
        m_config.paddingPx = kGlyphAtlasPaddingPx;
    }
    m_device = device;
    m_deviceEpoch = device != nullptr ? device->GetEpoch() : 0u;
    m_polledForEviction = false;
    m_currentFrame = 1u;

    m_glyphMap = FlatHashMap<GlyphKey, AtlasGlyphEntry>(allocator);
    m_runs = Array<RunIdentity>(allocator);
    m_runCursor = 0;
    m_spareRun = kMaxRunIdentities;
    m_colorRuns = Array<RunIdentity>(allocator);
    m_colorRunCursor = 0;
    m_colorSpareRun = kMaxRunIdentities;
    m_liveKeys = Array<GlyphKey>(allocator);
    m_scratchPixels = Array<uint8_t>(allocator);
    m_lastFlushedRects = Array<AtlasDirtyRect>(allocator);
    m_colorGlyphMap = FlatHashMap<GlyphKey, AtlasGlyphEntry>(allocator);
    m_liveColorKeys = Array<GlyphKey>(allocator);
    m_colorScratchPixels = Array<uint8_t>(allocator);
    m_lastFlushedColorRects = Array<AtlasDirtyRect>(allocator);
    m_retiredStaging = Array<RetiredStagingBuffer>(allocator);

    if (!m_liveKeys.Reserve(kInitialGlyphKeys) || !ResizeBytes(m_scratchPixels, 128u * 128u) ||
        !m_lastFlushedRects.Reserve(config.maxPages) || !m_retiredStaging.Reserve(8u)) {
        Shutdown();
        return Result<void>::Failure(MakeAtlasError(ErrorCode::OutOfMemory, "glyph atlas scratch allocation failed", 3));
    }

    for (uint32_t i = 0; i < kMaxColorAtlasPagesHardLimit; ++i) {
        ColorPage& cp = m_colorPages[i];
        cp.pageIndex = i;
        if (++cp.pageGeneration == 0u) {
            cp.pageGeneration = 1u;
        }
        cp.lastUsedFrame = 0u;
        cp.rhiTexture = rhi::TextureHandle{};
        cp.lastSubmittedToken = rhi::SubmissionToken{};
        cp.lastUploadToken = rhi::SubmissionToken{};
        cp.pendingReaders = 0u;
        cp.active = false;
        cp.pinnedInFrame = false;
        cp.dirty = false;
        cp.dirtyMinX = 0u;
        cp.dirtyMinY = 0u;
        cp.dirtyMaxX = 0u;
        cp.dirtyMaxY = 0u;
        cp.nextShelfY = 0u;
        cp.glyphCount = 0u;
        cp.shelves = Array<Shelf>(allocator);
        cp.pixelsRgba8 = Array<uint8_t>(allocator);
    }

    const size_t pageBytes = static_cast<size_t>(m_config.pageWidth) * static_cast<size_t>(m_config.pageHeight);
    for (uint32_t i = 0; i < m_config.maxPages; ++i) {
        Page& page = m_pages[i];
        page.pageIndex = i;
        if (++page.pageGeneration == 0u) {
            page.pageGeneration = 1u;
        }
        page.lastUsedFrame = 0u;
        page.rhiTexture = rhi::TextureHandle{};
        page.lastSubmittedToken = rhi::SubmissionToken{};
        page.lastUploadToken = rhi::SubmissionToken{};
        page.pendingReaders = 0u;
        page.active = false;
        page.pinnedInFrame = false;
        page.dirty = false;
        page.rgbaFullPageDirty = false;
        page.rgbaDirtyRects = Array<AtlasDirtyRect>(allocator);
        page.shelves = Array<Shelf>(allocator);
        page.pixelsR8 = Array<uint8_t>(allocator);
        if (!page.rgbaDirtyRects.Reserve(kMaxRgbaDirtyRectsPerPage) || !page.shelves.Reserve(kMaxShelvesPerPage) ||
            !ResizeBytes(page.pixelsR8, pageBytes)) {
            Shutdown();
            return Result<void>::Failure(MakeAtlasError(ErrorCode::OutOfMemory, "atlas page allocation failed", 4));
        }
        memset(page.pixelsR8.Data(), 0, pageBytes);
    }

    m_stats = GlyphAtlasStats{};
    m_stats.pageWidth = m_config.pageWidth;
    m_stats.pageHeight = m_config.pageHeight;
    m_stats.maxPages = m_config.maxPages;
    m_stats.paddingPx = m_config.paddingPx;
    m_stats.atlasVersion = 1u;
    m_stats.colorPageWidth = m_config.colorPageWidth;
    m_stats.colorPageHeight = m_config.colorPageHeight;
    m_stats.colorMaxPages = m_config.colorMaxPages;
    m_stats.colorMemoryBudgetBytes = m_config.colorMemoryBudgetBytes;

    // Activate page 0 and reserve placeholder glyph in top-left corner so it is always safe.
    Page& page0 = m_pages[0];
    page0.active = true;
    page0.lastUsedFrame = m_currentFrame;
    ResetPageLayout(page0, true);
    WritePlaceholderIntoPage0();
    m_stats.activePageCount = 1u;

    if (m_device != nullptr) {
        const Result<void> texRes = CreatePageTexture(page0);
        if (texRes.IsErr()) {
            Shutdown();
            return texRes;
        }
    }

    m_initialized = true;
    return Result<void>::Success();
}

void DynamicGlyphAtlas::ReclaimRetiredStagingBuffers() noexcept {
    if (m_device == nullptr || m_device->IsLost() || m_device->GetEpoch() != m_deviceEpoch) {
        m_retiredStaging.Clear();
        return;
    }
    size_t writeIdx = 0u;
    for (size_t i = 0u; i < m_retiredStaging.Size(); ++i) {
        const RetiredStagingBuffer& entry = m_retiredStaging.Data()[i];
        const bool complete = !entry.retireAfter.IsValid() || entry.retireAfter.epoch != m_deviceEpoch ||
                              m_device->IsComplete(entry.retireAfter);
        if (complete) {
            if (entry.buffer.IsValid()) {
                (void)m_device->DestroyBuffer(entry.buffer);
            }
        } else {
            m_retiredStaging.Data()[writeIdx++] = entry;
        }
    }
    while (m_retiredStaging.Size() > writeIdx) {
        m_retiredStaging.PopBack();
    }
}

void DynamicGlyphAtlas::Shutdown() noexcept {
    if (m_device != nullptr && !m_device->IsLost()) {
        const bool stagingInFlight = m_stagingBuffer.IsValid() && m_stagingLastUploadToken.IsValid() &&
                                     m_stagingLastUploadToken.epoch == m_deviceEpoch &&
                                     !m_device->IsComplete(m_stagingLastUploadToken);
        if (InFlightPageCount() != 0u || InFlightColorPageCount() != 0u || stagingInFlight ||
            !m_retiredStaging.IsEmpty()) {
            (void)m_device->WaitIdle();
        }
        for (size_t i = 0u; i < m_retiredStaging.Size(); ++i) {
            if (m_retiredStaging.Data()[i].buffer.IsValid()) {
                (void)m_device->DestroyBuffer(m_retiredStaging.Data()[i].buffer);
            }
        }
        if (m_stagingBuffer.IsValid()) {
            (void)m_device->DestroyBuffer(m_stagingBuffer);
        }
        for (uint32_t i = 0; i < kMaxAtlasPagesHardLimit; ++i) {
            DestroyPageTexture(m_pages[i]);
        }
        for (uint32_t i = 0; i < kMaxColorAtlasPagesHardLimit; ++i) {
            DestroyColorPageTexture(m_colorPages[i]);
        }
    }
    m_retiredStaging.Reset();
    m_stagingBuffer = rhi::BufferHandle{};
    m_stagingCapacity = 0u;
    m_stagingLastUploadToken = rhi::SubmissionToken{};
    for (uint32_t i = 0; i < kMaxAtlasPagesHardLimit; ++i) {
        m_pages[i].rhiTexture = rhi::TextureHandle{};
        m_pages[i].lastSubmittedToken = rhi::SubmissionToken{};
        m_pages[i].lastUploadToken = rhi::SubmissionToken{};
        m_pages[i].pendingReaders = 0u;
        m_pages[i].active = false;
        m_pages[i].pinnedInFrame = false;
        m_pages[i].dirty = false;
        m_pages[i].rgbaFullPageDirty = false;
        m_pages[i].rgbaDirtyRects.Reset();
        m_pages[i].shelves.Reset();
        m_pages[i].pixelsR8.Reset();
    }
    for (uint32_t i = 0; i < kMaxColorAtlasPagesHardLimit; ++i) {
        m_colorPages[i].rhiTexture = rhi::TextureHandle{};
        m_colorPages[i].lastSubmittedToken = rhi::SubmissionToken{};
        m_colorPages[i].lastUploadToken = rhi::SubmissionToken{};
        m_colorPages[i].pendingReaders = 0u;
        m_colorPages[i].active = false;
        m_colorPages[i].pinnedInFrame = false;
        m_colorPages[i].dirty = false;
        m_colorPages[i].shelves.Reset();
        m_colorPages[i].pixelsRgba8.Reset();
    }
    m_glyphMap.Release();
    m_runs.Reset();
    m_colorRuns.Reset();
    m_liveKeys.Reset();
    m_scratchPixels.Reset();
    m_lastFlushedRects.Reset();
    m_colorGlyphMap.Release();
    m_liveColorKeys.Reset();
    m_colorScratchPixels.Reset();
    m_lastFlushedColorRects.Reset();
    m_device = nullptr;
    m_deviceEpoch = 0u;
    m_initialized = false;
}

Result<void> DynamicGlyphAtlas::RebindDevice(rhi::IDevice* newDevice) noexcept {
    if (!m_initialized) {
        return Result<void>::Failure(MakeAtlasError(ErrorCode::InvalidState, "atlas not initialized", 1));
    }
    if (newDevice != nullptr && newDevice->IsLost()) {
        return Result<void>::Failure(MakeAtlasError(ErrorCode::InvalidState, "replacement device lost", 2));
    }
    bool releaseOld = m_device != nullptr && !m_device->IsLost() && m_deviceEpoch == m_device->GetEpoch();
    const bool stagingInFlight = releaseOld && m_stagingBuffer.IsValid() && m_stagingLastUploadToken.IsValid() &&
                                 m_stagingLastUploadToken.epoch == m_deviceEpoch &&
                                 !m_device->IsComplete(m_stagingLastUploadToken);
    if (releaseOld &&
        (InFlightPageCount() != 0u || InFlightColorPageCount() != 0u || stagingInFlight || !m_retiredStaging.IsEmpty())) {
        const Result<void> waited = m_device->WaitIdle();
        if (waited.IsErr()) {
            if (newDevice != nullptr) {
                return waited;
            }
            // A detach ends the device lease even if uploads are still in
            // flight. Let device teardown reclaim them and keep the CPU pages.
            releaseOld = false;
        }
    }
    // Allocate the complete replacement before dropping any usable handle.
    FixedArray<rhi::TextureHandle, kMaxAtlasPagesHardLimit> replacement{};
    FixedArray<rhi::TextureHandle, kMaxColorAtlasPagesHardLimit> colorReplacement{};
    if (newDevice != nullptr) {
        for (uint32_t i = 0; i < m_config.maxPages; ++i) {
            if (!m_pages[i].active) {
                continue;
            }
            const auto created = AllocatePageTexture(*newDevice);
            if (created.IsErr()) {
                for (uint32_t j = 0; j < i; ++j) {
                    if (replacement[j].IsValid()) {
                        (void)newDevice->DestroyTexture(replacement[j]);
                    }
                }
                return Result<void>::Failure(created.GetError());
            }
            replacement[i] = created.Value();
        }
        for (uint32_t i = 0; i < m_config.colorMaxPages; ++i) {
            if (!m_colorPages[i].active) {
                continue;
            }
            const auto created = AllocateColorPageTexture(*newDevice);
            if (created.IsErr()) {
                for (uint32_t j = 0; j < m_config.maxPages; ++j) {
                    if (replacement[j].IsValid()) {
                        (void)newDevice->DestroyTexture(replacement[j]);
                    }
                }
                for (uint32_t j = 0; j < i; ++j) {
                    if (colorReplacement[j].IsValid()) {
                        (void)newDevice->DestroyTexture(colorReplacement[j]);
                    }
                }
                return Result<void>::Failure(created.GetError());
            }
            colorReplacement[i] = created.Value();
        }
    }
    if (releaseOld) {
        for (size_t i = 0u; i < m_retiredStaging.Size(); ++i) {
            if (m_retiredStaging.Data()[i].buffer.IsValid()) {
                (void)m_device->DestroyBuffer(m_retiredStaging.Data()[i].buffer);
            }
        }
        if (m_stagingBuffer.IsValid()) {
            (void)m_device->DestroyBuffer(m_stagingBuffer);
        }
        for (uint32_t i = 0; i < m_config.maxPages; ++i) {
            DestroyPageTexture(m_pages[i]);
        }
        for (uint32_t i = 0; i < m_config.colorMaxPages; ++i) {
            DestroyColorPageTexture(m_colorPages[i]);
        }
    }
    m_retiredStaging.Clear();
    m_stagingBuffer = rhi::BufferHandle{};
    m_stagingCapacity = 0u;
    m_stagingLastUploadToken = rhi::SubmissionToken{};
    m_device = newDevice;
    m_deviceEpoch = newDevice != nullptr ? newDevice->GetEpoch() : 0u;

    for (uint32_t i = 0; i < m_config.maxPages; ++i) {
        Page& page = m_pages[i];
        page.rhiTexture = replacement[i];
        page.lastSubmittedToken = rhi::SubmissionToken{};
        page.lastUploadToken = rhi::SubmissionToken{};
        if (page.active) {
            // CPU contents and UVs are unchanged. Keep layout pins valid across
            // the epoch change. Only reuse of a page changes its generation.
            page.dirty = true;
            page.dirtyMinX = 0u;
            page.dirtyMinY = 0u;
            page.dirtyMaxX = m_config.pageWidth;
            page.dirtyMaxY = m_config.pageHeight;
            // The render bridge restores the RGBA callback texture from its CPU
            // copy. Preserve any pending deltas, but do not enqueue the restored
            // page a second time and consume the ring needed by mesh rebuilds.
        }
    }
    for (uint32_t i = 0; i < m_config.colorMaxPages; ++i) {
        ColorPage& page = m_colorPages[i];
        page.rhiTexture = colorReplacement[i];
        page.lastSubmittedToken = rhi::SubmissionToken{};
        page.lastUploadToken = rhi::SubmissionToken{};
        if (page.active) {
            page.dirty = true;
            page.dirtyMinX = 0u;
            page.dirtyMinY = 0u;
            page.dirtyMaxX = m_config.colorPageWidth;
            page.dirtyMaxY = m_config.colorPageHeight;
        }
    }
    ++m_stats.atlasVersion;
    return Result<void>::Success();
}

void DynamicGlyphAtlas::BeginFrame(uint64_t frameIndex) noexcept {
    m_polledForEviction = false;
    m_currentFrame = frameIndex > m_currentFrame ? frameIndex : (m_currentFrame + 1u);
    ReclaimRetiredStagingBuffers();
    for (uint32_t i = 0; i < m_config.maxPages; ++i) {
        m_pages[i].pinnedInFrame = false;
    }
    for (uint32_t i = 0; i < m_config.colorMaxPages; ++i) {
        m_colorPages[i].pinnedInFrame = false;
    }
}

bool DynamicGlyphAtlas::PinPage(uint32_t pageIndex, uint32_t pageGeneration) noexcept {
    if (!m_initialized || pageIndex >= m_config.maxPages) {
        return false;
    }
    Page& page = m_pages[pageIndex];
    if (!page.active || page.pageGeneration != pageGeneration || page.pendingReaders == UINT32_MAX) {
        return false;
    }
    ++page.pendingReaders;
    page.lastUsedFrame = m_currentFrame;
    return true;
}

void DynamicGlyphAtlas::UnpinPage(uint32_t pageIndex, uint32_t pageGeneration) noexcept {
    if (!m_initialized || pageIndex >= m_config.maxPages) {
        return;
    }
    Page& page = m_pages[pageIndex];
    if (page.pageGeneration == pageGeneration && page.pendingReaders > 0u) {
        --page.pendingReaders;
    }
}

bool DynamicGlyphAtlas::NotifyPageSubmitted(uint32_t pageIndex, uint32_t pageGeneration,
                                            rhi::SubmissionToken token) noexcept {
    if (!m_initialized || pageIndex >= m_config.maxPages || !m_pages[pageIndex].active ||
        m_pages[pageIndex].pageGeneration != pageGeneration || !token.IsValid() ||
        token.epoch != m_deviceEpoch || m_device == nullptr || m_device->GetEpoch() != m_deviceEpoch) {
        ++m_stats.rejectedPageSubmissions;
        return false;
    }
    Page& page = m_pages[pageIndex];
    // RHI submissions are ordered within an epoch. Never regress on late chunk receipts.
    if (token.value > page.lastSubmittedToken.value) {
        page.lastSubmittedToken = token;
    }
    page.lastUsedFrame = m_currentFrame;
    ++m_stats.pageSampleSubmissions;
    return true;
}

void DynamicGlyphAtlas::NotifyPageSubmitted(uint32_t pageIndex, rhi::SubmissionToken token) noexcept {
    (void)NotifyPageSubmitted(pageIndex, PageGeneration(pageIndex), token);
}

bool DynamicGlyphAtlas::PinColorPage(uint32_t pageIndex, uint32_t pageGeneration) noexcept {
    if (!m_initialized || pageIndex >= m_config.colorMaxPages) {
        return false;
    }
    ColorPage& page = m_colorPages[pageIndex];
    if (!page.active || page.pageGeneration != pageGeneration || page.pendingReaders == UINT32_MAX) {
        return false;
    }
    ++page.pendingReaders;
    page.lastUsedFrame = m_currentFrame;
    return true;
}

void DynamicGlyphAtlas::UnpinColorPage(uint32_t pageIndex, uint32_t pageGeneration) noexcept {
    if (!m_initialized || pageIndex >= m_config.colorMaxPages) {
        return;
    }
    ColorPage& page = m_colorPages[pageIndex];
    if (page.pageGeneration == pageGeneration && page.pendingReaders > 0u) {
        --page.pendingReaders;
    }
}

bool DynamicGlyphAtlas::NotifyColorPageSubmitted(uint32_t pageIndex, uint32_t pageGeneration,
                                                 rhi::SubmissionToken token) noexcept {
    if (!m_initialized || pageIndex >= m_config.colorMaxPages || !m_colorPages[pageIndex].active ||
        m_colorPages[pageIndex].pageGeneration != pageGeneration || !token.IsValid() ||
        token.epoch != m_deviceEpoch || m_device == nullptr || m_device->GetEpoch() != m_deviceEpoch) {
        ++m_stats.rejectedPageSubmissions;
        return false;
    }
    ColorPage& page = m_colorPages[pageIndex];
    if (token.value > page.lastSubmittedToken.value) {
        page.lastSubmittedToken = token;
    }
    page.lastUsedFrame = m_currentFrame;
    ++m_stats.pageSampleSubmissions;
    return true;
}

void DynamicGlyphAtlas::NotifyColorPageSubmitted(uint32_t pageIndex, rhi::SubmissionToken token) noexcept {
    (void)NotifyColorPageSubmitted(pageIndex, ColorPageGeneration(pageIndex), token);
}

bool DynamicGlyphAtlas::IsPageInFlight(uint32_t pageIndex) const noexcept {
    if (!m_initialized || pageIndex >= m_config.maxPages || m_device == nullptr) {
        return false;
    }
    const Page& page = m_pages[pageIndex];
    return (page.lastUploadToken.IsValid() && !m_device->IsComplete(page.lastUploadToken)) ||
           (page.lastSubmittedToken.IsValid() && !m_device->IsComplete(page.lastSubmittedToken));
}

bool DynamicGlyphAtlas::IsColorPageInFlight(uint32_t pageIndex) const noexcept {
    if (!m_initialized || pageIndex >= m_config.colorMaxPages || m_device == nullptr) {
        return false;
    }
    const ColorPage& page = m_colorPages[pageIndex];
    return (page.lastUploadToken.IsValid() && !m_device->IsComplete(page.lastUploadToken)) ||
           (page.lastSubmittedToken.IsValid() && !m_device->IsComplete(page.lastSubmittedToken));
}

bool DynamicGlyphAtlas::IsUploadComplete(const Page& page) const noexcept {
    if (!page.active || page.dirty) {
        return false;
    }
    return m_device == nullptr || (page.lastUploadToken.IsValid() && !m_device->IsLost() &&
        m_device->GetEpoch() == m_deviceEpoch && m_device->IsComplete(page.lastUploadToken));
}

bool DynamicGlyphAtlas::IsColorUploadComplete(const ColorPage& page) const noexcept {
    if (!page.active || page.dirty) {
        return false;
    }
    return m_device == nullptr || (page.lastUploadToken.IsValid() && !m_device->IsLost() &&
        m_device->GetEpoch() == m_deviceEpoch && m_device->IsComplete(page.lastUploadToken));
}

uint32_t DynamicGlyphAtlas::InFlightPageCount() const noexcept {
    uint32_t count = 0u;
    for (uint32_t i = 0; i < m_config.maxPages; ++i) {
        if (IsPageInFlight(i)) {
            ++count;
        }
    }
    return count;
}

uint32_t DynamicGlyphAtlas::InFlightColorPageCount() const noexcept {
    uint32_t count = 0u;
    for (uint32_t i = 0; i < m_config.colorMaxPages; ++i) {
        if (IsColorPageInFlight(i)) {
            ++count;
        }
    }
    return count;
}

AtlasGlyphEntry DynamicGlyphAtlas::MakePlaceholderEntry(const GlyphKey& key, uint16_t pixelSize,
                                                        float scale) const noexcept {
    const int32_t clamped = static_cast<int32_t>(ClampPixelSize(pixelSize));
    const float effectiveScale = ClampScale(scale);
    const int32_t scaledSize = RoundToInt32(static_cast<float>(clamped) * effectiveScale);
    const int32_t ascent = (scaledSize * 4) / 5;

    AtlasGlyphEntry entry;
    entry.key = key;
    entry.pageIndex = 0u;
    entry.pageGeneration = m_pages[0].pageGeneration;
    entry.atlasX = m_placeholderX;
    entry.atlasY = m_placeholderY;
    entry.advancePx = scaledSize / 2 > 0 ? (scaledSize / 2) : 1;
    entry.bitmapWidth = static_cast<int32_t>(m_placeholderW);
    entry.bitmapHeight = static_cast<int32_t>(m_placeholderH);
    entry.bearingX = 1;
    entry.bearingY = ascent > 1 ? (ascent - 1) : static_cast<int32_t>(m_placeholderH);
    entry.actualFontId = 0u;
    entry.actualScale = effectiveScale;
    entry.isPlaceholder = true;
    entry.isWhitespace = false;
    entry.uploadComplete = IsUploadComplete(m_pages[0]);
    return entry;
}

AtlasGlyphEntry DynamicGlyphAtlas::ResolveGlyph(const GlyphKey& key, StringView family, IGlyphRasterizer& rasterizer,
                                                bool* outPageEvicted) noexcept {
    // Values outside Unicode belong exclusively to the internal run table.
    if (key.codepoint > 0x10FFFFu) {
        if (outPageEvicted) *outPageEvicted = false;
        ++m_stats.missingCodepointCount;
        ++m_stats.placeholderFallbackCount;
        return MakePlaceholderEntry(key, key.pixelSize, static_cast<float>(key.scaleMilli) / 1000.0f);
    }
    return ResolveImpl(key, family, rasterizer, outPageEvicted, {}, false);
}

AtlasGlyphEntry DynamicGlyphAtlas::ResolveRun(GlyphKey key, StringView family, IGlyphRasterizer& rasterizer,
                                              StringView text, bool rtl, bool* outPageEvicted, int32_t letterSpacingPx) noexcept {
    return ResolveRunImpl(key, family, rasterizer, text, rtl, outPageEvicted, letterSpacingPx, false);
}

AtlasGlyphEntry DynamicGlyphAtlas::ResolveColorGlyph(const GlyphKey& key, StringView family,
                                                     IGlyphRasterizer& rasterizer, bool* outPageEvicted) noexcept {
    if (outPageEvicted != nullptr) {
        *outPageEvicted = false;
    }
    if (key.codepoint > 0x10FFFFu) {
        ++m_stats.missingCodepointCount;
        ++m_stats.placeholderFallbackCount;
        return MakePlaceholderEntry(key, key.pixelSize, static_cast<float>(key.scaleMilli) / 1000.0f);
    }
    if (!m_initialized || m_config.colorMaxPages == 0u || !rasterizer.SupportsColorGlyphs()) {
        return ResolveGlyph(key, family, rasterizer, outPageEvicted);
    }
    bool fellBackToMonochrome = false;
    const AtlasGlyphEntry colorEntry =
        ResolveColorImpl(key, family, rasterizer, outPageEvicted, {}, false, 0, fellBackToMonochrome);
    if (fellBackToMonochrome) {
        return ResolveGlyph(key, family, rasterizer, outPageEvicted);
    }
    return colorEntry;
}

AtlasGlyphEntry DynamicGlyphAtlas::ResolveColorRun(GlyphKey key, StringView family, IGlyphRasterizer& rasterizer,
                                                   StringView text, bool rtl, bool* outPageEvicted,
                                                   int32_t letterSpacingPx) noexcept {
    // Disjoint from R8 runBase (0x110000u) so FIFO invalidation in either table cannot evict the other.
    constexpr uint32_t colorRunBase = 0x110200u;
    if (outPageEvicted != nullptr) {
        *outPageEvicted = false;
    }
    if (!m_initialized || m_config.colorMaxPages == 0u || !rasterizer.SupportsColorGlyphs()) {
        return ResolveRun(key, family, rasterizer, text, rtl, outPageEvicted, letterSpacingPx);
    }
    auto fail = [&]() noexcept {
        ++m_stats.hostRasterizeFailureCount;
        ++m_stats.placeholderFallbackCount;
        if (m_initialized) {
            m_pages[0].pinnedInFrame = true;
        }
        return MakePlaceholderEntry(key, key.pixelSize, static_cast<float>(key.scaleMilli) / 1000.0f);
    };
    GlyphRasterizeRequest bounds{};
    bounds.runUtf8 = text;
    bounds.letterSpacingPx = letterSpacingPx;
    if (!bounds.IsValidRunSpacing()) {
        return fail();
    }
    if (text.IsEmpty() || !text.Data() || text.Size() > 4096u || !rasterizer.SupportsTextRuns() ||
        !ValidateUtf8(text.Data(), text.Size()).IsValid()) {
        return fail();
    }
    for (size_t i = 0; i < m_colorRuns.Size(); ++i) {
        const auto& entry = m_colorRuns.Data()[i];
        if (entry.rtl == rtl && entry.letterSpacingPx == letterSpacingPx && entry.text.View() == text) {
            GlyphKey colorKey = key;
            colorKey.codepoint = colorRunBase + entry.id;
            bool fellBackToMonochrome = false;
            const AtlasGlyphEntry res = ResolveColorImpl(colorKey, family, rasterizer, outPageEvicted, text, rtl,
                                                         letterSpacingPx, fellBackToMonochrome);
            if (fellBackToMonochrome) {
                return ResolveRun(key, family, rasterizer, text, rtl, outPageEvicted, letterSpacingPx);
            }
            return res;
        }
    }

    RunIdentity candidate(m_allocator);
    if (!m_colorRuns.Reserve(kMaxRunIdentities)) {
        return fail();
    }
    const bool full = m_colorRuns.Size() == kMaxRunIdentities;
    const bool reuse = full && m_colorRuns.Data()[m_colorRunCursor].text.Capacity() >= text.Size();
    if (!reuse && !candidate.text.TryAssign(text)) {
        return fail();
    }
    candidate.rtl = rtl;
    candidate.letterSpacingPx = letterSpacingPx;
    candidate.id = full ? m_colorSpareRun : static_cast<uint16_t>(m_colorRuns.Size());
    GlyphKey colorKey = key;
    colorKey.codepoint = colorRunBase + candidate.id;

    bool fellBackToMonochrome = false;
    const AtlasGlyphEntry result = ResolveColorImpl(colorKey, family, rasterizer, outPageEvicted, text, rtl,
                                                    letterSpacingPx, fellBackToMonochrome);
    if (fellBackToMonochrome) {
        return ResolveRun(key, family, rasterizer, text, rtl, outPageEvicted, letterSpacingPx);
    }
    if (result.isPlaceholder) {
        return result;
    }
    if (full) {
        RunIdentity& victim = m_colorRuns.Data()[m_colorRunCursor];
        if (reuse) {
            if (!victim.text.TryAssign(text)) {
                (void)InvalidateCodepoint(colorKey.codepoint);
                return fail();
            }
            candidate.text = std::move(victim.text);
        }
        m_colorSpareRun = victim.id;
        (void)InvalidateCodepoint(colorRunBase + victim.id);
        victim = std::move(candidate);
        m_colorRunCursor = static_cast<uint16_t>((m_colorRunCursor + 1u) % kMaxRunIdentities);
    } else {
        (void)m_colorRuns.TryPushBack(std::move(candidate));
    }
    return result;
}

AtlasGlyphEntry DynamicGlyphAtlas::ResolveColorImpl(const GlyphKey& key, StringView family,
                                                    IGlyphRasterizer& rasterizer, bool* outPageEvicted, StringView run,
                                                    bool rtl, int32_t letterSpacingPx,
                                                    bool& outFellBackToMonochrome) noexcept {
    outFellBackToMonochrome = false;
    if (outPageEvicted != nullptr) {
        *outPageEvicted = false;
    }
    const float scale = static_cast<float>(key.scaleMilli) / 1000.0f;
    if (!m_initialized || m_config.colorMaxPages == 0u) {
        return MakePlaceholderEntry(key, key.pixelSize, scale);
    }

    if (AtlasGlyphEntry* existing = m_colorGlyphMap.Find(key); existing != nullptr) {
        if (existing->pageIndex < m_config.colorMaxPages) {
            ColorPage& page = m_colorPages[existing->pageIndex];
            page.lastUsedFrame = m_currentFrame;
            page.pinnedInFrame = true;
            existing->uploadComplete = IsColorUploadComplete(page);
            if (!existing->uploadComplete) {
                ++m_stats.uploadPendingCount;
            }
        }
        return *existing;
    }

    GlyphRasterizeRequest req{};
    req.family = family;
    req.fontFamilyHash = key.fontFamilyHash;
    req.codepoint = run.IsEmpty() ? key.codepoint : 0xFFFCu;
    req.runUtf8 = run;
    req.runRtl = rtl;
    req.letterSpacingPx = letterSpacingPx;
    req.pixelSize = key.pixelSize;
    req.weight = key.weight;
    req.scale = scale;
    req.style = key.style;

    const uint32_t usableWidth = m_config.colorPageWidth - m_config.paddingPx * 2u;
    const uint32_t usableHeight = m_config.colorPageHeight - m_config.paddingPx * 2u;
    const size_t maxUsableBytes =
        static_cast<size_t>(usableWidth) * static_cast<size_t>(usableHeight) * 4u;
    {
        const int32_t estPx = RoundToInt32(static_cast<float>(ClampPixelSize(key.pixelSize)) * ClampScale(scale));
        const uint32_t estSide = estPx > 0 ? static_cast<uint32_t>(estPx) + 16u : 64u;
        size_t estBytes = static_cast<size_t>(estSide) * static_cast<size_t>(estSide) * 4u;
        if (estBytes > maxUsableBytes) {
            estBytes = maxUsableBytes;
        }
        if (estBytes > m_colorScratchPixels.Size()) {
            if (!ResizeBytes(m_colorScratchPixels, estBytes)) {
                ++m_stats.colorAtlasFullCount;
                ++m_stats.atlasFullCount;
                ++m_stats.placeholderFallbackCount;
                m_pages[0].pinnedInFrame = true;
                return MakePlaceholderEntry(key, key.pixelSize, scale);
            }
        }
    }

    RasterizedGlyphInfo info{};
    bool rasterOk = rasterizer.RasterizeColorGlyph(req, m_colorScratchPixels.AsSpan(), info);
    if (!rasterOk && info.hostFailed && info.bitmapWidth > 0 && info.bitmapHeight > 0 &&
        static_cast<uint32_t>(info.bitmapWidth) <= usableWidth &&
        static_cast<uint32_t>(info.bitmapHeight) <= usableHeight) {
        const uint64_t requiredBytes64 =
            static_cast<uint64_t>(info.bitmapWidth) * static_cast<uint64_t>(info.bitmapHeight) * 4u;
        if (requiredBytes64 > m_colorScratchPixels.Size() && requiredBytes64 <= maxUsableBytes &&
            ResizeBytes(m_colorScratchPixels, static_cast<size_t>(requiredBytes64))) {
            info = RasterizedGlyphInfo{};
            rasterOk = rasterizer.RasterizeColorGlyph(req, m_colorScratchPixels.AsSpan(), info);
        }
    }
    if (!rasterOk && !info.hostFailed && !info.isColorGlyph) {
        outFellBackToMonochrome = true;
        return {};
    }
    if (rasterOk && (info.appliedLetterSpacingPx != letterSpacingPx ||
                     (letterSpacingPx && !info.isWhitespace && info.advancePx <= 0))) {
        info.hostFailed = true;
    }
    const bool invalidBitmap =
        info.isWhitespace || info.bitmapWidth <= 0 || info.bitmapHeight <= 0 ||
        info.pixelFormat != GlyphPixelFormat::RGBA8Unorm ||
        static_cast<uint64_t>(info.bitmapWidth) * static_cast<uint64_t>(info.bitmapHeight) * 4u >
            m_colorScratchPixels.Size();
    if (!rasterOk || !info.found || info.hostFailed || invalidBitmap) {
        if (info.hostFailed || (rasterOk && invalidBitmap)) {
            ++m_stats.hostRasterizeFailureCount;
        } else {
            ++m_stats.missingCodepointCount;
        }
        ++m_stats.placeholderFallbackCount;
        m_pages[0].lastUsedFrame = m_currentFrame;
        m_pages[0].pinnedInFrame = true;
        return MakePlaceholderEntry(key, key.pixelSize, scale);
    }

    const uint32_t w = static_cast<uint32_t>(info.bitmapWidth);
    const uint32_t h = static_cast<uint32_t>(info.bitmapHeight);
    if (w > usableWidth || h > usableHeight) {
        ++m_stats.colorAtlasFullCount;
        ++m_stats.atlasFullCount;
        ++m_stats.placeholderFallbackCount;
        m_pages[0].pinnedInFrame = true;
        return MakePlaceholderEntry(key, key.pixelSize, scale);
    }

    if (m_liveColorKeys.Capacity() == 0u && !m_liveColorKeys.Reserve(64u)) {
        ++m_stats.colorAtlasFullCount;
        ++m_stats.atlasFullCount;
        ++m_stats.placeholderFallbackCount;
        m_pages[0].pinnedInFrame = true;
        return MakePlaceholderEntry(key, key.pixelSize, scale);
    }
    if ((m_liveColorKeys.Size() == m_liveColorKeys.Capacity() &&
         !m_liveColorKeys.Reserve(m_liveColorKeys.Size() * 2u)) ||
        !m_colorGlyphMap.Reserve(m_liveColorKeys.Size() + 1u)) {
        ++m_stats.colorAtlasFullCount;
        ++m_stats.atlasFullCount;
        ++m_stats.placeholderFallbackCount;
        m_pages[0].pinnedInFrame = true;
        return MakePlaceholderEntry(key, key.pixelSize, scale);
    }

    uint32_t targetPage = UINT32_MAX;
    uint32_t packedX = 0u;
    uint32_t packedY = 0u;

    // 1. Try existing active color pages.
    for (uint32_t p = 0; p < m_config.colorMaxPages; ++p) {
        if (m_colorPages[p].active && TryPackInColorPage(m_colorPages[p], w, h, packedX, packedY)) {
            targetPage = p;
            break;
        }
    }

    // 2. Lazily allocate an inactive color page if within the configured memory budget.
    if (targetPage == UINT32_MAX) {
        const uint64_t colorPageBytes =
            static_cast<uint64_t>(m_config.colorPageWidth) * static_cast<uint64_t>(m_config.colorPageHeight) * 4u;
        const bool withinBudget =
            m_config.colorMemoryBudgetBytes == 0u ||
            (m_stats.colorMemoryBytesAllocated <= m_config.colorMemoryBudgetBytes &&
             colorPageBytes <= m_config.colorMemoryBudgetBytes - m_stats.colorMemoryBytesAllocated);
        if (withinBudget) {
            for (uint32_t p = 0; p < m_config.colorMaxPages; ++p) {
                if (!m_colorPages[p].active) {
                    ColorPage& newPage = m_colorPages[p];
                    bool allocatedBacking = false;
                    if (newPage.pixelsRgba8.Size() != static_cast<size_t>(colorPageBytes)) {
                        if (!newPage.shelves.Reserve(kMaxShelvesPerPage) ||
                            !ResizeBytes(newPage.pixelsRgba8, static_cast<size_t>(colorPageBytes))) {
                            newPage.pixelsRgba8.Reset();
                            newPage.shelves.Reset();
                            break;
                        }
                        m_stats.colorMemoryBytesAllocated += colorPageBytes;
                        allocatedBacking = true;
                    }
                    newPage.active = true;
                    newPage.lastUsedFrame = m_currentFrame;
                    ResetColorPageLayout(newPage);
                    if (m_device != nullptr && CreateColorPageTexture(newPage).IsErr()) {
                        newPage.active = false;
                        newPage.lastUsedFrame = 0u;
                        if (allocatedBacking) {
                            newPage.pixelsRgba8.Reset();
                            newPage.shelves.Reset();
                            m_stats.colorMemoryBytesAllocated -= colorPageBytes;
                        }
                        break;
                    }
                    ++m_stats.activeColorPageCount;
                    if (TryPackInColorPage(newPage, w, h, packedX, packedY)) {
                        targetPage = p;
                    }
                    break;
                }
            }
        }
    }

    // 3. Evict an idle, non-pinned, non-in-flight LRU color page.
    if (targetPage == UINT32_MAX) {
        bool blockedByInFlight = false;
        int32_t evictIdx = FindEvictableColorPage(blockedByInFlight);
        if (evictIdx < 0 && blockedByInFlight && !m_polledForEviction && m_device != nullptr) {
            m_polledForEviction = true;
            m_device->Poll();
            if (!m_device->IsLost() && m_device->GetEpoch() == m_deviceEpoch) {
                evictIdx = FindEvictableColorPage(blockedByInFlight);
            } else {
                blockedByInFlight = false;
            }
        }
        if (evictIdx >= 0) {
            const uint32_t p = static_cast<uint32_t>(evictIdx);
            EvictColorPage(p);
            if (outPageEvicted != nullptr) {
                *outPageEvicted = true;
            }
            if (TryPackInColorPage(m_colorPages[p], w, h, packedX, packedY)) {
                targetPage = p;
            }
        } else {
            bool blockedByReader = false;
            for (uint32_t p = 0; p < m_config.colorMaxPages; ++p) {
                if (m_colorPages[p].pendingReaders != 0u) {
                    blockedByReader = true;
                }
            }
            if (blockedByReader) {
                ++m_stats.colorReaderEvictionBlockedCount;
                ++m_stats.readerEvictionBlockedCount;
            }
            if (blockedByInFlight) {
                ++m_stats.colorInFlightEvictionBlockedCount;
                ++m_stats.inFlightEvictionBlockedCount;
            }
        }
    }

    if (targetPage == UINT32_MAX) {
        ++m_stats.colorAtlasFullCount;
        ++m_stats.atlasFullCount;
        ++m_stats.placeholderFallbackCount;
        m_pages[0].lastUsedFrame = m_currentFrame;
        m_pages[0].pinnedInFrame = true;
        return MakePlaceholderEntry(key, key.pixelSize, scale);
    }

    ColorPage& page = m_colorPages[targetPage];
    const size_t pixelBytes = static_cast<size_t>(w) * static_cast<size_t>(h) * 4u;
    BlitColorGlyphToPage(page, packedX, packedY, w, h, Span<const uint8_t>(m_colorScratchPixels.Data(), pixelBytes));
    page.lastUsedFrame = m_currentFrame;
    page.pinnedInFrame = true;
    ++page.glyphCount;

    AtlasGlyphEntry entry{};
    entry.key = key;
    entry.pageIndex = targetPage;
    entry.pageGeneration = page.pageGeneration;
    entry.atlasX = packedX;
    entry.atlasY = packedY;
    entry.advancePx = info.advancePx;
    entry.bitmapWidth = info.bitmapWidth;
    entry.bitmapHeight = info.bitmapHeight;
    entry.bearingX = info.bearingX;
    entry.bearingY = info.bearingY;
    entry.actualFontId = info.actualFontId;
    entry.actualScale = info.actualScale;
    entry.isPlaceholder = false;
    entry.isWhitespace = false;
    entry.uploadComplete = false;
    entry.pixelFormat = GlyphPixelFormat::RGBA8Unorm;
    entry.isColorGlyph = true;

    if (m_colorGlyphMap.TryInsert(key, entry) == FlatHashMap<GlyphKey, AtlasGlyphEntry>::MapStatus::Ok) {
        (void)m_liveColorKeys.TryPushBack(key);
        ++m_stats.colorGlyphsRasterized;
        m_stats.liveColorGlyphCount = static_cast<uint32_t>(m_liveColorKeys.Size());
        if (m_stats.liveColorGlyphCount > m_stats.peakColorGlyphCount) {
            m_stats.peakColorGlyphCount = m_stats.liveColorGlyphCount;
        }
    }
    return entry;
}

uint32_t DynamicGlyphAtlas::RunStripWidth(uint32_t width) const noexcept {
    const uint32_t usable = m_config.pageWidth - 2u * m_config.paddingPx;
    if (width <= usable) return width;
    // Keep one neighboring texel on each side of every interior cut for
    // linear filtering. The validated minimum usable width is 14 pixels.
    const uint32_t strips = 1u + (width - 1u) / (usable - 2u);
    return 1u + (width - 1u) / strips;
}

AtlasGlyphEntry DynamicGlyphAtlas::ResolveRunImpl(GlyphKey key, StringView family, IGlyphRasterizer& rasterizer,
                                                  StringView text, bool rtl, bool* outPageEvicted,
                                                  int32_t letterSpacingPx, bool allowStrips, bool pinForDraw) noexcept {
    // The bounded run dictionary is allocated only for complex text. Compare full
    // bytes, not just a digest. Removing an identity cannot reclaim its page.
    constexpr uint32_t runBase = 0x110000u;
    if (outPageEvicted) *outPageEvicted = false;
    auto fail = [&]() noexcept {
        ++m_stats.hostRasterizeFailureCount;
        ++m_stats.placeholderFallbackCount;
        if (m_initialized && pinForDraw) m_pages[0].pinnedInFrame = true;
        return MakePlaceholderEntry(key, key.pixelSize, static_cast<float>(key.scaleMilli) / 1000.0f);
    };
    GlyphRasterizeRequest bounds{};
    bounds.runUtf8 = text;
    bounds.letterSpacingPx = letterSpacingPx;
    if (!bounds.IsValidRunSpacing()) return fail();
    if (!m_initialized || text.IsEmpty() || !text.Data() || text.Size() > 4096u ||
        !rasterizer.SupportsTextRuns() || !ValidateUtf8(text.Data(), text.Size()).IsValid()) return fail();
    for (size_t i = 0; i < m_runs.Size(); ++i) {
        const auto& entry = m_runs.Data()[i];
        if (entry.rtl == rtl && entry.letterSpacingPx == letterSpacingPx && entry.text.View() == text) {
            key.codepoint = runBase + entry.id;
            return ResolveImpl(key, family, rasterizer, outPageEvicted, text, rtl, letterSpacingPx, allowStrips, pinForDraw);
        }
    }

    // Prepare storage and render under a spare internal ID before displacing
    // a cached run. A failed candidate (including a missing glyph) must not
    // make the old layout lose its cache identity or consume a FIFO slot.
    RunIdentity candidate(m_allocator);
    if (!m_runs.Reserve(kMaxRunIdentities)) return fail();
    const bool full = m_runs.Size() == kMaxRunIdentities;
    // The borrowed input is valid until this synchronous call returns. For
    // equal or shorter runs defer the copy until the old identity can retire.
    // On growth prepare a separate allocation before touching the atlas.
    const bool reuse = full && m_runs.Data()[m_runCursor].text.Capacity() >= text.Size();
    if (!reuse && !candidate.text.TryAssign(text)) return fail();
    candidate.rtl = rtl;
    candidate.letterSpacingPx = letterSpacingPx;
    candidate.id = full ? m_spareRun : static_cast<uint16_t>(m_runs.Size());
    key.codepoint = runBase + candidate.id;
    const auto result = ResolveImpl(key, family, rasterizer, outPageEvicted, text, rtl, letterSpacingPx, allowStrips, pinForDraw);
    if (result.isPlaceholder) return result;
    if (full) {
        RunIdentity& victim = m_runs.Data()[m_runCursor];
        if (reuse) {
            // The capacity check above guarantees no growth. Do not publish
            // the spare ID if a future String implementation rejects the copy.
            if (!victim.text.TryAssign(text)) {
                (void)InvalidateCodepoint(key.codepoint);
                return fail();
            }
            candidate.text = std::move(victim.text);
        }
        m_spareRun = victim.id;
        (void)InvalidateCodepoint(runBase + victim.id);
        victim = std::move(candidate);
        m_runCursor = static_cast<uint16_t>((m_runCursor + 1u) % kMaxRunIdentities);
    } else {
        (void)m_runs.TryPushBack(std::move(candidate)); // reserved before rasterization
    }
    return result;
}

AtlasGlyphEntry DynamicGlyphAtlas::ResolveImpl(const GlyphKey& key, StringView family, IGlyphRasterizer& rasterizer,
                                               bool* outPageEvicted, StringView run, bool rtl,
                                               int32_t letterSpacingPx, bool allowStrips, bool pinForDraw) noexcept {
    if (outPageEvicted != nullptr) {
        *outPageEvicted = false;
    }
    if (!m_initialized) {
        return MakePlaceholderEntry(key, key.pixelSize, static_cast<float>(key.scaleMilli) / 1000.0f);
    }

    const uint32_t usableWidth = m_config.pageWidth - m_config.paddingPx * 2u;
    if (AtlasGlyphEntry* existing = m_glyphMap.Find(key); existing != nullptr) {
        if (!allowStrips && !existing->isWhitespace && existing->bitmapWidth > static_cast<int32_t>(usableWidth)) {
            ++m_stats.atlasFullCount;
            ++m_stats.placeholderFallbackCount;
            if (pinForDraw) m_pages[0].pinnedInFrame = true;
            return MakePlaceholderEntry(key, key.pixelSize, static_cast<float>(key.scaleMilli) / 1000.0f);
        }
        if (existing->isWhitespace) {
            // Whitespace survives page reuse but never pins a texture.
            existing->pageGeneration = m_pages[0].pageGeneration;
        } else if (existing->pageIndex < m_config.maxPages) {
            Page& page = m_pages[existing->pageIndex];
            page.lastUsedFrame = m_currentFrame;
            if (pinForDraw) page.pinnedInFrame = true;
            existing->uploadComplete = IsUploadComplete(page);
            if (!existing->uploadComplete) {
                ++m_stats.uploadPendingCount;
            }
        }
        return *existing;
    }

    const float scale = static_cast<float>(key.scaleMilli) / 1000.0f;
    GlyphRasterizeRequest req;
    req.family = family;
    req.fontFamilyHash = key.fontFamilyHash;
    req.codepoint = run.IsEmpty() ? key.codepoint : 0xFFFCu;
    req.runUtf8 = run;
    req.runRtl = rtl;
    req.letterSpacingPx = letterSpacingPx;
    req.pixelSize = key.pixelSize;
    req.weight = key.weight;
    req.scale = scale;
    req.style = key.style;

    // Dynamically grow m_scratchPixels so large HiDPI glyphs (e.g. 64px @ dpr=2.0 -> 128px+) never fail.

    const uint32_t usableHeight = m_config.pageHeight - m_config.paddingPx * 2u;
    const size_t maxUsableBytes = static_cast<size_t>(usableWidth) * static_cast<size_t>(usableHeight);
    {
        const int32_t estPx = RoundToInt32(static_cast<float>(ClampPixelSize(key.pixelSize)) * ClampScale(scale));
        const uint32_t estSide = estPx > 0 ? static_cast<uint32_t>(estPx) + 16u : 128u;
        size_t estBytes = static_cast<size_t>(estSide) * static_cast<size_t>(estSide);
        if (estBytes > maxUsableBytes) {
            estBytes = maxUsableBytes;
        }
        if (estBytes > m_scratchPixels.Size()) {
            (void)ResizeBytes(m_scratchPixels, estBytes);
        }
    }

    RasterizedGlyphInfo info{};
    bool rasterOk = rasterizer.RasterizeGlyph(req, m_scratchPixels.AsSpan(), info);
    if (!rasterOk && info.hostFailed && info.bitmapWidth > 0 && info.bitmapHeight > 0 &&
        (allowStrips || static_cast<uint32_t>(info.bitmapWidth) <= usableWidth) &&
        static_cast<uint32_t>(info.bitmapHeight) <= usableHeight) {
        const uint64_t requiredBytes64 =
            static_cast<uint64_t>(info.bitmapWidth) * static_cast<uint64_t>(info.bitmapHeight);
        if (requiredBytes64 > m_scratchPixels.Size() && requiredBytes64 <= maxUsableBytes &&
            ResizeBytes(m_scratchPixels, static_cast<size_t>(requiredBytes64))) {
            info = RasterizedGlyphInfo{};
            rasterOk = rasterizer.RasterizeGlyph(req, m_scratchPixels.AsSpan(), info);
        }
    }
    // Unsupported or ignored spacing cannot publish a false cache hit.
    if (rasterOk && (info.appliedLetterSpacingPx != letterSpacingPx ||
                     (letterSpacingPx && !info.isWhitespace && info.advancePx <= 0))) {
        info.hostFailed = true;
    }
    const bool invalidBitmap = !info.isWhitespace &&
        (info.bitmapWidth <= 0 || info.bitmapHeight <= 0 ||
         static_cast<uint64_t>(info.bitmapWidth) * static_cast<uint64_t>(info.bitmapHeight) > m_scratchPixels.Size());
    if (!rasterOk || !info.found || info.hostFailed || invalidBitmap) {
        if (info.hostFailed || (rasterOk && invalidBitmap)) {
            ++m_stats.hostRasterizeFailureCount;
        } else {
            ++m_stats.missingCodepointCount;
        }
        ++m_stats.placeholderFallbackCount;
        m_pages[0].lastUsedFrame = m_currentFrame;
        if (pinForDraw) m_pages[0].pinnedInFrame = true;
        return MakePlaceholderEntry(key, key.pixelSize, scale);
    }

    AtlasGlyphEntry entry;
    entry.key = key;
    entry.advancePx = info.advancePx;
    entry.bitmapWidth = info.bitmapWidth;
    entry.bitmapHeight = info.bitmapHeight;
    entry.bearingX = info.bearingX;
    entry.bearingY = info.bearingY;
    entry.actualFontId = info.actualFontId;
    entry.actualScale = info.actualScale;
    entry.isPlaceholder = false;
    entry.isWhitespace = info.isWhitespace;

    // Keep whitespace in a bounded prefix. Both eviction and explicit
    // invalidation compact the list in order. Only a whitespace miss needs
    // this search, so normal glyphs and repeated measurements pay no scan.
    size_t whitespaceCount = 0u;
    if (info.isWhitespace) {
        size_t end = m_liveKeys.Size() < kInitialGlyphKeys ? m_liveKeys.Size() : kInitialGlyphKeys;
        while (whitespaceCount < end) {
            const size_t mid = (whitespaceCount + end) / 2u;
            const auto* candidate = m_glyphMap.Find(m_liveKeys.Data()[mid]);
            if (candidate && candidate->isWhitespace) {
                whitespaceCount = mid + 1u;
            } else {
                end = mid;
            }
        }
    }
    const bool replaceWhitespace = whitespaceCount == kInitialGlyphKeys;
    if ((!replaceWhitespace && m_liveKeys.Size() == m_liveKeys.Capacity() &&
         !m_liveKeys.Reserve(m_liveKeys.Size() * 2u)) ||
        !m_glyphMap.Reserve(m_liveKeys.Size() + 1u)) {
        ++m_stats.atlasFullCount;
        ++m_stats.placeholderFallbackCount;
        if (pinForDraw) m_pages[0].pinnedInFrame = true;
        return MakePlaceholderEntry(key, key.pixelSize, scale);
    }

    if (info.isWhitespace) {
        entry.pageIndex = 0u;
        entry.pageGeneration = m_pages[0].pageGeneration;
        entry.uploadComplete = true;
        if (m_glyphMap.TryInsert(key, entry) == FlatHashMap<GlyphKey, AtlasGlyphEntry>::MapStatus::Ok) {
            // Publish first so allocation failure never discards a cached
            // advance. A full prefix replaces one slot without shifting keys.
            if (replaceWhitespace) {
                GlyphKey& victim = m_liveKeys.Data()[HashKey(key) % kInitialGlyphKeys];
                (void)m_glyphMap.TryRemove(victim);
                victim = key;
            } else if (whitespaceCount < m_liveKeys.Size()) {
                const GlyphKey displaced = m_liveKeys.Data()[whitespaceCount];
                (void)m_liveKeys.TryPushBack(displaced);
                m_liveKeys.Data()[whitespaceCount] = key;
            } else {
                (void)m_liveKeys.TryPushBack(key);
            }
            ++m_stats.glyphsRasterized;
            m_stats.liveGlyphCount = static_cast<uint32_t>(m_liveKeys.Size());
            if (m_stats.liveGlyphCount > m_stats.peakGlyphCount) {
                m_stats.peakGlyphCount = m_stats.liveGlyphCount;
            }
        }
        return entry;
    }

    const uint32_t sourceWidth = static_cast<uint32_t>(info.bitmapWidth);
    const uint32_t sourceHeight = static_cast<uint32_t>(info.bitmapHeight);
    const uint32_t strip = allowStrips ? RunStripWidth(sourceWidth) : sourceWidth;
    const uint32_t count = 1u + (sourceWidth - 1u) / strip;
    const uint32_t w = count == 1u ? sourceWidth : strip + 2u;
    const uint64_t packedHeight = static_cast<uint64_t>(sourceHeight) * count +
                                  static_cast<uint64_t>(m_config.paddingPx) * (count - 1u);
    if (w > usableWidth || packedHeight > usableHeight) {
        // Even an empty page cannot hold this glyph. Do not evict a good page.
        ++m_stats.atlasFullCount;
        ++m_stats.placeholderFallbackCount;
        if (pinForDraw) m_pages[0].pinnedInFrame = true;
        return MakePlaceholderEntry(key, key.pixelSize, scale);
    }
    const uint32_t h = static_cast<uint32_t>(packedHeight);
    uint32_t targetPage = UINT32_MAX;
    uint32_t packedX = 0u;
    uint32_t packedY = 0u;

    // 1. Try existing active pages.
    for (uint32_t p = 0; p < m_config.maxPages; ++p) {
        if (m_pages[p].active && TryPackInPage(m_pages[p], w, h, packedX, packedY)) {
            targetPage = p;
            break;
        }
    }

    // 2. Allocate an inactive page if available.
    if (targetPage == UINT32_MAX) {
        for (uint32_t p = 0; p < m_config.maxPages; ++p) {
            if (!m_pages[p].active) {
                Page& newPage = m_pages[p];
                newPage.active = true;
                newPage.lastUsedFrame = m_currentFrame;
                ResetPageLayout(newPage, false);
                if (m_device != nullptr && CreatePageTexture(newPage).IsErr()) {
                    newPage.active = false;
                    newPage.lastUsedFrame = 0u;
                    break;
                }
                ++m_stats.activePageCount;
                if (TryPackInPage(newPage, w, h, packedX, packedY)) {
                    targetPage = p;
                }
                break;
            }
        }
    }

    // 3. Evict an idle, non-in-flight LRU page if all pages are active and full.
    if (targetPage == UINT32_MAX) {
        bool blockedByInFlight = false;
        int32_t evictIdx = FindEvictablePage(w, h, blockedByInFlight);
        // A layout pass can precede the renderer's normal fence poll. Collect
        // completed work once per atlas frame, never wait or assume completion.
        if (evictIdx < 0 && blockedByInFlight && !m_polledForEviction) {
            m_polledForEviction = true;
            m_device->Poll();
            if (!m_device->IsLost() && m_device->GetEpoch() == m_deviceEpoch) {
                evictIdx = FindEvictablePage(w, h, blockedByInFlight);
            } else {
                blockedByInFlight = false;
            }
        }
        if (evictIdx >= 0) {
            const uint32_t p = static_cast<uint32_t>(evictIdx);
            EvictPage(p);
            if (outPageEvicted != nullptr) {
                *outPageEvicted = true;
            }
            if (TryPackInPage(m_pages[p], w, h, packedX, packedY)) {
                targetPage = p;
            }
        } else {
            // Check whether eviction was blocked specifically by an in-flight GPU submission.
            bool blockedByReader = false;
            for (uint32_t p = 0; p < m_config.maxPages; ++p) {
                if (m_pages[p].pendingReaders != 0u) {
                    blockedByReader = true;
                }
            }
            if (blockedByReader) {
                ++m_stats.readerEvictionBlockedCount;
            }
            if (blockedByInFlight) {
                ++m_stats.inFlightEvictionBlockedCount;
            }
        }
    }

    if (targetPage == UINT32_MAX) {
        ++m_stats.atlasFullCount;
        ++m_stats.placeholderFallbackCount;
        m_pages[0].lastUsedFrame = m_currentFrame;
        if (pinForDraw) m_pages[0].pinnedInFrame = true;
        return MakePlaceholderEntry(key, key.pixelSize, scale);
    }

    Page& page = m_pages[targetPage];
    const size_t pixelCount = static_cast<size_t>(sourceWidth) * sourceHeight;
    BlitGlyphToPage(page, packedX, packedY, w, h, Span<const uint8_t>(m_scratchPixels.Data(), pixelCount), sourceWidth);
    page.lastUsedFrame = m_currentFrame;
    if (pinForDraw) page.pinnedInFrame = true;
    ++page.glyphCount;

    entry.pageIndex = targetPage;
    entry.pageGeneration = page.pageGeneration;
    entry.atlasX = packedX;
    entry.atlasY = packedY;
    entry.uploadComplete = false;

    if (m_glyphMap.TryInsert(key, entry) == FlatHashMap<GlyphKey, AtlasGlyphEntry>::MapStatus::Ok) {
        (void)m_liveKeys.TryPushBack(key);
        ++m_stats.glyphsRasterized;
        m_stats.liveGlyphCount = static_cast<uint32_t>(m_liveKeys.Size());
        if (m_stats.liveGlyphCount > m_stats.peakGlyphCount) {
            m_stats.peakGlyphCount = m_stats.liveGlyphCount;
        }
    }
    return entry;
}

void DynamicGlyphAtlas::ForgetKeysOnFontVersionWrap() noexcept {
    // The next 8-bit version may already exist in the lookup. Forget only
    // lookups. Recorded meshes still own their rectangles, pins and fences.
    m_glyphMap.Clear();
    m_liveKeys.Clear();
    m_stats.liveGlyphCount = 0u;
    m_colorGlyphMap.Clear();
    m_liveColorKeys.Clear();
    m_stats.liveColorGlyphCount = 0u;
    ++m_stats.atlasVersion;
}

uint32_t DynamicGlyphAtlas::InvalidateCodepoint(uint32_t codepoint) noexcept {
    if (!m_initialized) {
        return 0u;
    }
    uint32_t removed = 0u;
    size_t writeIdx = 0u;
    for (size_t i = 0; i < m_liveKeys.Size(); ++i) {
        const GlyphKey k = m_liveKeys.Data()[i];
        if (k.codepoint == codepoint) {
            (void)m_glyphMap.TryRemove(k);
            ++removed;
        } else {
            m_liveKeys.Data()[writeIdx++] = k;
        }
    }
    while (m_liveKeys.Size() > writeIdx) {
        m_liveKeys.PopBack();
    }
    m_stats.liveGlyphCount = static_cast<uint32_t>(m_liveKeys.Size());

    size_t colorWriteIdx = 0u;
    for (size_t i = 0; i < m_liveColorKeys.Size(); ++i) {
        const GlyphKey k = m_liveColorKeys.Data()[i];
        if (k.codepoint == codepoint) {
            (void)m_colorGlyphMap.TryRemove(k);
            ++removed;
        } else {
            m_liveColorKeys.Data()[colorWriteIdx++] = k;
        }
    }
    while (m_liveColorKeys.Size() > colorWriteIdx) {
        m_liveColorKeys.PopBack();
    }
    m_stats.liveColorGlyphCount = static_cast<uint32_t>(m_liveColorKeys.Size());

    if (removed > 0u) {
        ++m_stats.atlasVersion;
    }
    return removed;
}

Result<uint32_t> DynamicGlyphAtlas::FlushDirtyUploads(rhi::SubmissionToken* outToken) noexcept {
    if (outToken != nullptr) {
        *outToken = {};
    }
    m_stats.lastDirtyUploadBytes = 0u;
    if (!m_initialized) {
        return Result<uint32_t>::Failure(MakeAtlasError(ErrorCode::InvalidState, "atlas not initialized", 1));
    }
    m_lastFlushedRects.Clear();
    m_lastFlushedColorRects.Clear();
    uint32_t uploadedPages = 0u;
    uint32_t uploadedColorPages = 0u;
    uint64_t totalDirtyBytes = 0u;
    uint64_t totalColorDirtyBytes = 0u;

    for (uint32_t p = 0; p < m_config.maxPages; ++p) {
        Page& page = m_pages[p];
        if (!page.active || !page.dirty) {
            continue;
        }
        if (page.dirtyMaxX <= page.dirtyMinX || page.dirtyMaxY <= page.dirtyMinY) {
            page.dirty = false;
            continue;
        }
        const uint32_t rectW = page.dirtyMaxX - page.dirtyMinX;
        const uint32_t rectH = page.dirtyMaxY - page.dirtyMinY;
        const AtlasDirtyRect rect{p, page.dirtyMinX, page.dirtyMinY, rectW, rectH};
        (void)m_lastFlushedRects.TryPushBack(rect);
        totalDirtyBytes += static_cast<uint64_t>(rectW) * static_cast<uint64_t>(rectH);
        ++uploadedPages;
    }

    auto failUpload = [&](const Error& err) noexcept -> Result<uint32_t> {
        m_lastFlushedRects.Clear();
        m_lastFlushedColorRects.Clear();
        return Result<uint32_t>::Failure(err);
    };

    for (uint32_t p = 0; p < m_config.colorMaxPages; ++p) {
        ColorPage& page = m_colorPages[p];
        if (!page.active || !page.dirty) {
            continue;
        }
        if (page.dirtyMaxX <= page.dirtyMinX || page.dirtyMaxY <= page.dirtyMinY) {
            page.dirty = false;
            continue;
        }
        if (m_lastFlushedColorRects.Capacity() < m_config.colorMaxPages &&
            !m_lastFlushedColorRects.Reserve(m_config.colorMaxPages)) {
            return failUpload(MakeAtlasError(ErrorCode::OutOfMemory, "color dirty rect tracking allocation failed", 7));
        }
        const uint32_t rectW = page.dirtyMaxX - page.dirtyMinX;
        const uint32_t rectH = page.dirtyMaxY - page.dirtyMinY;
        const AtlasDirtyRect rect{p, page.dirtyMinX, page.dirtyMinY, rectW, rectH};
        (void)m_lastFlushedColorRects.TryPushBack(rect);
        const uint64_t colorBytes = static_cast<uint64_t>(rectW) * static_cast<uint64_t>(rectH) * 4u;
        totalColorDirtyBytes += colorBytes;
        totalDirtyBytes += colorBytes;
        ++uploadedColorPages;
        ++uploadedPages;
    }

    if (uploadedPages == 0u) {
        m_stats.lastDirtyUploadBytes = 0u;
        return Result<uint32_t>::Success(0u);
    }

    rhi::SubmissionToken submittedToken{};
    if (m_device != nullptr) {
        if (m_device->IsLost() || m_device->GetEpoch() != m_deviceEpoch) {
            return failUpload(MakeAtlasError(ErrorCode::InvalidState, "atlas upload requires device rebind", 3));
        }
        // Pack ONLY dirty sub-rectangles into staging buffer and issue CopyBufferToTexture.
        uint64_t requiredStaging = 0u;
        for (size_t i = 0; i < m_lastFlushedRects.Size(); ++i) {
            const AtlasDirtyRect& r = m_lastFlushedRects.Data()[i];
            const uint64_t bytes = static_cast<uint64_t>(r.width) * static_cast<uint64_t>(r.height);
            requiredStaging += AlignUpU64(bytes, 4u);
        }
        for (size_t i = 0; i < m_lastFlushedColorRects.Size(); ++i) {
            const AtlasDirtyRect& r = m_lastFlushedColorRects.Data()[i];
            const uint64_t bytes = static_cast<uint64_t>(r.width) * static_cast<uint64_t>(r.height) * 4u;
            requiredStaging += AlignUpU64(bytes, 4u);
        }
        requiredStaging = AlignUpU64(requiredStaging > 0u ? requiredStaging : 4u, 4u);

        ReclaimRetiredStagingBuffers();

        const bool stagingInFlight = m_stagingBuffer.IsValid() && m_stagingLastUploadToken.IsValid() &&
                                     m_stagingLastUploadToken.epoch == m_deviceEpoch &&
                                     !m_device->IsComplete(m_stagingLastUploadToken);
        if (!m_stagingBuffer.IsValid() || m_stagingCapacity < requiredStaging || stagingInFlight) {
            if (m_stagingBuffer.IsValid()) {
                if (stagingInFlight) {
                    if (!m_retiredStaging.TryPushBack(
                            RetiredStagingBuffer{m_stagingBuffer, m_stagingLastUploadToken})) {
                        return failUpload(
                            MakeAtlasError(ErrorCode::OutOfMemory, "retired staging queue exhausted", 5));
                    }
                } else {
                    (void)m_device->DestroyBuffer(m_stagingBuffer);
                }
                m_stagingBuffer = rhi::BufferHandle{};
                m_stagingCapacity = 0u;
                m_stagingLastUploadToken = rhi::SubmissionToken{};
            }
            rhi::BufferDesc bdesc;
            bdesc.label = NOVA_ATLAS_LABEL("UI.GlyphAtlasStaging");
            bdesc.usage = rhi::BufferUsage::CopySrc | rhi::BufferUsage::CopyDst;
            bdesc.memory = rhi::MemoryType::CPUToGPU;
            bdesc.size = requiredStaging;
#if defined(__EMSCRIPTEN__)
            // A small first draw can be followed by a much wider dirty rect
            // after layout. Avoid growing the WebGL buffer (and its synchronous
            // allocation check) in rAF. Reserve at most one 512x512 R8 page
            // ahead of demand. The copy below still uses only the dirty bytes.
            if (m_device->GetBackendType() == rhi::BackendType::WebGL2) {
                constexpr uint64_t kMaxReserve = 512u * 512u;
                const uint64_t pageBytes = uint64_t(m_config.pageWidth) * m_config.pageHeight;
                const uint64_t reserve = pageBytes < kMaxReserve ? AlignUpU64(pageBytes, 4u) : kMaxReserve;
                if (bdesc.size < reserve) {
                    bdesc.size = reserve;
                }
            }
#endif
            const Result<rhi::BufferHandle> created = m_device->CreateBuffer(bdesc);
            if (created.IsErr()) {
                return failUpload(created.GetError());
            }
            m_stagingBuffer = created.Value();
            m_stagingCapacity = bdesc.size;
        }

        rhi::CommandEncoder encoder;
        rhi::CommandEncoderDescriptor encDesc;
        encDesc.label = NOVA_ATLAS_LABEL("UI.GlyphAtlasUpload");
        const Result<void> encInit = encoder.Initialize(*m_device, m_allocator, encDesc);
        if (encInit.IsErr()) {
            return failUpload(encInit.GetError());
        }

        Array<uint8_t> rowPack(m_allocator);
        uint64_t stagingOffset = 0u;
        for (size_t i = 0; i < m_lastFlushedRects.Size(); ++i) {
            const AtlasDirtyRect& r = m_lastFlushedRects.Data()[i];
            Page& page = m_pages[r.pageIndex];
            if (!page.rhiTexture.IsValid()) {
                const Result<void> texRes = CreatePageTexture(page);
                if (texRes.IsErr()) {
                    return failUpload(texRes.GetError());
                }
            }
            const size_t rectBytes = static_cast<size_t>(r.width) * static_cast<size_t>(r.height);
            const uint8_t* pixels = page.pixelsR8.Data() + static_cast<size_t>(r.y) * m_config.pageWidth + r.x;
            // A page refill already has the required stride. Small dirty rectangles
            // can borrow the idle glyph raster scratch for this synchronous write.
            if (r.width != m_config.pageWidth && r.height > 1u) {
                uint8_t* packed = m_scratchPixels.Data();
                if (rectBytes > m_scratchPixels.Size()) {
                    if (!ResizeBytes(rowPack, rectBytes)) {
                        return failUpload(
                            MakeAtlasError(ErrorCode::OutOfMemory, "dirty rect pack allocation failed", 2));
                    }
                    packed = rowPack.Data();
                }
                for (size_t row = 0; row < r.height; ++row) {
                    memcpy(packed + row * r.width, pixels + row * m_config.pageWidth, r.width);
                }
                pixels = packed;
            }
            const Result<void> writeRes =
                m_device->WriteBuffer(m_stagingBuffer, stagingOffset, Span<const uint8_t>(pixels, rectBytes));
            if (writeRes.IsErr()) {
                return failUpload(writeRes.GetError());
            }

            rhi::BufferTextureCopy copy;
            copy.buffer = m_stagingBuffer;
            copy.bufferOffset = stagingOffset;
            copy.bytesPerRow = r.width;
            copy.rowsPerImage = r.height;
            copy.texture = page.rhiTexture;
            copy.mipLevel = 0u;
            copy.arrayLayer = 0u;
            copy.origin = rhi::Origin3D{r.x, r.y, 0u};
            copy.extent = rhi::Extent3D{r.width, r.height, 1u};
            const Result<void> copyRes = encoder.CopyBufferToTexture(copy);
            if (copyRes.IsErr()) {
                return failUpload(copyRes.GetError());
            }
            stagingOffset += AlignUpU64(static_cast<uint64_t>(rectBytes), 4u);
        }

        for (size_t i = 0; i < m_lastFlushedColorRects.Size(); ++i) {
            const AtlasDirtyRect& r = m_lastFlushedColorRects.Data()[i];
            ColorPage& page = m_colorPages[r.pageIndex];
            if (!page.rhiTexture.IsValid()) {
                const Result<void> texRes = CreateColorPageTexture(page);
                if (texRes.IsErr()) {
                    return failUpload(texRes.GetError());
                }
            }
            const size_t rowBytes = static_cast<size_t>(r.width) * 4u;
            const size_t rectBytes = rowBytes * static_cast<size_t>(r.height);
            const size_t pageStride = static_cast<size_t>(m_config.colorPageWidth) * 4u;
            const uint8_t* pixels = page.pixelsRgba8.Data() + static_cast<size_t>(r.y) * pageStride +
                                    static_cast<size_t>(r.x) * 4u;
            if (r.width != m_config.colorPageWidth && r.height > 1u) {
                uint8_t* packed = m_colorScratchPixels.Data();
                if (rectBytes > m_colorScratchPixels.Size()) {
                    if (!ResizeBytes(rowPack, rectBytes)) {
                        return failUpload(
                            MakeAtlasError(ErrorCode::OutOfMemory, "color dirty rect pack allocation failed", 8));
                    }
                    packed = rowPack.Data();
                }
                for (size_t row = 0; row < r.height; ++row) {
                    memcpy(packed + row * rowBytes, pixels + row * pageStride, rowBytes);
                }
                pixels = packed;
            }
            const Result<void> writeRes =
                m_device->WriteBuffer(m_stagingBuffer, stagingOffset, Span<const uint8_t>(pixels, rectBytes));
            if (writeRes.IsErr()) {
                return failUpload(writeRes.GetError());
            }

            rhi::BufferTextureCopy copy;
            copy.buffer = m_stagingBuffer;
            copy.bufferOffset = stagingOffset;
            copy.bytesPerRow = static_cast<uint32_t>(rowBytes);
            copy.rowsPerImage = r.height;
            copy.texture = page.rhiTexture;
            copy.mipLevel = 0u;
            copy.arrayLayer = 0u;
            copy.origin = rhi::Origin3D{r.x, r.y, 0u};
            copy.extent = rhi::Extent3D{r.width, r.height, 1u};
            const Result<void> copyRes = encoder.CopyBufferToTexture(copy);
            if (copyRes.IsErr()) {
                return failUpload(copyRes.GetError());
            }
            stagingOffset += AlignUpU64(static_cast<uint64_t>(rectBytes), 4u);
        }

        const Result<rhi::CommandBuffer> cmdBuf = encoder.Finish();
        if (cmdBuf.IsErr()) {
            return failUpload(cmdBuf.GetError());
        }
        const Result<rhi::SubmissionToken> submitRes = m_device->Submit(cmdBuf.Value());
        if (submitRes.IsErr()) {
            return failUpload(submitRes.GetError());
        }
        submittedToken = submitRes.Value();
        if (!submittedToken.IsValid() || submittedToken.epoch != m_deviceEpoch) {
            return failUpload(MakeAtlasError(ErrorCode::InvalidState, "atlas upload returned invalid token", 4));
        }
        m_stagingLastUploadToken = submittedToken;
    }

    for (size_t i = 0; i < m_lastFlushedRects.Size(); ++i) {
        Page& page = m_pages[m_lastFlushedRects.Data()[i].pageIndex];
        page.dirty = false;
        page.dirtyMinX = m_config.pageWidth;
        page.dirtyMinY = m_config.pageHeight;
        page.dirtyMaxX = 0u;
        page.dirtyMaxY = 0u;
        if (submittedToken.IsValid()) {
            page.lastUploadToken = submittedToken;
        }
    }
    for (size_t i = 0; i < m_lastFlushedColorRects.Size(); ++i) {
        ColorPage& page = m_colorPages[m_lastFlushedColorRects.Data()[i].pageIndex];
        page.dirty = false;
        page.dirtyMinX = m_config.colorPageWidth;
        page.dirtyMinY = m_config.colorPageHeight;
        page.dirtyMaxX = 0u;
        page.dirtyMaxY = 0u;
        if (submittedToken.IsValid()) {
            page.lastUploadToken = submittedToken;
        }
    }

    ++m_stats.dirtyUploadCount;
    m_stats.dirtyUploadBytes += totalDirtyBytes;
    m_stats.lastDirtyUploadBytes = totalDirtyBytes;
    if (uploadedColorPages > 0u) {
        ++m_stats.colorDirtyUploadCount;
        m_stats.colorDirtyUploadBytes += totalColorDirtyBytes;
    }
    if (outToken != nullptr) {
        *outToken = submittedToken;
    }
    return Result<uint32_t>::Success(uploadedPages);
}

AtlasPageInfo DynamicGlyphAtlas::GetPageInfo(uint32_t pageIndex) const noexcept {
    AtlasPageInfo info;
    if (!m_initialized || pageIndex >= m_config.maxPages) {
        return info;
    }
    const Page& page = m_pages[pageIndex];
    info.pageIndex = page.pageIndex;
    info.pageGeneration = page.pageGeneration;
    info.lastUsedFrame = page.lastUsedFrame;
    info.rhiTexture = page.rhiTexture;
    info.lastSubmittedToken = page.lastSubmittedToken;
    info.lastUploadToken = page.lastUploadToken;
    info.pendingReaders = page.pendingReaders;
    info.active = page.active;
    info.pinnedInFrame = page.pinnedInFrame;
    info.dirty = page.dirty;
    if (page.dirty && page.dirtyMaxX > page.dirtyMinX && page.dirtyMaxY > page.dirtyMinY) {
        info.dirtyRect = AtlasDirtyRect{
            page.pageIndex,
            page.dirtyMinX,
            page.dirtyMinY,
            page.dirtyMaxX - page.dirtyMinX,
            page.dirtyMaxY - page.dirtyMinY,
        };
    }
    info.glyphCount = page.glyphCount;
    return info;
}

Span<const uint8_t> DynamicGlyphAtlas::PagePixelsR8(uint32_t pageIndex) const noexcept {
    if (!m_initialized || pageIndex >= m_config.maxPages) {
        return Span<const uint8_t>{};
    }
    return m_pages[pageIndex].pixelsR8.AsSpan();
}

AtlasPageInfo DynamicGlyphAtlas::GetColorPageInfo(uint32_t pageIndex) const noexcept {
    AtlasPageInfo info;
    info.pixelFormat = GlyphPixelFormat::RGBA8Unorm;
    if (!m_initialized || pageIndex >= m_config.colorMaxPages) {
        return info;
    }
    const ColorPage& page = m_colorPages[pageIndex];
    info.pageIndex = page.pageIndex;
    info.pageGeneration = page.pageGeneration;
    info.lastUsedFrame = page.lastUsedFrame;
    info.rhiTexture = page.rhiTexture;
    info.lastSubmittedToken = page.lastSubmittedToken;
    info.lastUploadToken = page.lastUploadToken;
    info.pendingReaders = page.pendingReaders;
    info.active = page.active;
    info.pinnedInFrame = page.pinnedInFrame;
    info.dirty = page.dirty;
    if (page.dirty && page.dirtyMaxX > page.dirtyMinX && page.dirtyMaxY > page.dirtyMinY) {
        info.dirtyRect = AtlasDirtyRect{
            page.pageIndex,
            page.dirtyMinX,
            page.dirtyMinY,
            page.dirtyMaxX - page.dirtyMinX,
            page.dirtyMaxY - page.dirtyMinY,
        };
    }
    info.glyphCount = page.glyphCount;
    return info;
}

Span<const uint8_t> DynamicGlyphAtlas::PagePixelsRgba8(uint32_t pageIndex) const noexcept {
    if (!m_initialized || pageIndex >= m_config.colorMaxPages || !m_colorPages[pageIndex].active) {
        return Span<const uint8_t>{};
    }
    return m_colorPages[pageIndex].pixelsRgba8.AsSpan();
}

uint32_t DynamicGlyphAtlas::ColorPageGeneration(uint32_t pageIndex) const noexcept {
    if (!m_initialized || pageIndex >= m_config.colorMaxPages) {
        return 0u;
    }
    return m_colorPages[pageIndex].pageGeneration;
}

bool DynamicGlyphAtlas::HasRgbaDirtyRects(uint32_t pageIndex) const noexcept {
    if (!m_initialized || pageIndex >= m_config.maxPages || !m_pages[pageIndex].active) {
        return false;
    }
    return m_pages[pageIndex].rgbaFullPageDirty || !m_pages[pageIndex].rgbaDirtyRects.IsEmpty();
}

bool DynamicGlyphAtlas::IsRgbaFullPageDirty(uint32_t pageIndex) const noexcept {
    if (!m_initialized || pageIndex >= m_config.maxPages || !m_pages[pageIndex].active) {
        return false;
    }
    return m_pages[pageIndex].rgbaFullPageDirty;
}

Span<const AtlasDirtyRect> DynamicGlyphAtlas::RgbaDirtyRects(uint32_t pageIndex) const noexcept {
    if (!m_initialized || pageIndex >= m_config.maxPages || !m_pages[pageIndex].active) {
        return Span<const AtlasDirtyRect>{};
    }
    return m_pages[pageIndex].rgbaDirtyRects.AsSpan();
}

void DynamicGlyphAtlas::ClearRgbaDirtyRects(uint32_t pageIndex) noexcept {
    if (!m_initialized || pageIndex >= m_config.maxPages) {
        return;
    }
    m_pages[pageIndex].rgbaFullPageDirty = false;
    m_pages[pageIndex].rgbaDirtyRects.Clear();
}

void DynamicGlyphAtlas::MarkRgbaFullPageDirty(uint32_t pageIndex) noexcept {
    if (!m_initialized || pageIndex >= m_config.maxPages || !m_pages[pageIndex].active) {
        return;
    }
    m_pages[pageIndex].rgbaFullPageDirty = true;
    m_pages[pageIndex].rgbaDirtyRects.Clear();
}

uint32_t DynamicGlyphAtlas::PageGeneration(uint32_t pageIndex) const noexcept {
    if (!m_initialized || pageIndex >= m_config.maxPages) {
        return 0u;
    }
    return m_pages[pageIndex].pageGeneration;
}

Result<rhi::TextureHandle> DynamicGlyphAtlas::AllocatePageTexture(rhi::IDevice& device) const noexcept {
    rhi::TextureDesc desc;
    desc.label = NOVA_ATLAS_LABEL("UI.GlyphAtlasPage");
    desc.dimension = rhi::TextureDimension::Dim2D;
    desc.format = rhi::Format::R8Unorm;
    desc.extent = rhi::Extent3D{m_config.pageWidth, m_config.pageHeight, 1u};
    desc.mipLevels = 1u;
    desc.arrayLayers = 1u;
    desc.sampleCount = 1u;
    desc.usage = rhi::TextureUsage::Sampled | rhi::TextureUsage::CopyDst;
    return device.CreateTexture(desc);
}

Result<rhi::TextureHandle> DynamicGlyphAtlas::AllocateColorPageTexture(rhi::IDevice& device) const noexcept {
    rhi::TextureDesc desc;
    desc.label = NOVA_ATLAS_LABEL("UI.GlyphAtlasColorPage");
    desc.dimension = rhi::TextureDimension::Dim2D;
    desc.format = rhi::Format::RGBA8Unorm;
    desc.extent = rhi::Extent3D{m_config.colorPageWidth, m_config.colorPageHeight, 1u};
    desc.mipLevels = 1u;
    desc.arrayLayers = 1u;
    desc.sampleCount = 1u;
    desc.usage = rhi::TextureUsage::Sampled | rhi::TextureUsage::CopyDst;
    return device.CreateTexture(desc);
}

Result<void> DynamicGlyphAtlas::CreatePageTexture(Page& page) noexcept {
    if (m_device == nullptr) {
        return Result<void>::Success();
    }
    const auto created = AllocatePageTexture(*m_device);
    if (created.IsErr()) {
        return Result<void>::Failure(created.GetError());
    }
    page.rhiTexture = created.Value();
    return Result<void>::Success();
}

Result<void> DynamicGlyphAtlas::CreateColorPageTexture(ColorPage& page) noexcept {
    if (m_device == nullptr) {
        return Result<void>::Success();
    }
    const auto created = AllocateColorPageTexture(*m_device);
    if (created.IsErr()) {
        return Result<void>::Failure(created.GetError());
    }
    page.rhiTexture = created.Value();
    return Result<void>::Success();
}

void DynamicGlyphAtlas::DestroyPageTexture(Page& page) noexcept {
    if (m_device != nullptr && page.rhiTexture.IsValid() && !m_device->IsLost()) {
        (void)m_device->DestroyTexture(page.rhiTexture);
    }
    page.rhiTexture = rhi::TextureHandle{};
}

void DynamicGlyphAtlas::DestroyColorPageTexture(ColorPage& page) noexcept {
    if (m_device != nullptr && page.rhiTexture.IsValid() && !m_device->IsLost()) {
        (void)m_device->DestroyTexture(page.rhiTexture);
    }
    page.rhiTexture = rhi::TextureHandle{};
}

void DynamicGlyphAtlas::ResetPageLayout(Page& page, bool reservePlaceholder) noexcept {
    page.shelves.Clear();
    page.glyphCount = 0u;
    page.nextShelfY = m_config.paddingPx;
    page.dirty = false;
    page.dirtyMinX = m_config.pageWidth;
    page.dirtyMinY = m_config.pageHeight;
    page.dirtyMaxX = 0u;
    page.dirtyMaxY = 0u;
    page.rgbaFullPageDirty = false;
    page.rgbaDirtyRects.Clear();
    if (!page.pixelsR8.IsEmpty()) {
        memset(page.pixelsR8.Data(), 0, page.pixelsR8.Size());
    }
    if (reservePlaceholder) {
        m_placeholderX = m_config.paddingPx;
        m_placeholderY = m_config.paddingPx;
        m_placeholderW = 14u;
        m_placeholderH = 14u;
        Shelf reserved;
        reserved.y = m_config.paddingPx;
        reserved.height = m_placeholderH;
        reserved.cursorX = m_placeholderX + m_placeholderW + m_config.paddingPx;
        (void)page.shelves.TryPushBack(reserved);
        page.nextShelfY = m_placeholderY + m_placeholderH + m_config.paddingPx;
    }
}

void DynamicGlyphAtlas::WritePlaceholderIntoPage0() noexcept {
    // Preserve the glyph in m_scratchPixels when page zero is being reused.
    uint8_t tofu[14u * 14u]{};
    FillDeterministicGlyphR8(0xFFFDu, static_cast<int32_t>(m_placeholderW), static_cast<int32_t>(m_placeholderH), true,
                             Span<uint8_t>(tofu, sizeof(tofu)));
    BlitGlyphToPage(m_pages[0], m_placeholderX, m_placeholderY, m_placeholderW, m_placeholderH,
                    Span<const uint8_t>(tofu, sizeof(tofu)), m_placeholderW);
}

bool DynamicGlyphAtlas::TryPackInPage(Page& page, uint32_t width, uint32_t height, uint32_t& outX,
                                      uint32_t& outY) noexcept {
    const uint32_t pad = m_config.paddingPx;
    const uint32_t twoPad = pad * 2u;
    if (width == 0u || height == 0u || twoPad >= m_config.pageWidth || twoPad >= m_config.pageHeight ||
        width > m_config.pageWidth - twoPad || height > m_config.pageHeight - twoPad) {
        return false;
    }

    // Best-fit shelf selection (Shelf-Skyline heuristic).
    int32_t bestShelf = -1;
    uint32_t bestWaste = UINT32_MAX;
    for (size_t i = 0; i < page.shelves.Size(); ++i) {
        const Shelf& s = page.shelves.Data()[i];
        if (height <= s.height && s.cursorX <= m_config.pageWidth - pad &&
            width <= m_config.pageWidth - pad - s.cursorX) {
            const uint32_t waste = s.height - height;
            if (waste < bestWaste) {
                bestWaste = waste;
                bestShelf = static_cast<int32_t>(i);
                if (waste == 0u) {
                    break;
                }
            }
        }
    }

    if (bestShelf >= 0) {
        Shelf& s = page.shelves.Data()[static_cast<size_t>(bestShelf)];
        outX = s.cursorX;
        outY = s.y;
        s.cursorX += width + pad;
        return true;
    }

    // Open a new shelf below existing skyline.
    if (page.shelves.Size() >= kMaxShelvesPerPage) {
        return false;
    }
    if (page.nextShelfY > m_config.pageHeight - pad || height > m_config.pageHeight - pad - page.nextShelfY) {
        return false;
    }
    Shelf created;
    created.y = page.nextShelfY;
    created.height = height;
    created.cursorX = pad + width + pad;
    if (!page.shelves.TryPushBack(created)) {
        return false;
    }
    outX = pad;
    outY = created.y;
    page.nextShelfY = created.y + height + pad;
    return true;
}

void DynamicGlyphAtlas::RecordRgbaDirtyRect(Page& page, uint32_t minX, uint32_t minY, uint32_t maxX,
                                            uint32_t maxY) noexcept {
    if (page.rgbaFullPageDirty || maxX <= minX || maxY <= minY) {
        return;
    }
    const uint64_t pad = m_config.paddingPx;
    const uint32_t newW = maxX - minX;
    const uint32_t newH = maxY - minY;
    const uint64_t newArea = static_cast<uint64_t>(newW) * static_cast<uint64_t>(newH);

    // Coalesce glyphs packed on the same shelf / adjacent strip to keep upload count low without inflating area.
    for (size_t i = 0u; i < page.rgbaDirtyRects.Size(); ++i) {
        AtlasDirtyRect& r = page.rgbaDirtyRects.Data()[i];
        const uint32_t rMaxX = r.x + r.width;
        const uint32_t rMaxY = r.y + r.height;
        const uint32_t uMinX = minX < r.x ? minX : r.x;
        const uint32_t uMinY = minY < r.y ? minY : r.y;
        const uint32_t uMaxX = maxX > rMaxX ? maxX : rMaxX;
        const uint32_t uMaxY = maxY > rMaxY ? maxY : rMaxY;
        const uint64_t unionArea = static_cast<uint64_t>(uMaxX - uMinX) * static_cast<uint64_t>(uMaxY - uMinY);
        const uint64_t sumArea = static_cast<uint64_t>(r.width) * static_cast<uint64_t>(r.height) + newArea;
        const bool sameBand = (static_cast<uint64_t>(minY) <= static_cast<uint64_t>(rMaxY) + pad &&
                               static_cast<uint64_t>(maxY) + pad >= static_cast<uint64_t>(r.y));
        const bool horizClose = (static_cast<uint64_t>(minX) <= static_cast<uint64_t>(rMaxX) + pad * 2u &&
                                 static_cast<uint64_t>(maxX) + pad * 2u >= static_cast<uint64_t>(r.x));
        if ((sameBand && horizClose) && unionArea <= sumArea + (sumArea >> 2u) + 64u) {
            r.x = uMinX;
            r.y = uMinY;
            r.width = uMaxX - uMinX;
            r.height = uMaxY - uMinY;
            return;
        }
    }

    if (page.rgbaDirtyRects.Size() < kMaxRgbaDirtyRectsPerPage) {
        if (page.rgbaDirtyRects.TryPushBack(AtlasDirtyRect{page.pageIndex, minX, minY, newW, newH})) {
            return;
        }
    }

    if (page.rgbaDirtyRects.IsEmpty()) {
        page.rgbaFullPageDirty = true;
        return;
    }

    // Rect list full: merge into the existing rect that minimizes extra area growth.
    size_t bestIdx = 0u;
    uint64_t bestExtra = UINT64_MAX;
    for (size_t i = 0u; i < page.rgbaDirtyRects.Size(); ++i) {
        const AtlasDirtyRect& r = page.rgbaDirtyRects.Data()[i];
        const uint32_t rMaxX = r.x + r.width;
        const uint32_t rMaxY = r.y + r.height;
        const uint32_t uMinX = minX < r.x ? minX : r.x;
        const uint32_t uMinY = minY < r.y ? minY : r.y;
        const uint32_t uMaxX = maxX > rMaxX ? maxX : rMaxX;
        const uint32_t uMaxY = maxY > rMaxY ? maxY : rMaxY;
        const uint64_t unionArea = static_cast<uint64_t>(uMaxX - uMinX) * static_cast<uint64_t>(uMaxY - uMinY);
        const uint64_t oldArea = static_cast<uint64_t>(r.width) * static_cast<uint64_t>(r.height);
        const uint64_t extra = unionArea > oldArea ? (unionArea - oldArea) : 0u;
        if (extra < bestExtra) {
            bestExtra = extra;
            bestIdx = i;
        }
    }
    AtlasDirtyRect& target = page.rgbaDirtyRects.Data()[bestIdx];
    const uint32_t rMaxX = target.x + target.width;
    const uint32_t rMaxY = target.y + target.height;
    const uint32_t uMinX = minX < target.x ? minX : target.x;
    const uint32_t uMinY = minY < target.y ? minY : target.y;
    const uint32_t uMaxX = maxX > rMaxX ? maxX : rMaxX;
    const uint32_t uMaxY = maxY > rMaxY ? maxY : rMaxY;
    target.x = uMinX;
    target.y = uMinY;
    target.width = uMaxX - uMinX;
    target.height = uMaxY - uMinY;
}

void DynamicGlyphAtlas::BlitGlyphToPage(Page& page, uint32_t dstX, uint32_t dstY, uint32_t width, uint32_t height,
                                        Span<const uint8_t> srcR8, uint32_t sourceWidth) noexcept {
    if (dstX >= m_config.pageWidth || dstY >= m_config.pageHeight || width > m_config.pageWidth - dstX ||
        height > m_config.pageHeight - dstY) {
        return;
    }
    // Fold finished host pixels, never the source text. Each strip shares
    // one page, generation, dirty rectangle, cache key and retirement fence.
    const uint32_t strip = RunStripWidth(sourceWidth);
    const uint32_t rows = static_cast<uint32_t>(srcR8.Size() / sourceWidth);
    const uint32_t inset = strip < sourceWidth ? 1u : 0u;
    uint32_t y = dstY;
    for (uint32_t x = 0; x < sourceWidth; x += strip) {
        const uint32_t left = x > 0 ? 1u : 0u;
        const uint32_t span = sourceWidth - x > strip ? strip + 1u : sourceWidth - x;
        for (uint32_t row = 0; row < rows; ++row) {
            const size_t dstOff = static_cast<size_t>(y + row) * m_config.pageWidth + dstX + inset - left;
            const size_t srcOff = static_cast<size_t>(row) * sourceWidth + x - left;
            memcpy(page.pixelsR8.Data() + dstOff, srcR8.Data() + srcOff, span + left);
        }
        y += rows + m_config.paddingPx;
    }

    const uint32_t pad = m_config.paddingPx;
    const uint32_t minX = dstX >= pad ? (dstX - pad) : 0u;
    const uint32_t minY = dstY >= pad ? (dstY - pad) : 0u;
    const uint64_t endX64 = static_cast<uint64_t>(dstX) + static_cast<uint64_t>(width) + static_cast<uint64_t>(pad);
    const uint64_t endY64 = static_cast<uint64_t>(dstY) + static_cast<uint64_t>(height) + static_cast<uint64_t>(pad);
    const uint32_t maxX = endX64 <= m_config.pageWidth ? static_cast<uint32_t>(endX64) : m_config.pageWidth;
    const uint32_t maxY = endY64 <= m_config.pageHeight ? static_cast<uint32_t>(endY64) : m_config.pageHeight;

    RecordRgbaDirtyRect(page, minX, minY, maxX, maxY);

    if (!page.dirty) {
        page.dirty = true;
        page.dirtyMinX = minX;
        page.dirtyMinY = minY;
        page.dirtyMaxX = maxX;
        page.dirtyMaxY = maxY;
    } else {
        if (minX < page.dirtyMinX) {
            page.dirtyMinX = minX;
        }
        if (minY < page.dirtyMinY) {
            page.dirtyMinY = minY;
        }
        if (maxX > page.dirtyMaxX) {
            page.dirtyMaxX = maxX;
        }
        if (maxY > page.dirtyMaxY) {
            page.dirtyMaxY = maxY;
        }
    }
}

int32_t DynamicGlyphAtlas::FindEvictablePage(uint32_t width, uint32_t height, bool& inFlight) const noexcept {
    inFlight = false;
    int32_t bestIdx = -1;
    uint64_t oldestFrame = UINT64_MAX;
    for (uint32_t p = 0; p < m_config.maxPages; ++p) {
        const Page& page = m_pages[p];
        if (!page.active || page.pinnedInFrame || page.pendingReaders != 0u) {
            continue;
        }
        const uint64_t pad3 = static_cast<uint64_t>(m_config.paddingPx) * 3u;
        const bool fitsBelowPlaceholder =
            static_cast<uint64_t>(height) + static_cast<uint64_t>(m_placeholderH) + pad3 <= m_config.pageHeight;
        const bool fitsBesidePlaceholder =
            height <= m_placeholderH &&
            static_cast<uint64_t>(width) + static_cast<uint64_t>(m_placeholderW) + pad3 <= m_config.pageWidth;
        if (p == 0u && !fitsBelowPlaceholder && !fitsBesidePlaceholder) {
            continue;
        }
        // A fence matters only if this page could otherwise fit the glyph.
        if (IsPageInFlight(p)) {
            inFlight = true;
            continue;
        }
        // If every candidate was measured during this pass, avoid
        // repeatedly recycling slot zero while other pages keep stale rows.
        if (bestIdx < 0 || page.lastUsedFrame < oldestFrame ||
            (page.lastUsedFrame == oldestFrame &&
             page.pageGeneration < m_pages[static_cast<uint32_t>(bestIdx)].pageGeneration)) {
            oldestFrame = page.lastUsedFrame;
            bestIdx = static_cast<int32_t>(p);
        }
    }
    return bestIdx;
}

void DynamicGlyphAtlas::EvictPage(uint32_t pageIndex) noexcept {
    Page& page = m_pages[pageIndex];

    // Remove all cached glyphs belonging to the evicted page.
    size_t writeIdx = 0u;
    for (size_t i = 0; i < m_liveKeys.Size(); ++i) {
        const GlyphKey k = m_liveKeys.Data()[i];
        const AtlasGlyphEntry* entry = m_glyphMap.Find(k);
        if (entry != nullptr && !entry->isWhitespace && entry->pageIndex == pageIndex) {
            (void)m_glyphMap.TryRemove(k);
        } else {
            m_liveKeys.Data()[writeIdx++] = k;
        }
    }
    while (m_liveKeys.Size() > writeIdx) {
        m_liveKeys.PopBack();
    }
    m_stats.liveGlyphCount = static_cast<uint32_t>(m_liveKeys.Size());

    // Increment pageGeneration so stale UVs / textures are invalidated and never sample wrong glyphs.
    if (++page.pageGeneration == 0u) {
        page.pageGeneration = 1u;
    }
    page.lastSubmittedToken = {};
    page.lastUploadToken = {};
    ++m_stats.pagesEvicted;
    ++m_stats.pageGenerationBumps;
    ++m_stats.atlasVersion;

    const bool keepPlaceholder = (pageIndex == 0u);
    ResetPageLayout(page, keepPlaceholder);
    if (keepPlaceholder) {
        WritePlaceholderIntoPage0();
    }
    // Mark entire cleared page dirty so stale GPU texels are wiped on next upload.
    page.dirty = true;
    page.dirtyMinX = 0u;
    page.dirtyMinY = 0u;
    page.dirtyMaxX = m_config.pageWidth;
    page.dirtyMaxY = m_config.pageHeight;
    page.rgbaFullPageDirty = true;
    page.rgbaDirtyRects.Clear();
}

void DynamicGlyphAtlas::ResetColorPageLayout(ColorPage& page) noexcept {
    page.shelves.Clear();
    page.glyphCount = 0u;
    page.nextShelfY = m_config.paddingPx;
    page.dirty = false;
    page.dirtyMinX = m_config.colorPageWidth;
    page.dirtyMinY = m_config.colorPageHeight;
    page.dirtyMaxX = 0u;
    page.dirtyMaxY = 0u;
    if (!page.pixelsRgba8.IsEmpty()) {
        memset(page.pixelsRgba8.Data(), 0, page.pixelsRgba8.Size());
    }
}

bool DynamicGlyphAtlas::TryPackInColorPage(ColorPage& page, uint32_t width, uint32_t height, uint32_t& outX,
                                           uint32_t& outY) noexcept {
    const uint32_t pad = m_config.paddingPx;
    const uint32_t twoPad = pad * 2u;
    if (width == 0u || height == 0u || twoPad >= m_config.colorPageWidth || twoPad >= m_config.colorPageHeight ||
        width > m_config.colorPageWidth - twoPad || height > m_config.colorPageHeight - twoPad) {
        return false;
    }

    int32_t bestShelf = -1;
    uint32_t bestWaste = UINT32_MAX;
    for (size_t i = 0; i < page.shelves.Size(); ++i) {
        const Shelf& s = page.shelves.Data()[i];
        if (height <= s.height && s.cursorX <= m_config.colorPageWidth - pad &&
            width <= m_config.colorPageWidth - pad - s.cursorX) {
            const uint32_t waste = s.height - height;
            if (waste < bestWaste) {
                bestWaste = waste;
                bestShelf = static_cast<int32_t>(i);
                if (waste == 0u) {
                    break;
                }
            }
        }
    }

    if (bestShelf >= 0) {
        Shelf& s = page.shelves.Data()[static_cast<size_t>(bestShelf)];
        outX = s.cursorX;
        outY = s.y;
        s.cursorX += width + pad;
        return true;
    }

    if (page.shelves.Size() >= kMaxShelvesPerPage) {
        return false;
    }
    if (page.nextShelfY > m_config.colorPageHeight - pad || height > m_config.colorPageHeight - pad - page.nextShelfY) {
        return false;
    }
    Shelf created;
    created.y = page.nextShelfY;
    created.height = height;
    created.cursorX = pad + width + pad;
    if (!page.shelves.TryPushBack(created)) {
        return false;
    }
    outX = pad;
    outY = created.y;
    page.nextShelfY = created.y + height + pad;
    return true;
}

void DynamicGlyphAtlas::BlitColorGlyphToPage(ColorPage& page, uint32_t dstX, uint32_t dstY, uint32_t width,
                                             uint32_t height, Span<const uint8_t> srcRgba8) noexcept {
    if (dstX >= m_config.colorPageWidth || dstY >= m_config.colorPageHeight ||
        width > m_config.colorPageWidth - dstX || height > m_config.colorPageHeight - dstY) {
        return;
    }
    const size_t rowBytes = static_cast<size_t>(width) * 4u;
    if (srcRgba8.Size() < rowBytes * static_cast<size_t>(height)) {
        return;
    }
    const size_t pageStride = static_cast<size_t>(m_config.colorPageWidth) * 4u;
    for (uint32_t row = 0; row < height; ++row) {
        const size_t dstOff = static_cast<size_t>(dstY + row) * pageStride + static_cast<size_t>(dstX) * 4u;
        const size_t srcOff = static_cast<size_t>(row) * rowBytes;
        memcpy(page.pixelsRgba8.Data() + dstOff, srcRgba8.Data() + srcOff, rowBytes);
    }

    const uint32_t pad = m_config.paddingPx;
    const uint32_t minX = dstX >= pad ? (dstX - pad) : 0u;
    const uint32_t minY = dstY >= pad ? (dstY - pad) : 0u;
    const uint64_t endX64 = static_cast<uint64_t>(dstX) + static_cast<uint64_t>(width) + static_cast<uint64_t>(pad);
    const uint64_t endY64 = static_cast<uint64_t>(dstY) + static_cast<uint64_t>(height) + static_cast<uint64_t>(pad);
    const uint32_t maxX = endX64 <= m_config.colorPageWidth ? static_cast<uint32_t>(endX64) : m_config.colorPageWidth;
    const uint32_t maxY = endY64 <= m_config.colorPageHeight ? static_cast<uint32_t>(endY64) : m_config.colorPageHeight;

    if (!page.dirty) {
        page.dirty = true;
        page.dirtyMinX = minX;
        page.dirtyMinY = minY;
        page.dirtyMaxX = maxX;
        page.dirtyMaxY = maxY;
    } else {
        if (minX < page.dirtyMinX) {
            page.dirtyMinX = minX;
        }
        if (minY < page.dirtyMinY) {
            page.dirtyMinY = minY;
        }
        if (maxX > page.dirtyMaxX) {
            page.dirtyMaxX = maxX;
        }
        if (maxY > page.dirtyMaxY) {
            page.dirtyMaxY = maxY;
        }
    }
}

int32_t DynamicGlyphAtlas::FindEvictableColorPage(bool& inFlight) const noexcept {
    inFlight = false;
    int32_t bestIdx = -1;
    uint64_t oldestFrame = UINT64_MAX;
    for (uint32_t p = 0; p < m_config.colorMaxPages; ++p) {
        const ColorPage& page = m_colorPages[p];
        if (!page.active || page.pinnedInFrame || page.pendingReaders != 0u) {
            continue;
        }
        if (IsColorPageInFlight(p)) {
            inFlight = true;
            continue;
        }
        if (bestIdx < 0 || page.lastUsedFrame < oldestFrame ||
            (page.lastUsedFrame == oldestFrame &&
             page.pageGeneration < m_colorPages[static_cast<uint32_t>(bestIdx)].pageGeneration)) {
            oldestFrame = page.lastUsedFrame;
            bestIdx = static_cast<int32_t>(p);
        }
    }
    return bestIdx;
}

void DynamicGlyphAtlas::EvictColorPage(uint32_t pageIndex) noexcept {
    ColorPage& page = m_colorPages[pageIndex];

    size_t writeIdx = 0u;
    for (size_t i = 0; i < m_liveColorKeys.Size(); ++i) {
        const GlyphKey k = m_liveColorKeys.Data()[i];
        const AtlasGlyphEntry* entry = m_colorGlyphMap.Find(k);
        if (entry != nullptr && entry->pageIndex == pageIndex) {
            (void)m_colorGlyphMap.TryRemove(k);
        } else {
            m_liveColorKeys.Data()[writeIdx++] = k;
        }
    }
    while (m_liveColorKeys.Size() > writeIdx) {
        m_liveColorKeys.PopBack();
    }
    m_stats.liveColorGlyphCount = static_cast<uint32_t>(m_liveColorKeys.Size());

    if (++page.pageGeneration == 0u) {
        page.pageGeneration = 1u;
    }
    page.lastSubmittedToken = {};
    page.lastUploadToken = {};
    ++m_stats.colorPagesEvicted;
    ++m_stats.colorPageGenerationBumps;
    ++m_stats.atlasVersion;

    ResetColorPageLayout(page);
    page.dirty = true;
    page.dirtyMinX = 0u;
    page.dirtyMinY = 0u;
    page.dirtyMaxX = m_config.colorPageWidth;
    page.dirtyMaxY = m_config.colorPageHeight;
}

} // namespace nova::ui
