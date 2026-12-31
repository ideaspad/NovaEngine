#include "vfx_system.hpp"

#include <float.h>
#include <math.h>
#include <utility>

namespace nova::vfx {

namespace {

inline constexpr float kTwoPi = 6.28318530717958647692f;
inline constexpr double kMaxExactFloatU64Boundary = 18446744073709551616.0; // 2^64
inline constexpr double kFloat32ExactIntLimit = 16777216.0;                 // 2^24

#if defined(NOVA_SHIPPING) && NOVA_SHIPPING
[[nodiscard]] inline Error MakeSystemError(ErrorCode code, const char*, const char*,
                                           uint32_t position = 0u) noexcept {
    return Error{code, StringView{}, StringView{}, position};
}
#else
[[nodiscard]] Error MakeSystemError(ErrorCode code, const char* source, const char* message,
                                    uint32_t position = 0u) noexcept {
    return Error{code, StringView(source), StringView(message), position};
}
#endif

[[nodiscard]] uint32_t TintParticle(uint32_t color, uint32_t tint) noexcept {
    uint32_t out = 0u;
    for (uint32_t shift = 0; shift < 32u; shift += 8u) {
        const uint32_t c = (color >> shift) & 255u;
        const uint32_t t = (tint >> shift) & 255u;
        out |= ((c * t + 127u) / 255u) << shift;
    }
    return out;
}

[[nodiscard]] float Clamp01(float v) noexcept {
    if (!(v > 0.0f)) {
        return 0.0f;
    }
    if (v > 1.0f) {
        return 1.0f;
    }
    return v;
}

[[nodiscard]] float LerpFloat(float a, float b, float t) noexcept { return a + (b - a) * t; }

[[nodiscard]] bool IsFiniteDouble(double value) noexcept { return isfinite(value) != 0; }

struct ParticleAgeStep {
    float age;
    bool expired;
#if defined(NOVA_EFFECTS_BUILD) && NOVA_EFFECTS_BUILD
    float wholeSeconds = 0.0f;
    float remainderUs = 0.0f;
#endif
};

// Preflight, death events and swap-removal must agree on exactly which slots die.
[[nodiscard]] ParticleAgeStep NextParticleAge(const ParticleBufferSoA& buffer, uint32_t row, float dt) noexcept {
    const float lifetime = buffer.lifetimes[row];
#if defined(NOVA_EFFECTS_BUILD) && NOVA_EFFECTS_BUILD
    if (buffer.HasAttr(Attr_Custom0)) {
        // Only the private Effects target reserves Custom0 for integer time.
        // Each component is below 2^24. The maximum 1 s input step needs at
        // most one carry and recovers its original microseconds by rounding.
        const Vec4 clock = buffer.custom0[row];
        float seconds = clock.x;
        float micros = clock.y + roundf(dt * 1000000.0f);
        if (micros >= 1000000.0f) {
            micros -= 1000000.0f;
            seconds += 1.0f;
        }
        const bool expired = seconds > clock.z || (seconds == clock.z && micros >= clock.w);
        float age = static_cast<float>(static_cast<double>(seconds) + static_cast<double>(micros) / 1000000.0);
        if (!expired && age >= lifetime) {
            // Keep a surviving particle on the live side of the float curve endpoint.
            age = nextafterf(lifetime, 0.0f);
        }
        return {age, expired, seconds, micros};
    }
#endif
    const float age = buffer.ages[row] + dt;
    return {age, age >= lifetime};
}

[[nodiscard]] Vec2 TransformLocalPoint2D(Vec2 local, Vec3 worldPos, float worldRot, Vec2 worldScale) noexcept {
    const float sx = local.x * worldScale.x;
    const float sy = local.y * worldScale.y;
    float s = 0.0f;
    float c = 1.0f;
    DeterministicSinCos(worldRot, s, c);
    return Vec2(worldPos.x + sx * c - sy * s, worldPos.y + sx * s + sy * c);
}

void HashU32(uint64_t& hash, uint32_t value) noexcept {
    for (uint32_t shift = 0u; shift < 32u; shift += 8u) {
        hash ^= static_cast<uint64_t>((value >> shift) & 0xFFu);
        hash *= kFnvPrime64;
    }
}

void HashU64(uint64_t& hash, uint64_t value) noexcept {
    HashU32(hash, static_cast<uint32_t>(value & 0xFFFFFFFFu));
    HashU32(hash, static_cast<uint32_t>((value >> 32u) & 0xFFFFFFFFu));
}

void HashFloat(uint64_t& hash, float value) noexcept { HashU32(hash, CanonicalFloatBits(value)); }

[[nodiscard]] uint16_t ComputeSubUvFrame(float age, float lifetime, const SubUvConfig& cfg) noexcept {
    if (cfg.frameCount <= 1u) {
        return 0u;
    }
    uint32_t frame = 0u;
    if (cfg.fps > 0.0f) {
        const double rawD = static_cast<double>(age) * static_cast<double>(cfg.fps);
        if (!IsFiniteDouble(rawD) || !(rawD > 0.0)) {
            frame = 0u;
        } else if (rawD >= 4294967295.0) {
            if (cfg.loop) {
                const double wrapped = fmod(rawD, static_cast<double>(cfg.frameCount));
                frame = (IsFiniteDouble(wrapped) && wrapped >= 0.0)
                            ? (static_cast<uint32_t>(wrapped) % cfg.frameCount)
                            : 0u;
            } else {
                frame = cfg.frameCount - 1u;
            }
        } else {
            const uint32_t index = static_cast<uint32_t>(rawD);
            frame = cfg.loop ? (index % cfg.frameCount) : (index < cfg.frameCount ? index : cfg.frameCount - 1u);
        }
    } else {
        const float norm = lifetime > 0.0f ? Clamp01(age / lifetime) : 0.0f;
        const float scaled = norm * static_cast<float>(cfg.frameCount);
        frame = static_cast<uint32_t>(scaled);
        if (frame >= cfg.frameCount) {
            frame = cfg.frameCount - 1u;
        }
    }
    return static_cast<uint16_t>(frame);
}

// O(1) due-cycle calculation for a burst entry, handling zero-interval bursts separately
// without linear iteration over large cycle counts.
[[nodiscard]] uint32_t ComputeBurstDueCycles(const BurstEntry& burst, uint32_t fired, float nextElapsed) noexcept {
    if (fired >= burst.cycles) {
        return 0u;
    }
    const uint32_t remaining = burst.cycles - fired;
    const float elapsedTol = nextElapsed + 1e-6f;
    if (burst.interval <= 0.0f) {
        return (elapsedTol >= burst.time) ? remaining : 0u;
    }

    const double firstTriggerD =
        static_cast<double>(burst.time) + static_cast<double>(fired) * static_cast<double>(burst.interval);
    const double thresholdD = static_cast<double>(nextElapsed) + 1e-6;
    const float firstTriggerF = burst.time + static_cast<float>(fired) * burst.interval;
    if (!(elapsedTol >= firstTriggerF) && !(thresholdD >= firstTriggerD)) {
        return 0u;
    }

    double span = thresholdD - firstTriggerD;
    if (span < 0.0) {
        span = 0.0;
    }
    const double rawSteps = floor(span / static_cast<double>(burst.interval));
    uint32_t due = 0u;
    if (!IsFiniteDouble(rawSteps) || rawSteps >= static_cast<double>(remaining - 1u)) {
        due = remaining;
    } else {
        due = static_cast<uint32_t>(rawSteps) + 1u;
    }

    // Align boundary with exact float32 triggerTime comparison (bounded to a few iterations).
    uint32_t guard = 0u;
    while (due < remaining && guard < 8u) {
        const float tNext = burst.time + static_cast<float>(fired + due) * burst.interval;
        if (elapsedTol >= tNext) {
            ++due;
            ++guard;
        } else {
            break;
        }
    }
    guard = 0u;
    while (due > 0u && guard < 8u) {
        const float tLast = burst.time + static_cast<float>(fired + due - 1u) * burst.interval;
        if (elapsedTol >= tLast) {
            break;
        }
        --due;
        ++guard;
    }
    return due;
}

// Computes exact rate spawn count and updated fractional accumulator without float->uint32 UB.
[[nodiscard]] bool ComputeRateSpawn(float currentAcc, float spawnRate, float dt, uint64_t& outRateSpawns,
                                    float& outNextAcc) noexcept {
    outRateSpawns = 0u;
    outNextAcc = currentAcc;
    if (spawnRate <= 0.0f) {
        return true;
    }
    const double prodD = static_cast<double>(spawnRate) * static_cast<double>(dt);
    const double accD = static_cast<double>(currentAcc) + prodD;
    if (!IsFiniteDouble(prodD) || !IsFiniteDouble(accD) || accD < 0.0 || accD >= kMaxExactFloatU64Boundary) {
        return false;
    }
    if (accD < kFloat32ExactIntLimit) {
        const float accF = currentAcc + spawnRate * dt;
        if (!IsFiniteFloat(accF) || accF < 0.0f) {
            return false;
        }
        const uint32_t count = static_cast<uint32_t>(accF);
        outRateSpawns = static_cast<uint64_t>(count);
        outNextAcc = accF - static_cast<float>(count);
        if (outNextAcc < 0.0f) {
            outNextAcc = 0.0f;
        }
        return true;
    }
    const double floored = floor(accD);
    if (!IsFiniteDouble(floored) || floored >= kMaxExactFloatU64Boundary) {
        return false;
    }
    outRateSpawns = static_cast<uint64_t>(floored);
    const double rem = accD - floored;
    outNextAcc = (rem > 0.0 && rem < 1.0) ? static_cast<float>(rem) : 0.0f;
    return true;
}

void SampleInitShape(const InitShapeConfig& shape, Pcg32& rng, Vec3& outOffset, Vec3& outRadialDir) noexcept {
    outOffset = Vec3{0.0f, 0.0f, 0.0f};
    outRadialDir = Vec3{0.0f, 0.0f, 0.0f};

    switch (shape.kind) {
        case InitShapeKind::Point:
            return;

        case InitShapeKind::Circle: {
            const float angle = rng.NextFloat01() * kTwoPi;
            const float u = rng.NextFloat01();
            const float r = sqrtf(u) * shape.radius;
            float s = 0.0f;
            float c = 1.0f;
            DeterministicSinCos(angle, s, c);
            outOffset = Vec3(c * r, s * r, 0.0f);
            outRadialDir = Vec3(c, s, 0.0f);
            return;
        }

        case InitShapeKind::Ring: {
            const float angle = rng.NextFloat01() * kTwoPi;
            const float u = rng.NextFloat01();
            const float r = LerpFloat(shape.innerRadius, shape.radius, u);
            float s = 0.0f;
            float c = 1.0f;
            DeterministicSinCos(angle, s, c);
            outOffset = Vec3(c * r, s * r, 0.0f);
            outRadialDir = Vec3(c, s, 0.0f);
            return;
        }

        case InitShapeKind::Box: {
            const float ux = rng.NextFloat01() * 2.0f - 1.0f;
            const float uy = rng.NextFloat01() * 2.0f - 1.0f;
            outOffset = Vec3(ux * shape.halfExtents.x, uy * shape.halfExtents.y, 0.0f);
            Vec2 dir(outOffset.x, outOffset.y);
            Vec2 norm;
            if (dir.TryNormalize(norm)) {
                outRadialDir = Vec3(norm.x, norm.y, 0.0f);
            }
            return;
        }
    }
}

} // namespace

Result<void> RibbonTrailBuffer::Allocate(AllocatorContext allocator, uint32_t capacity) noexcept {
    if (!allocator.IsValid() || capacity < 2u) {
        return Result<void>::Failure(
            MakeSystemError(ErrorCode::InvalidArgument, "VFX.RibbonTrail", "invalid allocator or capacity < 2", 1u));
    }
    Reset();
    points = Array<RibbonTrailPoint>(allocator);
    if (!points.Reserve(static_cast<size_t>(capacity))) {
        return Result<void>::Failure(
            MakeSystemError(ErrorCode::OutOfMemory, "VFX.RibbonTrail", "ribbon point reserve failed", 2u));
    }
    maxPoints = capacity;
    evictedPoints = 0u;
    hasLastAnchor = false;
    lastAnchor = Vec3{};
    return Result<void>::Success();
}

Result<void> RibbonTrailBuffer::CopyFrom(const RibbonTrailBuffer& src, AllocatorContext allocator) noexcept {
    if (src.maxPoints == 0u) {
        Reset();
        return Result<void>::Success();
    }
    if (maxPoints != src.maxPoints) {
        const Result<void> allocRes = Allocate(allocator, src.maxPoints);
        if (allocRes.IsErr()) {
            return allocRes;
        }
    }
    points.Clear();
    for (size_t i = 0u; i < src.points.Size(); ++i) {
        (void)points.TryPushBack(src.points.Data()[i]);
    }
    evictedPoints = src.evictedPoints;
    hasLastAnchor = src.hasLastAnchor;
    lastAnchor = src.lastAnchor;
    return Result<void>::Success();
}

void RibbonTrailBuffer::Clear() noexcept {
    points.Clear();
    evictedPoints = 0u;
    hasLastAnchor = false;
    lastAnchor = Vec3{};
}

void RibbonTrailBuffer::Reset() noexcept {
    points.Reset();
    maxPoints = 0u;
    evictedPoints = 0u;
    hasLastAnchor = false;
    lastAnchor = Vec3{};
}

uint64_t RibbonTrailBuffer::ComputeFingerprint(uint64_t seed) const noexcept {
    uint64_t hash = kFnvOffsetBasis64 ^ Mix64(seed);
    HashU32(hash, maxPoints);
    HashU32(hash, static_cast<uint32_t>(points.Size()));
    HashU64(hash, evictedPoints);
    for (size_t i = 0u; i < points.Size(); ++i) {
        const RibbonTrailPoint& pt = points.Data()[i];
        HashFloat(hash, pt.position.x);
        HashFloat(hash, pt.position.y);
        HashFloat(hash, pt.position.z);
        HashFloat(hash, pt.width);
        HashU32(hash, pt.colorRGBA);
        HashFloat(hash, pt.age);
        HashFloat(hash, pt.lifetime);
    }
    return hash;
}

Result<void> VfxSystem::Initialize(AllocatorContext allocator, const rhi::DeviceCaps& deviceCaps,
                                   uint32_t maxInstances) noexcept {
    if (!allocator.IsValid() || maxInstances == 0u) {
        return Result<void>::Failure(
            MakeSystemError(ErrorCode::InvalidArgument, "VFX.System", "invalid allocator or maxInstances==0", 1u));
    }
    // Build complete replacement buffers before touching the live world, outputs, or tick count.
    Array<EffectInstanceSlot> slots(allocator);
    if (!slots.Reserve(static_cast<size_t>(maxInstances))) {
        return Result<void>::Failure(
            MakeSystemError(ErrorCode::OutOfMemory, "VFX.System", "failed to reserve effect instance slots", 2u));
    }
    for (uint32_t i = 0u; i < maxInstances; ++i) {
        if (!slots.TryEmplaceBack()) {
            return Result<void>::Failure(
                MakeSystemError(ErrorCode::OutOfMemory, "VFX.System", "failed to initialize effect instance slot", i));
        }
    }

    Array<DeathEventRecord> pendingEvents(allocator);
    if (!pendingEvents.Reserve(kMaxPendingDeathEvents)) {
        return Result<void>::Failure(
            MakeSystemError(ErrorCode::OutOfMemory, "VFX.System", "failed to reserve pending death events", 3u));
    }

    Array<DeathSubTemplate> deathTemplates(allocator);
    if (!deathTemplates.Reserve(kMaxDeathSubEmitterTemplates)) {
        return Result<void>::Failure(
            MakeSystemError(ErrorCode::OutOfMemory, "VFX.System", "failed to reserve cascade template table", 4u));
    }

    Array<FixedStepEventKey> seenEvents(allocator);
    if (!seenEvents.Reserve(kMaxStepEventDedupEntries)) {
        return Result<void>::Failure(
            MakeSystemError(ErrorCode::OutOfMemory, "VFX.System", "failed to reserve step event dedup table", 5u));
    }

    Shutdown();
    m_slots = std::move(slots);
    m_pendingDeathEvents = std::move(pendingEvents);
    m_deathTemplates = std::move(deathTemplates);
    m_seenStepEvents = std::move(seenEvents);
    m_seenStepEventCursor = 0u;
    m_allocator = allocator;
    m_deviceCaps = deviceCaps;
    m_lastCapabilityReport = SimCapabilityReport{};
    m_emissionSuspended = false;
    m_deferCascadeConsumption = false;
    m_activeWorldKey = 1u;
    m_simulationTick = 0u;
    m_nextInstanceId = 1u;
    m_activeInstanceCount = 0u;
    m_cascadeConfig = CascadeConfig{};
    m_cascadeCounters = CascadeCounters{};
    m_lastStepCost = VfxStepCostStats{};
    for (size_t i = 0u; i < m_outputs.Size(); ++i) {
        m_outputs[i] = nullptr;
    }

    m_initialized = true;
    return Result<void>::Success();
}

void VfxSystem::Shutdown() noexcept {
    DiscardPreparedSpawn();
    for (size_t i = 0u; i < m_slots.Size(); ++i) {
        if (m_slots.Data()[i].occupied) {
            ReleaseSlot(m_slots.Data()[i]);
        }
    }
    m_slots.Reset();
    ReleaseStagedSlots();
    m_stagedSlots.Reset();
    m_stagedPendingDeathEvents.Reset();
    m_stagedTransforms.Reset();
    m_stagedEmitting.Reset();
    m_stagedOverrides.Reset();
    m_stagedBursts.Reset();
    m_pendingDeathEvents.Reset();
    m_deathTemplates.Reset();
    m_seenStepEvents.Reset();
    m_seenStepEventCursor = 0u;
    for (size_t i = 0u; i < m_outputs.Size(); ++i) {
        m_outputs[i] = nullptr;
    }
    m_emissionSuspended = false;
    m_deferCascadeConsumption = false;
    m_hasPreparedStep = false;
    m_preparedTargetTick = 0u;
    m_hasPublishedStepTick = false;
    m_lastPublishedStepTick = 0u;
    m_lastPublishedWorldKey = 0u;
    m_activeInstanceCount = 0u;
    m_simulationTick = 0u;
    m_nextInstanceId = 1u;
    m_lastStepCost = VfxStepCostStats{};
    m_initialized = false;
}

Result<void> VfxSystem::AdvanceGenerationFloor(uint32_t nextGeneration) noexcept {
    if (m_hasPreparedStep || HasPreparedSpawn()) {
        return Result<void>::Failure(
            MakeSystemError(ErrorCode::InvalidState, "VFX.System", "generation reserved by prepared step", 2u));
    }
    if (nextGeneration == 0u || m_generationExhausted || nextGeneration < m_nextGeneration) {
        return Result<void>::Failure(
            MakeSystemError(ErrorCode::InvalidArgument, "VFX.System", "invalid monotonic generation floor", 1u));
    }
    m_nextGeneration = nextGeneration;
    return Result<void>::Success();
}

Result<void> VfxSystem::RegisterOutput(IEffectOutput* output) noexcept {
    if (!m_initialized) {
        return Result<void>::Failure(
            MakeSystemError(ErrorCode::InvalidState, "VFX.System", "VfxSystem not initialized", 1u));
    }
    if (output == nullptr) {
        return Result<void>::Failure(
            MakeSystemError(ErrorCode::InvalidArgument, "VFX.System", "null IEffectOutput", 2u));
    }
    const size_t idx = static_cast<size_t>(output->Type());
    if (idx >= m_outputs.Size()) {
        return Result<void>::Failure(
            MakeSystemError(ErrorCode::InvalidArgument, "VFX.System", "invalid OutputType", 3u));
    }
    m_outputs[idx] = output;
    return Result<void>::Success();
}

void VfxSystem::UnregisterOutput(OutputType type) noexcept {
    const size_t idx = static_cast<size_t>(type);
    if (idx < m_outputs.Size()) {
        m_outputs[idx] = nullptr;
    }
}

IEffectOutput* VfxSystem::FindOutput(OutputType type) const noexcept {
    const size_t idx = static_cast<size_t>(type);
    return idx < m_outputs.Size() ? m_outputs[idx] : nullptr;
}

void VfxSystem::PurgePendingEventsForWorld(uint64_t activeWorldKey) noexcept {
    size_t writeIdx = 0u;
    for (size_t i = 0u; i < m_pendingDeathEvents.Size(); ++i) {
        const DeathEventRecord& ev = m_pendingDeathEvents.Data()[i];
        if (ev.worldKey == activeWorldKey) {
            if (writeIdx != i) {
                m_pendingDeathEvents.Data()[writeIdx] = ev;
            }
            ++writeIdx;
        } else {
            ++m_cascadeCounters.droppedStaleOrWorldSwitch;
        }
    }
    while (m_pendingDeathEvents.Size() > writeIdx) {
        m_pendingDeathEvents.PopBack();
    }
}

void VfxSystem::PurgePendingEventsForHandle(uint32_t slotIndex, uint32_t generation) noexcept {
    size_t writeIdx = 0u;
    for (size_t i = 0u; i < m_pendingDeathEvents.Size(); ++i) {
        const DeathEventRecord& ev = m_pendingDeathEvents.Data()[i];
        if (ev.slotIndex == slotIndex && ev.instanceGeneration == generation) {
            ++m_cascadeCounters.droppedStaleOrWorldSwitch;
        } else {
            if (writeIdx != i) {
                m_pendingDeathEvents.Data()[writeIdx] = ev;
            }
            ++writeIdx;
        }
    }
    while (m_pendingDeathEvents.Size() > writeIdx) {
        m_pendingDeathEvents.PopBack();
    }
}

void VfxSystem::SetActiveWorld(uint64_t worldKey, bool destroyPreviousWorldEffects) noexcept {
    if (!m_initialized || HasPreparedSpawn()) {
        return;
    }
    if (worldKey != m_activeWorldKey) {
        DiscardPreparedStep();
        ReleaseStagedSlots();
        m_stagedSlots.Reset();
        m_stagedPendingDeathEvents.Reset();
        m_hasPublishedStepTick = false;
        m_lastPublishedStepTick = 0u;
        m_lastPublishedWorldKey = worldKey;
        PurgePendingEventsForWorld(worldKey);
        ClearStepEventHistory(m_activeWorldKey);
        for (size_t i = 0u; i < m_slots.Size(); ++i) {
            EffectInstanceSlot& slot = m_slots.Data()[i];
            if (!slot.occupied) {
                continue;
            }
            if (slot.worldKey != worldKey) {
                for (size_t e = 0u; e < slot.emitters.Size(); ++e) {
                    slot.emitters.Data()[e].ribbon.Clear();
                    slot.emitters.Data()[e].buffer.ClearParticles();
                    slot.emitters.Data()[e].burstStyles.Clear();
                    slot.emitters.Data()[e].cachedBounds = EmitterBounds2D{};
                }
                if (destroyPreviousWorldEffects) {
                    ReleaseSlot(slot);
                } else {
                    slot.emitting = false;
                }
            }
        }
        m_activeWorldKey = worldKey;
    }
}

void VfxSystem::ClearAllTrails(uint64_t worldKey) noexcept {
    if (!m_initialized || HasPreparedSpawn() || m_hasPreparedStep) {
        return;
    }
    for (size_t i = 0u; i < m_slots.Size(); ++i) {
        EffectInstanceSlot& slot = m_slots.Data()[i];
        if (!slot.occupied) {
            continue;
        }
        if (worldKey != 0u && slot.worldKey != worldKey) {
            continue;
        }
        for (size_t e = 0u; e < slot.emitters.Size(); ++e) {
            EmitterRuntime& rt = slot.emitters.Data()[e];
            rt.ribbon.Clear();
            UpdateEmitterCachedBounds(rt);
        }
    }
}

void VfxSystem::ShiftOrigin(uint64_t worldKey, Vec3 delta) noexcept {
    if (!m_initialized || HasPreparedSpawn() || m_hasPreparedStep || !IsFiniteFloat(delta.x) || !IsFiniteFloat(delta.y) ||
        !IsFiniteFloat(delta.z)) {
        return;
    }
    for (size_t i = 0u; i < m_slots.Size(); ++i) {
        EffectInstanceSlot& slot = m_slots.Data()[i];
        if (!slot.occupied || slot.worldKey != worldKey) {
            continue;
        }
        slot.worldPosition += delta;
        for (size_t e = 0u; e < slot.emitters.Size(); ++e) {
            EmitterRuntime& rt = slot.emitters.Data()[e];
            if (!rt.compiled.desc.simulation.localSpace) {
                if (rt.buffer.HasAttr(Attr_Position)) {
                    for (uint32_t p = 0u; p < rt.buffer.aliveCount; ++p) {
                        rt.buffer.positions.Data()[p] += delta;
                    }
                }
                for (size_t pt = 0u; pt < rt.ribbon.points.Size(); ++pt) {
                    rt.ribbon.points.Data()[pt].position += delta;
                }
                if (rt.ribbon.hasLastAnchor) {
                    rt.ribbon.lastAnchor += delta;
                }
                if (rt.cachedBounds.hasGeometry && !rt.cachedBounds.conservative) {
                    rt.cachedBounds.minPoint.x += delta.x;
                    rt.cachedBounds.minPoint.y += delta.y;
                    rt.cachedBounds.maxPoint.x += delta.x;
                    rt.cachedBounds.maxPoint.y += delta.y;
                    if (!IsFiniteFloat(rt.cachedBounds.minPoint.x) || !IsFiniteFloat(rt.cachedBounds.minPoint.y) ||
                        !IsFiniteFloat(rt.cachedBounds.maxPoint.x) || !IsFiniteFloat(rt.cachedBounds.maxPoint.y)) {
                        rt.cachedBounds.conservative = true;
                    }
                }
            }
        }
    }
    for (size_t i = 0u; i < m_pendingDeathEvents.Size(); ++i) {
        if (m_pendingDeathEvents.Data()[i].worldKey == worldKey) {
            m_pendingDeathEvents.Data()[i].worldPosition += delta;
        }
    }
}

VfxSystem::EffectInstanceSlot* VfxSystem::ResolveSlot(EffectInstanceHandle handle) noexcept {
    if (!m_initialized || !handle.IsValid() || handle.index >= m_slots.Size()) {
        return nullptr;
    }
    EffectInstanceSlot& slot = m_slots.Data()[handle.index];
    if (!slot.occupied || slot.generation != handle.generation) {
        return nullptr;
    }
    return &slot;
}

const VfxSystem::EffectInstanceSlot* VfxSystem::ResolveSlot(EffectInstanceHandle handle) const noexcept {
    if (!m_initialized || !handle.IsValid() || handle.index >= m_slots.Size()) {
        return nullptr;
    }
    const EffectInstanceSlot& slot = m_slots.Data()[handle.index];
    if (!slot.occupied || slot.generation != handle.generation) {
        return nullptr;
    }
    return &slot;
}

void VfxSystem::ReleaseSlot(EffectInstanceSlot& slot) noexcept {
    for (size_t e = 0u; e < slot.emitters.Size(); ++e) {
        slot.emitters.Data()[e].ribbon.Reset();
        slot.emitters.Data()[e].buffer.Reset();
        slot.emitters.Data()[e].cachedBounds = EmitterBounds2D{};
    }
    slot.emitters.Reset();
    slot.occupied = false;
    slot.instanceId = 0u;
    slot.worldKey = 0u;
    slot.logicalKey = 0u;
    slot.stableOrder = 0u;
    slot.emitting = false;
    slot.cascadeDepth = 0u;
    slot.autoRetire = false;
    slot.overrides = VfxInstanceOverrides{};
    slot.overrideRevision = 0u;
    if (m_activeInstanceCount > 0u) {
        --m_activeInstanceCount;
    }
}

Result<EffectInstanceHandle> VfxSystem::SpawnCompiledSpan(Span<const CompiledEmitter> emitters, uint64_t worldKey,
                                                          Vec3 worldPosition, float worldRotation, Vec2 worldScale,
                                                          uint8_t cascadeDepth, bool autoRetire, uint64_t seedSalt,
                                                          uint64_t logicalKey, bool deferPublication) noexcept {
    if (!m_initialized) {
        return Result<EffectInstanceHandle>::Failure(
            MakeSystemError(ErrorCode::InvalidState, "VFX.System", "VfxSystem not initialized", 1u));
    }
    if (m_hasPreparedStep || HasPreparedSpawn()) {
        return Result<EffectInstanceHandle>::Failure(
            MakeSystemError(ErrorCode::InvalidState, "VFX.System", "cannot spawn during a pending transaction",
                            8u));
    }
    if (emitters.IsEmpty() || worldKey == 0u) {
        return Result<EffectInstanceHandle>::Failure(
            MakeSystemError(ErrorCode::InvalidArgument, "VFX.System", "empty emitters or zero worldKey", 2u));
    }
    if (!IsFiniteFloat(worldPosition.x) || !IsFiniteFloat(worldPosition.y) || !IsFiniteFloat(worldPosition.z) ||
        !IsFiniteFloat(worldRotation) || !IsFiniteFloat(worldScale.x) || !IsFiniteFloat(worldScale.y)) {
        return Result<EffectInstanceHandle>::Failure(
            MakeSystemError(ErrorCode::InvalidArgument, "VFX.System", "non-finite effect transform", 3u));
    }
    if (m_generationExhausted) {
        return Result<EffectInstanceHandle>::Failure(
            MakeSystemError(ErrorCode::Overflow, "VFX.System", "effect instance generation exhausted", 6u));
    }
    if (m_nextInstanceId == 0u) {
        return Result<EffectInstanceHandle>::Failure(
            MakeSystemError(ErrorCode::Overflow, "VFX.System", "effect instance id exhausted", 7u));
    }

    // Phase 1: Validate every emitter and check RHI capabilities BEFORE allocating any slot (FX-05).
    SimCapabilityReport candidateCapability{};
    for (size_t i = 0u; i < emitters.Size(); ++i) {
        if (!emitters[i].valid) {
            return Result<EffectInstanceHandle>::Failure(
                MakeSystemError(ErrorCode::InvalidArgument, "VFX.System", "uncompiled or invalid emitter",
                                static_cast<uint32_t>(i)));
        }
        const SimCapabilityReport cap = EvaluateSimCapability(m_deviceCaps, emitters[i].desc.simulation.simMode);
        candidateCapability = cap;
        if (!deferPublication) m_lastCapabilityReport = cap;
        if (!cap.supported) {
            return Result<EffectInstanceHandle>::Failure(Error{
                ErrorCode::UnsupportedPlatform, StringView("VFX.Capability"), cap.reason, static_cast<uint32_t>(i)});
        }
    }

    // Phase 2: Find a free slot.
    uint32_t freeIndex = static_cast<uint32_t>(m_slots.Size());
    for (uint32_t i = 0u; i < static_cast<uint32_t>(m_slots.Size()); ++i) {
        if (!m_slots.Data()[i].occupied) {
            freeIndex = i;
            break;
        }
    }
    if (freeIndex >= m_slots.Size()) {
        return Result<EffectInstanceHandle>::Failure(
            MakeSystemError(ErrorCode::OutOfCapacity, "VFX.System", "effect instance pool exhausted", 4u));
    }

    // Phase 3: Build emitter runtimes in a temporary Array for strong failure safety.
    Array<EmitterRuntime> built(m_allocator);
    if (!built.Reserve(emitters.Size())) {
        return Result<EffectInstanceHandle>::Failure(
            MakeSystemError(ErrorCode::OutOfMemory, "VFX.System", "failed to reserve emitter runtimes", 5u));
    }
    for (size_t i = 0u; i < emitters.Size(); ++i) {
        const CompiledEmitter& ce = emitters[i];
        const SimCapabilityReport cap = EvaluateSimCapability(m_deviceCaps, ce.desc.simulation.simMode);
        EmitterRuntime rt;
        rt.compiled = ce;
        rt.backend = cap.resolvedBackend;
        const uint64_t effectiveSeed =
            seedSalt == 0u ? ce.desc.simulation.seed : (ce.desc.simulation.seed ^ Mix64(seedSalt ^ static_cast<uint64_t>(i)));
        rt.rng.Seed(effectiveSeed, ce.desc.simulation.streamId);
        rt.spawnAccumulator = 0.0f;
        rt.elapsedTime = 0.0f;
        for (uint32_t b = 0u; b < kMaxBurstsPerEmitter; ++b) {
            rt.burstCyclesFired[b] = 0u;
        }

        const Result<void> allocBuf =
            rt.buffer.Allocate(m_allocator, ce.desc.simulation.maxParticles, ce.desc.attributeMask);
        if (allocBuf.IsErr()) {
            return Result<EffectInstanceHandle>::Failure(allocBuf.GetError());
        }
        if (ce.desc.ribbon.enabled) {
            const Result<void> allocRibbon = rt.ribbon.Allocate(m_allocator, ce.desc.ribbon.maxPoints);
            if (allocRibbon.IsErr()) {
                return Result<EffectInstanceHandle>::Failure(allocRibbon.GetError());
            }
        }
        (void)built.TryPushBack(std::move(rt));
    }

    // Phase 4: hold the candidate outside the live array. Neither identity is consumed
    // until output bindings and any surrounding world transaction have succeeded.
    EffectInstanceSlot& slot = m_spawnCandidate;
    slot.occupied = true;
    slot.generation = m_nextGeneration;
    slot.instanceId = m_nextInstanceId;
    slot.worldKey = worldKey;
    slot.logicalKey = logicalKey;
    slot.stableOrder = 0u;
    slot.worldPosition = worldPosition;
    slot.worldRotation = worldRotation;
    slot.worldScale = worldScale;
    slot.emitting = true;
    slot.cascadeDepth = cascadeDepth;
    slot.autoRetire = autoRetire;
    slot.overrides = VfxInstanceOverrides{};
    slot.overrideRevision = 0u;
    slot.emitters = std::move(built);
    m_spawnIndex = freeIndex;
    m_spawnCapability = candidateCapability;
    if (!deferPublication) return CommitPreparedSpawn();
    // Private preview, never returned through a public handle-returning operation.
    return EffectInstanceHandle{freeIndex, slot.generation};
}

Result<uint32_t> VfxSystem::PrepareSpawnEmitter(const CompiledEmitter& emitter, uint64_t worldKey,
                                               Vec3 worldPosition) noexcept {
    const auto ticket = SpawnCompiledSpan({&emitter, 1u}, worldKey, worldPosition, 0.0f, Vec2(1, 1),
                                          0u, false, 0u, 0u, true);
    if (ticket.IsErr()) return ticket.GetError();
    return ticket.Value().generation;
}

Result<uint32_t> VfxSystem::PrepareSpawnEffect(const CompiledEffectAsset& asset, uint64_t worldKey,
                                              Vec3 worldPosition) noexcept {
    if (!asset.IsValid()) {
        return MakeSystemError(ErrorCode::InvalidArgument, "VFX.System", "invalid CompiledEffectAsset", 1u);
    }
    const auto ticket = SpawnCompiledSpan(asset.Emitters(), worldKey, worldPosition, 0.0f, Vec2(1, 1),
                                          0u, false, 0u, 0u, true);
    if (ticket.IsErr()) return ticket.GetError();
    return ticket.Value().generation;
}

EffectInstanceHandle VfxSystem::CommitPreparedSpawn() noexcept {
    // A moved-from system no longer owns the slot array or the prepared emitters.
    if (!HasPreparedSpawn() || m_spawnIndex >= m_slots.Size() || m_spawnCandidate.emitters.IsEmpty()) return {};
    const EffectInstanceHandle published{m_spawnIndex, m_spawnCandidate.generation};
    m_slots[m_spawnIndex] = std::move(m_spawnCandidate);
    m_spawnCandidate = {};
    m_lastCapabilityReport = m_spawnCapability;
    if (m_nextGeneration == UINT32_MAX) {
        m_generationExhausted = true;
    } else {
        ++m_nextGeneration;
    }
    ++m_nextInstanceId;
    ++m_activeInstanceCount;
    return published;
}

void VfxSystem::DiscardPreparedSpawn() noexcept {
    m_spawnCandidate = {};
    m_spawnCapability = {};
    m_spawnIndex = 0u;
}

Result<EffectInstanceHandle> VfxSystem::ReplaceCompiledSpan(EffectInstanceHandle handle,
                                                            Span<const CompiledEmitter> emitters) noexcept {
    if (!m_initialized) {
        return Result<EffectInstanceHandle>::Failure(
            MakeSystemError(ErrorCode::InvalidState, "VFX.System", "VfxSystem not initialized", 1u));
    }
    if (m_hasPreparedStep || HasPreparedSpawn()) {
        return Result<EffectInstanceHandle>::Failure(
            MakeSystemError(ErrorCode::InvalidState, "VFX.System", "cannot replace effect while fixed step is prepared",
                            8u));
    }
    EffectInstanceSlot* slot = ResolveSlot(handle);
    if (slot == nullptr) {
        return Result<EffectInstanceHandle>::Failure(
            MakeSystemError(ErrorCode::InvalidHandle, "VFX.System", "stale or invalid EffectInstanceHandle", 1u));
    }
    if (emitters.IsEmpty()) {
        return Result<EffectInstanceHandle>::Failure(
            MakeSystemError(ErrorCode::InvalidArgument, "VFX.System", "empty replacement emitters", 2u));
    }
    if (m_generationExhausted) {
        return Result<EffectInstanceHandle>::Failure(
            MakeSystemError(ErrorCode::Overflow, "VFX.System", "effect instance generation exhausted", 6u));
    }
    if (m_nextInstanceId == 0u) {
        return Result<EffectInstanceHandle>::Failure(
            MakeSystemError(ErrorCode::Overflow, "VFX.System", "effect instance id exhausted", 7u));
    }

    // Phase 1: Pre-validate all replacement emitters before allocating.
    for (size_t i = 0u; i < emitters.Size(); ++i) {
        if (!emitters[i].valid) {
            return Result<EffectInstanceHandle>::Failure(
                MakeSystemError(ErrorCode::InvalidArgument, "VFX.System", "uncompiled or invalid replacement emitter",
                                static_cast<uint32_t>(i)));
        }
        const SimCapabilityReport cap = EvaluateSimCapability(m_deviceCaps, emitters[i].desc.simulation.simMode);
        m_lastCapabilityReport = cap;
        if (!cap.supported) {
            return Result<EffectInstanceHandle>::Failure(Error{
                ErrorCode::UnsupportedPlatform, StringView("VFX.Capability"), cap.reason, static_cast<uint32_t>(i)});
        }
    }

    // Phase 2: Build complete candidate runtimes; on any OOM the live slot stays completely untouched.
    Array<EmitterRuntime> built(m_allocator);
    if (!built.Reserve(emitters.Size())) {
        return Result<EffectInstanceHandle>::Failure(
            MakeSystemError(ErrorCode::OutOfMemory, "VFX.System", "failed to reserve replacement runtimes", 5u));
    }
    for (size_t i = 0u; i < emitters.Size(); ++i) {
        const CompiledEmitter& ce = emitters[i];
        const SimCapabilityReport cap = EvaluateSimCapability(m_deviceCaps, ce.desc.simulation.simMode);
        EmitterRuntime rt;
        rt.compiled = ce;
        rt.backend = cap.resolvedBackend;
        rt.rng.Seed(ce.desc.simulation.seed, ce.desc.simulation.streamId);
        rt.spawnAccumulator = 0.0f;
        rt.elapsedTime = 0.0f;
        for (uint32_t b = 0u; b < kMaxBurstsPerEmitter; ++b) {
            rt.burstCyclesFired[b] = 0u;
        }
        const Result<void> allocBuf =
            rt.buffer.Allocate(m_allocator, ce.desc.simulation.maxParticles, ce.desc.attributeMask);
        if (allocBuf.IsErr()) {
            return Result<EffectInstanceHandle>::Failure(allocBuf.GetError());
        }
        if (ce.desc.ribbon.enabled) {
            const Result<void> allocRibbon = rt.ribbon.Allocate(m_allocator, ce.desc.ribbon.maxPoints);
            if (allocRibbon.IsErr()) {
                return Result<EffectInstanceHandle>::Failure(allocRibbon.GetError());
            }
        }
        (void)built.TryPushBack(std::move(rt));
    }

    // Phase 3: Commit in-place with a brand new generation so the old handle cannot mutate/destroy the new instance.
    PurgePendingEventsForHandle(handle.index, handle.generation);
    slot->emitters = std::move(built);
    slot->overrides = VfxInstanceOverrides{};
    slot->overrideRevision = 0u;
    slot->generation = m_nextGeneration;
    if (m_nextGeneration == UINT32_MAX) {
        m_generationExhausted = true;
    } else {
        ++m_nextGeneration;
    }
    slot->instanceId = m_nextInstanceId++;
    return Result<EffectInstanceHandle>::Success(EffectInstanceHandle{handle.index, slot->generation});
}

Result<EffectInstanceHandle> VfxSystem::SpawnEffect(const CompiledEffectAsset& asset, uint64_t worldKey,
                                                    Vec3 worldPosition, float worldRotation, Vec2 worldScale) noexcept {
    if (!asset.IsValid()) {
        return Result<EffectInstanceHandle>::Failure(
            MakeSystemError(ErrorCode::InvalidArgument, "VFX.System", "invalid CompiledEffectAsset", 1u));
    }
    return SpawnCompiledSpan(asset.Emitters(), worldKey, worldPosition, worldRotation, worldScale);
}

Result<EffectInstanceHandle> VfxSystem::SpawnEmitter(const CompiledEmitter& emitter, uint64_t worldKey,
                                                     Vec3 worldPosition, float worldRotation, Vec2 worldScale) noexcept {
    return SpawnCompiledSpan(Span<const CompiledEmitter>(&emitter, 1u), worldKey, worldPosition, worldRotation,
                             worldScale);
}

Result<EffectInstanceHandle> VfxSystem::ReplaceEffect(EffectInstanceHandle handle,
                                                      const CompiledEffectAsset& asset) noexcept {
    if (!asset.IsValid()) {
        return Result<EffectInstanceHandle>::Failure(
            MakeSystemError(ErrorCode::InvalidArgument, "VFX.System", "invalid CompiledEffectAsset", 1u));
    }
    return ReplaceCompiledSpan(handle, asset.Emitters());
}

Result<EffectInstanceHandle> VfxSystem::ReplaceEmitter(EffectInstanceHandle handle,
                                                       const CompiledEmitter& emitter) noexcept {
    return ReplaceCompiledSpan(handle, Span<const CompiledEmitter>(&emitter, 1u));
}

bool VfxSystem::HasStepEventFired(uint64_t worldKey, uint64_t simTick, uint64_t eventKey) const noexcept {
    if (!m_initialized || worldKey == 0u || eventKey == 0u) {
        return false;
    }
    const FixedStepEventKey needle{worldKey, simTick, eventKey};
    for (size_t i = 0u; i < m_seenStepEvents.Size(); ++i) {
        if (m_seenStepEvents.Data()[i] == needle) {
            return true;
        }
    }
    return false;
}

void VfxSystem::RecordStepEventKey(uint64_t worldKey, uint64_t simTick, uint64_t eventKey) noexcept {
    const FixedStepEventKey entry{worldKey, simTick, eventKey};
    if (m_seenStepEvents.Size() < kMaxStepEventDedupEntries) {
        (void)m_seenStepEvents.TryPushBack(entry);
    } else if (m_seenStepEvents.Size() > 0u) {
        m_seenStepEvents.Data()[m_seenStepEventCursor % m_seenStepEvents.Size()] = entry;
        m_seenStepEventCursor = (m_seenStepEventCursor + 1u) % static_cast<uint32_t>(m_seenStepEvents.Size());
    }
}

void VfxSystem::ClearStepEventHistory(uint64_t worldKey) noexcept {
    if (worldKey == 0u) {
        m_seenStepEvents.Clear();
        m_seenStepEventCursor = 0u;
        return;
    }
    size_t writeIdx = 0u;
    for (size_t i = 0u; i < m_seenStepEvents.Size(); ++i) {
        if (m_seenStepEvents.Data()[i].worldKey != worldKey) {
            if (writeIdx != i) {
                m_seenStepEvents.Data()[writeIdx] = m_seenStepEvents.Data()[i];
            }
            ++writeIdx;
        }
    }
    while (m_seenStepEvents.Size() > writeIdx) {
        m_seenStepEvents.PopBack();
    }
    m_seenStepEventCursor = 0u;
}

Result<EffectInstanceHandle> VfxSystem::SpawnEffectOnceForStep(const CompiledEffectAsset& asset, uint64_t worldKey,
                                                               uint64_t simTick, uint64_t eventKey,
                                                               bool& outWasDuplicate, Vec3 worldPosition,
                                                               float worldRotation, Vec2 worldScale,
                                                               uint64_t logicalKey) noexcept {
    outWasDuplicate = false;
    if (m_hasPreparedStep || HasPreparedSpawn()) {
        return Result<EffectInstanceHandle>::Failure(
            MakeSystemError(ErrorCode::InvalidState, "VFX.System", "step events reserved by prepared step", 3u));
    }
    if (!m_initialized) {
        return Result<EffectInstanceHandle>::Failure(
            MakeSystemError(ErrorCode::InvalidState, "VFX.System", "VfxSystem not initialized", 1u));
    }
    if (!asset.IsValid() || worldKey == 0u || eventKey == 0u) {
        return Result<EffectInstanceHandle>::Failure(
            MakeSystemError(ErrorCode::InvalidArgument, "VFX.System", "invalid step event arguments", 2u));
    }
    if (HasStepEventFired(worldKey, simTick, eventKey)) {
        outWasDuplicate = true;
        ++m_cascadeCounters.deduplicatedStepEvents;
        const EffectInstanceHandle existing =
            logicalKey != 0u ? FindInstanceByLogicalKey(worldKey, logicalKey) : EffectInstanceHandle{};
        return Result<EffectInstanceHandle>::Success(existing);
    }
    Result<EffectInstanceHandle> res =
        SpawnCompiledSpan(asset.Emitters(), worldKey, worldPosition, worldRotation, worldScale, 0u, false, 0u,
                          logicalKey);
    if (res.IsOk()) {
        RecordStepEventKey(worldKey, simTick, eventKey);
    }
    return res;
}

Result<EffectInstanceHandle> VfxSystem::SpawnEmitterOnceForStep(const CompiledEmitter& emitter, uint64_t worldKey,
                                                                uint64_t simTick, uint64_t eventKey,
                                                                bool& outWasDuplicate, Vec3 worldPosition,
                                                                float worldRotation, Vec2 worldScale,
                                                                uint64_t logicalKey) noexcept {
    outWasDuplicate = false;
    if (m_hasPreparedStep || HasPreparedSpawn()) {
        return Result<EffectInstanceHandle>::Failure(
            MakeSystemError(ErrorCode::InvalidState, "VFX.System", "step events reserved by prepared step", 3u));
    }
    if (!m_initialized) {
        return Result<EffectInstanceHandle>::Failure(
            MakeSystemError(ErrorCode::InvalidState, "VFX.System", "VfxSystem not initialized", 1u));
    }
    if (worldKey == 0u || eventKey == 0u) {
        return Result<EffectInstanceHandle>::Failure(
            MakeSystemError(ErrorCode::InvalidArgument, "VFX.System", "invalid step event arguments", 2u));
    }
    if (HasStepEventFired(worldKey, simTick, eventKey)) {
        outWasDuplicate = true;
        ++m_cascadeCounters.deduplicatedStepEvents;
        const EffectInstanceHandle existing =
            logicalKey != 0u ? FindInstanceByLogicalKey(worldKey, logicalKey) : EffectInstanceHandle{};
        return Result<EffectInstanceHandle>::Success(existing);
    }
    Result<EffectInstanceHandle> res = SpawnCompiledSpan(Span<const CompiledEmitter>(&emitter, 1u), worldKey,
                                                         worldPosition, worldRotation, worldScale, 0u, false, 0u,
                                                         logicalKey);
    if (res.IsOk()) {
        RecordStepEventKey(worldKey, simTick, eventKey);
    }
    return res;
}

Result<void> VfxSystem::SetInstanceLogicalKey(EffectInstanceHandle handle, uint64_t logicalKey) noexcept {
    if (m_hasPreparedStep || HasPreparedSpawn()) {
        return Result<void>::Failure(
            MakeSystemError(ErrorCode::InvalidState, "VFX.System", "cannot change key during prepared step", 2u));
    }
    EffectInstanceSlot* slot = ResolveSlot(handle);
    if (slot == nullptr) {
        return Result<void>::Failure(
            MakeSystemError(ErrorCode::InvalidHandle, "VFX.System", "stale or invalid EffectInstanceHandle", 1u));
    }
    slot->logicalKey = logicalKey;
    return Result<void>::Success();
}

Result<void> VfxSystem::SetInstanceStableOrder(EffectInstanceHandle handle, uint64_t stableOrder) noexcept {
    if (m_hasPreparedStep || HasPreparedSpawn()) {
        return Result<void>::Failure(
            MakeSystemError(ErrorCode::InvalidState, "VFX.System", "cannot change order during prepared step", 2u));
    }
    EffectInstanceSlot* slot = ResolveSlot(handle);
    if (slot == nullptr) {
        return Result<void>::Failure(
            MakeSystemError(ErrorCode::InvalidHandle, "VFX.System", "stale or invalid EffectInstanceHandle", 1u));
    }
    slot->stableOrder = stableOrder;
    return Result<void>::Success();
}

EffectInstanceHandle VfxSystem::FindInstanceByLogicalKey(uint64_t worldKey, uint64_t logicalKey) const noexcept {
    if (!m_initialized || worldKey == 0u || logicalKey == 0u) {
        return EffectInstanceHandle{};
    }
    for (size_t i = 0u; i < m_slots.Size(); ++i) {
        const EffectInstanceSlot& slot = m_slots.Data()[i];
        if (slot.occupied && slot.worldKey == worldKey && slot.logicalKey == logicalKey) {
            return EffectInstanceHandle{static_cast<uint32_t>(i), slot.generation};
        }
    }
    return EffectInstanceHandle{};
}

uint32_t VfxSystem::ReconcileReplayInstances(uint64_t worldKey, Span<const uint64_t> activeLogicalKeys,
                                             bool clearDisappearedParticlesAndTrails) noexcept {
    if (!m_initialized || HasPreparedSpawn() || m_hasPreparedStep || worldKey == 0u) {
        return 0u;
    }
    uint32_t stoppedCount = 0u;
    for (size_t i = 0u; i < m_slots.Size(); ++i) {
        EffectInstanceSlot& slot = m_slots.Data()[i];
        if (!slot.occupied || slot.worldKey != worldKey || slot.logicalKey == 0u) {
            continue;
        }
        bool stillPresent = false;
        for (size_t k = 0u; k < activeLogicalKeys.Size(); ++k) {
            if (activeLogicalKeys[k] == slot.logicalKey) {
                stillPresent = true;
                break;
            }
        }
        if (!stillPresent) {
            slot.emitting = false;
            if (clearDisappearedParticlesAndTrails) {
                for (size_t e = 0u; e < slot.emitters.Size(); ++e) {
                    slot.emitters.Data()[e].buffer.ClearParticles();
                    slot.emitters.Data()[e].burstStyles.Clear();
                    slot.emitters.Data()[e].ribbon.Clear();
                    slot.emitters.Data()[e].cachedBounds = EmitterBounds2D{};
                }
            }
            ++stoppedCount;
        }
    }
    return stoppedCount;
}

Result<void> VfxSystem::SetCascadeConfig(const CascadeConfig& config) noexcept {
    if (config.maxDepth > kMaxCascadeDepth) {
        return Result<void>::Failure(
            MakeSystemError(ErrorCode::InvalidArgument, "VFX.Cascade", "cascade maxDepth exceeds kMaxCascadeDepth (2)",
                            1u));
    }
    m_cascadeConfig = config;
    return Result<void>::Success();
}

Result<void> VfxSystem::RegisterDeathSubEmitter(uint64_t key, const CompiledEmitter& emitter) noexcept {
    if (!m_initialized) {
        return Result<void>::Failure(
            MakeSystemError(ErrorCode::InvalidState, "VFX.Cascade", "VfxSystem not initialized", 1u));
    }
    if (key == 0u || !emitter.valid) {
        return Result<void>::Failure(
            MakeSystemError(ErrorCode::InvalidArgument, "VFX.Cascade", "invalid cascade key or emitter", 2u));
    }
    Array<CompiledEmitter> copy(m_allocator);
    if (!copy.Reserve(1u) || !copy.TryPushBack(emitter)) {
        return Result<void>::Failure(
            MakeSystemError(ErrorCode::OutOfMemory, "VFX.Cascade", "failed to store cascade emitter template", 3u));
    }
    for (size_t i = 0u; i < m_deathTemplates.Size(); ++i) {
        if (m_deathTemplates.Data()[i].key == key) {
            m_deathTemplates.Data()[i].emitters = std::move(copy);
            return Result<void>::Success();
        }
    }
    if (m_deathTemplates.Size() >= kMaxDeathSubEmitterTemplates) {
        return Result<void>::Failure(
            MakeSystemError(ErrorCode::OutOfCapacity, "VFX.Cascade", "cascade template registry full", 4u));
    }
    DeathSubTemplate tpl;
    tpl.key = key;
    tpl.emitters = std::move(copy);
    (void)m_deathTemplates.TryPushBack(std::move(tpl));
    return Result<void>::Success();
}

Result<void> VfxSystem::RegisterDeathSubEffect(uint64_t key, const CompiledEffectAsset& asset) noexcept {
    if (!m_initialized) {
        return Result<void>::Failure(
            MakeSystemError(ErrorCode::InvalidState, "VFX.Cascade", "VfxSystem not initialized", 1u));
    }
    if (key == 0u || !asset.IsValid()) {
        return Result<void>::Failure(
            MakeSystemError(ErrorCode::InvalidArgument, "VFX.Cascade", "invalid cascade key or effect asset", 2u));
    }
    const Span<const CompiledEmitter> src = asset.Emitters();
    Array<CompiledEmitter> copy(m_allocator);
    if (!copy.Reserve(src.Size())) {
        return Result<void>::Failure(
            MakeSystemError(ErrorCode::OutOfMemory, "VFX.Cascade", "failed to reserve cascade effect template", 3u));
    }
    for (size_t i = 0u; i < src.Size(); ++i) {
        (void)copy.TryPushBack(src[i]);
    }
    for (size_t i = 0u; i < m_deathTemplates.Size(); ++i) {
        if (m_deathTemplates.Data()[i].key == key) {
            m_deathTemplates.Data()[i].emitters = std::move(copy);
            return Result<void>::Success();
        }
    }
    if (m_deathTemplates.Size() >= kMaxDeathSubEmitterTemplates) {
        return Result<void>::Failure(
            MakeSystemError(ErrorCode::OutOfCapacity, "VFX.Cascade", "cascade template registry full", 4u));
    }
    DeathSubTemplate tpl;
    tpl.key = key;
    tpl.emitters = std::move(copy);
    (void)m_deathTemplates.TryPushBack(std::move(tpl));
    return Result<void>::Success();
}

void VfxSystem::UnregisterDeathSubEmitter(uint64_t key) noexcept {
    for (size_t i = 0u; i < m_deathTemplates.Size(); ++i) {
        if (m_deathTemplates.Data()[i].key == key) {
            SwapRemoveResult removed{};
            (void)m_deathTemplates.TrySwapRemove(i, removed);
            return;
        }
    }
}

void VfxSystem::ClearDeathSubEmitters() noexcept { m_deathTemplates.Clear(); }

Result<void> VfxSystem::FlushPendingDeathEvents() noexcept {
    if (m_hasPreparedStep || HasPreparedSpawn()) {
        return Result<void>::Failure(
            MakeSystemError(ErrorCode::InvalidState, "VFX.Cascade", "death events reserved by prepared step", 2u));
    }
    if (!m_initialized) {
        return Result<void>::Failure(
            MakeSystemError(ErrorCode::InvalidState, "VFX.Cascade", "VfxSystem not initialized", 1u));
    }
    ConsumePendingDeathEventsInternal();
    return Result<void>::Success();
}

Result<void> VfxSystem::SetEffectTransform(EffectInstanceHandle handle, Vec3 worldPosition, float worldRotation,
                                           Vec2 worldScale) noexcept {
    if (m_hasPreparedStep || HasPreparedSpawn()) {
        return Result<void>::Failure(
            MakeSystemError(ErrorCode::InvalidState, "VFX.System", "cannot move effect during prepared step", 3u));
    }
    EffectInstanceSlot* slot = ResolveSlot(handle);
    if (slot == nullptr) {
        return Result<void>::Failure(
            MakeSystemError(ErrorCode::InvalidHandle, "VFX.System", "stale or invalid EffectInstanceHandle", 1u));
    }
    if (!IsFiniteFloat(worldPosition.x) || !IsFiniteFloat(worldPosition.y) || !IsFiniteFloat(worldPosition.z) ||
        !IsFiniteFloat(worldRotation) || !IsFiniteFloat(worldScale.x) || !IsFiniteFloat(worldScale.y)) {
        return Result<void>::Failure(
            MakeSystemError(ErrorCode::InvalidArgument, "VFX.System", "non-finite transform", 2u));
    }
    slot->worldPosition = worldPosition;
    slot->worldRotation = worldRotation;
    slot->worldScale = worldScale;
    return Result<void>::Success();
}

Result<void> VfxSystem::ValidateInstanceOverrides(const EffectInstanceSlot& slot,
                                                  const VfxInstanceOverrides& overrides) const noexcept {
    if (!IsFiniteFloat(overrides.emissionRateScale) || overrides.emissionRateScale < 0.0f) {
        return Result<void>::Failure(
            MakeSystemError(ErrorCode::InvalidArgument, "VFX.System", "invalid emissionRateScale", 1u));
    }
    if (!IsFiniteFloat(overrides.uniformScale) || !(overrides.uniformScale > 0.0f)) {
        return Result<void>::Failure(
            MakeSystemError(ErrorCode::InvalidArgument, "VFX.System", "invalid uniformScale", 2u));
    }
    if (overrides.burstEmitterIndex != UINT32_MAX &&
        static_cast<size_t>(overrides.burstEmitterIndex) >= slot.emitters.Size()) {
        return Result<void>::Failure(
            MakeSystemError(ErrorCode::InvalidArgument, "VFX.System", "burstEmitterIndex out of range", 3u));
    }
    if (overrides.uniformScale != 1.0f) {
        for (size_t e = 0u; e < slot.emitters.Size(); ++e) {
            const EmitterDesc& d = slot.emitters.Data()[e].compiled.desc;
            if (!IsFiniteFloat(d.initialSizeMin.x * overrides.uniformScale) ||
                !IsFiniteFloat(d.initialSizeMin.y * overrides.uniformScale) ||
                !IsFiniteFloat(d.initialSizeMax.x * overrides.uniformScale) ||
                !IsFiniteFloat(d.initialSizeMax.y * overrides.uniformScale)) {
                return Result<void>::Failure(
                    MakeSystemError(ErrorCode::Overflow, "VFX.System", "uniformScale overflows initial particle size",
                                    static_cast<uint32_t>(e)));
            }
            for (uint32_t k = 0u; k < d.sizeOverLife.keyCount; ++k) {
                const Vec2 ks = d.sizeOverLife.keys[k].size;
                if (!IsFiniteFloat(ks.x * overrides.uniformScale) || !IsFiniteFloat(ks.y * overrides.uniformScale)) {
                    return Result<void>::Failure(
                        MakeSystemError(ErrorCode::Overflow, "VFX.System", "uniformScale overflows sizeOverLife curve",
                                        static_cast<uint32_t>(e)));
                }
            }
            if (d.ribbon.enabled &&
                (!IsFiniteFloat(d.ribbon.widthStart * overrides.uniformScale) ||
                 !IsFiniteFloat(d.ribbon.widthEnd * overrides.uniformScale))) {
                return Result<void>::Failure(
                    MakeSystemError(ErrorCode::Overflow, "VFX.System", "uniformScale overflows ribbon width",
                                    static_cast<uint32_t>(e)));
            }
        }
    }
    return Result<void>::Success();
}

Result<void> VfxSystem::SetEffectEmitting(EffectInstanceHandle handle, bool emitting) noexcept {
    if (m_hasPreparedStep || HasPreparedSpawn()) {
        return Result<void>::Failure(
            MakeSystemError(ErrorCode::InvalidState, "VFX.System", "cannot change emission during prepared step", 2u));
    }
    EffectInstanceSlot* slot = ResolveSlot(handle);
    if (slot == nullptr) {
        return Result<void>::Failure(
            MakeSystemError(ErrorCode::InvalidHandle, "VFX.System", "stale or invalid EffectInstanceHandle", 1u));
    }
    slot->emitting = emitting;
    return Result<void>::Success();
}

Result<void> VfxSystem::SetEffectOverrides(EffectInstanceHandle handle,
                                           const VfxInstanceOverrides& overrides) noexcept {
    if (m_hasPreparedStep || HasPreparedSpawn()) {
        return Result<void>::Failure(
            MakeSystemError(ErrorCode::InvalidState, "VFX.System", "cannot change overrides during prepared step", 2u));
    }
    EffectInstanceSlot* slot = ResolveSlot(handle);
    if (slot == nullptr) {
        return Result<void>::Failure(
            MakeSystemError(ErrorCode::InvalidHandle, "VFX.System", "stale or invalid EffectInstanceHandle", 1u));
    }
    const Result<void> valid = ValidateInstanceOverrides(*slot, overrides);
    if (valid.IsErr()) {
        return valid;
    }
    slot->overrides = overrides;
    ++slot->overrideRevision;
    return Result<void>::Success();
}

Result<void> VfxSystem::TriggerEffectBurst(EffectInstanceHandle handle, uint32_t count,
                                           uint32_t emitterIndex) noexcept {
    if (m_hasPreparedStep || HasPreparedSpawn()) {
        return Result<void>::Failure(
            MakeSystemError(ErrorCode::InvalidState, "VFX.System", "cannot trigger burst during prepared step", 2u));
    }
    EffectInstanceSlot* slot = ResolveSlot(handle);
    if (slot == nullptr) {
        return Result<void>::Failure(
            MakeSystemError(ErrorCode::InvalidHandle, "VFX.System", "stale or invalid EffectInstanceHandle", 1u));
    }
    if (count == 0u) {
        return Result<void>::Failure(
            MakeSystemError(ErrorCode::InvalidArgument, "VFX.System", "burst count must be > 0", 3u));
    }
    if (emitterIndex != UINT32_MAX && static_cast<size_t>(emitterIndex) >= slot->emitters.Size()) {
        return Result<void>::Failure(
            MakeSystemError(ErrorCode::InvalidArgument, "VFX.System", "burst emitterIndex out of range", 4u));
    }
    if (count > UINT32_MAX - slot->overrides.pendingBurstCount) {
        return Result<void>::Failure(
            MakeSystemError(ErrorCode::Overflow, "VFX.System", "pending burst count overflow", 5u));
    }
    slot->overrides.pendingBurstCount += count;
    slot->overrides.burstEmitterIndex = emitterIndex;
    ++slot->overrideRevision;
    return Result<void>::Success();
}

Result<VfxInstanceOverrides> VfxSystem::GetEffectOverrides(EffectInstanceHandle handle) const noexcept {
    const EffectInstanceSlot* slot = ResolveSlot(handle);
    if (slot == nullptr) {
        return Result<VfxInstanceOverrides>::Failure(
            MakeSystemError(ErrorCode::InvalidHandle, "VFX.System", "stale or invalid EffectInstanceHandle", 1u));
    }
    return Result<VfxInstanceOverrides>::Success(slot->overrides);
}

Result<void> VfxSystem::StopEffect(EffectInstanceHandle handle, bool clearParticlesAndTrails) noexcept {
    if (m_hasPreparedStep || HasPreparedSpawn()) {
        return Result<void>::Failure(
            MakeSystemError(ErrorCode::InvalidState, "VFX.System", "cannot stop effect during prepared step", 2u));
    }
    EffectInstanceSlot* slot = ResolveSlot(handle);
    if (slot == nullptr) {
        return Result<void>::Failure(
            MakeSystemError(ErrorCode::InvalidHandle, "VFX.System", "stale or invalid EffectInstanceHandle", 1u));
    }
    slot->emitting = false;
    if (clearParticlesAndTrails) {
        for (size_t e = 0u; e < slot->emitters.Size(); ++e) {
            slot->emitters.Data()[e].buffer.ClearParticles();
            slot->emitters.Data()[e].burstStyles.Clear();
            slot->emitters.Data()[e].ribbon.Clear();
            slot->emitters.Data()[e].cachedBounds = EmitterBounds2D{};
        }
    }
    return Result<void>::Success();
}

Result<void> VfxSystem::DestroyEffect(EffectInstanceHandle handle) noexcept {
    if (m_hasPreparedStep || HasPreparedSpawn()) {
        return Result<void>::Failure(
            MakeSystemError(ErrorCode::InvalidState, "VFX.System", "cannot destroy effect while fixed step is prepared",
                            2u));
    }
    EffectInstanceSlot* slot = ResolveSlot(handle);
    if (slot == nullptr) {
        return Result<void>::Failure(
            MakeSystemError(ErrorCode::InvalidHandle, "VFX.System", "stale or invalid EffectInstanceHandle", 1u));
    }
    PurgePendingEventsForHandle(handle.index, handle.generation);
    ReleaseSlot(*slot);
    return Result<void>::Success();
}

bool VfxSystem::IsAlive(EffectInstanceHandle handle) const noexcept { return ResolveSlot(handle) != nullptr; }

void VfxSystem::SpawnAndInitParticle(const EffectInstanceSlot& slot, EmitterRuntime& runtime) noexcept {
    ParticleBufferSoA& buf = runtime.buffer;
    uint32_t idx = 0u;
    if (!buf.TryAllocateSlot(idx)) {
        return; // Budget exhausted; droppedSpawns already incremented.
    }
    if (runtime.burstStyles.Capacity()) {
        if (idx == runtime.burstStyles.Size()) {
            (void)runtime.burstStyles.TryPushBack(BurstStyle{});
        } else {
            runtime.burstStyles[idx] = {};
        }
    }

    const EmitterDesc& d = runtime.compiled.desc;
    Pcg32& rng = runtime.rng;

    // 1. Lifetime & Age
    const float life = LerpFloat(d.lifetimeMin, d.lifetimeMax, rng.NextFloat01());
    if (buf.HasAttr(Attr_Age)) {
        buf.ages.Data()[idx] = 0.0f;
    }
    if (buf.HasAttr(Attr_Lifetime)) {
        buf.lifetimes.Data()[idx] = life;
    }

    // 2. Position (InitShape)
    Vec3 offset{};
    Vec3 radialDir{};
    SampleInitShape(d.initShape, rng, offset, radialDir);
    if (buf.HasAttr(Attr_Position)) {
        Vec3 pos = offset;
        if (!d.simulation.localSpace) {
            pos.x += slot.worldPosition.x;
            pos.y += slot.worldPosition.y;
            pos.z = slot.worldPosition.z + d.defaultZDepth;
        } else {
            pos.z = d.defaultZDepth;
        }
        buf.positions.Data()[idx] = pos;
    }

    // 3. Velocity
    if (buf.HasAttr(Attr_Velocity)) {
        const float vx = LerpFloat(d.velocityMin.x, d.velocityMax.x, rng.NextFloat01());
        const float vy = LerpFloat(d.velocityMin.y, d.velocityMax.y, rng.NextFloat01());
        const float vz = LerpFloat(d.velocityMin.z, d.velocityMax.z, rng.NextFloat01());
        const float radialSpeed = LerpFloat(d.radialSpeedMin, d.radialSpeedMax, rng.NextFloat01());
        buf.velocities.Data()[idx] = Vec3(vx + radialDir.x * radialSpeed, vy + radialDir.y * radialSpeed,
                                          vz + radialDir.z * radialSpeed);
    }

    // 4. Size
    if (buf.HasAttr(Attr_Size)) {
        const float rx = rng.NextFloat01();
        const float ry = rng.NextFloat01();
        const Vec2 baseSize(LerpFloat(d.initialSizeMin.x, d.initialSizeMax.x, rx),
                            LerpFloat(d.initialSizeMin.y, d.initialSizeMax.y, ry));
        Vec2 sz = EvaluateSizeOverLife(d.sizeOverLife, 0.0f, baseSize);
        if (slot.overrides.uniformScale != 1.0f) {
            sz = sz * slot.overrides.uniformScale;
        }
        buf.sizes.Data()[idx] = sz;
    }

    // 5. Color & AlphaOverLife blend curve
    if (buf.HasAttr(Attr_Color)) {
        uint32_t col = EvaluateColorOverLife(d.colorOverLife, 0.0f, d.initialColorRGBA);
        if (d.alphaOverLife.keyCount > 0u) {
            col = ScaleAlphaRGBA8(col, EvaluateAlphaOverLife(d.alphaOverLife, 0.0f, 1.0f));
        }
        if (slot.overrides.tintColorRGBA != 0xFFFFFFFFu) {
            col = TintParticle(col, slot.overrides.tintColorRGBA);
        }
        buf.colorsRGBA.Data()[idx] = col;
    }

    // 6. Rotation
    if (buf.HasAttr(Attr_Rotation)) {
        buf.rotations.Data()[idx] = LerpFloat(d.initialRotationMin, d.initialRotationMax, rng.NextFloat01());
    }

    // 7. SubUV
    if (buf.HasAttr(Attr_SubUV)) {
        buf.subUvFrames.Data()[idx] = 0u;
    }

    // 8. Custom0
    if (buf.HasAttr(Attr_Custom0)) {
        buf.custom0.Data()[idx] = d.initialCustom0;
    }
}

void VfxSystem::StepRibbonTrail(const EffectInstanceSlot& slot, EmitterRuntime& runtime, float dt,
                                VfxStepCostStats& stepStats) noexcept {
    const RibbonTrailConfig& cfg = runtime.compiled.desc.ribbon;
    if (!cfg.enabled || runtime.ribbon.maxPoints < 2u) {
        return;
    }
    RibbonTrailBuffer& trail = runtime.ribbon;
    stepStats.trailPointsStepped += static_cast<uint64_t>(trail.points.Size());

    // 1. Age existing points and compact expired points while keeping chronological order.
    const float trailScale = slot.overrides.uniformScale;
    const uint32_t trailTint = slot.overrides.tintColorRGBA;
    size_t writeIdx = 0u;
    for (size_t readIdx = 0u; readIdx < trail.points.Size(); ++readIdx) {
        RibbonTrailPoint pt = trail.points.Data()[readIdx];
        pt.age += dt;
        if (pt.age < pt.lifetime) {
            const float normAge = Clamp01(pt.age / pt.lifetime);
            pt.width = LerpFloat(cfg.widthStart, cfg.widthEnd, normAge) * trailScale;
            uint32_t col = LerpRGBA8(cfg.colorStartRGBA, cfg.colorEndRGBA, normAge);
            if (cfg.alphaOverLife.keyCount > 0u) {
                col = ScaleAlphaRGBA8(col, EvaluateAlphaOverLife(cfg.alphaOverLife, normAge, 1.0f));
            }
            if (trailTint != 0xFFFFFFFFu) {
                col = TintParticle(col, trailTint);
            }
            pt.colorRGBA = col;
            trail.points.Data()[writeIdx++] = pt;
        }
    }
    while (trail.points.Size() > writeIdx) {
        trail.points.PopBack();
    }

    // 2. Append new anchor point ONLY when emitting and emission is not suspended.
    if (!slot.emitting || m_emissionSuspended) {
        return;
    }
    const Vec3 anchor = runtime.compiled.desc.simulation.localSpace
                            ? Vec3(0.0f, 0.0f, cfg.zDepth)
                            : Vec3(slot.worldPosition.x, slot.worldPosition.y, slot.worldPosition.z + cfg.zDepth);
    bool shouldAppend = trail.points.IsEmpty();
    if (!shouldAppend) {
        const RibbonTrailPoint& newest = trail.points.Data()[trail.points.Size() - 1u];
        const double dx = static_cast<double>(anchor.x) - static_cast<double>(newest.position.x);
        const double dy = static_cast<double>(anchor.y) - static_cast<double>(newest.position.y);
        const double distSq = dx * dx + dy * dy;
        const double minDistSq =
            static_cast<double>(cfg.minVertexDistance) * static_cast<double>(cfg.minVertexDistance);
        shouldAppend = (distSq >= minDistSq);
    }
    if (shouldAppend) {
        if (trail.points.Size() >= trail.maxPoints) {
            for (size_t i = 1u; i < trail.points.Size(); ++i) {
                trail.points.Data()[i - 1u] = trail.points.Data()[i];
            }
            trail.points.PopBack();
            if (trail.evictedPoints < UINT64_MAX) {
                ++trail.evictedPoints;
            }
        }
        RibbonTrailPoint fresh;
        fresh.position = anchor;
        fresh.width = cfg.widthStart * trailScale;
        uint32_t freshCol = cfg.colorStartRGBA;
        if (cfg.alphaOverLife.keyCount > 0u) {
            freshCol = ScaleAlphaRGBA8(freshCol, EvaluateAlphaOverLife(cfg.alphaOverLife, 0.0f, 1.0f));
        }
        if (trailTint != 0xFFFFFFFFu) {
            freshCol = TintParticle(freshCol, trailTint);
        }
        fresh.colorRGBA = freshCol;
        fresh.age = 0.0f;
        fresh.lifetime = cfg.pointLifetime;
        (void)trail.points.TryPushBack(fresh);
        trail.hasLastAnchor = true;
        trail.lastAnchor = anchor;
    }
}

void VfxSystem::UpdateEmitterCachedBounds(EmitterRuntime& runtime) const noexcept {
    EmitterBounds2D bounds{};
    const ParticleBufferSoA& buf = runtime.buffer;
    const RibbonTrailBuffer& trail = runtime.ribbon;
    const bool hasParticles = (buf.aliveCount > 0u && buf.HasAttr(Attr_Position));
    const bool hasTrail = (runtime.compiled.desc.ribbon.enabled && trail.points.Size() >= 2u);
    if (!hasParticles && !hasTrail) {
        runtime.cachedBounds = bounds;
        return;
    }

    float minX = FLT_MAX;
    float minY = FLT_MAX;
    float maxX = -FLT_MAX;
    float maxY = -FLT_MAX;
    bool conservative = false;

    if (hasParticles) {
        const Vec3* pos = buf.positions.Data();
        const bool hasSize = buf.HasAttr(Attr_Size);
        const Vec2* sizes = hasSize ? buf.sizes.Data() : nullptr;
        const bool mayRotate = buf.HasAttr(Attr_Rotation) || runtime.compiled.desc.simulation.localSpace;
        const uint32_t count = buf.aliveCount;
        for (uint32_t i = 0u; i < count; ++i) {
            const float px = pos[i].x;
            const float py = pos[i].y;
            const float sx = hasSize ? fabsf(sizes[i].x) : 1.0f;
            const float sy = hasSize ? fabsf(sizes[i].y) : 1.0f;
            if (!IsFiniteFloat(px) || !IsFiniteFloat(py) || !IsFiniteFloat(sx) || !IsFiniteFloat(sy)) {
                conservative = true;
                break;
            }
            const float hx = mayRotate ? (0.5f * (sx + sy)) : (0.5f * sx);
            const float hy = mayRotate ? hx : (0.5f * sy);
            const float x0 = px - hx;
            const float x1 = px + hx;
            const float y0 = py - hy;
            const float y1 = py + hy;
            if (x0 < minX) minX = x0;
            if (x1 > maxX) maxX = x1;
            if (y0 < minY) minY = y0;
            if (y1 > maxY) maxY = y1;
        }
    }

    if (!conservative && hasTrail) {
        const RibbonTrailPoint* pts = trail.points.Data();
        const size_t ptCount = trail.points.Size();
        for (size_t i = 0u; i < ptCount; ++i) {
            const float px = pts[i].position.x;
            const float py = pts[i].position.y;
            const float hw = fabsf(pts[i].width) * 0.5f;
            if (!IsFiniteFloat(px) || !IsFiniteFloat(py) || !IsFiniteFloat(hw)) {
                conservative = true;
                break;
            }
            const float x0 = px - hw;
            const float x1 = px + hw;
            const float y0 = py - hw;
            const float y1 = py + hw;
            if (x0 < minX) minX = x0;
            if (x1 > maxX) maxX = x1;
            if (y0 < minY) minY = y0;
            if (y1 > maxY) maxY = y1;
        }
    }

    bounds.hasGeometry = true;
    if (conservative || !IsFiniteFloat(minX) || !IsFiniteFloat(minY) || !IsFiniteFloat(maxX) || !IsFiniteFloat(maxY) ||
        minX > maxX || minY > maxY) {
        bounds.conservative = true;
    } else {
        bounds.minPoint = Vec2(minX, minY);
        bounds.maxPoint = Vec2(maxX, maxY);
        bounds.conservative = false;
    }
    runtime.cachedBounds = bounds;
}

EmitterBounds2D VfxSystem::ComputeEmitterWorldBounds(const EffectInstanceSlot& slot,
                                                     const EmitterRuntime& runtime) const noexcept {
    const EmitterBounds2D& cached = runtime.cachedBounds;
    if (!cached.hasGeometry || cached.conservative) {
        return cached;
    }
    if (!runtime.compiled.desc.simulation.localSpace) {
        return cached;
    }
    if (!IsFiniteFloat(slot.worldPosition.x) || !IsFiniteFloat(slot.worldPosition.y) ||
        !IsFiniteFloat(slot.worldRotation) || !IsFiniteFloat(slot.worldScale.x) || !IsFiniteFloat(slot.worldScale.y)) {
        EmitterBounds2D out{};
        out.hasGeometry = true;
        out.conservative = true;
        return out;
    }

    const Vec2 corners[4] = {
        TransformLocalPoint2D(Vec2(cached.minPoint.x, cached.minPoint.y), slot.worldPosition, slot.worldRotation,
                              slot.worldScale),
        TransformLocalPoint2D(Vec2(cached.maxPoint.x, cached.minPoint.y), slot.worldPosition, slot.worldRotation,
                              slot.worldScale),
        TransformLocalPoint2D(Vec2(cached.minPoint.x, cached.maxPoint.y), slot.worldPosition, slot.worldRotation,
                              slot.worldScale),
        TransformLocalPoint2D(Vec2(cached.maxPoint.x, cached.maxPoint.y), slot.worldPosition, slot.worldRotation,
                              slot.worldScale),
    };
    float minX = corners[0].x;
    float maxX = corners[0].x;
    float minY = corners[0].y;
    float maxY = corners[0].y;
    for (uint32_t i = 0u; i < 4u; ++i) {
        if (!IsFiniteFloat(corners[i].x) || !IsFiniteFloat(corners[i].y)) {
            EmitterBounds2D out{};
            out.hasGeometry = true;
            out.conservative = true;
            return out;
        }
        if (corners[i].x < minX) minX = corners[i].x;
        if (corners[i].x > maxX) maxX = corners[i].x;
        if (corners[i].y < minY) minY = corners[i].y;
        if (corners[i].y > maxY) maxY = corners[i].y;
    }

    // Local ribbon trail half-width is applied in world units after TransformLocal2D in canvas extractors,
    // so pad defensively if local scale shrinks below 1.0.
    if (runtime.compiled.desc.ribbon.enabled && runtime.ribbon.points.Size() >= 2u) {
        const float maxW =
            runtime.compiled.desc.ribbon.widthStart > runtime.compiled.desc.ribbon.widthEnd
                ? runtime.compiled.desc.ribbon.widthStart
                : runtime.compiled.desc.ribbon.widthEnd;
        const float pad = fabsf(maxW) * 0.5f;
        if (!IsFiniteFloat(pad)) {
            EmitterBounds2D out{};
            out.hasGeometry = true;
            out.conservative = true;
            return out;
        }
        minX -= pad;
        maxX += pad;
        minY -= pad;
        maxY += pad;
    }

    EmitterBounds2D out{};
    out.hasGeometry = true;
    out.conservative =
        !IsFiniteFloat(minX) || !IsFiniteFloat(minY) || !IsFiniteFloat(maxX) || !IsFiniteFloat(maxY) ||
        minX > maxX || minY > maxY;
    if (!out.conservative) {
        out.minPoint = Vec2(minX, minY);
        out.maxPoint = Vec2(maxX, maxY);
    }
    return out;
}

Result<void> VfxSystem::ValidateStepPreconditions(uint32_t remainingSteps, float dt) const noexcept {
    for (size_t i = 0u; i < m_slots.Size(); ++i) {
        const EffectInstanceSlot& slot = m_slots.Data()[i];
        if (!slot.occupied || slot.worldKey != m_activeWorldKey) {
            continue;
        }
        if (slot.generation == 0u || slot.worldKey == 0u || !IsFiniteFloat(slot.worldPosition.x) ||
            !IsFiniteFloat(slot.worldPosition.y) || !IsFiniteFloat(slot.worldPosition.z) ||
            !IsFiniteFloat(slot.worldRotation) || !IsFiniteFloat(slot.worldScale.x) ||
            !IsFiniteFloat(slot.worldScale.y)) {
            return Result<void>::Failure(MakeSystemError(ErrorCode::InvalidState, "VFX.System",
                                                         "corrupted slot handle or non-finite transform",
                                                         static_cast<uint32_t>(i)));
        }
        for (size_t e = 0u; e < slot.emitters.Size(); ++e) {
            const EmitterRuntime& rt = slot.emitters.Data()[e];
            if (!rt.compiled.valid) {
                return Result<void>::Failure(MakeSystemError(ErrorCode::InvalidState, "VFX.System",
                                                             "invalid compiled emitter in active slot",
                                                             static_cast<uint32_t>(e)));
            }
            if (rt.backend != ResolvedSimBackend::Cpu) {
                continue;
            }
            const double endElapsed =
                static_cast<double>(rt.elapsedTime) + static_cast<double>(dt) * static_cast<double>(remainingSteps);
            const float nextElapsed = rt.elapsedTime + dt;
            if (!IsFiniteDouble(endElapsed) || endElapsed > static_cast<double>(FLT_MAX) ||
                !IsFiniteFloat(nextElapsed)) {
                return Result<void>::Failure(
                    MakeSystemError(ErrorCode::Overflow, "VFX.System", "emitter elapsedTime overflow",
                                    static_cast<uint32_t>(i)));
            }

            const EmitterDesc& d = rt.compiled.desc;
            if (!IsFiniteFloat(d.gravity.x * dt) || !IsFiniteFloat(d.gravity.y * dt) ||
                !IsFiniteFloat(d.gravity.z * dt) || (d.drag > 0.0f && !IsFiniteFloat(d.drag * dt))) {
                return Result<void>::Failure(
                    MakeSystemError(ErrorCode::Overflow, "VFX.System", "emitter gravity or drag step overflow",
                                    static_cast<uint32_t>(i)));
            }
            if (d.ribbon.enabled) {
                if (!IsFiniteFloat(d.ribbon.widthStart * slot.overrides.uniformScale) ||
                    !IsFiniteFloat(d.ribbon.widthEnd * slot.overrides.uniformScale)) {
                    return Result<void>::Failure(
                        MakeSystemError(ErrorCode::Overflow, "VFX.System", "ribbon trail width overflow",
                                        static_cast<uint32_t>(i)));
                }
                for (size_t rp = 0u; rp < rt.ribbon.points.Size(); ++rp) {
                    if (!IsFiniteFloat(rt.ribbon.points.Data()[rp].age + dt)) {
                        return Result<void>::Failure(
                            MakeSystemError(ErrorCode::Overflow, "VFX.System", "ribbon trail point age overflow",
                                            static_cast<uint32_t>(rp)));
                    }
                }
            }
            const ParticleBufferSoA& buf = rt.buffer;
            uint32_t dyingCount = 0u;
            if (buf.HasAttr(Attr_Age) && buf.HasAttr(Attr_Lifetime)) {
                for (uint32_t p = 0u; p < buf.aliveCount; ++p) {
                    const ParticleAgeStep next = NextParticleAge(buf, p, dt);
                    if (!IsFiniteFloat(next.age)) {
                        return Result<void>::Failure(
                            MakeSystemError(ErrorCode::Overflow, "VFX.System", "particle age overflow", p));
                    }
                    if (next.expired) {
                        ++dyingCount;
                    }
                }
            }
            if (static_cast<uint64_t>(dyingCount) > UINT64_MAX - buf.totalKilled) {
                return Result<void>::Failure(
                    MakeSystemError(ErrorCode::Overflow, "VFX.System", "totalKilled counter overflow",
                                    static_cast<uint32_t>(i)));
            }

            if (slot.emitting && !m_emissionSuspended) {
                const float effectiveSpawnRate =
                    slot.overrides.emissionRateScale == 1.0f ? d.spawnRate : (d.spawnRate * slot.overrides.emissionRateScale);
                if (!IsFiniteFloat(effectiveSpawnRate) || effectiveSpawnRate < 0.0f) {
                    return Result<void>::Failure(
                        MakeSystemError(ErrorCode::Overflow, "VFX.System", "scaled spawnRate overflow",
                                        static_cast<uint32_t>(i)));
                }
                uint64_t rateSpawns = 0u;
                float dummyAcc = 0.0f;
                if (!ComputeRateSpawn(rt.spawnAccumulator, effectiveSpawnRate, dt, rateSpawns, dummyAcc)) {
                    return Result<void>::Failure(
                        MakeSystemError(ErrorCode::Overflow, "VFX.System", "spawnRate conversion overflow",
                                        static_cast<uint32_t>(i)));
                }
                uint64_t requested = rateSpawns;
                for (uint32_t b = 0u; b < d.burstCount; ++b) {
                    const BurstEntry& burst = d.bursts[b];
                    const uint32_t due = ComputeBurstDueCycles(burst, rt.burstCyclesFired[b], nextElapsed);
                    if (due > 0u) {
                        const uint64_t burstTotal = static_cast<uint64_t>(due) * static_cast<uint64_t>(burst.count);
                        if (burstTotal > UINT64_MAX - requested) {
                            return Result<void>::Failure(
                                MakeSystemError(ErrorCode::Overflow, "VFX.System", "burst spawn count overflow", b));
                        }
                        requested += burstTotal;
                    }
                }
                if (slot.overrides.pendingBurstCount > 0u &&
                    (slot.overrides.burstEmitterIndex == UINT32_MAX ||
                     slot.overrides.burstEmitterIndex == static_cast<uint32_t>(e))) {
                    const uint64_t explicitBurst = static_cast<uint64_t>(slot.overrides.pendingBurstCount);
                    if (explicitBurst > UINT64_MAX - requested) {
                        return Result<void>::Failure(
                            MakeSystemError(ErrorCode::Overflow, "VFX.System", "explicit burst spawn overflow",
                                            static_cast<uint32_t>(e)));
                    }
                    requested += explicitBurst;
                }
                const uint32_t surviving = buf.aliveCount - dyingCount;
                const uint32_t available = buf.capacity > surviving ? (buf.capacity - surviving) : 0u;
                const uint32_t toInit =
                    requested < static_cast<uint64_t>(available) ? static_cast<uint32_t>(requested) : available;
                const uint64_t dropped = requested - static_cast<uint64_t>(toInit);
                if (static_cast<uint64_t>(toInit) > UINT64_MAX - buf.totalSpawned) {
                    return Result<void>::Failure(
                        MakeSystemError(ErrorCode::Overflow, "VFX.System", "totalSpawned counter overflow",
                                        static_cast<uint32_t>(i)));
                }
                if (dropped > UINT64_MAX - buf.droppedSpawns) {
                    return Result<void>::Failure(
                        MakeSystemError(ErrorCode::Overflow, "VFX.System", "droppedSpawns counter overflow",
                                        static_cast<uint32_t>(i)));
                }
            }
        }
    }
    return Result<void>::Success();
}

void VfxSystem::StageDeathEventsForStep(float dt) noexcept {
    if (m_emissionSuspended) {
        return;
    }
    const uint8_t effectiveMaxDepth =
        m_cascadeConfig.maxDepth <= kMaxCascadeDepth ? m_cascadeConfig.maxDepth : kMaxCascadeDepth;
    uint32_t stepStaged = 0u;

    for (size_t s = 0u; s < m_slots.Size(); ++s) {
        const EffectInstanceSlot& slot = m_slots.Data()[s];
        if (!slot.occupied || slot.worldKey != m_activeWorldKey) {
            continue;
        }
        for (size_t e = 0u; e < slot.emitters.Size(); ++e) {
            const EmitterRuntime& rt = slot.emitters.Data()[e];
            if (rt.backend != ResolvedSimBackend::Cpu) {
                continue;
            }
            const EmitterDesc& d = rt.compiled.desc;
            if (d.deathSubEmitterKey == 0u) {
                continue;
            }
            const ParticleBufferSoA& buf = rt.buffer;
            if (!buf.HasAttr(Attr_Age) || !buf.HasAttr(Attr_Lifetime) || !buf.HasAttr(Attr_Position)) {
                continue;
            }
            // Scan in ascending start-of-step particle index BEFORE swap-remove mutates indices.
            for (uint32_t p = 0u; p < buf.aliveCount; ++p) {
                if (!NextParticleAge(buf, p, dt).expired) {
                    continue;
                }
                if (slot.cascadeDepth >= effectiveMaxDepth) {
                    ++m_cascadeCounters.droppedDepthCap;
                    continue;
                }
                if (stepStaged >= m_cascadeConfig.maxEventsPerStep) {
                    ++m_cascadeCounters.droppedStepQuota;
                    continue;
                }
                if (m_pendingDeathEvents.Size() >= kMaxPendingDeathEvents) {
                    ++m_cascadeCounters.droppedQueueCap;
                    continue;
                }

                Vec3 worldPos = buf.positions.Data()[p];
                if (d.simulation.localSpace) {
                    const Vec2 transformed =
                        TransformLocalPoint2D(Vec2(worldPos.x, worldPos.y), slot.worldPosition, slot.worldRotation,
                                              slot.worldScale);
                    worldPos = Vec3(transformed.x, transformed.y, slot.worldPosition.z + worldPos.z);
                }

                DeathEventRecord rec{};
                rec.slotIndex = static_cast<uint32_t>(s);
                rec.instanceGeneration = slot.generation;
                rec.emitterIndex = static_cast<uint32_t>(e);
                rec.initialParticleIndex = p;
                rec.worldKey = slot.worldKey;
                rec.subEmitterKey = d.deathSubEmitterKey;
                rec.worldPosition = worldPos;
                rec.childDepth = static_cast<uint8_t>(slot.cascadeDepth + 1u);
                rec.seedSalt = ((m_simulationTick + 1u) << 32u) ^ (static_cast<uint64_t>(s) << 20u) ^
                               (static_cast<uint64_t>(e) << 16u) ^ static_cast<uint64_t>(p) ^
                               (static_cast<uint64_t>(rec.childDepth) << 56u);
                (void)m_pendingDeathEvents.TryPushBack(rec);
                ++stepStaged;
                ++m_cascadeCounters.eventsStaged;
            }
        }
    }
}

void VfxSystem::RetireExhaustedCascadeChildren() noexcept {
    for (size_t s = 0u; s < m_slots.Size(); ++s) {
        EffectInstanceSlot& slot = m_slots.Data()[s];
        if (!slot.occupied || slot.worldKey != m_activeWorldKey || !slot.autoRetire || slot.cascadeDepth == 0u) {
            continue;
        }
        bool allExhausted = !slot.emitters.IsEmpty();
        for (size_t e = 0u; e < slot.emitters.Size(); ++e) {
            const EmitterRuntime& rt = slot.emitters.Data()[e];
            const EmitterDesc& d = rt.compiled.desc;
            if (rt.buffer.aliveCount > 0u || rt.buffer.totalSpawned == 0u || d.spawnRate > 0.0f) {
                allExhausted = false;
                break;
            }
            if (d.ribbon.enabled && !rt.ribbon.points.IsEmpty()) {
                allExhausted = false;
                break;
            }
            for (uint32_t b = 0u; b < d.burstCount; ++b) {
                if (rt.burstCyclesFired[b] < d.bursts[b].cycles) {
                    allExhausted = false;
                    break;
                }
            }
            if (!allExhausted) {
                break;
            }
        }
        if (allExhausted) {
            for (size_t evIdx = 0u; evIdx < m_pendingDeathEvents.Size(); ++evIdx) {
                DeathEventRecord& ev = m_pendingDeathEvents.Data()[evIdx];
                if (ev.slotIndex == static_cast<uint32_t>(s) && ev.instanceGeneration == slot.generation) {
                    ev.parentAutoRetired = true;
                }
            }
            ReleaseSlot(slot);
            ++m_cascadeCounters.childrenRetired;
        }
    }
}

void VfxSystem::ConsumePendingDeathEventsInternal() noexcept {
    const size_t count = m_pendingDeathEvents.Size();
    if (count == 0u) {
        return;
    }
    for (size_t i = 0u; i < count; ++i) {
        const DeathEventRecord ev = m_pendingDeathEvents.Data()[i];
        if (m_emissionSuspended) {
            ++m_cascadeCounters.droppedStaleOrWorldSwitch;
            continue;
        }
        if (ev.worldKey != m_activeWorldKey) {
            ++m_cascadeCounters.droppedStaleOrWorldSwitch;
            continue;
        }
        if (ev.slotIndex >= m_slots.Size()) {
            ++m_cascadeCounters.droppedStaleOrWorldSwitch;
            continue;
        }
        const EffectInstanceSlot& parentSlot = m_slots.Data()[ev.slotIndex];
        if (!ev.parentAutoRetired &&
            (!parentSlot.occupied || parentSlot.generation != ev.instanceGeneration ||
             parentSlot.worldKey != ev.worldKey)) {
            ++m_cascadeCounters.droppedStaleOrWorldSwitch;
            continue;
        }

        const DeathSubTemplate* found = nullptr;
        for (size_t t = 0u; t < m_deathTemplates.Size(); ++t) {
            if (m_deathTemplates.Data()[t].key == ev.subEmitterKey) {
                found = &m_deathTemplates.Data()[t];
                break;
            }
        }
        if (found == nullptr || found->emitters.IsEmpty()) {
            ++m_cascadeCounters.droppedMissingTemplate;
            continue;
        }

        const Result<EffectInstanceHandle> spawned =
            SpawnCompiledSpan(found->emitters.AsSpan(), ev.worldKey, ev.worldPosition, 0.0f, Vec2(1.0f, 1.0f),
                              ev.childDepth, /*autoRetire=*/true, ev.seedSalt, /*logicalKey=*/0u);
        if (spawned.IsOk()) {
            ++m_cascadeCounters.childrenSpawned;
        } else if (spawned.Code() == ErrorCode::OutOfCapacity || spawned.Code() == ErrorCode::Overflow) {
            ++m_cascadeCounters.droppedInstancePoolCap;
        }
    }
    m_pendingDeathEvents.Clear();
}

void VfxSystem::StepEmitterCpu(EffectInstanceSlot& slot, EmitterRuntime& runtime, uint32_t emitterIndex, float dt,
                               VfxStepCostStats& stepStats) noexcept {
    const EmitterDesc& d = runtime.compiled.desc;
    ParticleBufferSoA& buf = runtime.buffer;

    ++stepStats.emittersStepped;
    stepStats.particlesStepped += static_cast<uint64_t>(buf.aliveCount);

    // Stage 1: Age existing particles & O(1) swap-remove dead slots.
    if (buf.HasAttr(Attr_Age) && buf.HasAttr(Attr_Lifetime)) {
        uint32_t i = 0u;
        while (i < buf.aliveCount) {
            const ParticleAgeStep next = NextParticleAge(buf, i, dt);
            buf.ages[i] = next.age;
#if defined(NOVA_EFFECTS_BUILD) && NOVA_EFFECTS_BUILD
            if (buf.HasAttr(Attr_Custom0)) {
                buf.custom0[i].x = next.wholeSeconds;
                buf.custom0[i].y = next.remainderUs;
            }
#endif
            if (next.expired) {
                if (!runtime.burstStyles.IsEmpty()) runtime.burstStyles[i] = runtime.burstStyles[buf.aliveCount - 1u];
                (void)buf.SwapRemove(i);
                continue;
            }
            ++i;
        }
    }

    // Stage 2: Tight SoA column update over surviving particles.
    const uint32_t count = buf.aliveCount;
    if (count > 0u) {
        if (buf.HasAttr(Attr_Velocity)) {
            Vec3* vel = buf.velocities.Data();
            const Vec3 gravStep = d.gravity * dt;
            const bool hasDrag = d.drag > 0.0f;
            const float damp = hasDrag ? (1.0f / (1.0f + d.drag * dt)) : 1.0f;
            for (uint32_t i = 0u; i < count; ++i) {
                vel[i] += gravStep;
                if (hasDrag) {
                    vel[i] *= damp;
                }
            }
            if (buf.HasAttr(Attr_Position)) {
                Vec3* pos = buf.positions.Data();
                for (uint32_t i = 0u; i < count; ++i) {
                    pos[i].x += vel[i].x * dt;
                    pos[i].y += vel[i].y * dt;
                    pos[i].z += vel[i].z * dt;
                }
            }
        }

        if (buf.HasAttr(Attr_Size) && d.sizeOverLife.keyCount > 0u && buf.HasAttr(Attr_Age) &&
            buf.HasAttr(Attr_Lifetime)) {
            Vec2* sizes = buf.sizes.Data();
            const float* ages = buf.ages.Data();
            const float* lifes = buf.lifetimes.Data();
            const float uniformScale = slot.overrides.uniformScale;
            for (uint32_t i = 0u; i < count; ++i) {
                const float norm = Clamp01(ages[i] / lifes[i]);
                Vec2 sz = EvaluateSizeOverLife(d.sizeOverLife, norm, sizes[i]);
                if (uniformScale != 1.0f) {
                    sz = sz * uniformScale;
                }
                if (!runtime.burstStyles.IsEmpty()) {
                    sz = sz * runtime.burstStyles[i].scale;
                }
                sizes[i] = sz;
            }
        }

        if (buf.HasAttr(Attr_Color) &&
            (d.colorOverLife.keyCount > 0u || d.alphaOverLife.keyCount > 0u ||
             slot.overrides.tintColorRGBA != 0xFFFFFFFFu) &&
            buf.HasAttr(Attr_Age) && buf.HasAttr(Attr_Lifetime)) {
            uint32_t* colors = buf.colorsRGBA.Data();
            const float* ages = buf.ages.Data();
            const float* lifes = buf.lifetimes.Data();
            const bool hasColorCurve = d.colorOverLife.keyCount > 0u;
            const bool hasAlphaCurve = d.alphaOverLife.keyCount > 0u;
            const uint32_t overrideTint = slot.overrides.tintColorRGBA;
            for (uint32_t i = 0u; i < count; ++i) {
                const float norm = Clamp01(ages[i] / lifes[i]);
                uint32_t col = hasColorCurve ? EvaluateColorOverLife(d.colorOverLife, norm, d.initialColorRGBA)
                                             : d.initialColorRGBA;
                if (hasAlphaCurve) {
                    col = ScaleAlphaRGBA8(col, EvaluateAlphaOverLife(d.alphaOverLife, norm, 1.0f));
                }
                if (overrideTint != 0xFFFFFFFFu) {
                    col = TintParticle(col, overrideTint);
                }
                colors[i] = runtime.burstStyles.IsEmpty() ? col : TintParticle(col, runtime.burstStyles[i].tint);
            }
        }

        if (buf.HasAttr(Attr_Rotation) && d.angularVelocity != 0.0f) {
            float* rots = buf.rotations.Data();
            const float rotStep = d.angularVelocity * dt;
            for (uint32_t i = 0u; i < count; ++i) {
                rots[i] += rotStep;
            }
        }

        if (buf.HasAttr(Attr_SubUV) && buf.HasAttr(Attr_Age) && buf.HasAttr(Attr_Lifetime)) {
            uint16_t* frames = buf.subUvFrames.Data();
            const float* ages = buf.ages.Data();
            const float* lifes = buf.lifetimes.Data();
            for (uint32_t i = 0u; i < count; ++i) {
                frames[i] = ComputeSubUvFrame(ages[i], lifes[i], d.subUv);
            }
        }
    }

    // Stage 3: Spawn -> Initialize new particles (wide counter, O(1) due-burst merging, O(1) full-pool drop).
    const float nextElapsed = runtime.elapsedTime + dt;
    if (slot.emitting && !m_emissionSuspended) {
        uint64_t requestedSpawns = 0u;
        const float effectiveSpawnRate =
            slot.overrides.emissionRateScale == 1.0f ? d.spawnRate : (d.spawnRate * slot.overrides.emissionRateScale);
        if (effectiveSpawnRate > 0.0f) {
            uint64_t rateSpawns = 0u;
            float nextAcc = runtime.spawnAccumulator;
            if (ComputeRateSpawn(runtime.spawnAccumulator, effectiveSpawnRate, dt, rateSpawns, nextAcc)) {
                runtime.spawnAccumulator = nextAcc;
                requestedSpawns += rateSpawns;
            }
        }
        for (uint32_t b = 0u; b < d.burstCount; ++b) {
            const BurstEntry& burst = d.bursts[b];
            const uint32_t dueCycles = ComputeBurstDueCycles(burst, runtime.burstCyclesFired[b], nextElapsed);
            if (dueCycles > 0u) {
                runtime.burstCyclesFired[b] += dueCycles;
                stepStats.burstCyclesMerged += static_cast<uint64_t>(dueCycles);
                requestedSpawns += static_cast<uint64_t>(dueCycles) * static_cast<uint64_t>(burst.count);
            }
        }
        if (slot.overrides.pendingBurstCount > 0u &&
            (slot.overrides.burstEmitterIndex == UINT32_MAX || slot.overrides.burstEmitterIndex == emitterIndex)) {
            requestedSpawns += static_cast<uint64_t>(slot.overrides.pendingBurstCount);
        }

        // Only initialize the remaining free capacity; add excess to droppedSpawns in O(1) while preserving RNG.
        const uint32_t available = buf.capacity > buf.aliveCount ? (buf.capacity - buf.aliveCount) : 0u;
        const uint32_t toInit =
            requestedSpawns < static_cast<uint64_t>(available) ? static_cast<uint32_t>(requestedSpawns) : available;
        const uint64_t dropped = requestedSpawns - static_cast<uint64_t>(toInit);
        for (uint32_t s = 0u; s < toInit; ++s) {
            SpawnAndInitParticle(slot, runtime);
        }
        if (dropped > 0u) {
            (void)buf.TryAddDroppedSpawns(dropped);
        }
        stepStats.spawnRequests += requestedSpawns;
        stepStats.spawnInitialized += static_cast<uint64_t>(toInit);
        stepStats.spawnDropped += dropped;
    } else {
        // Paused / muted / suspended: do not accumulate rate spawns and skip due burst triggers so resume never spikes.
        for (uint32_t b = 0u; b < d.burstCount; ++b) {
            const BurstEntry& burst = d.bursts[b];
            const uint32_t dueCycles = ComputeBurstDueCycles(burst, runtime.burstCyclesFired[b], nextElapsed);
            if (dueCycles > 0u) {
                runtime.burstCyclesFired[b] += dueCycles;
            }
        }
    }
    runtime.elapsedTime = nextElapsed;

    // Stage 4: Ribbon trail update.
    StepRibbonTrail(slot, runtime, dt, stepStats);

    // Stage 5: Update coarse 2D bounds envelope (particles + ribbon half-width).
    UpdateEmitterCachedBounds(runtime);
}

void VfxSystem::CollectActivePoolBytes(VfxStepCostStats& stats) const noexcept {
    size_t colBytes = 0u;
    size_t trailBytes = 0u;
    for (size_t i = 0u; i < m_slots.Size(); ++i) {
        const EffectInstanceSlot& slot = m_slots.Data()[i];
        if (!slot.occupied) {
            continue;
        }
        for (size_t e = 0u; e < slot.emitters.Size(); ++e) {
            const EmitterRuntime& rt = slot.emitters.Data()[e];
            colBytes += rt.buffer.AllocatedColumnBytes() + rt.burstStyles.Capacity() * sizeof(BurstStyle);
            trailBytes += rt.ribbon.points.Capacity() * sizeof(RibbonTrailPoint);
        }
    }
    stats.activeColumnBytes = colBytes;
    stats.activeTrailBytes = trailBytes;
}

Result<void> VfxSystem::StepFixed(uint32_t simSteps, float fixedDt) noexcept {
    if (!m_initialized) {
        return Result<void>::Failure(
            MakeSystemError(ErrorCode::InvalidState, "VFX.System", "VfxSystem not initialized", 1u));
    }
    if (m_hasPreparedStep || HasPreparedSpawn()) {
        return Result<void>::Failure(
            MakeSystemError(ErrorCode::InvalidState, "VFX.System", "cannot call StepFixed while a prepared step is pending",
                            4u));
    }
    if (!IsFiniteFloat(fixedDt) || !(fixedDt > 0.0f)) {
        return Result<void>::Failure(
            MakeSystemError(ErrorCode::InvalidArgument, "VFX.System", "fixedDt must be finite and > 0", 2u));
    }
    // Consecutive zero-step frames are a strict no-op (FX-03).
    if (simSteps == 0u) {
        m_lastStepCost = VfxStepCostStats{};
        CollectActivePoolBytes(m_lastStepCost);
        return Result<void>::Success();
    }
    if (static_cast<uint64_t>(simSteps) > UINT64_MAX - m_simulationTick) {
        return Result<void>::Failure(
            MakeSystemError(ErrorCode::Overflow, "VFX.System", "simulationTick counter overflow", 3u));
    }

    VfxStepCostStats stepStats{};
    for (uint32_t step = 0u; step < simSteps; ++step) {
        const Result<void> preCheck = ValidateStepPreconditions(simSteps - step, fixedDt);
        if (preCheck.IsErr()) {
            return preCheck;
        }

        // 1. Stage death events in canonical (slot, emitter, start-of-step particle index) order before swap-remove.
        StageDeathEventsForStep(fixedDt);

        // 2. Main CPU simulation over currently active slots (newly spawned cascade children wait for next step).
        const size_t slotCount = m_slots.Size();
        stepStats.slotsScanned += static_cast<uint32_t>(slotCount);
        for (size_t i = 0u; i < slotCount; ++i) {
            EffectInstanceSlot& slot = m_slots.Data()[i];
            if (!slot.occupied || slot.worldKey != m_activeWorldKey) {
                continue;
            }
            for (size_t e = 0u; e < slot.emitters.Size(); ++e) {
                EmitterRuntime& rt = slot.emitters.Data()[e];
                if (rt.backend == ResolvedSimBackend::Cpu) {
                    StepEmitterCpu(slot, rt, static_cast<uint32_t>(e), fixedDt, stepStats);
                }
            }
            slot.overrides.pendingBurstCount = 0u;
        }

        // 3. Reclaim exhausted auto-retiring cascade children, then consume staged death events in FIFO order.
        RetireExhaustedCascadeChildren();
        if (!m_deferCascadeConsumption) {
            ConsumePendingDeathEventsInternal();
        }

        ++m_simulationTick;
    }

    CollectActivePoolBytes(stepStats);
    m_lastStepCost = stepStats;
    return Result<void>::Success();
}

void VfxSystem::ReleaseStagedSlots() noexcept {
    for (size_t i = 0u; i < m_stagedSlots.Size(); ++i) {
        EffectInstanceSlot& slot = m_stagedSlots.Data()[i];
        for (size_t e = 0u; e < slot.emitters.Size(); ++e) {
            slot.emitters.Data()[e].ribbon.Reset();
            slot.emitters.Data()[e].buffer.Reset();
            slot.emitters.Data()[e].cachedBounds = EmitterBounds2D{};
        }
        slot.emitters.Reset();
        slot.occupied = false;
        slot.generation = 0u;
        slot.instanceId = 0u;
        slot.worldKey = 0u;
        slot.logicalKey = 0u;
        slot.stableOrder = 0u;
        slot.emitting = false;
        slot.cascadeDepth = 0u;
        slot.autoRetire = false;
        slot.overrides = VfxInstanceOverrides{};
        slot.overrideRevision = 0u;
    }
}

void VfxSystem::SwapLiveAndStaged() noexcept {
    std::swap(m_slots, m_stagedSlots);
    std::swap(m_pendingDeathEvents, m_stagedPendingDeathEvents);
    std::swap(m_nextGeneration, m_stagedNextGeneration);
    std::swap(m_generationExhausted, m_stagedGenerationExhausted);
    std::swap(m_nextInstanceId, m_stagedNextInstanceId);
    std::swap(m_activeInstanceCount, m_stagedActiveInstanceCount);
    std::swap(m_simulationTick, m_stagedSimulationTick);
    std::swap(m_cascadeCounters, m_stagedCascadeCounters);
    std::swap(m_lastCapabilityReport, m_stagedCapabilityReport);
    std::swap(m_lastStepCost, m_stagedStepCost);
}

Result<void> VfxSystem::CloneLiveToStaged() noexcept {
    const size_t slotCount = m_slots.Size();
    if (m_stagedSlots.Size() != slotCount) {
        ReleaseStagedSlots();
        m_stagedSlots = Array<EffectInstanceSlot>(m_allocator);
        if (!m_stagedSlots.Reserve(slotCount)) {
            return Result<void>::Failure(
                MakeSystemError(ErrorCode::OutOfMemory, "VFX.System", "failed to reserve staged slots", 10u));
        }
        for (size_t i = 0u; i < slotCount; ++i) {
            if (!m_stagedSlots.TryEmplaceBack()) {
                ReleaseStagedSlots();
                m_stagedSlots.Reset();
                return Result<void>::Failure(
                    MakeSystemError(ErrorCode::OutOfMemory, "VFX.System", "failed to init staged slot", 11u));
            }
        }
    }

    if (m_stagedPendingDeathEvents.Capacity() < kMaxPendingDeathEvents) {
        m_stagedPendingDeathEvents = Array<DeathEventRecord>(m_allocator);
        if (!m_stagedPendingDeathEvents.Reserve(kMaxPendingDeathEvents)) {
            return Result<void>::Failure(
                MakeSystemError(ErrorCode::OutOfMemory, "VFX.System", "failed to reserve staged death events", 12u));
        }
    }
    m_stagedPendingDeathEvents.Clear();
    for (size_t i = 0u; i < m_pendingDeathEvents.Size(); ++i) {
        (void)m_stagedPendingDeathEvents.TryPushBack(m_pendingDeathEvents.Data()[i]);
    }

    for (size_t i = 0u; i < slotCount; ++i) {
        const EffectInstanceSlot& src = m_slots.Data()[i];
        EffectInstanceSlot& dst = m_stagedSlots.Data()[i];
        dst.occupied = src.occupied;
        dst.generation = src.generation;
        dst.instanceId = src.instanceId;
        dst.worldKey = src.worldKey;
        dst.logicalKey = src.logicalKey;
        dst.stableOrder = src.stableOrder;
        dst.worldPosition = src.worldPosition;
        dst.worldRotation = src.worldRotation;
        dst.worldScale = src.worldScale;
        dst.emitting = src.emitting;
        dst.cascadeDepth = src.cascadeDepth;
        dst.autoRetire = src.autoRetire;
        dst.overrides = src.overrides;
        dst.overrideRevision = src.overrideRevision;

        if (!src.occupied) {
            if (!dst.emitters.IsEmpty()) {
                for (size_t e = 0u; e < dst.emitters.Size(); ++e) {
                    dst.emitters.Data()[e].ribbon.Reset();
                    dst.emitters.Data()[e].buffer.Reset();
                    dst.emitters.Data()[e].cachedBounds = EmitterBounds2D{};
                }
                dst.emitters.Reset();
            }
            continue;
        }

        const size_t emCount = src.emitters.Size();
        if (dst.emitters.Size() != emCount) {
            for (size_t e = 0u; e < dst.emitters.Size(); ++e) {
                dst.emitters.Data()[e].ribbon.Reset();
                dst.emitters.Data()[e].buffer.Reset();
            }
            dst.emitters = Array<EmitterRuntime>(m_allocator);
            if (!dst.emitters.Reserve(emCount)) {
                return Result<void>::Failure(
                    MakeSystemError(ErrorCode::OutOfMemory, "VFX.System", "failed to reserve staged emitters", 13u));
            }
            for (size_t e = 0u; e < emCount; ++e) {
                if (!dst.emitters.TryEmplaceBack()) {
                    return Result<void>::Failure(
                        MakeSystemError(ErrorCode::OutOfMemory, "VFX.System", "failed to init staged emitter", 14u));
                }
            }
        }

        for (size_t e = 0u; e < emCount; ++e) {
            const EmitterRuntime& srcRt = src.emitters.Data()[e];
            EmitterRuntime& dstRt = dst.emitters.Data()[e];
            dstRt.compiled = srcRt.compiled;
            dstRt.backend = srcRt.backend;
            dstRt.rng = srcRt.rng;
            dstRt.spawnAccumulator = srcRt.spawnAccumulator;
            dstRt.elapsedTime = srcRt.elapsedTime;
            dstRt.burstCyclesFired = srcRt.burstCyclesFired;
            dstRt.cachedBounds = srcRt.cachedBounds;

            const Result<void> copyBuf = dstRt.buffer.CopyFrom(srcRt.buffer, m_allocator);
            if (copyBuf.IsErr()) {
                return copyBuf;
            }
            if (srcRt.burstStyles.Capacity() == 0u) {
                dstRt.burstStyles.Reset();
            } else {
                if (dstRt.burstStyles.Capacity() == 0u) dstRt.burstStyles = Array<BurstStyle>(m_allocator);
                if (!dstRt.burstStyles.Reserve(srcRt.buffer.capacity)) {
                    return MakeSystemError(ErrorCode::OutOfMemory, "VFX.System", "burst style staging", 14u);
                }
                dstRt.burstStyles.Clear();
                for (uint32_t p = 0; p < srcRt.buffer.aliveCount; ++p) {
                    (void)dstRt.burstStyles.TryPushBack(srcRt.burstStyles[p]);
                }
            }
            const Result<void> copyRib = dstRt.ribbon.CopyFrom(srcRt.ribbon, m_allocator);
            if (copyRib.IsErr()) {
                return copyRib;
            }
        }
    }

    m_stagedNextGeneration = m_nextGeneration;
    m_stagedGenerationExhausted = m_generationExhausted;
    m_stagedNextInstanceId = m_nextInstanceId;
    m_stagedActiveInstanceCount = m_activeInstanceCount;
    m_stagedSimulationTick = m_simulationTick;
    m_stagedCascadeCounters = m_cascadeCounters;
    m_stagedCapabilityReport = m_lastCapabilityReport;
    m_stagedStepCost = m_lastStepCost;
    return Result<void>::Success();
}

Result<void> VfxSystem::StageEffectTransform(EffectInstanceHandle handle, Vec3 worldPosition, float worldRotation,
                                             Vec2 worldScale) noexcept {
    if (!m_initialized) {
        return Result<void>::Failure(
            MakeSystemError(ErrorCode::InvalidState, "VFX.System", "VfxSystem not initialized", 1u));
    }
    if (m_hasPreparedStep || HasPreparedSpawn()) {
        return Result<void>::Failure(
            MakeSystemError(ErrorCode::InvalidState, "VFX.System", "cannot stage transform after PrepareFixedStep", 2u));
    }
    if (ResolveSlot(handle) == nullptr) {
        return Result<void>::Failure(
            MakeSystemError(ErrorCode::InvalidHandle, "VFX.System", "stale or invalid EffectInstanceHandle", 3u));
    }
    if (!IsFiniteFloat(worldPosition.x) || !IsFiniteFloat(worldPosition.y) || !IsFiniteFloat(worldPosition.z) ||
        !IsFiniteFloat(worldRotation) || !IsFiniteFloat(worldScale.x) || !IsFiniteFloat(worldScale.y)) {
        return Result<void>::Failure(
            MakeSystemError(ErrorCode::InvalidArgument, "VFX.System", "non-finite staged transform", 4u));
    }
    for (size_t i = 0u; i < m_stagedTransforms.Size(); ++i) {
        if (m_stagedTransforms.Data()[i].handle == handle) {
            m_stagedTransforms.Data()[i] = StagedTransformCmd{handle, worldPosition, worldRotation, worldScale};
            return Result<void>::Success();
        }
    }
    if (m_stagedTransforms.Capacity() == 0u) {
        m_stagedTransforms = Array<StagedTransformCmd>(m_allocator);
        if (!m_stagedTransforms.Reserve(m_slots.Size())) {
            return Result<void>::Failure(
                MakeSystemError(ErrorCode::OutOfMemory, "VFX.System", "failed to reserve staged transforms", 5u));
        }
    }
    if (m_stagedTransforms.Size() >= m_stagedTransforms.Capacity()) {
        return Result<void>::Failure(
            MakeSystemError(ErrorCode::OutOfCapacity, "VFX.System", "staged transform queue full", 6u));
    }
    (void)m_stagedTransforms.TryPushBack(StagedTransformCmd{handle, worldPosition, worldRotation, worldScale});
    return Result<void>::Success();
}

Result<void> VfxSystem::StageEffectEmitting(EffectInstanceHandle handle, bool emitting) noexcept {
    if (!m_initialized) {
        return Result<void>::Failure(
            MakeSystemError(ErrorCode::InvalidState, "VFX.System", "VfxSystem not initialized", 1u));
    }
    if (m_hasPreparedStep || HasPreparedSpawn()) {
        return Result<void>::Failure(
            MakeSystemError(ErrorCode::InvalidState, "VFX.System", "cannot stage emitting after PrepareFixedStep", 2u));
    }
    if (ResolveSlot(handle) == nullptr) {
        return Result<void>::Failure(
            MakeSystemError(ErrorCode::InvalidHandle, "VFX.System", "stale or invalid EffectInstanceHandle", 3u));
    }
    for (size_t i = 0u; i < m_stagedEmitting.Size(); ++i) {
        if (m_stagedEmitting.Data()[i].handle == handle) {
            m_stagedEmitting.Data()[i].emitting = emitting;
            return Result<void>::Success();
        }
    }
    if (m_stagedEmitting.Capacity() == 0u) {
        m_stagedEmitting = Array<StagedEmittingCmd>(m_allocator);
        if (!m_stagedEmitting.Reserve(m_slots.Size())) {
            return Result<void>::Failure(
                MakeSystemError(ErrorCode::OutOfMemory, "VFX.System", "failed to reserve staged emitting flags", 5u));
        }
    }
    if (m_stagedEmitting.Size() >= m_stagedEmitting.Capacity()) {
        return Result<void>::Failure(
            MakeSystemError(ErrorCode::OutOfCapacity, "VFX.System", "staged emitting queue full", 6u));
    }
    (void)m_stagedEmitting.TryPushBack(StagedEmittingCmd{handle, emitting});
    return Result<void>::Success();
}

Result<void> VfxSystem::StageEffectOverrides(EffectInstanceHandle handle,
                                             const VfxInstanceOverrides& overrides) noexcept {
    if (!m_initialized) {
        return Result<void>::Failure(
            MakeSystemError(ErrorCode::InvalidState, "VFX.System", "VfxSystem not initialized", 1u));
    }
    if (m_hasPreparedStep || HasPreparedSpawn()) {
        return Result<void>::Failure(
            MakeSystemError(ErrorCode::InvalidState, "VFX.System", "cannot stage overrides after PrepareFixedStep", 2u));
    }
    const EffectInstanceSlot* slot = ResolveSlot(handle);
    if (slot == nullptr) {
        return Result<void>::Failure(
            MakeSystemError(ErrorCode::InvalidHandle, "VFX.System", "stale or invalid EffectInstanceHandle", 3u));
    }
    const Result<void> valid = ValidateInstanceOverrides(*slot, overrides);
    if (valid.IsErr()) {
        return valid;
    }
    for (size_t i = 0u; i < m_stagedOverrides.Size(); ++i) {
        if (m_stagedOverrides.Data()[i].handle == handle) {
            m_stagedOverrides.Data()[i].overrides = overrides;
            return Result<void>::Success();
        }
    }
    if (m_stagedOverrides.Capacity() == 0u) {
        m_stagedOverrides = Array<StagedOverrideCmd>(m_allocator);
        if (!m_stagedOverrides.Reserve(m_slots.Size())) {
            return Result<void>::Failure(
                MakeSystemError(ErrorCode::OutOfMemory, "VFX.System", "failed to reserve staged overrides", 5u));
        }
    }
    if (m_stagedOverrides.Size() >= m_stagedOverrides.Capacity()) {
        return Result<void>::Failure(
            MakeSystemError(ErrorCode::OutOfCapacity, "VFX.System", "staged override queue full", 6u));
    }
    (void)m_stagedOverrides.TryPushBack(StagedOverrideCmd{handle, overrides});
    return Result<void>::Success();
}

Result<void> VfxSystem::StageEffectBurst(EffectInstanceHandle handle, uint32_t count,
                                         uint32_t emitterIndex) noexcept {
    if (!m_initialized) {
        return Result<void>::Failure(
            MakeSystemError(ErrorCode::InvalidState, "VFX.System", "VfxSystem not initialized", 1u));
    }
    if (m_hasPreparedStep || HasPreparedSpawn()) {
        return Result<void>::Failure(
            MakeSystemError(ErrorCode::InvalidState, "VFX.System", "cannot stage burst after PrepareFixedStep", 2u));
    }
    const EffectInstanceSlot* slot = ResolveSlot(handle);
    if (slot == nullptr) {
        return Result<void>::Failure(
            MakeSystemError(ErrorCode::InvalidHandle, "VFX.System", "stale or invalid EffectInstanceHandle", 3u));
    }
    if (count == 0u) {
        return Result<void>::Failure(
            MakeSystemError(ErrorCode::InvalidArgument, "VFX.System", "staged burst count must be > 0", 4u));
    }
    if (emitterIndex != UINT32_MAX && static_cast<size_t>(emitterIndex) >= slot->emitters.Size()) {
        return Result<void>::Failure(
            MakeSystemError(ErrorCode::InvalidArgument, "VFX.System", "staged burst emitterIndex out of range", 5u));
    }
    for (size_t i = 0u; i < m_stagedBursts.Size(); ++i) {
        if (m_stagedBursts.Data()[i].handle == handle && m_stagedBursts.Data()[i].emitterIndex == emitterIndex) {
            if (count > UINT32_MAX - m_stagedBursts.Data()[i].count) {
                return Result<void>::Failure(
                    MakeSystemError(ErrorCode::Overflow, "VFX.System", "staged burst count overflow", 6u));
            }
            m_stagedBursts.Data()[i].count += count;
            return Result<void>::Success();
        }
    }
    if (m_stagedBursts.Capacity() == 0u) {
        m_stagedBursts = Array<StagedBurstCmd>(m_allocator);
        if (!m_stagedBursts.Reserve(m_slots.Size())) {
            return Result<void>::Failure(
                MakeSystemError(ErrorCode::OutOfMemory, "VFX.System", "failed to reserve staged bursts", 7u));
        }
    }
    if (m_stagedBursts.Size() >= m_stagedBursts.Capacity()) {
        return Result<void>::Failure(
            MakeSystemError(ErrorCode::OutOfCapacity, "VFX.System", "staged burst queue full", 8u));
    }
    (void)m_stagedBursts.TryPushBack(StagedBurstCmd{handle, count, emitterIndex});
    return Result<void>::Success();
}

Result<void> VfxSystem::PrepareFixedStep(uint64_t targetTick, float fixedDt) noexcept {
    return PrepareFixedStepWithBursts(targetTick, fixedDt, {});
}

Result<void> VfxSystem::ApplyFixedStepBurst(const FixedStepBurst& burst) noexcept {
    EffectInstanceSlot* slot = ResolveSlot(burst.target);
    if (!slot || slot->worldKey != m_activeWorldKey || !slot->emitting || m_emissionSuspended) {
        return MakeSystemError(ErrorCode::InvalidState, "VFX.System", "burst target inactive");
    }
    if (!burst.count || !IsFiniteFloat(burst.position.x) || !IsFiniteFloat(burst.position.y) ||
        !IsFiniteFloat(burst.direction.x) || !IsFiniteFloat(burst.direction.y) ||
        !IsFiniteFloat(burst.scale) || burst.scale <= 0.0f) {
        return MakeSystemError(ErrorCode::InvalidArgument, "VFX.System", "invalid burst parameters");
    }
    if (slot->emitters.Size() != 1u) {
        return MakeSystemError(ErrorCode::UnsupportedPlatform, "VFX.System", "burst requires one emitter");
    }
    auto& rt = slot->emitters[0];
    auto& buf = rt.buffer;
    const auto& desc = rt.compiled.desc;
    const double length = hypot(static_cast<double>(burst.direction.x), static_cast<double>(burst.direction.y));
    const bool style = burst.scale != 1.0f || burst.tintRgba != 0xFFFFFFFFu;
    if (rt.backend != ResolvedSimBackend::Cpu || desc.simulation.localSpace || !buf.HasAttr(Attr_Position) ||
        (length > 0.0 && !buf.HasAttr(Attr_Velocity)) ||
        (burst.scale != 1.0f && !buf.HasAttr(Attr_Size)) ||
        (burst.tintRgba != 0xFFFFFFFFu && !buf.HasAttr(Attr_Color))) {
        return MakeSystemError(ErrorCode::UnsupportedPlatform, "VFX.System", "unsupported burst attributes");
    }
    if (buf.aliveCount > buf.capacity || burst.count > buf.capacity - buf.aliveCount) {
        return MakeSystemError(ErrorCode::OutOfCapacity, "VFX.System", "burst exceeds remaining slots");
    }
    if (burst.count > UINT64_MAX - buf.totalSpawned || burst.count > UINT64_MAX - m_lastStepCost.spawnRequests ||
        burst.count > UINT64_MAX - m_lastStepCost.spawnInitialized) {
        return MakeSystemError(ErrorCode::Overflow, "VFX.System", "burst counter overflow");
    }
    // Each authored size key must remain representable for the entire lifetime.
    const float combinedBurstScale = slot->overrides.uniformScale * burst.scale;
    if (!IsFiniteFloat(combinedBurstScale)) {
        return MakeSystemError(ErrorCode::Overflow, "VFX.System", "combined burst scale overflow");
    }
    for (uint32_t i = 0; i < desc.sizeOverLife.keyCount; ++i) {
        const auto size = desc.sizeOverLife.keys[i].size;
        if (!IsFiniteFloat(size.x * burst.scale) || !IsFiniteFloat(size.y * burst.scale) ||
            !IsFiniteFloat(size.x * combinedBurstScale) || !IsFiniteFloat(size.y * combinedBurstScale)) {
            return MakeSystemError(ErrorCode::Overflow, "VFX.System", "burst curve overflow");
        }
    }
    if (style && !rt.burstStyles.Capacity()) {
        rt.burstStyles = Array<BurstStyle>(m_allocator);
        if (!rt.burstStyles.Reserve(buf.capacity)) {
            return MakeSystemError(ErrorCode::OutOfMemory, "VFX.System", "burst style capacity");
        }
        for (uint32_t i = 0; i < buf.aliveCount; ++i) (void)rt.burstStyles.TryPushBack(BurstStyle{});
    }
    const Vec3 previous = slot->worldPosition;
    slot->worldPosition = Vec3(burst.position.x, burst.position.y, previous.z);
    const uint32_t start = buf.aliveCount;
    for (uint32_t i = 0; i < burst.count; ++i) SpawnAndInitParticle(*slot, rt);
    slot->worldPosition = previous;
    for (uint32_t i = start; i < buf.aliveCount; ++i) {
        const Vec3 pos = buf.positions[i];
        if (!IsFiniteFloat(pos.x) || !IsFiniteFloat(pos.y)) {
            return MakeSystemError(ErrorCode::Overflow, "VFX.System", "burst position overflow");
        }
        if (length > 0.0) {
            auto& vel = buf.velocities[i];
            const double speed = hypot(static_cast<double>(vel.x), static_cast<double>(vel.y));
            vel.x = static_cast<float>(speed * burst.direction.x / length);
            vel.y = static_cast<float>(speed * burst.direction.y / length);
            if (!IsFiniteFloat(vel.x) || !IsFiniteFloat(vel.y)) {
                return MakeSystemError(ErrorCode::Overflow, "VFX.System", "burst velocity overflow");
            }
        }
        if (style) rt.burstStyles[i] = {burst.tintRgba, burst.scale};
        if (burst.scale != 1.0f) {
            buf.sizes[i] = buf.sizes[i] * burst.scale;
            if (!IsFiniteFloat(buf.sizes[i].x) || !IsFiniteFloat(buf.sizes[i].y)) {
                return MakeSystemError(ErrorCode::Overflow, "VFX.System", "burst size overflow");
            }
        }
        if (burst.tintRgba != 0xFFFFFFFFu) buf.colorsRGBA[i] = TintParticle(buf.colorsRGBA[i], burst.tintRgba);
    }
    m_lastStepCost.spawnRequests += burst.count;
    m_lastStepCost.spawnInitialized += burst.count;
    UpdateEmitterCachedBounds(rt);
    return {};
}

Result<void> VfxSystem::PrepareFixedStepWithBursts(uint64_t targetTick, float fixedDt,
                                                   Span<const FixedStepBurst> bursts) noexcept {
    if (!m_initialized) {
        return Result<void>::Failure(
            MakeSystemError(ErrorCode::InvalidState, "VFX.System", "VfxSystem not initialized", 1u));
    }
    if (m_hasPreparedStep || HasPreparedSpawn()) {
        return Result<void>::Failure(
            MakeSystemError(ErrorCode::InvalidState, "VFX.System", "fixed step already prepared; commit or discard first",
                            2u));
    }
    // Each command belongs to one attempted tick. A rejected attempt must not
    // move or mute an instance in a later, otherwise unrelated tick.
    const auto reject = [this](Error error) noexcept {
        m_stagedTransforms.Clear();
        m_stagedEmitting.Clear();
        m_stagedOverrides.Clear();
        m_stagedBursts.Clear();
        return Result<void>::Failure(error);
    };
    if (!IsFiniteFloat(fixedDt) || !(fixedDt > 0.0f)) {
        return reject(
            MakeSystemError(ErrorCode::InvalidArgument, "VFX.System", "fixedDt must be finite and > 0", 3u));
    }
    if (targetTick == 0u) {
        return reject(
            MakeSystemError(ErrorCode::InvalidArgument, "VFX.System", "targetTick must be > 0", 4u));
    }
    if (m_hasPublishedStepTick && m_lastPublishedWorldKey == m_activeWorldKey &&
        targetTick <= m_lastPublishedStepTick) {
        return reject(
            MakeSystemError(ErrorCode::AlreadyExists, "VFX.System",
                            "single-publish violation: fixed step tick already published for active world", 5u));
    }
    if (m_simulationTick == UINT64_MAX) {
        return reject(
            MakeSystemError(ErrorCode::Overflow, "VFX.System", "simulationTick counter overflow", 6u));
    }

    // Validate all staged handle commands against live slots BEFORE touching staging.
    for (size_t i = 0u; i < m_stagedTransforms.Size(); ++i) {
        if (ResolveSlot(m_stagedTransforms.Data()[i].handle) == nullptr) {
            return reject(
                MakeSystemError(ErrorCode::InvalidHandle, "VFX.System", "staged transform handle no longer valid",
                                static_cast<uint32_t>(i)));
        }
    }
    for (size_t i = 0u; i < m_stagedEmitting.Size(); ++i) {
        if (ResolveSlot(m_stagedEmitting.Data()[i].handle) == nullptr) {
            return reject(
                MakeSystemError(ErrorCode::InvalidHandle, "VFX.System", "staged emitting handle no longer valid",
                                static_cast<uint32_t>(i)));
        }
    }
    for (size_t i = 0u; i < m_stagedOverrides.Size(); ++i) {
        const EffectInstanceSlot* liveSlot = ResolveSlot(m_stagedOverrides.Data()[i].handle);
        if (liveSlot == nullptr) {
            return reject(
                MakeSystemError(ErrorCode::InvalidHandle, "VFX.System", "staged override handle no longer valid",
                                static_cast<uint32_t>(i)));
        }
        const Result<void> validOv = ValidateInstanceOverrides(*liveSlot, m_stagedOverrides.Data()[i].overrides);
        if (validOv.IsErr()) {
            return reject(validOv.GetError());
        }
    }
    for (size_t i = 0u; i < m_stagedBursts.Size(); ++i) {
        const EffectInstanceSlot* liveSlot = ResolveSlot(m_stagedBursts.Data()[i].handle);
        if (liveSlot == nullptr) {
            return reject(
                MakeSystemError(ErrorCode::InvalidHandle, "VFX.System", "staged burst handle no longer valid",
                                static_cast<uint32_t>(i)));
        }
        if (m_stagedBursts.Data()[i].emitterIndex != UINT32_MAX &&
            static_cast<size_t>(m_stagedBursts.Data()[i].emitterIndex) >= liveSlot->emitters.Size()) {
            return reject(
                MakeSystemError(ErrorCode::InvalidArgument, "VFX.System", "staged burst emitterIndex out of range",
                                static_cast<uint32_t>(i)));
        }
    }

    // Clone live state into reusable staging buffers (0 heap allocs in steady state).
    const Result<void> cloneRes = CloneLiveToStaged();
    if (cloneRes.IsErr()) {
        ReleaseStagedSlots();
        m_stagedSlots.Reset();
        m_stagedPendingDeathEvents.Reset();
        return reject(cloneRes.GetError());
    }

    // Apply staged transforms, emitting flags, runtime overrides, and explicit bursts strictly to staged slots.
    for (size_t i = 0u; i < m_stagedTransforms.Size(); ++i) {
        const StagedTransformCmd& cmd = m_stagedTransforms.Data()[i];
        EffectInstanceSlot& dst = m_stagedSlots.Data()[cmd.handle.index];
        dst.worldPosition = cmd.worldPosition;
        dst.worldRotation = cmd.worldRotation;
        dst.worldScale = cmd.worldScale;
    }
    for (size_t i = 0u; i < m_stagedEmitting.Size(); ++i) {
        const StagedEmittingCmd& cmd = m_stagedEmitting.Data()[i];
        m_stagedSlots.Data()[cmd.handle.index].emitting = cmd.emitting;
    }
    for (size_t i = 0u; i < m_stagedOverrides.Size(); ++i) {
        const StagedOverrideCmd& cmd = m_stagedOverrides.Data()[i];
        EffectInstanceSlot& dst = m_stagedSlots.Data()[cmd.handle.index];
        dst.overrides = cmd.overrides;
        ++dst.overrideRevision;
    }
    for (size_t i = 0u; i < m_stagedBursts.Size(); ++i) {
        const StagedBurstCmd& cmd = m_stagedBursts.Data()[i];
        EffectInstanceSlot& dst = m_stagedSlots.Data()[cmd.handle.index];
        if (cmd.count > UINT32_MAX - dst.overrides.pendingBurstCount) {
            return reject(
                MakeSystemError(ErrorCode::Overflow, "VFX.System", "staged explicit burst count overflow",
                                static_cast<uint32_t>(i)));
        }
        dst.overrides.pendingBurstCount += cmd.count;
        dst.overrides.burstEmitterIndex = cmd.emitterIndex;
        ++dst.overrideRevision;
    }

    // Use the same preflight and execution as the direct path. Restore the live
    // snapshot before observing the result, including cascade diagnostics.
    SwapLiveAndStaged();
    Result<void> step = StepFixed(1u, fixedDt);
    for (const auto& burst : bursts) {
        if (step.IsErr()) break;
        step = ApplyFixedStepBurst(burst);
    }
    if (step.IsOk() && !bursts.IsEmpty()) CollectActivePoolBytes(m_lastStepCost);
    SwapLiveAndStaged();
    if (step.IsErr()) {
        DiscardPreparedStep();
        return reject(step.GetError());
    }

    m_hasPreparedStep = true;
    m_preparedTargetTick = targetTick;
    return Result<void>::Success();
}

bool VfxSystem::CommitPreparedStep() noexcept {
    if (!m_initialized || !m_hasPreparedStep) {
        return false;
    }
    // Strictly O(1) pointer/scalar swap: zero allocations, cannot fail!
    SwapLiveAndStaged();
    m_hasPublishedStepTick = true;
    m_lastPublishedStepTick = m_preparedTargetTick;
    m_lastPublishedWorldKey = m_activeWorldKey;
    m_hasPreparedStep = false;
    m_preparedTargetTick = 0u;
    m_stagedTransforms.Clear();
    m_stagedEmitting.Clear();
    m_stagedOverrides.Clear();
    m_stagedBursts.Clear();
    return true;
}

void VfxSystem::DiscardPreparedStep() noexcept {
    m_hasPreparedStep = false;
    m_preparedTargetTick = 0u;
    m_stagedTransforms.Clear();
    m_stagedEmitting.Clear();
    m_stagedOverrides.Clear();
    m_stagedBursts.Clear();
    m_stagedPendingDeathEvents.Clear();
    // Free any newly allocated staged cascade children that do not correspond to live slots.
    const size_t n = m_stagedSlots.Size();
    for (size_t i = 0u; i < n; ++i) {
        const bool liveOccupied = (i < m_slots.Size()) && m_slots.Data()[i].occupied;
        EffectInstanceSlot& st = m_stagedSlots.Data()[i];
        if (!liveOccupied && st.occupied) {
            for (size_t e = 0u; e < st.emitters.Size(); ++e) {
                st.emitters.Data()[e].ribbon.Reset();
                st.emitters.Data()[e].buffer.Reset();
                st.emitters.Data()[e].cachedBounds = EmitterBounds2D{};
            }
            st.emitters.Reset();
            st.occupied = false;
        }
    }
}

Result<void> VfxSystem::Extract(RenderExtractionContext& ctx) const noexcept {
    if (!m_initialized) {
        return Result<void>::Failure(
            MakeSystemError(ErrorCode::InvalidState, "VFX.System", "VfxSystem not initialized", 1u));
    }
    // Never leak effects across worlds (FX-04).
    if (ctx.worldKey == 0u || ctx.worldKey != m_activeWorldKey) {
        return Result<void>::Success();
    }

    for (size_t i = 0u; i < m_slots.Size(); ++i) {
        const EffectInstanceSlot& slot = m_slots.Data()[i];
        if (!slot.occupied || slot.worldKey != ctx.worldKey) {
            continue;
        }
        const EffectInstanceHandle instHandle{static_cast<uint32_t>(i), slot.generation};
        for (size_t e = 0u; e < slot.emitters.Size(); ++e) {
            const EmitterRuntime& rt = slot.emitters.Data()[e];
            const EmitterDesc& d = rt.compiled.desc;
            const EmitterBounds2D worldBounds = ComputeEmitterWorldBounds(slot, rt);
            for (uint32_t o = 0u; o < d.outputCount; ++o) {
                const OutputConfig& outCfg = d.outputs[o];
                IEffectOutput* handler = FindOutput(outCfg.type);
                if (handler == nullptr) {
                    continue;
                }
                EffectInstanceState state;
                state.instanceId = slot.instanceId;
                state.worldKey = slot.worldKey;
                state.emitterIndex = static_cast<uint32_t>(e);
                state.worldPosition = slot.worldPosition;
                state.worldRotation = slot.worldRotation;
                state.worldScale = slot.worldScale;
                state.localSpace = d.simulation.localSpace;
                state.emitting = slot.emitting;
                state.elapsedTime = rt.elapsedTime;
                state.simulationTick = m_simulationTick;
                state.activeBackend = rt.backend;
                state.outputConfig = &outCfg;
                state.ribbonTrail = d.ribbon.enabled ? &rt.ribbon : nullptr;
                state.subUvColumns = d.subUv.columns;
                state.subUvRows = d.subUv.rows;
                state.instanceHandle = instHandle;
                state.outputIndex = o;
                state.worldBounds = worldBounds;
                state.stableOrder = slot.stableOrder;
                state.tintColorRGBA = slot.overrides.tintColorRGBA;
                state.uniformScale = slot.overrides.uniformScale;

                const Result<void> res = handler->ExtractCPU(rt.buffer, state, ctx);
                if (res.IsErr()) {
                    return res;
                }
            }
        }
    }
    return Result<void>::Success();
}

Result<uint32_t> VfxSystem::RecordGpuOutputs(RenderContext& ctx, rhi::BufferHandle gpuParticleBuf,
                                             rhi::BufferHandle indirectArgsBuf) const noexcept {
    if (!m_initialized) {
        return Result<uint32_t>::Failure(
            MakeSystemError(ErrorCode::InvalidState, "VFX.System", "VfxSystem not initialized", 1u));
    }
    if (ctx.worldKey == 0u || ctx.worldKey != m_activeWorldKey) {
        return Result<uint32_t>::Success(0u);
    }

    uint32_t recorded = 0u;
    for (size_t i = 0u; i < m_slots.Size(); ++i) {
        const EffectInstanceSlot& slot = m_slots.Data()[i];
        if (!slot.occupied || slot.worldKey != ctx.worldKey) {
            continue;
        }
        for (size_t e = 0u; e < slot.emitters.Size(); ++e) {
            const EmitterRuntime& rt = slot.emitters.Data()[e];
            if (rt.backend != ResolvedSimBackend::GpuCompute) {
                continue;
            }
            const EmitterDesc& d = rt.compiled.desc;
            for (uint32_t o = 0u; o < d.outputCount; ++o) {
                IEffectOutput* handler = FindOutput(d.outputs[o].type);
                if (handler == nullptr) {
                    continue;
                }
                const Result<void> res = handler->RecordGPU(gpuParticleBuf, indirectArgsBuf, ctx);
                if (res.IsErr()) {
                    return Result<uint32_t>::Failure(res.GetError());
                }
                ++recorded;
            }
        }
    }
    return Result<uint32_t>::Success(recorded);
}

const ParticleBufferSoA* VfxSystem::TryGetParticleBuffer(EffectInstanceHandle handle,
                                                         uint32_t emitterIndex) const noexcept {
    const EffectInstanceSlot* slot = ResolveSlot(handle);
    if (slot == nullptr || emitterIndex >= slot->emitters.Size()) {
        return nullptr;
    }
    return &slot->emitters.Data()[emitterIndex].buffer;
}

const RibbonTrailBuffer* VfxSystem::TryGetRibbonTrail(EffectInstanceHandle handle,
                                                      uint32_t emitterIndex) const noexcept {
    const EffectInstanceSlot* slot = ResolveSlot(handle);
    if (slot == nullptr || emitterIndex >= slot->emitters.Size()) {
        return nullptr;
    }
    return &slot->emitters.Data()[emitterIndex].ribbon;
}

Result<EmitterBounds2D> VfxSystem::TryGetEmitterWorldBounds(EffectInstanceHandle handle,
                                                            uint32_t emitterIndex) const noexcept {
    const EffectInstanceSlot* slot = ResolveSlot(handle);
    if (slot == nullptr) {
        return Result<EmitterBounds2D>::Failure(
            MakeSystemError(ErrorCode::InvalidHandle, "VFX.System", "stale or invalid EffectInstanceHandle", 1u));
    }
    if (emitterIndex >= slot->emitters.Size()) {
        return Result<EmitterBounds2D>::Failure(
            MakeSystemError(ErrorCode::InvalidArgument, "VFX.System", "emitterIndex out of range", 2u));
    }
    return Result<EmitterBounds2D>::Success(ComputeEmitterWorldBounds(*slot, slot->emitters.Data()[emitterIndex]));
}

ResolvedSimBackend VfxSystem::GetInstanceBackend(EffectInstanceHandle handle, uint32_t emitterIndex) const noexcept {
    const EffectInstanceSlot* slot = ResolveSlot(handle);
    if (slot == nullptr || emitterIndex >= slot->emitters.Size()) {
        return ResolvedSimBackend::None;
    }
    return slot->emitters.Data()[emitterIndex].backend;
}

Result<VfxInstanceTelemetry> VfxSystem::QueryInstanceTelemetry(EffectInstanceHandle handle) const noexcept {
    const EffectInstanceSlot* slot = ResolveSlot(handle);
    if (slot == nullptr) {
        return Result<VfxInstanceTelemetry>::Failure(
            MakeSystemError(ErrorCode::InvalidHandle, "VFX.System", "stale or invalid EffectInstanceHandle", 1u));
    }
    VfxInstanceTelemetry t{};
    t.handle = handle;
    t.instanceId = slot->instanceId;
    t.worldKey = slot->worldKey;
    t.totalEmitterCount = static_cast<uint32_t>(slot->emitters.Size());
    t.emitting = slot->emitting;
    t.overrideRevision = slot->overrideRevision;

    for (size_t e = 0u; e < slot->emitters.Size(); ++e) {
        const EmitterRuntime& rt = slot->emitters.Data()[e];
        if (rt.backend == ResolvedSimBackend::GpuCompute) {
            ++t.gpuEmitterCount;
        } else if (rt.backend == ResolvedSimBackend::Cpu) {
            ++t.cpuEmitterCount;
        }
        const uint32_t alive = rt.buffer.aliveCount;
        const uint32_t trailPts = static_cast<uint32_t>(rt.ribbon.points.Size());
        if (alive > 0u || trailPts > 0u || (slot->emitting && !m_emissionSuspended)) {
            ++t.activeEmitterCount;
        }
        t.aliveParticles += alive;
        t.activeTrailPoints += trailPts;
        t.totalSpawned += rt.buffer.totalSpawned;
        t.droppedSpawns += rt.buffer.droppedSpawns;
    }
    t.isHybridMultiEmitter = (t.gpuEmitterCount > 0u && t.cpuEmitterCount > 0u);
    if (t.gpuEmitterCount > 0u) {
        t.actualPath = ResolvedSimBackend::GpuCompute;
    } else if (t.cpuEmitterCount > 0u) {
        t.actualPath = ResolvedSimBackend::Cpu;
    } else {
        t.actualPath = ResolvedSimBackend::None;
    }
    return Result<VfxInstanceTelemetry>::Success(t);
}

uint8_t VfxSystem::GetInstanceCascadeDepth(EffectInstanceHandle handle) const noexcept {
    const EffectInstanceSlot* slot = ResolveSlot(handle);
    return slot != nullptr ? slot->cascadeDepth : 0u;
}

uint64_t VfxSystem::ComputeStateFingerprint(uint64_t seed) const noexcept {
    uint64_t hash = kFnvOffsetBasis64 ^ Mix64(seed);
    HashU64(hash, m_activeWorldKey);
    HashU64(hash, m_simulationTick);
    HashU32(hash, m_activeInstanceCount);

    for (size_t i = 0u; i < m_slots.Size(); ++i) {
        const EffectInstanceSlot& slot = m_slots.Data()[i];
        if (!slot.occupied) {
            continue;
        }
        HashU64(hash, slot.instanceId);
        HashU64(hash, slot.worldKey);
        HashFloat(hash, slot.worldPosition.x);
        HashFloat(hash, slot.worldPosition.y);
        HashFloat(hash, slot.worldPosition.z);
        HashFloat(hash, slot.worldRotation);
        HashU32(hash, slot.emitting ? 1u : 0u);
        if (slot.stableOrder != 0u) {
            HashU64(hash, slot.stableOrder);
        }
        if (!slot.overrides.IsDefault() || slot.overrideRevision != 0u) {
            HashU32(hash, slot.overrides.tintColorRGBA);
            HashFloat(hash, slot.overrides.emissionRateScale);
            HashFloat(hash, slot.overrides.uniformScale);
            HashU32(hash, slot.overrides.pendingBurstCount);
            HashU32(hash, slot.overrides.burstEmitterIndex);
            HashU64(hash, slot.overrideRevision);
        }
        HashU32(hash, static_cast<uint32_t>(slot.emitters.Size()));
        for (size_t e = 0u; e < slot.emitters.Size(); ++e) {
            const EmitterRuntime& rt = slot.emitters.Data()[e];
            HashU64(hash, rt.compiled.compiledHash);
            HashU32(hash, static_cast<uint32_t>(rt.backend));
            HashU64(hash, rt.rng.State());
            HashU64(hash, rt.rng.Increment());
            HashFloat(hash, rt.spawnAccumulator);
            HashFloat(hash, rt.elapsedTime);
            HashU64(hash, rt.buffer.ComputeFingerprint(hash));
            if (!rt.burstStyles.IsEmpty()) {
                for (uint32_t p = 0; p < rt.buffer.aliveCount; ++p) {
                    const auto& style = rt.burstStyles[p];
                    if (style.tint == 0xFFFFFFFFu && style.scale == 1.0f) continue;
                    HashU32(hash, p);
                    HashU32(hash, style.tint);
                    HashFloat(hash, style.scale);
                }
            }
            if (rt.compiled.desc.ribbon.enabled) {
                HashU64(hash, rt.ribbon.ComputeFingerprint(hash));
            }
        }
    }
    return hash;
}

} // namespace nova::vfx
