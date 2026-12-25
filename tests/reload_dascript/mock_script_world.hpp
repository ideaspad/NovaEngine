#pragma once

#include "script_world_api.hpp"
#include <math.h>
#include <string.h>

namespace nova::runtime2d::test {

struct MockWorldField {
    uint64_t fieldId = 0u;
    uint32_t kind = 0u; // 0=i64, 1=f64, 2=bool
    int64_t i64Val = 0;
    double f64Val = 0.0;
    bool boolVal = false;
};

class MockScriptWorldContext final : public IScriptWorldContext {
public:
    MockScriptWorldContext() noexcept {
        BindUiFeedbackProvider();
        BindGameplayProvider();
        BindFeelInputProvider();
    }
    ~MockScriptWorldContext() override {
        ClearUiFeedbackQueries();
        ClearGameplayQueries();
        ClearFeelInputProvider();
    }
    MockScriptWorldContext(const MockScriptWorldContext&) = delete;
    MockScriptWorldContext& operator=(const MockScriptWorldContext&) = delete;

    // A small ordered feed for dual-host tests. Reset candidates cannot see the live world's receipts.
    PresentationReceiptSummary activeReceipts[3]{};
    uint64_t ackedIds[3]{};
    uint32_t activeCount = 0u;
    uint32_t ackCount = 0u;

    uint32_t ActivePresentationReceiptCount() const noexcept override {
        return stepInfo.phase == ScriptCallPhase::ResetCandidate ? 0u : activeCount;
    }
    bool ReadActivePresentationReceiptAt(uint32_t index, PresentationReceiptSummary& out) const noexcept override {
        out = PresentationReceiptSummary{};
        if (index >= ActivePresentationReceiptCount()) {
            return false;
        }
        out = activeReceipts[index];
        return true;
    }
    Result<nova::presentation::contract::CommandReceipt> QueryPresentationReceipt(uint64_t requestId) const noexcept override {
        using namespace nova::presentation::contract;
        for (uint32_t i = 0u; i < ActivePresentationReceiptCount(); ++i) {
            if (activeReceipts[i].requestId == requestId) {
                CommandReceipt receipt{};
                receipt.requestId = requestId;
                receipt.status = static_cast<ReceiptStatus>(activeReceipts[i].status);
                receipt.errorCode = static_cast<ContractError>(activeReceipts[i].errorCode);
                if (activeReceipts[i].resultHandle != 0u) {
                    receipt.resultHandle = PresentationHandle{
                        1u, WorldKey::Pack(1u, 1u), static_cast<uint32_t>(activeReceipts[i].resultHandle),
                        1u, activeReceipts[i].playGeneration, ObjectKind::Entity, 0u};
                }
                return Result<CommandReceipt>::Success(receipt);
            }
        }
        return IScriptWorldContext::QueryPresentationReceipt(requestId);
    }
    Result<void> AcknowledgePresentationReceipt(uint64_t requestId) noexcept override {
        for (uint32_t i = 0u; i < ActivePresentationReceiptCount() && ackCount < 3u; ++i) {
            if (activeReceipts[i].requestId == requestId) {
                ackedIds[ackCount++] = requestId;
                for (uint32_t j = i + 1u; j < activeCount; ++j) {
                    activeReceipts[j - 1u] = activeReceipts[j];
                }
                --activeCount;
                return Result<void>::Success();
            }
        }
        return IScriptWorldContext::AcknowledgePresentationReceipt(requestId);
    }

    ScriptStepInfo stepInfo{};
    Pcg32 rng{0x123456789ABCDEF0ULL, 1u}; // inc = 3u (proves CurrentRngIncrement parity!)

    ScriptActionState actions[65]{};
    uint32_t actionCount = 0u;

    bool keyHeld[512]{};

    ScriptPointerState pointers[17]{};
    uint32_t pointerCount = 0u;

    ScriptUiActionEvent uiEvents[kScriptMaxUiEventsPerStep + 1u]{};
    uint32_t uiEventCount = 0u;

    ScriptEntitySnapshot entities[300]{};
    uint32_t entityCount = 0u;

    // CORE-08: Staged presentation commands, Spine mix rules, event VFX rules & frame animation events.
    ScriptPresentationCmd stagedPresCmds[64]{};
    uint32_t stagedPresCmdCount = 0u;
    uint32_t presCreatedLocalRefs = 0u;
    ScriptSpineMixRuleCmd stagedSpineMixRules[16]{};
    uint32_t stagedSpineMixRuleCount = 0u;
    ScriptSpineEventVfxRuleCmd stagedSpineEventVfxRules[16]{};
    uint32_t stagedSpineEventVfxRuleCount = 0u;
    ScriptSpineAnimEventSummary spineAnimEvents[16]{};
    uint32_t spineAnimEventCount = 0u;

    Result<uint32_t> StagePresentationCommand(const ScriptPresentationCmd& cmd) noexcept override {
        using namespace nova::presentation::contract;
        const uint32_t nextOp = stagedPresCmdCount + 1u;
        const FirstError valErr = ValidatePresentationCommand(cmd, nextOp, presCreatedLocalRefs);
        if (valErr.HasError()) {
            LatchFirstError(valErr);
            return Result<uint32_t>::Failure(
                Error{ContractErrorToErrorCode(valErr.code), StringView("MockWorld"), StringView("invalid pres cmd"),
                      valErr.opIndex});
        }
        if (stagedPresCmdCount >= 64u) {
            const Error e{ErrorCode::OutOfCapacity, StringView("MockWorld"), StringView("pres cmd cap"), nextOp};
            LatchScriptFault(e);
            return Result<uint32_t>::Failure(e);
        }
        stagedPresCmds[stagedPresCmdCount++] = cmd;
        if (UnifiedOpCreatesLocalRef(cmd.opcode)) {
            ++presCreatedLocalRefs;
            return Result<uint32_t>::Success(presCreatedLocalRefs);
        }
        return Result<uint32_t>::Success(0u);
    }
    Result<void> StageSpineMixRule(const ScriptSpineMixRuleCmd& cmd) noexcept override {
        const uint32_t nextOp = stagedSpineMixRuleCount + 1u;
        const auto valErr = ValidateSpineMixRuleCmd(cmd, nextOp, presCreatedLocalRefs);
        if (valErr.HasError()) {
            LatchFirstError(valErr);
            return Result<void>::Failure(
                Error{ContractErrorToErrorCode(valErr.code), StringView("MockWorld"), StringView("invalid mix rule"),
                      valErr.opIndex});
        }
        if (stagedSpineMixRuleCount >= 16u) {
            const Error e{ErrorCode::OutOfCapacity, StringView("MockWorld"), StringView("mix rule cap"), nextOp};
            LatchScriptFault(e);
            return Result<void>::Failure(e);
        }
        stagedSpineMixRules[stagedSpineMixRuleCount++] = cmd;
        return Result<void>::Success();
    }
    Result<void> StageSpineEventVfxRule(const ScriptSpineEventVfxRuleCmd& cmd) noexcept override {
        const uint32_t nextOp = stagedSpineEventVfxRuleCount + 1u;
        const auto valErr = ValidateSpineEventVfxRuleCmd(cmd, nextOp, presCreatedLocalRefs);
        if (valErr.HasError()) {
            LatchFirstError(valErr);
            return Result<void>::Failure(
                Error{ContractErrorToErrorCode(valErr.code), StringView("MockWorld"),
                      StringView("invalid spine event vfx rule"), valErr.opIndex});
        }
        if (stagedSpineEventVfxRuleCount >= 16u) {
            const Error e{ErrorCode::OutOfCapacity, StringView("MockWorld"), StringView("event vfx cap"), nextOp};
            LatchScriptFault(e);
            return Result<void>::Failure(e);
        }
        stagedSpineEventVfxRules[stagedSpineEventVfxRuleCount++] = cmd;
        return Result<void>::Success();
    }
    uint32_t SpineAnimationEventCount() const noexcept override { return spineAnimEventCount; }
    bool ReadSpineAnimationEventAt(uint32_t index, ScriptSpineAnimEventSummary& out) const noexcept override {
        out = ScriptSpineAnimEventSummary{};
        if (index >= spineAnimEventCount || index >= 16u) {
            return false;
        }
        out = spineAnimEvents[index];
        return true;
    }

