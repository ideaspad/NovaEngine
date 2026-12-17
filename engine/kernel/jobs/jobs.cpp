#include "jobs.hpp"
#include <stdlib.h>

#if !defined(__EMSCRIPTEN__) && !NOVA_SINGLE_THREADED
#include <condition_variable>
#include <mutex>
#include <thread>
#define NOVA_NATIVE_WORKERS 1
#else
#define NOVA_NATIVE_WORKERS 0
#endif

namespace nova::jobs {
namespace {
constexpr unsigned kMaxWorkers = 8;
thread_local const JobSystem* runningPool = nullptr;
thread_local unsigned noWaitDepth = 0;
Error Fail(ErrorCode code, StringView message) {
    return {code, "Jobs", message};
}
struct Deque {
    unsigned ids[kMaxNodes]{};
    unsigned first = 0;
    unsigned size = 0;
    void Push(unsigned node) {
        ids[(first + size++) % kMaxNodes] = node;
    }
    unsigned Pop(bool steal) {
        --size;
        if (!steal) {
            return ids[(first + size) % kMaxNodes];
        }
        const unsigned id = ids[first];
        first = (first + 1) % kMaxNodes;
        return id;
    }
};
} // namespace
struct JobSystem::Pool {
    Deque queues[kMaxWorkers];
#if NOVA_NATIVE_WORKERS
    std::mutex lock;
    std::condition_variable wake;
    std::condition_variable drained;
    std::thread threads[kMaxWorkers];
    bool stop = false;
    unsigned sleeping = 0;
    uint64_t sleeps = 0;
    uint64_t wakes = 0;
    uint64_t emptyWakes = 0;
#endif
};

JobSystem::JobSystem() = default;
NoWaitScope::NoWaitScope() {
    ++noWaitDepth;
}
NoWaitScope::~NoWaitScope() {
    --noWaitDepth;
}
Metrics JobSystem::Progress() const {
    if (!m_started) {
        return m_last;
    }
#if NOVA_NATIVE_WORKERS
    std::lock_guard<std::mutex> guard(m_pool->lock);
    Metrics snapshot = m_current;
    snapshot.sleeps = m_pool->sleeps;
    snapshot.wakes = m_pool->wakes;
    snapshot.emptyWakes = m_pool->emptyWakes;
    return snapshot;
#else
    return m_current;
#endif
}
bool JobSystem::CancellationRequested() const {
    if (!m_started) {
        return true;
    }
#if NOVA_NATIVE_WORKERS
    std::lock_guard<std::mutex> guard(m_pool->lock);
#endif
    return m_cancel;
}
Result<void> JobSystem::Start(AllocatorContext allocator, unsigned requested) {
    if (m_started) {
        return Fail(ErrorCode::InvalidState, "already started");
    }
    m_pool = MakeUnique<Pool>(allocator);
    if (!m_pool) {
        return Fail(ErrorCode::OutOfMemory, "pool");
    }
    m_current = {};
    m_ready = 0;
    m_running = 0;
    m_active = false;
    m_closed = false;
    m_cancel = false;
    m_failed = false;
    m_remaining.store(0, std::memory_order_relaxed);
#if NOVA_NATIVE_WORKERS
    const unsigned hardware = std::thread::hardware_concurrency();
    const unsigned available = hardware > 1 ? hardware - 1 : 0;
    m_workers = requested < available ? requested : available;
    if (m_workers > kMaxWorkers) {
        m_workers = kMaxWorkers;
    }
    for (unsigned i = 0; i < m_workers; ++i) {
        m_pool->threads[i] = std::thread(&JobSystem::Worker, this, i);
    }
#else
    (void)requested;
#endif
    m_started = true;
    return {};
}
JobSystem::~JobSystem() {
    if (!Stop()) {
        abort(); // Destruction while holding a worker lock cannot safely release borrowed storage.
    }
}
void JobSystem::Close() {
    if (!m_started || runningPool) {
        return;
    }
#if NOVA_NATIVE_WORKERS
    std::lock_guard<std::mutex> guard(m_pool->lock);
#endif
    m_closed = true;
    m_cancel = true;
    if (!m_running) {
        m_remaining.store(0, std::memory_order_release);
    }
}
bool JobSystem::Stop() {
    if (!m_started) {
        return true;
    }
    if (runningPool || noWaitDepth) {
        return false;
    }
    Close();
    (void)CancelAndDrain();
#if NOVA_NATIVE_WORKERS
    {
        std::lock_guard<std::mutex> guard(m_pool->lock);
        m_pool->stop = true;
    }
    m_pool->wake.notify_all();
    for (unsigned i = 0; i < m_workers; ++i) {
        m_pool->threads[i].join();
    }
#endif
    m_pool.Reset();
    m_started = false;
    m_workers = 0;
    return true;
}
void JobSystem::Enqueue(unsigned node, unsigned owner) {
    m_pool->queues[owner].Push(node);
    if (++m_ready > m_current.peakReady) {
        m_current.peakReady = m_ready;
    }
}
Result<void> JobSystem::Submit(const Plan& plan, Identity ticket, Work work, void* context, Release release) {
    if (runningPool || !m_started || m_active || m_closed) {
        return Fail(ErrorCode::InvalidState, "busy or not started");
    }
    if (!plan.Valid() || !work || !ticket.session || !ticket.world || !ticket.request) {
        return Fail(ErrorCode::InvalidArgument, "submission");
    }
#if NOVA_NATIVE_WORKERS
    std::lock_guard<std::mutex> guard(m_pool->lock);
#endif
    m_work = work;
    m_context = context;
    m_release = release;
    m_plan = plan;
    m_ticket = ticket;
    m_cancel = false;
    m_failed = false;
    m_active = true;
    m_current = {};
    m_errors.Fill({});
    m_remaining.store(plan.count, std::memory_order_relaxed);
    for (unsigned i = 0; i < plan.count; ++i) {
        unsigned count = 0;
        for (uint32_t bits = plan.requiresMask[i]; bits; bits &= bits - 1) {
            ++count;
        }
        m_dependencies[i].store(count, std::memory_order_relaxed);
    }
    // Initial work is placed on one deque. Peers steal from the opposite end.
    unsigned newlyReady = 0;
    for (unsigned i = 0; i < plan.count; ++i) {
        const unsigned node = plan.order[i];
        if (!plan.requiresMask[node]) {
            Enqueue(node, 0);
            ++newlyReady;
        }
    }
#if NOVA_NATIVE_WORKERS
    const unsigned toWake = newlyReady < m_pool->sleeping ? newlyReady : m_pool->sleeping;
    m_pool->wakes += toWake;
    for (unsigned i = 0; i < toWake; ++i) {
        m_pool->wake.notify_one();
    }
#else
    (void)newlyReady;
#endif
    return {};
}
unsigned JobSystem::Claim(unsigned worker) {
    for (unsigned offset = 0; offset < (m_workers ? m_workers : 1); ++offset) {
        Deque& queue = m_pool->queues[m_workers ? (worker + offset) % m_workers : 0];
        if (!queue.size) {
            continue;
        }
        --m_ready;
        ++m_running;
        ++m_current.claimed;
        if (offset) {
            ++m_current.stolen;
        }
        return queue.Pop(offset || !m_workers);
    }
    return kMaxNodes;
}
void JobSystem::Execute(unsigned node) {
    runningPool = this;
    const Result<void> result = m_work(m_context, node);
    m_errors[node] = result.GetError();
    if (m_release) {
        m_release(m_context, node);
    }
    runningPool = nullptr;
}
unsigned JobSystem::Complete(unsigned node, unsigned worker) {
    --m_running;
    m_current.completion[m_current.returned++] = node;
    if (!m_errors[node].IsOk()) {
        m_failed = true;
    }
    if (m_failed || m_cancel) {
        if (!m_running) {
            m_remaining.store(0, std::memory_order_release);
        }
        return 0;
    }
    unsigned newlyReady = 0;
    for (unsigned i = 0; i < m_plan.count; ++i) {
        const unsigned next = m_plan.order[i];
        if ((m_plan.requiresMask[next] & (uint32_t{1} << node)) &&
            m_dependencies[next].fetch_sub(1, std::memory_order_acq_rel) == 1) {
            Enqueue(next, worker);
            ++newlyReady;
        }
    }
    m_remaining.fetch_sub(1, std::memory_order_acq_rel);
    return newlyReady;
}
#if NOVA_NATIVE_WORKERS
void JobSystem::Worker(unsigned index) {
    std::unique_lock<std::mutex> guard(m_pool->lock);
    for (;;) {
        while (!m_pool->stop && (!m_ready || m_cancel || m_failed)) {
            ++m_pool->sleeps;
            ++m_pool->sleeping;
            m_pool->wake.wait(guard);
            --m_pool->sleeping;
            if (!m_pool->stop && (!m_ready || m_cancel || m_failed)) {
                ++m_pool->emptyWakes;
            }
        }
        if (m_pool->stop) {
            return;
        }
        const unsigned node = Claim(index);
        guard.unlock();
        Execute(node);
        guard.lock();
        const unsigned newlyReady = Complete(node, index);
        if (newlyReady && m_ready > 1 && !m_cancel && !m_failed && !m_pool->stop) {
            const unsigned othersNeeded = m_ready - 1;
            unsigned toWake = newlyReady < othersNeeded ? newlyReady : othersNeeded;
            if (toWake > m_pool->sleeping) {
                toWake = m_pool->sleeping;
            }
            m_pool->wakes += toWake;
            for (unsigned i = 0; i < toWake; ++i) {
                m_pool->wake.notify_one();
            }
        }
        if (m_remaining.load(std::memory_order_relaxed) == 0) {
            m_pool->drained.notify_all();
        }
    }
}
#endif
Result<bool> JobSystem::Pump(unsigned budget) {
    if (runningPool || !m_active || m_workers) {
        return Fail(ErrorCode::InvalidState, "inline only");
    }
    while (budget && m_ready && !m_failed && !m_cancel) {
        --budget;
        const unsigned node = Claim(0);
        Execute(node);
        (void)Complete(node, 0);
    }
    return m_remaining.load(std::memory_order_acquire) == 0;
}
Result<void> JobSystem::Wait(Identity expected) {
    if (runningPool || noWaitDepth || !m_active) {
        return Fail(ErrorCode::InvalidState, "worker or idle barrier");
    }
    if (!m_workers) {
        (void)Pump(kMaxNodes);
    }
#if NOVA_NATIVE_WORKERS
    std::unique_lock<std::mutex> guard(m_pool->lock);
    while (m_remaining.load(std::memory_order_acquire)) {
        m_pool->drained.wait(guard);
    }
    m_current.sleeps = m_pool->sleeps;
    m_current.wakes = m_pool->wakes;
    m_current.emptyWakes = m_pool->emptyWakes;
#endif
    m_last = m_current;
    m_active = false;
    m_context = nullptr;
    m_release = nullptr;
    m_work = nullptr;
    for (Deque& queue : m_pool->queues) {
        queue = {};
    }
    m_ready = 0;
    if (m_cancel || expected != m_ticket) {
        return Fail(ErrorCode::Canceled, "revoked ticket");
    }
    for (unsigned i = 0; i < m_plan.count; ++i) {
        if (!m_errors[i].IsOk()) {
            Error error = m_errors[i];
            error.position = i;
            return error;
        }
    }
    return {};
}
Result<void> JobSystem::CancelAndDrain() {
    if (runningPool || noWaitDepth) {
        return Fail(ErrorCode::InvalidState, "worker cancellation");
    }
    if (!m_active) {
        return {};
    }
    {
#if NOVA_NATIVE_WORKERS
        std::lock_guard<std::mutex> guard(m_pool->lock);
#endif
        m_cancel = true;
        if (!m_running) {
            m_remaining.store(0, std::memory_order_release);
        }
    }
    return Wait(m_ticket);
}

bool Fact::Before(const Fact& other) const {
    if (tick != other.tick) {
        return tick < other.tick;
    }
    if (phase != other.phase) {
        return phase < other.phase;
    }
    if (producerOrder != other.producerOrder) {
        return producerOrder < other.producerOrder;
    }
    if (sourceKey != other.sourceKey) {
        return sourceKey < other.sourceKey;
    }
    return ordinal < other.ordinal;
}
Batch::~Batch() {
    (void)Cancel();
    if (m_jobs) {
        abort(); // Lifetime violation: still executing against this batch.
    }
}
Result<void> Batch::Run(void* state, unsigned node) {
    Batch& batch = *static_cast<Batch*>(state);
    const Chunk range = batch.m_chunks[node];
    return batch.m_transform(batch.m_context, batch.m_firstNode + node, range,
                             batch.m_frozen.AsSpan().Subspan(range.start, range.count),
                             batch.m_staged.AsSpan().Subspan(range.start, range.count));
}
Result<void> Batch::ParallelFor(JobSystem& jobs, Identity ticket, Span<const uint32_t> input, unsigned resultSlots,
                                Transform transform, void* context, unsigned grain) {
    if (m_jobs || jobs.Busy()) {
        return Fail(ErrorCode::InvalidState, "batch active");
    }
    if (!grain || !transform || input.IsEmpty()) {
        return Fail(ErrorCode::InvalidArgument, "input");
    }
    const size_t count = (input.Size() - 1) / grain + 1;
    if (input.Size() > UINT32_MAX || count > resultSlots || count > kMaxNodes) {
        return Fail(ErrorCode::OutOfCapacity, "slots");
    }
    return ParallelForWaves(jobs, ticket, input, static_cast<unsigned>(count), transform, context, grain);
}
Result<void> Batch::ParallelForWaves(JobSystem& jobs, Identity ticket, Span<const uint32_t> input,
                                     unsigned slotsPerWave, Transform transform, void* context, unsigned grain) {
    if (m_jobs || jobs.Busy()) {
        return Fail(ErrorCode::InvalidState, "batch active");
    }
    if (!grain || !transform || input.IsEmpty()) {
        return Fail(ErrorCode::InvalidArgument, "input");
    }
    if (input.Size() > UINT32_MAX || !slotsPerWave || slotsPerWave > kMaxNodes) {
        return Fail(ErrorCode::OutOfCapacity, "slots");
    }
    if (!m_frozen.Reserve(input.Size()) || !m_staged.Reserve(input.Size())) {
        return Fail(ErrorCode::OutOfMemory, "storage");
    }
    m_frozen.Clear();
    m_staged.Clear();
    for (size_t i = 0; i < input.Size(); ++i) {
        if (!m_frozen.TryPushBack(input[i]) || !m_staged.TryEmplaceBack()) {
            return Fail(ErrorCode::OutOfCapacity, "preflight");
        }
    }
    m_firstNode = 0;
    m_grain = grain;
    m_transform = transform;
    m_context = context;
    return SubmitWave(jobs, ticket, slotsPerWave);
}
Result<void> Batch::SubmitWave(JobSystem& jobs, Identity ticket, unsigned slots) {
    const unsigned total = static_cast<unsigned>(m_frozen.Size());
    const unsigned remaining = (total - 1) / m_grain + 1 - m_firstNode;
    Plan plan;
    plan.count = remaining < slots ? remaining : slots;
    for (unsigned i = 0; i < plan.count; ++i) {
        const unsigned start = (m_firstNode + i) * m_grain;
        const unsigned left = total - start;
        m_chunks[i] = {start, left < m_grain ? left : m_grain};
        plan.order[i] = i;
    }
    m_count = plan.count;
    Result<void> status = jobs.Submit(plan, ticket, Run, this);
    if (status) {
        m_jobs = &jobs;
    } else {
        m_count = 0;
    }
    return status;
}
namespace {
// Heap sort the fact columns in place. Keep values in input order and allocate nothing after dispatch.
void SiftFacts(Output* rows, size_t parent, size_t count) {
    const Fact root = rows[parent].fact;
    while (parent < count / 2) {
        size_t child = 2 * parent + 1;
        if (child + 1 < count && rows[child].fact.Before(rows[child + 1].fact)) {
            ++child;
        }
        if (!root.Before(rows[child].fact)) {
            break;
        }
        rows[parent].fact = rows[child].fact;
        parent = child;
    }
    rows[parent].fact = root;
}
void SortFacts(Span<Output> rows) {
    for (size_t i = rows.Size() / 2; i > 0; --i) {
        SiftFacts(rows.Data(), i - 1, rows.Size());
    }
    for (size_t end = rows.Size(); end > 1; --end) {
        const Fact top = rows[0].fact;
        rows[0].fact = rows[end - 1].fact;
        rows[end - 1].fact = top;
        SiftFacts(rows.Data(), 0, end - 1);
    }
}
} // namespace
Result<void> Batch::Finish(Identity current, Span<uint32_t> values, Span<Fact> sorted) {
    if (!m_jobs) {
        return Fail(ErrorCode::InvalidState, "not submitted");
    }
    // After an owner-side drain, a raw submission can reuse this address as its context.
    if (m_jobs->m_context != this || m_jobs->m_work != Run) {
        m_jobs = nullptr;
        return Fail(ErrorCode::Canceled, "stale batch");
    }
    if (values.Size() < m_staged.Size() || sorted.Size() < m_staged.Size()) {
        return Fail(ErrorCode::BufferTooSmall, "output");
    }
    JobSystem& jobs = *m_jobs;
    for (;;) {
        Result<void> status = jobs.Wait(current);
        if (jobs.Busy()) {
            return status; // Rejected barrier. The owner can retry.
        }
        m_jobs = nullptr;
        if (!status) {
            Error error = status.GetError();
            if (error.code != ErrorCode::Canceled) {
                error.position += m_firstNode;
            }
            return error;
        }
        const Chunk last = m_chunks[m_count - 1];
        if (last.start + last.count == m_frozen.Size()) {
            break;
        }
        m_firstNode += m_count;
        Result<void> submitted = SubmitWave(jobs, current, m_count);
        if (!submitted) {
            return submitted;
        }
    }
    SortFacts(m_staged.AsSpan());
    for (size_t i = 1; i < m_staged.Size(); ++i) {
        if (m_staged.Data()[i - 1].fact == m_staged.Data()[i].fact) {
            return Fail(ErrorCode::DuplicateKey, "fact");
        }
    }
    for (size_t i = 0; i < m_staged.Size(); ++i) {
        values[i] = m_staged.Data()[i].value;
        sorted[i] = m_staged.Data()[i].fact;
    }
    return {};
}
Result<void> Batch::Cancel() {
    if (!m_jobs) {
        return {};
    }
    if (m_jobs->m_context != this || m_jobs->m_work != Run) {
        m_jobs = nullptr;
        return Fail(ErrorCode::Canceled, "stale batch");
    }
    Result<void> result = m_jobs->CancelAndDrain();
    if (!m_jobs->Busy()) {
        m_jobs = nullptr;
    }
    return result;
}
} // namespace nova::jobs
