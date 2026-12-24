#pragma once

#include <stddef.h>
#include <stdint.h>
#include <string.h>
#include <type_traits>

#include "commands/command_stream.hpp"
#include "compute/compute_reflection.hpp"
#include "compute/compute_types.hpp"
#include "memory/allocator.hpp"
#include "memory/linear_arena.hpp"
#include "sequence/array.hpp"
#include "sequence/error.hpp"
#include "sequence/fixed_array.hpp"
#include "sequence/span.hpp"

namespace nova::rhi::compute {

inline constexpr u32 kComputeCommandStreamVersion = 1u;
inline constexpr u32 kMaxComputeRecordPayloadBytes = 4096u;
inline constexpr u32 kMaxDispatchBoundSlots = 16u;

enum class ComputeCommandOp : u16 {
    SetComputePipeline = 1,
    SetComputeBindGroup = 2,
    Dispatch = 3,
    ComputeBarriers = 4,
    CopyBufferToBuffer = 5,
    BeginRenderPass = 6,
    EndRenderPass = 7,
    DrawIndexedDirect = 8,
    DrawIndexedIndirectSingle = 9,
};

enum class ComputeCommandScope : u8 {
    OutsideRenderPass = 0,
    InsideRenderPass = 1,
};

struct ComputeCommandOpSpec {
    ComputeCommandOp op = ComputeCommandOp::SetComputePipeline;
    const char* name = "Unknown";
    u32 payloadSize = 0;
    ComputeCommandScope scope = ComputeCommandScope::OutsideRenderPass;
    bool beginsPass = false;
    bool endsPass = false;
};

struct ComputeCommandHeader {
    u16 op = 0;
    u16 flags = 0;
    u32 payloadSize = 0;
};
static_assert(sizeof(ComputeCommandHeader) == 8, "ComputeCommandHeader must be fixed 8 bytes");

struct CmdSetComputePipelinePayload {
    ComputePipelineHandle pipeline{};
    u32 kernelIndex = 0;
    u32 reserved = 0;
};

struct CmdSetComputeBindGroupPayload {
    u32 group = 0;
    u32 bindingTableStart = 0;
    u32 bindingTableCount = 0;
    u32 reserved = 0;
    BindGroupHandle bindGroup{};
};

struct CmdDispatchPayload {
    u32 groupCountX = 0;
    u32 groupCountY = 0;
    u32 groupCountZ = 0;
    u32 logicalItemCount = 0;
    u32 workgroupSizeX = 0;
    u32 workgroupSizeY = 0;
    u32 workgroupSizeZ = 0;
    u32 reserved = 0;
};

struct CmdComputeBarriersPayload {
    u32 first = 0;
    u32 count = 0;
};
static_assert(sizeof(CmdComputeBarriersPayload) == 8, "CmdComputeBarriersPayload must be fixed 8 bytes");

struct CmdCopyBufferToBufferPayload {
    BufferHandle source{};
    BufferHandle destination{};
    u64 sourceOffset = 0;
    u64 destinationOffset = 0;
    u64 size = 0;
    bool destinationIsHostStaging = false;
    u8 reserved[7] = {0, 0, 0, 0, 0, 0, 0};
};

struct CmdComputeBeginRenderPassPayload {
    u32 passId = 0;
    u32 colorAttachmentCount = 1;
    TextureViewHandle colorTarget{};
    u64 reserved = 0;
};

struct CmdComputeEndRenderPassPayload {
    u32 passId = 0;
    u32 reserved = 0;
};

struct CmdDrawIndexedDirectPayload {
    DirectInstancedDrawDesc desc{};
    u32 vertexReadDeclarationCount = 0;
    u32 reserved = 0;
};

struct CmdDrawIndexedIndirectSinglePayload {
    SingleIndirectDrawDesc desc{};
    u32 vertexReadDeclarationCount = 0;
    u32 reserved = 0;
};

[[nodiscard]] constexpr size_t ComputeRecordStride(size_t payloadSize) noexcept {
    if (payloadSize > kMaxComputeRecordPayloadBytes) {
        return 0u;
    }
    const size_t raw = sizeof(ComputeCommandHeader) + payloadSize;
    return (raw + (kCommandRecordAlignment - 1u)) & ~static_cast<size_t>(kCommandRecordAlignment - 1u);
}

[[nodiscard]] const ComputeCommandOpSpec* FindComputeCommandOpSpec(u16 rawOp) noexcept;
[[nodiscard]] inline const ComputeCommandOpSpec* FindComputeCommandOpSpec(ComputeCommandOp op) noexcept {
    return FindComputeCommandOpSpec(static_cast<u16>(op));
}
[[nodiscard]] u64 ComputeCommandProtocolDigest() noexcept;

struct ComputeCommandRecordView {
    ComputeCommandOp op = ComputeCommandOp::SetComputePipeline;
    u16 flags = 0;
    const void* payload = nullptr;
    size_t payloadSize = 0;
    size_t byteOffset = 0;
    u32 commandIndex = 0;

