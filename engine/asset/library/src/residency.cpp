#include "store.hpp"

namespace nova::resources::detail {
namespace {

bool Available(const Resident& block) noexcept {
    return block.data.data && !block.readers && !block.holds && block.priority != Priority::Fixed;
}

// Report one concrete owner. Prefer an outstanding lease or delivery over a
// policy-only pin, then keep the first in the catalog's GUID order.
void Blocker(const Catalog& catalog, uint32_t index, Reclaimed& result) noexcept {
    const Resident& block = catalog.blocks[index];
    const bool fixed = block.priority == Priority::Fixed;
    const bool held = block.readers || block.holds;
    if (result.readers || result.pending || (!held && (!fixed || result.fixed))) {
        return;
    }
    result.heldGuid = catalog.directory.entries[index].guid;
    result.readers = block.readers;
    result.pending = block.holds;
    result.fixed = fixed;
}

struct Tier {
    uint64_t bytes = 0;
    uint64_t oldest = UINT64_MAX;
    uint64_t newest = 0;
    void Include(const Resident& block) noexcept {
        bytes += block.data.size;
        if (block.used < oldest) {
            oldest = block.used;
        }
        if (block.used > newest) {
            newest = block.used;
        }
    }
};

// Select a byte-weighted LRU prefix with bounded storage. Even a near-full
// sweep needs at most 64 passes to find the cutoff, not one pass per victim.
uint64_t Cutoff(const Catalog& catalog, Priority priority, const Tier& tier, uint64_t wanted) noexcept {
    uint64_t lo = tier.oldest;
    uint64_t hi = tier.newest;
    while (lo < hi) {
        const uint64_t mid = lo + (hi - lo) / 2;
        uint64_t bytes = 0;
        for (const Resident& block : catalog.blocks) {
            if (block.priority == priority && block.used <= mid && Available(block)) {
                bytes += block.data.size;
                if (bytes >= wanted) {
                    break;
                }
            }
        }
        if (bytes < wanted) {
            lo = mid + 1;
        } else {
            hi = mid;
        }
    }
    return lo;
}

void Remove(Resident& block, Reclaimed& result) noexcept {
    result.bytes += block.data.size;
    block.data.Reset();
    block.used = 0;
    block.priority = Priority::Normal;
}

void Sweep(Catalog& catalog, Priority priority, const Tier& tier, uint64_t target, Reclaimed& result) noexcept {
    if (target <= result.bytes || !tier.bytes) {
        return;
    }
    const uint64_t wanted = target - result.bytes;
    const bool all = wanted >= tier.bytes;
    const uint64_t cutoff = all ? tier.newest : Cutoff(catalog, priority, tier, wanted);
    for (Resident& block : catalog.blocks) {
        if (block.priority == priority && (all || block.used < cutoff) && Available(block)) {
            Remove(block, result);
        }
    }
    if (!all) {
        // Resolve equal timestamps in catalog order, stopping on a whole block.
        for (Resident& block : catalog.blocks) {
            if (block.priority == priority && block.used == cutoff && Available(block)) {
                Remove(block, result);
                if (result.bytes >= target) {
                    break;
                }
            }
        }
    }
}

Result Collect(Store& store, uint64_t target, bool partial, Reclaimed& result) noexcept {
    result = {};
    if (!target) {
        return {};
    }
    Tier normal, high;
    Reclaimed blocked{};
    Catalog* catalog = store.active.Get();
    if (catalog) {
        for (uint32_t i = 0; i < catalog->blocks.Size(); ++i) {
            const Resident& block = catalog->blocks[i];
            if (Available(block)) {
                (block.priority == Priority::Normal ? normal : high).Include(block);
            } else {
                Blocker(*catalog, i, blocked);
            }
        }
    }
    const uint64_t available = normal.bytes + high.bytes;
    if (target > available) {
        // A retired reader can pin payload even when all active blocks are
        // available. Report its owner, never sweep its directory here.
        if (store.stats.retired && !blocked.readers && !blocked.pending) {
            for (const Reader& reader : store.readers) {
                if (reader.catalog && reader.catalog != catalog && reader.role == Role::Detached) {
                    Blocker(*reader.catalog, reader.entry, blocked);
                    blocked.fixed = false; // fixed applies to the active mount
                    break;
                }
            }
        }
        result = blocked;
        result.shortage = target - available;
        if (!partial) {
            return Fail(Status::Capacity, Fault::PayloadBudget, File::None, result.heldGuid, 0, result.shortage);
        }
    }
    if (catalog) {
        Sweep(*catalog, Priority::Normal, normal, target, result);
        Sweep(*catalog, Priority::High, high, target, result);
    }
    store.stats.active -= result.bytes;
    uint64_t& evicted = store.stats.evicted;
    evicted = result.bytes > UINT64_MAX - evicted ? UINT64_MAX : evicted + result.bytes;
    if (result.shortage) {
        return Fail(Status::Capacity, Fault::Held, File::None, result.heldGuid, 0, result.shortage);
    }
    return {};
}

} // namespace

Result Reserve(Store& store, uint64_t bytes, bool scratch) noexcept {
    const Limits& limits = store.config.limits;
    Stats& stats = store.stats;
    if (scratch && (stats.scratch > limits.scratchBytes || bytes > limits.scratchBytes - stats.scratch)) {
        const uint64_t shortage = stats.scratch > limits.scratchBytes ? stats.scratch - limits.scratchBytes
                                                                      : bytes - (limits.scratchBytes - stats.scratch);
        return Fail(Status::Capacity, Fault::ScratchBudget, File::None, 0, 0, shortage);
    }
    // Reject overcommit before subtracting or evicting any live payload.
    uint64_t remaining = limits.payloadBytes;
    const uint64_t commitments[]{stats.active, stats.retired, stats.reserved};
    for (const uint64_t charge : commitments) {
        if (charge > remaining) {
            return Fail(Status::Capacity, Fault::PayloadBudget, File::None, 0, 0, charge - remaining);
        }
        remaining -= charge;
    }
    if (bytes > remaining) {
        Reclaimed result{};
        const Result status = Collect(store, bytes - remaining, false, result);
        if (status.status != Status::Ok) {
            return status;
        }
    }
    stats.reserved += bytes;
    if (scratch) {
        stats.scratch += bytes;
    }
    Peak(store);
    return {};
}

void Return(Store& store, uint64_t bytes, bool scratch) noexcept {
    store.stats.reserved -= bytes;
    if (scratch) {
        store.stats.scratch -= bytes;
    }
}

void Commit(Store& store, Resident& block, Buffer&& data, bool scratch) noexcept {
    // Transfer the one reservation and its exact buffer, never a second copy.
    Return(store, data.size, scratch);
    store.stats.active += data.size;
    block.data = std::move(data);
    Touch(store, block);
    Peak(store);
}

Result Evict(Store& store, uint64_t bytes, Reclaimed& result) noexcept {
    return Collect(store, bytes, true, result);
}

} // namespace nova::resources::detail

