#pragma once

#include <nova/world.hpp>

#include "memory/ownership.hpp"
#include "sequence/array.hpp"

namespace nova::world {

namespace detail {

inline Outcome Error(Status status, Reason reason, ComponentRef origin = {}, uint64_t field = 0) noexcept {
    return {status, reason, UINT32_MAX, field, origin};
}
inline Outcome Full() noexcept {
    return Error(Status::Capacity, Reason::Capacity);
}

template <class T> bool Grow(Array<T>& array) noexcept {
    if (array.Size() < array.Capacity()) {
        return true;
    }
    if (array.Size() == UINT32_MAX) {
        return false;
    }
    const size_t count = array.Size();
    return array.Reserve(count > UINT32_MAX / 2 ? UINT32_MAX : (count ? count * 2 : 4));
}

template <class T> bool Copy(Array<T>& out, const T* data, size_t count) noexcept {
    if (!out.Reserve(count)) {
        return false;
    }
    for (size_t i = 0; i < count; ++i) {
        if (!out.TryPushBack(data[i])) {
            return false;
        }
    }
    return true;
}

// Zero generations seal exhausted slots. Array growth never changes the slot
// chosen by an existing reference.
struct Slot {
    uint32_t generation = 1;
    bool active = false;
    void Retire() noexcept {
        active = false;
        ++generation;
    }
};

template <class T> bool Claim(Array<T>& rows, uint32_t& index) noexcept {
    index = 0;
    for (T& row : rows) {
        if (!row.active && row.generation != 0) {
            row.active = true;
            return true;
        }
        ++index;
    }
    if (!Grow(rows) || !rows.TryEmplaceBack()) {
        return false;
    }
    rows[index].active = true;
    return true;
}

struct Collection : Slot {
    uint64_t asset = 0;
};
struct Entity : Slot {
    EntityView view{};
    Shared<Array<uint64_t>> sites{};
    bool resolved = false;
};

// Private objects are immutable after preparation. A transaction shares
// unchanged objects with the active state and owns only its replacements.
struct Payload {
    Payload(AllocatorContext allocator, const Resources& service, const TypeOps& provider) noexcept
        : resources(service), ops(provider), bindings(allocator) {}
    ~Payload();
    const Resources& resources;
    const TypeOps& ops;
    void* object = nullptr;
    const Field* fields = nullptr;
    uint32_t count = 0;
    Array<BoundField> bindings;
};
struct Component : Slot {
    ComponentRef ref{};
    uint64_t localId = 0;
    Shared<Payload> payload{};

    ComponentView View() const noexcept {
        return {ref,
                localId,
                payload->fields,
                payload->count,
                payload->bindings.Data(),
                static_cast<uint32_t>(payload->bindings.Size())};
    }
};
struct State {
    explicit State(AllocatorContext allocator) noexcept
        : collections(allocator), entities(allocator), components(allocator) {}
    WorldInfo info{};
    Array<Collection> collections;
    Array<Entity> entities;
    Array<Component> components;
};

enum class Operation { Collection, Entity, Component, Parent, Transform, Field, RemoveComponent, RemoveEntity, Unload };
struct Command {
    explicit Command(Operation action) noexcept : op(action) {}
    Operation op;
    uint64_t asset = 0;
    EntityDesc entity{};
    ComponentDesc component{};
    ComponentRef target{};
    CollectionRef collection{};
    ParentMode mode = ParentMode::KeepLocal;
    Shared<Array<uint64_t>> sites{};
    Array<Field> fields{};
};
struct World {
    explicit World(AllocatorContext allocator) noexcept : live(allocator), commands(allocator) {}
    State live;
    Edit edit{};
    Array<Command> commands;
    uint32_t creates = 0;
    bool prefabEdit = false;
    bool expiredPrefab = false;

    void EndEdit() noexcept {
        commands.Clear();
        edit = {};
        creates = 0;
        prefabEdit = false;
        expiredPrefab = false;
    }
};
struct WorldSlot : Slot {
    Unique<World> value{};
};

struct Image {
    Image(AllocatorContext allocator, const Resources& service) noexcept
        : resources(service), entities(allocator), sites(allocator), components(allocator), fields(allocator),
          bindings(allocator) {}
    ~Image();
    const Resources& resources;
    Snapshot key{};
    WorldInfo info{};
    Array<EntityView> entities;
    Array<Shared<Array<uint64_t>>> sites;
    Array<ComponentView> components;
    Array<Array<Field>> fields;
    Array<BoundField> bindings;
};

} // namespace detail

struct Store {
    explicit Store(RuntimeToken token, uint64_t id, const Resources& service) noexcept
        : runtime(token), identity(id), resources(service), types(heap.Context()), worlds(heap.Context()),
          images(heap.Context()) {}
    const RuntimeToken runtime;
    const uint64_t identity;
    const Resources resources;
    HeapAllocator heap{};
    Array<TypeOps> types;
    Array<detail::WorldSlot> worlds;
    Array<Unique<detail::Image>> images;
    uint64_t serial = 0;
    bool busy = false;
    bool stopping = false;
#if defined(NOVA_WORLD_UPDATES) && NOVA_WORLD_UPDATES
    // Retire outside publication, before types and heap.
    Shared<detail::Payload> replacement{};
    uint64_t replacementId = 0;
    uint64_t nextReplacement = 0;
    uint64_t updateBase = 0;
    uint64_t updateSerial = 0;
    uint64_t updateReplacement = 0;
#endif
};

namespace detail {

// Never enter provider code with a mutable state exposed to another writer.
// The Runtime is owner-thread only. Queries can still inspect published data.
struct Guard {
    explicit Guard(Store& store) noexcept : owner(store) {
        owner.busy = true;
    }
    Guard(const Guard&) = delete;
    Guard& operator=(const Guard&) = delete;
    ~Guard() {
        owner.busy = false;
    }
    Store& owner;
};

Outcome Access(const Store& store, bool write, bool draining = false) noexcept;
Outcome ValidateWorld(const Store& store, WorldRef ref, ComponentRef origin) noexcept;
Outcome Lookup(Store& store, Edit edit, World*& world) noexcept;
Outcome ValidateEntity(const State& state, EntityRef ref) noexcept;
Outcome ValidateComponent(const State& state, ComponentRef ref) noexcept;

} // namespace detail
} // namespace nova::world
