#include "asset.hpp"
#include "backends/null/null_device.hpp"
#include "hydration.hpp"
#include "world/world.hpp"

#include <atomic>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <utility>
#if !defined(__EMSCRIPTEN__)
#include <condition_variable>
#include <mutex>
#include <thread>
#endif

namespace {
using namespace nova;
using namespace nova::asset;

// Test-local mount/bundle coordinator composing Manifest + SceneWorld + AssetManager + Hydration.
class Mount {
public:
    Mount(AllocatorContext allocator, Domain domain, Manifest&& manifest)
        : m_manifest(std::move(manifest)), m_world(domain.world, allocator), m_assets(allocator, domain),
          m_visual(allocator, m_assets), m_bindings(allocator) {}
    const Manifest& Registry() const {
        return m_manifest;
    }
    SceneWorld& World() {
        return m_world;
    }
    AssetManager& Assets() {
        return m_assets;
    }
    Hydration& Visual() {
        return m_visual;
    }
    [[nodiscard]] Result<String> SaveKey(AllocatorContext allocator, StringView key) const {
        return m_manifest.SaveKey(allocator, key);
    }
    const ReadLease* Binding(AssetGUID guid) const {
        const auto* entry = m_manifest.Find(guid);
        if (!entry) {
            return nullptr;
        }
        const auto* lease = m_bindings.TryGet(size_t(entry - m_manifest.Entries().Data()));
        return lease && *lease ? lease : nullptr;
    }

private:
    friend class BundleRuntime;
    Manifest m_manifest;
    SceneWorld m_world;
    AssetManager m_assets;
    Hydration m_visual;
    Array<ReadLease> m_bindings;
};

struct Binder {
    void* context = nullptr;
    Result<ReadLease> (*bind)(void*, Mount&, const BundleEntry&) = nullptr;
    Result<void> (*finalize)(void*, Mount&) = nullptr;
};

class BundleRuntime {
public:
    BundleRuntime(AllocatorContext allocator, uint64_t session) : m_allocator(allocator), m_session(session) {}
    Mount* Active() const {
        return m_active.Get();
    }
    [[nodiscard]] Result<void> Prepare(StringView json, bool layoutAvailable = false) {
        if (!m_session || m_candidate) {
            return Error{ErrorCode::InvalidState, "Bundle", "prepare"};
        }
        auto manifest = Manifest::Parse(m_allocator, json, layoutAvailable);
        if (!manifest) {
            return manifest.GetError();
        }
        static std::atomic<uint64_t> epoch{0};
        const uint64_t next = epoch.fetch_add(1) + 1;
        if (!next || next > kMaxWorldGeneration) {
            return Error{ErrorCode::OutOfCapacity, "Bundle", "world generation"};
        }
        Domain domain{m_session, next, PackWorld(1, next)};
        auto mount = MakeUnique<Mount>(m_allocator, m_allocator, domain, std::move(manifest.Value()));
        if (!mount || !mount->Assets().IsValid()) {
            return Error{ErrorCode::OutOfMemory, "Bundle", "candidate"};
        }
        const auto count = mount->Registry().Entries().Size();
        if (!mount->m_bindings.Reserve(count)) {
            return Error{ErrorCode::OutOfMemory, "Bundle", "bindings"};
        }
        for (size_t i = 0; i < count; ++i) {
            if (!mount->m_bindings.TryEmplaceBack()) {
                return Error{ErrorCode::OutOfCapacity, "Bundle", "bindings"};
            }
        }
        auto init = mount->World().Initialize();
        if (!init) {
            return init;
        }
        m_candidate = std::move(mount);
        return {};
    }
    [[nodiscard]] Result<void> Bind(Binder binder) {
        if (!m_candidate || m_bound || m_binding || !binder.bind) {
            return Error{ErrorCode::InvalidState, "Bundle", "bind"};
        }
        m_binding = true;
        auto& mount = *m_candidate;
        const auto& manifest = mount.Registry();
        const auto order = manifest.Closure();
        for (size_t n = 0; n < order.Size(); ++n) {
            const auto index = order[n];
            const auto& entry = manifest.Entries()[index];
            auto lease = binder.bind(binder.context, mount, entry);
            if (!lease || lease.Value().Ticket().key != entry.key || !mount.Assets().IsCurrent(lease.Value().Ticket())) {
                m_binding = false;
                Rollback();
                return lease ? Error{ErrorCode::IncompatibleContent, "Bundle", "unbound", uint32_t(n)}
                             : lease.GetError();
            }
            if (entry.width) {
                const auto bytes = lease.Value().Bytes();
                if (bytes.Size() < 8 || bytes[4] + 256u * bytes[5] != entry.width ||
                    bytes[6] + 256u * bytes[7] != entry.height) {
                    m_binding = false;
                    Rollback();
                    return Error{ErrorCode::IncompatibleContent, "Bundle", "dimensions", uint32_t(n)};
                }
            }
            mount.m_bindings.Data()[index] = std::move(lease.Value());
        }
        auto result = binder.finalize ? binder.finalize(binder.context, mount) : Result<void>{};
        m_binding = false;
        if (!result) {
            Rollback();
            return result;
        }
        m_bound = true;
        return {};
    }
    [[nodiscard]] Result<void> AtomicCommit() {
        if (!m_bound || !m_candidate || m_binding || !m_candidate->World().CanReplace() ||
            (m_active && !m_active->World().CanReplace())) {
            return Error{ErrorCode::InvalidState, "Bundle", "commit"};
        }
        auto order = m_candidate->Registry().Closure();
        for (size_t i = 0; i < order.Size(); ++i) {
            if (!m_candidate->Assets().IsCurrent(m_candidate->m_bindings.Data()[order[i]].Ticket())) {
                Rollback();
                return Error{ErrorCode::StaleLease, "Bundle", "changed"};
            }
        }
        auto retired = std::move(m_active);
        m_active = std::move(m_candidate);
        m_bound = false;
        return {};
    }
    void Rollback() {
        if (!m_binding) {
            m_candidate.Reset();
            m_bound = false;
        }
    }
    [[nodiscard]] Result<void> Complete(LoadTicket t, Span<const uint8_t> bytes) {
        if (!m_active || m_active->Assets().Identity() != t.domain) {
            return Error{ErrorCode::StaleLease, "Bundle", "retired mount"};
        }
        return m_active->Assets().Complete(t, bytes);
    }

private:
    AllocatorContext m_allocator;
    uint64_t m_session = 0;
    Unique<Mount> m_active;
    Unique<Mount> m_candidate;
    bool m_bound = false;
    bool m_binding = false;
};

std::atomic<uint64_t> g_checks{0};
uint64_t g_fingerprint = 0xcbf29ce484222325ull;

void Fold(uint64_t value) {
    g_fingerprint = Mix64(g_fingerprint ^ value);
}

void Check(bool ok, const char* expr, int line) {
    g_checks.fetch_add(1, std::memory_order_relaxed);
    if (!ok) {
        fprintf(stderr, "ASSET_STRESS FAIL line %d: %s\n", line, expr);
        exit(1);
    }
}
#define STRESS_CHECK(x) Check(bool(x), #x, __LINE__)

template <class T> T Must(Result<T> result, int line) {
    g_checks.fetch_add(1, std::memory_order_relaxed);
    if (!result) {
        const auto err = result.GetError();
        fprintf(stderr, "ASSET_STRESS ERR line %d: code=%u pos=%u msg=%.*s\n", line, unsigned(err.code), err.position,
                int(err.message.Size()), err.message.Data());
        exit(1);
    }
    return std::move(result.Value());
}
#define STRESS_GET(x) Must((x), __LINE__)

Content MakeSpec(AssetVersion version, Span<const uint8_t> bytes) {
    return {version, uint32_t(bytes.Size()), Fnv1a64(bytes.Data(), bytes.Size())};
}

Array<uint8_t> MakeTaggedPayload(AllocatorContext allocator, const char magic[4], size_t bodySize, uint8_t seed) {
    Array<uint8_t> buf(allocator);
    STRESS_CHECK(buf.Reserve(4 + bodySize));
    for (size_t i = 0; i < 4; ++i) {
        STRESS_CHECK(buf.TryPushBack(uint8_t(magic[i])));
    }
    for (size_t i = 0; i < bodySize; ++i) {
        STRESS_CHECK(buf.TryPushBack(uint8_t((seed + i * 37u) & 0xffu)));
    }
    return buf;
}

Array<uint8_t> MakeTexturePayload(AllocatorContext allocator, uint16_t width, uint16_t height, uint8_t seed) {
    const size_t total = 8 + size_t(width) * size_t(height) * 4u;
    Array<uint8_t> buf(allocator);
    STRESS_CHECK(buf.Reserve(total));
    const uint8_t header[8] = {'N',
                               'R',
                               'G',
                               '1',
                               uint8_t(width & 0xffu),
                               uint8_t((width >> 8) & 0xffu),
                               uint8_t(height & 0xffu),
                               uint8_t((height >> 8) & 0xffu)};
    for (uint8_t b : header) {
        STRESS_CHECK(buf.TryPushBack(b));
    }
    for (size_t i = 0; i < size_t(width) * size_t(height) * 4u; ++i) {
        STRESS_CHECK(buf.TryPushBack(uint8_t((seed + i * 19u) & 0xffu)));
    }
    return buf;
}

void PublishBytes(AssetManager& manager, LoadTicket ticket, Span<const uint8_t> bytes) {
    STRESS_CHECK(manager.Complete(ticket, bytes));
    STRESS_CHECK(manager.Publish(ticket));
}

bool BytesEqual(Span<const uint8_t> a, Span<const uint8_t> b) {
    return a.Size() == b.Size() && (a.Size() == 0 || memcmp(a.Data(), b.Data(), a.Size()) == 0);
}

// ---------------------------------------------------------------------------
// Scenario 1: High-concurrency same-asset multi-reader deduplication &
//             mid-flight single-reader cancellation (drops only own lease)
// ---------------------------------------------------------------------------
struct StartTracker {
    std::atomic<uint32_t> calls{0};
    std::atomic<uint64_t> firstSeq{0};
    LoadTicket firstTicket{};

    static void OnStart(void* ctx, LoadTicket ticket) {
        auto& self = *static_cast<StartTracker*>(ctx);
        if (self.calls.fetch_add(1, std::memory_order_acq_rel) == 0) {
            self.firstTicket = ticket;
            self.firstSeq.store(ticket.sequence, std::memory_order_release);
        }
    }
};

struct MultiStartTracker {
    static constexpr uint32_t kSlots = 8;
    std::atomic<uint32_t> calls[kSlots]{};
    LoadTicket tickets[kSlots]{};

    static void OnStart(void* ctx, LoadTicket ticket) {
        auto& self = *static_cast<MultiStartTracker*>(ctx);
        const uint32_t idx = uint32_t((ticket.key.guid - 1000u) & 7u);
        if (self.calls[idx].fetch_add(1, std::memory_order_acq_rel) == 0) {
            self.tickets[idx] = ticket;
        }
    }
};

struct Scenario1Metrics {
    uint32_t dedupRounds = 0;
    uint32_t totalReaderRequests = 0;
    uint32_t totalStartCallbacks = 0;
    uint32_t partialCancels = 0;
    uint32_t fullCancelAborts = 0;
    uint32_t overflowRejects = 0;
    uint32_t stormWaves = 0;
};

#if !defined(__EMSCRIPTEN__)
// Reusable 16-thread dispatch pool using C++ synchronization primitives (ADR-0012).
// Launches all workers simultaneously via condition_variable::notify_all() for true
// concurrent contention without busy-spin starvation on oversubscribed hosts.
class ParallelRunner {
public:
    using TaskFn = void (*)(void*, uint32_t);

    explicit ParallelRunner(uint32_t count) : m_count(count) {
        for (uint32_t i = 0; i < m_count; ++i) {
            m_workers[i] = std::thread([this, i]() { WorkerLoop(i); });
        }
    }

    ~ParallelRunner() {
        {
            std::unique_lock<std::mutex> lock(m_mutex);
            m_stop = true;
            ++m_epoch;
        }
        m_startCv.notify_all();
        for (uint32_t i = 0; i < m_count; ++i) {
            if (m_workers[i].joinable()) {
                m_workers[i].join();
            }
        }
    }

    void Run(uint32_t activeCount, TaskFn fn, void* ctx) {
        {
            std::unique_lock<std::mutex> lock(m_mutex);
            m_active = activeCount;
            m_fn = fn;
            m_ctx = ctx;
            m_done = 0;
            ++m_epoch;
        }
        m_startCv.notify_all();
        std::unique_lock<std::mutex> lock(m_mutex);
        m_doneCv.wait(lock, [this]() { return m_done == m_count; });
    }

private:
    void WorkerLoop(uint32_t idx) {
        uint64_t seen = 0;
        for (;;) {
            TaskFn fn = nullptr;
            void* ctx = nullptr;
            uint32_t active = 0;
            {
                std::unique_lock<std::mutex> lock(m_mutex);
                m_startCv.wait(lock, [this, seen]() { return m_epoch != seen; });
                seen = m_epoch;
                if (m_stop) {
                    return;
                }
                fn = m_fn;
                ctx = m_ctx;
                active = m_active;
            }
            if (idx < active && fn) {
                fn(ctx, idx);
            }
            {
                std::unique_lock<std::mutex> lock(m_mutex);
                if (++m_done == m_count) {
                    m_doneCv.notify_one();
                }
            }
        }
    }

