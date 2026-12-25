#include "runtime_app_internal.hpp"
#include "runtime_transform.hpp"
#include "presentation/ui_slot/live_ui_slot.hpp"
#include "presentation/material_override/live_material_override.hpp"

namespace nova::runtime2d::internal {
[[nodiscard]] Runtime2DAppImpl* LookupRuntimeImplByRenderer(const Renderer2D* key) noexcept;
} // namespace nova::runtime2d::internal

namespace nova::runtime2d {

using namespace internal;

namespace {

inline constexpr size_t kMaxLiveTimeSubscriptions = 128u;

struct LiveTimeSubscriptionEntry {
    bool active = false;
    const Renderer2D* ownerRenderer = nullptr;
    const internal::LivePresentationBundle* ownerBundle = nullptr;
    uint64_t session = 0u;
    uint64_t worldKey = 0u;
    uint64_t eventKey = 0u;
    uint64_t subscriptionKey = 0u;
    EntityRef targetEntity{};
    uint32_t targetSlot = 0u;
    uint32_t targetGeneration = 0u;
    uint32_t targetPlayGeneration = 0u;
    nova::presentation::contract::ObjectKind targetKind = nova::presentation::contract::ObjectKind::Invalid;
    nova::presentation::time::ClockDomain sourceDomain = nova::presentation::time::ClockDomain::Presentation;
    uint32_t subscriptionGeneration = 0u;
    int64_t markerTimeUnits = 0;
    uint64_t registeredAtTick = 0u;
    uint64_t registeredUpdateSeq = 0u;
};

std::atomic<bool> gTimeSubLock{false};
FixedArray<LiveTimeSubscriptionEntry, kMaxLiveTimeSubscriptions> gTimeSubscriptions{};

struct TimeSubSpinGuard {
    explicit TimeSubSpinGuard(std::atomic<bool>& lock) noexcept : m_lock(lock) {
        while (m_lock.exchange(true, std::memory_order_acquire)) {
        }
    }
    ~TimeSubSpinGuard() noexcept { m_lock.store(false, std::memory_order_release); }
    TimeSubSpinGuard(const TimeSubSpinGuard&) = delete;
    TimeSubSpinGuard& operator=(const TimeSubSpinGuard&) = delete;

