#include "dascript_language.hpp"
#include "mock_language.hpp"
#include <limits.h>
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
constexpr const char* kContractProbe = R"(options gen2
require nova_host
[export]
def hit(var host : HostState; delta : int) : int {
    if (delta == -100) {
        return read_field(host, 0)
    }
    if (delta == -101) {
        return read_field(host, -5)
    }
    if (delta == -102) {
        write_field(host, 7, 777)
        write_field(host, 999, 123)
        return 1
    }
    let cur = read_field(host, 7)
    write_field(host, 7, cur + 1)
    return delta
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

struct FaultAllocatorGate {
    AllocatorContext backing{};
    uint32_t failAfter = 0u;
    bool armed = false;
    uint32_t injectedFailures = 0u;

    void Arm(uint32_t succeedBeforeFail) noexcept {
        failAfter = succeedBeforeFail;
        armed = true;
        injectedFailures = 0u;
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

Result<void> RejectLast(const ScriptProgram&, EntityRef, const ScriptStateBlock&) noexcept {
    if (++g_bindings == 2) {
        return Fail(ErrorCode::InvalidState, "last binding");
    }
    return {};
}

bool TestInputAndBoundaryGuards(HeapAllocator& heap) {
    ScriptDiagnostic diagnostic{};
    const size_t baseCount = heap.ActiveCount();
    const size_t baseBytes = heap.ActiveBytes();
    {
        // 1. Invalid allocator must fail closed with InvalidState.
        DaScriptLanguage invalidLang(AllocatorContext{});
        ScriptAsset validAsset{101, 1, "res://score.das", kV1, {42, 1, {{7, 0, Observe | Save}}}};
        auto badAllocRes = invalidLang.Prepare(validAsset, 1u, PackWorld(1u, 1u), diagnostic);
        CHECK(badAllocRes.Code() == ErrorCode::InvalidState);
        CHECK(invalidLang.LastDiagnostic().category == nova::dascript::DiagnosticCategory::Internal);

        // 2. Invalid Prepare metadata and layout boundaries.
        DaScriptLanguage lang(heap.Context());
        const WorldKey world = PackWorld(1u, 1u);
        CHECK(lang.Prepare(validAsset, 0u, world, diagnostic).Code() == ErrorCode::InvalidArgument);
        CHECK(lang.LastDiagnostic().category == nova::dascript::DiagnosticCategory::InputValidation);
        CHECK(lang.Prepare(validAsset, 1u, 0u, diagnostic).Code() == ErrorCode::InvalidArgument);

        ScriptAsset badAsset = validAsset;
        badAsset.guid = 0u;
        CHECK(lang.Prepare(badAsset, 1u, world, diagnostic).Code() == ErrorCode::InvalidArgument);

        badAsset = validAsset;
        badAsset.language = 99u;
        CHECK(lang.Prepare(badAsset, 1u, world, diagnostic).Code() == ErrorCode::InvalidArgument);

        badAsset = validAsset;
        badAsset.defaults.typeGuid = 0u;
        CHECK(lang.Prepare(badAsset, 1u, world, diagnostic).Code() == ErrorCode::InvalidArgument);

        badAsset = validAsset;
        badAsset.defaults.count = kFields + 1u;
        CHECK(lang.Prepare(badAsset, 1u, world, diagnostic).Code() == ErrorCode::InvalidArgument);

        badAsset = validAsset;
        badAsset.defaults = {42, 2, {{7, 0, Save}, {7, 1, Save}}};
        CHECK(lang.Prepare(badAsset, 1u, world, diagnostic).Code() == ErrorCode::InvalidArgument);

        badAsset = validAsset;
        badAsset.defaults = {42, 1, {{0, 0, Save}}};
        CHECK(lang.Prepare(badAsset, 1u, world, diagnostic).Code() == ErrorCode::InvalidArgument);

        badAsset = validAsset;
        badAsset.defaults = {42, 1, {{7, 0, 0x80u}}};
        CHECK(lang.Prepare(badAsset, 1u, world, diagnostic).Code() == ErrorCode::InvalidArgument);

        // 3. Path validation: empty, missing prefix/suffix, embedded NUL, exact 127 vs 128 length boundary.
        const StringView badPaths[] = {
            StringView(),
            StringView(""),
            StringView("score.das"),
            StringView("/etc/score.das"),
            StringView("res://score.txt"),
            StringView("res://a\0b.das", 13u),
        };
        for (size_t i = 0; i < sizeof(badPaths) / sizeof(badPaths[0]); ++i) {
            badAsset = validAsset;
            badAsset.path = badPaths[i];
            CHECK(lang.Prepare(badAsset, 1u, world, diagnostic).Code() == ErrorCode::InvalidArgument);
            CHECK(lang.LastDiagnostic().category == nova::dascript::DiagnosticCategory::InputValidation);
        }

        // Exact path length boundary: 127 bytes succeeds, 128 bytes rejected.
        char path127[128]{};
        memcpy(path127, "res://", 6u);
        for (size_t i = 6u; i < 123u; ++i) {
            path127[i] = 'a';
        }
        memcpy(path127 + 123u, ".das", 4u);
        path127[127] = '\0';
        badAsset = validAsset;
        badAsset.path = StringView(path127, 127u);
        auto ok127 = lang.Prepare(badAsset, 1u, world, diagnostic);
        CHECK(ok127.IsOk());
        delete ok127.Value();

        char path128[129]{};
        memcpy(path128, "res://", 6u);
        for (size_t i = 6u; i < 124u; ++i) {
            path128[i] = 'a';
        }
        memcpy(path128 + 124u, ".das", 4u);
        path128[128] = '\0';
        badAsset = validAsset;
        badAsset.path = StringView(path128, 128u);
        CHECK(lang.Prepare(badAsset, 2u, world, diagnostic).Code() == ErrorCode::InvalidArgument);

        // 4. Source validation: empty, null, embedded NUL, oversized (> kMaxScriptSourceBytes).
        badAsset = validAsset;
        badAsset.source = StringView();
        CHECK(lang.Prepare(badAsset, 2u, world, diagnostic).Code() == ErrorCode::InvalidArgument);

        badAsset.source = StringView("");
        CHECK(lang.Prepare(badAsset, 2u, world, diagnostic).Code() == ErrorCode::InvalidArgument);

        badAsset.source = StringView("options gen2\0\n", 14u);
        CHECK(lang.Prepare(badAsset, 2u, world, diagnostic).Code() == ErrorCode::InvalidArgument);

        {
            const size_t oversizeLen = DaScriptLanguage::kMaxScriptSourceBytes + 1u;
            Array<char> huge(heap.Context());
            CHECK(huge.Reserve(oversizeLen));
            for (size_t i = 0; i < oversizeLen; ++i) {
                CHECK(huge.TryPushBack(' '));
            }
            badAsset.source = StringView(huge.Data(), huge.Size());
            CHECK(lang.Prepare(badAsset, 2u, world, diagnostic).Code() == ErrorCode::InvalidArgument);
            CHECK(lang.LastDiagnostic().category == nova::dascript::DiagnosticCategory::InputValidation);
        }

        // 5. Additional policy & binding rejections.
        const char* extraPolicy[] = {
            "options gen2\noptions persistent_heap = true\nrequire nova_host\n[export]\n"
            "def hit(var h : HostState; n : int) : int { return n }\n",
            "options gen2\noptions stack = 1048576\nrequire nova_host\n[export]\n"
            "def hit(var h : HostState; n : int) : int { return n }\n",
        };
        for (size_t i = 0; i < sizeof(extraPolicy) / sizeof(extraPolicy[0]); ++i) {
            badAsset = validAsset;
            badAsset.source = extraPolicy[i];
            CHECK(lang.Prepare(badAsset, 2u, world, diagnostic).Code() == ErrorCode::CompileFailed);
            CHECK(lang.LastDiagnostic().category == nova::dascript::DiagnosticCategory::Policy);
        }

        const char* badBindings[] = {
            "options gen2\nrequire nova_host\n[export]\n"
            "def hit(var h : HostState; n : int) : float { return float(n) }\n",
            "options gen2\nrequire nova_host\n[export]\n"
            "def hit(var h : HostState; n : int) : int { return n }\n[export]\n"
            "def hit(var h : HostState; n : float) : int { return int(n) }\n",
        };
        for (size_t i = 0; i < sizeof(badBindings) / sizeof(badBindings[0]); ++i) {
            badAsset = validAsset;
            badAsset.source = badBindings[i];
            CHECK(lang.Prepare(badAsset, 2u, world, diagnostic).Code() == ErrorCode::CompileFailed);
            CHECK(lang.LastDiagnostic().category == nova::dascript::DiagnosticCategory::Binding);
        }

        CHECK(lang.ActiveContextCount() == 0u);
        CHECK(lang.Shutdown().IsOk());
    }
    CHECK(heap.ActiveCount() == baseCount && heap.ActiveBytes() == baseBytes);
    printf("OK DVM-HARDEN-01 input_boundary=1 path127_vs_128=1 oversize=1 policy_binding=1\n");
    return true;
}

bool TestContextPoolAndShutdownGuards(HeapAllocator& heap) {
    ScriptDiagnostic diagnostic{};
    const size_t baseCount = heap.ActiveCount();
    const size_t baseBytes = heap.ActiveBytes();
    {
        DaScriptLanguage lang(heap.Context(), 1u, 2u);
        CHECK(lang.MaxActiveContexts() == 2u && lang.ActiveContextCount() == 0u);
        const WorldKey world = PackWorld(1u, 1u);
        const ScriptAsset asset{202, 1, "res://pool.das", kV1, {42, 1, {{7, 0, Observe | Save}}}};

        auto c1 = lang.Prepare(asset, 1u, world, diagnostic);
        CHECK(c1.IsOk() && lang.ActiveContextCount() == 1u);
        auto c2 = lang.Prepare(asset, 2u, world, diagnostic);
        CHECK(c2.IsOk() && lang.ActiveContextCount() == 2u);

        // 3rd active context exceeds maxActiveContexts=2 -> OutOfCapacity.
        auto c3 = lang.Prepare(asset, 3u, world, diagnostic);
        CHECK(c3.Code() == ErrorCode::OutOfCapacity);
        CHECK(lang.LastDiagnostic().category == nova::dascript::DiagnosticCategory::Capacity);
        CHECK(lang.ActiveContextCount() == 2u && lang.LastKnownGoodGeneration() == 2u);

        // Shutdown fails closed while any context remains alive.
        CHECK(lang.Shutdown().Code() == ErrorCode::InvalidState);
        delete c1.Value();
        CHECK(lang.ActiveContextCount() == 1u);
        CHECK(lang.Shutdown().Code() == ErrorCode::InvalidState);
        delete c2.Value();
        CHECK(lang.ActiveContextCount() == 0u);

        // Shutdown succeeds once all contexts are destroyed and resets cached generation/diagnostic.
        CHECK(lang.Shutdown().IsOk());
        CHECK(lang.LastKnownGoodGeneration() == 0u && lang.LastDiagnostic().IsOk());

        // Re-acquiring runtime lease after Shutdown works cleanly.
        auto c4 = lang.Prepare(asset, 1u, world, diagnostic);
        CHECK(c4.IsOk() && lang.ActiveContextCount() == 1u && lang.LastKnownGoodGeneration() == 1u);
        delete c4.Value();
        CHECK(lang.ActiveContextCount() == 0u && lang.Shutdown().IsOk());
    }
    CHECK(heap.ActiveCount() == baseCount && heap.ActiveBytes() == baseBytes);
    printf("OK DVM-HARDEN-02 context_pool_cap=2 shutdown_guard=1 lease_reacquire=1\n");
    return true;
}

bool TestOomInjectionAndAtomicRollback(HeapAllocator& heap) {
    ScriptDiagnostic diagnostic{};
    const size_t baseCount = heap.ActiveCount();
    const size_t baseBytes = heap.ActiveBytes();
    {
        FaultAllocatorGate gate{heap.Context()};
        const AllocatorContext faultAlloc = gate.Context();
        const WorldKey world = PackWorld(1u, 1u);
        const ScriptAsset asset{303, 1, "res://oom.das", kV1, {42, 1, {{7, 0, Observe | Save}}}};

        // 1. OOM inside DaScriptLanguage::Prepare (source copy allocation).
        {
            DaScriptLanguage lang(faultAlloc);
            gate.Arm(0u);
            auto res = lang.Prepare(asset, 1u, world, diagnostic);
            gate.Disarm();
            CHECK(res.Code() == ErrorCode::OutOfMemory);
            CHECK(gate.injectedFailures == 1u);
            CHECK(lang.ActiveContextCount() == 0u && lang.LastKnownGoodGeneration() == 0u);
            CHECK(lang.LastDiagnostic().category == nova::dascript::DiagnosticCategory::Capacity);

            // Recovery after OOM works cleanly.
            auto ok = lang.Prepare(asset, 1u, world, diagnostic);
            CHECK(ok.IsOk());
            delete ok.Value();
            CHECK(lang.Shutdown().IsOk());
        }

        // 2. OOM sweep during ScriptGroup::Load (initial load and live reload preserve state atomically).
        {
            DaScriptLanguage lang(heap.Context());
            ScriptServer server;
            CHECK(server.Register(lang).IsOk());
            WorldManager worlds(faultAlloc, 16u, (2ULL << 32) + 1u);
            auto key = worlds.Create();
            CHECK(key.IsOk());
            auto* sceneWorld = worlds.Find(key.Value());
            auto e1 = sceneWorld->Spawn({1, 1});
            CHECK(e1.IsOk());
            ScriptGroup group(server, worlds, key.Value());

            uint32_t initialOomHits = 0u;
            for (uint32_t k = 0u; k < 8u; ++k) {
                gate.Arm(k);
                auto res = group.Load(asset, diagnostic);
                gate.Disarm();
                if (res.IsOk()) {
                    break;
                }
                CHECK(res.Code() == ErrorCode::OutOfMemory);
                ++initialOomHits;
            }
            CHECK(initialOomHits >= 2u);

            auto slot = group.Attach({key.Value(), e1.Value()});
            CHECK(slot.IsOk());
            auto* inst = group.Resolve(slot.Value());
            CHECK(inst != nullptr);
            auto hit1 = inst->Call(0, diagnostic);
            CHECK(hit1.IsOk() && hit1.Value() == 10);

            ScriptAsset v2 = asset;
            v2.source = kV2;
            gate.Arm(0u);
            auto reloadOom = group.Load(v2, diagnostic);
            gate.Disarm();
            CHECK(reloadOom.Code() == ErrorCode::OutOfMemory);
            CHECK(inst->Program().version == 1u && inst->State().fields[0].value == 10);

            // Subsequent reload without OOM succeeds and preserves live state.
            CHECK(group.Load(v2, diagnostic).IsOk());
            CHECK(inst->Program().version == 2u && inst->State().fields[0].value == 10);
            auto hit2 = inst->Call(0, diagnostic);
            CHECK(hit2.IsOk() && hit2.Value() == 30);
        }
    }
    CHECK(heap.ActiveCount() == baseCount && heap.ActiveBytes() == baseBytes);
    printf("OK DVM-HARDEN-03 oom_prepare_and_group_rollback=1 leaks=0\n");
    return true;
}

#if NOVA_DASCRIPT_DEV_INSPECT
struct DevTestHarness {
    uint64_t tickNs = 1000u;
    uint32_t eventCount = 0u;
    nova::dascript::DevWatchEventKind events[32]{};

    static uint64_t Clock(void* user) noexcept {
        auto* self = static_cast<DevTestHarness*>(user);
        self->tickNs += 250u;
        return self->tickNs;
    }

    static void Watch(void* user, const nova::dascript::DevWatchEvent& ev) noexcept {
        auto* self = static_cast<DevTestHarness*>(user);
        if (self->eventCount < 32u) {
            self->events[self->eventCount++] = ev.kind;
        }
    }
};
#endif

bool RunDeterministicScenario(HeapAllocator& heap, ScriptSnapshot& outSnap, int32_t& outFinal,
                              char* outDiagLine, size_t outDiagCap) {
    ScriptDiagnostic diagnostic{};
    DaScriptLanguage lang(heap.Context());
    ScriptServer server;
    WorldManager worlds(heap.Context(), 16u, (3ULL << 32) + 1u);
    CHECK(server.Register(lang).IsOk());
    auto key = worlds.Create();
    CHECK(key.IsOk());
    auto* world = worlds.Find(key.Value());
    auto e1 = world->Spawn({2, 3}, {5});
    CHECK(e1.IsOk());
    ScriptGroup group(server, worlds, key.Value());
    ScriptAsset asset{404, 1, "res://det.das", kV1, {99, 1, {{7, 0, Observe | Save}}}};
    CHECK(group.Load(asset, diagnostic).IsOk());
    auto slot = group.Attach({key.Value(), e1.Value()});
    CHECK(slot.IsOk());
    auto* inst = group.Resolve(slot.Value());
    CHECK(inst != nullptr);
    auto r1 = inst->Call(0, diagnostic);
    CHECK(r1.IsOk() && r1.Value() == 15);
    CHECK(!inst->Call(-1, diagnostic).IsOk());
    (void)nova::dascript::FormatStructuredDiagnostic(lang.LastDiagnostic(), outDiagLine, outDiagCap);
    ScriptAsset v2 = asset;
    v2.source = kV2;
    v2.defaults = {99, 2, {{17, 4, Save}, {7, 0, Observe | Save}}};
    CHECK(group.Load(v2, diagnostic, Migration::AddDefaults).IsOk());
    auto r2 = inst->Call(0, diagnostic);
    CHECK(r2.IsOk() && r2.Value() == 35);
    outFinal = r2.Value();
    CHECK(Capture(inst->State(), outSnap).IsOk());
    return true;
}

bool TestRuntimeContractDevAndDeterminism(HeapAllocator& heap) {
    ScriptDiagnostic diagnostic{};
    const size_t baseCount = heap.ActiveCount();
    const size_t baseBytes = heap.ActiveBytes();
    {
        DaScriptLanguage lang(heap.Context());
        ScriptServer server;
        WorldManager worlds(heap.Context(), 16u, (4ULL << 32) + 1u);
        CHECK(server.Register(lang).IsOk());
        auto k1 = worlds.Create();
        auto k2 = worlds.Create();
        CHECK(k1.IsOk() && k2.IsOk());
        auto* w1 = worlds.Find(k1.Value());
        auto* w2 = worlds.Find(k2.Value());
        auto e1 = w1->Spawn({1, 1});
        auto e2 = w2->Spawn({1, 1});
        CHECK(e1.IsOk() && e2.IsOk());

        // 1. Runtime contract errors: zero/negative/unknown field IDs and atomic draft rollback.
        ScriptGroup group(server, worlds, k1.Value());
        ScriptAsset asset{505, 1, "res://contract.das", kContractProbe, {77, 1, {{7, 5, Observe | Save}}}};
        CHECK(group.Load(asset, diagnostic).IsOk());
        auto slot = group.Attach({k1.Value(), e1.Value()});
        CHECK(slot.IsOk());
        auto* inst = group.Resolve(slot.Value());
        CHECK(inst != nullptr);

        CHECK(inst->Call(-100, diagnostic).Code() == ErrorCode::InvalidArgument);
        CHECK(lang.LastDiagnostic().category == nova::dascript::DiagnosticCategory::RuntimeContract);
        CHECK(inst->Call(-101, diagnostic).Code() == ErrorCode::InvalidArgument);
        CHECK(lang.LastDiagnostic().category == nova::dascript::DiagnosticCategory::RuntimeContract);
        CHECK(inst->Call(-102, diagnostic).Code() == ErrorCode::InvalidArgument);
        CHECK(inst->State().fields[0].value == 5); // atomic rollback of earlier write_field(host, 7, 777)

        // Extreme int32 arguments handled deterministically.
        auto rMin = inst->Call(INT32_MIN, diagnostic);
        auto rMax = inst->Call(INT32_MAX, diagnostic);
        CHECK(rMin.IsOk() && rMin.Value() == INT32_MIN);
        CHECK(rMax.IsOk() && rMax.Value() == INT32_MAX);
        CHECK(inst->State().fields[0].value == 7);

        // Direct Invoke with wrong world handle fails closed with InvalidHandle.
        auto directCtx = lang.Prepare(asset, 1u, k1.Value(), diagnostic);
        CHECK(directCtx.IsOk());
        ScriptStateBlock draft = asset.defaults;
        HostState wrongWorldHost{worlds, {k2.Value(), e2.Value()}};
        auto wrongRes = directCtx.Value()->Invoke(wrongWorldHost, draft, 0, diagnostic);
        CHECK(wrongRes.Code() == ErrorCode::InvalidHandle);
        CHECK(lang.LastDiagnostic().category == nova::dascript::DiagnosticCategory::RuntimeContract);
        delete directCtx.Value();

        // 2. FormatStructuredDiagnostic sanitization and truncation boundary checks.
        nova::dascript::StructuredScriptDiagnostic rawDiag{};
        rawDiag.code = ErrorCode::CompileFailed;
        rawDiag.category = nova::dascript::DiagnosticCategory::Syntax;
        rawDiag.line = UINT32_MAX;
        rawDiag.column = 99u;
        rawDiag.fieldId = 7u;
        rawDiag.lastKnownGoodGeneration = 3u;
        nova::dascript::detail::CopyUtf8Bounded(rawDiag.sourceFile, sizeof(rawDiag.sourceFile), "res://f.das");
        nova::dascript::detail::CopyUtf8Bounded(rawDiag.message, sizeof(rawDiag.message), "line1\nline2");
        char formatted[256]{};
        const size_t n = nova::dascript::FormatStructuredDiagnostic(rawDiag, formatted, sizeof(formatted));
        CHECK(n > 0u && strstr(formatted, "4294967295") == nullptr && strchr(formatted, '\n') == nullptr);
        CHECK(strstr(formatted, "field=7") != nullptr && strstr(formatted, "lkg_gen=3") != nullptr);
        CHECK(nova::dascript::FormatStructuredDiagnostic(rawDiag, nullptr, 16u) == 0u);
        CHECK(nova::dascript::FormatStructuredDiagnostic(rawDiag, formatted, 0u) == 0u);
        char tiny[8]{};
        const size_t tinyN = nova::dascript::FormatStructuredDiagnostic(rawDiag, tiny, sizeof(tiny));
        CHECK(tinyN < sizeof(tiny) && tiny[tinyN] == '\0');

#if NOVA_DASCRIPT_DEV_INSPECT
        // 3. Dev-inspect snapshot, watch callbacks, deterministic clock, and error-history ring wrap.
        DevTestHarness harness{};
        DaScriptLanguage devLang(heap.Context(), 5u);
        devLang.SetDevClock(&DevTestHarness::Clock, &harness);
        devLang.RegisterDevWatch(&DevTestHarness::Watch, &harness);

        ScriptServer devServer;
        CHECK(devServer.Register(devLang).IsOk());
        ScriptGroup devGroup(devServer, worlds, k1.Value());
        ScriptAsset devAsset{606, 5, "res://dev.das", kV1, {42, 1, {{7, 0, Observe | Save}}}};
        CHECK(devGroup.Load(devAsset, diagnostic).IsOk());
        auto devSlot = devGroup.Attach({k1.Value(), e1.Value()});
        CHECK(devSlot.IsOk());
        auto* devInst = devGroup.Resolve(devSlot.Value());
        CHECK(devInst != nullptr);
        CHECK(devInst->Call(0, diagnostic).IsOk());

        // Trigger 18 errors (> kMaxDevErrorHistory=16) to test ring-buffer wraparound.
        for (uint32_t i = 0u; i < 18u; ++i) {
            CHECK(!devInst->Call(-1, diagnostic).IsOk());
        }
        nova::dascript::DevScriptInspectSnapshot snap{};
        CHECK(devLang.InspectDevSnapshot(snap));
        CHECK(snap.stepCount == 19u && snap.errorHistoryCount == nova::dascript::kMaxDevErrorHistory &&
              snap.totalErrorCount == 18u && snap.lastReloadDurationNs == 250u && snap.lastStepDurationNs == 250u);

        nova::dascript::StructuredScriptDiagnostic smallHist[4]{};
        uint32_t histCount = 99u;
        CHECK(!devLang.QueryDevErrorHistory({smallHist, 4u}, histCount) && histCount == 0u);

        nova::dascript::StructuredScriptDiagnostic fullHist[nova::dascript::kMaxDevErrorHistory]{};
        CHECK(devLang.QueryDevErrorHistory({fullHist, nova::dascript::kMaxDevErrorHistory}, histCount));
        CHECK(histCount == nova::dascript::kMaxDevErrorHistory && fullHist[0].line == 8u);

        devLang.ResetDevErrorHistory();
        CHECK(devLang.QueryDevErrorHistory({fullHist, nova::dascript::kMaxDevErrorHistory}, histCount) && histCount == 0u);
        CHECK(harness.eventCount >= 20u && harness.events[0] == nova::dascript::DevWatchEventKind::Load &&
              harness.events[1] == nova::dascript::DevWatchEventKind::StepCompleted &&
              harness.events[2] == nova::dascript::DevWatchEventKind::RuntimeError);
        devLang.UnregisterDevWatch();
#endif
    }

    // 4. Cross-instance determinism replay check.
    {
        ScriptSnapshot snapA{};
        ScriptSnapshot snapB{};
        int32_t finalA = 0;
        int32_t finalB = 0;
        char diagA[256]{};
        char diagB[256]{};
        CHECK(RunDeterministicScenario(heap, snapA, finalA, diagA, sizeof(diagA)));
        CHECK(RunDeterministicScenario(heap, snapB, finalB, diagB, sizeof(diagB)));
        CHECK(snapA == snapB && finalA == finalB && strcmp(diagA, diagB) == 0);
    }

    CHECK(heap.ActiveCount() == baseCount && heap.ActiveBytes() == baseBytes);
    printf("OK DVM-HARDEN-04 runtime_contract=1 diag_format=1 dev_ring=1 determinism=1\n");
    return true;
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
    const bool coreOk = Run(heap);
    const bool cleanAfterCore = heap.ActiveCount() == 0u && heap.ActiveBytes() == 0u;
    if (!coreOk || !cleanAfterCore) {
        return 1;
    }
    const bool hardenedOk = TestInputAndBoundaryGuards(heap) &&
                            TestContextPoolAndShutdownGuards(heap) &&
                            TestOomInjectionAndAtomicRollback(heap) &&
                            TestRuntimeContractDevAndDeterminism(heap);
    return hardenedOk && heap.ActiveCount() == 0u && heap.ActiveBytes() == 0u ? 0 : 1;
}
