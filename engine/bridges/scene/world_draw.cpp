#include <nova/world_draw.hpp>

#include "hash/flat_hash_map.hpp"
#include "math/transform2d.hpp"
#include "memory/capacity.hpp"
#include "world_internal.hpp"

#include <string.h>
#include <utility>

namespace nova::world {
namespace {

using detail::Error;
using detail::Full;

DrawResult Failure(Outcome error, uint32_t view = UINT32_MAX, uint32_t span = UINT32_MAX,
                   uint32_t item = UINT32_MAX) noexcept {
    return {error, view, span, item};
}

Status Synchronous(Status status) noexcept {
    return status == Status::Pending ? Status::Invalid : status;
}

// Only the first record for each source binding owns a temporary reader.
// Records are sorted before any retain, so their indices remain stable.
struct Submission {
    explicit Submission(Store& owner) noexcept
        : resources(owner.resources), partitions(owner.heap.Context()), records(owner.heap.Context()),
          runs(owner.heap.Context()), owners(owner.heap.Context()) {}
    Submission(const Submission&) = delete;
    Submission& operator=(const Submission&) = delete;
    ~Submission() {
        while (owners.Size()) {
            resources.release(resources.context, records[owners[owners.Size() - 1]].texture);
            owners.PopBack();
        }
    }

