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
} // namespace

int main() {
    nova::HeapAllocator heap;
    if (!Exercise(heap, 2) || !Exercise(heap, kCapacity) || heap.ActiveCount() || heap.ActiveBytes()) {
        return 1;
    }
    return 0;
}
