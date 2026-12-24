#include "raw_events.hpp"

#include <math.h>

namespace nova::input {
namespace {
Error Bad(ErrorCode code, const char* why) {
    return {code, "RawQueue", why};
}
bool Move(EventKind kind) {
    return kind == EventKind::MouseMove || kind == EventKind::TouchMove;
}
} // namespace
Result<void> RawQueue::Initialize(AllocatorContext allocator, uint32_t capacity) {
    if (!allocator.IsValid() || !capacity || capacity > 65536 || Capacity()) {
        return Bad(ErrorCode::InvalidArgument, "ring capacity");
    }
    Array<RawEvent> ring(allocator);
    if (!ring.Reserve(capacity)) {
        return Bad(ErrorCode::OutOfMemory, "event ring");
    }
    for (uint32_t i = 0; i < capacity; ++i) {
        if (!ring.TryEmplaceBack()) {
            return Bad(ErrorCode::OutOfMemory, "ring slots");
        }
    }
    m_ring = std::move(ring);
    return {};
}
bool RawQueue::Connected(DeviceId id) const {
    return id.index < kDeviceLimit && m_devices[id.index].active && m_devices[id.index].generation == id.generation;
}
Result<uint32_t> RawQueue::PadSlot(DeviceId id) const {
    if (!Connected(id) || m_devices[id.index].kind != DeviceKind::Gamepad) {
        return Bad(ErrorCode::InvalidHandle, "gamepad");
    }
    return m_devices[id.index].slot;
}
RawEvent RawQueue::Normalize(HostEvent event, uint64_t now, RouteStamp stamp) {
    if (m_clockStarted) {
        if (now < m_host) {
            ++m_stats.clockResets;
        } else {
            const uint64_t delta = now - m_host;
            m_timestamp = delta > UINT64_MAX - m_timestamp ? UINT64_MAX : m_timestamp + delta;
        }
    }
    m_clockStarted = event.kind != EventKind::FocusLost;
    m_host = now;
    RawEvent record{};
    record.event = event;
    record.stamp = stamp;
    if (Connected(event.device)) {
        record.source = m_devices[event.device.index].kind;
        record.padSlot = m_devices[event.device.index].slot;
    }
    record.sequence = ++m_sequence;
    record.timestampUs = m_timestamp;
    return record;
}
Result<DeviceId> RawQueue::Connect(DeviceKind kind, uint64_t now, RouteStamp stamp) {
    if (!Capacity() || m_sequence == UINT64_MAX) {
        return Bad(ErrorCode::InvalidState, "connect");
    }
    if (kind > DeviceKind::Virtual) {
        return Bad(ErrorCode::InvalidArgument, "device kind");
    }
    uint32_t slot = kNoSlot;
    if (kind == DeviceKind::Gamepad) {
        bool occupied[kPadLimit]{};
        for (const auto& dev : m_devices) {
            if (dev.active && dev.kind == kind && dev.slot < kPadLimit) {
                occupied[dev.slot] = true;
            }
        }
        for (uint32_t i = 0; i < kPadLimit; ++i) {
            if (!occupied[i]) {
                slot = i;
                break;
            }
        }
        if (slot == kNoSlot) {
            return Bad(ErrorCode::OutOfCapacity, "gamepad slots");
        }
    }
    for (uint32_t i = 0; i < kDeviceLimit; ++i) {
        auto& d = m_devices[i];
        if (d.active || d.generation == UINT32_MAX) {
            continue;
        }
        d = {kind, d.generation + 1, slot, true};
        DeviceId id{i, d.generation};
        auto r = Enqueue(Normalize({id, EventKind::Connect}, now, stamp));
        if (!r) {
            d.active = false;
            d.slot = kNoSlot;
            return r.GetError();
        }
        return id;
    }
    return Bad(ErrorCode::OutOfCapacity, "device slots");
}
bool RawQueue::Valid(const HostEvent& e, DeviceKind kind) const {
    if (!isfinite(e.value.x) || !isfinite(e.value.y) || e.kind > EventKind::Wheel || (e.modifiers & ~kModAll) != 0u) {
        return false;
    }
    if (e.repeat && (e.kind != EventKind::Down || kind != DeviceKind::Keyboard)) {
        return false;
    }
    if (e.kind == EventKind::Axis) {
        return e.code && AbsFloat(e.value.x) <= 1 && AbsFloat(e.value.y) <= 1;
    }
    if (e.kind == EventKind::MouseMove) {
        return kind == DeviceKind::Mouse;
    }
    if (e.kind == EventKind::TouchMove) {
        return kind == DeviceKind::Touch;
    }
    if (e.kind == EventKind::Wheel) {
        return kind == DeviceKind::Mouse || kind == DeviceKind::Virtual;
    }
    if (e.kind == EventKind::Down || e.kind == EventKind::Up) {
        return e.code != 0;
    }
    return true;
}
bool RawQueue::CoalesceInhibited(DeviceId device, uint64_t pointer) const noexcept {
    if (m_pressedOverflow) {
        return true;
    }
    uint32_t activeOnDevice = 0;
    for (const auto& p : m_pressed) {
        if (!p.active || p.device != device) {
            continue;
        }
        if (p.pointer == pointer) {
            return true;
        }
        ++activeOnDevice;
    }
    return activeOnDevice >= 2;
}
void RawQueue::ClearPressedPointer(DeviceId device, uint64_t pointer) noexcept {
    for (auto& p : m_pressed) {
        if (p.active && p.device == device && p.pointer == pointer) {
            p = {};
            break;
        }
    }
}
void RawQueue::ClearDevicePointers(uint32_t deviceIndex) noexcept {
    for (auto& p : m_pressed) {
        if (p.active && p.device.index == deviceIndex) {
            p = {};
        }
    }
}
void RawQueue::ClearAllPressedPointers() noexcept {
    for (auto& p : m_pressed) {
        p = {};
    }
    m_pressedOverflow = false;
}
void RawQueue::TrackPointerState(const HostEvent& event, DeviceKind source) noexcept {
    if (event.kind == EventKind::FocusLost || event.kind == EventKind::Resync) {
        ClearAllPressedPointers();
        return;
    }
    if (event.kind == EventKind::Disconnect) {
        ClearDevicePointers(event.device.index);
        return;
    }
    if (source != DeviceKind::Mouse && source != DeviceKind::Touch) {
        return;
    }
    if (event.kind == EventKind::Down) {
        PressedPointer* freeSlot = nullptr;
        for (auto& p : m_pressed) {
            if (p.active && p.device == event.device && p.pointer == event.pointer) {
                if (p.depth != UINT32_MAX) {
                    ++p.depth;
                }
                return;
            }
            if (!p.active && !freeSlot) {
                freeSlot = &p;
            }
        }
        if (freeSlot) {
            *freeSlot = {event.device, event.pointer, 1u, true};
        } else {
            m_pressedOverflow = true;
        }
        return;
    }
    // A mouse Cancel with a button code ends only that button, like Up.
    // A code-less pointercancel still clears every button on the pointer.
    if (event.kind == EventKind::Up ||
        (source == DeviceKind::Mouse && event.kind == EventKind::Cancel && event.code != 0u)) {
        for (auto& p : m_pressed) {
            if (p.active && p.device == event.device && p.pointer == event.pointer) {
                if (p.depth > 1u) {
                    --p.depth;
                } else {
                    p = {};
                }
                return;
            }
        }
        return;
    }
    if (event.kind == EventKind::Cancel) {
        ClearPressedPointer(event.device, event.pointer);
    }
}
Result<void> RawQueue::ValidateHostEvent(const HostEvent& e) const {
    if (!Capacity() || m_sequence == UINT64_MAX) {
        return Bad(ErrorCode::InvalidState, "queue unavailable");
    }
    if (e.kind > EventKind::Wheel || e.kind == EventKind::Connect || e.kind == EventKind::Resync) {
        return Bad(ErrorCode::InvalidArgument, "reserved or invalid event");
    }
    if (e.kind == EventKind::FocusLost) {
        return {};
    }
    if (!Connected(e.device)) {
        return Bad(ErrorCode::InvalidHandle, "old device generation");
    }
    if (!Valid(e, m_devices[e.device.index].kind)) {
        return Bad(ErrorCode::InvalidArgument, "malformed control");
    }
    return {};
}
Result<void> RawQueue::Push(HostEvent e, uint64_t now, RouteStamp stamp) {
    if (!Capacity() || m_sequence == UINT64_MAX) {
        return Bad(ErrorCode::InvalidState, "queue unavailable");
    }
    if (e.kind > EventKind::Wheel || e.kind == EventKind::Connect || e.kind == EventKind::Resync) {
        return Bad(ErrorCode::InvalidArgument, "reserved or invalid event");
    }
    DeviceKind source = DeviceKind::Keyboard;
    if (e.kind == EventKind::FocusLost) {
        e = {{}, EventKind::FocusLost};
    } else {
        if (!Connected(e.device)) {
            ++m_stats.stale;
            return Bad(ErrorCode::InvalidHandle, "old device generation");
        }
        source = m_devices[e.device.index].kind;
        if (!Valid(e, source)) {
            return Bad(ErrorCode::InvalidArgument, "malformed control");
        }
    }
    const bool allowCoalesce = !Move(e.kind) || !CoalesceInhibited(e.device, e.pointer);
    auto record = Normalize(e, now, stamp);
    if (e.kind == EventKind::Disconnect) {
        m_devices[e.device.index].active = false;
        m_devices[e.device.index].slot = kNoSlot;
    }
    TrackPointerState(e, source);
    return Enqueue(record, allowCoalesce);
}
Result<void> RawQueue::Replay(const RawEvent& record) {
    if (!Capacity()) {
        return Bad(ErrorCode::InvalidState, "queue unavailable");
    }
    if (record.sequence <= m_sequence || record.timestampUs < m_timestamp ||
        record.source > DeviceKind::Virtual || !Valid(record.event, record.source)) {
        return Bad(ErrorCode::InvalidArgument, "raw ordering or sample");
    }
    auto kind = record.event.kind;
    auto id = record.event.device;
    const bool isConnect = (kind == EventKind::Connect);
    if (isConnect) {
        if (id.index >= kDeviceLimit || m_devices[id.index].active || id.generation <= m_devices[id.index].generation) {
            return Bad(ErrorCode::InvalidHandle, "replay device");
        }
        if (record.source == DeviceKind::Gamepad) {
            if (record.padSlot >= kPadLimit) {
                return Bad(ErrorCode::InvalidArgument, "pad slot");
            }
            for (const auto& d : m_devices) {
                if (d.active && d.kind == DeviceKind::Gamepad && d.slot == record.padSlot) {
                    return Bad(ErrorCode::DuplicateKey, "pad occupied");
                }
            }
        } else if (record.padSlot != kNoSlot) {
            return Bad(ErrorCode::InvalidArgument, "pad slot");
        }
        m_devices[id.index] = {record.source, id.generation, record.padSlot, true};
    } else if (kind == EventKind::FocusLost || kind == EventKind::Resync) {
        if (id != DeviceId{} || record.padSlot != kNoSlot) {
            return Bad(ErrorCode::InvalidArgument, "global event metadata");
        }
    } else {
        if (!Connected(id) || m_devices[id.index].kind != record.source || m_devices[id.index].slot != record.padSlot) {
            return Bad(ErrorCode::InvalidHandle, "replay generation");
        }
        if (kind == EventKind::Disconnect) {
            m_devices[id.index].active = false;
            m_devices[id.index].slot = kNoSlot;
        }
    }
    m_timestamp = record.timestampUs;
    m_sequence = record.sequence;
    TrackPointerState(record.event, record.source);
    auto r = Enqueue(record, false);
    if (!r && isConnect) {
        m_devices[id.index].active = false;
        m_devices[id.index].slot = kNoSlot;
    }
    return r;
}
Result<void> RawQueue::Enqueue(RawEvent r, bool allowCoalesce) {
    const uint32_t cap = Capacity();
    if (!cap) {
        return Bad(ErrorCode::InvalidState, "queue unavailable");
    }
    if (allowCoalesce && m_count && Move(r.event.kind)) {
        auto& last = m_ring.Data()[(m_head + m_count - 1) % cap];
        if (last.stamp == r.stamp && last.event.kind == r.event.kind && last.event.device == r.event.device &&
            last.event.pointer == r.event.pointer && last.event.code == r.event.code &&
            last.event.modifiers == r.event.modifiers) {
            last = r;
            ++m_stats.coalesced;
            return {};
        }
    }
    if (m_count == cap) {
        ++m_stats.overflows;
        m_stats.dropped += static_cast<uint64_t>(m_count) + 1u;
        ++m_stats.resyncs;
        ClearAllPressedPointers();
        m_head = 0;
        m_count = 1;
        if (m_count > m_highWater) {
            m_highWater = m_count;
        }
        r.event = {};
        r.event.kind = EventKind::Resync;
        r.source = DeviceKind{};
        r.padSlot = kNoSlot;
        m_ring.Data()[0] = r;
        return Bad(ErrorCode::OutOfCapacity, "event ring resynchronized");
    }
    m_ring.Data()[(m_head + m_count) % cap] = r;
    ++m_count;
    if (m_count > m_highWater) {
        m_highWater = m_count;
    }
    return {};
}
bool RawQueue::Pop(RawEvent& out) {
    const uint32_t cap = Capacity();
    if (!m_count || !cap) {
        return false;
    }
    out = m_ring.Data()[m_head];
    m_head = (m_head + 1) % cap;
    --m_count;
    return true;
}
} // namespace nova::input
