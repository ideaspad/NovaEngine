// TD-025 Windows D3D12 Shell Cold-Start Manifest Wiring Tests (5 Dimensions).
// Exercises shells/windows_dx12/windows_manifest_wiring.cpp against real project_builder-exported
// Windows D3D12 packages (Normal, Boundary, Failure, Recovery, Real host timing).
// Strictly zero-STL (ADR-0012).

#include <stdint.h>
#include <stdio.h>
#include <string.h>

#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#endif

#include "backends/null/null_device.hpp"
#include "memory/allocator.hpp"
#include "presentation/assembly/runtime_presentation_bridge.hpp"
#include "runtime_app.hpp"
#include "windows_manifest_wiring.hpp"

namespace {

using namespace nova;
using namespace nova::rhi;
using namespace nova::runtime2d;
using namespace nova::runtime2d::presentation;
using namespace nova::windows;

int g_failures = 0;

void CheckImpl(bool cond, const char* expr, int line) noexcept {
    if (!cond) {
        fprintf(stderr, "FAIL [line %d]: %s\n", line, expr);
        ++g_failures;
    }
}

#define TD025_CHECK(expr) CheckImpl(static_cast<bool>(expr), #expr, __LINE__)

uint64_t NowUs() noexcept {
#if defined(_WIN32)
    LARGE_INTEGER freq{}, counter{};
    QueryPerformanceFrequency(&freq);
    QueryPerformanceCounter(&counter);
    if (freq.QuadPart <= 0) {
        return 0u;
    }
    const uint64_t q = static_cast<uint64_t>(counter.QuadPart);
    const uint64_t f = static_cast<uint64_t>(freq.QuadPart);
    return (q / f) * 1000000u + ((q % f) * 1000000u) / f;
#else
    return 0u;
#endif
}

class MinimalTestScriptHost final : public IScriptHost2D {
public:
    Result<void> LoadSource(StringView, StringView) noexcept override { return Result<void>::Success(); }
    Result<void> TryReload(StringView, StringView) noexcept override { return Result<void>::Success(); }
    Result<void> Step(const ScriptTickInput&, ScriptTickOutput&) noexcept override { return Result<void>::Success(); }
    Result<void> ExportState(Span<ScriptFieldKV>, uint32_t& outCount) const noexcept override {
        outCount = 0u;
        return Result<void>::Success();
    }
    Result<void> ImportState(Span<const ScriptFieldKV>) noexcept override { return Result<void>::Success(); }
    Result<void> Reset() noexcept override { return Result<void>::Success(); }
    uint32_t CurrentVersion() const noexcept override { return 1u; }
    uint32_t BindingFailureCount() const noexcept override { return 0u; }
    uint64_t BoundTypeGuid() const noexcept override { return UINT64_C(0x5444303235000001); }
    bool SupportsWorldContext() const noexcept override { return true; }
    Result<void> ResetWorld(IScriptWorldContext&) noexcept override { return Result<void>::Success(); }
    Result<void> StepWorld(IScriptWorldContext&) noexcept override { return Result<void>::Success(); }
};

constexpr char kMinimalRml[] =
    "<rml><head><title>TD025</title><link type=\"text/rcss\" href=\"hud.rcss\"/></head>"
    "<body><div id=\"root\">TD025</div></body></rml>";
constexpr char kMinimalRcss[] = "body { width: 100%; height: 100%; } #root { display: block; width: 64px; height: 24px; }";

bool InitTestApp(HeapAllocator& heap, Unique<NullDevice>& outDev, MinimalTestScriptHost& scriptHost,
                 Runtime2DApp& app, StringView buildId) noexcept {
    DeviceDesc devDesc{};
    devDesc.backend = BackendType::Null;
    Result<Unique<NullDevice>> devRes = NullDevice::Create(heap.Context(), devDesc);
    if (devRes.IsErr() || !devRes.Value()) {
        return false;
    }
    outDev = std::move(devRes.Value());

    ProjectConfig cfg{};
    cfg.allocator = heap.Context();
    cfg.device = outDev.Get();
    cfg.scriptHost = &scriptHost;
    cfg.gameId = StringView("td025_win_host");
    cfg.buildId = buildId;
    cfg.sessionId = UINT64_C(0x202612190001);
    cfg.requireExplicitSessionIdentity = !buildId.IsEmpty();
    cfg.width = 640u;
    cfg.height = 384u;
    cfg.dpr = 1.0f;
    cfg.enableUi = false;
    cfg.headless = true;
    cfg.workerThreadCount = 0u;
    cfg.runtimeMode = RuntimeMode::Runtime2D;
    cfg.driverPolicy = DriverSelectionPolicy::ExplicitRequired;
    cfg.simulationMode = SimulationMode::ScriptDriven;
    cfg.simulationModeExplicit = true;
    cfg.rmlOverrideUtf8 = StringView(kMinimalRml);
    cfg.rcssOverrideUtf8 = StringView(kMinimalRcss);

    return app.Initialize(cfg).IsOk();
}

} // namespace

