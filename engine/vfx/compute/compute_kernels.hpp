#pragma once

#include <stddef.h>
#include <stdint.h>

#include "compute_plan.hpp"
#include "compute_state_layout.hpp"
#include "compute_trail.hpp"
#include "device/handles.hpp"
#include "emitter.hpp"
#include "memory/allocator.hpp"
#include "sequence/array.hpp"
#include "sequence/error.hpp"
#include "sequence/span.hpp"
#include "sync/resource_state.hpp"

namespace nova::vfx::compute {

// Extended stage/access masks aligned bit-for-bit with P18 (board #37):
//   rhi::PipelineStage bits 0..8 + DrawIndirect = bit 9
//   rhi::AccessFlags bits 0..14 + HostRead = bit 15
enum class ComputeStageMask : uint64_t {
    None = 0u,
    VertexInput = static_cast<uint64_t>(rhi::PipelineStage::VertexInput),
    VertexShader = static_cast<uint64_t>(rhi::PipelineStage::VertexShader),
    FragmentShader = static_cast<uint64_t>(rhi::PipelineStage::FragmentShader),
    ComputeShader = static_cast<uint64_t>(rhi::PipelineStage::ComputeShader),
    Transfer = static_cast<uint64_t>(rhi::PipelineStage::Transfer),
    Host = static_cast<uint64_t>(rhi::PipelineStage::Host),
    DrawIndirect = UINT64_C(1) << 9,
};

[[nodiscard]] constexpr ComputeStageMask operator|(ComputeStageMask a, ComputeStageMask b) noexcept {
    return static_cast<ComputeStageMask>(static_cast<uint64_t>(a) | static_cast<uint64_t>(b));
}

enum class ComputeAccessMask : uint64_t {
    None = 0u,
    VertexBufferRead = static_cast<uint64_t>(rhi::AccessFlags::VertexBufferRead),
    UniformRead = static_cast<uint64_t>(rhi::AccessFlags::UniformRead),
    StorageRead = static_cast<uint64_t>(rhi::AccessFlags::StorageRead),
    StorageWrite = static_cast<uint64_t>(rhi::AccessFlags::StorageWrite),
    TransferRead = static_cast<uint64_t>(rhi::AccessFlags::TransferRead),
    TransferWrite = static_cast<uint64_t>(rhi::AccessFlags::TransferWrite),
    IndirectRead = static_cast<uint64_t>(rhi::AccessFlags::IndirectRead),
    HostRead = UINT64_C(1) << 15,
};

[[nodiscard]] constexpr ComputeAccessMask operator|(ComputeAccessMask a, ComputeAccessMask b) noexcept {
    return static_cast<ComputeAccessMask>(static_cast<uint64_t>(a) | static_cast<uint64_t>(b));
}

enum class ComputeKernelPassKind : uint8_t {
    UploadParams = 0u,
    AgeAndMark = 1u,
    PrefixScanLocal = 2u,
    PrefixScanBlocks = 3u,
    PrefixAddBack = 4u,
    StableCompact = 5u,
    NormalEmit = 6u,
    CascadeEmit = 7u,
    TrailUpdate = 8u,
    VisibleList = 9u,
    WriteIndirectArgs = 10u,
    WriteDrainSummary = 11u,
};

struct ComputeBarrierRecord {
    rhi::BufferHandle buffer{};
    uint64_t offsetBytes = 0u;
    uint64_t sizeBytes = 0u;
    uint64_t srcContentVersion = 0u;
    uint64_t dstContentVersion = 0u;
    ComputeStageMask srcStage = ComputeStageMask::None;
    ComputeStageMask dstStage = ComputeStageMask::None;
    ComputeAccessMask srcAccess = ComputeAccessMask::None;
    ComputeAccessMask dstAccess = ComputeAccessMask::None;
    bool externalRetain = false;
};

struct ComputeDispatchRecord {
    ComputeKernelPassKind passKind = ComputeKernelPassKind::AgeAndMark;
    uint32_t groupId = 0u;
    uint32_t emitterId = 0u;
    uint32_t workgroupSizeX = kDefaultWorkgroupSize;
    uint32_t dispatchGroupsX = 0u;
    uint32_t activeItems = 0u;
    bool outsideRenderPass = true;
    uint64_t substepIndex = 0u;
};

// Physics/appearance parameters for KernelAgeAndMark (evaluated per substep on GPU).
struct ComputeEmitterSimParams {
    uint32_t emitterId = 1u;
    uint32_t instanceOrder = 0u;
    uint32_t instanceGeneration = 1u;
    uint32_t playGeneration = 1u;
    uint8_t cascadeDepth = 0u;

