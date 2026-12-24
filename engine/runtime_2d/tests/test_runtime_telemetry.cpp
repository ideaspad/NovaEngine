// Wave 4 Runtime2D -> C23 TelemetryCollector -> C24 AI Probe live end-to-end verification test.
// Strictly zero-STL (ADR-0012). Verifies:
//   - Live JobPoolTelemetry, UiSubsystemTelemetry, VfxSubsystemTelemetry, ScriptHotReloadTelemetry
//     published on fixed-step, render frame, and step-boundary reload completion.
//   - End-to-end JSON exposure through BOTH external ai_probe::LocalProbe::InspectSceneJson()
//     (wired via SetTelemetryCollector) AND Runtime2DApp::InspectDevSceneJson() (EnableDevObservation).
//   - Live mutations: stepping + worker job pass, UI theme switch + toast + script virtual list,
//     multi-emitter VFX loading/stepping, and failing/succeeding ExecuteStepBoundaryReload.
//   - Dynamic attach/detach (AttachTelemetryCollector(nullptr)) and zero allocator/GPU leaks.

#include <atomic>
#include <inttypes.h>
#include <stdio.h>
#include <string.h>

#include "ai_probe.hpp"
#include "backends/null/null_device.hpp"
#include "diagnostics.hpp"
#include "memory/allocator.hpp"
#include "runtime_app.hpp"
#include "script_world_api.hpp"

#if defined(NOVA_RUNTIME2D_HAS_UI) && (NOVA_RUNTIME2D_HAS_UI == 1)
#include "ui_dom.hpp"
#include "ui_window_stack.hpp"

namespace nova::runtime2d {
[[nodiscard]] Result<void> MountRuntimeUiThemeConfigJson(Runtime2DApp& app, StringView themeConfigJsonUtf8) noexcept;
[[nodiscard]] Result<void> SwitchRuntimeUiTheme(Runtime2DApp& app, StringView themeId) noexcept;
[[nodiscard]] Result<void> ConfigureRuntimeUiToastQueue(Runtime2DApp& app, const ui::UiToastConfig& config) noexcept;
[[nodiscard]] Result<uint64_t> EnqueueRuntimeUiToast(Runtime2DApp& app, const ui::UiToastDesc& desc) noexcept;
} // namespace nova::runtime2d
#endif

