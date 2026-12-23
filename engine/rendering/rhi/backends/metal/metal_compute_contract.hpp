#pragma once

#include <stddef.h>
#include <stdint.h>
#include <string.h>
#include <type_traits>

#include "device/handles.hpp"
#include "device/rhi_types.hpp"
#include "metal_contract.hpp"
#include "sequence/fixed_array.hpp"
#include "sequence/span.hpp"
#include "sync/resource_state.hpp"

namespace nova::rhi::metal {

// Host-executable Metal Compute (N03-M06), P19 Compaction / Indirect / Drain-Latch (N03-M07)
// contract and state machine. Strictly decoupled from Objective-C++ metal_device.mm so it
// validates on Windows/Linux hosts while real MSL/GPU execution stays Mac-handoff gated.

inline constexpr u32 kMetalMaxComputeBufferSlots = 31u;
inline constexpr u32 kMetalMaxComputeTextureSlots = 31u;
inline constexpr u32 kMetalMaxComputeSamplerSlots = 16u;
inline constexpr u32 kMetalMaxComputeBindings = 64u;
inline constexpr u32 kMetalIndirectArgsAlignment = 4u;
inline constexpr u32 kMetalThreadgroupMemoryAlignment = 16u;
inline constexpr u32 kMetalMaxVfxComputeNodes = 16u;
inline constexpr u32 kMetalDrainMaxGroups = 8u;
inline constexpr u32 kMetalDrainMaxRingCapacity = 8u;

enum class ComputeContractError : u16 {
    Ok = 0,
    InvalidStage,
    InvalidBindingTable,
    UnorderedOrDuplicateBinding,
    BindingSlotOutOfRange,
    MissingComputeFeature,
    MissingStorageBufferFeature,
    InvalidThreadgroupDimensions,
    ThreadgroupInvocationsExceeded,
    ThreadgroupMemoryExceeded,
    ThreadgroupMemoryUnaligned,
    DispatchGroupCountExceeded,
    InsideRenderPass,
    OutsideRenderPass,
    InvalidPipeline,
    InvalidHandle,
    MissingRequiredBinding,
    ReadOnlyBindingWriteViolation,
    InvalidBufferUsage,
    BufferOffsetUnaligned,
    BufferRangeOutOfBounds,
    BufferRangeExceedsLimit,
    StrideMismatch,
    MissingPriorBarrier,
    MissingComputeToVertexBarrier,
    MissingComputeToIndirectBarrier,
    ResourceHazard,
    MultiIndirectNotSupported,
    SingleIndirectNotSupported,
    IndirectArgsInvalid,
    IndirectArgsOverlap,
    IndirectBufferTooSmall,
    IndirectOffsetUnaligned,
    DirectDrawInvalid,
    StaleDeviceEpoch,
    StalePlayGeneration,
    BirthSequenceOverflow,
    InvalidCompactionInput,
    CompletionFault,
    RingFull,
    DuplicateReceipt,
    Canceled,
    DeviceLost,
};

[[nodiscard]] inline const char* ComputeContractErrorName(ComputeContractError error) noexcept {
    switch (error) {
        case ComputeContractError::Ok: return "Ok";
        case ComputeContractError::InvalidStage: return "InvalidStage";
        case ComputeContractError::InvalidBindingTable: return "InvalidBindingTable";
        case ComputeContractError::UnorderedOrDuplicateBinding: return "UnorderedOrDuplicateBinding";
        case ComputeContractError::BindingSlotOutOfRange: return "BindingSlotOutOfRange";
        case ComputeContractError::MissingComputeFeature: return "MissingComputeFeature";
        case ComputeContractError::MissingStorageBufferFeature: return "MissingStorageBufferFeature";
        case ComputeContractError::InvalidThreadgroupDimensions: return "InvalidThreadgroupDimensions";
        case ComputeContractError::ThreadgroupInvocationsExceeded: return "ThreadgroupInvocationsExceeded";
        case ComputeContractError::ThreadgroupMemoryExceeded: return "ThreadgroupMemoryExceeded";
        case ComputeContractError::ThreadgroupMemoryUnaligned: return "ThreadgroupMemoryUnaligned";
        case ComputeContractError::DispatchGroupCountExceeded: return "DispatchGroupCountExceeded";
        case ComputeContractError::InsideRenderPass: return "InsideRenderPass";
        case ComputeContractError::OutsideRenderPass: return "OutsideRenderPass";
        case ComputeContractError::InvalidPipeline: return "InvalidPipeline";
        case ComputeContractError::InvalidHandle: return "InvalidHandle";
        case ComputeContractError::MissingRequiredBinding: return "MissingRequiredBinding";
        case ComputeContractError::ReadOnlyBindingWriteViolation: return "ReadOnlyBindingWriteViolation";
        case ComputeContractError::InvalidBufferUsage: return "InvalidBufferUsage";
        case ComputeContractError::BufferOffsetUnaligned: return "BufferOffsetUnaligned";
        case ComputeContractError::BufferRangeOutOfBounds: return "BufferRangeOutOfBounds";
        case ComputeContractError::BufferRangeExceedsLimit: return "BufferRangeExceedsLimit";
        case ComputeContractError::StrideMismatch: return "StrideMismatch";
        case ComputeContractError::MissingPriorBarrier: return "MissingPriorBarrier";
        case ComputeContractError::MissingComputeToVertexBarrier: return "MissingComputeToVertexBarrier";
        case ComputeContractError::MissingComputeToIndirectBarrier: return "MissingComputeToIndirectBarrier";
        case ComputeContractError::ResourceHazard: return "ResourceHazard";
        case ComputeContractError::MultiIndirectNotSupported: return "MultiIndirectNotSupported";
        case ComputeContractError::SingleIndirectNotSupported: return "SingleIndirectNotSupported";
        case ComputeContractError::IndirectArgsInvalid: return "IndirectArgsInvalid";
        case ComputeContractError::IndirectArgsOverlap: return "IndirectArgsOverlap";
        case ComputeContractError::IndirectBufferTooSmall: return "IndirectBufferTooSmall";
        case ComputeContractError::IndirectOffsetUnaligned: return "IndirectOffsetUnaligned";
        case ComputeContractError::DirectDrawInvalid: return "DirectDrawInvalid";
        case ComputeContractError::StaleDeviceEpoch: return "StaleDeviceEpoch";
        case ComputeContractError::StalePlayGeneration: return "StalePlayGeneration";
        case ComputeContractError::BirthSequenceOverflow: return "BirthSequenceOverflow";
        case ComputeContractError::InvalidCompactionInput: return "InvalidCompactionInput";
        case ComputeContractError::CompletionFault: return "CompletionFault";
        case ComputeContractError::RingFull: return "RingFull";
        case ComputeContractError::DuplicateReceipt: return "DuplicateReceipt";
        case ComputeContractError::Canceled: return "Canceled";
        case ComputeContractError::DeviceLost: return "DeviceLost";
    }
    return "Unknown";
}

[[nodiscard]] constexpr bool IsPowerOfTwoAlignment(u32 value) noexcept {
    return value != 0u && (value & (value - 1u)) == 0u;
}

[[nodiscard]] constexpr bool IsRangeWithinBuffer(u64 offsetBytes, u64 rangeBytes, u64 totalBytes) noexcept {
    if (offsetBytes > totalBytes) {
        return false;
    }
    return rangeBytes <= (totalBytes - offsetBytes);
}

[[nodiscard]] constexpr u32 ComputeThreadgroupGrid1D(u32 itemCount, u32 workgroupSizeX) noexcept {
    if (itemCount == 0u || workgroupSizeX == 0u) {
        return 0u;
    }
    return ((itemCount - 1u) / workgroupSizeX) + 1u;
}

[[nodiscard]] constexpr u32 ComputeTailActiveLanes(u32 itemCount, u32 workgroupSizeX) noexcept {
    if (itemCount == 0u || workgroupSizeX == 0u) {
        return 0u;
    }
    const u32 rem = itemCount % workgroupSizeX;
    return rem == 0u ? workgroupSizeX : rem;
}

// Effective Metal compute limits for one device generation (device query intersected with
// backend implementation caps and engine policy).
struct MetalComputeLimits {
    bool supportsCompute = false;
    bool supportsStorageBuffers = false;
    bool supportsDirectInstancedDraw = false;
    // RFC-0018 §4: Single indirect draw is probed independently and NEVER implies multi-indirect.
    bool supportsSingleDrawIndexedIndirect = false;
    bool supportsMultiDrawIndirect = false;
    bool supportsAsyncDrainSummary = false;

    u32 maxThreadsPerThreadgroupX = 512u;
    u32 maxThreadsPerThreadgroupY = 512u;
    u32 maxThreadsPerThreadgroupZ = 64u;
    u32 maxTotalThreadsPerThreadgroup = 512u;
    u32 maxThreadgroupMemoryBytes = 16384u;
    u32 maxDispatchThreadgroupsX = 65535u;
    u32 maxDispatchThreadgroupsY = 65535u;
    u32 maxDispatchThreadgroupsZ = 65535u;