    static constexpr uint32_t kMaxWorkers = 16;
    uint32_t m_count = 0;
    uint32_t m_active = 0;
    uint32_t m_done = 0;
    uint64_t m_epoch = 0;
    bool m_stop = false;
    TaskFn m_fn = nullptr;
    void* m_ctx = nullptr;
    std::mutex m_mutex;
    std::condition_variable m_startCv;
    std::condition_variable m_doneCv;
    std::thread m_workers[kMaxWorkers];
};
#endif

Scenario1Metrics RunScenario1Concurrency(HeapAllocator& heap) {
    const AllocatorContext alloc = heap.Context();
    Scenario1Metrics metrics{};

    // Part 1A: 200 rounds of 16-reader same-asset contention + partial/full cancel.
    constexpr uint32_t kRounds = 200;
    constexpr uint32_t kReaders = 16;
#if !defined(__EMSCRIPTEN__)
    ParallelRunner pool(kReaders);
#endif
    const Domain domain{101, 1, PackWorld(1, 1)};
    const AssetKey hotKey{0x4001, AssetType::Blob, 0};

    StartTracker tracker;
    auto managerStorage = MakeUnique<AssetManager>(alloc, alloc, domain, ReadSource{&tracker, StartTracker::OnStart});
    STRESS_CHECK(managerStorage && managerStorage->IsValid());
    AssetManager& manager = *managerStorage;

    AssetHandle<Blob> persistentHandle{};
    AssetVersion nextVersion = 1;
    uint32_t lastLiveSeed = 0;

    for (uint32_t round = 0; round < kRounds; ++round) {
        const AssetVersion version = nextVersion++;
        const uint8_t seed = uint8_t((round * 7u + 13u) & 0xffu);
        const size_t bodyLen = 32u + (round % 16u) * 8u;
        auto payload = MakeTaggedPayload(alloc, "NBL1", bodyLen, seed);
        const Content spec = MakeSpec(version, payload.AsSpan());

        tracker.calls.store(0, std::memory_order_release);
        Request<Blob> requests[kReaders]{};
        std::atomic<uint32_t> okCount{0};
        std::atomic<uint32_t> startedCount{0};

        struct LoadCtx {
            AssetManager* mgr;
            AssetKey key;
            Content spec;
            Request<Blob>* requests;
            std::atomic<uint32_t>* okCount;
            std::atomic<uint32_t>* startedCount;
        } loadCtx{&manager, hotKey, spec, requests, &okCount, &startedCount};

        auto issueReader = [](void* ptr, uint32_t idx) {
            auto& c = *static_cast<LoadCtx*>(ptr);
            auto r = c.mgr->Load<Blob>(c.key, c.spec);
            if (r) {
                c.requests[idx] = r.Value();
                c.okCount->fetch_add(1, std::memory_order_relaxed);
                if (r.Value().started) {
                    c.startedCount->fetch_add(1, std::memory_order_relaxed);
                }
            }
        };

#if defined(__EMSCRIPTEN__)
        for (uint32_t i = 0; i < kReaders; ++i) {
            issueReader(&loadCtx, i);
        }
#else
        pool.Run(kReaders, issueReader, &loadCtx);
#endif

        STRESS_CHECK(okCount.load() == kReaders);
        STRESS_CHECK(startedCount.load() == 1);
        STRESS_CHECK(tracker.calls.load() == 1);

        const LoadTicket sharedTicket = tracker.firstTicket;
        if (round == 0) {
            persistentHandle = requests[0].handle;
        }
        for (uint32_t i = 0; i < kReaders; ++i) {
            STRESS_CHECK(requests[i].handle == persistentHandle);
            STRESS_CHECK(requests[i].subscription.ticket == sharedTicket);
            STRESS_CHECK(requests[i].subscription.reader != 0);
            for (uint32_t j = 0; j < i; ++j) {
                STRESS_CHECK(requests[i].subscription.reader != requests[j].subscription.reader);
            }
        }

        // 17th concurrent subscriber must hit reader cap cleanly without disturbing active readers.
        STRESS_CHECK(manager.Load<Blob>(hotKey, spec).Code() == ErrorCode::OutOfCapacity);
        ++metrics.overflowRejects;

        metrics.totalReaderRequests += kReaders;
        metrics.totalStartCallbacks += 1;

        if (round % 2 == 0) {
            // Even rounds: 7 readers cancel mid-flight BEFORE Complete, 6 cancel AFTER Complete;
            // 3 remaining readers keep the load alive and publish cleanly.
            constexpr uint32_t kPreCancel = 7;
            constexpr uint32_t kPostCancel = 6;
            std::atomic<uint32_t> preCancelOk{0};

            struct CancelCtx {
                AssetManager* mgr;
                Request<Blob>* requests;
                std::atomic<uint32_t>* ok;
            } cancelCtx{&manager, requests, &preCancelOk};

            auto runCancel = [](void* ptr, uint32_t idx) {
                auto& c = *static_cast<CancelCtx*>(ptr);
                if (c.mgr->Cancel(c.requests[idx].subscription)) {
                    c.ok->fetch_add(1, std::memory_order_relaxed);
                }
            };

#if defined(__EMSCRIPTEN__)
            for (uint32_t i = 0; i < kPreCancel; ++i) {
                runCancel(&cancelCtx, i);
            }
#else
            pool.Run(kPreCancel, runCancel, &cancelCtx);
#endif
            STRESS_CHECK(preCancelOk.load() == kPreCancel);
            // Duplicate cancel on already canceled readers must fail with StaleLease.
            for (uint32_t i = 0; i < kPreCancel; ++i) {
                STRESS_CHECK(manager.Cancel(requests[i].subscription).Code() == ErrorCode::StaleLease);
            }
            // Active load is still alive because 9 readers remain.
            STRESS_CHECK(manager.Complete(sharedTicket, payload.AsSpan()));
            STRESS_CHECK(manager.PendingBytes() == payload.Size());

            // Cancel 6 more readers while candidate is staged; candidate must stay pinned!
            for (uint32_t i = kPreCancel; i < kPreCancel + kPostCancel; ++i) {
                STRESS_CHECK(manager.Cancel(requests[i].subscription));
                STRESS_CHECK(manager.PendingBytes() == payload.Size());
            }
            metrics.partialCancels += kPreCancel + kPostCancel;

            STRESS_CHECK(manager.Publish(sharedTicket));
            STRESS_CHECK(manager.PendingBytes() == 0);

            // Remaining 3 readers' subscriptions are now finished; cancelling returns StaleLease,
            // and Acquire yields exact published version & bytes.
            for (uint32_t i = kPreCancel + kPostCancel; i < kReaders; ++i) {
                STRESS_CHECK(manager.Cancel(requests[i].subscription).Code() == ErrorCode::StaleLease);
                auto lease = STRESS_GET(manager.Acquire(requests[i].handle));
                STRESS_CHECK(lease.Ticket().version == version);
                STRESS_CHECK(BytesEqual(lease.Bytes(), payload.AsSpan()));
            }
            lastLiveSeed = seed;
        } else {
            // Odd rounds: Complete stages candidate, then ALL 16 readers cancel one-by-one.
            // Candidate MUST remain until the 16th (last) reader drops its lease.
            STRESS_CHECK(manager.Complete(sharedTicket, payload.AsSpan()));
            STRESS_CHECK(manager.PendingBytes() == payload.Size());
            for (uint32_t i = 0; i < kReaders - 1; ++i) {
                STRESS_CHECK(manager.Cancel(requests[i].subscription));
                STRESS_CHECK(manager.PendingBytes() == payload.Size());
            }
            STRESS_CHECK(manager.Cancel(requests[kReaders - 1].subscription));
            STRESS_CHECK(manager.PendingBytes() == 0);
            STRESS_CHECK(manager.Publish(sharedTicket).Code() == ErrorCode::StaleLease);

            // Prior published version (from round - 1) must still be live and intact!
            auto liveBeforeRetry = STRESS_GET(manager.Acquire(persistentHandle));
            STRESS_CHECK(liveBeforeRetry.Ticket().version == version - 1);
            STRESS_CHECK(liveBeforeRetry.Bytes()[4] == uint8_t(lastLiveSeed));

            // Fresh retry after full cancellation must start a new read and publish cleanly.
            tracker.calls.store(0, std::memory_order_release);
            auto retry = STRESS_GET(manager.Load<Blob>(hotKey, spec));
            STRESS_CHECK(retry.started && tracker.calls.load() == 1);
            STRESS_CHECK(retry.subscription.ticket.sequence > sharedTicket.sequence);
            PublishBytes(manager, retry.subscription.ticket, payload.AsSpan());
            auto liveAfterRetry = STRESS_GET(manager.Acquire(persistentHandle));
            STRESS_CHECK(liveAfterRetry.Ticket().version == version);
            STRESS_CHECK(BytesEqual(liveAfterRetry.Bytes(), payload.AsSpan()));
            lastLiveSeed = seed;
            ++metrics.fullCancelAborts;
            metrics.totalStartCallbacks += 1;
        }
        ++metrics.dedupRounds;
        Fold(uint64_t(version) * 131u + lastLiveSeed);
    }

    // Part 1B: Multi-asset 8-slot concurrent storm + variant isolation + surviving ReadLease after manager destroy.
    ReadLease survivingOldLease;
    ReadLease survivingNewLease;
    {
        MultiStartTracker multi;
        auto stormMgrStorage = MakeUnique<AssetManager>(
            alloc, alloc, Domain{102, 2, PackWorld(1, 2)}, ReadSource{&multi, MultiStartTracker::OnStart});
        STRESS_CHECK(stormMgrStorage && stormMgrStorage->IsValid());
        AssetManager& stormMgr = *stormMgrStorage;

        constexpr uint32_t kWaves = 40;
        constexpr uint32_t kAssetCount = 8;
        for (uint32_t wave = 0; wave < kWaves; ++wave) {
            for (uint32_t s = 0; s < kAssetCount; ++s) {
                multi.calls[s].store(0, std::memory_order_release);
            }
            const AssetVersion ver = wave + 1;
            Array<Array<uint8_t>> payloads(alloc);
            STRESS_CHECK(payloads.Reserve(kAssetCount));
            Content specs[kAssetCount]{};
            for (uint32_t s = 0; s < kAssetCount; ++s) {
                STRESS_CHECK(payloads.TryEmplaceBack(
                    MakeTaggedPayload(alloc, "NBL1", 24 + s * 4, uint8_t((wave * 17 + s * 5) & 0xffu))));
                specs[s] = MakeSpec(ver, payloads.Data()[s].AsSpan());
            }

            Request<Blob> reqs[16]{};
            struct StormCtx {
                AssetManager* mgr;
                const Content* specs;
                Request<Blob>* reqs;
            } stormCtx{&stormMgr, specs, reqs};

            auto runSlot = [](void* ptr, uint32_t tid) {
                auto& c = *static_cast<StormCtx*>(ptr);
                const uint32_t slot = tid % kAssetCount;
                const AssetKey key{1000u + slot, AssetType::Blob, slot & 1u};
                auto r = c.mgr->Load<Blob>(key, c.specs[slot]);
                STRESS_CHECK(r);
                c.reqs[tid] = r.Value();
            };

#if defined(__EMSCRIPTEN__)
            for (uint32_t tid = 0; tid < 16; ++tid) {
                runSlot(&stormCtx, tid);
            }
#else
            pool.Run(16, runSlot, &stormCtx);
#endif

            for (uint32_t s = 0; s < kAssetCount; ++s) {
                STRESS_CHECK(multi.calls[s].load() == 1);
                STRESS_CHECK(reqs[s].handle == reqs[s + kAssetCount].handle);
                // Cancel first reader of each pair; second reader keeps load active!
                STRESS_CHECK(stormMgr.Cancel(reqs[s].subscription));
                PublishBytes(stormMgr, multi.tickets[s], payloads.Data()[s].AsSpan());
                auto lease = STRESS_GET(stormMgr.Acquire(reqs[s + kAssetCount].handle));
                STRESS_CHECK(lease.Ticket().version == ver);
                STRESS_CHECK(BytesEqual(lease.Bytes(), payloads.Data()[s].AsSpan()));
                if (wave == kWaves - 2 && s == 0) {
                    survivingOldLease = lease;
                }
                if (wave == kWaves - 1 && s == 0) {
                    survivingNewLease = lease;
                }
            }
            ++metrics.stormWaves;
            Fold(ver * 997u + payloads.Data()[0].Data()[4]);
        }

        // Old lease pins slot 0 against eviction while unpinned slots 1..7 reclaim cleanly.
        const uint64_t reclaimed = stormMgr.Reclaim(UINT64_MAX);
        STRESS_CHECK(reclaimed > 0);
        STRESS_CHECK(survivingOldLease.Ticket().version == kWaves - 1);
        STRESS_CHECK(survivingNewLease.Ticket().version == kWaves);
        Fold(reclaimed);
    }

    // Both old and new ReadLeases survive AssetManager destruction intact!
    STRESS_CHECK(bool(survivingOldLease) && bool(survivingNewLease));
    STRESS_CHECK(survivingOldLease.Bytes()[4] != survivingNewLease.Bytes()[4]);
    const uint64_t bytesBeforeDrop = heap.ActiveBytes();
    survivingOldLease = {};
    STRESS_CHECK(heap.ActiveBytes() < bytesBeforeDrop);
    survivingNewLease = {};
    Fold(metrics.dedupRounds + metrics.stormWaves);
    return metrics;
}

// ---------------------------------------------------------------------------
// Scenario 2: World destruction / session switch — stale hydration
//             completions safely rejected without polluting new world
// ---------------------------------------------------------------------------
constexpr const char* kBundleTemplate = R"json({
"bundleFormatVersion":1,"engineAbiMajor":1,"engineAbiMinorMin":0,
"scriptMode":"source","requiredFeatures":["scene"],"gameId":"__GAME__","logicalResolution":[720,1280],"fixedTickHz":60,
"entryScript":"res://scripts/main.das","initialScene":"res://scenes/start.json",
"assets":[
{"guid":"0x02","type":"Scene","path":"res://scenes/start.json","dependencies":["0x01","0x03"]},
{"guid":"0x01","type":"Script","path":"res://scripts/main.das","dependencies":["0x04"]},
{"guid":"0x03","type":"Texture","path":"res://textures/hero.png","dependencies":["0x04"],"width":2,"height":2},
{"guid":"0x04","type":"Blob","path":"res://data/config.bin"},
{"guid":"0x05","type":"Blob","path":"res://data/preload.bin","preload":true},
{"guid":"0x06","type":"Blob","path":"res://data/optional.bin"}
]})json";

String BuildManifestJson(AllocatorContext alloc, const char* gameId, const char* texWidthOverride = nullptr) {
    const char* marker = strstr(kBundleTemplate, "__GAME__");
    STRESS_CHECK(marker != nullptr);
    String tmp(alloc);
    STRESS_CHECK(tmp.TryAssign({kBundleTemplate, size_t(marker - kBundleTemplate)}) && tmp.TryAppend(gameId) &&
                 tmp.TryAppend(marker + strlen("__GAME__")));
    if (!texWidthOverride) {
        return tmp;
    }
    const auto tv = tmp.View();
    const char* wpos = nullptr;
    const StringView needle("\"width\":2");
    for (size_t i = 0; i + needle.Size() <= tv.Size(); ++i) {
        if (tv.Substr(i, needle.Size()) == needle) {
            wpos = tv.Data() + i;
            break;
        }
    }
    STRESS_CHECK(wpos != nullptr);
    const size_t prefixLen = size_t(wpos - tv.Data());
    String out(alloc);
    STRESS_CHECK(out.TryAssign(tv.Substr(0, prefixLen)) && out.TryAppend(texWidthOverride) &&
                 out.TryAppend(tv.Substr(prefixLen + needle.Size(), tv.Size() - prefixLen - needle.Size())));
    return out;
}

struct SwitchFixture {
    AllocatorContext alloc;
    rhi::NullDevice& device;
    uint32_t cycle = 0;
    uint32_t bindCount = 0;
    bool failFinalize = false;
    bool injectWrongLease = false;

    static uint8_t GameByte(StringView gameId) {
        if (gameId == "game.a") {
            return 0xA1u;
        }
        if (gameId == "game.b") {
            return 0xB2u;
        }
        return 0xC3u;
    }

    static int32_t GameScore(StringView gameId, uint32_t cycle) {
        const int32_t base = gameId == "game.a" ? 100 : (gameId == "game.b" ? 200 : 300);
        return base + int32_t(cycle);
    }

    template <class T> static Result<ReadLease> LoadAndPublish(Mount& mount, const BundleEntry& entry, Span<const uint8_t> bytes) {
        auto req = STRESS_GET(mount.Assets().Load<T>(entry.key, MakeSpec(1, bytes)));
        PublishBytes(mount.Assets(), req.subscription.ticket, bytes);
        return mount.Assets().Acquire(req.handle);
    }

