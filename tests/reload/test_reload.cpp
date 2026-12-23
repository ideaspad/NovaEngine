#include "reload.hpp"
#include "reflection.hpp"

#include <stdio.h>
#include <string.h>

using namespace nova;
using namespace nova::reload;

namespace {

struct TestContext {
    uint32_t checks = 0;
    uint32_t failures = 0;

    bool Check(bool condition, const char* expression, int line) noexcept {
        ++checks;
        if (!condition) {
            ++failures;
            printf("FAIL line=%d %s\n", line, expression);
        }
        return condition;
    }
};
#define CHECK(condition) ctx.Check(static_cast<bool>(condition), #condition, __LINE__)

constexpr MethodSignature kClickSignature{1, VariantType::Int64, VariantType::Int64};
constexpr MethodSignature kSignalSignature{2, VariantType::Int64, VariantType::Int64};
constexpr uint64_t kScoreField = 7;
constexpr uint64_t kSignalField = 8;
constexpr uint64_t kComboField = 9;
constexpr uint64_t kLegacyField = 10;

bool ContainsText(const char* haystack, const char* needle) noexcept {
    return haystack != nullptr && needle != nullptr && strstr(haystack, needle) != nullptr;
}

StringName InternName(ClassDB& db, const char* name) noexcept {
    auto result = db.InternName(StringView(name));
    if (!result) {
        return StringName();
    }
    return result.Value();
}

bool AddProperty(ClassDB& db, TypeInfo& info, uint64_t stableFieldId, const char* name, VariantType type,
                 const Variant& defaultValue, PropertyFlags flags, TypeGUID exactTypeGuid = kInvalidTypeGuid) noexcept {
    PropertyInfo property;
    property.stableFieldId = stableFieldId;
    property.name = InternName(db, name);
    property.variantType = type;
    property.exactTypeGuid = exactTypeGuid;
    property.flags = flags;
    property.defaultValue = defaultValue;
    if (!property.name.IsValid()) {
        return false;
    }
    return info.properties.Reserve(info.properties.Size() + 1) && info.properties.TryPushBack(property);
}

bool RegisterSchemaV1(ClassDB& db, TypeGUID typeGuid = 1001, const char* name = "PlayerV1") noexcept {
    TypeInfo info;
    info.typeGuid = typeGuid;
    info.name = InternName(db, name);
    info.schemaVersion = 1;
    info.size = 32;
    info.alignment = 8;
    info.properties = Array<PropertyInfo>(db.Allocator());
    const PropertyFlags saveObserve = PropertyFlags::Readable | PropertyFlags::Writable | PropertyFlags::Save |
                                      PropertyFlags::Observe;
    const PropertyFlags saveOnly = PropertyFlags::Readable | PropertyFlags::Writable | PropertyFlags::Save;
    if (!info.name.IsValid() ||
        !AddProperty(db, info, kScoreField, "score", VariantType::Int64, Variant::FromInt64(0), saveObserve) ||
        !AddProperty(db, info, kSignalField, "signal_count", VariantType::Int64, Variant::FromInt64(0), saveOnly) ||
        !AddProperty(db, info, kLegacyField, "legacy_bonus", VariantType::Int64, Variant::FromInt64(5), saveOnly)) {
        return false;
    }
    return db.RegisterType(info).IsOk();
}

bool RegisterSchemaV2(ClassDB& db, TypeGUID typeGuid = 1001, const char* name = "PlayerV2") noexcept {
    TypeInfo info;
    info.typeGuid = typeGuid;
    info.name = InternName(db, name);
    info.schemaVersion = 2;
    info.size = 32;
    info.alignment = 8;
    info.properties = Array<PropertyInfo>(db.Allocator());
    const PropertyFlags saveObserve = PropertyFlags::Readable | PropertyFlags::Writable | PropertyFlags::Save |
                                      PropertyFlags::Observe;
    const PropertyFlags saveOnly = PropertyFlags::Readable | PropertyFlags::Writable | PropertyFlags::Save;
    // New field combo is declared BEFORE score to prove migration matches by
    // stableFieldId instead of field index or byte offset.
    info.tombstoneFieldIds = Array<uint64_t>(db.Allocator());
    if (!info.tombstoneFieldIds.Reserve(1) || !info.tombstoneFieldIds.TryPushBack(kLegacyField)) {
        return false;
    }
    if (!info.name.IsValid() ||
        !AddProperty(db, info, kComboField, "combo", VariantType::Int64, Variant::FromInt64(1), saveOnly) ||
        !AddProperty(db, info, kScoreField, "score", VariantType::Int64, Variant::FromInt64(0), saveObserve) ||
        !AddProperty(db, info, kSignalField, "signal_count", VariantType::Int64, Variant::FromInt64(0), saveOnly)) {
        return false;
    }
    return db.RegisterType(info).IsOk();
}

bool RegisterBadStringSchema(ClassDB& db, TypeGUID typeGuid = 1001, const char* name = "PlayerBadString") noexcept {
    TypeInfo info;
    info.typeGuid = typeGuid;
    info.name = InternName(db, name);
    info.schemaVersion = 2;
    info.size = 40;
    info.alignment = 8;
    info.properties = Array<PropertyInfo>(db.Allocator());
    auto textDefault = Variant::TryFromString(db.Allocator(), StringView("oops"));
    if (!textDefault) {
        return false;
    }
    const PropertyFlags saveObserve = PropertyFlags::Readable | PropertyFlags::Writable | PropertyFlags::Save |
                                      PropertyFlags::Observe;
    const PropertyFlags saveOnly = PropertyFlags::Readable | PropertyFlags::Writable | PropertyFlags::Save;
    if (!info.name.IsValid() ||
        !AddProperty(db, info, kScoreField, "score", VariantType::String, textDefault.Value(), saveObserve) ||
        !AddProperty(db, info, kSignalField, "signal_count", VariantType::Int64, Variant::FromInt64(0), saveOnly)) {
        return false;
    }
    return db.RegisterType(info).IsOk();
}

bool RegisterExactMismatchSchema(ClassDB& db, TypeGUID typeGuid = 1001,
                                 const char* name = "PlayerExactMismatch") noexcept {
    TypeInfo info;
    info.typeGuid = typeGuid;
    info.name = InternName(db, name);
    info.schemaVersion = 2;
    info.size = 32;
    info.alignment = 8;
    info.properties = Array<PropertyInfo>(db.Allocator());
    const PropertyFlags saveObserve = PropertyFlags::Readable | PropertyFlags::Writable | PropertyFlags::Save |
                                      PropertyFlags::Observe;
    const PropertyFlags saveOnly = PropertyFlags::Readable | PropertyFlags::Writable | PropertyFlags::Save;
    if (!info.name.IsValid() ||
        !AddProperty(db, info, kScoreField, "score", VariantType::Int64, Variant::FromInt64(0), saveObserve, 9001) ||
        !AddProperty(db, info, kSignalField, "signal_count", VariantType::Int64, Variant::FromInt64(0), saveOnly)) {
        return false;
    }
    return db.RegisterType(info).IsOk();
}

bool BuildSchema(AllocatorContext allocator, const ClassDB& db, TypeGUID typeGuid, StateSchema& out) noexcept {
    ReloadDiagnostic diagnostic{};
    auto result = BuildStateSchemaFromType(allocator, db, typeGuid, &diagnostic);
    if (!result) {
        return false;
    }
    out = std::move(result.Value());
    return true;
}

bool FieldInt(const StateInstance* state, uint64_t fieldId, int64_t expected) noexcept {
    if (state == nullptr) {
        return false;
    }
    const Variant* value = state->Find(fieldId);
    int64_t integer = 0;
    return value != nullptr && value->TryGetInt64(integer) && integer == expected;
}

bool FieldAbsent(const StateInstance* state, uint64_t fieldId) noexcept {
    return state != nullptr && state->Find(fieldId) == nullptr;
}

bool ClosureModules(const ChangeClosure& closure, const ModuleId* expected, size_t count) noexcept {
    if (closure.modules.Size() != count) {
        return false;
    }
    for (size_t i = 0; i < count; ++i) {
        if (closure.modules.Data()[i] != expected[i]) {
            return false;
        }
    }
    return true;
}

bool ClosurePrograms(const ChangeClosure& closure, const ProgramId* expected, size_t count) noexcept {
    if (closure.programs.Size() != count) {
        return false;
    }
    for (size_t i = 0; i < count; ++i) {
        if (closure.programs.Data()[i] != expected[i]) {
            return false;
        }
    }
    return true;
}

struct RuleCounters {
    uint32_t bindCalls = 0;
    uint32_t invokeCalls = 0;
    uint32_t clickCalls = 0;
    uint32_t signalCalls = 0;
    uint32_t destroyed = 0;
};

class RuleProgram final : public IReloadProgram {
public:
    RuleProgram(ProgramId id, const StateSchema& schema, int64_t clickIncrement, bool failBind, bool supportSignal,
                RuleCounters* counters) noexcept
        : m_id(id), m_schema(&schema), m_clickIncrement(clickIncrement), m_failBind(failBind),
          m_supportSignal(supportSignal), m_counters(counters) {}
    ~RuleProgram() override {
        if (m_counters != nullptr) {
            ++m_counters->destroyed;
        }
    }

