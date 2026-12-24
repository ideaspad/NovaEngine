#include <components/component_pool.hpp>
#include <limits.h>
#include <stdio.h>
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

struct FaultAllocatorGate {
    AllocatorContext backing{};
    uint32_t failAfter = 0u;
    bool armed = false;
    uint32_t injectedFailures = 0u;

    void Arm(uint32_t succeedBeforeFail) noexcept {
        failAfter = succeedBeforeFail;
        armed = true;
        injectedFailures = 0u;
    }

    void Disarm() noexcept { armed = false; }

    AllocatorContext Context() noexcept {
        return AllocatorContext{
            this,
            [](void* ctx, size_t bytes, size_t alignment) noexcept -> void* {
                auto* gate = static_cast<FaultAllocatorGate*>(ctx);
                if (gate->armed) {
                    if (gate->failAfter == 0u) {
                        ++gate->injectedFailures;
                        return nullptr;
                    }
                    --gate->failAfter;
                }
                return gate->backing.AllocateRaw(bytes, alignment);
            },
            [](void* ctx, void* ptr, size_t bytes, size_t alignment) noexcept -> bool {
                return static_cast<FaultAllocatorGate*>(ctx)->backing.DeallocateRaw(ptr, bytes, alignment);
            },
            NextAllocatorInstanceId(),
        };
    }
};

constexpr unsigned kSegments = (10000 + kMaxEntities - 1) / kMaxEntities;
Unique<Segment>* g_segments = nullptr;
unsigned g_size = 0;

int32_t Update(int32_t index, int32_t delta, bool batch) noexcept {
    if (index < 0 || g_segments == nullptr) {
        return -1;
    }
    const auto i = static_cast<unsigned>(index);
    if (i >= g_size) {
        return -1;
    }
    const unsigned segIdx = i / kMaxEntities;
    if (segIdx >= kSegments || !g_segments[segIdx]) {
        return -1;
    }
    auto& segment = *g_segments[segIdx];
    const unsigned offset = i % kMaxEntities;
    TransformRow* row = nullptr;
    if (batch) {
        if (!offset) {
            if (segment.query.HasValue()) {
                return -1;
            }
            segment.query.Emplace(segment.pool);
        }
        if (!segment.query.HasValue()) {
            return -1;
        }
        row = segment.query.Value().Data().TryAccess(offset);
    } else {
        row = segment.pool.Get(segment.entities.At(offset));
    }
    if (row == nullptr) {
        return -1;
    }
    ++row->dirty;
    row->angle += delta;
    const int32_t result = row->angle;
    if (batch && offset + 1u == segment.pool.Size()) {
        segment.query.Reset();
    }
    return result;
}

bool Verify(int32_t rounds) noexcept {
    if (rounds < 0 || g_segments == nullptr) {
        return false;
    }
    const int64_t deltaTotal = int64_t{3} * static_cast<int64_t>(rounds);
    for (unsigned i = 0; i < g_size; ++i) {
        const unsigned segIdx = i / kMaxEntities;
        if (segIdx >= kSegments || !g_segments[segIdx]) {
            return false;
        }
        auto& segment = *g_segments[segIdx];
        const auto* row = segment.pool.Get(segment.entities.At(i % kMaxEntities));
        if (segment.query.HasValue() || segment.pool.Borrowed() || row == nullptr ||
            static_cast<int64_t>(row->angle) != static_cast<int64_t>(i) + deltaTotal || row->dirty != rounds) {
            return false;
        }
    }
    return true;
}

bool ParseSize(const char* text, unsigned& out) noexcept {
    if (text == nullptr) {
        return false;
    }
    if (strcmp(text, "1000") == 0) {
        out = 1000u;
        return true;
    }
    if (strcmp(text, "10000") == 0) {
        out = 10000u;
        return true;
    }
    return false;
}

