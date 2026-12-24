#pragma once

#include <stddef.h>
#include <stdint.h>
#include <string.h>
#include <type_traits>

#include "device/handles.hpp"
#include "device/rhi_types.hpp"
#include "memory/allocator.hpp"
#include "memory/linear_arena.hpp"
#include "sequence/error.hpp"
#include "sequence/span.hpp"

namespace nova::rhi {

inline constexpr u32 kMaxRenderPassColorAttachments = 4;
inline constexpr u32 kMaxDynamicOffsets = 4;
inline constexpr u32 kCommandStreamFormatVersion = 1u;
inline constexpr u32 kMaxCommandPayloadBytes = 4096u;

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
    Barriers,
};

struct CommandRecordHeader {
    u16 op = 0;
    u16 flags = 0;
    u32 payloadSize = 0;
};
static_assert(sizeof(CommandRecordHeader) == 8, "CommandRecordHeader must be fixed 8 bytes");

enum class CommandOpScope : u8 {
    OutsideRenderPass = 0,
    InsideRenderPass = 1,
};

struct CommandOpSpec {
    CommandOp op = CommandOp::BeginRenderPass;
    const char* name = "Unknown";
    u32 payloadSize = 0;
    CommandOpScope scope = CommandOpScope::OutsideRenderPass;
    bool beginsPass = false;
    bool endsPass = false;
    bool readsResources = false;
    bool writesResources = false;
};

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

struct CommandBarriersPayload {
    u32 first = 0;
    u32 count = 0;
};
static_assert(sizeof(CommandBarriersPayload) == 8, "CommandBarriersPayload must be fixed 8 bytes");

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

    [[nodiscard]] Result<void> Initialize(AllocatorContext allocator, size_t capacityBytes,
                                          u32 commandLimit = UINT32_MAX) noexcept;
    void SetCommandLimit(u32 commandLimit) noexcept { m_commandLimit = commandLimit; }
    [[nodiscard]] u32 CommandLimit() const noexcept { return m_commandLimit; }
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
    u32 m_commandLimit = UINT32_MAX;
    u64 m_failureCount = 0;
};

struct CommandRecordView {
    CommandOp op = CommandOp::BeginRenderPass;
    u16 flags = 0;
    const void* payload = nullptr;
    size_t payloadSize = 0;
    size_t byteOffset = 0;
    u32 commandIndex = 0;

    template <typename T>
    [[nodiscard]] bool ReadPayload(T& out) const noexcept {
        static_assert(std::is_trivially_copyable_v<T>, "CommandRecordView::ReadPayload requires trivially copyable T");
        if (payload == nullptr || payloadSize != sizeof(T)) {
            return false;
        }
        memcpy(&out, payload, sizeof(T));
        return true;
    }

