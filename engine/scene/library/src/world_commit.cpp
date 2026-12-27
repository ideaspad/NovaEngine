#include "world_internal.hpp"

#include "math/transform2d.hpp"

namespace nova::world {
namespace {

using namespace detail;

Transform2D Transform(const Matrix& m) noexcept {
    return {m.m00, m.m01, m.m02, m.m10, m.m11, m.m12};
}

Matrix Values(const Transform2D& m) noexcept {
    return {m.m00, m.m01, m.m02, m.m10, m.m11, m.m12};
}

bool Finite(const Matrix& m) noexcept {
    return IsFiniteFloat(m.m00) && IsFiniteFloat(m.m01) && IsFiniteFloat(m.m02) &&
           IsFiniteFloat(m.m10) && IsFiniteFloat(m.m11) && IsFiniteFloat(m.m12);
}

// Structural changes are private until the complete batch is ready. Creation
// references can be resolved only through the edit's issued draft indices.
struct Transaction {
    Transaction(Store& owner, World& source) noexcept
        : store(owner), world(source), prepared(owner.heap.Context()), next(owner.heap.Context()),
          created(owner.heap.Context()), chain(owner.heap.Context()) {}

    Store& store;
    World& world;
    // Destroy next before the preparation journal. Its reverse destruction
    // unwinds failed acquisitions in command order, independent of slot reuse.
    Array<Shared<Payload>> prepared;
    State next;
    Array<Published> created;
    Array<uint32_t> chain;
    uint32_t applied = 0;