bool RunPoolHardeningChecks() noexcept {
    // 1. MeasureE02 invalid-input fail-closed checks.
    if (MeasureE02(0, "pool", Update, Verify) ||
        MeasureE02(-1, "pool", Update, Verify) ||
        MeasureE02(60001, "pool", Update, Verify) ||
        MeasureE02(8, nullptr, Update, Verify) ||
        MeasureE02(8, "", Update, Verify) ||
        MeasureE02(8, "pool", nullptr, Verify) ||
        MeasureE02(8, "pool", Update, nullptr)) {
        fprintf(stderr, "FAIL e02_pool: MeasureE02 accepted invalid input\n");
        return false;
    }

    // 2. OOM sweep across every internal allocation of ComponentPool::Reserve and MakeUnique<Segment>.
    {
        HeapAllocator oomHeap;
        FaultAllocatorGate gate{oomHeap.Context()};
        const AllocatorContext faultAlloc = gate.Context();
        uint32_t oomHits = 0u;
        for (uint32_t k = 0u; k < 12u; ++k) {
            bool done = false;
            {
                EntityRegistry reg(64u, PackWorld(1u, 1u));
                ComponentPool<TransformRow> pool(reg, faultAlloc);
                gate.Arm(k);
                auto res = pool.Reserve(64u);
                gate.Disarm();
                if (res.IsOk()) {
                    done = true;
                } else {
                    if (res.Code() != ErrorCode::OutOfMemory || pool.Capacity() != 0u || pool.Size() != 0u) {
                        fprintf(stderr, "FAIL e02_pool: mid-Reserve OOM left inconsistent pool\n");
                        return false;
                    }
                    ++oomHits;
                }
            }
            if (oomHeap.ActiveCount() != 0u || oomHeap.ActiveBytes() != 0u) {
                fprintf(stderr, "FAIL e02_pool: Reserve OOM sweep leaked memory at step %u\n", k);
                return false;
            }
            if (done) {
                break;
            }
        }
        if (oomHits < 4u) {
            fprintf(stderr, "FAIL e02_pool: expected >=4 Reserve OOM points, got %u\n", oomHits);
            return false;
        }
        {
            gate.Arm(0u);
            auto seg = MakeUnique<Segment>(faultAlloc, PackWorld(1u, 1u), faultAlloc);
            gate.Disarm();
            if (seg || gate.injectedFailures != 1u) {
                fprintf(stderr, "FAIL e02_pool: MakeUnique<Segment> OOM not rejected\n");
                return false;
            }
        }
        if (oomHeap.ActiveCount() != 0u || oomHeap.ActiveBytes() != 0u) {
            fprintf(stderr, "FAIL e02_pool: MakeUnique OOM leaked memory\n");
            return false;
        }
    }

    // 3. ComponentPool capacity, duplicate/missing, stale handle, and deferred-borrow flush checks.
    {
        HeapAllocator boundaryHeap;
        {
            EntityRegistry reg(8u, PackWorld(2u, 1u));
            ComponentPool<TransformRow> pool(reg, boundaryHeap.Context());
            if (pool.Reserve(0u).Code() != ErrorCode::InvalidArgument ||
                !pool.Reserve(4u).IsOk() ||
                pool.Reserve(4u).Code() != ErrorCode::InvalidArgument) {
                fprintf(stderr, "FAIL e02_pool: Reserve boundary validation failed\n");
                return false;
            }
            EntityHandle handles[5]{};
            for (int i = 0; i < 5; ++i) {
                auto created = reg.Create();
                if (!created) {
                    return false;
                }
                handles[i] = created.Value();
            }
            for (int i = 0; i < 4; ++i) {
                if (!pool.Add(handles[i], {i * 10, 0}).IsOk()) {
                    return false;
                }
            }
            if (pool.Add(handles[0], {99, 0}).Code() != ErrorCode::AlreadyExists ||
                pool.Add(handles[4], {40, 0}).Code() != ErrorCode::OutOfCapacity ||
                pool.Remove(handles[4]).Code() != ErrorCode::NotFound ||
                pool.Size() != 4u) {
                fprintf(stderr, "FAIL e02_pool: Add/Remove boundary check failed\n");
                return false;
            }
            // Borrowed query defers Remove + Add and flushes deterministically on release.
            {
                auto q = pool.Borrow();
                if (!pool.Borrowed() || q.Data().Size() != 4u ||
                    !pool.Remove(handles[1]).IsOk() ||
                    !pool.Add(handles[4], {40, 1}).IsOk() ||
                    pool.Size() != 4u) {
                    fprintf(stderr, "FAIL e02_pool: deferred borrow edit failed\n");
                    return false;
                }
            }
            if (pool.Borrowed() || pool.Size() != 4u || pool.Has(handles[1]) || !pool.Has(handles[4]) ||
                pool.Get(handles[4])->angle != 40) {
                fprintf(stderr, "FAIL e02_pool: post-borrow flush state mismatch\n");
                return false;
            }
            // Destroyed entity handle must be rejected cleanly after component removal.
            if (!reg.MarkPendingDestroy(handles[1]).IsOk() || !reg.CommitDestroyImmediate(handles[1]).IsOk()) {
                return false;
            }
            if (pool.Get(handles[1]) != nullptr ||
                pool.Find(handles[1]).Code() != ErrorCode::InvalidHandle ||
                pool.Add(handles[1], {0, 0}).Code() != ErrorCode::InvalidHandle) {
                fprintf(stderr, "FAIL e02_pool: stale handle was not rejected\n");
                return false;
            }
        }
        if (boundaryHeap.ActiveCount() != 0u || boundaryHeap.ActiveBytes() != 0u) {
            fprintf(stderr, "FAIL e02_pool: boundary check leaked memory\n");
            return false;
        }
    }

    // 4. Update OOB, out-of-order batch guard, and single-vs-batch determinism checks.
    {
        HeapAllocator detHeap;
        constexpr unsigned kSmall = 32u;
        {
            Unique<Segment> segSingle[kSegments];
            Unique<Segment> segBatch[kSegments];
            segSingle[0] = MakeUnique<Segment>(detHeap.Context(), PackWorld(3u, 1u), detHeap.Context());
            segBatch[0] = MakeUnique<Segment>(detHeap.Context(), PackWorld(3u, 2u), detHeap.Context());
            if (!segSingle[0] || !segBatch[0] || !segSingle[0]->pool.Reserve() || !segBatch[0]->pool.Reserve()) {
                return false;
            }
            for (unsigned i = 0; i < kSmall; ++i) {
                auto a = segSingle[0]->entities.Create();
                auto b = segBatch[0]->entities.Create();
                if (!a || !b ||
                    !segSingle[0]->pool.Add(a.Value(), {static_cast<int32_t>(i), 0}) ||
                    !segBatch[0]->pool.Add(b.Value(), {static_cast<int32_t>(i), 0})) {
                    return false;
                }
            }
            g_size = kSmall;
            g_segments = segBatch;
            // OOB and out-of-order batch access without active query must fail closed.
            if (Update(-1, 3, false) != -1 || Update(-1, 3, true) != -1 ||
                Update(INT32_MIN, 3, false) != -1 || Update(static_cast<int32_t>(kSmall), 3, false) != -1 ||
                Update(INT32_MAX, 3, true) != -1 || Update(1, 3, true) != -1 ||
                segBatch[0]->query.HasValue() || segBatch[0]->pool.Borrowed() || !Verify(0)) {
                fprintf(stderr, "FAIL e02_pool: OOB or out-of-order batch guard failed\n");
                g_segments = nullptr;
                g_size = 0u;
                return false;
            }
            // Run 3 rounds in batch mode on segBatch and single mode on segSingle.
            for (int r = 1; r <= 3; ++r) {
                g_segments = segBatch;
                for (unsigned i = 0; i < kSmall; ++i) {
                    if (Update(static_cast<int32_t>(i), 3, true) != static_cast<int32_t>(i) + 3 * r) {
                        g_segments = nullptr;
                        g_size = 0u;
                        return false;
                    }
                }
                if (!Verify(r)) {
                    g_segments = nullptr;
                    g_size = 0u;
                    return false;
                }
                g_segments = segSingle;
                for (unsigned i = 0; i < kSmall; ++i) {
                    if (Update(static_cast<int32_t>(i), 3, false) != static_cast<int32_t>(i) + 3 * r) {
                        g_segments = nullptr;
                        g_size = 0u;
                        return false;
                    }
                }
                if (!Verify(r)) {
                    g_segments = nullptr;
                    g_size = 0u;
                    return false;
                }
            }
            for (unsigned i = 0; i < kSmall; ++i) {
                const auto* a = segSingle[0]->pool.Get(segSingle[0]->entities.At(i));
                const auto* b = segBatch[0]->pool.Get(segBatch[0]->entities.At(i));
                if (a == nullptr || b == nullptr || a->angle != b->angle || a->dirty != b->dirty) {
                    fprintf(stderr, "FAIL e02_pool: single vs batch determinism mismatch\n");
                    g_segments = nullptr;
                    g_size = 0u;
                    return false;
                }
            }
            if (Verify(-1) || Verify(2)) {
                g_segments = nullptr;
                g_size = 0u;
                return false;
            }
            g_segments = nullptr;
            g_size = 0u;
        }
        if (detHeap.ActiveCount() != 0u || detHeap.ActiveBytes() != 0u) {
            fprintf(stderr, "FAIL e02_pool: determinism check leaked memory\n");
            return false;
        }
    }
    return true;
}
} // namespace

