#if !defined(NOVA_SCRIPT_RELOAD_TEST_MAIN)
#include "mock_language.hpp"
#include <stdio.h>
using namespace nova;
using namespace nova::script;

#define CHECK(...) do { if (!(__VA_ARGS__)) { \
    fprintf(stderr, "VM failed at %d: %s\n", __LINE__, #__VA_ARGS__); return false; } } while (false)

bool TestVM(ScriptServer& server, WorldManager& worlds) {
    MockLanguage mock;
    MockLanguage duplicateName(8);
    ScriptDiagnostic diagnostic{};
    auto* original = server.Find(1);
    CHECK(original && mock.Initialize() && server.Register(mock));
    CHECK(server.Register(duplicateName).Code() == ErrorCode::AlreadyExists);
    CHECK(!server.Find(8) && server.Find(1) == original && server.Find(2) == &mock);
    CHECK(server.Register(*original).Code() == ErrorCode::AlreadyExists);
    CHECK(server.Find(1) == original && server.Find(2) == &mock);
    printf("PASS VM-01 daScript+c99-mock duplicate rollback\n");
    auto key = worlds.Create();
    CHECK(key);
    auto* world = worlds.Find(key.Value());
    auto first = world->Spawn({1, 1});
    auto second = world->Spawn({1, 2});
    CHECK(first && second);
    const EntityRef sender{key.Value(), first.Value()};
    const EntityRef receiver{key.Value(), second.Value()};
    {
        ScriptGroup group(server, worlds, key.Value());
        ScriptAsset asset{12, 2, "res://score.mock", {}, {42, 1, {{7, 0, Observe | Save}}}};
        asset.source = "unsupported";
        CHECK(group.Load(asset, diagnostic).Code() == ErrorCode::IncompatibleContent);
        asset.source = {};
        CHECK(group.Load(asset, diagnostic));
        auto a = group.Attach(sender);
        auto b = group.Attach(receiver);
        CHECK(a && b);
        auto* left = group.Resolve(a.Value());
        auto* right = group.Resolve(b.Value());
        CHECK(left && right && &left->Program() == &right->Program());
        auto score = left->Call(6, diagnostic);
        CHECK(score && score.Value() == 6 && right->State().fields[0].value == 0);
        CHECK(group.Connect(sender, 22, b.Value(), {kHit, Kind::Opaque}).Code() == ErrorCode::InvalidArgument);
        CHECK(group.Connect(sender, 22, b.Value(), {}));
        CHECK(group.Connect(sender, 22, b.Value(), {}).Code() == ErrorCode::AlreadyExists);
        CHECK(group.Emit(sender, 22, Kind::Opaque, 9, diagnostic).Code() == ErrorCode::InvalidArgument);
        CHECK(diagnostic.error.code == ErrorCode::InvalidArgument);
        auto emitted = group.Emit(sender, 22, Kind::Int32, 3, diagnostic);
        CHECK(emitted && emitted.Value() == 1 && diagnostic.error.IsOk() && right->State().fields[0].value == 3);
        CHECK(left->State().fields[0].value == 6);
        CHECK(server.Unregister(mock.Id()).Code() == ErrorCode::InvalidState);
        CHECK(server.Find(mock.Id()) == &mock);
        CHECK(group.Detach(b.Value()) && !group.Resolve(b.Value()));
        CHECK(group.Detach(b.Value()).Code() == ErrorCode::InvalidHandle);
        auto rebound = group.Attach(receiver);
        CHECK(rebound && rebound.Value().index == b.Value().index && rebound.Value() != b.Value());
        CHECK(!group.ConnectionCount() && group.Connect(sender, 22, rebound.Value(), {}));
        CHECK(world->Destroy(receiver) && world->Commit());
        CHECK(group.Resolve(rebound.Value())->Call(4, diagnostic).Code() == ErrorCode::InvalidHandle);
        emitted = group.Emit(sender, 22, Kind::Int32, 12, diagnostic);
        CHECK(emitted && !emitted.Value() && !group.ConnectionCount());
        CHECK(worlds.Stop(key.Value()));
        CHECK(left->Call(4, diagnostic).Code() == ErrorCode::InvalidHandle);
        CHECK(left->State().fields[0].value == 6);
    }
    CHECK(!mock.Outstanding() && server.Unregister(mock.Id()) && !server.Find(mock.Id()));
    printf("PASS VM-03 independent fields, expired entity/world, C99 unload\n");
    printf("PASS VM-04 typed dispatch, stale generation and receiver removed\n");

    ScriptStateBlock data{42, 3, {{17, -4, Observe}, {7, 13, Save}, {99, 112, 0}}};
    ScriptSnapshot image;
    CHECK(Capture(data, image) && image.count == 2 && image.entries[0].id == 7);
    ScriptStateBlock copy{42, 3, {{7, 0, Save}, {17, 0, Observe}, {99, 2, 0}}};
    CHECK(Restore(image, copy) && copy.fields[0].value == 13 && copy.fields[1].value == -4 && copy.fields[2].value == 2);
    ScriptSnapshot roundtrip;
    CHECK(Capture(copy, roundtrip) && image == roundtrip);
    data.fields[1].kind = Kind::Opaque;
    auto unsupported = Capture(data, roundtrip);
    CHECK(unsupported.Code() == ErrorCode::IncompatibleContent && unsupported.GetError().position == 7);
    CHECK(roundtrip == image);
    roundtrip.entries[0].value = 77;
    roundtrip.entries[1].id = 7;
    CHECK(!Restore(roundtrip, copy) && copy.fields[0].value == 13);
    printf("PASS VM-05 stable IDs 7,17 roundtrip and atomic rejection\n");
    return true;
}
#undef CHECK
#endif // !defined(NOVA_SCRIPT_RELOAD_TEST_MAIN)

#if defined(NOVA_TEST_SCRIPT_RELOAD) || defined(NOVA_SCRIPT_RELOAD_TEST_MAIN)
#include "reload/reload.hpp"
#include "reflection.hpp"

#include <stdio.h>
#include <string.h>

namespace nova::reload_hardening_tests {
namespace {

struct CheckState {
    uint32_t checks = 0;
    uint32_t failures = 0;

    bool Check(bool condition, const char* expr, int line) noexcept {
        ++checks;
        if (!condition) {
            ++failures;
            fprintf(stderr, "FAIL reload-hardening line=%d: %s\n", line, expr);
        }
        return condition;
    }
};

#define REL_CHECK(cond) state.Check(static_cast<bool>(cond), #cond, __LINE__)

struct FaultAllocatorGate {
    AllocatorContext backing{};
    uint32_t failAfter = 0;
    bool armed = false;
    uint32_t injectedFailures = 0;

    void Arm(uint32_t succeedBeforeFail) noexcept {
        failAfter = succeedBeforeFail;
        armed = true;
        injectedFailures = 0;
    }

    void Disarm() noexcept { armed = false; }

    AllocatorContext Context() noexcept {
        return AllocatorContext{
            this,
            [](void* ctx, size_t bytes, size_t alignment) noexcept -> void* {
                auto* gate = static_cast<FaultAllocatorGate*>(ctx);
                if (gate->armed) {
                    if (gate->failAfter == 0u) {
                        ++gate->injectedFailures;
                        return nullptr;
                    }
                    --gate->failAfter;
                }
                return gate->backing.AllocateRaw(bytes, alignment);
            },
            [](void* ctx, void* ptr, size_t bytes, size_t alignment) noexcept -> bool {
                return static_cast<FaultAllocatorGate*>(ctx)->backing.DeallocateRaw(ptr, bytes, alignment);
            },
            NextAllocatorInstanceId(),
        };
    }
};

constexpr reload::MethodSignature kClickSig{1u, VariantType::Int64, VariantType::Int64};
constexpr reload::MethodSignature kEventSig{2u, VariantType::Int64, VariantType::Int64};
constexpr uint64_t kScoreId = 7u;
constexpr uint64_t kSignalId = 8u;
constexpr uint64_t kComboId = 9u;

bool Contains(const char* haystack, const char* needle) noexcept {
    return haystack != nullptr && needle != nullptr && strstr(haystack, needle) != nullptr;
}

bool ModulesMatch(Span<const reload::ModuleId> actual, const reload::ModuleId* expected, size_t count) noexcept {
    if (actual.Size() != count) {
        return false;
    }
    for (size_t i = 0; i < count; ++i) {
        if (actual.Data()[i] != expected[i]) {
            return false;
        }
    }
    return true;
}

bool ProgramsMatch(Span<const reload::ProgramId> actual, const reload::ProgramId* expected, size_t count) noexcept {
    if (actual.Size() != count) {
        return false;
    }
    for (size_t i = 0; i < count; ++i) {
        if (actual.Data()[i] != expected[i]) {
            return false;
        }
    }
    return true;
}

bool MakeSchema(AllocatorContext allocator, TypeGUID typeGuid, bool includeCombo, reload::StateSchema& out) noexcept {
    ClassDB db(allocator);
    TypeInfo info;
    info.typeGuid = typeGuid;
    auto typeName = db.InternName(includeCombo ? StringView("HardeningV2") : StringView("HardeningV1"));
    if (!typeName) {
        return false;
    }
    info.name = typeName.Value();
    info.schemaVersion = includeCombo ? 2u : 1u;
    info.size = 32;
    info.alignment = 8;
    info.properties = Array<PropertyInfo>(db.Allocator());
    const PropertyFlags flags = PropertyFlags::Readable | PropertyFlags::Writable | PropertyFlags::Save |
                                PropertyFlags::Observe;

    auto addProp = [&](uint64_t id, const char* name, int64_t defVal) noexcept -> bool {
        auto interned = db.InternName(StringView(name));
        if (!interned) {
            return false;
        }
        PropertyInfo prop;
        prop.stableFieldId = id;
        prop.name = interned.Value();
        prop.variantType = VariantType::Int64;
        prop.flags = flags;
        prop.defaultValue = Variant::FromInt64(defVal);
        return info.properties.Reserve(info.properties.Size() + 1) && info.properties.TryPushBack(prop);
    };

    if (includeCombo && !addProp(kComboId, "combo", 1)) {
        return false;
    }
    if (!addProp(kScoreId, "score", 0) || !addProp(kSignalId, "signal", 0)) {
        return false;
    }
    if (!db.RegisterType(info).IsOk()) {
        return false;
    }
    reload::ReloadDiagnostic diag{};
    auto built = reload::BuildStateSchemaFromType(allocator, db, typeGuid, &diag);
    if (!built) {
        return false;
    }
    out = std::move(built.Value());
    return true;
}

struct ProgCounters {
    uint32_t created = 0;
    uint32_t destroyed = 0;
    uint32_t binds = 0;
    uint32_t clicks = 0;
    uint32_t signals = 0;
};

class HardeningProgram final : public reload::IReloadProgram {
public:
    HardeningProgram(reload::ProgramId id, const reload::StateSchema& schema, int64_t delta, bool failBind,
                     bool supportEvent, ProgCounters* counters) noexcept
        : m_id(id), m_schema(&schema), m_delta(delta), m_failBind(failBind), m_supportEvent(supportEvent),
          m_counters(counters) {
        if (m_counters != nullptr) {
            ++m_counters->created;
        }
    }

    ~HardeningProgram() override {
        if (m_counters != nullptr) {
            ++m_counters->destroyed;
        }
    }

    reload::ProgramId Id() const noexcept override { return m_id; }
    const reload::StateSchema& Schema() const noexcept override { return *m_schema; }

    bool SupportsMethod(const reload::MethodSignature& signature) const noexcept override {
        if (signature.argument != VariantType::Int64 || signature.result != VariantType::Int64) {
            return false;
        }
        if (signature.method == kClickSig.method) {
            return true;
        }
        return signature.method == kEventSig.method && m_supportEvent;
    }

    Result<void> Bind(reload::ReloadDiagnostic& diagnostic) noexcept override {
        (void)diagnostic;
        if (m_counters != nullptr) {
            ++m_counters->binds;
        }
        if (m_failBind) {
            return Result<void>::Failure(
                Error{ErrorCode::CompileFailed, StringView("HardeningProgram"), StringView("injected bind fail"), 0});
        }
        return Result<void>::Success();
    }

    Result<int32_t> Invoke(reload::StateInstance& state, const reload::MethodSignature& signature, int32_t argument,
                           reload::ReloadDiagnostic& diagnostic) noexcept override {
        if (!SupportsMethod(signature)) {
            return Result<int32_t>::Failure(Error{ErrorCode::IncompatibleContent, StringView("HardeningProgram"),
                                                  StringView("unsupported method"), 0});
        }
        const uint64_t fieldId = signature.method == kClickSig.method ? kScoreId : kSignalId;
        const Variant* cur = state.Find(fieldId);
        int64_t val = 0;
        if (cur == nullptr || !cur->TryGetInt64(val)) {
            return Result<int32_t>::Failure(
                Error{ErrorCode::InvalidState, StringView("HardeningProgram"), StringView("missing field"), 0});
        }
        val += signature.method == kClickSig.method ? m_delta : static_cast<int64_t>(argument);
        auto setRes = state.Set(fieldId, Variant::FromInt64(val), &diagnostic);
        if (!setRes) {
            return setRes.GetError();
        }
        if (m_counters != nullptr) {
            if (signature.method == kClickSig.method) {
                ++m_counters->clicks;
            } else {
                ++m_counters->signals;
            }
        }
        return Result<int32_t>::Success(static_cast<int32_t>(val));
    }

private:
    reload::ProgramId m_id = 0;
    const reload::StateSchema* m_schema = nullptr;
    int64_t m_delta = 1;
    bool m_failBind = false;
    bool m_supportEvent = true;
    ProgCounters* m_counters = nullptr;
};

struct ProgSpec {
    reload::ProgramId id = 0;
    const reload::StateSchema* schema = nullptr;
    int64_t delta = 1;
    bool failBind = false;
    bool supportEvent = true;
    ProgCounters* counters = nullptr;
};

struct HarnessFactory {
    FixedArray<ProgSpec, 8> specs{};
    uint32_t count = 0;
    uint32_t prepareCalls = 0;

    void Set(reload::ProgramId id, const reload::StateSchema* schema, int64_t delta, bool failBind, bool supportEvent,
             ProgCounters* counters) noexcept {
        for (uint32_t i = 0; i < count; ++i) {
            if (specs[i].id == id) {
                specs[i] = ProgSpec{id, schema, delta, failBind, supportEvent, counters};
                return;
            }
        }
        if (count < specs.Size()) {
            specs[count++] = ProgSpec{id, schema, delta, failBind, supportEvent, counters};
        }
    }

    static Result<Unique<reload::IReloadProgram>> Prepare(void* ctx, reload::ProgramId id, uint64_t candidateVersion,
                                                          reload::ReloadDiagnostic& diagnostic) noexcept {
        (void)candidateVersion;
        (void)diagnostic;
        auto* self = static_cast<HarnessFactory*>(ctx);
        if (self == nullptr) {
            return Result<Unique<reload::IReloadProgram>>::Failure(
                Error{ErrorCode::InvalidState, StringView("Factory"), StringView("null factory"), 0});
        }
        ++self->prepareCalls;
        for (uint32_t i = 0; i < self->count; ++i) {
            if (self->specs[i].id == id) {
                const ProgSpec& s = self->specs[i];
                auto* raw = new HardeningProgram(id, *s.schema, s.delta, s.failBind, s.supportEvent, s.counters);
                Unique<reload::IReloadProgram> ptr(
                    raw, [](reload::IReloadProgram* p, void*) noexcept { delete p; }, nullptr);
                return Result<Unique<reload::IReloadProgram>>::Success(std::move(ptr));
            }
        }
        return Result<Unique<reload::IReloadProgram>>::Failure(
            Error{ErrorCode::NotFound, StringView("Factory"), StringView("spec not found"), 0});
    }

    reload::ProgramFactory Make() noexcept { return reload::ProgramFactory{this, &HarnessFactory::Prepare}; }
};

bool RegisterProg(reload::ReloadSession& session, reload::ProgramId id, const reload::StateSchema& schema,
                  int64_t delta, ProgCounters* counters) noexcept {
    auto* raw = new HardeningProgram(id, schema, delta, false, true, counters);
    Unique<reload::IReloadProgram> ptr(raw, [](reload::IReloadProgram* p, void*) noexcept { delete p; }, nullptr);
    reload::ReloadDiagnostic diag{};
    return session.RegisterProgram(std::move(ptr), &diag).IsOk();
}

int64_t ReadField(const reload::StateInstance* state, uint64_t fieldId, int64_t fallback = -999999) noexcept {
    if (state == nullptr) {
        return fallback;
    }
    const Variant* v = state->Find(fieldId);
    int64_t out = fallback;
    return (v != nullptr && v->TryGetInt64(out)) ? out : fallback;
}

bool TestCyclesAndDuplicates(CheckState& state, AllocatorContext allocator) noexcept {
    reload::ReloadDiagnostic diag{};

    // 1. Self-dependency cycle.
    {
        reload::DependencyGraph g(allocator);
        const reload::ModuleId selfImp[] = {10u};
        REL_CHECK(g.AddModule(10u, 100u, StringView("res://self.das"), {selfImp, 1}, {}, {}, &diag).IsOk());
        REL_CHECK(diag.IsOk());
        REL_CHECK(g.Validate(&diag).Code() == ErrorCode::CyclicDependency);
        REL_CHECK(diag.phase == reload::ReloadPhase::Graph && diag.module == 10u);
        REL_CHECK(Contains(diag.detail, "self dependency module=10"));
        const reload::ModuleId changed[] = {10u};
        REL_CHECK(g.ComputeChangeClosure({changed, 1}, &diag).Code() == ErrorCode::CyclicDependency);
        REL_CHECK(g.ComputeTopologicalOrder(&diag).Code() == ErrorCode::CyclicDependency);
    }

    // 2. 3-node cycle tested in two different AddModule registration orders -> deterministic diagnostic.
    {
        reload::ReloadDiagnostic diagOrderA{};
        reload::ReloadDiagnostic diagOrderB{};
        const reload::ModuleId imp10[] = {10u};
        const reload::ModuleId imp20[] = {20u};
        const reload::ModuleId imp30[] = {30u};
        {
            reload::DependencyGraph gA(allocator);
            REL_CHECK(gA.AddModule(10u, 100u, StringView("res://c10.das"), {imp20, 1}, {}, {}, &diag).IsOk());
            REL_CHECK(gA.AddModule(20u, 200u, StringView("res://c20.das"), {imp30, 1}, {}, {}, &diag).IsOk());
            REL_CHECK(gA.AddModule(30u, 300u, StringView("res://c30.das"), {imp10, 1}, {}, {}, &diag).IsOk());
            REL_CHECK(gA.AddModule(40u, 400u, StringView("res://ok40.das"), {}, {}, {}, &diag).IsOk());
            REL_CHECK(gA.AddModule(50u, 500u, StringView("res://tail50.das"), {imp10, 1}, {}, {}, &diag).IsOk());
            REL_CHECK(gA.Validate(&diagOrderA).Code() == ErrorCode::CyclicDependency);
            REL_CHECK(diagOrderA.phase == reload::ReloadPhase::Graph && Contains(diagOrderA.detail, "dependency cycle"));
            const reload::ModuleId changed[] = {40u};
            REL_CHECK(gA.ComputeChangeClosure({changed, 1}, &diag).Code() == ErrorCode::CyclicDependency);
            REL_CHECK(gA.ComputeTopologicalOrder(&diag).Code() == ErrorCode::CyclicDependency);
        }
        {
            reload::DependencyGraph gB(allocator);
            REL_CHECK(gB.AddModule(50u, 500u, StringView("res://tail50.das"), {imp10, 1}, {}, {}, &diag).IsOk());
            REL_CHECK(gB.AddModule(30u, 300u, StringView("res://c30.das"), {imp10, 1}, {}, {}, &diag).IsOk());
            REL_CHECK(gB.AddModule(40u, 400u, StringView("res://ok40.das"), {}, {}, {}, &diag).IsOk());
            REL_CHECK(gB.AddModule(20u, 200u, StringView("res://c20.das"), {imp30, 1}, {}, {}, &diag).IsOk());
            REL_CHECK(gB.AddModule(10u, 100u, StringView("res://c10.das"), {imp20, 1}, {}, {}, &diag).IsOk());
            REL_CHECK(gB.Validate(&diagOrderB).Code() == ErrorCode::CyclicDependency);
        }
        REL_CHECK(diagOrderA.module == diagOrderB.module);
        REL_CHECK(strcmp(diagOrderA.detail, diagOrderB.detail) == 0);
    }

    // 3. Duplicate edges, invalid/missing IDs, capacity, and stale diagnostic clearing.
    {
        reload::DependencyGraph g(allocator);
        REL_CHECK(g.AddModule(0u, 100u, StringView("res://bad.das"), {}, {}, {}, &diag).Code() ==
                  ErrorCode::InvalidArgument);
        REL_CHECK(g.AddModule(10u, 0u, StringView("res://bad.das"), {}, {}, {}, &diag).Code() ==
                  ErrorCode::InvalidArgument);
        REL_CHECK(g.AddModule(10u, 100u, StringView(), {}, {}, {}, &diag).Code() == ErrorCode::InvalidArgument);

        const reload::ModuleId zeroImp[] = {0u};
        REL_CHECK(g.AddModule(10u, 100u, StringView("res://bad.das"), {zeroImp, 1}, {}, {}, &diag).Code() ==
                  ErrorCode::InvalidArgument);
        const reload::ModuleId dupImp[] = {10u, 10u};
        REL_CHECK(g.AddModule(20u, 200u, StringView("res://dup.das"), {dupImp, 2}, {}, {}, &diag).Code() ==
                  ErrorCode::DuplicateKey);
        const StringView dupSym[] = {StringView("fn"), StringView("fn")};
        REL_CHECK(g.AddModule(20u, 200u, StringView("res://dupsym.das"), {}, {dupSym, 2}, {}, &diag).Code() ==
                  ErrorCode::DuplicateKey);
        const StringView emptySym[] = {StringView("")};
        REL_CHECK(g.AddModule(20u, 200u, StringView("res://emptysym.das"), {}, {}, {emptySym, 1}, &diag).Code() ==
                  ErrorCode::InvalidArgument);
        REL_CHECK(g.ModuleCount() == 0u);

        // Stale diagnostic must clear on subsequent success.
        REL_CHECK(!diag.IsOk());
        REL_CHECK(g.AddModule(10u, 100u, StringView("res://ok.das"), {}, {}, {}, &diag).IsOk());
        REL_CHECK(diag.IsOk());
        REL_CHECK(g.AddModule(10u, 100u, StringView("res://dup_id.das"), {}, {}, {}, &diag).Code() ==
                  ErrorCode::AlreadyExists);
        REL_CHECK(g.ModuleCount() == 1u);

        // Empty / zero / unregistered changed modules.
        REL_CHECK(g.ComputeChangeClosure({}, &diag).Code() == ErrorCode::InvalidArgument);
        const reload::ModuleId zeroChanged[] = {0u};
        REL_CHECK(g.ComputeChangeClosure({zeroChanged, 1}, &diag).Code() == ErrorCode::InvalidArgument);
        const reload::ModuleId missingChanged[] = {999u};
        REL_CHECK(g.ComputeChangeClosure({missingChanged, 1}, &diag).Code() == ErrorCode::MissingDependency);
        REL_CHECK(diag.module == 999u && Contains(diag.detail, "changed module not registered=999"));

        // Successful Validate clears stale diagnostic.
        REL_CHECK(g.Validate(&diag).IsOk());
        REL_CHECK(diag.IsOk());

        // Fill to exact kMaxModules and verify kMaxModules + 1 fails with OutOfCapacity.
        for (uint32_t id = 11u; id < 10u + reload::DependencyGraph::kMaxModules; ++id) {
            REL_CHECK(g.AddModule(id, 100u + id, StringView("res://fill.das"), {}, {}, {}, &diag).IsOk());
        }
        REL_CHECK(g.ModuleCount() == reload::DependencyGraph::kMaxModules);
        REL_CHECK(g.AddModule(999u, 999u, StringView("res://overflow.das"), {}, {}, {}, &diag).Code() ==
                  ErrorCode::OutOfCapacity);
        REL_CHECK(g.ModuleCount() == reload::DependencyGraph::kMaxModules);
        REL_CHECK(g.Validate(&diag).IsOk());
    }

    printf("PASS REL-HARDEN-01 self_cycle=1 cycle3_det=1 dup_edges=1 invalid_ids=1 capacity=64\n");
    return state.failures == 0;
}

bool TestDiamondTopologicalOrder(CheckState& state, AllocatorContext allocator) noexcept {
    // Inverted numeric IDs: Base D=100 (P400), Left B=20 (P200), Right C=30 (P300),
    // Top A=10 (P100) imports B & C, plus unrelated U=50 (P500).
    // Naive numeric sort yields {10, 20, 30, 100}; true deterministic topological
    // reload order MUST yield {100, 20, 30, 10} and programs {400, 200, 300, 100}.
    const reload::ModuleId impD[] = {100u};
    const reload::ModuleId impBC[] = {20u, 30u};
    const reload::ModuleId impCB[] = {30u, 20u};
    const StringView symD[] = {StringView("base_sym")};
    const StringView symB[] = {StringView("left_sym")};
    const StringView symC[] = {StringView("right_sym")};
    const StringView reqBC[] = {StringView("left_sym"), StringView("right_sym")};
    const reload::ModuleId expectedDiamondMods[] = {100u, 20u, 30u, 10u};
    const reload::ProgramId expectedDiamondProgs[] = {400u, 200u, 300u, 100u};
    const reload::ModuleId expectedFullTopo[] = {50u, 100u, 20u, 30u, 10u};

    for (uint32_t perm = 0; perm < 3; ++perm) {
        reload::DependencyGraph g(allocator);
        reload::ReloadDiagnostic diag{};
        if (perm == 0) {
            REL_CHECK(g.AddModule(10u, 100u, StringView("res://top.das"), {impBC, 2}, {}, {reqBC, 2}, &diag).IsOk());
            REL_CHECK(g.AddModule(20u, 200u, StringView("res://left.das"), {impD, 1}, {symB, 1}, {symD, 1}, &diag).IsOk());
            REL_CHECK(g.AddModule(30u, 300u, StringView("res://right.das"), {impD, 1}, {symC, 1}, {symD, 1}, &diag).IsOk());
            REL_CHECK(g.AddModule(100u, 400u, StringView("res://base.das"), {}, {symD, 1}, {}, &diag).IsOk());
            REL_CHECK(g.AddModule(50u, 500u, StringView("res://unrelated.das"), {}, {}, {}, &diag).IsOk());
        } else if (perm == 1) {
            REL_CHECK(g.AddModule(100u, 400u, StringView("res://base.das"), {}, {symD, 1}, {}, &diag).IsOk());
            REL_CHECK(g.AddModule(30u, 300u, StringView("res://right.das"), {impD, 1}, {symC, 1}, {symD, 1}, &diag).IsOk());
            REL_CHECK(g.AddModule(20u, 200u, StringView("res://left.das"), {impD, 1}, {symB, 1}, {symD, 1}, &diag).IsOk());
            REL_CHECK(g.AddModule(10u, 100u, StringView("res://top.das"), {impCB, 2}, {}, {reqBC, 2}, &diag).IsOk());
            REL_CHECK(g.AddModule(50u, 500u, StringView("res://unrelated.das"), {}, {}, {}, &diag).IsOk());
        } else {
            REL_CHECK(g.AddModule(50u, 500u, StringView("res://unrelated.das"), {}, {}, {}, &diag).IsOk());
            REL_CHECK(g.AddModule(30u, 300u, StringView("res://right.das"), {impD, 1}, {symC, 1}, {symD, 1}, &diag).IsOk());
            REL_CHECK(g.AddModule(10u, 100u, StringView("res://top.das"), {impCB, 2}, {}, {reqBC, 2}, &diag).IsOk());
            REL_CHECK(g.AddModule(100u, 400u, StringView("res://base.das"), {}, {symD, 1}, {}, &diag).IsOk());
            REL_CHECK(g.AddModule(20u, 200u, StringView("res://left.das"), {impD, 1}, {symB, 1}, {symD, 1}, &diag).IsOk());
        }

        const reload::ModuleId changedBase[] = {100u};
        auto closure = g.ComputeChangeClosure({changedBase, 1}, &diag);
        REL_CHECK(closure.IsOk() && diag.IsOk());
        if (closure) {
            REL_CHECK(ModulesMatch(closure.Value().modules.AsSpan(), expectedDiamondMods, 4));
            REL_CHECK(ProgramsMatch(closure.Value().programs.AsSpan(), expectedDiamondProgs, 4));
        }

        // Duplicate changed seed deduplicates cleanly and preserves topological order.
        const reload::ModuleId dupChangedLeft[] = {20u, 20u};
        auto leftClosure = g.ComputeChangeClosure({dupChangedLeft, 2}, &diag);
        REL_CHECK(leftClosure.IsOk());
        if (leftClosure) {
            const reload::ModuleId expMods[] = {20u, 10u};
            const reload::ProgramId expProgs[] = {200u, 100u};
            REL_CHECK(ModulesMatch(leftClosure.Value().modules.AsSpan(), expMods, 2));
            REL_CHECK(ProgramsMatch(leftClosure.Value().programs.AsSpan(), expProgs, 2));
        }

        auto fullTopo = g.ComputeTopologicalOrder(&diag);
        REL_CHECK(fullTopo.IsOk() && diag.IsOk());
        if (fullTopo) {
            REL_CHECK(ModulesMatch(fullTopo.Value().AsSpan(), expectedFullTopo, 5));
        }
    }

    printf("PASS REL-HARDEN-02 diamond_dag_topo=100,20,30,10 perms=3 programs=400,200,300,100\n");
    return state.failures == 0;
}

bool TestOomGraphAndSessionStaging(CheckState& state, HeapAllocator& heap) noexcept {
    FaultAllocatorGate gate{heap.Context()};
    const AllocatorContext faultAlloc = gate.Context();
    reload::ReloadDiagnostic diag{};

    // 1. OOM sweep during AddModule, ComputeTopologicalOrder, and ComputeChangeClosure.
    {
        reload::DependencyGraph g(faultAlloc);
        const reload::ModuleId impD[] = {100u};
        const StringView symD[] = {StringView("base_sym")};
        const StringView symB[] = {StringView("left_sym")};

        // Sweep every allocation point inside AddModule.
        uint32_t addOomHits = 0;
        for (uint32_t k = 0; k < 16; ++k) {
            gate.Arm(k);
            auto res = g.AddModule(100u, 400u, StringView("res://base.das"), {}, {symD, 1}, {}, &diag);
            gate.Disarm();
            if (res.IsOk()) {
                break;
            }
            REL_CHECK(res.Code() == ErrorCode::OutOfMemory && diag.phase == reload::ReloadPhase::Graph);
            REL_CHECK(g.ModuleCount() == 0u);
            ++addOomHits;
        }
        REL_CHECK(addOomHits >= 2u && g.ModuleCount() == 1u);
        REL_CHECK(g.AddModule(20u, 200u, StringView("res://left.das"), {impD, 1}, {symB, 1}, {symD, 1}, &diag).IsOk());

        // Sweep OOM during ComputeTopologicalOrder.
        uint32_t topoOomHits = 0;
        for (uint32_t k = 0; k < 8; ++k) {
            gate.Arm(k);
            auto res = g.ComputeTopologicalOrder(&diag);
            gate.Disarm();
            if (res.IsOk()) {
                const reload::ModuleId exp[] = {100u, 20u};
                REL_CHECK(ModulesMatch(res.Value().AsSpan(), exp, 2));
                break;
            }
            REL_CHECK(res.Code() == ErrorCode::OutOfMemory && diag.phase == reload::ReloadPhase::Graph);
            ++topoOomHits;
        }
        REL_CHECK(topoOomHits >= 1u);

        // Sweep OOM during ComputeChangeClosure (both modules & programs allocations).
        const reload::ModuleId changed[] = {100u};
        uint32_t closureOomHits = 0;
        for (uint32_t k = 0; k < 8; ++k) {
            gate.Arm(k);
            auto res = g.ComputeChangeClosure({changed, 1}, &diag);
            gate.Disarm();
            if (res.IsOk()) {
                const reload::ModuleId expM[] = {100u, 20u};
                const reload::ProgramId expP[] = {400u, 200u};
                REL_CHECK(ModulesMatch(res.Value().modules.AsSpan(), expM, 2));
                REL_CHECK(ProgramsMatch(res.Value().programs.AsSpan(), expP, 2));
                break;
            }
            REL_CHECK(res.Code() == ErrorCode::OutOfMemory && diag.phase == reload::ReloadPhase::Graph);
            ++closureOomHits;
        }
        REL_CHECK(closureOomHits >= 2u);
    }
    REL_CHECK(heap.ActiveCount() == 0u && heap.ActiveBytes() == 0u);

    // 2. OOM sweep during ReloadSession::PrepareFromClosure staging (closure + sorted +
    //    preparedPrograms + MigrateState + stagedStates + stagedSubscriptions).
    {
        reload::StateSchema schemaV1(heap.Context());
        reload::StateSchema schemaV2(heap.Context());
        REL_CHECK(MakeSchema(heap.Context(), 5001u, false, schemaV1));
        REL_CHECK(MakeSchema(heap.Context(), 5001u, true, schemaV2));

        reload::DependencyGraph g(heap.Context());
        const reload::ModuleId imp100[] = {100u};
        REL_CHECK(g.AddModule(100u, 400u, StringView("res://base.das"), {}, {}, {}, &diag).IsOk());
        REL_CHECK(g.AddModule(20u, 200u, StringView("res://left.das"), {imp100, 1}, {}, {}, &diag).IsOk());

        ProgCounters old400{}, old200{};
        reload::ReloadSession session(faultAlloc);
        REL_CHECK(RegisterProg(session, 400u, schemaV1, 10, &old400));
        REL_CHECK(RegisterProg(session, 200u, schemaV1, 10, &old200));
        auto h400 = session.CreateInstance(400u, &diag);
        auto h200 = session.CreateInstance(200u, &diag);
        REL_CHECK(h400.IsOk() && h200.IsOk());
        auto sub400 = session.ConnectCallback(700u, h400.Value(), kEventSig, &diag);
        auto sub200 = session.ConnectCallback(700u, h200.Value(), kEventSig, &diag);
        REL_CHECK(sub400.IsOk() && sub200.IsOk());
        REL_CHECK(session.Call(h400.Value(), kClickSig, 0, &diag).Value() == 10);
        REL_CHECK(session.DispatchCallback(700u, 3, &diag).Value() == 2u);

        const reload::ModuleId changed[] = {100u};
        uint32_t sessionOomHits = 0;
        for (uint32_t k = 0; k < 32; ++k) {
            ProgCounters cand400{}, cand200{};
            HarnessFactory factory{};
            factory.Set(400u, &schemaV2, 25, false, true, &cand400);
            factory.Set(200u, &schemaV2, 25, false, true, &cand200);
            gate.Arm(k);
            auto prep = session.PrepareFromClosure(g, {changed, 1}, factory.Make(), &diag);
            gate.Disarm();
            if (prep.IsOk()) {
                // Verify PreparedBatchGuard cancels cleanly if interrupted before commit.
                reload::PreparedBatchGuard guard(session);
                REL_CHECK(guard.Active() && session.HasPrepared() && session.PreparedProgramCount() == 2u);
                break;
            }
            REL_CHECK(prep.Code() == ErrorCode::OutOfMemory);
            REL_CHECK(!session.HasPrepared() && session.PreparedProgramCount() == 0u);
            REL_CHECK(session.ProgramVersion(400u) == 1u && session.ProgramVersion(200u) == 1u);
            REL_CHECK(cand400.created == cand400.destroyed && cand200.created == cand200.destroyed);
            REL_CHECK(ReadField(session.InstanceState(h400.Value()), kScoreId) == 10);
            REL_CHECK(ReadField(session.InstanceState(h400.Value()), kSignalId) == 3);
            REL_CHECK(session.InstanceState(h400.Value())->Find(kComboId) == nullptr);
            REL_CHECK(session.IsCallbackActive(sub400.Value()) && session.IsCallbackActive(sub200.Value()));
            ++sessionOomHits;
        }
        REL_CHECK(sessionOomHits >= 3u);
        // Guard went out of scope -> cancelled cleanly; old programs & subscriptions untouched!
        REL_CHECK(!session.HasPrepared() && session.CanceledBatchCount() == 1u);
        REL_CHECK(session.IsCallbackActive(sub400.Value()) && session.IsCallbackActive(sub200.Value()));
        REL_CHECK(session.DispatchCallback(700u, 4, &diag).Value() == 2u);
        REL_CHECK(ReadField(session.InstanceState(h400.Value()), kSignalId) == 7);
        REL_CHECK(old400.signals == 2u && old200.signals == 2u);
    }
    REL_CHECK(heap.ActiveCount() == 0u && heap.ActiveBytes() == 0u);

    printf("PASS REL-HARDEN-03 oom_graph_and_session_staging_rollback leaks=0\n");
    return state.failures == 0;
}

bool TestInterruptedSessionAndRepeatedCycles(CheckState& state, HeapAllocator& heap) noexcept {
    const AllocatorContext alloc = heap.Context();
    reload::ReloadDiagnostic diag{};
    ProgCounters cInit[4]{};
    ProgCounters cCycles[26][4]{};
    {
        reload::StateSchema schemaV1(alloc);
        reload::StateSchema schemaV2(alloc);
        REL_CHECK(MakeSchema(alloc, 6001u, false, schemaV1));
        REL_CHECK(MakeSchema(alloc, 6001u, true, schemaV2));

        // Diamond DAG across 4 programs.
        reload::DependencyGraph graph(alloc);
        const reload::ModuleId impD[] = {100u};
        const reload::ModuleId impBC[] = {20u, 30u};
        REL_CHECK(graph.AddModule(100u, 400u, StringView("res://d.das"), {}, {}, {}, &diag).IsOk());
        REL_CHECK(graph.AddModule(20u, 200u, StringView("res://b.das"), {impD, 1}, {}, {}, &diag).IsOk());
        REL_CHECK(graph.AddModule(30u, 300u, StringView("res://c.das"), {impD, 1}, {}, {}, &diag).IsOk());
        REL_CHECK(graph.AddModule(10u, 100u, StringView("res://a.das"), {impBC, 2}, {}, {}, &diag).IsOk());

        reload::ReloadSession session(alloc);
        const reload::ProgramId progs[4] = {400u, 200u, 300u, 100u};
        reload::InstanceHandle handles[4]{};
        uint64_t subIds[4]{};
        for (size_t i = 0; i < 4; ++i) {
            REL_CHECK(RegisterProg(session, progs[i], schemaV1, 5, &cInit[i]));
            auto h = session.CreateInstance(progs[i], &diag);
            REL_CHECK(h.IsOk());
            handles[i] = h.Value();
            auto s = session.ConnectCallback(900u, handles[i], kEventSig, &diag);
            REL_CHECK(s.IsOk());
            subIds[i] = s.Value();
        }
        REL_CHECK(session.ActiveCallbackCount() == 4u);

        // Interrupted workflow via PreparedBatchGuard: in-flight lease blocks Commit,
        // scope exits early -> automatic rollback leaves live versions & callbacks intact.
        const reload::ModuleId changedD[] = {100u};
        ProgCounters cAbort[4]{};
        {
            HarnessFactory fac{};
            for (size_t i = 0; i < 4; ++i) {
                fac.Set(progs[i], &schemaV2, 100, false, true, &cAbort[i]);
            }
            REL_CHECK(session.PrepareFromClosure(graph, {changedD, 1}, fac.Make(), &diag).IsOk());
            reload::PreparedBatchGuard guard(session);
            REL_CHECK(guard.Active() && session.HasPrepared() && session.PreparedProgramCount() == 4u);
            // Concurrent second prepare is rejected without disturbing staged or live state.
            REL_CHECK(session.PrepareFromClosure(graph, {changedD, 1}, fac.Make(), &diag).Code() ==
                      ErrorCode::InvalidState);
            reload::CallLease lease;
            REL_CHECK(session.BeginCall(handles[0], lease, &diag).IsOk());
            REL_CHECK(guard.Commit(1u, &diag).Code() == ErrorCode::InvalidState);
            REL_CHECK(guard.Active()); // Failed commit keeps guard armed.
            lease.End();
            // Scope exits here without committing -> guard cancels prepared batch!
        }
        REL_CHECK(!session.HasPrepared() && session.PreparedProgramCount() == 0u);
        REL_CHECK(session.CanceledBatchCount() == 1u);
        for (size_t i = 0; i < 4; ++i) {
            REL_CHECK(session.ProgramVersion(progs[i]) == 1u);
            REL_CHECK(session.IsCallbackActive(subIds[i]));
            REL_CHECK(cAbort[i].created == 1u && cAbort[i].destroyed == 1u && cAbort[i].clicks == 0u);
        }
        REL_CHECK(session.DispatchCallback(900u, 2, &diag).Value() == 4u);
        for (size_t i = 0; i < 4; ++i) {
            REL_CHECK(ReadField(session.InstanceState(handles[i]), kSignalId) == 2);
            REL_CHECK(cInit[i].signals == 1u);
        }

        // 25 repeated reload cycles alternating schemas/deltas with injected failures & cancellations.
        uint64_t expectedVersion = 1u;
        uint64_t expectedTick = 0u;
        int64_t expectedScore = 0;
        int64_t expectedSignal = 2;
        for (uint32_t cycle = 1; cycle <= 25u; ++cycle) {
            // Alternate bind failure before the successful reload on odd cycles.
            if ((cycle & 1u) != 0u) {
                ProgCounters cBad[4]{};
                HarnessFactory badFac{};
                for (size_t i = 0; i < 4; ++i) {
                    badFac.Set(progs[i], &schemaV2, 10, i == 3, true, &cBad[i]);
                }
                REL_CHECK(session.PrepareFromClosure(graph, {changedD, 1}, badFac.Make(), &diag).Code() ==
                          ErrorCode::CompileFailed);
                REL_CHECK(!session.HasPrepared());
                for (size_t i = 0; i < 4; ++i) {
                    REL_CHECK(cBad[i].created == cBad[i].destroyed);
                    REL_CHECK(session.ProgramVersion(progs[i]) == expectedVersion);
                    REL_CHECK(session.IsCallbackActive(subIds[i]));
                }
            } else {
                // Explicit cancel on even cycles.
                ProgCounters cCancel[4]{};
                HarnessFactory cancelFac{};
                for (size_t i = 0; i < 4; ++i) {
                    cancelFac.Set(progs[i], &schemaV2, 10, false, true, &cCancel[i]);
                }
                REL_CHECK(session.PrepareFromClosure(graph, {changedD, 1}, cancelFac.Make(), &diag).IsOk());
                session.CancelPrepared();
                REL_CHECK(!session.HasPrepared());
                for (size_t i = 0; i < 4; ++i) {
                    REL_CHECK(cCancel[i].created == 1u && cCancel[i].destroyed == 1u);
                }
            }

            // Successful diamond reload via PreparedBatchGuard::Commit.
            ProgCounters* cCycle = cCycles[cycle];
            HarnessFactory okFac{};
            const int64_t stepDelta = static_cast<int64_t>(cycle);
            for (size_t i = 0; i < 4; ++i) {
                okFac.Set(progs[i], &schemaV2, stepDelta, false, true, &cCycle[i]);
            }
            REL_CHECK(session.PrepareFromClosure(graph, {changedD, 1}, okFac.Make(), &diag).IsOk());
            reload::PreparedBatchGuard guard(session);
            REL_CHECK(guard.Active());
            const uint64_t prevCancels = session.CanceledBatchCount();
            ++expectedTick;
            REL_CHECK(guard.Commit(expectedTick, &diag).IsOk());
            REL_CHECK(!guard.Active() && !session.HasPrepared());
            REL_CHECK(session.CanceledBatchCount() == prevCancels);
            ++expectedVersion;

            // Verify old subscriptions were revoked and replaced cleanly.
            for (size_t i = 0; i < 4; ++i) {
                REL_CHECK(session.ProgramVersion(progs[i]) == expectedVersion);
                REL_CHECK(!session.IsCallbackActive(subIds[i]));
                const uint64_t nextSub = session.ActiveCallbackId(900u, handles[i], kEventSig.method);
                REL_CHECK(nextSub != 0u && nextSub != subIds[i] && session.IsCallbackActive(nextSub));
                subIds[i] = nextSub;
            }
            REL_CHECK(session.ActiveCallbackCount() == 4u);

            // Execute calls & callback dispatch on the newly committed programs.
            REL_CHECK(session.BeginTick(&diag).IsOk());
            expectedScore += stepDelta;
            for (size_t i = 0; i < 4; ++i) {
                auto r = session.Call(handles[i], kClickSig, 0, &diag);
                REL_CHECK(r.IsOk() && r.Value() == static_cast<int32_t>(expectedScore));
                REL_CHECK(ReadField(session.InstanceState(handles[i]), kComboId) == 1);
            }
            REL_CHECK(session.DispatchCallback(900u, 1, &diag).Value() == 4u);
            ++expectedSignal;
            for (size_t i = 0; i < 4; ++i) {
                REL_CHECK(ReadField(session.InstanceState(handles[i]), kSignalId) == expectedSignal);
            }
            REL_CHECK(session.EndTick(&diag).IsOk());
            ++expectedTick;
        }
        REL_CHECK(session.ProgramVersion(400u) == 26u && session.ProgramVersion(100u) == 26u);
        REL_CHECK(session.RevokedCallbackCount() == 100u);
    }
    for (size_t i = 0; i < 4; ++i) {
        REL_CHECK(cInit[i].created == 1u && cInit[i].destroyed == 1u);
        for (uint32_t cycle = 1; cycle <= 25u; ++cycle) {
            REL_CHECK(cCycles[cycle][i].created == 1u && cCycles[cycle][i].destroyed == 1u);
        }
    }
    REL_CHECK(heap.ActiveCount() == 0u && heap.ActiveBytes() == 0u);
    printf("PASS REL-HARDEN-04 interrupted_guard=1 repeated_cycles=25 revoked=100 leaks=0\n");
    return state.failures == 0;
}

bool TestReloadDiagnosticInvariants(CheckState& state) noexcept {
    const uint32_t failuresBefore = state.failures;
    // 1. Copy/move of ReloadDiagnostic must rebind error.message to destination's own detail buffer
    //    so destroying or mutating the source never leaves a dangling pointer.
    reload::ReloadDiagnostic copied{};
    reload::ReloadDiagnostic assigned{};
    reload::ReloadDiagnostic moved{};
    reload::ReloadDiagnostic moveAssigned{};
    {
        reload::ReloadDiagnostic src{};
        reload::SetDiagnostic(src, ErrorCode::VersionMismatch, reload::ReloadPhase::Migration,
                              StringView("schema version regression"), 400u, 100u, 7u, StringView("res://a.das"), 19u);
        REL_CHECK(!src.IsOk());
        REL_CHECK(src.error.message.Data() == src.detail);
        REL_CHECK(src.error.message == StringView("schema version regression"));
        REL_CHECK(src.error.position == 19u && src.program == 400u && src.module == 100u && src.fieldId == 7u);

        reload::ReloadDiagnostic tmpCopy(src);
        copied = tmpCopy;
        assigned = src;
        reload::ReloadDiagnostic tmpMove(std::move(tmpCopy));
        moved = std::move(tmpMove);
        moveAssigned = std::move(src);

        // Clobber source buffer before scope exit to catch any dangling alias.
        memset(src.detail, 'Z', sizeof(src.detail) - 1u);
        src.detail[sizeof(src.detail) - 1u] = '\0';
    }
    REL_CHECK(copied.error.message.Data() == copied.detail);
    REL_CHECK(copied.error.message == StringView("schema version regression"));
    REL_CHECK(assigned.error.message.Data() == assigned.detail);
    REL_CHECK(assigned.error.message == StringView("schema version regression"));
    REL_CHECK(moved.error.message.Data() == moved.detail);
    REL_CHECK(moved.error.message == StringView("schema version regression"));
    REL_CHECK(moveAssigned.error.message.Data() == moveAssigned.detail);
    REL_CHECK(moveAssigned.error.message == StringView("schema version regression"));

    // Self-copy and self-move preserve message binding.
    reload::ReloadDiagnostic* selfPtr = &copied;
    copied = *selfPtr;
    REL_CHECK(copied.error.message.Data() == copied.detail);
    REL_CHECK(copied.error.message == StringView("schema version regression"));

    // 2. Null-span, embedded NUL, aliasing own buffers, and bounded truncation.
    reload::ReloadDiagnostic edge{};
    reload::SetDiagnostic(edge, ErrorCode::InvalidArgument, reload::ReloadPhase::Prepare, StringView(nullptr, 32u), 1u,
                          2u, 3u, StringView(nullptr, 16u), 4u);
    REL_CHECK(edge.detail[0] == '\0' && edge.file[0] == '\0' && edge.error.message.IsEmpty());
    REL_CHECK(edge.error.message.Data() == edge.detail);

    const char nulMsg[] = {'o', 'k', '\0', 'x', 'y'};
    reload::SetDiagnostic(edge, ErrorCode::IncompatibleContent, reload::ReloadPhase::Binding,
                          StringView::FromBytes(nulMsg, sizeof(nulMsg)), 1u, 2u, 3u, StringView("res://f.das"), 9u);
    REL_CHECK(edge.error.message == StringView("ok") && edge.error.message.Size() == 2u);
    REL_CHECK(edge.detail[2] == '\0' && edge.detail[3] == '\0');

    // Aliasing edge.detail and edge.file as inputs to SetDiagnostic must not corrupt text.
    reload::SetDiagnostic(edge, ErrorCode::CompileFailed, reload::ReloadPhase::Prepare, StringView(edge.detail), 5u, 6u,
                          7u, StringView(edge.file), 11u);
    REL_CHECK(edge.error.message == StringView("ok") && strcmp(edge.file, "res://f.das") == 0);
    REL_CHECK(edge.error.message.Data() == edge.detail);

    // Overlong message and file truncate cleanly with NUL termination.
    char huge[512];
    memset(huge, 'A', sizeof(huge) - 1u);
    huge[sizeof(huge) - 1u] = '\0';
    reload::SetDiagnostic(edge, ErrorCode::OutOfCapacity, reload::ReloadPhase::Commit, StringView(huge, 500u), 0u, 0u,
                          0u, StringView(huge, 200u), 0u);
    REL_CHECK(strlen(edge.detail) == sizeof(edge.detail) - 1u);
    REL_CHECK(strlen(edge.file) == sizeof(edge.file) - 1u);
    REL_CHECK(edge.error.message.Size() == sizeof(edge.detail) - 1u);
    REL_CHECK(edge.error.message.Data() == edge.detail);

    // PhaseName & ClearDiagnostic invariants.
    REL_CHECK(strcmp(reload::PhaseName(reload::ReloadPhase::None), "None") == 0);
    REL_CHECK(strcmp(reload::PhaseName(reload::ReloadPhase::Instance), "Instance") == 0);
    REL_CHECK(strcmp(reload::PhaseName(static_cast<reload::ReloadPhase>(250u)), "Unknown") == 0);
    reload::ClearDiagnostic(edge);
    REL_CHECK(edge.IsOk() && edge.phase == reload::ReloadPhase::None && edge.detail[0] == '\0' && edge.file[0] == '\0');

    if (state.failures == failuresBefore) {
        printf("PASS REL-HARDEN-05 diag_copy_rebind=1 null_span=1 embedded_nul=1 truncation=1\n");
    }
    return state.failures == 0;
}

} // namespace

bool RunReloadHardeningTests(uint32_t& outChecks, uint32_t& outFailures) noexcept {
    HeapAllocator heap;
    CheckState state{};
    {
        const AllocatorContext alloc = heap.Context();
        (void)TestCyclesAndDuplicates(state, alloc);
        (void)TestDiamondTopologicalOrder(state, alloc);
    }
    REL_CHECK(heap.ActiveCount() == 0u && heap.ActiveBytes() == 0u);
    (void)TestOomGraphAndSessionStaging(state, heap);
    (void)TestInterruptedSessionAndRepeatedCycles(state, heap);
    (void)TestReloadDiagnosticInvariants(state);
    REL_CHECK(heap.ActiveCount() == 0u && heap.ActiveBytes() == 0u);
    outChecks = state.checks;
    outFailures = state.failures;
    return state.failures == 0 && heap.ActiveCount() == 0u && heap.ActiveBytes() == 0u;
}

} // namespace nova::reload_hardening_tests

#if defined(NOVA_SCRIPT_RELOAD_TEST_MAIN)
int main() {
    setvbuf(stdout, nullptr, _IONBF, 0);
    uint32_t checks = 0;
    uint32_t failures = 0;
    const bool ok = nova::reload_hardening_tests::RunReloadHardeningTests(checks, failures);
    printf("NOVA_SCRIPT_RELOAD_HARDENING checks=%u failures=%u leaks=%u\n", checks, failures, ok ? 0u : 1u);
    return ok ? 0 : 1;
}
#endif
#endif // defined(NOVA_TEST_SCRIPT_RELOAD) || defined(NOVA_SCRIPT_RELOAD_TEST_MAIN)
