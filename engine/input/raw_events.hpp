#pragma once

#include <foundation.hpp>

#include "key_codes.hpp"

namespace nova::input {
inline constexpr uint32_t kDeviceLimit = 16;
inline constexpr uint32_t kPadLimit = 4;
inline constexpr uint32_t kPressedPointerLimit = 32;
inline constexpr uint32_t kNoSlot = UINT32_MAX;

[[nodiscard]] constexpr uint64_t ComposeHostUs(uint32_t hostUsHi, uint32_t hostUsLo) noexcept {
    return (static_cast<uint64_t>(hostUsHi) << 32u) | static_cast<uint64_t>(hostUsLo);
}
constexpr void SplitHostUs(uint64_t hostUs, uint32_t& outHi, uint32_t& outLo) noexcept {
    outHi = static_cast<uint32_t>(hostUs >> 32u);
    outLo = static_cast<uint32_t>(hostUs & UINT64_C(0xFFFFFFFF));
}
enum class DeviceKind : uint8_t { Keyboard, Mouse, Touch, Gamepad, Virtual };
enum class EventKind : uint8_t {
    Connect,
    Disconnect,
    Down,
    Up,
    Cancel,
    MouseMove,
    TouchMove,
    Axis,
    Resync,
    FocusLost,
    Wheel
};
struct DeviceId {
    uint32_t index = UINT32_MAX;
    uint32_t generation = 0;
    bool operator==(const DeviceId&) const = default;
};
struct InputScope {
    uint64_t session = 0;
    uint64_t world = 0;
    uint16_t player = 0;
    bool operator==(const InputScope&) const = default;
};
struct RouteStamp {
    InputScope scope{};
    uint64_t targetTick = 0;
    uint64_t surfaceRevision = 0;
    uint64_t contextRevision = 0;
    uint64_t mappingRevision = 0;
    bool operator==(const RouteStamp&) const = default;
};
// code is a normalized control, not an OS key code. Pointer values are
// host logical pixels. Axis values are finite signed samples in [-1,1].
// Wheel values are finite signed scroll deltas (deltaX, deltaY).
struct HostEvent {
    DeviceId device{};
    EventKind kind = EventKind::Down;
    uint32_t code = 0;
    Vec2 value{};
    uint64_t pointer = 0;
    bool repeat = false;
    uint8_t modifiers = kModNone;
};
struct RawEvent {
    HostEvent event{};
    RouteStamp stamp{};
    DeviceKind source{};
    uint32_t padSlot = kNoSlot;
    uint64_t sequence = 0;
    uint64_t timestampUs = 0;
};
struct QueueStats {
    uint64_t coalesced = 0;
    uint64_t dropped = 0;
    uint64_t overflows = 0;
    uint64_t resyncs = 0;
    uint64_t stale = 0;
    uint64_t clockResets = 0;
};

// Single owner. No allocation after Initialize. A full ring emits an
// explicit global Resync in place of the ambiguous backlog.
class RawQueue {
public:
    [[nodiscard]] Result<void> Initialize(AllocatorContext allocator, uint32_t capacity = 4096);
    [[nodiscard]] Result<DeviceId> Connect(DeviceKind kind, uint64_t hostUs, RouteStamp stamp);
    [[nodiscard]] Result<void> Push(HostEvent event, uint64_t hostUs, RouteStamp stamp);
    [[nodiscard]] Result<void> Replay(const RawEvent& record);
    [[nodiscard]] bool Pop(RawEvent& out);
    [[nodiscard]] bool Connected(DeviceId id) const;
    [[nodiscard]] Result<uint32_t> PadSlot(DeviceId id) const;
    [[nodiscard]] Result<void> ValidateHostEvent(const HostEvent& event) const;
    void ClearPressedPointer(DeviceId device, uint64_t pointer) noexcept;
    void ClearAllPressedPointers() noexcept;
    const QueueStats& Stats() const {
        return m_stats;
    }
    uint32_t Count() const {
        return m_count;
    }
    uint32_t Capacity() const {
        return uint32_t(m_ring.Size());
    }
    uint32_t HighWater() const {
        return m_highWater;
    }
    uint64_t Sequence() const {
        return m_sequence;
    }

private:
    struct Device {
        DeviceKind kind{};
        uint32_t generation = 0;
        uint32_t slot = kNoSlot;
        bool active = false;
    };
    struct PressedPointer {
        DeviceId device{};
        uint64_t pointer = 0;
        uint32_t depth = 0;
        bool active = false;
    };
    bool Valid(const HostEvent& event, DeviceKind source) const;
    bool CoalesceInhibited(DeviceId device, uint64_t pointer) const noexcept;
    void TrackPointerState(const HostEvent& event, DeviceKind source) noexcept;
    void ClearDevicePointers(uint32_t deviceIndex) noexcept;
    Result<void> Enqueue(RawEvent record, bool allowCoalesce = true);
    RawEvent Normalize(HostEvent event, uint64_t hostUs, RouteStamp stamp);
    Device m_devices[kDeviceLimit]{};
    PressedPointer m_pressed[kPressedPointerLimit]{};
    bool m_pressedOverflow = false;
    Array<RawEvent> m_ring;
    uint32_t m_head = 0;
    uint32_t m_count = 0;
    uint32_t m_highWater = 0;
    uint64_t m_sequence = 0;
    uint64_t m_host = 0;
    uint64_t m_timestamp = 0;
    bool m_clockStarted = false;
    QueueStats m_stats{};
};
} // namespace nova::input
