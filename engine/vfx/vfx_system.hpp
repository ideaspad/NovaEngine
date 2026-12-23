#pragma once

#include <stddef.h>
#include <stdint.h>

#include "device/device.hpp"
#include "device/handles.hpp"
#include "emitter.hpp"
#include "math/pcg32.hpp"
#include "memory/allocator.hpp"
#include "particle_buffer.hpp"
#include "sequence/array.hpp"
#include "sequence/error.hpp"
#include "sequence/fixed_array.hpp"

namespace nova::vfx {

// Generational handle identifying one spawned effect instance.
struct EffectInstanceHandle {
    uint32_t index = 0u;
    uint32_t generation = 0u;

    [[nodiscard]] constexpr bool IsValid() const noexcept { return generation != 0u; }
    [[nodiscard]] constexpr bool operator==(const EffectInstanceHandle& other) const noexcept {
        return index == other.index && generation == other.generation;
    }
    [[nodiscard]] constexpr bool operator!=(const EffectInstanceHandle& other) const noexcept {
        return !(*this == other);
    }
};

struct FixedStepBurst {
    EffectInstanceHandle target{};
    Vec2 position{};
    Vec2 direction{};
    uint32_t count = 0u;
    uint32_t tintRgba = 0xFFFFFFFFu;
    float scale = 1.0f;
};

// One control point along a 2D ribbon trail.
struct RibbonTrailPoint {
    Vec3 position{};
    float width = 1.0f;
    uint32_t colorRGBA = 0xFFFFFFFFu;
    float age = 0.0f;
    float lifetime = 1.0f;
};

// Chronological ribbon trail point buffer (oldest -> newest).
// Storage is allocated ONLY when RibbonTrailConfig::enabled is true.
struct RibbonTrailBuffer {
    Array<RibbonTrailPoint> points;
    uint32_t maxPoints = 0u;
    uint64_t evictedPoints = 0u;
    bool hasLastAnchor = false;
    Vec3 lastAnchor{};

    RibbonTrailBuffer() noexcept = default;
    ~RibbonTrailBuffer() = default;
    RibbonTrailBuffer(const RibbonTrailBuffer&) = delete;
    RibbonTrailBuffer& operator=(const RibbonTrailBuffer&) = delete;
    RibbonTrailBuffer(RibbonTrailBuffer&&) noexcept = default;
    RibbonTrailBuffer& operator=(RibbonTrailBuffer&&) noexcept = default;

