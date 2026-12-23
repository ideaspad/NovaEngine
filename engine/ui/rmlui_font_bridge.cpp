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
    for (uint32_t i = 0; i < kMaxCachedParagraphLayouts; ++i) {
        m_layoutCache[i].valid = false;
        m_layoutCache[i].text.Clear();
        m_layoutCache[i].runs.Clear();
        m_layoutCache[i].clusters.Clear();
    }
    m_layoutEpoch = 1u;
    m_layoutCacheSeq = 0u;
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
    } else {
        InvalidateLayoutCache();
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
    } else {
        InvalidateLayoutCache();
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
    InvalidateLayoutCache();
    for (uint32_t i = 0; i < kMaxCachedParagraphLayouts; ++i) {
        m_layoutCache[i].text = String{};
        m_layoutCache[i].runs.Reset();
        m_layoutCache[i].clusters.Reset();
    }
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

void NovaRmlFontEngine::InvalidateLayoutCache() noexcept {
    ++m_layoutEpoch;
    if (m_layoutEpoch == 0u) {
        m_layoutEpoch = 1u;
    }
    for (uint32_t i = 0; i < kMaxCachedParagraphLayouts; ++i) {
        m_layoutCache[i].valid = false;
    }
}

void NovaRmlFontEngine::BumpAllFaceVersions() noexcept {
    for (uint32_t i = 0; i < kMaxFontFaces; ++i) {
        if (m_faces[i].used) {
            ++m_faces[i].version;
        }
    }
    ++m_versionBumps;
    InvalidateLayoutCache();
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

namespace {

enum class ClusterDirClass : uint8_t {
    Neutral = 0,
    Ltr = 1,
    Rtl = 2,
    Digit = 3,
};

[[nodiscard]] ClusterDirClass ClassifyClusterDirection(StringView clusterUtf8) noexcept {
    const uint8_t* bytes = reinterpret_cast<const uint8_t*>(clusterUtf8.Data());
    const size_t len = clusterUtf8.Size();
    size_t pos = 0u;
    while (pos < len) {
        const Utf8Decoded dec = DecodeUtf8(bytes, len, pos);
        if (dec.error != Utf8Error::Ok) {
            return ClusterDirClass::Neutral;
        }
        pos += dec.byteLength;
        const uint32_t cp = dec.codePoint;
        if (IsRtlStrongCodepoint(cp)) {
            return ClusterDirClass::Rtl;
        }
        if (IsLtrStrongCodepoint(cp)) {
            return ClusterDirClass::Ltr;
        }
        if (cp >= '0' && cp <= '9') {
            return ClusterDirClass::Digit;
        }
    }
    return ClusterDirClass::Neutral;
}

[[nodiscard]] bool IsScalarFastCluster(StringView clusterUtf8, uint32_t& outCp) noexcept {
    outCp = 0xFFFDu;
    if (clusterUtf8.IsEmpty()) {
        return false;
    }
    const uint8_t* bytes = reinterpret_cast<const uint8_t*>(clusterUtf8.Data());
    const Utf8Decoded dec = DecodeUtf8(bytes, clusterUtf8.Size(), 0u);
    if (dec.error != Utf8Error::Ok || dec.byteLength != clusterUtf8.Size()) {
        return false;
    }
    const uint32_t cp = dec.codePoint;
    outCp = cp;
    return cp < 0x300u || (cp >= 0x2010u && cp <= 0x2027u) || (cp >= 0x3000u && cp <= 0x3029u) ||
           (cp >= 0x3041u && cp <= 0x3098u) || (cp >= 0x309Bu && cp <= 0x30FFu) ||
           (cp >= 0x3400u && cp <= 0x4DBFu) || (cp >= 0x4E00u && cp <= 0x9FFFu) ||
           (cp >= 0xAC00u && cp <= 0xD7A3u) || (cp >= 0xF900u && cp <= 0xFAFFu) ||
           (cp >= 0xFF01u && cp <= 0xFF5Eu) || cp == 0x200Bu;
}

[[nodiscard]] bool IsClusterSoftBreakAfter(StringView clusterUtf8) noexcept {
    if (clusterUtf8.IsEmpty()) {
        return false;
    }
    const uint8_t* bytes = reinterpret_cast<const uint8_t*>(clusterUtf8.Data());
    const Utf8Decoded dec = DecodeUtf8(bytes, clusterUtf8.Size(), 0u);
    if (dec.error != Utf8Error::Ok) {
        return false;
    }
    const uint32_t cp = dec.codePoint;
    return cp == ' ' || cp == '\t' || cp == '-' || IsLineBreakableAfter(cp);
}

[[nodiscard]] bool CopyLayoutToOutput(const Array<UiTextRunInfo>& srcRuns,
                                      const Array<UiTextClusterInfo>& srcClusters, AllocatorContext allocator,
                                      UiTextParagraphLayout& outLayout) noexcept {
    outLayout.runs = Array<UiTextRunInfo>(allocator);
    outLayout.clusters = Array<UiTextClusterInfo>(allocator);
    if (srcRuns.Size() > 0u) {
        if (!outLayout.runs.Reserve(srcRuns.Size())) {
            return false;
        }
        for (size_t i = 0u; i < srcRuns.Size(); ++i) {
            if (!outLayout.runs.TryPushBack(srcRuns.Data()[i])) {
                return false;
            }
        }
    }
    if (srcClusters.Size() > 0u) {
        if (!outLayout.clusters.Reserve(srcClusters.Size())) {
            return false;
        }
        for (size_t i = 0u; i < srcClusters.Size(); ++i) {
            if (!outLayout.clusters.TryPushBack(srcClusters.Data()[i])) {
                return false;
            }
        }
    }
    return true;
}

} // namespace

Result<void> NovaRmlFontEngine::QueryParagraphLayout(StringView utf8, const UiTextLayoutRequest& request,
                                                     AllocatorContext allocator,
                                                     UiTextParagraphLayout& outLayout) noexcept {
    if (m_atlas == nullptr || m_rasterizer == nullptr) {
        return Result<void>::Failure(MakeUiError(ErrorCode::InvalidState, "font engine not configured", 1));
    }
    if (!allocator.IsValid()) {
        return Result<void>::Failure(MakeUiError(ErrorCode::InvalidArgument, "invalid paragraph layout allocator", 2));
    }
    if (utf8.Size() > static_cast<size_t>(UINT32_MAX)) {
        return Result<void>::Failure(MakeUiError(ErrorCode::InvalidArgument, "paragraph text exceeds 32-bit length", 3));
    }
    if (request.maxWidthPx != 0.0f && !std::isfinite(request.maxWidthPx)) {
        return Result<void>::Failure(MakeUiError(ErrorCode::InvalidArgument, "non-finite maxWidthPx", 4));
    }

    const StringView family = request.family.IsEmpty() ? StringView("NovaCJK") : request.family;
    const uint32_t familyHash = HashStringView32(family);
    const int32_t clampedSize =
        request.pixelSize <= 0
            ? 20
            : (request.pixelSize > static_cast<int32_t>(kMaxGlyphPixelSize)
                   ? static_cast<int32_t>(kMaxGlyphPixelSize)
                   : request.pixelSize);
    const float effectiveScale =
        (std::isfinite(request.scale) && request.scale >= 0.25f)
            ? (request.scale <= 4.0f ? request.scale : 4.0f)
            : 1.0f;
    const uint16_t scaleMilli = static_cast<uint16_t>(RoundToInt32(effectiveScale * 1000.0f));
    const float maxWidth = request.maxWidthPx > 0.0f ? request.maxWidthPx : 0.0f;
    const int32_t maxWidthMilli = RoundToInt32(maxWidth * 1000.0f);
    const uint32_t faceVersion = static_cast<uint32_t>(PrimaryFontVersion(clampedSize));
    const uint64_t textHash = utf8.IsEmpty() ? UINT64_C(0x50415241)
                                             : Hash64(utf8.Data(), utf8.Size(), UINT64_C(0x50415241));

    // Check bounded cached paragraph layouts first.
    for (uint32_t i = 0u; i < kMaxCachedParagraphLayouts; ++i) {
        CachedParagraphLayout& entry = m_layoutCache[i];
        if (entry.valid && entry.layoutEpoch == m_layoutEpoch && entry.fontVersion == faceVersion &&
            entry.familyHash == familyHash && entry.pixelSize == clampedSize && entry.scaleMilli == scaleMilli &&
            entry.maxWidthMilli == maxWidthMilli && entry.requestedDirection == request.direction &&
            entry.textHash == textHash && entry.text.View() == utf8) {
            entry.lastUseSeq = ++m_layoutCacheSeq;
            outLayout.layoutEpoch = entry.layoutEpoch;
            outLayout.fontVersion = entry.fontVersion;
            outLayout.textLengthBytes = static_cast<uint32_t>(utf8.Size());
            outLayout.lineCount = entry.lineCount;
            outLayout.totalWidthPx = entry.totalWidthPx;
            outLayout.totalHeightPx = entry.totalHeightPx;
            outLayout.lineHeightPx = entry.lineHeightPx;
            outLayout.ascentPx = entry.ascentPx;
            outLayout.descentPx = entry.descentPx;
            outLayout.resolvedDirection = entry.resolvedDirection;
            outLayout.source = entry.source;
            outLayout.certifiedShaping = false;
            outLayout.webCanvasClusterApiAvailable = entry.webCanvasClusterApiAvailable;
            outLayout.usedWebCanvasFallback = entry.usedWebCanvasFallback;
            outLayout.fromCache = true;
            outLayout.hasMissingGlyphs = entry.hasMissingGlyphs;
            outLayout.hasUtf8Errors = entry.hasUtf8Errors;
            if (!CopyLayoutToOutput(entry.runs, entry.clusters, allocator, outLayout)) {
                return Result<void>::Failure(MakeUiError(ErrorCode::OutOfMemory, "layout cache copy OOM", 5));
            }
            return Result<void>::Success();
        }
    }

    const FontFaceMetrics fm =
        m_rasterizer->QueryFaceMetrics(family, static_cast<uint16_t>(clampedSize), 400u, effectiveScale);
    const float lineHeightPx = fm.lineSpacing > 0.0f ? fm.lineSpacing : static_cast<float>(clampedSize) * 1.2f;
    const float ascentPx = fm.ascent > 0.0f ? fm.ascent : static_cast<float>(clampedSize) * 0.8f;
    const float descentPx = fm.descent >= 0.0f ? fm.descent : static_cast<float>(clampedSize) * 0.2f;

    // Resolve paragraph base direction.
    bool baseRtl = (request.direction == UiTextDirection::Rtl);
    if (request.direction == UiTextDirection::Auto && !utf8.IsEmpty()) {
        const uint8_t* bytes = reinterpret_cast<const uint8_t*>(utf8.Data());
        const size_t len = utf8.Size();
        size_t pos = 0u;
        while (pos < len) {
            const Utf8Decoded dec = DecodeUtf8(bytes, len, pos);
            if (dec.error != Utf8Error::Ok) {
                pos += 1u;
                continue;
            }
            pos += dec.byteLength;
            if (IsRtlStrongCodepoint(dec.codePoint)) {
                baseRtl = true;
                break;
            }
            if (IsLtrStrongCodepoint(dec.codePoint)) {
                baseRtl = false;
                break;
            }
        }
    }

    const bool hasUtf8Errors = !utf8.IsEmpty() && !ValidateUtf8(utf8.Data(), utf8.Size()).IsValid();
    bool hasMissingGlyphs = false;
    bool evictedAny = false;
    bool webHostAvailable = false;
    bool webHasIndexFromOffset = false;
    bool webHasTextClusters = false;
    bool webHasSelectionRects = false;
    const bool isWebRasterizer = (m_rasterizer->BackendKind() == GlyphRasterizerBackend::WebCanvasAdapter);
    if (isWebRasterizer) {
        QueryWebCanvasTextMetricsCaps(webHostAvailable, webHasIndexFromOffset, webHasTextClusters,
                                      webHasSelectionRects);
    }
    bool anyWebNativeClusterApi = false;
    bool anyWebFallback = false;

    Array<UiTextClusterInfo> clusters(allocator);
    Array<UiTextRunInfo> runs(allocator);
    if (!clusters.Reserve(utf8.Size() < 256u ? utf8.Size() + 1u : 256u) || !runs.Reserve(16u)) {
        return Result<void>::Failure(MakeUiError(ErrorCode::OutOfMemory, "paragraph layout array reserve OOM", 6));
    }

    // Working buffers for hard-line cluster advances & visual line building.
    struct RawCluster {
        uint32_t startByte = 0u;
        uint32_t endByte = 0u;
        float advancePx = 0.0f;
        ClusterDirClass dirClass = ClusterDirClass::Neutral;
        bool isLineBreak = false;
        bool breakableAfter = false;
    };
    Array<RawCluster> rawClusters(allocator);
    Array<uint32_t> webEnds(allocator);
    Array<float> webLeading(allocator);
    Array<float> webTrailing(allocator);
    Array<uint8_t> clusterLevels(allocator);
    Array<uint32_t> visualIndices(allocator);

    uint32_t currentLineIndex = 0u;
    float maxObservedLineWidth = 0.0f;

    auto finalizeVisualLine = [&](const RawCluster* lineClusters, size_t count, bool hasTrailingBreak,
                                  const RawCluster* breakCluster) noexcept -> bool {
        const float lineY = static_cast<float>(currentLineIndex) * lineHeightPx;
        if (count == 0u) {
            if (hasTrailingBreak && breakCluster != nullptr) {
                UiTextClusterInfo brk{};
                brk.logicalStartByte = breakCluster->startByte;
                brk.logicalEndByte = breakCluster->endByte;
                brk.lineIndex = currentLineIndex;
                brk.visualOrder = 0u;
                brk.bidiLevel = baseRtl ? 1u : 0u;
                brk.isRtl = baseRtl;
                brk.isLineBreak = true;
                brk.leadingX = 0.0f;
                brk.trailingX = 0.0f;
                brk.minX = 0.0f;
                brk.maxX = 0.0f;
                brk.y = lineY;
                brk.height = lineHeightPx;
                if (clusters.Size() >= clusters.Capacity() &&
                    !clusters.Reserve(clusters.Capacity() * 2u + 16u)) {
                    return false;
                }
                if (!clusters.TryPushBack(brk)) {
                    return false;
                }
            }
            return true;
        }

        clusterLevels.Clear();
        if (!clusterLevels.Reserve(count)) {
            return false;
        }
        const uint8_t baseLevel = baseRtl ? 1u : 0u;
        for (size_t i = 0u; i < count; ++i) {
            const ClusterDirClass dc = lineClusters[i].dirClass;
            uint8_t lvl = baseLevel;
            if (dc == ClusterDirClass::Rtl) {
                lvl = 1u;
            } else if (dc == ClusterDirClass::Ltr) {
                lvl = 0u;
            } else if (dc == ClusterDirClass::Digit) {
                // Digits always read LTR (even inside RTL base paragraphs, level 2 -> even).
                lvl = baseRtl ? 2u : 0u;
            } else {
                lvl = 0xFFu; // Neutral resolved in second pass
            }
            if (!clusterLevels.TryPushBack(lvl)) {
                return false;
            }
        }
        // Resolve neutrals between strong/digit runs against neighboring direction or base direction.
        for (size_t i = 0u; i < count; ++i) {
            if (clusterLevels.Data()[i] != 0xFFu) {
                continue;
            }
            uint8_t prevLvl = baseLevel;
            for (size_t p = i; p > 0u; --p) {
                if (clusterLevels.Data()[p - 1u] != 0xFFu) {
                    prevLvl = clusterLevels.Data()[p - 1u];
                    break;
                }
            }
            uint8_t nextLvl = baseLevel;
            for (size_t n = i + 1u; n < count; ++n) {
                if (clusterLevels.Data()[n] != 0xFFu) {
                    nextLvl = clusterLevels.Data()[n];
                    break;
                }
            }
            clusterLevels.Data()[i] = ((prevLvl & 1u) == (nextLvl & 1u)) ? ((prevLvl & 1u) ? 1u : 0u) : baseLevel;
        }

        // Partition line clusters into contiguous directional runs by level parity (LTR vs RTL).
        struct TempRun {
            size_t startIdx = 0u;
            size_t count = 0u;
            uint8_t level = 0u;
            bool isRtl = false;
            float width = 0.0f;
            float x = 0.0f;
        };
        Array<TempRun> lineRuns(allocator);
        if (!lineRuns.Reserve(8u)) {
            return false;
        }
        for (size_t i = 0u; i < count;) {
            const uint8_t lvl = clusterLevels.Data()[i];
            const bool rtlRun = (lvl & 1u) != 0u;
            size_t j = i + 1u;
            float w = lineClusters[i].advancePx;
            while (j < count && ((clusterLevels.Data()[j] & 1u) != 0u) == rtlRun) {
                w += lineClusters[j].advancePx;
                ++j;
            }
            TempRun tr{};
            tr.startIdx = i;
            tr.count = j - i;
            tr.level = lvl;
            tr.isRtl = rtlRun;
            tr.width = w;
            if (lineRuns.Size() >= lineRuns.Capacity() && !lineRuns.Reserve(lineRuns.Capacity() * 2u + 8u)) {
                return false;
            }
            if (!lineRuns.TryPushBack(tr)) {
                return false;
            }
            i = j;
        }

        // Compute visual left-to-right run ordering:
        // - LTR base: runs placed left-to-right in logical order [0 .. numRuns-1].
        // - RTL base: runs placed left-to-right in reversed logical order [numRuns-1 .. 0].
        const size_t numRuns = lineRuns.Size();
        float penX = 0.0f;
        for (size_t v = 0u; v < numRuns; ++v) {
            const size_t rIdx = baseRtl ? (numRuns - 1u - v) : v;
            lineRuns.Data()[rIdx].x = penX;
            penX += lineRuns.Data()[rIdx].width;
        }
        if (penX > maxObservedLineWidth) {
            maxObservedLineWidth = penX;
        }

        // Emit UiTextClusterInfo in logical order with exact visualOrder, leadingX, trailingX, minX, maxX.
        const uint32_t clusterBaseIdx = static_cast<uint32_t>(clusters.Size());
        if (clusters.Size() + count + (hasTrailingBreak ? 1u : 0u) > clusters.Capacity()) {
            if (!clusters.Reserve(clusters.Size() + count + 16u)) {
                return false;
            }
        }
        for (size_t i = 0u; i < count; ++i) {
            UiTextClusterInfo ci{};
            ci.logicalStartByte = lineClusters[i].startByte;
            ci.logicalEndByte = lineClusters[i].endByte;
            ci.lineIndex = currentLineIndex;
            ci.bidiLevel = clusterLevels.Data()[i];
            ci.isRtl = (ci.bidiLevel & 1u) != 0u;
            ci.y = lineY;
            ci.height = lineHeightPx;
            if (!clusters.TryPushBack(ci)) {
                return false;
            }
        }

        uint32_t nextVisualOrder = 0u;
        for (size_t v = 0u; v < numRuns; ++v) {
            const size_t rIdx = baseRtl ? (numRuns - 1u - v) : v;
            const TempRun& tr = lineRuns.Data()[rIdx];
            if (!tr.isRtl) {
                float cx = tr.x;
                for (size_t k = 0u; k < tr.count; ++k) {
                    const size_t li = tr.startIdx + k;
                    UiTextClusterInfo& ci = clusters.Data()[clusterBaseIdx + li];
                    const float adv = lineClusters[li].advancePx;
                    ci.visualOrder = nextVisualOrder++;
                    ci.minX = cx;
                    ci.maxX = cx + adv;
                    ci.leadingX = ci.minX;
                    ci.trailingX = ci.maxX;
                    cx += adv;
                }
            } else {
                // Inside an RTL run, visual left-to-right order is reversed from logical order:
                // logical last cluster is leftmost, logical first cluster is rightmost (leadingX > trailingX).
                float cx = tr.x;
                for (size_t k = tr.count; k > 0u; --k) {
                    const size_t li = tr.startIdx + (k - 1u);
                    UiTextClusterInfo& ci = clusters.Data()[clusterBaseIdx + li];
                    const float adv = lineClusters[li].advancePx;
                    ci.visualOrder = nextVisualOrder++;
                    ci.minX = cx;
                    ci.maxX = cx + adv;
                    ci.leadingX = ci.maxX;
                    ci.trailingX = ci.minX;
                    cx += adv;
                }
            }
        }

        if (hasTrailingBreak && breakCluster != nullptr) {
            UiTextClusterInfo brk{};
            brk.logicalStartByte = breakCluster->startByte;
            brk.logicalEndByte = breakCluster->endByte;
            brk.lineIndex = currentLineIndex;
            brk.visualOrder = nextVisualOrder;
            brk.bidiLevel = baseLevel;
            brk.isRtl = baseRtl;
            brk.isLineBreak = true;
            brk.leadingX = baseRtl ? 0.0f : penX;
            brk.trailingX = brk.leadingX;
            brk.minX = brk.leadingX;
            brk.maxX = brk.leadingX;
            brk.y = lineY;
            brk.height = lineHeightPx;
            if (!clusters.TryPushBack(brk)) {
                return false;
            }
        }

        // Emit UiTextRunInfo in logical order with explicit visualOrder.
        if (runs.Size() + numRuns > runs.Capacity()) {
            if (!runs.Reserve(runs.Size() + numRuns + 8u)) {
                return false;
            }
        }
        for (size_t r = 0u; r < numRuns; ++r) {
            const TempRun& tr = lineRuns.Data()[r];
            UiTextRunInfo ri{};
            ri.logicalStartByte = lineClusters[tr.startIdx].startByte;
            ri.logicalEndByte = lineClusters[tr.startIdx + tr.count - 1u].endByte;
            ri.lineIndex = currentLineIndex;
            ri.visualOrder = static_cast<uint32_t>(baseRtl ? (numRuns - 1u - r) : r);
            ri.clusterStart = clusterBaseIdx + static_cast<uint32_t>(tr.startIdx);
            ri.clusterCount = static_cast<uint32_t>(tr.count);
            ri.bidiLevel = tr.level;
            ri.isRtl = tr.isRtl;
            ri.x = tr.x;
            ri.y = lineY;
            ri.width = tr.width;
            ri.height = lineHeightPx;
            if (!runs.TryPushBack(ri)) {
                return false;
            }
        }
        return true;
    };

    // Walk hard lines split on \r\n, \n, or \r.
    const uint32_t totalLen = static_cast<uint32_t>(utf8.Size());
    uint32_t pos = 0u;
    bool endedWithHardBreak = false;
    while (pos < totalLen) {
        const uint32_t lineStart = pos;
        uint32_t lineEnd = pos;
        while (lineEnd < totalLen && utf8.Data()[lineEnd] != '\n' && utf8.Data()[lineEnd] != '\r') {
            ++lineEnd;
        }
        uint32_t breakEnd = lineEnd;
        if (breakEnd < totalLen) {
            if (utf8.Data()[breakEnd] == '\r' && breakEnd + 1u < totalLen && utf8.Data()[breakEnd + 1u] == '\n') {
                breakEnd += 2u;
            } else {
                breakEnd += 1u;
            }
        }
        const bool hasBreak = (breakEnd > lineEnd);
        endedWithHardBreak = hasBreak;

        rawClusters.Clear();
        const StringView lineSlice(utf8.Data() + lineStart, lineEnd - lineStart);
        uint32_t relPos = 0u;
        while (relPos < lineSlice.Size()) {
            const uint32_t nextRel = FindNextClusterBoundary(lineSlice, relPos);
            const uint32_t cLen = nextRel > relPos ? (nextRel - relPos) : 1u;
            const StringView clusterView(lineSlice.Data() + relPos, cLen);
            RawCluster rc{};
            rc.startByte = lineStart + relPos;
            rc.endByte = lineStart + relPos + cLen;
            rc.dirClass = ClassifyClusterDirection(clusterView);
            rc.breakableAfter = IsClusterSoftBreakAfter(clusterView);
            if (rawClusters.Size() >= rawClusters.Capacity() &&
                !rawClusters.Reserve(rawClusters.Capacity() * 2u + 32u)) {
                return Result<void>::Failure(MakeUiError(ErrorCode::OutOfMemory, "cluster buffer OOM", 7));
            }
            if (!rawClusters.TryPushBack(rc)) {
                return Result<void>::Failure(MakeUiError(ErrorCode::OutOfMemory, "cluster push OOM", 8));
            }
            relPos += cLen;
        }

        // Measure cluster advances for this hard line.
        bool measuredViaWeb = false;
        if (isWebRasterizer && webHostAvailable && !rawClusters.IsEmpty() && lineSlice.Size() <= 4096u &&
            !hasUtf8Errors) {
            webEnds.Clear();
            webLeading.Clear();
            webTrailing.Clear();
            if (webEnds.Reserve(rawClusters.Size()) && webLeading.Reserve(rawClusters.Size()) &&
                webTrailing.Reserve(rawClusters.Size())) {
                for (size_t i = 0u; i < rawClusters.Size(); ++i) {
                    (void)webEnds.TryPushBack(rawClusters.Data()[i].endByte - lineStart);
                    (void)webLeading.TryPushBack(0.0f);
                    (void)webTrailing.TryPushBack(0.0f);
                }
                bool usedNative = false;
                if (MeasureWebCanvasLineClusters(family, static_cast<uint16_t>(clampedSize), 400u, 0u, fm.scale,
                                                 baseRtl, lineSlice, webEnds.AsSpan(), webLeading.AsSpan(),
                                                 webTrailing.AsSpan(), usedNative)) {
                    measuredViaWeb = true;
                    if (usedNative) {
                        anyWebNativeClusterApi = true;
                    } else {
                        anyWebFallback = true;
                    }
                    for (size_t i = 0u; i < rawClusters.Size(); ++i) {
                        const float spanW = fabsf(webTrailing.Data()[i] - webLeading.Data()[i]);
                        rawClusters.Data()[i].advancePx = spanW;
                    }
                }
            }
        }

        if (!measuredViaWeb) {
            for (size_t i = 0u; i < rawClusters.Size(); ++i) {
                RawCluster& rc = rawClusters.Data()[i];
                const StringView cView(utf8.Data() + rc.startByte, rc.endByte - rc.startByte);
                uint32_t scalarCp = 0xFFFDu;
                const bool scalar = IsScalarFastCluster(cView, scalarCp);
                if (scalar && IsZeroWidthWhitespace(scalarCp)) {
                    rc.advancePx = 0.0f;
                    continue;
                }
                GlyphKey key{};
                key.fontFamilyHash = familyHash;
                key.codepoint = scalar ? scalarCp : 0xFFFCu;
                key.pixelSize = static_cast<uint16_t>(clampedSize);
                key.weight = 400u;
                key.scaleMilli = static_cast<uint16_t>(RoundToInt32(fm.scale * 1000.0f));
                key.style = 0u;
                key.fontVersion = m_fontKeyVersion;
                bool pageEvicted = false;
                AtlasGlyphEntry entry{};
                if (!scalar && m_rasterizer->SupportsTextRuns()) {
                    entry = m_atlas->ResolveRunImpl(key, family, *m_rasterizer, cView,
                                                    rc.dirClass == ClusterDirClass::Rtl, &pageEvicted, 0, true, false);
                } else {
                    const uint8_t* cb = reinterpret_cast<const uint8_t*>(cView.Data());
                    const Utf8Decoded dec = DecodeUtf8(cb, cView.Size(), 0u);
                    key.codepoint = (dec.error == Utf8Error::Ok) ? dec.codePoint : 0xFFFDu;
                    entry = m_atlas->ResolveImpl(key, family, *m_rasterizer, &pageEvicted, {}, false, 0, false, false);
                }
                if (pageEvicted) {
                    evictedAny = true;
                }
                if (entry.isPlaceholder) {
                    hasMissingGlyphs = true;
                }
                rc.advancePx = entry.advancePx > 0 ? static_cast<float>(entry.advancePx) : 0.0f;
            }
        }

        RawCluster brkCluster{};
        brkCluster.startByte = lineEnd;
        brkCluster.endByte = breakEnd;
        brkCluster.isLineBreak = true;

        // Soft wrap into visual lines if maxWidth > 0, never splitting inside a grapheme cluster.
        if (maxWidth > 0.0f && !rawClusters.IsEmpty()) {
            size_t segStart = 0u;
            while (segStart < rawClusters.Size()) {
                float accumW = 0.0f;
                size_t segEnd = segStart;
                size_t lastBreakOpportunity = segStart;
                while (segEnd < rawClusters.Size()) {
                    const float nextW = accumW + rawClusters.Data()[segEnd].advancePx;
                    if (segEnd > segStart && nextW > maxWidth) {
                        break;
                    }
                    accumW = nextW;
                    ++segEnd;
                    if (rawClusters.Data()[segEnd - 1u].breakableAfter) {
                        lastBreakOpportunity = segEnd;
                    }
                }
                if (segEnd < rawClusters.Size() && lastBreakOpportunity > segStart) {
                    segEnd = lastBreakOpportunity;
                }
                const bool isLastSegment = (segEnd >= rawClusters.Size());
                if (!finalizeVisualLine(rawClusters.Data() + segStart, segEnd - segStart,
                                        isLastSegment && hasBreak, &brkCluster)) {
                    return Result<void>::Failure(MakeUiError(ErrorCode::OutOfMemory, "visual line build OOM", 9));
                }
                ++currentLineIndex;
                segStart = segEnd;
            }
        } else {
            if (!finalizeVisualLine(rawClusters.Data(), rawClusters.Size(), hasBreak, &brkCluster)) {
                return Result<void>::Failure(MakeUiError(ErrorCode::OutOfMemory, "hard line build OOM", 10));
            }
            ++currentLineIndex;
        }
        pos = breakEnd;
    }

    if (totalLen == 0u || endedWithHardBreak) {
        ++currentLineIndex;
    }
    if (evictedAny) {
        OnAtlasPageEvicted();
    }

    UiTextLayoutSource resolvedSource = UiTextLayoutSource::AtlasClusterMetrics;
    if (anyWebNativeClusterApi && !anyWebFallback) {
        resolvedSource = UiTextLayoutSource::WebCanvasTextMetrics;
    } else if (anyWebFallback || (isWebRasterizer && webHostAvailable && !webHasSelectionRects && !webHasTextClusters)) {
        resolvedSource = UiTextLayoutSource::WebCanvasPrefixFallback;
    }

    outLayout.layoutEpoch = m_layoutEpoch;
    outLayout.fontVersion = static_cast<uint32_t>(PrimaryFontVersion(clampedSize));
    outLayout.textLengthBytes = totalLen;
    outLayout.lineCount = currentLineIndex;
    outLayout.totalWidthPx = maxObservedLineWidth;
    outLayout.totalHeightPx = static_cast<float>(currentLineIndex) * lineHeightPx;
    outLayout.lineHeightPx = lineHeightPx;
    outLayout.ascentPx = ascentPx;
    outLayout.descentPx = descentPx;
    outLayout.resolvedDirection = baseRtl ? UiTextDirection::Rtl : UiTextDirection::Ltr;
    outLayout.source = resolvedSource;
    outLayout.certifiedShaping = false;
    outLayout.webCanvasClusterApiAvailable = isWebRasterizer && (webHasTextClusters || webHasSelectionRects);
    outLayout.usedWebCanvasFallback = (resolvedSource == UiTextLayoutSource::WebCanvasPrefixFallback);
    outLayout.fromCache = false;
    outLayout.hasMissingGlyphs = hasMissingGlyphs;
    outLayout.hasUtf8Errors = hasUtf8Errors;
    outLayout.runs = std::move(runs);
    outLayout.clusters = std::move(clusters);

    // Store bounded copy into internal cache (skip giant texts > 8 KiB to protect memory budget).
    if (utf8.Size() <= 8192u && m_allocator.IsValid()) {
        uint32_t victim = 0u;
        uint64_t oldestSeq = UINT64_MAX;
        for (uint32_t i = 0u; i < kMaxCachedParagraphLayouts; ++i) {
            if (!m_layoutCache[i].valid) {
                victim = i;
                break;
            }
            if (m_layoutCache[i].lastUseSeq < oldestSeq) {
                oldestSeq = m_layoutCache[i].lastUseSeq;
                victim = i;
            }
        }
        CachedParagraphLayout& slot = m_layoutCache[victim];
        slot.valid = false;
        slot.text = String(m_allocator);
        slot.runs = Array<UiTextRunInfo>(m_allocator);
        slot.clusters = Array<UiTextClusterInfo>(m_allocator);
        bool stored = slot.text.TryAssign(utf8);
        if (stored && outLayout.runs.Size() > 0u) {
            stored = slot.runs.Reserve(outLayout.runs.Size());
            for (size_t i = 0u; stored && i < outLayout.runs.Size(); ++i) {
                stored = slot.runs.TryPushBack(outLayout.runs.Data()[i]);
            }
        }
        if (stored && outLayout.clusters.Size() > 0u) {
            stored = slot.clusters.Reserve(outLayout.clusters.Size());
            for (size_t i = 0u; stored && i < outLayout.clusters.Size(); ++i) {
                stored = slot.clusters.TryPushBack(outLayout.clusters.Data()[i]);
            }
        }
        if (stored) {
            slot.valid = true;
            slot.lastUseSeq = ++m_layoutCacheSeq;
            slot.textHash = textHash;
            slot.layoutEpoch = outLayout.layoutEpoch;
            slot.familyHash = familyHash;
            slot.fontVersion = outLayout.fontVersion;
            slot.pixelSize = clampedSize;
            slot.scaleMilli = scaleMilli;
            slot.maxWidthMilli = maxWidthMilli;
            slot.requestedDirection = request.direction;
            slot.resolvedDirection = outLayout.resolvedDirection;
            slot.source = outLayout.source;
            slot.lineCount = outLayout.lineCount;
            slot.totalWidthPx = outLayout.totalWidthPx;
            slot.totalHeightPx = outLayout.totalHeightPx;
            slot.lineHeightPx = outLayout.lineHeightPx;
            slot.ascentPx = outLayout.ascentPx;
            slot.descentPx = outLayout.descentPx;
            slot.certifiedShaping = false;
            slot.webCanvasClusterApiAvailable = outLayout.webCanvasClusterApiAvailable;
            slot.usedWebCanvasFallback = outLayout.usedWebCanvasFallback;
            slot.hasMissingGlyphs = outLayout.hasMissingGlyphs;
            slot.hasUtf8Errors = outLayout.hasUtf8Errors;
        }
    }

    return Result<void>::Success();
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
