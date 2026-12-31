#include "vfx_cpu_runtime.hpp"

#include <float.h>
#include <math.h>
#include <utility>

#include "hash/hash.hpp"

namespace nova::vfx {

namespace {

void HashU32(uint64_t& h, uint32_t v) noexcept {
    for (uint32_t s = 0u; s < 32u; s += 8u) {
        h ^= static_cast<uint64_t>((v >> s) & 0xFFu);
        h *= kFnvPrime64;
    }
}

void HashU64(uint64_t& h, uint64_t v) noexcept {
    HashU32(h, static_cast<uint32_t>(v & 0xFFFFFFFFu));
    HashU32(h, static_cast<uint32_t>((v >> 32u) & 0xFFFFFFFFu));
}

void HashF32(uint64_t& h, float v) noexcept { HashU32(h, CanonicalFloatBits(v)); }

void HashF64(uint64_t& h, double v) noexcept {
    uint64_t bits = 0u;
    if (v == 0.0) {
        v = 0.0;
    }
    memcpy(&bits, &v, sizeof(bits));
    HashU64(h, bits);
}

[[nodiscard]] bool DeathSnapshotLess(const VfxFrozenDeathSnapshot& a, const VfxFrozenDeathSnapshot& b) noexcept {
    if (a.instanceId != b.instanceId) {
        return a.instanceId < b.instanceId;
    }
    if (a.parentEmitterId != b.parentEmitterId) {
        return a.parentEmitterId < b.parentEmitterId;
    }
    if (a.parentBirthSeq != b.parentBirthSeq) {
        return a.parentBirthSeq < b.parentBirthSeq;
    }
    return a.triggerOrder < b.triggerOrder;
}

[[nodiscard]] bool IntersectsClip(const VfxViewportClipRect& clip, Vec2 bMin, Vec2 bMax) noexcept {
    if (!clip.enabled) {
        return true;
    }
    if (bMax.x < clip.minPoint.x || bMin.x > clip.maxPoint.x || bMax.y < clip.minPoint.y ||
        bMin.y > clip.maxPoint.y) {
        return false;
    }
    return true;
}

[[nodiscard]] Vec2 ApplySpeedLimit(Vec2 v, float speedLimit) noexcept {
    if (!(speedLimit > 0.0f) || !IsFiniteFloat(speedLimit)) {
        return v;
    }
    const double speedSq = static_cast<double>(v.x) * static_cast<double>(v.x) +
                           static_cast<double>(v.y) * static_cast<double>(v.y);
    const double limSq = static_cast<double>(speedLimit) * static_cast<double>(speedLimit);
    if (!isfinite(speedSq) || speedSq <= limSq || speedSq <= 0.0) {
        return v;
    }
    const double scale = static_cast<double>(speedLimit) / sqrt(speedSq);
    return Vec2(static_cast<float>(static_cast<double>(v.x) * scale),
                static_cast<float>(static_cast<double>(v.y) * scale));
}

[[nodiscard]] uint64_t SaturatingAddU64(uint64_t a, uint64_t b) noexcept {
    return (b > UINT64_MAX - a) ? UINT64_MAX : (a + b);
}

inline constexpr double kMaxExactU64Double = 18446744073709551616.0; // 2^64

[[nodiscard]] uint32_t MultiplyCpuTintRGBA8(uint32_t colorRGBA, uint32_t tintRGBA) noexcept {
    if (tintRGBA == 0xFFFFFFFFu) {
        return colorRGBA;
    }
    uint32_t out = 0u;
    for (uint32_t shift = 0u; shift < 32u; shift += 8u) {
        const uint32_t c = (colorRGBA >> shift) & 255u;
        const uint32_t t = (tintRGBA >> shift) & 255u;
        out |= ((c * t + 127u) / 255u) << shift;
    }
    return out;
}

} // namespace

// ============================================================================
// Deterministic Channel RNG (vfx.md §4.2)
// ============================================================================

uint32_t VfxChannelRngWords(const uint32_t words[7]) noexcept {
    uint32_t x = 0x811c9dc5u;
    for (uint32_t i = 0u; i < 7u; ++i) {
        x = (x ^ words[i]) * 0x01000193u;
    }
    x = (x ^ (x >> 16u)) * 0x7feb352du;
    x = (x ^ (x >> 15u)) * 0x846ca68bu;
    x = x ^ (x >> 16u);
    return x;
}

uint32_t VfxChannelRngWord(uint64_t instanceSeed, uint64_t emitterId, uint64_t birthSeq, uint32_t channel) noexcept {
    const uint32_t words[7] = {
        static_cast<uint32_t>(instanceSeed & 0xFFFFFFFFu),
        static_cast<uint32_t>((instanceSeed >> 32u) & 0xFFFFFFFFu),
        static_cast<uint32_t>(emitterId & 0xFFFFFFFFu),
        static_cast<uint32_t>((emitterId >> 32u) & 0xFFFFFFFFu),
        static_cast<uint32_t>(birthSeq & 0xFFFFFFFFu),
        static_cast<uint32_t>((birthSeq >> 32u) & 0xFFFFFFFFu),
        channel,
    };
    return VfxChannelRngWords(words);
}

float VfxChannelRngFloat01(uint64_t instanceSeed, uint64_t emitterId, uint64_t birthSeq, uint32_t channel) noexcept {
    const uint32_t x = VfxChannelRngWord(instanceSeed, emitterId, birthSeq, channel);
    return static_cast<float>(x >> 8u) / 16777216.0f;
}

// ============================================================================
// Rate + Distance Integration Emitter (vfx.md §3.1-3.2)
// ============================================================================

Result<void> VfxRateDistanceSim::Initialize(AllocatorContext allocator, const VfxRateDistConfig& cfg,
                                            Vec2 initialAnchor) noexcept {
    if (!allocator.IsValid() || cfg.stepHz == 0u || cfg.capacity == 0u || cfg.lifetimeNs == 0u ||
        !isfinite(cfg.ratePerSec) || cfg.ratePerSec < 0.0 || !isfinite(cfg.ratePerUnit) || cfg.ratePerUnit < 0.0 ||
        cfg.maxSubstepsPerCall == 0u || cfg.burstCount > kNef1MaxBurstsPerNode ||
        !IsFiniteFloat(initialAnchor.x) || !IsFiniteFloat(initialAnchor.y)) {
        return Result<void>::Failure(
            Error{ErrorCode::InvalidArgument, StringView("VFX.RateDistSim"), StringView("invalid config"), 0u});
    }
    uint64_t lifetimeSteps = 0u;
    if (!CheckedLifetimeNsToSteps(cfg.lifetimeNs, cfg.stepHz, lifetimeSteps) || lifetimeSteps == 0u) {
        return Result<void>::Failure(
            Error{ErrorCode::InvalidArgument, StringView("VFX.RateDistSim"), StringView("invalid lifetime"), 0u});
    }
    Array<VfxRateDistParticle> particles(allocator);
    Array<VfxRateDistParticle> scratch(allocator);
    if (!particles.Reserve(cfg.capacity) || !scratch.Reserve(cfg.capacity)) {
        return Result<void>::Failure(
            Error{ErrorCode::OutOfMemory, StringView("VFX.RateDistSim"), StringView("OOM allocating particles"), 0u});
    }
    m_cfg = cfg;
    m_lifetimeSteps = lifetimeSteps;
    m_particles = std::move(particles);
    m_scratch = std::move(scratch);
    m_currentStep = 0u;
    m_simTimeCursor = 0.0;
    m_dtRemainder = 0.0;
    m_timeRateRem = 0.0;
    m_distRateRem = 0.0;
    m_lastAnchor = initialAnchor;
    m_nextBirthSeq = 0u;
    m_droppedSpawns = 0u;
    m_initialized = true;

    // Handle t=0 bursts on initial sample (step 0)
    for (uint32_t bi = 0u; bi < m_cfg.burstCount; ++bi) {
        VfxRateDistBurst& b = m_cfg.bursts[bi];
        if (!b.fired && b.timeNs == 0u) {
            b.fired = true;
            const uint32_t avail = m_cfg.capacity > static_cast<uint32_t>(m_particles.Size())
                                       ? (m_cfg.capacity - static_cast<uint32_t>(m_particles.Size()))
                                       : 0u;
            const uint32_t toSpawn = b.count < avail ? b.count : avail;
            const uint64_t excess = static_cast<uint64_t>(b.count - toSpawn);
            for (uint32_t k = 0u; k < toSpawn; ++k) {
                VfxRateDistParticle p{};
                p.birthSeq = m_nextBirthSeq++;
                p.birthStep = 0u;
                p.pos = initialAnchor;
                p.ageSeconds = 0.0;
                (void)m_particles.TryPushBack(p);
            }
            m_droppedSpawns = SaturatingAddU64(m_droppedSpawns, excess);
        }
    }
    return Result<void>::Success();
}

void VfxRateDistanceSim::ResetDistanceAnchor(Vec2 newAnchor) noexcept {
    if (!IsFiniteFloat(newAnchor.x) || !IsFiniteFloat(newAnchor.y)) {
        return;
    }
    m_lastAnchor = newAnchor;
}

Vec2 VfxRateDistanceSim::SampleAnchorAt(double t, Span<const VfxAnchorKeyframe> curve,
                                        bool& outTeleported) const noexcept {
    outTeleported = false;
    if (curve.IsEmpty()) {
        return m_lastAnchor;
    }
    if (t <= curve.Data()[0u].localTimeSeconds) {
        outTeleported = curve.Data()[0u].teleport;
        return curve.Data()[0u].position;
    }
    const size_t last = curve.Size() - 1u;
    if (t >= curve.Data()[last].localTimeSeconds) {
        return curve.Data()[last].position;
    }
    for (size_t i = 0u; i < last; ++i) {
        const VfxAnchorKeyframe& a = curve.Data()[i];
        const VfxAnchorKeyframe& b = curve.Data()[i + 1u];
        if (t <= b.localTimeSeconds) {
            if (b.teleport) {
                outTeleported = true;
                return (t >= b.localTimeSeconds) ? b.position : a.position;
            }
            const double span = b.localTimeSeconds - a.localTimeSeconds;
            if (!(span > 0.0)) {
                return b.position;
            }
            const double u = (t - a.localTimeSeconds) / span;
            return Vec2(static_cast<float>(static_cast<double>(a.position.x) +
                                           (static_cast<double>(b.position.x) - static_cast<double>(a.position.x)) * u),
                        static_cast<float>(static_cast<double>(a.position.y) +
                                           (static_cast<double>(b.position.y) - static_cast<double>(a.position.y)) *
                                               u));
        }
    }
    return curve.Data()[last].position;
}

void VfxRateDistanceSim::ExecuteSingleStep(double stepStartT, double stepEndT,
                                           Span<const VfxAnchorKeyframe> curve) noexcept {
    const uint64_t nextStep = m_currentStep + 1u;
    const double h = 1.0 / static_cast<double>(m_cfg.stepHz);

    // 1. Age & expire + stable compaction preserving birth order
    m_scratch.Clear();
    for (size_t i = 0u; i < m_particles.Size(); ++i) {
        VfxRateDistParticle p = m_particles.Data()[i];
        if (nextStep - p.birthStep >= m_lifetimeSteps) {
            continue; // Expired
        }
        p.pos.x += static_cast<float>(static_cast<double>(p.vel.x) * h);
        p.pos.y += static_cast<float>(static_cast<double>(p.vel.y) * h);
        p.ageSeconds = static_cast<double>(nextStep - p.birthStep) * h;
        (void)m_scratch.TryPushBack(p);
    }
    m_particles.Clear();
    for (size_t i = 0u; i < m_scratch.Size(); ++i) {
        (void)m_particles.TryPushBack(m_scratch.Data()[i]);
    }

    // 2. Collect normal spawn requests for (stepStartT, stepEndT]
    // Sources merged in canonical order: (occurrenceTime, sourceOrder: Time=0 < Dist=1 < Burst=2, moduleOrder, ord).
    struct PendingSpawn {
        double time = 0.0;
        uint8_t sourceOrder = 0u;
        uint32_t moduleOrder = 0u;
        uint32_t requestOrd = 0u;
        Vec2 pos{0.0f, 0.0f};
    };
    static constexpr uint32_t kMaxStepReq = 256u;
    FixedArray<PendingSpawn, kMaxStepReq> reqs{};
    uint32_t reqCount = 0u;
    uint64_t excessDrops = 0u;

    auto pushReq = [&](double t, uint8_t srcOrd, uint32_t modOrd, uint32_t rOrd, Vec2 pos) noexcept {
        if (reqCount < kMaxStepReq) {
            reqs[reqCount++] = PendingSpawn{t, srcOrd, modOrd, rOrd, pos};
        } else {
            ++excessDrops;
        }
    };

    // Time-rate integral I = ratePerSec * h
    if (m_cfg.ratePerSec > 0.0) {
        const double I = m_cfg.ratePerSec * h;
        const double total = m_timeRateRem + I;
        const double oldRem = m_timeRateRem;
        uint64_t N = 0u;
        if (!isfinite(I) || !isfinite(total) || total >= kMaxExactU64Double) {
            N = UINT64_MAX;
            m_timeRateRem = 0.0;
        } else {
            const double floored = floor(total + 1e-12);
            if (!isfinite(floored) || floored >= kMaxExactU64Double) {
                N = UINT64_MAX;
                m_timeRateRem = 0.0;
            } else {
                N = static_cast<uint64_t>(floored);
                m_timeRateRem = total - static_cast<double>(N);
                if (m_timeRateRem < 1e-12) {
                    m_timeRateRem = 0.0;
                }
            }
        }
        const uint32_t freeReqs = kMaxStepReq - reqCount;
        const uint32_t emitN = (N < static_cast<uint64_t>(freeReqs)) ? static_cast<uint32_t>(N) : freeReqs;
        const uint64_t overflowN = N - static_cast<uint64_t>(emitN);
        for (uint32_t k = 1u; k <= emitN; ++k) {
            const double frac = (I > 0.0 && isfinite(I)) ? ((static_cast<double>(k) - oldRem) / I) : 0.0;
            const double occT = stepStartT + frac * h;
            bool tp = false;
            const Vec2 pos = SampleAnchorAt(occT, curve, tp);
            pushReq(occT, 0u, 0u, k - 1u, pos);
        }
        excessDrops = SaturatingAddU64(excessDrops, overflowN);
    }

    // Distance-rate integral along anchor polyline within (stepStartT, stepEndT]
    if (m_cfg.ratePerUnit > 0.0) {
        bool tpEnd = false;
        const Vec2 endPos = SampleAnchorAt(stepEndT, curve, tpEnd);
        if (tpEnd) {
            // Teleport resets anchor without emitting across jump
            m_lastAnchor = endPos;
        } else {
            // Walk subsegments between stepStartT and stepEndT including any interior keyframes
            double segT0 = stepStartT;
            Vec2 segP0 = m_lastAnchor;
            auto processSegment = [&](double t0, Vec2 p0, double t1, Vec2 p1) noexcept {
                const double dx = static_cast<double>(p1.x) - static_cast<double>(p0.x);
                const double dy = static_cast<double>(p1.y) - static_cast<double>(p0.y);
                const double dist = sqrt(dx * dx + dy * dy);
                if (!(dist > 0.0) || !isfinite(dist)) {
                    return;
                }
                const double I = m_cfg.ratePerUnit * dist;
                const double total = m_distRateRem + I;
                const double oldRem = m_distRateRem;
                uint64_t N = 0u;
                if (!isfinite(I) || !isfinite(total) || total >= kMaxExactU64Double) {
                    N = UINT64_MAX;
                    m_distRateRem = 0.0;
                } else {
                    const double floored = floor(total + 1e-12);
                    if (!isfinite(floored) || floored >= kMaxExactU64Double) {
                        N = UINT64_MAX;
                        m_distRateRem = 0.0;
                    } else {
                        N = static_cast<uint64_t>(floored);
                        m_distRateRem = total - static_cast<double>(N);
                        if (m_distRateRem < 1e-12) {
                            m_distRateRem = 0.0;
                        }
                    }
                }
                const uint32_t freeReqs = kMaxStepReq - reqCount;
                const uint32_t emitN = (N < static_cast<uint64_t>(freeReqs)) ? static_cast<uint32_t>(N) : freeReqs;
                const uint64_t overflowN = N - static_cast<uint64_t>(emitN);
                for (uint32_t k = 1u; k <= emitN; ++k) {
                    const double frac = (I > 0.0 && isfinite(I)) ? ((static_cast<double>(k) - oldRem) / I) : 0.0;
                    const double occT = t0 + frac * (t1 - t0);
                    const Vec2 pos(static_cast<float>(static_cast<double>(p0.x) + dx * frac),
                                   static_cast<float>(static_cast<double>(p0.y) + dy * frac));
                    pushReq(occT, 1u, 0u, k - 1u, pos);
                }
                excessDrops = SaturatingAddU64(excessDrops, overflowN);
            };
            for (size_t i = 0u; i < curve.Size(); ++i) {
                const VfxAnchorKeyframe& kf = curve.Data()[i];
                if (kf.localTimeSeconds > segT0 && kf.localTimeSeconds < stepEndT) {
                    if (kf.teleport) {
                        segT0 = kf.localTimeSeconds;
                        segP0 = kf.position;
                    } else {
                        processSegment(segT0, segP0, kf.localTimeSeconds, kf.position);
                        segT0 = kf.localTimeSeconds;
                        segP0 = kf.position;
                    }
                }
            }
            processSegment(segT0, segP0, stepEndT, endPos);
            m_lastAnchor = endPos;
        }
    } else {
        bool tp = false;
        m_lastAnchor = SampleAnchorAt(stepEndT, curve, tp);
    }

    // Due bursts in (stepStartT, stepEndT]
    for (uint32_t bi = 0u; bi < m_cfg.burstCount; ++bi) {
        VfxRateDistBurst& b = m_cfg.bursts[bi];
        if (b.fired) {
            continue;
        }
        uint64_t dueStep = 0u;
        uint32_t remNs = 0u;
        if (CheckedTimeNsToDueStep(b.timeNs, m_cfg.stepHz, dueStep, remNs) && dueStep == nextStep) {
            b.fired = true;
            const double frac = (remNs != 0u) ? (static_cast<double>(remNs) / 1e9) : 1.0;
            const double occT = stepStartT + frac * h;
            bool tp = false;
            const Vec2 pos = SampleAnchorAt(occT, curve, tp);
            const uint32_t freeReqs = kMaxStepReq - reqCount;
            const uint32_t emitN = b.count < freeReqs ? b.count : freeReqs;
            const uint64_t overflowN = static_cast<uint64_t>(b.count - emitN);
            for (uint32_t k = 0u; k < emitN; ++k) {
                pushReq(occT, 2u, b.authoredOrder, k, pos);
            }
            excessDrops = SaturatingAddU64(excessDrops, overflowN);
        }
    }

    // Stable sort pending spawn requests by (time, sourceOrder, moduleOrder, requestOrd)
    for (uint32_t i = 0u; i < reqCount; ++i) {
        for (uint32_t j = i + 1u; j < reqCount; ++j) {
            const PendingSpawn& a = reqs[i];
            const PendingSpawn& b = reqs[j];
            const bool timeLess = (b.time + 1e-12) < a.time;
            const bool timeEq = fabs(b.time - a.time) <= 1e-12;
            const bool less = timeLess || (timeEq && (b.sourceOrder < a.sourceOrder ||
                                                      (b.sourceOrder == a.sourceOrder &&
                                                       (b.moduleOrder < a.moduleOrder ||
                                                        (b.moduleOrder == a.moduleOrder &&
                                                         b.requestOrd < a.requestOrd)))));
            if (less) {
                const PendingSpawn tmp = reqs[i];
                reqs[i] = reqs[j];
                reqs[j] = tmp;
            }
        }
    }

    // Admit up to capacity; full-pool rejects do NOT consume birthSeq!
    for (uint32_t i = 0u; i < reqCount; ++i) {
        if (m_particles.Size() < m_cfg.capacity) {
            VfxRateDistParticle p{};
            p.birthSeq = m_nextBirthSeq++;
            p.birthStep = nextStep;
            p.pos = reqs[i].pos;
            p.ageSeconds = 0.0;
            (void)m_particles.TryPushBack(p);
        } else {
            ++m_droppedSpawns;
        }
    }
    m_droppedSpawns = SaturatingAddU64(m_droppedSpawns, excessDrops);
    m_currentStep = nextStep;
    m_simTimeCursor = stepEndT;
}

Result<uint32_t> VfxRateDistanceSim::AdvanceDt(double dtSeconds, Span<const VfxAnchorKeyframe> anchorCurve,
                                               bool isRedrawOnly) noexcept {
    if (!m_initialized || isfinite(dtSeconds) == 0 || dtSeconds < 0.0) {
        return Result<uint32_t>::Failure(
            Error{ErrorCode::InvalidArgument, StringView("VFX.RateDistSim"), StringView("invalid dtSeconds"), 0u});
    }
    for (size_t i = 0u; i < anchorCurve.Size(); ++i) {
        const VfxAnchorKeyframe& kf = anchorCurve.Data()[i];
        if (!isfinite(kf.localTimeSeconds) || !IsFiniteFloat(kf.position.x) || !IsFiniteFloat(kf.position.y)) {
            return Result<uint32_t>::Failure(Error{ErrorCode::InvalidArgument, StringView("VFX.RateDistSim"),
                                                   StringView("non-finite anchor keyframe"), static_cast<uint32_t>(i)});
        }
    }
    if (isRedrawOnly) {
        return Result<uint32_t>::Success(0u);
    }

    const double h = 1.0 / static_cast<double>(m_cfg.stepHz);
    const double s = m_dtRemainder + dtSeconds;
    const double rawSteps = (s + 1e-12) / h;
    if (!isfinite(s) || !isfinite(rawSteps) || rawSteps >= kMaxExactU64Double) {
        return Result<uint32_t>::Failure(
            Error{ErrorCode::OutOfCapacity, StringView("VFX.RateDistSim"), StringView("substep backlog exceeded"), 0u});
    }
    const uint64_t availableSteps = static_cast<uint64_t>(floor(rawSteps));
    const uint32_t runSteps =
        availableSteps > m_cfg.maxSubstepsPerCall ? m_cfg.maxSubstepsPerCall : static_cast<uint32_t>(availableSteps);
    const uint64_t remainingBacklog = availableSteps - runSteps;
    if (remainingBacklog > m_cfg.maxBacklogSteps) {
        // Preflight rejects entire advance without mutating state!
        return Result<uint32_t>::Failure(
            Error{ErrorCode::OutOfCapacity, StringView("VFX.RateDistSim"), StringView("substep backlog exceeded"), 0u});
    }
    if (static_cast<uint64_t>(runSteps) > UINT64_MAX - m_currentStep) {
        return Result<uint32_t>::Failure(
            Error{ErrorCode::Overflow, StringView("VFX.RateDistSim"), StringView("currentStep overflow"), 0u});
    }

    m_dtRemainder = s - static_cast<double>(runSteps) * h;
    if (m_dtRemainder < 1e-12) {
        m_dtRemainder = 0.0;
    }

    for (uint32_t i = 0u; i < runSteps; ++i) {
        const double t0 = static_cast<double>(m_currentStep) * h;
        const double t1 = static_cast<double>(m_currentStep + 1u) * h;
        ExecuteSingleStep(t0, t1, anchorCurve);
    }
    return Result<uint32_t>::Success(runSteps);
}

uint64_t VfxRateDistanceSim::ComputeFingerprint() const noexcept {
    uint64_t h = kFnvOffsetBasis64;
    HashU64(h, m_currentStep);
    HashU64(h, m_nextBirthSeq);
    HashU64(h, m_droppedSpawns);
    HashF64(h, m_timeRateRem);
    HashF64(h, m_distRateRem);
    HashU32(h, static_cast<uint32_t>(m_particles.Size()));
    for (size_t i = 0u; i < m_particles.Size(); ++i) {
        const VfxRateDistParticle& p = m_particles.Data()[i];
        HashU64(h, p.birthSeq);
        HashU64(h, p.birthStep);
        HashF32(h, p.pos.x);
        HashF32(h, p.pos.y);
        HashF64(h, p.ageSeconds);
    }
    return h;
}

// ============================================================================
// NEF1 Deterministic CPU Reference Runtime (P12.c + P12.d)
// ============================================================================

Result<void> VfxPlayOptions::Validate(const Nef1Plan& plan, Vec2 origin) const noexcept {
    if (!plan.IsValid() || !isfinite(origin.x) || !isfinite(origin.y) || !isfinite(scale) || scale <= 0.0f) {
        return Error{ErrorCode::InvalidArgument, "VFX.Play", "invalid plan, origin or scale"};
    }
    if (burstCount != 0u) {
        if (plan.Nodes().Size() != 1u || plan.Bursts().Size() != 1u || !plan.DeathEdges().IsEmpty()) {
            return Error{ErrorCode::UnsupportedPlatform, "VFX.Play", "count requires a single unchained burst"};
        }
        if (burstCount > plan.Nodes()[0].maxParticles) {
            return Error{ErrorCode::OutOfCapacity, "VFX.Play", "burst exceeds emitter capacity"};
        }
    }
    if (scale == 1.0f) return {};

    // Reject before pool allocation or backend preparation. A nonzero field must
    // remain representable even on targets that flush subnormal values to zero.
    const auto representable = [this](float field) noexcept {
        if (field == 0.0f) return true;
        const double magnitude = fabs(static_cast<double>(field) * scale);
        return magnitude >= FLT_MIN && magnitude <= FLT_MAX;
    };
    double maxSpeed = 0.0, maxExtent = 0.0, maxLife = 0.0;
    for (const auto& node : plan.Nodes()) {
        if (!representable(node.sizeX) || !representable(node.sizeY) || !representable(node.velX) ||
            !representable(node.velY) || !representable(node.speedLimit)) {
            return Error{ErrorCode::InvalidArgument, "VFX.Play", "unrepresentable scaled emitter"};
        }
        maxSpeed = fmax(maxSpeed, hypot(static_cast<double>(node.velX), node.velY) * scale);
        maxExtent = fmax(maxExtent, hypot(static_cast<double>(node.sizeX), node.sizeY) * scale);
        maxLife = fmax(maxLife, static_cast<double>(node.lifetimeNs) / 1.0e9);
    }
    for (const auto& h : plan.Histories()) {
        if (!representable(h.width) || !representable(h.spacing)) {
            return Error{ErrorCode::InvalidArgument, "VFX.Play", "unrepresentable scaled history"};
        }
        maxExtent = fmax(maxExtent, static_cast<double>(h.width) * scale);
    }
    // Bound inherited speed before applying the child speed limit. Include all
    // allowed cascade levels in the maximum travel from the initial anchor.
    double inherit = 0.0;
    for (const auto& edge : plan.DeathEdges()) inherit = fmax(inherit, fabs(edge.inheritVelocity));
    double speed = maxSpeed;
    double reach = maxExtent + fmax(fabs(origin.x), fabs(origin.y)) + speed * maxLife;
    if (!plan.DeathEdges().IsEmpty()) {
        for (uint32_t depth = 0; depth < kNef1MaxCascadeDepth; ++depth) {
            speed = maxSpeed + inherit * speed;
            reach += speed * maxLife;
        }
    }
    if (!(speed <= FLT_MAX && reach <= FLT_MAX)) {
        return Error{ErrorCode::InvalidArgument, "VFX.Play", "scaled velocity or extent exceeds float range"};
    }
    return {};
}


Result<void> VfxCpuEffectInstance::CloneNodeStates(const Array<NodeState>& src, Array<NodeState>& dst) noexcept {
    dst = Array<NodeState>(m_allocator);
    if (!dst.Reserve(src.Size())) {
        return Result<void>::Failure(
            Error{ErrorCode::OutOfMemory, StringView("VFX.CpuRef"), StringView("OOM cloning node states"), 0u});
    }
    for (size_t i = 0u; i < src.Size(); ++i) {
        const NodeState& s = src.Data()[i];
        NodeState c;
        c.particles = Array<VfxCpuParticle>(m_allocator);
        c.writeScratch = Array<VfxCpuParticle>(m_allocator);
        c.trail = Array<VfxTrailPointCpu>(m_allocator);
        c.trailScratch = Array<VfxTrailPointCpu>(m_allocator);
        if ((s.particles.Capacity() > 0u &&
             (!c.particles.Reserve(s.particles.Capacity()) || !c.writeScratch.Reserve(s.particles.Capacity()))) ||
            (s.trail.Capacity() > 0u &&
             (!c.trail.Reserve(s.trail.Capacity()) || !c.trailScratch.Reserve(s.trail.Capacity())))) {
            return Result<void>::Failure(
                Error{ErrorCode::OutOfMemory, StringView("VFX.CpuRef"), StringView("OOM cloning node arrays"), 0u});
        }
        for (size_t k = 0u; k < s.particles.Size(); ++k) {
            (void)c.particles.TryPushBack(s.particles.Data()[k]);
        }
        for (size_t k = 0u; k < s.trail.Size(); ++k) {
            (void)c.trail.TryPushBack(s.trail.Data()[k]);
        }
        c.play = s.play;
        c.burstFired = s.burstFired;
        c.lifetimeSteps = s.lifetimeSteps;
        c.historyLifetimeSteps = s.historyLifetimeSteps;
        c.historyRow = s.historyRow;
        c.nextBirthSeq = s.nextBirthSeq;
        c.acceptedTotal = s.acceptedTotal;
        c.droppedTotal = s.droppedTotal;
        (void)dst.TryPushBack(std::move(c));
    }
    return Result<void>::Success();
}

VfxCpuEffectInstance::VfxCpuEffectInstance(VfxCpuEffectInstance&& other) noexcept
    : m_allocator(other.m_allocator),
      m_ownedPlan(std::move(other.m_ownedPlan)),
      m_plan(other.m_plan),
      m_initialized(other.m_initialized),
      m_worldKey(other.m_worldKey),
      m_instanceId(other.m_instanceId),
      m_playGeneration(other.m_playGeneration),
      m_deviceEpoch(other.m_deviceEpoch),
      m_requestedMode(other.m_requestedMode),
      m_selection(other.m_selection),
      m_drain(other.m_drain),
      m_recoveryLog(std::move(other.m_recoveryLog)),
      m_cascadeStats(other.m_cascadeStats),
      m_currentStep(other.m_currentStep),
      m_advanceSeq(other.m_advanceSeq),
      m_prevAnchor(other.m_prevAnchor),
      m_currentAnchor(other.m_currentAnchor),
      m_emitting(other.m_emitting),
      m_nodes(std::move(other.m_nodes)),
      m_lastDeathSnapshots(std::move(other.m_lastDeathSnapshots)),
      m_stepDeathQueue(std::move(other.m_stepDeathQueue)),
      m_committedOverrides(other.m_committedOverrides),
      m_stagedOverrides(other.m_stagedOverrides),
      m_hasStagedOverrides(other.m_hasStagedOverrides),
      m_overrideRevision(other.m_overrideRevision) {
    other.m_plan = nullptr;
    other.m_initialized = false;
    other.m_emitting = false;
    other.m_hasStagedOverrides = false;
}

VfxCpuEffectInstance& VfxCpuEffectInstance::operator=(VfxCpuEffectInstance&& other) noexcept {
    if (this == &other) {
        return *this;
    }
    m_allocator = other.m_allocator;
    m_ownedPlan = std::move(other.m_ownedPlan);
    m_plan = other.m_plan;
    m_initialized = other.m_initialized;
    m_worldKey = other.m_worldKey;
    m_instanceId = other.m_instanceId;
    m_playGeneration = other.m_playGeneration;
    m_deviceEpoch = other.m_deviceEpoch;
    m_requestedMode = other.m_requestedMode;
    m_selection = other.m_selection;
    m_drain = other.m_drain;
    m_recoveryLog = std::move(other.m_recoveryLog);
    m_cascadeStats = other.m_cascadeStats;
    m_currentStep = other.m_currentStep;
    m_advanceSeq = other.m_advanceSeq;
    m_prevAnchor = other.m_prevAnchor;
    m_currentAnchor = other.m_currentAnchor;
    m_emitting = other.m_emitting;
    m_nodes = std::move(other.m_nodes);
    m_lastDeathSnapshots = std::move(other.m_lastDeathSnapshots);
    m_stepDeathQueue = std::move(other.m_stepDeathQueue);
    m_committedOverrides = other.m_committedOverrides;
    m_stagedOverrides = other.m_stagedOverrides;
    m_hasStagedOverrides = other.m_hasStagedOverrides;
    m_overrideRevision = other.m_overrideRevision;
    other.m_plan = nullptr;
    other.m_initialized = false;
    other.m_emitting = false;
    other.m_hasStagedOverrides = false;
    return *this;
}

Result<void> VfxCpuEffectInstance::Initialize(AllocatorContext allocator, Shared<Nef1Plan> plan, uint64_t worldKey,
                                              uint64_t instanceId, uint32_t playGeneration, Nef1SimMode requestedMode,
                                              const VfxInjectedCapabilities& caps, Vec2 initialAnchor,
                                              uint32_t recoveryLogCapacity) noexcept {
    return Initialize(allocator, std::move(plan), worldKey, instanceId, playGeneration, requestedMode,
                      caps, initialAnchor, recoveryLogCapacity, {});
}

Result<void> VfxCpuEffectInstance::Initialize(AllocatorContext allocator, Shared<Nef1Plan> plan, uint64_t worldKey,
                                              uint64_t instanceId, uint32_t playGeneration, Nef1SimMode requestedMode,
                                              const VfxInjectedCapabilities& caps, Vec2 initialAnchor,
                                              uint32_t recoveryLogCapacity, VfxPlayOptions options) noexcept {
    if (!plan.IsValid()) {
        return Result<void>::Failure(
            Error{ErrorCode::InvalidArgument, StringView("VFX.CpuRef"), StringView("null shared plan lease"), 0u});
    }
    Result<void> res = Initialize(allocator, *plan.Get(), worldKey, instanceId, playGeneration, requestedMode, caps,
                                  initialAnchor, recoveryLogCapacity, options);
    if (res.IsOk()) {
        m_ownedPlan = std::move(plan);
        m_plan = m_ownedPlan.Get();
    }
    return res;
}

Result<void> VfxCpuEffectInstance::Initialize(AllocatorContext allocator, const Nef1Plan& plan, uint64_t worldKey,
                                              uint64_t instanceId, uint32_t playGeneration, Nef1SimMode requestedMode,
                                              const VfxInjectedCapabilities& caps, Vec2 initialAnchor,
                                              uint32_t recoveryLogCapacity) noexcept {
    return Initialize(allocator, plan, worldKey, instanceId, playGeneration, requestedMode,
                      caps, initialAnchor, recoveryLogCapacity, {});
}

Result<void> VfxCpuEffectInstance::Initialize(AllocatorContext allocator, const Nef1Plan& plan, uint64_t worldKey,
                                              uint64_t instanceId, uint32_t playGeneration, Nef1SimMode requestedMode,
                                              const VfxInjectedCapabilities& caps, Vec2 initialAnchor,
                                              uint32_t recoveryLogCapacity, VfxPlayOptions options) noexcept {
    if (!allocator.IsValid() || !plan.IsValid() || worldKey == 0u || instanceId == 0u || playGeneration == 0u) {
        return Result<void>::Failure(
            Error{ErrorCode::InvalidArgument, StringView("VFX.CpuRef"), StringView("invalid initialization args"), 0u});
    }

    const auto checked = options.Validate(plan, initialAnchor);
    if (checked.IsErr()) return checked;
    const VfxPlanSelectionResult sel = SelectExecutionPlan(plan, requestedMode, caps);
    if (!sel.supported) {
        return Result<void>::Failure(
            Error{sel.errorCode, StringView("VFX.PlanSelect"),
                  StringView(CapabilityDiagnosticName(sel.diagnostic)), sel.firstFailedGroupRow});
    }

    VfxRecoveryInputLog candidateLog{};
    if (recoveryLogCapacity > 0u) {
        Result<void> logRes = candidateLog.Initialize(allocator, recoveryLogCapacity, plan.Header().defaultSeed, 1u);
        if (logRes.IsErr()) {
            return logRes;
        }
    }

    const Span<const Nef1NodeRow> nodes = plan.Nodes();
    Array<NodeState> candidateNodes(allocator);
    Array<VfxFrozenDeathSnapshot> candidateLastDeaths(allocator);
    Array<VfxFrozenDeathSnapshot> candidateDeathQueue(allocator);
    if (!candidateNodes.Reserve(nodes.Size()) || !candidateLastDeaths.Reserve(kNef1MaxParentEventsPerStep) ||
        !candidateDeathQueue.Reserve(kNef1MaxParentEventsPerStep)) {
        return Result<void>::Failure(
            Error{ErrorCode::OutOfMemory, StringView("VFX.CpuRef"), StringView("OOM allocating runtime pools"), 0u});
    }

    for (size_t i = 0u; i < nodes.Size(); ++i) {
        const Nef1NodeRow& nr = nodes.Data()[i];
        NodeState ns;
        ns.play = options;
        ns.particles = Array<VfxCpuParticle>(allocator);
        ns.writeScratch = Array<VfxCpuParticle>(allocator);
        ns.trail = Array<VfxTrailPointCpu>(allocator);
        ns.trailScratch = Array<VfxTrailPointCpu>(allocator);
        if (!ns.particles.Reserve(nr.maxParticles) || !ns.writeScratch.Reserve(nr.maxParticles)) {
            return Result<void>::Failure(Error{ErrorCode::OutOfMemory, StringView("VFX.CpuRef"),
                                               StringView("OOM reserving node particle pool"),
                                               static_cast<uint32_t>(i)});
        }
        if (!CheckedLifetimeNsToSteps(nr.lifetimeNs, plan.Header().stepHz, ns.lifetimeSteps) ||
            ns.lifetimeSteps == 0u) {
            return Result<void>::Failure(Error{ErrorCode::InvalidArgument, StringView("VFX.CpuRef"),
                                               StringView("invalid node lifetime steps"), static_cast<uint32_t>(i)});
        }

        // Find optional trail history config for this node
        ns.historyRow = -1;
        for (uint32_t oi = 0u; oi < nr.outputs.count; ++oi) {
            const uint32_t outIdx = nr.outputs.first + oi;
            if (outIdx >= plan.Outputs().Size()) {
                continue;
            }
            const Nef1OutputRow& o = plan.Outputs().Data()[outIdx];
            if (o.kind == static_cast<uint8_t>(Nef1OutputKind::Trail) && o.historyRow >= 0 &&
                static_cast<size_t>(o.historyRow) < plan.Histories().Size()) {
                ns.historyRow = o.historyRow;
                const Nef1HistoryRow& hr = plan.Histories().Data()[static_cast<uint32_t>(o.historyRow)];
                if (!CheckedLifetimeNsToSteps(hr.lifetimeNs, plan.Header().stepHz, ns.historyLifetimeSteps) ||
                    ns.historyLifetimeSteps == 0u) {
                    return Result<void>::Failure(Error{ErrorCode::InvalidArgument, StringView("VFX.CpuRef"),
                                                       StringView("invalid trail history lifetime steps"),
                                                       static_cast<uint32_t>(i)});
                }
                if (!ns.trail.Reserve(hr.capacity) || !ns.trailScratch.Reserve(hr.capacity)) {
                    return Result<void>::Failure(Error{ErrorCode::OutOfMemory, StringView("VFX.CpuRef"),
                                                       StringView("OOM reserving trail history"),
                                                       static_cast<uint32_t>(i)});
                }
                break;
            }
        }
        (void)candidateNodes.TryPushBack(std::move(ns));
    }

    // All fallible allocations succeeded; commit into live instance atomically.
    m_ownedPlan = Shared<Nef1Plan>{};
    m_allocator = allocator;
    m_plan = &plan;
    m_worldKey = worldKey;
    m_instanceId = instanceId;
    m_playGeneration = playGeneration;
    m_deviceEpoch = 1u;
    m_requestedMode = requestedMode;
    m_selection = sel;
    m_currentStep = 0u;
    m_advanceSeq = 0u;
    m_prevAnchor = initialAnchor;
    m_currentAnchor = initialAnchor;
    m_emitting = true;
    m_cascadeStats = VfxCpuCascadeStats{};
    m_committedOverrides = VfxCpuRuntimeOverrides{};
    m_stagedOverrides = VfxCpuRuntimeOverrides{};
    m_hasStagedOverrides = false;
    m_overrideRevision = 0u;
    m_drain.Initialize(worldKey, instanceId, playGeneration, static_cast<uint32_t>(plan.Groups().Size()));
    m_recoveryLog = std::move(candidateLog);
    m_nodes = std::move(candidateNodes);
    m_lastDeathSnapshots = std::move(candidateLastDeaths);
    m_stepDeathQueue = std::move(candidateDeathQueue);

    ExecuteInitialStep0(plan, initialAnchor);
    if (m_recoveryLog.Capacity() > 0u) {
        VfxAnchorSample s0{};
        s0.step = 0u;
        s0.position = initialAnchor;
        (void)m_recoveryLog.TryRecordSample(s0);
        m_recoveryLog.SetLastAcceptedCommit(0u, 0u);
    }

    m_initialized = true;
    return Result<void>::Success();
}

void VfxCpuEffectInstance::ExecuteInitialStep0(const Nef1Plan& plan, Vec2 anchor) noexcept {
    const Span<const Nef1NodeRow> nodes = plan.Nodes();
    const Span<const Nef1BurstRow> bursts = plan.Bursts();

    for (uint32_t nIdx = 0u; nIdx < nodes.Size(); ++nIdx) {
        const Nef1NodeRow& nr = nodes.Data()[nIdx];
        NodeState& ns = m_nodes.Data()[nIdx];
        for (uint32_t bi = 0u; bi < nr.bursts.count; ++bi) {
            const Nef1BurstRow& b = bursts.Data()[nr.bursts.first + bi];
            if (b.firstTimeNs == 0u && !ns.burstFired[bi]) {
                ns.burstFired[bi] = true;
                for (uint32_t k = 0u; k < ns.play.Count(b.count); ++k) {
                    if (ns.particles.Size() < nr.maxParticles) {
                        VfxCpuParticle p{};
                        p.birthSeq = ns.nextBirthSeq++;
                        p.birthStep = 0u;
                        p.lifetimeSteps = ns.lifetimeSteps;
                        p.pos = (nr.space == static_cast<uint8_t>(Nef1SpaceKind::Local)) ? Vec2(0.0f, 0.0f) : anchor;
                        p.vel = ApplySpeedLimit(Vec2(nr.velX, nr.velY) * ns.play.scale, nr.speedLimit * ns.play.scale);
                        p.size = Vec2(nr.sizeX, nr.sizeY) * ns.play.scale;
                        p.rotationRad = 0.0f;
                        p.angularVelocity = nr.angularVelocity;
                        p.alphaMultiplier = plan.EvaluateNodeAlpha(nIdx, 0.0f);
                        p.cascadeDepth = 0u;
                        (void)ns.particles.TryPushBack(p);
                        ++ns.acceptedTotal;

                        // Initial trail sample at birth step 0
                        if (ns.historyRow >= 0) {
                            const Nef1HistoryRow& hr = plan.Histories().Data()[static_cast<uint32_t>(ns.historyRow)];
                            VfxTrailPointCpu tp{};
                            tp.worldPos =
                                (nr.space == static_cast<uint8_t>(Nef1SpaceKind::Local)) ? (anchor + p.pos) : p.pos;
                            tp.width = hr.width * ns.play.scale;
                            tp.birthStep = 0u;
                            tp.normalizedAge = 0.0f;
                            if (ns.trail.Size() < hr.capacity) {
                                (void)ns.trail.TryPushBack(tp);
                            }
                        }
                    } else {
                        ++ns.droppedTotal;
                    }
                }
            }
        }
    }
}

uint32_t VfxCpuEffectInstance::PendingBurstsForNode(const Nef1Plan& plan, uint32_t nodeRow) const noexcept {
    const uint32_t direct = m_committedOverrides.pendingBurstsByNode[nodeRow];
    if (m_committedOverrides.pendingRootBursts == 0u) {
        return direct;
    }
    const Span<const Nef1DeathEdgeRow> edges = plan.DeathEdges();
    for (size_t i = 0u; i < edges.Size(); ++i) {
        if (edges.Data()[i].childNodeRow == nodeRow) {
            return direct;
        }
    }
    return direct + m_committedOverrides.pendingRootBursts;
}

Result<void> VfxCpuEffectInstance::ValidateOverrides(const VfxCpuRuntimeOverrides& overrides) const noexcept {
    if (!m_initialized || m_plan == nullptr) {
        return Result<void>::Failure(
            Error{ErrorCode::InvalidState, StringView("VFX.CpuRef"), StringView("instance not initialized"), 0u});
    }
    if (!IsFiniteFloat(overrides.emissionRateScale) || overrides.emissionRateScale < 0.0f) {
        return Result<void>::Failure(
            Error{ErrorCode::InvalidArgument, StringView("VFX.CpuRef"), StringView("invalid emissionRateScale"), 1u});
    }
    if (!IsFiniteFloat(overrides.uniformScale) || !(overrides.uniformScale > 0.0f)) {
        return Result<void>::Failure(
            Error{ErrorCode::InvalidArgument, StringView("VFX.CpuRef"), StringView("invalid uniformScale"), 2u});
    }
    if (overrides.burstNodeRow != UINT32_MAX && static_cast<size_t>(overrides.burstNodeRow) >= m_nodes.Size()) {
        return Result<void>::Failure(
            Error{ErrorCode::InvalidArgument, StringView("VFX.CpuRef"), StringView("burstNodeRow out of range"), 3u});
    }
    if (overrides.uniformScale != 1.0f) {
        const Span<const Nef1NodeRow> nodes = m_plan->Nodes();
        for (size_t i = 0u; i < nodes.Size(); ++i) {
            const float combinedScale = m_nodes.Data()[i].play.scale * overrides.uniformScale;
            if (!IsFiniteFloat(combinedScale) ||
                !IsFiniteFloat(nodes.Data()[i].sizeX * combinedScale) ||
                !IsFiniteFloat(nodes.Data()[i].sizeY * combinedScale)) {
                return Result<void>::Failure(
                    Error{ErrorCode::Overflow, StringView("VFX.CpuRef"), StringView("uniformScale overflows node size"),
                          static_cast<uint32_t>(i)});
            }
        }
        const Span<const Nef1HistoryRow> histories = m_plan->Histories();
        for (size_t i = 0u; i < histories.Size(); ++i) {
            if (!IsFiniteFloat(histories.Data()[i].width * overrides.uniformScale)) {
                return Result<void>::Failure(
                    Error{ErrorCode::Overflow, StringView("VFX.CpuRef"),
                          StringView("uniformScale overflows trail width"), static_cast<uint32_t>(i)});
            }
        }
        for (size_t i = 0u; i < m_nodes.Size(); ++i) {
            const int32_t hrIdx = m_nodes.Data()[i].historyRow;
            if (hrIdx >= 0 && static_cast<size_t>(hrIdx) < histories.Size()) {
                const float combinedScale = m_nodes.Data()[i].play.scale * overrides.uniformScale;
                if (!IsFiniteFloat(combinedScale) ||
                    !IsFiniteFloat(histories.Data()[static_cast<size_t>(hrIdx)].width * combinedScale)) {
                    return Result<void>::Failure(
                        Error{ErrorCode::Overflow, StringView("VFX.CpuRef"),
                              StringView("uniformScale overflows scaled trail width"), static_cast<uint32_t>(i)});
                }
            }
        }
    }
    return Result<void>::Success();
}

void VfxCpuEffectInstance::EnsureStagedOverridesInitialized() noexcept {
    if (!m_hasStagedOverrides) {
        m_stagedOverrides = m_committedOverrides;
        m_hasStagedOverrides = true;
    }
}

Result<void> VfxCpuEffectInstance::StageOverrides(const VfxCpuRuntimeOverrides& overrides) noexcept {
    const Result<void> valid = ValidateOverrides(overrides);
    if (valid.IsErr()) {
        return valid;
    }
    uint64_t routed = overrides.pendingRootBursts;
    for (uint32_t i = 0u; i < kNef1MaxNodes; ++i) {
        const uint32_t count = overrides.pendingBurstsByNode[i];
        if (count != 0u && i >= m_nodes.Size()) {
            return Error{ErrorCode::InvalidArgument, "VFX.CpuRef", "burst target out of range", i};
        }
        routed += count;
    }
    VfxCpuRuntimeOverrides candidate = overrides;
    if (routed == 0u && overrides.pendingBurstCount != 0u) {
        if (overrides.burstNodeRow == UINT32_MAX) {
            candidate.pendingRootBursts = overrides.pendingBurstCount;
        } else {
            candidate.pendingBurstsByNode[overrides.burstNodeRow] = overrides.pendingBurstCount;
        }
    } else if (routed != overrides.pendingBurstCount) {
        return Error{ErrorCode::InvalidArgument, "VFX.CpuRef", "inconsistent burst total"};
    }
    m_stagedOverrides = candidate;
    m_hasStagedOverrides = true;
    return Result<void>::Success();
}

Result<void> VfxCpuEffectInstance::StageTint(uint32_t tintColorRGBA) noexcept {
    if (!m_initialized || m_plan == nullptr) {
        return Result<void>::Failure(
            Error{ErrorCode::InvalidState, StringView("VFX.CpuRef"), StringView("instance not initialized"), 0u});
    }
    EnsureStagedOverridesInitialized();
    m_stagedOverrides.tintColorRGBA = tintColorRGBA;
    return Result<void>::Success();
}

Result<void> VfxCpuEffectInstance::StageEmissionRateScale(float emissionRateScale) noexcept {
    if (!m_initialized || m_plan == nullptr) {
        return Result<void>::Failure(
            Error{ErrorCode::InvalidState, StringView("VFX.CpuRef"), StringView("instance not initialized"), 0u});
    }
    VfxCpuRuntimeOverrides candidate = m_hasStagedOverrides ? m_stagedOverrides : m_committedOverrides;
    candidate.emissionRateScale = emissionRateScale;
    const Result<void> valid = ValidateOverrides(candidate);
    if (valid.IsErr()) {
        return valid;
    }
    m_stagedOverrides = candidate;
    m_hasStagedOverrides = true;
    return Result<void>::Success();
}

Result<void> VfxCpuEffectInstance::StageUniformScale(float uniformScale) noexcept {
    if (!m_initialized || m_plan == nullptr) {
        return Result<void>::Failure(
            Error{ErrorCode::InvalidState, StringView("VFX.CpuRef"), StringView("instance not initialized"), 0u});
    }
    VfxCpuRuntimeOverrides candidate = m_hasStagedOverrides ? m_stagedOverrides : m_committedOverrides;
    candidate.uniformScale = uniformScale;
    const Result<void> valid = ValidateOverrides(candidate);
    if (valid.IsErr()) {
        return valid;
    }
    m_stagedOverrides = candidate;
    m_hasStagedOverrides = true;
    return Result<void>::Success();
}

Result<void> VfxCpuEffectInstance::StageExplicitBurst(uint32_t count, uint32_t nodeRow) noexcept {
    if (!m_initialized || m_plan == nullptr) {
        return Result<void>::Failure(
            Error{ErrorCode::InvalidState, StringView("VFX.CpuRef"), StringView("instance not initialized"), 0u});
    }
    if (count == 0u || (nodeRow != UINT32_MAX && static_cast<size_t>(nodeRow) >= m_nodes.Size())) {
        return Result<void>::Failure(
            Error{ErrorCode::InvalidArgument, StringView("VFX.CpuRef"), StringView("invalid explicit burst request"),
                  0u});
    }
    VfxCpuRuntimeOverrides candidate = m_hasStagedOverrides ? m_stagedOverrides : m_committedOverrides;
    if (count > UINT32_MAX - candidate.pendingBurstCount) {
        return Result<void>::Failure(
            Error{ErrorCode::Overflow, StringView("VFX.CpuRef"), StringView("explicit burst count overflow"), 0u});
    }
    candidate.pendingBurstCount += count;
    candidate.burstNodeRow = nodeRow;
    if (nodeRow == UINT32_MAX) {
        candidate.pendingRootBursts += count;
    } else {
        candidate.pendingBurstsByNode[nodeRow] += count;
    }
    m_stagedOverrides = candidate;
    m_hasStagedOverrides = true;
    return Result<void>::Success();
}

Result<void> VfxCpuEffectInstance::CommitOverrides() noexcept {
    if (!m_initialized || m_plan == nullptr) {
        return Result<void>::Failure(
            Error{ErrorCode::InvalidState, StringView("VFX.CpuRef"), StringView("instance not initialized"), 0u});
    }
    if (!m_hasStagedOverrides) {
        return Result<void>::Success();
    }
    const Result<void> valid = ValidateOverrides(m_stagedOverrides);
    if (valid.IsErr()) {
        return valid;
    }
    m_committedOverrides = m_stagedOverrides;
    m_hasStagedOverrides = false;
    ++m_overrideRevision;
    return Result<void>::Success();
}

void VfxCpuEffectInstance::RollbackOverrides() noexcept {
    m_hasStagedOverrides = false;
    m_stagedOverrides = m_committedOverrides;
}

VfxCpuExecutionTelemetry VfxCpuEffectInstance::QueryExecutionTelemetry() const noexcept {
    VfxCpuExecutionTelemetry t{};
    if (!m_initialized || m_plan == nullptr) {
        return t;
    }
    t.worldKey = m_worldKey;
    t.instanceId = m_instanceId;
    t.playGeneration = m_playGeneration;
    t.deviceEpoch = m_deviceEpoch;
    t.currentStep = m_currentStep;
    t.totalNodeCount = static_cast<uint32_t>(m_nodes.Size());
    t.overrideRevision = m_overrideRevision;
    t.finished = IsFinished();

    const VfxPlanBudgetSummary budget = EstimateSelectedPlanBudget(*m_plan, m_selection);
    t.cpuGroupCount = budget.cpuGroupCount;
    t.analyticGroupCount = budget.analyticGroupCount;
    t.computeGroupCount = budget.computeGroupCount;
    t.estimatedCpuBytes = budget.cpuBytes;
    t.estimatedGpuBytes = budget.totalGpuBytes;

    const uint32_t distinctPaths =
        (t.cpuGroupCount > 0u ? 1u : 0u) + (t.analyticGroupCount > 0u ? 1u : 0u) +
        (t.computeGroupCount > 0u ? 1u : 0u);
    t.isHybridMultiGroup = distinctPaths > 1u;
    if (t.computeGroupCount > 0u) {
        t.actualPath = VfxSelectedPath::ComputeGpu;
    } else if (t.analyticGroupCount > 0u) {
        t.actualPath = VfxSelectedPath::AnalyticGpu;
    } else if (t.cpuGroupCount > 0u) {
        t.actualPath = VfxSelectedPath::Cpu;
    } else {
        t.actualPath = VfxSelectedPath::None;
    }

    for (size_t i = 0u; i < m_nodes.Size(); ++i) {
        const NodeState& ns = m_nodes.Data()[i];
        const uint32_t alive = static_cast<uint32_t>(ns.particles.Size());
        const uint32_t trailPts = static_cast<uint32_t>(ns.trail.Size());
        const bool hasPendingBurst =
            m_emitting && m_committedOverrides.pendingBurstCount > 0u &&
            PendingBurstsForNode(*m_plan, static_cast<uint32_t>(i)) != 0u;
        if (alive > 0u || trailPts > 0u || hasPendingBurst || (m_emitting && !t.finished)) {
            ++t.activeEmitterCount;
        }
        t.aliveParticles += alive;
        t.activeTrailPoints += trailPts;
        t.acceptedSpawns += ns.acceptedTotal;
        t.droppedSpawns += ns.droppedTotal;
    }
    return t;
}

bool VfxCpuEffectInstance::IsGroupDrained(const Nef1Plan& plan, uint32_t groupRow) const noexcept {
    const Span<const Nef1NodeRow> nodes = plan.Nodes();
    for (uint32_t i = 0u; i < nodes.Size(); ++i) {
        const Nef1NodeRow& nr = nodes.Data()[i];
        if (nr.groupRow != groupRow) {
            continue;
        }
        const NodeState& ns = m_nodes.Data()[i];
        if (!ns.particles.IsEmpty() || !ns.trail.IsEmpty()) {
            return false;
        }
        if (m_emitting) {
            if (PendingBurstsForNode(plan, i) != 0u) {
                return false;
            }
            for (uint32_t bi = 0u; bi < nr.bursts.count; ++bi) {
                if (!ns.burstFired[bi]) {
                    return false;
                }
            }
        }
    }
    return true;
}

Result<void> VfxAnchorPath::Append(uint64_t duration, Vec2 end, uint64_t consuming) noexcept {
    if (!duration || !IsFiniteFloat(end.x) || !IsFiniteFloat(end.y) ||
        !IsFiniteFloat(m_start.x) || !IsFiniteFloat(m_start.y)) {
        return Error{ErrorCode::InvalidArgument, "VFX.Anchor", "invalid time or position"};
    }
    if (duration > UINT64_MAX - m_pending) {
        return Error{ErrorCode::OutOfCapacity, "VFX.Anchor", "time overflow"};
    }
    if (consuming > m_pending + duration) {
        return Error{ErrorCode::InvalidArgument, "VFX.Anchor", "consume beyond path"};
    }
    // Merge consecutive stationary segments only. Even collinear movement
    // with a speed change can change a delayed particle's birth position.
    if (m_count) {
        auto& tail = m_points[m_count - 1u];
        const Vec2 prev = m_count == 1u ? m_start : m_points[m_count - 2u].end;
        if (prev.x == end.x && prev.y == end.y && tail.end.x == end.x && tail.end.y == end.y &&
            duration <= UINT64_MAX - tail.duration) {
            tail.duration += duration;
            m_pending += duration;
            return {};
        }
    }
    if (m_count > kMaxSegments || (m_count == kMaxSegments &&
        consuming < m_points[0].duration - m_consumed)) {
        return Error{ErrorCode::OutOfCapacity, "VFX.Anchor", "too many pending segments"};
    }
    m_points[m_count++] = {duration, end};
    m_pending += duration;
    return {};
}

Vec2 VfxAnchorPath::Sample(uint64_t offset) const noexcept {
    Vec2 prev = m_start;
    for (uint32_t i = 0u; i < m_count; ++i) {
        const auto& segment = m_points[i];
        const uint64_t spent = i == 0u ? m_consumed : 0u;
        const uint64_t left = segment.duration - spent;
        if (offset == left) return segment.end;
        if (offset < left) {
            const double t = static_cast<double>(spent + offset) / static_cast<double>(segment.duration);
            return Vec2(static_cast<float>(prev.x + (static_cast<double>(segment.end.x) - prev.x) * t),
                        static_cast<float>(prev.y + (static_cast<double>(segment.end.y) - prev.y) * t));
        }
        offset -= left;
        prev = segment.end;
    }
    return prev;
}

void VfxAnchorPath::Consume(uint64_t duration) noexcept {
    if (!duration || duration > m_pending) return;
    m_pending -= duration;
    uint32_t first = 0u;
    while (first < m_count && duration >= m_points[first].duration - m_consumed) {
        duration -= m_points[first].duration - m_consumed;
        m_start = m_points[first++].end;
        m_consumed = 0u;
    }
    m_consumed += duration;
    if (first) {
        m_count -= first;
        for (uint32_t i = 0u; i < m_count; ++i) m_points[i] = m_points[first + i];
    }
}

Result<void> VfxCpuEffectInstance::AdvanceAlongPath(uint32_t substeps, const VfxAnchorPath& path) noexcept {
    if (!m_initialized || !m_plan || m_recoveryLog.Capacity() != 0u) {
        return Error{ErrorCode::InvalidState, "VFX.Anchor", "requires retained CPU simulation"};
    }
    if (!substeps) return {};
    if (m_currentStep > UINT64_MAX - substeps || m_advanceSeq == UINT64_MAX ||
        path.Pending() < substeps * VfxAnchorPath::kStep) {
        return Error{ErrorCode::OutOfCapacity, "VFX.Anchor", "insufficient path or step overflow"};
    }
    const Vec2 start = path.Sample(0u);
    if (start.x != m_currentAnchor.x || start.y != m_currentAnchor.y) {
        return Error{ErrorCode::InvalidArgument, "VFX.Anchor", "discontinuous anchor path"};
    }
    for (uint32_t i = 0u; i < substeps; ++i) {
        const uint64_t offset = i * VfxAnchorPath::kStep;
        const Vec2 next = path.Sample(offset + VfxAnchorPath::kStep);
        ExecuteSingleSubstep(*m_plan, m_currentAnchor, next, 1u, false, &path, offset);
    }
    ++m_advanceSeq;
    return {};
}

void VfxCpuEffectInstance::ExecuteSingleSubstep(const Nef1Plan& plan, Vec2 prevAnchor, Vec2 nextAnchor,
                                                uint32_t shardCount, bool suppressNotifications,
                                                const VfxAnchorPath* path, uint64_t pathOffset) noexcept {
    const uint64_t nextStep = m_currentStep + 1u;
    const double h = 1.0 / static_cast<double>(plan.Header().stepHz);
    const Span<const Nef1NodeRow> nodes = plan.Nodes();
    const Span<const Nef1BurstRow> bursts = plan.Bursts();
    const Span<const Nef1DeathEdgeRow> edges = plan.DeathEdges();

    if (shardCount == 0u) {
        shardCount = 1u;
    }

    m_stepDeathQueue.Clear();
    m_lastDeathSnapshots.Clear();

    // ========================================================================
    // Phase 1 & 2: Age, Freeze Death Snapshots BEFORE Recycle, Stable Compaction
    // Supports sharded execution (1..N shards) with exclusive prefix sum preserving
    // identical birth order!
    // ========================================================================
    for (uint32_t nIdx = 0u; nIdx < nodes.Size(); ++nIdx) {
        const Nef1NodeRow& nr = nodes.Data()[nIdx];
        NodeState& ns = m_nodes.Data()[nIdx];
        const uint32_t aliveBefore = static_cast<uint32_t>(ns.particles.Size());
        const bool isParentOfChild = (nr.dataNeeds & Nef1Need_ParentDeathSnapshot) != 0u;

        ns.writeScratch.Clear();
        if (aliveBefore > 0u) {
            const uint32_t effShards = shardCount < aliveBefore ? shardCount : aliveBefore;
            const uint32_t chunk = (aliveBefore + effShards - 1u) / effShards;

            // Process shards in canonical shard index order (0..effShards-1)
            for (uint32_t sh = 0u; sh < effShards; ++sh) {
                const uint32_t begin = sh * chunk;
                uint32_t end = begin + chunk;
                if (end > aliveBefore) {
                    end = aliveBefore;
                }
                for (uint32_t pIdx = begin; pIdx < end; ++pIdx) {
                    VfxCpuParticle p = ns.particles.Data()[pIdx];
                    const uint64_t ageSteps = nextStep - p.birthStep;
                    if (ageSteps >= p.lifetimeSteps) {
                        // FREEZE last alive posture BEFORE slot recycling!
                        if (isParentOfChild) {
                            ++m_cascadeStats.deathEventsCaptured;
                            if (p.cascadeDepth >= kNef1MaxCascadeDepth) {
                                ++m_cascadeStats.droppedDepthCap;
                            } else if (m_stepDeathQueue.Size() >= kNef1MaxParentEventsPerStep) {
                                ++m_cascadeStats.droppedQueueCap;
                            } else {
                                VfxFrozenDeathSnapshot snap{};
                                snap.instanceId = m_instanceId;
                                snap.parentEmitterId = nr.emitterId;
                                snap.parentNodeRow = static_cast<uint16_t>(nIdx);
                                snap.parentBirthSeq = p.birthSeq;
                                snap.triggerOrder = pIdx;
                                snap.lastAlivePos = (nr.space == static_cast<uint8_t>(Nef1SpaceKind::Local))
                                                        ? (prevAnchor + p.pos)
                                                        : p.pos;
                                snap.lastAliveVel = p.vel;
                                snap.lastAliveColor = 0xFFFFFFFFu;
                                snap.parentDepth = p.cascadeDepth;
                                (void)m_stepDeathQueue.TryPushBack(snap);
                                (void)m_lastDeathSnapshots.TryPushBack(snap);
                            }
                        }
                        continue; // Dead -> not copied into writeScratch
                    }

                    // Alive -> integrate motion (semi-implicit v1 = limit(v0), p1 = p0 + v1 * h)
                    p.vel = ApplySpeedLimit(p.vel, nr.speedLimit * ns.play.scale);
                    p.pos.x = static_cast<float>(static_cast<double>(p.pos.x) + static_cast<double>(p.vel.x) * h);
                    p.pos.y = static_cast<float>(static_cast<double>(p.pos.y) + static_cast<double>(p.vel.y) * h);
                    // Exact rational angle & normalized age from integer step delta!
                    const double ageSec = static_cast<double>(ageSteps) * h;
                    p.rotationRad = static_cast<float>(static_cast<double>(p.angularVelocity) * ageSec);
                    const float u = static_cast<float>(static_cast<double>(ageSteps) /
                                                       static_cast<double>(p.lifetimeSteps));
                    p.alphaMultiplier = plan.EvaluateNodeAlpha(nIdx, u);
                    (void)ns.writeScratch.TryPushBack(p);
                }
            }
        }

        // Swap compacted survivors back into particles (preserves exact birth order!)
        ns.particles.Clear();
        for (size_t k = 0u; k < ns.writeScratch.Size(); ++k) {
            (void)ns.particles.TryPushBack(ns.writeScratch.Data()[k]);
        }
    }

    // ========================================================================
    // Phase 3: Normal Spawns (Bursts due on nextStep)
    // Interpolates anchor at exact intra-step fraction; newborns enter with age 0 (NOT integrated!).
    // ========================================================================
    if (m_emitting) {
        for (uint32_t nIdx = 0u; nIdx < nodes.Size(); ++nIdx) {
            const Nef1NodeRow& nr = nodes.Data()[nIdx];
            NodeState& ns = m_nodes.Data()[nIdx];
            for (uint32_t bi = 0u; bi < nr.bursts.count; ++bi) {
                if (ns.burstFired[bi]) {
                    continue;
                }
                const Nef1BurstRow& b = bursts.Data()[nr.bursts.first + bi];
                uint64_t dueStep = 0u;
                uint32_t remNs = 0u;
                if (CheckedTimeNsToDueStep(b.firstTimeNs, plan.Header().stepHz, dueStep, remNs) &&
                    dueStep == nextStep) {
                    ns.burstFired[bi] = true;
                    const double frac = (remNs != 0u) ? (static_cast<double>(remNs) / 1e9) : 1.0;
                    const uint64_t within = remNs ? remNs : VfxAnchorPath::kStep;
                    const Vec2 interpAnchor = path ? path->Sample(pathOffset + within) : Vec2(
                        static_cast<float>(static_cast<double>(prevAnchor.x) +
                                           (static_cast<double>(nextAnchor.x) - static_cast<double>(prevAnchor.x)) *
                                               frac),
                        static_cast<float>(static_cast<double>(prevAnchor.y) +
                                           (static_cast<double>(nextAnchor.y) - static_cast<double>(prevAnchor.y)) *
                                               frac));
                    const uint32_t baseBurstCount = ns.play.Count(b.count);
                    uint64_t scaledBurstCount = static_cast<uint64_t>(baseBurstCount);
                    if (m_committedOverrides.emissionRateScale != 1.0f) {
                        const double scaledD = floor(static_cast<double>(baseBurstCount) *
                                                         static_cast<double>(m_committedOverrides.emissionRateScale) +
                                                     1e-9);
                        if (!isfinite(scaledD) || scaledD >= kMaxExactU64Double) {
                            scaledBurstCount = UINT64_MAX;
                        } else if (scaledD > 0.0) {
                            scaledBurstCount = static_cast<uint64_t>(scaledD);
                        } else {
                            scaledBurstCount = 0u;
                        }
                    }
                    const uint32_t avail = nr.maxParticles > static_cast<uint32_t>(ns.particles.Size())
                                               ? (nr.maxParticles - static_cast<uint32_t>(ns.particles.Size()))
                                               : 0u;
                    const uint32_t toSpawn =
                        scaledBurstCount < static_cast<uint64_t>(avail) ? static_cast<uint32_t>(scaledBurstCount) : avail;
                    const uint64_t dropped = scaledBurstCount - static_cast<uint64_t>(toSpawn);
                    for (uint32_t k = 0u; k < toSpawn; ++k) {
                        VfxCpuParticle p{};
                        p.birthSeq = ns.nextBirthSeq++;
                        p.birthStep = nextStep;
                        p.lifetimeSteps = ns.lifetimeSteps;
                        p.pos = (nr.space == static_cast<uint8_t>(Nef1SpaceKind::Local)) ? Vec2(0.0f, 0.0f)
                                                                                         : interpAnchor;
                        p.vel = ApplySpeedLimit(Vec2(nr.velX, nr.velY) * ns.play.scale, nr.speedLimit * ns.play.scale);
                        p.size = Vec2(nr.sizeX, nr.sizeY) * ns.play.scale;
                        p.rotationRad = 0.0f;
                        p.angularVelocity = nr.angularVelocity;
                        p.alphaMultiplier = plan.EvaluateNodeAlpha(nIdx, 0.0f);
                        p.cascadeDepth = 0u;
                        (void)ns.particles.TryPushBack(p);
                        ++ns.acceptedTotal;
                    }
                    if (dropped > 0u) {
                        // Full pool: reject WITHOUT consuming nextBirthSeq!
                        ns.droppedTotal = SaturatingAddU64(ns.droppedTotal, dropped);
                    }
                }
            }
        }

        // Committed explicit runtime burst trigger (consumed once per non-zero substep).
        if (m_committedOverrides.pendingBurstCount > 0u) {
            for (uint32_t nIdx = 0u; nIdx < nodes.Size(); ++nIdx) {
                const uint32_t explicitCount = PendingBurstsForNode(plan, nIdx);
                if (explicitCount == 0u) {
                    continue;
                }
                const Nef1NodeRow& nr = nodes.Data()[nIdx];
                NodeState& ns = m_nodes.Data()[nIdx];
                const uint32_t avail = nr.maxParticles > static_cast<uint32_t>(ns.particles.Size())
                                           ? (nr.maxParticles - static_cast<uint32_t>(ns.particles.Size()))
                                           : 0u;
                const uint32_t toSpawn = explicitCount < avail ? explicitCount : avail;
                const uint64_t dropped = static_cast<uint64_t>(explicitCount - toSpawn);
                for (uint32_t k = 0u; k < toSpawn; ++k) {
                    VfxCpuParticle p{};
                    p.birthSeq = ns.nextBirthSeq++;
                    p.birthStep = nextStep;
                    p.lifetimeSteps = ns.lifetimeSteps;
                    p.pos = (nr.space == static_cast<uint8_t>(Nef1SpaceKind::Local)) ? Vec2(0.0f, 0.0f)
                                                                                     : nextAnchor;
                    p.vel = ApplySpeedLimit(Vec2(nr.velX, nr.velY) * ns.play.scale, nr.speedLimit * ns.play.scale);
                    p.size = Vec2(nr.sizeX, nr.sizeY) * ns.play.scale;
                    p.rotationRad = 0.0f;
                    p.angularVelocity = nr.angularVelocity;
                    p.alphaMultiplier = plan.EvaluateNodeAlpha(nIdx, 0.0f);
                    p.cascadeDepth = 0u;
                    (void)ns.particles.TryPushBack(p);
                    ++ns.acceptedTotal;
                }
                if (dropped > 0u) {
                    // Full pool: reject WITHOUT consuming nextBirthSeq!
                    ns.droppedTotal = SaturatingAddU64(ns.droppedTotal, dropped);
                }
            }
            m_committedOverrides.pendingBurstsByNode.Fill(0u);
            m_committedOverrides.pendingRootBursts = 0u;
            m_committedOverrides.pendingBurstCount = 0u;
        }
    }

    // ========================================================================
    // Phase 4: Bounded Cascade Spawns from Frozen Death Snapshots
    // Canonical sort: (instanceId, parentEmitterId, parentBirthSeq, triggerOrder).
    // Child enters with age 0 at step end (NOT integrated on birth step!).
    // ========================================================================
    for (size_t i = 0u; i < m_stepDeathQueue.Size(); ++i) {
        for (size_t j = i + 1u; j < m_stepDeathQueue.Size(); ++j) {
            if (DeathSnapshotLess(m_stepDeathQueue.Data()[j], m_stepDeathQueue.Data()[i])) {
                const VfxFrozenDeathSnapshot tmp = m_stepDeathQueue.Data()[i];
                m_stepDeathQueue.Data()[i] = m_stepDeathQueue.Data()[j];
                m_stepDeathQueue.Data()[j] = tmp;
            }
        }
    }

    for (size_t di = 0u; di < m_stepDeathQueue.Size(); ++di) {
        const VfxFrozenDeathSnapshot& snap = m_stepDeathQueue.Data()[di];
        ++m_cascadeStats.deathEventsConsumed;
        for (size_t ei = 0u; ei < edges.Size(); ++ei) {
            const Nef1DeathEdgeRow& edge = edges.Data()[ei];
            if (edge.parentNodeRow != snap.parentNodeRow) {
                continue;
            }
            const uint32_t childRow = edge.childNodeRow;
            const Nef1NodeRow& cnr = nodes.Data()[childRow];
            NodeState& cns = m_nodes.Data()[childRow];
            const Vec2 inheritedVel(
                static_cast<float>(static_cast<double>(cnr.velX * cns.play.scale) +
                                   static_cast<double>(edge.inheritVelocity) * static_cast<double>(snap.lastAliveVel.x)),
                static_cast<float>(static_cast<double>(cnr.velY * cns.play.scale) +
                                   static_cast<double>(edge.inheritVelocity) *
                                       static_cast<double>(snap.lastAliveVel.y)));
            const Vec2 childVel = ApplySpeedLimit(inheritedVel, cnr.speedLimit * cns.play.scale);
            const uint32_t childAvail = cnr.maxParticles > static_cast<uint32_t>(cns.particles.Size())
                                            ? (cnr.maxParticles - static_cast<uint32_t>(cns.particles.Size()))
                                            : 0u;
            const uint32_t childToSpawn = edge.childCount < childAvail ? edge.childCount : childAvail;
            const uint64_t childDropped = static_cast<uint64_t>(edge.childCount - childToSpawn);
            for (uint32_t k = 0u; k < childToSpawn; ++k) {
                VfxCpuParticle cp{};
                cp.birthSeq = cns.nextBirthSeq++;
                cp.birthStep = nextStep;
                cp.lifetimeSteps = cns.lifetimeSteps;
                cp.pos = snap.lastAlivePos;
                cp.vel = childVel;
                cp.size = Vec2(cnr.sizeX, cnr.sizeY) * cns.play.scale;
                cp.rotationRad = 0.0f;
                cp.angularVelocity = cnr.angularVelocity;
                cp.alphaMultiplier = plan.EvaluateNodeAlpha(childRow, 0.0f);
                cp.cascadeDepth = static_cast<uint8_t>(snap.parentDepth + 1u);
                (void)cns.particles.TryPushBack(cp);
                ++cns.acceptedTotal;
            }
            if (childDropped > 0u) {
                cns.droppedTotal = SaturatingAddU64(cns.droppedTotal, childDropped);
            }
        }
    }

    // ========================================================================
    // Phase 5: Trail History Expiry & Distance Sampling (preserves keepTail!)
    // ========================================================================
    for (uint32_t nIdx = 0u; nIdx < nodes.Size(); ++nIdx) {
        NodeState& ns = m_nodes.Data()[nIdx];
        if (ns.historyRow < 0) {
            continue;
        }
        const Nef1NodeRow& nr = nodes.Data()[nIdx];
        const Nef1HistoryRow& hr = plan.Histories().Data()[static_cast<uint32_t>(ns.historyRow)];
        const bool keepTail = (hr.flags & Nef1HistoryFlag_KeepTail) != 0u;

        ns.trailScratch.Clear();
        if (!ns.particles.IsEmpty() || keepTail) {
            for (size_t ti = 0u; ti < ns.trail.Size(); ++ti) {
                VfxTrailPointCpu tp = ns.trail.Data()[ti];
                const uint64_t ptAgeSteps = nextStep - tp.birthStep;
                if (ptAgeSteps >= ns.historyLifetimeSteps) {
                    continue; // Expired
                }
                tp.normalizedAge = static_cast<float>(static_cast<double>(ptAgeSteps) /
                                                      static_cast<double>(ns.historyLifetimeSteps));
                (void)ns.trailScratch.TryPushBack(tp);
            }
        }
        ns.trail.Clear();
        for (size_t ti = 0u; ti < ns.trailScratch.Size(); ++ti) {
            (void)ns.trail.TryPushBack(ns.trailScratch.Data()[ti]);
        }

        // Append new trail sample from live source particle if distance >= spacing
        if (!ns.particles.IsEmpty()) {
            const VfxCpuParticle& srcP = ns.particles.Data()[0u];
            const Vec2 headWorld =
                (nr.space == static_cast<uint8_t>(Nef1SpaceKind::Local)) ? (nextAnchor + srcP.pos) : srcP.pos;
            bool shouldAppend = ns.trail.IsEmpty();
            if (!shouldAppend) {
                const Vec2 prevPos = ns.trail.Data()[ns.trail.Size() - 1u].worldPos;
                const double dx = static_cast<double>(headWorld.x) - static_cast<double>(prevPos.x);
                const double dy = static_cast<double>(headWorld.y) - static_cast<double>(prevPos.y);
                const double dist = sqrt(dx * dx + dy * dy);
                if (dist + 1e-6 >= static_cast<double>(hr.spacing * ns.play.scale)) {
                    shouldAppend = true;
                }
            }
            if (shouldAppend && hr.capacity > 0u) {
                if (ns.trail.Size() >= hr.capacity) {
                    // Evict oldest point (shift left to preserve chronological order)
                    for (size_t k = 1u; k < ns.trail.Size(); ++k) {
                        ns.trail.Data()[k - 1u] = ns.trail.Data()[k];
                    }
                    ns.trail.PopBack();
                }
                VfxTrailPointCpu tp{};
                tp.worldPos = headWorld;
                tp.width = hr.width * ns.play.scale;
                tp.birthStep = nextStep;
                tp.normalizedAge = 0.0f;
                (void)ns.trail.TryPushBack(tp);
            }
        }
    }

    m_prevAnchor = prevAnchor;
    m_currentAnchor = nextAnchor;
    m_currentStep = nextStep;

    // ========================================================================
    // Phase 6: Per-Group Drain Latch Check (exact step latch!)
    // ========================================================================
    const uint32_t gCount = static_cast<uint32_t>(plan.Groups().Size());
    for (uint32_t g = 0u; g < gCount; ++g) {
        if (IsGroupDrained(plan, g)) {
            m_drain.LatchGroupDrained(g, m_currentStep);
            if (!suppressNotifications && !m_drain.canceled) {
                (void)m_drain.TryEnqueueReceipt(g, m_advanceSeq + 1u, VfxDrainLatchState::kReceiptRingCap);
            }
        }
    }
}

Result<void> VfxCpuEffectInstance::AdvanceSteps(uint32_t substeps, Span<const Vec2> stepAnchors, uint32_t shardCount,
                                                bool suppressNotifications, bool injectFailLastGroup) noexcept {
    if (!m_initialized || m_plan == nullptr) {
        return Result<void>::Failure(
            Error{ErrorCode::InvalidState, StringView("VFX.CpuRef"), StringView("instance not initialized"), 0u});
    }
    if (!stepAnchors.IsEmpty() && stepAnchors.Size() < substeps) {
        return Result<void>::Failure(
            Error{ErrorCode::InvalidArgument, StringView("VFX.CpuRef"), StringView("insufficient stepAnchors"), 0u});
    }
    for (size_t i = 0u; i < stepAnchors.Size(); ++i) {
        if (!IsFiniteFloat(stepAnchors.Data()[i].x) || !IsFiniteFloat(stepAnchors.Data()[i].y)) {
            return Result<void>::Failure(
                Error{ErrorCode::InvalidArgument, StringView("VFX.CpuRef"), StringView("non-finite stepAnchor"), 0u});
        }
    }

    // 0 substeps: strict no-op (no RNG, no emission, no state change).
    if (substeps == 0u) {
        return Result<void>::Success();
    }
    if (static_cast<uint64_t>(substeps) > UINT64_MAX - m_currentStep || m_advanceSeq == UINT64_MAX) {
        return Result<void>::Failure(
            Error{ErrorCode::Overflow, StringView("VFX.CpuRef"), StringView("step or advanceSeq overflow"), 0u});
    }

    // Atomic candidate execution: snapshot before multi-step/mixed-group work so failure publishes ZERO partial state!
    if (injectFailLastGroup) {
        // Save full state, run candidate, fail on last group before publish, restore state cleanly!
        Array<NodeState> backupNodes;
        Result<void> cloneRes = CloneNodeStates(m_nodes, backupNodes);
        if (cloneRes.IsErr()) {
            return cloneRes;
        }
        const uint64_t savedStep = m_currentStep;
        const uint64_t savedAdvance = m_advanceSeq;
        const Vec2 savedPrev = m_prevAnchor;
        const Vec2 savedCur = m_currentAnchor;
        const bool savedEmit = m_emitting;
        const VfxCpuCascadeStats savedStats = m_cascadeStats;
        const VfxDrainLatchState savedDrain = m_drain;
        const VfxCpuRuntimeOverrides savedOverrides = m_committedOverrides;

        for (uint32_t s = 0u; s < substeps; ++s) {
            const Vec2 nextA = stepAnchors.IsEmpty() ? m_currentAnchor : stepAnchors.Data()[s];
            ExecuteSingleSubstep(*m_plan, m_currentAnchor, nextA, shardCount, true);
        }

        // Last group failed -> roll back completely! Zero partial publication!
        m_nodes = std::move(backupNodes);
        m_currentStep = savedStep;
        m_advanceSeq = savedAdvance;
        m_prevAnchor = savedPrev;
        m_currentAnchor = savedCur;
        m_emitting = savedEmit;
        m_cascadeStats = savedStats;
        m_drain = savedDrain;
        m_committedOverrides = savedOverrides;
        m_lastDeathSnapshots.Clear();
        return Result<void>::Failure(Error{ErrorCode::InvalidState, StringView("VFX.CpuRef"),
                                           StringView("last group failed pre-publish; rolled back atomically"),
                                           static_cast<uint32_t>(m_plan->Groups().Size() - 1u)});
    }

    for (uint32_t s = 0u; s < substeps; ++s) {
        const Vec2 prevA = m_currentAnchor;
        const Vec2 nextA = stepAnchors.IsEmpty() ? m_currentAnchor : stepAnchors.Data()[s];
        ExecuteSingleSubstep(*m_plan, prevA, nextA, shardCount, suppressNotifications);
        if (m_recoveryLog.Capacity() > 0u) {
            VfxAnchorSample sample{};
            sample.step = m_currentStep;
            sample.position = nextA;
            (void)m_recoveryLog.TryRecordSample(sample);
        }
    }
    ++m_advanceSeq;
    if (m_recoveryLog.Capacity() > 0u) {
        m_recoveryLog.SetLastAcceptedCommit(m_advanceSeq, m_currentStep);
    }
    return Result<void>::Success();
}

Result<void> VfxCpuEffectInstance::Prewarm(uint32_t steps, Span<const Vec2> stepAnchors,
                                           uint32_t maxPrewarmBudget) noexcept {
    if (steps > maxPrewarmBudget) {
        return Result<void>::Failure(Error{ErrorCode::OutOfCapacity, StringView("VFX.CpuRef"),
                                           StringView("prewarm steps exceed budget"), steps});
    }
    return AdvanceSteps(steps, stepAnchors, 1u, true, false);
}

VfxStepCommandBatchResult VfxCpuEffectInstance::ApplyCommandBatch(Span<const VfxStepCommand> commands) noexcept {
    VfxStepCommandBatchResult res{};
    if (!m_initialized) {
        res.ok = false;
        res.errorCode = ErrorCode::InvalidState;
        res.firstErrorIndex = 0u;
        return res;
    }
    // Preflight pass: validate ALL commands before mutating any state!
    // 64 legal commands; 65th (index 64) atomically fails the whole step!
    if (commands.Size() > kNef1MaxScriptCommandsPerStep) {
        res.ok = false;
        res.errorCode = ErrorCode::OutOfCapacity;
        res.firstErrorIndex = kNef1MaxScriptCommandsPerStep;
        res.committedCount = 0u;
        return res;
    }
    for (size_t i = 0u; i < commands.Size(); ++i) {
        const VfxStepCommand& cmd = commands.Data()[i];
        if (cmd.kind == VfxStepCmdKind::None || cmd.worldKey != m_worldKey || cmd.instanceId != m_instanceId ||
            cmd.playGeneration != m_playGeneration || !IsFiniteFloat(cmd.position.x) ||
            !IsFiniteFloat(cmd.position.y) || !IsFiniteFloat(cmd.rotation) || !IsFiniteFloat(cmd.scale.x) ||
            !IsFiniteFloat(cmd.scale.y)) {
            res.ok = false;
            res.errorCode = ErrorCode::InvalidArgument;
            res.firstErrorIndex = static_cast<uint32_t>(i);
            res.committedCount = 0u;
            return res;
        }
    }
    // Commit pass (guaranteed infallible after preflight)
    for (size_t i = 0u; i < commands.Size(); ++i) {
        const VfxStepCommand& cmd = commands.Data()[i];
        switch (cmd.kind) {
            case VfxStepCmdKind::SetAnchor:
                m_currentAnchor = cmd.position;
                break;
            case VfxStepCmdKind::StopEmission:
                StopEmission();
                break;
            case VfxStepCmdKind::Cancel:
                Cancel();
                break;
            case VfxStepCmdKind::Spawn:
            case VfxStepCmdKind::ManualEmit:
            case VfxStepCmdKind::None:
                break;
        }
    }
    res.ok = true;
    res.errorCode = ErrorCode::Ok;
    res.committedCount = static_cast<uint32_t>(commands.Size());
    return res;
}

Result<void> VfxCpuEffectInstance::ExtractReadOnly(uint16_t viewportId, uint32_t targetVersion, uint64_t deviceEpoch,
                                                   const VfxViewportClipRect& clip, bool deviceLost,
                                                   VfxCpuExtractionOutput& out) const noexcept {
    if (!m_initialized || m_plan == nullptr) {
        return Result<void>::Failure(
            Error{ErrorCode::InvalidState, StringView("VFX.CpuRef"), StringView("instance not initialized"), 0u});
    }
    out.Clear();
    out.viewportId = viewportId;
    out.observedStep = m_currentStep;

    const Span<const Nef1NodeRow> nodes = m_plan->Nodes();
    const Span<const Nef1OutputRow> outputs = m_plan->Outputs();
    const Span<const Nef1VariantRow> variants = m_plan->Variants();

    for (uint32_t oIdx = 0u; oIdx < outputs.Size(); ++oIdx) {
        const Nef1OutputRow& o = outputs.Data()[oIdx];
        const Nef1NodeRow& nr = nodes.Data()[o.nodeRow];
        const NodeState& ns = m_nodes.Data()[o.nodeRow];

        VfxOutputExtractionView view{};
        view.key.worldKey = m_worldKey;
        view.key.instanceId = m_instanceId;
        view.key.playGeneration = m_playGeneration;
        view.key.groupRow = nr.groupRow;
        view.key.nodeRow = o.nodeRow;
        view.key.outputRow = static_cast<uint16_t>(oIdx);
        view.key.viewportId = viewportId;
        view.key.targetVersion = targetVersion;
        view.key.localOrder = o.localOrder;
        view.key.deviceEpoch = deviceEpoch;
        view.key.leaseId = m_instanceId;
        view.sourcePath = m_selection.groups[nr.groupRow].selectedPath;
        view.materialDepRow = o.materialDepRow;
        view.textureDepRow = o.textureDepRow;

        // Attach CPU variant layout digest if present
        for (uint32_t vi = 0u; vi < o.variants.count; ++vi) {
            const Nef1VariantRow& vr = variants.Data()[o.variants.first + vi];
            if (vr.pathBit == Nef1Path_Cpu) {
                view.key.layoutDigest = vr.variantDigest;
                break;
            }
        }

        if (deviceLost) {
            view.kind = VfxOutputViewKind::Empty;
            view.emptyReason = VfxEmptyViewReason::DeviceLost;
            if (!out.views.TryPushBack(view)) {
                return Result<void>::Failure(Error{ErrorCode::OutOfCapacity, StringView("VFX.Extract"),
                                                   StringView("out.views capacity exceeded"), oIdx});
            }
            continue;
        }

        if (o.kind == static_cast<uint8_t>(Nef1OutputKind::Quad)) {
            if (ns.particles.IsEmpty()) {
                view.kind = VfxOutputViewKind::Empty;
                view.emptyReason = m_drain.groups[nr.groupRow].latched ? VfxEmptyViewReason::InstanceDrained
                                                                       : VfxEmptyViewReason::ZeroAliveParticles;
            } else {
                const uint32_t firstQuad = static_cast<uint32_t>(out.quads.Size());
                uint32_t added = 0u;
                Vec2 bMin(1e30f, 1e30f);
                Vec2 bMax(-1e30f, -1e30f);

                const float uScale = m_committedOverrides.uniformScale;
                const uint32_t tintRgba = m_committedOverrides.tintColorRGBA;
                for (size_t pi = 0u; pi < ns.particles.Size(); ++pi) {
                    const VfxCpuParticle& p = ns.particles.Data()[pi];
                    const Vec2 worldPos =
                        (nr.space == static_cast<uint8_t>(Nef1SpaceKind::Local)) ? (m_currentAnchor + p.pos) : p.pos;
                    const Vec2 scaledSize(p.size.x * uScale, p.size.y * uScale);
                    const float halfW = scaledSize.x * 0.5f;
                    const float halfH = scaledSize.y * 0.5f;
                    const Vec2 pMin(worldPos.x - halfW, worldPos.y - halfH);
                    const Vec2 pMax(worldPos.x + halfW, worldPos.y + halfH);
                    if (!IntersectsClip(clip, pMin, pMax)) {
                        continue;
                    }
                    VfxQuadInstanceCpu q{};
                    q.birthSeq = p.birthSeq;
                    q.worldPos = worldPos;
                    q.size = scaledSize;
                    q.rotationRad = p.rotationRad;
                    q.alphaMultiplier = p.alphaMultiplier;
                    q.normalizedAge = (p.lifetimeSteps > 0u)
                                          ? static_cast<float>(static_cast<double>(m_currentStep - p.birthStep) /
                                                               static_cast<double>(p.lifetimeSteps))
                                          : 1.0f;
                    q.straightRgba = MultiplyCpuTintRGBA8(ScaleAlphaRGBA8(0xFFFFFFFFu, p.alphaMultiplier), tintRgba);
                    q.localOrder = o.localOrder;
                    if (!out.quads.TryPushBack(q)) {
                        return Result<void>::Failure(Error{ErrorCode::OutOfCapacity, StringView("VFX.Extract"),
                                                           StringView("out.quads capacity exceeded"), oIdx});
                    }
                    if (pMin.x < bMin.x) bMin.x = pMin.x;
                    if (pMin.y < bMin.y) bMin.y = pMin.y;
                    if (pMax.x > bMax.x) bMax.x = pMax.x;
                    if (pMax.y > bMax.y) bMax.y = pMax.y;
                    ++added;
                }

                if (added == 0u) {
                    view.kind = VfxOutputViewKind::Empty;
                    view.emptyReason = VfxEmptyViewReason::ViewportCulled;
                } else {
                    view.kind = VfxOutputViewKind::CpuQuad;
                    view.emptyReason = VfxEmptyViewReason::None;
                    view.firstElement = firstQuad;
                    view.elementCount = added;
                    view.boundsMin = bMin;
                    view.boundsMax = bMax;
                    view.hasBounds = true;
                }
            }
        } else {
            // Trail output (does NOT draw source particle itself; requires >= 2 trail points)
            if (o.historyRow < 0 || static_cast<size_t>(o.historyRow) >= m_plan->Histories().Size()) {
                return Result<void>::Failure(Error{ErrorCode::InvalidState, StringView("VFX.Extract"),
                                                   StringView("invalid trail historyRow"), oIdx});
            }
            const Nef1HistoryRow& hr = m_plan->Histories().Data()[static_cast<uint32_t>(o.historyRow)];
            view.trailWidth = hr.width * ns.play.scale * m_committedOverrides.uniformScale;
            view.keepTail = (hr.flags & Nef1HistoryFlag_KeepTail) != 0u;
            if (ns.trail.Size() < 2u) {
                view.kind = VfxOutputViewKind::Empty;
                view.emptyReason = ns.trail.IsEmpty()
                                       ? (m_drain.groups[nr.groupRow].latched ? VfxEmptyViewReason::InstanceDrained
                                                                              : VfxEmptyViewReason::ZeroAliveParticles)
                                       : VfxEmptyViewReason::TrailBelowTwoPoints;
            } else {
                Vec2 bMin(1e30f, 1e30f);
                Vec2 bMax(-1e30f, -1e30f);
                const float halfW = view.trailWidth * 0.5f;
                for (size_t ti = 0u; ti < ns.trail.Size(); ++ti) {
                    const Vec2 tp = ns.trail.Data()[ti].worldPos;
                    if (tp.x - halfW < bMin.x) bMin.x = tp.x - halfW;
                    if (tp.y - halfW < bMin.y) bMin.y = tp.y - halfW;
                    if (tp.x + halfW > bMax.x) bMax.x = tp.x + halfW;
                    if (tp.y + halfW > bMax.y) bMax.y = tp.y + halfW;
                }
                if (!IntersectsClip(clip, bMin, bMax)) {
                    view.kind = VfxOutputViewKind::Empty;
                    view.emptyReason = VfxEmptyViewReason::ViewportCulled;
                } else {
                    const uint32_t firstPt = static_cast<uint32_t>(out.trailPoints.Size());
                    for (size_t ti = 0u; ti < ns.trail.Size(); ++ti) {
                        if (!out.trailPoints.TryPushBack(ns.trail.Data()[ti])) {
                            return Result<void>::Failure(Error{ErrorCode::OutOfCapacity, StringView("VFX.Extract"),
                                                               StringView("out.trailPoints capacity exceeded"), oIdx});
                        }
                    }
                    view.kind = VfxOutputViewKind::CpuTrail;
                    view.emptyReason = VfxEmptyViewReason::None;
                    view.firstElement = firstPt;
                    view.elementCount = static_cast<uint32_t>(ns.trail.Size());
                    view.boundsMin = bMin;
                    view.boundsMax = bMax;
                    view.hasBounds = true;
                }
            }
        }

        if (!out.views.TryPushBack(view)) {
            return Result<void>::Failure(Error{ErrorCode::OutOfCapacity, StringView("VFX.Extract"),
                                               StringView("out.views capacity exceeded"), oIdx});
        }
    }

    return Result<void>::Success();
}

Result<void> VfxCpuEffectInstance::RecoverFromDeviceLost(const VfxInjectedCapabilities& caps,
                                                         uint64_t newDeviceEpoch) noexcept {
    if (!m_initialized || m_plan == nullptr) {
        return Result<void>::Failure(Error{ErrorCode::InvalidState, StringView("VFX.Recovery"),
                                           StringView("cannot recover: missing bound plan"), 0u});
    }
    return RecoverFromDeviceLost(*m_plan, caps, newDeviceEpoch);
}

Result<void> VfxCpuEffectInstance::RecoverFromDeviceLost(const Nef1Plan& plan, const VfxInjectedCapabilities& caps,
                                                         uint64_t newDeviceEpoch) noexcept {
    if (!m_initialized || newDeviceEpoch <= m_deviceEpoch || m_recoveryLog.IsOverflowed() ||
        m_recoveryLog.Samples().IsEmpty()) {
        return Result<void>::Failure(Error{ErrorCode::InvalidState, StringView("VFX.Recovery"),
                                           StringView("cannot recover: invalid epoch or missing recovery history"),
                                           0u});
    }
    if (!plan.IsValid() || plan.Nodes().Size() != m_nodes.Size()) {
        return Result<void>::Failure(Error{ErrorCode::IncompatibleContent, StringView("VFX.Recovery"),
                                           StringView("cannot recover: plan node topology mismatch"), 0u});
    }
    if (!m_nodes.IsEmpty()) {
        const auto checked = m_nodes[0].play.Validate(plan, m_recoveryLog.Samples()[0].position);
        if (checked.IsErr()) return checked;
    }
    const VfxPlanSelectionResult sel = SelectExecutionPlan(plan, m_requestedMode, caps);
    if (!sel.supported) {
        return Result<void>::Failure(
            Error{sel.errorCode, StringView("VFX.Recovery"), StringView("recovery plan selection failed"), 0u});
    }

    // Preserve already-dispatched completion latch so recovery NEVER double-notifies!
    const bool alreadyDispatched = m_drain.completionDispatched;
    const uint32_t priorDispatchCount = m_drain.completionDispatchCount;
    const bool priorCanceled = m_drain.canceled;
    const uint64_t targetCommittedStep = m_recoveryLog.LastCommittedStep();
    const uint64_t targetCommitSeq = m_recoveryLog.LastAcceptedCommitSeq();

    // Reset simulation pools cleanly and replay 0..targetCommittedStep silently from recorded anchor samples!
    const Span<const VfxAnchorSample> samples = m_recoveryLog.Samples();
    const Vec2 anchor0 = samples.Data()[0u].position;
    for (size_t i = 0u; i < m_nodes.Size(); ++i) {
        NodeState& ns = m_nodes.Data()[i];
        ns.particles.Clear();
        ns.writeScratch.Clear();
        ns.trail.Clear();
        ns.trailScratch.Clear();
        ns.burstFired = FixedArray<bool, kNef1MaxBurstsPerNode>{};
        ns.nextBirthSeq = 0u;
        ns.acceptedTotal = 0u;
        ns.droppedTotal = 0u;
    }
    m_currentStep = 0u;
    m_prevAnchor = anchor0;
    m_currentAnchor = anchor0;
    m_emitting = true;
    m_cascadeStats = VfxCpuCascadeStats{};
    m_drain.Initialize(m_worldKey, m_instanceId, m_playGeneration, static_cast<uint32_t>(plan.Groups().Size()));
    m_drain.completionDispatched = alreadyDispatched;
    m_drain.completionDispatchCount = priorDispatchCount;
    m_drain.canceled = priorCanceled;
    m_plan = &plan;
    m_selection = sel;

    ExecuteInitialStep0(plan, anchor0);

    for (size_t si = 1u; si < samples.Size(); ++si) {
        const VfxAnchorSample& s = samples.Data()[si];
        if (s.step > targetCommittedStep) {
            break;
        }
        ExecuteSingleSubstep(plan, m_currentAnchor, s.position, 1u, true);
    }

    m_advanceSeq = targetCommitSeq;
    m_deviceEpoch = newDeviceEpoch;
    return Result<void>::Success();
}

Span<const VfxCpuParticle> VfxCpuEffectInstance::NodeParticles(uint32_t nodeRow) const noexcept {
    if (nodeRow >= m_nodes.Size()) {
        return {};
    }
    return m_nodes.Data()[nodeRow].particles.AsSpan();
}

Span<const VfxTrailPointCpu> VfxCpuEffectInstance::NodeTrailPoints(uint32_t nodeRow) const noexcept {
    if (nodeRow >= m_nodes.Size()) {
        return {};
    }
    return m_nodes.Data()[nodeRow].trail.AsSpan();
}

VfxNodeRuntimeSnapshot VfxCpuEffectInstance::GetNodeSnapshot(uint32_t nodeRow) const noexcept {
    VfxNodeRuntimeSnapshot snap{};
    if (!m_initialized || m_plan == nullptr || nodeRow >= m_nodes.Size()) {
        return snap;
    }
    snap.emitterId = m_plan->Nodes().Data()[nodeRow].emitterId;
    snap.aliveCount = static_cast<uint32_t>(m_nodes.Data()[nodeRow].particles.Size());
    snap.acceptedTotal = m_nodes.Data()[nodeRow].acceptedTotal;
    snap.droppedTotal = m_nodes.Data()[nodeRow].droppedTotal;
    snap.trailPointCount = static_cast<uint32_t>(m_nodes.Data()[nodeRow].trail.Size());
    return snap;
}

uint64_t VfxCpuEffectInstance::ComputeStateFingerprint(uint64_t seed) const noexcept {
    uint64_t h = kFnvOffsetBasis64 ^ Mix64(seed);
    HashU64(h, m_worldKey);
    HashU64(h, m_instanceId);
    HashU32(h, m_playGeneration);
    HashU64(h, m_currentStep);
    HashF32(h, m_currentAnchor.x);
    HashF32(h, m_currentAnchor.y);
    HashU32(h, static_cast<uint32_t>(m_nodes.Size()));
    for (size_t n = 0u; n < m_nodes.Size(); ++n) {
        const NodeState& ns = m_nodes.Data()[n];
        HashU64(h, ns.nextBirthSeq);
        HashU64(h, ns.acceptedTotal);
        HashU64(h, ns.droppedTotal);
        HashU32(h, static_cast<uint32_t>(ns.particles.Size()));
        for (size_t i = 0u; i < ns.particles.Size(); ++i) {
            const VfxCpuParticle& p = ns.particles.Data()[i];
            HashU64(h, p.birthSeq);
            HashU64(h, p.birthStep);
            HashF32(h, p.pos.x);
            HashF32(h, p.pos.y);
            HashF32(h, p.vel.x);
            HashF32(h, p.vel.y);
            HashF32(h, p.rotationRad);
            HashF32(h, p.alphaMultiplier);
        }
        HashU32(h, static_cast<uint32_t>(ns.trail.Size()));
        for (size_t i = 0u; i < ns.trail.Size(); ++i) {
            const VfxTrailPointCpu& tp = ns.trail.Data()[i];
            HashF32(h, tp.worldPos.x);
            HashF32(h, tp.worldPos.y);
            HashU64(h, tp.birthStep);
        }
    }
    if (!m_committedOverrides.IsDefault() || m_overrideRevision != 0u) {
        HashU32(h, m_committedOverrides.tintColorRGBA);
        HashF32(h, m_committedOverrides.emissionRateScale);
        HashF32(h, m_committedOverrides.uniformScale);
        HashU32(h, m_committedOverrides.pendingBurstCount);
        HashU32(h, m_committedOverrides.burstNodeRow);
        if (m_committedOverrides.pendingBurstCount != 0u) {
            HashU32(h, m_committedOverrides.pendingRootBursts);
            for (const uint32_t count : m_committedOverrides.pendingBurstsByNode) {
                HashU32(h, count);
            }
        }
        HashU64(h, m_overrideRevision);
    }
    return h;
}

void VfxCpuEffectInstance::TestBoundedDeathQueueCap(uint32_t incomingDeaths, uint32_t& outStaged,
                                                    uint32_t& outDropped) noexcept {
    if (incomingDeaths <= kNef1MaxParentEventsPerStep) {
        outStaged = incomingDeaths;
        outDropped = 0u;
    } else {
        outStaged = kNef1MaxParentEventsPerStep;
        outDropped = incomingDeaths - kNef1MaxParentEventsPerStep;
    }
}

} // namespace nova::vfx
