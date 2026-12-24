#include "qa_reload_bridge.hpp"

#include "reflection.hpp"
#include "reload.hpp"

#include <new>
#include <utility>

namespace nova::qa {

namespace {

using namespace nova::reload;

constexpr MethodSignature kHitMethod{1u, VariantType::Int64, VariantType::Int64};
constexpr uint64_t kFieldScore = 7u;
constexpr uint64_t kFieldSignal = 8u;
constexpr uint64_t kFieldCombo = 9u;
constexpr uint64_t kFieldLegacy = 10u;

class QaReloadProgram final : public IReloadProgram {
public:
    QaReloadProgram(ProgramId id, StateSchema&& schema, int32_t deltaPerHit, bool failBind) noexcept
        : m_id(id), m_schema(std::move(schema)), m_deltaPerHit(deltaPerHit), m_failBind(failBind) {}

    ProgramId Id() const noexcept override { return m_id; }
    const StateSchema& Schema() const noexcept override { return m_schema; }
    bool SupportsMethod(const MethodSignature& sig) const noexcept override { return sig == kHitMethod; }

    Result<void> Bind(ReloadDiagnostic& diag) noexcept override {
        if (m_failBind) {
            SetDiagnostic(diag, ErrorCode::InvalidHandle, ReloadPhase::Binding,
                          "hud score binding failed in candidate", m_id, 20u, kFieldScore, "res://patch/hud.rml", 1u);
            return diag.error;
        }
        return {};
    }

