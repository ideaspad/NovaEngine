#include "dascript_language.hpp"
#include "mock_language.hpp"
#include <stdio.h>
#include <string.h>

using namespace nova;
using namespace nova::script;
bool TestVM(ScriptServer&, WorldManager&);
#define CHECK(...) do { if (!(__VA_ARGS__)) { \
    fprintf(stderr, "FAIL at %d: %s [%u,%u] %s\n", __LINE__, #__VA_ARGS__, \
        diagnostic.error.position, diagnostic.column, diagnostic.detail); return false; } } while (false)

namespace {
constexpr const char* kV1 = R"(options gen2
require nova_host
[export]
def hit(var host : HostState; delta : int) : int {
    let score = read_field(host, 7) + 10
    write_field(host, 7, score)
    if (delta < 0) {
        panic("injected hit failure")
    }
    return score + owner_score(host)
}
)";
constexpr const char* kV2 = R"(options gen2
require nova_host
[export]
def hit(var host : HostState; delta : int) : int {
    let score = read_field(host, 7) + 20
    write_field(host, 7, score)
    return score + owner_score(host)
}
)";
constexpr const char* kInvalid[] = {
    "options gen2\nrequire nova_host\nvar forbidden : int = 2\n[export]\n"
    "def hit(var h : HostState; n : int) : int { return forbidden + n }\n",
    "options gen2\nrequire nova_host\n[init]\ndef bad() {}\n[export]\n"
    "def hit(var h : HostState; n : int) : int { return n }\n",
    "options gen2\nrequire nova_host\n[export]\ndef hit(var h : HostState; n : int) : int {\n"
    "    var x = n\n    unsafe {\n        var p = addr(x)\n        return *p\n    }\n}\n",
    "options gen2\nrequire fio\nrequire nova_host\n[export]\n"
    "def hit(var h : HostState; n : int) : int { return n }\n",
    "options gen2\noptions no_init = false\nrequire nova_host\n[export]\n"
    "def hit(var h : HostState; n : int) : int { return n }\n"
};
unsigned g_bindings = 0;
Result<void> RejectLast(const ScriptProgram&, EntityRef, const ScriptStateBlock&) noexcept {
    if (++g_bindings == 2) {
        return Fail(ErrorCode::InvalidState, "last binding");
    }
    return {};
}

