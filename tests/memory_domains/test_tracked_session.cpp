#include "accounting/tracked_memory_session.hpp"
#include "test_harness.hpp"

namespace nova::memtest {
namespace {

#if defined(__wasm32__)
static_assert(sizeof(MemoryDomainStats) == 72 && sizeof(MemoryGlobalStats) == 48);
static_assert(sizeof(MemoryFailureRecord) == 40 && sizeof(MemoryAccounting) == 4296);
static_assert(sizeof(AllocatorContext) == 24 && sizeof(DomainBoundAllocator) == 112);
#endif

struct Parent {
    HeapAllocator heap;
    TrackedMemorySession* session = nullptr;
    bool rejectAllocation = false;
    bool rejectRelease = false;
    size_t allocations = 0;
    size_t releases = 0;
    size_t nested = 0;
    MemoryDomainId leaf = kInvalidMemoryDomain;

    static void* Allocate(void* state, size_t bytes, size_t alignment) noexcept {
        auto& self = *static_cast<Parent*>(state);
        ++self.allocations;
        if (self.nested != 0) {
            --self.nested;
            // The nested request either reaches the admission limit or a
            // poisoned ledger. No successful block may escape in this test.
            if (self.session->Allocate(self.leaf, bytes, alignment, 100) != nullptr) {
                self.rejectAllocation = true;
            }
        }
        return self.rejectAllocation ? nullptr : self.heap.Allocate(bytes, alignment);
    }

    static bool Free(void* state, void* ptr, size_t bytes, size_t alignment) noexcept {
        auto& self = *static_cast<Parent*>(state);
        ++self.releases;
        // Reentrant inspection proves that callbacks execute outside the lock.
        TrackedMemorySnapshot snap{};
        self.session->CopySnapshot(snap);
        return !self.rejectRelease && self.heap.Deallocate(ptr, bytes, alignment);
    }

    AllocatorContext Context() noexcept { return {this, Allocate, Free, heap.InstanceId()}; }
};

struct Fixture {
    MemoryAccounting ledger;
    MemoryDomainId root = ledger.CreateDomain("root");
    MemoryDomainId leaf = ledger.CreateDomain("leaf", root);
    MemoryDomainId sibling = ledger.CreateDomain("sibling", root);
    Parent parent;
    TrackedMemorySession session{ledger, parent.Context()};
    TrackedMemorySnapshot sample{};

    Fixture() noexcept {
        parent.session = &session;
        parent.leaf = leaf;
    }

