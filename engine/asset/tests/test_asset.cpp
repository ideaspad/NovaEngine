#include "asset.hpp"
#include "backends/null/null_device.hpp"

#include <stdio.h>
#include <stdlib.h>
#if !defined(__EMSCRIPTEN__)
#include <thread>
#endif

namespace {
using namespace nova;
using namespace nova::asset;

unsigned checks = 0;
unsigned groups = 0;
void Check(bool ok, const char* expression, int line) {
    ++checks;
    if (!ok) {
        fprintf(stderr, "line %d failed %s\n", line, expression);
        exit(1);
    }
}
#define NOVA_CHECK(x) Check(bool(x), #x, __LINE__)
template <class T> T Must(Result<T> result, int line) {
    if (!result) {
        auto e = result.GetError();
        fprintf(stderr, "line %d status %u %.*s at %u\n", line, unsigned(e.code), int(e.message.Size()),
                e.message.Data(), e.position);
        exit(1);
    }
    ++checks;
    return std::move(result.Value());
}
#define NOVA_GET(x) Must((x), __LINE__)
void Pass(const char* id) {
    ++groups;
    printf("%s ok\n", id);
}
constexpr Domain kDomain{9, 10, 11};
constexpr AssetKey kBlob{42, AssetType::Blob};
constexpr AssetKey kTexture{55, AssetType::Texture};
constexpr uint8_t kA[] = {'N', 'B', 'L', '1', 17};
constexpr uint8_t kB[] = {'N', 'B', 'L', '1', 18};
constexpr uint8_t kPixels[] = {'N', 'R', 'G', '1', 2, 0, 2, 0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16};
template <size_t N> Span<const uint8_t> Bytes(const uint8_t (&data)[N]) {
    return {data, N};
}
Content Spec(AssetVersion v, Span<const uint8_t> bytes) {
    return {v, uint32_t(bytes.Size()), Fnv1a64(bytes.Data(), bytes.Size())};
}
Content Data(AssetVersion v = 1) {
    return Spec(v, Bytes(kA));
}
void Publish(AssetManager& manager, LoadTicket t, Span<const uint8_t> bytes) {
    NOVA_CHECK(manager.Complete(t, bytes));
    NOVA_CHECK(manager.Publish(t));
}
AssetHandle<Blob> Loaded(AssetManager& manager, AssetGUID guid) {
    auto request = NOVA_GET(manager.Load<Blob>({guid, AssetType::Blob}, Data()));
    Publish(manager, request.subscription.ticket, Bytes(kA));
    return request.handle;
}
void Typed(AllocatorContext allocator) {
    AssetManager manager(allocator, kDomain);
    auto h = Loaded(manager, 42);
    auto again = NOVA_GET(manager.Load<Blob>(kBlob, Data()));
    NOVA_CHECK(again.handle == h && !again.started);
    NOVA_CHECK(manager.Load<Texture>(kBlob, Data()).Code() == ErrorCode::IncompatibleContent);
    NOVA_CHECK(manager.Load<Texture>({42, AssetType::Texture}, Data()).Code() == ErrorCode::IncompatibleContent);
    NOVA_CHECK(manager.Acquire(AssetHandle<Texture>{h.index, h.generation}).Code() == ErrorCode::IncompatibleContent);
    auto variant = NOVA_GET(manager.Load<Blob>({42, AssetType::Blob, 1}, Data()));
    NOVA_CHECK(variant.handle != h);
    AssetManager other(allocator, {9, 11, 12});
    NOVA_CHECK(Loaded(other, 42) != h && !other.Acquire(h));
    Pass("ASSET-01");
}
struct Counter {
    std::atomic<unsigned> calls{0};
    LoadTicket ticket{};
    static void Start(void* ptr, LoadTicket t) {
        Counter& c = *static_cast<Counter*>(ptr);
        if (c.calls.fetch_add(1) == 0) {
            c.ticket = t;
        }
    }
};
void Coalesce(AllocatorContext allocator) {
    Counter counter;
    AssetManager manager(allocator, kDomain, {&counter, Counter::Start});
    Request<Blob> readers[8]{};
    auto issue = [&manager, &readers](unsigned i) {
        auto r = manager.Load<Blob>(kBlob, Data());
        if (r) {
            readers[i] = r.Value();
        }
    };
#if defined(__EMSCRIPTEN__)
    for (unsigned i = 0; i < 8; ++i) {
        issue(i);
    }
#else
    std::atomic<unsigned> ready{0};
    std::thread threads[8];
    for (unsigned i = 0; i < 8; ++i) {
        threads[i] = std::thread([&ready, &issue, i]() {
            ++ready;
            while (ready.load() != 8) {
            }
            issue(i);
        });
    }
    for (auto& thread : threads) {
        thread.join();
    }
#endif
    NOVA_CHECK(counter.calls == 1);
    for (const auto& r : readers) {
        NOVA_CHECK(r.handle.IsValid() && r.subscription.ticket == counter.ticket);
    }
    NOVA_CHECK(manager.Cancel(readers[0].subscription));
    NOVA_CHECK(!manager.Cancel(readers[0].subscription));
    NOVA_CHECK(manager.Complete(counter.ticket, Bytes(kA)));
    NOVA_CHECK(manager.Cancel(readers[4].subscription));
    NOVA_CHECK(manager.Publish(counter.ticket));
    NOVA_CHECK(manager.Acquire(readers[5].handle));

    // 16 independent subscriber slots per key; 17th fails with OutOfCapacity without
    // disturbing the 16 original readers or touching LRU, and freeing 1 slot admits a new reader.
    const AssetKey capKey{43, AssetType::Blob};
    counter.calls.store(0);
    Request<Blob> fullReaders[16]{};
    for (unsigned i = 0; i < 16; ++i) {
        fullReaders[i] = NOVA_GET(manager.Load<Blob>(capKey, Data()));
        NOVA_CHECK(fullReaders[i].started == (i == 0));
        NOVA_CHECK(fullReaders[i].subscription.ticket == counter.ticket);
    }
    NOVA_CHECK(counter.calls == 1);
    NOVA_CHECK(manager.Load<Blob>(capKey, Data()).Code() == ErrorCode::OutOfCapacity);
    NOVA_CHECK(counter.calls == 1);
    // Cancel reader 0: 15 remain, load stays active, and a replacement subscriber fits cleanly.
    NOVA_CHECK(manager.Cancel(fullReaders[0].subscription));
    auto replacement = NOVA_GET(manager.Load<Blob>(capKey, Data()));
    NOVA_CHECK(!replacement.started && replacement.subscription.ticket == counter.ticket);
    NOVA_CHECK(manager.Load<Blob>(capKey, Data()).Code() == ErrorCode::OutOfCapacity);
    // Cancel 15 of 16 readers -> load still active; cancel last reader -> load aborted.
    for (unsigned i = 1; i < 16; ++i) {
        NOVA_CHECK(manager.Cancel(fullReaders[i].subscription));
    }
    NOVA_CHECK(manager.Cancel(replacement.subscription));
    NOVA_CHECK(manager.Complete(counter.ticket, Bytes(kA)).Code() == ErrorCode::StaleLease);
    Pass("ASSET-02");
}
void Validation(AllocatorContext allocator) {
    AssetManager manager(allocator, kDomain);
    auto h = Loaded(manager, 42);
    uint8_t bad[] = {'X', 'B', 'L', '1', 17};
    for (unsigned i = 0; i < 3; ++i) {
        auto bytes = i == 0 ? Bytes(kB) : i == 1 ? Bytes(bad) : Bytes(kPixels);
        auto content = i == 1 ? Spec(i + 2, bytes) : Data(i + 2);
        auto req = NOVA_GET(manager.Load<Blob>(kBlob, content));
        auto t = req.subscription.ticket;
        NOVA_CHECK(manager.Complete(t, bytes).Code() == ErrorCode::IncompatibleContent);
        NOVA_CHECK(!manager.PendingBytes() && !manager.Publish(t));
        auto status = NOVA_GET(manager.Inspect(h));
        NOVA_CHECK(status.state == State::Loaded && status.published == 1 &&
                   status.lastError == ErrorCode::IncompatibleContent);
        NOVA_CHECK(NOVA_GET(manager.Acquire(h)).Bytes()[4] == 17);
    }
    Limits limits{};
    limits.pendingBytes = 4;
    AssetManager small(allocator, kDomain, {}, limits);
    auto r = NOVA_GET(small.Load<Blob>(kBlob, Data()));
    NOVA_CHECK(small.Complete(r.subscription.ticket, Bytes(kA)).Code() == ErrorCode::OutOfCapacity);
    NOVA_CHECK(!small.PendingBytes());
    uint8_t malformed[] = {'N', 'R', 'G', '1', 255, 255, 255, 255, 1, 2, 3, 4};
    auto tex = NOVA_GET(manager.Load<Texture>(kTexture, Spec(1, Bytes(malformed))));
    NOVA_CHECK(manager.Complete(tex.subscription.ticket, Bytes(malformed)).Code() == ErrorCode::IncompatibleContent);
    NOVA_CHECK(!manager.Publish(tex.subscription.ticket) && !manager.PendingBytes());
    AssetManager noAllocator({}, kDomain);
    NOVA_CHECK(noAllocator.Load<Blob>(kBlob, Data()).Code() == ErrorCode::OutOfMemory);
    Pass("ASSET-03");
}
void Leases(HeapAllocator& heap) {
    ReadLease survivor;
    {
        AssetManager manager(heap.Context(), kDomain);
        auto h = Loaded(manager, 42);
        auto first = NOVA_GET(manager.Acquire(h));
        auto second = first;
        auto request = NOVA_GET(manager.Load<Blob>(kBlob, Spec(2, Bytes(kB))));
        NOVA_CHECK(request.handle == h);
        auto t = request.subscription.ticket;
        NOVA_CHECK(manager.Complete(t, Bytes(kB)));
        NOVA_CHECK(NOVA_GET(manager.Acquire(h)).Bytes()[4] == 17);
        NOVA_CHECK(manager.Publish(t));
        NOVA_CHECK(manager.Reclaim(UINT64_MAX) == 0);
        survivor = NOVA_GET(manager.Acquire(h));
        NOVA_CHECK(survivor.Ticket().version == 2 && survivor.Bytes()[4] == 18 && first.Bytes()[4] == 17);
        auto before = heap.ActiveBytes();
        first = {};
        NOVA_CHECK(before == heap.ActiveBytes() && second.Bytes()[4] == 17);
        second = {};
        NOVA_CHECK(heap.ActiveBytes() < before);
    }
    NOVA_CHECK(survivor.Bytes()[4] == 18);
    Pass("ASSET-04");
}
void Reclaim(AllocatorContext allocator) {
    AssetManager m(allocator, kDomain);
    auto oldest = Loaded(m, 1);
    auto active = Loaded(m, 2);
    auto lease = NOVA_GET(m.Acquire(active));
    auto busy = Loaded(m, 3);
    auto reload = NOVA_GET(m.Load<Blob>({3, AssetType::Blob}, Data(2)));
    auto later = Loaded(m, 4);
    NOVA_CHECK(m.Reclaim(1) == 5 && !m.Acquire(oldest) && m.Acquire(later));
    const auto firstStats = m.LastReclaimStats();
    NOVA_CHECK(firstStats.passes == 1 && firstStats.visited == 1 && firstStats.evicted == 1 &&
               firstStats.freedBytes == 5);
    auto reused = NOVA_GET(m.Load<Blob>({5, AssetType::Blob}, Data()));
    NOVA_CHECK(reused.handle.index == oldest.index && reused.handle.generation != oldest.generation);
    NOVA_CHECK(m.Complete(reload.subscription.ticket, Bytes(kA)));
    NOVA_CHECK(m.Reclaim(UINT64_MAX) == 5 && !m.Acquire(later) && m.Acquire(active) && m.Acquire(busy));
    NOVA_CHECK(m.LastReclaimStats().passes == 1 && m.LastReclaimStats().visited <= 4 &&
               m.LastReclaimStats().evicted == 1);
    NOVA_CHECK(m.PendingBytes() == 5 && m.Cancel(reload.subscription) && m.PendingBytes() == 0);
    NOVA_CHECK(m.Reclaim(UINT64_MAX) == 5 && m.Inspect(reused.handle));
    lease = {};
    NOVA_CHECK(m.Reclaim(UINT64_MAX) == 5);
    auto stale = reused.subscription.ticket;
    NOVA_CHECK(m.Cancel(reused.subscription));
    (void)m.Reclaim(UINT64_MAX);
    NOVA_CHECK(!m.Complete(stale, Bytes(kA)));
    // Reload + Cancel must preserve exact touched LRU order relative to newer slots.
    auto a = Loaded(m, 10);
    auto b = Loaded(m, 11);
    auto aReload = NOVA_GET(m.Load<Blob>({10, AssetType::Blob}, Data(2)));
    auto c = Loaded(m, 12);
    NOVA_CHECK(m.Cancel(aReload.subscription));
    NOVA_CHECK(m.Reclaim(1) == 5 && !m.Acquire(b) && m.Acquire(a) && m.Acquire(c));
    NOVA_CHECK(m.Reclaim(1) == 5 && !m.Acquire(a) && m.Acquire(c));
    NOVA_CHECK(m.Reclaim(1) == 5 && !m.Acquire(c));
    NOVA_CHECK(m.Reclaim(UINT64_MAX) == 0 && m.LastReclaimStats().passes == 0 && m.LastReclaimStats().visited == 0);

    // 4,096-slot full-evictable vs partial-pinned single-pass LRU scan cost,
    // memory breakdown accounting, and finite-budget shortfall without forced eviction.
    {
        AssetManager big(allocator, {9, 12, 13});
        Array<AssetHandle<Blob>> handles(allocator);
        NOVA_CHECK(handles.Reserve(AssetManager::kCapacity));
        for (uint32_t i = 0; i < AssetManager::kCapacity; ++i) {
            NOVA_CHECK(handles.TryPushBack(Loaded(big, 1000u + i)));
        }
        const auto fullMem = big.InspectMemory();
        NOVA_CHECK(fullMem.activeSlots == AssetManager::kCapacity &&
                   fullMem.evictableSlots == AssetManager::kCapacity && fullMem.pinnedSlots == 0 &&
                   fullMem.loadingSlots == 0 && fullMem.allocatedPages == 64 &&
                   fullMem.evictableBytes == uint64_t(AssetManager::kCapacity) * sizeof(kA) &&
                   fullMem.leasedPinnedBytes == 0 && fullMem.pendingStagingBytes == 0 && fullMem.pageTableBytes > 0);
        const uint64_t allFreed = big.Reclaim(UINT64_MAX);
        const auto allStats = big.LastReclaimStats();
        NOVA_CHECK(allFreed == uint64_t(AssetManager::kCapacity) * sizeof(kA) && allStats.passes == 1 &&
                   allStats.visited == AssetManager::kCapacity && allStats.evicted == AssetManager::kCapacity &&
                   allStats.shortfallBytes == 0 && allStats.skippedLoading == 0 && allStats.skippedPinned == 0);

        // Refill all 4,096 slots (verifying generation bump), pin 64 via ReadLease and 64 via reload.
        Array<ReadLease> leases(allocator);
        Array<Subscription> reloads(allocator);
        NOVA_CHECK(leases.Reserve(64) && reloads.Reserve(64));
        for (uint32_t i = 0; i < AssetManager::kCapacity; ++i) {
            auto h = Loaded(big, 1000u + i);
            NOVA_CHECK(h.generation != handles.Data()[i].generation);
            handles.Data()[i] = h;
            if (i < 64) {
                NOVA_CHECK(leases.TryPushBack(NOVA_GET(big.Acquire(h))));
            } else if (i < 128) {
                auto req = NOVA_GET(big.Load<Blob>({1000u + i, AssetType::Blob}, Data(2)));
                NOVA_CHECK(reloads.TryPushBack(req.subscription));
            }
        }
        const auto mixedMem = big.InspectMemory();
        NOVA_CHECK(mixedMem.activeSlots == AssetManager::kCapacity &&
                   mixedMem.evictableSlots == AssetManager::kCapacity - 128 && mixedMem.pinnedSlots == 64 &&
                   mixedMem.loadingSlots == 64 &&
                   mixedMem.evictableBytes == uint64_t(AssetManager::kCapacity - 128) * sizeof(kA) &&
                   mixedMem.leasedPinnedBytes == 64u * sizeof(kA) && mixedMem.loadingLiveBytes == 64u * sizeof(kA));
        const uint64_t partialFreed = big.Reclaim(UINT64_MAX);
        const auto partialStats = big.LastReclaimStats();
        NOVA_CHECK(partialFreed == uint64_t(AssetManager::kCapacity - 128) * sizeof(kA) && partialStats.passes == 1 &&
                   partialStats.visited == AssetManager::kCapacity &&
                   partialStats.evicted == AssetManager::kCapacity - 128 && partialStats.skippedPinned == 64 &&
                   partialStats.skippedLoading == 64);

        // Unsatisfiable finite budget reports exact shortfall and NEVER forcibly evicts active bindings.
        const uint64_t noneFreed = big.Reclaim(1024);
        const auto shortStats = big.LastReclaimStats();
        NOVA_CHECK(noneFreed == 0 && shortStats.passes == 1 && shortStats.visited == 128 && shortStats.evicted == 0 &&
                   shortStats.targetBytes == 1024 && shortStats.shortfallBytes == 1024 &&
                   shortStats.skippedPinned == 64 && shortStats.skippedLoading == 64);
        for (uint32_t i = 0; i < 64; ++i) {
            NOVA_CHECK(big.Acquire(handles.Data()[i]));
            NOVA_CHECK(big.Cancel(reloads.Data()[i]));
        }
        leases.Clear();
        NOVA_CHECK(big.Reclaim(UINT64_MAX) == 128u * sizeof(kA));
        const auto emptyMem = big.InspectMemory();
        NOVA_CHECK(emptyMem.activeSlots == 0 && emptyMem.evictableBytes == 0 && emptyMem.leasedPinnedBytes == 0 &&
                   emptyMem.allocatedPages == 64);
    }
    Pass("ASSET-05");
}

VisualRequest LoadTexture(Hydration& bridge, AssetVersion version) {
    return NOVA_GET(bridge.RequestTexture(kTexture, Spec(version, Bytes(kPixels))));
}
void Textures(AllocatorContext a) {
    AssetManager assets(a, kDomain);
    auto worldStorage = MakeUnique<SceneWorld>(a, kDomain.world, a);
    NOVA_CHECK(worldStorage);
    auto& world = *worldStorage;
    NOVA_CHECK(world.Initialize());
    auto h = NOVA_GET(world.Spawn({1, 42}, {37, {}}, Transform2D::Translation({10, 20})));
    NOVA_CHECK(world.Refresh());
    const EntityRef entity{world.Key(), h};
    auto collision = [&world, h]() { return Rect2{world.Tree().Get(h)->worldMatrix.Apply({0, 0}), {12, 18}}; };
    const auto bounds = collision();
    const Rect2 obstacle{{19, 19}, {5, 4}};
    rhi::DeviceDesc d{};
    d.uploadRingBytes = 16;
    auto firstDevice = NOVA_GET(rhi::NullDevice::Create(a, d));
    auto nextDevice = NOVA_GET(rhi::NullDevice::Create(a, d));
    auto& device = *firstDevice;
    auto& replacement = *nextDevice;
    {
        Hydration bridge(a, assets);
        NOVA_CHECK(bridge.Rebuild(device));
        auto original = LoadTexture(bridge, 1);
        auto placeholder = original.visual;
        NOVA_CHECK(placeholder && device.Stats().copyCalls == 1);
        NOVA_CHECK(NOVA_GET(device.GetTextureDesc(placeholder)).extent.width == 1);
        NOVA_CHECK(world.Entities().IsAlive(entity.local) && bounds.Intersects(obstacle));
        NOVA_CHECK(assets.Fail(original.request.subscription.ticket, ErrorCode::IOError));
        NOVA_CHECK(bridge.Visual() == placeholder &&
                   NOVA_GET(assets.Inspect(original.request.handle)).state == State::Failed);
        Pass("HYD-01");
        auto retry = LoadTexture(bridge, 1);
        NOVA_CHECK(retry.request.handle == original.request.handle &&
                   retry.request.subscription.ticket != original.request.subscription.ticket);
        Publish(assets, retry.request.subscription.ticket, Bytes(kPixels));
        NOVA_CHECK(!assets.Reclaim(UINT64_MAX));
        NOVA_CHECK(bridge.Upload().Code() == ErrorCode::OutOfCapacity);
        NOVA_CHECK(bridge.DeferredCount() == 1 && bridge.NeedsUpload() && bridge.Visual() == placeholder);
        NOVA_CHECK(device.GetUploadRing().UsedBytes() == 4 && device.LiveTextureCount() == 1);
        device.CompleteAllSubmissions();
        auto first = NOVA_GET(bridge.Upload());
        NOVA_CHECK(first == NOVA_GET(bridge.Upload()) && device.GetUploadRing().UsedBytes() == 16);
        NOVA_CHECK(!memcmp(device.GetUploadRing().Bytes().Data(), kPixels + 8, 16));
        NOVA_CHECK(!bridge.Finish(first) && bridge.Visual() == placeholder && assets.Reclaim(100) == 0);
        device.CompleteAllSubmissions();
        NOVA_CHECK(bridge.Finish(first));
        const auto real = bridge.Visual();
        NOVA_CHECK(real != placeholder && !bridge.Finish(first) && !bridge.NeedsUpload());
        NOVA_CHECK(NOVA_GET(device.GetTextureDesc(real)).extent.width == 2);
        NOVA_CHECK(world.Key() == entity.world && world.Resolve({1, 42}) == entity.local &&
                   world.Data(h)->score == 37 && collision().Intersects(obstacle) &&
                   collision().position.x == bounds.position.x && collision().position.y == bounds.position.y);
        NOVA_CHECK(device.Stats().copyCalls == 2 && device.LiveBufferCount() == 0);
        Pass("HYD-02");
        auto a2 = LoadTexture(bridge, 2);
        auto b3 = LoadTexture(bridge, 3);
        auto stale = a2.request.subscription.ticket;
        NOVA_CHECK(!assets.Complete(stale, Bytes(kPixels)));
        auto wrong = b3.request.subscription.ticket;
        ++wrong.domain.session;
        NOVA_CHECK(!assets.Complete(wrong, Bytes(kPixels)));
        wrong = b3.request.subscription.ticket;
        ++wrong.domain.world;
        NOVA_CHECK(!assets.Complete(wrong, Bytes(kPixels)));
        Publish(assets, b3.request.subscription.ticket, Bytes(kPixels));
        auto oldGpu = NOVA_GET(bridge.Upload());
        // A separate reader starts a reload while this binding is waiting on the GPU.
        auto other = NOVA_GET(assets.Load<Texture>(kTexture, Spec(4, Bytes(kPixels))));
        NOVA_CHECK(bridge.Upload().Code() == ErrorCode::StaleLease && bridge.NeedsUpload() && bridge.Visual() == real);
        NOVA_CHECK(assets.Fail(other.subscription.ticket, ErrorCode::IOError));
        NOVA_CHECK(bridge.Finish(oldGpu).Code() == ErrorCode::StaleLease && bridge.Visual() == real);
        auto b4 = LoadTexture(bridge, 4);
        NOVA_CHECK(b4.request.subscription.ticket != other.subscription.ticket);
        NOVA_CHECK(assets.Complete(other.subscription.ticket, Bytes(kPixels)).Code() == ErrorCode::StaleLease);
        NOVA_CHECK(assets.Complete(b4.request.subscription.ticket, Bytes(kPixels)));
        NOVA_CHECK(assets.PendingBytes() == 24 && assets.Cancel(b4.request.subscription));
        NOVA_CHECK(assets.PendingBytes() == 0 && !assets.Publish(b4.request.subscription.ticket));
        device.CompleteAllSubmissions();
        NOVA_CHECK(!bridge.Finish(oldGpu) && bridge.Visual() == real);
        auto a5 = LoadTexture(bridge, 5);
        auto b6 = LoadTexture(bridge, 6);
        Publish(assets, b6.request.subscription.ticket, Bytes(kPixels));
        NOVA_CHECK(!assets.Complete(a5.request.subscription.ticket, Bytes(kPixels)));
        NOVA_CHECK(NOVA_GET(assets.Acquire(b6.request.handle)).Ticket().version == 6);
        device.SimulateNextSubmitFailure();
        NOVA_CHECK(bridge.Upload().Code() == ErrorCode::InternalError && bridge.Visual() == real);
        device.CompleteAllSubmissions();
        NOVA_CHECK(LoadTexture(bridge, 6).visual == real && bridge.NeedsUpload());
        auto inFlight = NOVA_GET(bridge.Upload());
        NOVA_CHECK(!bridge.Finish(oldGpu) && bridge.Visual() == real);

        // Direct v3-in-flight -> v4 start -> v4 FAIL -> Finish(v3) WITHOUT intermediate Upload() poll:
        // stale v3 MUST be rejected, MUST NOT overwrite visual, and MUST NOT refund frame upload budget.
        {
            AssetManager isolated(a, {9, 14, 15});
            rhi::DeviceDesc bigDesc{};
            bigDesc.uploadRingBytes = 256;
            auto isoDev = NOVA_GET(rhi::NullDevice::Create(a, bigDesc));
            auto isoDev2 = NOVA_GET(rhi::NullDevice::Create(a, bigDesc));
            {
            Hydration isoBridge(a, isolated);
            NOVA_CHECK(isoBridge.Rebuild(*isoDev));
            isoBridge.SetBudget({32u, 64u});
            isoBridge.BeginFrame();

            auto r1 = NOVA_GET(isoBridge.RequestTexture(kTexture, Spec(1, Bytes(kPixels))));
            Publish(isolated, r1.request.subscription.ticket, Bytes(kPixels));
            isoDev->CompleteAllSubmissions();
            auto u1 = NOVA_GET(isoBridge.Upload());
            isoDev->CompleteAllSubmissions();
            NOVA_CHECK(isoBridge.Finish(u1));
            const auto v1Vis = isoBridge.Visual();
            NOVA_CHECK(isoBridge.Stats().frameUploadedBytes == 16 && isoBridge.Stats().displayedGpuBytes == 16 &&
                       isoBridge.Stats().pendingGpuBytes == 0);

            // Start v3 upload (spends remaining 16 B of 32 B frame upload budget).
            auto r3 = NOVA_GET(isoBridge.RequestTexture(kTexture, Spec(3, Bytes(kPixels))));
            Publish(isolated, r3.request.subscription.ticket, Bytes(kPixels));
            auto u3 = NOVA_GET(isoBridge.Upload());
            NOVA_CHECK(isoBridge.Stats().frameUploadedBytes == 32 && isoBridge.Stats().pendingGpuBytes == 16 &&
                       isoBridge.Stats().peakGpuBytes >= 36);

            // Another reader initiates v4 and v4 FAILS while u3 is still in flight on GPU!
            auto r4First = NOVA_GET(isolated.Load<Texture>(kTexture, Spec(4, Bytes(kPixels))));
            NOVA_CHECK(isolated.Fail(r4First.subscription.ticket, ErrorCode::IOError));
            isoDev->CompleteAllSubmissions();
            // Call Finish(u3) directly (NO Upload() poll in between!): MUST reject & NOT refund frame budget!
            NOVA_CHECK(isoBridge.Finish(u3).Code() == ErrorCode::StaleLease && isoBridge.Visual() == v1Vis);
            NOVA_CHECK(isoBridge.Stats().frameUploadedBytes == 32 && isoBridge.Stats().pendingGpuBytes == 0);

            // Retry v4 (new sequence), publish v4. Same frame has 0 upload budget left -> deferred!
            auto r4Retry = NOVA_GET(isoBridge.RequestTexture(kTexture, Spec(4, Bytes(kPixels))));
            NOVA_CHECK(r4Retry.request.subscription.ticket.sequence > r4First.subscription.ticket.sequence);
            Publish(isolated, r4Retry.request.subscription.ticket, Bytes(kPixels));
            NOVA_CHECK(isoBridge.Upload().Code() == ErrorCode::OutOfCapacity &&
                       isoBridge.Stats().budgetShortfallBytes == 16 && isoBridge.Visual() == v1Vis);

            // Next frame resets frame budget, but test tight GPU residency coexistence cap (20 B < 4+16+16).
            isoBridge.BeginFrame();
            isoBridge.SetBudget({32u, 20u});
            NOVA_CHECK(isoBridge.Upload().Code() == ErrorCode::OutOfCapacity &&
                       isoBridge.Stats().budgetShortfallBytes == 16 && isoBridge.Visual() == v1Vis);

            // Raise GPU residency cap to exact coexistence peak (4 placeholder + 16 old + 16 new = 36 B).
            isoBridge.SetBudget({32u, 36u});
            auto u4 = NOVA_GET(isoBridge.Upload());
            NOVA_CHECK(isoBridge.Stats().frameUploadedBytes == 16 && isoBridge.Stats().pendingGpuBytes == 16 &&
                       isoBridge.Stats().currentGpuBytes == 36);
            // Late Finish(u3) while u4 is in flight MUST NOT touch u4 or refund v4's quota!
            NOVA_CHECK(isoBridge.Finish(u3).Code() == ErrorCode::StaleLease);
            NOVA_CHECK(isoBridge.Stats().frameUploadedBytes == 16 && isoBridge.Stats().pendingGpuBytes == 16);
            isoDev->CompleteAllSubmissions();
            NOVA_CHECK(isoBridge.Finish(u4) && isoBridge.Visual() != v1Vis &&
                       isoBridge.Stats().displayedGpuBytes == 16 && isoBridge.Stats().currentGpuBytes == 20);

            // Failed reload v5 followed by device loss Rebuild() restores committed v4 onto replacement device.
            auto r5 = NOVA_GET(isoBridge.RequestTexture(kTexture, Spec(5, Bytes(kPixels))));
            NOVA_CHECK(isolated.Fail(r5.request.subscription.ticket, ErrorCode::IOError));
            NOVA_CHECK(isoBridge.Rebuild(*isoDev2));
            isoDev->CompleteAllSubmissions();
            isoDev2->CompleteAllSubmissions();
            isoBridge.BeginFrame();
            auto uRestore = NOVA_GET(isoBridge.Upload());
            NOVA_CHECK(uRestore.cpu.version == 4);
            isoDev2->CompleteAllSubmissions();
            NOVA_CHECK(isoBridge.Finish(uRestore) && isoBridge.Visual().DeviceEpoch() == isoDev2->GetEpoch());
            NOVA_CHECK(isoBridge.Cancel());
            }
            isoDev->CompleteAllSubmissions();
            isoDev2->CompleteAllSubmissions();
            NOVA_CHECK(!isoDev->LiveTextureCount() && !isoDev2->LiveTextureCount());
        }
        Pass("HYD-03");
        NOVA_CHECK(bridge.Rebuild(replacement));
        auto rebuiltPlaceholder = bridge.Visual();
        NOVA_CHECK(bridge.NeedsUpload() && rebuiltPlaceholder.DeviceEpoch() == replacement.GetEpoch());
        device.CompleteAllSubmissions();
        NOVA_CHECK(!device.LiveTextureCount() && !device.PendingDeferredCount());
        replacement.CompleteAllSubmissions();
        auto latest = NOVA_GET(bridge.Upload());
        NOVA_CHECK(latest.cpu == inFlight.cpu && latest.gpu.epoch != inFlight.gpu.epoch);
        replacement.CompleteAllSubmissions();
        NOVA_CHECK(!bridge.Finish(inFlight) && bridge.Visual() == rebuiltPlaceholder);
        NOVA_CHECK(bridge.Finish(latest) && bridge.Visual() != rebuiltPlaceholder &&
                   bridge.Visual().DeviceEpoch() == replacement.GetEpoch());
        NOVA_CHECK(bridge.Cancel() && bridge.Visual() == rebuiltPlaceholder);
        auto canceled = LoadTexture(bridge, 7);
        NOVA_CHECK(assets.Complete(canceled.request.subscription.ticket, Bytes(kPixels)));
        NOVA_CHECK(bridge.Cancel() && !assets.PendingBytes() && !assets.Publish(canceled.request.subscription.ticket));
    }
    replacement.CompleteAllSubmissions();
    NOVA_CHECK(!replacement.LiveTextureCount() && !replacement.LiveBufferCount() &&
               !replacement.PendingDeferredCount());
    Pass("HYD-04");
}

constexpr const char* kJson = R"json({
"bundleFormatVersion":1,"engineAbiMajor":1,"engineAbiMinorMin":0,
"scriptMode":"source","requiredFeatures":["scene"],"gameId":"game.a","logicalResolution":[640,480],"fixedTickHz":60,
"entryScript":"res://main.das","initialScene":"res://start.json",
"assets":[
{"guid":"0x02","type":"Scene","path":"res://start.json","dependencies":["0x01","0x03"]},
{"guid":"0x01","type":"Script","path":"res://main.das","dependencies":["0x04"]},
{"guid":"0x03","type":"Texture","path":"res://tex","dependencies":["0x04"],"width":2,"height":2},
{"guid":"0x04","type":"Blob","path":"res://data"},
{"guid":"0x05","type":"Blob","path":"res://preload","preload":true},
{"guid":"0x06","type":"Blob","path":"res://idle"}
]})json";
String Substitute(AllocatorContext a, const char* from, const char* to) {
    const char* p = strstr(kJson, from);
    NOVA_CHECK(p);
    String out(a);
    NOVA_CHECK(out.TryAssign({kJson, size_t(p - kJson)}) && out.TryAppend(to) && out.TryAppend(p + strlen(from)));
    return out;
}
void Parse(AllocatorContext a) {
    auto manifest = NOVA_GET(Manifest::Parse(a, kJson));
    auto closure = manifest.Closure();
    NOVA_CHECK(manifest.Entries().Size() == 6 && closure.Size() == 5);
    const AssetGUID order[] = {4, 1, 3, 2, 5};
    for (size_t i = 0; i < 5; ++i) {
        NOVA_CHECK(manifest.Entries()[closure[i]].key.guid == order[i]);
    }
    // Reversed / permuted JSON asset ordering MUST produce identical deterministic closure GUID order.
    constexpr const char* kPermutedJson = R"json({
"bundleFormatVersion":1,"engineAbiMajor":1,"engineAbiMinorMin":0,
"scriptMode":"source","requiredFeatures":["scene"],"gameId":"game.a","logicalResolution":[640,480],"fixedTickHz":60,
"entryScript":"res://main.das","initialScene":"res://start.json",
"assets":[
{"guid":"0x06","type":"Blob","path":"res://idle"},
{"guid":"0x05","type":"Blob","path":"res://preload","preload":true},
{"guid":"0x04","type":"Blob","path":"res://data"},
{"guid":"0x03","type":"Texture","path":"res://tex","dependencies":["0x04"],"width":2,"height":2},
{"guid":"0x01","type":"Script","path":"res://main.das","dependencies":["0x04"]},
{"guid":"0x02","type":"Scene","path":"res://start.json","dependencies":["0x01","0x03"]}
]})json";
    auto permuted = NOVA_GET(Manifest::Parse(a, kPermutedJson));
    NOVA_CHECK(permuted.Closure().Size() == 5);
    for (size_t i = 0; i < 5; ++i) {
        NOVA_CHECK(permuted.Entries()[permuted.Closure()[i]].key.guid == order[i]);
    }
    const char* invalid[] = {"../a",           "C:/tmp",
                             "/tmp",           "res:///abc",
                             "res://../a",     "res://x/../secret",
                             "res://x%2fdata", "res://x\\..\\data",
                             "res://DATA",     "res://./x"};
    for (auto path : invalid) {
        NOVA_CHECK(!Manifest::Parse(a, Substitute(a, "res://tex", path).View()));
    }
    DependencyDiagnostic diag{};
    NOVA_CHECK(Manifest::Parse(a, Substitute(a, "\"res://data\"", "\"res://data\",\"dependencies\":[\"0x02\"]").View(),
                               false, &diag)
                   .Code() == ErrorCode::CyclicDependency);
    NOVA_CHECK(diag.count == 4 && diag.chain[0] == 1 && diag.chain[1] == 4 && diag.chain[2] == 2 && diag.chain[3] == 1);
    NOVA_CHECK(Manifest::Parse(a, Substitute(a, "\"res://idle\"", "\"res://idle\",\"dependencies\":[\"0x06\"]").View(),
                               false, &diag)
                   .Code() == ErrorCode::CyclicDependency);
    NOVA_CHECK(diag.count == 2 && diag.chain[0] == 6 && diag.chain[1] == 6);
    // Optional 2-node cycle (unreachable from roots) MUST still fail with exact GUID chain.
    NOVA_CHECK(Manifest::Parse(
                   a,
                   Substitute(a, "{\"guid\":\"0x06\",\"type\":\"Blob\",\"path\":\"res://idle\"}",
                              "{\"guid\":\"0x06\",\"type\":\"Blob\",\"path\":\"res://idle\",\"dependencies\":[\"0x07\"]},"
                              "{\"guid\":\"0x07\",\"type\":\"Blob\",\"path\":\"res://idle2\",\"dependencies\":[\"0x06\"]}")
                       .View(),
                   false, &diag)
                   .Code() == ErrorCode::CyclicDependency);
    NOVA_CHECK(diag.count == 3 && diag.chain[0] == 6 && diag.chain[1] == 7 && diag.chain[2] == 6);
    NOVA_CHECK(Manifest::Parse(a, Substitute(a, "0x03", "0x77").View(), false, &diag).Code() ==
               ErrorCode::MissingDependency);
    NOVA_CHECK(diag.ownerGuid == 2 && diag.missingGuid == 0x77 && diag.count == 2 && diag.chain[0] == 2 &&
               diag.chain[1] == 0x77);
    NOVA_CHECK(Manifest::Parse(a, Substitute(a, "0x06", "0x04").View()).Code() == ErrorCode::DuplicateKey);
    NOVA_CHECK(!Manifest::Parse(a, Substitute(a, "\"Scene\"", "\"Script\"").View()));
    NOVA_CHECK(!Manifest::Parse(a, Substitute(a, "source", "static").View()));
    NOVA_CHECK(!Manifest::Parse(a, Substitute(a, "\"scene\"", "\"ui-layout\"").View()));
    NOVA_CHECK(!Manifest::Parse(a, Substitute(a, "\"engineAbiMajor\":1", "\"engineAbiMajor\":2").View()));
    NOVA_CHECK(!Manifest::Parse(a, StringView(kJson, strlen(kJson) - 1)));
    Pass("BUNDLE-01");
}
struct Fixture {
    rhi::NullDevice& device;
    unsigned count = 0;
    bool failFinal = false;
    bool wrongLease = false;
    template <class T> static Result<ReadLease> Load(Mount& m, const BundleEntry& entry, Span<const uint8_t> bytes) {
        auto req = NOVA_GET(m.Assets().Load<T>(entry.key, Spec(1, bytes)));
        Publish(m.Assets(), req.subscription.ticket, bytes);
        return m.Assets().Acquire(req.handle);
    }
    static Result<ReadLease> Bind(void* ctx, Mount& m, const BundleEntry& entry) {
        auto& f = *static_cast<Fixture*>(ctx);
        ++f.count;
        if (f.wrongLease && entry.key.guid == 5) {
            return *m.Binding(4);
        }
        uint8_t script[] = {'N', 'S', 'R', '1', 1};
        uint8_t scene[] = {'N', 'S', 'C', '1', 1};
        if (entry.key.type == AssetType::Script) {
            return Load<Script>(m, entry, Bytes(script));
        }
        if (entry.key.type == AssetType::Scene) {
            NOVA_CHECK(m.Binding(1) && m.Binding(3));
            NOVA_CHECK(m.World().Spawn({1, 1}, {m.Registry().GameId() == "game.a" ? 11 : 22, {}}));
            return Load<Scene>(m, entry, Bytes(scene));
        }
        if (entry.key.type == AssetType::Texture) {
            NOVA_CHECK(m.Visual().Rebuild(f.device));
            auto pending = NOVA_GET(m.Visual().RequestTexture(entry.key, Spec(1, Bytes(kPixels))));
            Publish(m.Assets(), pending.request.subscription.ticket, Bytes(kPixels));
            return m.Assets().Acquire(pending.request.handle);
        }
        return Load<Blob>(m, entry, m.Registry().GameId() == "game.a" ? Bytes(kA) : Bytes(kB));
    }
    static Result<void> Finalize(void* ctx, Mount& m) {
        auto& f = *static_cast<Fixture*>(ctx);
        if (f.failFinal) {
            f.device.SimulateNextSubmitFailure();
        }
        auto t = m.Visual().Upload();
        if (!t) {
            return t.GetError();
        }
        f.device.CompleteAllSubmissions();
        return m.Visual().Finish(t.Value());
    }
    Binder Hooks() {
        return {this, Bind, Finalize};
    }
};
void Bundles(AllocatorContext a) {
    rhi::DeviceDesc desc{};
    desc.uploadRingBytes = 1024;
    auto deviceStorage = NOVA_GET(rhi::NullDevice::Create(a, desc));
    auto& device = *deviceStorage;
    Fixture f{device};
    {
        BundleRuntime runtime(a, 123);
        auto b = Substitute(a, "game.a", "game.b");
        NOVA_CHECK(!runtime.AtomicCommit() && !runtime.Active());
        NOVA_CHECK(runtime.Prepare(kJson) && runtime.Bind(f.Hooks()) && !runtime.Active());
        NOVA_CHECK(runtime.AtomicCommit() && f.count == 5);
        auto* old = runtime.Active();
        auto savedA = NOVA_GET(old->SaveKey(a, "progress"));
        NOVA_CHECK(savedA.View() == "game.a/progress" && !old->SaveKey(a, "../progress"));
        auto late = NOVA_GET(old->Assets().Load<Blob>({6, AssetType::Blob}, Data()));
        auto samePath = old->Binding(4)->Ticket();
        auto oldWorld = old->World().Key();
        NOVA_CHECK(old->World().Spawn({2, 2}));
        NOVA_CHECK(runtime.Prepare(b.View()) && runtime.Bind(f.Hooks()) && runtime.Active() == old);
        NOVA_CHECK(runtime.AtomicCommit());
        auto* current = runtime.Active();
        auto savedB = NOVA_GET(current->SaveKey(a, "progress"));
        NOVA_CHECK(savedA.View() != savedB.View() && savedB.View() == "game.b/progress");
        NOVA_CHECK(!runtime.Complete(late.subscription.ticket, Bytes(kA)) && !current->Assets().Acquire(late.handle));
        NOVA_CHECK(current->World().Key() != oldWorld && !current->World().Resolve({2, 2}).IsValid());
        NOVA_CHECK(current->Binding(4)->Ticket().domain != samePath.domain && current->Binding(4)->Bytes()[4] == 18);
        auto same = current->World().Resolve({1, 1});
        NOVA_CHECK(current->World().Data(same)->score == 22);
        NOVA_CHECK(runtime.Prepare(kJson) && runtime.Bind(f.Hooks()) && runtime.AtomicCommit());
        current = runtime.Active();
        NOVA_CHECK(current->World().Key() != oldWorld && current->Binding(4)->Bytes()[4] == 17);
        NOVA_CHECK(NOVA_GET(current->SaveKey(a, "progress")).View() == savedA.View());
        NOVA_CHECK(!runtime.Complete(late.subscription.ticket, Bytes(kA)));
        Pass("BUNDLE-02");
        const auto world = current->World().Key();
        const auto visual = current->Visual().Visual();
        const auto texture = current->Binding(3)->Ticket();
        const auto live = device.LiveTextureCount();
        auto mismatch = Substitute(a, "\"width\":2", "\"width\":3");
        NOVA_CHECK(runtime.Prepare(mismatch.View()) && !runtime.Bind(f.Hooks()) && runtime.Active() == current);
        device.CompleteAllSubmissions();
        f.wrongLease = true;
        NOVA_CHECK(runtime.Prepare(b.View()) && !runtime.Bind(f.Hooks()) && !runtime.AtomicCommit());
        f.wrongLease = false;
        device.CompleteAllSubmissions();
        NOVA_CHECK(runtime.Active() == current && device.LiveTextureCount() == live);
        f.failFinal = true;
        f.count = 0;
        NOVA_CHECK(runtime.Prepare(b.View()) && runtime.Bind(f.Hooks()).Code() == ErrorCode::InternalError &&
                   f.count == 5);
        device.CompleteAllSubmissions();
        NOVA_CHECK(!runtime.AtomicCommit() && runtime.Active() == current && device.LiveTextureCount() == live);
        NOVA_CHECK(current->World().Key() == world && current->Binding(3)->Ticket() == texture &&
                   current->Visual().Visual() == visual);
        auto h = NOVA_GET(current->World().Spawn({7, 8}, {98, {}}));
        NOVA_CHECK(current->World().SetLocal(h, {}) && current->World().Refresh() &&
                   current->World().Data(h)->score == 98);
        f.failFinal = false;
        NOVA_CHECK(runtime.Prepare(b.View()) && runtime.Bind(f.Hooks()) && runtime.AtomicCommit());
        NOVA_CHECK(runtime.Active()->Registry().GameId() == "game.b" && runtime.Active()->Binding(4)->Bytes()[4] == 18);
        // Complete round-trip B -> A after retry recovery.
        NOVA_CHECK(runtime.Prepare(kJson) && runtime.Bind(f.Hooks()) && runtime.AtomicCommit());
        NOVA_CHECK(runtime.Active()->Registry().GameId() == "game.a" && runtime.Active()->Binding(4)->Bytes()[4] == 17);
    }
    device.CompleteAllSubmissions();
    NOVA_CHECK(!device.LiveTextureCount() && !device.LiveBufferCount() && !device.PendingDeferredCount());
    Pass("BUNDLE-03");
}
// A source manifest, not an offline index. Script and scene are the only roots;
// every blob is required via a chain crossing multiple slot pages.
String LargeManifest(AllocatorContext a, uint32_t count, bool cycle = false) {
    String text(a);
    NOVA_CHECK(text.TryAssign(R"json({"bundleFormatVersion":1,"engineAbiMajor":1,"engineAbiMinorMin":0,
"scriptMode":"source","gameId":"large","entryScript":"res://main","initialScene":"res://scene",
"assets":[{"guid":"0x1","type":"Script","path":"res://main"},
{"guid":"0x2","type":"Scene","path":"res://scene","dependencies":["0x1","0x3"]})json"));
    for (uint32_t i = 3; i <= count; ++i) {
        char row[144];
        const int len = snprintf(row, sizeof(row),
                                 R"json(,{"guid":"0x%x","type":"Blob","path":"res://b%u")json", i, i);
        NOVA_CHECK(len > 0 && size_t(len) < sizeof(row) && text.TryAppend(row));
        if (i != count || cycle) {
            const int n = snprintf(row, sizeof(row), R"json(,"dependencies":["0x%x"])json", i < count ? i + 1 : 65);
            NOVA_CHECK(n > 0 && size_t(n) < sizeof(row) && text.TryAppend(row));
        }
        NOVA_CHECK(text.TryAppend("}"));
    }
    NOVA_CHECK(text.TryAppend("]}"));
    return text;
}
struct Chain {
    uint32_t visited = 0;
    bool failScene = false;
    static Result<ReadLease> Bind(void* context, Mount& mount, const BundleEntry& entry) {
        auto& state = *static_cast<Chain*>(context);
        ++state.visited;
        for (uint32_t i = 0; i < entry.dependencyCount; ++i) {
            NOVA_CHECK(mount.Binding(entry.dependencies[i]));
        }
        if (entry.key.type == AssetType::Script) {
            constexpr uint8_t script[] = {'N', 'S', 'R', '1', 3};
            return Fixture::Load<Script>(mount, entry, Bytes(script));
        }
        if (entry.key.type == AssetType::Scene) {
            if (state.failScene) {
                return Error{ErrorCode::IncompatibleContent, "test", "last entry"};
            }
            constexpr uint8_t scene[] = {'N', 'S', 'C', '1', 4};
            return Fixture::Load<Scene>(mount, entry, Bytes(scene));
        }
        return Fixture::Load<Blob>(mount, entry, Bytes(kA));
    }
};
struct FaultAllocator final : IAllocator {
    explicit FaultAllocator(AllocatorContext source) : backing(source) {}
    AllocatorContext backing;
    uint64_t id = NextAllocatorInstanceId();
    uint32_t failAfter = UINT32_MAX;
    void* Allocate(size_t bytes, size_t alignment) noexcept override {
        if (!failAfter) {
            return nullptr;
        }
        --failAfter;
        return backing.AllocateRaw(bytes, alignment);
    }
    bool Deallocate(void* ptr, size_t bytes, size_t alignment) noexcept override {
        return backing.DeallocateRaw(ptr, bytes, alignment);
    }
    uint64_t InstanceId() const noexcept override {
        return id;
    }
};
void PageRecovery(AllocatorContext a) {
    FaultAllocator fault(a);
    AssetManager assets(MakeAllocatorContext(fault), kDomain);
    const auto first = Loaded(assets, 1);
    for (uint32_t i = 2; i <= 64; ++i) {
        NOVA_CHECK(Loaded(assets, i).index == i - 1);
    }
    // No allocation for an existing slot. Roll back page and pin failures
    // without publishing slot 64, then retry the very same key.
    fault.failAfter = 0;
    NOVA_CHECK(assets.Load<Blob>({65, AssetType::Blob}, Data()).Code() == ErrorCode::OutOfMemory);
    NOVA_CHECK(!assets.Acquire(AssetHandle<Blob>{64, first.generation}));
    NOVA_CHECK(NOVA_GET(assets.Load<Blob>({1, AssetType::Blob}, Data())).handle == first);
    fault.failAfter = 1;
    NOVA_CHECK(assets.Load<Blob>({65, AssetType::Blob}, Data()).Code() == ErrorCode::OutOfMemory);
    NOVA_CHECK(assets.Acquire(first));
    fault.failAfter = UINT32_MAX;
    auto last = Loaded(assets, 65);
    NOVA_CHECK(last.index == 64 && assets.Reclaim(UINT64_MAX) == 65 * sizeof(kA));
    NOVA_CHECK(!assets.Acquire(first) && !assets.Acquire(last));
    for (uint32_t i = 1; i <= 65; ++i) {
        auto handle = Loaded(assets, i);
        NOVA_CHECK(handle.index < 65 && handle.generation != last.generation);
    }
    NOVA_CHECK(!assets.Acquire(first) && !assets.Acquire(last));
    printf("ASSET_PAGES failed_page=1 failed_pin=1 retried=65 stale_rejected=1\n");
}
struct BudgetAllocator final : IAllocator {
    explicit BudgetAllocator(AllocatorContext source) : backing(source) {}
    AllocatorContext backing;
    uint64_t id = NextAllocatorInstanceId();
    std::atomic<uint64_t> allocCalls{0};
    std::atomic<uint64_t> activeBytes{0};
    std::atomic<uint64_t> peakBytes{0};
    std::atomic<bool> gateArmed{false};
    std::atomic<bool> gateHit{false};
    std::atomic<bool> gateRelease{false};
    void ResetPeak() noexcept {
        peakBytes.store(activeBytes.load(std::memory_order_acquire), std::memory_order_release);
    }
    void* Allocate(size_t bytes, size_t alignment) noexcept override {
        void* ptr = backing.AllocateRaw(bytes, alignment);
        if (!ptr) {
            return nullptr;
        }
        allocCalls.fetch_add(1, std::memory_order_relaxed);
        const uint64_t cur = activeBytes.fetch_add(bytes, std::memory_order_acq_rel) + bytes;
        uint64_t prev = peakBytes.load(std::memory_order_relaxed);
        while (cur > prev && !peakBytes.compare_exchange_weak(prev, cur, std::memory_order_acq_rel)) {
        }
        if (gateArmed.exchange(false, std::memory_order_acq_rel)) {
            gateHit.store(true, std::memory_order_release);
            while (!gateRelease.load(std::memory_order_acquire)) {
            }
        }
        return ptr;
    }
    bool Deallocate(void* ptr, size_t bytes, size_t alignment) noexcept override {
        if (!backing.DeallocateRaw(ptr, bytes, alignment)) {
            return false;
        }
        activeBytes.fetch_sub(bytes, std::memory_order_acq_rel);
        return true;
    }
    uint64_t InstanceId() const noexcept override {
        return id;
    }
};
void BudgetReservation(AllocatorContext a) {
    BudgetAllocator alloc(a);
    Limits limits{};
    limits.pendingBytes = 10; // Fits exactly 2 copies of kA (5 bytes each).
    {
        AssetManager mgr(MakeAllocatorContext(alloc), kDomain, {}, limits);
        auto p0 = NOVA_GET(mgr.Load<Blob>({100, AssetType::Blob}, Data()));
        auto p1 = NOVA_GET(mgr.Load<Blob>({101, AssetType::Blob}, Data()));
        NOVA_CHECK(mgr.Complete(p0.subscription.ticket, Bytes(kA)));
        NOVA_CHECK(mgr.Complete(p1.subscription.ticket, Bytes(kA)));
        NOVA_CHECK(mgr.PendingBytes() == 10);

        // Full queue: 4 concurrent/sequential over-capacity Completions must perform ZERO allocations.
        Request<Blob> over[4]{};
        for (uint32_t i = 0; i < 4; ++i) {
            over[i] = NOVA_GET(mgr.Load<Blob>({200 + i, AssetType::Blob}, Data()));
        }
        const uint64_t callsBefore = alloc.allocCalls.load(std::memory_order_acquire);
        const uint64_t activeBefore = alloc.activeBytes.load(std::memory_order_acquire);
        alloc.ResetPeak();
        std::atomic<uint32_t> oocCount{0};
        auto rejectOne = [&](uint32_t i) {
            if (mgr.Complete(over[i].subscription.ticket, Bytes(kA)).Code() == ErrorCode::OutOfCapacity) {
                oocCount.fetch_add(1, std::memory_order_relaxed);
            }
        };
#if defined(__EMSCRIPTEN__)
        for (uint32_t i = 0; i < 4; ++i) {
            rejectOne(i);
        }
#else
        std::atomic<uint32_t> ready{0};
        std::thread threads[4];
        for (uint32_t i = 0; i < 4; ++i) {
            threads[i] = std::thread([&, i]() {
                ready.fetch_add(1, std::memory_order_acq_rel);
                while (ready.load(std::memory_order_acquire) != 4) {
                }
                rejectOne(i);
            });
        }
        for (auto& th : threads) {
            th.join();
        }
#endif
        NOVA_CHECK(oocCount.load(std::memory_order_acquire) == 4);
        NOVA_CHECK(alloc.allocCalls.load(std::memory_order_acquire) == callsBefore);
        NOVA_CHECK(alloc.peakBytes.load(std::memory_order_acquire) == activeBefore);
        NOVA_CHECK(mgr.PendingBytes() == 10);

        // Size mismatch & null span rejected before budget reservation with ZERO allocations.
        auto badSize = NOVA_GET(mgr.Load<Blob>({210, AssetType::Blob}, Data()));
        auto badNull = NOVA_GET(mgr.Load<Blob>({211, AssetType::Blob}, Data()));
        const uint64_t callsBeforeBad = alloc.allocCalls.load(std::memory_order_acquire);
        NOVA_CHECK(mgr.Complete(badSize.subscription.ticket, Bytes(kPixels)).Code() == ErrorCode::IncompatibleContent);
        NOVA_CHECK(mgr.Complete(badNull.subscription.ticket, Span<const uint8_t>{nullptr, sizeof(kA)}).Code() ==
                   ErrorCode::IncompatibleContent);
        NOVA_CHECK(alloc.allocCalls.load(std::memory_order_acquire) == callsBeforeBad && mgr.PendingBytes() == 10);

        // Drain queue and verify same-ticket duplicate Complete() never double-reserves.
        NOVA_CHECK(mgr.Publish(p0.subscription.ticket) && mgr.Publish(p1.subscription.ticket));
        NOVA_CHECK(mgr.PendingBytes() == 0);
        auto single = NOVA_GET(mgr.Load<Blob>({220, AssetType::Blob}, Data()));
        const uint64_t callsBeforeDup = alloc.allocCalls.load(std::memory_order_acquire);
        std::atomic<uint32_t> dupOk{0};
        std::atomic<uint32_t> dupStale{0};
        auto completeSame = [&]() {
            auto r = mgr.Complete(single.subscription.ticket, Bytes(kA));
            if (r) {
                dupOk.fetch_add(1, std::memory_order_relaxed);
            } else if (r.Code() == ErrorCode::StaleLease) {
                dupStale.fetch_add(1, std::memory_order_relaxed);
            }
        };
#if defined(__EMSCRIPTEN__)
        for (uint32_t i = 0; i < 4; ++i) {
            completeSame();
        }
#else
        std::atomic<uint32_t> dupReady{0};
        std::thread dupThreads[4];
        for (uint32_t i = 0; i < 4; ++i) {
            dupThreads[i] = std::thread([&]() {
                dupReady.fetch_add(1, std::memory_order_acq_rel);
                while (dupReady.load(std::memory_order_acquire) != 4) {
                }
                completeSame();
            });
        }
        for (auto& th : dupThreads) {
            th.join();
        }
#endif
        NOVA_CHECK(dupOk.load() == 1 && dupStale.load() == 3);
        NOVA_CHECK(alloc.allocCalls.load(std::memory_order_acquire) - callsBeforeDup == 2);
        NOVA_CHECK(mgr.PendingBytes() == sizeof(kA));
        NOVA_CHECK(mgr.Publish(single.subscription.ticket) && mgr.PendingBytes() == 0);

        // Native mid-Complete interleaving: Fail, Cancel, Supersede, and Cancel+Reclaim+Reuse
        // while a worker holds a reserved budget in Phase 2 (outside m_lock).
        bool interleaveOk = true;
#if !defined(__EMSCRIPTEN__)
        {
            // (a) Fail rejected with StaleLease, Cancel succeeds, worker drops payload & returns budget.
            auto rCancel = mgr.Load<Blob>({300, AssetType::Blob}, Data());
            interleaveOk = interleaveOk && bool(rCancel);
            if (rCancel) {
                alloc.gateHit.store(false, std::memory_order_release);
                alloc.gateRelease.store(false, std::memory_order_release);
                alloc.gateArmed.store(true, std::memory_order_release);
                Result<void> workerRes{};
                std::thread worker([&]() { workerRes = mgr.Complete(rCancel.Value().subscription.ticket, Bytes(kA)); });
                while (!alloc.gateHit.load(std::memory_order_acquire)) {
                }
                interleaveOk = interleaveOk && (mgr.PendingBytes() == sizeof(kA));
                interleaveOk = interleaveOk &&
                               (mgr.Fail(rCancel.Value().subscription.ticket, ErrorCode::IOError).Code() ==
                                ErrorCode::StaleLease);
                interleaveOk = interleaveOk &&
                               (mgr.Complete(rCancel.Value().subscription.ticket, Bytes(kA)).Code() ==
                                ErrorCode::StaleLease);
                interleaveOk = interleaveOk && bool(mgr.Cancel(rCancel.Value().subscription));
                interleaveOk = interleaveOk && (mgr.PendingBytes() == sizeof(kA));
                alloc.gateRelease.store(true, std::memory_order_release);
                worker.join();
                interleaveOk = interleaveOk && (workerRes.Code() == ErrorCode::StaleLease);
                interleaveOk = interleaveOk && (mgr.PendingBytes() == 0);
            }
        }
        {
            // (b) Version supersede mid-Complete: old reservation protects physical pendingBytes
            // until the superseded worker drops its allocation, then exact old size is returned.
            constexpr uint8_t kEight[] = {'N', 'B', 'L', '1', 1, 2, 3, 4}; // 8 bytes; 5 + 8 = 13 > 10
            const AssetKey kSup{301, AssetType::Blob};
            auto v1 = mgr.Load<Blob>(kSup, Data(1));
            interleaveOk = interleaveOk && bool(v1);
            if (v1) {
                alloc.gateHit.store(false, std::memory_order_release);
                alloc.gateRelease.store(false, std::memory_order_release);
                alloc.gateArmed.store(true, std::memory_order_release);
                Result<void> workerRes{};
                std::thread worker([&]() { workerRes = mgr.Complete(v1.Value().subscription.ticket, Bytes(kA)); });
                while (!alloc.gateHit.load(std::memory_order_acquire)) {
                }
                auto v2 = mgr.Load<Blob>(kSup, Spec(2, Bytes(kEight)));
                interleaveOk = interleaveOk && bool(v2) && v2.Value().started;
                const uint64_t callsBeforeOoc = alloc.allocCalls.load(std::memory_order_acquire);
                // 8 > 10 - 5 -> rejected before allocation!
                interleaveOk = interleaveOk &&
                               (mgr.Complete(v2.Value().subscription.ticket, Bytes(kEight)).Code() ==
                                ErrorCode::OutOfCapacity);
                interleaveOk = interleaveOk && (alloc.allocCalls.load(std::memory_order_acquire) == callsBeforeOoc);
                alloc.gateRelease.store(true, std::memory_order_release);
                worker.join();
                interleaveOk = interleaveOk && (workerRes.Code() == ErrorCode::StaleLease);
                interleaveOk = interleaveOk && (mgr.PendingBytes() == 0);
                // Retry v2 now succeeds.
                auto v2Retry = mgr.Load<Blob>(kSup, Spec(2, Bytes(kEight)));
                interleaveOk = interleaveOk && bool(v2Retry) &&
                               bool(mgr.Complete(v2Retry.Value().subscription.ticket, Bytes(kEight))) &&
                               (mgr.PendingBytes() == sizeof(kEight)) &&
                               bool(mgr.Publish(v2Retry.Value().subscription.ticket)) && (mgr.PendingBytes() == 0);
            }
        }
        {
            // (c) Cancel + Reclaim + Slot reuse mid-Complete leaves reused slot intact & PendingBytes == 0.
            (void)mgr.Reclaim(UINT64_MAX);
            auto rReclaim = mgr.Load<Blob>({302, AssetType::Blob}, Data());
            interleaveOk = interleaveOk && bool(rReclaim);
            if (rReclaim) {
                const uint32_t oldIdx = rReclaim.Value().handle.index;
                alloc.gateHit.store(false, std::memory_order_release);
                alloc.gateRelease.store(false, std::memory_order_release);
                alloc.gateArmed.store(true, std::memory_order_release);
                Result<void> workerRes{};
                std::thread worker(
                    [&]() { workerRes = mgr.Complete(rReclaim.Value().subscription.ticket, Bytes(kA)); });
                while (!alloc.gateHit.load(std::memory_order_acquire)) {
                }
                interleaveOk = interleaveOk && bool(mgr.Cancel(rReclaim.Value().subscription));
                (void)mgr.Reclaim(UINT64_MAX);
                auto reused = mgr.Load<Blob>({303, AssetType::Blob}, Data());
                interleaveOk = interleaveOk && bool(reused) && (reused.Value().handle.index == oldIdx) &&
                               bool(mgr.Complete(reused.Value().subscription.ticket, Bytes(kA))) &&
                               bool(mgr.Publish(reused.Value().subscription.ticket));
                alloc.gateRelease.store(true, std::memory_order_release);
                worker.join();
                interleaveOk = interleaveOk && (workerRes.Code() == ErrorCode::StaleLease);
                interleaveOk = interleaveOk && (mgr.PendingBytes() == 0);
                auto lease = mgr.Acquire(reused.Value().handle);
                interleaveOk = interleaveOk && bool(lease) && (lease.Value().Bytes()[4] == 17);
            }
        }
#endif
        NOVA_CHECK(interleaveOk);
        // Leave one staged candidate alive across AssetManager destruction to verify leak-free teardown.
        auto staged = NOVA_GET(mgr.Load<Blob>({399, AssetType::Blob}, Data()));
        NOVA_CHECK(mgr.Complete(staged.subscription.ticket, Bytes(kA)) && mgr.PendingBytes() == sizeof(kA));
    }
    NOVA_CHECK(alloc.activeBytes.load(std::memory_order_acquire) == 0);
}
void Capacity(AllocatorContext a) {
    static_assert(sizeof(Manifest) < 2048);
    static_assert(sizeof(AssetManager) < 2048);
    BundleRuntime runtime(a, 777);
    LoadTicket previous{};
    for (uint32_t count : {64u, 65u, 1108u, AssetManager::kCapacity}) {
        auto json = LargeManifest(a, count);
        Chain state;
        NOVA_CHECK(runtime.Prepare(json.View()));
        NOVA_CHECK(runtime.Bind({&state, Chain::Bind}) && state.visited == count && runtime.AtomicCommit());
        auto& mount = *runtime.Active();
        NOVA_CHECK(mount.Registry().Entries().Size() == count && mount.Registry().Closure().Size() == count);
        NOVA_CHECK(mount.Binding(2)->Ticket().index == count - 1 && mount.Binding(count));
        if (count > 64) {
            NOVA_CHECK(runtime.Complete(previous, Bytes(kA)).Code() == ErrorCode::StaleLease);
        }
        previous = mount.Binding(3)->Ticket();
        NOVA_CHECK(mount.Assets().IsCurrent(previous) && mount.Assets().Reclaim(UINT64_MAX) == 0);
        if (count == AssetManager::kCapacity) {
            NOVA_CHECK(mount.Assets().Load<Blob>({count + 1, AssetType::Blob}, Data()).Code() ==
                       ErrorCode::OutOfCapacity);
        }
        printf("MOUNT count=%u bound=%u last_slot=%u\n", count, state.visited, mount.Binding(2)->Ticket().index);
    }
    auto* active = runtime.Active();
    NOVA_CHECK(runtime.Prepare(LargeManifest(a, AssetManager::kCapacity + 1).View()).Code() == ErrorCode::OutOfCapacity);
    NOVA_CHECK(runtime.Prepare(LargeManifest(a, 1108, true).View()).Code() == ErrorCode::CyclicDependency);
    Chain failed{0, true};
    NOVA_CHECK(runtime.Prepare(LargeManifest(a, 1108).View()));
    NOVA_CHECK(runtime.Bind({&failed, Chain::Bind}).Code() == ErrorCode::IncompatibleContent && failed.visited == 1108);
    NOVA_CHECK(!runtime.AtomicCommit() && active == runtime.Active() && active->Assets().IsCurrent(previous));
    NOVA_CHECK(active->Binding(3)->Bytes()[4] == 17);
    Chain retry;
    NOVA_CHECK(runtime.Prepare(LargeManifest(a, 65).View()) && runtime.Bind({&retry, Chain::Bind}) &&
               runtime.AtomicCommit() && retry.visited == 65);
    NOVA_CHECK(runtime.Complete(previous, Bytes(kA)).Code() == ErrorCode::StaleLease);
}
} // namespace
int main() {
    HeapAllocator heap;
    auto a = heap.Context();
    Typed(a);
    Coalesce(a);
    Validation(a);
    Leases(heap);
    Reclaim(a);
    Textures(a);
    Parse(a);
    Bundles(a);
    PageRecovery(a);
    BudgetReservation(a);
    Capacity(a);
    NOVA_CHECK(!heap.ActiveCount() && !heap.ActiveBytes() && !heap.InvalidDeallocationCount() &&
               !heap.CrossContextDeallocationCount());
    printf("NOVA_ASSET_TESTS groups=%u checks=%u leaks=0\n", groups, checks);
    return groups == 12 ? 0 : 1;
}
