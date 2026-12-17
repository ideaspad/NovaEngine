#pragma once

#include "nova_ui_probe.h"

#include <RmlUi/Core/CallbackTexture.h>
#include <RmlUi/Core/FontEngineInterface.h>
#include <stddef.h>
#include <stdint.h>

namespace nova::ui_probe {

// Custom FreeType-free Rml::FontEngineInterface with deterministic UTF-8 decoding,
// mixed CJK+ASCII metrics, 1px-padded shelf-skyline glyph atlas, and missing-glyph fallback/refill.
class NovaRmlFontEngine final : public Rml::FontEngineInterface {
public:
    static constexpr int32_t kAtlasWidth = 256;
    static constexpr int32_t kAtlasHeight = 256;
    static constexpr int32_t kAtlasPaddingPx = 1;
    static constexpr int32_t kMaxFaces = 16;
    static constexpr int32_t kMaxGlyphs = 512;
    static constexpr int32_t kMaxBlocked = 32;

    NovaRmlFontEngine();
    ~NovaRmlFontEngine() override;

    void Initialize() override;
    void Shutdown() override;

    bool LoadFontFace(
        const Rml::String& fileName,
        int faceIndex,
        bool fallbackFace,
        Rml::Style::FontWeight weight) override;

    bool LoadFontFace(
        Rml::Span<const Rml::byte> data,
        int faceIndex,
        const Rml::String& family,
        Rml::Style::FontStyle style,
        Rml::Style::FontWeight weight,
        bool fallbackFace) override;

    Rml::FontFaceHandle GetFontFaceHandle(
        const Rml::String& family,
        Rml::Style::FontStyle style,
        Rml::Style::FontWeight weight,
        int size) override;

    Rml::FontEffectsHandle PrepareFontEffects(
        Rml::FontFaceHandle handle,
        const Rml::FontEffectList& fontEffects) override;

    const Rml::FontMetrics& GetFontMetrics(Rml::FontFaceHandle handle) override;

    int GetStringWidth(
        Rml::FontFaceHandle handle,
        Rml::StringView text,
        const Rml::TextShapingContext& textShapingContext,
        Rml::Character priorCharacter = Rml::Character::Null) override;

    int GenerateString(
        Rml::RenderManager& renderManager,
        Rml::FontFaceHandle faceHandle,
        Rml::FontEffectsHandle fontEffectsHandle,
        Rml::StringView text,
        Rml::Vector2f position,
        Rml::ColourbPremultiplied colour,
        float opacity,
        const Rml::TextShapingContext& textShapingContext,
        Rml::TexturedMeshList& meshList) override;

    int GetVersion(Rml::FontFaceHandle handle) override;

    void ReleaseFontResources() override;

    // Probe controls & inspection.
    void ResetState() noexcept;
    void SetGlyphBlocked(uint32_t codepoint, bool blocked) noexcept;
    bool IsGlyphBlocked(uint32_t codepoint) const noexcept;
    bool MeasureTextDetailed(const char* utf8, int32_t sizePx, NovaUiTextMetrics& outMetrics);
    void GetStats(NovaUiFontStats& outStats) const noexcept;
    int32_t GetGenerateStringCalls() const noexcept { return m_generateStringCalls; }

private:
    struct FaceEntry {
        bool used = false;
        int32_t sizePx = 20;
        int32_t version = 1;
        Rml::FontMetrics metrics = {};
    };

    struct GlyphEntry {
        bool used = false;
        bool isFallback = false;
        int32_t sizePx = 0;
        uint32_t codepoint = 0;
        int32_t advancePx = 0;
        int32_t bitmapWidth = 0;
        int32_t bitmapHeight = 0;
        int32_t bearingX = 0;
        int32_t bearingY = 0;
        int32_t atlasX = 0;
        int32_t atlasY = 0;
    };

    static bool IsCjkCodepoint(uint32_t cp) noexcept;
    static bool DecodeNextUtf8(const char* data, size_t len, size_t& offset, uint32_t& outCodepoint) noexcept;

    FaceEntry* ResolveFace(Rml::FontFaceHandle handle) noexcept;
    const FaceEntry* ResolveFaceConst(Rml::FontFaceHandle handle) const noexcept;
    int32_t FindOrCreateFaceIndex(int32_t sizePx) noexcept;
    GlyphEntry* FindGlyph(int32_t sizePx, uint32_t codepoint) noexcept;
    GlyphEntry* EnsureGlyph(int32_t sizePx, uint32_t codepoint, bool& outWasMissing) noexcept;
    bool PackRectIntoAtlas(int32_t width, int32_t height, int32_t& outX, int32_t& outY) noexcept;
    void RasterizeGlyphPixels(const GlyphEntry& glyph) noexcept;
    void ClearAtlasPixels() noexcept;
    void BumpAllFaceVersions() noexcept;
    Rml::Texture EnsureAtlasTexture(Rml::RenderManager& renderManager);
    bool UploadAtlasTexture(const Rml::CallbackTextureInterface& textureInterface) const;

    FaceEntry m_faces[kMaxFaces] = {};
    GlyphEntry m_glyphs[kMaxGlyphs] = {};
    uint32_t m_blocked[kMaxBlocked] = {};
    int32_t m_blockedCount = 0;

    // Single RGBA8 premultiplied atlas page (256x256x4 = 262,144 B).
    Rml::byte m_atlasPixels[kAtlasWidth * kAtlasHeight * 4] = {};
    int32_t m_shelfCursorX = kAtlasPaddingPx;
    int32_t m_shelfCursorY = kAtlasPaddingPx;
    int32_t m_shelfRowHeight = 0;
    bool m_atlasDirty = true;

    Rml::CallbackTexture m_atlasTexture;

    int32_t m_glyphsRasterized = 0;
    int32_t m_missingGlyphHits = 0;
    int32_t m_placeholderRenders = 0;
    int32_t m_refilledGlyphs = 0;
    int32_t m_versionBumps = 0;
    int32_t m_utf8DecodeErrors = 0;
    int32_t m_generateStringCalls = 0;
};

} // namespace nova::ui_probe
