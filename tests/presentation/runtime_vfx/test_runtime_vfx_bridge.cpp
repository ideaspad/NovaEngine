#include <math.h>
#include <stdio.h>
#include <string.h>
#include <utility>

#include "backends/null/null_device.hpp"
#include "batcher2d.hpp"
#include "data/nef1_compiler.hpp"
#include "graphics2d.hpp"
#include "memory/allocator.hpp"
#include "presentation/vfx/live_vfx_multi_node.hpp"
#include "renderer_2d.hpp"
#include "vfx_canvas_output.hpp"
#include "vfx_cpu_runtime.hpp"
#include "vfx_system.hpp"

namespace nova::runtime2d {
[[nodiscard]] Result<void> EvaluateRuntimeNef1PlanTransaction(const vfx::Nef1Plan& plan, vfx::Nef1SimMode requestedMode,
                                                              const vfx::VfxInjectedCapabilities& caps,
                                                              vfx::VfxPlanTransactionReport& outReport) noexcept;
[[nodiscard]] Result<void> StageRuntimeVfxOverrideTransaction(VfxRuntimeOverrideTable& table, vfx::VfxSystem& system,
                                                              vfx::EffectInstanceHandle handle,
                                                              const VfxRuntimeParamOverride& overrideParams) noexcept;
[[nodiscard]] Result<uint32_t> CommitRuntimeVfxOverrideStepTransaction(
    VfxRuntimeOverrideTable& table, vfx::VfxSystem& system, vfx::EffectInstanceHandle handle, uint64_t targetTick,
    uint32_t simSteps, float fixedDt, Span<const vfx::FixedStepBurst> bursts = {}) noexcept;
void RollbackRuntimeVfxOverrideTransaction(VfxRuntimeOverrideTable& table, vfx::VfxSystem& system) noexcept;
[[nodiscard]] Result<void> RetireRuntimeVfxInstanceTransaction(VfxRuntimeOverrideTable& table,
                                                               VfxOutputResourceSet& outputSet, vfx::VfxSystem& system,
                                                               vfx::EffectInstanceHandle handle) noexcept;
[[nodiscard]] Result<void> StageRuntimeVfxCpuOverrideTransaction(VfxRuntimeOverrideTable& table,
                                                                 vfx::VfxCpuEffectInstance& cpuInstance,
                                                                 const VfxRuntimeParamOverride& overrideParams) noexcept;
[[nodiscard]] Result<uint32_t> CommitRuntimeVfxCpuOverrideTransaction(
    VfxRuntimeOverrideTable& table, vfx::VfxCpuEffectInstance& cpuInstance) noexcept;
void RollbackRuntimeVfxCpuOverrideTransaction(VfxRuntimeOverrideTable& table,
                                              vfx::VfxCpuEffectInstance& cpuInstance) noexcept;
} // namespace nova::runtime2d

namespace {
using namespace nova;
using namespace nova::runtime2d;
using namespace nova::rhi;

#define REQUIRE(expr)                                                     \
    do {                                                                  \
        if (!(expr)) {                                                    \
            printf("FAIL %d: %s\n", __LINE__, #expr);                     \
            return false;                                                 \
        }                                                                 \
    } while (0)

#define OK(expr)                                                                             \
    do {                                                                                     \
        auto res_ = (expr);                                                                  \
        if (res_.IsErr()) {                                                                  \
            printf("FAIL %d: %s (code=%u msg=%.*s)\n", __LINE__, #expr,                      \
                   static_cast<unsigned>(res_.Code()),                                       \
                   static_cast<int>(res_.GetError().message.Size()),                         \
                   res_.GetError().message.Data() ? res_.GetError().message.Data() : "");    \
            return false;                                                                    \
        }                                                                                    \
    } while (0)

// Null device with Compute + StorageBuffer features enabled for deterministic bridge contract tests.
class BridgeTestDevice final : public DeviceBase {
public:
    BridgeTestDevice(AllocatorContext allocator, const DeviceDesc& desc) noexcept
        : DeviceBase(allocator, MakeCaps(), desc) {}

private:
    static DeviceCaps MakeCaps() noexcept {
        DeviceCaps caps = NullDevice::NullCaps();
        caps.features = caps.features | Feature::Compute | Feature::StorageBuffer;
        return caps;
    }
};

// Mock GPU live-image backend creating real RHI render targets on prepare and destroying them on retire.
struct MockLiveGpuBackend {
    struct LeaseSlot {
        uint64_t leaseKey = 0u;
        uint32_t playGeneration = 0u;
        uint64_t deviceGeneration = 0u;
        uint32_t textureSide = 0u;
        TextureHandle texture{};
        Unique<Renderer2D> donorRenderer;
        uint32_t dispatchCount = 0u;
    };

    AllocatorContext allocator{};
    IDevice* device = nullptr;
    LeaseSlot slots[8]{};
    uint32_t prepares = 0u;
    uint32_t dispatches = 0u;
    uint32_t retires = 0u;
    uint32_t invalidCalls = 0u;
    uint32_t liveTextures = 0u;

    LeaseSlot* Find(uint64_t key, uint32_t playGen) noexcept {
        for (auto& s : slots) {
            if (s.leaseKey == key && s.playGeneration == playGen) {
                return &s;
            }
        }
        return nullptr;
    }

    LiveVfxBackend Bind() noexcept {
        LiveVfxBackend b{};
        b.context = this;
        b.supportsTimedTrail = true;
        b.prepare = [](void* ctx, const LiveVfxDispatch& req) noexcept -> Result<void> {
            auto& self = *static_cast<MockLiveGpuBackend*>(ctx);
            ++self.prepares;
            if (self.device == nullptr || !self.allocator.IsValid() || req.instanceId == 0u ||
                req.textureSide == 0u || self.Find(req.instanceId, req.playGeneration) != nullptr) {
                ++self.invalidCalls;
                return Error{ErrorCode::InvalidState, StringView("MockGpu"), StringView("duplicate or bad prepare"), 0u};
            }
            for (auto& s : self.slots) {
                if (s.leaseKey != 0u) continue;
                auto donor = MakeUnique<Renderer2D>(self.allocator);
                if (!donor) {
                    return Error{ErrorCode::OutOfMemory, StringView("MockGpu"), StringView("donor OOM"), 0u};
                }
                Renderer2DConfig rcfg{};
                rcfg.allocator = self.allocator;
                rcfg.device = self.device;
                rcfg.width = req.textureSide;
                rcfg.height = req.textureSide;
                rcfg.createOffscreenTarget = true;
                auto init = donor->Initialize(rcfg);
                if (init.IsErr()) return init;
                render::Graphics2D emptyGfx;
                render::Batcher2D emptyBatcher;
                auto gi = emptyGfx.Initialize(self.allocator, 8u, 16u, 32u);
                if (gi.IsErr()) return gi;
                auto bi = emptyBatcher.Initialize(self.allocator, 8u, 16u, 32u);
                if (bi.IsErr()) return bi;
                emptyGfx.BeginFrame();
                donor->ConfigureGraphics(emptyGfx);
                auto rf = donor->RenderFrame(emptyGfx, emptyBatcher, ColorF{0.0f, 0.0f, 0.0f, 0.0f});
                if (rf.IsErr()) return rf;
                auto wi = self.device->WaitIdle();
                if (wi.IsErr()) return wi;

                s.leaseKey = req.instanceId;
                s.playGeneration = req.playGeneration;
                s.deviceGeneration = req.deviceGeneration;
                s.textureSide = req.textureSide;
                s.texture = donor->ColorTexture();
                s.donorRenderer = std::move(donor);
                s.dispatchCount = 0u;
                ++self.liveTextures;
                return Result<void>::Success();
            }
            return Error{ErrorCode::OutOfCapacity, StringView("MockGpu"), StringView("lease table full"), 0u};
        };
        b.dispatchDraw = [](void* ctx, const LiveVfxDispatch& req) noexcept -> Result<LiveVfxImage> {
            auto& self = *static_cast<MockLiveGpuBackend*>(ctx);
            LeaseSlot* s = self.Find(req.instanceId, req.playGeneration);
            if (s == nullptr || s->deviceGeneration != req.deviceGeneration) {
                ++self.invalidCalls;
                return Error{ErrorCode::StaleLease, StringView("MockGpu"), StringView("stale dispatch"), 0u};
            }
            ++self.dispatches;
            ++s->dispatchCount;
            LiveVfxImage img{};
            img.texture = s->texture;
            img.dispatchCount = 1u;
            img.drawCount = 1u;
            img.instanceId = req.instanceId;
            img.step = req.step;
            img.deviceGeneration = req.deviceGeneration;
            img.playGeneration = req.playGeneration;
            return Result<LiveVfxImage>::Success(img);
        };
        b.retire = [](void* ctx, uint64_t key, uint32_t playGen) noexcept {
            auto& self = *static_cast<MockLiveGpuBackend*>(ctx);
            LeaseSlot* s = self.Find(key, playGen);
            if (s == nullptr || key == 0u) {
                ++self.invalidCalls;
                return;
            }
            if (s->donorRenderer) {
                s->donorRenderer->Shutdown();
                s->donorRenderer.Reset();
                if (self.liveTextures > 0u) --self.liveTextures;
            }
            ++self.retires;
            s->leaseKey = 0u;
            s->playGeneration = 0u;
            s->deviceGeneration = 0u;
            s->textureSide = 0u;
            s->texture = TextureHandle{};
            s->dispatchCount = 0u;
        };
        return b;
    }
};

// Compiles a Schema-2 Effect JSON into a Shared<vfx::Nef1Plan> using the production NEF1 compiler.
bool CookPlan(AllocatorContext allocator, StringView json, bool includeBurstComputeVariant, bool includeAnalyticVariant,
              Shared<vfx::Nef1Plan>& outPlan) noexcept {
    vfx::Nef1CompileRequest req{};
    req.verifyRoundTrip = true;
    vfx::Nef1TargetVariantSpec variants[6]{};
    uint32_t vCount = 0u;

    auto pushVar = [&](uint64_t matGuid, uint8_t outKind, uint8_t pathBit, uint32_t layoutId,
                       vfx::Sha256Digest digest, bool testRefl) noexcept {
        vfx::Nef1TargetVariantSpec sp{};
        sp.materialGuid = matGuid;
        sp.outputKind = outKind;
        sp.pathBit = pathBit;
        sp.layoutId = layoutId;
        sp.variantDigest = digest;
        sp.useTestReflectionDigest = testRefl;
        variants[vCount++] = sp;
    };

    const uint64_t kMatA = UINT64_C(0xAB00000000000101);
    const uint64_t kMatB = UINT64_C(0xAB00000000000102);
    pushVar(kMatA, static_cast<uint8_t>(vfx::Nef1OutputKind::Quad), vfx::Nef1Path_Cpu, 1u, {}, true);
    pushVar(kMatB, static_cast<uint8_t>(vfx::Nef1OutputKind::Quad), vfx::Nef1Path_Cpu, 1u, {}, true);
    pushVar(kMatB, static_cast<uint8_t>(vfx::Nef1OutputKind::Trail), vfx::Nef1Path_Cpu, 3u, {}, true);
    if (includeBurstComputeVariant) {
        pushVar(kMatA, static_cast<uint8_t>(vfx::Nef1OutputKind::Quad), vfx::Nef1Path_Compute, vfx::kNef1BurstLayoutV1,
                vfx::Nef1BurstLayoutDigest(), false);
    }
    if (includeAnalyticVariant) {
        pushVar(kMatA, static_cast<uint8_t>(vfx::Nef1OutputKind::Quad), vfx::Nef1Path_Analytic, 2u, {}, true);
    }
    req.targetVariants = Span<const vfx::Nef1TargetVariantSpec>(variants, vCount);

    vfx::Nef1Diagnostic diag{};
    auto compiled = vfx::CompileEffectSourceToNef1(json, req, allocator, &diag);
    if (compiled.IsErr()) {
        printf("CookPlan failed: code=%u stage=%u field=%.*s msg=%.*s\n", static_cast<unsigned>(compiled.Code()),
               static_cast<unsigned>(diag.stage), static_cast<int>(diag.FieldPathView().Size()),
               diag.FieldPathView().Data() ? diag.FieldPathView().Data() : "",
               static_cast<int>(diag.MessageView().Size()),
               diag.MessageView().Data() ? diag.MessageView().Data() : "");
        return false;
    }
    auto decoded = vfx::ValidateAndReadNef1Envelope(compiled.Value().Nbl1Blob(), allocator,
                                                    &compiled.Value().EnvelopeSha256(), &diag);
    if (decoded.IsErr()) {
        printf("ValidateAndReadNef1Envelope failed: code=%u\n", static_cast<unsigned>(decoded.Code()));
        return false;
    }
    outPlan = MakeShared<vfx::Nef1Plan>(allocator, std::move(decoded.Value()));
    return outPlan.IsValid();
}

// 4-node heterogeneous Schema-2 Effect:
// Node 0: Local Quad (emitterId 10)
// Node 1: World Velocity-Stretched Quad (emitterId 20)
// Node 2: Death-Cascade Child Quad (emitterId 30)
// Node 3: World Trail/Ribbon (emitterId 40)
constexpr const char kMultiNodeEffectJson[] = R"JSON({
  "schema": 2,
  "assetGuid": "ab00000000000001",
  "clock": "visual",
  "stepHz": 60,
  "seed": 424242,
  "mode": "auto",
  "recovery": "continuous",
  "emitters": [
    {
      "emitterId": 10,
      "space": "local",
      "maxParticles": 4,
      "bursts": [{"time": 0, "count": 2}],
      "lifetime": 1.0,
      "size": [16, 16],
      "angularVelocity": 1.0,
      "outputs": [{"kind": "quad", "order": -2, "material": "ab00000000000101", "texture": "ab00000000000201"}]
    },
    {
      "emitterId": 20,
      "space": "world",
      "maxParticles": 4,
      "bursts": [{"time": 0, "count": 2}],
      "lifetime": 0.5,
      "size": [10, 6],
      "velocity": [80, 0],
      "speedLimit": 120,
      "outputs": [{"kind": "quad", "order": -1, "material": "ab00000000000102", "texture": "ab00000000000202"}]
    },
    {
      "emitterId": 30,
      "space": "world",
      "maxParticles": 4,
      "onDeath": {"source": 20, "count": 2, "inheritVelocity": 0.5},
      "lifetime": 0.5,
      "size": [4, 4],
      "velocity": [10, 0],
      "outputs": [{"kind": "quad", "order": 2, "material": "ab00000000000101", "texture": "ab00000000000203"}]
    },
    {
      "emitterId": 40,
      "space": "world",
      "maxParticles": 1,
      "bursts": [{"time": 0, "count": 1}],
      "lifetime": 1.0,
      "velocity": [120, 0],
      "outputs": [{
        "kind": "trail",
        "order": 1,
        "material": "ab00000000000102",
        "texture": "ab00000000000204",
        "history": {"capacity": 32, "spacing": 1, "lifetime": 0.5, "width": 6, "keepTail": true}
      }]
    }
  ]
})JSON";

// Single-node GPU live-burst sub-plan (eligible for ComputeGpu live image OR AnalyticGpu).
constexpr const char kSingleBurstEffectJson[] = R"JSON({
  "schema": 2,
  "assetGuid": "ab00000000000002",
  "clock": "visual",
  "stepHz": 60,
  "seed": 999111,
  "mode": "auto",
  "recovery": "continuous",
  "emitters": [
    {
      "emitterId": 100,
      "space": "world",
      "maxParticles": 4,
      "bursts": [{"time": 0, "count": 2}],
      "lifetime": 0.5,
      "size": [20, 12],
      "velocity": [60, 0],
      "angularVelocity": 0.5,
      "outputs": [{"kind": "quad", "order": 0, "material": "ab00000000000101", "texture": "ab00000000000201"}]
    }
  ]
})JSON";

bool InitTestRenderer(AllocatorContext allocator, IDevice& device, Renderer2D& renderer) noexcept {
    Renderer2DConfig cfg{};
    cfg.allocator = allocator;
    cfg.device = &device;
    cfg.width = 640u;
    cfg.height = 384u;
    cfg.createOffscreenTarget = true;
    return renderer.Initialize(cfg).IsOk();
}

