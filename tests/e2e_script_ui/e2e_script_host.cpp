#include "e2e_script_host.hpp"

#include <limits.h>
#include <new>
#include <stdint.h>
#include <string.h>

#include "dascript_reload.hpp"
#include "reflection.hpp"

namespace nova::e2e_script_ui {
namespace {

inline constexpr TypeGUID kHudControllerTypeGuid = UINT64_C(0x4E4F564100001001);
inline constexpr TypeGUID kHudActionModeEnumGuid = UINT64_C(0x4E4F564100002001);
inline constexpr reload::ModuleId kRootModuleId = 1u;
inline constexpr reload::ModuleId kPeerModuleId = 2u;

uint64_t NextNonZeroEpoch(uint64_t current) noexcept {
    const uint64_t next = current + 1u;
    return next == 0u ? 1u : next;
}

bool IsValidHudActionMode(int64_t rawMode) noexcept {
    return rawMode == static_cast<int64_t>(HudActionMode::PanicProbe) ||
           rawMode == static_cast<int64_t>(HudActionMode::Normal) ||
           rawMode == static_cast<int64_t>(HudActionMode::Boost);
}

Result<int32_t> ComputeCheckedScriptArg(int64_t rawMode, int64_t deltaRaw) noexcept {
    if (!IsValidHudActionMode(rawMode)) {
        return Result<int32_t>::Failure(Error{ErrorCode::InvalidArgument, StringView("E2E.Reflect"),
                                              StringView("invalid HudActionMode enum value"), 0});
    }
    if (deltaRaw < static_cast<int64_t>(INT32_MIN) || deltaRaw > static_cast<int64_t>(INT32_MAX)) {
        return Result<int32_t>::Failure(Error{ErrorCode::Overflow, StringView("E2E.Reflect"),
                                              StringView("action delta out of int32 range"), 0});
    }
    int32_t scriptArg = static_cast<int32_t>(deltaRaw);
    if (rawMode == static_cast<int64_t>(HudActionMode::Boost)) {
        if (deltaRaw < static_cast<int64_t>(INT32_MIN / 2) || deltaRaw > static_cast<int64_t>(INT32_MAX / 2)) {
            return Result<int32_t>::Failure(Error{ErrorCode::Overflow, StringView("E2E.Reflect"),
                                                  StringView("boosted action delta overflows int32"), 0});
        }
        scriptArg = static_cast<int32_t>(deltaRaw * 2);
    } else if (rawMode == static_cast<int64_t>(HudActionMode::PanicProbe) && scriptArg >= 0) {
        scriptArg = -1;
    }
    return Result<int32_t>::Success(scriptArg);
}

Result<void> ValidateScriptPathInput(StringView path, const char* emptyMessage) noexcept {
    if (path.Data() == nullptr || path.IsEmpty()) {
        return Result<void>::Failure(Error{ErrorCode::InvalidArgument, StringView("E2E.Host"),
                                           StringView(emptyMessage), 0});
    }
    if (path.Size() > kMaxScriptPathBytes) {
        const uint32_t pos = path.Size() > UINT32_MAX ? UINT32_MAX : static_cast<uint32_t>(path.Size());
        return Result<void>::Failure(Error{ErrorCode::OutOfCapacity, StringView("E2E.Host"),
                                           StringView("script path exceeds maximum byte limit"), pos});
    }
    if (path.ContainsEmbeddedNul() || !path.CheckUtf8().IsValid()) {
        return Result<void>::Failure(Error{ErrorCode::InvalidEncoding, StringView("E2E.Host"),
                                           StringView("script path contains NUL or invalid UTF-8"), 0});
    }
    for (size_t i = 0u; i < path.Size(); ++i) {
        const uint8_t b = static_cast<uint8_t>(path[i]);
        if (b < 0x20u || b == 0x7Fu) {
            return Result<void>::Failure(Error{ErrorCode::InvalidEncoding, StringView("E2E.Host"),
                                               StringView("script path contains control character"),
                                               static_cast<uint32_t>(i)});
        }
    }
    return Result<void>::Success();
}

Result<void> ValidateScriptSourceInput(StringView source, const char* emptyMessage) noexcept {
    if (source.Data() == nullptr || source.IsEmpty()) {
        return Result<void>::Failure(Error{ErrorCode::InvalidArgument, StringView("E2E.Host"),
                                           StringView(emptyMessage), 0});
    }
    if (source.Size() > kMaxScriptSourceBytes) {
        const uint32_t pos = source.Size() > UINT32_MAX ? UINT32_MAX : static_cast<uint32_t>(source.Size());
        return Result<void>::Failure(Error{ErrorCode::OutOfCapacity, StringView("E2E.Host"),
                                           StringView("script source exceeds maximum byte limit"), pos});
    }
    if (source.ContainsEmbeddedNul() || !source.CheckUtf8().IsValid()) {
        return Result<void>::Failure(Error{ErrorCode::InvalidEncoding, StringView("E2E.Host"),
                                           StringView("script source contains NUL or invalid UTF-8"), 0});
    }
    return Result<void>::Success();
}

uint64_t Fnv1a64Bytes(const void* data, size_t size, uint64_t seed = UINT64_C(0xCBF29CE484222325)) noexcept {
    uint64_t hash = seed;
    const auto* bytes = static_cast<const uint8_t*>(data);
    for (size_t i = 0; i < size; ++i) {
        hash ^= static_cast<uint64_t>(bytes[i]);
        hash *= UINT64_C(0x100000001B3);
    }
    return hash;
}

void CopyDiag(const reload::ReloadDiagnostic& src, ReloadDiagSnapshot& dst) noexcept {
    dst = ReloadDiagSnapshot{};
    dst.code = src.error.code;
    dst.phase = static_cast<uint8_t>(src.phase);
    dst.program = src.program;
    dst.line = src.line;
    dst.fieldId = src.fieldId;
    memcpy(dst.detail, src.detail, sizeof(dst.detail));
    dst.detail[sizeof(dst.detail) - 1] = '\0';
}

void CopyErrorToDiag(const Error& err, ReloadDiagSnapshot& dst) noexcept {
    dst = ReloadDiagSnapshot{};
    dst.code = err.code;
    if (err.message.Data() != nullptr && err.message.Size() > 0) {
        const size_t n = err.message.Size() < (sizeof(dst.detail) - 1) ? err.message.Size() : (sizeof(dst.detail) - 1);
        memcpy(dst.detail, err.message.Data(), n);
        dst.detail[n] = '\0';
    }
}

struct HudDispatchBinding {
    reload::ReloadSession* session = nullptr;
    reload::InstanceHandle hudActor{};
    reload::ReloadDiagnostic* diag = nullptr;
    uint32_t* signalEmitCount = nullptr;
    uint64_t expectedHudVersion = 0u;
    uint64_t expectedSubId = 0u;
    Error ptrCallError{};
};

Result<void> ValidateDispatchBinding(const HudDispatchBinding* binding, bool requireDiag) noexcept {
    if (binding == nullptr || binding->session == nullptr || !binding->hudActor.IsValid() ||
        (requireDiag && binding->diag == nullptr)) {
        return Result<void>::Failure(Error{ErrorCode::InvalidState, StringView("E2E.Reflect"),
                                           StringView("invalid dispatch binding"), 0});
    }
    if (binding->expectedHudVersion != 0u &&
        binding->session->ProgramVersion(kHudProgramId) != binding->expectedHudVersion) {
        return Result<void>::Failure(Error{ErrorCode::StaleLease, StringView("E2E.Reflect"),
                                           StringView("stale dispatch binding version"), 0});
    }
    if (binding->expectedSubId != 0u && !binding->session->IsCallbackActive(binding->expectedSubId)) {
        return Result<void>::Failure(Error{ErrorCode::StaleLease, StringView("E2E.Reflect"),
                                           StringView("stale dispatch callback subscription"), 0});
    }
    return Result<void>::Success();
}

Result<Variant> ReadStateFieldVariant(const void* instance, uint64_t fieldId, VariantType expectedType) noexcept {
    const auto* binding = static_cast<const HudDispatchBinding*>(instance);
    if (const Result<void> valid = ValidateDispatchBinding(binding, false); valid.IsErr()) {
        return Result<Variant>::Failure(valid.GetError());
    }
    const reload::StateInstance* state = binding->session->InstanceState(binding->hudActor);
    if (state == nullptr) {
        return Result<Variant>::Failure(Error{ErrorCode::NotFound, StringView("E2E.Reflect"),
                                              StringView("missing instance state"), 0});
    }
    const Variant* val = state->Find(fieldId);
    if (val == nullptr) {
        return Result<Variant>::Failure(Error{ErrorCode::NotFound, StringView("E2E.Reflect"),
                                              StringView("field not present in active schema"), 0});
    }
    if (val->Type() != expectedType) {
        return Result<Variant>::Failure(Error{ErrorCode::IncompatibleContent, StringView("E2E.Reflect"),
                                              StringView("field type mismatch"), 0});
    }
    return Result<Variant>::Success(*val);
}

Result<Variant> GetScoreProp(const void* inst) noexcept { return ReadStateFieldVariant(inst, kFieldScore, VariantType::Int64); }
Result<Variant> GetHpProp(const void* inst) noexcept { return ReadStateFieldVariant(inst, kFieldHp, VariantType::Int64); }
Result<Variant> GetAliveProp(const void* inst) noexcept { return ReadStateFieldVariant(inst, kFieldAlive, VariantType::Bool); }
Result<Variant> GetBonusProp(const void* inst) noexcept { return ReadStateFieldVariant(inst, kFieldBonus, VariantType::Int64); }
Result<Variant> GetComboProp(const void* inst) noexcept { return ReadStateFieldVariant(inst, kFieldCombo, VariantType::Int64); }
Result<Variant> GetShieldProp(const void* inst) noexcept { return ReadStateFieldVariant(inst, kFieldShield, VariantType::Bool); }

Result<Variant> DispatchHudClickVariant(void* instance, Span<const Variant> args) noexcept {
    auto* binding = static_cast<HudDispatchBinding*>(instance);
    if (const Result<void> valid = ValidateDispatchBinding(binding, true); valid.IsErr()) {
        return Result<Variant>::Failure(valid.GetError());
    }
    if (args.Size() != 2u) {
        return Result<Variant>::Failure(Error{ErrorCode::InvalidArgument, StringView("E2E.Reflect"),
                                              StringView("expected 2 arguments"), 0});
    }
    int64_t modeRaw = 0;
    int64_t deltaRaw = 0;
    if (!args[0].TryGetInt64(modeRaw) || !args[1].TryGetInt64(deltaRaw)) {
        return Result<Variant>::Failure(Error{ErrorCode::InvalidArgument, StringView("E2E.Reflect"),
                                              StringView("expected Int64 mode and delta"), 0});
    }
    const Result<int32_t> checkedArg = ComputeCheckedScriptArg(modeRaw, deltaRaw);
    if (checkedArg.IsErr()) {
        return Result<Variant>::Failure(checkedArg.GetError());
    }
    const Result<uint32_t> delivered =
        binding->session->DispatchCallback(kHudClickEventId, checkedArg.Value(), binding->diag);
    if (delivered.IsErr()) {
        return Result<Variant>::Failure(delivered.GetError());
    }
    if (delivered.Value() != 1u) {
        return Result<Variant>::Failure(Error{ErrorCode::InvalidState, StringView("E2E.Reflect"),
                                              StringView("unexpected callback delivery count"), delivered.Value()});
    }
    const reload::StateInstance* state = binding->session->InstanceState(binding->hudActor);
    const Variant* scoreField = state != nullptr ? state->Find(kFieldScore) : nullptr;
    int64_t score = 0;
    if (scoreField == nullptr || !scoreField->TryGetInt64(score)) {
        return Result<Variant>::Failure(Error{ErrorCode::InvalidState, StringView("E2E.Reflect"),
                                              StringView("score field unreadable after dispatch"), 0});
    }
    if (binding->signalEmitCount != nullptr) {
        ++(*binding->signalEmitCount);
    }
    return Result<Variant>::Success(Variant::FromInt64(score));
}

void DispatchHudClickPtr(void* instance, const void* const* rawArgs, void* rawRet) noexcept {
    auto* binding = static_cast<HudDispatchBinding*>(instance);
    if (rawRet != nullptr) {
        *static_cast<int64_t*>(rawRet) = -1;
    }
    if (binding == nullptr) {
        return;
    }
    binding->ptrCallError = Error{};
    if (const Result<void> valid = ValidateDispatchBinding(binding, true); valid.IsErr()) {
        binding->ptrCallError = valid.GetError();
        return;
    }
    if (rawArgs == nullptr || rawArgs[0] == nullptr || rawArgs[1] == nullptr || rawRet == nullptr) {
        binding->ptrCallError =
            Error{ErrorCode::InvalidArgument, StringView("E2E.Reflect"), StringView("null ptrcall slot"), 0};
        return;
    }
    const int64_t modeRaw = *static_cast<const int64_t*>(rawArgs[0]);
    const int64_t deltaRaw = *static_cast<const int64_t*>(rawArgs[1]);
    const Result<int32_t> checkedArg = ComputeCheckedScriptArg(modeRaw, deltaRaw);
    if (checkedArg.IsErr()) {
        binding->ptrCallError = checkedArg.GetError();
        return;
    }
    const Result<uint32_t> delivered =
        binding->session->DispatchCallback(kHudClickEventId, checkedArg.Value(), binding->diag);
    if (delivered.IsErr()) {
        binding->ptrCallError = delivered.GetError();
        return;
    }
    if (delivered.Value() != 1u) {
        binding->ptrCallError = Error{ErrorCode::InvalidState, StringView("E2E.Reflect"),
                                      StringView("unexpected callback delivery count"), delivered.Value()};
        return;
    }
    const reload::StateInstance* state = binding->session->InstanceState(binding->hudActor);
    const Variant* scoreField = state != nullptr ? state->Find(kFieldScore) : nullptr;
    int64_t score = 0;
    if (scoreField == nullptr || !scoreField->TryGetInt64(score)) {
        binding->ptrCallError = Error{ErrorCode::InvalidState, StringView("E2E.Reflect"),
                                      StringView("score field unreadable after dispatch"), 0};
        return;
    }
    if (binding->signalEmitCount != nullptr) {
        ++(*binding->signalEmitCount);
    }
    *static_cast<int64_t*>(rawRet) = score;
}

Result<void> PushProperty(AllocatorContext allocator, ClassDB& db, Array<PropertyInfo>& props, uint64_t fieldId,
                          const char* name, VariantType type, Variant defVal, PropertyGetterFn getter) noexcept {
    Result<StringName> interned = db.InternName(StringView(name));
    if (interned.IsErr()) {
        return Result<void>::Failure(interned.GetError());
    }
    PropertyInfo prop{};
    prop.stableFieldId = fieldId;
    prop.name = interned.Value();
    prop.variantType = type;
    prop.flags = PropertyFlags::Readable | PropertyFlags::Writable | PropertyFlags::Export | PropertyFlags::Observe;
    prop.defaultValue = defVal;
    prop.getter = getter;
    (void)allocator;
    if (!props.Reserve(props.Size() + 1u) || !props.TryPushBack(prop)) {
        return Result<void>::Failure(Error{ErrorCode::OutOfMemory, StringView("E2E.Reflect"),
                                           StringView("property push failed"), 0});
    }
    return Result<void>::Success();
}

} // namespace

struct ScriptReflectHostImpl {
    AllocatorContext allocator;
    ClassDB classDb;
    reload::ReloadSession session;
    reload::DependencyGraph graph;
    reload::CallLease heldLease;
    reload::InstanceHandle hudActor{};
    reload::InstanceHandle peerActor{};
    TypeID hudTypeId = kInvalidTypeId;
    MethodID dispatchMethodId = kInvalidMethodId;
    StringName dispatchMethodName{};
    uint64_t schemaHash = 0;
    uint32_t schemaBytes = 0;
    uint32_t signalEmitCount = 0;
    uint64_t bindGeneration = 1u;

