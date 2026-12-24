#include "mock_language.hpp"
#include <stdio.h>

namespace {
using namespace nova;
using namespace nova::script;

#define CHECK(...) do { if (!(__VA_ARGS__)) { \
    fprintf(stderr, "Script capacity failure at %d: %s\n", __LINE__, #__VA_ARGS__); return false; } } while (false)

// Allow same-schema context replacement in this test only. Each Prepare still
// creates a real C99 mock context. Production MockLanguage remains non-migrating.
class ReloadFixture final : public IScriptLanguage {
public:
    MockLanguage mock;
    uint32_t Id() const noexcept override { return mock.Id(); }
    StringView Name() const noexcept override { return mock.Name(); }
    bool SupportsMigration() const noexcept override { return true; }
    Result<ScriptContext*> Prepare(const ScriptAsset& asset, uint64_t version, WorldKey key,
                                   ScriptDiagnostic& diagnostic) noexcept override {
        return mock.Prepare(asset, version, key, diagnostic);
    }
};

constexpr unsigned kCapacity = 513;
struct AllocationGate {
    AllocatorContext backing;
    unsigned failAt = 0;

    AllocatorContext Context() noexcept {
        return {this, [](void* state, size_t bytes, size_t alignment) noexcept -> void* {
                    auto& gate = *static_cast<AllocationGate*>(state);
                    if (gate.failAt != 0u) {
                        --gate.failAt;
                        if (gate.failAt == 0u) {
                            return nullptr;
                        }
                    }
                    return gate.backing.AllocateRaw(bytes, alignment);
                },
                [](void* state, void* ptr, size_t bytes, size_t alignment) noexcept {
                    return static_cast<AllocationGate*>(state)->backing.DeallocateRaw(ptr, bytes, alignment);
                },
                NextAllocatorInstanceId()};
    }
};

Result<void> RejectHigh(const ScriptProgram&, EntityRef owner, const ScriptStateBlock&) noexcept {
    if (owner.local.Index() == kCapacity - 1) {
        return Fail(ErrorCode::InvalidState, "reject high binding");
    }
    return {};
}

bool Exercise(HeapAllocator& heap, unsigned capacity) {
    AllocationGate gate{heap.Context()};
    WorldManager worlds(gate.Context(), 29);
    const auto key = worlds.Create(capacity);
    CHECK(key);
    SceneWorld* world = worlds.Find(key.Value());
    CHECK(world && world->Entities().Capacity() == capacity);
    ReloadFixture language;
    ScriptServer server;
    CHECK(language.mock.Initialize() && server.Register(language));
    {
        ScriptGroup group(server, worlds, key.Value());
        ScriptDiagnostic diagnostic{};
        const ScriptAsset asset{12, language.Id(), "res://score.mock", {}, {42, 1, {{7, 0, Observe | Save}}}};
        const uint64_t baseline = heap.ActiveBytes();
        for (unsigned failAt = 1; failAt <= 2; ++failAt) {
            gate.failAt = failAt;
            CHECK(group.Load(asset, diagnostic).Code() == ErrorCode::OutOfMemory);
            CHECK(heap.ActiveBytes() == baseline && !language.mock.Outstanding());
        }
        CHECK(group.Load(asset, diagnostic));
        Slot first{};
        Slot last{};
        EntityRef sender{};
        IScriptInstance* borrowed = nullptr;
        for (unsigned i = 0; i < capacity; ++i) {
            const auto spawned = world->Spawn({1, i + 1u});
            CHECK(spawned);
            sender = {key.Value(), spawned.Value()};
            const auto attached = group.Attach(sender);
            CHECK(attached && attached.Value().index == i);
            last = attached.Value();
            if (!i) {
                first = last;
                borrowed = group.Resolve(first);
            }
        }
        CHECK(sender.local.Index() == capacity - 1 && borrowed && borrowed == group.Resolve(first));
        CHECK(!group.Resolve({capacity, 1}) && !group.Resolve({UINT32_MAX, 1}));
        CHECK(group.Attach(sender).Code() == ErrorCode::OutOfCapacity);
        CHECK(group.Connect(sender, 1, {capacity, 1}, {}).Code() == ErrorCode::InvalidHandle);
        for (unsigned i = 0; i < capacity; ++i) {
            CHECK(group.Connect(sender, i + 1, last, {}));
        }
        CHECK(group.ConnectionCount() == capacity);
        CHECK(group.Connect(sender, capacity, last, {}).Code() == ErrorCode::AlreadyExists);
        CHECK(group.Connect(sender, capacity + 1, last, {}).Code() == ErrorCode::OutOfCapacity);
        const auto fired = group.Emit(sender, capacity, Kind::Int32, 7, diagnostic);
        auto* high = group.Resolve(last);
        CHECK(fired && fired.Value() == 1 && high && high->State().fields[0].value == 7);
        CHECK(borrowed->State().fields[0].value == 0);
        CHECK(group.Detach(first) && !group.Resolve(first));
        gate.failAt = 1;
        CHECK(group.Load(asset, diagnostic).Code() == ErrorCode::OutOfMemory);
        CHECK(high->Program().version == 1 && high->State().fields[0].value == 7);
        CHECK(group.ConnectionCount() == capacity);
        if (capacity == kCapacity) {
            CHECK(group.Load(asset, diagnostic, Migration::LogicOnly, RejectHigh).Code() == ErrorCode::InvalidState);
            CHECK(high->Program().version == 1 && high->State().fields[0].value == 7);
            CHECK(group.ConnectionCount() == capacity);
        }
        CHECK(group.Load(asset, diagnostic));
        CHECK(group.Resolve(last) == high && high->Program().version == 2 && high->State().fields[0].value == 7);
        const auto again = group.Emit(sender, capacity, Kind::Int32, 3, diagnostic);
        CHECK(again && again.Value() == 1 && high->State().fields[0].value == 10);
        const auto reused = group.Attach(sender);
        CHECK(reused && reused.Value().index == first.index && !group.Resolve(first));
        CHECK(group.Detach(last) && !group.ConnectionCount());
        const auto replacement = group.Attach(sender);
        CHECK(replacement && replacement.Value().index == last.index && !group.Resolve(last));
        CHECK(group.Connect(sender, 77, replacement.Value(), {}));
        CHECK(world->Destroy(sender) && world->Commit() && !group.ConnectionCount());
        CHECK(group.Emit(sender, 77, Kind::Int32, 1, diagnostic).Code() == ErrorCode::InvalidHandle);
        CHECK(worlds.Stop(key.Value()));
    }
    CHECK(!language.mock.Outstanding() && server.Unregister(language.Id()));
    printf("PASS VM-03 VM-04 capacity=%u high=%u signal/reload/reuse\n", capacity, capacity - 1);
    return true;
}

class CustomTestLanguage final : public IScriptLanguage {
public:
    enum class FaultMode : uint8_t {
        None,
        UnregisterDuringPrepare,
        ReturnNullContext,
        ReturnInvalidEntry,
        ReturnMismatchedDefaults,
        CorruptStateOnInvoke,
        ReenterAllOnInvoke,
        LatchThenFailPrepare,
    };

    CustomTestLanguage(uint32_t id, StringView name, bool migrate = true) : m_id(id), m_name(name), m_migrate(migrate) {}
    uint32_t Id() const noexcept override { return m_id; }
    StringView Name() const noexcept override { return m_name; }
    bool SupportsMigration() const noexcept override { return m_migrate; }

    ScriptServer* server = nullptr;
    ScriptGroup* group = nullptr;
    Slot activeSlot{};
    EntityRef activeEntity{};
    FaultMode mode = FaultMode::None;
    bool unregisterBlockedInPrepare = false;
    bool allReentrancyBlocked = false;
    uint32_t contextsCreated = 0;
    uint32_t contextsDestroyed = 0;

    class Ctx final : public ScriptContext {
    public:
        Ctx(const ScriptAsset& asset, uint64_t version, WorldKey key, CustomTestLanguage& owner)
            : ScriptContext(asset, version, key), m_owner(owner) {
            ++m_owner.contextsCreated;
        }
        ~Ctx() override { ++m_owner.contextsDestroyed; }

        Result<int32_t> Invoke(HostState, ScriptStateBlock& candidate, int32_t argument,
                               ScriptDiagnostic& diagnostic) noexcept override {
            if (m_owner.mode == FaultMode::CorruptStateOnInvoke) {
                candidate.fields[0].id = 999;
                return argument;
            }
            if (m_owner.mode == FaultMode::ReenterAllOnInvoke && m_owner.group != nullptr) {
                // Latch an error into diagnostic first, then attempt reentrant operations.
                diagnostic.error = Fail(ErrorCode::Overflow, "first latched error");
                ScriptAsset dummy{12, m_owner.Id(), "res://custom", {}, candidate};
                const auto rLoad = m_owner.group->Load(dummy, diagnostic);
                const auto rAttach = m_owner.group->Attach(m_owner.activeEntity);
                const auto rDetach = m_owner.group->Detach(m_owner.activeSlot);
                const auto rConnect = m_owner.group->Connect(m_owner.activeEntity, 5, m_owner.activeSlot, {});
                const auto rEmit = m_owner.group->Emit(m_owner.activeEntity, 5, Kind::Int32, 1, diagnostic);
                auto* inst = m_owner.group->Resolve(m_owner.activeSlot);
                const auto rCall = inst ? inst->Call(1, diagnostic) : Result<int32_t>(Fail(ErrorCode::NotFound, "x"));
                m_owner.allReentrancyBlocked = (rLoad.Code() == ErrorCode::InvalidState) &&
                                               (rAttach.Code() == ErrorCode::InvalidState) &&
                                               (rDetach.Code() == ErrorCode::InvalidState) &&
                                               (rConnect.Code() == ErrorCode::InvalidState) &&
                                               (rEmit.Code() == ErrorCode::InvalidState) &&
                                               (rCall.Code() == ErrorCode::InvalidState) &&
                                               (diagnostic.error.code == ErrorCode::Overflow);
                return Fail(ErrorCode::InternalError, "secondary wrapper");
            }
            if (candidate.count > 0) {
                candidate.fields[0].value += argument;
                return candidate.fields[0].value;
            }
            return argument;
        }

    private:
        CustomTestLanguage& m_owner;
    };

    Result<ScriptContext*> Prepare(const ScriptAsset& asset, uint64_t version, WorldKey key,
                                   ScriptDiagnostic& diagnostic) noexcept override {
        if (mode == FaultMode::UnregisterDuringPrepare && server != nullptr) {
            unregisterBlockedInPrepare = (server->Unregister(m_id).Code() == ErrorCode::InvalidState);
        }
        if (mode == FaultMode::ReturnNullContext) {
            return static_cast<ScriptContext*>(nullptr);
        }
        if (mode == FaultMode::LatchThenFailPrepare) {
            diagnostic.error = Fail(ErrorCode::CompileFailed, "first compile error", 42);
            return Fail(ErrorCode::InternalError, "generic wrapper");
        }
        if (mode == FaultMode::ReturnInvalidEntry) {
            auto* ctx = new (std::nothrow) Ctx(asset, version, key, *this);
            if (!ctx) {
                return Fail(ErrorCode::OutOfMemory, "oom");
            }
            const_cast<Signature&>(ctx->program.entry).method = 0;
            return ctx;
        }
        if (mode == FaultMode::ReturnMismatchedDefaults) {
            ScriptAsset altered = asset;
            altered.defaults.count = 0;
            auto* ctx = new (std::nothrow) Ctx(altered, version, key, *this);
            if (!ctx) {
                return Fail(ErrorCode::OutOfMemory, "oom");
            }
            return ctx;
        }
        auto* ctx = new (std::nothrow) Ctx(asset, version, key, *this);
        if (!ctx) {
            return Fail(ErrorCode::OutOfMemory, "oom");
        }
        return ctx;
    }

private:
    uint32_t m_id;
    StringView m_name;
    bool m_migrate;
};

bool ExerciseHardening(HeapAllocator& heap) {
    // 1. ScriptServer registry validation, capacity exact-full (8), overflow, and unregister-while-active.
    {
        ScriptServer server;
        CustomTestLanguage zeroId(0, "zero");
        CustomTestLanguage emptyName(10, "");
        const char nulNameBuf[] = {'a', '\0', 'b'};
        CustomTestLanguage nulName(11, StringView::FromBytes(nulNameBuf, 3));
        CHECK(server.Register(zeroId).Code() == ErrorCode::InvalidArgument);
        CHECK(server.Register(emptyName).Code() == ErrorCode::InvalidArgument);
        CHECK(server.Register(nulName).Code() == ErrorCode::InvalidArgument);
        CHECK(server.Find(0) == nullptr);
        CHECK(server.Unregister(0).Code() == ErrorCode::NotFound);

        CustomTestLanguage l1(101, "l1"), l2(102, "l2"), l3(103, "l3"), l4(104, "l4");
        CustomTestLanguage l5(105, "l5"), l6(106, "l6"), l7(107, "l7"), l8(108, "l8");
        CustomTestLanguage l9(109, "l9");
        CHECK(server.Register(l1) && server.Register(l2) && server.Register(l3) && server.Register(l4));
        CHECK(server.Register(l5) && server.Register(l6) && server.Register(l7) && server.Register(l8));
        CHECK(server.Register(l9).Code() == ErrorCode::OutOfCapacity);
        CHECK(server.Unregister(104) && server.Unregister(104).Code() == ErrorCode::NotFound);
        CHECK(server.Register(l9) && server.Find(109) == &l9);
    }

    // 2. ScriptStateBlock validation & Index(0) & MockLanguage direct error diagnostics.
    {
        ScriptStateBlock uninit{};
        uninit.typeGuid = 1;
        uninit.count = 1;
        uninit.fields[0].id = 0;
        CHECK(uninit.Index(0) == -1);

        ScriptStateBlock badKind{};
        badKind.typeGuid = 1;
        badKind.count = 1;
        badKind.fields[0] = {7, 0, Save, static_cast<Kind>(99)};
        CHECK(badKind.Validate().Code() == ErrorCode::InvalidArgument);

        MockLanguage mock(22);
        ScriptDiagnostic diag{};
        WorldManager worlds(heap.Context(), 77);
        auto wkey = worlds.Create(4);
        CHECK(wkey);
        auto* world = worlds.Find(wkey.Value());
        auto ent = world->Spawn({1, 1});
        CHECK(ent);
        const ScriptAsset asset{12, 22, "res://score.mock", {}, {42, 1, {{7, 0, Observe | Save}}}};
        CHECK(mock.Prepare(asset, 1, wkey.Value(), diag).Code() == ErrorCode::InvalidState);
        CHECK(diag.error.code == ErrorCode::InvalidState && diag.detail[0] != '\0');
        CHECK(mock.Initialize());
        CHECK(mock.Prepare(asset, 0, wkey.Value(), diag).Code() == ErrorCode::InvalidArgument);
        CHECK(diag.error.code == ErrorCode::InvalidArgument && diag.detail[0] != '\0');
        auto ctxRes = mock.Prepare(asset, 1, wkey.Value(), diag);
        CHECK(ctxRes && ctxRes.Value() != nullptr);
        ScriptStateBlock opaqueScore{42, 1, {{7, 0, Save, Kind::Opaque}}};
        CHECK(ctxRes.Value()->Invoke({worlds, {wkey.Value(), ent.Value()}}, opaqueScore, 1, diag).Code() ==
              ErrorCode::InvalidArgument);
        CHECK(diag.error.code == ErrorCode::InvalidArgument);
        delete ctxRes.Value();
        CHECK(!mock.Outstanding());
    }

    // 3. Unregister-while-active (single/multi-group, during Prepare, and after OOM rollback),
    //    context validation, Invoke state corruption rollback, reentrancy, and first-error latching.
    {
        AllocationGate gate{heap.Context()};
        WorldManager worlds(gate.Context(), 99);
        const auto key = worlds.Create(4);
        CHECK(key);
        SceneWorld* world = worlds.Find(key.Value());
        auto e1 = world->Spawn({1, 1});
        CHECK(e1);
        const EntityRef entity{key.Value(), e1.Value()};

        ScriptServer server;
        CustomTestLanguage lang(55, "custom");
        lang.server = &server;
        CHECK(server.Register(lang));
        const ScriptAsset asset{12, 55, "res://custom", {}, {42, 1, {{7, 10, Observe | Save}}}};
        ScriptDiagnostic diag{};

        // Initial Load OOM rollback must NOT leak active language refcount.
        {
            ScriptGroup oomGroup(server, worlds, key.Value());
            CHECK(oomGroup.Connect(entity, 1, {0, 1}, {}).Code() == ErrorCode::InvalidState);
            CHECK(oomGroup.Emit(entity, 1, Kind::Int32, 1, diag).Code() == ErrorCode::InvalidState);
            CHECK(diag.error.code == ErrorCode::InvalidState);
            gate.failAt = 1;
            CHECK(oomGroup.Load(asset, diag).Code() == ErrorCode::OutOfMemory);
            CHECK(diag.error.code == ErrorCode::OutOfMemory);
            CHECK(server.Unregister(55));
            CHECK(server.Register(lang));
        }

        // Unregister blocked during Prepare AND while 1 or 2 groups hold active contexts.
        {
            ScriptGroup g1(server, worlds, key.Value());
            lang.mode = CustomTestLanguage::FaultMode::UnregisterDuringPrepare;
            CHECK(g1.Load(asset, diag));
            CHECK(lang.unregisterBlockedInPrepare);
            CHECK(server.Unregister(55).Code() == ErrorCode::InvalidState);
            CHECK(server.Find(55) == &lang);

            {
                ScriptGroup g2(server, worlds, key.Value());
                lang.mode = CustomTestLanguage::FaultMode::None;
                CHECK(g2.Load(asset, diag));
                CHECK(server.Unregister(55).Code() == ErrorCode::InvalidState);
            }
            // g2 destroyed, g1 still alive -> Unregister STILL blocked!
            CHECK(server.Unregister(55).Code() == ErrorCode::InvalidState);

            // Invalid migration mode rejected with diagnostic populated.
            CHECK(g1.Load(asset, diag, static_cast<Migration>(99)).Code() == ErrorCode::InvalidArgument);
            CHECK(diag.error.code == ErrorCode::InvalidArgument);

            // Faulty Prepare contexts rejected, deleted (no leak), and diagnostic populated.
            lang.mode = CustomTestLanguage::FaultMode::ReturnNullContext;
            CHECK(g1.Load(asset, diag).Code() == ErrorCode::InvalidState);
            CHECK(diag.error.code == ErrorCode::InvalidState);

            lang.mode = CustomTestLanguage::FaultMode::ReturnInvalidEntry;
            CHECK(g1.Load(asset, diag).Code() == ErrorCode::InvalidState);
            CHECK(diag.error.code == ErrorCode::InvalidState);

            lang.mode = CustomTestLanguage::FaultMode::ReturnMismatchedDefaults;
            CHECK(g1.Load(asset, diag).Code() == ErrorCode::InvalidState);
            CHECK(diag.error.code == ErrorCode::InvalidState);

            // First-error latching from Prepare.
            lang.mode = CustomTestLanguage::FaultMode::LatchThenFailPrepare;
            CHECK(g1.Load(asset, diag).Code() == ErrorCode::InternalError);
            CHECK(diag.error.code == ErrorCode::CompileFailed && diag.error.position == 42);

            // Attach, double Detach, zero-generation Resolve, Invoke layout corruption, reentrancy, Emit kind check.
            lang.mode = CustomTestLanguage::FaultMode::None;
            CHECK(g1.Resolve(Slot{0, 0}) == nullptr);
            auto slot = g1.Attach(entity);
            CHECK(slot);
            auto* inst = g1.Resolve(slot.Value());
            CHECK(inst && inst->State().fields[0].value == 10);

            // Corrupt state layout during Invoke must be rejected without mutating live state.
            lang.mode = CustomTestLanguage::FaultMode::CorruptStateOnInvoke;
            CHECK(inst->Call(5, diag).Code() == ErrorCode::InvalidState);
            CHECK(diag.error.code == ErrorCode::InvalidState);
            CHECK(inst->State().fields[0].id == 7 && inst->State().fields[0].value == 10);

            // Reentrant calls from inside Invoke must all return InvalidState and preserve latched first error.
            lang.group = &g1;
            lang.activeSlot = slot.Value();
            lang.activeEntity = entity;
            lang.mode = CustomTestLanguage::FaultMode::ReenterAllOnInvoke;
            CHECK(inst->Call(1, diag).Code() == ErrorCode::InternalError);
            CHECK(lang.allReentrancyBlocked);
            CHECK(diag.error.code == ErrorCode::Overflow);
            CHECK(inst->State().fields[0].value == 10);

            // Invalid Kind enum in Emit rejected and stale diagnostic cleared on valid Emit.
            lang.mode = CustomTestLanguage::FaultMode::None;
            CHECK(g1.Emit(entity, 5, static_cast<Kind>(99), 1, diag).Code() == ErrorCode::InvalidArgument);
            CHECK(diag.error.code == ErrorCode::InvalidArgument);
            auto emptyEmit = g1.Emit(entity, 5, Kind::Int32, 1, diag);
            CHECK(emptyEmit && emptyEmit.Value() == 0 && diag.error.IsOk());

            // Double Detach rejected cleanly.
            CHECK(g1.Detach(slot.Value()));
            CHECK(g1.Detach(slot.Value()).Code() == ErrorCode::InvalidHandle);
        }

        // All groups destroyed -> contexts all destroyed & Unregister now succeeds!
        CHECK(lang.contextsCreated == lang.contextsDestroyed);
        CHECK(server.Unregister(55));
        CHECK(server.Find(55) == nullptr);
        CHECK(worlds.Stop(key.Value()));
    }

    printf("PASS VM-HARDEN registry/lifetime/reentrancy/latch/validation leaks=0\n");
    return true;
}
} // namespace

int main() {
    nova::HeapAllocator heap;
    if (!Exercise(heap, 2) || !Exercise(heap, kCapacity) || !ExerciseHardening(heap) ||
        heap.ActiveCount() || heap.ActiveBytes()) {
        return 1;
    }
    return 0;
}