// ============================================================================
// Test 1: Multi-Node Heterogeneous Playback & Honest Execution Telemetry
// ============================================================================
bool TestMultiNodeHeterogeneousPlaybackAndTelemetry(AllocatorContext allocator) noexcept {
    DeviceDesc dd{};
    dd.backend = BackendType::Null;
    dd.uploadRingBytes = 4u * 1024u * 1024u;
    BridgeTestDevice device(allocator, dd);
    REQUIRE(device.IsInitialized());

    Renderer2D renderer;
    REQUIRE(InitTestRenderer(allocator, device, renderer));

    Shared<vfx::Nef1Plan> multiPlan;
    Shared<vfx::Nef1Plan> gpuBurstPlan;
    Shared<vfx::Nef1Plan> analyticPlan;
    REQUIRE(CookPlan(allocator, StringView(kMultiNodeEffectJson), false, false, multiPlan));
    REQUIRE(CookPlan(allocator, StringView(kSingleBurstEffectJson), true, false, gpuBurstPlan));
    REQUIRE(CookPlan(allocator, StringView(kSingleBurstEffectJson), false, true, analyticPlan));

    MockLiveGpuBackend mockGpu{};
    mockGpu.allocator = allocator;
    mockGpu.device = &device;
    const LiveVfxBackend gpuBackend = mockGpu.Bind();

    // Configure Node 1 as velocity-aligned stretched billboard.
    LiveVfxNodeBridgeConfig node1Cfg{};
    node1Cfg.nodeRow = 1u;
    node1Cfg.stretch.mode = VfxQuadAlignmentMode::VelocityStretched;
    node1Cfg.stretch.velocityStretchScale = 0.25f;
    node1Cfg.stretch.lengthScale = 1.0f;
    node1Cfg.stretch.minStretchRatio = 1.0f;
    node1Cfg.stretch.maxStretchRatio = 8.0f;

    LiveVfxMultiNodeStartDesc start{};
    start.plan = multiPlan;
    start.worldKey = 7u;
    start.instanceId = 42u;
    start.playGeneration = 3u;
    start.requestedMode = vfx::Nef1SimMode::Auto;
    start.vfxCaps.deviceCaps = device.GetCaps();
    start.initialSocket = LiveVfxSocketTransform{101u, Vec2(200.0f, 150.0f), 0.0f, Vec2(1.0f, 1.0f), false};
    start.computeEnabled = true;
    start.nodeConfigs = Span<const LiveVfxNodeBridgeConfig>(&node1Cfg, 1u);

    LiveVfxMultiNodeInstance fx;
    OK(fx.Start(allocator, start, gpuBackend, renderer));
    // Attach real cooked GPU live image sub-plan under the SAME (worldKey=7, instanceId=42, playGeneration=3).
    OK(fx.AttachGpuLiveNode(gpuBurstPlan, gpuBackend, renderer, true));
    REQUIRE(mockGpu.prepares == 1u && mockGpu.dispatches == 1u && mockGpu.liveTextures == 1u);

    // Step 4 frames so trail accumulates >= 2 points and particles move.
    OK(fx.AdvanceSteps(4u));
    OK(fx.PrepareFrame(gpuBackend, renderer));
    REQUIRE(mockGpu.dispatches == 2u); // Step 0 initial + Step 4 prepare.

    const VfxInstanceExecutionTelemetry tel = fx.QueryTelemetry(1u);
    REQUIRE(tel.worldKey == 7u && tel.instanceId == 42u && tel.playGeneration == 3u);
    REQUIRE(tel.deviceGeneration == renderer.DeviceGeneration());
    REQUIRE(tel.actualPath == VfxExecutionPath::ComputeGpu);
    REQUIRE(tel.isHybridMultiNode);
    REQUIRE(tel.totalNodeCount == 5u);
    REQUIRE(tel.gpuNodeCount == 1u && tel.cpuNodeCount == 4u && tel.analyticNodeCount == 0u);
    REQUIRE(tel.quadOutputCount >= 2u);
    REQUIRE(tel.stretchedBillboardOutputCount >= 2u);
    REQUIRE(tel.trailOutputCount == 1u);
    REQUIRE(tel.gpuImageOutputCount == 1u);
    REQUIRE(tel.activeEmitterCount >= 4u);
    REQUIRE(tel.trailPointCount >= 2u);
    REQUIRE(tel.committedStep == 4u);
    REQUIRE(!tel.deviceLost);

    // Verify draw into Graphics2D emits ALL 4 output classes under one instance ID.
    render::Graphics2D gfx;
    OK(gfx.Initialize(allocator, 64u, 256u, 512u));
    gfx.BeginFrame();
    renderer.ConfigureGraphics(gfx);
    uint64_t stableOrder = 1000u;
    LiveVfxCameraDrawStats drawStats{};
    LiveVfxCameraView cam0{};
    cam0.viewportId = 1u;
    OK(fx.DrawPreparedForCamera(gfx, renderer, cam0, stableOrder, &drawStats));
    REQUIRE(drawStats.reusedPreparedFrame);
    REQUIRE(drawStats.quadsDrawn >= 2u);
    REQUIRE(drawStats.stretchedQuadsDrawn >= 2u);
    REQUIRE(drawStats.trailsDrawn == 1u);
    REQUIRE(drawStats.gpuImagesDrawn == 1u);
    REQUIRE(drawStats.culledOutputs == 0u);
    REQUIRE(mockGpu.dispatches == 2u); // DrawPreparedForCamera NEVER dispatches GPU!

    fx.Shutdown();
    REQUIRE(mockGpu.retires == 1u && mockGpu.liveTextures == 0u && mockGpu.invalidCalls == 0u);

    // Honest CPU fallback telemetry (Auto + unbound backend).
    LiveVfxMultiNodeStartDesc cpuStart = start;
    cpuStart.instanceId = 43u;
    LiveVfxMultiNodeInstance cpuFx;
    OK(cpuFx.Start(allocator, cpuStart, LiveVfxBackend{}, renderer));
    const VfxInstanceExecutionTelemetry cpuTel = cpuFx.QueryTelemetry();
    REQUIRE(cpuTel.actualPath == VfxExecutionPath::Cpu);
    REQUIRE(!cpuTel.isHybridMultiNode);
    REQUIRE(cpuTel.gpuNodeCount == 0u && cpuTel.cpuNodeCount == 4u);
    REQUIRE(cpuTel.fallbackReason == VfxFallbackReason::BackendUnbound);
    cpuFx.Shutdown();

    // Selection can verify an analytic candidate even though this bridge has no analytic stream submitter.
    LiveVfxMultiNodeStartDesc analyticStart{};
    analyticStart.plan = analyticPlan;
    analyticStart.worldKey = 7u;
    analyticStart.instanceId = 44u;
    analyticStart.playGeneration = 1u;
    analyticStart.requestedMode = vfx::Nef1SimMode::Auto;
    analyticStart.vfxCaps.deviceCaps = device.GetCaps();
    analyticStart.vfxCaps.analyticPathVerified = true;
    analyticStart.vfxCaps.analyticVertexSampling = true;
    analyticStart.vfxCaps.analyticIntVertexAttrib = true;
    analyticStart.vfxCaps.analyticCurveSlotAvailable = true;
    analyticStart.analyticCaps.maxVertexTextureUnits = 1u;
    analyticStart.analyticCaps.supportsIntegerVertexAttributes = true;
    analyticStart.analyticCaps.r32FloatSampleable = true;
    analyticStart.computeEnabled = false;
    const vfx::VfxPlanSelectionResult selected =
        vfx::SelectExecutionPlan(*analyticPlan.Get(), analyticStart.requestedMode, analyticStart.vfxCaps);
    REQUIRE(selected.supported && selected.groupCount == 1u);
    REQUIRE(selected.groups[0].selectedPath == vfx::VfxSelectedPath::AnalyticGpu);
    LiveVfxMultiNodeInstance analyticFx;
    OK(analyticFx.Start(allocator, analyticStart, LiveVfxBackend{}, renderer));
    OK(analyticFx.PrepareFrame(LiveVfxBackend{}, renderer));
    gfx.BeginFrame();
    renderer.ConfigureGraphics(gfx);
    OK(analyticFx.DrawPreparedForCamera(gfx, renderer, cam0, stableOrder, &drawStats));
    REQUIRE(drawStats.analyticStreamsDrawn == 0u && drawStats.gpuImagesDrawn == 0u);
    REQUIRE(drawStats.quadsDrawn == 2u && gfx.Instances().Size() == 2u);
    const VfxInstanceExecutionTelemetry anTel = analyticFx.QueryTelemetry();
    REQUIRE(anTel.actualPath == VfxExecutionPath::Cpu && analyticFx.NodePath(0u) == VfxExecutionPath::Cpu);
    REQUIRE(anTel.analyticNodeCount == 0u && anTel.gpuNodeCount == 0u && anTel.cpuNodeCount == 1u);
    REQUIRE(anTel.aliveParticles == 2u && anTel.gpuDispatchesThisStep == 0u);
    REQUIRE(anTel.fallbackReason == VfxFallbackReason::UnsupportedBackend);
    analyticFx.Shutdown();
    analyticStart.requestedMode = vfx::Nef1SimMode::ForceGpu;
    REQUIRE(analyticFx.Start(allocator, analyticStart, LiveVfxBackend{}, renderer).Code() ==
            ErrorCode::UnsupportedPlatform);
    REQUIRE(!analyticFx.IsInitialized());

    // A valid Compute variant with a bound dispatcher still satisfies ForceGpu.
    REQUIRE(CookPlan(allocator, StringView(kSingleBurstEffectJson), true, true, analyticStart.plan));
    analyticStart.computeEnabled = true;
    const uint32_t dispatchesBefore = mockGpu.dispatches;
    OK(analyticFx.Start(allocator, analyticStart, gpuBackend, renderer));
    OK(analyticFx.PrepareFrame(gpuBackend, renderer));
    gfx.BeginFrame();
    renderer.ConfigureGraphics(gfx);
    OK(analyticFx.DrawPreparedForCamera(gfx, renderer, cam0, stableOrder, &drawStats));
    REQUIRE(mockGpu.dispatches == dispatchesBefore + 1u);
    REQUIRE(drawStats.gpuImagesDrawn == 1u && drawStats.analyticStreamsDrawn == 0u);
    REQUIRE(drawStats.quadsDrawn == 0u && drawStats.stretchedQuadsDrawn == 0u);
    REQUIRE(analyticFx.QueryTelemetry().actualPath == VfxExecutionPath::ComputeGpu);
    REQUIRE(analyticFx.QueryTelemetry().fallbackReason == VfxFallbackReason::None);
    analyticFx.Shutdown();

    // ForceGpu fail-closed rejection: MUST NOT silently fall back to CPU and MUST NOT leak leases.
    LiveVfxMultiNodeStartDesc forceStart = start;
    forceStart.instanceId = 45u;
    forceStart.requestedMode = vfx::Nef1SimMode::ForceGpu;
    LiveVfxMultiNodeInstance forceFx;
    const auto rejected = forceFx.Start(allocator, forceStart, LiveVfxBackend{}, renderer);
    REQUIRE(rejected.Code() == ErrorCode::UnsupportedPlatform);
    REQUIRE(!forceFx.IsInitialized());
    REQUIRE(mockGpu.prepares == mockGpu.retires && mockGpu.liveTextures == 0u);

    renderer.Shutdown();
    puts("PASS TestMultiNodeHeterogeneousPlaybackAndTelemetry");
    return true;
}

