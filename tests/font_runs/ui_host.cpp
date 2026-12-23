#include "ui.hpp"
#include "backends/null/null_device.hpp"
#include "localization_server.hpp"
#include "renderer2d.hpp"
#include <stdio.h>

#if defined(__EMSCRIPTEN__)
#include <emscripten.h>
#else
#include "internal/win32_glyph.hpp"
#endif

using namespace nova;
using namespace nova::ui;
namespace {

#define CHECK(x) do { if (!(x)) { printf("FAILED line %d %s\n", __LINE__, #x); return false; } } while(false)

using Consumer = UiLocaleConsumer<i18n::ICheckedLocaleConsumer, i18n::LocaleSnapshot>;

class Hud final : public Consumer {
public:
    using Consumer::Consumer;
    const char* text = "سعر 123 A";
    Result<void> BuildLocale(UiSystem& ui, const i18n::LocaleSnapshot& candidate, UiLocaleView& out) noexcept override {
        const auto ctx = ui.CreateContext(candidate.generation == 1 ? "one" : "two", 800, 480);
        if (!ctx) return ctx.GetError();
        out.context = ctx.Value();
        auto available = RequireText(text, 32);
        if (!available) return available;
        char source[1024];
        snprintf(source, sizeof(source), "<rml><head><link type='text/rcss' href='ui.rcss'/></head>"
                 "<body><button id='go'>%s</button></body></rml>", text);
        const auto doc = ui.LoadDocumentFromMemory(out.context, source, "hud.rml");
        if (!doc) return doc.GetError();
        out.document = doc.Value();
        const auto button = ui.FindElementById(out.context, out.document, "go");
        if (!button) return button.GetError();
        out.anchor = button.Value();
        return Result<void>::Success();
    }

