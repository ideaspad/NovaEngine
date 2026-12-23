#pragma once

#include "script_world_api.hpp"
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
    uint32_t transformCount = 0u;
    ScriptTransform2D lastTransform{};
    uint32_t propsCount = 0u;
    uint32_t spriteCount = 0u;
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

    void ResetStepTelemetry() noexcept {
        latch = ScriptErrorLatch{};
        pendingLifecycle = false;
        spawnCount = 0u;
        destroyCount = 0u;
        parentCount = 0u;
        transformCount = 0u;
        propsCount = 0u;
        spriteCount = 0u;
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
    Result<void> QueueSetParentByUuid(ScriptEntityUuid, ScriptEntityUuid) noexcept override {
        ++parentCount;
        return Result<void>::Success();
    }
    Result<void> QueueSetLocalTransform(ScriptEntityRef, ScriptTransform2D local) noexcept override {
        ++transformCount;
        lastTransform = local;
        return Result<void>::Success();
    }
    Result<void> QueueSetLocalTransformByUuid(ScriptEntityUuid, ScriptTransform2D local) noexcept override {
        ++transformCount;
        lastTransform = local;
        return Result<void>::Success();
    }
    Result<void> QueueSetEntityProps(ScriptEntityRef, const ScriptEntityPropsPatch&) noexcept override {
        ++propsCount;
        return Result<void>::Success();
    }
    Result<void> QueueSetEntityPropsByUuid(ScriptEntityUuid, const ScriptEntityPropsPatch&) noexcept override {
        ++propsCount;
        return Result<void>::Success();
    }

    Result<void> StageSpriteVisual(ScriptEntityRef, const ScriptSpriteVisualDesc& visual) noexcept override {
        ++spriteCount;
        lastSprite = visual;
        return Result<void>::Success();
    }
    Result<void> StageSpriteVisualByUuid(ScriptEntityUuid, const ScriptSpriteVisualDesc& visual) noexcept override {
        ++spriteCount;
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
};

} // namespace nova::runtime2d::test