    const Resources& resources;
    Array<DrawPartition> partitions;
    Array<DrawRecord> records;
    Array<DrawRun> runs;
    Array<uint32_t> owners;
};

bool Nonzero(const uint8_t (&value)[32]) noexcept {
    for (const uint8_t byte : value) {
        if (byte) {
            return true;
        }
    }
    return false;
}

bool IsEmpty(const SceneDraw& scene) noexcept {
    return !scene.snapshot.serial && scene.snapshot.world == WorldRef{} && scene.component == ComponentRef{} &&
           !scene.textureField && !scene.opacityField && !scene.style.tag && scene.style.rgba == DrawStyle{}.rgba &&
           scene.style.depth == 0;
}

bool ValidSlots(uint32_t slots) noexcept {
    return slots == 1 || slots == 2 || slots == 4 || slots == 8;
}

DrawResult Measure(const DrawRequest& request, uint32_t& total) noexcept {
    const Outcome invalid = Error(Status::Invalid, Reason::Field);
    if (!request.views || !request.viewCount || !request.submission || !Nonzero(request.buildId)) {
        return Failure(invalid);
    }
    size_t bytes = 0;
    if (!CheckByteSize(request.viewCount, sizeof(DrawView), bytes)) {
        return Failure(Full());
    }
    for (uint32_t v = 0; v < request.viewCount; ++v) {
        const DrawView& view = request.views[v];
        if (!view.viewport || !view.target || !view.targetGeneration || !view.spans || !view.spanCount ||
            !ValidSlots(view.textureSlots)) {
            return Failure(invalid, v);
        }
        if (!CheckByteSize(view.spanCount, sizeof(DrawSpan), bytes)) {
            return Failure(Full(), v);
        }
        for (uint32_t prior = 0; prior < v; ++prior) {
            const DrawView& other = request.views[prior];
            if (view.viewport == other.viewport && view.target == other.target &&
                view.targetGeneration == other.targetGeneration && view.pass == other.pass) {
                return Failure(Error(Status::Conflict, Reason::Duplicate), v);
            }
        }
        uint32_t remaining = view.maxRecords;
        for (uint32_t s = 0; s < view.spanCount; ++s) {
            const DrawSpan& span = view.spans[s];
            const DrawOrder mode = span.group.mode;
            if ((mode != DrawOrder::Painter && mode != DrawOrder::TransparentDepth) ||
                (span.direct ? (!span.count || !IsEmpty(span.scene)) : (span.count || !span.scene.textureField))) {
                return Failure(invalid, v, s);
            }
            const uint32_t count = span.direct ? span.count : 1;
            if (count > remaining || count > UINT32_MAX - total) {
                const uint32_t room = remaining < UINT32_MAX - total ? remaining : UINT32_MAX - total;
                return Failure(Full(), v, s, room);
            }
            if (!CheckByteSize(count, sizeof(DirectDraw), bytes)) {
                return Failure(Full(), v, s);
            }
            remaining -= count;
            total += count;
        }
    }
    return {};
}

// CopyImage visits active slots in ascending order, leaving holes out.
// Slot lookup narrows the search. Only the entire identity authorizes a hit.
template <class Row, class Ref> const Row* FindSlot(const Row* rows, uint32_t count, Ref key) noexcept {
    uint32_t lower = 0;
    uint32_t upper = count;
    while (lower < upper) {
        const uint32_t middle = lower + (upper - lower) / 2;
        if (rows[middle].ref.slot < key.slot) {
            lower = middle + 1;
        } else {
            upper = middle;
        }
    }
    return lower < count && rows[lower].ref == key ? &rows[lower] : nullptr;
}

Outcome Resolve(Store& store, const SceneDraw& scene, DrawRecord& record) noexcept {
    const ComponentRef ref = scene.component;
    if (scene.snapshot.world.runtime != store.runtime || ref.entity.world.runtime != store.runtime) {
        return Error(Status::Invalid, Reason::WrongRuntime, ref);
    }
    if (ref.entity.world != scene.snapshot.world) {
        return Error(Status::Invalid, Reason::WrongWorld, ref);
    }
    SnapshotView image{};
    const Outcome read = ReadSnapshot(store, scene.snapshot, image);
    if (read.status != Status::Ok) {
        return read;
    }
    const ComponentView* component = FindSlot(image.components, image.info.components, ref);
    if (!component) {
        return Error(Status::Stale, Reason::StaleComponent, ref);
    }
    const EntityView* entity = FindSlot(image.entities, image.info.entities, ref.entity);
    if (!entity) {
        return Error(Status::Stale, Reason::StaleEntity, ref);
    }
    const BoundField* texture = nullptr;
    for (uint32_t i = 0; i < component->bindingCount; ++i) {
        if (component->bindings[i].field == scene.textureField) {
            texture = &component->bindings[i];
            break;
        }
    }
    if (!texture) {
        return Error(Status::Invalid, Reason::Field, ref, scene.textureField);
    }
    if (scene.opacityField) {
        const Field* opacity = nullptr;
        for (uint32_t i = 0; i < component->fieldCount; ++i) {
            if (component->fields[i].id == scene.opacityField) {
                opacity = &component->fields[i];
                break;
            }
        }
        if (!opacity || opacity->kind != FieldKind::Float32 || !IsFiniteFloat(opacity->scalar) || opacity->scalar < 0 ||
            opacity->scalar > 1) {
            return Error(Status::Invalid, Reason::Field, ref, scene.opacityField);
        }
        record.opacity = opacity->scalar;
    }
    record.snapshot = scene.snapshot;
    record.component = ref;
    record.localId = component->localId;
    record.origin = entity->origin;
    record.transform = entity->world;
    record.style = scene.style;
    record.textureField = scene.textureField;
    record.texture = texture->binding;
    return {};
}

Outcome Validate(const DrawRecord& record, const Version& version) noexcept {
    const Matrix& m = record.transform;
    const float depth = record.style.depth;
    if (!IsFiniteFloat(m.m00) || !IsFiniteFloat(m.m01) || !IsFiniteFloat(m.m02) || !IsFiniteFloat(m.m10) ||
        !IsFiniteFloat(m.m11) || !IsFiniteFloat(m.m12) || !IsFiniteFloat(depth) ||
        (record.group.mode == DrawOrder::TransparentDepth && (depth < 0 || depth > 1))) {
        return Error(Status::Invalid, Reason::Field, record.component);
    }
    const Binding& binding = record.texture;
    if (binding.version.runtime != version.runtime) {
        return Error(Status::Invalid, Reason::WrongRuntime, record.component, record.textureField);
    }
    if (!binding.lease || binding.version != version) {
        return Error(Status::Stale, Reason::Resource, record.component, record.textureField);
    }
    const TextureKey& key = binding.key;
    if (!key.guid || key.hasLocalId > 1 || (!key.hasLocalId && key.localId)) {
        return Error(Status::Invalid, Reason::Resource, record.component, record.textureField);
    }
    return {};
}

int CompareGroup(const DrawGroup& a, const DrawGroup& b) noexcept {
    if (a.canvasOrder != b.canvasOrder) {
        return a.canvasOrder < b.canvasOrder ? -1 : 1;
    }
    if (a.canvasCreation != b.canvasCreation) {
        return a.canvasCreation < b.canvasCreation ? -1 : 1;
    }
    if (a.canvas != b.canvas) {
        return a.canvas < b.canvas ? -1 : 1;
    }
    if (a.sortingLayer != b.sortingLayer) {
        return a.sortingLayer < b.sortingLayer ? -1 : 1;
    }
    if (a.zIndex != b.zIndex) {
        return a.zIndex < b.zIndex ? -1 : 1;
    }
    if (a.groupOrder != b.groupOrder) {
        return a.groupOrder < b.groupOrder ? -1 : 1;
    }
    return 0;
}

bool Before(const DrawRecord& a, const DrawRecord& b) noexcept {
    const int group = CompareGroup(a.group, b.group);
    if (group) {
        return group < 0;
    }
    // Keep the comparator transitive even on malformed input. Conflicting
    // declarations become adjacent and are rejected before retaining leases.
    if (a.group.mode != b.group.mode) {
        return a.group.mode < b.group.mode;
    }
    if (a.group.mode == DrawOrder::TransparentDepth && a.style.depth != b.style.depth) {
        return a.style.depth > b.style.depth;
    }
    return a.stableOrder < b.stableOrder;
}

void Sift(DrawRecord* rows, uint32_t root, uint32_t count) noexcept {
    while (root < count / 2) {
        uint32_t child = root * 2 + 1;
        if (child + 1 < count && Before(rows[child], rows[child + 1])) {
            ++child;
        }
        if (!Before(rows[root], rows[child])) {
            break;
        }
        std::swap(rows[root], rows[child]);
        root = child;
    }
}

// Unique per-item order makes ties explicit. The normal painter path needs
// only a linear scan. Otherwise heapsort bounds work without a scratch array.
void Order(DrawRecord* rows, uint32_t count) noexcept {
    uint32_t i = 1;
    while (i < count && !Before(rows[i], rows[i - 1])) {
        ++i;
    }
    if (i == count) {
        return;
    }
    for (uint32_t parent = count / 2; parent; --parent) {
        Sift(rows, parent - 1, count);
    }
    while (count > 1) {
        --count;
        std::swap(rows[0], rows[count]);
        Sift(rows, 0, count);
    }
}

// The sort exposes a conflict, but neither the mode nor depth order tells us
// which declaration introduced it. Recover the first occurrence of each
// mode in this group and report the later of those two original positions.
const DrawRecord& ConflictingDeclaration(const DrawRecord* rows, uint32_t count, uint32_t boundary) noexcept {
    const DrawRecord* first = &rows[boundary - 1];
    const DrawRecord* second = &rows[boundary];
    for (uint32_t i = 0; i < count; ++i) {
        const DrawRecord& candidate = rows[i];
        if (CompareGroup(candidate.group, first->group) != 0) {
            continue;
        }
        const DrawRecord*& earliest = candidate.group.mode == first->group.mode ? first : second;
        if (candidate.stableOrder < earliest->stableOrder) {
            earliest = &candidate;
        }
    }
    return first->stableOrder < second->stableOrder ? *second : *first;
}

DrawResult Batch(Submission& work, uint32_t v, uint32_t slotLimit) noexcept {
    DrawPartition& part = work.partitions[v];
    DrawRecord* rows = work.records.Data() + part.first;
    Order(rows, part.count);
    TextureKey keys[8]{};
    DrawRun* run = nullptr;
    for (uint32_t i = 0; i < part.count; ++i) {
        DrawRecord& row = rows[i];
        if (i && CompareGroup(rows[i - 1].group, row.group) != 0) {
            run = nullptr;
        } else if (i && rows[i - 1].group.mode != row.group.mode) {
            const DrawRecord& cause = ConflictingDeclaration(rows, part.count, i);
            return Failure(Error(Status::Conflict, Reason::Duplicate, cause.component), v, cause.span, cause.item);
        }
        uint32_t slot = 0;
        if (run) {
            while (slot < run->slotCount && keys[slot] != row.texture.key) {
                ++slot;
            }
        }
        if (!run || slot == slotLimit) {
            if (!work.runs.TryPushBack({part.first + i})) {
                return Failure(Full(), v, row.span, row.item);
            }
            run = &work.runs[work.runs.Size() - 1];
            ++part.runCount;
            slot = 0;
        }
        if (slot == run->slotCount) {
            keys[slot] = row.texture.key;
            ++run->slotCount;
        }
        row.textureSlot = slot;
        ++run->count;
    }
    return {};
}

DrawResult Build(Store& store, Submission& work, const DrawRequest& request) noexcept {
    uint32_t total = 0;
    const DrawResult measured = Measure(request, total);
    if (measured.outcome.status != Status::Ok) {
        return measured;
    }
    // Array::Reserve checks the element byte products on both pointer widths.
    if (!work.partitions.Reserve(request.viewCount) || !work.records.Reserve(total) || !work.runs.Reserve(total)) {
        return Failure(Full());
    }
    for (uint32_t v = 0; v < request.viewCount; ++v) {
        const DrawView& view = request.views[v];
        DrawPartition part{view.viewport, view.target, view.targetGeneration, view.pass};
        part.first = static_cast<uint32_t>(work.records.Size());
        part.firstRun = static_cast<uint32_t>(work.runs.Size());
        for (uint32_t s = 0; s < view.spanCount; ++s) {
            const DrawSpan& span = view.spans[s];
            const uint32_t count = span.direct ? span.count : 1;
            for (uint32_t item = 0; item < count; ++item) {
                if (!work.records.TryEmplaceBack()) {
                    return Failure(Full(), v, s, item);
                }
                DrawRecord& record = work.records[work.records.Size() - 1];
                record.group = span.group;
                record.span = s;
                record.item = item;
                record.stableOrder = ++part.count;
                if (span.direct) {
                    const DirectDraw& direct = span.direct[item];
                    record.transform = direct.transform;
                    record.texture = direct.texture;
                    record.style = direct.style;
                } else {
                    const Outcome result = Resolve(store, span.scene, record);
                    if (result.status != Status::Ok) {
                        return Failure(result, v, s, item);
                    }
                }
                const Outcome valid = Validate(record, request.version);
                if (valid.status != Status::Ok) {
                    return Failure(valid, v, s, item);
                }
            }
        }
        if (!work.partitions.TryPushBack(part)) {
            return Failure(Full(), v);
        }
        const DrawResult batched = Batch(work, v, view.textureSlots);
        if (batched.outcome.status != Status::Ok) {
            return batched;
        }
    }
    return {};
}

Outcome Current(const Resources& resources, const Version& version) noexcept {
    Version selected{};
    const Status status = Synchronous(resources.current(resources.context, selected));
    if (status != Status::Ok || selected != version) {
        return Error(status == Status::Ok ? Status::Stale : status, Reason::Resource);
    }
    return {};
}

bool ValidImage(const TextureView& view) noexcept {
    // Require a full addressable RGBA8 row for every scanline, then check
    // slice extents by subtraction so malformed endpoints cannot wrap.
    return view.rgba && view.width && view.height && view.width <= view.stride / 4 &&
           view.bytes >= uint64_t{view.stride} * view.height && static_cast<size_t>(view.bytes) == view.bytes &&
           view.sliceWidth && view.sliceHeight && view.x < view.width && view.y < view.height &&
           view.sliceWidth <= view.width - view.x && view.sliceHeight <= view.height - view.y;
}

// Build has already validated the full version of every record against the
// single selected version. Both the original reader and slice must match.
struct SourceKey {
    uint64_t lease;
    TextureKey key;
    constexpr bool operator==(const SourceKey&) const noexcept = default;
};

uint64_t HashKey(const SourceKey& source) noexcept {
    const TextureKey& key = source.key;
    const uint64_t identity = Mix64(Mix64(source.lease) ^ key.guid);
    return Mix64(identity ^ key.localId) ^ (uint64_t{key.variant} << 32 | key.hasLocalId);
}

using Pins = FlatHashMap<SourceKey, uint32_t>;

Outcome Pin(Submission& work, Pins& pins, uint32_t index) noexcept {
    DrawRecord& record = work.records[index];
    const Resources& resources = work.resources;
    const Binding source = record.texture;
    const SourceKey key{source.lease, source.key};
    if (const uint32_t* owner = pins.Find(key)) {
        record.texture = work.records[*owner].texture;
        record.image = work.records[*owner].image;
        return {};
    }
    if (pins.TryInsert(key, index) != Pins::MapStatus::Ok || !detail::Grow(work.owners) ||
        !work.owners.TryPushBack(index)) {
        return Full();
    }
    Binding retained{};
    const Status status = Synchronous(resources.retain(resources.context, source, retained));
    if (status != Status::Ok) {
        work.owners.PopBack();
        return Error(status, Reason::Resource, record.component, record.textureField);
    }
    record.texture = retained;
    if (!retained.lease || retained.version != source.version || retained.key != source.key) {
        return Error(Status::Stale, Reason::Resource, record.component, record.textureField);
    }
    const Status read = Synchronous(resources.read(resources.context, retained, record.image));
    if (read != Status::Ok || !ValidImage(record.image)) {
        return Error(read == Status::Ok ? Status::Invalid : read, Reason::Resource, record.component,
                     record.textureField);
    }
    return {};
}

Outcome Check(const Resources& resources, const DrawRecord& record, const Version& version) noexcept {
    const Status status = Synchronous(resources.check(resources.context, record.texture, version));
    return status == Status::Ok ? Outcome{} : Error(status, Reason::Resource, record.component, record.textureField);
}

DrawResult CheckResources(Submission& work, const Version& version) noexcept {
    const Resources& resources = work.resources;
    const Outcome selected = Current(resources, version);
    if (selected.status != Status::Ok) {
        return Failure(selected);
    }
    // Share reads across partitions, but authorize every record after the
    // last read. A later callback can invalidate an earlier selection.
    Pins pins(work.records.GetAllocator());
    constexpr bool phases[]{false, true};
    for (const bool verify : phases) {
        for (uint32_t v = 0; v < work.partitions.Size(); ++v) {
            const DrawPartition& part = work.partitions[v];
            for (uint32_t i = 0; i < part.count; ++i) {
                const DrawRecord& record = work.records[part.first + i];
                const Outcome result = verify ? Check(resources, record, version) : Pin(work, pins, part.first + i);
                if (result.status != Status::Ok) {
                    return Failure(result, v, record.span, record.item);
                }
            }
        }
    }
    return {Current(resources, version)};
}

Outcome InFrame(const Store& store) noexcept {
    RuntimeInfo info{};
    const Status status = QueryRuntime(store.runtime, info);
    if (status != Status::Ok) {
        return Error(status, status == Status::Stale ? Reason::StaleRuntime : Reason::WrongRuntime);
    }
    if (store.stopping || info.stopRequested) {
        return Error(Status::Cancelled, Reason::StaleRuntime);
    }
    if (info.state != RuntimeState::InFrame) {
        return Error(Status::Conflict, Reason::Busy);
    }
    return {};
}

} // namespace

DrawResult SubmitDraws(Store& store, FrameToken current, const DrawRequest& request, void* context,
                       DrawSink sink) noexcept {
    const Outcome active = InFrame(store);
    if (active.status != Status::Ok) {
        return Failure(active);
    }
    if (store.busy) {
        return Failure(Error(Status::Conflict, Reason::Busy));
    }
    if (current.runtime != store.runtime || request.frame.runtime != store.runtime ||
        request.version.runtime != store.runtime) {
        return Failure(Error(Status::Invalid, Reason::WrongRuntime));
    }
    // Both tokens originate with the caller. Equality alone cannot establish
    // that this pair belongs to the active Runtime frame.
    if (!current.frameId || request.frame != current || ValidateFrame(store.runtime, current) != Status::Ok) {
        return Failure(Error(Status::Stale, Reason::StaleRuntime));
    }
    if (!sink) {
        return Failure(Error(Status::Invalid, Reason::Field));
    }
    if (!store.resources.current) {
        return Failure(Error(Status::Unavailable, Reason::Resource));
    }

    // Keep the guard across provider callbacks, the sink and reverse release.
    // No caller-owned request storage is read after Build returns.
    detail::Guard guard(store);
    Submission work(store);
    DrawFrame frame{};
    frame.frame = current;
    memcpy(frame.buildId, request.buildId, sizeof(frame.buildId));
    frame.version = request.version;
    frame.submission = request.submission;
    const DrawResult built = Build(store, work, request);
    if (built.outcome.status != Status::Ok) {
        return built;
    }
    const DrawResult checked = CheckResources(work, frame.version);
    if (checked.outcome.status != Status::Ok) {
        return checked;
    }
    const Outcome ready = InFrame(store);
    if (ready.status != Status::Ok) {
        return Failure(ready);
    }
    if (ValidateFrame(store.runtime, current) != Status::Ok) {
        return Failure(Error(Status::Stale, Reason::StaleRuntime));
    }

    frame.views = work.partitions.Data();
    frame.viewCount = static_cast<uint32_t>(work.partitions.Size());
    frame.records = work.records.Data();
    frame.recordCount = static_cast<uint32_t>(work.records.Size());
    frame.runs = work.runs.Data();
    frame.runCount = static_cast<uint32_t>(work.runs.Size());
    const Status accepted = Synchronous(sink(context, frame));
    if (accepted != Status::Ok) {
        return Failure(Error(accepted, Reason::None));
    }
    DrawResult result{};
    result.records = frame.recordCount;
    result.runs = frame.runCount;
    return result;
}

} // namespace nova::world