    u32 maxBufferBindings = kMetalMaxComputeBufferSlots;
    // Conservative default aligned with rhi::kDefaultMaxSampledTexturesPerStage (8) & N03-M05 (#37);
    // Apple3+ hardware supports up to kMetalMaxComputeTextureSlots (31) when explicitly enabled.
    u32 maxTextureBindings = kDefaultMaxSampledTexturesPerStage;
    u32 maxSamplerBindings = kMetalMaxComputeSamplerSlots;
    u32 maxBindGroups = kDefaultMaxBindGroups;
    u32 maxBindingsPerBindGroup = kDefaultMaxBindingsPerBindGroup;
    u64 maxStorageBufferBindingSize = UINT64_C(256) * 1024u * 1024u;
    u32 minStorageBufferOffsetAlignment = 16u;
};

[[nodiscard]] constexpr MetalComputeLimits MakeApple3ComputeLimits(bool enableSingleIndirect = false) noexcept {
    MetalComputeLimits limits{};
    limits.supportsCompute = true;
    limits.supportsStorageBuffers = true;
    limits.supportsDirectInstancedDraw = true;
    limits.supportsSingleDrawIndexedIndirect = enableSingleIndirect;
    limits.supportsMultiDrawIndirect = false;
    limits.supportsAsyncDrainSummary = true;
    limits.maxThreadsPerThreadgroupX = 512u;
    limits.maxThreadsPerThreadgroupY = 512u;
    limits.maxThreadsPerThreadgroupZ = 64u;
    limits.maxTotalThreadsPerThreadgroup = 512u;
    limits.maxThreadgroupMemoryBytes = 16384u;
    return limits;
}

[[nodiscard]] constexpr MetalComputeLimits MakeApple4PlusComputeLimits(bool enableSingleIndirect = false) noexcept {
    MetalComputeLimits limits = MakeApple3ComputeLimits(enableSingleIndirect);
    limits.maxThreadsPerThreadgroupX = 1024u;
    limits.maxThreadsPerThreadgroupY = 1024u;
    limits.maxThreadsPerThreadgroupZ = 64u;
    limits.maxTotalThreadsPerThreadgroup = 1024u;
    limits.maxThreadgroupMemoryBytes = 32768u;
    return limits;
}

// Validates compute stage Metal binding remaps (N03-M05/M06).
// Mirrors RFC-0014 §6.1 & metal_bundle.py: compute buffer slots start at 0 (vertex starts at 2),
// texture and sampler slots start at 0, strictly ordered by (group, binding) with element == 0.
[[nodiscard]] inline ComputeContractError ValidateComputeMapping(ShaderStage stage,
                                                                 Span<const MetalBindingRemap> mapping,
                                                                 const MetalComputeLimits& limits) noexcept {
    if (stage != ShaderStage::Compute) {
        return ComputeContractError::InvalidStage;
    }
    if ((mapping.Size() > 0u && mapping.Data() == nullptr) || mapping.Size() > kMetalMaxComputeBindings) {
        return ComputeContractError::InvalidBindingTable;
    }
    const u32 maxBuffers =
        limits.maxBufferBindings < kMetalMaxComputeBufferSlots ? limits.maxBufferBindings : kMetalMaxComputeBufferSlots;
    const u32 maxTextures = limits.maxTextureBindings < kMetalMaxComputeTextureSlots ? limits.maxTextureBindings
                                                                                     : kMetalMaxComputeTextureSlots;
    const u32 maxSamplers = limits.maxSamplerBindings < kMetalMaxComputeSamplerSlots ? limits.maxSamplerBindings
                                                                                     : kMetalMaxComputeSamplerSlots;
    u32 next[4] = {0u, 0u, 0u, 0u};
    const u32 end[4] = {0u, maxBuffers, maxTextures, maxSamplers};

    for (usize i = 0u; i < mapping.Size(); ++i) {
        const MetalBindingRemap& slot = mapping.Data()[i];
        if (slot.group >= limits.maxBindGroups || slot.binding >= limits.maxBindingsPerBindGroup || slot.kind < 1u ||
            slot.kind > 3u || slot.element != 0u) {
            return ComputeContractError::InvalidBindingTable;
        }
        if (slot.index >= end[slot.kind] || slot.index != next[slot.kind]) {
            return ComputeContractError::BindingSlotOutOfRange;
        }
        ++next[slot.kind];
        if (i > 0u) {
            const MetalBindingRemap& prev = mapping.Data()[i - 1u];
            if (prev.group > slot.group || (prev.group == slot.group && prev.binding >= slot.binding)) {
                return ComputeContractError::UnorderedOrDuplicateBinding;
            }
        }
    }
    return ComputeContractError::Ok;
}

struct MetalComputePipelineDesc {
    u64 pipelineId = 0u;
    u32 deviceEpoch = 0u;
    ShaderStage stage = ShaderStage::Compute;
    u32 threadgroupSizeX = 64u;
    u32 threadgroupSizeY = 1u;
    u32 threadgroupSizeZ = 1u;
    u32 threadgroupMemoryBytes = 0u;
    // Pipeline-specific threadgroup cap (MTLComputePipelineState.maxTotalThreadsPerThreadgroup).
    u32 pipelineMaxThreadsPerThreadgroup = 512u;
    // Bitmask of Metal buffer indices [0..30] declared writable by the kernel.
    u32 writableBufferSlotMask = 0u;
    // Bitmask of Metal buffer indices [0..30] required to be bound at dispatch time.
    u32 requiredBufferSlotMask = 0u;
    Span<const MetalBindingRemap> mapping{};
};

[[nodiscard]] inline ComputeContractError ValidateComputePipeline(const MetalComputePipelineDesc& desc,
                                                                  const MetalComputeLimits& limits,
                                                                  u32 activeDeviceEpoch) noexcept {
    if (!limits.supportsCompute) {
        return ComputeContractError::MissingComputeFeature;
    }
    if (desc.deviceEpoch == 0u || activeDeviceEpoch == 0u || desc.deviceEpoch != activeDeviceEpoch) {
        return ComputeContractError::StaleDeviceEpoch;
    }
    if (desc.pipelineId == 0u) {
        return ComputeContractError::InvalidPipeline;
    }
    if (desc.writableBufferSlotMask != 0u && !limits.supportsStorageBuffers) {
        return ComputeContractError::MissingStorageBufferFeature;
    }
    const ComputeContractError mapErr = ValidateComputeMapping(desc.stage, desc.mapping, limits);
    if (mapErr != ComputeContractError::Ok) {
        return mapErr;
    }
    if (desc.threadgroupSizeX == 0u || desc.threadgroupSizeY == 0u || desc.threadgroupSizeZ == 0u ||
        desc.threadgroupSizeX > limits.maxThreadsPerThreadgroupX ||
        desc.threadgroupSizeY > limits.maxThreadsPerThreadgroupY ||
        desc.threadgroupSizeZ > limits.maxThreadsPerThreadgroupZ) {
        return ComputeContractError::InvalidThreadgroupDimensions;
    }
    const u64 xy = static_cast<u64>(desc.threadgroupSizeX) * static_cast<u64>(desc.threadgroupSizeY);
    if (xy > UINT32_MAX) {
        return ComputeContractError::ThreadgroupInvocationsExceeded;
    }
    const u64 totalInvocations = xy * static_cast<u64>(desc.threadgroupSizeZ);
    const u32 effectiveMaxThreads = desc.pipelineMaxThreadsPerThreadgroup == 0u
                                        ? 0u
                                        : (desc.pipelineMaxThreadsPerThreadgroup < limits.maxTotalThreadsPerThreadgroup
                                               ? desc.pipelineMaxThreadsPerThreadgroup
                                               : limits.maxTotalThreadsPerThreadgroup);
    if (effectiveMaxThreads == 0u || totalInvocations > static_cast<u64>(effectiveMaxThreads)) {
        return ComputeContractError::ThreadgroupInvocationsExceeded;
    }
    if (desc.threadgroupMemoryBytes > limits.maxThreadgroupMemoryBytes) {
        return ComputeContractError::ThreadgroupMemoryExceeded;
    }
    // Every declared buffer slot in writableBufferSlotMask / requiredBufferSlotMask must exist in mapping.
    u32 mappedBufferMask = 0u;
    for (usize i = 0u; i < desc.mapping.Size(); ++i) {
        const MetalBindingRemap& slot = desc.mapping.Data()[i];
        if (slot.kind == 1u && slot.index < kMetalMaxComputeBufferSlots) {
            mappedBufferMask |= (u32(1u) << slot.index);
        }
    }
    if ((desc.writableBufferSlotMask & ~mappedBufferMask) != 0u ||
        (desc.requiredBufferSlotMask & ~mappedBufferMask) != 0u) {
        return ComputeContractError::BindingSlotOutOfRange;
    }
    return ComputeContractError::Ok;
}

struct MetalComputeBufferBinding {
    u32 bufferSlot = 0u;
    BufferHandle handle{};
    BufferUsage usage = BufferUsage::None;
    u64 offsetBytes = 0u;
    u64 rangeBytes = 0u;
    u64 bufferTotalBytes = 0u;
    u32 elementStrideBytes = 0u;
    u32 expectedStrideBytes = 0u;
    bool shaderWrites = false;
};

struct MetalComputeDispatchDesc {
    u32 deviceEpoch = 0u;
    bool insideRenderPass = false;
    bool useItemCount1D = false;
    u32 itemCount = 0u;
    u32 threadgroupsX = 0u;
    u32 threadgroupsY = 1u;
    u32 threadgroupsZ = 1u;
    // Dynamic threadgroup memory bound via setThreadgroupMemoryLength:atIndex: (16-byte aligned).
    // Combined static + dynamic threadgroup memory MUST fit within limits.maxThreadgroupMemoryBytes.
    u32 dynamicThreadgroupMemoryBytes = 0u;
    bool hasRequiredPriorBarrier = true;
    Span<const MetalComputeBufferBinding> bufferBindings{};
};

struct MetalComputeDispatchValidation {
    ComputeContractError error = ComputeContractError::Ok;
    bool isNoOp = false;
    u32 effectiveGroupsX = 0u;
    u32 effectiveGroupsY = 0u;
    u32 effectiveGroupsZ = 0u;
    u32 tailActiveLanes = 0u;
    u32 failingBindingIndex = kInvalidIndex32;
};

[[nodiscard]] inline MetalComputeDispatchValidation ValidateComputeDispatch(
    const MetalComputePipelineDesc& pipeline, const MetalComputeDispatchDesc& desc, const MetalComputeLimits& limits,
    u32 activeDeviceEpoch) noexcept {
    MetalComputeDispatchValidation result{};
    const ComputeContractError psoErr = ValidateComputePipeline(pipeline, limits, activeDeviceEpoch);
    if (psoErr != ComputeContractError::Ok) {
        result.error = psoErr;
        return result;
    }
    if (desc.deviceEpoch == 0u || desc.deviceEpoch != activeDeviceEpoch) {
        result.error = ComputeContractError::StaleDeviceEpoch;
        return result;
    }
    if (desc.insideRenderPass) {
        result.error = ComputeContractError::InsideRenderPass;
        return result;
    }
    if (!desc.hasRequiredPriorBarrier) {
        result.error = ComputeContractError::MissingPriorBarrier;
        return result;
    }
    if (desc.dynamicThreadgroupMemoryBytes != 0u &&
        (desc.dynamicThreadgroupMemoryBytes % kMetalThreadgroupMemoryAlignment) != 0u) {
        result.error = ComputeContractError::ThreadgroupMemoryUnaligned;
        return result;
    }
    const u64 totalThreadgroupMemory =
        static_cast<u64>(pipeline.threadgroupMemoryBytes) + static_cast<u64>(desc.dynamicThreadgroupMemoryBytes);
    if (totalThreadgroupMemory > static_cast<u64>(limits.maxThreadgroupMemoryBytes)) {
        result.error = ComputeContractError::ThreadgroupMemoryExceeded;
        return result;
    }
    if (desc.bufferBindings.Size() > 0u && desc.bufferBindings.Data() == nullptr) {
        result.error = ComputeContractError::InvalidBindingTable;
        return result;
    }

    const u32 alignment = IsPowerOfTwoAlignment(limits.minStorageBufferOffsetAlignment)
                              ? limits.minStorageBufferOffsetAlignment
                              : 16u;

    u32 boundMask = 0u;
    u32 boundWriteMask = 0u;
    for (usize i = 0u; i < desc.bufferBindings.Size(); ++i) {
        const MetalComputeBufferBinding& b = desc.bufferBindings.Data()[i];
        if (b.bufferSlot >= limits.maxBufferBindings || b.bufferSlot >= kMetalMaxComputeBufferSlots) {
            result.error = ComputeContractError::BindingSlotOutOfRange;
            result.failingBindingIndex = static_cast<u32>(i);
            return result;
        }
        const u32 slotBit = u32(1u) << b.bufferSlot;
        if ((boundMask & slotBit) != 0u) {
            result.error = ComputeContractError::UnorderedOrDuplicateBinding;
            result.failingBindingIndex = static_cast<u32>(i);
            return result;
        }
        if (!b.handle.IsValid()) {
            result.error = ComputeContractError::InvalidHandle;
            result.failingBindingIndex = static_cast<u32>(i);
            return result;
        }
        if (b.handle.DeviceEpoch() != activeDeviceEpoch) {
            result.error = ComputeContractError::StaleDeviceEpoch;
            result.failingBindingIndex = static_cast<u32>(i);
            return result;
        }
        if (b.shaderWrites) {
            if ((pipeline.writableBufferSlotMask & slotBit) == 0u) {
                result.error = ComputeContractError::ReadOnlyBindingWriteViolation;
                result.failingBindingIndex = static_cast<u32>(i);
                return result;
            }
            if (!HasUsage(b.usage, BufferUsage::Storage)) {
                result.error = ComputeContractError::InvalidBufferUsage;
                result.failingBindingIndex = static_cast<u32>(i);
                return result;
            }
            boundWriteMask |= slotBit;
        } else {
            if (!HasUsage(b.usage, BufferUsage::Storage) && !HasUsage(b.usage, BufferUsage::Uniform)) {
                result.error = ComputeContractError::InvalidBufferUsage;
                result.failingBindingIndex = static_cast<u32>(i);
                return result;
            }
        }
        if ((b.offsetBytes % static_cast<u64>(alignment)) != 0u) {
            result.error = ComputeContractError::BufferOffsetUnaligned;
            result.failingBindingIndex = static_cast<u32>(i);
            return result;
        }
        if (b.rangeBytes == 0u || !IsRangeWithinBuffer(b.offsetBytes, b.rangeBytes, b.bufferTotalBytes)) {
            result.error = ComputeContractError::BufferRangeOutOfBounds;
            result.failingBindingIndex = static_cast<u32>(i);
            return result;
        }
        if (b.rangeBytes > limits.maxStorageBufferBindingSize) {
            result.error = ComputeContractError::BufferRangeExceedsLimit;
            result.failingBindingIndex = static_cast<u32>(i);
            return result;
        }
        if (b.expectedStrideBytes != 0u && b.elementStrideBytes != b.expectedStrideBytes) {
            result.error = ComputeContractError::StrideMismatch;
            result.failingBindingIndex = static_cast<u32>(i);
            return result;
        }
        boundMask |= slotBit;
    }

    if ((pipeline.requiredBufferSlotMask & ~boundMask) != 0u) {
        result.error = ComputeContractError::MissingRequiredBinding;
        return result;
    }
    if ((pipeline.writableBufferSlotMask & ~boundWriteMask) != 0u) {
        result.error = ComputeContractError::ReadOnlyBindingWriteViolation;
        return result;
    }

    u32 gx = desc.threadgroupsX;
    u32 gy = desc.threadgroupsY;
    u32 gz = desc.threadgroupsZ;
    if (desc.useItemCount1D) {
        if (desc.itemCount == 0u) {
            result.error = ComputeContractError::Ok;
            result.isNoOp = true;
            return result;
        }
        gx = ComputeThreadgroupGrid1D(desc.itemCount, pipeline.threadgroupSizeX);
        gy = 1u;
        gz = 1u;
        result.tailActiveLanes = ComputeTailActiveLanes(desc.itemCount, pipeline.threadgroupSizeX);
    } else if (gx == 0u || gy == 0u || gz == 0u) {
        result.error = ComputeContractError::Ok;
        result.isNoOp = true;
        return result;
    }

    if (gx > limits.maxDispatchThreadgroupsX || gy > limits.maxDispatchThreadgroupsY ||
        gz > limits.maxDispatchThreadgroupsZ) {
        result.error = ComputeContractError::DispatchGroupCountExceeded;
        return result;
    }
    result.effectiveGroupsX = gx;
    result.effectiveGroupsY = gy;
    result.effectiveGroupsZ = gz;
    result.error = ComputeContractError::Ok;
    return result;
}

// Host reference simulation of a 1D Metal compute dispatch with leading and trailing guard
// sentinels (A5: 65 items / wg64 -> 2 threadgroups, 128 launched threads, tail writes only index 64).
struct SentinelDispatchReport {
    ComputeContractError error = ComputeContractError::Ok;
    u32 groupsLaunched = 0u;
    u32 totalThreadsLaunched = 0u;
    u32 elementsWritten = 0u;
    u32 tailActiveLanes = 0u;
    bool sentinelsIntact = false;
};

[[nodiscard]] inline SentinelDispatchReport ExecuteSentinelCompute1D(Span<u32> storage, u32 leadingGuards,
                                                                     u32 activeItems, u32 trailingGuards,
                                                                     u32 workgroupSizeX, u32 sentinelPattern,
                                                                     u32 writeBias) noexcept {
    SentinelDispatchReport report{};
    if (workgroupSizeX == 0u || storage.Data() == nullptr) {
        report.error = ComputeContractError::InvalidThreadgroupDimensions;
        return report;
    }
    const u64 requiredSlots =
        static_cast<u64>(leadingGuards) + static_cast<u64>(activeItems) + static_cast<u64>(trailingGuards);
    if (requiredSlots > static_cast<u64>(storage.Size())) {
        report.error = ComputeContractError::BufferRangeOutOfBounds;
        return report;
    }

    for (u32 i = 0u; i < leadingGuards; ++i) {
        storage.Data()[i] = sentinelPattern;
    }
    for (u32 i = 0u; i < activeItems; ++i) {
        storage.Data()[leadingGuards + i] = 0u;
    }
    for (u32 i = 0u; i < trailingGuards; ++i) {
        storage.Data()[leadingGuards + activeItems + i] = sentinelPattern;
    }

    const u32 groups = ComputeThreadgroupGrid1D(activeItems, workgroupSizeX);
    report.groupsLaunched = groups;
    report.totalThreadsLaunched = groups * workgroupSizeX;
    report.tailActiveLanes = ComputeTailActiveLanes(activeItems, workgroupSizeX);

    for (u32 groupIdx = 0u; groupIdx < groups; ++groupIdx) {
        for (u32 localId = 0u; localId < workgroupSizeX; ++localId) {
            const u32 gid = groupIdx * workgroupSizeX + localId;
            if (gid < activeItems) {
                storage.Data()[leadingGuards + gid] = writeBias + gid * 3u + 1u;
                ++report.elementsWritten;
            }
        }
    }

    bool intact = true;
    for (u32 i = 0u; i < leadingGuards; ++i) {
        if (storage.Data()[i] != sentinelPattern) {
            intact = false;
        }
    }
    for (u32 i = 0u; i < trailingGuards; ++i) {
        if (storage.Data()[leadingGuards + activeItems + i] != sentinelPattern) {
            intact = false;
        }
    }
    report.sentinelsIntact = intact;
    return report;
}

// -----------------------------------------------------------------------------
// N03-M06 / N03-M07: Direct Instanced Draw vs Single Indexed Indirect Draw
// -----------------------------------------------------------------------------

// Exact 20-byte layout matching MTLDrawIndexedPrimitivesIndirectArguments and particle-compute.md §5.
struct MetalDrawIndexedIndirectArgs {
    u32 indexCount = 0u;
    u32 instanceCount = 0u;
    u32 indexStart = 0u;
    i32 baseVertex = 0;
    u32 baseInstance = 0u;
};

static_assert(sizeof(MetalDrawIndexedIndirectArgs) == 20u,
              "MetalDrawIndexedIndirectArgs must match 20-byte MTLDrawIndexedPrimitivesIndirectArguments");
static_assert(alignof(MetalDrawIndexedIndirectArgs) == 4u, "MetalDrawIndexedIndirectArgs must be 4-byte aligned");
static_assert(std::is_trivially_copyable_v<MetalDrawIndexedIndirectArgs>,
              "MetalDrawIndexedIndirectArgs must be trivially copyable");

enum class MetalComputeDrawMode : u8 {
    None = 0u,
    DirectInstanced = 1u,
    SingleIndexedIndirect = 2u,
};

struct MetalDirectInstancedDrawDesc {
    u32 deviceEpoch = 0u;
    bool insideRenderPass = true;
    u32 indexCountPerInstance = 6u;
    u32 instanceUpperBound = 0u;
    u32 gpuValidCount = 0u;
    u32 firstIndex = 0u;
    i32 baseVertex = 0;
    u32 firstInstance = 0u;
    BufferHandle stateBuffer{};
    BufferUsage stateBufferUsage = BufferUsage::Storage;
    u64 stateOffsetBytes = 0u;
    u64 stateRangeBytes = 0u;
    u64 stateBufferTotalBytes = 0u;
    bool hasComputeWriteToVertexReadBarrier = false;
};

struct MetalDrawValidationResult {
    ComputeContractError error = ComputeContractError::Ok;
    bool isNoOp = false;
    MetalComputeDrawMode selectedMode = MetalComputeDrawMode::None;
    u32 emptyInstanceVertexCost = 0u;
};

[[nodiscard]] inline MetalDrawValidationResult ValidateDirectInstancedDraw(const MetalDirectInstancedDrawDesc& desc,
                                                                           const MetalComputeLimits& limits,
                                                                           u32 activeDeviceEpoch) noexcept {
    MetalDrawValidationResult out{};
    if (!limits.supportsCompute || !limits.supportsDirectInstancedDraw) {
        out.error = ComputeContractError::MissingComputeFeature;
        return out;
    }
    if (desc.deviceEpoch == 0u || activeDeviceEpoch == 0u || desc.deviceEpoch != activeDeviceEpoch) {
        out.error = ComputeContractError::StaleDeviceEpoch;
        return out;
    }
    if (!desc.insideRenderPass) {
        out.error = ComputeContractError::OutsideRenderPass;
        return out;
    }
    if (desc.indexCountPerInstance == 0u) {
        out.error = ComputeContractError::DirectDrawInvalid;
        return out;
    }
    if (!desc.hasComputeWriteToVertexReadBarrier) {
        out.error = ComputeContractError::MissingComputeToVertexBarrier;
        return out;
    }
    if (!desc.stateBuffer.IsValid()) {
        out.error = ComputeContractError::InvalidHandle;
        return out;
    }
    if (desc.stateBuffer.DeviceEpoch() != activeDeviceEpoch) {
        out.error = ComputeContractError::StaleDeviceEpoch;
        return out;
    }
    if (!HasUsage(desc.stateBufferUsage, BufferUsage::Storage)) {
        out.error = ComputeContractError::InvalidBufferUsage;
        return out;
    }
    if (desc.stateRangeBytes == 0u ||
        !IsRangeWithinBuffer(desc.stateOffsetBytes, desc.stateRangeBytes, desc.stateBufferTotalBytes)) {
        out.error = ComputeContractError::BufferRangeOutOfBounds;
        return out;
    }
    if (desc.stateRangeBytes > limits.maxStorageBufferBindingSize) {
        out.error = ComputeContractError::BufferRangeExceedsLimit;
        return out;
    }
    if (desc.instanceUpperBound == 0u) {
        out.error = ComputeContractError::Ok;
        out.isNoOp = true;
        out.selectedMode = MetalComputeDrawMode::DirectInstanced;
        return out;
    }
    if (desc.gpuValidCount > desc.instanceUpperBound) {
        out.error = ComputeContractError::DirectDrawInvalid;
        return out;
    }
    out.error = ComputeContractError::Ok;
    out.selectedMode = MetalComputeDrawMode::DirectInstanced;
    out.emptyInstanceVertexCost = desc.instanceUpperBound - desc.gpuValidCount;
    return out;
}

[[nodiscard]] constexpr MetalDrawIndexedIndirectArgs BuildClampedSingleIndirectArgs(
    u32 indexCount, u32 requestedVisibleCount, u32 visibleCapacity, u32& outOverflowCount) noexcept {
    MetalDrawIndexedIndirectArgs args{};
    args.indexCount = indexCount;
    args.indexStart = 0u;
    args.baseVertex = 0;
    args.baseInstance = 0u;
    if (requestedVisibleCount > visibleCapacity) {
        outOverflowCount = requestedVisibleCount - visibleCapacity;
        args.instanceCount = visibleCapacity;
    } else {
        outOverflowCount = 0u;
        args.instanceCount = requestedVisibleCount;
    }
    return args;
}

// Writes the 20-byte single-indirect argument record, explicitly zeroing instanceCount when
// requestedVisibleCount == 0 so stale non-zero counts from previous frames can never survive.
inline void WriteSingleIndirectArgsBuffer(MetalDrawIndexedIndirectArgs& targetSlot, u32 indexCount,
                                          u32 requestedVisibleCount, u32 visibleCapacity,
                                          u32& outOverflowCount) noexcept {
    targetSlot = BuildClampedSingleIndirectArgs(indexCount, requestedVisibleCount, visibleCapacity, outOverflowCount);
}

struct MetalSingleIndirectDrawDesc {
    MetalDirectInstancedDrawDesc direct{};
    BufferHandle indirectBuffer{};
    BufferUsage indirectBufferUsage = BufferUsage::Indirect;
    u64 indirectOffsetBytes = 0u;
    u64 indirectBufferTotalBytes = 0u;
    // N03-M07 strictly allows ONLY single indirect draw (drawCount == 1).
    // Any drawCount > 1 MUST be rejected with MultiIndirectNotSupported.
    u32 drawCount = 1u;
    u32 visibleCapacity = 0u;
    MetalDrawIndexedIndirectArgs args{};
    bool hasComputeWriteToIndirectReadBarrier = false;
};

[[nodiscard]] inline MetalDrawValidationResult ValidateSingleIndirectDraw(const MetalSingleIndirectDrawDesc& desc,
                                                                          const MetalComputeLimits& limits,
                                                                          u32 activeDeviceEpoch) noexcept {
    MetalDrawValidationResult out{};
    if (desc.drawCount > 1u) {
        out.error = ComputeContractError::MultiIndirectNotSupported;
        return out;
    }
    if (!limits.supportsSingleDrawIndexedIndirect) {
        out.error = ComputeContractError::SingleIndirectNotSupported;
        return out;
    }
    const MetalDrawValidationResult directRes = ValidateDirectInstancedDraw(desc.direct, limits, activeDeviceEpoch);
    if (directRes.error != ComputeContractError::Ok) {
        return directRes;
    }
    if (!desc.hasComputeWriteToIndirectReadBarrier) {
        out.error = ComputeContractError::MissingComputeToIndirectBarrier;
        return out;
    }
    if (!desc.indirectBuffer.IsValid()) {
        out.error = ComputeContractError::InvalidHandle;
        return out;
    }
    if (desc.indirectBuffer.DeviceEpoch() != activeDeviceEpoch) {
        out.error = ComputeContractError::StaleDeviceEpoch;
        return out;
    }
    if (!HasUsage(desc.indirectBufferUsage, BufferUsage::Indirect)) {
        out.error = ComputeContractError::InvalidBufferUsage;
        return out;
    }
    if ((desc.indirectOffsetBytes % kMetalIndirectArgsAlignment) != 0u) {
        out.error = ComputeContractError::IndirectOffsetUnaligned;
        return out;
    }
    if (!IsRangeWithinBuffer(desc.indirectOffsetBytes, sizeof(MetalDrawIndexedIndirectArgs),
                             desc.indirectBufferTotalBytes)) {
        out.error = ComputeContractError::IndirectBufferTooSmall;
        return out;
    }
    if (desc.drawCount == 0u) {
        out.error = ComputeContractError::Ok;
        out.isNoOp = true;
        out.selectedMode = MetalComputeDrawMode::SingleIndexedIndirect;
        return out;
    }
    // particle-compute.md §5: first version fixes baseVertex == 0 and baseInstance == 0.
    if (desc.args.indexCount == 0u || desc.args.baseVertex != 0 || desc.args.baseInstance != 0u ||
        desc.args.instanceCount > desc.visibleCapacity) {
        out.error = ComputeContractError::IndirectArgsInvalid;
        return out;
    }
    out.error = ComputeContractError::Ok;
    out.isNoOp = (desc.args.instanceCount == 0u);
    out.selectedMode = MetalComputeDrawMode::SingleIndexedIndirect;
    return out;
}

[[nodiscard]] constexpr MetalComputeDrawMode SelectMetalComputeDrawMode(const MetalComputeLimits& limits,
                                                                        bool requestIndirect,
                                                                        bool singleIndirectVerified) noexcept {
    if (!limits.supportsCompute || !limits.supportsStorageBuffers || !limits.supportsDirectInstancedDraw) {
        return MetalComputeDrawMode::None;
    }
    if (requestIndirect && limits.supportsSingleDrawIndexedIndirect && singleIndirectVerified) {
        return MetalComputeDrawMode::SingleIndexedIndirect;
    }
    return MetalComputeDrawMode::DirectInstanced;
}

// -----------------------------------------------------------------------------
// Multi-Node VFX Compute Dispatch & Indirect Argument Buffer Validation
// -----------------------------------------------------------------------------

[[nodiscard]] constexpr bool ByteRangesOverlap(u64 offsetA, u64 sizeA, u64 offsetB, u64 sizeB) noexcept {
    if (sizeA == 0u || sizeB == 0u) {
        return false;
    }
    const u64 endA = (offsetA > UINT64_MAX - sizeA) ? UINT64_MAX : (offsetA + sizeA);
    const u64 endB = (offsetB > UINT64_MAX - sizeB) ? UINT64_MAX : (offsetB + sizeB);
    return offsetA < endB && offsetB < endA;
}

[[nodiscard]] constexpr bool ByteRangeContains(u64 outerOffset, u64 outerSize, u64 innerOffset,
                                               u64 innerSize) noexcept {
    if (innerSize == 0u || outerSize == 0u || innerOffset < outerOffset) {
        return false;
    }
    if (outerOffset > UINT64_MAX - outerSize || innerOffset > UINT64_MAX - innerSize) {
        return false;
    }
    return (innerOffset + innerSize) <= (outerOffset + outerSize);
}

struct MetalVfxComputeNodeDesc {
    u32 nodeId = 0u;
    MetalComputePipelineDesc pipeline{};
    MetalComputeDispatchDesc dispatch{};
    // True when a compute-to-compute memory barrier separates this node from earlier nodes.
    bool hasInterNodeMemoryBarrierBefore = false;
    bool emitsDraw = false;
    MetalComputeDrawMode drawMode = MetalComputeDrawMode::None;
    MetalDirectInstancedDrawDesc directDraw{};
    MetalSingleIndirectDrawDesc singleIndirectDraw{};
};

struct MetalVfxComputeBatchValidation {
    ComputeContractError error = ComputeContractError::Ok;
    bool isNoOp = false;
    u32 nodesValidated = 0u;
    u32 activeDispatches = 0u;
    u32 totalThreadgroups = 0u;
    u32 peakThreadgroupMemoryBytes = 0u;
    u32 directDrawCount = 0u;
    u32 singleIndirectDrawCount = 0u;
    u32 failingNodeIndex = kInvalidIndex32;
    u32 failingBindingIndex = kInvalidIndex32;
};

// Validates a multi-node VFX compute graph (emitter simulation, cascade compaction, trail update)
// within one submission: checks per-node threadgroup memory caps, cross-node RAW/WAW buffer hazards,
// and non-overlapping 20-byte indirect argument buffer slices across all indirect-drawing nodes.
[[nodiscard]] inline MetalVfxComputeBatchValidation ValidateMultiNodeVfxComputeBatch(
    Span<const MetalVfxComputeNodeDesc> nodes, const MetalComputeLimits& limits, u32 activeDeviceEpoch) noexcept {
    MetalVfxComputeBatchValidation out{};
    if (nodes.Size() > kMetalMaxVfxComputeNodes) {
        out.error = ComputeContractError::DispatchGroupCountExceeded;
        return out;
    }
    if (nodes.Size() > 0u && nodes.Data() == nullptr) {
        out.error = ComputeContractError::InvalidBindingTable;
        return out;
    }
    if (nodes.IsEmpty()) {
        out.error = ComputeContractError::Ok;
        out.isNoOp = true;
        return out;
    }

    struct TrackedRange {
        BufferHandle buffer{};
        u64 offset = 0u;
        u64 size = 0u;
    };
    constexpr u32 kMaxTrackedWrites = 64u;
    TrackedRange unbarrieredWrites[kMaxTrackedWrites]{};
    u32 unbarrieredWriteCount = 0u;

    TrackedRange indirectSlices[kMetalMaxVfxComputeNodes]{};
    u32 indirectSliceCount = 0u;

    for (usize i = 0u; i < nodes.Size(); ++i) {
        const MetalVfxComputeNodeDesc& node = nodes.Data()[i];
        if (node.hasInterNodeMemoryBarrierBefore) {
            unbarrieredWriteCount = 0u;
        }

        const MetalComputeDispatchValidation dv =
            ValidateComputeDispatch(node.pipeline, node.dispatch, limits, activeDeviceEpoch);
        if (dv.error != ComputeContractError::Ok) {
            out.error = dv.error;
            out.failingNodeIndex = static_cast<u32>(i);
            out.failingBindingIndex = dv.failingBindingIndex;
            return out;
        }

        // Cross-node RAW & WAW hazard check against writes since the last inter-node memory barrier.
        for (usize b = 0u; b < node.dispatch.bufferBindings.Size(); ++b) {
            const MetalComputeBufferBinding& binding = node.dispatch.bufferBindings.Data()[b];
            for (u32 w = 0u; w < unbarrieredWriteCount; ++w) {
                if (binding.handle == unbarrieredWrites[w].buffer &&
                    ByteRangesOverlap(binding.offsetBytes, binding.rangeBytes, unbarrieredWrites[w].offset,
                                      unbarrieredWrites[w].size)) {
                    out.error = ComputeContractError::ResourceHazard;
                    out.failingNodeIndex = static_cast<u32>(i);
                    out.failingBindingIndex = static_cast<u32>(b);
                    return out;
                }
            }
        }

        // Record this node's writable ranges for downstream hazard tracking.
        for (usize b = 0u; b < node.dispatch.bufferBindings.Size(); ++b) {
            const MetalComputeBufferBinding& binding = node.dispatch.bufferBindings.Data()[b];
            if (binding.shaderWrites && !dv.isNoOp) {
                if (unbarrieredWriteCount >= kMaxTrackedWrites) {
                    out.error = ComputeContractError::InvalidBindingTable;
                    out.failingNodeIndex = static_cast<u32>(i);
                    out.failingBindingIndex = static_cast<u32>(b);
                    return out;
                }
                unbarrieredWrites[unbarrieredWriteCount++] = {binding.handle, binding.offsetBytes, binding.rangeBytes};
            }
        }

        const u32 nodeTgMem = node.pipeline.threadgroupMemoryBytes + node.dispatch.dynamicThreadgroupMemoryBytes;
        if (nodeTgMem > out.peakThreadgroupMemoryBytes) {
            out.peakThreadgroupMemoryBytes = nodeTgMem;
        }
        if (!dv.isNoOp) {
            ++out.activeDispatches;
            const u64 groups = static_cast<u64>(dv.effectiveGroupsX) * static_cast<u64>(dv.effectiveGroupsY) *
                               static_cast<u64>(dv.effectiveGroupsZ);
            if (groups > static_cast<u64>(UINT32_MAX - out.totalThreadgroups)) {
                out.error = ComputeContractError::DispatchGroupCountExceeded;
                out.failingNodeIndex = static_cast<u32>(i);
                return out;
            }
            out.totalThreadgroups += static_cast<u32>(groups);
        }

        if (node.emitsDraw) {
            if (node.drawMode == MetalComputeDrawMode::DirectInstanced) {
                const MetalDrawValidationResult drawRes =
                    ValidateDirectInstancedDraw(node.directDraw, limits, activeDeviceEpoch);
                if (drawRes.error != ComputeContractError::Ok) {
                    out.error = drawRes.error;
                    out.failingNodeIndex = static_cast<u32>(i);
                    return out;
                }
                ++out.directDrawCount;
            } else if (node.drawMode == MetalComputeDrawMode::SingleIndexedIndirect) {
                const MetalDrawValidationResult drawRes =
                    ValidateSingleIndirectDraw(node.singleIndirectDraw, limits, activeDeviceEpoch);
                if (drawRes.error != ComputeContractError::Ok) {
                    out.error = drawRes.error;
                    out.failingNodeIndex = static_cast<u32>(i);
                    return out;
                }
                // Verify non-overlapping 20-byte argument slices when multiple nodes share an indirect buffer.
                const BufferHandle argBuf = node.singleIndirectDraw.indirectBuffer;
                const u64 argOff = node.singleIndirectDraw.indirectOffsetBytes;
                for (u32 s = 0u; s < indirectSliceCount; ++s) {
                    if (indirectSlices[s].buffer == argBuf &&
                        ByteRangesOverlap(argOff, sizeof(MetalDrawIndexedIndirectArgs), indirectSlices[s].offset,
                                          indirectSlices[s].size)) {
                        out.error = ComputeContractError::IndirectArgsOverlap;
                        out.failingNodeIndex = static_cast<u32>(i);
                        return out;
                    }
                }
                // If this node's compute pass wrote to the indirect argument buffer, its written slice
                // must actually cover the 20-byte indirect draw offset being read.
                bool boundArgBuffer = false;
                bool argRangeCovered = false;
                for (usize b = 0u; b < node.dispatch.bufferBindings.Size(); ++b) {
                    const MetalComputeBufferBinding& binding = node.dispatch.bufferBindings.Data()[b];
                    if (binding.shaderWrites && binding.handle == argBuf) {
                        boundArgBuffer = true;
                        if (ByteRangeContains(binding.offsetBytes, binding.rangeBytes, argOff,
                                              sizeof(MetalDrawIndexedIndirectArgs))) {
                            argRangeCovered = true;
                            break;
                        }
                    }
                }
                if (boundArgBuffer && !argRangeCovered) {
                    out.error = ComputeContractError::IndirectArgsInvalid;
                    out.failingNodeIndex = static_cast<u32>(i);
                    return out;
                }
                indirectSlices[indirectSliceCount++] = {argBuf, argOff, sizeof(MetalDrawIndexedIndirectArgs)};
                ++out.singleIndirectDrawCount;
            } else {
                out.error = ComputeContractError::DirectDrawInvalid;
                out.failingNodeIndex = static_cast<u32>(i);
                return out;
            }
        }
        ++out.nodesValidated;
    }

    out.error = ComputeContractError::Ok;
    out.isNoOp = (out.activeDispatches == 0u && out.directDrawCount == 0u && out.singleIndirectDrawCount == 0u);
    return out;
}

// -----------------------------------------------------------------------------
// N03-M07 / P19: Deterministic Stable Compaction (Zero Atomics)
// -----------------------------------------------------------------------------

struct CompactParticleSlot {
    u64 birthSeq = 0u;
    u32 ageSteps = 0u;
    u32 alive = 0u; // 0 = dead, 1 = alive
    u32 payloadTag = 0u;
};

struct CompactionStepInput {
    u32 capacity = 0u;
    u64 nextBirthSeq = 0u;
    u32 requestedSpawns = 0u;
    u32 workgroupSize = 64u;
};

struct CompactionStepResult {
    ComputeContractError error = ComputeContractError::Ok;
    u32 survivingCount = 0u;
    u32 acceptedSpawns = 0u;
    u32 droppedSpawns = 0u;
    u32 finalCount = 0u;
    u64 nextBirthSeqAfter = 0u;
    u32 deathEventCount = 0u;
    u32 workgroupsUsed = 0u;
};

[[nodiscard]] constexpr ComputeContractError PreflightBirthSeqNoWrap(u64 currentNextBirthSeq,
                                                                     u64 maxAcceptedSpawns) noexcept {
    if (maxAcceptedSpawns > (UINT64_MAX - currentNextBirthSeq)) {
        return ComputeContractError::BirthSequenceOverflow;
    }
    return ComputeContractError::Ok;
}

// Executes one deterministic P19 compaction + normal emit step (particle-compute.md §4 & A6).
// - Preserves exact birthSeq order using workgroup-padded exclusive prefix sum (no atomics).
// - Captures death birthSeqs in original dense order before compaction overwrites slots.
// - Appends new spawns at tail with ageSteps = 0; overflow increments droppedSpawns without
//   advancing nextBirthSeq.
[[nodiscard]] inline CompactionStepResult RunDeterministicCompactionStep(
    Span<const CompactParticleSlot> before, const CompactionStepInput& input, Span<u32> outExclusivePrefix,
    Span<CompactParticleSlot> outAfter, Span<u64> outDeathBirthSeqs) noexcept {
    CompactionStepResult res{};
    if (input.capacity == 0u || input.workgroupSize == 0u || before.Size() > input.capacity ||
        (before.Size() > 0u && before.Data() == nullptr) || outExclusivePrefix.Size() < before.Size() ||
        (before.Size() > 0u && outExclusivePrefix.Data() == nullptr) || outAfter.Size() < input.capacity ||
        outAfter.Data() == nullptr) {
        res.error = ComputeContractError::InvalidCompactionInput;
        return res;
    }
    const ComputeContractError wrapErr = PreflightBirthSeqNoWrap(input.nextBirthSeq, input.requestedSpawns);
    if (wrapErr != ComputeContractError::Ok) {
        res.error = wrapErr;
        return res;
    }

    const u32 count = static_cast<u32>(before.Size());
    res.workgroupsUsed = ComputeThreadgroupGrid1D(count, input.workgroupSize);

    // 1. Hierarchical exclusive prefix sum over alive bits (tail lanes padded with 0).
    u32 runningPrefix = 0u;
    u32 deaths = 0u;
    for (u32 i = 0u; i < count; ++i) {
        const u32 aliveBit = before.Data()[i].alive != 0u ? 1u : 0u;
        outExclusivePrefix.Data()[i] = runningPrefix;
        runningPrefix += aliveBit;
        if (aliveBit == 0u) {
            if (outDeathBirthSeqs.Data() != nullptr && deaths < outDeathBirthSeqs.Size()) {
                outDeathBirthSeqs.Data()[deaths] = before.Data()[i].birthSeq;
            }
            ++deaths;
        }
    }
    res.survivingCount = runningPrefix;
    res.deathEventCount = deaths;

    // 2. Clear destination slots and scatter survivors deterministically.
    for (u32 i = 0u; i < input.capacity; ++i) {
        outAfter.Data()[i] = CompactParticleSlot{};
    }
    for (u32 i = 0u; i < count; ++i) {
        if (before.Data()[i].alive != 0u) {
            const u32 dst = outExclusivePrefix.Data()[i];
            CompactParticleSlot moved = before.Data()[i];
            ++moved.ageSteps;
            moved.alive = 1u;
            outAfter.Data()[dst] = moved;
        }
    }

    // 3. Append normal spawns at substep end with ageSteps = 0.
    const u32 freeSlots = input.capacity - res.survivingCount;
    const u32 accepted = input.requestedSpawns < freeSlots ? input.requestedSpawns : freeSlots;
    const u32 dropped = input.requestedSpawns - accepted;
    u64 seq = input.nextBirthSeq;
    for (u32 s = 0u; s < accepted; ++s) {
        CompactParticleSlot newborn{};
        newborn.birthSeq = seq++;
        newborn.ageSteps = 0u;
        newborn.alive = 1u;
        newborn.payloadTag = 0x50313900u | s;
        outAfter.Data()[res.survivingCount + s] = newborn;
    }

    res.acceptedSpawns = accepted;
    res.droppedSpawns = dropped;
    res.finalCount = res.survivingCount + accepted;
    res.nextBirthSeqAfter = seq;
    res.error = ComputeContractError::Ok;
    return res;
}

// -----------------------------------------------------------------------------
// N03-M07 / P19: Drain-Latch Async Receipt & Rebuild Recovery State Machine
// -----------------------------------------------------------------------------

struct MetalDrainCheckInput {
    u64 substepIndex = 0u;
    bool hasFutureScheduledEmission = false;
    bool hasPendingDelayedControl = false;
    bool loopingActive = false;
    u32 aliveParticles = 0u;
    u32 pendingCascadeEvents = 0u;
    u32 liveTrailPoints = 0u;
    // Informational visibility hints (MUST NOT trigger drain latch per particle-runtime.md §4).
    bool allOffscreen = false;
    bool zeroAlpha = false;
    bool zeroVisibleSegments = false;
};

struct MetalGroupDrainLatch {
    u32 groupId = 0u;
    bool latched = false;
    u64 firstDrainStep = 0u;
    u32 errorBits = 0u;