    uint64_t typeGuid = 0xC0FFEE01ULL;
    MockWorldField fields[kMaxScriptFields]{};
    uint32_t fieldCount = 0u;

    char localeTag[32] = "en-US";
    StringView localizedTitle{"Launch!", 6u}; // Deliberately not NUL-terminated at the view boundary.
    ScriptErrorLatch latch{};
    bool pendingLifecycle = false;

    // Recorded replay telemetry
    uint32_t spawnCount = 0u;
    ScriptSpawnEntityDesc lastSpawn{};
    uint32_t destroyCount = 0u;
    ScriptEntityUuid lastDestroy{};
    uint32_t parentCount = 0u;
    ScriptEntityUuid lastParentChildUuid{};
    ScriptEntityUuid lastParentUuid{};
    uint32_t transformCount = 0u;
    ScriptEntityUuid lastTransformUuid{};
    ScriptTransform2D lastTransform{};
    uint32_t propsCount = 0u;
    ScriptEntityUuid lastPropsUuid{};
    ScriptEntityPropsPatch lastProps{};
    uint32_t spriteCount = 0u;
    ScriptEntityUuid lastSpriteUuid{};
    ScriptSpriteVisualDesc lastSprite{};
    uint32_t cameraCount = 0u;
    ScriptCameraRequest lastCamera{};
    uint32_t vfxCount = 0u;
    ScriptVfxEventRequest lastVfx{};
    uint32_t uiBindI32Count = 0u;
    int32_t lastUiBindI32 = 0;
    uint32_t uiBindF32Count = 0u;
    float lastUiBindF32 = 0.0f;
    uint32_t uiBindBoolCount = 0u;
    bool lastUiBindBool = false;
    uint32_t uiBindTextCount = 0u;
    char lastUiBindText[128]{};
    uint32_t uiWindowCount = 0u;
    ScriptUiWindowCommandKind lastWindowKind = ScriptUiWindowCommandKind::Push;
    uint32_t localeSwitchCount = 0u;
    char lastLocaleSwitch[32]{};
    uint32_t levelSwitchCount = 0u;
    uint32_t lastLevelId = 0u;
    uint32_t restartCount = 0u;
    uint32_t pauseCount = 0u;
    bool lastPauseState = false;
    uint32_t rngSteps = 0u;
    bool rejectNextSpawn = false;

    // Wave 10/11 spatial query & camera feel telemetry
    uint32_t spatialRectQueryCount = 0u;
    uint32_t spatialRadiusQueryCount = 0u;
    uint32_t spatialNearestQueryCount = 0u;
    uint32_t cameraTraumaCount = 0u;
    float lastCameraTrauma = 0.0f;
    float totalCameraTrauma = 0.0f;
    uint32_t cameraBoundsCount = 0u;
    Rect2 lastCameraBounds{};
    bool lastCameraBoundsEnabled = false;
    uint32_t cameraPixelSnapCount = 0u;
    bool lastCameraPixelSnapEnabled = false;
    float lastCameraPixelsPerUnit = 0.0f;
    uint32_t cameraResetShakeCount = 0u;
    uint32_t lastCameraResetSeed = 0u;
    uint32_t cameraShakeConfigCount = 0u;
    ScriptCameraShakeConfig lastCameraShakeConfig{};
    uint32_t cameraFollowConfigCount = 0u;
    ScriptCameraFollowDeadzoneConfig lastCameraFollowConfig{};
    ScriptCameraSnapshot cameraSnapshot{};

    // Group 7: UI feedback & virtual lists state
    ScriptUiStateFeedback uiStateFeedback{};
    ScriptUiVirtualListRangeFeedback uiVirtualLists[16]{};
    uint32_t uiVirtualListCount = 0u;

    // Wave 12 hitstop, time-scale, haptics & input buffer/combo state + telemetry
    uint32_t hitstopCount = 0u;
    float lastHitstopSec = 0.0f;
    uint32_t timeScaleCount = 0u;
    float lastTimeScale = 1.0f;
    uint32_t hapticsPulseCount = 0u;
    uint32_t lastHapticsPadIndex = 0u;
    float lastHapticsLowFreq = 0.0f;
    float lastHapticsHighFreq = 0.0f;
    uint32_t lastHapticsDurationMs = 0u;
    uint64_t bufferedActionIds[64]{};
    uint32_t bufferedActionCount = 0u;
    uint32_t consumedBufferedCount = 0u;
    uint64_t lastConsumedBufferedActionId = 0u;
    uint64_t comboMatchIds[16]{};
    uint32_t comboMatchCount = 0u;