namespace nova::resources {
namespace {

Result Expired(const Lease& lease) noexcept {
    return detail::Fail(Status::Stale, Fault::Expired, File::None, lease.key.guid);
}

Result WrongVersion(uint64_t guid) noexcept {
    return detail::Fail(Status::Stale, Fault::Version, File::None, guid);
}

// Choosing the slot by serial makes every borrow, check and release O(1).
// Validate the complete issued value, including the original slice and mount.
detail::Reader* FindReader(Store& store, const Lease& lease) noexcept {
    if (!lease.serial || !store.readers.Size()) {
        return nullptr;
    }
    detail::Reader& reader = store.readers[static_cast<size_t>((lease.serial - 1) % store.readers.Size())];
    if (!reader.catalog || reader.lease != lease ||
        (reader.catalog != store.active.Get() && reader.role != detail::Role::Detached)) {
        return nullptr;
    }
    return &reader;
}

Result Issue(Store& store, detail::Catalog& catalog, uint32_t index, const Key& key, Lease& out) noexcept {
    detail::Resident& block = catalog.blocks[index];
    const detail::Entry& entry = catalog.directory.entries[index];
    if (!block.data.data) {
        return detail::Fail(Status::Unavailable, Fault::NotResident, entry.pack, key.guid, entry.offset);
    }
    const size_t capacity = store.readers.Size();
    if (store.stats.readers < capacity) {
        uint64_t& issued = detail::OwnerSerials(store.runtime).reader;
        uint64_t serial = issued;
        for (size_t i = 0; i < capacity && serial != UINT64_MAX; ++i) {
            detail::Reader& reader = store.readers[static_cast<size_t>(serial % capacity)];
            ++serial;
            if (!reader.catalog) {
                issued = serial;
                out = {catalog.directory.info.version, key, serial};
                reader = {out, &catalog, index};
                ++store.stats.readers;
                ++block.readers;
                if (&catalog == store.active.Get()) {
                    detail::Touch(store, block);
                }
                return {};
            }
        }
    }
    return detail::Fail(Status::Capacity, Fault::ReaderLimit, entry.pack, key.guid, entry.offset, 1);
}

} // namespace

Result Acquire(Store& store, const Key& key, const Version& version, Lease& out) noexcept {
    const Result access = detail::Access(store, true);
    if (access.status != Status::Ok) {
        return access;
    }
    detail::Guard guard(store);
    if (out != Lease{}) {
        return detail::Fail(Status::Invalid, Fault::Argument);
    }
    detail::Catalog& catalog = *store.active;
    if (version != catalog.directory.info.version) {
        return WrongVersion(key.guid);
    }
    uint32_t index = detail::kNone;
    const Result found = detail::Lookup(catalog.directory, key, index);
    if (found.status != Status::Ok) {
        return found;
    }
    return Issue(store, catalog, index, key, out);
}

Result Retain(Store& store, const Lease& lease, Lease& out) noexcept {
    const Result access = detail::Access(store, true);
    if (access.status != Status::Ok) {
        return access;
    }
    detail::Guard guard(store);
    if (out != Lease{}) {
        return detail::Fail(Status::Invalid, Fault::Argument);
    }
    const detail::Reader* reader = FindReader(store, lease);
    if (!reader) {
        return Expired(lease);
    }
    return Issue(store, *reader->catalog, reader->entry, lease.key, out);
}

Result Check(Store& store, const Lease& lease, const Version& version) noexcept {
    const Result access = detail::Access(store, false);
    if (access.status != Status::Ok) {
        return access;
    }
    detail::Guard guard(store);
    const detail::Reader* reader = FindReader(store, lease);
    if (!reader) {
        return Expired(lease);
    }
    if (reader->catalog != store.active.Get() || version != lease.version ||
        version != store.active->directory.info.version) {
        return WrongVersion(lease.key.guid);
    }
    return {};
}

Result Read(Store& store, const Lease& lease, View& out) noexcept {
    out = {};
    const Result access = detail::Access(store, false);
    if (access.status != Status::Ok) {
        return access;
    }
    detail::Guard guard(store);
    const detail::Reader* reader = FindReader(store, lease);
    if (!reader) {
        return Expired(lease);
    }
    detail::Catalog& catalog = *reader->catalog;
    detail::Resident& block = catalog.blocks[reader->entry];
    const detail::Entry& entry = catalog.directory.entries[reader->entry];
    View view{block.data.data, block.data.size};
    if (entry.type == Kind::Texture) {
        // Validated NBL1 header and dimensions, followed by 24 bytes per slice.
        const uint64_t offset = 40ull + 24ull * entry.slices.count;
        if (offset > view.bytes || uint64_t(entry.width) * entry.height > (view.bytes - offset) / 4) {
            return detail::Fail(Status::Incompatible, Fault::Block, entry.pack, entry.guid, entry.offset);
        }
        view.pixels = view.data + static_cast<uint32_t>(offset);
        view.width = view.sliceWidth = entry.width;
        view.height = view.sliceHeight = entry.height;
        if (lease.key.hasLocalId) {
            const detail::Slice* slice = detail::FindSlice(catalog.directory, entry, lease.key.localId);
            if (!slice) {
                return Expired(lease);
            }
            view.x = slice->x;
            view.y = slice->y;
            view.sliceWidth = slice->width;
            view.sliceHeight = slice->height;
        }
    }
    if (&catalog == store.active.Get()) {
        detail::Touch(store, block);
    }
    out = view;
    return {};
}

Result Release(Store& store, Lease& lease) noexcept {
    const Result access = detail::Access(store, false);
    // World teardown can synchronously return its last lease inside a source
    // callback. Access checks the owner before reporting reentry. Only consume
    // a matching token here, with no callback, eviction or change to busy.
    if (access.status != Status::Ok && access.status != Status::Reentrant) {
        return access;
    }
    if (!store.active) {
        return detail::Fail(Status::Unavailable, Fault::Version);
    }
    detail::Reader* reader = FindReader(store, lease);
    if (!reader) {
        return Expired(lease);
    }
    if (reader->role == detail::Role::Batch) {
        return detail::Fail(Status::Conflict, Fault::Held, File::None, lease.key.guid);
    }
    --reader->catalog->blocks[reader->entry].readers;
    --store.stats.readers;
    *reader = {};
    lease = {};
    return {};
}

Result Prioritize(Store& store, const Key& key, Priority priority) noexcept {
    const Result access = detail::Access(store, true);
    if (access.status != Status::Ok) {
        return access;
    }
    detail::Guard guard(store);
    if (priority != Priority::Normal && priority != Priority::High && priority != Priority::Fixed) {
        return detail::Fail(Status::Invalid, Fault::Argument, File::None, key.guid);
    }
    detail::Catalog& catalog = *store.active;
    uint32_t index = detail::kNone;
    const Result found = detail::Lookup(catalog.directory, key, index);
    if (found.status != Status::Ok) {
        return found;
    }
    detail::Resident& block = catalog.blocks[index];
    const detail::Entry& entry = catalog.directory.entries[index];
    if (!block.data.data) {
        return detail::Fail(Status::Unavailable, Fault::NotResident, entry.pack, key.guid, entry.offset);
    }
    if (priority == block.priority) {
        return {};
    }
    if (priority == Priority::Fixed) {
        const uint64_t left = store.config.limits.fixedBytes - store.stats.fixed;
        if (block.data.size > left) {
            return detail::Fail(Status::Capacity, Fault::FixedBudget, entry.pack, key.guid, entry.offset,
                                block.data.size - left);
        }
        store.stats.fixed += block.data.size;
    } else if (block.priority == Priority::Fixed) {
        store.stats.fixed -= block.data.size;
    }
    block.priority = priority;
    return {};
}

Result Reclaim(Store& store, uint64_t bytes, Reclaimed& out) noexcept {
    out = {};
    const Result access = detail::Access(store, true);
    if (access.status != Status::Ok) {
        return access;
    }
    detail::Guard guard(store);
    return detail::Evict(store, bytes, out);
}

} // namespace nova::resources
