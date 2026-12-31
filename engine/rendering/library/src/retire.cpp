#include "graphics_internal.hpp"

namespace nova::graphics::detail {
namespace {

void Account(uint64_t& total, uint64_t bytes) noexcept {
    total = bytes > UINT64_MAX - total ? UINT64_MAX : total + bytes;
}

bool Unreferenced(Display& display, const Image& image) noexcept {
    // An unpublished candidate was never available to application readers.
    if (!image.version.mount) {
        return true;
    }
    uint32_t readers = 0;
    const rr::Result result = rd::ImageReaders(display.assets, image.version, image.guid, readers);
    if (result.status != Status::Ok) {
        display.stats.lastError = result.status;
        return false;
    }
    return readers == 0;
}

void CollectImage(Display& display, rhi::IDevice& gpu, Image& image) noexcept {
    if (image.pool == Pool::Free || image.quarantined) {
        return;
    }
    // Upload storage need not wait for the later draw or the last CPU reader.
    if (image.staging.IsValid()) {
        if (!gpu.IsComplete(image.upload) || gpu.DestroyBuffer(image.staging).IsErr()) {
            return;
        }
        image.staging = {};
    }
    if (image.pool != Pool::Retired || !gpu.IsComplete(image.last) || !Unreferenced(display, image)) {
        return;
    }
    if (image.group.IsValid()) {
        if (gpu.DestroyBindGroup(image.group).IsErr()) {
            return;
        }
        image.group = {};
    }
    // A failed transfer leaves both handles owned here. Retry on a later pump
    // without destroying the group twice. The RHI owns any further deferral.
    if (gpu.RetireTexture(image.texture, image.view).IsOk()) {
        Account(display.stats.reclaimed, image.bytes);
        image = {};
    }
}

} // namespace

void Recount(Display& display) noexcept {
    Stats& stats = display.stats;
    stats.active = stats.candidate = stats.retired = stats.staging = stats.fixed = 0;
    stats.vertexBytes = 0;
    stats.images = stats.pending = stats.deferred = stats.quarantined = 0;
    for (const Image& image : display.images) {
        if (image.pool == Pool::Free) {
            continue;
        }
        ++stats.images;
        if (image.pool == Pool::Retired) {
            stats.retired += image.bytes;
            ++stats.deferred;
        } else {
            uint64_t& bytes = image.pool == Pool::Current ? stats.active : stats.candidate;
            bytes += image.bytes;
            if (image.priority == rr::Priority::Fixed) {
                stats.fixed += image.bytes;
            }
        }
        if (image.staging.IsValid()) {
            stats.staging += image.bytes;
            ++stats.pending;
        }
        if (image.quarantined) {
            ++stats.quarantined;
        }
    }
    for (const Transient& item : display.transient) {
        if (item.buffer.IsValid()) {
            ++stats.pending;
            Account(stats.vertexBytes, item.bytes);
            if (item.quarantined) {
                ++stats.quarantined;
            }
        }
    }
    const uint64_t textures = stats.active + stats.candidate + stats.retired;
    if (textures > stats.peakTextures) {
        stats.peakTextures = textures;
    }
    if (stats.staging > stats.peakStaging) {
        stats.peakStaging = stats.staging;
    }
    if (stats.vertexBytes > stats.peakVertexBytes) {
        stats.peakVertexBytes = stats.vertexBytes;
    }
}

void PollImages(Display& display) noexcept {
    Recount(display);
    if (!display.backend.gpu) {
        return;
    }
    rhi::IDevice& gpu = *display.backend.gpu;
    gpu.Poll();
    CheckLoss(display);
    if (gpu.IsLost() || display.stats.state == State::Lost || display.stats.state == State::Quarantined) {
        return;
    }
    for (Transient& item : display.transient) {
        // An empty token without quarantine is a failed pre-submit cleanup.
        if (item.buffer.IsValid() && !item.quarantined &&
            (item.token == rhi::SubmissionToken{} || gpu.IsComplete(item.token)) &&
            gpu.DestroyBuffer(item.buffer).IsOk()) {
            item = {};
        }
    }
    for (Image& image : display.images) {
        CollectImage(display, gpu, image);
    }
    Recount(display);
}

void AbandonImages(Display& display) noexcept {
    // Called only after the old device has been torn down. Never issue its
    // handles to a replacement, even if the new queue repeats token values.
    for (Image& image : display.images) {
        if (image.pool != Pool::Free) {
            Account(display.stats.abandoned, image.bytes);
        }
        image = {};
    }
    for (Transient& item : display.transient) {
        item = {};
    }
    Recount(display);
}

} // namespace nova::graphics::detail