    [[nodiscard]] Result<void> Allocate(AllocatorContext allocator, uint32_t capacity) noexcept;
    [[nodiscard]] Result<void> CopyFrom(const RibbonTrailBuffer& src, AllocatorContext allocator) noexcept;
    void Clear() noexcept;
    void Reset() noexcept;
    [[nodiscard]] uint64_t ComputeFingerprint(uint64_t seed = 0u) const noexcept;
};

// Coarse 2D bounding envelope enclosing an emitter's live particles and ribbon half-width.
// When `conservative` is true, extractors MUST NOT cull this emitter.
struct EmitterBounds2D {
    Vec2 minPoint{0.0f, 0.0f};
    Vec2 maxPoint{0.0f, 0.0f};
    bool hasGeometry = false;
    bool conservative = false;
};

// Per-step simulation traversal and pool cost metrics (docs/vfx.md §4, §5).
struct VfxStepCostStats {
    uint32_t slotsScanned = 0u;
    uint32_t emittersStepped = 0u;
    uint64_t particlesStepped = 0u;
    uint64_t trailPointsStepped = 0u;
    uint64_t burstCyclesMerged = 0u;
    uint64_t spawnRequests = 0u;
    uint64_t spawnInitialized = 0u;
    uint64_t spawnDropped = 0u;
    size_t activeColumnBytes = 0u;
    size_t activeTrailBytes = 0u;
};

// Formal cascade limits (docs/vfx.md §5: queue cap 64, depth cap 2, project per-step quota).
struct CascadeConfig {
    uint32_t maxEventsPerStep = kMaxPendingDeathEvents;
    uint8_t maxDepth = kMaxCascadeDepth;
};

// Staged particle death event captured in canonical (slotIndex, emitterIndex, initialParticleIndex) order.
struct DeathEventRecord {
    uint32_t slotIndex = 0u;
    uint32_t instanceGeneration = 0u;
    uint32_t emitterIndex = 0u;
    uint32_t initialParticleIndex = 0u;
    uint64_t worldKey = 0u;
    uint64_t subEmitterKey = 0u;
    Vec3 worldPosition{};
    uint8_t childDepth = 0u;
    bool parentAutoRetired = false;
    uint64_t seedSalt = 0u;
};

// Independent drop & lifecycle counters for cascade events and fixed-step event deduplication.
struct CascadeCounters {
    uint64_t eventsStaged = 0u;
    uint64_t childrenSpawned = 0u;
    uint64_t childrenRetired = 0u;
    uint64_t droppedDepthCap = 0u;
    uint64_t droppedQueueCap = 0u;
    uint64_t droppedStepQuota = 0u;
    uint64_t droppedInstancePoolCap = 0u;
    uint64_t droppedStaleOrWorldSwitch = 0u;
    uint64_t droppedMissingTemplate = 0u;
    uint64_t deduplicatedStepEvents = 0u;
};

// Per-instance runtime parameter overrides applied dynamically during simulation & extraction.
struct VfxInstanceOverrides {
    uint32_t tintColorRGBA = 0xFFFFFFFFu;
    float emissionRateScale = 1.0f;
    float uniformScale = 1.0f;
    uint32_t pendingBurstCount = 0u;
    uint32_t burstEmitterIndex = UINT32_MAX; // UINT32_MAX applies to all emitters of the instance.

    [[nodiscard]] constexpr bool IsDefault() const noexcept {
        return tintColorRGBA == 0xFFFFFFFFu && emissionRateScale == 1.0f && uniformScale == 1.0f &&
               pendingBurstCount == 0u;
    }
};

// Structured per-instance execution telemetry for single- or multi-emitter effects.
struct VfxInstanceTelemetry {
    EffectInstanceHandle handle{};
    uint64_t instanceId = 0u;
    uint64_t worldKey = 0u;
    uint32_t totalEmitterCount = 0u;
    uint32_t activeEmitterCount = 0u;
    uint32_t gpuEmitterCount = 0u;
    uint32_t cpuEmitterCount = 0u;
    uint32_t aliveParticles = 0u;
    uint32_t activeTrailPoints = 0u;
    uint64_t totalSpawned = 0u;
    uint64_t droppedSpawns = 0u;
    ResolvedSimBackend actualPath = ResolvedSimBackend::None;
    bool isHybridMultiEmitter = false;
    bool emitting = false;
    uint64_t overrideRevision = 0u;
};

// Read-only instance snapshot handed to IEffectOutput::ExtractCPU (docs/vfx.md §3).
struct EffectInstanceState {
    uint64_t instanceId = 0u;
    uint64_t worldKey = 0u;
    uint32_t emitterIndex = 0u;
    Vec3 worldPosition{};
    float worldRotation = 0.0f;
    Vec2 worldScale{1.0f, 1.0f};
    bool localSpace = false;
    bool emitting = true;
    float elapsedTime = 0.0f;
    uint64_t simulationTick = 0u;
    ResolvedSimBackend activeBackend = ResolvedSimBackend::Cpu;
    const OutputConfig* outputConfig = nullptr;
    const RibbonTrailBuffer* ribbonTrail = nullptr;
    uint32_t subUvColumns = 1u;
    uint32_t subUvRows = 1u;
    EffectInstanceHandle instanceHandle{};
    uint32_t outputIndex = 0u;
    EmitterBounds2D worldBounds{};
    uint64_t stableOrder = 0u;
    uint32_t tintColorRGBA = 0xFFFFFFFFu;
    float uniformScale = 1.0f;
};

// Per-viewport extraction context (opaque userData decouples VFX Core from Renderer2D).
struct RenderExtractionContext {
    uint16_t viewportId = 1u;
    uint64_t worldKey = 0u;
    uint64_t renderFrameIndex = 0u;
    void* userData = nullptr;
};

// GPU output recording context (used only when Compute + StorageBuffer are supported).
struct RenderContext {
    uint16_t viewportId = 1u;
    uint64_t worldKey = 0u;
    void* userData = nullptr;
};

// Pluggable domain output interface (docs/vfx.md §3, FX-04).
// VFX Core never depends on Renderer2D; render domains register adapters here.
class IEffectOutput {
public:
    virtual ~IEffectOutput() = default;
    [[nodiscard]] virtual OutputType Type() const noexcept = 0;
    [[nodiscard]] virtual Result<void> ExtractCPU(const ParticleBufferSoA& particles, const EffectInstanceState& inst,
                                                  RenderExtractionContext& ctx) noexcept = 0;
    [[nodiscard]] virtual Result<void> RecordGPU(rhi::BufferHandle gpuParticleBuf, rhi::BufferHandle indirectArgsBuf,
                                                 RenderContext& ctx) noexcept {
        (void)gpuParticleBuf;
        (void)indirectArgsBuf;
        (void)ctx;
        return Result<void>::Success();
    }
};

// Unified deterministic VFX simulation & pluggable extraction system (FX-01..05).
// Links ONLY nova_foundation and nova_rhi.
class VfxSystem {
public:
    VfxSystem() noexcept = default;
    ~VfxSystem() { Shutdown(); }
    VfxSystem(const VfxSystem&) = delete;
    VfxSystem& operator=(const VfxSystem&) = delete;
    VfxSystem(VfxSystem&&) noexcept = default;
    VfxSystem& operator=(VfxSystem&&) noexcept = default;