    static Result<ReadLease> OnBind(void* ctx, Mount& mount, const BundleEntry& entry) {
        auto& f = *static_cast<SwitchFixture*>(ctx);
        ++f.bindCount;
        if (f.injectWrongLease && entry.key.guid == 5) {
            return *mount.Binding(4);
        }
        const uint8_t tag = GameByte(mount.Registry().GameId());
        if (entry.key.type == AssetType::Script) {
            auto bytes = MakeTaggedPayload(f.alloc, "NSR1", 12, tag);
            return LoadAndPublish<Script>(mount, entry, bytes.AsSpan());
        }
        if (entry.key.type == AssetType::Scene) {
            STRESS_CHECK(mount.Binding(1) && mount.Binding(3));
            const int32_t score = GameScore(mount.Registry().GameId(), f.cycle);
            auto sharedEntity = STRESS_GET(
                mount.World().Spawn({1, 1}, {score, {}}, Transform2D::Translation({float(f.cycle + 1), float(tag)})));
            STRESS_CHECK(sharedEntity.IsValid());
            auto uniqueEntity = STRESS_GET(
                mount.World().Spawn({99, uint64_t(f.cycle) + 1000u}, {score + 7, {}}, Transform2D::Translation({5, 6})));
            STRESS_CHECK(uniqueEntity.IsValid());
            STRESS_CHECK(mount.World().Refresh());
            auto bytes = MakeTaggedPayload(f.alloc, "NSC1", 16, tag);
            return LoadAndPublish<Scene>(mount, entry, bytes.AsSpan());
        }
        if (entry.key.type == AssetType::Texture) {
            STRESS_CHECK(mount.Visual().Rebuild(f.device));
            auto pixels = MakeTexturePayload(f.alloc, 2, 2, uint8_t(tag + (f.cycle & 0x1fu)));
            auto req = STRESS_GET(mount.Visual().RequestTexture(entry.key, MakeSpec(1, pixels.AsSpan())));
            PublishBytes(mount.Assets(), req.request.subscription.ticket, pixels.AsSpan());
            return mount.Assets().Acquire(req.request.handle);
        }
        auto bytes = MakeTaggedPayload(f.alloc, "NBL1", 20, tag);
        return LoadAndPublish<Blob>(mount, entry, bytes.AsSpan());
    }

    static Result<void> OnFinalize(void* ctx, Mount& mount) {
        auto& f = *static_cast<SwitchFixture*>(ctx);
        if (f.failFinalize) {
            f.device.SimulateNextSubmitFailure();
        }
        auto ticket = mount.Visual().Upload();
        if (!ticket) {
            return ticket.GetError();
        }
        f.device.CompleteAllSubmissions();
        return mount.Visual().Finish(ticket.Value());
    }

    Binder Hooks() {
        return {this, OnBind, OnFinalize};
    }
};

struct StaleRecord {
    LoadTicket blobTicket{};
    Subscription blobSub{};
    AssetHandle<Blob> blobHandle{};
    LoadTicket texTicket{};
    Subscription texSub{};
    UploadTicket gpuTicket{};
    WorldKey worldKey{};
    EntityUUID uniqueUuid{};
    uint8_t gameByte = 0;
};

struct Scenario2Metrics {
    uint32_t switchCycles = 0;
    uint32_t staleCpuRejected = 0;
    uint32_t staleGpuRejected = 0;
    uint32_t staleHandleRejected = 0;
    uint32_t forgedDomainRejected = 0;
    uint32_t failedSwitchRollbacks = 0;
    uint32_t deviceRebuilds = 0;
};

Scenario2Metrics RunScenario2WorldSwitch(AllocatorContext alloc) {
    Scenario2Metrics metrics{};
    rhi::DeviceDesc desc{};
    desc.uploadRingBytes = 2048;
    auto deviceStorage = STRESS_GET(rhi::NullDevice::Create(alloc, desc));
    rhi::NullDevice& device = *deviceStorage;

    const char* games[3] = {"game.a", "game.b", "game.c"};
    Array<StaleRecord> history(alloc);
    STRESS_CHECK(history.Reserve(64));

    auto dummyBlob = MakeTaggedPayload(alloc, "NBL1", 20, 0x55);
    auto dummyTex = MakeTexturePayload(alloc, 2, 2, 0x77);

    // Part 2A: 64 world/bundle switch cycles across 3 games with accumulated stale ticket replay.
    {
        auto runtimeStorage = MakeUnique<BundleRuntime>(alloc, alloc, 0x20261215ull);
        STRESS_CHECK(runtimeStorage);
        BundleRuntime& runtime = *runtimeStorage;
        SwitchFixture fixture{alloc, device};

        constexpr uint32_t kCycles = 64;
        for (uint32_t cycle = 0; cycle < kCycles; ++cycle) {
            const char* gameId = games[cycle % 3u];
            fixture.cycle = cycle;
            fixture.bindCount = 0;

            auto json = BuildManifestJson(alloc, gameId);
            STRESS_CHECK(runtime.Prepare(json.View()));
            STRESS_CHECK(runtime.Bind(fixture.Hooks()));
            STRESS_CHECK(fixture.bindCount == 5);
            STRESS_CHECK(runtime.AtomicCommit());
            ++metrics.switchCycles;

            Mount* active = runtime.Active();
            STRESS_CHECK(active != nullptr);

            // Verify SaveKey namespace isolation.
            auto saveKey = STRESS_GET(active->SaveKey(alloc, "slot_0"));
            String expectedSave(alloc);
            STRESS_CHECK(expectedSave.TryAssign(gameId) && expectedSave.TryAppend("/slot_0"));
            STRESS_CHECK(saveKey.View() == expectedSave.View());

            // Verify live world state and visual before stale bombardment.
            const auto sharedLocal = active->World().Resolve({1, 1});
            STRESS_CHECK(sharedLocal.IsValid());
            const int32_t expectedScore = SwitchFixture::GameScore(gameId, cycle);
            STRESS_CHECK(active->World().Data(sharedLocal)->score == expectedScore);
            const Vec2 posBefore = active->World().Tree().Get(sharedLocal)->worldMatrix.Apply({0, 0});
            const rhi::TextureHandle visualBefore = active->Visual().Visual();
            STRESS_CHECK(visualBefore.IsValid());
            const uint8_t expectedTag = SwitchFixture::GameByte(gameId);
            STRESS_CHECK(active->Binding(4)->Bytes()[4] == expectedTag);

            // Replay ALL accumulated stale records from destroyed prior worlds!
            for (size_t i = 0; i < history.Size(); ++i) {
                const StaleRecord& old = history.Data()[i];
                STRESS_CHECK(runtime.Complete(old.blobTicket, dummyBlob.AsSpan()).Code() == ErrorCode::StaleLease);
                STRESS_CHECK(runtime.Complete(old.texTicket, dummyTex.AsSpan()).Code() == ErrorCode::StaleLease);
                STRESS_CHECK(active->Assets().Complete(old.blobTicket, dummyBlob.AsSpan()).Code() == ErrorCode::StaleLease);
                STRESS_CHECK(active->Assets().Fail(old.blobTicket, ErrorCode::IOError).Code() == ErrorCode::StaleLease);
                STRESS_CHECK(active->Assets().Publish(old.blobTicket).Code() == ErrorCode::StaleLease);
                STRESS_CHECK(active->Assets().Cancel(old.blobSub).Code() == ErrorCode::StaleLease);
                STRESS_CHECK(active->Assets().Cancel(old.texSub).Code() == ErrorCode::StaleLease);
                metrics.staleCpuRejected += 7;

                STRESS_CHECK(active->Assets().Acquire(old.blobHandle).Code() == ErrorCode::InvalidHandle);
                ++metrics.staleHandleRejected;

                STRESS_CHECK(active->Visual().Finish(old.gpuTicket).Code() == ErrorCode::StaleLease);
                ++metrics.staleGpuRejected;

                STRESS_CHECK(active->World().Key() != old.worldKey);
                STRESS_CHECK(!active->World().Resolve(old.uniqueUuid).IsValid());
            }

            // Confirm zero pollution after stale replay!
            STRESS_CHECK(active->Assets().PendingBytes() == 0);
            STRESS_CHECK(active->Visual().Visual() == visualBefore);
            STRESS_CHECK(active->World().Data(sharedLocal)->score == expectedScore);
            const Vec2 posAfter = active->World().Tree().Get(sharedLocal)->worldMatrix.Apply({0, 0});
            STRESS_CHECK(posAfter.x == posBefore.x && posAfter.y == posBefore.y);
            STRESS_CHECK(active->Binding(4)->Bytes()[4] == expectedTag);

            // Every 16 cycles, inject 3 failed switch attempts (dimension mismatch, wrong lease, GPU submit failure)
            // and verify atomic rollback leaves active world and live GPU textures untouched!
            if (cycle % 16 == 15) {
                const uint32_t liveTexBefore = device.LiveTextureCount();
                auto badDimJson = BuildManifestJson(alloc, games[(cycle + 1) % 3u], "\"width\":3");
                STRESS_CHECK(runtime.Prepare(badDimJson.View()));
                STRESS_CHECK(runtime.Bind(fixture.Hooks()).Code() == ErrorCode::IncompatibleContent);
                STRESS_CHECK(runtime.Active() == active && !runtime.AtomicCommit());
                device.CompleteAllSubmissions();
                ++metrics.failedSwitchRollbacks;

                fixture.injectWrongLease = true;
                auto nextJson = BuildManifestJson(alloc, games[(cycle + 1) % 3u]);
                STRESS_CHECK(runtime.Prepare(nextJson.View()));
                STRESS_CHECK(runtime.Bind(fixture.Hooks()).Code() == ErrorCode::IncompatibleContent);
                fixture.injectWrongLease = false;
                device.CompleteAllSubmissions();
                ++metrics.failedSwitchRollbacks;

                fixture.failFinalize = true;
                STRESS_CHECK(runtime.Prepare(nextJson.View()));
                STRESS_CHECK(runtime.Bind(fixture.Hooks()).Code() == ErrorCode::InternalError);
                fixture.failFinalize = false;
                device.CompleteAllSubmissions();
                ++metrics.failedSwitchRollbacks;

                STRESS_CHECK(runtime.Active() == active);
                STRESS_CHECK(active->Visual().Visual() == visualBefore);
                STRESS_CHECK(device.LiveTextureCount() == liveTexBefore);
                STRESS_CHECK(active->World().Data(sharedLocal)->score == expectedScore);
            }

            // Start in-flight CPU blob load + in-flight texture hydration reload on THIS mount,
            // then record their tickets before switching away on the next cycle!
            auto pendingBlob = STRESS_GET(active->Assets().Load<Blob>({0x06, AssetType::Blob}, MakeSpec(1, dummyBlob.AsSpan())));
            auto v2TexReq = STRESS_GET(active->Visual().RequestTexture({0x03, AssetType::Texture}, MakeSpec(2, dummyTex.AsSpan())));
            // Also produce a real in-flight GPU UploadTicket by completing v2 CPU and starting Upload (without Finish)
            // on even cycles, and leaving CPU pending on odd cycles!
            UploadTicket gpuTicket{};
            if (cycle % 2 == 0) {
                PublishBytes(active->Assets(), v2TexReq.request.subscription.ticket, dummyTex.AsSpan());
                gpuTicket = STRESS_GET(active->Visual().Upload());
                // Leave GPU submission unfinished / un-Finished when world is destroyed!
            } else {
                gpuTicket = {v2TexReq.request.subscription.ticket, {device.GetEpoch(), 999999u + cycle}};
            }

            StaleRecord rec{};
            rec.blobTicket = pendingBlob.subscription.ticket;
            rec.blobSub = pendingBlob.subscription;
            rec.blobHandle = pendingBlob.handle;
            rec.texTicket = v2TexReq.request.subscription.ticket;
            rec.texSub = v2TexReq.request.subscription;
            rec.gpuTicket = gpuTicket;
            rec.worldKey = active->World().Key();
            rec.uniqueUuid = {99, uint64_t(cycle) + 1000u};
            rec.gameByte = expectedTag;
            STRESS_CHECK(history.TryPushBack(rec));

            Fold(uint64_t(expectedScore) ^ (uint64_t(expectedTag) << 16));
        }
    }
    device.CompleteAllSubmissions();
    STRESS_CHECK(device.LiveTextureCount() == 0 && device.LiveBufferCount() == 0 && device.PendingDeferredCount() == 0);

    // Part 2B: Cross-session standalone AssetManager + World destruction + slot-0 reuse +
    //          single-field Domain forging + 4-device Hydration::Rebuild chain + out-of-order A/B/C/D reload.
    {
        LoadTicket session1Ticket{};
        Subscription session1Sub{};
        AssetHandle<Texture> session1Handle{};
        UploadTicket session1Gpu{};

        rhi::DeviceDesc smallDesc{};
        smallDesc.uploadRingBytes = 128;
        auto dev1 = STRESS_GET(rhi::NullDevice::Create(alloc, smallDesc));
        auto dev2 = STRESS_GET(rhi::NullDevice::Create(alloc, smallDesc));
        auto dev3 = STRESS_GET(rhi::NullDevice::Create(alloc, smallDesc));
        auto dev4 = STRESS_GET(rhi::NullDevice::Create(alloc, smallDesc));

        // Session 1 lifecycle: hydrate v1, queue v2 upload, destroy everything!
        {
            auto world1 = MakeUnique<SceneWorld>(alloc, PackWorld(1, 500), alloc);
            STRESS_CHECK(world1 && world1->Initialize());
            auto e1 = STRESS_GET(world1->Spawn({7, 1}, {701, {}}, Transform2D::Translation({12, 34})));
            STRESS_CHECK(world1->Refresh());
            STRESS_CHECK(world1->Entities().IsAlive(e1));

            auto mgr1 = MakeUnique<AssetManager>(alloc, alloc, Domain{7001, 1, world1->Key()});
            STRESS_CHECK(mgr1 && mgr1->IsValid());
            Hydration hyd1(alloc, *mgr1);
            STRESS_CHECK(hyd1.Rebuild(*dev1));

            auto t1 = MakeTexturePayload(alloc, 2, 2, 0x11);
            auto req1 = STRESS_GET(hyd1.RequestTexture({0x88, AssetType::Texture}, MakeSpec(1, t1.AsSpan())));
            session1Handle = req1.request.handle;
            PublishBytes(*mgr1, req1.request.subscription.ticket, t1.AsSpan());
            dev1->CompleteAllSubmissions();
            session1Gpu = STRESS_GET(hyd1.Upload());
            // Start v2 pending CPU load that will be orphaned when Session 1 is destroyed.
            auto t2 = MakeTexturePayload(alloc, 2, 2, 0x22);
            auto req2 = STRESS_GET(hyd1.RequestTexture({0x88, AssetType::Texture}, MakeSpec(2, t2.AsSpan())));
            session1Ticket = req2.request.subscription.ticket;
            session1Sub = req2.request.subscription;
        }
        dev1->CompleteAllSubmissions();
        STRESS_CHECK(dev1->LiveTextureCount() == 0 && dev1->PendingDeferredCount() == 0);

        // Session 2 lifecycle: new session ID, new mountEpoch, new WorldKey, SAME slot 0 & SAME AssetKey!
        {
            auto world2 = MakeUnique<SceneWorld>(alloc, PackWorld(1, 501), alloc);
            STRESS_CHECK(world2 && world2->Initialize());
            auto e2 = STRESS_GET(world2->Spawn({7, 2}, {802, {}}, Transform2D::Translation({50, 60})));
            STRESS_CHECK(world2->Refresh());
            const Rect2 boundsBefore{world2->Tree().Get(e2)->worldMatrix.Apply({0, 0}), {10, 10}};

            auto mgr2 = MakeUnique<AssetManager>(alloc, alloc, Domain{7002, 2, world2->Key()});
            STRESS_CHECK(mgr2 && mgr2->IsValid());
            Hydration hyd2(alloc, *mgr2);
            STRESS_CHECK(hyd2.Rebuild(*dev2));
            ++metrics.deviceRebuilds;

            auto tGood = MakeTexturePayload(alloc, 2, 2, 0x33);
            auto reqGood = STRESS_GET(hyd2.RequestTexture({0x88, AssetType::Texture}, MakeSpec(1, tGood.AsSpan())));
            // Slot 0 reused in new manager, but generation & domain differ!
            STRESS_CHECK(reqGood.request.handle.index == session1Handle.index);
            STRESS_CHECK(reqGood.request.handle.generation != session1Handle.generation);

            // Replay Session 1 tickets -> MUST be rejected!
            STRESS_CHECK(mgr2->Complete(session1Ticket, tGood.AsSpan()).Code() == ErrorCode::StaleLease);
            STRESS_CHECK(mgr2->Fail(session1Ticket, ErrorCode::IOError).Code() == ErrorCode::StaleLease);
            STRESS_CHECK(mgr2->Cancel(session1Sub).Code() == ErrorCode::StaleLease);
            STRESS_CHECK(mgr2->Acquire(session1Handle).Code() == ErrorCode::InvalidHandle);
            STRESS_CHECK(hyd2.Finish(session1Gpu).Code() == ErrorCode::StaleLease);
            metrics.staleCpuRejected += 3;
            ++metrics.staleHandleRejected;
            ++metrics.staleGpuRejected;

            // Single-field forged ticket attacks against live ticket of Session 2:
            const LoadTicket liveTicket = reqGood.request.subscription.ticket;
            LoadTicket forged = liveTicket;
            forged.domain.session += 1;
            STRESS_CHECK(mgr2->Complete(forged, tGood.AsSpan()).Code() == ErrorCode::StaleLease);
            forged = liveTicket;
            forged.domain.mountEpoch += 1;
            STRESS_CHECK(mgr2->Complete(forged, tGood.AsSpan()).Code() == ErrorCode::StaleLease);
            forged = liveTicket;
            forged.domain.world += 1;
            STRESS_CHECK(mgr2->Complete(forged, tGood.AsSpan()).Code() == ErrorCode::StaleLease);
            forged = liveTicket;
            forged.sequence += 1;
            STRESS_CHECK(mgr2->Complete(forged, tGood.AsSpan()).Code() == ErrorCode::StaleLease);
            forged = liveTicket;
            forged.generation += 1;
            STRESS_CHECK(mgr2->Complete(forged, tGood.AsSpan()).Code() == ErrorCode::StaleLease);
            metrics.forgedDomainRejected += 5;

            // Out-of-order A/B/C/D reload chain: issue v2, v3, v4, v5; complete v5, then deliver v1..v4 late!
            PublishBytes(*mgr2, liveTicket, tGood.AsSpan());
            dev2->CompleteAllSubmissions();
            auto up1 = STRESS_GET(hyd2.Upload());
            dev2->CompleteAllSubmissions();
            STRESS_CHECK(hyd2.Finish(up1));
            const rhi::TextureHandle v1Visual = hyd2.Visual();

            LoadTicket staleVersions[4]{};
            for (AssetVersion v = 2; v <= 5; ++v) {
                auto tv = MakeTexturePayload(alloc, 2, 2, uint8_t(0x40 + v));
                auto rv = STRESS_GET(hyd2.RequestTexture({0x88, AssetType::Texture}, MakeSpec(v, tv.AsSpan())));
                staleVersions[v - 2] = rv.request.subscription.ticket;
            }
            auto t5 = MakeTexturePayload(alloc, 2, 2, 0x45);
            PublishBytes(*mgr2, staleVersions[3], t5.AsSpan());
            // Deliver v2, v3, v4 AFTER v5 is published -> all MUST be rejected!
            for (uint32_t k = 0; k < 3; ++k) {
                auto tk = MakeTexturePayload(alloc, 2, 2, uint8_t(0x42 + k));
                STRESS_CHECK(mgr2->Complete(staleVersions[k], tk.AsSpan()).Code() == ErrorCode::StaleLease);
                ++metrics.staleCpuRejected;
            }
            STRESS_CHECK(STRESS_GET(mgr2->Acquire(reqGood.request.handle)).Ticket().version == 5);
            STRESS_CHECK(hyd2.Visual() == v1Visual);

            // Multi-device Rebuild chain while uploads are pending: dev2 -> dev3 -> dev4.
            auto upDev2 = STRESS_GET(hyd2.Upload());
            STRESS_CHECK(hyd2.Rebuild(*dev3));
            ++metrics.deviceRebuilds;
            dev2->CompleteAllSubmissions();
            STRESS_CHECK(dev2->LiveTextureCount() == 0 && dev2->PendingDeferredCount() == 0);
            dev3->CompleteAllSubmissions();
            auto upDev3 = STRESS_GET(hyd2.Upload());
            STRESS_CHECK(hyd2.Finish(upDev2).Code() == ErrorCode::StaleLease);
            ++metrics.staleGpuRejected;

            STRESS_CHECK(hyd2.Rebuild(*dev4));
            ++metrics.deviceRebuilds;
            dev3->CompleteAllSubmissions();
            STRESS_CHECK(dev3->LiveTextureCount() == 0 && dev3->PendingDeferredCount() == 0);
            dev4->CompleteAllSubmissions();
            auto upDev4 = STRESS_GET(hyd2.Upload());
            dev4->CompleteAllSubmissions();
            STRESS_CHECK(hyd2.Finish(upDev2).Code() == ErrorCode::StaleLease);
            STRESS_CHECK(hyd2.Finish(upDev3).Code() == ErrorCode::StaleLease);
            metrics.staleGpuRejected += 2;
            STRESS_CHECK(hyd2.Finish(upDev4));
            STRESS_CHECK(hyd2.Visual().DeviceEpoch() == dev4->GetEpoch());
            STRESS_CHECK(!hyd2.NeedsUpload());

            // Gameplay world remained completely invariant throughout all hydration & rebuilds!
            STRESS_CHECK(!world2->Resolve({7, 1}).IsValid());
            STRESS_CHECK(world2->Resolve({7, 2}) == e2 && world2->Data(e2)->score == 802);
            const Rect2 boundsAfter{world2->Tree().Get(e2)->worldMatrix.Apply({0, 0}), {10, 10}};
            STRESS_CHECK(boundsAfter.position.x == boundsBefore.position.x &&
                         boundsAfter.position.y == boundsBefore.position.y);
        }
        dev4->CompleteAllSubmissions();
        STRESS_CHECK(dev4->LiveTextureCount() == 0 && dev4->LiveBufferCount() == 0 && dev4->PendingDeferredCount() == 0);
    }

    Fold(metrics.switchCycles * 31u + metrics.staleCpuRejected + metrics.staleGpuRejected + metrics.forgedDomainRejected);
    return metrics;
}

