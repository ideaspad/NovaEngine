#pragma once
#include "../tick/timeline.hpp"
#include "../world/world.hpp"
namespace nova::scene {
// Schema 1 uses an ordered JSON subset. Error.position is a zero-based byte offset.
[[nodiscard]] Result<String> Encode(const SceneWorld& world, AllocatorContext allocator);

enum class Field : uint8_t {
    Tick = 1,
    Total,
    Random,
    Consumed,
    Delivered,
    Position,
    Remainder,
    Velocity,
    RngState,
    RngIncrement,
    Entities,
    Id,
    Parent,
    Target,
    Score,
    M00,
    M01,
    M02,
    M10,
    M11,
    M12,
    Events,
    EventTick,
    Phase,
    Producer,
    Source,
    Ordinal,
    Amount,
    Commands,
    Kind,
    Subject,
    Destination,
    Sequence
};
struct Difference {
    uint64_t tick = 0;
    Field field = Field::Tick;
    uint32_t index = 0;
    uint64_t expected = 0;
    uint64_t actual = 0;
};
using Bytes = Array<uint8_t>;
[[nodiscard]] Result<Bytes> Canonical(const SceneWorld& world, const Timeline& timeline, AllocatorContext allocator);
[[nodiscard]] Result<Bytes> Canonical(const SceneWorld& world, AllocatorContext allocator);
[[nodiscard]] Result<Optional<Difference>> Compare(Span<const uint8_t> expected, Span<const uint8_t> actual);
[[nodiscard]] Result<Bytes> RecordReplay(const InputLog& log, AllocatorContext allocator);
[[nodiscard]] Result<InputLog> LoadReplay(Span<const uint8_t> bytes, const ReplayHeader& expected);
[[nodiscard]] Result<InputLog> LoadReplay(Span<const uint8_t> bytes, const ReplayHeader& expected,
                                          AllocatorContext allocator);
} // namespace nova::scene