// ============================================================================
// Test 2: Transactional Dynamic Runtime Parameter Overrides + Rollback
// ============================================================================
bool TestTransactionalOverridesAndRollback(AllocatorContext allocator) noexcept {
    DeviceDesc dd{};
    dd.backend = BackendType::Null;
    dd.uploadRingBytes = 4u * 1024u * 1024u;
    BridgeTestDevice device(allocator, dd);
    REQUIRE(device.IsInitialized());

    Renderer2D renderer;
    REQUIRE(InitTestRenderer(allocator, device, renderer));

    Shared<vfx::Nef1Plan> multiPlan;
    Shared<vfx::Nef1Plan> gpuBurstPlan;
    REQUIRE(CookPlan(allocator, StringView(kMultiNodeEffectJson), false, false, multiPlan));
    REQUIRE(CookPlan(allocator, StringView(kSingleBurstEffectJson), true, false, gpuBurstPlan));

    MockLiveGpuBackend mockGpu{};
    mockGpu.allocator = allocator;
    mockGpu.device = &device;
    const LiveVfxBackend gpuBackend = mockGpu.Bind();

    LiveVfxNodeBridgeConfig rateNodeCfg{};
    rateNodeCfg.nodeRow = 0u;
    rateNodeCfg.extraSpawnRatePerSec = 60.0f; // 1 particle/step at 60 Hz when emissionRateScale == 1.0
    rateNodeCfg.extraLifetimeSec = 2.0f;
    rateNodeCfg.extraVelocity = Vec2(40.0f, 0.0f);
    rateNodeCfg.extraSize = Vec2(8.0f, 4.0f);
    rateNodeCfg.extraColorRGBA = 0xFFFFFFFFu;

    LiveVfxMultiNodeStartDesc start{};
    start.plan = multiPlan;
    start.worldKey = 11u;
    start.instanceId = 77u;
    start.playGeneration = 5u;
    start.vfxCaps.deviceCaps = device.GetCaps();
    start.initialSocket = LiveVfxSocketTransform{500u, Vec2(100.0f, 100.0f), 0.0f, Vec2(1.0f, 1.0f), false};
    start.nodeConfigs = Span<const LiveVfxNodeBridgeConfig>(&rateNodeCfg, 1u);
    start.dynamicParticleCapacity = 10u; // Bounded cap to verify droppedSpawns honestly!

    LiveVfxMultiNodeInstance fx;
    OK(fx.Start(allocator, start, gpuBackend, renderer));
    OK(fx.AttachGpuLiveNode(gpuBurstPlan, gpuBackend, renderer, false));
    OK(fx.PrepareFrame(gpuBackend, renderer));

    const uint32_t origGen = fx.PlayGeneration();
    const uint64_t origRev = fx.OverrideRevision();
    const uint64_t origFp = fx.PreparedContentFingerprint();

    // 2a. Invalid override arguments fail cleanly without mutating committed or staged state.
    REQUIRE(fx.StageEmissionRateScale(-1.0f).Code() == ErrorCode::InvalidArgument);
    REQUIRE(fx.StageEmissionRateScale(NAN).Code() == ErrorCode::InvalidArgument);
    REQUIRE(fx.StageUniformScale(0.0f).Code() == ErrorCode::InvalidArgument);
    REQUIRE(fx.StageUniformScale(-2.0f).Code() == ErrorCode::InvalidArgument);
    REQUIRE(fx.StageUniformScale(INFINITY).Code() == ErrorCode::InvalidArgument);
    REQUIRE(fx.StageExplicitBurst(0u).Code() == ErrorCode::InvalidArgument);
    REQUIRE(fx.StageExplicitBurst(4u, 99u).Code() == ErrorCode::InvalidArgument);
    REQUIRE(!fx.HasStagedOverrides());
    REQUIRE(fx.OverrideRevision() == origRev);

    // 2b. Stage all 5 dynamic overrides, then ROLLBACK -> zero state mutation, zero lease leak, playGeneration intact!
    OK(fx.StageTint(0x802040FFu));
    OK(fx.StageEmissionRateScale(3.0f));
    OK(fx.StageUniformScale(2.5f));
    OK(fx.StageExplicitBurst(6u, 0u));
    OK(fx.StageSimSpace(VfxSimSpaceOverride::ForceLocal));
    REQUIRE(fx.HasStagedOverrides());
    fx.RollbackOverrides();
    REQUIRE(!fx.HasStagedOverrides());
    REQUIRE(fx.PlayGeneration() == origGen);
    REQUIRE(fx.OverrideRevision() == origRev);
    REQUIRE(fx.CommittedTintRGBA() == 0xFFFFFFFFu);
    REQUIRE(fx.CommittedEmissionRateScale() == 1.0f);
    REQUIRE(fx.CommittedUniformScale() == 1.0f);
    REQUIRE(fx.CommittedSimSpace() == VfxSimSpaceOverride::Authored);
    REQUIRE(fx.PendingExplicitBurstCount() == 0u);
    REQUIRE(fx.PreparedContentFingerprint() == origFp);
    REQUIRE(mockGpu.prepares == 1u && mockGpu.retires == 0u && mockGpu.liveTextures == 1u);

    // 2c. Stage & COMMIT overrides (tint, emissionRateScale=2.0, uniformScale=2.0, explicitBurst=12 -> overflows cap 10!).
    OK(fx.StageTint(0x804080FFu));
    OK(fx.StageEmissionRateScale(2.0f));
    OK(fx.StageUniformScale(2.0f));
    OK(fx.StageExplicitBurst(12u, 0u));
    OK(fx.StageSimSpace(VfxSimSpaceOverride::ForceLocal));
    OK(fx.CommitOverrides());
    REQUIRE(!fx.HasStagedOverrides());
    REQUIRE(fx.PlayGeneration() == origGen); // playGeneration NEVER broken by override commit!
    REQUIRE(fx.OverrideRevision() == origRev + 1u);
    REQUIRE(fx.PendingExplicitBurstCount() == 12u);

    // Step 1 frame: 2 rate particles + 12 explicit burst = 14 requested into capacity 10 -> 10 alive, 4 dropped!
    OK(fx.AdvanceSteps(1u));
    REQUIRE(fx.PendingExplicitBurstCount() == 0u); // Consumed once!
    REQUIRE(fx.DynamicAliveCount() == 10u);
    REQUIRE(fx.DynamicDroppedSpawns() == 4u);
    const VfxInstanceExecutionTelemetry telBurst = fx.QueryTelemetry();
    REQUIRE(telBurst.droppedSpawns >= 4u);

    // Verify emissionRateScale == 0.0 suppresses new rate spawns on next step.
    OK(fx.StageEmissionRateScale(0.0f));
    OK(fx.CommitOverrides());
    const uint64_t droppedBeforeZeroRate = fx.DynamicDroppedSpawns();
    OK(fx.AdvanceSteps(2u));
    REQUIRE(fx.DynamicDroppedSpawns() == droppedBeforeZeroRate);

    // 2d. Verify Local-vs-World simulation space toggle with moving socket!
    OK(fx.PrepareFrame(gpuBackend, renderer));
    const uint64_t localFpA = fx.PreparedContentFingerprint();
    OK(fx.SetSocketTransform(LiveVfxSocketTransform{500u, Vec2(280.0f, 220.0f), 0.5f, Vec2(1.0f, 1.0f), false}));
    OK(fx.PrepareFrame(gpuBackend, renderer));
    const uint64_t localFpB = fx.PreparedContentFingerprint();
    REQUIRE(localFpB != localFpA); // ForceLocal moves particles & GPU image with socket!

    // Toggle to ForceWorld and move socket again: already-emitted world particles stay anchored!
    OK(fx.StageSimSpace(VfxSimSpaceOverride::ForceWorld));
    OK(fx.CommitOverrides());
    OK(fx.PrepareFrame(gpuBackend, renderer));
    const uint64_t worldFpA = fx.PreparedContentFingerprint();
    OK(fx.SetSocketTransform(LiveVfxSocketTransform{500u, Vec2(450.0f, 300.0f), 1.2f, Vec2(1.0f, 1.0f), false}));
    OK(fx.PrepareFrame(gpuBackend, renderer));
    const uint64_t worldFpB = fx.PreparedContentFingerprint();
    REQUIRE(worldFpB == worldFpA); // World-space particles & GPU image stay anchored when socket moves without stepping!

    fx.Shutdown();
    REQUIRE(mockGpu.retires == 1u && mockGpu.liveTextures == 0u && mockGpu.invalidCalls == 0u);

    // 2e. Verify VfxRuntimeOverrideTable + CanvasQuadOutput2D stretched billboard & tint/scale/space + CanvasTrailOutput2D!
    VfxRuntimeOverrideTable ovTable;
    OK(ovTable.Initialize(allocator, 8u));
    VfxRuntimeParamOverride badOv{};
    badOv.instanceId = 1u;
    badOv.playGeneration = 1u;
    badOv.uniformScale = -1.0f;
    REQUIRE(ovTable.StageOverride(badOv).Code() == ErrorCode::InvalidArgument);

    VfxRuntimeParamOverride goodOv{};
    goodOv.instanceId = 1u;
    goodOv.playGeneration = 1u;
    goodOv.emitterIndex = 0u;
    goodOv.tintColorRGBA = 0x804080C0u;
    goodOv.uniformScale = 2.0f;
    goodOv.simSpace = VfxSimSpaceOverride::ForceWorld;
    goodOv.stretch.mode = VfxQuadAlignmentMode::VelocityStretched;
    goodOv.stretch.velocityStretchScale = 0.5f;
    goodOv.stretch.lengthScale = 1.0f;
    goodOv.stretch.minStretchRatio = 1.0f;
    goodOv.stretch.maxStretchRatio = 10.0f;

    OK(ovTable.StageOverride(goodOv));
    OK(ovTable.StageExplicitBurst(1u, 1u, 0u, 5u));
    ovTable.RollbackStaged();
    REQUIRE(ovTable.CommittedCount() == 0u && !ovTable.HasStagedChanges() && ovTable.CommitRevision() == 0u);

    OK(ovTable.StageOverride(goodOv));
    OK(ovTable.StageExplicitBurst(1u, 1u, 0u, 5u));
    auto committed = ovTable.CommitStaged();
    OK(committed);
    REQUIRE(committed.Value() == 1u && ovTable.CommittedCount() == 1u && ovTable.CommitRevision() == 1u);
    REQUIRE(ovTable.ConsumeExplicitBurst(1u, 1u, 0u) == 5u);
    REQUIRE(ovTable.ConsumeExplicitBurst(1u, 1u, 0u) == 0u); // Consumed once!

    vfx::VfxSystem vfxSys;
    OK(vfxSys.Initialize(allocator, device.GetCaps(), 4u));
    CanvasQuadOutput2D quadOut;
    CanvasTrailOutput2D trailOut;
    OK(quadOut.Initialize(allocator, 32u));
    OK(trailOut.Initialize(allocator, 32u));
    OK(vfxSys.RegisterOutput(&quadOut));
    OK(vfxSys.RegisterOutput(&trailOut));

    vfx::EmitterDesc em{};
    em.emitterId = 801u;
    em.simulation.maxParticles = 8u;
    em.simulation.simMode = vfx::SimMode::CpuOnly;
    em.burstCount = 1u;
    em.bursts[0] = vfx::BurstEntry{0.0f, 3u, 1u, 0.1f};
    em.lifetimeMin = em.lifetimeMax = 1.0f;
    em.velocityMin = em.velocityMax = vfx::Vec3(0.0f, 100.0f, 0.0f); // Straight down (+Y) -> rotation == pi/2
    em.initialSizeMin = em.initialSizeMax = Vec2(10.0f, 10.0f);
    em.initialColorRGBA = 0xFFFFFFFFu;
    em.ribbon.enabled = true;
    em.ribbon.maxPoints = 8u;
    em.ribbon.minVertexDistance = 1.0f;
    em.ribbon.widthStart = 6.0f;
    em.ribbon.widthEnd = 6.0f;
    em.outputCount = 2u;
    em.outputs[0].type = vfx::OutputType::CanvasQuad;
    em.outputs[1].type = vfx::OutputType::CanvasTrail;
    auto compEm = vfx::CompileEmitter(em);
    OK(compEm);
    auto h = vfxSys.SpawnEmitter(compEm.Value(), 1u, vfx::Vec3(50.0f, 50.0f, 0.0f));
    OK(h);
    OK(vfxSys.StepFixed(1u, 1.0f / 60.0f));
    OK(vfxSys.SetEffectTransform(h.Value(), vfx::Vec3(80.0f, 50.0f, 0.0f)));
    OK(vfxSys.StepFixed(1u, 1.0f / 60.0f));

    render::Graphics2D gfx;
    OK(gfx.Initialize(allocator, 32u, 128u, 256u));
    gfx.BeginFrame();
    renderer.ConfigureGraphics(gfx);

    VfxCanvasExtractionContext dctx{};
    dctx.graphics = &gfx;
    dctx.fallbackTexture = renderer.ParticleTexture();
    dctx.fallbackSampler = renderer.NearestSampler();
    dctx.fallbackInstancedPipeline = renderer.QuadAlphaPipeline();
    dctx.fallbackMeshPipeline = renderer.MeshAlphaPipeline();
    dctx.enableViewportCulling = false;
    dctx.runtimeOverrides = &ovTable;

    vfx::RenderExtractionContext rctx{};
    rctx.worldKey = 1u;
    rctx.userData = &dctx;
    OK(vfxSys.Extract(rctx));
    REQUIRE(dctx.quadInstancesSubmitted == 3u);
    REQUIRE(dctx.stretchedQuadsSubmitted == 3u);
    REQUIRE(dctx.trailMeshesSubmitted == 1u);
    // Verify stretched quad rotation aligned to +Y velocity (pi/2), stretched sx = 10*2 + 100*0.5 = 70, tinted RGBA!
    REQUIRE(gfx.Instances().Size() == 3u);
    const render::Instance2D& q0 = gfx.Instances()[0];
    REQUIRE(fabsf(q0.sx - 70.0f) < 1e-3f);
    REQUIRE(fabsf(q0.sy - 20.0f) < 1e-3f);
    REQUIRE(fabsf(q0.rotation - 1.5707963f) < 1e-3f);
    REQUIRE(q0.colorRGBA == 0x804080C0u);

    ovTable.RemoveInstance(1u, 1u);
    REQUIRE(ovTable.CommittedCount() == 0u);
    vfxSys.Shutdown();
    renderer.Shutdown();
    puts("PASS TestTransactionalOverridesAndRollback");
    return true;
}

// ============================================================================
// Test 3: Multi-Camera Read-Only Reuse (Zero Extra Dispatches & Per-Camera Culling)
// ============================================================================
bool TestMultiCameraReadOnlyReuse(AllocatorContext allocator) noexcept {
    DeviceDesc dd{};
    dd.backend = BackendType::Null;
    dd.uploadRingBytes = 4u * 1024u * 1024u;
    BridgeTestDevice device(allocator, dd);
    REQUIRE(device.IsInitialized());

    Renderer2D renderer;
    REQUIRE(InitTestRenderer(allocator, device, renderer));

    Shared<vfx::Nef1Plan> multiPlan;
    Shared<vfx::Nef1Plan> gpuBurstPlan;
    REQUIRE(CookPlan(allocator, StringView(kMultiNodeEffectJson), false, false, multiPlan));
    REQUIRE(CookPlan(allocator, StringView(kSingleBurstEffectJson), true, false, gpuBurstPlan));

    MockLiveGpuBackend mockGpu{};
    mockGpu.allocator = allocator;
    mockGpu.device = &device;
    const LiveVfxBackend gpuBackend = mockGpu.Bind();

    LiveVfxNodeBridgeConfig stretchCfg{};
    stretchCfg.nodeRow = 1u;
    stretchCfg.stretch.mode = VfxQuadAlignmentMode::VelocityStretched;
    stretchCfg.stretch.velocityStretchScale = 0.2f;

    LiveVfxMultiNodeStartDesc start{};
    start.plan = multiPlan;
    start.worldKey = 1u;
    start.instanceId = 90u;
    start.playGeneration = 2u;
    start.vfxCaps.deviceCaps = device.GetCaps();
    start.initialSocket = LiveVfxSocketTransform{1u, Vec2(200.0f, 180.0f), 0.0f, Vec2(1.0f, 1.0f), false};
    start.nodeConfigs = Span<const LiveVfxNodeBridgeConfig>(&stretchCfg, 1u);

    LiveVfxMultiNodeInstance fx;
    OK(fx.Start(allocator, start, gpuBackend, renderer));
    OK(fx.AttachGpuLiveNode(gpuBurstPlan, gpuBackend, renderer, false));
    OK(fx.AdvanceSteps(3u));
    OK(fx.PrepareFrame(gpuBackend, renderer));

    const uint32_t dispatchesAfterPrepare = mockGpu.dispatches;
    const uint64_t fpBeforeCameras = fx.PreparedContentFingerprint();

    // 3 independent camera Graphics2D streams reading the SAME const prepared frame.
    render::Graphics2D camGfx[3];
    for (uint32_t c = 0u; c < 3u; ++c) {
        OK(camGfx[c].Initialize(allocator, 64u, 256u, 512u));
        camGfx[c].BeginFrame();
        renderer.ConfigureGraphics(camGfx[c]);
    }

    const LiveVfxMultiNodeInstance& readOnlyFx = fx;
    LiveVfxCameraDrawStats stats[3]{};

    // Camera 0: full unclipped main view
    LiveVfxCameraView v0{};
    v0.viewportId = 1u;
    v0.enableCulling = false;
    uint64_t order0 = 50000u;
    OK(readOnlyFx.DrawPreparedForCamera(camGfx[0], renderer, v0, order0, &stats[0]));

    // Camera 1: clipped view containing the effect around (200, 180)
    LiveVfxCameraView v1{};
    v1.viewportId = 2u;
    v1.enableCulling = true;
    v1.clipRect = vfx::VfxViewportClipRect{true, Vec2(0.0f, 0.0f), Vec2(640.0f, 384.0f)};
    uint64_t order1 = 50000u;
    OK(readOnlyFx.DrawPreparedForCamera(camGfx[1], renderer, v1, order1, &stats[1]));

    // Camera 2: off-screen clipped view far away -> culls ALL outputs without affecting Cam0/Cam1!
    LiveVfxCameraView v2{};
    v2.viewportId = 3u;
    v2.enableCulling = true;
    v2.clipRect = vfx::VfxViewportClipRect{true, Vec2(2000.0f, 2000.0f), Vec2(2200.0f, 2200.0f)};
    uint64_t order2 = 50000u;
    OK(readOnlyFx.DrawPreparedForCamera(camGfx[2], renderer, v2, order2, &stats[2]));

    // Zero additional GPU dispatches across all 3 cameras!
    REQUIRE(mockGpu.dispatches == dispatchesAfterPrepare);
    REQUIRE(fx.PreparedContentFingerprint() == fpBeforeCameras);

    // Cam0 and Cam1 drew identical heterogeneous outputs; Cam2 culled everything cleanly.
    REQUIRE(stats[0].quadsDrawn == stats[1].quadsDrawn && stats[0].quadsDrawn > 0u);
    REQUIRE(stats[0].stretchedQuadsDrawn == stats[1].stretchedQuadsDrawn && stats[0].stretchedQuadsDrawn > 0u);
    REQUIRE(stats[0].trailsDrawn == stats[1].trailsDrawn && stats[0].trailsDrawn == 1u);
    REQUIRE(stats[0].gpuImagesDrawn == stats[1].gpuImagesDrawn && stats[0].gpuImagesDrawn == 1u);
    REQUIRE(camGfx[0].Items().Size() == camGfx[1].Items().Size());

    REQUIRE(stats[2].quadsDrawn == 0u && stats[2].stretchedQuadsDrawn == 0u && stats[2].trailsDrawn == 0u &&
            stats[2].gpuImagesDrawn == 0u);
    REQUIRE(stats[2].culledOutputs > 0u);
    REQUIRE(camGfx[2].Items().Size() == 0u);

    fx.Shutdown();
    REQUIRE(mockGpu.retires == mockGpu.prepares && mockGpu.liveTextures == 0u && mockGpu.invalidCalls == 0u);
    renderer.Shutdown();
    puts("PASS TestMultiCameraReadOnlyReuse");
    return true;
}

