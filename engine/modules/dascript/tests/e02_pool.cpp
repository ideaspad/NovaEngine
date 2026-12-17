#include <components/component_pool.hpp>
#include <string.h>

bool MeasureE02(int32_t, const char*, int32_t (*)(int32_t, int32_t, bool) noexcept, bool (*)(int32_t) noexcept) noexcept;

namespace {
using namespace nova;
struct TransformRow {
    int32_t angle;
    int32_t dirty;
};
struct Segment {
    Segment(WorldKey key, AllocatorContext alloc) : entities(kMaxEntities, key), pool(entities, alloc) {}
    EntityRegistry entities;
    ComponentPool<TransformRow> pool;
    Optional<ComponentPool<TransformRow>::Query> query;
};
constexpr unsigned kSegments = (10000 + kMaxEntities - 1) / kMaxEntities;
Unique<Segment>* g_segments = nullptr;
unsigned g_size = 0;
int32_t Update(int32_t index, int32_t delta, bool batch) noexcept {
    const auto i = static_cast<unsigned>(index);
    if (i >= g_size) {
        return -1;
    }
    auto& segment = *g_segments[i / kMaxEntities];
    const unsigned offset = i % kMaxEntities;
    TransformRow* row = nullptr;
    if (batch) {
        if (!offset) {
            segment.query.Emplace(segment.pool);
        }
        row = segment.query.Value().Data().TryAccess(offset);
    } else {
        row = segment.pool.Get(segment.entities.At(offset));
    }
    if (!row) {
        return -1;
    }
    ++row->dirty;
    row->angle += delta;
    const int32_t result = row->angle;
    if (batch && offset + 1 == segment.pool.Size()) {
        segment.query.Reset();
    }
    return result;
}
bool Verify(int32_t rounds) noexcept {
    for (unsigned i = 0; i < g_size; ++i) {
        auto& segment = *g_segments[i / kMaxEntities];
        const auto* row = segment.pool.Get(segment.entities.At(i % kMaxEntities));
        if (segment.pool.Borrowed() || !row || row->angle != static_cast<int32_t>(i) + 3 * rounds || row->dirty != rounds) {
            return false;
        }
    }
    return true;
}
} // namespace

int main(int argc, char** argv) {
    if (argc != 2) {
        return 1;
    }
    HeapAllocator heap;
    Unique<Segment> segments[kSegments];
    g_size = !strcmp(argv[1], "1000") ? 1000 : 10000;
    for (unsigned i = 0; i < g_size; ++i) {
        auto& segment = segments[i / kMaxEntities];
        if (!segment) {
            segment = MakeUnique<Segment>(heap.Context(), PackWorld(1, 1 + i / kMaxEntities), heap.Context());
            if (!segment || !segment->pool.Reserve()) {
                return 1;
            }
        }
        auto owner = segment->entities.Create();
        if (!owner || !segment->pool.Add(owner.Value(), {static_cast<int32_t>(i), 0})) {
            return 1;
        }
    }
    g_segments = segments;
    const bool ok = MeasureE02(static_cast<int32_t>(g_size), "pool", Update, Verify);
    g_segments = nullptr;
    return ok ? 0 : 1;
}