    void ResetStepTelemetry() noexcept {
        latch = ScriptErrorLatch{};
        pendingLifecycle = false;
        spawnCount = 0u;
        destroyCount = 0u;
        lastDestroy = ScriptEntityUuid{};
        parentCount = 0u;
        lastParentChildUuid = ScriptEntityUuid{};
        lastParentUuid = ScriptEntityUuid{};
        transformCount = 0u;
        lastTransformUuid = ScriptEntityUuid{};
        propsCount = 0u;
        lastPropsUuid = ScriptEntityUuid{};
        lastProps = ScriptEntityPropsPatch{};
        spriteCount = 0u;
        lastSpriteUuid = ScriptEntityUuid{};
        cameraCount = 0u;
        vfxCount = 0u;
        uiBindI32Count = 0u;
        uiBindF32Count = 0u;
        uiBindBoolCount = 0u;
        uiBindTextCount = 0u;
        uiWindowCount = 0u;
        localeSwitchCount = 0u;
        levelSwitchCount = 0u;
        restartCount = 0u;
        pauseCount = 0u;
        rngSteps = 0u;
        rejectNextSpawn = false;
        spatialRectQueryCount = 0u;
        spatialRadiusQueryCount = 0u;
        spatialNearestQueryCount = 0u;
        cameraTraumaCount = 0u;
        lastCameraTrauma = 0.0f;
        totalCameraTrauma = 0.0f;
        cameraBoundsCount = 0u;
        lastCameraBounds = Rect2{};
        lastCameraBoundsEnabled = false;
        cameraPixelSnapCount = 0u;
        lastCameraPixelSnapEnabled = false;
        lastCameraPixelsPerUnit = 0.0f;
        cameraResetShakeCount = 0u;
        lastCameraResetSeed = 0u;
        cameraShakeConfigCount = 0u;
        lastCameraShakeConfig = ScriptCameraShakeConfig{};
        cameraFollowConfigCount = 0u;
        lastCameraFollowConfig = ScriptCameraFollowDeadzoneConfig{};
        hitstopCount = 0u;
        lastHitstopSec = 0.0f;
        timeScaleCount = 0u;
        lastTimeScale = 1.0f;
        hapticsPulseCount = 0u;
        lastHapticsPadIndex = 0u;
        lastHapticsLowFreq = 0.0f;
        lastHapticsHighFreq = 0.0f;
        lastHapticsDurationMs = 0u;
        consumedBufferedCount = 0u;
        lastConsumedBufferedActionId = 0u;
        stagedPresCmdCount = 0u;
        presCreatedLocalRefs = 0u;
        stagedSpineMixRuleCount = 0u;
        stagedSpineEventVfxRuleCount = 0u;
    }

    ScriptStepInfo StepInfo() const noexcept override { return stepInfo; }

    Result<ScriptActionState> ReadAction(uint64_t actionId) noexcept override {
        for (uint32_t i = 0u; i < actionCount; ++i) {
            if (actions[i].actionId == actionId) {
                return Result<ScriptActionState>::Success(actions[i]);
            }
        }
        const Error e{ErrorCode::NotFound, StringView("MockWorld"), StringView("undeclared actionId"), 1u};
        LatchScriptFault(e);
        return Result<ScriptActionState>::Failure(e);
    }

    uint32_t DeclaredActionCount() const noexcept override { return actionCount; }

    Result<ScriptActionState> ReadActionAt(uint32_t index) noexcept override {
        if (index >= actionCount) {
            return Result<ScriptActionState>::Failure(
                Error{ErrorCode::InvalidArgument, StringView("MockWorld"), StringView("action index OOB"), 1u});
        }
        return Result<ScriptActionState>::Success(actions[index]);
    }

    Result<bool> IsKeyHeld(uint32_t keyCode) noexcept override {
        return Result<bool>::Success(keyCode < 512u && keyHeld[keyCode]);
    }

    uint32_t ActivePointerCount() const noexcept override { return pointerCount; }
    Result<ScriptPointerState> ReadPointer(uint32_t index) noexcept override {
        if (index >= pointerCount) {
            const Error e{ErrorCode::InvalidArgument, StringView("MockWorld"), StringView("pointer OOB"), 1u};
            LatchScriptFault(e);
            return Result<ScriptPointerState>::Failure(e);
        }
        return Result<ScriptPointerState>::Success(pointers[index]);
    }

    uint32_t UiActionEventCount() const noexcept override { return uiEventCount; }
    Result<ScriptUiActionEvent> ReadUiActionEvent(uint32_t index) noexcept override {
        if (index >= uiEventCount) {
            const Error e{ErrorCode::InvalidArgument, StringView("MockWorld"), StringView("ui event OOB"), 1u};
            LatchScriptFault(e);
            return Result<ScriptUiActionEvent>::Failure(e);
        }
        return Result<ScriptUiActionEvent>::Success(uiEvents[index]);
    }

    Result<uint32_t> NextRandomU32() noexcept override {
        ++rngSteps;
        return Result<uint32_t>::Success(rng.NextU32());
    }
    Result<float> NextRandomFloat01() noexcept override {
        ++rngSteps;
        return Result<float>::Success(rng.NextFloat01());
    }
    uint64_t CurrentRngState() const noexcept override { return rng.State(); }
    uint64_t CurrentRngIncrement() const noexcept override { return rng.Increment(); }