    void Reset(u32 id = 0u) noexcept {
        groupId = id;
        latched = false;
        firstDrainStep = 0u;
        errorBits = 0u;
    }

    void EvaluateSubstep(const MetalDrainCheckInput& in) noexcept {
        if (latched) {
            return;
        }
        const bool canDrain = !in.hasFutureScheduledEmission && !in.hasPendingDelayedControl && !in.loopingActive &&
                              in.aliveParticles == 0u && in.pendingCascadeEvents == 0u && in.liveTrailPoints == 0u;
        if (canDrain) {
            latched = true;
            firstDrainStep = in.substepIndex;
        }
    }
};

enum class MetalAsyncSlotState : u8 {
    Free = 0u,
    InFlightGpu = 1u,
    HostReadable = 2u,
};

struct MetalDrainReceipt {
    u32 deviceEpoch = 0u;
    u32 playGeneration = 0u;
    u32 groupId = 0u;
    u64 submitSequence = 0u;
    u64 firstDrainStep = 0u;
    bool drained = false;
    u32 errorBits = 0u;
};

struct MetalAsyncSummaryTicket {
    MetalDrainReceipt receipt{};
    MetalAsyncSlotState state = MetalAsyncSlotState::Free;
};

enum class MetalDrainInstanceStatus : u8 {
    Running = 0u,
    UnknownPendingReceipt = 1u,
    Completed = 2u,
    Canceled = 3u,
    DeviceLost = 4u,
};

struct MetalDrainCounters {
    u64 summariesEnqueued = 0u;
    u64 ringFullDeferrals = 0u;
    u64 summariesConsumed = 0u;
    u64 notificationsDispatched = 0u;
    u64 duplicateReceiptsRejected = 0u;
    u64 staleEpochRejected = 0u;
    u64 stalePlayGenRejected = 0u;
    u64 completionFaultsRejected = 0u;
    u64 canceledSuppressed = 0u;
    u64 ticketsInvalidatedOnRebuild = 0u;
};

// Fixed-memory (zero heap allocation) Metal async drain-latch state machine.
// Integrates Metal's CheckCompletion(epoch, prefix, eventEpoch, sequence, present, state)
// protocol with P19's bounded summary ring, 2-round deferral, one-shot completion dispatch,
// cancellation, slot replay, and device-lost rebuild recovery.
class MetalDrainLatchStateMachine {
public:
    MetalDrainLatchStateMachine() noexcept = default;

