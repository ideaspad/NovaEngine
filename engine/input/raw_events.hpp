#pragma once

#include <float.h>
#include <stddef.h>

#include <foundation.hpp>

#include "key_codes.hpp"

namespace nova::input {
inline constexpr uint32_t kRawEventsHeaderAbiVersion = 1u;
inline constexpr uint32_t kDeviceLimit = 16;
inline constexpr uint32_t kPadLimit = 4;
inline constexpr uint32_t kPressedPointerLimit = 32;
inline constexpr uint32_t kNoSlot = UINT32_MAX;
inline constexpr uint32_t kDefaultRawQueueCapacity = 4096u;
inline constexpr uint32_t kMaxRawQueueCapacity = 65536u;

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
    [[nodiscard]] Result<void> Initialize(AllocatorContext allocator, uint32_t capacity = kDefaultRawQueueCapacity);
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

// Compile-time validators mirroring RawQueue bounds & event contracts (zero STL, C++20 constexpr).
[[nodiscard]] constexpr bool IsValidDeviceKind(DeviceKind kind) noexcept {
    return static_cast<uint8_t>(kind) <= static_cast<uint8_t>(DeviceKind::Virtual);
}

[[nodiscard]] constexpr bool IsValidEventKind(EventKind kind) noexcept {
    return static_cast<uint8_t>(kind) <= static_cast<uint8_t>(EventKind::Wheel);
}

[[nodiscard]] constexpr bool IsHostPushableEventKind(EventKind kind) noexcept {
    return IsValidEventKind(kind) && kind != EventKind::Connect && kind != EventKind::Resync;
}

[[nodiscard]] constexpr bool IsPointerMoveEventKind(EventKind kind) noexcept {
    return kind == EventKind::MouseMove || kind == EventKind::TouchMove;
}

[[nodiscard]] constexpr bool IsValidDeviceId(DeviceId id) noexcept {
    return id.index < kDeviceLimit && id.generation != 0u;
}

[[nodiscard]] constexpr bool IsValidPadSlot(uint32_t slot) noexcept {
    return slot < kPadLimit;
}

[[nodiscard]] constexpr bool IsValidRawQueueCapacity(uint32_t capacity) noexcept {
    return capacity > 0u && capacity <= kMaxRawQueueCapacity;
}

[[nodiscard]] constexpr bool IsFiniteHostSample(Vec2 value) noexcept {
    return value.x >= -FLT_MAX && value.x <= FLT_MAX && value.y >= -FLT_MAX && value.y <= FLT_MAX;
}

[[nodiscard]] constexpr bool IsValidHostEventSample(const HostEvent& event, DeviceKind source) noexcept {
    if (!IsValidDeviceKind(source) || !IsValidEventKind(event.kind) || !IsValidModifierMask(event.modifiers) ||
        !IsFiniteHostSample(event.value)) {
        return false;
    }
    if (event.repeat && (event.kind != EventKind::Down || source != DeviceKind::Keyboard)) {
        return false;
    }
    if (event.kind == EventKind::Axis) {
        const float ax = event.value.x < 0.0f ? -event.value.x : event.value.x;
        const float ay = event.value.y < 0.0f ? -event.value.y : event.value.y;
        return event.code != 0u && ax <= 1.0f && ay <= 1.0f;
    }
    if (event.kind == EventKind::MouseMove) {
        return source == DeviceKind::Mouse;
    }
    if (event.kind == EventKind::TouchMove) {
        return source == DeviceKind::Touch;
    }
    if (event.kind == EventKind::Wheel) {
        return source == DeviceKind::Mouse || source == DeviceKind::Virtual;
    }
    if (event.kind == EventKind::Down || event.kind == EventKind::Up) {
        return event.code != 0u;
    }
    return true;
}

// ABI-preserving layout, enum, and range invariants.
static_assert(kRawEventsHeaderAbiVersion == 1u && kDeviceLimit == 16u && kPadLimit == 4u &&
                  kPadLimit <= kDeviceLimit && kPressedPointerLimit == 32u && kNoSlot == UINT32_MAX &&
                  kDefaultRawQueueCapacity == 4096u && kMaxRawQueueCapacity == 65536u,
              "RawQueue limits must remain ABI-stable");
static_assert(sizeof(DeviceKind) == 1u && static_cast<uint8_t>(DeviceKind::Keyboard) == 0u &&
                  static_cast<uint8_t>(DeviceKind::Mouse) == 1u && static_cast<uint8_t>(DeviceKind::Touch) == 2u &&
                  static_cast<uint8_t>(DeviceKind::Gamepad) == 3u && static_cast<uint8_t>(DeviceKind::Virtual) == 4u,
              "DeviceKind wire values must remain stable");
static_assert(sizeof(EventKind) == 1u && static_cast<uint8_t>(EventKind::Connect) == 0u &&
                  static_cast<uint8_t>(EventKind::Down) == 2u && static_cast<uint8_t>(EventKind::Resync) == 8u &&
                  static_cast<uint8_t>(EventKind::FocusLost) == 9u && static_cast<uint8_t>(EventKind::Wheel) == 10u,
              "EventKind wire values must remain stable");
static_assert(__is_standard_layout(DeviceId) && __is_trivially_copyable(DeviceId) && sizeof(DeviceId) == 8u &&
                  alignof(DeviceId) == 4u && offsetof(DeviceId, index) == 0u && offsetof(DeviceId, generation) == 4u,
              "DeviceId ABI layout must remain stable");
static_assert(__is_standard_layout(InputScope) && __is_trivially_copyable(InputScope) && sizeof(InputScope) == 24u &&
                  alignof(InputScope) == 8u && offsetof(InputScope, session) == 0u &&
                  offsetof(InputScope, world) == 8u && offsetof(InputScope, player) == 16u,
              "InputScope ABI layout must remain stable");
static_assert(__is_standard_layout(RouteStamp) && __is_trivially_copyable(RouteStamp) && sizeof(RouteStamp) == 56u &&
                  alignof(RouteStamp) == 8u && offsetof(RouteStamp, scope) == 0u &&
                  offsetof(RouteStamp, targetTick) == 24u && offsetof(RouteStamp, mappingRevision) == 48u,
              "RouteStamp ABI layout must remain stable");
static_assert(__is_standard_layout(HostEvent) && __is_trivially_copyable(HostEvent) && sizeof(HostEvent) == 40u &&
                  alignof(HostEvent) == 8u && offsetof(HostEvent, device) == 0u && offsetof(HostEvent, kind) == 8u &&
                  offsetof(HostEvent, code) == 12u && offsetof(HostEvent, value) == 16u &&
                  offsetof(HostEvent, pointer) == 24u && offsetof(HostEvent, repeat) == 32u &&
                  offsetof(HostEvent, modifiers) == 33u,
              "HostEvent ABI layout must remain stable");
static_assert(__is_standard_layout(RawEvent) && __is_trivially_copyable(RawEvent) && sizeof(RawEvent) == 120u &&
                  alignof(RawEvent) == 8u && offsetof(RawEvent, event) == 0u && offsetof(RawEvent, stamp) == 40u &&
                  offsetof(RawEvent, source) == 96u && offsetof(RawEvent, padSlot) == 100u &&
                  offsetof(RawEvent, sequence) == 104u && offsetof(RawEvent, timestampUs) == 112u,
              "RawEvent ABI layout must remain stable");
static_assert(__is_standard_layout(QueueStats) && __is_trivially_copyable(QueueStats) && sizeof(QueueStats) == 48u &&
                  alignof(QueueStats) == 8u,
              "QueueStats ABI layout must remain stable");
static_assert(IsValidDeviceKind(DeviceKind::Keyboard) && IsValidDeviceKind(DeviceKind::Virtual) &&
                  !IsValidDeviceKind(static_cast<DeviceKind>(5u)),
              "IsValidDeviceKind must reject out-of-range values");
static_assert(IsValidEventKind(EventKind::Connect) && IsValidEventKind(EventKind::Wheel) &&
                  !IsValidEventKind(static_cast<EventKind>(11u)) && !IsHostPushableEventKind(EventKind::Connect) &&
                  !IsHostPushableEventKind(EventKind::Resync) && IsHostPushableEventKind(EventKind::Down) &&
                  IsHostPushableEventKind(EventKind::FocusLost) && IsHostPushableEventKind(EventKind::Wheel),
              "EventKind classification must remain accurate");
static_assert(IsPointerMoveEventKind(EventKind::MouseMove) && IsPointerMoveEventKind(EventKind::TouchMove) &&
                  !IsPointerMoveEventKind(EventKind::Wheel),
              "IsPointerMoveEventKind must match MouseMove and TouchMove");
static_assert(!IsValidDeviceId(DeviceId{}) && !IsValidDeviceId(DeviceId{0u, 0u}) &&
                  !IsValidDeviceId(DeviceId{kDeviceLimit, 1u}) && IsValidDeviceId(DeviceId{0u, 1u}) &&
                  IsValidDeviceId(DeviceId{kDeviceLimit - 1u, 1u}),
              "IsValidDeviceId must require index < kDeviceLimit and non-zero generation");
static_assert(IsValidPadSlot(0u) && IsValidPadSlot(kPadLimit - 1u) && !IsValidPadSlot(kPadLimit) &&
                  !IsValidPadSlot(kNoSlot),
              "IsValidPadSlot must enforce [0, kPadLimit)");
static_assert(!IsValidRawQueueCapacity(0u) && IsValidRawQueueCapacity(1u) &&
                  IsValidRawQueueCapacity(kDefaultRawQueueCapacity) && IsValidRawQueueCapacity(kMaxRawQueueCapacity) &&
                  !IsValidRawQueueCapacity(kMaxRawQueueCapacity + 1u),
              "IsValidRawQueueCapacity must enforce [1, kMaxRawQueueCapacity]");
static_assert(ComposeHostUs(0x12345678u, 0x9ABCDEF0u) == UINT64_C(0x123456789ABCDEF0),
              "ComposeHostUs must assemble high/low 32-bit halves without sign extension");
static_assert(IsValidHostEventSample(HostEvent{{0u, 1u}, EventKind::Down, ControlCode(PhysicalKey::Space), {}, 0u,
                                               false, kModNone},
                                     DeviceKind::Keyboard) &&
                  !IsValidHostEventSample(HostEvent{{0u, 1u}, EventKind::Down, 0u, {}, 0u, false, kModNone},
                                          DeviceKind::Keyboard) &&
                  !IsValidHostEventSample(HostEvent{{0u, 1u}, EventKind::MouseMove, 0u, {10.0f, 20.0f}, 0u, false,
                                                    kModNone},
                                          DeviceKind::Touch) &&
                  IsValidHostEventSample(HostEvent{{0u, 1u}, EventKind::TouchMove, 0u, {10.0f, 20.0f}, 1u, false,
                                                   kModNone},
                                         DeviceKind::Touch) &&
                  IsValidHostEventSample(HostEvent{{0u, 1u}, EventKind::Wheel, 0u, {0.0f, -1.0f}, 0u, false, kModNone},
                                         DeviceKind::Mouse) &&
                  !IsValidHostEventSample(HostEvent{{0u, 1u}, EventKind::Wheel, 0u, {0.0f, -1.0f}, 0u, false, kModNone},
                                          DeviceKind::Keyboard) &&
                  IsValidHostEventSample(HostEvent{{0u, 1u}, EventKind::Axis, 1u, {-1.0f, 1.0f}, 0u, false, kModNone},
                                         DeviceKind::Gamepad) &&
                  !IsValidHostEventSample(HostEvent{{0u, 1u}, EventKind::Axis, 1u, {1.01f, 0.0f}, 0u, false, kModNone},
                                          DeviceKind::Gamepad),
              "IsValidHostEventSample must enforce RawQueue validation rules");
} // namespace nova::input