    uint32_t EntityCount() const noexcept override { return entityCount; }
    uint32_t EntityCapacity() const noexcept override { return 512u; }
    Result<ScriptEntityRef> FindEntityByUuid(ScriptEntityUuid uuid) noexcept override {
        if (!uuid.IsValid()) {
            const Error e{ErrorCode::InvalidArgument, StringView("MockWorld"), StringView("zero uuid"), 2u};
            LatchScriptFault(e);
            return Result<ScriptEntityRef>::Failure(e);
        }
        for (uint32_t i = 0u; i < entityCount; ++i) {
            if (entities[i].uuid == uuid) {
                return Result<ScriptEntityRef>::Success(entities[i].ref);
            }
        }
        return Result<ScriptEntityRef>::Failure(
            Error{ErrorCode::NotFound, StringView("MockWorld"), StringView("entity not found"), 2u});
    }
    Result<ScriptEntitySnapshot> ReadEntity(ScriptEntityRef ref) noexcept override {
        for (uint32_t i = 0u; i < entityCount; ++i) {
            if (entities[i].ref == ref) {
                return Result<ScriptEntitySnapshot>::Success(entities[i]);
            }
        }
        const Error e{ErrorCode::NotFound, StringView("MockWorld"), StringView("entity ref not found"), 2u};
        LatchScriptFault(e);
        return Result<ScriptEntitySnapshot>::Failure(e);
    }
    Result<ScriptEntitySnapshot> ReadEntityAt(uint32_t index) noexcept override {
        if (index >= entityCount) {
            const Error e{ErrorCode::InvalidArgument, StringView("MockWorld"), StringView("entity index OOB"), 2u};
            LatchScriptFault(e);
            return Result<ScriptEntitySnapshot>::Failure(e);
        }
        return Result<ScriptEntitySnapshot>::Success(entities[index]);
    }
    Result<void> QueueSpawnEntity(const ScriptSpawnEntityDesc& desc) noexcept override {
        if (rejectNextSpawn) {
            const Error e{ErrorCode::AlreadyExists, StringView("MockWorld"), StringView("duplicate uuid"), 2u};
            LatchScriptFault(e);
            return Result<void>::Failure(e);
        }
        ++spawnCount;
        lastSpawn = desc;
        return Result<void>::Success();
    }
    Result<void> QueueDestroyEntity(ScriptEntityRef) noexcept override {
        ++destroyCount;
        return Result<void>::Success();
    }
    Result<void> QueueDestroyEntityByUuid(ScriptEntityUuid uuid) noexcept override {
        ++destroyCount;
        lastDestroy = uuid;
        return Result<void>::Success();
    }
    Result<void> QueueSetParent(ScriptEntityRef, ScriptEntityRef) noexcept override {
        ++parentCount;
        return Result<void>::Success();
    }
    Result<void> QueueSetParentByUuid(ScriptEntityUuid childUuid, ScriptEntityUuid parentUuid) noexcept override {
        ++parentCount;
        lastParentChildUuid = childUuid;
        lastParentUuid = parentUuid;
        return Result<void>::Success();
    }
    Result<void> QueueSetLocalTransform(ScriptEntityRef, ScriptTransform2D local) noexcept override {
        ++transformCount;
        lastTransform = local;
        return Result<void>::Success();
    }
    Result<void> QueueSetLocalTransformByUuid(ScriptEntityUuid uuid, ScriptTransform2D local) noexcept override {
        ++transformCount;
        lastTransformUuid = uuid;
        lastTransform = local;
        return Result<void>::Success();
    }
    Result<void> QueueSetEntityProps(ScriptEntityRef, const ScriptEntityPropsPatch& props) noexcept override {
        ++propsCount;
        lastProps = props;
        return Result<void>::Success();
    }
    Result<void> QueueSetEntityPropsByUuid(ScriptEntityUuid uuid, const ScriptEntityPropsPatch& props) noexcept override {
        ++propsCount;
        lastPropsUuid = uuid;
        lastProps = props;
        return Result<void>::Success();
    }

    Result<void> StageSpriteVisual(ScriptEntityRef, const ScriptSpriteVisualDesc& visual) noexcept override {
        ++spriteCount;
        lastSprite = visual;
        return Result<void>::Success();
    }
    Result<void> StageSpriteVisualByUuid(ScriptEntityUuid uuid, const ScriptSpriteVisualDesc& visual) noexcept override {
        ++spriteCount;
        lastSpriteUuid = uuid;
        lastSprite = visual;
        return Result<void>::Success();
    }
    Result<void> StageCameraRequest(const ScriptCameraRequest& request) noexcept override {
        ++cameraCount;
        lastCamera = request;
        return Result<void>::Success();
    }
    Result<void> StageVfxEvent(const ScriptVfxEventRequest& event) noexcept override {
        ++vfxCount;
        lastVfx = event;
        return Result<void>::Success();
    }

    uint64_t ScriptTypeGuid() const noexcept override { return typeGuid; }
    Result<int64_t> ReadFieldI64(uint64_t tg, uint64_t fid, int64_t fallback) noexcept override {
        if (tg != typeGuid) {
            const Error e{ErrorCode::IncompatibleContent, StringView("MockWorld"), StringView("typeGuid mismatch"), 4u};
            LatchScriptFault(e);
            return Result<int64_t>::Failure(e);
        }
        for (uint32_t i = 0u; i < fieldCount; ++i) {
            if (fields[i].fieldId == fid) {
                return Result<int64_t>::Success(fields[i].i64Val);
            }
        }
        return Result<int64_t>::Success(fallback);
    }
    Result<void> WriteFieldI64(uint64_t tg, uint64_t fid, int64_t v) noexcept override {
        if (tg != typeGuid) {
            const Error e{ErrorCode::IncompatibleContent, StringView("MockWorld"), StringView("typeGuid mismatch"), 4u};
            LatchScriptFault(e);
            return Result<void>::Failure(e);
        }
        for (uint32_t i = 0u; i < fieldCount; ++i) {
            if (fields[i].fieldId == fid) {
                fields[i].kind = 0u;
                fields[i].i64Val = v;
                return Result<void>::Success();
            }
        }
        if (fieldCount >= kMaxScriptFields) {
            return Result<void>::Failure(Error{ErrorCode::OutOfCapacity, StringView("MockWorld"), StringView("full"), 4u});
        }
        fields[fieldCount++] = MockWorldField{fid, 0u, v, 0.0, false};
        return Result<void>::Success();
    }
    Result<double> ReadFieldF64(uint64_t tg, uint64_t fid, double fallback) noexcept override {
        if (tg != typeGuid) {
            const Error e{ErrorCode::IncompatibleContent, StringView("MockWorld"), StringView("typeGuid mismatch"), 4u};
            LatchScriptFault(e);
            return Result<double>::Failure(e);
        }
        for (uint32_t i = 0u; i < fieldCount; ++i) {
            if (fields[i].fieldId == fid) {
                return Result<double>::Success(fields[i].f64Val);
            }
        }
        return Result<double>::Success(fallback);
    }
    Result<void> WriteFieldF64(uint64_t tg, uint64_t fid, double v) noexcept override {
        if (tg != typeGuid) {
            const Error e{ErrorCode::IncompatibleContent, StringView("MockWorld"), StringView("typeGuid mismatch"), 4u};
            LatchScriptFault(e);
            return Result<void>::Failure(e);
        }
        for (uint32_t i = 0u; i < fieldCount; ++i) {
            if (fields[i].fieldId == fid) {
                fields[i].kind = 1u;
                fields[i].f64Val = v;
                return Result<void>::Success();
            }
        }
        if (fieldCount >= kMaxScriptFields) {
            return Result<void>::Failure(Error{ErrorCode::OutOfCapacity, StringView("MockWorld"), StringView("full"), 4u});
        }
        fields[fieldCount++] = MockWorldField{fid, 1u, 0, v, false};
        return Result<void>::Success();
    }
    Result<bool> ReadFieldBool(uint64_t tg, uint64_t fid, bool fallback) noexcept override {
        if (tg != typeGuid) {
            const Error e{ErrorCode::IncompatibleContent, StringView("MockWorld"), StringView("typeGuid mismatch"), 4u};
            LatchScriptFault(e);
            return Result<bool>::Failure(e);
        }
        for (uint32_t i = 0u; i < fieldCount; ++i) {
            if (fields[i].fieldId == fid) {
                return Result<bool>::Success(fields[i].boolVal);
            }
        }
        return Result<bool>::Success(fallback);
    }
    Result<void> WriteFieldBool(uint64_t tg, uint64_t fid, bool v) noexcept override {
        if (tg != typeGuid) {
            const Error e{ErrorCode::IncompatibleContent, StringView("MockWorld"), StringView("typeGuid mismatch"), 4u};
            LatchScriptFault(e);
            return Result<void>::Failure(e);
        }
        for (uint32_t i = 0u; i < fieldCount; ++i) {
            if (fields[i].fieldId == fid) {
                fields[i].kind = 2u;
                fields[i].boolVal = v;
                return Result<void>::Success();
            }
        }
        if (fieldCount >= kMaxScriptFields) {
            return Result<void>::Failure(Error{ErrorCode::OutOfCapacity, StringView("MockWorld"), StringView("full"), 4u});
        }
        fields[fieldCount++] = MockWorldField{fid, 2u, 0, 0.0, v};
        return Result<void>::Success();
    }