    [[nodiscard]] ComputeContractError Initialize(u32 deviceEpoch, u32 playGeneration, u32 groupCount,
                                                  u32 ringCapacity = kMetalDrainMaxRingCapacity) noexcept {
        if (deviceEpoch == 0u || playGeneration == 0u || groupCount == 0u || groupCount > kMetalDrainMaxGroups ||
            ringCapacity == 0u || ringCapacity > kMetalDrainMaxRingCapacity) {
            return ComputeContractError::InvalidCompactionInput;
        }
        m_deviceEpoch = deviceEpoch;
        m_playGeneration = playGeneration;
        m_groupCount = groupCount;
        m_ringCapacity = ringCapacity;
        m_completedPrefix = 0u;
        m_nextSubmitSeq = 1u;
        m_deviceLost = false;
        m_canceled = false;
        m_dispatched = false;
        m_confirmedStep = 0u;
        m_counters = {};
        ClearLatchesAndRing();
        return ComputeContractError::Ok;
    }

    // Reuses the same coordinator slot for a fresh playback generation on the current device.
    [[nodiscard]] ComputeContractError ResetForNewPlayGeneration(u32 newPlayGeneration, u32 groupCount) noexcept {
        if (m_deviceLost) {
            return ComputeContractError::DeviceLost;
        }
        if (newPlayGeneration == 0u || newPlayGeneration <= m_playGeneration || groupCount == 0u ||
            groupCount > kMetalDrainMaxGroups) {
            return ComputeContractError::InvalidCompactionInput;
        }
        m_playGeneration = newPlayGeneration;
        m_groupCount = groupCount;
        m_canceled = false;
        m_dispatched = false;
        m_confirmedStep = 0u;
        for (u32 i = 0u; i < kMetalDrainMaxGroups; ++i) {
            m_latches[i].Reset(i);
            m_groupConfirmed[i] = false;
            m_groupConfirmedStep[i] = 0u;
            m_groupPendingRetry[i] = false;
        }
        return ComputeContractError::Ok;
    }

