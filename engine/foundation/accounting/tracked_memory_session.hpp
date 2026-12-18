#pragma once

#include "memory_accounting.hpp"
#include "../memory/allocator.hpp"

namespace nova {

// No per-block metadata. Forward the original pointer, size and alignment.
// Only Released and ReleasedUnaccounted consume a caller's ownership.
enum class TrackedRelease : uint8_t { Rejected, Released, ReleasedUnaccounted };
enum class MemoryFault : uint8_t { None, RegistrationRejected, RollbackRejected, DebitRejected };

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

    [[nodiscard]] bool DomainTrusted(MemoryDomainId id) const noexcept {
        return id < domainCount && id < MemoryAccounting::kMaxDomains &&
               (trust.invalidDomains & (UINT32_C(1) << id)) == 0;
    }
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
        {
            MemoryAccounting::Guard guard(m_ledger);
            if (!m_parent.IsValid() || !m_ledger.IsValidDomain(domain) || m_stopped) {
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
        void* ptr = m_parent.AllocateRaw(bytes, alignment);
        {
            MemoryAccounting::Guard guard(m_ledger);
            if (ptr == nullptr) {
                --m_inFlight;
                (void)m_ledger.FailureLocked(domain, bytes, alignment);
                return nullptr;
            }
            if (!m_stopped && m_ledger.AllocateLocked(domain, bytes, bytes)) {
                --m_inFlight;
                return ptr;
            }
            RecordFaultLocked(MemoryFault::RegistrationRejected, domain, bytes, alignment, monotonicNs);
        }

        const bool undone = m_parent.DeallocateRaw(ptr, bytes, alignment);
        MemoryAccounting::Guard guard(m_ledger);
        --m_inFlight;
        if (!undone) {
            m_stopped = true;
            m_retained[m_retainedCount++] = {ptr, bytes, alignment, domain};
            InvalidateLocked(MemoryFault::RollbackRejected, domain, bytes, alignment, monotonicNs);
        }
        return nullptr;
    }

    // A rejected parent release leaves both the caller's block and ledger
    // intact. Never retry either success result, even when accounting failed.
    [[nodiscard]] TrackedRelease Release(MemoryDomainId domain, void* ptr, size_t bytes,
                                         size_t alignment, uint64_t monotonicNs) noexcept {
        if (!m_ledger.IsValidDomain(domain) || !IsValidAlignment(alignment) ||
            !m_parent.IsValid() || !m_parent.DeallocateRaw(ptr, bytes, alignment)) {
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
    [[nodiscard]] bool DrainRetained() noexcept {
        for (;;) {
            Block block{};
            {
                MemoryAccounting::Guard guard(m_ledger);
                if (m_inFlight != 0 || m_draining) {
                    return false;
                }
                if (m_retainedCount == 0) {
                    return true;
                }
                m_draining = true;
                block = m_retained[m_retainedCount - 1];
            }
            const bool released = m_parent.DeallocateRaw(block.ptr, block.bytes, block.alignment);
            MemoryAccounting::Guard guard(m_ledger);
            m_draining = false;
            if (!released) {
                return false;
            }
            m_retained[--m_retainedCount] = {};
        }
    }

    // Use a caller-owned destination. Only entries below domainCount are valid.
    void CopySnapshot(TrackedMemorySnapshot& out) const noexcept {
        MemoryAccounting::Guard guard(m_ledger);
        out.global = m_ledger.m_global;
        out.domainCount = m_ledger.DomainCount();
        for (size_t i = 0; i < out.domainCount; ++i) {
            out.domains[i] = m_ledger.m_domains[i].stats;
        }
        out.trust = m_trust;
        out.inFlight = m_inFlight;
        out.retained = m_retainedCount;
        out.stopped = m_stopped;
    }

private:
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

    MemoryAccounting& m_ledger;
    const AllocatorContext m_parent;
    MemoryTrust m_trust{};
    uint64_t m_faultSequence = 0;
    Block m_retained[kMaxInFlight]{};
    size_t m_retainedCount = 0;
    size_t m_inFlight = 0;
    bool m_stopped = false;
    bool m_draining = false;
};

} // namespace nova