    Result<void> StageUiBindInt32(StringView, StringView, int32_t value) noexcept override {
        ++uiBindI32Count;
        lastUiBindI32 = value;
        return Result<void>::Success();
    }
    Result<void> StageUiBindFloat32(StringView, StringView, float value) noexcept override {
        ++uiBindF32Count;
        lastUiBindF32 = value;
        return Result<void>::Success();
    }
    Result<void> StageUiBindBool(StringView, StringView, bool value) noexcept override {
        ++uiBindBoolCount;
        lastUiBindBool = value;
        return Result<void>::Success();
    }
    Result<void> StageUiBindText(StringView, StringView, StringView utf8Text) noexcept override {
        ++uiBindTextCount;
        const size_t n = utf8Text.Size() < sizeof(lastUiBindText) - 1u ? utf8Text.Size() : sizeof(lastUiBindText) - 1u;
        if (n > 0u && utf8Text.Data() != nullptr) {
            memcpy(lastUiBindText, utf8Text.Data(), n);
        }
        lastUiBindText[n] = '\0';
        return Result<void>::Success();
    }
    Result<void> StageUiWindowCommand(const ScriptUiWindowCommand& command) noexcept override {
        ++uiWindowCount;
        lastWindowKind = command.kind;
        return Result<void>::Success();
    }
    Result<void> StageLocaleSwitch(StringView tag) noexcept override {
        ++localeSwitchCount;
        const size_t n = tag.Size() < sizeof(lastLocaleSwitch) - 1u ? tag.Size() : sizeof(lastLocaleSwitch) - 1u;
        if (n > 0u && tag.Data() != nullptr) {
            memcpy(lastLocaleSwitch, tag.Data(), n);
        }
        lastLocaleSwitch[n] = '\0';
        return Result<void>::Success();
    }
    StringView ActiveLocaleTag() const noexcept override { return StringView(localeTag); }
    StringView ResolveLocalizedText(StringView locKey) const noexcept override {
        return locKey == StringView("title.hero") ? localizedTitle : StringView();
    }

    Result<void> RequestLevelSwitch(uint32_t targetLevelId, StringView) noexcept override {
        ++levelSwitchCount;
        lastLevelId = targetLevelId;
        pendingLifecycle = true;
        return Result<void>::Success();
    }
    Result<void> RequestRestart() noexcept override {
        ++restartCount;
        pendingLifecycle = true;
        return Result<void>::Success();
    }
    Result<void> RequestSetPaused(bool paused) noexcept override {
        ++pauseCount;
        lastPauseState = paused;
        pendingLifecycle = true;
        return Result<void>::Success();
    }
    bool HasPendingLifecycleRequest() const noexcept override { return pendingLifecycle; }
    ScriptErrorLatch ErrorLatch() const noexcept override { return latch; }
    void LatchScriptFault(Error error) noexcept override {
        if (!latch.hasError) {
            latch.hasError = true;
            latch.firstError = error;
        }
    }

private:
    static void ComputeEntityAabb(const ScriptEntitySnapshot& e, bool useBounds,
                                  double& outMinX, double& outMinY, double& outMaxX, double& outMaxY) noexcept {
        if (useBounds && e.hasWorldAabb) {
            outMinX = e.aabbMinX;
            outMinY = e.aabbMinY;
            outMaxX = e.aabbMaxX;
            outMaxY = e.aabbMaxY;
            return;
        }
        const double wx = static_cast<double>(e.world.x);
        const double wy = static_cast<double>(e.world.y);
        double hx = 0.0;
        double hy = 0.0;
        if (useBounds && isfinite(e.width) && isfinite(e.height) && e.width > 0.0f && e.height > 0.0f &&
            isfinite(e.world.rotation) && isfinite(e.world.scaleX) && isfinite(e.world.scaleY)) {
            const double lx = 0.5 * static_cast<double>(e.width);
            const double ly = 0.5 * static_cast<double>(e.height);
            const double c = cos(static_cast<double>(e.world.rotation));
            const double s = sin(static_cast<double>(e.world.rotation));
            const double sx = static_cast<double>(e.world.scaleX);
            const double sy = static_cast<double>(e.world.scaleY);
            hx = fabs(c * sx) * lx + fabs(-s * sy) * ly;
            hy = fabs(s * sx) * lx + fabs(c * sy) * ly;
        }
        outMinX = wx - hx;
        outMaxX = wx + hx;
        outMinY = wy - hy;
        outMaxY = wy + hy;
    }

    static bool PassesMockFilter(const ScriptEntitySnapshot& e, const ScriptSpatialQueryFilter& filter) noexcept {
        if (!e.alive || filter.layerMask == 0u) {
            return false;
        }
        if (filter.activeOnly && !e.active) {
            return false;
        }
        if ((e.layerMask & filter.layerMask) == 0u) {
            return false;
        }
        if (filter.filterKind && e.kind != filter.requiredKind) {
            return false;
        }
        if (filter.tagMask != 0u && (e.flags & filter.tagMask) == 0u) {
            return false;
        }
        if (filter.excludeUuid.IsValid() && e.uuid == filter.excludeUuid) {
            return false;
        }
        if (filter.excludeRef.IsValid() && e.ref == filter.excludeRef) {
            return false;
        }
        return true;
    }