    std::atomic<bool>& m_lock;
};

[[nodiscard]] bool IsTimeSubscriptionTargetAlive(const LiveTimeSubscriptionEntry& entry,
                                                 const internal::LivePresentationBundle& b,
                                                 uint64_t worldKey) noexcept {
    namespace pc = nova::presentation::contract;
    switch (entry.targetKind) {
        case pc::ObjectKind::EffectInstance:
            for (size_t i = 0u; i < b.liveVfxSlots.Size(); ++i) {
                const auto& slot = b.liveVfxSlots.Data()[i];
                if (slot.active && slot.worldKey == worldKey &&
                    static_cast<uint32_t>(slot.instanceId) == entry.targetSlot &&
                    slot.playGeneration == entry.targetPlayGeneration) {
                    return slot.gpu.Active() ? !slot.gpu.Finished()
                                             : (slot.instance.IsInitialized() && !slot.instance.IsFinished());
                }
            }
            return false;
        case pc::ObjectKind::TweenInstance:
            if (!b.tweenEngine) {
                return false;
            }
            for (size_t i = 0u; i < b.activeTweens.Size(); ++i) {
                const auto& rec = b.activeTweens[i];
                if (rec.active && rec.worldKey == worldKey &&
                    static_cast<uint32_t>(rec.instanceId) == entry.targetSlot &&
                    rec.handle.playGeneration == entry.targetPlayGeneration) {
                    return b.tweenEngine->IsAlive(rec.handle);
                }
            }
            return false;
        case pc::ObjectKind::Entity:
            return b.presentationScene && b.presentationScene->World() == worldKey &&
                   b.presentationScene->IsAlive(entry.targetEntity);
        default:
            return false;
    }
}

void PruneLiveTimeSubscriptionsLocked(const Renderer2D* curRenderer,
                                      const internal::LivePresentationBundle& b,
                                      uint64_t session,
                                      uint64_t worldKey) noexcept {
    for (size_t i = 0u; i < gTimeSubscriptions.Size(); ++i) {
        LiveTimeSubscriptionEntry& entry = gTimeSubscriptions[i];
        if (!entry.active) {
            continue;
        }
        if (entry.ownerRenderer == curRenderer) {
            if (entry.ownerBundle != &b || entry.session != session || entry.worldKey != worldKey ||
                !IsTimeSubscriptionTargetAlive(entry, b, worldKey)) {
                entry.active = false;
            }
        } else if (internal::LookupRuntimeImplByRenderer(entry.ownerRenderer) == nullptr) {
            entry.active = false;
        }
    }
}

inline constexpr uint16_t kTweenFlagLoopModeMask = 0x0007u;
inline constexpr uint16_t kTweenFlagInfinite = 0x0008u;
inline constexpr uint16_t kTweenFlagStartReversed = 0x0010u;
inline constexpr uint16_t kTweenFlagExplicitSpeed = 0x0020u;
inline constexpr uint16_t kTweenFlagAllowedMask = 0x003Fu;

inline constexpr uint16_t kTweenCtrlFlagExtended = 0x0001u;

[[nodiscard]] tween::CubicBezierEaseParams UnpackCubicBezierQ3_12(uint64_t packed) noexcept {
    const auto unpackLane = [](uint64_t bits, unsigned shift) noexcept -> double {
        const uint16_t raw = static_cast<uint16_t>((bits >> shift) & UINT64_C(0xFFFF));
        const int16_t signedVal = static_cast<int16_t>(raw);
        return static_cast<double>(signedVal) / 4096.0;
    };
    return tween::CubicBezierEaseParams{
        unpackLane(packed, 0u),
        unpackLane(packed, 16u),
        unpackLane(packed, 32u),
        unpackLane(packed, 48u),
    };
}

[[nodiscard]] uint16_t PackCubicBezierLaneQ3_12(float v) noexcept {
    if (!isfinite(v)) {
        // Encode an out-of-range sentinel (-7.99975) so fail-closed x1/x2 validation rejects it.
        return static_cast<uint16_t>(static_cast<int16_t>(-32767));
    }
    double scaled = static_cast<double>(v) * 4096.0;
    if (scaled > 32767.0) scaled = 32767.0;
    if (scaled < -32768.0) scaled = -32768.0;
    const int32_t rounded = static_cast<int32_t>(scaled >= 0.0 ? (scaled + 0.5) : (scaled - 0.5));
    return static_cast<uint16_t>(static_cast<int16_t>(rounded));
}

void ReclaimDeadTweenRecords(internal::LivePresentationBundle& b) noexcept {
    if (!b.tweenEngine) {
        return;
    }
    for (size_t ti = 0u; ti < b.activeTweens.Size(); ++ti) {
        auto& rec = b.activeTweens[ti];
        if (rec.active && !b.tweenEngine->IsAlive(rec.handle)) {
            rec = internal::LiveTweenRecord{};
        }
    }
}

void ClearTweenRecordsForHandle(internal::LivePresentationBundle& b, tween::TweenHandle handle) noexcept {
    for (size_t ti = 0u; ti < b.activeTweens.Size(); ++ti) {
        if (b.activeTweens[ti].active && b.activeTweens[ti].handle == handle) {
            b.activeTweens[ti] = internal::LiveTweenRecord{};
        }
    }
}

void UpdateTweenRecordsHandle(internal::LivePresentationBundle& b, tween::TweenHandle oldHandle,
                              tween::TweenHandle newHandle) noexcept {
    for (size_t ti = 0u; ti < b.activeTweens.Size(); ++ti) {
        if (b.activeTweens[ti].active && b.activeTweens[ti].handle == oldHandle) {
            b.activeTweens[ti].handle = newHandle;
        }
    }
}

[[nodiscard]] Result<tween::TweenHandle> SubmitComposedTweenPlan(
    Runtime2DAppImpl& impl, const tween::TweenPlan& plan, const tween::SubmitOptions& options,
    const tween::TweenSequencePlan* seqPtr, const tween::TweenGroup* groupPtr) noexcept {
    Result<internal::LivePresentationBundle*> ready = impl.EnsureLivePresentationReady();
    if (ready.IsErr()) {
        return ready.GetError();
    }
    auto& b = *ready.Value();
    if (!b.presentationScene || !b.tweenEngine || b.presentationScene->World() != impl.activeWorldKey) {
        return MakeRuntimeError(ErrorCode::InvalidState, "presentation tween runtime not ready for active world", 150u);
    }
    if (!plan.IsSealed() || plan.SegmentCount() == 0u || plan.TrackCount() == 0u) {
        return MakeRuntimeError(ErrorCode::InvalidArgument, "composed tween plan must be sealed and non-empty", 151u);
    }
    uint64_t speedFixed = tween::kSpeedScale;
    if (!tween::CheckedSpeedToFixed(options.speed, speedFixed)) {
        return MakeRuntimeError(ErrorCode::InvalidArgument, "invalid composed tween playback rate", 152u);
    }
    if (b.nextPlaybackId == 0u || b.nextPlaybackId >= UINT32_MAX) {
        return MakeRuntimeError(ErrorCode::OutOfCapacity, "tween playback id exhausted", 153u);
    }

    const uint64_t worldKey = impl.activeWorldKey != 0u ? impl.activeWorldKey : 1u;
    b.tweenPropertyBridge.Bind(*b.presentationScene);
    ReclaimDeadTweenRecords(b);

    // Preflight every track BEFORE submitting anything to TweenEngine so failure performs zero mutations.
    const size_t trackCount = plan.tracks.Size();
    if (trackCount > b.activeTweens.Size()) {
        return MakeRuntimeError(ErrorCode::OutOfCapacity, "composed tween track count exceeds runtime capacity", 154u);
    }
    for (size_t i = 0u; i < trackCount; ++i) {
        const tween::PropertyBindingKey& key = plan.tracks[i].binding;
        if (key.target.leaseGeneration != worldKey) {
            return MakeRuntimeError(ErrorCode::CrossContext, "composed tween target belongs to another world", 155u);
        }
        const ErrorCode bindErr = b.tweenPropertyBridge.ValidateTarget(key);
        if (bindErr != ErrorCode::Ok) {
            return MakeRuntimeError(bindErr, "composed tween target validation failed", static_cast<uint32_t>(i + 1u));
        }
        // Check intra-plan cross-component aliasing on the same physical channel.
        for (size_t j = 0u; j < i; ++j) {
            const tween::PropertyBindingKey& other = plan.tracks[j].binding;
            if (other.target.entityHandleRaw == key.target.entityHandleRaw && other.fieldId == key.fieldId &&
                other.target.componentStableKey != key.target.componentStableKey) {
                return MakeRuntimeError(ErrorCode::InvalidArgument,
                                        "composed tween aliases one property across different components",
                                        static_cast<uint32_t>(i + 1u));
            }
        }
        // Check active cross-component aliasing on the same physical channel.
        if (options.conflictPolicy != tween::ConflictPolicy::Additive) {
            for (size_t ti = 0u; ti < b.activeTweens.Size(); ++ti) {
                const auto& rec = b.activeTweens[ti];
                if (rec.active && rec.worldKey == worldKey && rec.binding.fieldId == key.fieldId &&
                    rec.binding.target.entityHandleRaw == key.target.entityHandleRaw &&
                    rec.binding.target.componentStableKey != key.target.componentStableKey) {
                    return MakeRuntimeError(ErrorCode::InvalidArgument,
                                            "composed tween aliases active writer with different component key",
                                            static_cast<uint32_t>(i + 1u));
                }
            }
        }
    }

    // Verify slot budget (counting free slots plus exact same-key slots that Replace will reclaim).
    size_t availableSlots = 0u;
    for (size_t ti = 0u; ti < b.activeTweens.Size(); ++ti) {
        const auto& rec = b.activeTweens[ti];
        if (!rec.active) {
            ++availableSlots;
            continue;
        }
        if (options.conflictPolicy == tween::ConflictPolicy::Replace && rec.worldKey == worldKey) {
            for (size_t i = 0u; i < trackCount; ++i) {
                const auto& key = plan.tracks[i].binding;
                if (rec.binding.target.entityHandleRaw == key.target.entityHandleRaw &&
                    rec.binding.target.componentStableKey == key.target.componentStableKey &&
                    rec.binding.fieldId == key.fieldId) {
                    ++availableSlots;
                    break;
                }
            }
        }
    }
    if (availableSlots < trackCount) {
        return MakeRuntimeError(ErrorCode::OutOfCapacity, "insufficient runtime tween tracking slots", 156u);
    }

    tween::SubmitOptions effOpts = options;
    const bool assignedScope = (effOpts.scopeId == 0u);
    if (assignedScope) {
        effOpts.scopeId = b.nextTweenScopeId;
    }
    if (!effOpts.ownerTarget.IsValid()) {
        effOpts.ownerTarget = plan.tracks[0].binding.target;
    }

    Result<tween::RequestTicket> submitRes = Result<tween::RequestTicket>::Failure(
        MakeRuntimeError(ErrorCode::InvalidArgument, "missing composed tween source", 157u));
    if (seqPtr != nullptr) {
        submitRes = b.tweenEngine->SubmitSequence(*seqPtr, effOpts);
    } else if (groupPtr != nullptr) {
        submitRes = b.tweenEngine->SubmitGroup(*groupPtr, effOpts);
    } else {
        submitRes = b.tweenEngine->Submit(plan, effOpts);
    }
    if (submitRes.IsErr()) {
        return submitRes.GetError();
    }

    const Result<void> committed = b.tweenEngine->CommitPending(b.tweenPropertyBridge);
    const tween::ResolveResult actual = b.tweenEngine->Resolve(submitRes.Value());
    if (committed.IsErr() || actual.status != tween::ResolveStatus::Succeeded || !actual.handle.IsValid()) {
        return committed.IsErr() ? committed.GetError()
                                 : (!actual.error.IsOk() ? actual.error
                                                         : MakeRuntimeError(ErrorCode::InternalError,
                                                                            "composed tween commit failed", 158u));
    }

    if (assignedScope) {
        ++b.nextTweenScopeId;
    }
    ReclaimDeadTweenRecords(b);

    const uint64_t instId = b.nextPlaybackId++;
    size_t placed = 0u;
    for (size_t i = 0u; i < trackCount; ++i) {
        for (size_t ti = 0u; ti < b.activeTweens.Size(); ++ti) {
            if (!b.activeTweens[ti].active) {
                internal::LiveTweenRecord& rec = b.activeTweens[ti];
                rec = internal::LiveTweenRecord{};
                rec.active = true;
                rec.worldKey = worldKey;
                rec.createdBatchTick = 0u;
                rec.localRef = 0u;
                rec.instanceId = instId;
                rec.binding = plan.tracks[i].binding;
                rec.handle = actual.handle;
                ++placed;
                break;
            }
        }
    }
    if (placed != trackCount) {
        ClearTweenRecordsForHandle(b, actual.handle);
        (void)b.tweenEngine->Stop(actual.handle);
        (void)b.tweenEngine->CommitPending(b.tweenPropertyBridge);
        return MakeRuntimeError(ErrorCode::OutOfCapacity, "runtime tween slot accounting mismatch", 159u);
    }
    return actual.handle;
}

} // namespace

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

