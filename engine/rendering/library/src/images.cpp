#include "graphics_internal.hpp"

namespace nova::graphics::detail {
namespace {
// Short scans avoid allocating an index for small displays.
constexpr size_t kIndexThreshold = 256;

void ClearPressure(Display& display) noexcept {
    display.stats.shortage = 0;
    display.stats.heldGuid = 0;
    display.stats.heldReaders = 0;
}

rr::Result Short(Display& display, rr::Fault fault, uint64_t guid, uint64_t shortage) noexcept {
    display.stats.shortage = shortage;
    return {Status::Capacity, fault, rr::File::None, guid, 0, shortage};
}

uint64_t Missing(uint64_t used, uint64_t more, uint64_t limit) noexcept {
    // The pool is charged before upload. Existing charges cannot exceed the limit.
    const uint64_t free = limit - used;
    return more > free ? more - free : 0;
}

uint64_t TextureBytes(const Stats& stats) noexcept {
    return stats.active + stats.candidate + stats.retired;
}

bool Older(const Image& a, const Image& b, uint64_t clock) noexcept {
    if (a.priority != b.priority) {
        return a.priority == rr::Priority::Normal;
    }
    return clock - a.used > clock - b.used;
}

rr::Result SetPriority(Display& display, Image& image, rr::Priority priority) noexcept {
    if (image.priority == priority) {
        return {};
    }
    if (priority == rr::Priority::Fixed) {
        const uint64_t shortage = Missing(display.stats.fixed, image.bytes, display.limits.fixed);
        if (shortage) {
            return Short(display, rr::Fault::FixedBudget, image.guid, shortage);
        }
    }
    image.priority = priority;
    Recount(display);
    return {};
}

// CPU priority can change without another draw. Release old pins before
// charging new ones so a swap at the fixed limit does not depend on slot order.
rr::Result RefreshTier(Display& display, bool fixed) noexcept {
    for (Image& image : display.images) {
        if (image.pool != Pool::Current || (image.priority == rr::Priority::Fixed) != fixed) {
            continue;
        }
        rd::TextureImage source{};
        const rr::Key key{image.guid, 0, 0, rr::Kind::Texture};
        const rr::Result read = rd::ImageByKey(display.assets, image.version, key, source);
        if (read.status == Status::Unavailable && read.fault == rr::Fault::NotResident) {
            source.priority = rr::Priority::Normal;
        } else if (read.status != Status::Ok) {
            return read;
        }
        const rr::Result changed = SetPriority(display, image, source.priority);
        if (changed.status != Status::Ok) {
            return changed;
        }
    }
    return {};
}

rr::Result RefreshPriorities(Display& display) noexcept {
    const rr::Result released = RefreshTier(display, true);
    return released.status == Status::Ok ? RefreshTier(display, false) : released;
}

// Check that enough unpinned bytes can be collected before evicting any current
// image. A read lease holds the entire texture, independently of the GPU token.
rr::Result ChooseVictim(Display& display, uint64_t guid, uint64_t shortage, Image*& victim) noexcept {
    uint64_t available = 0;
    uint64_t pending = 0;
    for (Image& image : display.images) {
        if (image.quarantined || image.pool == Pool::Free || image.pool == Pool::Preparing ||
            (image.pool == Pool::Current && image.priority == rr::Priority::Fixed)) {
            continue;
        }
        uint32_t readers = 0;
        if (image.version.mount) {
            const rr::Result held = rd::ImageReaders(display.assets, image.version, image.guid, readers);
            if (held.status != Status::Ok) {
                return held;
            }
        }
        if (readers) {
            if (!display.stats.heldGuid) {
                display.stats.heldGuid = image.guid;
                display.stats.heldReaders = readers;
            }
            continue;
        }
        if (image.pool == Pool::Retired || image.staging.IsValid() ||
            (image.last.IsValid() && !display.backend.gpu->IsComplete(image.last))) {
            pending += image.bytes;
            continue;
        }
        available += image.bytes;
        if (!victim || Older(image, *victim, display.clock)) {
            victim = &image;
        }
    }
    if (victim && available >= shortage) {
        return {};
    }
    if (pending && available + pending >= shortage) {
        return {Status::Pending};
    }
    return Short(display, rr::Fault::PayloadBudget, guid, shortage > available ? shortage - available : 1);
}

rr::Result MakeRoom(Display& display, uint64_t bytes, uint64_t guid, rr::Priority priority) noexcept {
    const Limits& limits = display.limits;
    if (bytes > limits.staging) {
        return Short(display, rr::Fault::ScratchBudget, guid, bytes - limits.staging);
    }
    if (priority == rr::Priority::Fixed) {
        const uint64_t shortage = Missing(display.stats.fixed, bytes, limits.fixed);
        if (shortage) {
            return Short(display, rr::Fault::FixedBudget, guid, shortage);
        }
    }
    if (bytes > limits.textures || !limits.images) {
        return Short(display, rr::Fault::PayloadBudget, guid, bytes > limits.textures ? bytes - limits.textures : 1);
    }
    if (Missing(display.stats.staging, bytes, limits.staging)) {
        return {Status::Pending};
    }
    for (;;) {
        const uint64_t shortage = Missing(TextureBytes(display.stats), bytes, limits.textures);
        if (!shortage && display.stats.images < limits.images) {
            ClearPressure(display);
            return {};
        }
        Image* victim = nullptr;
        const rr::Result selected = ChooseVictim(display, guid, shortage, victim);
        if (selected.status != Status::Ok) {
            return selected;
        }
        (void)display.currentSlots.TryRemove(victim->guid);
        victim->pool = Pool::Retired;
        Recount(display);
        PollImages(display);
        if (display.stats.state != State::Ready) {
            return {Status::Unavailable};
        }
        if (victim->pool != Pool::Free) {
            return {Status::Pending};
        }
    }
}

Image* FreeSlot(Display& display, uint32_t& index) noexcept {
    auto& images = display.images;
    for (uint32_t i = 0; i < images.Size(); ++i) {
        if (images[i].pool == Pool::Free) {
            index = i;
            return &images[i];
        }
    }
    const uint32_t count = static_cast<uint32_t>(images.Size());
    const uint32_t limit = display.limits.images;
    if (count >= limit) {
        return nullptr;
    }
    if (count == images.Capacity()) {
        const uint32_t growth = count ? count : 8;
        if (!images.Reserve(growth > limit - count ? limit : count + growth)) {
            return nullptr;
        }
    }
    if (!images.TryEmplaceBack()) {
        return nullptr;
    }
    index = count;
    return &images[index];
}

rr::Result Reuse(Display& display, Image& image, const rd::TextureImage& source) noexcept {
    if (image.block != source.block) {
        return {Status::Incompatible, rr::Fault::Block, rr::File::None, image.guid};
    }
    if (image.priority != source.priority && source.priority == rr::Priority::Fixed) {
        const rr::Result released = RefreshTier(display, true);
        if (released.status != Status::Ok) {
            return released;
        }
    }
    const rr::Result changed = SetPriority(display, image, source.priority);
    if (changed.status != Status::Ok) {
        return changed;
    }
    image.used = ++display.clock;
    return {};
}

rr::Result Ensure(Display& display, const rr::Version& version, rr::Change ticket, const rd::TextureImage& source,
                  uint32_t& index) noexcept {
    const uint64_t guid = source.key.guid;
    const Pool pool = ticket == rr::Change{} ? Pool::Current : Pool::Preparing;
    for (uint32_t i = 0; i < display.images.Size(); ++i) {
        Image& image = display.images[i];
        if (image.pool != pool || image.guid != guid || image.version != version || image.change != ticket) {
            continue;
        }
        const rr::Result found = Reuse(display, image, source);
        if (found.status == Status::Ok) {
            index = i;
        }
        return found;
    }
    const uint64_t bytes = static_cast<uint64_t>(source.view.width) * source.view.height * 4;
    // A cache hit never consumes scheduling quota. Check before making room
    // so deferred work cannot evict an image or advance the caller's cursor.
    const UploadBudget& limit = display.uploadLimit;
    UploadBudget& spent = display.uploadSpent;
    if (bytes > limit.bytes) {
        return Short(display, rr::Fault::ScratchBudget, guid, bytes - limit.bytes);
    }
    if (spent.tasks >= limit.tasks || spent.bytes > limit.bytes - bytes) {
        return {Status::Pending};
    }
    if (Missing(TextureBytes(display.stats), bytes, display.limits.textures) ||
        display.stats.images >= display.limits.images ||
        (pool == Pool::Current && source.priority == rr::Priority::Fixed)) {
        const rr::Result refreshed = RefreshPriorities(display);
        if (refreshed.status != Status::Ok) {
            return refreshed;
        }
    }
    const rr::Result space = MakeRoom(display, bytes, guid, source.priority);
    if (space.status != Status::Ok) {
        return space;
    }
    uint32_t slot = 0;
    Image* image = FreeSlot(display, slot);
    if (!image) {
        return {Status::Capacity, rr::Fault::Memory, rr::File::None, guid};
    }
    image->pool = pool;
    image->version = version;
    image->change = ticket;
    image->guid = guid;
    image->block = source.block;
    image->priority = source.priority;
    image->bytes = bytes;
    image->used = ++display.clock;
    // Account attempts, including failed encoding and uncertain submission.
    ++spent.tasks;
    spent.bytes += bytes;
    const rr::Result uploaded = Upload(display, *image, source);
    if (uploaded.status == Status::Ok) {
        index = slot;
    } else if (!image->quarantined) {
        *image = {};
    }
    Recount(display);
    return uploaded;
}

rr::Result Enumerate(Display& display, const rr::MountInfo& info, rr::Change ticket, uint32_t& cursor) noexcept {
    const rr::Version version = ticket == rr::Change{} ? info.version : rr::Version{};
    while (cursor < info.entries) {
        rd::TextureImage source{};
        const rr::Result read = rd::ImageAt(display.assets, ticket, cursor, source);
        if (read.status != Status::Ok) {
            return read;
        }
        if (source.key.guid) {
            uint32_t index = 0;
            const rr::Result result = Ensure(display, version, ticket, source, index);
            if (result.status != Status::Ok) {
                return result;
            }
        }
        ++cursor;
    }
    return {};
}

void ResetPreparation(Display& display) noexcept {
    display.preparing = {};
    display.preparingDevice = 0;
    display.prepareIndex = 0;
    display.prepared = false;
}

// Index only after the ordinary path succeeds. The first lookup after warmup
// or publication can seed the entire current set without delaying publication.
void RememberCurrent(Display& display, uint64_t guid, uint32_t slot) noexcept {
    auto& slots = display.currentSlots;
    if (slots.Size() >= display.images.Size()) {
        slots.Clear();
    }
    if (slots.Size()) {
        (void)slots.TryInsert(guid, slot);
        return;
    }
    if (!slots.Reserve(display.stats.images)) {
        return;
    }
    for (uint32_t i = 0; i < display.images.Size(); ++i) {
        const Image& image = display.images[i];
        if (image.pool == Pool::Current) {
            (void)slots.TryInsert(image.guid, i);
        }
    }
}
} // namespace

rr::Result FindImage(Display& display, const rr::Version& version, const rr::Key& key, uint32_t& index) noexcept {
    if (display.stats.state != State::Ready) {
        return {Status::Unavailable};
    }
    ClearPressure(display);
    rd::TextureImage source{};
    const rr::Result read = rd::ImageByKey(display.assets, version, key, source);
    if (read.status != Status::Ok) {
        return read;
    }
    if (display.images.Size() < kIndexThreshold) {
        return Ensure(display, version, {}, source, index);
    }
    const uint64_t guid = source.key.guid;
    if (const uint32_t* slot = display.currentSlots.Find(guid)) {
        Image* hit = display.images.TryGet(*slot);
        if (hit && hit->pool == Pool::Current && hit->guid == guid && hit->version == version &&
            hit->change == rr::Change{}) {
            const rr::Result result = Reuse(display, *hit, source);
            if (result.status == Status::Ok) {
                index = *slot;
            }
            return result;
        }
        (void)display.currentSlots.TryRemove(guid);
    }
    const rr::Result result = Ensure(display, version, {}, source, index);
    if (result.status == Status::Ok) {
        RememberCurrent(display, guid, index);
    }
    return result;
}

rr::Result WarmImages(Display& display, const rr::MountInfo& info) noexcept {
    if (display.stats.state != State::Ready) {
        return {Status::Unavailable};
    }
    ClearPressure(display);
    const rr::Result result = Enumerate(display, info, {}, display.warmIndex);
    if (result.status != Status::Pending) {
        display.warmIndex = 0;
    }
    return result;
}

bool ImagesReady(Display& display, rr::Change ticket) noexcept {
    return display.prepared && display.preparing == ticket && display.preparingDevice == display.stats.device &&
           display.stats.state == State::Ready;
}

rr::Result PrepareImages(Display& display, rr::Change ticket, const rr::MountInfo& info) noexcept {
    if (ticket == rr::Change{}) {
        return {Status::Invalid, rr::Fault::Argument};
    }
    if (display.stats.state != State::Ready) {
        return {Status::Unavailable};
    }
    if (display.preparing != rr::Change{} && display.preparing != ticket) {
        return {Status::Conflict, rr::Fault::Version};
    }
    if (ImagesReady(display, ticket)) {
        return {};
    }
    ClearPressure(display);
    if (display.preparingDevice != display.stats.device) {
        DiscardImages(display, display.preparing);
    }
    if (display.preparing == rr::Change{}) {
        const rr::Result refreshed = RefreshPriorities(display);
        if (refreshed.status != Status::Ok) {
            return refreshed;
        }
    }
    display.preparing = ticket;
    display.preparingDevice = display.stats.device;
    const rr::Result result = Enumerate(display, info, ticket, display.prepareIndex);
    if (result.status != Status::Ok) {
        if (result.status != Status::Pending) {
            DiscardImages(display, ticket);
        }
        return result;
    }
    // PollImages releases staging only after the corresponding upload token.
    for (const Image& image : display.images) {
        if (image.pool == Pool::Preparing && image.change == ticket && image.staging.IsValid()) {
            return {Status::Pending};
        }
    }
    display.prepared = true;
    return {};
}

void PublishImages(Display& display, rr::Change ticket, const rr::Version& version) noexcept {
    if (!ImagesReady(display, ticket)) {
        return;
    }
    display.currentSlots.Clear();
    for (Image& image : display.images) {
        if (image.pool == Pool::Current) {
            image.pool = Pool::Retired;
        } else if (image.pool == Pool::Preparing && image.change == ticket) {
            image.pool = Pool::Current;
            image.change = {};
            image.version = version;
        }
    }
    display.warmIndex = 0;
    ResetPreparation(display);
    Recount(display);
}

void DiscardImages(Display& display, rr::Change ticket) noexcept {
    if (ticket == rr::Change{} || ticket != display.preparing) {
        return;
    }
    for (Image& image : display.images) {
        if (image.pool == Pool::Preparing && image.change == ticket) {
            image.pool = Pool::Retired;
        }
    }
    ResetPreparation(display);
    Recount(display);
}

void RetireAll(Display& display) noexcept {
    display.currentSlots.Clear();
    for (Image& image : display.images) {
        if (image.pool != Pool::Free) {
            image.pool = Pool::Retired;
        }
    }
    ResetPreparation(display);
    display.warmIndex = 0;
    Recount(display);
}
} // namespace nova::graphics::detail
