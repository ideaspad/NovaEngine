#include "compute_trail.hpp"

#include <math.h>
#include <string.h>

#include "compute_state_layout.hpp"
#include "hash/hash.hpp"

namespace nova::vfx::compute {
namespace {

[[nodiscard]] Error MakeTrailError(ErrorCode code, const char* message, uint32_t position = 0u) noexcept {
    return Error{code, StringView("VFX.Compute.Trail"), StringView(message), position};
}

[[nodiscard]] bool IsFiniteF32(float v) noexcept { return isfinite(v) != 0; }
[[nodiscard]] bool IsFiniteVec2(Vec2 v) noexcept { return IsFiniteF32(v.x) && IsFiniteF32(v.y); }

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

void MixF32(uint64_t& hash, float value) noexcept {
    uint32_t bits = 0u;
    memcpy(&bits, &value, sizeof(bits));
    if (bits == 0x80000000u) {
        bits = 0u;
    }
    MixU32(hash, bits);
}

[[nodiscard]] Vec2 SegmentNormal(Vec2 a, Vec2 b) noexcept {
    const float dx = b.x - a.x;
    const float dy = b.y - a.y;
    const float lenSq = dx * dx + dy * dy;
    if (!(lenSq > 1e-12f)) {
        return Vec2(0.0f, 1.0f);
    }
    const float invLen = 1.0f / sqrtf(lenSq);
    return Vec2(-dy * invLen, dx * invLen);
}

// Conservative segment-AABB intersection (retains long segments crossing the viewport even when both endpoints lie outside).
[[nodiscard]] bool SegmentIntersectsRect(Vec2 p0, Vec2 p1, float halfWidth, const ComputeViewportRect2D& vp) noexcept {
    if (!vp.enabled) {
        return true;
    }
    const float pad = halfWidth > 0.0f ? halfWidth : 0.0f;
    const float minX = vp.minX - pad;
    const float minY = vp.minY - pad;
    const float maxX = vp.maxX + pad;
    const float maxY = vp.maxY + pad;

    // Quick AABB reject.
    const float segMinX = p0.x < p1.x ? p0.x : p1.x;
    const float segMaxX = p0.x > p1.x ? p0.x : p1.x;
    const float segMinY = p0.y < p1.y ? p0.y : p1.y;
    const float segMaxY = p0.y > p1.y ? p0.y : p1.y;
    if (segMaxX < minX || segMinX > maxX || segMaxY < minY || segMinY > maxY) {
        return false;
    }

    // Liang-Barsky parametric clipping test on [0, 1].
    float t0 = 0.0f;
    float t1 = 1.0f;
    const float dx = p1.x - p0.x;
    const float dy = p1.y - p0.y;
    const float p[4] = {-dx, dx, -dy, dy};
    const float q[4] = {p0.x - minX, maxX - p0.x, p0.y - minY, maxY - p0.y};
    for (uint32_t i = 0u; i < 4u; ++i) {
        if (fabsf(p[i]) <= 1e-12f) {
            if (q[i] < 0.0f) {
                return false;
            }
        } else {
            const float r = q[i] / p[i];
            if (p[i] < 0.0f) {
                if (r > t1) {
                    return false;
                }
                if (r > t0) {
                    t0 = r;
                }
            } else {
                if (r < t0) {
                    return false;
                }
                if (r < t1) {
                    t1 = r;
                }
            }
        }
    }
    return t0 <= t1;
}

} // namespace

// ============================================================================
// ComputeTrailStripOutput
// ============================================================================

Result<void> ComputeTrailStripOutput::Initialize(AllocatorContext allocator) noexcept {
    if (!allocator.IsValid()) {
        return Result<void>::Failure(MakeTrailError(ErrorCode::InvalidArgument, "invalid allocator for strip output", 1u));
    }
    triangles = Array<ComputeTrailTriangleRecord>(allocator);
    vertices = Array<ComputeTrailVertex20>(allocator);
    indices = Array<uint32_t>(allocator);
    Clear();
    return Result<void>::Success();
}

void ComputeTrailStripOutput::Clear() noexcept {
    triangles.Clear();
    vertices.Clear();
    indices.Clear();
    qualifiedSegmentCount = 0u;
    visibleSegmentCount = 0u;
    triangleCount = 0u;
    directUpperBoundTriangles = 0u;
    indirectTriangleArgs = DrawIndexedIndirectArgs{3u, 0u, 0u, 0, 0u};
    budgetExceeded = false;
}

// ============================================================================
// ComputeTrailHistoryPage
// ============================================================================

Result<void> ComputeTrailHistoryPage::Initialize(AllocatorContext allocator, const ComputeTrailConfig& config,
                                                 float stepDtSeconds) noexcept {
    if (!allocator.IsValid()) {
        return Result<void>::Failure(MakeTrailError(ErrorCode::InvalidArgument, "invalid allocator", 2u));
    }
    if (config.capacity < 2u || config.capacity > 32767u) {
        return Result<void>::Failure(
            MakeTrailError(ErrorCode::InvalidArgument, "trail capacity must be in [2, 32767]", 3u));
    }
    if (!IsFiniteF32(config.minSpacing) || config.minSpacing < 0.0f || !IsFiniteF32(config.defaultWidth) ||
        config.defaultWidth < 0.0f || !IsFiniteF32(config.uvTilePeriod) || !(config.uvTilePeriod > 0.0f)) {
        return Result<void>::Failure(MakeTrailError(ErrorCode::InvalidArgument, "invalid trail config parameters", 4u));
    }
    const Result<uint32_t> expireDelta = QuantizeExpireStepDelta(config.pointLifetimeSeconds, stepDtSeconds);
    if (expireDelta.IsErr()) {
        return Result<void>::Failure(expireDelta.GetError());
    }

    Array<ComputeTrailPointRecord> records(allocator);
    if (!records.Reserve(config.capacity)) {
        return Result<void>::Failure(MakeTrailError(ErrorCode::OutOfMemory, "failed to reserve trail history page", 5u));
    }

    m_allocator = allocator;
    m_config = config;
    m_expireStepDelta = expireDelta.Value();
    m_records = std::move(records);
    m_counters = ComputeTrailCounters{};
    m_pendingBreakAll = false;
    m_initialized = true;
    return Result<void>::Success();
}

void ComputeTrailHistoryPage::Reset() noexcept {
    m_records.Reset();
    m_counters = ComputeTrailCounters{};
    m_pendingBreakAll = false;
    m_initialized = false;
}

void ComputeTrailHistoryPage::ClearHistory() noexcept {
    m_records.Clear();
    m_pendingBreakAll = false;
}

Result<void> ComputeTrailHistoryPage::CopyFrom(const ComputeTrailHistoryPage& src) noexcept {
    if (!m_initialized || !src.m_initialized) {
        return Result<void>::Failure(MakeTrailError(ErrorCode::InvalidState, "ComputeTrailHistoryPage not initialized", 6u));
    }
    if (m_config.capacity != src.m_config.capacity) {
        return Result<void>::Failure(
            MakeTrailError(ErrorCode::IncompatibleContent, "trail page capacity mismatch on copy", 7u));
    }
    m_config = src.m_config;
    m_expireStepDelta = src.m_expireStepDelta;
    m_pendingBreakAll = src.m_pendingBreakAll;
    m_counters = src.m_counters;
    m_records.Clear();
    for (size_t i = 0u; i < src.m_records.Size(); ++i) {
        if (!m_records.TryPushBack(src.m_records[i])) {
            return Result<void>::Failure(MakeTrailError(ErrorCode::OutOfMemory, "trail page copy failed", 8u));
        }
    }
    return Result<void>::Success();
}

void ComputeTrailHistoryPage::ExpireAtStep(uint64_t currentStep) noexcept {
    if (!m_initialized || m_records.IsEmpty()) {
        return;
    }
    size_t writeIdx = 0u;
    for (size_t i = 0u; i < m_records.Size(); ++i) {
        const ComputeTrailPointRecord rec = m_records[i];
        if (!rec.alive || currentStep >= rec.expireStep) {
            ++m_counters.samplesExpired;
            // Promote ONLY the true chain successor (never break an unrelated interleaved emitter's chain).
            for (size_t k = i + 1u; k < m_records.Size(); ++k) {
                if (ShouldConnect(rec, m_records[k])) {
                    m_records[k].breakSegment = true;
                    break;
                }
            }
            continue;
        }
        m_records[writeIdx++] = rec;
    }
    while (m_records.Size() > writeIdx) {
        m_records.PopBack();
    }
}

Result<bool> ComputeTrailHistoryPage::AppendTrailSample(uint32_t ownerInstanceGen, uint32_t playGeneration,
                                                        uint32_t emitterId, uint64_t ownerBirthSeq,
                                                        uint64_t currentStep, Vec2 position, float width,
                                                        uint32_t colorRGBA, uint32_t referenceFrameGen,
                                                        bool forceBreak) noexcept {
    if (!m_initialized) {
        return Result<bool>::Failure(MakeTrailError(ErrorCode::InvalidState, "trail page uninitialized", 10u));
    }
    if (ownerInstanceGen == 0u || playGeneration == 0u || emitterId == 0u) {
        return Result<bool>::Failure(MakeTrailError(
            ErrorCode::InvalidArgument, "trail identity (instanceGen/playGen/emitterId) must be non-zero", 13u));
    }
    if (!IsFiniteVec2(position) || !IsFiniteF32(width) || width < 0.0f) {
        ++m_counters.nonFiniteRejected;
        return Result<bool>::Failure(MakeTrailError(ErrorCode::InvalidArgument, "non-finite trail position or width", 11u));
    }

    // Locate the most recent record for this exact (instanceGen, playGen, emitterId, ownerBirthSeq).
    const ComputeTrailPointRecord* lastSameOwner = nullptr;
    for (size_t i = m_records.Size(); i > 0u; --i) {
        const ComputeTrailPointRecord& r = m_records[i - 1u];
        if (r.ownerInstanceGen == ownerInstanceGen && r.playGeneration == playGeneration &&
            r.emitterId == emitterId && r.ownerBirthSeq == ownerBirthSeq) {
            lastSameOwner = &r;
            break;
        }
    }

    const bool frameChanged = (lastSameOwner != nullptr && lastSameOwner->referenceFrameGen != referenceFrameGen);
    const bool isBreak = forceBreak || m_pendingBreakAll || (lastSameOwner == nullptr) || frameChanged;
    float arcLen = 0.0f;
    uint32_t nextOrdinal = 0u;

    if (lastSameOwner != nullptr) {
        nextOrdinal = lastSameOwner->sampleOrdinal + 1u;
        const float dx = position.x - lastSameOwner->position.x;
        const float dy = position.y - lastSameOwner->position.y;
        const float dist = sqrtf(dx * dx + dy * dy);
        if (!isBreak) {
            if (!(dist > 1e-6f)) {
                ++m_counters.zeroLengthSkipped;
                return Result<bool>::Success(false);
            }
            if (m_config.minSpacing > 0.0f && dist + 1e-6f < m_config.minSpacing) {
                return Result<bool>::Success(false);
            }
            arcLen = lastSameOwner->cumulativeArcLength + dist;
        } else {
            arcLen = 0.0f;
        }
    }

    if (m_records.Size() >= m_config.capacity) {
        if (!m_config.allowRollingEviction) {
            ++m_counters.capacityOverflowCount;
            return Result<bool>::Failure(MakeTrailError(ErrorCode::OutOfCapacity, "trail history capacity exceeded", 12u));
        }
        // Evict oldest point; promote its actual chain successor to new segment head so interleaved emitters stay intact.
        const ComputeTrailPointRecord evicted = m_records[0u];
        for (size_t k = 1u; k < m_records.Size(); ++k) {
            if (ShouldConnect(evicted, m_records[k])) {
                m_records[k].breakSegment = true;
                break;
            }
        }
        for (size_t i = 1u; i < m_records.Size(); ++i) {
            m_records[i - 1u] = m_records[i];
        }
        m_records.PopBack();
        ++m_counters.samplesEvicted;
    }

    ComputeTrailPointRecord rec{};
    rec.ownerInstanceGen = ownerInstanceGen;
    rec.playGeneration = playGeneration;
    rec.emitterId = emitterId;
    rec.bandId = 0u;
    rec.ownerBirthSeq = ownerBirthSeq;
    rec.predecessorBirthSeq = lastSameOwner != nullptr ? lastSameOwner->ownerBirthSeq : kNoPredecessorBirthSeq;
    rec.sampleOrdinal = nextOrdinal;
    rec.referenceFrameGen = referenceFrameGen;
    rec.breakSegment = isBreak;
    rec.alive = true;
    rec.sampleStep = currentStep;
    rec.expireStep = currentStep + static_cast<uint64_t>(m_expireStepDelta);
    rec.position = position;
    rec.cumulativeArcLength = arcLen;
    rec.width = width > 0.0f ? width : m_config.defaultWidth;
    rec.colorRGBA = colorRGBA;

    if (isBreak && lastSameOwner != nullptr) {
        ++m_counters.segmentBreaksRecorded;
    }
    m_pendingBreakAll = false;
    (void)m_records.TryPushBack(rec);
    ++m_counters.samplesAppended;
    return Result<bool>::Success(true);
}

Result<bool> ComputeTrailHistoryPage::AppendRibbonPoint(uint32_t ownerInstanceGen, uint32_t playGeneration,
                                                        uint32_t emitterId, uint32_t bandId, uint64_t ownerBirthSeq,
                                                        uint64_t predecessorBirthSeq, uint64_t currentStep,
                                                        Vec2 position, float width, uint32_t colorRGBA,
                                                        uint32_t referenceFrameGen, bool forceBreak) noexcept {
    if (!m_initialized) {
        return Result<bool>::Failure(MakeTrailError(ErrorCode::InvalidState, "ribbon page uninitialized", 20u));
    }
    if (ownerInstanceGen == 0u || playGeneration == 0u || emitterId == 0u) {
        return Result<bool>::Failure(MakeTrailError(
            ErrorCode::InvalidArgument, "ribbon identity (instanceGen/playGen/emitterId) must be non-zero", 23u));
    }
    if (!IsFiniteVec2(position) || !IsFiniteF32(width) || width < 0.0f) {
        ++m_counters.nonFiniteRejected;
        return Result<bool>::Failure(MakeTrailError(ErrorCode::InvalidArgument, "non-finite ribbon position or width", 21u));
    }

    // Find explicit predecessor record if specified.
    const ComputeTrailPointRecord* pred = nullptr;
    if (predecessorBirthSeq != kNoPredecessorBirthSeq) {
        for (size_t i = m_records.Size(); i > 0u; --i) {
            const ComputeTrailPointRecord& r = m_records[i - 1u];
            if (r.ownerInstanceGen == ownerInstanceGen && r.playGeneration == playGeneration &&
                r.emitterId == emitterId && r.bandId == bandId && r.ownerBirthSeq == predecessorBirthSeq) {
                pred = &r;
                break;
            }
        }
    }

    const bool isBreak =
        forceBreak || m_pendingBreakAll || (pred == nullptr) || (pred->referenceFrameGen != referenceFrameGen);
    float arcLen = 0.0f;
    if (!isBreak && pred != nullptr) {
        const float dx = position.x - pred->position.x;
        const float dy = position.y - pred->position.y;
        const float dist = sqrtf(dx * dx + dy * dy);
        if (!(dist > 1e-6f)) {
            ++m_counters.zeroLengthSkipped;
            return Result<bool>::Success(false);
        }
        arcLen = pred->cumulativeArcLength + dist;
    }

    if (m_records.Size() >= m_config.capacity) {
        if (!m_config.allowRollingEviction) {
            ++m_counters.capacityOverflowCount;
            return Result<bool>::Failure(MakeTrailError(ErrorCode::OutOfCapacity, "ribbon history capacity exceeded", 22u));
        }
        const ComputeTrailPointRecord evicted = m_records[0u];
        for (size_t k = 1u; k < m_records.Size(); ++k) {
            if (ShouldConnect(evicted, m_records[k])) {
                m_records[k].breakSegment = true;
                break;
            }
        }
        for (size_t i = 1u; i < m_records.Size(); ++i) {
            m_records[i - 1u] = m_records[i];
        }
        m_records.PopBack();
        ++m_counters.samplesEvicted;
    }

    ComputeTrailPointRecord rec{};
    rec.ownerInstanceGen = ownerInstanceGen;
    rec.playGeneration = playGeneration;
    rec.emitterId = emitterId;
    rec.bandId = bandId;
    rec.ownerBirthSeq = ownerBirthSeq;
    rec.predecessorBirthSeq = predecessorBirthSeq;
    rec.sampleOrdinal = pred != nullptr ? (pred->sampleOrdinal + 1u) : 0u;
    rec.referenceFrameGen = referenceFrameGen;
    rec.breakSegment = isBreak;
    rec.alive = true;
    rec.sampleStep = currentStep;
    rec.expireStep = currentStep + static_cast<uint64_t>(m_expireStepDelta);
    rec.position = position;
    rec.cumulativeArcLength = arcLen;
    rec.width = width > 0.0f ? width : m_config.defaultWidth;
    rec.colorRGBA = colorRGBA;

    if (isBreak && pred != nullptr) {
        ++m_counters.segmentBreaksRecorded;
    }
    m_pendingBreakAll = false;
    (void)m_records.TryPushBack(rec);
    ++m_counters.samplesAppended;
    return Result<bool>::Success(true);
}

void ComputeTrailHistoryPage::RemoveParticleRecords(uint32_t ownerInstanceGen, uint32_t playGeneration,
                                                    uint32_t emitterId, uint64_t ownerBirthSeq) noexcept {
    if (!m_initialized || m_records.IsEmpty()) {
        return;
    }
    // Remove matching records WITHOUT rewriting successor's predecessorBirthSeq,
    // so removing B from A->B, C->D leaves only C->D (and breaks any B->X).
    size_t writeIdx = 0u;
    for (size_t i = 0u; i < m_records.Size(); ++i) {
        const ComputeTrailPointRecord& r = m_records[i];
        if (r.ownerInstanceGen == ownerInstanceGen && r.playGeneration == playGeneration &&
            r.emitterId == emitterId && r.ownerBirthSeq == ownerBirthSeq) {
            ++m_counters.samplesExpired;
            continue;
        }
        m_records[writeIdx++] = r;
    }
    while (m_records.Size() > writeIdx) {
        m_records.PopBack();
    }
}

void ComputeTrailHistoryPage::MarkBreakAll() noexcept {
    m_pendingBreakAll = true;
}

bool ComputeTrailHistoryPage::ShouldConnect(const ComputeTrailPointRecord& a,
                                            const ComputeTrailPointRecord& b) const noexcept {
    if (!a.alive || !b.alive || b.breakSegment) {
        return false;
    }
    if (a.ownerInstanceGen != b.ownerInstanceGen || a.playGeneration != b.playGeneration ||
        a.emitterId != b.emitterId || a.bandId != b.bandId || a.referenceFrameGen != b.referenceFrameGen) {
        return false;
    }
    if (m_config.mode == ComputeTrailMode::TrailPerParticle) {
        // Must share the EXACT same stable particle birthSeq and consecutive sampleOrdinal.
        return a.ownerBirthSeq == b.ownerBirthSeq && b.sampleOrdinal == (a.sampleOrdinal + 1u);
    }
    // RibbonChain: b must explicitly name a's stable birthSeq as its predecessor (never connect across a removed node!).
    return b.predecessorBirthSeq != kNoPredecessorBirthSeq && b.predecessorBirthSeq == a.ownerBirthSeq &&
           b.ownerBirthSeq != a.ownerBirthSeq;
}

Result<void> ComputeTrailHistoryPage::BuildStripForViewport(const ComputeViewportRect2D& viewport,
                                                            uint32_t maxTriangleBudget,
                                                            ComputeTrailStripOutput& outStrip,
                                                            uint32_t maxVertexBudget,
                                                            uint32_t maxIndexBudget) const noexcept {
    return BuildStripForEmitterViewport(0u, viewport, maxTriangleBudget, outStrip, maxVertexBudget, maxIndexBudget);
}

Result<void> ComputeTrailHistoryPage::BuildStripForEmitterViewport(uint32_t emitterIdFilter,
                                                                   const ComputeViewportRect2D& viewport,
                                                                   uint32_t maxTriangleBudget,
                                                                   ComputeTrailStripOutput& outStrip,
                                                                   uint32_t maxVertexBudget,
                                                                   uint32_t maxIndexBudget) const noexcept {
    outStrip.Clear();
    if (!m_initialized) {
        return Result<void>::Failure(MakeTrailError(ErrorCode::InvalidState, "trail page uninitialized", 30u));
    }
    outStrip.directUpperBoundTriangles = m_config.capacity > 1u ? (m_config.capacity - 1u) * 2u : 0u;

    const size_t n = m_records.Size();
    if (n < 2u) {
        outStrip.indirectTriangleArgs = DrawIndexedIndirectArgs{3u, 0u, 0u, 0, 0u};
        return Result<void>::Success();
    }

    // Pass 1: count qualified and viewport-visible segments atomically before writing any output.
    uint32_t qualifiedCount = 0u;
    uint32_t visibleCount = 0u;

    // For TrailPerParticle / RibbonChain, find each record's unique predecessor by stable identity.
    // (For contiguous strips of T points, this matches exact pairs (i-1, i) -> T-1 segments -> 2*(T-1) triangles.)
    auto findPredecessorIndex = [&](size_t idx) noexcept -> size_t {
        const ComputeTrailPointRecord& b = m_records[idx];
        if (b.breakSegment || !b.alive) {
            return n;
        }
        if (emitterIdFilter != 0u && b.emitterId != emitterIdFilter) {
            return n;
        }
        // Check immediate predecessor first (fast path for ordered histories), then scan backward for interleaved chains.
        if (idx > 0u && ShouldConnect(m_records[idx - 1u], b)) {
            return idx - 1u;
        }
        for (size_t j = idx; j > 0u; --j) {
            if (ShouldConnect(m_records[j - 1u], b)) {
                return j - 1u;
            }
        }
        return n;
    };

    // Per-chain max arc length for Stretch UV so interleaved multi-emitter chains never distort each other's UVs.
    auto chainMaxArcLength = [&](const ComputeTrailPointRecord& sample) noexcept -> float {
        float maxArc = sample.cumulativeArcLength;
        for (size_t k = 0u; k < n; ++k) {
            const ComputeTrailPointRecord& r = m_records[k];
            if (!r.alive) {
                continue;
            }
            if (r.ownerInstanceGen != sample.ownerInstanceGen || r.playGeneration != sample.playGeneration ||
                r.emitterId != sample.emitterId || r.bandId != sample.bandId) {
                continue;
            }
            if (m_config.mode == ComputeTrailMode::TrailPerParticle && r.ownerBirthSeq != sample.ownerBirthSeq) {
                continue;
            }
            if (r.cumulativeArcLength > maxArc) {
                maxArc = r.cumulativeArcLength;
            }
        }
        return maxArc;
    };

    for (size_t i = 1u; i < n; ++i) {
        const size_t predIdx = findPredecessorIndex(i);
        if (predIdx >= n) {
            continue;
        }
        const ComputeTrailPointRecord& a = m_records[predIdx];
        const ComputeTrailPointRecord& b = m_records[i];
        const float dx = b.position.x - a.position.x;
        const float dy = b.position.y - a.position.y;
        if (!(dx * dx + dy * dy > 1e-12f)) {
            continue;
        }
        ++qualifiedCount;
        const float halfW = 0.5f * (a.width > b.width ? a.width : b.width);
        if (SegmentIntersectsRect(a.position, b.position, halfW, viewport)) {
            ++visibleCount;
        }
    }

    outStrip.qualifiedSegmentCount = qualifiedCount;
    outStrip.visibleSegmentCount = visibleCount;

    if (visibleCount == 0u) {
        outStrip.indirectTriangleArgs = DrawIndexedIndirectArgs{3u, 0u, 0u, 0, 0u};
        return Result<void>::Success();
    }

    // Atomic capacity & budget check BEFORE writing any triangle/vertex (particle-compute.md §5.1, V07).
    uint64_t neededTris = 0u;
    uint64_t neededVerts = 0u;
    uint64_t neededIndices = 0u;
    if (!CheckMulU64(visibleCount, 2u, neededTris) || !CheckMulU64(visibleCount, 4u, neededVerts) ||
        !CheckMulU64(visibleCount, 6u, neededIndices)) {
        outStrip.budgetExceeded = true;
        return Result<void>::Failure(MakeTrailError(ErrorCode::SizeOverflow, "trail strip geometry count overflow", 31u));
    }
    if (neededTris > maxTriangleBudget || neededVerts > maxVertexBudget || neededIndices > maxIndexBudget) {
        outStrip.budgetExceeded = true;
        outStrip.Clear();
        outStrip.qualifiedSegmentCount = qualifiedCount;
        outStrip.visibleSegmentCount = visibleCount;
        outStrip.budgetExceeded = true;
        return Result<void>::Failure(
            MakeTrailError(ErrorCode::OutOfCapacity, "trail strip exceeds atomic triangle/vertex/index budget", 32u));
    }

    if (!outStrip.triangles.Reserve(static_cast<size_t>(neededTris)) ||
        !outStrip.vertices.Reserve(static_cast<size_t>(neededVerts)) ||
        !outStrip.indices.Reserve(static_cast<size_t>(neededIndices))) {
        outStrip.Clear();
        return Result<void>::Failure(MakeTrailError(ErrorCode::OutOfMemory, "trail strip buffer reservation failed", 33u));
    }

    // Pass 2: emit exact triangles and vertices. UV derives from original cumulativeArcLength (never jumps on cull/expiry).
    for (size_t i = 1u; i < n; ++i) {
        const size_t predIdx = findPredecessorIndex(i);
        if (predIdx >= n) {
            continue;
        }
        const ComputeTrailPointRecord& a = m_records[predIdx];
        const ComputeTrailPointRecord& b = m_records[i];
        const float dx = b.position.x - a.position.x;
        const float dy = b.position.y - a.position.y;
        if (!(dx * dx + dy * dy > 1e-12f)) {
            continue;
        }
        const float halfWMax = 0.5f * (a.width > b.width ? a.width : b.width);
        if (!SegmentIntersectsRect(a.position, b.position, halfWMax, viewport)) {
            continue;
        }

        const Vec2 normal = SegmentNormal(a.position, b.position);
        const float ha = 0.5f * a.width;
        const float hb = 0.5f * b.width;

        float ua = 0.0f;
        float ub = 1.0f;
        if (m_config.uvMode == ComputeTrailUvMode::TileArcLength) {
            ua = a.cumulativeArcLength / m_config.uvTilePeriod;
            ub = b.cumulativeArcLength / m_config.uvTilePeriod;
        } else {
            const float chainMax = chainMaxArcLength(b);
            const float denom = chainMax > 1e-6f ? chainMax : 1.0f;
            ua = a.cumulativeArcLength / denom;
            ub = b.cumulativeArcLength / denom;
        }

        const ComputeTrailVertex20 aL{a.position.x - normal.x * ha, a.position.y - normal.y * ha, a.colorRGBA, ua, 0.0f};
        const ComputeTrailVertex20 aR{a.position.x + normal.x * ha, a.position.y + normal.y * ha, a.colorRGBA, ua, 1.0f};
        const ComputeTrailVertex20 bL{b.position.x - normal.x * hb, b.position.y - normal.y * hb, b.colorRGBA, ub, 0.0f};
        const ComputeTrailVertex20 bR{b.position.x + normal.x * hb, b.position.y + normal.y * hb, b.colorRGBA, ub, 1.0f};

        const uint32_t baseV = static_cast<uint32_t>(outStrip.vertices.Size());
        (void)outStrip.vertices.TryPushBack(aL);
        (void)outStrip.vertices.TryPushBack(aR);
        (void)outStrip.vertices.TryPushBack(bL);
        (void)outStrip.vertices.TryPushBack(bR);

        (void)outStrip.indices.TryPushBack(baseV + 0u);
        (void)outStrip.indices.TryPushBack(baseV + 1u);
        (void)outStrip.indices.TryPushBack(baseV + 2u);
        (void)outStrip.indices.TryPushBack(baseV + 2u);
        (void)outStrip.indices.TryPushBack(baseV + 1u);
        (void)outStrip.indices.TryPushBack(baseV + 3u);

        (void)outStrip.triangles.TryPushBack(ComputeTrailTriangleRecord{aL, aR, bL});
        (void)outStrip.triangles.TryPushBack(ComputeTrailTriangleRecord{bL, aR, bR});
    }

    outStrip.triangleCount = static_cast<uint32_t>(outStrip.triangles.Size());
    outStrip.indirectTriangleArgs = DrawIndexedIndirectArgs{3u, outStrip.triangleCount, 0u, 0, 0u};
    return Result<void>::Success();
}

uint32_t ComputeTrailHistoryPage::LivePointCountForEmitter(uint32_t emitterId) const noexcept {
    if (!m_initialized) {
        return 0u;
    }
    uint32_t count = 0u;
    for (size_t i = 0u; i < m_records.Size(); ++i) {
        if (m_records[i].alive && m_records[i].emitterId == emitterId) {
            ++count;
        }
    }
    return count;
}

uint32_t ComputeTrailHistoryPage::LivePointCountForPlayGeneration(uint32_t playGeneration) const noexcept {
    if (!m_initialized) {
        return 0u;
    }
    uint32_t count = 0u;
    for (size_t i = 0u; i < m_records.Size(); ++i) {
        if (m_records[i].alive && m_records[i].playGeneration == playGeneration) {
            ++count;
        }
    }
    return count;
}

bool ComputeTrailHistoryPage::HasStalePlayGenerationRecords(uint32_t activePlayGeneration) const noexcept {
    if (!m_initialized) {
        return false;
    }
    for (size_t i = 0u; i < m_records.Size(); ++i) {
        if (m_records[i].alive && m_records[i].playGeneration != activePlayGeneration) {
            return true;
        }
    }
    return false;
}

uint32_t ComputeTrailHistoryPage::PurgeStalePlayGenerations(uint32_t activePlayGeneration) noexcept {
    if (!m_initialized || m_records.IsEmpty()) {
        return 0u;
    }
    size_t writeIdx = 0u;
    uint32_t purged = 0u;
    for (size_t i = 0u; i < m_records.Size(); ++i) {
        const ComputeTrailPointRecord& r = m_records[i];
        if (!r.alive || r.playGeneration != activePlayGeneration) {
            ++purged;
            ++m_counters.samplesExpired;
            continue;
        }
        m_records[writeIdx++] = r;
    }
    while (m_records.Size() > writeIdx) {
        m_records.PopBack();
    }
    return purged;
}

Result<void> ComputeTrailHistoryPage::ExportP15Points(Array<ComputeTrailP15Point>& outPoints) const noexcept {
    outPoints.Clear();
    if (!m_initialized) {
        return Result<void>::Failure(MakeTrailError(ErrorCode::InvalidState, "trail page uninitialized", 40u));
    }
    if (!m_records.IsEmpty() && !outPoints.Reserve(m_records.Size())) {
        return Result<void>::Failure(MakeTrailError(ErrorCode::OutOfMemory, "failed to reserve P15 export points", 41u));
    }
    for (size_t i = 0u; i < m_records.Size(); ++i) {
        const ComputeTrailPointRecord& r = m_records[i];
        ComputeTrailP15Point pt{};
        pt.position = r.position;
        pt.width = r.width;
        pt.colorRGBA = r.colorRGBA;
        pt.cumulativeArcLength = r.cumulativeArcLength;
        pt.ownerBirthSeq = r.ownerBirthSeq;
        pt.breakSegment = r.breakSegment;
        (void)outPoints.TryPushBack(pt);
    }
    return Result<void>::Success();
}

uint64_t ComputeTrailHistoryPage::ComputeDigest(uint64_t seed) const noexcept {
    uint64_t h = seed == 0u ? kFnvOffsetBasis64 : seed;
    MixU32(h, static_cast<uint32_t>(m_records.Size()));
    for (size_t i = 0u; i < m_records.Size(); ++i) {
        const ComputeTrailPointRecord& r = m_records[i];
        MixU32(h, r.ownerInstanceGen);
        MixU32(h, r.playGeneration);
        MixU32(h, r.emitterId);
        MixU32(h, r.bandId);
        MixU64(h, r.ownerBirthSeq);
        MixU64(h, r.predecessorBirthSeq);
        MixU32(h, r.sampleOrdinal);
        MixU32(h, r.breakSegment ? 1u : 0u);
        MixU64(h, r.sampleStep);
        MixU64(h, r.expireStep);
        MixF32(h, r.position.x);
        MixF32(h, r.position.y);
        MixF32(h, r.cumulativeArcLength);
        MixF32(h, r.width);
        MixU32(h, r.colorRGBA);
    }
    return h;
}

} // namespace nova::vfx::compute