namespace {

using namespace nova;
using namespace nova::runtime2d;

int g_checks = 0;
int g_failures = 0;

void Check(bool condition, const char* label, int line) noexcept {
    ++g_checks;
    if (!condition) {
        ++g_failures;
        fprintf(stderr, "FAIL line %d: %s\n", line, label);
    }
}

#define CHECK(expr) Check(static_cast<bool>(expr), #expr, __LINE__)

bool Contains(StringView haystack, const char* needle) noexcept {
    if (needle == nullptr || needle[0] == '\0') {
        return true;
    }
    const size_t nlen = strlen(needle);
    if (haystack.Data() == nullptr || nlen > haystack.Size()) {
        return false;
    }
    for (size_t i = 0u; i + nlen <= haystack.Size(); ++i) {
        if (memcmp(haystack.Data() + i, needle, nlen) == 0) {
            return true;
        }
    }
    return false;
}

constexpr const char* kTelemetryHudRcss =
    "body { font-family: NovaCJK; font-size: 20px; width: 640px; height: 384px; position: absolute; left: 0px; top: 0px; }\n"
    ".hud-panel { position: absolute; left: 16px; top: 16px; width: 320px; height: 96px; padding: 12px; background-color: #161b26; }\n"
    "button { display: block; width: 140px; height: 36px; margin-top: 8px; background-color: #2563eb; color: #ffffff; }\n";

constexpr const char* kTelemetryHudRml =
    "<rml><head><link type=\"text/rcss\" href=\"default_hud.rcss\"/></head>"
    "<body><div id=\"hud_panel\" class=\"hud-panel\" data-model=\"theme\" "
    "data-theme-bg=\"color.panel.bg\" data-theme-padding=\"spacing.panel\">"
    "<div id=\"hud_title\" data-theme-color=\"color.text.primary\">HUD {{ color_panel_bg }}</div>"
    "<button id=\"btn_hud_ok\">OK</button>"
    "</div></body></rml>";

constexpr const char* kMultiEmitterVfxJson = R"JSON({
  "schema": 1,
  "name": "telemetry_multi_fx",
  "assetGuid": 440101,
  "emitters": [
    {
      "name": "sparks_cpu",
      "emitterId": 401,
      "simMode": "auto",
      "maxParticles": 64,
      "seed": 111111,
      "streamId": 1,
      "spawnRate": 60.0,
      "lifetimeMin": 0.6,
      "lifetimeMax": 0.9,
      "velocityMin": [-10.0, -15.0, 0.0],
      "velocityMax": [10.0, -5.0, 0.0],
      "initialSizeMin": [6.0, 6.0],
      "initialSizeMax": [10.0, 10.0],
      "initialColor": "#FFE066FF",
      "outputs": [
        { "type": "canvas_quad", "canvasTarget": "world", "textureKey": "particle", "blendMode": "alpha" }
      ]
    },
    {
      "name": "smoke_cpu",
      "emitterId": 402,
      "simMode": "cpu_only",
      "maxParticles": 32,
      "seed": 222222,
      "streamId": 2,
      "spawnRate": 30.0,
      "lifetimeMin": 0.5,
      "lifetimeMax": 0.8,
      "velocityMin": [-6.0, -10.0, 0.0],
      "velocityMax": [6.0, -2.0, 0.0],
      "initialSizeMin": [8.0, 8.0],
      "initialSizeMax": [12.0, 12.0],
      "initialColor": "#66E0FFFF",
      "outputs": [
        { "type": "canvas_quad", "canvasTarget": "world", "textureKey": "particle", "blendMode": "alpha" }
      ]
    }
  ]
})JSON";

struct TelemetryScriptHost final : IScriptHost2D {
    enum class Action : uint8_t {
        None = 0,
        SwitchTheme,
        CreateVList,
        EnqueueToast,
    };

    Action nextAction = Action::None;
    StringView themeTarget{};
    uint32_t version = 1u;
    uint32_t bindingFailures = 0u;
    int64_t fieldScore = 10;
    int64_t fieldLives = 3;

    Result<void> LoadSource(StringView, StringView) noexcept override { return Result<void>::Success(); }
    Result<void> TryReload(StringView, StringView) noexcept override {
        ++version;
        return Result<void>::Success();
    }
    Result<void> Step(const ScriptTickInput&, ScriptTickOutput&) noexcept override { return Result<void>::Success(); }
    Result<void> ExportState(Span<ScriptFieldKV> outFields, uint32_t& outCount) const noexcept override {
        if (outFields.Size() < 2u) {
            outCount = 0u;
            return Result<void>::Failure(
                Error{ErrorCode::OutOfCapacity, StringView("TelemetryHost"), StringView("field buffer too small")});
        }
        outFields[0] = ScriptFieldKV{101u, fieldScore};
        outFields[1] = ScriptFieldKV{102u, fieldLives};
        outCount = 2u;
        return Result<void>::Success();
    }
    Result<void> ImportState(Span<const ScriptFieldKV> fields) noexcept override {
        for (size_t i = 0u; i < fields.Size(); ++i) {
            if (fields[i].fieldId == 101u) fieldScore = fields[i].value;
            if (fields[i].fieldId == 102u) fieldLives = fields[i].value;
        }
        return Result<void>::Success();
    }
    Result<void> Reset() noexcept override {
        fieldScore = 10;
        fieldLives = 3;
        return Result<void>::Success();
    }
    uint32_t CurrentVersion() const noexcept override { return version; }
    uint32_t BindingFailureCount() const noexcept override { return bindingFailures; }
    uint64_t BoundTypeGuid() const noexcept override { return UINT64_C(0x54454C454D455452); }
    bool SupportsWorldContext() const noexcept override { return true; }

