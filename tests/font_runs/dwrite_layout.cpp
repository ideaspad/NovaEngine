// Isolated Windows API probe. This executable observes an actual text layout.
// No glyph or hit-test data is synthesized from a host capability declaration.
#include "internal/win32_glyph.hpp"

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <dwrite.h>
#include <math.h>
#include <stdio.h>

namespace {

constexpr UINT32 kLimit = 64;

#define VERIFY(expr) do { if (!(expr)) { printf("DirectWrite failure at %d: %s\n", __LINE__, #expr); return false; } } while (false)

template<class T>
class ComOwner {
public:
    ComOwner() = default;
    ~ComOwner() { if (value) value->Release(); }
    ComOwner(const ComOwner&) = delete;
    ComOwner& operator=(const ComOwner&) = delete;
    T* value = nullptr;
};

struct Unit {
    UINT32 run = 0;
    UINT32 glyphStart = 0;
    UINT32 level = 0;
    UINT32 start = 0;
    UINT32 count = 0;
    float leading = 0;
    float trailing = 0;
    float centerY = 0;
};

struct Observations {
    Unit units[kLimit]{};
    UINT32 runs = 0;
    UINT32 glyphs = 0;
    UINT32 clusters = 0;
    UINT32 selectionRects = 0;
    UINT32 hitChecks = 0;
    UINT32 unitsObserved = 0;
    bool baseRtl = false;
};

// Stack lifetime spans the synchronous IDWriteTextLayout::Draw only.
class Capture final : public IDWriteTextRenderer {
public:
    Capture(Observations& output, UINT32 count) : result(output), length(count) {}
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
        return E_NOTIMPL;
    }
    HRESULT STDMETHODCALLTYPE DrawStrikethrough(void*, FLOAT, FLOAT, const DWRITE_STRIKETHROUGH*, IUnknown*) override {
        return E_NOTIMPL;
    }
    HRESULT STDMETHODCALLTYPE DrawInlineObject(void*, FLOAT, FLOAT, IDWriteInlineObject*, BOOL, BOOL, IUnknown*) override {
        return E_NOTIMPL;
    }
    HRESULT STDMETHODCALLTYPE DrawGlyphRun(void*, FLOAT, FLOAT, DWRITE_MEASURING_MODE,
            const DWRITE_GLYPH_RUN* run, const DWRITE_GLYPH_RUN_DESCRIPTION* desc, IUnknown*) override {
        if (!run || !desc || !desc->clusterMap || !run->glyphIndices || !run->glyphCount ||
            !desc->stringLength || desc->textPosition >= length ||
            desc->stringLength > length - desc->textPosition) return E_UNEXPECTED;
        for (UINT32 i = 0; i < run->glyphCount; ++i) {
            if (!run->glyphIndices[i]) return E_FAIL;
        }
        ++result.runs;
        for (UINT32 i = 0; i < desc->stringLength; ++i) {
            auto& unit = result.units[desc->textPosition + i];
            if (unit.run || desc->clusterMap[i] >= run->glyphCount) return E_UNEXPECTED;
            unit.run = result.runs;
            unit.glyphStart = desc->clusterMap[i];
            unit.level = run->bidiLevel;
            ++result.unitsObserved;
        }
        result.glyphs += run->glyphCount;
        return S_OK;
    }
private:
    Observations& result;
    const UINT32 length;
    ULONG refs = 1;
};

bool MakeLayout(IDWriteFactory& factory, const wchar_t* text, UINT32 length, bool rtl,
                ComOwner<IDWriteTextLayout>& layout) {
    ComOwner<IDWriteTextFormat> format;
    VERIFY(SUCCEEDED(factory.CreateTextFormat(L"Segoe UI", nullptr, DWRITE_FONT_WEIGHT_NORMAL, DWRITE_FONT_STYLE_NORMAL,
                                             DWRITE_FONT_STRETCH_NORMAL, 32.0f, L"", &format.value)));
    VERIFY(SUCCEEDED(format.value->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP)));
    VERIFY(SUCCEEDED(format.value->SetReadingDirection(rtl ? DWRITE_READING_DIRECTION_RIGHT_TO_LEFT :
                                                             DWRITE_READING_DIRECTION_LEFT_TO_RIGHT)));
    VERIFY(SUCCEEDED(format.value->SetTextAlignment(rtl ? DWRITE_TEXT_ALIGNMENT_TRAILING :
                                                         DWRITE_TEXT_ALIGNMENT_LEADING)));
    VERIFY(SUCCEEDED(factory.CreateTextLayout(text, length, format.value, 8192.0f, 4096.0f, &layout.value)));
    return true;
}

