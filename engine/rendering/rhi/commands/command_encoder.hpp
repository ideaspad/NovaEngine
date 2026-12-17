#pragma once

#include "commands/command_stream.hpp"
#include "device/device.hpp"
#include "device/handles.hpp"
#include "device/rhi_types.hpp"
#include "memory/allocator.hpp"
#include "sequence/array.hpp"
#include "sequence/error.hpp"
#include "sequence/span.hpp"
#include "sync/resource_state.hpp"

namespace nova::rhi {

inline constexpr u32 kEncoderMaxBindGroups = 8;
inline constexpr u32 kEncoderMaxVertexBuffers = 8;

struct CommandUsageRecord {
    ResourceKind kind = ResourceKind::Buffer;
    u64 handle = 0;
    u64 offset = 0;
    u64 sizeBytes = 0;
    bool reads = false;
    bool writes = false;
};

struct CommandReference {
    ResourceKind kind = ResourceKind::Buffer;
    u64 handle = 0;
};

class CommandBuffer {
public:
    CommandBuffer() noexcept = default;
    ~CommandBuffer() = default;
    CommandBuffer(const CommandBuffer&) = delete;
    CommandBuffer& operator=(const CommandBuffer&) = delete;
    CommandBuffer(CommandBuffer&&) noexcept = default;
    CommandBuffer& operator=(CommandBuffer&&) noexcept = default;

    [[nodiscard]] bool IsSealed() const noexcept { return m_sealed; }
    [[nodiscard]] bool IsEmpty() const noexcept { return m_commandCount == 0; }
    [[nodiscard]] u32 CommandCount() const noexcept { return m_commandCount; }
    [[nodiscard]] u64 Id() const noexcept { return m_id; }
    [[nodiscard]] u64 Hash() const noexcept { return m_hash; }
    [[nodiscard]] Span<const u8> Bytes() const noexcept { return m_bytes.AsSpan(); }
    [[nodiscard]] Span<const Barrier> Barriers() const noexcept { return m_barriers.AsSpan(); }
    [[nodiscard]] Span<const CommandUsageRecord> UsageSummary() const noexcept { return m_usage.AsSpan(); }
    [[nodiscard]] Span<const CommandReference> ReferencedHandles() const noexcept { return m_references.AsSpan(); }
    [[nodiscard]] CommandStreamReader Reader() const noexcept { return CommandStreamReader(Bytes()); }

private:
    friend class CommandEncoder;

    AllocatorContext m_allocator{};
    Array<u8> m_bytes;
    Array<Barrier> m_barriers;
    Array<CommandUsageRecord> m_usage;
    Array<CommandReference> m_references;
    u32 m_commandCount = 0;
    u64 m_id = 0;
    u64 m_hash = 0;
    bool m_sealed = false;
};

class CommandEncoder {
public:
    CommandEncoder() noexcept = default;
    ~CommandEncoder() = default;
    CommandEncoder(const CommandEncoder&) = delete;
    CommandEncoder& operator=(const CommandEncoder&) = delete;
    CommandEncoder(CommandEncoder&&) noexcept = default;
    CommandEncoder& operator=(CommandEncoder&&) noexcept = default;

    [[nodiscard]] Result<void> Initialize(IDevice& device, AllocatorContext allocator,
                                          const CommandEncoderDescriptor& desc = CommandEncoderDescriptor{}) noexcept;

    [[nodiscard]] bool IsInitialized() const noexcept { return m_initialized; }
    [[nodiscard]] bool IsFinished() const noexcept { return m_finished; }
    [[nodiscard]] bool InRenderPass() const noexcept { return m_inPass; }
    [[nodiscard]] u32 PassIndex() const noexcept { return m_activePassIndex; }
    [[nodiscard]] u32 PassCount() const noexcept { return m_passIndex; }
    [[nodiscard]] u32 CommandCount() const noexcept { return m_stream.CommandCount(); }
    [[nodiscard]] Span<const u8> EncodedBytes() const noexcept { return m_stream.Bytes(); }
    [[nodiscard]] size_t UsageCount() const noexcept { return m_usage.Size(); }
    [[nodiscard]] Span<const CommandUsageRecord> UsageSummary() const noexcept { return m_usage.AsSpan(); }
    [[nodiscard]] Span<const Barrier> Barriers() const noexcept { return m_barriers.AsSpan(); }
    [[nodiscard]] bool HasPipeline() const noexcept { return m_hasPipeline; }
    [[nodiscard]] RenderPipelineHandle CurrentPipeline() const noexcept { return m_pipeline; }