    template <typename T>
    [[nodiscard]] bool ReadPayload(T& out) const noexcept {
        static_assert(std::is_trivially_copyable_v<T>, "ReadPayload requires trivially copyable T");
        if (payload == nullptr || payloadSize != sizeof(T)) {
            return false;
        }
        memcpy(&out, payload, sizeof(T));
        return true;
    }
};

// Sealed out-of-pass compute + draw command buffer (64B-aligned stream + barrier & binding tables).
class ComputeCommandBuffer {
public:
    ComputeCommandBuffer() noexcept = default;
    ComputeCommandBuffer(const ComputeCommandBuffer&) = delete;
    ComputeCommandBuffer& operator=(const ComputeCommandBuffer&) = delete;
    ComputeCommandBuffer(ComputeCommandBuffer&&) noexcept = default;
    ComputeCommandBuffer& operator=(ComputeCommandBuffer&&) noexcept = default;

    [[nodiscard]] bool IsSealed() const noexcept { return m_sealed; }
    [[nodiscard]] u32 DeviceEpoch() const noexcept { return m_deviceEpoch; }
    [[nodiscard]] u32 FormatVersion() const noexcept { return m_formatVersion; }
    [[nodiscard]] u64 ProtocolDigest() const noexcept { return m_protocolDigest; }
    [[nodiscard]] u32 CommandCount() const noexcept { return m_commandCount; }
    [[nodiscard]] Span<const u8> Bytes() const noexcept { return m_bytes.AsSpan(); }
    [[nodiscard]] Span<const ComputeBarrier> Barriers() const noexcept { return m_barriers.AsSpan(); }
    [[nodiscard]] Span<const RuntimeComputeBinding> Bindings() const noexcept { return m_bindings.AsSpan(); }

    // Test/synthetic builder hook for negative stream corruption vectors (flags, padding, opcodes).
    [[nodiscard]] static Result<ComputeCommandBuffer> CreateSynthetic(
            AllocatorContext allocator, Span<const u8> rawBytes, Span<const ComputeBarrier> barriers,
            Span<const RuntimeComputeBinding> bindings, u32 commandCount, u32 deviceEpoch,
            u32 formatVersion = kComputeCommandStreamVersion, u64 protocolDigest = 0u) noexcept;

private:
    friend class ComputeCommandEncoder;

    Array<u8> m_bytes;
    Array<ComputeBarrier> m_barriers;
    Array<RuntimeComputeBinding> m_bindings;
    u32 m_commandCount = 0;
    u32 m_deviceEpoch = 0;
    u32 m_formatVersion = kComputeCommandStreamVersion;
    u64 m_protocolDigest = 0;
    bool m_sealed = false;
};

class ComputeCommandEncoder {
public:
    ComputeCommandEncoder() noexcept = default;
    ComputeCommandEncoder(const ComputeCommandEncoder&) = delete;
    ComputeCommandEncoder& operator=(const ComputeCommandEncoder&) = delete;

    [[nodiscard]] Result<void> Initialize(AllocatorContext allocator, u32 deviceEpoch,
                                          size_t streamCapacityBytes = 64u * 1024u) noexcept;
    void Reset() noexcept;

