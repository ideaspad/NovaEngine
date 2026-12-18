#include "internal/win32_glyph.hpp"

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <dwrite.h>

namespace nova::ui {
namespace {

template <typename T>
struct ScopedCom {
    T* value = nullptr;
    ScopedCom() noexcept = default;
    ScopedCom(const ScopedCom&) = delete;
    ScopedCom& operator=(const ScopedCom&) = delete;
    ~ScopedCom() {
        if (value != nullptr) {
            value->Release();
        }
    }
};

[[nodiscard]] bool ValidSize(uint16_t size, float scale) noexcept {
    return size > 0u && size <= kMaxGlyphPixelSize && scale >= 0.25f && scale <= 4.0f;
}

[[nodiscard]] bool GlyphError(RasterizedGlyphInfo& info) noexcept {
    info.hostFailed = true;
    return false;
}

// DirectWrite exposes natural antialiasing as three samples. Collapse to linear
// monochrome coverage; subpixel RGB fringes must never enter the reusable atlas.
[[nodiscard]] bool Coverage(IDWriteGlyphRunAnalysis& analysis, const RECT& rect, uint8_t* dst) noexcept {
    uint8_t row[1536];
    for (LONG y = rect.top; y < rect.bottom; ++y) {
        for (LONG x = rect.left; x < rect.right;) {
            const LONG width = rect.right - x > 512 ? 512 : rect.right - x;
            RECT band{x, y, x + width, y + 1};
            if (FAILED(analysis.CreateAlphaTexture(DWRITE_TEXTURE_CLEARTYPE_3x1, &band, row,
                                                   static_cast<UINT32>(width) * 3u))) {
                return false;
            }
            for (LONG i = 0; i < width * 3; i += 3) {
                *dst++ = static_cast<uint8_t>((row[i] + row[i + 1] + row[i + 2] + 1) / 3);
            }
            x += width;
        }
    }
    return true;
}

} // namespace

Win32GlyphRasterizer::~Win32GlyphRasterizer() {
    for (Face& cached : m_faces) {
        if (cached.object != nullptr) {
            static_cast<IDWriteFontFace*>(cached.object)->Release();
        }
    }
    if (m_collection != nullptr) {
        static_cast<IDWriteFontCollection*>(m_collection)->Release();
    }
    if (m_factory != nullptr) {
        static_cast<IDWriteFactory*>(m_factory)->Release();
    }
}

bool Win32GlyphRasterizer::Open() noexcept {
    if (m_factory != nullptr) {
        return true;
    }
    IDWriteFactory* factory = nullptr;
    if (FAILED(DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory),
                                   reinterpret_cast<IUnknown**>(&factory)))) {
        return false;
    }
    IDWriteFontCollection* collection = nullptr;
    if (FAILED(factory->GetSystemFontCollection(&collection))) {
        factory->Release();
        return false;
    }
    m_factory = factory;
    m_collection = collection;
    return true;
}

const Win32GlyphRasterizer::Face* Win32GlyphRasterizer::Resolve(
    StringView family, uint16_t weight, uint8_t style, uint32_t cp, uint16_t& glyph, bool& failed) const noexcept {
    failed = true;
    auto* collection = static_cast<IDWriteFontCollection*>(m_collection);
    if (!collection || family.Size() > 512 || (family.Size() && memchr(family.Data(), 0, family.Size()))) {
        return nullptr;
    }
    wchar_t requested[513]{};
    if (family.Size() && !MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, family.Data(),
                                              static_cast<int>(family.Size()), requested, 512)) {
        return nullptr;
    }
    const wchar_t* names[]{requested, L"Segoe UI", L"Microsoft YaHei", L"SimSun", L"Segoe UI Symbol"};
    const uint32_t w = weight >= 1u && weight <= 999u ? weight : 400u;
    const auto s = style != 0u ? DWRITE_FONT_STYLE_ITALIC : DWRITE_FONT_STYLE_NORMAL;
    for (const wchar_t* name : names) {
        if (!*name) {
            continue;
        }
        BOOL exists = FALSE;
        UINT32 index = 0;
        if (FAILED(collection->FindFamilyName(name, &index, &exists))) {
            return nullptr;
        }
        if (!exists) {
            continue;
        }
        if (index >= (1u << 20)) {
            return nullptr;
        }
        const uint32_t id = (index << 12u) | (w << 2u) | static_cast<uint32_t>(s);
        const Face* found = nullptr;
        for (const Face& cached : m_faces) {
            if (cached.identity == id) {
                found = &cached;
                break;
            }
        }
        if (!found) {
            ScopedCom<IDWriteFontFamily> fonts;
            ScopedCom<IDWriteFont> font;
            IDWriteFontFace* face = nullptr;
            if (FAILED(collection->GetFontFamily(index, &fonts.value)) ||
                FAILED(fonts.value->GetFirstMatchingFont(static_cast<DWRITE_FONT_WEIGHT>(w), DWRITE_FONT_STRETCH_NORMAL,
                                                         s, &font.value)) ||
                FAILED(font.value->CreateFontFace(&face))) {
                return nullptr;
            }
            Face& slot = m_faces[m_cursor++ % 8u];
            if (slot.object != nullptr) {
                static_cast<IDWriteFontFace*>(slot.object)->Release();
            }
            slot = {face, id};
            found = &slot;
        }
        if (FAILED(static_cast<IDWriteFontFace*>(found->object)->GetGlyphIndices(&cp, 1, &glyph))) {
            return nullptr;
        }
        if (glyph != 0) {
            failed = false;
            return found;
        }
    }
    failed = false;
    return nullptr;
}

