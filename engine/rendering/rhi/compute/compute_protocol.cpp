#include "compute/compute_protocol.hpp"

#include <utility>

#include "hash/hash.hpp"

namespace nova::rhi::compute {

namespace {

constexpr ComputeCommandOpSpec kComputeOpSpecs[] = {
    {ComputeCommandOp::SetComputePipeline, "SetComputePipeline", static_cast<u32>(sizeof(CmdSetComputePipelinePayload)),
     ComputeCommandScope::OutsideRenderPass, false, false},
    {ComputeCommandOp::SetComputeBindGroup, "SetComputeBindGroup",
     static_cast<u32>(sizeof(CmdSetComputeBindGroupPayload)), ComputeCommandScope::OutsideRenderPass, false, false},
    {ComputeCommandOp::Dispatch, "Dispatch", static_cast<u32>(sizeof(CmdDispatchPayload)),
     ComputeCommandScope::OutsideRenderPass, false, false},
    {ComputeCommandOp::ComputeBarriers, "ComputeBarriers", static_cast<u32>(sizeof(CmdComputeBarriersPayload)),
     ComputeCommandScope::OutsideRenderPass, false, false},
    {ComputeCommandOp::CopyBufferToBuffer, "CopyBufferToBuffer", static_cast<u32>(sizeof(CmdCopyBufferToBufferPayload)),
     ComputeCommandScope::OutsideRenderPass, false, false},
    {ComputeCommandOp::BeginRenderPass, "BeginRenderPass", static_cast<u32>(sizeof(CmdComputeBeginRenderPassPayload)),
     ComputeCommandScope::OutsideRenderPass, true, false},
    {ComputeCommandOp::EndRenderPass, "EndRenderPass", static_cast<u32>(sizeof(CmdComputeEndRenderPassPayload)),
     ComputeCommandScope::InsideRenderPass, false, true},
    {ComputeCommandOp::DrawIndexedDirect, "DrawIndexedDirect", static_cast<u32>(sizeof(CmdDrawIndexedDirectPayload)),
     ComputeCommandScope::InsideRenderPass, false, false},
    {ComputeCommandOp::DrawIndexedIndirectSingle, "DrawIndexedIndirectSingle",
     static_cast<u32>(sizeof(CmdDrawIndexedIndirectSinglePayload)), ComputeCommandScope::InsideRenderPass, false,
     false},
};

static_assert(sizeof(kComputeOpSpecs) / sizeof(kComputeOpSpecs[0]) ==
                      static_cast<size_t>(ComputeCommandOp::DrawIndexedIndirectSingle),
              "kComputeOpSpecs must cover every ComputeCommandOp 1..DrawIndexedIndirectSingle");

[[nodiscard]] ComputePreflightResult FailPreflight(ErrorCode code, const char* message, size_t byteOffset,
                                                   u32 cmdPos, u64 resourceHandle, u32 parsed,
                                                   u32 consumedBarriers) noexcept {
    ComputePreflightResult r{};
    r.ok = false;
    r.code = code;
    r.message = message;
    r.byteOffset = byteOffset;
    r.commandPosition = cmdPos;
    r.resourceHandle = resourceHandle;
    r.parsedCommands = parsed;
    r.consumedBarriers = consumedBarriers;
    return r;
}

[[nodiscard]] bool RangesOverlap(u64 aOff, u64 aEnd, u64 bOff, u64 bEnd) noexcept {
    return aOff < bEnd && bOff < aEnd;
}

[[nodiscard]] constexpr bool HasAllStageMasks(ComputeStageMask set, ComputeStageMask required) noexcept {
    const u64 req = static_cast<u64>(required);
    return req != 0u && (static_cast<u64>(set) & req) == req;
}

[[nodiscard]] constexpr bool HasAllAccessMasks(ComputeAccessMask set, ComputeAccessMask required) noexcept {
    const u64 req = static_cast<u64>(required);
    return req != 0u && (static_cast<u64>(set) & req) == req;
}

[[nodiscard]] inline bool IsComputeCapableDevice(const ComputeCapabilities& caps) noexcept {
    if (IsBaseNonComputeProfile(caps.profile) || caps.backend == BackendType::WebGL2 ||
        caps.backend == BackendType::Auto || !caps.supportsComputeQueue) {
        return false;
    }
    if (caps.backend != BackendType::Null) {
        if (caps.profile == GraphicsProfile::Invalid || GraphicsBackend(caps.profile) != caps.backend) {
            return false;
        }
    }
    return true;
}

[[nodiscard]] bool IsAllZeroBytes(const u8* data, size_t count) noexcept {
    for (size_t i = 0; i < count; ++i) {
        if (data[i] != 0u) {
            return false;
        }
    }
    return true;
}

[[nodiscard]] const ComputeBindingReflection* FindKernelBinding(const ComputeKernelReflection& kernel, u32 group,
                                                                u32 binding) noexcept {
    for (size_t i = 0; i < kernel.bindings.Size(); ++i) {
        if (kernel.bindings[i].group == group && kernel.bindings[i].binding == binding) {
            return &kernel.bindings[i];
        }
    }
    return nullptr;
}

template <typename StateT>
[[nodiscard]] bool IsWriteSynchronizedFor(const StateT& state, u64 reqOff, u64 reqEnd, ComputeStageMask reqStage,
                                          ComputeAccessMask reqAccess) noexcept {
    if (!state.hasPendingWrite) {
        return true;
    }
    if (!RangesOverlap(state.writeOffset, state.writeEnd, reqOff, reqEnd)) {
        return true;
    }
    const u64 overlapOff = reqOff > state.writeOffset ? reqOff : state.writeOffset;
    const u64 overlapEnd = reqEnd < state.writeEnd ? reqEnd : state.writeEnd;
    for (u32 i = 0; i < state.syncedAfterWriteCount; ++i) {
        const auto& sr = state.syncedAfterWrite[i];
        if (sr.offset <= overlapOff && sr.end >= overlapEnd && HasAllStageMasks(sr.dstStage, reqStage) &&
            HasAllAccessMasks(sr.dstAccess, reqAccess)) {
            return true;
        }
    }
    return false;
}

template <typename StateT>
[[nodiscard]] bool IsReadSynchronizedForWrite(const StateT& state, u64 writeOff, u64 writeEnd,
                                              ComputeStageMask writerStage) noexcept {
    if (!state.hasPendingRead) {
        return true;
    }
    if (!RangesOverlap(state.readOffset, state.readEnd, writeOff, writeEnd)) {
        return true;
    }
    return HasAllStageMasks(state.syncedAfterReadDstStage, writerStage);
}

template <typename StateT>
void RecordBufferWrite(StateT& state, u64 off, u64 end, ComputeStageMask stage, ComputeAccessMask access) noexcept {
    if (!state.hasPendingWrite || (off <= state.writeOffset && end >= state.writeEnd)) {
        state.hasPendingWrite = true;
        state.writeOffset = off;
        state.writeEnd = end;
        state.writerStage = stage;
        state.writerAccess = access;
        state.syncedAfterWriteCount = 0;
    } else {
        // Preserve any disjoint unsynchronized pending write range while invalidating
        // sync records that overlap the newly written range.
        state.writeOffset = off < state.writeOffset ? off : state.writeOffset;
        state.writeEnd = end > state.writeEnd ? end : state.writeEnd;
        state.writerStage |= stage;
        state.writerAccess |= access;
        u32 keep = 0;
        for (u32 i = 0; i < state.syncedAfterWriteCount; ++i) {
            const auto& sr = state.syncedAfterWrite[i];
            if (!RangesOverlap(sr.offset, sr.end, off, end)) {
                if (keep != i) {
                    state.syncedAfterWrite[keep] = sr;
                }
                ++keep;
            }
        }
        state.syncedAfterWriteCount = keep;
    }
    if (state.hasPendingRead && off <= state.readOffset && end >= state.readEnd) {
        state.hasPendingRead = false;
        state.syncedAfterReadDstStage = ComputeStageMask::None;
    }
}

template <typename StateT>
void RecordBufferRead(StateT& state, u64 off, u64 end, ComputeStageMask stage, ComputeAccessMask access) noexcept {
    if (!state.hasPendingRead) {
        state.hasPendingRead = true;
        state.readOffset = off;
        state.readEnd = end;
        state.readerStage = stage;
        state.readerAccess = access;
        state.syncedAfterReadDstStage = ComputeStageMask::None;
    } else {
        state.readOffset = off < state.readOffset ? off : state.readOffset;
        state.readEnd = end > state.readEnd ? end : state.readEnd;
        state.readerStage |= stage;
        state.readerAccess |= access;
        state.syncedAfterReadDstStage = ComputeStageMask::None;
    }
}

template <typename StateT>
[[nodiscard]] StateT* FindTrackedBuffer(Array<StateT>& table, BufferHandle handle) noexcept {
    for (size_t i = 0; i < table.Size(); ++i) {
        StateT* entry = table.TryGet(i);
        if (entry->handle == handle) {
            return entry;
        }
    }
    return nullptr;
}

} // namespace

const ComputeCommandOpSpec* FindComputeCommandOpSpec(u16 rawOp) noexcept {
    if (rawOp < 1u || rawOp > static_cast<u16>(ComputeCommandOp::DrawIndexedIndirectSingle)) {
        return nullptr;
    }
    return &kComputeOpSpecs[rawOp - 1u];
}

u64 ComputeCommandProtocolDigest() noexcept {
    u64 acc = Hash64("nova.rhi.compute.protocol.v1", 28u, kComputeCommandStreamVersion);
    for (size_t i = 0; i < sizeof(kComputeOpSpecs) / sizeof(kComputeOpSpecs[0]); ++i) {
        const ComputeCommandOpSpec& s = kComputeOpSpecs[i];
        u64 fields[5] = {
            static_cast<u64>(s.op),
            static_cast<u64>(s.payloadSize),
            static_cast<u64>(s.scope),
            s.beginsPass ? 1u : 0u,
            s.endsPass ? 1u : 0u,
        };
        acc = Hash64(fields, sizeof(fields), acc);
        acc = Hash64(StringView(s.name), acc);
    }
    return acc;
}

Result<ComputeCommandBuffer> ComputeCommandBuffer::CreateSynthetic(
        AllocatorContext allocator, Span<const u8> rawBytes, Span<const ComputeBarrier> barriers,
        Span<const RuntimeComputeBinding> bindings, u32 commandCount, u32 deviceEpoch, u32 formatVersion,
        u64 protocolDigest) noexcept {
    if (!allocator.IsValid()) {
        return Result<ComputeCommandBuffer>::Failure(
                Error{ErrorCode::InvalidArgument, StringView("RHI.Compute.CommandBuffer"),
                      StringView("invalid allocator for synthetic compute buffer"), 1});
    }
    ComputeCommandBuffer out;
    out.m_bytes = Array<u8>(allocator);
    out.m_barriers = Array<ComputeBarrier>(allocator);
    out.m_bindings = Array<RuntimeComputeBinding>(allocator);
    if (!out.m_bytes.Reserve(rawBytes.Size()) || !out.m_barriers.Reserve(barriers.Size()) ||
        !out.m_bindings.Reserve(bindings.Size())) {
        return Result<ComputeCommandBuffer>::Failure(
                Error{ErrorCode::OutOfMemory, StringView("RHI.Compute.CommandBuffer"),
                      StringView("synthetic compute buffer allocation failed"), 2});
    }
    for (size_t i = 0; i < rawBytes.Size(); ++i) {
        (void)out.m_bytes.TryPushBack(rawBytes[i]);
    }
    for (size_t i = 0; i < barriers.Size(); ++i) {
        (void)out.m_barriers.TryPushBack(barriers[i]);
    }
    for (size_t i = 0; i < bindings.Size(); ++i) {
        (void)out.m_bindings.TryPushBack(bindings[i]);
    }
    out.m_commandCount = commandCount;
    out.m_deviceEpoch = deviceEpoch;
    out.m_formatVersion = formatVersion;
    out.m_protocolDigest = protocolDigest != 0u ? protocolDigest : ComputeCommandProtocolDigest();
    out.m_sealed = true;
    return Result<ComputeCommandBuffer>::Success(std::move(out));
}

Result<void> ComputeCommandEncoder::Initialize(AllocatorContext allocator, u32 deviceEpoch,
                                               size_t streamCapacityBytes) noexcept {
    if (!allocator.IsValid() || deviceEpoch == 0u || streamCapacityBytes < kCommandRecordAlignment) {
        return Result<void>::Failure(
                Error{ErrorCode::InvalidArgument, StringView("RHI.Compute.Encoder"),
                      StringView("invalid compute encoder initialization arguments"), 1});
    }
    m_allocator = allocator;
    m_arena = LinearArena(allocator, streamCapacityBytes, kCommandRecordAlignment);
    m_barriers = Array<ComputeBarrier>(allocator);
    m_bindings = Array<RuntimeComputeBinding>(allocator);
    if (!m_arena.IsValid() || !m_barriers.Reserve(32u) || !m_bindings.Reserve(32u)) {
        m_arena = LinearArena();
        m_barriers.Reset();
        m_bindings.Reset();
        return Result<void>::Failure(
                Error{ErrorCode::OutOfMemory, StringView("RHI.Compute.Encoder"),
                      StringView("compute encoder allocation failed"), 2});
    }
    m_commandCount = 0;
    m_deviceEpoch = deviceEpoch;
    m_initialized = true;
    m_finished = false;
    return Result<void>::Success();
}

void ComputeCommandEncoder::Reset() noexcept {
    if (m_initialized) {
        m_arena.Reset();
        m_barriers.Clear();
        m_bindings.Clear();
        m_commandCount = 0;
        m_finished = false;
    }
}

Result<void> ComputeCommandEncoder::AppendRecord(ComputeCommandOp op, const void* payload,
                                                 size_t payloadSize) noexcept {
    if (!m_initialized || m_finished) {
        return Result<void>::Failure(
                Error{ErrorCode::InvalidState, StringView("RHI.Compute.Encoder"),
                      StringView("compute encoder is not active"), 1});
    }
    const ComputeCommandOpSpec* spec = FindComputeCommandOpSpec(op);
    if (spec == nullptr || payload == nullptr || payloadSize != spec->payloadSize) {
        return Result<void>::Failure(
                Error{ErrorCode::InvalidArgument, StringView("RHI.Compute.Encoder"),
                      StringView("compute command opcode or payload size mismatch"), 2});
    }
    const size_t stride = ComputeRecordStride(payloadSize);
    if (stride == 0u) {
        return Result<void>::Failure(
                Error{ErrorCode::SizeOverflow, StringView("RHI.Compute.Encoder"),
                      StringView("compute command record stride overflow"), 3});
    }
    if (m_commandCount == UINT32_MAX) {
        return Result<void>::Failure(
                Error{ErrorCode::OutOfCapacity, StringView("RHI.Compute.Encoder"),
                      StringView("compute command count limit reached"), 5});
    }
    void* block = nullptr;
    if (!m_arena.TryAllocate(stride, kCommandRecordAlignment, block)) {
        return Result<void>::Failure(
                Error{ErrorCode::OutOfCapacity, StringView("RHI.Compute.Encoder"),
                      StringView("compute command stream arena exhausted"), 4});
    }
    ComputeCommandHeader header{};
    header.op = static_cast<u16>(op);
    header.flags = 0u;
    header.payloadSize = static_cast<u32>(payloadSize);
    memcpy(block, &header, sizeof(header));
    u8* dstPayload = static_cast<u8*>(block) + sizeof(header);
    memcpy(dstPayload, payload, payloadSize);
    const size_t used = sizeof(header) + payloadSize;
    if (used < stride) {
        memset(dstPayload + payloadSize, 0, stride - used);
    }
    ++m_commandCount;
    return Result<void>::Success();
}

Result<void> ComputeCommandEncoder::SetComputePipeline(ComputePipelineHandle pipeline, u32 kernelIndex) noexcept {
    CmdSetComputePipelinePayload p{};
    p.pipeline = pipeline;
    p.kernelIndex = kernelIndex;
    return AppendRecord(ComputeCommandOp::SetComputePipeline, &p, sizeof(p));
}

Result<void> ComputeCommandEncoder::SetComputeBindGroup(u32 group, BindGroupHandle bindGroup,
                                                        Span<const RuntimeComputeBinding> bindings) noexcept {
    if (!m_initialized || m_finished) {
        return Result<void>::Failure(
                Error{ErrorCode::InvalidState, StringView("RHI.Compute.Encoder"),
                      StringView("compute encoder is not active"), 1});
    }
    if (bindings.Size() > static_cast<size_t>(UINT32_MAX) - m_bindings.Size()) {
        return Result<void>::Failure(
                Error{ErrorCode::SizeOverflow, StringView("RHI.Compute.Encoder"),
                      StringView("compute bind group table index overflow"), 3});
    }
    if (!m_bindings.Reserve(m_bindings.Size() + bindings.Size())) {
        return Result<void>::Failure(
                Error{ErrorCode::OutOfMemory, StringView("RHI.Compute.Encoder"),
                      StringView("compute bind group table allocation failed"), 2});
    }
    const u32 start = static_cast<u32>(m_bindings.Size());
    for (size_t i = 0; i < bindings.Size(); ++i) {
        (void)m_bindings.TryPushBack(bindings[i]);
    }
    CmdSetComputeBindGroupPayload p{};
    p.group = group;
    p.bindingTableStart = start;
    p.bindingTableCount = static_cast<u32>(bindings.Size());
    p.bindGroup = bindGroup;
    const Result<void> appRes = AppendRecord(ComputeCommandOp::SetComputeBindGroup, &p, sizeof(p));
    if (appRes.IsErr()) {
        while (m_bindings.Size() > start) {
            m_bindings.PopBack();
        }
    }
    return appRes;
}

Result<void> ComputeCommandEncoder::Dispatch(u32 groupCountX, u32 groupCountY, u32 groupCountZ, u32 logicalItemCount,
                                             u32 workgroupSizeX, u32 workgroupSizeY, u32 workgroupSizeZ) noexcept {
    CmdDispatchPayload p{};
    p.groupCountX = groupCountX;
    p.groupCountY = groupCountY;
    p.groupCountZ = groupCountZ;
    p.logicalItemCount = logicalItemCount;
    p.workgroupSizeX = workgroupSizeX;
    p.workgroupSizeY = workgroupSizeY;
    p.workgroupSizeZ = workgroupSizeZ;
    return AppendRecord(ComputeCommandOp::Dispatch, &p, sizeof(p));
}

Result<void> ComputeCommandEncoder::RecordBarriers(Span<const ComputeBarrier> barriers) noexcept {
    if (!m_initialized || m_finished) {
        return Result<void>::Failure(
                Error{ErrorCode::InvalidState, StringView("RHI.Compute.Encoder"),
                      StringView("compute encoder is not active"), 1});
    }
    if (barriers.IsEmpty()) {
        return Result<void>::Failure(
                Error{ErrorCode::InvalidArgument, StringView("RHI.Compute.Encoder"),
                      StringView("RecordBarriers requires at least one barrier"), 2});
    }
    if (barriers.Size() > static_cast<size_t>(UINT32_MAX) - m_barriers.Size()) {
        return Result<void>::Failure(
                Error{ErrorCode::SizeOverflow, StringView("RHI.Compute.Encoder"),
                      StringView("compute barrier table index overflow"), 4});
    }
    if (!m_barriers.Reserve(m_barriers.Size() + barriers.Size())) {
        return Result<void>::Failure(
                Error{ErrorCode::OutOfMemory, StringView("RHI.Compute.Encoder"),
                      StringView("compute barrier table allocation failed"), 3});
    }
    const u32 first = static_cast<u32>(m_barriers.Size());
    for (size_t i = 0; i < barriers.Size(); ++i) {
        (void)m_barriers.TryPushBack(barriers[i]);
    }
    CmdComputeBarriersPayload p{};
    p.first = first;
    p.count = static_cast<u32>(barriers.Size());
    const Result<void> appRes = AppendRecord(ComputeCommandOp::ComputeBarriers, &p, sizeof(p));
    if (appRes.IsErr()) {
        while (m_barriers.Size() > first) {
            m_barriers.PopBack();
        }
    }
    return appRes;
}

Result<void> ComputeCommandEncoder::CopyBufferToBuffer(BufferHandle source, u64 sourceOffset, BufferHandle destination,
                                                       u64 destinationOffset, u64 size,
                                                       bool destinationIsHostStaging) noexcept {
    CmdCopyBufferToBufferPayload p{};
    p.source = source;
    p.destination = destination;
    p.sourceOffset = sourceOffset;
    p.destinationOffset = destinationOffset;
    p.size = size;
    p.destinationIsHostStaging = destinationIsHostStaging;
    return AppendRecord(ComputeCommandOp::CopyBufferToBuffer, &p, sizeof(p));
}

Result<void> ComputeCommandEncoder::BeginRenderPass(u32 passId, TextureViewHandle colorTarget) noexcept {
    CmdComputeBeginRenderPassPayload p{};
    p.passId = passId;
    p.colorAttachmentCount = 1u;
    p.colorTarget = colorTarget;
    return AppendRecord(ComputeCommandOp::BeginRenderPass, &p, sizeof(p));
}

Result<void> ComputeCommandEncoder::DrawIndexedDirect(const DirectInstancedDrawDesc& desc,
                                                      u32 vertexReadDeclarationCount) noexcept {
    CmdDrawIndexedDirectPayload p{};
    p.desc = desc;
    p.vertexReadDeclarationCount = vertexReadDeclarationCount;
    return AppendRecord(ComputeCommandOp::DrawIndexedDirect, &p, sizeof(p));
}

Result<void> ComputeCommandEncoder::DrawIndexedIndirectSingle(const SingleIndirectDrawDesc& desc,
                                                              u32 vertexReadDeclarationCount) noexcept {
    CmdDrawIndexedIndirectSinglePayload p{};
    p.desc = desc;
    p.vertexReadDeclarationCount = vertexReadDeclarationCount;
    return AppendRecord(ComputeCommandOp::DrawIndexedIndirectSingle, &p, sizeof(p));
}

Result<void> ComputeCommandEncoder::EndRenderPass(u32 passId) noexcept {
    CmdComputeEndRenderPassPayload p{};
    p.passId = passId;
    return AppendRecord(ComputeCommandOp::EndRenderPass, &p, sizeof(p));
}

Result<ComputeCommandBuffer> ComputeCommandEncoder::Finish() noexcept {
    if (!m_initialized || m_finished) {
        return Result<ComputeCommandBuffer>::Failure(
                Error{ErrorCode::InvalidState, StringView("RHI.Compute.Encoder"),
                      StringView("compute encoder is not initialized or already finished"), 1});
    }
    ComputeCommandBuffer out;
    out.m_bytes = Array<u8>(m_allocator);
    out.m_barriers = Array<ComputeBarrier>(m_allocator);
    out.m_bindings = Array<RuntimeComputeBinding>(m_allocator);
    const size_t usedBytes = m_arena.UsedBytes();
    if (!out.m_bytes.Reserve(usedBytes) || !out.m_barriers.Reserve(m_barriers.Size()) ||
        !out.m_bindings.Reserve(m_bindings.Size())) {
        return Result<ComputeCommandBuffer>::Failure(
                Error{ErrorCode::OutOfMemory, StringView("RHI.Compute.Encoder"),
                      StringView("failed to seal compute command buffer"), 2});
    }
    const u8* raw = static_cast<const u8*>(m_arena.Base());
    for (size_t i = 0; i < usedBytes; ++i) {
        (void)out.m_bytes.TryPushBack(raw[i]);
    }
    for (size_t i = 0; i < m_barriers.Size(); ++i) {
        (void)out.m_barriers.TryPushBack(*m_barriers.TryGet(i));
    }
    for (size_t i = 0; i < m_bindings.Size(); ++i) {
        (void)out.m_bindings.TryPushBack(*m_bindings.TryGet(i));
    }
    out.m_commandCount = m_commandCount;
    out.m_deviceEpoch = m_deviceEpoch;
    out.m_formatVersion = kComputeCommandStreamVersion;
    out.m_protocolDigest = ComputeCommandProtocolDigest();
    out.m_sealed = true;
    m_finished = true;
    return Result<ComputeCommandBuffer>::Success(std::move(out));
}

ComputePreflightContext::TrackedBufferState* ComputePreflightContext::FindBuffer(BufferHandle handle) noexcept {
    return FindTrackedBuffer(m_trackedBuffers, handle);
}

Result<void> ComputePreflightContext::Initialize(AllocatorContext scratchAllocator,
                                                 Span<const ComputeBufferResourceSpec> buffers) noexcept {
    if (!scratchAllocator.IsValid()) {
        return Result<void>::Failure(Error{ErrorCode::InvalidArgument, StringView("RHI.Compute.Preflight"),
                                           StringView("preflight requires valid scratch allocator"), 1});
    }
    m_allocator = scratchAllocator;
    m_trackedBuffers = Array<TrackedBufferState>(scratchAllocator);
    if (!m_trackedBuffers.Reserve(buffers.Size() > 0u ? buffers.Size() : 1u)) {
        m_trackedBuffers.Reset();
        m_initialized = false;
        return Result<void>::Failure(Error{ErrorCode::OutOfMemory, StringView("RHI.Compute.Preflight"),
                                           StringView("preflight buffer state table allocation failed"), 2});
    }
    for (size_t i = 0; i < buffers.Size(); ++i) {
        if (!buffers[i].handle.IsValid()) {
            m_trackedBuffers.Reset();
            m_initialized = false;
            return Result<void>::Failure(Error{ErrorCode::InvalidHandle, StringView("RHI.Compute.Preflight"),
                                               StringView("buffer resource spec contains invalid handle"),
                                               static_cast<u32>(i)});
        }
        if (buffers[i].desc.size == 0u) {
            m_trackedBuffers.Reset();
            m_initialized = false;
            return Result<void>::Failure(Error{ErrorCode::InvalidArgument, StringView("RHI.Compute.Preflight"),
                                               StringView("buffer resource spec size must be non-zero"),
                                               static_cast<u32>(i)});
        }
        if (FindTrackedBuffer(m_trackedBuffers, buffers[i].handle) != nullptr) {
            m_trackedBuffers.Reset();
            m_initialized = false;
            return Result<void>::Failure(Error{ErrorCode::DuplicateKey, StringView("RHI.Compute.Preflight"),
                                               StringView("duplicate buffer handle in preflight resource specs"),
                                               static_cast<u32>(i)});
        }
        TrackedBufferState st{};
        st.handle = buffers[i].handle;
        st.desc = buffers[i].desc;
        if (buffers[i].requiresSynchronizationBeforeRead) {
            if (buffers[i].initialWriterStage == ComputeStageMask::None ||
                buffers[i].initialWriterAccess == ComputeAccessMask::None) {
                m_trackedBuffers.Reset();
                m_initialized = false;
                return Result<void>::Failure(
                        Error{ErrorCode::InvalidArgument, StringView("RHI.Compute.Preflight"),
                              StringView("initial pending write requires non-empty stage and access masks"),
                              static_cast<u32>(i)});
            }
            u64 end = 0;
            const u64 sz = buffers[i].initialWrittenSize == 0u ? (buffers[i].desc.size - buffers[i].initialWrittenOffset)
                                                               : buffers[i].initialWrittenSize;
            if (buffers[i].initialWrittenOffset >= buffers[i].desc.size || sz == 0u ||
                !CheckedAddU64(buffers[i].initialWrittenOffset, sz, end) || end > buffers[i].desc.size) {
                m_trackedBuffers.Reset();
                m_initialized = false;
                return Result<void>::Failure(Error{ErrorCode::OutOfCapacity, StringView("RHI.Compute.Preflight"),
                                                   StringView("initial written buffer range exceeds buffer size"),
                                                   static_cast<u32>(i)});
            }
            st.hasPendingWrite = true;
            st.writeOffset = buffers[i].initialWrittenOffset;
            st.writeEnd = end;
            st.writerStage = buffers[i].initialWriterStage;
            st.writerAccess = buffers[i].initialWriterAccess;
        }
        (void)m_trackedBuffers.TryPushBack(st);
    }
    m_initialized = true;
    return Result<void>::Success();
}

ComputePreflightResult ComputePreflightContext::PreflightSegment(
        const ComputeCommandBuffer& commandBuffer, const ComputeCapabilities& caps,
        Span<const ComputeKernelReflection> kernels, bool requireHostSummaryBarrier) noexcept {
    if (!m_initialized || !m_allocator.IsValid()) {
        return FailPreflight(ErrorCode::InvalidState, "preflight context not initialized", 0u, 0u, 0u, 0u, 0u);
    }
    if (!commandBuffer.IsSealed()) {
        return FailPreflight(ErrorCode::InvalidState, "compute command buffer is not sealed", 0u, 0u, 0u, 0u, 0u);
    }
    if (commandBuffer.FormatVersion() != kComputeCommandStreamVersion ||
        commandBuffer.ProtocolDigest() != ComputeCommandProtocolDigest()) {
        return FailPreflight(ErrorCode::VersionMismatch, "compute command protocol version or digest mismatch", 0u, 0u,
                             0u, 0u, 0u);
    }
    if (caps.deviceEpoch == 0u || commandBuffer.DeviceEpoch() != caps.deviceEpoch) {
        return FailPreflight(ErrorCode::CrossContext, "compute command buffer device epoch mismatch", 0u, 0u, 0u, 0u,
                             0u);
    }
    if (!IsComputeCapableDevice(caps)) {
        return FailPreflight(ErrorCode::UnsupportedPlatform, "compute commands rejected on non-compute device", 0u, 0u,
                             0u, 0u, 0u);
    }

    Array<TrackedBufferState>& trackedBuffers = m_trackedBuffers;
    Array<RuntimeComputeBinding> activeBindings(m_allocator);
    if (!activeBindings.Reserve(kMaxDispatchBoundSlots)) {
        return FailPreflight(ErrorCode::OutOfMemory, "preflight active binding table allocation failed", 0u, 0u, 0u,
                             0u, 0u);
    }

    const Span<const u8> bytes = commandBuffer.Bytes();
    const Span<const ComputeBarrier> barrierTable = commandBuffer.Barriers();
    const Span<const RuntimeComputeBinding> bindingTable = commandBuffer.Bindings();
    const u32 minStorageAlign = caps.minStorageBufferOffsetAlignment != 0u ? caps.minStorageBufferOffsetAlignment : 4u;

    size_t offset = 0;
    u32 index = 0;
    u32 barrierCursor = 0;
    u32 bindingCursor = 0;
    bool inPass = false;
    u32 activePassId = 0;
    bool hasPipeline = false;
    u32 activeKernelIndex = kInvalidIndex32;
    u32 dispatchCount = 0;
    u32 directDrawCount = 0;
    u32 indirectDrawCount = 0;
    bool sawHostReadbackBarrier = false;

    while (offset < bytes.Size()) {
        const size_t remaining = bytes.Size() - offset;
        if (remaining < sizeof(ComputeCommandHeader)) {
            return FailPreflight(ErrorCode::InvalidArgument, "truncated compute command header", offset, index + 1u, 0u,
                                 index, barrierCursor);
        }
        ComputeCommandHeader header{};
        memcpy(&header, bytes.Data() + offset, sizeof(header));
        if (header.flags != 0u) {
            return FailPreflight(ErrorCode::InvalidArgument, "nonzero compute command record flags", offset, index + 1u,
                                 0u, index, barrierCursor);
        }
        const ComputeCommandOpSpec* spec = FindComputeCommandOpSpec(header.op);
        if (spec == nullptr) {
            return FailPreflight(ErrorCode::InvalidArgument, "unknown compute command opcode", offset, index + 1u, 0u,
                                 index, barrierCursor);
        }
        if (header.payloadSize != spec->payloadSize) {
            return FailPreflight(ErrorCode::InvalidArgument, "compute command payload size mismatch", offset,
                                 index + 1u, 0u, index, barrierCursor);
        }
        const size_t stride = ComputeRecordStride(header.payloadSize);
        if (stride == 0u || stride > remaining) {
            return FailPreflight(ErrorCode::InvalidArgument, "truncated compute command record", offset, index + 1u, 0u,
                                 index, barrierCursor);
        }
        const size_t payloadEnd = sizeof(ComputeCommandHeader) + header.payloadSize;
        for (size_t pad = payloadEnd; pad < stride; ++pad) {
            if (bytes.Data()[offset + pad] != 0u) {
                return FailPreflight(ErrorCode::InvalidArgument, "nonzero padding byte in compute command record",
                                     offset, index + 1u, 0u, index, barrierCursor);
            }
        }
        if (spec->scope == ComputeCommandScope::OutsideRenderPass && inPass) {
            return FailPreflight(ErrorCode::InvalidState, "out-of-pass compute command recorded inside render pass",
                                 offset, index + 1u, 0u, index, barrierCursor);
        }
        if (spec->scope == ComputeCommandScope::InsideRenderPass && !inPass) {
            return FailPreflight(ErrorCode::InvalidState, "render-pass draw command recorded outside render pass",
                                 offset, index + 1u, 0u, index, barrierCursor);
        }

        ComputeCommandRecordView view{};
        view.op = spec->op;
        view.flags = header.flags;
        view.payload = bytes.Data() + offset + sizeof(ComputeCommandHeader);
        view.payloadSize = header.payloadSize;
        view.byteOffset = offset;
        view.commandIndex = index;

        switch (view.op) {
            case ComputeCommandOp::SetComputePipeline: {
                CmdSetComputePipelinePayload p{};
                (void)view.ReadPayload(p);
                if (p.reserved != 0u) {
                    return FailPreflight(ErrorCode::InvalidArgument, "SetComputePipeline nonzero reserved field",
                                         offset, index + 1u, p.pipeline.value, index, barrierCursor);
                }
                if (!p.pipeline.IsValid() || p.pipeline.DeviceEpoch() != caps.deviceEpoch) {
                    return FailPreflight(ErrorCode::CrossContext, "compute pipeline handle invalid or stale epoch",
                                         offset, index + 1u, p.pipeline.value, index, barrierCursor);
                }
                if (p.kernelIndex >= kernels.Size()) {
                    return FailPreflight(ErrorCode::NotFound, "compute pipeline kernelIndex out of range", offset,
                                         index + 1u, p.pipeline.value, index, barrierCursor);
                }
                ComputeReflectionDiagnostic diag{};
                const Result<void> kr = ValidateComputeKernelReflection(kernels[p.kernelIndex], caps, &diag);
                if (kr.IsErr()) {
                    return FailPreflight(kr.Code(), diag.message, offset, index + 1u, p.pipeline.value, index,
                                         barrierCursor);
                }
                hasPipeline = true;
                activeKernelIndex = p.kernelIndex;
                break;
            }
            case ComputeCommandOp::SetComputeBindGroup: {
                CmdSetComputeBindGroupPayload p{};
                (void)view.ReadPayload(p);
                if (p.reserved != 0u) {
                    return FailPreflight(ErrorCode::InvalidArgument, "SetComputeBindGroup nonzero reserved field",
                                         offset, index + 1u, p.bindGroup.value, index, barrierCursor);
                }
                if (p.group >= kMaxComputeBindGroups || !p.bindGroup.IsValid() ||
                    p.bindGroup.DeviceEpoch() != caps.deviceEpoch) {
                    return FailPreflight(ErrorCode::InvalidHandle, "compute bind group invalid or stale epoch", offset,
                                         index + 1u, p.bindGroup.value, index, barrierCursor);
                }
                if (p.bindingTableCount > kMaxComputeBindingsPerGroup) {
                    return FailPreflight(ErrorCode::OutOfCapacity, "compute bind group exceeds max bindings per group",
                                         offset, index + 1u, p.bindGroup.value, index, barrierCursor);
                }
                if (static_cast<size_t>(p.bindingTableStart) > bindingTable.Size() ||
                    static_cast<size_t>(p.bindingTableCount) > bindingTable.Size() - p.bindingTableStart ||
                    p.bindingTableStart != bindingCursor) {
                    return FailPreflight(ErrorCode::OutOfCapacity,
                                         "compute bind group table slice out of range or out of cursor order", offset,
                                         index + 1u, p.bindGroup.value, index, barrierCursor);
                }
                // Replace any previously bound entries in this group.
                size_t writeIdx = 0;
                for (size_t i = 0; i < activeBindings.Size(); ++i) {
                    if (activeBindings[i].group != p.group) {
                        if (writeIdx != i) {
                            activeBindings[writeIdx] = activeBindings[i];
                        }
                        ++writeIdx;
                    }
                }
                while (activeBindings.Size() > writeIdx) {
                    activeBindings.PopBack();
                }
                if (!activeBindings.Reserve(activeBindings.Size() + p.bindingTableCount)) {
                    return FailPreflight(ErrorCode::OutOfMemory, "active binding table growth failed", offset,
                                         index + 1u, p.bindGroup.value, index, barrierCursor);
                }
                for (u32 i = 0; i < p.bindingTableCount; ++i) {
                    const RuntimeComputeBinding& entry = bindingTable[p.bindingTableStart + i];
                    if (entry.group != p.group) {
                        return FailPreflight(ErrorCode::InvalidArgument,
                                             "binding entry group does not match SetComputeBindGroup group", offset,
                                             index + 1u, p.bindGroup.value, index, barrierCursor);
                    }
                    if (entry.binding >= kMaxComputeBindingsPerGroup) {
                        return FailPreflight(ErrorCode::OutOfCapacity,
                                             "binding entry slot exceeds kMaxComputeBindingsPerGroup", offset,
                                             index + 1u, p.bindGroup.value, index, barrierCursor);
                    }
                    (void)activeBindings.TryPushBack(entry);
                }
                bindingCursor += p.bindingTableCount;
                break;
            }
            case ComputeCommandOp::Dispatch: {
                CmdDispatchPayload p{};
                (void)view.ReadPayload(p);
                if (p.reserved != 0u) {
                    return FailPreflight(ErrorCode::InvalidArgument, "Dispatch nonzero reserved field", offset,
                                         index + 1u, 0u, index, barrierCursor);
                }
                if (!hasPipeline || activeKernelIndex >= kernels.Size()) {
                    return FailPreflight(ErrorCode::InvalidState, "Dispatch recorded without active compute pipeline",
                                         offset, index + 1u, 0u, index, barrierCursor);
                }
                if (p.groupCountX == 0u || p.groupCountY == 0u || p.groupCountZ == 0u) {
                    return FailPreflight(ErrorCode::InvalidArgument, "Dispatch group counts must be non-zero", offset,
                                         index + 1u, 0u, index, barrierCursor);
                }
                if (p.groupCountX > caps.maxDispatchGroupsX || p.groupCountY > caps.maxDispatchGroupsY ||
                    p.groupCountZ > caps.maxDispatchGroupsZ) {
                    return FailPreflight(ErrorCode::OutOfCapacity, "Dispatch group count exceeds device limit", offset,
                                         index + 1u, 0u, index, barrierCursor);
                }
                const ComputeKernelReflection& kernel = kernels[activeKernelIndex];
                if (p.workgroupSizeX != kernel.workgroupSizeX || p.workgroupSizeY != kernel.workgroupSizeY ||
                    p.workgroupSizeZ != kernel.workgroupSizeZ) {
                    return FailPreflight(ErrorCode::IncompatibleContent,
                                         "Dispatch workgroup size mismatches active kernel reflection", offset,
                                         index + 1u, 0u, index, barrierCursor);
                }
                u64 globalX = 0;
                u64 globalY = 0;
                u64 globalZ = 0;
                if (!CheckedMulU64(p.groupCountX, p.workgroupSizeX, globalX) || globalX > UINT32_MAX ||
                    !CheckedMulU64(p.groupCountY, p.workgroupSizeY, globalY) || globalY > UINT32_MAX ||
                    !CheckedMulU64(p.groupCountZ, p.workgroupSizeZ, globalZ) || globalZ > UINT32_MAX) {
                    return FailPreflight(ErrorCode::SizeOverflow,
                                         "Dispatch groupCount * workgroupSize overflows 32-bit global invocation ID",
                                         offset, index + 1u, 0u, index, barrierCursor);
                }
                u64 totalXY = 0;
                u64 totalInvocations = 0;
                if (!CheckedMulU64(globalX, globalY, totalXY) ||
                    !CheckedMulU64(totalXY, globalZ, totalInvocations)) {
                    return FailPreflight(ErrorCode::SizeOverflow,
                                         "Dispatch total invocation count overflows 64-bit range", offset, index + 1u,
                                         0u, index, barrierCursor);
                }
                ComputeReflectionDiagnostic diag{};
                const Result<void> bindRes =
                        ValidateRuntimeBindingsAgainstKernel(kernel, activeBindings.AsSpan(), caps, &diag);
                if (bindRes.IsErr()) {
                    return FailPreflight(bindRes.Code(), diag.message, offset, index + 1u, 0u, index, barrierCursor);
                }

                // Check RAW / WAW / WAR synchronization on every bound storage/uniform buffer!
                for (size_t b = 0; b < activeBindings.Size(); ++b) {
                    const RuntimeComputeBinding& rb = activeBindings[b];
                    if (rb.isTexture) {
                        continue;
                    }
                    TrackedBufferState* st = FindTrackedBuffer(trackedBuffers, rb.bufferAccess.buffer);
                    if (st == nullptr) {
                        return FailPreflight(ErrorCode::NotFound, "bound compute storage buffer is not registered",
                                             offset, index + 1u, rb.bufferAccess.buffer.value, index, barrierCursor);
                    }
                    if (st->handle.DeviceEpoch() != caps.deviceEpoch) {
                        return FailPreflight(ErrorCode::CrossContext,
                                             "bound compute buffer belongs to stale device epoch", offset, index + 1u,
                                             rb.bufferAccess.buffer.value, index, barrierCursor);
                    }
                    const ComputeBindingReflection* reflected = FindKernelBinding(kernel, rb.group, rb.binding);
                    if (reflected != nullptr) {
                        if (reflected->kind == ComputeResourceKind::UniformBuffer) {
                            if (!HasUsage(st->desc.usage, BufferUsage::Uniform)) {
                                return FailPreflight(ErrorCode::InvalidState,
                                                     "registered uniform buffer lacks BufferUsage::Uniform", offset,
                                                     index + 1u, rb.bufferAccess.buffer.value, index, barrierCursor);
                            }
                        } else if (reflected->kind == ComputeResourceKind::ReadOnlyStorageBuffer ||
                                   reflected->kind == ComputeResourceKind::ReadWriteStorageBuffer) {
                            if (!HasUsage(st->desc.usage, BufferUsage::Storage)) {
                                return FailPreflight(ErrorCode::InvalidState,
                                                     "registered storage buffer lacks BufferUsage::Storage", offset,
                                                     index + 1u, rb.bufferAccess.buffer.value, index, barrierCursor);
                            }
                        }
                    }
                    u64 end = 0;
                    if (!CheckedAddU64(rb.bufferAccess.byteOffset, rb.bufferAccess.byteSize, end) ||
                        end > st->desc.size) {
                        return FailPreflight(ErrorCode::OutOfCapacity, "bound storage buffer range exceeds buffer size",
                                             offset, index + 1u, rb.bufferAccess.buffer.value, index, barrierCursor);
                    }
                    if (AccessModeAllowsRead(rb.bufferAccess.access)) {
                        const ComputeAccessMask readMask =
                                (reflected != nullptr && reflected->kind == ComputeResourceKind::UniformBuffer)
                                        ? ComputeAccessMask::UniformRead
                                        : (HasUsage(st->desc.usage, BufferUsage::Storage)
                                                   ? ComputeAccessMask::StorageRead
                                                   : ComputeAccessMask::UniformRead);
                        if (!IsWriteSynchronizedFor(*st, rb.bufferAccess.byteOffset, end,
                                                    ComputeStageMask::ComputeShader, readMask)) {
                            return FailPreflight(ErrorCode::InvalidState,
                                                 "missing barrier before compute storage read (RAW hazard)", offset,
                                                 index + 1u, rb.bufferAccess.buffer.value, index, barrierCursor);
                        }
                    }
                    if (AccessModeAllowsWrite(rb.bufferAccess.access)) {
                        if (!IsWriteSynchronizedFor(*st, rb.bufferAccess.byteOffset, end,
                                                    ComputeStageMask::ComputeShader, ComputeAccessMask::StorageWrite)) {
                            return FailPreflight(ErrorCode::InvalidState,
                                                 "missing barrier before compute storage write (WAW hazard)", offset,
                                                 index + 1u, rb.bufferAccess.buffer.value, index, barrierCursor);
                        }
                        if (!IsReadSynchronizedForWrite(*st, rb.bufferAccess.byteOffset, end,
                                                        ComputeStageMask::ComputeShader)) {
                            return FailPreflight(ErrorCode::InvalidState,
                                                 "missing barrier before compute storage overwrite (WAR hazard)",
                                                 offset, index + 1u, rb.bufferAccess.buffer.value, index,
                                                 barrierCursor);
                        }
                    }
                }

                // Commit post-dispatch tracked reads/writes.
                for (size_t b = 0; b < activeBindings.Size(); ++b) {
                    const RuntimeComputeBinding& rb = activeBindings[b];
                    if (rb.isTexture) {
                        continue;
                    }
                    TrackedBufferState* st = FindTrackedBuffer(trackedBuffers, rb.bufferAccess.buffer);
                    const u64 end = rb.bufferAccess.byteOffset + rb.bufferAccess.byteSize;
                    if (AccessModeAllowsWrite(rb.bufferAccess.access)) {
                        RecordBufferWrite(*st, rb.bufferAccess.byteOffset, end, ComputeStageMask::ComputeShader,
                                          ComputeAccessMask::StorageWrite);
                    } else if (AccessModeAllowsRead(rb.bufferAccess.access)) {
                        const ComputeBindingReflection* reflected = FindKernelBinding(kernel, rb.group, rb.binding);
                        const ComputeAccessMask readMask =
                                (reflected != nullptr && reflected->kind == ComputeResourceKind::UniformBuffer)
                                        ? ComputeAccessMask::UniformRead
                                        : ComputeAccessMask::StorageRead;
                        RecordBufferRead(*st, rb.bufferAccess.byteOffset, end, ComputeStageMask::ComputeShader,
                                         readMask);
                    }
                }
                ++dispatchCount;
                break;
            }
            case ComputeCommandOp::ComputeBarriers: {
                CmdComputeBarriersPayload p{};
                (void)view.ReadPayload(p);
                if (p.count == 0u || static_cast<size_t>(p.first) > barrierTable.Size() ||
                    static_cast<size_t>(p.count) > barrierTable.Size() - p.first || p.first != barrierCursor) {
                    return FailPreflight(ErrorCode::InvalidArgument,
                                         "compute barrier range invalid or out of cursor order", offset, index + 1u, 0u,
                                         index, barrierCursor);
                }
                for (u32 bi = 0; bi < p.count; ++bi) {
                    const ComputeBarrier& barrier = barrierTable[p.first + bi];
                    const Result<void> bv = ValidateComputeBarrier(barrier);
                    if (bv.IsErr()) {
                        return FailPreflight(bv.Code(), bv.GetError().message.Data(), offset, index + 1u,
                                             barrier.handle, index, barrierCursor);
                    }
                    if (BufferHandle(barrier.handle).DeviceEpoch() != caps.deviceEpoch) {
                        return FailPreflight(ErrorCode::CrossContext,
                                             "compute barrier resource handle belongs to stale device epoch", offset,
                                             index + 1u, barrier.handle, index, barrierCursor);
                    }
                    if (barrier.kind == ResourceKind::Buffer) {
                        TrackedBufferState* st = FindTrackedBuffer(trackedBuffers, BufferHandle(barrier.handle));
                        if (st == nullptr) {
                            return FailPreflight(ErrorCode::NotFound, "barrier references unregistered buffer", offset,
                                                 index + 1u, barrier.handle, index, barrierCursor);
                        }
                        const u64 bOff = barrier.bufferOffset;
                        if (bOff >= st->desc.size) {
                            return FailPreflight(ErrorCode::OutOfCapacity, "barrier buffer offset exceeds buffer size",
                                                 offset, index + 1u, barrier.handle, index, barrierCursor);
                        }
                        const u64 bSize = barrier.bufferSize == 0u ? (st->desc.size - bOff) : barrier.bufferSize;
                        u64 bEnd = 0;
                        if (bSize == 0u || !CheckedAddU64(bOff, bSize, bEnd) || bEnd > st->desc.size) {
                            return FailPreflight(ErrorCode::OutOfCapacity, "barrier buffer range exceeds buffer size",
                                                 offset, index + 1u, barrier.handle, index, barrierCursor);
                        }
                        if (st->hasPendingWrite && HasAllStageMasks(barrier.srcStageMask, st->writerStage) &&
                            HasAllAccessMasks(barrier.srcAccessMask, st->writerAccess)) {
                            if (st->syncedAfterWriteCount < st->syncedAfterWrite.Size()) {
                                SyncedRange sr{};
                                sr.offset = bOff;
                                sr.end = bEnd;
                                sr.dstStage = barrier.dstStageMask;
                                sr.dstAccess = barrier.dstAccessMask;
                                st->syncedAfterWrite[st->syncedAfterWriteCount++] = sr;
                            }
                            if (bOff <= st->writeOffset && bEnd >= st->writeEnd &&
                                HasStageMask(barrier.srcStageMask, ComputeStageMask::Transfer) &&
                                HasAccessMask(barrier.srcAccessMask, ComputeAccessMask::TransferWrite) &&
                                HasStageMask(barrier.dstStageMask, ComputeStageMask::Host) &&
                                HasAccessMask(barrier.dstAccessMask, ComputeAccessMask::HostRead)) {
                                sawHostReadbackBarrier = true;
                            }
                        }
                        if (st->hasPendingRead && bOff <= st->readOffset && bEnd >= st->readEnd &&
                            HasAllStageMasks(barrier.srcStageMask, st->readerStage)) {
                            st->syncedAfterReadDstStage |= barrier.dstStageMask;
                        }
                    }
                }
                barrierCursor += p.count;
                break;
            }
            case ComputeCommandOp::CopyBufferToBuffer: {
                CmdCopyBufferToBufferPayload p{};
                (void)view.ReadPayload(p);
                if (!IsAllZeroBytes(p.reserved, sizeof(p.reserved))) {
                    return FailPreflight(ErrorCode::InvalidArgument, "CopyBufferToBuffer nonzero reserved bytes",
                                         offset, index + 1u, p.source.value, index, barrierCursor);
                }
                if (p.size == 0u) {
                    return FailPreflight(ErrorCode::InvalidArgument, "CopyBufferToBuffer size must be non-zero", offset,
                                         index + 1u, p.source.value, index, barrierCursor);
                }
                if (!p.source.IsValid() || !p.destination.IsValid()) {
                    return FailPreflight(ErrorCode::InvalidHandle, "CopyBufferToBuffer references invalid handle",
                                         offset, index + 1u, !p.source.IsValid() ? p.source.value : p.destination.value,
                                         index, barrierCursor);
                }
                if (p.source.DeviceEpoch() != caps.deviceEpoch || p.destination.DeviceEpoch() != caps.deviceEpoch) {
                    return FailPreflight(ErrorCode::CrossContext,
                                         "CopyBufferToBuffer buffer belongs to stale device epoch", offset, index + 1u,
                                         p.source.DeviceEpoch() != caps.deviceEpoch ? p.source.value
                                                                                    : p.destination.value,
                                         index, barrierCursor);
                }
                TrackedBufferState* src = FindTrackedBuffer(trackedBuffers, p.source);
                TrackedBufferState* dst = FindTrackedBuffer(trackedBuffers, p.destination);
                if (src == nullptr || dst == nullptr) {
                    return FailPreflight(ErrorCode::NotFound, "CopyBufferToBuffer references unregistered buffer",
                                         offset, index + 1u, src == nullptr ? p.source.value : p.destination.value,
                                         index, barrierCursor);
                }
                if (!HasUsage(src->desc.usage, BufferUsage::CopySrc) ||
                    !HasUsage(dst->desc.usage, BufferUsage::CopyDst)) {
                    return FailPreflight(ErrorCode::InvalidState, "CopyBufferToBuffer missing CopySrc/CopyDst usage",
                                         offset, index + 1u, p.source.value, index, barrierCursor);
                }
                if (p.destinationIsHostStaging && !HasUsage(dst->desc.usage, BufferUsage::MapRead)) {
                    return FailPreflight(ErrorCode::InvalidState,
                                         "CopyBufferToBuffer host staging destination lacks BufferUsage::MapRead",
                                         offset, index + 1u, p.destination.value, index, barrierCursor);
                }
                u64 srcEnd = 0;
                u64 dstEnd = 0;
                if (!CheckedAddU64(p.sourceOffset, p.size, srcEnd) || srcEnd > src->desc.size ||
                    !CheckedAddU64(p.destinationOffset, p.size, dstEnd) || dstEnd > dst->desc.size) {
                    return FailPreflight(ErrorCode::OutOfCapacity, "CopyBufferToBuffer range exceeds buffer bounds",
                                         offset, index + 1u, p.source.value, index, barrierCursor);
                }
                if (p.source == p.destination && RangesOverlap(p.sourceOffset, srcEnd, p.destinationOffset, dstEnd)) {
                    return FailPreflight(ErrorCode::InvalidArgument, "CopyBufferToBuffer overlapping self-copy range",
                                         offset, index + 1u, p.source.value, index, barrierCursor);
                }
                if (!IsWriteSynchronizedFor(*src, p.sourceOffset, srcEnd, ComputeStageMask::Transfer,
                                            ComputeAccessMask::TransferRead)) {
                    return FailPreflight(ErrorCode::InvalidState,
                                         "missing barrier before CopyBufferToBuffer source read (Compute -> Transfer)",
                                         offset, index + 1u, p.source.value, index, barrierCursor);
                }
                if (!IsWriteSynchronizedFor(*dst, p.destinationOffset, dstEnd, ComputeStageMask::Transfer,
                                            ComputeAccessMask::TransferWrite) ||
                    !IsReadSynchronizedForWrite(*dst, p.destinationOffset, dstEnd, ComputeStageMask::Transfer)) {
                    return FailPreflight(ErrorCode::InvalidState,
                                         "missing barrier before CopyBufferToBuffer destination write", offset,
                                         index + 1u, p.destination.value, index, barrierCursor);
                }
                RecordBufferRead(*src, p.sourceOffset, srcEnd, ComputeStageMask::Transfer,
                                 ComputeAccessMask::TransferRead);
                RecordBufferWrite(*dst, p.destinationOffset, dstEnd, ComputeStageMask::Transfer,
                                  ComputeAccessMask::TransferWrite);
                break;
            }
            case ComputeCommandOp::BeginRenderPass: {
                CmdComputeBeginRenderPassPayload p{};
                (void)view.ReadPayload(p);
                if (p.colorAttachmentCount != 1u || p.reserved != 0u) {
                    return FailPreflight(ErrorCode::InvalidArgument,
                                         "BeginRenderPass invalid colorAttachmentCount or reserved field", offset,
                                         index + 1u, p.colorTarget.value, index, barrierCursor);
                }
                if (!p.colorTarget.IsValid() || p.colorTarget.DeviceEpoch() != caps.deviceEpoch) {
                    return FailPreflight(ErrorCode::CrossContext, "BeginRenderPass target view invalid or stale epoch",
                                         offset, index + 1u, p.colorTarget.value, index, barrierCursor);
                }
                activePassId = p.passId;
                inPass = true;
                break;
            }
            case ComputeCommandOp::EndRenderPass: {
                CmdComputeEndRenderPassPayload p{};
                (void)view.ReadPayload(p);
                if (p.reserved != 0u) {
                    return FailPreflight(ErrorCode::InvalidArgument, "EndRenderPass nonzero reserved field", offset,
                                         index + 1u, 0u, index, barrierCursor);
                }
                if (p.passId != activePassId) {
                    return FailPreflight(ErrorCode::InvalidState, "EndRenderPass passId mismatches active render pass",
                                         offset, index + 1u, 0u, index, barrierCursor);
                }
                inPass = false;
                break;
            }
            case ComputeCommandOp::DrawIndexedDirect: {
                CmdDrawIndexedDirectPayload p{};
                (void)view.ReadPayload(p);
                if (p.reserved != 0u) {
                    return FailPreflight(ErrorCode::InvalidArgument, "DrawIndexedDirect nonzero reserved field", offset,
                                         index + 1u, p.desc.stateBuffer.value, index, barrierCursor);
                }
                if (p.vertexReadDeclarationCount < 3u) {
                    return FailPreflight(ErrorCode::InvalidState,
                                         "missing required vertex-read resource declaration for direct compute draw",
                                         offset, index + 1u, p.desc.stateBuffer.value, index, barrierCursor);
                }
                TrackedBufferState* countSt = FindTrackedBuffer(trackedBuffers, p.desc.visibleCountBuffer);
                TrackedBufferState* stateSt = FindTrackedBuffer(trackedBuffers, p.desc.stateBuffer);
                TrackedBufferState* visSt = FindTrackedBuffer(trackedBuffers, p.desc.visibleIndexBuffer);
                if (countSt == nullptr || stateSt == nullptr || visSt == nullptr) {
                    return FailPreflight(ErrorCode::NotFound, "direct compute draw references unregistered buffer",
                                         offset, index + 1u, p.desc.stateBuffer.value, index, barrierCursor);
                }
                const Result<void> dv =
                        ValidateDirectInstancedDraw(p.desc, countSt->desc, stateSt->desc, visSt->desc, caps);
                if (dv.IsErr()) {
                    return FailPreflight(dv.Code(), dv.GetError().message.Data(), offset, index + 1u,
                                         p.desc.stateBuffer.value, index, barrierCursor);
                }
                if ((p.desc.stateOffset % minStorageAlign) != 0u ||
                    (p.desc.visibleIndexOffset % minStorageAlign) != 0u) {
                    return FailPreflight(ErrorCode::InvalidAlignment,
                                         "direct draw storage buffer offset violates minStorageBufferOffsetAlignment",
                                         offset, index + 1u, p.desc.stateBuffer.value, index, barrierCursor);
                }
                // Verify Compute StorageWrite -> VertexShader StorageRead on ALL 3 consumed buffers.
                if (!IsWriteSynchronizedFor(*countSt, p.desc.visibleCountOffset, p.desc.visibleCountOffset + 4u,
                                            ComputeStageMask::VertexShader, ComputeAccessMask::StorageRead)) {
                    return FailPreflight(ErrorCode::InvalidState,
                                         "missing Compute -> VertexShader barrier on visibleCountBuffer", offset,
                                         index + 1u, p.desc.visibleCountBuffer.value, index, barrierCursor);
                }
                if (!IsWriteSynchronizedFor(*stateSt, p.desc.stateOffset, p.desc.stateOffset + p.desc.stateSize,
                                            ComputeStageMask::VertexShader, ComputeAccessMask::StorageRead)) {
                    return FailPreflight(ErrorCode::InvalidState,
                                         "missing Compute -> VertexShader barrier on stateBuffer", offset, index + 1u,
                                         p.desc.stateBuffer.value, index, barrierCursor);
                }
                if (!IsWriteSynchronizedFor(*visSt, p.desc.visibleIndexOffset,
                                            p.desc.visibleIndexOffset + p.desc.visibleIndexSize,
                                            ComputeStageMask::VertexShader, ComputeAccessMask::StorageRead)) {
                    return FailPreflight(ErrorCode::InvalidState,
                                         "missing Compute -> VertexShader barrier on visibleIndexBuffer", offset,
                                         index + 1u, p.desc.visibleIndexBuffer.value, index, barrierCursor);
                }
                RecordBufferRead(*countSt, p.desc.visibleCountOffset, p.desc.visibleCountOffset + 4u,
                                 ComputeStageMask::VertexShader, ComputeAccessMask::StorageRead);
                RecordBufferRead(*stateSt, p.desc.stateOffset, p.desc.stateOffset + p.desc.stateSize,
                                 ComputeStageMask::VertexShader, ComputeAccessMask::StorageRead);
                RecordBufferRead(*visSt, p.desc.visibleIndexOffset,
                                 p.desc.visibleIndexOffset + p.desc.visibleIndexSize, ComputeStageMask::VertexShader,
                                 ComputeAccessMask::StorageRead);
                ++directDrawCount;
                break;
            }
            case ComputeCommandOp::DrawIndexedIndirectSingle: {
                CmdDrawIndexedIndirectSinglePayload p{};
                (void)view.ReadPayload(p);
                if (p.reserved != 0u) {
                    return FailPreflight(ErrorCode::InvalidArgument,
                                         "DrawIndexedIndirectSingle nonzero reserved field", offset, index + 1u,
                                         p.desc.indirectBuffer.value, index, barrierCursor);
                }
                if (p.vertexReadDeclarationCount < 2u) {
                    return FailPreflight(ErrorCode::InvalidState,
                                         "missing required vertex-read resource declaration for indirect compute draw",
                                         offset, index + 1u, p.desc.stateBuffer.value, index, barrierCursor);
                }
                TrackedBufferState* indSt = FindTrackedBuffer(trackedBuffers, p.desc.indirectBuffer);
                TrackedBufferState* stateSt = FindTrackedBuffer(trackedBuffers, p.desc.stateBuffer);
                TrackedBufferState* visSt = FindTrackedBuffer(trackedBuffers, p.desc.visibleIndexBuffer);
                if (indSt == nullptr || stateSt == nullptr || visSt == nullptr) {
                    return FailPreflight(ErrorCode::NotFound, "single indirect draw references unregistered buffer",
                                         offset, index + 1u, p.desc.indirectBuffer.value, index, barrierCursor);
                }
                const Result<void> iv =
                        ValidateSingleIndirectDraw(p.desc, indSt->desc, stateSt->desc, visSt->desc, caps);
                if (iv.IsErr()) {
                    return FailPreflight(iv.Code(), iv.GetError().message.Data(), offset, index + 1u,
                                         p.desc.indirectBuffer.value, index, barrierCursor);
                }
                if ((p.desc.stateOffset % minStorageAlign) != 0u ||
                    (p.desc.visibleIndexOffset % minStorageAlign) != 0u) {
                    return FailPreflight(ErrorCode::InvalidAlignment,
                                         "indirect draw storage buffer offset violates minStorageBufferOffsetAlignment",
                                         offset, index + 1u, p.desc.stateBuffer.value, index, barrierCursor);
                }
                // Verify ALL THREE barriers independently (particle-compute.md §5):
                // 1. Indirect args: Compute StorageWrite -> DrawIndirect IndirectRead
                // 2. Visible list:  Compute StorageWrite -> VertexShader StorageRead
                // 3. Instance state: Compute StorageWrite -> VertexShader StorageRead
                if (!IsWriteSynchronizedFor(*indSt, p.desc.indirectOffset,
                                            p.desc.indirectOffset + kDrawIndexedIndirectArgsSize,
                                            ComputeStageMask::DrawIndirect, ComputeAccessMask::IndirectRead)) {
                    return FailPreflight(ErrorCode::InvalidState,
                                         "missing Compute -> DrawIndirect IndirectRead barrier on indirectBuffer",
                                         offset, index + 1u, p.desc.indirectBuffer.value, index, barrierCursor);
                }
                if (!IsWriteSynchronizedFor(*visSt, p.desc.visibleIndexOffset,
                                            p.desc.visibleIndexOffset + p.desc.visibleIndexSize,
                                            ComputeStageMask::VertexShader, ComputeAccessMask::StorageRead)) {
                    return FailPreflight(ErrorCode::InvalidState,
                                         "missing Compute -> VertexShader StorageRead barrier on visibleIndexBuffer",
                                         offset, index + 1u, p.desc.visibleIndexBuffer.value, index, barrierCursor);
                }
                if (!IsWriteSynchronizedFor(*stateSt, p.desc.stateOffset, p.desc.stateOffset + p.desc.stateSize,
                                            ComputeStageMask::VertexShader, ComputeAccessMask::StorageRead)) {
                    return FailPreflight(ErrorCode::InvalidState,
                                         "missing Compute -> VertexShader StorageRead barrier on stateBuffer", offset,
                                         index + 1u, p.desc.stateBuffer.value, index, barrierCursor);
                }
                RecordBufferRead(*indSt, p.desc.indirectOffset, p.desc.indirectOffset + kDrawIndexedIndirectArgsSize,
                                 ComputeStageMask::DrawIndirect, ComputeAccessMask::IndirectRead);
                RecordBufferRead(*visSt, p.desc.visibleIndexOffset,
                                 p.desc.visibleIndexOffset + p.desc.visibleIndexSize, ComputeStageMask::VertexShader,
                                 ComputeAccessMask::StorageRead);
                RecordBufferRead(*stateSt, p.desc.stateOffset, p.desc.stateOffset + p.desc.stateSize,
                                 ComputeStageMask::VertexShader, ComputeAccessMask::StorageRead);
                ++indirectDrawCount;
                break;
            }
        }

        offset += stride;
        ++index;
    }

    if (inPass) {
        return FailPreflight(ErrorCode::InvalidState, "compute command stream ended with unclosed render pass",
                             bytes.Size(), index, 0u, index, barrierCursor);
    }
    if (index != commandBuffer.CommandCount()) {
        return FailPreflight(ErrorCode::InvalidState, "compute command stream count mismatch", bytes.Size(), index, 0u,
                             index, barrierCursor);
    }
    if (static_cast<size_t>(barrierCursor) != barrierTable.Size()) {
        return FailPreflight(ErrorCode::InvalidState, "compute command stream left unconsumed tail barriers",
                             bytes.Size(), index, 0u, index, barrierCursor);
    }
    if (static_cast<size_t>(bindingCursor) != bindingTable.Size()) {
        return FailPreflight(ErrorCode::InvalidState, "compute command stream left unconsumed tail bindings",
                             bytes.Size(), index, 0u, index, barrierCursor);
    }
    if (requireHostSummaryBarrier && !sawHostReadbackBarrier) {
        return FailPreflight(ErrorCode::InvalidState,
                             "missing TransferWrite -> Host HostRead barrier for async completion summary",
                             bytes.Size(), index, 0u, index, barrierCursor);
    }

    ComputePreflightResult ok{};
    ok.ok = true;
    ok.parsedCommands = index;
    ok.consumedBarriers = barrierCursor;
    ok.dispatchCount = dispatchCount;
    ok.directDrawCount = directDrawCount;
    ok.indirectDrawCount = indirectDrawCount;
    ok.sawHostReadbackBarrier = sawHostReadbackBarrier;
    return ok;
}

ComputePreflightResult PreflightComputeCommandBuffer(AllocatorContext scratchAllocator,
                                                     const ComputeCommandBuffer& commandBuffer,
                                                     const ComputeCapabilities& caps,
                                                     Span<const ComputeKernelReflection> kernels,
                                                     Span<const ComputeBufferResourceSpec> buffers,
                                                     bool requireHostSummaryBarrier) noexcept {
    ComputePreflightContext ctx;
    const Result<void> init = ctx.Initialize(scratchAllocator, buffers);
    if (init.IsErr()) {
        return FailPreflight(init.Code(), init.GetError().message.Data(), 0u, 0u, 0u, 0u, 0u);
    }
    return ctx.PreflightSegment(commandBuffer, caps, kernels, requireHostSummaryBarrier);
}

ComputeReferenceExecutionReport ExecuteComputeReference(
        AllocatorContext allocator, const ComputeCommandBuffer& commandBuffer,
        Span<const ComputeKernelRegistration> kernelCallbacks, Span<const ComputeHostBufferBinding> hostBuffers,
        Array<RenderedInstanceRecord>* outRenderedInstances) noexcept {
    ComputeReferenceExecutionReport report{};
    if (!allocator.IsValid() || !commandBuffer.IsSealed()) {
        report.code = ErrorCode::InvalidArgument;
        report.message = "invalid allocator or unsealed compute command buffer";
        return report;
    }
    if (commandBuffer.FormatVersion() != kComputeCommandStreamVersion ||
        commandBuffer.ProtocolDigest() != ComputeCommandProtocolDigest()) {
        report.code = ErrorCode::VersionMismatch;
        report.message = "compute command protocol version or digest mismatch during reference execution";
        return report;
    }

    Array<RuntimeComputeBinding> activeBindings(allocator);
    if (!activeBindings.Reserve(kMaxDispatchBoundSlots)) {
        report.code = ErrorCode::OutOfMemory;
        report.message = "reference executor binding table allocation failed";
        return report;
    }

    auto resolveHost = [&](BufferHandle h, u64 off, u64 sz) noexcept -> u8* {
        if (!h.IsValid() || sz == 0u) {
            return nullptr;
        }
        for (size_t i = 0; i < hostBuffers.Size(); ++i) {
            if (hostBuffers[i].handle == h && hostBuffers[i].data != nullptr &&
                CheckByteRangeU64(hostBuffers[i].sizeBytes, off, sz)) {
                return hostBuffers[i].data + off;
            }
        }
        return nullptr;
    };

    const Span<const u8> bytes = commandBuffer.Bytes();
    const Span<const RuntimeComputeBinding> bindingTable = commandBuffer.Bindings();
    size_t offset = 0;
    u32 activeKernelIndex = kInvalidIndex32;
    u64 pixelHash = Hash64("nova.p18.pixels.v1", 18u, 0u);

    while (offset < bytes.Size()) {
        const size_t remaining = bytes.Size() - offset;
        if (remaining < sizeof(ComputeCommandHeader)) {
            report.code = ErrorCode::InvalidArgument;
            report.message = "truncated compute command header during reference execution";
            return report;
        }
        ComputeCommandHeader header{};
        memcpy(&header, bytes.Data() + offset, sizeof(header));
        if (header.flags != 0u) {
            report.code = ErrorCode::InvalidArgument;
            report.message = "nonzero compute command flags during reference execution";
            return report;
        }
        const ComputeCommandOpSpec* spec = FindComputeCommandOpSpec(header.op);
        if (spec == nullptr || header.payloadSize != spec->payloadSize) {
            report.code = ErrorCode::InvalidArgument;
            report.message = "unknown opcode or payload size mismatch during reference execution";
            return report;
        }
        const size_t stride = ComputeRecordStride(header.payloadSize);
        if (stride == 0u || stride > remaining) {
            report.code = ErrorCode::InvalidArgument;
            report.message = "truncated compute command record during reference execution";
            return report;
        }
        ComputeCommandRecordView view{};
        view.op = spec->op;
        view.payload = bytes.Data() + offset + sizeof(ComputeCommandHeader);
        view.payloadSize = header.payloadSize;

        switch (view.op) {
            case ComputeCommandOp::SetComputePipeline: {
                CmdSetComputePipelinePayload p{};
                (void)view.ReadPayload(p);
                activeKernelIndex = p.kernelIndex;
                break;
            }
            case ComputeCommandOp::SetComputeBindGroup: {
                CmdSetComputeBindGroupPayload p{};
                (void)view.ReadPayload(p);
                if (p.group >= kMaxComputeBindGroups ||
                    static_cast<size_t>(p.bindingTableStart) > bindingTable.Size() ||
                    static_cast<size_t>(p.bindingTableCount) > bindingTable.Size() - p.bindingTableStart) {
                    report.code = ErrorCode::OutOfCapacity;
                    report.message = "reference executor bind group table slice out of range";
                    return report;
                }
                size_t writeIdx = 0;
                for (size_t i = 0; i < activeBindings.Size(); ++i) {
                    if (activeBindings[i].group != p.group) {
                        if (writeIdx != i) {
                            activeBindings[writeIdx] = activeBindings[i];
                        }
                        ++writeIdx;
                    }
                }
                while (activeBindings.Size() > writeIdx) {
                    activeBindings.PopBack();
                }
                if (!activeBindings.Reserve(activeBindings.Size() + p.bindingTableCount)) {
                    report.code = ErrorCode::OutOfMemory;
                    report.message = "reference executor binding growth failed";
                    return report;
                }
                for (u32 i = 0; i < p.bindingTableCount; ++i) {
                    (void)activeBindings.TryPushBack(bindingTable[p.bindingTableStart + i]);
                }
                break;
            }
            case ComputeCommandOp::Dispatch: {
                CmdDispatchPayload p{};
                (void)view.ReadPayload(p);
                if (p.groupCountX == 0u || p.groupCountY == 0u || p.groupCountZ == 0u ||
                    p.workgroupSizeX == 0u || p.workgroupSizeY == 0u || p.workgroupSizeZ == 0u) {
                    report.code = ErrorCode::InvalidArgument;
                    report.message = "reference executor dispatch has zero groupCount or workgroupSize";
                    return report;
                }
                u64 globalX = 0;
                u64 globalY = 0;
                u64 globalZ = 0;
                u64 totalXY = 0;
                u64 totalInv = 0;
                if (!CheckedMulU64(p.groupCountX, p.workgroupSizeX, globalX) || globalX > UINT32_MAX ||
                    !CheckedMulU64(p.groupCountY, p.workgroupSizeY, globalY) || globalY > UINT32_MAX ||
                    !CheckedMulU64(p.groupCountZ, p.workgroupSizeZ, globalZ) || globalZ > UINT32_MAX ||
                    !CheckedMulU64(globalX, globalY, totalXY) || !CheckedMulU64(totalXY, globalZ, totalInv)) {
                    report.code = ErrorCode::SizeOverflow;
                    report.message = "reference executor dispatch invocation count overflow";
                    return report;
                }
                const ComputeKernelRegistration* reg = nullptr;
                for (size_t i = 0; i < kernelCallbacks.Size(); ++i) {
                    if (kernelCallbacks[i].kernelIndex == activeKernelIndex) {
                        reg = &kernelCallbacks[i];
                        break;
                    }
                }
                if (reg == nullptr || reg->entry == nullptr) {
                    report.code = ErrorCode::NotFound;
                    report.message = "no reference compute kernel registered for active kernelIndex";
                    return report;
                }
                for (u32 gz = 0; gz < p.groupCountZ; ++gz) {
                    for (u32 gy = 0; gy < p.groupCountY; ++gy) {
                        for (u32 gx = 0; gx < p.groupCountX; ++gx) {
                            for (u32 lz = 0; lz < p.workgroupSizeZ; ++lz) {
                                for (u32 ly = 0; ly < p.workgroupSizeY; ++ly) {
                                    for (u32 lx = 0; lx < p.workgroupSizeX; ++lx) {
                                        ComputeInvocationContext ctx{};
                                        ctx.workgroupIdX = gx;
                                        ctx.workgroupIdY = gy;
                                        ctx.workgroupIdZ = gz;
                                        ctx.localIdX = lx;
                                        ctx.localIdY = ly;
                                        ctx.localIdZ = lz;
                                        ctx.globalIdX = gx * p.workgroupSizeX + lx;
                                        ctx.globalIdY = gy * p.workgroupSizeY + ly;
                                        ctx.globalIdZ = gz * p.workgroupSizeZ + lz;
                                        ctx.logicalItemCount = p.logicalItemCount;
                                        ctx.boundSlots = activeBindings.AsSpan();
                                        ctx.hostBuffers = hostBuffers;
                                        reg->entry(ctx, reg->userData);
                                        ++report.executedInvocations;
                                    }
                                }
                            }
                        }
                    }
                }
                ++report.executedDispatches;
                break;
            }
            case ComputeCommandOp::CopyBufferToBuffer: {
                CmdCopyBufferToBufferPayload p{};
                (void)view.ReadPayload(p);
                if (p.size == 0u || p.size > static_cast<u64>(SIZE_MAX)) {
                    report.code = ErrorCode::InvalidArgument;
                    report.message = "invalid host buffer copy size";
                    return report;
                }
                u64 srcEnd = 0;
                u64 dstEnd = 0;
                if (!CheckedAddU64(p.sourceOffset, p.size, srcEnd) ||
                    !CheckedAddU64(p.destinationOffset, p.size, dstEnd)) {
                    report.code = ErrorCode::OutOfCapacity;
                    report.message = "host buffer copy range overflow";
                    return report;
                }
                if (p.source == p.destination && RangesOverlap(p.sourceOffset, srcEnd, p.destinationOffset, dstEnd)) {
                    report.code = ErrorCode::InvalidArgument;
                    report.message = "host buffer copy overlapping self-copy range";
                    return report;
                }
                u8* src = resolveHost(p.source, p.sourceOffset, p.size);
                u8* dst = resolveHost(p.destination, p.destinationOffset, p.size);
                if (src == nullptr || dst == nullptr) {
                    report.code = ErrorCode::OutOfCapacity;
                    report.message = "host buffer copy out of bounds";
                    return report;
                }
                memcpy(dst, src, static_cast<size_t>(p.size));
                break;
            }
            case ComputeCommandOp::DrawIndexedDirect: {
                CmdDrawIndexedDirectPayload p{};
                (void)view.ReadPayload(p);
                if ((p.desc.visibleCountOffset % 4u) != 0u) {
                    report.code = ErrorCode::InvalidAlignment;
                    report.message = "direct draw visibleCountOffset must be 4-byte aligned";
                    return report;
                }
                const u8* countPtr = resolveHost(p.desc.visibleCountBuffer, p.desc.visibleCountOffset, 4u);
                const u8* visPtr = resolveHost(p.desc.visibleIndexBuffer, p.desc.visibleIndexOffset,
                                               p.desc.visibleIndexSize);
                const u8* statePtr = resolveHost(p.desc.stateBuffer, p.desc.stateOffset, p.desc.stateSize);
                if (countPtr == nullptr || visPtr == nullptr || statePtr == nullptr) {
                    report.code = ErrorCode::OutOfCapacity;
                    report.message = "direct draw host buffer resolution failed";
                    return report;
                }
                u32 rawValidCount = 0;
                memcpy(&rawValidCount, countPtr, sizeof(u32));
                const u32 validCount =
                        rawValidCount < p.desc.maxInstanceCapacity ? rawValidCount : p.desc.maxInstanceCapacity;
                report.directDrawCapacitySubmitted += p.desc.maxInstanceCapacity;
                for (u32 inst = 0; inst < p.desc.maxInstanceCapacity; ++inst) {
                    // Bounds-check BEFORE touching visible/state buffers (particle-compute.md §5).
                    if (inst >= validCount) {
                        ++report.directDrawEmptyInstances;
                        continue;
                    }
                    const u64 visElemOff = static_cast<u64>(inst) * sizeof(u32);
                    if (!CheckByteRangeU64(p.desc.visibleIndexSize, visElemOff, sizeof(u32))) {
                        report.code = ErrorCode::OutOfCapacity;
                        report.message = "direct draw instance index exceeded visibleIndexBuffer range";
                        return report;
                    }
                    u32 visIdx = 0;
                    memcpy(&visIdx, visPtr + static_cast<size_t>(visElemOff), sizeof(u32));
                    const u64 stateElemOff = static_cast<u64>(visIdx) * sizeof(u32);
                    if (!CheckByteRangeU64(p.desc.stateSize, stateElemOff, sizeof(u32))) {
                        report.code = ErrorCode::OutOfCapacity;
                        report.message = "direct draw visible index exceeded stateBuffer range";
                        return report;
                    }
                    u32 payloadWord = 0;
                    memcpy(&payloadWord, statePtr + static_cast<size_t>(stateElemOff), sizeof(u32));
                    u32 recordWords[2] = {visIdx, payloadWord};
                    pixelHash = Hash64(recordWords, sizeof(recordWords), pixelHash);
                    ++report.drawnValidInstances;
                    if (outRenderedInstances != nullptr) {
                        if (!outRenderedInstances->Reserve(outRenderedInstances->Size() + 1u)) {
                            report.code = ErrorCode::OutOfMemory;
                            report.message = "direct draw output instance array allocation failed";
                            return report;
                        }
                        RenderedInstanceRecord rec{};
                        rec.visibleIndex = visIdx;
                        rec.payloadWord = payloadWord;
                        rec.indirectPath = false;
                        (void)outRenderedInstances->TryPushBack(rec);
                    }
                }
                break;
            }
            case ComputeCommandOp::DrawIndexedIndirectSingle: {
                CmdDrawIndexedIndirectSinglePayload p{};
                (void)view.ReadPayload(p);
                if ((p.desc.indirectOffset % kIndirectArgsAlignment) != 0u) {
                    report.code = ErrorCode::InvalidAlignment;
                    report.message = "indirect draw indirectOffset must be 4-byte aligned";
                    return report;
                }
                const u8* indPtr = resolveHost(p.desc.indirectBuffer, p.desc.indirectOffset,
                                               kDrawIndexedIndirectArgsSize);
                const u8* visPtr = resolveHost(p.desc.visibleIndexBuffer, p.desc.visibleIndexOffset,
                                               p.desc.visibleIndexSize);
                const u8* statePtr = resolveHost(p.desc.stateBuffer, p.desc.stateOffset, p.desc.stateSize);
                if (indPtr == nullptr || visPtr == nullptr || statePtr == nullptr) {
                    report.code = ErrorCode::OutOfCapacity;
                    report.message = "indirect draw host buffer resolution failed";
                    return report;
                }
                DrawIndexedIndirectArgs args{};
                memcpy(&args, indPtr, sizeof(args));
                const Result<void> av =
                        ValidateDrawIndexedIndirectArgs(args, p.desc.expectedIndexCount, p.desc.maxVisibleCapacity);
                if (av.IsErr()) {
                    report.code = av.Code();
                    report.message = av.GetError().message.Data();
                    return report;
                }
                report.indirectDrawInstancesSubmitted += args.instanceCount;
                for (u32 inst = 0; inst < args.instanceCount; ++inst) {
                    const u64 visElemOff = static_cast<u64>(inst) * sizeof(u32);
                    if (!CheckByteRangeU64(p.desc.visibleIndexSize, visElemOff, sizeof(u32))) {
                        report.code = ErrorCode::OutOfCapacity;
                        report.message = "indirect draw instance index exceeded visibleIndexBuffer range";
                        return report;
                    }
                    u32 visIdx = 0;
                    memcpy(&visIdx, visPtr + static_cast<size_t>(visElemOff), sizeof(u32));
                    const u64 stateElemOff = static_cast<u64>(visIdx) * sizeof(u32);
                    if (!CheckByteRangeU64(p.desc.stateSize, stateElemOff, sizeof(u32))) {
                        report.code = ErrorCode::OutOfCapacity;
                        report.message = "indirect draw visible index exceeded stateBuffer range";
                        return report;
                    }
                    u32 payloadWord = 0;
                    memcpy(&payloadWord, statePtr + static_cast<size_t>(stateElemOff), sizeof(u32));
                    u32 recordWords[2] = {visIdx, payloadWord};
                    pixelHash = Hash64(recordWords, sizeof(recordWords), pixelHash);
                    ++report.drawnValidInstances;
                    if (outRenderedInstances != nullptr) {
                        if (!outRenderedInstances->Reserve(outRenderedInstances->Size() + 1u)) {
                            report.code = ErrorCode::OutOfMemory;
                            report.message = "indirect draw output instance array allocation failed";
                            return report;
                        }
                        RenderedInstanceRecord rec{};
                        rec.visibleIndex = visIdx;
                        rec.payloadWord = payloadWord;
                        rec.indirectPath = true;
                        (void)outRenderedInstances->TryPushBack(rec);
                    }
                }
                break;
            }
            case ComputeCommandOp::ComputeBarriers:
            case ComputeCommandOp::BeginRenderPass:
            case ComputeCommandOp::EndRenderPass:
                break;
        }
        offset += stride;
    }

    report.ok = true;
    report.outputPixelDigest = pixelHash;
    return report;
}

} // namespace nova::rhi::compute
