#pragma once

#include "memory_accounting.hpp"
#include "../memory/allocator.hpp"

namespace nova {

// No per-block metadata. Forward the original pointer, size and alignment.
// Only Released and ReleasedUnaccounted consume a caller's ownership.
enum class TrackedRelease : uint8_t { Rejected, Released, ReleasedUnaccounted };
enum class MemoryFault : uint8_t { None, RegistrationRejected, RollbackRejected, DebitRejected, OwnerReleaseRejected };

struct MemoryFaultEvent {
    MemoryFault kind = MemoryFault::None;
    MemoryDomainId domain = kInvalidMemoryDomain;
    uint64_t sequence = 0;
    uint64_t monotonicNs = 0;
    size_t bytes = 0;
    size_t alignment = 0;
};

struct MemoryTrustLoss {
    uint64_t sequence = 0;
    uint64_t monotonicNs = 0;
};

struct MemoryTrust {
    MemoryFaultEvent firstFault{};
    MemoryFaultEvent firstInvalid{};
    uint32_t invalidDomains = 0;
    // Different subtrees may fail between two diagnostic samples.
    MemoryTrustLoss invalidSince[MemoryAccounting::kMaxDomains]{};
    MemoryGlobalStats lastTrustedGlobal{};
    MemoryDomainStats lastTrustedDomains[MemoryAccounting::kMaxDomains]{};

    [[nodiscard]] bool GlobalTrusted() const noexcept { return firstInvalid.kind == MemoryFault::None; }
};

struct TrackedMemorySnapshot {
    MemoryGlobalStats global{};
    MemoryDomainStats domains[MemoryAccounting::kMaxDomains]{};
    size_t domainCount = 0;
    MemoryTrust trust{};
    size_t inFlight = 0;
    size_t retained = 0;
    bool stopped = false;
    uint64_t refusedFreeRetryCount = 0;
    uint64_t domainRefusedFreeRetries[MemoryAccounting::kMaxDomains]{};

    [[nodiscard]] bool DomainTrusted(MemoryDomainId id) const noexcept {
        return id < domainCount && id < MemoryAccounting::kMaxDomains &&
               (trust.invalidDomains & (UINT32_C(1) << id)) == 0;
    }

    // These values remain useful for diagnostics after a fault. Consumers must
    // propagate trust, since a frozen value is not a live budget observation.
    [[nodiscard]] const MemoryGlobalStats& ReportGlobal() const noexcept {
        return trust.GlobalTrusted() ? global : trust.lastTrustedGlobal;
    }
    [[nodiscard]] const MemoryDomainStats& ReportDomain(MemoryDomainId id) const noexcept {
        // As with domains[], the caller supplies an existing domain.
        return DomainTrusted(id) ? domains[id] : trust.lastTrustedDomains[id];
    }
};

// This queue only holds raw storage. Objects have already been destroyed.
// Rejected blocks themselves hold the links, including during OOM. No header,
// fallback allocation or finite retry table is needed on the owner path.
class TrackedOwnerBacklog {
public:
    TrackedOwnerBacklog() noexcept = default;
    TrackedOwnerBacklog(const TrackedOwnerBacklog&) = delete;
    TrackedOwnerBacklog& operator=(const TrackedOwnerBacklog&) = delete;

    [[nodiscard]] bool Empty() const noexcept { return m_head == nullptr; }

    // Only for destruction-time rejects after the ledger has gone away.
    [[nodiscard]] bool DrainDetached(AllocatorContext parent) noexcept {
        if (m_draining) {
            return false;
        }
        m_draining = true;
        while (m_head != nullptr) {
            Link link{};
            memcpy(&link, m_head, sizeof(link));
            if (!parent.DeallocateRaw(m_head, Reserved(link.bytes), link.alignment)) {
                m_draining = false;
                return false;
            }
            m_head = link.next;
        }
        m_draining = false;
        return true;
    }

private:
    friend class TrackedMemorySession;
    struct Link {
        void* next;
        size_t bytes;
        size_t alignment;
        MemoryDomainId domain;
    };

    static constexpr size_t Reserved(size_t bytes) noexcept {
        return bytes < sizeof(Link) ? sizeof(Link) : bytes;
    }