    [[nodiscard]] Result<void> Initialize(AllocatorContext allocator, const rhi::DeviceCaps& deviceCaps,
                                          uint32_t maxInstances = 64u) noexcept;
    void Shutdown() noexcept;

    [[nodiscard]] bool IsInitialized() const noexcept { return m_initialized; }

    // Capability binding (FX-05).
    void SetDeviceCaps(const rhi::DeviceCaps& deviceCaps) noexcept { m_deviceCaps = deviceCaps; }
    [[nodiscard]] const rhi::DeviceCaps& GetDeviceCaps() const noexcept { return m_deviceCaps; }
    [[nodiscard]] const SimCapabilityReport& LastCapabilityReport() const noexcept { return m_lastCapabilityReport; }

    // Emission suspension (e.g. during device-lost rebuild): preserves active particles/trails
    // while preventing new spawns, ribbon appends, burst backlogs, and cascade child spawns.
    void SetEmissionSuspended(bool suspended) noexcept { m_emissionSuspended = suspended; }
    [[nodiscard]] bool IsEmissionSuspended() const noexcept { return m_emissionSuspended; }

    // Monotonic non-wrapping 32-bit generation guard.
    [[nodiscard]] bool IsGenerationExhausted() const noexcept { return m_generationExhausted; }
    [[nodiscard]] uint32_t NextGeneration() const noexcept { return m_nextGeneration; }
    // Monotonically advances the generation floor forward (never backward) for boundary testing.
    [[nodiscard]] Result<void> AdvanceGenerationFloor(uint32_t nextGeneration) noexcept;

    // Pluggable output registration (FX-04). Non-owning borrowed pointers.
    [[nodiscard]] Result<void> RegisterOutput(IEffectOutput* output) noexcept;
    void UnregisterOutput(OutputType type) noexcept;
    [[nodiscard]] IEffectOutput* FindOutput(OutputType type) const noexcept;

    // World management (FX-04). Switching worlds clears all trails (and optionally destroys old-world instances)
    // and discards stale pending cascade events so zero stale trails or events leak across worlds.
    void SetActiveWorld(uint64_t worldKey, bool destroyPreviousWorldEffects = true) noexcept;
    [[nodiscard]] uint64_t ActiveWorldKey() const noexcept { return m_activeWorldKey; }
    void ClearAllTrails(uint64_t worldKey = 0u) noexcept;
    void ShiftOrigin(uint64_t worldKey, Vec3 delta) noexcept;

