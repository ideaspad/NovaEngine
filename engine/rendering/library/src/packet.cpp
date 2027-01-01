#include "graphics_internal.hpp"

#include "hash/flat_hash_map.hpp"

#include <string.h>
#include <utility>

namespace nova::graphics::detail {
namespace {

// The world sorts records for drawing. A BatchItem still names the original
// declaration, and a span may have many items in a different depth order.
struct Source {
    uint32_t view;
    uint32_t span;
    uint32_t item;
    bool operator==(const Source&) const noexcept = default;
};

uint64_t HashKey(const Source& value) noexcept {
    return Mix64((uint64_t{value.view} << 32) | value.span) ^ RotateLeft64(Mix64(value.item), 17);
}

using Batches = FlatHashMap<Source, uint32_t>;
using Physical = FlatHashMap<uint64_t, uint32_t>;

bool SameVersion(const world::Version& source, const rr::Version& mounted) noexcept {
    static_assert(sizeof(source.revision) == sizeof(mounted.revision.bytes));
    return source.runtime == mounted.runtime && source.mount == mounted.mount && source.device == mounted.device &&
           memcmp(source.revision, mounted.revision.bytes, sizeof(source.revision)) == 0;
}

Status Validate(const Display& display, const world::DrawFrame& frame, const Output& output,
                const rr::MountInfo& mount) noexcept {
    if (!frame.frame.frameId || !frame.submission || !frame.views || !frame.viewCount || !frame.records ||
        !frame.recordCount || !frame.runs || !frame.runCount || frame.runCount > frame.recordCount ||
        frame.viewCount > frame.runCount ||
        (output.areas ? output.areaCount != frame.viewCount : output.areaCount != 0) ||
        (output.batches != nullptr) != (output.batchCount != 0) || (!output.readback.rgba && output.readback.bytes)) {
        return Status::Invalid;
    }
    if (frame.frame.runtime != display.runtime || frame.version.runtime != display.runtime ||
        !SameVersion(frame.version, mount.version)) {
        return Status::Stale;
    }
    if (memcmp(frame.buildId, mount.buildId.bytes, sizeof(frame.buildId))) {
        return Status::Incompatible;
    }
    const uint64_t pixels = uint64_t{display.surface.width} * display.surface.height;
    if (frame.recordCount > display.limits.records || frame.recordCount > UINT32_MAX / kVertices ||
        (output.readback.rgba && (pixels > output.readback.bytes / 4 || pixels > SIZE_MAX / 4))) {
        return Status::Capacity;
    }
    if (output.batchCount > frame.recordCount) {
        return Status::Conflict;
    }
    return Status::Ok;
}

Status Index(const world::DrawFrame& frame, const Output& output, Batches& batches) noexcept {
    if (!batches.Reserve(output.batchCount)) {
        return Status::Capacity;
    }
    for (uint32_t i = 0; i < output.batchCount; ++i) {
        const auto& entry = output.batches[i];
        if (entry.view >= frame.viewCount || entry.span >= frame.views[entry.view].count ||
            entry.item >= frame.views[entry.view].count || !entry.batch.serial) {
            return Status::Invalid;
        }
        const auto status = batches.TryInsert({entry.view, entry.span, entry.item}, i);
        if (status != Batches::MapStatus::Ok) {
            return status == Batches::MapStatus::AlreadyExists ? Status::Conflict : Status::Capacity;
        }
    }
    return Status::Ok;
}

Status Identify(Display& display, const world::DrawRecord& row, uint32_t view, const BatchItem* entries,
                Batches& batches, Quad& quad) noexcept {
    const auto& key = row.texture.key;
    quad.key = {key.guid, key.localId, key.hasLocalId, rr::Kind::Texture, key.variant};
    const Source source{view, row.span, row.item};
    if (row.component != world::ComponentRef{}) {
        const auto& entity = row.component.entity;
        if (entity.world.runtime != display.runtime || entity.world != row.snapshot.world) {
            return Status::Stale;
        }
        if (!row.snapshot.serial || !entity.world.store || !entity.world.generation || !entity.generation ||
            !row.component.type || !row.component.generation || !row.textureField || row.item) {
            return Status::Invalid;
        }
        if (batches.Contains(source)) {
            return Status::Conflict;
        }
        quad.component = row.component;
        quad.field = row.textureField;
        return Status::Ok;
    }
    uint32_t index = 0;
    const auto& origin = row.origin;
    if (row.snapshot.serial || row.snapshot.world != world::WorldRef{} || row.textureField || row.localId ||
        origin.root || origin.asset || origin.node || origin.sites || origin.siteCount ||
        !batches.TryRemove(source, &index)) {
        return Status::Invalid;
    }
    quad.batch = entries[index].batch;
    rr::Selection selection{};
    const Status status = rr::Selected(display.assets, quad.batch, selection).status;
    if (status != Status::Ok) {
        return status;
    }
    if (!SameVersion(row.texture.version, selection.version)) {
        return Status::Stale;
    }
    return selection.actual == quad.key ? Status::Ok : Status::Conflict;
}

bool SameImage(const world::TextureView& image, const rr::View& view) noexcept {
    const uint64_t stride = uint64_t{view.width} * 4;
    return image.rgba && image.rgba == view.pixels && image.width == view.width && image.height == view.height &&
           image.stride == stride && image.bytes == stride * view.height && image.bytes <= view.bytes &&
           image.x == view.x && image.y == view.y && image.sliceWidth == view.sliceWidth &&
           image.sliceHeight == view.sliceHeight;
}

Status Pin(Display& display, Packet& packet, Physical& physical, const world::DrawRecord& row, Quad& quad) noexcept {
    const auto& version = packet.mount.version;
    rd::TextureImage image{};
    const Status found = rd::ImageByKey(display.assets, version, quad.key, image).status;
    if (found != Status::Ok) {
        return found;
    }
    const rr::Lease borrowed{version, quad.key, row.texture.lease};
    const Status valid = rr::Check(display.assets, borrowed, version).status;
    if (valid != Status::Ok) {
        return valid;
    }
    if (image.key != rr::Key{quad.key.guid, 0, 0, rr::Kind::Texture} || !SameImage(row.image, image.view)) {
        return Status::Stale;
    }
    quad.block = image.block;
    // A packet belongs to just one mount. Keep one independent reader of
    // each whole image even if several slices or batches sample it.
    if (const auto* first = physical.Find(image.key.guid)) {
        return packet.quads[*first].block == quad.block ? Status::Ok : Status::Conflict;
    }
    const auto current = static_cast<uint32_t>(packet.quads.Size() - 1);
    if (physical.TryInsert(image.key.guid, current) != Physical::MapStatus::Ok || !packet.leases.TryEmplaceBack()) {
        return Status::Capacity;
    }
    return rr::Acquire(display.assets, image.key, version, packet.leases[packet.leases.Size() - 1]).status;
}

Status Expand(Display& display, const world::DrawFrame& frame, const Output& output, Packet& packet) noexcept {
    Batches batches(display.heap.Context());
    Physical physical(display.heap.Context());
    const uint32_t images = frame.recordCount < packet.mount.entries ? frame.recordCount : packet.mount.entries;
    size_t vertexGroups = frame.recordCount;
#if defined(NOVA_GRAPHICS_METAL)
    // Keep space for a possible capture during Redraw, even if the original draw did not request one.
    ++vertexGroups;
#elif defined(NOVA_GRAPHICS_DIRECT)
    if (display.backend.clientDivisor > 1) {
        ++vertexGroups;
    }
#endif
    if (!packet.quads.Reserve(frame.recordCount) || !packet.vertices.Reserve(vertexGroups) ||
        !packet.leases.Reserve(images) || !physical.Reserve(images)) {
        return Status::Capacity;
    }
    const Status indexed = Index(frame, output, batches);
    if (indexed != Status::Ok) {
        return indexed;
    }
    uint32_t next = 0;
    uint32_t runIndex = 0;
    const Surface& surface = display.surface;
    for (uint32_t v = 0; v < frame.viewCount; ++v) {
        const auto& view = frame.views[v];
        if (!view.viewport || !view.count || !view.runCount || view.first != next || view.firstRun != runIndex ||
            view.count > frame.recordCount - next || view.runCount > frame.runCount - runIndex) {
            return Status::Invalid;
        }
        if (view.target != surface.target || view.targetGeneration != surface.generation) {
            return Status::Stale;
        }
        const Rect clip = output.areas ? output.areas[v] : Rect{0, 0, surface.width, surface.height};
        const uint32_t end = next + view.count;
        for (uint32_t r = 0; r < view.runCount; ++r) {
            const auto& run = frame.runs[runIndex++];
            if (run.first != next || !run.count || run.count > end - next || !run.slotCount || run.slotCount > 8) {
                return Status::Invalid;
            }
            world::TextureKey slots[8]{};
            uint32_t used = 0;
            for (uint32_t i = 0; i < run.count; ++i) {
                const auto& row = frame.records[next++];
                if (row.texture.version != frame.version) {
                    return Status::Stale;
                }
                if (!row.stableOrder || row.stableOrder > view.count || row.span >= view.count ||
                    row.item >= view.count || row.textureSlot >= run.slotCount || row.textureSlot > used) {
                    return Status::Invalid;
                }
                if (row.textureSlot == used) {
                    slots[used++] = row.texture.key;
                } else if (slots[row.textureSlot] != row.texture.key) {
                    return Status::Conflict;
                }
                if (!packet.quads.TryEmplaceBack() || !packet.vertices.TryEmplaceBack()) {
                    return Status::Capacity;
                }
                Quad& quad = packet.quads[next - 1];
                quad.clip = clip;
                quad.run = runIndex - 1;
                Status status = Identify(display, row, v, output.batches, batches, quad);
                if (status == Status::Ok) {
                    status = Pin(display, packet, physical, row, quad);
                }
                if (status == Status::Ok) {
                    status = Vertices(surface, clip, row, packet.vertices[next - 1]);
                }
                if (status != Status::Ok) {
                    return status;
                }
            }
            if (used != run.slotCount) {
                return Status::Invalid;
            }
        }
        if (next != end) {
            return Status::Invalid;
        }
    }
    return next == frame.recordCount && runIndex == frame.runCount && !batches.Size() ? Status::Ok : Status::Invalid;
}
} // namespace

void ReleasePacket(Display& display, Packet& packet) noexcept {
    for (size_t i = packet.leases.Size(); i; --i) {
        auto& lease = packet.leases[i - 1];
        if (lease.serial) {
            (void)rr::Release(display.assets, lease);
        }
    }
    packet.leases.Reset();
    packet.vertices.Reset();
    packet.quads.Reset();
    packet.frame = {};
    packet.mount = {};
    packet.submission = 0;
}

Status BuildPacket(Display& display, const world::DrawFrame& frame, const Output& output, Packet& packet) noexcept {
    Packet next(packet.quads.GetAllocator());
    Status status = rr::Current(display.assets, next.mount).status;
    if (status == Status::Ok) {
        status = Validate(display, frame, output, next.mount);
    }
    if (status == Status::Ok) {
        next.frame = frame.frame;
        next.submission = frame.submission;
        status = Expand(display, frame, output, next);
    }
    if (status != Status::Ok) {
        ReleasePacket(display, next);
        return status;
    }
    ReleasePacket(display, packet);
    packet = std::move(next);
    return Status::Ok;
}
} // namespace nova::graphics::detail
