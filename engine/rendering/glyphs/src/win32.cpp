#include <nova/glyphs.h>

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <dwrite_2.h>
#include <windows.h>

#include <float.h>
#include <stddef.h>
#include <stdlib.h>
#include <string.h>

static_assert(sizeof(NovaGlyphUtf8) == (sizeof(void*) == 8 ? 16 : 8));
static_assert(sizeof(NovaGlyphRequest) == 3 * sizeof(NovaGlyphUtf8) + 16);
static_assert(offsetof(NovaGlyphRequest, fontSize) == 3 * sizeof(NovaGlyphUtf8));
static_assert(sizeof(NovaGlyphMetrics) == 16);
static_assert(sizeof(NovaGlyphLayout) == 12);
static_assert(sizeof(NovaGlyphLine) == 16);

namespace {
template <class T> struct ComOwner {
    T* value = nullptr;
    ComOwner() = default;
    ComOwner(const ComOwner&) = delete;
    ComOwner& operator=(const ComOwner&) = delete;
    ~ComOwner() {
        if (value) {
            value->Release();
        }
    }
};

// Only POD scratch owned by a single call. No pointers survive publication.
template <class T> class Buffer {
public:
    Buffer() = default;
    Buffer(const Buffer&) = delete;
    Buffer& operator=(const Buffer&) = delete;
    ~Buffer() {
        free(m_data);
    }

    [[nodiscard]] T* Reserve(size_t count) noexcept {
        if (count > m_capacity) {
            if (count > SIZE_MAX / sizeof(T)) {
                return nullptr;
            }
            void* memory = realloc(m_data, count * sizeof(T));
            if (!memory) {
                return nullptr;
            }
            m_data = static_cast<T*>(memory);
            m_capacity = count;
        }
        return m_data;
    }

private:
    T* m_data = nullptr;
    size_t m_capacity = 0;
};

[[nodiscard]] uint32_t Decode(NovaGlyphUtf8 input, wchar_t* output) noexcept {
    if (!input.data || !input.size || memchr(input.data, 0, input.size)) {
        return 0;
    }
    // At most one UTF-16 code unit per input byte. Callers reserve room for the terminator.
    const int bytes = static_cast<int>(input.size);
    const int written = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, input.data, bytes, output, bytes);
    if (written <= 0) {
        return 0;
    }
    output[written] = 0;
    return static_cast<uint32_t>(written);
}

struct Batch {
    ComOwner<IDWriteFactory2> factory;
    ComOwner<IDWriteFontCollection> fonts;
    Buffer<wchar_t> text;
    Buffer<wchar_t> familyName;
    Buffer<uint8_t> coverage;
    Buffer<DWRITE_LINE_METRICS> lines;
};

// Resolve a shaped run through the same system collection as the UI measurement.
// Comparing family indices avoids counting localized aliases as substitutions.
[[nodiscard]] uint32_t FamilyIndex(Batch& batch, IDWriteFontFace& face, UINT32& index) noexcept {
    ComOwner<IDWriteFont> font;
    ComOwner<IDWriteFontFamily> family;
    ComOwner<IDWriteLocalizedStrings> names;
    UINT32 length = 0;
    if (FAILED(batch.fonts.value->GetFontFromFontFace(&face, &font.value)) ||
        FAILED(font.value->GetFontFamily(&family.value)) || FAILED(family.value->GetFamilyNames(&names.value)) ||
        FAILED(names.value->GetStringLength(0, &length)) || length == UINT32_MAX) {
        return NOVA_GLYPH_FAILED;
    }
    wchar_t* name = batch.familyName.Reserve(length + 1u);
    if (!name) {
        return NOVA_GLYPH_CAPACITY;
    }
    BOOL found = FALSE;
    if (FAILED(names.value->GetString(0, name, length + 1u)) ||
        FAILED(batch.fonts.value->FindFamilyName(name, &index, &found)) || !found) {
        return NOVA_GLYPH_FAILED;
    }
    return NOVA_GLYPH_OK;
}