    // Effect instance lifecycle.
    [[nodiscard]] Result<EffectInstanceHandle> SpawnEffect(const CompiledEffectAsset& asset, uint64_t worldKey,
                                                           Vec3 worldPosition = Vec3{}, float worldRotation = 0.0f,
                                                           Vec2 worldScale = Vec2(1.0f, 1.0f)) noexcept;
    [[nodiscard]] Result<EffectInstanceHandle> SpawnEmitter(const CompiledEmitter& emitter, uint64_t worldKey,
                                                            Vec3 worldPosition = Vec3{}, float worldRotation = 0.0f,
                                                            Vec2 worldScale = Vec2(1.0f, 1.0f)) noexcept;
    // No handle escapes before publication. The generation is for building matching output bindings.
    [[nodiscard]] Result<uint32_t> PrepareSpawnEmitter(const CompiledEmitter& emitter, uint64_t worldKey,
                                                       Vec3 worldPosition) noexcept;
    [[nodiscard]] Result<uint32_t> PrepareSpawnEffect(const CompiledEffectAsset& asset, uint64_t worldKey,
                                                      Vec3 worldPosition) noexcept;
    [[nodiscard]] bool HasPreparedSpawn() const noexcept { return m_spawnCandidate.occupied; }
    [[nodiscard]] EffectInstanceHandle CommitPreparedSpawn() noexcept;
    void DiscardPreparedSpawn() noexcept;

    // Transactional in-place replacement (e.g. quality-tier rebuild). Builds full candidate before swap;
    // on any failure old instance remains intact. On success old handle becomes stale.
    [[nodiscard]] Result<EffectInstanceHandle> ReplaceEffect(EffectInstanceHandle handle,
                                                             const CompiledEffectAsset& asset) noexcept;
    [[nodiscard]] Result<EffectInstanceHandle> ReplaceEmitter(EffectInstanceHandle handle,
                                                              const CompiledEmitter& emitter) noexcept;

    // Fixed-step event deduplication for deterministic replay (prevents duplicate emission on re-simulation).
    [[nodiscard]] Result<EffectInstanceHandle> SpawnEffectOnceForStep(
        const CompiledEffectAsset& asset, uint64_t worldKey, uint64_t simTick, uint64_t eventKey,
        bool& outWasDuplicate, Vec3 worldPosition = Vec3{}, float worldRotation = 0.0f,
        Vec2 worldScale = Vec2(1.0f, 1.0f), uint64_t logicalKey = 0u) noexcept;
    [[nodiscard]] Result<EffectInstanceHandle> SpawnEmitterOnceForStep(
        const CompiledEmitter& emitter, uint64_t worldKey, uint64_t simTick, uint64_t eventKey,
        bool& outWasDuplicate, Vec3 worldPosition = Vec3{}, float worldRotation = 0.0f,
        Vec2 worldScale = Vec2(1.0f, 1.0f), uint64_t logicalKey = 0u) noexcept;
    [[nodiscard]] bool HasStepEventFired(uint64_t worldKey, uint64_t simTick, uint64_t eventKey) const noexcept;
    void ClearStepEventHistory(uint64_t worldKey = 0u) noexcept;

    // Logical fact-key tracking & replay reconciliation (docs/vfx.md §4).
    [[nodiscard]] Result<void> SetInstanceLogicalKey(EffectInstanceHandle handle, uint64_t logicalKey) noexcept;
    [[nodiscard]] Result<void> SetInstanceStableOrder(EffectInstanceHandle handle, uint64_t stableOrder) noexcept;
    [[nodiscard]] EffectInstanceHandle FindInstanceByLogicalKey(uint64_t worldKey, uint64_t logicalKey) const noexcept;
    [[nodiscard]] uint32_t ReconcileReplayInstances(uint64_t worldKey, Span<const uint64_t> activeLogicalKeys,
                                                    bool clearDisappearedParticlesAndTrails = true) noexcept;