bool Run(HeapAllocator& heap) {
    DaScriptLanguage language(heap.Context());
    ScriptServer server;
    WorldManager worlds(heap.Context(), 442, (1ULL << 32) + 1);
    ScriptDiagnostic diagnostic{};
    CHECK(server.Register(language));
    MockLanguage duplicateId(1);
    CHECK(server.Register(duplicateId).Code() == ErrorCode::AlreadyExists);
    CHECK(TestVM(server, worlds));
    auto key = worlds.Create();
    CHECK(key);
    ScriptGroup group(server, worlds, key.Value());
    ScriptAsset asset{11, 1, "res://score.das", kV1, {42, 1, {{7, 0, Observe | Save}}}};
    ScriptAsset candidate = asset;
    candidate.source = "options gen2\n[export]\ndef hit() : int { return 1 }\n";
    const auto baseline = heap.ActiveCount();
    CHECK(group.Load(candidate, diagnostic).Code() == ErrorCode::CompileFailed && heap.ActiveCount() == baseline);
    CHECK(group.Load(asset, diagnostic));
    auto* world = worlds.Find(key.Value());
    auto entity = world->Spawn({1, 1});
    auto second = world->Spawn({1, 2});
    CHECK(entity && second);
    EntityRef sender{key.Value(), entity.Value()};
    EntityRef receiver{key.Value(), second.Value()};
    auto slot = group.Attach(sender);
    auto other = group.Attach(receiver);
    CHECK(slot && other);
    auto* actor = group.Resolve(slot.Value());
    auto* peer = group.Resolve(other.Value());
    CHECK(actor && peer && &actor->Program() == &peer->Program());
    const auto* original = &actor->Program();
    auto hit = actor->Call(0, diagnostic);
    CHECK(hit && hit.Value() == 10 && peer->State().fields[0].value == 0);
    printf("PASS DVM-01 retry hit=%d\n", hit.Value());
    candidate.source = "options gen2\n[export]\ndef broken(\n";
    CHECK(group.Load(candidate, diagnostic).Code() == ErrorCode::CompileFailed);
    CHECK(&actor->Program() == original && actor->Program().version == 1 && actor->State().fields[0].value == 10);
    CHECK(language.LastDiagnostic().category == nova::dascript::DiagnosticCategory::Syntax &&
          language.LastDiagnostic().line > 0u && language.LastKnownGoodGeneration() == 1u);
    printf("PASS VM-02 shared version=1 after compilation failure\n");
    for (const char* source : kInvalid) {
        candidate.source = source;
        CHECK(group.Load(candidate, diagnostic).Code() == ErrorCode::CompileFailed);
        CHECK(diagnostic.error.code == ErrorCode::CompileFailed && diagnostic.detail[0]);
        CHECK(diagnostic.error.message != "entry binding" && &actor->Program() == original);
        printf("rejected %s line %u: %s\n", diagnostic.file, diagnostic.error.position, diagnostic.detail);
    }
    printf("PASS DVM-03 host allowed, globals/init/unsafe/fio/options rejected\n");
    CHECK(!peer->Call(-1, diagnostic));
    CHECK(diagnostic.error.position == 8 && strstr(diagnostic.detail, "injected hit failure") &&
          !strcmp(diagnostic.file, "res://score.das") && peer->State().fields[0].value == 0);
    CHECK(language.LastDiagnostic().category == nova::dascript::DiagnosticCategory::RuntimeException &&
          language.LastDiagnostic().line == 8u && language.LastDiagnostic().lastKnownGoodGeneration == 1u);
    auto retry = peer->Call(0, diagnostic);
    CHECK(retry && retry.Value() == 10 && diagnostic.error.IsOk());
    printf("PASS DVM-04 panic line=8 recovery=%d\n", retry.Value());
    CHECK(group.Connect(sender, 22, other.Value(), {}));
    candidate = asset;
    candidate.source = kV2;
    CHECK(group.Load(candidate, diagnostic, Migration::LogicOnly, RejectLast).Code() == ErrorCode::InvalidState);
    CHECK(g_bindings == 2 && &actor->Program() == original && &peer->Program() == original);
    CHECK(actor->State().fields[0].value == 10 && peer->State().fields[0].value == 10 && group.ConnectionCount() == 1);
    auto emit = group.Emit(sender, 22, Kind::Int32, 0, diagnostic);
    CHECK(emit && emit.Value() == 1 && peer->State().fields[0].value == 20);
    CHECK(group.Load(candidate, diagnostic) && actor->Program().version == 2);
    CHECK(actor->State().fields[0].value == 10 && peer->State().fields[0].value == 20);
    candidate.defaults = {42, 2, {{17, 3, Save}, {7, 0, Observe | Save}}};
    CHECK(group.Load(candidate, diagnostic).Code() == ErrorCode::VersionMismatch);
    CHECK(group.Load(candidate, diagnostic, Migration::AddDefaults));
    CHECK(actor->State().fields[0].value == 3 && actor->State().fields[1].value == 10);
    auto migrated = actor->Call(0, diagnostic);
    CHECK(migrated && migrated.Value() == 30 && peer->State().fields[1].value == 20);
    CHECK(group.Emit(sender, 22, Kind::Int32, 0, diagnostic) && peer->State().fields[1].value == 40);
    printf("PASS DVM-05 rollback=20 L1 and additive score=%d combo=3 peer=40\n", migrated.Value());
    CHECK(world->Destroy(receiver) && world->Commit());
    CHECK(peer->Call(1, diagnostic).Code() == ErrorCode::InvalidHandle);
    CHECK(worlds.Stop(key.Value()));
    auto newKey = worlds.Create();
    CHECK(newKey && newKey.Value() != key.Value());
    auto* replacement = worlds.Find(newKey.Value());
    auto fresh = replacement->Spawn({1, 1}, {77});
    CHECK(fresh && fresh.Value() == sender.local);
    ScriptGroup rebuilt(server, worlds, newKey.Value());
    CHECK(rebuilt.Load(asset, diagnostic));
    CHECK(rebuilt.Attach(sender).Code() == ErrorCode::InvalidHandle);
    CHECK(actor->Call(0, diagnostic).Code() == ErrorCode::InvalidHandle && actor->State().fields[1].value == 30);
    CHECK(replacement->Data(fresh.Value())->score == 77);
    auto bound = rebuilt.Attach({newKey.Value(), fresh.Value()});
    CHECK(bound);
    auto value = rebuilt.Resolve(bound.Value())->Call(0, diagnostic);
    CHECK(value && value.Value() == 87);
    printf("PASS DVM-02 replaced world same local handle host result=%d\n", value.Value());
    return true;
}
} // namespace

int main() {
    HeapAllocator heap;
    return Run(heap) && !heap.ActiveCount() ? 0 : 1;
}