    // Prime cumulative requests on the ancestor without using real memory.
    bool Prime(uint64_t bytes) noexcept {
        return ledger.OnAllocate(sibling, bytes, bytes) && ledger.OnFree(sibling, bytes, bytes);
    }
};

void ForwardAndUndo(TestContext& context) noexcept {
    Fixture f;
    NOVA_MCHECK(context, f.session.Allocate(kInvalidMemoryDomain, 4, 8, 1) == nullptr);
    NOVA_MCHECK(context, f.session.Allocate(f.leaf, 4, 3, 1) == nullptr && f.parent.allocations == 0);
    f.parent.rejectAllocation = true;
    NOVA_MCHECK(context, f.session.Allocate(f.leaf, 9, 8, 2) == nullptr);
    NOVA_MCHECK(context, f.ledger.FailureRecordCount() == 2 &&
                         f.ledger.FailureRecords()[1].requestedBytes == 9 && f.parent.releases == 0);
    f.parent.rejectAllocation = false;
    auto* old = static_cast<uint8_t*>(f.session.Allocate(f.leaf, 9, 8, 3));
    NOVA_MCHECK(context, old != nullptr);
    if (old == nullptr) {
        return;
    }
    old[8] = 71;
    NOVA_MCHECK(context, f.Prime(UINT64_MAX - 13));
    NOVA_MCHECK(context, f.session.Allocate(f.leaf, 5, 32, 4) == nullptr);
    f.session.CopySnapshot(f.sample);
    NOVA_MCHECK(context, f.parent.allocations == 3 && f.parent.releases == 1 &&
                         f.parent.heap.ActiveCount() == 1 && f.parent.heap.ActiveBytes() == 9 && old[8] == 71);
    NOVA_MCHECK(context, f.sample.global.requestedBytes == 9 && f.sample.domains[f.leaf].allocationCount == 1 &&
                         f.sample.domains[f.root].totalRequestedBytes == UINT64_MAX - 4 &&
                         f.sample.trust.firstFault.kind == MemoryFault::RegistrationRejected &&
                         f.sample.trust.GlobalTrusted() && !f.sample.stopped && f.sample.retained == 0);
    void* retry = f.session.Allocate(f.leaf, 4, 32, 5);
    NOVA_MCHECK(context, retry != nullptr && f.ledger.Stats(f.root).totalRequestedBytes == UINT64_MAX);
    f.parent.rejectRelease = true;
    NOVA_MCHECK(context, f.session.Release(f.leaf, old, 9, 8, 6) == TrackedRelease::Rejected);
    NOVA_MCHECK(context, old[8] == 71 && f.ledger.Global().activeBytes == 13 && f.parent.heap.ActiveCount() == 2);
    f.parent.rejectRelease = false;
    NOVA_MCHECK(context, f.session.Release(f.leaf, old, 9, 8, 7) == TrackedRelease::Released);
    NOVA_MCHECK(context, f.session.Release(f.leaf, retry, 4, 32, 8) == TrackedRelease::Released);
    NOVA_MCHECK(context, f.parent.releases == 4 && f.parent.heap.ActiveCount() == 0 &&
                         f.ledger.Global().reservedBytes == 0);
}

void FailedUndo(TestContext& context) noexcept {
    Fixture f;
    NOVA_MCHECK(context, f.Prime(UINT64_MAX));
    f.parent.rejectRelease = true;
    constexpr size_t kLimit = TrackedMemorySession::kMaxInFlight;
    f.parent.nested = kLimit;
    NOVA_MCHECK(context, f.session.Allocate(f.leaf, 8, 16, 100) == nullptr);
    f.session.CopySnapshot(f.sample);
    NOVA_MCHECK(context, f.parent.allocations == kLimit && f.parent.releases == kLimit &&
                         f.parent.heap.ActiveCount() == kLimit && f.sample.inFlight == 0 &&
                         f.sample.retained == kLimit && f.sample.stopped);
    NOVA_MCHECK(context, f.sample.trust.firstFault.kind == MemoryFault::RegistrationRejected &&
                         f.sample.trust.firstInvalid.kind == MemoryFault::RollbackRejected &&
                         f.sample.trust.firstFault.sequence < f.sample.trust.firstInvalid.sequence &&
                         !f.sample.trust.GlobalTrusted() && !f.sample.DomainTrusted(f.root) &&
                         f.sample.DomainTrusted(f.sibling));
    NOVA_MCHECK(context, f.session.Allocate(f.sibling, 0, 8, 101) == nullptr && f.parent.allocations == kLimit);
    NOVA_MCHECK(context, !f.session.DrainRetained() && f.parent.heap.ActiveCount() == kLimit);
    f.parent.rejectRelease = false;
    NOVA_MCHECK(context, f.session.DrainRetained() && f.session.DrainRetained());
    f.session.CopySnapshot(f.sample);
    NOVA_MCHECK(context, f.parent.heap.ActiveCount() == 0 && f.parent.releases == 2 * kLimit + 1 &&
                         f.sample.stopped && f.sample.retained == 0 && !f.sample.trust.GlobalTrusted());
    NOVA_MCHECK(context, f.session.Allocate(f.leaf, 0, 8, 102) == nullptr && f.parent.allocations == kLimit);
}

void ReleasedUnaccounted(TestContext& context) noexcept {
    Fixture f;
    void* first = f.session.Allocate(f.leaf, 64, 16, 1);
    void* second = f.session.Allocate(f.sibling, 32, 16, 2);
    // Fault injection: a prior erroneous debit leaves less than the actual
    // block size on the leaf. Parent and global still have ample balance.
    NOVA_MCHECK(context, first && second && f.ledger.OnFree(f.leaf, 1, 1));
    NOVA_MCHECK(context, f.session.Release(f.leaf, first, 64, 16, 333) == TrackedRelease::ReleasedUnaccounted);
    f.session.CopySnapshot(f.sample);
    const MemoryTrust& trust = f.sample.trust;
    NOVA_MCHECK(context, !trust.GlobalTrusted() && !f.sample.DomainTrusted(f.root) &&
                         !f.sample.DomainTrusted(f.leaf) && f.sample.DomainTrusted(f.sibling) &&
                         !f.sample.DomainTrusted(kInvalidMemoryDomain));
    NOVA_MCHECK(context, trust.firstInvalid.kind == MemoryFault::DebitRejected &&
                         trust.firstInvalid.domain == f.leaf && trust.firstInvalid.monotonicNs == 333 &&
                         trust.firstInvalid.bytes == 64 && trust.firstInvalid.alignment == 16 &&
                         trust.firstInvalid.sequence == 1 && f.parent.releases == 1);
    NOVA_MCHECK(context, trust.lastTrustedGlobal.activeBytes == 95 &&
                         trust.lastTrustedDomains[f.root].activeBytes == 95 &&
                         trust.lastTrustedDomains[f.leaf].activeBytes == 63 && f.sample.global.activeBytes == 95);
    NOVA_MCHECK(context, f.ledger.OnFree(f.leaf, 63, 63) && f.ledger.OnFree(f.sibling, 32, 32));
    NOVA_MCHECK(context, f.session.Release(f.sibling, second, 32, 16, 444) == TrackedRelease::ReleasedUnaccounted);
    void* next = f.session.Allocate(f.leaf, 16, 16, 445);
    NOVA_MCHECK(context, next && f.session.Release(f.leaf, next, 16, 16, 446) == TrackedRelease::Released);
    f.session.CopySnapshot(f.sample);
    NOVA_MCHECK(context, f.sample.global.reservedBytes == 0 && !trust.GlobalTrusted() &&
                         !f.sample.DomainTrusted(f.sibling) && trust.firstInvalid.monotonicNs == 333 &&
                         trust.firstInvalid.domain == f.leaf && trust.lastTrustedGlobal.activeBytes == 95 &&
                         trust.lastTrustedDomains[f.root].activeBytes == 95 &&
                         trust.lastTrustedDomains[f.leaf].activeBytes == 63 && !f.sample.stopped);
    NOVA_MCHECK(context, trust.invalidSince[f.root].monotonicNs == 333 &&
                         trust.invalidSince[f.leaf].monotonicNs == 333 &&
                         trust.invalidSince[f.sibling].monotonicNs == 444 &&
                         trust.invalidSince[f.root].sequence == 1 && trust.invalidSince[f.leaf].sequence == 1 &&
                         trust.invalidSince[f.sibling].sequence == 2);
    NOVA_MCHECK(context, f.parent.heap.ActiveCount() == 0 && f.parent.releases == 3 &&
                         f.parent.heap.TotalDeallocationCount() == 3);
}

} // namespace

void RunTrackedSessionSuite(TestContext& context) noexcept {
    RunCase(context, "C02-FWD-01 registration rejection, exact retry and parent refusal", ForwardAndUndo);
    RunCase(context, "C02-FWD-02 failed reentrant undo, stop and drain", FailedUndo);
    RunCase(context, "C02-FWD-03 irreversible release and sticky trust loss", ReleasedUnaccounted);
}

} // namespace nova::memtest
