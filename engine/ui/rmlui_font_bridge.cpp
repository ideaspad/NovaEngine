#define NOVA_UI_INTERNAL_BRIDGE 1
#include "rmlui_bridge_private.h"

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#endif

namespace nova::ui::detail {

namespace {

// Keep the inexpensive scalar path for ordinary Latin and CJK runs. For
// combining sequences, emoji, joining scripts and bidirectional text, give
// the *entire* string supplied by RmlUi to the platform layout engine.
// This is a dispatch decision, not a Unicode segmentation or bidi algorithm.
struct RunPlan {
    size_t start = 0;
    size_t end = 0;
    bool whole = false;
    bool rtl = false;
};

#if defined(_WIN32)
// Use the native bidirectional class for the first strong BMP character.
// NLS assigns direction to individual surrogate halves, so stop before a
// supplementary character or an unclassified control. Leave those paragraphs
// to the existing fallback, without claiming Unicode paragraph conformance.
[[nodiscard]] bool BmpBaseRtl(const uint8_t* bytes, size_t pos, size_t end, bool fallback) noexcept {
    constexpr int capacity = 32;
    while (pos < end) {
        wchar_t text[capacity];
        WORD classes[capacity];
        int count = 0;
        while (pos < end && count < capacity) {
            const auto decoded = DecodeUtf8(bytes, end, pos);
            if (decoded.error != Utf8Error::Ok || decoded.codePoint > 0xffffu) break;
            text[count++] = static_cast<wchar_t>(decoded.codePoint);
            pos += decoded.byteLength;
        }
        if (!count || !GetStringTypeW(CT_CTYPE2, text, count, classes)) return fallback;
        for (int i = 0; i < count; ++i) {
            if (classes[i] == C2_LEFTTORIGHT) return false;
            if (classes[i] == C2_RIGHTTOLEFT) return true;
            if (classes[i] == C2_NOTAPPLICABLE || classes[i] == C2_BLOCKSEPARATOR) return fallback;
        }
    }
    return false;
}
#endif

[[nodiscard]] RunPlan PlanRun(const uint8_t* bytes, size_t len, size_t start,
                               Rml::Style::Direction direction) noexcept {
    // RmlUi owns line breaking. Preserve the legacy summed-advance metric
    // without forcing the text on both sides of a break down the scalar path.
    RunPlan plan{};
    plan.start = start;
    plan.end = start;
    while (plan.end < len && bytes[plan.end] != 10 && bytes[plan.end] != 13) ++plan.end;
    if (plan.end == start) {
        ++plan.end;
        return plan;
    }
    plan.rtl = direction == Rml::Style::Direction::Rtl;
    plan.whole = plan.rtl;
    bool needDirection = direction == Rml::Style::Direction::Auto;
    for (size_t pos = start; pos < plan.end;) {
        const Utf8Decoded dec = DecodeUtf8(bytes, plan.end, pos);
        if (dec.error != Utf8Error::Ok) {
            // Never fragment a malformed combining sequence into independently
            // cacheable scalars. ResolveRun counts a single failed fragment.
            plan.whole = true;
            return plan;
        }
        const auto cp = dec.codePoint;
        pos += dec.byteLength;
        const bool rtl = (cp >= 0x590 && cp <= 0x8ff) || (cp >= 0xfb1d && cp <= 0xfdff) ||
                         (cp >= 0xfe70 && cp <= 0xfeff) || (cp >= 0x10800 && cp <= 0x10fff) ||
                         (cp >= 0x1e800 && cp <= 0x1eeff) || cp == 0x200f;
        if (needDirection && (rtl || (cp >= 'A' && cp <= 'Z') || (cp >= 'a' && cp <= 'z') ||
                              (cp >= 0x370 && cp <= 0x52f) || (cp >= 0x900 && cp <= 0xdff) ||
                              IsCjkCodepoint(cp) || cp == 0x200e)) {
            plan.rtl = rtl;
            needDirection = false;
        }
        // Only fast-path ranges that do not include combining marks or
        // joining controls. Let the host handle unfamiliar scripts, enclosing
        // marks and new Unicode blocks without a brittle list of exceptions.
        const bool scalar = cp < 0x300 || (cp >= 0x2010 && cp <= 0x2027) ||
                            (cp >= 0x3000 && cp <= 0x3029) ||
                            (cp >= 0x3041 && cp <= 0x3098) || (cp >= 0x309b && cp <= 0x30ff) ||
                            (cp >= 0x3400 && cp <= 0x4dbf) || (cp >= 0x4e00 && cp <= 0x9fff) ||
                            (cp >= 0xac00 && cp <= 0xd7a3) || (cp >= 0xf900 && cp <= 0xfaff) ||
                            (cp >= 0xff01 && cp <= 0xff5e) || cp == 0x200b;
        if (!scalar) plan.whole = true;
    }
#if defined(_WIN32)
    if (plan.rtl && direction == Rml::Style::Direction::Auto) {
        plan.rtl = BmpBaseRtl(bytes, start, plan.end, plan.rtl);
    }
#endif
    return plan;
}

[[nodiscard]] bool HasFontExtension(StringView path) noexcept {
    if (path.Size() < 4u) {
        return false;
    }
    auto endsWithCi = [path](const char* suffix, size_t suffixLen) noexcept -> bool {
        if (path.Size() < suffixLen) {
            return false;
        }
        const char* tail = path.Data() + (path.Size() - suffixLen);
        for (size_t i = 0u; i < suffixLen; ++i) {
            char a = tail[i];
            if (a >= 'A' && a <= 'Z') {
                a = static_cast<char>(a - 'A' + 'a');
            }
            if (a != suffix[i]) {
                return false;
            }
        }
        return true;
    };
    return endsWithCi(".woff2", 6u) || endsWithCi(".woff", 5u) || endsWithCi(".ttf", 4u) || endsWithCi(".otf", 4u);
}

void DeriveFamilyFromPath(StringView path, UiFixedText<64>& outFamily) noexcept {
    outFamily.Clear();
    if (path.IsEmpty()) {
        outFamily.Assign(StringView("NovaCJK"));
        return;
    }
    size_t start = 0u;
    for (size_t i = 0u; i < path.Size(); ++i) {
        if (path.Data()[i] == '/' || path.Data()[i] == '\\') {
            start = i + 1u;
        }
    }
    size_t end = path.Size();
    for (size_t i = path.Size(); i > start; --i) {
        if (path.Data()[i - 1u] == '.') {
            end = i - 1u;
            break;
        }
    }
    if (end > start) {
        outFamily.Assign(StringView(path.Data() + start, end - start));
    } else {
        outFamily.Assign(path);
    }
}

} // namespace

void NovaRmlFontEngine::Configure(AllocatorContext allocator, DynamicGlyphAtlas* atlas, IGlyphRasterizer* rasterizer,
                                  NovaRmlRenderInterface* render, NovaRmlFileInterface* files) noexcept {
    m_render = render;
    m_files = files;
    m_allocator = allocator;
    m_atlas = atlas;
    m_rasterizer = rasterizer;
    for (uint32_t i = 0; i < kMaxFontFaces; ++i) {
        m_faces[i] = FaceEntry{};
    }
    for (uint32_t p = 0; p < kMaxAtlasPagesHardLimit; ++p) {
        m_pageTextures[p].Release();
        m_pageBridgeHandles[p] = 0u;
        m_pageUploadedGen[p] = 0u;
        m_pageUploaded[p] = false;
        m_pageTextureDirty[p] = true;
    }
    m_versionBumps = 0u;
    m_generateStringCalls = 0u;
    m_activeScale = 1.0f;
    m_fontKeyVersion = 1u;
    m_webFontChanged = false;
    m_lastWebFontGen = GetWebFontLoadGeneration();
    (void)FindOrCreateFaceIndex(StringView("NovaCJK"), 20, 400, 0u);
}

void NovaRmlFontEngine::SetRasterizer(IGlyphRasterizer* rasterizer) noexcept {
    m_rasterizer = rasterizer;
    if (m_fontKeyVersion == 255u && m_atlas != nullptr) {
        m_atlas->ForgetKeysOnFontVersionWrap();
    }
    m_fontKeyVersion = m_fontKeyVersion == 255u ? 1u : static_cast<uint8_t>(m_fontKeyVersion + 1u);
    for (uint32_t i = 0; i < kMaxFontFaces; ++i) {
        if (m_faces[i].used) {
            RefreshFaceMetrics(m_faces[i]);
        }
    }
    if (m_render != nullptr) {
        m_render->NotifyExternalInvalidation(rhi::TextureHandle{}, UiBridgeTextureInvalidationReason::FontChanged);
    }
    BumpAllFaceVersions();
}

void NovaRmlFontEngine::SetActiveScale(float scale) noexcept {
    const float clamped = (std::isfinite(scale) && scale >= 0.25f) ? (scale <= 4.0f ? scale : 4.0f) : 1.0f;
    if (fabsf(clamped - m_activeScale) > 1e-4f) {
        m_activeScale = clamped;
        for (uint32_t i = 0; i < kMaxFontFaces; ++i) {
            if (m_faces[i].used) {
                RefreshFaceMetrics(m_faces[i]);
            }
        }
        BumpAllFaceVersions();
    }
}

bool NovaRmlFontEngine::LoadFontFace(const Rml::String& fileName, int /*faceIndex*/, bool /*fallbackFace*/,
                                     Rml::Style::FontWeight weight) {
    const StringView path(fileName.c_str(), fileName.size());
    UiFixedText<64> derivedFamily{};
    if (HasFontExtension(path)) {
        DeriveFamilyFromPath(path, derivedFamily);
    } else {
        derivedFamily.Assign(path);
    }

    // If virtual file bytes exist for this font path, register them via browser FontFace API on Web.
    bool registeredWeb = false;
    if (m_files != nullptr && !path.IsEmpty()) {
        bool failed = false;
        const String* fileData = m_files->TryReadFile(path, &failed);
        if (!failed && fileData != nullptr && !fileData->IsEmpty()) {
            registeredWeb = RegisterWebFontFace(
                derivedFamily.View(),
                Span<const uint8_t>(reinterpret_cast<const uint8_t*>(fileData->Data()), fileData->Size()),
                static_cast<uint16_t>(weight), 0u);
        }
    }
    if (!registeredWeb && HasFontExtension(path)) {
        registeredWeb = RegisterWebFontFaceFromUrl(derivedFamily.View(), path, static_cast<uint16_t>(weight), 0u);
    }

    (void)FindOrCreateFaceIndex(derivedFamily.View(), 20, static_cast<uint16_t>(weight), 0u);
    if (registeredWeb) {
        HandleWebFontRegistered();
    }
    return true;
}

bool NovaRmlFontEngine::LoadFontFace(Rml::Span<const Rml::byte> data, int /*faceIndex*/, const Rml::String& family,
                                     Rml::Style::FontStyle style, Rml::Style::FontWeight weight,
                                     bool /*fallbackFace*/) {
    const StringView fam(family.c_str(), family.size());
    bool registeredWeb = false;
    if (!data.empty() && !fam.IsEmpty()) {
        registeredWeb = RegisterWebFontFace(fam, Span<const uint8_t>(data.data(), data.size()),
                                            static_cast<uint16_t>(weight), static_cast<uint8_t>(style));
    }
    (void)FindOrCreateFaceIndex(fam, 20, static_cast<uint16_t>(weight), static_cast<uint8_t>(style));
    if (registeredWeb) {
        HandleWebFontRegistered();
    }
    return true;
}

Rml::FontFaceHandle NovaRmlFontEngine::GetFontFaceHandle(const Rml::String& family, Rml::Style::FontStyle style,
                                                         Rml::Style::FontWeight weight, int size) {
    const StringView fam(family.c_str(), family.size());
    const int32_t idx =
        FindOrCreateFaceIndex(fam, size > 0 ? size : 20, static_cast<uint16_t>(weight), static_cast<uint8_t>(style));
    return idx >= 0 ? static_cast<Rml::FontFaceHandle>(idx + 1) : 0;
}

Rml::FontEffectsHandle NovaRmlFontEngine::PrepareFontEffects(Rml::FontFaceHandle /*handle*/,
                                                             const Rml::FontEffectList& /*fontEffects*/) {
    return 0;
}

const Rml::FontMetrics& NovaRmlFontEngine::GetFontMetrics(Rml::FontFaceHandle handle) {
    FaceEntry* face = ResolveFace(handle);
    if (face == nullptr) {
        const int32_t idx = FindOrCreateFaceIndex(StringView("NovaCJK"), 20, 400, 0u);
        face = &m_faces[static_cast<size_t>(idx)];
    }
    return face->rmlMetrics;
}

int NovaRmlFontEngine::GetStringWidth(Rml::FontFaceHandle handle, Rml::StringView text,
                                      const Rml::TextShapingContext& textShapingContext,
                                      Rml::Character /*priorCharacter*/) {
    if (m_atlas == nullptr || m_rasterizer == nullptr) {
        return 0;
    }
    FaceEntry* face = ResolveFace(handle);
    const uint16_t pixelSize = face != nullptr ? face->pixelSize : 20u;
    const uint32_t familyHash = face != nullptr ? face->familyHash : 1u;
    const StringView family = face != nullptr ? face->family.View() : StringView("NovaCJK");
    const int32_t letterSpacingPx = RoundToInt32(textShapingContext.letter_spacing);

    const uint8_t* bytes = reinterpret_cast<const uint8_t*>(text.begin());
    const size_t len = text.size();
    RunPlan plan{};
    size_t offset = 0u;
    int64_t totalWidth = 0;
    bool evictedAny = false;

    while (offset < len) {
        if (offset == plan.end) plan = PlanRun(bytes, len, offset, textShapingContext.text_direction);
        const Utf8Decoded dec = DecodeUtf8(bytes, len, offset);
        uint32_t cp = 0xFFFDu;
        if (dec.error == Utf8Error::Ok) {
            cp = dec.codePoint;
            offset += dec.byteLength;
        } else {
            offset += 1u;
        }
        // Skip zero-width control/break codepoints (\n, \r, U+200B) cleanly without rasterizing or adding spacing.
        if (IsZeroWidthWhitespace(cp)) {
            continue;
        }
        const GlyphKey key = MakeGlyphKey(face, familyHash, cp, pixelSize);
        bool pageEvicted = false;
        // Layout retains only the advance. No UV from this lookup escapes to a mesh.
        const AtlasGlyphEntry entry = plan.whole
            ? m_atlas->ResolveRunImpl(key, family, *m_rasterizer, StringView(text.begin() + plan.start, plan.end - plan.start),
                                  plan.rtl, &pageEvicted, letterSpacingPx, true, false)
            : m_atlas->ResolveImpl(key, family, *m_rasterizer, &pageEvicted, {}, false, 0, false, false);
        if (plan.whole) offset = plan.end;
        if (pageEvicted) {
            evictedAny = true;
        }
        totalWidth += static_cast<int64_t>(entry.advancePx) + (plan.whole ? 0 : letterSpacingPx);
    }

    if (evictedAny) {
        OnAtlasPageEvicted();
    }
    if (totalWidth <= 0) {
        return 0;
    }
    return totalWidth > INT32_MAX ? INT32_MAX : static_cast<int>(totalWidth);
}

int NovaRmlFontEngine::GenerateString(Rml::RenderManager& renderManager, Rml::FontFaceHandle faceHandle,
                                      Rml::FontEffectsHandle /*fontEffectsHandle*/, Rml::StringView text,
                                      Rml::Vector2f position, Rml::ColourbPremultiplied colour, float /*opacity*/,
                                      const Rml::TextShapingContext& textShapingContext,
                                      Rml::TexturedMeshList& meshList) {
    ++m_generateStringCalls;
    // RmlUi releases the previous layout into empty buffers, then appends
    // every line of this text node into the same list. Keep all prior ink.
    while (!meshList.empty() && meshList.back().mesh.vertices.empty()) meshList.pop_back();
    if (m_atlas == nullptr || m_rasterizer == nullptr) {
        return 0;
    }

    FaceEntry* face = ResolveFace(faceHandle);
    const uint16_t pixelSize = face != nullptr ? face->pixelSize : 20u;
    const uint32_t familyHash = face != nullptr ? face->familyHash : 1u;
    const StringView family = face != nullptr ? face->family.View() : StringView("NovaCJK");
    const int32_t letterSpacingPx = RoundToInt32(textShapingContext.letter_spacing);

    const float originX = std::isfinite(position.x) ? floorf(position.x + 0.5f) : 0.0f;
    const float baselineY = std::isfinite(position.y) ? floorf(position.y + 0.5f) : 0.0f;

    const GlyphAtlasStats& aStats = m_atlas->Stats();
    const float invW = aStats.pageWidth > 0u ? (1.0f / static_cast<float>(aStats.pageWidth)) : 1.0f;
    const float invH = aStats.pageHeight > 0u ? (1.0f / static_cast<float>(aStats.pageHeight)) : 1.0f;

    uint32_t lastPage = UINT32_MAX;

    const uint8_t* bytes = reinterpret_cast<const uint8_t*>(text.begin());
    const size_t len = text.size();
    RunPlan plan{};
    size_t offset = 0u;
    int64_t penX = 0;
    bool evictedAny = false;

    while (offset < len) {
        if (offset == plan.end) plan = PlanRun(bytes, len, offset, textShapingContext.text_direction);
        const Utf8Decoded dec = DecodeUtf8(bytes, len, offset);
        uint32_t cp = 0xFFFDu;
        if (dec.error == Utf8Error::Ok) {
            cp = dec.codePoint;
            offset += dec.byteLength;
        } else {
            offset += 1u;
        }
        if (IsZeroWidthWhitespace(cp)) {
            continue;
        }

        const GlyphKey key = MakeGlyphKey(face, familyHash, cp, pixelSize);
        bool pageEvicted = false;
        const uint64_t missingBefore = aStats.missingCodepointCount;
        const AtlasGlyphEntry glyph = plan.whole
            ? m_atlas->ResolveRunImpl(key, family, *m_rasterizer, StringView(text.begin() + plan.start, plan.end - plan.start),
                                  plan.rtl, &pageEvicted, letterSpacingPx, true)
            : m_atlas->ResolveGlyph(key, family, *m_rasterizer, &pageEvicted);
        if (plan.whole) offset = plan.end;
        if (pageEvicted) {
            evictedAny = true;
        }

        // Missing coverage can use the usual visible marker. A host or
        // capacity failure must not cache a marker as a successful line.
        if (plan.whole && glyph.isPlaceholder && aStats.missingCodepointCount == missingBefore) {
            if (evictedAny) OnAtlasPageEvicted();
            BumpAllFaceVersions();
            if (m_render != nullptr) m_render->RejectDraw();
            return 0;
        }
        if (glyph.bitmapWidth > 0 && glyph.bitmapHeight > 0 && glyph.pageIndex < kMaxAtlasPagesHardLimit) {
            const uint32_t p = glyph.pageIndex;
            if (p != lastPage) {
                // Merge adjacent lines only when they sample the same page.
                // Regrouping non-adjacent pages would reorder overlapping ink.
                if (evictedAny) {
                    OnAtlasPageEvicted();
                    evictedAny = false;
                }
                const auto texture = EnsurePageTexture(renderManager, p);
                if (!texture) {
                    BumpAllFaceVersions();
                    if (m_render != nullptr) m_render->RejectDraw();
                    return 0;
                }
                if (meshList.empty() || !(meshList.back().texture == texture)) {
                    meshList.resize(meshList.size() + 1u);
                    meshList.back().texture = texture;
                }
                lastPage = p;
            }
            Rml::Mesh& mesh = meshList.back().mesh;
            const uint32_t width = static_cast<uint32_t>(glyph.bitmapWidth);
            const uint32_t strip = m_atlas->RunStripWidth(width);
            const uint32_t atlasX = glyph.atlasX + (strip < width ? 1u : 0u);
            uint32_t atlasY = glyph.atlasY;
            for (uint32_t offsetX = 0; offsetX < width; offsetX += strip) {
                const uint32_t band = width - offsetX < strip ? width - offsetX : strip;
                const float x0 = originX + static_cast<float>(penX + static_cast<int64_t>(glyph.bearingX) + offsetX);
                const float y0 = baselineY - static_cast<float>(glyph.bearingY);
                const float x1 = x0 + static_cast<float>(band);
                const float y1 = y0 + static_cast<float>(glyph.bitmapHeight);

                const float u0 = static_cast<float>(atlasX) * invW;
                const float v0 = static_cast<float>(atlasY) * invH;
                const float u1 = static_cast<float>(atlasX + static_cast<uint32_t>(band)) * invW;
                const float v1 = static_cast<float>(atlasY + static_cast<uint32_t>(glyph.bitmapHeight)) * invH;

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
                atlasY += static_cast<uint32_t>(glyph.bitmapHeight) + aStats.paddingPx;
            }
        }

        penX += static_cast<int64_t>(glyph.advancePx) + (plan.whole ? 0 : letterSpacingPx);
    }

    if (evictedAny) OnAtlasPageEvicted();

    if (penX <= 0) {
        return 0;
    }
    return penX > INT32_MAX ? INT32_MAX : static_cast<int>(penX);
}

int NovaRmlFontEngine::GetVersion(Rml::FontFaceHandle handle) {
    const FaceEntry* face = ResolveFaceConst(handle);
    return face != nullptr ? face->version : 0;
}

void NovaRmlFontEngine::ReleaseFontResources() {
    for (uint32_t p = 0; p < kMaxAtlasPagesHardLimit; ++p) {
        m_pageTextures[p].Release();
        m_pageBridgeHandles[p] = 0u;
        m_pageTextureDirty[p] = true;
        m_pageUploadedGen[p] = 0u;
        m_pageUploaded[p] = false;
    }
}

bool NovaRmlFontEngine::TakeWebFontChange() noexcept {
    const uint32_t curWebFontGen = GetWebFontLoadGeneration();
    if (curWebFontGen != m_lastWebFontGen) {
        HandleWebFontRegistered();
    }
    const bool changed = m_webFontChanged;
    m_webFontChanged = false;
    return changed;
}

void NovaRmlFontEngine::CheckPageVersions() noexcept {
    for (uint32_t p = 0; p < kMaxAtlasPagesHardLimit; ++p) {
        if (m_pageTextures[p] && m_atlas != nullptr && m_atlas->PageGeneration(p) != m_pageUploadedGen[p]) {
            OnAtlasPageEvicted();
            break;
        }
    }
    (void)SyncDirtyPageTextures();
}

uint32_t NovaRmlFontEngine::SyncDirtyPageTextures() noexcept {
    if (m_atlas == nullptr || m_render == nullptr) {
        return 0u;
    }
    uint32_t syncedPages = 0u;
    for (uint32_t p = 0u; p < kMaxAtlasPagesHardLimit; ++p) {
        if (!m_pageUploaded[p] || m_pageBridgeHandles[p] == 0u) {
            continue;
        }
        const uint32_t curGen = m_atlas->PageGeneration(p);
        if (curGen != m_pageUploadedGen[p]) {
            continue;
        }
        if (m_atlas->HasRgbaDirtyRects(p) && SyncSinglePageDirtyRects(p)) {
            ++syncedPages;
        }
    }
    return syncedPages;
}

void NovaRmlFontEngine::OnAtlasPageEvicted() noexcept {
    bool evictedAny = false;
    for (uint32_t p = 0; p < kMaxAtlasPagesHardLimit; ++p) {
        if (m_atlas != nullptr && m_atlas->PageGeneration(p) != m_pageUploadedGen[p]) {
            m_pageTextures[p].Release();
            m_pageBridgeHandles[p] = 0u;
            m_pageTextureDirty[p] = true;
            m_pageUploaded[p] = false;
            evictedAny = true;
        }
    }
    if (evictedAny && m_render != nullptr) {
        m_render->NotifyExternalInvalidation(rhi::TextureHandle{}, UiBridgeTextureInvalidationReason::GlyphPageEvicted);
    }
    BumpAllFaceVersions();
}

void NovaRmlFontEngine::BumpAllFaceVersions() noexcept {
    for (uint32_t i = 0; i < kMaxFontFaces; ++i) {
        if (m_faces[i].used) {
            ++m_faces[i].version;
        }
    }
    ++m_versionBumps;
}

Result<UiTextMetrics> NovaRmlFontEngine::MeasureDetailed(StringView utf8, int32_t pixelSize, float scale) noexcept {
    if (m_atlas == nullptr || m_rasterizer == nullptr) {
        return Result<UiTextMetrics>::Failure(MakeUiError(ErrorCode::InvalidState, "font engine not configured", 1));
    }
    const int32_t clampedSize =
        pixelSize <= 0 ? 20 : (pixelSize > static_cast<int32_t>(kMaxGlyphPixelSize) ? static_cast<int32_t>(kMaxGlyphPixelSize) : pixelSize);
    const float effectiveScale =
        (std::isfinite(scale) && scale >= 0.25f) ? (scale <= 4.0f ? scale : 4.0f) : 1.0f;
    const FontFaceMetrics fm = m_rasterizer->QueryFaceMetrics(
        StringView("NovaCJK"), static_cast<uint16_t>(clampedSize), 400u, effectiveScale);

    UiTextMetrics out{};
    out.lineHeightPx = RoundToInt32(fm.lineSpacing);
    out.ascentPx = RoundToInt32(fm.ascent);
    out.descentPx = RoundToInt32(fm.descent);
    out.actualFontId = fm.actualFontId;
    out.actualScale = fm.scale;

    const uint8_t* bytes = reinterpret_cast<const uint8_t*>(utf8.Data());
    const size_t len = utf8.Size();
    RunPlan plan{};
    size_t offset = 0u;
    int64_t widthAccum = 0;
    bool measuredRun = false;
    bool evictedAny = false;
    const uint32_t familyHash = HashStringView32(StringView("NovaCJK"));

    while (offset < len) {
        if (offset == plan.end) {
            plan = PlanRun(bytes, len, offset, Rml::Style::Direction::Auto);
            measuredRun = false;
        }
        const Utf8Decoded dec = DecodeUtf8(bytes, len, offset);
        uint32_t cp = 0xFFFDu;
        if (dec.error == Utf8Error::Ok) {
            cp = dec.codePoint;
            offset += dec.byteLength;
        } else {
            ++out.utf8Errors;
            offset += 1u;
        }
        ++out.codepointCount;
        if (IsZeroWidthWhitespace(cp)) {
            continue;
        }
        if (IsCjkCodepoint(cp)) {
            ++out.cjkCount;
        } else if (IsAsciiPrintable(cp)) {
            ++out.asciiCount;
        }

        if (measuredRun) continue;
        measuredRun = plan.whole;
        GlyphKey key;
        key.fontFamilyHash = familyHash;
        key.codepoint = cp;
        key.pixelSize = static_cast<uint16_t>(clampedSize);
        key.weight = 400u;
        key.scaleMilli = static_cast<uint16_t>(RoundToInt32(fm.scale * 1000.0f));
        key.style = 0u;
        key.fontVersion = m_fontKeyVersion;

        bool pageEvicted = false;
        const AtlasGlyphEntry entry = plan.whole
            ? m_atlas->ResolveRunImpl(key, StringView("NovaCJK"), *m_rasterizer,
                                  StringView(utf8.Data() + plan.start, plan.end - plan.start), plan.rtl, &pageEvicted, 0, true)
            : m_atlas->ResolveGlyph(key, StringView("NovaCJK"), *m_rasterizer, &pageEvicted);
        if (pageEvicted) {
            evictedAny = true;
        }
        if (!entry.isPlaceholder && entry.bitmapWidth > 0 && entry.pageIndex < kMaxAtlasPagesHardLimit) {
            out.pageMask |= 1u << entry.pageIndex;
        }
        widthAccum += static_cast<int64_t>(entry.advancePx);
        if (entry.isPlaceholder) {
            ++out.missingCount;
        }
    }
    if (widthAccum <= 0) {
        out.widthPx = 0;
    } else if (widthAccum > INT32_MAX) {
        out.widthPx = INT32_MAX;
    } else {
        out.widthPx = static_cast<int32_t>(widthAccum);
    }
    if (evictedAny) {
        OnAtlasPageEvicted();
    }
    return Result<UiTextMetrics>::Success(out);
}

int32_t NovaRmlFontEngine::PrimaryFontVersion(int32_t pixelSize) const noexcept {
    for (uint32_t i = 0; i < kMaxFontFaces; ++i) {
        if (m_faces[i].used && m_faces[i].pixelSize == static_cast<uint16_t>(pixelSize)) {
            return m_faces[i].version;
        }
    }
    return m_faces[0].used ? m_faces[0].version : 0;
}

void NovaRmlFontEngine::HandleWebFontRegistered() noexcept {
    m_lastWebFontGen = GetWebFontLoadGeneration();
    m_webFontChanged = true;
    SetRasterizer(m_rasterizer);
}

void NovaRmlFontEngine::RefreshFaceMetrics(FaceEntry& face) noexcept {
    if (m_rasterizer == nullptr) {
        face.cachedMetrics = FontFaceMetrics{};
        face.cachedMetrics.pixelSize = face.pixelSize;
        face.cachedMetrics.scale = m_activeScale;
        return;
    }
    const FontFaceMetrics fm =
        m_rasterizer->QueryFaceMetrics(face.family.View(), face.pixelSize, face.weight, m_activeScale);
    face.cachedMetrics = fm;
    face.rmlMetrics.size = fm.pixelSize;
    face.rmlMetrics.ascent = fm.ascent;
    face.rmlMetrics.descent = fm.descent;
    face.rmlMetrics.line_spacing = fm.lineSpacing;
    face.rmlMetrics.x_height = fm.xHeight;
    face.rmlMetrics.underline_position = fm.underlinePosition;
    face.rmlMetrics.underline_thickness = fm.underlineThickness;
}

GlyphKey NovaRmlFontEngine::MakeGlyphKey(const FaceEntry* face, uint32_t familyHash, uint32_t cp,
                                         uint16_t pixelSize) const noexcept {
    // Strictly read cached FaceMetrics scale — ZERO per-glyph QueryFaceMetrics / EM_JS calls!
    const float effectiveScale =
        (face != nullptr && face->cachedMetrics.scale > 0.25f) ? face->cachedMetrics.scale : m_activeScale;
    GlyphKey key;
    key.fontFamilyHash = familyHash;
    key.codepoint = cp;
    key.pixelSize = pixelSize;
    key.weight = face != nullptr ? face->weight : 400u;
    key.scaleMilli = static_cast<uint16_t>(RoundToInt32(effectiveScale * 1000.0f));
    key.style = face != nullptr ? face->style : 0u;
    key.fontVersion = m_fontKeyVersion;
    return key;
}

int32_t NovaRmlFontEngine::FindOrCreateFaceIndex(StringView family, int32_t sizePx, uint16_t weight,
                                                 uint8_t style) noexcept {
    const uint16_t clamped = static_cast<uint16_t>(
        sizePx < 8 ? 8 : (sizePx > static_cast<int32_t>(kMaxGlyphPixelSize) ? static_cast<int32_t>(kMaxGlyphPixelSize) : sizePx));
    const uint32_t fHash = HashStringView32(family.IsEmpty() ? StringView("NovaCJK") : family);
    for (uint32_t i = 0; i < kMaxFontFaces; ++i) {
        if (m_faces[i].used && m_faces[i].familyHash == fHash && m_faces[i].pixelSize == clamped &&
            m_faces[i].weight == weight && m_faces[i].style == style) {
            return static_cast<int32_t>(i);
        }
    }
    for (uint32_t i = 0; i < kMaxFontFaces; ++i) {
        if (!m_faces[i].used) {
            FaceEntry& f = m_faces[i];
            f.used = true;
            f.family.Assign(family.IsEmpty() ? StringView("NovaCJK") : family);
            f.familyHash = fHash;
            f.pixelSize = clamped;
            f.weight = weight;
            f.style = style;
            f.version = 1;
            RefreshFaceMetrics(f);
            return static_cast<int32_t>(i);
        }
    }
    return 0;
}

NovaRmlFontEngine::FaceEntry* NovaRmlFontEngine::ResolveFace(Rml::FontFaceHandle handle) noexcept {
    if (handle == 0u || handle > kMaxFontFaces) {
        return nullptr;
    }
    FaceEntry& f = m_faces[handle - 1u];
    return f.used ? &f : nullptr;
}

const NovaRmlFontEngine::FaceEntry* NovaRmlFontEngine::ResolveFaceConst(Rml::FontFaceHandle handle) const noexcept {
    if (handle == 0u || handle > kMaxFontFaces) {
        return nullptr;
    }
    const FaceEntry& f = m_faces[handle - 1u];
    return f.used ? &f : nullptr;
}

bool NovaRmlFontEngine::SyncSinglePageDirtyRects(uint32_t pageIndex) noexcept {
    if (m_atlas == nullptr || m_render == nullptr || pageIndex >= kMaxAtlasPagesHardLimit ||
        !m_pageUploaded[pageIndex] || m_pageBridgeHandles[pageIndex] == 0u) {
        return false;
    }
    const GlyphAtlasStats& st = m_atlas->Stats();
    const Span<const uint8_t> pageR8 = m_atlas->PagePixelsR8(pageIndex);
    if (m_atlas->IsRgbaFullPageDirty(pageIndex)) {
        const AtlasDirtyRect fullRect{pageIndex, 0u, 0u, st.pageWidth, st.pageHeight};
        if (m_render->UpdateGlyphPageDirtyRects(m_pageBridgeHandles[pageIndex], st.pageWidth, st.pageHeight, pageR8,
                                                Span<const AtlasDirtyRect>(&fullRect, 1u))) {
            m_atlas->ClearRgbaDirtyRects(pageIndex);
            return true;
        }
        return false;
    }
    const Span<const AtlasDirtyRect> rects = m_atlas->RgbaDirtyRects(pageIndex);
    if (rects.IsEmpty()) {
        return true;
    }
    if (m_render->UpdateGlyphPageDirtyRects(m_pageBridgeHandles[pageIndex], st.pageWidth, st.pageHeight, pageR8,
                                            rects)) {
        m_atlas->ClearRgbaDirtyRects(pageIndex);
        return true;
    }
    return false;
}

Rml::Texture NovaRmlFontEngine::EnsurePageTexture(Rml::RenderManager& renderManager, uint32_t pageIndex) {
    if (m_atlas == nullptr || pageIndex >= kMaxAtlasPagesHardLimit) {
        return Rml::Texture{};
    }
    const uint32_t curGen = m_atlas->PageGeneration(pageIndex);
    // Keep the page texture STABLE across new glyphs on the same page generation (G11 / WP-08).
    // Only recreate the Rml::CallbackTexture on initial creation, eviction (pageGeneration change), or explicit release!
    if (!m_pageTextures[pageIndex] || m_pageTextureDirty[pageIndex] || m_pageUploadedGen[pageIndex] != curGen) {
        m_pageTextures[pageIndex].Release();
        m_pageBridgeHandles[pageIndex] = 0u;
        m_pageTextureDirty[pageIndex] = false;
        m_pageUploadedGen[pageIndex] = curGen;
        m_pageUploaded[pageIndex] = false;
        m_pageTextures[pageIndex] = renderManager.MakeCallbackTexture(
            [this, pageIndex, curGen](const Rml::CallbackTextureInterface& texInterface) -> bool {
                if (m_atlas->PageGeneration(pageIndex) != curGen) {
                    m_render->RejectDraw();
                    return false;
                }
                if (UploadPageTextureToRml(pageIndex, texInterface)) {
                    return true;
                }
                m_render->RejectDraw();
                return false;
            });
    } else if (m_pageUploaded[pageIndex] && m_atlas->HasRgbaDirtyRects(pageIndex)) {
        // Same page generation + new glyphs packed: convert & upload ONLY dirty glyph rects in-place!
        (void)SyncSinglePageDirtyRects(pageIndex);
    }
    return Rml::Texture(m_pageTextures[pageIndex]);
}

bool NovaRmlFontEngine::UploadPageTextureToRml(uint32_t pageIndex, const Rml::CallbackTextureInterface& texInterface) {
    if (m_atlas == nullptr || m_render == nullptr) {
        return false;
    }
    const Span<const uint8_t> r8 = m_atlas->PagePixelsR8(pageIndex);
    const GlyphAtlasStats& st = m_atlas->Stats();
    const size_t pixelCount = static_cast<size_t>(st.pageWidth) * static_cast<size_t>(st.pageHeight);
    if (r8.Size() < pixelCount || pixelCount == 0u) {
        return false;
    }
    Array<uint8_t> rgba(m_allocator);
    if (!ResizeBytes(rgba, pixelCount * 4u)) {
        return false;
    }
    for (size_t i = 0; i < pixelCount; ++i) {
        const uint8_t a = r8[i];
        rgba.Data()[i * 4u + 0u] = a;
        rgba.Data()[i * 4u + 1u] = a;
        rgba.Data()[i * 4u + 2u] = a;
        rgba.Data()[i * 4u + 3u] = a;
    }
    m_render->SetGlyphSource(m_atlas, pageIndex, m_atlas->PageGeneration(pageIndex));
    const bool ok = texInterface.GenerateTexture(
        Rml::Span<const Rml::byte>(rgba.Data(), rgba.Size()),
        Rml::Vector2i(static_cast<int>(st.pageWidth), static_cast<int>(st.pageHeight)));
    m_render->SetGlyphSource(nullptr, 0, 0);
    if (ok && pageIndex < kMaxAtlasPagesHardLimit) {
        m_pageUploaded[pageIndex] = true;
        m_pageBridgeHandles[pageIndex] = m_render->LastGeneratedGlyphTextureHandle();
        m_atlas->ClearRgbaDirtyRects(pageIndex);
    }
    return ok;
}

} // namespace nova::ui::detail