// ============================================================================
// Test 4: Zero-Step Redraw Invariance
// ============================================================================
bool TestZeroStepRedrawInvariance(AllocatorContext allocator) noexcept {
    DeviceDesc dd{};
    dd.backend = BackendType::Null;
    dd.uploadRingBytes = 4u * 1024u * 1024u;
    BridgeTestDevice device(allocator, dd);
    REQUIRE(device.IsInitialized());

    Renderer2D renderer;
    REQUIRE(InitTestRenderer(allocator, device, renderer));

    Shared<vfx::Nef1Plan> multiPlan;
    Shared<vfx::Nef1Plan> gpuBurstPlan;
    REQUIRE(CookPlan(allocator, StringView(kMultiNodeEffectJson), false, false, multiPlan));
    REQUIRE(CookPlan(allocator, StringView(kSingleBurstEffectJson), true, false, gpuBurstPlan));

    MockLiveGpuBackend mockGpu{};
    mockGpu.allocator = allocator;
    mockGpu.device = &device;
    const LiveVfxBackend gpuBackend = mockGpu.Bind();

    LiveVfxNodeBridgeConfig rateCfg{};
    rateCfg.nodeRow = 0u;
    rateCfg.extraSpawnRatePerSec = 120.0f;
    rateCfg.extraLifetimeSec = 1.0f;

    LiveVfxMultiNodeStartDesc start{};
    start.plan = multiPlan;
    start.worldKey = 1u;
    start.instanceId = 105u;
    start.playGeneration = 1u;
    start.vfxCaps.deviceCaps = device.GetCaps();
    start.initialSocket = LiveVfxSocketTransform{1u, Vec2(300.0f, 200.0f), 0.0f, Vec2(1.0f, 1.0f), false};
    start.nodeConfigs = Span<const LiveVfxNodeBridgeConfig>(&rateCfg, 1u);

    LiveVfxMultiNodeInstance fx;
    OK(fx.Start(allocator, start, gpuBackend, renderer));
    OK(fx.AttachGpuLiveNode(gpuBurstPlan, gpuBackend, renderer, false));
    OK(fx.AdvanceSteps(2u));
    OK(fx.PrepareFrame(gpuBackend, renderer));

    // Commit an explicit burst, then verify zero-step redraws do NOT consume it or advance anything!
    OK(fx.StageExplicitBurst(4u, 0u));
    OK(fx.CommitOverrides());
    OK(fx.PrepareFrame(gpuBackend, renderer));

    const uint64_t stepBefore = fx.CommittedStep();
    const uint64_t fpBefore = fx.PreparedContentFingerprint();
    const uint32_t dispatchesBefore = mockGpu.dispatches;
    const uint32_t dynamicBefore = fx.DynamicAliveCount();

    render::Graphics2D gfxA, gfxB;
    OK(gfxA.Initialize(allocator, 64u, 256u, 512u));
    OK(gfxB.Initialize(allocator, 64u, 256u, 512u));
    LiveVfxCameraView cam{};
    cam.viewportId = 1u;

    for (uint32_t redraw = 0u; redraw < 4u; ++redraw) {
        auto dtSteps = fx.AdvanceDt(0u);
        OK(dtSteps);
        REQUIRE(dtSteps.Value() == 0u);
        OK(fx.AdvanceSteps(0u));
        OK(fx.PrepareFrame(gpuBackend, renderer));

        REQUIRE(fx.CommittedStep() == stepBefore);
        REQUIRE(fx.PreparedContentFingerprint() == fpBefore);
        REQUIRE(mockGpu.dispatches == dispatchesBefore); // Zero extra GPU dispatches!
        REQUIRE(fx.DynamicAliveCount() == dynamicBefore);
        REQUIRE(fx.PendingExplicitBurstCount() == 4u); // Still pending until real non-zero step!

        render::Graphics2D& g = (redraw == 0u) ? gfxA : gfxB;
        g.BeginFrame();
        renderer.ConfigureGraphics(g);
        uint64_t ord = 100u;
        LiveVfxCameraDrawStats ds{};
        OK(fx.DrawPreparedForCamera(g, renderer, cam, ord, &ds));
        if (redraw > 0u) {
            REQUIRE(gfxA.Items().Size() == gfxB.Items().Size());
            REQUIRE(gfxA.Instances().Size() == gfxB.Instances().Size());
            REQUIRE(gfxA.MeshPayloads().Size() == gfxB.MeshPayloads().Size());
        }
    }

    // Advancing 1 real step now consumes the pending burst and changes the fingerprint.
    OK(fx.AdvanceSteps(1u));
    OK(fx.PrepareFrame(gpuBackend, renderer));
    REQUIRE(fx.CommittedStep() == stepBefore + 1u);
    REQUIRE(fx.PendingExplicitBurstCount() == 0u);
    REQUIRE(fx.DynamicAliveCount() > dynamicBefore);
    REQUIRE(mockGpu.dispatches == dispatchesBefore + 1u);
    REQUIRE(fx.PreparedContentFingerprint() != fpBefore);

    fx.Shutdown();
    REQUIRE(mockGpu.retires == mockGpu.prepares && mockGpu.liveTextures == 0u && mockGpu.invalidCalls == 0u);
    renderer.Shutdown();
    puts("PASS TestZeroStepRedrawInvariance");
    return true;
}

// ============================================================================
// Test 5: Device-Generation Reset Cleanup (Leak-Free Lease Retirement & Rebuild)
// ============================================================================
bool TestDeviceGenerationResetCleanup(AllocatorContext allocator) noexcept {
    DeviceDesc dd{};
    dd.backend = BackendType::Null;
    dd.uploadRingBytes = 4u * 1024u * 1024u;
    BridgeTestDevice device1(allocator, dd);
    BridgeTestDevice device2(allocator, dd);
    REQUIRE(device1.IsInitialized() && device2.IsInitialized());

    Renderer2D renderer;
    REQUIRE(InitTestRenderer(allocator, device1, renderer));
    const uint32_t gen1 = renderer.DeviceGeneration();
    REQUIRE(gen1 == 1u);

    Shared<vfx::Nef1Plan> multiPlan;
    Shared<vfx::Nef1Plan> gpuBurstPlan;
    REQUIRE(CookPlan(allocator, StringView(kMultiNodeEffectJson), false, false, multiPlan));
    REQUIRE(CookPlan(allocator, StringView(kSingleBurstEffectJson), true, false, gpuBurstPlan));

    MockLiveGpuBackend mockGpu1{};
    mockGpu1.allocator = allocator;
    mockGpu1.device = &device1;
    const LiveVfxBackend backend1 = mockGpu1.Bind();

    LiveVfxMultiNodeStartDesc start{};
    start.plan = multiPlan;
    start.worldKey = 3u;
    start.instanceId = 200u;
    start.playGeneration = 9u;
    start.vfxCaps.deviceCaps = device1.GetCaps();
    start.initialSocket = LiveVfxSocketTransform{1u, Vec2(240.0f, 180.0f), 0.0f, Vec2(1.0f, 1.0f), false};

    LiveVfxMultiNodeInstance fx;
    OK(fx.Start(allocator, start, backend1, renderer));
    OK(fx.AttachGpuLiveNode(gpuBurstPlan, backend1, renderer, false));
    OK(fx.AdvanceSteps(2u));
    OK(fx.PrepareFrame(backend1, renderer));
    const uint64_t lease1 = fx.AttachedGpuLeaseKey(0u);
    REQUIRE(lease1 > 0u);
    REQUIRE(mockGpu1.prepares == 1u && mockGpu1.retires == 0u && mockGpu1.liveTextures == 1u);

    // Trigger device loss: old lease MUST retire cleanly and stale draws MUST fail closed.
    fx.MarkDeviceLost();
    REQUIRE(fx.IsDeviceLost());
    REQUIRE(!fx.HasPreparedFrame());
    REQUIRE(mockGpu1.retires == 1u && mockGpu1.liveTextures == 0u && mockGpu1.invalidCalls == 0u);
    REQUIRE(fx.QueryTelemetry().deviceLost);
    REQUIRE(fx.QueryTelemetry().fallbackReason == VfxFallbackReason::DeviceLost);

    render::Graphics2D gfx;
    OK(gfx.Initialize(allocator, 64u, 256u, 512u));
    gfx.BeginFrame();
    renderer.ConfigureGraphics(gfx);
    uint64_t ord = 1u;
    LiveVfxCameraView cam{};
    REQUIRE(fx.DrawPreparedForCamera(gfx, renderer, cam, ord).Code() == ErrorCode::DeviceLost);
    REQUIRE(fx.PrepareFrame(backend1, renderer).Code() == ErrorCode::DeviceLost);

    // Rebind renderer onto device2 (advancing DeviceGeneration from 1 -> 2).
    OK(renderer.RebindDevice(&device2, nullptr));
    const uint32_t gen2 = renderer.DeviceGeneration();
    REQUIRE(gen2 > gen1);

    MockLiveGpuBackend mockGpu2{};
    mockGpu2.allocator = allocator;
    mockGpu2.device = &device2;
    const LiveVfxBackend backend2 = mockGpu2.Bind();

    // Non-increasing generation must be rejected.
    REQUIRE(fx.ResetForDeviceGeneration(gen1, start.vfxCaps, &backend2, &renderer).Code() == ErrorCode::InvalidArgument);

    // Reset to gen2: acquires fresh lease on device2, preserves instanceId & playGeneration, zero double-retire!
    vfx::VfxInjectedCapabilities caps2 = start.vfxCaps;
    caps2.deviceCaps = device2.GetCaps();
    OK(fx.ResetForDeviceGeneration(gen2, caps2, &backend2, &renderer));
    REQUIRE(!fx.IsDeviceLost());
    REQUIRE(fx.InstanceId() == 200u && fx.PlayGeneration() == 9u);
    REQUIRE(fx.DeviceGeneration() == gen2);
    const uint64_t lease2 = fx.AttachedGpuLeaseKey(0u);
    REQUIRE(lease2 > lease1);
    REQUIRE(mockGpu1.retires == 1u && mockGpu1.invalidCalls == 0u);
    REQUIRE(mockGpu2.prepares == 1u && mockGpu2.dispatches == 1u && mockGpu2.liveTextures == 1u);

    gfx.BeginFrame();
    renderer.ConfigureGraphics(gfx);
    LiveVfxCameraDrawStats ds{};
    OK(fx.DrawPreparedForCamera(gfx, renderer, cam, ord, &ds));
    REQUIRE(ds.gpuImagesDrawn == 1u && ds.trailsDrawn == 1u && ds.quadsDrawn > 0u);

    // Clean shutdown retires device2 lease with zero leaks.
    fx.Shutdown();
    REQUIRE(mockGpu2.retires == 1u && mockGpu2.liveTextures == 0u && mockGpu2.invalidCalls == 0u);

    // Also verify VfxOutputResourceSet::ClearBindingsForGeneration & ResetForDeviceGeneration.
    VfxOutputResourceSet resSet;
    OK(resSet.Initialize(allocator, 1u));
    VfxOutputFallbackKeys fb{};
    (void)fb.textureKey.TrySet(StringView("particle"));
    (void)fb.samplerKey.TrySet(StringView("nearest"));
    (void)fb.instancedPipelineKey.TrySet(StringView("quad"));
    (void)fb.meshPipelineKey.TrySet(StringView("mesh"));

    VfxOutputBindingSpec specs[2]{};
    specs[0].instanceGeneration = 10u;
    specs[0].emitterIndex = 0u;
    specs[0].outputIndex = 0u;
    specs[0].baseConfig.type = vfx::OutputType::CanvasQuad;
    specs[1].instanceGeneration = 20u;
    specs[1].emitterIndex = 0u;
    specs[1].outputIndex = 0u;
    specs[1].baseConfig.type = vfx::OutputType::CanvasQuad;

    VfxOutputDeviceResolver resolver{};
    resolver.userData = &renderer;
    resolver.resolveTexture = [](void* ud, StringView, vfx::OutputType) noexcept -> Result<TextureHandle> {
        return Result<TextureHandle>::Success(static_cast<Renderer2D*>(ud)->ParticleTexture());
    };
    resolver.resolveSampler = [](void* ud, StringView, vfx::OutputType) noexcept -> Result<SamplerHandle> {
        return Result<SamplerHandle>::Success(static_cast<Renderer2D*>(ud)->NearestSampler());
    };
    resolver.resolvePipeline = [](void* ud, StringView, vfx::OutputType t) noexcept -> Result<RenderPipelineHandle> {
        auto* r = static_cast<Renderer2D*>(ud);
        return Result<RenderPipelineHandle>::Success(t == vfx::OutputType::CanvasTrail ? r->MeshAlphaPipeline()
                                                                                       : r->QuadAlphaPipeline());
    };

    OK(resSet.StageRebuild(2u, fb, Span<const VfxOutputBindingSpec>(specs, 2u), resolver));
    OK(resSet.CommitRebuildAtFrameBoundary(nullptr));
    REQUIRE(resSet.ActiveBindings().Size() == 2u);
    resSet.ClearBindingsForGeneration(10u);
    REQUIRE(resSet.ActiveBindings().Size() == 1u);
    REQUIRE(resSet.FindBinding(10u, 0u, 0u, vfx::OutputType::CanvasQuad) == nullptr);
    REQUIRE(resSet.FindBinding(20u, 0u, 0u, vfx::OutputType::CanvasQuad) != nullptr);

    resSet.ResetForDeviceGeneration(3u, nullptr);
    REQUIRE(resSet.IsDeviceLost());
    REQUIRE(resSet.ActiveDeviceGeneration() == 3u);
    REQUIRE(resSet.ActiveBindings().Size() == 0u);
    OK(resSet.StageRebuild(4u, fb, Span<const VfxOutputBindingSpec>(specs + 1, 1u), resolver));
    OK(resSet.CommitRebuildAtFrameBoundary(nullptr));
    REQUIRE(!resSet.IsDeviceLost() && resSet.ActiveDeviceGeneration() == 4u && resSet.ActiveBindings().Size() == 1u);

    resSet.Reset();
    renderer.Shutdown();
    puts("PASS TestDeviceGenerationResetCleanup");
    return true;
}