bool CheckHit(IDWriteTextLayout& layout, const Unit& unit, bool trailing) {
    // Probe strictly inside each half. A shared edge itself can belong to either run.
    const float fraction = trailing ? 0.75f : 0.25f;
    const float x = unit.leading + fraction * (unit.trailing - unit.leading);
    BOOL isTrailing = FALSE;
    BOOL inside = FALSE;
    DWRITE_HIT_TEST_METRICS hit{};
    VERIFY(SUCCEEDED(layout.HitTestPoint(x, unit.centerY, &isTrailing, &inside, &hit)));
    VERIFY(inside && hit.isText && (isTrailing != FALSE) == trailing);
    VERIFY(hit.textPosition == unit.start && hit.length == unit.count && hit.bidiLevel == unit.level);
    return true;
}

bool Observe(IDWriteTextLayout& layout, UINT32 length, UINT32 capacity, Observations& published, HRESULT& status) {
    VERIFY(length && length <= kLimit && capacity <= kLimit);
    Observations fresh{};
    DWRITE_CLUSTER_METRICS metrics[kLimit]{};
    status = layout.GetClusterMetrics(metrics, capacity, &fresh.clusters);
    if (FAILED(status)) return false;
    VERIFY(fresh.clusters && fresh.clusters <= capacity);
    Capture capture(fresh, length);
    VERIFY(SUCCEEDED(layout.Draw(nullptr, &capture, 0, 0)));
    VERIFY(fresh.runs && fresh.glyphs && fresh.unitsObserved == length);
    const auto direction = layout.GetReadingDirection();
    VERIFY(direction == DWRITE_READING_DIRECTION_LEFT_TO_RIGHT || direction == DWRITE_READING_DIRECTION_RIGHT_TO_LEFT);
    fresh.baseRtl = direction == DWRITE_READING_DIRECTION_RIGHT_TO_LEFT;
    UINT32 start = 0;
    for (UINT32 i = 0; i < fresh.clusters; ++i) {
        const auto& metric = metrics[i];
        VERIFY(metric.length && metric.length <= length - start && metric.width > 0.0f);
        auto& unit = fresh.units[start];
        unit.start = start;
        unit.count = metric.length;
        DWRITE_HIT_TEST_METRICS leading{}, trailing{};
        float top = 0.0f;
        VERIFY(SUCCEEDED(layout.HitTestTextPosition(start, FALSE, &unit.leading, &top, &leading)));
        VERIFY(SUCCEEDED(layout.HitTestTextPosition(start, TRUE, &unit.trailing, &top, &trailing)));
        VERIFY(leading.textPosition == start && trailing.textPosition == start);
        VERIFY(leading.length == metric.length && trailing.length == metric.length);
        VERIFY(leading.height > 0.0f && !leading.isTrimmed && !trailing.isTrimmed);
        unit.centerY = leading.top + leading.height * 0.5f;
        VERIFY(fabsf(fabsf(unit.trailing - unit.leading) - metric.width) < 0.05f);
        VERIFY((unit.trailing < unit.leading) == ((unit.level & 1u) != 0));
        VERIFY((metric.isRightToLeft != 0) == ((unit.level & 1u) != 0));
        VERIFY(CheckHit(layout, unit, false) && CheckHit(layout, unit, true));
        fresh.hitChecks += 2;
        for (UINT32 offset = 1; offset < metric.length; ++offset) {
            auto& continuation = fresh.units[start + offset];
            VERIFY(continuation.run == unit.run && continuation.glyphStart == unit.glyphStart);
            continuation.start = start;
            continuation.count = metric.length;
        }
        start += metric.length;
    }
    VERIFY(start == length);
    DWRITE_TEXT_METRICS bounds{};
    VERIFY(SUCCEEDED(layout.GetMetrics(&bounds)) && bounds.lineCount == 1);
    const float outside[] = {bounds.left - 2.0f, bounds.left + bounds.widthIncludingTrailingWhitespace + 2.0f};
    for (float x : outside) {
        DWRITE_HIT_TEST_METRICS nearest{};
        BOOL trailing = FALSE;
        BOOL inside = TRUE;
        VERIFY(SUCCEEDED(layout.HitTestPoint(x, fresh.units[0].centerY, &trailing, &inside, &nearest)));
        VERIFY(!inside && nearest.textPosition < length);
    }
    DWRITE_HIT_TEST_METRICS rects[kLimit]{};
    VERIFY(SUCCEEDED(layout.HitTestTextRange(0, length, 0, 0, rects, kLimit, &fresh.selectionRects)));
    VERIFY(fresh.selectionRects && fresh.selectionRects <= kLimit);
    bool selected[kLimit]{};
    for (UINT32 i = 0; i < fresh.selectionRects; ++i) {
        const auto& r = rects[i];
        VERIFY(r.textPosition < length && r.length > 0 && r.length <= length - r.textPosition);
        for (UINT32 j = 0; j < r.length; ++j) {
            const auto index = r.textPosition + j;
            VERIFY(!selected[index]);
            selected[index] = true;
        }
    }
    for (UINT32 i = 0; i < length; ++i) VERIFY(selected[i]);
    published = fresh;
    return true;
}

