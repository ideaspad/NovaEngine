#include "timeline.hpp"
#include "../world/world.hpp"
#include <math.h>
#include <string.h>
namespace nova {
namespace {
bool Earlier(const ExternalCommand& a, const ExternalCommand& b) {
    if (a.targetTick != b.targetTick) {
        return a.targetTick < b.targetTick;
    }
    if (a.sourceOrder != b.sourceOrder) {
        return a.sourceOrder < b.sourceOrder;
    }
    return a.sequence < b.sequence;
}
uint64_t HashInputKey(uint32_t sourceOrder, uint64_t sequence) noexcept {
    return Mix64(sequence ^ Mix64(static_cast<uint64_t>(sourceOrder) + UINT64_C(0x9E3779B97F4A7C15)));
}
uint32_t ComputeSeenBucketCount(uint32_t entries) noexcept {
    uint32_t target = 256u;
    const uint32_t needed = entries <= (UINT32_MAX / 2u) ? (entries * 2u) : UINT32_MAX;
    while (target < needed && target < (1u << 30)) {
        target <<= 1u;
    }
    return target;
}
void SiftDownCommands(ExternalCommand* data, uint32_t start, uint32_t end) noexcept {
    uint32_t root = start;
    while (root * 2u + 1u < end) {
        const uint32_t child = root * 2u + 1u;
        uint32_t swapIdx = root;
        if (Earlier(data[swapIdx], data[child])) {
            swapIdx = child;
        }
        if (child + 1u < end && Earlier(data[swapIdx], data[child + 1u])) {
            swapIdx = child + 1u;
        }
        if (swapIdx == root) {
            return;
        }
        const ExternalCommand tmp = data[root];
        data[root] = data[swapIdx];
        data[swapIdx] = tmp;
        root = swapIdx;
    }
}
void SortCommands(ExternalCommand* data, uint32_t count) noexcept {
    if (count < 2u) {
        return;
    }
    for (uint32_t start = count / 2u; start > 0u; --start) {
        SiftDownCommands(data, start - 1u, count);
    }
    for (uint32_t end = count - 1u; end > 0u; --end) {
        const ExternalCommand tmp = data[end];
        data[end] = data[0];
        data[0] = tmp;
        SiftDownCommands(data, 0u, end);
    }
}
uint32_t ClampMaxCommands(uint32_t maxCommands) noexcept {
    if (!maxCommands) {
        return InputLog::kInlineCapacity;
    }
    return maxCommands <= InputLog::kMaxCommands ? maxCommands : InputLog::kMaxCommands;
}
struct Guard {
    explicit Guard(bool& flag) : active(flag) {
        active = true;
    }
    ~Guard() {
        active = false;
    }
    bool& active;
};
} // namespace

InputLog::InputLog(ReplayHeader header, AllocatorContext allocator, uint32_t maxCommands) noexcept
    : m_header(header), m_allocator(allocator), m_dynamic(allocator), m_seen(allocator),
      m_maxCommands(ClampMaxCommands(maxCommands)) {}

InputLog::InputLog(const InputLog& other) noexcept
    : m_header(other.m_header), m_allocator(other.m_allocator), m_dynamic(other.m_allocator), m_seen(other.m_allocator),
      m_maxCommands(other.m_maxCommands) {
    if (!CopyFrom(other)) {
        m_count = 0;
        m_copyFailed = true;
    }
}

InputLog& InputLog::operator=(const InputLog& other) noexcept {
    if (this != &other) {
        if (!m_allocator.IsValid()) {
            m_allocator = other.m_allocator;
        }
        m_maxCommands = other.m_maxCommands;
        if (!CopyFrom(other)) {
            m_dynamic.Reset();
            m_seen.Reset();
            m_count = 0;
            m_copyFailed = true;
        }
    }
    return *this;
}

InputLog::InputLog(InputLog&& other) noexcept
    : m_header(other.m_header), m_allocator(other.m_allocator), m_inline(other.m_inline),
      m_dynamic(std::move(other.m_dynamic)), m_seen(std::move(other.m_seen)), m_count(other.m_count),
      m_maxCommands(other.m_maxCommands), m_copyFailed(other.m_copyFailed) {
    other.m_count = 0;
    other.m_copyFailed = false;
}

InputLog& InputLog::operator=(InputLog&& other) noexcept {
    if (this != &other) {
        m_header = other.m_header;
        m_allocator = other.m_allocator;
        m_inline = other.m_inline;
        m_dynamic = std::move(other.m_dynamic);
        m_seen = std::move(other.m_seen);
        m_count = other.m_count;
        m_maxCommands = other.m_maxCommands;
        m_copyFailed = other.m_copyFailed;
        other.m_count = 0;
        other.m_copyFailed = false;
    }
    return *this;
}

void InputLog::BindAllocator(AllocatorContext allocator, uint32_t maxCommands) noexcept {
    if (m_dynamic.Capacity() == 0 && m_seen.Capacity() == 0) {
        m_allocator = allocator;
        m_dynamic = Array<ExternalCommand>(allocator);
        m_seen = Array<SeenEntry>(allocator);
        m_maxCommands = ClampMaxCommands(maxCommands);
    }
}

bool InputLog::ContainsSeen(uint32_t sourceOrder, uint64_t sequence) const noexcept {
    if (m_seen.IsEmpty()) {
        return false;
    }
    const uint32_t mask = static_cast<uint32_t>(m_seen.Size() - 1u);
    uint32_t bucket = static_cast<uint32_t>(HashInputKey(sourceOrder, sequence)) & mask;
    for (;;) {
        const SeenEntry& entry = m_seen.Data()[bucket];
        if (!entry.occupied) {
            return false;
        }
        if (entry.sourceOrder == sourceOrder && entry.sequence == sequence) {
            return true;
        }
        bucket = (bucket + 1u) & mask;
    }
}

void InputLog::InsertSeen(uint32_t sourceOrder, uint64_t sequence) noexcept {
    const uint32_t mask = static_cast<uint32_t>(m_seen.Size() - 1u);
    uint32_t bucket = static_cast<uint32_t>(HashInputKey(sourceOrder, sequence)) & mask;
    while (m_seen.Data()[bucket].occupied) {
        bucket = (bucket + 1u) & mask;
    }
    m_seen.Data()[bucket] = {sequence, sourceOrder, 1u};
}

void InputLog::ResetSeenFromLive() noexcept {
    if (m_seen.IsEmpty()) {
        return;
    }
    for (size_t i = 0; i < m_seen.Size(); ++i) {
        m_seen.Data()[i] = SeenEntry{};
    }
    const Span<const ExternalCommand> live = Commands();
    for (uint32_t i = 0; i < m_count; ++i) {
        InsertSeen(live[i].sourceOrder, live[i].sequence);
    }
}

Result<void> InputLog::RebuildSeenIndex(uint32_t minEntries) {
    const uint32_t buckets = ComputeSeenBucketCount(minEntries);
    if (m_seen.Size() >= buckets) {
        return {};
    }
    Array<SeenEntry> next(m_allocator);
    if (!scene::PrepareColumn(next, buckets)) {
        return scene::Fail(ErrorCode::OutOfMemory, "input index");
    }
    m_seen = std::move(next);
    ResetSeenFromLive();
    return {};
}

Result<void> InputLog::EnsureCapacity(uint32_t needed) {
    if (m_copyFailed) {
        return scene::Fail(ErrorCode::OutOfMemory, "inputs");
    }
    if (needed > MaxCommands()) {
        return scene::Fail(ErrorCode::OutOfCapacity, "inputs");
    }
    if (m_dynamic.Capacity() == 0 && needed <= kInlineCapacity) {
        return {};
    }
    if (!m_allocator.IsValid()) {
        return scene::Fail(ErrorCode::OutOfCapacity, "inputs");
    }
    uint32_t targetCap = m_dynamic.Capacity() ? static_cast<uint32_t>(m_dynamic.Capacity()) : (kInlineCapacity * 2u);
    while (targetCap < needed) {
        targetCap = targetCap <= (m_maxCommands / 2u) ? (targetCap * 2u) : m_maxCommands;
    }
    if (m_dynamic.Capacity() == 0) {
        Array<ExternalCommand> nextDyn(m_allocator);
        if (!nextDyn.Reserve(targetCap)) {
            return scene::Fail(ErrorCode::OutOfMemory, "inputs");
        }
        for (uint32_t i = 0; i < m_count; ++i) {
            (void)nextDyn.TryPushBack(m_inline[i]);
        }
        Array<SeenEntry> nextSeen(m_allocator);
        const uint32_t buckets = ComputeSeenBucketCount(targetCap);
        if (!scene::PrepareColumn(nextSeen, buckets)) {
            return scene::Fail(ErrorCode::OutOfMemory, "input index");
        }
        m_dynamic = std::move(nextDyn);
        m_seen = std::move(nextSeen);
        ResetSeenFromLive();
        return {};
    }
    if (targetCap > m_dynamic.Capacity()) {
        if (!m_dynamic.Reserve(targetCap)) {
            return scene::Fail(ErrorCode::OutOfMemory, "inputs");
        }
    }
    return RebuildSeenIndex(targetCap);
}

Result<void> InputLog::Reserve(uint32_t capacity) {
    return EnsureCapacity(capacity);
}

Result<void> InputLog::CopyFrom(const InputLog& other) {
    if (other.m_copyFailed) {
        return scene::Fail(ErrorCode::OutOfMemory, "inputs");
    }
    const Span<const ExternalCommand> src = other.Commands();
    if (other.m_count <= kInlineCapacity) {
        m_dynamic.Reset();
        m_seen.Reset();
        for (uint32_t i = 0; i < other.m_count; ++i) {
            m_inline[i] = src[i];
        }
        m_header = other.m_header;
        m_count = other.m_count;
        m_copyFailed = false;
        return {};
    }
    const AllocatorContext alloc = m_allocator.IsValid() ? m_allocator : other.m_allocator;
    if (!alloc.IsValid() || other.m_count > m_maxCommands) {
        return scene::Fail(ErrorCode::OutOfCapacity, "inputs");
    }
    Array<ExternalCommand> nextDyn(alloc);
    if (!nextDyn.Reserve(other.m_count)) {
        return scene::Fail(ErrorCode::OutOfMemory, "inputs");
    }
    for (uint32_t i = 0; i < other.m_count; ++i) {
        (void)nextDyn.TryPushBack(src[i]);
    }
    Array<SeenEntry> nextSeen(alloc);
    const uint32_t buckets = ComputeSeenBucketCount(other.m_count);
    if (!scene::PrepareColumn(nextSeen, buckets)) {
        return scene::Fail(ErrorCode::OutOfMemory, "input index");
    }
    m_allocator = alloc;
    m_header = other.m_header;
    m_dynamic = std::move(nextDyn);
    m_seen = std::move(nextSeen);
    m_count = other.m_count;
    m_copyFailed = false;
    ResetSeenFromLive();
    return {};
}

Result<void> InputLog::Record(ExternalCommand command) {
    if (m_copyFailed) {
        return scene::Fail(ErrorCode::OutOfMemory, "inputs");
    }
    if (!command.targetTick) {
        return scene::Fail(ErrorCode::InvalidArgument, "target tick");
    }
    const Span<const ExternalCommand> live = Commands();
    if (!m_seen.IsEmpty()) {
        if (ContainsSeen(command.sourceOrder, command.sequence)) {
            uint32_t dupPos = 0;
            for (uint32_t i = 0; i < m_count; ++i) {
                if (live[i].sourceOrder == command.sourceOrder && live[i].sequence == command.sequence) {
                    dupPos = i;
                    break;
                }
            }
            return scene::Fail(ErrorCode::DuplicateKey, "input", dupPos);
        }
    } else {
        for (uint32_t i = 0; i < m_count; ++i) {
            if (live[i].sourceOrder == command.sourceOrder && live[i].sequence == command.sequence) {
                return scene::Fail(ErrorCode::DuplicateKey, "input", i);
            }
        }
    }
    Result<void> grown = EnsureCapacity(m_count + 1u);
    if (!grown) {
        return grown;
    }
    ExternalCommand* data = nullptr;
    if (m_dynamic.Capacity() != 0) {
        (void)m_dynamic.TryPushBack(command);
        data = m_dynamic.Data();
    } else {
        data = m_inline.Data();
    }
    if (m_count == 0u || !Earlier(command, data[m_count - 1u])) {
        data[m_count] = command;
    } else {
        uint32_t lo = 0;
        uint32_t hi = m_count;
        while (lo < hi) {
            const uint32_t mid = lo + (hi - lo) / 2u;
            if (Earlier(command, data[mid])) {
                hi = mid;
            } else {
                lo = mid + 1u;
            }
        }
        memmove(static_cast<void*>(data + lo + 1u), static_cast<const void*>(data + lo),
                static_cast<size_t>(m_count - lo) * sizeof(ExternalCommand));
        data[lo] = command;
    }
    ++m_count;
    if (!m_seen.IsEmpty()) {
        InsertSeen(command.sourceOrder, command.sequence);
    }
    return {};
}

Result<void> InputLog::RecordBatch(Span<const ExternalCommand> commands) {
    if (m_copyFailed) {
        return scene::Fail(ErrorCode::OutOfMemory, "inputs");
    }
    if (commands.IsEmpty()) {
        return {};
    }
    if (commands.Size() > MaxCommands() || m_count > MaxCommands() - static_cast<uint32_t>(commands.Size())) {
        return scene::Fail(ErrorCode::OutOfCapacity, "inputs");
    }
    const uint32_t batchCount = static_cast<uint32_t>(commands.Size());
    for (uint32_t i = 0; i < batchCount; ++i) {
        if (!commands[i].targetTick) {
            return scene::Fail(ErrorCode::InvalidArgument, "target tick", i);
        }
    }
    const uint32_t total = m_count + batchCount;
    Result<void> grown = EnsureCapacity(total);
    if (!grown) {
        return grown;
    }
    if (!m_seen.IsEmpty()) {
        for (uint32_t i = 0; i < batchCount; ++i) {
            if (ContainsSeen(commands[i].sourceOrder, commands[i].sequence)) {
                ResetSeenFromLive();
                return scene::Fail(ErrorCode::DuplicateKey, "input", i);
            }
            InsertSeen(commands[i].sourceOrder, commands[i].sequence);
        }
    } else {
        const Span<const ExternalCommand> live = Commands();
        for (uint32_t i = 0; i < batchCount; ++i) {
            for (uint32_t j = 0; j < m_count; ++j) {
                if (live[j].sourceOrder == commands[i].sourceOrder && live[j].sequence == commands[i].sequence) {
                    return scene::Fail(ErrorCode::DuplicateKey, "input", j);
                }
            }
            for (uint32_t j = 0; j < i; ++j) {
                if (commands[j].sourceOrder == commands[i].sourceOrder &&
                    commands[j].sequence == commands[i].sequence) {
                    return scene::Fail(ErrorCode::DuplicateKey, "input", i);
                }
            }
        }
    }
    ExternalCommand* data = nullptr;
    if (m_dynamic.Capacity() != 0) {
        for (uint32_t i = 0; i < batchCount; ++i) {
            (void)m_dynamic.TryPushBack(commands[i]);
        }
        data = m_dynamic.Data();
    } else {
        data = m_inline.Data();
        for (uint32_t i = 0; i < batchCount; ++i) {
            data[m_count + i] = commands[i];
        }
    }
    m_count = total;
    SortCommands(data, m_count);
    return {};
}

Result<void> EventQueue::Push(SceneEvent event) {
    const unsigned write = 1 - m_read;
    unsigned& size = m_size[write];
    if (!event.key.tick || event.key.phase > 5) {
        return scene::Fail(ErrorCode::InvalidArgument, "event phase");
    }
    if (size == m_pages[write].Size()) {
        return scene::Fail(ErrorCode::OutOfCapacity, "events");
    }
    auto& page = m_pages[write];
    if (size == 0u || page[size - 1u].key.Before(event.key)) {
        page[size++] = event;
        return {};
    }
    unsigned lo = 0;
    unsigned hi = size;
    while (lo < hi) {
        const unsigned mid = lo + (hi - lo) / 2u;
        if (page[mid].key.Before(event.key)) {
            lo = mid + 1u;
        } else {
            hi = mid;
        }
    }
    if (lo < size && event.key == page[lo].key) {
        return scene::Fail(ErrorCode::DuplicateKey, "fact", lo);
    }
    for (unsigned i = size; i > lo; --i) {
        page[i] = page[i - 1];
    }
    page[lo] = event;
    ++size;
    return {};
}
void EventQueue::Publish() {
    m_size[m_read] = 0;
    m_read = 1 - m_read;
}
Result<void> DeferredQueue::Reserve(AllocatorContext allocator, uint32_t pageCapacity) {
    if (pageCapacity <= kInlineCapacity) {
        return {};
    }
    if (m_size[0] || m_size[1] || !allocator.IsValid() || pageCapacity > kWorldEntityCapacityLimit) {
        return scene::Fail(ErrorCode::InvalidArgument, "deferred capacity");
    }
    Array<StructuralCommand> storage(allocator);
    if (!scene::PrepareColumn(storage, pageCapacity * 2u)) {
        return scene::Fail(ErrorCode::OutOfMemory, "commands");
    }
    m_dynamic = std::move(storage);
    m_limit = pageCapacity;
    return {};
}
Result<void> DeferredQueue::Push(StructuralCommand command) {
    if (m_size[m_write] == m_limit) {
        return scene::Fail(ErrorCode::OutOfCapacity, "commands");
    }
    if (m_next == UINT64_MAX) {
        return scene::Fail(ErrorCode::Overflow, "sequence");
    }
    command.sequence = ++m_next;
    PageData(m_write)[m_size[m_write]++] = command;
    return {};
}
Span<const StructuralCommand> DeferredQueue::Freeze() {
    const Span<const StructuralCommand> batch = Pending();
    m_write = 1 - m_write;
    m_size[m_write] = 0;
    return batch;
}

Result<void> Timeline::Configure(const ReplayHeader& expected, const InputLog& input, bool replay) {
    if (m_state.tick || m_running || m_failed) {
        return scene::Fail(ErrorCode::InvalidState, "timeline started");
    }
    if (input.Header() != expected || expected.format != 1 || expected.algorithm != Pcg32::kAlgorithmVersion ||
        !expected.hz || expected.hz > 1000000 || expected.scriptMode || expected.floatMode) {
        return scene::Fail(ErrorCode::VersionMismatch, "replay header");
    }
    Result<void> copied = m_log.CopyFrom(input);
    if (!copied) {
        return copied;
    }
    m_replay = replay;
    m_rng.Seed(expected.seed, expected.stream);
    return {};
}
Result<void> Timeline::Submit(ExternalCommand command) {
    if (m_replay || m_failed || command.targetTick <= m_state.tick) {
        return scene::Fail(ErrorCode::InvalidState, "late input");
    }
    return m_log.Record(command);
}
Result<void> Timeline::Emit(SceneEvent event) {
    if (!m_inStep || event.key.tick != m_state.tick) {
        return scene::Fail(ErrorCode::InvalidState, "outside simulation");
    }
    Result<void> added = m_events.Push(event);
    if (!added) {
        m_failed = m_state.tick;
    }
    return added;
}
void Timeline::Invoke(Stage stage) {
    if (onStage) {
        onStage.Invoke(stage);
    }
}
Result<void> Timeline::Single(SceneWorld& world) {
    if (m_failed || m_state.tick == UINT64_MAX) {
        return scene::Fail(ErrorCode::InvalidState, "stopped tick");
    }
    ++m_state.tick;
    const uint32_t before = m_state.consumed;
    // The caller stops the timeline on a failed step. Confirm only after observation.
    {
        Guard step(m_inStep);
        const Span<const ExternalCommand> log = m_log.Commands();
        unsigned end = before;
        while (end < log.Size() && log[end].targetTick == m_state.tick) {
            ++end;
        }
        Invoke(Stage::First);
        const auto facts = m_events.Read();
        if (facts.Size() > UINT32_MAX - m_state.delivered) {
            return scene::Fail(ErrorCode::Overflow, "fact count");
        }
        for (size_t i = 0; i < facts.Size(); ++i) {
            if (onFact) {
                onFact.Invoke(facts[i]);
            }
            ++m_state.delivered;
        }
        for (unsigned i = before; i < end; ++i) {
            const ExternalCommand& cmd = log[i];
            if (!CheckedAdd(m_state.total, cmd.amount, m_state.total)) {
                return scene::Fail(ErrorCode::Overflow, "input.total", i);
            }
            Result<void> emitted = Emit({{m_state.tick, 0, cmd.sourceOrder, cmd.sequence, 0}, cmd.amount});
            if (!emitted) {
                return emitted;
            }
            ++m_state.consumed;
        }
        if (m_failed) {
            return scene::Fail(ErrorCode::InvalidState, "producer failure");
        }
        Invoke(Stage::FixedUpdate);
        m_state.random = m_rng.NextU32();
        const int64_t n = int64_t{m_state.remainder} + m_state.velocity;
        const int64_t hz = m_log.Header().hz;
        int64_t delta = 0;
        if (!DivFloor(n, hz, delta) || delta < INT32_MIN || delta > INT32_MAX ||
            !CheckedAdd(m_state.position, static_cast<int32_t>(delta), m_state.position)) {
            return scene::Fail(ErrorCode::Overflow, "position");
        }
        m_state.remainder = static_cast<int32_t>(n - delta * hz);
        if (m_failed) {
            return scene::Fail(ErrorCode::InvalidState, "producer failure");
        }
        Result<void> commit = world.CommitInternal();
        if (!commit) {
            return commit;
        }
        if (m_failed) {
            return scene::Fail(ErrorCode::InvalidState, "commit callback");
        }
        Result<unsigned> refresh = world.Refresh();
        if (!refresh) {
            return refresh.GetError();
        }
        Invoke(Stage::PostUpdate);
        if (m_failed) {
            return scene::Fail(ErrorCode::InvalidState, "producer failure");
        }
        refresh = world.Refresh();
        if (!refresh) {
            return refresh.GetError();
        }
        m_events.Publish();
    }
    if (onTick) {
        Result<void> observed = onTick.Invoke(world);
        if (!observed) {
            return observed;
        }
    }
    if (!m_replay) {
        for (unsigned i = before; onConfirmed && i < m_state.consumed; ++i) {
            onConfirmed.Invoke(m_log.Commands()[i]);
        }
        m_confirmed += m_state.consumed - before;
    }
    return {};
}
Result<void> Timeline::StepFixedTicks(SceneWorld& world, uint32_t count) {
    if (this != &world.time || m_running || m_failed || !world.CanReplace()) {
        return scene::Fail(ErrorCode::InvalidState, "step");
    }
    Guard owner(world.m_stepping);
    Guard running(m_running);
    for (uint32_t i = 0; i < count; ++i) {
        Result<void> status = Single(world);
        if (!status) {
            m_failed = m_state.tick;
            return status;
        }
    }
    return {};
}
Result<void> Timeline::Frame(SceneWorld& world, double dt, bool paused, const EngineConfig& config) {
    const double step = config.fixedDeltaSeconds;
    if (this != &world.time || m_running || m_failed || !world.CanReplace()) {
        return scene::Fail(ErrorCode::InvalidState, "frame");
    }
    if (!isfinite(dt) || dt < 0 || !isfinite(step) || step <= 0 || !isfinite(config.maxFrameDelta) ||
        config.maxFrameDelta <= 0 || !config.maxSubSteps || step != 1.0 / m_log.Header().hz) {
        return scene::Fail(ErrorCode::InvalidArgument, "frame config");
    }
    Guard owner(world.m_stepping);
    Guard running(m_running);
    ++m_pumps;
    if (control) {
        control.Invoke();
    }
    if (paused || m_paused) {
        m_accumulator = 0;
        m_paused = paused;
    } else {
        const double elapsed = dt < config.maxFrameDelta ? dt : config.maxFrameDelta;
        m_dropped += dt - elapsed;
        m_accumulator += elapsed;
        // Avoid losing a step to subtraction roundoff (e.g. 30 ms at 100 Hz).
        const double epsilon = step * 1e-12;
        for (unsigned i = 0; i < config.maxSubSteps && m_accumulator + epsilon >= step; ++i) {
            Result<void> status = Single(world);
            if (!status) {
                m_failed = m_state.tick;
                return status;
            }
            m_accumulator -= step;
            if (m_accumulator < 0) {
                m_accumulator = 0;
            }
        }
        if (m_accumulator + epsilon >= step) {
            double left = fmod(m_accumulator, step);
            if (left + epsilon >= step) {
                left = 0;
            }
            m_dropped += m_accumulator - left;
            m_accumulator = left;
        }
    }
    Invoke(Stage::Update);
    if (!config.headless) {
        Invoke(Stage::Extract);
        Invoke(Stage::Render);
    }
    Invoke(Stage::Last);
    return {};
}
} // namespace nova
