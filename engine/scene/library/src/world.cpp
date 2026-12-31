#include "world_internal.hpp"

namespace nova::world {

namespace detail {

static void ReleaseAll(const Resources& resources, Array<BoundField>& bindings) noexcept {
    while (!bindings.IsEmpty()) {
        resources.release(resources.context, bindings[bindings.Size() - 1].binding);
        bindings.PopBack();
    }
}

Payload::~Payload() {
    ReleaseAll(resources, bindings);
    if (object) {
        ops.retire(ops.context, object);
    }
}

Image::~Image() {
    ReleaseAll(resources, bindings);
}

Outcome Access(const Store& store, bool write, bool draining) noexcept {
    RuntimeInfo info{};
    const Status status = QueryRuntime(store.runtime, info);
    if (status != Status::Ok) {
        return Error(status, status == Status::Stale ? Reason::StaleRuntime : Reason::WrongRuntime);
    }
    if (!draining && (store.stopping || info.stopRequested)) {
        return Error(Status::Cancelled, Reason::StaleRuntime);
    }
    if (info.state != RuntimeState::Ready && info.state != RuntimeState::InFrame &&
        !(draining && info.state == RuntimeState::Stopping)) {
        return Error(Status::Conflict, Reason::Busy);
    }
    if (write && store.busy) {
        return Error(Status::Conflict, Reason::Busy);
    }
    return {};
}

Outcome ValidateWorld(const Store& store, WorldRef ref, ComponentRef origin) noexcept {
    if (ref.runtime != store.runtime) {
        RuntimeInfo info{};
        if (QueryRuntime(ref.runtime, info) == Status::Stale) {
            return Error(Status::Stale, Reason::StaleRuntime, origin);
        }
        return Error(Status::Invalid, Reason::WrongRuntime, origin);
    }
    const WorldSlot* slot = store.worlds.TryGet(ref.slot);
    if (ref.store != store.identity || !slot || !slot->active || slot->generation != ref.generation) {
        return Error(Status::Stale, Reason::StaleWorld, origin);
    }
    return {};
}

Outcome Lookup(Store& store, Edit edit, World*& world) noexcept {
    Outcome result = Access(store, true);
    if (result.status == Status::Ok) {
        result = ValidateWorld(store, edit.world, {{edit.world}});
    }
    if (result.status != Status::Ok) {
        return result;
    }
    world = store.worlds[edit.world.slot].value.Get();
    if (!edit.serial || world->edit != edit) {
        return Error(Status::Stale, Reason::StaleEdit, {{edit.world}});
    }
    return {};
}

Outcome ValidateEntity(const State& state, EntityRef ref) noexcept {
    const Entity* row = state.entities.TryGet(ref.slot);
    if (!row || !row->active || row->view.ref != ref) {
        return Error(Status::Stale, Reason::StaleEntity, {ref});
    }
    return {};
}

Outcome ValidateComponent(const State& state, ComponentRef ref) noexcept {
    const Component* row = state.components.TryGet(ref.slot);
    if (!row || !row->active || row->ref != ref) {
        return Error(Status::Stale, Reason::StaleComponent, ref);
    }
    return {};
}

} // namespace detail

namespace {

using namespace detail;

Outcome Resolve(Store& store, ComponentRef origin, bool write, World*& world) noexcept {
    const WorldRef ref = origin.entity.world;
    Outcome result = Access(store, write);
    if (result.status == Status::Ok) {
        result = ValidateWorld(store, ref, origin);
    }
    if (result.status == Status::Ok) {
        world = store.worlds[ref.slot].value.Get();
    }
    return result;
}

Outcome Append(Store& store, Edit edit, Command&& command, Kind kind = Kind::None, Draft* draft = nullptr) noexcept {
    World* world = nullptr;
    Outcome result = Lookup(store, edit, world);
    if (result.status != Status::Ok) {
        return result;
    }
    Origin& origin = command.entity.origin;
    ComponentDesc& component = command.component;
    if ((origin.siteCount && !origin.sites) || (component.fieldCount && !component.fields)) {
        return Error(Status::Invalid, Reason::Field);
    }
    const auto allocator = store.heap.Context();
    if (origin.siteCount) {
        command.sites = MakeShared<Array<uint64_t>>(allocator, allocator);
        if (!command.sites || !Copy(*command.sites, origin.sites, origin.siteCount)) {
            return Full();
        }
    }
    origin.sites = command.sites ? command.sites->Data() : nullptr;
    command.fields = Array<Field>(allocator);
    if (!Copy(command.fields, component.fields, component.fieldCount)) {
        return Full();
    }
    component.fields = command.fields.Data();
    if (!Grow(world->commands) || !world->commands.TryPushBack(std::move(command))) {
        return Full();
    }
    if (draft) {
        *draft = {edit, kind, world->creates++};
    }
    return {};
}

Outcome Match(Store& store, EntityRef entity, uint64_t type, ComponentRef* out, uint32_t capacity,
              uint32_t& required, bool single) noexcept {
    World* world = nullptr;
    Outcome result = Resolve(store, {entity}, false, world);
    if (result.status == Status::Ok) {
        result = ValidateEntity(world->live, entity);
    }
    if (result.status != Status::Ok) {
        return result;
    }
    if (!type || (capacity && !out)) {
        return Error(Status::Invalid, Reason::Field, {entity, type});
    }
    const auto matches = [entity, type](const Component& row) noexcept {
        return row.active && row.ref.entity == entity && row.ref.type == type;
    };
    uint32_t count = 0;
    for (const Component& row : world->live.components) {
        if (matches(row)) {
            ++count;
        }
    }
    if (single && count != 1) {
        return count ? Error(Status::Conflict, Reason::Ambiguous, {entity, type})
                     : Error(Status::Unavailable, Reason::Missing, {entity, type});
    }
    required = count;
    if (capacity < count) {
        return Full();
    }
    for (const Component& row : world->live.components) {
        if (matches(row)) {
            *out++ = row.ref;
        }
    }
    return {};
}

Outcome CopyImage(Store& store, const State& live, Image& image) noexcept {
    image.info = live.info;
    size_t bindingCount = 0;
    for (const Component& row : live.components) {
        if (row.active) {
            if (row.payload->bindings.Size() > UINT32_MAX - bindingCount) {
                return Full();
            }
            bindingCount += row.payload->bindings.Size();
        }
    }
    // Finish reserving the contiguous ranges before recording any view pointers.
    if (!image.entities.Reserve(live.info.entities) || !image.sites.Reserve(live.info.entities) ||
        !image.components.Reserve(live.info.components) || !image.fields.Reserve(live.info.components) ||
        !image.bindings.Reserve(bindingCount)) {
        return Full();
    }
    for (const Entity& row : live.entities) {
        if (row.active && (!image.entities.TryPushBack(row.view) || !image.sites.TryPushBack(row.sites) ||
                           (row.sites && !image.sites[image.sites.Size() - 1]))) {
            return Full();
        }
    }
    const Resources& resources = store.resources;
    for (const Component& row : live.components) {
        if (!row.active) {
            continue;
        }
        ComponentView view = row.View();
        Array<Field> fields(store.heap.Context());
        if (!Copy(fields, view.fields, view.fieldCount) || !image.fields.TryPushBack(std::move(fields))) {
            return Full();
        }
        view.fields = image.fields[image.fields.Size() - 1].Data();
        const size_t first = image.bindings.Size();
        for (const BoundField& source : row.payload->bindings) {
            BoundField retained{source.field};
            const Status status = resources.retain(resources.context, source.binding, retained.binding);
            if (status != Status::Ok) {
                return Error(status, Reason::Resource, row.ref, source.field);
            }
            if (!image.bindings.TryPushBack(retained)) {
                resources.release(resources.context, retained.binding);
                return Full();
            }
            if (!retained.binding.lease || retained.binding.key != source.binding.key ||
                retained.binding.version != source.binding.version) {
                return Error(Status::Stale, Reason::Resource, row.ref, source.field);
            }
        }
        view.bindings = view.bindingCount ? image.bindings.Data() + first : nullptr;
        if (!image.components.TryPushBack(view)) {
            return Full();
        }
    }
    return Access(store, false);
}

Outcome FindImage(Store& store, Snapshot key, bool write, size_t& index) noexcept {
    Outcome result = Access(store, write, true);
    if (result.status != Status::Ok) {
        return result;
    }
    // World generations may have advanced since capture. Match the complete
    // saved identity without resolving the current occupant of its slot.
    for (index = 0; index < store.images.Size(); ++index) {
        const Snapshot& saved = store.images[index]->key;
        if (key.serial == saved.serial && key.world == saved.world) {
            return {};
        }
    }
    return Error(Status::Stale, Reason::StaleSnapshot, {{key.world}});
}

} // namespace

Outcome OpenWorld(Store& store, WorldRef& out) noexcept {
    Outcome result = detail::Access(store, true);
    if (result.status != Status::Ok) {
        return result;
    }
    auto value = MakeUnique<detail::World>(store.heap.Context(), store.heap.Context());
    uint32_t index = 0;
    if (!value || !detail::Claim(store.worlds, index)) {
        return detail::Full();
    }
    auto& slot = store.worlds[index];
    slot.value = std::move(value);
    out = {store.runtime, store.identity, index, slot.generation};
    return {};
}

Outcome CloseWorld(Store& store, WorldRef ref) noexcept {
    detail::World* world = nullptr;
    Outcome result = Resolve(store, {{ref}}, true, world);
    if (result.status == Status::Ok) {
        detail::Guard guard(store);
        auto& slot = store.worlds[ref.slot];
        slot.Retire();
        slot.value.Reset();
    }
    return result;
}

Outcome QueryWorld(Store& store, WorldRef ref, WorldInfo& out) noexcept {
    detail::World* world = nullptr;
    Outcome result = Resolve(store, {{ref}}, false, world);
    if (result.status == Status::Ok) {
        out = world->live.info;
    }
    return result;
}

Outcome Begin(Store& store, WorldRef ref, Edit& out) noexcept {
    detail::World* world = nullptr;
    Outcome result = Resolve(store, {{ref}}, true, world);
    if (result.status != Status::Ok) {
        return result;
    }
    if (world->edit.serial) {
        return detail::Error(Status::Conflict, Reason::Busy, {{ref}});
    }
    if (store.serial == UINT64_MAX) {
        return detail::Full();
    }
    world->edit = {ref, ++store.serial};
    out = world->edit;
    return {};
}

Outcome StageCollection(Store& store, Edit edit, uint64_t asset, Draft& out) noexcept {
    detail::Command command(detail::Operation::Collection);
    command.asset = asset;
    return Append(store, edit, std::move(command), Kind::Collection, &out);
}

Outcome StageEntity(Store& store, Edit edit, const EntityDesc& desc, Draft& out) noexcept {
    detail::Command command(detail::Operation::Entity);
    command.entity = desc;
    return Append(store, edit, std::move(command), Kind::Entity, &out);
}

Outcome StageComponent(Store& store, Edit edit, const ComponentDesc& desc, Draft& out) noexcept {
    detail::Command command(detail::Operation::Component);
    command.component = desc;
    return Append(store, edit, std::move(command), Kind::Component, &out);
}

Outcome StageParent(Store& store, Edit edit, EntityTarget child, EntityTarget parent, ParentMode mode) noexcept {
    detail::Command command(detail::Operation::Parent);
    command.component.entity = child;
    command.entity.parent = parent;
    command.mode = mode;
    return Append(store, edit, std::move(command));
}

Outcome StageTransform(Store& store, Edit edit, EntityTarget target, Matrix local) noexcept {
    detail::Command command(detail::Operation::Transform);
    command.component.entity = target;
    command.entity.local = local;
    return Append(store, edit, std::move(command));
}

Outcome StageField(Store& store, Edit edit, ComponentRef target, const Field& field) noexcept {
    detail::Command command(detail::Operation::Field);
    command.target = target;
    command.component.fields = &field;
    command.component.fieldCount = 1;
    return Append(store, edit, std::move(command));
}

Outcome StageRemove(Store& store, Edit edit, ComponentRef target) noexcept {
    detail::Command command(detail::Operation::RemoveComponent);
    command.target = target;
    return Append(store, edit, std::move(command));
}

Outcome StageRemove(Store& store, Edit edit, EntityRef target) noexcept {
    detail::Command command(detail::Operation::RemoveEntity);
    command.target.entity = target;
    return Append(store, edit, std::move(command));
}

Outcome StageUnload(Store& store, Edit edit, CollectionRef collection) noexcept {
    detail::Command command(detail::Operation::Unload);
    command.collection = collection;
    return Append(store, edit, std::move(command));
}

Outcome Discard(Store& store, Edit edit) noexcept {
    detail::World* world = nullptr;
    Outcome result = detail::Lookup(store, edit, world);
    if (result.status == Status::Ok) {
        world->EndEdit();
    }
    return result;
}

Outcome ReadEntity(Store& store, EntityRef ref, EntityView& out) noexcept {
    detail::World* world = nullptr;
    Outcome result = Resolve(store, {ref}, false, world);
    if (result.status == Status::Ok) {
        result = detail::ValidateEntity(world->live, ref);
    }
    if (result.status == Status::Ok) {
        out = world->live.entities[ref.slot].view;
    }
    return result;
}

Outcome ReadComponent(Store& store, ComponentRef ref, ComponentView& out) noexcept {
    detail::World* world = nullptr;
    Outcome result = Resolve(store, ref, false, world);
    if (result.status == Status::Ok) {
        result = detail::ValidateComponent(world->live, ref);
    }
    if (result.status == Status::Ok) {
        out = world->live.components[ref.slot].View();
    }
    return result;
}

Outcome FindSingle(Store& store, EntityRef entity, uint64_t type, ComponentRef& out) noexcept {
    uint32_t required = 0;
    return Match(store, entity, type, &out, 1, required, true);
}

Outcome ListComponents(Store& store, EntityRef entity, uint64_t type, ComponentRef* out, uint32_t capacity,
                       uint32_t& required) noexcept {
    return Match(store, entity, type, out, capacity, required, false);
}

Outcome Capture(Store& store, WorldRef ref, Snapshot& out) noexcept {
    detail::World* world = nullptr;
    Outcome result = Resolve(store, {{ref}}, true, world);
    if (result.status != Status::Ok) {
        return result;
    }
    detail::Guard guard(store);
    const auto allocator = store.heap.Context();
    auto image = MakeUnique<detail::Image>(allocator, allocator, store.resources);
    if (!image || store.serial == UINT64_MAX || !detail::Grow(store.images)) {
        return detail::Full();
    }
    result = CopyImage(store, world->live, *image);
    if (result.status != Status::Ok) {
        return result;
    }
    const Snapshot key{ref, store.serial + 1};
    image->key = key;
    if (!store.images.TryPushBack(std::move(image))) {
        return detail::Full();
    }
    ++store.serial;
    out = key;
    return {};
}

Outcome ReadSnapshot(Store& store, Snapshot key, SnapshotView& out) noexcept {
    size_t index = 0;
    Outcome result = FindImage(store, key, false, index);
    if (result.status == Status::Ok) {
        const detail::Image& image = *store.images[index];
        out = {image.info, image.entities.Data(), image.components.Data()};
    }
    return result;
}

Outcome ReleaseSnapshot(Store& store, Snapshot key) noexcept {
    size_t index = 0;
    Outcome result = FindImage(store, key, true, index);
    if (result.status == Status::Ok) {
        detail::Guard guard(store);
        // Unlink first. Lease release may call back into read-only queries.
        auto old = std::move(store.images[index]);
        if (index + 1 != store.images.Size()) {
            store.images[index] = std::move(store.images[store.images.Size() - 1]);
        }
        store.images.PopBack();
    }
    return result;
}

namespace {

// Use exactly the same order for the bridge's inventory and the final check.
template <class Inspect> Outcome InspectBindings(const Store& store, const Inspect& inspect) noexcept {
    for (const auto& slot : store.worlds) {
        if (!slot.active) {
            continue;
        }
        for (const auto& row : slot.value->live.components) {
            if (!row.active) {
                continue;
            }
            for (const BoundField& value : row.payload->bindings) {
                const Outcome result = inspect(row.ref, value);
                if (result.status != Status::Ok) {
                    return result;
                }
            }
        }
    }
    return {};
}

bool SameOwner(const Resources& active, const Resources& owner) noexcept {
    return active.context && active.context == owner.context && active.current && active.current == owner.current &&
           active.acquire && active.acquire == owner.acquire && active.retain && active.retain == owner.retain &&
           active.read && active.read == owner.read && active.check && active.check == owner.check && active.release &&
           active.release == owner.release;
}

bool HasRevision(const Version& version) noexcept {
    for (uint8_t byte : version.revision) {
        if (byte) {
            return true;
        }
    }
    return false;
}

} // namespace

Outcome VisitBindings(Store& store, void* context, BindingVisitor visitor, uint64_t& coverage) noexcept {
    Outcome result = detail::Access(store, true);
    if (result.status != Status::Ok) {
        return result;
    }
    if (!visitor) {
        return detail::Error(Status::Invalid, Reason::Field);
    }
    detail::Guard guard(store);
    uint64_t visited = 0;
    result = InspectBindings(store, [&](ComponentRef ref, const BoundField& value) noexcept -> Outcome {
        const Status status = visitor(context, ref, value);
        if (status != Status::Ok) {
            return detail::Error(status, Reason::Resource, ref, value.field);
        }
        const Outcome access = detail::Access(store, false);
        if (access.status != Status::Ok) {
            return access;
        }
        if (visited == UINT64_MAX) {
            return detail::Full();
        }
        ++visited;
        return {};
    });
    if (result.status == Status::Ok) {
        coverage = visited;
    }
    return result;
}

Outcome detail::BindingExchange::Rebind(Store& store, const Resources& owner, const Version& baseline,
                                        const Version& target, const BindingRow* rows, uint32_t count) noexcept {
    Outcome result = Access(store, true);
    if (result.status != Status::Ok) {
        return result;
    }
    if (baseline.runtime != store.runtime || target.runtime != store.runtime) {
        return Error(Status::Invalid, Reason::WrongRuntime);
    }
    if (!SameOwner(store.resources, owner) || (count && !rows) || !HasRevision(baseline) || !HasRevision(target)) {
        return Error(Status::Invalid, Reason::Resource);
    }
    if (!baseline.mount || baseline.mount == UINT64_MAX || target.mount != baseline.mount + 1 ||
        target.device != baseline.device) {
        return Error(Status::Stale, Reason::Resource);
    }
    Guard guard(store);
    uint32_t index = 0;
    result = InspectBindings(store, [&](ComponentRef ref, const BoundField& value) noexcept -> Outcome {
        const Binding& live = value.binding;
        if (index == count || rows[index].component != ref || rows[index].field != value.field ||
            rows[index].binding.key != live.key || !live.lease || rows[index].binding.lease != live.lease ||
            rows[index].binding.version != baseline || live.version != baseline) {
            return {Status::Stale, Reason::Resource, index, value.field, ref};
        }
        ++index;
        return {};
    });
    if (result.status != Status::Ok) {
        return result;
    }
    if (index != count) {
        return {Status::Stale, Reason::Resource, index};
    }

    // Nothing can fail or call out after this point. Prepared prefabs also
    // belong to the old mount in worlds without any live texture bindings.
    for (auto& slot : store.worlds) {
        if (!slot.active) {
            continue;
        }
        World& world = *slot.value;
        world.expiredPrefab = world.prefabEdit;
        for (auto& row : world.live.components) {
            if (row.active) {
                for (BoundField& value : row.payload->bindings) {
                    value.binding.version = target;
                }
            }
        }
    }
    return {};
}

Outcome Advance(Store& store, WorldRef ref, uint64_t deltaNs) noexcept {
    detail::World* world = nullptr;
    Outcome result = Resolve(store, {{ref}}, true, world);
    if (result.status != Status::Ok) {
        return result;
    }
    if (!deltaNs) {
        return detail::Error(Status::Invalid, Reason::Field, {{ref}});
    }
    if (world->live.info.advances == UINT64_MAX) {
        return detail::Full();
    }
    ++world->live.info.advances;
    return {};
}

} // namespace nova::world
