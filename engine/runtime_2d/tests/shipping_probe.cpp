// C22-05 Shipping profile isolation & activeModules verification probe.
// Built under -DNOVA_SHIPPING=ON -DNOVA_DIAG_PROFILE_MODE=SHIPPING:
//   - Confirms Runtime2DApp starts, steps, rejects dev observation (UnsupportedPlatform),
//     shuts down idempotently with liveResources=0, pendingDeferred=0, leaks=0, and emits
//     activeModules JSON showing aiProbeCompiled=false, debugDrawCompiled=false,
//     scopedCpuZoneCompiled=false, shippingProfile=true.

#include <inttypes.h>
#include <stdint.h>
#include <stdio.h>

#include "device/device_base.hpp"
#include "memory/allocator.hpp"
#include "presentation_telemetry.hpp"
#include "runtime_app.hpp"

// Compile-time Shipping isolation & 0-dev-symbol verification (C22-05, DIAG-01).
static_assert(NOVA_DIAG_IS_SHIPPING == 1, "shipping_probe must compile under Shipping profile");
static_assert(NOVA_DIAG_IS_DEBUG == 0);
static_assert(NOVA_DIAG_IS_DEVELOPMENT == 0);
static_assert(NOVA_DIAG_ENABLE_DEBUG_DRAW == 0, "DebugDraw must be compiled out in Shipping");
static_assert(NOVA_DIAG_ENABLE_HEAVY_TRACE == 0, "Heavy trace / TelemetryCollector / FrameProfiler must be compiled out in Shipping");
static_assert(nova::diag::CurrentBuildProfile() == nova::diag::BuildProfile::Shipping);
static_assert(!nova::diag::IsTelemetryModeAllowedInCurrentBuild(nova::diag::TelemetryMode::DevelopmentCorrectness));
static_assert(!nova::diag::IsTelemetryModeAllowedInCurrentBuild(nova::diag::TelemetryMode::DevelopmentCost));
static_assert(nova::diag::IsTelemetryModeAllowedInCurrentBuild(nova::diag::TelemetryMode::Shipping));
static_assert(nova::diag::EffectiveTelemetryMode(nova::diag::TelemetryMode::DevelopmentCorrectness) ==
              nova::diag::TelemetryMode::Shipping);
static_assert(!nova::diag::CapabilitiesForTelemetryMode(nova::diag::TelemetryMode::DevelopmentCorrectness)
                   .allowCommandCapture);
static_assert(!nova::diag::CapabilitiesForTelemetryMode(nova::diag::TelemetryMode::DevelopmentCorrectness)
                   .allowTestReadback);
static_assert(!nova::diag::CapabilitiesForTelemetryMode(nova::diag::TelemetryMode::DevelopmentCorrectness)
                   .allowFaultInjection);
static_assert(!nova::diag::CapabilitiesForTelemetryMode(nova::diag::TelemetryMode::DevelopmentCorrectness)
                   .allowHeavyTrace);

