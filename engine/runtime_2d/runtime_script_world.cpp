#include "runtime_app_internal.hpp"
#include "runtime_transform.hpp"

#if !defined(__EMSCRIPTEN__) && (!defined(NOVA_SINGLE_THREADED) || !NOVA_SINGLE_THREADED)
#include <mutex>
#define NOVA_RUNTIME2D_GAMEPLAY_LOCK 1
#else
#define NOVA_RUNTIME2D_GAMEPLAY_LOCK 0
#endif

namespace nova::runtime2d {

using namespace internal;

namespace internal {
void RegisterScriptUiBridgeHost(Runtime2DAppImpl* owner) noexcept;
void UnregisterScriptUiBridgeHost(Runtime2DAppImpl* owner) noexcept;
void PruneStaleScriptUiVirtualLists(const Runtime2DAppImpl* owner) noexcept;
void QueryRuntimeUiStateFeedbackInternal(const Runtime2DAppImpl* owner, uint64_t worldKey, bool isResetCandidate,
                                         ScriptUiStateFeedback& outState) noexcept;
[[nodiscard]] bool QueryRuntimeUiVirtualListRangeInternal(const Runtime2DAppImpl* owner, uint64_t worldKey,
                                                          bool isResetCandidate, StringView listId,
                                                          ScriptUiVirtualListRangeFeedback& outRange) noexcept;
[[nodiscard]] Runtime2DAppImpl* LookupScriptUiBridgeHostByRenderer(const Renderer2D* rendererKey) noexcept;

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
void CommitStagedWave12FeelOps(Runtime2DAppImpl& owner) noexcept;
void CommitRuntimeWave12HapticsPulse(Runtime2DAppImpl& impl, uint32_t slotIndex, float lowFreqMotor,
                                     float highFreqMotor, uint32_t durationMs) noexcept;
void CancelRuntimeWave12AllHaptics(Runtime2DAppImpl& impl) noexcept;
} // namespace internal

// Host calls read the candidate world and stage operations. Only the fixed step publishes them.
namespace {

constexpr size_t kMaxGameplayCameraHosts = 64u;
constexpr uint32_t kMaxStagedCameraFeelOps = 64u;
constexpr uint32_t kMaxStagedWave12FeelOps = 64u;
constexpr uint32_t kMaxStagedSpineScriptOps = 32u;
constexpr size_t kStackSpatialHandleCapacity = 512u;

enum class StagedWave12FeelOpKind : uint8_t {
    TriggerHitstop = 0u,
    SetTimeScale = 1u,
    TriggerHapticsPulse = 2u,
};

struct StagedWave12FeelOp {
    StagedWave12FeelOpKind kind = StagedWave12FeelOpKind::TriggerHitstop;
    uint32_t padIndex = 0u;
    uint32_t durationMs = 0u;
    float valueA = 0.0f; // durationSec / timeScale / lowFreq
    float valueB = 0.0f; // highFreq
};

enum class StagedCameraFeelOpKind : uint8_t {
    AddTrauma = 0u,
    ConfigureShake = 1u,
    ConfigureFollowDeadzone = 2u,
    SetWorldBounds = 3u,
    SetPixelSnap = 4u,
    ResetShake = 5u,
};

struct StagedCameraFeelOp {
    StagedCameraFeelOpKind kind = StagedCameraFeelOpKind::AddTrauma;
    bool flag = false;
    bool hasTarget = false;
    bool teleportImmediate = false;
    uint32_t seed = 0u;
    float traumaDelta = 0.0f;
    float pixelsPerUnit = 0.0f;
    Rect2 worldBounds{};
    camera::Shake2DConfig shakeConfig{};
    camera::Follow2DConfig followConfig{};
    Vec2 targetWorldPos{};
    Vec2 targetVelocity{};
    ScriptEntityUuid targetEntityUuid{};
};

struct GameplayCameraFeelState {
    bool boundsEnabled = false;
    Rect2 worldBounds{};
    bool pixelSnapEnabled = false;
    float pixelsPerUnit = 0.0f;
    bool followEnabled = false;
    camera::Follow2DConfig followConfig{};
    bool hasFollowTargetPos = false;
    Vec2 followTargetPos{};
    Vec2 followTargetVel{};
    ScriptEntityUuid followTargetUuid{};
    camera::Shake2DConfig shakeConfig{};
};

struct GameplayCameraSlot {
    Runtime2DAppImpl* owner = nullptr;
    const Renderer2D* rendererKey = nullptr;
    ScriptWorldContextAdapter* boundAdapter = nullptr;
    const SceneWorld* boundScene = nullptr;
    ScriptCallPhase boundPhase = ScriptCallPhase::FixedStep;
    bool boundPausedUi = false;

    GameplayCameraFeelState committed{};
    GameplayCameraFeelState backup{};
    bool hasBackup = false;
    GameplayCameraFeelState transitionCandidate{};
    bool hasTransitionCandidate = false;

    FixedArray<StagedCameraFeelOp, kMaxStagedCameraFeelOps> stagedOps{};
    uint32_t stagedCount = 0u;
    FixedArray<StagedWave12FeelOp, kMaxStagedWave12FeelOps> stagedFeelOps{};
    uint32_t stagedFeelCount = 0u;
    FixedArray<ScriptSpineMixRuleCmd, kMaxStagedSpineScriptOps> stagedSpineMixRules{};
    uint32_t stagedSpineMixRuleCount = 0u;
    FixedArray<ScriptSpineEventVfxRuleCmd, kMaxStagedSpineScriptOps> stagedSpineEventVfxRules{};
    uint32_t stagedSpineEventVfxRuleCount = 0u;
    bool hasStepCameraRequest = false;
    ScriptCameraRequest stepCameraReq{};

