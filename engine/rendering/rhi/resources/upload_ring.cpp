#include "resources/upload_ring.hpp"

#include "memory/capacity.hpp"

namespace nova::rhi {

UploadRing::~UploadRing() { Release(); }

Result<void> UploadRing::Initialize(AllocatorContext allocator, size_t capacityBytes, uint32_t deviceEpoch,
                                    size_t maxSegments) noexcept {
    Release();
    if (!allocator.IsValid() || capacityBytes == 0 || maxSegments == 0 || deviceEpoch == 0 ||
        deviceEpoch > kHandleEpochMask) {
        return Result<void>::Failure(
                Error{ErrorCode::InvalidArgument, StringView("RHI.UploadRing"), StringView("invalid ring parameters"), 1});
    }
    u8* buffer = static_cast<u8*>(allocator.AllocateRaw(capacityBytes, 64));
    if (buffer == nullptr) {
        return Result<void>::Failure(
                Error{ErrorCode::OutOfMemory, StringView("RHI.UploadRing"), StringView("ring allocation failed"), 2});
    }
    m_segments = Array<Segment>(allocator);
    if (!m_segments.Reserve(maxSegments)) {
        allocator.DeallocateRaw(buffer, capacityBytes, 64);
        m_segments = Array<Segment>();
        return Result<void>::Failure(
                Error{ErrorCode::OutOfMemory, StringView("RHI.UploadRing"), StringView("segment table allocation failed"), 3});
    }
    m_allocator = allocator;
    m_buffer = buffer;
    m_capacity = capacityBytes;
    m_epoch = deviceEpoch;
    m_cursor = 0;
    m_usedBytes = 0;
    m_wrapCount = 0;
    m_failureCount = 0;
    return Result<void>::Success();
}

void UploadRing::Release() noexcept {
    if (m_buffer != nullptr) {
        if (m_allocator.IsValid()) {
            m_allocator.DeallocateRaw(m_buffer, m_capacity, 64);
        }
    }
    m_buffer = nullptr;
    m_capacity = 0;
    m_cursor = 0;
    m_usedBytes = 0;
    m_epoch = 0;
    m_segments.Reset();
    m_allocator = AllocatorContext{};
}

bool UploadRing::OverlapsActive(u64 offset, u64 sizeBytes) const noexcept {
    const u64 end = offset + sizeBytes;
    for (size_t i = 0; i < m_segments.Size(); ++i) {
        const Segment* segment = m_segments.TryGet(i);
        const u64 segmentEnd = segment->offset + segment->sizeBytes;
        if (offset < segmentEnd && segment->offset < end) {
            return true;
        }
    }
    return false;
}

Result<void> UploadRing::Allocate(size_t sizeBytes, size_t alignment, SubmissionToken retireAfter,
                                  UploadAllocation& out) noexcept {
    if (m_buffer == nullptr) {
        ++m_failureCount;
        return Result<void>::Failure(
                Error{ErrorCode::InvalidState, StringView("RHI.UploadRing"), StringView("ring not initialized"), 1});
    }
    if (sizeBytes == 0 || !IsPowerOfTwo(alignment) || alignment > 65536u) {
        ++m_failureCount;
        return Result<void>::Failure(
                Error{ErrorCode::InvalidArgument, StringView("RHI.UploadRing"), StringView("invalid size or alignment"), 2});
    }
    if (retireAfter.value == 0 && retireAfter.epoch != 0) {
        ++m_failureCount;
        return Result<void>::Failure(Error{ErrorCode::InvalidArgument, StringView("RHI.UploadRing"),
                                           StringView("zero submission token must have zero epoch"), 3});
    }
    if (retireAfter.value != 0 && retireAfter.epoch != m_epoch) {
        ++m_failureCount;
        return Result<void>::Failure(Error{ErrorCode::CrossContext, StringView("RHI.UploadRing"),
                                           StringView("submission token belongs to another or zero device epoch"), 3});
    }
    if (sizeBytes > m_capacity || m_segments.Size() >= m_segments.Capacity()) {
        ++m_failureCount;
        return Result<void>::Failure(
                Error{ErrorCode::OutOfCapacity, StringView("RHI.UploadRing"), StringView("upload ring capacity exceeded"), 4});
    }
    const u64 mask = static_cast<u64>(alignment) - 1u;
    const u64 alignedCursor = (static_cast<u64>(m_cursor) + mask) & ~mask;
    bool wrapped = false;
    u64 candidateOffset = alignedCursor;
    bool candidateOk = false;
    if (alignedCursor <= m_capacity && sizeBytes <= m_capacity - alignedCursor) {
        if (!OverlapsActive(alignedCursor, sizeBytes)) {
            candidateOk = true;
        }
    }
    if (!candidateOk) {
        // Wrap to the beginning (offset 0 is aligned for every power-of-two alignment).
        if (!OverlapsActive(0, sizeBytes)) {
            candidateOffset = 0;
            wrapped = true;
            candidateOk = true;
        }
    }
    if (!candidateOk) {
        ++m_failureCount;
        return Result<void>::Failure(
                Error{ErrorCode::OutOfCapacity, StringView("RHI.UploadRing"), StringView("in-flight segments prevent allocation"), 5});
    }
    Segment segment;
    segment.offset = candidateOffset;
    segment.sizeBytes = sizeBytes;
    segment.token = retireAfter;
    if (!m_segments.TryPushBack(segment)) {
        ++m_failureCount;
        return Result<void>::Failure(
                Error{ErrorCode::OutOfCapacity, StringView("RHI.UploadRing"), StringView("segment table full"), 6});
    }
    if (wrapped) {
        ++m_wrapCount;
    }
    m_cursor = static_cast<size_t>(candidateOffset + sizeBytes);
    m_usedBytes += sizeBytes;
    UploadAllocation allocation;
    allocation.offset = candidateOffset;
    allocation.sizeBytes = sizeBytes;
    allocation.mapped = m_buffer + candidateOffset;
    out = allocation;
    return Result<void>::Success();
}

Result<void> UploadRing::Retire(u64 offset, SubmissionToken token) noexcept {
    if (m_buffer == nullptr) {
        return Result<void>::Failure(
                Error{ErrorCode::InvalidState, StringView("RHI.UploadRing"), StringView("ring not initialized"), 1});
    }
    if (token.value == 0 || token.epoch != m_epoch) {
        return Result<void>::Failure(
                Error{ErrorCode::CrossContext, StringView("RHI.UploadRing"), StringView("invalid retire token"), 2});
    }
    for (size_t i = 0; i < m_segments.Size(); ++i) {
        Segment* segment = m_segments.TryGet(i);
        if (segment->offset == offset) {
            if (segment->token.value != 0) {
                return Result<void>::Failure(
                        Error{ErrorCode::InvalidState, StringView("RHI.UploadRing"), StringView("segment already retired"), 3});
            }
            segment->token = token;
            return Result<void>::Success();
        }
    }
    return Result<void>::Failure(
            Error{ErrorCode::NotFound, StringView("RHI.UploadRing"), StringView("upload segment not found"), 4});
}

size_t UploadRing::CollectCompleted(SubmissionToken completed) noexcept {
    if (m_buffer == nullptr || completed.value == 0) {
        return 0;
    }
    size_t kept = 0;
    size_t destroyed = 0;
    for (size_t i = 0; i < m_segments.Size(); ++i) {
        Segment segment = *m_segments.TryGet(i);
        const bool complete = segment.token.value != 0 && segment.token.epoch == completed.epoch &&
                              segment.token.value <= completed.value;
        if (complete) {
            m_usedBytes -= static_cast<size_t>(segment.sizeBytes);
            ++destroyed;
            continue;
        }
        *m_segments.TryGet(kept) = segment;
        ++kept;
    }
    while (m_segments.Size() > kept) {
        m_segments.PopBack();
    }
    if (m_usedBytes == 0) {
        m_cursor = 0;
    }
    return destroyed;
}

} // namespace nova::rhi