    // Death-triggered sub-emitter cascade configuration & template registry (pure VFX, never writes back to gameplay).
    [[nodiscard]] Result<void> SetCascadeConfig(const CascadeConfig& config) noexcept;
    [[nodiscard]] CascadeConfig GetCascadeConfig() const noexcept { return m_cascadeConfig; }
    [[nodiscard]] Result<void> RegisterDeathSubEmitter(uint64_t key, const CompiledEmitter& emitter) noexcept;
    [[nodiscard]] Result<void> RegisterDeathSubEffect(uint64_t key, const CompiledEffectAsset& asset) noexcept;
    void UnregisterDeathSubEmitter(uint64_t key) noexcept;
    void ClearDeathSubEmitters() noexcept;
    void SetDeferCascadeConsumption(bool defer) noexcept { m_deferCascadeConsumption = defer; }
    [[nodiscard]] Result<void> FlushPendingDeathEvents() noexcept;
    [[nodiscard]] Span<const DeathEventRecord> PendingDeathEvents() const noexcept {
        return m_pendingDeathEvents.AsSpan();
    }
    [[nodiscard]] const CascadeCounters& GetCascadeCounters() const noexcept { return m_cascadeCounters; }
    void ResetCascadeCounters() noexcept { m_cascadeCounters = CascadeCounters{}; }

    [[nodiscard]] Result<void> SetEffectTransform(EffectInstanceHandle handle, Vec3 worldPosition,
                                                  float worldRotation = 0.0f,
                                                  Vec2 worldScale = Vec2(1.0f, 1.0f)) noexcept;
    [[nodiscard]] Result<void> SetEffectEmitting(EffectInstanceHandle handle, bool emitting) noexcept;
    [[nodiscard]] Result<void> SetEffectOverrides(EffectInstanceHandle handle,
                                                  const VfxInstanceOverrides& overrides) noexcept;
    [[nodiscard]] Result<void> TriggerEffectBurst(EffectInstanceHandle handle, uint32_t count,
                                                  uint32_t emitterIndex = UINT32_MAX) noexcept;
    [[nodiscard]] Result<VfxInstanceOverrides> GetEffectOverrides(EffectInstanceHandle handle) const noexcept;
    [[nodiscard]] Result<void> StopEffect(EffectInstanceHandle handle, bool clearParticlesAndTrails = true) noexcept;
    [[nodiscard]] Result<void> DestroyEffect(EffectInstanceHandle handle) noexcept;
    [[nodiscard]] bool IsAlive(EffectInstanceHandle handle) const noexcept;

    // Deterministic simulation tick (FX-03).
    // Pre-validates time, handles, spawn conversions, and counter overflows before mutating state.
    // Driven per simulation tick (NEVER per viewport). simSteps == 0 is a strict no-op.
    [[nodiscard]] Result<void> StepFixed(uint32_t simSteps, float fixedDt) noexcept;

    // Two-phase atomic fixed-step protocol (ADR-0018 / G10):
    // Separates fallible stepping/emission preparation from non-failing zero-alloc onCommit,
    // guarantees active snapshot is never corrupted on failure/rollback, and enforces single publish
    // per (worldKey, targetTick).
    // Between prepare and commit/discard, direct instance writes fail with InvalidState.
    // Bulk origin/trail/replay edits leave the snapshot unchanged; apply them outside this window.
    [[nodiscard]] Result<void> StageEffectTransform(EffectInstanceHandle handle, Vec3 worldPosition,
                                                    float worldRotation = 0.0f,
                                                    Vec2 worldScale = Vec2(1.0f, 1.0f)) noexcept;
    [[nodiscard]] Result<void> StageEffectEmitting(EffectInstanceHandle handle, bool emitting) noexcept;
    [[nodiscard]] Result<void> StageEffectOverrides(EffectInstanceHandle handle,
                                                    const VfxInstanceOverrides& overrides) noexcept;
    [[nodiscard]] Result<void> StageEffectBurst(EffectInstanceHandle handle, uint32_t count,
                                                uint32_t emitterIndex = UINT32_MAX) noexcept;
    [[nodiscard]] Result<void> PrepareFixedStep(uint64_t targetTick, float fixedDt) noexcept;
    [[nodiscard]] Result<void> PrepareFixedStepWithBursts(uint64_t targetTick, float fixedDt,
                                                          Span<const FixedStepBurst> bursts) noexcept;
    // Infallible, zero-allocation O(1) publish for non-failing onCommit. Returns false if no step is prepared.
    bool CommitPreparedStep() noexcept;
    // Discards staged step & transforms cleanly on rollback without mutating active snapshot.
    void DiscardPreparedStep() noexcept;

