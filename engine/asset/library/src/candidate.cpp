#include "changes.hpp"

namespace nova::resources::detail {

Result AllocateCandidate(Store& store, Candidate& candidate) noexcept {
    Catalog& image = *candidate.image;
    const Directory& directory = image.directory;
    uint64_t bytes = 0;
    uint64_t fixed = 0;
    bool demand = false;
    // PlanChange has one row per validated entry, including the complete startup set.
    // The limits on entry count and block length keep both sums within uint64_t.
    for (size_t i = 0; i < candidate.needs.Size(); ++i) {
        const Need& need = candidate.needs[i];
        if (!need.needed) {
            continue;
        }
        const Entry& entry = directory.entries[i];
        bytes += entry.bytes;
        if (need.priority == Priority::Fixed) {
            fixed += entry.bytes;
        }
        if (entry.pack == File::OnDemand) {
            demand = true;
        }
    }

    // Reserve() may evict the very baseline we need for rollback. Keep all its
    // payloads charged here. Scratch is already included in reserved.
    const Limits& limits = store.config.limits;
    Stats& stats = store.stats;
    const uint64_t remaining = limits.payloadBytes - stats.active - stats.retired - stats.reserved;
    if (bytes > remaining) {
        return Fail(Status::Capacity, Fault::PayloadBudget, File::None, 0, 0, bytes - remaining);
    }
    // Only the active image counts toward the fixed limit, which changes at publication.
    if (fixed > limits.fixedBytes) {
        return Fail(Status::Capacity, Fault::FixedBudget, File::None, 0, 0, fixed - limits.fixedBytes);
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