    void Push(void* ptr, size_t bytes, size_t alignment, MemoryDomainId domain) noexcept {
        const Link link{m_head, bytes, alignment, domain};
        // An owner may have requested only byte alignment.
        memcpy(ptr, &link, sizeof(link));
        m_head = ptr;
    }

    void* m_head = nullptr;
    bool m_draining = false;
};

// Bind exactly once per ledger after domain creation. The ledger and parent
// outlive the session, which outlives all forwarding allocators and retained
// blocks. Never reset a live ledger. Supply the operation's monotonic timestamp.
// The host must permit concurrent calls or confine calls to its owner thread.
class TrackedMemorySession {
public:
    static constexpr size_t kMaxInFlight = MemoryAccounting::kMaxDomains;

    TrackedMemorySession(MemoryAccounting& ledger, AllocatorContext parent) noexcept
        : m_ledger(ledger), m_parent(parent) {}
    TrackedMemorySession(const TrackedMemorySession&) = delete;
    TrackedMemorySession& operator=(const TrackedMemorySession&) = delete;

    [[nodiscard]] void* Allocate(MemoryDomainId domain, size_t bytes, size_t alignment,
                                 uint64_t monotonicNs) noexcept {
        return AllocateImpl(domain, bytes, bytes, alignment, monotonicNs);
    }

    // Paired with ReleaseOwned only. A valid release irreversibly transfers
    // ownership from the caller, even when the parent must be retried later.
    [[nodiscard]] void* AllocateOwned(MemoryDomainId domain, size_t bytes, size_t alignment,
                                      uint64_t monotonicNs) noexcept {
        return AllocateImpl(domain, bytes, TrackedOwnerBacklog::Reserved(bytes), alignment, monotonicNs);
    }

    [[nodiscard]] bool ReleaseOwned(MemoryDomainId domain, void* ptr, size_t bytes, size_t alignment,
                                    uint64_t monotonicNs) noexcept {
        if (ptr == nullptr || !m_ledger.IsValidDomain(domain) || !IsValidAlignment(alignment) || !m_parent.IsValid()) {
            return false;
        }
        const size_t reserved = TrackedOwnerBacklog::Reserved(bytes);
        const bool released = m_parent.DeallocateRaw(ptr, reserved, alignment);
        MemoryAccounting::Guard guard(m_ledger);
        if (released) {
            if (!m_ledger.FreeLocked(domain, bytes, reserved)) {
                InvalidateLocked(MemoryFault::DebitRejected, domain, bytes, alignment, monotonicNs);
            }
        } else {
            RecordFaultLocked(MemoryFault::OwnerReleaseRejected, domain, bytes, alignment, monotonicNs);
            m_ownerBacklog->Push(ptr, bytes, alignment, domain);
            ++m_ownedCount;
            RecordRefusedFreeRetryLocked(domain);
        }
        return true;
    }