    [[nodiscard]] bool HasPreparedStep() const noexcept { return m_hasPreparedStep; }
    [[nodiscard]] uint64_t PreparedTargetTick() const noexcept { return m_preparedTargetTick; }
    [[nodiscard]] bool HasPublishedStepTick() const noexcept { return m_hasPublishedStepTick; }
    [[nodiscard]] uint64_t LastPublishedStepTick() const noexcept { return m_lastPublishedStepTick; }

    // Pure read-only per-viewport extraction (FX-03, FX-04).
    // Never mutates simulation state, particle counts, or RNG streams.
    [[nodiscard]] Result<void> Extract(RenderExtractionContext& ctx) const noexcept;

    // Records GPU outputs ONLY for instances whose resolved backend is GpuCompute (FX-05).
    [[nodiscard]] Result<uint32_t> RecordGpuOutputs(RenderContext& ctx, rhi::BufferHandle gpuParticleBuf,
                                                    rhi::BufferHandle indirectArgsBuf) const noexcept;

    // Inspection & verification accessors.
    [[nodiscard]] uint64_t SimulationTickCount() const noexcept { return m_simulationTick; }
    [[nodiscard]] uint32_t ActiveInstanceCount() const noexcept { return m_activeInstanceCount; }
    [[nodiscard]] const VfxStepCostStats& LastStepCost() const noexcept { return m_lastStepCost; }
    [[nodiscard]] const ParticleBufferSoA* TryGetParticleBuffer(EffectInstanceHandle handle,
                                                                uint32_t emitterIndex = 0u) const noexcept;
    [[nodiscard]] const RibbonTrailBuffer* TryGetRibbonTrail(EffectInstanceHandle handle,
                                                             uint32_t emitterIndex = 0u) const noexcept;
    [[nodiscard]] Result<EmitterBounds2D> TryGetEmitterWorldBounds(EffectInstanceHandle handle,
                                                                   uint32_t emitterIndex = 0u) const noexcept;
    [[nodiscard]] ResolvedSimBackend GetInstanceBackend(EffectInstanceHandle handle,
                                                        uint32_t emitterIndex = 0u) const noexcept;
    [[nodiscard]] Result<VfxInstanceTelemetry> QueryInstanceTelemetry(EffectInstanceHandle handle) const noexcept;
    [[nodiscard]] uint8_t GetInstanceCascadeDepth(EffectInstanceHandle handle) const noexcept;
    [[nodiscard]] uint64_t ComputeStateFingerprint(uint64_t seed = 0u) const noexcept;

private:
    struct FixedStepEventKey {
        uint64_t worldKey = 0u;
        uint64_t simTick = 0u;
        uint64_t eventKey = 0u;

        [[nodiscard]] constexpr bool operator==(const FixedStepEventKey& other) const noexcept {
            return worldKey == other.worldKey && simTick == other.simTick && eventKey == other.eventKey;
        }
    };

    struct DeathSubTemplate {
        uint64_t key = 0u;
        Array<CompiledEmitter> emitters;

        DeathSubTemplate() noexcept = default;
        ~DeathSubTemplate() = default;
        DeathSubTemplate(const DeathSubTemplate&) = delete;
        DeathSubTemplate& operator=(const DeathSubTemplate&) = delete;
        DeathSubTemplate(DeathSubTemplate&&) noexcept = default;
        DeathSubTemplate& operator=(DeathSubTemplate&&) noexcept = default;
    };

