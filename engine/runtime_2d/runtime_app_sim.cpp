#include "runtime_app_internal.hpp"
#include "runtime_transform.hpp"

#if !defined(__EMSCRIPTEN__) && (!defined(NOVA_SINGLE_THREADED) || !NOVA_SINGLE_THREADED)
#include <mutex>
#define NOVA_RUNTIME2D_JOB_REGISTRY_LOCK 1
#else
#define NOVA_RUNTIME2D_JOB_REGISTRY_LOCK 0
#endif

namespace nova::runtime2d {

using namespace internal;

namespace internal {

void RegisterGameplayCameraHost(Runtime2DAppImpl* owner) noexcept;
void UnregisterGameplayCameraHost(Runtime2DAppImpl* owner) noexcept;
void ClearStagedGameplayCameraOps(Runtime2DAppImpl* owner) noexcept;
[[nodiscard]] bool HasStagedGameplayCameraOps(const Runtime2DAppImpl* owner) noexcept;
void CaptureGameplayCameraBackup(Runtime2DAppImpl* owner) noexcept;
void RestoreGameplayCameraBackup(Runtime2DAppImpl* owner) noexcept;
[[nodiscard]] Result<void> ApplyStagedGameplayCameraStep(Runtime2DAppImpl& owner, WorldMetaState& targetMeta,
                                                         float dt) noexcept;
[[nodiscard]] Result<void> ApplyGameplayCameraForWorldTransition(Runtime2DAppImpl& owner,
                                                                 camera::Camera2DSystem& targetCamera,
                                                                 WorldMetaState& targetMeta,
                                                                 const SceneWorld* targetScene,
                                                                 bool runScriptReset) noexcept;
void CommitGameplayCameraWorldTransition(Runtime2DAppImpl* owner) noexcept;
void AbortGameplayCameraWorldTransition(Runtime2DAppImpl* owner) noexcept;

struct RuntimeJobPipelineState {
    int32_t configuredPolicy = 0;
    uint32_t transformJobGrain = 64u;
    uint64_t staleTicketsRejected = 0u;
    // WorldManager requests increase across all passes. The version seed must stay independent
    // of step count when another runtime reuses the same external session ID.
    uint64_t lastIssuedRequest = 0u;
    uint64_t staleThroughRequest = 0u;
    uint64_t transformPassesCommitted = 0u;
    uint64_t visibilityPassesCommitted = 0u;
    uint64_t lastTransformHash = 0u;
    uint64_t visualTransformHash = 0u;

    // Candidate ticket identity verified before atomic commit in PublishCandidateVisibilityForActiveWorld().
    uint64_t candidateSessionId = 0u;
    WorldKey candidateTargetWorldKey = 0u;
    uint64_t candidateExpectedWorldVersion = 0u;
    uint64_t candidateTransformHash = 0u;
    bool candidateTransformsValid = false;

    struct FrozenTransformInput {
        uint64_t entityHandle = 0u;
        Transform2D world = Transform2D::Identity();
        Transform2D prevWorld = Transform2D::Identity();
        float width = 0.0f;
        float height = 0.0f;
        float pivotX = 0.5f;
        float pivotY = 0.5f;
        float alpha = 1.0f;
        bool active = false;
        bool hasPrev = false;
        bool hasSprite = false;
        bool interpolate = false;
    };

    Array<FrozenTransformInput> frozenTransformInputs;
    Array<ActorTransformCandidate> candidateTransforms;
    Array<ActorTransformCandidate> committedTransforms;
    Array<ActorTransformCandidate> visualTransforms;