    explicit ScriptReflectHostImpl(AllocatorContext alloc) noexcept
        : allocator(alloc), classDb(alloc), session(alloc), graph(alloc) {}
};

namespace {
void DestroyHostImpl(AllocatorContext allocator, ScriptReflectHostImpl*& impl) noexcept {
    if (impl != nullptr) {
        impl->heldLease.End();
        impl->session.CancelPrepared();
        impl->~ScriptReflectHostImpl();
        allocator.DeallocateRaw(impl, sizeof(ScriptReflectHostImpl), alignof(ScriptReflectHostImpl));
        impl = nullptr;
    }
}
} // namespace

ScriptReflectHost::~ScriptReflectHost() { Shutdown(); }

void ScriptReflectHost::Shutdown() noexcept {
    if (m_impl != nullptr) {
        DestroyHostImpl(m_allocator, m_impl);
        m_hostEpoch = NextNonZeroEpoch(m_hostEpoch);
    }
    m_allocator = AllocatorContext{};
}

Result<void> ScriptReflectHost::Initialize(AllocatorContext allocator, StringView v1Path, StringView v1Source,
                                           ReloadDiagSnapshot& outDiag) noexcept {
    outDiag = ReloadDiagSnapshot{};
    if (!allocator.IsValid()) {
        const Error err{ErrorCode::InvalidArgument, StringView("E2E.Host"), StringView("invalid allocator"), 0};
        CopyErrorToDiag(err, outDiag);
        return Result<void>::Failure(err);
    }
    if (const Result<void> pathOk = ValidateScriptPathInput(v1Path, "empty or null initial script path");
        pathOk.IsErr()) {
        CopyErrorToDiag(pathOk.GetError(), outDiag);
        return pathOk;
    }
    if (const Result<void> srcOk = ValidateScriptSourceInput(v1Source, "empty or null initial script source");
        srcOk.IsErr()) {
        CopyErrorToDiag(srcOk.GetError(), outDiag);
        return srcOk;
    }

    // Build into a fresh candidate so any failure preserves prior live state with 0 leaks.
    void* mem = allocator.AllocateRaw(sizeof(ScriptReflectHostImpl), alignof(ScriptReflectHostImpl));
    if (mem == nullptr) {
        const Error err{ErrorCode::OutOfMemory, StringView("E2E.Host"), StringView("failed to allocate host impl"), 0};
        CopyErrorToDiag(err, outDiag);
        return Result<void>::Failure(err);
    }
    ScriptReflectHostImpl* candidate = ::new (mem) ScriptReflectHostImpl(allocator);

    auto failCandidate = [&](const Error& err) noexcept -> Result<void> {
        CopyErrorToDiag(err, outDiag);
        DestroyHostImpl(allocator, candidate);
        return Result<void>::Failure(err);
    };
    auto failCandidateDiag = [&](const reload::ReloadDiagnostic& diag, const Error& err) noexcept -> Result<void> {
        CopyDiag(diag, outDiag);
        DestroyHostImpl(allocator, candidate);
        return Result<void>::Failure(err);
    };

    // 1. Register EnumInfo HudActionMode in ClassDB.
    {
        EnumInfo actionEnum{};
        actionEnum.enumGuid = kHudActionModeEnumGuid;
        Result<StringName> enumName = candidate->classDb.InternName(StringView("HudActionMode"));
        if (enumName.IsErr()) {
            return failCandidate(enumName.GetError());
        }
        actionEnum.name = enumName.Value();
        actionEnum.values = Array<EnumValueInfo>(allocator);
        const struct {
            const char* label;
            int64_t val;
        } kEnumVals[] = {
            {"PanicProbe", static_cast<int64_t>(HudActionMode::PanicProbe)},
            {"Normal", static_cast<int64_t>(HudActionMode::Normal)},
            {"Boost", static_cast<int64_t>(HudActionMode::Boost)},
        };
        for (size_t i = 0; i < sizeof(kEnumVals) / sizeof(kEnumVals[0]); ++i) {
            Result<StringName> vn = candidate->classDb.InternName(StringView(kEnumVals[i].label));
            if (vn.IsErr() || !actionEnum.values.Reserve(actionEnum.values.Size() + 1u) ||
                !actionEnum.values.TryPushBack(EnumValueInfo{vn.Value(), kEnumVals[i].val})) {
                return failCandidate(Error{ErrorCode::OutOfMemory, StringView("E2E.Reflect"),
                                           StringView("enum value push failed"), 0});
            }
        }
        const Result<void> regEnum = candidate->classDb.RegisterEnum(actionEnum);
        if (regEnum.IsErr()) {
            return failCandidate(regEnum.GetError());
        }
    }

    // 2. Register TypeInfo HudController (properties matching .das stableFieldIds, method + enum param, signal).
    {
        TypeInfo hudType{};
        hudType.typeGuid = kHudControllerTypeGuid;
        hudType.schemaVersion = 1u;
        Result<StringName> tn = candidate->classDb.InternName(StringView("HudController"));
        if (tn.IsErr()) {
            return failCandidate(tn.GetError());
        }
        hudType.name = tn.Value();
        hudType.size = 64u;
        hudType.alignment = 8u;
        hudType.isTriviallyRelocatable = true;
        hudType.properties = Array<PropertyInfo>(allocator);
        hudType.methods = Array<MethodInfo>(allocator);
        hudType.signals = Array<SignalInfo>(allocator);

        if (PushProperty(allocator, candidate->classDb, hudType.properties, kFieldScore, "score", VariantType::Int64,
                         Variant::FromInt64(0), &GetScoreProp)
                .IsErr() ||
            PushProperty(allocator, candidate->classDb, hudType.properties, kFieldHp, "hp", VariantType::Int64,
                         Variant::FromInt64(100), &GetHpProp)
                .IsErr() ||
            PushProperty(allocator, candidate->classDb, hudType.properties, kFieldAlive, "alive", VariantType::Bool,
                         Variant::FromBool(true), &GetAliveProp)
                .IsErr() ||
            PushProperty(allocator, candidate->classDb, hudType.properties, kFieldBonus, "bonus", VariantType::Int64,
                         Variant::FromInt64(5), &GetBonusProp)
                .IsErr() ||
            PushProperty(allocator, candidate->classDb, hudType.properties, kFieldCombo, "combo", VariantType::Int64,
                         Variant::FromInt64(2), &GetComboProp)
                .IsErr() ||
            PushProperty(allocator, candidate->classDb, hudType.properties, kFieldShield, "shield", VariantType::Bool,
                         Variant::FromBool(true), &GetShieldProp)
                .IsErr()) {
            return failCandidate(Error{ErrorCode::OutOfMemory, StringView("E2E.Reflect"),
                                       StringView("failed to populate HudController properties"), 0});
        }

        MethodInfo dispatchMethod{};
        Result<StringName> mn = candidate->classDb.InternName(StringView("DispatchHudClick"));
        Result<StringName> p0n = candidate->classDb.InternName(StringView("actionMode"));
        Result<StringName> p1n = candidate->classDb.InternName(StringView("delta"));
        if (mn.IsErr() || p0n.IsErr() || p1n.IsErr()) {
            return failCandidate(Error{ErrorCode::OutOfMemory, StringView("E2E.Reflect"),
                                       StringView("intern method names failed"), 0});
        }
        candidate->dispatchMethodName = mn.Value();
        dispatchMethod.name = mn.Value();
        dispatchMethod.returnType = VariantType::Int64;
        dispatchMethod.hasSideEffects = true;
        dispatchMethod.variantCall = &DispatchHudClickVariant;
        dispatchMethod.ptrCall = &DispatchHudClickPtr;
        dispatchMethod.parameters = Array<ParameterInfo>(allocator);

        ParameterInfo pMode{};
        pMode.name = p0n.Value();
        pMode.variantType = VariantType::Int64;
        pMode.enumTypeGuid = kHudActionModeEnumGuid;

        ParameterInfo pDelta{};
        pDelta.name = p1n.Value();
        pDelta.variantType = VariantType::Int64;
        pDelta.hasDefaultValue = true;
        pDelta.defaultValue = Variant::FromInt64(1);

        if (!dispatchMethod.parameters.Reserve(2u) || !dispatchMethod.parameters.TryPushBack(pMode) ||
            !dispatchMethod.parameters.TryPushBack(pDelta) || !hudType.methods.Reserve(1u) ||
            !hudType.methods.TryPushBack(static_cast<MethodInfo&&>(dispatchMethod))) {
            return failCandidate(Error{ErrorCode::OutOfMemory, StringView("E2E.Reflect"),
                                       StringView("method registration failed"), 0});
        }

        SignalInfo sig{};
        Result<StringName> sn = candidate->classDb.InternName(StringView("OnHudUpdated"));
        Result<StringName> sp0 = candidate->classDb.InternName(StringView("score"));
        Result<StringName> sp1 = candidate->classDb.InternName(StringView("hp"));
        if (sn.IsErr() || sp0.IsErr() || sp1.IsErr()) {
            return failCandidate(Error{ErrorCode::OutOfMemory, StringView("E2E.Reflect"),
                                       StringView("signal intern failed"), 0});
        }
        sig.name = sn.Value();
        sig.payloadFields = Array<ParameterInfo>(allocator);
        ParameterInfo sf0{};
        sf0.name = sp0.Value();
        sf0.variantType = VariantType::Int64;
        ParameterInfo sf1{};
        sf1.name = sp1.Value();
        sf1.variantType = VariantType::Int64;
        if (!sig.payloadFields.Reserve(2u) || !sig.payloadFields.TryPushBack(sf0) ||
            !sig.payloadFields.TryPushBack(sf1) || !hudType.signals.Reserve(1u) ||
            !hudType.signals.TryPushBack(static_cast<SignalInfo&&>(sig))) {
            return failCandidate(Error{ErrorCode::OutOfMemory, StringView("E2E.Reflect"),
                                       StringView("signal push failed"), 0});
        }

        Result<TypeID> regType = candidate->classDb.RegisterType(hudType);
        if (regType.IsErr()) {
            return failCandidate(regType.GetError());
        }
        candidate->hudTypeId = regType.Value();
        const Result<void> frozen = candidate->classDb.Freeze();
        if (frozen.IsErr()) {
            return failCandidate(frozen.GetError());
        }
        const VariantType argTypes[] = {VariantType::Int64, VariantType::Int64};
        Result<MethodID> mid = candidate->classDb.ResolveMethod(
            candidate->hudTypeId, candidate->dispatchMethodName, Span<const VariantType>(argTypes, 2u));
        if (mid.IsErr()) {
            return failCandidate(mid.GetError());
        }
        candidate->dispatchMethodId = mid.Value();

        Result<String> schemaJson = candidate->classDb.ExportApiSchemaJson();
        if (schemaJson.IsErr()) {
            return failCandidate(schemaJson.GetError());
        }
        const StringView sv = schemaJson.Value().View();
        candidate->schemaBytes = static_cast<uint32_t>(sv.Size());
        candidate->schemaHash = Fnv1a64Bytes(sv.Data(), sv.Size());
    }

    // 3. Register real daScript v1 programs in ReloadSession & build DependencyGraph.
    reload::ReloadDiagnostic diag{};
    const reload::DaScriptSource initial[] = {
        {kHudProgramId, kHudControllerTypeGuid, v1Path, v1Source},
        {kPeerProgramId, kHudControllerTypeGuid + 1ull, v1Path, v1Source},
    };
    reload::DaScriptReloadFactory factory(allocator, candidate->session,
                                          Span<const reload::DaScriptSource>(initial, 2u));
    if (const Result<void> r = factory.Register(kHudProgramId, diag); r.IsErr()) {
        return failCandidateDiag(diag, r.GetError());
    }
    if (const Result<void> r = factory.Register(kPeerProgramId, diag); r.IsErr()) {
        return failCandidateDiag(diag, r.GetError());
    }

    Result<reload::InstanceHandle> hudInst = candidate->session.CreateInstance(kHudProgramId, &diag);
    if (hudInst.IsErr()) {
        return failCandidateDiag(diag, hudInst.GetError());
    }
    Result<reload::InstanceHandle> peerInst = candidate->session.CreateInstance(kPeerProgramId, &diag);
    if (peerInst.IsErr()) {
        return failCandidateDiag(diag, peerInst.GetError());
    }
    candidate->hudActor = hudInst.Value();
    candidate->peerActor = peerInst.Value();

    Result<uint64_t> sub =
        candidate->session.ConnectCallback(kHudClickEventId, candidate->hudActor, reload::kDaScriptClick, &diag);
    if (sub.IsErr()) {
        return failCandidateDiag(diag, sub.GetError());
    }

    if (const Result<void> g1 = candidate->graph.AddModule(kRootModuleId, kHudProgramId, StringView("res://hud.das"),
                                                           {}, {}, {}, &diag);
        g1.IsErr()) {
        return failCandidateDiag(diag, g1.GetError());
    }
    const reload::ModuleId depRoot = kRootModuleId;
    if (const Result<void> g2 = candidate->graph.AddModule(kPeerModuleId, kPeerProgramId, StringView("res://peer.das"),
                                                           Span<const reload::ModuleId>(&depRoot, 1u), {}, {}, &diag);
        g2.IsErr()) {
        return failCandidateDiag(diag, g2.GetError());
    }

    // Atomic commit of candidate host: tear down any prior impl and advance host epoch.
    if (m_impl != nullptr) {
        DestroyHostImpl(m_allocator, m_impl);
    }
    m_allocator = allocator;
    m_impl = candidate;
    m_hostEpoch = NextNonZeroEpoch(m_hostEpoch);
    return Result<void>::Success();
}

ScriptReflectStats ScriptReflectHost::GetReflectStats() const noexcept {
    ScriptReflectStats stats{};
    if (m_impl == nullptr) {
        return stats;
    }
    stats.schemaHash = m_impl->schemaHash;
    stats.schemaBytes = m_impl->schemaBytes;
    stats.reflectedTypeCount = static_cast<uint32_t>(m_impl->classDb.TypeCount());
    stats.reflectedEnumCount = static_cast<uint32_t>(m_impl->classDb.EnumCount());
    const TypeInfo* info = m_impl->classDb.FindById(m_impl->hudTypeId);
    if (info != nullptr) {
        stats.reflectedPropertyCount = static_cast<uint32_t>(info->properties.Size());
    }
    return stats;
}

Result<HudScriptSnapshot> ScriptReflectHost::ReadHudState() const noexcept {
    if (m_impl == nullptr) {
        return Result<HudScriptSnapshot>::Failure(Error{ErrorCode::InvalidState, StringView("E2E.Host"),
                                                        StringView("host not initialized"), 0});
    }
    HudDispatchBinding binding{&m_impl->session, m_impl->hudActor, nullptr, nullptr};
    HudScriptSnapshot snap{};

    auto readIntProp = [&](uint64_t fieldId, int64_t& outVal, bool required) -> bool {
        const PropertyInfo* prop = m_impl->classDb.FindProperty(m_impl->hudTypeId, fieldId);
        if (prop == nullptr || prop->getter == nullptr) {
            return false;
        }
        Result<Variant> val = prop->getter(&binding);
        if (val.IsErr()) {
            return !required;
        }
        return val.Value().TryGetInt64(outVal);
    };
    auto readBoolProp = [&](uint64_t fieldId, bool& outVal, bool required) -> bool {
        const PropertyInfo* prop = m_impl->classDb.FindProperty(m_impl->hudTypeId, fieldId);
        if (prop == nullptr || prop->getter == nullptr) {
            return false;
        }
        Result<Variant> val = prop->getter(&binding);
        if (val.IsErr()) {
            return !required;
        }
        return val.Value().TryGetBool(outVal);
    };

    if (!readIntProp(kFieldScore, snap.score, true) || !readIntProp(kFieldHp, snap.hp, true) ||
        !readBoolProp(kFieldAlive, snap.alive, true)) {
        return Result<HudScriptSnapshot>::Failure(Error{ErrorCode::InvalidState, StringView("E2E.Host"),
                                                        StringView("missing core reflected hud fields"), 0});
    }

    const reload::StateInstance* hudState = m_impl->session.InstanceState(m_impl->hudActor);
    if (hudState != nullptr) {
        snap.hudFieldCount = static_cast<uint32_t>(hudState->FieldCount());
        if (hudState->Find(kFieldBonus) != nullptr) {
            snap.hasBonus = readIntProp(kFieldBonus, snap.bonus, true);
        }
        if (hudState->Find(kFieldCombo) != nullptr) {
            snap.hasCombo = readIntProp(kFieldCombo, snap.combo, true);
        }
        if (hudState->Find(kFieldShield) != nullptr) {
            snap.hasShield = readBoolProp(kFieldShield, snap.shield, true);
        }
    }

    const reload::StateInstance* peerState = m_impl->session.InstanceState(m_impl->peerActor);
    if (peerState != nullptr) {
        const Variant* ps = peerState->Find(kFieldScore);
        if (ps != nullptr) {
            (void)ps->TryGetInt64(snap.peerScore);
        }
        const Variant* pb = peerState->Find(kFieldBonus);
        if (pb != nullptr) {
            snap.peerHasBonus = pb->TryGetInt64(snap.peerBonus);
        }
    }

    snap.hudVersion = m_impl->session.ProgramVersion(kHudProgramId);
    snap.peerVersion = m_impl->session.ProgramVersion(kPeerProgramId);
    snap.activeSubId =
        m_impl->session.ActiveCallbackId(kHudClickEventId, m_impl->hudActor, reload::kDaScriptClick.method);
    snap.revokedSubCount = m_impl->session.RevokedCallbackCount();
    snap.currentTick = m_impl->session.CurrentTick();
    snap.preparedCount = m_impl->session.PreparedProgramCount();
    snap.inFlightCalls = m_impl->session.InFlightCalls();
    snap.canceledBatches = m_impl->session.CanceledBatchCount();
    snap.failedCommits = m_impl->session.FailedCommitCount();
    const reload::MigrationStats& ms = m_impl->session.LastMigrationStats();
    snap.lastPreservedFields = ms.preservedFields;
    snap.lastAddedFields = ms.addedFields;
    snap.lastDroppedFields = ms.droppedFields;
    snap.signalEmitCount = m_impl->signalEmitCount;
    return Result<HudScriptSnapshot>::Success(snap);
}

Result<int64_t> ScriptReflectHost::DispatchActionViaReflection(int64_t rawActionMode, int64_t delta, bool usePtrCall,
                                                               ReloadDiagSnapshot& outDiag) noexcept {
    outDiag = ReloadDiagSnapshot{};
    if (m_impl == nullptr) {
        const Error err{ErrorCode::InvalidState, StringView("E2E.Host"), StringView("host not initialized"), 0};
        CopyErrorToDiag(err, outDiag);
        return Result<int64_t>::Failure(err);
    }
    reload::ReloadDiagnostic diag{};
    const uint64_t activeVer = m_impl->session.ProgramVersion(kHudProgramId);
    const uint64_t activeSub =
        m_impl->session.ActiveCallbackId(kHudClickEventId, m_impl->hudActor, reload::kDaScriptClick.method);
    HudDispatchBinding binding{&m_impl->session, m_impl->hudActor, &diag, &m_impl->signalEmitCount, activeVer,
                               activeSub, Error{}};

    if (usePtrCall) {
        const Result<int32_t> checkedArg = ComputeCheckedScriptArg(rawActionMode, delta);
        if (checkedArg.IsErr()) {
            CopyErrorToDiag(checkedArg.GetError(), outDiag);
            return Result<int64_t>::Failure(checkedArg.GetError());
        }
        const MethodInfo* method = m_impl->classDb.FindMethod(m_impl->hudTypeId, m_impl->dispatchMethodId);
        if (method == nullptr) {
            const Error err{ErrorCode::NotFound, StringView("E2E.Reflect"), StringView("missing dispatch method"), 0};
            CopyErrorToDiag(err, outDiag);
            return Result<int64_t>::Failure(err);
        }
        int64_t outScore = -1;
        const PtrArgSlot slots[2] = {
            {&rawActionMode, sizeof(int64_t), alignof(int64_t), VariantType::Int64},
            {&delta, sizeof(int64_t), alignof(int64_t), VariantType::Int64},
        };
        const PtrReturnSlot retSlot{&outScore, sizeof(int64_t), alignof(int64_t)};
        const Result<void> invoked = InvokePtrCall(*method, &binding, Span<const PtrArgSlot>(slots, 2u), retSlot);
        if (invoked.IsErr()) {
            CopyErrorToDiag(invoked.GetError(), outDiag);
            return Result<int64_t>::Failure(invoked.GetError());
        }
        if (diag.error.code != ErrorCode::Ok) {
            CopyDiag(diag, outDiag);
            return Result<int64_t>::Failure(diag.error);
        }
        if (binding.ptrCallError.code != ErrorCode::Ok) {
            CopyErrorToDiag(binding.ptrCallError, outDiag);
            return Result<int64_t>::Failure(binding.ptrCallError);
        }
        return Result<int64_t>::Success(outScore);
    }

    const Variant args[2] = {Variant::FromInt64(rawActionMode), Variant::FromInt64(delta)};
    Result<Variant> res = CallVariantByName(m_impl->classDb, m_impl->hudTypeId, m_impl->dispatchMethodName, &binding,
                                            Span<const Variant>(args, 2u));
    if (res.IsErr()) {
        if (diag.error.code != ErrorCode::Ok) {
            CopyDiag(diag, outDiag);
        } else {
            CopyErrorToDiag(res.GetError(), outDiag);
        }
        return Result<int64_t>::Failure(res.GetError());
    }
    int64_t score = 0;
    if (!res.Value().TryGetInt64(score)) {
        const Error err{ErrorCode::IncompatibleContent, StringView("E2E.Reflect"), StringView("non-int64 return"), 0};
        CopyErrorToDiag(err, outDiag);
        return Result<int64_t>::Failure(err);
    }
    return Result<int64_t>::Success(score);
}

Result<int32_t> ScriptReflectHost::CallPeerDirect(int32_t delta, ReloadDiagSnapshot& outDiag) noexcept {
    outDiag = ReloadDiagSnapshot{};
    if (m_impl == nullptr) {
        const Error err{ErrorCode::InvalidState, StringView("E2E.Host"), StringView("host not initialized"), 0};
        CopyErrorToDiag(err, outDiag);
        return Result<int32_t>::Failure(err);
    }
    reload::ReloadDiagnostic diag{};
    Result<int32_t> res = m_impl->session.Call(m_impl->peerActor, reload::kDaScriptClick, delta, &diag);
    if (res.IsErr()) {
        CopyDiag(diag, outDiag);
    }
    return res;
}

Result<void> ScriptReflectHost::PrepareClosure(StringView hudPath, StringView hudSource, StringView peerPath,
                                               StringView peerSource, ReloadDiagSnapshot& outDiag) noexcept {
    outDiag = ReloadDiagSnapshot{};
    if (m_impl == nullptr) {
        const Error err{ErrorCode::InvalidState, StringView("E2E.Host"), StringView("host not initialized"), 0};
        CopyErrorToDiag(err, outDiag);
        return Result<void>::Failure(err);
    }
    if (const Result<void> r = ValidateScriptPathInput(hudPath, "empty or null hud script path"); r.IsErr()) {
        CopyErrorToDiag(r.GetError(), outDiag);
        return r;
    }
    if (const Result<void> r = ValidateScriptSourceInput(hudSource, "empty or null hud script source"); r.IsErr()) {
        CopyErrorToDiag(r.GetError(), outDiag);
        return r;
    }
    if (const Result<void> r = ValidateScriptPathInput(peerPath, "empty or null peer script path"); r.IsErr()) {
        CopyErrorToDiag(r.GetError(), outDiag);
        return r;
    }
    if (const Result<void> r = ValidateScriptSourceInput(peerSource, "empty or null peer script source"); r.IsErr()) {
        CopyErrorToDiag(r.GetError(), outDiag);
        return r;
    }

    const bool hadPreparedBefore = m_impl->session.HasPrepared();
    reload::ReloadDiagnostic diag{};
    const reload::DaScriptSource batch[] = {
        {kHudProgramId, kHudControllerTypeGuid, hudPath, hudSource},
        {kPeerProgramId, kHudControllerTypeGuid + 1ull, peerPath, peerSource},
    };
    reload::DaScriptReloadFactory factory(m_impl->allocator, m_impl->session,
                                          Span<const reload::DaScriptSource>(batch, 2u));
    const reload::ModuleId root = kRootModuleId;
    const Result<void> res =
        m_impl->session.PrepareFromClosure(m_impl->graph, Span<const reload::ModuleId>(&root, 1u), factory.Factory(),
                                           &diag);
    if (res.IsErr()) {
        if (!hadPreparedBefore && m_impl->session.HasPrepared()) {
            m_impl->session.CancelPrepared();
        }
        CopyDiag(diag, outDiag);
    }
    return res;
}

Result<void> ScriptReflectHost::CommitPrepared(uint64_t nextTick, ReloadDiagSnapshot& outDiag) noexcept {
    outDiag = ReloadDiagSnapshot{};
    if (m_impl == nullptr) {
        const Error err{ErrorCode::InvalidState, StringView("E2E.Host"), StringView("host not initialized"), 0};
        CopyErrorToDiag(err, outDiag);
        return Result<void>::Failure(err);
    }
    reload::ReloadDiagnostic diag{};
    const Result<void> res = m_impl->session.CommitPrepared(nextTick, &diag);
    if (res.IsErr()) {
        CopyDiag(diag, outDiag);
    } else {
        m_impl->bindGeneration = NextNonZeroEpoch(m_impl->bindGeneration);
    }
    return res;
}

void ScriptReflectHost::CancelPrepared() noexcept {
    if (m_impl != nullptr) {
        m_impl->session.CancelPrepared();
    }
}

Result<void> ScriptReflectHost::HoldCallLease(ReloadDiagSnapshot& outDiag) noexcept {
    outDiag = ReloadDiagSnapshot{};
    if (m_impl == nullptr) {
        return Result<void>::Failure(Error{ErrorCode::InvalidState, StringView("E2E.Host"),
                                           StringView("host not initialized"), 0});
    }
    reload::ReloadDiagnostic diag{};
    const Result<void> res = m_impl->session.BeginCall(m_impl->hudActor, m_impl->heldLease, &diag);
    if (res.IsErr()) {
        CopyDiag(diag, outDiag);
    }
    return res;
}

void ScriptReflectHost::ReleaseCallLease() noexcept {
    if (m_impl != nullptr) {
        m_impl->heldLease.End();
    }
}

Result<void> ScriptReflectHost::BeginTick(ReloadDiagSnapshot& outDiag) noexcept {
    outDiag = ReloadDiagSnapshot{};
    if (m_impl == nullptr) {
        return Result<void>::Failure(Error{ErrorCode::InvalidState, StringView("E2E.Host"),
                                           StringView("host not initialized"), 0});
    }
    reload::ReloadDiagnostic diag{};
    const Result<void> res = m_impl->session.BeginTick(&diag);
    if (res.IsErr()) {
        CopyDiag(diag, outDiag);
    }
    return res;
}

Result<void> ScriptReflectHost::EndTick(ReloadDiagSnapshot& outDiag) noexcept {
    outDiag = ReloadDiagSnapshot{};
    if (m_impl == nullptr) {
        return Result<void>::Failure(Error{ErrorCode::InvalidState, StringView("E2E.Host"),
                                           StringView("host not initialized"), 0});
    }
    reload::ReloadDiagnostic diag{};
    const Result<void> res = m_impl->session.EndTick(&diag);
    if (res.IsErr()) {
        CopyDiag(diag, outDiag);
    }
    return res;
}

Result<int32_t> ScriptReflectHost::TryRawCallHud(int32_t delta, ReloadDiagSnapshot& outDiag) noexcept {
    outDiag = ReloadDiagSnapshot{};
    if (m_impl == nullptr) {
        return Result<int32_t>::Failure(Error{ErrorCode::InvalidState, StringView("E2E.Host"),
                                              StringView("host not initialized"), 0});
    }
    reload::ReloadDiagnostic diag{};
    Result<int32_t> res = m_impl->session.Call(m_impl->hudActor, reload::kDaScriptClick, delta, &diag);
    if (res.IsErr()) {
        CopyDiag(diag, outDiag);
    }
    return res;
}

Result<uint32_t> ScriptReflectHost::TryRawDispatchHud(int32_t delta, ReloadDiagSnapshot& outDiag) noexcept {
    outDiag = ReloadDiagSnapshot{};
    if (m_impl == nullptr) {
        return Result<uint32_t>::Failure(Error{ErrorCode::InvalidState, StringView("E2E.Host"),
                                               StringView("host not initialized"), 0});
    }
    reload::ReloadDiagnostic diag{};
    Result<uint32_t> res = m_impl->session.DispatchCallback(kHudClickEventId, delta, &diag);
    if (res.IsErr()) {
        CopyDiag(diag, outDiag);
    }
    return res;
}

bool ScriptReflectHost::IsCallbackActive(uint64_t subscriptionId) const noexcept {
    return m_impl != nullptr && m_impl->session.IsCallbackActive(subscriptionId);
}

uint64_t ScriptReflectHost::ActiveSchemaAddressTag() const noexcept {
    if (m_impl == nullptr) {
        return 0u;
    }
    const reload::StateSchema* schema = m_impl->session.ActiveSchema(kHudProgramId);
    return reinterpret_cast<uintptr_t>(schema);
}

Result<UiBindHandle> ScriptReflectHost::AcquireUiBindHandle() const noexcept {
    if (m_impl == nullptr || m_hostEpoch == 0u) {
        return Result<UiBindHandle>::Failure(Error{ErrorCode::InvalidState, StringView("E2E.Host"),
                                                   StringView("host not initialized"), 0});
    }
    const uint64_t hudVer = m_impl->session.ProgramVersion(kHudProgramId);
    const uint64_t activeSub =
        m_impl->session.ActiveCallbackId(kHudClickEventId, m_impl->hudActor, reload::kDaScriptClick.method);
    if (hudVer == 0u || activeSub == 0u || !m_impl->session.IsCallbackActive(activeSub)) {
        return Result<UiBindHandle>::Failure(Error{ErrorCode::InvalidState, StringView("E2E.Host"),
                                                   StringView("active ui callback unavailable"), 0});
    }
    UiBindHandle handle{};
    handle.hostEpoch = m_hostEpoch;
    handle.bindGeneration = m_impl->bindGeneration;
    handle.hudVersion = hudVer;
    handle.subscriptionId = activeSub;
    return Result<UiBindHandle>::Success(handle);
}

bool ScriptReflectHost::IsUiBindHandleValid(UiBindHandle handle) const noexcept {
    if (!handle.IsValid() || m_impl == nullptr || m_hostEpoch == 0u) {
        return false;
    }
    if (handle.hostEpoch != m_hostEpoch || handle.bindGeneration != m_impl->bindGeneration) {
        return false;
    }
    if (m_impl->session.ProgramVersion(kHudProgramId) != handle.hudVersion) {
        return false;
    }
    const uint64_t activeSub =
        m_impl->session.ActiveCallbackId(kHudClickEventId, m_impl->hudActor, reload::kDaScriptClick.method);
    return activeSub != 0u && activeSub == handle.subscriptionId &&
           m_impl->session.IsCallbackActive(handle.subscriptionId);
}

Result<void> ScriptReflectHost::ValidateUiBindHandle(UiBindHandle handle,
                                                     ReloadDiagSnapshot& outDiag) const noexcept {
    outDiag = ReloadDiagSnapshot{};
    if (!handle.IsValid()) {
        const Error err{ErrorCode::InvalidArgument, StringView("E2E.Host"), StringView("invalid ui bind handle"), 0};
        CopyErrorToDiag(err, outDiag);
        return Result<void>::Failure(err);
    }
    if (m_impl == nullptr || m_hostEpoch == 0u) {
        const Error err{ErrorCode::StaleLease, StringView("E2E.Host"),
                        StringView("ui bind handle expired after host shutdown"), 0};
        CopyErrorToDiag(err, outDiag);
        return Result<void>::Failure(err);
    }
    if (!IsUiBindHandleValid(handle)) {
        const Error err{ErrorCode::StaleLease, StringView("E2E.Host"),
                        StringView("stale ui bind handle rejected"), 0};
        CopyErrorToDiag(err, outDiag);
        return Result<void>::Failure(err);
    }
    return Result<void>::Success();
}

void ScriptReflectHost::RevokeUiBindings() noexcept {
    if (m_impl != nullptr) {
        m_impl->bindGeneration = NextNonZeroEpoch(m_impl->bindGeneration);
    }
}

Result<HudScriptSnapshot> ScriptReflectHost::ReadHudStateWithBind(UiBindHandle handle,
                                                                  ReloadDiagSnapshot& outDiag) const noexcept {
    if (const Result<void> valid = ValidateUiBindHandle(handle, outDiag); valid.IsErr()) {
        return Result<HudScriptSnapshot>::Failure(valid.GetError());
    }
    Result<HudScriptSnapshot> snap = ReadHudState();
    if (snap.IsErr()) {
        CopyErrorToDiag(snap.GetError(), outDiag);
    }
    return snap;
}

Result<int64_t> ScriptReflectHost::DispatchActionWithBind(UiBindHandle handle, int64_t rawActionMode, int64_t delta,
                                                          bool usePtrCall, ReloadDiagSnapshot& outDiag) noexcept {
    if (const Result<void> valid = ValidateUiBindHandle(handle, outDiag); valid.IsErr()) {
        return Result<int64_t>::Failure(valid.GetError());
    }
    return DispatchActionViaReflection(rawActionMode, delta, usePtrCall, outDiag);
}

} // namespace nova::e2e_script_ui
