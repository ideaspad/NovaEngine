// Standalone Android probe. The window is real, but all rendering targets are
// offscreen, so no Activity, input, swapchain presentation or storage access.
#include "vulkan_device.hpp"
#include "vfx_cpu_runtime.hpp"
#include "data/nef1_compiler.hpp"
#include <media/NdkImageReader.h>
#include <math.h>
#include <stdio.h>

namespace {
using namespace nova;
using namespace nova::rhi;
FILE* capture = nullptr;

struct Surface final : ISurface {
    Extent2D Extent() const noexcept override { return {64, 64}; }
    SurfaceState State() const noexcept override { return SurfaceState::Active; }
    Format PreferredFormat() const noexcept override { return Format::RGBA8Unorm; }
    void Recover() noexcept override {}
};

#define CHECK(expression) do { if (!(expression)) { \
    fprintf(stderr, "FAIL line=%d %s\n", __LINE__, #expression); return false; } } while (false)

bool Pixels(VulkanDevice& device, TextureHandle image, u32 left, u32 top, u32 width, u32 height) {
    static u8 rgba[64 * 64 * 4];
    CHECK(device.IsTextureSubresourceWritten(image, 0, 0));
    CHECK(device.Readback(image, Span<u8>(rgba, sizeof(rgba))));
    if (capture) CHECK(fwrite(rgba, 1, sizeof(rgba), capture) == sizeof(rgba));
    for (u32 y = 0; y < 64; ++y) {
        for (u32 x = 0; x < 64; ++x) {
            const u8 expected = x >= left && x < left + width && y >= top && y < top + height ? 255 : 0;
            for (u32 i = 0; i < 4; ++i) {
                const u8 actual = rgba[(y * 64 + x) * 4 + i];
                if (actual != expected) {
                    fprintf(stderr, "pixel=%u,%u channel=%u expected=%u actual=%u\n", x, y, i, expected, actual);
                    return false;
                }
            }
        }
    }
    return true;
}

bool VerifyTrail(VulkanDevice& device, const VulkanVfxDesc& d, const vfx::VfxCpuEffectInstance& cpu) {
    VulkanTrailPage page{};
    CHECK(device.ReadLiveVfxHistory(d, page));
    const auto points = cpu.NodeTrailPoints(0);
    printf("TRAIL page step=%u head=%u count=%u cpu=%zu\n", page.step, page.head, page.count, points.Size());
    CHECK(page.step == cpu.CurrentStep() && page.count == points.Size() && page.head < d.historyCapacity);
    for (u32 i = 0; i < page.count; ++i) {
        const auto& p = page.points[(page.head + i) % d.historyCapacity];
        const auto& ref = points[i];
        printf("TRAIL point %u birth=%u xy=(%.8f,%.8f) width=%.8f\n", i, p.birth, p.x, p.y, p.width);
        CHECK(p.birth == ref.birthStep && p.width == ref.width);
        CHECK(fabsf(p.x - ref.worldPos.x) < 1e-5f && fabsf(p.y - ref.worldPos.y) < 1e-5f);
    }
    return true;
}

bool Timed(VulkanDevice& device, HeapAllocator& heap) {
    using namespace nova::vfx;
    // Probe only. The game links the NEF1 runtime, never this source compiler.
    constexpr char source[] = R"JSON({
      "schema":2,"assetGuid":"ab00000000000001","clock":"visual","stepHz":120,
      "seed":424242,"mode":"auto","recovery":"continuous","emitters":[{
        "emitterId":10,"space":"world","maxParticles":1,"bursts":[{"time":0.025,"count":1}],
        "lifetime":0.1,"velocity":[240,0],"speedLimit":120,"size":[8,4],
        "outputs":[{"kind":"trail","order":1,"material":"ab00000000000102","texture":"ab00000000000204",
          "history":{"capacity":4,"spacing":2,"lifetime":0.075,"width":2,"keepTail":true}}]
      }]
    })JSON";
    Nef1CompileRequest req{};
    req.useDefaultTestReflection = true;
    req.verifyRoundTrip = true;
    auto compiled = CompileEffectSourceToNef1(StringView(source, sizeof(source) - 1), req, heap.Context());
    if (!compiled) fprintf(stderr, "fixture error %s\n", compiled.GetError().message.Data());
    CHECK(compiled);
    VfxCpuEffectInstance cpu;
    CHECK(cpu.Initialize(heap.Context(), compiled.Value().VerifiedPlan(), 1, 1001, 1, Nef1SimMode::Auto, {}));
    VulkanVfxDesc d{3, 2, 3, 0, 1, 4, 1, 12, 120, 64, 240, 0, 8, 4, 0, 120, 3};
    auto bad = d;
    bad.particleCount = 2;
    CHECK(!device.PrepareLiveVfx(bad));
    bad = d;
    bad.firstStep = 4085;
    CHECK(!device.PrepareLiveVfx(bad));
    CHECK(device.PrepareLiveVfx(d));
    const u32 delayed[] = {2, 3, 9};
    for (u32 step : delayed) {
        d.step = step;
        const auto quad = device.DispatchLiveVfx(d);
        CHECK(quad && Pixels(device, quad.Value(), step < 3 ? 0 : 28 + step - 3, 30, step < 3 ? 0 : 8, 4));
    }
    d.step = 15;
    CHECK(!device.DispatchLiveVfx(d));
    device.RetireLiveVfx(d.instanceId, d.playGeneration);
    d.step = 0;
    d.historyCapacity = 4;
    d.historySpacing = 2;
    d.historyWidth = 2;
    d.historyLifetimeSteps = 9;
    d.keepTail = true;
    bad = d;
    bad.historyCapacity = 257;
    CHECK(!device.PrepareLiveVfx(bad));
    bad.historyCapacity = 1;
    CHECK(!device.PrepareLiveVfx(bad));
    bad = d;
    bad.historySpacing = 0;
    CHECK(!device.PrepareLiveVfx(bad));
    bad = d;
    bad.historyLifetimeSteps = 4096;
    CHECK(!device.PrepareLiveVfx(bad));
    CHECK(device.PrepareLiveVfx(d));
    VulkanTrailPage before{};
    CHECK(!device.ReadLiveVfxHistory(d, before));
    bad = d;
    bad.historyWidth = 3;
    CHECK(!device.DispatchLiveVfx(bad));
    TextureHandle last{};
    struct Frame { u32 step, left, width; };
    constexpr Frame frames[] = {{0, 0, 0}, {2, 0, 0}, {3, 0, 0}, {5, 32, 2}, {9, 32, 6},
                                {13, 36, 6}, {13, 36, 6}, {14, 36, 6}, {15, 36, 6}, {16, 38, 4},
                                {18, 40, 2}, {20, 0, 0}, {22, 0, 0}};
    for (const Frame& f : frames) {
        d.step = f.step;
        if (f.step == 13 && cpu.CurrentStep() == 9) {
            const auto token = device.LastSubmittedToken();
            device.RejectNextHistorySubmit();
            CHECK(!device.DispatchLiveVfx(d));
            CHECK(device.LastSubmittedToken().value == token.value);
            CHECK(VerifyTrail(device, d, cpu));
            CHECK(Pixels(device, last, 32, 31, 6, 2));
        }
        CHECK(cpu.AdvanceSteps(f.step - static_cast<u32>(cpu.CurrentStep()), {}));
        const auto texture = device.DispatchLiveVfx(d);
        CHECK(texture && VerifyTrail(device, d, cpu));
        CHECK(Pixels(device, texture.Value(), f.left, 31, f.width, 2));
        last = texture.Value();
        if (f.step == 14) {
            device.RetireLiveVfx(d.instanceId, d.playGeneration);
            ++d.deviceGeneration;
            CHECK(device.PrepareLiveVfx(d));
            const auto restored = device.DispatchLiveVfx(d);
            CHECK(restored && restored.Value() != last && VerifyTrail(device, d, cpu));
            CHECK(Pixels(device, restored.Value(), f.left, 31, f.width, 2));
            last = restored.Value();
        }
    }
    d.step = 23;
    CHECK(!device.DispatchLiveVfx(d));
    device.RetireLiveVfx(d.instanceId, d.playGeneration);
    printf("LIVE_TIMED_PASS delay=3 pages=15 ring=4 retry=ok replay=ok\n");
    return true;
}

