#include <atomic>
#include <emscripten/emscripten.h>
#include <pthread.h>
#include <stdio.h>

#include "accounting/domain_bound_allocator.hpp"
#include "accounting/tracked_memory_session.hpp"

namespace {

constexpr unsigned kIterations = 4096;

struct Shared {
    nova::DomainBoundAllocator& allocator;
    std::atomic<unsigned> ready{0};
    std::atomic<unsigned> done{0};
    std::atomic<bool> resume{false};
    std::atomic<bool> failed{false};
};

void* RunWorker(void* arg) noexcept {
    Shared& state = *static_cast<Shared*>(arg);
    for (unsigned i = 0; i < kIterations; ++i) {
        void* block = state.allocator.Allocate(64, 16);
        if (block == nullptr || !state.allocator.MarkDeferredFree(block, 64, 16)) {
            state.failed.store(true);
            break;
        }
        if (i == 0) {
            // Guarantee an observable overlap even on a single-core host.
            ++state.ready;
            const double deadline = emscripten_get_now() + 10000;
            while (!state.resume.load() && emscripten_get_now() < deadline) {
            }
            if (!state.resume.load()) {
                state.failed.store(true);
            }
        }
        if (!state.allocator.CompleteDeferredFree(block, 64, 16)) {
            state.failed.store(true);
            break;
        }
    }
    ++state.done;
    return nullptr;
}

bool Consistent(const nova::TrackedMemorySnapshot& sample, nova::MemoryDomainId root,
                nova::MemoryDomainId leaf) noexcept {
    const auto& g = sample.global;
    const auto& r = sample.domains[root];
    const auto& d = sample.domains[leaf];
    return g.reservedBytes == g.activeBytes + g.pendingFreeBytes && g.reservedBytes <= 128 &&
           g.requestedBytes == g.activeBytes && g.activeBytes <= g.peakActiveBytes && g.peakActiveBytes <= 128 &&
           g.failureCount == 0 && g.requestedBytes == r.requestedBytes && r.requestedBytes == d.requestedBytes &&
           g.reservedBytes == r.reservedBytes && r.reservedBytes == d.reservedBytes &&
           g.activeBytes == r.activeBytes && r.activeBytes == d.activeBytes &&
           g.pendingFreeBytes == r.pendingFreeBytes && r.pendingFreeBytes == d.pendingFreeBytes &&
           g.peakActiveBytes == r.peakActiveBytes && r.peakActiveBytes == d.peakActiveBytes &&
           r.allocationCount == d.allocationCount && r.releaseCount == d.releaseCount &&
           d.releaseCount <= d.allocationCount && (d.allocationCount - d.releaseCount) * 64 == d.activeBytes &&
           r.totalRequestedBytes == d.totalRequestedBytes && d.totalRequestedBytes == d.allocationCount * 64;
}

struct Debit {
    nova::TrackedMemorySession& session;
    nova::MemoryDomainId domain;
    void* block;
    nova::TrackedRelease status = nova::TrackedRelease::Rejected;
};

void* ReleaseWorker(void* arg) noexcept {
    auto& debit = *static_cast<Debit*>(arg);
    debit.status = debit.session.Release(debit.domain, debit.block, 64, 16, 100 + debit.domain);
    return nullptr;
}

bool CheckConcurrentInvalidation() noexcept {
    nova::MemoryAccounting ledger;
    const auto root = ledger.CreateDomain("root");
    const auto left = ledger.CreateDomain("left", root);
    const auto right = ledger.CreateDomain("right", root);
    const auto other = ledger.CreateDomain("other", root);
    nova::HeapAllocator parent;
    nova::TrackedMemorySession session(ledger, parent.Context());
    Debit debits[] = {{session, left, session.Allocate(left, 64, 16, 1)},
                      {session, right, session.Allocate(right, 64, 16, 2)}};
    // Force both debits to fail only after the caller's blocks are released.
    if (!ledger.OnFree(left, 1, 1) || !ledger.OnFree(right, 1, 1)) {
        return false;
    }
    pthread_t threads[2]{};
    for (unsigned i = 0; i < 2; ++i) {
        if (pthread_create(&threads[i], nullptr, ReleaseWorker, &debits[i]) != 0) {
            if (i != 0) {
                pthread_join(threads[0], nullptr);
            }
            return false;
        }
    }
    nova::TrackedMemorySnapshot sample{};
    session.CopySnapshot(sample);
    const auto first = sample.trust.firstInvalid;
    const bool consistent = sample.trust.GlobalTrusted()
        ? sample.trust.invalidDomains == 0
        : !sample.DomainTrusted(root) && !sample.DomainTrusted(first.domain) &&
          sample.trust.lastTrustedGlobal.activeBytes == 126;
    for (pthread_t thread : threads) {
        if (pthread_join(thread, nullptr) != 0) {
            return false;
        }
    }
    session.CopySnapshot(sample);
    const auto& event = sample.trust.firstInvalid;
    return consistent && parent.TotalDeallocationCount() == 2 && parent.ActiveCount() == 0 &&
           debits[0].status == nova::TrackedRelease::ReleasedUnaccounted &&
           debits[1].status == nova::TrackedRelease::ReleasedUnaccounted &&
           event.kind == nova::MemoryFault::DebitRejected && event.sequence == 1 &&
           (event.domain == left || event.domain == right) && event.monotonicNs == 100 + event.domain &&
           (first.kind == nova::MemoryFault::None || first.domain == event.domain) &&
           !sample.DomainTrusted(left) && !sample.DomainTrusted(right) && !sample.DomainTrusted(root) &&
           sample.DomainTrusted(other) && sample.trust.lastTrustedGlobal.activeBytes == 126 &&
           sample.trust.lastTrustedDomains[left].activeBytes == 63 &&
           sample.trust.lastTrustedDomains[right].activeBytes == 63;
}

struct LockContentionState {
    nova::MemoryAccounting& ledger;
    nova::MemoryDomainId domain;
    std::atomic<unsigned> started{0};
    std::atomic<bool> failed{false};
};

struct RejectParent final : nova::IAllocator {
    nova::HeapAllocator heap;
    std::atomic<unsigned> entered{0};
    std::atomic<bool> reject{true};
    std::atomic<bool> overlap{true};
    void* Allocate(size_t size, size_t alignment) noexcept override { return heap.Allocate(size, alignment); }
    uint64_t InstanceId() const noexcept override { return heap.InstanceId(); }
    bool Deallocate(void* p, size_t size, size_t alignment) noexcept override {
        if (!reject.load()) {
            return heap.Deallocate(p, size, alignment);
        }
        if (++entered == 1u) {
            const double deadline = emscripten_get_now() + 5000;
            while (entered.load() < 2u && emscripten_get_now() < deadline) {
            }
            if (entered.load() < 2u) {
                overlap.store(false);
            }
        }
        return false;
    }
};

struct OwnerBatch {
    nova::TrackedMemorySession& session;
    nova::MemoryDomainId domain;
    void* blocks[64]{};
    bool ok = true;
};

void* ReleaseOwners(void* arg) noexcept {
    auto& batch = *static_cast<OwnerBatch*>(arg);
    for (size_t i = 0; i < 64; ++i) {
        batch.ok &= batch.session.ReleaseOwned(batch.domain, batch.blocks[i], i, 1, i + 1);
    }
    return nullptr;
}

bool CheckConcurrentOwnerRetries() noexcept {
    nova::MemoryAccounting ledger;
    const auto root = ledger.CreateDomain("root");
    RejectParent parent;
    const auto left = ledger.CreateDomain("left", root);
    const auto right = ledger.CreateDomain("right", root);
    nova::TrackedMemorySession session(ledger, nova::MakeAllocatorContext(parent));
    OwnerBatch batch[] = {{session, left}, {session, right}};
    for (auto& b : batch) {
        for (size_t i = 0; i < 64; ++i) {
            b.blocks[i] = session.AllocateOwned(b.domain, i, 1, 0);
            if (b.blocks[i] == nullptr) {
                return false;
            }
        }
    }
    const auto reserved = parent.heap.ActiveBytes();
    pthread_t threads[2]{};
    for (unsigned i = 0; i < 2; ++i) {
        if (pthread_create(&threads[i], nullptr, ReleaseOwners, &batch[i]) != 0) {
            if (i != 0) {
                pthread_join(threads[0], nullptr);
            }
            return false;
        }
    }
    nova::TrackedMemorySnapshot snapshot{};
    session.CopySnapshot(snapshot);
    bool ok = snapshot.stopped == (snapshot.retained != 0) && snapshot.global.activeBytes == reserved;
    for (pthread_t t : threads) {
        ok &= pthread_join(t, nullptr) == 0;
    }
    session.CopySnapshot(snapshot);
    ok &= parent.overlap.load() && batch[0].ok && batch[1].ok && snapshot.retained == 128 &&
          snapshot.global.requestedBytes == 4032 && snapshot.global.activeBytes == reserved &&
          snapshot.domains[root].releaseCount == 0 && !session.DrainRetained(500);
    printf("OWNER-RETRY blocks=128 requested=4032 reserved=%llu\n", static_cast<unsigned long long>(reserved));
    parent.reject.store(false);
    ok &= session.DrainRetained(501) && session.DrainRetained(502);
    session.CopySnapshot(snapshot);
    return ok && snapshot.global.reservedBytes == 0 && snapshot.retained == 0 && !snapshot.stopped &&
           snapshot.domains[left].releaseCount == 64 && snapshot.domains[right].releaseCount == 64 &&
           parent.heap.ActiveCount() == 0 && parent.heap.InvalidDeallocationCount() == 0 &&
           parent.heap.TotalDeallocationCount() == 128 && snapshot.trust.GlobalTrusted();
}

void* ContendLedgerLockWorker(void* arg) noexcept {
    auto& s = *static_cast<LockContentionState*>(arg);
    s.started.fetch_add(1u, std::memory_order_acq_rel);
    while (s.started.load(std::memory_order_acquire) < 2u) {
    }
    constexpr unsigned kOps = 8192u;
    for (unsigned i = 0u; i < kOps; ++i) {
        if (!s.ledger.OnAllocate(s.domain, 32u, 64u) || !s.ledger.OnFree(s.domain, 32u, 64u, false)) {
            s.failed.store(true, std::memory_order_relaxed);
            break;
        }
    }
    return nullptr;
}

bool CheckContendedAccountingLock() noexcept {
    nova::MemoryAccounting ledger;
    const auto root = ledger.CreateDomain("lock_root");
    const auto leaf = ledger.CreateDomain("lock_leaf", root);
    if (root == nova::kInvalidMemoryDomain || leaf == nova::kInvalidMemoryDomain) {
        return false;
    }
    LockContentionState state{ledger, leaf};
    pthread_t threads[2]{};
    for (unsigned i = 0u; i < 2u; ++i) {
        if (pthread_create(&threads[i], nullptr, ContendLedgerLockWorker, &state) != 0) {
            if (i != 0u) {
                pthread_join(threads[0], nullptr);
            }
            return false;
        }
    }
    for (pthread_t t : threads) {
        if (pthread_join(t, nullptr) != 0) {
            return false;
        }
    }
    const auto leafStats = ledger.Stats(leaf);
    const auto rootStats = ledger.Stats(root);
    const auto globalStats = ledger.Global();
    constexpr uint64_t kExpectedOps = 2u * 8192u;
    return !state.failed.load(std::memory_order_relaxed) &&
           leafStats.allocationCount == kExpectedOps && leafStats.releaseCount == kExpectedOps &&
           rootStats.allocationCount == kExpectedOps && rootStats.releaseCount == kExpectedOps &&
           leafStats.activeBytes == 0u && leafStats.reservedBytes == 0u &&
           globalStats.activeBytes == 0u && globalStats.reservedBytes == 0u &&
           leafStats.totalRequestedBytes == kExpectedOps * 32u &&
           leafStats.peakActiveBytes >= 64u && leafStats.peakActiveBytes <= 128u;
}

} // namespace