    Result<void> ResetWorld(IScriptWorldContext& world) noexcept override {
        ScriptSpawnEntityDesc actor{};
        actor.uuid = ScriptEntityUuid{0x4400u, 1u};
        actor.local.x = 160.0f;
        actor.local.y = 120.0f;
        actor.width = 24.0f;
        actor.height = 24.0f;
        return world.QueueSpawnEntity(actor);
    }

    Result<void> StepWorld(IScriptWorldContext& world) noexcept override {
        ++fieldScore;
        const Action act = nextAction;
        nextAction = Action::None;
        switch (act) {
            case Action::None:
                return Result<void>::Success();
            case Action::SwitchTheme:
                return world.StageUiBindText(StringView("__nova_ui"), StringView("theme.switch"), themeTarget);
            case Action::CreateVList:
                return world.StageUiBindText(StringView("__nova_ui"), StringView("vlist.create"),
                                             StringView("tel_inv|320|32|500|2|16"));
            case Action::EnqueueToast:
                return world.StageUiBindText(StringView("__nova_ui"), StringView("toast.enqueue"),
                                             StringView("Telemetry|Live Toast|5.0|normal|tel_toast"));
        }
        return Result<void>::Success();
    }
};

struct ReloadTestContext {
    TelemetryScriptHost* host = nullptr;
    bool failValidate = false;
};

#if defined(NOVA_RUNTIME2D_HAS_UI) && (NOVA_RUNTIME2D_HAS_UI == 1)
Result<void> ConfigureTelemetryHud(ui::UiWindowStack& stack) noexcept {
    Result<void> r = stack.SetModelText(StringView("theme"), StringView("color_panel_bg"), StringView("#161b26ff"));
    if (r.IsOk()) {
        r = stack.SetModelFloat32(StringView("theme"), StringView("spacing_panel"), 12.0f);
    }
    if (r.IsOk()) {
        r = stack.SetModelFloat32(StringView("theme"), StringView("font_scale_title"), 1.0f);
    }
    return r;
}

Result<void> MountTelemetryThemes(void*, Runtime2DApp& app) noexcept {
    return MountRuntimeUiThemeConfigJson(
        app, StringView("{\"name\":\"telemetry_demo\",\"ui\":{\"defaultTheme\":\"nova-dark\"}}"));
}
#endif

} // namespace