    Result<void> ValidateOwner(const i18n::LocaleSnapshot&, const UiLocaleView&) noexcept override {
        return Result<void>::Success();
    }
};

// Fixed metrics isolate dictionary residency from native font caches and page pressure.
class IdentityProbe final : public IGlyphRasterizer {
public:
    bool SupportsTextRuns() const noexcept override { return true; }
    GlyphRasterizerBackend BackendKind() const noexcept override {
        return GlyphRasterizerBackend::DesktopDeterministic;
    }
    FontFaceMetrics QueryFaceMetrics(StringView, uint16_t, uint16_t, float) const noexcept override { return {}; }
    bool RasterizeGlyph(const GlyphRasterizeRequest& req, Span<uint8_t>, RasterizedGlyphInfo& info) noexcept override {
        info = {};
        info.advancePx = 1;
        info.isWhitespace = true;
        info.found = req.runUtf8.Size() == 4096;
        return info.found;
    }
};

bool Dictionary(HeapAllocator& heap) {
    IdentityProbe probe;
    DynamicGlyphAtlas atlas;
    CHECK(atlas.Initialize(heap.Context(), {}));
    const auto start = heap.ActiveBytes();
    char data[4097];
    memset(data, 'a', sizeof(data));
    CHECK(atlas.ResolveRun({}, "NovaCJK", probe, {data, sizeof(data)}, false).isPlaceholder);
    uint64_t resident = 0;
    uint64_t beforeRotation = 0;
    for (size_t i = 0; i < 256; ++i) {
        data[4094] = static_cast<char>('A' + (i >> 4));
        data[4095] = static_cast<char>('A' + (i & 15u));
        CHECK(!atlas.ResolveRun({}, "NovaCJK", probe, {data, 4096}, false).isPlaceholder);
        if (i == 127) {
            resident = heap.ActiveBytes() - start;
            const auto count = atlas.Stats().glyphsRasterized;
            // Caller supplies valid UTF-8 but the host refuses this length.
            CHECK(atlas.ResolveRun({}, "NovaCJK", probe, {data, 4095}, false).isPlaceholder);
            data[4094] = 'A';
            data[4095] = 'A';
            CHECK(!atlas.ResolveRun({}, "NovaCJK", probe, {data, 4096}, false).isPlaceholder);
            CHECK(atlas.Stats().glyphsRasterized == count && heap.ActiveBytes() - start == resident);
            beforeRotation = heap.TotalAllocationCount();
        }
    }
    CHECK(heap.ActiveBytes() - start == resident && resident >= 128 * 4096);
    CHECK(heap.TotalAllocationCount() == beforeRotation);
    const auto allocations = heap.TotalAllocationCount();
    CHECK(!atlas.ResolveRun({}, "NovaCJK", probe, {data, 4096}, false).isPlaceholder);
    CHECK(heap.TotalAllocationCount() == allocations);
    printf("Run identities 128x4096 resident=%llu rotated=128 hotAlloc=0\n",
           static_cast<unsigned long long>(resident));
    return true;
}

// Force page crossings independent of installed fonts. Use the actual layout,
// font bridge, page upload callback, and Graphics2D submission path.
class FixedTiles final : public IGlyphRasterizer {
public:
    GlyphRasterizerBackend BackendKind() const noexcept override { return GlyphRasterizerBackend::DesktopDeterministic; }
    FontFaceMetrics QueryFaceMetrics(StringView, uint16_t, uint16_t, float) const noexcept override {
        FontFaceMetrics m{};
        m.lineSpacing = 32;
        m.ascent = 24;
        m.descent = 8;
        return m;
    }
    bool RasterizeGlyph(const GlyphRasterizeRequest& req, Span<uint8_t> pixels, RasterizedGlyphInfo& info) noexcept override {
        info = {};
        info.found = true;
        info.advancePx = 24;
        if (req.codepoint == ' ') {
            info.isWhitespace = true;
            return true;
        }
        info.bitmapWidth = 24;
        info.bitmapHeight = 24;
        info.bearingY = 24;
        if (pixels.Size() < 24 * 24) {
            info.hostFailed = true;
            return false;
        }
        memset(pixels.Data(), 255, 24 * 24);
        return true;
    }
};

bool WrappedLines(HeapAllocator& heap) {
    const auto alloc = heap.Context();
    rhi::DeviceDesc desc{};
    desc.backend = rhi::BackendType::Null;
    auto dev = rhi::NullDevice::Create(alloc, desc);
    CHECK(dev);
    render::Graphics2D graphics;
    CHECK(graphics.Initialize(alloc, 256u, 1024u, 2048u));
    FixedTiles tiles;
    UiSystem ui;
    UiSystemConfig cfg{};
    cfg.allocator = alloc;
    cfg.device = dev.Value().Get();
    cfg.graphics2D = &graphics;
    cfg.rasterizer = &tiles;
    cfg.atlasConfig.pageWidth = 64;
    cfg.atlasConfig.pageHeight = 64;
    cfg.atlasConfig.maxPages = 2;
    cfg.meshSubmitMode = UiMeshSubmitMode::CpuTransformed;
    CHECK(ui.Initialize(cfg));
    CHECK(ui.SetMemoryFile("labels.rcss", "body { font-family: NovaCJK; font-size:32px; width:100%; height:100%; }"
                            "button { display:block; width:25px; }"));
    const auto ctx = ui.CreateContext("wrap", 400, 500);
    CHECK(ctx);
    ui.BeginFrame();
    const auto doc = ui.LoadDocumentFromMemory(ctx.Value(), "<rml><head><link type='text/rcss' href='labels.rcss'/></head>"
                 "<body><button id='label'>A B C D E</button></body></rml>", "labels.rml");
    CHECK(doc);
    const auto el = ui.FindElementById(ctx.Value(), doc.Value(), "label");
    CHECK(el);
    rhi::TextureHandle pages[2]{};
    auto draw = [&](const char* replacement, unsigned glyphs, const char* pageOrder, bool fail = false) {
        ui.BeginFrame();
        graphics.BeginFrame();
        if (replacement) CHECK(ui.SetElementText(el.Value(), replacement));
        CHECK(ui.UpdateContext(ctx.Value()));
        if (fail) dev.Value()->SimulateNextSubmitFailure();
        const auto result = ui.RenderContext(ctx.Value());
        printf("label=%s calls=%u items=%u vertices=%u expected=%u ok=%u fail=%u\n",
               replacement ? replacement : "repeat", unsigned(ui.GetContextStats(ctx.Value()).generateStringCalls),
               unsigned(graphics.Items().Size()), unsigned(graphics.MeshVertices().Size()), glyphs * 4,
               unsigned(result.IsOk()), unsigned(fail));
        ui.NotifyFrameSubmitted({});
        dev.Value()->CompleteAllSubmissions();
        if (fail) return !result && graphics.Items().IsEmpty() && graphics.MeshVertices().IsEmpty();
        const auto vertices = graphics.MeshVertices();
        const auto items = graphics.Items();
        CHECK(result && vertices.Size() == glyphs * 4 && items.Size() == strlen(pageOrder));
        for (size_t i = 4; i < vertices.Size(); i += 4) CHECK(vertices.Data()[i].y > vertices.Data()[i - 4].y);
        for (size_t i = 0; i < items.Size(); ++i) {
            const unsigned page = static_cast<unsigned>(pageOrder[i] - '0');
            const auto texture = items.Data()[i].sourceTexture;
            CHECK(page < 2u && texture.IsValid());
            if (!pages[page].IsValid()) pages[page] = texture;
            CHECK(pages[page] == texture && !(pages[1u - page] == texture));
        }
        return true;
    };
    // A and B fit on the first page below the reserved placeholder.
    // The next three glyphs occupy the second page. Retry a failed texture
    // callback, render the cached layout, then change the line and page order.
    CHECK(draw(nullptr, 5, "01", true));
    CHECK(draw(nullptr, 5, "01"));
    CHECK(draw(nullptr, 5, "01"));
    CHECK(draw("E", 1, "1"));
    CHECK(draw("A", 1, "0"));
    CHECK(draw("E D C B A", 5, "10"));
    CHECK(draw(nullptr, 5, "10"));
    CHECK(draw("A B C", 3, "01"));
    CHECK(draw("A E A", 3, "010"));
    CHECK(draw("E", 1, "1"));
    CHECK(ui.GetAtlas()->Stats().placeholderFallbackCount == 0);
    ui.Shutdown();
    return true;
}

#if defined(_WIN32)
// Observe the actual full run that reaches the Windows host. Forward every
// measurement and raster request unchanged, including failed upload retries.
class DirectionProbe final : public IGlyphRasterizer {
public:
    explicit DirectionProbe(IGlyphRasterizer& host) : m_host(host) {}
    bool SupportsTextRuns() const noexcept override { return m_host.SupportsTextRuns(); }
    GlyphRasterizerBackend BackendKind() const noexcept override { return m_host.BackendKind(); }
    FontFaceMetrics QueryFaceMetrics(StringView face, uint16_t size, uint16_t weight, float scale) const noexcept override {
        return m_host.QueryFaceMetrics(face, size, weight, scale);
    }
    bool RasterizeGlyph(const GlyphRasterizeRequest& req, Span<uint8_t> pixels, RasterizedGlyphInfo& info) noexcept override {
        const bool ok = m_host.RasterizeGlyph(req, pixels, info);
        if (ok && info.found && req.runUtf8 == wanted) observed |= req.runRtl ? 2u : 1u;
        return ok;
    }
    StringView wanted{};
    unsigned observed = 0;
private:
    IGlyphRasterizer& m_host;
};

bool Directions(HeapAllocator& heap, IGlyphRasterizer& host) {
    const auto alloc = heap.Context();
    rhi::DeviceDesc desc{};
    desc.backend = rhi::BackendType::Null;
    auto dev = rhi::NullDevice::Create(alloc, desc);
    CHECK(dev);
    render::Graphics2D graphics;
    CHECK(graphics.Initialize(alloc, 256u, 1024u, 2048u));
    DirectionProbe probe(host);
    UiSystem ui;
    UiSystemConfig cfg{};
    cfg.allocator = alloc;
    cfg.device = dev.Value().Get();
    cfg.graphics2D = &graphics;
    cfg.rasterizer = &probe;
    CHECK(ui.Initialize(cfg));
    CHECK(ui.SetMemoryFile("direction.rcss", "body { font-family: NovaCJK; font-size:32px; width:100%; height:100%; }"));
    struct Sample { const char* text; const char* dir; unsigned expected; };
    const Sample samples[]{
        {"é אבג 123", "auto", 1}, {"١٢ ABC אבג", "auto", 1}, {"سعر 123 A", "auto", 2},
        {"é אבג 123!", "rtl", 2}, {"سعر 123 A!", "ltr", 1}, {"😀 אבג", "auto", 2},
    };
    bool matched = true;
    for (const auto& sample : samples) {
        probe.wanted = sample.text;
        probe.observed = 0;
        ui.BeginFrame();
        graphics.BeginFrame();
        const auto context = ui.CreateContext("direction", 500, 180);
        CHECK(context);
        char source[512];
        snprintf(source, sizeof(source), "<rml><head><link type='text/rcss' href='direction.rcss'/></head>"
                 "<body dir='%s'>%s</body></rml>", sample.dir, sample.text);
        const auto doc = ui.LoadDocumentFromMemory(context.Value(), source, "direction.rml");
        CHECK(doc && ui.UpdateContext(context.Value()) && ui.RenderContext(context.Value()));
        CHECK(!graphics.Items().IsEmpty());
        ui.NotifyFrameSubmitted({});
        dev.Value()->CompleteAllSubmissions();
        CHECK(ui.DestroyContext(context.Value()));
        printf("direction %s %s observed=%u expected=%u\n", sample.dir, sample.text, probe.observed, sample.expected);
        matched = matched && probe.observed == sample.expected;
    }
    ui.Shutdown();
    return matched;
}
#endif


// Compare every source texel and both sides of each bilinear footprint to
// the host's original full-line raster. Exercise the real RmlUi mesh path.
class StripProbe final : public IGlyphRasterizer {
public:
    explicit StripProbe(IGlyphRasterizer& host) : m_host(host) {}
    bool SupportsTextRuns() const noexcept override { return true; }
    GlyphRasterizerBackend BackendKind() const noexcept override { return m_host.BackendKind(); }
    FontFaceMetrics QueryFaceMetrics(StringView family, uint16_t size, uint16_t weight, float scale) const noexcept override {
        return m_host.QueryFaceMetrics(family, size, weight, scale);
    }
    bool RasterizeGlyph(const GlyphRasterizeRequest& req, Span<uint8_t> pixels, RasterizedGlyphInfo& info) noexcept override {
        if (req.runUtf8 != text) return m_host.RasterizeGlyph(req, pixels, info);
        ++calls;
        if (reject) {
            info = {};
            info.found = true;
            info.hostFailed = true;
            info.bitmapWidth = 4096;
            info.bitmapHeight = 512;
            return false;
        }
        if (!m_host.RasterizeGlyph(req, pixels, info)) return false;
        const size_t n = static_cast<size_t>(info.bitmapWidth) * static_cast<size_t>(info.bitmapHeight);
        if (!n || n > sizeof(original) || n > pixels.Size()) return false;
        memcpy(original, pixels.Data(), n);
        captured = info;
        key.fontFamilyHash = req.fontFamilyHash;
        key.weight = req.weight;
        key.style = req.style;
        key.pixelSize = req.pixelSize;
        rtl = req.runRtl;
        return true;
    }
    static constexpr const char* text = "سعر123Aسعر123Aسعر123Aسعر123Aسعر123Aسعر123A";
    bool reject = false;
    bool rtl = false;
    unsigned calls = 0;
    GlyphKey key{};
    RasterizedGlyphInfo captured{};
    uint8_t original[128 * 1024]{};
private:
    IGlyphRasterizer& m_host;
};

bool StripRun(HeapAllocator& heap, IGlyphRasterizer& host, int spacing, bool transform, bool retry) {
    const auto alloc = heap.Context();
    rhi::DeviceDesc desc{};
    desc.backend = rhi::BackendType::Null;
    auto dev = rhi::NullDevice::Create(alloc, desc);
    CHECK(dev);
    render::Graphics2D graphics;
    CHECK(graphics.Initialize(alloc, 256u, 1024u, 2048u));
    StripProbe probe(host);
    UiSystem ui;
    UiSystemConfig cfg{};
    cfg.allocator = alloc;
    cfg.device = dev.Value().Get();
    cfg.graphics2D = &graphics;
    cfg.rasterizer = &probe;
    cfg.atlasConfig.pageWidth = 256;
    cfg.atlasConfig.pageHeight = 512;
    cfg.atlasConfig.maxPages = 1;
    cfg.meshSubmitMode = UiMeshSubmitMode::CpuTransformed;
    CHECK(ui.Initialize(cfg));
    const auto ctx = ui.CreateContext("fold", 1800, 680);
    CHECK(ctx);
    char source[1024];
    snprintf(source, sizeof(source),
        "<rml><head><style>body{font-family:NovaCJK;font-size:32px;width:100%%;height:100%%;}"
        "button{display:inline-block;white-space:nowrap;letter-spacing:%dpx;%s}</style></head>"
        "<body dir='rtl'><button id='line'>%s</button></body></rml>", spacing,
        transform ? "transform:rotate(7deg) scale(1.15);" : "", StripProbe::text);
    probe.reject = retry;
    const auto doc = ui.LoadDocumentFromMemory(ctx.Value(), source, "fold.rml");
    CHECK(doc);
    unsigned hot = 0;
    for (int step = retry ? -1 : 0; step < 2; ++step) {
        ui.BeginFrame();
        graphics.BeginFrame();
        CHECK(ui.UpdateContext(ctx.Value()));
        auto el=ui.FindElementById(ctx.Value(),doc.Value(),"line");
        CHECK(el);
        auto box=ui.GetElementRect(el.Value());
        CHECK(box);
        auto ok = ui.RenderContext(ctx.Value());
        printf("box=%d advance=%d\n", box.Value().width,probe.captured.advancePx);
        ui.NotifyFrameSubmitted({});
        dev.Value()->CompleteAllSubmissions();
        const auto v = graphics.MeshVertices();
        printf("fold step=%d spacing=%d transform=%d calls=%u width=%d height=%d vertices=%u ok=%u\n",
               step, spacing, int(transform), probe.calls, probe.captured.bitmapWidth,
               probe.captured.bitmapHeight, unsigned(v.Size()), unsigned(ok.IsOk()));
        if (step < 0) {
            CHECK(!ok && v.IsEmpty() && graphics.Items().IsEmpty());
            probe.reject = false;
            continue;
        }
        CHECK(box.Value().width==probe.captured.advancePx);
        CHECK(ok && probe.rtl && probe.captured.appliedLetterSpacingPx == spacing && v.Size() >= 8 && !(v.Size() % 4));
        if (!step) hot = probe.calls;
        CHECK(hot == probe.calls);
        const auto pixels = ui.GetAtlas()->PagePixelsR8(0);
        CHECK(pixels.Size() == 256 * 512);
        const int w = probe.captured.bitmapWidth;
        const int h = probe.captured.bitmapHeight;
        int x = 0;
        for (size_t i = 0; i < v.Size(); i += 4) {
            const auto* quad = v.Data() + i;
            const int u = int(quad[0].u * 256);
            const int y = int(quad[0].v * 512);
            const int n = int(quad[1].u * 256) - u;
            CHECK(n > 0 && x + n <= w && y > 0 && y + h < 512 && u > 0 && u + n < 256);
            CHECK(int(quad[2].v * 512) == y + h);
            if (i > 0) {
                CHECK(quad[-3].x == quad[0].x && quad[-3].y == quad[0].y);
                CHECK(quad[-2].x == quad[3].x && quad[-2].y == quad[3].y);
            }
            if (transform) CHECK(quad[1].y != quad[0].y);
            else CHECK(quad[1].x == quad[0].x + n);
            for (int dy = -1; dy <= h; ++dy) {
                for (int dx = -1; dx <= n; ++dx) {
                    const int sx = x + dx;
                    const uint8_t expected = sx < 0 || sx >= w || dy < 0 || dy >= h
                        ? 0 : probe.original[dy * w + sx];
                    CHECK(pixels.Data()[(y + dy) * 256 + u + dx] == expected);
                }
            }
            x += n;
        }
        CHECK(x == w);
    }
    // Public callers cannot assume a strip is one contiguous rectangle.
    auto raw = ui.GetAtlas()->ResolveRun(probe.key, "NovaCJK", probe, StripProbe::text, probe.rtl, nullptr, spacing);
    CHECK(raw.isPlaceholder && hot == probe.calls);
    ui.Shutdown();
    return true;
}

bool SpacedLabels(HeapAllocator& heap, IGlyphRasterizer& host) {
    const auto alloc = heap.Context();
    rhi::DeviceDesc desc{};
    desc.backend = rhi::BackendType::Null;
    auto dev = rhi::NullDevice::Create(alloc, desc);
    CHECK(dev);
    render::Graphics2D graphics;
    CHECK(graphics.Initialize(alloc, 256u, 1024u, 2048u));
    UiSystem ui;
    UiSystemConfig cfg{};
    cfg.allocator = alloc;
    cfg.device = dev.Value().Get();
    cfg.graphics2D = &graphics;
    cfg.rasterizer = &host;
    cfg.atlasConfig.pageWidth = 512;
    cfg.atlasConfig.pageHeight = 512;
    cfg.meshSubmitMode = UiMeshSubmitMode::CpuTransformed;
    CHECK(ui.Initialize(cfg));
    const int32_t spacings[] = {0, 5, -2, 0};
    const char* labels[] = {"e\u0301xy", "سعر", "👩‍🚀X"};
    for (auto* text : labels) {
        for (const int32_t px : spacings) {
            GlyphRasterizeRequest req{};
            req.family = "NovaCJK";
            req.runUtf8 = text;
            req.pixelSize = 32;
            req.runRtl = StringView(text) == StringView("سعر");
            req.letterSpacingPx = px;
            RasterizedGlyphInfo info{};
            static uint8_t bitmap[512 * 128];
            CHECK(host.RasterizeGlyph(req, {bitmap, sizeof(bitmap)}, info) && info.appliedLetterSpacingPx == px);
            ui.BeginFrame();
            graphics.BeginFrame();
            const auto context = ui.CreateContext("spacing", 500, 180);
            CHECK(context);
            char source[640];
            snprintf(source, sizeof(source), "<rml><head><style>body {font-family:NovaCJK; font-size:32px;} "
                     "button {display:inline-block; letter-spacing:%dpx;}</style></head>"
                     "<body><button id='label'>%s</button></body></rml>", px, text);
            const auto doc = ui.LoadDocumentFromMemory(context.Value(), source, "spacing.rml");
            CHECK(doc && ui.UpdateContext(context.Value()));
            const auto button = ui.FindElementById(context.Value(), doc.Value(), "label");
            CHECK(button);
            const auto box = ui.GetElementRect(button.Value());
            CHECK(box && ui.RenderContext(context.Value()));
            const auto vertices = graphics.MeshVertices();
            CHECK(vertices.Size() == 4);
            const float ink = vertices.Data()[1].x - vertices.Data()[0].x;
            printf("spacing=%d label=%s box=%d host=%d mesh=%.1f bitmap=%d\n",
                   px, text, box.Value().width, info.advancePx, ink, info.bitmapWidth);
            CHECK(box.Value().width == info.advancePx && ink == static_cast<float>(info.bitmapWidth));
            ui.NotifyFrameSubmitted({});
            dev.Value()->CompleteAllSubmissions();
            CHECK(ui.DestroyContext(context.Value()));
        }
    }
    CHECK(!ui.GetAtlas()->Stats().placeholderFallbackCount);
    ui.Shutdown();
    return true;
}

bool Run(HeapAllocator& heap, IGlyphRasterizer& raster) {
    const auto alloc = heap.Context();
    rhi::DeviceDesc desc{};
    desc.backend = rhi::BackendType::Null;
    auto dev = rhi::NullDevice::Create(alloc, desc);
    CHECK(dev);
    render::Graphics2D graphics;
    CHECK(graphics.Initialize(alloc, 256u, 1024u, 2048u));
    UiSystem ui;
    UiSystemConfig cfg{};
    cfg.allocator = alloc;
    cfg.device = dev.Value().Get();
    cfg.graphics2D = &graphics;
    cfg.rasterizer = &raster;
    CHECK(ui.Initialize(cfg));
    CHECK(ui.SetMemoryFile("ui.rcss", "body { font-family: NovaCJK; font-size:32px; width:100%; height:100%; }"
                            "button { display:block; width:500px; height:90px; }"));
    auto* atlas = ui.GetAtlas();
    CHECK(atlas);
    {
        Hud hud(ui);
        i18n::LocaleSnapshot first(alloc), second(alloc);
        first.generation = 1;
        second.generation = 2;
        ui.BeginFrame();
        graphics.BeginFrame();
        CHECK(hud.PrepareLocale(first, first) && hud.ValidateBeforeCommit(first));
        hud.CommitLocale(first);
        const auto old = hud.AcquireView();
        CHECK(ui.IsHitTarget(old.anchor) && ui.RenderContext(old.context));
        CHECK(ui.GetContextStats(old.context).generateStringCalls && !graphics.Items().IsEmpty());
        CHECK(atlas->Stats().placeholderFallbackCount == 0);
        const auto before = ui.MeasureText(hud.text, 32);
        CHECK(before && !before.Value().missingCount && before.Value().widthPx > 0);
        const auto generation = atlas->PageGeneration(0);
        CHECK(atlas->GetPageInfo(0).pendingReaders);
        ui.NotifyFrameSubmitted({});
        dev.Value()->CompleteAllSubmissions();
        const char* broken[] = {"ع\xFF", "ع\u0379", "ع\U0010ffff"};
        for (const char* fragment : broken) {
            ui.BeginFrame();
            graphics.BeginFrame();
            hud.text = fragment;
            CHECK(!hud.PrepareLocale(second, first));
            hud.RollbackLocale(first);
            CHECK(hud.AppliedGeneration() == 1 && ui.IsHitTarget(old.anchor));
            CHECK(atlas->PageGeneration(0) == generation && atlas->GetPageInfo(0).pendingReaders);
            const auto cached = atlas->Stats().glyphsRasterized;
            const auto retry = ui.MeasureText("سعر 123 A", 32);
            CHECK(retry && !retry.Value().missingCount && retry.Value().widthPx == before.Value().widthPx);
            CHECK(atlas->Stats().glyphsRasterized == cached);
            CHECK(ui.RenderContext(old.context) && !graphics.Items().IsEmpty());
            ui.NotifyFrameSubmitted({});
            dev.Value()->CompleteAllSubmissions();
        }
        CHECK(atlas->Stats().missingCodepointCount >= 2 && atlas->Stats().hostRasterizeFailureCount >= 1);
        hud.text = "שָׁלוֹם";
        CHECK(hud.PrepareLocale(second, first) && hud.ValidateBeforeCommit(second));
        hud.CommitLocale(second);
        const auto current = hud.AcquireView();
        CHECK(hud.AppliedGeneration() == 2 && ui.IsHitTarget(current.anchor));
        CHECK(!hud.CollectRetired(*dev.Value()) && hud.ReleaseView(old.document));
        CHECK(hud.CollectRetired(*dev.Value()) && !ui.IsContextAlive(old.context));
        graphics.BeginFrame();
        CHECK(ui.RenderContext(current.context) && !graphics.Items().IsEmpty());
        ui.NotifyFrameSubmitted({});
        CHECK(hud.ReleaseView(current.document));
        dev.Value()->CompleteAllSubmissions();
        printf("First draw and rollback x3, retry OK, width=%d\n", before.Value().widthPx);
    }

    struct Sample { const char* name; const char* text; bool rtl; bool required; };
    const Sample samples[] = {
        {"Arabic", "سعر 123 A", true, true}, {"Hebrew", "שָׁלוֹם", true, true},
        {"Latin-combining", "a\u0302\u0323", false, true}, {"Devanagari", "हिन्दी", false, false},
        {"Thai", "น้ำ", false, false}, {"Emoji-ZWJ", "👨‍💻", false, true}, {"VS16", "✈️", false, false},
        {"Tibetan", "བོད", false, false}, {"Khmer", "ខ្មែរ", false, false},
        {"Glagolitic", "Ⰰ\u0483", false, false}, {"Cyrillic-mark", "а\u0483", false, false},
        {"CJK-tone", "字\u302a", false, false}, {"RTL-isolate", "سعر \u2066A42\u2069", true, true}
    };
    static uint8_t pixels[1024*128];
    for (const auto& sample : samples) {
        GlyphRasterizeRequest req{};
        req.family = "NovaCJK";
        req.pixelSize = 32;
        req.runUtf8 = sample.text;
        req.runRtl = sample.rtl;
        RasterizedGlyphInfo direct{};
        const bool found = raster.RasterizeGlyph(req, {pixels, sizeof(pixels)}, direct);
        const auto measured = ui.MeasureText(sample.text, 32);
        CHECK(measured && !measured.Value().utf8Errors && !direct.hostFailed);
        printf("%s found=%d direct=%d measured=%d missing=%u\n", sample.name, int(found),
               direct.advancePx, measured.Value().widthPx, measured.Value().missingCount);
        CHECK(found ? (direct.found && !measured.Value().missingCount && direct.advancePx == measured.Value().widthPx)
                    : (!sample.required && measured.Value().missingCount == 1));
    }
    const char* interfaceLabels[] = {"开始防卫", "Deploy", "Étoile", "Einsatz", "防衛を開始", "방어 시작", "開始防衛"};
    for (const char* label : interfaceLabels) {
        const auto measured = ui.MeasureText(label, 32);
        CHECK(measured && !measured.Value().utf8Errors && !measured.Value().missingCount && measured.Value().widthPx > 0);
    }
    printf("Seven locale interface labels OK\n");
    const auto lines = ui.MeasureText("سعر 123 A\r\nשָׁלוֹם", 32);
    const auto firstLine = ui.MeasureText("سعر 123 A", 32);
    const auto secondLine = ui.MeasureText("שָׁלוֹם", 32);
    CHECK(lines && firstLine && secondLine && !lines.Value().missingCount &&
          lines.Value().widthPx == firstLine.Value().widthPx + secondLine.Value().widthPx);
    GlyphRasterizeRequest blank{};
    blank.family = "NovaCJK";
    blank.pixelSize = 32;
    blank.runUtf8 = "   ";
    blank.runRtl = true;
    RasterizedGlyphInfo spaces{};
    CHECK(raster.RasterizeGlyph(blank, {}, spaces) && spaces.isWhitespace && spaces.advancePx > 0);
#if defined(__EMSCRIPTEN__)
    {
        // Model a completed web font load after a fallback run has been cached.
        // The browser calls below still use the real Canvas rasterizer.
        constexpr auto phrase = "WiWiWi\u0301";
        auto measure = [&]() {
            const auto measured = ui.MeasureText(phrase, 32);
            return measured && !measured.Value().missingCount ? measured.Value().widthPx : -1;
        };
        auto direct = [&]() {
            GlyphRasterizeRequest q{};
            q.family = "NovaCJK";
            q.pixelSize = 32;
            q.runUtf8 = phrase;
            RasterizedGlyphInfo out{};
            return raster.RasterizeGlyph(q, {pixels, sizeof(pixels)}, out) ? out.advancePx : -1;
        };
        const auto context = ui.CreateContext("font-refresh", 500, 180);
        CHECK(context);
        const char* rml = "<rml><head><style>body {font-family:NovaCJK; font-size:32px;} "
                          "button {display:inline-block;}</style></head>"
                          "<body><button id='label'>WiWiWi\u0301</button></body></rml>";
        const auto doc = ui.LoadDocumentFromMemory(context.Value(), rml, "font-refresh.rml");
        CHECK(doc && ui.UpdateContext(context.Value()));
        const auto button = ui.FindElementById(context.Value(), doc.Value(), "label");
        CHECK(button);
        auto box = [&]() {
            const auto rect = ui.GetElementRect(button.Value());
            return rect ? rect.Value().width : -1;
        };
        const int initialBox = box();
        const int oldPx = measure();
        const int oldDirect = direct();
        EM_ASM({
            const st = globalThis.__novaWebCanvasGlyphState;
            // RmlUi lowercases its CSS family, public MeasureText uses NovaCJK.
            st.familyCssCache.novacjk = st.familyCssCache.NovaCJK = "monospace";
            ++st.fontLoadGen;
        });
        const int current = direct();
        ui.BeginFrame();
        const int first = measure();
        const auto cached = atlas->Stats().glyphsRasterized;
        const int repeated = measure();
        const bool stable = atlas->Stats().glyphsRasterized == cached;
        graphics.BeginFrame();
        CHECK(ui.UpdateContext(context.Value()));
        const int updated = box();
        CHECK(ui.RenderContext(context.Value()));
        const int drawn = box();
        const int afterRender = measure();
        ui.NotifyFrameSubmitted({});
        dev.Value()->CompleteAllSubmissions();
        printf("Box initial=%d update=%d render=%d measuredAfterRender=%d\n", initialBox, updated, drawn, afterRender);
        EM_ASM({
            const st = globalThis.__novaWebCanvasGlyphState;
            delete st.familyCssCache.novacjk;
            delete st.familyCssCache.NovaCJK;
            ++st.fontLoadGen;
        });
        const int restored = measure();
        printf("Web font generation initial=%d direct=%d changed=%d measured=%d repeated=%d stable=%d restored=%d\n",
               oldPx, oldDirect, current, first, repeated, int(stable), restored);
        CHECK(oldPx > 0 && oldPx == oldDirect && current > 0 && current != oldPx && afterRender == current);
        ui.BeginFrame();
        graphics.BeginFrame();
        CHECK(ui.RenderContext(context.Value()));
        const int restoredBox = box();
        printf("Restored box via redraw=%d\n", restoredBox);
        ui.NotifyFrameSubmitted({});
        dev.Value()->CompleteAllSubmissions();
        CHECK(ui.IsInputEnabled(context.Value()) && ui.DestroyContext(context.Value()));
        CHECK(initialBox == oldPx && updated == current && drawn == current && restoredBox == oldPx);
        CHECK(first == current && repeated == first && stable && restored == oldPx);
    }
#endif
#if defined(__EMSCRIPTEN__)
    {
        const auto stacked = ui.CreateContext("async-stack", 500, 180);
        const auto sibling = ui.CreateContext("async-sibling", 500, 180);
        const auto blocked = ui.CreateContext("async-retry", 500, 180);
        CHECK(stacked && sibling && blocked);
        UiWindowStack windows;
        UiWindowStackConfig conf{};
        conf.uiSystem = &ui;
        conf.context = stacked.Value();
        conf.allocator = alloc;
        conf.initialLocaleTag = "en-US";
        CHECK(windows.Initialize(conf));
        CHECK(windows.EnsureDataModel("fonts"));
        CHECK(windows.BindModelAction("fonts", "press", 41u));
        UiWindowDesc menu{};
        menu.windowId = "base";
        menu.isInlineRml = true;
        menu.rmlContent = "<rml><head><style>body {font-family:NovaCJK; font-size:32px;} "
                          "button {display:inline-block;}</style></head>"
                          "<body data-model='fonts'><button id='label' data-event-click='press(1)'>WiWiWi\u0301</button></body></rml>";
        menu.defaultFocusElementId = "label";
        CHECK(windows.PushWindow(menu));
        menu.windowId = "top";
        CHECK(windows.PushWindow(menu));
        CHECK(windows.Update());
        auto stackWidth = [&]() {
            const auto rect = windows.GetWindowElementRect("base", "label");
            return rect ? rect.Value().width : -1;
        };
        const auto doc = ui.LoadDocumentFromMemory(sibling.Value(),
            "<rml><head><style>body {font-family:Calibri; font-size:32px;} button {display:inline-block;}</style></head>"
            "<body><button id='sibling'>WiWiWi\u0301</button></body></rml>", "sibling.rml");
        CHECK(doc && ui.UpdateContext(sibling.Value()));
        const auto other = ui.FindElementById(sibling.Value(), doc.Value(), "sibling");
        CHECK(other);
        auto siblingWidth = [&]() {
            const auto rect = ui.GetElementRect(other.Value());
            return rect ? rect.Value().width : -1;
        };
        auto directWidth = [&]() {
            GlyphRasterizeRequest req{};
            req.family = "NovaCJK";
            req.pixelSize = 32;
            req.runUtf8 = "WiWiWi\u0301";
            RasterizedGlyphInfo result{};
            return raster.RasterizeGlyph(req, {pixels, sizeof(pixels)}, result) ? result.advancePx : -1;
        };
        const int old = stackWidth(), siblingBefore = siblingWidth();
        printf("stack before=%d sibling=%d initial=%d\n", old, siblingBefore, directWidth());
        CHECK(old == directWidth() && old > 0 && siblingBefore > 0);
        ui.BeginFrame();
        graphics.BeginFrame();
        EM_ASM({
            const cx = globalThis.__novaWebCanvasGlyphState.ctx;
            const measure = cx.measureText;
            cx.measureText = function(s) {
                if (s.includes("Blocked")) throw new Error("injected measurement failure");
                return measure.call(this, s);
            };
        });
        const auto failedDoc = ui.LoadDocumentFromMemory(blocked.Value(),
            "<rml><head><style>body {font-family:NovaCJK; font-size:32px;}</style></head>"
            "<body><button id='retry'>Blocked\u0301</button></body></rml>", "blocked.rml");
        CHECK(failedDoc && ui.UpdateContext(blocked.Value()));
        CHECK(!ui.RenderContext(blocked.Value()) && !ui.IsInputEnabled(blocked.Value()));
        CHECK(graphics.Items().IsEmpty());
        EM_ASM({
            const st = globalThis.__novaWebCanvasGlyphState;
            delete st.ctx.measureText;
            st.familyCssCache.novacjk = st.familyCssCache.NovaCJK = "monospace";
            ++st.fontLoadGen;
        });
        // PopWindow flushes the stack independently of UiSystem::UpdateContext.
        CHECK(windows.PopWindow());
        const int expected = directWidth();
        const int flushed = stackWidth();
        const bool live = ui.IsInputEnabled(stacked.Value());
        const auto rect = windows.GetWindowElementRect("base", "label");
        CHECK(rect);
        windows.SetDispatchContext(1u, 1u, 1u);
        windows.BeginStep(1u);
        const int testX = rect.Value().x + (expected + old) / 2;
        const auto click = windows.ProcessPointerClick(testX, rect.Value().CenterY(), 1u);
        CHECK(click);
        const auto actions = windows.PendingActionEvents().Size();
        printf("probe x=%d hitLabel=%d actions=%u\n", testX, int(click.Value().hitElementId.Equals("label")),
               static_cast<unsigned>(actions));
        CHECK(click.Value().hitElementId.Equals("label") == (testX < rect.Value().x + expected));
        CHECK(actions == (testX < rect.Value().x + expected ? 1u : 0u));
        windows.BeginStep(2u);
        const auto inside = windows.ProcessPointerClick(rect.Value().CenterX(), rect.Value().CenterY(), 2u);
        CHECK(inside && inside.Value().triggeredClick && inside.Value().hitElementId.Equals("label"));
        const int beforeRender = siblingWidth();
        const bool siblingEnabled = ui.IsInputEnabled(sibling.Value());
        const auto stale = ui.RenderContext(blocked.Value());
        printf("stack pop=%d expected=%d enabled=%d sibling=%d enabled=%d repeatedRetry=%d\n",
               flushed, expected, int(live), beforeRender, int(siblingEnabled), int(stale.IsOk()));
        CHECK(!stale && !ui.IsInputEnabled(blocked.Value()) && graphics.Items().IsEmpty());
        const auto oldUpdates = ui.GetContextStats(sibling.Value()).updatePassCount;
        CHECK(ui.RenderContext(sibling.Value()) && !graphics.Items().IsEmpty());
        CHECK(ui.GetContextStats(sibling.Value()).updatePassCount == oldUpdates);
        CHECK(siblingWidth() == siblingBefore && ui.IsInputEnabled(sibling.Value()));
        graphics.BeginFrame();
        CHECK(windows.Render() && !graphics.Items().IsEmpty());
        const int rendered = stackWidth();
        ui.NotifyFrameSubmitted({});
        dev.Value()->CompleteAllSubmissions();
        ui.BeginFrame();
        graphics.BeginFrame();
        CHECK(ui.RenderContext(blocked.Value()) && ui.IsInputEnabled(blocked.Value()));
        CHECK(!graphics.Items().IsEmpty() && ui.PendingActionEvents(blocked.Value()).IsEmpty());
        ui.NotifyFrameSubmitted({});
        dev.Value()->CompleteAllSubmissions();
        CHECK(windows.PushWindow(menu));
        EM_ASM({
            const st = globalThis.__novaWebCanvasGlyphState;
            delete st.familyCssCache.novacjk;
            delete st.familyCssCache.NovaCJK;
            ++st.fontLoadGen;
        });
        const auto measured = ui.MeasureText("WiWiWi\u0301", 32);
        CHECK(measured && measured.Value().widthPx == old);
        CHECK(windows.PopWindow());
        const int restored = stackWidth();
        printf("stack rendered=%d sibling=%d retryEnabled=%d restored=%d active=%d\n",
               rendered, siblingWidth(), int(ui.IsInputEnabled(blocked.Value())), restored, int(ui.IsInputEnabled(stacked.Value())));
        CHECK(ui.UpdateContext(sibling.Value()) && ui.IsInputEnabled(sibling.Value()) && siblingWidth() == siblingBefore);
        CHECK(ui.UpdateContext(blocked.Value()) && ui.IsInputEnabled(blocked.Value()));
        CHECK(ui.IsInputEnabled(stacked.Value()) && restored == old && rendered == expected);
        windows.Shutdown();
        CHECK(ui.DestroyContext(stacked.Value()) && ui.DestroyContext(sibling.Value()) && ui.DestroyContext(blocked.Value()));
        CHECK(expected > 0 && expected != old && flushed == expected && live && !siblingEnabled);
    }
#endif
    ui.Shutdown();
    return true;
}
}