struct Mask {
    uint8_t* alpha;
    uint32_t width;
    uint32_t height;

    [[nodiscard]] uint32_t Paint(Batch& batch, IDWriteGlyphRunAnalysis& run) const noexcept {
        // A grayscale run uses the one-channel texture, including fractional coverage.
        constexpr DWRITE_TEXTURE_TYPE texture = DWRITE_TEXTURE_ALIASED_1x1;
        RECT rect{};
        if (FAILED(run.GetAlphaTextureBounds(texture, &rect))) {
            return NOVA_GLYPH_FAILED;
        }
        const uint32_t left = rect.left > 0 ? static_cast<uint32_t>(rect.left) : 0;
        const uint32_t top = rect.top > 0 ? static_cast<uint32_t>(rect.top) : 0;
        if (rect.right <= rect.left || rect.bottom <= rect.top || rect.right <= 0 || rect.bottom <= 0 ||
            left >= width || top >= height) {
            return NOVA_GLYPH_OK;
        }
        rect.left = static_cast<LONG>(left);
        rect.top = static_cast<LONG>(top);
        if (static_cast<uint32_t>(rect.right) > width) {
            rect.right = static_cast<LONG>(width);
        }
        if (static_cast<uint32_t>(rect.bottom) > height) {
            rect.bottom = static_cast<LONG>(height);
        }
        const uint32_t stride = static_cast<uint32_t>(rect.right - rect.left);
        const uint32_t rows = static_cast<uint32_t>(rect.bottom - rect.top);
        const uint32_t bytes = stride * rows; // Bounded by the checked mask area.
        uint8_t* source = batch.coverage.Reserve(bytes);
        if (!source) {
            return NOVA_GLYPH_CAPACITY;
        }
        if (FAILED(run.CreateAlphaTexture(texture, &rect, source, bytes))) {
            return NOVA_GLYPH_FAILED;
        }
        for (uint32_t y = 0; y < rows; ++y) {
            uint8_t* out = alpha + (top + y) * width + left;
            for (uint32_t x = 0; x < stride; ++x) {
                // Combine overlapping runs with rounded source-over alpha.
                const uint32_t a = source[y * stride + x];
                out[x] = static_cast<uint8_t>(a + (out[x] * (255u - a) + 127u) / 255u);
            }
        }
        return NOVA_GLYPH_OK;
    }
};

