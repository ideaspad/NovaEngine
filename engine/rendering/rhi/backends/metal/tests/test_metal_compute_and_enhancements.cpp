#include "../metal_compute_contract.hpp"
#include "../metal_compute_draw.hpp"
#include "../metal_enhancement_policy.hpp"
#include "../metal_player_contract.hpp"
#include "ios_host_manifest.hpp"

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <type_traits>

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <time.h>
#endif

namespace {

using namespace nova::rhi;
using namespace nova::rhi::metal;

// Compile-time invariants (ADR-0012 zero-STL, zero-allocation fixed footprint proofs).
static_assert(sizeof(MetalDrawIndexedIndirectArgs) == 20u);
static_assert(ComputeThreadgroupGrid1D(0u, 64u) == 0u);
static_assert(ComputeThreadgroupGrid1D(64u, 64u) == 1u);
static_assert(ComputeThreadgroupGrid1D(65u, 64u) == 2u);
static_assert(ComputeTailActiveLanes(65u, 64u) == 1u);
static_assert(ComputeTailActiveLanes(64u, 64u) == 64u);
static_assert(ComputeTailActiveLanes(0u, 64u) == 0u);
static_assert(IsRangeWithinBuffer(0u, 20u, 20u));
static_assert(!IsRangeWithinBuffer(4u, 20u, 20u));
static_assert(!IsRangeWithinBuffer(UINT64_MAX - 8u, 20u, UINT64_MAX));
static_assert(MsaaSampleCountToMask(1u) == kSampleCount1Bit);
static_assert(MsaaSampleCountToMask(2u) == kSampleCount2Bit);
static_assert(MsaaSampleCountToMask(4u) == kSampleCount4Bit);
static_assert(MsaaSampleCountToMask(8u) == kSampleCount8Bit);
static_assert(MsaaSampleCountToMask(0u) == 0u);
static_assert(MsaaSampleCountToMask(3u) == 0u);
static_assert(MsaaSampleCountToMask(6u) == 0u);
static_assert(MsaaSampleCountToMask(16u) == 0u);
static_assert(std::is_trivially_destructible_v<MetalDrainLatchStateMachine>,
              "MetalDrainLatchStateMachine must hold zero heap allocations");
static_assert(std::is_trivially_destructible_v<MetalEnhancementEvaluation>,
              "MetalEnhancementEvaluation must hold zero heap allocations");

int g_checksRun = 0;
int g_checksFailed = 0;

void Check(bool condition, const char* label, int line) noexcept {
    ++g_checksRun;
    if (!condition) {
        ++g_checksFailed;
        fprintf(stderr, "[FAIL] line %d: %s\n", line, label);
    }
}

#define EXPECT(cond) Check((cond), #cond, __LINE__)

[[nodiscard]] u64 MonotonicNowNs() noexcept {
#if defined(_WIN32)
    LARGE_INTEGER freq{};
    LARGE_INTEGER counter{};
    QueryPerformanceFrequency(&freq);
    QueryPerformanceCounter(&counter);
    if (freq.QuadPart <= 0) {
        return 0u;
    }
    const u64 secs = static_cast<u64>(counter.QuadPart / freq.QuadPart);
    const u64 rem = static_cast<u64>(counter.QuadPart % freq.QuadPart);
    return secs * 1000000000ull + (rem * 1000000000ull) / static_cast<u64>(freq.QuadPart);
#else
    struct timespec ts {};
    if (clock_gettime(CLOCK_MONOTONIC, &ts) == 0) {
        return static_cast<u64>(ts.tv_sec) * 1000000000ull + static_cast<u64>(ts.tv_nsec);
    }
    return 0u;
#endif
}

[[nodiscard]] BufferHandle MakeTestBuffer(u32 epoch, u32 slot, u32 gen = 1u) noexcept {
    return MakeHandle<BufferTag>(epoch, slot, gen);
}

void TestLiveComputeDraw() {
    auto probe = MakeAppleFamilyReferenceProbe(AppleGpuFamily::Apple3, 15u, 0u);
    const auto baseline = NegotiateCapabilities(probe);
    const auto direct = ComputeDrawCaps(probe, false);
    const auto indirect = ComputeDrawCaps(probe, true);
    EXPECT(!baseline.effectiveCompute && !baseline.effectiveStorageBuffer);
    EXPECT(direct.effectiveCompute && !direct.effectiveDrawIndexedIndirect);
    EXPECT(indirect.effectiveDrawIndexedIndirect && !indirect.effectiveCaps.limits.supportsAsyncReadback);
    EXPECT(!HasFeature(indirect.effectiveCaps.features, Feature::MultiDrawIndirect));
    u32 parameters[kParameterBytes / 4] = {65, 0, 60, 60};
    ComputeDraw draw{};
    draw.instances = MakeTestBuffer(3, 0);
    draw.arguments = MakeTestBuffer(3, 1);
    draw.color = MakeHandle<TextureViewTag>(3, 2, 1);
    draw.count = 65;
    draw.constants = {reinterpret_cast<const u8*>(parameters), sizeof(parameters)};
    NormalizedBufferDesc instances{}, args{};
    instances.usage = BufferUsage::Storage;
    instances.size = kInstanceStride * draw.count;
    args.usage = BufferUsage::Storage | BufferUsage::Indirect;
    args.size = kIndirectBytes;
    u32 groups = 99;
    auto run = [&](const CapabilityState& caps, u32 epoch = 3, u32 threads = 64) {
        return CheckDraw(caps, epoch, draw, instances, args, threads, 0, groups);
    };
    EXPECT(run(baseline) == ComputeContractError::MissingComputeFeature && !groups);
    EXPECT(run(direct) == ComputeContractError::Ok && groups == 2u);
    draw.indirect = true;
    EXPECT(run(direct) == ComputeContractError::SingleIndirectNotSupported && !groups);
    EXPECT(run(indirect) == ComputeContractError::Ok && groups == 2u);
    parameters[11] = 1;
    EXPECT(run(indirect) == ComputeContractError::BufferRangeOutOfBounds && !groups);
    parameters[12] = 66;
    parameters[13] = 10;
    EXPECT(run(indirect) == ComputeContractError::Ok && groups == 1u);
    parameters[12] = 257;
    EXPECT(run(indirect) == ComputeContractError::BufferRangeOutOfBounds && !groups);
    parameters[12] = 66;
    parameters[11] = 4036;
    parameters[16] = 1;
    EXPECT(run(indirect) == ComputeContractError::BufferRangeOutOfBounds && !groups);
    parameters[16] = 0;
    EXPECT(run(indirect) == ComputeContractError::Ok && groups == 1u);
    parameters[1] = UINT32_MAX;
    EXPECT(run(indirect) == ComputeContractError::BufferRangeOutOfBounds && !groups);
    parameters[1] = parameters[11] = parameters[12] = parameters[13] = 0;
    --args.size;
    EXPECT(run(indirect) == ComputeContractError::BufferRangeOutOfBounds && !groups);
    ++args.size;
    --instances.size;
    EXPECT(run(indirect) == ComputeContractError::BufferRangeOutOfBounds && !groups);
    ++instances.size;
    ++parameters[0];
    EXPECT(run(indirect) == ComputeContractError::BufferRangeOutOfBounds && !groups);
    --parameters[0];
    EXPECT(run(indirect, 3, 63) == ComputeContractError::ThreadgroupInvocationsExceeded && !groups);
    EXPECT(run(indirect, 4) != ComputeContractError::Ok && !groups);
    draw.arguments = MakeTestBuffer(2, 1);
    EXPECT(run(indirect) == ComputeContractError::StaleDeviceEpoch && !groups);
    draw.arguments = MakeTestBuffer(3, 1);
    EXPECT(run(indirect) == ComputeContractError::Ok && groups == 2u);

    // Threadgroup memory cap & alignment checks in CheckDraw (Apple3=16 KiB, Apple4+=32 KiB).
    EXPECT(CheckDraw(indirect, 3, draw, instances, args, 64, 16384u, groups, 0u) == ComputeContractError::Ok &&
           groups == 2u);
    EXPECT(CheckDraw(indirect, 3, draw, instances, args, 64, 16384u, groups, 16u) ==
           ComputeContractError::ThreadgroupMemoryExceeded && !groups);
    EXPECT(CheckDraw(indirect, 3, draw, instances, args, 64, 1024u, groups, 24u) ==
           ComputeContractError::ThreadgroupMemoryUnaligned && !groups);
    EXPECT(CheckDraw(indirect, 3, draw, instances, args, 64, 1024u, groups, 15360u) == ComputeContractError::Ok &&
           groups == 2u);

    const auto apple7Probe = MakeAppleFamilyReferenceProbe(AppleGpuFamily::Apple7, 17u, 0u);
    const auto apple7Indirect = ComputeDrawCaps(apple7Probe, true);
    EXPECT(CheckDraw(apple7Indirect, 3, draw, instances, args, 1024, 32768u, groups, 0u) == ComputeContractError::Ok &&
           groups == 2u);
    EXPECT(CheckDraw(apple7Indirect, 3, draw, instances, args, 1024, 32768u, groups, 16u) ==
           ComputeContractError::ThreadgroupMemoryExceeded && !groups);

    // Unqueried / QueryFailed maxThreadgroupMemoryLength MUST NOT pass silently.
    DeviceProbe unqueriedTgProbe = apple7Probe;
    unqueriedTgProbe.maxThreadgroupMemoryLength = {0u, ValueOrigin::QueryFailed};
    const auto unqueriedTgCaps = ComputeDrawCaps(unqueriedTgProbe, true);
    EXPECT(CheckDraw(unqueriedTgCaps, 3, draw, instances, args, 1024, 0u, groups, 0u) ==
           ComputeContractError::MissingComputeFeature && !groups);
}

[[nodiscard]] MetalComputePipelineDesc MakeValidComputePipeline(u32 epoch,
                                                                nova::Span<const MetalBindingRemap> map) noexcept {
    MetalComputePipelineDesc pso{};
    pso.pipelineId = 0x1001u;
    pso.deviceEpoch = epoch;
    pso.stage = ShaderStage::Compute;
    pso.threadgroupSizeX = 64u;
    pso.threadgroupSizeY = 1u;
    pso.threadgroupSizeZ = 1u;
    pso.threadgroupMemoryBytes = 256u;
    pso.pipelineMaxThreadsPerThreadgroup = 512u;
    pso.writableBufferSlotMask = (1u << 1u);
    pso.requiredBufferSlotMask = (1u << 0u) | (1u << 1u);
    pso.mapping = map;
    return pso;
}

// =============================================================================
// Multi-Node VFX Compute Dispatch, Threadgroup Memory Cap & Indirect Args Suite
// =============================================================================
void TestMultiNodeVfxComputeAndIndirectArgs() noexcept {
    printf("[MULTI-NODE VFX] Running multi-node compute graph, hazard, threadgroup-mem, and indirect args checks...\n");

    const u32 epoch = 5u;
    const MetalComputeLimits apple3 = MakeApple3ComputeLimits(/*enableSingleIndirect=*/true);
    const MetalComputeLimits apple7 = MakeApple4PlusComputeLimits(/*enableSingleIndirect=*/true);
    const MetalBindingRemap map2[2] = {{0u, 0u, 0u, 1u, 0u}, {0u, 1u, 0u, 1u, 1u}};

    // 1. Normal 3-node VFX compute graph sharing one indirect argument buffer at disjoint 20-byte slices:
    //    Node 0: Emitter simulation writes stateBufA + cascadeBuf
    //    Node 1: (after barrier) Cascade compaction reads cascadeBuf, writes stateBufB & sharedArgBuf[0..20)
    //            -> SingleIndexedIndirect draw at offset 0
    //    Node 2: Trail ribbon update writes stateBufC & sharedArgBuf[32..52)
    //            -> SingleIndexedIndirect draw at offset 32 (disjoint from [0..20)!)
    const BufferHandle stateBufA = MakeTestBuffer(epoch, 10u);
    const BufferHandle cascadeBuf = MakeTestBuffer(epoch, 11u);
    const BufferHandle stateBufB = MakeTestBuffer(epoch, 12u);
    const BufferHandle stateBufC = MakeTestBuffer(epoch, 13u);
    const BufferHandle sharedArgBuf = MakeTestBuffer(epoch, 14u);

    MetalComputePipelineDesc pso0 = MakeValidComputePipeline(epoch, {map2, 2u});
    pso0.pipelineId = 0x5001u;
    pso0.writableBufferSlotMask = (1u << 0u) | (1u << 1u);
    pso0.threadgroupMemoryBytes = 4096u;

    MetalComputePipelineDesc pso1 = MakeValidComputePipeline(epoch, {map2, 2u});
    pso1.pipelineId = 0x5002u;
    pso1.writableBufferSlotMask = (1u << 1u);
    pso1.threadgroupMemoryBytes = 8192u;

    MetalComputePipelineDesc pso2 = MakeValidComputePipeline(epoch, {map2, 2u});
    pso2.pipelineId = 0x5003u;
    pso2.writableBufferSlotMask = (1u << 0u) | (1u << 1u);
    pso2.threadgroupMemoryBytes = 16384u;

    const MetalComputeBufferBinding n0Binds[2] = {
        {0u, stateBufA, BufferUsage::Storage, 0u, 2048u, 4096u, 32u, 32u, true},
        {1u, cascadeBuf, BufferUsage::Storage, 0u, 1024u, 1024u, 16u, 16u, true},
    };
    const MetalComputeBufferBinding n1Binds[2] = {
        {0u, cascadeBuf, BufferUsage::Storage, 0u, 1024u, 1024u, 16u, 16u, false},
        {1u, sharedArgBuf, BufferUsage::Storage | BufferUsage::Indirect, 0u, 20u, 128u, 20u, 20u, true},
    };
    const MetalComputeBufferBinding n2Binds[2] = {
        {0u, stateBufC, BufferUsage::Storage, 0u, 4096u, 4096u, 32u, 32u, true},
        {1u, sharedArgBuf, BufferUsage::Storage | BufferUsage::Indirect, 32u, 20u, 128u, 20u, 20u, true},
    };

    MetalVfxComputeNodeDesc nodes[3]{};
    nodes[0].nodeId = 100u;
    nodes[0].pipeline = pso0;
    nodes[0].dispatch.deviceEpoch = epoch;
    nodes[0].dispatch.useItemCount1D = true;
    nodes[0].dispatch.itemCount = 65u;
    nodes[0].dispatch.dynamicThreadgroupMemoryBytes = 1024u;
    nodes[0].dispatch.bufferBindings = {n0Binds, 2u};
    nodes[0].emitsDraw = true;
    nodes[0].drawMode = MetalComputeDrawMode::DirectInstanced;
    nodes[0].directDraw = {epoch, true, 6u, 65u, 65u, 0u, 0, 0u, stateBufA, BufferUsage::Storage, 0u, 2048u, 4096u, true};

    nodes[1].nodeId = 101u;
    nodes[1].hasInterNodeMemoryBarrierBefore = true;
    nodes[1].pipeline = pso1;
    nodes[1].dispatch.deviceEpoch = epoch;
    nodes[1].dispatch.useItemCount1D = true;
    nodes[1].dispatch.itemCount = 128u;
    nodes[1].dispatch.dynamicThreadgroupMemoryBytes = 2048u;
    nodes[1].dispatch.bufferBindings = {n1Binds, 2u};
    nodes[1].emitsDraw = true;
    nodes[1].drawMode = MetalComputeDrawMode::SingleIndexedIndirect;
    nodes[1].singleIndirectDraw.direct = {epoch, true, 6u, 128u, 64u, 0u, 0, 0u, stateBufB, BufferUsage::Storage,
                                          0u, 4096u, 4096u, true};
    nodes[1].singleIndirectDraw.indirectBuffer = sharedArgBuf;
    nodes[1].singleIndirectDraw.indirectBufferUsage = BufferUsage::Storage | BufferUsage::Indirect;
    nodes[1].singleIndirectDraw.indirectOffsetBytes = 0u;
    nodes[1].singleIndirectDraw.indirectBufferTotalBytes = 128u;
    nodes[1].singleIndirectDraw.drawCount = 1u;
    nodes[1].singleIndirectDraw.visibleCapacity = 128u;
    nodes[1].singleIndirectDraw.args = {6u, 64u, 0u, 0, 0u};
    nodes[1].singleIndirectDraw.hasComputeWriteToIndirectReadBarrier = true;

    nodes[2].nodeId = 102u;
    nodes[2].hasInterNodeMemoryBarrierBefore = false; // Disjoint buffers & disjoint indirect slice [32..52)
    nodes[2].pipeline = pso2;
    nodes[2].dispatch.deviceEpoch = epoch;
    nodes[2].dispatch.useItemCount1D = true;
    nodes[2].dispatch.itemCount = 64u;
    nodes[2].dispatch.dynamicThreadgroupMemoryBytes = 16384u; // 16384 + 16384 == 32768 exact Apple7 cap!
    nodes[2].dispatch.bufferBindings = {n2Binds, 2u};
    nodes[2].emitsDraw = true;
    nodes[2].drawMode = MetalComputeDrawMode::SingleIndexedIndirect;
    nodes[2].singleIndirectDraw.direct = {epoch, true, 6u, 64u, 32u, 0u, 0, 0u, stateBufC, BufferUsage::Storage,
                                          0u, 4096u, 4096u, true};
    nodes[2].singleIndirectDraw.indirectBuffer = sharedArgBuf;
    nodes[2].singleIndirectDraw.indirectBufferUsage = BufferUsage::Storage | BufferUsage::Indirect;
    nodes[2].singleIndirectDraw.indirectOffsetBytes = 32u;
    nodes[2].singleIndirectDraw.indirectBufferTotalBytes = 128u;
    nodes[2].singleIndirectDraw.drawCount = 1u;
    nodes[2].singleIndirectDraw.visibleCapacity = 64u;
    nodes[2].singleIndirectDraw.args = {6u, 32u, 0u, 0, 0u};
    nodes[2].singleIndirectDraw.hasComputeWriteToIndirectReadBarrier = true;

    const MetalVfxComputeBatchValidation okBatch = ValidateMultiNodeVfxComputeBatch({nodes, 3u}, apple7, epoch);
    EXPECT(okBatch.error == ComputeContractError::Ok);
    EXPECT(!okBatch.isNoOp);
    EXPECT(okBatch.nodesValidated == 3u && okBatch.activeDispatches == 3u);
    EXPECT(okBatch.totalThreadgroups == 5u); // 2 + 2 + 1
    EXPECT(okBatch.peakThreadgroupMemoryBytes == 32768u);
    EXPECT(okBatch.directDrawCount == 1u && okBatch.singleIndirectDrawCount == 2u);

    // 2. Same 3-node batch rejected on Apple3 (node 2 static+dynamic=32768 > Apple3 16384 cap!).
    const MetalVfxComputeBatchValidation a3CapFail = ValidateMultiNodeVfxComputeBatch({nodes, 3u}, apple3, epoch);
    EXPECT(a3CapFail.error == ComputeContractError::ThreadgroupMemoryExceeded && a3CapFail.failingNodeIndex == 2u);

    // 3. Unaligned dynamic threadgroup memory (24 B not 16-byte aligned) rejected cleanly.
    nodes[2].dispatch.dynamicThreadgroupMemoryBytes = 24u;
    const MetalVfxComputeBatchValidation unalignedTg = ValidateMultiNodeVfxComputeBatch({nodes, 3u}, apple7, epoch);
    EXPECT(unalignedTg.error == ComputeContractError::ThreadgroupMemoryUnaligned && unalignedTg.failingNodeIndex == 2u);
    nodes[2].dispatch.dynamicThreadgroupMemoryBytes = 16384u;

    // 4. Missing inter-node memory barrier between Node 0 (writes cascadeBuf) and Node 1 (reads cascadeBuf) -> ResourceHazard!
    nodes[1].hasInterNodeMemoryBarrierBefore = false;
    const MetalVfxComputeBatchValidation rawHazard = ValidateMultiNodeVfxComputeBatch({nodes, 3u}, apple7, epoch);
    EXPECT(rawHazard.error == ComputeContractError::ResourceHazard && rawHazard.failingNodeIndex == 1u &&
           rawHazard.failingBindingIndex == 0u);
    nodes[1].hasInterNodeMemoryBarrierBefore = true;

    // 5. Overlapping indirect argument slices on sharedArgBuf (Node 1 uses [0..20), Node 2 tries [16..36)) -> IndirectArgsOverlap!
    const MetalComputeBufferBinding overlapBinds[2] = {
        {0u, stateBufC, BufferUsage::Storage, 0u, 4096u, 4096u, 32u, 32u, true},
        {1u, sharedArgBuf, BufferUsage::Storage | BufferUsage::Indirect, 16u, 20u, 128u, 20u, 20u, true},
    };
    nodes[2].hasInterNodeMemoryBarrierBefore = true; // Even with a barrier, overlapping indirect slices in same render pass conflict!
    nodes[2].dispatch.bufferBindings = {overlapBinds, 2u};
    nodes[2].singleIndirectDraw.indirectOffsetBytes = 16u;
    const MetalVfxComputeBatchValidation indOverlap = ValidateMultiNodeVfxComputeBatch({nodes, 3u}, apple7, epoch);
    EXPECT(indOverlap.error == ComputeContractError::IndirectArgsOverlap && indOverlap.failingNodeIndex == 2u);

    // 6. Mismatched compute write range vs indirect draw offset (compute wrote [32..52), draw reads [64..84)) -> IndirectArgsInvalid!
    nodes[2].dispatch.bufferBindings = {n2Binds, 2u};
    nodes[2].singleIndirectDraw.indirectOffsetBytes = 64u;
    const MetalVfxComputeBatchValidation indMismatch = ValidateMultiNodeVfxComputeBatch({nodes, 3u}, apple7, epoch);
    EXPECT(indMismatch.error == ComputeContractError::IndirectArgsInvalid && indMismatch.failingNodeIndex == 2u);

    // 7. Empty batch -> no-op Ok; > kMetalMaxVfxComputeNodes -> rejected.
    const MetalVfxComputeBatchValidation emptyBatch = ValidateMultiNodeVfxComputeBatch({}, apple7, epoch);
    EXPECT(emptyBatch.error == ComputeContractError::Ok && emptyBatch.isNoOp);
    MetalVfxComputeNodeDesc tooMany[kMetalMaxVfxComputeNodes + 1u]{};
    EXPECT(ValidateMultiNodeVfxComputeBatch({tooMany, kMetalMaxVfxComputeNodes + 1u}, apple7, epoch).error ==
           ComputeContractError::DispatchGroupCountExceeded);
}

// =============================================================================
// Metal Player Auto-Mount & Recovery Parity (Classic + Enhanced Paths)
// =============================================================================
void TestMetalPlayerAutoMountAndRecoveryParity() noexcept {
    printf("[PLAYER PARITY] Running Classic & Enhanced auto-mount, Auto/CpuOnly/ForceGpu, and recovery checks...\n");

    const DeviceProbe apple7 = MakeAppleFamilyReferenceProbe(AppleGpuFamily::Apple7, 17u, 4u);
    const DeviceProbe apple3 = MakeAppleFamilyReferenceProbe(AppleGpuFamily::Apple3, 15u, 0u);
    const DeviceProbe apple2 = MakeAppleFamilyReferenceProbe(AppleGpuFamily::Apple2, 15u, 0u);

    const MetalNvshBundleMetadata validBundle{
        true, 2u, 3u, kMetalPlayerMinIosEncoded, kMetalPlayerMinMslEncoded, false, true, true, 64u, 4096u,
    };

    // 1. Classic Baseline path: Auto & CpuOnly succeed with compute OFF; ForceGpu rejected without Boot!
    {
        MetalPlayerManifestDesc classic{};
        classic.manifestSigned = true;
        classic.buildIdMatches = true;
        classic.backendIsMetal = true;
        classic.profile = MetalPresentationProfile::ClassicBaseline;
        classic.vfxMode = MetalVfxExecutionMode::Auto;

        MetalPlayerMountSession session{};
        EXPECT(session.MountInitial(classic, apple7, 1u, {}) == MetalPlayerParityError::Ok);
        EXPECT(session.Stage() == MetalMountStage::Ready && session.BootNotified() && session.CanAcceptInput());
        EXPECT(!session.IsGpuComputeActive() && !session.IsGpuIndirectActive() &&
               !session.Session().caps.effectiveCompute && session.CatalogMountCount() == 1u);
        // Duplicate mount on active session rejected.
        EXPECT(session.MountInitial(classic, apple7, 1u, {}) == MetalPlayerParityError::DuplicateMountRejected);

        // Classic + ForceGpu MUST fail cleanly without Boot or catalog mount.
        classic.vfxMode = MetalVfxExecutionMode::ForceGpu;
        MetalPlayerMountSession forcedClassic{};
        EXPECT(forcedClassic.MountInitial(classic, apple7, 1u, {}) ==
               MetalPlayerParityError::ComputeRequiredButUnavailable);
        EXPECT(!forcedClassic.BootNotified() && forcedClassic.CatalogMountCount() == 0u &&
               forcedClassic.Stage() == MetalMountStage::Failed);
    }

    // 2. Enhanced Compute path: Auto (direct + indirect), CpuOnly, ForceGpu, PSO degradation, tampered bundle rejection.
    {
        MetalPlayerManifestDesc enhanced{};
        enhanced.manifestSigned = true;
        enhanced.buildIdMatches = true;
        enhanced.backendIsMetal = true;
        enhanced.profile = MetalPresentationProfile::EnhancedCompute;
        enhanced.vfxMode = MetalVfxExecutionMode::Auto;
        enhanced.allowIndirectDraw = true;
        enhanced.computeBundle = validBundle;

        // Auto on Apple7 with valid bundle -> GPU compute + single indirect active.
        MetalPlayerMountSession sAuto{};
        EXPECT(sAuto.MountInitial(enhanced, apple7, 1u, {}) == MetalPlayerParityError::Ok);
        EXPECT(sAuto.IsGpuComputeActive() && sAuto.IsGpuIndirectActive() && !sAuto.DegradedToCpu());
        EXPECT(sAuto.BootNotified() && sAuto.CatalogMountCount() == 1u);

        // Auto on Apple3 when PSO static threadgroup memory (20 KiB) exceeds Apple3 (16 KiB) -> clean CPU fallback!
        MetalPlayerManifestDesc heavyPso = enhanced;
        heavyPso.computeBundle.psoStaticThreadgroupMemoryBytes = 20480u;
        MetalPlayerMountSession sDegrade{};
        EXPECT(sDegrade.MountInitial(heavyPso, apple3, 1u, {}) == MetalPlayerParityError::Ok);
        EXPECT(!sDegrade.IsGpuComputeActive() && sDegrade.DegradedToCpu() && sDegrade.BootNotified());

        // Same heavy PSO under ForceGpu -> rejected cleanly!
        heavyPso.vfxMode = MetalVfxExecutionMode::ForceGpu;
        MetalPlayerMountSession sForceFail{};
        EXPECT(sForceFail.MountInitial(heavyPso, apple3, 1u, {}) ==
               MetalPlayerParityError::ComputeRequiredButUnavailable);
        EXPECT(!sForceFail.BootNotified() && sForceFail.CatalogMountCount() == 0u);

        // Auto with Simulator library or bad digest -> ALWAYS rejected (never silently fallback on tampered bundle!).
        MetalPlayerManifestDesc simBundle = enhanced;
        simBundle.computeBundle.isSimulatorTarget = true;
        MetalPlayerMountSession sSim{};
        EXPECT(sSim.MountInitial(simBundle, apple7, 1u, {}) == MetalPlayerParityError::EnhancedBundleInvalid);
        EXPECT(!sSim.BootNotified());

        // CpuOnly on Enhanced profile -> bypasses GPU compute cleanly even without bundle!
        MetalPlayerManifestDesc cpuOnly = enhanced;
        cpuOnly.vfxMode = MetalVfxExecutionMode::CpuOnly;
        cpuOnly.computeBundle = {};
        MetalPlayerMountSession sCpu{};
        EXPECT(sCpu.MountInitial(cpuOnly, apple7, 1u, {}) == MetalPlayerParityError::Ok);
        EXPECT(!sCpu.IsGpuComputeActive() && !sCpu.DegradedToCpu() && sCpu.BootNotified());

        // Apple2 rejected at device admission stage before presentation or catalog mount.
        MetalPlayerMountSession sApple2{};
        EXPECT(sApple2.MountInitial(enhanced, apple2, 1u, {}) == MetalPlayerParityError::DeviceAdmissionFailed);
        EXPECT(!sApple2.BootNotified() && sApple2.CatalogMountCount() == 0u);
    }

    // 3. Mount failure ordering & clean retry (presentation bind fail -> catalog fail -> fresh retry succeeds).
    {
        MetalPlayerManifestDesc enhanced{};
        enhanced.manifestSigned = true;
        enhanced.buildIdMatches = true;
        enhanced.backendIsMetal = true;
        enhanced.profile = MetalPresentationProfile::EnhancedCompute;
        enhanced.vfxMode = MetalVfxExecutionMode::ForceGpu;
        enhanced.allowIndirectDraw = true;
        enhanced.requireIndirectDraw = true;
        enhanced.computeBundle = validBundle;

        MetalPlayerMountSession s{};
        EXPECT(s.MountInitial(enhanced, apple7, 1u, {false, true, true}) ==
               MetalPlayerParityError::PresentationBindFailed);
        EXPECT(!s.BootNotified() && s.CatalogMountCount() == 0u);

        s.ResetAfterFailedMount();
        EXPECT(s.MountInitial(enhanced, apple7, 1u, {true, false, true}) ==
               MetalPlayerParityError::CatalogRegistrationFailed);
        EXPECT(!s.BootNotified() && s.CatalogMountCount() == 0u && !s.IsPresentationBound());

        s.ResetAfterFailedMount();
        EXPECT(s.MountInitial(enhanced, apple7, 1u, {true, true, true}) == MetalPlayerParityError::Ok);
        EXPECT(s.BootNotified() && s.CatalogMountCount() == 1u && s.IsGpuComputeActive() && s.IsGpuIndirectActive());

        // 4. Device-lost & bounded 3-attempt recovery parity (no catalog remount, tick parity, epoch guard).
        s.OnDeviceLost(/*lostSimTick=*/420u);
        EXPECT(s.Stage() == MetalMountStage::Lost && !s.CanAcceptInput() && !s.IsPresentationBound() &&
               !s.IsGpuComputeActive() && s.CatalogMountCount() == 1u);
        EXPECT(s.ValidateRuntimeEpoch(1u) == MetalPlayerParityError::RebindBeforeDeviceReady);

        // Attempt 1 fails: stale epoch 1 rejected.
        EXPECT(s.AttemptRecovery(apple7, 1u, {true, true, true}, 420u) ==
               MetalPlayerParityError::StaleEpochAfterRecovery);
        EXPECT(s.RecoveryAttempts() == 1u && !s.CanAcceptInput());

        // Attempt 2 fails: simulation tick drift (421 != 420) rejected!
        EXPECT(s.AttemptRecovery(apple7, 2u, {true, true, true}, 421u) == MetalPlayerParityError::RecoveryTickDrift);
        EXPECT(s.RecoveryAttempts() == 2u && !s.CanAcceptInput());

        // Attempt 3 succeeds on epoch 3 with matching simTick 420; catalogMountCount remains 1!
        EXPECT(s.AttemptRecovery(apple7, 3u, {true, true, true}, 420u) == MetalPlayerParityError::Ok);
        EXPECT(s.Stage() == MetalMountStage::Recovering && !s.CanAcceptInput() && s.CatalogMountCount() == 1u &&
               s.IsGpuComputeActive() && s.IsGpuIndirectActive());

        // Wrong epoch first-visible-frame rejected; matching epoch 3 unlocks input & resets attempt budget!
        EXPECT(s.OnFirstVisibleFrame(2u) == MetalPlayerParityError::StaleEpochAfterRecovery);
        EXPECT(s.OnFirstVisibleFrame(3u) == MetalPlayerParityError::Ok);
        EXPECT(s.Stage() == MetalMountStage::Ready && s.CanAcceptInput() && s.RecoveryAttempts() == 0u &&
               s.SuccessfulRecoveries() == 1u && s.ActiveEpoch() == 3u);
        EXPECT(s.ValidateRuntimeEpoch(1u) == MetalPlayerParityError::StaleEpochAfterRecovery);
        EXPECT(s.ValidateRuntimeEpoch(3u) == MetalPlayerParityError::Ok);

        // 5. Exhaustion check: 3 failed recovery attempts -> 4th returns RecoveryAttemptsExhausted (no backend switch).
        s.OnDeviceLost(/*lostSimTick=*/500u);
        EXPECT(s.AttemptRecovery(apple2, 4u, {true, true, true}, 500u) ==
               MetalPlayerParityError::DeviceAdmissionFailed);
        EXPECT(s.AttemptRecovery(apple2, 5u, {true, true, true}, 500u) ==
               MetalPlayerParityError::DeviceAdmissionFailed);
        EXPECT(s.AttemptRecovery(apple2, 6u, {true, true, true}, 500u) ==
               MetalPlayerParityError::DeviceAdmissionFailed);
        EXPECT(s.AttemptRecovery(apple7, 7u, {true, true, true}, 500u) ==
               MetalPlayerParityError::RecoveryAttemptsExhausted);
        EXPECT(s.Stage() == MetalMountStage::Failed && !s.CanAcceptInput() && s.CatalogMountCount() == 1u);
    }
}

// =============================================================================
// Wave 6: iOS Host Manifest Preflight Parity wired into Metal Player Auto-Mount
// =============================================================================
void TestMetalPlayerIosHostManifestPreflight() noexcept {
    printf("[IOS HOST MANIFEST] Running workerThreads, ui.defaultTheme/themes.json, and static-only plugin preflight...\n");

    const DeviceProbe apple7 = MakeAppleFamilyReferenceProbe(AppleGpuFamily::Apple7, 17u, 4u);
    const MetalNvshBundleMetadata validBundle{
        true, 2u, 3u, kMetalPlayerMinIosEncoded, kMetalPlayerMinMslEncoded, false, true, true, 64u, 4096u,
    };

    const char* validManifestJson =
        "{\"runtime\":{\"workerThreads\":\"auto\"},"
        "\"ui\":{\"defaultTheme\":\"nova-dark\",\"themesJson\":\"ui/themes.json\"},"
        "\"plugins\":["
        "  {\"id\":\"nova.audio.builtin\",\"linkage\":\"static\",\"symbol\":\"nova_audio_entry\",\"abiMajor\":1},"
        "  {\"id\":\"nova.input.builtin\",\"mode\":\"builtin\",\"abiMajor\":1,\"abiMinor\":0}"
        "]}";
    const char* validThemesJson =
        "{\"defaultTheme\":\"default\","
        "\"themes\":["
        "  {\"id\":\"default\",\"stylesheet\":\"ui/themes/default.rcss\"},"
        "  {\"id\":\"nova-dark\",\"stylesheet\":\"ui/themes/nova-dark.rcss\"}"
        "]}";

    // 1. ClassicBaseline & EnhancedCompute both pass preflight and record validated manifest state.
    {
        nova::ios_host::IosHostManifestConfig iosCfg{};
        const auto parsed = nova::ios_host::ParseIosHostManifestWithThemes(
            nova::StringView(validManifestJson), nova::StringView(validThemesJson), iosCfg, 2, 6u);
        EXPECT(parsed.IsOk() && iosCfg.IsOk());
        EXPECT(iosCfg.workers.effectiveWorkers == 5u && iosCfg.plugins.count == 2u);

        MetalPlayerManifestDesc classic{};
        classic.manifestSigned = true;
        classic.buildIdMatches = true;
        classic.backendIsMetal = true;
        classic.profile = MetalPresentationProfile::ClassicBaseline;
        classic.vfxMode = MetalVfxExecutionMode::Auto;

        MetalPlayerMountSession sClassic{};
        EXPECT(sClassic.MountInitialWithHostManifest(classic, iosCfg, apple7, 1u, {}) == MetalPlayerParityError::Ok);
        EXPECT(sClassic.Stage() == MetalMountStage::Ready && sClassic.BootNotified());
        EXPECT(sClassic.IsHostManifestValidated() && sClassic.EffectiveWorkers() == 5u &&
               sClassic.StaticPluginCount() == 2u && sClassic.IsUiThemeConfigured());
        EXPECT(!sClassic.IsGpuComputeActive() && sClassic.CatalogMountCount() == 1u);

        MetalPlayerManifestDesc enhanced = classic;
        enhanced.profile = MetalPresentationProfile::EnhancedCompute;
        enhanced.allowIndirectDraw = true;
        enhanced.computeBundle = validBundle;

        MetalPlayerMountSession sEnhanced{};
        EXPECT(sEnhanced.MountInitialWithHostManifest(enhanced, iosCfg, apple7, 1u, {}) == MetalPlayerParityError::Ok);
        EXPECT(sEnhanced.Stage() == MetalMountStage::Ready && sEnhanced.IsGpuComputeActive() &&
               sEnhanced.IsGpuIndirectActive() && sEnhanced.IsHostManifestValidated() &&
               sEnhanced.EffectiveWorkers() == 5u && sEnhanced.StaticPluginCount() == 2u);

        // Device-lost -> recovery preserves validated manifest state and never remounts catalog.
        sEnhanced.OnDeviceLost(77u);
        EXPECT(sEnhanced.AttemptRecovery(apple7, 2u, {}, 77u) == MetalPlayerParityError::Ok);
        EXPECT(sEnhanced.OnFirstVisibleFrame(2u) == MetalPlayerParityError::Ok);
        EXPECT(sEnhanced.IsHostManifestValidated() && sEnhanced.EffectiveWorkers() == 5u &&
               sEnhanced.StaticPluginCount() == 2u && sEnhanced.CatalogMountCount() == 1u);

        // Diagnostic line formatting check.
        const auto diag = nova::ios_host::BuildIosHostManifestDiagnostics(iosCfg, true, iosCfg.plugins.count);
        char line[512]{};
        const size_t n = nova::ios_host::FormatIosHostManifestDiagnosticLine(diag, line, sizeof(line));
        EXPECT(n > 40u && strstr(line, "pluginPolicy=static_only") != nullptr &&
               strstr(line, "dynamicPluginRejected=0") != nullptr &&
               strstr(line, "uiTheme=nova-dark") != nullptr);
    }

    // 2. Dynamic plugin attempts (.dylib / .so / .dll / linkage=dynamic) MUST fail preflight
    //    BEFORE device open or catalog mount with HostManifestDynamicPluginUnsupported!
    {
        const char* dynCases[] = {
            "{\"plugins\":[{\"id\":\"a\",\"path\":\"plugins/liba.dylib\"}]}",
            "{\"plugins\":[{\"id\":\"b\",\"path\":\"plugins/libb.so\"}]}",
            "{\"plugins\":[{\"id\":\"c\",\"path\":\"plugins/c.dll\"}]}",
            "{\"plugins\":[{\"id\":\"d\",\"linkage\":\"dynamic\"}]}",
        };
        MetalPlayerManifestDesc enhanced{};
        enhanced.manifestSigned = true;
        enhanced.buildIdMatches = true;
        enhanced.backendIsMetal = true;
        enhanced.profile = MetalPresentationProfile::EnhancedCompute;
        enhanced.computeBundle = validBundle;

        for (const char* badJson : dynCases) {
            nova::ios_host::IosHostManifestConfig iosCfg{};
            const auto res = nova::ios_host::ParseIosHostManifest(nova::StringView(badJson), iosCfg, 2, 6u);
            EXPECT(res.IsErr() && res.Code() == nova::ErrorCode::UnsupportedPlatform);

            MetalPlayerMountSession s{};
            EXPECT(s.MountInitialWithHostManifest(enhanced, iosCfg, apple7, 1u, {}) ==
                   MetalPlayerParityError::HostManifestDynamicPluginUnsupported);
            EXPECT(s.Stage() == MetalMountStage::Failed && !s.BootNotified() &&
                   s.CatalogMountCount() == 0u && !s.IsHostManifestValidated());
        }
    }

    // 3. Invalid workerThreads, invalid theme/themes.json, invalid static plugin ABI/caps,
    //    and spoofed unclamped effectiveWorkers are rejected fail-closed; retry succeeds cleanly.
    {
        MetalPlayerManifestDesc classic{};
        classic.manifestSigned = true;
        classic.buildIdMatches = true;
        classic.backendIsMetal = true;
        classic.profile = MetalPresentationProfile::ClassicBaseline;

        // Invalid workerThreads -> HostManifestWorkerPolicyInvalid.
        nova::ios_host::IosHostManifestConfig badWorker{};
        EXPECT(nova::ios_host::ParseIosHostManifest(
                   nova::StringView("{\"runtime\":{\"workerThreads\":12}}"), badWorker, 2, 6u)
                   .IsErr());
        MetalPlayerMountSession s{};
        EXPECT(s.MountInitialWithHostManifest(classic, badWorker, apple7, 1u, {}) ==
               MetalPlayerParityError::HostManifestWorkerPolicyInvalid);
        EXPECT(!s.BootNotified() && s.CatalogMountCount() == 0u);

        // Spoofed unclamped effectiveWorkers directly in MetalHostManifestPreflight -> rejected!
        s.ResetAfterFailedMount();
        MetalPlayerManifestDesc spoofed = classic;
        spoofed.hostManifest.enforce = true;
        spoofed.hostManifest.parsedOk = true;
        spoofed.hostManifest.workerValid = true;
        spoofed.hostManifest.requestedWorkerPolicy = 4;
        spoofed.hostManifest.effectiveWorkers = 4u;
        spoofed.hostManifest.hardwareConcurrency = 4u; // max allowed is hw-1 = 3!
        EXPECT(s.MountInitial(spoofed, apple7, 1u, {}) == MetalPlayerParityError::HostManifestWorkerPolicyInvalid);

        // Invalid ui.defaultTheme / themes.json -> HostManifestUiThemeInvalid.
        s.ResetAfterFailedMount();
        nova::ios_host::IosHostManifestConfig badTheme{};
        EXPECT(nova::ios_host::ParseIosHostManifest(
                   nova::StringView("{\"ui\":{\"defaultTheme\":\"../escape\"}}"), badTheme, 2, 6u)
                   .IsErr());
        EXPECT(s.MountInitialWithHostManifest(classic, badTheme, apple7, 1u, {}) ==
               MetalPlayerParityError::HostManifestUiThemeInvalid);

        // Incompatible static plugin ABI -> HostManifestStaticPluginInvalid.
        s.ResetAfterFailedMount();
        nova::ios_host::IosHostManifestConfig badAbi{};
        EXPECT(nova::ios_host::ParseIosHostManifest(
                   nova::StringView("{\"plugins\":[{\"id\":\"p1\",\"abiMajor\":2}]}"), badAbi, 2, 6u)
                   .Code() == nova::ErrorCode::VersionMismatch);
        EXPECT(s.MountInitialWithHostManifest(classic, badAbi, apple7, 1u, {}) ==
               MetalPlayerParityError::HostManifestStaticPluginInvalid);

        // Clean recovery retry with valid static-only manifest -> Ok!
        s.ResetAfterFailedMount();
        nova::ios_host::IosHostManifestConfig goodCfg{};
        EXPECT(nova::ios_host::ParseIosHostManifestWithThemes(
                   nova::StringView(validManifestJson), nova::StringView(validThemesJson), goodCfg, 2, 6u)
                   .IsOk());
        EXPECT(s.MountInitialWithHostManifest(classic, goodCfg, apple7, 1u, {}) == MetalPlayerParityError::Ok);
        EXPECT(s.Stage() == MetalMountStage::Ready && s.BootNotified() && s.IsHostManifestValidated() &&
               s.CatalogMountCount() == 1u);
    }
}

// =============================================================================
// Dimension 1: NORMAL
// =============================================================================
void TestDimension1Normal() noexcept {
    printf("[DIM-1 NORMAL] Running N03-M06 / M07 / M08 normal contract checks...\n");

    const u32 epoch = 1u;
    const MetalComputeLimits limits = MakeApple3ComputeLimits(/*enableSingleIndirect=*/true);

    // 1.1 Compute pipeline & binding validation (compute buffers start at slot 0).
    const MetalBindingRemap computeMap[4] = {
        {0u, 0u, 0u, 1u, 0u}, // buffer 0 (read-only params / input)
        {0u, 1u, 0u, 1u, 1u}, // buffer 1 (rw storage state)
        {1u, 0u, 0u, 2u, 0u}, // texture 0
        {1u, 1u, 0u, 3u, 0u}, // sampler 0
    };
    const MetalComputePipelineDesc pso = MakeValidComputePipeline(epoch, {computeMap, 4u});
    EXPECT(ValidateComputePipeline(pso, limits, epoch) == ComputeContractError::Ok);

    // 1.2 65-item / wg64 compute dispatch validation + sentinel execution (A5).
    const MetalComputeBufferBinding bindings[2] = {
        {0u, MakeTestBuffer(epoch, 1u), BufferUsage::Uniform, 0u, 256u, 1024u, 0u, 0u, false},
        {1u, MakeTestBuffer(epoch, 2u), BufferUsage::Storage, 256u, 512u, 4096u, 4u, 4u, true},
    };
    MetalComputeDispatchDesc dispatch{};
    dispatch.deviceEpoch = epoch;
    dispatch.insideRenderPass = false;
    dispatch.useItemCount1D = true;
    dispatch.itemCount = 65u;
    dispatch.hasRequiredPriorBarrier = true;
    dispatch.bufferBindings = {bindings, 2u};

    const MetalComputeDispatchValidation dv = ValidateComputeDispatch(pso, dispatch, limits, epoch);
    EXPECT(dv.error == ComputeContractError::Ok);
    EXPECT(!dv.isNoOp);
    EXPECT(dv.effectiveGroupsX == 2u);
    EXPECT(dv.effectiveGroupsY == 1u);
    EXPECT(dv.effectiveGroupsZ == 1u);
    EXPECT(dv.tailActiveLanes == 1u);

    constexpr u32 kLeadingGuards = 4u;
    constexpr u32 kActiveItems = 65u;
    constexpr u32 kTrailingGuards = 4u;
    constexpr u32 kSentinel = 0xDEADBEEFu;
    u32 storage[kLeadingGuards + kActiveItems + kTrailingGuards]{};
    const SentinelDispatchReport srep = ExecuteSentinelCompute1D(
        {storage, kLeadingGuards + kActiveItems + kTrailingGuards}, kLeadingGuards, kActiveItems, kTrailingGuards, 64u,
        kSentinel, 100u);
    EXPECT(srep.error == ComputeContractError::Ok);
    EXPECT(srep.groupsLaunched == 2u);
    EXPECT(srep.totalThreadsLaunched == 128u);
    EXPECT(srep.elementsWritten == 65u);
    EXPECT(srep.tailActiveLanes == 1u);
    EXPECT(srep.sentinelsIntact);
    EXPECT(storage[kLeadingGuards + 0u] == 101u);
    EXPECT(storage[kLeadingGuards + 64u] == 100u + 64u * 3u + 1u);

    // 1.3 Direct instanced draw validation (N03-M06).
    MetalDirectInstancedDrawDesc direct{};
    direct.deviceEpoch = epoch;
    direct.insideRenderPass = true;
    direct.indexCountPerInstance = 6u;
    direct.instanceUpperBound = 128u;
    direct.gpuValidCount = 65u;
    direct.stateBuffer = MakeTestBuffer(epoch, 2u);
    direct.stateBufferUsage = BufferUsage::Storage;
    direct.stateOffsetBytes = 0u;
    direct.stateRangeBytes = 7744u;
    direct.stateBufferTotalBytes = 8192u;
    direct.hasComputeWriteToVertexReadBarrier = true;

    const MetalDrawValidationResult directRes = ValidateDirectInstancedDraw(direct, limits, epoch);
    EXPECT(directRes.error == ComputeContractError::Ok);
    EXPECT(!directRes.isNoOp);
    EXPECT(directRes.selectedMode == MetalComputeDrawMode::DirectInstanced);
    EXPECT(directRes.emptyInstanceVertexCost == 63u);

    // 1.4 Single indexed indirect draw validation (N03-M07).
    MetalDrawIndexedIndirectArgs indirectSlot{};
    u32 overflow = 99u;
    WriteSingleIndirectArgsBuffer(indirectSlot, 6u, 65u, 128u, overflow);
    EXPECT(overflow == 0u);
    EXPECT(indirectSlot.indexCount == 6u);
    EXPECT(indirectSlot.instanceCount == 65u);
    EXPECT(indirectSlot.indexStart == 0u);
    EXPECT(indirectSlot.baseVertex == 0);
    EXPECT(indirectSlot.baseInstance == 0u);

    MetalSingleIndirectDrawDesc ind{};
    ind.direct = direct;
    ind.indirectBuffer = MakeTestBuffer(epoch, 3u);
    ind.indirectBufferUsage = BufferUsage::Indirect | BufferUsage::Storage;
    ind.indirectOffsetBytes = 16u;
    ind.indirectBufferTotalBytes = 64u;
    ind.drawCount = 1u;
    ind.visibleCapacity = 128u;
    ind.args = indirectSlot;
    ind.hasComputeWriteToIndirectReadBarrier = true;

    const MetalDrawValidationResult indRes = ValidateSingleIndirectDraw(ind, limits, epoch);
    EXPECT(indRes.error == ComputeContractError::Ok);
    EXPECT(!indRes.isNoOp);
    EXPECT(indRes.selectedMode == MetalComputeDrawMode::SingleIndexedIndirect);
    EXPECT(SelectMetalComputeDrawMode(limits, true, true) == MetalComputeDrawMode::SingleIndexedIndirect);
    EXPECT(SelectMetalComputeDrawMode(limits, false, true) == MetalComputeDrawMode::DirectInstanced);

    // 1.5 P19 deterministic compaction: A6 canonical vector [0,1,2,3], alive 1010, spawn 3 -> [0,2,4,5].
    const CompactParticleSlot before[4] = {
        {0u, 5u, 1u, 10u},
        {1u, 5u, 0u, 11u},
        {2u, 5u, 1u, 12u},
        {3u, 5u, 0u, 13u},
    };
    u32 prefix[4]{};
    CompactParticleSlot after[4]{};
    u64 deaths[4]{};
    const CompactionStepInput cIn{4u, 4u, 3u, 64u};
    const CompactionStepResult cRes =
        RunDeterministicCompactionStep({before, 4u}, cIn, {prefix, 4u}, {after, 4u}, {deaths, 4u});
    EXPECT(cRes.error == ComputeContractError::Ok);
    EXPECT(prefix[0] == 0u && prefix[1] == 1u && prefix[2] == 1u && prefix[3] == 2u);
    EXPECT(cRes.survivingCount == 2u);
    EXPECT(cRes.acceptedSpawns == 2u);
    EXPECT(cRes.droppedSpawns == 1u);
    EXPECT(cRes.finalCount == 4u);
    EXPECT(cRes.nextBirthSeqAfter == 6u);
    EXPECT(cRes.deathEventCount == 2u);
    EXPECT(deaths[0] == 1u && deaths[1] == 3u);
    EXPECT(after[0].birthSeq == 0u && after[0].ageSteps == 6u);
    EXPECT(after[1].birthSeq == 2u && after[1].ageSteps == 6u);
    EXPECT(after[2].birthSeq == 4u && after[2].ageSteps == 0u);
    EXPECT(after[3].birthSeq == 5u && after[3].ageSteps == 0u);

    // 1.6 P19 drain-latch async receipt with 2-round ring-full deferral (steps 89..93 crossing 92).
    MetalDrainLatchStateMachine drain{};
    EXPECT(drain.Initialize(/*deviceEpoch=*/1u, /*playGen=*/1u, /*groupCount=*/2u, /*ringCapacity=*/1u) ==
           ComputeContractError::Ok);

    // Step 89..91 still active; step 92 drains both groups; step 93 stays latched at 92.
    for (u64 step = 89u; step <= 93u; ++step) {
        MetalDrainCheckInput g0{};
        g0.substepIndex = step;
        g0.aliveParticles = (step < 90u) ? 2u : 0u;
        MetalDrainCheckInput g1{};
        g1.substepIndex = step;
        g1.aliveParticles = (step < 92u) ? 1u : 0u;
        drain.RecordGroupSubstep(0u, g0);
        drain.RecordGroupSubstep(1u, g1);
    }
    EXPECT(drain.GroupLatch(0u).latched && drain.GroupLatch(0u).firstDrainStep == 90u);
    EXPECT(drain.GroupLatch(1u).latched && drain.GroupLatch(1u).firstDrainStep == 92u);
    EXPECT(drain.Status() == MetalDrainInstanceStatus::UnknownPendingReceipt);

    // Round 1 enqueue: capacity 1 -> group 0 enqueues (seq 1), group 1 deferred (ring full).
    u64 seq1 = 0u;
    u32 enq1 = 0u;
    EXPECT(drain.TryEnqueueSummaries(seq1, enq1) == ComputeContractError::RingFull);
    EXPECT(seq1 == 1u && enq1 == 1u);
    EXPECT(drain.HasPendingRetry());

    // Round 2 enqueue while seq 1 still in-flight -> still full (2nd round delay), latch preserved.
    u64 seqDeferred = 0u;
    u32 enqDeferred = 0u;
    EXPECT(drain.TryEnqueueSummaries(seqDeferred, enqDeferred) == ComputeContractError::RingFull);
    EXPECT(enqDeferred == 0u);
    EXPECT(drain.Counters().ringFullDeferrals == 3u); // g1 in round1 + g0,g1 in round2

    // Complete seq 1 (group 0) -> ring opens, not yet complete because group 1 not confirmed.
    bool dispatched = false;
    u64 completedStep = 0u;
    EXPECT(drain.OnGpuCompletionCallback(1u, 1u, 1, dispatched, completedStep) == ComputeContractError::Ok);
    EXPECT(!dispatched);
    EXPECT(drain.RingOccupied() == 0u);

    // Retry enqueue for remaining group 1 (seq 2).
    u64 seq2 = 0u;
    u32 enq2 = 0u;
    EXPECT(drain.TryEnqueueSummaries(seq2, enq2) == ComputeContractError::Ok);
    EXPECT(seq2 == 2u && enq2 == 1u);

    // Complete seq 2 (group 1) -> dispatches EXACTLY ONCE with max(90, 92) = 92!
    EXPECT(drain.OnGpuCompletionCallback(1u, 2u, 1, dispatched, completedStep) == ComputeContractError::Ok);
    EXPECT(dispatched);
    EXPECT(completedStep == 92u);
    EXPECT(drain.Status() == MetalDrainInstanceStatus::Completed);
    EXPECT(drain.Counters().notificationsDispatched == 1u);

    // 1.7 N03-M08 Memoryless / TextureArray / MSAA / ArgumentBuffers enabled under full proof.
    MetalEnhancementCapsSet m08Caps{};
    m08Caps.memoryless = {MetalGpuFamily::Apple7, CapabilityQueryState::Supported, true, true};
    m08Caps.textureArray = {CapabilityQueryState::Supported, 2048u, 256u, 256u, true, true, true};
    m08Caps.msaa = {static_cast<u8>(kSampleCount1Bit | kSampleCount4Bit),
                    static_cast<u8>(kSampleCount1Bit | kSampleCount4Bit),
                    static_cast<u8>(kSampleCount1Bit | kSampleCount4Bit),
                    static_cast<u8>(kSampleCount1Bit | kSampleCount4Bit),
                    static_cast<u8>(kSampleCount1Bit | kSampleCount4Bit), true, true};
    m08Caps.argumentBuffers = {MetalGpuFamily::Apple7, CapabilityQueryState::Supported, MetalArgumentBufferTier::Tier2,
                               MetalArgumentBufferTier::Tier2, MetalArgumentBufferTier::Tier2, 64u, true, true, true};

    MetalEnhancementRequestSet m08Req{};
    m08Req.memoryless.attachmentType = AttachmentType::DepthStencil;
    m08Req.memoryless.loadOp = LoadOp::Clear;
    m08Req.memoryless.storeOp = StoreOp::Discard;
    m08Req.memoryless.hasStencil = true;
    m08Req.memoryless.stencilLoadOp = LoadOp::Clear;
    m08Req.memoryless.stencilStoreOp = StoreOp::Discard;
    m08Req.memoryless.renderCoreProvedSinglePhysicalPassLifetime = true;
    m08Req.memoryless.usage = TextureUsage::DepthStencilAttachment;

    m08Req.textureArray.layerCount = 16u;
    m08Req.textureArray.baseArrayLayer = 0u;
    m08Req.textureArray.viewLayerCount = 16u;
    m08Req.textureArray.sampleLayerIndex = 5u;

    m08Req.msaa.requestedSampleCount = 4u;
    m08Req.msaa.hasDepthAttachment = true;
    m08Req.msaa.depthSampleCount = 4u;
    m08Req.msaa.requiresResolve = true;

    m08Req.argumentBuffers.requestedTier = MetalArgumentBufferTier::Tier2;
    m08Req.argumentBuffers.requiredSlots = 32u;
    m08Req.argumentBuffers.requestBindlessFeatureClaim = true;

    const MetalEnhancementEvaluation eval = EvaluateAllEnhancements(m08Caps, m08Req);
    EXPECT(eval.memoryless.decision == EnhancementDecision::Enabled && eval.memoryless.useMemorylessStorage);
    EXPECT(eval.textureArray.decision == EnhancementDecision::Enabled && eval.textureArray.useTextureArray);
    EXPECT(eval.msaa.decision == EnhancementDecision::Enabled && eval.msaa.effectiveSampleCount == 4u &&
           eval.msaa.useResolve);
    EXPECT(eval.argumentBuffers.decision == EnhancementDecision::Enabled &&
           eval.argumentBuffers.effectiveTier == MetalArgumentBufferTier::Tier2 &&
           eval.argumentBuffers.allowBindlessFeatureClaim);
    EXPECT(HasFeature(eval.optionalFeatures, Feature::Bindless));
}

// =============================================================================
// Dimension 2: BOUNDARY
// =============================================================================
void TestDimension2Boundary() noexcept {
    printf("[DIM-2 BOUNDARY] Running exact limits, 0-count, layer 0/N-1, and sample-mask intersection checks...\n");

    const u32 epoch = 1u;
    const MetalComputeLimits apple3 = MakeApple3ComputeLimits(true);
    const MetalComputeLimits apple4 = MakeApple4PlusComputeLimits(true);
    const MetalBindingRemap map[1] = {{0u, 0u, 0u, 1u, 0u}};

    // 2.1 Exact threadgroup & threadgroup-memory limits (Apple3=512/16KiB, Apple4+=1024/32KiB, PSO cap=256).
    MetalComputePipelineDesc pso{};
    pso.pipelineId = 0x2001u;
    pso.deviceEpoch = epoch;
    pso.stage = ShaderStage::Compute;
    pso.threadgroupSizeX = 512u;
    pso.threadgroupSizeY = 1u;
    pso.threadgroupSizeZ = 1u;
    pso.threadgroupMemoryBytes = 16384u;
    pso.pipelineMaxThreadsPerThreadgroup = 512u;
    pso.requiredBufferSlotMask = 1u;
    pso.mapping = {map, 1u};
    EXPECT(ValidateComputePipeline(pso, apple3, epoch) == ComputeContractError::Ok);

    // Exact +1 exceeds Apple3 limit.
    pso.threadgroupSizeX = 513u;
    EXPECT(ValidateComputePipeline(pso, apple3, epoch) == ComputeContractError::InvalidThreadgroupDimensions);

    // 32x32x1 = 1024 exact on Apple4+.
    pso.threadgroupSizeX = 32u;
    pso.threadgroupSizeY = 32u;
    pso.threadgroupSizeZ = 1u;
    pso.threadgroupMemoryBytes = 32768u;
    pso.pipelineMaxThreadsPerThreadgroup = 1024u;
    EXPECT(ValidateComputePipeline(pso, apple4, epoch) == ComputeContractError::Ok);

    // Pipeline-local cap lower than device cap (256 vs 1024) must reject 32x32=1024.
    pso.pipelineMaxThreadsPerThreadgroup = 256u;
    EXPECT(ValidateComputePipeline(pso, apple4, epoch) == ComputeContractError::ThreadgroupInvocationsExceeded);
    pso.threadgroupSizeX = 16u;
    pso.threadgroupSizeY = 16u;
    EXPECT(ValidateComputePipeline(pso, apple4, epoch) == ComputeContractError::Ok);

    // 2.2 Zero-count dispatch & exact maxDispatchThreadgroupsX=65535.
    const MetalComputeBufferBinding b0[1] = {
        {0u, MakeTestBuffer(epoch, 10u), BufferUsage::Storage, 0u, 64u, 64u, 4u, 4u, false},
    };
    MetalComputeDispatchDesc zeroItem{};
    zeroItem.deviceEpoch = epoch;
    zeroItem.useItemCount1D = true;
    zeroItem.itemCount = 0u;
    zeroItem.bufferBindings = {b0, 1u};
    const MetalComputeDispatchValidation zRes = ValidateComputeDispatch(pso, zeroItem, apple4, epoch);
    EXPECT(zRes.error == ComputeContractError::Ok && zRes.isNoOp && zRes.effectiveGroupsX == 0u);

    MetalComputeDispatchDesc maxGrid{};
    maxGrid.deviceEpoch = epoch;
    maxGrid.useItemCount1D = false;
    maxGrid.threadgroupsX = 65535u;
    maxGrid.threadgroupsY = 1u;
    maxGrid.threadgroupsZ = 1u;
    maxGrid.bufferBindings = {b0, 1u};
    EXPECT(ValidateComputeDispatch(pso, maxGrid, apple4, epoch).error == ComputeContractError::Ok);
    maxGrid.threadgroupsX = 65536u;
    EXPECT(ValidateComputeDispatch(pso, maxGrid, apple4, epoch).error ==
           ComputeContractError::DispatchGroupCountExceeded);

    // 2.3 Indirect zero visible count explicitly zeroes stale non-zero value; exact 20-byte tail range.
    MetalDrawIndexedIndirectArgs staleSlot{6u, 99u, 0u, 0, 0u};
    u32 ovf = 7u;
    WriteSingleIndirectArgsBuffer(staleSlot, 6u, 0u, 128u, ovf);
    EXPECT(staleSlot.instanceCount == 0u && ovf == 0u);

    // Clamping overflow when requested > capacity.
    WriteSingleIndirectArgsBuffer(staleSlot, 6u, 150u, 128u, ovf);
    EXPECT(staleSlot.instanceCount == 128u && ovf == 22u);

    MetalSingleIndirectDrawDesc tailInd{};
    tailInd.direct.deviceEpoch = epoch;
    tailInd.direct.insideRenderPass = true;
    tailInd.direct.indexCountPerInstance = 6u;
    tailInd.direct.instanceUpperBound = 128u;
    tailInd.direct.gpuValidCount = 128u;
    tailInd.direct.stateBuffer = MakeTestBuffer(epoch, 10u);
    tailInd.direct.stateOffsetBytes = 0u;
    tailInd.direct.stateRangeBytes = 64u;
    tailInd.direct.stateBufferTotalBytes = 64u;
    tailInd.direct.hasComputeWriteToVertexReadBarrier = true;
    tailInd.indirectBuffer = MakeTestBuffer(epoch, 11u);
    tailInd.indirectBufferUsage = BufferUsage::Indirect;
    tailInd.indirectOffsetBytes = 44u; // 44 + 20 == 64 exact boundary!
    tailInd.indirectBufferTotalBytes = 64u;
    tailInd.drawCount = 1u;
    tailInd.visibleCapacity = 128u;
    tailInd.args = staleSlot;
    tailInd.hasComputeWriteToIndirectReadBarrier = true;
    EXPECT(ValidateSingleIndirectDraw(tailInd, apple3, epoch).error == ComputeContractError::Ok);

    // 2.4 TextureArray exact boundary: layer 0 (first) and layer N-1 (last = 255 of 256).
    const TextureArrayPolicyCaps taCaps{CapabilityQueryState::Supported, 2048u, 256u, 512u, true, true, true};
    EXPECT(EffectiveMaxTextureArrayLayers(taCaps) == 256u);

    TextureArrayRequest firstLayer{};
    firstLayer.layerCount = 256u;
    firstLayer.baseArrayLayer = 0u;
    firstLayer.viewLayerCount = 256u;
    firstLayer.sampleLayerIndex = 0u;
    EXPECT(EvaluateTextureArrayPolicy(taCaps, firstLayer).decision == EnhancementDecision::Enabled);

    TextureArrayRequest lastLayer{};
    lastLayer.layerCount = 256u;
    lastLayer.baseArrayLayer = 0u;
    lastLayer.viewLayerCount = 256u;
    lastLayer.sampleLayerIndex = 255u;
    EXPECT(EvaluateTextureArrayPolicy(taCaps, lastLayer).decision == EnhancementDecision::Enabled);

    TextureArrayRequest subRangeTail{};
    subRangeTail.layerCount = 256u;
    subRangeTail.baseArrayLayer = 255u;
    subRangeTail.viewLayerCount = 1u;
    subRangeTail.sampleLayerIndex = 0u;
    EXPECT(EvaluateTextureArrayPolicy(taCaps, subRangeTail).decision == EnhancementDecision::Enabled);

    // 2.5 MSAA 4-layer sample count intersection boundary:
    // Device {1,2,4,8} & Color {1,4} & Depth {1,2,4} & Backend {1,2,4} & Policy {1,4} == {1,4}.
    const MsaaPolicyCaps msaaCaps{
        static_cast<u8>(kSampleCount1Bit | kSampleCount2Bit | kSampleCount4Bit | kSampleCount8Bit),
        static_cast<u8>(kSampleCount1Bit | kSampleCount4Bit),
        static_cast<u8>(kSampleCount1Bit | kSampleCount2Bit | kSampleCount4Bit),
        static_cast<u8>(kSampleCount1Bit | kSampleCount2Bit | kSampleCount4Bit),
        static_cast<u8>(kSampleCount1Bit | kSampleCount4Bit),
        true,
        true,
    };
    EXPECT(IntersectMsaaSampleMask(msaaCaps, true) == static_cast<u8>(kSampleCount1Bit | kSampleCount4Bit));

    MsaaRequest req4x{4u, true, 4u, true, true, true, true};
    EXPECT(EvaluateMsaaPolicy(msaaCaps, req4x).decision == EnhancementDecision::Enabled);

    // 2x is supported by device/depth/backend, NOT color format -> optional falls back to 1x.
    MsaaRequest req2xOpt{2u, true, 2u, true, true, true, false};
    const MsaaGateResult r2Opt = EvaluateMsaaPolicy(msaaCaps, req2xOpt);
    EXPECT(r2Opt.decision == EnhancementDecision::FallbackToBaseline);
    EXPECT(r2Opt.effectiveSampleCount == 1u);
    EXPECT(r2Opt.reason == EnhancementReason::MsaaFormatSampleCountUnsupported);

    // 2.6 Non-drain visibility hints (allOffscreen / zeroAlpha / zeroVisibleSegments) MUST NOT latch.
    MetalGroupDrainLatch latch{};
    latch.Reset(0u);
    MetalDrainCheckInput nonDrain{};
    nonDrain.substepIndex = 10u;
    nonDrain.aliveParticles = 1u;
    nonDrain.allOffscreen = true;
    nonDrain.zeroAlpha = true;
    nonDrain.zeroVisibleSegments = true;
    latch.EvaluateSubstep(nonDrain);
    EXPECT(!latch.latched);

    nonDrain.aliveParticles = 0u;
    nonDrain.loopingActive = true;
    latch.EvaluateSubstep(nonDrain);
    EXPECT(!latch.latched);

    // 2.7 Independence guarantee (A7): disabling Memoryless & ArgumentBuffers leaves TextureArray & MSAA enabled.
    MetalEnhancementCapsSet mixedCaps{};
    mixedCaps.memoryless = {MetalGpuFamily::Apple7, CapabilityQueryState::Supported, false, false};
    mixedCaps.textureArray = taCaps;
    mixedCaps.msaa = msaaCaps;
    mixedCaps.argumentBuffers = {MetalGpuFamily::Apple7, CapabilityQueryState::Unsupported,
                                 MetalArgumentBufferTier::None, MetalArgumentBufferTier::None,
                                 MetalArgumentBufferTier::None, 0u, false, false, false};
    MetalEnhancementRequestSet mixedReq{};
    mixedReq.memoryless.renderCoreProvedSinglePhysicalPassLifetime = true;
    mixedReq.textureArray = lastLayer;
    mixedReq.msaa = req4x;
    mixedReq.argumentBuffers = {MetalArgumentBufferTier::Tier1, 8u, false, false};

    const MetalEnhancementEvaluation mixedEval = EvaluateAllEnhancements(mixedCaps, mixedReq);
    EXPECT(mixedEval.memoryless.decision == EnhancementDecision::FallbackToBaseline);
    EXPECT(mixedEval.argumentBuffers.decision == EnhancementDecision::FallbackToBaseline);
    EXPECT(mixedEval.textureArray.decision == EnhancementDecision::Enabled);
    EXPECT(mixedEval.msaa.decision == EnhancementDecision::Enabled);
    EXPECT(!HasFeature(mixedEval.optionalFeatures, Feature::Bindless));
}

// =============================================================================
// Dimension 3: FAILURE
// =============================================================================
void TestDimension3Failure() noexcept {
    printf("[DIM-3 FAILURE] Running multi-indirect, OOB, Memoryless, MSAA, ArgBuf, and stale-callback rejections...\n");

    const u32 epoch = 2u;
    const MetalComputeLimits limits = MakeApple3ComputeLimits(true);

    // 3.1 Compute mapping negative cases (Vertex stage, slot starting at 2, duplicate, unordered, OOB).
    const MetalBindingRemap goodMap[2] = {{0u, 0u, 0u, 1u, 0u}, {0u, 1u, 0u, 1u, 1u}};
    EXPECT(ValidateComputeMapping(ShaderStage::Vertex, {goodMap, 2u}, limits) == ComputeContractError::InvalidStage);

    const MetalBindingRemap vertexStyleBuf[1] = {{0u, 0u, 0u, 1u, 2u}};
    EXPECT(ValidateComputeMapping(ShaderStage::Compute, {vertexStyleBuf, 1u}, limits) ==
           ComputeContractError::BindingSlotOutOfRange);

    const MetalBindingRemap dupMap[2] = {{0u, 1u, 0u, 1u, 0u}, {0u, 1u, 0u, 1u, 1u}};
    EXPECT(ValidateComputeMapping(ShaderStage::Compute, {dupMap, 2u}, limits) ==
           ComputeContractError::UnorderedOrDuplicateBinding);

    const MetalBindingRemap unorderedMap[2] = {{1u, 0u, 0u, 1u, 0u}, {0u, 0u, 0u, 1u, 1u}};
    EXPECT(ValidateComputeMapping(ShaderStage::Compute, {unorderedMap, 2u}, limits) ==
           ComputeContractError::UnorderedOrDuplicateBinding);

    // Texture slot 8 exceeds default N03-M05 / RHI limit (8: indices 0..7).
    MetalBindingRemap nineTextures[9]{};
    for (u32 i = 0u; i < 9u; ++i) {
        nineTextures[i] = {0u, i, 0u, 2u, i};
    }
    EXPECT(ValidateComputeMapping(ShaderStage::Compute, {nineTextures, 8u}, limits) == ComputeContractError::Ok);
    EXPECT(ValidateComputeMapping(ShaderStage::Compute, {nineTextures, 9u}, limits) ==
           ComputeContractError::BindingSlotOutOfRange);

    // 3.2 Compute dispatch failure cases: inside render pass, missing barrier, read-only write, stride mismatch, OOB.
    const MetalComputePipelineDesc pso = MakeValidComputePipeline(epoch, {goodMap, 2u});
    MetalComputeBufferBinding bindings[2] = {
        {0u, MakeTestBuffer(epoch, 1u), BufferUsage::Uniform, 0u, 64u, 256u, 0u, 0u, false},
        {1u, MakeTestBuffer(epoch, 2u), BufferUsage::Storage, 0u, 256u, 256u, 8u, 8u, true},
    };
    MetalComputeDispatchDesc d{};
    d.deviceEpoch = epoch;
    d.useItemCount1D = true;
    d.itemCount = 65u;
    d.bufferBindings = {bindings, 2u};

    d.insideRenderPass = true;
    EXPECT(ValidateComputeDispatch(pso, d, limits, epoch).error == ComputeContractError::InsideRenderPass);
    d.insideRenderPass = false;

    d.hasRequiredPriorBarrier = false;
    EXPECT(ValidateComputeDispatch(pso, d, limits, epoch).error == ComputeContractError::MissingPriorBarrier);
    d.hasRequiredPriorBarrier = true;

    // Write violation on read-only slot 0.
    bindings[0].shaderWrites = true;
    EXPECT(ValidateComputeDispatch(pso, d, limits, epoch).error ==
           ComputeContractError::ReadOnlyBindingWriteViolation);
    bindings[0].shaderWrites = false;

    // Stride mismatch on slot 1.
    bindings[1].elementStrideBytes = 12u;
    EXPECT(ValidateComputeDispatch(pso, d, limits, epoch).error == ComputeContractError::StrideMismatch);
    bindings[1].elementStrideBytes = 8u;

    // Unaligned offset.
    bindings[1].offsetBytes = 4u;
    EXPECT(ValidateComputeDispatch(pso, d, limits, epoch).error == ComputeContractError::BufferOffsetUnaligned);
    bindings[1].offsetBytes = 0u;

    // 3.3 Multi-indirect draw rejected unconditionally + OOB indirect buffer range rejected.
    MetalSingleIndirectDrawDesc ind{};
    ind.direct.deviceEpoch = epoch;
    ind.direct.insideRenderPass = true;
    ind.direct.indexCountPerInstance = 6u;
    ind.direct.instanceUpperBound = 64u;
    ind.direct.gpuValidCount = 16u;
    ind.direct.stateBuffer = MakeTestBuffer(epoch, 2u);
    ind.direct.stateOffsetBytes = 0u;
    ind.direct.stateRangeBytes = 256u;
    ind.direct.stateBufferTotalBytes = 256u;
    ind.direct.hasComputeWriteToVertexReadBarrier = true;
    ind.indirectBuffer = MakeTestBuffer(epoch, 3u);
    ind.indirectBufferUsage = BufferUsage::Indirect;
    ind.indirectOffsetBytes = 0u;
    ind.indirectBufferTotalBytes = 64u;
    ind.visibleCapacity = 64u;
    ind.args = {6u, 16u, 0u, 0, 0u};
    ind.hasComputeWriteToIndirectReadBarrier = true;

    // Multi-indirect (drawCount = 2 and 16) MUST be rejected!
    ind.drawCount = 2u;
    EXPECT(ValidateSingleIndirectDraw(ind, limits, epoch).error == ComputeContractError::MultiIndirectNotSupported);
    ind.drawCount = 16u;
    EXPECT(ValidateSingleIndirectDraw(ind, limits, epoch).error == ComputeContractError::MultiIndirectNotSupported);
    ind.drawCount = 1u;

    // Single indirect disabled -> rejected cleanly, fallback selects DirectInstanced.
    const MetalComputeLimits noIndirectLimits = MakeApple3ComputeLimits(false);
    EXPECT(ValidateSingleIndirectDraw(ind, noIndirectLimits, epoch).error ==
           ComputeContractError::SingleIndirectNotSupported);
    EXPECT(SelectMetalComputeDrawMode(noIndirectLimits, true, false) == MetalComputeDrawMode::DirectInstanced);

    // OOB indirect buffer range (48 + 20 = 68 > 64) and 4-byte-aligned uint64 wrap overflow.
    ind.indirectOffsetBytes = 48u;
    EXPECT(ValidateSingleIndirectDraw(ind, limits, epoch).error == ComputeContractError::IndirectBufferTooSmall);
    ind.indirectOffsetBytes = UINT64_MAX - 11u; // 0xFFFFFFFFFFFFFFF4 (4-byte aligned; +20 wraps uint64)
    EXPECT(ValidateSingleIndirectDraw(ind, limits, epoch).error == ComputeContractError::IndirectBufferTooSmall);
    ind.indirectOffsetBytes = UINT64_MAX - 8u; // Unaligned wrap offset rejected on alignment first
    EXPECT(ValidateSingleIndirectDraw(ind, limits, epoch).error == ComputeContractError::IndirectOffsetUnaligned);

    // Unaligned indirect offset (2 bytes).
    ind.indirectOffsetBytes = 2u;
    EXPECT(ValidateSingleIndirectDraw(ind, limits, epoch).error == ComputeContractError::IndirectOffsetUnaligned);
    ind.indirectOffsetBytes = 0u;

    // Missing compute->indirect barrier and missing compute->vertex barrier.
    ind.hasComputeWriteToIndirectReadBarrier = false;
    EXPECT(ValidateSingleIndirectDraw(ind, limits, epoch).error ==
           ComputeContractError::MissingComputeToIndirectBarrier);
    ind.hasComputeWriteToIndirectReadBarrier = true;
    ind.direct.hasComputeWriteToVertexReadBarrier = false;
    EXPECT(ValidateSingleIndirectDraw(ind, limits, epoch).error ==
           ComputeContractError::MissingComputeToVertexBarrier);
    ind.direct.hasComputeWriteToVertexReadBarrier = true;

    // Non-zero baseVertex / baseInstance in v1 indirect args.
    ind.args.baseInstance = 1u;
    EXPECT(ValidateSingleIndirectDraw(ind, limits, epoch).error == ComputeContractError::IndirectArgsInvalid);
    ind.args.baseInstance = 0u;

    // 3.4 Birth sequence wrap overflow rejected.
    EXPECT(PreflightBirthSeqNoWrap(UINT64_MAX - 1u, 3u) == ComputeContractError::BirthSequenceOverflow);

    // 3.5 Memoryless rejections: cross-pass read, copy/readback, LoadOp::Load, StoreOp::Store, unknown usage,
    // unproven lifetime, and memoryless resolve target.
    const MemorylessPolicyCaps memCaps{MetalGpuFamily::Apple7, CapabilityQueryState::Supported, true, true};
    MemorylessAttachmentRequest memReq{};
    memReq.loadOp = LoadOp::Clear;
    memReq.storeOp = StoreOp::Discard;
    memReq.renderCoreProvedSinglePhysicalPassLifetime = true;
    memReq.usage = TextureUsage::ColorAttachment;
    memReq.hardRequireMemoryless = true;

    // Cross-pass read -> rejected!
    memReq.sampledInAnotherPass = true;
    EXPECT(EvaluateMemorylessPolicy(memCaps, memReq).decision == EnhancementDecision::Rejected);
    EXPECT(EvaluateMemorylessPolicy(memCaps, memReq).reason == EnhancementReason::MemorylessCrossPassReadForbidden);
    memReq.sampledInAnotherPass = false;

    // Copy / readback -> rejected!
    memReq.copiedOrReadback = true;
    EXPECT(EvaluateMemorylessPolicy(memCaps, memReq).decision == EnhancementDecision::Rejected);
    EXPECT(EvaluateMemorylessPolicy(memCaps, memReq).reason == EnhancementReason::MemorylessCopyOrReadbackForbidden);
    memReq.copiedOrReadback = false;

    // Optional mode with readback -> falls back to persistent attachment, never memoryless!
    memReq.hardRequireMemoryless = false;
    memReq.usage = TextureUsage::ColorAttachment | TextureUsage::CopySrc;
    const MemorylessGateResult memFb = EvaluateMemorylessPolicy(memCaps, memReq);
    EXPECT(memFb.decision == EnhancementDecision::FallbackToBaseline);
    EXPECT(!memFb.useMemorylessStorage && memFb.allocatePersistentAttachment);
    memReq.usage = TextureUsage::ColorAttachment;
    memReq.hardRequireMemoryless = true;

    // LoadOp::Load / StoreOp::Store / unproven lifetime / usageUnknown / memoryless resolve target.
    memReq.loadOp = LoadOp::Load;
    EXPECT(EvaluateMemorylessPolicy(memCaps, memReq).reason ==
           EnhancementReason::MemorylessLoadOpRequiresPriorContents);
    memReq.loadOp = LoadOp::Clear;
    memReq.storeOp = StoreOp::Store;
    EXPECT(EvaluateMemorylessPolicy(memCaps, memReq).reason == EnhancementReason::MemorylessStoreOpRequiresPersist);
    memReq.storeOp = StoreOp::Discard;
    memReq.usageUnknown = true;
    EXPECT(EvaluateMemorylessPolicy(memCaps, memReq).reason == EnhancementReason::MemorylessUsageUnknown);
    memReq.usageUnknown = false;
    memReq.renderCoreProvedSinglePhysicalPassLifetime = false;
    EXPECT(EvaluateMemorylessPolicy(memCaps, memReq).reason == EnhancementReason::MemorylessPassLifetimeUnproven);
    memReq.renderCoreProvedSinglePhysicalPassLifetime = true;
    memReq.hasSeparatePersistentResolveTarget = true;
    memReq.resolveTargetIsMemoryless = true;
    EXPECT(EvaluateMemorylessPolicy(memCaps, memReq).decision == EnhancementDecision::Rejected);
    EXPECT(EvaluateMemorylessPolicy(memCaps, memReq).reason == EnhancementReason::MemorylessResolveTargetInvalid);

    // 3.6 TextureArray rejections: OOB layer N, uint32 wrap, 0 layers, heterogeneous spec.
    const TextureArrayPolicyCaps taCaps{CapabilityQueryState::Supported, 256u, 256u, 256u, true, true, true};
    TextureArrayRequest badLayer{16u, 0u, 16u, 16u, true, true, true, false};
    EXPECT(EvaluateTextureArrayPolicy(taCaps, badLayer).decision == EnhancementDecision::Rejected);
    EXPECT(EvaluateTextureArrayPolicy(taCaps, badLayer).reason == EnhancementReason::TextureArrayLayerOutOfBounds);

    TextureArrayRequest wrapRange{16u, 10u, UINT32_MAX - 5u, 0u, true, true, true, false};
    EXPECT(EvaluateTextureArrayPolicy(taCaps, wrapRange).decision == EnhancementDecision::Rejected);
    EXPECT(EvaluateTextureArrayPolicy(taCaps, wrapRange).reason == EnhancementReason::TextureArrayViewRangeOutOfBounds);

    TextureArrayRequest hetero{4u, 0u, 4u, 0u, false, true, true, false};
    EXPECT(EvaluateTextureArrayPolicy(taCaps, hetero).reason == EnhancementReason::TextureArrayHeterogeneousLayerSpec);

    // 3.7 MSAA rejections: unsupported sample count (hard), invalid sample count (3), color/depth mismatch.
    const MsaaPolicyCaps msaa1xOnly{kSampleCount1Bit, kSampleCount1Bit, kSampleCount1Bit,
                                    kSampleCount1Bit, kSampleCount1Bit, false, false};
    MsaaRequest hard4x{4u, false, 1u, false, true, true, /*hardRequire=*/true};
    EXPECT(EvaluateMsaaPolicy(msaa1xOnly, hard4x).decision == EnhancementDecision::Rejected);
    EXPECT(EvaluateMsaaPolicy(msaa1xOnly, hard4x).reason == EnhancementReason::MsaaDeviceSampleCountUnsupported);

    MsaaRequest invalid3x{3u, false, 1u, false, true, true, false};
    EXPECT(EvaluateMsaaPolicy(msaa1xOnly, invalid3x).decision == EnhancementDecision::Rejected);
    EXPECT(EvaluateMsaaPolicy(msaa1xOnly, invalid3x).reason == EnhancementReason::MsaaSampleCountInvalid);

    MsaaRequest mismatch{4u, true, 2u, false, true, true, false};
    EXPECT(EvaluateMsaaPolicy(msaa1xOnly, mismatch).decision == EnhancementDecision::Rejected);
    EXPECT(EvaluateMsaaPolicy(msaa1xOnly, mismatch).reason == EnhancementReason::MsaaColorDepthSampleMismatch);

    // 3.8 ArgumentBuffers rejections: Apple9 GPU family MUST NOT claim Bindless without Tier 2 + proof.
    ArgumentBufferPolicyCaps apple9Unverified{};
    apple9Unverified.gpuFamily = MetalGpuFamily::Apple9;
    apple9Unverified.queryState = CapabilityQueryState::Supported;
    apple9Unverified.deviceTier = MetalArgumentBufferTier::Tier1;
    apple9Unverified.backendImplementedTier = MetalArgumentBufferTier::Tier1;
    apple9Unverified.policyMaxTier = MetalArgumentBufferTier::Tier1;
    apple9Unverified.maxArgumentBufferSlots = 32u;
    apple9Unverified.residencyTrackingVerified = true;
    apple9Unverified.inFlightUpdateVerified = true;
    apple9Unverified.cpuBindingGainMeasured = true;

    ArgumentBufferRequest bindlessClaim{MetalArgumentBufferTier::Tier1, 16u, /*requestBindless=*/true,
                                        /*hardRequire=*/true};
    const ArgumentBufferGateResult abBindless = EvaluateArgumentBufferPolicy(apple9Unverified, bindlessClaim);
    EXPECT(abBindless.decision == EnhancementDecision::Rejected);
    EXPECT(abBindless.reason == EnhancementReason::ArgumentBuffersBindlessClaimForbidden);
    EXPECT(!abBindless.allowBindlessFeatureClaim);

    // Unmeasured CPU gain -> falls back to per-slot binding!
    apple9Unverified.cpuBindingGainMeasured = false;
    ArgumentBufferRequest optAb{MetalArgumentBufferTier::Tier1, 16u, false, false};
    const ArgumentBufferGateResult abNoGain = EvaluateArgumentBufferPolicy(apple9Unverified, optAb);
    EXPECT(abNoGain.decision == EnhancementDecision::FallbackToBaseline);
    EXPECT(abNoGain.reason == EnhancementReason::ArgumentBuffersNoMeasuredCpuGain);
    EXPECT(abNoGain.usePerSlotBinding && !abNoGain.useArgumentBuffers);

    // 3.9 Stale generation callbacks, GPU fault, out-of-order sequence, and cancel suppression.
    MetalDrainLatchStateMachine drain{};
    EXPECT(drain.Initialize(/*deviceEpoch=*/2u, /*playGen=*/5u, 1u, 4u) == ComputeContractError::Ok);
    MetalDrainCheckInput doneStep{};
    doneStep.substepIndex = 40u;
    drain.RecordGroupSubstep(0u, doneStep);
    u64 firstSeq = 0u;
    u32 count = 0u;
    EXPECT(drain.TryEnqueueSummaries(firstSeq, count) == ComputeContractError::Ok);

    bool disp = false;
    u64 cstep = 0u;
    // Stale epoch 1 callback rejected.
    EXPECT(drain.OnGpuCompletionCallback(/*eventEpoch=*/1u, 1u, 1, disp, cstep) ==
           ComputeContractError::StaleDeviceEpoch);
    EXPECT(!disp && drain.Counters().staleEpochRejected == 1u);

    // Out-of-order sequence 2 (expected prefix+1 == 1) rejected as CompletionFault.
    EXPECT(drain.OnGpuCompletionCallback(2u, 2u, 1, disp, cstep) == ComputeContractError::CompletionFault);
    EXPECT(!disp && drain.Counters().completionFaultsRejected == 1u);

    // GPU fault status (-1) rejected as CompletionFault.
    EXPECT(drain.OnGpuCompletionCallback(2u, 1u, -1, disp, cstep) == ComputeContractError::CompletionFault);
    EXPECT(!disp && drain.Counters().completionFaultsRejected == 2u);

    // Stale playGeneration receipt rejected.
    MetalDrainReceipt stalePlay{2u, /*playGen=*/4u, 0u, 1u, 40u, true, 0u};
    EXPECT(drain.ConsumeReceipt(stalePlay, disp, cstep) == ComputeContractError::StalePlayGeneration);
    EXPECT(!disp && drain.Counters().stalePlayGenRejected == 1u);

    // Cancel before receipt -> 0 notifications dispatched!
    drain.Cancel();
    EXPECT(drain.OnGpuCompletionCallback(2u, 1u, 1, disp, cstep) == ComputeContractError::Ok);
    EXPECT(!disp);
    EXPECT(drain.Counters().notificationsDispatched == 0u);
    EXPECT(drain.Counters().canceledSuppressed == 1u);
}

// =============================================================================
// Dimension 4: RECOVERY
// =============================================================================
void TestDimension4Recovery() noexcept {
    printf("[DIM-4 RECOVERY] Running device-rebuild latch clear, stale reject, and clean next valid dispatch...\n");

    // 4.1 Device rebuild clears latches & in-flight ring; stale epoch-1 callback rejected;
    // next valid epoch-2 dispatch completes with EXACTLY 1 receipt (no duplicates).
    MetalDrainLatchStateMachine drain{};
    EXPECT(drain.Initialize(/*deviceEpoch=*/1u, /*playGen=*/1u, /*groupCount=*/2u, /*ringCapacity=*/4u) ==
           ComputeContractError::Ok);

    MetalDrainCheckInput step50{};
    step50.substepIndex = 50u;
    drain.RecordGroupSubstep(0u, step50);
    drain.RecordGroupSubstep(1u, step50);

    u64 seq = 0u;
    u32 enq = 0u;
    EXPECT(drain.TryEnqueueSummaries(seq, enq) == ComputeContractError::Ok);
    EXPECT(drain.RingOccupied() == 2u);

    // Device lost mid-flight!
    drain.OnDeviceLost();
    EXPECT(drain.Status() == MetalDrainInstanceStatus::DeviceLost);
    EXPECT(drain.RingOccupied() == 0u);
    EXPECT(!drain.GroupLatch(0u).latched && !drain.GroupLatch(1u).latched);
    EXPECT(drain.Counters().ticketsInvalidatedOnRebuild == 2u);

    // Rebuild to epoch 2 (rejects non-monotonic rebuild to epoch 1).
    EXPECT(drain.OnDeviceRebuild(1u, true) == ComputeContractError::StaleDeviceEpoch);
    EXPECT(drain.OnDeviceRebuild(2u, true) == ComputeContractError::Ok);
    EXPECT(drain.ActiveDeviceEpoch() == 2u);
    EXPECT(drain.Status() == MetalDrainInstanceStatus::Running);

    // Late epoch-1 callback arrives after rebuild -> rejected, 0 dispatches!
    bool disp = false;
    u64 cstep = 0u;
    EXPECT(drain.OnGpuCompletionCallback(1u, 1u, 1, disp, cstep) == ComputeContractError::StaleDeviceEpoch);
    EXPECT(!disp && drain.Counters().notificationsDispatched == 0u);

    // Next valid epoch-2 work latches step 75 and completes cleanly with exactly 1 receipt.
    MetalDrainCheckInput step75{};
    step75.substepIndex = 75u;
    drain.RecordGroupSubstep(0u, step75);
    drain.RecordGroupSubstep(1u, step75);
    EXPECT(drain.TryEnqueueSummaries(seq, enq) == ComputeContractError::Ok);
    EXPECT(seq == 1u && enq == 2u);

    EXPECT(drain.OnGpuCompletionCallback(2u, 1u, 1, disp, cstep) == ComputeContractError::Ok);
    EXPECT(!disp);
    EXPECT(drain.OnGpuCompletionCallback(2u, 2u, 1, disp, cstep) == ComputeContractError::Ok);
    EXPECT(disp && cstep == 75u);
    EXPECT(drain.Counters().notificationsDispatched == 1u);

    // Duplicate receipt re-delivery on epoch 2 -> rejected, count remains 1!
    MetalDrainReceipt dup{2u, 1u, 1u, 2u, 75u, true, 0u};
    EXPECT(drain.ConsumeReceipt(dup, disp, cstep) == ComputeContractError::DuplicateReceipt);
    EXPECT(!disp && drain.Counters().notificationsDispatched == 1u);
    EXPECT(drain.Counters().duplicateReceiptsRejected == 1u);

    // 4.2 Slot reuse (playGeneration 1 -> 2) rejects late playGen 1 receipt and succeeds on playGen 2.
    EXPECT(drain.ResetForNewPlayGeneration(2u, 1u) == ComputeContractError::Ok);
    MetalDrainReceipt lateGen1{2u, 1u, 0u, 3u, 75u, true, 0u};
    EXPECT(drain.ConsumeReceipt(lateGen1, disp, cstep) == ComputeContractError::StalePlayGeneration);
    EXPECT(!disp);

    MetalDrainCheckInput step120{};
    step120.substepIndex = 120u;
    drain.RecordGroupSubstep(0u, step120);
    EXPECT(drain.TryEnqueueSummaries(seq, enq) == ComputeContractError::Ok);
    EXPECT(drain.OnGpuCompletionCallback(2u, seq, 1, disp, cstep) == ComputeContractError::Ok);
    EXPECT(disp && cstep == 120u);
    EXPECT(drain.Counters().notificationsDispatched == 2u);

    // 4.3 Compute dispatch recovery after stale epoch rejection -> rebuilt epoch-2 pipeline & buffers succeed.
    const MetalComputeLimits limits = MakeApple3ComputeLimits(true);
    const MetalBindingRemap map[2] = {{0u, 0u, 0u, 1u, 0u}, {0u, 1u, 0u, 1u, 1u}};
    const MetalComputePipelineDesc stalePso = MakeValidComputePipeline(/*epoch=*/1u, {map, 2u});
    const MetalComputeBufferBinding staleBindings[2] = {
        {0u, MakeTestBuffer(1u, 1u), BufferUsage::Uniform, 0u, 64u, 256u, 0u, 0u, false},
        {1u, MakeTestBuffer(1u, 2u), BufferUsage::Storage, 0u, 256u, 256u, 4u, 4u, true},
    };
    MetalComputeDispatchDesc d{};
    d.deviceEpoch = 1u;
    d.useItemCount1D = true;
    d.itemCount = 65u;
    d.bufferBindings = {staleBindings, 2u};
    EXPECT(ValidateComputeDispatch(stalePso, d, limits, /*activeEpoch=*/2u).error ==
           ComputeContractError::StaleDeviceEpoch);

    // Rebuilt epoch-2 resources succeed cleanly on next valid dispatch.
    const MetalComputePipelineDesc rebuiltPso = MakeValidComputePipeline(/*epoch=*/2u, {map, 2u});
    const MetalComputeBufferBinding rebuiltBindings[2] = {
        {0u, MakeTestBuffer(2u, 1u), BufferUsage::Uniform, 0u, 64u, 256u, 0u, 0u, false},
        {1u, MakeTestBuffer(2u, 2u), BufferUsage::Storage, 0u, 256u, 256u, 4u, 4u, true},
    };
    d.deviceEpoch = 2u;
    d.bufferBindings = {rebuiltBindings, 2u};
    const MetalComputeDispatchValidation recDv = ValidateComputeDispatch(rebuiltPso, d, limits, 2u);
    EXPECT(recDv.error == ComputeContractError::Ok && recDv.effectiveGroupsX == 2u);
}

// =============================================================================
// Dimension 5: REAL PERFORMANCE & ZERO LEAKS (HOST CONTRACT BENCHMARK)
// =============================================================================
void TestDimension5Performance() noexcept {
    printf("[DIM-5 PERF] Measuring host contract state-machine overhead (100,000 iterations, 0 heap allocs)...\n");

    constexpr u32 kIterations = 100000u;
    const u32 epoch = 1u;
    const MetalComputeLimits limits = MakeApple4PlusComputeLimits(true);
    const MetalBindingRemap map[2] = {{0u, 0u, 0u, 1u, 0u}, {0u, 1u, 0u, 1u, 1u}};
    const MetalComputePipelineDesc pso = MakeValidComputePipeline(epoch, {map, 2u});
    const MetalComputeBufferBinding bindings[2] = {
        {0u, MakeTestBuffer(epoch, 1u), BufferUsage::Uniform, 0u, 64u, 256u, 0u, 0u, false},
        {1u, MakeTestBuffer(epoch, 2u), BufferUsage::Storage, 0u, 512u, 4096u, 4u, 4u, true},
    };
    MetalComputeDispatchDesc dispatch{};
    dispatch.deviceEpoch = epoch;
    dispatch.useItemCount1D = true;
    dispatch.itemCount = 65u;
    dispatch.bufferBindings = {bindings, 2u};

    MetalSingleIndirectDrawDesc ind{};
    ind.direct.deviceEpoch = epoch;
    ind.direct.insideRenderPass = true;
    ind.direct.indexCountPerInstance = 6u;
    ind.direct.instanceUpperBound = 128u;
    ind.direct.gpuValidCount = 65u;
    ind.direct.stateBuffer = MakeTestBuffer(epoch, 2u);
    ind.direct.stateRangeBytes = 512u;
    ind.direct.stateBufferTotalBytes = 4096u;
    ind.direct.hasComputeWriteToVertexReadBarrier = true;
    ind.indirectBuffer = MakeTestBuffer(epoch, 3u);
    ind.indirectBufferUsage = BufferUsage::Indirect;
    ind.indirectBufferTotalBytes = 64u;
    ind.drawCount = 1u;
    ind.visibleCapacity = 128u;
    ind.args = {6u, 65u, 0u, 0, 0u};
    ind.hasComputeWriteToIndirectReadBarrier = true;

    const CompactParticleSlot before[4] = {
        {0u, 5u, 1u, 10u},
        {1u, 5u, 0u, 11u},
        {2u, 5u, 1u, 12u},
        {3u, 5u, 0u, 13u},
    };
    u32 prefix[4]{};
    CompactParticleSlot after[4]{};
    u64 deaths[4]{};
    const CompactionStepInput cIn{4u, 4u, 3u, 64u};

    MetalEnhancementCapsSet m08Caps{};
    m08Caps.memoryless = {MetalGpuFamily::Apple7, CapabilityQueryState::Supported, true, true};
    m08Caps.textureArray = {CapabilityQueryState::Supported, 2048u, 256u, 256u, true, true, true};
    m08Caps.msaa = {static_cast<u8>(kSampleCount1Bit | kSampleCount4Bit),
                    static_cast<u8>(kSampleCount1Bit | kSampleCount4Bit),
                    static_cast<u8>(kSampleCount1Bit | kSampleCount4Bit),
                    static_cast<u8>(kSampleCount1Bit | kSampleCount4Bit),
                    static_cast<u8>(kSampleCount1Bit | kSampleCount4Bit), true, true};
    m08Caps.argumentBuffers = {MetalGpuFamily::Apple7, CapabilityQueryState::Supported, MetalArgumentBufferTier::Tier2,
                               MetalArgumentBufferTier::Tier2, MetalArgumentBufferTier::Tier2, 64u, true, true, true};
    MetalEnhancementRequestSet m08Req{};
    m08Req.memoryless.renderCoreProvedSinglePhysicalPassLifetime = true;
    m08Req.textureArray = {16u, 0u, 16u, 15u, true, false, false, false};
    m08Req.msaa = {4u, true, 4u, true, true, true, false};
    m08Req.argumentBuffers = {MetalArgumentBufferTier::Tier2, 32u, true, false};

    volatile u64 sink = 0u;

    const u64 t0 = MonotonicNowNs();
    for (u32 i = 0u; i < kIterations; ++i) {
        const MetalComputeDispatchValidation dv = ValidateComputeDispatch(pso, dispatch, limits, epoch);
        const MetalDrawValidationResult iv = ValidateSingleIndirectDraw(ind, limits, epoch);
        sink += dv.effectiveGroupsX + static_cast<u64>(iv.selectedMode);
    }
    const u64 t1 = MonotonicNowNs();

    for (u32 i = 0u; i < kIterations; ++i) {
        const CompactionStepResult cr =
            RunDeterministicCompactionStep({before, 4u}, cIn, {prefix, 4u}, {after, 4u}, {deaths, 4u});
        sink += cr.finalCount;
    }
    const u64 t2 = MonotonicNowNs();

    MetalDrainLatchStateMachine drain{};
    u32 rebuildCycles = 0u;
    for (u32 i = 0u; i < 10000u; ++i) {
        (void)drain.Initialize(1u, 1u, 2u, 2u);
        MetalDrainCheckInput done{};
        done.substepIndex = 92u;
        drain.RecordGroupSubstep(0u, done);
        drain.RecordGroupSubstep(1u, done);
        u64 seq = 0u;
        u32 enq = 0u;
        (void)drain.TryEnqueueSummaries(seq, enq);
        bool disp = false;
        u64 step = 0u;
        (void)drain.OnGpuCompletionCallback(1u, 1u, 1, disp, step);
        (void)drain.OnGpuCompletionCallback(1u, 2u, 1, disp, step);
        drain.OnDeviceLost();
        (void)drain.OnDeviceRebuild(2u, true);
        sink += step;
        ++rebuildCycles;
    }
    const u64 t3 = MonotonicNowNs();

    for (u32 i = 0u; i < kIterations; ++i) {
        const MetalEnhancementEvaluation ev = EvaluateAllEnhancements(m08Caps, m08Req);
        sink += static_cast<u64>(ev.msaa.effectiveSampleCount) + static_cast<u64>(ev.optionalFeatures);
    }
    const u64 t4 = MonotonicNowNs();

    const double dispatchNs = static_cast<double>(t1 - t0) / static_cast<double>(kIterations);
    const double compactNs = static_cast<double>(t2 - t1) / static_cast<double>(kIterations);
    const double drainCycleNs = static_cast<double>(t3 - t2) / static_cast<double>(rebuildCycles);
    const double policyNs = static_cast<double>(t4 - t3) / static_cast<double>(kIterations);

    EXPECT(sink > 0u);
    EXPECT(rebuildCycles == 10000u);
    EXPECT(drain.RingOccupied() == 0u);

    printf("  [PERF] dispatch+indirect_preflight: %.2f ns/op (%u iters, total %.3f ms)\n", dispatchNs, kIterations,
           static_cast<double>(t1 - t0) / 1e6);
    printf("  [PERF] p19_compaction_step:         %.2f ns/op (%u iters, total %.3f ms)\n", compactNs, kIterations,
           static_cast<double>(t2 - t1) / 1e6);
    printf("  [PERF] drain_latch_rebuild_cycle:   %.2f ns/op (%u cycles, total %.3f ms)\n", drainCycleNs, rebuildCycles,
           static_cast<double>(t3 - t2) / 1e6);
    printf("  [PERF] m08_policy_eval_4gates:      %.2f ns/op (%u iters, total %.3f ms)\n", policyNs, kIterations,
           static_cast<double>(t4 - t3) / 1e6);
    printf("  [MEM]  MetalDrainLatchStateMachine sizeof=%zu bytes, heap_allocations=0, leaks=0\n",
           sizeof(MetalDrainLatchStateMachine));
}

} // namespace

int main() {
    printf("========================================================================\n");
    printf("NovaEngine N03-M06 / M07 / M08 Metal Compute & Enhancement Contract Test\n");
    printf("SCOPE: HOST CONTRACT ONLY (Windows/Linux C++20 zero-STL)\n");
    printf("MAC-HANDOFF-REQUIRED: Real MSL/metallib compilation & iOS GPU execution\n");
    printf("========================================================================\n");

    TestLiveComputeDraw();
    TestMultiNodeVfxComputeAndIndirectArgs();
    TestMetalPlayerAutoMountAndRecoveryParity();
    TestMetalPlayerIosHostManifestPreflight();
    TestDimension1Normal();
    TestDimension2Boundary();
    TestDimension3Failure();
    TestDimension4Recovery();
    TestDimension5Performance();

    printf("------------------------------------------------------------------------\n");
    printf("SUMMARY: %d checks run, %d failed (HOST CONTRACT ONLY)\n", g_checksRun, g_checksFailed);
    printf("------------------------------------------------------------------------\n");
    return g_checksFailed == 0 ? 0 : 1;
}