int main() {
    HeapAllocator heap;
    AllocatorContext alloc = heap.Context();

    {
        rhi::DeviceDesc ddesc{};
        ddesc.backend = rhi::BackendType::Null;
        ddesc.uploadRingBytes = 4u * 1024u * 1024u;
        auto devRes = rhi::NullDevice::Create(alloc, ddesc);
        CHECK(devRes.IsOk());
        if (devRes.IsErr()) {
            return 1;
        }
        auto& dev = *devRes.Value();

        std::atomic<uint64_t> clockNs{1000000u};
        TelemetryScriptHost host{};
        Runtime2DApp app;
        diag::TelemetryCollector collector;

        ProjectConfig cfg{};
        cfg.allocator = alloc;
        cfg.device = &dev;
        cfg.scriptHost = &host;
        cfg.gameId = StringView("runtime_telemetry_w4");
        cfg.buildId = StringView("nova-w4-rt-telemetry");
        cfg.sessionId = UINT64_C(0x4400000000000001);
        cfg.requireExplicitSessionIdentity = true;
        cfg.initialSceneName = StringView("stage_01");
        cfg.initialLocale = StringView("en-US");
        cfg.width = 640u;
        cfg.height = 384u;
        cfg.headless = false;
        cfg.workerThreadCount = 0u;
        cfg.simulationMode = SimulationMode::ScriptDriven;
        cfg.simulationModeExplicit = true;
        cfg.driverPolicy = DriverSelectionPolicy::ExplicitRequired;
        cfg.inputMappingPolicy = RuntimeInputMappingPolicy::ExplicitNoBindings;
        cfg.monotonicClockContext = &clockNs;
        cfg.monotonicClockNs = [](void* p) noexcept -> uint64_t {
            return static_cast<std::atomic<uint64_t>*>(p)->fetch_add(250000u, std::memory_order_relaxed);
        };
#if defined(NOVA_RUNTIME2D_HAS_UI) && (NOVA_RUNTIME2D_HAS_UI == 1)
        cfg.enableUi = true;
        cfg.rmlOverrideUtf8 = StringView(kTelemetryHudRml);
        cfg.rcssOverrideUtf8 = StringView(kTelemetryHudRcss);
        cfg.configureHud = &ConfigureTelemetryHud;
#else
        cfg.enableUi = false;
#endif

        // 1. Attach collector before initialization and verify accessor.
        CHECK(app.QueryTelemetryCollector() == nullptr);
        app.AttachTelemetryCollector(&collector);
        CHECK(app.QueryTelemetryCollector() == &collector);
        CHECK(!collector.HasAnySubsystem());

#if defined(NOVA_RUNTIME2D_HAS_UI) && (NOVA_RUNTIME2D_HAS_UI == 1)
        CHECK(app.InitializeWithPackage(cfg, &MountTelemetryThemes, nullptr).IsOk());
#else
        CHECK(app.Initialize(cfg).IsOk());
#endif
        CHECK(app.EnableDevObservation(0u).Code() == ErrorCode::InvalidArgument);
        CHECK(app.InspectDevSceneJson().Code() == ErrorCode::InvalidState);
        CHECK(app.EnableDevObservation(UINT64_C(0x4400BEEF)).IsOk());
        CHECK(app.DevFrameProfiler() != nullptr);

        // External LocalProbe wired via SetTelemetryCollector(&collector).
        probe::LocalProbe externalProbe;
        probe::Config pcfg{};
        pcfg.sessionId = UINT64_C(0x4400000000000002);
        pcfg.bundleDigest = UINT64_C(0x4400CAFE);
        pcfg.profile = probe::BuildProfile::Development;
        pcfg.protocolVersion = 1u;
        pcfg.permissions = probe::kAll;
        pcfg.local = true;
        pcfg.buildId = StringView("nova-w4-external-probe");
        auto openRes = externalProbe.Open(alloc, pcfg, 1337u);
        CHECK(openRes.IsOk());
        if (openRes.IsErr()) {
            app.Shutdown();
            return 1;
        }
        const probe::Session extSession = openRes.Value();
        externalProbe.SetTelemetryCollector(&collector);
        uint64_t reqId = 0u;

        // 2. Step fixed ticks + run worker job pass + load multi-emitter VFX + switch theme + toast + vlist.
        CHECK(app.RunWorkerJobPass(32u).IsOk());
        CHECK(app.LoadVfxEffectJson(StringView(kMultiEmitterVfxJson), 0u).IsOk());

#if defined(NOVA_RUNTIME2D_HAS_UI) && (NOVA_RUNTIME2D_HAS_UI == 1)
        ui::UiToastConfig toastCfg{};
        toastCfg.maxVisible = 3u;
        toastCfg.maxQueued = 8u;
        CHECK(ConfigureRuntimeUiToastQueue(app, toastCfg).IsOk());
        host.nextAction = TelemetryScriptHost::Action::CreateVList;
        CHECK(app.StepFixedTicks(1u).IsOk());
        dev.CompleteAllSubmissions();

        host.nextAction = TelemetryScriptHost::Action::EnqueueToast;
        CHECK(app.StepFixedTicks(1u).IsOk());
        dev.CompleteAllSubmissions();

        CHECK(SwitchRuntimeUiTheme(app, StringView("high_contrast")).IsOk());
#endif
        CHECK(app.AdvanceFrame(1.0 / 30.0).IsOk());
        dev.CompleteAllSubmissions();
        CHECK(app.RenderFrame().IsOk());
        dev.CompleteAllSubmissions();

        // 3. Exercise failing and succeeding StepBoundaryReload for ScriptHotReloadTelemetry.
        ReloadTestContext reloadCtx{&host, true};
        StepBoundaryReloadOps failOps{};
        failOps.context = &reloadCtx;
        failOps.validate = [](void* raw) noexcept -> Result<void> {
            auto* ctx = static_cast<ReloadTestContext*>(raw);
            if (ctx->failValidate) {
                return Result<void>::Failure(
                    Error{ErrorCode::IncompatibleContent, StringView("TelemetryReload"), StringView("validation err")});
            }
            return Result<void>::Success();
        };
        failOps.publish = [](void* raw, uint64_t) noexcept -> Result<void> {
            auto* ctx = static_cast<ReloadTestContext*>(raw);
            ++ctx->host->version;
            return Result<void>::Success();
        };
        failOps.syncScriptFieldsAfterPublish = true;
        CHECK(app.ExecuteStepBoundaryReload(failOps).IsErr());

        reloadCtx.failValidate = false;
        CHECK(app.ExecuteStepBoundaryReload(failOps).IsOk());

        // 4. Verify live TelemetryCollector snapshot values directly (all 5 published subsystems).
        const diag::SubsystemTelemetrySnapshot snap = collector.CaptureSnapshot();
        const RuntimeJobDiagnostics liveJobs = app.QueryJobDiagnostics();
        CHECK(snap.HasJobs() && snap.HasUi() && snap.HasVfx() && snap.HasScripting() && snap.HasMemoryResidency());
        CHECK(snap.sequence > 0u);
        CHECK(snap.jobs.requestedPolicy == liveJobs.configuredPolicy);
        CHECK(snap.jobs.activeWorkers == liveJobs.activeWorkerCount);
        CHECK(snap.jobs.waves == liveJobs.waves && snap.jobs.waves > 0u);
        CHECK(snap.jobs.claimed == liveJobs.claimed && snap.jobs.claimed > 0u);
        CHECK(snap.jobs.returned == liveJobs.returned);
        CHECK(snap.jobs.stolen == liveJobs.stolen);
        CHECK(snap.jobs.queuePeak == liveJobs.queuePeak);

#if defined(NOVA_RUNTIME2D_HAS_UI) && (NOVA_RUNTIME2D_HAS_UI == 1)
        CHECK(StringView(snap.ui.activeThemeId) == StringView("high_contrast"));
        CHECK(snap.ui.textLayoutEpoch >= 1u);
        CHECK(snap.ui.virtualListActiveCount == 1u);
        CHECK(snap.ui.activeToastCount == 1u);
#endif

        CHECK(snap.vfx.activeInstances >= 1u);
        CHECK(snap.vfx.activeCpuGroups >= 2u);

        CHECK(snap.scripting.reloadGeneration == 1u);
        CHECK(snap.scripting.lastReloadDurationUs >= 250u);
        CHECK(snap.scripting.structuredErrorCount == 1u);
        CHECK(snap.scripting.activeAliasCount == 2u);

        CHECK(snap.memoryResidency.totalActiveBytes > 0u);
        CHECK(snap.memoryResidency.globalPeakBytes >= snap.memoryResidency.totalActiveBytes);
        CHECK(snap.memoryResidency.liveAllocCount > 0u);
        uint64_t histSum = 0u;
        for (size_t b = 0u; b < diag::MemoryResidencyTelemetry::kSizeHistogramBuckets; ++b) {
            histSum += snap.memoryResidency.sizeHistogram[b];
        }
        CHECK(histSum > 0u);

        // 4b. Verify TelemetryCollector::ExportJson zero-alloc export, truncation guard, and zero-capacity guard.
        {
            char fullJson[4096]{};
            bool truncated = true;
            const size_t written = collector.ExportJson(fullJson, sizeof(fullJson), &truncated);
            CHECK(written > 0u && written < sizeof(fullJson) && !truncated && fullJson[written] == '\0');
            const StringView exported(fullJson, written);
            CHECK(Contains(exported, "\"jobs\":{"));
            CHECK(Contains(exported, "\"uiTheme\":{"));
            CHECK(Contains(exported, "\"vfx\":{"));
            CHECK(Contains(exported, "\"scripting\":{"));
            CHECK(Contains(exported, "\"memoryResidency\":{"));

            char tinyBuf[17]{};
            tinyBuf[16] = 0x5A;
            bool tinyTrunc = false;
            const size_t tinyWritten = collector.ExportJson(tinyBuf, 16u, &tinyTrunc);
            CHECK(tinyTrunc && tinyWritten < 16u && tinyBuf[tinyWritten] == '\0' && tinyBuf[16] == 0x5A);

            bool zeroTrunc = false;
            CHECK(collector.ExportJson(nullptr, 0u, &zeroTrunc) == 0u);
        }

        // 5. Verify live end-to-end JSON via external ai_probe::LocalProbe::InspectSceneJson().
        auto extJsonRes = externalProbe.InspectSceneJson(
            probe::Request{extSession.sessionId, extSession.worldEpoch, ++reqId});
        CHECK(extJsonRes.IsOk());
        if (extJsonRes.IsOk()) {
            const StringView js = extJsonRes.Value().View();
            CHECK(Contains(js, "\"jobs\":{"));
            CHECK(Contains(js, "\"uiTheme\":{"));
            CHECK(Contains(js, "\"vfx\":{"));
            CHECK(Contains(js, "\"scripting\":{"));
            CHECK(Contains(js, "\"memoryResidency\":{"));

            char expectedClaimed[64]{};
            snprintf(expectedClaimed, sizeof(expectedClaimed), "\"claimed\":\"%" PRIu64 "\"", snap.jobs.claimed);
            CHECK(Contains(js, expectedClaimed));
            CHECK(Contains(js, "\"activeInstances\":1"));
            CHECK(Contains(js, "\"activeCpuGroups\":2"));
            CHECK(Contains(js, "\"reloadGeneration\":\"1\""));
            CHECK(Contains(js, "\"structuredErrorCount\":1"));
            CHECK(Contains(js, "\"activeAliasCount\":2"));
#if defined(NOVA_RUNTIME2D_HAS_UI) && (NOVA_RUNTIME2D_HAS_UI == 1)
            CHECK(Contains(js, "\"activeThemeId\":\"high_contrast\""));
            CHECK(Contains(js, "\"virtualListActiveCount\":1"));
            CHECK(Contains(js, "\"activeToastCount\":1"));
#endif
        }

        // 6. Verify live end-to-end JSON via built-in Runtime2DApp::InspectDevSceneJson().
        auto devJsonRes = app.InspectDevSceneJson();
        CHECK(devJsonRes.IsOk());
        if (devJsonRes.IsOk()) {
            const StringView js = devJsonRes.Value().View();
            CHECK(Contains(js, "\"jobs\":{"));
            CHECK(Contains(js, "\"uiTheme\":{"));
            CHECK(Contains(js, "\"vfx\":{"));
            CHECK(Contains(js, "\"scripting\":{"));
            CHECK(Contains(js, "\"memoryResidency\":{"));
#if defined(NOVA_RUNTIME2D_HAS_UI) && (NOVA_RUNTIME2D_HAS_UI == 1)
            CHECK(Contains(js, "\"activeThemeId\":\"high_contrast\""));
#endif
            CHECK(Contains(js, "\"reloadGeneration\":\"1\""));
        }

        // 6b. Verify second reload + binding failure count propagation into ScriptHotReloadTelemetry.
        host.bindingFailures = 2u;
        CHECK(app.ExecuteStepBoundaryReload(failOps).IsOk());
        const diag::SubsystemTelemetrySnapshot snapAfterReload2 = collector.CaptureSnapshot();
        CHECK(snapAfterReload2.sequence > snap.sequence);
        CHECK(snapAfterReload2.scripting.reloadGeneration == 2u);
        CHECK(snapAfterReload2.scripting.structuredErrorCount == 3u);
        auto devJsonReload2 = app.InspectDevSceneJson();
        CHECK(devJsonReload2.IsOk());
        if (devJsonReload2.IsOk()) {
            const StringView js = devJsonReload2.Value().View();
            CHECK(Contains(js, "\"reloadGeneration\":\"2\""));
            CHECK(Contains(js, "\"structuredErrorCount\":3"));
        }

        // 6c. Verify ClearSubsystem & Reset preserve strictly monotonic sequence and repopulate cleanly.
        const uint64_t seqBeforeClear = collector.Sequence();
        collector.ClearSubsystem(diag::SubsystemTelemetryMask::Vfx);
        CHECK(!collector.HasVfx() && collector.HasJobs() && collector.Sequence() > seqBeforeClear);
        const uint64_t seqBeforeReset = collector.Sequence();
        collector.Reset();
        CHECK(!collector.HasAnySubsystem() && collector.Sequence() == seqBeforeReset);
        CHECK(app.RenderFrame().IsOk());
        dev.CompleteAllSubmissions();
        CHECK(collector.HasJobs() && collector.HasUi() && collector.HasVfx() && collector.HasScripting() &&
              collector.HasMemoryResidency() && collector.Sequence() > seqBeforeReset);

        // 7. Detach collector -> no further updates on stepping/rendering, and built-in probe omits sections.
        const uint64_t seqBeforeDetach = collector.Sequence();
        app.AttachTelemetryCollector(nullptr);
        CHECK(app.QueryTelemetryCollector() == nullptr);
        CHECK(app.AdvanceFrame(1.0 / 30.0).IsOk());
        dev.CompleteAllSubmissions();
        CHECK(collector.Sequence() == seqBeforeDetach);

        auto detachedDevJson = app.InspectDevSceneJson();
        CHECK(detachedDevJson.IsOk());
        if (detachedDevJson.IsOk()) {
            const StringView js = detachedDevJson.Value().View();
            CHECK(!Contains(js, "\"jobs\":") && !Contains(js, "\"uiTheme\":") && !Contains(js, "\"vfx\":") &&
                  !Contains(js, "\"scripting\":") && !Contains(js, "\"memoryResidency\":"));
        }

        // Re-attach and verify sequence resumes advancing cleanly.
        app.AttachTelemetryCollector(&collector);
        CHECK(app.RenderFrame().IsOk());
        dev.CompleteAllSubmissions();
        CHECK(collector.Sequence() > seqBeforeDetach);

        // Disabling dev observation rejects subsequent InspectDevSceneJson cleanly.
        CHECK(externalProbe.Close().IsOk());
        app.DisableDevObservation();
        CHECK(app.InspectDevSceneJson().Code() == ErrorCode::InvalidState);
        app.Shutdown();
        app.Shutdown(); // Idempotent repeated shutdown.
        CHECK(app.DevFrameProfiler() == nullptr);
        devRes.Value().Reset();
    }

    const uint64_t leaks = heap.ActiveCount() + heap.ActiveBytes() + heap.InvalidDeallocationCount() +
                           heap.CrossContextDeallocationCount();
    CHECK(leaks == 0u);
    printf("NOVA_RUNTIME_TELEMETRY_TESTS checks=%d failures=%d leaks=%llu\n", g_checks, g_failures,
           static_cast<unsigned long long>(leaks));
    return (g_failures == 0 && leaks == 0u) ? 0 : 1;
}