int main() {
    nova::MemoryAccounting ledger;
    const auto root = ledger.CreateDomain("root");
    const auto leaf = ledger.CreateDomain("leaf", root);
    if (leaf == nova::kInvalidMemoryDomain || root == nova::kInvalidMemoryDomain) {
        return 1;
    }
    nova::HeapAllocator parent;
    nova::TrackedMemorySession session(ledger, parent.Context());
    nova::TrackedMemorySnapshot sample{};
    nova::DomainBoundAllocator allocator(ledger, leaf);
    Shared state{allocator};
    pthread_t workers[2]{};
    for (unsigned i = 0; i < 2; ++i) {
        if (pthread_create(&workers[i], nullptr, RunWorker, &state) != 0) {
            state.resume.store(true);
            if (i != 0) {
                pthread_join(workers[0], nullptr);
            }
            return 2;
        }
    }
    const double deadline = emscripten_get_now() + 15000;
    unsigned copies = 0;
    bool valid = true;
    while (state.done.load() < 2 && emscripten_get_now() < deadline) {
        const bool bothPaused = !state.resume.load() && state.ready.load() == 2;
        session.CopySnapshot(sample);
        ++copies;
        valid &= Consistent(sample, root, leaf);
        if (bothPaused) {
            valid &= sample.global.pendingFreeBytes == 128 && sample.global.activeBytes == 0;
            state.resume.store(true);
        }
    }
    valid &= state.resume.load() && state.done.load() == 2;
    state.resume.store(true);
    for (pthread_t worker : workers) {
        if (pthread_join(worker, nullptr) != 0) {
            return 3;
        }
    }
    session.CopySnapshot(sample);
    valid &= !state.failed.load() && Consistent(sample, root, leaf) && sample.global.reservedBytes == 0 &&
             sample.domains[leaf].allocationCount == 2 * kIterations && allocator.IsClean() &&
             allocator.TotalAllocations() == 2 * kIterations && allocator.TotalDeallocations() == 2 * kIterations &&
             allocator.PeakReservedBytes() == 128;
    valid &= CheckConcurrentInvalidation();
    valid &= CheckConcurrentOwnerRetries();
    valid &= CheckContendedAccountingLock();
    printf("THREADS %s workers=2 blocks=%u concurrent_debits=2 lock_ops=%u copies=%u\n", valid ? "PASS" : "FAIL",
           2 * kIterations, 2u * 8192u, copies);
    return valid ? 0 : 4;
}
