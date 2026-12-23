// Exercise real ProjectBuilder output. Only the standalone probe target adds the cache observer.
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>

#include "core/pipeline_cache.hpp"
#include "d3d12_device.hpp"
#include "memory/allocator.hpp"
#include "runtime_app.hpp"
#include "script_world_api.hpp"
#include "sequence/array.hpp"

using namespace nova;
using namespace nova::rhi;
using namespace nova::runtime2d;

namespace {

double gTicksPerUs = 1.0;
struct Probe {
    double createUs[2]{};
    uint32_t misses = 0u;
    uint32_t hits = 0u;
    uint32_t controlHits = 0u;
    bool control = false;
    bool replaying = false;
    bool invalid = false;
};
Probe gProbe{};

#define CHECK(expr) do { if (!(expr)) { fprintf(stderr, "C08 line %d failed %s\n", __LINE__, #expr); return false; } } while (0)
#define REQUIRE(expr) do { const auto outcome = (expr); if (outcome.IsErr()) { \
    StringView why = outcome.GetError().message; \
    fprintf(stderr, "C08 line %d failed %s code=%d reason=%.*s\n", __LINE__, #expr, \
            static_cast<int>(outcome.Code()), static_cast<int>(why.Size()), why.Data()); return false; } } while (0)

} // namespace

namespace nova::render {

double ProjectProbeNowUs() noexcept {
    LARGE_INTEGER t{};
    QueryPerformanceCounter(&t);
    return static_cast<double>(t.QuadPart) / gTicksPerUs;
}

void ObserveProjectPso(PipelineCache& cache, ShaderDomain domain, const RenderPipelineDesc& desc,
                       PipelineLeaseTag lease, const Result<PipelineAcquireResult>& result) noexcept {
    const bool red = desc.label == StringView("project.c08_red");
    if (!red && !(desc.label == StringView("project.c08_green"))) return;
    if (result.IsErr()) {
        gProbe.invalid = true;
        return;
    }
    if (result.Value().fromCache) {
        if (gProbe.replaying) ++gProbe.controlHits;
        else ++gProbe.hits;
        return;
    }
    const uint32_t index = red ? 1u : 0u;
    if (gProbe.replaying || (gProbe.misses & (1u << index)) != 0u) {
        gProbe.invalid = true;
        return;
    }
    gProbe.createUs[index] = result.Value().createUs;
    gProbe.misses |= 1u << index;
    // Repeat an identical lookup only in a separate control generation, excluded from timing.
    if (gProbe.control) {
        gProbe.replaying = true;
        const auto repeat = cache.GetOrCreateEx(domain, desc, lease);
        gProbe.replaying = false;
        if (repeat.IsErr() || !repeat.Value().fromCache || repeat.Value().handle != result.Value().handle) {
            gProbe.invalid = true;
        }
    }
}

} // namespace nova::render

namespace {

using nova::render::ProjectProbeNowUs;

[[nodiscard]] bool ReadFileBytes(const char* path, Array<uint8_t>& out) noexcept {
    out.Clear();
    if (path == nullptr || path[0] == '\0') {
        return false;
    }
#if defined(_MSC_VER)
    FILE* f = nullptr;
    if (fopen_s(&f, path, "rb") != 0 || f == nullptr) {
        return false;
    }
#else
    FILE* f = fopen(path, "rb");
    if (f == nullptr) {
        return false;
    }
#endif
    if (fseek(f, 0, SEEK_END) != 0) {
        fclose(f);
        return false;
    }
    const long sz = ftell(f);
    if (sz < 0 || fseek(f, 0, SEEK_SET) != 0) {
        fclose(f);
        return false;
    }
    const size_t n = static_cast<size_t>(sz);
    if (n > 0u && !out.Reserve(n)) {
        fclose(f);
        return false;
    }
    for (size_t i = 0u; i < n; ++i) {
        const int ch = fgetc(f);
        if (ch == EOF || !out.TryPushBack(static_cast<uint8_t>(ch))) {
            fclose(f);
            return false;
        }
    }
    fclose(f);
    return true;
}

HWND CreateHiddenWindow(const wchar_t* className, int width, int height) noexcept {
    WNDCLASSW wc{};
    wc.lpfnWndProc = DefWindowProcW;
    wc.hInstance = GetModuleHandleW(nullptr);
    wc.lpszClassName = className;
    RegisterClassW(&wc);
    RECT rect{0, 0, width, height};
    AdjustWindowRect(&rect, WS_OVERLAPPEDWINDOW, FALSE);
    return CreateWindowExW(0, className, L"C08 project material device test", WS_OVERLAPPEDWINDOW, 0, 0, rect.right - rect.left,
                           rect.bottom - rect.top, nullptr, nullptr, wc.hInstance, nullptr);
}

class MaterialHost final : public IScriptHost2D {
public:
    uint32_t spriteAMaterialSlot = 1u;
    uint32_t spriteBMaterialSlot = 2u;

