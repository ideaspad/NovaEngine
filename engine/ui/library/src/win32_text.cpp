#include <nova/ui_win32_text.hpp>

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <dwrite.h>
#include <windows.h>

#include <float.h>
#include <limits.h>
#include <stdlib.h>
#include <string.h>

namespace nova::ui::layout {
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

// Short labels and the first few lines use caller-stack scratch. Longer
// results own their checked temporary allocation only until layout returns.
template <class T, size_t N> class Scratch {
public:
    Scratch() = default;
    Scratch(const Scratch&) = delete;
    Scratch& operator=(const Scratch&) = delete;
    ~Scratch() {
        free(m_heap);
    }

    [[nodiscard]] T* Allocate(size_t count) noexcept {
        if (count <= N) {
            return m_inline;
        }
        if (m_heap || count > SIZE_MAX / sizeof(T)) {
            return nullptr;
        }
        m_heap = static_cast<T*>(malloc(count * sizeof(T)));
        return m_heap;
    }

private:
    T m_inline[N];
    T* m_heap = nullptr;
};

struct WideText {
    Scratch<wchar_t, 128> buffer;
    wchar_t* data = nullptr;
    uint32_t length = 0;

    [[nodiscard]] Status Decode(Utf8 input, uint32_t limit) noexcept {
        if (!input.data || !input.size) {
            return Status::InvalidArgument;
        }
        if (input.size > limit || input.size > INT_MAX) {
            return Status::Capacity;
        }
        if (memchr(input.data, 0, input.size)) {
            return Status::InvalidArgument;
        }
        // Each UTF-16 code unit consumes at least one source byte.
        data = buffer.Allocate(input.size + 1u);
        if (!data) {
            return Status::Capacity;
        }
        const int bytes = static_cast<int>(input.size);
        const int written = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, input.data, bytes, data, bytes);
        if (written <= 0) {
            return Status::InvalidArgument;
        }
        data[written] = 0;
        length = static_cast<uint32_t>(written);
        return Status::Ok;
    }
};

// Resolve the family of the face DirectWrite actually chose. Comparing
// collection indices also handles a requested family's localized aliases.
[[nodiscard]] Status FamilyIndex(IDWriteFontCollection& collection, IDWriteFontFace& face, UINT32& index) noexcept {
    ComOwner<IDWriteFont> font;
    ComOwner<IDWriteFontFamily> family;
    ComOwner<IDWriteLocalizedStrings> names;
    UINT32 length = 0;
    if (FAILED(collection.GetFontFromFontFace(&face, &font.value)) ||
        FAILED(font.value->GetFontFamily(&family.value)) || FAILED(family.value->GetFamilyNames(&names.value)) ||
        FAILED(names.value->GetStringLength(0, &length)) || length == UINT32_MAX) {
        return Status::MeasureFailed;
    }
    Scratch<wchar_t, 64> buffer;
    wchar_t* name = buffer.Allocate(length + 1u);
    if (!name) {
        return Status::Capacity;
    }
    BOOL found = FALSE;
    if (FAILED(names.value->GetString(0, name, length + 1u)) ||
        FAILED(collection.FindFamilyName(name, &index, &found)) || !found) {
        return Status::MeasureFailed;
    }
    return Status::Ok;
}

// The layout borrows this renderer only during Draw. It inspects shaped
// glyphs without a render target, a graphics device, or an extra layout.
class GlyphRuns final : public IDWriteTextRenderer {
public:
    GlyphRuns(IDWriteFontCollection& collection, UINT32 primary) noexcept
        : m_collection(collection), m_primary(primary) {}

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
    HRESULT STDMETHODCALLTYPE DrawGlyphRun(void*, FLOAT, FLOAT, DWRITE_MEASURING_MODE, const DWRITE_GLYPH_RUN* run,
                                           const DWRITE_GLYPH_RUN_DESCRIPTION*, IUnknown*) override {
        if (!run || !run->fontFace || (run->glyphCount && !run->glyphIndices)) {
            return E_UNEXPECTED;
        }
        for (UINT32 i = 0; i < run->glyphCount; ++i) {
            if (!run->glyphIndices[i]) {
                status = Status::MissingResource;
                return E_FAIL;
            }
        }
        UINT32 family = 0;
        status = FamilyIndex(m_collection, *run->fontFace, family);
        if (status != Status::Ok) {
            return E_FAIL;
        }
        if (family != m_primary && run->glyphCount) {
            ++fallbacks;
        }
        return S_OK;
    }