    float stepDt = 1.0f / 120.0f;
    Vec2 gravity{0.0f, 0.0f};
    float drag = 0.0f;
    float speedLimit = 0.0f; // <= 0 disables speed clamping

    Vec2 baseSize{8.0f, 8.0f};
    uint32_t baseColorRGBA = 0xFFFFFFFFu;
    SizeOverLifeConfig sizeOverLife{};
    ColorOverLifeConfig colorOverLife{};
    AlphaOverLifeConfig alphaOverLife{};

    bool emitDeathEvents = false;
    uint32_t deathChildEmitterId = 0u;
    uint32_t deathSpawnCount = 0u;
    float deathInheritVelocity = 0.0f;
};

// Ordered normal spawn request for one substep (particle-compute.md §4.3).
struct ComputeSpawnRequest {
    Vec2 position{0.0f, 0.0f};
    Vec2 velocity{0.0f, 0.0f};
    float lifetime = 1.0f;
    uint32_t expireStepDelta = 1u;
    float rotation = 0.0f;
    float angularVelocity = 0.0f;
    Vec2 size{8.0f, 8.0f};
    uint32_t colorRGBA = 0xFFFFFFFFu;
    float custom1[4] = {0.0f, 0.0f, 0.0f, 0.0f};
    float custom2[4] = {0.0f, 0.0f, 0.0f, 0.0f};
};

// Frozen parent death snapshot captured BEFORE compaction/slot reuse (V01 step 32).
struct ComputeDeathEvent {
    uint32_t instanceOrder = 0u;
    uint32_t instanceGeneration = 0u;
    uint32_t playGeneration = 0u;
    uint32_t parentEmitterId = 0u;
    uint32_t childEmitterId = 0u;
    uint64_t parentBirthSeq = 0u;
    uint32_t triggerOrder = 0u;
    uint8_t childDepth = 1u;
    uint32_t spawnCount = 0u;
    float inheritVelocity = 0.0f;
    Vec2 lastAlivePosition{0.0f, 0.0f};
    Vec2 lastAliveVelocity{0.0f, 0.0f};
    uint32_t lastAliveColorRGBA = 0xFFFFFFFFu;
};

struct ComputeCascadeLimits {
    uint32_t maxQueueEvents = kMaxPendingDeathEvents; // 64
    uint8_t maxDepth = kMaxCascadeDepth;              // 2
    uint32_t maxStepQuota = kMaxPendingDeathEvents;   // project per-step quota
};

struct ComputeCascadeStats {
    uint64_t eventsCollected = 0u;
    uint64_t eventsAccepted = 0u;
    uint64_t childrenSpawned = 0u;
    uint64_t droppedQueueCap = 0u;
    uint64_t droppedDepthCap = 0u;
    uint64_t droppedStepQuota = 0u;
    uint64_t droppedPoolFull = 0u;
};

struct ComputeChildSpawnTemplate {
    float lifetime = 0.25f;
    uint32_t expireStepDelta = 30u;
    Vec2 baseVelocity{0.0f, 0.0f};
    Vec2 baseSize{3.0f, 3.0f};
    uint32_t baseColorRGBA = 0xFFFFFFFFu;
    float rotation = 0.0f;
    float angularVelocity = 0.0f;
};

enum class ComputeVisibleSortMode : uint8_t {
    None = 0u,
    AgeAscending = 1u,
    AgeDescending = 2u,
    DepthBackToFront = 3u,
};

struct ComputeVisibleListResult {
    Array<uint32_t> visibleIndices;
    uint32_t visibleCount = 0u;
    uint32_t culledCount = 0u;
    uint32_t overflowCount = 0u;

    ComputeVisibleListResult() noexcept = default;
    ~ComputeVisibleListResult() = default;
    ComputeVisibleListResult(const ComputeVisibleListResult&) = delete;
    ComputeVisibleListResult& operator=(const ComputeVisibleListResult&) = delete;
    ComputeVisibleListResult(ComputeVisibleListResult&&) noexcept = default;
    ComputeVisibleListResult& operator=(ComputeVisibleListResult&&) noexcept = default;