int main(int argc, char** argv) {
    if (argc == 2 && strcmp(argv[1], "--self-test") == 0) {
        if (!RunPoolHardeningChecks()) {
            return 1;
        }
        printf("OK E02-POOL-SELF-TEST boundary=1 oom=1 determinism=1 leaks=0\n");
        return 0;
    }
    if (argc != 2) {
        fprintf(stderr, "usage: nova_e02_pool <1000|10000>\n");
        return 1;
    }
    unsigned size = 0u;
    if (!ParseSize(argv[1], size)) {
        fprintf(stderr, "invalid E02 pool size: %s\n", argv[1]);
        return 1;
    }
    if (!RunPoolHardeningChecks()) {
        return 1;
    }
    HeapAllocator heap;
    bool ok = false;
    {
        Unique<Segment> segments[kSegments];
        g_size = size;
        for (unsigned i = 0; i < g_size; ++i) {
            auto& segment = segments[i / kMaxEntities];
            if (!segment) {
                segment = MakeUnique<Segment>(heap.Context(), PackWorld(1, 1 + i / kMaxEntities), heap.Context());
                if (!segment || !segment->pool.Reserve()) {
                    g_size = 0u;
                    return 1;
                }
            }
            auto owner = segment->entities.Create();
            if (!owner || !segment->pool.Add(owner.Value(), {static_cast<int32_t>(i), 0})) {
                g_size = 0u;
                return 1;
            }
        }
        g_segments = segments;
        ok = MeasureE02(static_cast<int32_t>(g_size), "pool", Update, Verify);
        for (unsigned s = 0; s < kSegments; ++s) {
            if (segments[s] && segments[s]->query.HasValue()) {
                segments[s]->query.Reset();
            }
        }
        g_segments = nullptr;
        g_size = 0u;
    }
    return ok && heap.ActiveCount() == 0u && heap.ActiveBytes() == 0u ? 0 : 1;
}
