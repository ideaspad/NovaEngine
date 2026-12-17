#pragma once

#include <string.h>

#include "device/handles.hpp"
#include "device/rhi_types.hpp"
#include "memory/allocator.hpp"
#include "memory/linear_arena.hpp"
#include "sequence/error.hpp"
#include "sequence/span.hpp"

namespace nova::rhi {

inline constexpr u32 kMaxRenderPassColorAttachments = 4;
inline constexpr u32 kMaxDynamicOffsets = 4;

struct RenderPassColorAttachment {
    TextureViewHandle view{};
    TextureViewHandle resolveTarget{};
    LoadOp loadOp = LoadOp::Clear;
    StoreOp storeOp = StoreOp::Store;
    ColorF clearValue{};
};

struct RenderPassDepthStencilAttachment {
    TextureViewHandle view{};
    LoadOp depthLoadOp = LoadOp::Clear;
    StoreOp depthStoreOp = StoreOp::Store;
    float depthClearValue = 1.0f;
    bool depthReadOnly = false;
    LoadOp stencilLoadOp = LoadOp::Clear;
    StoreOp stencilStoreOp = StoreOp::Store;
    u8 stencilClearValue = 0;
    u8 reserved[3] = {0, 0, 0};
};

struct RenderPassDesc {
    StringView label;
    Span<const RenderPassColorAttachment> colorAttachments;
    const RenderPassDepthStencilAttachment* depthStencil = nullptr;
};

enum class CommandOp : u16 {
    BeginRenderPass = 1,
    EndRenderPass,
    SetPipeline,
    SetBindGroup,
    SetVertexBuffer,
    SetIndexBuffer,
    SetViewport,
    SetScissor,
    Draw,
    DrawIndexed,
    CopyBufferToBuffer,
    CopyBufferToTexture,
};

struct CommandRecordHeader {
    u16 op = 0;
    u16 flags = 0;
    u32 payloadSize = 0;
};
static_assert(sizeof(CommandRecordHeader) == 8, "CommandRecordHeader must be fixed 8 bytes");

struct CommandBeginRenderPassPayload {
    u32 colorCount = 0;
    u8 hasDepth = 0;
    u8 reserved[3] = {0, 0, 0};
    RenderPassColorAttachment colorAttachments[kMaxRenderPassColorAttachments]{};
    RenderPassDepthStencilAttachment depthAttachment{};
};

struct CommandEndRenderPassPayload {
    u32 passIndex = 0;
    u32 reserved = 0;
};

struct CommandSetPipelinePayload {
    RenderPipelineHandle pipeline{};
};

struct CommandSetBindGroupPayload {
    u32 group = 0;
    u32 dynamicOffsetCount = 0;
    BindGroupHandle bindGroup{};
    u64 dynamicOffsets[kMaxDynamicOffsets] = {0, 0, 0, 0};
};

struct CommandSetVertexBufferPayload {
    u32 slot = 0;
    u32 reserved = 0;
    BufferHandle buffer{};
    u64 offset = 0;
};

struct CommandSetIndexBufferPayload {
    BufferHandle buffer{};
    u64 offset = 0;
    IndexFormat format = IndexFormat::Uint16;
    u8 reserved[7] = {0, 0, 0, 0, 0, 0, 0};
};

struct CommandSetViewportPayload {
    ViewportRect viewport{};
};

struct CommandSetScissorPayload {
    Rect2D scissor{};
};

struct CommandDrawPayload {
    u32 vertexCount = 0;
    u32 instanceCount = 1;
    u32 firstVertex = 0;
    u32 firstInstance = 0;
};

struct CommandDrawIndexedPayload {
    u32 indexCount = 0;
    u32 instanceCount = 1;
    u32 firstIndex = 0;
    i32 baseVertex = 0;
    u32 firstInstance = 0;
};

struct CommandCopyBufferToBufferPayload {
    BufferHandle source{};
    BufferHandle destination{};
    u64 sourceOffset = 0;
    u64 destinationOffset = 0;
    u64 size = 0;
};

struct CommandCopyBufferToTexturePayload {
    BufferHandle buffer{};
    u64 bufferOffset = 0;
    TextureHandle texture{};
    u32 bytesPerRow = 0;
    u32 rowsPerImage = 0;
    u32 mipLevel = 0;
    u32 arrayLayer = 0;
    Origin3D origin{};
    Extent3D extent{};
};

struct BufferTextureCopy {
    BufferHandle buffer{};
    u64 bufferOffset = 0;
    u32 bytesPerRow = 0;
    u32 rowsPerImage = 0;
    TextureHandle texture{};
    u32 mipLevel = 0;
    u32 arrayLayer = 0;
    Origin3D origin{};
    Extent3D extent{};
};

// Linear Command Arena: every record starts on a 64-byte boundary and holds a
// header + op-specific payload. A failed Append never advances the cursor.
class CommandStream {
public:
    CommandStream() noexcept = default;