// ============================================================================
// Test 6: VfxSystem Multi-Emitter Overrides, Rollback, Zero-Step & Telemetry
// ============================================================================
bool TestVfxSystemMultiEmitterOverridesRollbackAndTelemetry(AllocatorContext allocator) noexcept {
    DeviceDesc dd{};
    dd.backend = BackendType::Null;
    dd.uploadRingBytes = 4u * 1024u * 1024u;
    BridgeTestDevice device(allocator, dd);
    REQUIRE(device.IsInitialized());

    Renderer2D renderer;
    REQUIRE(InitTestRenderer(allocator, device, renderer));

    vfx::VfxSystem sys;
    OK(sys.Initialize(allocator, device.GetCaps(), 8u));
    sys.SetActiveWorld(7u, true);

    // Build a 2-emitter effect: Emitter 0 (small capacity=4 quad emitter) + Emitter 1 (ribbon trail emitter).
    vfx::EmitterDesc em[2]{};
    em[0].emitterId = 101u;
    em[0].simulation.maxParticles = 4u;
    em[0].simulation.simMode = vfx::SimMode::CpuOnly;
    em[0].simulation.seed = UINT64_C(0x1122334455667788);
    em[0].attributeMask = vfx::Attr_Position | vfx::Attr_Velocity | vfx::Attr_Color | vfx::Attr_Age |
                          vfx::Attr_Lifetime | vfx::Attr_Size;
    em[0].spawnRate = 60.0f; // 1 particle per 1/60s step at rateScale=1
    em[0].lifetimeMin = 1.0f;
    em[0].lifetimeMax = 1.0f;
    em[0].initialSizeMin = Vec2(10.0f, 10.0f);
    em[0].initialSizeMax = Vec2(10.0f, 10.0f);
    em[0].initialColorRGBA = 0xFFFFFFFFu;
    em[0].sizeOverLife.keys[0] = vfx::SizeKey{0.0f, Vec2(10.0f, 10.0f)};
    em[0].sizeOverLife.keys[1] = vfx::SizeKey{1.0f, Vec2(10.0f, 10.0f)};
    em[0].sizeOverLife.keyCount = 2u;
    em[0].outputs[0].type = vfx::OutputType::CanvasQuad;
    em[0].outputCount = 1u;

    em[1].emitterId = 102u;
    em[1].simulation.maxParticles = 8u;
    em[1].simulation.simMode = vfx::SimMode::CpuOnly;
    em[1].simulation.seed = UINT64_C(0x8877665544332211);
    em[1].attributeMask = vfx::Attr_Position | vfx::Attr_Velocity | vfx::Attr_Color | vfx::Attr_Age |
                          vfx::Attr_Lifetime | vfx::Attr_Size;
    em[1].spawnRate = 0.0f;
    em[1].lifetimeMin = 1.0f;
    em[1].lifetimeMax = 1.0f;
    em[1].initialSizeMin = Vec2(6.0f, 6.0f);
    em[1].initialSizeMax = Vec2(6.0f, 6.0f);
    em[1].initialColorRGBA = 0xFFFFFFFFu;
    em[1].ribbon.enabled = true;
    em[1].ribbon.maxPoints = 8u;
    em[1].ribbon.pointLifetime = 1.0f;
    em[1].ribbon.minVertexDistance = 1.0f;
    em[1].ribbon.widthStart = 8.0f;
    em[1].ribbon.widthEnd = 8.0f;
    em[1].ribbon.colorStartRGBA = 0xFFFFFFFFu;
    em[1].ribbon.colorEndRGBA = 0xFFFFFFFFu;
    em[1].outputs[0].type = vfx::OutputType::CanvasTrail;
    em[1].outputCount = 1u;

    vfx::EffectAssetDesc assetDesc{UINT64_C(0x9001), Span<const vfx::EmitterDesc>(em, 2u)};
    auto compiled = vfx::CompileEffectAsset(assetDesc, allocator);
    REQUIRE(compiled.IsOk());

    auto spawned = sys.SpawnEffect(compiled.Value(), 7u, vfx::Vec3(100.0f, 100.0f, 0.0f));
    OK(spawned);
    const vfx::EffectInstanceHandle handle = spawned.Value();

    auto tel0 = sys.QueryInstanceTelemetry(handle);
    OK(tel0);
    REQUIRE(tel0.Value().totalEmitterCount == 2u);
    REQUIRE(tel0.Value().activeEmitterCount == 2u);
    REQUIRE(tel0.Value().cpuEmitterCount == 2u);
    REQUIRE(tel0.Value().gpuEmitterCount == 0u);
    REQUIRE(tel0.Value().actualPath == vfx::ResolvedSimBackend::Cpu);
    REQUIRE(!tel0.Value().isHybridMultiEmitter);
    REQUIRE(tel0.Value().overrideRevision == 0u);

    VfxRuntimeOverrideTable overrideTable;
    OK(overrideTable.Initialize(allocator, 8u));
    VfxOutputResourceSet outputSet;
    OK(outputSet.Initialize(allocator, 1u));

    VfxOutputFallbackKeys fb{};
    (void)fb.textureKey.TrySet(StringView("particle"));
    (void)fb.samplerKey.TrySet(StringView("nearest"));
    (void)fb.instancedPipelineKey.TrySet(StringView("quad"));
    (void)fb.meshPipelineKey.TrySet(StringView("mesh"));
    VfxOutputBindingSpec bindSpecs[2]{};
    bindSpecs[0].instanceGeneration = handle.generation;
    bindSpecs[0].emitterIndex = 0u;
    bindSpecs[0].outputIndex = 0u;
    bindSpecs[0].baseConfig.type = vfx::OutputType::CanvasQuad;
    bindSpecs[1].instanceGeneration = handle.generation;
    bindSpecs[1].emitterIndex = 1u;
    bindSpecs[1].outputIndex = 0u;
    bindSpecs[1].baseConfig.type = vfx::OutputType::CanvasTrail;
    VfxOutputDeviceResolver resolver{};
    resolver.userData = &renderer;
    resolver.resolveTexture = [](void* ud, StringView, vfx::OutputType) noexcept -> Result<TextureHandle> {
        return Result<TextureHandle>::Success(static_cast<Renderer2D*>(ud)->ParticleTexture());
    };
    resolver.resolveSampler = [](void* ud, StringView, vfx::OutputType) noexcept -> Result<SamplerHandle> {
        return Result<SamplerHandle>::Success(static_cast<Renderer2D*>(ud)->NearestSampler());
    };
    resolver.resolvePipeline = [](void* ud, StringView, vfx::OutputType t) noexcept -> Result<RenderPipelineHandle> {
        auto* r = static_cast<Renderer2D*>(ud);
        return Result<RenderPipelineHandle>::Success(t == vfx::OutputType::CanvasTrail ? r->MeshAlphaPipeline()
                                                                                       : r->QuadAlphaPipeline());
    };
    OK(outputSet.StageRebuild(2u, fb, Span<const VfxOutputBindingSpec>(bindSpecs, 2u), resolver));
    OK(outputSet.CommitRebuildAtFrameBoundary(nullptr));
    REQUIRE(outputSet.ActiveBindings().Size() == 2u);

    const uint64_t fpInitial = sys.ComputeStateFingerprint();

    // 1. Reject invalid override identity & overflow scale cleanly without mutating table or system.
    VfxRuntimeParamOverride badOv{};
    badOv.instanceId = tel0.Value().instanceId + 999u;
    badOv.playGeneration = handle.generation;
    badOv.emitterIndex = 0u;
    REQUIRE(StageRuntimeVfxOverrideTransaction(overrideTable, sys, handle, badOv).Code() == ErrorCode::InvalidHandle);

    badOv.instanceId = tel0.Value().instanceId;
    badOv.uniformScale = 1.0e38f;
    REQUIRE(StageRuntimeVfxOverrideTransaction(overrideTable, sys, handle, badOv).Code() == ErrorCode::Overflow);
    REQUIRE(overrideTable.StagedCount() == 0u && overrideTable.CommittedCount() == 0u);
    REQUIRE(sys.ComputeStateFingerprint() == fpInitial);

    // 2. Stage valid overrides, then roll back -> zero state change, zero revision bump.
    const uint32_t kTint = 0x804080C0u;
    VfxRuntimeParamOverride ov{};
    ov.instanceId = tel0.Value().instanceId;
    ov.playGeneration = handle.generation;
    ov.emitterIndex = 0u;
    ov.tintColorRGBA = kTint;
    ov.emissionRateScale = 2.0f;
    ov.uniformScale = 2.5f;
    ov.pendingBurstCount = 5u; // Exceeds emitter 0 capacity=4 -> deterministic droppedSpawns!
    OK(StageRuntimeVfxOverrideTransaction(overrideTable, sys, handle, ov));
    REQUIRE(overrideTable.StagedCount() == 1u);
    RollbackRuntimeVfxOverrideTransaction(overrideTable, sys);
    REQUIRE(overrideTable.StagedCount() == 0u && overrideTable.CommittedCount() == 0u);
    REQUIRE(overrideTable.CommitRevision() == 0u);
    REQUIRE(sys.ComputeStateFingerprint() == fpInitial);

    // 3. Re-stage and verify zero-step redraw invariance (simSteps == 0 MUST NOT consume bursts or mutate state).
    OK(StageRuntimeVfxOverrideTransaction(overrideTable, sys, handle, ov));
    auto zeroStep = CommitRuntimeVfxOverrideStepTransaction(overrideTable, sys, handle, 1u, 0u, 1.0f / 60.0f);
    OK(zeroStep);
    REQUIRE(zeroStep.Value() == 0u);
    REQUIRE(sys.SimulationTickCount() == 0u);
    REQUIRE(sys.ComputeStateFingerprint() == fpInitial);
    REQUIRE(overrideTable.StagedCount() == 1u); // Still staged, not consumed by zero-step redraw!

    // 4. Commit 1 real fixed step -> tint, uniformScale, rateScale, and explicit burst take effect atomically!
    auto committed = CommitRuntimeVfxOverrideStepTransaction(overrideTable, sys, handle, 1u, 1u, 1.0f / 60.0f);
    OK(committed);
    REQUIRE(committed.Value() == 1u);
    REQUIRE(overrideTable.CommitRevision() == 1u);
    REQUIRE(overrideTable.CommittedCount() == 1u);
    REQUIRE(sys.SimulationTickCount() == 1u);

    auto tel1 = sys.QueryInstanceTelemetry(handle);
    OK(tel1);
    REQUIRE(tel1.Value().aliveParticles == 4u);   // Emitter 0 capped at 4
    REQUIRE(tel1.Value().droppedSpawns >= 3u);    // 2 (rateScale=2) + 5 (explicit burst) - 4 cap = 3 dropped
    REQUIRE(tel1.Value().activeTrailPoints == 1u); // Emitter 1 appended first ribbon anchor
    REQUIRE(tel1.Value().overrideRevision >= 1u);

    const vfx::ParticleBufferSoA* buf0 = sys.TryGetParticleBuffer(handle, 0u);
    const vfx::RibbonTrailBuffer* rib1 = sys.TryGetRibbonTrail(handle, 1u);
    REQUIRE(buf0 != nullptr && buf0->aliveCount == 4u);
    REQUIRE(buf0->colorsRGBA.Data()[0] == kTint);
    REQUIRE(fabsf(buf0->sizes.Data()[0].x - 25.0f) < 1e-3f); // 10.0 * 2.5
    REQUIRE(rib1 != nullptr && rib1->points.Size() == 1u);
    REQUIRE(rib1->points.Data()[0].colorRGBA == kTint);
    REQUIRE(fabsf(rib1->points.Data()[0].width - 20.0f) < 1e-3f); // 8.0 * 2.5

    // 5. Duplicate targetTick failure rolls back both table and VfxSystem without corrupting live snapshot.
    const uint64_t fpAfterStep1 = sys.ComputeStateFingerprint();
    VfxRuntimeParamOverride ov2 = ov;
    ov2.tintColorRGBA = 0xFF112233u;
    ov2.pendingBurstCount = 2u;
    OK(StageRuntimeVfxOverrideTransaction(overrideTable, sys, handle, ov2));
    auto dupErr = CommitRuntimeVfxOverrideStepTransaction(overrideTable, sys, handle, 1u, 1u, 1.0f / 60.0f);
    REQUIRE(dupErr.IsErr() && dupErr.Code() == ErrorCode::AlreadyExists);
    REQUIRE(overrideTable.StagedCount() == 0u && overrideTable.CommitRevision() == 1u);
    REQUIRE(sys.ComputeStateFingerprint() == fpAfterStep1);

    // 6. Retire instance transactionally -> zero leaked handles, zero leaked override rows, zero leaked bindings.
    OK(RetireRuntimeVfxInstanceTransaction(overrideTable, outputSet, sys, handle));
    REQUIRE(!sys.IsAlive(handle));
    REQUIRE(overrideTable.CommittedCount() == 0u && overrideTable.StagedCount() == 0u);
    REQUIRE(outputSet.ActiveBindings().Size() == 0u);

    outputSet.Reset();
    overrideTable.Reset();
    sys.Shutdown();
    renderer.Shutdown();
    puts("PASS TestVfxSystemMultiEmitterOverridesRollbackAndTelemetry");
    return true;
}

// ============================================================================
// Test 7: VfxCpuEffectInstance Multi-Node Overrides, Rollback, Zero-Step & Telemetry
// ============================================================================
bool TestVfxCpuRuntimeMultiNodeOverridesAndTelemetry(AllocatorContext allocator) noexcept {
    Shared<vfx::Nef1Plan> plan;
    REQUIRE(CookPlan(allocator, StringView(kMultiNodeEffectJson), false, false, plan));

    vfx::VfxInjectedCapabilities caps{};
    caps.deviceCaps = NullDevice::NullCaps();
    vfx::VfxCpuEffectInstance cpu;
    OK(cpu.Initialize(allocator, plan, 5u, 77u, 3u, vfx::Nef1SimMode::Auto, caps, Vec2(150.0f, 120.0f), 0u));

    const vfx::VfxCpuExecutionTelemetry t0 = cpu.QueryExecutionTelemetry();
    REQUIRE(t0.worldKey == 5u && t0.instanceId == 77u && t0.playGeneration == 3u);
    REQUIRE(t0.totalNodeCount == 4u);
    REQUIRE(t0.activeEmitterCount == 4u);
    REQUIRE(t0.actualPath == vfx::VfxSelectedPath::Cpu);
    REQUIRE(t0.cpuGroupCount == 3u && t0.analyticGroupCount == 0u && t0.computeGroupCount == 0u);
    REQUIRE(t0.estimatedCpuBytes > 0u);
    REQUIRE(t0.aliveParticles > 0u);
    REQUIRE(t0.overrideRevision == 0u);

    VfxRuntimeOverrideTable table;
    OK(table.Initialize(allocator, 8u));

    const uint64_t fp0 = cpu.ComputeStateFingerprint();
    const uint32_t kTint = 0xCC22AAEEu;
    VfxRuntimeParamOverride ov{};
    ov.instanceId = 77u;
    ov.playGeneration = 3u;
    ov.emitterIndex = 0u; // Target node 0 (maxParticles=4, already has 2 live from t=0 burst)
    ov.tintColorRGBA = kTint;
    ov.emissionRateScale = 1.0f;
    ov.uniformScale = 2.0f;
    ov.pendingBurstCount = 5u; // 2 alive + 5 burst > 4 maxParticles -> 2 accepted + 3 dropped!

    // Stage then rollback: zero mutation!
    OK(StageRuntimeVfxCpuOverrideTransaction(table, cpu, ov));
    REQUIRE(cpu.HasStagedOverrides() && table.HasStagedChanges());
    RollbackRuntimeVfxCpuOverrideTransaction(table, cpu);
    REQUIRE(!cpu.HasStagedOverrides() && !table.HasStagedChanges());
    REQUIRE(cpu.OverrideRevision() == 0u && table.CommitRevision() == 0u);
    REQUIRE(cpu.ComputeStateFingerprint() == fp0);

    // Stage and commit cleanly.
    OK(StageRuntimeVfxCpuOverrideTransaction(table, cpu, ov));
    auto committed = CommitRuntimeVfxCpuOverrideTransaction(table, cpu);
    OK(committed);
    REQUIRE(committed.Value() == 1u);
    REQUIRE(cpu.OverrideRevision() == 1u && table.CommitRevision() == 1u);
    REQUIRE(cpu.CommittedOverrides().pendingBurstCount == 5u);

    // Zero-step redraw invariance: AdvanceSteps(0) MUST NOT consume pendingBurstCount!
    const uint64_t fpBeforeZero = cpu.ComputeStateFingerprint();
    OK(cpu.AdvanceSteps(0u, {}));
    REQUIRE(cpu.ComputeStateFingerprint() == fpBeforeZero);
    REQUIRE(cpu.CommittedOverrides().pendingBurstCount == 5u);

    // Atomic mixed-group rollback (injectFailLastGroup=true) MUST preserve pendingBurstCount!
    auto failStep = cpu.AdvanceSteps(1u, {}, 1u, false, true);
    REQUIRE(failStep.IsErr());
    REQUIRE(cpu.ComputeStateFingerprint() == fpBeforeZero);
    REQUIRE(cpu.CommittedOverrides().pendingBurstCount == 5u);

    // Real 1-step advance consumes explicit burst, records dropped spawns, and applies tint/uniformScale on extract.
    OK(cpu.AdvanceSteps(1u, {}));
    REQUIRE(cpu.CommittedOverrides().pendingBurstCount == 0u);
    const vfx::VfxCpuExecutionTelemetry t1 = cpu.QueryExecutionTelemetry();
    REQUIRE(t1.droppedSpawns == 3u);
    REQUIRE(cpu.NodeParticles(0u).Size() == 4u);

    vfx::VfxCpuExtractionOutput out{Array<vfx::VfxOutputExtractionView>(allocator),
                                    Array<vfx::VfxQuadInstanceCpu>(allocator),
                                    Array<vfx::VfxTrailPointCpu>(allocator), 1u, 0u};
    REQUIRE(out.views.Reserve(8u) && out.quads.Reserve(32u) && out.trailPoints.Reserve(64u));
    OK(cpu.ExtractReadOnly(1u, 1u, 1u, {}, false, out));
    REQUIRE(!out.quads.IsEmpty());
    // Node 0 quad size was [16, 16]; with uniformScale=2.0 -> [32, 32] and tinted with kTint.
    bool sawScaledTintedQuad = false;
    for (size_t i = 0u; i < out.quads.Size(); ++i) {
        const auto& q = out.quads.Data()[i];
        if (fabsf(q.size.x - 32.0f) < 1e-3f && fabsf(q.size.y - 32.0f) < 1e-3f && q.straightRgba == kTint) {
            sawScaledTintedQuad = true;
            break;
        }
    }
    REQUIRE(sawScaledTintedQuad);

    table.Reset();
    puts("PASS TestVfxCpuRuntimeMultiNodeOverridesAndTelemetry");
    return true;
}

bool TestCpuExplicitBurstRouting(AllocatorContext allocator) noexcept {
    Shared<vfx::Nef1Plan> plan;
    REQUIRE(CookPlan(allocator, StringView(kMultiNodeEffectJson), false, false, plan));
    vfx::VfxInjectedCapabilities caps{};
    caps.deviceCaps = NullDevice::NullCaps();
    vfx::VfxCpuEffectInstance cpu;
    OK(cpu.Initialize(allocator, plan, 5u, 77u, 3u, vfx::Nef1SimMode::Auto, caps, {}, 0u));
    // Drain the authored time-zero bursts and their death cascade first.
    OK(cpu.AdvanceSteps(61u, {}));
    REQUIRE(cpu.QueryExecutionTelemetry().aliveParticles == 0u);

    // A single animation event can match two rules on the same instance.
    OK(cpu.StageExplicitBurst(2u, 0u));
    OK(cpu.StageExplicitBurst(3u, 1u));
    OK(cpu.CommitOverrides());
    REQUIRE(cpu.CommittedOverrides().pendingBurstCount == 5u);
    const uint64_t staged = cpu.ComputeStateFingerprint();
    vfx::VfxCpuEffectInstance alternate;
    OK(alternate.Initialize(allocator, plan, 5u, 77u, 3u, vfx::Nef1SimMode::Auto, caps, {}, 0u));
    OK(alternate.AdvanceSteps(61u, {}));
    auto different = cpu.CommittedOverrides();
    different.pendingBurstsByNode[0] = 1u;
    REQUIRE(alternate.StageOverrides(different).Code() == ErrorCode::InvalidArgument);
    different.pendingBurstsByNode[4] = 1u;
    REQUIRE(alternate.StageOverrides(different).Code() == ErrorCode::InvalidArgument);
    REQUIRE(!alternate.HasStagedOverrides());
    different.pendingBurstsByNode[4] = 0u;
    different.pendingBurstsByNode[1] = 4u;
    OK(alternate.StageOverrides(different));
    OK(alternate.CommitOverrides());
    REQUIRE(alternate.ComputeStateFingerprint() != staged);

    OK(cpu.StageExplicitBurst(1u, 2u));
    cpu.RollbackOverrides();
    OK(cpu.AdvanceSteps(0u, {}));
    REQUIRE(cpu.AdvanceSteps(2u, {}, 1u, false, true).IsErr());
    REQUIRE(cpu.ComputeStateFingerprint() == staged);
    OK(cpu.AdvanceSteps(2u, {}));
    REQUIRE(cpu.NodeParticles(0u).Size() == 2u);
    REQUIRE(cpu.NodeParticles(1u).Size() == 3u);
    REQUIRE(cpu.NodeParticles(2u).IsEmpty());
    REQUIRE(cpu.CommittedOverrides().pendingBurstCount == 0u);

    // A broadcast reaches roots only. Targeted requests also reach a cascade child,
    // and repeated commits before the next step must preserve all earlier requests.
    OK(cpu.StageExplicitBurst(1u, 2u));
    OK(cpu.CommitOverrides());
    OK(cpu.StageExplicitBurst(1u));
    OK(cpu.StageExplicitBurst(1u, 2u));
    OK(cpu.StageExplicitBurst(1u, 0u));
    REQUIRE(cpu.StageExplicitBurst(UINT32_MAX, 1u).Code() == ErrorCode::Overflow);
    REQUIRE(cpu.StageExplicitBurst(1u, 4u).Code() == ErrorCode::InvalidArgument);
    OK(cpu.CommitOverrides());
    REQUIRE(cpu.CommittedOverrides().pendingBurstCount == 4u);
    OK(cpu.AdvanceSteps(1u, {}));
    REQUIRE(cpu.NodeParticles(0u).Size() == 4u);
    REQUIRE(cpu.NodeParticles(1u).Size() == 4u);
    REQUIRE(cpu.NodeParticles(2u).Size() == 2u);
    REQUIRE(cpu.NodeParticles(3u).Size() == 1u);
    REQUIRE(cpu.QueryExecutionTelemetry().droppedSpawns == 0u);
    puts("PASS TestCpuExplicitBurstRouting");
    return true;
}