// ---------------------------------------------------------------------------
// Scenario 3: Corrupted digest / payload rejection without affecting live assets
// ---------------------------------------------------------------------------
struct Scenario3Metrics {
    uint32_t bitFlipRejects = 0;
    uint32_t digestTamperRejects = 0;
    uint32_t sizeTamperRejects = 0;
    uint32_t magicTamperRejects = 0;
    uint32_t dimOverflowRejects = 0;
    uint32_t budgetOomRejects = 0;
    uint32_t liveIntegrityChecks = 0;
};

Scenario3Metrics RunScenario3Corruption(AllocatorContext alloc) {
    Scenario3Metrics metrics{};
    const Domain domain{303, 1, PackWorld(1, 303)};
    auto managerStorage = MakeUnique<AssetManager>(alloc, alloc, domain);
    STRESS_CHECK(managerStorage && managerStorage->IsValid());
    AssetManager& manager = *managerStorage;

    rhi::DeviceDesc desc{};
    desc.uploadRingBytes = 2048;
    auto devStorage = STRESS_GET(rhi::NullDevice::Create(alloc, desc));
    rhi::NullDevice& device = *devStorage;

    auto worldStorage = MakeUnique<SceneWorld>(alloc, domain.world, alloc);
    STRESS_CHECK(worldStorage && worldStorage->Initialize());
    auto entity = STRESS_GET(worldStorage->Spawn({3, 3}, {333, {}}, Transform2D::Translation({4, 8})));
    STRESS_CHECK(worldStorage->Refresh());

    // 1) Load & publish valid v1 for ALL 6 AssetTypes.
    auto v1Blob = MakeTaggedPayload(alloc, "NBL1", 24, 0x10);
    auto v1Tex = MakeTexturePayload(alloc, 4, 4, 0x20); // 8 + 64 = 72 bytes
    auto v1Scene = MakeTaggedPayload(alloc, "NSC1", 28, 0x30);
    auto v1Script = MakeTaggedPayload(alloc, "NSR1", 32, 0x40);
    auto v1UiDoc = MakeTaggedPayload(alloc, "NUI1", 20, 0x50);
    auto v1UiStyle = MakeTaggedPayload(alloc, "NUS1", 16, 0x60);

    const AssetKey kBlobKey{0x3001, AssetType::Blob};
    const AssetKey kTexKey{0x3002, AssetType::Texture};
    const AssetKey kSceneKey{0x3003, AssetType::Scene};
    const AssetKey kScriptKey{0x3004, AssetType::Script};
    const AssetKey kUiDocKey{0x3005, AssetType::UIDocument};
    const AssetKey kUiStyleKey{0x3006, AssetType::UIStyle};

    auto rBlob = STRESS_GET(manager.Load<Blob>(kBlobKey, MakeSpec(1, v1Blob.AsSpan())));
    PublishBytes(manager, rBlob.subscription.ticket, v1Blob.AsSpan());
    auto rScene = STRESS_GET(manager.Load<Scene>(kSceneKey, MakeSpec(1, v1Scene.AsSpan())));
    PublishBytes(manager, rScene.subscription.ticket, v1Scene.AsSpan());
    auto rScript = STRESS_GET(manager.Load<Script>(kScriptKey, MakeSpec(1, v1Script.AsSpan())));
    PublishBytes(manager, rScript.subscription.ticket, v1Script.AsSpan());
    auto rUiDoc = STRESS_GET(manager.Load<UIDocument>(kUiDocKey, MakeSpec(1, v1UiDoc.AsSpan())));
    PublishBytes(manager, rUiDoc.subscription.ticket, v1UiDoc.AsSpan());
    auto rUiStyle = STRESS_GET(manager.Load<UIStyle>(kUiStyleKey, MakeSpec(1, v1UiStyle.AsSpan())));
    PublishBytes(manager, rUiStyle.subscription.ticket, v1UiStyle.AsSpan());

    // Hydrate v1 4x4 texture onto device so we also prove live GPU visual is unaffected!
    Hydration hyd(alloc, manager);
    STRESS_CHECK(hyd.Rebuild(device));
    auto rTex = STRESS_GET(hyd.RequestTexture(kTexKey, MakeSpec(1, v1Tex.AsSpan())));
    PublishBytes(manager, rTex.request.subscription.ticket, v1Tex.AsSpan());
    device.CompleteAllSubmissions();
    auto upV1 = STRESS_GET(hyd.Upload());
    device.CompleteAllSubmissions();
    STRESS_CHECK(hyd.Finish(upV1));
    const rhi::TextureHandle liveVisualV1 = hyd.Visual();
    STRESS_CHECK(STRESS_GET(device.GetTextureDesc(liveVisualV1)).extent.width == 4);
    STRESS_CHECK(STRESS_GET(device.GetTextureDesc(liveVisualV1)).extent.height == 4);

    // Hold pre-existing live ReadLeases for all 6 assets!
    ReadLease heldBlob = STRESS_GET(manager.Acquire(rBlob.handle));
    ReadLease heldTex = STRESS_GET(manager.Acquire(rTex.request.handle));
    ReadLease heldScene = STRESS_GET(manager.Acquire(rScene.handle));
    ReadLease heldScript = STRESS_GET(manager.Acquire(rScript.handle));
    ReadLease heldUiDoc = STRESS_GET(manager.Acquire(rUiDoc.handle));
    ReadLease heldUiStyle = STRESS_GET(manager.Acquire(rUiStyle.handle));

    auto verifyAllLiveIntact = [&](AssetHandle<Texture> texH, ErrorCode expectedTexErr, bool checkTexErr) {
        STRESS_CHECK(manager.PendingBytes() == 0);
        STRESS_CHECK(BytesEqual(STRESS_GET(manager.Acquire(rBlob.handle)).Bytes(), v1Blob.AsSpan()));
        STRESS_CHECK(BytesEqual(STRESS_GET(manager.Acquire(texH)).Bytes(), v1Tex.AsSpan()));
        STRESS_CHECK(BytesEqual(STRESS_GET(manager.Acquire(rScene.handle)).Bytes(), v1Scene.AsSpan()));
        STRESS_CHECK(BytesEqual(STRESS_GET(manager.Acquire(rScript.handle)).Bytes(), v1Script.AsSpan()));
        STRESS_CHECK(BytesEqual(STRESS_GET(manager.Acquire(rUiDoc.handle)).Bytes(), v1UiDoc.AsSpan()));
        STRESS_CHECK(BytesEqual(STRESS_GET(manager.Acquire(rUiStyle.handle)).Bytes(), v1UiStyle.AsSpan()));

        STRESS_CHECK(BytesEqual(heldBlob.Bytes(), v1Blob.AsSpan()));
        STRESS_CHECK(BytesEqual(heldTex.Bytes(), v1Tex.AsSpan()));
        STRESS_CHECK(BytesEqual(heldScene.Bytes(), v1Scene.AsSpan()));
        STRESS_CHECK(BytesEqual(heldScript.Bytes(), v1Script.AsSpan()));
        STRESS_CHECK(BytesEqual(heldUiDoc.Bytes(), v1UiDoc.AsSpan()));
        STRESS_CHECK(BytesEqual(heldUiStyle.Bytes(), v1UiStyle.AsSpan()));

        auto texStatus = STRESS_GET(manager.Inspect(texH));
        STRESS_CHECK(texStatus.state == State::Loaded && texStatus.published == 1 && !texStatus.queued);
        if (checkTexErr) {
            STRESS_CHECK(texStatus.lastError == expectedTexErr);
        }
        STRESS_CHECK(hyd.Visual() == liveVisualV1);
        STRESS_CHECK(STRESS_GET(device.GetTextureDesc(liveVisualV1)).extent.width == 4);
        STRESS_CHECK(worldStorage->Data(entity)->score == 333);
        ++metrics.liveIntegrityChecks;
    };

    AssetVersion nextVer = 2;

    // 2) Single-bit flip at EVERY byte offset of the 72-byte 4x4 Texture (with valid v2 digest)!
    auto validTexCandidate = MakeTexturePayload(alloc, 4, 4, 0x99);
    for (size_t offset = 0; offset < validTexCandidate.Size(); ++offset) {
        const AssetVersion v = nextVer++;
        auto req = STRESS_GET(manager.Load<Texture>(kTexKey, MakeSpec(v, validTexCandidate.AsSpan())));
        Array<uint8_t> corrupted(alloc);
        STRESS_CHECK(corrupted.Reserve(validTexCandidate.Size()));
        for (size_t i = 0; i < validTexCandidate.Size(); ++i) {
            uint8_t b = validTexCandidate.Data()[i];
            if (i == offset) {
                b ^= uint8_t(1u << (offset & 7u));
            }
            STRESS_CHECK(corrupted.TryPushBack(b));
        }
        STRESS_CHECK(manager.Complete(req.subscription.ticket, corrupted.AsSpan()).Code() == ErrorCode::IncompatibleContent);
        STRESS_CHECK(manager.Publish(req.subscription.ticket).Code() == ErrorCode::StaleLease);
        ++metrics.bitFlipRejects;
        if (offset % 12 == 0 || offset == validTexCandidate.Size() - 1) {
            verifyAllLiveIntact(rTex.request.handle, ErrorCode::IncompatibleContent, true);
        }
    }

    // 3) Single-bit flips across Blob, Scene, Script, UIDocument, UIStyle.
    auto flipNonTex = [&]<class T>(AssetKey key, AssetHandle<T> handle, Span<const uint8_t> goodV1, const char magic[4]) {
        auto goodCand = MakeTaggedPayload(alloc, magic, goodV1.Size() - 4, 0xBB);
        for (size_t off = 0; off < goodCand.Size(); off += 3) {
            const AssetVersion v = nextVer++;
            auto req = STRESS_GET(manager.Load<T>(key, MakeSpec(v, goodCand.AsSpan())));
            Array<uint8_t> bad(alloc);
            STRESS_CHECK(bad.Reserve(goodCand.Size()));
            for (size_t i = 0; i < goodCand.Size(); ++i) {
                STRESS_CHECK(bad.TryPushBack(i == off ? uint8_t(goodCand.Data()[i] ^ 0x81u) : goodCand.Data()[i]));
            }
            STRESS_CHECK(manager.Complete(req.subscription.ticket, bad.AsSpan()).Code() == ErrorCode::IncompatibleContent);
            STRESS_CHECK(manager.Publish(req.subscription.ticket).Code() == ErrorCode::StaleLease);
            auto st = STRESS_GET(manager.Inspect(handle));
            STRESS_CHECK(st.state == State::Loaded && st.published == 1 && st.lastError == ErrorCode::IncompatibleContent);
            STRESS_CHECK(BytesEqual(STRESS_GET(manager.Acquire(handle)).Bytes(), goodV1));
            ++metrics.bitFlipRejects;
        }
    };
    flipNonTex(kBlobKey, rBlob.handle, v1Blob.AsSpan(), "NBL1");
    flipNonTex(kSceneKey, rScene.handle, v1Scene.AsSpan(), "NSC1");
    flipNonTex(kScriptKey, rScript.handle, v1Script.AsSpan(), "NSR1");
    flipNonTex(kUiDocKey, rUiDoc.handle, v1UiDoc.AsSpan(), "NUI1");
    flipNonTex(kUiStyleKey, rUiStyle.handle, v1UiStyle.AsSpan(), "NUS1");

    // 4) Digest-only tampering (valid payload, mutated FNV-1a64 digest).
    const uint64_t digestMasks[] = {1ull, 0x8000000000000000ull, 0x00ff00ff00ff00ffull, UINT64_MAX};
    for (uint64_t mask : digestMasks) {
        Content badDigest = MakeSpec(nextVer++, validTexCandidate.AsSpan());
        badDigest.digest ^= mask;
        auto req = STRESS_GET(manager.Load<Texture>(kTexKey, badDigest));
        STRESS_CHECK(manager.Complete(req.subscription.ticket, validTexCandidate.AsSpan()).Code() ==
                     ErrorCode::IncompatibleContent);
        STRESS_CHECK(manager.Publish(req.subscription.ticket).Code() == ErrorCode::StaleLease);
        ++metrics.digestTamperRejects;
        verifyAllLiveIntact(rTex.request.handle, ErrorCode::IncompatibleContent, true);
    }

    // 5) Size tampering (empty, 1-byte, header-only 4-byte, size-1 truncation, size+1 trailing byte).
    {
        auto goodCand = MakeTaggedPayload(alloc, "NBL1", 24, 0xCC);
        const size_t badSizes[] = {0, 1, 4, goodCand.Size() - 1};
        for (size_t sz : badSizes) {
            auto req = STRESS_GET(manager.Load<Blob>(kBlobKey, MakeSpec(nextVer++, goodCand.AsSpan())));
            Span<const uint8_t> slice = sz == 0 ? Span<const uint8_t>{} : Span<const uint8_t>{goodCand.Data(), sz};
            STRESS_CHECK(manager.Complete(req.subscription.ticket, slice).Code() == ErrorCode::IncompatibleContent);
            STRESS_CHECK(manager.Publish(req.subscription.ticket).Code() == ErrorCode::StaleLease);
            ++metrics.sizeTamperRejects;
        }
        // Oversized (+1 byte)
        auto over = MakeTaggedPayload(alloc, "NBL1", 25, 0xCC);
        auto reqOver = STRESS_GET(manager.Load<Blob>(kBlobKey, MakeSpec(nextVer++, goodCand.AsSpan())));
        STRESS_CHECK(manager.Complete(reqOver.subscription.ticket, over.AsSpan()).Code() == ErrorCode::IncompatibleContent);
        ++metrics.sizeTamperRejects;

        // 4-byte header-only with MATCHING digest (must still fail Valid() because body must be non-empty!)
        const uint8_t hdrOnly[4] = {'N', 'B', 'L', '1'};
        auto reqHdr = STRESS_GET(manager.Load<Blob>(kBlobKey, MakeSpec(nextVer++, {hdrOnly, 4})));
        STRESS_CHECK(manager.Complete(reqHdr.subscription.ticket, {hdrOnly, 4}).Code() == ErrorCode::IncompatibleContent);
        ++metrics.sizeTamperRejects;
    }

    // 6) Wrong magic header with MATCHING recomputed digest across all 6 asset types!
    {
        auto badBlob = MakeTaggedPayload(alloc, "XBL1", 24, 0x11);
        auto r1 = STRESS_GET(manager.Load<Blob>(kBlobKey, MakeSpec(nextVer++, badBlob.AsSpan())));
        STRESS_CHECK(manager.Complete(r1.subscription.ticket, badBlob.AsSpan()).Code() == ErrorCode::IncompatibleContent);

        auto badScene = MakeTaggedPayload(alloc, "NSC2", 24, 0x12);
        auto r2 = STRESS_GET(manager.Load<Scene>(kSceneKey, MakeSpec(nextVer++, badScene.AsSpan())));
        STRESS_CHECK(manager.Complete(r2.subscription.ticket, badScene.AsSpan()).Code() == ErrorCode::IncompatibleContent);

        auto badScript = MakeTaggedPayload(alloc, "NSR0", 24, 0x13);
        auto r3 = STRESS_GET(manager.Load<Script>(kScriptKey, MakeSpec(nextVer++, badScript.AsSpan())));
        STRESS_CHECK(manager.Complete(r3.subscription.ticket, badScript.AsSpan()).Code() == ErrorCode::IncompatibleContent);

        auto badUiDoc = MakeTaggedPayload(alloc, "NUI9", 24, 0x14);
        auto r4 = STRESS_GET(manager.Load<UIDocument>(kUiDocKey, MakeSpec(nextVer++, badUiDoc.AsSpan())));
        STRESS_CHECK(manager.Complete(r4.subscription.ticket, badUiDoc.AsSpan()).Code() == ErrorCode::IncompatibleContent);

        auto badUiStyle = MakeTaggedPayload(alloc, "NUS9", 24, 0x15);
        auto r5 = STRESS_GET(manager.Load<UIStyle>(kUiStyleKey, MakeSpec(nextVer++, badUiStyle.AsSpan())));
        STRESS_CHECK(manager.Complete(r5.subscription.ticket, badUiStyle.AsSpan()).Code() == ErrorCode::IncompatibleContent);

        auto badTex = MakeTexturePayload(alloc, 2, 2, 0x16);
        badTex.Data()[3] = '2'; // NRG2
        auto r6 = STRESS_GET(manager.Load<Texture>(kTexKey, MakeSpec(nextVer++, badTex.AsSpan())));
        STRESS_CHECK(manager.Complete(r6.subscription.ticket, badTex.AsSpan()).Code() == ErrorCode::IncompatibleContent);

        metrics.magicTamperRejects += 6;
        verifyAllLiveIntact(rTex.request.handle, ErrorCode::IncompatibleContent, true);
    }

    // 7) Texture dimension / pixel-count overflow traps with MATCHING recomputed FNV-1a64 digest!
    struct BadDim {
        uint16_t w;
        uint16_t h;
        size_t payloadBytes;
    };
    const BadDim badDims[] = {
        {0, 4, 8},
        {4, 0, 8},
        {0, 0, 8},
        {4097, 1, 8 + 4097 * 4},
        {1, 4097, 8 + 4097 * 4},
        {65535, 65535, 24}, // uint32 overflow trap if computed without 64-bit math
        {2, 2, 72},         // declares 2x2 (24B) but supplies 72B
        {4, 4, 24},         // declares 4x4 (72B) but supplies 24B
    };
    for (const auto& bd : badDims) {
        Array<uint8_t> crafted(alloc);
        STRESS_CHECK(crafted.Reserve(bd.payloadBytes));
        const uint8_t hdr[8] = {'N',
                                'R',
                                'G',
                                '1',
                                uint8_t(bd.w & 0xffu),
                                uint8_t((bd.w >> 8) & 0xffu),
                                uint8_t(bd.h & 0xffu),
                                uint8_t((bd.h >> 8) & 0xffu)};
        for (uint8_t b : hdr) {
            STRESS_CHECK(crafted.TryPushBack(b));
        }
        for (size_t i = 8; i < bd.payloadBytes; ++i) {
            STRESS_CHECK(crafted.TryPushBack(uint8_t(i & 0xffu)));
        }
        auto req = STRESS_GET(manager.Load<Texture>(kTexKey, MakeSpec(nextVer++, crafted.AsSpan())));
        STRESS_CHECK(manager.Complete(req.subscription.ticket, crafted.AsSpan()).Code() == ErrorCode::IncompatibleContent);
        STRESS_CHECK(manager.Publish(req.subscription.ticket).Code() == ErrorCode::StaleLease);
        ++metrics.dimOverflowRejects;
        verifyAllLiveIntact(rTex.request.handle, ErrorCode::IncompatibleContent, true);
    }

    // 8) Pending candidate byte budget overflow & null-allocator OOM rejection.
    {
        Limits tight{};
        tight.pendingBytes = 32;
        auto tightMgr = MakeUnique<AssetManager>(alloc, alloc, Domain{304, 1, PackWorld(1, 304)}, ReadSource{}, tight);
        STRESS_CHECK(tightMgr && tightMgr->IsValid());
        auto smallV1 = MakeTaggedPayload(alloc, "NBL1", 12, 0x01); // 16 bytes -> fits
        auto rSmall = STRESS_GET(tightMgr->Load<Blob>(kBlobKey, MakeSpec(1, smallV1.AsSpan())));
        PublishBytes(*tightMgr, rSmall.subscription.ticket, smallV1.AsSpan());

        auto tooBigV2 = MakeTaggedPayload(alloc, "NBL1", 60, 0x02); // 64 bytes > 32 pendingBytes
        auto rBig = STRESS_GET(tightMgr->Load<Blob>(kBlobKey, MakeSpec(2, tooBigV2.AsSpan())));
        STRESS_CHECK(tightMgr->Complete(rBig.subscription.ticket, tooBigV2.AsSpan()).Code() == ErrorCode::OutOfCapacity);
        STRESS_CHECK(tightMgr->PendingBytes() == 0);
        STRESS_CHECK(BytesEqual(STRESS_GET(tightMgr->Acquire(rSmall.handle)).Bytes(), smallV1.AsSpan()));

        AssetManager noAlloc({}, Domain{305, 1, PackWorld(1, 305)});
        STRESS_CHECK(!noAlloc.IsValid());
        STRESS_CHECK(noAlloc.Load<Blob>(kBlobKey, MakeSpec(1, smallV1.AsSpan())).Code() == ErrorCode::OutOfMemory);
        metrics.budgetOomRejects += 2;
    }

    // 9) First-load corruption on brand-new Texture slot keeps 1x1 magenta placeholder and recovers on valid retry!
    {
        Hydration freshHyd(alloc, manager);
        STRESS_CHECK(freshHyd.Rebuild(device));
        const AssetKey freshKey{0x3099, AssetType::Texture};
        auto goodFresh = MakeTexturePayload(alloc, 2, 2, 0xEE);
        auto badFresh = MakeTexturePayload(alloc, 2, 2, 0xEF); // digest mismatch vs goodFresh
        auto firstReq = STRESS_GET(freshHyd.RequestTexture(freshKey, MakeSpec(1, goodFresh.AsSpan())));
        const rhi::TextureHandle ph = firstReq.visual;
        STRESS_CHECK(STRESS_GET(device.GetTextureDesc(ph)).extent.width == 1);
        STRESS_CHECK(manager.Complete(firstReq.request.subscription.ticket, badFresh.AsSpan()).Code() ==
                     ErrorCode::IncompatibleContent);
        auto stFail = STRESS_GET(manager.Inspect(firstReq.request.handle));
        STRESS_CHECK(stFail.state == State::Failed && stFail.published == 0 && freshHyd.Visual() == ph);
        // Valid retry succeeds cleanly!
        auto retryReq = STRESS_GET(freshHyd.RequestTexture(freshKey, MakeSpec(1, goodFresh.AsSpan())));
        PublishBytes(manager, retryReq.request.subscription.ticket, goodFresh.AsSpan());
        device.CompleteAllSubmissions();
        auto upFresh = STRESS_GET(freshHyd.Upload());
        device.CompleteAllSubmissions();
        STRESS_CHECK(freshHyd.Finish(upFresh));
        STRESS_CHECK(freshHyd.Visual() != ph);
        STRESS_CHECK(STRESS_GET(device.GetTextureDesc(freshHyd.Visual())).extent.width == 2);
    }

    // 10) After entire corruption assault, valid v_good upgrade succeeds cleanly on the live hydrated Texture!
    {
        auto vGoodTex = MakeTexturePayload(alloc, 2, 2, 0xDD);
        const AssetVersion goodVer = nextVer++;
        auto upgradeReq = STRESS_GET(hyd.RequestTexture(kTexKey, MakeSpec(goodVer, vGoodTex.AsSpan())));
        STRESS_CHECK(upgradeReq.visual == liveVisualV1);
        PublishBytes(manager, upgradeReq.request.subscription.ticket, vGoodTex.AsSpan());
        device.CompleteAllSubmissions();
        auto upV2 = STRESS_GET(hyd.Upload());
        device.CompleteAllSubmissions();
        STRESS_CHECK(hyd.Finish(upV2));
        STRESS_CHECK(hyd.Visual() != liveVisualV1);
        STRESS_CHECK(STRESS_GET(device.GetTextureDesc(hyd.Visual())).extent.width == 2);
        STRESS_CHECK(STRESS_GET(manager.Acquire(rTex.request.handle)).Ticket().version == goodVer);
        // Old heldTex lease STILL has v1 4x4 bytes untouched!
        STRESS_CHECK(BytesEqual(heldTex.Bytes(), v1Tex.AsSpan()));
    }

    heldBlob = {};
    heldTex = {};
    heldScene = {};
    heldScript = {};
    heldUiDoc = {};
    heldUiStyle = {};
    device.CompleteAllSubmissions();

    Fold(metrics.bitFlipRejects + metrics.digestTamperRejects + metrics.sizeTamperRejects + metrics.magicTamperRejects +
         metrics.dimOverflowRejects + metrics.budgetOomRejects);
    return metrics;
}