    // After a successful drain and worker join, immediately before destroying
    // subsystem members. Their destructors can still return storage. The outer
    // owner keeps the queue alive past the ledger's lifetime.
    [[nodiscard]] bool BeginFinalTeardown(TrackedOwnerBacklog& outer) noexcept {
        MemoryAccounting::Guard guard(m_ledger);
        if (m_inFlight != 0 || m_draining || m_ownedCount != 0 || m_retainedCount != 0 || !outer.Empty()) {
            return false;
        }
        m_stopped = true;
        m_ownerBacklog = &outer;
        return true;
    }

private:
    [[nodiscard]] void* AllocateImpl(MemoryDomainId domain, size_t bytes, size_t reserved, size_t alignment,
                                     uint64_t monotonicNs) noexcept {
        {
            MemoryAccounting::Guard guard(m_ledger);
            if (!m_parent.IsValid() || !m_ledger.IsValidDomain(domain) || m_stopped || m_ownedCount != 0) {
                return nullptr;
            }
            // Reserve room for every possible failed undo, including reentry.
            if (!IsValidAlignment(alignment) || m_inFlight == kMaxInFlight) {
                const ErrorCode code = IsValidAlignment(alignment) ? ErrorCode::OutOfCapacity
                                                                  : ErrorCode::InvalidAlignment;
                (void)m_ledger.FailureLocked(domain, bytes, alignment, code);
                return nullptr;
            }
            ++m_inFlight;
        }
        void* ptr = m_parent.AllocateRaw(reserved, alignment);
        {
            MemoryAccounting::Guard guard(m_ledger);
            if (ptr == nullptr) {
                --m_inFlight;
                (void)m_ledger.FailureLocked(domain, bytes, alignment);
                return nullptr;
            }
            if (!m_stopped && m_ledger.AllocateLocked(domain, bytes, reserved)) {
                --m_inFlight;
                return ptr;
            }
            RecordFaultLocked(MemoryFault::RegistrationRejected, domain, bytes, alignment, monotonicNs);
        }

        const bool undone = m_parent.DeallocateRaw(ptr, reserved, alignment);
        MemoryAccounting::Guard guard(m_ledger);
        --m_inFlight;
        if (!undone) {
            m_stopped = true;
            RecordRefusedFreeRetryLocked(domain);
            m_retained[m_retainedCount++] = {ptr, reserved, alignment, domain};
            InvalidateLocked(MemoryFault::RollbackRejected, domain, bytes, alignment, monotonicNs);
        }
        return nullptr;
    }

public:
    // A rejected parent release leaves both the caller's block and ledger
    // intact. Never retry either success result, even when accounting failed.
    [[nodiscard]] TrackedRelease Release(MemoryDomainId domain, void* ptr, size_t bytes,
                                         size_t alignment, uint64_t monotonicNs) noexcept {
        if (ptr == nullptr || !m_ledger.IsValidDomain(domain) || !IsValidAlignment(alignment) ||
            !m_parent.IsValid()) {
            return TrackedRelease::Rejected;
        }
        if (!m_parent.DeallocateRaw(ptr, bytes, alignment)) {
            MemoryAccounting::Guard guard(m_ledger);
            RecordRefusedFreeRetryLocked(domain);
            return TrackedRelease::Rejected;
        }
        MemoryAccounting::Guard guard(m_ledger);
        if (m_ledger.FreeLocked(domain, bytes, bytes)) {
            return TrackedRelease::Released;
        }
        InvalidateLocked(MemoryFault::DebitRejected, domain, bytes, alignment, monotonicNs);
        return TrackedRelease::ReleasedUnaccounted;
    }

    // Owner only, at shutdown after all workers and parent calls have drained.
    // A successful retry never clears the stop latch or rehabilitates samples.
    [[nodiscard]] bool DrainRetained(uint64_t monotonicNs = 0) noexcept {
        for (;;) {
            Block block{};
            TrackedOwnerBacklog::Link link{};
            bool owned = false;
            {
                MemoryAccounting::Guard guard(m_ledger);
                if (m_inFlight != 0 || m_draining) {
                    return false;
                }
                if (m_retainedCount == 0 && m_ownedCount == 0) {
                    return true;
                }
                m_draining = true;
                if (m_ownedCount != 0) {
                    owned = true;
                    void* ptr = m_ownerBacklog->m_head;
                    memcpy(&link, ptr, sizeof(link));
                    m_ownerBacklog->m_head = link.next;
                    block = {ptr, TrackedOwnerBacklog::Reserved(link.bytes), link.alignment, link.domain};
                } else {
                    block = m_retained[m_retainedCount - 1];
                }
            }
            const bool released = m_parent.DeallocateRaw(block.ptr, block.bytes, block.alignment);
            MemoryAccounting::Guard guard(m_ledger);
            m_draining = false;
            if (!released) {
                if (owned) {
                    m_ownerBacklog->Push(block.ptr, link.bytes, link.alignment, link.domain);
                }
                RecordRefusedFreeRetryLocked(block.domain);
                return false;
            }
            if (owned) {
                --m_ownedCount;
                if (!m_ledger.FreeLocked(link.domain, link.bytes, block.bytes)) {
                    InvalidateLocked(MemoryFault::DebitRejected, link.domain, link.bytes, link.alignment, monotonicNs);
                }
            } else {
                m_retained[--m_retainedCount] = {};
            }
        }
    }

    [[nodiscard]] uint64_t RefusedFreeRetryCount() const noexcept {
        MemoryAccounting::Guard guard(m_ledger);
        return m_refusedFreeRetryCount;
    }