namespace {

using namespace nova;
using namespace nova::rhi;
using namespace nova::runtime2d;

// C++20 concept guards proving dev-only APIs and test-fault hooks are completely absent in Shipping.
template <typename T>
concept HasDevFrameProfiler = requires(T& a) { a.DevFrameProfiler(); };
template <typename T>
concept HasAttachTelemetryCollector = requires(T& a) { a.AttachTelemetryCollector(nullptr); };
template <typename T>
concept HasQueryTelemetryCollector = requires(T& a) { a.QueryTelemetryCollector(); };
template <typename T>
concept HasInspectDevSceneJson = requires(T& a) { a.InspectDevSceneJson(); };
template <typename T>
concept HasQueryPresentedRawInputSequence = requires(T& a, uint64_t& out) { a.QueryPresentedRawInputSequence(out); };
template <typename T>
concept HasSetRenderGraphFaultModeForTest = requires(T& a) { a.SetRenderGraphFaultModeForTest(RenderGraphFaultMode::None); };
template <typename T>
concept HasSetExtractFaultForTest = requires(T& a) { a.SetExtractFaultForTest(true); };
template <typename T>
concept HasSetOffscreenPublishOrdinalFaultForTest = requires(T& a) { a.SetOffscreenPublishOrdinalFaultForTest(0u); };
template <typename T>
concept HasSetVfxRebuildFaultForTest = requires(T& a) { a.SetVfxRebuildFaultForTest(true); };
template <typename T>
concept HasSetDevObservationFaultForTest = requires(T& a) { a.SetDevObservationFaultForTest(DevObservationFaultMode::None); };
template <typename T>
concept HasSetHudLastFieldFaultForTest = requires(T& a) { a.SetHudLastFieldFaultForTest(true); };
template <typename T>
concept HasSetActiveVfxPositionForTest = requires(T& a) { a.SetActiveVfxPositionForTest(0.0f, 0.0f); };
template <typename T>
concept HasInspectVfxOutputTexture = requires(T& a) { a.InspectVfxOutputTexture(0u, 0u); };

static_assert(!HasDevFrameProfiler<Runtime2DApp>, "DevFrameProfiler leaked into Shipping");
static_assert(!HasAttachTelemetryCollector<Runtime2DApp>, "AttachTelemetryCollector leaked into Shipping");
static_assert(!HasQueryTelemetryCollector<Runtime2DApp>, "QueryTelemetryCollector leaked into Shipping");
static_assert(!HasInspectDevSceneJson<Runtime2DApp>, "InspectDevSceneJson leaked into Shipping");
static_assert(!HasQueryPresentedRawInputSequence<Runtime2DApp>, "QueryPresentedRawInputSequence leaked into Shipping");
static_assert(!HasSetRenderGraphFaultModeForTest<Runtime2DApp>, "SetRenderGraphFaultModeForTest leaked into Shipping");
static_assert(!HasSetExtractFaultForTest<Runtime2DApp>, "SetExtractFaultForTest leaked into Shipping");
static_assert(!HasSetOffscreenPublishOrdinalFaultForTest<Runtime2DApp>,
              "SetOffscreenPublishOrdinalFaultForTest leaked into Shipping");
static_assert(!HasSetVfxRebuildFaultForTest<Runtime2DApp>, "SetVfxRebuildFaultForTest leaked into Shipping");
static_assert(!HasSetDevObservationFaultForTest<Runtime2DApp>, "SetDevObservationFaultForTest leaked into Shipping");
static_assert(!HasSetHudLastFieldFaultForTest<Runtime2DApp>, "SetHudLastFieldFaultForTest leaked into Shipping");
static_assert(!HasSetActiveVfxPositionForTest<Runtime2DApp>, "SetActiveVfxPositionForTest leaked into Shipping");
static_assert(!HasInspectVfxOutputTexture<Runtime2DApp>, "InspectVfxOutputTexture leaked into Shipping");

struct ShippingAssertCapture {
    uint32_t eventCount = 0u;
    bool allRedacted = true;
};

diag::AssertAction CaptureShippingAssert(void* userData, const diag::AssertEvent& event) noexcept {
    auto* cap = static_cast<ShippingAssertCapture*>(userData);
    ++cap->eventCount;
    if (!event.redacted || event.expression != nullptr || event.file != nullptr || event.line != 0u ||
        event.message != nullptr) {
        cap->allRedacted = false;
    }
    return diag::AssertAction::Continue;
}

bool VerifyShippingMacroStrippingAndRedaction() noexcept {
    // All dev-only macros must expand to true no-ops with zero argument evaluation.
    int strippedSideEffects = 0;
    NOVA_DEBUG_ASSERT((++strippedSideEffects, false), "must_not_evaluate_in_shipping");
    NOVA_DEBUG_DRAW(++strippedSideEffects);
    NOVA_DEBUG_DRAW_BEGIN_FRAME(++strippedSideEffects, 1u, 0.016f);
    NOVA_DEBUG_DRAW_END_FRAME(++strippedSideEffects);
    NOVA_DEBUG_DRAW_LINE_2D(++strippedSideEffects, Vec2{}, Vec2{}, diag::ColorRGBA8{}, 0, 0u, 0u, 0.0f);
    NOVA_PROFILE_FRAME(++strippedSideEffects, 1u, 16.0);
    NOVA_PROFILE_SCOPE(++strippedSideEffects, "ship_noop", 1u, 0u, nullptr, nullptr);
    NOVA_TELEMETRY_UPDATE_JOBS(++strippedSideEffects, 0);
    NOVA_TELEMETRY_UPDATE_UI(++strippedSideEffects, 0);
    NOVA_TELEMETRY_UPDATE_VFX(++strippedSideEffects, 0);
    NOVA_TELEMETRY_UPDATE_SCRIPTING(++strippedSideEffects, 0);
    NOVA_TELEMETRY_UPDATE_MEMORY_RESIDENCY(++strippedSideEffects, 0);
    NOVA_TELEMETRY_UPDATE_FRAME_TIMING(++strippedSideEffects, 0);
    NOVA_TELEMETRY_UPDATE_RENDER_BATCH_SHADER(++strippedSideEffects, 0);

    // NOVA_VERIFY preserves expression side effects while redacting file/line/expr/msg;
    // NOVA_ASSERT also redacts all source strings in Shipping.
    ShippingAssertCapture cap{};
    diag::ResetAssertStats();
    diag::SetAssertHandler(&CaptureShippingAssert, &cap);

    int verifySideEffects = 0;
    const ErrorCode verifyRes =
        NOVA_VERIFY((++verifySideEffects, false), ErrorCode::InvalidArgument, "redacted_verify_msg");
    NOVA_ASSERT(false, "redacted_assert_msg");

    diag::SetAssertHandler(nullptr, nullptr);
    diag::ResetAssertStats();

    return strippedSideEffects == 0 && verifySideEffects == 1 && verifyRes == ErrorCode::InvalidArgument &&
           cap.eventCount == 2u && cap.allRedacted;
}

class ShippingProbeDevice final : public DeviceBase {
public:
    ShippingProbeDevice(AllocatorContext alloc, const DeviceDesc& desc) noexcept
        : DeviceBase(alloc, MakeCaps(), desc) {}

