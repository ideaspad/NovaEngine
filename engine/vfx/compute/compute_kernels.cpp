#include "compute_kernels.hpp"

#include <math.h>

namespace nova::vfx::compute {
namespace {

[[nodiscard]] Error MakeKernelError(ErrorCode code, const char* message, uint32_t position = 0u) noexcept {
    return Error{code, StringView("VFX.Compute.Kernel"), StringView(message), position};
}

[[nodiscard]] bool DeathEventLess(const ComputeDeathEvent& a, const ComputeDeathEvent& b) noexcept {
    if (a.instanceOrder != b.instanceOrder) {
        return a.instanceOrder < b.instanceOrder;
    }
    if (a.parentEmitterId != b.parentEmitterId) {
        return a.parentEmitterId < b.parentEmitterId;
    }
    if (a.parentBirthSeq != b.parentBirthSeq) {
        return a.parentBirthSeq < b.parentBirthSeq;
    }
    return a.triggerOrder < b.triggerOrder;
}

[[nodiscard]] float Clamp01(float v) noexcept {
    if (!(v > 0.0f)) {
        return 0.0f;
    }
    return v > 1.0f ? 1.0f : v;
}

[[nodiscard]] float ApplyComputeCurveInterp(float alpha, CurveInterpMode mode) noexcept {
    if (!(alpha > 0.0f)) {
        return 0.0f;
    }
    if (alpha >= 1.0f) {
        return mode == CurveInterpMode::Step ? 0.0f : 1.0f;
    }
    switch (mode) {
        case CurveInterpMode::Step: return 0.0f;
        case CurveInterpMode::SmoothStep: return alpha * alpha * (3.0f - 2.0f * alpha);
        case CurveInterpMode::Linear:
        default: return alpha;
    }
}

[[nodiscard]] Vec2 EvalComputeSizeCurve(const SizeOverLifeConfig& curve, float u, Vec2 fallback) noexcept {
    if (curve.keyCount == 0u) {
        return fallback;
    }
    if (curve.keyCount == 1u || !(u > curve.keys[0u].t)) {
        return curve.keys[0u].size;
    }
    const uint32_t last = curve.keyCount - 1u;
    if (u >= curve.keys[last].t) {
        return curve.keys[last].size;
    }
    for (uint32_t i = 0u; i < last; ++i) {
        const SizeKey& a = curve.keys[i];
        const SizeKey& b = curve.keys[i + 1u];
        if (u <= b.t) {
            if (curve.interpMode == CurveInterpMode::Step) {
                return (u >= b.t) ? b.size : a.size;
            }
            const float span = b.t - a.t;
            const float alpha = ApplyComputeCurveInterp(span > 1e-7f ? (u - a.t) / span : 0.0f, curve.interpMode);
            return Vec2(a.size.x + (b.size.x - a.size.x) * alpha, a.size.y + (b.size.y - a.size.y) * alpha);
        }
    }
    return curve.keys[last].size;
}

[[nodiscard]] uint32_t EvalComputeColorCurve(const ColorOverLifeConfig& curve, float u, uint32_t fallback) noexcept {
    if (curve.keyCount == 0u) {
        return fallback;
    }
    if (curve.keyCount == 1u || !(u > curve.keys[0u].t)) {
        return curve.keys[0u].colorRGBA;
    }
    const uint32_t last = curve.keyCount - 1u;
    if (u >= curve.keys[last].t) {
        return curve.keys[last].colorRGBA;
    }
    for (uint32_t i = 0u; i < last; ++i) {
        const ColorKey& a = curve.keys[i];
        const ColorKey& b = curve.keys[i + 1u];
        if (u <= b.t) {
            if (curve.interpMode == CurveInterpMode::Step) {
                return (u >= b.t) ? b.colorRGBA : a.colorRGBA;
            }
            const float span = b.t - a.t;
            const float alpha = ApplyComputeCurveInterp(span > 1e-7f ? (u - a.t) / span : 0.0f, curve.interpMode);
            return LerpRGBA8(a.colorRGBA, b.colorRGBA, alpha);
        }
    }
    return curve.keys[last].colorRGBA;
}

[[nodiscard]] float EvalComputeAlphaCurve(const AlphaOverLifeConfig& curve, float u, float fallback) noexcept {
    if (curve.keyCount == 0u) {
        return Clamp01(fallback);
    }
    if (curve.keyCount == 1u || !(u > curve.keys[0u].t)) {
        return curve.keys[0u].alpha;
    }
    const uint32_t last = curve.keyCount - 1u;
    if (u >= curve.keys[last].t) {
        return curve.keys[last].alpha;
    }
    for (uint32_t i = 0u; i < last; ++i) {
        const AlphaKey& a = curve.keys[i];
        const AlphaKey& b = curve.keys[i + 1u];
        if (u <= b.t) {
            if (curve.interpMode == CurveInterpMode::Step) {
                return (u >= b.t) ? b.alpha : a.alpha;
            }
            const float span = b.t - a.t;
            const float alpha = ApplyComputeCurveInterp(span > 1e-7f ? (u - a.t) / span : 0.0f, curve.interpMode);
            return Clamp01(a.alpha + (b.alpha - a.alpha) * alpha);
        }
    }
    return curve.keys[last].alpha;
}

template <typename T>
[[nodiscard]] bool PushBackWithGrow(Array<T>& arr, const T& value) noexcept {
    if (arr.Size() >= arr.Capacity()) {
        const size_t nextCap = arr.Capacity() == 0u ? 16u : arr.Capacity() * 2u;
        if (!arr.Reserve(nextCap)) {
            return false;
        }
    }
    return arr.TryPushBack(value);
}

template <typename T>
[[nodiscard]] bool ResizeArray(Array<T>& arr, size_t newSize) noexcept {
    while (arr.Size() > newSize) {
        arr.PopBack();
    }
    if (newSize > arr.Capacity() && !arr.Reserve(newSize)) {
        return false;
    }
    while (arr.Size() < newSize) {
        if (!arr.TryEmplaceBack()) {
            return false;
        }
    }
    return true;
}

} // namespace

// ============================================================================
// ComputeVisibleListResult
// ============================================================================

Result<void> ComputeVisibleListResult::Initialize(AllocatorContext allocator, uint32_t capacity) noexcept {
    if (!allocator.IsValid()) {
        return Result<void>::Failure(MakeKernelError(ErrorCode::InvalidArgument, "invalid allocator for visible list", 1u));
    }
    visibleIndices = Array<uint32_t>(allocator);
    if (capacity > 0u && !visibleIndices.Reserve(capacity)) {
        return Result<void>::Failure(MakeKernelError(ErrorCode::OutOfMemory, "visible list reserve failed", 2u));
    }
    Clear();
    return Result<void>::Success();
}

void ComputeVisibleListResult::Clear() noexcept {
    visibleIndices.Clear();
    visibleCount = 0u;
    culledCount = 0u;
    overflowCount = 0u;
}

// ============================================================================
// Pass 1: Aging & Alive Marking
// ============================================================================

Result<uint32_t> KernelAgeAndMark(const StatePageBuffer& readPage, const ComputeEmitterSimParams& params,
                                  uint64_t currentStep, Array<uint32_t>& outAliveBits,
                                  Array<ComputeParticleRecord>& outStagingRecords,
                                  Array<ComputeDeathEvent>& outDeathEvents) noexcept {
    if (!readPage.IsAllocated()) {
        return Result<uint32_t>::Failure(MakeKernelError(ErrorCode::InvalidState, "readPage not allocated", 10u));
    }
    if (isfinite(params.stepDt) == 0 || !(params.stepDt > 0.0f) || isfinite(params.drag) == 0 || params.drag < 0.0f ||
        isfinite(params.speedLimit) == 0 || params.speedLimit < 0.0f) {
        return Result<uint32_t>::Failure(MakeKernelError(ErrorCode::InvalidArgument, "invalid sim params", 11u));
    }

    const StatePageHeader hdr = readPage.ReadHeader();
    if (hdr.aliveCount > readPage.Layout().capacity) {
        return Result<uint32_t>::Failure(MakeKernelError(ErrorCode::InvalidState, "aliveCount exceeds page capacity", 12u));
    }

    const uint32_t n = hdr.aliveCount;
    outAliveBits.Clear();
    outStagingRecords.Clear();
    if (n == 0u) {
        return Result<uint32_t>::Success(0u);
    }
    if (!ResizeArray(outAliveBits, n) || !ResizeArray(outStagingRecords, n)) {
        return Result<uint32_t>::Failure(MakeKernelError(ErrorCode::OutOfMemory, "aging staging allocation failed", 13u));
    }

    const float h = params.stepDt;
    const float invDrag = 1.0f / (1.0f + params.drag * h);
    uint32_t surviving = 0u;

    for (uint32_t i = 0u; i < n; ++i) {
        ComputeParticleRecord rec = readPage.ReadParticle(i);
        const uint64_t stepAge = currentStep >= rec.birthStep ? (currentStep - rec.birthStep) : 0u;
        if (stepAge >= static_cast<uint64_t>(rec.expireStepDelta)) {
            outAliveBits[i] = 0u;
            outStagingRecords[i] = rec;

            // Capture last-alive pose BEFORE slot reuse / compaction (V01 step 32).
            if (params.emitDeathEvents && params.deathChildEmitterId != 0u && params.deathSpawnCount > 0u) {
                ComputeDeathEvent ev{};
                ev.instanceOrder = params.instanceOrder;
                ev.instanceGeneration = params.instanceGeneration;
                ev.playGeneration = params.playGeneration;
                ev.parentEmitterId = params.emitterId;
                ev.childEmitterId = params.deathChildEmitterId;
                ev.parentBirthSeq = rec.birthSeq;
                ev.triggerOrder = 0u;
                ev.childDepth = static_cast<uint8_t>(params.cascadeDepth + 1u);
                ev.spawnCount = params.deathSpawnCount;
                ev.inheritVelocity = params.deathInheritVelocity;
                ev.lastAlivePosition = rec.position;
                ev.lastAliveVelocity = rec.velocity;
                ev.lastAliveColorRGBA = rec.colorRGBA;
                if (!PushBackWithGrow(outDeathEvents, ev)) {
                    return Result<uint32_t>::Failure(
                        MakeKernelError(ErrorCode::OutOfMemory, "death event staging push failed", 14u));
                }
            }
            continue;
        }

        // Semi-implicit stateful integration (vfx.md §4.2):
        //   v1 = limit((v0 + a*h) / (1 + drag*h))
        //   p1 = p0 + v1*h
        Vec2 v1((rec.velocity.x + params.gravity.x * h) * invDrag,
                (rec.velocity.y + params.gravity.y * h) * invDrag);
        if (params.speedLimit > 0.0f) {
            const float speedSq = v1.x * v1.x + v1.y * v1.y;
            const float maxSq = params.speedLimit * params.speedLimit;
            if (speedSq > maxSq && speedSq > 1e-12f) {
                const float scale = params.speedLimit / sqrtf(speedSq);
                v1.x *= scale;
                v1.y *= scale;
            }
        }
        rec.velocity = v1;
        rec.position = Vec2(rec.position.x + v1.x * h, rec.position.y + v1.y * h);
        rec.rotation += rec.angularVelocity * h;

        // Age derived from exact integer step delta (never accumulated float drift).
        const float ageSeconds = static_cast<float>(stepAge) * h;
        const float u = Clamp01(rec.lifetime > 0.0f ? (ageSeconds / rec.lifetime) : 1.0f);

        if (params.sizeOverLife.keyCount > 0u) {
            rec.size = EvalComputeSizeCurve(params.sizeOverLife, u, params.baseSize);
        }
        uint32_t c = params.colorOverLife.keyCount > 0u
                         ? EvalComputeColorCurve(params.colorOverLife, u, params.baseColorRGBA)
                         : params.baseColorRGBA;
        if (params.alphaOverLife.keyCount > 0u) {
            const float alphaMult = EvalComputeAlphaCurve(params.alphaOverLife, u, 1.0f);
            c = ScaleAlphaRGBA8(c, alphaMult);
        }
        if (params.colorOverLife.keyCount > 0u || params.alphaOverLife.keyCount > 0u) {
            rec.colorRGBA = c;
        }

        outAliveBits[i] = 1u;
        outStagingRecords[i] = rec;
        ++surviving;
    }

    return Result<uint32_t>::Success(surviving);
}

// ============================================================================
// Pass 2: Hierarchical Workgroup Exclusive Prefix Scan
// ============================================================================

Result<uint32_t> KernelExclusivePrefixScan(Span<const uint32_t> flags, uint32_t workgroupSize,
                                           AllocatorContext allocator, Array<uint32_t>& outExclusivePrefix,
                                           uint32_t* outBlockPassCount) noexcept {
    if (!allocator.IsValid() || !IsPowerOfTwoU32(workgroupSize)) {
        return Result<uint32_t>::Failure(
            MakeKernelError(ErrorCode::InvalidArgument, "workgroupSize must be power of two and allocator valid", 20u));
    }

    const uint32_t n = static_cast<uint32_t>(flags.Size());
    outExclusivePrefix.Clear();
    if (outBlockPassCount != nullptr) {
        *outBlockPassCount = 0u;
    }
    if (n == 0u) {
        return Result<uint32_t>::Success(0u);
    }
    if (!ResizeArray(outExclusivePrefix, n)) {
        return Result<uint32_t>::Failure(MakeKernelError(ErrorCode::OutOfMemory, "prefix output resize failed", 21u));
    }

    const uint32_t numGroups = ComputeWorkgroupCount(n, workgroupSize);
    Array<uint32_t> blockSums(allocator);
    if (!ResizeArray(blockSums, numGroups)) {
        return Result<uint32_t>::Failure(MakeKernelError(ErrorCode::OutOfMemory, "blockSums resize failed", 22u));
    }

    // Step 2a: Per-workgroup local exclusive scan (tail lanes beyond n padded with 0; all lanes participate).
    for (uint32_t g = 0u; g < numGroups; ++g) {
        const uint32_t base = g * workgroupSize;
        uint32_t running = 0u;
        for (uint32_t lane = 0u; lane < workgroupSize; ++lane) {
            const uint32_t idx = base + lane;
            const uint32_t val = (idx < n && flags[idx] != 0u) ? flags[idx] : 0u;
            if (idx < n) {
                outExclusivePrefix[idx] = running;
            }
            running += val;
        }
        blockSums[g] = running;
    }

    if (numGroups == 1u) {
        if (outBlockPassCount != nullptr) {
            *outBlockPassCount = 1u;
        }
        return Result<uint32_t>::Success(blockSums[0u]);
    }

    // Step 2b: Recursively scan blockSums across workgroups (no cross-group barrier or atomics!).
    Array<uint32_t> blockOffsets(allocator);
    uint32_t subPasses = 0u;
    const Result<uint32_t> totalRes =
        KernelExclusivePrefixScan(blockSums.AsSpan(), workgroupSize, allocator, blockOffsets, &subPasses);
    if (totalRes.IsErr()) {
        return totalRes;
    }

    // Step 2c: Add-back block offsets to local prefixes.
    for (uint32_t g = 0u; g < numGroups; ++g) {
        const uint32_t offset = blockOffsets[g];
        const uint32_t base = g * workgroupSize;
        for (uint32_t lane = 0u; lane < workgroupSize; ++lane) {
            const uint32_t idx = base + lane;
            if (idx < n) {
                outExclusivePrefix[idx] += offset;
            }
        }
    }

    if (outBlockPassCount != nullptr) {
        *outBlockPassCount = 1u + subPasses;
    }
    return totalRes;
}

// ============================================================================
// Pass 3: Stable Compaction
// ============================================================================

Result<uint32_t> KernelStableCompact(const StatePageBuffer& readPage, Span<const uint32_t> aliveBits,
                                     Span<const uint32_t> exclusivePrefix,
                                     Span<const ComputeParticleRecord> stagingRecords, uint64_t currentStep,
                                     StatePageBuffer& writePage) noexcept {
    if (!readPage.IsAllocated() || !writePage.IsAllocated()) {
        return Result<uint32_t>::Failure(MakeKernelError(ErrorCode::InvalidState, "pages not allocated", 30u));
    }
    if (readPage.Layout().layoutDigest != writePage.Layout().layoutDigest) {
        return Result<uint32_t>::Failure(
            MakeKernelError(ErrorCode::IncompatibleContent, "readPage and writePage layout mismatch", 31u));
    }

    const StatePageHeader readHdr = readPage.ReadHeader();
    const uint32_t prevAlive = readHdr.aliveCount;
    if (aliveBits.Size() != prevAlive || exclusivePrefix.Size() != prevAlive || stagingRecords.Size() != prevAlive) {
        return Result<uint32_t>::Failure(
            MakeKernelError(ErrorCode::InvalidArgument, "compaction input lengths do not match prevAlive", 32u));
    }

    writePage.ClearContents();

    uint32_t surviving = 0u;
    for (uint32_t i = 0u; i < prevAlive; ++i) {
        if (aliveBits[i] != 0u) {
            const uint32_t dst = exclusivePrefix[i];
            if (dst >= writePage.Layout().capacity) {
                return Result<uint32_t>::Failure(
                    MakeKernelError(ErrorCode::OutOfCapacity, "compaction destination index out of bounds", 33u));
            }
            writePage.WriteParticle(dst, stagingRecords[i]);
            if (dst + 1u > surviving) {
                surviving = dst + 1u;
            }
        }
    }

    StatePageHeader writeHdr{};
    writeHdr.aliveCount = surviving;
    writeHdr.capacity = writePage.Layout().capacity;
    writeHdr.SetNextBirthSeq(readHdr.NextBirthSeq());
    writeHdr.SetStepDropped(0u);
    writeHdr.SetSubstepIndex(currentStep);
    writeHdr.layoutRevision = writePage.Layout().layoutRevision;
    writePage.WriteHeader(writeHdr);
    return Result<uint32_t>::Success(surviving);
}

// ============================================================================
// Pass 4: Ordered Normal Emission
// ============================================================================

Result<void> PreflightBirthSequenceNoWrap(uint64_t currentNextBirthSeq, uint64_t upperBoundAccepted) noexcept {
    uint64_t endSeq = 0u;
    if (!CheckAddU64(currentNextBirthSeq, upperBoundAccepted, endSeq)) {
        return Result<void>::Failure(
            MakeKernelError(ErrorCode::Overflow, "64-bit birth sequence would wrap UINT64_MAX", 40u));
    }
    return Result<void>::Success();
}

Result<uint32_t> KernelNormalEmit(StatePageBuffer& writePage, Span<const ComputeSpawnRequest> requests,
                                  uint64_t currentStep, uint64_t& outDroppedThisStep) noexcept {
    outDroppedThisStep = 0u;
    if (!writePage.IsAllocated()) {
        return Result<uint32_t>::Failure(MakeKernelError(ErrorCode::InvalidState, "writePage not allocated", 41u));
    }

    StatePageHeader hdr = writePage.ReadHeader();
    if (hdr.aliveCount > writePage.Layout().capacity) {
        return Result<uint32_t>::Failure(MakeKernelError(ErrorCode::InvalidState, "corrupt aliveCount", 42u));
    }

    const uint32_t remaining = writePage.Layout().capacity - hdr.aliveCount;
    const uint64_t reqCount = static_cast<uint64_t>(requests.Size());
    const uint32_t toAccept = reqCount <= remaining ? static_cast<uint32_t>(reqCount) : remaining;
    const uint64_t dropped = reqCount - static_cast<uint64_t>(toAccept);

    const Result<void> wrapCheck = PreflightBirthSequenceNoWrap(hdr.NextBirthSeq(), toAccept);
    if (wrapCheck.IsErr()) {
        return Result<uint32_t>::Failure(wrapCheck.GetError());
    }

    uint64_t nextSeq = hdr.NextBirthSeq();
    for (uint32_t k = 0u; k < toAccept; ++k) {
        const ComputeSpawnRequest& req = requests[k];
        ComputeParticleRecord rec{};
        rec.position = req.position;
        rec.velocity = req.velocity;
        rec.lifetime = req.lifetime;
        rec.expireStepDelta = req.expireStepDelta;
        rec.birthSeq = nextSeq++;
        rec.rotation = req.rotation;
        rec.angularVelocity = req.angularVelocity;
        rec.size = req.size;
        rec.colorRGBA = req.colorRGBA;
        rec.birthStep = currentStep; // Age 0 at substep end; NOT integrated this substep!
        for (uint32_t c = 0u; c < 4u; ++c) {
            rec.custom1[c] = req.custom1[c];
            rec.custom2[c] = req.custom2[c];
        }
        writePage.WriteParticle(hdr.aliveCount + k, rec);
    }

    hdr.aliveCount += toAccept;
    hdr.SetNextBirthSeq(nextSeq);
    uint64_t totalStepDropped = 0u;
    if (!CheckAddU64(hdr.StepDropped(), dropped, totalStepDropped)) {
        return Result<uint32_t>::Failure(MakeKernelError(ErrorCode::Overflow, "stepDropped overflow", 43u));
    }
    hdr.SetStepDropped(totalStepDropped);
    hdr.SetSubstepIndex(currentStep);
    writePage.WriteHeader(hdr);

    outDroppedThisStep = dropped;
    return Result<uint32_t>::Success(toAccept);
}

// ============================================================================
// Pass 5: Bounded Sub-Emitter Cascade Collection & Emission
// ============================================================================

Result<uint32_t> KernelCascadeCollectAndEmit(Span<const ComputeDeathEvent> rawEvents, uint32_t targetChildEmitterId,
                                             const ComputeChildSpawnTemplate& childTemplate,
                                             const ComputeCascadeLimits& limits, uint64_t currentStep,
                                             AllocatorContext allocator, StatePageBuffer& childWritePage,
                                             ComputeCascadeStats& inOutStats) noexcept {
    if (!allocator.IsValid() || !childWritePage.IsAllocated()) {
        return Result<uint32_t>::Failure(
            MakeKernelError(ErrorCode::InvalidState, "invalid allocator or childWritePage", 50u));
    }
    if (rawEvents.IsEmpty()) {
        return Result<uint32_t>::Success(0u);
    }

    // Filter events targeting this child emitter and sort in canonical stable order:
    // (instanceOrder, parentEmitterId, parentBirthSeq, triggerOrder).
    Array<ComputeDeathEvent> sorted(allocator);
    if (!sorted.Reserve(rawEvents.Size())) {
        return Result<uint32_t>::Failure(MakeKernelError(ErrorCode::OutOfMemory, "cascade sort buffer reserve failed", 51u));
    }
    for (size_t i = 0u; i < rawEvents.Size(); ++i) {
        if (rawEvents[i].childEmitterId == targetChildEmitterId) {
            (void)sorted.TryPushBack(rawEvents[i]);
        }
    }
    if (sorted.IsEmpty()) {
        return Result<uint32_t>::Success(0u);
    }

    // Stable insertion sort (bounded small N; preserves ties cleanly without STL).
    for (size_t i = 1u; i < sorted.Size(); ++i) {
        const ComputeDeathEvent key = sorted[i];
        size_t j = i;
        while (j > 0u && DeathEventLess(key, sorted[j - 1u])) {
            sorted[j] = sorted[j - 1u];
            --j;
        }
        sorted[j] = key;
    }

    StatePageHeader hdr = childWritePage.ReadHeader();
    if (hdr.aliveCount > childWritePage.Layout().capacity) {
        return Result<uint32_t>::Failure(MakeKernelError(ErrorCode::InvalidState, "corrupt child aliveCount", 52u));
    }

    // Two-phase preflight-before-mutate: verify 64-bit birthSeq & stepDropped cannot overflow
    // BEFORE writing any particle to childWritePage or incrementing inOutStats.
    {
        uint32_t simAccepted = 0u;
        uint32_t simQuota = 0u;
        uint32_t simAlive = hdr.aliveCount;
        uint64_t simTotalSpawn = 0u;
        uint64_t simTotalDrop = 0u;
        for (size_t i = 0u; i < sorted.Size(); ++i) {
            const ComputeDeathEvent& ev = sorted[i];
            if (ev.childDepth > limits.maxDepth || simAccepted >= limits.maxQueueEvents ||
                simQuota >= limits.maxStepQuota) {
                continue;
            }
            ++simAccepted;
            ++simQuota;
            const uint32_t remaining = childWritePage.Layout().capacity - simAlive;
            const uint32_t toSpawn = ev.spawnCount <= remaining ? ev.spawnCount : remaining;
            const uint32_t poolDrop = ev.spawnCount - toSpawn;
            simAlive += toSpawn;
            if (!CheckAddU64(simTotalSpawn, toSpawn, simTotalSpawn) ||
                !CheckAddU64(simTotalDrop, poolDrop, simTotalDrop)) {
                return Result<uint32_t>::Failure(
                    MakeKernelError(ErrorCode::Overflow, "cascade preflight counter overflow", 53u));
            }
        }
        const Result<void> wrapCheck = PreflightBirthSequenceNoWrap(hdr.NextBirthSeq(), simTotalSpawn);
        if (wrapCheck.IsErr()) {
            return Result<uint32_t>::Failure(wrapCheck.GetError());
        }
        uint64_t stepDropCheck = 0u;
        if (!CheckAddU64(hdr.StepDropped(), simTotalDrop, stepDropCheck)) {
            return Result<uint32_t>::Failure(MakeKernelError(ErrorCode::Overflow, "child stepDropped overflow", 53u));
        }
    }

    uint32_t acceptedEvents = 0u;
    uint32_t stepQuotaUsed = 0u;
    uint32_t totalChildrenSpawned = 0u;
    uint64_t nextSeq = hdr.NextBirthSeq();
    uint64_t droppedPoolThisStep = 0u;

    for (size_t i = 0u; i < sorted.Size(); ++i) {
        const ComputeDeathEvent& ev = sorted[i];
        ++inOutStats.eventsCollected;

        if (ev.childDepth > limits.maxDepth) {
            ++inOutStats.droppedDepthCap;
            continue;
        }
        if (acceptedEvents >= limits.maxQueueEvents) {
            ++inOutStats.droppedQueueCap;
            continue;
        }
        if (stepQuotaUsed >= limits.maxStepQuota) {
            ++inOutStats.droppedStepQuota;
            continue;
        }

        ++acceptedEvents;
        ++stepQuotaUsed;
        ++inOutStats.eventsAccepted;

        const uint32_t remaining = childWritePage.Layout().capacity - hdr.aliveCount;
        const uint32_t toSpawn = ev.spawnCount <= remaining ? ev.spawnCount : remaining;
        const uint32_t poolDrop = ev.spawnCount - toSpawn;

        const Vec2 childVel(childTemplate.baseVelocity.x + ev.lastAliveVelocity.x * ev.inheritVelocity,
                            childTemplate.baseVelocity.y + ev.lastAliveVelocity.y * ev.inheritVelocity);

        for (uint32_t k = 0u; k < toSpawn; ++k) {
            ComputeParticleRecord rec{};
            rec.position = ev.lastAlivePosition;
            rec.velocity = childVel;
            rec.lifetime = childTemplate.lifetime;
            rec.expireStepDelta = childTemplate.expireStepDelta;
            rec.birthSeq = nextSeq++;
            rec.rotation = childTemplate.rotation;
            rec.angularVelocity = childTemplate.angularVelocity;
            rec.size = childTemplate.baseSize;
            rec.colorRGBA = childTemplate.baseColorRGBA;
            rec.birthStep = currentStep; // Child created at substep end, age 0; updated on NEXT substep!
            childWritePage.WriteParticle(hdr.aliveCount + k, rec);
        }

        hdr.aliveCount += toSpawn;
        totalChildrenSpawned += toSpawn;
        inOutStats.childrenSpawned += toSpawn;
        inOutStats.droppedPoolFull += poolDrop;
        droppedPoolThisStep += poolDrop;
    }

    hdr.SetNextBirthSeq(nextSeq);
    hdr.SetStepDropped(hdr.StepDropped() + droppedPoolThisStep);
    hdr.SetSubstepIndex(currentStep);
    childWritePage.WriteHeader(hdr);
    return Result<uint32_t>::Success(totalChildrenSpawned);
}

// ============================================================================
// Pass 6: Per-Viewport Visible List
// ============================================================================

Result<void> KernelBuildVisibleList(const StatePageBuffer& finalPage, const ComputeViewportRect2D& viewport,
                                    Vec2 localSpaceOffset, bool localSpace, uint64_t currentStep, float stepDt,
                                    ComputeVisibleSortMode sortMode, uint32_t workgroupSize, AllocatorContext allocator,
                                    ComputeVisibleListResult& outVisible) noexcept {
    outVisible.Clear();
    if (!finalPage.IsAllocated() || !allocator.IsValid()) {
        return Result<void>::Failure(MakeKernelError(ErrorCode::InvalidState, "finalPage or allocator invalid", 60u));
    }

    const StatePageHeader hdr = finalPage.ReadHeader();
    const uint32_t n = hdr.aliveCount <= finalPage.Layout().capacity ? hdr.aliveCount : finalPage.Layout().capacity;
    if (n == 0u) {
        return Result<void>::Success();
    }

    Array<uint32_t> visFlags(allocator);
    if (!ResizeArray(visFlags, n)) {
        return Result<void>::Failure(MakeKernelError(ErrorCode::OutOfMemory, "visible flags resize failed", 61u));
    }

    uint32_t culled = 0u;
    for (uint32_t i = 0u; i < n; ++i) {
        const ComputeParticleRecord p = finalPage.ReadParticle(i);
        const Vec2 worldPos = localSpace ? Vec2(p.position.x + localSpaceOffset.x, p.position.y + localSpaceOffset.y)
                                         : p.position;
        const float halfW = 0.5f * fabsf(p.size.x);
        const float halfH = 0.5f * fabsf(p.size.y);
        bool visible = true;
        if (viewport.enabled) {
            if ((worldPos.x + halfW) < viewport.minX || (worldPos.x - halfW) > viewport.maxX ||
                (worldPos.y + halfH) < viewport.minY || (worldPos.y - halfH) > viewport.maxY) {
                visible = false;
            }
        }
        visFlags[i] = visible ? 1u : 0u;
        if (!visible) {
            ++culled;
        }
    }

    Array<uint32_t> prefix(allocator);
    const Result<uint32_t> visTotalRes = KernelExclusivePrefixScan(visFlags.AsSpan(), workgroupSize, allocator, prefix);
    if (visTotalRes.IsErr()) {
        return Result<void>::Failure(visTotalRes.GetError());
    }
    const uint32_t visTotal = visTotalRes.Value();
    outVisible.culledCount = culled;

    if (visTotal == 0u) {
        outVisible.visibleCount = 0u;
        return Result<void>::Success();
    }

    if (!ResizeArray(outVisible.visibleIndices, visTotal)) {
        return Result<void>::Failure(MakeKernelError(ErrorCode::OutOfMemory, "visibleIndices resize failed", 62u));
    }
    for (uint32_t i = 0u; i < n; ++i) {
        if (visFlags[i] != 0u) {
            outVisible.visibleIndices[prefix[i]] = i;
        }
    }
    outVisible.visibleCount = visTotal;

    if (sortMode != ComputeVisibleSortMode::None && visTotal > 1u) {
        // Stable insertion sort preserving original order on equal keys (particle-compute.md §4.5).
        auto sortKey = [&](uint32_t slot) noexcept -> float {
            const ComputeParticleRecord p = finalPage.ReadParticle(slot);
            if (sortMode == ComputeVisibleSortMode::AgeAscending || sortMode == ComputeVisibleSortMode::AgeDescending) {
                const uint64_t d = currentStep >= p.birthStep ? (currentStep - p.birthStep) : 0u;
                return static_cast<float>(d) * stepDt;
            }
            // DepthBackToFront: use Y coordinate as deterministic 2D depth proxy when Z not present.
            return p.position.y;
        };

        for (uint32_t i = 1u; i < visTotal; ++i) {
            const uint32_t slot = outVisible.visibleIndices[i];
            const float key = sortKey(slot);
            uint32_t j = i;
            while (j > 0u) {
                const float prevKey = sortKey(outVisible.visibleIndices[j - 1u]);
                const bool swapNeeded =
                    (sortMode == ComputeVisibleSortMode::AgeDescending) ? (key > prevKey) : (key < prevKey);
                if (!swapNeeded) {
                    break;
                }
                outVisible.visibleIndices[j] = outVisible.visibleIndices[j - 1u];
                --j;
            }
            outVisible.visibleIndices[j] = slot;
        }
    }

    return Result<void>::Success();
}

// ============================================================================
// Direct & Indirect Draw Descriptors and Preflight Validation
// ============================================================================

ComputeDirectDrawDescriptor BuildComputeDirectDrawDescriptor(
    const ComputeOutputCommonKey& key, rhi::BufferHandle stateBuf, uint64_t stateOffset, uint64_t stateSize,
    uint64_t stateTotalBytes, rhi::BufferHandle visibleBuf, uint64_t visibleOffset, uint64_t visibleSize,
    uint64_t visibleTotalBytes, uint32_t emitterCapacity, uint32_t visibleCount,
    bool hasStateWriteToVsReadBarrier) noexcept {
    ComputeDirectDrawDescriptor desc{};
    desc.key = key;
    desc.statePageBuffer = stateBuf;
    desc.statePageOffsetBytes = stateOffset;
    desc.statePageSizeBytes = stateSize;
    desc.stateBufferTotalBytes = stateTotalBytes;
    desc.visibleIndexBuffer = visibleBuf;
    desc.visibleOffsetBytes = visibleOffset;
    desc.visibleSizeBytes = visibleSize;
    desc.visibleBufferTotalBytes = visibleTotalBytes;
    desc.indexCountPerInstance = 6u;
    desc.drawInstanceUpperBound = emitterCapacity;
    desc.gpuValidCount = visibleCount <= emitterCapacity ? visibleCount : emitterCapacity;
    desc.emptyInstanceVertexCost =
        desc.drawInstanceUpperBound > desc.gpuValidCount ? (desc.drawInstanceUpperBound - desc.gpuValidCount) : 0u;
    desc.hasStateWriteToVsReadBarrier = hasStateWriteToVsReadBarrier;
    return desc;
}

ComputeIndirectDrawDescriptor BuildComputeIndirectDrawDescriptor(
    const ComputeDirectDrawDescriptor& direct, rhi::BufferHandle indirectBuf, uint64_t indirectOffset,
    uint64_t indirectTotalBytes, uint32_t visibleCapacity, uint32_t requestedVisibleCount,
    bool hasComputeToIndirectBarrier) noexcept {
    ComputeIndirectDrawDescriptor desc{};
    desc.direct = direct;
    desc.indirectArgsBuffer = indirectBuf;
    desc.indirectArgsOffsetBytes = indirectOffset;
    desc.indirectArgsRangeBytes = sizeof(DrawIndexedIndirectArgs);
    desc.indirectBufferTotalBytes = indirectTotalBytes;
    desc.visibleCapacity = visibleCapacity;

    // Clamp instanceCount to visibleCapacity and report overflow independently.
    // Explicitly write 0 when zero visible (never reuse stale non-zero count).
    uint32_t clampedCount = requestedVisibleCount;
    if (requestedVisibleCount > visibleCapacity) {
        clampedCount = visibleCapacity;
        desc.visibleOverflowCount = requestedVisibleCount - visibleCapacity;
    } else {
        desc.visibleOverflowCount = 0u;
    }

    desc.args.indexCount = direct.indexCountPerInstance;
    desc.args.instanceCount = clampedCount;
    desc.args.firstIndex = 0u;
    desc.args.vertexOffset = 0;  // Fixed 0 in v1 (particle-compute.md §5)
    desc.args.firstInstance = 0u; // Fixed 0 in v1
    desc.hasComputeToIndirectBarrier = hasComputeToIndirectBarrier;
    return desc;
}

Result<void> PreflightComputeDirectDraw(const ComputeDirectDrawDescriptor& desc, const ComputeDeviceCapabilities& caps,
                                        uint64_t expectedLayoutDigest) noexcept {
    if (!caps.supportsDirectInstancedComputeDraw) {
        return Result<void>::Failure(
            MakeKernelError(ErrorCode::UnsupportedPlatform, "direct instanced compute draw not verified on device", 70u));
    }
    if (desc.key.deviceGeneration == 0u || desc.key.deviceGeneration != caps.deviceGeneration) {
        return Result<void>::Failure(
            MakeKernelError(ErrorCode::VersionMismatch, "compute draw deviceGeneration mismatch", 71u));
    }
    if (desc.key.layoutDigest == 0u || desc.key.layoutDigest != expectedLayoutDigest) {
        return Result<void>::Failure(
            MakeKernelError(ErrorCode::IncompatibleContent, "compute draw layoutDigest mismatch", 72u));
    }
    if (!desc.statePageBuffer.IsValid() || !desc.visibleIndexBuffer.IsValid()) {
        return Result<void>::Failure(
            MakeKernelError(ErrorCode::InvalidHandle, "invalid statePage or visibleIndex buffer handle", 73u));
    }
    if (!desc.hasStateWriteToVsReadBarrier) {
        return Result<void>::Failure(
            MakeKernelError(ErrorCode::InvalidState, "missing Compute StorageWrite -> VertexShader StorageRead barrier", 74u));
    }
    const uint64_t align = caps.minStorageBufferOffsetAlignment > 0u ? caps.minStorageBufferOffsetAlignment : 256u;
    if ((desc.statePageOffsetBytes % align) != 0u || (desc.visibleOffsetBytes % align) != 0u) {
        return Result<void>::Failure(
            MakeKernelError(ErrorCode::InvalidAlignment, "storage buffer offset violates device alignment", 75u));
    }
    if (desc.statePageSizeBytes < kStatePageHeaderBytes ||
        !CheckByteRangeU64(desc.stateBufferTotalBytes, desc.statePageOffsetBytes, desc.statePageSizeBytes)) {
        return Result<void>::Failure(
            MakeKernelError(ErrorCode::OutOfCapacity, "statePage buffer range out of bounds", 76u));
    }
    if (desc.visibleSizeBytes == 0u ||
        !CheckByteRangeU64(desc.visibleBufferTotalBytes, desc.visibleOffsetBytes, desc.visibleSizeBytes)) {
        return Result<void>::Failure(
            MakeKernelError(ErrorCode::OutOfCapacity, "visibleIndex buffer range out of bounds", 77u));
    }
    if (desc.drawInstanceUpperBound == 0u || desc.drawInstanceUpperBound > caps.maxDrawInstances) {
        return Result<void>::Failure(
            MakeKernelError(ErrorCode::OutOfCapacity, "direct draw instance upper bound invalid or exceeds limit", 78u));
    }
    return Result<void>::Success();
}

Result<void> PreflightComputeIndirectDraw(const ComputeIndirectDrawDescriptor& desc,
                                          const ComputeDeviceCapabilities& caps,
                                          uint64_t expectedLayoutDigest) noexcept {
    if (!caps.supportsSingleDrawIndexedIndirect) {
        return Result<void>::Failure(
            MakeKernelError(ErrorCode::UnsupportedPlatform, "single DrawIndexedIndirect not supported on device", 80u));
    }
    const Result<void> directCheck = PreflightComputeDirectDraw(desc.direct, caps, expectedLayoutDigest);
    if (directCheck.IsErr()) {
        return directCheck;
    }
    if (!desc.indirectArgsBuffer.IsValid()) {
        return Result<void>::Failure(
            MakeKernelError(ErrorCode::InvalidHandle, "invalid indirectArgsBuffer handle", 81u));
    }
    if (!desc.hasComputeToIndirectBarrier) {
        return Result<void>::Failure(
            MakeKernelError(ErrorCode::InvalidState, "missing Compute StorageWrite -> IndirectRead barrier", 82u));
    }
    if ((desc.indirectArgsOffsetBytes % 4u) != 0u) {
        return Result<void>::Failure(
            MakeKernelError(ErrorCode::InvalidAlignment, "indirectArgsOffsetBytes must be 4-byte aligned", 83u));
    }
    if (desc.indirectArgsRangeBytes != sizeof(DrawIndexedIndirectArgs) ||
        !CheckByteRangeU64(desc.indirectBufferTotalBytes, desc.indirectArgsOffsetBytes, desc.indirectArgsRangeBytes)) {
        return Result<void>::Failure(
            MakeKernelError(ErrorCode::OutOfCapacity, "20-byte indirect args range out of bounds", 84u));
    }
    if (desc.args.vertexOffset != 0 || desc.args.firstInstance != 0u) {
        return Result<void>::Failure(
            MakeKernelError(ErrorCode::InvalidArgument, "indirect vertexOffset and firstInstance must be 0 in v1", 85u));
    }
    if (desc.args.instanceCount > desc.visibleCapacity) {
        return Result<void>::Failure(
            MakeKernelError(ErrorCode::OutOfCapacity, "indirect instanceCount exceeds visibleCapacity", 86u));
    }
    return Result<void>::Success();
}

// ============================================================================
// Wave 3 GPU Compute Shader Feature Parity: Validation, Packing & Reference Math
// ============================================================================

Result<void> ValidateComputeDynamicOverrides(const ComputeDynamicOverrides& overrides) noexcept {
    if ((overrides.simSpaceFlags & ~static_cast<uint32_t>(ComputeSimFlag_AllKnown)) != 0u) {
        return Result<void>::Failure(
            MakeKernelError(ErrorCode::InvalidArgument, "unknown bits in ComputeDynamicOverrides::simSpaceFlags", 90u));
    }
    if (isfinite(overrides.uniformScale) == 0 || !(overrides.uniformScale > 0.0f)) {
        return Result<void>::Failure(
            MakeKernelError(ErrorCode::InvalidArgument, "uniformScale must be finite and > 0", 91u));
    }
    if (isfinite(overrides.emissionRateScale) == 0 || overrides.emissionRateScale < 0.0f) {
        return Result<void>::Failure(
            MakeKernelError(ErrorCode::InvalidArgument, "emissionRateScale must be finite and >= 0", 92u));
    }
    if (isfinite(overrides.localSpaceOrigin.x) == 0 || isfinite(overrides.localSpaceOrigin.y) == 0) {
        return Result<void>::Failure(
            MakeKernelError(ErrorCode::InvalidArgument, "localSpaceOrigin must be finite", 93u));
    }
    return Result<void>::Success();
}

Result<void> ValidateComputeStretchBillboard(const ComputeStretchBillboardConfig& config) noexcept {
    if (!config.enabled) {
        return Result<void>::Success();
    }
    if (isfinite(config.lengthScale) == 0 || config.lengthScale < 0.0f) {
        return Result<void>::Failure(
            MakeKernelError(ErrorCode::InvalidArgument, "stretch lengthScale must be finite and >= 0", 94u));
    }
    if (isfinite(config.speedScale) == 0 || config.speedScale < 0.0f) {
        return Result<void>::Failure(
            MakeKernelError(ErrorCode::InvalidArgument, "stretch speedScale must be finite and >= 0", 95u));
    }
    if (isfinite(config.maxStretch) == 0 || config.maxStretch < 0.0f) {
        return Result<void>::Failure(
            MakeKernelError(ErrorCode::InvalidArgument, "stretch maxStretch must be finite and >= 0", 96u));
    }
    return Result<void>::Success();
}

Result<void> ValidateComputeFlipbook(const ComputeFlipbookConfig& config) noexcept {
    if (config.cols == 0u || config.rows == 0u) {
        return Result<void>::Failure(
            MakeKernelError(ErrorCode::InvalidArgument, "flipbook cols and rows must be > 0", 97u));
    }
    const uint32_t totalCells = static_cast<uint32_t>(config.cols) * static_cast<uint32_t>(config.rows);
    if (config.frameCount == 0u || static_cast<uint32_t>(config.frameCount) > totalCells) {
        return Result<void>::Failure(
            MakeKernelError(ErrorCode::InvalidArgument, "flipbook frameCount out of atlas range", 98u));
    }
    if (static_cast<uint32_t>(config.startFrame) >= totalCells) {
        return Result<void>::Failure(
            MakeKernelError(ErrorCode::InvalidArgument, "flipbook startFrame out of atlas range", 99u));
    }
    if (isfinite(config.fps) == 0 || config.fps < 0.0f) {
        return Result<void>::Failure(
            MakeKernelError(ErrorCode::InvalidArgument, "flipbook fps must be finite and >= 0", 100u));
    }
    return Result<void>::Success();
}

uint32_t ScaleComputeSpawnCount(uint32_t baseCount, float emissionRateScale, bool rateScaleEnabled) noexcept {
    if (!rateScaleEnabled || baseCount == 0u) {
        return baseCount;
    }
    if (isfinite(emissionRateScale) == 0 || !(emissionRateScale > 0.0f)) {
        return 0u;
    }
    if (emissionRateScale >= 1.0f) {
        return baseCount;
    }
    const float scaled = floorf(static_cast<float>(baseCount) * emissionRateScale + 1e-5f);
    if (!(scaled > 0.0f)) {
        return 0u;
    }
    const uint32_t asU32 = static_cast<uint32_t>(scaled);
    return asU32 <= baseCount ? asU32 : baseCount;
}

uint32_t ModulateComputeColorRGBA8(uint32_t baseRGBA, uint32_t tintRGBA) noexcept {
    const float br = static_cast<float>(baseRGBA & 0xFFu) / 255.0f;
    const float bg = static_cast<float>((baseRGBA >> 8u) & 0xFFu) / 255.0f;
    const float bb = static_cast<float>((baseRGBA >> 16u) & 0xFFu) / 255.0f;
    const float ba = static_cast<float>((baseRGBA >> 24u) & 0xFFu) / 255.0f;

    const float tr = static_cast<float>(tintRGBA & 0xFFu) / 255.0f;
    const float tg = static_cast<float>((tintRGBA >> 8u) & 0xFFu) / 255.0f;
    const float tb = static_cast<float>((tintRGBA >> 16u) & 0xFFu) / 255.0f;
    const float ta = static_cast<float>((tintRGBA >> 24u) & 0xFFu) / 255.0f;

    auto toByte = [](float v) noexcept -> uint32_t {
        const float scaled = Clamp01(v) * 255.0f + 0.5f;
        if (scaled >= 255.0f) {
            return 255u;
        }
        return scaled > 0.0f ? static_cast<uint32_t>(scaled) : 0u;
    };

    return toByte(br * tr) | (toByte(bg * tg) << 8u) | (toByte(bb * tb) << 16u) | (toByte(ba * ta) << 24u);
}

Result<void> PackComputeSimUniforms(
    const ComputeEmitterSimParams& params, const ComputeDynamicOverrides& overrides, uint32_t capacity,
    uint64_t substepIndex, uint32_t workgroupSize, uint32_t flags, uint32_t spawnRequestCount, uint32_t blockCount,
    const ComputeViewportRect2D& viewport, ComputeSimUniformsGpu& outUniforms,
    const ComputeCascadeLevelDispatchParams* cascadeLevel) noexcept {
    if (capacity == 0u || !IsPowerOfTwoU32(workgroupSize)) {
        return Result<void>::Failure(
            MakeKernelError(ErrorCode::InvalidArgument, "capacity must be > 0 and workgroupSize power of two", 101u));
    }
    if (isfinite(params.stepDt) == 0 || params.stepDt < 0.0f || isfinite(params.drag) == 0 || params.drag < 0.0f ||
        isfinite(params.speedLimit) == 0 || params.speedLimit < 0.0f || isfinite(params.gravity.x) == 0 ||
        isfinite(params.gravity.y) == 0) {
        return Result<void>::Failure(
            MakeKernelError(ErrorCode::InvalidArgument, "invalid ComputeEmitterSimParams for uniform packing", 102u));
    }
    const Result<void> ovValid = ValidateComputeDynamicOverrides(overrides);
    if (ovValid.IsErr()) {
        return ovValid;
    }

    if (cascadeLevel != nullptr) {
        if (cascadeLevel->cascadeDepth == 0u || cascadeLevel->cascadeDepth > kComputeMaxCascadeLevels) {
            return Result<void>::Failure(
                MakeKernelError(ErrorCode::QuotaExceeded, "cascadeLevel depth must be in [1, 2]", 103u));
        }
        if (cascadeLevel->childEmitterId == 0u || isfinite(cascadeLevel->inheritVelocity) == 0) {
            return Result<void>::Failure(
                MakeKernelError(ErrorCode::InvalidArgument, "invalid cascadeLevel emitter or inheritVelocity", 104u));
        }
    }

    ComputeSimUniformsGpu u{};
    u.capacity = capacity;
    u.substepLow = static_cast<uint32_t>(substepIndex & 0xFFFFFFFFu);
    u.substepHigh = static_cast<uint32_t>((substepIndex >> 32u) & 0xFFFFFFFFu);
    u.workgroupSize = workgroupSize;
    u.stepDt = params.stepDt;
    u.drag = params.drag;
    u.speedLimit = params.speedLimit;
    u.flags = flags;
    u.gravityX = params.gravity.x;
    u.gravityY = params.gravity.y;
    u.viewportMinX = viewport.minX;
    u.viewportMinY = viewport.minY;
    u.viewportMaxX = viewport.maxX;
    u.viewportMaxY = viewport.maxY;
    u.emitterId = params.emitterId;
    u.playGeneration = params.playGeneration;
    u.spawnRequestCount = spawnRequestCount;
    u.blockCount = blockCount > 0u ? blockCount : 1u;
    u.pad1 = 0u;
    u.pad2 = 0u;

    uint32_t simFlags = overrides.simSpaceFlags;
    if (overrides.tintColorRGBA != 0xFFFFFFFFu) {
        simFlags |= ComputeSimFlag_TintOverride;
    }
    if (overrides.uniformScale != 1.0f) {
        simFlags |= ComputeSimFlag_UniformScaleOverride;
    }
    if (overrides.emissionRateScale != 1.0f) {
        simFlags |= ComputeSimFlag_EmissionRateScaleOverride;
    }
    u.tintColorRGBA = overrides.tintColorRGBA;
    u.uniformScale = overrides.uniformScale;
    u.emissionRateScale = overrides.emissionRateScale;
    u.localSpaceOriginX = overrides.localSpaceOrigin.x;
    u.localSpaceOriginY = overrides.localSpaceOrigin.y;

    if (cascadeLevel != nullptr) {
        simFlags |= ComputeSimFlag_CascadeEnabled;
        u.cascadeDepth = cascadeLevel->cascadeDepth;
        u.cascadeMaxDepth = kComputeMaxCascadeLevels;
        u.cascadeSpawnCount = cascadeLevel->spawnCountPerDeath;
        u.cascadeMaxFanOut =
            cascadeLevel->effectiveFanOutCap > 0u ? cascadeLevel->effectiveFanOutCap : kComputeDefaultMaxCascadeFanOutPerStep;
        u.cascadeChildEmitterId = cascadeLevel->childEmitterId;
        u.cascadeInheritVel = cascadeLevel->inheritVelocity;
        u.spawnRequestCount = cascadeLevel->boundedDeathEventCount;
    } else {
        u.cascadeDepth = params.cascadeDepth;
        u.cascadeMaxDepth = kComputeMaxCascadeLevels;
        u.cascadeSpawnCount = params.deathSpawnCount;
        u.cascadeMaxFanOut = kComputeDefaultMaxCascadeFanOutPerStep;
        u.cascadeChildEmitterId = params.deathChildEmitterId;
        u.cascadeInheritVel = params.deathInheritVelocity;
        if (params.emitDeathEvents && params.deathChildEmitterId != 0u && params.deathSpawnCount > 0u) {
            simFlags |= ComputeSimFlag_CascadeEnabled;
        }
    }
    u.simSpaceFlags = simFlags;

    outUniforms = u;
    return Result<void>::Success();
}

Result<void> PackComputeDrawUniforms(
    const ComputeViewportRect2D& viewport, bool useVisibleIndices, uint32_t visibleCountOverride, uint64_t substepIndex,
    float stepDt, uint32_t emitterId, uint64_t instanceSeed, const ComputeDynamicOverrides& overrides,
    const ComputeStretchBillboardConfig& stretch, const ComputeFlipbookConfig& flipbook,
    ComputeDrawUniformsGpu& outUniforms) noexcept {
    if (isfinite(viewport.minX) == 0 || isfinite(viewport.minY) == 0 || isfinite(viewport.maxX) == 0 ||
        isfinite(viewport.maxY) == 0 || isfinite(stepDt) == 0 || stepDt < 0.0f) {
        return Result<void>::Failure(
            MakeKernelError(ErrorCode::InvalidArgument, "invalid viewport or stepDt for ComputeDrawUniforms", 105u));
    }
    const float vpW = viewport.maxX - viewport.minX;
    const float vpH = viewport.maxY - viewport.minY;
    if (!(vpW > 0.0f) || !(vpH > 0.0f)) {
        return Result<void>::Failure(
            MakeKernelError(ErrorCode::InvalidArgument, "viewport width and height must be > 0", 106u));
    }

    const Result<void> ovValid = ValidateComputeDynamicOverrides(overrides);
    if (ovValid.IsErr()) {
        return ovValid;
    }
    const Result<void> stretchValid = ValidateComputeStretchBillboard(stretch);
    if (stretchValid.IsErr()) {
        return stretchValid;
    }
    const Result<void> fbValid = ValidateComputeFlipbook(flipbook);
    if (fbValid.IsErr()) {
        return fbValid;
    }

    ComputeDrawUniformsGpu u{};
    u.viewportOriginX = viewport.minX;
    u.viewportOriginY = viewport.minY;
    u.viewportSizeX = vpW;
    u.viewportSizeY = vpH;
    u.useVisibleIndices = useVisibleIndices ? 1u : 0u;
    u.visibleCountOverride = visibleCountOverride;
    u.substepLow = static_cast<uint32_t>(substepIndex & 0xFFFFFFFFu);

    uint32_t drawFlags = ComputeDrawFeature_None;
    if (overrides.tintColorRGBA != 0xFFFFFFFFu || (overrides.simSpaceFlags & ComputeSimFlag_TintOverride) != 0u) {
        drawFlags |= ComputeDrawFeature_TintOverride;
    }
    if (overrides.uniformScale != 1.0f || (overrides.simSpaceFlags & ComputeSimFlag_UniformScaleOverride) != 0u) {
        drawFlags |= ComputeDrawFeature_UniformScale;
    }
    if ((overrides.simSpaceFlags & ComputeSimSpace_Local) != 0u) {
        drawFlags |= ComputeDrawFeature_LocalSpace;
    }

    u.tintColorRGBA = overrides.tintColorRGBA;
    u.uniformScale = overrides.uniformScale;
    u.emissionRateScale = overrides.emissionRateScale;
    u.simSpaceFlags = overrides.simSpaceFlags;
    u.localSpaceOriginX = overrides.localSpaceOrigin.x;
    u.localSpaceOriginY = overrides.localSpaceOrigin.y;

    if (stretch.enabled) {
        drawFlags |= ComputeDrawFeature_VelocityStretch;
        u.stretchLengthScale = stretch.lengthScale;
        u.stretchSpeedScale = stretch.speedScale;
        u.stretchMaxStretch = stretch.maxStretch;
    } else {
        u.stretchLengthScale = 1.0f;
        u.stretchSpeedScale = 0.0f;
        u.stretchMaxStretch = 0.0f;
    }

    const bool fbActive = (flipbook.cols > 1u || flipbook.rows > 1u);
    u.flipbookColsRows = static_cast<uint32_t>(flipbook.cols) | (static_cast<uint32_t>(flipbook.rows) << 16u);
    u.flipbookFramesStart =
        static_cast<uint32_t>(flipbook.frameCount) | (static_cast<uint32_t>(flipbook.startFrame) << 16u);
    u.flipbookFps = flipbook.fps;
    u.stepDt = stepDt;
    if (fbActive) {
        drawFlags |= ComputeDrawFeature_Flipbook;
        if (flipbook.loop) {
            drawFlags |= ComputeDrawFeature_FlipbookLoop;
        }
        if (flipbook.fps > 0.0f) {
            drawFlags |= ComputeDrawFeature_FlipbookUseFps;
        }
        if (flipbook.randomStartFrame) {
            drawFlags |= ComputeDrawFeature_FlipbookRandomStart;
        }
    }

    u.drawFeatureFlags = drawFlags;
    u.emitterId = emitterId;
    u.instanceSeedLow = static_cast<uint32_t>(instanceSeed & 0xFFFFFFFFu);
    u.instanceSeedHigh = static_cast<uint32_t>((instanceSeed >> 32u) & 0xFFFFFFFFu);

    outUniforms = u;
    return Result<void>::Success();
}

Result<void> BuildTwoLevelCascadeDispatchPlan(Span<const ComputeCascadeLevelInput> levelInputs,
                                              const ComputeCascadeDispatchLimits& limits,
                                              ComputeCascadeDispatchPlan& outPlan) noexcept {
    outPlan = ComputeCascadeDispatchPlan{};
    if (limits.maxDepth == 0u || limits.maxDepth > kComputeMaxCascadeLevels) {
        return Result<void>::Failure(
            MakeKernelError(ErrorCode::QuotaExceeded, "cascade maxDepth must be in [1, 2]", 110u));
    }
    if (!IsPowerOfTwoU32(limits.workgroupSizeX)) {
        return Result<void>::Failure(
            MakeKernelError(ErrorCode::InvalidArgument, "cascade workgroupSizeX must be power of two", 111u));
    }
    if (limits.maxQueueEventsPerLevel == 0u || limits.maxQueueEventsPerLevel > kMaxPendingDeathEvents) {
        return Result<void>::Failure(
            MakeKernelError(ErrorCode::InvalidArgument, "cascade maxQueueEventsPerLevel must be in [1, 64]", 112u));
    }
    if (levelInputs.Size() > kComputeMaxCascadeLevels) {
        return Result<void>::Failure(
            MakeKernelError(ErrorCode::QuotaExceeded, "cascade dispatch supports at most 2 levels", 113u));
    }

    uint8_t prevDepth = 0u;
    uint32_t remainingTotalFanOut = limits.maxTotalFanOutPerStep;

    for (size_t i = 0u; i < levelInputs.Size(); ++i) {
        const ComputeCascadeLevelInput& in = levelInputs[i];
        if (in.cascadeDepth == 0u) {
            return Result<void>::Failure(
                MakeKernelError(ErrorCode::InvalidArgument, "cascade level depth must be >= 1", 114u));
        }
        if (in.cascadeDepth > limits.maxDepth) {
            return Result<void>::Failure(
                MakeKernelError(ErrorCode::QuotaExceeded, "cascade level depth exceeds maxDepth (2-level cap)", 115u));
        }
        if (in.cascadeDepth <= prevDepth) {
            return Result<void>::Failure(
                MakeKernelError(ErrorCode::InvalidArgument, "cascade levels must be strictly increasing (1 then 2)", 116u));
        }
        if (in.parentEmitterId == 0u || in.childEmitterId == 0u || in.parentEmitterId == in.childEmitterId) {
            return Result<void>::Failure(
                MakeKernelError(ErrorCode::InvalidArgument, "invalid parent/child emitter ids in cascade level", 117u));
        }
        if (isfinite(in.inheritVelocity) == 0) {
            return Result<void>::Failure(
                MakeKernelError(ErrorCode::InvalidArgument, "cascade inheritVelocity must be finite", 118u));
        }
        prevDepth = in.cascadeDepth;

        const uint32_t boundedEvents =
            in.incomingDeathEventCount <= limits.maxQueueEventsPerLevel ? in.incomingDeathEventCount
                                                                        : limits.maxQueueEventsPerLevel;
        const uint32_t droppedEvents = in.incomingDeathEventCount - boundedEvents;

        uint64_t rawRequested = 0u;
        if (!CheckMulU64(static_cast<uint64_t>(boundedEvents), static_cast<uint64_t>(in.spawnCountPerDeath),
                         rawRequested)) {
            rawRequested = UINT64_MAX;
        }

        const uint32_t effectiveFanOutCap =
            limits.maxFanOutPerLevel <= remainingTotalFanOut ? limits.maxFanOutPerLevel : remainingTotalFanOut;
        const uint32_t fanOutClamped =
            rawRequested <= static_cast<uint64_t>(effectiveFanOutCap) ? static_cast<uint32_t>(rawRequested)
                                                                      : effectiveFanOutCap;
        const uint64_t droppedFanOut =
            rawRequested > static_cast<uint64_t>(fanOutClamped) ? (rawRequested - static_cast<uint64_t>(fanOutClamped)) : 0u;

        const uint32_t accepted =
            fanOutClamped <= in.childRemainingCapacity ? fanOutClamped : in.childRemainingCapacity;
        const uint32_t droppedPool = fanOutClamped - accepted;
        const uint32_t groupsX = ComputeWorkgroupCount(accepted, limits.workgroupSizeX);

        ComputeCascadeLevelDispatchParams lvl{};
        lvl.cascadeDepth = in.cascadeDepth;
        lvl.parentEmitterId = in.parentEmitterId;
        lvl.childEmitterId = in.childEmitterId;
        lvl.boundedDeathEventCount = boundedEvents;
        lvl.spawnCountPerDeath = in.spawnCountPerDeath;
        lvl.effectiveFanOutCap = effectiveFanOutCap;
        lvl.childRemainingCapacity = in.childRemainingCapacity;
        lvl.workgroupSizeX = limits.workgroupSizeX;
        lvl.inheritVelocity = in.inheritVelocity;
        lvl.rawRequestedChildren = rawRequested;
        lvl.fanOutClampedChildren = fanOutClamped;
        lvl.acceptedChildren = accepted;
        lvl.droppedQueueEvents = droppedEvents;
        lvl.droppedFanOutChildren = droppedFanOut;
        lvl.droppedPoolFullChildren = droppedPool;
        lvl.dispatchGroupsX = groupsX;
        lvl.clamped = (droppedEvents > 0u || droppedFanOut > 0u || droppedPool > 0u);

        outPlan.levels[i] = lvl;
        outPlan.levelCount = static_cast<uint32_t>(i + 1u);
        outPlan.totalAcceptedChildren += accepted;
        outPlan.totalDroppedFanOutChildren += droppedFanOut;
        outPlan.totalDroppedPoolFullChildren += droppedPool;
        outPlan.totalDispatchGroups += groupsX;
        if (lvl.clamped) {
            outPlan.anyLevelClamped = true;
        }

        remainingTotalFanOut = (fanOutClamped <= remainingTotalFanOut) ? (remainingTotalFanOut - fanOutClamped) : 0u;
    }

    return Result<void>::Success();
}

ComputeDispatchRecord BuildCascadeLevelDispatchRecord(const ComputeCascadeLevelDispatchParams& level,
                                                      uint32_t groupId, uint64_t substepIndex) noexcept {
    ComputeDispatchRecord rec{};
    rec.passKind = ComputeKernelPassKind::CascadeEmit;
    rec.groupId = groupId;
    rec.emitterId = level.childEmitterId;
    rec.workgroupSizeX = level.workgroupSizeX;
    rec.dispatchGroupsX = level.dispatchGroupsX;
    rec.activeItems = level.acceptedChildren;
    rec.outsideRenderPass = true;
    rec.substepIndex = substepIndex;
    return rec;
}

ComputeStretchEvalResult EvaluateComputeStretchBillboard(
    Vec2 baseSize, Vec2 velocity, float fallbackRotationRad, float uniformScale,
    const ComputeStretchBillboardConfig& config) noexcept {
    ComputeStretchEvalResult res{};
    const float safeScale = (isfinite(uniformScale) != 0 && uniformScale > 0.0f) ? uniformScale : 1.0f;
    res.effectiveSize = Vec2(baseSize.x * safeScale, baseSize.y * safeScale);

    if (!config.enabled) {
        res.stretchFactor = 1.0f;
        res.axisCos = cosf(fallbackRotationRad);
        res.axisSin = sinf(fallbackRotationRad);
        res.velocityAligned = false;
        return res;
    }

    const float speedSq = velocity.x * velocity.x + velocity.y * velocity.y;
    const float speed = (isfinite(speedSq) != 0 && speedSq > 0.0f) ? sqrtf(speedSq) : 0.0f;
    float stretch = config.lengthScale + speed * config.speedScale;
    if (config.maxStretch > 0.0f && stretch > config.maxStretch) {
        stretch = config.maxStretch;
    }
    if (!(stretch > 0.0f)) {
        stretch = 0.0f;
    }

    res.stretchFactor = stretch;
    res.effectiveSize.x *= stretch;
    if (speed > 1e-5f) {
        res.axisCos = velocity.x / speed;
        res.axisSin = velocity.y / speed;
        res.velocityAligned = true;
    } else {
        res.axisCos = cosf(fallbackRotationRad);
        res.axisSin = sinf(fallbackRotationRad);
        res.velocityAligned = false;
    }
    return res;
}

ComputeFlipbookEvalResult EvaluateComputeFlipbook(const ComputeFlipbookConfig& config, float ageSec,
                                                  float normalizedAge, uint64_t instanceSeed,
                                                  uint32_t emitterId, uint64_t birthSeq) noexcept {
    ComputeFlipbookEvalResult out{};
    if (config.cols == 0u || config.rows == 0u || (config.cols == 1u && config.rows == 1u)) {
        return out;
    }

    const uint32_t cols = config.cols;
    const uint32_t rows = config.rows;
    const uint32_t totalCells = cols * rows;
    const uint32_t effStart =
        static_cast<uint32_t>(config.startFrame) < totalCells ? static_cast<uint32_t>(config.startFrame)
                                                              : (totalCells - 1u);
    const uint32_t maxAvail = totalCells - effStart;
    uint32_t effFrames =
        (config.frameCount == 0u || static_cast<uint32_t>(config.frameCount) > maxAvail)
            ? maxAvail
            : static_cast<uint32_t>(config.frameCount);
    if (effFrames == 0u) {
        effFrames = 1u;
    }

    uint32_t rndOffset = 0u;
    if (config.randomStartFrame) {
        const uint32_t h =
            ComputeChannelRandomU32(instanceSeed, static_cast<uint64_t>(emitterId), birthSeq,
                                    kComputeRngChannelFlipbookStart);
        rndOffset = h % effFrames;
    }

    uint32_t rawFrame = 0u;
    if (config.fps > 0.0f && isfinite(config.fps) != 0) {
        const float safeAge = (isfinite(ageSec) != 0 && ageSec > 0.0f) ? ageSec : 0.0f;
        const float rawF = floorf(safeAge * config.fps);
        rawFrame = rawF > 0.0f ? static_cast<uint32_t>(rawF) : 0u;
    } else {
        const float clampedU = Clamp01(normalizedAge);
        const uint32_t idx = static_cast<uint32_t>(floorf(clampedU * static_cast<float>(effFrames)));
        rawFrame = idx < effFrames ? idx : (effFrames - 1u);
    }

    const uint32_t combined = rndOffset + rawFrame;
    const uint32_t localFrame =
        config.loop ? (combined % effFrames) : (combined < effFrames ? combined : (effFrames - 1u));
    const uint32_t cell = effStart + localFrame;
    const uint32_t col = cell % cols;
    const uint32_t row = cell / cols;

    const float invCols = 1.0f / static_cast<float>(cols);
    const float invRows = 1.0f / static_cast<float>(rows);

    out.active = true;
    out.frameIndex = localFrame;
    out.cellIndex = cell;
    out.col = col;
    out.row = row;
    out.uvMin = Vec2(static_cast<float>(col) * invCols, static_cast<float>(row) * invRows);
    out.uvMax = Vec2(static_cast<float>(col + 1u) * invCols, static_cast<float>(row + 1u) * invRows);
    return out;
}

Vec2 ApplyComputeFlipbookUv(const ComputeFlipbookEvalResult& eval, Vec2 cornerUv) noexcept {
    if (!eval.active) {
        return cornerUv;
    }
    const float u = Clamp01(cornerUv.x);
    const float v = Clamp01(cornerUv.y);
    return Vec2(eval.uvMin.x + (eval.uvMax.x - eval.uvMin.x) * u,
                eval.uvMin.y + (eval.uvMax.y - eval.uvMin.y) * v);
}

} // namespace nova::vfx::compute
