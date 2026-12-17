#pragma once
#include "../world/entity.hpp"
#include <kernel.hpp>
#include <type_traits>

namespace nova {
class SceneWorld;
struct ExternalCommand {
    uint64_t targetTick = 0;
    uint32_t sourceOrder = 0;
    uint64_t sequence = 0;
    int32_t amount = 0;
    bool operator==(const ExternalCommand&) const = default;
};
static_assert(std::is_trivially_copyable_v<ExternalCommand>);
struct ReplayHeader {
    uint32_t format = 1;
    uint32_t build = 1;
    uint32_t scriptMode = 0;
    uint32_t inputMap = 1;
    uint32_t algorithm = Pcg32::kAlgorithmVersion;
    uint32_t hz = 100;
    uint64_t seed = 42;
    uint64_t stream = 54;
    uint64_t api = 1;
    uint64_t bundle = 1;
    uint64_t sceneHash = 1;
    uint32_t floatMode = 0;
    bool operator==(const ReplayHeader&) const = default;
};
class InputLog {
public:
    static constexpr uint32_t kInlineCapacity = 128;
    static constexpr uint32_t kMaxCommands = 1u << 20;

    explicit InputLog(ReplayHeader header = {}) noexcept : m_header(header) {}
    InputLog(ReplayHeader header, AllocatorContext allocator, uint32_t maxCommands = kMaxCommands) noexcept;
    InputLog(const InputLog& other) noexcept;
    InputLog& operator=(const InputLog& other) noexcept;
    InputLog(InputLog&& other) noexcept;
    InputLog& operator=(InputLog&& other) noexcept;
    ~InputLog() = default;

    void BindAllocator(AllocatorContext allocator, uint32_t maxCommands = kMaxCommands) noexcept;
    [[nodiscard]] Result<void> Reserve(uint32_t capacity);
    [[nodiscard]] Result<void> Record(ExternalCommand command);
    [[nodiscard]] Result<void> RecordBatch(Span<const ExternalCommand> commands);
    [[nodiscard]] Result<void> CopyFrom(const InputLog& other);
    [[nodiscard]] bool HasCopyError() const noexcept {
        return m_copyFailed;
    }
    [[nodiscard]] uint32_t MaxCommands() const noexcept {
        return m_allocator.IsValid() ? m_maxCommands : kInlineCapacity;
    }
    const ReplayHeader& Header() const {
        return m_header;
    }
    Span<const ExternalCommand> Commands() const {
        const ExternalCommand* ptr = m_dynamic.Capacity() ? m_dynamic.Data() : m_inline.Data();
        return Span<const ExternalCommand>(ptr, m_count);
    }

private:
    struct SeenEntry {
        uint64_t sequence = 0;
        uint32_t sourceOrder = 0;
        uint32_t occupied = 0;
    };
    [[nodiscard]] Result<void> EnsureCapacity(uint32_t needed);
    [[nodiscard]] Result<void> RebuildSeenIndex(uint32_t minEntries);
    [[nodiscard]] bool ContainsSeen(uint32_t sourceOrder, uint64_t sequence) const noexcept;
    void InsertSeen(uint32_t sourceOrder, uint64_t sequence) noexcept;
    void ResetSeenFromLive() noexcept;

