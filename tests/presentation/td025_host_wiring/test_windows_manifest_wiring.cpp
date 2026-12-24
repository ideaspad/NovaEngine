// TD-025 Windows D3D12 Shell Cold-Start Manifest Wiring Tests (5 Dimensions).
// Exercises shells/windows_dx12/windows_manifest_wiring.cpp against real project_builder-exported
// Windows D3D12 packages (Normal, Boundary, Failure, Recovery, Real host timing).
// Strictly zero-STL (ADR-0012).

#include <limits.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <utility>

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

uint64_t g_checks = 0u;
uint32_t g_failures = 0u;

void CheckImpl(bool cond, const char* expr, int line) noexcept {
    if (g_checks < UINT64_MAX) {
        ++g_checks;
    }
    if (!cond) {
        fprintf(stderr, "FAIL [line %d]: %s\n", line, expr);
        if (g_failures < UINT32_MAX) {
            ++g_failures;
        }
    }
}

#define TD025_CHECK(expr) CheckImpl(static_cast<bool>(expr), #expr, __LINE__)

uint64_t NowUs() noexcept {
#if defined(_WIN32)
    LARGE_INTEGER freq{}, counter{};
    if (!QueryPerformanceFrequency(&freq) || !QueryPerformanceCounter(&counter) || freq.QuadPart <= 0 ||
        counter.QuadPart < 0) {
        return 0u;
    }
    const uint64_t q = static_cast<uint64_t>(counter.QuadPart);
    const uint64_t f = static_cast<uint64_t>(freq.QuadPart);
    const uint64_t whole = q / f;
    if (whole > UINT64_MAX / 1000000u) {
        return UINT64_MAX;
    }
    const uint64_t remUs = ((q % f) * 1000000u) / f;
    const uint64_t wholeUs = whole * 1000000u;
    return (remUs > UINT64_MAX - wholeUs) ? UINT64_MAX : (wholeUs + remUs);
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

            // Active-state rollback preservation: corrupt/tampered/bad-material reload attempts MUST fail closed
            // without corrupting the already-mounted catalog or active custom materials.
            const StringView activeRollbackDirs[] = {corruptManifestDir, tamperedNpacDir, badMatDir};
            for (size_t ri = 0u; ri < sizeof(activeRollbackDirs) / sizeof(activeRollbackDirs[0]); ++ri) {
                WindowsColdStartState rollbackState{};
                Result<void> badReload =
                    LoadAndWireWindowsPackagePresentation(app, activeRollbackDirs[ri], rollbackState, heap.Context(), true);
                TD025_CHECK(badReload.IsErr());
                TD025_CHECK(!rollbackState.manifestLoaded);
                TD025_CHECK(!rollbackState.catalogMounted);
                const RuntimePresentationTelemetry postTel = QueryRuntimePresentationTelemetry(app);
                TD025_CHECK(postTel.catalogMounted);
                TD025_CHECK(postTel.catalogRecordCount == state.catalogRecordCount);
                TD025_CHECK(postTel.materialActiveCount == 2u);
                TD025_CHECK(postTel.materialStaleCount == 0u);
            }

            // Worker config pre-read parity: populated package succeeds, corrupt manifest fails closed.
            TD025_CHECK(LoadWindowsManifestWorkerConfig(populatedDir, heap.Context()).IsOk());
            TD025_CHECK(LoadWindowsManifestWorkerConfig(corruptManifestDir, heap.Context()).IsErr());

            // First frame succeeds cleanly after cold-start wiring & rejected reload attempts.
            (void)dev1->WaitIdle();
            TD025_CHECK(app.AdvanceFrame(1.0 / 60.0).IsOk());
            const uint64_t committedTick = app.Snapshot().simTick;
            TD025_CHECK(committedTick >= 1u);

            // RECOVERY: Device lost -> materials marked stale -> RebindDevice + RebindWindowsColdStartPresentation.
            app.OnDeviceLost();
            TD025_CHECK(app.IsDeviceLost());
            TD025_CHECK(app.RebindDevice(nullptr).IsErr());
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
            TD025_CHECK(dev1->Stats().liveResources == 0u);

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

            // Second consecutive device loss + rebind onto dev3 proves repeatable clean recovery.
            app.OnDeviceLost();
            TD025_CHECK(app.IsDeviceLost());
            Result<Unique<NullDevice>> dev3Res = NullDevice::Create(heap.Context(), devDesc);
            TD025_CHECK(dev3Res.IsOk() && static_cast<bool>(dev3Res.Value()));
            Unique<NullDevice> dev3 = std::move(dev3Res.Value());
            TD025_CHECK(app.RebindDevice(dev3.Get()).IsOk());
            TD025_CHECK(RebindWindowsColdStartPresentation(app, state, dev3.Get()).IsOk());
            TD025_CHECK(state.rebindCount == 2u);
            TD025_CHECK(dev2->Stats().liveResources == 0u);
            tel = QueryRuntimePresentationTelemetry(app);
            TD025_CHECK(tel.materialActiveCount == 2u);
            TD025_CHECK(tel.materialStaleCount == 0u);
            (void)dev3->WaitIdle();
            TD025_CHECK(app.RenderFrame().IsOk());

            app.Shutdown();
            TD025_CHECK(dev1->Stats().liveResources == 0u);
            TD025_CHECK(dev2->Stats().liveResources == 0u);
            TD025_CHECK(dev3->Stats().liveResources == 0u);
        }
        TD025_CHECK(heap.ActiveCount() == 0u);
        TD025_CHECK(heap.ActiveBytes() == 0u);
        TD025_CHECK(heap.InvalidDeallocationCount() == 0u);
    }

    // ------------------------------------------------------------------------
    // 2. BOUNDARY: Explicit empty catalog (32B NPAC, 0B payload), optional missing manifest,
    //              enhanced Windows D3D12 profile (Spine + Compute), and ABI/theme/state bounds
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
            TD025_CHECK(dev->Stats().liveResources == 0u);
        }
        TD025_CHECK(heap.ActiveCount() == 0u && heap.ActiveBytes() == 0u && heap.InvalidDeallocationCount() == 0u);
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
            TD025_CHECK(dev->Stats().liveResources == 0u);
        }
        TD025_CHECK(heap.ActiveCount() == 0u && heap.ActiveBytes() == 0u && heap.InvalidDeallocationCount() == 0u);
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
            TD025_CHECK(dev->Stats().liveResources == 0u);
        }
        TD025_CHECK(heap.ActiveCount() == 0u && heap.ActiveBytes() == 0u && heap.InvalidDeallocationCount() == 0u);
    }

    // ABI & parser boundary checks: UI theme ID validation, corrupt/traversal theme JSON, and state Reset/Unload.
    {
        TD025_CHECK(IsValidWindowsUiThemeId(StringView("default")));
        TD025_CHECK(IsValidWindowsUiThemeId(StringView("dark_v2.1-a")));
        char maxTheme63[64]{};
        memset(maxTheme63, 'a', 63u);
        maxTheme63[63] = '\0';
        TD025_CHECK(IsValidWindowsUiThemeId(StringView(maxTheme63, 63u)));
        char overTheme64[65]{};
        memset(overTheme64, 'a', 64u);
        overTheme64[64] = '\0';
        TD025_CHECK(!IsValidWindowsUiThemeId(StringView(overTheme64, 64u)));
        TD025_CHECK(!IsValidWindowsUiThemeId(StringView()));
        TD025_CHECK(!IsValidWindowsUiThemeId(StringView(".hidden")));
        TD025_CHECK(!IsValidWindowsUiThemeId(StringView("-leading-dash")));
        TD025_CHECK(!IsValidWindowsUiThemeId(StringView("a..b")));
        TD025_CHECK(!IsValidWindowsUiThemeId(StringView("dir/theme")));
        TD025_CHECK(!IsValidWindowsUiThemeId(StringView("bad\x01id", 6u)));

        Result<WindowsManifestUiThemeConfig> emptyUi = ParseWindowsManifestUiThemeConfig(StringView("{}"));
        TD025_CHECK(emptyUi.IsOk() && !emptyUi.Value().hasUiBlock && !emptyUi.Value().hasDefaultTheme);
        Result<WindowsManifestUiThemeConfig> validUi = ParseWindowsManifestUiThemeConfig(
            StringView("{\"ui\":{\"defaultTheme\":\"dark_v1\",\"themesJson\":\"ui/themes.json\"}}"));
        TD025_CHECK(validUi.IsOk() && validUi.Value().hasUiBlock && validUi.Value().hasDefaultTheme &&
                    validUi.Value().hasThemesJson && strcmp(validUi.Value().defaultTheme, "dark_v1") == 0 &&
                    strcmp(validUi.Value().themesJsonPath, "ui/themes.json") == 0);
        TD025_CHECK(ParseWindowsManifestUiThemeConfig(StringView("{corrupt_json")).IsErr());
        TD025_CHECK(ParseWindowsManifestUiThemeConfig(
                        StringView("{\"ui\":{\"defaultTheme\":\"../escape\"}}"))
                        .IsErr());
        TD025_CHECK(ParseWindowsManifestUiThemeConfig(
                        StringView("{\"ui\":{\"themesJson\":\"../escape.json\"}}"))
                        .IsErr());

        WindowsColdStartState resetState{};
        resetState.manifestLoaded = true;
        resetState.rebindCount = 7u;
        WindowsPluginUnloadReport unloadRep{};
        UnloadWindowsManifestPlugins(resetState, &unloadRep);
        TD025_CHECK(unloadRep.unloadedCount == 0u && unloadRep.failedCount == 0u);
        resetState.Reset();
        TD025_CHECK(!resetState.manifestLoaded && resetState.rebindCount == 0u && !resetState.HasLoadedPlugins());
    }

    // ------------------------------------------------------------------------
    // 3. FAILURE: Corrupt manifest, tampered NPAC, missing NPAC, manifest/bootstrap mismatch,
    //             reserved Runtime2D. material prefix, illegal Compute/Spine profile,
    //             missing explicit dir, and overlong (>512B) explicit dir
    // ------------------------------------------------------------------------
    char overlongDirBuf[600]{};
    overlongDirBuf[0] = 'F';
    overlongDirBuf[1] = ':';
    overlongDirBuf[2] = '/';
    memset(overlongDirBuf + 3, 'x', sizeof(overlongDirBuf) - 4u);
    overlongDirBuf[sizeof(overlongDirBuf) - 1u] = '\0';

    const StringView failureDirs[] = {
        corruptManifestDir,
        tamperedNpacDir,
        missingNpacDir,
        mismatchDir,
        badMatDir,
        badProfileDir,
        StringView("F:/NovaChecks/nonexistent_td025_dir_xyz"),
        StringView(overlongDirBuf),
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
            TD025_CHECK(dev->Stats().liveResources == 0u);
        }
        TD025_CHECK(heap.ActiveCount() == 0u && heap.ActiveBytes() == 0u && heap.InvalidDeallocationCount() == 0u);
    }

    printf("TD025_WIN_METRICS {\"coldStartUs\":%llu,\"rebindUs\":%llu,\"checks\":%llu,\"failures\":%u}\n",
           static_cast<unsigned long long>(coldStartUs), static_cast<unsigned long long>(rebindUs),
           static_cast<unsigned long long>(g_checks), g_failures);
    if (g_failures != 0u) {
        printf("FAIL TD025_WINDOWS_MANIFEST_WIRING failures=%u\n", g_failures);
        return 1;
    }
    printf("PASS TD025_WINDOWS_MANIFEST_WIRING\n");
    return 0;
}
