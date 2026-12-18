#pragma once

#include <string.h>
#include <type_traits>

#include "commands/command_stream.hpp"
#include "device/device.hpp"
#include "device/frame_preflight.hpp"
#include "device/handles.hpp"
#include "device/rhi_types.hpp"
#include "memory/allocator.hpp"
#include "memory/capacity.hpp"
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

namespace detail {

// Contiguous owning buffer for trivially copyable sealed command-buffer payloads
// so FinishInto copies each stream/metadata table in a single memcpy while
// preserving steady-state capacity reuse and zero allocation on empty tables.
template <typename T, size_t MinAlignment = alignof(T)>
class TrivialSlab {
    static_assert(std::is_trivially_copyable_v<T>, "TrivialSlab requires a trivially copyable type");
    static constexpr size_t kAlignment = MinAlignment > alignof(T) ? MinAlignment : alignof(T);
    static_assert(kAlignment != 0 && (kAlignment & (kAlignment - 1u)) == 0u,
                  "TrivialSlab alignment must be a power of two");

public:
    TrivialSlab() noexcept = default;
    explicit TrivialSlab(AllocatorContext allocator) noexcept : m_allocator(allocator) {}
    ~TrivialSlab() { Reset(); }

    TrivialSlab(const TrivialSlab&) = delete;
    TrivialSlab& operator=(const TrivialSlab&) = delete;

    TrivialSlab(TrivialSlab&& other) noexcept
        : m_allocator(other.m_allocator), m_data(other.m_data), m_size(other.m_size), m_capacity(other.m_capacity) {
        other.m_data = nullptr;
        other.m_size = 0;
        other.m_capacity = 0;
    }

    TrivialSlab& operator=(TrivialSlab&& other) noexcept {
        if (this != &other) {
            Reset();
            m_allocator = other.m_allocator;
            m_data = other.m_data;
            m_size = other.m_size;
            m_capacity = other.m_capacity;
            other.m_data = nullptr;
            other.m_size = 0;
            other.m_capacity = 0;
        }
        return *this;
    }

    void Clear() noexcept { m_size = 0; }

    void Reset() noexcept {
        if (m_data != nullptr) {
            size_t bytes = 0;
            if (m_allocator.IsValid() && CheckByteSize(m_capacity, sizeof(T), bytes)) {
                m_allocator.DeallocateRaw(m_data, bytes, kAlignment);
            }
        }
        m_data = nullptr;
        m_size = 0;
        m_capacity = 0;
    }

    [[nodiscard]] bool Reserve(size_t newCapacity) noexcept {
        if (newCapacity <= m_capacity) {
            return true;
        }
        if (!m_allocator.IsValid()) {
            return false;
        }
        size_t newBytes = 0;
        if (!CheckByteSize(newCapacity, sizeof(T), newBytes)) {
            return false;
        }
        void* raw = m_allocator.AllocateRaw(newBytes, kAlignment);
        if (raw == nullptr) {
            return false;
        }
        T* next = static_cast<T*>(raw);
        if (m_size != 0 && m_data != nullptr) {
            memcpy(next, m_data, m_size * sizeof(T));
        }
        if (m_data != nullptr) {
            size_t oldBytes = 0;
            if (CheckByteSize(m_capacity, sizeof(T), oldBytes)) {
                m_allocator.DeallocateRaw(m_data, oldBytes, kAlignment);
            }
        }
        m_data = next;
        m_capacity = newCapacity;
        return true;
    }

    [[nodiscard]] bool AssignCopy(const T* source, size_t count) noexcept {
        m_size = 0;
        if (count == 0) {
            return true;
        }
        if (source == nullptr) {
            return false;
        }
        if (count > m_capacity) {
            size_t targetCap = count;
            if (m_capacity > 0u) {
                targetCap = m_capacity;
                while (targetCap < count) {
                    if (targetCap > (static_cast<size_t>(-1) / 2u)) {
                        targetCap = count;
                        break;
                    }
                    targetCap *= 2u;
                }
            }
            if (!Reserve(targetCap)) {
                return false;
            }
        }
        memcpy(m_data, source, count * sizeof(T));
        m_size = count;
        return true;
    }

