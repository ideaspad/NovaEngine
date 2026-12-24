#pragma once

#include <atomic>
#include <stddef.h>
#include <stdint.h>

#include "tracked_memory_session.hpp"

namespace nova {

// Opt in at the host boundary when the parent may reject a valid return.
// The parent must outlive this instance, which must outlive all its clients.
// Distinct blocks may be used concurrently if the parent supports it. The
// owner joins workers before draining/closing and keeps both instances alive
// until Close succeeds. Destruction itself does not call the parent.
//
// Capacity covers live allocations and calls in progress, including both sides
// of a container growth. Rejected returns belong to the session's separate
// retry chain. Slots let us reject a wrong address without dereferencing it.
template <size_t Capacity>
class HostOwnedAllocator final : public IAllocator {
    static_assert(Capacity > 0);

public:
    explicit HostOwnedAllocator(AllocatorContext parent) noexcept
        : m_domain(m_ledger.CreateDomain("host")), m_session(m_ledger, parent),
          m_identity(parent.IsValid() ? NextAllocatorInstanceId() : 0) {}

    HostOwnedAllocator(const HostOwnedAllocator&) = delete;
    HostOwnedAllocator& operator=(const HostOwnedAllocator&) = delete;

    [[nodiscard]] uint64_t InstanceId() const noexcept override { return m_identity; }

    [[nodiscard]] AllocatorContext Context() noexcept {
        return m_closing ? AllocatorContext{} : MakeAllocatorContext(*this);
    }

    [[nodiscard]] void* Allocate(size_t bytes, size_t alignment) noexcept override {
        if (!m_identity || m_closing) {
            return nullptr;
        }
        for (Slot& slot : m_slots) {
            void* empty = nullptr;
            if (slot.address.load(std::memory_order_relaxed) != nullptr ||
                !slot.address.compare_exchange_strong(empty, this, std::memory_order_acq_rel)) {
                continue;
            }
            void* ptr = m_session.AllocateOwned(m_domain, bytes, alignment, 0);
            if (ptr != nullptr) {
                slot.bytes = bytes;
                slot.alignment = alignment;
            }
            slot.address.store(ptr, std::memory_order_release);
            return ptr;
        }
        (void)m_ledger.OnFailure(m_domain, bytes, alignment, ErrorCode::OutOfCapacity);
        return nullptr;
    }

    // Returning true transfers ownership even when the parent needs a retry.
    // A false result leaves the original slot and the caller's block intact.
    [[nodiscard]] bool Deallocate(void* ptr, size_t bytes, size_t alignment) noexcept override {
        if (ptr == nullptr || ptr == this) {
            return false;
        }
        for (Slot& slot : m_slots) {
            if (slot.address.load(std::memory_order_relaxed) != ptr) {
                continue;
            }
            void* expected = ptr;
            if (!slot.address.compare_exchange_strong(expected, this, std::memory_order_acq_rel)) {
                continue;
            }
            const bool accepted = slot.bytes == bytes && slot.alignment == alignment &&
                                  m_session.ReleaseOwned(m_domain, ptr, bytes, alignment, 0);
            slot.address.store(accepted ? nullptr : ptr, std::memory_order_release);
            return accepted;
        }
        return false;
    }

    void CopySnapshot(TrackedMemorySnapshot& out) const noexcept {
        m_session.CopySnapshot(out);
        out.stopped = out.stopped || m_closing;
    }

    [[nodiscard]] bool DrainRetained() noexcept { return m_session.DrainRetained(); }

    [[nodiscard]] uint64_t RefusedFreeRetryCount() const noexcept { return m_session.RefusedFreeRetryCount(); }

    // Terminal for new requests, including through previously copied contexts.
    // The caller can still return outstanding blocks and retry Close later.
    [[nodiscard]] bool Close() noexcept {
        m_closing = true;
        for (const Slot& slot : m_slots) {
            if (slot.address.load(std::memory_order_acquire) != nullptr) {
                return false;
            }
        }
        return DrainRetained();
    }

private:
    // nullptr = available, this = reserved by a call, otherwise a live block.
    // Only the reserving call reads or writes the size/alignment pair. No lock
    // is held across a parent callback. As with HeapAllocator the caller must
    // never reuse a returned pointer, even if another block reuses its address.
    struct Slot {
        std::atomic<void*> address{nullptr};
        size_t bytes = 0;
        size_t alignment = 0;
    };

    MemoryAccounting m_ledger;
    const MemoryDomainId m_domain;
    TrackedMemorySession m_session;
    const uint64_t m_identity;
    Slot m_slots[Capacity]{};
    std::atomic<bool> m_closing{false};
};

} // namespace nova