    ProgramId Id() const noexcept override { return m_id; }
    const StateSchema& Schema() const noexcept override { return *m_schema; }
    bool SupportsMethod(const MethodSignature& signature) const noexcept override {
        if (signature.argument != VariantType::Int64 || signature.result != VariantType::Int64) {
            return false;
        }
        if (signature.method == kClickSignature.method) {
            return true;
        }
        if (signature.method == kSignalSignature.method) {
            return m_supportSignal;
        }
        return false;
    }
    Result<void> Bind(ReloadDiagnostic& diagnostic) noexcept override {
        (void)diagnostic;
        if (m_counters != nullptr) {
            ++m_counters->bindCalls;
        }
        if (m_failBind) {
            return Result<void>::Failure(Error{ErrorCode::CompileFailed, StringView("RuleProgram"),
                                               StringView("injected binding failure on program"), 0});
        }
        return Result<void>::Success();
    }
    Result<int32_t> Invoke(StateInstance& state, const MethodSignature& signature, int32_t argument,
                           ReloadDiagnostic& diagnostic) noexcept override {
        if (m_counters != nullptr) {
            ++m_counters->invokeCalls;
        }
        if (!SupportsMethod(signature)) {
            return Result<int32_t>::Failure(Error{ErrorCode::IncompatibleContent, StringView("RuleProgram"),
                                                  StringView("unsupported method signature"), 0});
        }
        const uint64_t fieldId = signature.method == kClickSignature.method ? kScoreField : kSignalField;
        const Variant* current = state.Find(fieldId);
        int64_t value = 0;
        if (current == nullptr || current->Type() != VariantType::Int64 || !current->TryGetInt64(value)) {
            return Result<int32_t>::Failure(Error{ErrorCode::InvalidState, StringView("RuleProgram"),
                                                  StringView("missing integer score/signal field"), 0});
        }
        const int64_t delta = signature.method == kClickSignature.method ? m_clickIncrement
                                                                         : static_cast<int64_t>(argument);
        value += delta;
        if (value < INT32_MIN || value > INT32_MAX) {
            return Result<int32_t>::Failure(
                Error{ErrorCode::Overflow, StringView("RuleProgram"), StringView("state value overflow"), 0});
        }
        auto updated = state.Set(fieldId, Variant::FromInt64(value), &diagnostic);
        if (!updated) {
            return updated.GetError();
        }
        if (m_counters != nullptr) {
            if (signature.method == kClickSignature.method) {
                ++m_counters->clickCalls;
            } else {
                ++m_counters->signalCalls;
            }
        }
        return Result<int32_t>::Success(static_cast<int32_t>(value));
    }

private:
    ProgramId m_id = 0;
    const StateSchema* m_schema = nullptr;
    int64_t m_clickIncrement = 10;
    bool m_failBind = false;
    bool m_supportSignal = true;
    RuleCounters* m_counters = nullptr;
};

struct ProgramProfile {
    ProgramId program = 0;
    const StateSchema* schema = nullptr;
    int64_t increment = 10;
    bool failBind = false;
    bool failPrepare = false;
    bool supportSignal = true;
    RuleCounters* counters = nullptr;
};

struct FactoryState {
    AllocatorContext allocator{};
    FixedArray<ProgramProfile, 8> profiles{};
    uint32_t count = 0;
    uint32_t prepareCalls = 0;