    ReplayHeader m_header;
    AllocatorContext m_allocator{};
    FixedArray<ExternalCommand, kInlineCapacity> m_inline{};
    Array<ExternalCommand> m_dynamic;
    Array<SeenEntry> m_seen;
    uint32_t m_count = 0;
    uint32_t m_maxCommands = kMaxCommands;
    bool m_copyFailed = false;
};

struct SceneEvent {
    jobs::Fact key{};
    int32_t amount = 0;
};
class EventQueue {
public:
    [[nodiscard]] Result<void> Push(SceneEvent event);
    void Publish();
    Span<const SceneEvent> Read() const {
        return m_pages[m_read].AsSpan().First(m_size[m_read]);
    }

private:
    FixedArray<SceneEvent, 64> m_pages[2];
    unsigned m_size[2]{};
    unsigned m_read = 0;
};
enum class EditKind : uint8_t { Destroy, Reparent };
struct StructuralCommand {
    EditKind kind = EditKind::Destroy;
    EntityHandle subject{};
    EntityHandle parent{};
    uint64_t sequence = 0;
};
class DeferredQueue {
public:
    static constexpr uint32_t kInlineCapacity = 32;
    Span<const StructuralCommand> Pending() const {
        return Span<const StructuralCommand>(PageData(m_write), m_size[m_write]);
    }
    [[nodiscard]] uint32_t Capacity() const noexcept {
        return m_limit;
    }

private:
    friend class SceneWorld;
    [[nodiscard]] Result<void> Reserve(AllocatorContext allocator, uint32_t pageCapacity);
    [[nodiscard]] Result<void> Push(StructuralCommand command);
    Span<const StructuralCommand> Freeze();
    void ClearPending() noexcept {
        m_size[m_write] = 0;
    }
    void ResetDynamic() noexcept {
        m_dynamic.Reset();
        m_limit = kInlineCapacity;
    }
    StructuralCommand* PageData(unsigned page) noexcept {
        return m_dynamic.Size() ? (m_dynamic.Data() + static_cast<size_t>(page) * m_limit) : m_inline[page].Data();
    }
    const StructuralCommand* PageData(unsigned page) const noexcept {
        return m_dynamic.Size() ? (m_dynamic.Data() + static_cast<size_t>(page) * m_limit) : m_inline[page].Data();
    }
    FixedArray<StructuralCommand, kInlineCapacity> m_inline[2];
    Array<StructuralCommand> m_dynamic;
    uint32_t m_limit = kInlineCapacity;
    unsigned m_size[2]{};
    unsigned m_write = 0;
    uint64_t m_next = 0;
};
struct TickState {
    uint64_t tick = 0;
    int32_t total = 0;
    uint32_t random = 0;
    uint32_t consumed = 0;
    uint32_t delivered = 0;
    int32_t position = 0;
    int32_t remainder = 0;
    int32_t velocity = -1;
};
class Timeline {
public:
    using Observer = Callback<Result<void>(const SceneWorld&)>;
    using StageHook = Callback<void(Stage)>;
    [[nodiscard]] Result<void> Configure(const ReplayHeader& expected, const InputLog& input, bool replay);
    [[nodiscard]] Result<void> Submit(ExternalCommand command);
    [[nodiscard]] Result<void> Frame(SceneWorld& world, double dt, bool paused, const EngineConfig& config);
    [[nodiscard]] Result<void> StepFixedTicks(SceneWorld& world, uint32_t count);
    [[nodiscard]] Result<void> Emit(SceneEvent event);
    const TickState& State() const {
        return m_state;
    }
    Pcg32State Random() const {
        return m_rng.Snapshot();
    }
    const InputLog& Log() const {
        return m_log;
    }
    Span<const SceneEvent> Facts() const {
        return m_events.Read();
    }
    uint64_t Confirmations() const {
        return m_confirmed;
    }
    double Dropped() const {
        return m_dropped;
    }
    double Remainder() const {
        return m_accumulator;
    }
    uint64_t FailedTick() const {
        return m_failed;
    }
    uint64_t Pumps() const {
        return m_pumps;
    }
    void SetVelocity(int32_t velocity) {
        m_state.velocity = velocity;
    }
    Observer onTick;
    StageHook onStage;
    Callback<void(const SceneEvent&)> onFact;
    Callback<void(const ExternalCommand&)> onConfirmed;
    Callback<void()> control;

private:
    friend class SceneWorld;
    void BindAllocator(AllocatorContext allocator) noexcept {
        m_log.BindAllocator(allocator);
    }
    Result<void> Single(SceneWorld& world);
    void Invoke(Stage stage);
    InputLog m_log;
    TickState m_state;
    EventQueue m_events;
    Pcg32 m_rng{42, 54};
    uint64_t m_failed = 0;
    uint64_t m_confirmed = 0;
    uint64_t m_pumps = 0;
    double m_accumulator = 0;
    double m_dropped = 0;
    bool m_paused = false;
    bool m_replay = false;
    bool m_running = false;
    bool m_inStep = false;
};
} // namespace nova