// ============================================================================
// Test 8: NEF1 Multi-Node Budget Preflight, Hybrid Routing & ForceGpu Fail-Closed
// ============================================================================
bool TestRuntimeNef1PlanBudgetAndForceGpuFailClosed(AllocatorContext allocator) noexcept {
    // Cook the 4-node multi-group NEF1 effect with BOTH Analytic and Compute variants bundled across all outputs.
    vfx::Nef1CompileRequest req{};
    req.verifyRoundTrip = true;
    vfx::Nef1TargetVariantSpec variants[9]{};
    uint32_t vCount = 0u;
    auto pushVar = [&](uint64_t matGuid, uint8_t outKind, uint8_t pathBit, uint32_t layoutId) noexcept {
        vfx::Nef1TargetVariantSpec sp{};
        sp.materialGuid = matGuid;
        sp.outputKind = outKind;
        sp.pathBit = pathBit;
        sp.layoutId = layoutId;
        sp.useTestReflectionDigest = true;
        variants[vCount++] = sp;
    };
    const uint64_t kMatA = UINT64_C(0xAB00000000000101);
    const uint64_t kMatB = UINT64_C(0xAB00000000000102);
    pushVar(kMatA, static_cast<uint8_t>(vfx::Nef1OutputKind::Quad), vfx::Nef1Path_Cpu, 1u);
    pushVar(kMatA, static_cast<uint8_t>(vfx::Nef1OutputKind::Quad), vfx::Nef1Path_Analytic, 2u);
    pushVar(kMatA, static_cast<uint8_t>(vfx::Nef1OutputKind::Quad), vfx::Nef1Path_Compute, 3u);
    pushVar(kMatB, static_cast<uint8_t>(vfx::Nef1OutputKind::Quad), vfx::Nef1Path_Cpu, 1u);
    pushVar(kMatB, static_cast<uint8_t>(vfx::Nef1OutputKind::Quad), vfx::Nef1Path_Analytic, 2u);
    pushVar(kMatB, static_cast<uint8_t>(vfx::Nef1OutputKind::Quad), vfx::Nef1Path_Compute, 3u);
    pushVar(kMatB, static_cast<uint8_t>(vfx::Nef1OutputKind::Trail), vfx::Nef1Path_Cpu, 4u);
    pushVar(kMatB, static_cast<uint8_t>(vfx::Nef1OutputKind::Trail), vfx::Nef1Path_Compute, 5u);
    req.targetVariants = Span<const vfx::Nef1TargetVariantSpec>(variants, vCount);

    vfx::Nef1Diagnostic diag{};
    auto compiled = vfx::CompileEffectSourceToNef1(StringView(kMultiNodeEffectJson), req, allocator, &diag);
    REQUIRE(compiled.IsOk());
    auto decoded = vfx::ValidateAndReadNef1Envelope(compiled.Value().Nbl1Blob(), allocator,
                                                    &compiled.Value().EnvelopeSha256(), &diag);
    REQUIRE(decoded.IsOk());
    const vfx::Nef1Plan& plan = decoded.Value();

    // Case A: ForceGpu with unverified GPU gates MUST fail closed with structured diagnostics!
    vfx::VfxInjectedCapabilities cpuOnlyCaps{};
    cpuOnlyCaps.deviceCaps = NullDevice::NullCaps();
    vfx::VfxPlanTransactionReport repForceFail{};
    auto rA = EvaluateRuntimeNef1PlanTransaction(plan, vfx::Nef1SimMode::ForceGpu, cpuOnlyCaps, repForceFail);
    REQUIRE(rA.IsErr() && rA.Code() == ErrorCode::UnsupportedPlatform);
    REQUIRE(!repForceFail.supported && repForceFail.forceGpuRejected);
    REQUIRE(repForceFail.firstFailedGroupRow == 0u);
    REQUIRE(repForceFail.firstFailureReason == vfx::VfxExclusionReason::UnverifiedGpuPathClosed);

    // Case B: Auto with unverified GPU gates falls back honestly to CPU with non-zero budget estimate.
    vfx::VfxPlanTransactionReport repAutoCpu{};
    OK(EvaluateRuntimeNef1PlanTransaction(plan, vfx::Nef1SimMode::Auto, cpuOnlyCaps, repAutoCpu));
    REQUIRE(repAutoCpu.supported && !repAutoCpu.forceGpuRejected && !repAutoCpu.isHybridMultiGroup);
    REQUIRE(repAutoCpu.diagnostic == vfx::CapabilityDiagnosticCode::FallbackToCpu);
    REQUIRE(repAutoCpu.budgetSummary.cpuGroupCount == 3u);
    REQUIRE(repAutoCpu.budgetSummary.cpuBytes > 0u);
    REQUIRE(repAutoCpu.totalMaxLiveSlots > 0u && repAutoCpu.totalMaxHistoryPoints > 0u);

    // Case C: Verified Analytic + Compute GPU caps resolve a hybrid multi-group GPU schedule
    // (Group 0 -> AnalyticGpu, Group 1 {death cascade} -> ComputeGpu, Group 2 {trail} -> ComputeGpu).
    vfx::VfxInjectedCapabilities fullGpuCaps{};
    fullGpuCaps.deviceCaps = NullDevice::NullCaps();
    fullGpuCaps.deviceCaps.features = fullGpuCaps.deviceCaps.features | Feature::Compute | Feature::StorageBuffer;
    fullGpuCaps.analyticPathVerified = true;
    fullGpuCaps.analyticIntVertexAttrib = true;
    fullGpuCaps.analyticVertexSampling = true;
    fullGpuCaps.analyticCurveSlotAvailable = true;
    fullGpuCaps.computePathVerified = true;
    fullGpuCaps.computeEventQueueAvailable = true;
    fullGpuCaps.computeHistoryPageAvailable = true;
    fullGpuCaps.computeDirectDrawAvailable = true;
    fullGpuCaps.computeReadbackReceiptAvailable = true;

    vfx::VfxPlanTransactionReport repHybridGpu{};
    OK(EvaluateRuntimeNef1PlanTransaction(plan, vfx::Nef1SimMode::ForceGpu, fullGpuCaps, repHybridGpu));
    REQUIRE(repHybridGpu.supported && !repHybridGpu.forceGpuRejected);
    REQUIRE(repHybridGpu.isHybridMultiGroup);
    REQUIRE(repHybridGpu.budgetSummary.analyticGroupCount == 1u);
    REQUIRE(repHybridGpu.budgetSummary.computeGroupCount == 2u);
    REQUIRE(repHybridGpu.budgetSummary.cpuGroupCount == 0u);
    REQUIRE(repHybridGpu.budgetSummary.totalGpuBytes > 0u);

    // Case D: Exceeding GPU byte budget under ForceGpu fails closed with OutOfCapacity + BudgetExceeded!
    vfx::VfxInjectedCapabilities tightBudgetCaps = fullGpuCaps;
    tightBudgetCaps.maxGpuMemoryBytesBudget = 1u;
    vfx::VfxPlanTransactionReport repBudgetFail{};
    auto rD = EvaluateRuntimeNef1PlanTransaction(plan, vfx::Nef1SimMode::ForceGpu, tightBudgetCaps, repBudgetFail);
    REQUIRE(rD.IsErr() && rD.Code() == ErrorCode::OutOfCapacity);
    REQUIRE(!repBudgetFail.supported && repBudgetFail.forceGpuRejected);
    REQUIRE(repBudgetFail.firstFailureReason == vfx::VfxExclusionReason::BudgetExceeded);

    // Case E: Exceeding GPU byte budget under Auto degrades cleanly to CPU instead of crashing!
    vfx::VfxPlanTransactionReport repBudgetDegrade{};
    OK(EvaluateRuntimeNef1PlanTransaction(plan, vfx::Nef1SimMode::Auto, tightBudgetCaps, repBudgetDegrade));
    REQUIRE(repBudgetDegrade.supported && !repBudgetDegrade.forceGpuRejected);
    REQUIRE(repBudgetDegrade.budgetSummary.cpuGroupCount == 3u);
    REQUIRE(repBudgetDegrade.budgetSummary.totalGpuBytes == 0u);

    puts("PASS TestRuntimeNef1PlanBudgetAndForceGpuFailClosed");
    return true;
}