// DirectWrite borrows this stack renderer for the duration of layout.Draw.
class Renderer final : public IDWriteTextRenderer {
public:
    Renderer(Batch& batch, UINT32 primary, Mask mask) noexcept : m_batch(batch), m_primary(primary), m_mask(mask) {}

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID id, void** object) override {
        if (!object) {
            return E_POINTER;
        }
        *object = nullptr;
        if (id != __uuidof(IUnknown) && id != __uuidof(IDWriteTextRenderer) && id != __uuidof(IDWritePixelSnapping)) {
            return E_NOINTERFACE;
        }
        *object = static_cast<IDWriteTextRenderer*>(this);
        AddRef();
        return S_OK;
    }

    ULONG STDMETHODCALLTYPE AddRef() override {
        return ++m_refs;
    }
    ULONG STDMETHODCALLTYPE Release() override {
        return --m_refs;
    }
    HRESULT STDMETHODCALLTYPE IsPixelSnappingDisabled(void*, BOOL* disabled) override {
        *disabled = TRUE;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE GetCurrentTransform(void*, DWRITE_MATRIX* matrix) override {
        *matrix = {1, 0, 0, 1, 0, 0};
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE GetPixelsPerDip(void*, FLOAT* scale) override {
        *scale = 1.0f;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE DrawUnderline(void*, FLOAT, FLOAT, const DWRITE_UNDERLINE*, IUnknown*) override {
        return E_NOTIMPL;
    }
    HRESULT STDMETHODCALLTYPE DrawStrikethrough(void*, FLOAT, FLOAT, const DWRITE_STRIKETHROUGH*, IUnknown*) override {
        return E_NOTIMPL;
    }
    HRESULT STDMETHODCALLTYPE DrawInlineObject(void*, FLOAT, FLOAT, IDWriteInlineObject*, BOOL, BOOL,
                                               IUnknown*) override {
        return E_NOTIMPL;
    }
    HRESULT STDMETHODCALLTYPE DrawGlyphRun(void*, FLOAT x, FLOAT y, DWRITE_MEASURING_MODE mode,
                                           const DWRITE_GLYPH_RUN* run, const DWRITE_GLYPH_RUN_DESCRIPTION*,
                                           IUnknown*) override {
        if (status != NOVA_GLYPH_OK || !run || !run->fontFace || (run->glyphCount && !run->glyphIndices)) {
            return E_FAIL;
        }
        if (!run->glyphCount) {
            return S_OK;
        }
        for (UINT32 i = 0; i < run->glyphCount; ++i) {
            if (!run->glyphIndices[i]) {
                status = NOVA_GLYPH_MISSING;
                return E_FAIL;
            }
        }

        UINT32 family = 0;
        status = FamilyIndex(m_batch, *run->fontFace, family);
        if (status != NOVA_GLYPH_OK) {
            return E_FAIL;
        }
        if (family != m_primary) {
            ++fallbacks;
        }
        ComOwner<IDWriteGlyphRunAnalysis> analysis;
        if (FAILED(m_batch.factory.value->CreateGlyphRunAnalysis(
                run, nullptr, DWRITE_RENDERING_MODE_NATURAL_SYMMETRIC, mode, DWRITE_GRID_FIT_MODE_DISABLED,
                DWRITE_TEXT_ANTIALIAS_MODE_GRAYSCALE, x, y, &analysis.value))) {
            status = NOVA_GLYPH_FAILED;
            return E_FAIL;
        }
        status = m_mask.Paint(m_batch, *analysis.value);
        return status == NOVA_GLYPH_OK ? S_OK : E_FAIL;
    }

    uint32_t status = NOVA_GLYPH_OK;
    uint32_t fallbacks = 0;

private:
    Batch& m_batch;
    const UINT32 m_primary;
    const Mask m_mask;
    ULONG m_refs = 1;
};

[[nodiscard]] uint32_t Render(Batch& batch, const NovaGlyphRequest& request, const NovaGlyphLayout& spec,
                              uint8_t* alpha, NovaGlyphMetrics& metrics, NovaGlyphLine* lines) noexcept {
    wchar_t* text = batch.text.Reserve(request.text.size + 1u);
    if (!text) {
        return NOVA_GLYPH_CAPACITY;
    }
    wchar_t family[NOVA_GLYPH_MAX_NAME_BYTES + 1];
    wchar_t language[NOVA_GLYPH_MAX_NAME_BYTES + 1];
    const uint32_t length = Decode(request.text, text);
    if (!length || !Decode(request.family, family) || !Decode(request.language, language)) {
        return NOVA_GLYPH_INVALID;
    }
    UINT32 primary = 0;
    BOOL found = FALSE;
    if (FAILED(batch.fonts.value->FindFamilyName(family, &primary, &found))) {
        return NOVA_GLYPH_FAILED;
    }
    if (!found) {
        return NOVA_GLYPH_MISSING;
    }

    ComOwner<IDWriteTextFormat> format;
    ComOwner<IDWriteTextLayout> layout;
    const DWRITE_WORD_WRAPPING wrap = spec.wrap ? DWRITE_WORD_WRAPPING_WRAP : DWRITE_WORD_WRAPPING_NO_WRAP;
    if (FAILED(batch.factory.value->CreateTextFormat(
            family, batch.fonts.value, static_cast<DWRITE_FONT_WEIGHT>(request.weight), DWRITE_FONT_STYLE_NORMAL,
            DWRITE_FONT_STRETCH_NORMAL, request.fontSize, language, &format.value)) ||
        FAILED(format.value->SetWordWrapping(wrap)) ||
        FAILED(batch.factory.value->CreateTextLayout(text, length, format.value, spec.maxWidth, FLT_MAX,
                                                     &layout.value))) {
        return NOVA_GLYPH_FAILED;
    }
    DWRITE_TEXT_METRICS bounds{};
    if (FAILED(layout.value->GetMetrics(&bounds))) {
        return NOVA_GLYPH_FAILED;
    }
    if (bounds.lineCount != spec.lineCount) {
        return NOVA_GLYPH_INVALID;
    }
    UINT32 written = 0;
    DWRITE_LINE_METRICS single{};
    DWRITE_LINE_METRICS* rows = spec.lineCount == 1 ? &single : batch.lines.Reserve(spec.lineCount);
    if (!rows) {
        return NOVA_GLYPH_CAPACITY;
    }
    if (FAILED(layout.value->GetLineMetrics(rows, spec.lineCount, &written)) || written != spec.lineCount ||
        !(rows[0].baseline > 0 && rows[0].baseline <= bounds.height && bounds.height <= FLT_MAX) ||
        !(bounds.widthIncludingTrailingWhitespace >= 0 && bounds.widthIncludingTrailingWhitespace <= FLT_MAX)) {
        return NOVA_GLYPH_FAILED;
    }
    if (lines) {
        uint32_t remaining = length;
        for (uint32_t i = 0; i < written; ++i) {
            const DWRITE_LINE_METRICS& line = rows[i];
            if (line.length > remaining || line.newlineLength > line.length ||
                !(line.baseline > 0 && line.baseline <= line.height && line.height <= FLT_MAX)) {
                return NOVA_GLYPH_FAILED;
            }
            lines[i] = {line.length, line.newlineLength, line.height, line.baseline};
            remaining -= line.length;
        }
        if (remaining) {
            return NOVA_GLYPH_FAILED;
        }
    }
    Renderer renderer(batch, primary, {alpha, request.width, request.height});
    const HRESULT drawn = layout.value->Draw(nullptr, &renderer, 0, 0);
    if (renderer.status != NOVA_GLYPH_OK) {
        return renderer.status;
    }
    if (FAILED(drawn)) {
        return NOVA_GLYPH_FAILED;
    }
    metrics = {bounds.widthIncludingTrailingWhitespace, bounds.height, rows[0].baseline, renderer.fallbacks};
    return NOVA_GLYPH_OK;
}

[[nodiscard]] uint32_t Rasterize(uint32_t abi, const NovaGlyphRequest* requests, const NovaGlyphLayout* layouts,
                                 uint32_t count, uint8_t* alpha, uint32_t alphaCapacity, NovaGlyphMetrics* metrics,
                                 uint32_t metricsCapacity, NovaGlyphLine* lines, uint32_t lineCapacity) noexcept {
    if (abi != NOVA_GLYPH_ABI) {
        return NOVA_GLYPH_VERSION;
    }
    if (!count) {
        return NOVA_GLYPH_OK;
    }
    if (count > NOVA_GLYPH_MAX_REQUESTS || metricsCapacity < count) {
        return NOVA_GLYPH_CAPACITY;
    }
    if (!requests) {
        return NOVA_GLYPH_INVALID;
    }
    uint32_t total = 0;
    uint32_t totalLines = 0;
    for (uint32_t i = 0; i < count; ++i) {
        const NovaGlyphRequest& item = requests[i];
        if (!item.width || !item.height || !(item.fontSize > 0 && item.fontSize <= FLT_MAX) || !item.weight ||
            item.weight > 999) {
            return NOVA_GLYPH_INVALID;
        }
        if (item.text.size > NOVA_GLYPH_MAX_TEXT_BYTES || item.family.size > NOVA_GLYPH_MAX_NAME_BYTES ||
            item.language.size > NOVA_GLYPH_MAX_NAME_BYTES || item.width > (alphaCapacity - total) / item.height) {
            return NOVA_GLYPH_CAPACITY;
        }
        total += item.width * item.height;
        if (layouts) {
            const NovaGlyphLayout& spec = layouts[i];
            if (!(spec.maxWidth > 0 && spec.maxWidth <= FLT_MAX) || spec.wrap > 1 || !spec.lineCount ||
                spec.lineCount > item.text.size + 1u) {
                return NOVA_GLYPH_INVALID;
            }
            if (spec.lineCount > lineCapacity - totalLines) {
                return NOVA_GLYPH_CAPACITY;
            }
            totalLines += spec.lineCount;
        }
    }
    if (!alpha || !metrics) {
        return NOVA_GLYPH_INVALID;
    }

    // DirectWrite can reject a later run after drawing earlier ones. Stage
    // all outputs locally so failures leave the entire previous batch intact.
    Buffer<uint8_t> masks;
    Buffer<NovaGlyphMetrics> records;
    Buffer<NovaGlyphLine> lineRecords;
    uint8_t* pixels = masks.Reserve(total);
    NovaGlyphMetrics* rows = records.Reserve(count);
    NovaGlyphLine* stagedLines = lineRecords.Reserve(totalLines);
    if (!pixels || !rows || (totalLines && !stagedLines)) {
        return NOVA_GLYPH_CAPACITY;
    }
    memset(pixels, 0, total);
    Batch batch;
    if (FAILED(DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory2),
                                   reinterpret_cast<IUnknown**>(&batch.factory.value))) ||
        FAILED(batch.factory.value->GetSystemFontCollection(&batch.fonts.value))) {
        return NOVA_GLYPH_FAILED;
    }
    uint32_t offset = 0;
    uint32_t lineOffset = 0;
    for (uint32_t i = 0; i < count; ++i) {
        const NovaGlyphLayout spec = layouts ? layouts[i] : NovaGlyphLayout{static_cast<float>(requests[i].width), 0, 1};
        const uint32_t status = Render(batch, requests[i], spec, pixels + offset, rows[i],
                                       stagedLines ? stagedLines + lineOffset : nullptr);
        if (status != NOVA_GLYPH_OK) {
            return status;
        }
        offset += requests[i].width * requests[i].height;
        lineOffset += spec.lineCount;
    }
    memcpy(alpha, pixels, total);
    memcpy(metrics, rows, count * sizeof(*metrics));
    if (totalLines) {
        memcpy(lines, stagedLines, totalLines * sizeof(*lines));
    }
    return NOVA_GLYPH_OK;
}
} // namespace

uint32_t NovaGlyphRasterize(uint32_t abi, const NovaGlyphRequest* requests, uint32_t count, uint8_t* alpha,
                            uint32_t alphaCapacity, NovaGlyphMetrics* metrics, uint32_t metricsCapacity) noexcept {
    return Rasterize(abi, requests, nullptr, count, alpha, alphaCapacity, metrics, metricsCapacity, nullptr, 0);
}

uint32_t NovaGlyphRasterizeLayout(uint32_t abi, const NovaGlyphRequest* requests, const NovaGlyphLayout* layouts,
                                  uint32_t count, uint8_t* alpha, uint32_t alphaCapacity, NovaGlyphMetrics* metrics,
                                  uint32_t metricsCapacity, NovaGlyphLine* lines, uint32_t lineCapacity) noexcept {
    if (abi != NOVA_GLYPH_ABI) {
        return NOVA_GLYPH_VERSION;
    }
    if (count && (!layouts || !lines)) {
        return NOVA_GLYPH_INVALID;
    }
    return Rasterize(abi, requests, layouts, count, alpha, alphaCapacity, metrics, metricsCapacity, lines, lineCapacity);
}