    template <typename T>
    [[nodiscard]] const T* TryAs() const noexcept {
        static_assert(std::is_trivially_copyable_v<T>, "CommandRecordView::TryAs requires trivially copyable T");
        if (payload == nullptr || payloadSize != sizeof(T)) {
            return nullptr;
        }
        if ((reinterpret_cast<uintptr_t>(payload) % alignof(T)) != 0u) {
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
    [[nodiscard]] bool IsAtEnd() const noexcept { return m_offset == m_bytes.Size(); }
    [[nodiscard]] size_t Offset() const noexcept { return m_offset; }
    [[nodiscard]] u32 Index() const noexcept { return m_index; }

private:
    Span<const u8> m_bytes;
    size_t m_offset = 0;
    u32 m_index = 0;
};

struct CommandStreamValidationResult {
    bool ok = true;
    ErrorCode code = ErrorCode::Ok;
    const char* message = "";
    StringView messageView{};
    size_t byteOffset = 0;
    u32 commandPosition = 0;
    u32 parsedCommands = 0;
    u32 consumedBarriers = 0;
};

using CommandRecordCallback = Result<void> (*)(void* userData, const CommandRecordView& record,
                                               const CommandOpSpec& spec) noexcept;

[[nodiscard]] constexpr size_t CommandRecordStride(size_t payloadSize) noexcept {
    if (payloadSize > kMaxCommandPayloadBytes) {
        return 0u;
    }
    const size_t raw = sizeof(CommandRecordHeader) + payloadSize;
    return (raw + (kCommandRecordAlignment - 1u)) & ~static_cast<size_t>(kCommandRecordAlignment - 1u);
}

static_assert(CommandRecordStride(sizeof(CommandBarriersPayload)) == kCommandRecordAlignment,
              "CommandBarriers record must occupy a single 64-byte slot");

[[nodiscard]] const CommandOpSpec* FindCommandOpSpec(u16 rawOp) noexcept;
[[nodiscard]] inline const CommandOpSpec* FindCommandOpSpec(CommandOp op) noexcept {
    return FindCommandOpSpec(static_cast<u16>(op));
}

// Single authoritative stream pre-validator shared across DeviceBase and all backends.
// Validates 64B alignment, flags==0, known op, exact payload size, zero padding,
// render-pass scope, monotonic full-coverage barrier cursor, and optional per-record
// semantic checks before any native device write occurs.
[[nodiscard]] CommandStreamValidationResult ValidateCommandStream(
        Span<const u8> bytes, u32 expectedCommandCount, size_t barrierTableCount,
        CommandRecordCallback perRecordCheck = nullptr, void* userData = nullptr) noexcept;

[[nodiscard]] const char* CommandOpName(CommandOp op) noexcept;

inline constexpr u16 kMinCommandOpValue = static_cast<u16>(CommandOp::BeginRenderPass);
inline constexpr u16 kMaxCommandOpValue = static_cast<u16>(CommandOp::Barriers);
inline constexpr u32 kCommandOpCount = static_cast<u32>(kMaxCommandOpValue);

[[nodiscard]] constexpr bool IsKnownCommandOpRaw(u16 rawOp) noexcept {
    return rawOp >= kMinCommandOpValue && rawOp <= kMaxCommandOpValue;
}

[[nodiscard]] constexpr bool IsKnownCommandOp(CommandOp op) noexcept {
    return IsKnownCommandOpRaw(static_cast<u16>(op));
}

[[nodiscard]] constexpr bool IsKnownCommandOpScope(CommandOpScope scope) noexcept {
    return static_cast<u8>(scope) <= static_cast<u8>(CommandOpScope::InsideRenderPass);
}

[[nodiscard]] constexpr bool IsKnownLoadOpEnum(LoadOp op) noexcept {
    return static_cast<u8>(op) <= static_cast<u8>(LoadOp::Discard);
}

[[nodiscard]] constexpr bool IsKnownStoreOpEnum(StoreOp op) noexcept {
    return static_cast<u8>(op) <= static_cast<u8>(StoreOp::Discard);
}

[[nodiscard]] constexpr bool IsKnownIndexFormatEnum(IndexFormat format) noexcept {
    return static_cast<u8>(format) <= static_cast<u8>(IndexFormat::Uint32);
}

[[nodiscard]] constexpr u32 CommandOpPayloadSizeConstexpr(CommandOp op) noexcept {
    switch (op) {
        case CommandOp::BeginRenderPass: return static_cast<u32>(sizeof(CommandBeginRenderPassPayload));
        case CommandOp::EndRenderPass: return static_cast<u32>(sizeof(CommandEndRenderPassPayload));
        case CommandOp::SetPipeline: return static_cast<u32>(sizeof(CommandSetPipelinePayload));
        case CommandOp::SetBindGroup: return static_cast<u32>(sizeof(CommandSetBindGroupPayload));
        case CommandOp::SetVertexBuffer: return static_cast<u32>(sizeof(CommandSetVertexBufferPayload));
        case CommandOp::SetIndexBuffer: return static_cast<u32>(sizeof(CommandSetIndexBufferPayload));
        case CommandOp::SetViewport: return static_cast<u32>(sizeof(CommandSetViewportPayload));
        case CommandOp::SetScissor: return static_cast<u32>(sizeof(CommandSetScissorPayload));
        case CommandOp::Draw: return static_cast<u32>(sizeof(CommandDrawPayload));
        case CommandOp::DrawIndexed: return static_cast<u32>(sizeof(CommandDrawIndexedPayload));
        case CommandOp::CopyBufferToBuffer: return static_cast<u32>(sizeof(CommandCopyBufferToBufferPayload));
        case CommandOp::CopyBufferToTexture: return static_cast<u32>(sizeof(CommandCopyBufferToTexturePayload));
        case CommandOp::Barriers: return static_cast<u32>(sizeof(CommandBarriersPayload));
    }
    return 0u;
}

[[nodiscard]] constexpr bool IsValidCommandRecordHeaderBasic(const CommandRecordHeader& header) noexcept {
    if (header.flags != 0u || !IsKnownCommandOpRaw(header.op)) {
        return false;
    }
    const u32 expectedSize = CommandOpPayloadSizeConstexpr(static_cast<CommandOp>(header.op));
    return expectedSize != 0u && header.payloadSize == expectedSize &&
           header.payloadSize <= kMaxCommandPayloadBytes && CommandRecordStride(header.payloadSize) != 0u;
}

[[nodiscard]] constexpr bool IsValidCommandDrawRange(u32 first, u32 count) noexcept {
    return first <= UINT32_MAX - count;
}

[[nodiscard]] constexpr bool IsValidCommandCopyBufferRange(u64 srcOffset, u64 dstOffset, u64 size) noexcept {
    return size != 0u && srcOffset <= UINT64_MAX - size && dstOffset <= UINT64_MAX - size;
}

[[nodiscard]] constexpr bool IsValidCommandScissorRect(const Rect2D& scissor) noexcept {
    return scissor.x >= 0 && scissor.y >= 0 && scissor.width != 0u && scissor.height != 0u;
}

[[nodiscard]] constexpr bool IsValidCommandBarriersRange(const CommandBarriersPayload& payload,
                                                         size_t barrierTableCount, u32 expectedCursor) noexcept {
    return payload.count != 0u && payload.first == expectedCursor &&
           static_cast<size_t>(payload.first) <= barrierTableCount &&
           static_cast<size_t>(payload.count) <= barrierTableCount - static_cast<size_t>(payload.first);
}

// ABI / wire-layout, ownership, and constexpr validator invariants.
static_assert(sizeof(CommandOp) == sizeof(u16) && std::is_same_v<std::underlying_type_t<CommandOp>, u16>,
              "CommandOp must remain 16-bit");
static_assert(kMinCommandOpValue == 1u && kMaxCommandOpValue == 13u, "CommandOp wire range mismatch");
static_assert(sizeof(CommandOpScope) == sizeof(u8) && std::is_same_v<std::underlying_type_t<CommandOpScope>, u8>,
              "CommandOpScope must remain 8-bit");
static_assert(static_cast<u8>(CommandOpScope::OutsideRenderPass) == 0u &&
                      static_cast<u8>(CommandOpScope::InsideRenderPass) == 1u,
              "CommandOpScope enum range mismatch");
static_assert((kCommandRecordAlignment & (kCommandRecordAlignment - 1u)) == 0u && kCommandRecordAlignment == 64u,
              "kCommandRecordAlignment must remain 64-byte power of two");

static_assert(std::is_trivially_copyable_v<CommandRecordHeader> && std::is_standard_layout_v<CommandRecordHeader>,
              "CommandRecordHeader must remain trivially copyable and standard layout");
static_assert(alignof(CommandRecordHeader) == 4u && offsetof(CommandRecordHeader, op) == 0u &&
                      offsetof(CommandRecordHeader, flags) == 2u && offsetof(CommandRecordHeader, payloadSize) == 4u,
              "CommandRecordHeader wire field layout mismatch");
static_assert(std::is_trivially_copyable_v<RenderPassColorAttachment> &&
                      std::is_standard_layout_v<RenderPassColorAttachment>,
              "RenderPassColorAttachment must remain trivially copyable and standard layout");
static_assert(sizeof(RenderPassColorAttachment) == 40u && alignof(RenderPassColorAttachment) == 8u,
              "RenderPassColorAttachment ABI layout mismatch");
static_assert(std::is_trivially_copyable_v<RenderPassDepthStencilAttachment> &&
                      std::is_standard_layout_v<RenderPassDepthStencilAttachment>,
              "RenderPassDepthStencilAttachment must remain trivially copyable and standard layout");
static_assert(sizeof(RenderPassDepthStencilAttachment) == 24u && alignof(RenderPassDepthStencilAttachment) == 8u,
              "RenderPassDepthStencilAttachment ABI layout mismatch");
static_assert(std::is_trivially_copyable_v<CommandBeginRenderPassPayload> &&
                      std::is_standard_layout_v<CommandBeginRenderPassPayload>,
              "CommandBeginRenderPassPayload must remain trivially copyable and standard layout");
static_assert(sizeof(CommandBeginRenderPassPayload) == 192u && alignof(CommandBeginRenderPassPayload) == 8u,
              "CommandBeginRenderPassPayload ABI layout mismatch");
static_assert(std::is_trivially_copyable_v<CommandEndRenderPassPayload> &&
                      std::is_standard_layout_v<CommandEndRenderPassPayload>,
              "CommandEndRenderPassPayload must remain trivially copyable and standard layout");
static_assert(sizeof(CommandEndRenderPassPayload) == 8u && alignof(CommandEndRenderPassPayload) == 4u,
              "CommandEndRenderPassPayload ABI layout mismatch");
static_assert(std::is_trivially_copyable_v<CommandSetPipelinePayload> &&
                      std::is_standard_layout_v<CommandSetPipelinePayload>,
              "CommandSetPipelinePayload must remain trivially copyable and standard layout");
static_assert(sizeof(CommandSetPipelinePayload) == 8u && alignof(CommandSetPipelinePayload) == 8u,
              "CommandSetPipelinePayload ABI layout mismatch");
static_assert(std::is_trivially_copyable_v<CommandSetBindGroupPayload> &&
                      std::is_standard_layout_v<CommandSetBindGroupPayload>,
              "CommandSetBindGroupPayload must remain trivially copyable and standard layout");
static_assert(sizeof(CommandSetBindGroupPayload) == 48u && alignof(CommandSetBindGroupPayload) == 8u,
              "CommandSetBindGroupPayload ABI layout mismatch");
static_assert(std::is_trivially_copyable_v<CommandSetVertexBufferPayload> &&
                      std::is_standard_layout_v<CommandSetVertexBufferPayload>,
              "CommandSetVertexBufferPayload must remain trivially copyable and standard layout");
static_assert(sizeof(CommandSetVertexBufferPayload) == 24u && alignof(CommandSetVertexBufferPayload) == 8u,
              "CommandSetVertexBufferPayload ABI layout mismatch");
static_assert(std::is_trivially_copyable_v<CommandSetIndexBufferPayload> &&
                      std::is_standard_layout_v<CommandSetIndexBufferPayload>,
              "CommandSetIndexBufferPayload must remain trivially copyable and standard layout");
static_assert(sizeof(CommandSetIndexBufferPayload) == 24u && alignof(CommandSetIndexBufferPayload) == 8u,
              "CommandSetIndexBufferPayload ABI layout mismatch");
static_assert(std::is_trivially_copyable_v<CommandSetViewportPayload> &&
                      std::is_standard_layout_v<CommandSetViewportPayload>,
              "CommandSetViewportPayload must remain trivially copyable and standard layout");
static_assert(sizeof(CommandSetViewportPayload) == 24u && alignof(CommandSetViewportPayload) == 4u,
              "CommandSetViewportPayload ABI layout mismatch");
static_assert(std::is_trivially_copyable_v<CommandSetScissorPayload> &&
                      std::is_standard_layout_v<CommandSetScissorPayload>,
              "CommandSetScissorPayload must remain trivially copyable and standard layout");
static_assert(sizeof(CommandSetScissorPayload) == 16u && alignof(CommandSetScissorPayload) == 4u,
              "CommandSetScissorPayload ABI layout mismatch");
static_assert(std::is_trivially_copyable_v<CommandDrawPayload> && std::is_standard_layout_v<CommandDrawPayload>,
              "CommandDrawPayload must remain trivially copyable and standard layout");
static_assert(sizeof(CommandDrawPayload) == 16u && alignof(CommandDrawPayload) == 4u,
              "CommandDrawPayload ABI layout mismatch");
static_assert(std::is_trivially_copyable_v<CommandDrawIndexedPayload> &&
                      std::is_standard_layout_v<CommandDrawIndexedPayload>,
              "CommandDrawIndexedPayload must remain trivially copyable and standard layout");
static_assert(sizeof(CommandDrawIndexedPayload) == 20u && alignof(CommandDrawIndexedPayload) == 4u,
              "CommandDrawIndexedPayload ABI layout mismatch");
static_assert(std::is_trivially_copyable_v<CommandCopyBufferToBufferPayload> &&
                      std::is_standard_layout_v<CommandCopyBufferToBufferPayload>,
              "CommandCopyBufferToBufferPayload must remain trivially copyable and standard layout");
static_assert(sizeof(CommandCopyBufferToBufferPayload) == 40u && alignof(CommandCopyBufferToBufferPayload) == 8u,
              "CommandCopyBufferToBufferPayload ABI layout mismatch");
static_assert(std::is_trivially_copyable_v<CommandCopyBufferToTexturePayload> &&
                      std::is_standard_layout_v<CommandCopyBufferToTexturePayload>,
              "CommandCopyBufferToTexturePayload must remain trivially copyable and standard layout");
static_assert(sizeof(CommandCopyBufferToTexturePayload) == 64u && alignof(CommandCopyBufferToTexturePayload) == 8u,
              "CommandCopyBufferToTexturePayload ABI layout mismatch");
static_assert(std::is_trivially_copyable_v<CommandBarriersPayload> &&
                      std::is_standard_layout_v<CommandBarriersPayload>,
              "CommandBarriersPayload must remain trivially copyable and standard layout");
static_assert(alignof(CommandBarriersPayload) == 4u && offsetof(CommandBarriersPayload, first) == 0u &&
                      offsetof(CommandBarriersPayload, count) == 4u,
              "CommandBarriersPayload wire field layout mismatch");
static_assert(std::is_trivially_copyable_v<BufferTextureCopy> && std::is_standard_layout_v<BufferTextureCopy>,
              "BufferTextureCopy must remain trivially copyable and standard layout");
static_assert(sizeof(BufferTextureCopy) == 64u && alignof(BufferTextureCopy) == 8u,
              "BufferTextureCopy ABI layout mismatch");
static_assert(std::is_trivially_copyable_v<CommandRecordView> && std::is_standard_layout_v<CommandRecordView>,
              "CommandRecordView must remain trivially copyable and standard layout");
static_assert(std::is_trivially_copyable_v<CommandStreamValidationResult> &&
                      std::is_standard_layout_v<CommandStreamValidationResult>,
              "CommandStreamValidationResult must remain trivially copyable and standard layout");
static_assert(!std::is_copy_constructible_v<CommandStream> && !std::is_copy_assignable_v<CommandStream>,
              "CommandStream owns LinearArena and must be non-copyable");

static_assert(CommandRecordStride(0u) == kCommandRecordAlignment);
static_assert(CommandRecordStride(sizeof(CommandBeginRenderPassPayload)) == 256u);
static_assert(CommandRecordStride(sizeof(CommandCopyBufferToTexturePayload)) == 128u);
static_assert(CommandRecordStride(kMaxCommandPayloadBytes) == 4160u);
static_assert(CommandRecordStride(kMaxCommandPayloadBytes + 1u) == 0u);
static_assert(CommandRecordStride(SIZE_MAX) == 0u);
static_assert(IsKnownCommandOp(CommandOp::BeginRenderPass) && IsKnownCommandOp(CommandOp::Barriers));
static_assert(!IsKnownCommandOpRaw(0u) && !IsKnownCommandOpRaw(14u));
static_assert(IsValidCommandRecordHeaderBasic(
        CommandRecordHeader{static_cast<u16>(CommandOp::Draw), 0u, static_cast<u32>(sizeof(CommandDrawPayload))}));
static_assert(!IsValidCommandRecordHeaderBasic(
        CommandRecordHeader{static_cast<u16>(CommandOp::Draw), 1u, static_cast<u32>(sizeof(CommandDrawPayload))}));
static_assert(!IsValidCommandRecordHeaderBasic(CommandRecordHeader{static_cast<u16>(CommandOp::Draw), 0u, 4u}));
static_assert(IsValidCommandDrawRange(UINT32_MAX - 10u, 10u) && !IsValidCommandDrawRange(UINT32_MAX - 9u, 10u));
static_assert(IsValidCommandCopyBufferRange(0u, UINT64_MAX - 16u, 16u) &&
              !IsValidCommandCopyBufferRange(0u, UINT64_MAX - 15u, 16u) && !IsValidCommandCopyBufferRange(0u, 0u, 0u));
static_assert(IsValidCommandScissorRect(Rect2D{0, 0, 1u, 1u}) && !IsValidCommandScissorRect(Rect2D{-1, 0, 4u, 4u}) &&
              !IsValidCommandScissorRect(Rect2D{0, 0, 0u, 4u}));
static_assert(IsValidCommandBarriersRange(CommandBarriersPayload{2u, 3u}, 5u, 2u));
static_assert(!IsValidCommandBarriersRange(CommandBarriersPayload{2u, 4u}, 5u, 2u));
static_assert(!IsValidCommandBarriersRange(CommandBarriersPayload{1u, 1u}, 5u, 2u));
static_assert(!IsValidCommandBarriersRange(CommandBarriersPayload{0u, 0u}, 5u, 0u));

} // namespace nova::rhi