// ---------------------------------------------------------------------------
// Round 12 Additions:
//   - Round 9 TextureHydrator active view / reader-lease / fence / retired-CPU
//     teardown & healthy-device detach guards (commits 8aab38a & cdf09ab)
//   - Corrupt NRG1 / NBL1 / NAT2 / NPF1 rejection across AssetManager &
//     TextureHydrator without polluting live assets
//   - Point-by-point N-th OOM rollback sweep on AssetManager & TextureHydrator
//     with strict 0-leak verification
// ---------------------------------------------------------------------------
class StressFailingAllocator final : public IAllocator {
public:
    StressFailingAllocator() noexcept = default;
    ~StressFailingAllocator() override = default;

    [[nodiscard]] uint64_t InstanceId() const noexcept override {
        return m_heap.InstanceId();
    }

    [[nodiscard]] void* Allocate(size_t bytes, size_t alignment) noexcept override {
        ++m_attempts;
        if (m_failAll || (m_failOnAttempt != 0u && m_attempts == m_failOnAttempt)) {
            ++m_failures;
            return nullptr;
        }
        return m_heap.Allocate(bytes, alignment);
    }

    [[nodiscard]] bool Deallocate(void* ptr, size_t bytes, size_t alignment) noexcept override {
        return m_heap.Deallocate(ptr, bytes, alignment);
    }