FontFaceMetrics Win32GlyphRasterizer::QueryFaceMetrics(StringView family, uint16_t pixelSize, uint16_t weight,
                                                       float scale) const noexcept {
    FontFaceMetrics result{};
    result.actualFontId = 0;
    uint16_t glyph = 0;
    bool failed = false;
    if (!ValidSize(pixelSize, scale)) {
        return result;
    }
    const Face* found = Resolve(family, weight, 0, 'M', glyph, failed);
    if (!found) {
        return result;
    }
    DWRITE_FONT_METRICS metrics{};
    static_cast<IDWriteFontFace*>(found->object)->GetMetrics(&metrics);
    if (metrics.designUnitsPerEm == 0) {
        return result;
    }
    const float k = static_cast<float>(pixelSize) * scale / metrics.designUnitsPerEm;
    result.pixelSize = pixelSize;
    result.scale = scale;
    result.ascent = metrics.ascent * k;
    result.descent = metrics.descent * k;
    result.lineSpacing = (metrics.ascent + metrics.descent + metrics.lineGap) * k;
    result.xHeight = metrics.xHeight * k;
    result.underlinePosition = -metrics.underlinePosition * k;
    result.underlineThickness = metrics.underlineThickness * k;
    result.actualFontId = found->identity;
    return result;
}

bool Win32GlyphRasterizer::RasterizeGlyph(const GlyphRasterizeRequest& request, Span<uint8_t> pixels,
                                          RasterizedGlyphInfo& info) noexcept {
    info = {};
    const uint32_t cp = request.codepoint;
    if (!cp || cp > 0x10ffffu || (cp >= 0xd800u && cp <= 0xdfffu)) {
        return false;
    }
    if (!m_factory || !ValidSize(request.pixelSize, request.scale)) {
        return GlyphError(info);
    }
    info.actualScale = request.scale;
    uint16_t glyph = 0;
    bool failed = false;
    const bool zero = IsZeroWidthWhitespace(cp);
    const Face* found = Resolve(request.family, request.weight, request.style, zero || cp == 9u ? 32u : cp,
                                glyph, failed);
    if (!found) {
        info.hostFailed = failed;
        return false;
    }
    auto* face = static_cast<IDWriteFontFace*>(found->object);
    DWRITE_FONT_METRICS fm{};
    face->GetMetrics(&fm);
    DWRITE_GLYPH_METRICS gm{};
    if (!fm.designUnitsPerEm || FAILED(face->GetDesignGlyphMetrics(&glyph, 1, &gm))) {
        return GlyphError(info);
    }
    info.actualFontId = found->identity;
    const float size = request.pixelSize * request.scale;
    const float advance = size * static_cast<float>(gm.advanceWidth) / fm.designUnitsPerEm;
    info.advancePx = zero ? 0 : static_cast<int32_t>(advance * (cp == 9u ? 4.0f : 1.0f) + 0.5f);
    if (zero || cp == 9u || cp == 32u || cp == 0xa0u || cp == 0x3000u || (cp >= 0x2000u && cp <= 0x200au)) {
        info.isWhitespace = true;
        info.found = true;
        return true;
    }
    const DWRITE_GLYPH_RUN run{face, size, 1u, &glyph, &advance, nullptr, FALSE, 0u};
    ScopedCom<IDWriteGlyphRunAnalysis> analysis;
    RECT bounds{};
    if (FAILED(static_cast<IDWriteFactory*>(m_factory)->CreateGlyphRunAnalysis(
            &run, 1.0f, nullptr, DWRITE_RENDERING_MODE_NATURAL_SYMMETRIC, DWRITE_MEASURING_MODE_NATURAL,
            0.0f, 0.0f, &analysis.value)) ||
        FAILED(analysis.value->GetAlphaTextureBounds(DWRITE_TEXTURE_CLEARTYPE_3x1, &bounds))) {
        return GlyphError(info);
    }
    info.bitmapWidth = bounds.right - bounds.left;
    info.bitmapHeight = bounds.bottom - bounds.top;
    info.bearingX = bounds.left;
    info.bearingY = -bounds.top;
    if (info.bitmapWidth <= 0 || info.bitmapHeight <= 0 ||
        static_cast<uint64_t>(info.bitmapWidth) * static_cast<uint64_t>(info.bitmapHeight) > pixels.Size() ||
        !Coverage(*analysis.value, bounds, pixels.Data())) {
        return GlyphError(info);
    }
    info.found = true;
    return true;
}

} // namespace nova::ui