bool Probe(ANativeWindow* window, HeapAllocator& heap) {
    Surface surface;
    VulkanDiagnostics diagnostics{};
    VulkanDevice device(heap.Context());
    auto opened = device.Open(window, surface, diagnostics, false);
    if (!opened) {
        fprintf(stderr, "open stage=%u %s\n", static_cast<unsigned>(diagnostics.startup.stage),
                opened.GetError().message.Data());
        return false;
    }
    printf("adapter=%s version=%x enhanced=%u\n", diagnostics.adapter, diagnostics.startup.enabledVersion,
           unsigned(diagnostics.startup.enhanced));
    const auto caps = device.GetCaps();
    CHECK(HasFeature(caps.features, Feature::Compute));
    CHECK(HasFeature(caps.features, Feature::StorageBuffer));
    CHECK(!HasFeature(caps.features, Feature::StorageTexture));
    printf("LIVE_BURST_CAPS compute=1 storageBuffer=1 storageTexture=0\n");
    const auto baseline = device.LiveTextureCount();
    VulkanVfxDesc a{1, 2, 3, 0, 1, 4, 65, 120, 60, 64, 0, 16, 8, 4, 1.570796327f, 8};
    auto b = a;
    b.instanceId = 2;
    b.velocityX = 12;
    b.velocityY = b.speedLimit = b.angularVelocity = 0;
    b.step = 60;
    CHECK(!device.DispatchLiveVfx(a));
    auto bad = a;
    bad.particleCount = 4097;
    CHECK(!device.PrepareLiveVfx(bad));
    CHECK(device.LiveTextureCount() == baseline);
    CHECK(device.PrepareLiveVfx(a));
    CHECK(!device.PrepareLiveVfx(a));
    CHECK(device.PrepareLiveVfx(b));
    CHECK(device.LiveTextureCount() == baseline + 2);
    const auto first = device.DispatchLiveVfx(a);
    const auto second = device.DispatchLiveVfx(b);
    CHECK(first && second && first.Value() != second.Value());
    CHECK(Pixels(device, first.Value(), 28, 30, 8, 4));
    CHECK(Pixels(device, second.Value(), 40, 30, 8, 4));

    // Invalid generation and expired age must leave the prior pixels untouched.
    bad = a;
    ++bad.deviceGeneration;
    const auto token = device.LastSubmittedToken();
    CHECK(!device.DispatchLiveVfx(bad));
    bad = a;
    bad.step = bad.lifetimeSteps;
    CHECK(!device.DispatchLiveVfx(bad));
    CHECK(device.LastSubmittedToken().value == token.value);
    CHECK(Pixels(device, first.Value(), 28, 30, 8, 4));
    a.step = 60;
    auto moved = device.DispatchLiveVfx(a);
    CHECK(moved && moved.Value() == first.Value());
    CHECK(Pixels(device, moved.Value(), 30, 36, 4, 8));
    CHECK(device.DispatchLiveVfx(a));
    CHECK(Pixels(device, first.Value(), 30, 36, 4, 8));
    CHECK(device.DispatchLiveVfx(b));
    device.RetireLiveVfx(b.instanceId, b.playGeneration);
    CHECK(!device.DispatchLiveVfx(b));
    CHECK(device.PrepareLiveVfx(b));
    auto again = device.DispatchLiveVfx(b);
    CHECK(again && again.Value() != second.Value());
    CHECK(Pixels(device, again.Value(), 40, 30, 8, 4));
    device.RetireLiveVfx(a.instanceId, a.playGeneration);
    device.RetireLiveVfx(b.instanceId, b.playGeneration);
    CHECK(Timed(device, heap));
    CHECK(device.WaitIdle());
    device.Poll();
    CHECK(device.LiveTextureCount() == baseline);
    CHECK(!diagnostics.errors && !diagnostics.hazards);
    return true;
}
} // namespace

int main(int argc, char** argv) {
    AImageReader* reader = nullptr;
    if (AImageReader_new(64, 64, AIMAGE_FORMAT_RGBA_8888, 3, &reader) != AMEDIA_OK) return 2;
    if (argc == 2) {
        capture = fopen(argv[1], "wbx");
        if (!capture) {
            AImageReader_delete(reader);
            return 3;
        }
    }
    ANativeWindow* window = nullptr;
    nova::HeapAllocator heap;
    const bool pass = AImageReader_getWindow(reader, &window) == AMEDIA_OK && Probe(window, heap);
    AImageReader_delete(reader);
    if (capture && fclose(capture) != 0) return 4;
    if (!pass) return 1;
    printf("LIVE_BURST_PASS pixel_frames=6 pixels=24576 count=65 stale=reject retry=ok\n");
    return 0;
}