    void FailOnAttempt(uint64_t attempt) noexcept {
        m_failOnAttempt = attempt;
    }
    void FailNext() noexcept {
        FailOnAttempt(m_attempts + 1u);
    }
    void FailAll() noexcept {
        m_failAll = true;
    }
    void AllowAll() noexcept {
        m_failAll = false;
        m_failOnAttempt = 0u;
    }
    void ResetCounters() noexcept {
        m_attempts = 0u;
        m_failures = 0u;
    }
    [[nodiscard]] uint64_t Attempts() const noexcept {
        return m_attempts;
    }
    [[nodiscard]] uint64_t Failures() const noexcept {
        return m_failures;
    }
    [[nodiscard]] uint64_t ActiveCount() const noexcept {
        return m_heap.ActiveCount();
    }
    [[nodiscard]] uint64_t ActiveBytes() const noexcept {
        return m_heap.ActiveBytes();
    }
    [[nodiscard]] bool IsClean() const noexcept {
        return m_heap.ActiveCount() == 0u && m_heap.ActiveBytes() == 0u &&
               m_heap.InvalidDeallocationCount() == 0u && m_heap.CrossContextDeallocationCount() == 0u;
    }
    [[nodiscard]] AllocatorContext Context() noexcept {
        return MakeAllocatorContext(*this);
    }

private:
    HeapAllocator m_heap;
    uint64_t m_attempts = 0u;
    uint64_t m_failures = 0u;
    uint64_t m_failOnAttempt = 0u;
    bool m_failAll = false;
};

void PushU16Le(Array<uint8_t>& out, uint16_t v) {
    STRESS_CHECK(out.TryPushBack(uint8_t(v & 0xffu)));
    STRESS_CHECK(out.TryPushBack(uint8_t((v >> 8u) & 0xffu)));
}

void PushU32Le(Array<uint8_t>& out, uint32_t v) {
    for (unsigned i = 0u; i < 4u; ++i) {
        STRESS_CHECK(out.TryPushBack(uint8_t((v >> (8u * i)) & 0xffu)));
    }
}

void PushU64Le(Array<uint8_t>& out, uint64_t v) {
    for (unsigned i = 0u; i < 8u; ++i) {
        STRESS_CHECK(out.TryPushBack(uint8_t((v >> (8u * i)) & 0xffu)));
    }
}

void WriteU16LeAt(Array<uint8_t>& buf, size_t off, uint16_t v) {
    buf.Data()[off + 0u] = uint8_t(v & 0xffu);
    buf.Data()[off + 1u] = uint8_t((v >> 8u) & 0xffu);
}

void WriteU32LeAt(Array<uint8_t>& buf, size_t off, uint32_t v) {
    for (unsigned i = 0u; i < 4u; ++i) {
        buf.Data()[off + i] = uint8_t((v >> (8u * i)) & 0xffu);
    }
}

void WriteU64LeAt(Array<uint8_t>& buf, size_t off, uint64_t v) {
    for (unsigned i = 0u; i < 8u; ++i) {
        buf.Data()[off + i] = uint8_t((v >> (8u * i)) & 0xffu);
    }
}

Array<uint8_t> MakeValidNat2TwoPage(AllocatorContext alloc, uint8_t seed) {
    // 2 pages: page 0 = 8x8 (256B), page 1 = 10x10 (400B).
    // 2 tiles: tile 0 (guid=1, page 0, (1,1,2,2)), tile 1 (guid=2, page 1, (2,2,3,3)).
    const uint32_t page0Bytes = 8u * 8u * 4u;
    const uint32_t page1Bytes = 10u * 10u * 4u;
    const uint32_t pixelStart = 20u + 2u * 16u + 2u * 20u; // 92
    const size_t total = size_t(pixelStart) + page0Bytes + page1Bytes;
    Array<uint8_t> out(alloc);
    STRESS_CHECK(out.Reserve(total));
    const uint8_t magic[4] = {'N', 'A', 'T', '2'};
    for (uint8_t b : magic) {
        STRESS_CHECK(out.TryPushBack(b));
    }
    PushU32Le(out, 3u); // flags: premultiplied + extruded
    PushU32Le(out, 2u); // pageCount
    PushU32Le(out, 2u); // tileCount
    PushU32Le(out, 0u); // reserved
    // Page 0 desc
    PushU16Le(out, 8u);
    PushU16Le(out, 8u);
    PushU32Le(out, pixelStart);
    PushU32Le(out, page0Bytes);
    PushU32Le(out, 0u);
    // Page 1 desc
    PushU16Le(out, 10u);
    PushU16Le(out, 10u);
    PushU32Le(out, pixelStart + page0Bytes);
    PushU32Le(out, page1Bytes);
    PushU32Le(out, 0u);
    // Tile 0 (page 0)
    PushU64Le(out, 1ull);
    PushU16Le(out, 1u);
    PushU16Le(out, 1u);
    PushU16Le(out, 2u);
    PushU16Le(out, 2u);
    PushU16Le(out, 0u);
    PushU16Le(out, 0u);
    // Tile 1 (page 1)
    PushU64Le(out, 2ull);
    PushU16Le(out, 2u);
    PushU16Le(out, 2u);
    PushU16Le(out, 3u);
    PushU16Le(out, 3u);
    PushU16Le(out, 1u);
    PushU16Le(out, 0u);
    for (uint32_t i = 0u; i < page0Bytes + page1Bytes; ++i) {
        STRESS_CHECK(out.TryPushBack(uint8_t((seed + i * 13u) & 0xffu)));
    }
    return out;
}

Array<uint8_t> MakeValidNpf1(AllocatorContext alloc, uint64_t baseGuid) {
    // 2 fields: field 10 (Integer = 42), field 20 (Text = "ok", overridden if baseGuid != 0).
    Array<uint8_t> out(alloc);
    STRESS_CHECK(out.Reserve(20u + (14u + 8u) + (14u + 2u)));
    const uint8_t magic[4] = {'N', 'P', 'F', '1'};
    for (uint8_t b : magic) {
        STRESS_CHECK(out.TryPushBack(b));
    }
    PushU64Le(out, baseGuid);
    PushU32Le(out, 1u); // version
    PushU32Le(out, 2u); // count
    // Field 1: Integer (tag 2, len 8)
    PushU64Le(out, 10ull);
    STRESS_CHECK(out.TryPushBack(2u));
    STRESS_CHECK(out.TryPushBack(0u));
    PushU32Le(out, 8u);
    PushU64Le(out, 42ull);
    // Field 2: Text (tag 4, len 2)
    PushU64Le(out, 20ull);
    STRESS_CHECK(out.TryPushBack(4u));
    STRESS_CHECK(out.TryPushBack(baseGuid != 0u ? 1u : 0u));
    PushU32Le(out, 2u);
    STRESS_CHECK(out.TryPushBack(uint8_t('o')));
    STRESS_CHECK(out.TryPushBack(uint8_t('k')));
    return out;
}

Array<uint8_t> CloneBytes(AllocatorContext alloc, Span<const uint8_t> src) {
    Array<uint8_t> copy(alloc);
    STRESS_CHECK(copy.Reserve(src.Size()));
    for (size_t i = 0u; i < src.Size(); ++i) {
        STRESS_CHECK(copy.TryPushBack(src[i]));
    }
    return copy;
}

rhi::SubmissionToken SubmitPendingFence(rhi::NullDevice& device, AllocatorContext alloc) {
    rhi::CommandEncoder enc;
    STRESS_CHECK(enc.Initialize(device, alloc));
    auto cmd = STRESS_GET(enc.Finish());
    return STRESS_GET(device.Submit(cmd));
}

struct Round9HydratorMetrics {
    uint32_t detachGuardsChecked = 0;
    uint32_t viewRetireHandoffs = 0;
    uint32_t corruptFormatRejects = 0;
    uint32_t oomSweepsPassed = 0;
};