    void RecordGroupSubstep(u32 groupIndex, const MetalDrainCheckInput& input) noexcept {
        if (m_deviceLost || groupIndex >= m_groupCount) {
            return;
        }
        m_latches[groupIndex].EvaluateSubstep(input);
    }

    // Attempts to enqueue async summary copies for all groups (or retry deferred ones).
    // When the bounded ring is full, retains latched firstDrainStep without overwriting in-flight slots.
    [[nodiscard]] ComputeContractError TryEnqueueSummaries(u64& outFirstSeq, u32& outEnqueuedCount) noexcept {
        outFirstSeq = 0u;
        outEnqueuedCount = 0u;
        if (m_deviceLost) {
            return ComputeContractError::DeviceLost;
        }
        bool anyDeferred = false;
        for (u32 g = 0u; g < m_groupCount; ++g) {
            if (m_groupConfirmed[g]) {
                m_groupPendingRetry[g] = false;
                continue;
            }
            if (m_ringOccupied >= m_ringCapacity) {
                m_groupPendingRetry[g] = true;
                ++m_counters.ringFullDeferrals;
                anyDeferred = true;
                continue;
            }
            const u64 seq = m_nextSubmitSeq++;
            if (outFirstSeq == 0u) {
                outFirstSeq = seq;
            }
            MetalAsyncSummaryTicket& slot = m_ring[m_ringWrite];
            slot.state = MetalAsyncSlotState::InFlightGpu;
            slot.receipt.deviceEpoch = m_deviceEpoch;
            slot.receipt.playGeneration = m_playGeneration;
            slot.receipt.groupId = g;
            slot.receipt.submitSequence = seq;
            slot.receipt.firstDrainStep = m_latches[g].firstDrainStep;
            slot.receipt.drained = m_latches[g].latched;
            slot.receipt.errorBits = m_latches[g].errorBits;
            m_ringWrite = (m_ringWrite + 1u) % m_ringCapacity;
            ++m_ringOccupied;
            ++m_counters.summariesEnqueued;
            m_groupPendingRetry[g] = false;
            ++outEnqueuedCount;
        }
        return anyDeferred ? ComputeContractError::RingFull : ComputeContractError::Ok;
    }

