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
#include "runtime_app.hpp"

namespace {

using namespace nova;
using namespace nova::rhi;
using namespace nova::runtime2d;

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
        const DevObservationStats obsStats = app.QueryDevObservationStats();
        const RuntimeSnapshot snap = app.Snapshot();

        app.Shutdown();
        app.Shutdown(); // Idempotent repeated shutdown.

        if (dev) {
            liveResources = dev->TotalLiveResources();
            pendingDeferred = dev->PendingDeferredCount();
            dev.Reset();
        }

        ok = initRes.IsOk() && stepRes.IsOk() && renRes.IsOk() && snap.simTick == 2u && snap.score == 2 &&
             mods.shippingProfile && (mods.buildProfile == 2u) && !mods.aiProbeCompiled && !mods.aiProbeActive &&
             !mods.debugDrawCompiled && !mods.scopedCpuZoneCompiled && mods.foundation && mods.memoryAccounting &&
             mods.jobSystem && mods.kernel && mods.palHostServices && mods.palAsyncReadQueue && mods.sceneWorld &&
             mods.rhiDevice && mods.shaderLibrary && mods.renderGraph && mods.renderer2D && mods.camera2D &&
             mods.assetManager && mods.localization && mods.inputSystem && mods.vfxSystem && mods.diagnostics &&
             obsEnable.Code() == ErrorCode::UnsupportedPlatform && obsBegin.Code() == ErrorCode::UnsupportedPlatform &&
             !obsStats.compiled && !obsStats.active && liveResources == 0u && pendingDeferred == 0u;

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

    const uint64_t leaks = heap.ActiveCount();
    ok = ok && (leaks == 0u);
    printf("%s: shipping_probe liveResources=%llu pendingDeferred=%zu leaks=%llu\n",
           ok ? "PASS" : "FAIL", static_cast<unsigned long long>(liveResources), pendingDeferred,
           static_cast<unsigned long long>(leaks));
    return ok ? 0 : 1;
}