    struct BurstStyle {
        uint32_t tint = 0xFFFFFFFFu;
        float scale = 1.0f;
    };
    struct EmitterRuntime {
        Array<BurstStyle> burstStyles;
        CompiledEmitter compiled{};
        ResolvedSimBackend backend = ResolvedSimBackend::Cpu;
        ParticleBufferSoA buffer;
        RibbonTrailBuffer ribbon;
        Pcg32 rng;
        float spawnAccumulator = 0.0f;
        float elapsedTime = 0.0f;
        FixedArray<uint32_t, kMaxBurstsPerEmitter> burstCyclesFired{};
        EmitterBounds2D cachedBounds{};

        EmitterRuntime() noexcept = default;
        ~EmitterRuntime() = default;
        EmitterRuntime(const EmitterRuntime&) = delete;
        EmitterRuntime& operator=(const EmitterRuntime&) = delete;
        EmitterRuntime(EmitterRuntime&&) noexcept = default;
        EmitterRuntime& operator=(EmitterRuntime&&) noexcept = default;
    };

    struct EffectInstanceSlot {
        bool occupied = false;
        uint32_t generation = 0u;
        uint64_t instanceId = 0u;
        uint64_t worldKey = 0u;
        uint64_t logicalKey = 0u;
        uint64_t stableOrder = 0u;
        Vec3 worldPosition{};
        float worldRotation = 0.0f;
        Vec2 worldScale{1.0f, 1.0f};
        bool emitting = true;
        uint8_t cascadeDepth = 0u;
        bool autoRetire = false;
        VfxInstanceOverrides overrides{};
        uint64_t overrideRevision = 0u;
        Array<EmitterRuntime> emitters;

        EffectInstanceSlot() noexcept = default;
        ~EffectInstanceSlot() = default;
        EffectInstanceSlot(const EffectInstanceSlot&) = delete;
        EffectInstanceSlot& operator=(const EffectInstanceSlot&) = delete;
        EffectInstanceSlot(EffectInstanceSlot&&) noexcept = default;
        EffectInstanceSlot& operator=(EffectInstanceSlot&&) noexcept = default;
    };

    struct StagedTransformCmd {
        EffectInstanceHandle handle{};
        Vec3 worldPosition{};
        float worldRotation = 0.0f;
        Vec2 worldScale{1.0f, 1.0f};
    };

    struct StagedEmittingCmd {
        EffectInstanceHandle handle{};
        bool emitting = true;
    };

    struct StagedOverrideCmd {
        EffectInstanceHandle handle{};
        VfxInstanceOverrides overrides{};
    };

    struct StagedBurstCmd {
        EffectInstanceHandle handle{};
        uint32_t count = 0u;
        uint32_t emitterIndex = UINT32_MAX;
    };

    [[nodiscard]] Result<void> ValidateInstanceOverrides(const EffectInstanceSlot& slot,
                                                         const VfxInstanceOverrides& overrides) const noexcept;
    [[nodiscard]] EffectInstanceSlot* ResolveSlot(EffectInstanceHandle handle) noexcept;
    [[nodiscard]] const EffectInstanceSlot* ResolveSlot(EffectInstanceHandle handle) const noexcept;
    [[nodiscard]] Result<void> CloneLiveToStaged() noexcept;
    void SwapLiveAndStaged() noexcept;
    void ReleaseStagedSlots() noexcept;
    [[nodiscard]] Result<EffectInstanceHandle> SpawnCompiledSpan(Span<const CompiledEmitter> emitters,
                                                                 uint64_t worldKey, Vec3 worldPosition,
                                                                 float worldRotation, Vec2 worldScale,
                                                                 uint8_t cascadeDepth = 0u, bool autoRetire = false,
                                                                 uint64_t seedSalt = 0u,
                                                                 uint64_t logicalKey = 0u,
                                                                 bool deferPublication = false) noexcept;
    [[nodiscard]] Result<EffectInstanceHandle> ReplaceCompiledSpan(EffectInstanceHandle handle,
                                                                   Span<const CompiledEmitter> emitters) noexcept;
    [[nodiscard]] Result<void> ValidateStepPreconditions(uint32_t remainingSteps, float dt) const noexcept;
    void StageDeathEventsForStep(float dt) noexcept;
    void RetireExhaustedCascadeChildren() noexcept;
    void ConsumePendingDeathEventsInternal() noexcept;
    void PurgePendingEventsForWorld(uint64_t activeWorldKey) noexcept;
    void PurgePendingEventsForHandle(uint32_t slotIndex, uint32_t generation) noexcept;
    void RecordStepEventKey(uint64_t worldKey, uint64_t simTick, uint64_t eventKey) noexcept;
    void StepEmitterCpu(EffectInstanceSlot& slot, EmitterRuntime& runtime, uint32_t emitterIndex, float dt,
                        VfxStepCostStats& stepStats) noexcept;
    void SpawnAndInitParticle(const EffectInstanceSlot& slot, EmitterRuntime& runtime) noexcept;
    [[nodiscard]] Result<void> ApplyFixedStepBurst(const FixedStepBurst& burst) noexcept;
    void StepRibbonTrail(const EffectInstanceSlot& slot, EmitterRuntime& runtime, float dt,
                         VfxStepCostStats& stepStats) noexcept;
    void UpdateEmitterCachedBounds(EmitterRuntime& runtime) const noexcept;
    [[nodiscard]] EmitterBounds2D ComputeEmitterWorldBounds(const EffectInstanceSlot& slot,
                                                            const EmitterRuntime& runtime) const noexcept;
    void CollectActivePoolBytes(VfxStepCostStats& stats) const noexcept;
    void ReleaseSlot(EffectInstanceSlot& slot) noexcept;