    ProgramProfile* Find(ProgramId program) noexcept {
        for (uint32_t i = 0; i < count; ++i) {
            if (profiles[i].program == program) {
                return &profiles[i];
            }
        }
        return nullptr;
    }
    bool Set(ProgramId program, const StateSchema* schema, int64_t increment, bool failBind, bool failPrepare,
             bool supportSignal, RuleCounters* counters) noexcept {
        ProgramProfile* existing = Find(program);
        if (existing == nullptr) {
            if (count >= profiles.Size()) {
                return false;
            }
            existing = &profiles[count++];
        }
        existing->program = program;
        existing->schema = schema;
        existing->increment = increment;
        existing->failBind = failBind;
        existing->failPrepare = failPrepare;
        existing->supportSignal = supportSignal;
        existing->counters = counters;
        return true;
    }
};

Result<Unique<IReloadProgram>> PrepareFactoryProgram(void* context, ProgramId program, uint64_t candidateVersion,
                                                     ReloadDiagnostic& diagnostic) noexcept {
    (void)candidateVersion;
    auto* state = static_cast<FactoryState*>(context);
    if (state == nullptr) {
        return Result<Unique<IReloadProgram>>::Failure(
            Error{ErrorCode::InvalidState, StringView("Factory"), StringView("null factory context"), 0});
    }
    ++state->prepareCalls;
    ProgramProfile* profile = state->Find(program);
    if (profile == nullptr) {
        return Result<Unique<IReloadProgram>>::Failure(
            Error{ErrorCode::NotFound, StringView("Factory"), StringView("no program profile"), 0});
    }
    if (profile->failPrepare) {
        SetDiagnostic(diagnostic, ErrorCode::CompileFailed, ReloadPhase::Prepare,
                      StringView("injected program prepare failure"), program);
        return Result<Unique<IReloadProgram>>::Failure(diagnostic.error);
    }
    if (profile->schema == nullptr) {
        return Result<Unique<IReloadProgram>>::Failure(
            Error{ErrorCode::InvalidArgument, StringView("Factory"), StringView("profile schema missing"), 0});
    }
    auto* rawProgram = new RuleProgram(program, *profile->schema, profile->increment, profile->failBind,
                                       profile->supportSignal, profile->counters);
    Unique<IReloadProgram> programObject(rawProgram, [](IReloadProgram* pointer, void*) noexcept { delete pointer; },
                                         nullptr);
    if (!programObject) {
        return Result<Unique<IReloadProgram>>::Failure(
            Error{ErrorCode::OutOfMemory, StringView("Factory"), StringView("program allocation"), 0});
    }
    return Result<Unique<IReloadProgram>>::Success(std::move(programObject));
}

ProgramFactory MakeFactory(FactoryState& state) noexcept {
    ProgramFactory factory{};
    factory.context = &state;
    factory.prepare = &PrepareFactoryProgram;
    return factory;
}

bool RegisterInitialProgram(ReloadSession& session, AllocatorContext allocator, ProgramId programId,
                            const StateSchema& schema, int64_t increment, bool supportSignal,
                            RuleCounters* counters, TestContext& ctx) noexcept {
    (void)allocator;
    ReloadDiagnostic diagnostic{};
    auto* rawProgram = new RuleProgram(programId, schema, increment, false, supportSignal, counters);
    Unique<IReloadProgram> program(rawProgram, [](IReloadProgram* pointer, void*) noexcept { delete pointer; },
                                   nullptr);
    if (!program) {
        return ctx.Check(false, "initial program allocation", __LINE__);
    }
    auto registered = session.RegisterProgram(std::move(program), &diagnostic);
    return ctx.Check(registered.IsOk(), "initial program registration", __LINE__);
}

bool TestReload01(TestContext& ctx, AllocatorContext allocator) {
    DependencyGraph graph(allocator);
    ReloadDiagnostic diagnostic{};
    const StringView computeSymbol[] = {StringView("compute_score")};
    const StringView formatSymbol[] = {StringView("format_ui")};
    const StringView stepCSymbol[] = {StringView("step_c")};
    const ModuleId import10[] = {10};
    const ModuleId import20[] = {20};

    CHECK(graph.AddModule(10, 100, StringView("res://core.rules"), Span<const ModuleId>(),
                          Span<const StringView>(computeSymbol, 1), Span<const StringView>(), &diagnostic)
              .IsOk());
    CHECK(graph.AddModule(11, 100, StringView("res://core_extra.rules"), Span<const ModuleId>(),
                          Span<const StringView>(), Span<const StringView>(), &diagnostic)
              .IsOk());
    CHECK(graph.AddModule(20, 200, StringView("res://ui.rules"), Span<const ModuleId>(import10, 1),
                          Span<const StringView>(formatSymbol, 1), Span<const StringView>(computeSymbol, 1),
                          &diagnostic)
              .IsOk());
    CHECK(graph.AddModule(30, 300, StringView("res://game.rules"), Span<const ModuleId>(import20, 1),
                          Span<const StringView>(stepCSymbol, 1), Span<const StringView>(formatSymbol, 1), &diagnostic)
              .IsOk());
    CHECK(graph.AddModule(40, 400, StringView("res://unrelated.rules"), Span<const ModuleId>(),
                          Span<const StringView>(), Span<const StringView>(), &diagnostic)
              .IsOk());
    CHECK(graph.ModuleCount() == 5);
    CHECK(graph.Validate(&diagnostic).IsOk());

    const ModuleId changed10[] = {10};
    auto closure10 = graph.ComputeChangeClosure(Span<const ModuleId>(changed10, 1), &diagnostic);
    CHECK(closure10.IsOk());
    if (closure10) {
        const ModuleId expectedModules[] = {10, 11, 20, 30};
        const ProgramId expectedPrograms[] = {100, 200, 300};
        CHECK(ClosureModules(closure10.Value(), expectedModules, 4));
        CHECK(ClosurePrograms(closure10.Value(), expectedPrograms, 3));
    }
    const ModuleId changed20[] = {20};
    auto closure20 = graph.ComputeChangeClosure(Span<const ModuleId>(changed20, 1), &diagnostic);
    CHECK(closure20.IsOk());
    if (closure20) {
        const ModuleId expectedModules[] = {20, 30};
        const ProgramId expectedPrograms[] = {200, 300};
        CHECK(ClosureModules(closure20.Value(), expectedModules, 2));
        CHECK(ClosurePrograms(closure20.Value(), expectedPrograms, 2));
    }
    const ModuleId changed11[] = {11};
    auto closure11 = graph.ComputeChangeClosure(Span<const ModuleId>(changed11, 1), &diagnostic);
    CHECK(closure11.IsOk());
    if (closure11) {
        const ModuleId expectedModules[] = {10, 11, 20, 30};
        const ProgramId expectedPrograms[] = {100, 200, 300};
        CHECK(ClosureModules(closure11.Value(), expectedModules, 4));
        CHECK(ClosurePrograms(closure11.Value(), expectedPrograms, 3));
    }
    const ModuleId changed30[] = {30};
    auto closure30 = graph.ComputeChangeClosure(Span<const ModuleId>(changed30, 1), &diagnostic);
    CHECK(closure30.IsOk());
    if (closure30) {
        const ModuleId expectedModules[] = {30};
        const ProgramId expectedPrograms[] = {300};
        CHECK(ClosureModules(closure30.Value(), expectedModules, 1));
        CHECK(ClosurePrograms(closure30.Value(), expectedPrograms, 1));
    }

    // Negative: missing dependency rejected before any swap/hermes.
    DependencyGraph missingGraph(allocator);
    const ModuleId missingImport[] = {999};
    CHECK(missingGraph.AddModule(50, 500, StringView("res://broken_missing.rules"),
                                 Span<const ModuleId>(missingImport, 1), Span<const StringView>(),
                                 Span<const StringView>(), &diagnostic)
              .IsOk());
    ReloadDiagnostic missingDiag{};
    const ModuleId changed50[] = {50};
    auto missingClosure = missingGraph.ComputeChangeClosure(Span<const ModuleId>(changed50, 1), &missingDiag);
    CHECK(missingClosure.IsErr());
    CHECK(missingDiag.error.code == ErrorCode::MissingDependency);
    CHECK(missingDiag.phase == ReloadPhase::Graph);
    CHECK(missingDiag.module == 50);
    CHECK(ContainsText(missingDiag.detail, "missing dependency module=999"));
    ReloadDiagnostic validateMissingDiag{};
    CHECK(missingGraph.Validate(&validateMissingDiag).IsErr());
    CHECK(validateMissingDiag.error.code == ErrorCode::MissingDependency);

    // Negative: unresolved imported symbol rejected before any swap.
    DependencyGraph symbolGraph(allocator);
    const StringView unresolvedSymbol[] = {StringView("missing_symbol")};
    CHECK(symbolGraph.AddModule(10, 100, StringView("res://symbol_core.rules"), Span<const ModuleId>(),
                                Span<const StringView>(computeSymbol, 1), Span<const StringView>(), &diagnostic)
              .IsOk());
    CHECK(symbolGraph.AddModule(60, 600, StringView("res://symbol_user.rules"), Span<const ModuleId>(import10, 1),
                                Span<const StringView>(), Span<const StringView>(unresolvedSymbol, 1), &diagnostic)
              .IsOk());
    ReloadDiagnostic symbolDiag{};
    const ModuleId changed60[] = {60};
    auto symbolClosure = symbolGraph.ComputeChangeClosure(Span<const ModuleId>(changed60, 1), &symbolDiag);
    CHECK(symbolClosure.IsErr());
    CHECK(symbolDiag.error.code == ErrorCode::MissingDependency);
    CHECK(symbolDiag.phase == ReloadPhase::Graph);
    CHECK(symbolDiag.module == 60);
    CHECK(ContainsText(symbolDiag.detail, "unresolved import symbol=missing_symbol"));

    // Pre-check failures must not touch a live program, state or prepare step.
    ClassDB db(allocator);
    CHECK(RegisterSchemaV1(db));
    StateSchema schemaV1(allocator);
    CHECK(BuildSchema(allocator, db, 1001, schemaV1));
    RuleCounters counters{};
    ReloadSession session(allocator);
    CHECK(RegisterInitialProgram(session, allocator, 100, schemaV1, 10, true, &counters, ctx));
    auto handleResult = session.CreateInstance(100, &diagnostic);
    CHECK(handleResult.IsOk());
    if (!handleResult) {
        return false;
    }
    const InstanceHandle handle = handleResult.Value();
    CHECK(session.BeginTick(&diagnostic).IsOk());
    auto click = session.Call(handle, kClickSignature, 0, &diagnostic);
    CHECK(click.IsOk() && click.Value() == 10);
    CHECK(session.EndTick(&diagnostic).IsOk());
    const StateInstance* before = session.InstanceState(handle);
    CHECK(FieldInt(before, kScoreField, 10));
    FactoryState factoryState{};
    factoryState.allocator = allocator;
    factoryState.Set(100, &schemaV1, 20, false, false, true, &counters);
    const ProgramFactory factory = MakeFactory(factoryState);
    ReloadDiagnostic liveDiag{};
    CHECK(session.PrepareFromClosure(missingGraph, Span<const ModuleId>(changed50, 1), factory, &liveDiag).IsErr());
    CHECK(liveDiag.phase == ReloadPhase::Graph && liveDiag.error.code == ErrorCode::MissingDependency);
    CHECK(session.ProgramVersion(100) == 1);
    CHECK(session.PreparedProgramCount() == 0);
    CHECK(session.InFlightCalls() == 0);
    CHECK(session.ActiveCallbackCount() == 0);
    CHECK(FieldInt(session.InstanceState(handle), kScoreField, 10));
    CHECK(session.ActiveSchema(100) != nullptr);
    CHECK(session.ActiveSchema(100)->Find(kComboField) == nullptr);
    CHECK(factoryState.prepareCalls == 0);
    CHECK(counters.invokeCalls == 1 && counters.clickCalls == 1 && counters.destroyed == 0);

    printf("PASS RELOAD-01 closure=10,11,20,30 programs=100,200,300 missing=MISSINGDEPENDENCY "
           "unresolved=MISSINGDEPENDENCY live_untouched=1\n");
    return true;
}

bool TestReload02(TestContext& ctx, AllocatorContext allocator) {
    ClassDB dbV1(allocator);
    ClassDB dbV2(allocator);
    ClassDB dbBadString(allocator);
    ClassDB dbBadExact(allocator);
    ClassDB dbOtherGuid(allocator);
    CHECK(RegisterSchemaV1(dbV1));
    CHECK(RegisterSchemaV2(dbV2));
    CHECK(RegisterBadStringSchema(dbBadString));
    CHECK(RegisterExactMismatchSchema(dbBadExact));
    CHECK(RegisterSchemaV2(dbOtherGuid, 2002, "PlayerOtherGuid"));

    StateSchema schemaV1(allocator);
    StateSchema schemaV2(allocator);
    StateSchema schemaBadString(allocator);
    StateSchema schemaBadExact(allocator);
    StateSchema schemaOtherGuid(allocator);
    CHECK(BuildSchema(allocator, dbV1, 1001, schemaV1));
    CHECK(BuildSchema(allocator, dbV2, 1001, schemaV2));
    CHECK(BuildSchema(allocator, dbBadString, 1001, schemaBadString));
    CHECK(BuildSchema(allocator, dbBadExact, 1001, schemaBadExact));
    CHECK(BuildSchema(allocator, dbOtherGuid, 2002, schemaOtherGuid));
    CHECK(schemaV1.Find(kScoreField) != nullptr && schemaV1.Find(kLegacyField) != nullptr);
    CHECK(schemaV2.Find(kComboField) != nullptr && schemaV2.Find(kLegacyField) == nullptr);
    CHECK(schemaV2.fields.Data()[0].stableFieldId == kComboField);
    CHECK(schemaV2.fields.Data()[1].stableFieldId == kScoreField);

    StateInstance source(allocator);
    ReloadDiagnostic diagnostic{};
    CHECK(source.InitializeDefaults(schemaV1, &diagnostic).IsOk());
    CHECK(source.Set(kScoreField, Variant::FromInt64(10), &diagnostic).IsOk());
    CHECK(source.Set(kSignalField, Variant::FromInt64(4), &diagnostic).IsOk());
    CHECK(source.Set(kLegacyField, Variant::FromInt64(7), &diagnostic).IsOk());

    StateInstance output(allocator);
    CHECK(output.InitializeDefaults(schemaV1, &diagnostic).IsOk());
    CHECK(output.Set(kScoreField, Variant::FromInt64(999), &diagnostic).IsOk());
    MigrationStats stats{};
    // C19: both the active and candidate bridges must describe the same
    // required fields. A subset, an invented tombstone and a lost capability
    // must not reach activation. The frozen table survives every attempt.
    CHECK(ValidateStateSchemaAgainstClassDB(dbV2, schemaV2, &diagnostic).Code() == ErrorCode::InvalidState);
    CHECK(dbV2.Freeze().IsOk());
    CHECK(ValidateStateSchemaAgainstClassDB(dbV2, schemaV2, &diagnostic).IsOk());
    StateSchema candidate(allocator);
    CHECK(BuildSchema(allocator, dbV2, 1001, candidate));
    candidate.fields.Data()[0].flags = PropertyFlags::None;
    candidate.fields.Data()[2].defaultValue = Variant::FromInt64(98);
    CHECK(BindStateSchemaToClassDB(dbV2, candidate, &diagnostic).Code() == ErrorCode::IncompatibleContent);
    CHECK(diagnostic.fieldId == kSignalField && candidate.fields.Data()[0].flags == PropertyFlags::None);
    candidate.fields.Data()[2].defaultValue = Variant::FromInt64(0);
    CHECK(BindStateSchemaToClassDB(dbV2, candidate, &diagnostic).IsOk());
    CHECK(candidate.fields.Data()[0].flags == schemaV2.fields.Data()[0].flags);
    candidate.fields.PopBack();
    CHECK(ValidateStateSchemaAgainstClassDB(dbV2, candidate, &diagnostic).Code() ==
          ErrorCode::IncompatibleContent);
    CHECK(diagnostic.fieldId == kSignalField && diagnostic.phase == ReloadPhase::Prepare);
    CHECK(BuildSchema(allocator, dbV2, 1001, candidate));
    CHECK(candidate.tombstoneFieldIds.Reserve(2) && candidate.tombstoneFieldIds.TryPushBack(999));
    CHECK(ValidateStateSchemaAgainstClassDB(dbV2, candidate, &diagnostic).Code() ==
          ErrorCode::IncompatibleContent);
    CHECK(diagnostic.fieldId == 999);
    CHECK(BuildSchema(allocator, dbV2, 1001, candidate));
    candidate.fields.Data()[1].flags = PropertyFlags::Save | PropertyFlags::Observe | PropertyFlags::Writable;
    CHECK(ValidateStateSchemaAgainstClassDB(dbV2, candidate, &diagnostic).Code() ==
          ErrorCode::IncompatibleContent);
    CHECK(diagnostic.fieldId == kScoreField);
    stats.preservedFields = 42;
    CHECK(MigrateState(allocator, schemaV1, candidate, source, output, stats, &diagnostic).Code() ==
          ErrorCode::IncompatibleContent);
    CHECK(diagnostic.phase == ReloadPhase::Migration && diagnostic.fieldId == kScoreField);
    CHECK(BuildSchema(allocator, dbV2, 1001, candidate));
    candidate.tombstoneFieldIds.Clear();
    CHECK(MigrateState(allocator, schemaV1, candidate, source, output, stats, &diagnostic).Code() ==
          ErrorCode::IncompatibleContent);
    CHECK(diagnostic.fieldId == kLegacyField && diagnostic.phase == ReloadPhase::Migration);
    CHECK(stats.preservedFields == 42 && FieldInt(&output, kScoreField, 999) &&
          FieldInt(&source, kLegacyField, 7));
    CHECK(ValidateStateSchemaAgainstClassDB(dbV2, schemaV2, &diagnostic).IsOk());
    auto migrated = MigrateState(allocator, schemaV1, schemaV2, source, output, stats, &diagnostic);
    CHECK(migrated.IsOk());
    CHECK(stats.preservedFields == 2);
    CHECK(stats.addedFields == 1);
    CHECK(stats.droppedFields == 1);
    CHECK(stats.droppedIdCount == 1 && stats.droppedIds[0] == kLegacyField);
    CHECK(output.TypeGuid() == 1001);
    CHECK(output.FieldCount() == 3);
    CHECK(output.Entries().Data()[0].stableFieldId == kComboField);
    CHECK(output.Entries().Data()[1].stableFieldId == kScoreField);
    CHECK(output.Entries().Data()[2].stableFieldId == kSignalField);
    CHECK(FieldInt(&output, kScoreField, 10));
    CHECK(FieldInt(&output, kSignalField, 4));
    CHECK(FieldInt(&output, kComboField, 1));
    CHECK(FieldAbsent(&output, kLegacyField));
    CHECK(FieldInt(&source, kScoreField, 10));
    CHECK(FieldInt(&source, kLegacyField, 7));
    CHECK(source.FieldCount() == 3);

    // No live instances: a rejected candidate may neither revive an ID nor
    // erase a tombstone. A valid next revision must still commit and run.
    {
        RuleCounters original{}, rejected{}, recovered{};
        ReloadSession session(allocator);
        CHECK(RegisterInitialProgram(session, allocator, 100, schemaV2, 10, true, &original, ctx));
        FactoryState factoryState{};
        factoryState.allocator = allocator;
        const ProgramId batch[] = {100};
        const ProgramFactory factory = MakeFactory(factoryState);
        CHECK(factoryState.Set(100, &candidate, 20, false, false, true, &rejected));
        CHECK(session.PreparePrograms({batch, 1}, factory, &diagnostic).Code() ==
              ErrorCode::IncompatibleContent);
        CHECK(diagnostic.program == 100 && diagnostic.phase == ReloadPhase::Migration &&
              diagnostic.fieldId == kLegacyField && session.PreparedProgramCount() == 0);
        CHECK(factoryState.Set(100, &schemaV1, 20, false, false, true, &rejected));
        CHECK(session.PreparePrograms({batch, 1}, factory, &diagnostic).Code() ==
              ErrorCode::IncompatibleContent);
        CHECK(diagnostic.fieldId == kLegacyField && session.ProgramVersion(100) == 1 &&
              session.ActiveSchema(100)->IsTombstone(kLegacyField));
        CHECK(factoryState.Set(100, &schemaV2, 20, false, false, true, &recovered));
        CHECK(session.PreparePrograms({batch, 1}, factory, &diagnostic).IsOk());
        CHECK(session.CommitPrepared(1, &diagnostic).IsOk());
        CHECK(session.ProgramVersion(100) == 2 && session.ActiveSchema(100)->IsTombstone(kLegacyField));
        const auto fresh = session.CreateInstance(100, &diagnostic);
        CHECK(fresh.IsOk());
        if (fresh) {
            CHECK(session.Call(fresh.Value(), kClickSignature, 0, &diagnostic).IsOk());
            CHECK(FieldInt(session.InstanceState(fresh.Value()), kScoreField, 20));
        }
    }

    // Negative: incompatible field type change (Int64 score -> String).
    StateInstance untouched(allocator);
    CHECK(untouched.InitializeDefaults(schemaV1, &diagnostic).IsOk());
    CHECK(untouched.Set(kScoreField, Variant::FromInt64(777), &diagnostic).IsOk());
    MigrationStats badStats{};
    ReloadDiagnostic badDiag{};
    auto bad = MigrateState(allocator, schemaV1, schemaBadString, source, untouched, badStats, &badDiag);
    CHECK(bad.IsErr());
    CHECK(badDiag.error.code == ErrorCode::IncompatibleContent);
    CHECK(badDiag.phase == ReloadPhase::Migration);
    CHECK(badDiag.fieldId == kScoreField);
    CHECK(ContainsText(badDiag.detail, "incompatible field type change field=7"));
    CHECK(ContainsText(badDiag.detail, "Int64"));
    CHECK(ContainsText(badDiag.detail, "String"));
    CHECK(badStats.preservedFields == 0 && badStats.addedFields == 0 && badStats.droppedFields == 0);
    CHECK(untouched.FieldCount() == 3);
    CHECK(FieldInt(&untouched, kScoreField, 777));
    CHECK(FieldInt(&untouched, kLegacyField, 5));
    CHECK(FieldInt(&source, kScoreField, 10));
    CHECK(FieldInt(&source, kLegacyField, 7));

    // Negative: exact type changed while Variant category stays Int64.
    MigrationStats exactStats{};
    ReloadDiagnostic exactDiag{};
    auto exact = MigrateState(allocator, schemaV1, schemaBadExact, source, untouched, exactStats, &exactDiag);
    CHECK(exact.IsErr());
    CHECK(exactDiag.error.code == ErrorCode::IncompatibleContent);
    CHECK(exactDiag.phase == ReloadPhase::Migration);
    CHECK(exactDiag.fieldId == kScoreField);
    CHECK(ContainsText(exactDiag.detail, "exactFrom=0"));
    CHECK(ContainsText(exactDiag.detail, "exactTo=9001"));
    CHECK(FieldInt(&untouched, kScoreField, 777));
    CHECK(FieldInt(&source, kScoreField, 10));

    // Negative: TypeGUID change is rejected before any field copy.
    MigrationStats guidStats{};
    ReloadDiagnostic guidDiag{};
    auto guid = MigrateState(allocator, schemaV1, schemaOtherGuid, source, untouched, guidStats, &guidDiag);
    CHECK(guid.IsErr());
    CHECK(guidDiag.error.code == ErrorCode::IncompatibleContent);
    CHECK(guidDiag.phase == ReloadPhase::Migration);
    CHECK(ContainsText(guidDiag.detail, "TypeGUID"));
    CHECK(FieldInt(&untouched, kScoreField, 777));
    CHECK(FieldInt(&source, kScoreField, 10));

    printf("PASS RELOAD-02 preserved=2 added=1 dropped=1 dropped_id=10 type_change_rejected=1 "
           "exact_type_rejected=1 live_corruption=0\n");
    return true;
}

bool TestReload03(TestContext& ctx, AllocatorContext allocator) {
    ClassDB dbV1(allocator);
    ClassDB dbV2(allocator);
    ClassDB dbBad(allocator);
    CHECK(RegisterSchemaV1(dbV1));
    CHECK(RegisterSchemaV2(dbV2));
    CHECK(RegisterBadStringSchema(dbBad));
    StateSchema schemaV1(allocator);
    StateSchema schemaV2(allocator);
    StateSchema schemaBad(allocator);
    CHECK(BuildSchema(allocator, dbV1, 1001, schemaV1));
    CHECK(BuildSchema(allocator, dbV2, 1001, schemaV2));
    CHECK(BuildSchema(allocator, dbBad, 1001, schemaBad));

    DependencyGraph graph(allocator);
    ReloadDiagnostic diagnostic{};
    const StringView symA[] = {StringView("step_a")};
    const StringView symB[] = {StringView("step_b")};
    const StringView symC[] = {StringView("step_c")};
    const ModuleId import10[] = {10};
    const ModuleId import20[] = {20};
    CHECK(graph.AddModule(10, 100, StringView("res://step_a.rules"), Span<const ModuleId>(),
                          Span<const StringView>(symA, 1), Span<const StringView>(), &diagnostic)
              .IsOk());
    CHECK(graph.AddModule(20, 200, StringView("res://step_b.rules"), Span<const ModuleId>(import10, 1),
                          Span<const StringView>(symB, 1), Span<const StringView>(symA, 1), &diagnostic)
              .IsOk());
    CHECK(graph.AddModule(30, 300, StringView("res://step_c.rules"), Span<const ModuleId>(import20, 1),
                          Span<const StringView>(symC, 1), Span<const StringView>(symB, 1), &diagnostic)
              .IsOk());

    RuleCounters old100{};
    RuleCounters old200{};
    RuleCounters old300{};
    RuleCounters badBind100{}, badBind200{}, badBind300{};
    RuleCounters mig100{}, mig200{}, mig300{};
    RuleCounters v2_100{}, v2_200{}, v2_300{};
    ReloadSession session(allocator);
    CHECK(RegisterInitialProgram(session, allocator, 100, schemaV1, 10, true, &old100, ctx));
    CHECK(RegisterInitialProgram(session, allocator, 200, schemaV1, 10, true, &old200, ctx));
    CHECK(RegisterInitialProgram(session, allocator, 300, schemaV1, 10, true, &old300, ctx));
    auto h100Result = session.CreateInstance(100, &diagnostic);
    auto h200Result = session.CreateInstance(200, &diagnostic);
    auto h300Result = session.CreateInstance(300, &diagnostic);
    CHECK(h100Result.IsOk() && h200Result.IsOk() && h300Result.IsOk());
    if (!h100Result || !h200Result || !h300Result) {
        return false;
    }
    const InstanceHandle h100 = h100Result.Value();
    const InstanceHandle h200 = h200Result.Value();
    const InstanceHandle h300 = h300Result.Value();
    CHECK(session.BeginTick(&diagnostic).IsOk());
    CHECK(session.Call(h100, kClickSignature, 0, &diagnostic).IsOk());
    CHECK(session.Call(h200, kClickSignature, 0, &diagnostic).IsOk());
    CHECK(session.Call(h300, kClickSignature, 0, &diagnostic).IsOk());
    CHECK(session.EndTick(&diagnostic).IsOk());
    CHECK(session.CurrentTick() == 1);
    CHECK(FieldInt(session.InstanceState(h100), kScoreField, 10));
    CHECK(FieldInt(session.InstanceState(h200), kScoreField, 10));
    CHECK(FieldInt(session.InstanceState(h300), kScoreField, 10));

    FactoryState factoryState{};
    factoryState.allocator = allocator;
    factoryState.Set(100, &schemaV2, 20, false, false, true, &badBind100);
    factoryState.Set(200, &schemaV2, 20, false, false, true, &badBind200);
    factoryState.Set(300, &schemaV2, 20, true, false, true, &badBind300);
    const ProgramFactory factory = MakeFactory(factoryState);
    const ModuleId changed10[] = {10};
    ReloadDiagnostic bindDiag{};
    auto bindFailed = session.PrepareFromClosure(graph, Span<const ModuleId>(changed10, 1), factory, &bindDiag);
    CHECK(bindFailed.IsErr());
    CHECK(bindDiag.error.code == ErrorCode::CompileFailed);
    CHECK(bindDiag.phase == ReloadPhase::Binding);
    CHECK(bindDiag.program == 300);
    CHECK(ContainsText(bindDiag.detail, "injected binding failure on program"));
    CHECK(session.ProgramVersion(100) == 1 && session.ProgramVersion(200) == 1 &&
          session.ProgramVersion(300) == 1);
    CHECK(session.PreparedProgramCount() == 0);
    CHECK(session.ActiveProgramCount() == 3);
    CHECK(FieldInt(session.InstanceState(h100), kScoreField, 10));
    CHECK(FieldInt(session.InstanceState(h200), kScoreField, 10));
    CHECK(FieldInt(session.InstanceState(h300), kScoreField, 10));
    CHECK(FieldAbsent(session.InstanceState(h100), kComboField));
    CHECK(FieldAbsent(session.InstanceState(h300), kComboField));
    CHECK(session.ActiveSchema(100)->Find(kComboField) == nullptr);
    CHECK(session.ActiveSchema(300)->Find(kComboField) == nullptr);
    CHECK(factoryState.prepareCalls == 3);
    CHECK(badBind100.bindCalls == 1 && badBind200.bindCalls == 1 && badBind300.bindCalls == 1);
    CHECK(badBind100.destroyed == 1 && badBind200.destroyed == 1 && badBind300.destroyed == 1);
    CHECK(old100.clickCalls == 1 && old200.clickCalls == 1 && old300.clickCalls == 1);

    // Negative: last program fails migration; whole batch rolls back atomically.
    CHECK(factoryState.Set(100, &schemaV2, 20, false, false, true, &mig100));
    CHECK(factoryState.Set(200, &schemaV2, 20, false, false, true, &mig200));
    CHECK(factoryState.Set(300, &schemaBad, 20, false, false, true, &mig300));
    ReloadDiagnostic migrationDiag{};
    auto migrationFailed =
        session.PrepareFromClosure(graph, Span<const ModuleId>(changed10, 1), factory, &migrationDiag);
    CHECK(migrationFailed.IsErr());
    CHECK(migrationDiag.error.code == ErrorCode::IncompatibleContent);
    CHECK(migrationDiag.phase == ReloadPhase::Migration);
    CHECK(migrationDiag.program == 300);
    CHECK(migrationDiag.fieldId == kScoreField);
    CHECK(ContainsText(migrationDiag.detail, "incompatible field type change"));
    CHECK(session.ProgramVersion(100) == 1 && session.ProgramVersion(200) == 1 &&
          session.ProgramVersion(300) == 1);
    CHECK(session.PreparedProgramCount() == 0);
    CHECK(FieldInt(session.InstanceState(h100), kScoreField, 10));
    CHECK(FieldInt(session.InstanceState(h300), kScoreField, 10));
    CHECK(FieldAbsent(session.InstanceState(h300), kComboField));
    CHECK(mig100.destroyed == 1 && mig200.destroyed == 1 && mig300.destroyed == 1);

    // Valid batch succeeds only after drain and tick-boundary checks.
    CHECK(factoryState.Set(100, &schemaV2, 20, false, false, true, &v2_100));
    CHECK(factoryState.Set(200, &schemaV2, 20, false, false, true, &v2_200));
    CHECK(factoryState.Set(300, &schemaV2, 20, false, false, true, &v2_300));
    CHECK(session.PrepareFromClosure(graph, Span<const ModuleId>(changed10, 1), factory, &diagnostic).IsOk());
    CHECK(session.PreparedProgramCount() == 3);
    CHECK(session.ProgramVersion(100) == 1 && session.ProgramVersion(200) == 1 &&
          session.ProgramVersion(300) == 1);
    CHECK(FieldAbsent(session.InstanceState(h100), kComboField));

    CallLease lease;
    ReloadDiagnostic drainDiag{};
    CHECK(session.BeginCall(h100, lease, &drainDiag).IsOk());
    CHECK(session.InFlightCalls() == 1);
    auto inflightCommit = session.CommitPrepared(2, &drainDiag);
    CHECK(inflightCommit.IsErr());
    CHECK(drainDiag.error.code == ErrorCode::InvalidState);
    CHECK(drainDiag.phase == ReloadPhase::Drain);
    CHECK(ContainsText(drainDiag.detail, "in-flight script calls must drain"));
    CHECK(session.ProgramVersion(100) == 1 && session.PreparedProgramCount() == 3);
    CHECK(FieldAbsent(session.InstanceState(h100), kComboField));
    CHECK(session.BeginTick(&drainDiag).IsOk());
    lease.End();
    CHECK(session.InFlightCalls() == 0);

    ReloadDiagnostic tickDiag{};
    auto insideTickCommit = session.CommitPrepared(2, &tickDiag);
    CHECK(insideTickCommit.IsErr());
    CHECK(tickDiag.error.code == ErrorCode::InvalidState);
    CHECK(tickDiag.phase == ReloadPhase::Drain);
    CHECK(ContainsText(tickDiag.detail, "tick boundary"));
    CHECK(session.ProgramVersion(100) == 1 && session.PreparedProgramCount() == 3);
    CHECK(session.EndTick(&tickDiag).IsOk());
    CHECK(session.CurrentTick() == 2);
    ReloadDiagnostic wrongTickDiag{};
    auto wrongTick = session.CommitPrepared(2, &wrongTickDiag);
    CHECK(wrongTick.IsErr());
    CHECK(wrongTickDiag.error.code == ErrorCode::InvalidState);
    CHECK(wrongTickDiag.phase == ReloadPhase::Commit);
    CHECK(session.ProgramVersion(100) == 1 && session.PreparedProgramCount() == 3);
    CHECK(session.CommitPrepared(3, &diagnostic).IsOk());
    CHECK(session.CurrentTick() == 3);
    CHECK(session.PreparedProgramCount() == 0);
    CHECK(session.ProgramVersion(100) == 2 && session.ProgramVersion(200) == 2 &&
          session.ProgramVersion(300) == 2);
    CHECK(FieldInt(session.InstanceState(h100), kScoreField, 10));
    CHECK(FieldInt(session.InstanceState(h200), kScoreField, 10));
    CHECK(FieldInt(session.InstanceState(h300), kScoreField, 10));
    CHECK(FieldInt(session.InstanceState(h100), kComboField, 1));
    CHECK(FieldInt(session.InstanceState(h200), kComboField, 1));
    CHECK(FieldInt(session.InstanceState(h300), kComboField, 1));
    CHECK(FieldAbsent(session.InstanceState(h100), kLegacyField));
    CHECK(session.LastMigrationStats().preservedFields == 6);
    CHECK(session.LastMigrationStats().addedFields == 3);
    CHECK(session.LastMigrationStats().droppedFields == 3);
    CHECK(session.LastMigrationStats().droppedIdCount == 3);
    CHECK(old100.destroyed == 1 && old200.destroyed == 1 && old300.destroyed == 1);
    CHECK(old100.clickCalls == 1 && old200.clickCalls == 1 && old300.clickCalls == 1);
    CHECK(v2_100.destroyed == 0 && v2_200.destroyed == 0 && v2_300.destroyed == 0);
    CHECK(v2_100.invokeCalls == 0 && v2_200.invokeCalls == 0 && v2_300.invokeCalls == 0);
    CHECK(session.FailedCommitCount() >= 3);

    printf("PASS RELOAD-03 last_bind_failure_rolls_back=1 last_migration_failure_rolls_back=1 "
           "drain_required=1 tick_boundary=1 atomic_versions=2,2,2\n");
    return true;
}

bool TestHot01(TestContext& ctx, AllocatorContext allocator) {
    ClassDB dbV1(allocator);
    ClassDB dbV2(allocator);
    CHECK(RegisterSchemaV1(dbV1));
    CHECK(RegisterSchemaV2(dbV2));
    StateSchema schemaV1(allocator);
    StateSchema schemaV2(allocator);
    CHECK(BuildSchema(allocator, dbV1, 1001, schemaV1));
    CHECK(BuildSchema(allocator, dbV2, 1001, schemaV2));

    ReloadDiagnostic diagnostic{};
    // ---- success branch: +10 -> score=10 -> reload +20 + combo -> score=30
    {
        RuleCounters oldCounters{}, newCounters{};
        ReloadSession session(allocator);
        CHECK(RegisterInitialProgram(session, allocator, 100, schemaV1, 10, true, &oldCounters, ctx));
        auto handleResult = session.CreateInstance(100, &diagnostic);
        CHECK(handleResult.IsOk());
        if (!handleResult) {
            return false;
        }
        const InstanceHandle handle = handleResult.Value();
        CHECK(FieldInt(session.InstanceState(handle), kScoreField, 0));
        CHECK(FieldInt(session.InstanceState(handle), kLegacyField, 5));
        CHECK(FieldAbsent(session.InstanceState(handle), kComboField));
        CHECK(session.BeginTick(&diagnostic).IsOk());
        auto first = session.Call(handle, kClickSignature, 0, &diagnostic);
        CHECK(first.IsOk() && first.Value() == 10);
        CHECK(session.EndTick(&diagnostic).IsOk());
        CHECK(FieldInt(session.InstanceState(handle), kScoreField, 10));
        CHECK(oldCounters.clickCalls == 1 && oldCounters.invokeCalls == 1);

        FactoryState factoryState{};
        factoryState.allocator = allocator;
        CHECK(factoryState.Set(100, &schemaV2, 20, false, false, true, &newCounters));
        const ProgramFactory factory = MakeFactory(factoryState);
        const ProgramId batch[] = {100};
        CHECK(session.PreparePrograms(Span<const ProgramId>(batch, 1), factory, &diagnostic).IsOk());
        CHECK(session.PreparedProgramCount() == 1);
        CHECK(session.CommitPrepared(2, &diagnostic).IsOk());
        CHECK(session.ProgramVersion(100) == 2);
        const StateInstance* state = session.InstanceState(handle);
        CHECK(FieldInt(state, kScoreField, 10));
        CHECK(FieldInt(state, kComboField, 1));
        CHECK(FieldInt(state, kSignalField, 0));
        CHECK(FieldAbsent(state, kLegacyField));
        CHECK(session.LastMigrationStats().preservedFields == 2);
        CHECK(session.LastMigrationStats().addedFields == 1);
        CHECK(session.LastMigrationStats().droppedFields == 1);
        CHECK(oldCounters.invokeCalls == 1 && oldCounters.clickCalls == 1);
        CHECK(newCounters.invokeCalls == 0);

        CHECK(session.BeginTick(&diagnostic).IsOk());
        auto second = session.Call(handle, kClickSignature, 0, &diagnostic);
        CHECK(second.IsOk() && second.Value() == 30);
        CHECK(session.EndTick(&diagnostic).IsOk());
        CHECK(FieldInt(session.InstanceState(handle), kScoreField, 30));
        CHECK(FieldInt(session.InstanceState(handle), kComboField, 1));
        CHECK(oldCounters.clickCalls == 1 && oldCounters.invokeCalls == 1);
        CHECK(newCounters.clickCalls == 1 && newCounters.invokeCalls == 1);
        CHECK(session.ProgramVersion(100) == 2);
        printf("HOT-01 success score=10->30 combo=1 version=2 old_calls=1 new_calls=1\n");
    }

    // ---- failure branch (independent from score=10): last binding fails,
    // batch rolls back, old rule adds ONLY +10 once -> score=20.
    {
        RuleCounters oldA{};
        RuleCounters oldB{};
        RuleCounters candidateA{}, candidateB{};
        ReloadSession session(allocator);
        CHECK(RegisterInitialProgram(session, allocator, 100, schemaV1, 10, true, &oldA, ctx));
        CHECK(RegisterInitialProgram(session, allocator, 200, schemaV1, 10, true, &oldB, ctx));
        auto handleAResult = session.CreateInstance(100, &diagnostic);
        auto handleBResult = session.CreateInstance(200, &diagnostic);
        CHECK(handleAResult.IsOk() && handleBResult.IsOk());
        if (!handleAResult || !handleBResult) {
            return false;
        }
        const InstanceHandle handleA = handleAResult.Value();
        const InstanceHandle handleB = handleBResult.Value();
        CHECK(session.BeginTick(&diagnostic).IsOk());
        auto initialA = session.Call(handleA, kClickSignature, 0, &diagnostic);
        auto initialB = session.Call(handleB, kClickSignature, 0, &diagnostic);
        CHECK(initialA.IsOk() && initialA.Value() == 10);
        CHECK(initialB.IsOk() && initialB.Value() == 10);
        CHECK(session.EndTick(&diagnostic).IsOk());
        CHECK(FieldInt(session.InstanceState(handleA), kScoreField, 10));

        FactoryState factoryState{};
        factoryState.allocator = allocator;
        CHECK(factoryState.Set(100, &schemaV2, 20, false, false, true, &candidateA));
        CHECK(factoryState.Set(200, &schemaV2, 20, true, false, true, &candidateB));
        const ProgramFactory factory = MakeFactory(factoryState);
        const ProgramId batch[] = {100, 200};
        ReloadDiagnostic failDiag{};
        auto failed = session.PreparePrograms(Span<const ProgramId>(batch, 2), factory, &failDiag);
        CHECK(failed.IsErr());
        CHECK(failDiag.error.code == ErrorCode::CompileFailed);
        CHECK(failDiag.phase == ReloadPhase::Binding);
        CHECK(failDiag.program == 200);
        CHECK(ContainsText(failDiag.detail, "injected binding failure on program"));
        CHECK(session.ProgramVersion(100) == 1 && session.ProgramVersion(200) == 1);
        CHECK(session.PreparedProgramCount() == 0);
        CHECK(session.ActiveSchema(100)->Find(kComboField) == nullptr);
        CHECK(FieldInt(session.InstanceState(handleA), kScoreField, 10));
        CHECK(FieldAbsent(session.InstanceState(handleA), kComboField));
        CHECK(FieldInt(session.InstanceState(handleB), kScoreField, 10));
        CHECK(candidateA.destroyed == 1 && candidateB.destroyed == 1);
        CHECK(candidateA.clickCalls == 0 && candidateB.clickCalls == 0);
        CHECK(candidateA.invokeCalls == 0 && candidateB.invokeCalls == 0);

        // Old button still routes to old program and adds +10 exactly once.
        CHECK(session.BeginTick(&diagnostic).IsOk());
        auto oldClick = session.Call(handleA, kClickSignature, 0, &diagnostic);
        CHECK(oldClick.IsOk() && oldClick.Value() == 20);
        CHECK(session.EndTick(&diagnostic).IsOk());
        CHECK(FieldInt(session.InstanceState(handleA), kScoreField, 20));
        CHECK(FieldInt(session.InstanceState(handleA), kLegacyField, 5));
        CHECK(FieldAbsent(session.InstanceState(handleA), kComboField));
        CHECK(oldA.clickCalls == 2);
        CHECK(oldA.invokeCalls == 2);
        CHECK(oldB.clickCalls == 1);
        CHECK(candidateA.clickCalls == 0 && candidateA.invokeCalls == 0);
        CHECK(candidateB.clickCalls == 0 && candidateB.invokeCalls == 0);
        CHECK(session.ProgramVersion(100) == 1);
        printf("HOT-01 failure score=20 version=1 old_only=1 candidate_calls=0\n");
    }
    return true;
}

bool TestHot02(TestContext& ctx, AllocatorContext allocator) {
    ClassDB dbV1(allocator);
    ClassDB dbV2(allocator);
    CHECK(RegisterSchemaV1(dbV1));
    CHECK(RegisterSchemaV2(dbV2));
    StateSchema schemaV1(allocator);
    StateSchema schemaV2(allocator);
    CHECK(BuildSchema(allocator, dbV1, 1001, schemaV1));
    CHECK(BuildSchema(allocator, dbV2, 1001, schemaV2));
    ReloadDiagnostic diagnostic{};

    // ---- successful reload drains old callbacks and routes events to new program
    {
        RuleCounters oldCounters{}, newCounters{}, signatureBad{};
        ReloadSession session(allocator);
        CHECK(RegisterInitialProgram(session, allocator, 100, schemaV1, 10, true, &oldCounters, ctx));
        auto handleResult = session.CreateInstance(100, &diagnostic);
        CHECK(handleResult.IsOk());
        if (!handleResult) {
            return false;
        }
        const InstanceHandle handle = handleResult.Value();
        auto uiSubscription = session.ConnectCallback(100, handle, kSignalSignature, &diagnostic);
        auto signalSubscription = session.ConnectCallback(200, handle, kSignalSignature, &diagnostic);
        CHECK(uiSubscription.IsOk() && signalSubscription.IsOk());
        if (!uiSubscription || !signalSubscription) {
            return false;
        }
        const uint64_t oldUiId = uiSubscription.Value();
        const uint64_t oldSignalId = signalSubscription.Value();
        CHECK(session.ActiveCallbackCount() == 2);
        CHECK(session.ActiveCallbackId(100, handle, kSignalSignature.method) == oldUiId);
        CHECK(session.ActiveCallbackId(200, handle, kSignalSignature.method) == oldSignalId);

        auto deliveredUi = session.DispatchCallback(100, 5, &diagnostic);
        CHECK(deliveredUi.IsOk() && deliveredUi.Value() == 1);
        CHECK(FieldInt(session.InstanceState(handle), kSignalField, 5));
        CHECK(oldCounters.signalCalls == 1);
        auto deliveredSignal = session.DispatchCallback(200, 3, &diagnostic);
        CHECK(deliveredSignal.IsOk() && deliveredSignal.Value() == 1);
        CHECK(FieldInt(session.InstanceState(handle), kSignalField, 8));
        CHECK(oldCounters.signalCalls == 2 && oldCounters.invokeCalls == 2);

        FactoryState factoryState{};
        factoryState.allocator = allocator;
        CHECK(factoryState.Set(100, &schemaV2, 20, false, false, true, &newCounters));
        const ProgramFactory factory = MakeFactory(factoryState);
        const ProgramId batch[] = {100};
        CHECK(session.PreparePrograms(Span<const ProgramId>(batch, 1), factory, &diagnostic).IsOk());
        CHECK(session.CommitPrepared(1, &diagnostic).IsOk());
        CHECK(session.ProgramVersion(100) == 2);
        CHECK(FieldInt(session.InstanceState(handle), kScoreField, 0));
        CHECK(FieldInt(session.InstanceState(handle), kComboField, 1));
        CHECK(FieldInt(session.InstanceState(handle), kSignalField, 8));
        CHECK(FieldAbsent(session.InstanceState(handle), kLegacyField));
        CHECK(!session.IsCallbackActive(oldUiId));
        CHECK(!session.IsCallbackActive(oldSignalId));
        CHECK(session.ActiveCallbackCount() == 2);
        CHECK(session.RevokedCallbackCount() == 2);
        const uint64_t newUiId = session.ActiveCallbackId(100, handle, kSignalSignature.method);
        const uint64_t newSignalId = session.ActiveCallbackId(200, handle, kSignalSignature.method);
        CHECK(newUiId != 0 && newSignalId != 0);
        CHECK(newUiId != oldUiId && newSignalId != oldSignalId);
        CHECK(session.IsCallbackActive(newUiId) && session.IsCallbackActive(newSignalId));
        CHECK(oldCounters.signalCalls == 2 && oldCounters.invokeCalls == 2);
        CHECK(newCounters.invokeCalls == 0);

        auto routedUi = session.DispatchCallback(100, 4, &diagnostic);
        CHECK(routedUi.IsOk() && routedUi.Value() == 1);
        CHECK(FieldInt(session.InstanceState(handle), kSignalField, 12));
        CHECK(newCounters.signalCalls == 1);
        auto routedSignal = session.DispatchCallback(200, 1, &diagnostic);
        CHECK(routedSignal.IsOk() && routedSignal.Value() == 1);
        CHECK(FieldInt(session.InstanceState(handle), kSignalField, 13));
        CHECK(newCounters.signalCalls == 2 && newCounters.invokeCalls == 2);
        CHECK(oldCounters.signalCalls == 2 && oldCounters.invokeCalls == 2);
        printf("HOT-02 reload drained=2 ghost_calls=0 new_calls=2 state=13 version=2\n");

        // Negative: candidate missing callback method rolls back whole batch.
        CHECK(factoryState.Set(100, &schemaV2, 20, false, false, false, &signatureBad));
        ReloadDiagnostic callbackDiag{};
        auto missingMethod = session.PreparePrograms(Span<const ProgramId>(batch, 1), factory, &callbackDiag);
        CHECK(missingMethod.IsErr());
        CHECK(callbackDiag.error.code == ErrorCode::IncompatibleContent);
        CHECK(callbackDiag.phase == ReloadPhase::Callback);
        CHECK(callbackDiag.program == 100);
        CHECK(ContainsText(callbackDiag.detail, "callback method signature missing"));
        CHECK(session.PreparedProgramCount() == 0);
        CHECK(session.ProgramVersion(100) == 2);
        CHECK(session.IsCallbackActive(newUiId) && session.IsCallbackActive(newSignalId));
        CHECK(signatureBad.destroyed == 1 && signatureBad.invokeCalls == 0);
        auto stillOld = session.DispatchCallback(100, 2, &diagnostic);
        CHECK(stillOld.IsOk() && stillOld.Value() == 1);
        CHECK(FieldInt(session.InstanceState(handle), kSignalField, 15));
        CHECK(newCounters.signalCalls == 3);
        CHECK(oldCounters.signalCalls == 2);
    }

    // ---- cancel prepared candidate: live old program and callbacks keep working
    {
        RuleCounters oldCounters{}, candidateCounters{};
        ReloadSession session(allocator);
        CHECK(RegisterInitialProgram(session, allocator, 100, schemaV1, 10, true, &oldCounters, ctx));
        auto handleResult = session.CreateInstance(100, &diagnostic);
        CHECK(handleResult.IsOk());
        if (!handleResult) {
            return false;
        }
        const InstanceHandle handle = handleResult.Value();
        auto subscription = session.ConnectCallback(100, handle, kSignalSignature, &diagnostic);
        CHECK(subscription.IsOk());
        if (!subscription) {
            return false;
        }
        const uint64_t oldSubscription = subscription.Value();
        auto before = session.DispatchCallback(100, 5, &diagnostic);
        CHECK(before.IsOk() && before.Value() == 1);
        CHECK(FieldInt(session.InstanceState(handle), kSignalField, 5));
        CHECK(oldCounters.signalCalls == 1);

        FactoryState factoryState{};
        factoryState.allocator = allocator;
        CHECK(factoryState.Set(100, &schemaV2, 30, false, false, true, &candidateCounters));
        const ProgramFactory factory = MakeFactory(factoryState);
        const ProgramId batch[] = {100};
        CHECK(session.PreparePrograms(Span<const ProgramId>(batch, 1), factory, &diagnostic).IsOk());
        CHECK(session.PreparedProgramCount() == 1);
        CHECK(session.ProgramVersion(100) == 1);
        CHECK(session.IsCallbackActive(oldSubscription));
        CHECK(session.ActiveCallbackCount() == 1);
        CHECK(FieldInt(session.InstanceState(handle), kSignalField, 5));
        session.CancelPrepared();
        session.CancelPrepared();
        CHECK(session.PreparedProgramCount() == 0);
        CHECK(session.CanceledBatchCount() == 1);
        CHECK(session.ProgramVersion(100) == 1);
        CHECK(session.ActiveSchema(100)->Find(kComboField) == nullptr);
        CHECK(session.IsCallbackActive(oldSubscription));
        CHECK(session.ActiveCallbackId(100, handle, kSignalSignature.method) == oldSubscription);
        CHECK(candidateCounters.destroyed == 1 && candidateCounters.invokeCalls == 0);
        CHECK(candidateCounters.bindCalls == 1);
        auto after = session.DispatchCallback(100, 3, &diagnostic);
        CHECK(after.IsOk() && after.Value() == 1);
        CHECK(FieldInt(session.InstanceState(handle), kSignalField, 8));
        CHECK(oldCounters.signalCalls == 2);
        CHECK(candidateCounters.signalCalls == 0 && candidateCounters.invokeCalls == 0);
        printf("HOT-02 cancel live_version=1 callback_active=1 candidate_calls=0 state=8\n");
    }
    return true;
}

} // namespace