Round9HydratorMetrics RunRound9HydratorAndOomStress(AllocatorContext alloc) {
    Round9HydratorMetrics metrics{};

    // -----------------------------------------------------------------------
    // Part A: Round 9 TextureHydrator active reader-lease, GPU fence,
    //         external retired CPU ReadLease, and external TextureView
    //         teardown / healthy-device detach guards (8aab38a & cdf09ab)
    // -----------------------------------------------------------------------
    {
        rhi::DeviceDesc desc{};
        desc.uploadRingBytes = 4096u;
        auto dev1Storage = STRESS_GET(rhi::NullDevice::Create(alloc, desc));
        auto dev2Storage = STRESS_GET(rhi::NullDevice::Create(alloc, desc));
        rhi::NullDevice& dev1 = *dev1Storage;
        rhi::NullDevice& dev2 = *dev2Storage;

        auto mgrStorage = MakeUnique<AssetManager>(alloc, alloc, Domain{901, 1, PackWorld(1, 901)});
        STRESS_CHECK(mgrStorage && mgrStorage->IsValid());
        AssetManager& mgr = *mgrStorage;

        const AssetKey kTex{0x9101, AssetType::Texture};
        auto texV1 = MakeTexturePayload(alloc, 4, 4, 0x11);
        auto texV2 = MakeTexturePayload(alloc, 4, 4, 0x22);
        auto texV3 = MakeTexturePayload(alloc, 2, 2, 0x33);
        auto texV4 = MakeTexturePayload(alloc, 2, 2, 0x44);

        // A1. Active reader-lease gate blocks immediate GPU destruction AND blocks healthy Rebuild(dev2).
        {
            TextureHydrator hyd(alloc, mgr);
            STRESS_CHECK(hyd.Rebuild(dev1));
            auto req1 = STRESS_GET(hyd.RequestTexture(kTex, MakeSpec(1, texV1.AsSpan())));
            PublishBytes(mgr, req1.request.subscription.ticket, texV1.AsSpan());
            dev1.CompleteAllSubmissions();
            auto up1 = STRESS_GET(hyd.Upload(kTex));
            dev1.CompleteAllSubmissions();
            STRESS_CHECK(hyd.Finish(up1));
            const rhi::TextureHandle v1Gpu = hyd.Visual(kTex).texture;
            STRESS_CHECK(v1Gpu.IsValid() && dev1.GetTextureDesc(v1Gpu).IsOk());

            hyd.AcquireReaderLease();
            STRESS_CHECK(hyd.ActiveReaderLeaseCount() == 1u);

            auto req2 = STRESS_GET(hyd.RequestTexture(kTex, MakeSpec(2, texV2.AsSpan())));
            PublishBytes(mgr, req2.request.subscription.ticket, texV2.AsSpan());
            auto up2 = STRESS_GET(hyd.Upload(kTex));
            dev1.CompleteAllSubmissions();
            STRESS_CHECK(hyd.Finish(up2));
            const rhi::TextureHandle v2Gpu = hyd.Visual(kTex).texture;
            STRESS_CHECK(v2Gpu.IsValid() && v2Gpu != v1Gpu);

            // v1Gpu MUST remain alive on dev1 while reader lease is active.
            STRESS_CHECK(hyd.PendingRetiredCount() == 1u);
            STRESS_CHECK(hyd.PendingRetiredBytes() == 4u * 4u * 4u);
            STRESS_CHECK(dev1.GetTextureDesc(v1Gpu).IsOk());
            STRESS_CHECK(hyd.DrainRetired().IsOk());
            STRESS_CHECK(hyd.PendingRetiredCount() == 1u);

            // Healthy-device Rebuild(dev2) MUST fail while reader lease is held and leave dev2 untouched.
            STRESS_CHECK(hyd.Rebuild(dev2).Code() == ErrorCode::InvalidState);
            STRESS_CHECK(hyd.Visual(kTex).texture == v2Gpu);
            STRESS_CHECK(dev2.LiveTextureCount() == 0u && dev2.LiveTextureViewCount() == 0u);
            ++metrics.detachGuardsChecked;

            // Releasing reader lease drains retired v1Gpu and unblocks Rebuild(dev2).
            hyd.ReleaseReaderLease();
            STRESS_CHECK(hyd.ActiveReaderLeaseCount() == 0u);
            STRESS_CHECK(hyd.PendingRetiredCount() == 0u && hyd.PendingRetiredBytes() == 0u);
            STRESS_CHECK(!dev1.GetTextureDesc(v1Gpu).IsOk());

            // A2. Pending GPU fence gate in Finish(up, retireFence) blocks DrainRetired and Rebuild(dev2).
            auto req3 = STRESS_GET(hyd.RequestTexture(kTex, MakeSpec(3, texV3.AsSpan())));
            PublishBytes(mgr, req3.request.subscription.ticket, texV3.AsSpan());
            auto up3 = STRESS_GET(hyd.Upload(kTex));
            const rhi::SubmissionToken retireFence = SubmitPendingFence(dev1, alloc);
            dev1.CompleteSubmissionsUpTo(up3.gpu.value);
            STRESS_CHECK(dev1.IsComplete(up3.gpu) && !dev1.IsComplete(retireFence));
            STRESS_CHECK(hyd.Finish(up3, retireFence));
            const rhi::TextureHandle v3Gpu = hyd.Visual(kTex).texture;
            STRESS_CHECK(v3Gpu.IsValid() && v3Gpu != v2Gpu);

            // v2Gpu must remain alive while retireFence is incomplete, blocking healthy Rebuild(dev2).
            STRESS_CHECK(hyd.PendingRetiredCount() == 1u);
            STRESS_CHECK(hyd.PendingRetiredBytes() == 4u * 4u * 4u);
            STRESS_CHECK(dev1.GetTextureDesc(v2Gpu).IsOk());
            STRESS_CHECK(hyd.Rebuild(dev2).Code() == ErrorCode::InvalidState);
            STRESS_CHECK(dev2.LiveTextureCount() == 0u);
            ++metrics.detachGuardsChecked;

            dev1.CompleteSubmissionsUpTo(retireFence.value);
            STRESS_CHECK(hyd.DrainRetired().IsOk());
            STRESS_CHECK(hyd.PendingRetiredCount() == 0u && hyd.PendingRetiredBytes() == 0u);
            STRESS_CHECK(!dev1.GetTextureDesc(v2Gpu).IsOk());

            // A3. External retired CPU ReadLease pinning: both live-slot Rebuild guard and Upload/Cancel deferral.
            ReadLease extCpuV3 = STRESS_GET(mgr.Acquire(req3.request.handle));
            auto req4Cpu = STRESS_GET(mgr.Load<Texture>(kTex, MakeSpec(4, texV4.AsSpan())));
            PublishBytes(mgr, req4Cpu.subscription.ticket, texV4.AsSpan());
            STRESS_CHECK(mgr.InspectMemory().retiredLeaseBytes >= texV3.Size());

            // Live slot's displayed visual (v3) is now pinned by extCpuV3 -> healthy Rebuild(dev2) MUST fail!
            STRESS_CHECK(hyd.Rebuild(dev2).Code() == ErrorCode::InvalidState);
            STRESS_CHECK(hyd.Visual(kTex).texture == v3Gpu);
            STRESS_CHECK(dev2.LiveTextureCount() == 0u);
            ++metrics.detachGuardsChecked;

            // Cancel(kTex) while extCpuV3 is held MUST defer v3Gpu destruction into m_retiredPairs!
            STRESS_CHECK(hyd.Cancel(kTex));
            STRESS_CHECK(hyd.PendingRetiredCount() == 1u);
            STRESS_CHECK(dev1.GetTextureDesc(v3Gpu).IsOk());
            STRESS_CHECK(hyd.Rebuild(dev2).Code() == ErrorCode::InvalidState);
            ++metrics.detachGuardsChecked;

            // Dropping external CPU lease allows DrainRetired to destroy v3Gpu cleanly.
            extCpuV3 = {};
            STRESS_CHECK(hyd.DrainRetired().IsOk());
            STRESS_CHECK(hyd.PendingRetiredCount() == 0u && hyd.PendingRetiredBytes() == 0u);
            STRESS_CHECK(!dev1.GetTextureDesc(v3Gpu).IsOk());

            // A4. External TextureView on a retired pair blocks DrainRetired & Rebuild(dev2),
            //     and clears once the external view is destroyed.
            auto texV5 = MakeTexturePayload(alloc, 2, 2, 0x55);
            auto texV6 = MakeTexturePayload(alloc, 2, 2, 0x66);
            auto req5 = STRESS_GET(hyd.RequestTexture(kTex, MakeSpec(5, texV5.AsSpan())));
            PublishBytes(mgr, req5.request.subscription.ticket, texV5.AsSpan());
            auto up5 = STRESS_GET(hyd.Upload(kTex));
            dev1.CompleteAllSubmissions();
            STRESS_CHECK(hyd.Finish(up5));
            const rhi::TextureHandle v5Gpu = hyd.Visual(kTex).texture;
            rhi::TextureViewDesc extDesc{};
            extDesc.viewType = rhi::TextureViewType::D2;
            const rhi::TextureViewHandle extViewRetired = STRESS_GET(dev1.CreateTextureView(v5Gpu, extDesc));

            auto req6 = STRESS_GET(hyd.RequestTexture(kTex, MakeSpec(6, texV6.AsSpan())));
            PublishBytes(mgr, req6.request.subscription.ticket, texV6.AsSpan());
            auto up6 = STRESS_GET(hyd.Upload(kTex));
            dev1.CompleteAllSubmissions();
            STRESS_CHECK(hyd.Finish(up6));
            STRESS_CHECK(hyd.PendingRetiredCount() == 1u);
            STRESS_CHECK(hyd.DestroyErrorCount() >= 1u);
            STRESS_CHECK(dev1.GetTextureDesc(v5Gpu).IsOk());

            // Healthy Rebuild(dev2) MUST fail while extViewRetired blocks DrainRetired!
            STRESS_CHECK(!hyd.Rebuild(dev2));
            STRESS_CHECK(dev2.LiveTextureCount() == 0u);
            ++metrics.detachGuardsChecked;

            STRESS_CHECK(dev1.DestroyTextureView(extViewRetired));
            STRESS_CHECK(hyd.DrainRetired().IsOk());
            STRESS_CHECK(hyd.PendingRetiredCount() == 0u && hyd.PendingRetiredBytes() == 0u);
            STRESS_CHECK(!dev1.GetTextureDesc(v5Gpu).IsOk());

            // A5. External TextureView on LIVE visual during healthy Rebuild(dev2):
            //     ReleasePairForRebuild hands off via dev1.RetireTexture so Rebuild succeeds
            //     and v6Gpu remains alive on dev1 until extViewLive is destroyed!
            const rhi::TextureHandle v6Gpu = hyd.Visual(kTex).texture;
            const rhi::TextureViewHandle extViewLive = STRESS_GET(dev1.CreateTextureView(v6Gpu, extDesc));
            STRESS_CHECK(hyd.Rebuild(dev2));
            STRESS_CHECK(dev2.LiveTextureCount() == 1u); // placeholder on dev2
            STRESS_CHECK(dev1.GetTextureDesc(v6Gpu).IsOk());
            STRESS_CHECK(dev1.GetTextureViewTexture(extViewLive).Value() == v6Gpu);
            STRESS_CHECK(dev1.DestroyTextureView(extViewLive));
            dev1.CompleteAllSubmissions();
            dev1.CollectGarbage();
            STRESS_CHECK(dev1.LiveTextureCount() == 0u && dev1.LiveTextureViewCount() == 0u &&
                         dev1.PendingDeferredCount() == 0u);
            ++metrics.viewRetireHandoffs;
        }
        dev2.CompleteAllSubmissions();
        STRESS_CHECK(dev2.LiveTextureCount() == 0u && dev2.LiveTextureViewCount() == 0u &&
                     dev2.PendingDeferredCount() == 0u);

        // A6. Destructor (~TextureHydrator) with external TextureView held on live visual:
        //     ReleaseDeviceForShutdown hands off via dev1.RetireTexture with zero leaks.
        {
            rhi::TextureHandle leakedCandidate{};
            rhi::TextureViewHandle extViewShutdown{};
            {
                TextureHydrator hydShutdown(alloc, mgr);
                STRESS_CHECK(hydShutdown.Rebuild(dev1));
                const AssetKey kShutdownTex{0x9102, AssetType::Texture};
                auto payload = MakeTexturePayload(alloc, 2, 2, 0x77);
                auto req = STRESS_GET(hydShutdown.RequestTexture(kShutdownTex, MakeSpec(1, payload.AsSpan())));
                PublishBytes(mgr, req.request.subscription.ticket, payload.AsSpan());
                auto up = STRESS_GET(hydShutdown.Upload(kShutdownTex));
                dev1.CompleteAllSubmissions();
                STRESS_CHECK(hydShutdown.Finish(up));
                leakedCandidate = hydShutdown.Visual(kShutdownTex).texture;
                rhi::TextureViewDesc extDesc{};
                extDesc.viewType = rhi::TextureViewType::D2;
                extViewShutdown = STRESS_GET(dev1.CreateTextureView(leakedCandidate, extDesc));
            }
            // Hydrator is destroyed; texture must remain alive for extViewShutdown, then reclaim cleanly!
            STRESS_CHECK(dev1.GetTextureDesc(leakedCandidate).IsOk());
            STRESS_CHECK(dev1.DestroyTextureView(extViewShutdown));
            dev1.CompleteAllSubmissions();
            dev1.CollectGarbage();
            STRESS_CHECK(dev1.LiveTextureCount() == 0u && dev1.LiveTextureViewCount() == 0u &&
                         dev1.PendingDeferredCount() == 0u);
            ++metrics.viewRetireHandoffs;
        }

        // A7. Lost device bypasses healthy-device detach guards so recovery onto dev2 always succeeds.
        {
            auto devLostStorage = STRESS_GET(rhi::NullDevice::Create(alloc, desc));
            rhi::NullDevice& devLost = *devLostStorage;
            TextureHydrator hydLost(alloc, mgr);
            STRESS_CHECK(hydLost.Rebuild(devLost));
            const AssetKey kLostTex{0x9103, AssetType::Texture};
            auto p1 = MakeTexturePayload(alloc, 2, 2, 0x81);
            auto req = STRESS_GET(hydLost.RequestTexture(kLostTex, MakeSpec(1, p1.AsSpan())));
            PublishBytes(mgr, req.request.subscription.ticket, p1.AsSpan());
            auto up = STRESS_GET(hydLost.Upload(kLostTex));
            devLost.CompleteAllSubmissions();
            STRESS_CHECK(hydLost.Finish(up));

            hydLost.AcquireReaderLease();
            devLost.SimulateDeviceLost();
            STRESS_CHECK(hydLost.Rebuild(dev2));
            hydLost.ReleaseReaderLease();
            STRESS_CHECK(hydLost.NeedsUpload(kLostTex));
            auto upRecovered = STRESS_GET(hydLost.Upload(kLostTex));
            dev2.CompleteAllSubmissions();
            STRESS_CHECK(hydLost.Finish(upRecovered));
            STRESS_CHECK(hydLost.Visual(kLostTex).deviceEpoch == dev2.GetEpoch());
            ++metrics.detachGuardsChecked;
        }
        dev2.CompleteAllSubmissions();
        STRESS_CHECK(dev2.LiveTextureCount() == 0u && dev2.LiveTextureViewCount() == 0u &&
                     dev2.PendingDeferredCount() == 0u);
    }

    // -----------------------------------------------------------------------
    // Part B: Corrupt NRG1 / NBL1 / NAT2 / NPF1 rejection through AssetManager
    //         and TextureHydrator multi-page NAT2 hydration
    // -----------------------------------------------------------------------
    {
        auto mgrStorage = MakeUnique<AssetManager>(alloc, alloc, Domain{902, 1, PackWorld(1, 902)});
        STRESS_CHECK(mgrStorage && mgrStorage->IsValid());
        AssetManager& mgr = *mgrStorage;

        rhi::DeviceDesc desc{};
        desc.uploadRingBytes = 8192u;
        auto devStorage = STRESS_GET(rhi::NullDevice::Create(alloc, desc));
        rhi::NullDevice& dev = *devStorage;

        // Publish valid baseline NAT2 (Texture), NPF1 (Blob), and NBL1 (Blob) so we verify live assets stay intact.
        const AssetKey kNat2Key{0x9201, AssetType::Texture};
        const AssetKey kNpf1Key{0x9202, AssetType::Blob};
        const AssetKey kNbl1Key{0x9203, AssetType::Blob};

        auto goodNat2 = MakeValidNat2TwoPage(alloc, 0x41);
        auto goodNpf1 = MakeValidNpf1(alloc, 0x30ull);
        auto goodNbl1 = MakeTaggedPayload(alloc, "NBL1", 16u, 0x51);

        TextureHydrator hyd(alloc, mgr);
        STRESS_CHECK(hyd.Rebuild(dev));
        auto rNat2P0 = STRESS_GET(hyd.RequestTexture(kNat2Key, MakeSpec(1, goodNat2.AsSpan()), 0u));
        auto rNat2P1 = STRESS_GET(hyd.RequestTexture(kNat2Key, MakeSpec(1, goodNat2.AsSpan()), 1u));
        STRESS_CHECK(rNat2P1.request.handle == rNat2P0.request.handle);
        PublishBytes(mgr, rNat2P0.request.subscription.ticket, goodNat2.AsSpan());
        auto upP0 = STRESS_GET(hyd.Upload(kNat2Key, 0u));
        auto upP1 = STRESS_GET(hyd.Upload(kNat2Key, 1u));
        dev.CompleteAllSubmissions();
        STRESS_CHECK(hyd.Finish(upP0));
        STRESS_CHECK(hyd.Finish(upP1));
        STRESS_CHECK(hyd.Visual(kNat2Key, 0u).width == 8u && hyd.Visual(kNat2Key, 0u).height == 8u);
        STRESS_CHECK(hyd.Visual(kNat2Key, 1u).width == 10u && hyd.Visual(kNat2Key, 1u).height == 10u);
        // Out-of-range page index 2 must fail DecodeTexturePixelSpan cleanly on Upload.
        auto rNat2BadPage = STRESS_GET(hyd.RequestTexture(kNat2Key, MakeSpec(1, goodNat2.AsSpan()), 2u));
        (void)rNat2BadPage;
        STRESS_CHECK(hyd.Upload(kNat2Key, 2u).Code() == ErrorCode::IncompatibleContent);
        STRESS_CHECK(hyd.Cancel(kNat2Key, 2u));
        ++metrics.corruptFormatRejects;

        auto rNpf = STRESS_GET(mgr.Load<Blob>(kNpf1Key, MakeSpec(1, goodNpf1.AsSpan())));
        PublishBytes(mgr, rNpf.subscription.ticket, goodNpf1.AsSpan());
        auto rNbl = STRESS_GET(mgr.Load<Blob>(kNbl1Key, MakeSpec(1, goodNbl1.AsSpan())));
        PublishBytes(mgr, rNbl.subscription.ticket, goodNbl1.AsSpan());

        AssetVersion ver = 2u;
        auto rejectTex = [&](Span<const uint8_t> bad) {
            auto req = STRESS_GET(mgr.Load<Texture>(kNat2Key, MakeSpec(ver++, bad)));
            STRESS_CHECK(mgr.Complete(req.subscription.ticket, bad).Code() == ErrorCode::IncompatibleContent);
            STRESS_CHECK(mgr.Publish(req.subscription.ticket).Code() == ErrorCode::StaleLease);
            STRESS_CHECK(BytesEqual(STRESS_GET(mgr.Acquire(rNat2P0.request.handle)).Bytes(), goodNat2.AsSpan()));
            ++metrics.corruptFormatRejects;
        };
        auto rejectBlob = [&](AssetKey key, AssetHandle<Blob> handle, Span<const uint8_t> liveGood,
                              Span<const uint8_t> bad) {
            auto req = STRESS_GET(mgr.Load<Blob>(key, MakeSpec(ver++, bad)));
            STRESS_CHECK(mgr.Complete(req.subscription.ticket, bad).Code() == ErrorCode::IncompatibleContent);
            STRESS_CHECK(mgr.Publish(req.subscription.ticket).Code() == ErrorCode::StaleLease);
            STRESS_CHECK(BytesEqual(STRESS_GET(mgr.Acquire(handle)).Bytes(), liveGood));
            ++metrics.corruptFormatRejects;
        };

        // Corrupt NAT2 variants (with matching recomputed digest so validator itself rejects each one).
        {
            auto b = CloneBytes(alloc, goodNat2.AsSpan());
            WriteU32LeAt(b, 4u, 4u); // invalid flags bit
            rejectTex(b.AsSpan());
        }
        {
            auto b = CloneBytes(alloc, goodNat2.AsSpan());
            WriteU32LeAt(b, 16u, 1u); // non-zero header reserved
            rejectTex(b.AsSpan());
        }
        {
            auto b = CloneBytes(alloc, goodNat2.AsSpan());
            WriteU32LeAt(b, 8u, 0u); // pageCount == 0
            rejectTex(b.AsSpan());
        }
        {
            auto b = CloneBytes(alloc, goodNat2.AsSpan());
            WriteU32LeAt(b, 20u + 12u, 1u); // page 0 non-zero reserved
            rejectTex(b.AsSpan());
        }
        {
            auto b = CloneBytes(alloc, goodNat2.AsSpan());
            WriteU16LeAt(b, 20u, 2u); // page 0 width < 3
            rejectTex(b.AsSpan());
        }
        {
            auto b = CloneBytes(alloc, goodNat2.AsSpan());
            WriteU32LeAt(b, 20u + 4u, 96u); // page 0 offset mismatch
            rejectTex(b.AsSpan());
        }
        {
            auto b = CloneBytes(alloc, goodNat2.AsSpan());
            WriteU16LeAt(b, 52u + 16u, 2u); // tile 0 pageIdx >= pageCount
            rejectTex(b.AsSpan());
        }
        {
            auto b = CloneBytes(alloc, goodNat2.AsSpan());
            WriteU16LeAt(b, 52u + 18u, 1u); // tile 0 non-zero reserved
            rejectTex(b.AsSpan());
        }
        {
            auto b = CloneBytes(alloc, goodNat2.AsSpan());
            WriteU64LeAt(b, 72u, 1ull); // duplicate tile GUID (not strictly ascending)
            rejectTex(b.AsSpan());
        }
        {
            // Two tiles on page 0 violating 2px inter-tile padding
            auto b = CloneBytes(alloc, goodNat2.AsSpan());
            WriteU16LeAt(b, 72u + 8u, 3u);  // tx=3 (tile 0 is x=1, w=2 -> x+w+2=5 > 3)
            WriteU16LeAt(b, 72u + 10u, 1u); // ty=1
            WriteU16LeAt(b, 72u + 12u, 2u); // tw=2
            WriteU16LeAt(b, 72u + 14u, 2u); // th=2
            WriteU16LeAt(b, 72u + 16u, 0u); // same page 0
            rejectTex(b.AsSpan());
        }
        {
            // Trailing extra byte after valid NAT2
            auto b = CloneBytes(alloc, goodNat2.AsSpan());
            STRESS_CHECK(b.Reserve(b.Size() + 1u));
            STRESS_CHECK(b.TryPushBack(0u));
            rejectTex(b.AsSpan());
        }

        // Corrupt NPF1 variants (with matching recomputed digest).
        {
            auto b = CloneBytes(alloc, goodNpf1.AsSpan());
            WriteU32LeAt(b, 12u, 0u); // version == 0
            rejectBlob(kNpf1Key, rNpf.handle, goodNpf1.AsSpan(), b.AsSpan());
        }
        {
            auto b = CloneBytes(alloc, goodNpf1.AsSpan());
            WriteU64LeAt(b, 4u, 0ull); // base == 0 while field 2 has overridden == 1
            rejectBlob(kNpf1Key, rNpf.handle, goodNpf1.AsSpan(), b.AsSpan());
        }
        {
            auto b = CloneBytes(alloc, goodNpf1.AsSpan());
            b.Data()[20u + 9u] = 2u; // overridden > 1
            rejectBlob(kNpf1Key, rNpf.handle, goodNpf1.AsSpan(), b.AsSpan());
        }
        {
            auto b = CloneBytes(alloc, goodNpf1.AsSpan());
            b.Data()[20u + 8u] = 9u; // unknown field type tag
            rejectBlob(kNpf1Key, rNpf.handle, goodNpf1.AsSpan(), b.AsSpan());
        }
        {
            auto b = CloneBytes(alloc, goodNpf1.AsSpan());
            WriteU64LeAt(b, 42u, 10ull); // duplicate stableFieldId
            rejectBlob(kNpf1Key, rNpf.handle, goodNpf1.AsSpan(), b.AsSpan());
        }
        {
            // Non-finite IEEE-754 double (+Inf) in Number field
            auto b = CloneBytes(alloc, goodNpf1.AsSpan());
            b.Data()[20u + 8u] = 3u; // FieldType::Number
            WriteU64LeAt(b, 20u + 14u, 0x7FF0000000000000ull);
            rejectBlob(kNpf1Key, rNpf.handle, goodNpf1.AsSpan(), b.AsSpan());
        }
        {
            // Invalid UTF-8 in Text field
            auto b = CloneBytes(alloc, goodNpf1.AsSpan());
            b.Data()[42u + 14u] = 0xFFu;
            b.Data()[42u + 15u] = 0xFEu;
            rejectBlob(kNpf1Key, rNpf.handle, goodNpf1.AsSpan(), b.AsSpan());
        }
        {
            // Trailing byte after valid NPF1
            auto b = CloneBytes(alloc, goodNpf1.AsSpan());
            STRESS_CHECK(b.Reserve(b.Size() + 1u));
            STRESS_CHECK(b.TryPushBack(0u));
            rejectBlob(kNpf1Key, rNpf.handle, goodNpf1.AsSpan(), b.AsSpan());
        }

        // Corrupt NBL1 variants (4-byte header-only and bad magic)
        {
            const uint8_t nblHdrOnly[4] = {'N', 'B', 'L', '1'};
            rejectBlob(kNbl1Key, rNbl.handle, goodNbl1.AsSpan(), {nblHdrOnly, 4u});
            auto badMagic = MakeTaggedPayload(alloc, "NBL2", 12u, 0x99);
            rejectBlob(kNbl1Key, rNbl.handle, goodNbl1.AsSpan(), badMagic.AsSpan());
        }

        // Corrupt NRG1 variants (non-zero pageIndex on DecodeTexturePixelSpan)
        {
            auto goodNrg = MakeTexturePayload(alloc, 2, 2, 0x61);
            uint32_t outW = 0u;
            uint32_t outH = 0u;
            Span<const uint8_t> outPx{};
            STRESS_CHECK(nova::asset::detail::DecodeTexturePixelSpan(goodNrg.AsSpan(), 1u, outW, outH, outPx).Code() ==
                         ErrorCode::InvalidArgument);
            STRESS_CHECK(
                nova::asset::detail::DecodeTexturePixelSpan({goodNrg.Data(), 7u}, 0u, outW, outH, outPx).Code() ==
                ErrorCode::IncompatibleContent);
            metrics.corruptFormatRejects += 2u;
        }

        dev.CompleteAllSubmissions();
    }

    // -----------------------------------------------------------------------
    // Part C: Point-by-point N-th OOM rollback sweep on AssetManager and
    //         TextureHydrator with strict 0-leak verification
    // -----------------------------------------------------------------------
    {
        auto payloadV1 = MakeTexturePayload(alloc, 4, 4, 0xA1);
        auto payloadV2 = MakeTexturePayload(alloc, 4, 4, 0xB2);
        const AssetKey kOomTex{0x9301, AssetType::Texture};

        // Measure total allocations needed for AssetManager + TextureHydrator lifecycle
        StressFailingAllocator probeAlloc;
        uint64_t totalAllocs = 0u;
        {
            rhi::DeviceDesc desc{};
            desc.uploadRingBytes = 2048u;
            auto dev = STRESS_GET(rhi::NullDevice::Create(alloc, desc));
            probeAlloc.ResetCounters();
            {
                AssetManager mgr(probeAlloc.Context(), Domain{903, 1, PackWorld(1, 903)});
                STRESS_CHECK(mgr.IsValid());
                TextureHydrator hyd(probeAlloc.Context(), mgr);
                STRESS_CHECK(hyd.Rebuild(*dev));
                auto req1 = STRESS_GET(hyd.RequestTexture(kOomTex, MakeSpec(1, payloadV1.AsSpan())));
                PublishBytes(mgr, req1.request.subscription.ticket, payloadV1.AsSpan());
                auto up1 = STRESS_GET(hyd.Upload(kOomTex));
                dev->CompleteAllSubmissions();
                STRESS_CHECK(hyd.Finish(up1));
                auto req2 = STRESS_GET(hyd.RequestTexture(kOomTex, MakeSpec(2, payloadV2.AsSpan())));
                PublishBytes(mgr, req2.request.subscription.ticket, payloadV2.AsSpan());
                auto up2 = STRESS_GET(hyd.Upload(kOomTex));
                dev->CompleteAllSubmissions();
                STRESS_CHECK(hyd.Finish(up2));
            }
            dev->CompleteAllSubmissions();
            STRESS_CHECK(dev->LiveTextureCount() == 0u && dev->LiveBufferCount() == 0u &&
                         dev->PendingDeferredCount() == 0u);
            totalAllocs = probeAlloc.Attempts();
        }
        STRESS_CHECK(probeAlloc.IsClean() && totalAllocs >= 6u);

        // Sweep failing EVERY single N-th allocation (1..totalAllocs): must fail cleanly or recover,
        // never leak any heap blocks or RHI textures/buffers!
        for (uint64_t failAt = 1u; failAt <= totalAllocs; ++failAt) {
            StressFailingAllocator sweepAlloc;
            rhi::DeviceDesc desc{};
            desc.uploadRingBytes = 2048u;
            auto dev = STRESS_GET(rhi::NullDevice::Create(alloc, desc));
            sweepAlloc.FailOnAttempt(failAt);
            bool hitOom = false;
            {
                AssetManager mgr(sweepAlloc.Context(), Domain{904, failAt, PackWorld(1, 904)});
                if (!mgr.IsValid()) {
                    hitOom = true;
                } else {
                    TextureHydrator hyd(sweepAlloc.Context(), mgr);
                    if (!hyd.Rebuild(*dev)) {
                        hitOom = true;
                    } else {
                        auto r1 = hyd.RequestTexture(kOomTex, MakeSpec(1, payloadV1.AsSpan()));
                        if (!r1) {
                            hitOom = true;
                        } else if (!mgr.Complete(r1.Value().request.subscription.ticket, payloadV1.AsSpan()) ||
                                   !mgr.Publish(r1.Value().request.subscription.ticket)) {
                            hitOom = true;
                        } else {
                            auto up1 = hyd.Upload(kOomTex);
                            if (!up1) {
                                hitOom = true;
                            } else {
                                dev->CompleteAllSubmissions();
                                if (!hyd.Finish(up1.Value())) {
                                    hitOom = true;
                                } else {
                                    const rhi::TextureHandle liveV1 = hyd.Visual(kOomTex).texture;
                                    auto r2 = hyd.RequestTexture(kOomTex, MakeSpec(2, payloadV2.AsSpan()));
                                    if (!r2) {
                                        hitOom = true;
                                        STRESS_CHECK(hyd.Visual(kOomTex).texture == liveV1);
                                    } else if (!mgr.Complete(r2.Value().request.subscription.ticket,
                                                             payloadV2.AsSpan())) {
                                        hitOom = true;
                                        // Live v1 must remain intact on OOM during v2 Complete!
                                        STRESS_CHECK(hyd.Visual(kOomTex).texture == liveV1);
                                        STRESS_CHECK(BytesEqual(STRESS_GET(mgr.Acquire(r1.Value().request.handle)).Bytes(),
                                                                payloadV1.AsSpan()));
                                    } else if (!mgr.Publish(r2.Value().request.subscription.ticket)) {
                                        hitOom = true;
                                    } else {
                                        auto up2 = hyd.Upload(kOomTex);
                                        if (!up2) {
                                            hitOom = true;
                                            STRESS_CHECK(hyd.Visual(kOomTex).texture == liveV1);
                                        } else {
                                            dev->CompleteAllSubmissions();
                                            if (!hyd.Finish(up2.Value())) {
                                                hitOom = true;
                                            }
                                        }
                                    }
                                }
                            }
                        }
                    }
                    // After clearing OOM on a valid manager, fresh recovery must succeed!
                    sweepAlloc.AllowAll();
                    if (hitOom) {
                        STRESS_CHECK(hyd.Rebuild(*dev));
                        auto recReq = STRESS_GET(hyd.RequestTexture(kOomTex, MakeSpec(3, payloadV2.AsSpan())));
                        PublishBytes(mgr, recReq.request.subscription.ticket, payloadV2.AsSpan());
                        auto recUp = STRESS_GET(hyd.Upload(kOomTex));
                        dev->CompleteAllSubmissions();
                        STRESS_CHECK(hyd.Finish(recUp));
                        STRESS_CHECK(hyd.Visual(kOomTex).version == 3u);
                    }
                }
            }
            dev->CompleteAllSubmissions();
            dev->CollectGarbage();
            STRESS_CHECK(hitOom && sweepAlloc.Failures() >= 1u);
            STRESS_CHECK(dev->LiveTextureCount() == 0u && dev->LiveTextureViewCount() == 0u &&
                         dev->LiveBufferCount() == 0u && dev->PendingDeferredCount() == 0u);
            STRESS_CHECK(sweepAlloc.IsClean());
            ++metrics.oomSweepsPassed;
        }
    }

    Fold(metrics.detachGuardsChecked * 97u + metrics.viewRetireHandoffs * 53u +
         metrics.corruptFormatRejects * 29u + metrics.oomSweepsPassed * 17u);
    return metrics;
}
} // namespace