    Result<void> LoadSource(StringView, StringView) noexcept override { return Result<void>::Success(); }
    Result<void> TryReload(StringView, StringView) noexcept override { return Result<void>::Success(); }
    Result<void> Step(const ScriptTickInput&, ScriptTickOutput&) noexcept override { return Result<void>::Success(); }
    Result<void> ExportState(Span<ScriptFieldKV>, uint32_t& outCount) const noexcept override {
        outCount = 0u;
        return Result<void>::Success();
    }
    Result<void> ImportState(Span<const ScriptFieldKV>) noexcept override { return Result<void>::Success(); }
    Result<void> Reset() noexcept override {
        return Result<void>::Success();
    }
    uint32_t CurrentVersion() const noexcept override { return 1u; }
    uint32_t BindingFailureCount() const noexcept override { return 0u; }
    bool SupportsWorldContext() const noexcept override { return true; }

    Result<void> ResetWorld(IScriptWorldContext& world) noexcept override {
        ScriptSpawnEntityDesc a{};
        a.uuid = ScriptEntityUuid{0u, 101u};
        a.local = ScriptTransform2D{160.0f, 192.0f, 0.0f, 1.0f, 1.0f};
        a.width = 48.0f;
        a.height = 48.0f;
        a.kind = 1u;
        Result<void> r = world.QueueSpawnEntity(a);
        if (r.IsErr()) return r;

        ScriptSpawnEntityDesc b{};
        b.uuid = ScriptEntityUuid{0u, 102u};
        b.local = ScriptTransform2D{480.0f, 192.0f, 0.0f, 1.0f, 1.0f};
        b.width = 48.0f;
        b.height = 48.0f;
        b.kind = 2u;
        return world.QueueSpawnEntity(b);
    }