    [[nodiscard]] Result<SubmissionToken> Submit(const CommandBuffer& commandBuffer) override {
        Result<SubmissionToken> res = DeviceBase::Submit(commandBuffer);
        if (res.IsOk()) {
            SetCompletedSubmissionValue(res.Value().value);
            CollectGarbage();
        }
        return res;
    }

    [[nodiscard]] uint64_t TotalLiveResources() const noexcept {
        return static_cast<uint64_t>(LiveBufferCount() + LiveTextureCount() + LiveTextureViewCount() +
                                     LiveSamplerCount() + LiveShaderCount() + LiveBindGroupLayoutCount() +
                                     LiveBindGroupCount() + LivePipelineLayoutCount() +
                                     LiveRenderPipelineCount() + LiveFenceCount() + LiveSwapchainCount());
    }

private:
    static DeviceCaps MakeCaps() noexcept {
        DeviceCaps c{};
        c.backend = BackendType::Null;
        c.tier = DeviceTier::Tier0;
        c.limits.maxTextureDimension2D = 4096u;
        c.limits.maxBindGroups = 4u;
        c.limits.maxBindingsPerBindGroup = 16u;
        c.limits.maxSampledTexturesPerShaderStage = 16u;
        c.limits.maxColorAttachments = 4u;
        c.limits.maxVertexAttributes = 16u;
        c.limits.maxVertexBuffers = 8u;
        c.limits.maxBufferSize = 64u * 1024u * 1024u;
        c.limits.maxUniformBufferBindingSize = 65536u;
        c.limits.minUniformBufferOffsetAlignment = 256u;
        return c;
    }
};

class ShippingProbeSim final : public IGameSimulation {
public:
    Result<void> OnReset(WorldSnapshotData& state, uint32_t levelId, StringView sceneName) noexcept override {
        state.levelId = levelId == 0u ? 1u : levelId;
        const size_t n = sceneName.Size() < sizeof(state.sceneName) - 1u ? sceneName.Size() : sizeof(state.sceneName) - 1u;
        for (size_t i = 0u; i < n; ++i) {
            state.sceneName[i] = sceneName.Data()[i];
        }
        state.sceneName[n] = '\0';
        state.simTick = 0u;
        state.score = 0;
        state.actorCount = 1u;
        state.actors[0] = ActorState2D{};
        state.actors[0].uuidHigh = 0x5110u;
        state.actors[0].uuidLow = 1u;
        state.actors[0].x = 120.0f;
        state.actors[0].y = 120.0f;
        state.actors[0].width = 24.0f;
        state.actors[0].height = 24.0f;
        state.actors[0].active = true;
        return Result<void>::Success();
    }

    Result<void> OnFixedTick(WorldSnapshotData& state, const SimulationInput&,
                             const ScriptTickOutput*) noexcept override {
        state.score += 1;
        return Result<void>::Success();
    }
};

const char* BoolStr(bool v) noexcept { return v ? "true" : "false"; }

} // namespace

