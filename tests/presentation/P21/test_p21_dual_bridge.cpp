// P21 & TD-017 Dual-Bridge Contract & Parity Test Driver (Zero STL, ADR-0012).
// Compiles cleanly in two profiles against the EXACT SAME p21_dual_bridge_rules.das:
//   - NOVA_P21_TEST_INTERPRETER=1 : real DasScriptHost2D (daScript 0.6.6 interpreter)
//   - NOVA_P21_TEST_NANO_AOT=1    : real NanoAotScriptHost2D (daScript 0.6.6 Standalone Nano AOT)
// Emits deterministic parity lines verified 1:1 by tests/presentation/P21/verify.py.

#include "foundation.hpp"
#include "script_host_2d.hpp"
#include "script_world_api.hpp"

#if defined(NOVA_P21_TEST_NANO_AOT) && (NOVA_P21_TEST_NANO_AOT == 1)
#include "runtime2d_nano_aot_host.hpp"
#endif

#include <stdint.h>
#include <stdio.h>
#include <string.h>

namespace {

using namespace nova;
using namespace nova::runtime2d;
using namespace nova::presentation::contract;

uint32_t g_checks = 0u;

#define CHECK(expr)                                                               \
    do {                                                                          \
        ++g_checks;                                                               \
        if (!(expr)) {                                                            \
            printf("FAIL line=%d expr=%s\n", __LINE__, #expr);                    \
            return false;                                                         \
        }                                                                         \
    } while (0)

// Full P21/TD-017 World Context recording canonical presentation command stream & exact first error.
class P21WorldContext final : public IScriptWorldContext {
public:
    ScriptStepInfo stepInfo{};
    Pcg32 rng{UINT64_C(0xCAFEBABE12345678), 1u};

    // TD-017 inbound UI action queue (supports > 32 queued items to verify 33 -> 32 + 1 drain).
    static constexpr uint32_t kQueueCap = 64u;
    ScriptUiActionEvent queuedUiEvents[kQueueCap]{};
    uint32_t queueHead = 0u;
    uint32_t queueTail = 0u;

    ScriptUiActionEvent stepUiEvents[kScriptMaxUiEventsPerStep + 1u]{};
    uint32_t stepUiEventCount = 0u;

    uint64_t typeGuid = UINT64_C(0x5032315459504501);
    uint64_t programGen = 1u;
    StringView protocolDigest = StringView(kScriptPresentationProtocolDigestSha256);

    ScriptFieldKV committedFields[kMaxScriptFields]{};
    uint32_t committedFieldCount = 0u;
    ScriptFieldKV candidateFields[kMaxScriptFields]{};
    uint32_t candidateFieldCount = 0u;

    ScriptBatchBudgetTracker batch{};
    ScriptErrorLatch legacyLatch{};
    bool pendingLifecycle = false;

    // Telemetry & canonical presentation stream hash (SHA-256 over LE wire bytes)
    uint32_t presCmdCount = 0u;
    ScriptPresentationCmd lastDecodedCommand{};
    uint32_t lastUiCount = 0u;
    int32_t lastSeqSum = 0;
    int32_t lastIdSum = 0;
    int32_t lastRecoveryGen = 0;
    char lastUiArg[128]{};
    Sha256Hasher presHasher{};
    Sha256Digest lastPresDigest{};

    // TD-027 deterministic 64-slot presentation receipt table & script observation capture
    static constexpr uint32_t kReceiptCap = 64u;
    CommandReceipt seededReceipts[kReceiptCap]{};
    bool seededReceiptActive[kReceiptCap]{};
    uint32_t seededReceiptAckCount = 0u;
    int32_t td027PubStatus = -1;
    int32_t td027PubErr = -1;
    int32_t td027PubHandle = -1;
    int32_t td027PubPlayGen = -1;
    int32_t td027FailStatus = -1;
    int32_t td027FailErr = -1;
    int32_t td027StaleStatus = -1;
    int32_t td027StaleErr = -1;
    int32_t td027S33Status = -1;
    int32_t td027S64Status = -1;
    int32_t td027S64Handle = -1;
    int32_t td027S64PlayGen = -1;
    int32_t td027ConstOk = 0;
    int32_t td027PostAckOk = 0;

    void ResetReceipts() noexcept {
        for (uint32_t i = 0u; i < kReceiptCap; ++i) {
            seededReceipts[i] = CommandReceipt{};
            seededReceiptActive[i] = false;
        }
        seededReceiptAckCount = 0u;
    }

    bool SeedReceipt(const CommandReceipt& rcpt) noexcept {
        if (!rcpt.IsConsistent() || rcpt.requestId == 0u) {
            return false;
        }
        for (uint32_t i = 0u; i < kReceiptCap; ++i) {
            if (!seededReceiptActive[i]) {
                seededReceipts[i] = rcpt;
                seededReceiptActive[i] = true;
                return true;
            }
        }
        return false;
    }

    void ResetQueue() noexcept {
        queueHead = 0u;
        queueTail = 0u;
    }

    bool EnqueueUiAction(uint64_t seq, uint32_t actionId, const char* win, const char* name,
                         const char* src, const char* argUtf8) noexcept {
        if (queueTail >= kQueueCap) {
            return false;
        }
        ScriptUiActionEvent& ev = queuedUiEvents[queueTail++];
        memset(&ev, 0, sizeof(ev));
        ev.sequence = seq;
        ev.actionId = actionId;
        strncpy(ev.windowId, win, sizeof(ev.windowId) - 1u);
        strncpy(ev.actionName, name, sizeof(ev.actionName) - 1u);
        strncpy(ev.sourceId, src, sizeof(ev.sourceId) - 1u);
        strncpy(ev.argUtf8, argUtf8, sizeof(ev.argUtf8) - 1u);
        return true;
    }

    uint32_t QueuedCount() const noexcept { return queueTail - queueHead; }

    // Peek up to kScriptMaxUiEventsPerStep (32) items into step snapshot without draining yet.
    void PrepareStepFromQueue() noexcept {
        const uint32_t avail = QueuedCount();
        const uint32_t take = avail < kScriptMaxUiEventsPerStep ? avail : kScriptMaxUiEventsPerStep;
        for (uint32_t i = 0u; i < take; ++i) {
            stepUiEvents[i] = queuedUiEvents[queueHead + i];
        }
        stepUiEventCount = take;
    }

    // Commit drains the consumed snapshot; rollback leaves queueHead untouched so retry consumes once.
    void CommitStep() noexcept {
        queueHead += stepUiEventCount;
        committedFieldCount = candidateFieldCount;
        for (uint32_t i = 0u; i < committedFieldCount; ++i) {
            committedFields[i] = candidateFields[i];
        }
        lastPresDigest = presHasher.Finish();
    }

    void BeginStep(uint64_t tick) noexcept {
        stepInfo.worldKey = WorldKey::Pack(1u, 1u).raw;
        stepInfo.simTick = tick;
        stepInfo.fixedDt = kDefaultFixedDt;
        stepInfo.levelId = 1u;
        stepInfo.scriptVersion = static_cast<uint32_t>(programGen);
        stepInfo.phase = ScriptCallPhase::FixedStep;
        batch.Reset();
        legacyLatch = ScriptErrorLatch{};
        pendingLifecycle = false;
        presCmdCount = 0u;
        lastDecodedCommand = {};
        lastUiCount = 0u;
        lastSeqSum = 0;
        lastIdSum = 0;
        lastRecoveryGen = 0;
        lastUiArg[0] = '\0';
        td027PubStatus = -1;
        td027PubErr = -1;
        td027PubHandle = -1;
        td027PubPlayGen = -1;
        td027FailStatus = -1;
        td027FailErr = -1;
        td027StaleStatus = -1;
        td027StaleErr = -1;
        td027S33Status = -1;
        td027S64Status = -1;
        td027S64Handle = -1;
        td027S64PlayGen = -1;
        td027ConstOk = 0;
        td027PostAckOk = 0;
        presHasher.Reset();
        candidateFieldCount = committedFieldCount;
        for (uint32_t i = 0u; i < committedFieldCount; ++i) {
            candidateFields[i] = committedFields[i];
        }
    }

    ScriptStepInfo StepInfo() const noexcept override { return stepInfo; }
    Result<ScriptActionState> ReadAction(uint64_t) noexcept override {
        return Result<ScriptActionState>::Failure(Error{ErrorCode::NotFound, StringView("P21"), StringView("no action"), 1u});
    }
    uint32_t DeclaredActionCount() const noexcept override { return 0u; }
    Result<bool> IsKeyHeld(uint32_t) noexcept override { return Result<bool>::Success(false); }
    uint32_t ActivePointerCount() const noexcept override { return 0u; }
    Result<ScriptPointerState> ReadPointer(uint32_t) noexcept override {
        return Result<ScriptPointerState>::Failure(Error{ErrorCode::InvalidArgument, StringView("P21"), StringView("ptr oob"), 1u});
    }
    uint32_t UiActionEventCount() const noexcept override { return stepUiEventCount; }
    Result<ScriptUiActionEvent> ReadUiActionEvent(uint32_t index) noexcept override {
        if (index >= stepUiEventCount || index >= kScriptMaxUiEventsPerStep) {
            const FirstError fe = FirstError::Make(ContractError::InvalidArgument, ErrorStage::SemanticValidate,
                                                   batch.totalOps + 1u);
            LatchFirstError(fe);
            return Result<ScriptUiActionEvent>::Failure(
                Error{ErrorCode::InvalidArgument, StringView("P21"), StringView("ui event index out of range"), fe.opIndex});
        }
        return Result<ScriptUiActionEvent>::Success(stepUiEvents[index]);
    }
    Result<uint32_t> NextRandomU32() noexcept override { return Result<uint32_t>::Success(rng.NextU32()); }
    Result<float> NextRandomFloat01() noexcept override { return Result<float>::Success(rng.NextFloat01()); }
    uint64_t CurrentRngState() const noexcept override { return rng.State(); }
    uint64_t CurrentRngIncrement() const noexcept override { return rng.Increment(); }

    uint32_t EntityCount() const noexcept override { return 0u; }
    uint32_t EntityCapacity() const noexcept override { return 512u; }
    Result<ScriptEntityRef> FindEntityByUuid(ScriptEntityUuid) noexcept override {
        return Result<ScriptEntityRef>::Failure(Error{ErrorCode::NotFound, StringView("P21"), StringView("not found"), 2u});
    }
    Result<ScriptEntitySnapshot> ReadEntity(ScriptEntityRef) noexcept override {
        return Result<ScriptEntitySnapshot>::Failure(Error{ErrorCode::NotFound, StringView("P21"), StringView("not found"), 2u});
    }
    Result<ScriptEntitySnapshot> ReadEntityAt(uint32_t) noexcept override {
        return Result<ScriptEntitySnapshot>::Failure(Error{ErrorCode::InvalidArgument, StringView("P21"), StringView("oob"), 2u});
    }

    Result<void> AcceptCoreOp(ScriptUnifiedOpCode op, uint32_t bytes) noexcept {
        if (!batch.TryAcceptOp(op, bytes, ErrorStage::FixedStepPreflight)) {
            const FirstError fe = batch.errorLatch.First();
            LatchFirstError(fe);
            return Result<void>::Failure(
                Error{ContractErrorToErrorCode(fe.code), StringView("P21"), StringView("batch capacity exceeded"), fe.opIndex});
        }
        return Result<void>::Success();
    }

    Result<void> QueueSpawnEntity(const ScriptSpawnEntityDesc& d) noexcept override {
        if (!d.uuid.IsValid() || !ValidateScale2D(d.local.scaleX, d.local.scaleY)) {
            const FirstError fe = FirstError::Make(ContractError::InvalidArgument, ErrorStage::SemanticValidate, batch.totalOps + 1u);
            LatchFirstError(fe);
            return Result<void>::Failure(Error{ErrorCode::InvalidArgument, StringView("P21"), StringView("bad spawn"), fe.opIndex});
        }
        return AcceptCoreOp(ScriptUnifiedOpCode::SpawnEntity, 72u);
    }
    Result<void> QueueDestroyEntity(ScriptEntityRef) noexcept override { return AcceptCoreOp(ScriptUnifiedOpCode::DestroyEntity, 16u); }
    Result<void> QueueDestroyEntityByUuid(ScriptEntityUuid u) noexcept override {
        if (!u.IsValid()) {
            const FirstError fe = FirstError::Make(ContractError::InvalidArgument, ErrorStage::SemanticValidate, batch.totalOps + 1u);
            LatchFirstError(fe);
            return Result<void>::Failure(Error{ErrorCode::InvalidArgument, StringView("P21"), StringView("bad uuid"), fe.opIndex});
        }
        return AcceptCoreOp(ScriptUnifiedOpCode::DestroyEntity, 16u);
    }
    Result<void> QueueSetParent(ScriptEntityRef, ScriptEntityRef) noexcept override { return AcceptCoreOp(ScriptUnifiedOpCode::SetParent, 32u); }
    Result<void> QueueSetParentByUuid(ScriptEntityUuid, ScriptEntityUuid) noexcept override { return AcceptCoreOp(ScriptUnifiedOpCode::SetParent, 32u); }
    Result<void> QueueSetLocalTransform(ScriptEntityRef, ScriptTransform2D local) noexcept override {
        return QueueSetLocalTransformByUuid(ScriptEntityUuid{1u, 1u}, local);
    }
    Result<void> QueueSetLocalTransformByUuid(ScriptEntityUuid u, ScriptTransform2D local) noexcept override {
        if (!u.IsValid() || !ValidateScale2D(local.scaleX, local.scaleY)) {
            const FirstError fe = FirstError::Make(ContractError::InvalidArgument, ErrorStage::SemanticValidate, batch.totalOps + 1u);
            LatchFirstError(fe);
            return Result<void>::Failure(Error{ErrorCode::InvalidArgument, StringView("P21"), StringView("bad transform"), fe.opIndex});
        }
        return AcceptCoreOp(ScriptUnifiedOpCode::SetLocalTransform, 36u);
    }
    Result<void> QueueSetEntityProps(ScriptEntityRef, const ScriptEntityPropsPatch&) noexcept override {
        return AcceptCoreOp(ScriptUnifiedOpCode::SetEntityProps, 80u);
    }
    Result<void> QueueSetEntityPropsByUuid(ScriptEntityUuid, const ScriptEntityPropsPatch&) noexcept override {
        return AcceptCoreOp(ScriptUnifiedOpCode::SetEntityProps, 80u);
    }
    Result<void> StageSpriteVisual(ScriptEntityRef, const ScriptSpriteVisualDesc&) noexcept override {
        return AcceptCoreOp(ScriptUnifiedOpCode::StageSpriteVisual, 80u);
    }
    Result<void> StageSpriteVisualByUuid(ScriptEntityUuid, const ScriptSpriteVisualDesc&) noexcept override {
        return AcceptCoreOp(ScriptUnifiedOpCode::StageSpriteVisual, 80u);
    }
    Result<void> StageCameraRequest(const ScriptCameraRequest&) noexcept override {
        return AcceptCoreOp(ScriptUnifiedOpCode::StageCameraRequest, 24u);
    }
    Result<void> StageVfxEvent(const ScriptVfxEventRequest& ev) noexcept override {
        if (!ValidatePositiveFinite(ev.scale)) {
            const FirstError fe = FirstError::Make(ContractError::InvalidArgument, ErrorStage::SemanticValidate, batch.totalOps + 1u);
            LatchFirstError(fe);
            return Result<void>::Failure(Error{ErrorCode::InvalidArgument, StringView("P21"), StringView("bad vfx"), fe.opIndex});
        }
        return AcceptCoreOp(ScriptUnifiedOpCode::StageVfxEvent, 56u);
    }

    uint64_t ScriptTypeGuid() const noexcept override { return typeGuid; }
    Result<int64_t> ReadFieldI64(uint64_t tg, uint64_t fid, int64_t fallback) noexcept override {
        if (tg != typeGuid || fid == 0u) {
            return Result<int64_t>::Failure(Error{ErrorCode::IncompatibleContent, StringView("P21"), StringView("bad field"), 1u});
        }
        for (uint32_t i = 0u; i < candidateFieldCount; ++i) {
            if (candidateFields[i].fieldId == fid) return Result<int64_t>::Success(candidateFields[i].value);
        }
        return Result<int64_t>::Success(fallback);
    }
    Result<void> WriteFieldI64(uint64_t tg, uint64_t fid, int64_t val) noexcept override {
        if (tg != typeGuid || fid == 0u) {
            const FirstError fe = FirstError::Make(ContractError::IncompatibleContent, ErrorStage::SemanticValidate, batch.totalOps + 1u);
            LatchFirstError(fe);
            return Result<void>::Failure(Error{ErrorCode::IncompatibleContent, StringView("P21"), StringView("bad field"), fe.opIndex});
        }
        for (uint32_t i = 0u; i < candidateFieldCount; ++i) {
            if (candidateFields[i].fieldId == fid) {
                Result<void> r = AcceptCoreOp(ScriptUnifiedOpCode::WriteField, 32u);
                if (r.IsOk()) candidateFields[i].value = val;
                return r;
            }
        }
        if (candidateFieldCount >= kMaxScriptFields) {
            const FirstError fe = FirstError::Make(ContractError::OutOfCapacity, ErrorStage::FixedStepPreflight,
                                                   batch.totalOps + 1u, UINT32_MAX, 0u, 0u, fid,
                                                   kMaxScriptFields + 1u, kMaxScriptFields);
            LatchFirstError(fe);
            return Result<void>::Failure(Error{ErrorCode::OutOfCapacity, StringView("P21"), StringView("field table full"), fe.opIndex});
        }
        Result<void> r = AcceptCoreOp(ScriptUnifiedOpCode::WriteField, 32u);
        if (r.IsOk()) {
            candidateFields[candidateFieldCount++] = ScriptFieldKV{fid, val};
        }
        return r;
    }
    Result<double> ReadFieldF64(uint64_t, uint64_t, double fb) noexcept override { return Result<double>::Success(fb); }
    Result<void> WriteFieldF64(uint64_t tg, uint64_t fid, double v) noexcept override {
        int64_t bits = 0;
        memcpy(&bits, &v, sizeof(bits));
        return WriteFieldI64(tg, fid, bits);
    }
    Result<bool> ReadFieldBool(uint64_t, uint64_t, bool fb) noexcept override { return Result<bool>::Success(fb); }
    Result<void> WriteFieldBool(uint64_t tg, uint64_t fid, bool v) noexcept override { return WriteFieldI64(tg, fid, v ? 1 : 0); }

    Result<void> StageUiBindInt32(StringView model, StringView field, int32_t value) noexcept override {
        Result<void> r = AcceptCoreOp(ScriptUnifiedOpCode::StageUiBind, 48u);
        if (r.IsOk()) {
            if (model == StringView("td017") && field == StringView("count")) lastUiCount = static_cast<uint32_t>(value);
            if (model == StringView("td017") && field == StringView("seq_sum")) lastSeqSum = value;
            if (model == StringView("td017") && field == StringView("id_sum")) lastIdSum = value;
            if (model == StringView("recovery") && field == StringView("gen")) lastRecoveryGen = value;
            if (model == StringView("td027")) {
                if (field == StringView("pub_status")) td027PubStatus = value;
                if (field == StringView("pub_err")) td027PubErr = value;
                if (field == StringView("pub_handle")) td027PubHandle = value;
                if (field == StringView("pub_play_gen")) td027PubPlayGen = value;
                if (field == StringView("fail_status")) td027FailStatus = value;
                if (field == StringView("fail_err")) td027FailErr = value;
                if (field == StringView("stale_status")) td027StaleStatus = value;
                if (field == StringView("stale_err")) td027StaleErr = value;
                if (field == StringView("s33_status")) td027S33Status = value;
                if (field == StringView("s64_status")) td027S64Status = value;
                if (field == StringView("s64_handle")) td027S64Handle = value;
                if (field == StringView("s64_play_gen")) td027S64PlayGen = value;
                if (field == StringView("const_ok")) td027ConstOk = value;
                if (field == StringView("post_ack_ok")) td027PostAckOk = value;
            }
        }
        return r;
    }
    Result<void> StageUiBindFloat32(StringView, StringView, float) noexcept override { return AcceptCoreOp(ScriptUnifiedOpCode::StageUiBind, 48u); }
    Result<void> StageUiBindBool(StringView, StringView, bool) noexcept override { return AcceptCoreOp(ScriptUnifiedOpCode::StageUiBind, 48u); }
    Result<void> StageUiBindText(StringView model, StringView field, StringView text) noexcept override {
        Result<void> r = AcceptCoreOp(ScriptUnifiedOpCode::StageUiBind, 64u);
        if (r.IsOk() && model == StringView("td017") && field == StringView("last_arg")) {
            const size_t n = text.Size() < sizeof(lastUiArg) - 1u ? text.Size() : sizeof(lastUiArg) - 1u;
            if (n > 0u && text.Data() != nullptr) memcpy(lastUiArg, text.Data(), n);
            lastUiArg[n] = '\0';
        }
        return r;
    }
    Result<void> StageUiWindowCommand(const ScriptUiWindowCommand&) noexcept override { return AcceptCoreOp(ScriptUnifiedOpCode::StageUiWindow, 64u); }
    Result<void> StageLocaleSwitch(StringView) noexcept override { return AcceptCoreOp(ScriptUnifiedOpCode::StageLocaleSwitch, 32u); }
    StringView ActiveLocaleTag() const noexcept override { return StringView("zh-Hans"); }
    StringView ResolveLocalizedText(StringView k) const noexcept override { return k; }

    Result<void> RequestLevelSwitch(uint32_t, StringView) noexcept override {
        pendingLifecycle = true;
        return AcceptCoreOp(ScriptUnifiedOpCode::RequestLevelSwitch, 32u);
    }
    Result<void> RequestRestart() noexcept override {
        pendingLifecycle = true;
        return AcceptCoreOp(ScriptUnifiedOpCode::RequestRestart, 8u);
    }
    Result<void> RequestSetPaused(bool) noexcept override {
        pendingLifecycle = true;
        return AcceptCoreOp(ScriptUnifiedOpCode::RequestSetPaused, 8u);
    }
    bool HasPendingLifecycleRequest() const noexcept override { return pendingLifecycle; }
    ScriptErrorLatch ErrorLatch() const noexcept override { return legacyLatch; }
    void LatchScriptFault(Error error) noexcept override {
        if (!legacyLatch.hasError) {
            legacyLatch.hasError = true;
            legacyLatch.opIndex = error.position;
            legacyLatch.firstError = error;
        }
        batch.LatchExternalError(FirstError::Make(ErrorCodeToContractError(error.code),
                                                  ErrorStage::FixedStepPreflight, error.position));
    }

    // Group 6 P21 overrides
    Result<uint32_t> StagePresentationCommand(const ScriptPresentationCmd& cmd) noexcept override {
        const uint32_t nextOp = batch.totalOps + 1u;
        const FirstError valErr = ValidatePresentationCommand(cmd, nextOp, batch.createdLocalRefs);
        if (valErr.HasError()) {
            LatchFirstError(valErr);
            return Result<uint32_t>::Failure(
                Error{ContractErrorToErrorCode(valErr.code), StringView("P21"), StringView("invalid pres cmd"), nextOp});
        }
        uint32_t localRef = 0u;
        if (!batch.TryAcceptOp(cmd.opcode, static_cast<uint32_t>(kScriptPresentationCmdWireBytes),
                               ErrorStage::FixedStepPreflight, &localRef)) {
            const FirstError fe = batch.errorLatch.First();
            LatchFirstError(fe);
            return Result<uint32_t>::Failure(
                Error{ContractErrorToErrorCode(fe.code), StringView("P21"), StringView("pres capacity exceeded"), fe.opIndex});
        }
        uint8_t wire[kScriptPresentationCmdWireBytes]{};
        if (!EncodePresentationCmdLe(cmd, wire, sizeof(wire), 0u)) {
            const FirstError fe = FirstError::Make(ContractError::InvalidEncoding, ErrorStage::WireDecode, nextOp);
            LatchFirstError(fe);
            return Result<uint32_t>::Failure(Error{ErrorCode::InvalidEncoding, StringView("P21"), StringView("wire encode failed"), nextOp});
        }
        ScriptPresentationCmd roundTrip{};
        if (!DecodePresentationCmdLe(wire, sizeof(wire), 0u, roundTrip)) {
            const FirstError fe = FirstError::Make(ContractError::InvalidEncoding, ErrorStage::WireDecode, nextOp);
            LatchFirstError(fe);
            return Result<uint32_t>::Failure(Error{ErrorCode::InvalidEncoding, StringView("P21"), StringView("wire decode failed"), nextOp});
        }
        presHasher.Update(wire, sizeof(wire));
        lastDecodedCommand = roundTrip;
        ++presCmdCount;
        return Result<uint32_t>::Success(localRef);
    }

    uint32_t ActivePresentationReceiptCount() const noexcept override {
        uint32_t count = 0u;
        for (uint32_t i = 0u; i < kReceiptCap; ++i) {
            if (seededReceiptActive[i]) {
                ++count;
            }
        }
        return count;
    }

    bool ReadActivePresentationReceiptAt(uint32_t index, PresentationReceiptSummary& out) const noexcept override {
        uint32_t activeIdx[kReceiptCap]{};
        uint32_t count = 0u;
        for (uint32_t i = 0u; i < kReceiptCap; ++i) {
            if (seededReceiptActive[i]) {
                activeIdx[count++] = i;
            }
        }
        // Deterministic ascending sort by requestId (zero heap, zero STL).
        for (uint32_t i = 1u; i < count; ++i) {
            const uint32_t key = activeIdx[i];
            const uint64_t keyReq = seededReceipts[key].requestId;
            uint32_t j = i;
            while (j > 0u && seededReceipts[activeIdx[j - 1u]].requestId > keyReq) {
                activeIdx[j] = activeIdx[j - 1u];
                --j;
            }
            activeIdx[j] = key;
        }
        if (index >= count) {
            return false;
        }
        const CommandReceipt& r = seededReceipts[activeIdx[index]];
        out.requestId = r.requestId;
        out.status = static_cast<int32_t>(r.status);
        out.errorCode = static_cast<uint32_t>(r.errorCode);
        out.resultHandle = r.resultHandle.IsValid() ? static_cast<uint64_t>(r.resultHandle.slot) : 0u;
        out.playGeneration = r.resultHandle.IsValid() ? r.resultHandle.playGeneration : 0u;
        out.opOrdinal = r.opOrdinal;
        return true;
    }

    Result<CommandReceipt> QueryPresentationReceipt(uint64_t requestId) const noexcept override {
        if (requestId == 0u) {
            return Result<CommandReceipt>::Failure(
                Error{ErrorCode::NotFound, StringView("P21"), StringView("receipt not found"), 51u});
        }
        for (uint32_t i = 0u; i < kReceiptCap; ++i) {
            if (seededReceiptActive[i] && seededReceipts[i].requestId == requestId) {
                return Result<CommandReceipt>::Success(seededReceipts[i]);
            }
        }
        return Result<CommandReceipt>::Failure(
            Error{ErrorCode::NotFound, StringView("P21"), StringView("receipt not found"), 51u});
    }

    Result<void> AcknowledgePresentationReceipt(uint64_t requestId) noexcept override {
        if (requestId == 0u) {
            return Result<void>::Failure(
                Error{ErrorCode::NotFound, StringView("P21"), StringView("receipt not found"), 52u});
        }
        for (uint32_t i = 0u; i < kReceiptCap; ++i) {
            if (seededReceiptActive[i] && seededReceipts[i].requestId == requestId) {
                seededReceiptActive[i] = false;
                seededReceipts[i] = CommandReceipt{};
                ++seededReceiptAckCount;
                return Result<void>::Success();
            }
        }
        return Result<void>::Failure(
            Error{ErrorCode::NotFound, StringView("P21"), StringView("receipt not found"), 52u});
    }

    FirstError FirstErrorRecord() const noexcept override { return batch.errorLatch.First(); }
    void LatchFirstError(const FirstError& err) noexcept override {
        if (!err.HasError()) return;
        batch.LatchExternalError(err);
        if (!legacyLatch.hasError) {
            legacyLatch.hasError = true;
            legacyLatch.opIndex = err.opIndex;
            legacyLatch.firstError = Error{ContractErrorToErrorCode(err.code), StringView("P21"),
                                           StringView("first error latched"), err.opIndex};
        }
    }
    StringView PresentationProtocolDigest() const noexcept override { return protocolDigest; }
    uint64_t ActiveProgramGeneration() const noexcept override { return programGen; }
};

bool TestWireCodecAndMalformation() {
    ScriptPresentationCmd cmd{};
    cmd.opcode = ScriptUnifiedOpCode::PresEffectPlay;
    cmd.assetGuid = UINT64_C(0xab00000000000001);
    cmd.targetLocalRef = 0u;
    cmd.u32A = static_cast<uint32_t>(ClockDomain::VisualFrame);
    cmd.u32B = 8u;
    cmd.f0 = -0.0f; // Must canonicalize to +0.0f
    cmd.f1 = 12.5f;
    cmd.f2 = 1.0f;
    cmd.f3 = 0.0f;

    uint8_t buf[kScriptPresentationCmdWireBytes]{};
    CHECK(EncodePresentationCmdLe(cmd, buf, sizeof(buf), 0u));
    // Verify -0.0f canonicalized to +0.0f bits (0x00000000)
    CHECK(ReadLe32(buf + 80u) == 0u);

    ScriptPresentationCmd dec{};
    CHECK(DecodePresentationCmdLe(buf, sizeof(buf), 0u, dec));
    CHECK(dec.opcode == cmd.opcode && dec.assetGuid == cmd.assetGuid && dec.f1 == 12.5f);

    // Negative vectors: truncated buffer, invalid opcode 999, non-zero trailer, NaN payload
    CHECK(!DecodePresentationCmdLe(buf, sizeof(buf) - 1u, 0u, dec));
    uint8_t badOp[kScriptPresentationCmdWireBytes]{};
    memcpy(badOp, buf, sizeof(buf));
    WriteLe16(badOp, 999u);
    CHECK(!DecodePresentationCmdLe(badOp, sizeof(badOp), 0u, dec));

    uint8_t badTrailer[kScriptPresentationCmdWireBytes]{};
    memcpy(badTrailer, buf, sizeof(buf));
    badTrailer[96u] = 1u;
    CHECK(!DecodePresentationCmdLe(badTrailer, sizeof(badTrailer), 0u, dec));

    uint8_t badNan[kScriptPresentationCmdWireBytes]{};
    memcpy(badNan, buf, sizeof(buf));
    WriteLe32(badNan + 80u, 0x7FC00000u);
    CHECK(!DecodePresentationCmdLe(badNan, sizeof(badNan), 0u, dec));

    // NaN / high-bits packed valueBits rejection for PresDrawSector & PresDrawPolyline
    {
        uint8_t wire[kScriptPresentationCmdWireBytes]{};
        ScriptPresentationCmd nanSec{};
        nanSec.opcode = ScriptUnifiedOpCode::PresDrawSector;
        nanSec.f2 = 10.0f;
        nanSec.u32C = 8u;
        nanSec.valueBits = 0x7FC00000u; // quiet NaN
        CHECK(ValidatePresentationCommand(nanSec, 1u, 0u).code == ContractError::InvalidArgument);
        CHECK(!EncodePresentationCmdLe(nanSec, wire, sizeof(wire), 0u));

        ScriptPresentationCmd hiSec = nanSec;
        hiSec.valueBits = (UINT64_C(1) << 32u) | 0x3F800000u;
        CHECK(ValidatePresentationCommand(hiSec, 1u, 0u).code == ContractError::InvalidArgument);
        CHECK(!EncodePresentationCmdLe(hiSec, wire, sizeof(wire), 0u));

        ScriptPresentationCmd nanPoly{};
        nanPoly.opcode = ScriptUnifiedOpCode::PresDrawPolyline;
        nanPoly.f3 = 2.0f;
        nanPoly.valueBits = 0x7F800000u; // +Inf
        CHECK(ValidatePresentationCommand(nanPoly, 1u, 0u).code == ContractError::InvalidArgument);
        CHECK(!EncodePresentationCmdLe(nanPoly, wire, sizeof(wire), 0u));

        ScriptPresentationCmd goodPoly{};
        goodPoly.opcode = ScriptUnifiedOpCode::PresDrawPolyline;
        goodPoly.f3 = 2.0f;
        goodPoly.valueBits = static_cast<uint64_t>(F32ToBits(4.0f));
        CHECK(!ValidatePresentationCommand(goodPoly, 1u, 0u).HasError());
        CHECK(EncodePresentationCmdLe(goodPoly, wire, sizeof(wire), 0u));
        WriteLe64(wire + 56u, 0x7FC00000u);
        ScriptPresentationCmd badDec{};
        CHECK(!DecodePresentationCmdLe(wire, sizeof(wire), 0u, badDec));

        // Presentation op cap 256 / 257 atomic preflight (no mutation on reject)
        ScriptBatchBudgetTracker pTr{};
        for (uint32_t i = 0u; i < kScriptMaxPresentationOpsPerStep; ++i) {
            CHECK(pTr.TryAcceptOp(ScriptUnifiedOpCode::PresPrefabPrewarm, 104u, ErrorStage::FixedStepPreflight));
        }
        CHECK(pTr.presentationOps == kScriptMaxPresentationOpsPerStep && pTr.totalOps == kScriptMaxPresentationOpsPerStep);
        CHECK(!pTr.TryAcceptOp(ScriptUnifiedOpCode::PresPrefabPrewarm, 104u, ErrorStage::FixedStepPreflight));
        CHECK(pTr.presentationOps == kScriptMaxPresentationOpsPerStep && pTr.totalOps == kScriptMaxPresentationOpsPerStep);
        CHECK(pTr.errorLatch.First().code == ContractError::OutOfCapacity && pTr.errorLatch.First().opIndex == 257u);
    }

    {
        ScriptBatchBudgetTracker budget{};
        constexpr ScriptUnifiedOpCode op = ScriptUnifiedOpCode::PresPrefabPrewarm;
        constexpr ErrorStage stage = ErrorStage::FixedStepPreflight;
        CHECK(budget.TryAcceptOp(op, kScriptMaxBatchPayloadBytes, stage));
        CHECK(!budget.TryAcceptOp(op, 1u, stage));
        CHECK(budget.errorLatch.First().requiredCapacity == kScriptMaxBatchPayloadBytes + 1u);
        budget.Reset();
        CHECK(budget.TryAcceptOp(op, 1u, stage));
        CHECK(!budget.TryAcceptOp(op, UINT32_MAX, stage));
        const FirstError first = budget.errorLatch.First();
        CHECK(first.code == ContractError::OutOfCapacity && first.opIndex == 2u);
        CHECK(first.requiredCapacity == UINT32_MAX && first.availableCapacity == kScriptMaxBatchPayloadBytes);
        CHECK(!budget.TryAcceptOp(op, 1u, stage) && budget.errorLatch.First() == first);
        CHECK(budget.totalOps == 1u && budget.payloadBytes == 1u);
    }

    // V09 64-bit AssetGUID precision non-collision: 0020000000000000 vs 0020000000000001
    AssetGUID g0{}, g1{}, gZero{};
    CHECK(ParseAssetGuidHex("0020000000000000", 16u, g0));
    CHECK(ParseAssetGuidHex("0020000000000001", 16u, g1));
    CHECK(g0 != g1 && g0.value + 1u == g1.value);
    CHECK(!ParseAssetGuidHex("0000000000000000", 16u, gZero));
    return true;
}

bool RunCommonBridgeParitySuite(IScriptHost2D& host, const char* profileTag) {
    P21WorldContext world{};

    // 0. Protocol digest mismatch rejection before execution
    world.protocolDigest = StringView("0000000000000000000000000000000000000000000000000000000000000000");
    world.BeginStep(18u);
    CHECK(host.StepWorld(world).Code() == ErrorCode::IncompatibleContent);
    world.protocolDigest = StringView(kScriptPresentationProtocolDigestSha256);

    // 1. TD-017: 0, 16, 17 (with pre-commit rollback + retry), 32, and 33 (32 + 1 drain) with CJK args!
    const uint32_t tdCounts[] = {0u, 16u, 17u, 32u, 33u};
    for (uint32_t total : tdCounts) {
        world.ResetQueue();
        for (uint32_t i = 0u; i < total; ++i) {
            char src[32]{};
            char arg[64]{};
            snprintf(src, sizeof(src), "btn_%u", i);
            snprintf(arg, sizeof(arg), "\xe4\xb8\xad\xe6\x96\x87\xe5\x8f\x82\xe6\x95\xb0_%u", i); // "中文参数_<i>"
            CHECK(world.EnqueueUiAction(1000u + i, 200u + i, "hud", "ui_action", src, arg));
        }

        // For total == 17, simulate pre-commit failure -> rollback (do NOT drain) -> retry consumes exact 17 once!
        if (total == 17u) {
            world.PrepareStepFromQueue();
            world.BeginStep(1u);
            CHECK(host.StepWorld(world).IsOk());
            CHECK(world.lastUiCount == 17u);
            // Rollback: do NOT call CommitStep(); queue still has all 17!
            CHECK(world.QueuedCount() == 17u);
        }

        uint32_t drainedTotal = 0u;
        uint32_t steps = 0u;
        do {
            world.PrepareStepFromQueue();
            world.BeginStep(1u);
            CHECK(host.StepWorld(world).IsOk());
            CHECK(!world.ErrorLatch().hasError);
            const uint32_t expectedStep = (total - drainedTotal) > 32u ? 32u : (total - drainedTotal);
            CHECK(world.lastUiCount == expectedStep);
            int32_t expSeq = 0;
            int32_t expId = 0;
            for (uint32_t k = 0u; k < expectedStep; ++k) {
                expSeq += static_cast<int32_t>(1000u + drainedTotal + k);
                expId += static_cast<int32_t>(200u + drainedTotal + k);
            }
            CHECK(world.lastSeqSum == expSeq);
            CHECK(world.lastIdSum == expId);
            if (expectedStep > 0u) {
                char expArg[64]{};
                snprintf(expArg, sizeof(expArg), "\xe4\xb8\xad\xe6\x96\x87\xe5\x8f\x82\xe6\x95\xb0_%u",
                         drainedTotal + expectedStep - 1u);
                CHECK(strcmp(world.lastUiArg, expArg) == 0);
            }
            world.CommitStep();
            drainedTotal += expectedStep;
            ++steps;
        } while (world.QueuedCount() > 0u);

        CHECK(drainedTotal == total);
        if (total == 33u) {
            CHECK(steps == 2u); // 32 + 1 drain!
        } else {
            CHECK(steps == 1u);
        }
    }
    printf("PARITY[%s] TD017_0_16_17_32_33_DRAIN=PASS\n", profileTag);

    // TD-017 OOB index rejection
    world.ResetQueue();
    CHECK(world.EnqueueUiAction(1u, 1u, "hud", "ui_action", "b0", "ok"));
    world.PrepareStepFromQueue();
    world.BeginStep(2u);
    CHECK(host.StepWorld(world).Code() == ErrorCode::InvalidArgument);
    printf("PARITY[%s] TD017_OOB_REJECT=PASS code=%u\n", profileTag, static_cast<unsigned>(world.FirstErrorRecord().code));

    // 2. V17 Batch limits: Scene 1024/1025, UI 256/257, VFX 64/65, Total 2048/2049
    world.ResetQueue();
    world.PrepareStepFromQueue();

    world.BeginStep(3u);
    CHECK(host.StepWorld(world).IsOk() && world.batch.sceneOps == 1024u);
    world.BeginStep(4u);
    CHECK(host.StepWorld(world).Code() == ErrorCode::OutOfCapacity);
    const FirstError eScene = world.FirstErrorRecord();
    CHECK(eScene.code == ContractError::OutOfCapacity && eScene.opIndex == 1025u);
    printf("PARITY[%s] V17_SCENE_1024_1025=PASS err=%u op=%u\n", profileTag,
           static_cast<unsigned>(eScene.code), eScene.opIndex);

    world.BeginStep(5u);
    CHECK(host.StepWorld(world).IsOk() && world.batch.uiOps == 256u);
    world.BeginStep(6u);
    CHECK(host.StepWorld(world).Code() == ErrorCode::OutOfCapacity);
    const FirstError eUi = world.FirstErrorRecord();
    CHECK(eUi.code == ContractError::OutOfCapacity && eUi.opIndex == 257u);
    printf("PARITY[%s] V17_UI_256_257=PASS err=%u op=%u\n", profileTag,
           static_cast<unsigned>(eUi.code), eUi.opIndex);

    world.BeginStep(7u);
    CHECK(host.StepWorld(world).IsOk() && world.batch.vfxOps == 64u);
    world.BeginStep(8u);
    CHECK(host.StepWorld(world).Code() == ErrorCode::OutOfCapacity);
    const FirstError eVfx = world.FirstErrorRecord();
    CHECK(eVfx.code == ContractError::OutOfCapacity && eVfx.opIndex == 65u);
    printf("PARITY[%s] V17_VFX_64_65=PASS err=%u op=%u\n", profileTag,
           static_cast<unsigned>(eVfx.code), eVfx.opIndex);

    world.BeginStep(9u);
    CHECK(host.StepWorld(world).IsOk() && world.batch.totalOps == 2048u);
    world.BeginStep(10u);
    CHECK(host.StepWorld(world).Code() == ErrorCode::OutOfCapacity);
    const FirstError eTotal = world.FirstErrorRecord();
    CHECK(eTotal.code == ContractError::OutOfCapacity && eTotal.opIndex == 2049u);
    printf("PARITY[%s] V17_TOTAL_2048_2049=PASS err=%u op=%u\n", profileTag,
           static_cast<unsigned>(eTotal.code), eTotal.opIndex);

    // 3. V17 Nano 4x512+1 encoding vector (both reject identically at Scene cap opIndex == 1025!)
    world.BeginStep(11u);
    CHECK(host.StepWorld(world).Code() == ErrorCode::OutOfCapacity);
    CHECK(world.FirstErrorRecord().code == ContractError::OutOfCapacity && world.FirstErrorRecord().opIndex == 1025u);

    // 4. First-error precedence: invalid scale=0 at op #3 followed by 70 VFX overflow attempts -> MUST latch InvalidArgument @ op 3!
    world.BeginStep(12u);
    CHECK(host.StepWorld(world).Code() == ErrorCode::InvalidArgument);
    const FirstError eFirst = world.FirstErrorRecord();
    CHECK(eFirst.code == ContractError::InvalidArgument && eFirst.opIndex == 3u);
    printf("PARITY[%s] FIRST_ERROR_PRECEDENCE=PASS err=%u op=%u\n", profileTag,
           static_cast<unsigned>(eFirst.code), eFirst.opIndex);

    // 5. All 5 Presentation Families full walkthrough + canonical LE wire SHA-256 parity!
    world.BeginStep(13u);
    CHECK(host.StepWorld(world).IsOk());
    world.CommitStep();
    char presHex[65]{};
    FormatSha256Hex(world.lastPresDigest, presHex);
    CHECK(world.presCmdCount == 50u);
    printf("PARITY[%s] PRES_5_FAMILIES=PASS count=%u sha256=%s\n", profileTag, world.presCmdCount, presHex);

    // 6. Zero AssetGUID, Forward LocalRef, FixedUpdate clock rewrite, and 16+1 persistent field checks
    world.BeginStep(14u);
    CHECK(host.StepWorld(world).Code() == ErrorCode::InvalidArgument);
    CHECK(world.FirstErrorRecord().code == ContractError::InvalidArgument && world.FirstErrorRecord().opIndex == 1u);
    printf("PARITY[%s] ZERO_GUID_REJECT=PASS err=%u op=%u\n", profileTag,
           static_cast<unsigned>(world.FirstErrorRecord().code), world.FirstErrorRecord().opIndex);

    world.BeginStep(15u);
    CHECK(host.StepWorld(world).Code() == ErrorCode::InvalidArgument);
    CHECK(world.FirstErrorRecord().code == ContractError::InvalidArgument && world.FirstErrorRecord().opIndex == 1u);
    printf("PARITY[%s] FORWARD_REF_REJECT=PASS err=%u op=%u\n", profileTag,
           static_cast<unsigned>(world.FirstErrorRecord().code), world.FirstErrorRecord().opIndex);

    world.BeginStep(16u);
    CHECK(host.StepWorld(world).Code() == ErrorCode::InvalidState);
    CHECK(world.FirstErrorRecord().code == ContractError::InvalidState && world.FirstErrorRecord().opIndex == 1u);
    printf("PARITY[%s] FIXED_CLOCK_REJECT=PASS err=%u op=%u\n", profileTag,
           static_cast<unsigned>(world.FirstErrorRecord().code), world.FirstErrorRecord().opIndex);

    world.BeginStep(17u);
    CHECK(host.StepWorld(world).Code() == ErrorCode::OutOfCapacity);
    CHECK(world.FirstErrorRecord().code == ContractError::OutOfCapacity && world.FirstErrorRecord().opIndex == 18u);
    printf("PARITY[%s] FIELD_16_OVERWRITE_17_REJECT=PASS err=%u op=%u\n", profileTag,
           static_cast<unsigned>(world.FirstErrorRecord().code), world.FirstErrorRecord().opIndex);

    // 7. Recovery step after all fault injections
    world.BeginStep(18u);
    CHECK(host.StepWorld(world).IsOk());
    CHECK(!world.ErrorLatch().hasError && world.lastRecoveryGen == static_cast<int32_t>(world.programGen));
    printf("PARITY[%s] RECOVERY_AFTER_FAULTS=PASS gen=%d\n", profileTag, world.lastRecoveryGen);

    // 8. Dual-bridge audit regressions: NaN packed valueBits, 256/257 pres cap, in-script VFX 65 & mixed UI 257 latch
    world.BeginStep(19u);
    CHECK(host.StepWorld(world).Code() == ErrorCode::InvalidArgument);
    CHECK(world.FirstErrorRecord().code == ContractError::InvalidArgument && world.FirstErrorRecord().opIndex == 1u);
    world.BeginStep(20u);
    CHECK(host.StepWorld(world).Code() == ErrorCode::InvalidArgument);
    CHECK(world.FirstErrorRecord().code == ContractError::InvalidArgument && world.FirstErrorRecord().opIndex == 1u);
    printf("PARITY[%s] DRAW_SECTOR_POLYLINE_NAN_REJECT=PASS err=%u op=%u\n", profileTag,
           static_cast<unsigned>(world.FirstErrorRecord().code), world.FirstErrorRecord().opIndex);

    world.BeginStep(21u);
    CHECK(host.StepWorld(world).IsOk() && world.batch.presentationOps == 256u);
    world.BeginStep(22u);
    CHECK(host.StepWorld(world).Code() == ErrorCode::OutOfCapacity);
    CHECK(world.FirstErrorRecord().code == ContractError::OutOfCapacity && world.FirstErrorRecord().opIndex == 257u);
    printf("PARITY[%s] PRES_256_257_CAP_PARITY=PASS err=%u op=%u\n", profileTag,
           static_cast<unsigned>(world.FirstErrorRecord().code), world.FirstErrorRecord().opIndex);

    world.BeginStep(23u);
    CHECK(host.StepWorld(world).Code() == ErrorCode::OutOfCapacity);
    CHECK(world.FirstErrorRecord().code == ContractError::OutOfCapacity && world.FirstErrorRecord().opIndex == 65u);
    printf("PARITY[%s] INSCRIPT_VFX_65_LATCH_PARITY=PASS err=%u op=%u\n", profileTag,
           static_cast<unsigned>(world.FirstErrorRecord().code), world.FirstErrorRecord().opIndex);

    world.BeginStep(24u);
    CHECK(host.StepWorld(world).Code() == ErrorCode::OutOfCapacity);
    CHECK(world.FirstErrorRecord().code == ContractError::OutOfCapacity && world.FirstErrorRecord().opIndex == 258u);
    printf("PARITY[%s] MIXED_UI_256_257_PARITY=PASS err=%u op=%u\n", profileTag,
           static_cast<unsigned>(world.FirstErrorRecord().code), world.FirstErrorRecord().opIndex);

    // 9. TD-027 Dual-bridge 64-slot receipt snapshot inspection & same-step ack parity
    world.ResetReceipts();
    const WorldKey wk = WorldKey::Pack(1u, 1u);
    {
        CommandReceipt rPub{};
        rPub.requestId = 101u;
        rPub.session = 1u;
        rPub.world = wk;
        rPub.programVersion = 1u;
        rPub.opOrdinal = 1u;
        rPub.status = ReceiptStatus::Published;
        rPub.errorCode = ContractError::Ok;
        rPub.resultHandle = PresentationHandle{1u, wk, 42u, 3u, 7u, ObjectKind::EffectInstance, 0u};
        CHECK(world.SeedReceipt(rPub));

        CommandReceipt rFail{};
        rFail.requestId = 102u;
        rFail.session = 1u;
        rFail.world = wk;
        rFail.programVersion = 1u;
        rFail.opOrdinal = 2u;
        rFail.status = ReceiptStatus::Failed;
        rFail.errorCode = ContractError::UnsupportedPlatform;
        CHECK(world.SeedReceipt(rFail));

        CommandReceipt rStale{};
        rStale.requestId = 103u;
        rStale.session = 1u;
        rStale.world = wk;
        rStale.programVersion = 1u;
        rStale.opOrdinal = 3u;
        rStale.status = ReceiptStatus::Stale;
        rStale.errorCode = ContractError::StaleLease;
        CHECK(world.SeedReceipt(rStale));

        for (uint32_t slot = 4u; slot <= 63u; ++slot) {
            CommandReceipt rMid{};
            rMid.requestId = 100u + slot;
            rMid.session = 1u;
            rMid.world = wk;
            rMid.programVersion = 1u;
            rMid.opOrdinal = slot;
            rMid.status = ReceiptStatus::Ready;
            rMid.errorCode = ContractError::Ok;
            rMid.resultHandle = PresentationHandle{1u, wk, 100u + slot, 1u, 1u, ObjectKind::TweenInstance, 0u};
            CHECK(world.SeedReceipt(rMid));
        }

        CommandReceipt r64{};
        r64.requestId = 164u;
        r64.session = 1u;
        r64.world = wk;
        r64.programVersion = 1u;
        r64.opOrdinal = 64u;
        r64.status = ReceiptStatus::Published;
        r64.errorCode = ContractError::Ok;
        r64.resultHandle = PresentationHandle{1u, wk, 640u, 2u, 9u, ObjectKind::EffectInstance, 0u};
        CHECK(world.SeedReceipt(r64));
        CHECK(world.ActivePresentationReceiptCount() == 64u);
    }

    world.BeginStep(25u);
    CHECK(host.StepWorld(world).IsOk());
    CHECK(!world.ErrorLatch().hasError);
    CHECK(world.td027PubStatus == static_cast<int32_t>(ReceiptStatus::Published));
    CHECK(world.td027PubErr == static_cast<int32_t>(ContractError::Ok));
    CHECK(world.td027PubHandle == 42);
    CHECK(world.td027PubPlayGen == 7);
    CHECK(world.td027FailStatus == static_cast<int32_t>(ReceiptStatus::Failed));
    CHECK(world.td027FailErr == static_cast<int32_t>(ContractError::UnsupportedPlatform));
    CHECK(world.td027StaleStatus == static_cast<int32_t>(ReceiptStatus::Stale));
    CHECK(world.td027StaleErr == static_cast<int32_t>(ContractError::StaleLease));
    CHECK(world.td027S33Status == static_cast<int32_t>(ReceiptStatus::Ready));
    CHECK(world.td027S64Status == static_cast<int32_t>(ReceiptStatus::Published));
    CHECK(world.td027S64Handle == 640);
    CHECK(world.td027S64PlayGen == 9);
    CHECK(world.td027ConstOk == 1);
    CHECK(world.td027PostAckOk == 1);
    CHECK(world.seededReceiptAckCount == 3u);
    CHECK(world.ActivePresentationReceiptCount() == 61u);
    CHECK(world.QueryPresentationReceipt(101u).Code() == ErrorCode::NotFound);
    CHECK(world.QueryPresentationReceipt(102u).Code() == ErrorCode::NotFound);
    CHECK(world.QueryPresentationReceipt(164u).Code() == ErrorCode::NotFound);
    CHECK(world.QueryPresentationReceipt(103u).IsOk());
    printf("PARITY[%s] TD027_RECEIPTS=PASS pub=%d/%d/%d/%d fail=%d/%d stale=%d/%d s33=%d s64=%d/%d/%d ack=%u/%u\n",
           profileTag, world.td027PubStatus, world.td027PubErr, world.td027PubHandle, world.td027PubPlayGen,
           world.td027FailStatus, world.td027FailErr, world.td027StaleStatus, world.td027StaleErr,
           world.td027S33Status, world.td027S64Status, world.td027S64Handle, world.td027S64PlayGen,
           world.seededReceiptAckCount, world.ActivePresentationReceiptCount());
    world.ResetReceipts();

    // Exercise both production bridges, including the Nano replay, on a
    // high-bit instance ID. Verify the encoded command, not only script success.
    CommandReceipt tween{};
    tween.requestId = 201u;
    tween.session = 1u;
    tween.world = wk;
    tween.programVersion = 1u;
    tween.opOrdinal = 1u;
    tween.status = ReceiptStatus::Published;
    tween.errorCode = ContractError::Ok;
    tween.resultHandle = PresentationHandle{1u, wk, 0x8000002Au, 3u, 7u, ObjectKind::TweenInstance, 0u};
    CHECK(world.SeedReceipt(tween));
    world.BeginStep(26u);
    CHECK(host.StepWorld(world).IsOk());
    CHECK(world.presCmdCount == 1u && world.ActivePresentationReceiptCount() == 0u);
    const ScriptPresentationCmd& command = world.lastDecodedCommand;
    CHECK(command.opcode == ScriptUnifiedOpCode::PresTweenControl);
    CHECK(command.keyA == 0x8000002Au && command.targetLocalRef == 0u);
    CHECK(command.u32A == 7u && command.u32B == 1u && command.f3 == 0.5f);
    ScriptPresentationCmd ambiguous = command;
    ambiguous.targetLocalRef = 1u;
    CHECK(ValidatePresentationCommand(ambiguous, 1u, 1u).code == ContractError::InvalidArgument);
    world.CommitStep();
    char tweenHex[65]{};
    FormatSha256Hex(world.lastPresDigest, tweenHex);
    for (uint64_t tick = 27u; tick <= 32u; ++tick) {
        world.BeginStep(tick);
        CHECK(host.StepWorld(world).Code() == ErrorCode::InvalidArgument);
        CHECK(world.FirstErrorRecord().code == ContractError::InvalidArgument);
        CHECK(world.FirstErrorRecord().opIndex == 1u && world.presCmdCount == 0u);
    }
    printf("PARITY[%s] TWEEN_HANDLE=PASS rejected=6 ambiguous=1 sha256=%s\n", profileTag, tweenHex);

    CommandReceipt effect = tween;
    effect.requestId = 202u;
    effect.resultHandle = PresentationHandle{1u, wk, UINT32_MAX - 1u, 2u, 9u, ObjectKind::EffectInstance, 0u};
    CHECK(world.SeedReceipt(effect));
    char stopHex[65]{};
    char releaseHex[65]{};
    for (uint64_t tick = 33u; tick <= 34u; ++tick) {
        const bool stop = tick == 33u;
        world.BeginStep(tick);
        CHECK(host.StepWorld(world).IsOk());
        CHECK(world.presCmdCount == 1u && world.ActivePresentationReceiptCount() == (stop ? 1u : 0u));
        const ScriptPresentationCmd& fx = world.lastDecodedCommand;
        CHECK(fx.opcode == (stop ? ScriptUnifiedOpCode::PresEffectStopEmission : ScriptUnifiedOpCode::PresEffectRelease));
        CHECK(fx.keyA == UINT32_MAX - 1u && fx.targetLocalRef == 0u);
        CHECK(fx.u32A == 9u && fx.flags == (stop ? 1u : 0u));
        ambiguous = fx;
        ambiguous.targetLocalRef = 1u;
        CHECK(ValidatePresentationCommand(ambiguous, 1u, 1u).code == ContractError::InvalidArgument);
        world.CommitStep();
        FormatSha256Hex(world.lastPresDigest, stop ? stopHex : releaseHex);
    }
    for (uint64_t tick = 35u; tick <= 39u; ++tick) {
        world.BeginStep(tick);
        CHECK(host.StepWorld(world).Code() == ErrorCode::InvalidArgument);
        CHECK(world.FirstErrorRecord().code == ContractError::InvalidArgument);
        CHECK(world.FirstErrorRecord().opIndex == 1u && world.presCmdCount == 0u);
    }
    printf("PARITY[%s] EFFECT_HANDLE=PASS rejected=5 ambiguous=2 stop=%s release=%s\n",
           profileTag, stopHex, releaseHex);

    // This bridge fixture supplies consumer receipts. Real window resolution
    // and visual mounting belong to the Runtime2D integration tests.
    char bindHex[65]{};
    char unbindHex[65]{};
    for (uint64_t tick = 40u; tick <= 43u; ++tick) {
        const bool unbind = tick == 43u;
        world.BeginStep(tick);
        CHECK(host.StepWorld(world).IsOk());
        CHECK(world.presCmdCount == (unbind ? 1u : 2u));
        CHECK(world.ActivePresentationReceiptCount() == 0u);
        const ScriptPresentationCmd& ui = world.lastDecodedCommand;
        CHECK(ui.opcode == (unbind ? ScriptUnifiedOpCode::PresUiUnbind : ScriptUnifiedOpCode::PresUiBindVisual));
        CHECK(ui.keyA == UINT64_C(0x0020000000000001) && ui.keyB == UINT64_C(0x0020000000000003));
        CHECK(ui.flags == 1u && ui.u32B == 0u && ui.targetLocalRef == (unbind ? 0u : 1u));
        ScriptPresentationCmd bad = ui;
        bad.u32B = 1u;
        CHECK(ValidatePresentationCommand(bad, 1u, 1u).code == ContractError::InvalidArgument);
        bad.u32B = 0u;
        bad.flags = 2u;
        CHECK(ValidatePresentationCommand(bad, 1u, 1u).code == ContractError::InvalidArgument);
        bad.flags = 0u;
        CHECK(ValidatePresentationCommand(bad, 1u, 1u).code == ContractError::InvalidArgument);
        bad.flags = 1u;
        bad.opcode = ScriptUnifiedOpCode::PresUiBindImage;
        CHECK(ValidatePresentationCommand(bad, 1u, 1u).code == ContractError::InvalidArgument);
        world.CommitStep();
        char digest[65]{};
        FormatSha256Hex(world.lastPresDigest, digest);
        if (tick == 40u) {
            memcpy(bindHex, digest, sizeof(bindHex));
        } else if (unbind) {
            memcpy(unbindHex, digest, sizeof(unbindHex));
        } else {
            CHECK(strcmp(bindHex, digest) == 0);
        }
        if (tick < 42u) {
            CommandReceipt refusal{};
            refusal.requestId = 301u + tick - 40u;
            refusal.session = 1u;
            refusal.world = wk;
            refusal.programVersion = 1u;
            refusal.opOrdinal = 2u;
            refusal.status = ReceiptStatus::Failed;
            refusal.errorCode = tick == 40u ? ContractError::NotFound : ContractError::DuplicateKey;
            CHECK(world.SeedReceipt(refusal));
        }
    }
    for (uint64_t tick = 44u; tick <= 47u; ++tick) {
        world.BeginStep(tick);
        CHECK(host.StepWorld(world).Code() == ErrorCode::InvalidArgument);
        CHECK(world.FirstErrorRecord().code == ContractError::InvalidArgument);
        CHECK(world.FirstErrorRecord().opIndex == 1u && world.presCmdCount == 0u);
    }
    printf("PARITY[%s] DECLARED_VISUAL=PASS retry=2 rejected=4 bind=%s unbind=%s\n",
           profileTag, bindHex, unbindHex);

    return true;
}

#if defined(NOVA_P21_TEST_INTERPRETER) && (NOVA_P21_TEST_INTERPRETER == 1)
bool LoadFileToBuffer(const char* path, char* outBuf, size_t cap, size_t& outLen) noexcept {
    FILE* f = fopen(path, "rb");
    if (f == nullptr) return false;
    outLen = fread(outBuf, 1u, cap - 1u, f);
    fclose(f);
    outBuf[outLen] = '\0';
    return outLen > 0u;
}

bool TestInterpreterProfile(AllocatorContext alloc, const char* scriptPath) {
    static char srcBuf[65536]{};
    size_t srcLen = 0u;
    CHECK(LoadFileToBuffer(scriptPath, srcBuf, sizeof(srcBuf), srcLen));

    DasScriptHost2D host;
    CHECK(host.Initialize(alloc).IsOk());
    CHECK(host.VerifyPresentationProtocolDigest(StringView(kScriptPresentationProtocolDigestSha256)).IsOk());
    CHECK(host.VerifyPresentationProtocolDigest(StringView("deadbeef")).Code() == ErrorCode::IncompatibleContent);

    CHECK(host.LoadSource(StringView("p21_rules.das"), StringView(srcBuf, srcLen)).IsOk());
    CHECK(host.ProgramGeneration() == 1u);
    CHECK(host.IsProgramGenerationCurrent(1u));
    CHECK(host.ValidateTicketProgramGeneration(1u).IsOk());

    CHECK(RunCommonBridgeParitySuite(host, "INTERP"));

    // Hot-reload generation checks:
    // 1) Failed reload preserves gen 1 and active program
    CHECK(host.PrepareReload(StringView("bad.das"), StringView("options gen2\n broken syntax {{{")).IsErr());
    CHECK(host.ProgramGeneration() == 1u);
    CHECK(host.ValidateTicketProgramGeneration(1u).IsOk());

    // 2) Valid reload + commit bumps generation to 2 and invalidates gen-1 tickets
    CHECK(host.PrepareReload(StringView("p21_rules_v2.das"), StringView(srcBuf, srcLen)).IsOk());
    CHECK(host.ProgramGeneration() == 1u); // Not bumped before commit!
    CHECK(host.CommitPreparedReload().IsOk());
    CHECK(host.ProgramGeneration() == 2u);
    CHECK(!host.IsProgramGenerationCurrent(1u));
    CHECK(host.IsProgramGenerationCurrent(2u));
    CHECK(host.ValidateTicketProgramGeneration(1u).Code() == ErrorCode::VersionMismatch);
    CHECK(host.ValidateTicketProgramGeneration(2u).IsOk());

    // Verify AsyncTicket validation via IScriptWorldContext
    P21WorldContext world{};
    world.programGen = host.ProgramGeneration();
    world.BeginStep(18u);
    AsyncTicket oldTicket{};
    oldTicket.requestId = 1u;
    oldTicket.session = 1u;
    oldTicket.world = WorldKey{world.stepInfo.worldKey};
    oldTicket.programVersion = 1u;
    CHECK(world.ValidateTicketGeneration(oldTicket).Code() == ErrorCode::VersionMismatch);
    AsyncTicket newTicket = oldTicket;
    newTicket.programVersion = 2u;
    CHECK(world.ValidateTicketGeneration(newTicket).IsOk());
    CHECK(host.StepWorld(world).IsOk() && world.lastRecoveryGen == 2);

    host.Shutdown();
    printf("PASS INTERP_HOT_RELOAD_GEN old_rejected=1 new_accepted=1\n");
    return true;
}
#endif

#if defined(NOVA_P21_TEST_NANO_AOT) && (NOVA_P21_TEST_NANO_AOT == 1)
bool TestNanoAotProfile(AllocatorContext alloc) {
    nova::web_r2d::NanoAotScriptHost2D host;
    CHECK(host.Initialize(alloc).IsOk());
    CHECK(host.SupportsWorldContext());

    // Static Nano dynamic reload MUST return UnsupportedPlatform; LoadSource("") is init confirmation only.
    CHECK(host.LoadSource(StringView("rules.das"), StringView("")).IsOk());
    CHECK(host.LoadSource(StringView("rules_v2.das"), StringView("options gen2\n")).Code() ==
          ErrorCode::UnsupportedPlatform);
    CHECK(host.TryReload(StringView("rules_v2.das"), StringView("options gen2\n")).Code() ==
          ErrorCode::UnsupportedPlatform);

    CHECK(RunCommonBridgeParitySuite(host, "NANO"));

    // Verify direct snapshot > 32 inbound actions is rejected OutOfCapacity (never truncated)
    P21WorldContext world{};
    world.stepUiEventCount = kScriptMaxUiEventsPerStep + 1u;
    world.BeginStep(1u);
    CHECK(host.StepWorld(world).Code() == ErrorCode::OutOfCapacity);

    host.Shutdown();
    printf("PASS NANO_STATIC_RELOAD_REJECT=1 SNAPSHOT_33_REJECT=1\n");
    return true;
}
#endif

} // namespace

int main(int argc, char** argv) {
    HeapAllocator heap;
    bool ok = TestWireCodecAndMalformation();
#if defined(NOVA_P21_TEST_INTERPRETER) && (NOVA_P21_TEST_INTERPRETER == 1)
    const char* scriptPath = (argc > 1) ? argv[1] : "tests/presentation/P21/p21_dual_bridge_rules.das";
    ok = ok && TestInterpreterProfile(heap.Context(), scriptPath);
#elif defined(NOVA_P21_TEST_NANO_AOT) && (NOVA_P21_TEST_NANO_AOT == 1)
    (void)argc;
    (void)argv;
    ok = ok && TestNanoAotProfile(heap.Context());
#else
    (void)argc;
    (void)argv;
#endif
    const bool clean = heap.ActiveCount() == 0u && heap.ActiveBytes() == 0u &&
                       heap.InvalidDeallocationCount() == 0u && heap.CrossContextDeallocationCount() == 0u;
    printf("p21_checks=%u active=%llu bytes=%llu clean=%d\n", g_checks,
           static_cast<unsigned long long>(heap.ActiveCount()),
           static_cast<unsigned long long>(heap.ActiveBytes()), clean ? 1 : 0);
    return (ok && clean) ? 0 : 1;
}