void Report(const char* name, const Observations& observed) {
    printf("layout=%s base=%s units=%u clusters=%u glyphs=%u runs=%u hits=%u selections=%u\n", name,
           observed.baseRtl ? "RTL" : "LTR", observed.unitsObserved, observed.clusters,
           observed.glyphs, observed.runs, observed.hitChecks, observed.selectionRects);
    for (UINT32 i = 0; i < observed.unitsObserved; ++i) {
        const auto& u = observed.units[i];
        printf("  utf16=%u run=%u glyphStart=%u level=%u cluster=[%u,%u) leading=%.3f trailing=%.3f\n",
               i, u.run, u.glyphStart, u.level, u.start, u.start + u.count,
               observed.units[u.start].leading, observed.units[u.start].trailing);
    }
}

// All mixed samples have a strong Latin span, an RTL span and three digits.
bool CheckMixed(const Observations& o, bool rtl) {
    VERIFY(o.baseRtl == rtl && o.runs >= 3 && o.selectionRects >= 3);
    const auto& u = o.units;
    VERIFY(u[0].leading < u[1].leading && u[1].leading < u[2].leading);
    VERIFY(u[4].leading > u[5].leading && u[5].leading > u[6].leading);
    VERIFY(u[8].leading < u[9].leading && u[9].leading < u[10].leading);
    VERIFY((u[0].leading > u[4].leading) == rtl);
    return true;
}
} // namespace

bool ProbeDirectWriteLayout(nova::ui::Win32GlyphRasterizer& host) noexcept {
    ComOwner<IDWriteFactory> factory;
    VERIFY(SUCCEEDED(DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory),
                                        reinterpret_cast<IUnknown**>(&factory.value))));
    ComOwner<IDWriteTextLayout> old;
    VERIFY(MakeLayout(*factory.value, L"e\u0301X", 3u, false, old));
    Observations active{};
    HRESULT status = E_FAIL;
    VERIFY(Observe(*old.value, 3, kLimit, active, status));
    Report("combining", active);
    VERIFY(active.clusters == 2 && active.units[0].count == 2 &&
           active.units[0].glyphStart == active.units[1].glyphStart && active.units[1].start == 0);
    ComOwner<IDWriteTextLayout> astral;
    VERIFY(MakeLayout(*factory.value, L"\U0001F600Z", 3u, false, astral));
    Observations surrogate{};
    VERIFY(Observe(*astral.value, 3, kLimit, surrogate, status));
    VERIFY(surrogate.clusters == 2 && surrogate.units[0].count == 2 && surrogate.units[1].start == 0);
    Report("surrogate", surrogate);

    const auto before = active.units[0];
    struct Example { const char* name; const char* text; bool rtl; };
    const Example mixed[] = {{"he-LTR", "ABC אבג 123", false}, {"he-RTL", "ABC אבג 123", true},
                             {"ar-LTR", "ABC سعر 123", false}, {"ar-RTL", "ABC سعر 123", true}};
    for (const auto& sample : mixed) {
        wchar_t text[kLimit]{};
        const int size = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, sample.text, -1, text, kLimit);
        VERIFY(size == 12);
        ComOwner<IDWriteTextLayout> candidate;
        VERIFY(MakeLayout(*factory.value, text, static_cast<UINT32>(size - 1), sample.rtl, candidate));
        // Real insufficient-buffer failure. Keep the previous observation and
        // use its original live layout again before retrying the same candidate.
        VERIFY(!Observe(*candidate.value, 11, 1, active, status));
        VERIFY(status == HRESULT_FROM_WIN32(ERROR_INSUFFICIENT_BUFFER));
        printf("layout=%s insufficient=0x%08lx\n", sample.name, static_cast<unsigned long>(status));
        VERIFY(active.clusters == 2 && active.units[0].leading == before.leading &&
               active.units[0].trailing == before.trailing);
        VERIFY(CheckHit(*old.value, active.units[0], false) && CheckHit(*old.value, active.units[0], true));
        Observations retry{};
        VERIFY(Observe(*candidate.value, 11, kLimit, retry, status));
        Report(sample.name, retry);
        VERIFY(CheckMixed(retry, sample.rtl));
        DWRITE_TEXT_METRICS metrics{};
        VERIFY(SUCCEEDED(candidate.value->GetMetrics(&metrics)));
        nova::ui::GlyphRasterizeRequest req{};
        req.family = "Segoe UI";
        req.pixelSize = 32;
        req.runUtf8 = sample.text;
        req.runRtl = sample.rtl;
        static uint8_t pixels[1024 * 128];
        nova::ui::RasterizedGlyphInfo rendered{};
        VERIFY(host.RasterizeGlyph(req, {pixels, sizeof(pixels)}, rendered));
        VERIFY(rendered.found && rendered.advancePx == static_cast<int>(metrics.widthIncludingTrailingWhitespace + 0.5f));
    }
    printf("NOVA_DIRECTWRITE_LAYOUT_PASS\n");
    return true;
}