#if defined(_WIN32)
bool DirectWriteLayoutAndColorEmoji(HeapAllocator& heap, Win32GlyphRasterizer& host) {
    const auto alloc = heap.Context();
    rhi::DeviceDesc desc{};
    desc.backend = rhi::BackendType::Null;
    auto dev = rhi::NullDevice::Create(alloc, desc);
    CHECK(dev);
    render::Graphics2D graphics;
    CHECK(graphics.Initialize(alloc, 256u, 2048u, 4096u));

    UiSystem ui;
    UiSystemConfig cfg{};
    cfg.allocator = alloc;
    cfg.device = dev.Value().Get();
    cfg.graphics2D = &graphics;
    cfg.rasterizer = &host;
    cfg.meshSubmitMode = UiMeshSubmitMode::CpuTransformed;
    CHECK(ui.Initialize(cfg));

    // 1. Mixed LTR/RTL BiDi layout queries via UiSystem + DirectWrite.
    struct BidiCase {
        const char* name;
        const char* text;
        UiTextDirection dir;
    };
    const BidiCase bidiCases[] = {
        {"he-LTR", "ABC \xD7\x90\xD7\x91\xD7\x92 123", UiTextDirection::Ltr},
        {"he-RTL", "ABC \xD7\x90\xD7\x91\xD7\x92 123", UiTextDirection::Rtl},
        {"ar-LTR", "ABC \xD8\xB3\xD8\xB9\xD8\xB1 123", UiTextDirection::Ltr},
        {"ar-RTL", "ABC \xD8\xB3\xD8\xB9\xD8\xB1 123", UiTextDirection::Rtl},
    };
    for (const BidiCase& bc : bidiCases) {
        UiTextLayoutRequest req{};
        req.family = "Segoe UI";
        req.pixelSize = 32;
        req.scale = 1.0f;
        req.direction = bc.dir;

        UiTextParagraphLayout layout{};
        CHECK(ui.QueryParagraphLayout(bc.text, req, alloc, layout).IsOk());
        CHECK(!layout.certifiedShaping);
        CHECK(layout.source == UiTextLayoutSource::AtlasClusterMetrics);
        CHECK(!layout.webCanvasClusterApiAvailable && !layout.usedWebCanvasFallback);
        CHECK(!layout.fromCache && !layout.hasMissingGlyphs && !layout.hasUtf8Errors);
        CHECK(layout.resolvedDirection == bc.dir);
        CHECK(layout.lineCount == 1u && layout.runs.Size() >= 3u && layout.clusters.Size() == 11u);
        CHECK(layout.totalWidthPx > 0.0f && layout.totalHeightPx > 0.0f);

        const bool isRtl = (bc.dir == UiTextDirection::Rtl);
        const auto& cA = layout.clusters.Data()[0];
        const auto& cC = layout.clusters.Data()[2];
        const auto& cRtlFirst = layout.clusters.Data()[4];
        const auto& cRtlLast = layout.clusters.Data()[6];
        const auto& cDig1 = layout.clusters.Data()[8];
        const auto& cDig3 = layout.clusters.Data()[10];

        CHECK(!cA.isRtl && (cA.bidiLevel & 1u) == 0u && cA.leadingX < cC.leadingX);
        CHECK(cRtlFirst.isRtl && (cRtlFirst.bidiLevel & 1u) == 1u && cRtlFirst.leadingX > cRtlLast.leadingX);
        CHECK(!cDig1.isRtl && (cDig1.bidiLevel & 1u) == 0u && cDig1.leadingX < cDig3.leadingX);
        CHECK((cA.leadingX > cRtlFirst.leadingX) == isRtl);
        CHECK((cA.visualOrder > cRtlFirst.visualOrder) == isRtl);
        CHECK((cDig1.visualOrder < cA.visualOrder) == isRtl);

        // Caret & HitTestPoint round-trip on every cluster.
        for (size_t i = 0u; i < layout.clusters.Size(); ++i) {
            const UiTextClusterInfo& c = layout.clusters.Data()[i];
            const auto caretRes = ui.QueryLayoutCaret(layout, c.logicalStartByte);
            CHECK(caretRes.IsOk());
            CHECK(caretRes.Value().byteOffset == c.logicalStartByte);
            CHECK(caretRes.Value().lineIndex == c.lineIndex);
            CHECK(fabsf(caretRes.Value().x - c.leadingX) < 0.1f);
            CHECK(caretRes.Value().isRtl == c.isRtl);

            if (!c.isLineBreak && (c.maxX - c.minX) > 0.1f) {
                const float midY = c.y + c.height * 0.5f;
                const float leadProbeX = c.leadingX + 0.25f * (c.trailingX - c.leadingX);
                const float trailProbeX = c.leadingX + 0.75f * (c.trailingX - c.leadingX);
                const auto hitLead = ui.HitTestLayoutPoint(layout, leadProbeX, midY);
                const auto hitTrail = ui.HitTestLayoutPoint(layout, trailProbeX, midY);
                CHECK(hitLead.IsOk() && hitLead.Value() == c.logicalStartByte);
                CHECK(hitTrail.IsOk() && hitTrail.Value() == c.logicalEndByte);
            }
        }

        // End-of-text caret.
        const auto endCaret = ui.QueryLayoutCaret(layout, layout.textLengthBytes);
        CHECK(endCaret.IsOk() && endCaret.Value().byteOffset == layout.textLengthBytes);
        CHECK(fabsf(endCaret.Value().x - cDig3.trailingX) < 0.1f);

        // Selection rects count query + filled query.
        const auto countOnly = ui.QueryLayoutSelectionRects(layout, 0u, layout.textLengthBytes, Span<UiRectF>{});
        CHECK(countOnly.IsOk() && countOnly.Value() >= 3u);
        UiRectF rects[32]{};
        const auto filled =
            ui.QueryLayoutSelectionRects(layout, 0u, layout.textLengthBytes, Span<UiRectF>(rects, 32u));
        CHECK(filled.IsOk() && filled.Value() == countOnly.Value());
        for (uint32_t r = 0u; r < filled.Value() && r < 32u; ++r) {
            CHECK(!rects[r].IsEmpty());
        }
    }

    // 2. Combining marks: "e\u0301X" -> 2 DirectWrite clusters, mid-cluster caret snap.
    {
        UiTextLayoutRequest req{};
        req.family = "Segoe UI";
        req.pixelSize = 32;
        UiTextParagraphLayout layout{};
        CHECK(ui.QueryParagraphLayout("e\xCC\x81X", req, alloc, layout).IsOk());
        CHECK(layout.clusters.Size() == 2u);
        CHECK(layout.clusters.Data()[0].logicalStartByte == 0u && layout.clusters.Data()[0].logicalEndByte == 3u);
        CHECK(layout.clusters.Data()[1].logicalStartByte == 3u && layout.clusters.Data()[1].logicalEndByte == 4u);
        const auto midCaret1 = ui.QueryLayoutCaret(layout, 1u);
        const auto midCaret2 = ui.QueryLayoutCaret(layout, 2u);
        CHECK(midCaret1.IsOk() && midCaret1.Value().byteOffset == 0u);
        CHECK(midCaret2.IsOk() && midCaret2.Value().byteOffset == 0u);
    }

    // 3. Multi-line + COLR emoji + soft word wrap + cache hit & cache invalidation.
    {
        const char* multiText =
            "Hello e\xCC\x81 123\nABC \xD7\x90\xD7\x91\xD7\x92 456\n\xF0\x9F\x98\x80 \xD8\xB3\xD8\xB9\xD8\xB1 789";
        UiTextLayoutRequest req{};
        req.family = "Segoe UI";
        req.pixelSize = 28;
        UiTextParagraphLayout first{};
        CHECK(ui.QueryParagraphLayout(multiText, req, alloc, first).IsOk());
        CHECK(!first.fromCache && first.lineCount == 3u && ui.IsParagraphLayoutCurrent(first));
        const uint64_t epoch1 = ui.GetTextLayoutEpoch();
        CHECK(first.layoutEpoch == epoch1);

        // Cache hit.
        UiTextParagraphLayout cached{};
        CHECK(ui.QueryParagraphLayout(multiText, req, alloc, cached).IsOk());
        CHECK(cached.fromCache && cached.layoutEpoch == epoch1 && cached.lineCount == 3u);

        // Multi-line selection rects span all 3 lines.
        UiRectF selRects[64]{};
        const auto selRes =
            ui.QueryLayoutSelectionRects(first, 0u, first.textLengthBytes, Span<UiRectF>(selRects, 64u));
        CHECK(selRes.IsOk() && selRes.Value() >= 5u);

        // Cache invalidation bumps epoch; old snapshot still supports fallback caret/hit-test/selection queries.
        ui.InvalidateTextLayoutCache();
        const uint64_t epoch2 = ui.GetTextLayoutEpoch();
        CHECK(epoch2 > epoch1 && !ui.IsParagraphLayoutCurrent(first));
        for (size_t i = 0u; i < first.clusters.Size(); ++i) {
            const UiTextClusterInfo& c = first.clusters.Data()[i];
            if (!c.isLineBreak && (c.maxX - c.minX) > 0.1f) {
                const float probeX = c.leadingX + 0.25f * (c.trailingX - c.leadingX);
                const float probeY = c.y + c.height * 0.5f;
                const auto hit = ui.HitTestLayoutPoint(first, probeX, probeY);
                CHECK(hit.IsOk() && hit.Value() == c.logicalStartByte);
            }
        }
        const auto fallbackSel =
            ui.QueryLayoutSelectionRects(first, 0u, first.textLengthBytes, Span<UiRectF>(selRects, 64u));
        CHECK(fallbackSel.IsOk() && fallbackSel.Value() >= 3u);

        // Re-query rebuilds cleanly with new epoch.
        UiTextParagraphLayout rebuilt{};
        CHECK(ui.QueryParagraphLayout(multiText, req, alloc, rebuilt).IsOk());
        CHECK(!rebuilt.fromCache && rebuilt.layoutEpoch == epoch2 && ui.IsParagraphLayoutCurrent(rebuilt));

        // Font invalidation also bumps layout epoch.
        ui.InvalidateCodepointAndBumpFonts('A');
        CHECK(ui.GetTextLayoutEpoch() > epoch2 && !ui.IsParagraphLayoutCurrent(rebuilt));

        // Soft word wrap with maxWidthPx > 0.
        UiTextLayoutRequest wrapReq{};
        wrapReq.family = "Segoe UI";
        wrapReq.pixelSize = 24;
        wrapReq.maxWidthPx = 180.0f;
        UiTextParagraphLayout wrapped{};
        CHECK(ui.QueryParagraphLayout(
                    "NovaEngine mixed \xD8\xB3\xD8\xB9\xD8\xB1 2026 \xF0\x9F\x98\x80 layout wrapping check", wrapReq,
                    alloc, wrapped)
                  .IsOk());
        CHECK(wrapped.lineCount >= 2u && !wrapped.certifiedShaping);
    }

    // 4. End-to-end COLR color emoji rendering through UiSystem + RmlUi into RGBA8 color atlas pages.
    {
        auto* atlas = ui.GetAtlas();
        CHECK(atlas != nullptr);
        CHECK(atlas->Stats().activeColorPageCount == 0u);

        const auto ctx = ui.CreateContext("color-emoji", 640, 240);
        CHECK(ctx);
        const char* rml =
            "<rml><head><style>"
            "body { font-family: Segoe UI; font-size: 36px; color: #102030; width: 100%; height: 100%; }"
            "div { display: block; }"
            "</style></head><body>"
            "<div id='single'>\xF0\x9F\x98\x80</div>"
            "<div id='zwj'>\xF0\x9F\x91\xA8\xE2\x80\x8D\xF0\x9F\x92\xBB</div>"
            "<div id='mono'>Hello ABC</div>"
            "</body></rml>";
        const auto doc = ui.LoadDocumentFromMemory(ctx.Value(), rml, "emoji.rml");
        CHECK(doc);

        ui.BeginFrame();
        graphics.BeginFrame();
        CHECK(ui.UpdateContext(ctx.Value()));
        CHECK(ui.RenderContext(ctx.Value()));

        // Verify RGBA8 color atlas page was populated by both ResolveColorGlyph ("😀") and ResolveColorRun ("👨‍💻").
        CHECK(atlas->Stats().activeColorPageCount >= 1u);
        CHECK(atlas->Stats().colorGlyphsRasterized >= 2u);
        CHECK(atlas->Stats().placeholderFallbackCount == 0u);

        const Span<const uint8_t> colorPixels = atlas->PagePixelsRgba8(0u);
        CHECK(!colorPixels.IsEmpty());
        uint32_t chromaticPx = 0u;
        for (size_t i = 0u; i + 3u < colorPixels.Size(); i += 4u) {
            if (colorPixels[i + 3u] > 0u &&
                (colorPixels[i + 0u] != colorPixels[i + 1u] || colorPixels[i + 1u] != colorPixels[i + 2u])) {
                ++chromaticPx;
            }
        }
        CHECK(chromaticPx > 0u);

        // Verify Graphics2D received both white-vertex color emoji quads (0xFFFFFFFF) and dark-tinted mono text quads.
        bool sawWhiteColorQuad = false;
        bool sawTintedMonoQuad = false;
        const auto verts = graphics.MeshVertices();
        CHECK(verts.Size() >= 12u);
        for (size_t i = 0u; i < verts.Size(); ++i) {
            if (verts.Data()[i].colorRGBA == 0xFFFFFFFFu) {
                sawWhiteColorQuad = true;
            } else if (verts.Data()[i].colorRGBA == render::PackRGBA8(0x10u, 0x20u, 0x30u, 0xFFu)) {
                sawTintedMonoQuad = true;
            }
        }
        CHECK(sawWhiteColorQuad && sawTintedMonoQuad);

        // Submit frame & complete GPU work -> color page reader pins must cleanly release.
        rhi::SubmissionToken dummyToken{};
        CHECK(atlas->FlushDirtyUploads(&dummyToken).IsOk());
        ui.NotifyFrameSubmitted(dummyToken);
        dev.Value()->CompleteAllSubmissions();
        CHECK(atlas->GetColorPageInfo(0u).pendingReaders == 0u);
        CHECK(ui.DestroyContext(ctx.Value()));
        printf("DirectWrite layout + COLR RGBA8 emoji OK (colorGlyphs=%llu chromaticPx=%u)\n",
               static_cast<unsigned long long>(atlas->Stats().colorGlyphsRasterized), chromaticPx);
    }

    ui.Shutdown();

    // 5. Graceful R8 fallback when color atlas pool is disabled (colorMaxPages == 0).
    {
        UiSystem fallbackUi;
        UiSystemConfig fbCfg{};
        fbCfg.allocator = alloc;
        fbCfg.device = dev.Value().Get();
        fbCfg.graphics2D = &graphics;
        fbCfg.rasterizer = &host;
        fbCfg.atlasConfig.colorMaxPages = 0u;
        fbCfg.meshSubmitMode = UiMeshSubmitMode::CpuTransformed;
        CHECK(fallbackUi.Initialize(fbCfg));
        const auto ctx = fallbackUi.CreateContext("emoji-r8-fallback", 400, 120);
        CHECK(ctx);
        const auto doc = fallbackUi.LoadDocumentFromMemory(
            ctx.Value(),
            "<rml><head><style>body { font-family: Segoe UI; font-size: 32px; }</style></head>"
            "<body>\xF0\x9F\x98\x80 \xF0\x9F\x91\xA8\xE2\x80\x8D\xF0\x9F\x92\xBB</body></rml>",
            "fallback.rml");
        CHECK(doc);
        fallbackUi.BeginFrame();
        graphics.BeginFrame();
        CHECK(fallbackUi.UpdateContext(ctx.Value()));
        CHECK(fallbackUi.RenderContext(ctx.Value()));
        CHECK(!graphics.Items().IsEmpty());
        CHECK(fallbackUi.GetAtlas()->Stats().activeColorPageCount == 0u);
        CHECK(fallbackUi.GetAtlas()->Stats().colorGlyphsRasterized == 0u);
        CHECK(fallbackUi.GetAtlas()->Stats().glyphsRasterized >= 1u);
        CHECK(fallbackUi.GetAtlas()->Stats().placeholderFallbackCount == 0u);
        fallbackUi.NotifyFrameSubmitted({});
        dev.Value()->CompleteAllSubmissions();
        CHECK(fallbackUi.DestroyContext(ctx.Value()));
        fallbackUi.Shutdown();
        printf("Color emoji graceful R8 fallback OK\n");
    }

    return true;
}
#endif

int main() {
    HeapAllocator heap;
#if defined(__EMSCRIPTEN__)
    WebCanvasGlyphRasterizer host;
#else
    Win32GlyphRasterizer host;
    if (!host.Open() || !Directions(heap, host) || heap.ActiveCount()) return 1;
    if (!DirectWriteLayoutAndColorEmoji(heap, host) || heap.ActiveCount()) return 1;
#endif
    if (!StripRun(heap, host, -2, true, false) || !StripRun(heap, host, 0, false, false) ||
        !StripRun(heap, host, 4, false, true) || heap.ActiveCount()) return 1;
    if (!SpacedLabels(heap, host) || heap.ActiveCount()) return 1;
    if (!WrappedLines(heap) || heap.ActiveCount()) return 1;
    if (!Dictionary(heap) || heap.ActiveCount() || !Run(heap, host) || heap.ActiveCount() || heap.InvalidDeallocationCount()) return 1;
    printf("NOVA_FONT_UI_PASS live=0\n");
    return 0;
}
