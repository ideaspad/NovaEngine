#include "internal/win32_glyph.hpp"

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <dwrite.h>
#include <dwrite_1.h>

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

// DirectWrite supplies visual-order, font-fallback-aware glyph runs. Measure
// ink overhangs in pass one and composite coverage in pass two. A text layout
// can include multiple faces and combining marks at the same pen location.
class RunRenderer final : public IDWriteTextRenderer {
public:
    explicit RunRenderer(IDWriteFactory* owner) noexcept : factory(owner) {}
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID iid, void** out) override {
        if (!out) return E_POINTER;
        *out = nullptr;
        if (iid != __uuidof(IUnknown) && iid != __uuidof(IDWriteTextRenderer) &&
            iid != __uuidof(IDWritePixelSnapping)) return E_NOINTERFACE;
        *out = static_cast<IDWriteTextRenderer*>(this);
        AddRef();
        return S_OK;
    }
    // Borrowed by the synchronous layout Draw call only.
    ULONG STDMETHODCALLTYPE AddRef() override { return ++references; }
    ULONG STDMETHODCALLTYPE Release() override { return --references; }
    HRESULT STDMETHODCALLTYPE IsPixelSnappingDisabled(void*, BOOL* disabled) override {
        *disabled = TRUE;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE GetCurrentTransform(void*, DWRITE_MATRIX* matrix) override {
        *matrix = {1, 0, 0, 1, 0, 0};
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE GetPixelsPerDip(void*, FLOAT* value) override {
        *value = 1.0f;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE DrawUnderline(void*, FLOAT, FLOAT, const DWRITE_UNDERLINE*, IUnknown*) override {
        return E_NOTIMPL;
    }
    HRESULT STDMETHODCALLTYPE DrawStrikethrough(void*, FLOAT, FLOAT, const DWRITE_STRIKETHROUGH*, IUnknown*) override {
        return E_NOTIMPL;
    }
    HRESULT STDMETHODCALLTYPE DrawInlineObject(void*, FLOAT, FLOAT, IDWriteInlineObject*, BOOL, BOOL, IUnknown*) override {
        return E_NOTIMPL;
    }
    HRESULT STDMETHODCALLTYPE DrawGlyphRun(void*, FLOAT x, FLOAT y, DWRITE_MEASURING_MODE mode,
        const DWRITE_GLYPH_RUN* run, const DWRITE_GLYPH_RUN_DESCRIPTION*, IUnknown*) override {
        ScopedCom<IDWriteGlyphRunAnalysis> analysis;
        RECT rect{};
        if (!run || !run->glyphCount) return S_OK;
        // DirectWrite can successfully render .notdef. Ink alone must not
        // qualify a candidate locale that needs this entire shaping run.
        if (!run->glyphIndices) return E_FAIL;
        for (UINT32 i = 0; i < run->glyphCount; ++i) {
            if (run->glyphIndices[i] == 0) {
                missing = true;
                return S_OK;
            }
        }
        if (FAILED(factory->CreateGlyphRunAnalysis(run, 1.0f, nullptr, DWRITE_RENDERING_MODE_NATURAL_SYMMETRIC,
                    mode, x, y, &analysis.value)) ||
            FAILED(analysis.value->GetAlphaTextureBounds(DWRITE_TEXTURE_CLEARTYPE_3x1, &rect))) return E_FAIL;
        if (rect.right <= rect.left || rect.bottom <= rect.top) return S_OK;
        if (!pixels) {
            if (!seen || bounds.left > rect.left) bounds.left = rect.left;
            if (!seen || bounds.top > rect.top) bounds.top = rect.top;
            if (!seen || bounds.right < rect.right) bounds.right = rect.right;
            if (!seen || bounds.bottom < rect.bottom) bounds.bottom = rect.bottom;
            seen = true;
            return S_OK;
        }
        if (rect.left < bounds.left || rect.top < bounds.top || rect.right > bounds.right ||
            rect.bottom > bounds.bottom) return E_FAIL;
        uint8_t band[256];
        for (LONG row = rect.top; row < rect.bottom; ++row) {
            for (LONG col = rect.left; col < rect.right;) {
                const LONG n = rect.right - col > 256 ? 256 : rect.right - col;
                const RECT fragment{col, row, col + n, row + 1};
                if (!Coverage(*analysis.value, fragment, band)) return E_FAIL;
                auto* dest = pixels + (row - bounds.top) * (bounds.right - bounds.left) + (col - bounds.left);
                for (LONG i = 0; i < n; ++i) {
                    dest[i] = static_cast<uint8_t>(band[i] + ((255 - band[i]) * dest[i] + 127) / 255);
                }
                col += n;
            }
        }
        return S_OK;
    }
    IDWriteFactory* factory;
    RECT bounds{};
    uint8_t* pixels = nullptr;
    bool seen = false;
    bool missing = false;
    ULONG references = 1;
};

bool DrawRun(IDWriteFactory* factory, IDWriteFontCollection* fonts, const GlyphRasterizeRequest& req,
             Span<uint8_t> pixels, RasterizedGlyphInfo& info) noexcept {
    if (!req.runUtf8.Data() || req.runUtf8.Size() > 4096u || req.family.Size() > 512u ||
        (req.family.Size() && (!req.family.Data() || memchr(req.family.Data(), 0, req.family.Size())))) {
        return GlyphError(info);
    }
    wchar_t requested[513]{};
    if (req.family.Size() && !MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, req.family.Data(),
                                                 static_cast<int>(req.family.Size()), requested, 512)) {
        return GlyphError(info);
    }
    BOOL exists = FALSE;
    UINT32 index = 0;
    if (*requested && FAILED(fonts->FindFamilyName(requested, &index, &exists))) return GlyphError(info);
    const auto weight = static_cast<DWRITE_FONT_WEIGHT>(req.weight && req.weight < 1000 ? req.weight : 400u);
    const auto style = req.style ? DWRITE_FONT_STYLE_ITALIC : DWRITE_FONT_STYLE_NORMAL;
    ScopedCom<IDWriteTextFormat> format;
    if (FAILED(factory->CreateTextFormat(exists ? requested : L"Segoe UI", fonts, weight, style,
               DWRITE_FONT_STRETCH_NORMAL, req.pixelSize * req.scale, L"", &format.value)) ||
        FAILED(format.value->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP)) ||
        FAILED(format.value->SetReadingDirection(req.runRtl ? DWRITE_READING_DIRECTION_RIGHT_TO_LEFT :
                                                               DWRITE_READING_DIRECTION_LEFT_TO_RIGHT)) ||
        FAILED(format.value->SetTextAlignment(req.runRtl ? DWRITE_TEXT_ALIGNMENT_TRAILING :
                                                           DWRITE_TEXT_ALIGNMENT_LEADING))) return GlyphError(info);
    const int n = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, req.runUtf8.Data(),
                                      static_cast<int>(req.runUtf8.Size()), nullptr, 0);
    if (!n || n > 1024) return GlyphError(info);
    // Bounded input for one atlas rectangle. Never split a long UTF-16 cluster.
    wchar_t text[1024];
    ScopedCom<IDWriteTextLayout> layout;
    const bool ok = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, req.runUtf8.Data(),
                        static_cast<int>(req.runUtf8.Size()), text, n) == n &&
                    SUCCEEDED(factory->CreateTextLayout(text, static_cast<UINT32>(n), format.value,
                                                         8192.0f, 4096.0f, &layout.value));
    if (!ok) return GlyphError(info);
    if (req.letterSpacingPx) {
        ScopedCom<IDWriteTextLayout1> spaced;
        if (FAILED(layout.value->QueryInterface(__uuidof(IDWriteTextLayout1),
                                                 reinterpret_cast<void**>(&spaced.value))) ||
            FAILED(spaced.value->SetCharacterSpacing(0.0f, static_cast<float>(req.letterSpacingPx), 0.0f,
                                                      DWRITE_TEXT_RANGE{0, static_cast<UINT32>(n)}))) {
            return GlyphError(info);
        }
    }
    DWRITE_TEXT_METRICS metrics{};
    DWRITE_LINE_METRICS line{};
    UINT32 count = 0;
    if (FAILED(layout.value->GetMetrics(&metrics)) || metrics.lineCount != 1 ||
        FAILED(layout.value->GetLineMetrics(&line, 1, &count)) || count != 1) return GlyphError(info);
    RunRenderer renderer(factory);
    if (FAILED(layout.value->Draw(nullptr, &renderer, 0, -line.baseline))) return GlyphError(info);
    if (renderer.missing) return false;
    info.advancePx = static_cast<int32_t>(metrics.widthIncludingTrailingWhitespace + 0.5f);
    if (req.letterSpacingPx && renderer.seen && info.advancePx <= 0) return GlyphError(info);
    if (!renderer.seen) {
        // An explicit RTL paragraph may contain a standalone space or a
        // direction mark. These have layout metrics without a bitmap.
        for (int i = 0; i < n; ++i) {
            const auto cp = text[i];
            if (cp != 9 && cp != 32 && cp != 160 && cp != 0x3000 && cp != 0xfeff &&
                !(cp >= 0x2000 && cp <= 0x200f) && !(cp >= 0x202a && cp <= 0x202f) &&
                !(cp >= 0x2066 && cp <= 0x2069)) return false;
        }
        info.found = true;
        info.isWhitespace = true;
        return true;
    }
    info.bitmapWidth = renderer.bounds.right - renderer.bounds.left;
    info.bitmapHeight = renderer.bounds.bottom - renderer.bounds.top;
    // Even a maximum-sized page needs padding on both edges.
    if (req.letterSpacingPx && (info.bitmapWidth > 4094 || info.bitmapHeight > 4094)) return GlyphError(info);
    info.bearingX = renderer.bounds.left;
    info.bearingY = -renderer.bounds.top;
    info.actualFontId = exists ? (index + 1u) : 1u;
    const uint64_t bytes = static_cast<uint64_t>(info.bitmapWidth) * static_cast<uint64_t>(info.bitmapHeight);
    if (bytes > pixels.Size() || !pixels.Data()) return GlyphError(info);
    renderer.pixels = pixels.Data();
    memset(renderer.pixels, 0, static_cast<size_t>(bytes));
    if (FAILED(layout.value->Draw(nullptr, &renderer, 0, -line.baseline))) return GlyphError(info);
    info.found = true;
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
    // The scalar path still needs host fonts for Hangul and Kana. The UI
    // family may be a logical project alias with no system registration.
    const bool hangul = cp >= 0xac00 && cp <= 0xd7a3;
    const bool kana = (cp >= 0x3040 && cp <= 0x30ff) || (cp >= 0xff66 && cp <= 0xff9f);
    const wchar_t* names[]{requested, hangul ? L"Malgun Gothic" : L"", kana ? L"Yu Gothic UI" : L"",
                           L"Segoe UI", L"Microsoft YaHei", L"SimSun", L"Segoe UI Symbol", L"Segoe UI Emoji",
                           L"Malgun Gothic", L"Yu Gothic", L"MS Gothic"};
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
    const uint32_t cp = request.runUtf8.IsEmpty() ? request.codepoint : 0xFFFCu;
    if (!cp || cp > 0x10ffffu || (cp >= 0xd800u && cp <= 0xdfffu)) {
        return false;
    }
    if (!request.IsValidRunSpacing() || !m_factory || !ValidSize(request.pixelSize, request.scale)) {
        return GlyphError(info);
    }
    info.actualScale = request.scale;
    if (!request.runUtf8.IsEmpty()) {
        const bool ok = DrawRun(static_cast<IDWriteFactory*>(m_factory), static_cast<IDWriteFontCollection*>(m_collection),
                                request, pixels, info);
        if (ok) info.appliedLetterSpacingPx = request.letterSpacingPx;
        return ok;
    }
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