    [[nodiscard]] Result<void> BeginRenderPass(const RenderPassDesc& desc) noexcept;
    [[nodiscard]] Result<void> EndRenderPass() noexcept;
    [[nodiscard]] Result<void> SetPipeline(RenderPipelineHandle pipeline) noexcept;
    [[nodiscard]] Result<void> SetBindGroup(u32 group, BindGroupHandle bindGroup,
                                            Span<const u32> dynamicOffsets = Span<const u32>()) noexcept;
    [[nodiscard]] Result<void> SetVertexBuffer(u32 slot, BufferHandle buffer, u64 offset = 0) noexcept;
    [[nodiscard]] Result<void> SetIndexBuffer(BufferHandle buffer, IndexFormat format, u64 offset = 0) noexcept;
    [[nodiscard]] Result<void> SetViewport(const ViewportRect& viewport) noexcept;
    [[nodiscard]] Result<void> SetScissor(const Rect2D& scissor) noexcept;
    [[nodiscard]] Result<void> Draw(u32 vertexCount, u32 instanceCount = 1, u32 firstVertex = 0,
                                    u32 firstInstance = 0) noexcept;
    [[nodiscard]] Result<void> DrawIndexed(u32 indexCount, u32 instanceCount = 1, u32 firstIndex = 0,
                                           i32 baseVertex = 0, u32 firstInstance = 0) noexcept;
    [[nodiscard]] Result<void> CopyBufferToBuffer(BufferHandle source, u64 sourceOffset, BufferHandle destination,
                                                  u64 destinationOffset, u64 size) noexcept;
    [[nodiscard]] Result<void> CopyBufferToTexture(const BufferTextureCopy& copy) noexcept;
    [[nodiscard]] Result<void> RecordBarriers(Span<const Barrier> barriers) noexcept;
    [[nodiscard]] Result<void> FinishInto(CommandBuffer& out) noexcept;
    [[nodiscard]] Result<CommandBuffer> Finish() noexcept;
    void Abort() noexcept;

private:
    struct VertexBinding {
        BufferHandle buffer{};
        u64 offset = 0;
        u64 size = 0;
        bool bound = false;
    };
    struct IndexBinding {
        BufferHandle buffer{};
        u64 offset = 0;
        IndexFormat format = IndexFormat::Uint16;
        u64 size = 0;
        bool bound = false;
    };

    [[nodiscard]] Result<void> EnsureOperational() const noexcept;
    [[nodiscard]] Result<void> EnsureInPass() const noexcept;
    [[nodiscard]] Result<void> ValidateBoundBindGroups(const RenderPipelineInfo& info) const noexcept;
    [[nodiscard]] Result<void> ValidateVertexInputForDraw(const RenderPipelineInfo& info, u32 firstVertex,
                                                          u32 firstInstance, u32 vertexCount,
                                                          u32 instanceCount) noexcept;
    void RecordUsage(ResourceKind kind, u64 handle, u64 offset, u64 sizeBytes, bool reads, bool writes) noexcept;
    void RecordReference(ResourceKind kind, u64 handle) noexcept;
    void RecordBindGroupUsages(BindGroupHandle bindGroup) noexcept;
    void ResetPassState() noexcept;
    [[nodiscard]] u32 NextPosition() const noexcept { return m_stream.CommandCount() + 1u; }
    [[nodiscard]] static Result<void> Fail(ErrorCode code, const char* message, u32 position) noexcept {
        return Result<void>::Failure(Error{code, StringView("RHI.CommandEncoder"), StringView(message), position});
    }

    IDevice* m_device = nullptr;
    AllocatorContext m_allocator{};
    CommandStream m_stream;
    Array<CommandUsageRecord> m_usage;
    Array<Barrier> m_barriers;
    Array<CommandReference> m_references;
    bool m_initialized = false;
    bool m_finished = false;
    bool m_inPass = false;
    u32 m_passIndex = 0;
    u32 m_activePassIndex = 0;
    u32 m_activeColorCount = 0;
    bool m_activeHasDepth = false;
    u32 m_targetSampleCount = 1;
    Extent2D m_targetExtent{};
    Format m_colorFormats[kMaxRenderPassColorAttachments]{};
    Format m_depthFormat = Format::Undefined;
    RenderPipelineHandle m_pipeline{};
    bool m_hasPipeline = false;
    BindGroupHandle m_bindGroups[kEncoderMaxBindGroups]{};
    bool m_bindGroupBound[kEncoderMaxBindGroups]{};
    VertexBinding m_vertexBuffers[kEncoderMaxVertexBuffers]{};
    IndexBinding m_indexBuffer{};
    ViewportRect m_viewport{};
    Rect2D m_scissor{};
};

} // namespace nova::rhi