    Result<int32_t> Invoke(StateInstance& state, const MethodSignature& sig, int32_t argument,
                           ReloadDiagnostic& diag) noexcept override {
        if (!(sig == kHitMethod)) {
            SetDiagnostic(diag, ErrorCode::InvalidArgument, ReloadPhase::Call, "unknown method", m_id);
            return diag.error;
        }
        const Variant* cur = state.Find(kFieldScore);
        int64_t currentVal = 0;
        if (cur == nullptr || cur->Type() != VariantType::Int64 || !cur->TryGetInt64(currentVal)) {
            SetDiagnostic(diag, ErrorCode::InvalidState, ReloadPhase::Call, "missing score field", m_id, 0u,
                          kFieldScore);
            return diag.error;
        }
        const int64_t next = currentVal + static_cast<int64_t>(argument) * static_cast<int64_t>(m_deltaPerHit);
        if (!state.Set(kFieldScore, Variant::FromInt64(next), &diag)) {
            return diag.error;
        }
        return static_cast<int32_t>(next);
    }

private:
    ProgramId m_id = 0u;
    StateSchema m_schema;
    int32_t m_deltaPerHit = 10;
    bool m_failBind = false;
};

struct ProgramDeleterCtx {
    AllocatorContext alloc;
};

struct QaFactoryCtx {
    AllocatorContext alloc;
    const ClassDB* dbV1 = nullptr;
    const ClassDB* dbV2 = nullptr;
    bool useV2 = false;
    int32_t deltaPerHit = 10;
    bool failHudBind = false;
};

void DeleteQaProgram(IReloadProgram* ptr, void* rawCtx) noexcept {
    if (ptr == nullptr) {
        return;
    }
    auto* ctx = static_cast<AllocatorContext*>(rawCtx);
    ptr->~IReloadProgram();
    if (ctx != nullptr && ctx->IsValid()) {
        (void)ctx->deallocate(ctx->state, ptr, sizeof(QaReloadProgram), alignof(QaReloadProgram));
    }
}

Result<Unique<IReloadProgram>> PrepareQaProgram(void* rawCtx, ProgramId program, uint64_t,
                                                ReloadDiagnostic& diag) noexcept {
    auto* ctx = static_cast<QaFactoryCtx*>(rawCtx);
    if (ctx == nullptr || !ctx->alloc.IsValid()) {
        SetDiagnostic(diag, ErrorCode::InvalidArgument, ReloadPhase::Prepare, "invalid allocator", program);
        return diag.error;
    }
    const ClassDB& db = ctx->useV2 ? *ctx->dbV2 : *ctx->dbV1;
    const TypeGUID typeGuid = (program == 100u) ? 1001u : 1002u;
    auto schema = BuildStateSchemaFromType(ctx->alloc, db, typeGuid, &diag);
    if (!schema) {
        return schema.GetError();
    }
    void* mem = ctx->alloc.AllocateRaw(sizeof(QaReloadProgram), alignof(QaReloadProgram));
    if (mem == nullptr) {
        SetDiagnostic(diag, ErrorCode::OutOfMemory, ReloadPhase::Prepare, "out of memory", program);
        return diag.error;
    }
    const bool failBind = (program == 200u) && ctx->failHudBind;
    QaReloadProgram* obj = new (mem) QaReloadProgram(program, std::move(schema.Value()), ctx->deltaPerHit, failBind);
    Unique<IReloadProgram> owned(obj, &DeleteQaProgram, &ctx->alloc);
    return Result<Unique<IReloadProgram>>::Success(std::move(owned));
}

bool AddProp(ClassDB& db, TypeInfo& info, uint64_t stableId, const char* name, VariantType type,
             const Variant& defVal, PropertyFlags flags) noexcept {
    auto interned = db.InternName(StringView(name));
    if (!interned) {
        return false;
    }
    PropertyInfo p;
    p.stableFieldId = stableId;
    p.name = interned.Value();
    p.variantType = type;
    p.flags = flags;
    p.defaultValue = defVal;
    return info.properties.Reserve(info.properties.Size() + 1u) && info.properties.TryPushBack(p);
}

bool RegisterSchemas(ClassDB& dbV1, ClassDB& dbV2) noexcept {
    const PropertyFlags saveObs = PropertyFlags::Readable | PropertyFlags::Writable | PropertyFlags::Save |
                                  PropertyFlags::Observe;
    const PropertyFlags saveOnly = PropertyFlags::Readable | PropertyFlags::Writable | PropertyFlags::Save;

    auto regHud = [&](ClassDB& db, uint32_t schemaVer) -> bool {
        TypeInfo hud;
        hud.typeGuid = 1002u;
        auto nm = db.InternName("HudBinder");
        if (!nm) {
            return false;
        }
        hud.name = nm.Value();
        hud.schemaVersion = schemaVer;
        hud.size = 16u;
        hud.alignment = 8u;
        hud.properties = Array<PropertyInfo>(db.Allocator());
        return AddProp(db, hud, kFieldSignal, "hud_rev", VariantType::Int64, Variant::FromInt64(1), saveOnly) &&
               db.RegisterType(hud).IsOk();
    };

    TypeInfo p1;
    p1.typeGuid = 1001u;
    auto n1 = dbV1.InternName("PlayerRuleV1");
    if (!n1) {
        return false;
    }
    p1.name = n1.Value();
    p1.schemaVersion = 1u;
    p1.size = 32u;
    p1.alignment = 8u;
    p1.properties = Array<PropertyInfo>(dbV1.Allocator());
    if (!AddProp(dbV1, p1, kFieldScore, "score", VariantType::Int64, Variant::FromInt64(0), saveObs) ||
        !AddProp(dbV1, p1, kFieldSignal, "signal_count", VariantType::Int64, Variant::FromInt64(0), saveOnly) ||
        !AddProp(dbV1, p1, kFieldLegacy, "legacy_bonus", VariantType::Int64, Variant::FromInt64(5), saveOnly) ||
        !dbV1.RegisterType(p1).IsOk() || !regHud(dbV1, 1u)) {
        return false;
    }

    TypeInfo p2;
    p2.typeGuid = 1001u;
    auto n2 = dbV2.InternName("PlayerRuleV2");
    if (!n2) {
        return false;
    }
    p2.name = n2.Value();
    p2.schemaVersion = 2u;
    p2.size = 32u;
    p2.alignment = 8u;
    p2.properties = Array<PropertyInfo>(dbV2.Allocator());
    p2.tombstoneFieldIds = Array<uint64_t>(dbV2.Allocator());
    if (!p2.tombstoneFieldIds.Reserve(1) || !p2.tombstoneFieldIds.TryPushBack(kFieldLegacy)) {
        return false;
    }
    // Declare combo BEFORE score to verify stableFieldId matching rather than field order.
    if (!AddProp(dbV2, p2, kFieldCombo, "combo", VariantType::Int64, Variant::FromInt64(1), saveOnly) ||
        !AddProp(dbV2, p2, kFieldScore, "score", VariantType::Int64, Variant::FromInt64(0), saveObs) ||
        !AddProp(dbV2, p2, kFieldSignal, "signal_count", VariantType::Int64, Variant::FromInt64(0), saveOnly) ||
        !dbV2.RegisterType(p2).IsOk() || !regHud(dbV2, 2u)) {
        return false;
    }
    return true;
}

} // namespace

bool RunReloadPurityCheck(AllocatorContext alloc) noexcept {
    if (!alloc.IsValid()) {
        return false;
    }
    ReloadSession session(alloc);
    return session.AtTickBoundary();
}

QaReloadResult RunReloadQa02Flow(AllocatorContext alloc) noexcept {
    QaReloadResult out{};
    if (!alloc.IsValid()) {
        return out;
    }
    ClassDB dbV1(alloc);
    ClassDB dbV2(alloc);
    if (!RegisterSchemas(dbV1, dbV2)) {
        return out;
    }

    DependencyGraph graph(alloc);
    const ModuleId hudImports[] = {10u};
    const StringView gameProvides[] = {"hit_rule"};
    const StringView hudRequires[] = {"hit_rule"};
    if (!graph.AddModule(10u, 100u, "scripts/game.das", {}, {gameProvides, 1u}, {}).IsOk() ||
        !graph.AddModule(20u, 200u, "ui/hud.rml", {hudImports, 1u}, {}, {hudRequires, 1u}).IsOk() ||
        !graph.Validate().IsOk()) {
        return out;
    }

    ReloadSession session(alloc);
    QaFactoryCtx fctx{alloc, &dbV1, &dbV2, false, 10, false};
    ReloadDiagnostic diag{};

    auto p100v1 = PrepareQaProgram(&fctx, 100u, 1u, diag);
    auto p200v1 = PrepareQaProgram(&fctx, 200u, 1u, diag);
    if (!p100v1 || !p200v1 || !session.RegisterProgram(std::move(p100v1.Value()), &diag).IsOk() ||
        !session.RegisterProgram(std::move(p200v1.Value()), &diag).IsOk()) {
        return out;
    }

    auto instRes = session.CreateInstance(100u, &diag);
    if (!instRes) {
        return out;
    }
    const InstanceHandle player = instRes.Value();

    // Hit 1 under v1 (+10) -> score == 10.
    auto hit1 = session.Call(player, kHitMethod, 1, &diag);
    if (!hit1 || hit1.Value() != 10) {
        return out;
    }
    out.scoreBeforeReload = hit1.Value();

    // Good reload: v1 (+10) -> v2 (+20 + combo=1), preserving score=10.
    const ModuleId changed[] = {10u};
    fctx.useV2 = true;
    fctx.deltaPerHit = 20;
    fctx.failHudBind = false;
    const ProgramFactory factory{&fctx, &PrepareQaProgram};
    if (!session.PrepareFromClosure(graph, {changed, 1u}, factory, &diag).IsOk() ||
        !session.CommitPrepared(session.CurrentTick() + 1u, &diag).IsOk()) {
        return out;
    }

    const MigrationStats mig = session.LastMigrationStats();
    out.preservedFields = mig.preservedFields;
    out.addedFields = mig.addedFields;

    const StateInstance* st = session.InstanceState(player);
    int64_t scoreMigrated = -1;
    int64_t comboMigrated = -1;
    if (st == nullptr || st->Find(kFieldScore) == nullptr || !st->Find(kFieldScore)->TryGetInt64(scoreMigrated) ||
        st->Find(kFieldCombo) == nullptr || !st->Find(kFieldCombo)->TryGetInt64(comboMigrated)) {
        return out;
    }
    out.scoreAfterMigrate = scoreMigrated;
    out.comboDefault = comboMigrated;

    // Hit 2 under v2 (+20) -> score == 30.
    auto hit2 = session.Call(player, kHitMethod, 1, &diag);
    if (!hit2 || hit2.Value() != 30) {
        return out;
    }
    out.scoreAfterGoodHit = hit2.Value();

    // Bad reload: program 200 fails Bind -> entire batch rolls back, version stays 2.
    fctx.failHudBind = true;
    out.badBatchRolledBack = session.PrepareFromClosure(graph, {changed, 1u}, factory, &diag).IsErr();
    out.versionAfterBad = session.ProgramVersion(100u);

    // Hit 3 after failed reload: live session still interactive & playable (30 -> 50).
    auto hit3 = session.Call(player, kHitMethod, 1, &diag);
    if (!hit3 || hit3.Value() != 50) {
        return out;
    }
    out.scoreAfterPostRollbackHit = hit3.Value();

    out.ok = (out.scoreBeforeReload == 10 && out.scoreAfterMigrate == 10 && out.comboDefault == 1 &&
              out.scoreAfterGoodHit == 30 && out.preservedFields >= 1u && out.addedFields == 1u &&
              out.badBatchRolledBack && out.versionAfterBad == 2u && out.scoreAfterPostRollbackHit == 50);
    return out;
}

} // namespace nova::qa
