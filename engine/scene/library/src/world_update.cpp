#include <nova/world_update.hpp>

#include "world_internal.hpp"

#include <string.h>
#include <utility>

namespace nova::world::detail {
namespace {

bool SameOrigin(const Origin& origin, const TextureUpdate& update) noexcept {
    if (origin.root != update.root || origin.asset != update.asset || origin.node != update.node ||
        origin.siteCount != update.siteCount) {
        return false;
    }
    for (uint32_t i = 0; i < origin.siteCount; ++i) {
        if (origin.sites[i] != update.sites[i]) {
            return false;
        }
    }
    return true;
}

// Snapshots can have the same key and version but hold different leases.
// Even a new write of the old value invalidates the captured revision.
Outcome Locate(const Store& store, const TextureUpdate& update, const State*& state) noexcept {
    const auto ref = update.component;
    const auto world = ref.entity.world;
    const TextureKey& key = update.after;
    if (!update.root || !update.asset || !update.localId || !update.field ||
        update.siteCount > sizeof(update.sites) / sizeof(update.sites[0]) || !key.guid || key.hasLocalId > 1 ||
        (!key.hasLocalId && key.localId) || key.guid == update.before.key.guid) {
        return Error(Status::Invalid, Reason::Field, ref, update.field);
    }
    Outcome result = ValidateWorld(store, world, ref);
    if (result.status != Status::Ok) {
        return result;
    }
    const World& target = *store.worlds[world.slot].value;
    if (target.edit.serial) {
        return Error(Status::Conflict, Reason::Busy, ref, update.field);
    }
    const State& live = target.live;
    if (live.info.revision != update.revision) {
        return Error(Status::Stale, Reason::StaleComponent, ref, update.field);
    }
    if (live.info.revision == UINT64_MAX) {
        return Full();
    }
    result = ValidateEntity(live, ref.entity);
    if (result.status == Status::Ok) {
        result = ValidateComponent(live, ref);
    }
    if (result.status != Status::Ok) {
        return result;
    }
    const EntityView& entity = live.entities[ref.entity.slot].view;
    const Collection* owner = live.collections.TryGet(update.collection.slot);
    if (update.collection.world != world || entity.owner != update.collection || !owner || !owner->active ||
        owner->generation != update.collection.generation || owner->asset != update.root) {
        return Error(Status::Stale, Reason::StaleCollection, ref, update.field);
    }
    const auto& component = live.components[ref.slot];
    if (!SameOrigin(entity.origin, update) || component.localId != update.localId) {
        return Error(Status::Stale, Reason::StaleComponent, ref, update.field);
    }
    const auto& before = update.before;
    for (const BoundField& row : component.payload->bindings) {
        if (row.field == update.field && before.lease && row.binding.lease == before.lease &&
            row.binding.key == before.key && row.binding.version == before.version) {
            state = &live;
            return {};
        }
    }
    return Error(Status::Stale, Reason::Resource, ref, update.field);
}

bool SameValue(const State& state, const Field& before, const Field& after) noexcept {
    switch (before.kind) {
        case FieldKind::Float32:
            // The committed value is finite. Keep its exact bits including signed zero.
            return memcmp(&before.scalar, &after.scalar, sizeof(before.scalar)) == 0;
        case FieldKind::UInt32:
            return before.integer == after.integer;
        case FieldKind::Entity:
            return after.target.draft == Draft{} && before.target.ref == after.target.ref &&
                   ValidateEntity(state, after.target.ref).status == Status::Ok;
        case FieldKind::Texture:
            return before.texture == after.texture;
    }
    return false;
}

// The provider receives one delta but returns a complete immutable definition.
// The published IDs are unique. Require a single match per old ID in any order.
Outcome CheckFields(const State& state, const TextureUpdate& update, const Payload& prepared) noexcept {
    const auto& old = *state.components[update.component.slot].payload;
    if (!prepared.fields || prepared.count != old.count || &prepared.ops != &old.ops) {
        return Error(Status::Invalid, Reason::Field, update.component, update.field);
    }
    bool changed = false;
    for (uint32_t i = 0; i < old.count; ++i) {
        const Field& before = old.fields[i];
        const Field* after = nullptr;
        for (uint32_t j = 0; j < prepared.count; ++j) {
            if (prepared.fields[j].id == before.id) {
                if (after) {
                    return Error(Status::Invalid, Reason::Duplicate, update.component, before.id);
                }
                after = &prepared.fields[j];
            }
        }
        if (!after || after->kind != before.kind) {
            return Error(Status::Invalid, Reason::Field, update.component, before.id);
        }
        if (before.id == update.field) {
            if (before.kind != FieldKind::Texture || before.texture != update.before.key ||
                after->texture != update.after) {
                return Error(Status::Invalid, Reason::Field, update.component, before.id);
            }
            changed = true;
        } else if (!SameValue(state, before, *after)) {
            return Error(Status::Invalid, Reason::Field, update.component, before.id);
        }
    }
    return changed ? Outcome{} : Error(Status::Invalid, Reason::Field, update.component, update.field);
}

// Never take ownership of an object that already belongs to a World.
bool PublishedObject(const Store& store, const void* object) noexcept {
    for (const auto& slot : store.worlds) {
        if (slot.active) {
            for (const Component& row : slot.value->live.components) {
                if (row.active && row.payload->object == object) {
                    return true;
                }
            }
        }
    }
    return false;
}

} // namespace

Outcome FieldExchange::Prepare(Store& store, const TextureUpdate& update, uint64_t& id) noexcept {
    Outcome result = Access(store, true);
    if (result.status != Status::Ok) {
        return result;
    }
    if (store.updateSerial || store.replacement) {
        return Error(Status::Conflict, Reason::Busy, update.component, update.field);
    }
    if (store.nextReplacement == UINT64_MAX) {
        return Full();
    }
    const State* state = nullptr;
    result = Locate(store, update, state);
    if (result.status != Status::Ok) {
        return result;
    }
    Guard guard(store);
    const Payload& active = *state->components[update.component.slot].payload;
    const TypeOps& ops = active.ops;
    const auto allocator = store.heap.Context();
    auto fresh = MakeShared<Payload>(allocator, allocator, store.resources, ops);
    if (!fresh) {
        return Full();
    }
    // The resource candidate owns residency. Acquiring here would look up the
    // target in the old directory and allocate a second live lease.
    Field delta{update.field, FieldKind::Texture};
    delta.texture = update.after;
    uint64_t failed = 0;
    void* object = nullptr;
    Status status = ops.prepare(ops.context, active.object, &delta, 1, object, failed);
    if (status != Status::Ok) {
        return Error(status, status == Status::Capacity ? Reason::Capacity : Reason::Field, update.component, failed);
    }
    if (!object || PublishedObject(store, object)) {
        return Error(Status::Invalid, Reason::Field, update.component, update.field);
    }
    fresh->object = object;
    status = ops.read(ops.context, object, fresh->fields, fresh->count);
    if (status != Status::Ok) {
        return Error(status, Reason::Field, update.component, update.field);
    }
    result = CheckFields(*state, update, *fresh);
    if (result.status == Status::Ok) {
        result = Access(store, false);
    }
    if (result.status != Status::Ok) {
        return result;
    }
    store.replacement = std::move(fresh);
    store.replacementId = ++store.nextReplacement;
    id = store.replacementId;
    return {};
}

Outcome FieldExchange::Validate(Store& store, const TextureUpdate& update, uint64_t id) noexcept {
    Outcome result = Access(store, true);
    if (result.status != Status::Ok) {
        return result;
    }
    if (!id || id != store.replacementId || !store.replacement) {
        return Error(Status::Stale, Reason::StaleEdit, update.component, update.field);
    }
    const State* state = nullptr;
    result = Locate(store, update, state);
    return result.status == Status::Ok ? CheckFields(*state, update, *store.replacement) : result;
}

void FieldExchange::Commit(Store& store, const TextureUpdate& update) noexcept {
    // The bridge has validated the entire inventory and advanced its versions.
    // Transfer only the object and its borrowed fields. Retire neither here.
    State& live = store.worlds[update.component.entity.world.slot].value->live;
    Payload& active = *live.components[update.component.slot].payload;
    Payload& prepared = *store.replacement;
    std::swap(active.object, prepared.object);
    std::swap(active.fields, prepared.fields);
    std::swap(active.count, prepared.count);
    for (BoundField& row : active.bindings) {
        if (row.field == update.field) {
            row.binding.key = update.after;
            break;
        }
    }
    ++live.info.revision;
}

Outcome FieldExchange::Reserve(Store& store, uint64_t base, uint64_t serial, uint64_t replacement) noexcept {
    Outcome result = Access(store, true);
    if (result.status != Status::Ok) {
        return result;
    }
    if (store.updateSerial) {
        return Error(Status::Conflict, Reason::Busy);
    }
    if (!base || !serial || replacement != store.replacementId) {
        return Error(Status::Stale, Reason::StaleEdit);
    }
    // Content-only tickets also own the slot until collection.
    Guard guard(store);
    store.updateBase = base;
    store.updateSerial = serial;
    store.updateReplacement = replacement;
    return {};
}

Outcome FieldExchange::Collect(Store& store, uint64_t base, uint64_t serial, uint64_t replacement) noexcept {
    // A failed enqueue may have requested stop after the reservation.
    Outcome result = Access(store, true, true);
    if (result.status != Status::Ok) {
        return result;
    }
    if (!serial || serial != store.updateSerial || base != store.updateBase || replacement != store.updateReplacement) {
        return Error(Status::Stale, Reason::StaleEdit);
    }
    Guard guard(store);
    store.updateBase = 0;
    store.updateSerial = 0;
    store.updateReplacement = 0;
    Finish(store, replacement);
    return {};
}

void FieldExchange::Finish(Store& store, uint64_t id) noexcept {
    if (!id || id != store.replacementId) {
        return;
    }
    // Invalidate first. A nested release must preserve any outer write guard.
    store.replacementId = 0;
    if (store.busy) {
        store.replacement = {};
    } else {
        Guard guard(store);
        store.replacement = {};
    }
}

} // namespace nova::world::detail
