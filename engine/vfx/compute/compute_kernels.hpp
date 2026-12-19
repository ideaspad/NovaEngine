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

} // namespace nova::vfx::compute