// ============================================================================
// Test 9: Unified Flipbook UV Parity (CPU vs Analytic 128B vs Compute 96B)
//         & CanvasQuadOutput2D Flipbook + Stretch Extraction
// ============================================================================
bool TestFlipbookUvParityAcrossCpuAnalyticAndCompute(AllocatorContext allocator) noexcept {
    // 9a. Fail-closed validation of zero/invalid grids, out-of-range frames, bad FPS, NaN/Inf.
    {
        VfxFlipbookParams p{};
        REQUIRE(p.IsValid() && !p.IsActive()); // Default 1x1 valid & inactive

        VfxFlipbookParams badCols = p;
        badCols.cols = 0u;
        REQUIRE(!badCols.IsValid());
        REQUIRE(!EvaluateVfxFlipbook(badCols, 0.25f, 0.5f).active);

        VfxFlipbookParams badRows = p;
        badRows.rows = 0u;
        REQUIRE(!badRows.IsValid());

        VfxFlipbookParams hugeGrid = p;
        hugeGrid.cols = 256u;
        REQUIRE(!hugeGrid.IsValid());

        VfxFlipbookParams badFrames0{4u, 2u, 0u, 0.0f, 0u, true, false, false};
        REQUIRE(!badFrames0.IsValid());

        VfxFlipbookParams badFramesHi{4u, 2u, 9u, 0.0f, 0u, true, false, false};
        REQUIRE(!badFramesHi.IsValid());

        VfxFlipbookParams badStart{4u, 2u, 4u, 0.0f, 8u, true, false, false};
        REQUIRE(!badStart.IsValid());

        VfxFlipbookParams badFpsNan{4u, 2u, 8u, NAN, 0u, true, true, false};
        REQUIRE(!badFpsNan.IsValid());

        VfxFlipbookParams badFpsInf{4u, 2u, 8u, INFINITY, 0u, true, true, false};
        REQUIRE(!badFpsInf.IsValid());

        VfxFlipbookParams badFpsNeg{4u, 2u, 8u, -4.0f, 0u, true, true, false};
        REQUIRE(!badFpsNeg.IsValid());

        VfxFlipbookParams badFpsZeroWhenUseFps{4u, 2u, 8u, 0.0f, 0u, true, true, false};
        REQUIRE(!badFpsZeroWhenUseFps.IsValid());

        VfxFlipbookParams badFpsHi{4u, 2u, 8u, 300.0f, 0u, true, true, false};
        REQUIRE(!badFpsHi.IsValid());
    }

    // Helper: bit-exact Wave 1 Analytic shader decoder from 128 B AnalyticFrameUniforms.
    auto evalFromAnalyticUniforms = [](const vfx::analytic::AnalyticFrameUniforms& u, float ageSec, float normAge,
                                       uint64_t birthSeq) noexcept -> VfxFlipbookEvalResult {
        VfxFlipbookEvalResult out{};
        const uint32_t cols = (u.alphaRecordCount >> 8u) & 0xFFu;
        const uint32_t rows = (u.alphaRecordCount >> 16u) & 0xFFu;
        if (cols == 0u || rows == 0u || (cols == 1u && rows == 1u)) {
            return out;
        }
        const uint32_t startFrame = (u.alphaRecordCount >> 24u) & 0xFFu;
        const uint32_t reqFrames = (u.curveTableHeight >> 16u) & 0xFFFFu;
        const uint32_t fpsFixed8 = (u.sizeMaxCurveRow >> 16u) & 0xFFFFu;
        const uint16_t flags = vfx::analytic::GetAnalyticFeatureFlags(u);
        const uint32_t totalCells = cols * rows;
        const uint32_t effStart = startFrame < totalCells ? startFrame : (totalCells - 1u);
        const uint32_t maxAvail = totalCells - effStart;
        uint32_t effFrames = (reqFrames == 0u || reqFrames > maxAvail) ? maxAvail : reqFrames;
        if (effFrames == 0u) effFrames = 1u;

        uint32_t rndOffset = 0u;
        if ((flags & vfx::analytic::AnalyticFeature_FlipbookRandomStart) != 0u) {
            const uint64_t seed =
                static_cast<uint64_t>(u.instanceSeedLo) | (static_cast<uint64_t>(u.instanceSeedHi) << 32u);
            const uint64_t emId = static_cast<uint64_t>(u.emitterIdLo) | (static_cast<uint64_t>(u.emitterIdHi) << 32u);
            const uint32_t h = vfx::VfxChannelRngWord(seed, emId, birthSeq, vfx::analytic::kRngChannelFlipbookStart);
            rndOffset = h % effFrames;
        }
        uint32_t rawFrame = 0u;
        if ((flags & vfx::analytic::AnalyticFeature_FlipbookUseFps) != 0u && fpsFixed8 > 0u) {
            const float fps = vfx::analytic::DecodeAnalyticFixed8(fpsFixed8);
            const float safeAge = ageSec > 0.0f ? ageSec : 0.0f;
            const float rawF = floorf(safeAge * fps);
            rawFrame = rawF > 0.0f ? static_cast<uint32_t>(rawF) : 0u;
        } else {
            float cu = normAge < 0.0f ? 0.0f : (normAge > 1.0f ? 1.0f : normAge);
            const uint32_t idx = static_cast<uint32_t>(floorf(cu * static_cast<float>(effFrames)));
            rawFrame = idx < effFrames ? idx : (effFrames - 1u);
        }
        const uint32_t combined = rndOffset + rawFrame;
        const uint32_t localFrame = ((flags & vfx::analytic::AnalyticFeature_FlipbookLoop) != 0u)
                                        ? (combined % effFrames)
                                        : (combined < effFrames ? combined : (effFrames - 1u));
        const uint32_t cell = effStart + localFrame;
        const uint32_t col = cell % cols;
        const uint32_t row = cell / cols;
        out.active = true;
        out.frameIndex = localFrame;
        out.cellIndex = cell;
        out.col = col;
        out.row = row;
        out.uvMin = Vec2(static_cast<float>(col) / static_cast<float>(cols),
                         static_cast<float>(row) / static_cast<float>(rows));
        out.uvMax = Vec2(static_cast<float>(col + 1u) / static_cast<float>(cols),
                         static_cast<float>(row + 1u) / static_cast<float>(rows));
        return out;
    };

    // Helper: bit-exact Wave 3/4 Compute shader decoder from 96 B ComputeDrawUniformsGpu.
    auto evalFromComputeUniforms = [](const vfx::compute::ComputeDrawUniformsGpu& u, float ageSec, float normAge,
                                      uint64_t birthSeq) noexcept -> VfxFlipbookEvalResult {
        VfxFlipbookEvalResult out{};
        if ((u.drawFeatureFlags & vfx::compute::ComputeDrawFeature_Flipbook) == 0u) {
            return out;
        }
        const uint32_t cols = u.flipbookColsRows & 0xFFFFu;
        const uint32_t rows = (u.flipbookColsRows >> 16u) & 0xFFFFu;
        const uint32_t reqFrames = u.flipbookFramesStart & 0xFFFFu;
        const uint32_t startFrame = (u.flipbookFramesStart >> 16u) & 0xFFFFu;
        if (cols == 0u || rows == 0u || (cols == 1u && rows == 1u)) {
            return out;
        }
        const uint32_t totalCells = cols * rows;
        const uint32_t effStart = startFrame < totalCells ? startFrame : (totalCells - 1u);
        const uint32_t maxAvail = totalCells - effStart;
        uint32_t effFrames = (reqFrames == 0u || reqFrames > maxAvail) ? maxAvail : reqFrames;
        if (effFrames == 0u) effFrames = 1u;

        uint32_t rndOffset = 0u;
        if ((u.drawFeatureFlags & vfx::compute::ComputeDrawFeature_FlipbookRandomStart) != 0u) {
            const uint64_t seed =
                static_cast<uint64_t>(u.instanceSeedLow) | (static_cast<uint64_t>(u.instanceSeedHigh) << 32u);
            const uint32_t h = vfx::VfxChannelRngWord(seed, static_cast<uint64_t>(u.emitterId), birthSeq,
                                                      vfx::compute::kComputeRngChannelFlipbookStart);
            rndOffset = h % effFrames;
        }
        uint32_t rawFrame = 0u;
        if ((u.drawFeatureFlags & vfx::compute::ComputeDrawFeature_FlipbookUseFps) != 0u && u.flipbookFps > 0.0f) {
            const float safeAge = ageSec > 0.0f ? ageSec : 0.0f;
            const float rawF = floorf(safeAge * u.flipbookFps);
            rawFrame = rawF > 0.0f ? static_cast<uint32_t>(rawF) : 0u;
        } else {
            float cu = normAge < 0.0f ? 0.0f : (normAge > 1.0f ? 1.0f : normAge);
            const uint32_t idx = static_cast<uint32_t>(floorf(cu * static_cast<float>(effFrames)));
            rawFrame = idx < effFrames ? idx : (effFrames - 1u);
        }
        const uint32_t combined = rndOffset + rawFrame;
        const uint32_t localFrame = ((u.drawFeatureFlags & vfx::compute::ComputeDrawFeature_FlipbookLoop) != 0u)
                                        ? (combined % effFrames)
                                        : (combined < effFrames ? combined : (effFrames - 1u));
        const uint32_t cell = effStart + localFrame;
        const uint32_t col = cell % cols;
        const uint32_t row = cell / cols;
        out.active = true;
        out.frameIndex = localFrame;
        out.cellIndex = cell;
        out.col = col;
        out.row = row;
        out.uvMin = Vec2(static_cast<float>(col) / static_cast<float>(cols),
                         static_cast<float>(row) / static_cast<float>(rows));
        out.uvMax = Vec2(static_cast<float>(col + 1u) / static_cast<float>(cols),
                         static_cast<float>(row + 1u) / static_cast<float>(rows));
        return out;
    };

    // 9b. Verify bit-identical UV parity across age-normalized, FPS+loop, FPS+clamp, and randomStart modes.
    const VfxFlipbookParams cases[4] = {
        {4u, 2u, 6u, 0.0f, 1u, true, false, false},  // Age-normalized, offset startFrame=1
        {4u, 2u, 6u, 12.0f, 1u, true, true, false},  // FPS=12 looping
        {4u, 2u, 6u, 12.0f, 1u, false, true, false}, // FPS=12 clamped
        {4u, 4u, 12u, 8.0f, 2u, true, true, true},   // RandomStart + FPS=8 looping
    };
    const uint64_t kSeed = UINT64_C(0xCAFEBABE12345678);
    const uint32_t kEmitterId = 20u;

    for (uint32_t ci = 0u; ci < 4u; ++ci) {
        const VfxFlipbookParams& fb = cases[ci];
        REQUIRE(fb.IsValid() && fb.IsActive());
        REQUIRE(vfx::analytic::ValidateAnalyticFlipbookConfig(fb.ToAnalyticConfig()));

        vfx::analytic::AnalyticFrameUniforms anU{};
        anU.instanceSeedLo = static_cast<uint32_t>(kSeed & 0xFFFFFFFFu);
        anU.instanceSeedHi = static_cast<uint32_t>(kSeed >> 32u);
        anU.emitterIdLo = kEmitterId;
        vfx::analytic::SetAnalyticFlipbookUniforms(anU, fb.ToAnalyticConfig());

        const auto cCfg = fb.ToComputeConfig();
        vfx::compute::ComputeDrawUniformsGpu cmU{};
        cmU.drawFeatureFlags = vfx::compute::ComputeDrawFeature_Flipbook |
                               (cCfg.loop ? vfx::compute::ComputeDrawFeature_FlipbookLoop : 0u) |
                               (cCfg.fps > 0.0f ? vfx::compute::ComputeDrawFeature_FlipbookUseFps : 0u) |
                               (cCfg.randomStartFrame ? vfx::compute::ComputeDrawFeature_FlipbookRandomStart : 0u);
        cmU.flipbookColsRows = static_cast<uint32_t>(cCfg.cols) | (static_cast<uint32_t>(cCfg.rows) << 16u);
        cmU.flipbookFramesStart =
            static_cast<uint32_t>(cCfg.frameCount) | (static_cast<uint32_t>(cCfg.startFrame) << 16u);
        cmU.flipbookFps = cCfg.fps;
        cmU.emitterId = kEmitterId;
        cmU.instanceSeedLow = static_cast<uint32_t>(kSeed & 0xFFFFFFFFu);
        cmU.instanceSeedHigh = static_cast<uint32_t>(kSeed >> 32u);

        const float testAges[4] = {0.0f, 0.25f, 0.75f, 2.5f};
        const float testNorms[4] = {0.0f, 0.33f, 0.75f, 1.25f}; // includes >1.0 clamping test
        for (uint32_t si = 0u; si < 4u; ++si) {
            const uint64_t bseq = static_cast<uint64_t>(si) * 7u + 3u;
            const VfxFlipbookEvalResult cpuR =
                EvaluateVfxFlipbook(fb, testAges[si], testNorms[si], kSeed, kEmitterId, bseq);
            const VfxFlipbookEvalResult anR = evalFromAnalyticUniforms(anU, testAges[si], testNorms[si], bseq);
            const VfxFlipbookEvalResult cmR = evalFromComputeUniforms(cmU, testAges[si], testNorms[si], bseq);

            REQUIRE(cpuR.active && anR.active && cmR.active);
            REQUIRE(cpuR.frameIndex == anR.frameIndex && cpuR.frameIndex == cmR.frameIndex);
            REQUIRE(cpuR.cellIndex == anR.cellIndex && cpuR.cellIndex == cmR.cellIndex);
            REQUIRE(cpuR.col == anR.col && cpuR.col == cmR.col);
            REQUIRE(cpuR.row == anR.row && cpuR.row == cmR.row);
            REQUIRE(cpuR.uvMin.x == anR.uvMin.x && cpuR.uvMin.x == cmR.uvMin.x);
            REQUIRE(cpuR.uvMin.y == anR.uvMin.y && cpuR.uvMin.y == cmR.uvMin.y);
            REQUIRE(cpuR.uvMax.x == anR.uvMax.x && cpuR.uvMax.x == cmR.uvMax.x);
            REQUIRE(cpuR.uvMax.y == anR.uvMax.y && cpuR.uvMax.y == cmR.uvMax.y);
            // Strict cell UV bounds in [0, 1].
            REQUIRE(cpuR.uvMin.x >= 0.0f && cpuR.uvMin.y >= 0.0f && cpuR.uvMax.x <= 1.0f && cpuR.uvMax.y <= 1.0f);
            REQUIRE(cpuR.uvMin.x < cpuR.uvMax.x && cpuR.uvMin.y < cpuR.uvMax.y);

            // Out-of-range corner UV clamps strictly into the evaluated cell rect.
            const Vec2 cLo = ApplyVfxFlipbookUv(cpuR, Vec2(-0.5f, -1.0f));
            const Vec2 cHi = ApplyVfxFlipbookUv(cpuR, Vec2(1.5f, 2.0f));
            REQUIRE(cLo.x == cpuR.uvMin.x && cLo.y == cpuR.uvMin.y);
            REQUIRE(cHi.x == cpuR.uvMax.x && cHi.y == cpuR.uvMax.y);
        }
    }

    // 9c. Verify CanvasQuadOutput2D::SetFlipbookParams & ExtractCPU apply flipbook UVs on both
    //     standard quads AND velocity-stretched billboards identically.
    DeviceDesc dd{};
    dd.backend = BackendType::Null;
    dd.uploadRingBytes = 4u * 1024u * 1024u;
    BridgeTestDevice device(allocator, dd);
    REQUIRE(device.IsInitialized());
    Renderer2D renderer;
    REQUIRE(InitTestRenderer(allocator, device, renderer));

    CanvasQuadOutput2D quadOut;
    OK(quadOut.Initialize(allocator, 16u));

    // Invalid flipbook config rejected without mutating existing stored config.
    VfxFlipbookParams validFb{4u, 2u, 6u, 10.0f, 1u, false, true, false};
    OK(quadOut.SetFlipbookParams(validFb));
    VfxFlipbookParams invalidFb{0u, 2u, 4u, 0.0f, 0u, true, false, false};
    REQUIRE(quadOut.SetFlipbookParams(invalidFb).Code() == ErrorCode::InvalidArgument);
    REQUIRE(quadOut.FlipbookParams().cols == 4u && quadOut.FlipbookParams().rows == 2u);

    vfx::ParticleBufferSoA buf;
    OK(buf.Allocate(allocator, 4u, vfx::Attr_Default2D | vfx::Attr_Rotation));
    uint32_t s0 = 0u;
    uint32_t s1 = 0u;
    REQUIRE(buf.TryAllocateSlot(s0) && buf.TryAllocateSlot(s1));
    buf.positions.Data()[s0] = vfx::Vec3(100.0f, 100.0f, 0.0f);
    buf.positions.Data()[s1] = vfx::Vec3(140.0f, 100.0f, 0.0f);
    buf.velocities.Data()[s0] = vfx::Vec3(80.0f, 0.0f, 0.0f);
    buf.velocities.Data()[s1] = vfx::Vec3(0.0f, 120.0f, 0.0f);
    buf.sizes.Data()[s0] = Vec2(10.0f, 10.0f);
    buf.sizes.Data()[s1] = Vec2(10.0f, 10.0f);
    buf.colorsRGBA.Data()[s0] = 0xFFFFFFFFu;
    buf.colorsRGBA.Data()[s1] = 0xFFFFFFFFu;
    buf.rotations.Data()[s0] = 0.0f;
    buf.rotations.Data()[s1] = 0.0f;
    buf.ages.Data()[s0] = 0.25f;      // at 10 fps -> rawFrame=2 -> cell=1+2=3 -> col=3, row=0 -> u=[0.75,1], v=[0,0.5]
    buf.ages.Data()[s1] = 0.90f;      // at 10 fps, loop=false -> clamped to frame 5 -> cell=1+5=6 -> col=2, row=1 -> u=[0.5,0.75], v=[0.5,1]
    buf.lifetimes.Data()[s0] = 1.0f;
    buf.lifetimes.Data()[s1] = 1.0f;

    VfxRuntimeOverrideTable ovTable;
    OK(ovTable.Initialize(allocator, 8u));
    VfxStretchedBillboardParams stretch{};
    stretch.mode = VfxQuadAlignmentMode::VelocityStretched;
    stretch.velocityStretchScale = 0.5f;
    stretch.lengthScale = 1.0f;
    stretch.minStretchRatio = 1.0f;
    stretch.maxStretchRatio = 12.0f;
    OK(ovTable.StageStretch(55u, 2u, 0u, stretch));
    OK(ovTable.StageFlipbook(55u, 2u, 0u, validFb));
    OK(ovTable.CommitStaged());

    render::Graphics2D gfx;
    OK(gfx.Initialize(allocator, 16u, 64u, 128u));
    gfx.BeginFrame();
    renderer.ConfigureGraphics(gfx);

    vfx::OutputConfig outCfg{};
    outCfg.type = vfx::OutputType::CanvasQuad;
    outCfg.blendMode = static_cast<uint8_t>(vfx::BlendMode::Alpha);

    vfx::EffectInstanceState inst{};
    inst.instanceId = 55u;
    inst.worldKey = 1u;
    inst.emitterIndex = 0u;
    inst.instanceHandle = vfx::EffectInstanceHandle{0u, 2u};
    inst.outputConfig = &outCfg;

    VfxCanvasExtractionContext dctx{};
    dctx.graphics = &gfx;
    dctx.fallbackTexture = renderer.ParticleTexture();
    dctx.fallbackSampler = renderer.NearestSampler();
    dctx.fallbackInstancedPipeline = renderer.QuadAlphaPipeline();
    dctx.enableViewportCulling = false;
    dctx.runtimeOverrides = &ovTable;

    vfx::RenderExtractionContext rctx{};
    rctx.worldKey = 1u;
    rctx.userData = &dctx;
    OK(quadOut.ExtractCPU(buf, inst, rctx));
    REQUIRE(dctx.quadInstancesSubmitted == 2u);
    REQUIRE(dctx.stretchedQuadsSubmitted == 2u);
    REQUIRE(dctx.flipbookQuadsSubmitted == 2u);
    REQUIRE(gfx.Instances().Size() == 2u);

    const render::Instance2D& i0 = gfx.Instances()[0];
    const render::Instance2D& i1 = gfx.Instances()[1];
    REQUIRE(fabsf(i0.u0 - 0.75f) < 1e-6f && fabsf(i0.v0 - 0.0f) < 1e-6f);
    REQUIRE(fabsf(i0.u1 - 1.0f) < 1e-6f && fabsf(i0.v1 - 0.5f) < 1e-6f);
    REQUIRE(fabsf(i0.sx - 50.0f) < 1e-3f && fabsf(i0.rotation - 0.0f) < 1e-3f); // 10*1 + 80*0.5 = 50, +X

    REQUIRE(fabsf(i1.u0 - 0.5f) < 1e-6f && fabsf(i1.v0 - 0.5f) < 1e-6f);
    REQUIRE(fabsf(i1.u1 - 0.75f) < 1e-6f && fabsf(i1.v1 - 1.0f) < 1e-6f);
    REQUIRE(fabsf(i1.sx - 70.0f) < 1e-3f && fabsf(i1.rotation - 1.5707963f) < 1e-3f); // 10*1 + 120*0.5 = 70, +Y

    ovTable.Reset();
    buf.Reset();
    quadOut.Reset();
    renderer.Shutdown();
    puts("PASS TestFlipbookUvParityAcrossCpuAnalyticAndCompute");
    return true;
}

