#include "internal/win32_glyph.hpp"

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <dwrite.h>
#include <dwrite_1.h>
#include <dwrite_2.h>
#include <dwrite_3.h>
#include <math.h>
#include <string.h>

namespace nova::ui {
namespace {

constexpr size_t kMaxLayoutUtf8Bytes = 65536u;

[[nodiscard]] constexpr bool IsWin32ZeroWidthControl(uint32_t cp) noexcept {
    return cp == 0x061Cu || cp == 0x200Eu || cp == 0x200Fu || cp == 0x2060u ||
           (cp >= 0x202Au && cp <= 0x202Eu) || (cp >= 0x2066u && cp <= 0x2069u);
}

[[nodiscard]] constexpr bool IsWin32CombiningMark(uint32_t cp) noexcept {
    if (cp >= 0x0300u && cp <= 0x036Fu) return true;
    if (cp >= 0x0483u && cp <= 0x0489u) return true;
    if (cp >= 0x0591u && cp <= 0x05BDu) return true;
    if (cp == 0x05BFu || cp == 0x05C1u || cp == 0x05C2u || cp == 0x05C4u || cp == 0x05C5u || cp == 0x05C7u) {
        return true;
    }
    if (cp >= 0x0610u && cp <= 0x061Au) return true;
    if (cp >= 0x064Bu && cp <= 0x065Fu) return true;
    if (cp == 0x0670u) return true;
    if (cp >= 0x06D6u && cp <= 0x06EDu && cp != 0x06DDu && cp != 0x06DEu && cp != 0x06E5u && cp != 0x06E6u &&
        cp != 0x06E9u) {
        return true;
    }
    if ((cp >= 0x0900u && cp <= 0x0903u) || (cp >= 0x093Au && cp <= 0x094Fu) ||
        (cp >= 0x0951u && cp <= 0x0957u) || cp == 0x0962u || cp == 0x0963u) {
        return true;
    }
    if (cp == 0x09CDu || cp == 0x0ACDu || cp == 0x0B4Du || cp == 0x0C4Du || cp == 0x0D4Du) return true;
    if (cp == 0x0E31u || (cp >= 0x0E34u && cp <= 0x0E3Au) || (cp >= 0x0E47u && cp <= 0x0E4Eu)) return true;
    if ((cp >= 0x1AB0u && cp <= 0x1AFFu) || (cp >= 0x1DC0u && cp <= 0x1DFFu) ||
        (cp >= 0x20D0u && cp <= 0x20FFu) || cp == 0x3099u || cp == 0x309Au ||
        (cp >= 0xFE20u && cp <= 0xFE2Fu)) {
        return true;
    }
    return false;
}

[[nodiscard]] constexpr bool IsWin32StrongRtl(uint32_t cp) noexcept {
    if (cp == 0x200Fu || cp == 0x061Cu) return true;
    if (IsWin32CombiningMark(cp)) return false;
    if ((cp >= 0x0660u && cp <= 0x0669u) || (cp >= 0x06F0u && cp <= 0x06F9u) ||
        cp == 0x060Cu || cp == 0x066Au || cp == 0x066Bu || cp == 0x066Cu ||
        (cp >= 0x0600u && cp <= 0x0605u)) {
        return false;
    }
    if ((cp >= 0x0590u && cp <= 0x05FFu) || (cp >= 0xFB1Du && cp <= 0xFB4Fu)) return true;
    if ((cp >= 0x0600u && cp <= 0x06FFu) || (cp >= 0x0700u && cp <= 0x07BFu) ||
        (cp >= 0x08A0u && cp <= 0x08FFu) || (cp >= 0xFB50u && cp <= 0xFDFFu) ||
        (cp >= 0xFE70u && cp <= 0xFEFEu) || (cp >= 0x10800u && cp <= 0x10FFFu) ||
        (cp >= 0x1E800u && cp <= 0x1EEFFu)) {
        return true;
    }
    return false;
}

[[nodiscard]] constexpr bool IsWin32StrongLtr(uint32_t cp) noexcept {
    if (cp == 0x200Eu) return true;
    if (IsWin32CombiningMark(cp)) return false;
    if ((cp >= 'A' && cp <= 'Z') || (cp >= 'a' && cp <= 'z') ||
        (cp >= 0x00C0u && cp <= 0x024Fu) || (cp >= 0x1E00u && cp <= 0x1EFFu)) {
        return true;
    }
    if ((cp >= 0x0370u && cp <= 0x058Fu) || (cp >= 0x0900u && cp <= 0x1DFFu)) {
        return true;
    }
    if ((cp >= 0x3040u && cp <= 0x30FFu) || (cp >= 0x3100u && cp <= 0x31FFu) ||
        (cp >= 0x3400u && cp <= 0x4DBFu) || (cp >= 0x4E00u && cp <= 0x9FFFu) ||
        (cp >= 0xAC00u && cp <= 0xD7AFu) || (cp >= 0xF900u && cp <= 0xFAFFu) ||
        (cp >= 0x20000u && cp <= 0x2FA1Fu)) {
        return true;
    }
    return false;
}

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

[[nodiscard]] uint8_t FloatToByte(float v) noexcept {
    if (!(v > 0.0f)) {
        return 0u;
    }
    if (v >= 1.0f) {
        return 255u;
    }
    return static_cast<uint8_t>(v * 255.0f + 0.5f);
}

[[nodiscard]] uint32_t MapGlyphImageFormats(DWRITE_GLYPH_IMAGE_FORMATS formats) noexcept {
    uint32_t mask = 0u;
    if ((formats & DWRITE_GLYPH_IMAGE_FORMATS_TRUETYPE) != 0) {
        mask |= static_cast<uint32_t>(ColorGlyphFormat::TrueType);
    }
    if ((formats & DWRITE_GLYPH_IMAGE_FORMATS_CFF) != 0) {
        mask |= static_cast<uint32_t>(ColorGlyphFormat::Cff);
    }
    if ((formats & DWRITE_GLYPH_IMAGE_FORMATS_COLR) != 0) {
        mask |= static_cast<uint32_t>(ColorGlyphFormat::Colr);
    }
    if ((formats & DWRITE_GLYPH_IMAGE_FORMATS_SVG) != 0) {
        mask |= static_cast<uint32_t>(ColorGlyphFormat::Svg);
    }
    if ((formats & DWRITE_GLYPH_IMAGE_FORMATS_PNG) != 0) {
        mask |= static_cast<uint32_t>(ColorGlyphFormat::Png);
    }
    if ((formats & DWRITE_GLYPH_IMAGE_FORMATS_JPEG) != 0) {
        mask |= static_cast<uint32_t>(ColorGlyphFormat::Jpeg);
    }
    if ((formats & DWRITE_GLYPH_IMAGE_FORMATS_TIFF) != 0) {
        mask |= static_cast<uint32_t>(ColorGlyphFormat::Tiff);
    }
    if ((formats & DWRITE_GLYPH_IMAGE_FORMATS_PREMULTIPLIED_B8G8R8A8) != 0) {
        mask |= static_cast<uint32_t>(ColorGlyphFormat::PremultipliedB8G8R8A8);
    }
#ifdef DWRITE_GLYPH_IMAGE_FORMATS_COLR_PAINT_TREE
    if ((formats & DWRITE_GLYPH_IMAGE_FORMATS_COLR_PAINT_TREE) != 0) {
        mask |= static_cast<uint32_t>(ColorGlyphFormat::ColrPaintTree);
    }
#endif
    return mask;
}

[[nodiscard]] DWRITE_GLYPH_IMAGE_FORMATS AllDesiredColorFormats() noexcept {
    DWRITE_GLYPH_IMAGE_FORMATS desired =
        DWRITE_GLYPH_IMAGE_FORMATS_TRUETYPE | DWRITE_GLYPH_IMAGE_FORMATS_CFF | DWRITE_GLYPH_IMAGE_FORMATS_COLR |
        DWRITE_GLYPH_IMAGE_FORMATS_SVG | DWRITE_GLYPH_IMAGE_FORMATS_PNG | DWRITE_GLYPH_IMAGE_FORMATS_JPEG |
        DWRITE_GLYPH_IMAGE_FORMATS_TIFF | DWRITE_GLYPH_IMAGE_FORMATS_PREMULTIPLIED_B8G8R8A8;
    return desired;
}

[[nodiscard]] bool EncodeCodepointToUtf8(uint32_t cp, char out[4], size_t& outLen) noexcept {
    if (cp == 0u || cp > 0x10FFFFu || (cp >= 0xD800u && cp <= 0xDFFFu)) {
        outLen = 0u;
        return false;
    }
    if (cp <= 0x7Fu) {
        out[0] = static_cast<char>(cp);
        outLen = 1u;
    } else if (cp <= 0x7FFu) {
        out[0] = static_cast<char>(0xC0u | (cp >> 6u));
        out[1] = static_cast<char>(0x80u | (cp & 0x3Fu));
        outLen = 2u;
    } else if (cp <= 0xFFFFu) {
        out[0] = static_cast<char>(0xE0u | (cp >> 12u));
        out[1] = static_cast<char>(0x80u | ((cp >> 6u) & 0x3Fu));
        out[2] = static_cast<char>(0x80u | (cp & 0x3Fu));
        outLen = 3u;
    } else {
        out[0] = static_cast<char>(0xF0u | (cp >> 18u));
        out[1] = static_cast<char>(0x80u | ((cp >> 12u) & 0x3Fu));
        out[2] = static_cast<char>(0x80u | ((cp >> 6u) & 0x3Fu));
        out[3] = static_cast<char>(0x80u | (cp & 0x3Fu));
        outLen = 4u;
    }
    return true;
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

// Inspects whether a DirectWrite glyph run has color layers using IDWriteFactory4
// (DWRITE_GLYPH_IMAGE_FORMATS) with graceful fallback to IDWriteFactory2 COLR.
void InspectRunColorGlyphs(IDWriteFactory* factory, float originX, float originY, const DWRITE_GLYPH_RUN* run,
                           const DWRITE_GLYPH_RUN_DESCRIPTION* desc, DWRITE_MEASURING_MODE mode,
                           ColorGlyphReport& report, uint32_t& outRunFormats, uint32_t& outRunLayers) noexcept {
    outRunFormats = 0u;
    outRunLayers = 0u;
    if (!factory || !run || !run->glyphCount) {
        return;
    }
    ScopedCom<IDWriteFactory4> factory4;
    if (SUCCEEDED(factory->QueryInterface(__uuidof(IDWriteFactory4), reinterpret_cast<void**>(&factory4.value))) &&
        factory4.value != nullptr) {
        ScopedCom<IDWriteColorGlyphRunEnumerator1> layers;
        const D2D1_POINT_2F origin{originX, originY};
        const HRESULT hr = factory4.value->TranslateColorGlyphRun(origin, run, desc, AllDesiredColorFormats(), mode,
                                                                  nullptr, 0u, &layers.value);
        if (hr == DWRITE_E_NOCOLOR) {
            return;
        }
        if (SUCCEEDED(hr) && layers.value != nullptr) {
            BOOL hasRun = FALSE;
            while (SUCCEEDED(layers.value->MoveNext(&hasRun)) && hasRun) {
                const DWRITE_COLOR_GLYPH_RUN1* colorRun = nullptr;
                if (FAILED(layers.value->GetCurrentRun(&colorRun)) || !colorRun) {
                    break;
                }
                const uint32_t fmtMask = MapGlyphImageFormats(colorRun->glyphImageFormat);
                outRunFormats |= fmtMask;
                report.detectedFormats |= fmtMask;
                ++outRunLayers;
                ++report.colorLayerCount;
            }
            if (outRunLayers > 0u) {
                report.hasColorGlyphs = true;
                ++report.colorRunCount;
            }
            return;
        }
    }

    // Fallback to IDWriteFactory2 COLR v0 enumeration when Factory4 is unavailable.
    ScopedCom<IDWriteFactory2> factory2;
    if (SUCCEEDED(factory->QueryInterface(__uuidof(IDWriteFactory2), reinterpret_cast<void**>(&factory2.value))) &&
        factory2.value != nullptr) {
        ScopedCom<IDWriteColorGlyphRunEnumerator> layers;
        const HRESULT hr = factory2.value->TranslateColorGlyphRun(originX, originY, run, desc, mode, nullptr, 0u,
                                                                  &layers.value);
        if (hr == DWRITE_E_NOCOLOR) {
            return;
        }
        if (SUCCEEDED(hr) && layers.value != nullptr) {
            BOOL hasRun = FALSE;
            while (SUCCEEDED(layers.value->MoveNext(&hasRun)) && hasRun) {
                const DWRITE_COLOR_GLYPH_RUN* colorRun = nullptr;
                if (FAILED(layers.value->GetCurrentRun(&colorRun)) || !colorRun) {
                    break;
                }
                const uint32_t colrMask = static_cast<uint32_t>(ColorGlyphFormat::Colr);
                outRunFormats |= colrMask;
                report.detectedFormats |= colrMask;
                ++outRunLayers;
                ++report.colorLayerCount;
            }
            if (outRunLayers > 0u) {
                report.hasColorGlyphs = true;
                report.usedColrFallback = true;
                ++report.colorRunCount;
            }
        }
    }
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

// Two-pass RGBA8 premultiplied color-glyph renderer using DirectWrite COLR layers
// (IDWriteFactory4 with IDWriteFactory2 COLR fallback). Monochrome runs in mixed
// text+emoji runs are composited as premultiplied white coverage.
class ColorRunRenderer final : public IDWriteTextRenderer {
public:
    explicit ColorRunRenderer(IDWriteFactory* owner) noexcept : factory(owner) {}
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID iid, void** out) override {
        if (!out) return E_POINTER;
        *out = nullptr;
        if (iid != __uuidof(IUnknown) && iid != __uuidof(IDWriteTextRenderer) &&
            iid != __uuidof(IDWritePixelSnapping)) return E_NOINTERFACE;
        *out = static_cast<IDWriteTextRenderer*>(this);
        AddRef();
        return S_OK;
    }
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

    HRESULT RenderVectorLayer(const DWRITE_GLYPH_RUN* layerRun, FLOAT originX, FLOAT originY,
                              DWRITE_MEASURING_MODE mode, uint8_t colorR, uint8_t colorG, uint8_t colorB,
                              uint8_t colorA) noexcept {
        if (!layerRun || !layerRun->glyphCount) {
            return S_OK;
        }
        ScopedCom<IDWriteGlyphRunAnalysis> analysis;
        RECT rect{};
        if (FAILED(factory->CreateGlyphRunAnalysis(layerRun, 1.0f, nullptr, DWRITE_RENDERING_MODE_NATURAL_SYMMETRIC,
                                                   mode, originX, originY, &analysis.value)) ||
            FAILED(analysis.value->GetAlphaTextureBounds(DWRITE_TEXTURE_CLEARTYPE_3x1, &rect))) {
            return E_FAIL;
        }
        if (rect.right <= rect.left || rect.bottom <= rect.top) {
            return S_OK;
        }
        if (!rgbaPixels) {
            if (!seen || bounds.left > rect.left) bounds.left = rect.left;
            if (!seen || bounds.top > rect.top) bounds.top = rect.top;
            if (!seen || bounds.right < rect.right) bounds.right = rect.right;
            if (!seen || bounds.bottom < rect.bottom) bounds.bottom = rect.bottom;
            seen = true;
            return S_OK;
        }
        if (rect.left < bounds.left || rect.top < bounds.top || rect.right > bounds.right ||
            rect.bottom > bounds.bottom) {
            return E_FAIL;
        }
        const LONG widthPx = bounds.right - bounds.left;
        uint8_t band[256];
        for (LONG row = rect.top; row < rect.bottom; ++row) {
            for (LONG col = rect.left; col < rect.right;) {
                const LONG n = rect.right - col > 256 ? 256 : rect.right - col;
                const RECT fragment{col, row, col + n, row + 1};
                if (!Coverage(*analysis.value, fragment, band)) {
                    return E_FAIL;
                }
                uint8_t* dest = rgbaPixels + ((row - bounds.top) * widthPx + (col - bounds.left)) * 4;
                for (LONG i = 0; i < n; ++i) {
                    const uint32_t cov = band[i];
                    if (cov == 0u) {
                        continue;
                    }
                    // Premultiplied source = (R*A*cov, G*A*cov, B*A*cov, A*cov).
                    const uint32_t srcA = (cov * colorA + 127u) / 255u;
                    const uint32_t srcR = (colorR * srcA + 127u) / 255u;
                    const uint32_t srcG = (colorG * srcA + 127u) / 255u;
                    const uint32_t srcB = (colorB * srcA + 127u) / 255u;
                    const uint32_t invA = 255u - srcA;
                    uint8_t* px = dest + i * 4;
                    const uint32_t outR = srcR + (static_cast<uint32_t>(px[0]) * invA + 127u) / 255u;
                    const uint32_t outG = srcG + (static_cast<uint32_t>(px[1]) * invA + 127u) / 255u;
                    const uint32_t outB = srcB + (static_cast<uint32_t>(px[2]) * invA + 127u) / 255u;
                    const uint32_t outA = srcA + (static_cast<uint32_t>(px[3]) * invA + 127u) / 255u;
                    px[0] = static_cast<uint8_t>(outR > 255u ? 255u : outR);
                    px[1] = static_cast<uint8_t>(outG > 255u ? 255u : outG);
                    px[2] = static_cast<uint8_t>(outB > 255u ? 255u : outB);
                    px[3] = static_cast<uint8_t>(outA > 255u ? 255u : outA);
                }
                col += n;
            }
        }
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE DrawGlyphRun(void*, FLOAT x, FLOAT y, DWRITE_MEASURING_MODE mode,
        const DWRITE_GLYPH_RUN* run, const DWRITE_GLYPH_RUN_DESCRIPTION* desc, IUnknown*) override {
        if (!run || !run->glyphCount) return S_OK;
        if (!run->glyphIndices) return E_FAIL;
        for (UINT32 i = 0; i < run->glyphCount; ++i) {
            if (run->glyphIndices[i] == 0) {
                missing = true;
                return S_OK;
            }
        }
        const bool collectReport = !rgbaPixels;
        ScopedCom<IDWriteFactory4> factory4;
        if (SUCCEEDED(factory->QueryInterface(__uuidof(IDWriteFactory4), reinterpret_cast<void**>(&factory4.value))) &&
            factory4.value != nullptr) {
            ScopedCom<IDWriteColorGlyphRunEnumerator1> layers;
            const D2D1_POINT_2F origin{x, y};
            const HRESULT hr = factory4.value->TranslateColorGlyphRun(origin, run, desc, AllDesiredColorFormats(), mode,
                                                                      nullptr, 0u, &layers.value);
            if (hr == DWRITE_E_NOCOLOR) {
                return RenderVectorLayer(run, x, y, mode, 255u, 255u, 255u, 255u);
            }
            if (SUCCEEDED(hr) && layers.value != nullptr) {
                BOOL hasRun = FALSE;
                uint32_t runLayers = 0u;
                while (SUCCEEDED(layers.value->MoveNext(&hasRun)) && hasRun) {
                    const DWRITE_COLOR_GLYPH_RUN1* colorRun = nullptr;
                    if (FAILED(layers.value->GetCurrentRun(&colorRun)) || !colorRun) {
                        return E_FAIL;
                    }
                    ++runLayers;
                    if (collectReport) {
                        report.detectedFormats |= MapGlyphImageFormats(colorRun->glyphImageFormat);
                        ++report.colorLayerCount;
                    }
                    const bool isVector =
                        (colorRun->glyphImageFormat &
                         (DWRITE_GLYPH_IMAGE_FORMATS_COLR | DWRITE_GLYPH_IMAGE_FORMATS_TRUETYPE |
                          DWRITE_GLYPH_IMAGE_FORMATS_CFF)) != 0;
                    if (isVector) {
                        const bool useForeground = (colorRun->paletteIndex == 0xFFFFu);
                        const uint8_t r = useForeground ? 255u : FloatToByte(colorRun->runColor.r);
                        const uint8_t g = useForeground ? 255u : FloatToByte(colorRun->runColor.g);
                        const uint8_t b = useForeground ? 255u : FloatToByte(colorRun->runColor.b);
                        const uint8_t a = useForeground ? 255u : FloatToByte(colorRun->runColor.a);
                        const HRESULT lhr = RenderVectorLayer(&colorRun->glyphRun, colorRun->baselineOriginX,
                                                              colorRun->baselineOriginY, mode, r, g, b, a);
                        if (FAILED(lhr)) {
                            return lhr;
                        }
                    } else {
                        // Non-COLR bitmap/SVG layer: report format and degrade cleanly to vector outline.
                        report.usedColrFallback = true;
                        const HRESULT lhr = RenderVectorLayer(&colorRun->glyphRun, colorRun->baselineOriginX,
                                                              colorRun->baselineOriginY, mode, 255u, 255u, 255u, 255u);
                        if (FAILED(lhr)) {
                            return lhr;
                        }
                    }
                }
                if (collectReport && runLayers > 0u) {
                    report.hasColorGlyphs = true;
                    ++report.colorRunCount;
                }
                return S_OK;
            }
        }

        // Fallback to IDWriteFactory2 COLR translation.
        ScopedCom<IDWriteFactory2> factory2;
        if (SUCCEEDED(factory->QueryInterface(__uuidof(IDWriteFactory2), reinterpret_cast<void**>(&factory2.value))) &&
            factory2.value != nullptr) {
            ScopedCom<IDWriteColorGlyphRunEnumerator> layers;
            const HRESULT hr = factory2.value->TranslateColorGlyphRun(x, y, run, desc, mode, nullptr, 0u, &layers.value);
            if (hr == DWRITE_E_NOCOLOR) {
                return RenderVectorLayer(run, x, y, mode, 255u, 255u, 255u, 255u);
            }
            if (SUCCEEDED(hr) && layers.value != nullptr) {
                BOOL hasRun = FALSE;
                uint32_t runLayers = 0u;
                while (SUCCEEDED(layers.value->MoveNext(&hasRun)) && hasRun) {
                    const DWRITE_COLOR_GLYPH_RUN* colorRun = nullptr;
                    if (FAILED(layers.value->GetCurrentRun(&colorRun)) || !colorRun) {
                        return E_FAIL;
                    }
                    ++runLayers;
                    if (collectReport) {
                        report.detectedFormats |= static_cast<uint32_t>(ColorGlyphFormat::Colr);
                        ++report.colorLayerCount;
                    }
                    const bool useForeground = (colorRun->paletteIndex == 0xFFFFu);
                    const uint8_t r = useForeground ? 255u : FloatToByte(colorRun->runColor.r);
                    const uint8_t g = useForeground ? 255u : FloatToByte(colorRun->runColor.g);
                    const uint8_t b = useForeground ? 255u : FloatToByte(colorRun->runColor.b);
                    const uint8_t a = useForeground ? 255u : FloatToByte(colorRun->runColor.a);
                    const HRESULT lhr = RenderVectorLayer(&colorRun->glyphRun, colorRun->baselineOriginX,
                                                          colorRun->baselineOriginY, mode, r, g, b, a);
                    if (FAILED(lhr)) {
                        return lhr;
                    }
                }
                if (collectReport && runLayers > 0u) {
                    report.hasColorGlyphs = true;
                    report.usedColrFallback = true;
                    ++report.colorRunCount;
                }
                return S_OK;
            }
        }

        return RenderVectorLayer(run, x, y, mode, 255u, 255u, 255u, 255u);
    }

    IDWriteFactory* factory;
    RECT bounds{};
    uint8_t* rgbaPixels = nullptr;
    ColorGlyphReport report{};
    bool seen = false;
    bool missing = false;
    ULONG references = 1;
};

[[nodiscard]] bool BuildTextFormat(IDWriteFactory* factory, IDWriteFontCollection* fonts, StringView family,
                                   uint16_t pixelSize, uint16_t weight, uint8_t style, float scale, bool rtl,
                                   bool wordWrap, ScopedCom<IDWriteTextFormat>& outFormat,
                                   uint32_t& outActualFontId) noexcept {
    if (!factory || !fonts || family.Size() > 512u ||
        (family.Size() && (!family.Data() || memchr(family.Data(), 0, family.Size())))) {
        return false;
    }
    wchar_t requested[513]{};
    if (family.Size() && !MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, family.Data(),
                                              static_cast<int>(family.Size()), requested, 512)) {
        return false;
    }
    BOOL exists = FALSE;
    UINT32 index = 0;
    if (*requested && FAILED(fonts->FindFamilyName(requested, &index, &exists))) {
        return false;
    }
    const auto dwWeight = static_cast<DWRITE_FONT_WEIGHT>(weight && weight < 1000 ? weight : 400u);
    const auto dwStyle = style ? DWRITE_FONT_STYLE_ITALIC : DWRITE_FONT_STYLE_NORMAL;
    if (FAILED(factory->CreateTextFormat(exists ? requested : L"Segoe UI", fonts, dwWeight, dwStyle,
                                         DWRITE_FONT_STRETCH_NORMAL, pixelSize * scale, L"", &outFormat.value)) ||
        FAILED(outFormat.value->SetWordWrapping(wordWrap ? DWRITE_WORD_WRAPPING_WRAP : DWRITE_WORD_WRAPPING_NO_WRAP)) ||
        FAILED(outFormat.value->SetReadingDirection(rtl ? DWRITE_READING_DIRECTION_RIGHT_TO_LEFT
                                                        : DWRITE_READING_DIRECTION_LEFT_TO_RIGHT)) ||
        FAILED(outFormat.value->SetTextAlignment(rtl ? DWRITE_TEXT_ALIGNMENT_TRAILING
                                                     : DWRITE_TEXT_ALIGNMENT_LEADING))) {
        return false;
    }
    outActualFontId = exists ? (index + 1u) : 1u;
    return true;
}

bool DrawRun(IDWriteFactory* factory, IDWriteFontCollection* fonts, const GlyphRasterizeRequest& req,
             Span<uint8_t> pixels, RasterizedGlyphInfo& info) noexcept {
    if (!req.runUtf8.Data() || req.runUtf8.Size() > 4096u) {
        return GlyphError(info);
    }
    ScopedCom<IDWriteTextFormat> format;
    uint32_t actualFontId = 1u;
    if (!BuildTextFormat(factory, fonts, req.family, req.pixelSize, req.weight, req.style, req.scale, req.runRtl, false,
                         format, actualFontId)) {
        return GlyphError(info);
    }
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
            if (cp != 9 && cp != 32 && cp != 160 && cp != 0x061c && cp != 0x2060 && cp != 0x3000 && cp != 0xfeff &&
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
    info.actualFontId = actualFontId;
    const uint64_t bytes = static_cast<uint64_t>(info.bitmapWidth) * static_cast<uint64_t>(info.bitmapHeight);
    if (bytes > pixels.Size() || !pixels.Data()) return GlyphError(info);
    renderer.pixels = pixels.Data();
    memset(renderer.pixels, 0, static_cast<size_t>(bytes));
    if (FAILED(layout.value->Draw(nullptr, &renderer, 0, -line.baseline))) return GlyphError(info);
    info.found = true;
    return true;
}

[[nodiscard]] bool DecodeUtf8ToUtf16WithMap(StringView utf8, Array<wchar_t>& outUtf16,
                                            Array<TextUnitMapping>& outUnits) noexcept {
    if (!utf8.Data() || utf8.IsEmpty() || utf8.Size() > kMaxLayoutUtf8Bytes) {
        return false;
    }
    const uint8_t* bytes = reinterpret_cast<const uint8_t*>(utf8.Data());
    const size_t len = utf8.Size();
    if (!outUtf16.Reserve(len) || !outUnits.Reserve(len)) {
        return false;
    }
    for (size_t pos = 0u; pos < len;) {
        const Utf8Decoded dec = DecodeUtf8(bytes, len, pos);
        if (dec.error != Utf8Error::Ok || dec.byteLength == 0u || dec.codePoint > 0x10FFFFu ||
            (dec.codePoint >= 0xD800u && dec.codePoint <= 0xDFFFu)) {
            return false;
        }
        const uint32_t bStart = static_cast<uint32_t>(pos);
        const uint32_t bLen = static_cast<uint32_t>(dec.byteLength);
        if (dec.codePoint <= 0xFFFFu) {
            TextUnitMapping unit{};
            unit.utf16Index = static_cast<uint32_t>(outUtf16.Size());
            unit.utf8ByteStart = bStart;
            unit.utf8ByteLength = bLen;
            if (!outUtf16.TryPushBack(static_cast<wchar_t>(dec.codePoint)) || !outUnits.TryPushBack(unit)) {
                return false;
            }
        } else {
            const uint32_t shifted = dec.codePoint - 0x10000u;
            const wchar_t hi = static_cast<wchar_t>(0xD800u + (shifted >> 10u));
            const wchar_t lo = static_cast<wchar_t>(0xDC00u + (shifted & 0x3FFu));
            TextUnitMapping hiUnit{};
            hiUnit.utf16Index = static_cast<uint32_t>(outUtf16.Size());
            hiUnit.utf8ByteStart = bStart;
            hiUnit.utf8ByteLength = bLen;
            TextUnitMapping loUnit{};
            loUnit.utf16Index = hiUnit.utf16Index + 1u;
            loUnit.utf8ByteStart = bStart;
            loUnit.utf8ByteLength = bLen;
            if (!outUtf16.TryPushBack(hi) || !outUtf16.TryPushBack(lo) || !outUnits.TryPushBack(hiUnit) ||
                !outUnits.TryPushBack(loUnit)) {
                return false;
            }
        }
        pos += dec.byteLength;
    }
    return !outUtf16.IsEmpty();
}

[[nodiscard]] uint32_t FindLineForUtf16(Span<const TextLineMetrics> lines, uint32_t utf16Pos) noexcept {
    for (uint32_t i = 0u; i < static_cast<uint32_t>(lines.Size()); ++i) {
        const TextLineMetrics& line = lines[i];
        if (utf16Pos >= line.utf16Start && utf16Pos < line.utf16Start + line.utf16Length) {
            return i;
        }
    }
    return lines.IsEmpty() ? 0u : static_cast<uint32_t>(lines.Size() - 1u);
}

// Synchronous capture renderer for IDWriteTextLayout::Draw. Extracts clusterMap,
// visual run order, BiDi levels, missing glyphs, and color-glyph metadata.
class LayoutCaptureRenderer final : public IDWriteTextRenderer {
public:
    LayoutCaptureRenderer(IDWriteFactory* owner, Span<const TextLineMetrics> lineMetrics,
                          Span<TextUnitMapping> unitMappings, Array<TextGlyphRunInfo>& outRuns,
                          ColorGlyphReport& outColorReport, bool allowMissing) noexcept
        : factory(owner),
          lines(lineMetrics),
          units(unitMappings),
          runs(outRuns),
          colorReport(outColorReport),
          allowMissingGlyphs(allowMissing) {}

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID iid, void** out) override {
        if (!out) return E_POINTER;
        *out = nullptr;
        if (iid != __uuidof(IUnknown) && iid != __uuidof(IDWriteTextRenderer) &&
            iid != __uuidof(IDWritePixelSnapping)) return E_NOINTERFACE;
        *out = static_cast<IDWriteTextRenderer*>(this);
        AddRef();
        return S_OK;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return ++refs; }
    ULONG STDMETHODCALLTYPE Release() override { return --refs; }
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
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE DrawStrikethrough(void*, FLOAT, FLOAT, const DWRITE_STRIKETHROUGH*, IUnknown*) override {
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE DrawInlineObject(void*, FLOAT, FLOAT, IDWriteInlineObject*, BOOL, BOOL, IUnknown*) override {
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE DrawGlyphRun(void*, FLOAT originX, FLOAT originY, DWRITE_MEASURING_MODE mode,
                                           const DWRITE_GLYPH_RUN* run, const DWRITE_GLYPH_RUN_DESCRIPTION* desc,
                                           IUnknown*) override {
        if (!run || !desc || !desc->clusterMap || !run->glyphIndices || !run->glyphCount || !desc->stringLength ||
            desc->textPosition >= units.Size() || desc->stringLength > units.Size() - desc->textPosition) {
            return E_UNEXPECTED;
        }
        bool runHasMissing = false;
        for (UINT32 i = 0; i < run->glyphCount; ++i) {
            if (run->glyphIndices[i] == 0) {
                runHasMissing = true;
                hasMissingGlyph = true;
                if (!allowMissingGlyphs) {
                    return S_OK;
                }
            }
        }
        uint32_t runColorFormats = 0u;
        uint32_t runColorLayers = 0u;
        InspectRunColorGlyphs(factory, originX, originY, run, desc, mode, colorReport, runColorFormats, runColorLayers);

        const uint32_t runIdx0 = static_cast<uint32_t>(runs.Size());
        const uint32_t runIdx1 = runIdx0 + 1u;
        const uint32_t firstUtf8 = units[desc->textPosition].utf8ByteStart;
        const TextUnitMapping& lastUnit = units[desc->textPosition + desc->stringLength - 1u];
        const uint32_t endUtf8 = lastUnit.utf8ByteStart + lastUnit.utf8ByteLength;

        TextGlyphRunInfo runInfo{};
        runInfo.runIndex = runIdx0;
        runInfo.utf16Start = desc->textPosition;
        runInfo.utf16Length = desc->stringLength;
        runInfo.utf8ByteStart = firstUtf8;
        runInfo.utf8ByteLength = endUtf8 >= firstUtf8 ? (endUtf8 - firstUtf8) : 0u;
        runInfo.glyphCount = run->glyphCount;
        runInfo.lineIndex = FindLineForUtf16(lines, desc->textPosition);
        runInfo.bidiLevel = static_cast<uint8_t>(run->bidiLevel);
        runInfo.isSideways = (run->isSideways != FALSE);
        runInfo.isColorRun = (runColorLayers > 0u);
        runInfo.colorFormats = runColorFormats;
        runInfo.colorLayerCount = runColorLayers;
        runInfo.originX = originX;
        runInfo.originY = originY;
        if (runs.Size() == runs.Capacity()) {
            const size_t nextCap = runs.Capacity() == 0u ? 16u : (runs.Capacity() * 2u);
            if (!runs.Reserve(nextCap)) {
                failed = true;
                return E_OUTOFMEMORY;
            }
        }
        if (!runs.TryPushBack(runInfo)) {
            failed = true;
            return E_OUTOFMEMORY;
        }
        for (UINT32 i = 0; i < desc->stringLength; ++i) {
            TextUnitMapping& unit = units[desc->textPosition + i];
            if (unit.runIndex != 0u || desc->clusterMap[i] >= run->glyphCount) {
                failed = true;
                return E_UNEXPECTED;
            }
            unit.runIndex = runIdx1;
            unit.glyphStart = desc->clusterMap[i];
            unit.bidiLevel = static_cast<uint8_t>(run->bidiLevel);
        }
        if (runHasMissing) {
            missingRunMaskCount++;
        }
        totalGlyphs += run->glyphCount;
        return S_OK;
    }

    IDWriteFactory* factory;
    Span<const TextLineMetrics> lines;
    Span<TextUnitMapping> units;
    Array<TextGlyphRunInfo>& runs;
    ColorGlyphReport& colorReport;
    bool allowMissingGlyphs = false;
    bool hasMissingGlyph = false;
    bool failed = false;
    uint32_t missingRunMaskCount = 0u;
    uint32_t totalGlyphs = 0u;
    ULONG refs = 1;
};

[[nodiscard]] bool ClusterVisualLess(const TextClusterInfo& a, const TextClusterInfo& b) noexcept {
    if (a.lineIndex != b.lineIndex) {
        return a.lineIndex < b.lineIndex;
    }
    // Keep newline clusters at the visual end of their line (even on RTL lines where newline X sits at left).
    if (a.isNewline != b.isNewline) {
        return !a.isNewline;
    }
    const float aLeft = a.leadingX < a.trailingX ? a.leadingX : a.trailingX;
    const float bLeft = b.leadingX < b.trailingX ? b.leadingX : b.trailingX;
    if (fabsf(aLeft - bLeft) > 1e-4f) {
        return aLeft < bLeft;
    }
    return a.logicalIndex < b.logicalIndex;
}

} // namespace

TextReadingDirection ResolveWin32ParagraphDirection(StringView utf8, TextReadingDirection requested) noexcept {
    if (requested == TextReadingDirection::LeftToRight || requested == TextReadingDirection::RightToLeft) {
        return requested;
    }
    if (utf8.IsEmpty() || utf8.Data() == nullptr) {
        return TextReadingDirection::LeftToRight;
    }
    const uint8_t* bytes = reinterpret_cast<const uint8_t*>(utf8.Data());
    const size_t len = utf8.Size();
    size_t pos = 0u;
    uint32_t isolateDepth = 0u;
    while (pos < len) {
        const Utf8Decoded dec = DecodeUtf8(bytes, len, pos);
        if (dec.error != Utf8Error::Ok) {
            return TextReadingDirection::LeftToRight;
        }
        pos += dec.byteLength;
        const uint32_t cp = dec.codePoint;
        if (cp == 0x2066u || cp == 0x2067u || cp == 0x2068u) {
            ++isolateDepth;
            continue;
        }
        if (cp == 0x2069u) {
            if (isolateDepth > 0u) {
                --isolateDepth;
            }
            continue;
        }
        if (isolateDepth != 0u) {
            continue;
        }
        if (IsWin32StrongLtr(cp)) {
            return TextReadingDirection::LeftToRight;
        }
        if (IsWin32StrongRtl(cp)) {
            return TextReadingDirection::RightToLeft;
        }
    }
    return TextReadingDirection::LeftToRight;
}

// --- Win32TextLayout ---

Win32TextLayout::Win32TextLayout(Win32TextLayout&& other) noexcept
    : m_allocator(other.m_allocator),
      m_layout(other.m_layout),
      m_metrics(other.m_metrics),
      m_lines(std::move(other.m_lines)),
      m_runs(std::move(other.m_runs)),
      m_clusters(std::move(other.m_clusters)),
      m_units(std::move(other.m_units)),
      m_visualToLogical(std::move(other.m_visualToLogical)) {
    other.m_layout = nullptr;
    other.m_metrics = {};
}

Win32TextLayout& Win32TextLayout::operator=(Win32TextLayout&& other) noexcept {
    if (this != &other) {
        Reset();
        m_allocator = other.m_allocator;
        m_layout = other.m_layout;
        m_metrics = other.m_metrics;
        m_lines = std::move(other.m_lines);
        m_runs = std::move(other.m_runs);
        m_clusters = std::move(other.m_clusters);
        m_units = std::move(other.m_units);
        m_visualToLogical = std::move(other.m_visualToLogical);
        other.m_layout = nullptr;
        other.m_metrics = {};
    }
    return *this;
}

Win32TextLayout::~Win32TextLayout() { Reset(); }

void Win32TextLayout::Reset() noexcept {
    if (m_layout != nullptr) {
        static_cast<IDWriteTextLayout*>(m_layout)->Release();
        m_layout = nullptr;
    }
    m_metrics = {};
    m_lines.Reset();
    m_runs.Reset();
    m_clusters.Reset();
    m_units.Reset();
    m_visualToLogical.Reset();
}

void Win32TextLayout::MapUtf16SpanToUtf8(uint32_t utf16Start, uint32_t utf16Length, uint32_t& outUtf8Start,
                                         uint32_t& outUtf8Length) const noexcept {
    outUtf8Start = 0u;
    outUtf8Length = 0u;
    if (m_units.IsEmpty()) {
        return;
    }
    if (utf16Start >= m_units.Size()) {
        outUtf8Start = m_metrics.utf8Length;
        outUtf8Length = 0u;
        return;
    }
    outUtf8Start = m_units.Data()[utf16Start].utf8ByteStart;
    if (utf16Length == 0u) {
        return;
    }
    uint32_t endIdx = utf16Start + utf16Length - 1u;
    if (endIdx >= m_units.Size()) {
        endIdx = static_cast<uint32_t>(m_units.Size() - 1u);
    }
    const TextUnitMapping& last = m_units.Data()[endIdx];
    const uint32_t utf8End = last.utf8ByteStart + last.utf8ByteLength;
    outUtf8Length = utf8End >= outUtf8Start ? (utf8End - outUtf8Start) : 0u;
}

bool Win32TextLayout::LogicalToVisualCluster(uint32_t logicalClusterIndex, uint32_t& outVisualIndex) const noexcept {
    if (logicalClusterIndex >= m_clusters.Size()) {
        return false;
    }
    outVisualIndex = m_clusters.Data()[logicalClusterIndex].visualIndex;
    return true;
}

bool Win32TextLayout::VisualToLogicalCluster(uint32_t visualClusterIndex, uint32_t& outLogicalIndex) const noexcept {
    if (visualClusterIndex >= m_visualToLogical.Size()) {
        return false;
    }
    outLogicalIndex = m_visualToLogical.Data()[visualClusterIndex];
    return true;
}

uint32_t Win32TextLayout::ClampUtf8ToClusterBoundary(uint32_t byteOffset, bool roundUp) const noexcept {
    if (byteOffset == 0u || m_clusters.IsEmpty()) {
        return 0u;
    }
    if (byteOffset >= m_metrics.utf8Length) {
        return m_metrics.utf8Length;
    }
    size_t low = 0u;
    size_t high = m_clusters.Size();
    while (low < high) {
        const size_t mid = low + (high - low) / 2u;
        const TextClusterInfo& cl = m_clusters.Data()[mid];
        const uint32_t clEnd = cl.utf8ByteStart + cl.utf8ByteLength;
        if (byteOffset < cl.utf8ByteStart) {
            high = mid;
        } else if (byteOffset >= clEnd) {
            low = mid + 1u;
        } else {
            if (byteOffset == cl.utf8ByteStart) {
                return cl.utf8ByteStart;
            }
            return roundUp ? clEnd : cl.utf8ByteStart;
        }
    }
    return m_metrics.utf8Length;
}

TextLayoutStatus Win32TextLayout::CopyClusters(Span<TextClusterInfo> outClusters, uint32_t& outCount) const noexcept {
    outCount = 0u;
    if (!m_layout) {
        return TextLayoutStatus::NotInitialized;
    }
    const uint32_t required = static_cast<uint32_t>(m_clusters.Size());
    outCount = required;
    if (outClusters.Size() < required) {
        return TextLayoutStatus::InsufficientBuffer;
    }
    if (required > 0u) {
        if (!outClusters.Data()) {
            return TextLayoutStatus::InvalidArgument;
        }
        memcpy(outClusters.Data(), m_clusters.Data(), sizeof(TextClusterInfo) * required);
    }
    return TextLayoutStatus::Ok;
}

TextLayoutStatus Win32TextLayout::CopyLineMetrics(Span<TextLineMetrics> outLines, uint32_t& outCount) const noexcept {
    outCount = 0u;
    if (!m_layout) {
        return TextLayoutStatus::NotInitialized;
    }
    const uint32_t required = static_cast<uint32_t>(m_lines.Size());
    outCount = required;
    if (outLines.Size() < required) {
        return TextLayoutStatus::InsufficientBuffer;
    }
    if (required > 0u) {
        if (!outLines.Data()) {
            return TextLayoutStatus::InvalidArgument;
        }
        memcpy(outLines.Data(), m_lines.Data(), sizeof(TextLineMetrics) * required);
    }
    return TextLayoutStatus::Ok;
}

TextLayoutStatus Win32TextLayout::HitTestPoint(float x, float y, TextHitTestResult& outResult) const noexcept {
    outResult = {};
    if (!m_layout) {
        return TextLayoutStatus::NotInitialized;
    }
    auto* layout = static_cast<IDWriteTextLayout*>(m_layout);
    BOOL isTrailing = FALSE;
    BOOL isInside = FALSE;
    DWRITE_HIT_TEST_METRICS hit{};
    if (FAILED(layout->HitTestPoint(x, y, &isTrailing, &isInside, &hit))) {
        return TextLayoutStatus::HostFailed;
    }
    outResult.utf16Position = hit.textPosition;
    outResult.utf16Length = hit.length;
    MapUtf16SpanToUtf8(hit.textPosition, hit.length, outResult.utf8ByteStart, outResult.utf8ByteLength);
    if (hit.textPosition < m_units.Size()) {
        outResult.clusterIndex = m_units.Data()[hit.textPosition].clusterIndex;
    } else if (!m_clusters.IsEmpty()) {
        outResult.clusterIndex = static_cast<uint32_t>(m_clusters.Size() - 1u);
    }
    outResult.left = hit.left;
    outResult.top = hit.top;
    outResult.width = hit.width;
    outResult.height = hit.height;
    outResult.bidiLevel = static_cast<uint8_t>(hit.bidiLevel);
    outResult.isTrailingHit = (isTrailing != FALSE);
    outResult.isInside = (isInside != FALSE);
    outResult.isText = (hit.isText != FALSE);
    outResult.isTrimmed = (hit.isTrimmed != FALSE);
    return TextLayoutStatus::Ok;
}

TextLayoutStatus Win32TextLayout::HitTestTextPosition(uint32_t utf16Position, bool isTrailingHit,
                                                      TextCaretResult& outResult) const noexcept {
    outResult = {};
    if (!m_layout) {
        return TextLayoutStatus::NotInitialized;
    }
    if (utf16Position > m_metrics.utf16Length) {
        return TextLayoutStatus::InvalidArgument;
    }
    auto* layout = static_cast<IDWriteTextLayout*>(m_layout);
    FLOAT x = 0.0f;
    FLOAT y = 0.0f;
    DWRITE_HIT_TEST_METRICS hit{};
    if (FAILED(layout->HitTestTextPosition(utf16Position, isTrailingHit ? TRUE : FALSE, &x, &y, &hit))) {
        return TextLayoutStatus::HostFailed;
    }
    outResult.x = x;
    outResult.y = y;
    outResult.metrics.utf16Position = hit.textPosition;
    outResult.metrics.utf16Length = hit.length;
    MapUtf16SpanToUtf8(hit.textPosition, hit.length, outResult.metrics.utf8ByteStart,
                       outResult.metrics.utf8ByteLength);
    if (hit.textPosition < m_units.Size()) {
        outResult.metrics.clusterIndex = m_units.Data()[hit.textPosition].clusterIndex;
    } else if (!m_clusters.IsEmpty()) {
        outResult.metrics.clusterIndex = static_cast<uint32_t>(m_clusters.Size() - 1u);
    }
    outResult.metrics.left = hit.left;
    outResult.metrics.top = hit.top;
    outResult.metrics.width = hit.width;
    outResult.metrics.height = hit.height;
    outResult.metrics.bidiLevel = static_cast<uint8_t>(hit.bidiLevel);
    outResult.metrics.isTrailingHit = isTrailingHit;
    outResult.metrics.isInside = true;
    outResult.metrics.isText = (hit.isText != FALSE);
    outResult.metrics.isTrimmed = (hit.isTrimmed != FALSE);
    return TextLayoutStatus::Ok;
}

TextLayoutStatus Win32TextLayout::HitTestTextRange(uint32_t utf16Start, uint32_t utf16Length, float originX,
                                                   float originY, Span<TextSelectionRect> outRects,
                                                   uint32_t& outCount) const noexcept {
    outCount = 0u;
    if (!m_layout) {
        return TextLayoutStatus::NotInitialized;
    }
    if (utf16Start > m_metrics.utf16Length || utf16Length > m_metrics.utf16Length - utf16Start) {
        return TextLayoutStatus::InvalidArgument;
    }
    if (utf16Length == 0u) {
        return TextLayoutStatus::Ok;
    }
    auto* layout = static_cast<IDWriteTextLayout*>(m_layout);
    const uint32_t capacity = static_cast<uint32_t>(outRects.Size());
    DWRITE_HIT_TEST_METRICS stackMetrics[64]{};
    Array<DWRITE_HIT_TEST_METRICS> heapMetrics(m_allocator);
    DWRITE_HIT_TEST_METRICS* target = nullptr;
    if (capacity > 0u) {
        if (!outRects.Data()) {
            return TextLayoutStatus::InvalidArgument;
        }
        if (capacity <= 64u) {
            target = stackMetrics;
        } else {
            if (!heapMetrics.Reserve(capacity)) {
                return TextLayoutStatus::HostFailed;
            }
            for (uint32_t i = 0u; i < capacity; ++i) {
                (void)heapMetrics.TryPushBack(DWRITE_HIT_TEST_METRICS{});
            }
            target = heapMetrics.Data();
        }
    }
    UINT32 actualCount = 0u;
    const HRESULT hr =
        layout->HitTestTextRange(utf16Start, utf16Length, originX, originY, target, capacity, &actualCount);
    outCount = actualCount;
    if (hr == HRESULT_FROM_WIN32(ERROR_INSUFFICIENT_BUFFER)) {
        return TextLayoutStatus::InsufficientBuffer;
    }
    if (FAILED(hr) || actualCount > capacity) {
        return TextLayoutStatus::HostFailed;
    }
    for (UINT32 i = 0u; i < actualCount; ++i) {
        const DWRITE_HIT_TEST_METRICS& m = target[i];
        TextSelectionRect rect{};
        rect.utf16Start = m.textPosition;
        rect.utf16Length = m.length;
        MapUtf16SpanToUtf8(m.textPosition, m.length, rect.utf8ByteStart, rect.utf8ByteLength);
        rect.left = m.left;
        rect.top = m.top;
        rect.width = m.width;
        rect.height = m.height;
        rect.bidiLevel = static_cast<uint8_t>(m.bidiLevel);
        rect.isText = (m.isText != FALSE);
        rect.isTrimmed = (m.isTrimmed != FALSE);
        outRects[i] = rect;
    }
    return TextLayoutStatus::Ok;
}

// --- Win32GlyphRasterizer ---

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
    const bool zero = IsZeroWidthWhitespace(cp) || IsWin32ZeroWidthControl(cp);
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
    if (zero || cp == 9u || cp == 32u || cp == 0xa0u || cp == 0x202fu || cp == 0x3000u ||
        (cp >= 0x2000u && cp <= 0x200au)) {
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

bool Win32GlyphRasterizer::InspectColorGlyphs(const GlyphRasterizeRequest& request,
                                              ColorGlyphReport& outReport) const noexcept {
    outReport = {};
    if (!m_factory || !m_collection || !ValidSize(request.pixelSize, request.scale) || !request.IsValidRunSpacing()) {
        return false;
    }
    char singleUtf8[4]{};
    StringView text = request.runUtf8;
    if (text.IsEmpty()) {
        size_t len = 0u;
        if (!EncodeCodepointToUtf8(request.codepoint, singleUtf8, len)) {
            return false;
        }
        text = StringView(singleUtf8, len);
    }
    if (text.Size() > 4096u) {
        return false;
    }
    auto* factory = static_cast<IDWriteFactory*>(m_factory);
    auto* fonts = static_cast<IDWriteFontCollection*>(m_collection);
    ScopedCom<IDWriteTextFormat> format;
    uint32_t actualFontId = 1u;
    if (!BuildTextFormat(factory, fonts, request.family, request.pixelSize, request.weight, request.style,
                         request.scale, request.runRtl, false, format, actualFontId)) {
        return false;
    }
    const int n = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, text.Data(), static_cast<int>(text.Size()),
                                      nullptr, 0);
    if (n <= 0 || n > 1024) {
        return false;
    }
    wchar_t wide[1024];
    if (MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, text.Data(), static_cast<int>(text.Size()), wide, n) != n) {
        return false;
    }
    ScopedCom<IDWriteTextLayout> layout;
    if (FAILED(factory->CreateTextLayout(wide, static_cast<UINT32>(n), format.value, 8192.0f, 4096.0f,
                                         &layout.value))) {
        return false;
    }
    ColorRunRenderer renderer(factory);
    if (FAILED(layout.value->Draw(nullptr, &renderer, 0.0f, 0.0f)) || renderer.missing) {
        return false;
    }
    outReport = renderer.report;
    return true;
}

bool Win32GlyphRasterizer::RasterizeColorGlyph(const GlyphRasterizeRequest& request, Span<uint8_t> outRgba8Pixels,
                                               RasterizedGlyphInfo& outInfo) noexcept {
    return RasterizeColorGlyph(request, outRgba8Pixels, outInfo, nullptr);
}

bool Win32GlyphRasterizer::RasterizeColorGlyph(const GlyphRasterizeRequest& request, Span<uint8_t> outRgba8Pixels,
                                               RasterizedGlyphInfo& outInfo, ColorGlyphReport* outReport) noexcept {
    outInfo = {};
    if (outReport != nullptr) {
        *outReport = {};
    }
    if (!m_factory || !m_collection || !ValidSize(request.pixelSize, request.scale) || !request.IsValidRunSpacing()) {
        return GlyphError(outInfo);
    }
    char singleUtf8[4]{};
    StringView text = request.runUtf8;
    if (text.IsEmpty()) {
        size_t len = 0u;
        if (!EncodeCodepointToUtf8(request.codepoint, singleUtf8, len)) {
            return false;
        }
        text = StringView(singleUtf8, len);
    }
    if (!text.Data() || text.Size() > 4096u) {
        return GlyphError(outInfo);
    }
    auto* factory = static_cast<IDWriteFactory*>(m_factory);
    auto* fonts = static_cast<IDWriteFontCollection*>(m_collection);
    ScopedCom<IDWriteTextFormat> format;
    uint32_t actualFontId = 1u;
    if (!BuildTextFormat(factory, fonts, request.family, request.pixelSize, request.weight, request.style,
                         request.scale, request.runRtl, false, format, actualFontId)) {
        return GlyphError(outInfo);
    }
    const int n = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, text.Data(), static_cast<int>(text.Size()),
                                      nullptr, 0);
    if (n <= 0 || n > 1024) {
        return GlyphError(outInfo);
    }
    wchar_t wide[1024];
    if (MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, text.Data(), static_cast<int>(text.Size()), wide, n) != n) {
        return GlyphError(outInfo);
    }
    ScopedCom<IDWriteTextLayout> layout;
    if (FAILED(factory->CreateTextLayout(wide, static_cast<UINT32>(n), format.value, 8192.0f, 4096.0f,
                                         &layout.value))) {
        return GlyphError(outInfo);
    }
    if (request.letterSpacingPx != 0) {
        ScopedCom<IDWriteTextLayout1> spaced;
        if (FAILED(layout.value->QueryInterface(__uuidof(IDWriteTextLayout1),
                                                reinterpret_cast<void**>(&spaced.value))) ||
            FAILED(spaced.value->SetCharacterSpacing(0.0f, static_cast<float>(request.letterSpacingPx), 0.0f,
                                                     DWRITE_TEXT_RANGE{0, static_cast<UINT32>(n)}))) {
            return GlyphError(outInfo);
        }
    }
    DWRITE_TEXT_METRICS metrics{};
    DWRITE_LINE_METRICS line{};
    UINT32 lineCount = 0u;
    if (FAILED(layout.value->GetMetrics(&metrics)) || metrics.lineCount != 1u ||
        FAILED(layout.value->GetLineMetrics(&line, 1u, &lineCount)) || lineCount != 1u) {
        return GlyphError(outInfo);
    }
    ColorRunRenderer renderer(factory);
    if (FAILED(layout.value->Draw(nullptr, &renderer, 0.0f, -line.baseline))) {
        return GlyphError(outInfo);
    }
    if (outReport != nullptr) {
        *outReport = renderer.report;
    }
    if (renderer.missing) {
        return false;
    }
    if (!renderer.report.hasColorGlyphs || !renderer.seen) {
        // Non-color glyph/run: let caller fall back cleanly to the R8 coverage path.
        outInfo.isColorGlyph = false;
        outInfo.hostFailed = false;
        return false;
    }
    outInfo.actualScale = request.scale;
    outInfo.actualFontId = actualFontId;
    outInfo.advancePx = static_cast<int32_t>(metrics.widthIncludingTrailingWhitespace + 0.5f);
    outInfo.bitmapWidth = renderer.bounds.right - renderer.bounds.left;
    outInfo.bitmapHeight = renderer.bounds.bottom - renderer.bounds.top;
    outInfo.bearingX = renderer.bounds.left;
    outInfo.bearingY = -renderer.bounds.top;
    outInfo.pixelFormat = GlyphPixelFormat::RGBA8Unorm;
    outInfo.isColorGlyph = true;
    outInfo.colorFallbackUsed = renderer.report.usedColrFallback;
    outInfo.colorFormatsDetected = renderer.report.detectedFormats;

