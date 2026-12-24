#pragma once

#include <math.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>
#include <time.h>

#include "backends/null/null_device.hpp"
#include "hash/hash.hpp"
#include "memory/allocator.hpp"
#include "sequence/array.hpp"
#include "sequence/fixed_array.hpp"
#include "vfx.hpp"

namespace nova::vfx::stress {

inline void SaturatingIncU32(uint32_t& value) noexcept {
    if (value != UINT32_MAX) {
        ++value;
    }
}

inline void SaturatingIncU64(uint64_t& value) noexcept {
    if (value != UINT64_MAX) {
        ++value;
    }
}

// Canonical IEEE-754 binary32 bits: normalizes -0.0f to +0.0f and all NaN
// payloads/sign-bits to canonical quiet NaN (0x7FC00000) for cross-platform hashing.
[[nodiscard]] inline uint32_t CanonicalStressFloatBits(float v) noexcept {
    uint32_t bits = 0u;
    memcpy(&bits, &v, sizeof(bits));
    if (bits == 0x80000000u) {
        return 0u;
    }
    if ((bits & 0x7F800000u) == 0x7F800000u && (bits & 0x007FFFFFu) != 0u) {
        return 0x7FC00000u;
    }
    return bits;
}

// High-resolution monotonic clock with zero STL and POSIX/WASI CLOCK_MONOTONIC.
struct HostClock {
    uint64_t freq = UINT64_C(1000000000);

    HostClock() noexcept = default;

    [[nodiscard]] uint64_t NowNs() const noexcept {
        struct timespec ts{};
        if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0 || ts.tv_sec < 0 || ts.tv_nsec < 0) {
            return 0u;
        }
        constexpr uint64_t kNsPerSec = UINT64_C(1000000000);
        const uint64_t sec = static_cast<uint64_t>(ts.tv_sec);
        const uint64_t nsec = static_cast<uint64_t>(ts.tv_nsec);
        if (sec > UINT64_MAX / kNsPerSec) {
            return UINT64_MAX;
        }
        const uint64_t base = sec * kNsPerSec;
        return (nsec > UINT64_MAX - base) ? UINT64_MAX : (base + nsec);
    }
};

// Deterministic canonical FNV-1a 64-bit hash helpers.
struct Hasher64 {
    uint64_t value = kFnvOffsetBasis64;

    void MixU32(uint32_t v) noexcept {
        for (uint32_t shift = 0u; shift < 32u; shift += 8u) {
            value ^= static_cast<uint64_t>((v >> shift) & 0xFFu);
            value *= kFnvPrime64;
        }
    }

    void MixU64(uint64_t v) noexcept {
        MixU32(static_cast<uint32_t>(v & 0xFFFFFFFFu));
        MixU32(static_cast<uint32_t>((v >> 32u) & 0xFFFFFFFFu));
    }

    void MixFloat(float v) noexcept { MixU32(CanonicalStressFloatBits(v)); }

    void MixVec3(Vec3 v) noexcept {
        MixFloat(v.x);
        MixFloat(v.y);
        MixFloat(v.z);
    }
};

// Zero-STL in-place insertion sort for small benchmark sample arrays.
inline void SortU64Ascending(uint64_t* data, size_t count) noexcept {
    if (data == nullptr || count < 2u) {
        return;
    }
    for (size_t i = 1u; i < count; ++i) {
        const uint64_t key = data[i];
        size_t j = i;
        while (j > 0u && data[j - 1u] > key) {
            data[j] = data[j - 1u];
            --j;
        }
        data[j] = key;
    }
}

// Budget-capped allocator wrapping a backing HeapAllocator for deterministic OOM injection.
class BoundedAllocator final : public IAllocator {
public:
    BoundedAllocator(HeapAllocator& backing, uint64_t maxActiveBytes, uint64_t maxAllocCalls = UINT64_MAX) noexcept
        : m_backing(backing),
          m_instanceId(NextAllocatorInstanceId()),
          m_maxActiveBytes(maxActiveBytes),
          m_maxAllocCalls(maxAllocCalls) {}

    ~BoundedAllocator() override = default;
    BoundedAllocator(const BoundedAllocator&) = delete;
    BoundedAllocator& operator=(const BoundedAllocator&) = delete;

    [[nodiscard]] AllocatorContext Context() noexcept { return MakeAllocatorContext(*this); }
    [[nodiscard]] uint64_t InstanceId() const noexcept override { return m_instanceId; }

    void SetLimits(uint64_t maxActiveBytes, uint64_t maxAllocCalls = UINT64_MAX) noexcept {
        m_maxActiveBytes = maxActiveBytes;
        m_maxAllocCalls = maxAllocCalls;
    }

