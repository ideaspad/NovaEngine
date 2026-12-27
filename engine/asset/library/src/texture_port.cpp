#include "store.hpp"

namespace nova::resources::detail {
namespace {

// These source-private borrows also run inside guarded maintenance and drain
// callbacks. Access has already checked the owner before reporting reentry.
Result Observe(Store& store) noexcept {
    const Result access = Access(store, false);
    if (access.status != Status::Reentrant) {
        return access;
    }
    return store.active ? Result{} : Fail(Status::Unavailable, Fault::Version);
}

Result Borrow(const Catalog& catalog, uint32_t index, const Slice* slice, TextureImage& out) noexcept {
    const Entry& entry = catalog.directory.entries[index];
    const Resident& block = catalog.blocks[index];
    const uint64_t offset = 40ull + 24ull * entry.slices.count;
    if (offset > block.data.size ||
        static_cast<uint64_t>(entry.width) * entry.height > (block.data.size - offset) / 4) {
        return Fail(Status::Incompatible, Fault::Block, entry.pack, entry.guid, entry.offset);
    }

    // The upload always owns one complete NBL1 image. A local id changes
    // only the sampled rectangle, never the identity or the pixel origin.
    out.key = {entry.guid, 0, 0, Kind::Texture};
    out.block = entry.hash;
    out.priority = block.priority;
    View& view = out.view;
    view.data = block.data.data;
    view.bytes = block.data.size;
    view.pixels = block.data.data + static_cast<uint32_t>(offset);
    view.width = entry.width;
    view.height = entry.height;
    view.x = slice ? slice->x : 0;
    view.y = slice ? slice->y : 0;
    view.sliceWidth = slice ? slice->width : entry.width;
    view.sliceHeight = slice ? slice->height : entry.height;
    return {};
}

} // namespace

Result AttachTexturesV1(Store& store, const TexturePort& port) noexcept {
    const Result access = Access(store, true);
    if (access.status != Status::Ok) {
        return access;
    }
    if (!port.context || !port.poll || !port.prepare || !port.ready || !port.publish || !port.discard || !port.stop) {
        return Fail(Status::Invalid, Fault::Argument);
    }
    RuntimeInfo info{};
    if (!store.enabled || store.nextChange || store.textures.context ||
        QueryRuntime(store.runtime, info) != Status::Ok || info.state != RuntimeState::Ready) {
        return Fail(Status::Conflict, Fault::Argument);
    }
    store.textures = port;
    return {};
}

Result ImageAt(Store& store, Change ticket, uint32_t index, TextureImage& out) noexcept {
    out = {};
    const Result access = Observe(store);
    if (access.status != Status::Ok) {
        return access;
    }
    const Catalog* image = store.active.Get();
    if (ticket != Change{}) {
        if (!store.candidate || store.candidate->ticket != ticket || !store.candidate->image) {
            return Fail(Status::Stale, Fault::Expired);
        }
        if (store.revision.phase != Phase::Uploading && store.revision.phase != Phase::Ready) {
            return {Status::Pending};
        }
        image = store.candidate->image.Get();
    }
    if (index >= image->directory.entries.Size()) {
        return Fail(Status::Invalid, Fault::Argument);
    }
    if (image->directory.entries[index].type != Kind::Texture || !image->blocks[index].data.data) {
        return {};
    }
    return Borrow(*image, index, nullptr, out);
}

Result ImageByKey(Store& store, const Version& version, const Key& key, TextureImage& out) noexcept {
    out = {};
    const Result access = Observe(store);
    if (access.status != Status::Ok) {
        return access;
    }
    const Catalog& image = *store.active;
    const Directory& directory = image.directory;
    if (version != directory.info.version) {
        return Fail(Status::Stale, Fault::Version, File::None, key.guid);
    }
    uint32_t index = kNone;
    const Result found = Lookup(directory, key, index);
    if (found.status != Status::Ok) {
        return found;
    }
    if (key.type != Kind::Texture) {
        return Fail(Status::Invalid, Fault::Type, File::Catalog, key.guid);
    }
    const Entry& entry = directory.entries[index];
    if (!image.blocks[index].data.data) {
        return Fail(Status::Unavailable, Fault::NotResident, entry.pack, key.guid, entry.offset);
    }
    const Slice* slice = key.hasLocalId ? FindSlice(directory, entry, key.localId) : nullptr;
    return Borrow(image, index, slice, out);
}

Result ImageReaders(Store& store, const Version& version, uint64_t guid, uint32_t& count) noexcept {
    count = 0;
    const Result access = Observe(store);
    if (access.status != Status::Ok) {
        return access;
    }
    if (!guid) {
        return Fail(Status::Invalid, Fault::Argument);
    }
    const Version& current = store.active->directory.info.version;
    if (version.runtime != current.runtime || version.device != current.device || !version.mount ||
        version.mount > current.mount) {
        return Fail(Status::Stale, Fault::Version, File::None, guid);
    }

    const Catalog* image = store.active.Get();
    if (version.mount < current.mount) {
        image = store.retired.Get();
        while (image && image->directory.info.version.mount != version.mount) {
            image = image->retiredNext.Get();
        }
        // Successful mounts are consecutive. A collected old generation has
        // no outstanding readers, even if the active revision now matches it.
        if (!image) {
            return {};
        }
    }
    if (image->directory.info.version != version) {
        return Fail(Status::Stale, Fault::Version, File::None, guid);
    }
    uint32_t index = kNone;
    const Result found = Lookup(image->directory, Key{guid, 0, 0, Kind::Texture}, index);
    if (found.status != Status::Ok) {
        return found;
    }
    const Resident& block = image->blocks[index];
    count = block.readers + block.holds;
    return {};
}

} // namespace nova::resources::detail
