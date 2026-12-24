#pragma once

#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "allocator.hpp"
#include "capacity.hpp"
#include "linear_arena.hpp"

namespace nova {

// Frame and cross-frame lease tokens (MEM-07). Frame allocations are released
// when the frame ends; cross-frame leases survive frame boundaries until they
// are released explicitly. Stale or released leases resolve to nullptr and
// never touch reclaimed storage.
class LeaseSpace {
public:
    static constexpr size_t kMaxLeaseAlignment = 64;

    enum class LeaseKind : uint8_t {
        Frame = 1,
        CrossFrame = 2,
    };

    struct Lease {
        uint64_t token = 0;
        uint64_t epoch = 0;
        size_t sizeBytes = 0;
        void* payload = nullptr;
        LeaseKind kind = LeaseKind::Frame;

        [[nodiscard]] constexpr bool IsValid() const noexcept { return token != 0 && payload != nullptr; }
    };

    LeaseSpace() noexcept = default;
    LeaseSpace(AllocatorContext allocator, size_t frameCapacityBytes, size_t crossFrameCapacityBytes) noexcept;
    ~LeaseSpace() = default;

    LeaseSpace(const LeaseSpace&) = delete;
    LeaseSpace& operator=(const LeaseSpace&) = delete;
    LeaseSpace(LeaseSpace&&) = delete;
    LeaseSpace& operator=(LeaseSpace&&) = delete;

    [[nodiscard]] bool IsValid() const noexcept { return m_frameArena.IsValid() && m_crossArena.IsValid(); }

    // Starts a new frame: invalidates all frame leases and rewinds only the
    // frame arena. Cross-frame leases remain valid.
    [[nodiscard]] bool BeginFrame() noexcept;

    [[nodiscard]] bool AllocateFrame(size_t sizeBytes, size_t alignment, Lease& outLease) noexcept;
    [[nodiscard]] bool AllocateCrossFrame(size_t sizeBytes, size_t alignment, Lease& outLease) noexcept;

    [[nodiscard]] void* Resolve(const Lease& lease) const noexcept;
    [[nodiscard]] bool Release(const Lease& lease) noexcept;
    [[nodiscard]] bool ResetCrossFrameIfIdle() noexcept;

    [[nodiscard]] uint64_t FrameEpoch() const noexcept { return m_frameEpoch; }
    [[nodiscard]] size_t FrameUsedBytes() const noexcept { return m_frameArena.UsedBytes(); }
    [[nodiscard]] size_t FrameCapacityBytes() const noexcept { return m_frameArena.CapacityBytes(); }
    [[nodiscard]] size_t CrossFrameUsedBytes() const noexcept { return m_crossArena.UsedBytes(); }
    [[nodiscard]] size_t CrossFrameCapacityBytes() const noexcept { return m_crossArena.CapacityBytes(); }
    [[nodiscard]] size_t FrameLeaseCount() const noexcept { return m_frameLeaseCount; }
    [[nodiscard]] size_t CrossFrameLeaseCount() const noexcept { return m_crossLeaseCount; }

private:
    struct alignas(kMaxLeaseAlignment) LeaseHeader {
        uint64_t magic;
        uint64_t token;
        uint64_t epoch;
        size_t payloadBytes;
        uint8_t kind;
        // Serialize the entire 64-byte header without implicit tail padding.
        uint8_t reserved[kMaxLeaseAlignment - 3 * sizeof(uint64_t) - sizeof(size_t) - sizeof(uint8_t)];
    };
    static_assert(sizeof(LeaseHeader) == kMaxLeaseAlignment);

    static constexpr uint64_t kMagic = UINT64_C(0x4E4F56414C454153);

    [[nodiscard]] bool AllocateInternal(LinearArena& arena, LeaseKind kind, size_t sizeBytes, size_t alignment,
                                        Lease& outLease) noexcept;
    [[nodiscard]] const unsigned char* HeaderAddress(const Lease& lease) const noexcept;

