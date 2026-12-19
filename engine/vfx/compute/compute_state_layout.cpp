#include "compute_state_layout.hpp"

#include <math.h>
#include <string.h>

#include "hash/hash.hpp"

namespace nova::vfx::compute {
namespace {

[[nodiscard]] Error MakeLayoutError(ErrorCode code, const char* message, uint32_t position = 0u) noexcept {
    return Error{code, StringView("VFX.Compute.Layout"), StringView(message), position};
}

void MixU32(uint64_t& hash, uint32_t value) noexcept {
    for (uint32_t shift = 0u; shift < 32u; shift += 8u) {
        hash ^= static_cast<uint64_t>((value >> shift) & 0xFFu);
        hash *= kFnvPrime64;
    }
}

void MixU64(uint64_t& hash, uint64_t value) noexcept {
    MixU32(hash, static_cast<uint32_t>(value & 0xFFFFFFFFu));
    MixU32(hash, static_cast<uint32_t>((value >> 32u) & 0xFFFFFFFFu));
}

[[nodiscard]] uint32_t CanonicalF32Bits(float value) noexcept {
    uint32_t bits = 0u;
    memcpy(&bits, &value, sizeof(bits));
    if (bits == 0x80000000u) {
        bits = 0u;
    }
    return bits;
}

[[nodiscard]] uint64_t ComputeLayoutDigest(const StatePageLayout& layout) noexcept {
    uint64_t h = kFnvOffsetBasis64;
    // Domain tag "P19L"
    MixU32(h, 0x4C393150u);
    MixU32(h, layout.capacity);
    MixU32(h, layout.columnFlags);
    MixU32(h, layout.layoutRevision);
    MixU32(h, layout.pageAlignmentBytes);
    MixU64(h, layout.headerOffset);
    MixU64(h, layout.positionOffset);
    MixU64(h, layout.velocityOffset);
    MixU64(h, layout.lifetimeExpireOffset);
    MixU64(h, layout.birthSeqOffset);
    MixU64(h, layout.rotationAngVelOffset);
    MixU64(h, layout.sizeOffset);
    MixU64(h, layout.colorOffset);
    MixU64(h, layout.birthStepOffset);
    MixU64(h, layout.custom1Offset);
    MixU64(h, layout.custom2Offset);
    MixU64(h, layout.basePageBytes);
    MixU64(h, layout.alignedPageStrideBytes);
    return h == 0u ? 1u : h;
}

} // namespace

Result<StatePageLayout> ComputeStatePageLayout(uint32_t capacity, uint32_t columnFlags, uint32_t pageAlignmentBytes,
                                               uint32_t layoutRevision) noexcept {
    if (capacity == 0u) {
        return Result<StatePageLayout>::Failure(
            MakeLayoutError(ErrorCode::InvalidArgument, "capacity must be greater than zero", 1u));
    }
    if ((columnFlags & ~StateColumn_AllKnown) != 0u) {
        return Result<StatePageLayout>::Failure(
            MakeLayoutError(ErrorCode::InvalidArgument, "unknown StateColumnFlags bits", 2u));
    }
    if (!IsPowerOfTwoU32(pageAlignmentBytes) || pageAlignmentBytes < 16u) {
        return Result<StatePageLayout>::Failure(
            MakeLayoutError(ErrorCode::InvalidAlignment, "pageAlignmentBytes must be power of two >= 16", 3u));
    }
    if (layoutRevision == 0u) {
        return Result<StatePageLayout>::Failure(
            MakeLayoutError(ErrorCode::InvalidArgument, "layoutRevision must be non-zero", 4u));
    }

    const uint64_t cap64 = static_cast<uint64_t>(capacity);
    uint64_t bytes4 = 0u;
    uint64_t bytes8 = 0u;
    uint64_t bytes16 = 0u;
    if (!CheckMulU64(cap64, 4u, bytes4) || !CheckMulU64(cap64, 8u, bytes8) || !CheckMulU64(cap64, 16u, bytes16)) {
        return Result<StatePageLayout>::Failure(
            MakeLayoutError(ErrorCode::SizeOverflow, "particle column byte size overflow", 5u));
    }

    StatePageLayout layout{};
    layout.capacity = capacity;
    layout.columnFlags = columnFlags;
    layout.layoutRevision = layoutRevision;
    layout.pageAlignmentBytes = pageAlignmentBytes;
    layout.headerOffset = 0u;

    uint64_t cursor = kStatePageHeaderBytes;

    auto advance = [&](uint64_t sizeBytes, uint64_t& outOffset) noexcept -> bool {
        outOffset = cursor;
        return CheckAddU64(cursor, sizeBytes, cursor);
    };

    if (!advance(bytes8, layout.positionOffset) || !advance(bytes8, layout.velocityOffset) ||
        !advance(bytes8, layout.lifetimeExpireOffset) || !advance(bytes8, layout.birthSeqOffset) ||
        !advance(bytes8, layout.rotationAngVelOffset) || !advance(bytes8, layout.sizeOffset) ||
        !advance(bytes4, layout.colorOffset) || !advance(bytes8, layout.birthStepOffset)) {
        return Result<StatePageLayout>::Failure(
            MakeLayoutError(ErrorCode::SizeOverflow, "base SoA page offset overflow", 6u));
    }

    if (layout.HasCustom1()) {
        if (!advance(bytes16, layout.custom1Offset)) {
            return Result<StatePageLayout>::Failure(
                MakeLayoutError(ErrorCode::SizeOverflow, "Custom1 column offset overflow", 7u));
        }
    }
    if (layout.HasCustom2()) {
        if (!advance(bytes16, layout.custom2Offset)) {
            return Result<StatePageLayout>::Failure(
                MakeLayoutError(ErrorCode::SizeOverflow, "Custom2 column offset overflow", 8u));
        }
    }

    layout.basePageBytes = cursor;
    if (!AlignUpU64(layout.basePageBytes, static_cast<uint64_t>(pageAlignmentBytes), layout.alignedPageStrideBytes)) {
        return Result<StatePageLayout>::Failure(
            MakeLayoutError(ErrorCode::SizeOverflow, "aligned page stride overflow", 9u));
    }
    // Narrowing check: ensure page fits within addressable 32-bit storage buffer offset range.
    if (layout.alignedPageStrideBytes > static_cast<uint64_t>(UINT32_MAX)) {
        return Result<StatePageLayout>::Failure(
            MakeLayoutError(ErrorCode::SizeOverflow, "aligned page stride exceeds 32-bit storage range", 10u));
    }

    layout.layoutDigest = ComputeLayoutDigest(layout);
    return Result<StatePageLayout>::Success(layout);
}

Result<uint32_t> QuantizeExpireStepDelta(float lifetimeSeconds, float stepDtSeconds) noexcept {
    if (isfinite(lifetimeSeconds) == 0 || isfinite(stepDtSeconds) == 0 || !(lifetimeSeconds > 0.0f) ||
        !(stepDtSeconds > 0.0f)) {
        return Result<uint32_t>::Failure(
            MakeLayoutError(ErrorCode::InvalidArgument, "lifetime and stepDt must be finite and > 0", 11u));
    }
    // Use double precision division with exact epsilon guard for rational rates (e.g. 0.25 / (1/120) == 30.0)
    // so representation drift in 1.0f / 120.0f never inflates exact step counts by +1.
    const double rawSteps = static_cast<double>(lifetimeSeconds) / static_cast<double>(stepDtSeconds);
    if (isfinite(rawSteps) == 0 || rawSteps <= 0.0) {
        return Result<uint32_t>::Failure(
            MakeLayoutError(ErrorCode::Overflow, "non-finite step ratio", 12u));
    }
    const double rounded = floor(rawSteps + 0.5);
    double ceiled = ceil(rawSteps);
    if (fabs(rawSteps - rounded) <= 1e-6 * (rounded > 1.0 ? rounded : 1.0)) {
        ceiled = rounded;
    }
    if (ceiled < 1.0) {
        ceiled = 1.0;
    }
    if (ceiled > static_cast<double>(UINT32_MAX)) {
        return Result<uint32_t>::Failure(
            MakeLayoutError(ErrorCode::Overflow, "expireStepDelta exceeds u32 range", 13u));
    }
    return Result<uint32_t>::Success(static_cast<uint32_t>(ceiled));
}

uint32_t ComputeChannelRandomU32(uint64_t instanceSeed, uint64_t emitterId, uint64_t birthSeq,
                                 uint32_t channel) noexcept {
    const uint32_t words[7] = {
        static_cast<uint32_t>(instanceSeed & 0xFFFFFFFFu),
        static_cast<uint32_t>((instanceSeed >> 32u) & 0xFFFFFFFFu),
        static_cast<uint32_t>(emitterId & 0xFFFFFFFFu),
        static_cast<uint32_t>((emitterId >> 32u) & 0xFFFFFFFFu),
        static_cast<uint32_t>(birthSeq & 0xFFFFFFFFu),
        static_cast<uint32_t>((birthSeq >> 32u) & 0xFFFFFFFFu),
        channel,
    };
    uint32_t x = 0x811c9dc5u;
    for (uint32_t i = 0u; i < 7u; ++i) {
        x = (x ^ words[i]) * 0x01000193u;
    }
    x = (x ^ (x >> 16u)) * 0x7feb352du;
    x = (x ^ (x >> 15u)) * 0x846ca68bu;
    x = x ^ (x >> 16u);
    return x;
}

float ComputeChannelRandom01(uint64_t instanceSeed, uint64_t emitterId, uint64_t birthSeq, uint32_t channel) noexcept {
    const uint32_t bits = ComputeChannelRandomU32(instanceSeed, emitterId, birthSeq, channel);
    return static_cast<float>(bits >> 8u) / 16777216.0f;
}

// ============================================================================
// StatePageBuffer
// ============================================================================

Result<void> StatePageBuffer::Allocate(AllocatorContext allocator, const StatePageLayout& layout) noexcept {
    if (!allocator.IsValid() || !layout.IsValid()) {
        return Result<void>::Failure(
            MakeLayoutError(ErrorCode::InvalidArgument, "invalid allocator or StatePageLayout", 20u));
    }
    Array<uint8_t> storage(allocator);
    const size_t totalBytes = static_cast<size_t>(layout.alignedPageStrideBytes);
    if (!storage.Reserve(totalBytes)) {
        return Result<void>::Failure(
            MakeLayoutError(ErrorCode::OutOfMemory, "failed to allocate StatePageBuffer bytes", 21u));
    }
    for (size_t i = 0u; i < totalBytes; ++i) {
        (void)storage.TryPushBack(0u);
    }
    m_layout = layout;
    m_bytes = std::move(storage);

    StatePageHeader hdr{};
    hdr.capacity = layout.capacity;
    hdr.layoutRevision = layout.layoutRevision;
    WriteHeader(hdr);
    return Result<void>::Success();
}

void StatePageBuffer::Reset() noexcept {
    m_bytes.Reset();
    m_layout = StatePageLayout{};
}

void StatePageBuffer::ClearContents() noexcept {
    if (m_bytes.IsEmpty()) {
        return;
    }
    memset(m_bytes.Data(), 0, m_bytes.Size());
    StatePageHeader hdr{};
    hdr.capacity = m_layout.capacity;
    hdr.layoutRevision = m_layout.layoutRevision;
    WriteHeader(hdr);
}

Result<void> StatePageBuffer::CopyFrom(const StatePageBuffer& src) noexcept {
    if (!IsAllocated() || !src.IsAllocated()) {
        return Result<void>::Failure(MakeLayoutError(ErrorCode::InvalidState, "StatePageBuffer not allocated", 22u));
    }
    if (m_layout.layoutDigest != src.m_layout.layoutDigest || m_bytes.Size() != src.m_bytes.Size()) {
        return Result<void>::Failure(
            MakeLayoutError(ErrorCode::IncompatibleContent, "StatePageBuffer layout mismatch on copy", 23u));
    }
    memcpy(m_bytes.Data(), src.m_bytes.Data(), m_bytes.Size());
    return Result<void>::Success();
}

void StatePageBuffer::ReadBytes(uint64_t offset, void* dst, size_t count) const noexcept {
    if (!CheckByteRangeU64(static_cast<uint64_t>(m_bytes.Size()), offset, static_cast<uint64_t>(count))) {
        memset(dst, 0, count);
        return;
    }
    memcpy(dst, m_bytes.Data() + static_cast<size_t>(offset), count);
}

void StatePageBuffer::WriteBytes(uint64_t offset, const void* src, size_t count) noexcept {
    if (!CheckByteRangeU64(static_cast<uint64_t>(m_bytes.Size()), offset, static_cast<uint64_t>(count))) {
        return;
    }
    memcpy(m_bytes.Data() + static_cast<size_t>(offset), src, count);
}

StatePageHeader StatePageBuffer::ReadHeader() const noexcept {
    StatePageHeader hdr{};
    if (m_bytes.Size() < kStatePageHeaderBytes) {
        return hdr;
    }
    uint32_t words[kStatePageHeaderWords] = {};
    ReadBytes(m_layout.headerOffset, words, sizeof(words));
    hdr.aliveCount = words[0];
    hdr.capacity = words[1];
    hdr.nextBirthSeqLow = words[2];
    hdr.nextBirthSeqHigh = words[3];
    hdr.stepDroppedLow = words[4];
    hdr.stepDroppedHigh = words[5];
    hdr.substepIndexLow = words[6];
    hdr.substepIndexHigh = words[7];
    hdr.layoutRevision = words[8];
    for (uint32_t i = 0u; i < 7u; ++i) {
        hdr.reserved[i] = words[9u + i];
    }
    return hdr;
}

void StatePageBuffer::WriteHeader(const StatePageHeader& header) noexcept {
    if (m_bytes.Size() < kStatePageHeaderBytes) {
        return;
    }
    uint32_t words[kStatePageHeaderWords] = {};
    words[0] = header.aliveCount;
    words[1] = header.capacity;
    words[2] = header.nextBirthSeqLow;
    words[3] = header.nextBirthSeqHigh;
    words[4] = header.stepDroppedLow;
    words[5] = header.stepDroppedHigh;
    words[6] = header.substepIndexLow;
    words[7] = header.substepIndexHigh;
    words[8] = header.layoutRevision;
    // Reserved words 9..15 strictly zeroed per particle-compute.md §3.
    WriteBytes(m_layout.headerOffset, words, sizeof(words));
}

ComputeParticleRecord StatePageBuffer::ReadParticle(uint32_t slot) const noexcept {
    ComputeParticleRecord rec{};
    if (!IsAllocated() || slot >= m_layout.capacity) {
        return rec;
    }
    const uint64_t idx = static_cast<uint64_t>(slot);

    float pos[2] = {0.0f, 0.0f};
    ReadBytes(m_layout.positionOffset + idx * 8u, pos, sizeof(pos));
    rec.position = Vec2(pos[0], pos[1]);

    float vel[2] = {0.0f, 0.0f};
    ReadBytes(m_layout.velocityOffset + idx * 8u, vel, sizeof(vel));
    rec.velocity = Vec2(vel[0], vel[1]);

    uint32_t lifeExp[2] = {0u, 0u};
    ReadBytes(m_layout.lifetimeExpireOffset + idx * 8u, lifeExp, sizeof(lifeExp));
    memcpy(&rec.lifetime, &lifeExp[0], sizeof(float));
    rec.expireStepDelta = lifeExp[1];

    uint32_t seqWords[2] = {0u, 0u};
    ReadBytes(m_layout.birthSeqOffset + idx * 8u, seqWords, sizeof(seqWords));
    rec.birthSeq = static_cast<uint64_t>(seqWords[0]) | (static_cast<uint64_t>(seqWords[1]) << 32u);

    float rotVel[2] = {0.0f, 0.0f};
    ReadBytes(m_layout.rotationAngVelOffset + idx * 8u, rotVel, sizeof(rotVel));
    rec.rotation = rotVel[0];
    rec.angularVelocity = rotVel[1];

    float sz[2] = {0.0f, 0.0f};
    ReadBytes(m_layout.sizeOffset + idx * 8u, sz, sizeof(sz));
    rec.size = Vec2(sz[0], sz[1]);

    ReadBytes(m_layout.colorOffset + idx * 4u, &rec.colorRGBA, sizeof(uint32_t));

    uint32_t stepWords[2] = {0u, 0u};
    ReadBytes(m_layout.birthStepOffset + idx * 8u, stepWords, sizeof(stepWords));
    rec.birthStep = static_cast<uint64_t>(stepWords[0]) | (static_cast<uint64_t>(stepWords[1]) << 32u);

    if (m_layout.HasCustom1()) {
        ReadBytes(m_layout.custom1Offset + idx * 16u, rec.custom1, sizeof(rec.custom1));
    }
    if (m_layout.HasCustom2()) {
        ReadBytes(m_layout.custom2Offset + idx * 16u, rec.custom2, sizeof(rec.custom2));
    }
    return rec;
}

void StatePageBuffer::WriteParticle(uint32_t slot, const ComputeParticleRecord& record) noexcept {
    if (!IsAllocated() || slot >= m_layout.capacity) {
        return;
    }
    const uint64_t idx = static_cast<uint64_t>(slot);

    const float pos[2] = {record.position.x, record.position.y};
    WriteBytes(m_layout.positionOffset + idx * 8u, pos, sizeof(pos));

    const float vel[2] = {record.velocity.x, record.velocity.y};
    WriteBytes(m_layout.velocityOffset + idx * 8u, vel, sizeof(vel));

    uint32_t lifeExp[2] = {0u, record.expireStepDelta};
    memcpy(&lifeExp[0], &record.lifetime, sizeof(float));
    WriteBytes(m_layout.lifetimeExpireOffset + idx * 8u, lifeExp, sizeof(lifeExp));

    const uint32_t seqWords[2] = {
        static_cast<uint32_t>(record.birthSeq & 0xFFFFFFFFu),
        static_cast<uint32_t>((record.birthSeq >> 32u) & 0xFFFFFFFFu),
    };
    WriteBytes(m_layout.birthSeqOffset + idx * 8u, seqWords, sizeof(seqWords));

    const float rotVel[2] = {record.rotation, record.angularVelocity};
    WriteBytes(m_layout.rotationAngVelOffset + idx * 8u, rotVel, sizeof(rotVel));

    const float sz[2] = {record.size.x, record.size.y};
    WriteBytes(m_layout.sizeOffset + idx * 8u, sz, sizeof(sz));

    WriteBytes(m_layout.colorOffset + idx * 4u, &record.colorRGBA, sizeof(uint32_t));

    const uint32_t stepWords[2] = {
        static_cast<uint32_t>(record.birthStep & 0xFFFFFFFFu),
        static_cast<uint32_t>((record.birthStep >> 32u) & 0xFFFFFFFFu),
    };
    WriteBytes(m_layout.birthStepOffset + idx * 8u, stepWords, sizeof(stepWords));

    if (m_layout.HasCustom1()) {
        WriteBytes(m_layout.custom1Offset + idx * 16u, record.custom1, sizeof(record.custom1));
    }
    if (m_layout.HasCustom2()) {
        WriteBytes(m_layout.custom2Offset + idx * 16u, record.custom2, sizeof(record.custom2));
    }
}

uint64_t StatePageBuffer::ComputeContentDigest(uint64_t seed) const noexcept {
    uint64_t h = seed == 0u ? kFnvOffsetBasis64 : seed;
    MixU64(h, m_layout.layoutDigest);
    const StatePageHeader hdr = ReadHeader();
    MixU32(h, hdr.aliveCount);
    MixU32(h, hdr.capacity);
    MixU64(h, hdr.NextBirthSeq());
    MixU64(h, hdr.StepDropped());
    MixU64(h, hdr.SubstepIndex());
    const uint32_t count = hdr.aliveCount <= m_layout.capacity ? hdr.aliveCount : m_layout.capacity;
    for (uint32_t i = 0u; i < count; ++i) {
        const ComputeParticleRecord p = ReadParticle(i);
        MixU32(h, CanonicalF32Bits(p.position.x));
        MixU32(h, CanonicalF32Bits(p.position.y));
        MixU32(h, CanonicalF32Bits(p.velocity.x));
        MixU32(h, CanonicalF32Bits(p.velocity.y));
        MixU32(h, CanonicalF32Bits(p.lifetime));
        MixU32(h, p.expireStepDelta);
        MixU64(h, p.birthSeq);
        MixU32(h, CanonicalF32Bits(p.rotation));
        MixU32(h, CanonicalF32Bits(p.angularVelocity));
        MixU32(h, CanonicalF32Bits(p.size.x));
        MixU32(h, CanonicalF32Bits(p.size.y));
        MixU32(h, p.colorRGBA);
        MixU64(h, p.birthStep);
        if (m_layout.HasCustom1()) {
            for (uint32_t c = 0u; c < 4u; ++c) {
                MixU32(h, CanonicalF32Bits(p.custom1[c]));
            }
        }
        if (m_layout.HasCustom2()) {
            for (uint32_t c = 0u; c < 4u; ++c) {
                MixU32(h, CanonicalF32Bits(p.custom2[c]));
            }
        }
    }
    return h;
}

} // namespace nova::vfx::compute
