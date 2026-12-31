#include "owner_read.hpp"
#include "store.hpp"

namespace nova::resources {

Store::Store(RuntimeToken token, const ServiceConfig& initial) noexcept
    : runtime(token), config(initial), readers(heap.Context()), jobs(heap.Context()), subscriptions(heap.Context()) {
    config.store = nullptr;
}

namespace detail {
namespace {

template <typename T> bool AllocateSlots(Array<T>& slots, uint32_t count) noexcept {
    if (!slots.Reserve(count)) {
        return false;
    }
    for (uint32_t i = 0; i < count; ++i) {
        if (!slots.TryEmplaceBack()) {
            return false;
        }
    }
    return true;
}

Result SourceError(Status status, File file, uint64_t offset) noexcept {
    if (status == Status::Unavailable) {
        return Fail(status, Fault::Missing, file, 0, offset);
    }
    if (status == Status::Cancelled) {
        return Fail(status, Fault::Cancelled, file, 0, offset);
    }
    // Sources are synchronous, also on a worker. Pending cannot transfer a buffer.
    return Fail(status == Status::Pending ? Status::Invalid : status, Fault::Source, file, 0, offset);
}

uint64_t Sum(uint64_t a, uint64_t b) noexcept {
    return b > UINT64_MAX - a ? UINT64_MAX : a + b;
}

} // namespace

Result Size(const Source& source, File file, uint64_t& actual) noexcept {
    uint64_t size = 0;
    const Status status = source.size(source.context, file, size);
    if (status != Status::Ok) {
        return SourceError(status, file, 0);
    }
    actual = size;
    return {};
}

Result Fetch(const Source& source, File file, uint64_t job, uint64_t offset, uint8_t* dst, uint32_t count,
             IoStats& stats) noexcept {
    if (!dst || !count || offset > UINT64_MAX - count) {
        return Fail(Status::Invalid, Fault::Argument, file, 0, offset);
    }
    uint32_t actual = 0;
    const Status status = source.read(source.context, file, job, offset, dst, count, actual);
    stats.operations = Sum(stats.operations, 1);
    if (actual > count) {
        return Fail(Status::Invalid, Fault::Source, file, 0, offset);
    }
    stats.bytes = Sum(stats.bytes, actual);
    if (status != Status::Ok) {
        return SourceError(status, file, offset + actual);
    }
    if (actual != count) {
        return Fail(Status::Invalid, Fault::Truncated, file, 0, offset + actual, count - actual);
    }
    return {};
}

uint32_t Find(const Directory& directory, uint64_t guid) noexcept {
    uint32_t first = 0;
    uint32_t end = static_cast<uint32_t>(directory.entries.Size());
    while (first < end) {
        const uint32_t mid = first + (end - first) / 2;
        const uint64_t value = directory.entries[mid].guid;
        if (guid == value) {
            return mid;
        }
        if (guid < value) {
            end = mid;
        } else {
            first = mid + 1;
        }
    }
    return kNone;
}

const Slice* FindSlice(const Directory& directory, const Entry& entry, uint64_t localId) noexcept {
    uint32_t first = entry.slices.first;
    uint32_t end = first + entry.slices.count;
    while (first < end) {
        const uint32_t mid = first + (end - first) / 2;
        const Slice& slice = directory.slices[mid];
        if (slice.localId == localId) {
            return &slice;
        }
        if (localId < slice.localId) {
            end = mid;
        } else {
            first = mid + 1;
        }
    }
    return nullptr;
}

Result Lookup(const Directory& directory, const Key& key, uint32_t& index) noexcept {
    const uint32_t found = Find(directory, key.guid);
    if (found == kNone) {
        return Fail(Status::Invalid, Fault::Key, File::Catalog, key.guid);
    }
    const Entry& entry = directory.entries[found];
    if (key.type != entry.type) {
        return Fail(Status::Invalid, Fault::Type, File::Catalog, key.guid);
    }
    if (key.variant) {
        return Fail(Status::Invalid, Fault::Variant, File::Catalog, key.guid);
    }
    if (key.hasLocalId > 1 || (!key.hasLocalId && key.localId) ||
        (key.hasLocalId && (entry.type != Kind::Texture || !FindSlice(directory, entry, key.localId)))) {
        return Fail(Status::Invalid, Fault::LocalId, File::Catalog, key.guid);
    }
    index = found;
    return {};
}

Serials& OwnerSerials(RuntimeToken runtime) noexcept {
    // Only called after owner-thread Access. Release and CreateRuntime
    // synchronize transfer of the same slot to a new owner. Workers never
    // issue tokens. A new generation invalidates all previous token values.
    static constinit Serials counters[kRuntimeCapacity]{};
    Serials& serials = counters[runtime.id - 1];
    if (serials.generation != runtime.generation) {
        serials = {runtime.generation};
    }
    return serials;
}

Result Prepare(Store& store) noexcept {
    const Limits& limits = store.config.limits;
    if (!limits.readers || limits.readers > kMaxReaders || !limits.work || limits.work > kMaxWork || !limits.receipts ||
        limits.receipts > kRequestCapacity) {
        return Fail(Status::Invalid, Fault::Argument);
    }
    if (!AllocateSlots(store.readers, limits.readers) || !AllocateSlots(store.jobs, limits.work) ||
        !AllocateSlots(store.subscriptions, limits.receipts)) {
        return Fail(Status::Capacity, Fault::Memory);
    }
    return {};
}

namespace {
Result Owner(Store& store, RuntimeInfo& info, bool write) noexcept {
    const Status status = QueryRuntime(store.runtime, info);
    if (status != Status::Ok) {
        return Fail(status, Fault::Argument);
    }
    if (store.busy) {
        return Fail(Status::Reentrant, Fault::Argument);
    }
    if (info.state == RuntimeState::Stopped || info.state == RuntimeState::Created ||
        (write && (info.stopRequested || store.stopping || info.state == RuntimeState::Stopping))) {
        return Fail(Status::Stale, Fault::Expired);
    }
    return {};
}
} // namespace

Result Access(Store& store, bool write, bool draining) noexcept {
    RuntimeInfo info{};
    const Result result = Owner(store, info, write && !draining);
    if (result.status != Status::Ok) {
        return result;
    }
    return store.active ? Result{} : Fail(Status::Unavailable, Fault::Version);
}

void Account(Store& store, IoStats io) noexcept {
    store.stats.readBytes = Sum(store.stats.readBytes, io.bytes);
    store.stats.operations = Sum(store.stats.operations, io.operations);
}

void Peak(Store& store) noexcept {
    Stats& stats = store.stats;
    const uint64_t bytes = stats.active + stats.retired + stats.reserved;
    if (bytes > stats.peak) {
        stats.peak = bytes;
    }
}

void Touch(Store& store, Resident& resident) noexcept {
    // Preserve the last-access order through a clock rollover. Equal ages use
    // the ordinary deterministic eviction tie break.
    if (store.clock == UINT64_MAX) {
        if (store.active) {
            for (size_t i = 0; i < store.active->blocks.Size(); ++i) {
                store.active->blocks[i].used >>= 1;
            }
        }
        store.clock >>= 1;
    }
    resident.used = ++store.clock;
}

bool Holds(const Store& store, const Catalog& catalog) noexcept {
    for (size_t i = 0; i < catalog.blocks.Size(); ++i) {
        const Resident& block = catalog.blocks[i];
        if (block.readers || block.holds) {
            return true;
        }
    }
    // Workers do not own these pointers. Only the owner reuses a job, after
    // the worker has returned its result into the protected queue.
    for (size_t i = 0; i < store.jobs.Size(); ++i) {
        if (store.jobs[i].catalog == &catalog) {
            return true;
        }
    }
    for (size_t i = 0; i < store.subscriptions.Size(); ++i) {
        if (store.subscriptions[i].catalog == &catalog) {
            return true;
        }
    }
    return false;
}

namespace {

// Build a private image. No reader, callback or pending request can observe it.
// A failed read leaves the original store untouched and releases the source.
Result ReadStartup(Store& store, Catalog& catalog, IoStats& io) noexcept {
    const Directory& directory = catalog.directory;
    const Range startup = directory.startup.order;
    uint64_t bytes = 0;
    for (uint32_t i = 0; i < startup.count; ++i) {
        bytes += directory.entries[directory.packed[startup.first + i]].bytes;
    }
    if (bytes > store.config.limits.payloadBytes) {
        return Fail(Status::Capacity, Fault::PayloadBudget, File::Startup, 0, 0,
                    bytes - store.config.limits.payloadBytes);
    }

    Array<Output> targets(directory.allocator);
    if (!AllocateSlots(catalog.blocks, directory.info.entries) || !targets.Reserve(startup.count)) {
        return Fail(Status::Capacity, Fault::Memory, File::Startup);
    }
    const Result reserved = Reserve(store, bytes, false);
    if (reserved.status != Status::Ok) {
        return reserved;
    }
    for (uint32_t i = 0; i < startup.count; ++i) {
        const uint32_t index = directory.packed[startup.first + i];
        const Entry& entry = directory.entries[index];
        Buffer& block = catalog.blocks[index].data;
        if (!block.Allocate(directory.allocator, entry.bytes) || !targets.TryPushBack({index, block.data})) {
            Return(store, bytes, false);
            return Fail(Status::Capacity, Fault::Memory, File::Startup, entry.guid, entry.offset);
        }
    }
    Result result = ReadPackage(directory, File::Startup, 0, targets.Data(), startup.count, false, io);
    // The source is user code. It may have requested shutdown even on success.
    if (result.status == Status::Ok) {
        RuntimeInfo info{};
        const Status status = QueryRuntime(store.runtime, info);
        if (status != Status::Ok || info.stopRequested || store.stopping ||
            (info.state != RuntimeState::Starting && info.state != RuntimeState::Ready)) {
            result = Fail(Status::Cancelled, Fault::Cancelled);
        }
    }
    if (result.status != Status::Ok) {
        Return(store, bytes, false);
        return result;
    }
    for (uint32_t i = 0; i < startup.count; ++i) {
        Resident& block = catalog.blocks[targets[i].entry];
        Buffer payload = std::move(block.data);
        Commit(store, block, std::move(payload), false);
    }
    return {};
}

Result FirstMount(Store& store, const MountInput& input, MountInfo& out, IoStats& io) noexcept {
    const Source source = input.source;
    if (!source.retain || !source.release || !source.size || !source.read || !input.abi ||
        (input.target != Target::Windows && input.target != Target::Web && input.target != Target::Android &&
         input.target != Target::Ios) ||
        (input.profile != Profile::Development && input.profile != Profile::Shipping)) {
        return Fail(Status::Invalid, Fault::Argument);
    }
    Unique<Catalog> image = MakeUnique<Catalog>(store.heap.Context(), store.heap.Context());
    if (!image) {
        return Fail(Status::Capacity, Fault::Memory);
    }
    const Status retained = source.retain(source.context);
    if (retained != Status::Ok) {
        return SourceError(retained, File::None, 0);
    }
    image->directory.source = source;
    image->retained = true;
    if (Stopped(store)) {
        return Fail(Status::Cancelled, Fault::Cancelled);
    }
    Result result{};
    {
        // Restore the retained source before we release or publish its catalog.
        OwnerRead read(store, *image);
        result = LoadDirectory(image->directory, input, read.Validator(), io);
        if (result.status == Status::Ok) {
            result = ReadStartup(store, *image, io);
        }
    }
    if (Stopped(store)) {
        return Fail(Status::Cancelled, Fault::Cancelled);
    }
    if (result.status != Status::Ok) {
        return result;
    }
    MountInfo& info = image->directory.info;
    info.version.runtime = store.runtime;
    info.version.mount = ++store.nextMount;
    store.active = std::move(image);
    out = info;
    return {};
}

const Alias* FindName(const Directory& directory, Text text) noexcept {
    uint32_t first = 0;
    uint32_t end = static_cast<uint32_t>(directory.names.Size());
    while (first < end) {
        const uint32_t mid = first + (end - first) / 2;
        const Alias& alias = directory.names[mid];
        const int compared = Compare(text, alias.name);
        if (!compared) {
            return &alias;
        }
        if (compared < 0) {
            end = mid;
        } else {
            first = mid + 1;
        }
    }
    return nullptr;
}

} // namespace
} // namespace detail

Result Mount(Store& store, const MountInput& input, MountInfo& out) noexcept {
    RuntimeInfo runtime{};
    const Result access = detail::Owner(store, runtime, true);
    if (access.status != Status::Ok) {
        return access;
    }
    if (store.active || (runtime.state != RuntimeState::Starting && runtime.state != RuntimeState::Ready)) {
        return detail::Fail(Status::Conflict, Fault::Version);
    }
    detail::Guard guard(store);
    detail::IoStats io{};
    const MountInput pinned = input;
    const Result result = detail::FirstMount(store, pinned, out, io);
    detail::Account(store, io);
    return result;
}

Result Current(Store& store, MountInfo& out) noexcept {
    const Result access = detail::Access(store, false);
    if (access.status == Status::Ok) {
        out = store.active->directory.info;
    }
    return access;
}

Result ResolveKey(Store& store, const char* text, uint32_t bytes, Kind type, Key& out) noexcept {
    const Result access = detail::Access(store, false);
    if (access.status != Status::Ok) {
        return access;
    }
    const detail::Text name{reinterpret_cast<const uint8_t*>(text), bytes};
    if (!detail::IsKey(name)) {
        return detail::Fail(Status::Invalid, Fault::Key, File::Catalog);
    }
    const detail::Directory& directory = store.active->directory;
    const detail::Alias* alias = detail::FindName(directory, name);
    if (!alias) {
        return detail::Fail(Status::Invalid, Fault::Key, File::Catalog);
    }
    const detail::Entry& entry = directory.entries[alias->entry];
    if (type != entry.type) {
        return detail::Fail(Status::Invalid, Fault::Type, File::Catalog, entry.guid);
    }
    out = {entry.guid, 0, 0, entry.type, 0};
    return {};
}

Result Describe(Store& store, const Key& key, Description& out) noexcept {
    const Result access = detail::Access(store, false);
    if (access.status != Status::Ok) {
        return access;
    }
    const detail::Catalog& catalog = *store.active;
    uint32_t index = 0;
    const Result result = detail::Lookup(catalog.directory, key, index);
    if (result.status != Status::Ok) {
        return result;
    }
    const detail::Entry& entry = catalog.directory.entries[index];
    out = {key,
           entry.hash,
           entry.pack,
           entry.offset,
           entry.bytes,
           entry.dependencies.count,
           catalog.blocks[index].data.data != nullptr};
    return {};
}

Result Dependency(Store& store, const Key& key, uint32_t index, Key& out) noexcept {
    const Result access = detail::Access(store, false);
    if (access.status != Status::Ok) {
        return access;
    }
    const detail::Directory& directory = store.active->directory;
    uint32_t block = 0;
    const Result result = detail::Lookup(directory, key, block);
    if (result.status != Status::Ok) {
        return result;
    }
    const detail::Range range = directory.entries[block].dependencies;
    if (index >= range.count) {
        return detail::Fail(Status::Invalid, Fault::Argument, File::Catalog, key.guid);
    }
    const detail::Entry& target = directory.entries[directory.dependencies[range.first + index]];
    out = {target.guid, 0, 0, target.type, 0};
    return {};
}

Result Inspect(Store& store, Stats& out) noexcept {
    RuntimeInfo info{};
    const Result access = detail::Owner(store, info, false);
    if (access.status != Status::Ok) {
        return access;
    }
    out = store.stats;
    const uint64_t payload = out.active + out.retired + out.reserved;
    const uint64_t allocated = store.heap.ActiveBytes();
    out.tables = allocated >= payload ? allocated - payload : 0;
    return {};
}

} // namespace nova::resources
