#include "asset.hpp"
#include "backends/null/null_device.hpp"
#include "hydration.hpp"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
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
Span<const uint8_t> TextBytes(const char* s) {
    return {reinterpret_cast<const uint8_t*>(s), strlen(s)};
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

void WriteU16Le(Array<uint8_t>& out, uint16_t v) {
    NOVA_CHECK(out.TryPushBack(uint8_t(v & 0xFFu)) && out.TryPushBack(uint8_t((v >> 8u) & 0xFFu)));
}
void WriteU32Le(Array<uint8_t>& out, uint32_t v) {
    for (unsigned i = 0; i < 4; ++i) {
        NOVA_CHECK(out.TryPushBack(uint8_t((v >> (8u * i)) & 0xFFu)));
    }
}
void WriteU64Le(Array<uint8_t>& out, uint64_t v) {
    for (unsigned i = 0; i < 8; ++i) {
        NOVA_CHECK(out.TryPushBack(uint8_t((v >> (8u * i)) & 0xFFu)));
    }
}
Array<uint8_t> MakeNat1Sample(AllocatorContext a, uint64_t tileGuid, uint8_t seed) {
    // 4x4 NAT1 atlas with 1 tile (2x2 at 1,1).
    Array<uint8_t> buf(a);
    NOVA_CHECK(buf.Reserve(16 + 16 + 4 * 4 * 4));
    const char magic[4] = {'N', 'A', 'T', '1'};
    for (char c : magic) {
        NOVA_CHECK(buf.TryPushBack(uint8_t(c)));
    }
    WriteU16Le(buf, 4);
    WriteU16Le(buf, 4);
    WriteU32Le(buf, 1); // premultiplied
    WriteU32Le(buf, 1); // 1 tile
    WriteU64Le(buf, tileGuid);
    WriteU16Le(buf, 1);
    WriteU16Le(buf, 1);
    WriteU16Le(buf, 2);
    WriteU16Le(buf, 2);
    for (uint32_t i = 0; i < 4u * 4u * 4u; ++i) {
        NOVA_CHECK(buf.TryPushBack(uint8_t((seed + i) & 0xFFu)));
    }
    return buf;
}
Array<uint8_t> MakeNat2Sample(AllocatorContext a, uint8_t seed0, uint8_t seed1) {
    // 2-page NAT2 atlas: page 0 = 4x4 (64 B), page 1 = 4x3 (48 B), 2 tiles.
    Array<uint8_t> buf(a);
    const uint32_t page0Off = 20u + 2u * 16u + 2u * 20u; // 92
    const uint32_t page0Bytes = 4u * 4u * 4u;            // 64
    const uint32_t page1Off = page0Off + page0Bytes;     // 156
    const uint32_t page1Bytes = 4u * 3u * 4u;            // 48
    NOVA_CHECK(buf.Reserve(page1Off + page1Bytes));
    const char magic[4] = {'N', 'A', 'T', '2'};
    for (char c : magic) {
        NOVA_CHECK(buf.TryPushBack(uint8_t(c)));
    }
    WriteU32Le(buf, 3u); // premultiplied | extruded
    WriteU32Le(buf, 2u); // pageCount
    WriteU32Le(buf, 2u); // tileCount
    WriteU32Le(buf, 0u); // reserved
    // Page 0 desc
    WriteU16Le(buf, 4u);
    WriteU16Le(buf, 4u);
    WriteU32Le(buf, page0Off);
    WriteU32Le(buf, page0Bytes);
    WriteU32Le(buf, 0u);
    // Page 1 desc
    WriteU16Le(buf, 4u);
    WriteU16Le(buf, 3u);
    WriteU32Le(buf, page1Off);
    WriteU32Le(buf, page1Bytes);
    WriteU32Le(buf, 0u);
    // Tile 0 (guid 1, page 0)
    WriteU64Le(buf, 1u);
    WriteU16Le(buf, 1u);
    WriteU16Le(buf, 1u);
    WriteU16Le(buf, 2u);
    WriteU16Le(buf, 2u);
    WriteU16Le(buf, 0u);
    WriteU16Le(buf, 0u);
    // Tile 1 (guid 2, page 1)
    WriteU64Le(buf, 2u);
    WriteU16Le(buf, 1u);
    WriteU16Le(buf, 1u);
    WriteU16Le(buf, 2u);
    WriteU16Le(buf, 1u);
    WriteU16Le(buf, 1u);
    WriteU16Le(buf, 0u);
    for (uint32_t i = 0; i < page0Bytes; ++i) {
        NOVA_CHECK(buf.TryPushBack(uint8_t((seed0 + i) & 0xFFu)));
    }
    for (uint32_t i = 0; i < page1Bytes; ++i) {
        NOVA_CHECK(buf.TryPushBack(uint8_t((seed1 + i) & 0xFFu)));
    }
    return buf;
}
Array<uint8_t> MakeNpf1Sample(AllocatorContext a) {
    Array<uint8_t> buf(a);
    NOVA_CHECK(buf.Reserve(20u + 14u + 1u));
    const char magic[4] = {'N', 'P', 'F', '1'};
    for (char c : magic) {
        NOVA_CHECK(buf.TryPushBack(uint8_t(c)));
    }
    WriteU64Le(buf, 0u); // base
    WriteU32Le(buf, 1u); // version
    WriteU32Le(buf, 1u); // count
    WriteU64Le(buf, 101u);
    NOVA_CHECK(buf.TryPushBack(1u)); // Boolean
    NOVA_CHECK(buf.TryPushBack(0u)); // not overridden
    WriteU32Le(buf, 1u);             // length
    NOVA_CHECK(buf.TryPushBack(1u)); // true
    return buf;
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

    // Default pluggable validator accepts real .das / .rml / .rcss / JSON / NAT1 / NAT2 / NPF1 payloads.
    {
        const auto dasBytes = TextBytes("options gen2\n[export]\ndef on_step() { return; }\n");
        auto reqDas = NOVA_GET(manager.Load<Script>({501, AssetType::Script}, Spec(1, dasBytes)));
        Publish(manager, reqDas.subscription.ticket, dasBytes);
        NOVA_CHECK(NOVA_GET(manager.Acquire(reqDas.handle)).Bytes().Size() == dasBytes.Size());

        const auto rmlBytes = TextBytes("<rml><head></head><body><p>HUD</p></body></rml>");
        auto reqRml = NOVA_GET(manager.Load<UIDocument>({502, AssetType::UIDocument}, Spec(1, rmlBytes)));
        Publish(manager, reqRml.subscription.ticket, rmlBytes);
        NOVA_CHECK(NOVA_GET(manager.Acquire(reqRml.handle)).Bytes().Size() == rmlBytes.Size());

        const auto rcssBytes = TextBytes("body { width: 100%; height: 100%; }");
        auto reqRcss = NOVA_GET(manager.Load<UIStyle>({503, AssetType::UIStyle}, Spec(1, rcssBytes)));
        Publish(manager, reqRcss.subscription.ticket, rcssBytes);
        NOVA_CHECK(NOVA_GET(manager.Acquire(reqRcss.handle)).Bytes().Size() == rcssBytes.Size());

        const auto jsonScene = TextBytes("{\"name\":\"level_01\",\"actors\":4}");
        auto reqScene = NOVA_GET(manager.Load<Scene>({504, AssetType::Scene}, Spec(1, jsonScene)));
        Publish(manager, reqScene.subscription.ticket, jsonScene);
        NOVA_CHECK(NOVA_GET(manager.Acquire(reqScene.handle)).Bytes().Size() == jsonScene.Size());

        auto nat1 = MakeNat1Sample(allocator, 77, 0x10);
        auto reqNat1 = NOVA_GET(manager.Load<Texture>({505, AssetType::Texture}, Spec(1, nat1.AsSpan())));
        Publish(manager, reqNat1.subscription.ticket, nat1.AsSpan());
        auto reqNat1Blob = NOVA_GET(manager.Load<Blob>({506, AssetType::Blob}, Spec(1, nat1.AsSpan())));
        Publish(manager, reqNat1Blob.subscription.ticket, nat1.AsSpan());

        auto nat2 = MakeNat2Sample(allocator, 0x20, 0x40);
        auto reqNat2 = NOVA_GET(manager.Load<Texture>({507, AssetType::Texture}, Spec(1, nat2.AsSpan())));
        Publish(manager, reqNat2.subscription.ticket, nat2.AsSpan());

        auto npf1 = MakeNpf1Sample(allocator);
        auto reqNpf1 = NOVA_GET(manager.Load<Blob>({508, AssetType::Blob}, Spec(1, npf1.AsSpan())));
        Publish(manager, reqNpf1.subscription.ticket, npf1.AsSpan());
    }

    // Custom pluggable validator overrides default validation cleanly.
    {
        struct CustomCtx {
            uint32_t calls = 0;
            static bool Validate(void* ctx, AssetType type, Span<const uint8_t> data, uint32_t) {
                auto& self = *static_cast<CustomCtx*>(ctx);
                ++self.calls;
                return type == AssetType::Blob && data.Size() >= 4 && memcmp(data.Data(), "CUST", 4) == 0;
            }
        } customCtx;
        AssetManager customMgr(allocator, {9, 10, 99}, {}, {}, ContentValidator{&customCtx, CustomCtx::Validate});
        constexpr uint8_t kCustomOk[] = {'C', 'U', 'S', 'T', 9};
        auto okReq = NOVA_GET(customMgr.Load<Blob>({600, AssetType::Blob}, Spec(1, Bytes(kCustomOk))));
        Publish(customMgr, okReq.subscription.ticket, Bytes(kCustomOk));
        auto rejReq = NOVA_GET(customMgr.Load<Blob>({601, AssetType::Blob}, Data(1)));
        NOVA_CHECK(customMgr.Complete(rejReq.subscription.ticket, Bytes(kA)).Code() == ErrorCode::IncompatibleContent);
        NOVA_CHECK(customCtx.calls == 2);
    }
    Pass("ASSET-03");
}
void Leases(HeapAllocator& heap) {
    static_assert(sizeof(ReadLease) <= 16);
    ReadLease survivor;
    ReadLease oldReaderSurvivesEvict;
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
        NOVA_CHECK(manager.InspectMemory().retiredLeaseBytes == 0);
        NOVA_CHECK(manager.Publish(t));
        const auto swapped = manager.InspectMemory();
        NOVA_CHECK(swapped.retiredLeaseBytes == sizeof(kA) && swapped.leasedPinnedBytes == sizeof(kA) &&
                   swapped.evictableBytes == sizeof(kB) && swapped.pinnedSlots == 0);

        // Decoupled ReadLease payload refcount:
        // Active v2 ReadLease pins v2 against eviction, while old v1 ReadLease does NOT pin v2!
        survivor = NOVA_GET(manager.Acquire(h));
        const auto pinned = manager.InspectMemory();
        NOVA_CHECK(pinned.leasedPinnedBytes == sizeof(kA) + sizeof(kB) && pinned.pinnedSlots == 1);
        NOVA_CHECK(manager.Reclaim(UINT64_MAX) == 0);
        NOVA_CHECK(survivor.Ticket().version == 2 && survivor.Bytes()[4] == 18 && first.Bytes()[4] == 17);
        auto before = heap.ActiveBytes();
        first = {};
        NOVA_CHECK(before == heap.ActiveBytes() && second.Bytes()[4] == 17);
        NOVA_CHECK(manager.InspectMemory().retiredLeaseBytes == sizeof(kA));
        second = {};
        NOVA_CHECK(heap.ActiveBytes() < before);
        NOVA_CHECK(manager.InspectMemory().retiredLeaseBytes == 0);

        // Verify old v1 lease NEVER pins a newly published v2 slot when v2 itself has zero readers!
        const AssetKey decKey{44, AssetType::Blob};
        auto r1 = NOVA_GET(manager.Load<Blob>(decKey, Spec(1, Bytes(kA))));
        Publish(manager, r1.subscription.ticket, Bytes(kA));
        oldReaderSurvivesEvict = NOVA_GET(manager.Acquire(r1.handle));
        auto r2 = NOVA_GET(manager.Load<Blob>(decKey, Spec(2, Bytes(kB))));
        Publish(manager, r2.subscription.ticket, Bytes(kB));
        // Only old v1 lease is held -> v2 MUST be evictable without invalidating old v1 bytes!
        NOVA_CHECK(manager.Reclaim(UINT64_MAX) == sizeof(kB));
        NOVA_CHECK(!manager.Acquire(r1.handle));
        NOVA_CHECK(oldReaderSurvivesEvict.Ticket().version == 1 && oldReaderSurvivesEvict.Bytes()[4] == 17);
        const auto evicted = manager.InspectMemory();
        NOVA_CHECK(evicted.retiredLeaseBytes == sizeof(kA) && evicted.leasedPinnedBytes == sizeof(kA) + sizeof(kB) &&
                   evicted.activeSlots == 1 && evicted.pinnedSlots == 1 && evicted.evictableBytes == 0);
        // Reuse the slot while another version is retired. Neither charge pins a current slot.
        auto recycled = Loaded(manager, 47);
        NOVA_CHECK(recycled.index == r1.handle.index && recycled.generation != r1.handle.generation);
        auto extra = NOVA_GET(manager.Acquire(recycled));
        auto r3 = NOVA_GET(manager.Load<Blob>({47, AssetType::Blob}, Spec(2, Bytes(kB))));
        Publish(manager, r3.subscription.ticket, Bytes(kB));
        NOVA_CHECK(manager.InspectMemory().retiredLeaseBytes == 2 * sizeof(kA));
        NOVA_CHECK(manager.Reclaim(UINT64_MAX) == sizeof(kB));
        extra = {};
        NOVA_CHECK(manager.InspectMemory().retiredLeaseBytes == sizeof(kA));
        AssetManager other(heap.Context(), {9, 20, 21});
        NOVA_CHECK(other.InspectMemory().retiredLeaseBytes == 0);
    }
    NOVA_CHECK(survivor.Bytes()[4] == 18);
    NOVA_CHECK(oldReaderSurvivesEvict.Bytes()[4] == 17);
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
    const Transform2D entityTransform = Transform2D::Translation({10, 20});
    auto collision = [&]() { return Rect2{{entityTransform.m02, entityTransform.m12}, {12, 18}}; };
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
        NOVA_CHECK(placeholder && original.visualView && bridge.VisualView() == original.visualView);
        NOVA_CHECK(device.Stats().copyCalls == 1);
        NOVA_CHECK(NOVA_GET(device.GetTextureDesc(placeholder)).extent.width == 1);
        NOVA_CHECK(bounds.Intersects(obstacle));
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
        NOVA_CHECK(real != placeholder && bridge.VisualView() && !bridge.Finish(first) && !bridge.NeedsUpload());
        NOVA_CHECK(NOVA_GET(device.GetTextureDesc(real)).extent.width == 2);
        NOVA_CHECK(collision().Intersects(obstacle) && collision().position.x == bounds.position.x &&
                   collision().position.y == bounds.position.y);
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

    // Multi-texture TextureHydrator: global upload/VRAM budgets, single-owner Texture+TextureView,
    // direct zero-copy NAT1/NAT2 upload, and non-swallowed destroy-error retirement draining.
    {
        AssetManager multiAssets(a, {9, 16, 17});
        rhi::DeviceDesc md{};
        md.uploadRingBytes = 1024;
        auto mdev1 = NOVA_GET(rhi::NullDevice::Create(a, md));
        auto mdev2 = NOVA_GET(rhi::NullDevice::Create(a, md));
        {
            TextureHydrator hyd(a, multiAssets);
            NOVA_CHECK(hyd.Rebuild(*mdev1));
            // Global budget: 80 B/frame, 180 B total VRAM (4 B shared placeholder + multiple textures).
            hyd.SetBudget({80u, 180u});
            hyd.BeginFrame();

            const AssetKey kTexA{701, AssetType::Texture};
            const AssetKey kAtlasNat1{702, AssetType::Texture};
            const AssetKey kAtlasNat2{703, AssetType::Texture};
            auto nat1 = MakeNat1Sample(a, 10, 0x30); // 4x4 = 64 B pixels
            auto nat2 = MakeNat2Sample(a, 0x50, 0x90); // page0: 64 B, page1: 48 B

            auto reqA = NOVA_GET(hyd.RequestTexture(kTexA, Spec(1, Bytes(kPixels))));
            auto reqN1 = NOVA_GET(hyd.RequestTexture(kAtlasNat1, Spec(1, nat1.AsSpan())));
            auto reqN2P0 = NOVA_GET(hyd.RequestTexture(kAtlasNat2, Spec(1, nat2.AsSpan()), 0u));
            auto reqN2P1 = NOVA_GET(hyd.RequestTexture(kAtlasNat2, Spec(1, nat2.AsSpan()), 1u));
            NOVA_CHECK(reqA.visual == reqN1.visual && reqA.visualView == reqN1.visualView &&
                       reqN2P1.visual == reqA.visual && reqN2P1.visualView == reqA.visualView); // 1 shared placeholder!

            Publish(multiAssets, reqA.request.subscription.ticket, Bytes(kPixels));
            Publish(multiAssets, reqN1.request.subscription.ticket, nat1.AsSpan());
            Publish(multiAssets, reqN2P0.request.subscription.ticket, nat2.AsSpan());
            mdev1->CompleteAllSubmissions();

            // Upload TexA (16 B) + NAT1 (64 B) = 80 B exact frame budget!
            auto upA = NOVA_GET(hyd.Upload(kTexA));
            auto upN1 = NOVA_GET(hyd.Upload(kAtlasNat1));
            NOVA_CHECK(hyd.Stats().frameUploadedBytes == 80u);
            // 3rd texture in same frame hits global frame upload budget -> deferred!
            NOVA_CHECK(hyd.Upload(kAtlasNat2, 0u).Code() == ErrorCode::OutOfCapacity);
            mdev1->CompleteAllSubmissions();
            NOVA_CHECK(hyd.Finish(upA) && hyd.Finish(upN1));
            NOVA_CHECK(!hyd.Visual(kTexA).isPlaceholder && hyd.Visual(kTexA).width == 2 && hyd.Visual(kTexA).view);
            NOVA_CHECK(!hyd.Visual(kAtlasNat1).isPlaceholder && hyd.Visual(kAtlasNat1).width == 4 &&
                       hyd.Visual(kAtlasNat1).height == 4 && hyd.Visual(kAtlasNat1).view);

            // Next frame: upload NAT2 page 0 (64 B) succeeds (4 + 16 + 64 + 64 = 148 B <= 180 B),
            // then page 1 (48 B) exceeds global VRAM cap (148 + 48 = 196 > 180)!
            hyd.BeginFrame();
            auto upN2P0 = NOVA_GET(hyd.Upload(kAtlasNat2, 0u));
            NOVA_CHECK(hyd.Upload(kAtlasNat2, 1u).Code() == ErrorCode::OutOfCapacity);
            mdev1->CompleteAllSubmissions();
            NOVA_CHECK(hyd.Finish(upN2P0));
            hyd.SetBudget({256u, 256u});
            auto upN2P1 = NOVA_GET(hyd.Upload(kAtlasNat2, 1u));
            mdev1->CompleteAllSubmissions();
            NOVA_CHECK(hyd.Finish(upN2P1));
            NOVA_CHECK(hyd.Visual(kAtlasNat2, 1u).width == 4 && hyd.Visual(kAtlasNat2, 1u).height == 3);
            NOVA_CHECK(hyd.DestroyErrorCount() == 0 && hyd.PendingRetiredCount() == 0);

            // Negative test for Hydration::Drop() swallowed-error fix:
            // Attach a rogue external TextureView to kTexA, replace kTexA -> TextureHydrator MUST NOT
            // swallow the error or drop/leak the handle; DrainRetired() finishes cleanup once view is gone.
            rhi::TextureViewDesc rogueDesc{};
            auto rogueView = NOVA_GET(mdev1->CreateTextureView(hyd.Visual(kTexA).texture, rogueDesc));
            auto reqAv2 = NOVA_GET(hyd.RequestTexture(kTexA, Spec(2, Bytes(kPixels))));
            Publish(multiAssets, reqAv2.request.subscription.ticket, Bytes(kPixels));
            auto upAv2 = NOVA_GET(hyd.Upload(kTexA));
            mdev1->CompleteAllSubmissions();
            NOVA_CHECK(hyd.Finish(upAv2));
            NOVA_CHECK(hyd.PendingRetiredCount() == 1u && hyd.DestroyErrorCount() >= 1u &&
                       hyd.LastDestroyError() == ErrorCode::InvalidState);
            NOVA_CHECK(hyd.DrainRetired().Code() == ErrorCode::InvalidState);
            // A live view still owns 16 B even though A v2 has become visible.
            NOVA_CHECK(hyd.Stats().currentGpuBytes == 212u);
            NOVA_CHECK(hyd.Rebuild(*mdev2).Code() == ErrorCode::InvalidState);
            NOVA_CHECK(hyd.Visual(kTexA).version == 2u);
            auto reqAv3 = NOVA_GET(hyd.RequestTexture(kTexA, Spec(3, Bytes(kPixels))));
            Publish(multiAssets, reqAv3.request.subscription.ticket, Bytes(kPixels));
            hyd.SetBudget({256u, 212u});
            NOVA_CHECK(hyd.Upload(kTexA).Code() == ErrorCode::OutOfCapacity &&
                       hyd.Stats().budgetShortfallBytes == 16u);
            NOVA_CHECK(mdev1->DestroyTextureView(rogueView));
            NOVA_CHECK(hyd.DrainRetired().IsOk() && hyd.PendingRetiredCount() == 0u);
            NOVA_CHECK(hyd.Stats().currentGpuBytes == 196u);
            auto upAv3 = NOVA_GET(hyd.Upload(kTexA));
            // Superseding an in-flight copy does not return its budget before its fence.
            auto reqAv4 = NOVA_GET(hyd.RequestTexture(kTexA, Spec(4, Bytes(kPixels))));
            Publish(multiAssets, reqAv4.request.subscription.ticket, Bytes(kPixels));
            hyd.BeginFrame();
            NOVA_CHECK(hyd.Finish(upAv3).Code() == ErrorCode::StaleLease);
            NOVA_CHECK(hyd.Stats().currentGpuBytes == 212u && hyd.Stats().pendingGpuBytes == 0u);
            NOVA_CHECK(hyd.Upload(kTexA).Code() == ErrorCode::OutOfCapacity);
            mdev1->CompleteAllSubmissions();
            auto upAv4 = NOVA_GET(hyd.Upload(kTexA));
            mdev1->CompleteAllSubmissions();
            NOVA_CHECK(hyd.Finish(upAv4) && hyd.Visual(kTexA).version == 4u);
            NOVA_CHECK(hyd.Stats().currentGpuBytes == 196u);

            // Multi-texture device loss Rebuild(*mdev2) restores all slots cleanly.
            NOVA_CHECK(hyd.Rebuild(*mdev2));
            mdev1->CompleteAllSubmissions();
            NOVA_CHECK(!mdev1->LiveTextureCount() && !mdev1->PendingDeferredCount());
            mdev2->CompleteAllSubmissions();
            hyd.BeginFrame();
            auto rA = NOVA_GET(hyd.Upload(kTexA));
            auto rN1 = NOVA_GET(hyd.Upload(kAtlasNat1));
            mdev2->CompleteAllSubmissions();
            NOVA_CHECK(hyd.Finish(rA) && hyd.Finish(rN1));
            NOVA_CHECK(hyd.Visual(kTexA).deviceEpoch == mdev2->GetEpoch());
            NOVA_CHECK(hyd.Visual(kAtlasNat1).deviceEpoch == mdev2->GetEpoch());
        }
        mdev1->CompleteAllSubmissions();
        mdev2->CompleteAllSubmissions();
        NOVA_CHECK(!mdev1->LiveTextureCount() && !mdev1->LiveBufferCount() && !mdev1->PendingDeferredCount());
        NOVA_CHECK(!mdev2->LiveTextureCount() && !mdev2->LiveBufferCount() && !mdev2->PendingDeferredCount());
    }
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
    auto savedKey = NOVA_GET(manifest.SaveKey(a, "progress"));
    NOVA_CHECK(savedKey.View() == "game.a/progress" && !manifest.SaveKey(a, "../progress"));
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

// Test-local transactional mount coordinator built strictly on Manifest + AssetManager + TextureHydrator
// (zero dependency on nova_scene; BundleRuntime/Mount were stripped from nova_asset core).
struct TestMount {
    TestMount(AllocatorContext allocator, Domain domain, Manifest&& m)
        : manifest(std::move(m)), assets(allocator, domain), visual(allocator, assets), bindings(allocator) {}
    const ReadLease* Binding(AssetGUID guid) const {
        const auto* entry = manifest.Find(guid);
        if (!entry) {
            return nullptr;
        }
        const auto* lease = bindings.TryGet(size_t(entry - manifest.Entries().Data()));
        return lease && *lease ? lease : nullptr;
    }
    Manifest manifest;
    AssetManager assets;
    TextureHydrator visual;
    Array<ReadLease> bindings;
};

struct TestBundleCoordinator {
    struct Binder {
        void* context = nullptr;
        Result<ReadLease> (*bind)(void*, TestMount&, const BundleEntry&) = nullptr;
        Result<void> (*finalize)(void*, TestMount&) = nullptr;
    };
    TestBundleCoordinator(AllocatorContext a, uint64_t s) : allocator(a), session(s) {}
    TestMount* Active() const {
        return active.Get();
    }
    Result<void> Prepare(StringView json, bool layoutAvailable = false) {
        if (!session || candidate) {
            return Error{ErrorCode::InvalidState, "TestBundle", "prepare state"};
        }
        auto parsed = Manifest::Parse(allocator, json, layoutAvailable);
        if (!parsed) {
            return parsed.GetError();
        }
        static std::atomic<uint64_t> epoch{0};
        const uint64_t next = epoch.fetch_add(1) + 1;
        Domain domain{session, next, next};
        auto m = MakeUnique<TestMount>(allocator, allocator, domain, std::move(parsed.Value()));
        if (!m || !m->assets.IsValid()) {
            return Error{ErrorCode::OutOfMemory, "TestBundle", "mount"};
        }
        const size_t count = m->manifest.Entries().Size();
        if (!m->bindings.Reserve(count)) {
            return Error{ErrorCode::OutOfMemory, "TestBundle", "bindings"};
        }
        for (size_t i = 0; i < count; ++i) {
            if (!m->bindings.TryEmplaceBack()) {
                return Error{ErrorCode::OutOfCapacity, "TestBundle", "bindings"};
            }
        }
        candidate = std::move(m);
        return {};
    }
    Result<void> Bind(Binder binder) {
        if (!candidate || bound || !binder.bind) {
            return Error{ErrorCode::InvalidState, "TestBundle", "bind state"};
        }
        auto& m = *candidate;
        const auto order = m.manifest.Closure();
        for (size_t n = 0; n < order.Size(); ++n) {
            const uint32_t idx = order[n];
            const auto& entry = m.manifest.Entries()[idx];
            auto lease = binder.bind(binder.context, m, entry);
            if (!lease || lease.Value().Ticket().key != entry.key || !m.assets.IsCurrent(lease.Value().Ticket())) {
                Rollback();
                return lease ? Error{ErrorCode::IncompatibleContent, "TestBundle", "unbound", uint32_t(n)}
                             : lease.GetError();
            }
            if (entry.width) {
                const auto b = lease.Value().Bytes();
                if (b.Size() < 8 || b[4] + 256u * b[5] != entry.width || b[6] + 256u * b[7] != entry.height) {
                    Rollback();
                    return Error{ErrorCode::IncompatibleContent, "TestBundle", "dimensions", uint32_t(n)};
                }
            }
            m.bindings.Data()[idx] = std::move(lease.Value());
        }
        auto fin = binder.finalize ? binder.finalize(binder.context, m) : Result<void>{};
        if (!fin) {
            Rollback();
            return fin;
        }
        bound = true;
        return {};
    }
    Result<void> AtomicCommit() {
        if (!bound || !candidate) {
            return Error{ErrorCode::InvalidState, "TestBundle", "commit"};
        }
        auto order = candidate->manifest.Closure();
        for (size_t i = 0; i < order.Size(); ++i) {
            if (!candidate->assets.IsCurrent(candidate->bindings.Data()[order[i]].Ticket())) {
                Rollback();
                return Error{ErrorCode::StaleLease, "TestBundle", "changed"};
            }
        }
        auto retired = std::move(active);
        active = std::move(candidate);
        bound = false;
        return {};
    }
    void Rollback() {
        candidate.Reset();
        bound = false;
    }
    Result<void> Complete(LoadTicket t, Span<const uint8_t> bytes) {
        if (!active || active->assets.Identity() != t.domain) {
            return Error{ErrorCode::StaleLease, "TestBundle", "retired"};
        }
        return active->assets.Complete(t, bytes);
    }
    AllocatorContext allocator;
    uint64_t session = 0;
    Unique<TestMount> active;
    Unique<TestMount> candidate;
    bool bound = false;
};

struct Fixture {
    rhi::NullDevice& device;
    unsigned count = 0;
    bool failFinal = false;
    bool wrongLease = false;
    template <class T> static Result<ReadLease> Load(TestMount& m, const BundleEntry& entry, Span<const uint8_t> bytes) {
        auto req = NOVA_GET(m.assets.Load<T>(entry.key, Spec(1, bytes)));
        Publish(m.assets, req.subscription.ticket, bytes);
        return m.assets.Acquire(req.handle);
    }
    static Result<ReadLease> Bind(void* ctx, TestMount& m, const BundleEntry& entry) {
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
            return Load<Scene>(m, entry, Bytes(scene));
        }
        if (entry.key.type == AssetType::Texture) {
            NOVA_CHECK(m.visual.Rebuild(f.device));
            auto pending = NOVA_GET(m.visual.RequestTexture(entry.key, Spec(1, Bytes(kPixels))));
            Publish(m.assets, pending.request.subscription.ticket, Bytes(kPixels));
            return m.assets.Acquire(pending.request.handle);
        }
        return Load<Blob>(m, entry, m.manifest.GameId() == "game.a" ? Bytes(kA) : Bytes(kB));
    }
    static Result<void> Finalize(void* ctx, TestMount& m) {
        auto& f = *static_cast<Fixture*>(ctx);
        if (f.failFinal) {
            f.device.SimulateNextSubmitFailure();
        }
        auto t = m.visual.Upload({3, AssetType::Texture});
        if (!t) {
            return t.GetError();
        }
        f.device.CompleteAllSubmissions();
        return m.visual.Finish(t.Value());
    }
    TestBundleCoordinator::Binder Hooks() {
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
        TestBundleCoordinator runtime(a, 123);
        auto b = Substitute(a, "game.a", "game.b");
        NOVA_CHECK(!runtime.AtomicCommit() && !runtime.Active());
        NOVA_CHECK(runtime.Prepare(kJson) && runtime.Bind(f.Hooks()) && !runtime.Active());
        NOVA_CHECK(runtime.AtomicCommit() && f.count == 5);
        auto* old = runtime.Active();
        auto savedA = NOVA_GET(old->manifest.SaveKey(a, "progress"));
        NOVA_CHECK(savedA.View() == "game.a/progress" && !old->manifest.SaveKey(a, "../progress"));
        auto late = NOVA_GET(old->assets.Load<Blob>({6, AssetType::Blob}, Data()));
        auto samePath = old->Binding(4)->Ticket();
        NOVA_CHECK(runtime.Prepare(b.View()) && runtime.Bind(f.Hooks()) && runtime.Active() == old);
        NOVA_CHECK(runtime.AtomicCommit());
        auto* current = runtime.Active();
        auto savedB = NOVA_GET(current->manifest.SaveKey(a, "progress"));
        NOVA_CHECK(savedA.View() != savedB.View() && savedB.View() == "game.b/progress");
        NOVA_CHECK(!runtime.Complete(late.subscription.ticket, Bytes(kA)) && !current->assets.Acquire(late.handle));
        NOVA_CHECK(current->Binding(4)->Ticket().domain != samePath.domain && current->Binding(4)->Bytes()[4] == 18);
        NOVA_CHECK(runtime.Prepare(kJson) && runtime.Bind(f.Hooks()) && runtime.AtomicCommit());
        current = runtime.Active();
        NOVA_CHECK(current->Binding(4)->Bytes()[4] == 17);
        NOVA_CHECK(NOVA_GET(current->manifest.SaveKey(a, "progress")).View() == savedA.View());
        NOVA_CHECK(!runtime.Complete(late.subscription.ticket, Bytes(kA)));
        Pass("BUNDLE-02");
        const auto visual = current->visual.Visual({3, AssetType::Texture}).texture;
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
        NOVA_CHECK(current->Binding(3)->Ticket() == texture &&
                   current->visual.Visual({3, AssetType::Texture}).texture == visual);
        f.failFinal = false;
        NOVA_CHECK(runtime.Prepare(b.View()) && runtime.Bind(f.Hooks()) && runtime.AtomicCommit());
        NOVA_CHECK(runtime.Active()->manifest.GameId() == "game.b" && runtime.Active()->Binding(4)->Bytes()[4] == 18);
        // Complete round-trip B -> A after retry recovery.
        NOVA_CHECK(runtime.Prepare(kJson) && runtime.Bind(f.Hooks()) && runtime.AtomicCommit());
        NOVA_CHECK(runtime.Active()->manifest.GameId() == "game.a" && runtime.Active()->Binding(4)->Bytes()[4] == 17);
    }
    device.CompleteAllSubmissions();
    NOVA_CHECK(!device.LiveTextureCount() && !device.LiveBufferCount() && !device.PendingDeferredCount());
    Pass("BUNDLE-03");
}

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
    static Result<ReadLease> Bind(void* context, TestMount& mount, const BundleEntry& entry) {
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
    fault.failAfter = 1; // Table exists but the independent retired-byte counter cannot be created.
    {
        AssetManager incomplete(MakeAllocatorContext(fault), kDomain);
        NOVA_CHECK(!incomplete.IsValid());
        NOVA_CHECK(incomplete.Load<Blob>(kBlob, Data()).Code() == ErrorCode::OutOfMemory);
    }
    fault.failAfter = UINT32_MAX;
    AssetManager assets(MakeAllocatorContext(fault), kDomain);
    const auto first = Loaded(assets, 1);
    for (uint32_t i = 2; i <= 64; ++i) {
        NOVA_CHECK(Loaded(assets, i).index == i - 1);
    }
    // No allocation for an existing slot. Roll back page allocation failure
    // without publishing slot 64, then retry the very same key.
    fault.failAfter = 0;
    NOVA_CHECK(assets.Load<Blob>({65, AssetType::Blob}, Data()).Code() == ErrorCode::OutOfMemory);
    NOVA_CHECK(!assets.Acquire(AssetHandle<Blob>{64, first.generation}));
    NOVA_CHECK(NOVA_GET(assets.Load<Blob>({1, AssetType::Blob}, Data())).handle == first);
    // Also test OOM during PinTextureSlot without corrupting slot state.
    fault.failAfter = UINT32_MAX;
    auto texReq = NOVA_GET(assets.Load<Texture>({65, AssetType::Texture}, Spec(1, Bytes(kPixels))));
    fault.failAfter = 0;
    NOVA_CHECK(assets.PinTextureSlot(texReq.handle).Code() == ErrorCode::OutOfMemory);
    fault.failAfter = UINT32_MAX;
    NOVA_CHECK(assets.PinTextureSlot(texReq.handle).IsOk());
    Publish(assets, texReq.subscription.ticket, Bytes(kPixels));
    {
        auto dev = NOVA_GET(rhi::NullDevice::Create(a, {}));
        TextureHydrator hyd(MakeAllocatorContext(fault), assets);
        hyd.SetBudget({16u, 3u});
        NOVA_CHECK(hyd.Rebuild(*dev).Code() == ErrorCode::OutOfCapacity && !dev->LiveTextureCount());
        hyd.SetBudget({16u, 20u});
        NOVA_CHECK(hyd.Rebuild(*dev));
        dev->CompleteAllSubmissions();
        const AssetKey key{65, AssetType::Texture};
        const AssetKey wrongType{65, AssetType::Blob};
        NOVA_CHECK(hyd.RequestTexture(key, Spec(1, Bytes(kPixels))));
        NOVA_CHECK(!hyd.NeedsUpload(wrongType) && !hyd.Visual(wrongType).IsValid());
        NOVA_CHECK(hyd.Cancel(wrongType).Code() == ErrorCode::IncompatibleContent);
        NOVA_CHECK(hyd.Upload(wrongType).Code() == ErrorCode::IncompatibleContent);
        fault.failAfter = 0;
        NOVA_CHECK(hyd.Upload(key).Code() == ErrorCode::OutOfMemory && hyd.NeedsUpload(key));
        NOVA_CHECK(hyd.Visual(key).isPlaceholder && dev->LiveTextureCount() == 1u &&
                   hyd.Stats().frameUploadedBytes == 0u && hyd.Stats().currentGpuBytes == 4u);
        fault.failAfter = UINT32_MAX;
        auto upload = NOVA_GET(hyd.Upload(key));
        dev->CompleteAllSubmissions();
        NOVA_CHECK(hyd.Finish(upload));
        auto extra = NOVA_GET(dev->CreateTextureView(hyd.Visual(key).texture, {}));
        fault.failAfter = 0;
        NOVA_CHECK(hyd.Cancel(key) && hyd.PendingRetiredCount() == 1u && hyd.Stats().currentGpuBytes == 20u);
        NOVA_CHECK(dev->DestroyTextureView(extra) && hyd.DrainRetired());
        NOVA_CHECK(!hyd.PendingRetiredCount() && hyd.Stats().currentGpuBytes == 4u);
        fault.failAfter = UINT32_MAX;
    }
    NOVA_CHECK(texReq.handle.index == 64 && assets.Reclaim(UINT64_MAX) == 64 * sizeof(kA) + sizeof(kPixels));
    NOVA_CHECK(!assets.Acquire(first) && !assets.Acquire(texReq.handle));
    for (uint32_t i = 1; i <= 65; ++i) {
        auto handle = Loaded(assets, i);
        NOVA_CHECK(handle.index < 65 && handle.generation != texReq.handle.generation);
    }
    NOVA_CHECK(!assets.Acquire(first) && !assets.Acquire(texReq.handle));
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
    std::atomic<bool> pauseFree{false};
    std::atomic<unsigned> denyStagingFrees{0};
    std::atomic<bool> timeout{false};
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
        if (bytes == 4097u && denyStagingFrees.load() != 0u) {
            --denyStagingFrees;
            return false;
        }
#if !defined(__EMSCRIPTEN__)
        if (pauseFree.exchange(false)) {
            gateHit.store(true);
            // Bound the wait even if a regression holds the registry lock during release.
            for (unsigned i = 0; !gateRelease.load(); ++i) {
                if (i == 4000000u) {
                    timeout.store(true);
                    break;
                }
                std::this_thread::yield();
            }
        }
#endif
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
#if !defined(__EMSCRIPTEN__)
void PendingReleaseRace(AllocatorContext a, bool supersede) {
    BudgetAllocator alloc(a);
    Limits limits{};
    limits.pendingBytes = 4096;
    uint8_t data[4096] = {'N', 'B', 'L', '1', 17};
    {
        AssetManager mgr(MakeAllocatorContext(alloc), kDomain, {}, limits);
        const AssetKey other{43, AssetType::Blob};
        const auto spec = Spec(1, Bytes(data));
        auto first = NOVA_GET(mgr.Load<Blob>(kBlob, spec));
        auto second = NOVA_GET(mgr.Load<Blob>(other, spec));
        const auto baseline = alloc.activeBytes.load();
        NOVA_CHECK(mgr.Complete(first.subscription.ticket, Bytes(data)));
        const auto before = alloc.allocCalls.load();
        alloc.pauseFree.store(true);
        std::atomic<bool> done{false};
        bool changed = false;
        Request<Blob> replacement;
        std::thread worker([&]() {
            if (supersede) {
                auto newer = mgr.Load<Blob>(kBlob, Data(2));
                changed = newer && newer.Value().started;
                if (changed) {
                    replacement = newer.Value();
                }
            } else {
                changed = mgr.Cancel(first.subscription).IsOk();
            }
            done.store(true);
        });
        while (!alloc.gateHit.load() && !done.load()) {
            std::this_thread::yield();
        }
        const auto pending = mgr.InspectMemory().pendingStagingBytes;
        const auto rejected = mgr.Complete(second.subscription.ticket, Bytes(data));
        const auto after = alloc.allocCalls.load();
        alloc.gateRelease.store(true);
        worker.join();
        NOVA_CHECK(alloc.gateHit.load() && !alloc.timeout.load() && changed);
        NOVA_CHECK(pending == sizeof(data) && rejected.Code() == ErrorCode::OutOfCapacity && before == after);
        NOVA_CHECK(mgr.PendingBytes() == 0 && alloc.activeBytes.load() == baseline);
        NOVA_CHECK(mgr.Publish(first.subscription.ticket).Code() == ErrorCode::StaleLease);
        auto retry = NOVA_GET(mgr.Load<Blob>(other, spec));
        Publish(mgr, retry.subscription.ticket, Bytes(data));
        NOVA_CHECK(NOVA_GET(mgr.Acquire(retry.handle)).Bytes().Size() == sizeof(data));
        if (supersede) {
            Publish(mgr, replacement.subscription.ticket, Bytes(kA));
            NOVA_CHECK(NOVA_GET(mgr.Acquire(replacement.handle)).Ticket().version == 2);
        }
    }
    NOVA_CHECK(alloc.activeBytes.load() == 0);
    printf("ASSET_PENDING_RELEASE supersede=%u rejected=1 retry=1 leaks=0\n", unsigned(supersede));
}
#endif
void PendingReturnDenied(AllocatorContext a) {
    BudgetAllocator alloc(a);
    Limits limits{};
    limits.pendingBytes = 8192;
    uint8_t data[4096] = {'N', 'B', 'L', '1', 17};
    const auto spec = Spec(1, Bytes(data));
    {
        AssetManager mgr(MakeAllocatorContext(alloc), kDomain, {}, limits);
        const AssetKey other{43, AssetType::Blob};
        auto first = NOVA_GET(mgr.Load<Blob>(kBlob, spec));
        auto second = NOVA_GET(mgr.Load<Blob>(other, spec));
        const auto baseline = alloc.activeBytes.load();
        const auto calls = alloc.allocCalls.load();
        NOVA_CHECK(mgr.Complete(first.subscription.ticket, Bytes(data)));
        NOVA_CHECK(mgr.Complete(second.subscription.ticket, Bytes(data)));
        const auto held = alloc.activeBytes.load();
        const auto before = alloc.allocCalls.load();
        NOVA_CHECK(before == calls + 4u);
        alloc.denyStagingFrees.store(3u);
        NOVA_CHECK(mgr.Cancel(first.subscription));
        auto newer = NOVA_GET(mgr.Load<Blob>(other, Data(2)));
        NOVA_CHECK(mgr.PendingBytes() == sizeof(data) * 2u);
        NOVA_CHECK(mgr.InspectMemory().pendingStagingBytes == sizeof(data) * 2u);
        NOVA_CHECK(mgr.Cancel(first.subscription).Code() == ErrorCode::StaleLease);
        NOVA_CHECK(mgr.Publish(second.subscription.ticket).Code() == ErrorCode::StaleLease);
        NOVA_CHECK(mgr.Complete(newer.subscription.ticket, Bytes(kA)).Code() == ErrorCode::OutOfCapacity);
        NOVA_CHECK(alloc.activeBytes.load() == held && alloc.allocCalls.load() == before);
        NOVA_CHECK(mgr.RetryPendingReleases().Code() == ErrorCode::InvalidState);
        NOVA_CHECK(mgr.PendingBytes() == sizeof(data) && alloc.activeBytes.load() < held);
        NOVA_CHECK(mgr.RetryPendingReleases() && mgr.RetryPendingReleases());
        NOVA_CHECK(mgr.PendingBytes() == 0u && alloc.activeBytes.load() == baseline);
        NOVA_CHECK(alloc.allocCalls.load() == before);
        auto retry = NOVA_GET(mgr.Load<Blob>(other, Data(2)));
        Publish(mgr, retry.subscription.ticket, Bytes(kA));
        NOVA_CHECK(NOVA_GET(mgr.Acquire(retry.handle)).Ticket().version == 2u);

        auto last = NOVA_GET(mgr.Load<Blob>(kBlob, spec));
        NOVA_CHECK(mgr.Complete(last.subscription.ticket, Bytes(data)));
        alloc.denyStagingFrees.store(1u);
        NOVA_CHECK(mgr.Cancel(last.subscription));
        NOVA_CHECK(mgr.PendingBytes() == sizeof(data));
        // The allocator has recovered. Teardown must drain the remaining node.
    }
    NOVA_CHECK(alloc.activeBytes.load() == 0u);
    printf("ASSET_PENDING_DENIED retained=8192 partial=4096 retry=1 teardown=1 leaks=0\n");
}

void BudgetReservation(AllocatorContext a) {
    PendingReturnDenied(a);
#if !defined(__EMSCRIPTEN__)
    PendingReleaseRace(a, false);
    PendingReleaseRace(a, true);
#endif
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

        bool interleaveOk = true;
#if !defined(__EMSCRIPTEN__)
        {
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
            constexpr uint8_t kEight[] = {'N', 'B', 'L', '1', 1, 2, 3, 4};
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
                interleaveOk = interleaveOk &&
                               (mgr.Complete(v2.Value().subscription.ticket, Bytes(kEight)).Code() ==
                                ErrorCode::OutOfCapacity);
                interleaveOk = interleaveOk && (alloc.allocCalls.load(std::memory_order_acquire) == callsBeforeOoc);
                alloc.gateRelease.store(true, std::memory_order_release);
                worker.join();
                interleaveOk = interleaveOk && (workerRes.Code() == ErrorCode::StaleLease);
                interleaveOk = interleaveOk && (mgr.PendingBytes() == 0);
                auto v2Retry = mgr.Load<Blob>(kSup, Spec(2, Bytes(kEight)));
                interleaveOk = interleaveOk && bool(v2Retry) &&
                               bool(mgr.Complete(v2Retry.Value().subscription.ticket, Bytes(kEight))) &&
                               (mgr.PendingBytes() == sizeof(kEight)) &&
                               bool(mgr.Publish(v2Retry.Value().subscription.ticket)) && (mgr.PendingBytes() == 0);
            }
        }
        {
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
        auto staged = NOVA_GET(mgr.Load<Blob>({399, AssetType::Blob}, Data()));
        NOVA_CHECK(mgr.Complete(staged.subscription.ticket, Bytes(kA)) && mgr.PendingBytes() == sizeof(kA));
    }
    NOVA_CHECK(alloc.activeBytes.load(std::memory_order_acquire) == 0);
}
void Capacity(AllocatorContext a) {
    static_assert(sizeof(Manifest) < 2048);
    static_assert(sizeof(AssetManager) < 2048);
    TestBundleCoordinator runtime(a, 777);
    LoadTicket previous{};
    for (uint32_t count : {64u, 65u, 1108u, AssetManager::kCapacity}) {
        auto json = LargeManifest(a, count);
        Chain state;
        NOVA_CHECK(runtime.Prepare(json.View()));
        NOVA_CHECK(runtime.Bind({&state, Chain::Bind}) && state.visited == count && runtime.AtomicCommit());
        auto& mount = *runtime.Active();
        NOVA_CHECK(mount.manifest.Entries().Size() == count && mount.manifest.Closure().Size() == count);
        NOVA_CHECK(mount.Binding(2)->Ticket().index == count - 1 && mount.Binding(count));
        if (count > 64) {
            NOVA_CHECK(runtime.Complete(previous, Bytes(kA)).Code() == ErrorCode::StaleLease);
        }
        previous = mount.Binding(3)->Ticket();
        NOVA_CHECK(mount.assets.IsCurrent(previous) && mount.assets.Reclaim(UINT64_MAX) == 0);
        if (count == AssetManager::kCapacity) {
            NOVA_CHECK(mount.assets.Load<Blob>({count + 1, AssetType::Blob}, Data()).Code() ==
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
    NOVA_CHECK(!runtime.AtomicCommit() && active == runtime.Active() && active->assets.IsCurrent(previous));
    NOVA_CHECK(active->Binding(3)->Bytes()[4] == 17);
    Chain retry;
    NOVA_CHECK(runtime.Prepare(LargeManifest(a, 65).View()) && runtime.Bind({&retry, Chain::Bind}) &&
               runtime.AtomicCommit() && retry.visited == 65);
    NOVA_CHECK(runtime.Complete(previous, Bytes(kA)).Code() == ErrorCode::StaleLease);
}
void ResidencyTiers(AllocatorContext a) {
    // 1) Tier priority eviction order (Evictable -> HighPriority -> Pinned never evicted)
    //    plus handle/key overloads and validation errors.
    {
        BudgetAllocator alloc(a);
        Limits limits{};
        limits.totalBudgetBytes = 256;
        limits.maxPinnedBytes = 128;
        AssetManager mgr(MakeAllocatorContext(alloc), {9, 30, 31}, {}, limits);

        const auto hudRml = TextBytes("<rml><body>HUD</body></rml>");    // 27 B
        const auto hudCss = TextBytes("body { width: 100%; }");          // 21 B
        const auto fontBytes = []() {
            static constexpr uint8_t kFont[16] = {0x00, 0x01, 0x00, 0x00, 0, 1, 0, 0, 0, 0, 0, 0, 1, 2, 3, 4};
            return Span<const uint8_t>{kFont, sizeof(kFont)};
        }(); // 16 B

        const AssetKey kHud{9001, AssetType::UIDocument};
        const AssetKey kCss{9002, AssetType::UIStyle};
        const AssetKey kFont{9003, AssetType::Blob};
        const AssetKey kHubTex{9004, AssetType::Texture};
        const AssetKey kLvlTex1{9005, AssetType::Texture};
        const AssetKey kLvlTex2{9006, AssetType::Texture};

        auto rHud = NOVA_GET(mgr.Load<UIDocument>(kHud, Spec(1, hudRml)));
        Publish(mgr, rHud.subscription.ticket, hudRml);
        auto rCss = NOVA_GET(mgr.Load<UIStyle>(kCss, Spec(1, hudCss)));
        Publish(mgr, rCss.subscription.ticket, hudCss);
        auto rFont = NOVA_GET(mgr.Load<Blob>(kFont, Spec(1, fontBytes)));
        Publish(mgr, rFont.subscription.ticket, fontBytes);
        auto rHub = NOVA_GET(mgr.Load<Texture>(kHubTex, Spec(1, Bytes(kPixels))));
        Publish(mgr, rHub.subscription.ticket, Bytes(kPixels));
        auto rLvl1 = NOVA_GET(mgr.Load<Texture>(kLvlTex1, Spec(1, Bytes(kPixels))));
        Publish(mgr, rLvl1.subscription.ticket, Bytes(kPixels));
        auto rLvl2 = NOVA_GET(mgr.Load<Texture>(kLvlTex2, Spec(1, Bytes(kPixels))));
        Publish(mgr, rLvl2.subscription.ticket, Bytes(kPixels));

        // Default tier is Evictable; invalid enum/handle/type rejected fail-closed.
        NOVA_CHECK(NOVA_GET(mgr.GetAssetResidencyTier(rHud.handle)) == AssetResidencyTier::Evictable);
        NOVA_CHECK(NOVA_GET(mgr.GetAssetResidencyTier(kHud)) == AssetResidencyTier::Evictable);
        NOVA_CHECK(mgr.SetAssetResidencyTier(rHud.handle, static_cast<AssetResidencyTier>(9)).Code() ==
                   ErrorCode::InvalidArgument);
        NOVA_CHECK(mgr.SetAssetResidencyTier(AssetHandle<UIDocument>{999, 1}, AssetResidencyTier::Pinned).Code() ==
                   ErrorCode::InvalidHandle);
        NOVA_CHECK(mgr.SetAssetResidencyTier(AssetKey{9001, AssetType::Blob}, AssetResidencyTier::Pinned).Code() ==
                   ErrorCode::IncompatibleContent);

        // Pin core HUD + CSS + font (27 + 21 + 16 = 64 B <= 128 B maxPinnedBytes).
        NOVA_CHECK(mgr.SetAssetResidencyTier(rHud.handle, AssetResidencyTier::Pinned));
        NOVA_CHECK(mgr.SetAssetResidencyTier(kCss, AssetResidencyTier::Pinned));
        NOVA_CHECK(mgr.SetAssetResidencyTier(rFont.handle, AssetResidencyTier::Pinned));
        // Idempotent re-pin must not double charge.
        NOVA_CHECK(mgr.SetAssetResidencyTier(rHud.handle, AssetResidencyTier::Pinned));
        NOVA_CHECK(mgr.SetAssetResidencyTier(rHub.handle, AssetResidencyTier::HighPriority));
        NOVA_CHECK(NOVA_GET(mgr.GetAssetResidencyTier(rHud.handle)) == AssetResidencyTier::Pinned);
        NOVA_CHECK(NOVA_GET(mgr.GetAssetResidencyTier(kHubTex)) == AssetResidencyTier::HighPriority);

        // Moderate level-load spike: Reclaim(24) evicts ONLY oldest Evictable (rLvl1), keeping HighPriority & Pinned.
        NOVA_CHECK(mgr.Reclaim(sizeof(kPixels)) == sizeof(kPixels));
        NOVA_CHECK(!mgr.Acquire(rLvl1.handle));
        NOVA_CHECK(mgr.Acquire(rLvl2.handle) && mgr.Acquire(rHub.handle) && mgr.Acquire(rHud.handle) &&
                   mgr.Acquire(rCss.handle) && mgr.Acquire(rFont.handle));

        // Stronger pressure: Reclaim(48) evicts remaining Evictable (rLvl2) FIRST, then HighPriority (rHub).
        NOVA_CHECK(mgr.Reclaim(sizeof(kPixels) * 2u) == sizeof(kPixels) * 2u);
        NOVA_CHECK(!mgr.Acquire(rLvl2.handle) && !mgr.Acquire(rHub.handle));
        // Pinned assets survive even Reclaim(UINT64_MAX) and report exact skippedPinned / shortfall.
        NOVA_CHECK(mgr.Reclaim(UINT64_MAX) == 0u);
        const auto pinSkip = mgr.LastReclaimStats();
        NOVA_CHECK(pinSkip.passes == 1u && pinSkip.evicted == 0u && pinSkip.skippedPinned == 3u);
        NOVA_CHECK(mgr.Reclaim(100u) == 0u && mgr.LastReclaimStats().shortfallBytes == 100u);
        NOVA_CHECK(mgr.Acquire(rHud.handle) && mgr.Acquire(rCss.handle) && mgr.Acquire(rFont.handle));

        // Demoting a Pinned asset makes it reclaimable cleanly.
        NOVA_CHECK(mgr.SetAssetResidencyTier(rFont.handle, AssetResidencyTier::Evictable));
        NOVA_CHECK(mgr.Reclaim(UINT64_MAX) == fontBytes.Size());
        NOVA_CHECK(!mgr.Acquire(rFont.handle) && mgr.Acquire(rHud.handle) && mgr.Acquire(rCss.handle));

        // Cannot pin a failed (non-live, non-loading) slot.
        auto rFail = NOVA_GET(mgr.Load<Blob>({9010, AssetType::Blob}, Data(1)));
        NOVA_CHECK(mgr.Fail(rFail.subscription.ticket, ErrorCode::IOError));
        NOVA_CHECK(mgr.SetAssetResidencyTier(rFail.handle, AssetResidencyTier::Pinned).Code() ==
                   ErrorCode::InvalidState);
    }

    // 2) Over-budget pin rejection & totalBudgetBytes enforcement (fail-closed, 0 B overshoot, 0 allocs).
    {
        BudgetAllocator alloc(a);
        Limits limits{};
        limits.totalBudgetBytes = 80;
        limits.maxPinnedBytes = 40;
        limits.pendingBytes = 80;
        AssetManager mgr(MakeAllocatorContext(alloc), {9, 30, 32}, {}, limits);

        uint8_t b30[30] = {'N', 'B', 'L', '1', 1};
        uint8_t b20[20] = {'N', 'B', 'L', '1', 2};
        uint8_t b50[50] = {'N', 'B', 'L', '1', 3};

        auto h1 = NOVA_GET(mgr.Load<Blob>({9101, AssetType::Blob}, Spec(1, Bytes(b30))));
        Publish(mgr, h1.subscription.ticket, Bytes(b30));
        auto h2 = NOVA_GET(mgr.Load<Blob>({9102, AssetType::Blob}, Spec(1, Bytes(b20))));
        Publish(mgr, h2.subscription.ticket, Bytes(b20));
        auto h3 = NOVA_GET(mgr.Load<Blob>({9103, AssetType::Blob}, Spec(1, Bytes(b30))));
        Publish(mgr, h3.subscription.ticket, Bytes(b30));
        // Resident = 30 + 20 + 30 = 80 B (exact totalBudgetBytes).

        // Pin h1 (30 B <= 40 B maxPinnedBytes) succeeds.
        NOVA_CHECK(mgr.SetAssetResidencyTier(h1.handle, AssetResidencyTier::Pinned));
        // Attempting to pin h2 (30 + 20 = 50 > 40 B) MUST fail-closed with OutOfCapacity and ZERO allocs.
        const uint64_t callsBeforePinFail = alloc.allocCalls.load();
        NOVA_CHECK(mgr.SetAssetResidencyTier(h2.handle, AssetResidencyTier::Pinned).Code() ==
                   ErrorCode::OutOfCapacity);
        NOVA_CHECK(alloc.allocCalls.load() == callsBeforePinFail);
        NOVA_CHECK(NOVA_GET(mgr.GetAssetResidencyTier(h2.handle)) == AssetResidencyTier::Evictable);

        // Attempting to reload pinned h1 to 50 B (> 40 B maxPinnedBytes) fails closed BEFORE mutating expected!
        NOVA_CHECK(mgr.Load<Blob>({9101, AssetType::Blob}, Spec(2, Bytes(b50))).Code() == ErrorCode::OutOfCapacity);
        NOVA_CHECK(NOVA_GET(mgr.Inspect(h1.handle)).published == 1u);
        // Because expected was NOT bumped to v2 on rejected reload, a 30 B v2 reload is still accepted!
        // First verify totalBudgetBytes blocks Complete() with 0 allocs when resident is already 80/80.
        auto h4 = NOVA_GET(mgr.Load<Blob>({9104, AssetType::Blob}, Spec(1, Bytes(b20))));
        const uint64_t callsBeforeBudgetFail = alloc.allocCalls.load();
        NOVA_CHECK(mgr.Complete(h4.subscription.ticket, Bytes(b20)).Code() == ErrorCode::OutOfCapacity);
        NOVA_CHECK(alloc.allocCalls.load() == callsBeforeBudgetFail && mgr.PendingBytes() == 0u);

        // Evict 20 B of Evictable level assets (h2); Pinned h1 stays intact; now h4 fits with 0 B overshoot!
        NOVA_CHECK(mgr.Reclaim(20u) == 20u);
        NOVA_CHECK(mgr.Acquire(h1.handle) && !mgr.Acquire(h2.handle));
        auto h4Retry = NOVA_GET(mgr.Load<Blob>({9104, AssetType::Blob}, Spec(1, Bytes(b20))));
        Publish(mgr, h4Retry.subscription.ticket, Bytes(b20));
        NOVA_CHECK(mgr.QueryResidencyBreakdown().totalResidentBytes == 80u);

        // Demote h1 (30 B) -> now h3 (30 B) can be pinned!
        NOVA_CHECK(mgr.SetAssetResidencyTier(h1.handle, AssetResidencyTier::Evictable));
        NOVA_CHECK(mgr.SetAssetResidencyTier(h3.handle, AssetResidencyTier::Pinned));
        NOVA_CHECK(mgr.Reclaim(UINT64_MAX) == 50u); // h1 (30) + h4Retry (20) evicted; h3 (30) pinned!
        NOVA_CHECK(mgr.Acquire(h3.handle) && !mgr.Acquire(h1.handle) && !mgr.Acquire(h4Retry.handle));
    }

    // 3) When maxPinnedBytes == 0 and totalBudgetBytes > 0, pinned tier is bounded by totalBudgetBytes.
    {
        Limits limits{};
        limits.totalBudgetBytes = 40;
        limits.maxPinnedBytes = 0;
        AssetManager mgr(a, {9, 30, 33}, {}, limits);
        uint8_t b30[30] = {'N', 'B', 'L', '1', 9};
        auto h1 = NOVA_GET(mgr.Load<Blob>({9201, AssetType::Blob}, Spec(1, Bytes(b30))));
        Publish(mgr, h1.subscription.ticket, Bytes(b30));
        NOVA_CHECK(mgr.SetAssetResidencyTier(h1.handle, AssetResidencyTier::Pinned));
        auto h2Loading = NOVA_GET(mgr.Load<Blob>({9202, AssetType::Blob}, Spec(1, Bytes(b30))));
        // Pinning loading h2 would commit 30 + 30 = 60 > 40 totalBudgetBytes -> fail-closed!
        NOVA_CHECK(mgr.SetAssetResidencyTier(h2Loading.handle, AssetResidencyTier::Pinned).Code() ==
                   ErrorCode::OutOfCapacity);
        NOVA_CHECK(mgr.Cancel(h2Loading.subscription));
    }
    Pass("ASSET-06");
}

void TransactionalHotReload(AllocatorContext a) {
    // 1) Happy-path Begin/Commit, active old-lease safety, retired bytes tracking, and Rollback.
    {
        BudgetAllocator alloc(a);
        Limits limits{};
        limits.totalBudgetBytes = 256;
        limits.maxPinnedBytes = 64;
        limits.pendingBytes = 128;
        AssetManager mgr(MakeAllocatorContext(alloc), {9, 31, 41}, {}, limits);

        const AssetKey key{9301, AssetType::Blob};
        uint8_t v1Bytes[16] = {'N', 'B', 'L', '1', 0x11};
        uint8_t v2Bytes[24] = {'N', 'B', 'L', '1', 0x22};
        uint8_t v3Bytes[12] = {'N', 'B', 'L', '1', 0x33};
        uint8_t badBytes[16] = {'B', 'A', 'D', '!', 0x44};
        uint8_t bigBytes[80] = {'N', 'B', 'L', '1', 0x55};

        auto req = NOVA_GET(mgr.Load<Blob>(key, Spec(1, Bytes(v1Bytes))));
        Publish(mgr, req.subscription.ticket, Bytes(v1Bytes));
        NOVA_CHECK(mgr.SetAssetResidencyTier(req.handle, AssetResidencyTier::Pinned));

        // Acquire old v1 leases before hot-reload.
        ReadLease oldLeaseA = NOVA_GET(mgr.Acquire(req.handle));
        ReadLease oldLeaseB = oldLeaseA;
        NOVA_CHECK(oldLeaseA.Ticket().version == 1u && oldLeaseA.Bytes()[4] == 0x11);

        // Begin transactional reload to v2 (auto-version = 2).
        const uint64_t baselineAlloc = alloc.activeBytes.load();
        auto tx = NOVA_GET(mgr.BeginAssetReload(req.handle, Bytes(v2Bytes)));
        NOVA_CHECK(tx.IsValid() && tx.baseVersion == 1u && tx.stagedVersion == 2u && tx.stagedBytes == sizeof(v2Bytes));
        NOVA_CHECK(mgr.PendingBytes() == sizeof(v2Bytes));
        // While uncommitted: Acquire still serves v1, Inspect shows published=1 & queued=true!
        NOVA_CHECK(NOVA_GET(mgr.Acquire(req.handle)).Bytes()[4] == 0x11);
        const auto preCommit = NOVA_GET(mgr.Inspect(req.handle));
        NOVA_CHECK(preCommit.state == State::Loaded && preCommit.published == 1u && preCommit.queued);
        // Concurrent BeginAssetReload or Load for new version is rejected while reload tx is open.
        NOVA_CHECK(mgr.BeginAssetReload(req.handle, Bytes(v3Bytes)).Code() == ErrorCode::InvalidState);
        NOVA_CHECK(mgr.Load<Blob>(key, Spec(3, Bytes(v3Bytes))).Code() == ErrorCode::InvalidState);
        // Reclaim must NOT evict a reloading slot (even if demoted to Evictable).
        NOVA_CHECK(mgr.SetAssetResidencyTier(req.handle, AssetResidencyTier::Evictable));
        NOVA_CHECK(mgr.Reclaim(UINT64_MAX) == 0u && mgr.LastReclaimStats().skippedLoading == 1u);
        NOVA_CHECK(mgr.SetAssetResidencyTier(req.handle, AssetResidencyTier::Pinned));

        // Rollback frees staged bytes cleanly and leaves v1 live & untouched.
        NOVA_CHECK(mgr.RollbackAssetReload(tx));
        NOVA_CHECK(mgr.PendingBytes() == 0u && alloc.activeBytes.load() == baselineAlloc);
        NOVA_CHECK(!NOVA_GET(mgr.Inspect(req.handle)).queued && NOVA_GET(mgr.Inspect(req.handle)).published == 1u);
        // Second rollback or commit of rolled-back tx is rejected with StaleLease.
        NOVA_CHECK(mgr.RollbackAssetReload(tx).Code() == ErrorCode::StaleLease);
        NOVA_CHECK(mgr.CommitAssetReload(tx).Code() == ErrorCode::StaleLease);

        // Retry BeginAssetReload (same v2!) and Commit atomically.
        auto tx2 = NOVA_GET(mgr.BeginAssetReload(key, Bytes(v2Bytes)));
        NOVA_CHECK(tx2.stagedVersion == 2u);
        const AssetVersion committedVer = NOVA_GET(mgr.CommitAssetReload(tx2));
        NOVA_CHECK(committedVer == 2u && mgr.PendingBytes() == 0u);
        NOVA_CHECK(mgr.IsCurrent(tx2.ticket) && mgr.IsPublishedLive(tx2.ticket));
        NOVA_CHECK(!mgr.IsCurrent(req.subscription.ticket) && !mgr.IsPublishedLive(req.subscription.ticket));
        // Double commit or rollback-after-commit rejected.
        NOVA_CHECK(mgr.CommitAssetReload(tx2).Code() == ErrorCode::StaleLease);
        NOVA_CHECK(mgr.RollbackAssetReload(tx2).Code() == ErrorCode::StaleLease);

        // New readers get v2; old v1 leases remain 100% valid until retired!
        auto newLease = NOVA_GET(mgr.Acquire(req.handle));
        NOVA_CHECK(newLease.Ticket().version == 2u && newLease.Bytes().Size() == sizeof(v2Bytes) &&
                   newLease.Bytes()[4] == 0x22);
        NOVA_CHECK(oldLeaseA.Ticket().version == 1u && oldLeaseA.Bytes().Size() == sizeof(v1Bytes) &&
                   oldLeaseA.Bytes()[4] == 0x11);
        NOVA_CHECK(mgr.InspectMemory().retiredLeaseBytes == sizeof(v1Bytes));
        oldLeaseA = {};
        NOVA_CHECK(mgr.InspectMemory().retiredLeaseBytes == sizeof(v1Bytes));
        oldLeaseB = {};
        NOVA_CHECK(mgr.InspectMemory().retiredLeaseBytes == 0u);
        newLease = {};

        // Validation failure leaves v2 completely untouched & PendingBytes == 0.
        NOVA_CHECK(mgr.BeginAssetReload(req.handle, Bytes(badBytes)).Code() == ErrorCode::IncompatibleContent);
        NOVA_CHECK(mgr.PendingBytes() == 0u && NOVA_GET(mgr.Inspect(req.handle)).published == 2u);
        NOVA_CHECK(NOVA_GET(mgr.Acquire(req.handle)).Bytes()[4] == 0x22);

        // Over-budget failure (exceeds maxPinnedBytes = 64) fails closed with 0 allocs & leaves v2 untouched.
        const uint64_t callsBeforeBig = alloc.allocCalls.load();
        NOVA_CHECK(mgr.BeginAssetReload(req.handle, Bytes(bigBytes)).Code() == ErrorCode::OutOfCapacity);
        NOVA_CHECK(alloc.allocCalls.load() == callsBeforeBig && mgr.PendingBytes() == 0u);
        NOVA_CHECK(NOVA_GET(mgr.Acquire(req.handle)).Bytes()[4] == 0x22);

        // Shrinking reload (24 B -> 12 B) shrinks pinned charge honestly.
        auto tx3 = NOVA_GET(mgr.BeginAssetReload(req.handle, Bytes(v3Bytes), 3u));
        NOVA_CHECK(NOVA_GET(mgr.CommitAssetReload(tx3)) == 3u);
        NOVA_CHECK(mgr.QueryResidencyBreakdown().Category(AssetType::Blob).tierPinnedBytes == sizeof(v3Bytes));

        // High-water mark regression protection: failed async v5 load raises expected to 5,
        // so explicit reload to v4 or v5 is rejected with StaleLease, and auto-version selects v6!
        auto r5 = NOVA_GET(mgr.Load<Blob>(key, Spec(5, Bytes(v2Bytes))));
        NOVA_CHECK(mgr.Fail(r5.subscription.ticket, ErrorCode::IOError));
        NOVA_CHECK(mgr.BeginAssetReload(req.handle, Bytes(v2Bytes), 4u).Code() == ErrorCode::StaleLease);
        NOVA_CHECK(mgr.BeginAssetReload(req.handle, Bytes(v2Bytes), 5u).Code() == ErrorCode::StaleLease);
        auto tx6 = NOVA_GET(mgr.BeginAssetReload(req.handle, Bytes(v2Bytes)));
        NOVA_CHECK(tx6.stagedVersion == 6u && tx6.baseVersion == 3u);
        NOVA_CHECK(NOVA_GET(mgr.CommitAssetReload(tx6)) == 6u);
        NOVA_CHECK(NOVA_GET(mgr.Inspect(req.handle)).published == 6u);
    }

    // 2) Coexistence totalBudgetBytes check + OOM failure + teardown with uncommitted reload = 0 leaks.
    {
        FaultAllocator fault(a);
        Limits limits{};
        limits.totalBudgetBytes = 40;
        limits.pendingBytes = 40;
        {
            AssetManager mgr(MakeAllocatorContext(fault), {9, 31, 42}, {}, limits);
            uint8_t b24[24] = {'N', 'B', 'L', '1', 1};
            uint8_t b20[20] = {'N', 'B', 'L', '1', 2};
            uint8_t b16[16] = {'N', 'B', 'L', '1', 3};

            auto req = NOVA_GET(mgr.Load<Blob>({9310, AssetType::Blob}, Spec(1, Bytes(b24))));
            Publish(mgr, req.subscription.ticket, Bytes(b24));
            // Coexistence peak 24 + 20 = 44 > 40 totalBudgetBytes -> fail-closed!
            NOVA_CHECK(mgr.BeginAssetReload(req.handle, Bytes(b20)).Code() == ErrorCode::OutOfCapacity);
            NOVA_CHECK(mgr.PendingBytes() == 0u && NOVA_GET(mgr.Acquire(req.handle)).Bytes()[4] == 1);

            // OOM during staged copy fails cleanly without corrupting live asset or pending bytes.
            fault.failAfter = 0;
            NOVA_CHECK(mgr.BeginAssetReload(req.handle, Bytes(b16)).Code() == ErrorCode::OutOfMemory);
            fault.failAfter = UINT32_MAX;
            NOVA_CHECK(mgr.PendingBytes() == 0u && NOVA_GET(mgr.Acquire(req.handle)).Bytes()[4] == 1);

            // 24 + 16 = 40 <= 40 exact coexistence peak -> succeeds! Leave uncommitted on teardown -> 0 leaks!
            auto openTx = NOVA_GET(mgr.BeginAssetReload(req.handle, Bytes(b16)));
            NOVA_CHECK(openTx.IsValid() && mgr.PendingBytes() == sizeof(b16));
        }
    }
    Pass("ASSET-07");
}

void CategoryResidencyBreakdown(AllocatorContext a) {
    BudgetAllocator alloc(a);
    Limits limits{};
    limits.totalBudgetBytes = 4096;
    limits.maxPinnedBytes = 1024;
    AssetManager mgr(MakeAllocatorContext(alloc), {9, 32, 51}, {}, limits);

    const auto sceneJson = TextBytes("{\"scene\":\"stage_1\",\"nodes\":8}");         // 30 B
    const auto scriptDas = TextBytes("options gen2\ndef tick() { return; }\n");      // 35 B
    const auto uiRml = TextBytes("<rml><body><div>Score</div></body></rml>");        // 39 B
    const auto uiRcss = TextBytes("div { color: #ffffff; width: 64px; }");           // 36 B
    uint8_t blobA[20] = {'N', 'B', 'L', '1', 1};                                     // 20 B
    uint8_t blobB[40] = {'N', 'B', 'L', '1', 2};                                     // 40 B

    auto hBlobA = NOVA_GET(mgr.Load<Blob>({9401, AssetType::Blob}, Spec(1, Bytes(blobA))));
    Publish(mgr, hBlobA.subscription.ticket, Bytes(blobA));
    auto hBlobB = NOVA_GET(mgr.Load<Blob>({9402, AssetType::Blob}, Spec(1, Bytes(blobB))));
    Publish(mgr, hBlobB.subscription.ticket, Bytes(blobB));
    auto hTex = NOVA_GET(mgr.Load<Texture>({9403, AssetType::Texture}, Spec(1, Bytes(kPixels))));
    Publish(mgr, hTex.subscription.ticket, Bytes(kPixels));
    auto hScene = NOVA_GET(mgr.Load<Scene>({9404, AssetType::Scene}, Spec(1, sceneJson)));
    Publish(mgr, hScene.subscription.ticket, sceneJson);
    auto hScript = NOVA_GET(mgr.Load<Script>({9405, AssetType::Script}, Spec(1, scriptDas)));
    Publish(mgr, hScript.subscription.ticket, scriptDas);
    auto hUiDoc = NOVA_GET(mgr.Load<UIDocument>({9406, AssetType::UIDocument}, Spec(1, uiRml)));
    Publish(mgr, hUiDoc.subscription.ticket, uiRml);
    auto hUiCss = NOVA_GET(mgr.Load<UIStyle>({9407, AssetType::UIStyle}, Spec(1, uiRcss)));
    Publish(mgr, hUiCss.subscription.ticket, uiRcss);

    NOVA_CHECK(mgr.SetAssetResidencyTier(hUiDoc.handle, AssetResidencyTier::Pinned));
    NOVA_CHECK(mgr.SetAssetResidencyTier(hUiCss.handle, AssetResidencyTier::Pinned));
    NOVA_CHECK(mgr.SetAssetResidencyTier(hScript.handle, AssetResidencyTier::HighPriority));
    // Hold an active ReadLease on hBlobA (Evictable tier) so Blob pinnedBytes = 20, tierPinnedBytes = 0.
    ReadLease blobLease = NOVA_GET(mgr.Acquire(hBlobA.handle));

    // QueryResidencyBreakdown MUST perform ZERO heap allocations!
    const uint64_t allocsBefore = alloc.allocCalls.load();
    const auto b1 = mgr.QueryResidencyBreakdown();
    NOVA_CHECK(alloc.allocCalls.load() == allocsBefore);

    NOVA_CHECK(b1.totalBudgetBytes == 4096u && b1.maxPinnedBytes == 1024u);
    NOVA_CHECK(b1.Category(AssetType::Blob).liveCount == 2u &&
               b1.Category(AssetType::Blob).residentBytes == 60u &&
               b1.Category(AssetType::Blob).peakBytes == 60u &&
               b1.Category(AssetType::Blob).pinnedBytes == 20u &&
               b1.Category(AssetType::Blob).tierPinnedBytes == 0u &&
               b1.Category(AssetType::Blob).evictionCount == 0u);
    NOVA_CHECK(b1.Category(AssetType::Texture).liveCount == 1u &&
               b1.Category(AssetType::Texture).residentBytes == sizeof(kPixels) &&
               b1.Category(AssetType::Texture).peakBytes == sizeof(kPixels) &&
               b1.Category(AssetType::Texture).pinnedBytes == 0u);
    NOVA_CHECK(b1.Category(AssetType::Scene).liveCount == 1u &&
               b1.Category(AssetType::Scene).residentBytes == sceneJson.Size());
    NOVA_CHECK(b1.Category(AssetType::Script).liveCount == 1u &&
               b1.Category(AssetType::Script).residentBytes == scriptDas.Size() &&
               b1.Category(AssetType::Script).highPriorityBytes == scriptDas.Size());
    NOVA_CHECK(b1.Category(AssetType::UIDocument).liveCount == 1u &&
               b1.Category(AssetType::UIDocument).residentBytes == uiRml.Size() &&
               b1.Category(AssetType::UIDocument).pinnedBytes == uiRml.Size() &&
               b1.Category(AssetType::UIDocument).tierPinnedBytes == uiRml.Size());
    NOVA_CHECK(b1.Category(AssetType::UIStyle).liveCount == 1u &&
               b1.Category(AssetType::UIStyle).residentBytes == uiRcss.Size() &&
               b1.Category(AssetType::UIStyle).pinnedBytes == uiRcss.Size() &&
               b1.Category(AssetType::UIStyle).tierPinnedBytes == uiRcss.Size());

    const uint64_t expectedTotal = 60u + sizeof(kPixels) + sceneJson.Size() + scriptDas.Size() + uiRml.Size() +
                                   uiRcss.Size();
    NOVA_CHECK(b1.totalLiveCount == 7u && b1.totalResidentBytes == expectedTotal &&
               b1.totalPeakBytes == expectedTotal &&
               b1.totalPinnedBytes == 20u + uiRml.Size() + uiRcss.Size() &&
               b1.totalTierPinnedBytes == uiRml.Size() + uiRcss.Size() &&
               b1.totalHighPriorityBytes == scriptDas.Size() && b1.totalEvictionCount == 0u);

    // Grow hUiDoc via hot-reload -> peak increases; then shrink -> resident drops while peak retains high-water!
    const auto uiRmlBig = TextBytes("<rml><body><div>Score: 9999999999</div></body></rml>"); // 54 B
    const auto uiRmlSmall = TextBytes("<rml></rml>");                                         // 11 B
    auto txGrow = NOVA_GET(mgr.BeginAssetReload(hUiDoc.handle, uiRmlBig));
    NOVA_CHECK(mgr.QueryResidencyBreakdown().pendingStagingBytes == uiRmlBig.Size());
    NOVA_CHECK(NOVA_GET(mgr.CommitAssetReload(txGrow)) == 2u);
    const auto bGrown = mgr.QueryResidencyBreakdown();
    NOVA_CHECK(bGrown.Category(AssetType::UIDocument).residentBytes == uiRmlBig.Size() &&
               bGrown.Category(AssetType::UIDocument).peakBytes == uiRmlBig.Size());
    const uint64_t peakTotal = expectedTotal - uiRml.Size() + uiRmlBig.Size();
    NOVA_CHECK(bGrown.totalPeakBytes == peakTotal);

    auto txShrink = NOVA_GET(mgr.BeginAssetReload(hUiDoc.handle, uiRmlSmall));
    NOVA_CHECK(NOVA_GET(mgr.CommitAssetReload(txShrink)) == 3u);
    const auto bShrunk = mgr.QueryResidencyBreakdown();
    NOVA_CHECK(bShrunk.Category(AssetType::UIDocument).residentBytes == uiRmlSmall.Size() &&
               bShrunk.Category(AssetType::UIDocument).peakBytes == uiRmlBig.Size() &&
               bShrunk.totalPeakBytes == peakTotal);

    // Reclaim(UINT64_MAX): evicts BlobB (40 B), Texture (24 B), Scene (30 B), HighPriority Script (35 B).
    // Preserves leased BlobA (20 B) and Pinned UIDocument + UIStyle!
    const uint64_t expectedFreed = 40u + sizeof(kPixels) + sceneJson.Size() + scriptDas.Size();
    NOVA_CHECK(mgr.Reclaim(UINT64_MAX) == expectedFreed);
    const uint64_t allocsBeforeAfter = alloc.allocCalls.load();
    const auto bEvicted = mgr.QueryResidencyBreakdown();
    NOVA_CHECK(alloc.allocCalls.load() == allocsBeforeAfter);
    NOVA_CHECK(bEvicted.Category(AssetType::Blob).liveCount == 1u &&
               bEvicted.Category(AssetType::Blob).residentBytes == 20u &&
               bEvicted.Category(AssetType::Blob).peakBytes == 60u &&
               bEvicted.Category(AssetType::Blob).evictionCount == 1u &&
               bEvicted.Category(AssetType::Blob).evictedBytes == 40u);
    NOVA_CHECK(bEvicted.Category(AssetType::Texture).liveCount == 0u &&
               bEvicted.Category(AssetType::Texture).residentBytes == 0u &&
               bEvicted.Category(AssetType::Texture).peakBytes == sizeof(kPixels) &&
               bEvicted.Category(AssetType::Texture).evictionCount == 1u);
    NOVA_CHECK(bEvicted.Category(AssetType::Scene).liveCount == 0u &&
               bEvicted.Category(AssetType::Scene).evictionCount == 1u);
    NOVA_CHECK(bEvicted.Category(AssetType::Script).liveCount == 0u &&
               bEvicted.Category(AssetType::Script).evictionCount == 1u);
    NOVA_CHECK(bEvicted.Category(AssetType::UIDocument).liveCount == 1u &&
               bEvicted.Category(AssetType::UIDocument).evictionCount == 0u);
    NOVA_CHECK(bEvicted.Category(AssetType::UIStyle).liveCount == 1u &&
               bEvicted.Category(AssetType::UIStyle).evictionCount == 0u);
    NOVA_CHECK(bEvicted.totalLiveCount == 3u && bEvicted.totalEvictionCount == 4u &&
               bEvicted.totalEvictedBytes == expectedFreed && bEvicted.totalPeakBytes == peakTotal);

    blobLease = {};
    // Invalid (null allocator) manager returns clean zeroed breakdown without crashing.
    AssetManager invalid({}, {9, 32, 52});
    const auto bInvalid = invalid.QueryResidencyBreakdown();
    NOVA_CHECK(bInvalid.totalLiveCount == 0u && bInvalid.totalResidentBytes == 0u);
    Pass("ASSET-08");
}

void TextureEnvelopeAndBudgetSync(AllocatorContext a) {
    // 1) Single-source-of-truth default envelope limits cover 2048x2048 RGBA8 + 8 B NRG1 header.
    const Limits def{};
    NOVA_CHECK(kNrg1HeaderBytes == 8u);
    NOVA_CHECK(kDefaultMaxTexturePixelBytes == 2048u * 2048u * 4u);
    NOVA_CHECK(kDefaultMaxAssetBytes == 2048u * 2048u * 4u + 8u);
    NOVA_CHECK(kDefaultPendingBytes == 2u * kDefaultMaxAssetBytes);
    NOVA_CHECK(def.maxBytes == kDefaultMaxAssetBytes);
    NOVA_CHECK(def.pendingBytes == kDefaultPendingBytes);
    NOVA_CHECK(def.maxDimension == 4096u);

    // 2) Exact 2048x2048 NRG1 subscribe boundary (== maxBytes accepted, +1 B and 2049x2048 rejected).
    {
        BudgetAllocator alloc(a);
        Limits lim{};
        lim.totalBudgetBytes = UINT64_C(2) * kDefaultMaxAssetBytes;
        lim.maxPinnedBytes = kDefaultMaxAssetBytes;
        AssetManager mgr(MakeAllocatorContext(alloc), {9, 33, 61}, {}, lim);
        NOVA_CHECK(mgr.CurrentLimits().maxBytes == kDefaultMaxAssetBytes);
        NOVA_CHECK(mgr.CurrentLimits().pendingBytes == kDefaultPendingBytes);
        NOVA_CHECK(mgr.CurrentLimits().totalBudgetBytes == UINT64_C(2) * kDefaultMaxAssetBytes);
        NOVA_CHECK(mgr.CurrentLimits().maxPinnedBytes == kDefaultMaxAssetBytes);

        // Exact 2048x2048 NRG1 size (16,777,224 B) is admitted by Subscribe; +1 B and 2049x2048 rejected.
        auto ok2048 = NOVA_GET(mgr.Load<Texture>({9501, AssetType::Texture}, Content{1u, kDefaultMaxAssetBytes, 0x1234u}));
        NOVA_CHECK(ok2048.started);
        NOVA_CHECK(mgr.Cancel(ok2048.subscription));

        const uint64_t allocsBeforeOver = alloc.allocCalls.load();
        NOVA_CHECK(mgr.Load<Blob>({9502, AssetType::Blob}, Content{1u, kDefaultMaxAssetBytes + 1u, 0x5678u}).Code() ==
                   ErrorCode::OutOfCapacity);
        NOVA_CHECK(mgr.Load<Texture>({9503, AssetType::Texture},
                                     Content{1u, 2049u * 2048u * 4u + kNrg1HeaderBytes, 0x9abcu})
                       .Code() == ErrorCode::OutOfCapacity);
        NOVA_CHECK(alloc.allocCalls.load() == allocsBeforeOver && mgr.PendingBytes() == 0u);

#if !defined(__EMSCRIPTEN__)
        // Full 2048x2048 RGBA8 NRG1 (16,777,224 B) end-to-end Load -> Complete -> Publish -> Pin -> Hot-Reload!
        Array<uint8_t> nrg2048(a);
        NOVA_CHECK(nrg2048.Reserve(kDefaultMaxAssetBytes));
        const uint8_t hdr2048[kNrg1HeaderBytes] = {'N', 'R', 'G', '1', 0x00u, 0x08u, 0x00u, 0x08u};
        for (uint8_t b : hdr2048) {
            NOVA_CHECK(nrg2048.TryPushBack(b));
        }
        for (uint32_t i = 0u; i < kDefaultMaxTexturePixelBytes; ++i) {
            NOVA_CHECK(nrg2048.TryPushBack(0u));
        }
        nrg2048.Data()[kNrg1HeaderBytes] = 0x5Au;
        nrg2048.Data()[kDefaultMaxAssetBytes - 1u] = 0xA5u;

        auto req2048 = NOVA_GET(mgr.Load<Texture>({9504, AssetType::Texture}, Spec(1u, nrg2048.AsSpan())));
        Publish(mgr, req2048.subscription.ticket, nrg2048.AsSpan());
        NOVA_CHECK(mgr.SetAssetResidencyTier(req2048.handle, AssetResidencyTier::Pinned));
        auto leaseV1 = NOVA_GET(mgr.Acquire(req2048.handle));
        NOVA_CHECK(leaseV1.Bytes().Size() == kDefaultMaxAssetBytes && leaseV1.Bytes()[kNrg1HeaderBytes] == 0x5Au &&
                   leaseV1.Bytes()[kDefaultMaxAssetBytes - 1u] == 0xA5u);

        // Hot-reload 2048x2048 inside default 2x budget (16,777,224 + 16,777,224 == 33,554,448 B).
        nrg2048.Data()[kNrg1HeaderBytes] = 0x7Bu;
        auto tx = NOVA_GET(mgr.BeginAssetReload(req2048.handle, nrg2048.AsSpan()));
        NOVA_CHECK(tx.stagedBytes == kDefaultMaxAssetBytes && mgr.PendingBytes() == kDefaultMaxAssetBytes);
        NOVA_CHECK(NOVA_GET(mgr.CommitAssetReload(tx)) == 2u);
        NOVA_CHECK(mgr.PendingBytes() == 0u && mgr.InspectMemory().retiredLeaseBytes == kDefaultMaxAssetBytes);
        NOVA_CHECK(leaseV1.Bytes()[kNrg1HeaderBytes] == 0x5Au);
        NOVA_CHECK(NOVA_GET(mgr.Acquire(req2048.handle)).Bytes()[kNrg1HeaderBytes] == 0x7Bu);
        leaseV1 = {};
        NOVA_CHECK(mgr.InspectMemory().retiredLeaseBytes == 0u);
#endif
    }

    // 3) Exact <cap / ==cap / cap+1 / corrupt NRG1 + dynamic ConfigureBudgets (raise, lower, unlimited, fail-closed).
    {
        BudgetAllocator alloc(a);
        constexpr uint32_t kSmallW = 65u;
        constexpr uint32_t kSmallH = 64u;
        constexpr uint32_t kSmallNrgBytes = kSmallW * kSmallH * 4u + kNrg1HeaderBytes; // 16,648 B (> 4097x1 = 16,396 B)
        Limits lim{};
        lim.maxBytes = kSmallNrgBytes;
        lim.pendingBytes = kSmallNrgBytes;
        lim.totalBudgetBytes = UINT64_C(2) * kSmallNrgBytes;
        lim.maxPinnedBytes = kSmallNrgBytes;
        AssetManager mgr(MakeAllocatorContext(alloc), {9, 33, 62}, {}, lim);

        auto makeNrg1 = [&](uint32_t w, uint32_t h, uint8_t fill) -> Array<uint8_t> {
            Array<uint8_t> buf(a);
            const size_t pixelBytes = size_t(w) * size_t(h) * 4u;
            const size_t total = pixelBytes + kNrg1HeaderBytes;
            NOVA_CHECK(buf.Reserve(total));
            const uint8_t hdr[kNrg1HeaderBytes] = {
                'N', 'R', 'G', '1',
                uint8_t(w & 0xFFu), uint8_t((w >> 8u) & 0xFFu),
                uint8_t(h & 0xFFu), uint8_t((h >> 8u) & 0xFFu),
            };
            for (uint8_t b : hdr) {
                NOVA_CHECK(buf.TryPushBack(b));
            }
            for (size_t i = 0u; i < pixelBytes; ++i) {
                NOVA_CHECK(buf.TryPushBack(fill));
            }
            return buf;
        };

        auto texA = makeNrg1(kSmallW, kSmallH, 0x11u);
        auto texB = makeNrg1(kSmallW, kSmallH, 0x22u);
        auto texC = makeNrg1(kSmallW, kSmallH, 0x33u);

        // Exact == maxBytes accepted & pinned.
        auto hA = NOVA_GET(mgr.Load<Texture>({9510, AssetType::Texture}, Spec(1u, texA.AsSpan())));
        Publish(mgr, hA.subscription.ticket, texA.AsSpan());
        NOVA_CHECK(mgr.SetAssetResidencyTier(hA.handle, AssetResidencyTier::Pinned));

        // Corrupt NRG1 (oversized dimension 4097x1) rejected cleanly without disturbing hA.
        auto overDim = makeNrg1(4097u, 1u, 0xEEu);
        auto hBadDim = NOVA_GET(mgr.Load<Texture>({9511, AssetType::Texture}, Spec(1u, overDim.AsSpan())));
        NOVA_CHECK(mgr.Complete(hBadDim.subscription.ticket, overDim.AsSpan()).Code() == ErrorCode::IncompatibleContent);
        NOVA_CHECK(mgr.PendingBytes() == 0u && NOVA_GET(mgr.Acquire(hA.handle)).Bytes()[kNrg1HeaderBytes] == 0x11u);

        // Exact cap + 1 B rejected fail-closed with 0 allocs.
        const uint64_t callsBeforeCapPlus1 = alloc.allocCalls.load();
        NOVA_CHECK(mgr.Load<Blob>({9512, AssetType::Blob}, Content{1u, kSmallNrgBytes + 1u, 1u}).Code() ==
                   ErrorCode::OutOfCapacity);
        NOVA_CHECK(alloc.allocCalls.load() == callsBeforeCapPlus1);

        // Load hB (reaches exact 2 * kSmallNrgBytes total budget); hC is rejected until budget is raised.
        auto hB = NOVA_GET(mgr.Load<Texture>({9513, AssetType::Texture}, Spec(1u, texB.AsSpan())));
        Publish(mgr, hB.subscription.ticket, texB.AsSpan());
        NOVA_CHECK(mgr.SetAssetResidencyTier(hB.handle, AssetResidencyTier::Pinned).Code() == ErrorCode::OutOfCapacity);
        auto hCFail = NOVA_GET(mgr.Load<Texture>({9514, AssetType::Texture}, Spec(1u, texC.AsSpan())));
        NOVA_CHECK(mgr.Complete(hCFail.subscription.ticket, texC.AsSpan()).Code() == ErrorCode::OutOfCapacity);

        // ConfigureBudgets fail-closed checks (0 allocs, limits unchanged on error).
        const uint64_t callsBeforeCfg = alloc.allocCalls.load();
        NOVA_CHECK(mgr.ConfigureBudgets(kSmallNrgBytes, kSmallNrgBytes).Code() == ErrorCode::OutOfCapacity);
        NOVA_CHECK(mgr.ConfigureBudgets(UINT64_C(4) * kSmallNrgBytes, kSmallNrgBytes - 1u).Code() ==
                   ErrorCode::OutOfCapacity);
        NOVA_CHECK(mgr.ConfigureBudgets(UINT64_C(2) * kSmallNrgBytes, UINT64_C(3) * kSmallNrgBytes).Code() ==
                   ErrorCode::InvalidArgument);
        NOVA_CHECK(alloc.allocCalls.load() == callsBeforeCfg);
        NOVA_CHECK(mgr.QueryResidencyBreakdown().totalBudgetBytes == UINT64_C(2) * kSmallNrgBytes);
        NOVA_CHECK(mgr.QueryResidencyBreakdown().maxPinnedBytes == kSmallNrgBytes);

        // Raise budget to 4x total / 2x pinned -> hB pin AND hC load both succeed!
        NOVA_CHECK(mgr.ConfigureBudgets(UINT64_C(4) * kSmallNrgBytes, UINT64_C(2) * kSmallNrgBytes));
        NOVA_CHECK(alloc.allocCalls.load() == callsBeforeCfg);
        NOVA_CHECK(mgr.QueryResidencyBreakdown().totalBudgetBytes == UINT64_C(4) * kSmallNrgBytes);
        NOVA_CHECK(mgr.QueryResidencyBreakdown().maxPinnedBytes == UINT64_C(2) * kSmallNrgBytes);
        NOVA_CHECK(mgr.SetAssetResidencyTier(hB.handle, AssetResidencyTier::Pinned));
        auto hCOk = NOVA_GET(mgr.Load<Texture>({9514, AssetType::Texture}, Spec(1u, texC.AsSpan())));
        Publish(mgr, hCOk.subscription.ticket, texC.AsSpan());
        NOVA_CHECK(mgr.QueryResidencyBreakdown().totalResidentBytes == UINT64_C(3) * kSmallNrgBytes);

        // Unlimited (0, 0) allows pinning hC and loading more while single-asset maxBytes still holds.
        NOVA_CHECK(mgr.ConfigureBudgets(0u, 0u));
        NOVA_CHECK(mgr.SetAssetResidencyTier(hCOk.handle, AssetResidencyTier::Pinned));
        NOVA_CHECK(mgr.Load<Blob>({9515, AssetType::Blob}, Content{1u, kSmallNrgBytes + 1u, 1u}).Code() ==
                   ErrorCode::OutOfCapacity);

        // Lowering budget to exact current usage succeeds and blocks next load; lowering below pending fails closed.
        NOVA_CHECK(mgr.ConfigureBudgets(UINT64_C(3) * kSmallNrgBytes, UINT64_C(3) * kSmallNrgBytes));
        auto hDFail = NOVA_GET(mgr.Load<Texture>({9516, AssetType::Texture}, Spec(1u, texA.AsSpan())));
        NOVA_CHECK(mgr.Complete(hDFail.subscription.ticket, texA.AsSpan()).Code() == ErrorCode::OutOfCapacity);

        // Lowering pendingBytes below active m_pending fails closed.
        NOVA_CHECK(mgr.ConfigureBudgets(UINT64_C(5) * kSmallNrgBytes, UINT64_C(3) * kSmallNrgBytes));
        auto txOpen = NOVA_GET(mgr.BeginAssetReload(hA.handle, texB.AsSpan()));
        NOVA_CHECK(mgr.ConfigureBudgets(UINT64_C(5) * kSmallNrgBytes, UINT64_C(3) * kSmallNrgBytes, 0u,
                                        kSmallNrgBytes - 1u)
                       .Code() == ErrorCode::OutOfCapacity);
        NOVA_CHECK(mgr.RollbackAssetReload(txOpen));
        NOVA_CHECK(mgr.PendingBytes() == 0u);

        // 4) CORE-04 public-header AssetKey Acquire/Inspect & DecodeNrg1View zero-copy view checks.
        const AssetKey keyA{9510, AssetType::Texture, 0u};
        const Status stA = NOVA_GET(mgr.Inspect(keyA));
        NOVA_CHECK(stA.state == State::Loaded && stA.published == 1u && stA.lastError == ErrorCode::Ok && !stA.queued);
        NOVA_CHECK(mgr.Inspect(AssetKey{9510, AssetType::Blob, 0u}).Code() == ErrorCode::IncompatibleContent);
        NOVA_CHECK(mgr.Inspect(AssetKey{999999u, AssetType::Texture, 0u}).Code() == ErrorCode::InvalidHandle);
        NOVA_CHECK(mgr.Acquire(AssetKey{9510, AssetType::Blob, 0u}).Code() == ErrorCode::IncompatibleContent);
        NOVA_CHECK(mgr.Acquire(AssetKey{999999u, AssetType::Texture, 0u}).Code() == ErrorCode::InvalidHandle);

        auto keyLeaseV1 = NOVA_GET(mgr.Acquire(keyA));
        auto viewV1 = NOVA_GET(DecodeNrg1View(keyLeaseV1.Bytes()));
        NOVA_CHECK(viewV1.IsValid() && viewV1.width == kSmallW && viewV1.height == kSmallH &&
                   viewV1.rgbaPixels.Size() == size_t(kSmallW) * size_t(kSmallH) * 4u &&
                   viewV1.rgbaPixels[0] == 0x11u &&
                   viewV1.rgbaPixels[viewV1.rgbaPixels.Size() - 1u] == 0x11u);

        // DecodeNrg1View negative bounds / magic / truncation / dimension checks.
        NOVA_CHECK(DecodeNrg1View({}).Code() == ErrorCode::IncompatibleContent);
        constexpr uint8_t kBadMagic[12] = {'B', 'A', 'D', '1', 1u, 0u, 1u, 0u, 1u, 2u, 3u, 4u};
        NOVA_CHECK(DecodeNrg1View({kBadMagic, sizeof(kBadMagic)}).Code() == ErrorCode::IncompatibleContent);
        constexpr uint8_t kZeroDim[8] = {'N', 'R', 'G', '1', 0u, 0u, 1u, 0u};
        NOVA_CHECK(DecodeNrg1View({kZeroDim, sizeof(kZeroDim)}).Code() == ErrorCode::IncompatibleContent);
        constexpr uint8_t kShortBody[11] = {'N', 'R', 'G', '1', 1u, 0u, 1u, 0u, 1u, 2u, 3u};
        NOVA_CHECK(DecodeNrg1View({kShortBody, sizeof(kShortBody)}).Code() == ErrorCode::IncompatibleContent);
        NOVA_CHECK(DecodeNrg1View(keyLeaseV1.Bytes(), kSmallW - 1u).Code() == ErrorCode::IncompatibleContent);

        // Key-based reload rollback -> commit -> stale rejection -> retirement to zero while holding old lease.
        auto txRb = NOVA_GET(mgr.BeginAssetReload(keyA, texB.AsSpan()));
        NOVA_CHECK(NOVA_GET(mgr.Inspect(keyA)).queued);
        NOVA_CHECK(mgr.RollbackAssetReload(txRb));
        NOVA_CHECK(mgr.RollbackAssetReload(txRb).Code() == ErrorCode::StaleLease);
        NOVA_CHECK(mgr.CommitAssetReload(txRb).Code() == ErrorCode::StaleLease);
        NOVA_CHECK(!NOVA_GET(mgr.Inspect(keyA)).queued && NOVA_GET(mgr.Inspect(keyA)).published == 1u);
        NOVA_CHECK(NOVA_GET(DecodeNrg1View(keyLeaseV1.Bytes())).rgbaPixels[0] == 0x11u);

        auto txCommit = NOVA_GET(mgr.BeginAssetReload(keyA, texB.AsSpan()));
        const AssetVersion committedVer = NOVA_GET(mgr.CommitAssetReload(txCommit));
        NOVA_CHECK(committedVer == 2u);
        NOVA_CHECK(mgr.CommitAssetReload(txCommit).Code() == ErrorCode::StaleLease);
        NOVA_CHECK(mgr.RollbackAssetReload(txCommit).Code() == ErrorCode::StaleLease);
        NOVA_CHECK(NOVA_GET(mgr.Inspect(keyA)).published == 2u);
        NOVA_CHECK(mgr.InspectMemory().retiredLeaseBytes == kSmallNrgBytes);
        NOVA_CHECK(NOVA_GET(DecodeNrg1View(keyLeaseV1.Bytes())).rgbaPixels[0] == 0x11u);
        auto keyLeaseV2 = NOVA_GET(mgr.Acquire(keyA));
        NOVA_CHECK(NOVA_GET(DecodeNrg1View(keyLeaseV2.Bytes())).rgbaPixels[0] == 0x22u);
        keyLeaseV1 = {};
        NOVA_CHECK(mgr.InspectMemory().retiredLeaseBytes == 0u);
        NOVA_CHECK(NOVA_GET(DecodeNrg1View(keyLeaseV2.Bytes())).rgbaPixels[0] == 0x22u);
        keyLeaseV2 = {};
    }
    printf("ASSET_ENVELOPE_BUDGET maxBytes=%u pendingBytes=%u sync=1 leaks=0\n", kDefaultMaxAssetBytes,
           kDefaultPendingBytes);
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
    ResidencyTiers(a);
    TransactionalHotReload(a);
    CategoryResidencyBreakdown(a);
    TextureEnvelopeAndBudgetSync(a);
    NOVA_CHECK(!heap.ActiveCount() && !heap.ActiveBytes() && !heap.InvalidDeallocationCount() &&
               !heap.CrossContextDeallocationCount());
    printf("NOVA_ASSET_TESTS groups=%u checks=%u leaks=0\n", groups, checks);
    return groups == 15 ? 0 : 1;
}
