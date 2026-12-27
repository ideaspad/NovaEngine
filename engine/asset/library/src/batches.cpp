#include "store.hpp"

namespace nova::resources {
namespace {

Result BatchAccess(Store& store) noexcept {
    const Result access = detail::Access(store, true);
    if (access.status != Status::Ok) {
        return access;
    }
    return store.enabled ? Result{} : detail::Fail(Status::Unavailable, Fault::Version);
}

// A missing slice may become available in a later catalog. A malformed key cannot.
Result TextureKey(const Key& key) noexcept {
    if (!key.guid) {
        return detail::Fail(Status::Invalid, Fault::Key, File::Catalog);
    }
    if (key.type != Kind::Texture) {
        return detail::Fail(Status::Invalid, Fault::Type, File::Catalog, key.guid);
    }
    if (key.variant) {
        return detail::Fail(Status::Invalid, Fault::Variant, File::Catalog, key.guid);
    }
    if (key.hasLocalId > 1 || (!key.hasLocalId && key.localId)) {
        return detail::Fail(Status::Invalid, Fault::LocalId, File::Catalog, key.guid);
    }
    return {};
}

detail::Reader& Slot(Store& store, uint64_t serial) noexcept {
    return store.readers[static_cast<size_t>((serial - 1) % store.readers.Size())];
}

Result FindBatch(Store& store, Batch batch, detail::Reader*& out) noexcept {
    const Result access = BatchAccess(store);
    if (access.status != Status::Ok) {
        return access;
    }
    if (batch.runtime != store.runtime || !batch.serial) {
        return detail::Fail(Status::Stale, Fault::Expired);
    }
    detail::Reader& reader = Slot(store, batch.serial);
    if (reader.role != detail::Role::Batch || reader.lease.serial != batch.serial ||
        reader.catalog != store.active.Get() || reader.lease.version != store.active->directory.info.version) {
        return detail::Fail(Status::Stale, Fault::Expired);
    }
    out = &reader;
    return {};
}

} // namespace

Result Track(Store& store, const Choice& choice, Batch& out) noexcept {
    const Result access = BatchAccess(store);
    if (access.status != Status::Ok) {
        return access;
    }
    if (out != Batch{}) {
        return detail::Fail(Status::Invalid, Fault::Argument);
    }
    const Result primary = TextureKey(choice.requested);
    if (primary.status != Status::Ok) {
        return primary;
    }
    const bool optional = choice.fallback != Key{};
    if (optional) {
        const Result secondary = TextureKey(choice.fallback);
        if (secondary.status != Status::Ok) {
            return secondary;
        }
    }

    const Version& version = store.active->directory.info.version;
    Lease lease{};
    Result result = Acquire(store, choice.requested, version, lease);
    if (optional && (result.fault == Fault::Key || result.fault == Fault::LocalId)) {
        const Result substitute = Acquire(store, choice.fallback, version, lease);
        // If neither key resolves, diagnose the original request. Report residency
        // and capacity failures against the actual texture.
        if (substitute.status != Status::Invalid) {
            result = substitute;
        }
    }
    if (result.status != Status::Ok) {
        return result;
    }
    detail::Reader& reader = Slot(store, lease.serial);
    reader.role = detail::Role::Batch;
    reader.choice = choice;
    out = {store.runtime, lease.serial};
    return {};
}

Result Selected(Store& store, Batch batch, Selection& out) noexcept {
    detail::Reader* reader = nullptr;
    const Result found = FindBatch(store, batch, reader);
    if (found.status != Status::Ok) {
        return found;
    }
    const Lease& lease = reader->lease;
    out = {reader->choice, lease.key, lease.version, lease.key != reader->choice.requested};
    return {};
}

Result AcquireBatch(Store& store, Batch batch, Lease& out) noexcept {
    detail::Reader* reader = nullptr;
    const Result found = FindBatch(store, batch, reader);
    return found.status == Status::Ok ? Retain(store, reader->lease, out) : found;
}

Result Untrack(Store& store, Batch& batch) noexcept {
    detail::Reader* reader = nullptr;
    const Result found = FindBatch(store, batch, reader);
    if (found.status != Status::Ok) {
        return found;
    }
    Lease lease = reader->lease;
    reader->role = detail::Role::Detached;
    const Result released = Release(store, lease);
    if (released.status != Status::Ok) {
        reader->role = detail::Role::Batch;
        return released;
    }
    batch = {};
    return {};
}

} // namespace nova::resources