    explicit RuntimeJobPipelineState(AllocatorContext alloc) noexcept
        : frozenTransformInputs(alloc),
          candidateTransforms(alloc),
          committedTransforms(alloc),
          visualTransforms(alloc) {}
};

namespace {

constexpr size_t kMaxJobPipelineEntries = 256u;

struct JobPipelineRegistrySlot {
    const Runtime2DAppImpl* owner = nullptr;
    RuntimeJobPipelineState* state = nullptr;
};

JobPipelineRegistrySlot gJobPipelineSlots[kMaxJobPipelineEntries]{};
#if NOVA_RUNTIME2D_JOB_REGISTRY_LOCK
std::mutex gJobPipelineRegistryMutex;
#endif

[[nodiscard]] RuntimeJobPipelineState* LookupRuntimeJobPipelineState(const Runtime2DAppImpl* owner) noexcept {
    if (owner == nullptr) {
        return nullptr;
    }
#if NOVA_RUNTIME2D_JOB_REGISTRY_LOCK
    std::lock_guard<std::mutex> guard(gJobPipelineRegistryMutex);
#endif
    for (size_t i = 0u; i < kMaxJobPipelineEntries; ++i) {
        if (gJobPipelineSlots[i].owner == owner) {
            return gJobPipelineSlots[i].state;
        }
    }
    return nullptr;
}

[[nodiscard]] bool RegisterRuntimeJobPipelineState(const Runtime2DAppImpl* owner,
                                                   RuntimeJobPipelineState* state) noexcept {
#if NOVA_RUNTIME2D_JOB_REGISTRY_LOCK
    std::lock_guard<std::mutex> guard(gJobPipelineRegistryMutex);
#endif
    for (size_t i = 0u; i < kMaxJobPipelineEntries; ++i) {
        if (gJobPipelineSlots[i].owner == owner) {
            gJobPipelineSlots[i].state = state;
            return true;
        }
    }
    for (size_t i = 0u; i < kMaxJobPipelineEntries; ++i) {
        if (gJobPipelineSlots[i].owner == nullptr) {
            gJobPipelineSlots[i].owner = owner;
            gJobPipelineSlots[i].state = state;
            return true;
        }
    }
    return false;
}

[[nodiscard]] RuntimeJobPipelineState* UnregisterRuntimeJobPipelineState(const Runtime2DAppImpl* owner) noexcept {
    if (owner == nullptr) {
        return nullptr;
    }
#if NOVA_RUNTIME2D_JOB_REGISTRY_LOCK
    std::lock_guard<std::mutex> guard(gJobPipelineRegistryMutex);
#endif
    for (size_t i = 0u; i < kMaxJobPipelineEntries; ++i) {
        if (gJobPipelineSlots[i].owner == owner) {
            RuntimeJobPipelineState* st = gJobPipelineSlots[i].state;
            gJobPipelineSlots[i].owner = nullptr;
            gJobPipelineSlots[i].state = nullptr;
            return st;
        }
    }
    return nullptr;
}

[[nodiscard]] uint64_t ComputeTransformCandidatesHash(Span<const ActorTransformCandidate> candidates) noexcept {
    if (candidates.IsEmpty()) {
        return 0u;
    }
    HashBuilder h;
    h.U32(static_cast<uint32_t>(candidates.Size()));
    for (size_t i = 0u; i < candidates.Size(); ++i) {
        const ActorTransformCandidate& c = candidates[i];
        h.U64(c.entityHandle);
        h.U32(c.actorIndex);
        h.U8(c.active ? 1u : 0u);
        if (c.active) {
            h.F32(c.resolvedWorld.m00);
            h.F32(c.resolvedWorld.m01);
            h.F32(c.resolvedWorld.m02);
            h.F32(c.resolvedWorld.m10);
            h.F32(c.resolvedWorld.m11);
            h.F32(c.resolvedWorld.m12);
            h.F32(c.worldBounds.position.x);
            h.F32(c.worldBounds.position.y);
            h.F32(c.worldBounds.size.x);
            h.F32(c.worldBounds.size.y);
            h.U32(c.boundsHash);
        }
    }
    return h.Finish();
}

} // namespace

void DestroyRuntimeJobPipelineState(Runtime2DAppImpl& impl) noexcept {
    UnregisterGameplayCameraHost(&impl);
    RuntimeJobPipelineState* state = UnregisterRuntimeJobPipelineState(&impl);
    if (state != nullptr) {
        state->~RuntimeJobPipelineState();
        (void)impl.jobsAllocator.DeallocateRaw(state, sizeof(RuntimeJobPipelineState),
                                               alignof(RuntimeJobPipelineState));
    }
}

Result<void> CreateRuntimeJobPipelineState(Runtime2DAppImpl& impl, int32_t configuredPolicy, uint32_t visibilityGrain,
                                           uint32_t transformGrain, uint32_t entityCapacity) noexcept {
    DestroyRuntimeJobPipelineState(impl);
    void* mem = impl.jobsAllocator.AllocateRaw(sizeof(RuntimeJobPipelineState), alignof(RuntimeJobPipelineState));
    if (mem == nullptr) {
        return Result<void>::Failure(MakeRuntimeError(ErrorCode::OutOfMemory, "job pipeline state alloc failed", 8u));
    }
    auto* state = new (mem) RuntimeJobPipelineState(impl.jobsAllocator);
    state->configuredPolicy = configuredPolicy;
    state->transformJobGrain = transformGrain > 0u ? transformGrain : 64u;
    impl.visibilityJobGrain = visibilityGrain > 0u ? visibilityGrain : 64u;
    if (!state->frozenTransformInputs.Reserve(entityCapacity) || !state->candidateTransforms.Reserve(entityCapacity) ||
        !state->committedTransforms.Reserve(entityCapacity) || !state->visualTransforms.Reserve(entityCapacity)) {
        state->~RuntimeJobPipelineState();
        (void)impl.jobsAllocator.DeallocateRaw(state, sizeof(RuntimeJobPipelineState),
                                               alignof(RuntimeJobPipelineState));
        return Result<void>::Failure(MakeRuntimeError(ErrorCode::OutOfMemory, "job transform buffer reserve failed", 8u));
    }
    if (!RegisterRuntimeJobPipelineState(&impl, state)) {
        state->~RuntimeJobPipelineState();
        (void)impl.jobsAllocator.DeallocateRaw(state, sizeof(RuntimeJobPipelineState),
                                               alignof(RuntimeJobPipelineState));
        return Result<void>::Failure(MakeRuntimeError(ErrorCode::OutOfCapacity, "job pipeline registry full", 8u));
    }
    RegisterGameplayCameraHost(&impl);
    return Result<void>::Success();
}

void UpdateRuntimeJobPipelineConfig(Runtime2DAppImpl& impl, int32_t configuredPolicy, uint32_t visibilityGrain,
                                    uint32_t transformGrain) noexcept {
    if (visibilityGrain > 0u) {
        impl.visibilityJobGrain = visibilityGrain;
    }
    if (RuntimeJobPipelineState* state = LookupRuntimeJobPipelineState(&impl)) {
        state->configuredPolicy = configuredPolicy;
        if (transformGrain > 0u) {
            state->transformJobGrain = transformGrain;
        }
    }
}

RuntimeJobDiagnostics BuildRuntimeJobDiagnostics(const Runtime2DAppImpl& impl) noexcept {
    RuntimeJobDiagnostics out{};
    out.hardwareConcurrency = jobs::HardwareConcurrency();
    out.visibilityChunkSize = impl.visibilityJobGrain > 0u ? impl.visibilityJobGrain : 64u;
    out.lastVisibilityHash = impl.lastVisibilityHash;
    if (impl.kernel) {
        const jobs::JobSystem& js = impl.kernel->Jobs();
        const jobs::CumulativeMetrics tot = js.TotalMetrics();
        out.activeWorkerCount = static_cast<uint32_t>(js.Workers());
        out.claimed = tot.claimed;
        out.returned = tot.returned;
        out.stolen = tot.stolen;
        out.queuePeak = tot.queuePeak;
        out.waves = tot.waves;
        out.sleeps = tot.sleeps;
        out.wakes = tot.wakes;
        out.emptyWakes = tot.emptyWakes;
    }
    if (const RuntimeJobPipelineState* state = LookupRuntimeJobPipelineState(&impl)) {
        out.configuredPolicy = state->configuredPolicy;
        out.transformChunkSize = state->transformJobGrain;
        out.staleTicketsRejected = state->staleTicketsRejected;
        out.transformPassesCommitted = state->transformPassesCommitted;
        out.visibilityPassesCommitted = state->visibilityPassesCommitted;
        out.lastTransformHash = state->lastTransformHash;
    }
    return out;
}

void InvalidateRuntimeJobCandidates(Runtime2DAppImpl& impl) noexcept {
    if (RuntimeJobPipelineState* state = LookupRuntimeJobPipelineState(&impl)) {
        state->candidateTransformsValid = false;
        state->candidateSessionId = 0u;
        state->candidateTargetWorldKey = 0u;
        state->candidateExpectedWorldVersion = 0u;
        state->candidateTransformHash = 0u;
    }
}

} // namespace internal

namespace {

[[nodiscard]] float LerpAngleRad(float a, float b, float t) noexcept {
    if (!isfinite(a) || !isfinite(b) || !isfinite(t)) {
        return 0.0f;
    }
    constexpr float kPi = 3.14159265358979323846f;
    constexpr float kTwoPi = 6.28318530717958647692f;
    float diff = fmodf(b - a, kTwoPi);
    if (diff > kPi) {
        diff -= kTwoPi;
    } else if (diff < -kPi) {
        diff += kTwoPi;
    }
    return a + diff * t;
}

[[nodiscard]] Transform2D InterpolateSpriteTransform(const Transform2D& previous,
                                                       const Transform2D& current, float alpha) noexcept {
    if (alpha <= 0.0f) {
        return previous;
    }
    Vec2 oldPos{}, pos{}, oldScale{}, scale{};
    float oldAngle = 0.0f;
    float angle = 0.0f;
    DecomposeTransform(previous, oldPos, oldAngle, oldScale);
    DecomposeTransform(current, pos, angle, scale);
    return ComposeTransform2D(
        Vec2(oldPos.x + (pos.x - oldPos.x) * alpha, oldPos.y + (pos.y - oldPos.y) * alpha),
        LerpAngleRad(oldAngle, angle, alpha),
        Vec2(oldScale.x + (scale.x - oldScale.x) * alpha, oldScale.y + (scale.y - oldScale.y) * alpha));
}

} // namespace

// ============================================================================
// Deterministic Job Pass & Merged ParallelForRange Visibility Pass
// ============================================================================

Result<uint64_t> Runtime2DAppImpl::ExecuteDeterministicJobBatch(uint32_t itemCount, uint32_t grain) noexcept {
    if (!kernel || !workerPassBatch || itemCount == 0u) {
        return Result<uint64_t>::Success(0u);
    }
    // This synchronous adapter lends a stack context to Batch. A rejected
    // Finish would leave the context borrowed after this function returns.
    if (!jobs::JobSystem::CanWait() || kernel->Jobs().Busy()) {
        return MakeRuntimeError(ErrorCode::InvalidState, "job batch cannot wait", 10u);
    }
    const uint32_t clamped = itemCount <= 256u ? itemCount : 256u;
    const uint32_t effGrain = grain > 0u ? grain : 1u;

    // Heap-backed scratch arrays (ZERO ~10 KiB WASM stack frame spike!)
    jobScratchInputs.Clear();
    jobScratchValues.Clear();
    jobScratchFacts.Clear();
    if (!jobScratchInputs.Reserve(clamped) || !jobScratchValues.Reserve(clamped) || !jobScratchFacts.Reserve(clamped)) {
        return Result<uint64_t>::Failure(MakeRuntimeError(ErrorCode::OutOfMemory, "job scratch OOM", 10u));
    }
    for (uint32_t i = 0u; i < clamped; ++i) {
        (void)jobScratchInputs.TryPushBack(
            static_cast<uint32_t>((meta.simTick * 31u + i * 17u + meta.levelId * 7u) & 0xFFFFFFFFu));
        (void)jobScratchValues.TryPushBack(0u);
        (void)jobScratchFacts.TryPushBack(jobs::Fact{});
    }

    struct JobPassCtx {
        uint64_t tick = 0u;
        uint32_t level = 1u;
    } ctx{meta.simTick, meta.levelId};

    auto transform = [](void* raw, unsigned /*node*/, jobs::Chunk range, Span<const uint32_t> in,
                        Span<jobs::Output> out) -> Result<void> {
        const auto* jc = static_cast<const JobPassCtx*>(raw);
        for (size_t i = 0u; i < in.Size(); ++i) {
            const uint32_t globalIdx = static_cast<uint32_t>(range.start + i);
            const uint32_t v = (in[i] ^ 0x9E3779B9u) * 2654435761u + globalIdx;
            out[i].value = v;
            out[i].fact = jobs::Fact{jc->tick, 1u, 0u, jc->level, globalIdx};
        }
        return Result<void>::Success();
    };

    const uint64_t session = worldManager ? worldManager->Session() : runtimeSessionId;
    const jobs::Identity ticket{session, activeWorldKey, ++jobRequestSeq, worldDataVersion};
    Result<void> r = workerPassBatch->ParallelFor(kernel->Jobs(), ticket,
                                                  Span<const uint32_t>(jobScratchInputs.Data(), clamped), clamped,
                                                  transform, &ctx, effGrain);
    if (r.IsErr()) {
        return r.GetError();
    }
    r = workerPassBatch->Finish(ticket, Span<uint32_t>(jobScratchValues.Data(), clamped),
                                Span<jobs::Fact>(jobScratchFacts.Data(), clamped));
    if (r.IsErr()) {
        return r.GetError();
    }
    const jobs::Metrics m = kernel->Jobs().Last();
    jobsDispatched += m.claimed;
    jobsCompleted += m.returned;
    uint64_t acc = UINT64_C(0xCBF29CE484222325);
    for (uint32_t i = 0u; i < clamped; ++i) {
        acc = Hash64(&jobScratchValues.Data()[i], sizeof(uint32_t), acc);
        // Preserve the little-endian 32-byte checksum record without reading
        // Fact's indeterminate tail padding. The last four bytes are reserved.
        const jobs::Fact& fact = jobScratchFacts.Data()[i];
        const uint64_t words[4] = {
            fact.tick,
            static_cast<uint64_t>(fact.phase) | (static_cast<uint64_t>(fact.producerOrder) << 32u),
            fact.sourceKey,
            static_cast<uint64_t>(fact.ordinal),
        };
        acc = Hash64(words, sizeof(words), acc);
    }
    return Result<uint64_t>::Success(acc);
}

// End-to-end two-stage parallel transform/bounds + visibility/culling pass using jobs::ParallelForRange
// (zero Fact heap sort, configurable chunk sizes, verified world session + WorldKey + generation ticket).
Result<uint64_t> Runtime2DAppImpl::ExecuteVisibilityPass(const SceneWorld& scene,
                                                         const camera::Camera2DSystem& sourceCamera,
                                                         camera::CameraSample sample, uint64_t simTick,
                                                         bool invokeTestHook,
                                                         Array<ActorVisibilityResult>& outResults, uint32_t& outCount,
                                                         uint64_t& outHash, VisibilityPassStats& outStats) noexcept {
    // Protect outstanding frozen inputs and reject before reserving a world ticket.
    if (!jobs::JobSystem::CanWait() || (kernel && kernel->Jobs().Busy())) {
        return MakeRuntimeError(ErrorCode::InvalidState, "visibility pass cannot wait", 11u);
    }
    RuntimeJobPipelineState* aux = LookupRuntimeJobPipelineState(this);
    if (aux == nullptr) {
        return MakeRuntimeError(ErrorCode::InvalidState, "job pipeline state uninitialized", 11u);
    }

    const bool isFixedPass = (sample == camera::CameraSample::FixedTick);
    const bool useInterpolation =
        (sample == camera::CameraSample::InterpolatedVisual) && (lastClockState.interpolationAlpha < 1.0f);
    const float interpAlpha = lastClockState.interpolationAlpha;

    // 0. Freeze raw read-only entity snapshot (NO transform/bounds math on main thread!).
    const auto& pool = scene.Entities();
    const uint32_t cap = pool.Capacity();
    aux->frozenTransformInputs.Clear();
    for (uint32_t slot = 0u; slot < cap; ++slot) {
        const EntityHandle h = pool.At(slot);
        if (!h.IsValid() || !pool.IsAlive(h)) {
            continue;
        }
        RuntimeJobPipelineState::FrozenTransformInput fi{};
        fi.entityHandle = h.raw;
        const MetaComponent* mc = scene.GetMeta(h);
        fi.active = (mc == nullptr) || mc->active;
        if (fi.active) {
            const auto* node = scene.Tree().Get(h);
            if (node == nullptr) {
                return Result<uint64_t>::Failure(
                    MakeRuntimeError(ErrorCode::InvalidHandle, "entity missing from refreshed hierarchy", slot));
            }
            fi.world = node->worldMatrix;
            fi.interpolate = useInterpolation;
            fi.alpha = interpAlpha;
            if (useInterpolation) {
                const PrevTransform2DComponent* prev = scene.GetPrevTransform2D(h);
                if (prev != nullptr && prev->valid) {
                    fi.prevWorld = prev->worldMatrix;
                    fi.hasPrev = true;
                }
            }
            const Sprite2DComponent* sp = scene.GetSprite2D(h);
            const EntityPropsComponent* pr = scene.GetEntityProps(h);
            fi.width = sp != nullptr ? sp->size.x : (pr != nullptr ? pr->width : 24.0f);
            fi.height = sp != nullptr ? sp->size.y : (pr != nullptr ? pr->height : 24.0f);
            if (sp != nullptr) {
                fi.hasSprite = true;
                fi.pivotX = sp->pivot.x;
                fi.pivotY = sp->pivot.y;
            }
        }
        if (!aux->frozenTransformInputs.TryPushBack(fi)) {
            return Result<uint64_t>::Failure(
                MakeRuntimeError(ErrorCode::OutOfMemory, "transform input OOM", slot));
        }
    }

    const uint32_t n = static_cast<uint32_t>(aux->frozenTransformInputs.Size());
    outStats.tag = isFixedPass ? VisibilityPassTag::FixedStepGameplay : VisibilityPassTag::VisualInterpolated;
    outStats.worldKey = scene.Key();
    outStats.simTick = simTick;
    outStats.passSeq = isFixedPass ? nextFixedVisSeq + 1u : ++nextVisualVisSeq;
    outStats.actorCount = n;

    Array<ActorTransformCandidate>& targetTransforms = isFixedPass ? aux->candidateTransforms : aux->visualTransforms;
    frozenVisibilityActors.Clear();
    outResults.Clear();
    targetTransforms.Clear();

    if (!kernel || !worldManager || activeWorldKey == 0u || n == 0u) {
        outCount = 0u;
        outHash = 0u;
        outStats.visibleCount = 0u;
        outStats.culledCount = 0u;
        outStats.visibilityHash = 0u;
        if (isFixedPass) {
            aux->candidateSessionId = runtimeSessionId;
            aux->candidateTargetWorldKey = scene.Key();
            aux->candidateExpectedWorldVersion =
                (scene.Key() == activeWorldKey) ? worldDataVersion : (worldDataVersion + 1u);
            aux->candidateTransformHash = 0u;
            aux->candidateTransformsValid = true;
        } else {
            aux->visualTransformHash = 0u;
        }
        return Result<uint64_t>::Success(0u);
    }

    if (!frozenVisibilityActors.Reserve(n) || !outResults.Reserve(n) || !targetTransforms.Reserve(n)) {
        return Result<uint64_t>::Failure(MakeRuntimeError(ErrorCode::OutOfMemory, "visibility result OOM", 11u));
    }
    for (uint32_t i = 0u; i < n; ++i) {
        (void)frozenVisibilityActors.TryPushBack(VisibilityInput{});
        (void)outResults.TryPushBack(ActorVisibilityResult{});
        (void)targetTransforms.TryPushBack(ActorTransformCandidate{});
    }

    render::ViewBounds2D viewBounds{};
    bool hasViewBounds = false;
    if (const camera::Camera2DSnapshot* camSnap = sourceCamera.TryPeekPublishedSnapshot(kPrimaryViewportId);
        camSnap != nullptr && camSnap->valid) {
        Result<render::ViewBounds2D> vb = render::ComputeCameraViewBounds2D(*camSnap, sample);
        if (vb.IsOk()) {
            viewBounds = vb.Value();
            hasViewBounds = true;
        }
    }
    if (!hasViewBounds) {
        viewBounds.worldAabb = Rect2(Vec2(0.0f, 0.0f), Vec2(static_cast<float>(width), static_cast<float>(height)));
        viewBounds.worldCorners[0] = Vec2(0.0f, 0.0f);
        viewBounds.worldCorners[1] = Vec2(static_cast<float>(width), 0.0f);
        viewBounds.worldCorners[2] = Vec2(static_cast<float>(width), static_cast<float>(height));
        viewBounds.worldCorners[3] = Vec2(0.0f, static_cast<float>(height));
        viewBounds.valid = true;
        hasViewBounds = true;
    }

    Result<WorldTicket> wtRes = worldManager->BeginWorldRequest(activeWorldKey, worldDataVersion);
    if (wtRes.IsErr()) {
        return wtRes.GetError();
    }
    const WorldTicket worldTicket = wtRes.Value();

    // Pass 1: Parallel Transform & Bounds Candidate Computation (JobSystem::ParallelForRange).
    // Each worker owns a disjoint slice [chunk.start, chunk.start + chunk.count) and writes both
    // ActorTransformCandidate and frozenVisibilityActors (directly consumed by StageExtractImpl).
    struct TransformRangeCtx {
        const RuntimeJobPipelineState::FrozenTransformInput* inputs = nullptr;
        ActorTransformCandidate* candidates = nullptr;
        VisibilityInput* visInputs = nullptr;
    } tctx{aux->frozenTransformInputs.Data(), targetTransforms.Data(), frozenVisibilityActors.Data()};

    auto transformRangeWork = [](void* raw, jobs::Chunk chunk) -> Result<void> {
        const unsigned start = chunk.start;
        const unsigned end = start + chunk.count;
        auto* tc = static_cast<TransformRangeCtx*>(raw);
        for (unsigned idx = start; idx < end; ++idx) {
            const RuntimeJobPipelineState::FrozenTransformInput& in = tc->inputs[idx];
            ActorTransformCandidate cand{};
            cand.entityHandle = in.entityHandle;
            cand.actorIndex = idx;
            cand.active = in.active;
            VisibilityInput vi{};
            vi.active = in.active;
            if (in.active) {
                Transform2D resolved = in.world;
                if (in.interpolate && in.hasPrev && in.alpha < 1.0f) {
                    resolved = InterpolateSpriteTransform(in.prevWorld, in.world, in.alpha);
                }
                if (in.hasSprite) {
                    // DrawImage rotates around its center. Convert the authored pivot
                    // to that center before both visibility and sprite submission.
                    const float dx = (0.5f - in.pivotX) * in.width;
                    const float dy = (0.5f - in.pivotY) * in.height;
                    resolved.m02 += resolved.m00 * dx + resolved.m01 * dy;
                    resolved.m12 += resolved.m10 * dx + resolved.m11 * dy;
                }
                const Rect2 localRect(Vec2(-0.5f * in.width, -0.5f * in.height), Vec2(in.width, in.height));
                cand.resolvedWorld = resolved;
                cand.worldBounds = render::ComputeTransformedRectBounds2D(resolved, localRect);
                cand.width = in.width;
                cand.height = in.height;
                const uint32_t b0 = FloatToCanonicalBits(cand.worldBounds.position.x);
                const uint32_t b1 = FloatToCanonicalBits(cand.worldBounds.position.y);
                const uint32_t b2 = FloatToCanonicalBits(cand.worldBounds.size.x);
                const uint32_t b3 = FloatToCanonicalBits(cand.worldBounds.size.y);
                cand.boundsHash =
                    (b0 ^ (b1 * 2654435761u) ^ (b2 * 2246822519u) ^ (b3 * 3266489917u)) & 0x7FFFFFFFu;
                vi.world = resolved;
                vi.width = in.width;
                vi.height = in.height;
            }
            tc->candidates[idx] = cand;
            tc->visInputs[idx] = vi;
        }
        return Result<void>::Success();
    };

    const uint32_t effTransformGrain = aux->transformJobGrain > 0u ? aux->transformJobGrain : 64u;
    const uint32_t effVisGrain = visibilityJobGrain > 0u ? visibilityJobGrain : 64u;
    const uint64_t tStartNs = SampleMonotonicNs();
    const jobs::Identity transformTicket{worldTicket.session, worldTicket.world, ++jobRequestSeq, worldTicket.version};
    Result<void> r1 = jobs::ParallelForRange(kernel->Jobs(), transformTicket, n, transformRangeWork, &tctx,
                                             effTransformGrain);
    if (r1.IsErr()) {
        if (invokeTestHook) {
            const uint64_t tFailNs = SampleMonotonicNs();
            lastStepJobWaitNs = tFailNs >= tStartNs ? (tFailNs - tStartNs) : 0u;
        }
        (void)worldManager->CancelWorldTicket(worldTicket);
        if (isFixedPass) {
            InvalidateRuntimeJobCandidates(*this);
        }
        return r1.GetError();
    }
    const jobs::Metrics m1 = kernel->Jobs().Last();
    jobsDispatched += m1.claimed;
    jobsCompleted += m1.returned;

    // Pass 2: Parallel Visibility / Culling consuming Pass 1 ActorTransformCandidate outputs.
    struct VisRangeCtx {
        const ActorTransformCandidate* candidates = nullptr;
        ActorVisibilityResult* results = nullptr;
        render::ViewBounds2D view{};
        bool hasView = false;
        uint64_t tick = 0u;
        void* hookCtx = nullptr;
        Result<void> (*hookFn)(void*, uint64_t, uint32_t) noexcept = nullptr;
    } vctx{targetTransforms.Data(),
           outResults.Data(),
           viewBounds,
           hasViewBounds,
           simTick,
           invokeTestHook ? visibilityJobHookContext : nullptr,
           invokeTestHook ? visibilityJobHook : nullptr};

    auto rangeWork = [](void* raw, jobs::Chunk chunk) -> Result<void> {
        const unsigned start = chunk.start;
        const unsigned end = start + chunk.count;
        auto* vc = static_cast<VisRangeCtx*>(raw);
        for (unsigned idx = start; idx < end; ++idx) {
            if (vc->hookFn != nullptr) {
                Result<void> hr = vc->hookFn(vc->hookCtx, vc->tick, idx);
                if (hr.IsErr()) {
                    return hr;
                }
            }
            const ActorTransformCandidate& cand = vc->candidates[idx];
            ActorVisibilityResult res{};
            res.actorIndex = idx;
            res.active = cand.active;
            if (cand.active) {
                res.worldBounds = cand.worldBounds;
                res.visible = !vc->hasView || render::IsBoundsVisible2D(res.worldBounds, vc->view);
                res.boundsHash = cand.boundsHash;
            } else {
                res.visible = false;
                res.boundsHash = 0u;
            }
            vc->results[idx] = res;
        }
        return Result<void>::Success();
    };

    const jobs::Identity visTicket{worldTicket.session, worldTicket.world, ++jobRequestSeq, worldTicket.version};
    Result<void> r2 = jobs::ParallelForRange(kernel->Jobs(), visTicket, n, rangeWork, &vctx, effVisGrain);
    const uint64_t tEndNs = SampleMonotonicNs();
    if (invokeTestHook) {
        lastStepJobWaitNs = tEndNs >= tStartNs ? (tEndNs - tStartNs) : 0u;
    }
    if (r2.IsErr()) {
        (void)worldManager->CancelWorldTicket(worldTicket);
        if (isFixedPass) {
            InvalidateRuntimeJobCandidates(*this);
        }
        return r2.GetError();
    }
    const jobs::Metrics m2 = kernel->Jobs().Last();
    jobsDispatched += m2.claimed;
    jobsCompleted += m2.returned;

    // Verify world session + WorldKey + generation ticket before accepting parallel outputs.
    if (worldTicket.session != runtimeSessionId || worldTicket.world != activeWorldKey ||
        worldTicket.version != worldDataVersion) {
        (void)worldManager->CancelWorldTicket(worldTicket);
        ++aux->staleTicketsRejected;
        if (isFixedPass) {
            InvalidateRuntimeJobCandidates(*this);
        }
        outResults.Clear();
        targetTransforms.Clear();
        outCount = 0u;
        outHash = 0u;
        return MakeRuntimeError(ErrorCode::StaleLease, "world session/key/generation changed during parallel pass",
                                11u);
    }
    Result<void> consumed = worldManager->ConsumeWorldTicket(worldTicket);
    if (consumed.IsErr()) {
        ++aux->staleTicketsRejected;
        if (isFixedPass) {
            InvalidateRuntimeJobCandidates(*this);
        }
        outResults.Clear();
        targetTransforms.Clear();
        outCount = 0u;
        outHash = 0u;
        return consumed.GetError();
    }

    const uint64_t transformHash =
        ComputeTransformCandidatesHash(Span<const ActorTransformCandidate>(targetTransforms.Data(), n));

    uint64_t acc = UINT64_C(0xCBF29CE484222325);
    uint32_t visCnt = 0u;
    uint32_t cullCnt = 0u;
    for (uint32_t i = 0u; i < n; ++i) {
        const ActorVisibilityResult& res = outResults.Data()[i];
        const uint32_t packed = (res.boundsHash << 1u) | (res.visible ? 1u : 0u);
        acc = Hash64(&packed, sizeof(packed), acc);
        if (res.active) {
            if (res.visible) {
                ++visCnt;
            } else {
                ++cullCnt;
            }
        }
    }
    outCount = n;
    outHash = acc;
    outStats.visibleCount = visCnt;
    outStats.culledCount = cullCnt;
    outStats.visibilityHash = acc;
    if (isFixedPass) {
        aux->candidateSessionId = runtimeSessionId;
        aux->candidateTargetWorldKey = scene.Key();
        aux->candidateExpectedWorldVersion =
            (scene.Key() == activeWorldKey) ? worldDataVersion : (worldDataVersion + 1u);
        aux->candidateTransformHash = transformHash;
        aux->candidateTransformsValid = true;
    } else {
        aux->visualTransformHash = transformHash;
    }
    return Result<uint64_t>::Success(acc);
}

void Runtime2DAppImpl::PublishCandidateVisibilityForActiveWorld() noexcept {
    if (!candidateVisibilityValid) {
        return;
    }
    if (RuntimeJobPipelineState* aux = LookupRuntimeJobPipelineState(this)) {
        if (stepActive) {
            // Rollback never enters this publication. A commit expires all outstanding snapshots.
            aux->staleThroughRequest = aux->lastIssuedRequest;
        }
        if (!aux->candidateTransformsValid || aux->candidateSessionId != runtimeSessionId ||
            aux->candidateTargetWorldKey != activeWorldKey ||
            aux->candidateExpectedWorldVersion != worldDataVersion) {
            // Deterministically discard stale candidate results with zero late writes.
            ++aux->staleTicketsRejected;
            InvalidateRuntimeJobCandidates(*this);
            candidateVisibilityValid = false;
            return;
        }
        std::swap(aux->committedTransforms, aux->candidateTransforms);
        aux->lastTransformHash = aux->candidateTransformHash;
        ++aux->transformPassesCommitted;
        ++aux->visibilityPassesCommitted;
        InvalidateRuntimeJobCandidates(*this);
    }
    // Both buffers belong to the same jobs domain. Publishing cannot allocate or fail.
    std::swap(actorVisibility, candidateActorVisibility);
    actorVisibilityCount = static_cast<uint32_t>(actorVisibility.Size());
    lastVisibilityHash = candidateVisibilityHash;
    fixedVisibilityStats = candidateFixedVisibilityStats;
    nextFixedVisSeq = fixedVisibilityStats.passSeq;
    renderer.ApplyJobVisibilityResults(Span<const ActorVisibilityResult>(actorVisibility.Data(), actorVisibilityCount),
                                       lastVisibilityHash);
    visibilityReadyForFrame = true;
    candidateVisibilityValid = false;
}

// ============================================================================
// SceneWorld Truth Source: Snapshot Validation, Population, Export, Backup
// ============================================================================

Result<void> Runtime2DAppImpl::ValidateWorldSnapshot(const WorldSnapshotData& snap) const noexcept {
    if (snap.schemaVersion == 1u) {
        return Result<void>::Failure(MakeRuntimeError(
            ErrorCode::VersionMismatch,
            "snapshot schema v1 retired under ADR-0020 (custom animation removed); expected schemaVersion=2", 50u));
    }
    if (snap.schemaVersion != kWorldSnapshotSchemaVersion) {
        return Result<void>::Failure(
            MakeRuntimeError(ErrorCode::VersionMismatch, "unsupported snapshot schemaVersion; expected 2", 50u));
    }
    if (snap.levelId == 0u) {
        return Result<void>::Failure(MakeRuntimeError(ErrorCode::InvalidArgument, "invalid snapshot levelId", 50u));
    }
    StringView gameIdView{};
    StringView sceneView{};
    StringView localeView{};
    if (!IsValidBoundedUtf8(snap.gameId, sizeof(snap.gameId), gameIdView) ||
        !IsValidBoundedUtf8(snap.sceneName, sizeof(snap.sceneName), sceneView) ||
        !IsValidBoundedUtf8(snap.activeLocale, sizeof(snap.activeLocale), localeView)) {
        return Result<void>::Failure(
            MakeRuntimeError(ErrorCode::InvalidEncoding, "snapshot string not bounded UTF-8", 51u));
    }
    if (!gameIdView.IsEmpty() && !IsSafeGameId(gameIdView)) {
        return Result<void>::Failure(MakeRuntimeError(ErrorCode::InvalidArgument, "invalid snapshot gameId", 52u));
    }
    if (!isfinite(snap.cameraX) || !isfinite(snap.cameraY) || !isfinite(snap.cameraZoom) || snap.cameraZoom <= 0.0f ||
        !isfinite(snap.cameraRotation)) {
        return Result<void>::Failure(
            MakeRuntimeError(ErrorCode::InvalidArgument, "invalid snapshot camera state", 53u));
    }
    if (snap.actorCount > kMaxActors || snap.scriptFieldCount > kMaxScriptFields) {
        return Result<void>::Failure(
            MakeRuntimeError(ErrorCode::OutOfCapacity, "snapshot actor or scriptField count out of range", 54u));
    }
    for (uint32_t i = 0u; i < snap.scriptFieldCount; ++i) {
        for (uint32_t j = 0u; j < i; ++j) {
            if (snap.scriptFields[i].fieldId == snap.scriptFields[j].fieldId) {
                return Result<void>::Failure(
                    MakeRuntimeError(ErrorCode::DuplicateKey, "duplicate script fieldId in snapshot", 55u));
            }
        }
    }

    // Validate actor transforms & hierarchy via SyncPlanner.
    if (!syncPlanner) {
        return Result<void>::Failure(MakeRuntimeError(ErrorCode::InvalidState, "SyncPlanner uninitialized", 58u));
    }
    Array<scene::EntitySpec> specs(allocator);
    if (!specs.Reserve(snap.actorCount)) {
        return Result<void>::Failure(MakeRuntimeError(ErrorCode::OutOfMemory, "validate specs reserve failed", 57u));
    }
    for (uint32_t i = 0u; i < snap.actorCount; ++i) {
        const ActorState2D& a = snap.actors[i];
        if (!a.active) {
            continue;
        }
        if (!isfinite(a.x) || !isfinite(a.y) || !isfinite(a.vx) || !isfinite(a.vy) || !isfinite(a.width) ||
            !isfinite(a.height) || !isfinite(a.rotation) || a.width < 0.0f || a.height < 0.0f) {
            return Result<void>::Failure(
                MakeRuntimeError(ErrorCode::InvalidArgument, "invalid actor transform or bounds in snapshot", 56u));
        }
        scene::EntitySpec spec{};
        spec.id = EntityUUID{a.uuidHigh, a.uuidLow};
        spec.parent = EntityUUID{a.parentUuidHigh, a.parentUuidLow};
        spec.local = Transform2D::Translation(Vec2(a.x, a.y)).Compose(Transform2D::Rotation(a.rotation));
        spec.data = Attributes{snap.score, EntityUUID{a.parentUuidHigh, a.parentUuidLow}};
        if (!specs.TryPushBack(spec)) {
            return Result<void>::Failure(MakeRuntimeError(ErrorCode::OutOfMemory, "validate specs OOM", 57u));
        }
    }
    Result<scene::SyncStats> validated =
        syncPlanner->Validate(specs.AsSpan(), sceneEntityCapacity, DefaultSyncOptions());
    if (validated.IsErr()) {
        return validated.GetError();
    }
    return Result<void>::Success();
}

Result<void> Runtime2DAppImpl::PopulateSceneWorldFromSnapshot(SceneWorld& world,
                                                              const WorldSnapshotData& snap) noexcept {
    if (!syncPlanner) {
        return Result<void>::Failure(MakeRuntimeError(ErrorCode::InvalidState, "SyncPlanner uninitialized", 10u));
    }
    syncSpecsScratch.Clear();
    for (uint32_t i = 0u; i < snap.actorCount && i < kMaxActors; ++i) {
        const ActorState2D& a = snap.actors[i];
        if (!a.active) {
            continue;
        }
        if (!isfinite(a.x) || !isfinite(a.y) || !isfinite(a.vx) || !isfinite(a.vy) || !isfinite(a.width) ||
            !isfinite(a.height) || !isfinite(a.rotation) || a.width < 0.0f || a.height < 0.0f) {
            return Result<void>::Failure(
                MakeRuntimeError(ErrorCode::InvalidArgument, "invalid actor transform or bounds", 56u));
        }
        scene::EntitySpec spec{};
        spec.id = EntityUUID{a.uuidHigh, a.uuidLow};
        spec.parent = EntityUUID{a.parentUuidHigh, a.parentUuidLow};
        // G13 fix: wire ActorState2D::rotation directly into SceneWorld local Transform2D!
        spec.local = Transform2D::Translation(Vec2(a.x, a.y)).Compose(Transform2D::Rotation(a.rotation));
        spec.data = Attributes{snap.score, EntityUUID{a.parentUuidHigh, a.parentUuidLow}};
        if (!syncSpecsScratch.TryPushBack(spec)) {
            return Result<void>::Failure(MakeRuntimeError(ErrorCode::OutOfMemory, "sync specs OOM", 57u));
        }
    }
    Result<scene::SyncStats> synced = syncPlanner->Sync(world, syncSpecsScratch.AsSpan(), DefaultSyncOptions());
    if (synced.IsErr()) {
        return synced.GetError();
    }

    // Populate 2D component pools (MetaComponent, Sprite2DComponent, EntityPropsComponent).
    for (uint32_t i = 0u; i < snap.actorCount && i < kMaxActors; ++i) {
        const ActorState2D& a = snap.actors[i];
        if (!a.active) {
            continue;
        }
        const EntityHandle h = world.Resolve(EntityUUID{a.uuidHigh, a.uuidLow});
        if (!h.IsValid()) {
            continue;
        }
        MetaComponent mc{};
        mc.kind = a.kind;
        mc.flags = a.flags;
        mc.active = a.active;
        Result<void> r = world.SetMeta(h, mc);
        if (r.IsErr()) {
            return r;
        }
        Sprite2DComponent sp{};
        sp.size = Vec2(a.width, a.height);
        sp.colorRgba = a.colorRgba;
        sp.atlasTileIndex = a.atlasTile;
        sp.zIndex = static_cast<int16_t>(a.kind);
        sp.sampler = SpriteSamplerMode2D::Nearest;
        sp.blend = SpriteBlendMode2D::Alpha;
        sp.shape = SpriteShape2D::Sprite;
        sp.visible = true;
        r = world.SetSprite2D(h, sp);
        if (r.IsErr()) {
            return r;
        }
        EntityPropsComponent pr{};
        pr.velocity = Vec2(a.vx, a.vy);
        pr.width = a.width;
        pr.height = a.height;
        pr.rotation = a.rotation;
        pr.hp = a.hp;
        for (uint32_t c = 0u; c < 4u; ++c) {
            pr.custom[c] = a.custom[c];
        }
        r = world.SetEntityProps(h, pr);
        if (r.IsErr()) {
            return r;
        }
    }
    Result<unsigned> ref = world.Refresh();
    if (ref.IsErr()) {
        return ref.GetError();
    }
    return Result<void>::Success();
}

Result<void> Runtime2DAppImpl::ExportSceneWorldToSnapshot(const SceneWorld& world, const WorldMetaState& srcMeta,
                                                          WorldSnapshotData& outSnap,
                                                          bool rejectOverCapacity) const noexcept {
    // Pre-check entity count BEFORE touching outSnap so OutOfCapacity leaves outSnap untouched!
    const auto& pool = world.Entities();
    const uint32_t cap = pool.Capacity();
    uint32_t aliveCount = 0u;
    for (uint32_t slot = 0u; slot < cap; ++slot) {
        const EntityHandle h = pool.At(slot);
        if (h.IsValid() && pool.IsAlive(h)) {
            ++aliveCount;
        }
    }
    if (rejectOverCapacity && aliveCount > kMaxActors) {
        return Result<void>::Failure(MakeRuntimeError(
            ErrorCode::OutOfCapacity, "SceneWorld entity count exceeds v2 WorldSnapshotData kMaxActors (64)", 54u));
    }

    ::new (&outSnap) WorldSnapshotData{};
    outSnap.schemaVersion = kWorldSnapshotSchemaVersion;
    CopyUtf8(outSnap.gameId, sizeof(outSnap.gameId), StringView(srcMeta.gameId));
    outSnap.levelId = srcMeta.levelId;
    CopyUtf8(outSnap.sceneName, sizeof(outSnap.sceneName), StringView(srcMeta.sceneName));
    CopyUtf8(outSnap.activeLocale, sizeof(outSnap.activeLocale), StringView(srcMeta.activeLocale));
    outSnap.simTick = srcMeta.simTick;
    outSnap.rngState = srcMeta.rngState;
    outSnap.rngInc = srcMeta.rngInc;
    outSnap.score = srcMeta.score;
    outSnap.levelProgress = srcMeta.levelProgress;
    outSnap.actionCount = srcMeta.actionCount;
    outSnap.jumpCount = srcMeta.jumpCount;
    outSnap.cameraX = srcMeta.cameraX;
    outSnap.cameraY = srcMeta.cameraY;
    outSnap.cameraZoom = srcMeta.cameraZoom;
    outSnap.cameraRotation = srcMeta.cameraRotation;
    outSnap.vfxStepCount = srcMeta.vfxStepCount;
    outSnap.scriptVersion = srcMeta.scriptVersion;
    outSnap.scriptFieldCount = srcMeta.scriptFieldCount;
    for (uint32_t i = 0u; i < srcMeta.scriptFieldCount && i < kMaxScriptFields; ++i) {
        outSnap.scriptFields[i] = srcMeta.scriptFields[i];
    }

    uint32_t written = 0u;
    for (uint32_t slot = 0u; slot < cap && written < kMaxActors; ++slot) {
        const EntityHandle h = pool.At(slot);
        if (!h.IsValid() || !pool.IsAlive(h)) {
            continue;
        }
        ActorState2D& a = outSnap.actors[written++];
        a = ActorState2D{};
        const EntityUUID eu = world.Id(h);
        a.uuidHigh = eu.high;
        a.uuidLow = eu.low;
        a.active = true;

        if (const auto* node = world.Tree().Get(h)) {
            if (node->parent.IsValid() && pool.IsAlive(node->parent)) {
                const EntityUUID pu = world.Id(node->parent);
                a.parentUuidHigh = pu.high;
                a.parentUuidLow = pu.low;
            }
            Vec2 pos{};
            float rot = 0.0f;
            Vec2 scale{1.0f, 1.0f};
            DecomposeTransform(node->local, pos, rot, scale);
            a.x = pos.x;
            a.y = pos.y;
            a.rotation = rot;
        }
        if (const MetaComponent* mc = world.GetMeta(h)) {
            a.kind = mc->kind;
            a.flags = mc->flags;
            a.active = mc->active;
        }
        if (const Sprite2DComponent* sp = world.GetSprite2D(h)) {
            a.width = sp->size.x;
            a.height = sp->size.y;
            a.colorRgba = sp->colorRgba;
            a.atlasTile = sp->atlasTileIndex;
        }
        if (const EntityPropsComponent* pr = world.GetEntityProps(h)) {
            a.vx = pr->velocity.x;
            a.vy = pr->velocity.y;
            a.width = pr->width;
            a.height = pr->height;
            a.hp = pr->hp;
            for (uint32_t c = 0u; c < 4u; ++c) {
                a.custom[c] = pr->custom[c];
            }
        }
    }
    outSnap.actorCount = written;
    return Result<void>::Success();
}

Result<void> Runtime2DAppImpl::CaptureStepEntityBackup(const SceneWorld& world) noexcept {
    return world.CaptureStep(stepCheckpoint, stepEntityBackup);
}

Result<void> Runtime2DAppImpl::RestoreStepEntityBackup(SceneWorld& world) noexcept {
    return world.RestoreStep(stepCheckpoint, stepEntityBackup);
}

Result<void> Runtime2DAppImpl::ApplyStagedScriptOpsToScene(SceneWorld& world, WorldMetaState& targetMeta,
                                                           const ScriptWorldContextAdapter& ctx) noexcept {
    const Span<const StagedSceneOp> ops = ctx.StagedSceneOps();
    for (size_t i = 0u; i < ops.Size(); ++i) {
        const StagedSceneOp& op = ops[i];
        const EntityUUID eu{op.uuid.high, op.uuid.low};
        switch (op.kind) {
            case StagedSceneOpKind::Spawn: {
                if (world.Resolve(eu).IsValid()) {
                    return Result<void>::Failure(
                        MakeRuntimeError(ErrorCode::AlreadyExists, "duplicate entity UUID on spawn", 8u));
                }
                const Transform2D local =
                    ComposeTransform2D(Vec2(op.spawn.local.x, op.spawn.local.y), op.spawn.local.rotation, Vec2(op.spawn.local.scaleX, op.spawn.local.scaleY));
                const Attributes attr{targetMeta.score, EntityUUID{op.parentUuid.high, op.parentUuid.low}};
                Result<EntityHandle> created = world.Spawn(eu, attr, local);
                if (created.IsErr()) {
                    return created.GetError();
                }
                const EntityHandle h = created.Value();
                if (op.parentUuid.IsValid()) {
                    const EntityHandle ph = world.Resolve(EntityUUID{op.parentUuid.high, op.parentUuid.low});
                    if (!ph.IsValid()) {
                        return Result<void>::Failure(
                            MakeRuntimeError(ErrorCode::NotFound, "spawn parent UUID not found", 8u));
                    }
                    Result<void> pr = world.SetParent(h, ph);
                    if (pr.IsErr()) {
                        return pr;
                    }
                }
                MetaComponent mc{};
                mc.kind = op.spawn.kind;
                mc.flags = op.spawn.flags;
                mc.active = true;
                Result<void> r = world.SetMeta(h, mc);
                if (r.IsErr()) {
                    return r;
                }
                EntityPropsComponent ep{};
                ep.width = op.spawn.width;
                ep.height = op.spawn.height;
                ep.rotation = op.spawn.local.rotation;
                ep.hp = op.spawn.hp;
                r = world.SetEntityProps(h, ep);
                if (r.IsErr()) {
                    return r;
                }
                Sprite2DComponent sp{};
                sp.size = Vec2(op.spawn.width, op.spawn.height);
                sp.zIndex = static_cast<int16_t>(op.spawn.kind);
                r = world.SetSprite2D(h, sp);
                if (r.IsErr()) {
                    return r;
                }
                break;
            }
            case StagedSceneOpKind::Destroy: {
                const EntityHandle h = world.Resolve(eu);
                if (!h.IsValid()) {
                    return Result<void>::Failure(
                        MakeRuntimeError(ErrorCode::NotFound, "destroy entity UUID not found", 9u));
                }
                Result<void> r = world.Destroy(EntityRef{world.Key(), h});
                if (r.IsErr()) {
                    return r;
                }
                break;
            }
            case StagedSceneOpKind::SetParent: {
                const EntityHandle ch = world.Resolve(eu);
                if (!ch.IsValid()) {
                    return Result<void>::Failure(MakeRuntimeError(ErrorCode::NotFound, "child UUID not found", 10u));
                }
                EntityHandle ph{};
                if (op.parentUuid.IsValid()) {
                    ph = world.Resolve(EntityUUID{op.parentUuid.high, op.parentUuid.low});
                    if (!ph.IsValid()) {
                        return Result<void>::Failure(
                            MakeRuntimeError(ErrorCode::NotFound, "parent UUID not found", 10u));
                    }
                }
                Result<void> r = world.SetParent(ch, ph);
                if (r.IsErr()) {
                    return r;
                }
                break;
            }
            case StagedSceneOpKind::SetLocalTransform: {
                const EntityHandle h = world.Resolve(eu);
                if (!h.IsValid()) {
                    return Result<void>::Failure(
                        MakeRuntimeError(ErrorCode::NotFound, "transform entity UUID not found", 11u));
                }
                const Transform2D local =
                    ComposeTransform2D(Vec2(op.transform.x, op.transform.y), op.transform.rotation, Vec2(op.transform.scaleX, op.transform.scaleY));
                Result<void> r = world.SetLocal(h, local);
                if (r.IsErr()) {
                    return r;
                }
                if (EntityPropsComponent* ep = world.GetEntityProps(h)) {
                    ep->rotation = op.transform.rotation;
                }
                break;
            }
            case StagedSceneOpKind::SetProps: {
                const EntityHandle h = world.Resolve(eu);
                if (!h.IsValid()) {
                    return Result<void>::Failure(
                        MakeRuntimeError(ErrorCode::NotFound, "props entity UUID not found", 12u));
                }
                MetaComponent mc = world.GetMeta(h) ? *world.GetMeta(h) : MetaComponent{};
                mc.kind = op.props.kind;
                mc.flags = op.props.flags;
                Result<void> r = world.SetMeta(h, mc);
                if (r.IsErr()) {
                    return r;
                }
                EntityPropsComponent ep = world.GetEntityProps(h) ? *world.GetEntityProps(h) : EntityPropsComponent{};
                ep.velocity = Vec2(op.props.vx, op.props.vy);
                ep.width = op.props.width;
                ep.height = op.props.height;
                ep.hp = op.props.hp;
                for (uint32_t c = 0u; c < 4u; ++c) {
                    ep.custom[c] = op.props.custom[c];
                }
                r = world.SetEntityProps(h, ep);
                if (r.IsErr()) {
                    return r;
                }
                if (Sprite2DComponent* sp = world.GetSprite2D(h)) {
                    sp->size = Vec2(op.props.width, op.props.height);
                }
                break;
            }
            case StagedSceneOpKind::SetSprite: {
                const EntityHandle h = world.Resolve(eu);
                if (!h.IsValid()) {
                    return Result<void>::Failure(
                        MakeRuntimeError(ErrorCode::NotFound, "sprite entity UUID not found", 13u));
                }
                Sprite2DComponent sp = world.GetSprite2D(h) ? *world.GetSprite2D(h) : Sprite2DComponent{};
                sp.textureAssetId = op.sprite.textureAssetId;
                sp.materialSlotId = op.sprite.materialSlotId;
                sp.atlasTileIndex = op.sprite.atlasTileIndex;
                sp.u0 = op.sprite.u0;
                sp.v0 = op.sprite.v0;
                sp.u1 = op.sprite.u1;
                sp.v1 = op.sprite.v1;
                sp.useExplicitUv = op.sprite.useExplicitUv;
                sp.colorRgba = op.sprite.colorRgba;
                sp.cornerRadius = op.sprite.cornerRadius;
                sp.zOrder = op.sprite.zOrder;
                const int32_t clampedLayer = op.sprite.sortLayer < -32768 ? -32768
                                           : (op.sprite.sortLayer > 32767 ? 32767 : op.sprite.sortLayer);
                sp.sortingLayer = static_cast<int16_t>(clampedLayer);
                sp.shape = static_cast<SpriteShape2D>(static_cast<uint8_t>(op.sprite.shape));
                sp.blend = static_cast<SpriteBlendMode2D>(static_cast<uint8_t>(op.sprite.blend));
                sp.sampler = static_cast<SpriteSamplerMode2D>(static_cast<uint8_t>(op.sprite.sampler));
                sp.visible = op.sprite.visible;
                if (const EntityPropsComponent* ep = world.GetEntityProps(h)) {
                    sp.size = Vec2(ep->width, ep->height);
                }
                Result<void> r = world.SetSprite2D(h, sp);
                if (r.IsErr()) {
                    return r;
                }
                break;
            }
        }
    }
    if (!world.Pending().IsEmpty()) {
        const Result<void> committed = world.Commit();
        if (committed.IsErr()) {
            return committed;
        }
    }
    if (ctx.HasCameraRequest()) {
        const ScriptCameraRequest req = ctx.CameraRequest();
        if (req.setPosition) {
            targetMeta.cameraX = req.x;
            targetMeta.cameraY = req.y;
        }
        if (req.setZoom) {
            targetMeta.cameraZoom = req.zoom;
        }
        if (req.setRotation) {
            targetMeta.cameraRotation = req.rotation;
        }
    }
    Result<unsigned> ref = world.Refresh();
    if (ref.IsErr()) {
        return ref.GetError();
    }
    return Result<void>::Success();
}

// ============================================================================
// Camera and canonical state
// ============================================================================

Result<void> Runtime2DAppImpl::StepCameraForCurrentDriver(WorldMetaState& targetMeta, float dt) noexcept {
    return ApplyStagedGameplayCameraStep(*this, targetMeta, dt);
}

uint64_t Runtime2DAppImpl::RecomputeCanonicalHash() noexcept {
    if (worldQuarantined) {
        worldStateHash = 0u;
        return 0u;
    }
    HashBuilder h;
    h.Str(StringView(meta.gameId));
    h.U32(meta.levelId);
    h.Str(StringView(meta.sceneName));
    h.Str(StringView(meta.activeLocale));
    h.U64(meta.simTick);
    h.U64(meta.rngState);
    h.U64(meta.rngInc);
    h.I32(meta.score);
    h.I32(meta.levelProgress);
    h.U32(meta.actionCount);
    h.U32(meta.jumpCount);
    h.F32(meta.cameraX);
    h.F32(meta.cameraY);
    h.F32(meta.cameraZoom);
    h.F32(meta.cameraRotation);
    h.U64(meta.vfxStepCount);
    h.U32(meta.scriptVersion);
    h.U32(meta.scriptFieldCount);
    for (uint32_t i = 0u; i < meta.scriptFieldCount && i < kMaxScriptFields; ++i) {
        h.U64(meta.scriptFields[i].fieldId);
        h.I64(meta.scriptFields[i].value);
    }

    const SceneWorld* sw = ActiveSceneWorld();
    if (sw != nullptr) {
        const auto& pool = sw->Entities();
        const uint32_t cap = pool.Capacity();
        uint32_t alive = 0u;
        for (uint32_t slot = 0u; slot < cap; ++slot) {
            const EntityHandle eh = pool.At(slot);
            if (eh.IsValid() && pool.IsAlive(eh)) {
                ++alive;
            }
        }
        h.U32(alive);
        for (uint32_t slot = 0u; slot < cap; ++slot) {
            const EntityHandle eh = pool.At(slot);
            if (!eh.IsValid() || !pool.IsAlive(eh)) {
                continue;
            }
            const EntityUUID eu = sw->Id(eh);
            const MetaComponent* mc = sw->GetMeta(eh);
            const bool isAct = (mc == nullptr) || mc->active;
            h.U8(isAct ? 1u : 0u);
            if (!isAct) {
                continue;
            }
            h.U64(eu.high);
            h.U64(eu.low);
            EntityUUID pu{};
            Transform2D local = Transform2D::Identity();
            if (const auto* node = sw->Tree().Get(eh)) {
                if (node->parent.IsValid() && pool.IsAlive(node->parent)) {
                    pu = sw->Id(node->parent);
                }
                local = node->local;
            }
            h.U64(pu.high);
            h.U64(pu.low);
            h.U32(mc != nullptr ? mc->kind : 0u);
            h.U32(mc != nullptr ? mc->flags : 0u);
            // Preserve the full affine basis, including zero scale, reflection
            // and shear. Decomposition can map distinct matrices to one TRS.
            h.F32(local.m00);
            h.F32(local.m01);
            h.F32(local.m02);
            h.F32(local.m10);
            h.F32(local.m11);
            h.F32(local.m12);
            const EntityPropsComponent* pr = sw->GetEntityProps(eh);
            const Sprite2DComponent* sp = sw->GetSprite2D(eh);
            h.F32(pr != nullptr ? pr->velocity.x : 0.0f);
            h.F32(pr != nullptr ? pr->velocity.y : 0.0f);
            h.F32(sp != nullptr ? sp->size.x : (pr != nullptr ? pr->width : 24.0f));
            h.F32(sp != nullptr ? sp->size.y : (pr != nullptr ? pr->height : 24.0f));
            h.I32(pr != nullptr ? pr->hp : 100);
            h.U32(sp != nullptr ? sp->colorRgba : 0xFFFFFFFFu);
            h.U32(sp != nullptr ? sp->atlasTileIndex : 0u);
            for (uint32_t c = 0u; c < 4u; ++c) {
                h.I64(pr != nullptr ? pr->custom[c] : 0);
            }
        }
    } else {
        h.U32(0u);
    }
    worldStateHash = h.Finish();
    return worldStateHash;
}

void Runtime2DAppImpl::AbortStepInStage(Error error, StringView category, StringView locKey,
                                        StringView diagOverride) noexcept {
    if (!hasStepError) {
        hasStepError = true;
        lastStepError = error;
        CopyUtf8(lastFatalError, sizeof(lastFatalError), !diagOverride.IsEmpty() ? diagOverride : error.message);
        LogEvent(diag::LogLevel::Error, category, locKey, StringView(lastFatalError), error.code);
    }
    if (kernel) {
        kernel->AbortFrame(lastStepError);
    }
}

void Runtime2DAppImpl::ClearBufferedUiActions() noexcept {
    pendingUiActionCount = 0u;
    stagedStepUiActionCount = 0u;
    stepUiActionsStaged = false;
    pendingUiAction = false;
    pendingUiLocaleToggle = false;
    pendingUiRestart = false;
}

void Runtime2DAppImpl::EnqueuePendingUiAction(uint32_t actionId) noexcept {
    if (pendingUiActionCount < kMaxBufferedUiActions) {
        pendingUiActionQueue[pendingUiActionCount++] = actionId;
    }
}

void Runtime2DAppImpl::RestoreStagedUiActionsOnRollback() noexcept {
    if (!stepUiActionsStaged) {
        return;
    }
    if (stagedStepUiActionCount > 0u) {
        uint32_t merged[kMaxBufferedUiActions]{};
        StagedScriptUiActionRecord mergedRecords[kMaxBufferedUiActions]{};
        uint32_t mergedCount = 0u;
        for (uint32_t i = 0u; i < stagedStepUiActionCount && mergedCount < kMaxBufferedUiActions; ++i) {
            merged[mergedCount] = stagedStepUiActions[i];
            mergedRecords[mergedCount] = stagedStepUiRecords[i];
            ++mergedCount;
        }
        for (uint32_t i = 0u; i < pendingUiActionCount && mergedCount < kMaxBufferedUiActions; ++i) {
            merged[mergedCount] = pendingUiActionQueue[i];
            mergedRecords[mergedCount] = scriptUiRecords[i];
            ++mergedCount;
        }
        for (uint32_t i = 0u; i < mergedCount; ++i) {
            pendingUiActionQueue[i] = merged[i];
            scriptUiRecords[i] = mergedRecords[i];
        }
        pendingUiActionCount = mergedCount;
    }
    stagedStepUiActionCount = 0u;
    stepUiActionsStaged = false;
}

// ============================================================================
// Unified Candidate World Transition Pipeline
// (Unifies LoadLevelTransactional, PrepareStagedRestartInStep, ApplyWorldSnapshotTransactional!)
// ============================================================================

Result<void> Runtime2DAppImpl::PrepareCandidateWorldTransition(
    CandidateWorldTransition& outTrans, const WorldMetaState& candidateMetaIn, const WorldSnapshotData* snapshotActors,
    bool runScriptReset, bool /*resetVfxToZero*/, uint64_t restoredVfxSteps, bool switchLocaleNow,
    bool deferCommit) noexcept {
    if (!worldManager || !syncPlanner || activeWorldKey == 0u) {
        return Result<void>::Failure(MakeRuntimeError(ErrorCode::InvalidState, "WorldManager uninitialized", 30u));
    }
    if (outTrans.pendingVfxGeneration != 0u) {
        CancelCandidateVfx(outTrans.pendingVfxGeneration);
    }
    outTrans.Reset();
    outTrans.meta = candidateMetaIn;
    outTrans.restoredVfxSteps = restoredVfxSteps;
    CopyUtf8(outTrans.prevLocale, sizeof(outTrans.prevLocale),
             loc ? loc->ActiveLocale().Tag() : StringView(meta.activeLocale));

    // Capture restorable script backup before touching scriptHost.
    if (!worldQuarantined && scriptHost != nullptr && scriptHost->CurrentVersion() > 0u) {
        Result<void> exp = ExportCheckedScriptFields(*scriptHost, outTrans.prevScriptFields, outTrans.prevScriptFieldCount);
        if (exp.IsErr()) {
            return exp;
        }
        outTrans.hasScriptBackup = true;
    }

    Result<WorldKey> nextKeyRes = worldManager->NextReplacementKey(activeWorldKey);
    if (nextKeyRes.IsErr()) {
        return nextKeyRes.GetError();
    }
    const WorldKey nextSceneKey = nextKeyRes.Value();
    outTrans.nextWorldKey = nextSceneKey;

    Unique<SceneWorld> candScene = MakeUnique<SceneWorld>(allocator, nextSceneKey, allocator, sceneEntityCapacity);
    if (!candScene) {
        return Result<void>::Failure(MakeRuntimeError(ErrorCode::OutOfMemory, "SceneWorld alloc failed", 10u));
    }
    Result<void> r = candScene->Initialize();
    if (r.IsErr()) {
        return r;
    }
    r = candScene->Reserve2DComponents(sceneEntityCapacity);
    if (r.IsErr()) {
        return r;
    }

    if (snapshotActors != nullptr) {
        r = PopulateSceneWorldFromSnapshot(*candScene, *snapshotActors);
        if (r.IsErr()) {
            return r;
        }
    }

    // Run script reset (IScriptWorldContext::ResetWorld if supported, else legacy Reset) on the candidate SceneWorld.
    if (runScriptReset && scriptHost != nullptr) {
        if (scriptHost->SupportsWorldContext() && scriptWorldCtx) {
            scriptWorldCtx->Bind(this, candScene.Get(), &outTrans.meta, ScriptCallPhase::ResetCandidate);
            r = scriptHost->ResetWorld(*scriptWorldCtx);
            outTrans.scriptMutated = true;
            if (r.IsOk() && scriptWorldCtx->ErrorLatch().hasError) {
                r = Result<void>::Failure(scriptWorldCtx->ErrorLatch().firstError);
            }
            if (r.IsOk()) {
                r = ApplyStagedScriptOpsToScene(*candScene, outTrans.meta, *scriptWorldCtx);
            }
            if (r.IsOk()) {
                r = PrepareStagedScriptUiOps(*scriptWorldCtx, outTrans.meta, outTrans.uiTx);
            }
            if (r.IsOk() && !scriptWorldCtx->StagedPresentationCommands().IsEmpty()) {
                r = PreflightStagedPresentationCommands(*scriptWorldCtx, nextSceneKey);
                outTrans.hasPresentationCommands = r.IsOk();
            }
            scriptWorldCtx->Unbind();
        } else {
            r = scriptHost->Reset();
            outTrans.scriptMutated = true;
        }
        if (r.IsErr()) {
            const StringView errMsg =
                !r.GetError().message.IsEmpty() ? r.GetError().message : scriptHost->LastDiagnostic();
            LogEvent(diag::LogLevel::Error, StringView("Runtime2D.Script"), StringView("rt.script_reset_error"),
                     errMsg, r.Code());
            AbortCandidateWorldTransition(outTrans, r.GetError());
            return r;
        }
        outTrans.meta.scriptVersion = scriptHost->CurrentVersion();
        if (scriptHost->SupportsWorldContext() && scriptWorldCtx) {
            r = scriptHost->ImportState(
                Span<const ScriptFieldKV>(outTrans.meta.scriptFields, outTrans.meta.scriptFieldCount));
        } else {
            r = ExportCheckedScriptFields(*scriptHost, outTrans.meta.scriptFields, outTrans.meta.scriptFieldCount);
        }
        if (r.IsErr()) {
            const StringView errMsg =
                !r.GetError().message.IsEmpty() ? r.GetError().message : scriptHost->LastDiagnostic();
            LogEvent(diag::LogLevel::Error, StringView("Runtime2D.Script"), StringView("rt.script_reset_error"),
                     errMsg, r.Code());
            AbortCandidateWorldTransition(outTrans, r.GetError());
            return r;
        }
    } else if (!runScriptReset && scriptHost != nullptr && snapshotActors != nullptr) {
        r = scriptHost->ImportState(
            Span<const ScriptFieldKV>(snapshotActors->scriptFields, snapshotActors->scriptFieldCount));
        outTrans.scriptMutated = true;
        if (r.IsErr()) {
            const StringView errMsg =
                !r.GetError().message.IsEmpty() ? r.GetError().message : scriptHost->LastDiagnostic();
            LogEvent(diag::LogLevel::Error, StringView("Runtime2D.Script"), StringView("rt.script_reset_error"),
                     errMsg, r.Code());
            AbortCandidateWorldTransition(outTrans, r.GetError());
            return r;
        }
    }

    // A failed undo may leave the localization service on the candidate language.
    // Every explicit recovery path must resynchronize it before lifting quarantine.
    if ((switchLocaleNow || worldQuarantined) && loc && outTrans.meta.activeLocale[0] != '\0' &&
        StringView(outTrans.meta.activeLocale) != StringView(outTrans.prevLocale)) {
        r = SwitchLocaleTransactional(StringView(outTrans.meta.activeLocale));
        if (r.IsErr()) {
            AbortCandidateWorldTransition(outTrans, r.GetError());
            return r;
        }
        outTrans.localeChanged = true;
    }

    // Prepare isolated camera copy (never mutates live camera until commit!).
    r = ApplyGameplayCameraForWorldTransition(*this, outTrans.cameraCopy, outTrans.meta, candScene.Get(),
                                              runScriptReset);
    if (r.IsErr()) {
        AbortCandidateWorldTransition(outTrans, r.GetError());
        return r;
    }

    // Validate candidate visibility job pass BEFORE atomic WorldManager::Replace.
    if (!deferCommit) {
        candidateVisibilityValid = false;
        Result<uint64_t> visRes =
            ExecuteVisibilityPass(*candScene, outTrans.cameraCopy, camera::CameraSample::FixedTick,
                                  outTrans.meta.simTick, true, candidateActorVisibility,
                                  candidateActorVisibilityCount, candidateVisibilityHash, candidateFixedVisibilityStats);
        if (visRes.IsErr()) {
            AbortCandidateWorldTransition(outTrans, visRes.GetError());
            return visRes.GetError();
        }
        candidateVisibilityValid = true;
    }

    const Vec2 vfxAnchor = ResolveVfxAnchorForMeta(outTrans.meta);
    r = SpawnCandidateVfx(nextSceneKey, vfxAnchor.x, vfxAnchor.y, outTrans.pendingVfxGeneration);
    if (r.IsOk()) {
        r = PrepareVfxOutputSet(outTrans.nextVfxOutputs, outTrans.pendingVfxGeneration,
                                hasLoadedVfxEffect ? &loadedVfxEffect : nullptr,
                                hasLoadedVfxEmitter ? &loadedVfxEmitter : nullptr);
    }
    if (r.IsErr()) {
        candidateVisibilityValid = false;
        AbortCandidateWorldTransition(outTrans, r.GetError());
        return r;
    }

    outTrans.scene = std::move(candScene);
    outTrans.active = true;
    return Result<void>::Success();
}

// The last fallible operation is Replace. Once it accepts the candidate,
// the caller must immediately publish metadata, effects and ownership.
Result<void> Runtime2DAppImpl::SealWorldTransition(CandidateWorldTransition& trans) noexcept {
    if (!trans.active || !worldManager || !trans.scene || !trans.scene->CanReplace()) {
        return MakeRuntimeError(ErrorCode::InvalidState, "world transition not ready", 84u);
    }
    const auto next = worldManager->NextReplacementKey(activeWorldKey);
    if (!next) {
        return next.GetError();
    }
    if (trans.scene->Key() != next.Value()) {
        return MakeRuntimeError(ErrorCode::StaleLease, "world transition key", 84u);
    }
    // ResetWorld may have initialized the bundle lazily. Finish its fallible
    // allocations before committing UI or changing the WorldManager key.
    if (livePresentation.bundle) {
        auto prepared = PreparePresentationWorld(next.Value(), livePresentation.bundle->sceneComponentRegistry,
                                                 trans.nextPresentation, trans.nextTweens);
        if (!prepared) return prepared;
        prepared = PrepareOffscreenRetirement();
        if (!prepared) return prepared;
    }
    const bool appliesUi = trans.uiTx.active;
    if (appliesUi) {
        auto result = CommitStagedUiTransaction(trans.uiTx, trans.meta);
#if defined(NOVA_RUNTIME2D_HAS_UI) && NOVA_RUNTIME2D_HAS_UI
        // Hosts can redraw a reset world before the next Update. Resolve the
        // committed fields and focus styles while the transition can still fail.
        if (result && uiEnabled && uiWindowStack.IsInitialized() && uiWindowStack.GetStackDepth() != 0u) {
            result = uiWindowStack.Update(0.0);
        }
#endif
        if (!result) {
            // A prefix of the UI commands may be visible. Do not advertise
            // a clean rollback even if the previous scene is still intact.
            EnterWorldQuarantine(result.GetError(), result.GetError());
            return result;
        }
    }
    const auto replaced = worldManager->Replace(activeWorldKey, trans.scene);
    if (!replaced) {
        if (appliesUi) {
            EnterWorldQuarantine(replaced.GetError(), replaced.GetError());
        }
        return replaced.GetError();
    }
    activeWorldKey = replaced.Value();
    ++worldDataVersion;
    return {};
}

void Runtime2DAppImpl::CommitCandidateWorldTransitionNoFail(CandidateWorldTransition& trans) noexcept {
    CommitCandidateVfx(activeWorldKey, trans.pendingVfxGeneration, trans.restoredVfxSteps, std::move(trans.nextVfxOutputs));
    trans.pendingVfxGeneration = 0u;
    camera = trans.cameraCopy;
    CommitGameplayCameraWorldTransition(this);
    meta = trans.meta;
#if defined(NOVA_RUNTIME2D_HAS_AI_PROBE) && (NOVA_RUNTIME2D_HAS_AI_PROBE == 1) && (!defined(NOVA_SHIPPING) || !NOVA_SHIPPING)
    devPumpedRaw = devCandidateRaw = devCommittedRaw = 0u;
    devPresentedExtract = 0u;
#endif
    ClearWorldQuarantine();
    ClearTransientError();
    if (kernel) {
        kernel->ClearHitstop();
    }
    DiscardRolledBackInputCandidate();
    input.EnterWorld(activeWorldKey);
    CancelHudPress();
    primaryOrigins = {};
    ClearBufferedUiActions();
    if (hostServices) {
        if (scriptLevels) scriptLevels->Invalidate();
        hostServices->asyncQueue.SetOwner(runtimeSessionId, activeWorldKey, worldDataVersion, true);
    }
#if defined(NOVA_RUNTIME2D_HAS_UI) && (NOVA_RUNTIME2D_HAS_UI == 1)
    OnWindowWorldChanged();
    if (uiEnabled && uiWindowStack.IsInitialized()) {
        (void)uiWindowStack.DrainActionEvents(Span<ui::UiActionEvent>(uiActionScratch, kMaxBufferedUiActions));
        uiWindowStack.BeginStep(meta.simTick + 1u);
    }
#endif
    CommitPresentationWorldNoFail(trans);
    if (livePresentation.bundle) {
        auto& b = *livePresentation.bundle;
        b.hasResetPresentationBatch = !b.stagedStepCmds.IsEmpty();
        if (b.hasResetPresentationBatch) CommitStagedPresentationCommands(meta.simTick);
    }
    uiRefreshPendingAfterCommit = true;
    visibilityReadyForFrame = false;
    PublishCandidateVisibilityForActiveWorld();
    (void)RecomputeCanonicalHash();
    SyncDevObservationWorldReset(meta.rngState);
    LogEvent(diag::LogLevel::Info, StringView("Runtime2D.Scene"), StringView("rt.level_load"),
             StringView(meta.sceneName));
    trans.Reset();
}

void Runtime2DAppImpl::AbortCandidateWorldTransition(CandidateWorldTransition& trans, Error primaryErr) noexcept {
    candidateVisibilityValid = false;
    InvalidateRuntimeJobCandidates(*this);
    AbortGameplayCameraWorldTransition(this);
    if (trans.pendingVfxGeneration != 0u) {
        CancelCandidateVfx(trans.pendingVfxGeneration);
    }
    if (trans.hasPresentationCommands && livePresentation.bundle) {
        auto& b = *livePresentation.bundle;
        b.stagedStepCmds.Clear();
        b.stagedAssemblyCmds.Clear();
        b.batchEntities.Clear();
    }
    if (trans.scriptMutated && scriptHost != nullptr) {
        if (trans.hasScriptBackup) {
            Result<void> sr = scriptHost->ImportState(
                Span<const ScriptFieldKV>(trans.prevScriptFields, trans.prevScriptFieldCount));
            if (sr.IsErr()) {
                EnterWorldQuarantine(primaryErr, sr.GetError());
            }
        } else if (!worldQuarantined) {
            EnterWorldQuarantine(
                primaryErr, MakeRuntimeError(ErrorCode::InvalidState, "missing script backup during rollback", 82u));
        }
    }
    if (trans.uiTx.active) {
        CancelStagedUiTransaction(trans.uiTx);
    }
    if (trans.localeChanged && loc && trans.prevLocale[0] != '\0') {
        const auto undo = SwitchLocaleTransactional(StringView(trans.prevLocale));
        if (undo.IsErr() && !worldQuarantined) {
            EnterWorldQuarantine(primaryErr, undo.GetError());
        }
    }
    trans.Reset();
}

Result<void> Runtime2DAppImpl::LoadLevelTransactional(uint32_t levelId, StringView sceneName) noexcept {
    // Preserve the empty-name fallback. Never let a truncated prefix reach OnReset.
    if (sceneName.Size() >= sizeof(meta.sceneName) || sceneName.ContainsEmbeddedNul() ||
        !sceneName.CheckUtf8().IsValid()) {
        return MakeRuntimeError(ErrorCode::InvalidArgument, "invalid level scene name", 30u);
    }
    // Export must succeed before invoking a caller's OnReset hook, whose side effects
    // cannot be rolled back. A quarantined host may only recover through a clean reset.
    if (!worldQuarantined && scriptHost != nullptr && scriptHost->CurrentVersion() > 0u) {
        uint32_t count = 0u;
        const Result<void> backup = ExportCheckedScriptFields(*scriptHost, stagedTransition.prevScriptFields, count);
        if (backup.IsErr()) {
            lastStepError = backup.GetError();
            CopyUtf8(lastFatalError, sizeof(lastFatalError), lastStepError.message);
            return backup;
        }
    }
    if (!legacySimScratch) {
        legacySimScratch = MakeUnique<WorldSnapshotData>(allocator);
        if (!legacySimScratch) {
            return Result<void>::Failure(MakeRuntimeError(ErrorCode::OutOfMemory, "sim scratch alloc failed", 30u));
        }
    }
    WorldSnapshotData& resetSnap = *legacySimScratch;
    ::new (&resetSnap) WorldSnapshotData{};
    CopyUtf8(resetSnap.gameId, sizeof(resetSnap.gameId), StringView(meta.gameId));
    CopyUtf8(resetSnap.activeLocale, sizeof(resetSnap.activeLocale), StringView(meta.activeLocale));
    resetSnap.rngState = initialRngSeed ^ (static_cast<uint64_t>(levelId) * UINT64_C(0x9E3779B97F4A7C15));
    resetSnap.rngInc = 1u;

    if (activeSim != nullptr) {
        Result<void> r = activeSim->OnReset(resetSnap, levelId, sceneName);
        CopyUtf8(resetSnap.gameId, sizeof(resetSnap.gameId), StringView(meta.gameId));
        CopyUtf8(resetSnap.activeLocale, sizeof(resetSnap.activeLocale), StringView(meta.activeLocale));
        if (r.IsErr()) {
            lastStepError = r.GetError();
            CopyUtf8(lastFatalError, sizeof(lastFatalError), lastStepError.message);
            return r;
        }
    } else {
        resetSnap.levelId = levelId == 0u ? 1u : levelId;
        CopyUtf8(resetSnap.sceneName, sizeof(resetSnap.sceneName),
                 sceneName.IsEmpty() ? StringView("stage_01") : sceneName);
    }

    Result<void> valid = ValidateWorldSnapshot(resetSnap);
    if (valid.IsErr()) {
        lastStepError = valid.GetError();
        CopyUtf8(lastFatalError, sizeof(lastFatalError), lastStepError.message);
        return valid;
    }

    WorldMetaState candMeta{};
    CopyUtf8(candMeta.gameId, sizeof(candMeta.gameId), StringView(resetSnap.gameId));
    candMeta.levelId = resetSnap.levelId;
    CopyUtf8(candMeta.sceneName, sizeof(candMeta.sceneName), StringView(resetSnap.sceneName));
    CopyUtf8(candMeta.activeLocale, sizeof(candMeta.activeLocale), StringView(resetSnap.activeLocale));
    candMeta.simTick = resetSnap.simTick;
    candMeta.rngState = resetSnap.rngState;
    candMeta.rngInc = resetSnap.rngInc;
    candMeta.score = resetSnap.score;
    candMeta.levelProgress = resetSnap.levelProgress;
    candMeta.actionCount = resetSnap.actionCount;
    candMeta.jumpCount = resetSnap.jumpCount;
    candMeta.cameraX = resetSnap.cameraX;
    candMeta.cameraY = resetSnap.cameraY;
    candMeta.cameraZoom = resetSnap.cameraZoom;
    candMeta.cameraRotation = resetSnap.cameraRotation;
    candMeta.vfxStepCount = 0u;

    Result<void> prep = PrepareCandidateWorldTransition(stagedTransition, candMeta, &resetSnap, true, true, 0u, false,
                                                        false);
    if (prep.IsErr()) {
        lastStepError = prep.GetError();
        CopyUtf8(lastFatalError, sizeof(lastFatalError), lastStepError.message);
        return prep;
    }
    Result<void> sealed = SealWorldTransition(stagedTransition);
    if (!sealed) {
        AbortCandidateWorldTransition(stagedTransition, sealed.GetError());
        return sealed;
    }
    CommitCandidateWorldTransitionNoFail(stagedTransition);
#if defined(NOVA_ENABLE_SPINE) && NOVA_ENABLE_SPINE
    // An external load can be presented before the first real-time tick. Sample
    // the new world's reset actors once, leaving fixed-only steps and redraws
    // read-only. The authoritative transition has already committed. A visual
    // error blocks extraction until the next update, never a second world reset.
    if (livePresentation.bundle) {
        auto& b = *livePresentation.bundle;
        if (b.spineActors && b.spineActors->HasActors()) {
            const auto initial = b.clockController.BeginRealtimeFrameUnits(0);
            if (!initial) {
                b.lastSpineAdvance = initial.GetError();
            } else if (!b.presentationScene) {
                b.lastSpineAdvance = MakeRuntimeError(ErrorCode::InvalidState, "initial pose has no scene", 1u);
            } else {
                const auto obs = b.clockController.FinishFixedBatchAndEnterUpdate(true);
                const auto pose = b.spineActors->Advance(*b.presentationScene, obs.presentationUpdateSeq, 0.0f);
                b.lastSpineAdvance = pose.IsErr() ? pose.GetError() : Error{};
            }
        }
    }
#endif
    return Result<void>::Success();
}

Result<void> Runtime2DAppImpl::PrepareStagedRestartInStep(uint32_t levelId, StringView sceneName) noexcept {
    if (!legacySimScratch) {
        legacySimScratch = MakeUnique<WorldSnapshotData>(allocator);
        if (!legacySimScratch) {
            return Result<void>::Failure(MakeRuntimeError(ErrorCode::OutOfMemory, "sim scratch alloc failed", 30u));
        }
    }
    WorldSnapshotData& resetSnap = *legacySimScratch;
    ::new (&resetSnap) WorldSnapshotData{};
    CopyUtf8(resetSnap.gameId, sizeof(resetSnap.gameId), StringView(stepBackupMeta.gameId));
    CopyUtf8(resetSnap.activeLocale, sizeof(resetSnap.activeLocale), StringView(candidateMeta.activeLocale));
    resetSnap.rngState = initialRngSeed ^ (static_cast<uint64_t>(levelId) * UINT64_C(0x9E3779B97F4A7C15));
    resetSnap.rngInc = 1u;

    if (activeSim != nullptr) {
        Result<void> r = activeSim->OnReset(resetSnap, levelId, sceneName);
        CopyUtf8(resetSnap.gameId, sizeof(resetSnap.gameId), StringView(stepBackupMeta.gameId));
        CopyUtf8(resetSnap.activeLocale, sizeof(resetSnap.activeLocale), StringView(candidateMeta.activeLocale));
        if (r.IsErr()) {
            return r;
        }
    } else {
        resetSnap.levelId = levelId == 0u ? 1u : levelId;
        CopyUtf8(resetSnap.sceneName, sizeof(resetSnap.sceneName),
                 sceneName.IsEmpty() ? StringView("stage_01") : sceneName);
    }

    Result<void> valid = ValidateWorldSnapshot(resetSnap);
    if (valid.IsErr()) {
        return valid;
    }

    WorldMetaState candMeta{};
    CopyUtf8(candMeta.gameId, sizeof(candMeta.gameId), StringView(resetSnap.gameId));
    candMeta.levelId = resetSnap.levelId;
    CopyUtf8(candMeta.sceneName, sizeof(candMeta.sceneName), StringView(resetSnap.sceneName));
    CopyUtf8(candMeta.activeLocale, sizeof(candMeta.activeLocale), StringView(resetSnap.activeLocale));
    candMeta.simTick = resetSnap.simTick;
    candMeta.rngState = resetSnap.rngState;
    candMeta.rngInc = resetSnap.rngInc;
    candMeta.score = resetSnap.score;
    candMeta.levelProgress = resetSnap.levelProgress;
    candMeta.actionCount = resetSnap.actionCount;
    candMeta.jumpCount = resetSnap.jumpCount;
    candMeta.cameraX = resetSnap.cameraX;
    candMeta.cameraY = resetSnap.cameraY;
    candMeta.cameraZoom = resetSnap.cameraZoom;
    candMeta.cameraRotation = resetSnap.cameraRotation;
    candMeta.vfxStepCount = 0u;

    Result<void> prep =
        PrepareCandidateWorldTransition(stagedTransition, candMeta, &resetSnap, true, true, 0u, false, true);
    if (prep.IsErr()) {
        return prep;
    }
    stepScriptMutated = stepScriptMutated || stagedTransition.scriptMutated;
    candidateMeta = stagedTransition.meta;
    stepWasRestart = true;
    return Result<void>::Success();
}

Result<void> Runtime2DAppImpl::ApplyWorldSnapshotTransactional(const WorldSnapshotData& candidate) noexcept {
    Result<void> valid = ValidateWorldSnapshot(candidate);
    if (valid.IsErr()) {
        LogEvent(diag::LogLevel::Warn, StringView("Runtime2D.Snapshot"), StringView("rt.snapshot_invalid"),
                 valid.GetError().message, valid.GetError().code);
        return valid;
    }
    WorldMetaState candMeta{};
    CopyUtf8(candMeta.gameId, sizeof(candMeta.gameId), StringView(candidate.gameId));
    candMeta.levelId = candidate.levelId;
    CopyUtf8(candMeta.sceneName, sizeof(candMeta.sceneName), StringView(candidate.sceneName));
    CopyUtf8(candMeta.activeLocale, sizeof(candMeta.activeLocale), StringView(candidate.activeLocale));
    candMeta.simTick = candidate.simTick;
    candMeta.rngState = candidate.rngState;
    candMeta.rngInc = candidate.rngInc;
    candMeta.score = candidate.score;
    candMeta.levelProgress = candidate.levelProgress;
    candMeta.actionCount = candidate.actionCount;
    candMeta.jumpCount = candidate.jumpCount;
    candMeta.cameraX = candidate.cameraX;
    candMeta.cameraY = candidate.cameraY;
    candMeta.cameraZoom = candidate.cameraZoom;
    candMeta.cameraRotation = candidate.cameraRotation;
    candMeta.vfxStepCount = candidate.vfxStepCount;
    candMeta.scriptVersion = candidate.scriptVersion;
    candMeta.scriptFieldCount = candidate.scriptFieldCount;
    for (uint32_t i = 0u; i < candidate.scriptFieldCount && i < kMaxScriptFields; ++i) {
        candMeta.scriptFields[i] = candidate.scriptFields[i];
    }

    Result<void> prep = PrepareCandidateWorldTransition(stagedTransition, candMeta, &candidate, false, false,
                                                        candidate.vfxStepCount, true, false);
    if (prep.IsErr()) {
        return prep;
    }
    Result<void> sealed = SealWorldTransition(stagedTransition);
    if (!sealed) {
        AbortCandidateWorldTransition(stagedTransition, sealed.GetError());
        return sealed;
    }
    CommitCandidateWorldTransitionNoFail(stagedTransition);
    return Result<void>::Success();
}

// ============================================================================
// Kernel Fixed-Step Stages & ADR-0018 Lightweight Infallible Atomic Commit
// ============================================================================

Result<void> Runtime2DAppImpl::SealFixedStep() noexcept {
    if (!stepActive || !stepInputBegun || input.StepPhase() != input::StepPhase::CandidateOpen) {
        return MakeRuntimeError(ErrorCode::InvalidState, "fixed step candidate missing", 84u);
    }
    if (stepVfxPrepared && !vfxSystem.HasPreparedStep()) {
        return MakeRuntimeError(ErrorCode::InvalidState, "VFX candidate missing", 84u);
    }
    if (stepWasRestart) {
        return SealWorldTransition(stagedTransition);
    }
    if (scriptWorldCtx && scriptWorldCtx->PreparedUiTx().active) {
        auto result = CommitStagedUiTransaction(scriptWorldCtx->PreparedUiTx(), candidateMeta);
        if (!result) {
            EnterWorldQuarantine(result.GetError(), result.GetError());
            return result;
        }
    }
    return {};
}

void Runtime2DAppImpl::OnFixedStepCommit(uint64_t /*committedTick*/) noexcept {
    if (!stepActive) {
        return;
    }
    stagedStepUiActionCount = 0u;
    stepUiActionsStaged = false;

    if (stepWasRestart) {
        // Finish the outgoing tick before the new scope invalidates its candidate.
        if (stepInputBegun) {
            (void)input.CommitStep(stepInputTick);
            stepInputBegun = false;
        }
        CommitCandidateWorldTransitionNoFail(stagedTransition);
        if (scriptWorldCtx) {
            scriptWorldCtx->Bind(nullptr, nullptr, nullptr, ScriptCallPhase::FixedStep);
        }
        ++committedStepCount;
        stepActive = false;
        stepWasRestart = false;
        stepHasScriptBackup = false;
        stepScriptMutated = false;
        stepSceneSynced = false;
        stepCameraStepped = false;
        stepVfxPrepared = false;
        stepBurstCount = 0u;
        stepLocaleChanged = false;
        candidateVisibilityValid = false;
        return;
    }

    // ADR-0018 strictly infallible zero-alloc O(1) VFX commit (prepared in FixedSimulate!).
    if (stepVfxPrepared) {
        if (vfxSystem.CommitPreparedStep()) {
            ++candidateMeta.vfxStepCount;
        }
        stepVfxPrepared = false;
    }
    stepBurstCount = 0u;

    if (stepInputBegun) {
        [[maybe_unused]] const auto committed = input.CommitStep(stepInputTick);
#if defined(NOVA_RUNTIME2D_HAS_AI_PROBE) && (NOVA_RUNTIME2D_HAS_AI_PROBE == 1) && (!defined(NOVA_SHIPPING) || !NOVA_SHIPPING)
        if (committed.IsOk() && devCandidateRaw != 0u) {
            devCommittedRaw = devCandidateRaw;
        }
        devCandidateRaw = 0u;
#endif
        stepInputBegun = false;
    }

    if (scriptLevels) scriptLevels->Publish();
    meta = candidateMeta;
    lastScriptOut = candidateScriptOut;
    if (scriptWorldCtx) scriptWorldCtx->CommitPresentationAcks(*this);
    CommitStagedPresentationCommands(meta.simTick);
    ClearStagedGameplayCameraOps(this);

    PublishCandidateVisibilityForActiveWorld();
    (void)RecomputeCanonicalHash();
    ++committedStepCount;
    uiRefreshPendingAfterCommit = true;

    stepActive = false;
    stepHasScriptBackup = false;
    stepScriptMutated = false;
    stepSceneSynced = false;
    stepCameraStepped = false;
    stepLocaleChanged = false;
    stepWasRestart = false;
}

void Runtime2DAppImpl::OnFixedStepRollback(uint64_t /*committedTick*/, Stage /*failedStage*/,
                                           Error firstError) noexcept {
    if (scriptLevels) scriptLevels->staged = {};
    ++rolledBackStepCount;
    pendingPauseRequest = false;
    if (!hasStepError) {
        hasStepError = true;
        lastStepError = firstError;
        CopyUtf8(lastFatalError, sizeof(lastFatalError), firstError.message);
        LogEvent(diag::LogLevel::Error, StringView("Runtime2D.Step"), StringView("rt.step_rollback"),
                 StringView(lastFatalError), firstError.code);
    }

    candidateVisibilityValid = false;
    InvalidateRuntimeJobCandidates(*this);

    if (stepVfxPrepared) {
        vfxSystem.DiscardPreparedStep();
        stepVfxPrepared = false;
    }
    stepBurstCount = 0u;
    RollbackStagedPresentationCommands();
    if (livePresentation.bundle) {
        livePresentation.bundle->batchEntities.Clear();
    }

    if (stagedTransition.active || stagedTransition.pendingVfxGeneration != 0u || stagedTransition.scene) {
        AbortCandidateWorldTransition(stagedTransition, lastStepError);
    }

    if (stepCameraStepped) {
        camera = stepCameraBackup;
        RestoreGameplayCameraBackup(this);
        stepCameraStepped = false;
    } else {
        ClearStagedGameplayCameraOps(this);
    }

    if (stepSceneSynced) {
        SceneWorld* sw = ActiveSceneWorld();
        if (sw != nullptr) {
            Result<void> rev = RestoreStepEntityBackup(*sw);
            if (rev.IsErr()) {
                EnterWorldQuarantine(lastStepError, rev.GetError());
            }
        } else {
            EnterWorldQuarantine(
                lastStepError, MakeRuntimeError(ErrorCode::InvalidState, "missing SceneWorld during rollback", 84u));
        }
        stepSceneSynced = false;
    }

    if (scriptWorldCtx && scriptWorldCtx->PreparedUiTx().active) {
        CancelStagedUiTransaction(scriptWorldCtx->PreparedUiTx());
    }
    if (scriptWorldCtx) {
        // Clear pending presentation receipt acks & staged buffers so a rolled-back
        // step can never leak acks into a subsequent commit.
        scriptWorldCtx->Bind(nullptr, nullptr, nullptr, ScriptCallPhase::FixedStep);
    }

    if (stepLocaleChanged && loc) {
        Result<void> locRev = SwitchLocaleTransactional(StringView(stepBackupMeta.activeLocale));
        if (locRev.IsErr()) {
            EnterWorldQuarantine(lastStepError, locRev.GetError());
        }
        stepLocaleChanged = false;
    }

    if (stepScriptMutated && scriptHost != nullptr) {
        if (!stepHasScriptBackup) {
            EnterWorldQuarantine(
                lastStepError,
                MakeRuntimeError(ErrorCode::InvalidState, "missing script backup during step rollback", 85u));
        } else {
            Result<void> sr =
                scriptHost->ImportState(Span<const ScriptFieldKV>(stepScriptBackup, stepScriptBackupCount));
            if (sr.IsErr()) {
                EnterWorldQuarantine(lastStepError, sr.GetError());
            }
        }
        stepScriptMutated = false;
    }

    if (stepInputBegun) {
        (void)input.RollbackStep(stepInputTick);
        stepInputBegun = false;
    }

    RestoreStagedUiActionsOnRollback();
    pendingUiAction = false;
    pendingUiLocaleToggle = false;
    pendingUiRestart = false;

    meta = stepBackupMeta;
    candidateMeta = stepBackupMeta;
    currentStepInput = SimulationInput{};
    lastScriptOut = ScriptTickOutput{};
    candidateScriptOut = ScriptTickOutput{};

    stepActive = false;
    stepHasScriptBackup = false;
    stepWasRestart = false;
}

#if defined(NOVA_RUNTIME2D_HAS_UI) && (NOVA_RUNTIME2D_HAS_UI == 1)
namespace {
void CopyUiAction(StagedScriptUiActionRecord& rec, const ui::UiActionEvent& event) noexcept {
    rec.sequence = event.sourceSequence;
    rec.actionId = event.actionId;
    CopyUtf8(rec.windowId, sizeof(rec.windowId), event.windowId.View());
    CopyUtf8(rec.actionName, sizeof(rec.actionName), event.actionName.View());
    CopyUtf8(rec.sourceElementId, sizeof(rec.sourceElementId), event.sourceElementId.View());
    switch (event.arg.type) {
        case ui::UiActionArgType::Int64:
            snprintf(rec.arg, sizeof(rec.arg), "%lld", static_cast<long long>(event.arg.intValue));
            break;
        case ui::UiActionArgType::Float64:
            snprintf(rec.arg, sizeof(rec.arg), "%.17g", event.arg.floatValue);
            break;
        case ui::UiActionArgType::Bool:
            CopyUtf8(rec.arg, sizeof(rec.arg), StringView(event.arg.boolValue ? "true" : "false"));
            break;
        case ui::UiActionArgType::Text:
            CopyUtf8(rec.arg, sizeof(rec.arg), event.arg.textValue.View());
            break;
        default:
            rec.arg[0] = '\0';
            break;
    }
}
} // namespace

void Runtime2DAppImpl::DiscardPausedUiActions() noexcept {
    // The window stack can hold more events than the script ABI accepts in one batch.
    while (uiWindowStack.DrainActionEvents({uiActionScratch, kMaxBufferedUiActions}) != 0u) {
    }
    // Reset input deduplication between UI frames without advancing the target simulation tick.
    uiWindowStack.BeginStep(meta.simTick + 1u);
}

// A project opts in only with paused_ui_ callbacks and handles them in its world_is_paused branch.
// StageUpdate dispatches the frozen actions once, outside pointer callbacks and fixed-step commits.
Result<void> Runtime2DAppImpl::DispatchPausedScriptUi() noexcept {
    SceneWorld* scene = ActiveSceneWorld();
    if (!scene || !scriptWorldCtx || !scriptHost || !scriptHost->SupportsWorldContext()) {
        DiscardPausedUiActions();
        return {};
    }

    // Freeze all opted-in events or reject the whole batch before any script can run.
    const StringView prefix("paused_ui_");
    const Span<const ui::UiActionEvent> actions = uiWindowStack.PendingActionEvents();
    uint32_t count = 0u;
    for (size_t i = 0; i < actions.Size(); ++i) {
        const ui::UiActionEvent& event = actions[i];
        const StringView name = event.actionName.View();
        if (name.Size() > prefix.Size() && name.StartsWith(prefix)) {
            if (count == kMaxBufferedUiActions) {
                DiscardPausedUiActions();
                return MakeRuntimeError(ErrorCode::OutOfCapacity, "paused UI action batch too large", 23u);
            }
            CopyUiAction(scriptUiRecords[count++], event);
        }
    }
    DiscardPausedUiActions();
    if (count == 0u) {
        return {};
    }

    stagedStepUiActionCount = count;
    candidateMeta = meta;
    ScriptWorldContextAdapter& ctx = *scriptWorldCtx;
    ctx.Bind(this, scene, &candidateMeta, ScriptCallPhase::FixedStep, true);
    stagedStepUiActionCount = 0u;
    Result<void> result = scriptHost->StepWorld(ctx);
    if (result && ctx.ErrorLatch().hasError) {
        result = ctx.ErrorLatch().firstError;
    }
    if (result && (ctx.StagedSceneOps().Size() || ctx.StagedVfxEvents().Size() || ctx.HasCameraRequest() ||
                   HasStagedGameplayCameraOps(this))) {
        result = MakeRuntimeError(ErrorCode::InvalidState, "paused UI cannot submit gameplay operations", 23u);
    }
    if (!result) {
        ClearStagedGameplayCameraOps(this);
        ctx.Unbind();
        ctx.Bind(nullptr, nullptr, nullptr, ScriptCallPhase::FixedStep);
        return result;
    }

    // Each stack/locale operation commits independently. Never apply a prefix, or silently
    // discard UI commands on a world transition. One UI operation may accompany pause/resume.
    const bool replaceWorld = ctx.HasRestartRequest() || ctx.HasLevelSwitchRequest();
    if (ctx.StagedUiOps().Size() > (replaceWorld ? 0u : 1u)) {
        ctx.Unbind();
        ctx.Bind(nullptr, nullptr, nullptr, ScriptCallPhase::FixedStep);
        return MakeRuntimeError(ErrorCode::InvalidState, "paused UI requires a single atomic operation", 23u);
    }
    if (replaceWorld) {
        // ResetWorld reuses the same adapter. Freeze the request and unbind before entering it.
        const uint32_t level = ctx.HasRestartRequest() ? meta.levelId : ctx.RequestedLevelId();
        char sceneName[48]{};
        CopyUtf8(sceneName, sizeof(sceneName), ctx.HasRestartRequest() ? StringView(meta.sceneName)
                                                                     : ctx.RequestedSceneName());
        if (scriptLevels && ctx.HasLevelSwitchRequest()) {
            scriptLevels->Stage(level, StringView(sceneName), true);
            ctx.Unbind();
            scriptLevels->Publish();
            return {};
        }
        ctx.Unbind();
        result = LoadLevelTransactional(level, StringView(sceneName));
        if (result) {
            pendingPauseRequest = true;
            pendingPauseValue = false;
        }
        return result;
    }
    result = ApplyStagedScriptUiOps(ctx, candidateMeta);
    if (result && stepLocaleChanged) {
        CopyUtf8(meta.activeLocale, sizeof(meta.activeLocale), StringView(candidateMeta.activeLocale));
        stepLocaleChanged = false;
        (void)RecomputeCanonicalHash();
    }
    if (result) ctx.CommitPresentationAcks(*this);
    if (result && ctx.HasPauseRequest()) {
        pendingPauseRequest = true;
        pendingPauseValue = ctx.RequestedPaused();
    }
    ctx.Unbind();
    if (!result) {
        ctx.Bind(nullptr, nullptr, nullptr, ScriptCallPhase::FixedStep);
    }
    return result;
}
#endif

void Runtime2DAppImpl::StageFirst(float dt) noexcept {
    if (hasStepError) {
        return;
    }
    if (worldQuarantined) {
        AbortStepInStage(
            MakeRuntimeError(ErrorCode::InvalidState, "world quarantined; explicit snapshot or level recovery required",
                             80u),
            StringView("Runtime2D.Recovery"), StringView("rt.world_quarantined"));
        return;
    }

    if (scriptLevels) scriptLevels->staged = {};
    ClearStagedGameplayCameraOps(this);
    stepActive = true;
    stepHasScriptBackup = false;
    stepScriptMutated = false;
    stepInputBegun = false;
    stepSceneSynced = false;
    stepCameraStepped = false;
    stepVfxPrepared = false;
    stepBurstCount = 0u;
    stepLocaleChanged = false;
    stepWasRestart = false;
    candidateVisibilityValid = false;
    InvalidateRuntimeJobCandidates(*this);
    lastStepStructureChanges = 0u;
    lastStepCandidateBytes = sizeof(WorldMetaState);
    lastStepJobWaitNs = 0u;

    stepBackupMeta = meta;
    candidateMeta = meta;
    ++candidateMeta.simTick;
    pendingUiAction = false;
    pendingUiLocaleToggle = false;
    pendingUiRestart = false;

    if (scriptHost != nullptr && scriptHost->CurrentVersion() > 0u) {
        stepScriptBackupCount = 0u;
        Result<void> exp =
            ExportCheckedScriptFields(*scriptHost, stepScriptBackup, stepScriptBackupCount);
        if (exp.IsErr()) {
            AbortStepInStage(exp.GetError(), StringView("Runtime2D.Script"),
                             StringView("rt.script_backup_export_error"));
            return;
        }
        stepHasScriptBackup = true;
        stepBackupMeta.scriptFieldCount = stepScriptBackupCount;
        for (uint32_t i = 0u; i < stepScriptBackupCount && i < kMaxScriptFields; ++i) {
            stepBackupMeta.scriptFields[i] = stepScriptBackup[i];
        }
    }

    // Capture lightweight SceneWorld entity backup & previous transforms for render interpolation!
    if (SceneWorld* sw = ActiveSceneWorld()) {
        Result<void> bk = CaptureStepEntityBackup(*sw);
        if (bk.IsErr()) {
            AbortStepInStage(bk.GetError(), StringView("Runtime2D.Scene"), StringView("rt.scene_backup_error"));
            return;
        }
        stepSceneSynced = true;
        const Result<void> captured = sw->CapturePrevTransforms();
        if (captured.IsErr()) {
            AbortStepInStage(captured.GetError(), StringView("Runtime2D.Scene"), StringView("rt.prev_capture_error"));
            return;
        }
    }

    [[maybe_unused]] const bool retryingInput = input.StepPhase() == input::StepPhase::RollbackPendingRetry;
    stepInputTick = input.Router().Tick() + 1u;
    Result<const input::ActionFrame*> begun = input.BeginStep(stepInputTick);
#if defined(NOVA_RUNTIME2D_HAS_AI_PROBE) && (NOVA_RUNTIME2D_HAS_AI_PROBE == 1) && (!defined(NOVA_SHIPPING) || !NOVA_SHIPPING)
    if (!retryingInput) {
        devCandidateRaw = begun.IsOk() ? devPumpedRaw : 0u;
        devPumpedRaw = 0u;
    }
#endif
    if (begun.IsErr()) {
        AbortStepInStage(begun.GetError(), StringView("Runtime2D.Input"), StringView("rt.input_step_error"));
        return;
    }
    stepInputBegun = true;

#if defined(NOVA_RUNTIME2D_HAS_UI) && (NOVA_RUNTIME2D_HAS_UI == 1)
    if (!retryingInput && pendingUiActionCount == 0u && uiEnabled && uiWindowStack.IsInitialized()) {
        const size_t count = uiWindowStack.DrainActionEvents(
            Span<ui::UiActionEvent>(uiActionScratch, kMaxBufferedUiActions));
        for (size_t i = 0u; i < count; ++i) {
            if (pendingUiActionCount >= kMaxBufferedUiActions) {
                break;
            }
            const ui::UiActionEvent& event = uiActionScratch[i];
            CopyUiAction(scriptUiRecords[pendingUiActionCount], event);
            EnqueuePendingUiAction(event.actionId);
        }
    }
#endif
    stagedStepUiActionCount = 0u;
    for (uint32_t i = 0u; i < pendingUiActionCount && i < kMaxBufferedUiActions; ++i) {
        const uint32_t aid = pendingUiActionQueue[i];
        stagedStepUiActions[stagedStepUiActionCount] = aid;
        stagedStepUiRecords[stagedStepUiActionCount] = scriptUiRecords[i];
        ++stagedStepUiActionCount;
        if (!legacyHudFixtureEnabled) {
            continue;
        }
        if (aid == kUiActionPrimary) {
            pendingUiAction = true;
        } else if (aid == kUiActionToggleLocale) {
            pendingUiLocaleToggle = true;
        } else if (aid == kUiActionRestart) {
            pendingUiRestart = true;
        }
    }
    pendingUiActionCount = 0u;
    stepUiActionsStaged = true;

#if defined(NOVA_RUNTIME2D_HAS_UI) && (NOVA_RUNTIME2D_HAS_UI == 1)
    // Late actions belong to the next tick. Retries must not reset its deduplication window.
    if (!retryingInput && uiEnabled && uiWindowStack.IsInitialized()) {
        uiWindowStack.BeginStep(candidateMeta.simTick + 1u);
    }
#endif
    currentStepInput = input.BuildSimulationInput(candidateMeta.simTick, dt, pendingUiAction);
    if (currentStepInput.jumpBuffered) {
        (void)input.ConsumeBuffered(kActionJump);
    }
}

void Runtime2DAppImpl::FixedDecision(float) noexcept {
    if (hasStepError || !stepActive) {
        return;
    }
    if (pendingUiLocaleToggle && loc && registeredLocales.Size() >= 2u) {
        const StringView cur(candidateMeta.activeLocale);
        StringView next = StringView(registeredLocales.Data()[0].localeTag);
        for (size_t i = 0u; i < registeredLocales.Size(); ++i) {
            if (StringView(registeredLocales.Data()[i].localeTag) == cur) {
                next = StringView(registeredLocales.Data()[(i + 1u) % registeredLocales.Size()].localeTag);
                break;
            }
        }
        if (SwitchLocaleTransactional(next).IsOk()) {
            CopyUtf8(candidateMeta.activeLocale, sizeof(candidateMeta.activeLocale), next);
            stepLocaleChanged = true;
        }
    }
    if (pendingUiRestart) {
        char sceneBuf[48]{};
        CopyUtf8(sceneBuf, sizeof(sceneBuf), StringView(meta.sceneName));
        Result<void> rr = PrepareStagedRestartInStep(meta.levelId, StringView(sceneBuf));
        if (rr.IsErr()) {
            AbortStepInStage(rr.GetError(), StringView("Runtime2D.Scene"), StringView("rt.ui_restart_error"));
        }
        return;
    }

    SceneWorld* sw = ActiveSceneWorld();
    candidateScriptOut = ScriptTickOutput{};

    // Path A (Primary RFC-0012 Path): IScriptWorldContext zero-copy SceneWorld step!
    if (scriptHost != nullptr && scriptHost->CurrentVersion() > 0u && scriptHost->SupportsWorldContext() &&
        scriptWorldCtx && sw != nullptr) {
        scriptWorldCtx->Bind(this, sw, &candidateMeta, ScriptCallPhase::FixedStep);
        Result<void> sr = scriptHost->StepWorld(*scriptWorldCtx);
        stepScriptMutated = true;
        if (sr.IsOk() && scriptWorldCtx->ErrorLatch().hasError) {
            sr = Result<void>::Failure(scriptWorldCtx->ErrorLatch().firstError);
        }
        if (sr.IsErr()) {
            scriptWorldCtx->Unbind();
            AbortStepInStage(sr.GetError(), StringView("Runtime2D.Script"), StringView("rt.script_error"),
                             scriptHost->LastDiagnostic());
            return;
        }
        candidateMeta.scriptVersion = scriptHost->CurrentVersion();
        const Result<void> imported = scriptHost->ImportState(
            Span<const ScriptFieldKV>(candidateMeta.scriptFields, candidateMeta.scriptFieldCount));
        if (imported.IsErr()) {
            scriptWorldCtx->Unbind();
            AbortStepInStage(imported.GetError(), StringView("Runtime2D.Script"),
                             StringView("rt.script_candidate_import_error"), scriptHost->LastDiagnostic());
            return;
        }

        if (scriptWorldCtx->HasLevelSwitchRequest() && scriptLevels) {
            // Continue the original world. A rejected step must not enqueue an external read.
            scriptLevels->Stage(scriptWorldCtx->RequestedLevelId(), scriptWorldCtx->RequestedSceneName(), false);
        } else if (scriptWorldCtx->HasLevelSwitchRequest()) {
            const uint32_t nextLvl = scriptWorldCtx->RequestedLevelId();
            char nextScene[48]{};
            CopyUtf8(nextScene, sizeof(nextScene), scriptWorldCtx->RequestedSceneName());
            scriptWorldCtx->Unbind();
            Result<void> lr = PrepareStagedRestartInStep(nextLvl, StringView(nextScene));
            if (lr.IsErr()) {
                AbortStepInStage(lr.GetError(), StringView("Runtime2D.Scene"), StringView("rt.level_switch_error"));
            }
            return;
        }
        if (scriptWorldCtx->HasRestartRequest()) {
            char curScene[48]{};
            CopyUtf8(curScene, sizeof(curScene), StringView(meta.sceneName));
            scriptWorldCtx->Unbind();
            Result<void> rr = PrepareStagedRestartInStep(meta.levelId, StringView(curScene));
            if (rr.IsErr()) {
                AbortStepInStage(rr.GetError(), StringView("Runtime2D.Scene"), StringView("rt.restart_error"));
            }
            return;
        }
        if (scriptWorldCtx->HasPauseRequest()) {
            pendingPauseRequest = true;
            pendingPauseValue = scriptWorldCtx->RequestedPaused();
        }

        Result<void> applyScene = ApplyStagedScriptOpsToScene(*sw, candidateMeta, *scriptWorldCtx);
        if (applyScene.IsErr()) {
            scriptWorldCtx->Unbind();
            AbortStepInStage(applyScene.GetError(), StringView("Runtime2D.Scene"), StringView("rt.scene_sync_error"));
            return;
        }
        stepSceneSynced = true;
        const auto attachments = scriptWorldCtx->ResolveVfxEventAttachments();
        if (attachments.IsErr()) {
            scriptWorldCtx->Unbind();
            AbortStepInStage(attachments.GetError(), StringView("Runtime2D.Vfx"), StringView("rt.vfx_attach_error"));
            return;
        }
        Result<void> applyUi =
            PrepareStagedScriptUiOps(*scriptWorldCtx, candidateMeta, scriptWorldCtx->PreparedUiTx());
        Result<void> applyPres = Result<void>::Success();
        if (applyUi.IsOk() && !scriptWorldCtx->StagedPresentationCommands().IsEmpty()) {
            applyPres = PreflightStagedPresentationCommands(*scriptWorldCtx);
        }
        scriptWorldCtx->Unbind();
        if (applyUi.IsErr()) {
            AbortStepInStage(applyUi.GetError(), StringView("Runtime2D.UI"), StringView("rt.script_ui_error"));
            return;
        }
        if (applyPres.IsErr()) {
            AbortStepInStage(applyPres.GetError(), StringView("Runtime2D.Presentation"),
                             StringView("rt.presentation_preflight_error"));
            return;
        }
        return;
    }

    // Path B (Compatibility Path): Legacy IScriptHost2D::Step + CustomSimulation IGameSimulation::OnFixedTick.
    const ScriptTickOutput* scriptPtr = nullptr;
    if (scriptHost != nullptr && scriptHost->CurrentVersion() > 0u) {
        ScriptTickInput sin{};
        sin.simTick = candidateMeta.simTick;
        sin.moveX = currentStepInput.move.x;
        sin.moveY = currentStepInput.move.y;
        sin.jumpPressed = currentStepInput.jumpJustPressed || currentStepInput.jumpBuffered;
        sin.primaryPressed = currentStepInput.primaryJustPressed;
        sin.secondaryPressed = currentStepInput.secondaryJustPressed;
        sin.uiActionClicked = currentStepInput.uiActionTriggered;
        sin.levelId = candidateMeta.levelId;

        // A host can partially update its fields before reporting a rejected step.
        stepScriptMutated = true;
        Result<void> scriptRes = scriptHost->Step(sin, candidateScriptOut);
        if (scriptRes.IsErr()) {
            candidateScriptOut = ScriptTickOutput{};
            AbortStepInStage(scriptRes.GetError(), StringView("Runtime2D.Script"), StringView("rt.script_error"),
                             scriptHost->LastDiagnostic());
            return;
        }
        candidateMeta.scriptVersion = candidateScriptOut.scriptVersion;
        uint32_t sfCount = 0u;
        Result<void> expRes =
            ExportCheckedScriptFields(*scriptHost, candidateMeta.scriptFields, sfCount);
        if (expRes.IsErr()) {
            AbortStepInStage(expRes.GetError(), StringView("Runtime2D.Script"),
                             StringView("rt.script_post_export_error"), scriptHost->LastDiagnostic());
            return;
        }
        candidateMeta.scriptFieldCount = sfCount;
        scriptPtr = &candidateScriptOut;
    }

    if (activeSim != nullptr && sw != nullptr) {
        if (!legacySimScratch) {
            legacySimScratch = MakeUnique<WorldSnapshotData>(allocator);
            if (!legacySimScratch) {
                AbortStepInStage(MakeRuntimeError(ErrorCode::OutOfMemory, "sim scratch OOM", 31u),
                                 StringView("Runtime2D.Sim"), StringView("rt.sim_error"));
                return;
            }
        }
        WorldSnapshotData& scratch = *legacySimScratch;
        Result<void> ex = ExportSceneWorldToSnapshot(*sw, candidateMeta, scratch, false);
        if (ex.IsErr()) {
            AbortStepInStage(ex.GetError(), StringView("Runtime2D.Sim"), StringView("rt.sim_error"));
            return;
        }
        Result<void> simRes = activeSim->OnFixedTick(scratch, currentStepInput, scriptPtr);
        if (simRes.IsErr()) {
            AbortStepInStage(simRes.GetError(), StringView("Runtime2D.Sim"), StringView("rt.sim_error"));
            return;
        }
        // Copy updated metadata back to candidateMeta and sync actors into SceneWorld.
        candidateMeta.levelId = scratch.levelId;
        CopyUtf8(candidateMeta.sceneName, sizeof(candidateMeta.sceneName), StringView(scratch.sceneName));
        candidateMeta.rngState = scratch.rngState;
        candidateMeta.rngInc = scratch.rngInc;
        candidateMeta.score = scratch.score;
        candidateMeta.levelProgress = scratch.levelProgress;
        candidateMeta.actionCount = scratch.actionCount;
        candidateMeta.jumpCount = scratch.jumpCount;
        candidateMeta.cameraX = scratch.cameraX;
        candidateMeta.cameraY = scratch.cameraY;
        candidateMeta.cameraZoom = scratch.cameraZoom;
        candidateMeta.cameraRotation = scratch.cameraRotation;
        lastStepCandidateBytes = sizeof(WorldMetaState);

        Result<void> popRes = PopulateSceneWorldFromSnapshot(*sw, scratch);
        if (popRes.IsErr()) {
            AbortStepInStage(popRes.GetError(), StringView("Runtime2D.Scene"), StringView("rt.scene_sync_error"));
            return;
        }
        stepSceneSynced = true;
    }
}

void Runtime2DAppImpl::FixedStructuralCommit(float) noexcept {
    if (hasStepError || !stepActive || stepWasRestart) {
        return;
    }
    if (const SceneWorld* sw = ActiveSceneWorld()) {
        const auto& pool = sw->Entities();
        uint32_t alive = 0u;
        for (uint32_t s = 0u; s < pool.Capacity(); ++s) {
            const EntityHandle h = pool.At(s);
            if (h.IsValid() && pool.IsAlive(h)) {
                ++alive;
            }
        }
        lastStepActorCount = alive;
    }
}

void Runtime2DAppImpl::FixedHierarchy(float) noexcept {
    if (hasStepError || !stepActive || stepWasRestart) {
        return;
    }
    if (SceneWorld* sw = ActiveSceneWorld()) {
        Result<unsigned> refreshed = sw->Refresh();
        if (refreshed.IsErr()) {
            AbortStepInStage(refreshed.GetError(), StringView("Runtime2D.Scene"),
                             StringView("rt.scene_hierarchy_error"));
        }
    }
}

void Runtime2DAppImpl::FixedGatherInputs(float) noexcept {
    if (hasStepError || !stepActive || stepWasRestart) {
        return;
    }
    if (!stepCameraStepped) {
        stepCameraBackup = camera;
        CaptureGameplayCameraBackup(this);
        stepCameraStepped = true;
    }
}

void Runtime2DAppImpl::FixedSimulate(float dt) noexcept {
    if (hasStepError || !stepActive || stepWasRestart) {
        return;
    }
    if (!stepCameraStepped) {
        stepCameraBackup = camera;
        CaptureGameplayCameraBackup(this);
        stepCameraStepped = true;
    }
    Result<void> camRes = StepCameraForCurrentDriver(candidateMeta, dt);
    if (camRes.IsErr()) {
        AbortStepInStage(camRes.GetError(), StringView("Runtime2D.Camera"), StringView("rt.camera_step_error"));
        return;
    }

    // ADR-0018 two-phase VFX fixed step: ALL fallible transform staging and particle/trail simulation
    // happen HERE in FixedSimulate BEFORE onCommit; onCommit only executes infallible CommitPreparedStep()!
    if (vfxHandle.IsValid()) {
        const Vec2 vfxAnchor = ResolveVfxAnchorForMeta(candidateMeta);
        Result<void> trRes = vfxSystem.StageEffectTransform(vfxHandle, vfx::Vec3(vfxAnchor.x, vfxAnchor.y, 0.0f), 0.0f,
                                                            Vec2(1.0f, 1.0f));
        if (trRes.IsErr()) {
            AbortStepInStage(trRes.GetError(), StringView("Runtime2D.Vfx"), StringView("rt.vfx_transform_error"));
            return;
        }
    }
    Result<void> prepVfx = vfxSystem.PrepareFixedStepWithBursts(
        candidateMeta.simTick, dt, Span<const vfx::FixedStepBurst>(stepBursts, stepBurstCount));
    if (prepVfx.IsErr()) {
        AbortStepInStage(prepVfx.GetError(), StringView("Runtime2D.Vfx"), StringView("rt.vfx_step_error"));
        return;
    }
    stepVfxPrepared = true;
}

void Runtime2DAppImpl::StagePostUpdate(float) noexcept {
    if (hasStepError || !stepActive) {
        return;
    }
    const SceneWorld* scene = stepWasRestart ? stagedTransition.scene.Get() : ActiveSceneWorld();
    const camera::Camera2DSystem& cam = stepWasRestart ? stagedTransition.cameraCopy : camera;
    if (scene == nullptr) {
        AbortStepInStage(MakeRuntimeError(ErrorCode::InvalidState, "visibility scene unavailable"),
                         StringView("Runtime2D.Scene"), StringView("rt.job_vis_error"));
        return;
    }
    Result<uint64_t> visRes =
        ExecuteVisibilityPass(*scene, cam, camera::CameraSample::FixedTick, candidateMeta.simTick, true,
                              candidateActorVisibility, candidateActorVisibilityCount, candidateVisibilityHash,
                              candidateFixedVisibilityStats);
    if (visRes.IsErr()) {
        AbortStepInStage(visRes.GetError(), StringView("Runtime2D.Jobs"), StringView("rt.job_vis_error"));
        return;
    }
    candidateVisibilityValid = true;
}

Result<void> Runtime2DApp::LoadLevel(uint32_t levelId, StringView sceneName) noexcept {
    if (!CanDriveWorld()) {
        return Result<void>::Failure(MakeRuntimeError(ErrorCode::InvalidState, "Runtime2DApp not initialized", 30u));
    }
    return m_impl->LoadLevelTransactional(levelId, sceneName);
}

Result<void> Runtime2DApp::Restart() noexcept {
    if (!CanDriveWorld()) {
        return Result<void>::Failure(MakeRuntimeError(ErrorCode::InvalidState, "Runtime2DApp not initialized", 31u));
    }
    char sceneBuf[48]{};
    CopyUtf8(sceneBuf, sizeof(sceneBuf), StringView(m_impl->meta.sceneName));
    return LoadLevel(m_impl->meta.levelId, StringView(sceneBuf));
}

Result<void> Runtime2DApp::ApplyWorldSnapshot(const WorldSnapshotData& snapshot) noexcept {
    if (!CanDriveWorld()) {
        return Result<void>::Failure(MakeRuntimeError(ErrorCode::InvalidState, "Runtime2DApp not initialized", 38u));
    }
    return m_impl->ApplyWorldSnapshotTransactional(snapshot);
}

uint64_t Runtime2DApp::ComputeWorldStateHash() const noexcept {
    return m_impl != nullptr ? m_impl->RecomputeCanonicalHash() : 0u;
}

uint32_t Runtime2DApp::WorkerThreadCount() const noexcept {
    return (m_impl != nullptr && m_impl->kernel) ? static_cast<uint32_t>(m_impl->kernel->Jobs().Workers()) : 0u;
}

Result<uint64_t> Runtime2DApp::RunWorkerJobPass(uint32_t itemCount) noexcept {
    return RunWorkerJobPassWithGrain(itemCount, 64u);
}

Result<uint64_t> Runtime2DApp::RunWorkerJobPassWithGrain(uint32_t itemCount, uint32_t grain) noexcept {
    if (!IsInitialized()) {
        return Result<uint64_t>::Failure(MakeRuntimeError(ErrorCode::InvalidState, "Runtime2DApp not initialized", 42u));
    }
    return m_impl->ExecuteDeterministicJobBatch(itemCount, grain);
}

void Runtime2DApp::SetVisibilityJobGrain(uint32_t grain) noexcept {
    if (m_impl != nullptr && grain > 0u) {
        m_impl->visibilityJobGrain = grain;
    }
}

uint32_t Runtime2DApp::VisibilityJobGrain() const noexcept {
    return m_impl != nullptr ? m_impl->visibilityJobGrain : 0u;
}

void Runtime2DApp::SetTransformJobGrain(uint32_t grain) noexcept {
    if (m_impl != nullptr && grain > 0u) {
        if (RuntimeJobPipelineState* aux = LookupRuntimeJobPipelineState(m_impl)) {
            aux->transformJobGrain = grain;
        }
    }
}

uint32_t Runtime2DApp::TransformJobGrain() const noexcept {
    if (m_impl == nullptr) {
        return 0u;
    }
    const RuntimeJobPipelineState* aux = LookupRuntimeJobPipelineState(m_impl);
    return aux != nullptr ? aux->transformJobGrain : 64u;
}

Span<const ActorTransformCandidate> Runtime2DApp::LastActorTransformCandidates() const noexcept {
    if (m_impl == nullptr) {
        return Span<const ActorTransformCandidate>{};
    }
    const RuntimeJobPipelineState* aux = LookupRuntimeJobPipelineState(m_impl);
    if (aux == nullptr || aux->committedTransforms.IsEmpty()) {
        return Span<const ActorTransformCandidate>{};
    }
    return aux->committedTransforms.AsSpan();
}

Span<const ActorTransformCandidate> Runtime2DApp::LastVisualActorTransformCandidates() const noexcept {
    if (m_impl == nullptr) {
        return Span<const ActorTransformCandidate>{};
    }
    const RuntimeJobPipelineState* aux = LookupRuntimeJobPipelineState(m_impl);
    if (aux == nullptr || aux->visualTransforms.IsEmpty()) {
        return Span<const ActorTransformCandidate>{};
    }
    return aux->visualTransforms.AsSpan();
}

Result<RuntimeWorldTicket> Runtime2DApp::BeginWorldJobTicket() noexcept {
    if (!IsInitialized() || !m_impl->worldManager || m_impl->activeWorldKey == 0u) {
        return Result<RuntimeWorldTicket>::Failure(
            MakeRuntimeError(ErrorCode::InvalidState, "WorldManager uninitialized", 42u));
    }
    RuntimeJobPipelineState* aux = LookupRuntimeJobPipelineState(m_impl);
    if (aux == nullptr) {
        return Result<RuntimeWorldTicket>::Failure(
            MakeRuntimeError(ErrorCode::InvalidState, "job pipeline state uninitialized", 42u));
    }
    Result<WorldTicket> wt = m_impl->worldManager->BeginWorldRequest(m_impl->activeWorldKey, m_impl->worldDataVersion);
    if (wt.IsErr()) {
        return wt.GetError();
    }
    aux->lastIssuedRequest = wt.Value().request;
    return Result<RuntimeWorldTicket>::Success(
        RuntimeWorldTicket{wt.Value().session, wt.Value().world, wt.Value().request, wt.Value().version});
}

Result<void> Runtime2DApp::CompleteWorldJobTicket(const RuntimeWorldTicket& ticket) noexcept {
    if (!IsInitialized() || !m_impl->worldManager) {
        return Result<void>::Failure(MakeRuntimeError(ErrorCode::InvalidState, "WorldManager uninitialized", 42u));
    }
    RuntimeJobPipelineState* aux = LookupRuntimeJobPipelineState(m_impl);
    const WorldTicket wt{ticket.session, ticket.worldKey, ticket.request, ticket.version};
    if (!ticket.IsValid()) {
        if (aux != nullptr) {
            ++aux->staleTicketsRejected;
        }
        return Result<void>::Failure(MakeRuntimeError(ErrorCode::InvalidArgument, "invalid world job ticket", 42u));
    }
    if (ticket.session != m_impl->runtimeSessionId) {
        if (aux != nullptr) {
            ++aux->staleTicketsRejected;
        }
        return Result<void>::Failure(MakeRuntimeError(ErrorCode::CrossContext, "world ticket session mismatch", 42u));
    }
    if (ticket.worldKey != m_impl->activeWorldKey) {
        if (aux != nullptr) {
            ++aux->staleTicketsRejected;
        }
        (void)m_impl->worldManager->CancelWorldTicket(wt);
        return Result<void>::Failure(MakeRuntimeError(ErrorCode::StaleLease, "world ticket worldKey expired", 42u));
    }
    if (ticket.version != m_impl->worldDataVersion || (aux != nullptr && ticket.request <= aux->staleThroughRequest)) {
        if (aux != nullptr) {
            ++aux->staleTicketsRejected;
        }
        (void)m_impl->worldManager->CancelWorldTicket(wt);
        return Result<void>::Failure(MakeRuntimeError(ErrorCode::StaleLease, "world ticket version expired", 42u));
    }
    Result<void> consumed = m_impl->worldManager->ConsumeWorldTicket(wt);
    if (consumed.IsErr() && aux != nullptr) {
        ++aux->staleTicketsRejected;
    }
    return consumed;
}

Result<void> Runtime2DApp::CommitWorldJobResults(const RuntimeWorldTicket& ticket,
                                                 Span<const ActorTransformCandidate> transforms,
                                                 Span<const ActorVisibilityResult> visibility) noexcept {
    if (!IsInitialized() || !m_impl->worldManager || !m_impl->kernel) {
        return Result<void>::Failure(MakeRuntimeError(ErrorCode::InvalidState, "Runtime2DApp not initialized", 43u));
    }
    if (!jobs::JobSystem::CanWait() || m_impl->stepActive || m_impl->worldQuarantined ||
        m_impl->kernel->Jobs().Busy()) {
        return Result<void>::Failure(
            MakeRuntimeError(ErrorCode::InvalidState, "cannot commit world job results in current state", 43u));
    }
    RuntimeJobPipelineState* aux = LookupRuntimeJobPipelineState(m_impl);
    if (aux == nullptr) {
        return Result<void>::Failure(
            MakeRuntimeError(ErrorCode::InvalidState, "job pipeline state uninitialized", 43u));
    }
    const WorldTicket wt{ticket.session, ticket.worldKey, ticket.request, ticket.version};
    if (!ticket.IsValid()) {
        ++aux->staleTicketsRejected;
        return Result<void>::Failure(MakeRuntimeError(ErrorCode::InvalidArgument, "invalid world job ticket", 43u));
    }
    if (ticket.session != m_impl->runtimeSessionId) {
        ++aux->staleTicketsRejected;
        return Result<void>::Failure(MakeRuntimeError(ErrorCode::CrossContext, "world ticket session mismatch", 43u));
    }
    if (ticket.worldKey != m_impl->activeWorldKey) {
        ++aux->staleTicketsRejected;
        (void)m_impl->worldManager->CancelWorldTicket(wt);
        return Result<void>::Failure(MakeRuntimeError(ErrorCode::StaleLease, "stale worldKey in commit ticket", 43u));
    }
    if (ticket.version != m_impl->worldDataVersion || ticket.request <= aux->staleThroughRequest) {
        ++aux->staleTicketsRejected;
        (void)m_impl->worldManager->CancelWorldTicket(wt);
        return Result<void>::Failure(MakeRuntimeError(ErrorCode::StaleLease, "obsolete world job result", 43u));
    }
    Result<void> validated = m_impl->worldManager->ValidateWorldTicket(wt);
    if (validated.IsErr()) {
        ++aux->staleTicketsRejected;
        return validated;
    }
    if (transforms.Size() > UINT32_MAX || transforms.Size() != visibility.Size() ||
        (!transforms.IsEmpty() && (transforms.Data() == nullptr || visibility.Data() == nullptr))) {
        return Result<void>::Failure(
            MakeRuntimeError(ErrorCode::InvalidArgument, "mismatched transform/visibility result spans", 43u));
    }
    const uint32_t n = static_cast<uint32_t>(transforms.Size());
    for (uint32_t i = 0u; i < n; ++i) {
        if (transforms[i].actorIndex != i || visibility[i].actorIndex != i) {
            return Result<void>::Failure(
                MakeRuntimeError(ErrorCode::InvalidArgument, "non-canonical actorIndex in staged job results", 43u));
        }
    }
    if (!aux->candidateTransforms.Reserve(n) || !m_impl->candidateActorVisibility.Reserve(n)) {
        return Result<void>::Failure(MakeRuntimeError(ErrorCode::OutOfMemory, "job result commit reserve failed", 43u));
    }
    Result<void> consumed = m_impl->worldManager->ConsumeWorldTicket(wt);
    if (consumed.IsErr()) {
        ++aux->staleTicketsRejected;
        return consumed;
    }

    aux->candidateTransforms.Clear();
    m_impl->candidateActorVisibility.Clear();
    uint64_t visHash = UINT64_C(0xCBF29CE484222325);
    uint32_t visCnt = 0u;
    uint32_t cullCnt = 0u;
    for (uint32_t i = 0u; i < n; ++i) {
        (void)aux->candidateTransforms.TryPushBack(transforms[i]);
        (void)m_impl->candidateActorVisibility.TryPushBack(visibility[i]);
        const uint32_t packed = (visibility[i].boundsHash << 1u) | (visibility[i].visible ? 1u : 0u);
        visHash = Hash64(&packed, sizeof(packed), visHash);
        if (visibility[i].active) {
            if (visibility[i].visible) {
                ++visCnt;
            } else {
                ++cullCnt;
            }
        }
    }
    if (n == 0u) {
        visHash = 0u;
    }
    m_impl->candidateActorVisibilityCount = n;
    m_impl->candidateVisibilityHash = visHash;
    m_impl->candidateFixedVisibilityStats.tag = VisibilityPassTag::FixedStepGameplay;
    m_impl->candidateFixedVisibilityStats.worldKey = m_impl->activeWorldKey;
    m_impl->candidateFixedVisibilityStats.simTick = m_impl->meta.simTick;
    m_impl->candidateFixedVisibilityStats.passSeq = m_impl->nextFixedVisSeq + 1u;
    m_impl->candidateFixedVisibilityStats.actorCount = n;
    m_impl->candidateFixedVisibilityStats.visibleCount = visCnt;
    m_impl->candidateFixedVisibilityStats.culledCount = cullCnt;
    m_impl->candidateFixedVisibilityStats.visibilityHash = visHash;
    m_impl->candidateVisibilityValid = true;

    aux->candidateSessionId = m_impl->runtimeSessionId;
    aux->candidateTargetWorldKey = m_impl->activeWorldKey;
    aux->candidateExpectedWorldVersion = m_impl->worldDataVersion;
    aux->candidateTransformHash = ComputeTransformCandidatesHash(transforms);
    aux->candidateTransformsValid = true;

    m_impl->PublishCandidateVisibilityForActiveWorld();
    aux->staleThroughRequest = ticket.request;
    return Result<void>::Success();
}

} // namespace nova::runtime2d
