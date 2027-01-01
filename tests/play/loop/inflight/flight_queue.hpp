#pragma once

#include <nova/direct.hpp>

#include <string.h>

namespace flight {
namespace res = nova::resources;
namespace draw = nova::direct;
using nova::Status;

constexpr uint32_t kFrames = 10;
constexpr uint32_t kRows = 128;
constexpr uint32_t kSlots = 16;
struct Row {
    uint32_t words[10]{};
};
static_assert(sizeof(Row) == 40 && sizeof(float) == 4);
constexpr uint32_t kPayload = kFrames * kRows * sizeof(Row);

struct Counts {
    uint32_t frames = 0;
    uint32_t bytes = 0;
    uint32_t leases = 0;
    constexpr bool operator==(const Counts&) const noexcept = default;
};

// Scoped to one non-moving queue and its Runtime. The serial never wraps.
struct Ticket {
    uint32_t index = 0;
    uint64_t serial = 0;
    constexpr bool operator==(const Ticket&) const noexcept = default;
};

// One owner thread. Application release of its sole optional CPU view and
// publication of the GPU completion are independent. Neither event can free
// storage with the other still outstanding. No borrowed caller buffers escape.
class Queue {
    struct Binding {
        res::Batch batch{};
        res::Lease lease{};
    };
    struct Slot {
        Row rows[kRows]{};
        Binding bindings[kSlots]{};
        draw::Receipt receipt{};
        uint64_t serial = 0;
        uint64_t scene = 0;
        uint32_t count = 0;
        uint32_t leases = 0;
        bool borrowedOnce = false;
        bool borrowed = false;
        bool observed = false;
        bool notified = false;
    };

public:
    Queue() = default;
    Queue(const Queue&) = delete;
    Queue& operator=(const Queue&) = delete;

    [[nodiscard]] Counts Current() const noexcept { return m_current; }
    [[nodiscard]] Counts Peak() const noexcept { return m_peak; }

    // A successful stage retains one independent lease per distinct slot.
    // The caller keeps batch registrations live through Submit, then may
    // untrack the entire previous scene without releasing these readers.
    [[nodiscard]] Status Stage(res::Store& store, const Row* rows, uint32_t count, uint64_t available,
                               const res::Batch (&textures)[kSlots], uint64_t scene, Ticket& out) noexcept {
        if (!rows || !count || count > kRows || !scene || out.serial || available / sizeof(Row) < count) {
            return Status::Invalid;
        }
        const uint32_t bytes = count * sizeof(Row);
        if (m_current.frames == kFrames || bytes > kPayload - m_current.bytes || m_serial == UINT64_MAX) {
            return Status::Capacity;
        }
        uint32_t index = 0;
        while (index < kFrames && m_slots[index].serial) {
            ++index;
        }
        if (index == kFrames) {
            return Status::Capacity;
        }
        Slot& slot = m_slots[index];
        memcpy(slot.rows, rows, bytes);
        for (uint32_t i = 0; i < count; ++i) {
            const uint32_t* row = slot.rows[i].words;
            if (row[8] >= kSlots) {
                return Reject(store, slot, Status::Invalid);
            }
            for (uint32_t word = 0; word < 6; ++word) {
                if ((row[word] & 0x7f800000u) == 0x7f800000u) {
                    return Reject(store, slot, Status::Invalid);
                }
            }
            Binding& binding = slot.bindings[row[8]];
            if (!binding.lease.serial) {
                binding.batch = textures[row[8]];
                const Status acquired = res::AcquireBatch(store, binding.batch, binding.lease).status;
                if (acquired != Status::Ok) {
                    return Reject(store, slot, acquired);
                }
                ++slot.leases;
            }
        }
        slot.count = count;
        slot.scene = scene;
        slot.serial = ++m_serial;
        ++m_current.frames;
        m_current.bytes += bytes;
        m_current.leases += slot.leases;
        if (m_current.frames > m_peak.frames) {
            m_peak.frames = m_current.frames;
        }
        if (m_current.bytes > m_peak.bytes) {
            m_peak.bytes = m_current.bytes;
        }
        if (m_current.leases > m_peak.leases) {
            m_peak.leases = m_current.leases;
        }
        out = {index, slot.serial};
        return Status::Ok;
    }