    [[nodiscard]] void* Allocate(size_t sizeBytes, size_t alignment) noexcept override {
        const uint64_t reqBytes = static_cast<uint64_t>(sizeBytes);
        if (m_allocCalls >= m_maxAllocCalls) {
            SaturatingIncU64(m_rejectedCalls);
            return nullptr;
        }
        if (reqBytes > m_maxActiveBytes || m_activeBytes > m_maxActiveBytes - reqBytes ||
            m_activeBytes > UINT64_MAX - reqBytes) {
            SaturatingIncU64(m_rejectedCalls);
            return nullptr;
        }
        void* ptr = m_backing.Allocate(sizeBytes, alignment);
        if (ptr == nullptr) {
            SaturatingIncU64(m_rejectedCalls);
            return nullptr;
        }
        m_activeBytes += reqBytes;
        SaturatingIncU64(m_activeCount);
        SaturatingIncU64(m_allocCalls);
        return ptr;
    }

    [[nodiscard]] bool Deallocate(void* ptr, size_t sizeBytes, size_t alignment) noexcept override {
        const bool ok = m_backing.Deallocate(ptr, sizeBytes, alignment);
        if (ok) {
            const uint64_t freedBytes = static_cast<uint64_t>(sizeBytes);
            m_activeBytes = (m_activeBytes >= freedBytes) ? (m_activeBytes - freedBytes) : 0u;
            if (m_activeCount > 0u) {
                --m_activeCount;
            }
        }
        return ok;
    }

    [[nodiscard]] uint64_t ActiveBytes() const noexcept { return m_activeBytes; }
    [[nodiscard]] uint64_t ActiveCount() const noexcept { return m_activeCount; }
    [[nodiscard]] uint64_t AllocCalls() const noexcept { return m_allocCalls; }
    [[nodiscard]] uint64_t RejectedCalls() const noexcept { return m_rejectedCalls; }

private:
    HeapAllocator& m_backing;
    uint64_t m_instanceId = 0u;
    uint64_t m_maxActiveBytes = 0u;
    uint64_t m_maxAllocCalls = UINT64_MAX;
    uint64_t m_activeBytes = 0u;
    uint64_t m_activeCount = 0u;
    uint64_t m_allocCalls = 0u;
    uint64_t m_rejectedCalls = 0u;
};

// Lightweight zero-allocation 2D IEffectOutput capture adapter for verifying world/local extraction.
struct CapturedParticle2D {
    uint64_t instanceId = 0u;
    Vec3 resolvedWorldPos{};
    bool localSpace = false;
    uint32_t colorRGBA = 0u;
};

struct CapturedTrailPoint2D {
    uint64_t instanceId = 0u;
    Vec3 resolvedWorldPos{};
    bool localSpace = false;
};

struct Capture2DUserData {
    static constexpr size_t kMaxCapturedParticles = 256u;
    static constexpr size_t kMaxCapturedTrails = 256u;

    FixedArray<CapturedParticle2D, kMaxCapturedParticles> particles{};
    size_t particleCount = 0u;
    FixedArray<CapturedTrailPoint2D, kMaxCapturedTrails> trailPoints{};
    size_t trailPointCount = 0u;
    uint32_t quadExtractCalls = 0u;
    uint32_t trailExtractCalls = 0u;

    void Clear() noexcept {
        particleCount = 0u;
        trailPointCount = 0u;
        quadExtractCalls = 0u;
        trailExtractCalls = 0u;
    }
};

class CaptureQuadOutput2D final : public IEffectOutput {
public:
    [[nodiscard]] OutputType Type() const noexcept override { return OutputType::CanvasQuad; }
    [[nodiscard]] Result<void> ExtractCPU(const ParticleBufferSoA& particles, const EffectInstanceState& inst,
                                          RenderExtractionContext& ctx) noexcept override {
        auto* out = static_cast<Capture2DUserData*>(ctx.userData);
        if (out == nullptr) {
            return Result<void>::Success();
        }
        SaturatingIncU32(out->quadExtractCalls);
        if (!particles.HasAttr(Attr_Position) || particles.positions.Data() == nullptr) {
            return Result<void>::Success();
        }
        const size_t posCount = particles.positions.Size();
        const size_t alive = static_cast<size_t>(particles.aliveCount);
        const size_t limit = (alive < posCount) ? alive : posCount;
        const bool hasColor = particles.HasAttr(Attr_Color) && particles.colorsRGBA.Data() != nullptr;
        const size_t colorCount = particles.colorsRGBA.Size();
        for (size_t i = 0u; i < limit; ++i) {
            if (out->particleCount >= Capture2DUserData::kMaxCapturedParticles) {
                break;
            }
            Vec3 p = particles.positions.Data()[i];
            if (inst.localSpace) {
                p.x += inst.worldPosition.x;
                p.y += inst.worldPosition.y;
                p.z += inst.worldPosition.z;
            }
            CapturedParticle2D entry;
            entry.instanceId = inst.instanceId;
            entry.resolvedWorldPos = p;
            entry.localSpace = inst.localSpace;
            entry.colorRGBA = (hasColor && i < colorCount) ? particles.colorsRGBA.Data()[i] : 0xFFFFFFFFu;
            out->particles[out->particleCount++] = entry;
        }
        return Result<void>::Success();
    }
};

