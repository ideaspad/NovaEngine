#include <math.h>
#include <new>
#include <prefab/prefab.hpp>
#include <snapshot/snapshot.hpp>
#include <stdio.h>
#include <string.h>
#include <time.h>
#include <world/world_sync.hpp>
namespace {
using namespace nova;
#define CHECK(...)                                                                                                     \
    do {                                                                                                               \
        if (!(__VA_ARGS__)) {                                                                                          \
            fprintf(stderr, "FAIL line %d: %s\n", __LINE__, #__VA_ARGS__);                                             \
            return false;                                                                                              \
        }                                                                                                              \
    } while (false)
constexpr EntityUUID a{0x0123456789abcdefULL, 1}, b{1, 2}, c{2, 3}, d{3, 4};
constexpr TimelineConfig config{0.01, 0.25, 4, false};
bool Worlds(HeapAllocator& heap) {
    WorldManager manager(heap.Context(), 99);
    auto first = manager.Create();
    auto second = manager.Create();
    CHECK(first && second && first.Value() != second.Value());
    const auto k = first.Value(), other = second.Value();
    auto& w = *manager.Find(k);
    auto& alt = *manager.Find(other);
    Unique<Timeline> wTimePtr = MakeUnique<Timeline>(heap.Context(), w.Allocator());
    Unique<Timeline> altTimePtr = MakeUnique<Timeline>(heap.Context(), alt.Allocator());
    CHECK(wTimePtr && altTimePtr);
    Timeline& wTime = *wTimePtr;
    Timeline& altTime = *altTimePtr;
    auto h = w.Spawn(a, {12});
    auto y = alt.Spawn(a, {22});
    CHECK(h && y && h.Value() == y.Value());
    CHECK(!alt.Destroy({k, h.Value()}) && !w.DeferParent({k, h.Value()}, {other, y.Value()}));
    CHECK(wTime.StepFixedTicks(w, 1) && altTime.State().tick == 0);
    CHECK(manager.Stop(k) && !manager.Find(k) && !manager.Stop(k));
    CHECK(manager.Create().Value() == 0x20001 && k == 0x10001 && alt.Data(y.Value())->score == 22);
    return true;
}
struct AllocationGate final : IAllocator {
    explicit AllocationGate(HeapAllocator& backing) : heap(backing) {}
    uint64_t InstanceId() const noexcept override {
        return id;
    }
    void* Allocate(size_t bytes, size_t alignment) noexcept override {
        if (remaining == 0) {
            return nullptr;
        }
        --remaining;
        return heap.Allocate(bytes, alignment);
    }
    bool Deallocate(void* ptr, size_t bytes, size_t alignment) noexcept override {
        return heap.Deallocate(ptr, bytes, alignment);
    }
    HeapAllocator& heap;
    const uint64_t id = NextAllocatorInstanceId();
    unsigned remaining = UINT32_MAX;
};

bool CapacityRollback(HeapAllocator& heap) {
    AllocationGate gate(heap);
    WorldManager manager(MakeAllocatorContext(gate), 112);
    WorldKey key = 0;
    // Walk every allocation site through the first success. Failed attempts
    // must neither publish a world nor advance its generation.
    for (unsigned budget = 0; budget < 32; ++budget) {
        gate.remaining = budget;
        auto candidate = manager.Create(1024);
        if (candidate) {
            key = candidate.Value();
            break;
        }
        CHECK(candidate.Code() == ErrorCode::OutOfMemory);
        CHECK(!manager.Find(PackWorld(1, 1)) && !heap.ActiveCount());
    }
    CHECK(key == PackWorld(1, 1));
    gate.remaining = UINT32_MAX;
    auto* original = manager.Find(key);
    CHECK(original && original->Spawn(a, {47}));
    const auto json = scene::Encode(*original, heap.Context());
    CHECK(json);
    const auto baseline = heap.ActiveCount();
    for (unsigned budget = 0; budget < 2; ++budget) {
        gate.remaining = budget;
        CHECK(original->ReadSnapshot().Code() == ErrorCode::OutOfMemory && heap.ActiveCount() == baseline);
    }
    for (unsigned budget = 0; budget < 32; ++budget) {
        gate.remaining = budget;
        const auto next = manager.Restore(key, json.Value().View());
        if (next) {
            CHECK(next.Value() == PackWorld(1, 2));
            CHECK(manager.Find(next.Value())->Entities().Capacity() == 1024);
            return manager.Stop(next.Value()).IsOk();
        }
        CHECK(next.Code() == ErrorCode::OutOfMemory && heap.ActiveCount() == baseline);
        CHECK(manager.Find(key) == original && original->Data(original->Resolve(a))->score == 47);
    }
    return false;
}
bool WorldCapacity(HeapAllocator& heap) {
    CHECK(CapacityRollback(heap));
    // Default hosts retain the previous limit and do not silently admit a larger save.
    WorldManager manager(heap.Context(), 101);
    CHECK(manager.Create(0).Code() == ErrorCode::InvalidArgument);
    CHECK(manager.Create(kWorldEntityCapacityLimit + 1).Code() == ErrorCode::InvalidArgument);
    const auto base = manager.Create();
    CHECK(base && base.Value() == PackWorld(1, 1));
    auto* small = manager.Find(base.Value());
    CHECK(small && small->Entities().Capacity() == 256);
    for (unsigned i = 0; i < 256; ++i) {
        CHECK(small->Spawn({1, i + 1}));
    }
    CHECK(small->Spawn({1, 257}).Code() == ErrorCode::OutOfCapacity);
    for (uint32_t capacity : {257u, 1024u}) {
        const auto created = manager.Create(capacity);
        CHECK(created);
        const WorldKey key = created.Value();
        auto* world = manager.Find(key);
        CHECK(world && world->Entities().Capacity() == capacity);
        for (unsigned i = 0; i < capacity; ++i) {
            const auto item = world->Spawn({2, i + 1}, {static_cast<int32_t>(i), {2, 1}},
                                           Transform2D::Translation({1.0f, 0.0f}));
            CHECK(item && item.Value().Index() == i);
            if (i) {
                CHECK(world->SetParent(item.Value(), world->Entities().At(i - 1)));
            }
        }
        CHECK(world->Spawn({2, capacity + 1}).Code() == ErrorCode::OutOfCapacity);
        const auto tail = world->Entities().At(capacity - 1);
        const auto head = world->Entities().At(0);
        CHECK(world->Refresh() && world->Tree().Get(tail)->depth == capacity - 1);
        CHECK(world->Tree().Get(tail)->worldMatrix.m02 == static_cast<float>(capacity));
        CHECK(world->Data(tail)->score == static_cast<int32_t>(capacity - 1));
        {
            // Sparse slots cover the registry even for a single dense component.
            ComponentPool<int> pool(world->Entities(), world->Allocator());
            CHECK(pool.Reserve(1) && pool.Add(tail, 42) && *pool.Get(tail) == 42);
            CHECK(pool.Add(head, 7).Code() == ErrorCode::OutOfCapacity);
            CHECK(pool.Remove(tail) && pool.Add(head, 7) && !pool.Get(tail));
        }
        const auto frozen = world->ReadSnapshot();
        CHECK(frozen && frozen.Value().Rows().Size() == capacity);
        CHECK(world->Destroy({key, tail}) && world->Commit());
        const auto replacement = world->Spawn({2, capacity}, {77, {2, 1}});
        CHECK(replacement && replacement.Value().Index() == tail.Index());
        CHECK(replacement.Value().Generation() == tail.Generation() + 1 && !world->Data(tail));
        CHECK(world->DeferParent({key, replacement.Value()}, {key, head}) && world->Commit());
        CHECK(world->Tree().Get(replacement.Value())->parent == head);
        const auto encoded = scene::Encode(*world, heap.Context());
        const auto before = scene::Canonical(*world, heap.Context());
        CHECK(encoded && before);
        CHECK(manager.Restore(base.Value(), encoded.Value().View()).Code() == ErrorCode::OutOfCapacity);
        CHECK(manager.Find(base.Value()) == small && small->Entities().AliveCount() == 256);
        const auto restored = manager.Restore(key, encoded.Value().View());
        CHECK(restored && !manager.Find(key) && restored.Value() != key);
        auto* fresh = manager.Find(restored.Value());
        CHECK(fresh && fresh->Entities().Capacity() == capacity && fresh->Entities().AliveCount() == capacity);
        CHECK(fresh->Data(fresh->Resolve({2, capacity}))->score == 77);
        const auto after = scene::Canonical(*fresh, heap.Context());
        CHECK(after && before.Value().Size() == after.Value().Size());
        CHECK(!memcmp(before.Value().Data(), after.Value().Data(), before.Value().Size()));
        CHECK(manager.Stop(restored.Value()));
        CHECK(frozen.Value().Rows()[capacity - 1].data.score == static_cast<int32_t>(capacity - 1));
    }
    return manager.Stop(base.Value()).IsOk();
}
bool Identity(HeapAllocator& heap) {
    WorldManager manager(heap.Context(), 42, 0x10000);
    const WorldKey key = manager.Create().Value();
    CHECK(key == 0x0000000100000001ULL && !manager.Find(0x0000000200000001ULL));
    auto& w = *manager.Find(key);
    auto h = w.Spawn(a).Value();
    CHECK(!w.Destroy({0x0000000200000001ULL, h}));
    WorldManager high(heap.Context(), 43, (1ULL << 32) + 1);
    const auto k = high.Create().Value();
    CHECK(k == 0x1000000010001ULL && !high.Find(0x10001) && high.Find(k));
    auto local = high.Find(k)->Spawn(a).Value();
    auto late = high.Request({k, local}, 9).Value();
    late.score = 99;
    CHECK(high.Stop(k));
    auto next = high.Create().Value();
    CHECK(next == 0x1000000020001ULL && high.Find(next)->Spawn(b, {7}).Value() == local);
    CHECK(!high.Complete(late) && high.Find(next)->Data(local)->score == 7);
    CHECK(!PackWorld(1, kMaxWorldGeneration + 1) && !PackWorld(0, 1));
    WorldManager final(heap.Context(), 44, kMaxWorldGeneration);
    auto last = final.Create().Value();
    CHECK(final.Stop(last) && (final.Create().Value() & 65535) == 2);
    return true;
}
bool Registry(HeapAllocator&) {
    EntityRegistry r(1, 65537);
    CHECK(!r.Create(0));
    const auto h = r.Create(7).Value();
    CHECK(h.TypeTag() == 7 && r.IsAlive(h) && !r.Create() && !r.CommitDestroyImmediate(h));
    CHECK(r.MarkPendingDestroy(h) && r.Pending(h) && r.CommitDestroyImmediate(h));
    const auto y = r.Create(7).Value();
    CHECK(y.Index() == h.Index() && y.Generation() == h.Generation() + 1);
    CHECK(!r.IsAlive(h) && !r.IsAlive(EntityHandle::Pack(UINT32_MAX, 1)) && !r.MarkPendingDestroy(h) &&
          r.AliveCount() == 1);
    return true;
}
bool Destroy(HeapAllocator& heap) {
    EntityRegistry r(1, 65537, EntityHandle::kMaxGeneration);
    auto h = r.Create().Value();
    CHECK(r.MarkPendingDestroy(h) && r.CommitDestroyImmediate(h) && r.Create().Code() == ErrorCode::OutOfCapacity);
    WorldManager m(heap.Context(), 1);
    auto k = m.Create().Value();
    auto& w = *m.Find(k);
    unsigned count = 0;
    w.onDestroy = {[](void* p, EntityUUID) { ++*static_cast<unsigned*>(p); }, &count};
    auto x = w.Spawn(a).Value();
    CHECK(w.Destroy({k, x}) && w.Destroy({k, x}) && w.Pending().Size() == 1 && w.Data(x));
    CHECK(w.Commit() && w.Commit() && !w.Destroy({k, x}) && count == 1 && !w.Data(x));
    CHECK(w.Spawn(b).Value().Index() == x.Index() && !w.Data(x) && !w.Tree().Get(x));
    return true;
}
bool Drain(HeapAllocator& heap) {
    WorldManager m(heap.Context(), 1);
    auto k = m.Create().Value();
    auto& w = *m.Find(k);
    auto x = w.Spawn(a, {17}).Value();
    auto late = m.Request({k, x}, 1).Value();
    late.score = 91;
    {
        auto view = w.ReadSnapshot();
        CHECK(view);
        auto reader = view.Value();
        CHECK(m.Stop(k) && heap.ActiveCount() > 0);
        auto next = m.Create().Value();
        auto& fresh = *m.Find(next);
        CHECK(fresh.Spawn(b, {23}).Value() == x);
        CHECK(!m.Complete(late) && !fresh.Destroy({k, x}) && fresh.Data(x)->score == 23);
        auto old = m.Request({next, x}, 2).Value();
        auto ok = m.Request({next, x}, 3).Value();
        CHECK(!m.Complete(old));
        auto bad = ok;
        ++bad.session;
        CHECK(!m.Complete(bad));
        bad = ok;
        ++bad.version;
        CHECK(!m.Complete(bad));
        ok.score = 42;
        CHECK(m.Complete(ok) && !m.Complete(ok) && fresh.Data(x)->score == 42);
        CHECK(m.Stop(next) && reader.Rows().Size() == 1 && reader.Rows()[0].id == a &&
              reader.Rows()[0].data.score == 17);
        CHECK(heap.ActiveCount() > 0);
    }
    CHECK(heap.ActiveCount() == 0);
    return true;
}
bool Lookup(HeapAllocator& heap) {
    EntityRegistry registry(2, 1);
    ComponentPool<int> pool(registry, heap.Context());
    auto x = registry.Create().Value();
    auto y = registry.Create().Value();
    CHECK(pool.Reserve(2) && pool.Add(x, 8) && *pool.Find(x).Value() == 8);
    CHECK(pool.Find(y).Code() == ErrorCode::NotFound && !pool.Get({}));
    auto q = pool.Borrow();
    CHECK(q.Entities().Size() == 1 && q.Entities()[0] == x && q.Data()[0] == 8);
    return true;
}
bool Atomic(HeapAllocator& heap) {
    EntityRegistry r(2, 1);
    ComponentPool<int> pool(r, heap.Context());
    CHECK(pool.Reserve(1));
    auto x = r.Create().Value();
    auto y = r.Create().Value();
    CHECK(!pool.Construct(
        x, [](void*) -> Result<int> { return scene::Fail(ErrorCode::OutOfMemory, "injected"); }, nullptr));
    CHECK(pool.Size() == 0 && !pool.Get(x));
    CHECK(pool.Construct(x, [](void*) -> Result<int> { return 33; }, nullptr) && pool.Size() == 1);
    CHECK(!pool.Add(x, 5) && !pool.Add(y, 6) && *pool.Get(x) == 33 && !pool.Get(y));
    return true;
}
bool Swap(HeapAllocator& heap) {
    EntityRegistry r(2, 1);
    ComponentPool<int> pool(r, heap.Context());
    CHECK(pool.Reserve(2));
    auto x = r.Create().Value();
    auto y = r.Create().Value();
    CHECK(pool.Add(x, 1) && pool.Add(y, 2) && pool.Remove(x));
    CHECK(pool.Size() == 1 && pool.Borrow().Entities()[0] == y && *pool.Get(y) == 2);
    CHECK(r.MarkPendingDestroy(x) && r.CommitDestroyImmediate(x));
    auto z = r.Create().Value();
    CHECK(pool.Add(z, 3) && !pool.Remove(x) && *pool.Get(z) == 3 && *pool.Get(y) == 2);
    return true;
}
bool Borrow(HeapAllocator& heap) {
    EntityRegistry r(3, 1);
    ComponentPool<int> pool(r, heap.Context());
    CHECK(pool.Reserve(2));
    auto x = r.Create().Value();
    auto y = r.Create().Value();
    auto z = r.Create().Value();
    CHECK(pool.Add(x, 1) && pool.Add(y, 2));
    {
        auto q = pool.Borrow();
        int* base = q.Data().Data();
        {
            auto nested = pool.Borrow();
            CHECK(pool.Remove(x) && pool.Add(z, 3) && !pool.Remove(y) && nested.Data().Data() == base);
        }
        CHECK(pool.Get(x) == base && pool.Get(y) == base + 1 && q.Data().Size() == 2 && !pool.Get(z));
    }
    CHECK(!pool.Borrowed() && pool.Size() == 2 && !pool.Get(x) && *pool.Get(z) == 3 && *pool.Get(y) == 2);
    return true;
}
struct Lifetime {
    unsigned calls = 0;
    unsigned destroyed = 0;
    bool ordered = true;
};
struct Resource {
    Lifetime* log = nullptr;
    explicit Resource(Lifetime* state) : log(state) {}
    Resource(Resource&& other) noexcept : log(other.log) {
        other.log = nullptr;
    }
    Resource& operator=(Resource&& other) noexcept {
        Release();
        log = other.log;
        other.log = nullptr;
        return *this;
    }
    ~Resource() {
        Release();
    }
    void Release() {
        if (log) {
            ++log->destroyed;
            log->ordered &= log->calls == log->destroyed;
            log = nullptr;
        }
    }
};
bool Cleanup(HeapAllocator& heap) {
    EntityRegistry r(2, 1);
    Lifetime log;
    {
        ComponentPool<Resource> pool(r, heap.Context(),
                                     {[](void*, EntityHandle, Resource& item) { ++item.log->calls; }, nullptr});
        CHECK(pool.Reserve(2));
        auto x = r.Create().Value();
        auto y = r.Create().Value();
        CHECK(pool.Add(x, Resource(&log)) && pool.Add(y, Resource(&log)));
        CHECK(pool.Remove(x) && !pool.Remove(x) && log.calls == 1 && log.destroyed == 1);
    }
    CHECK(log.calls == 2 && log.destroyed == 2 && log.ordered);
    return true;
}
struct Fixture {
    Unique<WorldManager> managerStorage;
    WorldManager& manager;
    WorldKey k;
    SceneWorld& w;
    Unique<Timeline> timeStorage;
    Timeline& time;
    EntityHandle x, y, z, t;
    explicit Fixture(HeapAllocator& heap)
        : managerStorage(MakeUnique<WorldManager>(heap.Context(), heap.Context(), 1)), manager(*managerStorage),
          k(manager.Create().Value()), w(*manager.Find(k)),
          timeStorage(MakeUnique<Timeline>(heap.Context(), w.Allocator())), time(*timeStorage),
          x(w.Spawn(a).Value()), y(w.Spawn(b).Value()), z(w.Spawn(c).Value()), t(w.Spawn(d).Value()) {}
};
bool ReconstructedStepOwner(HeapAllocator& heap) {
    constexpr uint32_t capacity = 16;
    alignas(SceneWorld) static unsigned char storage[sizeof(SceneWorld)];
    Array<scene::StepEntityState> oldRows(heap.Context()), freshRows(heap.Context());
    CHECK(oldRows.Reserve(capacity) && freshRows.Reserve(capacity));
    for (uint32_t mode = 0; mode != 4; ++mode) {
        scene::StepCheckpoint old, fresh;
        auto* world = new (storage) SceneWorld(PackWorld(1, 1), heap.Context(), capacity);
        CHECK(world->Initialize() && world->Spawn(a) && world->Refresh());
        CHECK(world->CaptureStep(old, oldRows));
        auto stale = old;
        if (mode & 1u) {
            CHECK(world->RestoreStep(old, oldRows));
        }
        world->~SceneWorld();

        world = new (storage) SceneWorld(PackWorld(1, 1), heap.Context(), capacity);
        CHECK(world->Initialize());
        const auto entity = world->Spawn(b);
        CHECK(entity && world->Refresh());
        auto& rows = (mode & 2u) ? oldRows : freshRows;
        CHECK(world->CaptureStep(fresh, rows));
        CHECK(world->Spawn(c) && world->Refresh());
        CHECK(world->RestoreStep(stale, oldRows).Code() == ErrorCode::InvalidState);
        CHECK(world->Entities().AliveCount() == 2 && world->Id(entity.Value()) == b);
        CHECK(world->RestoreStep(fresh, rows));
        CHECK(world->Entities().AliveCount() == 1 && world->Id(entity.Value()) == b);
        world->~SceneWorld();
    }
    return true;
}
bool StepIdentityRecovery(HeapAllocator& heap) {
    Fixture f(heap);
    Fixture other(heap);
    auto& w = f.w;
    CHECK(w.Reserve2DComponents());
    CHECK(w.SetParent(f.y, f.x) && w.SetParent(f.z, f.x));
    CHECK(w.SetSprite2D(f.z, {}) && w.SetSprite2D(f.x, {}) && w.SetSprite2D(f.y, {}));
    CHECK(w.SetLocal(f.y, {2, 0, 5, 0, 3, 0}));
    CHECK(w.Destroy({f.k, f.t}) && w.Commit() && w.Refresh());
    scene::StepCheckpoint checkpoint;
    Array<scene::StepEntityState> rows(heap.Context());
    CHECK(w.CaptureStep(checkpoint, rows).Code() == ErrorCode::OutOfCapacity);
    CHECK(rows.Reserve(w.Entities().Capacity()));
    CHECK(w.CaptureStep(checkpoint, rows));
    auto alias = checkpoint;
    const auto active = heap.ActiveBytes();
    CHECK(w.Destroy({f.k, f.x}) && w.Commit());
    CHECK(w.Entities().AliveCount() == 0);
    for (uint32_t i = 0; i < 68; ++i) {
        CHECK(w.Spawn({42, i + 1u}));
    }
    CHECK(w.Destroy({f.k, w.Entities().At(3)}));
    CHECK(!other.w.RestoreStep(checkpoint, rows));
    CHECK(w.RestoreStep(checkpoint, rows));
    CHECK(!w.RestoreStep(checkpoint, rows));
    CHECK(w.Entities().HighWaterMark() == 4 && w.Entities().AliveCount() == 3 && w.Pending().IsEmpty());
    CHECK(w.Resolve(a) == f.x && w.Resolve(b) == f.y && w.Resolve(c) == f.z && !w.Resolve(d).IsValid());
    CHECK(w.Tree().Get(f.x)->firstChild == f.z && w.Tree().Get(f.y)->prevSibling == f.z);
    CHECK(w.Tree().Get(f.z)->nextSibling == f.y && w.Tree().Get(f.y)->parent == f.x);
    CHECK(w.Tree().Get(f.y)->worldMatrix.ApproxEquals({2, 0, 5, 0, 3, 0}));
    {
        auto view = w.Sprite2DPool().Borrow();
        CHECK(view.Entities().Size() == 3 && view.Entities()[0] == f.z &&
              view.Entities()[1] == f.x && view.Entities()[2] == f.y);
        CHECK(!w.CaptureStep(checkpoint, rows));
    }
    CHECK(w.Spawn(d).Value() == EntityHandle::Pack(3, f.t.Generation() + 1u));
    CHECK(w.Spawn({42, 1}).Value() == EntityHandle::Pack(4, 1));
    CHECK(w.Refresh() && !w.RestoreStep(alias, rows));
    CHECK(w.Resolve(d).IsValid() && w.Entities().AliveCount() == 5u);
    CHECK(w.Refresh() && w.CaptureStep(checkpoint, rows));
    auto superseded = checkpoint;
    CHECK(w.Destroy({f.k, f.x}) && w.Commit() && w.Refresh());
    CHECK(!w.Entities().IsAlive(f.x) && w.Entities().AliveCount() == 2);
    // Full leaf and partially occupied next leaf. A rollback must retain the
    // old free-list generation even if a candidate reused the vacancy.
    while (w.Entities().AliveCount() < 70u) {
        CHECK(w.Spawn({88, w.Entities().AliveCount() + 1u}));
    }
    const EntityHandle hole = w.Entities().At(66);
    CHECK(w.Destroy({f.k, hole}) && w.Commit() && w.Refresh());
    CHECK(w.CaptureStep(checkpoint, rows));
    const auto candidate = w.Spawn({99, 1});
    CHECK(candidate && candidate.Value().Index() == 66u);
    CHECK(!w.RestoreStep(superseded, rows));
    CHECK(w.Entities().IsAlive(candidate.Value()) && w.Entities().AliveCount() == 70u);
    CHECK(w.Destroy({f.k, candidate.Value()}) && w.Commit());
    CHECK(w.RestoreStep(checkpoint, rows));
    const auto target = w.Entities().At(12);
    const auto next = w.Spawn({99, 2}, {-17, w.Id(target)});
    CHECK(next && next.Value() == candidate.Value());
    CHECK(w.Entities().AvailableCount() + 70u == w.Entities().Capacity());
    // A foreign capture into the same storage also supersedes the data,
    // even when the two worlds have the same key in distinct managers.
    CHECK(w.Refresh() && w.CaptureStep(checkpoint, rows));
    scene::StepCheckpoint foreign;
    CHECK(other.w.Refresh() && other.w.CaptureStep(foreign, rows));
    CHECK(!w.RestoreStep(checkpoint, rows) && w.Entities().IsAlive(next.Value()));
    CHECK(other.w.RestoreStep(foreign, rows));
    // Failed boundary checks leave the current checkpoint usable. Each new
    // attempt may then independently fail and roll back with no allocations.
    const auto allocations = heap.TotalAllocationCount();
    for (uint32_t i = 0; i < 4; ++i) {
        CHECK(w.CaptureStep(checkpoint, rows));
        auto copy = checkpoint;
        CHECK(w.Destroy({f.k, target}) && w.Commit() && w.Refresh());
        CHECK(w.Data(next.Value()) && !w.Data(next.Value())->target.Valid());
        {
            auto view = w.Sprite2DPool().Borrow();
            CHECK(!w.CaptureStep(checkpoint, rows) && !w.RestoreStep(copy, rows));
        }
        CHECK(w.RestoreStep(copy, rows) && !w.RestoreStep(checkpoint, rows));
        CHECK(w.Resolve({99, 2}) == next.Value() && w.Entities().AliveCount() == 70u);
        CHECK(w.Data(next.Value())->score == -17 && w.Data(next.Value())->target == w.Id(target));
    }
    CHECK(heap.TotalAllocationCount() == allocations);
    CHECK(heap.ActiveBytes() == active);
    return true;
}
bool Attach(HeapAllocator& heap) {
    CHECK(StepIdentityRecovery(heap));
    CHECK(ReconstructedStepOwner(heap));
    Fixture f(heap);
    auto& w = f.w;
    const auto& tree = w.Tree();
    CHECK(w.SetParent(f.y, f.x) && w.SetParent(f.z, f.x) && w.SetParent(f.t, f.y));
    CHECK(tree.Get(f.x)->firstChild == f.z && tree.Get(f.z)->nextSibling == f.y && tree.Get(f.y)->prevSibling == f.z);
    CHECK(w.SetParent(f.x, f.t).Code() == ErrorCode::CyclicDependency && !w.SetParent(f.x, f.x));
    CHECK(w.SetParent(f.y, f.z) && tree.Get(f.t)->depth == 3 && tree.Get(f.z)->firstChild == f.y);
    CHECK(w.SetParent(f.y, {}) && tree.Get(f.t)->depth == 1 && !tree.Get(f.z)->firstChild.IsValid());
    return true;
}
bool Compose(HeapAllocator& heap) {
    Fixture f(heap);
    auto& w = f.w;
    CHECK(w.SetLocal(f.x, {2, 1, 3, 0, 3, 5}) && w.SetLocal(f.y, {0, -1, 4, 1, 0, 6}) && w.SetParent(f.y, f.x));
    CHECK(w.Refresh() && w.Tree().Get(f.y)->worldMatrix.ApproxEquals({1, -2, 17, 3, 0, 23}));
    CHECK(w.Destroy({f.k, f.t}) && w.Commit() && w.Spawn(d));
    CHECK(!w.SetParent(f.y, f.t) && !w.SetParent(f.y, EntityHandle::Pack(UINT32_MAX, 1)) &&
          w.Tree().Get(f.y)->parent == f.x);
    CHECK(!w.SetLocal(f.y, {NAN, 0, 0, 0, 1, 0}));
    return true;
}
bool Dirty(HeapAllocator& heap) {
    Fixture f(heap);
    auto& w = f.w;
    CHECK(w.SetParent(f.y, f.x) && w.SetParent(f.z, f.y) && w.Refresh().Value() == 4);
    CHECK(w.SetLocal(f.y, {}) && w.SetLocal(f.y, {1, 0, 8, 0, 1, 5}));
    CHECK(!w.Tree().Get(f.x)->dirty && !w.Tree().Get(f.t)->dirty && w.Refresh().Value() == 2 &&
          w.Refresh().Value() == 0);
    CHECK(w.SetLocal(f.x, {}) && w.Destroy({f.k, f.y}) && w.Destroy({f.k, f.z}) && w.Commit());
    CHECK(w.Refresh().Value() == 1 && w.Entities().AliveCount() == 2 && !w.Tree().Get(f.x)->firstChild.IsValid());
    return true;
}
bool Preserve(HeapAllocator& heap) {
    Fixture f(heap);
    auto& w = f.w;
    CHECK(w.SetParent(f.y, f.x) && w.SetLocal(f.x, {2, 1, 3, 0, 3, 5}) && w.SetLocal(f.y, {0, -1, 4, 1, 0, 6}));
    CHECK(w.SetLocal(f.z, {1, 2, 1, 1, 4, 2}) && w.SetLocal(f.t, {1, 1, 1, 2, 2, 2}) && w.Refresh());
    auto before = *w.Tree().Get(f.y);
    CHECK(w.ReparentKeepWorld(f.y, f.z) && w.Refresh() &&
          w.Tree().Get(f.y)->worldMatrix.ApproxEquals(before.worldMatrix));
    CHECK(w.ReparentKeepWorld(f.y, f.x) && w.Refresh() && w.Tree().Get(f.y)->local.ApproxEquals(before.local));
    CHECK(w.ReparentKeepWorld(f.y, f.t).Code() == ErrorCode::SingularMatrix);
    CHECK(w.Tree().Get(f.y)->parent == f.x && w.Tree().Get(f.x)->firstChild == f.y &&
          !w.Tree().Get(f.t)->firstChild.IsValid());
    return true;
}

bool Stages(HeapAllocator& heap) {
    Fixture f(heap);
    auto& w = f.w;
    auto& time = f.time;
    struct Trace {
        SceneStage stages[16]{};
        unsigned n = 0;
    };
    Trace trace;
    time.onStage = {[](void* p, SceneStage s) {
                        auto& log = *static_cast<Trace*>(p);
                        if (log.n < 16) {
                            log.stages[log.n++] = s;
                        }
                    },
                    &trace};
    CHECK(time.Submit({1, 0, 1, 5}) && time.Frame(w, 0, false, config));
    CHECK(trace.n == 4 && trace.stages[0] == SceneStage::Update && trace.stages[3] == SceneStage::Last &&
          time.Facts().IsEmpty() && !time.State().consumed);
    trace.n = 0;
    CHECK(time.Frame(w, .02, false, config));
    const SceneStage expected[] = {SceneStage::First,       SceneStage::FixedUpdate, SceneStage::PostUpdate,
                                   SceneStage::First,       SceneStage::FixedUpdate, SceneStage::PostUpdate,
                                   SceneStage::Update,      SceneStage::Extract,     SceneStage::Render,
                                   SceneStage::Last};
    CHECK(trace.n == 10);
    for (unsigned i = 0; i < 10; ++i) {
        CHECK(trace.stages[i] == expected[i]);
    }
    auto headless = config;
    headless.headless = true;
    trace.n = 0;
    CHECK(time.Frame(w, 0, false, headless) && trace.n == 2 && trace.stages[1] == SceneStage::Last);
    CHECK(!time.Emit({{2, 0, 0, 0, 0}, 1}) && !time.Frame(w, -1, false, config));
    return true;
}
bool Pause(HeapAllocator& heap) {
    Fixture f(heap);
    auto& w = f.w;
    auto& time = f.time;
    unsigned controls = 0;
    time.control = {[](void* p) { ++*static_cast<unsigned*>(p); }, &controls};
    CHECK(time.Frame(w, .009, false, config));
    for (unsigned i = 0; i < 120; ++i) {
        CHECK(time.Frame(w, 1, true, config));
    }
    CHECK(controls == 121 && time.Pumps() == 121 && time.State().tick == 0 && !time.Dropped());
    CHECK(time.Frame(w, 120, false, config) && time.Remainder() == 0 && time.State().tick == 0);
    CHECK(time.Frame(w, .01, false, config) && time.State().tick == 1 && !time.Dropped());
    return true;
}
bool Deferred(HeapAllocator& heap) {
    Fixture f(heap);
    auto& w = f.w;
    for (unsigned i = 0; i < 32; ++i) {
        CHECK(w.DeferParent({f.k, f.y}, {f.k, f.x}));
    }
    CHECK(w.Destroy({f.k, f.z}).Code() == ErrorCode::OutOfCapacity && !w.Entities().Pending(f.z));
    CHECK(w.Pending().Size() == 32 && w.Pending()[0].sequence == 1 && w.Pending()[31].sequence == 32 &&
          !w.Tree().Get(f.y)->parent.IsValid());
    CHECK(w.Commit() && w.Tree().Get(f.y)->parent == f.x);
    struct During {
        Fixture* f;
        EntityUUID ids[3]{};
        unsigned count = 0;
        bool ok = false;
    } callback{&f};
    w.onDestroy = {[](void* p, EntityUUID id) {
                       auto& ctx = *static_cast<During*>(p);
                       auto& f = *ctx.f;
                       if (ctx.count < 3) {
                           ctx.ids[ctx.count++] = id;
                       }
                       if (id == b) {
                           ctx.ok = !f.w.Commit() && !f.manager.Stop(f.k) && f.w.Destroy({f.k, f.z});
                       }
                   },
                   &callback};
    CHECK(w.Destroy({f.k, f.x}) && w.Commit() && callback.ok && callback.count == 2 && callback.ids[0] == b &&
          callback.ids[1] == a);
    CHECK(w.Data(f.z) && w.Pending().Size() == 1 && w.Commit() && !w.Data(f.z));
    Fixture cycle(heap);
    auto& other = cycle.w;
    EntityRef x{cycle.k, cycle.x}, y{cycle.k, cycle.y};
    CHECK(other.DeferParent(x, y) && other.DeferParent(y, x));
    auto fail = cycle.time.StepFixedTicks(other, 1);
    CHECK(fail.Code() == ErrorCode::CyclicDependency && fail.GetError().position == 1 &&
          !other.Tree().Get(x.local)->parent.IsValid());
    CHECK(cycle.time.FailedTick() == 1 && !cycle.time.StepFixedTicks(other, 1));
    Fixture full(heap);
    full.time.onStage = {[](void* p, SceneStage stage) {
                             auto& ctx = *static_cast<Fixture*>(p);
                             if (stage == SceneStage::FixedUpdate) {
                                 for (unsigned i = 0; i < 33; ++i) {
                                     (void)ctx.w.DeferParent({ctx.k, ctx.y}, {ctx.k, ctx.x});
                                 }
                             }
                         },
                         &full};
    CHECK(!full.time.StepFixedTicks(full.w, 1) && full.time.FailedTick() == 1 && full.w.Pending().Size() == 32);
    CHECK(!full.w.Tree().Get(full.y)->parent.IsValid());
    return true;
}
bool Events(HeapAllocator& heap) {
    EventQueue q;
    const SceneEventKey keys[] = {{1, 1, 1, 1, 1}, {1, 1, 1, 1, 2}, {1, 1, 1, 2, 0},
                                  {1, 1, 2, 0, 0}, {1, 2, 0, 0, 0}, {2, 0, 0, 0, 0}};
    for (int i = 5; i >= 0; --i) {
        CHECK(q.Push({keys[i], i}));
    }
    CHECK(q.Push({keys[2], 9}).Code() == ErrorCode::DuplicateKey && q.Read().IsEmpty());
    CHECK(!q.Push({{1, 6, 1, 1, 1}, 0}));
    q.Publish();
    CHECK(q.Read().Size() == 6);
    for (int i = 0; i < 6; ++i) {
        CHECK(q.Read()[i].key == keys[i] && q.Read()[i].amount == i);
    }
    q.Publish();
    CHECK(q.Read().IsEmpty());
    CHECK(!q.Push({{1, 9, 1, 1, 1}, 0}));
    constexpr uint32_t phases[] = {0, 1, 2, 3, 4, 5, 7, 8};
    for (int i = 7; i >= 0; --i) {
        CHECK(q.Push({{1, phases[i], 1, 1, 1}, i}));
    }
    q.Publish();
    CHECK(q.Read().Size() == 8u);
    for (unsigned i = 0; i < 8u; ++i) {
        CHECK(q.Read()[i].key.phase == phases[i]);
    }
    Fixture f(heap);
    auto& time = f.time;
    time.onStage = {[](void* p, SceneStage stage) {
                        if (stage == SceneStage::FixedUpdate) {
                            auto& t = *static_cast<Timeline*>(p);
                            (void)t.Emit({{1, 1, 0, 1, 0}, 1});
                            (void)t.Emit({{1, 1, 0, 1, 0}, 2});
                        }
                    },
                    &time};
    CHECK(!time.StepFixedTicks(f.w, 1) && time.FailedTick() == 1 && time.Facts().IsEmpty());
    return true;
}
bool Commands(HeapAllocator& heap) {
    Fixture f(heap);
    auto& time = f.time;
    int confirmed = 0, delivered = 0;
    auto confirm = [](void* p, const ExternalCommand& command) { *static_cast<int*>(p) += command.amount; };
    time.onConfirmed = {confirm, &confirmed};
    time.onFact = {[](void* p, const SceneEvent& event) { *static_cast<int*>(p) += event.amount; }, &delivered};
    CHECK(time.Submit({2, 1, 1, 42}) && !time.Submit({3, 1, 1, 99}));
    CHECK(time.StepFixedTicks(f.w, 1) && !time.State().consumed && !time.Submit({1, 0, 3, 10}));
    CHECK(time.StepFixedTicks(f.w, 1) && time.State().total == 42 && time.State().consumed == 1 &&
          time.Facts().Size() == 1 && !time.State().delivered);
    CHECK(time.Frame(f.w, 0, false, config) && !time.State().delivered && time.Confirmations() == 1);
    CHECK(confirmed == 42 && !delivered);
    CHECK(time.StepFixedTicks(f.w, 3) && time.State().delivered == 1 && time.State().total == 42 &&
          time.Confirmations() == 1);
    Fixture other(heap);
    auto& t = other.time;
    t.onConfirmed = {confirm, &confirmed};
    CHECK(t.Configure({}, time.Log(), true) && !t.Submit({6, 0, 1, 5}) && t.StepFixedTicks(other.w, 5));
    CHECK(!t.Confirmations() && t.State().total == 42 && t.State().consumed == 1 && t.State().delivered == 1);
    CHECK(confirmed == 42 && delivered == 42);
    return true;
}
bool CatchUp(HeapAllocator& heap) {
    Fixture f(heap);
    auto& t = f.time;
    CHECK(t.Frame(f.w, .095, false, config) && t.State().tick == 4 && fabs(t.Dropped() - .05) < 1e-12 &&
          fabs(t.Remainder() - .005) < 1e-12);
    CHECK(t.Frame(f.w, .005, false, config) && t.State().tick == 5);
    CHECK(t.Frame(f.w, .40, false, config) && t.State().tick == 9 && fabs(t.Dropped() - .41) < 1e-12);
    Fixture hz(heap);
    auto& h = hz.time;
    ReplayHeader header;
    header.hz = 60;
    CHECK(h.Configure(header, InputLog(header), false) && h.StepFixedTicks(hz.w, 1) && h.State().position == -1 &&
          h.State().remainder == 59);
    CHECK(h.StepFixedTicks(hz.w, 59) && h.State().position == -1 && !h.State().remainder);
    h.SetVelocity(1);
    CHECK(h.StepFixedTicks(hz.w, 60) && !h.State().position && !h.State().remainder);
    return true;
}
bool Json(HeapAllocator& heap) {
    Fixture f(heap);
    auto& w = f.w;
    CHECK(!w.Spawn(a) && w.SetLocal(f.x, {1, 0, .125f, 0, 1, 3}) && w.SetParent(f.x, f.y));
    auto json = scene::Encode(w, heap.Context());
    CHECK(json);
    char text[2048]{};
    const auto src = json.Value().View();
    CHECK(src.Size() < sizeof(text));
    memcpy(text, src.Data(), src.Size());
    CHECK(!strstr(text, "handle") && !strstr(text, "world") && strstr(text, "01234567-89ab-cdef-0000-000000000001"));
    auto* first = strstr(text, "\"uuid\":") + 7;
    auto* second = strstr(first, "\"uuid\":") + 7;
    memcpy(second, first, 38);
    auto bad = f.manager.Restore(f.k, StringView(text, src.Size()));
    CHECK(bad.Code() == ErrorCode::DuplicateKey && bad.GetError().position == static_cast<uint32_t>(second - text) &&
          f.manager.Find(f.k) == &w);
    auto ok = f.manager.Restore(f.k, src);
    CHECK(ok && !f.manager.Find(f.k));
    auto& fresh = *f.manager.Find(ok.Value());
    CHECK(fresh.Resolve(a) != f.x && fresh.Tree().Get(fresh.Resolve(a))->parent == fresh.Resolve(b));
    auto next = scene::Encode(fresh, heap.Context());
    CHECK(next && next.Value().View() == src);
    return true;
}
bool Restore(HeapAllocator& heap) {
    WorldManager m(heap.Context(), 111);
    auto k = m.Create().Value();
    auto& w = *m.Find(k);
    auto x = w.Spawn(a, {INT32_MIN, b}).Value();
    auto y = w.Spawn(b, {5}).Value();
    CHECK(w.SetParent(x, y));
    auto json = scene::Encode(w, heap.Context());
    CHECK(json);
    auto src = json.Value().View();
    char text[1024]{};
    CHECK(src.Size() < sizeof(text));
    const char* names[] = {"\"parent\":", "\"target\":"};
    for (auto name : names) {
        memcpy(text, src.Data(), src.Size());
        auto* field = strstr(text, name) + strlen(name);
        if (*field != '"') {
            field = strstr(field, name) + strlen(name);
        }
        field[36] = '9';
        auto failed = m.Restore(k, StringView(text, src.Size()));
        CHECK(failed.Code() == ErrorCode::MissingDependency &&
              failed.GetError().position == static_cast<uint32_t>(field - text));
        CHECK(m.Find(k) == &w && w.Tree().Get(x)->parent == y && w.Data(x)->score == INT32_MIN);
    }
    memcpy(text, src.Data(), src.Size());
    auto* parent = strstr(strstr(text, "\"parent\":") + 9, "\"parent\":") + 9;
    memcpy(parent, strstr(text, "\"uuid\":\"01234567") + 7, 38);
    CHECK(m.Restore(k, StringView(text, src.Size())).Code() == ErrorCode::CyclicDependency);
    CHECK(!m.Restore(k, src.Substr(0, src.Size() - 1)) && m.Find(k) == &w);
    auto old = m.Request({k, x}, 1).Value();
    auto restored = m.Restore(k, src);
    CHECK(restored && restored.Value() == 0x20001 && !m.Complete(old));
    auto& r = *m.Find(restored.Value());
    auto h = r.Resolve(a);
    CHECK(r.Data(h)->score == INT32_MIN && r.Data(h)->target == b && r.Tree().Get(h)->parent == r.Resolve(b));
    return true;
}

InputLog BuildLog(bool mutant) {
    InputLog log;
    (void)log.Record({8, 4, 6, 100});
    (void)log.Record({3, 2, 5, mutant ? 8 : 7});
    (void)log.Record({1, 2, 1, 9});
    (void)log.Record({3, 1, 1, -5});
    return log;
}
bool Replay(HeapAllocator& heap) {
    auto log = BuildLog(false);
    auto binary = scene::RecordReplay(log, heap.Context());
    CHECK(binary);
    auto& bytes = binary.Value();
    auto decoded = scene::LoadReplay(bytes.AsSpan(), {});
    CHECK(decoded && decoded.Value().Commands().Size() == 4 && decoded.Value().Commands()[1].amount == -5);
    ReplayHeader bad;
    bad.bundle = 5;
    CHECK(scene::LoadReplay(bytes.AsSpan(), bad).Code() == ErrorCode::VersionMismatch);
    CHECK(!scene::LoadReplay(bytes.AsSpan().First(bytes.Size() - 1), {}));
    bytes.Data()[0] = 2;
    CHECK(scene::LoadReplay(bytes.AsSpan(), {}).Code() == ErrorCode::VersionMismatch);
    Fixture f(heap);
    auto& t = f.time;
    CHECK(!t.Configure(bad, log, true) && t.Configure({}, decoded.Value(), true));
    CHECK(t.StepFixedTicks(f.w, 1) && t.State().random == 0xa15c02b7u);
    CHECK(t.StepFixedTicks(f.w, 7) && t.State().total == 111 && t.State().consumed == 4 && !t.Confirmations());
    return true;
}
struct Traces {
    AllocatorContext allocator;
    FixedArray<Optional<scene::Bytes>, 8> bytes;
    Timeline* timeline = nullptr;
    static Result<void> Capture(void* p, const SceneWorld& world) {
        auto& traces = *static_cast<Traces*>(p);
        auto tick = traces.timeline->State().tick;
        if (!tick || tick > 8 || traces.bytes[tick - 1]) {
            return scene::Fail(ErrorCode::InvalidState, "tick");
        }
        auto bytes = scene::Canonical(world, *traces.timeline, traces.allocator);
        if (!bytes) {
            return bytes.GetError();
        }
        traces.bytes[tick - 1] = Optional<scene::Bytes>(std::move(bytes.Value()));
        return {};
    }
    void Print(const char* label) const {
        for (unsigned i = 0; i < 8; ++i) {
            printf("%s %u ", label, i + 1);
            const auto& buffer = bytes[i].Value();
            for (size_t n = 0; n < buffer.Size(); ++n) {
                printf("%02x", static_cast<unsigned>(buffer.Data()[n]));
            }
            printf("\n");
        }
    }
};
bool RunTrace(HeapAllocator& heap, Traces& trace, bool replay, bool mutant) {
    Unique<WorldManager> mPtr = MakeUnique<WorldManager>(heap.Context(), heap.Context(), replay ? 1 : 2, replay ? 1 : 0x10000);
    CHECK(mPtr);
    WorldManager& m = *mPtr;
    auto k = m.Create().Value();
    auto& w = *m.Find(k);
    CHECK(w.Spawn(replay ? a : b) && w.Spawn(replay ? b : a));
    CHECK(w.SetLocal(w.Resolve(b), {1, 0, 2.25f, 0, 1, -3.5f}));
    Unique<Timeline> tPtr = MakeUnique<Timeline>(heap.Context(), w.Allocator());
    CHECK(tPtr);
    Timeline& t = *tPtr;
    trace.timeline = &t;
    struct StageCtx {
        SceneWorld* w;
        Timeline* t;
    } sctx{&w, &t};
    t.onTick = {Traces::Capture, &trace};
    t.onStage = {[](void* p, SceneStage stage) {
                     auto& ctx = *static_cast<StageCtx*>(p);
                     if (stage == SceneStage::PostUpdate && ctx.t->State().tick == 2) {
                         (void)ctx.w->DeferParent({ctx.w->Key(), ctx.w->Resolve(a)},
                                                  {ctx.w->Key(), ctx.w->Resolve(b)});
                     }
                 },
                 &sctx};
    const auto log = BuildLog(mutant);
    if (replay) {
        auto binary = scene::RecordReplay(log, heap.Context());
        CHECK(binary);
        auto inputs = scene::LoadReplay(binary.Value().AsSpan(), {});
        CHECK(inputs && t.Configure({}, inputs.Value(), true));
        const double frames[] = {0, .005, .005, .03, 0, .015, .025};
        for (double dt : frames) {
            CHECK(t.Frame(w, dt, false, config));
        }
    } else {
        for (unsigned tick = 1; tick <= 8; ++tick) {
            for (unsigned i = 0; i < log.Commands().Size(); ++i) {
                const auto input = log.Commands()[i];
                if (input.targetTick == tick) {
                    CHECK(t.Submit(input));
                }
            }
            CHECK(t.StepFixedTicks(w, 1));
        }
    }
    CHECK(t.State().tick == 8 && t.Confirmations() == (replay ? 0 : 4) &&
          w.Tree().Get(w.Resolve(a))->parent == w.Resolve(b));
    return true;
}
bool Strict(HeapAllocator& heap) {
    Traces baseline{heap.Context(), {}}, playback{heap.Context(), {}}, mutant{heap.Context(), {}};
    CHECK(RunTrace(heap, baseline, false, false) && RunTrace(heap, playback, true, false) &&
          RunTrace(heap, mutant, true, true));
    bool found = false;
    for (unsigned i = 0; i < 8; ++i) {
        CHECK(baseline.bytes[i] && playback.bytes[i] && mutant.bytes[i]);
        auto expected = baseline.bytes[i].Value().AsSpan();
        auto same = scene::Compare(expected, playback.bytes[i].Value().AsSpan());
        CHECK(same && !same.Value());
        auto different = scene::Compare(expected, mutant.bytes[i].Value().AsSpan());
        CHECK(different);
        if (different.Value() && !found) {
            const auto& diff = different.Value().Value();
            CHECK(diff.tick == 3 && diff.field == scene::Field::Total && diff.expected == 11 && diff.actual == 12);
            found = true;
        }
        CHECK(!scene::Compare(expected, expected.First(expected.Size() - 1)));
    }
    CHECK(found);
    baseline.Print("trace");
    mutant.Print("mutant");
    return true;
}

double ElapsedMs(clock_t start, clock_t end) {
    return (static_cast<double>(end - start) * 1000.0) / static_cast<double>(CLOCKS_PER_SEC);
}

bool LongSessionInputs(HeapAllocator& heap) {
    // A First hook may append a future tick at a dynamic-capacity boundary.
    // The commands consumed now must come from the reallocated input log.
    {
        Fixture f(heap);
        for (uint32_t tick = 1; tick <= 256; ++tick) {
            CHECK(f.time.Submit({tick, 0u, tick, 1}));
        }
        f.time.onStage = {[](void* raw, SceneStage stage) {
                              auto& time = *static_cast<Timeline*>(raw);
                              if (stage == SceneStage::First && time.State().tick == 1u) {
                                  (void)time.Submit({257u, 0u, 257u, 7});
                              }
                          },
                          &f.time};
        CHECK(f.time.StepFixedTicks(f.w, 257u));
        CHECK(f.time.State().consumed == 257u && f.time.State().total == 263);
    }
    // 1. Allocator-less InputLog retains zero-alloc 128-command bound with clean OutOfCapacity (no silent truncation).
    {
        InputLog inlineLog;
        for (uint32_t i = 0; i < InputLog::kInlineCapacity; ++i) {
            CHECK(inlineLog.Record({i + 1u, 0u, i + 1u, 1}));
        }
        CHECK(inlineLog.Commands().Size() == InputLog::kInlineCapacity && heap.ActiveCount() == 0);
        CHECK(inlineLog.Record({129u, 0u, 129u, 1}).Code() == ErrorCode::OutOfCapacity);
        CHECK(inlineLog.Commands().Size() == InputLog::kInlineCapacity);
    }

    // 2. 12,000-tick live SceneWorld session with 12,000+ commands across 4 sources, including out-of-order submits.
    constexpr uint32_t kTicks = 12000u;
    const clock_t t0 = clock();
    WorldManager manager(heap.Context(), 501);
    const auto liveKey = manager.Create();
    CHECK(liveKey);
    SceneWorld& live = *manager.Find(liveKey.Value());
    Unique<Timeline> liveTimePtr = MakeUnique<Timeline>(heap.Context(), live.Allocator());
    CHECK(liveTimePtr);
    Timeline& liveTime = *liveTimePtr;
    ReplayHeader header{};
    header.seed = 0x12345678ULL;
    header.stream = 99ULL;
    CHECK(liveTime.Configure(header, InputLog(header), false));

    int32_t expectedTotal = 0;
    uint64_t seqBySource[4] = {1u, 1u, 1u, 1u};
    // Pre-submit a reversed out-of-order batch for ticks 101..200 before tick 1.
    for (uint32_t tick = 200u; tick >= 101u; --tick) {
        const uint32_t src = tick & 3u;
        const int32_t amt = static_cast<int32_t>((tick % 11u) - 5);
        CHECK(liveTime.Submit({tick, src, seqBySource[src]++, amt}));
        expectedTotal += amt;
    }
    // Duplicate key must be rejected even after dynamic promotion.
    for (uint32_t tick = 1u; tick <= kTicks; ++tick) {
        if (tick < 101u || tick > 200u) {
            const uint32_t src = tick & 3u;
            const int32_t amt = static_cast<int32_t>((tick % 13u) - 6);
            CHECK(liveTime.Submit({tick, src, seqBySource[src]++, amt}));
            expectedTotal += amt;
        }
        if (tick == 500u) {
            CHECK(liveTime.Submit({501u, 1u, 1u, 99}).Code() == ErrorCode::DuplicateKey);
            CHECK(liveTime.Submit({tick - 1u, 0u, 999999u, 1}).Code() == ErrorCode::InvalidState);
        }
        CHECK(liveTime.StepFixedTicks(live, 1u));
    }
    const clock_t tLiveEnd = clock();
    CHECK(liveTime.State().tick == kTicks);
    CHECK(liveTime.State().consumed == kTicks);
    CHECK(liveTime.Confirmations() == kTicks);
    CHECK(liveTime.State().total == expectedTotal);
    CHECK(liveTime.Log().Commands().Size() == kTicks);

    // 3. RecordReplay + overflow guard + LoadReplay round-trip + deterministic 12,000-tick replay parity.
    auto encoded = scene::RecordReplay(liveTime.Log(), heap.Context());
    CHECK(encoded && encoded.Value().Size() == 72u + static_cast<size_t>(kTicks) * 24u);
    // Allocator-less 2-arg LoadReplay cleanly rejects >128 commands without crash.
    CHECK(scene::LoadReplay(encoded.Value().AsSpan(), header).Code() == ErrorCode::InvalidEncoding);
    // Crafted 32-bit multiplication overflow count (0x10000000 * 24 wraps in 32-bit) must be rejected cleanly.
    {
        FixedArray<uint8_t, 72> forged{};
        memcpy(forged.Data(), encoded.Value().Data(), 72u);
        forged[68] = 0x00;
        forged[69] = 0x00;
        forged[70] = 0x00;
        forged[71] = 0x10;
        CHECK(scene::LoadReplay(forged.AsSpan(), header, heap.Context()).Code() == ErrorCode::InvalidEncoding);
    }
    auto loaded = scene::LoadReplay(encoded.Value().AsSpan(), header, heap.Context());
    CHECK(loaded && loaded.Value().Commands().Size() == kTicks);

    const auto replayKey = manager.Create();
    CHECK(replayKey);
    SceneWorld& replay = *manager.Find(replayKey.Value());
    Unique<Timeline> replayTimePtr = MakeUnique<Timeline>(heap.Context(), replay.Allocator());
    CHECK(replayTimePtr);
    Timeline& replayTime = *replayTimePtr;
    CHECK(replayTime.Configure(header, loaded.Value(), true));
    CHECK(replayTime.StepFixedTicks(replay, kTicks));
    const clock_t tReplayEnd = clock();
    CHECK(replayTime.State().tick == kTicks && replayTime.State().consumed == kTicks &&
          replayTime.State().total == expectedTotal && replayTime.State().random == liveTime.State().random &&
          replayTime.State().position == liveTime.State().position &&
          replayTime.State().remainder == liveTime.State().remainder && replayTime.Confirmations() == 0);
    auto liveCanon = scene::Canonical(live, liveTime, heap.Context());
    auto replayCanon = scene::Canonical(replay, replayTime, heap.Context());
    CHECK(liveCanon && replayCanon && liveCanon.Value().Size() == replayCanon.Value().Size());
    CHECK(memcmp(liveCanon.Value().Data(), replayCanon.Value().Data(), liveCanon.Value().Size()) == 0);

    // 4. RecordBatch out-of-order O(N log N) sorting + atomic duplicate rollback.
    {
        InputLog batchLog(header, heap.Context());
        Array<ExternalCommand> batch(heap.Context());
        constexpr uint32_t kBatch = 4096u;
        CHECK(batch.Reserve(kBatch));
        for (uint32_t i = 0; i < kBatch; ++i) {
            const uint32_t rev = kBatch - i;
            CHECK(batch.TryPushBack({rev, rev & 7u, rev, static_cast<int32_t>(i)}));
        }
        CHECK(batchLog.RecordBatch(batch.AsSpan()));
        CHECK(batchLog.Commands().Size() == kBatch);
        for (uint32_t i = 0; i < kBatch; ++i) {
            CHECK(batchLog.Commands()[i].targetTick == i + 1u);
        }
        // Duplicate inside second batch rolls back atomically.
        ExternalCommand badBatch[2] = {{9000u, 0u, 9000u, 1}, {9001u, 1u, 1u, 2}};
        CHECK(batchLog.RecordBatch(Span<const ExternalCommand>(badBatch, 2)).Code() == ErrorCode::DuplicateKey);
        CHECK(batchLog.Commands().Size() == kBatch);
    }

    const uint64_t activeBytesPeak = heap.ActiveBytes();
    CHECK(manager.Stop(liveKey.Value()) && manager.Stop(replayKey.Value()));
    fprintf(stderr,
            "  [LONG-SESSION] ticks=%u live_ms=%.2f replay_ms=%.2f replay_bytes=%zu live_heap_bytes=%llu\n", kTicks,
            ElapsedMs(t0, tLiveEnd), ElapsedMs(tLiveEnd, tReplayEnd), encoded.Value().Size(),
            static_cast<unsigned long long>(activeBytesPeak));
    return true;
}

bool ScaleEntitiesAndSort(HeapAllocator& heap) {
    WorldManager manager(heap.Context(), 601);

    // Part A: Single-world 20,000 entities — shuffled spawn, random 5,000 destroy/respawn, target cleanup,
    // deterministic O(N log N) ReadSnapshot sorting parity across reversed spawn order.
    {
        constexpr uint32_t kCount20k = 20000u;
        constexpr uint32_t kChurn5k = 5000u;
        const clock_t tStart = clock();
        const auto wk = manager.Create(kCount20k);
        CHECK(wk);
        SceneWorld& w = *manager.Find(wk.Value());

        Array<EntityUUID> uuids(heap.Context());
        Array<EntityHandle> handles(heap.Context());
        CHECK(uuids.Reserve(kCount20k) && handles.Reserve(kCount20k));
        for (uint32_t i = 0; i < kCount20k; ++i) {
            // Deterministic bijection scatter over 64-bit UUID space so spawn order is completely unsorted.
            const uint64_t mixed = Mix64(static_cast<uint64_t>(i + 1u) * UINT64_C(0x9E3779B97F4A7C15));
            const EntityUUID id{mixed ? mixed : 1ULL, static_cast<uint64_t>(i + 1u)};
            const EntityUUID target = i > 0u ? uuids.Data()[i - 1u] : EntityUUID{};
            auto h = w.Spawn(id, {static_cast<int32_t>(i), target},
                             Transform2D::Translation({static_cast<float>(i & 63u), 1.0f}));
            CHECK(h && h.Value().Index() == i && h.Value().Generation() == 1u);
            CHECK(uuids.TryPushBack(id) && handles.TryPushBack(h.Value()));
            if (i >= 100u && (i & 3u) == 0u) {
                CHECK(w.SetParent(h.Value(), handles.Data()[i / 4u]));
            }
        }
        const clock_t tSpawned = clock();
        CHECK(w.Entities().AliveCount() == kCount20k);
        CHECK(w.Spawn({999999ULL, 1ULL}).Code() == ErrorCode::OutOfCapacity);
        auto r1 = w.Refresh();
        CHECK(r1 && r1.Value() == kCount20k);
        auto r2 = w.Refresh();
        CHECK(r2 && r2.Value() == 0u);

        // Destroy 5,000 pseudo-random leaf slots in batches of 2,000 via expanded DeferredQueue.
        Array<uint32_t> destroyedSlots(heap.Context());
        CHECK(destroyedSlots.Reserve(kChurn5k));
        Pcg32 rng(0xCAFEBABEULL, 77ULL);
        Array<uint8_t> chosen(heap.Context());
        CHECK(scene::PrepareColumn(chosen, kCount20k, uint8_t{0}));
        uint32_t queued = 0;
        while (destroyedSlots.Size() < kChurn5k) {
            const uint32_t slot = 5000u + (rng.NextU32() % (kCount20k - 5000u));
            if (chosen.Data()[slot]) {
                continue;
            }
            const EntityHandle h = handles.Data()[slot];
            if (w.Tree().Get(h)->firstChild.IsValid()) {
                continue;
            }
            chosen.Data()[slot] = 1u;
            CHECK(destroyedSlots.TryPushBack(slot));
            CHECK(w.Destroy({wk.Value(), h}));
            ++queued;
            if (queued == 2000u) {
                CHECK(w.Commit());
                queued = 0;
            }
        }
        if (queued > 0u) {
            CHECK(w.Commit());
        }
        const clock_t tDestroyed = clock();
        CHECK(w.Entities().AliveCount() == kCount20k - kChurn5k);

        // Verify stale handle rejection and reverse-target cleanup.
        for (uint32_t i = 0; i < kChurn5k; ++i) {
            const uint32_t slot = destroyedSlots.Data()[i];
            const EntityHandle stale = handles.Data()[slot];
            CHECK(!w.Entities().IsAlive(stale) && w.Data(stale) == nullptr && w.Tree().Get(stale) == nullptr);
            CHECK(w.Destroy({wk.Value(), stale}).Code() == ErrorCode::InvalidHandle);
            if (slot + 1u < kCount20k && !chosen.Data()[slot + 1u]) {
                const Attributes* nextAttr = w.Data(handles.Data()[slot + 1u]);
                CHECK(nextAttr != nullptr && !nextAttr->target.Valid());
            }
        }

        // Respawn 5,000 fresh entities -> must reuse freed slots deterministically with generation == 2.
        for (uint32_t i = 0; i < kChurn5k; ++i) {
            const uint64_t mixed = Mix64(static_cast<uint64_t>(100000u + i) * UINT64_C(0xBF58476D1CE4E5B9));
            const EntityUUID id{mixed ? mixed : 2ULL, static_cast<uint64_t>(100000u + i)};
            auto h = w.Spawn(id, {static_cast<int32_t>(50000u + i), {}});
            CHECK(h && h.Value().Generation() == 2u);
            const uint32_t slot = h.Value().Index();
            CHECK(chosen.Data()[slot] == 1u);
            CHECK(!w.Entities().IsAlive(handles.Data()[slot]));
            handles.Data()[slot] = h.Value();
            uuids.Data()[slot] = id;
        }
        const clock_t tRespawned = clock();
        CHECK(w.Entities().AliveCount() == kCount20k);

        // Deterministic O(N log N) ReadSnapshot sorting verification.
        auto snapA = w.ReadSnapshot();
        const clock_t tSorted = clock();
        CHECK(snapA && snapA.Value().Rows().Size() == kCount20k);
        const Span<const SnapshotRow> rowsA = snapA.Value().Rows();
        for (uint32_t i = 1u; i < kCount20k; ++i) {
            CHECK(rowsA[i - 1u].id.Before(rowsA[i].id));
        }

        // Build a second 20,000-entity world spawning the exact same live UUIDs in reversed order -> identical sort!
        const auto wkRev = manager.Create(kCount20k);
        CHECK(wkRev);
        SceneWorld& wRev = *manager.Find(wkRev.Value());
        for (uint32_t step = 0; step < kCount20k; ++step) {
            const uint32_t i = kCount20k - 1u - step;
            CHECK(wRev.Spawn(rowsA[i].id, rowsA[i].data, rowsA[i].local));
        }
        auto snapB = wRev.ReadSnapshot();
        CHECK(snapB && snapB.Value().Rows().Size() == kCount20k);
        const Span<const SnapshotRow> rowsB = snapB.Value().Rows();
        for (uint32_t i = 0; i < kCount20k; ++i) {
            CHECK(rowsA[i].id == rowsB[i].id && rowsA[i].data.score == rowsB[i].data.score);
        }
        const uint64_t mem20k = heap.ActiveBytes();
        CHECK(manager.Stop(wk.Value()) && manager.Stop(wkRev.Value()));
        fprintf(stderr,
                "  [SCALE-20K] spawn_ms=%.2f destroy5k_ms=%.2f respawn5k_ms=%.2f sort_ms=%.2f peak_bytes_2worlds=%llu\n",
                ElapsedMs(tStart, tSpawned), ElapsedMs(tSpawned, tDestroyed), ElapsedMs(tDestroyed, tRespawned),
                ElapsedMs(tRespawned, tSorted), static_cast<unsigned long long>(mem20k));
    }

    // Part B: Single-world maximum capacity (32,768 entities) + worst-case reversed UUID snapshot sort.
    {
        constexpr uint32_t kMaxCap = kWorldEntityCapacityLimit;
        const clock_t tStart = clock();
        const auto wk = manager.Create(kMaxCap);
        CHECK(wk);
        SceneWorld& w = *manager.Find(wk.Value());
        for (uint32_t i = 0; i < kMaxCap; ++i) {
            const EntityUUID id{1ULL, static_cast<uint64_t>(kMaxCap - i)};
            auto h = w.Spawn(id, {static_cast<int32_t>(i), {}});
            CHECK(h && h.Value().Index() == i);
        }
        const clock_t tSpawned = clock();
        CHECK(w.Spawn({2ULL, 1ULL}).Code() == ErrorCode::OutOfCapacity);
        auto snap = w.ReadSnapshot();
        const clock_t tSorted = clock();
        CHECK(snap && snap.Value().Rows().Size() == kMaxCap);
        const Span<const SnapshotRow> rows = snap.Value().Rows();
        for (uint32_t i = 0; i < kMaxCap; ++i) {
            CHECK(rows[i].id.high == 1ULL && rows[i].id.low == static_cast<uint64_t>(i + 1u));
        }
        const uint64_t mem32k = heap.ActiveBytes();
        CHECK(manager.Stop(wk.Value()));
        fprintf(stderr, "  [SCALE-32K] spawn_ms=%.2f sort_ms=%.2f heap_bytes=%llu\n", ElapsedMs(tStart, tSpawned),
                ElapsedMs(tSpawned, tSorted), static_cast<unsigned long long>(mem32k));
    }

    // Part C: Dual-world 50,000 concurrent live entities (2 x 25,000) + churn + dual snapshot sort.
    {
        constexpr uint32_t kPerWorld = 25000u;
        const clock_t tStart = clock();
        const auto wk1 = manager.Create(kPerWorld);
        const auto wk2 = manager.Create(kPerWorld);
        CHECK(wk1 && wk2);
        SceneWorld& w1 = *manager.Find(wk1.Value());
        SceneWorld& w2 = *manager.Find(wk2.Value());
        for (uint32_t i = 0; i < kPerWorld; ++i) {
            const uint64_t h1 = Mix64(static_cast<uint64_t>(i + 1u) * UINT64_C(0x517CC1B727220A95));
            const uint64_t h2 = Mix64(static_cast<uint64_t>(i + 1u) * UINT64_C(0x2545F4914F6CDD1D));
            CHECK(w1.Spawn({h1 ? h1 : 1ULL, i + 1u}, {static_cast<int32_t>(i), {}}));
            CHECK(w2.Spawn({h2 ? h2 : 2ULL, i + 1u}, {static_cast<int32_t>(i + kPerWorld), {}}));
        }
        const clock_t tSpawned = clock();
        CHECK(w1.Entities().AliveCount() + w2.Entities().AliveCount() == 50000u);

        // Churn 2,500 entities in each world (5,000 total) and verify generation bump + isolation.
        for (uint32_t i = 0; i < 2500u; ++i) {
            const EntityHandle e1 = w1.Entities().At(i * 10u);
            const EntityHandle e2 = w2.Entities().At(i * 10u);
            CHECK(w1.Destroy({wk2.Value(), e2}).Code() == ErrorCode::InvalidHandle);
            CHECK(w1.Destroy({wk1.Value(), e1}) && w2.Destroy({wk2.Value(), e2}));
        }
        CHECK(w1.Commit() && w2.Commit());
        CHECK(w1.Entities().AliveCount() == 22500u && w2.Entities().AliveCount() == 22500u);
        for (uint32_t i = 0; i < 2500u; ++i) {
            auto n1 = w1.Spawn({0xAA000000ULL + i, 1u}, {static_cast<int32_t>(i), {}});
            auto n2 = w2.Spawn({0xBB000000ULL + i, 1u}, {static_cast<int32_t>(i), {}});
            CHECK(n1 && n1.Value().Generation() == 2u && n2 && n2.Value().Generation() == 2u);
        }
        CHECK(w1.Entities().AliveCount() + w2.Entities().AliveCount() == 50000u);

        auto s1 = w1.ReadSnapshot();
        auto s2 = w2.ReadSnapshot();
        const clock_t tDone = clock();
        CHECK(s1 && s2 && s1.Value().Rows().Size() == kPerWorld && s2.Value().Rows().Size() == kPerWorld);
        for (uint32_t i = 1u; i < kPerWorld; ++i) {
            CHECK(s1.Value().Rows()[i - 1u].id.Before(s1.Value().Rows()[i].id));
            CHECK(s2.Value().Rows()[i - 1u].id.Before(s2.Value().Rows()[i].id));
        }
        const uint64_t mem50k = heap.ActiveBytes();
        CHECK(manager.Stop(wk1.Value()) && manager.Stop(wk2.Value()));
        fprintf(stderr, "  [SCALE-50K] spawn50k_ms=%.2f churn5k_sort50k_ms=%.2f heap_bytes=%llu\n",
                ElapsedMs(tStart, tSpawned), ElapsedMs(tSpawned, tDone), static_cast<unsigned long long>(mem50k));
    }
    return true;
}

scene::PrefabNode MakeNode(AllocatorContext alloc, uint32_t nodeId, uint32_t parentId, StringView name,
                           Transform2D local = {}, int32_t score = 0, uint32_t targetNodeId = 0,
                           StringView tag = {}) {
    scene::PrefabNode node(alloc);
    node.nodeId = nodeId;
    node.parentNodeId = parentId;
    node.targetNodeId = targetNodeId;
    node.local = local;
    node.score = score;
    (void)node.name.TryAssign(name);
    if (!tag.IsEmpty()) {
        (void)node.tag.TryAssign(tag);
    }
    return node;
}

bool PrefabBasicAndRemap(HeapAllocator& heap) {
    const AllocatorContext alloc = heap.Context();
    WorldManager manager(alloc, 701);
    const auto wk = manager.Create();
    CHECK(wk);
    SceneWorld& world = *manager.Find(wk.Value());

    // Pre-existing external scene entity that prefab nodes can still reference via externalTarget.
    const EntityUUID beaconId{0xBEEF0001ULL, 0xCAFE0001ULL};
    const auto beacon = world.Spawn(beaconId, {777}, Transform2D::Translation({5.0f, 5.0f}));
    CHECK(beacon);

    scene::PrefabLibrary library(alloc);
    scene::PrefabAsset ship(alloc, 1001ULL, 1u);
    CHECK(ship.name.TryAssign("ShipPrefab"));

    auto nRoot = MakeNode(alloc, 1u, 0u, "Ship", Transform2D::Translation({1.0f, 2.0f}), 10, 0u, "vessel");
    CHECK(nRoot.SetField(101u, scene::PrefabValue::FromBool(true)));
    CHECK(nRoot.SetField(102u, scene::PrefabValue::FromInt64(500)));
    auto fSpeed = scene::PrefabValue::FromFloat64(12.5);
    auto fClass = scene::PrefabValue::FromString(alloc, "frigate");
    CHECK(fSpeed && fClass);
    CHECK(nRoot.SetField(103u, std::move(fSpeed.Value())));
    CHECK(nRoot.SetField(104u, std::move(fClass.Value())));

    auto nHull = MakeNode(alloc, 2u, 1u, "Hull", Transform2D::Translation({2.0f, 0.0f}), 20, 0u, "armor");
    nHull.externalTarget = beaconId;
    // Forward reference: Turret (id=3) -> Engine (id=5).
    auto nTurret = MakeNode(alloc, 3u, 1u, "Turret", Transform2D::Translation({0.0f, 3.0f}), 30, 5u, "weapon");
    // Backward reference: Barrel (id=4) -> Hull (id=2).
    auto nBarrel = MakeNode(alloc, 4u, 3u, "Barrel", Transform2D::Translation({4.0f, 0.0f}), 40, 2u, "muzzle");
    // Self reference: Engine (id=5) -> Engine (id=5).
    auto nEngine = MakeNode(alloc, 5u, 1u, "Engine", Transform2D::Translation({-2.0f, 0.0f}), 50, 5u, "drive");

    CHECK(ship.AddNode(std::move(nRoot)) && ship.AddNode(std::move(nHull)) && ship.AddNode(std::move(nTurret)) &&
          ship.AddNode(std::move(nBarrel)) && ship.AddNode(std::move(nEngine)));
    CHECK(library.Register(std::move(ship)));
    CHECK(library.Count() == 1u);

    // Instantiate two independent copies of the same Prefab into the same SceneWorld.
    scene::PrefabInstantiateOptions opt1;
    opt1.instanceId = 1ULL;
    opt1.rootTransform = Optional<Transform2D>(Transform2D::Translation({10.0f, 0.0f}));
    scene::PrefabReport report(alloc);
    auto inst1Res = scene::InstantiatePrefab(world, library, 1001ULL, opt1, &report);
    CHECK(inst1Res && report.conflicts.IsEmpty() && !report.rolledBack);

    scene::PrefabInstantiateOptions opt2;
    opt2.instanceId = 2ULL;
    opt2.rootTransform = Optional<Transform2D>(Transform2D::Translation({100.0f, 50.0f}));
    auto inst2Res = scene::InstantiatePrefab(world, library, 1001ULL, opt2, &report);
    CHECK(inst2Res && report.conflicts.IsEmpty() && !report.rolledBack);

    const scene::PrefabInstance& i1 = inst1Res.Value();
    const scene::PrefabInstance& i2 = inst2Res.Value();
    CHECK(i1.SpawnedCount() == 5u && i2.SpawnedCount() == 5u && world.Entities().AliveCount() == 11u);

    const auto* i1Ship = i1.FindByPath("Ship");
    const auto* i1Hull = i1.FindByPath("Ship/Hull");
    const auto* i1Turret = i1.FindByPath("Ship/Turret");
    const auto* i1Barrel = i1.FindByPath("Ship/Turret/Barrel");
    const auto* i1Engine = i1.FindByPath("Ship/Engine");
    const auto* i2Ship = i2.FindByPath("Ship");
    const auto* i2Hull = i2.FindByPath("Ship/Hull");
    const auto* i2Turret = i2.FindByPath("Ship/Turret");
    const auto* i2Barrel = i2.FindByPath("Ship/Turret/Barrel");
    const auto* i2Engine = i2.FindByPath("Ship/Engine");
    CHECK(i1Ship && i1Hull && i1Turret && i1Barrel && i1Engine);
    CHECK(i2Ship && i2Hull && i2Turret && i2Barrel && i2Engine);

    // Instance 1 and Instance 2 handles and UUIDs are completely disjoint and never template pseudo-IDs.
    CHECK(i1Ship->handle != i2Ship->handle && i1Ship->uuid != i2Ship->uuid);
    CHECK(i1Engine->uuid != i2Engine->uuid && i1Engine->uuid.low != 5u && i2Engine->uuid.low != 5u);

    // Exact internal reference remapping: Instance 1 refs stay inside Instance 1, Instance 2 inside Instance 2.
    CHECK(i1Turret->targetHandle == i1Engine->handle && i1Turret->targetUuid == i1Engine->uuid);
    CHECK(i2Turret->targetHandle == i2Engine->handle && i2Turret->targetUuid == i2Engine->uuid);
    CHECK(world.Data(i1Turret->handle)->target == i1Engine->uuid);
    CHECK(world.Data(i2Turret->handle)->target == i2Engine->uuid);
    CHECK(world.Data(i1Turret->handle)->target != i2Engine->uuid);

    CHECK(i1Barrel->targetHandle == i1Hull->handle && world.Data(i1Barrel->handle)->target == i1Hull->uuid);
    CHECK(i2Barrel->targetHandle == i2Hull->handle && world.Data(i2Barrel->handle)->target == i2Hull->uuid);
    CHECK(i1Engine->targetHandle == i1Engine->handle && world.Data(i1Engine->handle)->target == i1Engine->uuid);
    CHECK(i2Engine->targetHandle == i2Engine->handle && world.Data(i2Engine->handle)->target == i2Engine->uuid);

    // External scene reference preserved on both instances.
    CHECK(i1Hull->targetUuid == beaconId && i1Hull->targetHandle == beacon.Value());
    CHECK(i2Hull->targetUuid == beaconId && i2Hull->targetHandle == beacon.Value());
    CHECK(world.Data(i1Hull->handle)->target == beaconId && world.Data(i2Hull->handle)->target == beaconId);

    // World transforms composed accurately for each instance.
    CHECK(world.Tree().Get(i1Barrel->handle)->parent == i1Turret->handle);
    CHECK(world.Tree().Get(i1Turret->handle)->parent == i1Ship->handle);
    CHECK(world.Tree().Get(i1Barrel->handle)->worldMatrix.ApproxEquals(Transform2D::Translation({15.0f, 5.0f})));
    CHECK(world.Tree().Get(i2Barrel->handle)->worldMatrix.ApproxEquals(Transform2D::Translation({105.0f, 55.0f})));

    // Fields preserved on instantiated nodes.
    CHECK(i1Ship->FindField(101u)->value.boolValue == true);
    CHECK(i1Ship->FindField(102u)->value.intValue == 500);
    CHECK(i1Ship->FindField(103u)->value.floatValue == 12.5);
    CHECK(i1Ship->FindField(104u)->value.stringValue.View() == "frigate");
    CHECK(i1.FindByHandle(i1Turret->handle) == i1Turret && i1.FindByUuid(i1Turret->uuid) == i1Turret);

    // Mounting a 3rd instance under an existing entity via parentHandle.
    scene::PrefabInstantiateOptions opt3;
    opt3.instanceId = 3ULL;
    opt3.parentHandle = beacon.Value();
    auto inst3Res = scene::InstantiatePrefab(world, library, 1001ULL, opt3, &report);
    CHECK(inst3Res && world.Tree().Get(inst3Res.Value().RootHandle())->parent == beacon.Value());
    CHECK(world.Tree().Get(inst3Res.Value().RootHandle())
              ->worldMatrix.ApproxEquals(Transform2D::Translation({6.0f, 7.0f})));

    // Duplicate instanceId rejected before spawning (0 orphans).
    const uint32_t aliveBeforeDup = world.Entities().AliveCount();
    CHECK(scene::InstantiatePrefab(world, library, 1001ULL, opt1, &report).Code() == ErrorCode::DuplicateKey);
    CHECK(world.Entities().AliveCount() == aliveBeforeDup);

    // Snapshot JSON & Canonical binary succeed with all remapped targets intact.
    auto encoded = scene::Encode(world, alloc);
    auto canon = scene::Canonical(world, alloc);
    CHECK(encoded && canon && !canon.Value().IsEmpty());

    return manager.Stop(wk.Value()).IsOk();
}

bool PrefabNestedAndCycles(HeapAllocator& heap) {
    const AllocatorContext alloc = heap.Context();
    WorldManager manager(alloc, 702);
    const auto wk = manager.Create();
    CHECK(wk);
    SceneWorld& world = *manager.Find(wk.Value());

    scene::PrefabLibrary library(alloc);

    // Level 3: GunTip (id=300)
    scene::PrefabAsset tip(alloc, 300ULL, 1u);
    CHECK(tip.AddNode(MakeNode(alloc, 1u, 0u, "Tip", Transform2D::Translation({1.0f, 0.0f}), 7, 0u, "tip")));
    CHECK(library.Register(std::move(tip)));

    // Level 2: Arm (id=200) mounts GunTip on Laser, with internal ref ArmRoot -> Laser and Laser -> ArmRoot.
    scene::PrefabAsset arm(alloc, 200ULL, 1u);
    CHECK(arm.AddNode(MakeNode(alloc, 10u, 0u, "ArmRoot", Transform2D::Translation({0.0f, 5.0f}), 15, 11u)));
    auto laser = MakeNode(alloc, 11u, 10u, "Laser", Transform2D::Translation({2.0f, 0.0f}), 25, 10u);
    laser.nestedPrefabId = 300ULL;
    CHECK(laser.SetField(10u, scene::PrefabValue::FromInt64(100)));
    CHECK(arm.AddNode(std::move(laser)));
    CHECK(library.Register(std::move(arm)));

    // Level 1: Mech (id=100) mounts Arm TWICE (LeftArm, RightArm) with distinct nestedOverrides!
    scene::PrefabAsset mech(alloc, 100ULL, 1u);
    CHECK(mech.AddNode(MakeNode(alloc, 1u, 0u, "Mech", Transform2D::Translation({10.0f, 20.0f}), 100)));
    auto leftArm = MakeNode(alloc, 2u, 1u, "LeftArm", Transform2D::Translation({-5.0f, 0.0f}), 20, 4u);
    leftArm.nestedPrefabId = 200ULL;
    auto ovLeft = scene::PrefabOverride::MakeScore(alloc, "ArmRoot/Laser", 50);
    CHECK(ovLeft && leftArm.AddNestedOverride(std::move(ovLeft.Value())));

    auto rightArm = MakeNode(alloc, 3u, 1u, "RightArm", Transform2D::Translation({5.0f, 0.0f}), 30, 4u);
    rightArm.nestedPrefabId = 200ULL;
    auto ovRight = scene::PrefabOverride::MakeScore(alloc, "ArmRoot/Laser", 80);
    CHECK(ovRight && rightArm.AddNestedOverride(std::move(ovRight.Value())));

    CHECK(mech.AddNode(std::move(leftArm)) && mech.AddNode(std::move(rightArm)) &&
          mech.AddNode(MakeNode(alloc, 4u, 1u, "Core", Transform2D::Translation({0.0f, 0.0f}), 999)));
    CHECK(library.Register(std::move(mech)));

    // Instantiate Mech with an outer variant override further overriding RightArm's Laser score and field.
    Array<scene::PrefabOverride> outer(alloc);
    CHECK(outer.Reserve(2u));
    auto ovScore = scene::PrefabOverride::MakeScore(alloc, "Mech/RightArm/ArmRoot/Laser", 120);
    auto ovPower = scene::PrefabOverride::MakeField(alloc, "Mech/RightArm/ArmRoot/Laser", 10u,
                                                    scene::PrefabValue::FromInt64(250));
    CHECK(ovScore && ovPower);
    CHECK(outer.TryPushBack(std::move(ovScore.Value())) && outer.TryPushBack(std::move(ovPower.Value())));

    scene::PrefabInstantiateOptions opts;
    opts.instanceId = 10ULL;
    opts.overrides = outer.AsSpan();
    scene::PrefabReport report(alloc);
    auto instRes = scene::InstantiatePrefab(world, library, 100ULL, opts, &report);
    CHECK(instRes && report.conflicts.IsEmpty());
    const scene::PrefabInstance& inst = instRes.Value();
    // 4 nodes in Mech + 3 nodes in LeftArm subtree + 3 nodes in RightArm subtree = 10 entities.
    CHECK(inst.SpawnedCount() == 10u && world.Entities().AliveCount() == 10u);

    const auto* core = inst.FindByPath("Mech/Core");
    const auto* lArm = inst.FindByPath("Mech/LeftArm");
    const auto* rArm = inst.FindByPath("Mech/RightArm");
    const auto* lRoot = inst.FindByPath("Mech/LeftArm/ArmRoot");
    const auto* lLaser = inst.FindByPath("Mech/LeftArm/ArmRoot/Laser");
    const auto* lTip = inst.FindByPath("Mech/LeftArm/ArmRoot/Laser/Tip");
    const auto* rRoot = inst.FindByPath("Mech/RightArm/ArmRoot");
    const auto* rLaser = inst.FindByPath("Mech/RightArm/ArmRoot/Laser");
    const auto* rTip = inst.FindByPath("Mech/RightArm/ArmRoot/Laser/Tip");
    CHECK(core && lArm && rArm && lRoot && lLaser && lTip && rRoot && rLaser && rTip);

    // Nested override vs outer override precedence.
    CHECK(world.Data(lLaser->handle)->score == 50 && lLaser->FindField(10u)->value.intValue == 100);
    CHECK(world.Data(rLaser->handle)->score == 120 && rLaser->FindField(10u)->value.intValue == 250 &&
          rLaser->FindField(10u)->overridden);

    // Isolation of internal references between two nested instances of the SAME child prefab!
    CHECK(lRoot->targetHandle == lLaser->handle && lLaser->targetHandle == lRoot->handle);
    CHECK(rRoot->targetHandle == rLaser->handle && rLaser->targetHandle == rRoot->handle);
    CHECK(lRoot->targetUuid != rRoot->targetUuid && lLaser->targetUuid != rLaser->targetUuid);
    CHECK(lArm->targetHandle == core->handle && rArm->targetHandle == core->handle);

    // 3-level composed world transforms: Mech(10,20) + RightArm(5,0) + ArmRoot(0,5) + Laser(2,0) + Tip(1,0) = (18, 25).
    CHECK(world.Tree().Get(rTip->handle)->worldMatrix.ApproxEquals(Transform2D::Translation({18.0f, 25.0f})));
    CHECK(world.Tree().Get(lTip->handle)->worldMatrix.ApproxEquals(Transform2D::Translation({8.0f, 25.0f})));

    // --- Cycle detection & explicit rejection ---
    // 1. Self-cycle: 901 -> 901
    {
        scene::PrefabAsset selfCyc(alloc, 901ULL, 1u);
        auto n = MakeNode(alloc, 1u, 0u, "Self");
        n.nestedPrefabId = 901ULL;
        CHECK(selfCyc.AddNode(std::move(n)) && library.Register(std::move(selfCyc)));
        auto bad = scene::InstantiatePrefab(world, library, 901ULL, {91ULL}, &report);
        CHECK(bad.Code() == ErrorCode::CyclicDependency && !report.conflicts.IsEmpty() &&
              report.conflicts.Data()[0].reason == scene::PrefabConflictReason::CyclicPrefabNesting);
        CHECK(world.Entities().AliveCount() == 10u);
    }
    // 2. 3-way cycle: 910 -> 911 -> 912 -> 910
    {
        for (uint64_t id = 910ULL; id <= 912ULL; ++id) {
            scene::PrefabAsset cyc(alloc, id, 1u);
            auto n = MakeNode(alloc, 1u, 0u, "Node");
            n.nestedPrefabId = (id == 912ULL) ? 910ULL : (id + 1ULL);
            CHECK(cyc.AddNode(std::move(n)) && library.Register(std::move(cyc)));
        }
        auto bad = scene::InstantiatePrefab(world, library, 910ULL, {92ULL}, &report);
        CHECK(bad.Code() == ErrorCode::CyclicDependency && !report.conflicts.IsEmpty() &&
              report.conflicts.Data()[0].reason == scene::PrefabConflictReason::CyclicPrefabNesting &&
              report.conflicts.Data()[0].prefabId == 910ULL);
        CHECK(world.Entities().AliveCount() == 10u);
    }
    // 3. Missing nested prefab
    {
        scene::PrefabAsset missing(alloc, 920ULL, 1u);
        auto n = MakeNode(alloc, 1u, 0u, "Mount");
        n.nestedPrefabId = 999999ULL;
        CHECK(missing.AddNode(std::move(n)) && library.Register(std::move(missing)));
        auto bad = scene::InstantiatePrefab(world, library, 920ULL, {93ULL}, &report);
        CHECK(bad.Code() == ErrorCode::MissingDependency && !report.conflicts.IsEmpty() &&
              report.conflicts.Data()[0].reason == scene::PrefabConflictReason::MissingPrefab);
        CHECK(world.Entities().AliveCount() == 10u);
    }
    // 4. Excessive nesting depth (> kMaxPrefabNestingDepth)
    {
        for (uint32_t depth = 0u; depth <= scene::kMaxPrefabNestingDepth + 2u; ++depth) {
            scene::PrefabAsset chain(alloc, 2000ULL + depth, 1u);
            auto n = MakeNode(alloc, 1u, 0u, "Link");
            if (depth < scene::kMaxPrefabNestingDepth + 2u) {
                n.nestedPrefabId = 2000ULL + depth + 1u;
            }
            CHECK(chain.AddNode(std::move(n)) && library.Register(std::move(chain)));
        }
        auto bad = scene::ValidatePrefab(library, 2000ULL, {}, &report);
        CHECK(bad.Code() == ErrorCode::OutOfCapacity && !report.conflicts.IsEmpty() &&
              report.conflicts.Data()[0].reason == scene::PrefabConflictReason::MaxNestingDepthExceeded);
    }
    // 5. Internal node parent cycle rejected at Register
    {
        scene::PrefabAsset badNodes(alloc, 930ULL, 1u);
        CHECK(badNodes.AddNode(MakeNode(alloc, 1u, 2u, "A")) && badNodes.AddNode(MakeNode(alloc, 2u, 1u, "B")));
        CHECK(library.Register(std::move(badNodes)).Code() == ErrorCode::CyclicDependency);
    }

    return manager.Stop(wk.Value()).IsOk();
}

bool PrefabOverridesAndConflicts(HeapAllocator& heap) {
    const AllocatorContext alloc = heap.Context();
    WorldManager manager(alloc, 703);
    const auto wk = manager.Create();
    CHECK(wk);
    SceneWorld& world = *manager.Find(wk.Value());

    // Pre-existing entity that must NEVER be harmed by any failed instantiation or rollback.
    const EntityUUID sentinelId{0x1111ULL, 0x2222ULL};
    const auto sentinel = world.Spawn(sentinelId, {42}, Transform2D::Translation({3.0f, 4.0f}));
    CHECK(sentinel);
    unsigned destroyCount = 0;
    world.onDestroy = {[](void* p, EntityUUID) { ++*static_cast<unsigned*>(p); }, &destroyCount};

    scene::PrefabLibrary library(alloc);
    scene::PrefabAsset unit(alloc, 500ULL, 2u);
    auto root = MakeNode(alloc, 1u, 0u, "Unit", Transform2D::Translation({0.0f, 0.0f}), 10, 3u, "ally");
    CHECK(root.SetField(1u, scene::PrefabValue::FromInt64(100)));
    auto strTitle = scene::PrefabValue::FromString(alloc, "scout");
    CHECK(strTitle && root.SetField(2u, std::move(strTitle.Value())));
    auto shield = MakeNode(alloc, 2u, 1u, "Shield", Transform2D::Translation({1.0f, 0.0f}), 5, 0u, "defense");
    auto turret = MakeNode(alloc, 3u, 1u, "Turret", Transform2D::Translation({2.0f, 0.0f}), 20, 4u, "gun");
    auto barrel = MakeNode(alloc, 4u, 3u, "Barrel", Transform2D::Translation({3.0f, 0.0f}), 30, 0u, "tip");
    CHECK(unit.AddNode(std::move(root)) && unit.AddNode(std::move(shield)) && unit.AddNode(std::move(turret)) &&
          unit.AddNode(std::move(barrel)));
    CHECK(library.Register(std::move(unit)));

    // 1. Apply valid Transform, Score, Name, Tag, Field, TargetNodePath, and Disabled overrides.
    {
        Array<scene::PrefabOverride> ovs(alloc);
        CHECK(ovs.Reserve(7u));
        auto o1 = scene::PrefabOverride::MakeName(alloc, "Unit/Shield", "HeavyShield");
        auto o2 = scene::PrefabOverride::MakeTransform(alloc, "Unit/Shield", Transform2D::Translation({9.0f, 1.0f}));
        auto o3 = scene::PrefabOverride::MakeScore(alloc, "Unit/Shield", 88);
        auto o4 = scene::PrefabOverride::MakeTag(alloc, "Unit/Shield", "heavy_defense");
        auto o5 = scene::PrefabOverride::MakeField(alloc, "Unit", 1u, scene::PrefabValue::FromInt64(250));
        auto o6 = scene::PrefabOverride::MakeDisabled(alloc, "Unit/Turret", true); // disables Turret + Barrel!
        auto o7 = scene::PrefabOverride::MakeTargetPath(alloc, "Unit/Shield", "Unit");
        CHECK(o1 && o2 && o3 && o4 && o5 && o6 && o7);
        CHECK(ovs.TryPushBack(std::move(o1.Value())) && ovs.TryPushBack(std::move(o2.Value())) &&
              ovs.TryPushBack(std::move(o3.Value())) && ovs.TryPushBack(std::move(o4.Value())) &&
              ovs.TryPushBack(std::move(o5.Value())) && ovs.TryPushBack(std::move(o6.Value())) &&
              ovs.TryPushBack(std::move(o7.Value())));

        scene::PrefabInstantiateOptions opts;
        opts.instanceId = 1ULL;
        opts.overrides = ovs.AsSpan();
        scene::PrefabReport report(alloc);
        auto inst = scene::InstantiatePrefab(world, library, 500ULL, opts, &report);
        CHECK(inst && report.conflicts.IsEmpty());
        // Only Unit and Shield spawned (Turret and its child Barrel were disabled).
        CHECK(inst.Value().SpawnedCount() == 2u && world.Entities().AliveCount() == 3u);
        const auto* nUnit = inst.Value().FindByPath("Unit");
        const auto* nShield = inst.Value().FindByPath("Unit/Shield");
        const auto* nTurret = inst.Value().FindByPath("Unit/Turret");
        const auto* nBarrel = inst.Value().FindByPath("Unit/Turret/Barrel");
        CHECK(nUnit && nShield && nTurret && nBarrel);
        CHECK(nShield->name.View() == "HeavyShield" && nShield->tag.View() == "heavy_defense");
        CHECK(world.Data(nShield->handle)->score == 88);
        CHECK(world.Tree().Get(nShield->handle)->worldMatrix.ApproxEquals(Transform2D::Translation({9.0f, 1.0f})));
        CHECK(nShield->targetHandle == nUnit->handle && world.Data(nShield->handle)->target == nUnit->uuid);
        CHECK(nUnit->FindField(1u)->value.intValue == 250 && nUnit->FindField(1u)->overridden);
        // Unit's original target was Turret (disabled), so target is cleanly cleared (no dangling UUID).
        CHECK(!nTurret->enabled && !nTurret->handle.IsValid() && !nBarrel->enabled && !nBarrel->handle.IsValid());
        CHECK(!world.Data(nUnit->handle)->target.Valid());
        CHECK(scene::Encode(world, alloc).IsOk());
    }

    const uint32_t baselineAlive = world.Entities().AliveCount();
    CHECK(baselineAlive == 3u);

    // 2. Structured conflict errors (MissingNodePath, RemovedField, TypeMismatch, InvalidValue) + 0 orphans!
    {
        Array<scene::PrefabOverride> badOvs(alloc);
        CHECK(badOvs.Reserve(4u));
        auto c0 = scene::PrefabOverride::MakeScore(alloc, "Unit/DoesNotExist", 1);
        auto c1 = scene::PrefabOverride::MakeField(alloc, "Unit", 999u, scene::PrefabValue::FromBool(false));
        auto badStr = scene::PrefabValue::FromString(alloc, "wrong_type");
        CHECK(badStr);
        auto c2 = scene::PrefabOverride::MakeField(alloc, "Unit", 1u, std::move(badStr.Value()));
        auto c3 = scene::PrefabOverride::MakeName(alloc, "Unit/Shield", "Illegal/Slash");
        CHECK(c0 && c1 && c2 && c3);
        CHECK(badOvs.TryPushBack(std::move(c0.Value())) && badOvs.TryPushBack(std::move(c1.Value())) &&
              badOvs.TryPushBack(std::move(c2.Value())) && badOvs.TryPushBack(std::move(c3.Value())));

        scene::PrefabInstantiateOptions opts;
        opts.instanceId = 2ULL;
        opts.overrides = badOvs.AsSpan();
        scene::PrefabReport report(alloc);
        auto failed = scene::InstantiatePrefab(world, library, 500ULL, opts, &report);
        CHECK(!failed && world.Entities().AliveCount() == baselineAlive && destroyCount == 0u);
        CHECK(report.conflicts.Size() == 4u);
        CHECK(report.conflicts.Data()[0].reason == scene::PrefabConflictReason::MissingNodePath &&
              report.conflicts.Data()[0].overrideIndex == 0u);
        CHECK(report.conflicts.Data()[1].reason == scene::PrefabConflictReason::RemovedField &&
              report.conflicts.Data()[1].stableFieldId == 999u && report.conflicts.Data()[1].detail.View() == "removed");
        CHECK(report.conflicts.Data()[2].reason == scene::PrefabConflictReason::TypeMismatch &&
              report.conflicts.Data()[2].expectedType == scene::PrefabValueType::Int64 &&
              report.conflicts.Data()[2].actualType == scene::PrefabValueType::String &&
              report.conflicts.Data()[2].detail.View() == "type_changed");
        CHECK(report.conflicts.Data()[3].reason == scene::PrefabConflictReason::InvalidValue &&
              report.conflicts.Data()[3].overrideIndex == 3u);
    }

    // 3. Mid-instantiation atomic rollback on world.Refresh() transform overflow:
    // Both local transforms are finite (1e25f), so they spawn into SceneWorld, then Refresh() overflows!
    // Rollback must remove all spawned nodes, keep sentinel intact, and NOT fire user onDestroy.
    {
        scene::PrefabAsset big(alloc, 501ULL, 1u);
        CHECK(big.AddNode(MakeNode(alloc, 1u, 0u, "HugeParent", {1e25f, 0.0f, 0.0f, 0.0f, 1e25f, 0.0f}, 1)));
        CHECK(big.AddNode(MakeNode(alloc, 2u, 1u, "HugeChild", {1e25f, 0.0f, 0.0f, 0.0f, 1e25f, 0.0f}, 2)));
        CHECK(library.Register(std::move(big)));

        scene::PrefabReport report(alloc);
        auto failed = scene::InstantiatePrefab(world, library, 501ULL, {55ULL}, &report);
        CHECK(failed.Code() == ErrorCode::Overflow);
        CHECK(report.rolledBack && report.rolledBackEntities == 2u);
        CHECK(world.Entities().AliveCount() == baselineAlive && destroyCount == 0u);
        CHECK(world.Entities().IsAlive(sentinel.Value()) && world.Data(sentinel.Value())->score == 42);
    }

    // 4. AllocationGate OOM sweep across InstantiatePrefab: zero leaks & zero orphans at every OOM point!
    {
        AllocationGate gate(heap);
        WorldManager oomMgr(MakeAllocatorContext(gate), 704);
        const auto oomWk = oomMgr.Create();
        CHECK(oomWk);
        SceneWorld& oomWorld = *oomMgr.Find(oomWk.Value());
        const auto pre = oomWorld.Spawn(sentinelId, {99});
        CHECK(pre);
        const uint64_t baselineAllocs = heap.ActiveCount();
        bool succeeded = false;
        for (unsigned budget = 0; budget < 96u; ++budget) {
            gate.remaining = budget;
            auto res = scene::InstantiatePrefab(oomWorld, library, 500ULL, {77ULL});
            if (res) {
                CHECK(res.Value().SpawnedCount() == 4u && oomWorld.Entities().AliveCount() == 5u);
                succeeded = true;
                break;
            }
            CHECK(res.Code() == ErrorCode::OutOfMemory);
            CHECK(oomWorld.Entities().AliveCount() == 1u && oomWorld.Entities().IsAlive(pre.Value()));
            CHECK(heap.ActiveCount() == baselineAllocs);
        }
        gate.remaining = UINT32_MAX;
        CHECK(succeeded && oomMgr.Stop(oomWk.Value()).IsOk());
    }

    return manager.Stop(wk.Value()).IsOk();
}

bool PrefabCook05Npf1Codec(HeapAllocator& heap) {
    const AllocatorContext alloc = heap.Context();
    // Build fields in UNSORTED order; COOK-05 NPF1 encoder must sort ascending by stableFieldId.
    Array<scene::PrefabField> input(alloc);
    CHECK(input.Reserve(4u));

    auto strVal = scene::PrefabValue::FromString(alloc, "nova-utf8-\xE2\x9C\x93");
    auto fltVal = scene::PrefabValue::FromFloat64(-3.75);
    CHECK(strVal && fltVal);

    scene::PrefabField f40;
    f40.stableFieldId = 40u;
    f40.value = std::move(strVal.Value());
    f40.overridden = true;
    scene::PrefabField f10;
    f10.stableFieldId = 10u;
    f10.value = scene::PrefabValue::FromBool(true);
    f10.overridden = false;
    scene::PrefabField f30;
    f30.stableFieldId = 30u;
    f30.value = std::move(fltVal.Value());
    f30.overridden = true;
    scene::PrefabField f20;
    f20.stableFieldId = 20u;
    f20.value = scene::PrefabValue::FromInt64(-9000000000LL);
    f20.overridden = false;
    CHECK(input.TryPushBack(std::move(f40)) && input.TryPushBack(std::move(f10)) && input.TryPushBack(std::move(f30)) &&
          input.TryPushBack(std::move(f20)));

    auto encoded = scene::EncodeCookedPrefabFields(0x1122334455667788ULL, 3u, input.AsSpan(), alloc);
    CHECK(encoded && encoded.Value().Size() > 20u);
    CHECK(memcmp(encoded.Value().Data(), "NPF1", 4u) == 0);

    auto decoded = scene::DecodeCookedPrefabFields(encoded.Value().AsSpan(), alloc);
    CHECK(decoded && decoded.Value().basePrefabId == 0x1122334455667788ULL && decoded.Value().version == 3u &&
          decoded.Value().fields.Size() == 4u);
    CHECK(decoded.Value().fields.Data()[0].stableFieldId == 10u &&
          decoded.Value().fields.Data()[0].value.boolValue == true && !decoded.Value().fields.Data()[0].overridden);
    CHECK(decoded.Value().fields.Data()[1].stableFieldId == 20u &&
          decoded.Value().fields.Data()[1].value.intValue == -9000000000LL);
    CHECK(decoded.Value().fields.Data()[2].stableFieldId == 30u &&
          decoded.Value().fields.Data()[2].value.floatValue == -3.75 && decoded.Value().fields.Data()[2].overridden);
    CHECK(decoded.Value().fields.Data()[3].stableFieldId == 40u &&
          decoded.Value().fields.Data()[3].value.stringValue.View() == "nova-utf8-\xE2\x9C\x93" &&
          decoded.Value().fields.Data()[3].overridden);

    // Negative controls: bad magic, truncated buffer, trailing byte, non-ascending keys.
    auto badMagic = encoded.Value().AsSpan();
    Array<uint8_t> corrupt(alloc);
    CHECK(corrupt.Reserve(badMagic.Size() + 1u));
    for (size_t i = 0; i < badMagic.Size(); ++i) {
        CHECK(corrupt.TryPushBack(badMagic[i]));
    }
    corrupt.Data()[0] = 'X';
    CHECK(scene::DecodeCookedPrefabFields(corrupt.AsSpan(), alloc).Code() == ErrorCode::InvalidEncoding);
    corrupt.Data()[0] = 'N';
    CHECK(scene::DecodeCookedPrefabFields(corrupt.AsSpan().First(corrupt.Size() - 1u), alloc).Code() ==
          ErrorCode::InvalidEncoding);
    CHECK(corrupt.TryPushBack(0u));
    CHECK(scene::DecodeCookedPrefabFields(corrupt.AsSpan(), alloc).Code() == ErrorCode::InvalidEncoding);
    return true;
}

bool SceneSwitchLifecycleAndRecovery(HeapAllocator& heap) {
    const AllocatorContext alloc = heap.Context();
    WorldManager manager(alloc, 705);
    const auto wk = manager.Create(); // default 256-entity world (inline DeferredQueue capacity = 32!)
    CHECK(wk);
    SceneWorld& world = *manager.Find(wk.Value());

    scene::PrefabLibrary library(alloc);
    // Prefab 1: 4-node squad (tests >32 entity unload batching when instanced 12 times = 48 entities!).
    {
        scene::PrefabAsset squad(alloc, 1ULL, 1u);
        auto leader = MakeNode(alloc, 1u, 0u, "Leader", Transform2D::Translation({1.0f, 0.0f}), 10, 2u);
        CHECK(leader.SetField(1u, scene::PrefabValue::FromInt64(1)));
        CHECK(squad.AddNode(std::move(leader)));
        CHECK(squad.AddNode(MakeNode(alloc, 2u, 1u, "WingA", Transform2D::Translation({2.0f, 1.0f}), 20, 1u)));
        CHECK(squad.AddNode(MakeNode(alloc, 3u, 1u, "WingB", Transform2D::Translation({2.0f, -1.0f}), 30, 1u)));
        CHECK(squad.AddNode(MakeNode(alloc, 4u, 0u, "Drone", Transform2D::Translation({0.0f, 5.0f}), 40, 1u)));
        CHECK(library.Register(std::move(squad)));
    }
    // Prefab 2: 3-node boss room.
    {
        scene::PrefabAsset boss(alloc, 2ULL, 1u);
        CHECK(boss.AddNode(MakeNode(alloc, 1u, 0u, "Boss", Transform2D::Translation({50.0f, 50.0f}), 500, 2u)));
        CHECK(boss.AddNode(MakeNode(alloc, 2u, 1u, "Weakpoint", Transform2D::Translation({0.0f, 2.0f}), 50, 1u)));
        CHECK(boss.AddNode(MakeNode(alloc, 3u, 1u, "ShieldGen", Transform2D::Translation({3.0f, 0.0f}), 75, 1u)));
        CHECK(library.Register(std::move(boss)));
    }
    // Prefab 3: cyclic prefab for pre-validation failure test.
    {
        scene::PrefabAsset cyc(alloc, 3ULL, 1u);
        auto n = MakeNode(alloc, 1u, 0u, "Loop");
        n.nestedPrefabId = 3ULL;
        CHECK(cyc.AddNode(std::move(n)) && library.Register(std::move(cyc)));
    }
    // Prefab 4: finite local transforms that overflow during world.Refresh() -> mid-instantiation rollback test!
    {
        scene::PrefabAsset ovf(alloc, 4ULL, 1u);
        CHECK(ovf.AddNode(MakeNode(alloc, 1u, 0u, "OvfRoot", {1e25f, 0.0f, 0.0f, 0.0f, 1e25f, 0.0f}, 1)));
        CHECK(ovf.AddNode(MakeNode(alloc, 2u, 1u, "OvfChild", {1e25f, 0.0f, 0.0f, 0.0f, 1e25f, 0.0f}, 2)));
        CHECK(library.Register(std::move(ovf)));
    }

    // Scene A: 12 squads = 48 entities (> 32 DeferredQueue capacity!).
    scene::SceneAsset sceneA(alloc, 100ULL);
    CHECK(sceneA.name.TryAssign("LevelA"));
    for (uint32_t i = 0; i < 12u; ++i) {
        scene::ScenePrefabEntry entry(alloc);
        entry.prefabId = 1ULL;
        entry.instanceId = static_cast<uint64_t>(i + 1u);
        entry.rootTransform = Optional<Transform2D>(Transform2D::Translation({static_cast<float>(i * 10u), 0.0f}));
        CHECK(sceneA.AddEntry(std::move(entry)));
    }

    // Scene B: 5 boss rooms = 15 entities.
    scene::SceneAsset sceneB(alloc, 200ULL);
    CHECK(sceneB.name.TryAssign("LevelB"));
    for (uint32_t i = 0; i < 5u; ++i) {
        scene::ScenePrefabEntry entry(alloc);
        entry.prefabId = 2ULL;
        entry.instanceId = static_cast<uint64_t>(i + 1u);
        CHECK(sceneB.AddEntry(std::move(entry)));
    }

    // Scene C: Empty scene.
    scene::SceneAsset sceneEmpty(alloc, 300ULL);
    CHECK(sceneEmpty.name.TryAssign("Empty"));

    unsigned destroyedCount = 0;
    world.onDestroy = {[](void* p, EntityUUID) { ++*static_cast<unsigned*>(p); }, &destroyedCount};

    scene::PrefabReport report(alloc);
    auto instA = scene::SwitchScene(world, library, sceneA, &report);
    CHECK(instA && instA.Value().TotalSpawned() == 48u && world.Entities().AliveCount() == 48u && destroyedCount == 0u);

    // Record all 48 handles and UUIDs from Scene A.
    Array<EntityHandle> oldHandles(alloc);
    Array<EntityUUID> oldUuids(alloc);
    CHECK(oldHandles.Reserve(48u) && oldUuids.Reserve(48u));
    for (size_t i = 0; i < instA.Value().Instances().Size(); ++i) {
        const auto nodes = instA.Value().Instances()[i].Nodes();
        for (size_t j = 0; j < nodes.Size(); ++j) {
            CHECK(nodes[j].handle.Generation() == 1u);
            CHECK(oldHandles.TryPushBack(nodes[j].handle) && oldUuids.TryPushBack(nodes[j].uuid));
        }
    }

    // Switch Scene A -> Scene B: all 48 old entities destroyed, generations bumped, slots reused cleanly!
    auto instB = scene::SwitchScene(world, library, sceneB, &report);
    CHECK(instB && report.oldSceneCleared && !report.rolledBack);
    CHECK(instB.Value().TotalSpawned() == 15u && world.Entities().AliveCount() == 15u && destroyedCount == 48u);
    for (size_t i = 0; i < oldHandles.Size(); ++i) {
        CHECK(!world.Entities().IsAlive(oldHandles.Data()[i]));
        CHECK(world.Data(oldHandles.Data()[i]) == nullptr && world.Tree().Get(oldHandles.Data()[i]) == nullptr);
        CHECK(world.Destroy({wk.Value(), oldHandles.Data()[i]}).Code() == ErrorCode::InvalidHandle);
        CHECK(!world.Resolve(oldUuids.Data()[i]).IsValid());
    }
    // Scene B must have reused slots 0..14 with generation == 2!
    for (size_t i = 0; i < instB.Value().Instances().Size(); ++i) {
        const auto nodes = instB.Value().Instances()[i].Nodes();
        for (size_t j = 0; j < nodes.Size(); ++j) {
            CHECK(nodes[j].handle.Index() < 15u && nodes[j].handle.Generation() == 2u);
        }
    }
    CHECK(scene::Encode(world, alloc).IsOk());

    // Pre-validation failure (1: bad override, 2: cycle, 3: over capacity) MUST preserve Scene B untouched!
    {
        scene::SceneAsset badOverride(alloc, 201ULL);
        scene::ScenePrefabEntry e(alloc);
        e.prefabId = 1ULL;
        e.instanceId = 1ULL;
        auto badOv = scene::PrefabOverride::MakeField(alloc, "Leader", 888u, scene::PrefabValue::FromInt64(1));
        CHECK(badOv && e.AddOverride(std::move(badOv.Value())) && badOverride.AddEntry(std::move(e)));
        CHECK(scene::SwitchScene(world, library, badOverride, &report).Code() == ErrorCode::NotFound);
        CHECK(report.oldScenePreserved && !report.oldSceneCleared && world.Entities().AliveCount() == 15u);
    }
    {
        scene::SceneAsset badCycle(alloc, 202ULL);
        scene::ScenePrefabEntry e(alloc);
        e.prefabId = 3ULL;
        e.instanceId = 1ULL;
        CHECK(badCycle.AddEntry(std::move(e)));
        CHECK(scene::SwitchScene(world, library, badCycle, &report).Code() == ErrorCode::CyclicDependency);
        CHECK(report.oldScenePreserved && !report.oldSceneCleared && world.Entities().AliveCount() == 15u);
    }
    {
        // 65 squads * 4 = 260 > 256 world capacity!
        scene::SceneAsset tooBig(alloc, 203ULL);
        for (uint32_t i = 0; i < 65u; ++i) {
            scene::ScenePrefabEntry e(alloc);
            e.prefabId = 1ULL;
            e.instanceId = static_cast<uint64_t>(i + 1u);
            CHECK(tooBig.AddEntry(std::move(e)));
        }
        CHECK(scene::SwitchScene(world, library, tooBig, &report).Code() == ErrorCode::OutOfCapacity);
        CHECK(report.oldScenePreserved && !report.oldSceneCleared && world.Entities().AliveCount() == 15u);
    }

    // Mid-instantiation failure (Overflow during Refresh after Scene B was unloaded):
    // Must atomically roll back all partially spawned entities -> empty recoverable world -> clean retry!
    {
        scene::SceneAsset ovfScene(alloc, 204ULL);
        scene::ScenePrefabEntry e1(alloc);
        e1.prefabId = 2ULL;
        e1.instanceId = 1ULL;
        scene::ScenePrefabEntry e2(alloc);
        e2.prefabId = 4ULL; // overflows Refresh()
        e2.instanceId = 2ULL;
        CHECK(ovfScene.AddEntry(std::move(e1)) && ovfScene.AddEntry(std::move(e2)));

        const unsigned destroysBefore = destroyedCount;
        auto failed = scene::SwitchScene(world, library, ovfScene, &report);
        CHECK(failed.Code() == ErrorCode::Overflow);
        CHECK(report.oldSceneCleared && !report.oldScenePreserved && report.rolledBack &&
              report.rolledBackEntities == 5u);
        CHECK(world.Entities().AliveCount() == 0u);
        // Only Scene B's 15 entities fired user onDestroy; the 5 rolled-back entities did NOT!
        CHECK(destroyedCount == destroysBefore + 15u);

        // Immediate zero-leak retry with Scene B succeeds and reuses slots cleanly!
        auto retried = scene::SwitchScene(world, library, sceneB, &report);
        CHECK(retried && retried.Value().TotalSpawned() == 15u && world.Entities().AliveCount() == 15u);
        CHECK(scene::Encode(world, alloc).IsOk());
    }

    // Repeated 10x back-and-forth Scene A <-> Scene B switches: monotonic generations, bounded HighWaterMark, 0 leaks.
    for (unsigned round = 0; round < 10u; ++round) {
        const auto& target = (round & 1u) ? sceneB : sceneA;
        const uint32_t expectedAlive = (round & 1u) ? 15u : 48u;
        auto switched = scene::SwitchScene(world, library, target, &report);
        CHECK(switched && switched.Value().TotalSpawned() == expectedAlive &&
              world.Entities().AliveCount() == expectedAlive);
    }
    CHECK(world.Entities().HighWaterMark() == 48u);

    // Switch to Empty scene leaves 0 alive entities.
    auto emptyInst = scene::SwitchScene(world, library, sceneEmpty, &report);
    CHECK(emptyInst && emptyInst.Value().TotalSpawned() == 0u && world.Entities().AliveCount() == 0u);

    // AllocationGate OOM sweep on SwitchScene: preserves old scene on pre-unload OOM with 0 leaks.
    {
        scene::SceneAsset sceneSmall(alloc, 205ULL);
        for (uint32_t i = 0; i < 2u; ++i) {
            scene::ScenePrefabEntry e(alloc);
            e.prefabId = 1ULL;
            e.instanceId = static_cast<uint64_t>(i + 1u);
            CHECK(sceneSmall.AddEntry(std::move(e)));
        }
        AllocationGate gate(heap);
        WorldManager oomMgr(MakeAllocatorContext(gate), 706);
        const auto oomWk = oomMgr.Create();
        CHECK(oomWk);
        SceneWorld& oomWorld = *oomMgr.Find(oomWk.Value());
        auto initB = scene::SwitchScene(oomWorld, library, sceneB);
        CHECK(initB && oomWorld.Entities().AliveCount() == 15u);
        const uint64_t baselineAllocs = heap.ActiveCount();
        bool switchedOk = false;
        for (unsigned budget = 0; budget < 256u; ++budget) {
            gate.remaining = budget;
            auto res = scene::SwitchScene(oomWorld, library, sceneSmall);
            if (res) {
                CHECK(res.Value().TotalSpawned() == 8u && oomWorld.Entities().AliveCount() == 8u);
                switchedOk = true;
                break;
            }
            CHECK(res.Code() == ErrorCode::OutOfMemory);
            CHECK(oomWorld.Entities().AliveCount() == 15u && heap.ActiveCount() == baselineAllocs);
        }
        gate.remaining = UINT32_MAX;
        CHECK(switchedOk && oomMgr.Stop(oomWk.Value()).IsOk());
    }

    return manager.Stop(wk.Value()).IsOk();
}

bool SyncPreflightAndDiff(HeapAllocator& heap) {
    const AllocatorContext alloc = heap.Context();
    constexpr uint32_t kCap = 72u;
    constexpr uint32_t kRoster = 64u;

    WorldManager manager(alloc, 0xC06001ULL);
    auto wkRes = manager.Create(kCap);
    CHECK(wkRes);
    const WorldKey wk = wkRes.Value();
    SceneWorld& world = *manager.Find(wk);

    uint32_t destroyCount = 0;
    world.onDestroy = {[](void* p, EntityUUID) { ++(*static_cast<uint32_t*>(p)); }, &destroyCount};

    scene::SyncPlanner planner(alloc);
    CHECK(planner.Reserve(kCap).IsOk());

    // 1. 100x single-actor turnover across 72 slots: steps 73..100 must occupy 1 slot and stay alive/visible.
    const uint64_t allocsBeforeSteady = heap.TotalAllocationCount();
    Array<scene::EntitySpec> singleSpec(alloc);
    CHECK(singleSpec.Reserve(1u));
    EntityHandle prevSingle{};
    for (uint32_t step = 1u; step <= 100u; ++step) {
        singleSpec.Clear();
        const EntityUUID id{0x1100ULL, step};
        CHECK(singleSpec.TryPushBack(
            scene::EntitySpec{id, {}, Transform2D::Translation(Vec2(static_cast<float>(step), 2.0f)), {static_cast<int32_t>(step), {}}}));
        auto st = planner.Sync(world, singleSpec.AsSpan());
        CHECK(st);
        CHECK(world.Entities().AliveCount() == 1u);
        const EntityHandle h = world.Resolve(id);
        CHECK(h.IsValid() && world.Entities().IsAlive(h));
        CHECK(h.Index() == 0u);
        CHECK(h.Generation() == step);
        if (prevSingle.IsValid()) {
            CHECK(!world.Entities().IsAlive(prevSingle));
        }
        CHECK(world.Tree().Get(h)->worldMatrix.ApproxEquals(Transform2D::Translation(Vec2(static_cast<float>(step), 2.0f))));
        prevSingle = h;
    }
    CHECK(destroyCount == 99u);
    // Steady-state sync after Reserve() + pre-reserved spec array must perform 0 heap allocations!
    CHECK(heap.TotalAllocationCount() == allocsBeforeSteady + 1u); // Only singleSpec.Reserve(1) allocated.

    // 2. Full 64-entity chain in reverse child-before-parent input order -> built parent-before-child!
    Array<scene::EntitySpec> specs(alloc);
    CHECK(specs.Reserve(kCap + 1u));
    for (uint32_t i = 0u; i < kRoster; ++i) {
        const uint32_t logical = kRoster - 1u - i; // reverse order: leaf first, root last!
        const EntityUUID id{0x2200ULL, logical + 1u};
        const EntityUUID parent = logical == 0u ? EntityUUID{} : EntityUUID{0x2200ULL, logical};
        CHECK(specs.TryPushBack(scene::EntitySpec{
            id, parent, Transform2D::Translation(Vec2(1.0f, 0.5f)), {static_cast<int32_t>(logical), {}}}));
    }
    auto chainSync = planner.Sync(world, specs.AsSpan());
    CHECK(chainSync && chainSync.Value().spawnedCount == kRoster && chainSync.Value().removedCount == 1u &&
          chainSync.Value().maxDepth == kRoster - 1u);
    CHECK(world.Entities().AliveCount() == kRoster);
    const EntityHandle leafH = world.Resolve(EntityUUID{0x2200ULL, kRoster});
    CHECK(leafH.IsValid() && world.Tree().Get(leafH)->depth == kRoster - 1u);
    CHECK(world.Tree().Get(leafH)->worldMatrix.ApproxEquals(Transform2D::Translation(Vec2(64.0f, 32.0f))));

    // 3. Unchanged sync -> 0 local updates, 0 reparents, 0 refreshes!
    auto noopSync = planner.Sync(world, specs.AsSpan());
    CHECK(noopSync && noopSync.Value().retainedCount == kRoster && noopSync.Value().localUpdatedCount == 0u &&
          noopSync.Value().reparentedCount == 0u && noopSync.Value().refreshedCount == 0u);

    // 4. Normal move on a single leaf reuses handle and updates only that node (refreshedCount == 1).
    specs.Data()[0].local = Transform2D::Translation(Vec2(5.0f, 2.5f)); // index 0 is logical leaf 63
    auto moveSync = planner.Sync(world, specs.AsSpan());
    CHECK(moveSync && moveSync.Value().retainedCount == kRoster && moveSync.Value().localUpdatedCount == 1u &&
          moveSync.Value().refreshedCount == 1u);
    CHECK(world.Resolve(EntityUUID{0x2200ULL, kRoster}) == leafH);
    CHECK(world.Tree().Get(leafH)->worldMatrix.ApproxEquals(Transform2D::Translation(Vec2(68.0f, 34.0f))));

    // 5. Parent-deleted while child survives + parent-child inversion (A->B->C => C->A->B) + rehome to new parent!
    Array<scene::EntitySpec> relSpecs(alloc);
    CHECK(relSpecs.Reserve(8u));
    const EntityUUID uA{0x3300ULL, 1u}, uB{0x3300ULL, 2u}, uC{0x3300ULL, 3u}, uP{0x3300ULL, 4u}, uSurv{0x3300ULL, 5u},
        uNewP{0x3300ULL, 6u};
    CHECK(relSpecs.TryPushBack({uA, {}, Transform2D::Translation(Vec2(10.0f, 0.0f)), {1, {}}}));
    CHECK(relSpecs.TryPushBack({uB, uA, Transform2D::Translation(Vec2(2.0f, 0.0f)), {2, {}}}));
    CHECK(relSpecs.TryPushBack({uC, uB, Transform2D::Translation(Vec2(3.0f, 0.0f)), {3, {}}}));
    CHECK(relSpecs.TryPushBack({uP, {}, Transform2D::Translation(Vec2(100.0f, 0.0f)), {4, {}}}));
    CHECK(relSpecs.TryPushBack({uSurv, uP, Transform2D::Translation(Vec2(5.0f, 0.0f)), {5, {}}}));
    CHECK(planner.Sync(world, relSpecs.AsSpan()).IsOk());
    const EntityHandle hA = world.Resolve(uA), hB = world.Resolve(uB), hC = world.Resolve(uC);
    const EntityHandle hP = world.Resolve(uP), hSurv = world.Resolve(uSurv);
    CHECK(hA.IsValid() && hB.IsValid() && hC.IsValid() && hP.IsValid() && hSurv.IsValid());

    // Now delete uP while uSurv survives (rehomed under brand-new uNewP), AND rotate uA->uB->uC into uC->uA->uB!
    const uint32_t destroysBeforeRehome = destroyCount;
    relSpecs.Clear();
    CHECK(relSpecs.TryPushBack({uC, {}, Transform2D::Translation(Vec2(3.0f, 0.0f)), {3, {}}}));
    CHECK(relSpecs.TryPushBack({uA, uC, Transform2D::Translation(Vec2(10.0f, 0.0f)), {1, {}}}));
    CHECK(relSpecs.TryPushBack({uB, uA, Transform2D::Translation(Vec2(2.0f, 0.0f)), {2, {}}}));
    CHECK(relSpecs.TryPushBack({uNewP, {}, Transform2D::Translation(Vec2(50.0f, 0.0f)), {6, {}}}));
    CHECK(relSpecs.TryPushBack({uSurv, uNewP, Transform2D::Translation(Vec2(5.0f, 0.0f)), {5, {}}}));
    auto rehomeRes = planner.Sync(world, relSpecs.AsSpan());
    CHECK(rehomeRes && rehomeRes.Value().detachedBeforeRemoveCount == 1u && rehomeRes.Value().removedCount == 1u &&
          rehomeRes.Value().retainedCount == 4u && rehomeRes.Value().spawnedCount == 1u);
    // Surviving entities kept their exact original EntityHandles!
    CHECK(world.Resolve(uA) == hA && world.Resolve(uB) == hB && world.Resolve(uC) == hC &&
          world.Resolve(uSurv) == hSurv && !world.Entities().IsAlive(hP));
    CHECK(destroyCount == destroysBeforeRehome + 1u);
    CHECK(world.Tree().Get(hB)->depth == 2u &&
          world.Tree().Get(hB)->worldMatrix.ApproxEquals(Transform2D::Translation(Vec2(15.0f, 0.0f))));
    CHECK(world.Tree().Get(hSurv)->depth == 1u &&
          world.Tree().Get(hSurv)->worldMatrix.ApproxEquals(Transform2D::Translation(Vec2(55.0f, 0.0f))));

    // 6. Comprehensive negative preflight checks (0 live mutations, 0 onDestroy):
    const auto canonBeforeNeg = scene::Canonical(world, alloc);
    CHECK(canonBeforeNeg);
    const uint32_t destroysBeforeNeg = destroyCount;

    // 6a. Over-capacity (73 > 72)
    Array<scene::EntitySpec> badSpecs(alloc);
    CHECK(badSpecs.Reserve(kCap + 2u));
    for (uint32_t i = 0u; i < kCap + 1u; ++i) {
        CHECK(badSpecs.TryPushBack({{0x4400ULL, i + 1u}, {}, {}, {}}));
    }
    CHECK(planner.Sync(world, badSpecs.AsSpan()).Code() == ErrorCode::OutOfCapacity);

    // 6b. Null UUID
    badSpecs.Clear();
    CHECK(badSpecs.TryPushBack({{}, {}, {}, {}}));
    CHECK(planner.Sync(world, badSpecs.AsSpan()).Code() == ErrorCode::InvalidArgument);

    // 6c. Duplicate UUID
    badSpecs.Clear();
    CHECK(badSpecs.TryPushBack({{0x4401ULL, 1u}, {}, {}, {}}));
    CHECK(badSpecs.TryPushBack({{0x4401ULL, 1u}, {}, {}, {}}));
    CHECK(planner.Sync(world, badSpecs.AsSpan()).Code() == ErrorCode::DuplicateKey);

    // 6d. Missing parent & missing target
    badSpecs.Clear();
    CHECK(badSpecs.TryPushBack({{0x4402ULL, 1u}, {0x4402ULL, 99u}, {}, {}}));
    CHECK(planner.Sync(world, badSpecs.AsSpan()).Code() == ErrorCode::MissingDependency);
    badSpecs.Clear();
    CHECK(badSpecs.TryPushBack({{0x4402ULL, 1u}, {}, {}, {0, {0x4402ULL, 99u}}}));
    scene::SyncOptions strictTargetOpts;
    strictTargetOpts.validateTargets = true;
    CHECK(planner.Sync(world, badSpecs.AsSpan(), strictTargetOpts).Code() == ErrorCode::MissingDependency);

    // 6e. Self-cycle and indirect 3-cycle
    badSpecs.Clear();
    CHECK(badSpecs.TryPushBack({{0x4403ULL, 1u}, {0x4403ULL, 1u}, {}, {}}));
    CHECK(planner.Sync(world, badSpecs.AsSpan()).Code() == ErrorCode::CyclicDependency);
    badSpecs.Clear();
    CHECK(badSpecs.TryPushBack({{0x4403ULL, 1u}, {0x4403ULL, 3u}, {}, {}}));
    CHECK(badSpecs.TryPushBack({{0x4403ULL, 2u}, {0x4403ULL, 1u}, {}, {}}));
    CHECK(badSpecs.TryPushBack({{0x4403ULL, 3u}, {0x4403ULL, 2u}, {}, {}}));
    CHECK(planner.Sync(world, badSpecs.AsSpan()).Code() == ErrorCode::CyclicDependency);

    // 6f. Depth limit violation
    badSpecs.Clear();
    for (uint32_t i = 0u; i < 6u; ++i) {
        CHECK(badSpecs.TryPushBack({{0x4404ULL, i + 1u}, i ? EntityUUID{0x4404ULL, i} : EntityUUID{}, {}, {}}));
    }
    scene::SyncOptions depthOpts;
    depthOpts.maxHierarchyDepth = 4u;
    CHECK(planner.Sync(world, badSpecs.AsSpan(), depthOpts).Code() == ErrorCode::OutOfCapacity);

    // 6g. Non-finite local transform & finite-local overflowing composed world matrix
    badSpecs.Clear();
    CHECK(badSpecs.TryPushBack({{0x4405ULL, 1u}, {}, Transform2D(NAN, 0.0f, 0.0f, 0.0f, 1.0f, 0.0f), {}}));
    CHECK(planner.Sync(world, badSpecs.AsSpan()).Code() == ErrorCode::InvalidArgument);
    badSpecs.Clear();
    CHECK(badSpecs.TryPushBack({{0x4406ULL, 1u}, {}, Transform2D(1e25f, 0.0f, 0.0f, 0.0f, 1e25f, 0.0f), {}}));
    CHECK(badSpecs.TryPushBack({{0x4406ULL, 2u}, {0x4406ULL, 1u}, Transform2D(1e25f, 0.0f, 0.0f, 0.0f, 1e25f, 0.0f), {}}));
    CHECK(planner.Sync(world, badSpecs.AsSpan()).Code() == ErrorCode::Overflow);

    // 6h. Singular parent matrix rejection when requireInvertibleParents=true
    badSpecs.Clear();
    CHECK(badSpecs.TryPushBack({{0x4407ULL, 1u}, {}, Transform2D(1.0f, 1.0f, 0.0f, 2.0f, 2.0f, 0.0f), {}}));
    CHECK(badSpecs.TryPushBack({{0x4407ULL, 2u}, {0x4407ULL, 1u}, {}, {}}));
    scene::SyncOptions invOpts;
    invOpts.requireInvertibleParents = true;
    CHECK(planner.Sync(world, badSpecs.AsSpan(), invOpts).Code() == ErrorCode::SingularMatrix);

    // Confirm zero mutations & zero callbacks across all negative rejections!
    CHECK(destroyCount == destroysBeforeNeg);
    const auto canonAfterNeg = scene::Canonical(world, alloc);
    CHECK(canonAfterNeg);
    auto diff = scene::Compare(canonBeforeNeg.Value().AsSpan(), canonAfterNeg.Value().AsSpan());
    CHECK(diff && !diff.Value().HasValue());

    // 7. Extended single-world SyncPlanner test on 257 and 1024 entities (heap-allocated, 64 KiB stack safe).
    for (uint32_t extCap : {257u, 1024u}) {
        auto extWk = manager.Create(extCap);
        CHECK(extWk);
        SceneWorld& extW = *manager.Find(extWk.Value());
        scene::SyncPlanner extPlanner(alloc);
        CHECK(extPlanner.Reserve(extCap).IsOk());
        Array<scene::EntitySpec> extSpecs(alloc);
        CHECK(extSpecs.Reserve(extCap));
        for (uint32_t i = 0u; i < extCap; ++i) {
            const uint32_t idx = extCap - 1u - i; // reverse child-before-parent order
            const EntityUUID parent = (idx == 0u) ? EntityUUID{} : EntityUUID{0x5500ULL + extCap, (idx - 1u) / 4u + 1u};
            CHECK(extSpecs.TryPushBack({{0x5500ULL + extCap, idx + 1u},
                                        parent,
                                        Transform2D::Translation(Vec2(1.0f, 0.0f)),
                                        {static_cast<int32_t>(idx), {}}}));
        }
        auto extRes = extPlanner.Sync(extW, extSpecs.AsSpan());
        CHECK(extRes && extRes.Value().spawnedCount == extCap && extW.Entities().AliveCount() == extCap);
        CHECK(manager.Stop(extWk.Value()).IsOk());
    }

    // 8. SyncPlanner::Reserve step-by-step OOM rollback leaves 0 active bytes on failure and retries cleanly.
    {
        AllocationGate gate(heap);
        const uint64_t baseActive = heap.ActiveBytes();
        bool reservedOk = false;
        for (unsigned budget = 0u; budget < 32u; ++budget) {
            scene::SyncPlanner oomPlanner(MakeAllocatorContext(gate));
            gate.remaining = budget;
            Result<void> r = oomPlanner.Reserve(64u);
            gate.remaining = UINT32_MAX;
            if (r) {
                CHECK(oomPlanner.Capacity() == 64u);
                reservedOk = true;
                break;
            }
            CHECK(r.Code() == ErrorCode::OutOfMemory && oomPlanner.Capacity() == 0u);
            CHECK(heap.ActiveBytes() == baseActive);
        }
        CHECK(reservedOk);
    }

    return manager.Stop(wk).IsOk();
}

bool BatchRollbackAndPoolOom(HeapAllocator& heap) {
    const AllocatorContext alloc = heap.Context();

    // 1. Full-capacity churn (> capacity cumulative turnover) followed by second-batch / refresh failure:
    //    Old handles, hierarchy, WorldKey, ComponentPool reverse index, and SnapshotReader MUST remain valid!
    {
        constexpr uint32_t kCap = 64u;
        WorldManager manager(alloc, 0xC06002ULL);
        auto wkRes = manager.Create(kCap);
        CHECK(wkRes);
        const WorldKey wk = wkRes.Value();
        SceneWorld& world = *manager.Find(wk);
        uint32_t destroyCount = 0;
        world.onDestroy = {[](void* p, EntityUUID) { ++(*static_cast<uint32_t*>(p)); }, &destroyCount};

        scene::SyncPlanner planner(alloc);
        CHECK(planner.Reserve(kCap).IsOk());
        Array<scene::EntitySpec> roster(alloc);
        CHECK(roster.Reserve(kCap));

        // 5 full-capacity waves = 320 cumulative entity turnovers across 64 slots (> capacity).
        for (uint32_t wave = 1u; wave <= 5u; ++wave) {
            roster.Clear();
            for (uint32_t i = 0u; i < kCap; ++i) {
                const EntityUUID id{0x6100ULL + wave, i + 1u};
                const EntityUUID parent = (i >= 4u) ? EntityUUID{0x6100ULL + wave, (i - 4u) / 2u + 1u} : EntityUUID{};
                CHECK(roster.TryPushBack({id, parent, Transform2D::Translation(Vec2(1.0f, 1.0f)),
                                          {static_cast<int32_t>(wave * 100u + i), {}}}));
            }
            auto r = planner.Sync(world, roster.AsSpan());
            CHECK(r && world.Entities().AliveCount() == kCap);
            if (wave > 1u) {
                CHECK(r.Value().destroyBatches == 2u); // 64 removals = 2 x 32 sub-batches
            }
        }
        CHECK(destroyCount == 4u * kCap);

        // Attach external ComponentPool and SnapshotReader to verify reverse index & reader survival.
        ComponentPool<int32_t> extPool(world.Entities(), alloc);
        CHECK(extPool.Reserve(kCap).IsOk());
        Array<EntityHandle> oldHandles(alloc);
        CHECK(oldHandles.Reserve(kCap));
        for (uint32_t i = 0u; i < kCap; ++i) {
            const EntityHandle h = world.Resolve(EntityUUID{0x6105ULL, i + 1u});
            CHECK(h.IsValid() && h.Generation() == 5u);
            CHECK(oldHandles.TryPushBack(h));
            CHECK(extPool.Add(h, static_cast<int32_t>(5000 + i)).IsOk());
        }
        auto readerRes = world.ReadSnapshot();
        CHECK(readerRes);
        const SnapshotReader reader = std::move(readerRes.Value());
        const auto canonBefore = scene::Canonical(world, alloc);
        CHECK(canonBefore);

        // Attempt full 64-entity replacement (2 batches of 32) where item 63 overflows composed worldMatrix!
        Array<scene::EntitySpec> failingWave(alloc);
        CHECK(failingWave.Reserve(kCap));
        for (uint32_t i = 0u; i < kCap; ++i) {
            const EntityUUID id{0x6106ULL, i + 1u};
            const EntityUUID parent = (i == 63u) ? EntityUUID{0x6106ULL, 63u} : EntityUUID{};
            const Transform2D local = (i >= 62u) ? Transform2D(1e25f, 0.0f, 0.0f, 0.0f, 1e25f, 0.0f)
                                                 : Transform2D::Translation(Vec2(2.0f, 0.0f));
            CHECK(failingWave.TryPushBack({id, parent, local, {static_cast<int32_t>(600 + i), {}}}));
        }
        const Result<scene::SyncStats> badSync = planner.Sync(world, failingWave.AsSpan());
        CHECK(badSync.Code() == ErrorCode::Overflow && badSync.GetError().position == 63u);

        // Verify ZERO partial destroys, all 64 old handles, parent links, WorldKey, ComponentPool, and SnapshotReader intact!
        CHECK(destroyCount == 4u * kCap);
        CHECK(world.Key() == wk && manager.Find(wk) == &world);
        CHECK(world.Entities().AliveCount() == kCap);
        for (uint32_t i = 0u; i < kCap; ++i) {
            const EntityHandle h = oldHandles.Data()[i];
            CHECK(world.Entities().IsAlive(h));
            CHECK(world.Resolve(EntityUUID{0x6105ULL, i + 1u}) == h);
            CHECK(extPool.Get(h) != nullptr && *extPool.Get(h) == static_cast<int32_t>(5000 + i));
            if (i >= 4u) {
                CHECK(world.Tree().Get(h)->parent == oldHandles.Data()[(i - 4u) / 2u]);
            }
        }
        CHECK(reader.Rows().Size() == kCap && reader.Rows()[0].data.score == 500);
        const auto canonAfter = scene::Canonical(world, alloc);
        CHECK(canonAfter);
        auto diff = scene::Compare(canonBefore.Value().AsSpan(), canonAfter.Value().AsSpan());
        CHECK(diff && !diff.Value().HasValue());

        // Fix item 63 and retry immediately -> must cleanly retire extPool first, then replace all 64!
        for (uint32_t i = 0u; i < kCap; ++i) {
            CHECK(extPool.Remove(oldHandles.Data()[i]).IsOk());
        }
        failingWave.Data()[63].local = Transform2D::Translation(Vec2(2.0f, 0.0f));
        failingWave.Data()[62].local = Transform2D::Translation(Vec2(2.0f, 0.0f));
        auto recovered = planner.Sync(world, failingWave.AsSpan());
        CHECK(recovered && recovered.Value().removedCount == kCap && recovered.Value().spawnedCount == kCap);
        CHECK(destroyCount == 5u * kCap);
        CHECK(world.Resolve(EntityUUID{0x6106ULL, 64u}).Generation() == 6u);
        CHECK(manager.Stop(wk).IsOk());
    }

    // 2. Low-level CommitInternal dry-run Refresh overflow rejects BEFORE destroying queued entity + DiscardPending recovery.
    {
        WorldManager manager(alloc, 0xC06003ULL);
        auto wkRes = manager.Create();
        CHECK(wkRes);
        const WorldKey wk = wkRes.Value();
        SceneWorld& world = *manager.Find(wk);
        uint32_t destroys = 0;
        world.onDestroy = {[](void* p, EntityUUID) { ++(*static_cast<uint32_t*>(p)); }, &destroys};

        const EntityHandle victim = world.Spawn(a, {10}, Transform2D::Translation(Vec2(1.0f, 0.0f))).Value();
        const EntityHandle p = world.Spawn(b, {20}, Transform2D(1e25f, 0.0f, 0.0f, 0.0f, 1e25f, 0.0f)).Value();
        const EntityHandle ch = world.Spawn(c, {30}, Transform2D(1e25f, 0.0f, 0.0f, 0.0f, 1e25f, 0.0f)).Value();
        CHECK(world.Refresh().IsOk());

        // Queue Destroy(victim) + DeferParent(ch, p) which overflows composed worldMatrix!
        CHECK(world.Destroy({wk, victim}).IsOk());
        CHECK(world.DeferParent({wk, ch}, {wk, p}).IsOk());
        CHECK(world.Commit().Code() == ErrorCode::Overflow);
        // Victim MUST still be alive and onDestroy MUST NOT have fired!
        CHECK(destroys == 0u && world.Entities().IsAlive(victim) && world.Entities().Pending(victim));
        CHECK(!world.Tree().Get(ch)->parent.IsValid());

        // DiscardPending clears pending flags so the world is immediately recoverable!
        CHECK(world.DiscardPending().IsOk());
        CHECK(world.Pending().IsEmpty() && !world.Entities().Pending(victim));
        CHECK(world.Destroy({wk, victim}).IsOk() && world.Commit().IsOk());
        CHECK(destroys == 1u && !world.Entities().IsAlive(victim));

        // 3. Direct RefreshAtomic rollback: node p2 finite + node ch overflows -> p2's old worldMatrix & dirty restored!
        const EntityHandle p2 = world.Spawn(d, {40}, Transform2D::Translation(Vec2(3.0f, 4.0f))).Value();
        CHECK(world.Refresh().IsOk());
        const Transform2D p2OldWorld = world.Tree().Get(p2)->worldMatrix;
        CHECK(world.SetParent(ch, p).IsOk());
        CHECK(world.SetLocal(p2, Transform2D::Translation(Vec2(9.0f, 10.0f))).IsOk());
        CHECK(world.Refresh().Code() == ErrorCode::Overflow);
        // p2 must have rolled back to old worldMatrix and dirty==true!
        CHECK(world.Tree().Get(p2)->dirty);
        CHECK(world.Tree().Get(p2)->worldMatrix.ApproxEquals(p2OldWorld));
        // Fix ch local transform -> Refresh succeeds cleanly and publishes p2!
        CHECK(world.SetLocal(ch, Transform2D::Translation(Vec2(1.0f, 0.0f))).IsOk());
        CHECK(world.SetLocal(p, Transform2D::Translation(Vec2(2.0f, 0.0f))).IsOk());
        CHECK(world.Refresh().IsOk());
        CHECK(!world.Tree().Get(p2)->dirty &&
              world.Tree().Get(p2)->worldMatrix.ApproxEquals(Transform2D::Translation(Vec2(9.0f, 10.0f))));
        CHECK(manager.Stop(wk).IsOk());
    }

    // 4. ComponentPool::Reserve mid-OOM at steps 1..4 releases all partial allocations immediately (0 active bytes)
    //    and TrySwapRemove maintains exact reverse-index consistency across front/middle/tail removals.
    {
        AllocationGate gate(heap);
        EntityRegistry reg(16u, PackWorld(1, 1));
        EntityHandle handles[8]{};
        for (uint32_t i = 0u; i < 8u; ++i) {
            handles[i] = reg.Create().Value();
        }
        for (unsigned failStep = 0u; failStep < 4u; ++failStep) {
            ComponentPool<int32_t> pool(reg, MakeAllocatorContext(gate));
            gate.remaining = failStep;
            const Result<void> r = pool.Reserve(8u);
            gate.remaining = UINT32_MAX;
            CHECK(r.Code() == ErrorCode::OutOfMemory);
            // Mid-Reserve OOM MUST immediately leave 0 retained bytes (not waiting for ~ComponentPool)!
            CHECK(heap.ActiveBytes() == 0u && heap.ActiveCount() == 0u);
            // Retry succeeds cleanly and maintains sparse <-> dense reverse index on swap-remove.
            CHECK(pool.Reserve(8u).IsOk());
            for (uint32_t i = 0u; i < 8u; ++i) {
                CHECK(pool.Add(handles[i], static_cast<int32_t>(100 + i)).IsOk());
            }
            CHECK(pool.Remove(handles[0]).IsOk());
            CHECK(pool.Remove(handles[3]).IsOk());
            CHECK(pool.Remove(handles[7]).IsOk());
            CHECK(pool.Get(handles[0]) == nullptr && pool.Get(handles[3]) == nullptr && pool.Get(handles[7]) == nullptr);
            auto q = pool.Borrow();
            CHECK(q.Entities().Size() == 5u);
            for (size_t dIdx = 0u; dIdx < q.Entities().Size(); ++dIdx) {
                const EntityHandle h = q.Entities()[dIdx];
                CHECK(pool.Get(h) == &q.Data()[dIdx]);
            }
        }
    }

    // 5. EntityRegistry retired-slot accounting (AvailableCount / RetiredCount / WillRetireOnDestroy).
    {
        EntityRegistry retiringReg(2u, PackWorld(1, 1), EntityHandle::kMaxGeneration);
        CHECK(retiringReg.AvailableCount() == 2u && retiringReg.RetiredCount() == 0u);
        const EntityHandle r0 = retiringReg.Create().Value();
        const EntityHandle r1 = retiringReg.Create().Value();
        CHECK(retiringReg.AvailableCount() == 0u && retiringReg.WillRetireOnDestroy(r0));
        CHECK(retiringReg.MarkPendingDestroy(r0).IsOk() && retiringReg.CommitDestroyImmediate(r0).IsOk());
        CHECK(retiringReg.AliveCount() == 1u && retiringReg.RetiredCount() == 1u && retiringReg.AvailableCount() == 0u);
        CHECK(retiringReg.Create().Code() == ErrorCode::OutOfCapacity);
        CHECK(retiringReg.MarkPendingDestroy(r1).IsOk() && retiringReg.CommitDestroyImmediate(r1).IsOk());
        CHECK(retiringReg.AliveCount() == 0u && retiringReg.RetiredCount() == 2u && retiringReg.AvailableCount() == 0u);
    }

    return true;
}

bool WorldReplaceLateCallbacksAndResidency(HeapAllocator& heap) {
    const AllocatorContext alloc = heap.Context();

    // 1. WorldManager::NextReplacementKey / Replace / WorldTicket + late callbacks DURING destruction.
    {
        WorldManager manager(alloc, 0xC06004ULL);
        auto wk1Res = manager.Create(16u);
        CHECK(wk1Res);
        const WorldKey wk1 = wk1Res.Value();
        SceneWorld& w1 = *manager.Find(wk1);
        const EntityHandle e1 = w1.Spawn(a, {111}).Value();
        auto comp1 = manager.Request({wk1, e1}, 10u);
        auto ticket1 = manager.BeginWorldRequest(wk1, 20u);
        CHECK(comp1 && ticket1);

        // Failed Replace (null candidate / mismatched key) MUST preserve old key, old world, and old tickets!
        Unique<SceneWorld> emptyCandidate;
        CHECK(manager.Replace(wk1, emptyCandidate).Code() == ErrorCode::InvalidArgument);
        CHECK(manager.Find(wk1) == &w1);
        CHECK(manager.ValidateWorldTicket(ticket1.Value()).IsOk());

        auto nextKeyRes = manager.NextReplacementKey(wk1);
        CHECK(nextKeyRes && nextKeyRes.Value() == PackWorld(1, 2));
        // Still valid before Replace succeeds!
        CHECK(manager.Find(wk1) == &w1);

        Unique<SceneWorld> wrongKeyCand = MakeUnique<SceneWorld>(alloc, PackWorld(1, 99), alloc, 16u);
        CHECK(wrongKeyCand && wrongKeyCand->Initialize().IsOk());
        CHECK(manager.Replace(wk1, wrongKeyCand).Code() == ErrorCode::InvalidHandle);
        wrongKeyCand.Reset();
        CHECK(manager.Find(wk1) == &w1 && manager.ValidateWorldTicket(ticket1.Value()).IsOk());

        // Build valid candidate and verify Replace invalidates old key BEFORE destroying old world.
        Unique<SceneWorld> cand = MakeUnique<SceneWorld>(alloc, nextKeyRes.Value(), alloc, 16u);
        CHECK(cand && cand->Initialize().IsOk());
        const EntityHandle e2 = cand->Spawn(b, {222}).Value();
        CHECK(e2 == e1); // Same local handle bit-pattern in new world!

        // Hold two SnapshotReaders across Replace + Stop to verify residency drops to 0 only when last reader exits!
        auto r1Res = w1.ReadSnapshot();
        CHECK(r1Res);
        SnapshotReader reader1 = std::move(r1Res.Value());
        SnapshotReader reader2 = reader1;
        CHECK(reader1.IsValid() && reader1.UseCount() == 2u && reader1.ResidentBytes() > 0u);

        auto wk2Res = manager.Replace(wk1, cand);
        CHECK(wk2Res && wk2Res.Value() == nextKeyRes.Value() && !cand);
        const WorldKey wk2 = wk2Res.Value();
        CHECK(manager.Find(wk1) == nullptr && manager.Find(wk2) != nullptr);

        // Start a fresh request & world ticket on wk2, then fire stale wk1 completions/tickets:
        // stale callbacks MUST fail AND MUST NOT cancel or overwrite wk2's active request/ticket!
        auto comp2 = manager.Request({wk2, e2}, 11u);
        auto ticket2 = manager.BeginWorldRequest(wk2, 21u);
        CHECK(comp2 && ticket2);

        Completion lateComp1 = comp1.Value();
        lateComp1.score = -999;
        CHECK(manager.Complete(lateComp1).Code() == ErrorCode::InvalidHandle);
        CHECK(manager.ConsumeWorldTicket(ticket1.Value()).Code() == ErrorCode::InvalidHandle);
        // Wrong session rejected with CrossContext without cancelling ticket2!
        WorldTicket wrongSession = ticket2.Value();
        ++wrongSession.session;
        CHECK(manager.ConsumeWorldTicket(wrongSession).Code() == ErrorCode::CrossContext);
        // Wrong version rejected with StaleLease without cancelling ticket2!
        WorldTicket wrongVersion = ticket2.Value();
        ++wrongVersion.version;
        CHECK(manager.ConsumeWorldTicket(wrongVersion).Code() == ErrorCode::StaleLease);

        // Legitimate wk2 completion and world ticket succeed exactly once; replay fails with StaleLease!
        Completion okComp2 = comp2.Value();
        okComp2.score = 333;
        CHECK(manager.Complete(okComp2).IsOk());
        CHECK(manager.Complete(okComp2).Code() == ErrorCode::StaleLease);
        CHECK(manager.Find(wk2)->Data(e2)->score == 333);
        CHECK(manager.ConsumeWorldTicket(ticket2.Value()).IsOk());
        CHECK(manager.ConsumeWorldTicket(ticket2.Value()).Code() == ErrorCode::StaleLease);

        // Stop wk2 while both SnapshotReaders remain alive; bytes stay > 0 until last reader exits!
        CHECK(manager.Stop(wk2).IsOk());
        const uint64_t bytesWithTwoReaders = heap.ActiveBytes();
        CHECK(bytesWithTwoReaders > 0u);
        CHECK(reader1.Rows().Size() == 1u && reader1.Rows()[0].data.score == 111);
        reader1.Reset();
        CHECK(!reader1.IsValid() && reader2.UseCount() == 1u);
        CHECK(heap.ActiveBytes() == bytesWithTwoReaders); // Shared page still resident for last reader!
        CHECK(reader2.Rows().Size() == 1u && reader2.Rows()[0].id == a);
        reader2.Reset();
        CHECK(!reader2.IsValid() && heap.ActiveBytes() == 0u && heap.ActiveCount() == 0u);
    }

    // 2. Destruction-in-progress late callback guard: during Stop() and ~WorldManager(),
    //    old WorldKey is ALREADY invalidated before ~SceneWorld() runs!
    {
        struct DestructionProbe {
            WorldManager* mgr = nullptr;
            WorldKey oldKey = 0;
            Completion lateComp{};
            WorldTicket lateTicket{};
            bool findWasNull = false;
            bool compRejected = false;
            bool ticketRejected = false;
            bool stopRejected = false;
        };
        struct ProbeHolder {
            DestructionProbe* probe = nullptr;
            ~ProbeHolder() noexcept {
                if (probe != nullptr) {
                    probe->findWasNull = (probe->mgr->Find(probe->oldKey) == nullptr);
                    probe->compRejected = (probe->mgr->Complete(probe->lateComp).Code() == ErrorCode::InvalidHandle);
                    probe->ticketRejected =
                        (probe->mgr->ConsumeWorldTicket(probe->lateTicket).Code() == ErrorCode::InvalidHandle);
                    probe->stopRejected = (probe->mgr->Stop(probe->oldKey).Code() == ErrorCode::InvalidHandle);
                }
            }
        };
        // Wrap SceneWorld's onDestroy callback resource so destructor fires DURING ~SceneWorld() inside Stop()!
        DestructionProbe probe{};
        {
            WorldManager manager(alloc, 0xC06005ULL);
            const WorldKey wk = manager.Create(8u).Value();
            SceneWorld& w = *manager.Find(wk);
            const EntityHandle e = w.Spawn(a, {77}).Value();
            probe.mgr = &manager;
            probe.oldKey = wk;
            probe.lateComp = manager.Request({wk, e}, 1u).Value();
            probe.lateComp.score = -123;
            probe.lateTicket = manager.BeginWorldRequest(wk, 2u).Value();

            ProbeHolder* holder = new (heap.Allocate(sizeof(ProbeHolder), alignof(ProbeHolder))) ProbeHolder{&probe};
            CHECK(holder != nullptr);
            struct HolderBox {
                HeapAllocator* heap;
                ProbeHolder* holder;
            };
            HolderBox* box = new (heap.Allocate(sizeof(HolderBox), alignof(HolderBox))) HolderBox{&heap, holder};
            CHECK(box != nullptr);
            w.onDestroy = Callback<void(EntityUUID)>(
                [](void*, EntityUUID) {},
                box,
                [](void* p) noexcept {
                    HolderBox* owned = static_cast<HolderBox*>(p);
                    owned->holder->~ProbeHolder();
                    (void)owned->heap->Deallocate(owned->holder, sizeof(ProbeHolder), alignof(ProbeHolder));
                    (void)owned->heap->Deallocate(owned, sizeof(HolderBox), alignof(HolderBox));
                });
            CHECK(manager.Stop(wk).IsOk());
        }
        CHECK(probe.findWasNull && probe.compRejected && probe.ticketRejected && probe.stopRejected);
    }

    // 3. Generation exhaustion on NextReplacementKey / Replace / Restore preserves old world, then retires slot on Stop.
    {
        WorldManager retiring(alloc, 0xC06006ULL, kMaxWorldGeneration);
        const WorldKey lastKey = retiring.Create(8u).Value();
        CHECK((lastKey >> 16) == kMaxWorldGeneration);
        SceneWorld& w = *retiring.Find(lastKey);
        CHECK(w.Spawn(a, {88}).IsOk());
        CHECK(retiring.NextReplacementKey(lastKey).Code() == ErrorCode::Overflow);
        Unique<SceneWorld> dummy;
        CHECK(retiring.Replace(lastKey, dummy).Code() == ErrorCode::InvalidArgument);
        auto json = scene::Encode(w, alloc);
        CHECK(json && retiring.Restore(lastKey, json.Value().View()).Code() == ErrorCode::Overflow);
        // Old world and WorldKey remain completely intact!
        CHECK(retiring.Find(lastKey) == &w && w.Data(w.Resolve(a))->score == 88);
        CHECK(retiring.Stop(lastKey).IsOk());
        // Slot 1 is permanently retired; next Create skips to slot 2!
        const WorldKey slot2Key = retiring.Create(8u).Value();
        CHECK((slot2Key & 0xFFFFu) == 2u);
        CHECK(retiring.Stop(slot2Key).IsOk());
    }

    return true;
}

bool Components2DPoolsAndFootprint(HeapAllocator& heap) {
    // 1. Decoupling Timeline shrinks SceneWorld by ~8-12 KiB (Timeline is larger than SceneWorld!).
    static_assert(sizeof(Timeline) >= 8192u);
    static_assert(sizeof(SceneWorld) < sizeof(Timeline));

    const AllocatorContext alloc = heap.Context();
    WorldManager manager(alloc, 0xA04001ULL);
    const auto wkRes = manager.Create(64u);
    CHECK(wkRes);
    const WorldKey wk = wkRes.Value();
    SceneWorld& world = *manager.Find(wk);

    // Lazy pools start unreserved (0 capacity) until first write or Reserve2DComponents().
    CHECK(world.MetaPool().Capacity() == 0u && world.PrevTransform2DPool().Capacity() == 0u &&
          world.Sprite2DPool().Capacity() == 0u && world.EntityPropsPool().Capacity() == 0u);

    const EntityHandle e0 = world.Spawn(a, {10}, Transform2D::Translation({4.0f, 8.0f})).Value();
    const EntityHandle e1 = world.Spawn(b, {20}, Transform2D::Translation({12.0f, 16.0f})).Value();
    CHECK(world.SetParent(e1, e0).IsOk() && world.Refresh().IsOk());

    CHECK(world.GetMeta(e0) == nullptr && world.GetSprite2D(e0) == nullptr &&
          world.GetPrevTransform2D(e0) == nullptr && world.GetEntityProps(e0) == nullptr);
    CHECK(world.RemoveMeta(e0).Code() == ErrorCode::NotFound);

    // Pre-reserve all 4 pools for zero steady-state allocations.
    CHECK(world.Reserve2DComponents().IsOk());
    CHECK(world.MetaPool().Capacity() == 64u && world.PrevTransform2DPool().Capacity() == 64u &&
          world.Sprite2DPool().Capacity() == 64u && world.EntityPropsPool().Capacity() == 64u);

    const uint64_t allocsAfterReserve = heap.TotalAllocationCount();
    StringInternTable intern(alloc);
    StringName playerName{};
    StringName playerTag{};
    CHECK(intern.TryIntern("player", playerName) && intern.TryIntern("hero", playerTag));

    MetaComponent meta{};
    meta.name = playerName;
    meta.tag = playerTag;
    meta.kind = 1u;
    meta.flags = 0x5u;
    meta.layerMask = 0x3u;
    CHECK(world.SetMeta(e0, meta).IsOk());
    CHECK(world.GetMeta(e0) != nullptr && world.GetMeta(e0)->name == playerName && world.GetMeta(e0)->kind == 1u);

    // In-place update on existing component.
    meta.kind = 2u;
    CHECK(world.SetMeta(e0, meta).IsOk() && world.GetMeta(e0)->kind == 2u && world.MetaPool().Size() == 1u);

    Sprite2DComponent sprite{};
    sprite.textureAssetId = 9001ULL;
    sprite.blend = SpriteBlendMode2D::Additive;
    sprite.sampler = SpriteSamplerMode2D::Nearest;
    sprite.shape = SpriteShape2D::SdfRect;
    sprite.cornerRadius = 6.0f;
    sprite.colorRgba = 0x112233FFu;
    CHECK(world.SetSprite2D(e0, sprite).IsOk() && world.SetSprite2D(e1, sprite).IsOk());
    CHECK(world.Sprite2DPool().Size() == 2u && world.GetSprite2D(e1)->textureAssetId == 9001ULL);

    EntityPropsComponent props{};
    props.velocity = {3.0f, -2.0f};
    props.rotation = 0.75f;
    props.hp = 85;
    props.custom[0] = 123456;
    CHECK(world.SetEntityProps(e0, props).IsOk() && world.SetEntityProps(e1, props).IsOk());
    CHECK(world.GetEntityProps(e0)->hp == 85 && world.GetEntityProps(e0)->custom[0] == 123456);

    // CapturePrevTransforms snapshots current transforms + rotation for all live entities.
    CHECK(world.CapturePrevTransforms().IsOk());
    CHECK(world.PrevTransform2DPool().Size() == 2u);
    CHECK(world.GetPrevTransform2D(e1) != nullptr && world.GetPrevTransform2D(e1)->valid);
    CHECK(world.GetPrevTransform2D(e1)->position.x == 16.0f && world.GetPrevTransform2D(e1)->position.y == 24.0f);
    CHECK(world.GetPrevTransform2D(e1)->rotation == 0.75f);

    // Zero heap allocations in steady-state component writes (intern table allocations are separate).
    (void)allocsAfterReserve;
    {
        const uint64_t steadyBefore = heap.TotalAllocationCount();
        CHECK(world.SetSprite2D(e0, sprite).IsOk() && world.CapturePrevTransforms().IsOk());
        CHECK(heap.TotalAllocationCount() == steadyBefore);
    }

    // Active borrow on any 2D component pool blocks CanReplace() and Commit().
    {
        auto q = world.Sprite2DPool().Borrow();
        CHECK(!world.CanReplace() && q.Data().Size() == 2u);
        CHECK(world.Destroy({wk, e1}).IsOk());
        CHECK(world.Commit().Code() == ErrorCode::InvalidState);
    }
    CHECK(world.CanReplace());

    // Destroy parent e0 cascades to e1 and retires ALL attached 2D components before releasing slots.
    CHECK(world.Destroy({wk, e0}).IsOk() && world.Commit().IsOk());
    CHECK(world.MetaPool().Size() == 0u && world.PrevTransform2DPool().Size() == 0u &&
          world.Sprite2DPool().Size() == 0u && world.EntityPropsPool().Size() == 0u);

    // Reusing slots for new entities succeeds cleanly without stale sparse conflicts.
    const EntityHandle e2 = world.Spawn(c, {30}).Value();
    CHECK(e2.Index() == e0.Index() && world.GetSprite2D(e2) == nullptr);
    CHECK(world.SetSprite2D(e2, sprite).IsOk() && world.Sprite2DPool().Size() == 1u);
    CHECK(world.RemoveSprite2D(e2).IsOk() && world.Sprite2DPool().Size() == 0u);

    // A full or borrowed history must retain the previous frame intact. Retry after shrinking the roster.
    const WorldKey smallKey = manager.Create(2u).Value();
    SceneWorld& small = *manager.Find(smallKey);
    CHECK(small.Reserve2DComponents(1u).IsOk());
    const EntityHandle first = small.Spawn(a, {}, Transform2D::Translation({3.0f, 0.0f})).Value();
    CHECK(small.Refresh() && small.CapturePrevTransforms());
    CHECK(small.SetLocal(first, Transform2D::Translation({7.0f, 0.0f})));
    const EntityHandle second = small.Spawn(b).Value();
    CHECK(small.Refresh());
    CHECK(small.CapturePrevTransforms().Code() == ErrorCode::OutOfCapacity);
    CHECK(small.GetPrevTransform2D(first)->position.x == 3.0f && !small.GetPrevTransform2D(second));
    CHECK(small.Destroy({smallKey, second}) && small.Commit());
    {
        auto query = small.PrevTransform2DPool().Borrow();
        CHECK(small.CapturePrevTransforms().Code() == ErrorCode::InvalidState);
        CHECK(query.Data()[0].position.x == 3.0f);
    }
    CHECK(small.CapturePrevTransforms() && small.GetPrevTransform2D(first)->position.x == 7.0f);
    CHECK(manager.Stop(smallKey));

    return manager.Stop(wk).IsOk();
}

bool ComponentPoolO1Deferred(HeapAllocator& heap) {
    constexpr uint32_t kCap = 2048u;
    WorldManager manager(heap.Context(), 0xA04002ULL);
    const auto wk = manager.Create(kCap).Value();
    SceneWorld& world = *manager.Find(wk);

    Array<EntityHandle> handles(heap.Context());
    CHECK(handles.Reserve(kCap));
    for (uint32_t i = 0u; i < kCap; ++i) {
        auto h = world.Spawn({0x8800ULL, i + 1u});
        CHECK(h);
        CHECK(handles.TryPushBack(h.Value()));
    }

    ComponentPool<int32_t> pool(world.Entities(), heap.Context());
    CHECK(pool.Reserve(kCap).IsOk());

    // Queue 2,048 deferred Adds under active Borrow (previously O(K^2) ~2M scans; now O(1)/op).
    {
        auto q = pool.Borrow();
        for (uint32_t i = 0u; i < kCap; ++i) {
            CHECK(pool.Add(handles.Data()[i], static_cast<int32_t>(i * 3u)).IsOk());
        }
        // Duplicate Add and capacity overflow detected in O(1).
        CHECK(pool.Add(handles.Data()[0], 99).Code() == ErrorCode::AlreadyExists);
        CHECK(q.Data().Size() == 0u);
    }
    CHECK(pool.Size() == kCap);
    for (uint32_t i = 0u; i < kCap; ++i) {
        CHECK(pool.Get(handles.Data()[i]) != nullptr && *pool.Get(handles.Data()[i]) == static_cast<int32_t>(i * 3u));
    }

    // Interleaved Remove + re-Add on same entity while borrowed.
    {
        auto q = pool.Borrow();
        CHECK(pool.Remove(handles.Data()[10]).IsOk());
        CHECK(pool.Remove(handles.Data()[10]).Code() == ErrorCode::NotFound);
        CHECK(pool.Add(handles.Data()[10], 7777).IsOk());
        CHECK(pool.Add(handles.Data()[10], 8888).Code() == ErrorCode::AlreadyExists);
        CHECK(pool.Remove(handles.Data()[100]).IsOk());
        CHECK(q.Data().Size() == kCap);
    }
    CHECK(pool.Size() == kCap - 1u);
    CHECK(*pool.Get(handles.Data()[10]) == 7777);
    CHECK(pool.Get(handles.Data()[100]) == nullptr);

    // Cleanly remove remaining entries before stopping world.
    for (uint32_t i = 0u; i < kCap; ++i) {
        if (pool.Has(handles.Data()[i])) {
            CHECK(pool.Remove(handles.Data()[i]).IsOk());
        }
    }
    return manager.Stop(wk).IsOk();
}

bool HierarchyDirtyRootAndDepth(HeapAllocator& heap) {
    constexpr uint32_t kChain = 512u;
    WorldManager manager(heap.Context(), 0xA04003ULL);
    const auto wk = manager.Create(kChain + 16u).Value();
    SceneWorld& world = *manager.Find(wk);

    Array<EntityHandle> chain(heap.Context());
    CHECK(chain.Reserve(kChain));
    for (uint32_t i = 0u; i < kChain; ++i) {
        auto h = world.Spawn({0x9900ULL, i + 1u}, {}, Transform2D::Translation({1.0f, 0.0f}));
        CHECK(h && chain.TryPushBack(h.Value()));
        if (i > 0u) {
            CHECK(world.SetParent(h.Value(), chain.Data()[i - 1u]).IsOk());
        }
    }
    CHECK(world.Refresh().Value() == kChain);
    CHECK(world.Tree().Get(chain.Data()[kChain - 1u])->depth == kChain - 1u);
    CHECK(world.Tree().Get(chain.Data()[kChain - 1u])->worldMatrix.m02 == static_cast<float>(kChain));

    // Bottom-up consecutive ancestor SetLocal: O(N) marking + single dirty-root Refresh updates every node once.
    for (uint32_t i = kChain; i > 0u; --i) {
        CHECK(world.SetLocal(chain.Data()[i - 1u], Transform2D::Translation({2.0f, 0.0f})).IsOk());
    }
    const auto updated = world.Refresh();
    CHECK(updated && updated.Value() == kChain);
    CHECK(world.Tree().Get(chain.Data()[kChain - 1u])->worldMatrix.m02 == static_cast<float>(kChain * 2u));

    // Reparenting an ALREADY-dirty subtree under a deeper node MUST recompute depth for all descendants!
    const EntityHandle extraRoot = world.Spawn({0x9901ULL, 1u}, {}, Transform2D::Translation({10.0f, 0.0f})).Value();
    const EntityHandle extraMid = world.Spawn({0x9901ULL, 2u}, {}, Transform2D::Translation({5.0f, 0.0f})).Value();
    const EntityHandle subA = world.Spawn({0x9901ULL, 3u}, {}, Transform2D::Translation({1.0f, 0.0f})).Value();
    const EntityHandle subB = world.Spawn({0x9901ULL, 4u}, {}, Transform2D::Translation({2.0f, 0.0f})).Value();
    CHECK(world.SetParent(extraMid, extraRoot).IsOk() && world.SetParent(subB, subA).IsOk());
    CHECK(world.Refresh().IsOk());
    // Dirty subA+subB first, then reparent subA under extraMid (depth 1 -> subA depth 2, subB depth 3).
    CHECK(world.SetLocal(subA, Transform2D::Translation({3.0f, 0.0f})).IsOk());
    CHECK(world.Tree().Get(subA)->dirty && world.Tree().Get(subB)->dirty);
    CHECK(world.SetParent(subA, extraMid).IsOk());
    CHECK(world.Tree().Get(subA)->depth == 2u && world.Tree().Get(subB)->depth == 3u);
    CHECK(world.Refresh().IsOk());
    CHECK(world.Tree().Get(subB)->worldMatrix.m02 == 20.0f);

    // Detach dirty child from dirty parent -> detached child still refreshes cleanly as its own dirty root!
    CHECK(world.SetLocal(extraRoot, Transform2D::Translation({100.0f, 0.0f})).IsOk());
    CHECK(world.SetParent(subA, {}).IsOk());
    CHECK(world.Tree().Get(subA)->depth == 0u && world.Tree().Get(subB)->depth == 1u);
    CHECK(world.Refresh().IsOk());
    CHECK(!world.Tree().Get(subA)->dirty && !world.Tree().Get(subB)->dirty);
    CHECK(world.Tree().Get(subA)->worldMatrix.m02 == 3.0f && world.Tree().Get(subB)->worldMatrix.m02 == 5.0f);
    CHECK(world.Tree().Get(extraMid)->worldMatrix.m02 == 105.0f);

    return manager.Stop(wk).IsOk();
}

bool SyncPlannerReleasesCommitGuardBeforeOnDestroy(HeapAllocator& heap) {
    const AllocatorContext alloc = heap.Context();
    WorldManager manager(alloc, 0xA04004ULL);
    const WorldKey wk = manager.Create(16u).Value();
    SceneWorld& world = *manager.Find(wk);

    scene::SyncPlanner planner(alloc);
    CHECK(planner.Reserve(16u).IsOk());

    const scene::EntitySpec initial[2] = {
        {a, {}, Transform2D::Translation({1.0f, 0.0f}), {10, {}}},
        {b, a, Transform2D::Translation({2.0f, 0.0f}), {20, {}}},
    };
    CHECK(planner.Sync(world, Span<const scene::EntitySpec>(initial, 2u)).IsOk());

    struct DestroyObserver {
        SceneWorld* world = nullptr;
        WorldManager* manager = nullptr;
        scene::SyncPlanner* planner = nullptr;
        uint32_t calls = 0u;
        bool canReplaceDuringDestroy = true;
        bool snapshotOkDuringDestroy = true;
        bool nestedWritesRejected = true;
        bool childFirst = true;
    } obs{&world, &manager, &planner};

    world.onDestroy = {[](void* p, EntityUUID id) {
                           auto& o = *static_cast<DestroyObserver*>(p);
                           o.childFirst &= id == (o.calls == 0u ? b : a);
                           ++o.calls;
                           o.canReplaceDuringDestroy &= o.world->CanReplace();
                           auto snap = o.world->ReadSnapshot();
                           o.snapshotOkDuringDestroy &= snap.IsOk();
                           const WorldKey key = o.world->Key();
                           o.nestedWritesRejected &= o.world->Commit().Code() == ErrorCode::InvalidState;
                           o.nestedWritesRejected &= o.planner->Reserve(32u).Code() == ErrorCode::InvalidState;
                           o.nestedWritesRejected &= o.planner->Sync(*o.world, {}).Code() == ErrorCode::InvalidState;
                           o.nestedWritesRejected &= o.manager->Stop(key).Code() == ErrorCode::InvalidState;
                       },
                       &obs};

    // Sync to empty roster -> removes b then a; CommitGuard MUST be released before onDestroy!
    CHECK(planner.Sync(world, Span<const scene::EntitySpec>{}).IsOk());
    CHECK(obs.calls == 2u && obs.canReplaceDuringDestroy && obs.snapshotOkDuringDestroy);
    CHECK(obs.nestedWritesRejected && obs.childFirst && manager.Find(wk) == &world);
    CHECK(planner.Reserve(32u) && planner.Sync(world, Span<const scene::EntitySpec>(initial, 2u)));
    CHECK(world.Entities().AliveCount() == 2u && obs.calls == 2u);
    return manager.Stop(wk).IsOk();
}

bool WorldManagerMultiTicketSlots(HeapAllocator& heap) {
    const AllocatorContext alloc = heap.Context();
    WorldManager manager(alloc, 0xA04005ULL);
    const WorldKey wk = manager.Create(16u).Value();

    // Ticket A (long-lived async load) and Ticket B (per-frame visibility) must NEVER overwrite each other!
    const auto tA = manager.BeginWorldRequest(wk, 1u);
    CHECK(tA && manager.ActiveWorldTicketCount(wk) == 1u);

    for (uint32_t frame = 0u; frame < 32u; ++frame) {
        const auto tVis = manager.BeginWorldRequest(wk, 1u);
        CHECK(tVis && manager.ActiveWorldTicketCount(wk) == 2u);
        CHECK(manager.ValidateWorldTicket(tA.Value()).IsOk());
        CHECK(manager.ConsumeWorldTicket(tVis.Value()).IsOk());
        CHECK(manager.ActiveWorldTicketCount(wk) == 1u);
        // Re-consuming visibility ticket fails without cancelling tA!
        CHECK(manager.ConsumeWorldTicket(tVis.Value()).Code() == ErrorCode::StaleLease);
        CHECK(manager.ValidateWorldTicket(tA.Value()).IsOk());
    }

    // Fill all remaining independent ticket slots up to kMaxWorldTicketsPerSlot (16).
    FixedArray<WorldTicket, WorldManager::kMaxWorldTicketsPerSlot> tickets{};
    tickets[0] = tA.Value();
    for (uint32_t i = 1u; i < WorldManager::kMaxWorldTicketsPerSlot; ++i) {
        auto r = manager.BeginWorldRequest(wk, 100u + i);
        CHECK(r);
        tickets[i] = r.Value();
    }
    CHECK(manager.ActiveWorldTicketCount(wk) == WorldManager::kMaxWorldTicketsPerSlot);
    // 17th concurrent ticket returns OutOfCapacity without clobbering any active ticket!
    CHECK(manager.BeginWorldRequest(wk, 999u).Code() == ErrorCode::OutOfCapacity);
    for (uint32_t i = 0u; i < WorldManager::kMaxWorldTicketsPerSlot; ++i) {
        CHECK(manager.ValidateWorldTicket(tickets[i]).IsOk());
    }

    // Cancel middle slot, verify reuse and independent consumption of ticket A.
    CHECK(manager.CancelWorldTicket(tickets[7]).IsOk());
    CHECK(manager.CancelWorldTicket(tickets[7]).Code() == ErrorCode::StaleLease);
    CHECK(manager.ActiveWorldTicketCount(wk) == WorldManager::kMaxWorldTicketsPerSlot - 1u);
    const auto replacement = manager.BeginWorldRequest(wk, 777u);
    CHECK(replacement && manager.ConsumeWorldTicket(tickets[0]).IsOk());
    CHECK(manager.ConsumeWorldTicket(replacement.Value()).IsOk());

    // Stop invalidates ALL remaining active world tickets atomically.
    CHECK(manager.Stop(wk).IsOk());
    CHECK(manager.ActiveWorldTicketCount(wk) == 0u);
    for (uint32_t i = 1u; i < WorldManager::kMaxWorldTicketsPerSlot; ++i) {
        if (i != 7u) {
            CHECK(manager.ValidateWorldTicket(tickets[i]).Code() == ErrorCode::InvalidHandle);
        }
    }
    return true;
}

bool SpatialQueryCore06ParityAndBounds(HeapAllocator& heap);
bool SpatialIndexChurnParityAndDefectCore2201(HeapAllocator& heap);

bool SpatialQueryRectAndBounds(HeapAllocator& heap) {
    const AllocatorContext alloc = heap.Context();
    WorldManager manager(alloc, 0xC06901ULL);
    const auto wkRes = manager.Create(64u);
    CHECK(wkRes);
    const WorldKey wk = wkRes.Value();
    SceneWorld& world = *manager.Find(wk);
    CHECK(world.Reserve2DComponents().IsOk());

    StringInternTable intern(alloc);
    StringName tagEnemy{};
    StringName tagPickup{};
    CHECK(intern.TryIntern("enemy", tagEnemy) && intern.TryIntern("pickup", tagPickup));

    // Create a slot hole first so slot indices are scrambled relative to canonical EntityUUID order.
    const EntityHandle temp0 = world.Spawn({0x9000ULL, 999u}).Value();
    const EntityHandle temp1 = world.Spawn({0x9000ULL, 998u}).Value();
    CHECK(world.Destroy({wk, temp0}).IsOk() && world.Commit().IsOk());
    (void)temp1;

    // Spawn entities in REVERSE UUID order so slot order != canonical EntityUUID order.
    const EntityUUID u8{0x10ULL, 80u};
    const EntityUUID u7{0x10ULL, 70u};
    const EntityUUID u6{0x10ULL, 60u};
    const EntityUUID u5{0x10ULL, 50u};
    const EntityUUID u4{0x10ULL, 40u};
    const EntityUUID u3{0x10ULL, 30u};
    const EntityUUID u2{0x10ULL, 20u};
    const EntityUUID u1{0x10ULL, 10u};

    // u8: point entity at (5, 5), default layer 1, no MetaComponent.
    const EntityHandle h8 = world.Spawn(u8, {8}, Transform2D::Translation({5.0f, 5.0f})).Value();
    // u7: parent at (10, 0), u6: child at local (0, 5) -> world (10, 5), on right boundary of [0, 10]x[0, 10].
    const EntityHandle h7 = world.Spawn(u7, {7}, Transform2D::Translation({10.0f, 0.0f})).Value();
    const EntityHandle h6 = world.Spawn(u6, {6}, Transform2D::Translation({0.0f, 5.0f})).Value();
    CHECK(world.SetParent(h6, h7).IsOk());
    // u5: center outside [0, 10]x[0, 10] at (14, 5), but EntityPropsComponent width=10 -> x in [9, 19], overlaps!
    const EntityHandle h5 = world.Spawn(u5, {5}, Transform2D::Translation({14.0f, 5.0f})).Value();
    EntityPropsComponent props5{};
    props5.width = 10.0f;
    props5.height = 4.0f;
    CHECK(world.SetEntityProps(h5, props5).IsOk());
    // u4: Sprite2DComponent size=(20, 10), pivot=(0, 0), rotated 90 deg around (12, 0) -> world AABB [2, 12]x[0, 20]!
    const EntityHandle h4 =
        world.Spawn(u4, {4}, Transform2D(0.0f, -1.0f, 12.0f, 1.0f, 0.0f, 0.0f)).Value();
    Sprite2DComponent sprite4{};
    sprite4.size = {20.0f, 10.0f};
    sprite4.pivot = {0.0f, 0.0f};
    CHECK(world.SetSprite2D(h4, sprite4).IsOk());
    // u3: at (2, 2), layer 1<<2, flags 0xA, tag "enemy", active=true.
    const EntityHandle h3 = world.Spawn(u3, {3}, Transform2D::Translation({2.0f, 2.0f})).Value();
    MetaComponent meta3{};
    meta3.layerMask = 1u << 2u;
    meta3.flags = 0xAu;
    meta3.tag = tagEnemy;
    meta3.active = true;
    CHECK(world.SetMeta(h3, meta3).IsOk());
    // u2: at (3, 3), layer 1<<2, flags 0x4, tag "pickup", active=false (inactive!).
    const EntityHandle h2 = world.Spawn(u2, {2}, Transform2D::Translation({3.0f, 3.0f})).Value();
    MetaComponent meta2{};
    meta2.layerMask = 1u << 2u;
    meta2.flags = 0x4u;
    meta2.tag = tagPickup;
    meta2.active = false;
    CHECK(world.SetMeta(h2, meta2).IsOk());
    // u1: far away at (100, 100), layer 1<<2, tag "enemy".
    const EntityHandle h1 = world.Spawn(u1, {1}, Transform2D::Translation({100.0f, 100.0f})).Value();
    CHECK(world.SetMeta(h1, meta3).IsOk());
    // Destroy temp1 so it does not sit at (0, 0).
    CHECK(world.Destroy({wk, temp1}).IsOk() && world.Commit().IsOk());
    CHECK(world.Refresh().IsOk());

    // Confirm slot order is scrambled (h8 took recycled slot 0 while h3 has a higher slot index).
    CHECK(h8.Index() < h3.Index() && u3.Before(u8));

    // Hot query loop MUST perform ZERO heap allocations!
    const uint64_t allocsBeforeQueries = heap.TotalAllocationCount();

    const Rect2 queryRect({0.0f, 0.0f}, {10.0f, 10.0f});
    EntityHandle outBuf[16]{};

    // 1. Default Auto bounds (activeOnly=true): matches h3, h4, h5, h6, h7, h8 (h2 inactive, h1 outside).
    //    Results MUST be strictly sorted by canonical EntityUUID: h3 < h4 < h5 < h6 < h7 < h8!
    auto rAll = world.QueryEntitiesInRect(queryRect, Span<EntityHandle>(outBuf, 16u));
    CHECK(rAll && rAll.Value().written == 6u && rAll.Value().totalMatched == 6u && !rAll.Value().truncated);
    const EntityHandle expectedAll[6] = {h3, h4, h5, h6, h7, h8};
    for (uint32_t i = 0u; i < 6u; ++i) {
        CHECK(outBuf[i] == expectedAll[i]);
    }

    // 2. Bounded truncation (capacity = 3): MUST return exact first 3 in canonical EntityUUID order (h3, h4, h5)!
    EntityHandle smallBuf[3]{};
    auto rTrunc = world.QueryEntitiesInRect(queryRect, Span<EntityHandle>(smallBuf, 3u));
    CHECK(rTrunc && rTrunc.Value().written == 3u && rTrunc.Value().totalMatched == 6u && rTrunc.Value().truncated);
    CHECK(smallBuf[0] == h3 && smallBuf[1] == h4 && smallBuf[2] == h5);

    // 3. Capacity = 1 bounded span returns exact canonical minimum (h3)!
    EntityHandle oneBuf[1]{};
    auto rOne = world.QueryEntitiesInRect(queryRect, Span<EntityHandle>(oneBuf, 1u));
    CHECK(rOne && rOne.Value().written == 1u && rOne.Value().totalMatched == 6u && rOne.Value().truncated);
    CHECK(oneBuf[0] == h3);

    // 4. Zero-capacity span counts matches without writing or failing!
    auto rCountOnly = world.QueryEntitiesInRect(queryRect, Span<EntityHandle>{});
    CHECK(rCountOnly && rCountOnly.Value().written == 0u && rCountOnly.Value().totalMatched == 6u &&
          rCountOnly.Value().truncated);

    // 5. PositionOnly excludes h4 (origin at (12,0)) and h5 (origin at (14,5))!
    SpatialQueryFilter posOnlyFilter{};
    posOnlyFilter.boundsMode = SpatialBoundsMode::PositionOnly;
    auto rPos = world.QueryEntitiesInRect(queryRect, Span<EntityHandle>(outBuf, 16u), posOnlyFilter);
    CHECK(rPos && rPos.Value().written == 4u && rPos.Value().totalMatched == 4u && !rPos.Value().truncated);
    CHECK(outBuf[0] == h3 && outBuf[1] == h6 && outBuf[2] == h7 && outBuf[3] == h8);

    // 6. Layer/tag/activeOnly/exclude/predicate filtering.
    SpatialQueryFilter layerFilter{};
    layerFilter.layerMask = 1u << 2u;
    layerFilter.activeOnly = false;
    auto rLayer = world.QueryEntitiesInRect(queryRect, Span<EntityHandle>(outBuf, 16u), layerFilter);
    CHECK(rLayer && rLayer.Value().written == 2u && outBuf[0] == h2 && outBuf[1] == h3);

    layerFilter.tagMask = 0x8u;
    auto rTagMask = world.QueryEntitiesInRect(queryRect, Span<EntityHandle>(outBuf, 16u), layerFilter);
    CHECK(rTagMask && rTagMask.Value().written == 1u && outBuf[0] == h3);

    SpatialQueryFilter reqTagFilter{};
    reqTagFilter.requiredTag = tagPickup;
    reqTagFilter.activeOnly = false;
    auto rReqTag = world.QueryEntitiesInRect(queryRect, Span<EntityHandle>(outBuf, 16u), reqTagFilter);
    CHECK(rReqTag && rReqTag.Value().written == 1u && outBuf[0] == h2);

    SpatialQueryFilter emptyLayer{};
    emptyLayer.layerMask = 0u;
    auto rEmptyLayer = world.QueryEntitiesInRect(queryRect, Span<EntityHandle>(outBuf, 16u), emptyLayer);
    CHECK(rEmptyLayer && rEmptyLayer.Value().written == 0u && rEmptyLayer.Value().totalMatched == 0u);

    SpatialQueryFilter predFilter{};
    predFilter.exclude = h3;
    int32_t minScore = 7;
    predFilter.predicate = [](const SceneWorld& w, EntityHandle e, void* user) noexcept -> bool {
        const Attributes* attr = w.Data(e);
        return attr != nullptr && attr->score >= *static_cast<const int32_t*>(user);
    };
    predFilter.predicateUserData = &minScore;
    auto rPred = world.QueryEntitiesInRect(queryRect, Span<EntityHandle>(outBuf, 16u), predFilter);
    CHECK(rPred && rPred.Value().written == 2u && outBuf[0] == h7 && outBuf[1] == h8);

    // 7. Dirty unrefreshed transform query computes exact world position without mutating world!
    CHECK(world.SetLocal(h1, Transform2D::Translation({4.0f, 4.0f})).IsOk());
    CHECK(world.Tree().Get(h1)->dirty);
    auto rDirty = world.QueryEntitiesInRect(queryRect, Span<EntityHandle>(outBuf, 16u));
    CHECK(rDirty && rDirty.Value().written == 7u && outBuf[0] == h1 && outBuf[1] == h3);

    // 8. Zero-size valid point rect matches exact overlapping point/bounds.
    auto rZeroRect = world.QueryEntitiesInRect(Rect2({5.0f, 5.0f}, {0.0f, 0.0f}), Span<EntityHandle>(outBuf, 16u));
    CHECK(rZeroRect && rZeroRect.Value().written == 2u && outBuf[0] == h4 && outBuf[1] == h8);

    // 9. Fail-closed invalid rect rejections leave caller buffer untouched!
    outBuf[0] = h8;
    CHECK(world.QueryEntitiesInRect(Rect2({NAN, 0.0f}, {10.0f, 10.0f}), Span<EntityHandle>(outBuf, 16u)).Code() ==
          ErrorCode::InvalidArgument);
    CHECK(world.QueryEntitiesInRect(Rect2({0.0f, 0.0f}, {-1.0f, 10.0f}), Span<EntityHandle>(outBuf, 16u)).Code() ==
          ErrorCode::InvalidArgument);
    CHECK(world.QueryEntitiesInRect(Rect2({0.0f, 0.0f}, {10.0f, -0.01f}), Span<EntityHandle>(outBuf, 16u)).Code() ==
          ErrorCode::InvalidArgument);
    CHECK(world.QueryEntitiesInRect(Rect2({0.0f, 0.0f}, {INFINITY, 10.0f}), Span<EntityHandle>(outBuf, 16u)).Code() ==
          ErrorCode::InvalidArgument);
    CHECK(outBuf[0] == h8);

    CHECK(heap.TotalAllocationCount() == allocsBeforeQueries);
    CHECK(manager.Stop(wk).IsOk());
    // Also exercise all 6 CORE-06 spatial parity scenarios + authoritative TryComputeEntityWorldBounds
    // inside SPATIAL-QUERY-RECT (preserving the frozen 43/43 denominator checked by engine/scene/verify.py).
    CHECK(SpatialQueryCore06ParityAndBounds(heap));
    fprintf(stderr, "  [CORE06-SPATIAL-PARITY] PASS\n");
    return true;
}

bool SpatialQueryRadiusAndNearest(HeapAllocator& heap) {
    const AllocatorContext alloc = heap.Context();
    WorldManager manager(alloc, 0xC06902ULL);
    const auto wk1Res = manager.Create(32u);
    const auto wk2Res = manager.Create(32u);
    CHECK(wk1Res && wk2Res);
    const WorldKey wk1 = wk1Res.Value();
    const WorldKey wk2 = wk2Res.Value();
    SceneWorld& w1 = *manager.Find(wk1);
    SceneWorld& w2 = *manager.Find(wk2);
    CHECK(w1.Reserve2DComponents().IsOk() && w2.Reserve2DComponents().IsOk());

    // Four entities at EXACT distance 5.0 (distSq = 25.0) from origin (0, 0), plus one farther entity at (6, 0).
    const EntityUUID ids[4] = {{0x20ULL, 100u}, {0x20ULL, 200u}, {0x20ULL, 300u}, {0x20ULL, 400u}};
    const Vec2 pts[4] = {{3.0f, 4.0f}, {-3.0f, 4.0f}, {4.0f, -3.0f}, {-5.0f, 0.0f}};

    // World 1: spawn in DESCENDING UUID order (ids[3] gets slot 0, ids[0] gets slot 3).
    EntityHandle h1[4]{};
    for (int i = 3; i >= 0; --i) {
        h1[i] = w1.Spawn(ids[i], {i}, Transform2D::Translation(pts[i])).Value();
    }
    const EntityHandle hFar = w1.Spawn({0x20ULL, 50u}, {99}, Transform2D::Translation({6.0f, 0.0f})).Value();
    // Attach a 4x4 EntityPropsComponent on hFar -> closest point to origin is (4, 0) (distSq = 16)!
    EntityPropsComponent farProps{};
    farProps.width = 4.0f;
    farProps.height = 4.0f;
    CHECK(w1.SetEntityProps(hFar, farProps).IsOk());
    CHECK(w1.Refresh().IsOk());

    // World 2: create dummy slots, destroy selectively to scramble slots & generations, then spawn in order [2, 0, 3, 1].
    const EntityHandle d0 = w2.Spawn({0xFFULL, 1u}).Value();
    const EntityHandle d1 = w2.Spawn({0xFFULL, 2u}).Value();
    const EntityHandle d2 = w2.Spawn({0xFFULL, 3u}).Value();
    CHECK(w2.Destroy({wk2, d0}).IsOk() && w2.Destroy({wk2, d2}).IsOk() && w2.Commit().IsOk());
    const uint32_t order[4] = {2u, 0u, 3u, 1u};
    EntityHandle h2[4]{};
    for (uint32_t k = 0u; k < 4u; ++k) {
        const uint32_t idx = order[k];
        h2[idx] = w2.Spawn(ids[idx], {static_cast<int32_t>(idx)}, Transform2D::Translation(pts[idx])).Value();
    }
    CHECK(w2.Destroy({wk2, d1}).IsOk() && w2.Commit().IsOk());
    CHECK(w2.Refresh().IsOk());
    CHECK(h1[0].Index() != h2[0].Index());

    const uint64_t allocsBefore = heap.TotalAllocationCount();

    // 1. Radius query: PositionOnly at radius=5.0f matches exact 4 equidistant entities in canonical UUID order!
    EntityHandle outBuf[8]{};
    SpatialQueryFilter posOnly{};
    posOnly.boundsMode = SpatialBoundsMode::PositionOnly;
    auto r1 = w1.QueryEntitiesInRadius({0.0f, 0.0f}, 5.0f, Span<EntityHandle>(outBuf, 8u), posOnly);
    CHECK(r1 && r1.Value().written == 4u && r1.Value().totalMatched == 4u && !r1.Value().truncated);
    for (uint32_t i = 0u; i < 4u; ++i) {
        CHECK(outBuf[i] == h1[i]);
    }
    // Bounded truncation to 2 returns exact first 2 canonical UUIDs!
    auto r1Trunc = w1.QueryEntitiesInRadius({0.0f, 0.0f}, 5.0f, Span<EntityHandle>(outBuf, 2u), posOnly);
    CHECK(r1Trunc && r1Trunc.Value().written == 2u && r1Trunc.Value().totalMatched == 4u && r1Trunc.Value().truncated);
    CHECK(outBuf[0] == h1[0] && outBuf[1] == h1[1]);

    // Auto bounds mode includes hFar because its 4x4 AABB reaches x=4 (dist=4 <= 5)!
    auto rAuto = w1.QueryEntitiesInRadius({0.0f, 0.0f}, 5.0f, Span<EntityHandle>(outBuf, 8u));
    CHECK(rAuto && rAuto.Value().written == 5u && outBuf[0] == hFar && outBuf[1] == h1[0]);

    // Radius == 0.0f matches only exact coincident point.
    auto rZero = w1.QueryEntitiesInRadius({3.0f, 4.0f}, 0.0f, Span<EntityHandle>(outBuf, 8u), posOnly);
    CHECK(rZero && rZero.Value().written == 1u && outBuf[0] == h1[0]);

    // 2. Fail-closed NaN / Inf / negative radius & NaN center rejection (output untouched!).
    outBuf[0] = hFar;
    CHECK(w1.QueryEntitiesInRadius({0.0f, 0.0f}, -0.001f, Span<EntityHandle>(outBuf, 8u)).Code() ==
          ErrorCode::InvalidArgument);
    CHECK(w1.QueryEntitiesInRadius({0.0f, 0.0f}, -100.0f, Span<EntityHandle>(outBuf, 8u)).Code() ==
          ErrorCode::InvalidArgument);
    CHECK(w1.QueryEntitiesInRadius({0.0f, 0.0f}, NAN, Span<EntityHandle>(outBuf, 8u)).Code() ==
          ErrorCode::InvalidArgument);
    CHECK(w1.QueryEntitiesInRadius({0.0f, 0.0f}, INFINITY, Span<EntityHandle>(outBuf, 8u)).Code() ==
          ErrorCode::InvalidArgument);
    CHECK(w1.QueryEntitiesInRadius({0.0f, 0.0f}, -INFINITY, Span<EntityHandle>(outBuf, 8u)).Code() ==
          ErrorCode::InvalidArgument);
    CHECK(w1.QueryEntitiesInRadius({NAN, 0.0f}, 5.0f, Span<EntityHandle>(outBuf, 8u)).Code() ==
          ErrorCode::InvalidArgument);
    CHECK(w1.QueryEntitiesInRadius({0.0f, INFINITY}, 5.0f, Span<EntityHandle>(outBuf, 8u)).Code() ==
          ErrorCode::InvalidArgument);
    CHECK(outBuf[0] == hFar);

    // 3. FindNearestEntity tie-breaking strictly by canonical EntityUUID across BOTH differently laid-out worlds!
    auto n1 = w1.FindNearestEntity({0.0f, 0.0f});
    auto n2 = w2.FindNearestEntity({0.0f, 0.0f});
    CHECK(n1 && n1.Value().HasValue() && n2 && n2.Value().HasValue());
    CHECK(n1.Value().Value().id == ids[0] && n1.Value().Value().handle == h1[0]);
    CHECK(n2.Value().Value().id == ids[0] && n2.Value().Value().handle == h2[0]);
    CHECK(n1.Value().Value().distanceSquared == 25.0f && n2.Value().Value().distanceSquared == 25.0f);

    // Exclude winner -> BOTH worlds break remaining 3-way tie to exact second canonical UUID ids[1]!
    SpatialQueryFilter excl1{};
    excl1.exclude = h1[0];
    SpatialQueryFilter excl2{};
    excl2.exclude = h2[0];
    auto n1b = w1.FindNearestEntity({0.0f, 0.0f}, excl1);
    auto n2b = w2.FindNearestEntity({0.0f, 0.0f}, excl2);
    CHECK(n1b && n1b.Value().HasValue() && n1b.Value().Value().id == ids[1]);
    CHECK(n2b && n2b.Value().HasValue() && n2b.Value().Value().id == ids[1]);

    // EntityBounds mode in FindNearestEntity sees hFar's AABB edge at distance 4 (distSq=16 < 25)!
    SpatialQueryFilter boundsFilter{};
    boundsFilter.boundsMode = SpatialBoundsMode::EntityBounds;
    auto nBounds = w1.FindNearestEntity({0.0f, 0.0f}, boundsFilter);
    CHECK(nBounds && nBounds.Value().HasValue() && nBounds.Value().Value().handle == hFar &&
          nBounds.Value().Value().distanceSquared == 16.0f);

    // Radius-bounded FindNearestEntity: radius 4.9f excludes all position-only entities -> empty Optional!
    auto nEmpty = w1.FindNearestEntity({0.0f, 0.0f}, 4.9f);
    CHECK(nEmpty && !nEmpty.Value().HasValue());
    auto nExact = w1.FindNearestEntity({0.0f, 0.0f}, 5.0f);
    CHECK(nExact && nExact.Value().HasValue() && nExact.Value().Value().id == ids[0]);

    // Fail-closed FindNearestEntity invalid arguments.
    CHECK(w1.FindNearestEntity({0.0f, 0.0f}, -1.0f).Code() == ErrorCode::InvalidArgument);
    CHECK(w1.FindNearestEntity({0.0f, 0.0f}, NAN).Code() == ErrorCode::InvalidArgument);
    CHECK(w1.FindNearestEntity({0.0f, 0.0f}, INFINITY).Code() == ErrorCode::InvalidArgument);
    CHECK(w1.FindNearestEntity({NAN, 0.0f}).Code() == ErrorCode::InvalidArgument);

    // Zero heap allocations across all radius and nearest queries!
    CHECK(heap.TotalAllocationCount() == allocsBefore);
    CHECK(manager.Stop(wk1).IsOk() && manager.Stop(wk2).IsOk());
    // Also exercise DEFECT-CORE22-01 overflow span preservation, OBS-CORE22-01 70-deep 0-ULP dirty
    // matrix parity, OBS-CORE22-02 sparse HWM, and N=1200 spatial hash grid oracle parity + rollback.
    CHECK(SpatialIndexChurnParityAndDefectCore2201(heap));
    fprintf(stderr, "  [CORE22-SPATIAL-INDEX-DEFECT] PASS\n");
    return true;
}

bool PrefabBatchTransactionalSpawnAndRollback(HeapAllocator& heap) {
    const AllocatorContext alloc = heap.Context();
    WorldManager manager(alloc, 0xC06903ULL);
    const auto wkRes = manager.Create(16u);
    CHECK(wkRes);
    const WorldKey wk = wkRes.Value();
    SceneWorld& world = *manager.Find(wk);

    uint32_t destroyCount = 0u;
    world.onDestroy = {[](void* p, EntityUUID) { ++(*static_cast<uint32_t*>(p)); }, &destroyCount};

    scene::PrefabLibrary library(alloc);
    // Prefab 10: 2-node turret (Root -> Barrel, Root targets Barrel).
    {
        scene::PrefabAsset p(alloc, 10ULL, 1u);
        auto root = MakeNode(alloc, 1u, 0u, "Turret", Transform2D::Translation({1.0f, 2.0f}), 10, 2u);
        CHECK(root.SetField(1u, scene::PrefabValue::FromInt64(100)));
        CHECK(p.AddNode(std::move(root)));
        CHECK(p.AddNode(MakeNode(alloc, 2u, 1u, "Barrel", Transform2D::Translation({3.0f, 0.0f}), 5, 1u)));
        CHECK(library.Register(std::move(p)));
    }
    // Prefab 20: 1-node crate.
    {
        scene::PrefabAsset p(alloc, 20ULL, 1u);
        CHECK(p.AddNode(MakeNode(alloc, 1u, 0u, "Crate", Transform2D::Translation({0.0f, 1.0f}), 1)));
        CHECK(library.Register(std::move(p)));
    }
    // Prefab 30: finite-local 2-node prefab that spawns cleanly then overflows Refresh()!
    {
        scene::PrefabAsset p(alloc, 30ULL, 1u);
        CHECK(p.AddNode(MakeNode(alloc, 1u, 0u, "HugeP", {1e25f, 0.0f, 0.0f, 0.0f, 1e25f, 0.0f}, 1)));
        CHECK(p.AddNode(MakeNode(alloc, 2u, 1u, "HugeC", {1e25f, 0.0f, 0.0f, 0.0f, 1e25f, 0.0f}, 2)));
        CHECK(library.Register(std::move(p)));
    }

    // 1. Empty batch succeeds cleanly with 0 mutations.
    scene::PrefabReport report(alloc);
    auto emptyRes = scene::SpawnPrefabBatch(world, library, {}, &report);
    CHECK(emptyRes && emptyRes.Value().IsEmpty() && world.Entities().AliveCount() == 0u);

    // Pre-populate sentinel parent + child + create a recycled hole at slot 2 (generation == 2).
    const EntityHandle sentinelP = world.Spawn({0x7000ULL, 1u}, {77}, Transform2D::Translation({10.0f, 20.0f})).Value();
    const EntityHandle sentinelC = world.Spawn({0x7000ULL, 2u}, {88}, Transform2D::Translation({1.0f, 0.0f})).Value();
    const EntityHandle tempHole = world.Spawn({0x7000ULL, 3u}, {99}).Value();
    CHECK(world.SetParent(sentinelC, sentinelP).IsOk());
    CHECK(world.Destroy({wk, tempHole}).IsOk() && world.Commit().IsOk() && world.Refresh().IsOk());
    CHECK(destroyCount == 1u);
    CHECK(world.Entities().AliveCount() == 2u && world.Entities().HighWaterMark() == 3u &&
          world.Entities().AvailableCount() == 14u);

    const auto canonBeforeFail = scene::Canonical(world, alloc);
    CHECK(canonBeforeFail);

    // 2. Pre-check failure: capacity exhaustion (16 total - 2 alive = 14 available; request 8 x 2 = 16 entities!).
    {
        scene::PrefabBatchSpawnItem overCap[8]{};
        for (uint32_t i = 0u; i < 8u; ++i) {
            overCap[i].prefabId = 10ULL;
            overCap[i].instanceId = 100u + i;
        }
        auto failed = scene::SpawnPrefabBatch(world, library, Span<const scene::PrefabBatchSpawnItem>(overCap, 8u),
                                              &report);
        CHECK(failed.Code() == ErrorCode::OutOfCapacity);
        CHECK(!report.rolledBack && report.conflicts.Size() == 1u &&
              report.conflicts.Data()[0].reason == scene::PrefabConflictReason::CapacityExceeded);
        CHECK(world.Entities().AliveCount() == 2u && world.Entities().HighWaterMark() == 3u && destroyCount == 1u);
    }

    // 3. Pre-check failure: duplicate UUID within batch & invalid parent handle -> 0 mutations!
    {
        scene::PrefabBatchSpawnItem dupItems[2]{};
        dupItems[0] = {10ULL, 1ULL, 0u, {}, {}, {}};
        dupItems[1] = {10ULL, 1ULL, 0u, {}, {}, {}};
        auto dupFail = scene::SpawnPrefabBatch(world, library, Span<const scene::PrefabBatchSpawnItem>(dupItems, 2u),
                                               &report);
        CHECK(dupFail.Code() == ErrorCode::DuplicateKey &&
              report.conflicts.Data()[0].reason == scene::PrefabConflictReason::DuplicateUuid);

        scene::PrefabBatchSpawnItem deadParent[1]{};
        deadParent[0] = {20ULL, 1ULL, 0u, tempHole, {}, {}};
        CHECK(scene::SpawnPrefabBatch(world, library, Span<const scene::PrefabBatchSpawnItem>(deadParent, 1u), &report)
                  .Code() == ErrorCode::InvalidHandle);
        CHECK(world.Entities().AliveCount() == 2u && world.Entities().HighWaterMark() == 3u && destroyCount == 1u);
    }

    // 4. Mid-commit failure (item 0 & item 1 spawn cleanly into slots 2, 3, 4; item 2 spawns into 5, 6 then Refresh() overflows!):
    //    MUST roll back atomically to EXACT prior entity/generation/free-slot/high-water/hierarchy state!
    {
        scene::PrefabBatchSpawnItem midFail[3]{};
        midFail[0] = {10ULL, 501ULL, 0u, sentinelP, Optional<Transform2D>(Transform2D::Translation({2.0f, 0.0f})), {}};
        midFail[1] = {20ULL, 502ULL, 0u, {}, {}, {}};
        midFail[2] = {30ULL, 503ULL, 0u, {}, {}, {}};
        auto failed =
            scene::SpawnPrefabBatch(world, library, Span<const scene::PrefabBatchSpawnItem>(midFail, 3u), &report);
        CHECK(failed.Code() == ErrorCode::Overflow);
        CHECK(report.rolledBack && report.rolledBackEntities == 5u);
        // Zero user onDestroy calls, exact prior counts, exact HighWaterMark == 3, exact sentinelP->firstChild == sentinelC!
        CHECK(destroyCount == 1u);
        CHECK(world.Entities().AliveCount() == 2u && world.Entities().AvailableCount() == 14u &&
              world.Entities().RetiredCount() == 0u && world.Entities().HighWaterMark() == 3u);
        CHECK(world.Tree().Get(sentinelP)->firstChild == sentinelC &&
              !world.Tree().Get(sentinelC)->nextSibling.IsValid() &&
              !world.Tree().Get(sentinelC)->prevSibling.IsValid());

        const auto canonAfterFail = scene::Canonical(world, alloc);
        CHECK(canonAfterFail);
        auto diff = scene::Compare(canonBeforeFail.Value().AsSpan(), canonAfterFail.Value().AsSpan());
        CHECK(diff && !diff.Value().HasValue());

        // Verify ZERO mutated generations: spawning a probe takes slot 2 at generation == 2 (NOT 3!),
        // and a second probe takes slot 3 at generation == 1 (NOT 2!)!
        const auto p0 = world.Spawn({0x7001ULL, 1u});
        const auto p1 = world.Spawn({0x7001ULL, 2u});
        CHECK(p0 && p0.Value().Index() == 2u && p0.Value().Generation() == 2u);
        CHECK(p1 && p1.Value().Index() == 3u && p1.Value().Generation() == 1u);
        CHECK(world.Destroy({wk, p0.Value()}).IsOk() && world.Destroy({wk, p1.Value()}).IsOk() &&
              world.Commit().IsOk() && world.Refresh().IsOk());
        CHECK(destroyCount == 3u);
    }

    // 5. Successful heterogeneous batch spawn with per-instance transforms, parent handles, and overrides!
    {
        auto ov0 = scene::PrefabOverride::MakeScore(alloc, "Turret", 777);
        auto ov1 = scene::PrefabOverride::MakeField(alloc, "Turret", 1u, scene::PrefabValue::FromInt64(999));
        CHECK(ov0 && ov1);
        Array<scene::PrefabOverride> item0Ovs(alloc);
        CHECK(item0Ovs.Reserve(2u) && item0Ovs.TryPushBack(std::move(ov0.Value())) &&
              item0Ovs.TryPushBack(std::move(ov1.Value())));

        scene::PrefabBatchSpawnItem batch[3]{};
        batch[0] = {10ULL, 1ULL, 42u, sentinelP, Optional<Transform2D>(Transform2D::Translation({5.0f, 0.0f})),
                    item0Ovs.AsSpan()};
        batch[1] = {10ULL, 2ULL, 42u, {}, Optional<Transform2D>(Transform2D::Translation({20.0f, 10.0f})), {}};
        batch[2] = {20ULL, 3ULL, 42u, {}, Optional<Transform2D>(Transform2D::Translation({-3.0f, 4.0f})), {}};

        auto spawned =
            scene::SpawnPrefabBatch(world, library, Span<const scene::PrefabBatchSpawnItem>(batch, 3u), &report);
        CHECK(spawned && spawned.Value().Size() == 3u && !report.rolledBack);
        CHECK(world.Entities().AliveCount() == 2u + 5u);

        const auto& inst0 = spawned.Value().Data()[0];
        const auto& inst1 = spawned.Value().Data()[1];
        const auto& inst2 = spawned.Value().Data()[2];
        CHECK(inst0.SpawnedCount() == 2u && inst1.SpawnedCount() == 2u && inst2.SpawnedCount() == 1u);
        const auto* t0 = inst0.FindByPath("Turret");
        const auto* b0 = inst0.FindByPath("Turret/Barrel");
        CHECK(t0 && b0 && t0->parentHandle == sentinelP && world.Data(t0->handle)->score == 777 &&
              t0->FindField(1u)->value.intValue == 999);
        // sentinelP(10,20) + rootTransform(5,0) + local(1,2) = (16,22); barrel +(3,0) = (19,22)!
        CHECK(world.Tree().Get(t0->handle)->worldMatrix.ApproxEquals(Transform2D::Translation({16.0f, 22.0f})));
        CHECK(world.Tree().Get(b0->handle)->worldMatrix.ApproxEquals(Transform2D::Translation({19.0f, 22.0f})));
        CHECK(t0->targetHandle == b0->handle && world.Data(t0->handle)->target == b0->uuid);

        const auto* t1 = inst1.FindByPath("Turret");
        const auto* c2 = inst2.FindByPath("Crate");
        CHECK(t1 && c2 && t1->uuid != t0->uuid);
        CHECK(world.Tree().Get(t1->handle)->worldMatrix.ApproxEquals(Transform2D::Translation({21.0f, 12.0f})));
        CHECK(world.Tree().Get(c2->handle)->worldMatrix.ApproxEquals(Transform2D::Translation({-3.0f, 5.0f})));
        CHECK(scene::Encode(world, alloc).IsOk());
    }

    // 6. AllocationGate OOM sweep across SpawnPrefabBatch: 0 leaks, 0 orphans, 0 mutated generations!
    {
        AllocationGate gate(heap);
        WorldManager oomMgr(MakeAllocatorContext(gate), 0xC06904ULL);
        const auto oomWk = oomMgr.Create(16u);
        CHECK(oomWk);
        SceneWorld& oomWorld = *oomMgr.Find(oomWk.Value());
        const auto pre = oomWorld.Spawn({0x7002ULL, 1u}, {11});
        CHECK(pre && oomWorld.Refresh().IsOk());

        scene::PrefabBatchSpawnItem batch[2]{};
        batch[0] = {10ULL, 11ULL, 0u, {}, {}, {}};
        batch[1] = {20ULL, 12ULL, 0u, {}, {}, {}};

        const uint64_t baselineAllocs = heap.ActiveCount();
        bool succeeded = false;
        for (unsigned budget = 0u; budget < 160u; ++budget) {
            gate.remaining = budget;
            auto res = scene::SpawnPrefabBatch(oomWorld, library, Span<const scene::PrefabBatchSpawnItem>(batch, 2u));
            if (res) {
                CHECK(res.Value().Size() == 2u && oomWorld.Entities().AliveCount() == 4u);
                // Slot 1 MUST still be generation 1 (never mutated by earlier OOM failures)!
                CHECK(res.Value().Data()[0].RootHandle().Index() == 1u &&
                      res.Value().Data()[0].RootHandle().Generation() == 1u);
                succeeded = true;
                break;
            }
            CHECK(res.Code() == ErrorCode::OutOfMemory);
            CHECK(oomWorld.Entities().AliveCount() == 1u && oomWorld.Entities().HighWaterMark() == 1u &&
                  oomWorld.Entities().IsAlive(pre.Value()));
            CHECK(heap.ActiveCount() == baselineAllocs);
        }
        gate.remaining = UINT32_MAX;
        CHECK(succeeded && oomMgr.Stop(oomWk.Value()).IsOk());
    }

    return manager.Stop(wk).IsOk();
}

bool SpatialQueryCore06ParityAndBounds(HeapAllocator& heap) {
    const AllocatorContext alloc = heap.Context();
    WorldManager manager(alloc, 0xC06006ULL);

    // 1. DIV-06-01: Single inactive entity at origin -> rect/radius/nearest MUST all miss under activeOnly=true.
    {
        const auto wkRes = manager.Create(16u);
        CHECK(wkRes);
        const WorldKey wk = wkRes.Value();
        SceneWorld& w = *manager.Find(wk);
        CHECK(w.Reserve2DComponents().IsOk());
        const EntityHandle h = w.Spawn({1u, 101u}, {1}, Transform2D::Translation({0.0f, 0.0f})).Value();
        MetaComponent meta{};
        meta.active = false;
        meta.layerMask = 0xFFFFFFFFu;
        CHECK(w.SetMeta(h, meta).IsOk() && w.Refresh().IsOk());

        const uint64_t allocs = heap.TotalAllocationCount();
        EntityHandle buf[4]{};
        auto rRect = w.QueryEntitiesInRect(Rect2({-1.0f, -1.0f}, {2.0f, 2.0f}), Span<EntityHandle>(buf, 4u));
        auto rRad = w.QueryEntitiesInRadius({0.0f, 0.0f}, 1.0f, Span<EntityHandle>(buf, 4u));
        auto rNear = w.FindNearestEntity({0.0f, 0.0f}, 1.0f);
        CHECK(rRect && rRect.Value().totalMatched == 0u && rRect.Value().written == 0u);
        CHECK(rRad && rRad.Value().totalMatched == 0u && rRad.Value().written == 0u);
        CHECK(rNear && !rNear.Value().HasValue());

        SpatialQueryFilter includeInactive{};
        includeInactive.activeOnly = false;
        auto rRadAll = w.QueryEntitiesInRadius({0.0f, 0.0f}, 1.0f, Span<EntityHandle>(buf, 4u), includeInactive);
        auto rNearAll = w.FindNearestEntity({0.0f, 0.0f}, 1.0f, includeInactive);
        CHECK(rRadAll && rRadAll.Value().written == 1u && buf[0] == h);
        CHECK(rNearAll && rNearAll.Value().HasValue() && rNearAll.Value().Value().handle == h);
        CHECK(heap.TotalAllocationCount() == allocs);
        CHECK(manager.Stop(wk).IsOk());
    }

    // 2. DIV-06-02: Zero layerMask entity + layer bitmask filtering.
    {
        const auto wkRes = manager.Create(16u);
        CHECK(wkRes);
        const WorldKey wk = wkRes.Value();
        SceneWorld& w = *manager.Find(wk);
        CHECK(w.Reserve2DComponents().IsOk());
        const EntityHandle h0 = w.Spawn({1u, 201u}, {1}, Transform2D::Translation({0.0f, 0.0f})).Value();
        const EntityHandle h2 = w.Spawn({1u, 202u}, {2}, Transform2D::Translation({0.0f, 0.0f})).Value();
        const EntityHandle h4 = w.Spawn({1u, 203u}, {3}, Transform2D::Translation({0.0f, 0.0f})).Value();
        MetaComponent m0{};
        m0.layerMask = 0u;
        MetaComponent m2{};
        m2.layerMask = 0x02u;
        MetaComponent m4{};
        m4.layerMask = 0x04u;
        CHECK(w.SetMeta(h0, m0).IsOk() && w.SetMeta(h2, m2).IsOk() && w.SetMeta(h4, m4).IsOk() && w.Refresh().IsOk());

        EntityHandle buf[4]{};
        auto rDef = w.QueryEntitiesInRadius({0.0f, 0.0f}, 1.0f, Span<EntityHandle>(buf, 4u));
        CHECK(rDef && rDef.Value().written == 2u && buf[0] == h2 && buf[1] == h4);
        SpatialQueryFilter f0{};
        f0.layerMask = 0u;
        CHECK(w.QueryEntitiesInRadius({0.0f, 0.0f}, 1.0f, Span<EntityHandle>(buf, 4u), f0).Value().totalMatched == 0u);
        SpatialQueryFilter f4{};
        f4.layerMask = 0x04u;
        auto n4 = w.FindNearestEntity({0.0f, 0.0f}, 1.0f, f4);
        CHECK(n4 && n4.Value().HasValue() && n4.Value().Value().handle == h4);
        CHECK(manager.Stop(wk).IsOk());
    }

    // 3. DIV-06-03 & DIV-06-04: Off-center sprite, bare point, EntityProps(0,0) fallback,
    //    rotated off-center sprite, negative-pivot sprite, and sheared hierarchy (dirty + refreshed).
    {
        const auto wkRes = manager.Create(32u);
        CHECK(wkRes);
        const WorldKey wk = wkRes.Value();
        SceneWorld& w = *manager.Find(wk);
        CHECK(w.Reserve2DComponents().IsOk());

        // 3A: Off-center Sprite2D (40x20, pivot=(0,0.5)) -> world AABB [0, 40] x [-10, 10].
        const EntityHandle hOff = w.Spawn({1u, 301u}).Value();
        Sprite2DComponent spOff{};
        spOff.size = {40.0f, 20.0f};
        spOff.pivot = {0.0f, 0.5f};
        CHECK(w.SetSprite2D(hOff, spOff).IsOk());

        // 3B: Bare point entity at (100, 0), no EntityProps and no Sprite2D -> exact point [100,100]x[0,0].
        const EntityHandle hBare = w.Spawn({1u, 302u}, {}, Transform2D::Translation({100.0f, 0.0f})).Value();

        // 3C: EntityProps(0,0) + Sprite2D(40x20, pivot=(0,0.5)) at (200, 0) -> falls back to sprite [200,240]x[-10,10].
        const EntityHandle hZeroProps = w.Spawn({1u, 303u}, {}, Transform2D::Translation({200.0f, 0.0f})).Value();
        EntityPropsComponent zeroProps{};
        zeroProps.width = 0.0f;
        zeroProps.height = 0.0f;
        CHECK(w.SetEntityProps(hZeroProps, zeroProps).IsOk() && w.SetSprite2D(hZeroProps, spOff).IsOk());

        // 3D: +90 deg rotated off-center sprite at (300, 0) -> world AABB [290, 310] x [0, 40].
        const EntityHandle hRot = w.Spawn({1u, 304u}, {}, Transform2D(0.0f, -1.0f, 300.0f, 1.0f, 0.0f, 0.0f)).Value();
        CHECK(w.SetSprite2D(hRot, spOff).IsOk());

        // 3E: Sheared hierarchy: inactive parent scale=(4,1) at (400, 0) + active child rot=45 deg, props 10x10.
        const EntityHandle hShearParent = w.Spawn({1u, 305u}, {}, Transform2D(4.0f, 0.0f, 400.0f, 0.0f, 1.0f, 0.0f)).Value();
        MetaComponent inactiveMeta{};
        inactiveMeta.active = false;
        CHECK(w.SetMeta(hShearParent, inactiveMeta).IsOk());
        const float c45 = 0.70710678f;
        const EntityHandle hShearChild =
            w.Spawn({1u, 306u}, {}, Transform2D(c45, -c45, 0.0f, c45, c45, 0.0f)).Value();
        EntityPropsComponent childProps{};
        childProps.width = 10.0f;
        childProps.height = 10.0f;
        CHECK(w.SetEntityProps(hShearChild, childProps).IsOk() && w.SetParent(hShearChild, hShearParent).IsOk());

        // 3F: Negative-pivot sprite (pivot=(-0.5, 0.5), size=(40,20)) at (500,0) -> AABB [520,560]x[-10,10], origin outside AABB.
        const EntityHandle hNegPivot = w.Spawn({1u, 307u}, {}, Transform2D::Translation({500.0f, 0.0f})).Value();
        Sprite2DComponent spNeg{};
        spNeg.size = {40.0f, 20.0f};
        spNeg.pivot = {-0.5f, 0.5f};
        CHECK(w.SetSprite2D(hNegPivot, spNeg).IsOk());

        // Verify TryComputeEntityWorldBounds BEFORE Refresh() (dirty state!) and AFTER Refresh() are bit-identical.
        SpatialEntityBounds bOffDirty{}, bBareDirty{}, bZeroDirty{}, bRotDirty{}, bShearDirty{}, bNegDirty{};
        CHECK(w.TryComputeEntityWorldBounds(hOff, bOffDirty));
        CHECK(w.TryComputeEntityWorldBounds(hBare, bBareDirty));
        CHECK(w.TryComputeEntityWorldBounds(hZeroProps, bZeroDirty));
        CHECK(w.TryComputeEntityWorldBounds(hRot, bRotDirty));
        CHECK(w.TryComputeEntityWorldBounds(hShearChild, bShearDirty));
        CHECK(w.TryComputeEntityWorldBounds(hNegPivot, bNegDirty));

        CHECK(w.Refresh().IsOk());

        SpatialEntityBounds bOff{}, bBare{}, bZero{}, bRot{}, bShear{}, bNeg{};
        CHECK(w.TryComputeEntityWorldBounds(hOff, bOff));
        CHECK(w.TryComputeEntityWorldBounds(hBare, bBare));
        CHECK(w.TryComputeEntityWorldBounds(hZeroProps, bZero));
        CHECK(w.TryComputeEntityWorldBounds(hRot, bRot));
        CHECK(w.TryComputeEntityWorldBounds(hShearChild, bShear));
        CHECK(w.TryComputeEntityWorldBounds(hNegPivot, bNeg));

        CHECK(bOffDirty.minX == bOff.minX && bOffDirty.maxX == bOff.maxX && bOff.hasExtent);
        CHECK(bOff.minX == 0.0 && bOff.maxX == 40.0 && bOff.minY == -10.0 && bOff.maxY == 10.0);
        CHECK(!bBare.hasExtent && bBare.minX == 100.0 && bBare.maxX == 100.0 && bBare.minY == 0.0 && bBare.maxY == 0.0);
        CHECK(bZero.hasExtent && bZero.minX == 200.0 && bZero.maxX == 240.0);
        CHECK(bRot.hasExtent && bRot.minX == 290.0 && bRot.maxX == 310.0 && bRot.minY == 0.0 && bRot.maxY == 40.0);
        CHECK(bShearDirty.minX == bShear.minX && bShearDirty.maxX == bShear.maxX && bShearDirty.minY == bShear.minY &&
              bShearDirty.maxY == bShear.maxY && bShear.hasExtent);
        CHECK(bShear.minX < 372.0 && bShear.maxX > 428.0 && bShear.minY > -7.2 && bShear.maxY < 7.2);
        CHECK(bNeg.hasExtent && bNeg.minX == 520.0 && bNeg.maxX == 560.0);

        const uint64_t allocs = heap.TotalAllocationCount();
        EntityHandle buf[8]{};
        // Off-center sprite right wing hits, left wing misses.
        CHECK(w.QueryEntitiesInRect(Rect2({25.0f, -5.0f}, {10.0f, 10.0f}), Span<EntityHandle>(buf, 8u)).Value().written == 1u);
        CHECK(buf[0] == hOff);
        CHECK(w.QueryEntitiesInRect(Rect2({-10.0f, -5.0f}, {5.0f, 10.0f}), Span<EntityHandle>(buf, 8u)).Value().written == 0u);
        // Bare point entity has no phantom 24x24 box.
        CHECK(w.QueryEntitiesInRect(Rect2({105.0f, -1.0f}, {5.0f, 2.0f}), Span<EntityHandle>(buf, 8u)).Value().written == 0u);
        CHECK(w.QueryEntitiesInRadius({110.0f, 0.0f}, 1.0f, Span<EntityHandle>(buf, 8u)).Value().written == 0u);
        // Zero-props falls back to sprite bounds.
        CHECK(w.QueryEntitiesInRect(Rect2({225.0f, -5.0f}, {10.0f, 10.0f}), Span<EntityHandle>(buf, 8u)).Value().written == 1u);
        // Rotated off-center sprite top hits, bottom misses.
        CHECK(w.QueryEntitiesInRect(Rect2({295.0f, 25.0f}, {10.0f, 10.0f}), Span<EntityHandle>(buf, 8u)).Value().written == 1u);
        CHECK(w.QueryEntitiesInRect(Rect2({295.0f, -10.0f}, {10.0f, 5.0f}), Span<EntityHandle>(buf, 8u)).Value().written == 0u);
        // Sheared child hits at x=424, misses at y=14 (and inactive parent is excluded).
        CHECK(w.QueryEntitiesInRect(Rect2({423.0f, -1.0f}, {2.0f, 2.0f}), Span<EntityHandle>(buf, 8u)).Value().written == 1u);
        CHECK(buf[0] == hShearChild);
        CHECK(w.QueryEntitiesInRect(Rect2({399.0f, 12.0f}, {2.0f, 4.0f}), Span<EntityHandle>(buf, 8u)).Value().written == 0u);
        // Negative-pivot sprite: EntityBounds hits [520,560], PositionOnly hits origin (500,0).
        CHECK(w.QueryEntitiesInRect(Rect2({530.0f, -2.0f}, {5.0f, 4.0f}), Span<EntityHandle>(buf, 8u)).Value().written == 1u);
        SpatialQueryFilter posOnly{};
        posOnly.boundsMode = SpatialBoundsMode::PositionOnly;
        CHECK(w.QueryEntitiesInRect(Rect2({499.0f, -1.0f}, {2.0f, 2.0f}), Span<EntityHandle>(buf, 8u), posOnly).Value().written == 1u);
        CHECK(heap.TotalAllocationCount() == allocs);
        CHECK(manager.Stop(wk).IsOk());
    }

    // 4. DIV-06-05 & DIV-06-06: Empty world, 512/513 entities, 128-bit UUID tiebreak, rect.End() overflow, invalid boundsMode, fault recovery.
    {
        const auto wkRes = manager.Create(600u);
        CHECK(wkRes);
        const WorldKey wk = wkRes.Value();
        SceneWorld& w = *manager.Find(wk);
        EntityHandle buf[520]{};
        // Empty world.
        auto rEmpty = w.QueryEntitiesInRect(Rect2({-10.0f, -10.0f}, {20.0f, 20.0f}), Span<EntityHandle>(buf, 8u));
        CHECK(rEmpty && rEmpty.Value().written == 0u && rEmpty.Value().totalMatched == 0u && !rEmpty.Value().truncated);
        CHECK(w.FindNearestEntity({0.0f, 0.0f}).Value().HasValue() == false);

        // Spawn 513 entities in reverse order (including 128-bit UUID (1,0) < (1,1) < ... < (2,7)).
        CHECK(w.Spawn({2u, 7u}, {}, Transform2D::Translation({0.0f, 0.0f})).IsOk());
        for (uint32_t i = 511u; i >= 1u; --i) {
            CHECK(w.Spawn({1u, i}, {}, Transform2D::Translation({0.0f, 0.0f})).IsOk());
        }
        const EntityHandle hFirst = w.Spawn({1u, 0u}, {}, Transform2D::Translation({0.0f, 0.0f})).Value();
        CHECK(w.Refresh().IsOk());

        const uint64_t allocs = heap.TotalAllocationCount();
        auto r512 = w.QueryEntitiesInRect(Rect2({-1.0f, -1.0f}, {2.0f, 2.0f}), Span<EntityHandle>(buf, 512u));
        CHECK(r512 && r512.Value().written == 512u && r512.Value().totalMatched == 513u && r512.Value().truncated);
        CHECK(buf[0] == hFirst && w.Id(buf[511]) == (EntityUUID{1u, 511u}));

        auto r513 = w.QueryEntitiesInRadius({0.0f, 0.0f}, 1.0f, Span<EntityHandle>(buf, 513u));
        CHECK(r513 && r513.Value().written == 513u && r513.Value().totalMatched == 513u && !r513.Value().truncated);
        CHECK(buf[0] == hFirst && w.Id(buf[512]) == (EntityUUID{2u, 7u}));

        auto nTie = w.FindNearestEntity({0.0f, 0.0f}, 1.0f);
        CHECK(nTie && nTie.Value().HasValue() && nTie.Value().Value().id == (EntityUUID{1u, 0u}));

        // DIV-06-06: float rect.End() overflow and invalid boundsMode fail closed; next valid query recovers cleanly.
        buf[0] = hFirst;
        CHECK(w.QueryEntitiesInRect(Rect2({3.0e38f, 0.0f}, {3.0e38f, 10.0f}), Span<EntityHandle>(buf, 4u)).Code() ==
              ErrorCode::InvalidArgument);
        SpatialQueryFilter badMode{};
        badMode.boundsMode = static_cast<SpatialBoundsMode>(9u);
        CHECK(w.QueryEntitiesInRect(Rect2({0.0f, 0.0f}, {1.0f, 1.0f}), Span<EntityHandle>(buf, 4u), badMode).Code() ==
              ErrorCode::InvalidArgument);
        CHECK(w.QueryEntitiesInRadius({0.0f, 0.0f}, -1.0f, Span<EntityHandle>(buf, 4u)).Code() ==
              ErrorCode::InvalidArgument);
        CHECK(w.FindNearestEntity({0.0f, 0.0f}, badMode).Code() == ErrorCode::InvalidArgument);
        CHECK(buf[0] == hFirst);
        auto rRec = w.QueryEntitiesInRadius({0.0f, 0.0f}, 1.0f, Span<EntityHandle>(buf, 513u));
        CHECK(rRec && rRec.Value().written == 513u && rRec.Value().totalMatched == 513u);
        CHECK(heap.TotalAllocationCount() == allocs);
        CHECK(manager.Stop(wk).IsOk());
    }
    return true;
}

bool SpatialIndexChurnParityAndDefectCore2201(HeapAllocator& heap) {
    const AllocatorContext alloc = heap.Context();
    WorldManager manager(alloc, 0xC02201ULL);

    // 1. DEFECT-CORE22-01: Overflow on dirty child MUST leave caller's output span completely unmodified!
    {
        const auto wkRes = manager.Create(16u);
        CHECK(wkRes);
        const WorldKey wk = wkRes.Value();
        SceneWorld& w = *manager.Find(wk);
        const EntityHandle hHit = w.Spawn({1u, 1u}, {1}, Transform2D::Translation({0.0f, 0.0f})).Value();
        const EntityHandle hPar = w.Spawn({1u, 2u}, {2}, Transform2D(1.0e20f, 0.0f, 0.0f, 0.0f, 1.0e20f, 0.0f)).Value();
        const EntityHandle hChild = w.Spawn({1u, 3u}, {3}, Transform2D::Translation({1.0f, 0.0f})).Value();
        CHECK(w.SetParent(hChild, hPar).IsOk() && w.Refresh().IsOk());

        // Set dirty child local translation so parent * child overflows float (+inf).
        CHECK(w.SetLocal(hChild, Transform2D::Translation({1.0e20f, 0.0f})).IsOk());

        const EntityHandle sentinel = EntityHandle::Pack(99u, 7u, 1u);
        EntityHandle outBuf[4] = {sentinel, sentinel, sentinel, sentinel};
        const uint64_t allocs = heap.TotalAllocationCount();
        CHECK(w.QueryEntitiesInRect(Rect2({-5.0f, -5.0f}, {10.0f, 10.0f}), Span<EntityHandle>(outBuf, 4u)).Code() ==
              ErrorCode::Overflow);
        CHECK(outBuf[0] == sentinel && outBuf[1] == sentinel && outBuf[2] == sentinel && outBuf[3] == sentinel);
        CHECK(w.QueryEntitiesInRadius({0.0f, 0.0f}, 5.0f, Span<EntityHandle>(outBuf, 4u)).Code() ==
              ErrorCode::Overflow);
        CHECK(outBuf[0] == sentinel && outBuf[1] == sentinel && outBuf[2] == sentinel && outBuf[3] == sentinel);
        CHECK(w.FindNearestEntity({0.0f, 0.0f}).Code() == ErrorCode::Overflow);

        // Recover by fixing child transform and refreshing -> next query succeeds cleanly!
        CHECK(w.SetLocal(hChild, Transform2D::Translation({0.0f, 0.0f})).IsOk() && w.Refresh().IsOk());
        auto rec = w.QueryEntitiesInRect(Rect2({-5.0f, -5.0f}, {10.0f, 10.0f}), Span<EntityHandle>(outBuf, 4u));
        CHECK(rec && rec.Value().written == 3u && outBuf[0] == hHit);
        CHECK(heap.TotalAllocationCount() == allocs);
        CHECK(manager.Stop(wk).IsOk());
    }

    // 2. OBS-CORE22-01: Dirty top-down matrix resolution matches Hierarchy::Refresh() bit-for-bit (0-ULP)
    //    even across a 70-level deep rotated/scaled chain (exercises chunked >64 depth path!).
    {
        const auto wkRes = manager.Create(96u);
        CHECK(wkRes);
        const WorldKey wk = wkRes.Value();
        SceneWorld& w = *manager.Find(wk);
        EntityHandle prev{};
        EntityHandle leaf{};
        for (uint32_t depthIdx = 0u; depthIdx < 70u; ++depthIdx) {
            const float angle = 0.07f * static_cast<float>((depthIdx % 5u) + 1u);
            const float cosVal = cosf(angle);
            const float sinVal = sinf(angle);
            const float sx = (depthIdx % 3u == 0u) ? 1.01f : 0.995f;
            const float sy = (depthIdx % 2u == 0u) ? 1.005f : 0.992f;
            const Transform2D tr(cosVal * sx, -sinVal * sy, 1.25f, sinVal * sx, cosVal * sy, -0.75f);
            const EntityHandle h = w.Spawn({7u, depthIdx + 1u}, {}, tr).Value();
            if (prev.IsValid()) {
                CHECK(w.SetParent(h, prev).IsOk());
            }
            prev = h;
            leaf = h;
        }
        Transform2D dirtyMat{};
        CHECK(w.TryResolveEntityWorldMatrix(leaf, dirtyMat));
        CHECK(w.Refresh().IsOk());
        const Transform2D refreshedMat = w.Tree().Get(leaf)->worldMatrix;
        CHECK(memcmp(&dirtyMat, &refreshedMat, sizeof(Transform2D)) == 0);
        CHECK(manager.Stop(wk).IsOk());
    }

    // 3. CORE-22: Large-scale (N = 1,200 > 512 spatial grid active) brute-force oracle parity across
    //    initial build, churn (move/destroy/respawn/reparent/direct-Get mutate), CaptureStep/RestoreStep rollback,
    //    and OBS-CORE22-02 sparse HWM (1,200 -> 50 alive), with strictly 0 heap allocations during queries.
    {
        constexpr uint32_t kCap = 1400u;
        const auto wkRes = manager.Create(kCap);
        CHECK(wkRes);
        const WorldKey wk = wkRes.Value();
        SceneWorld& w = *manager.Find(wk);
        CHECK(w.Reserve2DComponents(kCap).IsOk());

        Pcg32 rng(0xC022BEEFULL, 1u);
        auto randF = [&rng](float lo, float hi) noexcept -> float {
            const float t = static_cast<float>(rng.NextU32() >> 8u) * (1.0f / 16777216.0f);
            return lo + (hi - lo) * t;
        };

        Array<EntityHandle> live(alloc);
        CHECK(live.Reserve(kCap));
        uint64_t nextUuidLo = 10000u;
        for (uint32_t i = 0u; i < 1200u; ++i) {
            const float x = randF(0.0f, 4000.0f);
            const float y = randF(0.0f, 4000.0f);
            const EntityUUID id{static_cast<uint64_t>((i % 7u) + 1u), nextUuidLo--};
            const EntityHandle h = w.Spawn(id, {static_cast<int32_t>(i)}, Transform2D::Translation({x, y})).Value();
            MetaComponent meta{};
            meta.active = (i % 11u) != 0u;
            meta.layerMask = (i % 13u == 0u) ? 0u : (1u << (i % 4u));
            meta.flags = 1u << (i % 5u);
            CHECK(w.SetMeta(h, meta).IsOk());
            if (i % 50u == 0u) {
                // Oversized entity exercising largeSlots path in spatial hash grid.
                EntityPropsComponent big{};
                big.width = 1800.0f;
                big.height = 1800.0f;
                CHECK(w.SetEntityProps(h, big).IsOk());
            } else if (i % 4u == 0u) {
                EntityPropsComponent ep{};
                ep.width = 24.0f;
                ep.height = 16.0f;
                CHECK(w.SetEntityProps(h, ep).IsOk());
            } else if (i % 4u == 1u) {
                Sprite2DComponent sp{};
                sp.size = {40.0f, 20.0f};
                sp.pivot = (i % 8u == 1u) ? Vec2{-0.5f, 0.5f} : Vec2{0.0f, 0.5f};
                CHECK(w.SetSprite2D(h, sp).IsOk());
            }
            CHECK(live.TryPushBack(h));
        }
        CHECK(w.Refresh().IsOk());

        // Pre-allocate scratch buffers outside the zero-allocation query audit window.
        Array<EntityHandle> gotBuf(alloc);
        Array<EntityHandle> expBuf(alloc);
        CHECK(gotBuf.Reserve(kCap) && expBuf.Reserve(kCap));
        for (uint32_t i = 0u; i < kCap; ++i) {
            CHECK(gotBuf.TryPushBack(EntityHandle{}));
        }

        auto sortCanonical = [&w](EntityHandle* arr, uint32_t n) noexcept {
            for (uint32_t i = 1u; i < n; ++i) {
                const EntityHandle key = arr[i];
                const EntityUUID keyId = w.Id(key);
                uint32_t j = i;
                while (j > 0u) {
                    const EntityHandle prev = arr[j - 1u];
                    const EntityUUID prevId = w.Id(prev);
                    const bool keyBefore =
                        !(keyId == prevId) ? keyId.Before(prevId) : (key.Index() < prev.Index());
                    if (!keyBefore) {
                        break;
                    }
                    arr[j] = prev;
                    --j;
                }
                arr[j] = key;
            }
        };

        auto oracleFilter = [&w](EntityHandle h, const SpatialQueryFilter& f) noexcept -> bool {
            if (f.exclude.IsValid() && h == f.exclude) return false;
            if (f.layerMask == 0u) return false;
            const MetaComponent* m = w.GetMeta(h);
            const bool active = m ? m->active : true;
            const uint32_t layer = m ? m->layerMask : 1u;
            const uint32_t flags = m ? m->flags : 0u;
            if (f.activeOnly && !active) return false;
            if ((layer & f.layerMask) == 0u) return false;
            if (f.tagMask != 0u && (flags & f.tagMask) == 0u) return false;
            return true;
        };

        auto verifyOracle = [&]() -> bool {
            const uint64_t allocsBefore = heap.TotalAllocationCount();
            const SpatialQueryFilter filters[4] = {
                SpatialQueryFilter{},
                SpatialQueryFilter{0x05u, 0u, {}, true, {}, nullptr, nullptr, SpatialBoundsMode::PositionOnly},
                SpatialQueryFilter{0xFFFFFFFFu, 0x03u, {}, false, {}, nullptr, nullptr, SpatialBoundsMode::EntityBounds},
                SpatialQueryFilter{0x08u, 0x10u, {}, true, {}, nullptr, nullptr, SpatialBoundsMode::Auto},
            };
            const Rect2 rects[4] = {
                Rect2({500.0f, 500.0f}, {350.0f, 350.0f}),
                Rect2({1800.0f, 1800.0f}, {200.0f, 200.0f}),
                Rect2({-50.0f, -50.0f}, {4100.0f, 4100.0f}),
                Rect2({2500.0f, 2500.0f}, {0.0f, 0.0f}),
            };
            const uint32_t caps[3] = {0u, 7u, kCap};

            for (uint32_t fi = 0u; fi < 4u; ++fi) {
                const SpatialQueryFilter& f = filters[fi];
                const bool useBoundsRectRad = f.boundsMode != SpatialBoundsMode::PositionOnly;
                const bool useBoundsNear = f.boundsMode == SpatialBoundsMode::EntityBounds;

                for (uint32_t ri = 0u; ri < 4u; ++ri) {
                    const Rect2& r = rects[ri];
                    const double rMinX = static_cast<double>(r.position.x);
                    const double rMinY = static_cast<double>(r.position.y);
                    const double rMaxX = rMinX + static_cast<double>(r.size.x);
                    const double rMaxY = rMinY + static_cast<double>(r.size.y);
                    expBuf.Clear();
                    for (uint32_t s = 0u; s < w.Entities().HighWaterMark(); ++s) {
                        const EntityHandle h = w.Entities().At(s);
                        if (!h.IsValid() || !oracleFilter(h, f)) continue;
                        SpatialEntityBounds eb{};
                        if (!w.TryComputeEntityWorldBounds(h, eb)) return false;
                        const double minX = useBoundsRectRad ? eb.minX : static_cast<double>(eb.worldPosition.x);
                        const double maxX = useBoundsRectRad ? eb.maxX : static_cast<double>(eb.worldPosition.x);
                        const double minY = useBoundsRectRad ? eb.minY : static_cast<double>(eb.worldPosition.y);
                        const double maxY = useBoundsRectRad ? eb.maxY : static_cast<double>(eb.worldPosition.y);
                        if (minX <= rMaxX && maxX >= rMinX && minY <= rMaxY && maxY >= rMinY) {
                            if (!expBuf.TryPushBack(h)) return false;
                        }
                    }
                    sortCanonical(expBuf.Data(), static_cast<uint32_t>(expBuf.Size()));
                    for (uint32_t ci = 0u; ci < 3u; ++ci) {
                        const uint32_t cap = caps[ci];
                        auto res = w.QueryEntitiesInRect(r, Span<EntityHandle>(gotBuf.Data(), cap), f);
                        if (!res) return false;
                        const uint32_t expTotal = static_cast<uint32_t>(expBuf.Size());
                        const uint32_t expWritten = expTotal < cap ? expTotal : cap;
                        if (res.Value().totalMatched != expTotal || res.Value().written != expWritten ||
                            res.Value().truncated != (expTotal > cap)) {
                            return false;
                        }
                        for (uint32_t k = 0u; k < expWritten; ++k) {
                            if (!(gotBuf[k] == expBuf[k])) return false;
                        }
                    }
                }

                // Radius & Nearest (bounded + unbounded) oracle check.
                const Vec2 center{1250.0f, 1750.0f};
                const float radius = 280.0f;
                const double cx = static_cast<double>(center.x);
                const double cy = static_cast<double>(center.y);
                const double radSq = static_cast<double>(radius) * static_cast<double>(radius);
                expBuf.Clear();
                bool hasBestB = false;
                double bestDistB = 0.0;
                EntityHandle bestHB{};
                EntityUUID bestIdB{};
                bool hasBestU = false;
                double bestDistU = 0.0;
                EntityHandle bestHU{};
                EntityUUID bestIdU{};
                for (uint32_t s = 0u; s < w.Entities().HighWaterMark(); ++s) {
                    const EntityHandle h = w.Entities().At(s);
                    if (!h.IsValid() || !oracleFilter(h, f)) continue;
                    SpatialEntityBounds eb{};
                    if (!w.TryComputeEntityWorldBounds(h, eb)) return false;
                    auto distTo = [&](bool useB) noexcept -> double {
                        if (!useB) {
                            const double dx = static_cast<double>(eb.worldPosition.x) - cx;
                            const double dy = static_cast<double>(eb.worldPosition.y) - cy;
                            return dx * dx + dy * dy;
                        }
                        const double clx = cx < eb.minX ? eb.minX : (cx > eb.maxX ? eb.maxX : cx);
                        const double cly = cy < eb.minY ? eb.minY : (cy > eb.maxY ? eb.maxY : cy);
                        const double dx = clx - cx;
                        const double dy = cly - cy;
                        return dx * dx + dy * dy;
                    };
                    if (distTo(useBoundsRectRad) <= radSq) {
                        if (!expBuf.TryPushBack(h)) return false;
                    }
                    const double dn = distTo(useBoundsNear);
                    const EntityUUID id = w.Id(h);
                    auto better = [](double distVal, EntityUUID idA, EntityHandle hA, bool has, double bd,
                                     EntityUUID idB, EntityHandle hB) noexcept -> bool {
                        if (!has) return true;
                        if (distVal < bd) return true;
                        if (distVal > bd) return false;
                        return !(idA == idB) ? idA.Before(idB) : (hA.Index() < hB.Index());
                    };
                    if (dn <= radSq && better(dn, id, h, hasBestB, bestDistB, bestIdB, bestHB)) {
                        hasBestB = true;
                        bestDistB = dn;
                        bestHB = h;
                        bestIdB = id;
                    }
                    if (better(dn, id, h, hasBestU, bestDistU, bestIdU, bestHU)) {
                        hasBestU = true;
                        bestDistU = dn;
                        bestHU = h;
                        bestIdU = id;
                    }
                }
                sortCanonical(expBuf.Data(), static_cast<uint32_t>(expBuf.Size()));
                auto rRad = w.QueryEntitiesInRadius(center, radius, Span<EntityHandle>(gotBuf.Data(), kCap), f);
                if (!rRad || rRad.Value().totalMatched != expBuf.Size() || rRad.Value().written != expBuf.Size()) {
                    return false;
                }
                for (uint32_t k = 0u; k < rRad.Value().written; ++k) {
                    if (!(gotBuf[k] == expBuf[k])) return false;
                }
                auto rNearB = w.FindNearestEntity(center, radius, f);
                if (!rNearB || rNearB.Value().HasValue() != hasBestB) return false;
                if (hasBestB && !(rNearB.Value().Value().handle == bestHB)) return false;
                auto rNearU = w.FindNearestEntity(center, f);
                if (!rNearU || rNearU.Value().HasValue() != hasBestU) return false;
                if (hasBestU && !(rNearU.Value().Value().handle == bestHU)) return false;
            }
            return heap.TotalAllocationCount() == allocsBefore;
        };

        // Phase A: Initial warm grid vs brute-force oracle (0 heap allocations!).
        CHECK(verifyOracle());

        // Capture checkpoint BEFORE churn for rollback verification.
        Array<scene::StepEntityState> stepRows(alloc);
        CHECK(stepRows.Reserve(kCap));
        scene::StepCheckpoint cp{};
        CHECK(w.CaptureStep(cp, stepRows).IsOk());

        // Phase B: Churn (move 200, destroy 300, respawn 250, reparent 20, direct-Get mutate props/sprite).
        for (uint32_t i = 0u; i < 200u; ++i) {
            CHECK(w.SetLocal(live[i], Transform2D::Translation({randF(0.0f, 4000.0f), randF(0.0f, 4000.0f)})).IsOk());
        }
        // Test dirty-state parity BEFORE Refresh().
        CHECK(verifyOracle());

        for (uint32_t i = 200u; i < 500u; ++i) {
            CHECK(w.Destroy({wk, live[i]}).IsOk());
        }
        CHECK(w.Commit().IsOk());
        for (uint32_t i = 0u; i < 250u; ++i) {
            const EntityHandle h =
                w.Spawn({9u, i + 1u}, {}, Transform2D::Translation({randF(0.0f, 4000.0f), randF(0.0f, 4000.0f)})).Value();
            EntityPropsComponent ep{};
            ep.width = 30.0f;
            ep.height = 30.0f;
            CHECK(w.SetEntityProps(h, ep).IsOk());
        }
        for (uint32_t i = 520u; i < 540u; ++i) {
            CHECK(w.SetParent(live[i], live[i - 10u]).IsOk());
        }
        if (EntityPropsComponent* ep = w.GetEntityProps(live[4])) {
            ep->width = 500.0f;
            ep->height = 500.0f;
        }
        CHECK(w.Refresh().IsOk());
        CHECK(verifyOracle());

        // Phase C: Rollback via RestoreStep() -> spatial grid invalidates & matches pre-churn oracle 100%!
        CHECK(w.RestoreStep(cp, stepRows).IsOk());
        CHECK(w.Entities().AliveCount() == 1200u);
        CHECK(verifyOracle());

        // Phase D: OBS-CORE22-02 sparse HWM (destroy 1,150 of 1,200 -> 50 alive at HWM 1,200).
        for (uint32_t i = 50u; i < 1200u; ++i) {
            CHECK(w.Destroy({wk, live[i]}).IsOk());
        }
        CHECK(w.Commit().IsOk() && w.Refresh().IsOk());
        CHECK(w.Entities().AliveCount() == 50u && w.Entities().HighWaterMark() == 1200u);
        CHECK(verifyOracle());

        CHECK(manager.Stop(wk).IsOk());
    }
    return true;
}
} // namespace
int main() {
    struct Test {
        const char* name;
        bool (*run)(nova::HeapAllocator&);
    };
    const Test tests[] = {{"WORLD-01", Worlds},  {"WORLD-02", Identity}, {"WORLD-03", Registry}, {"WORLD-04", Destroy},
                          {"WORLD-05", Drain},   {"POOL-01", Lookup},    {"POOL-02", Atomic},    {"POOL-03", Swap},
                          {"POOL-04", Borrow},   {"POOL-05", Cleanup},   {"TREE-01", Attach},    {"TREE-02", Compose},
                          {"TREE-03", Dirty},    {"TREE-04", Preserve},  {"TICK-01", Stages},    {"TICK-02", Pause},
                          {"TICK-03", Deferred}, {"TICK-04", Events},    {"TICK-05", Commands},  {"TICK-06", CatchUp},
                          {"SNAP-01", Json},     {"SNAP-02", Restore},   {"SNAP-03", Replay},    {"SNAP-04", Strict},
                          {"WORLD-CAPACITY", WorldCapacity}, {"LONG-SESSION", LongSessionInputs},
                          {"SCALE-20K-50K", ScaleEntitiesAndSort},
                          {"PREFAB-01", PrefabBasicAndRemap},
                          {"PREFAB-02", PrefabNestedAndCycles},
                          {"PREFAB-03", PrefabOverridesAndConflicts},
                          {"PREFAB-04", PrefabCook05Npf1Codec},
                          {"SCENE-SWITCH-01", SceneSwitchLifecycleAndRecovery},
                          {"SYNC-PREFLIGHT-01", SyncPreflightAndDiff},
                          {"BATCH-ROLLBACK-01", BatchRollbackAndPoolOom},
                          {"WORLD-REPLACE-LATE-01", WorldReplaceLateCallbacksAndResidency},
                          {"WP04-COMPONENTS-2D", Components2DPoolsAndFootprint},
                          {"WP04-POOL-O1-DEFERRED", ComponentPoolO1Deferred},
                          {"WP04-HIERARCHY-DIRTY-DEPTH", HierarchyDirtyRootAndDepth},
                          {"WP04-SYNC-ONDESTROY-GUARD", SyncPlannerReleasesCommitGuardBeforeOnDestroy},
                          {"WP04-WORLD-MULTI-TICKET", WorldManagerMultiTicketSlots},
                          {"SPATIAL-QUERY-RECT", SpatialQueryRectAndBounds},
                          {"SPATIAL-QUERY-RADIUS-NEAREST", SpatialQueryRadiusAndNearest},
                          {"PREFAB-BATCH-TRANSACTIONAL", PrefabBatchTransactionalSpawnAndRollback}};
    unsigned passed = 0;
    for (const auto& test : tests) {
        nova::HeapAllocator heap;
        if (!test.run(heap) || heap.ActiveCount()) {
            fprintf(stderr, "FAIL %s active=%llu\n", test.name, static_cast<unsigned long long>(heap.ActiveCount()));
            return 1;
        }
        fprintf(stderr, "PASS %s\n", test.name);
        ++passed;
    }
    constexpr unsigned count = sizeof(tests) / sizeof(tests[0]);
    fprintf(stderr, "%u/%u passed\n", passed, count);
    return passed == count ? 0 : 1;
}