    // Once Draw accepts the packet, even a readback/presentation failure
    // needs retirement. A failed Draw remains staged and can be cancelled.
    [[nodiscard]] Status Submit(draw::Display& display, nova::FrameToken frame, Ticket id,
                                draw::Pixels pixels, draw::Receipt& out) noexcept {
        Slot* slot = Find(id);
        if (!slot) {
            return Status::Stale;
        }
        if (slot->receipt.completion) {
            return Status::Conflict;
        }
        draw::Sprite sprites[kRows]{};
        for (uint32_t i = 0; i < slot->count; ++i) {
            const uint32_t* row = slot->rows[i].words;
            const Binding& binding = slot->bindings[row[8]];
            float matrix[6];
            memcpy(matrix, row, sizeof(matrix));
            sprites[i] = {binding.batch, binding.lease, matrix[0], matrix[1], matrix[2],
                          matrix[3], matrix[4], matrix[5], row[6]};
        }
        const Status submitted = draw::Draw(display, frame, sprites, slot->count, pixels, slot->receipt);
        if (submitted == Status::Ok) {
            out = slot->receipt;
        }
        return submitted;
    }

    [[nodiscard]] Status Borrow(Ticket id, const Row*& rows, uint32_t& count) noexcept {
        Slot* slot = Find(id);
        if (!slot) {
            return Status::Stale;
        }
        // Never recycle a view within the same ticket. A duplicate Return
        // must not release a subsequent reader before retirement.
        if (slot->borrowedOnce) {
            return Status::Conflict;
        }
        slot->borrowedOnce = true;
        slot->borrowed = true;
        rows = slot->rows;
        count = slot->count;
        return Status::Ok;
    }

    [[nodiscard]] Status Return(Ticket id) noexcept {
        Slot* slot = Find(id);
        if (!slot || !slot->borrowed) {
            return Status::Stale;
        }
        slot->borrowed = false;
        return Status::Ok;
    }

    [[nodiscard]] Status Observe(draw::Display& display, Ticket id, bool& complete) noexcept {
        Slot* slot = Find(id);
        if (!slot) {
            return Status::Stale;
        }
        const Status status = draw::Completed(display, slot->receipt, complete);
        if (status == Status::Ok && complete) {
            slot->observed = true;
        }
        return status;
    }

    // Report the original scene to the caller. Retirement of an old scene
    // must never acknowledge the new scene's gameplay or award callbacks.
    [[nodiscard]] Status Notify(Ticket id, uint64_t& scene) noexcept {
        Slot* slot = Find(id);
        if (!slot || slot->notified) {
            return Status::Stale;
        }
        if (!slot->observed) {
            return Status::Pending;
        }
        scene = slot->scene;
        slot->notified = true;
        return Status::Ok;
    }

    [[nodiscard]] Status Retire(res::Store& store, Ticket id) noexcept {
        Slot* slot = Find(id);
        if (!slot) {
            return Status::Stale;
        }
        if (slot->borrowed || (slot->receipt.completion && !slot->notified)) {
            return Status::Pending;
        }
        const Status status = Drop(store, *slot);
        if (status == Status::Ok) {
            --m_current.frames;
            m_current.bytes -= slot->count * static_cast<uint32_t>(sizeof(Row));
            m_current.leases -= slot->leases;
            *slot = {};
        }
        return status;
    }

private:
    Slot* Find(Ticket id) noexcept {
        return id.serial && id.index < kFrames && m_slots[id.index].serial == id.serial
            ? &m_slots[id.index] : nullptr;
    }
    static Status Drop(res::Store& store, Slot& slot) noexcept {
        for (Binding& binding : slot.bindings) {
            if (binding.lease.serial) {
                const Status status = res::Release(store, binding.lease).status;
                if (status != Status::Ok) {
                    return status;
                }
            }
        }
        return Status::Ok;
    }
    static Status Reject(res::Store& store, Slot& slot, Status reason) noexcept {
        const Status status = Drop(store, slot);
        if (status == Status::Ok) {
            slot = {};
        }
        return status == Status::Ok ? reason : status;
    }

    Slot m_slots[kFrames]{};
    uint64_t m_serial = 0;
    Counts m_current{};
    Counts m_peak{};
};
static_assert(sizeof(Queue) <= 96 * 1024);
} // namespace flight
