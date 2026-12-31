#include "graphics_internal.hpp"

#include "memory/capacity.hpp"

#include <assert.h>
#include <utility>

namespace nova::graphics::detail {
namespace {
// A display has one runtime and a single published mount. Batch serials are
// unique there. A zero batch and an empty component denote the image itself.
template <typename Left, typename Right> bool Before(const Left& a, const Right& b) noexcept {
    if (a.key.guid != b.key.guid) {
        return a.key.guid < b.key.guid;
    }
    if (a.key.hasLocalId != b.key.hasLocalId) {
        return a.key.hasLocalId < b.key.hasLocalId;
    }
    if (a.key.localId != b.key.localId) {
        return a.key.localId < b.key.localId;
    }
    if (a.batch.serial || b.batch.serial) {
        return a.batch.serial < b.batch.serial;
    }
    if (a.field != b.field) {
        return a.field < b.field;
    }
    const world::ComponentRef& x = a.component;
    const world::ComponentRef& y = b.component;
    const world::WorldRef& w = x.entity.world;
    const world::WorldRef& v = y.entity.world;
    if (w.store != v.store) {
        return w.store < v.store;
    }
    if (w.slot != v.slot) {
        return w.slot < v.slot;
    }
    if (w.generation != v.generation) {
        return w.generation < v.generation;
    }
    if (x.entity.slot != y.entity.slot) {
        return x.entity.slot < y.entity.slot;
    }
    if (x.entity.generation != y.entity.generation) {
        return x.entity.generation < y.entity.generation;
    }
    if (x.type != y.type) {
        return x.type < y.type;
    }
    if (x.slot != y.slot) {
        return x.slot < y.slot;
    }
    return x.generation < y.generation;
}

template <typename Identity> const FirstUse* Find(const Array<FirstUse>& uses, const Identity& key) noexcept {
    size_t low = 0;
    size_t high = uses.Size();
    while (low < high) {
        const size_t middle = low + (high - low) / 2;
        if (Before(uses[middle], key)) {
            low = middle + 1;
        } else {
            high = middle;
        }
    }
    return low < uses.Size() && !Before(key, uses[low]) ? &uses[low] : nullptr;
}

// Sort only indices. Neither the draw order nor the
// published history can change before the device accepts the submission.
template <typename Less> void Sift(const Less& less, Array<uint32_t>& order, size_t root, size_t count) noexcept {
    const uint32_t value = order[root];
    while (root < count / 2) {
        size_t child = root * 2 + 1;
        if (child + 1 < count && less(order[child], order[child + 1])) {
            ++child;
        }
        if (!less(value, order[child])) {
            break;
        }
        order[root] = order[child];
        root = child;
    }
    order[root] = value;
}

template <typename Less> void Heapify(const Less& less, Array<uint32_t>& order) noexcept {
    for (size_t i = order.Size() / 2; i; --i) {
        Sift(less, order, i - 1, order.Size());
    }
}

template <typename Less> void Sort(const Less& less, Array<uint32_t>& order) noexcept {
    Heapify(less, order);
    for (size_t end = order.Size(); end > 1; --end) {
        const uint32_t last = order[end - 1];
        order[end - 1] = order[0];
        order[0] = last;
        Sift(less, order, 0, end - 1);
    }
}

bool Reserve(Array<FirstUse>& rows, size_t needed, size_t limit) noexcept {
    size_t capacity = 0;
    return GrowCapacity(rows.Capacity(), needed, limit, capacity) && rows.Reserve(capacity);
}

bool Stage(Display& display, const FirstUse& row) noexcept {
    Array<FirstUse>& pending = display.additions;
    const size_t limit = display.limits.identities;
    if (pending.Size() >= limit) {
        return false;
    }
    return Reserve(pending, pending.Size() + 1, limit) && pending.TryPushBack(row);
}

// Retain untracked batches until the mount runs out of history slots.
// Keep only the required number of oldest candidates in a max heap.
Status PlanEvictions(Display& display, size_t count, Array<uint32_t>& evictions) noexcept {
    if (!evictions.Reserve(count)) {
        return Status::Capacity;
    }
    const auto& uses = display.uses;
    const auto older = [&uses](uint32_t a, uint32_t b) noexcept {
        const auto left = uses[a].frame.frameId;
        const auto right = uses[b].frame.frameId;
        return left != right ? left < right : uses[a].batch.serial < uses[b].batch.serial;
    };
    for (uint32_t i = 0; i < uses.Size(); ++i) {
        if (!uses[i].batch.serial || (evictions.Size() == count && !older(i, evictions[0]))) {
            continue;
        }
        rr::Selection selection{};
        const rr::Result result = rr::Selected(display.assets, uses[i].batch, selection);
        if (result.status == Status::Ok) {
            continue;
        }
        if (result.status != Status::Stale || result.fault != rr::Fault::Expired) {
            return result.status;
        }
        if (evictions.Size() < count) {
            if (!evictions.TryPushBack(i)) {
                return Status::Capacity;
            }
            if (evictions.Size() == count) {
                Heapify(older, evictions);
            }
        } else {
            evictions[0] = i;
            Sift(older, evictions, 0, count);
        }
    }
    if (evictions.Size() != count) {
        return Status::Capacity;
    }
    Sort([](uint32_t a, uint32_t b) noexcept { return a < b; }, evictions);
    return Status::Ok;
}
} // namespace

Status PrepareUses(Display& display, const Packet& packet, Array<uint32_t>& evictions) noexcept {
    evictions.Clear();
    display.additions.Clear();
    Array<uint32_t> order(display.heap.Context());
    // Only a successful submission replaces prior. A mount change clears
    // both prior and history. Geometry may change without changing ownership.
    const Packet& prior = display.prior;
    const bool sameMount = !display.uses.IsEmpty() && prior.mount.version == packet.mount.version;
    bool sorted = true;
    for (size_t i = 0; i < packet.quads.Size(); ++i) {
        const Quad& quad = packet.quads[i];
        const Quad* last = sameMount ? prior.quads.TryGet(i) : nullptr;
        if (last && last->key == quad.key && last->component == quad.component && last->field == quad.field &&
            last->batch == quad.batch) {
            continue;
        }
        // Every owner was committed together with its actual image.
        if (Find(display.uses, quad)) {
            continue;
        }
        if (order.IsEmpty()) {
            if (!order.Reserve(packet.quads.Size())) {
                return Status::Capacity;
            }
        } else if (Before(quad, packet.quads[order[order.Size() - 1]])) {
            sorted = false;
        }
        if (!order.TryPushBack(static_cast<uint32_t>(i))) {
            return Status::Capacity;
        }
    }
    if (!sorted) {
        Sort([&packet](uint32_t a, uint32_t b) noexcept { return Before(packet.quads[a], packet.quads[b]); }, order);
    }
    const Quad* previous = nullptr;
    for (const uint32_t index : order) {
        const Quad& quad = packet.quads[index];
        if (previous && !Before(*previous, quad)) {
            continue;
        }
        if (!previous || previous->key != quad.key) {
            const FirstUse image{quad.key, {}, 0, {}, packet.frame};
            if (!Find(display.uses, image) && !Stage(display, image)) {
                display.additions.Clear();
                return Status::Capacity;
            }
        }
        if (!Stage(display, {quad.key, quad.component, quad.field, quad.batch, packet.frame})) {
            display.additions.Clear();
            return Status::Capacity;
        }
        previous = &quad;
    }
    const size_t available = display.limits.identities - display.uses.Size();
    if (display.additions.Size() > available) {
        // The unseen-owner index buffer is no longer needed for sorting.
        order.Clear();
        if (order.Capacity() > evictions.Capacity()) {
            std::swap(order, evictions);
        }
        const Status status = PlanEvictions(display, display.additions.Size() - available, evictions);
        if (status != Status::Ok) {
            evictions.Clear();
            display.additions.Clear();
            return status;
        }
    }
    // The first submission can take the staged array itself. Reserve a
    // second buffer only for a merge with existing history.
    const size_t retained = display.uses.Size() - evictions.Size();
    if (retained && !Reserve(display.uses, retained + display.additions.Size(), display.limits.identities)) {
        evictions.Clear();
        display.additions.Clear();
        return Status::Capacity;
    }
    return Status::Ok;
}

void CommitUses(Display& display, Array<uint32_t>& evictions) noexcept {
    Array<FirstUse>& uses = display.uses;
    Array<FirstUse>& pending = display.additions;
    if (pending.IsEmpty()) {
        return;
    }
    if (!evictions.IsEmpty()) {
        size_t removed = 0;
        for (size_t i = evictions[0]; i < uses.Size(); ++i) {
            if (removed < evictions.Size() && evictions[removed] == i) {
                ++removed;
            } else {
                uses[i - removed] = uses[i];
            }
        }
        for (size_t i = 0; i < removed; ++i) {
            uses.PopBack();
        }
        evictions.Clear();
    }
    if (uses.IsEmpty()) {
        std::swap(uses, pending);
        return;
    }
    size_t old = uses.Size();
    size_t added = pending.Size();
    // Prepare reserved the complete merge. Fill from the back to keep
    // unread entries intact, without allocation or fallible work.
    for (const FirstUse& row : pending) {
        const bool appended = uses.TryPushBack(row);
        assert(appended);
        (void)appended;
    }
    while (added) {
        const size_t target = old + added - 1;
        if (old && Before(pending[added - 1], uses[old - 1])) {
            uses[target] = uses[--old];
        } else {
            uses[target] = pending[--added];
        }
    }
    pending.Clear();
}

namespace {
enum class Subject { Image, Component, Batch };

Status ReadFirst(const Display& display, Subject subject, const FirstUse& query, FrameToken& out) noexcept {
    RuntimeInfo info{};
    const Status status = QueryRuntime(display.runtime, info);
    if (status != Status::Ok) {
        return status;
    }
    if (display.busy) {
        return Status::Reentrant;
    }
    if (display.owner.display != &display || info.stopRequested || info.state == RuntimeState::Stopping ||
        info.state == RuntimeState::Stopped || display.stats.state == State::Stopping) {
        return Status::Stale;
    }
    const rr::Key& key = query.key;
    if (!key.guid || key.type != rr::Kind::Texture || key.variant || key.hasLocalId > 1 ||
        (!key.hasLocalId && key.localId)) {
        return Status::Invalid;
    }
    // History belongs to a submission. Do not require a still-live World or
    // batch, and never substitute a newer generation in a reused slot.
    if (subject == Subject::Component) {
        const world::ComponentRef& component = query.component;
        const world::WorldRef& world = component.entity.world;
        if (!world.runtime.id || !world.runtime.generation || !world.store || !world.generation ||
            !component.entity.generation || !component.generation || !component.type || !query.field) {
            return Status::Invalid;
        }
        if (world.runtime != display.runtime) {
            return Status::Stale;
        }
    } else if (subject == Subject::Batch) {
        const rr::Batch& batch = query.batch;
        if (!batch.runtime.id || !batch.runtime.generation || !batch.serial) {
            return Status::Invalid;
        }
        if (batch.runtime != display.runtime) {
            return Status::Stale;
        }
    }
    const FirstUse* found = Find(display.uses, query);
    if (!found) {
        return Status::Unavailable;
    }
    out = found->frame;
    return Status::Ok;
}
} // namespace
} // namespace nova::graphics::detail

namespace nova::graphics {
Status First(Display& display, resources::Key key, FrameToken& out) noexcept {
    return detail::ReadFirst(display, detail::Subject::Image, {key}, out);
}

Status First(Display& display, world::ComponentRef component, uint64_t field, resources::Key key,
             FrameToken& out) noexcept {
    return detail::ReadFirst(display, detail::Subject::Component, {key, component, field}, out);
}

Status First(Display& display, resources::Batch batch, resources::Key key, FrameToken& out) noexcept {
    return detail::ReadFirst(display, detail::Subject::Batch, {key, {}, 0, batch}, out);
}
} // namespace nova::graphics