    Outcome Execute() noexcept;
    Outcome Apply(const Command& command) noexcept;
    Outcome Scope(ComponentRef ref) const noexcept;
    Outcome Resolve(EntityTarget target, EntityRef& out, bool optional = false) const noexcept;
    Outcome Resolve(CollectionTarget target, CollectionRef& out) const noexcept;
    Outcome Resolve(ComponentRef ref) const noexcept;
    Outcome Add(const Command& command) noexcept;
    Outcome Refresh() noexcept;
    Outcome Parent(const Command& command) noexcept;
    Outcome Remove(const Command& command) noexcept;
    Outcome Prepare(const Command& command, Component& component, const TypeOps& ops) noexcept;
    Outcome Acquire(Payload& payload, ComponentRef ref) noexcept;
    Outcome Verify() const noexcept;
    uint32_t SourceCommand(ComponentRef origin) const noexcept;
};

Outcome Transaction::Scope(ComponentRef ref) const noexcept {
    const WorldRef target = ref.entity.world;
    if (target == world.edit.world) {
        return {};
    }
    Outcome result = ValidateWorld(store, target, ref);
    return result.status == Status::Ok ? Error(Status::Invalid, Reason::WrongWorld, ref) : result;
}

Outcome Transaction::Resolve(EntityTarget target, EntityRef& out, bool optional) const noexcept {
    if (target.draft != Draft{}) {
        const Published* item = created.TryGet(target.draft.index);
        if (target.ref != EntityRef{} || target.draft.kind != Kind::Entity || !item || item->draft != target.draft) {
            return Error(Status::Stale, Reason::StaleEdit, {{target.draft.edit.world}});
        }
        out = item->entity;
    } else {
        if (target.ref == EntityRef{}) {
            return optional ? Outcome{} : Error(Status::Invalid, Reason::Missing);
        }
        Outcome result = Scope({target.ref});
        if (result.status == Status::Ok) {
            result = ValidateEntity(world.live, target.ref);
        }
        if (result.status != Status::Ok) {
            return result;
        }
        out = target.ref;
    }
    return ValidateEntity(next, out);
}

Outcome Transaction::Resolve(CollectionTarget target, CollectionRef& out) const noexcept {
    if (target.draft != Draft{}) {
        const Published* item = created.TryGet(target.draft.index);
        if (target.ref != CollectionRef{} || target.draft.kind != Kind::Collection ||
            !item || item->draft != target.draft) {
            return Error(Status::Stale, Reason::StaleEdit, {{target.draft.edit.world}});
        }
        out = item->collection;
    } else {
        if (target.ref == CollectionRef{}) {
            return {};
        }
        Outcome result = Scope({{target.ref.world}});
        if (result.status != Status::Ok) {
            return result;
        }
        out = target.ref;
        const Collection* live = world.live.collections.TryGet(out.slot);
        if (!live || !live->active || live->generation != out.generation) {
            return Error(Status::Stale, Reason::StaleCollection, {{out.world}});
        }
    }
    const Collection* row = next.collections.TryGet(out.slot);
    if (!row || !row->active || row->generation != out.generation) {
        return Error(Status::Stale, Reason::StaleCollection, {{out.world}});
    }
    return {};
}

Outcome Transaction::Resolve(ComponentRef ref) const noexcept {
    Outcome result = Scope(ref);
    if (result.status == Status::Ok) {
        result = ValidateComponent(world.live, ref);
    }
    return result.status == Status::Ok ? ValidateComponent(next, ref) : result;
}

Outcome Transaction::Add(const Command& command) noexcept {
    Published item{};
    item.draft.edit = world.edit;
    item.draft.index = static_cast<uint32_t>(created.Size());
    uint32_t slot = 0;
    if (command.op == Operation::Collection) {
        if (!command.asset) {
            return Error(Status::Invalid, Reason::Field);
        }
        if (!Claim(next.collections, slot)) {
            return Full();
        }
        Collection& row = next.collections[slot];
        row.asset = command.asset;
        ++next.info.collections;
        item.draft.kind = Kind::Collection;
        item.collection = {world.edit.world, slot, row.generation};
    } else if (command.op == Operation::Entity) {
        EntityView view{};
        Outcome result = Resolve(command.entity.owner, view.owner);
        if (result.status == Status::Ok) {
            result = Resolve(command.entity.parent, view.parent, true);
        }
        if (result.status != Status::Ok) {
            return result;
        }
        if (!Finite(command.entity.local)) {
            return Error(Status::Invalid, Reason::Field);
        }
        if (!Claim(next.entities, slot)) {
            return Full();
        }
        Entity& row = next.entities[slot];
        view.ref = {world.edit.world, slot, row.generation};
        view.origin = command.entity.origin;
        view.local = command.entity.local;
        row.view = view;
        row.sites = command.sites;
        if (command.sites && !row.sites) {
            return Full();
        }
        ++next.info.entities;
        item.draft.kind = Kind::Entity;
        item.entity = view.ref;
    } else {
        const ComponentDesc& desc = command.component;
        EntityRef entity{};
        Outcome result = Resolve(desc.entity, entity);
        if (result.status != Status::Ok) {
            return result;
        }
        const TypeOps* provider = nullptr;
        for (const TypeOps& type : store.types) {
            if (type.type == desc.type) {
                provider = &type;
                break;
            }
        }
        if (!provider) {
            return Error(Status::Unsupported, Reason::Missing, {entity, desc.type});
        }
        for (const Component& row : next.components) {
            if (row.active && row.ref.entity == entity && row.ref.type == desc.type &&
                (!provider->multiple || (desc.localId && row.localId == desc.localId))) {
                return Error(Status::Conflict, Reason::Duplicate, row.ref);
            }
        }
        if (!Claim(next.components, slot)) {
            return Full();
        }
        Component& row = next.components[slot];
        row.ref = {entity, desc.type, slot, row.generation};
        row.localId = desc.localId;
        // Record the provisional identity before invoking a provider. Even its
        // failure diagnostics must not transfer a candidate handle to callers.
        item.draft.kind = Kind::Component;
        item.component = row.ref;
        if (!created.TryPushBack(item)) {
            return Full();
        }
        ++next.info.components;
        return Prepare(command, row, *provider);
    }
    return created.TryPushBack(item) ? Outcome{} : Full();
}

// Walk each unresolved path once, then evaluate it root first. No C++ recursion
// or fixed nesting limit. Parent() enforces acyclicity when changing an edge.
Outcome Transaction::Refresh() noexcept {
    if (!chain.Reserve(next.info.entities)) {
        return Full();
    }
    for (Entity& row : next.entities) {
        row.resolved = false;
    }
    for (Entity& row : next.entities) {
        if (!row.active || row.resolved) {
            continue;
        }
        EntityRef cursor = row.view.ref;
        while (cursor.generation && !next.entities[cursor.slot].resolved) {
            if (!chain.TryPushBack(cursor.slot)) {
                return Error(Status::Conflict, Reason::Cycle, {cursor});
            }
            cursor = next.entities[cursor.slot].view.parent;
        }
        while (!chain.IsEmpty()) {
            Entity& current = next.entities[chain[chain.Size() - 1]];
            chain.PopBack();
            EntityView& view = current.view;
            view.world = view.local;
            if (view.parent.generation) {
                const Matrix& parent = next.entities[view.parent.slot].view.world;
                view.world = Values(Transform(parent).Compose(Transform(view.local)));
            }
            if (!Finite(view.world)) {
                Outcome failure = Error(Status::Invalid, Reason::Field, {view.ref});
                failure.index = SourceCommand(failure.origin);
                return failure;
            }
            current.resolved = true;
        }
    }
    return {};
}

Outcome Transaction::Parent(const Command& command) noexcept {
    EntityRef child{};
    EntityRef parent{};
    Outcome result = Resolve(command.component.entity, child);
    if (result.status == Status::Ok) {
        result = Resolve(command.entity.parent, parent, true);
    }
    if (result.status != Status::Ok) {
        return result;
    }
    for (EntityRef cursor = parent; cursor.generation; cursor = next.entities[cursor.slot].view.parent) {
        if (cursor == child) {
            return Error(Status::Conflict, Reason::Cycle, {child});
        }
    }
    EntityView& view = next.entities[child.slot].view;
    if (command.mode == ParentMode::KeepWorld) {
        result = Refresh();
        if (result.status != Status::Ok) {
            return result;
        }
        Transform2D inverse{};
        if (parent.generation && !Transform(next.entities[parent.slot].view.world).TryInverse(inverse)) {
            return Error(Status::Invalid, Reason::Singular, {parent});
        }
        view.local = Values(inverse.Compose(Transform(view.world)));
    } else if (command.mode != ParentMode::KeepLocal) {
        return Error(Status::Invalid, Reason::Field, {child});
    }
    view.parent = parent;
    return {};
}

void Retire(State& state, Component& row) noexcept {
    row.Retire();
    row.payload = {};
    --state.info.components;
}

Outcome Transaction::Remove(const Command& command) noexcept {
    EntityRef entity{};
    CollectionRef owner{};
    Outcome result{};
    if (command.op == Operation::Unload) {
        if (!command.collection.generation) {
            return Error(Status::Stale, Reason::StaleCollection, {{command.collection.world}});
        }
        result = Resolve(CollectionTarget{command.collection}, owner);
    } else {
        result = Resolve(EntityTarget{command.target.entity}, entity);
    }
    if (result.status == Status::Ok) {
        result = Refresh();
    }
    if (result.status != Status::Ok) {
        return result;
    }
    const auto removed = [entity, owner](const Entity& row) noexcept {
        return owner.generation ? row.view.owner == owner : row.view.ref == entity;
    };
    // A spatial edge never transfers ownership. Detach only the roots of
    // surviving subtrees while every pre-removal transform is still available.
    for (Entity& row : next.entities) {
        EntityView& view = row.view;
        if (row.active && !removed(row) && view.parent.generation && removed(next.entities[view.parent.slot])) {
            view.local = view.world;
            view.parent = {};
        }
    }
    for (Component& row : next.components) {
        if (row.active && removed(next.entities[row.ref.entity.slot])) {
            Retire(next, row);
        }
    }
    for (Entity& row : next.entities) {
        if (row.active && removed(row)) {
            row.Retire();
            row.sites = {};
            row.view = {};
            --next.info.entities;
        }
    }
    if (owner.generation) {
        next.collections[owner.slot].Retire();
        --next.info.collections;
    }
    return {};
}

Outcome Transaction::Prepare(const Command& command, Component& component, const TypeOps& ops) noexcept {
    const auto allocator = store.heap.Context();
    Array<Field> fields(allocator);
    if (!Copy(fields, command.fields.Data(), command.fields.Size()) || !Grow(prepared)) {
        return Full();
    }
    for (Field& field : fields) {
        if (field.kind == FieldKind::Entity) {
            EntityRef target{};
            Outcome result = Resolve(field.target, target);
            if (result.status != Status::Ok) {
                result.field = field.id;
                return result;
            }
            field.target = {target};
        }
    }
    auto fresh = MakeShared<Payload>(allocator, allocator, store.resources, ops);
    if (!fresh) {
        return Full();
    }
    const void* previous = component.payload ? component.payload->object : nullptr;
    uint64_t failed = 0;
    void* object = nullptr;
    Status status = ops.prepare(ops.context, previous, fields.Data(), static_cast<uint32_t>(fields.Size()),
                                object, failed);
    if (status != Status::Ok) {
        return Error(status, status == Status::Capacity ? Reason::Capacity : Reason::Field, component.ref, failed);
    }
    if (!object || object == previous) {
        return Error(Status::Invalid, Reason::Field, component.ref);
    }
    fresh->object = object;
    status = ops.read(ops.context, object, fresh->fields, fresh->count);
    if (status != Status::Ok || (fresh->count && !fresh->fields)) {
        return Error(status == Status::Ok ? Status::Invalid : status, Reason::Field, component.ref);
    }
    Outcome result = Acquire(*fresh, component.ref);
    if (result.status != Status::Ok) {
        return result;
    }
    if (!prepared.TryPushBack(fresh)) {
        return Full();
    }
    component.payload = std::move(fresh);
    return {};
}

Outcome Transaction::Acquire(Payload& payload, ComponentRef ref) noexcept {
    const Resources& resources = store.resources;
    for (uint32_t i = 0; i < payload.count; ++i) {
        const Field& field = payload.fields[i];
        for (uint32_t j = 0; j < i; ++j) {
            if (field.id == payload.fields[j].id) {
                return Error(Status::Invalid, Reason::Field, ref, field.id);
            }
        }
        if (field.kind == FieldKind::Entity) {
            if (field.target.draft != Draft{} || ValidateEntity(next, field.target.ref).status != Status::Ok) {
                return Error(Status::Invalid, Reason::Field, ref, field.id);
            }
            continue;
        }
        if (field.kind == FieldKind::UInt32) {
            // All 32 bits of integer are valid. The provider checks field
            // permissions and domain constraints. No resource is acquired.
            continue;
        }
        if (field.kind == FieldKind::Float32) {
            if (!IsFiniteFloat(field.scalar)) {
                return Error(Status::Invalid, Reason::Field, ref, field.id);
            }
            continue;
        }
        if (field.kind != FieldKind::Texture || !field.texture.guid || field.texture.hasLocalId > 1 ||
            (!field.texture.hasLocalId && field.texture.localId)) {
            return Error(Status::Invalid, Reason::Field, ref, field.id);
        }
        if (!resources.current) {
            return Error(Status::Unavailable, Reason::Resource, ref, field.id);
        }
        if (!Grow(payload.bindings)) {
            return Full();
        }
        Version version{};
        Status status = resources.current(resources.context, version);
        if (status != Status::Ok || version.runtime != store.runtime) {
            return Error(status == Status::Ok ? Status::Stale : status, Reason::Resource, ref, field.id);
        }
        BoundField bound{field.id};
        status = resources.acquire(resources.context, field.texture, version, bound.binding);
        if (status != Status::Ok) {
            return Error(status, Reason::Resource, ref, field.id);
        }
        if (!payload.bindings.TryPushBack(bound)) {
            resources.release(resources.context, bound.binding);
            return Full();
        }
        if (!bound.binding.lease || bound.binding.key != field.texture || bound.binding.version != version) {
            return Error(Status::Stale, Reason::Resource, ref, field.id);
        }
    }
    return {};
}

Outcome Transaction::Apply(const Command& command) noexcept {
    switch (command.op) {
        case Operation::Entity:
        case Operation::Component:
        case Operation::Collection:
            return Add(command);
        case Operation::Parent:
            return Parent(command);
        case Operation::RemoveEntity:
        case Operation::Unload:
            return Remove(command);
        case Operation::RemoveComponent:
        case Operation::Field: {
            Outcome result = Resolve(command.target);
            if (result.status != Status::Ok) {
                return result;
            }
            Component& row = next.components[command.target.slot];
            if (command.op == Operation::Field) {
                return Prepare(command, row, row.payload->ops);
            }
            Retire(next, row);
            return {};
        }
    }
    return Error(Status::Invalid, Reason::Field);
}

Outcome Transaction::Verify() const noexcept {
    // A create followed by a conflicting unload must not publish dead handles.
    for (const Published& item : created) {
        if (item.draft.kind == Kind::Entity && ValidateEntity(next, item.entity).status != Status::Ok) {
            return Error(Status::Conflict, Reason::StaleEntity, {item.entity});
        }
        if (item.draft.kind == Kind::Component && ValidateComponent(next, item.component).status != Status::Ok) {
            return Error(Status::Conflict, Reason::StaleComponent, item.component);
        }
    }
    const Resources& resources = store.resources;
    Version selected{};
    bool bound = false;
    for (const Component& row : next.components) {
        if (!row.active) {
            continue;
        }
        for (const BoundField& field : row.payload->bindings) {
            if (!bound) {
                const Status status = resources.current(resources.context, selected);
                if (status != Status::Ok) {
                    return Error(status, Reason::Resource, row.ref, field.field);
                }
                bound = true;
            }
            if (selected != field.binding.version) {
                return Error(Status::Stale, Reason::Resource, row.ref, field.field);
            }
            const Status status = resources.check(resources.context, field.binding, selected);
            if (status != Status::Ok) {
                return Error(status, Reason::Resource, row.ref, field.field);
            }
        }
    }
    if (bound) {
        Version current{};
        const Status status = resources.current(resources.context, current);
        if (status != Status::Ok || selected != current) {
            return Error(status == Status::Ok ? Status::Stale : status, Reason::Resource);
        }
    }
    return Access(store, false);
}

// Final validation can fail long after the responsible command. Walk only
// completed commands, before masking draft identities. Draft indices count
// creates, whereas command indices also count edits, removals and unloads.
uint32_t Transaction::SourceCommand(ComponentRef origin) const noexcept {
    if (!origin.entity.generation) {
        return UINT32_MAX;
    }
    size_t draft = created.Size();
    for (uint32_t i = applied; i > 0; --i) {
        const Command& command = world.commands[i - 1];
        if (command.op == Operation::Collection || command.op == Operation::Entity ||
            command.op == Operation::Component) {
            const Published& item = created[--draft];
            if (origin.generation ? item.component == origin : item.entity == origin.entity) {
                return i - 1;
            }
        } else if (origin.generation) {
            if (command.op == Operation::Field && command.target == origin) {
                return i - 1;
            }
        } else if (command.op == Operation::Parent) {
            // A reparent can overflow a descendant's composed transform.
            const EntityTarget& child = command.component.entity;
            const EntityRef moved = child.draft.kind == Kind::Entity ? created[child.draft.index].entity : child.ref;
            for (EntityRef ref = origin.entity; ref.generation; ref = next.entities[ref.slot].view.parent) {
                if (ref == moved) {
                    return i - 1;
                }
            }
        }
    }
    // An unchanged live binding retains its full identity. No command in this
    // edit owns its failure, so callers must not attribute it to this Prefab.
    return UINT32_MAX;
}

Outcome Transaction::Execute() noexcept {
    const State& live = world.live;
    next.info = live.info;
    if (next.info.revision == UINT64_MAX || !created.Reserve(world.creates) ||
        !Copy(next.collections, live.collections.Data(), live.collections.Size()) ||
        !Copy(next.entities, live.entities.Data(), live.entities.Size()) ||
        !Copy(next.components, live.components.Data(), live.components.Size())) {
        return Full();
    }
    for (const Entity& row : next.entities) {
        if (row.active && row.view.origin.siteCount && !row.sites) {
            return Full();
        }
    }
    for (const Component& row : next.components) {
        if (row.active && !row.payload) {
            return Full();
        }
    }
    for (const Command& command : world.commands) {
        Outcome result = Apply(command);
        if (result.status == Status::Ok) {
            result = Access(store, false);
        }
        if (result.status != Status::Ok) {
            if (result.index == UINT32_MAX) {
                result.index = applied;
            }
            return result;
        }
        ++applied;
    }
    Outcome result = Refresh();
    if (result.status == Status::Ok) {
        result = Verify();
        if (result.status != Status::Ok) {
            result.index = SourceCommand(result.origin);
        }
    }
    return result;
}

} // namespace

Outcome Commit(Store& store, Edit edit, Published* out, uint32_t capacity, uint32_t& required) noexcept {
    detail::World* world = nullptr;
    Outcome result = detail::Lookup(store, edit, world);
    if (result.status != Status::Ok) {
        return result;
    }
    // Leave the rejected edit available for Discard. No provider may observe
    // commands decoded before a successful directory switch.
    if (world->expiredPrefab) {
        return detail::Error(Status::Stale, Reason::StaleEdit, {{edit.world}});
    }
    if (capacity && !out) {
        return detail::Error(Status::Invalid, Reason::Field);
    }
    if (capacity < world->creates) {
        required = world->creates;
        return detail::Full();
    }
    detail::Guard guard(store);
    Transaction transaction(store, *world);
    result = transaction.Execute();
    if (result.status != Status::Ok) {
        // Slot reuse after rollback can assign the same generation. Retain
        // caller-supplied identities and published prefixes only. The command
        // index, type and field locate failures within this rejected edit.
        for (const Published& item : transaction.created) {
            if (item.draft.kind == Kind::Entity && result.origin.entity == item.entity) {
                result.origin = {{edit.world}, result.origin.type};
                break;
            }
            if (item.draft.kind == Kind::Component && result.origin == item.component) {
                result.origin = {result.origin.entity, result.origin.type};
                break;
            }
        }
        return result;
    }
    // No fallible work follows. Keep old provider objects alive until both
    // queries and callbacks can observe the entire new state.
    ++transaction.next.info.revision;
    detail::State retired(std::move(world->live));
    world->live = std::move(transaction.next);
    for (const Published& item : transaction.created) {
        out[item.draft.index] = item;
    }
    required = world->creates;
    world->EndEdit();
    return {};
}

} // namespace nova::world