    [[nodiscard]] Result<void> SetComputePipeline(ComputePipelineHandle pipeline, u32 kernelIndex) noexcept;
    [[nodiscard]] Result<void> SetComputeBindGroup(u32 group, BindGroupHandle bindGroup,
                                                   Span<const RuntimeComputeBinding> bindings) noexcept;
    [[nodiscard]] Result<void> Dispatch(u32 groupCountX, u32 groupCountY, u32 groupCountZ, u32 logicalItemCount,
                                        u32 workgroupSizeX, u32 workgroupSizeY = 1u,
                                        u32 workgroupSizeZ = 1u) noexcept;
    [[nodiscard]] Result<void> RecordBarriers(Span<const ComputeBarrier> barriers) noexcept;
    [[nodiscard]] Result<void> CopyBufferToBuffer(BufferHandle source, u64 sourceOffset, BufferHandle destination,
                                                  u64 destinationOffset, u64 size,
                                                  bool destinationIsHostStaging = false) noexcept;
    [[nodiscard]] Result<void> BeginRenderPass(u32 passId, TextureViewHandle colorTarget) noexcept;
    [[nodiscard]] Result<void> DrawIndexedDirect(const DirectInstancedDrawDesc& desc,
                                                 u32 vertexReadDeclarationCount = 3u) noexcept;
    [[nodiscard]] Result<void> DrawIndexedIndirectSingle(const SingleIndirectDrawDesc& desc,
                                                         u32 vertexReadDeclarationCount = 2u) noexcept;
    [[nodiscard]] Result<void> EndRenderPass(u32 passId) noexcept;

    [[nodiscard]] Result<ComputeCommandBuffer> Finish() noexcept;

private:
    [[nodiscard]] Result<void> AppendRecord(ComputeCommandOp op, const void* payload, size_t payloadSize) noexcept;

    AllocatorContext m_allocator{};
    LinearArena m_arena;
    Array<ComputeBarrier> m_barriers;
    Array<RuntimeComputeBinding> m_bindings;
    u32 m_commandCount = 0;
    u32 m_deviceEpoch = 0;
    bool m_initialized = false;
    bool m_finished = false;
};

// Initial resource state & buffer descriptor registry supplied to preflight validation.
struct ComputeBufferResourceSpec {
    BufferHandle handle{};
    NormalizedBufferDesc desc{};
    ComputeStageMask initialWriterStage = ComputeStageMask::None;
    ComputeAccessMask initialWriterAccess = ComputeAccessMask::None;
    // Byte range initially written (e.g., pending host upload before dispatch).
    u64 initialWrittenOffset = 0;
    u64 initialWrittenSize = 0;
    bool requiresSynchronizationBeforeRead = false;
};

struct ComputePreflightResult {
    bool ok = false;
    ErrorCode code = ErrorCode::Ok;
    const char* message = "";
    size_t byteOffset = 0;
    u32 commandPosition = 0;
    u64 resourceHandle = 0;
    u32 parsedCommands = 0;
    u32 consumedBarriers = 0;
    u32 dispatchCount = 0;
    u32 directDrawCount = 0;
    u32 indirectDrawCount = 0;
    bool sawHostReadbackBarrier = false;
};

// Stateful cross-segment preflight tracker that carries buffer RAW/WAW/WAR
// synchronization state across multiple ComputeCommandBuffer segments in a turn.
class ComputePreflightContext {
public:
    ComputePreflightContext() noexcept = default;
    ComputePreflightContext(const ComputePreflightContext&) = delete;
    ComputePreflightContext& operator=(const ComputePreflightContext&) = delete;

    [[nodiscard]] Result<void> Initialize(AllocatorContext scratchAllocator,
                                          Span<const ComputeBufferResourceSpec> buffers) noexcept;

    [[nodiscard]] ComputePreflightResult PreflightSegment(
            const ComputeCommandBuffer& commandBuffer, const ComputeCapabilities& caps,
            Span<const ComputeKernelReflection> kernels, bool requireHostSummaryBarrier = false) noexcept;

private:
    struct SyncedRange {
        u64 offset = 0;
        u64 end = 0;
        ComputeStageMask dstStage = ComputeStageMask::None;
        ComputeAccessMask dstAccess = ComputeAccessMask::None;
    };

    struct TrackedBufferState {
        BufferHandle handle{};
        NormalizedBufferDesc desc{};
        bool hasPendingWrite = false;
        u64 writeOffset = 0;
        u64 writeEnd = 0;
        ComputeStageMask writerStage = ComputeStageMask::None;
        ComputeAccessMask writerAccess = ComputeAccessMask::None;
        FixedArray<SyncedRange, 16> syncedAfterWrite{};
        u32 syncedAfterWriteCount = 0;

        bool hasPendingRead = false;
        u64 readOffset = 0;
        u64 readEnd = 0;
        ComputeStageMask readerStage = ComputeStageMask::None;
        ComputeAccessMask readerAccess = ComputeAccessMask::None;
        ComputeStageMask syncedAfterReadDstStage = ComputeStageMask::None;
    };

    [[nodiscard]] TrackedBufferState* FindBuffer(BufferHandle handle) noexcept;