    [[nodiscard]] uint64_t RefusedFreeRetryCount(MemoryDomainId domain) const noexcept {
        MemoryAccounting::Guard guard(m_ledger);
        if (!m_ledger.IsValidDomain(domain)) {
            return 0u;
        }
        return m_domainRefusedFreeRetries[domain];
    }

    // Use a caller-owned destination. Only entries below domainCount are valid.
    void CopySnapshot(TrackedMemorySnapshot& out) const noexcept {
        MemoryAccounting::Guard guard(m_ledger);
        CopySnapshotLocked(out);
    }

private:
    friend class MemoryDomainResidencyReport;

    void CopySnapshotLocked(TrackedMemorySnapshot& out) const noexcept {
        out.global = m_ledger.m_global;
        out.refusedFreeRetryCount = m_refusedFreeRetryCount;
        out.domainCount = m_ledger.DomainCount();
        for (size_t i = 0; i < out.domainCount; ++i) {
            out.domains[i] = m_ledger.m_domains[i].stats;
            out.domainRefusedFreeRetries[i] = m_domainRefusedFreeRetries[i];
        }
        out.trust = m_trust;
        out.inFlight = m_inFlight;
        out.retained = m_retainedCount + m_ownedCount;
        out.stopped = m_stopped || m_ownedCount != 0;
    }

    struct Block {
        void* ptr = nullptr;
        size_t bytes = 0;
        size_t alignment = 0;
        MemoryDomainId domain = kInvalidMemoryDomain;
    };

    MemoryFaultEvent RecordFaultLocked(MemoryFault kind, MemoryDomainId domain, size_t bytes,
                                       size_t alignment, uint64_t monotonicNs) noexcept {
        const MemoryFaultEvent event{kind, domain, ++m_faultSequence, monotonicNs, bytes, alignment};
        if (m_trust.firstFault.kind == MemoryFault::None) {
            m_trust.firstFault = event;
        }
        return event;
    }

    void InvalidateLocked(MemoryFault kind, MemoryDomainId domain, size_t bytes,
                          size_t alignment, uint64_t monotonicNs) noexcept {
        const MemoryFaultEvent event = RecordFaultLocked(kind, domain, bytes, alignment, monotonicNs);
        if (m_trust.GlobalTrusted()) {
            m_trust.firstInvalid = event;
            m_trust.lastTrustedGlobal = m_ledger.m_global;
        }
        for (MemoryDomainId id = domain; id != kInvalidMemoryDomain; id = m_ledger.ParentOf(id)) {
            const uint32_t bit = UINT32_C(1) << id;
            if ((m_trust.invalidDomains & bit) == 0) {
                m_trust.lastTrustedDomains[id] = m_ledger.m_domains[id].stats;
                m_trust.invalidSince[id] = {event.sequence, event.monotonicNs};
                m_trust.invalidDomains |= bit;
            }
        }
    }

    void RecordRefusedFreeRetryLocked(MemoryDomainId domain) noexcept {
        if (m_refusedFreeRetryCount != UINT64_MAX) {
            ++m_refusedFreeRetryCount;
        }
        for (MemoryDomainId id = domain; id != kInvalidMemoryDomain; id = m_ledger.ParentOf(id)) {
            if (id < MemoryAccounting::kMaxDomains && m_domainRefusedFreeRetries[id] != UINT64_MAX) {
                ++m_domainRefusedFreeRetries[id];
            }
        }
    }

    MemoryAccounting& m_ledger;
    const AllocatorContext m_parent;
    MemoryTrust m_trust{};
    uint64_t m_faultSequence = 0;
    uint64_t m_refusedFreeRetryCount = 0;
    uint64_t m_domainRefusedFreeRetries[MemoryAccounting::kMaxDomains]{};
    Block m_retained[kMaxInFlight]{};
    size_t m_retainedCount = 0;
    TrackedOwnerBacklog m_localBacklog;
    TrackedOwnerBacklog* m_ownerBacklog = &m_localBacklog;
    size_t m_ownedCount = 0;
    size_t m_inFlight = 0;
    bool m_stopped = false;
    bool m_draining = false;
};

} // namespace nova