int main() {
    setvbuf(stdout, nullptr, _IONBF, 0);
    HeapAllocator heap;
    TestContext ctx{};
    {
        const AllocatorContext allocator = heap.Context();
        const bool t1 = TestReload01(ctx, allocator);
        const bool t2 = TestReload02(ctx, allocator);
        const bool t3 = TestReload03(ctx, allocator);
        const bool t4 = TestHot01(ctx, allocator);
        const bool t5 = TestHot02(ctx, allocator);
        if (!t1 || !t2 || !t3 || !t4 || !t5) {
            printf("FAIL test function returned false\n");
            ++ctx.failures;
        }
    }
    const uint64_t activeBlocks = heap.ActiveCount();
    const uint64_t activeBytes = heap.ActiveBytes();
    if (activeBlocks != 0 || activeBytes != 0) {
        printf("FAIL heap leak blocks=%llu bytes=%llu\n", static_cast<unsigned long long>(activeBlocks),
               static_cast<unsigned long long>(activeBytes));
        ++ctx.failures;
    }
    printf("NOVA_RELOAD_TESTS groups=5 checks=%u failures=%u leaks=%llu\n", ctx.checks, ctx.failures,
           static_cast<unsigned long long>(activeBlocks + activeBytes));
    return ctx.failures == 0 && activeBlocks == 0 && activeBytes == 0 ? 0 : 1;
}