    AllocatorContext m_allocator{};
    Array<TrackedBufferState> m_trackedBuffers;
    bool m_initialized = false;
};

// Full zero-write preflight validator for a standalone ComputeCommandBuffer:
// 1. Structural stream validation (64B alignment, flags==0, zero padding, op table digest, pass scope, monotonic barrier cursor).
// 2. Reflection & binding validation per Dispatch (workgroup dims, binding match, write perms, stride, range, no RO/RW aliasing).
// 3. Explicit barrier & dependency validation across the entire stream:
//    - TransferWrite -> Compute StorageRead / UniformRead
//    - Compute StorageWrite -> Compute StorageRead / StorageWrite
//    - Compute StorageWrite -> VertexShader StorageRead (including all vertex read declarations)
//    - Compute StorageWrite -> DrawIndirect IndirectRead (validating indirect args + visible + state separately!)
//    - Compute StorageWrite -> Transfer TransferRead -> TransferWrite -> Host HostRead (for async completion summary)
// 4. Direct & single indirect draw descriptor validation (alignment, 20B range, usage, caps, vertex read declarations).
[[nodiscard]] ComputePreflightResult PreflightComputeCommandBuffer(
        AllocatorContext scratchAllocator, const ComputeCommandBuffer& commandBuffer,
        const ComputeCapabilities& caps, Span<const ComputeKernelReflection> kernels,
        Span<const ComputeBufferResourceSpec> buffers, bool requireHostSummaryBarrier = false) noexcept;

// ---- Reference Host Software Compute Executor (Null / host test harness only) ----
// Executes a preflight-validated ComputeCommandBuffer against host-backed buffers so
// P18 tests can verify exact 65-item / workgroup-64 dispatch semantics, both-side sentinels,
// direct vs single indirect draw equivalence, and async summary readback deterministically.
// Honest boundary: this proves host protocol & kernel semantics, NEVER native GPU hardware!

struct ComputeHostBufferBinding {
    BufferHandle handle{};
    u8* data = nullptr;
    u64 sizeBytes = 0;
};

struct ComputeInvocationContext {
    u32 workgroupIdX = 0;
    u32 workgroupIdY = 0;
    u32 workgroupIdZ = 0;
    u32 localIdX = 0;
    u32 localIdY = 0;
    u32 localIdZ = 0;
    u32 globalIdX = 0;
    u32 globalIdY = 0;
    u32 globalIdZ = 0;
    u32 logicalItemCount = 0;
    Span<const RuntimeComputeBinding> boundSlots{};
    Span<const ComputeHostBufferBinding> hostBuffers{};

    [[nodiscard]] u8* ResolveBufferBytes(BufferHandle handle, u64 offset, u64 sizeBytes) const noexcept {
        if (!handle.IsValid() || sizeBytes == 0u) {
            return nullptr;
        }
        for (size_t i = 0; i < hostBuffers.Size(); ++i) {
            if (hostBuffers[i].handle == handle && hostBuffers[i].data != nullptr &&
                CheckByteRangeU64(hostBuffers[i].sizeBytes, offset, sizeBytes)) {
                return hostBuffers[i].data + offset;
            }
        }
        return nullptr;
    }
};

using ComputeKernelEntryFn = void (*)(const ComputeInvocationContext& ctx, void* userData) noexcept;

struct ComputeKernelRegistration {
    u32 kernelIndex = 0;
    ComputeKernelEntryFn entry = nullptr;
    void* userData = nullptr;
};

struct RenderedInstanceRecord {
    u32 visibleIndex = 0;
    u32 payloadWord = 0;
    bool indirectPath = false;
};

struct ComputeReferenceExecutionReport {
    bool ok = false;
    ErrorCode code = ErrorCode::Ok;
    const char* message = "";
    u32 executedDispatches = 0;
    u64 executedInvocations = 0;
    u32 directDrawCapacitySubmitted = 0;
    u32 directDrawEmptyInstances = 0;
    u32 indirectDrawInstancesSubmitted = 0;
    u32 drawnValidInstances = 0;
    u64 outputPixelDigest = 0;
};

[[nodiscard]] ComputeReferenceExecutionReport ExecuteComputeReference(
        AllocatorContext allocator, const ComputeCommandBuffer& commandBuffer,
        Span<const ComputeKernelRegistration> kernelCallbacks,
        Span<const ComputeHostBufferBinding> hostBuffers,
        Array<RenderedInstanceRecord>* outRenderedInstances = nullptr) noexcept;

} // namespace nova::rhi::compute