    [[nodiscard]] Result<void> Initialize(AllocatorContext allocator, uint32_t capacity) noexcept;
    void Clear() noexcept;
};

// Common output identity key (particle-runtime.md §3).
struct ComputeOutputCommonKey {
    uint64_t worldKey = 0u;
    uint64_t instanceId = 0u;
    uint32_t playGeneration = 0u;
    uint32_t groupId = 0u;
    uint32_t nodeId = 0u;
    uint32_t outputIndex = 0u;
    uint16_t viewportId = 1u;
    uint64_t targetVersion = 1u;
    int32_t sortSegment = 0;
    ComputeViewportRect2D clipRect{};
    uint64_t deviceGeneration = 1u;
    uint64_t layoutDigest = 0u;
    uint64_t leaseId = 1u;
};

// Direct instanced compute draw descriptor (particle-compute.md §5, particle-runtime.md §3).
// Never requires an indirect handle or synchronous CPU readback; VS checks instanceId < visibleCount.
struct ComputeDirectDrawDescriptor {
    ComputeOutputCommonKey key{};
    rhi::BufferHandle statePageBuffer{};
    uint64_t statePageOffsetBytes = 0u;
    uint64_t statePageSizeBytes = 0u;
    uint64_t stateBufferTotalBytes = 0u;

    rhi::BufferHandle visibleIndexBuffer{};
    uint64_t visibleOffsetBytes = 0u;
    uint64_t visibleSizeBytes = 0u;
    uint64_t visibleBufferTotalBytes = 0u;