// ============================================================================
// Test 10: LiveVfxMultiNodeInstance Unified Transactional Flipbook, Stretch &
//          Override Parity Across CPU Quads, Analytic 128B & Compute 128B/96B
//          + Atomic Rollback on Invalid Config + Zero-Leak Cleanup
// ============================================================================
bool TestLiveVfxMultiNodeUnifiedParityAndRollback(AllocatorContext allocator) noexcept {
    static_assert(sizeof(vfx::analytic::AnalyticFrameUniforms) == 128u);
    static_assert(sizeof(vfx::compute::ComputeSimUniformsGpu) == 128u);
    static_assert(sizeof(vfx::compute::ComputeDrawUniformsGpu) == 96u);

    DeviceDesc dd{};
    dd.backend = BackendType::Null;
    dd.uploadRingBytes = 4u * 1024u * 1024u;
    BridgeTestDevice device(allocator, dd);
    REQUIRE(device.IsInitialized());

    Renderer2D renderer;
    REQUIRE(InitTestRenderer(allocator, device, renderer));

    Shared<vfx::Nef1Plan> multiPlan;
    Shared<vfx::Nef1Plan> gpuBurstPlan;
    REQUIRE(CookPlan(allocator, StringView(kMultiNodeEffectJson), false, false, multiPlan));
    REQUIRE(CookPlan(allocator, StringView(kSingleBurstEffectJson), true, false, gpuBurstPlan));

    MockLiveGpuBackend mockGpu{};
    mockGpu.allocator = allocator;
    mockGpu.device = &device;
    const LiveVfxBackend gpuBackend = mockGpu.Bind();

    LiveVfxMultiNodeStartDesc start{};
    start.plan = multiPlan;
    start.worldKey = 19u;
    start.instanceId = 512u;
    start.playGeneration = 7u;
    start.vfxCaps.deviceCaps = device.GetCaps();
    start.initialSocket = LiveVfxSocketTransform{77u, Vec2(200.0f, 160.0f), 0.0f, Vec2(1.0f, 1.0f), false};

    LiveVfxMultiNodeInstance fx;
    OK(fx.Start(allocator, start, gpuBackend, renderer));
    OK(fx.AttachGpuLiveNode(gpuBurstPlan, gpuBackend, renderer, false));
    OK(fx.AdvanceSteps(6u)); // 6 steps at 60 Hz => ageSec = 0.10 s, node 1 lifetime = 0.5 s => normAge = 0.2
    OK(fx.PrepareFrame(gpuBackend, renderer));

    // 10a. Apply unified transactional override bundle across ALL 3 paths.
    LiveVfxUnifiedOverrideConfig unified{};
    unified.tintColorRGBA = 0xCC4488EEu;
    unified.emissionRateScale = 1.5f;
    unified.uniformScale = 2.0f;
    unified.simSpace = VfxSimSpaceOverride::ForceWorld;
    unified.stretch.mode = VfxQuadAlignmentMode::VelocityStretched;
    unified.stretch.velocityStretchScale = 0.5f;
    unified.stretch.lengthScale = 1.0f;
    unified.stretch.minStretchRatio = 1.0f;
    unified.stretch.maxStretchRatio = 12.0f;
    unified.flipbook.cols = 4u;
    unified.flipbook.rows = 2u;
    unified.flipbook.frameCount = 6u;
    unified.flipbook.startFrame = 1u;
    unified.flipbook.fps = 20.0f; // 0.10 s * 20 fps = frame 2 -> cell 3 -> col=3, row=0 -> u=[0.75,1], v=[0,0.5]
    unified.flipbook.loop = true;
    unified.flipbook.useFps = true;
    unified.flipbook.randomStart = false;

    const uint64_t revBefore = fx.OverrideRevision();
    OK(fx.ApplyUnifiedOverrides(unified));
    REQUIRE(fx.OverrideRevision() == revBefore + 1u);
    REQUIRE(!fx.HasStagedOverrides());
    OK(fx.PrepareFrame(gpuBackend, renderer));

    // Inspect Node 1 (world quad, base size [10, 6], vel [80, 0]):
    // With uniformScale=2.0 -> baseLen = 20, stretch = 20*1.0 + 80*0.5 = 60, rotation = 0.0
    // With flipbook 4x2 startFrame=1 frameCount=6 fps=20 at age=0.10s -> frame 2 -> cell 3 -> u=[0.75,1], v=[0,0.5]
    const Span<const LiveVfxPreparedQuad> quads = fx.PreparedQuads();
    bool verifiedNode1Cpu = false;
    LiveVfxPreparedQuad node1Quad{};
    for (size_t i = 0u; i < quads.Size(); ++i) {
        if (quads[i].nodeRow == 1u) {
            node1Quad = quads[i];
            verifiedNode1Cpu = true;
            break;
        }
    }
    REQUIRE(verifiedNode1Cpu);
    REQUIRE(node1Quad.isStretched && node1Quad.hasFlipbook);
    REQUIRE(node1Quad.flipbookFrame == 2u);
    REQUIRE(fabsf(node1Quad.size.x - 60.0f) < 1e-3f);
    REQUIRE(fabsf(node1Quad.size.y - 12.0f) < 1e-3f);
    REQUIRE(fabsf(node1Quad.rotationRad - 0.0f) < 1e-3f);
    REQUIRE(fabsf(node1Quad.uvMin.x - 0.75f) < 1e-6f && fabsf(node1Quad.uvMin.y - 0.0f) < 1e-6f);
    REQUIRE(fabsf(node1Quad.uvMax.x - 1.0f) < 1e-6f && fabsf(node1Quad.uvMax.y - 0.5f) < 1e-6f);
    REQUIRE(node1Quad.colorRGBA == unified.tintColorRGBA);

    // Verify DrawPreparedForCamera emits those exact flipbook UVs into Graphics2D::Instances().
    render::Graphics2D gfx;
    OK(gfx.Initialize(allocator, 64u, 256u, 512u));
    gfx.BeginFrame();
    renderer.ConfigureGraphics(gfx);
    uint64_t ord = 1000u;
    LiveVfxCameraView cam{};
    cam.viewportId = 1u;
    OK(fx.DrawPreparedForCamera(gfx, renderer, cam, ord));
    bool foundDrawnFlipbookQuad = false;
    for (size_t i = 0u; i < gfx.Instances().Size(); ++i) {
        const render::Instance2D& inst2d = gfx.Instances()[i];
        if (fabsf(inst2d.sx - 60.0f) < 1e-2f && fabsf(inst2d.u0 - 0.75f) < 1e-5f && fabsf(inst2d.u1 - 1.0f) < 1e-5f &&
            fabsf(inst2d.v0 - 0.0f) < 1e-5f && fabsf(inst2d.v1 - 0.5f) < 1e-5f) {
            foundDrawnFlipbookQuad = true;
            break;
        }
    }
    REQUIRE(foundDrawnFlipbookQuad);

    // Verify Node 1 Analytic 128B & Compute 128B/96B uniform snapshots match CPU identically!
    const LiveVfxNodeUniformSnapshot* snap1 = fx.TryGetNodeUniformSnapshot(1u);
    REQUIRE(snap1 != nullptr);
    REQUIRE(snap1->nodeRow == 1u && snap1->emitterId == 20u);
    REQUIRE(snap1->committedStep == 6u && snap1->overrideRevision == fx.OverrideRevision());

    // Analytic 128B parity check:
    const auto& anU = snap1->analyticUniforms;
    const uint16_t anFlags = vfx::analytic::GetAnalyticFeatureFlags(anU);
    REQUIRE((anFlags & vfx::analytic::AnalyticFeature_VelocityStretch) != 0u);
    REQUIRE((anFlags & vfx::analytic::AnalyticFeature_FlipbookLoop) != 0u);
    REQUIRE((anFlags & vfx::analytic::AnalyticFeature_FlipbookUseFps) != 0u);
    REQUIRE((anFlags & vfx::analytic::AnalyticFeature_FlipbookRandomStart) == 0u);
    REQUIRE(((anU.alphaRecordCount >> 8u) & 0xFFu) == 4u);
    REQUIRE(((anU.alphaRecordCount >> 16u) & 0xFFu) == 2u);
    REQUIRE(((anU.alphaRecordCount >> 24u) & 0xFFu) == 1u);
    REQUIRE(((anU.curveTableHeight >> 16u) & 0xFFFFu) == 6u);
    REQUIRE(fabsf(vfx::analytic::DecodeAnalyticFixed8((anU.sizeMaxCurveRow >> 16u) & 0xFFFFu) - 20.0f) < 1e-4f);
    // Analytic stretch math: effectiveSize.x = (10 * 2) * (affineRow1[3] + speed * affineRow0[3]) == 60.0!
    const float anStretchFactor = anU.affineRow1[3] + 80.0f * anU.affineRow0[3];
    const float anStretchedSizeX = (10.0f * unified.uniformScale) * anStretchFactor;
    REQUIRE(fabsf(anStretchedSizeX - node1Quad.size.x) < 1e-3f);
    REQUIRE(fabsf(anU.tintRGBA[0] - (static_cast<float>(unified.tintColorRGBA & 0xFFu) / 255.0f)) < 1e-5f);

    // Compute 128B Sim & 96B Draw parity check:
    const auto& cSim = snap1->computeSimUniforms;
    const auto& cDraw = snap1->computeDrawUniforms;
    REQUIRE(cSim.emitterId == 20u && cSim.playGeneration == 7u && cSim.substepLow == 6u);
    REQUIRE(cSim.tintColorRGBA == unified.tintColorRGBA);
    REQUIRE(fabsf(cSim.uniformScale - 2.0f) < 1e-6f);
    REQUIRE(fabsf(cSim.emissionRateScale - 1.5f) < 1e-6f);
    REQUIRE((cSim.simSpaceFlags & vfx::compute::ComputeSimSpace_Local) == 0u);
    REQUIRE((cSim.simSpaceFlags & vfx::compute::ComputeSimFlag_TintOverride) != 0u);
    REQUIRE((cSim.simSpaceFlags & vfx::compute::ComputeSimFlag_UniformScaleOverride) != 0u);
    REQUIRE((cSim.simSpaceFlags & vfx::compute::ComputeSimFlag_EmissionRateScaleOverride) != 0u);

    REQUIRE(cDraw.emitterId == 20u && cDraw.substepLow == 6u);
    REQUIRE(cDraw.tintColorRGBA == unified.tintColorRGBA);
    REQUIRE(fabsf(cDraw.uniformScale - 2.0f) < 1e-6f);
    REQUIRE((cDraw.drawFeatureFlags & vfx::compute::ComputeDrawFeature_VelocityStretch) != 0u);
    REQUIRE((cDraw.drawFeatureFlags & vfx::compute::ComputeDrawFeature_Flipbook) != 0u);
    REQUIRE((cDraw.drawFeatureFlags & vfx::compute::ComputeDrawFeature_FlipbookLoop) != 0u);
    REQUIRE((cDraw.drawFeatureFlags & vfx::compute::ComputeDrawFeature_FlipbookUseFps) != 0u);
    REQUIRE((cDraw.drawFeatureFlags & vfx::compute::ComputeDrawFeature_FlipbookRandomStart) == 0u);
    REQUIRE((cDraw.flipbookColsRows & 0xFFFFu) == 4u && ((cDraw.flipbookColsRows >> 16u) & 0xFFFFu) == 2u);
    REQUIRE((cDraw.flipbookFramesStart & 0xFFFFu) == 6u && ((cDraw.flipbookFramesStart >> 16u) & 0xFFFFu) == 1u);
    REQUIRE(fabsf(cDraw.flipbookFps - 20.0f) < 1e-6f);
    // Compute stretch math: effectiveSize.x = (10 * 2) * (stretchLengthScale + speed * stretchSpeedScale) == 60.0!
    const float cmStretchFactor = cDraw.stretchLengthScale + 80.0f * cDraw.stretchSpeedScale;
    const float cmStretchedSizeX = (10.0f * cDraw.uniformScale) * cmStretchFactor;
    REQUIRE(fabsf(cmStretchedSizeX - node1Quad.size.x) < 1e-3f);

    // Custom viewport snapshot check (including bad viewport fail-closed rejection).
    LiveVfxNodeUniformSnapshot vpSnap{};
    REQUIRE(fx.BuildNodeUniformSnapshot(1u, vfx::compute::ComputeViewportRect2D{10.0f, 10.0f, 10.0f, 50.0f}, vpSnap)
                .Code() == ErrorCode::InvalidArgument);
    OK(fx.BuildNodeUniformSnapshot(1u, vfx::compute::ComputeViewportRect2D{16.0f, 24.0f, 336.0f, 264.0f}, vpSnap));
    REQUIRE(fabsf(vpSnap.computeDrawUniforms.viewportOriginX - 16.0f) < 1e-6f);
    REQUIRE(fabsf(vpSnap.computeDrawUniforms.viewportSizeX - 320.0f) < 1e-6f);
    REQUIRE(fabsf(vpSnap.computeDrawUniforms.viewportSizeY - 240.0f) < 1e-6f);

    // 10b. Atomic rollback on invalid configs (NaN, Inf, bad flipbook grid, bad stretch).
    const uint64_t revGood = fx.OverrideRevision();
    const uint64_t fpGood = fx.PreparedContentFingerprint();
    const uint32_t genGood = fx.PlayGeneration();
    const LiveVfxNodeUniformSnapshot snapBeforeBad = *fx.TryGetNodeUniformSnapshot(1u);

    // Pre-stage a valid tint change, then attempt ApplyUnifiedOverrides with bad configs -> MUST roll back cleanly!
    OK(fx.StageTint(0x11223344u));
    REQUIRE(fx.HasStagedOverrides());

    LiveVfxUnifiedOverrideConfig badNan = unified;
    badNan.uniformScale = NAN;
    REQUIRE(fx.ApplyUnifiedOverrides(badNan).Code() == ErrorCode::InvalidArgument);
    REQUIRE(!fx.HasStagedOverrides());

    LiveVfxUnifiedOverrideConfig badInf = unified;
    badInf.emissionRateScale = INFINITY;
    REQUIRE(fx.ApplyUnifiedOverrides(badInf).Code() == ErrorCode::InvalidArgument);

    LiveVfxUnifiedOverrideConfig badGrid = unified;
    badGrid.flipbook.cols = 0u;
    REQUIRE(fx.ApplyUnifiedOverrides(badGrid).Code() == ErrorCode::InvalidArgument);

    LiveVfxUnifiedOverrideConfig badFps = unified;
    badFps.flipbook.useFps = true;
    badFps.flipbook.fps = 0.0f;
    REQUIRE(fx.ApplyUnifiedOverrides(badFps).Code() == ErrorCode::InvalidArgument);

    LiveVfxUnifiedOverrideConfig badStretchRatio = unified;
    badStretchRatio.stretch.minStretchRatio = 4.0f;
    badStretchRatio.stretch.maxStretchRatio = 2.0f;
    REQUIRE(fx.ApplyUnifiedOverrides(badStretchRatio).Code() == ErrorCode::InvalidArgument);

    LiveVfxUnifiedOverrideConfig badStretchMax = unified;
    badStretchMax.stretch.maxStretchRatio = 300.0f;
    REQUIRE(fx.ApplyUnifiedOverrides(badStretchMax).Code() == ErrorCode::InvalidArgument);

    LiveVfxUnifiedOverrideConfig badStretchNan = unified;
    badStretchNan.stretch.velocityStretchScale = NAN;
    REQUIRE(fx.ApplyUnifiedOverrides(badStretchNan).Code() == ErrorCode::InvalidArgument);

    // StageFlipbook / StageStretchedBillboard direct bad inputs also leave state untouched.
    REQUIRE(fx.StageFlipbook(99u, unified.flipbook).Code() == ErrorCode::InvalidArgument);
    REQUIRE(fx.StageFlipbook(badGrid.flipbook).Code() == ErrorCode::InvalidArgument);
    REQUIRE(fx.StageStretchedBillboard(badStretchNan.stretch).Code() == ErrorCode::InvalidArgument);

    // Verify 100% immutability across ALL snapshots, revision, generation, and prepared fingerprint.
    REQUIRE(!fx.HasStagedOverrides());
    REQUIRE(fx.OverrideRevision() == revGood);
    REQUIRE(fx.PlayGeneration() == genGood);
    REQUIRE(fx.CommittedTintRGBA() == unified.tintColorRGBA);
    REQUIRE(fx.PreparedContentFingerprint() == fpGood);
    const LiveVfxNodeUniformSnapshot* snapAfterBad = fx.TryGetNodeUniformSnapshot(1u);
    REQUIRE(snapAfterBad != nullptr);
    REQUIRE(memcmp(&snapBeforeBad.analyticUniforms, &snapAfterBad->analyticUniforms,
                   sizeof(vfx::analytic::AnalyticFrameUniforms)) == 0);
    REQUIRE(memcmp(&snapBeforeBad.computeSimUniforms, &snapAfterBad->computeSimUniforms,
                   sizeof(vfx::compute::ComputeSimUniformsGpu)) == 0);
    REQUIRE(memcmp(&snapBeforeBad.computeDrawUniforms, &snapAfterBad->computeDrawUniforms,
                   sizeof(vfx::compute::ComputeDrawUniformsGpu)) == 0);

    // 10c. Zero-leak shutdown cleanup.
    fx.Shutdown();
    REQUIRE(!fx.IsInitialized());
    REQUIRE(fx.TryGetNodeUniformSnapshot(0u) == nullptr);
    REQUIRE(mockGpu.prepares == mockGpu.retires && mockGpu.liveTextures == 0u && mockGpu.invalidCalls == 0u);
    renderer.Shutdown();
    puts("PASS TestLiveVfxMultiNodeUnifiedParityAndRollback");
    return true;
}

} // namespace

int main() {
    HeapAllocator heap;
    AllocatorContext allocator = heap.Context();
    if (!TestMultiNodeHeterogeneousPlaybackAndTelemetry(allocator)) return 1;
    if (!TestTransactionalOverridesAndRollback(allocator)) return 1;
    if (!TestMultiCameraReadOnlyReuse(allocator)) return 1;
    if (!TestZeroStepRedrawInvariance(allocator)) return 1;
    if (!TestDeviceGenerationResetCleanup(allocator)) return 1;
    if (!TestVfxSystemMultiEmitterOverridesRollbackAndTelemetry(allocator)) return 1;
    if (!TestVfxCpuRuntimeMultiNodeOverridesAndTelemetry(allocator)) return 1;
    if (!TestCpuExplicitBurstRouting(allocator)) return 1;
    if (!TestRuntimeNef1PlanBudgetAndForceGpuFailClosed(allocator)) return 1;
    if (!TestFlipbookUvParityAcrossCpuAnalyticAndCompute(allocator)) return 1;
    if (!TestLiveVfxMultiNodeUnifiedParityAndRollback(allocator)) return 1;
    puts("ALL Runtime2D VFX Bridge Regression Tests PASSED");
    return 0;
}