    // Delivers a Metal command-buffer completion callback for the head in-flight ticket,
    // validated through nova::rhi::metal::CheckCompletion.
    [[nodiscard]] ComputeContractError OnGpuCompletionCallback(u32 eventEpoch, u64 sequence, int metalState,
                                                               bool& outNotificationDispatched,
                                                               u64& outCompletedStep) noexcept {
        outNotificationDispatched = false;
        outCompletedStep = m_confirmedStep;
        if (m_deviceLost) {
            ++m_counters.staleEpochRejected;
            return ComputeContractError::DeviceLost;
        }
        if (eventEpoch != m_deviceEpoch || eventEpoch == 0u) {
            ++m_counters.staleEpochRejected;
            return ComputeContractError::StaleDeviceEpoch;
        }
        const Completion comp = CheckCompletion(m_deviceEpoch, m_completedPrefix, eventEpoch, sequence, false,
                                                metalState);
        if (comp == Completion::Pending) {
            return ComputeContractError::Ok;
        }
        if (comp == Completion::Fault) {
            ++m_counters.completionFaultsRejected;
            return ComputeContractError::CompletionFault;
        }
        // Advance monotonic completed prefix strictly by 1.
        m_completedPrefix = sequence;

        // Mark matching in-flight slot HostReadable.
        for (u32 i = 0u; i < m_ringCapacity; ++i) {
            if (m_ring[i].state == MetalAsyncSlotState::InFlightGpu &&
                m_ring[i].receipt.deviceEpoch == m_deviceEpoch &&
                m_ring[i].receipt.submitSequence <= m_completedPrefix) {
                m_ring[i].state = MetalAsyncSlotState::HostReadable;
            }
        }

        // Pop HostReadable entries in FIFO order.
        while (m_ringOccupied > 0u && m_ring[m_ringRead].state == MetalAsyncSlotState::HostReadable) {
            const MetalDrainReceipt receipt = m_ring[m_ringRead].receipt;
            m_ring[m_ringRead] = {};
            m_ringRead = (m_ringRead + 1u) % m_ringCapacity;
            --m_ringOccupied;

            bool dispatchedNow = false;
            (void)ConsumeReceipt(receipt, dispatchedNow, outCompletedStep);
            if (dispatchedNow) {
                outNotificationDispatched = true;
            }
        }
        return ComputeContractError::Ok;
    }