    if (outInfo.bitmapWidth <= 0 || outInfo.bitmapHeight <= 0 ||
        (request.letterSpacingPx != 0 && (outInfo.advancePx <= 0 || outInfo.bitmapWidth > 4094 || outInfo.bitmapHeight > 4094))) {
        return GlyphError(outInfo);
    }
    const uint64_t bytes =
        static_cast<uint64_t>(outInfo.bitmapWidth) * static_cast<uint64_t>(outInfo.bitmapHeight) * 4u;
    if (bytes > outRgba8Pixels.Size() || !outRgba8Pixels.Data()) {
        return GlyphError(outInfo);
    }
    renderer.rgbaPixels = outRgba8Pixels.Data();
    memset(renderer.rgbaPixels, 0, static_cast<size_t>(bytes));
    if (FAILED(layout.value->Draw(nullptr, &renderer, 0.0f, -line.baseline))) {
        return GlyphError(outInfo);
    }
    if (outReport != nullptr) {
        *outReport = renderer.report;
    }
    outInfo.colorFallbackUsed = renderer.report.usedColrFallback;
    outInfo.colorFormatsDetected = renderer.report.detectedFormats;
    outInfo.appliedLetterSpacingPx = request.letterSpacingPx;
    outInfo.found = true;
    return true;
}

TextLayoutStatus Win32GlyphRasterizer::CreateTextLayout(AllocatorContext allocator, const TextLayoutRequest& request,
                                                        Win32TextLayout& outLayout, uint32_t maxClusters,
                                                        uint32_t maxLines) const noexcept {
    if (!m_factory || !m_collection) {
        return TextLayoutStatus::NotInitialized;
    }
    if (!allocator.IsValid() || request.textUtf8.IsEmpty() || !request.textUtf8.Data() ||
        request.textUtf8.Size() > kMaxLayoutUtf8Bytes || !ValidSize(request.pixelSize, request.scale) ||
        !(request.maxWidth > 0.0f) || !(request.maxHeight > 0.0f) ||
        request.letterSpacingPx < -4096 || request.letterSpacingPx > 4096) {
        return TextLayoutStatus::InvalidArgument;
    }

    Array<wchar_t> utf16(allocator);
    Array<TextUnitMapping> units(allocator);
    if (!DecodeUtf8ToUtf16WithMap(request.textUtf8, utf16, units)) {
        return TextLayoutStatus::InvalidArgument;
    }
    const uint32_t utf16Len = static_cast<uint32_t>(utf16.Size());

    auto* factory = static_cast<IDWriteFactory*>(m_factory);
    auto* fonts = static_cast<IDWriteFontCollection*>(m_collection);
    ScopedCom<IDWriteTextFormat> format;
    uint32_t actualFontId = 1u;
    const TextReadingDirection resolvedDir =
        ResolveWin32ParagraphDirection(request.textUtf8, request.readingDirection);
    const bool rtl = (resolvedDir == TextReadingDirection::RightToLeft);
    if (!BuildTextFormat(factory, fonts, request.family, request.pixelSize, request.weight, request.style,
                         request.scale, rtl, request.wordWrap, format, actualFontId)) {
        return TextLayoutStatus::InvalidArgument;
    }
    (void)actualFontId;

    ScopedCom<IDWriteTextLayout> layout;
    if (FAILED(factory->CreateTextLayout(utf16.Data(), utf16Len, format.value, request.maxWidth, request.maxHeight,
                                         &layout.value)) ||
        !layout.value) {
        return TextLayoutStatus::HostFailed;
    }
    if (request.letterSpacingPx != 0) {
        ScopedCom<IDWriteTextLayout1> spaced;
        if (FAILED(layout.value->QueryInterface(__uuidof(IDWriteTextLayout1),
                                                reinterpret_cast<void**>(&spaced.value))) ||
            FAILED(spaced.value->SetCharacterSpacing(0.0f, static_cast<float>(request.letterSpacingPx), 0.0f,
                                                     DWRITE_TEXT_RANGE{0u, utf16Len}))) {
            return TextLayoutStatus::HostFailed;
        }
    }

    DWRITE_TEXT_METRICS dwMetrics{};
    if (FAILED(layout.value->GetMetrics(&dwMetrics)) || dwMetrics.lineCount == 0u) {
        return TextLayoutStatus::HostFailed;
    }

    // 1. Line metrics with genuine DirectWrite ERROR_INSUFFICIENT_BUFFER retry (or bounded cap).
    Array<DWRITE_LINE_METRICS> rawLines(allocator);
    UINT32 actualLines = 0u;
    {
        uint32_t lineCap = maxLines > 0u ? maxLines : 8u;
        if (!rawLines.Reserve(lineCap)) {
            return TextLayoutStatus::HostFailed;
        }
        for (uint32_t i = 0u; i < lineCap; ++i) {
            (void)rawLines.TryPushBack(DWRITE_LINE_METRICS{});
        }
        HRESULT hr = layout.value->GetLineMetrics(rawLines.Data(), lineCap, &actualLines);
        if (hr == HRESULT_FROM_WIN32(ERROR_INSUFFICIENT_BUFFER)) {
            if (maxLines > 0u) {
                return TextLayoutStatus::InsufficientBuffer;
            }
            if (actualLines == 0u || !rawLines.Reserve(actualLines)) {
                return TextLayoutStatus::HostFailed;
            }
            while (rawLines.Size() < actualLines) {
                (void)rawLines.TryPushBack(DWRITE_LINE_METRICS{});
            }
            hr = layout.value->GetLineMetrics(rawLines.Data(), actualLines, &actualLines);
        }
        if (FAILED(hr) || actualLines == 0u || actualLines > rawLines.Size()) {
            return TextLayoutStatus::HostFailed;
        }
    }

    // 2. Cluster metrics with genuine DirectWrite ERROR_INSUFFICIENT_BUFFER retry (or bounded cap).
    Array<DWRITE_CLUSTER_METRICS> rawClusters(allocator);
    UINT32 actualClusters = 0u;
    {
        uint32_t clusterCap = maxClusters > 0u ? maxClusters : 16u;
        if (!rawClusters.Reserve(clusterCap)) {
            return TextLayoutStatus::HostFailed;
        }
        for (uint32_t i = 0u; i < clusterCap; ++i) {
            (void)rawClusters.TryPushBack(DWRITE_CLUSTER_METRICS{});
        }
        HRESULT hr = layout.value->GetClusterMetrics(rawClusters.Data(), clusterCap, &actualClusters);
        if (hr == HRESULT_FROM_WIN32(ERROR_INSUFFICIENT_BUFFER)) {
            if (maxClusters > 0u) {
                return TextLayoutStatus::InsufficientBuffer;
            }
            if (actualClusters == 0u || !rawClusters.Reserve(actualClusters)) {
                return TextLayoutStatus::HostFailed;
            }
            while (rawClusters.Size() < actualClusters) {
                (void)rawClusters.TryPushBack(DWRITE_CLUSTER_METRICS{});
            }
            hr = layout.value->GetClusterMetrics(rawClusters.Data(), actualClusters, &actualClusters);
        }
        if (FAILED(hr) || actualClusters == 0u || actualClusters > rawClusters.Size()) {
            return TextLayoutStatus::HostFailed;
        }
    }

    // Build candidate into a fresh Win32TextLayout so outLayout stays untouched on any failure.
    Win32TextLayout fresh;
    fresh.m_allocator = allocator;
    fresh.m_lines = Array<TextLineMetrics>(allocator);
    fresh.m_runs = Array<TextGlyphRunInfo>(allocator);
    fresh.m_clusters = Array<TextClusterInfo>(allocator);
    fresh.m_units = std::move(units);
    fresh.m_visualToLogical = Array<uint32_t>(allocator);

    if (!fresh.m_lines.Reserve(actualLines) || !fresh.m_runs.Reserve(actualClusters > 8u ? actualClusters : 8u) ||
        !fresh.m_clusters.Reserve(actualClusters) || !fresh.m_visualToLogical.Reserve(actualClusters)) {
        return TextLayoutStatus::HostFailed;
    }

    uint32_t linePos = 0u;
    float lineTop = dwMetrics.top;
    for (UINT32 i = 0u; i < actualLines; ++i) {
        const DWRITE_LINE_METRICS& lm = rawLines.Data()[i];
        if (lm.length > utf16Len - linePos) {
            return TextLayoutStatus::HostFailed;
        }
        TextLineMetrics line{};
        line.utf16Start = linePos;
        line.utf16Length = lm.length;
        line.trailingWhitespaceLength = lm.trailingWhitespaceLength;
        line.newlineLength = lm.newlineLength;
        fresh.MapUtf16SpanToUtf8(line.utf16Start, line.utf16Length, line.utf8ByteStart, line.utf8ByteLength);
        line.top = lineTop;
        line.height = lm.height;
        line.baseline = lm.baseline;
        line.isTrimmed = (lm.isTrimmed != FALSE);
        (void)fresh.m_lines.TryPushBack(line);
        linePos += lm.length;
        lineTop += lm.height;
    }

    // 3. Draw synchronously to capture clusterMap, visual runs, BiDi levels, missing glyphs, and color reports.
    ColorGlyphReport colorReport{};
    LayoutCaptureRenderer capture(factory, fresh.m_lines.AsSpan(), fresh.m_units.AsSpan(), fresh.m_runs, colorReport,
                                  request.allowMissingGlyphs);
    if (FAILED(layout.value->Draw(nullptr, &capture, 0.0f, 0.0f)) || capture.failed) {
        return TextLayoutStatus::HostFailed;
    }
    if (capture.hasMissingGlyph && !request.allowMissingGlyphs) {
        return TextLayoutStatus::MissingGlyph;
    }

    // 4. Populate logical clusters with leading/trailing caret geometry from DirectWrite HitTestTextPosition.
    uint32_t clusterStart = 0u;
    for (UINT32 i = 0u; i < actualClusters; ++i) {
        const DWRITE_CLUSTER_METRICS& cm = rawClusters.Data()[i];
        if (cm.length == 0u || cm.length > utf16Len - clusterStart) {
            return TextLayoutStatus::HostFailed;
        }
        const TextUnitMapping& firstUnit = fresh.m_units.Data()[clusterStart];
        FLOAT leadX = 0.0f;
        FLOAT leadY = 0.0f;
        FLOAT trailX = 0.0f;
        FLOAT trailY = 0.0f;
        DWRITE_HIT_TEST_METRICS leadHit{};
        DWRITE_HIT_TEST_METRICS trailHit{};
        if (FAILED(layout.value->HitTestTextPosition(clusterStart, FALSE, &leadX, &leadY, &leadHit)) ||
            FAILED(layout.value->HitTestTextPosition(clusterStart, TRUE, &trailX, &trailY, &trailHit))) {
            return TextLayoutStatus::HostFailed;
        }

        TextClusterInfo cluster{};
        cluster.logicalIndex = i;
        cluster.lineIndex = FindLineForUtf16(fresh.m_lines.AsSpan(), clusterStart);
        cluster.runIndex = firstUnit.runIndex;
        cluster.glyphStart = firstUnit.glyphStart;
        cluster.utf16Start = clusterStart;
        cluster.utf16Length = cm.length;
        fresh.MapUtf16SpanToUtf8(cluster.utf16Start, cluster.utf16Length, cluster.utf8ByteStart,
                                 cluster.utf8ByteLength);
        cluster.bidiLevel = firstUnit.runIndex != 0u ? firstUnit.bidiLevel : static_cast<uint8_t>(leadHit.bidiLevel);
        cluster.isRightToLeft = (cm.isRightToLeft != 0);
        cluster.canWrapLineAfter = (cm.canWrapLineAfter != 0);
        cluster.isWhitespace = (cm.isWhitespace != 0);
        cluster.isNewline = (cm.isNewline != 0);
        cluster.isSoftHyphen = (cm.isSoftHyphen != 0);
        cluster.hasMissingGlyph = capture.hasMissingGlyph;
        cluster.width = cm.width;
        cluster.leadingX = leadX;
        cluster.trailingX = trailX;
        cluster.top = leadHit.top;
        cluster.height = leadHit.height;
        (void)fresh.m_clusters.TryPushBack(cluster);

        for (uint32_t offset = 0u; offset < cm.length; ++offset) {
            fresh.m_units.Data()[clusterStart + offset].clusterIndex = i;
        }
        clusterStart += cm.length;
    }
    if (clusterStart != utf16Len) {
        return TextLayoutStatus::HostFailed;
    }

    // 5. Build visual-to-logical and logical-to-visual cluster mapping (zero-STL stable insertion sort).
    for (uint32_t i = 0u; i < actualClusters; ++i) {
        (void)fresh.m_visualToLogical.TryPushBack(i);
    }
    for (uint32_t i = 1u; i < actualClusters; ++i) {
        const uint32_t keyIdx = fresh.m_visualToLogical.Data()[i];
        const TextClusterInfo& keyCluster = fresh.m_clusters.Data()[keyIdx];
        uint32_t j = i;
        while (j > 0u && ClusterVisualLess(keyCluster, fresh.m_clusters.Data()[fresh.m_visualToLogical.Data()[j - 1u]])) {
            fresh.m_visualToLogical.Data()[j] = fresh.m_visualToLogical.Data()[j - 1u];
            --j;
        }
        fresh.m_visualToLogical.Data()[j] = keyIdx;
    }
    for (uint32_t visualIdx = 0u; visualIdx < actualClusters; ++visualIdx) {
        const uint32_t logicalIdx = fresh.m_visualToLogical.Data()[visualIdx];
        fresh.m_clusters.Data()[logicalIdx].visualIndex = visualIdx;
    }

    const DWRITE_READING_DIRECTION observedDir = layout.value->GetReadingDirection();
    fresh.m_metrics.left = dwMetrics.left;
    fresh.m_metrics.top = dwMetrics.top;
    fresh.m_metrics.width = dwMetrics.width;
    fresh.m_metrics.widthIncludingTrailingWhitespace = dwMetrics.widthIncludingTrailingWhitespace;
    fresh.m_metrics.height = dwMetrics.height;
    fresh.m_metrics.layoutWidth = dwMetrics.layoutWidth;
    fresh.m_metrics.layoutHeight = dwMetrics.layoutHeight;
    fresh.m_metrics.maxBidiReorderingDepth = dwMetrics.maxBidiReorderingDepth;
    fresh.m_metrics.lineCount = actualLines;
    fresh.m_metrics.utf16Length = utf16Len;
    fresh.m_metrics.utf8Length = static_cast<uint32_t>(request.textUtf8.Size());
    fresh.m_metrics.clusterCount = actualClusters;
    fresh.m_metrics.runCount = static_cast<uint32_t>(fresh.m_runs.Size());
    fresh.m_metrics.glyphCount = capture.totalGlyphs;
    fresh.m_metrics.readingDirection = (observedDir == DWRITE_READING_DIRECTION_RIGHT_TO_LEFT)
                                           ? TextReadingDirection::RightToLeft
                                           : TextReadingDirection::LeftToRight;
    fresh.m_metrics.colorReport = colorReport;
    fresh.m_metrics.certifiedShaping = false;

    // Transfer COM ownership only on complete success.
    fresh.m_layout = layout.value;
    layout.value = nullptr;
    outLayout = std::move(fresh);
    return TextLayoutStatus::Ok;
}

} // namespace nova::ui