int main() {
    HeapAllocator heap;
    AllocatorContext alloc = heap.Context();
    uint64_t liveResources = 999u;
    size_t pendingDeferred = 999u;
    bool ok = false;

    {
        DeviceDesc ddesc{};
        Unique<ShippingProbeDevice> dev = MakeUnique<ShippingProbeDevice>(alloc, alloc, ddesc);
        ShippingProbeSim sim;
        Runtime2DApp app;

        Runtime2DConfig cfg{};
        cfg.allocator = alloc;
        cfg.device = dev.Get();
        cfg.simulation = &sim;
        cfg.gameId = StringView("shipping_probe");
        cfg.driverPolicy = DriverSelectionPolicy::ExplicitRequired;
        cfg.simulationMode = SimulationMode::CustomSimulation;
        cfg.simulationModeExplicit = true;
        cfg.buildId = StringView("r2d-shipping-c22-05");
        cfg.sessionId = UINT64_C(0x5500000000000001);
        cfg.requireExplicitSessionIdentity = true;
        cfg.enableUi = true;
        cfg.headless = false;

        Result<void> initRes = (dev && dev->IsInitialized())
                                   ? app.Initialize(cfg)
                                   : Result<void>::Failure(Error{ErrorCode::OutOfMemory, StringView("ShippingProbe"),
                                                                 StringView("probe device init failed")});
        Result<void> stepRes = initRes.IsOk() ? app.StepFixedTicks(2u) : initRes;
        Result<void> renRes = stepRes.IsOk() ? app.RenderFrame() : stepRes;

        const ActiveModulesReport mods = app.QueryActiveModules();
        const Result<void> obsEnable = app.EnableDevObservation(UINT64_C(0xC2205));
        const Result<DevObservationTicket> obsBegin = app.BeginDevGpuObservation(640u);
        const Result<DevObservationFrameSummary> obsComplete = app.CompleteDevGpuObservation(DevObservationTicket{});
        const Result<void> obsReset = app.ResetDevObservation(1u);
        app.DisableDevObservation();
        const DevObservationStats obsStats = app.QueryDevObservationStats();
        const RuntimeSnapshot snap = app.Snapshot();
        const bool shippingMacrosOk = VerifyShippingMacroStrippingAndRedaction();

        app.Shutdown();
        app.Shutdown(); // Idempotent repeated shutdown.

        if (dev) {
            liveResources = dev->TotalLiveResources();
            pendingDeferred = dev->PendingDeferredCount();
            dev.Reset();
        }

        ok = initRes.IsOk() && stepRes.IsOk() && renRes.IsOk() && snap.simTick == 2u && snap.score == 2 &&
             shippingMacrosOk && mods.shippingProfile && (mods.buildProfile == 2u) && !mods.aiProbeCompiled &&
             !mods.aiProbeActive && !mods.debugDrawCompiled && !mods.scopedCpuZoneCompiled && mods.foundation &&
             mods.memoryAccounting && mods.jobSystem && mods.kernel && mods.palHostServices && mods.palAsyncReadQueue &&
             mods.sceneWorld && mods.rhiDevice && mods.shaderLibrary && mods.renderGraph && mods.renderer2D &&
             mods.camera2D && mods.assetManager && mods.localization && mods.inputSystem && mods.vfxSystem &&
             mods.diagnostics && obsEnable.Code() == ErrorCode::UnsupportedPlatform &&
             obsBegin.Code() == ErrorCode::UnsupportedPlatform &&
             obsComplete.Code() == ErrorCode::UnsupportedPlatform &&
             obsReset.Code() == ErrorCode::UnsupportedPlatform && !obsStats.compiled && !obsStats.active &&
             obsStats.inFlightCaptures == 0u && obsStats.completedCaptures == 0u && obsStats.canceledCaptures == 0u &&
             obsStats.failedCaptures == 0u && obsStats.staleCallbacksRejected == 0u &&
             obsStats.peakObservationBytes == 0u && liveResources == 0u && pendingDeferred == 0u;

        printf("SHIPPING_ACTIVE_MODULES={\"buildProfile\":\"Shipping\",\"shippingProfile\":%s,"
               "\"aiProbeCompiled\":%s,\"aiProbeActive\":%s,\"debugDrawCompiled\":%s,"
               "\"scopedCpuZoneCompiled\":%s,\"uiSystem\":%s,\"uiWindowStack\":%s,"
               "\"rhiDevice\":%s,\"renderGraph\":%s,\"renderer2D\":%s,\"shaderLibrary\":%s,"
               "\"assetManager\":%s,\"palAsyncReadQueue\":%s,\"vfxSystem\":%s,"
               "\"liveResources\":%llu,\"pendingDeferred\":%zu}\n",
               BoolStr(mods.shippingProfile), BoolStr(mods.aiProbeCompiled), BoolStr(mods.aiProbeActive),
               BoolStr(mods.debugDrawCompiled), BoolStr(mods.scopedCpuZoneCompiled), BoolStr(mods.uiSystem),
               BoolStr(mods.uiWindowStack), BoolStr(mods.rhiDevice), BoolStr(mods.renderGraph),
               BoolStr(mods.renderer2D), BoolStr(mods.shaderLibrary), BoolStr(mods.assetManager),
               BoolStr(mods.palAsyncReadQueue), BoolStr(mods.vfxSystem),
               static_cast<unsigned long long>(liveResources), pendingDeferred);
    }

    const uint64_t leaks = heap.ActiveCount() + heap.ActiveBytes() + heap.InvalidDeallocationCount() +
                           heap.CrossContextDeallocationCount();
    ok = ok && (leaks == 0u);
    printf("%s: shipping_probe liveResources=%llu pendingDeferred=%zu leaks=%llu\n",
           ok ? "PASS" : "FAIL", static_cast<unsigned long long>(liveResources), pendingDeferred,
           static_cast<unsigned long long>(leaks));
    return ok ? 0 : 1;
}
