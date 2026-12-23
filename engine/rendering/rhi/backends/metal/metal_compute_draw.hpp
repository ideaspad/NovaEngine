#pragma once

#include "metal_compute_contract.hpp"

namespace nova::rhi::metal {

// A single 1D dispatch writing an instance stream and a 20-byte indexed argument.
// The program ABI is checked again against the offline NVSH binding table in the shell.
inline constexpr u32 kInstanceStride = 32;
inline constexpr u32 kGroupSize = 64;
inline constexpr u32 kParameterBytes = 80;
inline constexpr u32 kIndexCount = 6;
inline constexpr u32 kIndirectBytes = sizeof(MetalDrawIndexedIndirectArgs);
static_assert(kIndirectBytes == 20);

struct ComputeDraw {
    BufferHandle instances{};
    BufferHandle arguments{};
    TextureViewHandle color{};
    u32 count = 0;
    bool indirect = false;
    Span<const u8> constants{};
};

[[nodiscard]] inline CapabilityState ComputeDrawCaps(const DeviceProbe& probe, bool indirect) noexcept {
    BackendImplementationCaps backend{};
    EnginePolicy policy{};
    backend.implementedFeatures = backend.implementedFeatures | Feature::Compute | Feature::StorageBuffer;
    policy.allowedFeatures = backend.implementedFeatures;
    backend.supportsCompute = policy.allowCompute = true;
    backend.supportsStorageBuffer = policy.allowStorageBuffer = true;
    // Single indexed only. No multi-draw, argument buffers or general async readback.
    backend.supportsDrawIndexedIndirect = policy.allowDrawIndexedIndirect = indirect;
    return NegotiateCapabilities(probe, backend, policy);
}

[[nodiscard]] inline ComputeContractError CheckDraw(const CapabilityState& caps, u32 epoch, const ComputeDraw& draw,
                                                   const NormalizedBufferDesc& instances,
                                                   const NormalizedBufferDesc& arguments, u32 maxPsoThreads,
                                                   u32 staticBytes, u32& groups, u32 dynamicBytes = 0u) noexcept {
    groups = 0;
    if (!caps.ready || !caps.effectiveCompute || !caps.effectiveStorageBuffer) {
        return ComputeContractError::MissingComputeFeature;
    }
    if (caps.probe.maxThreadgroupMemoryLength.origin != ValueOrigin::LiveQueried ||
        caps.probe.maxThreadgroupMemoryLength.value == 0u) {
        return ComputeContractError::MissingComputeFeature;
    }
    if (draw.indirect && !caps.effectiveDrawIndexedIndirect) {
        return ComputeContractError::SingleIndirectNotSupported;
    }
    if (!draw.count || !draw.color.IsValid() || draw.color.DeviceEpoch() != epoch ||
        draw.instances == draw.arguments || draw.constants.Size() != kParameterBytes || !draw.constants.Data()) {
        return ComputeContractError::InvalidBindingTable;
    }
    if (draw.indirect && !HasUsage(arguments.usage, BufferUsage::Indirect)) {
        return ComputeContractError::InvalidBufferUsage;
    }
    // The kernel receives itemCount in word 0. Do not allow the tail predicate to
    // differ from the byte-range preflight, even for the final partial group.
    u32 params[kParameterBytes / sizeof(u32)]{};
    memcpy(params, draw.constants.Data(), sizeof(params));
    const u32 first = params[11], capacity = params[12], pointLife = params[13], keepTail = params[16];
    const u64 end = u64(first) + params[2] + (keepTail && pointLife ? pointLife - 1u : 0u);
    if (params[0] != draw.count || draw.count > 4096u || !params[2] || !params[3] || params[1] > end ||
        ((first || capacity) && end > 4096u) ||
        (capacity && (capacity < 2u || capacity > 256u || draw.count != capacity - 1u ||
                      !pointLife || pointLife > 4096u || keepTail > 1u)) ||
        (!capacity && (pointLife || keepTail || (first && draw.count != 1u)))) {
        return ComputeContractError::BufferRangeOutOfBounds;
    }
    const auto& negotiated = caps.effectiveCaps.limits;
    const bool apple4Plus = static_cast<u8>(caps.probe.highestAppleFamily) >= static_cast<u8>(AppleGpuFamily::Apple4);
    MetalComputeLimits limits = apple4Plus ? MakeApple4PlusComputeLimits(caps.effectiveDrawIndexedIndirect)
                                           : MakeApple3ComputeLimits(caps.effectiveDrawIndexedIndirect);
    limits.maxStorageBufferBindingSize = negotiated.maxStorageBufferBindingSize;
    limits.maxThreadsPerThreadgroupX = MinU32(limits.maxThreadsPerThreadgroupX, negotiated.maxComputeWorkgroupSizeX);
    limits.maxTotalThreadsPerThreadgroup =
        MinU32(limits.maxTotalThreadsPerThreadgroup, negotiated.maxComputeWorkgroupSizeX);
    limits.maxThreadgroupMemoryBytes =
        MinU32(limits.maxThreadgroupMemoryBytes, caps.probe.maxThreadgroupMemoryLength.value);
    limits.minStorageBufferOffsetAlignment = negotiated.minStorageBufferOffsetAlignment;
    const MetalBindingRemap slots[] = {{0, 0, 0, 1, 0}, {0, 1, 0, 1, 1}, {0, 2, 0, 1, 2}};
    MetalComputePipelineDesc pipeline{};
    pipeline.pipelineId = 1;
    pipeline.deviceEpoch = epoch;
    pipeline.threadgroupSizeX = kGroupSize;
    pipeline.threadgroupMemoryBytes = staticBytes;
    pipeline.pipelineMaxThreadsPerThreadgroup = maxPsoThreads;
    // Slot 2 is an inline Metal constant block, checked above.
    pipeline.requiredBufferSlotMask = pipeline.writableBufferSlotMask = 3;
    pipeline.mapping = {slots, 3};
    const MetalComputeBufferBinding outputs[] = {
        {0, draw.instances, instances.usage, 0, u64(draw.count) * kInstanceStride, instances.size,
         kInstanceStride, kInstanceStride, true},
        {1, draw.arguments, arguments.usage, 0, kIndirectBytes, arguments.size, kIndirectBytes, kIndirectBytes, true}};
    MetalComputeDispatchDesc dispatch{};
    dispatch.deviceEpoch = epoch;
    dispatch.useItemCount1D = true;
    dispatch.dynamicThreadgroupMemoryBytes = dynamicBytes;
    // Trail lanes share one point ring and stride over the preflighted instance
    // range. Extra groups would duplicate stores and race on the indirect args.
    dispatch.itemCount = capacity ? kGroupSize : draw.count;
    dispatch.bufferBindings = {outputs, 2};
    const auto checked = ValidateComputeDispatch(pipeline, dispatch, limits, epoch);
    groups = checked.effectiveGroupsX;
    return checked.error;
}

} // namespace nova::rhi::metal
