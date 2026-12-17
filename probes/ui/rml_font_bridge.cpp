#include "rml_font_bridge.hpp"

#include <RmlUi/Core/RenderManager.h>
#include <RmlUi/Core/StringUtilities.h>
#include <math.h>
#include <string.h>

namespace nova::ui_probe {
namespace {

constexpr int32_t kDefaultFontSizePx = 20;

int32_t ClampFontSize(int32_t sizePx) noexcept {
    if (sizePx < 8) {
        return 8;
    }
    if (sizePx > 64) {
        return 64;
    }
    return sizePx;
}

Rml::FontMetrics BuildFaceMetrics(int32_t sizePx) noexcept {
    const int32_t clamped = ClampFontSize(sizePx);
    const int32_t ascent = (clamped * 4) / 5;
    const int32_t descent = clamped - ascent;
    const int32_t lineSpacing = clamped + 4;
    Rml::FontMetrics metrics = {};
    metrics.size = clamped;
    metrics.ascent = static_cast<float>(ascent);
    metrics.descent = static_cast<float>(descent);
    metrics.line_spacing = static_cast<float>(lineSpacing);
    metrics.x_height = static_cast<float>((clamped * 11) / 20);
    metrics.underline_position = 2.0f;
    metrics.underline_thickness = 1.0f;
    return metrics;
}

bool IsUpperAscii(uint32_t cp) noexcept {
    return cp >= 'A' && cp <= 'Z';
}

bool IsAsciiPrintable(uint32_t cp) noexcept {
    return cp >= 0x20u && cp <= 0x7Eu;
}

} // namespace

NovaRmlFontEngine::NovaRmlFontEngine() {
    ResetState();
}

NovaRmlFontEngine::~NovaRmlFontEngine() {
    m_atlasTexture.Release();
}

void NovaRmlFontEngine::Initialize() {
    ResetState();
}

void NovaRmlFontEngine::Shutdown() {
    ReleaseFontResources();
}

bool NovaRmlFontEngine::LoadFontFace(
    const Rml::String& /*fileName*/,
    int /*faceIndex*/,
    bool /*fallbackFace*/,
    Rml::Style::FontWeight /*weight*/) {
    FindOrCreateFaceIndex(kDefaultFontSizePx);
    return true;
}

bool NovaRmlFontEngine::LoadFontFace(
    Rml::Span<const Rml::byte> /*data*/,
    int /*faceIndex*/,
    const Rml::String& /*family*/,
    Rml::Style::FontStyle /*style*/,
    Rml::Style::FontWeight /*weight*/,
    bool /*fallbackFace*/) {
    FindOrCreateFaceIndex(kDefaultFontSizePx);
    return true;
}

Rml::FontFaceHandle NovaRmlFontEngine::GetFontFaceHandle(
    const Rml::String& /*family*/,
    Rml::Style::FontStyle /*style*/,
    Rml::Style::FontWeight /*weight*/,
    int size) {
    const int32_t index = FindOrCreateFaceIndex(size > 0 ? size : kDefaultFontSizePx);
    if (index < 0) {
        return 0;
    }
    return static_cast<Rml::FontFaceHandle>(index + 1);
}

Rml::FontEffectsHandle NovaRmlFontEngine::PrepareFontEffects(
    Rml::FontFaceHandle /*handle*/,
    const Rml::FontEffectList& /*fontEffects*/) {
    return 0;
}

const Rml::FontMetrics& NovaRmlFontEngine::GetFontMetrics(Rml::FontFaceHandle handle) {
    FaceEntry* face = ResolveFace(handle);
    if (!face) {
        const int32_t idx = FindOrCreateFaceIndex(kDefaultFontSizePx);
        face = &m_faces[idx];
    }
    return face->metrics;
}

int NovaRmlFontEngine::GetStringWidth(
    Rml::FontFaceHandle handle,
    Rml::StringView text,
    const Rml::TextShapingContext& textShapingContext,
    Rml::Character /*priorCharacter*/) {
    FaceEntry* face = ResolveFace(handle);
    const int32_t sizePx = face ? face->sizePx : kDefaultFontSizePx;
    const int32_t letterSpacingPx = static_cast<int32_t>(textShapingContext.letter_spacing);

    const char* data = text.begin();
    const size_t len = text.size();
    size_t offset = 0;
    int32_t totalWidth = 0;

    while (offset < len) {
        uint32_t cp = 0;
        if (!DecodeNextUtf8(data, len, offset, cp)) {
            ++m_utf8DecodeErrors;
            cp = 0xFFFDu;
        }
        bool wasMissing = false;
        const GlyphEntry* glyph = EnsureGlyph(sizePx, cp, wasMissing);
        if (glyph) {
            totalWidth += glyph->advancePx + letterSpacingPx;
        }
    }
    return totalWidth > 0 ? totalWidth : 0;
}

int NovaRmlFontEngine::GenerateString(
    Rml::RenderManager& renderManager,
    Rml::FontFaceHandle faceHandle,
    Rml::FontEffectsHandle /*fontEffectsHandle*/,
    Rml::StringView text,
    Rml::Vector2f position,
    Rml::ColourbPremultiplied colour,
    float /*opacity*/,
    const Rml::TextShapingContext& textShapingContext,
    Rml::TexturedMeshList& meshList) {
    ++m_generateStringCalls;

    FaceEntry* face = ResolveFace(faceHandle);
    const int32_t sizePx = face ? face->sizePx : kDefaultFontSizePx;
    const int32_t letterSpacingPx = static_cast<int32_t>(textShapingContext.letter_spacing);

    const float originX = floorf(position.x + 0.5f);
    const float baselineY = floorf(position.y + 0.5f);

    const char* data = text.begin();
    const size_t len = text.size();
    size_t offset = 0;
    int32_t penX = 0;

    meshList.clear();
    meshList.resize(1);
    Rml::Mesh& mesh = meshList[0].mesh;

    const float invW = 1.0f / static_cast<float>(kAtlasWidth);
    const float invH = 1.0f / static_cast<float>(kAtlasHeight);

    while (offset < len) {
        uint32_t cp = 0;
        if (!DecodeNextUtf8(data, len, offset, cp)) {
            ++m_utf8DecodeErrors;
            cp = 0xFFFDu;
        }
        bool wasMissing = false;
        const GlyphEntry* glyph = EnsureGlyph(sizePx, cp, wasMissing);
        if (!glyph) {
            continue;
        }
        if (glyph->isFallback) {
            ++m_placeholderRenders;
        }

        if (glyph->bitmapWidth > 0 && glyph->bitmapHeight > 0) {
            const float x0 = originX + static_cast<float>(penX + glyph->bearingX);
            const float y0 = baselineY - static_cast<float>(glyph->bearingY);
            const float x1 = x0 + static_cast<float>(glyph->bitmapWidth);
            const float y1 = y0 + static_cast<float>(glyph->bitmapHeight);

            const float u0 = static_cast<float>(glyph->atlasX) * invW;
            const float v0 = static_cast<float>(glyph->atlasY) * invH;
            const float u1 = static_cast<float>(glyph->atlasX + glyph->bitmapWidth) * invW;
            const float v1 = static_cast<float>(glyph->atlasY + glyph->bitmapHeight) * invH;

            const int baseVertex = static_cast<int>(mesh.vertices.size());
            mesh.vertices.push_back(Rml::Vertex{Rml::Vector2f(x0, y0), colour, Rml::Vector2f(u0, v0)});
            mesh.vertices.push_back(Rml::Vertex{Rml::Vector2f(x1, y0), colour, Rml::Vector2f(u1, v0)});
            mesh.vertices.push_back(Rml::Vertex{Rml::Vector2f(x1, y1), colour, Rml::Vector2f(u1, v1)});
            mesh.vertices.push_back(Rml::Vertex{Rml::Vector2f(x0, y1), colour, Rml::Vector2f(u0, v1)});

            mesh.indices.push_back(baseVertex + 0);
            mesh.indices.push_back(baseVertex + 1);
            mesh.indices.push_back(baseVertex + 2);
            mesh.indices.push_back(baseVertex + 0);
            mesh.indices.push_back(baseVertex + 2);
            mesh.indices.push_back(baseVertex + 3);
        }

        penX += glyph->advancePx + letterSpacingPx;
    }

    meshList[0].texture = EnsureAtlasTexture(renderManager);
    return penX > 0 ? penX : 0;
}

int NovaRmlFontEngine::GetVersion(Rml::FontFaceHandle handle) {
    const FaceEntry* face = ResolveFaceConst(handle);
    return face ? face->version : 0;
}

void NovaRmlFontEngine::ReleaseFontResources() {
    m_atlasTexture.Release();
    m_atlasDirty = true;
}

void NovaRmlFontEngine::ResetState() noexcept {
    m_atlasTexture.Release();
    for (int32_t i = 0; i < kMaxFaces; ++i) {
        m_faces[i] = {};
    }
    for (int32_t i = 0; i < kMaxGlyphs; ++i) {
        m_glyphs[i] = {};
    }
    m_blockedCount = 0;
    ClearAtlasPixels();
    m_glyphsRasterized = 0;
    m_missingGlyphHits = 0;
    m_placeholderRenders = 0;
    m_refilledGlyphs = 0;
    m_versionBumps = 0;
    m_utf8DecodeErrors = 0;
    m_generateStringCalls = 0;
    FindOrCreateFaceIndex(kDefaultFontSizePx);
}

void NovaRmlFontEngine::SetGlyphBlocked(uint32_t codepoint, bool blocked) noexcept {
    if (blocked) {
        if (!IsGlyphBlocked(codepoint) && m_blockedCount < kMaxBlocked) {
            m_blocked[m_blockedCount++] = codepoint;
        }
        // Invalidate any previously rasterized real glyph for this codepoint so fallback is exercised.
        bool invalidated = false;
        for (int32_t i = 0; i < kMaxGlyphs; ++i) {
            if (m_glyphs[i].used && m_glyphs[i].codepoint == codepoint && !m_glyphs[i].isFallback) {
                m_glyphs[i].used = false;
                invalidated = true;
            }
        }
        if (invalidated) {
            BumpAllFaceVersions();
        }
        return;
    }

    // Unblock: remove from blocked list, clear fallback cache entries, and refill real glyphs into atlas.
    bool removed = false;
    for (int32_t i = 0; i < m_blockedCount; ++i) {
        if (m_blocked[i] == codepoint) {
            m_blocked[i] = m_blocked[m_blockedCount - 1];
            --m_blockedCount;
            removed = true;
            break;
        }
    }

    bool refilledAny = false;
    for (int32_t i = 0; i < kMaxGlyphs; ++i) {
        if (m_glyphs[i].used && m_glyphs[i].codepoint == codepoint && m_glyphs[i].isFallback) {
            const int32_t sizePx = m_glyphs[i].sizePx;
            m_glyphs[i].used = false;
            bool wasMissing = false;
            GlyphEntry* refilled = EnsureGlyph(sizePx, codepoint, wasMissing);
            if (refilled && !refilled->isFallback) {
                ++m_refilledGlyphs;
                refilledAny = true;
            }
        }
    }

    if (removed || refilledAny) {
        m_atlasDirty = true;
        BumpAllFaceVersions();
    }
}

bool NovaRmlFontEngine::IsGlyphBlocked(uint32_t codepoint) const noexcept {
    for (int32_t i = 0; i < m_blockedCount; ++i) {
        if (m_blocked[i] == codepoint) {
            return true;
        }
    }
    return false;
}

bool NovaRmlFontEngine::MeasureTextDetailed(const char* utf8, int32_t sizePx, NovaUiTextMetrics& outMetrics) {
    if (!utf8) {
        return false;
    }
    const int32_t faceIndex = FindOrCreateFaceIndex(sizePx > 0 ? sizePx : kDefaultFontSizePx);
    if (faceIndex < 0) {
        return false;
    }
    const FaceEntry& face = m_faces[faceIndex];

    outMetrics = {};
    outMetrics.lineHeightPx = static_cast<int32_t>(face.metrics.line_spacing);
    outMetrics.ascentPx = static_cast<int32_t>(face.metrics.ascent);
    outMetrics.descentPx = static_cast<int32_t>(face.metrics.descent);
    outMetrics.pixelAligned = 1;

    const size_t len = strlen(utf8);
    size_t offset = 0;
    while (offset < len) {
        uint32_t cp = 0;
        if (!DecodeNextUtf8(utf8, len, offset, cp)) {
            ++outMetrics.utf8Errors;
            ++m_utf8DecodeErrors;
            cp = 0xFFFDu;
        }
        ++outMetrics.codepointCount;
        if (IsCjkCodepoint(cp)) {
            ++outMetrics.cjkCount;
        } else if (IsAsciiPrintable(cp)) {
            ++outMetrics.asciiCount;
        }

        bool wasMissing = false;
        const GlyphEntry* glyph = EnsureGlyph(face.sizePx, cp, wasMissing);
        if (glyph) {
            outMetrics.widthPx += glyph->advancePx;
            if (glyph->isFallback) {
                ++outMetrics.missingCount;
            }
            if (glyph->bitmapWidth > 0 && (glyph->atlasX < kAtlasPaddingPx || glyph->atlasY < kAtlasPaddingPx)) {
                outMetrics.pixelAligned = 0;
            }
        }
    }
    return true;
}

void NovaRmlFontEngine::GetStats(NovaUiFontStats& outStats) const noexcept {
    outStats = {};
    outStats.atlasWidth = kAtlasWidth;
    outStats.atlasHeight = kAtlasHeight;
    outStats.atlasPaddingPx = kAtlasPaddingPx;
    outStats.atlasPages = 1;
    outStats.glyphsRasterized = m_glyphsRasterized;
    outStats.missingGlyphHits = m_missingGlyphHits;
    outStats.placeholderRenders = m_placeholderRenders;
    outStats.refilledGlyphs = m_refilledGlyphs;
    outStats.fontVersion = m_faces[0].used ? m_faces[0].version : 0;
    outStats.versionBumps = m_versionBumps;
    outStats.utf8DecodeErrors = m_utf8DecodeErrors;
}

bool NovaRmlFontEngine::IsCjkCodepoint(uint32_t cp) noexcept {
    return (cp >= 0x4E00u && cp <= 0x9FFFu) ||
           (cp >= 0x3400u && cp <= 0x4DBFu) ||
           (cp >= 0x3000u && cp <= 0x303Fu) ||
           (cp >= 0xFF00u && cp <= 0xFFEFu);
}

bool NovaRmlFontEngine::DecodeNextUtf8(const char* data, size_t len, size_t& offset, uint32_t& outCodepoint) noexcept {
    if (!data || offset >= len) {
        return false;
    }
    const uint8_t b0 = static_cast<uint8_t>(data[offset]);
    if (b0 < 0x80u) {
        outCodepoint = b0;
        offset += 1;
        return true;
    }
    if ((b0 & 0xE0u) == 0xC0u) {
        if (offset + 1 >= len) {
            offset += 1;
            return false;
        }
        const uint8_t b1 = static_cast<uint8_t>(data[offset + 1]);
        if ((b1 & 0xC0u) != 0x80u) {
            offset += 1;
            return false;
        }
        const uint32_t cp = ((static_cast<uint32_t>(b0 & 0x1Fu)) << 6) | static_cast<uint32_t>(b1 & 0x3Fu);
        if (cp < 0x80u) {
            offset += 2;
            return false;
        }
        outCodepoint = cp;
        offset += 2;
        return true;
    }
    if ((b0 & 0xF0u) == 0xE0u) {
        if (offset + 2 >= len) {
            offset += 1;
            return false;
        }
        const uint8_t b1 = static_cast<uint8_t>(data[offset + 1]);
        const uint8_t b2 = static_cast<uint8_t>(data[offset + 2]);
        if ((b1 & 0xC0u) != 0x80u || (b2 & 0xC0u) != 0x80u) {
            offset += 1;
            return false;
        }
        const uint32_t cp = ((static_cast<uint32_t>(b0 & 0x0Fu)) << 12) |
                            ((static_cast<uint32_t>(b1 & 0x3Fu)) << 6) |
                            static_cast<uint32_t>(b2 & 0x3Fu);
        if (cp < 0x800u || (cp >= 0xD800u && cp <= 0xDFFFu)) {
            offset += 3;
            return false;
        }
        outCodepoint = cp;
        offset += 3;
        return true;
    }
    if ((b0 & 0xF8u) == 0xF0u) {
        if (offset + 3 >= len) {
            offset += 1;
            return false;
        }
        const uint8_t b1 = static_cast<uint8_t>(data[offset + 1]);
        const uint8_t b2 = static_cast<uint8_t>(data[offset + 2]);
        const uint8_t b3 = static_cast<uint8_t>(data[offset + 3]);
        if ((b1 & 0xC0u) != 0x80u || (b2 & 0xC0u) != 0x80u || (b3 & 0xC0u) != 0x80u) {
            offset += 1;
            return false;
        }
        const uint32_t cp = ((static_cast<uint32_t>(b0 & 0x07u)) << 18) |
                            ((static_cast<uint32_t>(b1 & 0x3Fu)) << 12) |
                            ((static_cast<uint32_t>(b2 & 0x3Fu)) << 6) |
                            static_cast<uint32_t>(b3 & 0x3Fu);
        if (cp < 0x10000u || cp > 0x10FFFFu) {
            offset += 4;
            return false;
        }
        outCodepoint = cp;
        offset += 4;
        return true;
    }

    offset += 1;
    return false;
}

NovaRmlFontEngine::FaceEntry* NovaRmlFontEngine::ResolveFace(Rml::FontFaceHandle handle) noexcept {
    if (handle == 0 || handle > static_cast<Rml::FontFaceHandle>(kMaxFaces)) {
        return nullptr;
    }
    FaceEntry& entry = m_faces[handle - 1];
    return entry.used ? &entry : nullptr;
}

const NovaRmlFontEngine::FaceEntry* NovaRmlFontEngine::ResolveFaceConst(Rml::FontFaceHandle handle) const noexcept {
    if (handle == 0 || handle > static_cast<Rml::FontFaceHandle>(kMaxFaces)) {
        return nullptr;
    }
    const FaceEntry& entry = m_faces[handle - 1];
    return entry.used ? &entry : nullptr;
}

int32_t NovaRmlFontEngine::FindOrCreateFaceIndex(int32_t sizePx) noexcept {
    const int32_t clamped = ClampFontSize(sizePx);
    for (int32_t i = 0; i < kMaxFaces; ++i) {
        if (m_faces[i].used && m_faces[i].sizePx == clamped) {
            return i;
        }
    }
    for (int32_t i = 0; i < kMaxFaces; ++i) {
        if (!m_faces[i].used) {
            m_faces[i].used = true;
            m_faces[i].sizePx = clamped;
            m_faces[i].version = 1;
            m_faces[i].metrics = BuildFaceMetrics(clamped);
            return i;
        }
    }
    return 0;
}

NovaRmlFontEngine::GlyphEntry* NovaRmlFontEngine::FindGlyph(int32_t sizePx, uint32_t codepoint) noexcept {
    for (int32_t i = 0; i < kMaxGlyphs; ++i) {
        if (m_glyphs[i].used && m_glyphs[i].sizePx == sizePx && m_glyphs[i].codepoint == codepoint) {
            return &m_glyphs[i];
        }
    }
    return nullptr;
}

NovaRmlFontEngine::GlyphEntry* NovaRmlFontEngine::EnsureGlyph(
    int32_t sizePx,
    uint32_t codepoint,
    bool& outWasMissing) noexcept {
    outWasMissing = false;
    const int32_t clamped = ClampFontSize(sizePx);
    GlyphEntry* existing = FindGlyph(clamped, codepoint);
    if (existing) {
        if (existing->isFallback) {
            outWasMissing = true;
            ++m_missingGlyphHits;
        }
        return existing;
    }

    int32_t freeSlot = -1;
    for (int32_t i = 0; i < kMaxGlyphs; ++i) {
        if (!m_glyphs[i].used) {
            freeSlot = i;
            break;
        }
    }
    if (freeSlot < 0) {
        return nullptr;
    }

    const int32_t ascent = (clamped * 4) / 5;
    GlyphEntry entry = {};
    entry.used = true;
    entry.sizePx = clamped;
    entry.codepoint = codepoint;

    const bool blocked = IsGlyphBlocked(codepoint);
    const bool unsupported = (codepoint == 0xFFFDu) || (!IsCjkCodepoint(codepoint) && !IsAsciiPrintable(codepoint));

    if (blocked || unsupported) {
        entry.isFallback = true;
        entry.advancePx = clamped / 2;
        entry.bitmapWidth = clamped / 2 - 2;
        entry.bitmapHeight = ascent - 2;
        entry.bearingX = 1;
        entry.bearingY = ascent - 1;
        outWasMissing = true;
        ++m_missingGlyphHits;
    } else if (codepoint == ' ') {
        entry.isFallback = false;
        entry.advancePx = clamped / 2;
        entry.bitmapWidth = 0;
        entry.bitmapHeight = 0;
        entry.bearingX = 0;
        entry.bearingY = 0;
    } else if (IsCjkCodepoint(codepoint)) {
        entry.isFallback = false;
        entry.advancePx = clamped;
        entry.bitmapWidth = clamped - 2;
        entry.bitmapHeight = clamped - 2;
        entry.bearingX = 1;
        entry.bearingY = ascent - 1;
    } else if (IsUpperAscii(codepoint)) {
        entry.isFallback = false;
        entry.advancePx = (clamped * 3) / 5;
        entry.bitmapWidth = (clamped * 3) / 5 - 2;
        entry.bitmapHeight = ascent - 2;
        entry.bearingX = 1;
        entry.bearingY = ascent - 1;
    } else {
        entry.isFallback = false;
        entry.advancePx = clamped / 2;
        entry.bitmapWidth = clamped / 2 - 2;
        entry.bitmapHeight = (ascent * 3) / 4;
        entry.bearingX = 1;
        entry.bearingY = (ascent * 3) / 4;
    }

    if (entry.bitmapWidth > 0 && entry.bitmapHeight > 0) {
        if (!PackRectIntoAtlas(entry.bitmapWidth, entry.bitmapHeight, entry.atlasX, entry.atlasY)) {
            return nullptr;
        }
        RasterizeGlyphPixels(entry);
        m_atlasDirty = true;
    }

    m_glyphs[freeSlot] = entry;
    ++m_glyphsRasterized;
    return &m_glyphs[freeSlot];
}

bool NovaRmlFontEngine::PackRectIntoAtlas(int32_t width, int32_t height, int32_t& outX, int32_t& outY) noexcept {
    if (width <= 0 || height <= 0) {
        return false;
    }
    if (m_shelfCursorX + width + kAtlasPaddingPx > kAtlasWidth) {
        m_shelfCursorX = kAtlasPaddingPx;
        m_shelfCursorY += m_shelfRowHeight + kAtlasPaddingPx;
        m_shelfRowHeight = 0;
    }
    if (m_shelfCursorY + height + kAtlasPaddingPx > kAtlasHeight) {
        return false;
    }
    outX = m_shelfCursorX;
    outY = m_shelfCursorY;
    m_shelfCursorX += width + kAtlasPaddingPx;
    if (height > m_shelfRowHeight) {
        m_shelfRowHeight = height;
    }
    return true;
}

void NovaRmlFontEngine::RasterizeGlyphPixels(const GlyphEntry& glyph) noexcept {
    for (int32_t py = 0; py < glyph.bitmapHeight; ++py) {
        for (int32_t px = 0; px < glyph.bitmapWidth; ++px) {
            bool lit = false;
            if (glyph.isFallback) {
                // Hollow tofu box outline for missing/blocked codepoints.
                lit = (px == 0 || py == 0 || px == glyph.bitmapWidth - 1 || py == glyph.bitmapHeight - 1);
            } else {
                // Deterministic stroke pattern per codepoint for reproducible atlas coverage.
                const uint32_t hash = (glyph.codepoint * 2654435761u) ^
                                      static_cast<uint32_t>(px * 31 + py * 17);
                lit = (px == 0 || py == 0 || px == glyph.bitmapWidth - 1 || py == glyph.bitmapHeight - 1 ||
                       ((hash & 3u) != 0u));
            }
            const uint8_t alpha = lit ? 255u : 0u;
            const int32_t ax = glyph.atlasX + px;
            const int32_t ay = glyph.atlasY + py;
            const size_t idx = static_cast<size_t>((ay * kAtlasWidth + ax) * 4);
            m_atlasPixels[idx + 0] = alpha;
            m_atlasPixels[idx + 1] = alpha;
            m_atlasPixels[idx + 2] = alpha;
            m_atlasPixels[idx + 3] = alpha;
        }
    }
}

void NovaRmlFontEngine::ClearAtlasPixels() noexcept {
    memset(m_atlasPixels, 0, sizeof(m_atlasPixels));
    m_shelfCursorX = kAtlasPaddingPx;
    m_shelfCursorY = kAtlasPaddingPx;
    m_shelfRowHeight = 0;
    m_atlasDirty = true;
}

void NovaRmlFontEngine::BumpAllFaceVersions() noexcept {
    for (int32_t i = 0; i < kMaxFaces; ++i) {
        if (m_faces[i].used) {
            ++m_faces[i].version;
        }
    }
    ++m_versionBumps;
}

Rml::Texture NovaRmlFontEngine::EnsureAtlasTexture(Rml::RenderManager& renderManager) {
    if (!m_atlasTexture || m_atlasDirty) {
        m_atlasTexture.Release();
        m_atlasDirty = false;
        m_atlasTexture = renderManager.MakeCallbackTexture(
            [this](const Rml::CallbackTextureInterface& textureInterface) -> bool {
                return UploadAtlasTexture(textureInterface);
            });
    }
    return Rml::Texture(m_atlasTexture);
}

bool NovaRmlFontEngine::UploadAtlasTexture(const Rml::CallbackTextureInterface& textureInterface) const {
    const Rml::Span<const Rml::byte> bytes(m_atlasPixels, sizeof(m_atlasPixels));
    return textureInterface.GenerateTexture(bytes, Rml::Vector2i(kAtlasWidth, kAtlasHeight));
}

} // namespace nova::ui_probe