    static Result<ScriptSpatialQueryResult> MockQueryRect(void* userData, const Rect2& rect,
                                                          Span<ScriptEntityRef> outRefs,
                                                          const ScriptSpatialQueryFilter& filter) noexcept {
        auto* self = static_cast<MockScriptWorldContext*>(userData);
        if (!rect.IsFinite() || rect.size.x < 0.0f || rect.size.y < 0.0f) {
            return Result<ScriptSpatialQueryResult>::Failure(
                Error{ErrorCode::InvalidArgument, StringView("MockWorld"), StringView("invalid query rect"), 55u});
        }
        ++self->spatialRectQueryCount;
        const double rectMinX = static_cast<double>(rect.position.x);
        const double rectMinY = static_cast<double>(rect.position.y);
        const double rectMaxX = rectMinX + static_cast<double>(rect.size.x);
        const double rectMaxY = rectMinY + static_cast<double>(rect.size.y);
        const bool useBounds = filter.boundsMode != ScriptSpatialBoundsMode::PositionOnly;
        ScriptSpatialQueryResult res{};
        for (uint32_t i = 0u; i < self->entityCount; ++i) {
            const ScriptEntitySnapshot& e = self->entities[i];
            if (!PassesMockFilter(e, filter)) {
                continue;
            }
            double minX = 0.0, minY = 0.0, maxX = 0.0, maxY = 0.0;
            ComputeEntityAabb(e, useBounds, minX, minY, maxX, maxY);
            if (minX > rectMaxX || maxX < rectMinX || minY > rectMaxY || maxY < rectMinY) {
                continue;
            }
            if (res.written < outRefs.Size()) {
                outRefs[res.written++] = e.ref;
            }
            ++res.totalMatched;
        }
        res.truncated = res.totalMatched > outRefs.Size();
        return Result<ScriptSpatialQueryResult>::Success(res);
    }

    static Result<ScriptSpatialQueryResult> MockQueryRadius(void* userData, Vec2 center, float radius,
                                                            Span<ScriptEntityRef> outRefs,
                                                            const ScriptSpatialQueryFilter& filter) noexcept {
        auto* self = static_cast<MockScriptWorldContext*>(userData);
        if (!center.IsFinite() || !isfinite(radius) || radius < 0.0f) {
            return Result<ScriptSpatialQueryResult>::Failure(
                Error{ErrorCode::InvalidArgument, StringView("MockWorld"), StringView("invalid query radius"), 55u});
        }
        ++self->spatialRadiusQueryCount;
        const double cx = static_cast<double>(center.x);
        const double cy = static_cast<double>(center.y);
        const double rSq = static_cast<double>(radius) * static_cast<double>(radius);
        const bool useBounds = filter.boundsMode != ScriptSpatialBoundsMode::PositionOnly;
        ScriptSpatialQueryResult res{};
        for (uint32_t i = 0u; i < self->entityCount; ++i) {
            const ScriptEntitySnapshot& e = self->entities[i];
            if (!PassesMockFilter(e, filter)) {
                continue;
            }
            double minX = 0.0, minY = 0.0, maxX = 0.0, maxY = 0.0;
            ComputeEntityAabb(e, useBounds, minX, minY, maxX, maxY);
            const double clampedX = cx < minX ? minX : (cx > maxX ? maxX : cx);
            const double clampedY = cy < minY ? minY : (cy > maxY ? maxY : cy);
            const double dx = cx - clampedX;
            const double dy = cy - clampedY;
            if (!(dx * dx + dy * dy <= rSq)) {
                continue;
            }
            if (res.written < outRefs.Size()) {
                outRefs[res.written++] = e.ref;
            }
            ++res.totalMatched;
        }
        res.truncated = res.totalMatched > outRefs.Size();
        return Result<ScriptSpatialQueryResult>::Success(res);
    }

    static Result<Optional<ScriptNearestEntityMatch>> MockFindNearest(
        void* userData, Vec2 origin, bool hasMaxRadius, float maxRadius,
        const ScriptSpatialQueryFilter& filter) noexcept {
        auto* self = static_cast<MockScriptWorldContext*>(userData);
        if (!origin.IsFinite() || (hasMaxRadius && (!isfinite(maxRadius) || maxRadius < 0.0f))) {
            return Result<Optional<ScriptNearestEntityMatch>>::Failure(
                Error{ErrorCode::InvalidArgument, StringView("MockWorld"), StringView("invalid nearest query"), 55u});
        }
        ++self->spatialNearestQueryCount;
        const double ox = static_cast<double>(origin.x);
        const double oy = static_cast<double>(origin.y);
        const double maxRSq = hasMaxRadius ? (static_cast<double>(maxRadius) * static_cast<double>(maxRadius)) : 0.0;
        const bool useBounds = filter.boundsMode == ScriptSpatialBoundsMode::EntityBounds;
        bool hasBest = false;
        double bestDistSq = 0.0;
        ScriptNearestEntityMatch best{};
        for (uint32_t i = 0u; i < self->entityCount; ++i) {
            const ScriptEntitySnapshot& e = self->entities[i];
            if (!PassesMockFilter(e, filter)) {
                continue;
            }
            double distSq = 0.0;
            if (useBounds) {
                double minX = 0.0, minY = 0.0, maxX = 0.0, maxY = 0.0;
                ComputeEntityAabb(e, true, minX, minY, maxX, maxY);
                const double clampedX = ox < minX ? minX : (ox > maxX ? maxX : ox);
                const double clampedY = oy < minY ? minY : (oy > maxY ? maxY : oy);
                const double dx = ox - clampedX;
                const double dy = oy - clampedY;
                distSq = dx * dx + dy * dy;
            } else {
                const double dx = static_cast<double>(e.world.x) - ox;
                const double dy = static_cast<double>(e.world.y) - oy;
                distSq = dx * dx + dy * dy;
            }
            if (hasMaxRadius && !(distSq <= maxRSq)) {
                continue;
            }
            if (hasBest) {
                if (distSq > bestDistSq) {
                    continue;
                }
                if (distSq == bestDistSq && !e.uuid.Before(best.uuid)) {
                    continue;
                }
            }
            hasBest = true;
            bestDistSq = distSq;
            best.ref = e.ref;
            if (best.ref.worldKey == 0u) {
                best.ref.worldKey = self->stepInfo.worldKey;
            }
            best.uuid = e.uuid;
            best.worldPosition = Vec2(e.world.x, e.world.y);
            constexpr double kMaxFloat = 3.4028234663852886e+38;
            best.distanceSquared = distSq > kMaxFloat ? 3.4028234663852886e+38f : static_cast<float>(distSq);
        }
        if (!hasBest) {
            return Result<Optional<ScriptNearestEntityMatch>>::Success(Optional<ScriptNearestEntityMatch>{});
        }
        return Result<Optional<ScriptNearestEntityMatch>>::Success(Optional<ScriptNearestEntityMatch>(best));
    }

