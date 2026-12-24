#include "runtime_app_internal.hpp"
#include "runtime_transform.hpp"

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
} // namespace internal

// Host calls read the candidate world and stage operations. Only the fixed step publishes them.
namespace {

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
    } else {
        ClearUiFeedbackQueries();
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
    ClearUiFeedbackQueries();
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
    const uint32_t cap = pool.Capacity();
    for (uint32_t slot = 0u; slot < cap; ++slot) {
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
    md.fixedDt = static_cast<float>(m_owner->fixedDt);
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
        snap.world = transform(node->worldMatrix);
    }
    if (const MetaComponent* mc = m_scene->GetMeta(h)) {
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

} // namespace internal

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