// Usage:
//   nova_td025_windows_wiring_tests <populated_dir> <populated_build_id> <empty_dir> <empty_build_id>
//       <enhanced_dir> <enhanced_build_id> <corrupt_manifest_dir> <tampered_npac_dir>
//       <missing_npac_dir> <mismatch_dir> <bad_mat_dir> <bad_profile_dir>
int main(int argc, char** argv) {
    if (argc < 13) {
        fprintf(stderr, "Usage: %s <12 fixture args>\n", argv[0]);
        return 2;
    }
    const StringView populatedDir(argv[1]);
    const StringView populatedBuildId(argv[2]);
    const StringView emptyDir(argv[3]);
    const StringView emptyBuildId(argv[4]);
    const StringView enhancedDir(argv[5]);
    const StringView enhancedBuildId(argv[6]);
    const StringView corruptManifestDir(argv[7]);
    const StringView tamperedNpacDir(argv[8]);
    const StringView missingNpacDir(argv[9]);
    const StringView mismatchDir(argv[10]);
    const StringView badMatDir(argv[11]);
    const StringView badProfileDir(argv[12]);

    uint64_t coldStartUs = 0u;
    uint64_t rebindUs = 0u;

    // ------------------------------------------------------------------------
    // 1. NORMAL + RECOVERY: Populated NPAC catalog + 2 custom materials + device loss/rebind
    // ------------------------------------------------------------------------
    {
        HeapAllocator heap;
        {
            Unique<NullDevice> dev1;
            MinimalTestScriptHost scriptHost;
            Runtime2DApp app;
            TD025_CHECK(InitTestApp(heap, dev1, scriptHost, app, populatedBuildId));

            WindowsColdStartState state{};
            const uint64_t t0 = NowUs();
            Result<void> wired = LoadAndWireWindowsPackagePresentation(app, populatedDir, state, heap.Context(), true);
            const uint64_t t1 = NowUs();
            coldStartUs = (t1 >= t0) ? (t1 - t0) : 0u;
            if (wired.IsErr()) {
                fprintf(stderr, "DIAG normal wired err: %.*s\n", static_cast<int>(wired.GetError().message.Size()),
                        wired.GetError().message.Data() ? wired.GetError().message.Data() : "");
            }
            TD025_CHECK(wired.IsOk());
            TD025_CHECK(state.manifestLoaded);
            TD025_CHECK(state.catalogMounted);
            TD025_CHECK(!state.explicitEmptyCatalog);
            TD025_CHECK(state.catalogRecordCount >= 1u);
            TD025_CHECK(state.registeredMaterialCount == 2u);
            TD025_CHECK(!state.spineEnabled);
            TD025_CHECK(!state.computeEnabled);

            RuntimePresentationTelemetry tel = QueryRuntimePresentationTelemetry(app);
            TD025_CHECK(tel.initialized);
            TD025_CHECK(tel.catalogMounted);
            TD025_CHECK(!tel.explicitEmptyCatalog);
            TD025_CHECK(tel.catalogRecordCount == state.catalogRecordCount);
            TD025_CHECK(tel.materialActiveCount == 2u);
            TD025_CHECK(tel.materialStaleCount == 0u);

            // First frame succeeds cleanly after cold-start wiring.
            (void)dev1->WaitIdle();
            TD025_CHECK(app.AdvanceFrame(1.0 / 60.0).IsOk());
            const uint64_t committedTick = app.Snapshot().simTick;
            TD025_CHECK(committedTick >= 1u);

            // RECOVERY: Device lost -> materials marked stale -> RebindDevice + RebindWindowsColdStartPresentation.
            app.OnDeviceLost();
            TD025_CHECK(app.IsDeviceLost());
            tel = QueryRuntimePresentationTelemetry(app);
            TD025_CHECK(tel.materialActiveCount == 0u);
            TD025_CHECK(tel.materialStaleCount == 2u);

            DeviceDesc devDesc{};
            devDesc.backend = BackendType::Null;
            Result<Unique<NullDevice>> dev2Res = NullDevice::Create(heap.Context(), devDesc);
            TD025_CHECK(dev2Res.IsOk() && static_cast<bool>(dev2Res.Value()));
            Unique<NullDevice> dev2 = std::move(dev2Res.Value());

            const uint64_t r0 = NowUs();
            TD025_CHECK(app.RebindDevice(dev2.Get()).IsOk());
            Result<void> rbPres = RebindWindowsColdStartPresentation(app, state, dev2.Get());
            const uint64_t r1 = NowUs();
            rebindUs = (r1 >= r0) ? (r1 - r0) : 0u;
            TD025_CHECK(rbPres.IsOk());
            TD025_CHECK(state.rebindCount == 1u);

            tel = QueryRuntimePresentationTelemetry(app);
            TD025_CHECK(tel.materialActiveCount == 2u);
            TD025_CHECK(tel.materialStaleCount == 0u);
            TD025_CHECK(app.Snapshot().simTick == committedTick);

            // First post-recovery render & step succeed cleanly.
            (void)dev2->WaitIdle();
            TD025_CHECK(app.RenderFrame().IsOk());
            TD025_CHECK(app.Snapshot().simTick == committedTick);
            (void)dev2->WaitIdle();
            TD025_CHECK(app.StepFixedTicks(1u).IsOk());
            TD025_CHECK(app.Snapshot().simTick == committedTick + 1u);

            app.Shutdown();
        }
        TD025_CHECK(heap.ActiveCount() == 0u);
        TD025_CHECK(heap.ActiveBytes() == 0u);
        TD025_CHECK(heap.InvalidDeallocationCount() == 0u);
    }

    // ------------------------------------------------------------------------
    // 2. BOUNDARY: Explicit empty catalog (32B NPAC, 0B payload), optional missing manifest,
    //              and enhanced Windows D3D12 profile (Spine + Compute enabled)
    // ------------------------------------------------------------------------
    {
        HeapAllocator heap;
        {
            Unique<NullDevice> dev;
            MinimalTestScriptHost scriptHost;
            Runtime2DApp app;
            TD025_CHECK(InitTestApp(heap, dev, scriptHost, app, emptyBuildId));

            WindowsColdStartState state{};
            Result<void> wired = LoadAndWireWindowsPackagePresentation(app, emptyDir, state, heap.Context(), true);
            TD025_CHECK(wired.IsOk());
            TD025_CHECK(state.manifestLoaded);
            TD025_CHECK(state.catalogMounted);
            TD025_CHECK(state.explicitEmptyCatalog);
            TD025_CHECK(state.catalogRecordCount == 0u);
            TD025_CHECK(state.registeredMaterialCount == 0u);
            TD025_CHECK(!state.spineEnabled);
            TD025_CHECK(!state.computeEnabled);

            const RuntimePresentationTelemetry tel = QueryRuntimePresentationTelemetry(app);
            TD025_CHECK(tel.catalogMounted);
            TD025_CHECK(tel.explicitEmptyCatalog);
            TD025_CHECK(tel.catalogRecordCount == 0u);
            app.Shutdown();
        }
        TD025_CHECK(heap.ActiveCount() == 0u && heap.ActiveBytes() == 0u);
    }

    {
        HeapAllocator heap;
        {
            Unique<NullDevice> dev;
            MinimalTestScriptHost scriptHost;
            Runtime2DApp app;
            TD025_CHECK(InitTestApp(heap, dev, scriptHost, app, enhancedBuildId));

            WindowsColdStartState state{};
            Result<void> wired = LoadAndWireWindowsPackagePresentation(app, enhancedDir, state, heap.Context(), true);
            if (wired.IsErr()) {
                fprintf(stderr, "DIAG enhanced wired err: %.*s\n", static_cast<int>(wired.GetError().message.Size()),
                        wired.GetError().message.Data() ? wired.GetError().message.Data() : "");
            }
            TD025_CHECK(wired.IsOk());
            TD025_CHECK(state.manifestLoaded);
            TD025_CHECK(state.spineEnabled);
            TD025_CHECK(state.computeEnabled);
            TD025_CHECK(state.computeDrawMode == EnhancedComputeDrawMode::DirectInstanced);
            app.Shutdown();
        }
        TD025_CHECK(heap.ActiveCount() == 0u && heap.ActiveBytes() == 0u);
    }

    // Legacy standalone mode without manifest when requireManifest=false and no explicitPackageDir.
    {
        HeapAllocator heap;
        {
            Unique<NullDevice> dev;
            MinimalTestScriptHost scriptHost;
            Runtime2DApp app;
            TD025_CHECK(InitTestApp(heap, dev, scriptHost, app, StringView("legacy-standalone")));

            WindowsColdStartState state{};
            Result<void> wired = LoadAndWireWindowsPackagePresentation(app, StringView(), state, heap.Context(), false);
            TD025_CHECK(wired.IsOk());
            TD025_CHECK(!state.manifestLoaded);
            TD025_CHECK(!state.catalogMounted);
            app.Shutdown();
        }
        TD025_CHECK(heap.ActiveCount() == 0u && heap.ActiveBytes() == 0u);
    }

    // ------------------------------------------------------------------------
    // 3. FAILURE: Corrupt manifest, tampered NPAC, missing NPAC, manifest/bootstrap mismatch,
    //             reserved Runtime2D. material prefix, illegal Compute/Spine profile, missing explicit dir
    // ------------------------------------------------------------------------
    const StringView failureDirs[] = {
        corruptManifestDir,
        tamperedNpacDir,
        missingNpacDir,
        mismatchDir,
        badMatDir,
        badProfileDir,
        StringView("F:/NovaChecks/nonexistent_td025_dir_xyz"),
    };
    for (size_t i = 0u; i < sizeof(failureDirs) / sizeof(failureDirs[0]); ++i) {
        HeapAllocator heap;
        {
            Unique<NullDevice> dev;
            MinimalTestScriptHost scriptHost;
            Runtime2DApp app;
            TD025_CHECK(InitTestApp(heap, dev, scriptHost, app, populatedBuildId));

            WindowsColdStartState state{};
            Result<void> wired = LoadAndWireWindowsPackagePresentation(app, failureDirs[i], state, heap.Context(), true);
            TD025_CHECK(wired.IsErr());
            TD025_CHECK(!state.manifestLoaded);
            TD025_CHECK(!state.catalogMounted);
            const RuntimePresentationTelemetry tel = QueryRuntimePresentationTelemetry(app);
            TD025_CHECK(!tel.catalogMounted);
            TD025_CHECK(tel.materialActiveCount == 0u);
            app.Shutdown();
        }
        TD025_CHECK(heap.ActiveCount() == 0u && heap.ActiveBytes() == 0u && heap.InvalidDeallocationCount() == 0u);
    }

    printf("TD025_WIN_METRICS {\"coldStartUs\":%llu,\"rebindUs\":%llu,\"failures\":%d}\n",
           static_cast<unsigned long long>(coldStartUs), static_cast<unsigned long long>(rebindUs), g_failures);
    if (g_failures != 0) {
        printf("FAIL TD025_WINDOWS_MANIFEST_WIRING failures=%d\n", g_failures);
        return 1;
    }
    printf("PASS TD025_WINDOWS_MANIFEST_WIRING\n");
    return 0;
}
