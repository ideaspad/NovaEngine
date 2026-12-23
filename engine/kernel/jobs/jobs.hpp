#pragma once
#include "graph.hpp"
#include <atomic>

namespace nova::jobs {
inline constexpr unsigned kMaxWorkers = 8u;

// Explicit validated worker-thread policy:
// - Auto (-1): clamp(hardware_concurrency - 1, 0, kMaxWorkers) on native, 0 on Emscripten/WASM.
// - InlineZero (0): inline execution with 0 worker threads.
// - 1..kMaxWorkers: explicit worker count clamped to hardware_concurrency - 1 and kMaxWorkers (0 on Emscripten/WASM).
enum class WorkerPolicy : int32_t {
    Auto = -1,
    InlineZero = 0,
};

[[nodiscard]] bool IsValidWorkerPolicy(int32_t policy) noexcept;
[[nodiscard]] unsigned HardwareConcurrency() noexcept;
[[nodiscard]] unsigned ResolveWorkerCount(int32_t policy) noexcept;

// Mark caller-held critical sections that cannot safely enter a pool barrier.
class NoWaitScope {
public:
    NoWaitScope();
    ~NoWaitScope();
    NoWaitScope(const NoWaitScope&) = delete;
    NoWaitScope& operator=(const NoWaitScope&) = delete;
};
struct Identity {
    uint64_t session = 0;
    uint64_t world = 0;
    uint64_t request = 0;
    uint64_t version = 0;
    bool operator==(const Identity&) const = default;
};
struct Metrics {
    unsigned claimed = 0;
    unsigned returned = 0;
    unsigned stolen = 0;
    unsigned peakReady = 0;
    uint64_t sleeps = 0;
    uint64_t wakes = 0;
    uint64_t emptyWakes = 0;
    // Only the first min(returned, kMaxNodes) completed nodes are recorded.
    unsigned completion[kMaxNodes]{};
    unsigned waves = 0;
};
struct CumulativeMetrics {
    uint64_t claimed = 0;
    uint64_t returned = 0;
    uint64_t stolen = 0;
    uint32_t queuePeak = 0;
    uint64_t waves = 0;
    uint64_t sleeps = 0;
    uint64_t wakes = 0;
    uint64_t emptyWakes = 0;
};
struct Chunk {
    unsigned start = 0;
    unsigned count = 0;
};
using RangeWork = Result<void> (*)(void*, Chunk);

// The owner submits and drains one graph at a time. Workers borrow context until Wait.
// Work writes isolated candidates. Release runs once per claim, including failed claims.
class JobSystem {
public:
    using Work = Result<void> (*)(void*, unsigned);
    using Release = void (*)(void*, unsigned);
    JobSystem();
    ~JobSystem();
    // Thread-local barrier policy only. Async submissions may still be valid.
    [[nodiscard]] static bool CanWait() noexcept;
    void Close();
    [[nodiscard]] bool Stop();
    JobSystem(const JobSystem&) = delete;
    JobSystem& operator=(const JobSystem&) = delete;
    // Start requires CanWait(), including when requested is zero.
    // Worker count is best effort. On a thread launch failure, join the partial
    // pool and run inline until Stop/Start. Workers() reports the actual count.
    [[nodiscard]] Result<void> Start(AllocatorContext allocator, unsigned requested);
    // Reconfigure active pool with explicit validated policy (-1=Auto, 0=InlineZero, 1..8).
    // Rejects calls inside job callbacks, NoWaitScope, active batches, or with invalid policy
    // while leaving the existing pool and session intact.
    [[nodiscard]] Result<void> Reconfigure(AllocatorContext allocator, int32_t policy);
    [[nodiscard]] Result<void> Submit(const Plan& plan, Identity ticket, Work work, void* context,
                                      Release release = nullptr);
    [[nodiscard]] Result<bool> Pump(unsigned budget);
    [[nodiscard]] Result<void> Wait(Identity expected);
    [[nodiscard]] Result<void> CancelAndDrain();
    [[nodiscard]] unsigned Workers() const {
        return m_workers;
    }
    [[nodiscard]] Metrics Last() const {
        return m_last;
    }
    [[nodiscard]] CumulativeMetrics TotalMetrics() const noexcept;
    [[nodiscard]] Metrics Progress() const;
    [[nodiscard]] bool CancellationRequested() const;
    [[nodiscard]] bool Busy() const {
        return m_active;
    }

private:
    friend class Batch;
    friend Result<void> ParallelForRange(JobSystem& jobs, Identity ticket, unsigned count, RangeWork work,
                                         void* context, unsigned grain);
    struct Pool;
    Unique<Pool> m_pool;
    Plan m_plan;
    Metrics m_current{};
    Metrics m_last{};
    CumulativeMetrics m_total{};
    uint64_t m_retiredSleeps = 0;
    uint64_t m_retiredWakes = 0;
    uint64_t m_retiredEmptyWakes = 0;
    Identity m_ticket{};
    Work m_work = nullptr;
    Release m_release = nullptr;
    void* m_context = nullptr;
    FixedArray<Error, kMaxNodes> m_errors;
    unsigned m_dependencies[kMaxNodes]{};
    unsigned m_remaining = 0;
    unsigned m_workers = 0;
    unsigned m_ready = 0;
    unsigned m_running = 0;
    std::atomic<bool> m_abortRequested{true};
    bool m_active = false;
    bool m_started = false;
    bool m_closed = false;
    bool m_cancel = false;
    bool m_failed = false;
    [[nodiscard]] Result<void> SubmitPlan(const Plan& plan, Identity ticket, Work work, void* context,
                                         Release release, bool continueRange);
    void Enqueue(unsigned node, unsigned owner);
    unsigned Claim(unsigned worker);
    void Execute(unsigned node);
    unsigned Complete(unsigned node, unsigned worker);
    void Worker(unsigned index);
};

// Zero-allocation, zero-Fact-sort synchronous parallel range execution.
// Empty ranges (count == 0) return Ok after state/argument validation.
// Inline mode (jobs.Workers() == 0) executes chunks directly without Fact staging/sorting or queue overhead.
// Multi-worker mode (jobs.Workers() > 0) dispatches waves of up to kMaxNodes chunks via Submit + Wait.
// Last() counts actual claims/returns across all waves, including a failed final wave.
// Non-zero error.position returned by work is preserved; zero position defaults to global chunk index.
[[nodiscard]] Result<void> ParallelForRange(JobSystem& jobs, Identity ticket, unsigned count, RangeWork work,
                                            void* context, unsigned grain = 256);

struct Fact {
    uint64_t tick = 0;
    uint32_t phase = 0;
    uint32_t producerOrder = 0;
    uint64_t sourceKey = 0;
    uint32_t ordinal = 0;
    bool operator==(const Fact&) const = default;
    [[nodiscard]] bool Before(const Fact& other) const;
};
struct Output {
    uint32_t value = 0;
    Fact fact{};
};
// Input and staged results are owned by the batch. The job system outlives the batch.
// Finish or cancel outside critical sections, on the submitting thread.
// Inputs are frozen before dispatch. Only Finish can publish caller-visible bytes.
class Batch {
public:
    using Transform = Result<void> (*)(void*, unsigned, Chunk, Span<const uint32_t>, Span<Output>);
    explicit Batch(AllocatorContext allocator) : m_frozen(allocator), m_staged(allocator) {}
    ~Batch();
    Batch(const Batch&) = delete;
    Batch& operator=(const Batch&) = delete;
    [[nodiscard]] Result<void> ParallelFor(JobSystem& jobs, Identity ticket, Span<const uint32_t> input,
                                           unsigned resultSlots, Transform transform, void* context,
                                           unsigned grain = 256);
    // Owner-only. Freeze the entire input and dispatch up to slotsPerWave (1..kMaxNodes) chunks.
    // Finish synchronously drives remaining waves. Chunks() and pool metrics describe one wave.
    // Transform receives a global chunk index and input offset. Context must outlive Finish/Cancel.
    // Transform must have no externally visible side effects. Only the final result can publish.
    [[nodiscard]] Result<void> ParallelForWaves(JobSystem& jobs, Identity ticket, Span<const uint32_t> input,
                                                unsigned slotsPerWave, Transform transform, void* context,
                                                unsigned grain = 256);
    [[nodiscard]] Result<void> Finish(Identity current, Span<uint32_t> values, Span<Fact> sorted);
    [[nodiscard]] Result<void> Cancel();
    [[nodiscard]] Span<const Chunk> Chunks() const {
        return m_chunks.AsSpan().First(m_count);
    }

private:
    static Result<void> Run(void* state, unsigned node);
    [[nodiscard]] Result<void> SubmitWave(JobSystem& jobs, Identity ticket, unsigned slots);
    Array<uint32_t> m_frozen;
    Array<Output> m_staged;
    FixedArray<Chunk, kMaxNodes> m_chunks;
    unsigned m_count = 0;
    unsigned m_firstNode = 0;
    unsigned m_grain = 0;
    Transform m_transform = nullptr;
    void* m_context = nullptr;
    JobSystem* m_jobs = nullptr;
};
} // namespace nova::jobs