    Status status = Status::Ok;
    uint32_t fallbacks = 0;

private:
    IDWriteFontCollection& m_collection;
    const UINT32 m_primary;
    ULONG m_refs = 1;
};

[[nodiscard]] Status Metrics(IDWriteTextLayout& layout, GlyphRuns& runs, TextMetrics& output) noexcept {
    DWRITE_TEXT_METRICS bounds{};
    if (FAILED(layout.GetMetrics(&bounds)) || !bounds.lineCount || !(bounds.height > 0 && bounds.height <= FLT_MAX) ||
        !(bounds.widthIncludingTrailingWhitespace >= 0 && bounds.widthIncludingTrailingWhitespace <= FLT_MAX)) {
        return Status::MeasureFailed;
    }
    Scratch<DWRITE_LINE_METRICS, 8> buffer;
    DWRITE_LINE_METRICS* lines = buffer.Allocate(bounds.lineCount);
    if (!lines) {
        return Status::Capacity;
    }
    UINT32 written = 0;
    if (FAILED(layout.GetLineMetrics(lines, bounds.lineCount, &written)) || written != bounds.lineCount ||
        !(lines[0].baseline > 0 && lines[0].baseline <= bounds.height)) {
        return Status::MeasureFailed;
    }
    const HRESULT draw = layout.Draw(nullptr, &runs, 0, 0);
    if (runs.status != Status::Ok) {
        return runs.status;
    }
    if (FAILED(draw)) {
        return Status::MeasureFailed;
    }
    output = {bounds.widthIncludingTrailingWhitespace, bounds.height, lines[0].baseline, bounds.lineCount,
              runs.fallbacks};
    return Status::Ok;
}
} // namespace

Status MeasureDirectWrite(void*, const TextRequest& request, TextMetrics& output) noexcept {
    if (!(request.fontSize > 0 && request.fontSize <= FLT_MAX && request.maxWidth > 0 && request.maxWidth <= FLT_MAX) ||
        request.weight == 0 || request.weight > 999) {
        return Status::InvalidArgument;
    }
    WideText text;
    WideText family;
    WideText language;
    Status status = text.Decode(request.text, kMaxTextBytes);
    if (status != Status::Ok) {
        return status;
    }
    status = family.Decode(request.family, kMaxNameBytes);
    if (status != Status::Ok) {
        return status;
    }
    status = language.Decode(request.language, kMaxNameBytes);
    if (status != Status::Ok) {
        return status;
    }

    ComOwner<IDWriteFactory> factory;
    ComOwner<IDWriteFontCollection> collection;
    UINT32 primary = 0;
    BOOL found = FALSE;
    if (FAILED(DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory),
                                   reinterpret_cast<IUnknown**>(&factory.value))) ||
        FAILED(factory.value->GetSystemFontCollection(&collection.value)) ||
        FAILED(collection.value->FindFamilyName(family.data, &primary, &found))) {
        return Status::MeasureFailed;
    }
    if (!found) {
        return Status::MissingResource;
    }

    ComOwner<IDWriteTextFormat> format;
    ComOwner<IDWriteTextLayout> layout;
    const DWRITE_WORD_WRAPPING wrapping = request.wrap ? DWRITE_WORD_WRAPPING_WRAP : DWRITE_WORD_WRAPPING_NO_WRAP;
    if (FAILED(factory.value->CreateTextFormat(
            family.data, collection.value, static_cast<DWRITE_FONT_WEIGHT>(request.weight), DWRITE_FONT_STYLE_NORMAL,
            DWRITE_FONT_STRETCH_NORMAL, request.fontSize, language.data, &format.value)) ||
        FAILED(format.value->SetWordWrapping(wrapping)) ||
        FAILED(factory.value->CreateTextLayout(text.data, text.length, format.value, request.maxWidth, FLT_MAX,
                                               &layout.value))) {
        return Status::MeasureFailed;
    }
    GlyphRuns runs(*collection.value, primary);
    return Metrics(*layout.value, runs, output);
}
} // namespace nova::ui::layout