    Result<void> StepWorld(IScriptWorldContext& world) noexcept override {
        ScriptSpriteVisualDesc visA{};
        visA.visible = true;
        visA.blend = ScriptBlendMode::Alpha;
        visA.sampler = ScriptSamplerMode::Nearest;
        visA.colorRgba = 0xFFFFFFFFu;
        visA.materialSlotId = spriteAMaterialSlot;
        visA.sortLayer = 0;
        visA.zOrder = 1.0f;
        Result<void> r = world.StageSpriteVisualByUuid(ScriptEntityUuid{0u, 101u}, visA);
        if (r.IsErr()) return r;

        ScriptSpriteVisualDesc visB{};
        visB.visible = true;
        visB.blend = ScriptBlendMode::Alpha;
        visB.sampler = ScriptSamplerMode::Nearest;
        visB.colorRgba = 0xFFFFFFFFu;
        visB.materialSlotId = spriteBMaterialSlot;
        visB.sortLayer = 0;
        visB.zOrder = 2.0f;
        r = world.StageSpriteVisualByUuid(ScriptEntityUuid{0u, 102u}, visB);
        if (r.IsErr()) return r;

        return Result<void>::Success();
    }
};

bool Frame(Runtime2DApp& app, D3D12Device& device, bool swapped, unsigned generation, unsigned frame) {
    const auto before = device.LiveRenderPipelineCount();
    const double start = ProjectProbeNowUs();
    REQUIRE(app.AdvanceFrame(1.0 / 60.0));
    const double submitUs = ProjectProbeNowUs() - start;
    const auto snapshot = app.Snapshot();
    CHECK(snapshot.externalSpriteLoaded && snapshot.lastRenderStats.drawCalls >= 2u);
    CHECK(!gProbe.invalid && gProbe.misses == 3u && device.LiveRenderPipelineCount() == before);
    REQUIRE(device.WaitIdle());
    static uint8_t pixels[640u * 384u * 4u];
    REQUIRE(device.Readback(app.Renderer()->ColorTexture(), Span<uint8_t>(pixels, sizeof(pixels))));
    unsigned reds[2]{};
    unsigned greens[2]{};
    for (unsigned y = 168u; y < 216u; ++y) {
        for (unsigned side = 0u; side < 2u; ++side) {
            const unsigned center = 160u + side * 320u;
            for (unsigned x = center - 24u; x < center + 24u; ++x) {
                const uint8_t* p = &pixels[(y * 640u + x) * 4u];
                if (p[0] > 32u && p[1] <= 2u && p[2] <= 2u) ++reds[side];
                if (p[1] > 32u && p[0] <= 2u && p[2] <= 2u) ++greens[side];
            }
        }
    }
    printf("frame %u %u %.3f %u %u %u %u\n", generation, frame, submitUs, reds[0], greens[0], reds[1], greens[1]);
    const unsigned redSide = swapped ? 0u : 1u;
    CHECK(reds[redSide] >= 8u && greens[1u - redSide] >= 8u);
    CHECK(reds[1u - redSide] == 0u && greens[redSide] == 0u);
    return true;
}

bool Run(AllocatorContext alloc, HWND hwnd, char** args, unsigned n) {
    Array<uint8_t> manifest(alloc), bundle(alloc), sprite(alloc);
    CHECK(ReadFileBytes(args[1], manifest) && ReadFileBytes(args[2], bundle) && ReadFileBytes(args[3], sprite));
    MaterialHost scriptHost{};
    ProjectConfig cfg{};
    cfg.allocator = alloc;
    cfg.scriptHost = &scriptHost;
    cfg.gameId = StringView(args[4], strlen(args[4]));
    cfg.initialSceneName = StringView("arena");
    cfg.initialLocale = StringView("en-US");
    cfg.width = 640u;
    cfg.height = 384u;
    cfg.enableUi = false;
    cfg.headless = false;
    cfg.workerThreadCount = 0u;
    cfg.runtimeMode = RuntimeMode::Runtime2D;
    cfg.driverPolicy = DriverSelectionPolicy::ExplicitRequired;
    cfg.simulationMode = SimulationMode::ScriptDriven;
    cfg.simulationModeExplicit = true;
    cfg.buildId = StringView(args[5], strlen(args[5]));
    cfg.sessionId = 1001u;
    cfg.requireExplicitSessionIdentity = true;
    cfg.shaderManifestV2 = manifest.AsSpan();
    cfg.builtinNvsh = bundle.AsSpan();
    cfg.externalSpritePngBytes = sprite.AsSpan();

    Runtime2DApp app;
    for (unsigned gen = 1; gen <= n + 1u; ++gen) {
        D3D12Surface surface(hwnd);
        D3D12Diagnostics diag{};
        D3D12Device device(alloc);
        CHECK(!device.GetShaderCacheIdentity().IsAvailable());
        REQUIRE(device.Open(surface, diag, false));
        const auto identity = device.GetShaderCacheIdentity();
        CHECK(identity.IsAvailable() && identity.vendorId == diag.vendorId && identity.deviceId == diag.deviceId);
        if (gen == 1u) {
            printf("driver %.*s\n", static_cast<int>(identity.driverVersion.Size()), identity.driverVersion.Data());
        }
        struct Cleanup {
            Runtime2DApp& target;
            bool detached = false;
            ~Cleanup() { if (!detached) target.Shutdown(); }
        } guard{app};
        if (gen == 1u) printf("adapter %u %u %s\n", diag.vendorId, diag.deviceId, diag.adapter);
        gProbe = Probe{};
        gProbe.control = gen > n;
        const double start = ProjectProbeNowUs();
        if (gen == 1u) {
            cfg.device = &device;
            REQUIRE(app.Initialize(cfg));
            REQUIRE(app.RegisterProjectMaterialsFromPackage(manifest.AsSpan(), bundle.AsSpan(), {}, {}, true, StringView("arena")));
        } else {
            REQUIRE(app.RebindDevice(&device));
        }
        const double readyUs = ProjectProbeNowUs() - start;
        const auto disk = app.LastShaderWarmupStats();
        printf("cache_identity %u %u %u %.*s %u %u\n", gen, identity.vendorId, identity.deviceId,
               static_cast<int>(identity.driverVersion.Size()), identity.driverVersion.Data(),
               disk.diskCacheCompatible ? 1u : 0u, disk.diskCacheResetRequired ? 1u : 0u);
        const auto report = app.QueryPresentationAutoMountReport();
        CHECK(report.activeMaterialCount == 2u && report.staleMaterialCount == 0u);
        CHECK(report.deviceGeneration == gen);
        CHECK(report.autoReboundMaterialCount == 2u * (gen - 1u));
        CHECK(gProbe.misses == 3u && !gProbe.invalid);
        CHECK(gProbe.controlHits == (gProbe.control ? 2u : 0u));
        // Rebind preserves the committed world. The first recovered render may
        // precede the next fixed tick, so keep its slots and swap on frame two.
        for (unsigned frame = 0; frame < 2u; ++frame) {
            const bool swapped = ((gen + frame) & 1u) == 0u;
            scriptHost.spriteAMaterialSlot = swapped ? 2u : 1u;
            scriptHost.spriteBMaterialSlot = swapped ? 1u : 2u;
            CHECK(Frame(app, device, swapped, gen, frame));
        }
        if (gProbe.control) {
            // A truncated replacement must leave both previous pipelines usable.
            const Span<const uint8_t> broken(bundle.Data(), bundle.Size() / 2u);
            CHECK(app.RegisterProjectMaterialsFromPackage(manifest.AsSpan(), broken, {}, {}, true, StringView("arena")).IsErr());
            CHECK(app.QueryPresentationAutoMountReport().activeMaterialCount == 2u);
            CHECK(Frame(app, device, scriptHost.spriteAMaterialSlot == 2u, gen, 2u));
        }
        CHECK(!gProbe.invalid);
        printf("generation %u %.3f %.3f %.3f %u %u\n", gen, readyUs, gProbe.createUs[0], gProbe.createUs[1],
               gProbe.hits, gProbe.controlHits);
        if (gProbe.control) {
            app.Shutdown();
        } else {
            app.OnDeviceLost();
            CHECK(app.IsDeviceLost() && app.RenderFrame().Code() == ErrorCode::DeviceLost);
            CHECK(app.QueryPresentationAutoMountReport().staleMaterialCount == 2u);
        }
        guard.detached = true;
        REQUIRE(device.WaitIdle());
        device.CollectGarbage();
        CHECK(device.LiveRenderPipelineCount() == 0u && device.LiveShaderCount() == 0u);
        CHECK(device.LiveTextureCount() == 0u && device.LiveBufferCount() == 0u);
        CHECK(device.LiveTextureViewCount() == 0u && device.LiveBindGroupCount() == 0u);
        CHECK(device.LiveSamplerCount() == 0u && device.LiveBindGroupLayoutCount() == 0u);
        CHECK(device.LivePipelineLayoutCount() == 0u && device.PendingDeferredCount() == 0u);
        CHECK(diag.errors == 0u);
    }
    return true;
}

} // namespace

