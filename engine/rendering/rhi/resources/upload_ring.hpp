#pragma once

#include "device/handles.hpp"
#include "device/rhi_types.hpp"
#include "memory/allocator.hpp"
#include "sequence/array.hpp"
#include "sequence/error.hpp"
#include "sequence/span.hpp"

namespace nova::rhi {

struct UploadAllocation {
    u64 offset = 0;
    u64 sizeBytes = 0;
    u8* mapped = nullptr;

    [[nodiscard]] constexpr bool IsValid() const noexcept { return mapped != nullptr && sizeBytes != 0; }
};

// Bounded 64-bit-addressable staging ring with submission-token reclamation.
// Failed allocations never advance the cursor or disturb in-flight segments.
class UploadRing {
public:
    UploadRing() noexcept = default;
    ~UploadRing();

    UploadRing(const UploadRing&) = delete;
    UploadRing& operator=(const UploadRing&) = delete;

    [[nodiscard]] Result<void> Initialize(AllocatorContext allocator, size_t capacityBytes, uint32_t deviceEpoch,
                                          size_t maxSegments = 512) noexcept;
    void Release() noexcept;

    [[nodiscard]] Result<void> Allocate(size_t sizeBytes, size_t alignment, SubmissionToken retireAfter,
                                        UploadAllocation& out) noexcept;
    [[nodiscard]] Result<void> Retire(u64 offset, SubmissionToken token) noexcept;
    [[nodiscard]] size_t CollectCompleted(SubmissionToken completed) noexcept;

    [[nodiscard]] u32 DeviceEpoch() const noexcept { return m_epoch; }
    [[nodiscard]] size_t CapacityBytes() const noexcept { return m_capacity; }
    [[nodiscard]] size_t UsedBytes() const noexcept { return m_usedBytes; }
    [[nodiscard]] size_t FreeBytes() const noexcept { return m_capacity - m_usedBytes; }
    [[nodiscard]] size_t InFlightCount() const noexcept { return m_segments.Size(); }
    [[nodiscard]] size_t Cursor() const noexcept { return m_cursor; }
    [[nodiscard]] u64 WrapCount() const noexcept { return m_wrapCount; }
    [[nodiscard]] u64 FailureCount() const noexcept { return m_failureCount; }
    [[nodiscard]] bool IsValid() const noexcept { return m_buffer != nullptr; }
    [[nodiscard]] Span<const u8> Bytes() const noexcept { return Span<const u8>(m_buffer, m_capacity); }
    [[nodiscard]] Span<u8> MutableBytes() noexcept { return Span<u8>(m_buffer, m_capacity); }

private:
    struct Segment {
        u64 offset = 0;
        u64 sizeBytes = 0;
        SubmissionToken token{};
    };

    [[nodiscard]] bool OverlapsActive(u64 offset, u64 sizeBytes) const noexcept;

    AllocatorContext m_allocator{};
    u8* m_buffer = nullptr;
    size_t m_capacity = 0;
    u32 m_epoch = 0;
    size_t m_cursor = 0;
    size_t m_usedBytes = 0;
    u64 m_wrapCount = 0;
    u64 m_failureCount = 0;
    Array<Segment> m_segments;
};

} // namespace nova::rhi
