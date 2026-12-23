#include "internal/win32_glyph.hpp"
#include "foundation.hpp"
#include "spacing.hpp"
#include <stdio.h>

using namespace nova;
using namespace nova::ui;
#define CHECK(expr) do { if (!(expr)) { fprintf(stderr, "line %d: %s\n", __LINE__, #expr); return 1; } } while (false)

bool ProbeDirectWriteLayout(Win32GlyphRasterizer& host) noexcept;

class UnawareHost final : public IGlyphRasterizer {
public:
    unsigned calls = 0;
    bool acknowledge = false;
    bool SupportsTextRuns() const noexcept override { return true; }
    GlyphRasterizerBackend BackendKind() const noexcept override { return GlyphRasterizerBackend::DesktopDeterministic; }
    FontFaceMetrics QueryFaceMetrics(StringView, uint16_t, uint16_t, float) const noexcept override { return {}; }
    bool RasterizeGlyph(const GlyphRasterizeRequest& req, Span<uint8_t>, RasterizedGlyphInfo& result) noexcept override {
        ++calls;
        result = {};
        result.advancePx = 20 + req.letterSpacingPx;
        result.isWhitespace = true;
        result.found = true;
        if (acknowledge) result.appliedLetterSpacingPx = req.letterSpacingPx;
        return true;
    }
};

bool CheckIdentity(HeapAllocator& heap) {
    DynamicGlyphAtlas atlas;
    if (!atlas.Initialize(heap.Context(), {})) return false;
    const GlyphKey key{};
    UnawareHost host;
    auto load = [&](int32_t spacing) {
        return atlas.ResolveRun(key, "NovaCJK", host, "e\u0301", false, nullptr, spacing);
    };
    const auto initial = load(0);
    if (initial.isPlaceholder || !load(5).isPlaceholder || load(0).key != initial.key || host.calls != 2) return false;
    host.acknowledge = true;
    const auto plus = load(5);
    const auto minus = load(-2);
    if (plus.isPlaceholder || minus.isPlaceholder || initial.key == plus.key || minus.key == plus.key ||
        minus.key == initial.key || plus.advancePx != 25 || minus.advancePx != 18) return false;
    if (!load(INT32_MIN).isPlaceholder || !load(INT32_MAX).isPlaceholder || !load(4097).isPlaceholder) return false;
    if (load(0).key != initial.key || load(5).key != plus.key || load(-2).key != minus.key || host.calls != 4) return false;
    printf("spacing cache: 3 identities, ignored spacing rejected, recovery and reuse passed\n");
    return true;
}

// Exercise growth failures and equal-capacity reuse in a saturated dictionary.
struct FaultAllocator final : IAllocator {
    HeapAllocator heap;
    unsigned calls = 0;
    unsigned failAt = 0;
    size_t bytes = 0;
    void* Allocate(size_t size, size_t align) noexcept override {
        if (++calls == failAt) return nullptr;
        bytes = size;
        return heap.Allocate(size, align);
    }
    bool Deallocate(void* data, size_t size, size_t align) noexcept override {
        return heap.Deallocate(data, size, align);
    }
    uint64_t InstanceId() const noexcept override { return heap.InstanceId(); }
};

int CheckReplacement() {
    FaultAllocator meter;
    {
        UnawareHost host;
        host.acknowledge = true;
        DynamicGlyphAtlas atlas;
        CHECK(atlas.Initialize(MakeAllocatorContext(meter), {}));
        auto fetch = [&](StringView text, int32_t px) {
            return atlas.ResolveRun({}, "NovaCJK", host, text, false, nullptr, px);
        };
        for (int px = -1; px <= 1; ++px) CHECK(!fetch("k000", px).isPlaceholder);
        for (unsigned i = 3; i < 128; ++i) {
            char label[16];
            snprintf(label, sizeof(label), "k%03u", i);
            CHECK(!fetch(label, 0).isPlaceholder);
        }
        CHECK(host.calls == 128);
        char large[4097];
        memset(large, 'a', sizeof(large));
        CHECK(fetch({large, sizeof(large)}, 1).isPlaceholder);
        meter.failAt = meter.calls + 1;
        CHECK(fetch({large, 4096}, 1).isPlaceholder && host.calls == 128);
        host.acknowledge = false;
        CHECK(fetch("k128", 2).isPlaceholder && host.calls == 129);
        for (int px = -1; px <= 1; ++px) CHECK(!fetch("k000", px).isPlaceholder && host.calls == 129);
        host.acknowledge = true;
        const unsigned before = meter.calls;
        meter.failAt = before + 1;
        for (unsigned i = 128; i < 385; ++i) {
            char label[16];
            snprintf(label, sizeof(label), "k%03u", i);
            CHECK(!fetch(label, 2).isPlaceholder);
        }
        CHECK(host.calls == 386 && meter.calls == before);
        // No equal-length replacement touched the pending allocation fault.
        CHECK(fetch({large, 4096}, 2).isPlaceholder && host.calls == 386);
        CHECK(!fetch("k257", 2).isPlaceholder && host.calls == 386);
        CHECK(!fetch({large, 4096}, 2).isPlaceholder && meter.bytes == 4097);
        printf("spacing: 257 equal-length replacements, allocations=0, growth retry=%zu bytes\n", meter.bytes);
    }
    CHECK(!meter.heap.ActiveCount() && !meter.heap.InvalidDeallocationCount());
    return 0;
}