    void ResetAll() noexcept {
        owner = nullptr;
        rendererKey = nullptr;
        boundAdapter = nullptr;
        boundScene = nullptr;
        boundPhase = ScriptCallPhase::FixedStep;
        boundPausedUi = false;
        committed = GameplayCameraFeelState{};
        backup = GameplayCameraFeelState{};
        hasBackup = false;
        transitionCandidate = GameplayCameraFeelState{};
        hasTransitionCandidate = false;
        stagedCount = 0u;
        stagedFeelCount = 0u;
        stagedSpineMixRuleCount = 0u;
        stagedSpineEventVfxRuleCount = 0u;
        hasStepCameraRequest = false;
        stepCameraReq = ScriptCameraRequest{};
    }
};

GameplayCameraSlot g_gameplayCameraSlots[kMaxGameplayCameraHosts]{};
#if NOVA_RUNTIME2D_GAMEPLAY_LOCK
std::mutex g_gameplayCameraMutex;
#endif

[[nodiscard]] GameplayCameraSlot* FindGameplaySlot(const Runtime2DAppImpl* owner) noexcept {
    if (owner == nullptr) {
        return nullptr;
    }
#if NOVA_RUNTIME2D_GAMEPLAY_LOCK
    std::lock_guard<std::mutex> guard(g_gameplayCameraMutex);
#endif
    for (size_t i = 0u; i < kMaxGameplayCameraHosts; ++i) {
        if (g_gameplayCameraSlots[i].owner == owner) {
            return &g_gameplayCameraSlots[i];
        }
    }
    return nullptr;
}

[[nodiscard]] GameplayCameraSlot* FindGameplaySlotByRenderer(const Renderer2D* rendererKey) noexcept {
    if (rendererKey == nullptr) {
        return nullptr;
    }
#if NOVA_RUNTIME2D_GAMEPLAY_LOCK
    std::lock_guard<std::mutex> guard(g_gameplayCameraMutex);
#endif
    for (size_t i = 0u; i < kMaxGameplayCameraHosts; ++i) {
        if (g_gameplayCameraSlots[i].owner != nullptr && g_gameplayCameraSlots[i].rendererKey == rendererKey) {
            return &g_gameplayCameraSlots[i];
        }
    }
    return nullptr;
}

[[nodiscard]] GameplayCameraSlot* EnsureGameplaySlot(Runtime2DAppImpl* owner) noexcept {
    if (owner == nullptr) {
        return nullptr;
    }
#if NOVA_RUNTIME2D_GAMEPLAY_LOCK
    std::lock_guard<std::mutex> guard(g_gameplayCameraMutex);
#endif
    GameplayCameraSlot* freeSlot = nullptr;
    for (size_t i = 0u; i < kMaxGameplayCameraHosts; ++i) {
        if (g_gameplayCameraSlots[i].owner == owner) {
            g_gameplayCameraSlots[i].rendererKey = &owner->renderer;
            return &g_gameplayCameraSlots[i];
        }
        if (g_gameplayCameraSlots[i].owner == nullptr && freeSlot == nullptr) {
            freeSlot = &g_gameplayCameraSlots[i];
        }
    }
    if (freeSlot != nullptr) {
        freeSlot->ResetAll();
        freeSlot->owner = owner;
        freeSlot->rendererKey = &owner->renderer;
    }
    return freeSlot;
}

void DestroyGameplayOwnerCallback(void* userData) noexcept {
    UnregisterGameplayCameraHost(static_cast<Runtime2DAppImpl*>(userData));
}

struct SpatialBridgePredicateCtx {
    bool filterKind = false;
    uint32_t requiredKind = 0u;
    StringView requiredTag{};
    EntityHandle extraExclude{};
};

[[nodiscard]] bool SpatialBridgePredicate(const SceneWorld& world, EntityHandle h, void* raw) noexcept {
    const auto* ctx = static_cast<const SpatialBridgePredicateCtx*>(raw);
    if (ctx == nullptr) {
        return true;
    }
    if (ctx->extraExclude.IsValid() && h == ctx->extraExclude) {
        return false;
    }
    const MetaComponent* meta = world.GetMeta(h);
    if (ctx->filterKind && (meta == nullptr || meta->kind != ctx->requiredKind)) {
        return false;
    }
    if (!ctx->requiredTag.IsEmpty()) {
        if (meta == nullptr || !meta->tag.IsValid() || !(meta->tag.View() == ctx->requiredTag)) {
            return false;
        }
    }
    return true;
}

[[nodiscard]] Result<void> TranslateSpatialFilter(const SceneWorld& scene, const ScriptSpatialQueryFilter& inFilter,
                                                  SpatialQueryFilter& outFilter,
                                                  SpatialBridgePredicateCtx& outPredCtx) noexcept {
    const uint8_t modeRaw = static_cast<uint8_t>(inFilter.boundsMode);
    if (modeRaw > static_cast<uint8_t>(ScriptSpatialBoundsMode::EntityBounds)) {
        return MakeRuntimeError(ErrorCode::InvalidArgument, "invalid spatial boundsMode", 55u);
    }
    if (!inFilter.requiredTag.IsEmpty() && inFilter.requiredTag.Data() == nullptr) {
        return MakeRuntimeError(ErrorCode::InvalidArgument, "invalid spatial requiredTag view", 55u);
    }

    outFilter = SpatialQueryFilter{};
    outFilter.layerMask = inFilter.layerMask;
    outFilter.tagMask = inFilter.tagMask;
    outFilter.activeOnly = inFilter.activeOnly;
    outFilter.boundsMode = static_cast<SpatialBoundsMode>(modeRaw);

    outPredCtx = SpatialBridgePredicateCtx{};
    outPredCtx.filterKind = inFilter.filterKind;
    outPredCtx.requiredKind = inFilter.requiredKind;
    outPredCtx.requiredTag = inFilter.requiredTag;

    EntityHandle excludePrimary{};
    EntityHandle excludeSecondary{};
    if (inFilter.excludeRef.IsValid()) {
        if (inFilter.excludeRef.worldKey != scene.Key()) {
            return MakeRuntimeError(ErrorCode::StaleLease, "spatial filter excludeRef worldKey mismatch", 55u);
        }
        EntityHandle h{};
        h.raw = inFilter.excludeRef.handleRaw;
        excludePrimary = h;
    }
    if (inFilter.excludeUuid.IsValid()) {
        const EntityHandle resolved = scene.Resolve(EntityUUID{inFilter.excludeUuid.high, inFilter.excludeUuid.low});
        if (resolved.IsValid()) {
            if (!excludePrimary.IsValid()) {
                excludePrimary = resolved;
            } else if (!(resolved == excludePrimary)) {
                excludeSecondary = resolved;
            }
        }
    }
    outFilter.exclude = excludePrimary;
    outPredCtx.extraExclude = excludeSecondary;

    if (outPredCtx.filterKind || !outPredCtx.requiredTag.IsEmpty() || outPredCtx.extraExclude.IsValid()) {
        outFilter.predicate = &SpatialBridgePredicate;
        outFilter.predicateUserData = &outPredCtx;
    }
    return Result<void>::Success();
}

[[nodiscard]] Result<ScriptSpatialQueryResult> QueryEntitiesInRectBridgeCallback(
    void* userData, const Rect2& rect, Span<ScriptEntityRef> outRefs,
    const ScriptSpatialQueryFilter& filter) noexcept {
    auto* owner = static_cast<Runtime2DAppImpl*>(userData);
    GameplayCameraSlot* slot = FindGameplaySlot(owner);
    if (slot == nullptr || slot->boundAdapter == nullptr || !slot->boundAdapter->IsBound() ||
        slot->boundScene == nullptr) {
        return Result<ScriptSpatialQueryResult>::Failure(
            MakeRuntimeError(ErrorCode::InvalidState, "spatial query used outside active bound step", 55u));
    }
    if (outRefs.Size() > 0u && outRefs.Data() == nullptr) {
        return Result<ScriptSpatialQueryResult>::Failure(
            MakeRuntimeError(ErrorCode::InvalidArgument, "null outRefs span with non-zero size", 55u));
    }
    if (!rect.IsFinite() || !rect.End().IsFinite() || rect.size.x < 0.0f || rect.size.y < 0.0f) {
        return Result<ScriptSpatialQueryResult>::Failure(
            MakeRuntimeError(ErrorCode::InvalidArgument, "invalid spatial query rect", 55u));
    }

    const SceneWorld& scene = *slot->boundScene;
    SpatialQueryFilter sceneFilter{};
    SpatialBridgePredicateCtx predCtx{};
    const Result<void> translated = TranslateSpatialFilter(scene, filter, sceneFilter, predCtx);
    if (translated.IsErr()) {
        return Result<ScriptSpatialQueryResult>::Failure(translated.GetError());
    }

    const size_t wanted = outRefs.Size();
    const size_t alive = static_cast<size_t>(scene.Entities().AliveCount());
    const size_t need = wanted < alive ? wanted : alive;

    EntityHandle stackHandles[kStackSpatialHandleCapacity]{};
    Array<EntityHandle> heapHandles(owner->allocator);
    Span<EntityHandle> handleSpan{};
    if (need > 0u) {
        if (need <= kStackSpatialHandleCapacity) {
            handleSpan = Span<EntityHandle>(stackHandles, need);
        } else {
            if (!heapHandles.Reserve(need)) {
                return Result<ScriptSpatialQueryResult>::Failure(
                    MakeRuntimeError(ErrorCode::OutOfMemory, "spatial query scratch alloc failed", 55u));
            }
            for (size_t i = 0u; i < need; ++i) {
                (void)heapHandles.TryPushBack(EntityHandle{});
            }
            handleSpan = heapHandles.AsSpan();
        }
    }

    const Result<SpatialQueryResult> res = scene.QueryEntitiesInRect(rect, handleSpan, sceneFilter);
    if (res.IsErr()) {
        return Result<ScriptSpatialQueryResult>::Failure(res.GetError());
    }
    const SpatialQueryResult& sr = res.Value();
    const uint64_t worldKey = scene.Key();
    for (uint32_t i = 0u; i < sr.written; ++i) {
        outRefs[i] = ScriptEntityRef{worldKey, handleSpan[i].raw};
    }
    return Result<ScriptSpatialQueryResult>::Success(
        ScriptSpatialQueryResult{sr.written, sr.totalMatched, sr.totalMatched > wanted});
}

[[nodiscard]] Result<ScriptSpatialQueryResult> QueryEntitiesInRadiusBridgeCallback(
    void* userData, Vec2 center, float radius, Span<ScriptEntityRef> outRefs,
    const ScriptSpatialQueryFilter& filter) noexcept {
    auto* owner = static_cast<Runtime2DAppImpl*>(userData);
    GameplayCameraSlot* slot = FindGameplaySlot(owner);
    if (slot == nullptr || slot->boundAdapter == nullptr || !slot->boundAdapter->IsBound() ||
        slot->boundScene == nullptr) {
        return Result<ScriptSpatialQueryResult>::Failure(
            MakeRuntimeError(ErrorCode::InvalidState, "spatial query used outside active bound step", 55u));
    }
    if (outRefs.Size() > 0u && outRefs.Data() == nullptr) {
        return Result<ScriptSpatialQueryResult>::Failure(
            MakeRuntimeError(ErrorCode::InvalidArgument, "null outRefs span with non-zero size", 55u));
    }
    if (!center.IsFinite() || !isfinite(radius) || radius < 0.0f) {
        return Result<ScriptSpatialQueryResult>::Failure(
            MakeRuntimeError(ErrorCode::InvalidArgument, "invalid spatial query center or radius", 55u));
    }

    const SceneWorld& scene = *slot->boundScene;
    SpatialQueryFilter sceneFilter{};
    SpatialBridgePredicateCtx predCtx{};
    const Result<void> translated = TranslateSpatialFilter(scene, filter, sceneFilter, predCtx);
    if (translated.IsErr()) {
        return Result<ScriptSpatialQueryResult>::Failure(translated.GetError());
    }

    const size_t wanted = outRefs.Size();
    const size_t alive = static_cast<size_t>(scene.Entities().AliveCount());
    const size_t need = wanted < alive ? wanted : alive;

    EntityHandle stackHandles[kStackSpatialHandleCapacity]{};
    Array<EntityHandle> heapHandles(owner->allocator);
    Span<EntityHandle> handleSpan{};
    if (need > 0u) {
        if (need <= kStackSpatialHandleCapacity) {
            handleSpan = Span<EntityHandle>(stackHandles, need);
        } else {
            if (!heapHandles.Reserve(need)) {
                return Result<ScriptSpatialQueryResult>::Failure(
                    MakeRuntimeError(ErrorCode::OutOfMemory, "spatial query scratch alloc failed", 55u));
            }
            for (size_t i = 0u; i < need; ++i) {
                (void)heapHandles.TryPushBack(EntityHandle{});
            }
            handleSpan = heapHandles.AsSpan();
        }
    }

    const Result<SpatialQueryResult> res = scene.QueryEntitiesInRadius(center, radius, handleSpan, sceneFilter);
    if (res.IsErr()) {
        return Result<ScriptSpatialQueryResult>::Failure(res.GetError());
    }
    const SpatialQueryResult& sr = res.Value();
    const uint64_t worldKey = scene.Key();
    for (uint32_t i = 0u; i < sr.written; ++i) {
        outRefs[i] = ScriptEntityRef{worldKey, handleSpan[i].raw};
    }
    return Result<ScriptSpatialQueryResult>::Success(
        ScriptSpatialQueryResult{sr.written, sr.totalMatched, sr.totalMatched > wanted});
}

[[nodiscard]] Result<Optional<ScriptNearestEntityMatch>> FindNearestEntityBridgeCallback(
    void* userData, Vec2 origin, bool hasMaxRadius, float maxRadius,
    const ScriptSpatialQueryFilter& filter) noexcept {
    auto* owner = static_cast<Runtime2DAppImpl*>(userData);
    GameplayCameraSlot* slot = FindGameplaySlot(owner);
    if (slot == nullptr || slot->boundAdapter == nullptr || !slot->boundAdapter->IsBound() ||
        slot->boundScene == nullptr) {
        return Result<Optional<ScriptNearestEntityMatch>>::Failure(
            MakeRuntimeError(ErrorCode::InvalidState, "spatial query used outside active bound step", 55u));
    }
    if (!origin.IsFinite() || (hasMaxRadius && (!isfinite(maxRadius) || maxRadius < 0.0f))) {
        return Result<Optional<ScriptNearestEntityMatch>>::Failure(
            MakeRuntimeError(ErrorCode::InvalidArgument, "invalid nearest-entity query origin or maxRadius", 55u));
    }

    const SceneWorld& scene = *slot->boundScene;
    SpatialQueryFilter sceneFilter{};
    SpatialBridgePredicateCtx predCtx{};
    const Result<void> translated = TranslateSpatialFilter(scene, filter, sceneFilter, predCtx);
    if (translated.IsErr()) {
        return Result<Optional<ScriptNearestEntityMatch>>::Failure(translated.GetError());
    }

    const Result<Optional<NearestEntityMatch>> res =
        hasMaxRadius ? scene.FindNearestEntity(origin, maxRadius, sceneFilter)
                     : scene.FindNearestEntity(origin, sceneFilter);
    if (res.IsErr()) {
        return Result<Optional<ScriptNearestEntityMatch>>::Failure(res.GetError());
    }
    if (!res.Value().HasValue()) {
        return Result<Optional<ScriptNearestEntityMatch>>::Success(Optional<ScriptNearestEntityMatch>{});
    }
    const NearestEntityMatch& m = res.Value().Value();
    ScriptNearestEntityMatch out{};
    out.ref = ScriptEntityRef{scene.Key(), m.handle.raw};
    out.uuid = ScriptEntityUuid{m.id.high, m.id.low};
    out.worldPosition = m.worldPosition;
    out.distanceSquared = m.distanceSquared;
    return Result<Optional<ScriptNearestEntityMatch>>::Success(Optional<ScriptNearestEntityMatch>(out));
}

[[nodiscard]] Result<void> PushStagedCameraFeelOp(Runtime2DAppImpl* owner, const StagedCameraFeelOp& op) noexcept {
    GameplayCameraSlot* slot = FindGameplaySlot(owner);
    if (slot == nullptr || slot->boundAdapter == nullptr || !slot->boundAdapter->IsBound()) {
        return Result<void>::Failure(
            MakeRuntimeError(ErrorCode::InvalidState, "camera feel control used outside active bound step", 56u));
    }
    if (slot->boundPausedUi) {
        const Error err = MakeRuntimeError(ErrorCode::InvalidState, "paused UI cannot submit gameplay operations", 23u);
        slot->boundAdapter->LatchScriptFault(err);
        return Result<void>::Failure(err);
    }
    if (slot->stagedCount >= kMaxStagedCameraFeelOps) {
        const Error err = MakeRuntimeError(ErrorCode::OutOfCapacity, "staged camera feel op queue full", 56u);
        slot->boundAdapter->LatchScriptFault(err);
        return Result<void>::Failure(err);
    }
    slot->stagedOps[slot->stagedCount++] = op;
    return Result<void>::Success();
}

[[nodiscard]] Result<void> FailCameraFeelOp(Runtime2DAppImpl* owner, Error err) noexcept {
    if (GameplayCameraSlot* slot = FindGameplaySlot(owner);
        slot != nullptr && slot->boundAdapter != nullptr && slot->boundAdapter->IsBound()) {
        slot->boundAdapter->LatchScriptFault(err);
    }
    return Result<void>::Failure(err);
}

[[nodiscard]] Result<void> AddCameraTraumaBridgeCallback(void* userData, float traumaDelta, uint32_t seed) noexcept {
    auto* owner = static_cast<Runtime2DAppImpl*>(userData);
    if (!isfinite(traumaDelta) || traumaDelta < 0.0f) {
        return FailCameraFeelOp(
            owner, MakeRuntimeError(ErrorCode::InvalidArgument, "camera traumaDelta must be finite and >= 0", 56u));
    }
    StagedCameraFeelOp op{};
    op.kind = StagedCameraFeelOpKind::AddTrauma;
    op.traumaDelta = traumaDelta;
    op.seed = seed;
    return PushStagedCameraFeelOp(owner, op);
}

[[nodiscard]] Result<void> ConfigureCameraShakeBridgeCallback(void* userData,
                                                              const ScriptCameraShakeConfig& config) noexcept {
    auto* owner = static_cast<Runtime2DAppImpl*>(userData);
    camera::Shake2DConfig nativeCfg{};
    nativeCfg.maxOffsetX = config.maxOffsetX;
    nativeCfg.maxOffsetY = config.maxOffsetY;
    nativeCfg.maxRotationRadians = config.maxRotationRadians;
    nativeCfg.traumaDecayPerSecond = config.traumaDecayPerSecond;
    nativeCfg.frequencyHz = config.frequencyHz;
    nativeCfg.reducedMotion = config.reducedMotion;
    nativeCfg.traumaCurve = static_cast<camera::TraumaCurve>(static_cast<uint8_t>(config.traumaCurve));
    const Result<void> valid = camera::ValidateShake2DConfig(nativeCfg);
    if (valid.IsErr()) {
        return FailCameraFeelOp(owner, valid.GetError());
    }
    StagedCameraFeelOp op{};
    op.kind = StagedCameraFeelOpKind::ConfigureShake;
    op.shakeConfig = nativeCfg;
    return PushStagedCameraFeelOp(owner, op);
}

[[nodiscard]] Result<void> ConfigureCameraFollowDeadzoneBridgeCallback(
    void* userData, const ScriptCameraFollowDeadzoneConfig& config) noexcept {
    auto* owner = static_cast<Runtime2DAppImpl*>(userData);
    camera::Follow2DConfig nativeCfg{};
    nativeCfg.dampingTauSeconds = config.dampingTauSeconds;
    nativeCfg.deadzoneHalfSize = config.deadzoneHalfSize;
    nativeCfg.deadzoneSoftness = config.deadzoneSoftness;
    nativeCfg.lookaheadTime = config.lookaheadTime;
    nativeCfg.maxLookaheadDistance = config.maxLookaheadDistance;
    nativeCfg.lookaheadTauSeconds = config.lookaheadTauSeconds;
    nativeCfg.deadzoneOffset = config.deadzoneOffset;
    const Result<void> valid = camera::ValidateFollow2DConfig(nativeCfg);
    if (valid.IsErr()) {
        return FailCameraFeelOp(owner, valid.GetError());
    }
    if (!config.targetWorldPos.IsFinite() || !config.targetVelocity.IsFinite()) {
        return FailCameraFeelOp(
            owner, MakeRuntimeError(ErrorCode::InvalidArgument, "follow target position/velocity must be finite", 56u));
    }
    StagedCameraFeelOp op{};
    op.kind = StagedCameraFeelOpKind::ConfigureFollowDeadzone;
    op.flag = config.enabled;
    op.followConfig = nativeCfg;
    op.hasTarget = config.hasTarget;
    op.targetWorldPos = config.targetWorldPos;
    op.targetVelocity = config.targetVelocity;
    op.targetEntityUuid = config.targetEntityUuid;
    op.teleportImmediate = config.teleportImmediate;
    return PushStagedCameraFeelOp(owner, op);
}

[[nodiscard]] Result<void> SetCameraWorldBoundsBridgeCallback(void* userData, const Rect2& worldBounds,
                                                              bool enabled) noexcept {
    auto* owner = static_cast<Runtime2DAppImpl*>(userData);
    if (!worldBounds.IsFinite() || !worldBounds.End().IsFinite() || worldBounds.size.x < 0.0f ||
        worldBounds.size.y < 0.0f) {
        return FailCameraFeelOp(
            owner,
            MakeRuntimeError(ErrorCode::InvalidArgument, "camera worldBounds must be finite with non-negative size",
                             56u));
    }
    StagedCameraFeelOp op{};
    op.kind = StagedCameraFeelOpKind::SetWorldBounds;
    op.flag = enabled;
    op.worldBounds = worldBounds;
    return PushStagedCameraFeelOp(owner, op);
}

[[nodiscard]] Result<void> SetCameraPixelSnapBridgeCallback(void* userData, bool enabled,
                                                            float pixelsPerUnit) noexcept {
    auto* owner = static_cast<Runtime2DAppImpl*>(userData);
    if (!isfinite(pixelsPerUnit) || pixelsPerUnit < 0.0f) {
        return FailCameraFeelOp(
            owner,
            MakeRuntimeError(ErrorCode::InvalidArgument, "camera pixelsPerUnit must be finite and >= 0", 56u));
    }
    StagedCameraFeelOp op{};
    op.kind = StagedCameraFeelOpKind::SetPixelSnap;
    op.flag = enabled;
    op.pixelsPerUnit = pixelsPerUnit;
    return PushStagedCameraFeelOp(owner, op);
}

[[nodiscard]] Result<void> ResetCameraShakeBridgeCallback(void* userData, uint32_t seed) noexcept {
    auto* owner = static_cast<Runtime2DAppImpl*>(userData);
    StagedCameraFeelOp op{};
    op.kind = StagedCameraFeelOpKind::ResetShake;
    op.seed = seed;
    return PushStagedCameraFeelOp(owner, op);
}

[[nodiscard]] Result<void> PushStagedWave12FeelOp(Runtime2DAppImpl* owner, const StagedWave12FeelOp& op) noexcept {
    GameplayCameraSlot* slot = FindGameplaySlot(owner);
    if (slot == nullptr || slot->boundAdapter == nullptr || !slot->boundAdapter->IsBound()) {
        return Result<void>::Failure(
            MakeRuntimeError(ErrorCode::InvalidState, "feel control used outside active bound step", 57u));
    }
    if (slot->boundPausedUi) {
        const Error err = MakeRuntimeError(ErrorCode::InvalidState, "paused UI cannot submit gameplay operations", 23u);
        slot->boundAdapter->LatchScriptFault(err);
        return Result<void>::Failure(err);
    }
    if (slot->stagedFeelCount >= kMaxStagedWave12FeelOps) {
        const Error err = MakeRuntimeError(ErrorCode::OutOfCapacity, "staged feel op queue full", 57u);
        slot->boundAdapter->LatchScriptFault(err);
        return Result<void>::Failure(err);
    }
    slot->stagedFeelOps[slot->stagedFeelCount++] = op;
    return Result<void>::Success();
}

[[nodiscard]] Result<void> TriggerHitstopBridgeCallback(void* userData, float durationSec) noexcept {
    auto* owner = static_cast<Runtime2DAppImpl*>(userData);
    if (!isfinite(durationSec) || durationSec < 0.0f || durationSec > IScriptWorldContext::kMaxHitstopSec) {
        return FailCameraFeelOp(
            owner, MakeRuntimeError(ErrorCode::InvalidArgument, "hitstop duration must be finite in [0, 4]", 57u));
    }
    StagedWave12FeelOp op{};
    op.kind = StagedWave12FeelOpKind::TriggerHitstop;
    op.valueA = durationSec == 0.0f ? 0.0f : durationSec;
    return PushStagedWave12FeelOp(owner, op);
}

[[nodiscard]] Result<void> SetTimeScaleBridgeCallback(void* userData, float scale) noexcept {
    auto* owner = static_cast<Runtime2DAppImpl*>(userData);
    if (!isfinite(scale) || scale < IScriptWorldContext::kMinTimeScale || scale > IScriptWorldContext::kMaxTimeScale) {
        return FailCameraFeelOp(
            owner, MakeRuntimeError(ErrorCode::InvalidArgument, "time scale must be finite in [0, 4]", 57u));
    }
    StagedWave12FeelOp op{};
    op.kind = StagedWave12FeelOpKind::SetTimeScale;
    op.valueA = scale == 0.0f ? 0.0f : scale;
    return PushStagedWave12FeelOp(owner, op);
}

[[nodiscard]] Result<void> TriggerHapticsPulseBridgeCallback(void* userData, uint32_t padIndex, float lowFreq,
                                                             float highFreq, uint32_t durationMs) noexcept {
    auto* owner = static_cast<Runtime2DAppImpl*>(userData);
    if (padIndex >= IScriptWorldContext::kMaxGamepadSlots || !isfinite(lowFreq) || !isfinite(highFreq) ||
        lowFreq < 0.0f || highFreq < 0.0f) {
        return FailCameraFeelOp(
            owner,
            MakeRuntimeError(ErrorCode::InvalidArgument,
                             "haptics pulse requires padIndex < 4 and finite non-negative motors", 58u));
    }
    StagedWave12FeelOp op{};
    op.kind = StagedWave12FeelOpKind::TriggerHapticsPulse;
    op.padIndex = padIndex;
    op.valueA = lowFreq == 0.0f ? 0.0f : (lowFreq > 1.0f ? 1.0f : lowFreq);
    op.valueB = highFreq == 0.0f ? 0.0f : (highFreq > 1.0f ? 1.0f : highFreq);
    op.durationMs =
        durationMs > IScriptWorldContext::kMaxHapticsDurationMs ? IScriptWorldContext::kMaxHapticsDurationMs : durationMs;
    return PushStagedWave12FeelOp(owner, op);
}

[[nodiscard]] bool ConsumeBufferedActionBridgeCallback(void* userData, uint64_t actionId) noexcept {
    auto* owner = static_cast<Runtime2DAppImpl*>(userData);
    GameplayCameraSlot* slot = FindGameplaySlot(owner);
    if (slot == nullptr || slot->boundAdapter == nullptr || !slot->boundAdapter->IsBound() ||
        slot->boundPhase != ScriptCallPhase::FixedStep || slot->boundPausedUi || actionId == 0u) {
        return false;
    }
    if (owner->input.ConsumeBufferedAction(static_cast<input::ActionId>(actionId))) {
        return true;
    }
    return owner->input.ConsumeBuffered(static_cast<input::ActionId>(actionId));
}

[[nodiscard]] bool HasComboMatchBridgeCallback(void* userData, uint64_t comboId) noexcept {
    auto* owner = static_cast<Runtime2DAppImpl*>(userData);
    GameplayCameraSlot* slot = FindGameplaySlot(owner);
    if (slot == nullptr || slot->boundAdapter == nullptr || !slot->boundAdapter->IsBound() ||
        slot->boundPhase != ScriptCallPhase::FixedStep || slot->boundPausedUi || comboId == 0u) {
        return false;
    }
    return owner->input.HasComboMatch(static_cast<input::ComboId>(comboId));
}

[[nodiscard]] uint32_t CollectBufferedActionIds(const Runtime2DAppImpl* owner, uint64_t* outIds,
                                                uint32_t cap) noexcept {
    const GameplayCameraSlot* slot = FindGameplaySlot(owner);
    if (slot == nullptr || slot->boundAdapter == nullptr || !slot->boundAdapter->IsBound() ||
        slot->boundPhase != ScriptCallPhase::FixedStep || slot->boundPausedUi) {
        return 0u;
    }
    const input::ActionFrame* frame = owner->input.CurrentFrame();
    if (frame == nullptr) {
        return 0u;
    }
    uint32_t count = 0u;
    for (const input::ActionSnapshot& snap : frame->Actions()) {
        if (snap.action == 0u) {
            continue;
        }
        if (!owner->input.HasBufferedAction(snap.action) && !snap.buffered) {
            continue;
        }
        const uint64_t id64 = static_cast<uint64_t>(snap.action);
        bool dup = false;
        for (uint32_t k = 0u; k < count && outIds != nullptr; ++k) {
            if (outIds[k] == id64) {
                dup = true;
                break;
            }
        }
        if (dup) {
            continue;
        }
        if (outIds != nullptr && count < cap) {
            outIds[count] = id64;
        }
        ++count;
    }
    return count;
}

[[nodiscard]] uint32_t BufferedActionCountBridgeCallback(void* userData) noexcept {
    auto* owner = static_cast<const Runtime2DAppImpl*>(userData);
    uint64_t ids[64]{};
    const uint32_t total = CollectBufferedActionIds(owner, ids, 64u);
    return total <= 64u ? total : 64u;
}

[[nodiscard]] uint64_t BufferedActionIdAtBridgeCallback(void* userData, uint32_t index) noexcept {
    if (index >= 64u) {
        return 0u;
    }
    auto* owner = static_cast<const Runtime2DAppImpl*>(userData);
    uint64_t ids[64]{};
    const uint32_t total = CollectBufferedActionIds(owner, ids, 64u);
    return index < total ? ids[index] : 0u;
}

[[nodiscard]] uint32_t ActiveComboMatchCountBridgeCallback(void* userData) noexcept {
    auto* owner = static_cast<const Runtime2DAppImpl*>(userData);
    const GameplayCameraSlot* slot = FindGameplaySlot(owner);
    if (slot == nullptr || slot->boundAdapter == nullptr || !slot->boundAdapter->IsBound() ||
        slot->boundPhase != ScriptCallPhase::FixedStep || slot->boundPausedUi) {
        return 0u;
    }
    uint32_t count = 0u;
    for (const input::ComboMatch& m : owner->input.LastComboMatches()) {
        if (m.comboId != 0u) {
            ++count;
        }
    }
    return count;
}

[[nodiscard]] uint64_t ActiveComboMatchIdAtBridgeCallback(void* userData, uint32_t index) noexcept {
    auto* owner = static_cast<const Runtime2DAppImpl*>(userData);
    const GameplayCameraSlot* slot = FindGameplaySlot(owner);
    if (slot == nullptr || slot->boundAdapter == nullptr || !slot->boundAdapter->IsBound() ||
        slot->boundPhase != ScriptCallPhase::FixedStep || slot->boundPausedUi) {
        return 0u;
    }
    uint32_t seen = 0u;
    for (const input::ComboMatch& m : owner->input.LastComboMatches()) {
        if (m.comboId != 0u) {
            if (seen == index) {
                return static_cast<uint64_t>(m.comboId);
            }
            ++seen;
        }
    }
    return 0u;
}

[[nodiscard]] Result<void> StageSpineMixRuleBridgeCallback(void* userData, const ScriptSpineMixRuleCmd& cmd) noexcept {
    auto* owner = static_cast<Runtime2DAppImpl*>(userData);
    GameplayCameraSlot* slot = FindGameplaySlot(owner);
    if (slot == nullptr || slot->boundAdapter == nullptr || !slot->boundAdapter->IsBound()) {
        return Result<void>::Failure(
            MakeRuntimeError(ErrorCode::InvalidState, "Spine mix rule staged outside active bound step", 59u));
    }
    if (slot->boundPausedUi) {
        const Error err = MakeRuntimeError(ErrorCode::InvalidState, "paused UI cannot stage Spine mix rules", 23u);
        slot->boundAdapter->LatchScriptFault(err);
        return Result<void>::Failure(err);
    }
    const uint32_t createdRefs = slot->boundAdapter->PresentationBudgetTracker().createdLocalRefs;
    const auto valErr = ValidateSpineMixRuleCmd(cmd, 59u, createdRefs);
    if (valErr.HasError()) {
        const Error err = MakeRuntimeError(ContractErrorToErrorCode(valErr.code), "invalid Spine mix rule", 59u);
        slot->boundAdapter->LatchScriptFault(err);
        return Result<void>::Failure(err);
    }
    if (slot->stagedSpineMixRuleCount >= kMaxStagedSpineScriptOps) {
        const Error err = MakeRuntimeError(ErrorCode::OutOfCapacity, "staged Spine mix rule queue full", 59u);
        slot->boundAdapter->LatchScriptFault(err);
        return Result<void>::Failure(err);
    }
    slot->stagedSpineMixRules[slot->stagedSpineMixRuleCount++] = cmd;
    return Result<void>::Success();
}

[[nodiscard]] Result<void> StageSpineEventVfxRuleBridgeCallback(void* userData,
                                                                const ScriptSpineEventVfxRuleCmd& cmd) noexcept {
    auto* owner = static_cast<Runtime2DAppImpl*>(userData);
    GameplayCameraSlot* slot = FindGameplaySlot(owner);
    if (slot == nullptr || slot->boundAdapter == nullptr || !slot->boundAdapter->IsBound()) {
        return Result<void>::Failure(
            MakeRuntimeError(ErrorCode::InvalidState, "Spine event VFX rule staged outside active bound step", 60u));
    }
    if (slot->boundPausedUi) {
        const Error err = MakeRuntimeError(ErrorCode::InvalidState, "paused UI cannot stage Spine event VFX rules", 23u);
        slot->boundAdapter->LatchScriptFault(err);
        return Result<void>::Failure(err);
    }
    const uint32_t createdRefs = slot->boundAdapter->PresentationBudgetTracker().createdLocalRefs;
    const auto valErr = ValidateSpineEventVfxRuleCmd(cmd, 60u, createdRefs);
    if (valErr.HasError()) {
        const Error err = MakeRuntimeError(ContractErrorToErrorCode(valErr.code), "invalid Spine event VFX rule", 60u);
        slot->boundAdapter->LatchScriptFault(err);
        return Result<void>::Failure(err);
    }
    if (slot->stagedSpineEventVfxRuleCount >= kMaxStagedSpineScriptOps) {
        const Error err = MakeRuntimeError(ErrorCode::OutOfCapacity, "staged Spine event VFX queue full", 60u);
        slot->boundAdapter->LatchScriptFault(err);
        return Result<void>::Failure(err);
    }
    slot->stagedSpineEventVfxRules[slot->stagedSpineEventVfxRuleCount++] = cmd;
    return Result<void>::Success();
}

[[nodiscard]] uint32_t CollectRuntimeSpineAnimEvents(const Runtime2DAppImpl* owner, ScriptSpineAnimEventSummary* out,
                                                     uint32_t cap) noexcept {
#if defined(NOVA_ENABLE_SPINE) && NOVA_ENABLE_SPINE
    const GameplayCameraSlot* slot = FindGameplaySlot(owner);
    if (slot == nullptr || slot->boundAdapter == nullptr || !slot->boundAdapter->IsBound() ||
        slot->boundPhase == ScriptCallPhase::ResetCandidate || owner == nullptr || !owner->livePresentation.bundle) {
        return 0u;
    }
    const auto& b = *owner->livePresentation.bundle;
    if (!b.activeProfileConfig.enableSpine || !b.spineActors || !b.presentationScene ||
        b.presentationScene->World() != owner->activeWorldKey) {
        return 0u;
    }
    uint32_t written = 0u;
    auto collectActor = [&](EntityRef entity, EntityUUID uuid) noexcept {
        const auto* q = b.spineActors->AnimationEvents(*b.presentationScene, entity);
        if (q == nullptr || q->IsEmpty()) {
            return;
        }
        const Span<const spine_2d::SpineAnimationEvent> evs = q->Events();
        for (size_t ei = 0u; ei < evs.Size(); ++ei) {
            if (written >= cap) {
                return;
            }
            if (out != nullptr) {
                const spine_2d::SpineAnimationEvent& ev = evs[ei];
                const StringView nameView = ev.name.View();
                uint32_t fnv = 2166136261u;
                for (size_t ci = 0u; ci < nameView.Size(); ++ci) {
                    fnv ^= static_cast<uint8_t>(nameView.Data()[ci]);
                    fnv *= 16777619u;
                }
                ScriptSpineAnimEventSummary s{};
                s.actorUuid = ScriptEntityUuid{uuid.high, uuid.low};
                s.advanceSeq = ev.advanceSeq;
                s.playbackId = ev.playbackId;
                s.trackIndex = ev.trackIndex;
                s.eventKey = fnv;
                s.intValue = ev.intValue;
                s.floatValue = ev.floatValue;
                s.eventTimeSec = ev.timeSec;
                out[written] = s;
            }
            ++written;
        }
    };
    if (slot->boundScene != nullptr) {
        const auto& pool = slot->boundScene->Entities();
        const uint32_t high = pool.HighWaterMark();
        for (uint32_t s = 0u; s < high && written < cap; ++s) {
            const EntityHandle h = pool.At(s);
            if (!h.IsValid() || !pool.IsAlive(h)) {
                continue;
            }
            const EntityUUID uuid = slot->boundScene->Id(h);
            if (!uuid.Valid()) {
                continue;
            }
            const EntityRef presEnt = b.presentationScene->ResolveUuid(uuid);
            if (b.presentationScene->IsAlive(presEnt)) {
                collectActor(presEnt, uuid);
            }
        }
    }
    return written;
#else
    (void)owner;
    (void)out;
    (void)cap;
    return 0u;
#endif
}

[[nodiscard]] uint32_t SpineAnimationEventCountBridgeCallback(void* userData) noexcept {
    auto* owner = static_cast<const Runtime2DAppImpl*>(userData);
    return CollectRuntimeSpineAnimEvents(owner, nullptr, 64u);
}

[[nodiscard]] bool ReadSpineAnimationEventAtBridgeCallback(void* userData, uint32_t index,
                                                           ScriptSpineAnimEventSummary& out) noexcept {
    out = ScriptSpineAnimEventSummary{};
    if (index >= 64u) {
        return false;
    }
    auto* owner = static_cast<const Runtime2DAppImpl*>(userData);
    ScriptSpineAnimEventSummary buf[64]{};
    const uint32_t total = CollectRuntimeSpineAnimEvents(owner, buf, 64u);
    if (index >= total) {
        return false;
    }
    out = buf[index];
    return true;
}

void FillScriptCameraSnapshot(const Runtime2DAppImpl* owner, const GameplayCameraSlot* slot,
                              ScriptCameraSnapshot& outSnap) noexcept {
    outSnap = ScriptCameraSnapshot{};
    if (owner == nullptr) {
        return;
    }
    const camera::Camera2DSnapshot* snap = owner->camera.TryPeekPublishedSnapshot(kPrimaryViewportId);
    if (snap == nullptr) {
        return;
    }
    outSnap.valid = snap->valid;
    outSnap.cameraGeneration = snap->cameraGeneration;
    outSnap.tickIndex = snap->tickIndex;
    outSnap.interpolationAlpha = snap->interpolationAlpha;
    outSnap.fixedPosition = snap->fixedState.position;
    outSnap.fixedRotation = snap->fixedState.rotation;
    outSnap.fixedZoom = snap->fixedState.zoom;
    outSnap.visualPosition = snap->visualState.position;
    outSnap.visualRotation = snap->visualState.rotation;
    outSnap.visualZoom = snap->visualState.zoom;
    outSnap.shakeOffset = snap->shake.offset;
    outSnap.shakeRotationRadians = snap->shake.rotationRadians;
    outSnap.shakeTrauma = snap->shake.trauma;
    outSnap.shakeIntensity = snap->shake.intensity;
    outSnap.clampToBounds = snap->fixedState.clampToBounds;
    outSnap.worldBounds = snap->fixedState.worldBounds;
    outSnap.pixelSnap = snap->fixedState.pixelSnap;
    outSnap.pixelsPerUnit = snap->fixedState.pixelsPerUnit;
    if (slot != nullptr) {
        outSnap.followEnabled = slot->committed.followEnabled;
        outSnap.reducedMotion = slot->committed.shakeConfig.reducedMotion;
    }
}

void QueryCameraSnapshotBridgeCallback(void* userData, ScriptCameraSnapshot& outSnap) noexcept {
    auto* owner = static_cast<Runtime2DAppImpl*>(userData);
    GameplayCameraSlot* slot = FindGameplaySlot(owner);
    if (slot == nullptr || slot->boundAdapter == nullptr || !slot->boundAdapter->IsBound() ||
        slot->boundPhase == ScriptCallPhase::ResetCandidate) {
        outSnap = ScriptCameraSnapshot{};
        return;
    }
    FillScriptCameraSnapshot(owner, slot, outSnap);
}

[[nodiscard]] bool TrySampleEntityFollowTarget(const SceneWorld* scene, ScriptEntityUuid uuid, Vec2& outPos,
                                               Vec2& outVel) noexcept {
    if (scene == nullptr || !uuid.IsValid()) {
        return false;
    }
    const EntityHandle h = scene->Resolve(EntityUUID{uuid.high, uuid.low});
    if (!h.IsValid() || !scene->Entities().IsAlive(h)) {
        return false;
    }
    const auto* node = scene->Tree().Get(h);
    if (node == nullptr) {
        return false;
    }
    outPos = Vec2(node->worldMatrix.m02, node->worldMatrix.m12);
    outVel = Vec2{};
    if (const EntityPropsComponent* ep = scene->GetEntityProps(h)) {
        outVel = ep->velocity;
    }
    return outPos.IsFinite() && outVel.IsFinite();
}

[[nodiscard]] Result<void> ReplayStagedCameraFeelOps(camera::Camera2DSystem& targetCamera, WorldMetaState& targetMeta,
                                                     const SceneWorld* scene, GameplayCameraFeelState& state,
                                                     const StagedCameraFeelOp* ops, uint32_t count) noexcept {
    for (uint32_t i = 0u; i < count; ++i) {
        const StagedCameraFeelOp& op = ops[i];
        Result<void> r = Result<void>::Success();
        switch (op.kind) {
            case StagedCameraFeelOpKind::AddTrauma:
                r = targetCamera.AddTrauma(kPrimaryViewportId, op.traumaDelta, op.seed);
                break;
            case StagedCameraFeelOpKind::ConfigureShake:
                r = targetCamera.SetShakeConfig(kPrimaryViewportId, op.shakeConfig);
                if (r.IsOk()) {
                    state.shakeConfig = op.shakeConfig;
                }
                break;
            case StagedCameraFeelOpKind::ResetShake:
                r = targetCamera.ResetShake(kPrimaryViewportId, op.seed);
                break;
            case StagedCameraFeelOpKind::SetWorldBounds:
                r = targetCamera.SetWorldBounds(kPrimaryViewportId, op.worldBounds, op.flag);
                if (r.IsOk()) {
                    state.boundsEnabled = op.flag;
                    state.worldBounds = op.worldBounds;
                }
                break;
            case StagedCameraFeelOpKind::SetPixelSnap:
                r = targetCamera.SetPixelSnap(kPrimaryViewportId, op.flag, op.pixelsPerUnit);
                if (r.IsOk()) {
                    state.pixelSnapEnabled = op.flag;
                    state.pixelsPerUnit = op.pixelsPerUnit;
                }
                break;
            case StagedCameraFeelOpKind::ConfigureFollowDeadzone: {
                const bool wasEnabled = state.followEnabled;
                r = targetCamera.SetFollowConfig(kPrimaryViewportId, op.followConfig);
                if (r.IsErr()) {
                    return r;
                }
                state.followEnabled = op.flag;
                state.followConfig = op.followConfig;
                state.followTargetUuid = op.targetEntityUuid;
                if (op.hasTarget) {
                    state.hasFollowTargetPos = true;
                    state.followTargetPos = op.targetWorldPos;
                    state.followTargetVel = op.targetVelocity;
                }
                if (op.targetEntityUuid.IsValid()) {
                    Vec2 ePos{};
                    Vec2 eVel{};
                    if (TrySampleEntityFollowTarget(scene, op.targetEntityUuid, ePos, eVel)) {
                        state.hasFollowTargetPos = true;
                        state.followTargetPos = ePos;
                        state.followTargetVel = eVel;
                    }
                }
                if (state.followEnabled) {
                    if (op.teleportImmediate) {
                        Vec2 tpPos(targetMeta.cameraX, targetMeta.cameraY);
                        if (op.targetEntityUuid.IsValid()) {
                            Vec2 ePos{};
                            Vec2 eVel{};
                            if (TrySampleEntityFollowTarget(scene, op.targetEntityUuid, ePos, eVel)) {
                                tpPos = ePos;
                            }
                        } else if (op.hasTarget) {
                            tpPos = op.targetWorldPos;
                        }
                        r = targetCamera.TeleportCamera(kPrimaryViewportId, tpPos);
                        if (r.IsOk()) {
                            targetMeta.cameraX = tpPos.x;
                            targetMeta.cameraY = tpPos.y;
                        }
                    } else if (!wasEnabled) {
                        r = targetCamera.TeleportCamera(kPrimaryViewportId,
                                                        Vec2(targetMeta.cameraX, targetMeta.cameraY));
                    }
                }
                break;
            }
        }
        if (r.IsErr()) {
            return r;
        }
    }
    return Result<void>::Success();
}

void QueryUiStateBridgeCallback(void* userData, uint64_t worldKey, bool isResetCandidate,
                                ScriptUiStateFeedback& outState) noexcept {
    QueryRuntimeUiStateFeedbackInternal(static_cast<const Runtime2DAppImpl*>(userData), worldKey, isResetCandidate,
                                        outState);
}

bool QueryUiVirtualListBridgeCallback(void* userData, uint64_t worldKey, bool isResetCandidate, StringView listId,
                                      ScriptUiVirtualListRangeFeedback& outRange) noexcept {
    return QueryRuntimeUiVirtualListRangeInternal(static_cast<const Runtime2DAppImpl*>(userData), worldKey,
                                                  isResetCandidate, listId, outRange);
}

void DestroyUiBridgeOwnerCallback(void* userData) noexcept {
    UnregisterScriptUiBridgeHost(static_cast<Runtime2DAppImpl*>(userData));
}

// Mapped switches only publish a read intent at commit. This step still belongs
// to the original world, including its presentation and VFX transactions.
[[nodiscard]] bool IsDeferredSwitch(const Runtime2DAppImpl* owner, ScriptCallPhase phase, bool pausedUi) noexcept {
    return !pausedUi && phase == ScriptCallPhase::FixedStep && owner && owner->scriptLevels;
}

// Both model and field keys ultimately occupy UiFixedText<64>. The staging
// slot shared with RML paths is larger and must not determine the key limit.
[[nodiscard]] Error QueueUiBinding(Array<StagedUiOp>& ops, StagedUiOp& op, StringView model,
                                   StringView field, StringView text = {}) noexcept {
    if (model.IsEmpty() || field.IsEmpty()) {
        return MakeRuntimeError(ErrorCode::InvalidArgument, "empty UI model or field name", 18u);
    }
    constexpr size_t kKeyCapacity = sizeof(op.modelOrWinId);
    if (model.Size() >= kKeyCapacity || field.Size() >= kKeyCapacity || text.Size() >= sizeof(op.textOrStyle)) {
        return MakeRuntimeError(ErrorCode::OutOfCapacity, "UI binding exceeds byte capacity", 18u);
    }
    if (model.ContainsEmbeddedNul() || field.ContainsEmbeddedNul() || text.ContainsEmbeddedNul() ||
        !model.CheckUtf8().IsValid() || !field.CheckUtf8().IsValid() || !text.CheckUtf8().IsValid()) {
        return MakeRuntimeError(ErrorCode::InvalidEncoding, "invalid UI binding string", 18u);
    }
    if (ops.Size() >= kMaxStagedUiOps) {
        return MakeRuntimeError(ErrorCode::OutOfCapacity, "staged UI op queue full", 18u);
    }
    CopyUtf8(op.modelOrWinId, sizeof(op.modelOrWinId), model);
    CopyUtf8(op.fieldOrRml, sizeof(op.fieldOrRml), field);
    if (op.kind == StagedUiOpKind::BindText) {
        CopyUtf8(op.textOrStyle, sizeof(op.textOrStyle), text);
    }
    if (!ops.TryPushBack(op)) {
        return MakeRuntimeError(ErrorCode::OutOfMemory, "staged UI bind OOM", 18u);
    }
    return {};
}

[[nodiscard]] bool IsFiniteTransform(const ScriptTransform2D& t) noexcept {
    return isfinite(t.x) && isfinite(t.y) && isfinite(t.rotation) && isfinite(t.scaleX) &&
           isfinite(t.scaleY);
}

template <class T>
concept HasSnapshotSpatialFilterFields = requires(T& s) {
    s.active = true;
    s.layerMask = 1u;
};

template <class T>
concept HasSnapshotWorldAabbFields = requires(T& s) {
    s.hasWorldAabb = true;
    s.aabbMinX = 0.0;
    s.aabbMinY = 0.0;
    s.aabbMaxX = 0.0;
    s.aabbMaxY = 0.0;
};

template <class SnapshotT>
void PopulateSnapshotSpatialMetadata(SnapshotT& snap, const MetaComponent* mc, const SceneWorld& scene,
                                     EntityHandle h) noexcept {
    if constexpr (HasSnapshotSpatialFilterFields<SnapshotT>) {
        snap.active = mc != nullptr ? mc->active : true;
        snap.layerMask = mc != nullptr ? mc->layerMask : 1u;
    } else {
        (void)mc;
    }
    if constexpr (HasSnapshotWorldAabbFields<SnapshotT>) {
        SpatialEntityBounds bounds{};
        if (scene.TryComputeEntityWorldBounds(h, bounds)) {
            snap.hasWorldAabb = true;
            snap.aabbMinX = bounds.minX;
            snap.aabbMinY = bounds.minY;
            snap.aabbMaxX = bounds.maxX;
            snap.aabbMaxY = bounds.maxY;
        } else {
            snap.hasWorldAabb = false;
        }
    } else {
        (void)scene;
        (void)h;
    }
}

[[nodiscard]] ScriptFieldKV* FindScriptField(WorldMetaState& m, uint64_t fieldId) noexcept {
    for (uint32_t i = 0u; i < m.scriptFieldCount && i < kMaxScriptFields; ++i) {
        if (m.scriptFields[i].fieldId == fieldId) {
            return &m.scriptFields[i];
        }
    }
    return nullptr;
}

[[nodiscard]] const ScriptFieldKV* FindScriptFieldConst(const WorldMetaState& m, uint64_t fieldId) noexcept {
    for (uint32_t i = 0u; i < m.scriptFieldCount && i < kMaxScriptFields; ++i) {
        if (m.scriptFields[i].fieldId == fieldId) {
            return &m.scriptFields[i];
        }
    }
    return nullptr;
}

[[nodiscard]] bool UpsertScriptField(WorldMetaState& m, uint64_t fieldId, int64_t rawBits) noexcept {
    if (ScriptFieldKV* existing = FindScriptField(m, fieldId)) {
        existing->value = rawBits;
        return true;
    }
    if (m.scriptFieldCount >= kMaxScriptFields) {
        return false;
    }
    m.scriptFields[m.scriptFieldCount++] = ScriptFieldKV{fieldId, rawBits};
    return true;
}

} // namespace

namespace internal {

// ============================================================================
// ScriptWorldContextAdapter (5 Core Primitive Groups — RFC-0012 Pillar 6)
// ============================================================================

void ScriptWorldContextAdapter::Bind(Runtime2DAppImpl* owner, SceneWorld* targetScene, WorldMetaState* targetMeta,
                                     ScriptCallPhase phase, bool pausedUi) noexcept {
    m_pausedUi = pausedUi;
    m_owner = owner;
    m_scene = targetScene;
    m_meta = targetMeta;
    m_phase = phase;
    m_bound = (owner != nullptr && targetScene != nullptr && targetMeta != nullptr);
    m_latch = ScriptErrorLatch{};
    m_sceneOps.Clear();
    m_uiOps.Clear();
    m_vfxEvents.Clear();
    m_presentationCmds.Clear();
    m_presentationBudget.Reset();
    m_pendingReceiptAcks = 0u;
    m_uiActionRecords.Clear();
    m_cameraReq = ScriptCameraRequest{};
    m_hasCameraReq = false;
    m_hasLevelSwitch = false;
    m_reqLevelId = 0u;
    m_reqSceneName[0] = '\0';
    m_hasRestart = false;
    m_hasPauseReq = false;
    m_reqPaused = false;
    RebuildEntityCache();

    if (m_owner != nullptr) {
        RegisterScriptUiBridgeHost(m_owner);
        const bool isReset = (phase == ScriptCallPhase::ResetCandidate);
        if (!isReset) {
            PruneStaleScriptUiVirtualLists(m_owner);
        }
        const uint64_t feedbackWorldKey = targetScene != nullptr ? targetScene->Key() : m_owner->activeWorldKey;
        SetUiFeedbackProvider(UiFeedbackProvider{m_owner, feedbackWorldKey, isReset, &QueryUiStateBridgeCallback,
                                                 &QueryUiVirtualListBridgeCallback, &DestroyUiBridgeOwnerCallback});
        if (GameplayCameraSlot* gslot = EnsureGameplaySlot(m_owner)) {
            gslot->boundAdapter = this;
            gslot->boundScene = m_scene;
            gslot->boundPhase = phase;
            gslot->boundPausedUi = pausedUi;
            gslot->stagedCount = 0u;
            gslot->stagedFeelCount = 0u;
            gslot->stagedSpineMixRuleCount = 0u;
            gslot->stagedSpineEventVfxRuleCount = 0u;
            gslot->hasStepCameraRequest = false;
            gslot->stepCameraReq = ScriptCameraRequest{};
            SetGameplayProvider(GameplayProvider{
                m_owner,
                m_owner,
                &QueryEntitiesInRectBridgeCallback,
                &QueryEntitiesInRadiusBridgeCallback,
                &FindNearestEntityBridgeCallback,
                &AddCameraTraumaBridgeCallback,
                &ConfigureCameraShakeBridgeCallback,
                &ConfigureCameraFollowDeadzoneBridgeCallback,
                &SetCameraWorldBoundsBridgeCallback,
                &SetCameraPixelSnapBridgeCallback,
                &ResetCameraShakeBridgeCallback,
                &QueryCameraSnapshotBridgeCallback,
                &DestroyGameplayOwnerCallback,
            });
            SetFeelInputProvider(FeelInputProvider{
                m_owner,
                &TriggerHitstopBridgeCallback,
                &SetTimeScaleBridgeCallback,
                &TriggerHapticsPulseBridgeCallback,
                &ConsumeBufferedActionBridgeCallback,
                &HasComboMatchBridgeCallback,
                &BufferedActionCountBridgeCallback,
                &BufferedActionIdAtBridgeCallback,
                &ActiveComboMatchCountBridgeCallback,
                &ActiveComboMatchIdAtBridgeCallback,
            });
            SetSpineScriptProvider(SpineScriptProvider{
                m_owner,
                &StageSpineMixRuleBridgeCallback,
                &StageSpineEventVfxRuleBridgeCallback,
                &SpineAnimationEventCountBridgeCallback,
                &ReadSpineAnimationEventAtBridgeCallback,
            });
        } else {
            ClearGameplayQueries();
            ClearFeelInputProvider();
            ClearSpineScriptProvider();
        }
    } else {
        ClearUiFeedbackQueries();
        ClearGameplayQueries();
        ClearFeelInputProvider();
        ClearSpineScriptProvider();
    }

    if (m_owner != nullptr && phase == ScriptCallPhase::FixedStep) {
        const StagedScriptUiActionRecord* srcRecords =
            pausedUi ? owner->scriptUiRecords : owner->stagedStepUiRecords;
        for (uint32_t i = 0; i < owner->stagedStepUiActionCount; ++i) {
            if (!m_uiActionRecords.TryPushBack(srcRecords[i])) {
                (void)Latch(MakeRuntimeError(ErrorCode::OutOfMemory, "cannot copy frozen UI actions", 3u));
                return;
            }
        }
    }
}

void ScriptWorldContextAdapter::Unbind() noexcept {
    if (GameplayCameraSlot* gslot = FindGameplaySlot(m_owner)) {
        gslot->boundAdapter = nullptr;
        gslot->boundScene = nullptr;
        gslot->boundPausedUi = false;
    }
    ClearUiFeedbackQueries();
    ClearGameplayQueries();
    ClearFeelInputProvider();
    ClearSpineScriptProvider();
    m_bound = false;
    m_owner = nullptr;
    m_scene = nullptr;
    m_meta = nullptr;
    m_entityCache.Clear();
}

void ScriptWorldContextAdapter::RebuildEntityCache() noexcept {
    m_entityCache.Clear();
    if (m_scene == nullptr) {
        return;
    }
    const auto& pool = m_scene->Entities();
    const uint32_t high = pool.HighWaterMark();
    for (uint32_t slot = 0u; slot < high; ++slot) {
        const EntityHandle h = pool.At(slot);
        if (h.IsValid() && pool.IsAlive(h)) {
            if (!m_entityCache.TryPushBack(h)) {
                m_entityCache.Clear();
                (void)Latch(MakeRuntimeError(ErrorCode::OutOfMemory, "entity cache allocation failed", 6u));
                return;
            }
        }
    }
}

Error ScriptWorldContextAdapter::Latch(Error err) noexcept {
    if (!m_latch.hasError) {
        m_latch.hasError = true;
        m_latch.firstError = err;
        m_latch.opIndex = err.position;
    }
    return err;
}

bool ScriptWorldContextAdapter::EnsureBound(Error& outErr) noexcept {
    if (m_bound && m_owner != nullptr && m_scene != nullptr && m_meta != nullptr) {
        return true;
    }
    outErr = Latch(MakeRuntimeError(ErrorCode::InvalidState, "IScriptWorldContext used outside active step", 1u));
    return false;
}

Result<ScriptEntityUuid> ScriptWorldContextAdapter::ResolveRefToUuid(ScriptEntityRef ref) noexcept {
    Error err{};
    if (!EnsureBound(err)) {
        return err;
    }
    if (!ref.IsValid()) {
        return Latch(MakeRuntimeError(ErrorCode::InvalidHandle, "invalid ScriptEntityRef", 2u));
    }
    if (ref.worldKey != m_scene->Key()) {
        return Latch(MakeRuntimeError(ErrorCode::StaleLease, "ScriptEntityRef worldKey mismatch", 2u));
    }
    EntityHandle h{};
    h.raw = ref.handleRaw;
    if (!m_scene->Entities().IsAlive(h)) {
        return Latch(MakeRuntimeError(ErrorCode::StaleLease, "ScriptEntityRef stale or dead entity", 2u));
    }
    const EntityUUID uuid = m_scene->Id(h);
    if (!uuid.Valid()) {
        return Latch(MakeRuntimeError(ErrorCode::NotFound, "entity UUID missing", 2u));
    }
    return Result<ScriptEntityUuid>::Success(ScriptEntityUuid{uuid.high, uuid.low});
}

ScriptStepInfo ScriptWorldContextAdapter::StepInfo() const noexcept {
    ScriptStepInfo md{};
    if (!m_bound || m_owner == nullptr || m_scene == nullptr || m_meta == nullptr) {
        return md;
    }
    md.worldKey = m_scene->Key();
    md.simTick = m_meta->simTick;
    md.fixedDt = m_owner->fixedDt;
    md.levelId = m_meta->levelId;
    md.scriptVersion = m_meta->scriptVersion;
    md.phase = m_phase;
    md.viewportWidth = m_owner->width;
    md.viewportHeight = m_owner->height;
    md.dpr = m_owner->dpr;
    md.paused = m_owner->hostServices && m_owner->hostServices->Paused();
    return md;
}

Result<ScriptActionState> ScriptWorldContextAdapter::ReadAction(uint64_t actionId) noexcept {
    Error err{};
    if (!EnsureBound(err)) {
        return err;
    }
    const input::ActionFrame* frame = m_owner->input.CurrentFrame();
    if (frame == nullptr) {
        ScriptActionState empty{};
        empty.actionId = actionId;
        return Result<ScriptActionState>::Success(empty);
    }
    const input::ActionSnapshot* val = frame->Find(actionId);
    if (val == nullptr) {
        return Latch(MakeRuntimeError(ErrorCode::NotFound, "undeclared actionId", 3u));
    }
    ScriptActionState out{};
    out.actionId = actionId;
    const Vec2 value = val->Value();
    out.x = value.x;
    out.y = value.y;
    out.held = val->held;
    out.justPressed = val->justPressed;
    out.justReleased = val->justReleased;
    out.buffered = val->buffered;
    return Result<ScriptActionState>::Success(out);
}

uint32_t ScriptWorldContextAdapter::DeclaredActionCount() const noexcept {
    if (!m_bound || m_owner == nullptr) {
        return 0u;
    }
    const input::ActionFrame* frame = m_owner->input.CurrentFrame();
    return frame != nullptr ? static_cast<uint32_t>(frame->Actions().Size()) : 0u;
}

Result<ScriptActionState> ScriptWorldContextAdapter::ReadActionAt(uint32_t index) noexcept {
    Error err{};
    if (!EnsureBound(err)) {
        return err;
    }
    const input::ActionFrame* frame = m_owner->input.CurrentFrame();
    if (frame == nullptr || index >= frame->Actions().Size()) {
        return Latch(MakeRuntimeError(ErrorCode::InvalidArgument, "action index out of range", 3u));
    }
    return ReadAction(frame->Actions()[index].action);
}

Result<bool> ScriptWorldContextAdapter::IsKeyHeld(uint32_t keyCode) noexcept {
    Error err{};
    if (!EnsureBound(err)) {
        return err;
    }
    return Result<bool>::Success(m_owner->input.IsKeyCurrentlyHeld(keyCode));
}

uint32_t ScriptWorldContextAdapter::ActivePointerCount() const noexcept {
    if (!m_bound || m_owner == nullptr) {
        return 0u;
    }
    const uint32_t touches = m_owner->input.ActiveTouchCount();
    return 1u + touches; // index 0 = primary mouse pointer, 1..N = active touches
}

Result<ScriptPointerState> ScriptWorldContextAdapter::ReadPointer(uint32_t index) noexcept {
    Error err{};
    if (!EnsureBound(err)) {
        return err;
    }
    const uint32_t count = ActivePointerCount();
    if (index >= count) {
        return Latch(MakeRuntimeError(ErrorCode::InvalidArgument, "pointer index out of range", 4u));
    }
    ScriptPointerState ps{};
    if (index == 0u) {
        ps.pointerId = 1u;
        ps.logicalX = m_owner->input.LastPointerLogical().x;
        ps.logicalY = m_owner->input.LastPointerLogical().y;
        ps.wheelDeltaX = m_owner->input.StepWheelDelta().x;
        ps.wheelDeltaY = m_owner->input.StepWheelDelta().y;
        ps.primaryJustPressed = m_owner->input.PrimaryMouseJustPressed();
        ps.secondaryJustPressed = m_owner->input.SecondaryMouseJustPressed();
        ps.primaryDown = m_owner->input.PrimaryMouseDown();
        ps.secondaryDown = m_owner->input.SecondaryMouseDown();
        ps.middleDown = m_owner->input.MiddleMouseDown();
        ps.hovered = m_owner->input.MouseHovered();
        ps.isTouch = false;
        ps.active = ps.hovered || ps.primaryDown || ps.secondaryDown || ps.middleDown;
    } else {
        const auto tp = m_owner->input.GetActiveTouch(index - 1u);
        ps.pointerId = tp.pointerId;
        ps.logicalX = tp.logicalPos.x;
        ps.logicalY = tp.logicalPos.y;
        ps.primaryJustPressed = tp.justPressed;
        ps.primaryDown = tp.active;
        ps.isTouch = true;
        ps.active = tp.active;
    }
    Result<camera::SnapshotToken> tok = m_owner->camera.GetSnapshotToken(kPrimaryViewportId);
    if (tok.IsOk()) {
        Result<Vec2> wp =
            m_owner->camera.ScreenToWorld2D(tok.Value(), Vec2(ps.logicalX, ps.logicalY), camera::CameraSample::FixedTick);
        if (wp.IsOk()) {
            ps.worldX = wp.Value().x;
            ps.worldY = wp.Value().y;
        }
    }
    return Result<ScriptPointerState>::Success(ps);
}

uint32_t ScriptWorldContextAdapter::UiActionEventCount() const noexcept {
    return static_cast<uint32_t>(m_uiActionRecords.Size());
}

Result<ScriptUiActionEvent> ScriptWorldContextAdapter::ReadUiActionEvent(uint32_t index) noexcept {
    Error err{};
    if (!EnsureBound(err)) {
        return err;
    }
    if (index >= m_uiActionRecords.Size()) {
        return Latch(MakeRuntimeError(ErrorCode::InvalidArgument, "UI action event index out of range", 5u));
    }
    const StagedScriptUiActionRecord& r = m_uiActionRecords.Data()[index];
    ScriptUiActionEvent out{};
    CopyUtf8(out.windowId, sizeof(out.windowId), StringView(r.windowId));
    CopyUtf8(out.actionName, sizeof(out.actionName), StringView(r.actionName));
    CopyUtf8(out.sourceId, sizeof(out.sourceId), StringView(r.sourceElementId));
    CopyUtf8(out.argUtf8, sizeof(out.argUtf8), StringView(r.arg));
    out.sequence = r.sequence;
    out.actionId = r.actionId;
    return Result<ScriptUiActionEvent>::Success(out);
}

Result<uint32_t> ScriptWorldContextAdapter::NextRandomU32() noexcept {
    Error err{};
    if (!EnsureBound(err)) {
        return err;
    }
    if (m_pausedUi) {
        return Latch(MakeRuntimeError(ErrorCode::InvalidState, "paused UI cannot change simulation state", 23u));
    }
    Pcg32 rng{};
    rng.Restore(Pcg32State{m_meta->rngState, m_meta->rngInc});
    const uint32_t v = rng.NextU32();
    m_meta->rngState = rng.State();
    m_meta->rngInc = rng.Snapshot().inc;
    return Result<uint32_t>::Success(v);
}

Result<float> ScriptWorldContextAdapter::NextRandomFloat01() noexcept {
    Result<uint32_t> r = NextRandomU32();
    if (r.IsErr()) {
        return r.GetError();
    }
    const float f = static_cast<float>(r.Value() >> 8u) * (1.0f / 16777216.0f);
    return Result<float>::Success(f);
}

uint64_t ScriptWorldContextAdapter::CurrentRngState() const noexcept {
    return (m_bound && m_meta != nullptr) ? m_meta->rngState : 0u;
}

uint64_t ScriptWorldContextAdapter::CurrentRngIncrement() const noexcept {
    return (m_bound && m_meta != nullptr) ? m_meta->rngInc : 1u;
}

uint32_t ScriptWorldContextAdapter::EntityCount() const noexcept {
    return static_cast<uint32_t>(m_entityCache.Size());
}

uint32_t ScriptWorldContextAdapter::EntityCapacity() const noexcept {
    return (m_bound && m_scene != nullptr) ? m_scene->Entities().Capacity() : 0u;
}

Result<ScriptEntityRef> ScriptWorldContextAdapter::FindEntityByUuid(ScriptEntityUuid uuid) noexcept {
    Error err{};
    if (!EnsureBound(err)) {
        return err;
    }
    if (!uuid.IsValid()) {
        return Latch(MakeRuntimeError(ErrorCode::InvalidArgument, "zero UUID in FindEntityByUuid", 6u));
    }
    const EntityHandle h = m_scene->Resolve(EntityUUID{uuid.high, uuid.low});
    if (!h.IsValid() || !m_scene->Entities().IsAlive(h)) {
        // Normal lookup miss: DO NOT latch ErrorLatch() per RFC-0012 / #177 contract!
        return Result<ScriptEntityRef>::Failure(MakeRuntimeError(ErrorCode::NotFound, "entity UUID not found", 6u));
    }
    ScriptEntityRef ref{};
    ref.worldKey = m_scene->Key();
    ref.handleRaw = h.raw;
    return Result<ScriptEntityRef>::Success(ref);
}

Result<ScriptEntitySnapshot> ScriptWorldContextAdapter::ReadEntity(ScriptEntityRef ref) noexcept {
    Error err{};
    if (!EnsureBound(err)) {
        return err;
    }
    if (!ref.IsValid() || ref.worldKey != m_scene->Key()) {
        return Latch(MakeRuntimeError(ErrorCode::StaleLease, "stale or invalid ScriptEntityRef", 7u));
    }
    EntityHandle h{};
    h.raw = ref.handleRaw;
    if (!m_scene->Entities().IsAlive(h)) {
        return Latch(MakeRuntimeError(ErrorCode::StaleLease, "entity no longer alive", 7u));
    }
    ScriptEntitySnapshot snap{};
    snap.ref = ref;
    const EntityUUID eu = m_scene->Id(h);
    snap.uuid = ScriptEntityUuid{eu.high, eu.low};
    snap.alive = true;
    // Clear ScriptEntitySnapshot's default 24x24 extent so bare point entities
    // (no EntityPropsComponent) never inherit a phantom collision box (CORE-06 DIV-06-03).
    snap.width = 0.0f;
    snap.height = 0.0f;

    if (const auto* node = m_scene->Tree().Get(h)) {
        if (node->parent.IsValid() && m_scene->Entities().IsAlive(node->parent)) {
            const EntityUUID pu = m_scene->Id(node->parent);
            snap.parentUuid = ScriptEntityUuid{pu.high, pu.low};
        }
        auto transform = [](const Transform2D& matrix) noexcept {
            Vec2 pos{}, scale{};
            float angle = 0.0f;
            DecomposeTransform(matrix, pos, angle, scale);
            return ScriptTransform2D{pos.x, pos.y, angle, scale.x, scale.y};
        };
        snap.local = transform(node->local);
        Transform2D worldMatrix = node->worldMatrix;
        if (m_scene->TryResolveEntityWorldMatrix(h, worldMatrix)) {
            snap.world = transform(worldMatrix);
        } else {
            snap.world = transform(node->worldMatrix);
        }
    }
    const MetaComponent* mc = m_scene->GetMeta(h);
    if (mc != nullptr) {
        snap.kind = mc->kind;
        snap.flags = mc->flags;
    }
    if (const EntityPropsComponent* pr = m_scene->GetEntityProps(h)) {
        snap.vx = pr->velocity.x;
        snap.vy = pr->velocity.y;
        snap.width = pr->width;
        snap.height = pr->height;
        snap.hp = pr->hp;
        for (uint32_t i = 0u; i < 4u; ++i) {
            snap.custom[i] = pr->custom[i];
        }
    }
    PopulateSnapshotSpatialMetadata(snap, mc, *m_scene, h);
    return Result<ScriptEntitySnapshot>::Success(snap);
}

Result<ScriptEntitySnapshot> ScriptWorldContextAdapter::ReadEntityAt(uint32_t index) noexcept {
    Error err{};
    if (!EnsureBound(err)) {
        return err;
    }
    if (index >= m_entityCache.Size()) {
        return Latch(MakeRuntimeError(ErrorCode::InvalidArgument, "entity index out of range", 7u));
    }
    const EntityHandle h = m_entityCache.Data()[index];
    ScriptEntityRef ref{m_scene->Key(), h.raw};
    return ReadEntity(ref);
}

Result<void> ScriptWorldContextAdapter::QueueSpawnEntity(const ScriptSpawnEntityDesc& desc) noexcept {
    Error err{};
    if (!EnsureBound(err)) {
        return err;
    }
    if (!desc.uuid.IsValid() || !IsFiniteTransform(desc.local) || !isfinite(desc.width) || !isfinite(desc.height) ||
        desc.width < 0.0f || desc.height < 0.0f) {
        return Latch(MakeRuntimeError(ErrorCode::InvalidArgument, "invalid ScriptSpawnEntityDesc", 8u));
    }
    if (m_sceneOps.Size() >= kMaxStagedSceneOps) {
        return Latch(MakeRuntimeError(ErrorCode::OutOfCapacity, "staged scene op queue full", 8u));
    }
    StagedSceneOp op{};
    op.kind = StagedSceneOpKind::Spawn;
    op.uuid = desc.uuid;
    op.parentUuid = desc.parentUuid;
    op.spawn = desc;
    if (!m_sceneOps.TryPushBack(op)) {
        return Latch(MakeRuntimeError(ErrorCode::OutOfMemory, "staged spawn OOM", 8u));
    }
    return Result<void>::Success();
}

Result<void> ScriptWorldContextAdapter::QueueDestroyEntity(ScriptEntityRef ref) noexcept {
    Result<ScriptEntityUuid> u = ResolveRefToUuid(ref);
    if (u.IsErr()) {
        return u.GetError();
    }
    return QueueDestroyEntityByUuid(u.Value());
}

Result<void> ScriptWorldContextAdapter::QueueDestroyEntityByUuid(ScriptEntityUuid uuid) noexcept {
    Error err{};
    if (!EnsureBound(err)) {
        return err;
    }
    if (!uuid.IsValid()) {
        return Latch(MakeRuntimeError(ErrorCode::InvalidArgument, "zero UUID in QueueDestroyEntityByUuid", 9u));
    }
    if (m_sceneOps.Size() >= kMaxStagedSceneOps) {
        return Latch(MakeRuntimeError(ErrorCode::OutOfCapacity, "staged scene op queue full", 9u));
    }
    StagedSceneOp op{};
    op.kind = StagedSceneOpKind::Destroy;
    op.uuid = uuid;
    if (!m_sceneOps.TryPushBack(op)) {
        return Latch(MakeRuntimeError(ErrorCode::OutOfMemory, "staged destroy OOM", 9u));
    }
    return Result<void>::Success();
}

Result<void> ScriptWorldContextAdapter::QueueSetParent(ScriptEntityRef child, ScriptEntityRef parent) noexcept {
    Result<ScriptEntityUuid> cu = ResolveRefToUuid(child);
    if (cu.IsErr()) {
        return cu.GetError();
    }
    ScriptEntityUuid pu{};
    if (parent.IsValid()) {
        Result<ScriptEntityUuid> pur = ResolveRefToUuid(parent);
        if (pur.IsErr()) {
            return pur.GetError();
        }
        pu = pur.Value();
    }
    return QueueSetParentByUuid(cu.Value(), pu);
}

Result<void> ScriptWorldContextAdapter::QueueSetParentByUuid(ScriptEntityUuid childUuid,
                                                             ScriptEntityUuid parentUuid) noexcept {
    Error err{};
    if (!EnsureBound(err)) {
        return err;
    }
    if (!childUuid.IsValid() || childUuid == parentUuid) {
        return Latch(MakeRuntimeError(ErrorCode::InvalidArgument, "invalid parent/child UUID", 10u));
    }
    if (m_sceneOps.Size() >= kMaxStagedSceneOps) {
        return Latch(MakeRuntimeError(ErrorCode::OutOfCapacity, "staged scene op queue full", 10u));
    }
    StagedSceneOp op{};
    op.kind = StagedSceneOpKind::SetParent;
    op.uuid = childUuid;
    op.parentUuid = parentUuid;
    if (!m_sceneOps.TryPushBack(op)) {
        return Latch(MakeRuntimeError(ErrorCode::OutOfMemory, "staged reparent OOM", 10u));
    }
    return Result<void>::Success();
}

Result<void> ScriptWorldContextAdapter::QueueSetLocalTransform(ScriptEntityRef ref, ScriptTransform2D local) noexcept {
    Result<ScriptEntityUuid> u = ResolveRefToUuid(ref);
    if (u.IsErr()) {
        return u.GetError();
    }
    return QueueSetLocalTransformByUuid(u.Value(), local);
}

Result<void> ScriptWorldContextAdapter::QueueSetLocalTransformByUuid(ScriptEntityUuid uuid,
                                                                     ScriptTransform2D local) noexcept {
    Error err{};
    if (!EnsureBound(err)) {
        return err;
    }
    if (!uuid.IsValid() || !IsFiniteTransform(local)) {
        return Latch(MakeRuntimeError(ErrorCode::InvalidArgument, "invalid transform", 11u));
    }
    if (m_sceneOps.Size() >= kMaxStagedSceneOps) {
        return Latch(MakeRuntimeError(ErrorCode::OutOfCapacity, "staged scene op queue full", 11u));
    }
    StagedSceneOp op{};
    op.kind = StagedSceneOpKind::SetLocalTransform;
    op.uuid = uuid;
    op.transform = local;
    if (!m_sceneOps.TryPushBack(op)) {
        return Latch(MakeRuntimeError(ErrorCode::OutOfMemory, "staged transform OOM", 11u));
    }
    return Result<void>::Success();
}

Result<void> ScriptWorldContextAdapter::QueueSetEntityProps(ScriptEntityRef ref,
                                                            const ScriptEntityPropsPatch& props) noexcept {
    Result<ScriptEntityUuid> u = ResolveRefToUuid(ref);
    if (u.IsErr()) {
        return u.GetError();
    }
    return QueueSetEntityPropsByUuid(u.Value(), props);
}

Result<void> ScriptWorldContextAdapter::QueueSetEntityPropsByUuid(ScriptEntityUuid uuid,
                                                                  const ScriptEntityPropsPatch& props) noexcept {
    Error err{};
    if (!EnsureBound(err)) {
        return err;
    }
    if (!uuid.IsValid() || !isfinite(props.vx) || !isfinite(props.vy) || !isfinite(props.width) ||
        !isfinite(props.height) || props.width < 0.0f || props.height < 0.0f) {
        return Latch(MakeRuntimeError(ErrorCode::InvalidArgument, "invalid entity props", 12u));
    }
    if (m_sceneOps.Size() >= kMaxStagedSceneOps) {
        return Latch(MakeRuntimeError(ErrorCode::OutOfCapacity, "staged scene op queue full", 12u));
    }
    StagedSceneOp op{};
    op.kind = StagedSceneOpKind::SetProps;
    op.uuid = uuid;
    op.props = props;
    if (!m_sceneOps.TryPushBack(op)) {
        return Latch(MakeRuntimeError(ErrorCode::OutOfMemory, "staged props OOM", 12u));
    }
    return Result<void>::Success();
}

Result<void> ScriptWorldContextAdapter::StageSpriteVisual(ScriptEntityRef ref,
                                                          const ScriptSpriteVisualDesc& visual) noexcept {
    Result<ScriptEntityUuid> u = ResolveRefToUuid(ref);
    if (u.IsErr()) {
        return u.GetError();
    }
    return StageSpriteVisualByUuid(u.Value(), visual);
}

Result<void> ScriptWorldContextAdapter::StageSpriteVisualByUuid(ScriptEntityUuid uuid,
                                                                const ScriptSpriteVisualDesc& visual) noexcept {
    Error err{};
    if (!EnsureBound(err)) {
        return err;
    }
    if (!uuid.IsValid() || !isfinite(visual.cornerRadius) || visual.cornerRadius < 0.0f || !isfinite(visual.zOrder) ||
        visual.sortLayer < INT16_MIN || visual.sortLayer > INT16_MAX || visual.shape > ScriptShapeKind::SdfRect ||
        visual.sampler > ScriptSamplerMode::Nearest || visual.blend > ScriptBlendMode::Multiply ||
        !isfinite(visual.u0) || !isfinite(visual.v0) || !isfinite(visual.u1) || !isfinite(visual.v1)) {
        return Latch(MakeRuntimeError(ErrorCode::InvalidArgument, "invalid sprite visual", 13u));
    }
    if (visual.textureAssetId != 0u && !m_owner->ResolveSpriteTexture(visual.textureAssetId).IsValid()) {
        return Latch(MakeRuntimeError(ErrorCode::NotFound, "unregistered sprite texture", 13u));
    }
    if (visual.textureAssetId != 0u && !visual.useExplicitUv && visual.shape == ScriptShapeKind::Sprite) {
        const auto* page = m_owner->FindProjectAtlas(visual.textureAssetId);
        if (page && !page->Find(visual.atlasTileIndex)) {
            return Latch(MakeRuntimeError(ErrorCode::NotFound, "project sprite tile not found", visual.atlasTileIndex));
        }
    }
    if (m_sceneOps.Size() >= kMaxStagedSceneOps) {
        return Latch(MakeRuntimeError(ErrorCode::OutOfCapacity, "staged scene op queue full", 13u));
    }
    StagedSceneOp op{};
    op.kind = StagedSceneOpKind::SetSprite;
    op.uuid = uuid;
    op.sprite = visual;
    if (!m_sceneOps.TryPushBack(op)) {
        return Latch(MakeRuntimeError(ErrorCode::OutOfMemory, "staged sprite OOM", 13u));
    }
    return Result<void>::Success();
}

Result<void> ScriptWorldContextAdapter::StageCameraRequest(const ScriptCameraRequest& request) noexcept {
    Error err{};
    if (!EnsureBound(err)) {
        return err;
    }
    if ((request.setPosition && (!isfinite(request.x) || !isfinite(request.y))) ||
        (request.setZoom && (!isfinite(request.zoom) || request.zoom <= 0.0f)) ||
        (request.setRotation && !isfinite(request.rotation))) {
        return Latch(MakeRuntimeError(ErrorCode::InvalidArgument, "invalid camera request", 14u));
    }
    if (!m_hasCameraReq) {
        m_cameraReq = request;
        m_hasCameraReq = true;
    } else {
        if (request.setPosition) {
            m_cameraReq.x = request.x;
            m_cameraReq.y = request.y;
            m_cameraReq.setPosition = true;
        }
        if (request.setZoom) {
            m_cameraReq.zoom = request.zoom;
            m_cameraReq.setZoom = true;
        }
        if (request.setRotation) {
            m_cameraReq.rotation = request.rotation;
            m_cameraReq.setRotation = true;
        }
        m_cameraReq.snapImmediate = m_cameraReq.snapImmediate || request.snapImmediate;
    }
    if (GameplayCameraSlot* gslot = FindGameplaySlot(m_owner)) {
        gslot->hasStepCameraRequest = true;
        gslot->stepCameraReq = m_cameraReq;
    }
    return Result<void>::Success();
}

Result<void> ScriptWorldContextAdapter::StageVfxEvent(const ScriptVfxEventRequest& request) noexcept {
    Error err{};
    if (!EnsureBound(err)) {
        return err;
    }
    if (m_pausedUi || m_phase != ScriptCallPhase::FixedStep || m_hasRestart ||
        (m_hasLevelSwitch && !IsDeferredSwitch(m_owner, m_phase, m_pausedUi))) {
        return Latch(MakeRuntimeError(ErrorCode::InvalidState, "VFX event outside active fixed step", 15u));
    }
    if (!request.burstCount || !isfinite(request.x) || !isfinite(request.y) || !isfinite(request.dirX) ||
        !isfinite(request.dirY) || !isfinite(request.scale) || request.scale <= 0.0f) {
        return Latch(MakeRuntimeError(ErrorCode::InvalidArgument, "invalid VFX event request", 15u));
    }
    if (m_vfxEvents.Size() >= kMaxStagedVfxEvents) {
        return Latch(MakeRuntimeError(ErrorCode::OutOfCapacity, "staged VFX event queue full", 15u));
    }
    if (!request.effectAssetId && !m_owner->vfxSystem.IsAlive(m_owner->vfxHandle)) {
        return Latch(MakeRuntimeError(ErrorCode::InvalidState, "no active default emitter", 15u));
    }
    if (request.effectAssetId && (request.dirX != 0.0f || request.dirY != 0.0f ||
                                  request.tintRgba != 0xFFFFFFFFu || request.scale != 1.0f)) {
        return Latch(MakeRuntimeError(ErrorCode::UnsupportedPlatform, "NEF1 burst overrides unsupported", 15u));
    }
    if (!m_presentationBudget.TryAcceptOp(ScriptUnifiedOpCode::StageVfxEvent, 56u,
            nova::presentation::contract::ErrorStage::FixedStepPreflight)) {
        const auto first = m_presentationBudget.errorLatch.First();
        return Latch(MakeRuntimeError(ContractErrorToErrorCode(first.code), "VFX event budget exceeded", first.opIndex));
    }
    if (!m_vfxEvents.TryPushBack(request)) {
        return Latch(MakeRuntimeError(ErrorCode::OutOfMemory, "staged VFX event OOM", 15u));
    }
    if (request.effectAssetId) {
        // Private conversion only. StagePresentationCommand still rejects public opcodes below 16.
        ScriptPresentationCmd cmd{};
        cmd.opcode = ScriptUnifiedOpCode::StageVfxEvent;
        cmd.assetGuid = request.effectAssetId;
        cmd.uuidHigh = request.attachEntityUuid.high;
        cmd.uuidLow = request.attachEntityUuid.low;
        cmd.u32A = static_cast<uint32_t>(nova::presentation::contract::ClockDomain::VisualFrame);
        cmd.u32B = request.burstCount;
        cmd.f2 = 1.0f;
        if ((m_presentationCmds.Size() == m_presentationCmds.Capacity() &&
             !m_presentationCmds.Reserve(m_presentationCmds.Size() + 64u)) || !m_presentationCmds.TryPushBack(cmd)) {
            return Latch(MakeRuntimeError(ErrorCode::OutOfMemory, "VFX presentation staging failed", 15u));
        }
    }
    return {};
}

Result<void> ScriptWorldContextAdapter::ResolveVfxEventAttachments() noexcept {
    size_t commandIndex = 0;
    for (const auto& ev : m_vfxEvents.AsSpan()) {
        Vec2 point(ev.x, ev.y);
        Vec2 direction(ev.dirX, ev.dirY);
        if (ev.attachEntityUuid.IsValid()) {
            const auto target = m_scene->Resolve(EntityUUID{ev.attachEntityUuid.high, ev.attachEntityUuid.low});
            if (!target.IsValid() || !m_scene->Entities().IsAlive(target) || !m_scene->Tree().Get(target)) {
                return MakeRuntimeError(ErrorCode::NotFound, "VFX attachment not in candidate scene", 15u);
            }
            const auto& matrix = m_scene->Tree().Get(target)->worldMatrix;
            point = matrix.Apply(point);
            direction = Vec2(matrix.m00 * ev.dirX + matrix.m01 * ev.dirY, matrix.m10 * ev.dirX + matrix.m11 * ev.dirY);
        }
        if (!isfinite(point.x) || !isfinite(point.y) || !isfinite(direction.x) || !isfinite(direction.y) ||
            ((ev.dirX != 0.0f || ev.dirY != 0.0f) && direction.x == 0.0f && direction.y == 0.0f)) {
            return MakeRuntimeError(ErrorCode::InvalidArgument, "invalid VFX attachment transform", 15u);
        }
        if (!ev.effectAssetId) {
            m_owner->stepBursts[m_owner->stepBurstCount++] =
                {m_owner->vfxHandle, point, direction, ev.burstCount, ev.tintRgba, ev.scale};
            continue;
        }
        while (commandIndex < m_presentationCmds.Size() &&
               m_presentationCmds[commandIndex].opcode != ScriptUnifiedOpCode::StageVfxEvent) ++commandIndex;
        if (commandIndex == m_presentationCmds.Size()) {
            return MakeRuntimeError(ErrorCode::InvalidState, "missing VFX event command", 15u);
        }
        auto& cmd = m_presentationCmds[commandIndex++];
        cmd.f0 = point.x;
        cmd.f1 = point.y;
    }
    return {};
}

uint64_t ScriptWorldContextAdapter::ScriptTypeGuid() const noexcept {
    return m_bound && m_owner && m_owner->scriptHost ? m_owner->scriptHost->BoundTypeGuid() : 0u;
}
Result<int64_t> ScriptWorldContextAdapter::ReadFieldI64(uint64_t typeGuid, uint64_t fieldId,
                                                        int64_t fallbackValue) noexcept {
    Error err{};
    if (!EnsureBound(err)) {
        return err;
    }
    if (typeGuid == 0u || typeGuid != ScriptTypeGuid() || fieldId == 0u) {
        return Latch(MakeRuntimeError(ErrorCode::IncompatibleContent, "invalid typeGuid or fieldId", 16u));
    }
    if (const ScriptFieldKV* kv = FindScriptFieldConst(*m_meta, fieldId)) {
        return Result<int64_t>::Success(kv->value);
    }
    return Result<int64_t>::Success(fallbackValue);
}

Result<double> ScriptWorldContextAdapter::ReadFieldF64(uint64_t typeGuid, uint64_t fieldId,
                                                       double fallbackValue) noexcept {
    Result<int64_t> raw = ReadFieldI64(typeGuid, fieldId, 0);
    if (raw.IsErr()) {
        return raw.GetError();
    }
    if (FindScriptFieldConst(*m_meta, fieldId) == nullptr) {
        return Result<double>::Success(fallbackValue);
    }
    double d = 0.0;
    memcpy(&d, &raw.Value(), sizeof(d));
    return Result<double>::Success(d);
}

Result<bool> ScriptWorldContextAdapter::ReadFieldBool(uint64_t typeGuid, uint64_t fieldId,
                                                      bool fallbackValue) noexcept {
    Result<int64_t> raw = ReadFieldI64(typeGuid, fieldId, fallbackValue ? 1 : 0);
    if (raw.IsErr()) {
        return raw.GetError();
    }
    return Result<bool>::Success(raw.Value() != 0);
}

Result<void> ScriptWorldContextAdapter::WriteFieldI64(uint64_t typeGuid, uint64_t fieldId, int64_t value) noexcept {
    Error err{};
    if (!EnsureBound(err)) {
        return err;
    }
    if (typeGuid == 0u || typeGuid != ScriptTypeGuid() || fieldId == 0u) {
        return Latch(MakeRuntimeError(ErrorCode::IncompatibleContent, "invalid typeGuid or fieldId", 17u));
    }
    if (m_pausedUi) {
        return Latch(MakeRuntimeError(ErrorCode::InvalidState, "paused UI cannot change simulation state", 23u));
    }
    if (!UpsertScriptField(*m_meta, fieldId, value)) {
        return Latch(MakeRuntimeError(ErrorCode::OutOfCapacity, "script field capacity exceeded", 17u));
    }
    return Result<void>::Success();
}

Result<void> ScriptWorldContextAdapter::WriteFieldF64(uint64_t typeGuid, uint64_t fieldId, double value) noexcept {
    if (!isfinite(value)) {
        return Latch(MakeRuntimeError(ErrorCode::InvalidArgument, "non-finite f64 field value", 17u));
    }
    int64_t raw = 0;
    memcpy(&raw, &value, sizeof(raw));
    return WriteFieldI64(typeGuid, fieldId, raw);
}

Result<void> ScriptWorldContextAdapter::WriteFieldBool(uint64_t typeGuid, uint64_t fieldId, bool value) noexcept {
    return WriteFieldI64(typeGuid, fieldId, value ? 1 : 0);
}

Result<void> ScriptWorldContextAdapter::StageUiBindInt32(StringView modelName, StringView fieldName,
                                                         int32_t value) noexcept {
    Error err{};
    if (!EnsureBound(err)) {
        return err;
    }
    StagedUiOp op{};
    op.kind = StagedUiOpKind::BindInt32;
    op.i32Val = value;
    err = QueueUiBinding(m_uiOps, op, modelName, fieldName);
    if (!err.IsOk()) return Latch(err);
    return Result<void>::Success();
}

Result<void> ScriptWorldContextAdapter::StageUiBindFloat32(StringView modelName, StringView fieldName,
                                                           float value) noexcept {
    Error err{};
    if (!EnsureBound(err)) {
        return err;
    }
    if (!isfinite(value)) {
        return Latch(MakeRuntimeError(ErrorCode::InvalidArgument, "invalid UI float bind", 18u));
    }
    StagedUiOp op{};
    op.kind = StagedUiOpKind::BindFloat32;
    op.f32Val = value;
    err = QueueUiBinding(m_uiOps, op, modelName, fieldName);
    if (!err.IsOk()) return Latch(err);
    return Result<void>::Success();
}

Result<void> ScriptWorldContextAdapter::StageUiBindBool(StringView modelName, StringView fieldName,
                                                        bool value) noexcept {
    Error err{};
    if (!EnsureBound(err)) {
        return err;
    }
    StagedUiOp op{};
    op.kind = StagedUiOpKind::BindBool;
    op.boolVal = value;
    err = QueueUiBinding(m_uiOps, op, modelName, fieldName);
    if (!err.IsOk()) return Latch(err);
    return Result<void>::Success();
}

Result<void> ScriptWorldContextAdapter::StageUiBindText(StringView modelName, StringView fieldName,
                                                        StringView utf8Text) noexcept {
    Error err{};
    if (!EnsureBound(err)) {
        return err;
    }
    StagedUiOp op{};
    op.kind = StagedUiOpKind::BindText;
    err = QueueUiBinding(m_uiOps, op, modelName, fieldName, utf8Text);
    if (!err.IsOk()) return Latch(err);
    return Result<void>::Success();
}

Result<void> ScriptWorldContextAdapter::StageUiWindowCommand(const ScriptUiWindowCommand& request) noexcept {
    Error err{};
    if (!EnsureBound(err)) {
        return err;
    }
    if (m_uiOps.Size() >= kMaxStagedUiOps) {
        return Latch(MakeRuntimeError(ErrorCode::OutOfCapacity, "staged UI op queue full", 19u));
    }
    StagedUiOp op{};
    switch (request.kind) {
        case ScriptUiWindowCommandKind::Push: op.kind = StagedUiOpKind::PushWindow; break;
        case ScriptUiWindowCommandKind::Pop: op.kind = StagedUiOpKind::PopWindow; break;
        case ScriptUiWindowCommandKind::Close: op.kind = StagedUiOpKind::CloseWindow; break;
        case ScriptUiWindowCommandKind::PopTo: op.kind = StagedUiOpKind::PopToWindow; break;
        default: return Latch(MakeRuntimeError(ErrorCode::InvalidArgument, "invalid UI command", 19u));
    }
    if ((op.kind != StagedUiOpKind::PopWindow && request.windowId.IsEmpty()) ||
        (op.kind == StagedUiOpKind::PushWindow && request.rmlAssetOrContent.IsEmpty()) ||
        request.windowId.Size() >= sizeof(op.modelOrWinId) || request.rmlAssetOrContent.Size() >= sizeof(op.fieldOrRml) ||
        request.styleAssetOrContent.Size() >= sizeof(op.textOrStyle) ||
        request.defaultFocusElementId.Size() >= sizeof(op.focusId) ||
        request.backdropElementId.Size() >= sizeof(op.backdropId)) {
        return Latch(MakeRuntimeError(ErrorCode::InvalidArgument, "invalid UI window arguments", 19u));
    }
    op.layerMode = request.layerMode;
    op.handleBack = request.handleBackAction;
    op.closeOnBackdrop = request.closeOnBackdropClick;
    op.inlineRml = request.isInlineRml;
    op.inlineStyle = request.isInlineStyle;
    CopyUtf8(op.modelOrWinId, sizeof(op.modelOrWinId), request.windowId);
    CopyUtf8(op.fieldOrRml, sizeof(op.fieldOrRml), request.rmlAssetOrContent);
    CopyUtf8(op.textOrStyle, sizeof(op.textOrStyle), request.styleAssetOrContent);
    CopyUtf8(op.focusId, sizeof(op.focusId), request.defaultFocusElementId);
    CopyUtf8(op.backdropId, sizeof(op.backdropId), request.backdropElementId);
    if (!m_uiOps.TryPushBack(op)) {
        return Latch(MakeRuntimeError(ErrorCode::OutOfMemory, "staged UI operation OOM", 19u));
    }
    return Result<void>::Success();
}

Result<void> ScriptWorldContextAdapter::StageLocaleSwitch(StringView localeTag) noexcept {
    Error err{};
    if (!EnsureBound(err)) {
        return err;
    }
    if (localeTag.IsEmpty() || localeTag.Size() >= 32u) {
        return Latch(MakeRuntimeError(ErrorCode::InvalidArgument, "invalid localeTag", 20u));
    }
    if (m_uiOps.Size() >= kMaxStagedUiOps) {
        return Latch(MakeRuntimeError(ErrorCode::OutOfCapacity, "staged UI op queue full", 20u));
    }
    StagedUiOp op{};
    op.kind = StagedUiOpKind::LocaleSwitch;
    CopyUtf8(op.modelOrWinId, sizeof(op.modelOrWinId), localeTag);
    if (!m_uiOps.TryPushBack(op)) {
        return Latch(MakeRuntimeError(ErrorCode::OutOfMemory, "staged locale switch OOM", 20u));
    }
    return Result<void>::Success();
}

StringView ScriptWorldContextAdapter::ActiveLocaleTag() const noexcept {
    return (m_bound && m_meta != nullptr) ? StringView(m_meta->activeLocale) : StringView();
}

StringView ScriptWorldContextAdapter::ResolveLocalizedText(StringView localeKey) const noexcept {
    if (!m_bound || !m_owner || !m_owner->loc || localeKey.IsEmpty()) {
        return {};
    }
    return m_owner->loc->Get(i18n::LocKey{localeKey});
}

Result<void> ScriptWorldContextAdapter::RequestLevelSwitch(uint32_t levelId, StringView sceneName) noexcept {
    Error err{};
    if (!EnsureBound(err)) {
        return err;
    }
    if (levelId == 0u || sceneName.IsEmpty() || sceneName.Size() >= sizeof(m_reqSceneName) ||
        sceneName.ContainsEmbeddedNul() || !sceneName.CheckUtf8().IsValid()) {
        return Latch(MakeRuntimeError(ErrorCode::InvalidArgument, "invalid RequestLevelSwitch args", 22u));
    }
    if (m_phase == ScriptCallPhase::ResetCandidate || HasPendingLifecycleRequest()) {
        return Latch(MakeRuntimeError(ErrorCode::InvalidState, "conflicting lifecycle request", 22u));
    }
    if ((!m_presentationCmds.IsEmpty() || !m_vfxEvents.IsEmpty()) &&
        !IsDeferredSwitch(m_owner, m_phase, m_pausedUi)) {
        return Latch(MakeRuntimeError(ErrorCode::InvalidState, "level switch conflicts with presentation", 22u));
    }
    m_hasLevelSwitch = true;
    m_reqLevelId = levelId;
    CopyUtf8(m_reqSceneName, sizeof(m_reqSceneName), sceneName);
    return Result<void>::Success();
}

Result<void> ScriptWorldContextAdapter::RequestRestart() noexcept {
    Error err{};
    if (!EnsureBound(err)) {
        return err;
    }
    if (m_phase == ScriptCallPhase::ResetCandidate || HasPendingLifecycleRequest()) {
        return Latch(MakeRuntimeError(ErrorCode::InvalidState, "conflicting lifecycle request", 22u));
    }
    if (!m_presentationCmds.IsEmpty() || !m_vfxEvents.IsEmpty()) {
        return Latch(MakeRuntimeError(ErrorCode::InvalidState, "restart conflicts with presentation", 22u));
    }
    m_hasRestart = true;
    return Result<void>::Success();
}

Result<void> ScriptWorldContextAdapter::RequestSetPaused(bool paused) noexcept {
    Error err{};
    if (!EnsureBound(err)) {
        return err;
    }
    if (m_phase == ScriptCallPhase::ResetCandidate || HasPendingLifecycleRequest()) {
        return Latch(MakeRuntimeError(ErrorCode::InvalidState, "conflicting lifecycle request", 22u));
    }
    m_hasPauseReq = true;
    m_reqPaused = paused;
    return Result<void>::Success();
}

bool ScriptWorldContextAdapter::HasPendingLifecycleRequest() const noexcept {
    return m_hasLevelSwitch || m_hasRestart || m_hasPauseReq;
}

Result<uint32_t> ScriptWorldContextAdapter::StagePresentationCommand(const ScriptPresentationCmd& cmd) noexcept {
    Error err{};
    if (!EnsureBound(err)) {
        return Result<uint32_t>::Failure(err);
    }
    using namespace nova::presentation::contract;
    if (m_pausedUi || m_hasRestart ||
        (m_hasLevelSwitch && !IsDeferredSwitch(m_owner, m_phase, m_pausedUi))) {
        const Error phaseError = MakeRuntimeError(ErrorCode::InvalidState,
            "cannot publish fixed-step presentation while paused or replacing the world", 51u);
        (void)Latch(phaseError);
        return Result<uint32_t>::Failure(phaseError);
    }
    const uint32_t nextOrdinal = m_presentationBudget.totalOps + 1u;
    const FirstError valErr = ValidatePresentationCommand(cmd, nextOrdinal, m_presentationBudget.createdLocalRefs);
    if (valErr.HasError()) {
        m_presentationBudget.LatchExternalError(valErr);
        const Error rtErr = MakeRuntimeError(ContractErrorToErrorCode(valErr.code),
                                             "presentation command semantic validation failed", valErr.opIndex);
        (void)Latch(rtErr);
        return Result<uint32_t>::Failure(rtErr);
    }
    uint32_t createdLocalRef = 0u;
    if (!m_presentationBudget.TryAcceptOp(cmd.opcode, kScriptPresentationCmdWireBytes, ErrorStage::FixedStepPreflight,
                                          &createdLocalRef)) {
        const FirstError fe = m_presentationBudget.errorLatch.First();
        const Error rtErr = MakeRuntimeError(ContractErrorToErrorCode(fe.code),
                                             "presentation command budget exceeded", fe.opIndex);
        (void)Latch(rtErr);
        return Result<uint32_t>::Failure(rtErr);
    }
    if (m_presentationCmds.Size() >= m_presentationCmds.Capacity()) {
        const size_t nextCap = m_presentationCmds.Capacity() == 0u ? 64u : m_presentationCmds.Capacity() * 2u;
        if (!m_presentationCmds.Reserve(nextCap)) {
            const FirstError oomFe =
                FirstError::Make(ContractError::OutOfMemory, ErrorStage::FixedStepPreflight, nextOrdinal);
            m_presentationBudget.LatchExternalError(oomFe);
            const Error rtErr = MakeRuntimeError(ErrorCode::OutOfMemory, "presentation command queue OOM", nextOrdinal);
            (void)Latch(rtErr);
            return Result<uint32_t>::Failure(rtErr);
        }
    }
    if (!m_presentationCmds.TryPushBack(cmd)) {
        const FirstError oomFe = FirstError::Make(ContractError::OutOfMemory, ErrorStage::FixedStepPreflight,
                                                  nextOrdinal);
        m_presentationBudget.LatchExternalError(oomFe);
        const Error rtErr = MakeRuntimeError(ErrorCode::OutOfMemory, "presentation command queue OOM", nextOrdinal);
        (void)Latch(rtErr);
        return Result<uint32_t>::Failure(rtErr);
    }
    return Result<uint32_t>::Success(createdLocalRef);
}

uint32_t ScriptWorldContextAdapter::ActivePresentationReceiptCount() const noexcept {
    if (m_phase == ScriptCallPhase::ResetCandidate || !m_owner || !m_owner->livePresentation.bundle) {
        return 0u;
    }
    const auto& b = *m_owner->livePresentation.bundle;
    const uint64_t expectedWorld = m_owner->activeWorldKey != 0u ? m_owner->activeWorldKey : 1u;
    uint32_t count = 0u;
    for (size_t i = 0u; i < b.receiptActive.Size(); ++i) {
        if (b.receiptActive[i] && !(m_pendingReceiptAcks & (UINT64_C(1) << i)) &&
            b.receipts[i].session == m_owner->runtimeSessionId &&
            b.receipts[i].world.raw == expectedWorld) {
            ++count;
        }
    }
    return count;
}

bool ScriptWorldContextAdapter::ReadActivePresentationReceiptAt(uint32_t index,
                                                                PresentationReceiptSummary& out) const noexcept {
    out = PresentationReceiptSummary{};
    if (m_phase == ScriptCallPhase::ResetCandidate || !m_owner || !m_owner->livePresentation.bundle) {
        return false;
    }
    const auto& b = *m_owner->livePresentation.bundle;
    const uint64_t expectedWorld = m_owner->activeWorldKey != 0u ? m_owner->activeWorldKey : 1u;
    uint32_t matchingSlots[LivePresentationBundle::kMaxReceiptEntries]{};
    uint32_t count = 0u;
    for (size_t i = 0u; i < b.receiptActive.Size() && count < LivePresentationBundle::kMaxReceiptEntries; ++i) {
        if (b.receiptActive[i] && !(m_pendingReceiptAcks & (UINT64_C(1) << i)) &&
            b.receipts[i].session == m_owner->runtimeSessionId &&
            b.receipts[i].world.raw == expectedWorld) {
            matchingSlots[count++] = static_cast<uint32_t>(i);
        }
    }
    if (index >= count) {
        return false;
    }
    // Sort matching indices by requestId ascending on stack (zero heap allocs, zero STL).
    for (uint32_t i = 1u; i < count; ++i) {
        const uint32_t slotIdx = matchingSlots[i];
        const uint64_t keyReq = b.receipts[slotIdx].requestId;
        uint32_t j = i;
        while (j > 0u && b.receipts[matchingSlots[j - 1u]].requestId > keyReq) {
            matchingSlots[j] = matchingSlots[j - 1u];
            --j;
        }
        matchingSlots[j] = slotIdx;
    }
    const auto& rcpt = b.receipts[matchingSlots[index]];
    out.requestId = rcpt.requestId;
    out.status = static_cast<int32_t>(rcpt.status);
    out.errorCode = static_cast<uint32_t>(rcpt.errorCode);
    out.resultHandle = rcpt.resultHandle.IsValid() ? static_cast<uint64_t>(rcpt.resultHandle.slot) : 0u;
    out.playGeneration = rcpt.resultHandle.IsValid() ? rcpt.resultHandle.playGeneration : 0u;
    out.opOrdinal = rcpt.opOrdinal;
    return true;
}

Result<nova::presentation::contract::CommandReceipt> ScriptWorldContextAdapter::QueryPresentationReceipt(
    uint64_t requestId) const noexcept {
    if (m_phase == ScriptCallPhase::ResetCandidate || !m_owner || !m_owner->livePresentation.bundle || requestId == 0u) {
        return Result<nova::presentation::contract::CommandReceipt>::Failure(
            MakeRuntimeError(ErrorCode::NotFound, "presentation receipt not found", 51u));
    }
    const auto& b = *m_owner->livePresentation.bundle;
    const uint64_t expectedWorld = m_owner->activeWorldKey != 0u ? m_owner->activeWorldKey : 1u;
    for (size_t i = 0u; i < b.receiptActive.Size(); ++i) {
        if (b.receiptActive[i] && !(m_pendingReceiptAcks & (UINT64_C(1) << i)) &&
            b.receipts[i].requestId == requestId &&
            b.receipts[i].session == m_owner->runtimeSessionId &&
            b.receipts[i].world.raw == expectedWorld) {
            return Result<nova::presentation::contract::CommandReceipt>::Success(b.receipts[i]);
        }
    }
    return Result<nova::presentation::contract::CommandReceipt>::Failure(
        MakeRuntimeError(ErrorCode::NotFound, "presentation receipt not found", 51u));
}

Result<void> ScriptWorldContextAdapter::AcknowledgePresentationReceipt(uint64_t requestId) noexcept {
    Error err{};
    if (!EnsureBound(err)) {
        return Result<void>::Failure(err);
    }
    if (m_phase == ScriptCallPhase::ResetCandidate || !m_owner || !m_owner->livePresentation.bundle || requestId == 0u) {
        return Result<void>::Failure(MakeRuntimeError(ErrorCode::NotFound, "presentation receipt not found", 52u));
    }
    auto& b = *m_owner->livePresentation.bundle;
    const uint64_t expectedWorld = m_owner->activeWorldKey != 0u ? m_owner->activeWorldKey : 1u;
    for (size_t i = 0u; i < b.receiptActive.Size(); ++i) {
        if (b.receiptActive[i] && !(m_pendingReceiptAcks & (UINT64_C(1) << i)) &&
            b.receipts[i].requestId == requestId &&
            b.receipts[i].session == m_owner->runtimeSessionId &&
            b.receipts[i].world.raw == expectedWorld) {
            // Hide within this call. Only a successful transaction frees the slot.
            m_pendingReceiptAcks |= UINT64_C(1) << i;
            return Result<void>::Success();
        }
    }
    return Result<void>::Failure(MakeRuntimeError(ErrorCode::NotFound, "presentation receipt not found", 52u));
}

void ScriptWorldContextAdapter::CommitPresentationAcks(Runtime2DAppImpl& owner) noexcept {
    static_assert(LivePresentationBundle::kMaxReceiptEntries <= 64u);
    const uint64_t pending = m_pendingReceiptAcks;
    m_pendingReceiptAcks = 0u;
    if (!pending || !owner.livePresentation.bundle) return;
    auto& b = *owner.livePresentation.bundle;
    for (size_t i = 0u; i < b.receiptActive.Size(); ++i) {
        if ((pending & (UINT64_C(1) << i)) && b.receiptActive[i] &&
            b.receipts[i].session == owner.runtimeSessionId && b.receipts[i].world.raw == owner.activeWorldKey) {
            b.receiptActive[i] = false;
            b.receipts[i] = {};
        }
    }
}

nova::presentation::contract::FirstError ScriptWorldContextAdapter::FirstErrorRecord() const noexcept {
    if (m_presentationBudget.errorLatch.HasError()) {
        return m_presentationBudget.errorLatch.First();
    }
    if (m_latch.hasError) {
        return nova::presentation::contract::FirstError::Make(
            ErrorCodeToContractError(m_latch.firstError.code),
            nova::presentation::contract::ErrorStage::FixedStepPreflight, m_latch.opIndex);
    }
    return nova::presentation::contract::FirstError{};
}

void ScriptWorldContextAdapter::LatchFirstError(const nova::presentation::contract::FirstError& err) noexcept {
    if (err.HasError()) {
        m_presentationBudget.LatchExternalError(err);
        (void)Latch(MakeRuntimeError(ContractErrorToErrorCode(err.code), "presentation command rejected", err.opIndex));
    }
}

uint64_t ScriptWorldContextAdapter::ActiveProgramGeneration() const noexcept {
    return m_meta != nullptr ? static_cast<uint64_t>(m_meta->scriptVersion) : 0u;
}

Result<void> ScriptWorldContextAdapter::ValidateTicketGeneration(
    const nova::presentation::contract::AsyncTicket& ticket) const noexcept {
    return IScriptWorldContext::ValidateTicketGeneration(ticket);
}

void RegisterGameplayCameraHost(Runtime2DAppImpl* owner) noexcept {
    (void)EnsureGameplaySlot(owner);
}

void UnregisterGameplayCameraHost(Runtime2DAppImpl* owner) noexcept {
    if (owner == nullptr) {
        return;
    }
#if NOVA_RUNTIME2D_GAMEPLAY_LOCK
    std::lock_guard<std::mutex> guard(g_gameplayCameraMutex);
#endif
    for (size_t i = 0u; i < kMaxGameplayCameraHosts; ++i) {
        if (g_gameplayCameraSlots[i].owner == owner) {
            g_gameplayCameraSlots[i].ResetAll();
        }
    }
}

void ClearStagedGameplayCameraOps(Runtime2DAppImpl* owner) noexcept {
    if (GameplayCameraSlot* slot = FindGameplaySlot(owner)) {
        slot->stagedCount = 0u;
        slot->stagedFeelCount = 0u;
        slot->stagedSpineMixRuleCount = 0u;
        slot->stagedSpineEventVfxRuleCount = 0u;
        slot->hasStepCameraRequest = false;
        slot->stepCameraReq = ScriptCameraRequest{};
    }
}

bool HasStagedGameplayCameraOps(const Runtime2DAppImpl* owner) noexcept {
    if (const GameplayCameraSlot* slot = FindGameplaySlot(owner)) {
        return slot->stagedCount > 0u || slot->stagedFeelCount > 0u || slot->stagedSpineMixRuleCount > 0u ||
               slot->stagedSpineEventVfxRuleCount > 0u;
    }
    return false;
}

void CaptureGameplayCameraBackup(Runtime2DAppImpl* owner) noexcept {
    if (GameplayCameraSlot* slot = EnsureGameplaySlot(owner)) {
        slot->backup = slot->committed;
        slot->hasBackup = true;
    }
}

void RestoreGameplayCameraBackup(Runtime2DAppImpl* owner) noexcept {
    if (GameplayCameraSlot* slot = FindGameplaySlot(owner)) {
        if (slot->hasBackup) {
            slot->committed = slot->backup;
            slot->hasBackup = false;
        }
        slot->stagedCount = 0u;
        slot->stagedFeelCount = 0u;
        slot->stagedSpineMixRuleCount = 0u;
        slot->stagedSpineEventVfxRuleCount = 0u;
        slot->hasStepCameraRequest = false;
        slot->stepCameraReq = ScriptCameraRequest{};
    }
}

Result<void> ApplyStagedGameplayCameraStep(Runtime2DAppImpl& owner, WorldMetaState& targetMeta, float dt) noexcept {
    GameplayCameraSlot* slot = EnsureGameplaySlot(&owner);
    if (slot == nullptr) {
        return Result<void>::Failure(MakeRuntimeError(ErrorCode::OutOfCapacity, "gameplay camera host table full", 56u));
    }

    GameplayCameraFeelState next = slot->committed;
    const SceneWorld* scene = owner.ActiveSceneWorld();
    const Result<void> replayed =
        ReplayStagedCameraFeelOps(owner.camera, targetMeta, scene, next, slot->stagedOps.Data(), slot->stagedCount);
    if (replayed.IsErr()) {
        return replayed;
    }

    const float targetZoom = targetMeta.cameraZoom > 0.0f ? targetMeta.cameraZoom : 1.0f;
    const float targetRot = targetMeta.cameraRotation;
    const bool hasCamReq = slot->hasStepCameraRequest;
    const ScriptCameraRequest camReq = slot->stepCameraReq;

    if (next.followEnabled) {
        if (hasCamReq && camReq.setPosition) {
            if (camReq.snapImmediate) {
                const Result<void> tp = owner.camera.TeleportCamera(kPrimaryViewportId, Vec2(camReq.x, camReq.y));
                if (tp.IsErr()) {
                    return tp;
                }
                next.hasFollowTargetPos = true;
                next.followTargetPos = Vec2(camReq.x, camReq.y);
                next.followTargetVel = Vec2{};
            } else if (!next.followTargetUuid.IsValid()) {
                next.hasFollowTargetPos = true;
                next.followTargetPos = Vec2(camReq.x, camReq.y);
                next.followTargetVel = Vec2{};
            }
        }

        if (next.followTargetUuid.IsValid()) {
            Vec2 ePos{};
            Vec2 eVel{};
            if (TrySampleEntityFollowTarget(scene, next.followTargetUuid, ePos, eVel)) {
                const Result<void> st = owner.camera.SetFollowTarget(kPrimaryViewportId, ePos, eVel);
                if (st.IsErr()) {
                    return st;
                }
                next.hasFollowTargetPos = true;
                next.followTargetPos = ePos;
                next.followTargetVel = eVel;
            }
        } else if (next.hasFollowTargetPos) {
            const Result<void> st =
                owner.camera.SetFollowTarget(kPrimaryViewportId, next.followTargetPos, next.followTargetVel);
            if (st.IsErr()) {
                return st;
            }
        }

        const camera::Camera2DSnapshot* curSnap = owner.camera.TryPeekPublishedSnapshot(kPrimaryViewportId);
        if (curSnap == nullptr || curSnap->fixedState.zoom != targetZoom ||
            curSnap->fixedState.rotation != targetRot || curSnap->fixedState.clampToBounds != next.boundsEnabled ||
            curSnap->fixedState.pixelSnap != next.pixelSnapEnabled ||
            curSnap->fixedState.pixelsPerUnit != next.pixelsPerUnit) {
            camera::Camera2DState syncState = curSnap != nullptr ? curSnap->fixedState : camera::Camera2DState{};
            syncState.zoom = targetZoom;
            syncState.rotation = targetRot;
            syncState.clampToBounds = next.boundsEnabled;
            syncState.worldBounds = next.worldBounds;
            syncState.pixelSnap = next.pixelSnapEnabled;
            syncState.pixelsPerUnit = next.pixelsPerUnit;
            const Result<void> sr = owner.camera.SetCameraState(kPrimaryViewportId, syncState);
            if (sr.IsErr()) {
                return sr;
            }
        }

        const Result<void> stepped = owner.camera.StepControllerFixedTick(kPrimaryViewportId, dt);
        if (stepped.IsErr()) {
            return stepped;
        }
        if (const camera::Camera2DSnapshot* postSnap = owner.camera.TryPeekPublishedSnapshot(kPrimaryViewportId)) {
            targetMeta.cameraX = postSnap->fixedState.position.x;
            targetMeta.cameraY = postSnap->fixedState.position.y;
        }
    } else {
        camera::Camera2DState nextCam{};
        nextCam.position = Vec2(targetMeta.cameraX, targetMeta.cameraY);
        nextCam.zoom = targetZoom;
        nextCam.rotation = targetRot;
        nextCam.clampToBounds = next.boundsEnabled;
        nextCam.worldBounds = next.worldBounds;
        nextCam.pixelSnap = next.pixelSnapEnabled;
        nextCam.pixelsPerUnit = next.pixelsPerUnit;
        if (hasCamReq && camReq.snapImmediate) {
            const Result<void> sw = owner.camera.SwitchCamera(kPrimaryViewportId, nextCam);
            if (sw.IsErr()) {
                return sw;
            }
        }
        const Result<void> stepped = owner.camera.StepFixedTick(kPrimaryViewportId, nextCam);
        if (stepped.IsErr()) {
            return stepped;
        }
    }

    slot->committed = next;
    slot->stagedCount = 0u;
    slot->hasStepCameraRequest = false;
    slot->stepCameraReq = ScriptCameraRequest{};
    return Result<void>::Success();
}

void CommitStagedWave12FeelOps(Runtime2DAppImpl& owner) noexcept {
    GameplayCameraSlot* slot = FindGameplaySlot(&owner);
    if (slot == nullptr) {
        return;
    }
    for (uint32_t fi = 0u; fi < slot->stagedFeelCount; ++fi) {
        const StagedWave12FeelOp& fop = slot->stagedFeelOps[fi];
        if (fop.kind == StagedWave12FeelOpKind::TriggerHitstop) {
            if (owner.kernel) {
                (void)owner.kernel->TriggerHitstop(static_cast<double>(fop.valueA));
            }
        } else if (fop.kind == StagedWave12FeelOpKind::SetTimeScale) {
            if (owner.kernel) {
                (void)owner.kernel->SetTimeScale(static_cast<double>(fop.valueA));
            }
        } else if (fop.kind == StagedWave12FeelOpKind::TriggerHapticsPulse) {
            // Forwards directly into the live PalHapticsController shared with Runtime2DApp::TriggerGamepadHaptics.
            CommitRuntimeWave12HapticsPulse(owner, fop.padIndex, fop.valueA, fop.valueB, fop.durationMs);
        }
    }
    slot->stagedFeelCount = 0u;

#if defined(NOVA_ENABLE_SPINE) && NOVA_ENABLE_SPINE
    if ((slot->stagedSpineMixRuleCount > 0u || slot->stagedSpineEventVfxRuleCount > 0u) &&
        owner.livePresentation.bundle && owner.livePresentation.bundle->activeProfileConfig.enableSpine &&
        owner.livePresentation.bundle->spineActors && owner.livePresentation.bundle->presentationScene &&
        owner.livePresentation.bundle->presentationScene->World() == owner.activeWorldKey) {
        auto& b = *owner.livePresentation.bundle;
        for (uint32_t mi = 0u; mi < slot->stagedSpineMixRuleCount; ++mi) {
            const ScriptSpineMixRuleCmd& mcmd = slot->stagedSpineMixRules[mi];
            EntityRef ent{};
            if (mcmd.actorUuid.IsValid()) {
                ent = b.presentationScene->ResolveUuid(EntityUUID{mcmd.actorUuid.high, mcmd.actorUuid.low});
            } else if (const auto* bound = b.FindBatchEntity(mcmd.targetLocalRef)) {
                ent = bound->entity;
            }
            if (!b.presentationScene->IsAlive(ent) || !b.spineActors->HasLiveActor(*b.presentationScene, ent)) {
                continue;
            }
            if (mcmd.fromAnimKey == 0u && mcmd.toAnimKey == 0u) {
                (void)b.spineActors->SetDefaultMixDuration(*b.presentationScene, ent, mcmd.durationSec);
            } else {
                (void)b.spineActors->SetMixDurationByKey(*b.presentationScene, ent, mcmd.fromAnimKey, mcmd.toAnimKey,
                                                         mcmd.durationSec);
            }
        }
        for (uint32_t vi = 0u; vi < slot->stagedSpineEventVfxRuleCount; ++vi) {
            const ScriptSpineEventVfxRuleCmd& vcmd = slot->stagedSpineEventVfxRules[vi];
            uint64_t targetVfxInstId = 0u;
            for (const auto& fx : b.liveVfxSlots.AsSpan()) {
                if (fx.active && fx.assetGuid == vcmd.vfxAssetGuid) {
                    targetVfxInstId = fx.instanceId;
                    break;
                }
            }
            if (targetVfxInstId != 0u) {
                char keyBuf[24]{};
                snprintf(keyBuf, sizeof(keyBuf), "#%u", vcmd.eventKey);
                (void)b.spineEventVfxTriggers.SetRule(StringView(keyBuf), targetVfxInstId, vcmd.burstCount,
                                                      vcmd.tintRgba, 0u, vcmd.tintRgba != 0xFFFFFFFFu);
            }
        }
    }
#endif
    slot->stagedSpineMixRuleCount = 0u;
    slot->stagedSpineEventVfxRuleCount = 0u;
}

Result<void> ApplyGameplayCameraForWorldTransition(Runtime2DAppImpl& owner, camera::Camera2DSystem& targetCamera,
                                                   WorldMetaState& targetMeta, const SceneWorld* targetScene,
                                                   bool runScriptReset) noexcept {
    GameplayCameraSlot* slot = EnsureGameplaySlot(&owner);
    if (slot == nullptr) {
        return Result<void>::Failure(MakeRuntimeError(ErrorCode::OutOfCapacity, "gameplay camera host table full", 56u));
    }

    targetCamera = owner.camera;
    Result<void> r =
        targetCamera.ConfigureController(kPrimaryViewportId, camera::Follow2DConfig{}, camera::Shake2DConfig{});
    if (r.IsOk()) {
        r = targetCamera.ResetShake(kPrimaryViewportId, 1u);
    }
    if (r.IsErr()) {
        return r;
    }

    camera::Camera2DState nextCamState{};
    nextCamState.position = Vec2(targetMeta.cameraX, targetMeta.cameraY);
    nextCamState.zoom = targetMeta.cameraZoom > 0.0f ? targetMeta.cameraZoom : 1.0f;
    nextCamState.rotation = targetMeta.cameraRotation;
    nextCamState.clampToBounds = false;
    nextCamState.pixelSnap = false;
    nextCamState.pixelsPerUnit = 0.0f;
    r = targetCamera.SetCameraState(kPrimaryViewportId, nextCamState);
    if (r.IsOk()) {
        r = targetCamera.TeleportCamera(kPrimaryViewportId, nextCamState.position);
    }
    if (r.IsErr()) {
        return r;
    }

    GameplayCameraFeelState cand{};
    if (runScriptReset && slot->stagedCount > 0u) {
        r = ReplayStagedCameraFeelOps(targetCamera, targetMeta, targetScene, cand, slot->stagedOps.Data(),
                                      slot->stagedCount);
        if (r.IsErr()) {
            return r;
        }
        if (cand.followEnabled) {
            if (cand.followTargetUuid.IsValid()) {
                Vec2 ePos{};
                Vec2 eVel{};
                if (TrySampleEntityFollowTarget(targetScene, cand.followTargetUuid, ePos, eVel)) {
                    r = targetCamera.SetFollowTarget(kPrimaryViewportId, ePos, eVel);
                    if (r.IsErr()) {
                        return r;
                    }
                    cand.hasFollowTargetPos = true;
                    cand.followTargetPos = ePos;
                    cand.followTargetVel = eVel;
                }
            } else if (cand.hasFollowTargetPos) {
                r = targetCamera.SetFollowTarget(kPrimaryViewportId, cand.followTargetPos, cand.followTargetVel);
                if (r.IsErr()) {
                    return r;
                }
            }
        }
        // Publish snapshot with zero dt so any trauma/bounds/pixelSnap configured during ResetWorld
        // are immediately visible on the published snapshot with zero decay.
        if (targetCamera.TryPeekPublishedSnapshot(kPrimaryViewportId) != nullptr) {
            r = targetCamera.StepVisualFrame(kPrimaryViewportId, 1.0f, 0.0f);
            if (r.IsErr()) {
                return r;
            }
        }
    }

    slot->transitionCandidate = cand;
    slot->hasTransitionCandidate = true;
    slot->stagedCount = 0u;
    slot->stagedFeelCount = 0u;
    slot->stagedSpineMixRuleCount = 0u;
    slot->stagedSpineEventVfxRuleCount = 0u;
    slot->hasStepCameraRequest = false;
    slot->stepCameraReq = ScriptCameraRequest{};
    return Result<void>::Success();
}

void CommitGameplayCameraWorldTransition(Runtime2DAppImpl* owner) noexcept {
    if (owner != nullptr) {
        if (owner->kernel) {
            (void)owner->kernel->SetTimeScale(1.0);
        }
        CancelRuntimeWave12AllHaptics(*owner);
    }
    if (GameplayCameraSlot* slot = FindGameplaySlot(owner)) {
        if (slot->hasTransitionCandidate) {
            slot->committed = slot->transitionCandidate;
            slot->hasTransitionCandidate = false;
        } else {
            slot->committed = GameplayCameraFeelState{};
        }
        slot->hasBackup = false;
        slot->stagedCount = 0u;
        slot->stagedFeelCount = 0u;
        slot->stagedSpineMixRuleCount = 0u;
        slot->stagedSpineEventVfxRuleCount = 0u;
        slot->hasStepCameraRequest = false;
        slot->stepCameraReq = ScriptCameraRequest{};
    }
}

void AbortGameplayCameraWorldTransition(Runtime2DAppImpl* owner) noexcept {
    if (GameplayCameraSlot* slot = FindGameplaySlot(owner)) {
        slot->hasTransitionCandidate = false;
        slot->transitionCandidate = GameplayCameraFeelState{};
        slot->stagedCount = 0u;
        slot->stagedFeelCount = 0u;
        slot->stagedSpineMixRuleCount = 0u;
        slot->stagedSpineEventVfxRuleCount = 0u;
        slot->hasStepCameraRequest = false;
        slot->stepCameraReq = ScriptCameraRequest{};
    }
}

} // namespace internal

ScriptCameraSnapshot QueryScriptCameraSnapshot(const Runtime2DApp& app) noexcept {
    ScriptCameraSnapshot out{};
    if (!app.IsInitialized()) {
        return out;
    }
    const Renderer2D* rkey = app.Renderer();
    if (GameplayCameraSlot* slot = FindGameplaySlotByRenderer(rkey); slot != nullptr && slot->owner != nullptr) {
        FillScriptCameraSnapshot(slot->owner, slot, out);
        return out;
    }
    if (Runtime2DAppImpl* owner = internal::LookupScriptUiBridgeHostByRenderer(rkey)) {
        FillScriptCameraSnapshot(owner, FindGameplaySlot(owner), out);
    }
    return out;
}

ScriptUiStateFeedback QueryScriptUiStateFeedback(const Runtime2DApp& app) noexcept {
    ScriptUiStateFeedback out{};
    if (!app.IsInitialized()) {
        return out;
    }
    Runtime2DAppImpl* owner = internal::LookupScriptUiBridgeHostByRenderer(app.Renderer());
    if (owner == nullptr) {
        return out;
    }
    internal::PruneStaleScriptUiVirtualLists(owner);
    internal::QueryRuntimeUiStateFeedbackInternal(owner, owner->activeWorldKey, false, out);
    return out;
}

Result<ScriptUiVirtualListRangeFeedback> QueryScriptUiVirtualListRange(const Runtime2DApp& app,
                                                                       StringView listId) noexcept {
    if (listId.IsEmpty() || listId.Size() >= 64u) {
        return Result<ScriptUiVirtualListRangeFeedback>::Failure(
            internal::MakeRuntimeError(ErrorCode::InvalidArgument, "invalid virtual list id", 54u));
    }
    if (!app.IsInitialized()) {
        return Result<ScriptUiVirtualListRangeFeedback>::Failure(
            internal::MakeRuntimeError(ErrorCode::InvalidState, "Runtime2DApp not initialized", 54u));
    }
    Runtime2DAppImpl* owner = internal::LookupScriptUiBridgeHostByRenderer(app.Renderer());
    if (owner == nullptr) {
        return Result<ScriptUiVirtualListRangeFeedback>::Failure(
            internal::MakeRuntimeError(ErrorCode::NotFound, "virtual list not found", 54u));
    }
    internal::PruneStaleScriptUiVirtualLists(owner);
    ScriptUiVirtualListRangeFeedback out{};
    if (!internal::QueryRuntimeUiVirtualListRangeInternal(owner, owner->activeWorldKey, false, listId, out)) {
        return Result<ScriptUiVirtualListRangeFeedback>::Failure(
            internal::MakeRuntimeError(ErrorCode::NotFound, "virtual list not found", 54u));
    }
    return Result<ScriptUiVirtualListRangeFeedback>::Success(out);
}

} // namespace nova::runtime2d
