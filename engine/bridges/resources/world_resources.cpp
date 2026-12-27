#include <nova/world_resources_bridge.hpp>

#if defined(NOVA_WORLD_UPDATES) && NOVA_WORLD_UPDATES
#include <nova/world_update_bridge.hpp>
#endif

#include "changes.hpp"

#include <string.h>

namespace nova::world::detail {

struct BindingPublisher {
#if defined(NOVA_WORLD_UPDATES) && NOVA_WORLD_UPDATES
    static Outcome Prepare(Store& store, const TextureUpdate& field, uint64_t& replacement) noexcept {
        return FieldExchange::Prepare(store, field, replacement);
    }
    static Outcome Validate(Store& store, const TextureUpdate& field, uint64_t replacement) noexcept {
        return FieldExchange::Validate(store, field, replacement);
    }
    static void Commit(Store& store, const TextureUpdate& field) noexcept {
        FieldExchange::Commit(store, field);
    }
    static Outcome Reserve(Store& store, uint64_t base, uint64_t serial, uint64_t replacement) noexcept {
        return FieldExchange::Reserve(store, base, serial, replacement);
    }
    static Outcome Collect(Store& store, uint64_t base, uint64_t serial, uint64_t replacement) noexcept {
        return FieldExchange::Collect(store, base, serial, replacement);
    }
    static void Finish(Store& store, uint64_t replacement) noexcept {
        FieldExchange::Finish(store, replacement);
    }
#endif
    static Outcome Publish(Store& store, const Resources& owner, const Version& baseline, const Version& target,
                           const BindingRow* rows, uint32_t count) noexcept {
        return BindingExchange::Rebind(store, owner, baseline, target, rows, count);
    }
};

} // namespace nova::world::detail