int main() {
    CHECK(CheckReplacement() == 0);
    HeapAllocator heap;
    CHECK(CheckIdentity(heap));
    {
        Win32GlyphRasterizer host;
        CHECK(host.Open() && host.SupportsTextRuns());
        CHECK(ProbeDirectWriteLayout(host));
        CHECK(spacing_tests::CheckRendering(host));
        DynamicGlyphAtlas atlas;
        CHECK(atlas.Initialize(heap.Context(), {}).IsOk());
        const StringView mixed("سعر 123 A");
        const StringView family("Segoe UI");
        GlyphKey key{};
        key.fontFamilyHash = 1;
        key.pixelSize = 36;
        const auto rtl = atlas.ResolveRun(key, family, host, mixed, true);
        CHECK(!rtl.isPlaceholder && rtl.bitmapWidth > 0 && rtl.bitmapHeight > 0 && rtl.advancePx > 0);
        const auto again = atlas.ResolveRun(key, family, host, mixed, true);
        CHECK(again.key == rtl.key && again.atlasX == rtl.atlasX && again.atlasY == rtl.atlasY);
        const auto ltr = atlas.ResolveRun(key, family, host, mixed, false);
        CHECK(!ltr.isPlaceholder && ltr.key != rtl.key);
        CHECK(atlas.ResolveRun(key, family, host, StringView("\xff"), false).isPlaceholder);
        CHECK(atlas.ResolveRun(key, family, host, {}, false).isPlaceholder);
        const auto combining = atlas.ResolveRun(key, family, host, "a\u0302\u0323", false);
        const auto precomposed = atlas.ResolveRun(key, family, host, "ậ", false);
        CHECK(!combining.isPlaceholder && !precomposed.isPlaceholder && combining.advancePx == precomposed.advancePx);
        CHECK(!atlas.ResolveRun(key, family, host, "👨‍💻", false).isPlaceholder);
        static uint8_t pixels[1024 * 256];
        GlyphRasterizeRequest req{};
        req.family = family;
        req.pixelSize = 36;
        req.runUtf8 = mixed;
        req.runRtl = true;
        RasterizedGlyphInfo info{};
        CHECK(!host.RasterizeGlyph(req, {}, info) && info.hostFailed && info.bitmapWidth == rtl.bitmapWidth);
        CHECK(host.RasterizeGlyph(req, {pixels, sizeof(pixels)}, info));
        const auto ink = Hash64(pixels, static_cast<size_t>(info.bitmapWidth * info.bitmapHeight), 42);
        req.runRtl = false;
        CHECK(host.RasterizeGlyph(req, {pixels, sizeof(pixels)}, info));
        CHECK(ink != Hash64(pixels, static_cast<size_t>(info.bitmapWidth * info.bitmapHeight), 42));
        for (int i = 0; i < 135; ++i) {
            char text[48]{};
            snprintf(text, sizeof(text), "س%d", i);
            CHECK(!atlas.ResolveRun(key, family, host, text, true).isPlaceholder);
        }
        CHECK(atlas.ResolveRun(key, family, host, mixed, true).advancePx == rtl.advancePx);
        printf("DirectWrite mixed RTL width=%d, ink=%dx%d, cluster=%d\n", rtl.advancePx, rtl.bitmapWidth,
               rtl.bitmapHeight, combining.advancePx);
    }
    CHECK(heap.ActiveCount() == 0 && heap.InvalidDeallocationCount() == 0);
    return 0;
}