class CaptureTrailOutput2D final : public IEffectOutput {
public:
    [[nodiscard]] OutputType Type() const noexcept override { return OutputType::CanvasTrail; }
    [[nodiscard]] Result<void> ExtractCPU(const ParticleBufferSoA& particles, const EffectInstanceState& inst,
                                          RenderExtractionContext& ctx) noexcept override {
        (void)particles;
        auto* out = static_cast<Capture2DUserData*>(ctx.userData);
        if (out == nullptr || inst.ribbonTrail == nullptr) {
            return Result<void>::Success();
        }
        SaturatingIncU32(out->trailExtractCalls);
        const RibbonTrailBuffer& trail = *inst.ribbonTrail;
        if (trail.points.Data() == nullptr) {
            return Result<void>::Success();
        }
        for (size_t i = 0u; i < trail.points.Size(); ++i) {
            if (out->trailPointCount >= Capture2DUserData::kMaxCapturedTrails) {
                break;
            }
            Vec3 p = trail.points.Data()[i].position;
            if (inst.localSpace) {
                p.x += inst.worldPosition.x;
                p.y += inst.worldPosition.y;
                p.z += inst.worldPosition.z;
            }
            CapturedTrailPoint2D entry;
            entry.instanceId = inst.instanceId;
            entry.resolvedWorldPos = p;
            entry.localSpace = inst.localSpace;
            out->trailPoints[out->trailPointCount++] = entry;
        }
        return Result<void>::Success();
    }
};

// Deterministic death-triggered sub-emitter cascade coordinator over VfxSystem (docs/vfx.md §2 & §4).
// Enforces explicit cascade depth cap and per-step event cap without modifying engine/vfx/.
struct CascadeStats {
    uint32_t depth1Spawned = 0u;
    uint32_t depth2Spawned = 0u;
    uint32_t droppedByDepthCap = 0u;
    uint32_t droppedByStepEventCap = 0u;
    uint32_t droppedByInstancePoolCap = 0u;
    uint32_t retiredChildren = 0u;
};

struct CascadeEntry {
    EffectInstanceHandle handle{};
    uint8_t depth = 0u;
    bool active = false;
};

struct PendingDeathEvent {
    Vec3 position{};
    uint8_t childDepth = 0u;
    uint64_t seedSalt = 0u;
};

class SubEmitterCascade2D {
public:
    static constexpr size_t kMaxTracked = 64u;
    static constexpr size_t kMaxPendingEvents = 64u;
    static constexpr uint8_t kMaxCascadeDepth = 2u;

    SubEmitterCascade2D(uint32_t maxEventsPerStep, uint64_t worldKey) noexcept
        : m_maxEventsPerStep(maxEventsPerStep), m_worldKey(worldKey) {}

    [[nodiscard]] bool Track(EffectInstanceHandle handle, uint8_t depth) noexcept {
        if (!handle.IsValid()) {
            return false;
        }
        for (size_t i = 0u; i < kMaxTracked; ++i) {
            if (!m_entries[i].active) {
                m_entries[i] = CascadeEntry{handle, depth, true};
                return true;
            }
        }
        return false;
    }