    uint32_t indexCountPerInstance = 6u;
    uint32_t drawInstanceUpperBound = 0u; // Fixed capacity upper bound
    uint32_t gpuValidCount = 0u;          // Diagnostic mirror of GPU visible count
    uint32_t emptyInstanceVertexCost = 0u;
    bool hasStateWriteToVsReadBarrier = false;
};

// Single DrawIndexedIndirect compute draw descriptor (particle-compute.md §5, particle-runtime.md §3).
struct ComputeIndirectDrawDescriptor {
    ComputeDirectDrawDescriptor direct{};
    rhi::BufferHandle indirectArgsBuffer{};
    uint64_t indirectArgsOffsetBytes = 0u;
    uint64_t indirectArgsRangeBytes = sizeof(DrawIndexedIndirectArgs); // 20 bytes
    uint64_t indirectBufferTotalBytes = 0u;
    uint32_t visibleCapacity = 0u;
    uint32_t visibleOverflowCount = 0u;
    DrawIndexedIndirectArgs args{}; // (indexCount, instanceCount, firstIndex, 0, 0)
    bool hasComputeToIndirectBarrier = false;
};

[[nodiscard]] constexpr uint32_t ComputeWorkgroupCount(uint32_t itemCount, uint32_t workgroupSize) noexcept {
    if (itemCount == 0u || workgroupSize == 0u) {
        return 0u;
    }
    return (itemCount + workgroupSize - 1u) / workgroupSize;
}

// Pass 1: Aging & Alive Marking on StatePageBuffer.
// Produces aliveBits[0..prevAlive) and updated stagingRecords[0..prevAlive), and appends
// frozen last-alive death snapshots to outDeathEvents when emitDeathEvents is true.
[[nodiscard]] Result<uint32_t> KernelAgeAndMark(const StatePageBuffer& readPage, const ComputeEmitterSimParams& params,
                                                uint64_t currentStep, Array<uint32_t>& outAliveBits,
                                                Array<ComputeParticleRecord>& outStagingRecords,
                                                Array<ComputeDeathEvent>& outDeathEvents) noexcept;

// Pass 2: Deterministic hierarchical workgroup exclusive prefix scan (zero atomics!).
// Tail elements beyond flags.Size() are padded with 0; block sums are scanned recursively.
[[nodiscard]] Result<uint32_t> KernelExclusivePrefixScan(Span<const uint32_t> flags, uint32_t workgroupSize,
                                                         AllocatorContext allocator,
                                                         Array<uint32_t>& outExclusivePrefix,
                                                         uint32_t* outBlockPassCount = nullptr) noexcept;

// Pass 3: Stable compaction scattering surviving stagingRecords into writePage in exact birth order.
[[nodiscard]] Result<uint32_t> KernelStableCompact(const StatePageBuffer& readPage,
                                                   Span<const uint32_t> aliveBits,
                                                   Span<const uint32_t> exclusivePrefix,
                                                   Span<const ComputeParticleRecord> stagingRecords,
                                                   uint64_t currentStep, StatePageBuffer& writePage) noexcept;

// Host preflight check verifying nextBirthSeq + upperBoundAccepted cannot wrap UINT64_MAX.
[[nodiscard]] Result<void> PreflightBirthSequenceNoWrap(uint64_t currentNextBirthSeq,
                                                        uint64_t upperBoundAccepted) noexcept;

// Pass 4: Ordered normal emission appended at substep end with age 0 (not integrated this substep).
// Overflow requests increment stepDropped without consuming nextBirthSeq.
[[nodiscard]] Result<uint32_t> KernelNormalEmit(StatePageBuffer& writePage, Span<const ComputeSpawnRequest> requests,
                                                uint64_t currentStep, uint64_t& outDroppedThisStep) noexcept;

// Pass 5: Bounded sub-emitter cascade collection & emission into target child StatePageBuffer.
// Enforces canonical event order, queue cap (64), depth cap (2), step quota, and remaining child capacity.
// Created children have age 0 and are NOT stepped until the next substep.
[[nodiscard]] Result<uint32_t> KernelCascadeCollectAndEmit(Span<const ComputeDeathEvent> rawEvents,
                                                           uint32_t targetChildEmitterId,
                                                           const ComputeChildSpawnTemplate& childTemplate,
                                                           const ComputeCascadeLimits& limits, uint64_t currentStep,
                                                           AllocatorContext allocator, StatePageBuffer& childWritePage,
                                                           ComputeCascadeStats& inOutStats) noexcept;

// Pass 6: Per-viewport visible list generation via exclusive prefix scan + optional stable sort.
[[nodiscard]] Result<void> KernelBuildVisibleList(const StatePageBuffer& finalPage,
                                                  const ComputeViewportRect2D& viewport, Vec2 localSpaceOffset,
                                                  bool localSpace, uint64_t currentStep, float stepDt,
                                                  ComputeVisibleSortMode sortMode, uint32_t workgroupSize,
                                                  AllocatorContext allocator,
                                                  ComputeVisibleListResult& outVisible) noexcept;

// Builds a Direct Instanced draw descriptor from final state & visible list.
[[nodiscard]] ComputeDirectDrawDescriptor BuildComputeDirectDrawDescriptor(
    const ComputeOutputCommonKey& key, rhi::BufferHandle stateBuf, uint64_t stateOffset, uint64_t stateSize,
    uint64_t stateTotalBytes, rhi::BufferHandle visibleBuf, uint64_t visibleOffset, uint64_t visibleSize,
    uint64_t visibleTotalBytes, uint32_t emitterCapacity, uint32_t visibleCount,
    bool hasStateWriteToVsReadBarrier) noexcept;

// Builds a Single DrawIndexedIndirect descriptor, clamping instanceCount to visibleCapacity
// and explicitly writing 0 when zero particles are visible (never reusing stale non-zero counts).
[[nodiscard]] ComputeIndirectDrawDescriptor BuildComputeIndirectDrawDescriptor(
    const ComputeDirectDrawDescriptor& direct, rhi::BufferHandle indirectBuf, uint64_t indirectOffset,
    uint64_t indirectTotalBytes, uint32_t visibleCapacity, uint32_t requestedVisibleCount,
    bool hasComputeToIndirectBarrier) noexcept;

// Preflight validation for Direct and Single-Indirect compute draw descriptors (particle-compute.md §5 & §6).
[[nodiscard]] Result<void> PreflightComputeDirectDraw(const ComputeDirectDrawDescriptor& desc,
                                                      const ComputeDeviceCapabilities& caps,
                                                      uint64_t expectedLayoutDigest) noexcept;

[[nodiscard]] Result<void> PreflightComputeIndirectDraw(const ComputeIndirectDrawDescriptor& desc,
                                                        const ComputeDeviceCapabilities& caps,
                                                        uint64_t expectedLayoutDigest) noexcept;

// ============================================================================
// Wave 3 GPU Compute Shader Feature Parity Descriptors & Uniform Packing
//   - Per-instance dynamic overrides (tintColorRGBA, uniformScale, emissionRateScale, simSpaceFlags)
//   - Velocity-aligned stretch billboard & flipbook atlas UV stepping
//   - 2-level death-cascade dispatch parameters & fan-out clamping
// ============================================================================

inline constexpr uint32_t kComputeSimUniformsBytes = 128u;
inline constexpr uint32_t kComputeDrawUniformsBytes = 96u;
inline constexpr uint32_t kComputeMaxCascadeLevels = kMaxCascadeDepth; // 2
inline constexpr uint32_t kComputeDefaultMaxCascadeFanOutPerStep = 256u;
inline constexpr uint32_t kComputeRngChannelFlipbookStart = 17u;

enum ComputeSimSpaceFlags : uint32_t {
    ComputeSimSpace_World = 0u,
    ComputeSimSpace_Local = 1u << 0u,
    ComputeSimFlag_TintOverride = 1u << 1u,
    ComputeSimFlag_UniformScaleOverride = 1u << 2u,
    ComputeSimFlag_EmissionRateScaleOverride = 1u << 3u,
    ComputeSimFlag_CascadeEnabled = 1u << 4u,
    ComputeSimFlag_AllKnown = (1u << 5u) - 1u,
};

enum ComputeDrawFeatureFlags : uint32_t {
    ComputeDrawFeature_None = 0u,
    ComputeDrawFeature_TintOverride = 1u << 0u,
    ComputeDrawFeature_UniformScale = 1u << 1u,
    ComputeDrawFeature_VelocityStretch = 1u << 2u,
    ComputeDrawFeature_Flipbook = 1u << 3u,
    ComputeDrawFeature_FlipbookLoop = 1u << 4u,
    ComputeDrawFeature_FlipbookUseFps = 1u << 5u,
    ComputeDrawFeature_FlipbookRandomStart = 1u << 6u,
    ComputeDrawFeature_LocalSpace = 1u << 7u,
    ComputeDrawFeature_AllKnown = (1u << 8u) - 1u,
};

// Per-instance dynamic overrides matching CPU (VfxCpuRuntimeOverrides) and Analytic semantics.
struct ComputeDynamicOverrides {
    uint32_t tintColorRGBA = 0xFFFFFFFFu;
    float uniformScale = 1.0f;
    float emissionRateScale = 1.0f;
    uint32_t simSpaceFlags = ComputeSimSpace_World;
    Vec2 localSpaceOrigin{0.0f, 0.0f};

