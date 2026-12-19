#include "particle_buffer.hpp"

namespace nova::vfx {

namespace {

[[nodiscard]] Error MakeBufferError(ErrorCode code, const char* message, uint32_t position = 0u) noexcept {
    return Error{code, StringView("VFX.ParticleBufferSoA"), StringView(message), position};
}

template <typename T>
[[nodiscard]] bool ReserveEnabledColumn(Array<T>& column, AllocatorContext allocator, uint32_t capacity,
                                        bool enabled) noexcept {
    column.Reset();
    if (!enabled) {
        return true;
    }
    column = Array<T>(allocator);
    return column.Reserve(static_cast<size_t>(capacity));
}

template <typename T>
[[nodiscard]] bool CopyColumnData(Array<T>& dst, const Array<T>& src, bool enabled) noexcept {
    dst.Clear();
    if (!enabled || src.IsEmpty()) {
        return true;
    }
    if (dst.Capacity() < src.Size()) {
        return false;
    }
    for (size_t i = 0u; i < src.Size(); ++i) {
        (void)dst.TryPushBack(src.Data()[i]);
    }
    return true;
}

template <typename T>
void SwapRemoveColumn(Array<T>& column, uint32_t index, bool enabled) noexcept {
    if (!enabled) {
        return;
    }
    SwapRemoveResult removed{};
    (void)column.TrySwapRemove(static_cast<size_t>(index), removed);
}

template <typename T>
void StableCompactColumn(Array<T>& column, Span<const uint8_t> aliveFlags, uint32_t count, bool enabled) noexcept {
    if (!enabled) {
        return;
    }
    uint32_t writeIdx = 0u;
    for (uint32_t readIdx = 0u; readIdx < count; ++readIdx) {
        if (aliveFlags.Data()[readIdx] != 0u) {
            if (writeIdx != readIdx) {
                column.Data()[writeIdx] = column.Data()[readIdx];
            }
            ++writeIdx;
        }
    }
    while (column.Size() > writeIdx) {
        column.PopBack();
    }
}

void HashU32(uint64_t& hash, uint32_t value) noexcept {
    const uint8_t bytes[4] = {
        static_cast<uint8_t>(value & 0xFFu),
        static_cast<uint8_t>((value >> 8u) & 0xFFu),
        static_cast<uint8_t>((value >> 16u) & 0xFFu),
        static_cast<uint8_t>((value >> 24u) & 0xFFu),
    };
    for (uint32_t i = 0; i < 4u; ++i) {
        hash ^= static_cast<uint64_t>(bytes[i]);
        hash *= kFnvPrime64;
    }
}

void HashU16(uint64_t& hash, uint16_t value) noexcept {
    hash ^= static_cast<uint64_t>(value & 0xFFu);
    hash *= kFnvPrime64;
    hash ^= static_cast<uint64_t>((value >> 8u) & 0xFFu);
    hash *= kFnvPrime64;
}

void HashU64(uint64_t& hash, uint64_t value) noexcept {
    HashU32(hash, static_cast<uint32_t>(value & 0xFFFFFFFFu));
    HashU32(hash, static_cast<uint32_t>((value >> 32u) & 0xFFFFFFFFu));
}

void HashFloat(uint64_t& hash, float value) noexcept { HashU32(hash, CanonicalFloatBits(value)); }

} // namespace

Result<void> ParticleBufferSoA::Allocate(AllocatorContext allocator, uint32_t maxParticles,
                                         uint32_t attributeMask) noexcept {
    if (!allocator.IsValid()) {
        return Result<void>::Failure(MakeBufferError(ErrorCode::InvalidArgument, "invalid allocator", 1u));
    }
    if (maxParticles == 0u) {
        return Result<void>::Failure(
            MakeBufferError(ErrorCode::InvalidArgument, "maxParticles must be greater than zero", 2u));
    }
    if (attributeMask == 0u || (attributeMask & ~Attr_AllKnown) != 0u) {
        return Result<void>::Failure(
            MakeBufferError(ErrorCode::InvalidArgument, "invalid or empty particle attributeMask", 3u));
    }

    Reset();

    const bool ok = ReserveEnabledColumn(positions, allocator, maxParticles, (attributeMask & Attr_Position) != 0u) &&
                    ReserveEnabledColumn(velocities, allocator, maxParticles, (attributeMask & Attr_Velocity) != 0u) &&
                    ReserveEnabledColumn(colorsRGBA, allocator, maxParticles, (attributeMask & Attr_Color) != 0u) &&
                    ReserveEnabledColumn(ages, allocator, maxParticles, (attributeMask & Attr_Age) != 0u) &&
                    ReserveEnabledColumn(lifetimes, allocator, maxParticles, (attributeMask & Attr_Lifetime) != 0u) &&
                    ReserveEnabledColumn(sizes, allocator, maxParticles, (attributeMask & Attr_Size) != 0u) &&
                    ReserveEnabledColumn(rotations, allocator, maxParticles, (attributeMask & Attr_Rotation) != 0u) &&
                    ReserveEnabledColumn(subUvFrames, allocator, maxParticles, (attributeMask & Attr_SubUV) != 0u) &&
                    ReserveEnabledColumn(custom0, allocator, maxParticles, (attributeMask & Attr_Custom0) != 0u);
    if (!ok) {
        Reset();
        return Result<void>::Failure(MakeBufferError(ErrorCode::OutOfMemory, "SoA column allocation failed", 4u));
    }

    capacity = maxParticles;
    aliveCount = 0u;
    attrMask = attributeMask;
    totalSpawned = 0u;
    totalKilled = 0u;
    droppedSpawns = 0u;
    return Result<void>::Success();
}

void ParticleBufferSoA::Reset() noexcept {
    positions.Reset();
    velocities.Reset();
    colorsRGBA.Reset();
    ages.Reset();
    lifetimes.Reset();
    sizes.Reset();
    rotations.Reset();
    subUvFrames.Reset();
    custom0.Reset();
    capacity = 0u;
    aliveCount = 0u;
    attrMask = 0u;
    totalSpawned = 0u;
    totalKilled = 0u;
    droppedSpawns = 0u;
}

void ParticleBufferSoA::ClearParticles() noexcept {
    positions.Clear();
    velocities.Clear();
    colorsRGBA.Clear();
    ages.Clear();
    lifetimes.Clear();
    sizes.Clear();
    rotations.Clear();
    subUvFrames.Clear();
    custom0.Clear();
    aliveCount = 0u;
}

void ParticleBufferSoA::ResetCounters() noexcept {
    totalSpawned = 0u;
    totalKilled = 0u;
    droppedSpawns = 0u;
}

Result<void> ParticleBufferSoA::CopyFrom(const ParticleBufferSoA& src, AllocatorContext allocator) noexcept {
    if (!src.IsAllocated()) {
        Reset();
        return Result<void>::Success();
    }
    if (capacity != src.capacity || attrMask != src.attrMask) {
        const Result<void> allocRes = Allocate(allocator, src.capacity, src.attrMask);
        if (allocRes.IsErr()) {
            return allocRes;
        }
    }
    const bool ok = CopyColumnData(positions, src.positions, HasAttr(Attr_Position)) &&
                    CopyColumnData(velocities, src.velocities, HasAttr(Attr_Velocity)) &&
                    CopyColumnData(colorsRGBA, src.colorsRGBA, HasAttr(Attr_Color)) &&
                    CopyColumnData(ages, src.ages, HasAttr(Attr_Age)) &&
                    CopyColumnData(lifetimes, src.lifetimes, HasAttr(Attr_Lifetime)) &&
                    CopyColumnData(sizes, src.sizes, HasAttr(Attr_Size)) &&
                    CopyColumnData(rotations, src.rotations, HasAttr(Attr_Rotation)) &&
                    CopyColumnData(subUvFrames, src.subUvFrames, HasAttr(Attr_SubUV)) &&
                    CopyColumnData(custom0, src.custom0, HasAttr(Attr_Custom0));
    if (!ok) {
        Reset();
        return Result<void>::Failure(MakeBufferError(ErrorCode::InvalidState, "SoA column copy mismatch", 5u));
    }
    aliveCount = src.aliveCount;
    totalSpawned = src.totalSpawned;
    totalKilled = src.totalKilled;
    droppedSpawns = src.droppedSpawns;
    return Result<void>::Success();
}

size_t ParticleBufferSoA::AllocatedColumnBytes() const noexcept {
    return positions.Capacity() * sizeof(Vec3) + velocities.Capacity() * sizeof(Vec3) +
           colorsRGBA.Capacity() * sizeof(uint32_t) + ages.Capacity() * sizeof(float) +
           lifetimes.Capacity() * sizeof(float) + sizes.Capacity() * sizeof(Vec2) +
           rotations.Capacity() * sizeof(float) + subUvFrames.Capacity() * sizeof(uint16_t) +
           custom0.Capacity() * sizeof(Vec4);
}

bool ParticleBufferSoA::TryAllocateSlot(uint32_t& outIndex) noexcept {
    if (capacity == 0u || aliveCount >= capacity) {
        if (droppedSpawns < UINT64_MAX) {
            ++droppedSpawns;
        }
        return false;
    }
    if (totalSpawned == UINT64_MAX) {
        return false;
    }

    const uint32_t slot = aliveCount;
    if (HasAttr(Attr_Position)) {
        (void)positions.TryPushBack(Vec3{});
    }
    if (HasAttr(Attr_Velocity)) {
        (void)velocities.TryPushBack(Vec3{});
    }
    if (HasAttr(Attr_Color)) {
        (void)colorsRGBA.TryPushBack(0xFFFFFFFFu);
    }
    if (HasAttr(Attr_Age)) {
        (void)ages.TryPushBack(0.0f);
    }
    if (HasAttr(Attr_Lifetime)) {
        (void)lifetimes.TryPushBack(1.0f);
    }
    if (HasAttr(Attr_Size)) {
        (void)sizes.TryPushBack(Vec2(1.0f, 1.0f));
    }
    if (HasAttr(Attr_Rotation)) {
        (void)rotations.TryPushBack(0.0f);
    }
    if (HasAttr(Attr_SubUV)) {
        (void)subUvFrames.TryPushBack(static_cast<uint16_t>(0u));
    }
    if (HasAttr(Attr_Custom0)) {
        (void)custom0.TryPushBack(Vec4{});
    }

    ++aliveCount;
    ++totalSpawned;
    outIndex = slot;
    return true;
}

bool ParticleBufferSoA::TryAddDroppedSpawns(uint64_t count) noexcept {
    if (count > UINT64_MAX - droppedSpawns) {
        return false;
    }
    droppedSpawns += count;
    return true;
}

bool ParticleBufferSoA::SwapRemove(uint32_t index) noexcept {
    if (index >= aliveCount) {
        return false;
    }
    SwapRemoveColumn(positions, index, HasAttr(Attr_Position));
    SwapRemoveColumn(velocities, index, HasAttr(Attr_Velocity));
    SwapRemoveColumn(colorsRGBA, index, HasAttr(Attr_Color));
    SwapRemoveColumn(ages, index, HasAttr(Attr_Age));
    SwapRemoveColumn(lifetimes, index, HasAttr(Attr_Lifetime));
    SwapRemoveColumn(sizes, index, HasAttr(Attr_Size));
    SwapRemoveColumn(rotations, index, HasAttr(Attr_Rotation));
    SwapRemoveColumn(subUvFrames, index, HasAttr(Attr_SubUV));
    SwapRemoveColumn(custom0, index, HasAttr(Attr_Custom0));

    --aliveCount;
    if (totalKilled < UINT64_MAX) {
        ++totalKilled;
    }
    return true;
}

uint32_t ParticleBufferSoA::StableCompact(Span<const uint8_t> aliveFlags) noexcept {
    if (aliveCount == 0u || aliveFlags.Size() < aliveCount) {
        return 0u;
    }
    uint32_t kept = 0u;
    for (uint32_t i = 0u; i < aliveCount; ++i) {
        if (aliveFlags.Data()[i] != 0u) {
            ++kept;
        }
    }
    const uint32_t killed = aliveCount - kept;
    if (killed == 0u) {
        return 0u;
    }
    StableCompactColumn(positions, aliveFlags, aliveCount, HasAttr(Attr_Position));
    StableCompactColumn(velocities, aliveFlags, aliveCount, HasAttr(Attr_Velocity));
    StableCompactColumn(colorsRGBA, aliveFlags, aliveCount, HasAttr(Attr_Color));
    StableCompactColumn(ages, aliveFlags, aliveCount, HasAttr(Attr_Age));
    StableCompactColumn(lifetimes, aliveFlags, aliveCount, HasAttr(Attr_Lifetime));
    StableCompactColumn(sizes, aliveFlags, aliveCount, HasAttr(Attr_Size));
    StableCompactColumn(rotations, aliveFlags, aliveCount, HasAttr(Attr_Rotation));
    StableCompactColumn(subUvFrames, aliveFlags, aliveCount, HasAttr(Attr_SubUV));
    StableCompactColumn(custom0, aliveFlags, aliveCount, HasAttr(Attr_Custom0));

    aliveCount = kept;
    if (killed <= UINT64_MAX - totalKilled) {
        totalKilled += killed;
    } else {
        totalKilled = UINT64_MAX;
    }
    return killed;
}

uint64_t ParticleBufferSoA::ComputeFingerprint(uint64_t seed) const noexcept {
    uint64_t hash = kFnvOffsetBasis64 ^ Mix64(seed);
    HashU32(hash, capacity);
    HashU32(hash, aliveCount);
    HashU32(hash, attrMask);
    HashU64(hash, totalSpawned);
    HashU64(hash, totalKilled);
    HashU64(hash, droppedSpawns);

    for (uint32_t i = 0u; i < aliveCount; ++i) {
        if (HasAttr(Attr_Position)) {
            const Vec3& p = positions.Data()[i];
            HashFloat(hash, p.x);
            HashFloat(hash, p.y);
            HashFloat(hash, p.z);
        }
        if (HasAttr(Attr_Velocity)) {
            const Vec3& v = velocities.Data()[i];
            HashFloat(hash, v.x);
            HashFloat(hash, v.y);
            HashFloat(hash, v.z);
        }
        if (HasAttr(Attr_Color)) {
            HashU32(hash, colorsRGBA.Data()[i]);
        }
        if (HasAttr(Attr_Age)) {
            HashFloat(hash, ages.Data()[i]);
        }
        if (HasAttr(Attr_Lifetime)) {
            HashFloat(hash, lifetimes.Data()[i]);
        }
        if (HasAttr(Attr_Size)) {
            const Vec2& s = sizes.Data()[i];
            HashFloat(hash, s.x);
            HashFloat(hash, s.y);
        }
        if (HasAttr(Attr_Rotation)) {
            HashFloat(hash, rotations.Data()[i]);
        }
        if (HasAttr(Attr_SubUV)) {
            HashU16(hash, subUvFrames.Data()[i]);
        }
        if (HasAttr(Attr_Custom0)) {
            const Vec4& c = custom0.Data()[i];
            HashFloat(hash, c.x);
            HashFloat(hash, c.y);
            HashFloat(hash, c.z);
            HashFloat(hash, c.w);
        }
    }
    return hash;
}

} // namespace nova::vfx