    // Steps VfxSystem by 1 deterministic fixed tick, capturing exact particles dying during this step
    // and dispatching depth-capped & rate-capped child burst sub-emitters.
    [[nodiscard]] bool StepOneTick(VfxSystem& sys, float dt, const EmitterDesc& depth1Template,
                                   const EmitterDesc& depth2Template) noexcept {
        if (!IsFiniteFloat(dt) || dt < 0.0f) {
            return false;
        }
        FixedArray<PendingDeathEvent, kMaxPendingEvents> pending{};
        size_t pendingCount = 0u;

        // 1. Pre-scan active instances in canonical slot order for particles that will expire on this step.
        for (size_t i = 0u; i < kMaxTracked; ++i) {
            const CascadeEntry& entry = m_entries[i];
            if (!entry.active) {
                continue;
            }
            const ParticleBufferSoA* buf = sys.TryGetParticleBuffer(entry.handle, 0u);
            if (buf == nullptr || !buf->HasAttr(Attr_Age) || !buf->HasAttr(Attr_Lifetime) ||
                !buf->HasAttr(Attr_Position) || buf->ages.Data() == nullptr || buf->lifetimes.Data() == nullptr ||
                buf->positions.Data() == nullptr) {
                continue;
            }
            size_t count = static_cast<size_t>(buf->aliveCount);
            if (buf->ages.Size() < count) {
                count = buf->ages.Size();
            }
            if (buf->lifetimes.Size() < count) {
                count = buf->lifetimes.Size();
            }
            if (buf->positions.Size() < count) {
                count = buf->positions.Size();
            }
            for (size_t p = 0u; p < count; ++p) {
                const float nextAge = buf->ages.Data()[p] + dt;
                if (nextAge >= buf->lifetimes.Data()[p]) {
                    if (entry.depth >= kMaxCascadeDepth) {
                        SaturatingIncU32(m_stats.droppedByDepthCap);
                        continue;
                    }
                    if (pendingCount >= m_maxEventsPerStep || pendingCount >= kMaxPendingEvents) {
                        SaturatingIncU32(m_stats.droppedByStepEventCap);
                        continue;
                    }
                    PendingDeathEvent ev;
                    ev.position = buf->positions.Data()[p];
                    ev.childDepth = static_cast<uint8_t>(entry.depth + 1u);
                    ev.seedSalt = (static_cast<uint64_t>(sys.SimulationTickCount() + 1u) << 32u) ^
                                  (static_cast<uint64_t>(i) << 16u) ^ static_cast<uint64_t>(p) ^
                                  (static_cast<uint64_t>(ev.childDepth) << 56u);
                    pending[pendingCount++] = ev;
                }
            }
        }

        // 2. Advance underlying VfxSystem by 1 fixed tick.
        if (sys.StepFixed(1u, dt).IsErr()) {
            return false;
        }

        // 3. Reclaim exhausted child sub-emitters (depth > 0, no alive particles, burst already fired).
        for (size_t i = 0u; i < kMaxTracked; ++i) {
            CascadeEntry& entry = m_entries[i];
            if (!entry.active || entry.depth == 0u) {
                continue;
            }
            const ParticleBufferSoA* buf = sys.TryGetParticleBuffer(entry.handle, 0u);
            if (buf != nullptr && buf->aliveCount == 0u && buf->totalSpawned > 0u) {
                (void)sys.DestroyEffect(entry.handle);
                entry.active = false;
                SaturatingIncU32(m_stats.retiredChildren);
            }
        }

        // 4. Spawn child burst sub-emitters at exact parent death coordinates.
        for (size_t e = 0u; e < pendingCount; ++e) {
            const PendingDeathEvent& ev = pending[e];
            EmitterDesc childDesc = (ev.childDepth == 1u) ? depth1Template : depth2Template;
            childDesc.simulation.seed ^= Mix64(ev.seedSalt);
            Result<CompiledEmitter> compiled = CompileEmitter(childDesc);
            if (compiled.IsErr()) {
                return false;
            }
            Result<EffectInstanceHandle> spawned = sys.SpawnEmitter(compiled.Value(), m_worldKey, ev.position);
            if (spawned.IsErr()) {
                if (spawned.Code() == ErrorCode::OutOfCapacity) {
                    SaturatingIncU32(m_stats.droppedByInstancePoolCap);
                    continue;
                }
                return false;
            }
            if (!Track(spawned.Value(), ev.childDepth)) {
                (void)sys.DestroyEffect(spawned.Value());
                SaturatingIncU32(m_stats.droppedByInstancePoolCap);
                continue;
            }
            if (ev.childDepth == 1u) {
                SaturatingIncU32(m_stats.depth1Spawned);
            } else {
                SaturatingIncU32(m_stats.depth2Spawned);
            }
        }
        return true;
    }

    [[nodiscard]] const CascadeStats& Stats() const noexcept { return m_stats; }

    void MixStatsHash(Hasher64& h) const noexcept {
        h.MixU32(m_stats.depth1Spawned);
        h.MixU32(m_stats.depth2Spawned);
        h.MixU32(m_stats.droppedByDepthCap);
        h.MixU32(m_stats.droppedByStepEventCap);
        h.MixU32(m_stats.droppedByInstancePoolCap);
        h.MixU32(m_stats.retiredChildren);
    }

private:
    FixedArray<CascadeEntry, kMaxTracked> m_entries{};
    CascadeStats m_stats{};
    uint32_t m_maxEventsPerStep = 8u;
    uint64_t m_worldKey = 1u;
};

} // namespace nova::vfx::stress