    [[nodiscard]] constexpr bool IsDefault() const noexcept {
        return tintColorRGBA == 0xFFFFFFFFu && uniformScale == 1.0f && emissionRateScale == 1.0f &&
               simSpaceFlags == ComputeSimSpace_World && localSpaceOrigin.x == 0.0f && localSpaceOrigin.y == 0.0f;
    }
};

// Velocity-aligned stretched billboard configuration for Compute draw shader.
struct ComputeStretchBillboardConfig {
    bool enabled = false;
    float lengthScale = 1.0f; // Base length multiplier along velocity axis (>= 0)
    float speedScale = 0.0f;  // Extra length multiplier per unit speed (>= 0)
    float maxStretch = 0.0f;  // Optional upper cap on stretch factor (0 = unclamped)
};

// Flipbook / texture atlas UV stepping configuration for Compute draw shader.
struct ComputeFlipbookConfig {
    uint16_t cols = 1u;
    uint16_t rows = 1u;
    uint16_t frameCount = 1u;
    uint16_t startFrame = 0u;
    float fps = 0.0f;              // 0 = normalized age over life; >0 = FPS mode
    bool loop = true;              // true = wrap modulo frameCount; false = clamp to last frame
    bool randomStartFrame = false; // Deterministic per-particle offset via RNG channel 17
};

// Exact 128-byte std140/cbuffer struct matching SimUniforms in particle_compute_kernels.slang.
// Bytes 0..79 preserve the legacy P19/P24 layout bit-for-bit.
struct alignas(16) ComputeSimUniformsGpu {
    uint32_t capacity = 0u;
    uint32_t substepLow = 0u;
    uint32_t substepHigh = 0u;
    uint32_t workgroupSize = kDefaultWorkgroupSize;
    float stepDt = 1.0f / 120.0f;
    float drag = 0.0f;
    float speedLimit = 0.0f;
    uint32_t flags = 0u;
    float gravityX = 0.0f;
    float gravityY = 0.0f;
    float viewportMinX = 0.0f;
    float viewportMinY = 0.0f;
    float viewportMaxX = 0.0f;
    float viewportMaxY = 0.0f;
    uint32_t emitterId = 0u;
    uint32_t playGeneration = 0u;
    uint32_t spawnRequestCount = 0u;
    uint32_t blockCount = 1u;
    uint32_t pad1 = 0u;
    uint32_t pad2 = 0u;
    // Wave 3 Dynamic Override & 2-Level Cascade Extension (offsets 80..127)
    uint32_t tintColorRGBA = 0xFFFFFFFFu;
    float uniformScale = 1.0f;
    float emissionRateScale = 1.0f;
    uint32_t simSpaceFlags = ComputeSimSpace_World;
    uint32_t cascadeDepth = 0u;
    uint32_t cascadeMaxDepth = kComputeMaxCascadeLevels;
    uint32_t cascadeSpawnCount = 0u;
    uint32_t cascadeMaxFanOut = kComputeDefaultMaxCascadeFanOutPerStep;
    uint32_t cascadeChildEmitterId = 0u;
    float cascadeInheritVel = 0.0f;
    float localSpaceOriginX = 0.0f;
    float localSpaceOriginY = 0.0f;
};
static_assert(sizeof(ComputeSimUniformsGpu) == kComputeSimUniformsBytes, "ComputeSimUniformsGpu must be 128 B");
static_assert(alignof(ComputeSimUniformsGpu) == 16u, "ComputeSimUniformsGpu must be 16-byte aligned");
static_assert(offsetof(ComputeSimUniformsGpu, tintColorRGBA) == 80u);
static_assert(offsetof(ComputeSimUniformsGpu, uniformScale) == 84u);
static_assert(offsetof(ComputeSimUniformsGpu, emissionRateScale) == 88u);
static_assert(offsetof(ComputeSimUniformsGpu, simSpaceFlags) == 92u);
static_assert(offsetof(ComputeSimUniformsGpu, cascadeDepth) == 96u);
static_assert(offsetof(ComputeSimUniformsGpu, cascadeMaxDepth) == 100u);
static_assert(offsetof(ComputeSimUniformsGpu, cascadeSpawnCount) == 104u);
static_assert(offsetof(ComputeSimUniformsGpu, cascadeMaxFanOut) == 108u);
static_assert(offsetof(ComputeSimUniformsGpu, cascadeChildEmitterId) == 112u);
static_assert(offsetof(ComputeSimUniformsGpu, cascadeInheritVel) == 116u);
static_assert(offsetof(ComputeSimUniformsGpu, localSpaceOriginX) == 120u);
static_assert(offsetof(ComputeSimUniformsGpu, localSpaceOriginY) == 124u);

// Exact 96-byte std140/cbuffer struct matching ComputeDrawUniforms in particle_compute_draw.slang.
// Bytes 0..31 preserve the legacy P19/P24 DrawUniformsGpu layout bit-for-bit.
struct alignas(16) ComputeDrawUniformsGpu {
    float viewportOriginX = 0.0f;
    float viewportOriginY = 0.0f;
    float viewportSizeX = 64.0f;
    float viewportSizeY = 64.0f;
    uint32_t useVisibleIndices = 0u;
    uint32_t visibleCountOverride = 0u;
    uint32_t drawFeatureFlags = ComputeDrawFeature_None;
    uint32_t substepLow = 0u;
    uint32_t tintColorRGBA = 0xFFFFFFFFu;
    float uniformScale = 1.0f;
    float emissionRateScale = 1.0f;
    uint32_t simSpaceFlags = ComputeSimSpace_World;
    float localSpaceOriginX = 0.0f;
    float localSpaceOriginY = 0.0f;
    float stretchLengthScale = 1.0f;
    float stretchSpeedScale = 0.0f;
    float stretchMaxStretch = 0.0f;
    float flipbookFps = 0.0f;
    float stepDt = 1.0f / 120.0f;
    uint32_t flipbookColsRows = 0x00010001u;
    uint32_t flipbookFramesStart = 1u;
    uint32_t emitterId = 0u;
    uint32_t instanceSeedLow = 0u;
    uint32_t instanceSeedHigh = 0u;
};
static_assert(sizeof(ComputeDrawUniformsGpu) == kComputeDrawUniformsBytes, "ComputeDrawUniformsGpu must be 96 B");
static_assert(alignof(ComputeDrawUniformsGpu) == 16u, "ComputeDrawUniformsGpu must be 16-byte aligned");
static_assert(offsetof(ComputeDrawUniformsGpu, drawFeatureFlags) == 24u);
static_assert(offsetof(ComputeDrawUniformsGpu, substepLow) == 28u);
static_assert(offsetof(ComputeDrawUniformsGpu, tintColorRGBA) == 32u);
static_assert(offsetof(ComputeDrawUniformsGpu, uniformScale) == 36u);
static_assert(offsetof(ComputeDrawUniformsGpu, emissionRateScale) == 40u);
static_assert(offsetof(ComputeDrawUniformsGpu, simSpaceFlags) == 44u);
static_assert(offsetof(ComputeDrawUniformsGpu, localSpaceOriginX) == 48u);
static_assert(offsetof(ComputeDrawUniformsGpu, stretchLengthScale) == 56u);
static_assert(offsetof(ComputeDrawUniformsGpu, stretchSpeedScale) == 60u);
static_assert(offsetof(ComputeDrawUniformsGpu, stretchMaxStretch) == 64u);
static_assert(offsetof(ComputeDrawUniformsGpu, flipbookFps) == 68u);
static_assert(offsetof(ComputeDrawUniformsGpu, stepDt) == 72u);
static_assert(offsetof(ComputeDrawUniformsGpu, flipbookColsRows) == 76u);
static_assert(offsetof(ComputeDrawUniformsGpu, flipbookFramesStart) == 80u);
static_assert(offsetof(ComputeDrawUniformsGpu, emitterId) == 84u);
static_assert(offsetof(ComputeDrawUniformsGpu, instanceSeedLow) == 88u);
static_assert(offsetof(ComputeDrawUniformsGpu, instanceSeedHigh) == 92u);

// 2-level death-cascade dispatch configuration & resolved per-level parameters.
struct ComputeCascadeLevelInput {
    uint8_t cascadeDepth = 1u; // 1 (root -> child) or 2 (child -> grandchild)
    uint32_t parentEmitterId = 0u;
    uint32_t childEmitterId = 0u;
    uint32_t incomingDeathEventCount = 0u;
    uint32_t spawnCountPerDeath = 0u;
    uint32_t childRemainingCapacity = 0u;
    float inheritVelocity = 0.0f;
};

struct ComputeCascadeDispatchLimits {
    uint8_t maxDepth = kComputeMaxCascadeLevels;
    uint32_t maxQueueEventsPerLevel = kMaxPendingDeathEvents;
    uint32_t maxFanOutPerLevel = kComputeDefaultMaxCascadeFanOutPerStep;
    uint32_t maxTotalFanOutPerStep = kComputeDefaultMaxCascadeFanOutPerStep;
    uint32_t workgroupSizeX = kDefaultWorkgroupSize;
};

struct ComputeCascadeLevelDispatchParams {
    uint8_t cascadeDepth = 1u;
    uint32_t parentEmitterId = 0u;
    uint32_t childEmitterId = 0u;
    uint32_t boundedDeathEventCount = 0u;
    uint32_t spawnCountPerDeath = 0u;
    uint32_t effectiveFanOutCap = 0u;
    uint32_t childRemainingCapacity = 0u;
    uint32_t workgroupSizeX = kDefaultWorkgroupSize;
    float inheritVelocity = 0.0f;