    [[nodiscard]] Result<void> Initialize(AllocatorContext allocator, size_t capacityBytes) noexcept;
    void Reset() noexcept;

    [[nodiscard]] Result<size_t> Append(CommandOp op, const void* payload, size_t payloadSize) noexcept;

    [[nodiscard]] bool IsValid() const noexcept { return m_arena.IsValid(); }
    [[nodiscard]] size_t CapacityBytes() const noexcept { return m_arena.CapacityBytes(); }
    [[nodiscard]] size_t UsedBytes() const noexcept { return m_arena.UsedBytes(); }
    [[nodiscard]] size_t FreeBytes() const noexcept {
        return m_arena.CapacityBytes() >= m_arena.UsedBytes() ? m_arena.CapacityBytes() - m_arena.UsedBytes() : 0;
    }
    [[nodiscard]] u32 CommandCount() const noexcept { return m_commandCount; }
    [[nodiscard]] const u8* Data() const noexcept {
        return static_cast<const u8*>(m_arena.Base());
    }
    [[nodiscard]] Span<const u8> Bytes() const noexcept { return Span<const u8>(Data(), m_arena.UsedBytes()); }
    [[nodiscard]] u64 FailureCount() const noexcept { return m_failureCount; }

private:
    LinearArena m_arena;
    u32 m_commandCount = 0;
    u64 m_failureCount = 0;
};

struct CommandRecordView {
    CommandOp op = CommandOp::BeginRenderPass;
    const void* payload = nullptr;
    size_t payloadSize = 0;
    size_t byteOffset = 0;
    u32 commandIndex = 0;

    template <typename T>
    [[nodiscard]] const T* TryAs() const noexcept {
        if (payload == nullptr || payloadSize != sizeof(T)) {
            return nullptr;
        }
        return static_cast<const T*>(payload);
    }
};

class CommandStreamReader {
public:
    explicit CommandStreamReader(Span<const u8> bytes) noexcept : m_bytes(bytes) {}

    void Reset() noexcept {
        m_offset = 0;
        m_index = 0;
    }
    [[nodiscard]] bool Next(CommandRecordView& out) noexcept;
    [[nodiscard]] size_t Offset() const noexcept { return m_offset; }
    [[nodiscard]] u32 Index() const noexcept { return m_index; }

private:
    Span<const u8> m_bytes;
    size_t m_offset = 0;
    u32 m_index = 0;
};

[[nodiscard]] inline size_t CommandRecordStride(size_t payloadSize) noexcept {
    const size_t raw = sizeof(CommandRecordHeader) + payloadSize;
    return (raw + (kCommandRecordAlignment - 1u)) & ~static_cast<size_t>(kCommandRecordAlignment - 1u);
}

[[nodiscard]] const char* CommandOpName(CommandOp op) noexcept;

} // namespace nova::rhi
