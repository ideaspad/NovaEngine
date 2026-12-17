#include "e2e_script_host.hpp"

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
};

Result<Variant> ReadStateFieldVariant(const void* instance, uint64_t fieldId, VariantType expectedType) noexcept {
    const auto* binding = static_cast<const HudDispatchBinding*>(instance);
    if (binding == nullptr || binding->session == nullptr) {
        return Result<Variant>::Failure(Error{ErrorCode::InvalidState, StringView("E2E.Reflect"),
                                              StringView("null binding"), 0});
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
    if (binding == nullptr || binding->session == nullptr || binding->diag == nullptr) {
        return Result<Variant>::Failure(Error{ErrorCode::InvalidState, StringView("E2E.Reflect"),
                                              StringView("invalid dispatch binding"), 0});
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
    int32_t scriptArg = static_cast<int32_t>(deltaRaw);
    if (modeRaw == static_cast<int64_t>(HudActionMode::Boost)) {
        scriptArg *= 2;
    } else if (modeRaw == static_cast<int64_t>(HudActionMode::PanicProbe) && scriptArg >= 0) {
        scriptArg = -1;
    }
    const Result<uint32_t> delivered =
        binding->session->DispatchCallback(kHudClickEventId, scriptArg, binding->diag);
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
    if (binding == nullptr || binding->session == nullptr || binding->diag == nullptr || rawArgs == nullptr ||
        rawRet == nullptr) {
        return;
    }
    const int64_t modeRaw = *static_cast<const int64_t*>(rawArgs[0]);
    const int64_t deltaRaw = *static_cast<const int64_t*>(rawArgs[1]);
    int32_t scriptArg = static_cast<int32_t>(deltaRaw);
    if (modeRaw == static_cast<int64_t>(HudActionMode::Boost)) {
        scriptArg *= 2;
    }
    const Result<uint32_t> delivered =
        binding->session->DispatchCallback(kHudClickEventId, scriptArg, binding->diag);
    int64_t score = -1;
    if (delivered.IsOk() && delivered.Value() == 1u) {
        const reload::StateInstance* state = binding->session->InstanceState(binding->hudActor);
        const Variant* scoreField = state != nullptr ? state->Find(kFieldScore) : nullptr;
        if (scoreField != nullptr && scoreField->TryGetInt64(score)) {
            if (binding->signalEmitCount != nullptr) {
                ++(*binding->signalEmitCount);
            }
        }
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

    explicit ScriptReflectHostImpl(AllocatorContext alloc) noexcept
        : allocator(alloc), classDb(alloc), session(alloc), graph(alloc) {}
};

ScriptReflectHost::~ScriptReflectHost() { Shutdown(); }

void ScriptReflectHost::Shutdown() noexcept {
    if (m_impl != nullptr) {
        m_impl->heldLease.End();
        m_impl->~ScriptReflectHostImpl();
        m_allocator.DeallocateRaw(m_impl, sizeof(ScriptReflectHostImpl), alignof(ScriptReflectHostImpl));
        m_impl = nullptr;
    }
    m_allocator = AllocatorContext{};
}

Result<void> ScriptReflectHost::Initialize(AllocatorContext allocator, StringView v1Path, StringView v1Source,
                                           ReloadDiagSnapshot& outDiag) noexcept {
    Shutdown();
    outDiag = ReloadDiagSnapshot{};
    if (!allocator.IsValid()) {
        return Result<void>::Failure(Error{ErrorCode::InvalidArgument, StringView("E2E.Host"),
                                           StringView("invalid allocator"), 0});
    }
    void* mem = allocator.AllocateRaw(sizeof(ScriptReflectHostImpl), alignof(ScriptReflectHostImpl));
    if (mem == nullptr) {
        return Result<void>::Failure(Error{ErrorCode::OutOfMemory, StringView("E2E.Host"),
                                           StringView("failed to allocate host impl"), 0});
    }
    m_allocator = allocator;
    m_impl = ::new (mem) ScriptReflectHostImpl(allocator);

    // 1. Register EnumInfo HudActionMode in ClassDB.
    {
        EnumInfo actionEnum{};
        actionEnum.enumGuid = kHudActionModeEnumGuid;
        Result<StringName> enumName = m_impl->classDb.InternName(StringView("HudActionMode"));
        if (enumName.IsErr()) {
            CopyErrorToDiag(enumName.GetError(), outDiag);
            Shutdown();
            return Result<void>::Failure(enumName.GetError());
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
            Result<StringName> vn = m_impl->classDb.InternName(StringView(kEnumVals[i].label));
            if (vn.IsErr() || !actionEnum.values.Reserve(actionEnum.values.Size() + 1u) ||
                !actionEnum.values.TryPushBack(EnumValueInfo{vn.Value(), kEnumVals[i].val})) {
                Shutdown();
                return Result<void>::Failure(Error{ErrorCode::OutOfMemory, StringView("E2E.Reflect"),
                                                   StringView("enum value push failed"), 0});
            }
        }
        const Result<void> regEnum = m_impl->classDb.RegisterEnum(actionEnum);
        if (regEnum.IsErr()) {
            CopyErrorToDiag(regEnum.GetError(), outDiag);
            Shutdown();
            return regEnum;
        }
    }

    // 2. Register TypeInfo HudController (properties matching .das stableFieldIds, method + enum param, signal).
    {
        TypeInfo hudType{};
        hudType.typeGuid = kHudControllerTypeGuid;
        hudType.schemaVersion = 1u;
        Result<StringName> tn = m_impl->classDb.InternName(StringView("HudController"));
        if (tn.IsErr()) {
            CopyErrorToDiag(tn.GetError(), outDiag);
            Shutdown();
            return Result<void>::Failure(tn.GetError());
        }
        hudType.name = tn.Value();
        hudType.size = 64u;
        hudType.alignment = 8u;
        hudType.isTriviallyRelocatable = true;
        hudType.properties = Array<PropertyInfo>(allocator);
        hudType.methods = Array<MethodInfo>(allocator);
        hudType.signals = Array<SignalInfo>(allocator);

        if (PushProperty(allocator, m_impl->classDb, hudType.properties, kFieldScore, "score", VariantType::Int64,
                         Variant::FromInt64(0), &GetScoreProp)
                .IsErr() ||
            PushProperty(allocator, m_impl->classDb, hudType.properties, kFieldHp, "hp", VariantType::Int64,
                         Variant::FromInt64(100), &GetHpProp)
                .IsErr() ||
            PushProperty(allocator, m_impl->classDb, hudType.properties, kFieldAlive, "alive", VariantType::Bool,
                         Variant::FromBool(true), &GetAliveProp)
                .IsErr() ||
            PushProperty(allocator, m_impl->classDb, hudType.properties, kFieldBonus, "bonus", VariantType::Int64,
                         Variant::FromInt64(5), &GetBonusProp)
                .IsErr() ||
            PushProperty(allocator, m_impl->classDb, hudType.properties, kFieldCombo, "combo", VariantType::Int64,
                         Variant::FromInt64(2), &GetComboProp)
                .IsErr() ||
            PushProperty(allocator, m_impl->classDb, hudType.properties, kFieldShield, "shield", VariantType::Bool,
                         Variant::FromBool(true), &GetShieldProp)
                .IsErr()) {
            Shutdown();
            return Result<void>::Failure(Error{ErrorCode::OutOfMemory, StringView("E2E.Reflect"),
                                               StringView("failed to populate HudController properties"), 0});
        }

        MethodInfo dispatchMethod{};
        Result<StringName> mn = m_impl->classDb.InternName(StringView("DispatchHudClick"));
        Result<StringName> p0n = m_impl->classDb.InternName(StringView("actionMode"));
        Result<StringName> p1n = m_impl->classDb.InternName(StringView("delta"));
        if (mn.IsErr() || p0n.IsErr() || p1n.IsErr()) {
            Shutdown();
            return Result<void>::Failure(Error{ErrorCode::OutOfMemory, StringView("E2E.Reflect"),
                                               StringView("intern method names failed"), 0});
        }
        m_impl->dispatchMethodName = mn.Value();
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
            Shutdown();
            return Result<void>::Failure(Error{ErrorCode::OutOfMemory, StringView("E2E.Reflect"),
                                               StringView("method registration failed"), 0});
        }

        SignalInfo sig{};
        Result<StringName> sn = m_impl->classDb.InternName(StringView("OnHudUpdated"));
        Result<StringName> sp0 = m_impl->classDb.InternName(StringView("score"));
        Result<StringName> sp1 = m_impl->classDb.InternName(StringView("hp"));
        if (sn.IsErr() || sp0.IsErr() || sp1.IsErr()) {
            Shutdown();
            return Result<void>::Failure(Error{ErrorCode::OutOfMemory, StringView("E2E.Reflect"),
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
            Shutdown();
            return Result<void>::Failure(Error{ErrorCode::OutOfMemory, StringView("E2E.Reflect"),
                                               StringView("signal push failed"), 0});
        }

        Result<TypeID> regType = m_impl->classDb.RegisterType(hudType);
        if (regType.IsErr()) {
            CopyErrorToDiag(regType.GetError(), outDiag);
            Shutdown();
            return Result<void>::Failure(regType.GetError());
        }
        m_impl->hudTypeId = regType.Value();
        const Result<void> frozen = m_impl->classDb.Freeze();
        if (frozen.IsErr()) {
            CopyErrorToDiag(frozen.GetError(), outDiag);
            Shutdown();
            return frozen;
        }
        const VariantType argTypes[] = {VariantType::Int64, VariantType::Int64};
        Result<MethodID> mid = m_impl->classDb.ResolveMethod(
            m_impl->hudTypeId, m_impl->dispatchMethodName, Span<const VariantType>(argTypes, 2u));
        if (mid.IsErr()) {
            CopyErrorToDiag(mid.GetError(), outDiag);
            Shutdown();
            return Result<void>::Failure(mid.GetError());
        }
        m_impl->dispatchMethodId = mid.Value();

        Result<String> schemaJson = m_impl->classDb.ExportApiSchemaJson();
        if (schemaJson.IsErr()) {
            CopyErrorToDiag(schemaJson.GetError(), outDiag);
            Shutdown();
            return Result<void>::Failure(schemaJson.GetError());
        }
        const StringView sv = schemaJson.Value().View();
        m_impl->schemaBytes = static_cast<uint32_t>(sv.Size());
        m_impl->schemaHash = Fnv1a64Bytes(sv.Data(), sv.Size());
    }

    // 3. Register real daScript v1 programs in ReloadSession & build DependencyGraph.
    reload::ReloadDiagnostic diag{};
    const reload::DaScriptSource initial[] = {
        {kHudProgramId, kHudControllerTypeGuid, v1Path, v1Source},
        {kPeerProgramId, kHudControllerTypeGuid + 1ull, v1Path, v1Source},
    };
    reload::DaScriptReloadFactory factory(allocator, m_impl->session, Span<const reload::DaScriptSource>(initial, 2u));
    if (const Result<void> r = factory.Register(kHudProgramId, diag); r.IsErr()) {
        CopyDiag(diag, outDiag);
        Shutdown();
        return r;
    }
    if (const Result<void> r = factory.Register(kPeerProgramId, diag); r.IsErr()) {
        CopyDiag(diag, outDiag);
        Shutdown();
        return r;
    }

    Result<reload::InstanceHandle> hudInst = m_impl->session.CreateInstance(kHudProgramId, &diag);
    if (hudInst.IsErr()) {
        CopyDiag(diag, outDiag);
        Shutdown();
        return Result<void>::Failure(hudInst.GetError());
    }
    Result<reload::InstanceHandle> peerInst = m_impl->session.CreateInstance(kPeerProgramId, &diag);
    if (peerInst.IsErr()) {
        CopyDiag(diag, outDiag);
        Shutdown();
        return Result<void>::Failure(peerInst.GetError());
    }
    m_impl->hudActor = hudInst.Value();
    m_impl->peerActor = peerInst.Value();

    Result<uint64_t> sub =
        m_impl->session.ConnectCallback(kHudClickEventId, m_impl->hudActor, reload::kDaScriptClick, &diag);
    if (sub.IsErr()) {
        CopyDiag(diag, outDiag);
        Shutdown();
        return Result<void>::Failure(sub.GetError());
    }

    if (const Result<void> g1 =
            m_impl->graph.AddModule(kRootModuleId, kHudProgramId, StringView("res://hud.das"), {}, {}, {}, &diag);
        g1.IsErr()) {
        CopyDiag(diag, outDiag);
        Shutdown();
        return g1;
    }
    const reload::ModuleId depRoot = kRootModuleId;
    if (const Result<void> g2 = m_impl->graph.AddModule(kPeerModuleId, kPeerProgramId, StringView("res://peer.das"),
                                                        Span<const reload::ModuleId>(&depRoot, 1u), {}, {}, &diag);
        g2.IsErr()) {
        CopyDiag(diag, outDiag);
        Shutdown();
        return g2;
    }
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
        return Result<int64_t>::Failure(Error{ErrorCode::InvalidState, StringView("E2E.Host"),
                                              StringView("host not initialized"), 0});
    }
    reload::ReloadDiagnostic diag{};
    HudDispatchBinding binding{&m_impl->session, m_impl->hudActor, &diag, &m_impl->signalEmitCount};

    if (usePtrCall) {
        const MethodInfo* method = m_impl->classDb.FindMethod(m_impl->hudTypeId, m_impl->dispatchMethodId);
        if (method == nullptr) {
            return Result<int64_t>::Failure(Error{ErrorCode::NotFound, StringView("E2E.Reflect"),
                                                  StringView("missing dispatch method"), 0});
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
        return Result<int64_t>::Failure(Error{ErrorCode::IncompatibleContent, StringView("E2E.Reflect"),
                                              StringView("non-int64 return"), 0});
    }
    return Result<int64_t>::Success(score);
}

Result<int32_t> ScriptReflectHost::CallPeerDirect(int32_t delta, ReloadDiagSnapshot& outDiag) noexcept {
    outDiag = ReloadDiagSnapshot{};
    if (m_impl == nullptr) {
        return Result<int32_t>::Failure(Error{ErrorCode::InvalidState, StringView("E2E.Host"),
                                              StringView("host not initialized"), 0});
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
        return Result<void>::Failure(Error{ErrorCode::InvalidState, StringView("E2E.Host"),
                                           StringView("host not initialized"), 0});
    }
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
        CopyDiag(diag, outDiag);
    }
    return res;
}

Result<void> ScriptReflectHost::CommitPrepared(uint64_t nextTick, ReloadDiagSnapshot& outDiag) noexcept {
    outDiag = ReloadDiagSnapshot{};
    if (m_impl == nullptr) {
        return Result<void>::Failure(Error{ErrorCode::InvalidState, StringView("E2E.Host"),
                                           StringView("host not initialized"), 0});
    }
    reload::ReloadDiagnostic diag{};
    const Result<void> res = m_impl->session.CommitPrepared(nextTick, &diag);
    if (res.IsErr()) {
        CopyDiag(diag, outDiag);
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

} // namespace nova::e2e_script_ui
