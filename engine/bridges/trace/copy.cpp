#include "src.hpp"

#include <float.h>
#include <new>

namespace nova::trace {
namespace {
// Three indices share one allocation. Span -> start ordinal, ordinal -> row,
// and row -> batch and note. Textures, tags and components can repeat.
struct Link {
    uint32_t start = UINT32_MAX;
    uint32_t row = UINT32_MAX;
    uint32_t batch = UINT32_MAX;
    uint32_t note = UINT32_MAX;
};

bool IsFinite(float n) noexcept {
    return n >= -FLT_MAX && n <= FLT_MAX;
}

Status CheckRecord(const world::DrawRecord& row, const world::Version& version) noexcept {
    if (row.texture.version != version) {
        return Status::Stale;
    }
    const world::TextureKey& key = row.texture.key;
    const world::Matrix& m = row.transform;
    if (!key.guid || key.hasLocalId > 1 || (!key.hasLocalId && key.localId) || !IsFinite(m.m00) || !IsFinite(m.m01) ||
        !IsFinite(m.m02) || !IsFinite(m.m10) || !IsFinite(m.m11) || !IsFinite(m.m12) || !IsFinite(row.style.depth) ||
        !(row.opacity >= 0 && row.opacity <= 1) || row.group.mode > world::DrawOrder::TransparentDepth ||
        (row.group.mode == world::DrawOrder::TransparentDepth && (row.style.depth < 0 || row.style.depth > 1))) {
        return Status::Invalid;
    }
    const world::Origin& origin = row.origin;
    if (origin.siteCount > kMaxSites) {
        return Status::Capacity;
    }
    if (row.component == world::ComponentRef{}) {
        if (row.snapshot.world != world::WorldRef{} || row.snapshot.serial || row.localId || row.textureField ||
            origin.root || origin.asset || origin.node || origin.siteCount || origin.sites) {
            return Status::Invalid;
        }
        return Status::Ok;
    }
    const world::EntityRef& entity = row.component.entity;
    if (entity.world.runtime != version.runtime || row.snapshot.world != entity.world) {
        return Status::Stale;
    }
    if (!entity.world.store || !entity.world.generation || !entity.generation || !row.component.type ||
        !row.component.generation || !row.snapshot.serial || !row.textureField || row.item ||
        (origin.siteCount && !origin.sites)) {
        return Status::Invalid;
    }
    return Status::Ok;
}

graphics::Rect Clip(const graphics::Output& out, const graphics::Receipt& receipt, uint32_t view) noexcept {
    return out.areas ? out.areas[view] : graphics::Rect{0, 0, receipt.width, receipt.height};
}

Status IndexView(const world::DrawFrame& frame, const world::DrawPartition& part, Link* links) noexcept {
    uint32_t next = part.first;
    const uint32_t end = part.first + part.count;
    for (uint32_t i = 0; i < part.runCount; ++i) {
        const world::DrawRun& run = frame.runs[part.firstRun + i];
        if (run.first != next || !run.count || run.count > end - next || !run.slotCount || run.slotCount > 8) {
            return Status::Invalid;
        }
        world::TextureKey slots[8]{};
        uint32_t used = 0;
        for (uint32_t j = 0; j < run.count; ++j, ++next) {
            const world::DrawRecord& row = frame.records[next];
            if (row.textureSlot >= run.slotCount || row.textureSlot > used || !row.stableOrder ||
                row.stableOrder > part.count) {
                return Status::Invalid;
            }
            const Status checked = CheckRecord(row, frame.version);
            if (checked != Status::Ok) {
                return checked;
            }
            if (row.textureSlot == used) {
                slots[used++] = row.texture.key;
            } else if (slots[row.textureSlot] != row.texture.key) {
                return Status::Conflict;
            }
            Link& ordinal = links[part.first + static_cast<uint32_t>(row.stableOrder - 1)];
            if (ordinal.row != UINT32_MAX) {
                return Status::Conflict;
            }
            ordinal.row = next;
        }
        if (used != run.slotCount) {
            return Status::Invalid;
        }
    }
    if (next != end) {
        return Status::Invalid;
    }

    // Every span expands to [0, count). Walk once in declaration order so
    // later lookups also work for shuffled notes and batches.
    uint32_t spans = 0;
    bool direct = false;
    for (uint32_t i = part.first; i < end; ++i) {
        const world::DrawRecord& row = frame.records[links[i].row];
        if (!row.item) {
            if (row.span != spans) {
                return Status::Conflict;
            }
            links[part.first + spans].start = i;
            direct = row.component == world::ComponentRef{};
            ++spans;
        } else if (!direct || row.span != spans - 1 || row.item != i - links[part.first + row.span].start) {
            return Status::Conflict;
        }
    }
    return Status::Ok;
}

Status IndexFrame(const world::DrawFrame& frame, const graphics::Output& out, const graphics::Receipt& receipt,
                  Link* links) noexcept {
    uint32_t next = 0;
    uint32_t runs = 0;
    for (uint32_t i = 0; i < frame.viewCount; ++i) {
        const world::DrawPartition& part = frame.views[i];
        if (part.target != receipt.target || part.targetGeneration != receipt.targetGeneration) {
            return Status::Stale;
        }
        const graphics::Rect clip = Clip(out, receipt, i);
        if (!clip.width || !clip.height || clip.x >= receipt.width || clip.width > receipt.width - clip.x ||
            clip.y >= receipt.height || clip.height > receipt.height - clip.y || !part.viewport || part.first != next ||
            (!part.count && frame.recordCount) || part.count > frame.recordCount - next || part.firstRun != runs ||
            part.runCount > frame.runCount - runs) {
            return Status::Invalid;
        }
        const Status indexed = IndexView(frame, part, links);
        if (indexed != Status::Ok) {
            return indexed;
        }
        next += part.count;
        runs += part.runCount;
    }
    return next == frame.recordCount && runs == frame.runCount ? Status::Ok : Status::Invalid;
}

uint32_t Locate(const world::DrawFrame& frame, const Link* links, uint32_t view, uint32_t span,
                uint32_t item) noexcept {
    if (view >= frame.viewCount) {
        return UINT32_MAX;
    }
    const world::DrawPartition& part = frame.views[view];
    if (span >= part.count) {
        return UINT32_MAX;
    }
    const uint32_t start = links[part.first + span].start;
    const uint32_t end = part.first + part.count;
    if (start >= end || item >= end - start) {
        return UINT32_MAX;
    }
    const uint32_t index = links[start + item].row;
    return frame.records[index].span == span ? index : UINT32_MAX;
}

Status Associate(const Plan& plan, const world::DrawFrame& frame, const graphics::Output& out, Link* links) noexcept {
    for (uint32_t i = 0; i < out.batchCount; ++i) {
        const graphics::BatchItem& entry = out.batches[i];
        if (entry.batch.runtime != frame.frame.runtime) {
            return Status::Stale;
        }
        const uint32_t index = Locate(frame, links, entry.view, entry.span, entry.item);
        if (!entry.batch.serial || index == UINT32_MAX) {
            return Status::Invalid;
        }
        if (links[index].batch != UINT32_MAX || frame.records[index].component != world::ComponentRef{}) {
            return Status::Conflict;
        }
        links[index].batch = i;
    }
    for (uint32_t i = 0; i < frame.recordCount; ++i) {
        if (frame.records[i].component == world::ComponentRef{} && links[i].batch == UINT32_MAX) {
            return Status::Invalid;
        }
    }
    for (uint32_t i = 0; i < plan.noteCount; ++i) {
        const Note& note = plan.notes[i];
        const uint32_t index = Locate(frame, links, note.view, note.span, note.item);
        if (note.kind > Kind::Ui || note.source > Source::Attached) {
            return Status::Invalid;
        }
        if (index == UINT32_MAX || links[index].note != UINT32_MAX) {
            return Status::Conflict;
        }
        const world::DrawRecord& row = frame.records[index];
        if (row.style.tag != note.tag || row.component != note.component || row.textureField != note.field) {
            return Status::Conflict;
        }
        if (links[index].batch != UINT32_MAX) {
            if (note.kind == Kind::Scene || note.source != Source::Unknown || note.opacityField ||
                note.batch != out.batches[links[index].batch].batch) {
                return Status::Conflict;
            }
        } else if (note.kind != Kind::Scene || note.batch != resources::Batch{}) {
            return Status::Conflict;
        }
        links[index].note = i;
    }
    return Status::Ok;
}

void Freeze(const Plan& plan, const world::DrawFrame& frame, const graphics::Output& out,
            const graphics::Receipt& receipt, const Link* links, Record* rows) noexcept {
    for (uint32_t v = 0; v < frame.viewCount; ++v) {
        const world::DrawPartition& part = frame.views[v];
        const graphics::Rect clip = Clip(out, receipt, v);
        for (uint32_t i = part.first; i < part.first + part.count; ++i) {
            const world::DrawRecord& row = frame.records[i];
            const Link& link = links[i];
            Record& dst = rows[i];
            dst = {};
            if (link.note != UINT32_MAX) {
                // Only declarations checked against this exact occurrence reach here.
                dst.note = plan.notes[link.note];
            } else {
                dst.note.view = v;
                dst.note.span = row.span;
                dst.note.item = row.item;
                dst.note.tag = row.style.tag;
                dst.note.component = row.component;
                dst.note.field = row.textureField;
                if (link.batch != UINT32_MAX) {
                    dst.note.batch = out.batches[link.batch].batch;
                } else {
                    dst.note.kind = Kind::Scene;
                }
            }
            dst.index = i;
            dst.pass = part.pass;
            dst.viewport = part.viewport;
            dst.order = row.stableOrder;
            dst.clip = clip;
            dst.transform = row.transform;
            dst.group = row.group;
            dst.rgba = row.style.rgba;
            dst.opacity = row.opacity;
            dst.depth = row.style.depth;
            const world::TextureKey& key = row.texture.key;
            dst.texture = {key.guid, key.localId, key.hasLocalId, resources::Kind::Texture, key.variant};
            dst.localId = row.localId;
            dst.root = row.origin.root;
            dst.asset = row.origin.asset;
            dst.node = row.origin.node;
            dst.siteCount = row.origin.siteCount;
            for (uint32_t s = 0; s < dst.siteCount; ++s) {
                dst.sites[s] = row.origin.sites[s];
            }
        }
    }
}
} // namespace

Status Copy(const Plan& plan, const world::DrawFrame& frame, const graphics::Output& out,
            const graphics::Receipt& receipt, Record* rows, uint32_t capacity) noexcept {
    if (frame.recordCount > capacity) {
        return Status::Capacity;
    }
    if (!frame.viewCount || !frame.views || frame.viewCount > (frame.recordCount ? frame.recordCount : 1u) ||
        (frame.recordCount && (!frame.records || !rows)) || (frame.runCount && !frame.runs) ||
        frame.runCount > frame.recordCount || (out.areas ? out.areaCount != frame.viewCount : out.areaCount != 0) ||
        (out.batchCount && !out.batches) || (plan.noteCount && !plan.notes)) {
        return Status::Invalid;
    }
    if (out.batchCount > frame.recordCount || plan.noteCount > frame.recordCount) {
        return Status::Conflict;
    }

    // The destination may still hold live history. Finish all fallible work
    // before touching it, including validation of the final note and path.
    constexpr uint32_t kInline = 256;
    Link local[kInline];
    Link* links = local;
    if (frame.recordCount > kInline) {
        if (SIZE_MAX / frame.recordCount < sizeof(Link)) {
            return Status::Capacity;
        }
        links = new (std::nothrow) Link[frame.recordCount];
        if (!links) {
            return Status::Capacity;
        }
    }
    Status status = IndexFrame(frame, out, receipt, links);
    if (status == Status::Ok) {
        status = Associate(plan, frame, out, links);
    }
    if (status == Status::Ok) {
        Freeze(plan, frame, out, receipt, links, rows);
    }
    if (links != local) {
        delete[] links;
    }
    return status;
}
} // namespace nova::trace