    AllocatorContext m_allocator{};
    rhi::DeviceCaps m_deviceCaps{};
    SimCapabilityReport m_lastCapabilityReport{};
    EffectInstanceSlot m_spawnCandidate;
    SimCapabilityReport m_spawnCapability{};
    uint32_t m_spawnIndex = 0u;
    bool m_initialized = false;
    bool m_emissionSuspended = false;
    bool m_deferCascadeConsumption = false;
    // Survives Shutdown so a recycled slot cannot revive a previous world's handle.
    uint32_t m_nextGeneration = 1u;
    bool m_generationExhausted = false;
    uint64_t m_activeWorldKey = 1u;
    uint64_t m_simulationTick = 0u;
    uint64_t m_nextInstanceId = 1u;
    uint32_t m_activeInstanceCount = 0u;
    CascadeConfig m_cascadeConfig{};
    CascadeCounters m_cascadeCounters{};
    VfxStepCostStats m_lastStepCost{};

    FixedArray<IEffectOutput*, static_cast<size_t>(OutputType::Count)> m_outputs{};
    Array<EffectInstanceSlot> m_slots;
    Array<DeathEventRecord> m_pendingDeathEvents;
    Array<DeathSubTemplate> m_deathTemplates;
    Array<FixedStepEventKey> m_seenStepEvents;
    uint32_t m_seenStepEventCursor = 0u;

    // Two-phase atomic fixed-step staging state (lazily allocated on PrepareFixedStep).
    bool m_hasPreparedStep = false;
    uint64_t m_preparedTargetTick = 0u;
    bool m_hasPublishedStepTick = false;
    uint64_t m_lastPublishedStepTick = 0u;
    uint64_t m_lastPublishedWorldKey = 0u;
    Array<StagedTransformCmd> m_stagedTransforms;
    Array<StagedEmittingCmd> m_stagedEmitting;
    Array<StagedOverrideCmd> m_stagedOverrides;
    Array<StagedBurstCmd> m_stagedBursts;
    Array<EffectInstanceSlot> m_stagedSlots;
    Array<DeathEventRecord> m_stagedPendingDeathEvents;
    uint32_t m_stagedNextGeneration = 1u;
    bool m_stagedGenerationExhausted = false;
    uint64_t m_stagedNextInstanceId = 1u;
    uint32_t m_stagedActiveInstanceCount = 0u;
    uint64_t m_stagedSimulationTick = 0u;
    CascadeCounters m_stagedCascadeCounters{};
    SimCapabilityReport m_stagedCapabilityReport{};
    VfxStepCostStats m_stagedStepCost{};
};

} // namespace nova::vfx