    // Directly feeds a receipt (for duplicate, stale-epoch, stale-playGen, or post-cancel verification).
    [[nodiscard]] ComputeContractError ConsumeReceipt(const MetalDrainReceipt& receipt, bool& outNotificationDispatched,
                                                      u64& outCompletedStep) noexcept {
        outNotificationDispatched = false;
        outCompletedStep = m_confirmedStep;
        if (m_deviceLost) {
            ++m_counters.staleEpochRejected;
            return ComputeContractError::DeviceLost;
        }
        if (receipt.deviceEpoch == 0u || receipt.deviceEpoch != m_deviceEpoch) {
            ++m_counters.staleEpochRejected;
            return ComputeContractError::StaleDeviceEpoch;
        }
        if (receipt.playGeneration == 0u || receipt.playGeneration != m_playGeneration) {
            ++m_counters.stalePlayGenRejected;
            return ComputeContractError::StalePlayGeneration;
        }
        if (receipt.groupId >= m_groupCount) {
            return ComputeContractError::InvalidCompactionInput;
        }
        ++m_counters.summariesConsumed;

        if (m_canceled) {
            ++m_counters.canceledSuppressed;
            return ComputeContractError::Canceled;
        }
        if (m_dispatched) {
            ++m_counters.duplicateReceiptsRejected;
            return ComputeContractError::DuplicateReceipt;
        }
        if (!receipt.drained) {
            return ComputeContractError::Ok;
        }
        if (m_groupConfirmed[receipt.groupId]) {
            ++m_counters.duplicateReceiptsRejected;
            return ComputeContractError::DuplicateReceipt;
        }

        m_groupConfirmed[receipt.groupId] = true;
        m_groupConfirmedStep[receipt.groupId] = receipt.firstDrainStep;

        u64 maxDrainStep = 0u;
        for (u32 g = 0u; g < m_groupCount; ++g) {
            if (!m_groupConfirmed[g]) {
                return ComputeContractError::Ok;
            }
            if (m_groupConfirmedStep[g] > maxDrainStep) {
                maxDrainStep = m_groupConfirmedStep[g];
            }
        }

        m_dispatched = true;
        m_confirmedStep = maxDrainStep;
        ++m_counters.notificationsDispatched;
        outNotificationDispatched = true;
        outCompletedStep = maxDrainStep;
        return ComputeContractError::Ok;
    }