namespace nova::resources {
namespace {

Store* Resolve(void* context) noexcept {
    return context ? static_cast<ServiceConfig*>(context)->store : nullptr;
}

static_assert(sizeof(Digest::bytes) == sizeof(world::Version::revision));

Version FromWorld(const world::Version& value) noexcept {
    Version version{value.runtime, {}, value.mount, value.device};
    memcpy(version.revision.bytes, value.revision, sizeof(value.revision));
    return version;
}

world::Version ToWorld(const Version& value) noexcept {
    world::Version version{value.runtime, {}, value.mount, value.device};
    memcpy(version.revision, value.revision.bytes, sizeof(version.revision));
    return version;
}

Key FromWorld(const world::TextureKey& key) noexcept {
    return {key.guid, key.localId, key.hasLocalId, Kind::Texture, key.variant};
}

// Reconstruct the complete reader identity even for read and release. Looking
// up a current version here would silently change the meaning of an old lease.
Lease FromWorld(const world::Binding& binding) noexcept {
    return {FromWorld(binding.version), FromWorld(binding.key), binding.lease};
}

bool Empty(const world::Binding& binding) noexcept {
    return !binding.lease && binding.key == world::TextureKey{} && binding.version == world::Version{};
}

world::Binding ToWorld(const Lease& lease) noexcept {
    const Key& key = lease.key;
    return {{key.guid, key.localId, key.hasLocalId, key.variant}, ToWorld(lease.version), lease.serial};
}

Status CurrentVersion(void* context, world::Version& out) noexcept {
    Store* store = Resolve(context);
    if (!store) {
        return Status::Stale;
    }
    MountInfo info{};
    const Status status = Current(*store, info).status;
    if (status == Status::Ok) {
        out = ToWorld(info.version);
    }
    return status;
}

Status AcquireTexture(void* context, const world::TextureKey& key, const world::Version& version,
                      world::Binding& out) noexcept {
    Store* store = Resolve(context);
    if (!store) {
        return Status::Stale;
    }
    if (!Empty(out)) {
        return Status::Invalid;
    }
    Lease lease{};
    const Status status = Acquire(*store, FromWorld(key), FromWorld(version), lease).status;
    if (status == Status::Ok) {
        // The original binding belongs to the live component. Retain issues
        // a separate detached reader for snapshots and temporary draws.
        const size_t slot = static_cast<size_t>((lease.serial - 1) % store->readers.Size());
        store->readers[slot].role = detail::Role::Scene;
        out = ToWorld(lease);
    }
    return status;
}

Status RetainTexture(void* context, const world::Binding& source, world::Binding& out) noexcept {
    Store* store = Resolve(context);
    if (!store) {
        return Status::Stale;
    }
    if (!Empty(out)) {
        return Status::Invalid;
    }
    Lease lease{};
    const Status status = Retain(*store, FromWorld(source), lease).status;
    if (status == Status::Ok) {
        out = ToWorld(lease);
    }
    return status;
}

Status ReadTexture(void* context, const world::Binding& binding, world::TextureView& out) noexcept {
    Store* store = Resolve(context);
    if (!store) {
        return Status::Stale;
    }
    View view{};
    const Status status = Read(*store, FromWorld(binding), view).status;
    if (status != Status::Ok) {
        return status;
    }
    // View::bytes includes the block header and slice table. World exposes
    // only pixel bytes, with the stride of the original image for every slice.
    if (!view.pixels || !view.width || !view.height || view.width > UINT32_MAX / 4) {
        return Status::Invalid;
    }
    const uint32_t stride = view.width * 4;
    const uint64_t bytes = uint64_t{stride} * view.height;
    if (bytes > view.bytes) {
        return Status::Invalid;
    }
    out = {view.pixels, bytes, view.width, view.height, stride, view.x, view.y, view.sliceWidth, view.sliceHeight};
    return Status::Ok;
}

Status CheckTexture(void* context, const world::Binding& binding, const world::Version& version) noexcept {
    Store* store = Resolve(context);
    return store ? Check(*store, FromWorld(binding), FromWorld(version)).status : Status::Stale;
}

void ReleaseTexture(void* context, world::Binding& binding) noexcept {
    Store* store = Resolve(context);
    if (store) {
        Lease lease = FromWorld(binding);
        if (Release(*store, lease).status == Status::Ok) {
            binding = {};
        }
    }
}

bool OwnsWorlds(const Store& store, const world::ServiceConfig& worlds) noexcept {
    const world::Resources& api = worlds.resources;
    return worlds.store && store.ownerConfig && store.ownerConfig->store == &store &&
           api.context == store.ownerConfig && api.current == CurrentVersion && api.acquire == AcquireTexture &&
           api.retain == RetainTexture && api.read == ReadTexture && api.check == CheckTexture &&
           api.release == ReleaseTexture;
}

#if defined(NOVA_WORLD_UPDATES) && NOVA_WORLD_UPDATES
// Retain the initial intent across inventory rebuilds. The prepared object
// lives in the World so destroying the plan never calls a project provider.
struct Intent {
    const UpdateGate* live = nullptr;
    UpdateGate expected{};
    Digest sourceMap{};
    world::TextureUpdate field{};
    uint64_t replacement = 0;
};

Result Conflict(uint64_t guid = 0) noexcept {
    return detail::Fail(Status::Conflict, Fault::Version, File::None, guid);
}

Result ValidateIntent(world::Store& store, const Intent& intent) noexcept {
    if (!intent.live) {
        return {};
    }
    if (*intent.live != intent.expected) {
        return Conflict();
    }
    if (intent.replacement) {
        const auto result = world::detail::BindingPublisher::Validate(store, intent.field, intent.replacement);
        if (result.status != Status::Ok) {
            // A stale explicit edit cannot be retargeted during a replan.
            return Conflict(intent.field.before.key.guid);
        }
    }
    return {};
}
#endif

struct SceneRows {
    explicit SceneRows(AllocatorContext alloc) noexcept : rows(alloc) {}
    world::Store* source = nullptr;
    Version baseline{};
    Array<world::detail::BindingRow> rows;
#if defined(NOVA_WORLD_UPDATES) && NOVA_WORLD_UPDATES
    Intent intent{};
#endif
};

void DestroyRows(void* data) noexcept {
    auto* scene = static_cast<SceneRows*>(data);
    const AllocatorContext alloc = scene->rows.GetAllocator();
    scene->~SceneRows();
    (void)alloc.DeallocateRaw(scene, sizeof(SceneRows), alignof(SceneRows));
}

Result StaleBinding(uint64_t guid = 0) noexcept {
    return detail::Fail(Status::Stale, Fault::Version, File::None, guid);
}

// Plan slots are in reader order, whereas VisitBindings enumerates component
// order. Consume one bit per expected slot to catch both omissions and duplicates.
struct Inventory {
    Store& store;
    SceneRows& scene;
    detail::Buffer pending{};
    uint64_t guid = 0;

