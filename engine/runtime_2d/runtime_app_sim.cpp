#include "runtime_app_internal.hpp"

namespace nova::runtime2d {

using namespace internal;

namespace {

[[nodiscard]] Transform2D ComposeTransform2D(Vec2 pos, float rotRad, Vec2 scale) noexcept {
    const float c = cosf(rotRad);
    const float s = sinf(rotRad);
    Transform2D tr{};
    tr.m00 = c * scale.x;
    tr.m01 = -s * scale.y;
    tr.m10 = s * scale.x;
    tr.m11 = c * scale.y;
    tr.m02 = pos.x;
    tr.m12 = pos.y;
    return tr;
}

void DecomposeTransform(const Transform2D& tr, Vec2& outPos, float& outRot, Vec2& outScale) noexcept {
    outPos = Vec2(tr.m02, tr.m12);
    const float sx = sqrtf(tr.m00 * tr.m00 + tr.m10 * tr.m10);
    const float sy = sqrtf(tr.m01 * tr.m01 + tr.m11 * tr.m11);
    const float det = tr.m00 * tr.m11 - tr.m01 * tr.m10;
    outScale = Vec2(sx > 1e-6f ? sx : 1.0f, sy > 1e-6f ? (det < 0.0f ? -sy : sy) : 1.0f);
    outRot = sx > 1e-6f ? atan2f(tr.m10, tr.m00) : 0.0f;
}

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

vfx::EmitterDesc MakeDefaultTrailEmitter(rhi::TextureHandle trailTex, rhi::TextureHandle particleTex) noexcept {
    vfx::EmitterDesc d{};
    d.emitterId = 901u;
    d.simulation.maxParticles = 32u;
    d.simulation.localSpace = false;
    d.simulation.simMode = vfx::SimMode::CpuOnly;
    d.simulation.dimensionMode = 2u;
    d.simulation.seed = UINT64_C(0x55AA2468ACE01357);
    d.simulation.streamId = 17u;
    d.attributeMask = vfx::Attr_Position | vfx::Attr_Velocity | vfx::Attr_Color | vfx::Attr_Age | vfx::Attr_Lifetime |
                      vfx::Attr_Size | vfx::Attr_Rotation | vfx::Attr_SubUV;
    d.spawnRate = 96.0f;
    d.bursts[0] = vfx::BurstEntry{0.0f, 4u, 1u, 0.1f};
    d.burstCount = 1u;
    d.lifetimeMin = 0.25f;
    d.lifetimeMax = 0.45f;
    d.initShape.kind = vfx::InitShapeKind::Circle;
    d.initShape.radius = 6.0f;
    d.velocityMin = vfx::Vec3(-24.0f, -24.0f, 0.0f);
    d.velocityMax = vfx::Vec3(24.0f, 24.0f, 0.0f);
    d.radialSpeedMin = 4.0f;
    d.radialSpeedMax = 16.0f;
    d.initialSizeMin = Vec2(8.0f, 8.0f);
    d.initialSizeMax = Vec2(14.0f, 14.0f);
    d.initialColorRGBA = render::PackRGBA8(255u, 212u, 72u, 255u);
    d.defaultZDepth = 0.35f;
    d.gravity = vfx::Vec3(0.0f, 12.0f, 0.0f);
    d.drag = 0.12f;
    d.sizeOverLife.keys[0] = vfx::SizeKey{0.0f, Vec2(10.0f, 10.0f)};
    d.sizeOverLife.keys[1] = vfx::SizeKey{1.0f, Vec2(6.0f, 6.0f)};
    d.sizeOverLife.keyCount = 2u;
    d.colorOverLife.keys[0] = vfx::ColorKey{0.0f, render::PackRGBA8(255u, 236u, 96u, 255u)};
    d.colorOverLife.keys[1] = vfx::ColorKey{1.0f, render::PackRGBA8(64u, 180u, 255u, 200u)};
    d.colorOverLife.keyCount = 2u;
    d.subUv.columns = 2u;
    d.subUv.rows = 2u;
    d.subUv.frameCount = 4u;
    d.subUv.loop = true;

    d.ribbon.enabled = true;
    d.ribbon.maxPoints = 16u;
    d.ribbon.pointLifetime = 0.50f;
    d.ribbon.minVertexDistance = 2.0f;
    d.ribbon.widthStart = 14.0f;
    d.ribbon.widthEnd = 5.0f;
    d.ribbon.colorStartRGBA = render::PackRGBA8(72u, 228u, 255u, 255u);
    d.ribbon.colorEndRGBA = render::PackRGBA8(40u, 112u, 255u, 200u);
    d.ribbon.zDepth = 0.42f;

    d.outputs[0] = vfx::OutputConfig{};
    d.outputs[0].type = vfx::OutputType::CanvasTrail;
    d.outputs[0].canvasTarget = vfx::CanvasTarget::WorldCanvas;
    d.outputs[0].texture = trailTex;
    d.outputs[0].sortingLayer = 1;
    d.outputs[0].zIndex = 0;
    d.outputs[0].zDepth = 0.42f;

    d.outputs[1] = vfx::OutputConfig{};
    d.outputs[1].type = vfx::OutputType::CanvasQuad;
    d.outputs[1].canvasTarget = vfx::CanvasTarget::WorldCanvas;
    d.outputs[1].texture = particleTex;
    d.outputs[1].sortingLayer = 1;
    d.outputs[1].zIndex = 1;
    d.outputs[1].zDepth = 0.35f;

    d.outputCount = 2u;
    return d;
}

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
    if (visual.textureAssetId != 0u && !m_owner->renderer.ResolveProjectTexture(visual.textureAssetId).IsValid()) {
        return Latch(MakeRuntimeError(ErrorCode::NotFound, "unregistered sprite texture", 13u));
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
    if (!isfinite(request.x) || !isfinite(request.y) || !isfinite(request.dirX) ||
        !isfinite(request.dirY) || !isfinite(request.scale) || request.scale <= 0.0f) {
        return Latch(MakeRuntimeError(ErrorCode::InvalidArgument, "invalid VFX event request", 15u));
    }
    if (m_vfxEvents.Size() >= kMaxStagedVfxEvents) {
        return Latch(MakeRuntimeError(ErrorCode::OutOfCapacity, "staged VFX event queue full", 15u));
    }
    if (!m_vfxEvents.TryPushBack(request)) {
        return Latch(MakeRuntimeError(ErrorCode::OutOfMemory, "staged VFX event OOM", 15u));
    }
    return Result<void>::Success();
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
    if (modelName.IsEmpty() || fieldName.IsEmpty()) {
        return Latch(MakeRuntimeError(ErrorCode::InvalidArgument, "empty UI model or field name", 18u));
    }
    if (m_uiOps.Size() >= kMaxStagedUiOps) {
        return Latch(MakeRuntimeError(ErrorCode::OutOfCapacity, "staged UI op queue full", 18u));
    }
    StagedUiOp op{};
    op.kind = StagedUiOpKind::BindInt32;
    CopyUtf8(op.modelOrWinId, sizeof(op.modelOrWinId), modelName);
    CopyUtf8(op.fieldOrRml, sizeof(op.fieldOrRml), fieldName);
    op.i32Val = value;
    if (!m_uiOps.TryPushBack(op)) {
        return Latch(MakeRuntimeError(ErrorCode::OutOfMemory, "staged UI bind OOM", 18u));
    }
    return Result<void>::Success();
}

Result<void> ScriptWorldContextAdapter::StageUiBindFloat32(StringView modelName, StringView fieldName,
                                                           float value) noexcept {
    Error err{};
    if (!EnsureBound(err)) {
        return err;
    }
    if (modelName.IsEmpty() || fieldName.IsEmpty() || !isfinite(value)) {
        return Latch(MakeRuntimeError(ErrorCode::InvalidArgument, "invalid UI float bind", 18u));
    }
    if (m_uiOps.Size() >= kMaxStagedUiOps) {
        return Latch(MakeRuntimeError(ErrorCode::OutOfCapacity, "staged UI op queue full", 18u));
    }
    StagedUiOp op{};
    op.kind = StagedUiOpKind::BindFloat32;
    CopyUtf8(op.modelOrWinId, sizeof(op.modelOrWinId), modelName);
    CopyUtf8(op.fieldOrRml, sizeof(op.fieldOrRml), fieldName);
    op.f32Val = value;
    if (!m_uiOps.TryPushBack(op)) {
        return Latch(MakeRuntimeError(ErrorCode::OutOfMemory, "staged UI bind OOM", 18u));
    }
    return Result<void>::Success();
}

Result<void> ScriptWorldContextAdapter::StageUiBindBool(StringView modelName, StringView fieldName,
                                                        bool value) noexcept {
    Error err{};
    if (!EnsureBound(err)) {
        return err;
    }
    if (modelName.IsEmpty() || fieldName.IsEmpty()) {
        return Latch(MakeRuntimeError(ErrorCode::InvalidArgument, "empty UI model or field name", 18u));
    }
    if (m_uiOps.Size() >= kMaxStagedUiOps) {
        return Latch(MakeRuntimeError(ErrorCode::OutOfCapacity, "staged UI op queue full", 18u));
    }
    StagedUiOp op{};
    op.kind = StagedUiOpKind::BindBool;
    CopyUtf8(op.modelOrWinId, sizeof(op.modelOrWinId), modelName);
    CopyUtf8(op.fieldOrRml, sizeof(op.fieldOrRml), fieldName);
    op.boolVal = value;
    if (!m_uiOps.TryPushBack(op)) {
        return Latch(MakeRuntimeError(ErrorCode::OutOfMemory, "staged UI bind OOM", 18u));
    }
    return Result<void>::Success();
}

Result<void> ScriptWorldContextAdapter::StageUiBindText(StringView modelName, StringView fieldName,
                                                        StringView utf8Text) noexcept {
    Error err{};
    if (!EnsureBound(err)) {
        return err;
    }
    if (modelName.IsEmpty() || fieldName.IsEmpty() || !utf8Text.CheckUtf8().IsValid()) {
        return Latch(MakeRuntimeError(ErrorCode::InvalidEncoding, "invalid UI text bind", 18u));
    }
    if (m_uiOps.Size() >= kMaxStagedUiOps) {
        return Latch(MakeRuntimeError(ErrorCode::OutOfCapacity, "staged UI op queue full", 18u));
    }
    StagedUiOp op{};
    op.kind = StagedUiOpKind::BindText;
    CopyUtf8(op.modelOrWinId, sizeof(op.modelOrWinId), modelName);
    CopyUtf8(op.fieldOrRml, sizeof(op.fieldOrRml), fieldName);
    CopyUtf8(op.textOrStyle, sizeof(op.textOrStyle), utf8Text);
    if (!m_uiOps.TryPushBack(op)) {
        return Latch(MakeRuntimeError(ErrorCode::OutOfMemory, "staged UI bind OOM", 18u));
    }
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
    if (levelId == 0u || sceneName.IsEmpty() || sceneName.Size() >= sizeof(m_reqSceneName)) {
        return Latch(MakeRuntimeError(ErrorCode::InvalidArgument, "invalid RequestLevelSwitch args", 22u));
    }
    if (m_phase == ScriptCallPhase::ResetCandidate || HasPendingLifecycleRequest()) {
        return Latch(MakeRuntimeError(ErrorCode::InvalidState, "conflicting lifecycle request", 22u));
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
    if (m_owner == nullptr || !m_owner->livePresentation.bundle) {
        return 0u;
    }
    const auto& b = *m_owner->livePresentation.bundle;
    const uint64_t expectedWorld = m_owner->activeWorldKey != 0u ? m_owner->activeWorldKey : 1u;
    uint32_t count = 0u;
    for (size_t i = 0u; i < b.receiptActive.Size(); ++i) {
        if (b.receiptActive[i] && b.receipts[i].session == m_owner->runtimeSessionId &&
            b.receipts[i].world.raw == expectedWorld) {
            ++count;
        }
    }
    return count;
}

bool ScriptWorldContextAdapter::ReadActivePresentationReceiptAt(uint32_t index,
                                                                PresentationReceiptSummary& out) const noexcept {
    out = PresentationReceiptSummary{};
    if (m_owner == nullptr || !m_owner->livePresentation.bundle) {
        return false;
    }
    const auto& b = *m_owner->livePresentation.bundle;
    const uint64_t expectedWorld = m_owner->activeWorldKey != 0u ? m_owner->activeWorldKey : 1u;
    uint32_t matchingSlots[LivePresentationBundle::kMaxReceiptEntries]{};
    uint32_t count = 0u;
    for (size_t i = 0u; i < b.receiptActive.Size() && count < LivePresentationBundle::kMaxReceiptEntries; ++i) {
        if (b.receiptActive[i] && b.receipts[i].session == m_owner->runtimeSessionId &&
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
    if (m_owner == nullptr || !m_owner->livePresentation.bundle || requestId == 0u) {
        return Result<nova::presentation::contract::CommandReceipt>::Failure(
            MakeRuntimeError(ErrorCode::NotFound, "presentation receipt not found", 51u));
    }
    const auto& b = *m_owner->livePresentation.bundle;
    const uint64_t expectedWorld = m_owner->activeWorldKey != 0u ? m_owner->activeWorldKey : 1u;
    for (size_t i = 0u; i < b.receiptActive.Size(); ++i) {
        if (b.receiptActive[i] && b.receipts[i].requestId == requestId &&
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
    if (m_owner == nullptr || !m_owner->livePresentation.bundle || requestId == 0u) {
        return Result<void>::Failure(MakeRuntimeError(ErrorCode::NotFound, "presentation receipt not found", 52u));
    }
    auto& b = *m_owner->livePresentation.bundle;
    const uint64_t expectedWorld = m_owner->activeWorldKey != 0u ? m_owner->activeWorldKey : 1u;
    for (size_t i = 0u; i < b.receiptActive.Size(); ++i) {
        if (b.receiptActive[i] && b.receipts[i].requestId == requestId &&
            b.receipts[i].session == m_owner->runtimeSessionId &&
            b.receipts[i].world.raw == expectedWorld) {
            b.receiptActive[i] = false;
            b.receipts[i] = nova::presentation::contract::CommandReceipt{};
            return Result<void>::Success();
        }
    }
    return Result<void>::Failure(MakeRuntimeError(ErrorCode::NotFound, "presentation receipt not found", 52u));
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

// ============================================================================
// Deterministic Job Pass & Merged ParallelForRange Visibility Pass
// ============================================================================

Result<uint64_t> Runtime2DAppImpl::ExecuteDeterministicJobBatch(uint32_t itemCount, uint32_t grain) noexcept {
    if (!kernel || !workerPassBatch || itemCount == 0u) {
        return Result<uint64_t>::Success(0u);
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

// Single merged visibility pass using jobs::ParallelForRange (zero Fact heap sort, zero 64-actor cap!).
Result<uint64_t> Runtime2DAppImpl::ExecuteVisibilityPass(const SceneWorld& scene,
                                                         const camera::Camera2DSystem& sourceCamera,
                                                         camera::CameraSample sample, uint64_t simTick,
                                                         bool invokeTestHook,
                                                         Array<ActorVisibilityResult>& outResults, uint32_t& outCount,
                                                         uint64_t& outHash, VisibilityPassStats& outStats) noexcept {
    const auto& pool = scene.Entities();
    const uint32_t cap = pool.Capacity();
    frozenVisibilityActors.Clear();
    for (uint32_t slot = 0u; slot < cap; ++slot) {
        const EntityHandle h = pool.At(slot);
        if (!h.IsValid() || !pool.IsAlive(h)) {
            continue;
        }
        VisibilityInput vi{};
        const MetaComponent* mc = scene.GetMeta(h);
        vi.active = (mc == nullptr) || mc->active;
        if (vi.active) {
            const auto* node = scene.Tree().Get(h);
            if (node == nullptr) {
                return Result<uint64_t>::Failure(
                    MakeRuntimeError(ErrorCode::InvalidHandle, "entity missing from refreshed hierarchy", slot));
            }
            vi.world = node->worldMatrix;
            // Freeze exactly the transform used for extraction. A sprite crossing
            // the edge of the viewport can still be visible between fixed ticks.
            if (sample == camera::CameraSample::InterpolatedVisual && lastClockState.interpolationAlpha < 1.0f) {
                const PrevTransform2DComponent* prev = scene.GetPrevTransform2D(h);
                if (prev != nullptr && prev->valid) {
                    vi.world = InterpolateSpriteTransform(prev->worldMatrix, node->worldMatrix,
                                                          lastClockState.interpolationAlpha);
                }
            }
            const Sprite2DComponent* sp = scene.GetSprite2D(h);
            const EntityPropsComponent* pr = scene.GetEntityProps(h);
            vi.width = sp != nullptr ? sp->size.x : (pr != nullptr ? pr->width : 24.0f);
            vi.height = sp != nullptr ? sp->size.y : (pr != nullptr ? pr->height : 24.0f);
            if (sp != nullptr) {
                // DrawImage rotates around its center. Convert the authored pivot
                // to that center before both visibility and sprite submission.
                const float dx = (0.5f - sp->pivot.x) * vi.width;
                const float dy = (0.5f - sp->pivot.y) * vi.height;
                vi.world.m02 += vi.world.m00 * dx + vi.world.m01 * dy;
                vi.world.m12 += vi.world.m10 * dx + vi.world.m11 * dy;
            }
        }
        if (!frozenVisibilityActors.TryPushBack(vi)) {
            return Result<uint64_t>::Failure(MakeRuntimeError(ErrorCode::OutOfMemory, "visibility input OOM", slot));
        }
    }

    const uint32_t n = static_cast<uint32_t>(frozenVisibilityActors.Size());
    outStats.tag = sample == camera::CameraSample::FixedTick ? VisibilityPassTag::FixedStepGameplay
                                                             : VisibilityPassTag::VisualInterpolated;
    outStats.worldKey = scene.Key();
    outStats.simTick = simTick;
    outStats.passSeq = sample == camera::CameraSample::FixedTick ? nextFixedVisSeq + 1u : ++nextVisualVisSeq;
    outStats.actorCount = n;

    outResults.Clear();
    if (!kernel || !worldManager || activeWorldKey == 0u || n == 0u) {
        outCount = 0u;
        outHash = 0u;
        outStats.visibleCount = 0u;
        outStats.culledCount = 0u;
        outStats.visibilityHash = 0u;
        return Result<uint64_t>::Success(0u);
    }

    if (!outResults.Reserve(n)) {
        return Result<uint64_t>::Failure(MakeRuntimeError(ErrorCode::OutOfMemory, "visibility result OOM", 11u));
    }
    for (uint32_t i = 0u; i < n; ++i) {
        (void)outResults.TryPushBack(ActorVisibilityResult{});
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

    struct VisRangeCtx {
        const VisibilityInput* actors = nullptr;
        ActorVisibilityResult* results = nullptr;
        render::ViewBounds2D view{};
        bool hasView = false;
        uint64_t tick = 0u;
        void* hookCtx = nullptr;
        Result<void> (*hookFn)(void*, uint64_t, uint32_t) noexcept = nullptr;
    } ctx{frozenVisibilityActors.Data(),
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
            const VisibilityInput& a = vc->actors[idx];
            ActorVisibilityResult res{};
            res.actorIndex = idx;
            res.active = a.active;
            if (a.active) {
                const Rect2 localRect(Vec2(-0.5f * a.width, -0.5f * a.height), Vec2(a.width, a.height));
                res.worldBounds = render::ComputeTransformedRectBounds2D(a.world, localRect);
                res.visible = !vc->hasView || render::IsBoundsVisible2D(res.worldBounds, vc->view);
                const uint32_t b0 = FloatToCanonicalBits(res.worldBounds.position.x);
                const uint32_t b1 = FloatToCanonicalBits(res.worldBounds.position.y);
                const uint32_t b2 = FloatToCanonicalBits(res.worldBounds.size.x);
                const uint32_t b3 = FloatToCanonicalBits(res.worldBounds.size.y);
                res.boundsHash = (b0 ^ (b1 * 2654435761u) ^ (b2 * 2246822519u) ^ (b3 * 3266489917u)) & 0x7FFFFFFFu;
            } else {
                res.visible = false;
                res.boundsHash = 0u;
            }
            vc->results[idx] = res;
        }
        return Result<void>::Success();
    };

    const uint32_t effGrain = visibilityJobGrain > 0u ? visibilityJobGrain : 64u;
    const uint64_t tStartNs = SampleMonotonicNs();
    const jobs::Identity ticket{worldTicket.session, worldTicket.world, ++jobRequestSeq, worldTicket.version};
    Result<void> r = jobs::ParallelForRange(kernel->Jobs(), ticket, n, rangeWork, &ctx, effGrain);
    const uint64_t tEndNs = SampleMonotonicNs();
    if (invokeTestHook) {
        lastStepJobWaitNs = tEndNs >= tStartNs ? (tEndNs - tStartNs) : 0u;
    }
    if (r.IsErr()) {
        (void)worldManager->CancelWorldTicket(worldTicket);
        return r.GetError();
    }
    Result<void> consumed = worldManager->ConsumeWorldTicket(worldTicket);
    if (consumed.IsErr()) {
        return consumed.GetError();
    }

    const jobs::Metrics m = kernel->Jobs().Last();
    jobsDispatched += m.claimed;
    jobsCompleted += m.returned;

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
    return Result<uint64_t>::Success(acc);
}

void Runtime2DAppImpl::PublishCandidateVisibilityForActiveWorld() noexcept {
    if (!candidateVisibilityValid) {
        return;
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
    stepEntityBackup.Clear();
    const auto& pool = world.Entities();
    const uint32_t cap = pool.Capacity();
    for (uint32_t slot = 0u; slot < cap; ++slot) {
        const EntityHandle h = pool.At(slot);
        if (!h.IsValid() || !pool.IsAlive(h)) {
            continue;
        }
        SceneEntityBackup bk{};
        bk.uuid = world.Id(h);
        if (const auto* node = world.Tree().Get(h)) {
            bk.local = node->local;
            if (node->parent.IsValid() && pool.IsAlive(node->parent)) {
                bk.parentUuid = world.Id(node->parent);
            }
        }
        if (const Attributes* attr = world.Data(h)) {
            bk.attrs = *attr;
        }
        if (const MetaComponent* mc = world.GetMeta(h)) {
            bk.hasMeta = true;
            bk.meta = *mc;
        }
        if (const PrevTransform2DComponent* pv = world.GetPrevTransform2D(h)) {
            bk.hasPrev = true;
            bk.prev = *pv;
        }
        if (const Sprite2DComponent* sp = world.GetSprite2D(h)) {
            bk.hasSprite = true;
            bk.sprite = *sp;
        }
        if (const EntityPropsComponent* pr = world.GetEntityProps(h)) {
            bk.hasProps = true;
            bk.props = *pr;
        }
        if (!stepEntityBackup.TryPushBack(bk)) {
            return Result<void>::Failure(MakeRuntimeError(ErrorCode::OutOfMemory, "step entity backup OOM", 57u));
        }
    }
    return Result<void>::Success();
}

Result<void> Runtime2DAppImpl::RestoreStepEntityBackup(SceneWorld& world) noexcept {
    if (!syncPlanner) {
        return Result<void>::Failure(MakeRuntimeError(ErrorCode::InvalidState, "SyncPlanner uninitialized", 84u));
    }
    if (!world.Pending().IsEmpty()) {
        const Result<void> discarded = world.DiscardPending();
        if (discarded.IsErr()) {
            return discarded;
        }
    }
    syncSpecsScratch.Clear();
    for (size_t i = 0u; i < stepEntityBackup.Size(); ++i) {
        const SceneEntityBackup& bk = stepEntityBackup.Data()[i];
        scene::EntitySpec spec{};
        spec.id = bk.uuid;
        spec.parent = bk.parentUuid;
        spec.local = bk.local;
        spec.data = bk.attrs;
        if (!syncSpecsScratch.TryPushBack(spec)) {
            return Result<void>::Failure(MakeRuntimeError(ErrorCode::OutOfMemory, "rollback specs OOM", 84u));
        }
    }
    Result<scene::SyncStats> synced = syncPlanner->Sync(world, syncSpecsScratch.AsSpan(), DefaultSyncOptions());
    if (synced.IsErr()) {
        return synced.GetError();
    }
    for (size_t i = 0u; i < stepEntityBackup.Size(); ++i) {
        const SceneEntityBackup& bk = stepEntityBackup.Data()[i];
        const EntityHandle h = world.Resolve(bk.uuid);
        if (!h.IsValid()) {
            continue;
        }
        if (bk.hasMeta) {
            (void)world.SetMeta(h, bk.meta);
        } else {
            (void)world.RemoveMeta(h);
        }
        if (bk.hasPrev) {
            (void)world.SetPrevTransform2D(h, bk.prev);
        } else {
            (void)world.RemovePrevTransform2D(h);
        }
        if (bk.hasSprite) {
            (void)world.SetSprite2D(h, bk.sprite);
        } else {
            (void)world.RemoveSprite2D(h);
        }
        if (bk.hasProps) {
            (void)world.SetEntityProps(h, bk.props);
        } else {
            (void)world.RemoveEntityProps(h);
        }
    }
    Result<unsigned> ref = world.Refresh();
    if (ref.IsErr()) {
        return ref.GetError();
    }
    return Result<void>::Success();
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

#if defined(NOVA_RUNTIME2D_HAS_UI) && (NOVA_RUNTIME2D_HAS_UI == 1)
namespace {
ui::UiWindowDesc BuildWindowDescFromStagedOp(const StagedUiOp& op) noexcept {
    ui::UiWindowDesc desc{};
    desc.windowId = StringView(op.modelOrWinId);
    desc.mode = static_cast<ui::UiWindowMode>(static_cast<uint8_t>(op.layerMode));
    if (op.inlineRml) {
        desc.rmlContent = StringView(op.fieldOrRml);
    } else {
        desc.rmlPath = StringView(op.fieldOrRml);
    }
    desc.isInlineRml = op.inlineRml;
    if (op.textOrStyle[0] != '\0') {
        desc.stylePathOrContent = StringView(op.textOrStyle);
        desc.applyInitialStyle = true;
        desc.isInlineStyle = op.inlineStyle;
    }
    desc.defaultFocusElementId = StringView(op.focusId);
    desc.backdropElementId = StringView(op.backdropId);
    desc.handleBackAction = op.handleBack;
    desc.closeOnBackdropClick = op.closeOnBackdrop;
    return desc;
}
} // namespace
#endif

void Runtime2DAppImpl::CancelStagedUiTransaction(StagedUiTransaction& tx) noexcept {
#if defined(NOVA_RUNTIME2D_HAS_UI) && (NOVA_RUNTIME2D_HAS_UI == 1)
    if (uiEnabled && uiWindowStack.IsInitialized()) {
        for (size_t i = tx.entries.Size(); i > 0u; --i) {
            PreparedUiOpEntry& entry = tx.entries.Data()[i - 1u];
            if (entry.hasPreparedTicket) {
                (void)uiWindowStack.CancelPreparingWindow(entry.prepareTicket);
                entry.hasPreparedTicket = false;
                entry.prepareTicket = ui::UiWindowPrepareTicket{};
            }
        }
    }
#endif
    tx.ClearState();
}

Result<void> Runtime2DAppImpl::PrepareStagedScriptUiOps(const ScriptWorldContextAdapter& ctx,
                                                        WorldMetaState& targetMeta,
                                                        StagedUiTransaction& outTx) noexcept {
    CancelStagedUiTransaction(outTx);
    const Span<const StagedUiOp> ops = ctx.StagedUiOps();
    if (ops.IsEmpty()) {
        return Result<void>::Success();
    }
    if (!outTx.entries.GetAllocator().IsValid()) {
        outTx.entries = Array<PreparedUiOpEntry>(allocator);
    }
    if (outTx.entries.Capacity() < ops.Size() && !outTx.entries.Reserve(ops.Size())) {
        return Result<void>::Failure(MakeRuntimeError(ErrorCode::OutOfMemory, "staged UI transaction OOM", 19u));
    }

    auto failPrepare = [&](Error err) noexcept -> Result<void> {
        CancelStagedUiTransaction(outTx);
        return Result<void>::Failure(err);
    };

#if defined(NOVA_RUNTIME2D_HAS_UI) && (NOVA_RUNTIME2D_HAS_UI == 1)
    struct VirtualWinEntry {
        char id[64]{};
        uint32_t preparedEntryIdx = UINT32_MAX;
    };
    FixedArray<VirtualWinEntry, ui::UiWindowStack::kMaxWindowStackDepth> vstack{};
    uint32_t vcount = 0u;
    if (uiEnabled && uiWindowStack.IsInitialized()) {
        const uint32_t depth = uiWindowStack.GetStackDepth();
        for (uint32_t i = 0u; i < depth && vcount < ui::UiWindowStack::kMaxWindowStackDepth; ++i) {
            CopyUtf8(vstack[vcount].id, sizeof(vstack[vcount].id), uiWindowStack.GetWindowIdAt(i));
            vstack[vcount].preparedEntryIdx = UINT32_MAX;
            ++vcount;
        }
    }

    auto findVirtualWin = [&](StringView id) noexcept -> int32_t {
        for (uint32_t i = 0u; i < vcount; ++i) {
            if (StringView(vstack[i].id) == id) {
                return static_cast<int32_t>(i);
            }
        }
        return -1;
    };

    struct VirtualFieldEntry {
        char model[64]{};
        char field[64]{};
        StagedUiOpKind kind = StagedUiOpKind::BindInt32;
    };
    Array<VirtualFieldEntry> vfields(allocator);
    if (!vfields.Reserve(ops.Size())) {
        return failPrepare(MakeRuntimeError(ErrorCode::OutOfMemory, "staged UI field validation OOM", 18u));
    }
#endif

    for (size_t i = 0u; i < ops.Size(); ++i) {
        const StagedUiOp& op = ops[i];
        if (op.kind == StagedUiOpKind::LocaleSwitch) {
            if (loc) {
                const StringView tag(op.modelOrWinId);
                if (tag.IsEmpty() || tag.Size() >= 32u) {
                    return failPrepare(MakeRuntimeError(ErrorCode::InvalidArgument, "invalid locale tag", 20u));
                }
                if (!registeredLocales.IsEmpty()) {
                    bool found = false;
                    for (size_t li = 0u; li < registeredLocales.Size(); ++li) {
                        if (StringView(registeredLocales.Data()[li].localeTag) == tag) {
                            found = true;
                            break;
                        }
                    }
                    if (!found) {
                        return failPrepare(MakeRuntimeError(ErrorCode::NotFound, "unregistered locale tag", 20u));
                    }
                }
                PreparedUiOpEntry entry{};
                entry.op = op;
                if (!outTx.entries.TryPushBack(entry)) {
                    return failPrepare(MakeRuntimeError(ErrorCode::OutOfMemory, "staged UI tx push OOM", 20u));
                }
                CopyUtf8(targetMeta.activeLocale, sizeof(targetMeta.activeLocale), tag);
            }
            continue;
        }
#if defined(NOVA_RUNTIME2D_HAS_UI) && (NOVA_RUNTIME2D_HAS_UI == 1)
        if (!uiEnabled || !uiWindowStack.IsInitialized()) {
            continue;
        }
        switch (op.kind) {
            case StagedUiOpKind::BindInt32:
            case StagedUiOpKind::BindFloat32:
            case StagedUiOpKind::BindBool:
            case StagedUiOpKind::BindText: {
                const StringView modelName(op.modelOrWinId);
                const StringView fieldName(op.fieldOrRml);
                if (modelName.IsEmpty() || modelName.Size() >= 64u || fieldName.IsEmpty() || fieldName.Size() >= 64u) {
                    return failPrepare(MakeRuntimeError(ErrorCode::InvalidArgument, "invalid UI model or field name", 18u));
                }
                if (op.kind == StagedUiOpKind::BindFloat32 && !isfinite(op.f32Val)) {
                    return failPrepare(MakeRuntimeError(ErrorCode::InvalidArgument, "non-finite UI float bind", 18u));
                }
                if (op.kind == StagedUiOpKind::BindText && !StringView(op.textOrStyle).CheckUtf8().IsValid()) {
                    return failPrepare(MakeRuntimeError(ErrorCode::InvalidEncoding, "invalid UI text UTF-8", 18u));
                }
                for (size_t fi = 0u; fi < vfields.Size(); ++fi) {
                    const VirtualFieldEntry& vf = vfields.Data()[fi];
                    if (StringView(vf.model) == modelName && StringView(vf.field) == fieldName) {
                        if (vf.kind != op.kind) {
                            return failPrepare(MakeRuntimeError(ErrorCode::InvalidArgument, "staged UI field type mismatch", 18u));
                        }
                        break;
                    }
                }
                Result<void> typeCheck = Result<void>::Success();
                if (op.kind == StagedUiOpKind::BindInt32) {
                    int32_t tmp = 0;
                    typeCheck = uiWindowStack.GetModelInt32(modelName, fieldName, tmp);
                } else if (op.kind == StagedUiOpKind::BindFloat32) {
                    float tmp = 0.0f;
                    typeCheck = uiWindowStack.GetModelFloat32(modelName, fieldName, tmp);
                } else if (op.kind == StagedUiOpKind::BindBool) {
                    bool tmp = false;
                    typeCheck = uiWindowStack.GetModelBool(modelName, fieldName, tmp);
                } else {
                    ui::UiFixedText<256> tmp{};
                    typeCheck = uiWindowStack.GetModelText(modelName, fieldName, tmp);
                }
                if (typeCheck.IsErr() && typeCheck.Code() != ErrorCode::NotFound) {
                    return failPrepare(typeCheck.GetError());
                }
                VirtualFieldEntry vf{};
                CopyUtf8(vf.model, sizeof(vf.model), modelName);
                CopyUtf8(vf.field, sizeof(vf.field), fieldName);
                vf.kind = op.kind;
                (void)vfields.TryPushBack(vf);
                PreparedUiOpEntry entry{};
                entry.op = op;
                if (!outTx.entries.TryPushBack(entry)) {
                    return failPrepare(MakeRuntimeError(ErrorCode::OutOfMemory, "staged UI tx push OOM", 18u));
                }
                break;
            }
            case StagedUiOpKind::PushWindow: {
                const StringView winId(op.modelOrWinId);
                if (winId.IsEmpty() || winId.Size() >= 64u) {
                    return failPrepare(MakeRuntimeError(ErrorCode::InvalidArgument, "invalid windowId", 19u));
                }
                if (findVirtualWin(winId) >= 0) {
                    return failPrepare(MakeRuntimeError(ErrorCode::AlreadyExists, "duplicate windowId in step transaction", 19u));
                }
                if (vcount >= ui::UiWindowStack::kMaxWindowStackDepth) {
                    return failPrepare(MakeRuntimeError(ErrorCode::OutOfCapacity, "window stack full", 19u));
                }
                const ui::UiWindowDesc desc = BuildWindowDescFromStagedOp(op);
                PreparedUiOpEntry entry{};
                entry.op = op;
                const uint32_t entryIdx = static_cast<uint32_t>(outTx.entries.Size());
                const bool sameStepReopen = uiWindowStack.IsWindowAlive(winId);
                Result<ui::UiWindowPrepareTicket> pr =
                    uiWindowStack.BeginPushWindow(desc, true, /*allowActiveSameId=*/sameStepReopen);
                if (pr.IsOk()) {
                    entry.hasPreparedTicket = true;
                    entry.prepareTicket = pr.Value();
                } else if (sameStepReopen && pr.Code() == ErrorCode::OutOfCapacity) {
                    // All 32 physical slots are live until the earlier same-step close runs at commit;
                    // still validate the candidate RML/CSS/document payload so invalid payloads fail in prepare.
                    Result<void> vr = uiWindowStack.ValidateWindowCandidate(desc);
                    if (vr.IsErr()) {
                        return failPrepare(vr.GetError());
                    }
                } else {
                    return failPrepare(pr.GetError());
                }
                if (!outTx.entries.TryPushBack(entry)) {
                    if (entry.hasPreparedTicket) {
                        (void)uiWindowStack.CancelPreparingWindow(entry.prepareTicket);
                    }
                    return failPrepare(MakeRuntimeError(ErrorCode::OutOfMemory, "staged UI tx push OOM", 19u));
                }
                CopyUtf8(vstack[vcount].id, sizeof(vstack[vcount].id), winId);
                vstack[vcount].preparedEntryIdx = entryIdx;
                ++vcount;
                break;
            }
            case StagedUiOpKind::PopWindow: {
                if (vcount == 0u) {
                    return failPrepare(MakeRuntimeError(ErrorCode::NotFound, "window stack is empty", 19u));
                }
                --vcount;
                if (vstack[vcount].preparedEntryIdx != UINT32_MAX) {
                    PreparedUiOpEntry& pe = outTx.entries.Data()[vstack[vcount].preparedEntryIdx];
                    if (pe.hasPreparedTicket) {
                        (void)uiWindowStack.CancelPreparingWindow(pe.prepareTicket);
                        pe.hasPreparedTicket = false;
                        pe.prepareTicket = ui::UiWindowPrepareTicket{};
                    }
                    pe.skipOnCommit = true;
                } else {
                    PreparedUiOpEntry entry{};
                    entry.op = op;
                    if (!outTx.entries.TryPushBack(entry)) {
                        return failPrepare(MakeRuntimeError(ErrorCode::OutOfMemory, "staged UI tx push OOM", 19u));
                    }
                }
                break;
            }
            case StagedUiOpKind::CloseWindow: {
                const StringView winId(op.modelOrWinId);
                const int32_t idx = findVirtualWin(winId);
                if (idx < 0) {
                    return failPrepare(MakeRuntimeError(ErrorCode::NotFound, "windowId not found", 19u));
                }
                const uint32_t uIdx = static_cast<uint32_t>(idx);
                const uint32_t prepIdx = vstack[uIdx].preparedEntryIdx;
                for (uint32_t k = uIdx; k + 1u < vcount; ++k) {
                    vstack[k] = vstack[k + 1u];
                }
                --vcount;
                if (prepIdx != UINT32_MAX) {
                    PreparedUiOpEntry& pe = outTx.entries.Data()[prepIdx];
                    if (pe.hasPreparedTicket) {
                        (void)uiWindowStack.CancelPreparingWindow(pe.prepareTicket);
                        pe.hasPreparedTicket = false;
                        pe.prepareTicket = ui::UiWindowPrepareTicket{};
                    }
                    pe.skipOnCommit = true;
                } else {
                    PreparedUiOpEntry entry{};
                    entry.op = op;
                    if (!outTx.entries.TryPushBack(entry)) {
                        return failPrepare(MakeRuntimeError(ErrorCode::OutOfMemory, "staged UI tx push OOM", 19u));
                    }
                }
                break;
            }
            case StagedUiOpKind::PopToWindow: {
                const StringView winId(op.modelOrWinId);
                const int32_t idx = findVirtualWin(winId);
                if (idx < 0) {
                    return failPrepare(MakeRuntimeError(ErrorCode::NotFound, "PopTo target windowId not found", 19u));
                }
                const uint32_t targetU = static_cast<uint32_t>(idx);
                bool hasLiveToPop = false;
                for (uint32_t k = vcount; k > targetU + 1u; --k) {
                    const uint32_t popIdx = k - 1u;
                    if (vstack[popIdx].preparedEntryIdx != UINT32_MAX) {
                        PreparedUiOpEntry& pe = outTx.entries.Data()[vstack[popIdx].preparedEntryIdx];
                        if (pe.hasPreparedTicket) {
                            (void)uiWindowStack.CancelPreparingWindow(pe.prepareTicket);
                            pe.hasPreparedTicket = false;
                            pe.prepareTicket = ui::UiWindowPrepareTicket{};
                        }
                        pe.skipOnCommit = true;
                    } else {
                        hasLiveToPop = true;
                    }
                }
                vcount = targetU + 1u;
                if (hasLiveToPop) {
                    PreparedUiOpEntry entry{};
                    entry.op = op;
                    if (!outTx.entries.TryPushBack(entry)) {
                        return failPrepare(MakeRuntimeError(ErrorCode::OutOfMemory, "staged UI tx push OOM", 19u));
                    }
                }
                break;
            }
            case StagedUiOpKind::LocaleSwitch:
                break;
        }
#endif
    }

    outTx.active = !outTx.entries.IsEmpty();
    return Result<void>::Success();
}

Result<void> Runtime2DAppImpl::CommitStagedUiTransaction(StagedUiTransaction& tx,
                                                         WorldMetaState& targetMeta) noexcept {
    if (!tx.active) {
        tx.ClearState();
        return Result<void>::Success();
    }
    Result<void> result = Result<void>::Success();
    for (size_t i = 0u; i < tx.entries.Size() && result.IsOk(); ++i) {
        PreparedUiOpEntry& entry = tx.entries.Data()[i];
        if (entry.skipOnCommit) {
            continue;
        }
        const StagedUiOp& op = entry.op;
        if (op.kind == StagedUiOpKind::LocaleSwitch) {
            if (loc) {
                result = SwitchLocaleTransactional(StringView(op.modelOrWinId));
                if (result.IsOk()) {
                    CopyUtf8(targetMeta.activeLocale, sizeof(targetMeta.activeLocale), StringView(op.modelOrWinId));
                    stepLocaleChanged = true;
                }
            }
            continue;
        }
#if defined(NOVA_RUNTIME2D_HAS_UI) && (NOVA_RUNTIME2D_HAS_UI == 1)
        if (!uiEnabled || !uiWindowStack.IsInitialized()) {
            continue;
        }
        switch (op.kind) {
            case StagedUiOpKind::BindInt32:
                result = uiWindowStack.SetModelInt32(StringView(op.modelOrWinId), StringView(op.fieldOrRml), op.i32Val);
                break;
            case StagedUiOpKind::BindFloat32:
                result = uiWindowStack.SetModelFloat32(StringView(op.modelOrWinId), StringView(op.fieldOrRml), op.f32Val);
                break;
            case StagedUiOpKind::BindBool:
                result = uiWindowStack.SetModelBool(StringView(op.modelOrWinId), StringView(op.fieldOrRml), op.boolVal);
                break;
            case StagedUiOpKind::BindText:
                result = uiWindowStack.SetModelText(StringView(op.modelOrWinId), StringView(op.fieldOrRml),
                                                    StringView(op.textOrStyle));
                break;
            case StagedUiOpKind::PushWindow: {
                if (entry.hasPreparedTicket) {
                    const ui::UiWindowPrepareTicket ticket = entry.prepareTicket;
                    entry.hasPreparedTicket = false;
                    entry.prepareTicket = ui::UiWindowPrepareTicket{};
                    Result<ui::UiWindowHandle> cr = uiWindowStack.CompletePushWindow(ticket, nullptr);
                    if (cr.IsErr()) {
                        result = cr.GetError();
                    }
                } else {
                    const ui::UiWindowDesc desc = BuildWindowDescFromStagedOp(op);
                    Result<ui::UiWindowHandle> pr = uiWindowStack.PushWindow(desc);
                    if (pr.IsErr()) {
                        result = pr.GetError();
                    }
                }
                break;
            }
            case StagedUiOpKind::PopWindow:
                result = uiWindowStack.PopWindow();
                if (result.IsOk()) {
                    renderer.InvalidateAllExternalTextureViews();
                }
                break;
            case StagedUiOpKind::CloseWindow:
                result = uiWindowStack.CloseWindow(StringView(op.modelOrWinId));
                if (result.IsOk()) {
                    renderer.InvalidateAllExternalTextureViews();
                }
                break;
            case StagedUiOpKind::PopToWindow: {
                const auto popped = uiWindowStack.PopTo(StringView(op.modelOrWinId));
                if (popped.IsErr()) {
                    result = popped.GetError();
                } else {
                    renderer.InvalidateAllExternalTextureViews();
                }
                break;
            }
            case StagedUiOpKind::LocaleSwitch:
                break;
        }
#endif
    }
    if (result.IsErr()) {
        CancelStagedUiTransaction(tx);
        return result;
    }
    tx.ClearState();
    return Result<void>::Success();
}

Result<void> Runtime2DAppImpl::ApplyStagedScriptUiOps(const ScriptWorldContextAdapter& ctx,
                                                      WorldMetaState& targetMeta) noexcept {
    StagedUiTransaction localTx(allocator);
    Result<void> prep = PrepareStagedScriptUiOps(ctx, targetMeta, localTx);
    if (prep.IsErr()) {
        return prep;
    }
    return CommitStagedUiTransaction(localTx, targetMeta);
}

// ============================================================================
// Camera, VFX & Canonical Hash Helpers
// ============================================================================

Vec2 Runtime2DAppImpl::ResolveVfxAnchorForMeta(const WorldMetaState& m) const noexcept {
    if (vfxPositionOverrideActive) {
        return vfxPositionOverride;
    }
    return Vec2(m.cameraX, m.cameraY);
}

Result<void> Runtime2DAppImpl::StepCameraForCurrentDriver(WorldMetaState& targetMeta, float dt) noexcept {
    (void)dt;
    camera::Camera2DState nextCam{};
    nextCam.position = Vec2(targetMeta.cameraX, targetMeta.cameraY);
    nextCam.zoom = targetMeta.cameraZoom > 0.0f ? targetMeta.cameraZoom : 1.0f;
    nextCam.rotation = targetMeta.cameraRotation;
    return camera.StepFixedTick(kPrimaryViewportId, nextCam);
}

Result<void> Runtime2DAppImpl::SpawnCandidateVfx(uint64_t targetWorldKey, float px, float py,
                                                 vfx::EffectInstanceHandle& outHandle,
                                                 const vfx::CompiledEmitter* overrideEmitter) noexcept {
    outHandle = vfx::EffectInstanceHandle{};
    const uint64_t worldKey = targetWorldKey != 0u ? targetWorldKey : 1u;
    if (overrideEmitter != nullptr) {
        Result<vfx::EffectInstanceHandle> spawned =
            vfxSystem.SpawnEmitter(*overrideEmitter, worldKey, vfx::Vec3(px, py, 0.0f));
        if (spawned.IsErr()) {
            return spawned.GetError();
        }
        outHandle = spawned.Value();
        return Result<void>::Success();
    }
    if (hasLoadedVfxEffect && loadedVfxEffect.IsValid()) {
        Result<vfx::EffectInstanceHandle> spawned =
            vfxSystem.SpawnEffect(loadedVfxEffect.Compiled(), worldKey, vfx::Vec3(px, py, 0.0f));
        if (spawned.IsErr()) {
            return spawned.GetError();
        }
        outHandle = spawned.Value();
        return Result<void>::Success();
    }
    if (hasLoadedVfxEmitter && loadedVfxEmitter.IsValid()) {
        Result<vfx::EffectInstanceHandle> spawned =
            vfxSystem.SpawnEmitter(loadedVfxEmitter.compiled, worldKey, vfx::Vec3(px, py, 0.0f));
        if (spawned.IsErr()) {
            return spawned.GetError();
        }
        outHandle = spawned.Value();
        return Result<void>::Success();
    }
    const vfx::EmitterDesc em = MakeDefaultTrailEmitter(renderer.TrailTexture(), renderer.ParticleTexture());
    const vfx::EffectAssetDesc assetDesc{UINT64_C(0x5202), Span<const vfx::EmitterDesc>(&em, 1u)};
    Result<vfx::CompiledEffectAsset> compiled = vfx::CompileEffectAsset(assetDesc, allocator);
    if (compiled.IsErr()) {
        return compiled.GetError();
    }
    Result<vfx::EffectInstanceHandle> spawned =
        vfxSystem.SpawnEffect(compiled.Value(), worldKey, vfx::Vec3(px, py, 0.0f));
    if (spawned.IsErr()) {
        return spawned.GetError();
    }
    outHandle = spawned.Value();
    return Result<void>::Success();
}

void Runtime2DAppImpl::CommitCandidateVfx(uint64_t committedWorldKey, vfx::EffectInstanceHandle nextHandle,
                                          uint64_t restoredSteps) noexcept {
    const uint64_t worldKey = committedWorldKey != 0u ? committedWorldKey : 1u;
    if (worldKey != vfxSystem.ActiveWorldKey()) {
        vfxSystem.SetActiveWorld(worldKey, true);
    } else if (vfxHandle != nextHandle && vfxSystem.IsAlive(vfxHandle)) {
        // Same-world reloads keep unrelated effects, but retire the previous active instance.
        (void)vfxSystem.DestroyEffect(vfxHandle);
    }
    vfxQuadOut.Reset();
    vfxTrailOut.Reset();
    vfxHandle = nextHandle;
    meta.vfxStepCount = restoredSteps;
    (void)StageAndCommitVfxOutputSet(++vfxOutputGeneration, false);
}

void Runtime2DAppImpl::CancelCandidateVfx(vfx::EffectInstanceHandle& candidateHandle) noexcept {
    if (candidateHandle.IsValid()) {
        (void)vfxSystem.DestroyEffect(candidateHandle);
        candidateHandle = vfx::EffectInstanceHandle{};
    }
}

void Runtime2DAppImpl::RefreshLoadedVfxOutputHandles() noexcept {
    if (hasLoadedVfxEmitter && loadedVfxEmitter.IsValid()) {
        vfx::EmitterDesc& d = loadedVfxEmitter.compiled.desc;
        for (uint32_t i = 0u; i < d.outputCount && i < vfx::kMaxOutputsPerEmitter; ++i) {
            if (d.outputs[i].type == vfx::OutputType::CanvasTrail) {
                d.outputs[i].texture = renderer.TrailTexture();
                d.outputs[i].pipeline = renderer.MeshAlphaPipeline();
            } else {
                d.outputs[i].texture = renderer.ParticleTexture();
                d.outputs[i].pipeline = renderer.QuadAlphaPipeline();
            }
            d.outputs[i].sampler = renderer.NearestSampler();
        }
    }
}

Result<void> Runtime2DAppImpl::StageAndCommitVfxOutputSet(uint64_t nextGen, bool honorFaultInjection) noexcept {
    if (!renderer.IsInitialized() || renderer.IsDeviceLost()) {
        return Result<void>::Failure(MakeRuntimeError(ErrorCode::DeviceLost, "renderer unavailable for VFX rebuild", 64u));
    }
    VfxOutputFallbackKeys fb{};
    (void)fb.textureKey.TrySet(StringView("particle"));
    (void)fb.samplerKey.TrySet(StringView("nearest"));
    (void)fb.instancedPipelineKey.TrySet(StringView("quad"));
    (void)fb.meshPipelineKey.TrySet(StringView("mesh"));

    Array<VfxOutputBindingSpec> specs(allocator);
    const uint32_t instGen = vfxHandle.IsValid() ? vfxHandle.generation : 0u;
    if (instGen != 0u) {
        size_t reserveCount = 4u;
        if (hasLoadedVfxEffect && loadedVfxEffect.IsValid()) {
            reserveCount = loadedVfxEffect.Compiled().Emitters().Size() * vfx::kMaxOutputsPerEmitter;
        } else if (hasLoadedVfxEmitter && loadedVfxEmitter.IsValid()) {
            reserveCount = loadedVfxEmitter.compiled.desc.outputCount;
        }
        if (reserveCount < 4u) {
            reserveCount = 4u;
        }
        if (!specs.Reserve(reserveCount)) {
            return Result<void>::Failure(
                MakeRuntimeError(ErrorCode::OutOfMemory, "VFX output spec reserve failed", 65u));
        }
        if (hasLoadedVfxEffect && loadedVfxEffect.IsValid()) {
            const Span<const vfx::CompiledEmitter> emitters = loadedVfxEffect.Compiled().Emitters();
            const Span<const vfx::LoadedEmitterOutputKeys> keyTable = loadedVfxEffect.EmitterOutputKeys();
            for (uint32_t e = 0u; e < static_cast<uint32_t>(emitters.Size()); ++e) {
                const vfx::EmitterDesc& ed = emitters[e].desc;
                for (uint32_t o = 0u; o < ed.outputCount && o < vfx::kMaxOutputsPerEmitter; ++o) {
                    VfxOutputBindingSpec sp{};
                    sp.instanceGeneration = instGen;
                    sp.emitterIndex = e;
                    sp.outputIndex = o;
                    sp.baseConfig = ed.outputs[o];
                    if (e < static_cast<uint32_t>(keyTable.Size()) && o < keyTable[e].outputCount) {
                        sp.resourceKeys = keyTable[e].outputs[o];
                    } else {
                        (void)sp.resourceKeys.textureKey.TrySet(
                            ed.outputs[o].type == vfx::OutputType::CanvasTrail ? StringView("trail")
                                                                               : StringView("particle"));
                        (void)sp.resourceKeys.pipelineKey.TrySet(
                            ed.outputs[o].type == vfx::OutputType::CanvasTrail ? StringView("mesh")
                                                                               : StringView("quad"));
                    }
                    if (!specs.TryPushBack(sp)) {
                        return Result<void>::Failure(
                            MakeRuntimeError(ErrorCode::OutOfMemory, "VFX output spec push failed", 65u));
                    }
                }
            }
        } else if (hasLoadedVfxEmitter && loadedVfxEmitter.IsValid()) {
            const vfx::EmitterDesc& ed = loadedVfxEmitter.compiled.desc;
            for (uint32_t o = 0u; o < ed.outputCount && o < vfx::kMaxOutputsPerEmitter; ++o) {
                VfxOutputBindingSpec sp{};
                sp.instanceGeneration = instGen;
                sp.emitterIndex = 0u;
                sp.outputIndex = o;
                sp.baseConfig = ed.outputs[o];
                if (o < loadedVfxEmitter.outputKeyCount) {
                    sp.resourceKeys = loadedVfxEmitter.outputKeys[o];
                } else {
                    (void)sp.resourceKeys.textureKey.TrySet(
                        ed.outputs[o].type == vfx::OutputType::CanvasTrail ? StringView("trail")
                                                                           : StringView("particle"));
                    (void)sp.resourceKeys.pipelineKey.TrySet(
                        ed.outputs[o].type == vfx::OutputType::CanvasTrail ? StringView("mesh")
                                                                           : StringView("quad"));
                }
                if (!specs.TryPushBack(sp)) {
                    return Result<void>::Failure(
                        MakeRuntimeError(ErrorCode::OutOfMemory, "VFX output spec push failed", 65u));
                }
            }
        } else {
            // Default built-in 2-output trail + quad emitter.
            for (uint32_t o = 0u; o < 2u; ++o) {
                VfxOutputBindingSpec sp{};
                sp.instanceGeneration = instGen;
                sp.emitterIndex = 0u;
                sp.outputIndex = o;
                sp.baseConfig.type = (o == 0u) ? vfx::OutputType::CanvasTrail : vfx::OutputType::CanvasQuad;
                (void)sp.resourceKeys.textureKey.TrySet(o == 0u ? StringView("trail") : StringView("particle"));
                (void)sp.resourceKeys.pipelineKey.TrySet(o == 0u ? StringView("mesh") : StringView("quad"));
                if (!specs.TryPushBack(sp)) {
                    return Result<void>::Failure(
                        MakeRuntimeError(ErrorCode::OutOfMemory, "VFX default spec push failed", 65u));
                }
            }
        }
    }

    struct ResolverCtx {
        const Renderer2D* renderer = nullptr;
        bool failOnPipeline = false;
        uint32_t pipelineCalls = 0u;
        uint32_t totalExpectedPipelines = 0u;
    } rctx{&renderer, honorFaultInjection && failNextVfxRebuildForTest, 0u,
           2u + static_cast<uint32_t>(specs.Size())};

    VfxOutputDeviceResolver resolver{};
    resolver.userData = &rctx;
    resolver.resolveTexture = [](void* ud, StringView key, vfx::OutputType type) noexcept -> Result<rhi::TextureHandle> {
        const auto* rc = static_cast<const ResolverCtx*>(ud);
        rhi::TextureHandle h =
            !key.IsEmpty() ? ResolveRuntimeVfxTexture(const_cast<Renderer2D*>(rc->renderer), key)
                           : (type == vfx::OutputType::CanvasTrail ? rc->renderer->TrailTexture()
                                                                   : rc->renderer->ParticleTexture());
        if (!h.IsValid()) {
            return Result<rhi::TextureHandle>::Failure(
                MakeRuntimeError(ErrorCode::InvalidHandle, "VFX texture resolve failed", 66u));
        }
        return Result<rhi::TextureHandle>::Success(h);
    };
    resolver.resolveSampler = [](void* ud, StringView key, vfx::OutputType) noexcept -> Result<rhi::SamplerHandle> {
        const auto* rc = static_cast<const ResolverCtx*>(ud);
        const rhi::SamplerHandle h = ResolveRuntimeVfxSampler(const_cast<Renderer2D*>(rc->renderer), key);
        if (!h.IsValid()) {
            return Result<rhi::SamplerHandle>::Failure(
                MakeRuntimeError(ErrorCode::InvalidHandle, "VFX sampler resolve failed", 67u));
        }
        return Result<rhi::SamplerHandle>::Success(h);
    };
    resolver.resolvePipeline = [](void* ud, StringView key,
                                  vfx::OutputType type) noexcept -> Result<rhi::RenderPipelineHandle> {
        auto* rc = static_cast<ResolverCtx*>(ud);
        ++rc->pipelineCalls;
        if (rc->failOnPipeline && rc->pipelineCalls >= rc->totalExpectedPipelines) {
            return Result<rhi::RenderPipelineHandle>::Failure(
                MakeRuntimeError(ErrorCode::InternalError, "injected VFX final pipeline rebuild failure", 68u));
        }
        rhi::RenderPipelineHandle h{};
        if (!key.IsEmpty()) {
            h = ResolveRuntimeVfxPipeline(const_cast<Renderer2D*>(rc->renderer), key);
        } else {
            h = (type == vfx::OutputType::CanvasTrail) ? rc->renderer->MeshAlphaPipeline()
                                                       : rc->renderer->QuadAlphaPipeline();
        }
        if (!h.IsValid()) {
            return Result<rhi::RenderPipelineHandle>::Failure(
                MakeRuntimeError(ErrorCode::InvalidHandle, "VFX pipeline resolve failed", 68u));
        }
        return Result<rhi::RenderPipelineHandle>::Success(h);
    };

    Result<void> st = vfxOutputSet.StageRebuild(nextGen, fb, specs.AsSpan(), resolver);
    if (honorFaultInjection && failNextVfxRebuildForTest) {
        failNextVfxRebuildForTest = false;
    }
    if (st.IsErr()) {
        lastVfxRenderStats.outputState = static_cast<VfxOutputState>(static_cast<uint8_t>(vfxOutputSet.State()));
        return st;
    }
    Result<void> cm = vfxOutputSet.CommitRebuildAtFrameBoundary(&vfxSystem);
    lastVfxRenderStats.outputState = static_cast<VfxOutputState>(static_cast<uint8_t>(vfxOutputSet.State()));
    lastVfxRenderStats.activeDeviceGeneration = vfxOutputSet.ActiveDeviceGeneration();
    lastVfxRenderStats.bindingCount = static_cast<uint32_t>(vfxOutputSet.ActiveBindings().Size());
    lastVfxRenderStats.isMultiEmitterEffect = hasLoadedVfxEffect && loadedVfxEffect.IsValid();
    lastVfxRenderStats.emitterCount =
        lastVfxRenderStats.isMultiEmitterEffect
            ? static_cast<uint32_t>(loadedVfxEffect.Compiled().Emitters().Size())
            : 1u;
    return cm;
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
            Vec2 pos{};
            float rot = 0.0f;
            Vec2 scale{1.0f, 1.0f};
            if (const auto* node = sw->Tree().Get(eh)) {
                if (node->parent.IsValid() && pool.IsAlive(node->parent)) {
                    pu = sw->Id(node->parent);
                }
                DecomposeTransform(node->local, pos, rot, scale);
            }
            h.U64(pu.high);
            h.U64(pu.low);
            h.U32(mc != nullptr ? mc->kind : 0u);
            h.U32(mc != nullptr ? mc->flags : 0u);
            h.F32(pos.x);
            h.F32(pos.y);
            const EntityPropsComponent* pr = sw->GetEntityProps(eh);
            const Sprite2DComponent* sp = sw->GetSprite2D(eh);
            h.F32(pr != nullptr ? pr->velocity.x : 0.0f);
            h.F32(pr != nullptr ? pr->velocity.y : 0.0f);
            h.F32(sp != nullptr ? sp->size.x : (pr != nullptr ? pr->width : 24.0f));
            h.F32(sp != nullptr ? sp->size.y : (pr != nullptr ? pr->height : 24.0f));
            h.F32(rot);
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
    if (outTrans.vfxHandle.IsValid()) {
        CancelCandidateVfx(outTrans.vfxHandle);
    }
    outTrans.Reset();
    outTrans.meta = candidateMetaIn;
    outTrans.restoredVfxSteps = restoredVfxSteps;
    CopyUtf8(outTrans.prevLocale, sizeof(outTrans.prevLocale), StringView(meta.activeLocale));

    // Capture restorable script backup before touching scriptHost.
    if (!worldQuarantined && scriptHost != nullptr && scriptHost->CurrentVersion() > 0u) {
        Result<void> exp = scriptHost->ExportState(
            Span<ScriptFieldKV>(outTrans.prevScriptFields, kMaxScriptFields), outTrans.prevScriptFieldCount);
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
            r = scriptHost->ExportState(
                Span<ScriptFieldKV>(outTrans.meta.scriptFields, kMaxScriptFields), outTrans.meta.scriptFieldCount);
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

    if (switchLocaleNow && loc && outTrans.meta.activeLocale[0] != '\0' &&
        StringView(outTrans.meta.activeLocale) != StringView(outTrans.prevLocale)) {
        r = SwitchLocaleTransactional(StringView(outTrans.meta.activeLocale));
        if (r.IsErr()) {
            AbortCandidateWorldTransition(outTrans, r.GetError());
            return r;
        }
        outTrans.localeChanged = true;
    }

    // Prepare isolated camera copy (never mutates live camera until commit!).
    outTrans.cameraCopy = camera;
    camera::Camera2DState nextCamState{};
    nextCamState.position = Vec2(outTrans.meta.cameraX, outTrans.meta.cameraY);
    nextCamState.zoom = outTrans.meta.cameraZoom > 0.0f ? outTrans.meta.cameraZoom : 1.0f;
    nextCamState.rotation = outTrans.meta.cameraRotation;
    r = outTrans.cameraCopy.SetCameraState(kPrimaryViewportId, nextCamState);
    if (r.IsOk()) {
        r = outTrans.cameraCopy.TeleportCamera(kPrimaryViewportId, nextCamState.position);
    }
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
    r = SpawnCandidateVfx(nextSceneKey, vfxAnchor.x, vfxAnchor.y, outTrans.vfxHandle);
    if (r.IsErr()) {
        candidateVisibilityValid = false;
        AbortCandidateWorldTransition(outTrans, r.GetError());
        return r;
    }

    outTrans.scene = std::move(candScene);
    outTrans.active = true;
    return Result<void>::Success();
}

void Runtime2DAppImpl::CommitCandidateWorldTransitionNoFail(CandidateWorldTransition& trans,
                                                            bool clearHeldInput) noexcept {
    if (!trans.active || !worldManager || !trans.scene) {
        return;
    }
    Result<WorldKey> replaced = worldManager->Replace(activeWorldKey, trans.scene);
    if (replaced.IsErr()) {
        AbortCandidateWorldTransition(trans, replaced.GetError());
        EnterWorldQuarantine(replaced.GetError(), replaced.GetError());
        return;
    }
    activeWorldKey = replaced.Value();
    ++worldDataVersion;

    CommitCandidateVfx(activeWorldKey, trans.vfxHandle, trans.restoredVfxSteps);
    trans.vfxHandle = vfx::EffectInstanceHandle{};
    camera = trans.cameraCopy;
    meta = trans.meta;
    ClearWorldQuarantine();
    DiscardRolledBackInputCandidate();
    CancelHudPress();
    ClearBufferedUiActions();
    if (hostServices) {
        hostServices->asyncQueue.SetOwner(runtimeSessionId, activeWorldKey, worldDataVersion, true);
    }
    if (trans.uiTx.active) {
        Result<void> uiCommit = CommitStagedUiTransaction(trans.uiTx, meta);
        if (uiCommit.IsErr()) {
            EnterWorldQuarantine(uiCommit.GetError(), uiCommit.GetError());
            trans.Reset();
            return;
        }
    }
#if defined(NOVA_RUNTIME2D_HAS_UI) && (NOVA_RUNTIME2D_HAS_UI == 1)
    OnWindowWorldChanged();
    if (uiEnabled && uiWindowStack.IsInitialized()) {
        (void)uiWindowStack.DrainActionEvents(Span<ui::UiActionEvent>(uiActionScratch, kMaxBufferedUiActions));
        uiWindowStack.BeginStep(meta.simTick + 1u);
    }
#endif
    if (clearHeldInput && input.IsInitialized() && input.AnyActionHeld()) {
        (void)input.OnFocusLost();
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
    if (trans.vfxHandle.IsValid()) {
        CancelCandidateVfx(trans.vfxHandle);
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
        (void)SwitchLocaleTransactional(StringView(trans.prevLocale));
    }
    trans.Reset();
}

Result<void> Runtime2DAppImpl::LoadLevelTransactional(uint32_t levelId, StringView sceneName) noexcept {
    // Export must succeed before invoking a caller's OnReset hook, whose side effects
    // cannot be rolled back. A quarantined host may only recover through a clean reset.
    if (!worldQuarantined && scriptHost != nullptr && scriptHost->CurrentVersion() > 0u) {
        uint32_t count = 0u;
        const Result<void> backup = scriptHost->ExportState(
            Span<ScriptFieldKV>(stagedTransition.prevScriptFields, kMaxScriptFields), count);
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
    CommitCandidateWorldTransitionNoFail(stagedTransition, false);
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
    stepScriptMutated = stagedTransition.scriptMutated;
    candidateMeta = stagedTransition.meta;
    stepWasRestart = true;
    return Result<void>::Success();
}

Result<void> Runtime2DAppImpl::ApplyWorldSnapshotTransactional(const WorldSnapshotData& candidate,
                                                               bool clearHeldInput) noexcept {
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
    CommitCandidateWorldTransitionNoFail(stagedTransition, clearHeldInput);
    return Result<void>::Success();
}

// ============================================================================
// Kernel Fixed-Step Stages & ADR-0018 Lightweight Infallible Atomic Commit
// ============================================================================

void Runtime2DAppImpl::OnFixedStepCommit(uint64_t /*committedTick*/) noexcept {
    if (!stepActive) {
        return;
    }
    stagedStepUiActionCount = 0u;
    stepUiActionsStaged = false;

    if (stepWasRestart) {
        CommitCandidateWorldTransitionNoFail(stagedTransition, false);
        if (stepInputBegun) {
            (void)input.CommitStep(stepInputTick);
            stepInputBegun = false;
        }
        ++committedStepCount;
        stepActive = false;
        stepWasRestart = false;
        stepHasScriptBackup = false;
        stepScriptMutated = false;
        stepSceneSynced = false;
        stepCameraStepped = false;
        stepVfxPrepared = false;
        stepLocaleChanged = false;
        candidateVisibilityValid = false;
        return;
    }

    if (scriptWorldCtx && scriptWorldCtx->PreparedUiTx().active) {
        Result<void> uiCommit = CommitStagedUiTransaction(scriptWorldCtx->PreparedUiTx(), candidateMeta);
        if (uiCommit.IsErr()) {
            EnterWorldQuarantine(uiCommit.GetError(), uiCommit.GetError());
            RollbackStagedPresentationCommands();
            if (stepVfxPrepared) {
                vfxSystem.DiscardPreparedStep();
                stepVfxPrepared = false;
            }
            if (stepInputBegun) {
                (void)input.RollbackStep(stepInputTick);
                stepInputBegun = false;
            }
            candidateVisibilityValid = false;
            candidateMeta = meta;
            candidateScriptOut = ScriptTickOutput{};
            stepActive = false;
            stepHasScriptBackup = false;
            stepScriptMutated = false;
            stepSceneSynced = false;
            stepCameraStepped = false;
            stepLocaleChanged = false;
            stepWasRestart = false;
            return;
        }
    }

    // ADR-0018 strictly infallible zero-alloc O(1) VFX commit (prepared in FixedSimulate!).
    if (stepVfxPrepared) {
        if (vfxSystem.CommitPreparedStep()) {
            ++candidateMeta.vfxStepCount;
        }
        stepVfxPrepared = false;
    }

    if (stepInputBegun) {
        (void)input.CommitStep(stepInputTick);
        stepInputBegun = false;
    }

    meta = candidateMeta;
    lastScriptOut = candidateScriptOut;
    CommitStagedPresentationCommands(meta.simTick);

#if defined(NOVA_RUNTIME2D_HAS_UI) && (NOVA_RUNTIME2D_HAS_UI == 1)
    if (uiEnabled && uiWindowStack.IsInitialized()) {
        uiWindowStack.BeginStep(meta.simTick + 1u);
    }
#endif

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

    if (stepVfxPrepared) {
        vfxSystem.DiscardPreparedStep();
        stepVfxPrepared = false;
    }
    RollbackStagedPresentationCommands();

    if (stagedTransition.active || stagedTransition.vfxHandle.IsValid() || stagedTransition.scene) {
        AbortCandidateWorldTransition(stagedTransition, lastStepError);
    }

    if (stepCameraStepped) {
        camera = stepCameraBackup;
        stepCameraStepped = false;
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
    if (result && (ctx.StagedSceneOps().Size() || ctx.StagedVfxEvents().Size() || ctx.HasCameraRequest())) {
        result = MakeRuntimeError(ErrorCode::InvalidState, "paused UI cannot submit gameplay operations", 23u);
    }
    if (!result) {
        ctx.Unbind();
        return result;
    }

    // Each stack/locale operation commits independently. Never apply a prefix, or silently
    // discard UI commands on a world transition. One UI operation may accompany pause/resume.
    const bool replaceWorld = ctx.HasRestartRequest() || ctx.HasLevelSwitchRequest();
    if (ctx.StagedUiOps().Size() > (replaceWorld ? 0u : 1u)) {
        ctx.Unbind();
        return MakeRuntimeError(ErrorCode::InvalidState, "paused UI requires a single atomic operation", 23u);
    }
    if (replaceWorld) {
        // ResetWorld reuses the same adapter. Freeze the request and unbind before entering it.
        const uint32_t level = ctx.HasRestartRequest() ? meta.levelId : ctx.RequestedLevelId();
        char sceneName[48]{};
        CopyUtf8(sceneName, sizeof(sceneName), ctx.HasRestartRequest() ? StringView(meta.sceneName)
                                                                     : ctx.RequestedSceneName());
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
    if (result && ctx.HasPauseRequest()) {
        pendingPauseRequest = true;
        pendingPauseValue = ctx.RequestedPaused();
    }
    ctx.Unbind();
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

    stepActive = true;
    stepHasScriptBackup = false;
    stepScriptMutated = false;
    stepInputBegun = false;
    stepSceneSynced = false;
    stepCameraStepped = false;
    stepVfxPrepared = false;
    stepLocaleChanged = false;
    stepWasRestart = false;
    candidateVisibilityValid = false;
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
            scriptHost->ExportState(Span<ScriptFieldKV>(stepScriptBackup, kMaxScriptFields), stepScriptBackupCount);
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
        const Result<void> captured = sw->CapturePrevTransforms();
        if (captured.IsErr()) {
            AbortStepInStage(captured.GetError(), StringView("Runtime2D.Scene"), StringView("rt.prev_capture_error"));
            return;
        }
        stepSceneSynced = true;
    }

#if defined(NOVA_RUNTIME2D_HAS_UI) && (NOVA_RUNTIME2D_HAS_UI == 1)
    if (pendingUiActionCount == 0u && uiEnabled && uiWindowStack.IsInitialized()) {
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

    stepInputTick = input.Router().Tick() + 1u;
    Result<const input::ActionFrame*> begun = input.BeginStep(stepInputTick);
    if (begun.IsErr()) {
        AbortStepInStage(begun.GetError(), StringView("Runtime2D.Input"), StringView("rt.input_step_error"));
        return;
    }
    stepInputBegun = true;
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

        if (scriptWorldCtx->HasLevelSwitchRequest()) {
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

        Result<void> scriptRes = scriptHost->Step(sin, candidateScriptOut);
        if (scriptRes.IsErr()) {
            candidateScriptOut = ScriptTickOutput{};
            AbortStepInStage(scriptRes.GetError(), StringView("Runtime2D.Script"), StringView("rt.script_error"),
                             scriptHost->LastDiagnostic());
            return;
        }
        stepScriptMutated = true;
        candidateMeta.scriptVersion = candidateScriptOut.scriptVersion;
        uint32_t sfCount = 0u;
        Result<void> expRes =
            scriptHost->ExportState(Span<ScriptFieldKV>(candidateMeta.scriptFields, kMaxScriptFields), sfCount);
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
        stepCameraStepped = true;
    }
}

void Runtime2DAppImpl::FixedSimulate(float dt) noexcept {
    if (hasStepError || !stepActive || stepWasRestart) {
        return;
    }
    if (!stepCameraStepped) {
        stepCameraBackup = camera;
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
    Result<void> prepVfx = vfxSystem.PrepareFixedStep(candidateMeta.simTick, dt);
    if (prepVfx.IsErr()) {
        AbortStepInStage(prepVfx.GetError(), StringView("Runtime2D.Vfx"), StringView("rt.vfx_step_error"));
        return;
    }
    stepVfxPrepared = true;
}

Result<void> Runtime2DAppImpl::PreflightStagedPresentationCommands(
    const internal::ScriptWorldContextAdapter& ctx) noexcept {
    const Span<const ScriptPresentationCmd> cmds = ctx.StagedPresentationCommands();
    if (cmds.IsEmpty()) {
        return Result<void>::Success();
    }
    Result<internal::LivePresentationBundle*> ready = EnsureLivePresentationReady();
    if (ready.IsErr()) {
        return ready.GetError();
    }
    auto& b = *ready.Value();
    b.stagedStepCmds.Clear();
    b.stagedAssemblyCmds.Clear();
    if (!b.stagedStepCmds.Reserve(cmds.Size()) || !b.stagedAssemblyCmds.Reserve(cmds.Size())) {
        return Result<void>::Failure(
            MakeRuntimeError(ErrorCode::OutOfMemory, "staged presentation buffer reserve failed", 130u));
    }

    const uint64_t worldKey = activeWorldKey != 0u ? activeWorldKey : 1u;
    const bool hasNonEmptyCatalog =
        b.assemblySession.ActiveMountEpoch() > 0u && !b.assemblySession.IsExplicitEmptyCatalog();

    for (size_t i = 0u; i < cmds.Size(); ++i) {
        const ScriptPresentationCmd& cmd = cmds[i];
        const uint32_t op1 = static_cast<uint32_t>(i + 1u);

        if (cmd.opcode == ScriptUnifiedOpCode::PresEffectPlay && hasNonEmptyCatalog) {
            bool foundNef1 = false;
            for (size_t p = 0u; p < b.decodedNef1Guids.Size(); ++p) {
                if (b.decodedNef1Guids.Data()[p] == cmd.assetGuid) {
                    foundNef1 = true;
                    break;
                }
            }
            if (!foundNef1) {
                b.stagedStepCmds.Clear();
                b.stagedAssemblyCmds.Clear();
                return Result<void>::Failure(
                    MakeRuntimeError(ErrorCode::NotFound, "PresEffectPlay assetGuid not in active NPAC catalog", op1));
            }
        }

        presentation::StagedPresentationCommand ac{};
        const ScriptOpBudgetDomain dom = GetUnifiedOpBudgetDomain(cmd.opcode);
        if (dom == ScriptOpBudgetDomain::Scene) {
            ac.kind = presentation::StagedCommandKind::Scene;
        } else if (dom == ScriptOpBudgetDomain::Ui) {
            ac.kind = presentation::StagedCommandKind::Ui;
        } else if (dom == ScriptOpBudgetDomain::Vfx) {
            ac.kind = presentation::StagedCommandKind::Vfx;
        } else {
            ac.kind = presentation::StagedCommandKind::Camera;
        }
        ac.targetWorldKey = worldKey;
        ac.localSlot = cmd.targetLocalRef != 0u ? cmd.targetLocalRef : op1;
        ac.assetGuid = presentation::AssetGuid64{cmd.assetGuid};
        ac.assetVariant = 0u;
        ac.requiresDeclaredAsset = (cmd.opcode == ScriptUnifiedOpCode::PresEffectPlay && hasNonEmptyCatalog);
        ac.payloadHash32 = static_cast<uint32_t>(Hash64(&cmd, sizeof(cmd), static_cast<uint64_t>(op1)));

        if (!b.stagedStepCmds.TryPushBack(cmd) || !b.stagedAssemblyCmds.TryPushBack(ac)) {
            b.stagedStepCmds.Clear();
            b.stagedAssemblyCmds.Clear();
            return Result<void>::Failure(
                MakeRuntimeError(ErrorCode::OutOfMemory, "staged presentation push OOM", op1));
        }
    }
    return Result<void>::Success();
}

void Runtime2DAppImpl::CommitStagedPresentationCommands(uint64_t committedTick) noexcept {
    if (!livePresentation.bundle) {
        return;
    }
    auto& b = *livePresentation.bundle;
    (void)b.clockController.CommitFixedStep();
    if (b.stagedStepCmds.IsEmpty()) {
        return;
    }

    namespace pc = nova::presentation::contract;

    const uint64_t worldKey = activeWorldKey != 0u ? activeWorldKey : 1u;
    const uint64_t effectiveTick = committedTick > 0u ? committedTick : 1u;

    auto mapNonOkContractError = [](ErrorCode code) noexcept -> pc::ContractError {
        const pc::ContractError ce = ErrorCodeToContractError(code);
        return (ce != pc::ContractError::Ok) ? ce : pc::ContractError::InternalError;
    };

    // Protected receipt recording: always store into the FIRST free slot; NEVER overwrite an active
    // unacknowledged receipt (TD-027 / P1-03).
    auto recordReceipt = [&](const pc::CommandReceipt& rcpt) noexcept {
        for (size_t s = 0u; s < b.receiptActive.Size(); ++s) {
            if (!b.receiptActive[s]) {
                b.receipts[s] = rcpt;
                b.receiptActive[s] = true;
                return;
            }
        }
        ++b.receiptOverflowRejected;
    };

    Result<presentation::BatchCommitReceipt> batchRes = b.assemblySession.CommitFixedStepBatch(
        runtimeSessionId, worldKey, effectiveTick, b.stagedAssemblyCmds.AsSpan(), false);
    if (batchRes.IsErr()) {
        const pc::ContractError batchErr = mapNonOkContractError(batchRes.Code());
        for (size_t i = 0u; i < b.stagedStepCmds.Size(); ++i) {
            pc::CommandReceipt rcpt{};
            rcpt.requestId = b.nextRequestId++;
            rcpt.session = runtimeSessionId;
            rcpt.world.raw = worldKey;
            rcpt.programVersion = meta.scriptVersion;
            rcpt.opOrdinal = static_cast<uint32_t>(i + 1u);
            rcpt.status = pc::ReceiptStatus::Failed;
            rcpt.domain = pc::RequestDomain::FixedStep;
            rcpt.errorCode = batchErr;
            recordReceipt(rcpt);
        }
        b.stagedStepCmds.Clear();
        b.stagedAssemblyCmds.Clear();
        return;
    }

    ++b.committedBatches;
    b.committedOps += static_cast<uint64_t>(b.stagedStepCmds.Size());
    (void)b.assemblySession.ConsumePendingPresentationFacts(false);

    vfx::VfxInjectedCapabilities vfxCaps{};
    if (device != nullptr) {
        vfxCaps.deviceCaps = device->GetCaps();
    }

    uint32_t batchCreatedRef = 0u;

    for (size_t i = 0u; i < b.stagedStepCmds.Size(); ++i) {
        const ScriptPresentationCmd& cmd = b.stagedStepCmds.Data()[i];
        const uint32_t op1 = static_cast<uint32_t>(i + 1u);
        if (UnifiedOpCreatesLocalRef(cmd.opcode)) {
            ++batchCreatedRef;
        }

        // Fail-closed receipt default (TD-026 / P1-02): only real verified execution sets Published/Ok.
        pc::CommandReceipt rcpt{};
        rcpt.requestId = b.nextRequestId++;
        rcpt.session = runtimeSessionId;
        rcpt.world.raw = worldKey;
        rcpt.programVersion = meta.scriptVersion;
        rcpt.opOrdinal = op1;
        rcpt.status = pc::ReceiptStatus::Failed;
        rcpt.domain = pc::RequestDomain::FixedStep;
        rcpt.errorCode = pc::ContractError::UnsupportedPlatform;

        switch (cmd.opcode) {
            case ScriptUnifiedOpCode::PresPrefabInstantiate: {
                if (!b.presentationScene) {
                    rcpt.errorCode = pc::ContractError::InvalidState;
                    break;
                }
                EntityUUID uuid{cmd.uuidHigh, cmd.uuidLow};
                Transform2D tr = ComposeTransform2D(Vec2(cmd.f0, cmd.f1), 0.0f, Vec2(cmd.f2, cmd.f3));
                scene::SceneCommand sc = scene::SceneCommand::MakeSpawn(allocator, uuid, op1, tr, op1, true, true);
                scene::BatchCommitReceipt sceneRcpt(allocator);
                Result<void> sr = b.presentationScene->CommitBatch(Span<const scene::SceneCommand>(&sc, 1u), &sceneRcpt);
                if (sr.IsOk()) {
                    const EntityRef ent = sceneRcpt.FindEntity(op1);
                    const uint32_t entSlot = ent.local.IsValid() ? (ent.local.Index() + 1u) : batchCreatedRef;
                    const uint32_t entGen =
                        (ent.local.IsValid() && ent.local.Generation() != 0u) ? ent.local.Generation() : 1u;
                    rcpt.status = pc::ReceiptStatus::Published;
                    rcpt.errorCode = pc::ContractError::Ok;
                    rcpt.resultHandle = pc::PresentationHandle{runtimeSessionId, pc::WorldKey{worldKey}, entSlot,
                                                               entGen, 1u, pc::ObjectKind::Entity, 0u};
                } else {
                    rcpt.errorCode = mapNonOkContractError(sr.Code());
                }
                break;
            }
            case ScriptUnifiedOpCode::PresTweenSequence: {
                // Reclaim finished/failed tracked tween slots before checking capacity.
                size_t freeTweenIdx = b.activeTweens.Size();
                for (size_t ti = 0u; ti < b.activeTweens.Size(); ++ti) {
                    auto& rec = b.activeTweens[ti];
                    if (rec.active) {
                        if (rec.handle.IsValid()) {
                            if (!b.tweenEngine.IsAlive(rec.handle)) {
                                rec = internal::LiveTweenRecord{};
                            }
                        } else {
                            const tween::ResolveResult rr = b.tweenEngine.Resolve(rec.ticket);
                            if (rr.status == tween::ResolveStatus::Succeeded && rr.handle.IsValid()) {
                                rec.handle = rr.handle;
                                if (!b.tweenEngine.IsAlive(rec.handle)) {
                                    rec = internal::LiveTweenRecord{};
                                }
                            } else if (rr.status == tween::ResolveStatus::Failed ||
                                       rr.status == tween::ResolveStatus::NotFound) {
                                rec = internal::LiveTweenRecord{};
                            }
                        }
                    }
                    if (!rec.active && freeTweenIdx == b.activeTweens.Size()) {
                        freeTweenIdx = ti;
                    }
                }
                if (freeTweenIdx >= b.activeTweens.Size()) {
                    rcpt.errorCode = pc::ContractError::OutOfCapacity;
                    break;
                }

                tween::PropertyBindingKey key{};
                key.target.entityHandleRaw = cmd.targetLocalRef != 0u ? static_cast<uint64_t>(cmd.targetLocalRef) : 1u;
                key.target.componentStableKey = cmd.keyA != 0u ? cmd.keyA : 1u;
                key.target.leaseGeneration = 1u;
                key.fieldId = static_cast<uint32_t>(cmd.keyB & UINT64_C(0xFFFFFFFF));
                key.layoutGeneration = 1u;
                key.channelMask = 0x1u;
                key.valueType = tween::PropertyValueType::Scalar;

                const ErrorCode slotErr = b.tweenPropertyBridge.EnsureSlot(key, tween::PropertyValue::Scalar(cmd.f0));
                if (slotErr != ErrorCode::Ok) {
                    rcpt.errorCode = mapNonOkContractError(slotErr);
                    break;
                }
                const tween::TimeDomain dom =
                    (cmd.u32A == static_cast<uint32_t>(pc::ClockDomain::UiUnscaled))
                        ? tween::TimeDomain::UiUnscaled
                        : tween::TimeDomain::WorldVisual;
                tween::TweenPlanBuilder builder(allocator, dom, tween::LoopMode::Once, 1u);
                tween::TimeNs durNs = tween::MillisecondsToNs(250);
                if (cmd.f2 > 0.0f) {
                    if (!tween::CheckedSecondsToNs(static_cast<double>(cmd.f2), durNs)) {
                        rcpt.errorCode = pc::ContractError::InvalidArgument;
                        break;
                    }
                }
                const tween::TweenSegmentSpec seg = tween::TweenSegmentSpec::FromTo(
                    key, tween::PropertyValue::Scalar(cmd.f0), tween::PropertyValue::Scalar(cmd.f1), durNs,
                    tween::EaseType::Linear, 0);
                Result<void> appRes = builder.Append(seg);
                if (appRes.IsErr()) {
                    rcpt.errorCode = mapNonOkContractError(appRes.Code());
                    break;
                }
                tween::TweenPlan plan(allocator);
                tween::PlanLimits pl{};
                Result<void> sealRes = builder.Seal(pl, plan);
                if (sealRes.IsErr()) {
                    rcpt.errorCode = mapNonOkContractError(sealRes.Code());
                    break;
                }
                tween::SubmitOptions opts{};
                opts.conflictPolicy = tween::ConflictPolicy::Replace;
                opts.scopeId = b.nextTweenScopeId++;
                opts.ownerTarget = key.target;
                Result<tween::RequestTicket> submitRes = b.tweenEngine.Submit(plan, opts);
                if (submitRes.IsErr()) {
                    rcpt.errorCode = mapNonOkContractError(submitRes.Code());
                    break;
                }
                const uint64_t instId = b.nextTweenInstanceId++;
                internal::LiveTweenRecord& rec = b.activeTweens[freeTweenIdx];
                rec = internal::LiveTweenRecord{};
                rec.active = true;
                rec.worldKey = worldKey;
                rec.createdBatchTick = effectiveTick;
                rec.localRef = batchCreatedRef;
                rec.instanceId = instId;
                rec.ticket = submitRes.Value();
                rcpt.status = pc::ReceiptStatus::Published;
                rcpt.errorCode = pc::ContractError::Ok;
                rcpt.resultHandle = pc::PresentationHandle{runtimeSessionId, pc::WorldKey{worldKey},
                                                           static_cast<uint32_t>(instId), 1u, 1u,
                                                           pc::ObjectKind::TweenInstance, 0u};
                break;
            }
            case ScriptUnifiedOpCode::PresTweenControl: {
                // Aligned with script_world_api.hpp & script_bridge_das.cpp:
                // cmd.u32A = playGen, cmd.u32B = action (0=Pause, 1=Seek, 2=Stop, 3=Complete), cmd.f3 = seekSec.
                internal::LiveTweenRecord* foundRec = nullptr;
                if (cmd.keyA != 0u) {
                    for (size_t ti = 0u; ti < b.activeTweens.Size(); ++ti) {
                        auto& rec = b.activeTweens[ti];
                        if (rec.active && rec.worldKey == worldKey && rec.instanceId == cmd.keyA) {
                            foundRec = &rec;
                            break;
                        }
                    }
                } else {
                    for (size_t ti = 0u; ti < b.activeTweens.Size(); ++ti) {
                        auto& rec = b.activeTweens[ti];
                        if (rec.active && rec.worldKey == worldKey && rec.createdBatchTick == effectiveTick &&
                            rec.localRef == cmd.targetLocalRef) {
                            foundRec = &rec;
                            break;
                        }
                    }
                    if (foundRec == nullptr && cmd.targetLocalRef != 0u) {
                        const uint64_t targetId = static_cast<uint64_t>(cmd.targetLocalRef);
                        for (size_t ti = 0u; ti < b.activeTweens.Size(); ++ti) {
                            auto& rec = b.activeTweens[ti];
                            if (rec.active && rec.worldKey == worldKey && rec.instanceId == targetId) {
                                foundRec = &rec;
                                break;
                            }
                        }
                    }
                }
                if (foundRec == nullptr) {
                    rcpt.errorCode = pc::ContractError::NotFound;
                    break;
                }
                if (!foundRec->handle.IsValid()) {
                    const tween::ResolveResult rr = b.tweenEngine.Resolve(foundRec->ticket);
                    if (rr.status == tween::ResolveStatus::Succeeded && rr.handle.IsValid()) {
                        foundRec->handle = rr.handle;
                    } else if (rr.status == tween::ResolveStatus::Failed) {
                        foundRec->active = false;
                        rcpt.errorCode = mapNonOkContractError(rr.error.code);
                        break;
                    } else if (rr.status == tween::ResolveStatus::NotFound) {
                        foundRec->active = false;
                        rcpt.errorCode = pc::ContractError::NotFound;
                        break;
                    } else {
                        rcpt.errorCode = pc::ContractError::InvalidState;
                        break;
                    }
                }
                if (cmd.u32A != 0u && cmd.u32A != foundRec->handle.playGeneration) {
                    rcpt.errorCode = pc::ContractError::StaleLease;
                    break;
                }
                Result<void> ctrlRes = Result<void>::Failure(
                    MakeRuntimeError(ErrorCode::InvalidArgument, "invalid tween control action", op1));
                switch (cmd.u32B) {
                    case 0u: // SCRIPT_TWEEN_PAUSE
                        ctrlRes = b.tweenEngine.Pause(foundRec->handle);
                        break;
                    case 1u: { // SCRIPT_TWEEN_SEEK
                        tween::TimeNs seekNs = 0;
                        if (!tween::CheckedSecondsToNs(static_cast<double>(cmd.f3), seekNs)) {
                            ctrlRes = Result<void>::Failure(
                                MakeRuntimeError(ErrorCode::InvalidArgument, "invalid tween seek time", op1));
                        } else {
                            ctrlRes = b.tweenEngine.Seek(foundRec->handle, seekNs);
                        }
                        break;
                    }
                    case 2u: // SCRIPT_TWEEN_STOP
                        ctrlRes = b.tweenEngine.Stop(foundRec->handle);
                        if (ctrlRes.IsOk()) {
                            foundRec->active = false;
                        }
                        break;
                    case 3u: // SCRIPT_TWEEN_COMPLETE
                        ctrlRes = b.tweenEngine.Complete(foundRec->handle);
                        if (ctrlRes.IsOk()) {
                            foundRec->active = false;
                        }
                        break;
                    default:
                        break;
                }
                if (ctrlRes.IsOk()) {
                    rcpt.status = pc::ReceiptStatus::Published;
                    rcpt.errorCode = pc::ContractError::Ok;
                } else {
                    rcpt.errorCode = mapNonOkContractError(ctrlRes.Code());
                }
                break;
            }
            case ScriptUnifiedOpCode::PresMaterialSetParam: {
                if (cmd.keyA == 0u && cmd.keyB == 0u) {
                    rcpt.errorCode = pc::ContractError::InvalidArgument;
                    break;
                }
                const uint64_t targetRef = static_cast<uint64_t>(cmd.targetLocalRef);
                const uint64_t matKey = (cmd.keyA != 0u) ? cmd.keyA : static_cast<uint64_t>(cmd.u32A);
                const uint64_t fieldId = cmd.keyB;
                size_t matchIdx = b.materialParamOverrides.Size();
                size_t freeIdx = b.materialParamOverrides.Size();
                for (size_t mi = 0u; mi < b.materialParamOverrides.Size(); ++mi) {
                    const auto& ov = b.materialParamOverrides[mi];
                    if (ov.active && ov.worldKey == worldKey && ov.targetRef == targetRef &&
                        ov.materialKey == matKey && ov.fieldId == fieldId) {
                        matchIdx = mi;
                        break;
                    }
                    if (!ov.active && freeIdx == b.materialParamOverrides.Size()) {
                        freeIdx = mi;
                    }
                }
                const size_t dstIdx = (matchIdx < b.materialParamOverrides.Size()) ? matchIdx : freeIdx;
                if (dstIdx >= b.materialParamOverrides.Size()) {
                    rcpt.errorCode = pc::ContractError::OutOfCapacity;
                    break;
                }
                auto& dst = b.materialParamOverrides[dstIdx];
                dst.active = true;
                dst.worldKey = worldKey;
                dst.targetRef = targetRef;
                dst.materialKey = matKey;
                dst.fieldId = fieldId;
                dst.valueType = cmd.u32B;
                dst.f0 = cmd.f0;
                dst.f1 = cmd.f1;
                dst.f2 = cmd.f2;
                dst.f3 = cmd.f3;
                rcpt.status = pc::ReceiptStatus::Published;
                rcpt.errorCode = pc::ContractError::Ok;
                break;
            }
            case ScriptUnifiedOpCode::PresMaterialClearParam: {
                if (cmd.keyA == 0u && cmd.keyB == 0u) {
                    rcpt.errorCode = pc::ContractError::InvalidArgument;
                    break;
                }
                const uint64_t targetRef = static_cast<uint64_t>(cmd.targetLocalRef);
                const uint64_t matKey = (cmd.keyA != 0u) ? cmd.keyA : static_cast<uint64_t>(cmd.u32A);
                const uint64_t fieldId = cmd.keyB;
                bool cleared = false;
                for (size_t mi = 0u; mi < b.materialParamOverrides.Size(); ++mi) {
                    auto& ov = b.materialParamOverrides[mi];
                    if (ov.active && ov.worldKey == worldKey && ov.targetRef == targetRef &&
                        ov.materialKey == matKey && ov.fieldId == fieldId) {
                        ov = internal::LiveMaterialParamOverride{};
                        cleared = true;
                        break;
                    }
                }
                if (cleared) {
                    rcpt.status = pc::ReceiptStatus::Published;
                    rcpt.errorCode = pc::ContractError::Ok;
                } else {
                    rcpt.errorCode = pc::ContractError::NotFound;
                }
                break;
            }
            case ScriptUnifiedOpCode::PresUiBindImage:
            case ScriptUnifiedOpCode::PresUiBindVisual: {
                if (cmd.keyA == 0u || cmd.keyB == 0u || (cmd.assetGuid == 0u && cmd.targetLocalRef == 0u)) {
                    rcpt.errorCode = pc::ContractError::InvalidArgument;
                    break;
                }
                const uint64_t srcKey = (cmd.assetGuid != 0u) ? cmd.assetGuid : static_cast<uint64_t>(cmd.targetLocalRef);
                const uint32_t bindKind = (cmd.opcode == ScriptUnifiedOpCode::PresUiBindImage) ? 1u : 2u;
                size_t matchIdx = b.uiSlotBindings.Size();
                size_t freeIdx = b.uiSlotBindings.Size();
                for (size_t ui = 0u; ui < b.uiSlotBindings.Size(); ++ui) {
                    const auto& rec = b.uiSlotBindings[ui];
                    if (rec.active && rec.worldKey == worldKey && rec.docOrWindowKey == cmd.keyA &&
                        rec.slotKey == cmd.keyB) {
                        matchIdx = ui;
                        break;
                    }
                    if (!rec.active && freeIdx == b.uiSlotBindings.Size()) {
                        freeIdx = ui;
                    }
                }
                const size_t dstIdx = (matchIdx < b.uiSlotBindings.Size()) ? matchIdx : freeIdx;
                if (dstIdx >= b.uiSlotBindings.Size()) {
                    rcpt.errorCode = pc::ContractError::OutOfCapacity;
                    break;
                }
                auto& dst = b.uiSlotBindings[dstIdx];
                dst.active = true;
                dst.worldKey = worldKey;
                dst.docOrWindowKey = cmd.keyA;
                dst.slotKey = cmd.keyB;
                dst.sourceAssetOrTarget = srcKey;
                dst.kind = bindKind;
                rcpt.status = pc::ReceiptStatus::Published;
                rcpt.errorCode = pc::ContractError::Ok;
                break;
            }
            case ScriptUnifiedOpCode::PresUiUnbind: {
                if (cmd.keyA == 0u || cmd.keyB == 0u) {
                    rcpt.errorCode = pc::ContractError::InvalidArgument;
                    break;
                }
                bool unbound = false;
                for (size_t ui = 0u; ui < b.uiSlotBindings.Size(); ++ui) {
                    auto& rec = b.uiSlotBindings[ui];
                    if (rec.active && rec.worldKey == worldKey && rec.docOrWindowKey == cmd.keyA &&
                        rec.slotKey == cmd.keyB) {
                        rec = internal::LiveUiSlotBindingRecord{};
                        unbound = true;
                        break;
                    }
                }
                if (unbound) {
                    rcpt.status = pc::ReceiptStatus::Published;
                    rcpt.errorCode = pc::ContractError::Ok;
                } else {
                    rcpt.errorCode = pc::ContractError::NotFound;
                }
                break;
            }
            case ScriptUnifiedOpCode::PresSpriteBind: {
                if (cmd.assetGuid == 0u) {
                    rcpt.errorCode = pc::ContractError::InvalidArgument;
                    break;
                }
                nova::presentation::sprites::SpriteDrawRequest req{};
                req.image = nova::presentation::sprites::SpriteImageRef::MakeTexture(cmd.assetGuid, 0u);
                req.worldTransform = ComposeTransform2D(
                    Vec2(cmd.f0, cmd.f1), 0.0f,
                    Vec2(cmd.f2 != 0.0f ? cmd.f2 : 1.0f, cmd.f3 != 0.0f ? cmd.f3 : 1.0f));
                req.style.colorRgba = 0xFFFFFFFFu;
                req.style.sortingLayer = static_cast<int16_t>(cmd.i32A);
                req.style.orderInLayer = static_cast<int16_t>(op1);
                req.style.pipeline = renderer.QuadAlphaPipeline();
                req.style.sampler = renderer.NearestSampler();
                req.sourceOrder.creationOrder = cmd.keyA != 0u ? cmd.keyA : op1;
                req.sourceOrder.componentOrder = op1;
                bool ok = true;
                if (b.activeSpriteDraws.Size() >= b.activeSpriteDraws.Capacity()) {
                    const size_t nc = b.activeSpriteDraws.Capacity() == 0u ? 64u : b.activeSpriteDraws.Capacity() * 2u;
                    ok = b.activeSpriteDraws.Reserve(nc);
                }
                if (ok) {
                    ok = b.activeSpriteDraws.TryPushBack(req);
                }
                if (ok) {
                    rcpt.status = pc::ReceiptStatus::Published;
                    rcpt.errorCode = pc::ContractError::Ok;
                } else {
                    rcpt.errorCode = pc::ContractError::OutOfMemory;
                }
                break;
            }
            case ScriptUnifiedOpCode::PresEffectPlay: {
                Shared<vfx::Nef1Plan> foundPlan{};
                for (size_t p = 0u; p < b.decodedNef1Guids.Size() && p < b.decodedNef1Plans.Size(); ++p) {
                    if (b.decodedNef1Guids.Data()[p] == cmd.assetGuid) {
                        foundPlan = b.decodedNef1Plans.Data()[p];
                        break;
                    }
                }
                if (!foundPlan.IsValid()) {
                    rcpt.errorCode = pc::ContractError::NotFound;
                    break;
                }
                internal::ReclaimInactiveCpuVfxSlots(b);
                internal::LiveCpuVfxSlot slot{};
                slot.active = true;
                slot.worldKey = worldKey;
                slot.assetGuid = cmd.assetGuid;
                slot.createdBatchTick = effectiveTick;
                slot.localRef = batchCreatedRef;
                slot.instanceId = b.nextVfxInstanceId++;
                slot.playGeneration = b.nextVfxPlayGeneration++;
                if (b.nextVfxPlayGeneration == 0u) {
                    b.nextVfxPlayGeneration = 1u;
                }
                slot.worldScaled = (cmd.u32A != static_cast<uint32_t>(pc::ClockDomain::UiUnscaled));
                const uint64_t instId = slot.instanceId;
                const uint32_t playGen = slot.playGeneration;
                Result<void> initRes = slot.instance.Initialize(
                    allocator, foundPlan, worldKey, instId, playGen, vfx::Nef1SimMode::Auto, vfxCaps,
                    Vec2(cmd.f0, cmd.f1), 64u);
                if (initRes.IsErr()) {
                    rcpt.errorCode = mapNonOkContractError(initRes.Code());
                    break;
                }
                bool pushed = true;
                if (b.activeCpuVfx.Size() >= b.activeCpuVfx.Capacity()) {
                    const size_t nc = b.activeCpuVfx.Capacity() == 0u ? 32u : b.activeCpuVfx.Capacity() * 2u;
                    pushed = b.activeCpuVfx.Reserve(nc);
                }
                if (pushed) {
                    pushed = b.activeCpuVfx.TryPushBack(std::move(slot));
                }
                if (pushed) {
                    rcpt.status = pc::ReceiptStatus::Published;
                    rcpt.errorCode = pc::ContractError::Ok;
                    rcpt.leaseVersion = b.nef1CatalogVersion;
                    rcpt.resultHandle = pc::PresentationHandle{runtimeSessionId, pc::WorldKey{worldKey},
                                                               static_cast<uint32_t>(instId), 1u, playGen,
                                                               pc::ObjectKind::EffectInstance, 0u};
                } else {
                    rcpt.errorCode = pc::ContractError::OutOfMemory;
                }
                break;
            }
            case ScriptUnifiedOpCode::PresEffectStopEmission:
            case ScriptUnifiedOpCode::PresEffectRelease: {
                if (cmd.targetLocalRef == 0u && cmd.keyA == 0u) {
                    rcpt.errorCode = pc::ContractError::InvalidArgument;
                    break;
                }
                bool matched = false;
                bool sawStaleGen = false;
                for (size_t v = 0u; v < b.activeCpuVfx.Size(); ++v) {
                    auto& slot = b.activeCpuVfx.Data()[v];
                    if (!slot.active || slot.worldKey != worldKey) {
                        continue;
                    }
                    bool isMatch = false;
                    if (cmd.u32A == 0u) {
                        isMatch = (slot.createdBatchTick == effectiveTick && slot.localRef == cmd.targetLocalRef);
                    } else {
                        const uint64_t targetInst =
                            (cmd.keyA != 0u) ? cmd.keyA : static_cast<uint64_t>(cmd.targetLocalRef);
                        if (slot.instanceId == targetInst) {
                            if (slot.playGeneration == cmd.u32A) {
                                isMatch = true;
                            } else {
                                sawStaleGen = true;
                            }
                        }
                    }
                    if (isMatch) {
                        if (cmd.opcode == ScriptUnifiedOpCode::PresEffectStopEmission) {
                            slot.instance.StopEmission();
                        } else {
                            slot.instance.Cancel();
                            slot.active = false;
                        }
                        matched = true;
                        break;
                    }
                }
                if (matched) {
                    if (cmd.opcode == ScriptUnifiedOpCode::PresEffectRelease) {
                        internal::ReclaimInactiveCpuVfxSlots(b);
                    }
                    rcpt.status = pc::ReceiptStatus::Published;
                    rcpt.errorCode = pc::ContractError::Ok;
                } else {
                    rcpt.errorCode = sawStaleGen ? pc::ContractError::StaleLease : pc::ContractError::NotFound;
                }
                break;
            }
            case ScriptUnifiedOpCode::PresQualityRequestTier: {
                if (cmd.u32C < static_cast<uint32_t>(nova::presentation::quality::QualityTier::Count)) {
                    b.qualityController.ResetState(static_cast<nova::presentation::quality::QualityTier>(cmd.u32C),
                                                   renderer.DeviceGeneration(), 1u);
                    rcpt.status = pc::ReceiptStatus::Published;
                    rcpt.errorCode = pc::ContractError::Ok;
                } else {
                    rcpt.errorCode = pc::ContractError::InvalidArgument;
                }
                break;
            }
            default:
                // Fail-closed: unimplemented opcodes keep Failed / UnsupportedPlatform.
                break;
        }

        recordReceipt(rcpt);
    }

    b.stagedStepCmds.Clear();
    b.stagedAssemblyCmds.Clear();
}

void Runtime2DAppImpl::RollbackStagedPresentationCommands() noexcept {
    if (!livePresentation.bundle) {
        return;
    }
    auto& b = *livePresentation.bundle;
    b.clockController.RollbackFixedStep();
    if (!b.stagedStepCmds.IsEmpty()) {
        ++b.rolledBackBatches;
        b.stagedStepCmds.Clear();
        b.stagedAssemblyCmds.Clear();
    }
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
    if (!IsInitialized()) {
        return Result<void>::Failure(MakeRuntimeError(ErrorCode::InvalidState, "Runtime2DApp not initialized", 30u));
    }
    return m_impl->LoadLevelTransactional(levelId, sceneName);
}

Result<void> Runtime2DApp::Restart() noexcept {
    if (!IsInitialized()) {
        return Result<void>::Failure(MakeRuntimeError(ErrorCode::InvalidState, "Runtime2DApp not initialized", 31u));
    }
    char sceneBuf[48]{};
    CopyUtf8(sceneBuf, sizeof(sceneBuf), StringView(m_impl->meta.sceneName));
    return LoadLevel(m_impl->meta.levelId, StringView(sceneBuf));
}

Result<void> Runtime2DApp::ApplyWorldSnapshot(const WorldSnapshotData& snapshot) noexcept {
    if (!IsInitialized()) {
        return Result<void>::Failure(MakeRuntimeError(ErrorCode::InvalidState, "Runtime2DApp not initialized", 38u));
    }
    return m_impl->ApplyWorldSnapshotTransactional(snapshot, true);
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

Result<RuntimeWorldTicket> Runtime2DApp::BeginWorldJobTicket() noexcept {
    if (!IsInitialized() || !m_impl->worldManager || m_impl->activeWorldKey == 0u) {
        return Result<RuntimeWorldTicket>::Failure(
            MakeRuntimeError(ErrorCode::InvalidState, "WorldManager uninitialized", 42u));
    }
    Result<WorldTicket> wt = m_impl->worldManager->BeginWorldRequest(m_impl->activeWorldKey, m_impl->worldDataVersion);
    if (wt.IsErr()) {
        return wt.GetError();
    }
    return Result<RuntimeWorldTicket>::Success(
        RuntimeWorldTicket{wt.Value().session, wt.Value().world, wt.Value().request, wt.Value().version});
}

Result<void> Runtime2DApp::CompleteWorldJobTicket(const RuntimeWorldTicket& ticket) noexcept {
    if (!IsInitialized() || !m_impl->worldManager) {
        return Result<void>::Failure(MakeRuntimeError(ErrorCode::InvalidState, "WorldManager uninitialized", 42u));
    }
    const WorldTicket wt{ticket.session, ticket.worldKey, ticket.request, ticket.version};
    if (ticket.worldKey == m_impl->activeWorldKey && ticket.version != m_impl->worldDataVersion) {
        (void)m_impl->worldManager->CancelWorldTicket(wt);
        return Result<void>::Failure(MakeRuntimeError(ErrorCode::StaleLease, "world ticket version expired", 42u));
    }
    return m_impl->worldManager->ConsumeWorldTicket(wt);
}

} // namespace nova::runtime2d