int main() {
    HeapAllocator heap;
    const auto s1 = RunScenario1Concurrency(heap);
    const auto s2 = RunScenario2WorldSwitch(heap.Context());
    const auto s3 = RunScenario3Corruption(heap.Context());
    const auto s4 = RunRound9HydratorAndOomStress(heap.Context());

    STRESS_CHECK(heap.ActiveCount() == 0);
    STRESS_CHECK(heap.ActiveBytes() == 0);
    STRESS_CHECK(heap.InvalidDeallocationCount() == 0);
    STRESS_CHECK(heap.CrossContextDeallocationCount() == 0);

    printf("S1_CONCURRENCY rounds=%u requests=%u starts=%u partial_cancels=%u full_aborts=%u overflow_rej=%u storm_waves=%u\n",
           s1.dedupRounds, s1.totalReaderRequests, s1.totalStartCallbacks, s1.partialCancels, s1.fullCancelAborts,
           s1.overflowRejects, s1.stormWaves);
    printf("S2_WORLD_SWITCH cycles=%u stale_cpu_rej=%u stale_gpu_rej=%u stale_handle_rej=%u forged_domain_rej=%u rollbacks=%u device_rebuilds=%u\n",
           s2.switchCycles, s2.staleCpuRejected, s2.staleGpuRejected, s2.staleHandleRejected, s2.forgedDomainRejected,
           s2.failedSwitchRollbacks, s2.deviceRebuilds);
    printf("S3_CORRUPTION bit_flips=%u digest_tamper=%u size_tamper=%u magic_tamper=%u dim_overflow=%u budget_oom=%u live_checks=%u\n",
           s3.bitFlipRejects, s3.digestTamperRejects, s3.sizeTamperRejects, s3.magicTamperRejects, s3.dimOverflowRejects,
           s3.budgetOomRejects, s3.liveIntegrityChecks);
    printf("S4_R9_HYDRATOR_OOM detach_guards=%u view_handoffs=%u format_rej=%u oom_sweeps=%u\n",
           s4.detachGuardsChecked, s4.viewRetireHandoffs, s4.corruptFormatRejects, s4.oomSweepsPassed);
    printf("ASSET_STRESS_PASS checks=%llu fingerprint=%016llx leaks=0 active_count=%llu active_bytes=%llu\n",
           static_cast<unsigned long long>(g_checks.load(std::memory_order_relaxed)),
           static_cast<unsigned long long>(g_fingerprint), static_cast<unsigned long long>(heap.ActiveCount()),
           static_cast<unsigned long long>(heap.ActiveBytes()));
    return 0;
}