    LinearArena m_frameArena;
    LinearArena m_crossArena;
    uint64_t m_frameEpoch = 0;
    uint64_t m_nextToken = 0;
    size_t m_frameLeaseCount = 0;
    size_t m_crossLeaseCount = 0;
};

inline LeaseSpace::LeaseSpace(AllocatorContext allocator, size_t frameCapacityBytes,
                              size_t crossFrameCapacityBytes) noexcept
    : m_frameArena(crossFrameCapacityBytes != 0 ? allocator : AllocatorContext{}, frameCapacityBytes,
                   kMaxLeaseAlignment),
      m_crossArena(m_frameArena.IsValid() ? allocator : AllocatorContext{}, crossFrameCapacityBytes,
                   kMaxLeaseAlignment) {
    if (!m_crossArena.IsValid()) {
        // Partial construction rollback: never retain the frame arena or allow
        // partial use when the cross-frame arena fails to allocate.
        m_frameArena = LinearArena{};
    }
}

inline bool LeaseSpace::BeginFrame() noexcept {
    if (!IsValid() || m_frameEpoch == UINT64_MAX) {
        return false;
    }
    ++m_frameEpoch;
    m_frameArena.Reset();
    m_frameLeaseCount = 0;
    return true;
}

inline bool LeaseSpace::AllocateInternal(LinearArena& arena, LeaseKind kind, size_t sizeBytes, size_t alignment,
                                         Lease& outLease) noexcept {
    if (!IsValidAlignment(alignment) || alignment > kMaxLeaseAlignment || m_nextToken == UINT64_MAX) {
        return false;
    }
    size_t totalBytes = 0;
    if (!CheckAddSize(sizeof(LeaseHeader), sizeBytes, totalBytes)) {
        return false;
    }
    void* block = nullptr;
    if (!arena.TryAllocate(totalBytes, kMaxLeaseAlignment, block)) {
        return false;
    }
    const uint64_t token = ++m_nextToken;
    LeaseHeader header{};
    header.magic = kMagic;
    header.token = token;
    header.epoch = m_frameEpoch;
    header.payloadBytes = sizeBytes;
    header.kind = static_cast<uint8_t>(kind);
    memcpy(block, &header, sizeof(LeaseHeader));
    Lease lease;
    lease.token = token;
    lease.epoch = m_frameEpoch;
    lease.sizeBytes = sizeBytes;
    lease.payload = static_cast<unsigned char*>(block) + sizeof(LeaseHeader);
    lease.kind = kind;
    outLease = lease;
    return true;
}

inline bool LeaseSpace::AllocateFrame(size_t sizeBytes, size_t alignment, Lease& outLease) noexcept {
    if (!IsValid() || m_frameEpoch == 0) {
        return false;
    }
    if (!AllocateInternal(m_frameArena, LeaseKind::Frame, sizeBytes, alignment, outLease)) {
        return false;
    }
    ++m_frameLeaseCount;
    return true;
}

inline bool LeaseSpace::AllocateCrossFrame(size_t sizeBytes, size_t alignment, Lease& outLease) noexcept {
    if (!IsValid()) {
        return false;
    }
    if (!AllocateInternal(m_crossArena, LeaseKind::CrossFrame, sizeBytes, alignment, outLease)) {
        return false;
    }
    ++m_crossLeaseCount;
    return true;
}

inline const unsigned char* LeaseSpace::HeaderAddress(const Lease& lease) const noexcept {
    if (lease.payload == nullptr) {
        return nullptr;
    }
    return reinterpret_cast<const unsigned char*>(lease.payload) - sizeof(LeaseHeader);
}

inline void* LeaseSpace::Resolve(const Lease& lease) const noexcept {
    if (!lease.IsValid()) {
        return nullptr;
    }
    const LinearArena* arena = nullptr;
    if (lease.kind == LeaseKind::Frame) {
        if (m_frameEpoch == 0 || lease.epoch != m_frameEpoch) {
            return nullptr;
        }
        arena = &m_frameArena;
    } else if (lease.kind == LeaseKind::CrossFrame) {
        arena = &m_crossArena;
    } else {
        return nullptr;
    }
    if (!arena->IsValid() || arena->UsedBytes() < sizeof(LeaseHeader)) {
        return nullptr;
    }
    const uintptr_t payloadValue = reinterpret_cast<uintptr_t>(lease.payload);
    const uintptr_t arenaBegin = reinterpret_cast<uintptr_t>(arena->Base());
    const uintptr_t arenaUsedEnd = arenaBegin + arena->UsedBytes();
    if (payloadValue < arenaBegin + sizeof(LeaseHeader) || payloadValue > arenaUsedEnd) {
        return nullptr;
    }
    if (lease.sizeBytes > arenaUsedEnd - payloadValue) {
        return nullptr;
    }
    if (((payloadValue - arenaBegin) & (kMaxLeaseAlignment - 1)) != 0) {
        return nullptr;
    }
    LeaseHeader header{};
    memcpy(&header, HeaderAddress(lease), sizeof(LeaseHeader));
    if (header.magic != kMagic || header.token != lease.token || header.kind != static_cast<uint8_t>(lease.kind) ||
        header.payloadBytes != lease.sizeBytes || header.epoch != lease.epoch) {
        return nullptr;
    }
    return lease.payload;
}

inline bool LeaseSpace::Release(const Lease& lease) noexcept {
    if (Resolve(lease) == nullptr) {
        return false;
    }
    const unsigned char* headerAddress = HeaderAddress(lease);
    const uint64_t zero = 0;
    memcpy(const_cast<unsigned char*>(headerAddress), &zero, sizeof(zero));
    if (lease.kind == LeaseKind::Frame) {
        if (m_frameLeaseCount != 0) {
            --m_frameLeaseCount;
        }
    } else if (m_crossLeaseCount != 0) {
        --m_crossLeaseCount;
    }
    return true;
}

inline bool LeaseSpace::ResetCrossFrameIfIdle() noexcept {
    if (!IsValid() || m_crossLeaseCount != 0) {
        return false;
    }
    m_crossArena.Reset();
    return true;
}

} // namespace nova
