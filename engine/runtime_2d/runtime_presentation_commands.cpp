#include "runtime_app_internal.hpp"
#include "runtime_transform.hpp"
#include "presentation/ui_slot/live_ui_slot.hpp"
#include "presentation/material_override/live_material_override.hpp"

namespace nova::runtime2d {

using namespace internal;

Result<Vec2> internal::SampleLiveVfxAnchor(LivePresentationBundle& b, const LiveVfxSlot& slot) noexcept {
    const auto* node = b.presentationScene ? b.presentationScene->GetNode(slot.anchorEntity) : nullptr;
    if (!node || node->uuid != slot.anchorUuid) {
        return MakeRuntimeError(ErrorCode::InvalidHandle, "stale VFX attachment");
    }
    Transform2D matrix = node->worldMatrix;
    if (slot.anchorSocket) {
#if defined(NOVA_ENABLE_SPINE) && NOVA_ENABLE_SPINE
        if (b.spineActors && b.activeProfileConfig.enableSpine) {
            const auto sample = b.spineActors->SocketAtCommand(*b.presentationScene, slot.anchorEntity,
                                                               slot.anchorSocket);
            if (!sample) return sample.GetError();
            matrix = sample.Value();
        } else
#endif
        {
            return MakeRuntimeError(ErrorCode::UnsupportedPlatform, "VFX socket requires a Spine binding");
        }
    }
    const Vec2 position = matrix.Apply(slot.anchorOffset);
    if (!isfinite(position.x) || !isfinite(position.y)) {
        return MakeRuntimeError(ErrorCode::InvalidArgument, "VFX attachment transform overflow");
    }
    return position;
}

// Reserve a complete command batch before dispatch. Gameplay commits independently of visual receipts.
Result<void> Runtime2DAppImpl::PreflightStagedPresentationCommands(
    const internal::ScriptWorldContextAdapter& ctx, WorldKey destination) noexcept {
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
    b.batchEntities.Clear();
    if (!b.batchEntities.Reserve(cmds.Size()) || !b.stagedStepCmds.Reserve(cmds.Size()) ||
        !b.stagedAssemblyCmds.Reserve(cmds.Size())) {
        return Result<void>::Failure(
            MakeRuntimeError(ErrorCode::OutOfMemory, "staged presentation buffer reserve failed", 130u));
    }

    const uint64_t worldKey = destination ? destination : activeWorldKey;
    const bool hasNonEmptyCatalog =
        b.assemblySession.ActiveMountEpoch() > 0u && !b.assemblySession.IsExplicitEmptyCatalog();

    for (size_t i = 0u; i < cmds.Size(); ++i) {
        const ScriptPresentationCmd& cmd = cmds[i];
        const uint32_t op1 = static_cast<uint32_t>(i + 1u);

        const bool event = cmd.opcode == ScriptUnifiedOpCode::StageVfxEvent;
        const bool requiresPlan = event || (cmd.opcode == ScriptUnifiedOpCode::PresEffectPlay && hasNonEmptyCatalog);
        if (requiresPlan) {
            bool foundNef1 = false;
            for (size_t p = 0u; p < b.decodedNef1Guids.Size(); ++p) {
                if (hasNonEmptyCatalog && b.decodedNef1Guids.Data()[p] == cmd.assetGuid &&
                    p < b.decodedNef1Plans.Size() && b.decodedNef1Plans[p].IsValid()) {
                    const auto& plan = *b.decodedNef1Plans[p].Get();
                    if (event && (plan.Nodes().Size() != 1u || plan.Bursts().Size() != 1u ||
                                  plan.Bursts()[0].firstTimeNs || plan.Nodes()[0].deathEdges.count ||
                                  plan.Bursts()[0].count != cmd.u32B || cmd.u32B > plan.Nodes()[0].maxParticles)) {
                        b.stagedStepCmds.Clear();
                        b.stagedAssemblyCmds.Clear();
                        b.batchEntities.Clear();
                        return MakeRuntimeError(ErrorCode::UnsupportedPlatform, "NEF1 burst/count mismatch", op1);
                    }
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
        ac.requiresDeclaredAsset = requiresPlan;
        ac.payloadHash32 = static_cast<uint32_t>(Hash64(&cmd, sizeof(cmd), static_cast<uint64_t>(op1)));

        if (!b.stagedStepCmds.TryPushBack(cmd) || !b.stagedAssemblyCmds.TryPushBack(ac) ||
            (UnifiedOpCreatesLocalRef(cmd.opcode) && !b.batchEntities.TryPushBack(internal::BatchEntityBinding{}))) {
            b.stagedStepCmds.Clear();
            b.stagedAssemblyCmds.Clear();
            return Result<void>::Failure(
                MakeRuntimeError(ErrorCode::OutOfMemory, "staged presentation push OOM", op1));
        }
    }
    return Result<void>::Success();
}

#if !defined(NOVA_SHIPPING) || !NOVA_SHIPPING
bool Runtime2DApp::InspectPresentationSprite(uint64_t uuidHigh, uint64_t uuidLow, uint64_t componentKey,
                                            PresentationSpriteSnapshot& out) const noexcept {
    if (!IsInitialized() || !m_impl->livePresentation.bundle || !componentKey) return false;
    const auto& bundle = *m_impl->livePresentation.bundle;
    if (!bundle.presentationScene || bundle.presentationScene->World() != m_impl->activeWorldKey) return false;
    const EntityRef entity = bundle.presentationScene->ResolveUuid({uuidHigh, uuidLow});
    if (!bundle.presentationScene->IsAlive(entity)) return false;
    for (size_t i = 0u; i < bundle.boundSpritePoses.Size(); ++i) {
        const auto& draw = bundle.activeSpriteDraws.Data()[i];
        if (bundle.boundSpritePoses.Data()[i].target == entity &&
            bundle.boundSpritePoses.Data()[i].componentKey == componentKey) {
            out = {entity.world, entity.local.raw, bundle.presentationScene->CommitVersion(), draw.image.guid,
                   draw.worldTransform, draw.style.colorRgba, draw.style.visible, draw.style.flipX, draw.style.flipY};
            if (draw.style.visible) {
                const auto* node = bundle.presentationScene->GetNode(entity);
                if (node) {
                    const auto expected = node->worldMatrix.Compose(bundle.boundSpritePoses[i].local);
                    const auto& actual = draw.worldTransform;
                    out.holdingPreviousTransform =
                        expected.m00 != actual.m00 || expected.m01 != actual.m01 || expected.m02 != actual.m02 ||
                        expected.m10 != actual.m10 || expected.m11 != actual.m11 || expected.m12 != actual.m12;
                }
            }
            return true;
        }
    }
    return false;
}
#endif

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
    // Presentation never backpressures simulation. Reject the entire display
    // batch before executing any operation if its receipts cannot be retained.
    size_t available = 0u;
    for (size_t i = 0u; i < b.receiptActive.Size(); ++i) {
        if (!b.receiptActive[i]) ++available;
    }
    const uint64_t requestCount = static_cast<uint64_t>(b.stagedStepCmds.Size());
    if (requestCount > available || b.nextRequestId == 0u || requestCount > UINT64_MAX - b.nextRequestId ||
        (b.hasResetPresentationBatch && committedTick == UINT64_MAX)) {
        b.receiptOverflowRejected += requestCount;
        b.stagedStepCmds.Clear();
        b.stagedAssemblyCmds.Clear();
        b.batchEntities.Clear();
        return;
    }
    // ResetWorld may publish at simulation tick zero. In that case the world
    // reserves assembly tick 1 for reset and shifts later batches by one.
    const uint64_t effectiveTick = b.hasResetPresentationBatch ? committedTick + 1u
                                                              : (committedTick > 0u ? committedTick : 1u);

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
#if defined(NOVA_ENABLE_SPINE) && NOVA_ENABLE_SPINE
    const auto firstPlayback = b.nextPlaybackId;
#endif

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
                const auto* parent = b.FindBatchEntity(cmd.secondaryLocalRef);
                if (cmd.secondaryLocalRef && !parent) {
                    rcpt.errorCode = mapNonOkContractError(ErrorCode::InvalidHandle);
                    break;
                }
                scene::SceneCommand ops[2]{};
                ops[0] = scene::SceneCommand::MakeSpawn(allocator, uuid, op1, tr, op1, true, true);
                if (parent) {
                    ops[1] = scene::SceneCommand::MakeSetParentTemp(allocator, op1, parent->entity, 0u, false);
                }
                scene::BatchCommitReceipt sceneRcpt(allocator);
                Result<void> sr = b.presentationScene->CommitBatch({ops, parent ? 2u : 1u}, &sceneRcpt);
                if (sr.IsOk()) {
                    const EntityRef ent = sceneRcpt.FindEntity(op1);
                    if (!b.presentationScene->IsAlive(ent) || batchCreatedRef == 0u ||
                        batchCreatedRef > b.batchEntities.Size()) {
                        rcpt.errorCode = pc::ContractError::InternalError;
                        break;
                    }
                    b.batchEntities.Data()[batchCreatedRef - 1u] = {ent, uuid, cmd.assetGuid};
                    const uint32_t entSlot = ent.local.Index() + 1u;
                    const uint32_t entGen = ent.local.Generation();
                    rcpt.status = pc::ReceiptStatus::Published;
                    rcpt.errorCode = pc::ContractError::Ok;
                    rcpt.resultHandle = pc::PresentationHandle{runtimeSessionId, pc::WorldKey{worldKey}, entSlot,
                                                               entGen, 1u, pc::ObjectKind::Entity, 0u};
                } else {
                    rcpt.errorCode = mapNonOkContractError(sr.Code());
                }
                break;
            }
#if defined(NOVA_ENABLE_SPINE) && NOVA_ENABLE_SPINE
            case ScriptUnifiedOpCode::PresOrderInsertAtSlot: {
                if (!b.spineActors || !b.presentationScene || !b.activeProfileConfig.enableSpine) break;
                const auto* host = b.FindBatchEntity(cmd.secondaryLocalRef);
                if (!host || !b.presentationScene->IsAlive(host->entity)) {
                    rcpt.errorCode = pc::ContractError::InvalidHandle;
                    break;
                }
                if (!b.spineActors->HasSplit(*b.presentationScene, host->entity, cmd.keyA)) {
                    rcpt.errorCode = pc::ContractError::MissingDependency;
                    break;
                }
                LivePresentationBundle::Insertion entry{};
                entry.host = host->entity;
                entry.hostUuid = host->uuid;
                entry.slot = static_cast<uint32_t>(cmd.keyA);
                if (const auto* target = b.FindBatchEntity(cmd.targetLocalRef)) {
                    for (const auto& pose : b.boundSpritePoses.AsSpan()) {
                        if (pose.target == target->entity) entry.sprite = target->entity;
                    }
                    if (!(entry.sprite == target->entity) || !b.presentationScene->IsAlive(target->entity)) {
                        rcpt.errorCode = pc::ContractError::MissingDependency;
                        break;
                    }
                } else {
                    for (const auto& fx : b.liveVfxSlots.AsSpan()) {
                        if (fx.active && fx.instanceId >= firstPlayback && fx.worldKey == worldKey &&
                            fx.createdBatchTick == effectiveTick && fx.localRef == cmd.targetLocalRef &&
                            fx.anchorEntity == host->entity && fx.anchorUuid == host->uuid && fx.anchorSocket) {
                            entry.effect = fx.instanceId;
                            entry.generation = fx.playGeneration;
                            break;
                        }
                    }
                    if (!entry.effect) {
                        rcpt.errorCode = pc::ContractError::InvalidHandle;
                        break;
                    }
                }
                Transform2D inverse{};
                if (!b.presentationScene->GetNode(entry.host)->worldMatrix.TryInverse(inverse)) {
                    rcpt.errorCode = pc::ContractError::SingularMatrix;
                    break;
                }
                b.PruneInsertions();
                if (b.Inserted(entry.sprite, entry.effect, entry.generation)) {
                    rcpt.errorCode = pc::ContractError::AlreadyExists;
                    break;
                }
                // Reserve before commit. Failed insertion leaves the existing independent draw untouched.
                if ((b.insertions.Size() == b.insertions.Capacity() &&
                     !b.insertions.Reserve(b.insertions.Size() * 2u + 1u)) || !b.insertions.TryPushBack(entry)) {
                    rcpt.errorCode = pc::ContractError::OutOfMemory;
                    break;
                }
                rcpt.status = pc::ReceiptStatus::Published;
                rcpt.errorCode = pc::ContractError::Ok;
                break;
            }
            case ScriptUnifiedOpCode::PresSpinePlayTrack:
            case ScriptUnifiedOpCode::PresSpineSetSkin:
            case ScriptUnifiedOpCode::PresSpineBindSocket:
            case ScriptUnifiedOpCode::PresSpineSplitSlot: {
                if (!b.spineActors || !b.presentationScene || !b.activeProfileConfig.enableSpine) break;
                const auto* host = b.FindBatchEntity(cmd.targetLocalRef);
                if (!host) {
                    rcpt.errorCode = mapNonOkContractError(ErrorCode::InvalidHandle);
                    break;
                }
                internal::SpineActionRequest action{};
                action.entity = host->entity;
                action.uuid = host->uuid;
                action.assetGuid = host->assetGuid;
                action.track = cmd.u32A;
                action.mixSeconds = cmd.f2;
                action.loop = (cmd.flags & 1u) != 0u;
                action.splitOrder = cmd.i32A;
                action.key = cmd.keyB;
                if (cmd.opcode == ScriptUnifiedOpCode::PresSpineSetSkin) {
                    action.action = internal::SpineAction::Skin;
                } else if (cmd.opcode == ScriptUnifiedOpCode::PresSpineBindSocket) {
                    action.action = internal::SpineAction::Socket;
                    action.key = cmd.keyA;
                } else if (cmd.opcode == ScriptUnifiedOpCode::PresSpineSplitSlot) {
                    action.action = internal::SpineAction::Split;
                    action.key = cmd.keyA;
                }
                const auto done = b.spineActors->Execute(*b.presentationScene, action);
                if (done.IsErr()) {
                    rcpt.errorCode = mapNonOkContractError(done.Code());
                    break;
                }
                const bool socket = action.action == internal::SpineAction::Socket;
                rcpt.status = pc::ReceiptStatus::Published;
                rcpt.errorCode = pc::ContractError::Ok;
                rcpt.resultHandle = pc::PresentationHandle{
                    runtimeSessionId, pc::WorldKey{worldKey}, action.entity.local.Index() + 1u,
                    action.entity.local.Generation(), socket ? done.Value() : 1u,
                    socket ? pc::ObjectKind::SocketBinding : pc::ObjectKind::SpineInstance, 0u};
                break;
            }
#endif
            case ScriptUnifiedOpCode::PresComponentSetParent: {
                const auto* child = b.FindBatchEntity(cmd.targetLocalRef);
                const auto* parent = b.FindBatchEntity(cmd.secondaryLocalRef);
                if (!child || (cmd.secondaryLocalRef && !parent)) {
                    rcpt.errorCode = mapNonOkContractError(ErrorCode::InvalidHandle);
                    break;
                }
                const auto reparent = scene::SceneCommand::MakeSetParent(
                    allocator, child->entity, parent ? parent->entity : EntityRef{}, (cmd.flags & 1u) != 0u, !parent);
                const auto update = b.presentationScene->CommitBatch({&reparent, 1u});
                if (update.IsErr()) {
                    rcpt.errorCode = mapNonOkContractError(update.Code());
                    break;
                }
                b.RefreshBoundSprites();
                rcpt.status = pc::ReceiptStatus::Published;
                rcpt.errorCode = pc::ContractError::Ok;
                break;
            }
            case ScriptUnifiedOpCode::PresTweenSequence: {
                // Reclaim finished/failed tracked tween slots before checking capacity.
                size_t freeTweenIdx = b.activeTweens.Size();
                for (size_t ti = 0u; ti < b.activeTweens.Size(); ++ti) {
                    auto& rec = b.activeTweens[ti];
                    if (rec.active && !b.tweenEngine->IsAlive(rec.handle)) {
                        rec = internal::LiveTweenRecord{};
                    }
                    if (!rec.active && freeTweenIdx == b.activeTweens.Size()) {
                        freeTweenIdx = ti;
                    }
                }
                if (freeTweenIdx >= b.activeTweens.Size()) {
                    rcpt.errorCode = pc::ContractError::OutOfCapacity;
                    break;
                }

                const auto* target = b.FindBatchEntity(cmd.targetLocalRef);
                if (!target) {
                    rcpt.errorCode = mapNonOkContractError(ErrorCode::InvalidHandle);
                    break;
                }
                if (cmd.keyB > UINT32_MAX || cmd.keyA == 0u ||
                    cmd.u32B >= static_cast<uint32_t>(tween::EaseType::CustomCurve) ||
                    (cmd.u32A != static_cast<uint32_t>(pc::ClockDomain::VisualFrame) &&
                     cmd.u32A != static_cast<uint32_t>(pc::ClockDomain::UiUnscaled))) {
                    rcpt.errorCode = pc::ContractError::InvalidArgument;
                    break;
                }
                tween::PropertyBindingKey key{};
                key.target.entityHandleRaw = target->entity.local.raw;
                key.target.componentStableKey = cmd.keyA;
                key.target.leaseGeneration = target->entity.world;
                key.fieldId = static_cast<uint32_t>(cmd.keyB);
                key.layoutGeneration = 1u;
                b.tweenPropertyBridge.Bind(*b.presentationScene);
                const ErrorCode bindError = b.tweenPropertyBridge.ValidateTarget(key);
                if (bindError != ErrorCode::Ok) {
                    rcpt.errorCode = mapNonOkContractError(bindError);
                    break;
                }
                // Different component keys may not create two writers for one physical
                // channel. Identical keys follow the normal Replace policy.
                bool aliased = false;
                for (size_t ti = 0u; ti < b.activeTweens.Size(); ++ti) {
                    const auto& rec = b.activeTweens[ti];
                    if (rec.active && rec.worldKey == worldKey && rec.binding.fieldId == key.fieldId &&
                        rec.binding.target.entityHandleRaw == key.target.entityHandleRaw &&
                        rec.binding.target.componentStableKey != key.target.componentStableKey) {
                        aliased = true;
                        break;
                    }
                }
                if (aliased || b.nextPlaybackId == 0u || b.nextPlaybackId >= UINT32_MAX) {
                    rcpt.errorCode = aliased ? pc::ContractError::InvalidArgument : pc::ContractError::OutOfCapacity;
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
                    static_cast<tween::EaseType>(cmd.u32B), 0);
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
                Result<tween::RequestTicket> submitRes = b.tweenEngine->Submit(plan, opts);
                if (submitRes.IsErr()) {
                    rcpt.errorCode = mapNonOkContractError(submitRes.Code());
                    break;
                }
                const auto committed = b.tweenEngine->CommitPending(b.tweenPropertyBridge);
                const auto actual = b.tweenEngine->Resolve(submitRes.Value());
                if (committed.IsErr() || actual.status != tween::ResolveStatus::Succeeded || !actual.handle.IsValid()) {
                    rcpt.errorCode = mapNonOkContractError(committed.IsErr() ? committed.Code() : actual.error.code);
                    break;
                }
                const uint64_t instId = b.nextPlaybackId++;
                internal::LiveTweenRecord& rec = b.activeTweens[freeTweenIdx];
                rec = internal::LiveTweenRecord{};
                rec.active = true;
                rec.worldKey = worldKey;
                rec.createdBatchTick = effectiveTick;
                rec.localRef = batchCreatedRef;
                rec.instanceId = instId;
                rec.binding = key;
                rec.handle = actual.handle;
                rcpt.status = pc::ReceiptStatus::Published;
                rcpt.errorCode = pc::ContractError::Ok;
                rcpt.resultHandle = pc::PresentationHandle{runtimeSessionId, pc::WorldKey{worldKey},
                                                           static_cast<uint32_t>(instId), 1u, actual.handle.playGeneration,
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
                }
                if (foundRec == nullptr) {
                    rcpt.errorCode = pc::ContractError::NotFound;
                    break;
                }
                if (!b.tweenEngine->IsAlive(foundRec->handle)) {
                    foundRec->active = false;
                    rcpt.errorCode = pc::ContractError::StaleLease;
                    break;
                }
                if (cmd.u32A != 0u && cmd.u32A != foundRec->handle.playGeneration) {
                    rcpt.errorCode = pc::ContractError::StaleLease;
                    break;
                }
                Result<void> ctrlRes = Result<void>::Failure(
                    MakeRuntimeError(ErrorCode::InvalidArgument, "invalid tween control action", op1));
                switch (cmd.u32B) {
                    case 0u: // SCRIPT_TWEEN_PAUSE
                        ctrlRes = b.tweenEngine->Pause(foundRec->handle);
                        break;
                    case 1u: { // SCRIPT_TWEEN_SEEK
                        tween::TimeNs seekNs = 0;
                        if (!tween::CheckedSecondsToNs(static_cast<double>(cmd.f3), seekNs)) {
                            ctrlRes = Result<void>::Failure(
                                MakeRuntimeError(ErrorCode::InvalidArgument, "invalid tween seek time", op1));
                        } else {
                            ctrlRes = b.tweenEngine->Seek(foundRec->handle, seekNs);
                        }
                        break;
                    }
                    case 2u: // SCRIPT_TWEEN_STOP
                        ctrlRes = b.tweenEngine->Stop(foundRec->handle);
                        if (ctrlRes.IsOk()) {
                            foundRec->active = false;
                        }
                        break;
                    case 3u: // SCRIPT_TWEEN_COMPLETE
                        ctrlRes = b.tweenEngine->Complete(foundRec->handle);
                        break;
                    default:
                        break;
                }
                if (ctrlRes.IsOk()) ctrlRes = b.tweenEngine->CommitPending(b.tweenPropertyBridge);
                if (ctrlRes.IsOk()) {
                    rcpt.status = pc::ReceiptStatus::Published;
                    rcpt.errorCode = pc::ContractError::Ok;
                } else {
                    rcpt.errorCode = mapNonOkContractError(ctrlRes.Code());
                }
                break;
            }
            case ScriptUnifiedOpCode::PresMaterialSetParam:
            case ScriptUnifiedOpCode::PresMaterialClearParam: {
                const auto* target = b.FindBatchEntity(cmd.targetLocalRef);
                if (!target) {
                    rcpt.errorCode = mapNonOkContractError(ErrorCode::InvalidHandle);
                    break;
                }
                const internal::SpriteTintWrite write{
                    cmd.keyA, cmd.u32A, cmd.keyB, cmd.u32B, {cmd.f0, cmd.f1, cmd.f2, cmd.f3},
                    cmd.opcode == ScriptUnifiedOpCode::PresMaterialClearParam};
                const auto status = internal::ApplySpriteTint(*b.presentationScene, target->entity,
                                                              b.boundSpritePoses.AsSpan(),
                                                              b.activeSpriteDraws.AsSpan(), write);
                if (status != ErrorCode::Ok) {
                    rcpt.errorCode = mapNonOkContractError(status);
                    break;
                }
                rcpt.status = pc::ReceiptStatus::Published;
                rcpt.errorCode = pc::ContractError::Ok;
                break;
            }
            case ScriptUnifiedOpCode::PresUiBindImage:
            case ScriptUnifiedOpCode::PresUiBindVisual:
            case ScriptUnifiedOpCode::PresUiUnbind: {
#if defined(NOVA_RUNTIME2D_HAS_UI) && (NOVA_RUNTIME2D_HAS_UI == 1)
                const ErrorCode code = ApplyUiSlotCommand(b, uiWindowStack, renderer, worldKey, cmd);
                if (code == ErrorCode::Ok) {
                    rcpt.status = pc::ReceiptStatus::Published;
                    rcpt.errorCode = pc::ContractError::Ok;
                } else {
                    rcpt.errorCode = mapNonOkContractError(code);
                }
#else
                rcpt.errorCode = pc::ContractError::UnsupportedPlatform;
#endif
                break;
            }
            case ScriptUnifiedOpCode::PresSpriteBind: {
                if (cmd.assetGuid == 0u) {
                    rcpt.errorCode = pc::ContractError::InvalidArgument;
                    break;
                }
                nova::presentation::sprites::SpriteDrawRequest req{};
                // The project renderer has one physical row per GUID. Use its unique cooked variant.
                uint32_t variant = 0u;
                for (const auto& entry : b.catalogTextures.AsSpan()) {
                    if (entry.guid == cmd.assetGuid) {
                        variant = entry.variant;
                        break;
                    }
                }
                req.image = nova::presentation::sprites::SpriteImageRef::MakeTexture(cmd.assetGuid, variant);
                req.worldTransform = ComposeTransform2D(
                    Vec2(cmd.f0, cmd.f1), 0.0f,
                    Vec2(cmd.f2 != 0.0f ? cmd.f2 : 1.0f, cmd.f3 != 0.0f ? cmd.f3 : 1.0f));
                req.style.flipX = (cmd.flags & 1u) != 0u;
                req.style.flipY = (cmd.flags & 2u) != 0u;
                req.style.colorRgba = 0xFFFFFFFFu;
                req.style.sortingLayer = static_cast<int16_t>(cmd.i32A);
                req.style.orderInLayer = static_cast<int16_t>(op1);
                req.style.pipeline = renderer.QuadAlphaPipeline();
                req.style.sampler = renderer.NearestSampler();
                // Stable component keys are local to an entity. The extractor requires
                // a globally unique source order even when batches reuse every local ID.
                req.sourceOrder.creationOrder = rcpt.requestId;
                req.sourceOrder.componentOrder = op1;
                const auto* target = b.FindBatchEntity(cmd.targetLocalRef);
                if (!target) {
                    rcpt.errorCode = mapNonOkContractError(ErrorCode::InvalidHandle);
                    break;
                }
                internal::BoundSpritePose pose{target->entity, req.worldTransform, cmd.keyA};
                if (!internal::ResolveSpritePose(*b.presentationScene, pose, req)) {
                    rcpt.errorCode = pc::ContractError::InvalidArgument;
                    break;
                }
                // Registration, lazy initialization and rebind publish the matching pair. Never
                // manufacture a default variant or discard a content version in a draw command.
                const auto texture = ResolveSpriteTexture(cmd.assetGuid);
                const auto resolved = b.spriteCache.ResolveImageRef(req.image);
                if (!device || !texture.IsValid() || !resolved.IsReady() || resolved.source.texture != texture) {
                    rcpt.errorCode = pc::ContractError::NotFound;
                    break;
                }
                // The transform alone may be finite even when a cropped corner is not.
                // Validate before replacing either half of a binding or inserting a new one.
                Rect2 bounds{};
                if (!::nova::presentation::sprites::ComputeSpriteWorldBounds(
                        resolved.source, req.worldTransform, req.style, bounds)) {
                    rcpt.errorCode = pc::ContractError::InvalidArgument;
                    break;
                }
                const size_t count = b.activeSpriteDraws.Size();
                size_t existing = 0u;
                while (existing < count &&
                       (b.boundSpritePoses[existing].target != target->entity ||
                        b.boundSpritePoses[existing].componentKey != cmd.keyA)) ++existing;
                if (existing < count) {
                    pose.tint = b.boundSpritePoses[existing].tint;
                    if (pose.tint.active && !internal::ResolveSpritePose(*b.presentationScene, pose, req)) {
                        rcpt.errorCode = pc::ContractError::InvalidArgument;
                        break;
                    }
                    req.sourceOrder = b.activeSpriteDraws[existing].sourceOrder;
                    b.activeSpriteDraws[existing] = req;
                    b.boundSpritePoses[existing] = pose;
                    rcpt.status = pc::ReceiptStatus::Published;
                    rcpt.errorCode = pc::ContractError::Ok;
                    break;
                }
                const size_t capacity = count == 0u ? 64u : count * 2u;
                bool ok = (count < b.activeSpriteDraws.Capacity() || b.activeSpriteDraws.Reserve(capacity)) &&
                          (count < b.boundSpritePoses.Capacity() || b.boundSpritePoses.Reserve(capacity)) &&
                          b.activeSpriteDraws.TryPushBack(req);
                if (ok && !b.boundSpritePoses.TryPushBack(pose)) {
                    b.activeSpriteDraws.PopBack();
                    ok = false;
                }
                if (ok) {
                    rcpt.status = pc::ReceiptStatus::Published;
                    rcpt.errorCode = pc::ContractError::Ok;
                } else {
                    rcpt.errorCode = pc::ContractError::OutOfMemory;
                }
                break;
            }
            case ScriptUnifiedOpCode::StageVfxEvent:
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
                internal::ReclaimInactiveVfxSlots(b);
                internal::LiveVfxSlot slot{};
                slot.active = true;
                slot.worldKey = worldKey;
                slot.assetGuid = cmd.assetGuid;
                slot.createdBatchTick = effectiveTick;
                slot.localRef = cmd.opcode == ScriptUnifiedOpCode::StageVfxEvent ? 0u : batchCreatedRef;
                const bool play = cmd.opcode == ScriptUnifiedOpCode::PresEffectPlay;
                slot.sampledAnchor = Vec2(cmd.f0, cmd.f1);
                if (play && cmd.targetLocalRef) {
                    const auto* source = b.FindBatchEntity(cmd.targetLocalRef);
                    if (!source) {
                        rcpt.errorCode = mapNonOkContractError(ErrorCode::InvalidHandle);
                        break;
                    }
                    slot.anchorEntity = source->entity;
                    slot.anchorUuid = source->uuid;
                    slot.anchorSocket = cmd.keyA;
                    slot.anchorOffset = slot.sampledAnchor;
                    const auto sample = internal::SampleLiveVfxAnchor(b, slot);
                    if (!sample) {
                        rcpt.errorCode = mapNonOkContractError(sample.Code());
                        break;
                    }
                    slot.sampledAnchor = sample.Value();
                    slot.anchorPath = MakeUnique<vfx::VfxAnchorPath>(allocator, slot.sampledAnchor);
                    if (!slot.anchorPath) {
                        rcpt.errorCode = pc::ContractError::OutOfMemory;
                        break;
                    }
                } else if (play && cmd.keyA) {
                    rcpt.errorCode = pc::ContractError::InvalidArgument;
                    break;
                }
                if (b.nextPlaybackId == 0u || b.nextPlaybackId >= UINT32_MAX) {
                    rcpt.errorCode = pc::ContractError::OutOfCapacity;
                    break;
                }
                slot.instanceId = b.nextPlaybackId++;
                slot.playGeneration = b.nextVfxPlayGeneration++;
                if (b.nextVfxPlayGeneration == 0u) {
                    b.nextVfxPlayGeneration = 1u;
                }
                slot.clock.stepHz = foundPlan.Get()->Header().stepHz;
                slot.worldScaled = (cmd.u32A != static_cast<uint32_t>(pc::ClockDomain::UiUnscaled));
                const uint64_t instId = slot.instanceId;
                const uint32_t playGen = slot.playGeneration;
                const auto mode = b.effectMode == PresentationEffectMode::ForceGpu
                    ? vfx::Nef1SimMode::ForceGpu
                    : (b.effectMode == PresentationEffectMode::CpuOnly ? vfx::Nef1SimMode::CpuOnly
                                                                     : vfx::Nef1SimMode::Auto);
                // A moving local trail has world-space history. The single-image GPU path
                // cannot move its head independently of the previously sampled trail.
                const auto& plan = *foundPlan.Get();
                const bool local = plan.Nodes().Size() == 1u &&
                                   plan.Nodes()[0].space == static_cast<uint8_t>(vfx::Nef1SpaceKind::Local);
                const bool movingTrail = slot.anchorUuid.Valid() && local && !plan.Histories().IsEmpty();
                Result<void> initRes = internal::StartLiveVfx(
                    slot.instance, slot.gpu, allocator, foundPlan, worldKey, instId, playGen, mode, vfxCaps,
                    slot.sampledAnchor, b.activeProfileConfig.enableCompute && !movingTrail, liveVfxBackend,
                    renderer, play ? cmd.f2 : 1.0f, play ? cmd.u32B : 0u);
                if (initRes.IsErr()) {
                    if (mode == vfx::Nef1SimMode::ForceGpu ||
                        foundPlan.Get()->Header().mode == static_cast<uint8_t>(vfx::Nef1SimMode::ForceGpu)) {
                        ++b.forceGpuRejected;
                    }
                    rcpt.errorCode = mapNonOkContractError(initRes.Code());
                    break;
                }
                const bool usedCompute = slot.gpu.Active();
                slot.gpuLocal = usedCompute && local;
                if (usedCompute && slot.anchorUuid.Valid() && !local) {
                    // GPU Start validated a single burst and a window of at most 4096 steps.
                    slot.gpuBirthRemaining = plan.Bursts()[0].firstTimeNs * slot.clock.stepHz;
                }
                if (!usedCompute && !b.trailMesh.Reserve(*foundPlan.Get(), b.cpuVfxExtractScratch)) {
                    rcpt.errorCode = pc::ContractError::OutOfMemory;
                    break;
                }
                bool pushed = true;
                if (b.liveVfxSlots.Size() >= b.liveVfxSlots.Capacity()) {
                    const size_t nc = b.liveVfxSlots.Capacity() == 0u ? 32u : b.liveVfxSlots.Capacity() * 2u;
                    pushed = b.liveVfxSlots.Reserve(nc);
                }
                if (pushed) {
                    pushed = b.liveVfxSlots.TryPushBack(std::move(slot));
                }
                if (pushed) {
                    rcpt.status = pc::ReceiptStatus::Published;
                    rcpt.errorCode = pc::ContractError::Ok;
                    if (usedCompute) ++b.computeRouted;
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
                if ((cmd.targetLocalRef == 0u && cmd.keyA == 0u) ||
                    cmd.flags > (cmd.opcode == ScriptUnifiedOpCode::PresEffectStopEmission ? 1u : 0u)) {
                    rcpt.errorCode = pc::ContractError::InvalidArgument;
                    break;
                }
                bool matched = false;
                bool unsupportedTail = false;
                bool sawStaleGen = false;
                for (size_t v = 0u; v < b.liveVfxSlots.Size(); ++v) {
                    auto& slot = b.liveVfxSlots.Data()[v];
                    if (!slot.active || slot.worldKey != worldKey) {
                        continue;
                    }
                    const bool identified = cmd.keyA != 0u
                        ? slot.instanceId == cmd.keyA
                        : slot.createdBatchTick == effectiveTick && slot.localRef == cmd.targetLocalRef;
                    if (identified && slot.playGeneration != cmd.u32A) {
                        sawStaleGen = true;
                        continue;
                    }
                    if (identified) {
                        if (cmd.opcode == ScriptUnifiedOpCode::PresEffectStopEmission) {
                            if (!internal::TryStopLiveVfx(slot.instance, slot.gpu, cmd.flags != 0u)) {
                                unsupportedTail = true;
                                break;
                            }
                        } else {
                            if (!slot.gpu.Active()) slot.instance.Cancel();
                            slot.active = false;
                        }
                        matched = true;
                        break;
                    }
                }
                if (unsupportedTail) {
                    rcpt.errorCode = pc::ContractError::UnsupportedPlatform;
                } else if (matched) {
                    internal::ReclaimInactiveVfxSlots(b);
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

} // namespace nova::runtime2d
