#include "changes.hpp"

namespace nova::resources::detail {
namespace {

Result CarryPriorities(const Catalog& active, const Directory& next, Array<Need>& needs,
                       Array<Priority>& priorities) noexcept {
    for (size_t i = 0; i < active.blocks.Size(); ++i) {
        const Resident& resident = active.blocks[i];
        const Priority priority = resident.data.data ? resident.priority : Priority::Normal;
        if (!priorities.TryPushBack(priority)) {
            return Fail(Status::Capacity, Fault::Memory);
        }
        if (priority == Priority::Normal) {
            continue;
        }
        const Entry& entry = active.directory.entries[i];
        const Key key{entry.guid, 0, 0, entry.type};
        uint32_t index = kNone;
        const Result found = Lookup(next, key, index);
        if (found.status != Status::Ok) {
            if (priority == Priority::Fixed) {
                return found;
            }
            continue;
        }
        needs[index] = {true, priority};
    }
    return {};
}

Result SelectBinding(const Directory& next, const Reader& reader, Planned& plan) noexcept {
    // A batch may currently show a placeholder. Always retry the original choice in the new directory.
    plan.actual = reader.role == Role::Batch ? reader.choice.requested : reader.lease.key;
    const Result requested = Lookup(next, plan.actual, plan.entry);
    if (requested.status == Status::Ok || reader.role != Role::Batch || !reader.choice.fallback.guid ||
        (requested.fault != Fault::Key && requested.fault != Fault::LocalId)) {
        return requested;
    }
    const Key& fallback = reader.choice.fallback;
    if (fallback.type != Kind::Texture) {
        return Fail(Status::Invalid, Fault::Type, File::Catalog, fallback.guid);
    }
    const Result substitute = Lookup(next, fallback, plan.entry);
    if (substitute.status != Status::Ok) {
        return requested;
    }
    plan.actual = fallback;
    return {};
}

Result PlanBindings(const Store& store, const Directory& next, Array<Planned>& bindings) noexcept {
    for (uint32_t slot = 0; slot < store.readers.Size(); ++slot) {
        const Reader& reader = store.readers[slot];
        if (reader.role == Role::Detached) {
            continue;
        }
        if (reader.catalog != store.active.Get() || reader.lease.version != store.active->directory.info.version) {
            return Fail(Status::Stale, Fault::Version, File::Catalog, reader.lease.key.guid);
        }
        Planned plan{slot, reader.lease, reader.role};
        const Result selected = SelectBinding(next, reader, plan);
        if (selected.status != Status::Ok) {
            return selected;
        }
        if (!Append(bindings, plan)) {
            return Fail(Status::Capacity, Fault::Memory);
        }
        if (plan.role == Role::Scene && !store.worlds.capture) {
            return Fail(Status::Stale, Fault::Version, File::Catalog, plan.before.key.guid);
        }
    }
    return {};
}

void IncludeDependencies(const Directory& next, Array<Need>& needs) noexcept {
    // Startup is closed and precedes on-demand. Within each pack dependencies precede users.
    // One reverse pass therefore reaches every nested dependency without pinning it.
    for (size_t i = next.packed.Size(); i > 0; --i) {
        const uint32_t index = next.packed[i - 1];
        if (!needs[index].needed) {
            continue;
        }
        const Range range = next.entries[index].dependencies;
        for (uint32_t j = 0; j < range.count; ++j) {
            needs[next.dependencies[range.first + j]].needed = true;
        }
    }
}

} // namespace

Result PlanChange(Store& store, Candidate& candidate) noexcept {
    if (!store.active || !candidate.image) {
        return Fail(Status::Invalid, Fault::Version);
    }
    const Catalog& active = *store.active;
    const Directory& next = candidate.image->directory;
    Array<Need> needs(candidate.needs.GetAllocator());
    Array<Planned> bindings(candidate.bindings.GetAllocator());
    Array<Priority> priorities(candidate.priorities.GetAllocator());
    if (!needs.Reserve(next.entries.Size()) || !priorities.Reserve(active.blocks.Size())) {
        return Fail(Status::Capacity, Fault::Memory);
    }
    for (size_t i = 0; i < next.entries.Size(); ++i) {
        if (!needs.TryPushBack(Need{next.entries[i].pack == File::Startup, Priority::Normal})) {
            return Fail(Status::Capacity, Fault::Memory);
        }
    }
    const Result carried = CarryPriorities(active, next, needs, priorities);
    if (carried.status != Status::Ok) {
        return carried;
    }
    const Result selected = PlanBindings(store, next, bindings);
    if (selected.status != Status::Ok) {
        return selected;
    }
    candidate.bindings = std::move(bindings);
    // Capture even an empty set. Prepared prefabs can precede acquisition
    // of their first texture, and must also expire at a successful switch.
    if (store.worlds.capture) {
        const Result result = store.worlds.capture(store.worlds.context, store, candidate);
        if (result.status != Status::Ok) {
            return result;
        }
    }
    // A validated scene update can redirect a reader. Only the final keys
    // join the startup and priority roots, even on a late plan rebuild.
    for (const Planned& plan : candidate.bindings) {
        needs[plan.entry].needed = true;
    }
    IncludeDependencies(next, needs);
    candidate.needs = std::move(needs);
    candidate.priorities = std::move(priorities);
    return {};
}

} // namespace nova::resources::detail
