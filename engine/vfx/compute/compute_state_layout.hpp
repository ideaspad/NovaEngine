#pragma once

#include <stddef.h>
#include <stdint.h>

#include "math/vec2.hpp"
#include "memory/allocator.hpp"
#include "sequence/array.hpp"
#include "sequence/error.hpp"
#include "sequence/span.hpp"

namespace nova::vfx::compute {

inline constexpr uint32_t kStatePageHeaderBytes = 64u;
inline constexpr uint32_t kStatePageHeaderWords = 16u;
inline constexpr uint32_t kDefaultPageAlignmentBytes = 256u;
inline constexpr uint32_t kDefaultWorkgroupSize = 64u;

// Optional resident SoA columns beyond the mandatory base layout (particle-compute.md §3).
enum StateColumnFlags : uint32_t {
    StateColumn_Base = 0u,
    StateColumn_Custom1 = 1u << 0, // f32x4 (16 B/particle)
    StateColumn_Custom2 = 1u << 1, // f32x4 (16 B/particle)
    StateColumn_AllKnown = StateColumn_Custom1 | StateColumn_Custom2,
};

// Fixed 64-byte resident page header (16 little-endian u32 words, particle-compute.md §3).
// Multi-word integers store the low 32-bit word first. Words 9..15 are zeroed.
struct StatePageHeader {
    uint32_t aliveCount = 0u;
    uint32_t capacity = 0u;
    uint32_t nextBirthSeqLow = 0u;
    uint32_t nextBirthSeqHigh = 0u;
    uint32_t stepDroppedLow = 0u;
    uint32_t stepDroppedHigh = 0u;
    uint32_t substepIndexLow = 0u;
    uint32_t substepIndexHigh = 0u;
    uint32_t layoutRevision = 1u;
    uint32_t reserved[7] = {0u, 0u, 0u, 0u, 0u, 0u, 0u};

    [[nodiscard]] constexpr uint64_t NextBirthSeq() const noexcept {
        return static_cast<uint64_t>(nextBirthSeqLow) | (static_cast<uint64_t>(nextBirthSeqHigh) << 32u);
    }
    constexpr void SetNextBirthSeq(uint64_t value) noexcept {
        nextBirthSeqLow = static_cast<uint32_t>(value & 0xFFFFFFFFu);
        nextBirthSeqHigh = static_cast<uint32_t>((value >> 32u) & 0xFFFFFFFFu);
    }

    [[nodiscard]] constexpr uint64_t StepDropped() const noexcept {
        return static_cast<uint64_t>(stepDroppedLow) | (static_cast<uint64_t>(stepDroppedHigh) << 32u);
    }
    constexpr void SetStepDropped(uint64_t value) noexcept {
        stepDroppedLow = static_cast<uint32_t>(value & 0xFFFFFFFFu);
        stepDroppedHigh = static_cast<uint32_t>((value >> 32u) & 0xFFFFFFFFu);
    }

    [[nodiscard]] constexpr uint64_t SubstepIndex() const noexcept {
        return static_cast<uint64_t>(substepIndexLow) | (static_cast<uint64_t>(substepIndexHigh) << 32u);
    }
    constexpr void SetSubstepIndex(uint64_t value) noexcept {
        substepIndexLow = static_cast<uint32_t>(value & 0xFFFFFFFFu);
        substepIndexHigh = static_cast<uint32_t>((value >> 32u) & 0xFFFFFFFFu);
    }
};

static_assert(sizeof(StatePageHeader) == kStatePageHeaderBytes, "StatePageHeader must be exactly 64 bytes");

// Checked 64-bit arithmetic helpers (CPP_STYLE.md §4, particle-compute.md §3).
[[nodiscard]] constexpr bool CheckAddU64(uint64_t a, uint64_t b, uint64_t& out) noexcept {
    if (b > UINT64_MAX - a) {
        return false;
    }
    out = a + b;
    return true;
}

[[nodiscard]] constexpr bool CheckMulU64(uint64_t a, uint64_t b, uint64_t& out) noexcept {
    if (a != 0u && b > UINT64_MAX / a) {
        return false;
    }
    out = a * b;
    return true;
}

[[nodiscard]] constexpr bool IsPowerOfTwoU32(uint32_t value) noexcept {
    return value != 0u && (value & (value - 1u)) == 0u;
}

[[nodiscard]] constexpr bool AlignUpU64(uint64_t value, uint64_t alignment, uint64_t& out) noexcept {
    if (alignment == 0u || (alignment & (alignment - 1u)) != 0u) {
        return false;
    }
    const uint64_t mask = alignment - 1u;
    if (value > UINT64_MAX - mask) {
        return false;
    }
    out = (value + mask) & ~mask;
    return true;
}

[[nodiscard]] constexpr bool CheckByteRangeU64(uint64_t totalSize, uint64_t offset, uint64_t count) noexcept {
    if (offset > totalSize) {
        return false;
    }
    return count <= (totalSize - offset);
}

// Compiled resident SoA page layout (particle-compute.md §3).
// Columns are laid out contiguously after the 64-byte header:
//   Position(f32x2), Velocity(f32x2), Lifetime+ExpireStepDelta(f32+u32),
//   BirthSeq(u32x2), Rotation+AngularVel(f32x2), Size(f32x2),
//   Color(RGBA8 u32), BirthStep(u32x2), [Custom1(f32x4)], [Custom2(f32x4)].
// When only Custom2 is enabled, it starts immediately after BirthStep with a distinct layoutDigest.
struct StatePageLayout {
    uint32_t capacity = 0u;
    uint32_t columnFlags = StateColumn_Base;
    uint32_t layoutRevision = 1u;
    uint32_t pageAlignmentBytes = kDefaultPageAlignmentBytes;