    uint64_t rawRequestedChildren = 0u;
    uint32_t fanOutClampedChildren = 0u;
    uint32_t acceptedChildren = 0u;
    uint32_t droppedQueueEvents = 0u;
    uint64_t droppedFanOutChildren = 0u;
    uint32_t droppedPoolFullChildren = 0u;
    uint32_t dispatchGroupsX = 0u;
    bool clamped = false;
};

struct ComputeCascadeDispatchPlan {
    FixedArray<ComputeCascadeLevelDispatchParams, kComputeMaxCascadeLevels> levels{};
    uint32_t levelCount = 0u;
    uint32_t totalAcceptedChildren = 0u;
    uint64_t totalDroppedFanOutChildren = 0u;
    uint32_t totalDroppedPoolFullChildren = 0u;
    uint32_t totalDispatchGroups = 0u;
    bool anyLevelClamped = false;
};

// CPU reference evaluation results matching particle_compute_draw.slang math bit-consistently.
struct ComputeStretchEvalResult {
    Vec2 effectiveSize{0.0f, 0.0f};
    float axisCos = 1.0f;
    float axisSin = 0.0f;
    float stretchFactor = 1.0f;
    bool velocityAligned = false;
};

struct ComputeFlipbookEvalResult {
    bool active = false;
    uint32_t frameIndex = 0u;
    uint32_t cellIndex = 0u;
    uint32_t col = 0u;
    uint32_t row = 0u;
    Vec2 uvMin{0.0f, 0.0f};
    Vec2 uvMax{1.0f, 1.0f};
};

// Validation & uniform packing helpers.
[[nodiscard]] Result<void> ValidateComputeDynamicOverrides(const ComputeDynamicOverrides& overrides) noexcept;
[[nodiscard]] Result<void> ValidateComputeStretchBillboard(const ComputeStretchBillboardConfig& config) noexcept;
[[nodiscard]] Result<void> ValidateComputeFlipbook(const ComputeFlipbookConfig& config) noexcept;

[[nodiscard]] uint32_t ScaleComputeSpawnCount(uint32_t baseCount, float emissionRateScale,
                                              bool rateScaleEnabled) noexcept;
[[nodiscard]] uint32_t ModulateComputeColorRGBA8(uint32_t baseRGBA, uint32_t tintRGBA) noexcept;

[[nodiscard]] Result<void> PackComputeSimUniforms(
    const ComputeEmitterSimParams& params, const ComputeDynamicOverrides& overrides, uint32_t capacity,
    uint64_t substepIndex, uint32_t workgroupSize, uint32_t flags, uint32_t spawnRequestCount, uint32_t blockCount,
    const ComputeViewportRect2D& viewport, ComputeSimUniformsGpu& outUniforms,
    const ComputeCascadeLevelDispatchParams* cascadeLevel = nullptr) noexcept;

[[nodiscard]] Result<void> PackComputeDrawUniforms(
    const ComputeViewportRect2D& viewport, bool useVisibleIndices, uint32_t visibleCountOverride, uint64_t substepIndex,
    float stepDt, uint32_t emitterId, uint64_t instanceSeed, const ComputeDynamicOverrides& overrides,
    const ComputeStretchBillboardConfig& stretch, const ComputeFlipbookConfig& flipbook,
    ComputeDrawUniformsGpu& outUniforms) noexcept;

// Builds a bounded 2-level death-cascade dispatch plan enforcing depth <= 2, queue cap, and fan-out caps.
[[nodiscard]] Result<void> BuildTwoLevelCascadeDispatchPlan(Span<const ComputeCascadeLevelInput> levelInputs,
                                                            const ComputeCascadeDispatchLimits& limits,
                                                            ComputeCascadeDispatchPlan& outPlan) noexcept;

[[nodiscard]] ComputeDispatchRecord BuildCascadeLevelDispatchRecord(const ComputeCascadeLevelDispatchParams& level,
                                                                    uint32_t groupId, uint64_t substepIndex) noexcept;

// Reference math evaluators matching particle_compute_draw.slang.
[[nodiscard]] ComputeStretchEvalResult EvaluateComputeStretchBillboard(
    Vec2 baseSize, Vec2 velocity, float fallbackRotationRad, float uniformScale,
    const ComputeStretchBillboardConfig& config) noexcept;

[[nodiscard]] ComputeFlipbookEvalResult EvaluateComputeFlipbook(const ComputeFlipbookConfig& config, float ageSec,
                                                                float normalizedAge, uint64_t instanceSeed,
                                                                uint32_t emitterId, uint64_t birthSeq) noexcept;

[[nodiscard]] Vec2 ApplyComputeFlipbookUv(const ComputeFlipbookEvalResult& eval, Vec2 cornerUv) noexcept;

} // namespace nova::vfx::compute