#include "project_atlas_probe.inc"

int CheckCacheTransactions(IScriptHost2D& host);

int main(int argc, char** argv) {
    if (argc == 2 && strcmp(argv[1], "--transactions") == 0) {
        MaterialHost host;
        host.spriteAMaterialSlot = 0u;
        host.spriteBMaterialSlot = 0u;
        return CheckCacheTransactions(host);
    }
    if (argc == 7 && strcmp(argv[6], "--atlas") == 0) {
        return AtlasEntry(argv, true);
    }
    if (argc == 7 && strcmp(argv[6], "--atlas-null") == 0) {
        return AtlasEntry(argv, false);
    }
    if (argc != 7) return 2;
    const unsigned generations = static_cast<unsigned>(strtoul(argv[6], nullptr, 10));
    if (generations < 2u || generations > 256u) return 2;
    LARGE_INTEGER frequency{};
    if (!QueryPerformanceFrequency(&frequency)) return 2;
    gTicksPerUs = static_cast<double>(frequency.QuadPart) / 1000000.0;
    const double start = ProjectProbeNowUs();
    for (unsigned i = 0; i < 100000u; ++i) (void)ProjectProbeNowUs();
    printf("timer_ns %.3f\n", (ProjectProbeNowUs() - start) / 100.0);
    HWND hwnd = CreateHiddenWindow(L"NovaC08ProjectShader", 640, 384);
    if (!hwnd) return 2;
    HeapAllocator heap;
    const bool ok = Run(heap.Context(), hwnd, argv, generations);
    DestroyWindow(hwnd);
    if (!ok || heap.ActiveCount() != 0u || heap.ActiveBytes() != 0u) return 1;
    printf("PASS\n");
    return 0;
}