    uint64_t headerOffset = 0u;
    uint64_t positionOffset = 0u;
    uint64_t velocityOffset = 0u;
    uint64_t lifetimeExpireOffset = 0u;
    uint64_t birthSeqOffset = 0u;
    uint64_t rotationAngVelOffset = 0u;
    uint64_t sizeOffset = 0u;
    uint64_t colorOffset = 0u;
    uint64_t birthStepOffset = 0u;
    uint64_t custom1Offset = 0u;
    uint64_t custom2Offset = 0u;

    uint64_t basePageBytes = 0u;
    uint64_t alignedPageStrideBytes = 0u;
    uint64_t layoutDigest = 0u;

    [[nodiscard]] constexpr bool HasCustom1() const noexcept {
        return (columnFlags & StateColumn_Custom1) != 0u;
    }
    [[nodiscard]] constexpr bool HasCustom2() const noexcept {
        return (columnFlags & StateColumn_Custom2) != 0u;
    }
    [[nodiscard]] constexpr bool IsValid() const noexcept {
        return capacity > 0u && basePageBytes >= kStatePageHeaderBytes && alignedPageStrideBytes >= basePageBytes &&
               layoutDigest != 0u;
    }
};

// Computes and validates the resident SoA page layout using checked 64-bit arithmetic.
[[nodiscard]] Result<StatePageLayout> ComputeStatePageLayout(
    uint32_t capacity, uint32_t columnFlags = StateColumn_Base,
    uint32_t pageAlignmentBytes = kDefaultPageAlignmentBytes, uint32_t layoutRevision = 1u) noexcept;

// Computes the integer expiration step delta ceil(lifetimeSeconds / stepDtSeconds) matching CPU quantization.
// Rejects non-finite, non-positive lifetime/stepDt, or deltas exceeding UINT32_MAX.
[[nodiscard]] Result<uint32_t> QuantizeExpireStepDelta(float lifetimeSeconds, float stepDtSeconds) noexcept;

// Deterministic VFX channel RNG (docs/architecture/presentation/vfx.md §4.2).
// Unsigned 32-bit FNV-1a mix + avalanche finalizer.
// Vector check: words [1, 0, 7, 0, 0, 0, 1] -> 0x937b451d.
[[nodiscard]] uint32_t ComputeChannelRandomU32(uint64_t instanceSeed, uint64_t emitterId, uint64_t birthSeq,
                                               uint32_t channel) noexcept;
[[nodiscard]] float ComputeChannelRandom01(uint64_t instanceSeed, uint64_t emitterId, uint64_t birthSeq,
                                           uint32_t channel) noexcept;

// Unpacked per-particle record used by host-side reference compute kernels & test inspection.
struct ComputeParticleRecord {
    Vec2 position{0.0f, 0.0f};
    Vec2 velocity{0.0f, 0.0f};
    float lifetime = 1.0f;
    uint32_t expireStepDelta = 1u;
    uint64_t birthSeq = 0u;
    float rotation = 0.0f;
    float angularVelocity = 0.0f;
    Vec2 size{8.0f, 8.0f};
    uint32_t colorRGBA = 0xFFFFFFFFu;
    uint64_t birthStep = 0u;
    float custom1[4] = {0.0f, 0.0f, 0.0f, 0.0f};
    float custom2[4] = {0.0f, 0.0f, 0.0f, 0.0f};
};

// Resident byte-backed SoA page implementing the exact binary layout in StatePageLayout.
// Uses explicit memcpy encoding (no raw struct pointer casts across columns).
class StatePageBuffer {
public:
    StatePageBuffer() noexcept = default;
    ~StatePageBuffer() = default;
    StatePageBuffer(const StatePageBuffer&) = delete;
    StatePageBuffer& operator=(const StatePageBuffer&) = delete;
    StatePageBuffer(StatePageBuffer&&) noexcept = default;
    StatePageBuffer& operator=(StatePageBuffer&&) noexcept = default;

    [[nodiscard]] Result<void> Allocate(AllocatorContext allocator, const StatePageLayout& layout) noexcept;
    void Reset() noexcept;
    void ClearContents() noexcept;
    [[nodiscard]] Result<void> CopyFrom(const StatePageBuffer& src) noexcept;

    [[nodiscard]] bool IsAllocated() const noexcept { return m_layout.IsValid() && !m_bytes.IsEmpty(); }
    [[nodiscard]] const StatePageLayout& Layout() const noexcept { return m_layout; }
    [[nodiscard]] Span<const uint8_t> Bytes() const noexcept { return m_bytes.AsSpan(); }
    [[nodiscard]] Span<uint8_t> MutableBytes() noexcept { return m_bytes.AsSpan(); }

    [[nodiscard]] StatePageHeader ReadHeader() const noexcept;
    void WriteHeader(const StatePageHeader& header) noexcept;

    [[nodiscard]] ComputeParticleRecord ReadParticle(uint32_t slot) const noexcept;
    void WriteParticle(uint32_t slot, const ComputeParticleRecord& record) noexcept;

    [[nodiscard]] uint64_t ComputeContentDigest(uint64_t seed = 0u) const noexcept;

private:
    void ReadBytes(uint64_t offset, void* dst, size_t count) const noexcept;
    void WriteBytes(uint64_t offset, const void* src, size_t count) noexcept;

    StatePageLayout m_layout{};
    Array<uint8_t> m_bytes;
};

} // namespace nova::vfx::compute
