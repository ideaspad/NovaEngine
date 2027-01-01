#include <nova/direct.hpp>

#include "application_port.hpp"
#include "direct_internal.hpp"

#include <new>
#include <string.h>
#include <utility>

namespace nova::direct {
Status Batch::Expand(resources::Store& store, const world::Version& version, const Sprite* sprites,
                     uint32_t count) noexcept {
    if (!records.Reserve(count) || !runs.Reserve(count) || !items.Reserve(count)) {
        return Status::Capacity;
    }
    for (uint32_t i = 0; i < count; ++i) {
        const Sprite& sprite = sprites[i];
        const auto& lease = sprite.texture;
        resources::View view{};
        const auto read = resources::Read(store, lease, view);
        if (read.status != Status::Ok) {
            return read.status;
        }
        if (lease.key.type != resources::Kind::Texture || !view.pixels || view.width > UINT32_MAX / 4) {
            return Status::Invalid;
        }
        if (!records.TryEmplaceBack() || !items.TryPushBack({0, 0, i, sprite.batch})) {
            return Status::Capacity;
        }
        auto& record = records[i];
        const auto& key = lease.key;
        record.texture = {{key.guid, key.localId, key.hasLocalId, key.variant}, version, lease.serial};
        record.transform = {sprite.m00, sprite.m01, sprite.m02, sprite.m10, sprite.m11, sprite.m12};
        record.style.rgba = sprite.rgba;
        record.image = {view.pixels,     uint64_t{view.width} * 4 * view.height,
                        view.width,      view.height,
                        view.width * 4,  view.x,
                        view.y,          view.sliceWidth,
                        view.sliceHeight};
        record.stableOrder = uint64_t{i} + 1;
        record.item = i;

        // A single texture slot preserves input order, including overlapping
        // translucent sprites. Only adjacent entries with the same key merge.
        if (i && record.texture.key == records[i - 1].texture.key) {
            ++runs[runs.Size() - 1].count;
        } else if (!runs.TryPushBack({i, 1, 1})) {
            return Status::Capacity;
        }
    }
    return Status::Ok;
}

namespace {
// Bound retention to the larger measured workload. A bigger request can still
// use the full device limit without pinning that high-water mark on the display.
constexpr uint32_t kRetainedRecords = 128;

struct BatchUse {
    BatchUse(Display& target, uint32_t count, AllocatorContext allocator) noexcept
        : display(target), candidate(allocator) {
        if (display.scratchBusy || display.display->busy) {
            return;
        }
        display.scratchBusy = true;
        // Only complete, accepted batches can enter the cache. All three
        // capacities are equal, even if the input merged into a single run.
        batch = count <= display.scratch.records.Capacity() ? &display.scratch : &candidate;
    }

    BatchUse(const BatchUse&) = delete;
    BatchUse& operator=(const BatchUse&) = delete;

    ~BatchUse() {
        if (batch) {
            // The synchronous packet consumer pins its own leases. No borrowed
            // image or batch reference remains accessible after this call.
            display.scratch.records.Clear();
            display.scratch.runs.Clear();
            display.scratch.items.Clear();
            display.scratchBusy = false;
        }
    }

    void Accept() noexcept {
        if (batch == &candidate && candidate.records.Capacity() <= kRetainedRecords) {
            display.scratch = std::move(candidate);
        }
    }

    Display& display;
    Batch candidate;
    Batch* batch = nullptr;
};

Status OpenImpl(resources::Store& assets, Config& config, bool fixedIntegerClient) noexcept {
    if (config.display) {
        return Status::Conflict;
    }
    auto* frontend = new (std::nothrow) Display(config, fixedIntegerClient);
    if (!frontend) {
        return Status::Capacity;
    }
    const Status status = graphics::detail::OpenDirect(assets, *frontend);
    if (status != Status::Ok) {
        delete frontend;
        return status;
    }
    config.display = frontend;
    return Status::Ok;
}
} // namespace

Status Open(resources::Store& assets, Config& config) noexcept {
    return OpenImpl(assets, config, false);
}

Status detail::OpenApplicationV1(resources::Store& assets, Config& config) noexcept {
    return OpenImpl(assets, config, true);
}

Status Draw(Display& display, FrameToken frame, const Sprite* sprites, uint32_t count, Pixels pixels,
            Receipt& receipt) noexcept {
    auto& device = *display.display;
    const Status current = ValidateFrame(device.runtime, frame);
    if (current != Status::Ok) {
        return current;
    }
    if (!sprites || !count || (!pixels.rgba && pixels.bytes)) {
        return Status::Invalid;
    }
    if (count > device.limits.records ||
        (pixels.rgba && pixels.bytes / 4 < uint64_t{device.surface.width} * device.surface.height)) {
        return Status::Capacity;
    }
    resources::MountInfo mount{};
    const auto selected = resources::FrameMount(device.assets, frame, mount);
    if (selected.status != Status::Ok) {
        return selected.status;
    }
    world::DrawFrame request{};
    request.frame = frame;
    request.submission = 1;
    request.version.runtime = mount.version.runtime;
    request.version.mount = mount.version.mount;
    request.version.device = mount.version.device;
    memcpy(request.version.revision, mount.version.revision.bytes, sizeof(request.version.revision));
    memcpy(request.buildId, mount.buildId.bytes, sizeof(request.buildId));
    BatchUse use(display, count, display.scratchHeap.Context());
    if (!use.batch) {
        return Status::Reentrant;
    }
    Batch& batch = *use.batch;
    const Status prepared = batch.Expand(device.assets, request.version, sprites, count);
    if (prepared != Status::Ok) {
        return prepared;
    }
    const uint32_t runCount = static_cast<uint32_t>(batch.runs.Size());
    const world::DrawPartition view{1, device.surface.target, device.surface.generation, 0, 0, count, 0, runCount};
    request.views = &view;
    request.viewCount = 1;
    request.records = batch.records.Data();
    request.recordCount = count;
    request.runs = batch.runs.Data();
    request.runCount = runCount;

    const graphics::Output output{nullptr, 0, batch.items.Data(), count, {pixels.rgba, pixels.bytes}};
    graphics::Receipt accepted{};
    const Status submitted = graphics::detail::SubmitDirect(device, request, output, accepted);
    if (submitted == Status::Ok) {
        use.Accept();
        const auto& token = accepted.token;
        receipt = {accepted.frame,
                   accepted.mount.version,
                   token.device,
                   token.epoch,
                   token.value,
                   device.stats.adapterVendor,
                   device.stats.adapterDevice,
                   accepted.records,
                   accepted.drawCalls,
                   accepted.readback,
                   accepted.present};
    }
    return submitted;
}

Status Completed(Display& display, const Receipt& receipt, bool& complete) noexcept {
    if (!receipt.frame.frameId) {
        return Status::Invalid;
    }
    if (receipt.frame.runtime != receipt.version.runtime) {
        return Status::Stale;
    }
    const graphics::Token token{receipt.frame.runtime, receipt.device, receipt.epoch, receipt.completion};
    return graphics::Completed(*display.display, token, complete);
}
} // namespace nova::direct
