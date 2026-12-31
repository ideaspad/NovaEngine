#include "changes.hpp"

namespace nova::resources::detail {
namespace {
// Preparation keeps every baseline byte for rollback. Prefer an outstanding
// old reader or work reservation, then a live hold, policy pin or resident.
const Entry& PayloadOwner(const Store& store, const Entry& incoming) noexcept {
    if (store.stats.retired) {
        for (const Catalog* old = store.retired.Get(); old; old = old->retiredNext.Get()) {
            for (size_t i = 0; i < old->blocks.Size(); ++i) {
                if (old->blocks[i].data.size) {
                    return old->directory.entries[i];
                }
            }
        }
    }
    // Only the owner installs or clears a job's catalog and entry.
    if (store.stats.scratch) {
        for (const Job& job : store.jobs) {
            if (job.catalog) {
                return job.catalog->directory.entries[job.entry];
            }
        }
    }
    const Catalog& active = *store.active;
    const Entry* resident = nullptr;
    const Entry* fixed = nullptr;
    for (size_t i = 0; i < active.blocks.Size(); ++i) {
        const Resident& block = active.blocks[i];
        if (!block.data.size) {
            continue;
        }
        const Entry& entry = active.directory.entries[i];
        if (block.readers || block.holds) {
            return entry;
        }
        if (block.priority == Priority::Fixed && !fixed) {
            fixed = &entry;
        }
        if (!resident) {
            resident = &entry;
        }
    }
    if (fixed) {
        return *fixed;
    }
    return resident ? *resident : incoming;
}
} // namespace

Result AllocateCandidate(Store& store, Candidate& candidate) noexcept {
    Catalog& image = *candidate.image;
    const Directory& directory = image.directory;
    uint64_t bytes = 0;
    uint64_t fixed = 0;
    bool demand = false;
    const Limits& limits = store.config.limits;
    Stats& stats = store.stats;
    const uint64_t remaining = limits.payloadBytes - stats.active - stats.retired - stats.reserved;
    const Entry* payloadOver = nullptr;
    const Entry* fixedOver = nullptr;
    // PlanChange has one row per validated entry, including the complete startup set.
    // The limits on entry count and block length keep both sums within uint64_t.
    for (size_t i = 0; i < candidate.needs.Size(); ++i) {
        const Need& need = candidate.needs[i];
        if (!need.needed) {
            continue;
        }
        const Entry& entry = directory.entries[i];
        bytes += entry.bytes;
        if (bytes > remaining && !payloadOver) {
            payloadOver = &entry;
        }
        if (need.priority == Priority::Fixed) {
            fixed += entry.bytes;
            if (fixed > limits.fixedBytes && !fixedOver) {
                fixedOver = &entry;
            }
        }
        if (entry.pack == File::OnDemand) {
            demand = true;
        }
    }

    // Reserve() may evict the very baseline we need for rollback. Keep all its
    // payloads charged here. Scratch is already included in reserved.
    if (payloadOver) {
        const Entry& owner = PayloadOwner(store, *payloadOver);
        return Fail(Status::Capacity, Fault::PayloadBudget, owner.pack, owner.guid, owner.offset, bytes - remaining);
    }
    // Only the active image counts toward the fixed limit, which changes at publication.
    if (fixedOver) {
        return Fail(Status::Capacity, Fault::FixedBudget, fixedOver->pack, fixedOver->guid, fixedOver->offset,
                    fixed - limits.fixedBytes);
    }

    if (!image.blocks.Reserve(directory.entries.Size())) {
        return Fail(Status::Capacity, Fault::Memory);
    }
    // From here the owner rolls back this exact reservation on any failure.
    candidate.reserved = bytes;
    candidate.fixed = fixed;
    candidate.demand = demand;
    stats.reserved += bytes;
    Peak(store);
    for (size_t i = 0; i < candidate.needs.Size(); ++i) {
        const Entry& entry = directory.entries[i];
        if (!image.blocks.TryEmplaceBack()) {
            return Fail(Status::Capacity, Fault::Memory, entry.pack, entry.guid, entry.offset);
        }
        Resident& block = image.blocks[i];
        block.priority = candidate.needs[i].priority;
        if (candidate.needs[i].needed && !block.data.Allocate(directory.allocator, entry.bytes)) {
            return Fail(Status::Capacity, Fault::Memory, entry.pack, entry.guid, entry.offset);
        }
    }
    return {};
}

Result ReadCandidate(Store& store, Candidate& candidate, File file) noexcept {
    Catalog& image = *candidate.image;
    const Directory& directory = image.directory;
    const Range order = file == File::Startup ? directory.startup.order : directory.onDemand.order;
    Array<Output> targets(directory.allocator);
    if (file == File::Startup && !targets.Reserve(order.count)) {
        return Fail(Status::Capacity, Fault::Memory, file);
    }
    for (uint32_t i = 0; i < order.count; ++i) {
        const uint32_t entry = directory.packed[order.first + i];
        Buffer& block = image.blocks[entry].data;
        if (block.data && !Append(targets, Output{entry, block.data})) {
            const Entry& failed = directory.entries[entry];
            return Fail(Status::Capacity, Fault::Memory, file, failed.guid, failed.offset);
        }
    }
    // Even an empty startup pack has a mandatory header and digest. On-demand
    // is opened only when the plan includes a block from that group.
    if (file == File::OnDemand && !targets.Size()) {
        return {};
    }
    IoStats io{};
    const Result result =
        ReadPackage(directory, file, 0, targets.Data(), static_cast<uint32_t>(targets.Size()), false, io);
    Account(store, io);
    if (file == File::OnDemand && result.status == Status::Ok) {
        image.verified = true;
    }
    return result;
}
} // namespace nova::resources::detail
