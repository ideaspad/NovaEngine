#include "world_internal.hpp"

#include "hash/flat_hash_map.hpp"
#include "math/transform2d.hpp"

#include <float.h>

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

// Everything below the cursor is occupied or generation-exhausted. A retire
// reopens the search at the first newly reusable slot, preserving slot order.
struct SlotCursor {
    uint32_t first = 0;

    template <class T> bool Claim(Array<T>& rows, uint32_t& index) noexcept {
        while (first < rows.Size() && (rows[first].active || !rows[first].generation)) {
            ++first;
        }
        if (first == rows.Size() && (!Grow(rows) || !rows.TryEmplaceBack())) {
            return false;
        }
        index = first++;
        rows[index].active = true;
        return true;
    }

    void Retire(Slot& row, uint32_t slot) noexcept {
        row.Retire();
        if (row.generation && slot < first) {
            first = slot;
        }
    }
};

// One candidate World per transaction. Singletons ignore localId. Anonymous
// instances of a multiple type have no uniqueness constraint and skip the map.
struct ComponentKey {
    uint32_t entity;
    uint64_t type;
    uint64_t localId;
    bool operator==(const ComponentKey&) const noexcept = default;
};

uint64_t HashKey(const ComponentKey& key) noexcept {
    return Mix64(Mix64(key.entity) ^ key.type) ^ key.localId;
}

using ComponentIndex = FlatHashMap<ComponentKey, uint32_t>;
using PatchIndex = FlatHashMap<uint32_t, uint32_t>;

// Structural changes are private until the complete batch is ready. Creation
// references can be resolved only through the edit's issued draft indices.
struct Transaction {
    Transaction(Store& owner, World& source) noexcept
        : store(owner), world(source), prepared(owner.heap.Context()), next(owner.heap.Context()),
          created(owner.heap.Context()), chain(owner.heap.Context()), components(owner.heap.Context()),
          patches(owner.heap.Context()) {}

    Store& store;
    World& world;
    // Destroy next before the preparation journal. Its reverse destruction
    // unwinds failed acquisitions in command order, independent of slot reuse.
    Array<Shared<Payload>> prepared;
    State next;
    Array<Published> created;
    Array<uint32_t> chain;
    ComponentIndex components;
    PatchIndex patches;
    SlotCursor collectionSlots, entitySlots, componentSlots;
    bool structural = false;
    bool editHierarchy = false;
    uint32_t applied = 0;

    Outcome Execute() noexcept;
    void Publish() noexcept;
    Outcome Apply(const Command& command) noexcept;
    Outcome Scope(ComponentRef ref) const noexcept;
    Outcome Resolve(EntityTarget target, EntityRef& out, bool optional = false) const noexcept;
    Outcome Resolve(CollectionTarget target, CollectionRef& out) const noexcept;
    Outcome Resolve(ComponentRef ref) const noexcept;
    Outcome Add(const Command& command) noexcept;
    Outcome Index(EntityRef entity, const TypeOps& ops, uint64_t localId, uint32_t slot) noexcept;
    void Retire(Component& row) noexcept;
    Outcome Refresh() noexcept;
    Outcome Parent(const Command& command) noexcept;
    Outcome Remove(const Command& command) noexcept;
    Outcome Prepare(const Command& command, Component& component, const TypeOps& ops) noexcept;
    Outcome Acquire(Payload& payload, const Component& component, const Command& command) noexcept;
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
    return structural ? ValidateEntity(next, out) : Outcome{};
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
    return structural && result.status == Status::Ok ? ValidateComponent(next, ref) : result;
}