        // Strict Spine & slot-insertion key preflight (CORE-08): reject >UINT32_MAX keys,
        // misplaced key lanes, invalid composite skin counts, and mixed localRef/UUID addressing
        // BEFORE committing the fixed step so gameplay and receipts roll back atomically.
        auto rejectPreflight = [&](ErrorCode code, const char* msg) noexcept -> Result<void> {
            b.stagedStepCmds.Clear();
            b.stagedAssemblyCmds.Clear();
            b.batchEntities.Clear();
            return Result<void>::Failure(MakeRuntimeError(code, msg, op1));
        };
        const bool hasExplicitUuid = (cmd.uuidHigh != 0u || cmd.uuidLow != 0u);
        switch (cmd.opcode) {
            case ScriptUnifiedOpCode::PresSpinePlayTrack:
                if (hasExplicitUuid && cmd.targetLocalRef != 0u) {
                    return rejectPreflight(ErrorCode::InvalidArgument, "PresSpinePlayTrack mixed localRef and UUID");
                }
                if (cmd.keyB == 0u || cmd.keyB > UINT32_MAX || cmd.keyA != 0u || cmd.u32A >= 16u ||
                    (cmd.flags & static_cast<uint16_t>(~3u)) != 0u) {
                    return rejectPreflight(ErrorCode::InvalidArgument, "PresSpinePlayTrack key/track/flags out of range");
                }
                break;
            case ScriptUnifiedOpCode::PresSpineSetSkin:
                if (hasExplicitUuid && cmd.targetLocalRef != 0u) {
                    return rejectPreflight(ErrorCode::InvalidArgument, "PresSpineSetSkin mixed localRef and UUID");
                }
                if (cmd.flags == 0u) {
                    if (cmd.keyB == 0u || cmd.keyB > UINT32_MAX || cmd.keyA != 0u) {
                        return rejectPreflight(ErrorCode::InvalidArgument, "PresSpineSetSkin key out of 32-bit range or misplaced");
                    }
                } else if (cmd.flags <= 4u) {
                    const uint32_t k0 = static_cast<uint32_t>(cmd.keyB & UINT64_C(0xFFFFFFFF));
                    const uint32_t k1 = static_cast<uint32_t>((cmd.keyB >> 32u) & UINT64_C(0xFFFFFFFF));
                    const uint32_t k2 = static_cast<uint32_t>(cmd.keyA & UINT64_C(0xFFFFFFFF));
                    const uint32_t k3 = static_cast<uint32_t>((cmd.keyA >> 32u) & UINT64_C(0xFFFFFFFF));
                    const uint32_t layers[4] = {k0, k1, k2, k3};
                    for (uint32_t l = 0u; l < 4u; ++l) {
                        if (l < cmd.flags && layers[l] == 0u) {
                            return rejectPreflight(ErrorCode::InvalidArgument, "PresSpineSetSkin composite layer key is zero");
                        }
                        if (l >= cmd.flags && layers[l] != 0u) {
                            return rejectPreflight(ErrorCode::InvalidArgument, "PresSpineSetSkin unused composite lane is non-zero");
                        }
                    }
                } else {
                    return rejectPreflight(ErrorCode::InvalidArgument, "PresSpineSetSkin invalid composite layer count");
                }
                break;
            case ScriptUnifiedOpCode::PresSpineBindSocket:
                if (hasExplicitUuid && cmd.targetLocalRef != 0u) {
                    return rejectPreflight(ErrorCode::InvalidArgument, "PresSpineBindSocket mixed localRef and UUID");
                }
                if (cmd.keyA == 0u || cmd.keyA > UINT32_MAX || cmd.keyB != 0u) {
                    return rejectPreflight(ErrorCode::InvalidArgument, "PresSpineBindSocket key out of 32-bit range or misplaced");
                }
                break;
            case ScriptUnifiedOpCode::PresSpineSplitSlot:
                if (hasExplicitUuid && cmd.targetLocalRef != 0u) {
                    return rejectPreflight(ErrorCode::InvalidArgument, "PresSpineSplitSlot mixed localRef and UUID");
                }
                if (cmd.keyA == 0u || cmd.keyA > UINT32_MAX || cmd.keyB != 0u) {
                    return rejectPreflight(ErrorCode::InvalidArgument, "PresSpineSplitSlot key out of 32-bit range or misplaced");
                }
                break;
            case ScriptUnifiedOpCode::PresOrderInsertAtSlot:
                if (cmd.keyA == 0u || cmd.keyA > UINT32_MAX) {
                    return rejectPreflight(ErrorCode::InvalidArgument, "PresOrderInsertAtSlot slot key out of 32-bit range");
                }
                break;
            default:
                break;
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
                EntityRef hostEntity{};
                EntityUUID hostUuid{};
                uint64_t hostAssetGuid = 0u;
                if (cmd.targetLocalRef != 0u) {
                    const auto* host = b.FindBatchEntity(cmd.targetLocalRef);
                    if (!host) {
                        rcpt.errorCode = mapNonOkContractError(ErrorCode::InvalidHandle);
                        break;
                    }
                    hostEntity = host->entity;
                    hostUuid = host->uuid;
                    hostAssetGuid = host->assetGuid;
                } else if (cmd.uuidHigh != 0u || cmd.uuidLow != 0u) {
                    hostUuid = EntityUUID{cmd.uuidHigh, cmd.uuidLow};
                    hostEntity = b.presentationScene->ResolveUuid(hostUuid);
                    if (!b.presentationScene->IsAlive(hostEntity)) {
                        rcpt.errorCode = mapNonOkContractError(ErrorCode::InvalidHandle);
                        break;
                    }
                    hostAssetGuid = b.spineActors->ActorAssetGuid(*b.presentationScene, hostEntity);
                    if (hostAssetGuid == 0u) {
                        hostAssetGuid = cmd.assetGuid;
                    }
                } else {
                    rcpt.errorCode = mapNonOkContractError(ErrorCode::InvalidHandle);
                    break;
                }
                internal::SpineActionRequest action{};
                action.entity = hostEntity;
                action.uuid = hostUuid;
                action.assetGuid = hostAssetGuid;
                action.track = cmd.u32A;
                action.mixSeconds = cmd.f2;
                action.loop = (cmd.flags & 1u) != 0u;
                action.useMixRuleTable = (cmd.opcode == ScriptUnifiedOpCode::PresSpinePlayTrack) && ((cmd.flags & 2u) != 0u);
                action.splitOrder = cmd.i32A;
                action.key = cmd.keyB;
                if (cmd.opcode == ScriptUnifiedOpCode::PresSpineSetSkin) {
                    action.action = internal::SpineAction::Skin;
                    if (cmd.flags >= 1u && cmd.flags <= 4u) {
                        action.skinKeyCount = cmd.flags;
                        action.skinKeys[0u] = static_cast<uint32_t>(cmd.keyB & UINT64_C(0xFFFFFFFF));
                        action.skinKeys[1u] = static_cast<uint32_t>((cmd.keyB >> 32u) & UINT64_C(0xFFFFFFFF));
                        action.skinKeys[2u] = static_cast<uint32_t>(cmd.keyA & UINT64_C(0xFFFFFFFF));
                        action.skinKeys[3u] = static_cast<uint32_t>((cmd.keyA >> 32u) & UINT64_C(0xFFFFFFFF));
                        action.key = action.skinKeys[0u];
                    }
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
                ReclaimDeadTweenRecords(b);
                size_t freeTweenIdx = b.activeTweens.Size();
                for (size_t ti = 0u; ti < b.activeTweens.Size(); ++ti) {
                    if (!b.activeTweens[ti].active) {
                        freeTweenIdx = ti;
                        break;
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
                const bool isCubicBezier = (cmd.u32B == static_cast<uint32_t>(tween::EaseType::CubicBezier));
                const bool isStandardEase = (cmd.u32B < static_cast<uint32_t>(tween::EaseType::CustomCurve));
                if (cmd.keyB > UINT32_MAX || cmd.keyA == 0u || (!isStandardEase && !isCubicBezier) ||
                    (cmd.flags & static_cast<uint16_t>(~kTweenFlagAllowedMask)) != 0u ||
                    (cmd.u32A != static_cast<uint32_t>(pc::ClockDomain::VisualFrame) &&
                     cmd.u32A != static_cast<uint32_t>(pc::ClockDomain::UiUnscaled))) {
                    rcpt.errorCode = pc::ContractError::InvalidArgument;
                    break;
                }

                // Decode Wave 9 repeat/yoyo/ping-pong configuration (100% backward compatible when flags==0, u32C==0).
                const uint16_t rawLoopMode = static_cast<uint16_t>(cmd.flags & kTweenFlagLoopModeMask);
                if (rawLoopMode > static_cast<uint16_t>(tween::LoopMode::Incremental)) {
                    rcpt.errorCode = pc::ContractError::InvalidArgument;
                    break;
                }
                tween::RepeatConfig repeatCfg{};
                repeatCfg.mode = static_cast<tween::LoopMode>(rawLoopMode);
                repeatCfg.infinite = (cmd.flags & kTweenFlagInfinite) != 0u;
                repeatCfg.repeatCount =
                    (repeatCfg.mode == tween::LoopMode::Once && !repeatCfg.infinite && cmd.u32C == 0u) ? 1u : cmd.u32C;
                const bool startReversed = (cmd.flags & kTweenFlagStartReversed) != 0u;
                if (!repeatCfg.IsValid() || (startReversed && repeatCfg.infinite)) {
                    rcpt.errorCode = pc::ContractError::InvalidArgument;
                    break;
                }

                // Decode Wave 9 playback rate (cmd.f3 == 0 without explicit speed flag defaults to 1.0x).
                double playbackSpeed = 1.0;
                const bool explicitSpeed = (cmd.flags & kTweenFlagExplicitSpeed) != 0u;
                if (!isfinite(cmd.f3) || cmd.f3 < 0.0f) {
                    rcpt.errorCode = pc::ContractError::InvalidArgument;
                    break;
                }
                if (explicitSpeed || cmd.f3 > 0.0f) {
                    uint64_t speedFixed = tween::kSpeedScale;
                    if (!tween::CheckedSpeedToFixed(static_cast<double>(cmd.f3), speedFixed)) {
                        rcpt.errorCode = pc::ContractError::InvalidArgument;
                        break;
                    }
                    playbackSpeed = static_cast<double>(cmd.f3);
                }

                tween::CubicBezierEaseParams bezierParams{};
                if (isCubicBezier) {
                    bezierParams = UnpackCubicBezierQ3_12(cmd.valueBits);
                    if (!bezierParams.IsValid()) {
                        rcpt.errorCode = pc::ContractError::InvalidArgument;
                        break;
                    }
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
                tween::TimeNs durNs = tween::MillisecondsToNs(250);
                if (cmd.f2 > 0.0f) {
                    if (!tween::CheckedSecondsToNs(static_cast<double>(cmd.f2), durNs)) {
                        rcpt.errorCode = pc::ContractError::InvalidArgument;
                        break;
                    }
                }
                const tween::TweenSegmentSpec seg = isCubicBezier
                    ? tween::TweenSegmentSpec::FromToCubicBezier(
                          key, tween::PropertyValue::Scalar(cmd.f0), tween::PropertyValue::Scalar(cmd.f1), durNs,
                          bezierParams, 0)
                    : tween::TweenSegmentSpec::FromTo(
                          key, tween::PropertyValue::Scalar(cmd.f0), tween::PropertyValue::Scalar(cmd.f1), durNs,
                          static_cast<tween::EaseType>(cmd.u32B), 0);

                tween::PlanLimits pl{};
                tween::TweenSequencePlan seqPlan(allocator, dom, repeatCfg, pl);
                Result<void> appRes = seqPlan.Append(seg);
                if (appRes.IsErr()) {
                    rcpt.errorCode = mapNonOkContractError(appRes.Code());
                    break;
                }
                Result<void> sealRes = seqPlan.Seal();
                if (sealRes.IsErr()) {
                    rcpt.errorCode = mapNonOkContractError(sealRes.Code());
                    break;
                }
                tween::SubmitOptions opts{};
                opts.conflictPolicy = tween::ConflictPolicy::Replace;
                opts.scopeId = b.nextTweenScopeId;
                opts.ownerTarget = key.target;
                opts.speed = playbackSpeed;
                Result<tween::RequestTicket> submitRes = b.tweenEngine->SubmitSequence(seqPlan, opts);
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
                if (startReversed) {
                    Result<void> revSetup = b.tweenEngine->Seek(actual.handle, seqPlan.Plan().totalDurationNs);
                    if (revSetup.IsOk()) {
                        revSetup = b.tweenEngine->Reverse(actual.handle);
                    }
                    if (revSetup.IsOk()) {
                        revSetup = b.tweenEngine->CommitPending(b.tweenPropertyBridge);
                    }
                    if (revSetup.IsErr()) {
                        (void)b.tweenEngine->Stop(actual.handle);
                        (void)b.tweenEngine->CommitPending(b.tweenPropertyBridge);
                        rcpt.errorCode = mapNonOkContractError(revSetup.Code());
                        break;
                    }
                }
                ++b.nextTweenScopeId;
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
                // cmd.u32A = playGen, cmd.f3 = seekSec or playbackRate.
                // cmd.flags == 0: 0=Pause, 1=Seek, 2=Stop, 3=Complete.
                // cmd.flags == 1 (Wave 9 extended): 0=Resume, 1=SetPlaybackRate, 2=Reverse, 3=Restart.
                if (cmd.flags > kTweenCtrlFlagExtended) {
                    rcpt.errorCode = pc::ContractError::InvalidArgument;
                    break;
                }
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
                const tween::TweenHandle targetHandle = foundRec->handle;
                const uint64_t targetInstId = foundRec->instanceId;
                if (!b.tweenEngine->IsAlive(targetHandle)) {
                    ClearTweenRecordsForHandle(b, targetHandle);
                    rcpt.errorCode = pc::ContractError::StaleLease;
                    break;
                }
                if (cmd.u32A != 0u && cmd.u32A != targetHandle.playGeneration) {
                    rcpt.errorCode = pc::ContractError::StaleLease;
                    break;
                }
                Result<void> ctrlRes = Result<void>::Failure(
                    MakeRuntimeError(ErrorCode::InvalidArgument, "invalid tween control action", op1));
                bool stoppedHandle = false;
                bool restartedHandle = false;
                tween::TweenHandle nextRestartHandle{};
                if (cmd.flags == 0u) {
                    switch (cmd.u32B) {
                        case 0u: // SCRIPT_TWEEN_PAUSE
                            ctrlRes = b.tweenEngine->Pause(targetHandle);
                            break;
                        case 1u: { // SCRIPT_TWEEN_SEEK
                            tween::TimeNs seekNs = 0;
                            if (!tween::CheckedSecondsToNs(static_cast<double>(cmd.f3), seekNs)) {
                                ctrlRes = Result<void>::Failure(
                                    MakeRuntimeError(ErrorCode::InvalidArgument, "invalid tween seek time", op1));
                            } else {
                                ctrlRes = b.tweenEngine->Seek(targetHandle, seekNs);
                            }
                            break;
                        }
                        case 2u: // SCRIPT_TWEEN_STOP
                            ctrlRes = b.tweenEngine->Stop(targetHandle);
                            stoppedHandle = ctrlRes.IsOk();
                            break;
                        case 3u: // SCRIPT_TWEEN_COMPLETE
                            ctrlRes = b.tweenEngine->Complete(targetHandle);
                            break;
                        default:
                            break;
                    }
                } else {
                    switch (cmd.u32B) {
                        case 0u: // Wave 9 Resume
                            ctrlRes = b.tweenEngine->Resume(targetHandle);
                            break;
                        case 1u: // Wave 9 SetPlaybackRate
                            ctrlRes = b.tweenEngine->SetPlaybackRate(targetHandle, static_cast<double>(cmd.f3));
                            break;
                        case 2u: // Wave 9 Reverse
                            ctrlRes = b.tweenEngine->Reverse(targetHandle);
                            break;
                        case 3u: { // Wave 9 Restart
                            Result<tween::TweenHandle> rr = b.tweenEngine->Restart(targetHandle);
                            if (rr.IsOk()) {
                                nextRestartHandle = rr.Value();
                                restartedHandle = true;
                                ctrlRes = Result<void>::Success();
                            } else {
                                ctrlRes = rr.GetError();
                            }
                            break;
                        }
                        default:
                            break;
                    }
                }
                if (ctrlRes.IsOk()) {
                    ctrlRes = b.tweenEngine->CommitPending(b.tweenPropertyBridge);
                }
                if (ctrlRes.IsOk()) {
                    if (stoppedHandle) {
                        ClearTweenRecordsForHandle(b, targetHandle);
                    } else if (restartedHandle) {
                        UpdateTweenRecordsHandle(b, targetHandle, nextRestartHandle);
                        rcpt.resultHandle = pc::PresentationHandle{
                            runtimeSessionId, pc::WorldKey{worldKey}, static_cast<uint32_t>(targetInstId), 1u,
                            nextRestartHandle.playGeneration, pc::ObjectKind::TweenInstance, 0u};
                    }
                    b.RefreshBoundSprites();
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
            case ScriptUnifiedOpCode::PresEffectBurst: {
                if ((cmd.targetLocalRef == 0u && cmd.keyA == 0u) || cmd.keyA >= UINT32_MAX ||
                    cmd.u32A == 0u || cmd.u32B == 0u || cmd.flags != 0u || cmd.u32C != 0u ||
                    !isfinite(cmd.f2) || cmd.f2 <= 0.0f) {
                    rcpt.errorCode = pc::ContractError::InvalidArgument;
                    break;
                }
                internal::ReclaimInactiveVfxSlots(b);
                internal::LiveVfxSlot* targetSlot = nullptr;
                bool sawStaleGen = false;
                for (size_t v = 0u; v < b.liveVfxSlots.Size(); ++v) {
                    auto& slot = b.liveVfxSlots.Data()[v];
                    if (!slot.active || slot.worldKey != worldKey) {
                        continue;
                    }
                    const bool identified = cmd.keyA != 0u
                        ? slot.instanceId == cmd.keyA
                        : (slot.createdBatchTick == effectiveTick && slot.localRef == cmd.targetLocalRef);
                    if (!identified) {
                        continue;
                    }
                    if (slot.playGeneration != cmd.u32A) {
                        sawStaleGen = true;
                        continue;
                    }
                    targetSlot = &slot;
                    break;
                }
                if (targetSlot == nullptr) {
                    rcpt.errorCode = sawStaleGen ? pc::ContractError::StaleLease : pc::ContractError::NotFound;
                    break;
                }
                if (targetSlot->gpu.Active()) {
                    rcpt.errorCode = pc::ContractError::UnsupportedPlatform;
                    break;
                }
                if (!targetSlot->instance.IsInitialized() || targetSlot->instance.IsFinished()) {
                    rcpt.errorCode = pc::ContractError::StaleLease;
                    break;
                }
                Result<void> burstRes = targetSlot->instance.StageUniformScale(cmd.f2);
                if (burstRes.IsOk()) {
                    burstRes = targetSlot->instance.StageExplicitBurst(cmd.u32B, UINT32_MAX);
                }
                if (burstRes.IsOk()) {
                    burstRes = targetSlot->instance.CommitOverrides();
                }
                if (burstRes.IsErr()) {
                    targetSlot->instance.RollbackOverrides();
                    rcpt.errorCode = mapNonOkContractError(burstRes.Code());
                    break;
                }
                rcpt.status = pc::ReceiptStatus::Published;
                rcpt.errorCode = pc::ContractError::Ok;
                rcpt.leaseVersion = b.nef1CatalogVersion;
                rcpt.resultHandle = pc::PresentationHandle{
                    runtimeSessionId, pc::WorldKey{worldKey}, static_cast<uint32_t>(targetSlot->instanceId), 1u,
                    targetSlot->playGeneration, pc::ObjectKind::EffectInstance, 0u};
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
            case ScriptUnifiedOpCode::PresTimeSubscribe: {
                if (cmd.targetLocalRef == 0u || cmd.keyA == 0u || cmd.keyB == 0u || cmd.u32A == 0u ||
                    cmd.flags != 0u || cmd.u32C != 0u || !isfinite(cmd.f0) || !isfinite(cmd.f1) ||
                    !isfinite(cmd.f2) || !isfinite(cmd.f3) || cmd.f0 < 0.0f) {
                    rcpt.errorCode = pc::ContractError::InvalidArgument;
                    break;
                }
                if (cmd.u32B != 0u) {
                    if (cmd.u32B <= static_cast<uint32_t>(pc::ClockDomain::SimulationFixed)) {
                        rcpt.errorCode = pc::ContractError::InvalidState;
                        break;
                    }
                    if (cmd.u32B > static_cast<uint32_t>(pc::ClockDomain::InstanceLocal)) {
                        rcpt.errorCode = pc::ContractError::InvalidArgument;
                        break;
                    }
                }
                if (b.clockController.Session() != runtimeSessionId || b.clockController.WorldKey() != worldKey) {
                    rcpt.errorCode = pc::ContractError::InvalidState;
                    break;
                }
                const Result<int64_t> markerUnitsRes =
                    nova::presentation::time::SecondsToTimeUnits(static_cast<double>(cmd.f0));
                if (markerUnitsRes.IsErr()) {
                    rcpt.errorCode = mapNonOkContractError(markerUnitsRes.Code());
                    break;
                }
                const int64_t markerUnits = markerUnitsRes.Value();

                ReclaimDeadTweenRecords(b);
                internal::ReclaimInactiveVfxSlots(b);

                EntityRef resolvedEntity{};
                uint32_t resolvedSlot = 0u;
                uint32_t resolvedTargetGen = 0u;
                uint32_t resolvedPlayGen = 0u;
                pc::ObjectKind resolvedKind = pc::ObjectKind::Invalid;
                nova::presentation::time::ClockDomain resolvedDomain =
                    nova::presentation::time::ClockDomain::Presentation;
                bool targetMatched = false;
                bool targetStaleGen = false;

                // 1. Check live VFX instances created in this batch.
                for (size_t v = 0u; v < b.liveVfxSlots.Size(); ++v) {
                    const auto& slot = b.liveVfxSlots.Data()[v];
                    if (!slot.active || slot.worldKey != worldKey ||
                        slot.createdBatchTick != effectiveTick || slot.localRef != cmd.targetLocalRef) {
                        continue;
                    }
                    if (slot.playGeneration != cmd.u32A) {
                        targetStaleGen = true;
                        break;
                    }
                    const bool alive = slot.gpu.Active()
                        ? !slot.gpu.Finished()
                        : (slot.instance.IsInitialized() && !slot.instance.IsFinished());
                    if (!alive) {
                        targetStaleGen = true;
                        break;
                    }
                    resolvedSlot = static_cast<uint32_t>(slot.instanceId);
                    resolvedTargetGen = 1u;
                    resolvedPlayGen = slot.playGeneration;
                    resolvedKind = pc::ObjectKind::EffectInstance;
                    resolvedDomain = slot.worldScaled ? nova::presentation::time::ClockDomain::Presentation
                                                      : nova::presentation::time::ClockDomain::UiUnscaled;
                    targetMatched = true;
                    break;
                }

                // 2. Check live Tween instances created in this batch.
                if (!targetMatched && !targetStaleGen) {
                    for (size_t ti = 0u; ti < b.activeTweens.Size(); ++ti) {
                        const auto& rec = b.activeTweens[ti];
                        if (!rec.active || rec.worldKey != worldKey ||
                            rec.createdBatchTick != effectiveTick || rec.localRef != cmd.targetLocalRef) {
                            continue;
                        }
                        if (!b.tweenEngine || !b.tweenEngine->IsAlive(rec.handle) ||
                            rec.handle.playGeneration != cmd.u32A) {
                            targetStaleGen = true;
                            break;
                        }
                        resolvedSlot = static_cast<uint32_t>(rec.instanceId);
                        resolvedTargetGen = 1u;
                        resolvedPlayGen = rec.handle.playGeneration;
                        resolvedKind = pc::ObjectKind::TweenInstance;
                        const Result<tween::TweenInspectInfo> info = b.tweenEngine->Inspect(rec.handle);
                        if (info.IsOk() && info.Value().domain == tween::TimeDomain::UiUnscaled) {
                            resolvedDomain = nova::presentation::time::ClockDomain::UiUnscaled;
                        } else {
                            resolvedDomain = nova::presentation::time::ClockDomain::Presentation;
                        }
                        targetMatched = true;
                        break;
                    }
                }

                // 3. Check live presentation entities created in this batch.
                if (!targetMatched && !targetStaleGen) {
                    const auto* ent = b.FindBatchEntity(cmd.targetLocalRef);
                    if (ent != nullptr && b.presentationScene && b.presentationScene->IsAlive(ent->entity)) {
                        if (cmd.u32A != 1u) {
                            targetStaleGen = true;
                        } else {
                            resolvedEntity = ent->entity;
                            resolvedSlot = ent->entity.local.Index() + 1u;
                            resolvedTargetGen = ent->entity.local.Generation();
                            resolvedPlayGen = 1u;
                            resolvedKind = pc::ObjectKind::Entity;
                            resolvedDomain = nova::presentation::time::ClockDomain::Presentation;
                            targetMatched = true;
                        }
                    }
                }

                if (!targetMatched) {
                    rcpt.errorCode = targetStaleGen ? pc::ContractError::StaleLease : pc::ContractError::NotFound;
                    break;
                }

                if (cmd.u32B == static_cast<uint32_t>(pc::ClockDomain::UiUnscaled)) {
                    resolvedDomain = nova::presentation::time::ClockDomain::UiUnscaled;
                } else if (cmd.u32B == static_cast<uint32_t>(pc::ClockDomain::VisualFrame)) {
                    resolvedDomain = nova::presentation::time::ClockDomain::Presentation;
                }

                const nova::presentation::time::PlaybackRootId rootId{
                    runtimeSessionId, worldKey, resolvedSlot, resolvedTargetGen, resolvedPlayGen};
                const nova::presentation::time::MarkerSpec markerSpec{
                    static_cast<uint32_t>(cmd.keyA & UINT64_C(0xFFFFFFFF)), markerUnits};
                if (!rootId.IsValid() || !markerSpec.IsWithinDuration(markerUnits)) {
                    rcpt.errorCode = pc::ContractError::InvalidArgument;
                    break;
                }

                uint32_t publishedSubGen = 0u;
                pc::ContractError regErr = pc::ContractError::Ok;
                {
                    TimeSubSpinGuard guard(gTimeSubLock);
                    PruneLiveTimeSubscriptionsLocked(&renderer, b, runtimeSessionId, worldKey);

                    size_t exactIdx = gTimeSubscriptions.Size();
                    size_t conflictIdx = gTimeSubscriptions.Size();
                    size_t freeIdx = gTimeSubscriptions.Size();
                    for (size_t s = 0u; s < gTimeSubscriptions.Size(); ++s) {
                        const LiveTimeSubscriptionEntry& e = gTimeSubscriptions[s];
                        if (!e.active) {
                            if (freeIdx == gTimeSubscriptions.Size()) {
                                freeIdx = s;
                            }
                            continue;
                        }
                        if (e.ownerRenderer == &renderer && e.ownerBundle == &b &&
                            e.session == runtimeSessionId && e.worldKey == worldKey &&
                            e.subscriptionKey == cmd.keyB) {
                            if (e.targetKind == resolvedKind && e.targetSlot == resolvedSlot &&
                                e.targetGeneration == resolvedTargetGen &&
                                e.targetPlayGeneration == resolvedPlayGen && e.eventKey == cmd.keyA &&
                                e.sourceDomain == resolvedDomain && e.markerTimeUnits == markerUnits) {
                                exactIdx = s;
                            } else {
                                conflictIdx = s;
                            }
                            break;
                        }
                    }

                    if (conflictIdx < gTimeSubscriptions.Size()) {
                        regErr = pc::ContractError::AlreadyExists;
                    } else if (exactIdx < gTimeSubscriptions.Size()) {
                        publishedSubGen = gTimeSubscriptions[exactIdx].subscriptionGeneration;
                    } else if (freeIdx < gTimeSubscriptions.Size()) {
                        LiveTimeSubscriptionEntry& slot = gTimeSubscriptions[freeIdx];
                        const uint32_t nextGen =
                            slot.subscriptionGeneration == UINT32_MAX ? 1u : (slot.subscriptionGeneration + 1u);
                        slot.active = true;
                        slot.ownerRenderer = &renderer;
                        slot.ownerBundle = &b;
                        slot.session = runtimeSessionId;
                        slot.worldKey = worldKey;
                        slot.eventKey = cmd.keyA;
                        slot.subscriptionKey = cmd.keyB;
                        slot.targetEntity = resolvedEntity;
                        slot.targetSlot = resolvedSlot;
                        slot.targetGeneration = resolvedTargetGen;
                        slot.targetPlayGeneration = resolvedPlayGen;
                        slot.targetKind = resolvedKind;
                        slot.sourceDomain = resolvedDomain;
                        slot.subscriptionGeneration = nextGen;
                        slot.markerTimeUnits = markerUnits;
                        slot.registeredAtTick = effectiveTick;
                        slot.registeredUpdateSeq = b.clockController.PresentationUpdateSeq();
                        publishedSubGen = nextGen;
                    } else {
                        regErr = pc::ContractError::OutOfCapacity;
                    }
                }

                if (regErr != pc::ContractError::Ok || publishedSubGen == 0u) {
                    rcpt.errorCode = (regErr != pc::ContractError::Ok) ? regErr : pc::ContractError::InternalError;
                    break;
                }
                const uint64_t clockLease = b.clockController.CommittedTick() > 0u
                    ? b.clockController.CommittedTick()
                    : effectiveTick;
                rcpt.status = pc::ReceiptStatus::Published;
                rcpt.errorCode = pc::ContractError::Ok;
                rcpt.leaseVersion = clockLease;
                rcpt.resultHandle = pc::PresentationHandle{
                    runtimeSessionId, pc::WorldKey{worldKey}, resolvedSlot, publishedSubGen,
                    resolvedPlayGen, resolvedKind, 0u};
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
    b.batchEntities.Clear();
}

namespace presentation {

uint64_t PackRuntimeTweenCubicBezierQ3_12(float x1, float y1, float x2, float y2) noexcept {
    return static_cast<uint64_t>(PackCubicBezierLaneQ3_12(x1)) |
           (static_cast<uint64_t>(PackCubicBezierLaneQ3_12(y1)) << 16u) |
           (static_cast<uint64_t>(PackCubicBezierLaneQ3_12(x2)) << 32u) |
           (static_cast<uint64_t>(PackCubicBezierLaneQ3_12(y2)) << 48u);
}

Result<tween::PropertyBindingKey> ResolveRuntimePresentationPropertyKey(
    const Runtime2DApp& app, uint64_t uuidHigh, uint64_t uuidLow, uint64_t componentStableKey,
    uint32_t fieldId) noexcept {
    if (!app.IsInitialized() || componentStableKey == 0u || fieldId == 0u) {
        return MakeRuntimeError(ErrorCode::InvalidArgument, "invalid presentation property key arguments", 160u);
    }
    Runtime2DAppImpl* impl = internal::LookupRuntimeImplByRenderer(app.Renderer());
    if (impl == nullptr || !impl->livePresentation.bundle) {
        return MakeRuntimeError(ErrorCode::InvalidState, "presentation runtime unavailable", 160u);
    }
    auto& b = *impl->livePresentation.bundle;
    if (!b.presentationScene || b.presentationScene->World() != impl->activeWorldKey) {
        return MakeRuntimeError(ErrorCode::InvalidState, "presentation scene inactive", 160u);
    }
    const EntityRef entity = b.presentationScene->ResolveUuid(EntityUUID{uuidHigh, uuidLow});
    if (!b.presentationScene->IsAlive(entity)) {
        return MakeRuntimeError(ErrorCode::NotFound, "presentation entity not found in active world", 161u);
    }
    tween::PropertyBindingKey key{};
    key.target.entityHandleRaw = entity.local.raw;
    key.target.componentStableKey = componentStableKey;
    key.target.leaseGeneration = entity.world;
    key.fieldId = fieldId;
    key.layoutGeneration = 1u;
    b.tweenPropertyBridge.Bind(*b.presentationScene);
    const ErrorCode check = b.tweenPropertyBridge.ValidateTarget(key);
    if (check != ErrorCode::Ok) {
        return MakeRuntimeError(check, "presentation property key validation failed", 162u);
    }
    return key;
}

Result<tween::TweenHandle> SubmitRuntimeTweenSequence(
    Runtime2DApp& app, const tween::TweenSequencePlan& sequence, const tween::SubmitOptions& options) noexcept {
    if (!app.IsInitialized()) {
        return MakeRuntimeError(ErrorCode::InvalidState, "Runtime2DApp not initialized", 163u);
    }
    Runtime2DAppImpl* impl = internal::LookupRuntimeImplByRenderer(app.Renderer());
    if (impl == nullptr) {
        return MakeRuntimeError(ErrorCode::InvalidState, "Runtime2DApp coordinator unavailable", 163u);
    }
    if (!sequence.IsSealed()) {
        return MakeRuntimeError(ErrorCode::InvalidArgument, "TweenSequencePlan must be sealed before submission", 164u);
    }
    return SubmitComposedTweenPlan(*impl, sequence.Plan(), options, &sequence, nullptr);
}

Result<tween::TweenHandle> SubmitRuntimeTweenGroup(
    Runtime2DApp& app, const tween::TweenGroup& group, const tween::SubmitOptions& options) noexcept {
    if (!app.IsInitialized()) {
        return MakeRuntimeError(ErrorCode::InvalidState, "Runtime2DApp not initialized", 165u);
    }
    Runtime2DAppImpl* impl = internal::LookupRuntimeImplByRenderer(app.Renderer());
    if (impl == nullptr) {
        return MakeRuntimeError(ErrorCode::InvalidState, "Runtime2DApp coordinator unavailable", 165u);
    }
    if (!group.IsSealed()) {
        return MakeRuntimeError(ErrorCode::InvalidArgument, "TweenGroup must be sealed before submission", 166u);
    }
    return SubmitComposedTweenPlan(*impl, group.Plan(), options, nullptr, &group);
}

Result<void> SetRuntimeTweenPlaybackRate(Runtime2DApp& app, tween::TweenHandle handle, double playbackRate) noexcept {
    if (!app.IsInitialized()) {
        return MakeRuntimeError(ErrorCode::InvalidState, "Runtime2DApp not initialized", 167u);
    }
    Runtime2DAppImpl* impl = internal::LookupRuntimeImplByRenderer(app.Renderer());
    if (impl == nullptr || !impl->livePresentation.bundle || !impl->livePresentation.bundle->tweenEngine) {
        return MakeRuntimeError(ErrorCode::InvalidState, "presentation tween runtime unavailable", 167u);
    }
    auto& b = *impl->livePresentation.bundle;
    if (handle.worldKey != (impl->activeWorldKey != 0u ? impl->activeWorldKey : 1u)) {
        return MakeRuntimeError(ErrorCode::CrossContext, "tween handle belongs to retired world", 167u);
    }
    b.tweenPropertyBridge.Bind(*b.presentationScene);
    Result<void> res = b.tweenEngine->SetPlaybackRate(handle, playbackRate);
    if (res.IsOk()) {
        res = b.tweenEngine->CommitPending(b.tweenPropertyBridge);
    }
    return res;
}

Result<void> ReverseRuntimeTween(Runtime2DApp& app, tween::TweenHandle handle) noexcept {
    if (!app.IsInitialized()) {
        return MakeRuntimeError(ErrorCode::InvalidState, "Runtime2DApp not initialized", 168u);
    }
    Runtime2DAppImpl* impl = internal::LookupRuntimeImplByRenderer(app.Renderer());
    if (impl == nullptr || !impl->livePresentation.bundle || !impl->livePresentation.bundle->tweenEngine) {
        return MakeRuntimeError(ErrorCode::InvalidState, "presentation tween runtime unavailable", 168u);
    }
    auto& b = *impl->livePresentation.bundle;
    if (handle.worldKey != (impl->activeWorldKey != 0u ? impl->activeWorldKey : 1u)) {
        return MakeRuntimeError(ErrorCode::CrossContext, "tween handle belongs to retired world", 168u);
    }
    b.tweenPropertyBridge.Bind(*b.presentationScene);
    Result<void> res = b.tweenEngine->Reverse(handle);
    if (res.IsOk()) {
        res = b.tweenEngine->CommitPending(b.tweenPropertyBridge);
    }
    return res;
}

Result<void> PauseRuntimeTween(Runtime2DApp& app, tween::TweenHandle handle) noexcept {
    if (!app.IsInitialized()) {
        return MakeRuntimeError(ErrorCode::InvalidState, "Runtime2DApp not initialized", 169u);
    }
    Runtime2DAppImpl* impl = internal::LookupRuntimeImplByRenderer(app.Renderer());
    if (impl == nullptr || !impl->livePresentation.bundle || !impl->livePresentation.bundle->tweenEngine) {
        return MakeRuntimeError(ErrorCode::InvalidState, "presentation tween runtime unavailable", 169u);
    }
    auto& b = *impl->livePresentation.bundle;
    if (handle.worldKey != (impl->activeWorldKey != 0u ? impl->activeWorldKey : 1u)) {
        return MakeRuntimeError(ErrorCode::CrossContext, "tween handle belongs to retired world", 169u);
    }
    b.tweenPropertyBridge.Bind(*b.presentationScene);
    Result<void> res = b.tweenEngine->Pause(handle);
    if (res.IsOk()) {
        res = b.tweenEngine->CommitPending(b.tweenPropertyBridge);
    }
    return res;
}

Result<void> ResumeRuntimeTween(Runtime2DApp& app, tween::TweenHandle handle) noexcept {
    if (!app.IsInitialized()) {
        return MakeRuntimeError(ErrorCode::InvalidState, "Runtime2DApp not initialized", 170u);
    }
    Runtime2DAppImpl* impl = internal::LookupRuntimeImplByRenderer(app.Renderer());
    if (impl == nullptr || !impl->livePresentation.bundle || !impl->livePresentation.bundle->tweenEngine) {
        return MakeRuntimeError(ErrorCode::InvalidState, "presentation tween runtime unavailable", 170u);
    }
    auto& b = *impl->livePresentation.bundle;
    if (handle.worldKey != (impl->activeWorldKey != 0u ? impl->activeWorldKey : 1u)) {
        return MakeRuntimeError(ErrorCode::CrossContext, "tween handle belongs to retired world", 170u);
    }
    b.tweenPropertyBridge.Bind(*b.presentationScene);
    Result<void> res = b.tweenEngine->Resume(handle);
    if (res.IsOk()) {
        res = b.tweenEngine->CommitPending(b.tweenPropertyBridge);
    }
    return res;
}

Result<void> SeekRuntimeTween(Runtime2DApp& app, tween::TweenHandle handle, tween::TimeNs totalTimeNs) noexcept {
    if (!app.IsInitialized()) {
        return MakeRuntimeError(ErrorCode::InvalidState, "Runtime2DApp not initialized", 171u);
    }
    Runtime2DAppImpl* impl = internal::LookupRuntimeImplByRenderer(app.Renderer());
    if (impl == nullptr || !impl->livePresentation.bundle || !impl->livePresentation.bundle->tweenEngine) {
        return MakeRuntimeError(ErrorCode::InvalidState, "presentation tween runtime unavailable", 171u);
    }
    auto& b = *impl->livePresentation.bundle;
    if (handle.worldKey != (impl->activeWorldKey != 0u ? impl->activeWorldKey : 1u)) {
        return MakeRuntimeError(ErrorCode::CrossContext, "tween handle belongs to retired world", 171u);
    }
    b.tweenPropertyBridge.Bind(*b.presentationScene);
    Result<void> res = b.tweenEngine->Seek(handle, totalTimeNs);
    if (res.IsOk()) {
        res = b.tweenEngine->CommitPending(b.tweenPropertyBridge);
    }
    if (res.IsOk()) {
        b.RefreshBoundSprites();
    }
    return res;
}

Result<void> StopRuntimeTween(Runtime2DApp& app, tween::TweenHandle handle) noexcept {
    if (!app.IsInitialized()) {
        return MakeRuntimeError(ErrorCode::InvalidState, "Runtime2DApp not initialized", 172u);
    }
    Runtime2DAppImpl* impl = internal::LookupRuntimeImplByRenderer(app.Renderer());
    if (impl == nullptr || !impl->livePresentation.bundle || !impl->livePresentation.bundle->tweenEngine) {
        return MakeRuntimeError(ErrorCode::InvalidState, "presentation tween runtime unavailable", 172u);
    }
    auto& b = *impl->livePresentation.bundle;
    if (handle.worldKey != (impl->activeWorldKey != 0u ? impl->activeWorldKey : 1u)) {
        return MakeRuntimeError(ErrorCode::CrossContext, "tween handle belongs to retired world", 172u);
    }
    b.tweenPropertyBridge.Bind(*b.presentationScene);
    Result<void> res = b.tweenEngine->Stop(handle);
    if (res.IsOk()) {
        res = b.tweenEngine->CommitPending(b.tweenPropertyBridge);
    }
    if (res.IsOk()) {
        ClearTweenRecordsForHandle(b, handle);
    }
    return res;
}

Result<tween::TweenHandle> RestartRuntimeTween(Runtime2DApp& app, tween::TweenHandle handle) noexcept {
    if (!app.IsInitialized()) {
        return MakeRuntimeError(ErrorCode::InvalidState, "Runtime2DApp not initialized", 173u);
    }
    Runtime2DAppImpl* impl = internal::LookupRuntimeImplByRenderer(app.Renderer());
    if (impl == nullptr || !impl->livePresentation.bundle || !impl->livePresentation.bundle->tweenEngine) {
        return MakeRuntimeError(ErrorCode::InvalidState, "presentation tween runtime unavailable", 173u);
    }
    auto& b = *impl->livePresentation.bundle;
    if (handle.worldKey != (impl->activeWorldKey != 0u ? impl->activeWorldKey : 1u)) {
        return MakeRuntimeError(ErrorCode::CrossContext, "tween handle belongs to retired world", 173u);
    }
    b.tweenPropertyBridge.Bind(*b.presentationScene);
    Result<tween::TweenHandle> rr = b.tweenEngine->Restart(handle);
    if (rr.IsErr()) {
        return rr.GetError();
    }
    Result<void> committed = b.tweenEngine->CommitPending(b.tweenPropertyBridge);
    if (committed.IsErr()) {
        return committed.GetError();
    }
    UpdateTweenRecordsHandle(b, handle, rr.Value());
    b.RefreshBoundSprites();
    return rr.Value();
}

Result<tween::TweenInspectInfo> InspectRuntimeTween(const Runtime2DApp& app, tween::TweenHandle handle) noexcept {
    if (!app.IsInitialized()) {
        return MakeRuntimeError(ErrorCode::InvalidState, "Runtime2DApp not initialized", 174u);
    }
    const Runtime2DAppImpl* impl = internal::LookupRuntimeImplByRenderer(app.Renderer());
    if (impl == nullptr || !impl->livePresentation.bundle || !impl->livePresentation.bundle->tweenEngine) {
        return MakeRuntimeError(ErrorCode::InvalidState, "presentation tween runtime unavailable", 174u);
    }
    if (handle.worldKey != (impl->activeWorldKey != 0u ? impl->activeWorldKey : 1u)) {
        return MakeRuntimeError(ErrorCode::CrossContext, "tween handle belongs to retired world", 174u);
    }
    return impl->livePresentation.bundle->tweenEngine->Inspect(handle);
}

#if defined(NOVA_ENABLE_SPINE) && NOVA_ENABLE_SPINE
namespace {

struct ResolvedLiveSpineActor {
    internal::RuntimeSpine* spine = nullptr;
    const scene::PresentationScene* scene = nullptr;
    EntityRef entity{};
};

[[nodiscard]] Result<ResolvedLiveSpineActor> ResolveLiveSpineActor(const Runtime2DApp& app, EntityUUID actorUuid,
                                                                   uint32_t diagPos) noexcept {
    if (!app.IsInitialized()) {
        return MakeRuntimeError(ErrorCode::InvalidState, "Runtime2DApp not initialized", diagPos);
    }
    if (!actorUuid.Valid()) {
        return MakeRuntimeError(ErrorCode::InvalidArgument, "Spine actor UUID must be non-zero", diagPos);
    }
    Runtime2DAppImpl* impl = internal::LookupRuntimeImplByRenderer(app.Renderer());
    if (impl == nullptr || !impl->livePresentation.bundle) {
        return MakeRuntimeError(ErrorCode::InvalidState, "presentation runtime unavailable", diagPos);
    }
    auto& b = *impl->livePresentation.bundle;
    if (!b.activeProfileConfig.enableSpine || !b.spineActors || !b.presentationScene ||
        b.presentationScene->World() != impl->activeWorldKey) {
        return MakeRuntimeError(ErrorCode::UnsupportedPlatform, "Spine runtime unavailable for active world", diagPos);
    }
    const EntityRef entity = b.presentationScene->ResolveUuid(actorUuid);
    if (!b.presentationScene->IsAlive(entity) || !b.spineActors->HasLiveActor(*b.presentationScene, entity)) {
        return MakeRuntimeError(ErrorCode::NotFound, "live Spine actor not found in active world", diagPos);
    }
    return ResolvedLiveSpineActor{b.spineActors.Get(), b.presentationScene.Get(), entity};
}

} // namespace

Result<void> SetRuntimeSpineMixRuleTable(Runtime2DApp& app, EntityUUID actorUuid,
                                         const spine_2d::SpineMixRuleTable& table) noexcept {
    const auto resolved = ResolveLiveSpineActor(app, actorUuid, 180u);
    if (resolved.IsErr()) return resolved.GetError();
    return resolved.Value().spine->SetMixRuleTable(*resolved.Value().scene, resolved.Value().entity, table);
}

Result<void> SetRuntimeSpineMixDuration(Runtime2DApp& app, EntityUUID actorUuid, StringView fromAnim,
                                        StringView toAnim, float durationSec) noexcept {
    const auto resolved = ResolveLiveSpineActor(app, actorUuid, 181u);
    if (resolved.IsErr()) return resolved.GetError();
    return resolved.Value().spine->SetMixDuration(*resolved.Value().scene, resolved.Value().entity, fromAnim, toAnim,
                                                  durationSec);
}

Result<void> SetRuntimeSpineDefaultMixDuration(Runtime2DApp& app, EntityUUID actorUuid, float durationSec) noexcept {
    const auto resolved = ResolveLiveSpineActor(app, actorUuid, 182u);
    if (resolved.IsErr()) return resolved.GetError();
    return resolved.Value().spine->SetDefaultMixDuration(*resolved.Value().scene, resolved.Value().entity, durationSec);
}

Result<float> QueryRuntimeSpineLastAppliedMixDuration(const Runtime2DApp& app, EntityUUID actorUuid,
                                                      uint32_t trackIndex) noexcept {
    const auto resolved = ResolveLiveSpineActor(app, actorUuid, 183u);
    if (resolved.IsErr()) return resolved.GetError();
    return resolved.Value().spine->QueryLastAppliedMixDuration(*resolved.Value().scene, resolved.Value().entity,
                                                               trackIndex);
}

Result<uint64_t> PlayRuntimeSpineAnimationByName(Runtime2DApp& app, EntityUUID actorUuid, uint32_t trackIndex,
                                                 StringView animName, bool loop, float mixDurationOverride) noexcept {
    const auto resolved = ResolveLiveSpineActor(app, actorUuid, 184u);
    if (resolved.IsErr()) return resolved.GetError();
    return resolved.Value().spine->PlayAnimationByName(*resolved.Value().scene, resolved.Value().entity, trackIndex,
                                                       animName, loop, mixDurationOverride);
}

Result<void> ApplyRuntimeSpineCompositeSkin(Runtime2DApp& app, EntityUUID actorUuid,
                                            const spine_2d::SpineCompositeSkinSpec& spec) noexcept {
    const auto resolved = ResolveLiveSpineActor(app, actorUuid, 185u);
    if (resolved.IsErr()) return resolved.GetError();
    return resolved.Value().spine->ApplyCompositeSkin(*resolved.Value().scene, resolved.Value().entity, spec);
}

Result<spine_2d::SpineCompositeSkinSpec> QueryRuntimeSpineActiveCompositeSkin(const Runtime2DApp& app,
                                                                              EntityUUID actorUuid) noexcept {
    const auto resolved = ResolveLiveSpineActor(app, actorUuid, 186u);
    if (resolved.IsErr()) return resolved.GetError();
    return resolved.Value().spine->QueryActiveCompositeSkin(*resolved.Value().scene, resolved.Value().entity);
}

Result<void> QueryRuntimeSpineBoneSocketTransform(const Runtime2DApp& app, EntityUUID actorUuid, StringView boneName,
                                                  spine_2d::SpineBoneSocketTransform& outSocket) noexcept {
    const auto resolved = ResolveLiveSpineActor(app, actorUuid, 187u);
    if (resolved.IsErr()) return resolved.GetError();
    return resolved.Value().spine->QueryBoneSocketTransform(*resolved.Value().scene, resolved.Value().entity, boneName,
                                                            outSocket);
}

Result<uint32_t> DrainRuntimeSpineAnimationEvents(Runtime2DApp& app, EntityUUID actorUuid,
                                                  Span<spine_2d::SpineAnimationEvent> outEvents) noexcept {
    const auto resolved = ResolveLiveSpineActor(app, actorUuid, 188u);
    if (resolved.IsErr()) return resolved.GetError();
    return resolved.Value().spine->DrainAnimationEvents(*resolved.Value().scene, resolved.Value().entity, outEvents);
}

Result<spine_2d::SpineDiagnostics> QueryRuntimeSpineDiagnostics(const Runtime2DApp& app) noexcept {
    if (!app.IsInitialized()) {
        return MakeRuntimeError(ErrorCode::InvalidState, "Runtime2DApp not initialized", 189u);
    }
    const Runtime2DAppImpl* impl = internal::LookupRuntimeImplByRenderer(app.Renderer());
    if (impl == nullptr || !impl->livePresentation.bundle) {
        return MakeRuntimeError(ErrorCode::InvalidState, "presentation runtime unavailable", 189u);
    }
    const auto& b = *impl->livePresentation.bundle;
    if (!b.activeProfileConfig.enableSpine || !b.spineActors) {
        return MakeRuntimeError(ErrorCode::UnsupportedPlatform, "Spine runtime unavailable", 189u);
    }
    return b.spineActors->Diagnostics();
}
#endif

} // namespace presentation

} // namespace nova::runtime2d
