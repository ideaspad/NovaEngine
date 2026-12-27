#include "changes.hpp"
#include "owner_read.hpp"

namespace nova::resources {
namespace detail {
namespace {

Result Expired() noexcept {
    return Fail(Status::Stale, Fault::Expired);
}

void Drop(Store& store, Result result) noexcept {
    if (store.textures.discard) {
        store.textures.discard(store.textures.context, store.candidate->ticket);
    }
    Return(store, store.candidate->reserved, false);
    store.revision.result = result;
    store.revision.phase = result.status == Status::Cancelled ? Phase::Cancelled : Phase::Rejected;
    store.candidate.Reset();
}

Unique<Candidate> NewCandidate(Store& store, const MountInput& input, Change ticket) noexcept {
    const auto allocator = store.heap.Context();
    auto candidate = MakeUnique<Candidate>(allocator, allocator);
    if (!candidate) {
        return {};
    }
    candidate->image = MakeUnique<Catalog>(allocator, allocator);
    if (!candidate->image) {
        return {};
    }
    candidate->ticket = ticket;
    candidate->input = input;
    candidate->image->directory.source = input.source;
    return candidate;
}

bool CanReuse(const Candidate& candidate) noexcept {
    const auto& blocks = candidate.image->blocks;
    if (blocks.Size() != candidate.needs.Size()) {
        return false;
    }
    for (size_t i = 0; i < blocks.Size(); ++i) {
        const Need& need = candidate.needs[i];
        if (need.needed != (blocks[i].data.data != nullptr) || need.priority != blocks[i].priority) {
            return false;
        }
    }
    return true;
}

// A new binding, even at the same slot, must earn a new plan. Only immutable
// bytes already verified for this exact candidate can survive that recheck.
Result PreparePlan(Store& store, Candidate& candidate, bool verified) noexcept {
    Result result = PlanChange(store, candidate);
    if (result.status != Status::Ok) {
        return result;
    }
    uint32_t placeholders = 0;
    for (const Planned& plan : candidate.bindings) {
        if (plan.role == Role::Batch && plan.actual != store.readers[plan.slot].choice.requested) {
            ++placeholders;
        }
    }
    Revision& receipt = store.revision;
    receipt.bindings = static_cast<uint32_t>(candidate.bindings.Size());
    receipt.placeholders = placeholders;
    candidate.deferred = {};
    if (verified && CanReuse(candidate)) {
        receipt.phase = Phase::Ready;
        receipt.result = {};
        return {};
    }
    if (verified) {
        if (store.textures.discard) {
            store.textures.discard(store.textures.context, candidate.ticket);
        }
        Return(store, candidate.reserved, false);
        candidate.image->blocks.Clear();
        candidate.reserved = 0;
        candidate.fixed = 0;
        candidate.demand = false;
    }
    result = AllocateCandidate(store, candidate);
    if (result.status == Status::Ok) {
        receipt.payload = candidate.reserved;
        receipt.phase = Phase::Startup;
        receipt.result = {Status::Pending};
    }
    return result;
}

Result PrepareDirectory(Store& store, Candidate& candidate) noexcept {
    Directory& directory = candidate.image->directory;
    IoStats io{};
    OwnerRead read(store, *candidate.image);
    const Result result = LoadDirectory(directory, candidate.input, read.Validator(), io);
    Account(store, io);
    if (result.status != Status::Ok) {
        return result;
    }
    if (directory.info.buildId != store.active->directory.info.buildId) {
        return Fail(Status::Incompatible, Fault::Version, File::Delivery);
    }
    return PreparePlan(store, candidate, false);
}

bool SamePlan(const Store& store, const Candidate& candidate) noexcept {
    size_t slot = 0;
    size_t count = 0;
    for (const Reader& reader : store.readers) {
        if (reader.role != Role::Detached) {
            if (count == candidate.bindings.Size()) {
                return false;
            }
            const Planned& plan = candidate.bindings[count++];
            if (plan.slot != slot || reader.role != plan.role || reader.lease != plan.before ||
                reader.catalog != store.active.Get()) {
                return false;
            }
        }
        ++slot;
    }
    const Catalog& active = *store.active;
    if (count != candidate.bindings.Size() || active.blocks.Size() != candidate.priorities.Size()) {
        return false;
    }
    for (size_t i = 0; i < active.blocks.Size(); ++i) {
        if (active.blocks[i].priority != candidate.priorities[i]) {
            return false;
        }
    }
    return true;
}

Result Advance(Store& store, bool opening) noexcept {
    Candidate& candidate = *store.candidate;
    Revision& revision = store.revision;
    if (candidate.ticket != revision.ticket || revision.before != store.active->directory.info.version ||
        store.nextMount != candidate.ticket.base) {
        return Fail(Status::Stale, Fault::Version);
    }
    if (candidate.deferred.status != Status::Ok) {
        if (candidate.deferred.status != Status::Stale) {
            return candidate.deferred;
        }
        return PreparePlan(store, candidate, true);
    }
    if (revision.phase == Phase::Directory) {
        return PrepareDirectory(store, candidate);
    }
    if (revision.phase != Phase::Ready && revision.phase != Phase::Uploading) {
        const bool startup = revision.phase == Phase::Startup;
        OwnerRead read(store, *candidate.image);
        const Result result = ReadCandidate(store, candidate, startup ? File::Startup : File::OnDemand);
        if (result.status != Status::Ok) {
            return result;
        }
        if (startup && candidate.demand) {
            revision.phase = Phase::OnDemand;
            return {};
        }
        revision.phase = Phase::Ready;
        revision.result = {};
    }
    // The remaining device checks are private and never call the application.
    if (opening && !SamePlan(store, candidate)) {
        return PreparePlan(store, candidate, true);
    }
    return {};
}

Result PrepareTextures(Store& store) noexcept {
    Revision& receipt = store.revision;
    const TexturePort& port = store.textures;
    if (!port.prepare || (receipt.phase != Phase::Ready && receipt.phase != Phase::Uploading)) {
        return {};
    }
    receipt.phase = Phase::Uploading;
    const Result result = port.prepare(port.context, receipt.ticket, store.candidate->image->directory.info);
    if (result.status == Status::Pending) {
        receipt.result = result;
        return {};
    }
    if (result.status == Status::Ok) {
        receipt.phase = Phase::Ready;
        receipt.result = {};
    }
    return result;
}

Status PrepareFrame(void* context, FrameToken frame) noexcept {
    auto& store = *static_cast<Store*>(context);
    if (store.busy) {
        return Status::Reentrant;
    }
    Guard guard(store);
    if (store.retired) {
        CancelExpired(store);
    }
    uint32_t completed = 0;
    const Result result = PumpCompleted(store, store.completionLimit, completed);
    if (result.status != Status::Ok) {
        return result.status;
    }
    if (store.retired) {
        CollectRetired(store);
    }
    if (store.textures.poll && !Stopped(store)) {
        store.textures.poll(store.textures.context);
    }
    if (!store.candidate) {
        return Status::Ok;
    }
    Result advanced{};
    if (!Stopped(store)) {
        advanced = Advance(store, frame.frameId != 0);
        if (advanced.status == Status::Ok && !Stopped(store)) {
            advanced = PrepareTextures(store);
        }
    }
    if (Stopped(store)) {
        advanced = Fail(Status::Cancelled, Fault::Cancelled);
    }
    if (advanced.status != Status::Ok) {
        Drop(store, advanced);
    }
    return store.candidate && store.revision.phase != Phase::Ready ? Status::Pending : Status::Ok;
}

void Publish(Store& store, Candidate& candidate, FrameToken frame) noexcept {
    Revision& receipt = store.revision;
    Catalog& next = *candidate.image;
    Version target = next.directory.info.version;
    target.runtime = store.runtime;
    target.mount = store.nextMount + 1;
    target.device = receipt.before.device;
    const TexturePort& port = store.textures;
    if (port.ready && !port.ready(port.context, candidate.ticket)) {
        // The device can disappear after upload. Only maintenance may run
        // discard and release the retained source. Leave every binding intact.
        candidate.deferred = Fail(Status::Unavailable, Fault::Version);
        receipt.phase = Phase::Uploading;
        receipt.result = {Status::Pending};
        return;
    }
    if (candidate.scene.apply) {
        const Result result = candidate.scene.apply(candidate.scene.data, store, target);
        if (result.status != Status::Ok) {
            // Rebuild on the next maintenance pass. Never destroy an image
            // here: releasing the source can invoke application code.
            candidate.deferred = result;
            receipt.phase = Phase::Directory;
            receipt.result = {Status::Pending};
            return;
        }
    }

    // No fallible work, allocation or external callbacks after the exchange.
    // Serial numbers are stable; the full token includes the new version.
    next.directory.info.version = target;
    for (const Planned& plan : candidate.bindings) {
        Reader& reader = store.readers[plan.slot];
        --reader.catalog->blocks[reader.entry].readers;
        ++next.blocks[plan.entry].readers;
        reader.catalog = &next;
        reader.entry = plan.entry;
        reader.lease.version = target;
        reader.lease.key = plan.actual;
    }
    store.active->retiredNext = std::move(store.retired);
    store.retired = std::move(store.active);
    store.active = std::move(candidate.image);
    store.nextMount = target.mount;
    if (port.publish) {
        port.publish(port.context, candidate.ticket, target);
    }
    Stats& stats = store.stats;
    stats.retired += stats.active;
    stats.active = candidate.reserved;
    stats.reserved -= candidate.reserved;
    stats.fixed = candidate.fixed;
    for (Resident& block : next.blocks) {
        if (block.data.data) {
            Touch(store, block);
        }
    }
    receipt.phase = Phase::Published;
    receipt.after = target;
    receipt.effective = frame;
    ExpireRequests(store);
    store.candidate.Reset();
}

void PublishFrame(void* context, FrameToken frame) noexcept {
    auto& store = *static_cast<Store*>(context);
    Guard guard(store);
    if (store.revision.phase == Phase::Ready) {
        Publish(store, *store.candidate, frame);
    }
    store.lastFrame = frame;
    store.lastMount = store.active->directory.info;
}

Result Enqueue(Store& store, MountInput input, Change& out) noexcept {
    const Source& source = input.source;
    if (out != Change{} || !source.retain || !source.release || !source.size || !source.read) {
        return Fail(Status::Invalid, Fault::Argument);
    }
    const MountInfo& active = store.active->directory.info;
    if (input.target != active.target || input.profile != active.profile || input.abi != active.abi ||
        input.compatibility != active.compatibility) {
        return Fail(Status::Incompatible, Fault::Version, File::Delivery);
    }
    if (store.nextChange == UINT64_MAX || store.nextMount == UINT64_MAX) {
        return Fail(Status::Capacity, Fault::Version);
    }
    const Change ticket{store.runtime, store.nextMount, store.nextChange + 1};
    auto candidate = NewCandidate(store, input, ticket);
    if (!candidate) {
        return Fail(Status::Capacity, Fault::Memory);
    }
    const Status retained = source.retain(source.context);
    if (retained != Status::Ok) {
        return Fail(retained == Status::Pending ? Status::Invalid : retained, Fault::Source);
    }
    candidate->image->retained = true;
    if (Stopped(store)) {
        return Fail(Status::Cancelled, Fault::Cancelled);
    }
    store.candidate = std::move(candidate);
    store.nextChange = ticket.serial;
    store.revision = {ticket, Phase::Directory, {Status::Pending}, active.version};
    out = ticket;
    return {};
}

} // namespace

void StopChanges(Store& store) noexcept {
    if (!store.enabled) {
        return;
    }
    if (store.candidate) {
        Drop(store, Fail(Status::Cancelled, Fault::Cancelled));
    }
    for (Reader& reader : store.readers) {
        if (reader.role == Role::Batch) {
            --reader.catalog->blocks[reader.entry].readers;
            --store.stats.readers;
            reader = {};
        }
    }
}

} // namespace detail

Result EnableChanges(Store& store, uint32_t limit) noexcept {
    const Result access = detail::Access(store, true);
    if (access.status != Status::Ok) {
        return access;
    }
    if (!limit || limit > kRequestCapacity) {
        return detail::Fail(Status::Invalid, Fault::Argument);
    }
    const FrameMaintenance callbacks{&store, detail::PrepareFrame, detail::PublishFrame};
    const Status status = BindMaintenance(store.runtime, kMaintenanceVersion, sizeof(callbacks), &callbacks);
    if (status != Status::Ok) {
        return detail::Fail(status, Fault::Argument);
    }
    store.enabled = true;
    store.completionLimit = limit;
    return {};
}

Result QueueChange(Store& store, const Version& baseline, const MountInput& input, Change& out) noexcept {
    const Result access = detail::Access(store, true);
    if (access.status != Status::Ok) {
        return access;
    }
    if (!store.enabled) {
        return detail::Fail(Status::Unavailable, Fault::Version);
    }
    if (baseline != store.active->directory.info.version) {
        return detail::Fail(Status::Stale, Fault::Version);
    }
    if (store.candidate) {
        return detail::Fail(Status::Conflict, Fault::Held);
    }
    detail::Guard guard(store);
    return detail::Enqueue(store, input, out);
}

Result CancelChange(Store& store, Change ticket) noexcept {
    const Result access = detail::Access(store, true);
    if (access.status != Status::Ok) {
        return access;
    }
    if (!store.candidate || ticket != store.candidate->ticket) {
        return detail::Expired();
    }
    detail::Guard guard(store);
    detail::Drop(store, detail::Fail(Status::Cancelled, Fault::Cancelled));
    return {};
}

Result InspectChange(Store& store, Change ticket, Revision& out) noexcept {
    const Result access = detail::Access(store, false);
    if (access.status != Status::Ok) {
        return access;
    }
    if (!ticket.serial || store.revision.ticket != ticket) {
        return detail::Expired();
    }
    out = store.revision;
    return {};
}

Result FrameMount(Store& store, FrameToken frame, MountInfo& out) noexcept {
    const Result access = detail::Access(store, false);
    if (access.status != Status::Ok) {
        return access;
    }
    if (!frame.frameId || frame != store.lastFrame) {
        return detail::Expired();
    }
    out = store.lastMount;
    return {};
}

} // namespace nova::resources