    static Result<void> MockAddCameraTrauma(void* userData, float traumaDelta, uint32_t) noexcept {
        auto* self = static_cast<MockScriptWorldContext*>(userData);
        if (!isfinite(traumaDelta) || traumaDelta < 0.0f) {
            const Error err{ErrorCode::InvalidArgument, StringView("MockWorld"), StringView("invalid camera trauma"), 56u};
            self->LatchScriptFault(err);
            return Result<void>::Failure(err);
        }
        ++self->cameraTraumaCount;
        self->lastCameraTrauma = traumaDelta;
        self->totalCameraTrauma += traumaDelta;
        return Result<void>::Success();
    }

    static Result<void> MockSetCameraWorldBounds(void* userData, const Rect2& bounds, bool enabled) noexcept {
        auto* self = static_cast<MockScriptWorldContext*>(userData);
        if (!bounds.IsFinite() || bounds.size.x < 0.0f || bounds.size.y < 0.0f) {
            const Error err{ErrorCode::InvalidArgument, StringView("MockWorld"), StringView("invalid camera bounds"), 56u};
            self->LatchScriptFault(err);
            return Result<void>::Failure(err);
        }
        ++self->cameraBoundsCount;
        self->lastCameraBounds = bounds;
        self->lastCameraBoundsEnabled = enabled;
        return Result<void>::Success();
    }

    static Result<void> MockSetCameraPixelSnap(void* userData, bool enabled, float pixelsPerUnit) noexcept {
        auto* self = static_cast<MockScriptWorldContext*>(userData);
        if (!isfinite(pixelsPerUnit) || pixelsPerUnit < 0.0f) {
            const Error err{ErrorCode::InvalidArgument, StringView("MockWorld"), StringView("invalid pixel snap"), 56u};
            self->LatchScriptFault(err);
            return Result<void>::Failure(err);
        }
        ++self->cameraPixelSnapCount;
        self->lastCameraPixelSnapEnabled = enabled;
        self->lastCameraPixelsPerUnit = pixelsPerUnit;
        return Result<void>::Success();
    }

    static Result<void> MockResetCameraShake(void* userData, uint32_t seed) noexcept {
        auto* self = static_cast<MockScriptWorldContext*>(userData);
        ++self->cameraResetShakeCount;
        self->totalCameraTrauma = 0.0f;
        self->lastCameraResetSeed = seed;
        return Result<void>::Success();
    }

    static Result<void> MockConfigureCameraShake(void* userData, const ScriptCameraShakeConfig& config) noexcept {
        auto* self = static_cast<MockScriptWorldContext*>(userData);
        if (!isfinite(config.maxOffsetX) || config.maxOffsetX < 0.0f || !isfinite(config.maxOffsetY) ||
            config.maxOffsetY < 0.0f || !isfinite(config.maxRotationRadians) || config.maxRotationRadians < 0.0f ||
            !isfinite(config.traumaDecayPerSecond) || config.traumaDecayPerSecond < 0.0f ||
            !isfinite(config.frequencyHz) || config.frequencyHz <= 0.0f ||
            (config.traumaCurve != ScriptCameraTraumaCurve::Quadratic &&
             config.traumaCurve != ScriptCameraTraumaCurve::Cubic)) {
            const Error err{ErrorCode::InvalidArgument, StringView("MockWorld"), StringView("invalid shake config"), 56u};
            self->LatchScriptFault(err);
            return Result<void>::Failure(err);
        }
        ++self->cameraShakeConfigCount;
        self->lastCameraShakeConfig = config;
        return Result<void>::Success();
    }

    static Result<void> MockConfigureCameraFollowDeadzone(void* userData,
                                                          const ScriptCameraFollowDeadzoneConfig& config) noexcept {
        auto* self = static_cast<MockScriptWorldContext*>(userData);
        if (!isfinite(config.dampingTauSeconds) || !isfinite(config.deadzoneHalfSize.x) ||
            config.deadzoneHalfSize.x < 0.0f || !isfinite(config.deadzoneHalfSize.y) ||
            config.deadzoneHalfSize.y < 0.0f || !isfinite(config.deadzoneSoftness) || config.deadzoneSoftness < 0.0f ||
            !isfinite(config.lookaheadTime) || config.lookaheadTime < 0.0f ||
            !isfinite(config.maxLookaheadDistance) || config.maxLookaheadDistance < 0.0f ||
            !isfinite(config.lookaheadTauSeconds)) {
            const Error err{ErrorCode::InvalidArgument, StringView("MockWorld"), StringView("invalid follow config"), 56u};
            self->LatchScriptFault(err);
            return Result<void>::Failure(err);
        }
        ++self->cameraFollowConfigCount;
        self->lastCameraFollowConfig = config;
        return Result<void>::Success();
    }

    static void MockQueryCameraSnapshot(void* userData, ScriptCameraSnapshot& outSnap) noexcept {
        const auto* self = static_cast<const MockScriptWorldContext*>(userData);
        outSnap = self->cameraSnapshot;
    }

    static void MockQueryUiState(void* userData, uint64_t, bool, ScriptUiStateFeedback& outState) noexcept {
        const auto* self = static_cast<const MockScriptWorldContext*>(userData);
        outState = self->uiStateFeedback;
    }

    static bool MockQueryVirtualListRange(void* userData, uint64_t, bool, StringView listId,
                                          ScriptUiVirtualListRangeFeedback& outRange) noexcept {
        const auto* self = static_cast<const MockScriptWorldContext*>(userData);
        const uint32_t n = self->uiVirtualListCount < 16u ? self->uiVirtualListCount : 16u;
        for (uint32_t i = 0u; i < n; ++i) {
            if (self->uiVirtualLists[i].ListId() == listId) {
                outRange = self->uiVirtualLists[i];
                return true;
            }
        }
        return false;
    }

    static bool MockReadVirtualListAt(void* userData, uint64_t, bool, uint32_t index,
                                      ScriptUiVirtualListRangeFeedback& outRange) noexcept {
        const auto* self = static_cast<const MockScriptWorldContext*>(userData);
        const uint32_t n = self->uiVirtualListCount < 16u ? self->uiVirtualListCount : 16u;
        if (index >= n) {
            return false;
        }
        outRange = self->uiVirtualLists[index];
        return true;
    }