Outcome Transaction::Index(EntityRef entity, const TypeOps& ops, uint64_t localId, uint32_t slot) noexcept {
    if (ops.multiple && !localId) {
        return {};
    }
    const ComponentKey key{entity.slot, ops.type, ops.multiple ? localId : 0};
    const auto status = components.TryInsert(key, slot);
    if (status == ComponentIndex::MapStatus::AlreadyExists) {
        return Error(Status::Conflict, Reason::Duplicate, next.components[*components.Find(key)].ref);
    }
    return status == ComponentIndex::MapStatus::Ok ? Outcome{} : Full();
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
        if (!collectionSlots.Claim(next.collections, slot)) {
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
        if (!entitySlots.Claim(next.entities, slot)) {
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
        if (!componentSlots.Claim(next.components, slot)) {
            return Full();
        }
        result = Index(entity, *provider, desc.localId, slot);
        if (result.status != Status::Ok) {
            return result;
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
        if (!parent.generation) {
            view.local = view.world;
        } else {
            const Matrix& basis = next.entities[parent.slot].view.world;
            Transform2D inverse{};
            if (!Transform(basis).TryInverse(inverse)) {
                return Error(Status::Invalid, Reason::Singular, {parent});
            }
            if (parent == view.parent) {
                // The local matrix can contain detail lost in world space.
                return {};
            }
            // Subtract the parent origin before transforming the offset. Two
            // separately rounded large inverse translations lose small offsets.
            const double x = double(view.world.m02) - basis.m02;
            const double y = double(view.world.m12) - basis.m12;
            const double tx = inverse.m00 * x + inverse.m01 * y;
            const double ty = inverse.m10 * x + inverse.m11 * y;
            if (tx < -FLT_MAX || tx > FLT_MAX || ty < -FLT_MAX || ty > FLT_MAX) {
                return Error(Status::Invalid, Reason::Field, {child});
            }
            Transform2D linear = Transform(view.world);
            linear.m02 = linear.m12 = 0;
            view.local = Values(inverse.Compose(linear));
            view.local.m02 = static_cast<float>(tx);
            view.local.m12 = static_cast<float>(ty);
            if (!Finite(view.local)) {
                return Error(Status::Invalid, Reason::Field, {child});
            }
        }
    } else if (command.mode != ParentMode::KeepLocal) {
        return Error(Status::Invalid, Reason::Field, {child});
    }
    view.parent = parent;
    return {};
}

void Transaction::Retire(Component& row) noexcept {
    const TypeOps& ops = row.payload->ops;
    if (components.Size() && (!ops.multiple || row.localId)) {
        (void)components.TryRemove({row.ref.entity.slot, ops.type, ops.multiple ? row.localId : 0});
    }
    componentSlots.Retire(row, row.ref.slot);
    row.payload = {};
    --next.info.components;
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
            Retire(row);
        }
    }
    for (Entity& row : next.entities) {
        if (row.active && removed(row)) {
            entitySlots.Retire(row, row.view.ref.slot);
            row.sites = {};
            row.view = {};
            --next.info.entities;
        }
    }
    if (owner.generation) {
        collectionSlots.Retire(next.collections[owner.slot], owner.slot);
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
    Outcome result = Acquire(*fresh, component, command);
    if (result.status != Status::Ok) {
        return result;
    }
    if (!prepared.TryPushBack(fresh)) {
        return Full();
    }
    component.payload = std::move(fresh);
    return {};
}

// A provider copies unchanged weak links from its previous immutable object.
// Only that exact field and generation may survive expiry. Explicit writes
// still pass through Resolve, and a provider cannot introduce a new stale link.
bool CarriedLink(const Field& field, const Component& component, const Command& command) noexcept {
    if (!component.payload || command.op != Operation::Field) {
        return false;
    }
    for (const Field& delta : command.fields) {
        if (delta.id == field.id) {
            return false;
        }
    }
    const Payload& previous = *component.payload;
    for (uint32_t i = 0; i < previous.count; ++i) {
        const Field& old = previous.fields[i];
        if (old.id == field.id && old.kind == FieldKind::Entity && old.target.ref == field.target.ref) {
            return true;
        }
    }
    return false;
}

Outcome Transaction::Acquire(Payload& payload, const Component& component, const Command& command) noexcept {
    const ComponentRef ref = component.ref;
    const State& candidates = structural ? next : world.live;
    const Resources& resources = store.resources;
    for (uint32_t i = 0; i < payload.count; ++i) {
        const Field& field = payload.fields[i];
        for (uint32_t j = 0; j < i; ++j) {
            if (field.id == payload.fields[j].id) {
                return Error(Status::Invalid, Reason::Field, ref, field.id);
            }
        }
        if (field.kind == FieldKind::Entity) {
            if (field.target.draft != Draft{} ||
                (ValidateEntity(candidates, field.target.ref).status != Status::Ok &&
                 !CarriedLink(field, component, command))) {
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
        case Operation::Transform: {
            EntityRef entity{};
            Outcome result = Resolve(command.component.entity, entity);
            if (result.status != Status::Ok) {
                return result;
            }
            if (!Finite(command.entity.local)) {
                return Error(Status::Invalid, Reason::Field, {entity});
            }
            next.entities[entity.slot].view.local = command.entity.local;
            return {};
        }
        case Operation::RemoveEntity:
        case Operation::Unload:
            return Remove(command);
        case Operation::RemoveComponent:
        case Operation::Field: {
            Outcome result = Resolve(command.target);
            if (result.status != Status::Ok) {
                return result;
            }
            uint32_t slot = command.target.slot;
            if (!structural) {
                if (const uint32_t* patch = patches.Find(slot)) {
                    slot = *patch;
                } else {
                    const uint32_t index = static_cast<uint32_t>(next.components.Size());
                    if (!Grow(next.components) || !next.components.TryPushBack(world.live.components[slot]) ||
                        !next.components[index].payload || patches.TryInsert(slot, index) != PatchIndex::MapStatus::Ok) {
                        return Full();
                    }
                    slot = index;
                }
            }
            Component& row = next.components[slot];
            if (command.op == Operation::Field) {
                return Prepare(command, row, row.payload->ops);
            }
            Retire(row);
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
    const State& candidates = structural ? next : world.live;
    for (const Component& row : candidates.components) {
        if (!row.active) {
            continue;
        }
        const uint32_t* patch = patches.Find(row.ref.slot);
        const Component& current = patch ? next.components[*patch] : row;
        for (const BoundField& field : current.payload->bindings) {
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
        } else if (command.op == Operation::Parent || command.op == Operation::Transform) {
            // Moving an ancestor can overflow a descendant's composed transform.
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
    uint32_t addedComponents = 0;
    uint32_t addedEntities = 0;
    for (const Command& command : world.commands) {
        if (command.op == Operation::Parent || command.op == Operation::Transform) {
            editHierarchy = true;
        } else if (command.op != Operation::Field) {
            structural = true;
            addedComponents += command.op == Operation::Component;
            addedEntities += command.op == Operation::Entity;
        }
    }
    // Structural edits own complete candidate tables. Pure value edits stage
    // only touched components and copy the hierarchy only when it can change.
    if (next.info.revision == UINT64_MAX || !created.Reserve(world.creates)) {
        return Full();
    }
    if (addedComponents) {
        const uint32_t estimate = addedComponents > live.info.components ? addedComponents : live.info.components;
        if (!components.Reserve(estimate) || !next.components.Reserve(estimate) || !prepared.Reserve(addedComponents)) {
            return Full();
        }
    }
    if ((structural || editHierarchy) &&
        (!next.entities.Reserve(addedEntities) || !Copy(next.entities, live.entities.Data(), live.entities.Size()))) {
        return Full();
    }
    if (structural && (!Copy(next.collections, live.collections.Data(), live.collections.Size()) ||
                       !Copy(next.components, live.components.Data(), live.components.Size()))) {
        return Full();
    }
    for (const Entity& row : next.entities) {
        if (row.active && row.view.origin.siteCount && !row.sites) {
            return Full();
        }
    }
    for (const Component& row : next.components) {
        if (row.active) {
            if (!row.payload) {
                return Full();
            }
            if (addedComponents) {
                Outcome result = Index(row.ref.entity, row.payload->ops, row.localId, row.ref.slot);
                if (result.status != Status::Ok) {
                    return result;
                }
            }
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
    Outcome result = structural || editHierarchy ? Refresh() : Outcome{};
    if (result.status == Status::Ok) {
        result = Verify();
        if (result.status != Status::Ok) {
            result.index = SourceCommand(result.origin);
        }
    }
    return result;
}

void Transaction::Publish() noexcept {
    State& live = world.live;
    ++next.info.revision;
    if (structural) {
        State retired(std::move(live));
        live = std::move(next);
        next = std::move(retired);
        return;
    }
    // Hold every old payload in the journal until publication and EndEdit are
    // complete. Even a provider's retire callback must see the whole new state.
    for (Component& patch : next.components) {
        Component& row = live.components[patch.ref.slot];
        auto old = std::move(row.payload);
        row.payload = std::move(patch.payload);
        patch.payload = std::move(old);
    }
    if (editHierarchy) {
        live.entities = std::move(next.entities);
    }
    live.info = next.info;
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
    transaction.Publish();
    for (const Published& item : transaction.created) {
        out[item.draft.index] = item;
    }
    required = world->creates;
    world->EndEdit();
    return {};
}

} // namespace nova::world