    void Cancel() noexcept { m_canceled = true; }

    void OnDeviceLost() noexcept {
        m_deviceLost = true;
        m_counters.ticketsInvalidatedOnRebuild += m_ringOccupied;
        ClearLatchesAndRing();
    }

    [[nodiscard]] ComputeContractError OnDeviceRebuild(u32 newDeviceEpoch, bool clearDispatched = false) noexcept {
        if (newDeviceEpoch == 0u || newDeviceEpoch <= m_deviceEpoch) {
            return ComputeContractError::StaleDeviceEpoch;
        }
        m_counters.ticketsInvalidatedOnRebuild += m_ringOccupied;
        m_deviceEpoch = newDeviceEpoch;
        m_completedPrefix = 0u;
        m_nextSubmitSeq = 1u;
        m_deviceLost = false;
        if (clearDispatched) {
            m_dispatched = false;
            m_confirmedStep = 0u;
            m_canceled = false;
        }
        ClearLatchesAndRing();
        return ComputeContractError::Ok;
    }

    [[nodiscard]] MetalDrainInstanceStatus Status() const noexcept {
        if (m_deviceLost) {
            return MetalDrainInstanceStatus::DeviceLost;
        }
        if (m_canceled) {
            return MetalDrainInstanceStatus::Canceled;
        }
        if (m_dispatched) {
            return MetalDrainInstanceStatus::Completed;
        }
        bool allLatched = m_groupCount > 0u;
        for (u32 g = 0u; g < m_groupCount; ++g) {
            if (!m_latches[g].latched) {
                allLatched = false;
                break;
            }
        }
        return allLatched ? MetalDrainInstanceStatus::UnknownPendingReceipt : MetalDrainInstanceStatus::Running;
    }

    [[nodiscard]] u32 ActiveDeviceEpoch() const noexcept { return m_deviceEpoch; }
    [[nodiscard]] u32 ActivePlayGeneration() const noexcept { return m_playGeneration; }
    [[nodiscard]] u64 CompletedPrefix() const noexcept { return m_completedPrefix; }
    [[nodiscard]] u32 RingOccupied() const noexcept { return m_ringOccupied; }
    [[nodiscard]] u32 RingCapacity() const noexcept { return m_ringCapacity; }
    [[nodiscard]] bool HasDispatchedCompletion() const noexcept { return m_dispatched; }
    [[nodiscard]] u64 ConfirmedStep() const noexcept { return m_confirmedStep; }
    [[nodiscard]] bool HasPendingRetry() const noexcept {
        for (u32 g = 0u; g < m_groupCount; ++g) {
            if (m_groupPendingRetry[g]) {
                return true;
            }
        }
        return false;
    }
    [[nodiscard]] const MetalGroupDrainLatch& GroupLatch(u32 g) const noexcept { return m_latches[g]; }
    [[nodiscard]] const MetalDrainCounters& Counters() const noexcept { return m_counters; }

private:
    void ClearLatchesAndRing() noexcept {
        m_ringOccupied = 0u;
        m_ringRead = 0u;
        m_ringWrite = 0u;
        for (u32 i = 0u; i < kMetalDrainMaxRingCapacity; ++i) {
            m_ring[i] = {};
        }
        for (u32 g = 0u; g < kMetalDrainMaxGroups; ++g) {
            m_latches[g].Reset(g);
            m_groupConfirmed[g] = false;
            m_groupConfirmedStep[g] = 0u;
            m_groupPendingRetry[g] = false;
        }
    }

    u32 m_deviceEpoch = 0u;
    u32 m_playGeneration = 0u;
    u32 m_groupCount = 0u;
    u32 m_ringCapacity = 0u;
    u32 m_ringOccupied = 0u;
    u32 m_ringRead = 0u;
    u32 m_ringWrite = 0u;
    u64 m_completedPrefix = 0u;
    u64 m_nextSubmitSeq = 1u;
    u64 m_confirmedStep = 0u;
    bool m_deviceLost = false;
    bool m_canceled = false;
    bool m_dispatched = false;

    FixedArray<MetalGroupDrainLatch, kMetalDrainMaxGroups> m_latches{};
    FixedArray<bool, kMetalDrainMaxGroups> m_groupConfirmed{};
    FixedArray<u64, kMetalDrainMaxGroups> m_groupConfirmedStep{};
    FixedArray<bool, kMetalDrainMaxGroups> m_groupPendingRetry{};
    FixedArray<MetalAsyncSummaryTicket, kMetalDrainMaxRingCapacity> m_ring{};
    MetalDrainCounters m_counters{};
};

} // namespace nova::rhi::metal