    [[nodiscard]] size_t Size() const noexcept { return m_size; }
    [[nodiscard]] size_t Capacity() const noexcept { return m_capacity; }
    [[nodiscard]] T* Data() noexcept { return m_data; }
    [[nodiscard]] const T* Data() const noexcept { return m_data; }
    [[nodiscard]] Span<const T> AsSpan() const noexcept { return Span<const T>(m_data, m_size); }

private:
    AllocatorContext m_allocator{};
    T* m_data = nullptr;
    size_t m_size = 0;
    size_t m_capacity = 0;
};

} // namespace detail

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
    [[nodiscard]] u32 FormatVersion() const noexcept { return m_formatVersion; }
    [[nodiscard]] u32 DeviceEpoch() const noexcept { return m_deviceEpoch; }
    [[nodiscard]] Span<const u8> Bytes() const noexcept { return m_bytes.AsSpan(); }
    [[nodiscard]] Span<const Barrier> Barriers() const noexcept { return m_barriers.AsSpan(); }
    [[nodiscard]] Span<const CommandUsageRecord> UsageSummary() const noexcept { return m_usage.AsSpan(); }
    [[nodiscard]] Span<const CommandReference> ReferencedHandles() const noexcept { return m_references.AsSpan(); }
    [[nodiscard]] CommandStreamReader Reader() const noexcept { return CommandStreamReader(Bytes()); }

#if NOVA_RHI_ENABLE_TEST_HOOKS
    // Test-only factory for constructing negative/synthetic sealed streams
    // (unknown op, bad payload length, bad flags, out-of-order barriers, bad tail).
    [[nodiscard]] static Result<CommandBuffer> CreateSyntheticForTest(
            AllocatorContext allocator, Span<const u8> rawBytes, Span<const Barrier> barriers,
            Span<const CommandUsageRecord> usage, Span<const CommandReference> references, u32 commandCount,
            u32 deviceEpoch, u32 formatVersion = kCommandStreamFormatVersion, bool sealed = true) noexcept;
#endif

private:
    friend class CommandEncoder;

    AllocatorContext m_allocator{};
    detail::TrivialSlab<u8, kCommandRecordAlignment> m_bytes;
    detail::TrivialSlab<Barrier> m_barriers;
    detail::TrivialSlab<CommandUsageRecord> m_usage;
    detail::TrivialSlab<CommandReference> m_references;
    u32 m_commandCount = 0;
    u32 m_formatVersion = kCommandStreamFormatVersion;
    u32 m_deviceEpoch = 0;
    u64 m_id = 0;
    u64 m_hash = 0;
    bool m_sealed = false;
};

struct SegmentedSubmitResult {
    bool ok = false;
    u32 publishedSegmentCount = 0;
    u32 failedSegmentIndex = 0;
    size_t errorByteOffset = 0;
    u32 errorCommandPosition = 0;
    Error error{};
};

class DeviceBase;

#if NOVA_RHI_ENABLE_TEST_HOOKS
struct SegmentFaultInjection {
    void (*beforeSubmit)(IDevice&, u32, void*) = nullptr;
    void* context = nullptr;
};
#endif

// Standalone command-only frame. Callers that already hold a full-frame
// reservation (including uploads) submit directly under that reservation.
[[nodiscard]] SegmentedSubmitResult SubmitCommandSegments(
        DeviceBase& device, Span<const PlannedSegmentDesc> segments, Span<SubmissionToken> outPublishedTokens
#if NOVA_RHI_ENABLE_TEST_HOOKS
        , SegmentFaultInjection injection = {}
#endif
        ) noexcept;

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
    [[nodiscard]] static Result<void> Fail(ErrorCode code, const char* message, u32 position) noexcept;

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