    static Status Visit(void* context, world::ComponentRef component, const world::BoundField& field) noexcept {
        auto& self = *static_cast<Inventory*>(context);
        const Lease lease = FromWorld(field.binding);
        self.guid = lease.key.guid;
        if (!lease.serial || !self.pending.data || component.entity.world.runtime != self.store.runtime) {
            return Status::Stale;
        }
        const size_t slot = static_cast<size_t>((lease.serial - 1) % self.store.readers.Size());
        const auto bit = static_cast<uint8_t>(1u << (slot % 8));
        uint8_t& pending = self.pending.data[slot / 8];
        if (!(pending & bit) || self.store.readers[slot].lease != lease) {
            return Status::Stale;
        }
        pending &= static_cast<uint8_t>(~bit);
        const world::detail::BindingRow row{component, field.field, field.binding};
        return self.scene.rows.TryPushBack(row) ? Status::Ok : Status::Stale;
    }
};

Result ApplyRows(void* data, Store& store, const Version& target) noexcept {
    const auto& scene = *static_cast<SceneRows*>(data);
    auto& worlds = *static_cast<world::ServiceConfig*>(store.worlds.context);
    if (scene.source != worlds.store || !OwnsWorlds(store, worlds) ||
        scene.baseline != store.active->directory.info.version) {
        return StaleBinding();
    }
#if defined(NOVA_WORLD_UPDATES) && NOVA_WORLD_UPDATES
    const Result checked = ValidateIntent(*scene.source, scene.intent);
    if (checked.status != Status::Ok) {
        return checked;
    }
#endif
    // Even an empty inventory must expire prefab edits prepared on the old mount.
    const world::Outcome result = world::detail::BindingPublisher::Publish(
        *scene.source, worlds.resources, ToWorld(scene.baseline), ToWorld(target), scene.rows.Data(),
        static_cast<uint32_t>(scene.rows.Size()));
    if (result.status == Status::Invalid) {
        return detail::Fail(Status::Incompatible, Fault::Argument);
    }
    if (result.status != Status::Ok) {
        return StaleBinding();
    }
#if defined(NOVA_WORLD_UPDATES) && NOVA_WORLD_UPDATES
    if (scene.intent.replacement) {
        world::detail::BindingPublisher::Commit(*scene.source, scene.intent.field);
    }
#endif
    return {};
}

#if defined(NOVA_WORLD_UPDATES) && NOVA_WORLD_UPDATES
Result PlanUpdate(SceneRows& scene, detail::Candidate& candidate) noexcept {
    const auto& intent = scene.intent;
    const auto& directory = candidate.image->directory;
    if (!intent.live) {
        return {};
    }
    if (directory.info.sourceMap != intent.sourceMap || directory.info.delivery != candidate.input.delivery ||
        directory.info.profile != Profile::Development) {
        return detail::Fail(Status::Incompatible, Fault::Digest, File::Delivery);
    }
    const Result valid = ValidateIntent(*scene.source, intent);
    if (valid.status != Status::Ok || !intent.replacement) {
        return valid;
    }
    // CaptureRows consumed every live lease exactly once. The component,
    // field and full old binding must designate the same inventory entry.
    const world::TextureUpdate& field = intent.field;
    const Lease before = FromWorld(field.before);
    bool found = false;
    for (const auto& row : scene.rows) {
        if (row.component == field.component && row.field == field.field) {
            if (found || FromWorld(row.binding) != before) {
                return Conflict(before.key.guid);
            }
            found = true;
        }
    }
    if (!found) {
        return Conflict(before.key.guid);
    }
    const Key target = FromWorld(field.after);
    uint32_t index = detail::kNone;
    const Result lookup = detail::Lookup(directory, target, index);
    if (lookup.status != Status::Ok) {
        return lookup;
    }
    // This bridge accepts one leaf texture field. PlanChange closes the
    // dependency graph over the final bindings after capture returns.
    if (directory.entries[index].dependencies.count) {
        return detail::Fail(Status::Unsupported, Fault::Graph, File::Catalog, target.guid);
    }
    for (auto& plan : candidate.bindings) {
        if (plan.role == detail::Role::Scene && plan.before == before) {
            plan.actual = target;
            plan.entry = index;
            return {};
        }
    }
    return Conflict(before.key.guid);
}
#endif

Result CaptureRows(void* context, Store& store, detail::Candidate& candidate) noexcept {
    auto& worlds = *static_cast<world::ServiceConfig*>(context);
    if (!OwnsWorlds(store, worlds)) {
        return StaleBinding();
    }
    const AllocatorContext alloc = store.heap.Context();
    auto scene = MakeUnique<SceneRows>(alloc, alloc);
    if (!scene) {
        return detail::Fail(Status::Capacity, Fault::Memory);
    }
    scene->source = worlds.store;
    scene->baseline = store.active->directory.info.version;
    Inventory inventory{store, *scene};
    uint32_t expected = 0;
    for (const auto& plan : candidate.bindings) {
        if (plan.role != detail::Role::Scene) {
            continue;
        }
        if (plan.slot >= store.readers.Size()) {
            return StaleBinding(plan.before.key.guid);
        }
        const detail::Reader& reader = store.readers[plan.slot];
        if (reader.role != detail::Role::Scene || reader.catalog != store.active.Get() || reader.lease != plan.before ||
            plan.before.version != scene->baseline || plan.before.key != plan.actual) {
            return StaleBinding(plan.before.key.guid);
        }
        if (!inventory.pending.data) {
            const uint32_t bytes = static_cast<uint32_t>((store.readers.Size() + 7) / 8);
            if (!inventory.pending.Allocate(alloc, bytes)) {
                return detail::Fail(Status::Capacity, Fault::Memory);
            }
            memset(inventory.pending.data, 0, bytes);
        }
        inventory.pending.data[plan.slot / 8] |= static_cast<uint8_t>(1u << (plan.slot % 8));
        ++expected;
    }
    if (!scene->rows.Reserve(expected)) {
        return detail::Fail(Status::Capacity, Fault::Memory);
    }
    uint64_t coverage = 0;
    const auto result = world::VisitBindings(*scene->source, &inventory, Inventory::Visit, coverage);
    if (result.status != Status::Ok) {
        return StaleBinding(inventory.guid);
    }
    if (coverage != expected) {
        for (const auto& plan : candidate.bindings) {
            if (plan.role == detail::Role::Scene && (inventory.pending.data[plan.slot / 8] & (1u << (plan.slot % 8)))) {
                return StaleBinding(plan.before.key.guid);
            }
        }
        return StaleBinding();
    }
#if defined(NOVA_WORLD_UPDATES) && NOVA_WORLD_UPDATES
    if (candidate.scene.data) {
        const auto& previous = *static_cast<SceneRows*>(candidate.scene.data);
        if (previous.source != scene->source || previous.baseline != scene->baseline) {
            return Conflict();
        }
        scene->intent = previous.intent;
        const Result planned = PlanUpdate(*scene, candidate);
        if (planned.status != Status::Ok) {
            return planned;
        }
    }
#endif
    if (candidate.scene.destroy) {
        candidate.scene.destroy(candidate.scene.data);
    }
    candidate.scene = {scene.Release(), DestroyRows, ApplyRows};
    return {};
}

} // namespace

world::Resources WorldResources(ServiceConfig& config) noexcept {
    return {&config, CurrentVersion, AcquireTexture, RetainTexture, ReadTexture, CheckTexture, ReleaseTexture};
}

Result IncludeWorlds(Store& store, world::ServiceConfig& worlds) noexcept {
    const Result access = detail::Access(store, true);
    if (access.status != Status::Ok) {
        return access;
    }
    RuntimeInfo info{};
    if (!store.enabled || store.nextChange || store.worlds.capture || QueryRuntime(store.runtime, info) != Status::Ok ||
        info.state != RuntimeState::Ready) {
        return detail::Fail(Status::Conflict, Fault::Argument);
    }
    if (!OwnsWorlds(store, worlds)) {
        return detail::Fail(Status::Incompatible, Fault::Argument);
    }
    store.worlds = {&worlds, CaptureRows};
    return {};
}

#if defined(NOVA_WORLD_UPDATES) && NOVA_WORLD_UPDATES
Result QueueUpdate(Store& store, const Version& baseline, const MountInput& input, const UpdateSpec& spec,
                   UpdateTicket& out) noexcept {
    const Result access = detail::Access(store, true);
    if (access.status != Status::Ok) {
        return access;
    }
    if (!store.enabled || store.worlds.capture != CaptureRows) {
        return detail::Fail(Status::Unavailable, Fault::Version);
    }
    auto& worlds = *static_cast<world::ServiceConfig*>(store.worlds.context);
    const MountInfo& current = store.active->directory.info;
    if (!OwnsWorlds(store, worlds) || current.version != baseline) {
        return StaleBinding();
    }
    if (store.candidate) {
        return detail::Fail(Status::Conflict, Fault::Held);
    }
    if (out.change != Change{} || out.replacement || !spec.live || !spec.expected.session ||
        !spec.expected.generation || !spec.expected.write || spec.sourceMap == Digest{} || input.delivery == Digest{}) {
        return detail::Fail(Status::Invalid, Fault::Argument);
    }
    if (current.profile != Profile::Development || input.profile != Profile::Development) {
        return detail::Fail(Status::Incompatible, Fault::Version);
    }
    if (store.nextChange == UINT64_MAX || store.nextMount == UINT64_MAX) {
        return detail::Fail(Status::Capacity, Fault::Version);
    }
    if (*spec.live != spec.expected || current.delivery == input.delivery) {
        return Conflict();
    }
    const auto allocator = store.heap.Context();
    auto scene = MakeUnique<SceneRows>(allocator, allocator);
    if (!scene) {
        return detail::Fail(Status::Capacity, Fault::Memory);
    }
    // Copy the entire caller-owned intent before invoking the provider.
    const MountInput source = input;
    const Version version = baseline;
    scene->source = worlds.store;
    scene->baseline = version;
    Intent& intent = scene->intent;
    intent.live = spec.live;
    intent.expected = spec.expected;
    intent.sourceMap = spec.sourceMap;
    if (spec.field) {
        intent.field = *spec.field;
        if (FromWorld(intent.field.before.version) != version) {
            return StaleBinding(intent.field.before.key.guid);
        }
        detail::Guard guard(store);
        const auto prepared =
            world::detail::BindingPublisher::Prepare(*scene->source, intent.field, intent.replacement);
        if (prepared.status != Status::Ok) {
            return detail::Fail(prepared.status, Fault::Argument, File::None, intent.field.before.key.guid);
        }
        if (*intent.live != intent.expected) {
            world::detail::BindingPublisher::Finish(*scene->source, intent.replacement);
            return Conflict();
        }
    }
    // Reserve the exact settlement identity even for content-only updates.
    const uint64_t serial = store.nextChange + 1;
    {
        detail::Guard guard(store);
        const auto reserved =
            world::detail::BindingPublisher::Reserve(*scene->source, version.mount, serial, intent.replacement);
        if (reserved.status != Status::Ok) {
            if (intent.replacement) {
                world::detail::BindingPublisher::Finish(*scene->source, intent.replacement);
            }
            return detail::Fail(reserved.status, Fault::Held);
        }
    }
    Change ticket{};
    const Result queued = QueueChange(store, version, source, ticket);
    if (queued.status != Status::Ok) {
        if (worlds.store == scene->source) {
            detail::Guard guard(store);
            (void)world::detail::BindingPublisher::Collect(*worlds.store, version.mount, serial, intent.replacement);
        }
        return queued;
    }
    out = {ticket, intent.replacement};
    store.candidate->scene = {scene.Release(), DestroyRows, nullptr};
    return {};
}

Result CollectUpdate(Store& store, UpdateTicket& ticket) noexcept {
    const Result access = detail::Access(store, true);
    if (access.status != Status::Ok) {
        return access;
    }
    if (ticket.change.runtime != store.runtime || !ticket.change.serial || ticket.change.serial > store.nextChange ||
        store.worlds.capture != CaptureRows) {
        return detail::Fail(Status::Stale, Fault::Expired);
    }
    if (store.candidate) {
        return detail::Fail(Status::Conflict, Fault::Held);
    }
    auto& worlds = *static_cast<world::ServiceConfig*>(store.worlds.context);
    if (!OwnsWorlds(store, worlds)) {
        return StaleBinding();
    }
    detail::Guard guard(store);
    const auto result = world::detail::BindingPublisher::Collect(*worlds.store, ticket.change.base,
                                                                 ticket.change.serial, ticket.replacement);
    if (result.status != Status::Ok) {
        return detail::Fail(result.status, Fault::Expired);
    }
    ticket = {};
    return {};
}
#endif

} // namespace nova::resources