    void BindUiFeedbackProvider() noexcept {
        UiFeedbackProvider up{};
        up.userData = this;
        up.worldKey = stepInfo.worldKey;
        up.isResetCandidate = false;
        up.queryUiState = &MockQueryUiState;
        up.queryVirtualListRange = &MockQueryVirtualListRange;
        up.readVirtualListAt = &MockReadVirtualListAt;
        SetUiFeedbackProvider(up);
    }

    void BindGameplayProvider() noexcept {
        GameplayProvider gp{};
        gp.userData = this;
        gp.queryEntitiesInRect = &MockQueryRect;
        gp.queryEntitiesInRadius = &MockQueryRadius;
        gp.findNearestEntity = &MockFindNearest;
        gp.addCameraTrauma = &MockAddCameraTrauma;
        gp.configureCameraShake = &MockConfigureCameraShake;
        gp.configureCameraFollowDeadzone = &MockConfigureCameraFollowDeadzone;
        gp.setCameraWorldBounds = &MockSetCameraWorldBounds;
        gp.setCameraPixelSnap = &MockSetCameraPixelSnap;
        gp.resetCameraShake = &MockResetCameraShake;
        gp.queryCameraSnapshot = &MockQueryCameraSnapshot;
        SetGameplayProvider(gp);
    }

    static Result<void> MockTriggerHitstop(void* userData, float durationSec) noexcept {
        auto* self = static_cast<MockScriptWorldContext*>(userData);
        ++self->hitstopCount;
        self->lastHitstopSec = durationSec;
        return Result<void>::Success();
    }

    static Result<void> MockSetTimeScale(void* userData, float scale) noexcept {
        auto* self = static_cast<MockScriptWorldContext*>(userData);
        ++self->timeScaleCount;
        self->lastTimeScale = scale;
        return Result<void>::Success();
    }

    static Result<void> MockTriggerHapticsPulse(void* userData, uint32_t padIndex, float lowFreq, float highFreq,
                                                uint32_t durationMs) noexcept {
        auto* self = static_cast<MockScriptWorldContext*>(userData);
        ++self->hapticsPulseCount;
        self->lastHapticsPadIndex = padIndex;
        self->lastHapticsLowFreq = lowFreq;
        self->lastHapticsHighFreq = highFreq;
        self->lastHapticsDurationMs = durationMs;
        return Result<void>::Success();
    }

    static bool MockConsumeBufferedAction(void* userData, uint64_t actionId) noexcept {
        auto* self = static_cast<MockScriptWorldContext*>(userData);
        if (actionId == 0u || self->stepInfo.phase == ScriptCallPhase::ResetCandidate) {
            return false;
        }
        const uint32_t n = self->bufferedActionCount < 64u ? self->bufferedActionCount : 64u;
        for (uint32_t i = 0u; i < n; ++i) {
            if (self->bufferedActionIds[i] == actionId) {
                self->bufferedActionIds[i] = 0u;
                ++self->consumedBufferedCount;
                self->lastConsumedBufferedActionId = actionId;
                return true;
            }
        }
        return false;
    }

    static bool MockHasComboMatch(void* userData, uint64_t comboId) noexcept {
        const auto* self = static_cast<const MockScriptWorldContext*>(userData);
        if (comboId == 0u || self->stepInfo.phase == ScriptCallPhase::ResetCandidate) {
            return false;
        }
        const uint32_t n = self->comboMatchCount < 16u ? self->comboMatchCount : 16u;
        for (uint32_t i = 0u; i < n; ++i) {
            if (self->comboMatchIds[i] == comboId) {
                return true;
            }
        }
        return false;
    }

    static uint32_t MockBufferedActionCount(void* userData) noexcept {
        const auto* self = static_cast<const MockScriptWorldContext*>(userData);
        if (self->stepInfo.phase == ScriptCallPhase::ResetCandidate) {
            return 0u;
        }
        uint32_t count = 0u;
        const uint32_t n = self->bufferedActionCount < 64u ? self->bufferedActionCount : 64u;
        for (uint32_t i = 0u; i < n; ++i) {
            if (self->bufferedActionIds[i] != 0u) {
                ++count;
            }
        }
        return count;
    }

    static uint64_t MockBufferedActionIdAt(void* userData, uint32_t index) noexcept {
        const auto* self = static_cast<const MockScriptWorldContext*>(userData);
        if (self->stepInfo.phase == ScriptCallPhase::ResetCandidate) {
            return 0u;
        }
        uint32_t seen = 0u;
        const uint32_t n = self->bufferedActionCount < 64u ? self->bufferedActionCount : 64u;
        for (uint32_t i = 0u; i < n; ++i) {
            if (self->bufferedActionIds[i] != 0u) {
                if (seen == index) {
                    return self->bufferedActionIds[i];
                }
                ++seen;
            }
        }
        return 0u;
    }

    static uint32_t MockActiveComboMatchCount(void* userData) noexcept {
        const auto* self = static_cast<const MockScriptWorldContext*>(userData);
        if (self->stepInfo.phase == ScriptCallPhase::ResetCandidate) {
            return 0u;
        }
        return self->comboMatchCount < 16u ? self->comboMatchCount : 16u;
    }

    static uint64_t MockActiveComboMatchIdAt(void* userData, uint32_t index) noexcept {
        const auto* self = static_cast<const MockScriptWorldContext*>(userData);
        if (self->stepInfo.phase == ScriptCallPhase::ResetCandidate) {
            return 0u;
        }
        const uint32_t n = self->comboMatchCount < 16u ? self->comboMatchCount : 16u;
        return index < n ? self->comboMatchIds[index] : 0u;
    }

    void BindFeelInputProvider() noexcept {
        FeelInputProvider fp{};
        fp.userData = this;
        fp.triggerHitstop = &MockTriggerHitstop;
        fp.setTimeScale = &MockSetTimeScale;
        fp.triggerHapticsPulse = &MockTriggerHapticsPulse;
        fp.consumeBufferedAction = &MockConsumeBufferedAction;
        fp.hasComboMatch = &MockHasComboMatch;
        fp.bufferedActionCount = &MockBufferedActionCount;
        fp.bufferedActionIdAt = &MockBufferedActionIdAt;
        fp.activeComboMatchCount = &MockActiveComboMatchCount;
        fp.activeComboMatchIdAt = &MockActiveComboMatchIdAt;
        SetFeelInputProvider(fp);
    }

public:
    void DetachFeelInputProviderForTest() noexcept {
        ClearFeelInputProvider();
    }
    void ReattachFeelInputProviderForTest() noexcept {
        BindFeelInputProvider();
    }
};

} // namespace nova::runtime2d::test
