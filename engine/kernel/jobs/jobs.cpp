#include "jobs.hpp"
#include <stdlib.h>

#if !defined(__EMSCRIPTEN__) && (!defined(NOVA_SINGLE_THREADED) || !NOVA_SINGLE_THREADED)
#include <condition_variable>
#include <mutex>
#include <thread>
#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <process.h>
#else
#include <pthread.h>
#endif
#define NOVA_NATIVE_WORKERS 1
#else
#define NOVA_NATIVE_WORKERS 0
#endif

namespace nova::jobs {
namespace {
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
    unsigned PopMinOrder(const unsigned* orderPos) {
        unsigned bestOffset = 0;
        unsigned bestNode = ids[first];
        unsigned bestPos = orderPos[bestNode];
        for (unsigned i = 1; i < size; ++i) {
            const unsigned node = ids[(first + i) % kMaxNodes];
            const unsigned pos = orderPos[node];
            if (pos < bestPos) {
                bestPos = pos;
                bestNode = node;
                bestOffset = i;
            }
        }
        if (bestOffset == 0) {
            --size;
            first = (first + 1) % kMaxNodes;
            return bestNode;
        }
        for (unsigned i = bestOffset; i + 1 < size; ++i) {
            ids[(first + i) % kMaxNodes] = ids[(first + i + 1) % kMaxNodes];
        }
        --size;
        return bestNode;
    }
    unsigned PurgeAtOrAfter(const unsigned* orderPos, unsigned limitPos) {
        unsigned kept = 0;
        unsigned removed = 0;
        unsigned temp[kMaxNodes]{};
        for (unsigned i = 0; i < size; ++i) {
            const unsigned node = ids[(first + i) % kMaxNodes];
            if (orderPos[node] < limitPos) {
                temp[kept++] = node;
            } else {
                ++removed;
            }
        }
        first = 0;
        size = kept;
        for (unsigned i = 0; i < kept; ++i) {
            ids[i] = temp[i];
        }
        return removed;
    }
    void ClearAll() {
        first = 0;
        size = 0;
    }
};
} // namespace
#if NOVA_NATIVE_WORKERS && defined(NOVA_JOB_TEST_HOOKS)
namespace testing {
// Scoped to the submitting thread in the standalone stress binary only.
thread_local unsigned failLaunchIndex = kMaxWorkers;
void FailLaunchAt(unsigned index) {
    failLaunchIndex = index;
}
} // namespace testing
#endif
struct JobSystem::Pool {
    Deque queues[kMaxWorkers];
    unsigned orderPos[kMaxNodes]{};
    unsigned minFailedOrderPos = kMaxNodes;
#if NOVA_NATIVE_WORKERS
    std::mutex lock;
    std::condition_variable wake;
    std::condition_variable drained;
    // Use a fallible launch primitive. std::thread construction cannot report
    // a resource-limit failure to an exception-disabled target.
    struct Thread {
        JobSystem* owner = nullptr;
        unsigned index = 0;
#if defined(_WIN32)
        HANDLE handle = nullptr;
        static unsigned __stdcall Run(void* raw) {
#else
        pthread_t handle{};
        static void* Run(void* raw) {
#endif
            auto& self = *static_cast<Thread*>(raw);
            self.owner->Worker(self.index);
            return 0;
        }
        bool Launch(JobSystem& jobs, unsigned slot) {
            owner = &jobs;
            index = slot;
#if defined(NOVA_JOB_TEST_HOOKS)
            if (testing::failLaunchIndex == slot) {
                return false;
            }
#endif
#if defined(_WIN32)
            handle = reinterpret_cast<HANDLE>(_beginthreadex(nullptr, 0, Run, this, 0, nullptr));
            return handle != nullptr;
#else
            return pthread_create(&handle, nullptr, Run, this) == 0;
#endif
        }
        void Join() {
#if defined(_WIN32)
            if (WaitForSingleObject(handle, INFINITE) != WAIT_OBJECT_0 || !CloseHandle(handle)) {
                abort(); // The pool cannot release storage while a worker may still borrow it.
            }
#else
            if (pthread_join(handle, nullptr) != 0) {
                abort();
            }
#endif
        }
    };
    Thread threads[kMaxWorkers];
    bool stop = false;
    unsigned sleeping = 0;
    uint64_t sleeps = 0;
    uint64_t wakes = 0;
    uint64_t emptyWakes = 0;
    void StopThreads(unsigned started) {
        {
            std::lock_guard<std::mutex> guard(lock);
            stop = true;
        }
        wake.notify_all();
        for (unsigned i = 0; i < started; ++i) {
            threads[i].Join();
        }
    }
#endif
};

JobSystem::JobSystem() = default;
NoWaitScope::NoWaitScope() {
    ++noWaitDepth;
}
NoWaitScope::~NoWaitScope() {
    --noWaitDepth;
}
bool JobSystem::CanWait() noexcept {
    return !runningPool && !noWaitDepth;
}
bool IsValidWorkerPolicy(int32_t policy) noexcept {
    return policy >= static_cast<int32_t>(WorkerPolicy::Auto) && policy <= static_cast<int32_t>(kMaxWorkers);
}
unsigned HardwareConcurrency() noexcept {
#if NOVA_NATIVE_WORKERS
    return std::thread::hardware_concurrency();
#else
    return 1u;
#endif
}
unsigned ResolveWorkerCount(int32_t policy) noexcept {
#if NOVA_NATIVE_WORKERS
    if (!IsValidWorkerPolicy(policy) || policy == 0) {
        return 0u;
    }
    const unsigned hardware = std::thread::hardware_concurrency();
    const unsigned available = hardware > 1u ? hardware - 1u : 0u;
    const unsigned cappedAvailable = available > kMaxWorkers ? kMaxWorkers : available;
    if (policy == static_cast<int32_t>(WorkerPolicy::Auto)) {
        return cappedAvailable;
    }
    const unsigned requested = static_cast<unsigned>(policy);
    return requested < cappedAvailable ? requested : cappedAvailable;
#else
    (void)policy;
    return 0u;
#endif
}
CumulativeMetrics JobSystem::TotalMetrics() const noexcept {
#if NOVA_NATIVE_WORKERS
    if (m_started && m_pool) {
        std::lock_guard<std::mutex> guard(m_pool->lock);
        CumulativeMetrics out = m_total;
        out.sleeps = m_retiredSleeps + m_pool->sleeps;
        out.wakes = m_retiredWakes + m_pool->wakes;
        out.emptyWakes = m_retiredEmptyWakes + m_pool->emptyWakes;
        return out;
    }
#endif
    CumulativeMetrics out = m_total;
    out.sleeps = m_retiredSleeps;
    out.wakes = m_retiredWakes;
    out.emptyWakes = m_retiredEmptyWakes;
    return out;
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
    return m_abortRequested.load(std::memory_order_acquire);
}
Result<void> JobSystem::Start(AllocatorContext allocator, unsigned requested) {
    if (m_started) {
        return Fail(ErrorCode::InvalidState, "already started");
    }
    if (!CanWait()) {
        return Fail(ErrorCode::InvalidState, "worker startup requires a waitable owner");
    }
    m_pool = MakeUnique<Pool>(allocator);
    if (!m_pool) {
        return Fail(ErrorCode::OutOfMemory, "pool");
    }
    m_current = {};
    m_last = {};
    m_total = {};
    m_retiredSleeps = 0;
    m_retiredWakes = 0;
    m_retiredEmptyWakes = 0;
    m_ready = 0;
    m_running = 0;
    m_remaining = 0;
    m_active = false;
    m_closed = false;
    m_cancel = false;
    m_failed = false;
    m_abortRequested.store(false, std::memory_order_release);
#if NOVA_NATIVE_WORKERS
    const unsigned hardware = std::thread::hardware_concurrency();
    const unsigned available = hardware > 1 ? hardware - 1 : 0;
    m_workers = requested < available ? requested : available;
    if (m_workers > kMaxWorkers) {
        m_workers = kMaxWorkers;
    }
    for (unsigned i = 0; i < m_workers; ++i) {
        if (!m_pool->threads[i].Launch(*this, i)) {
            // No submission is possible until Start returns. Joining before
            // publishing the fallback leaves no workers on the inline queue.
            m_pool->StopThreads(i);
            m_workers = 0;
            break;
        }
    }
#else
    (void)requested;
#endif
    m_started = true;
    return {};
}
Result<void> JobSystem::Reconfigure(AllocatorContext allocator, int32_t policy) {
    if (!m_started || !m_pool) {
        return Fail(ErrorCode::InvalidState, "not started");
    }
    if (!CanWait()) {
        return Fail(ErrorCode::InvalidState, "cannot reconfigure inside job callback or NoWaitScope");
    }
    if (!IsValidWorkerPolicy(policy)) {
        return Fail(ErrorCode::InvalidArgument, "invalid worker thread policy");
    }
    if (!allocator.IsValid()) {
        return Fail(ErrorCode::InvalidArgument, "invalid allocator");
    }
    {
#if NOVA_NATIVE_WORKERS
        std::lock_guard<std::mutex> guard(m_pool->lock);
#endif
        if (m_active || m_closed) {
            return Fail(ErrorCode::InvalidState, "busy or closed");
        }
    }
    Unique<Pool> newPool = MakeUnique<Pool>(allocator);
    if (!newPool) {
        return Fail(ErrorCode::OutOfMemory, "pool");
    }
    const unsigned targetWorkers = ResolveWorkerCount(policy);
#if NOVA_NATIVE_WORKERS
    m_pool->StopThreads(m_workers);
    m_retiredSleeps += m_pool->sleeps;
    m_retiredWakes += m_pool->wakes;
    m_retiredEmptyWakes += m_pool->emptyWakes;
#endif
    m_pool = std::move(newPool);
    m_workers = targetWorkers;
    m_ready = 0;
    m_running = 0;
    m_remaining = 0;
    m_cancel = false;
    m_failed = false;
    m_abortRequested.store(false, std::memory_order_release);
#if NOVA_NATIVE_WORKERS
    for (unsigned i = 0; i < m_workers; ++i) {
        if (!m_pool->threads[i].Launch(*this, i)) {
            m_pool->StopThreads(i);
            m_workers = 0;
            break;
        }
    }
#endif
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
    bool notifyDrained = false;
    {
        std::lock_guard<std::mutex> guard(m_pool->lock);
        m_closed = true;
        m_cancel = true;
        m_abortRequested.store(true, std::memory_order_release);
        for (Deque& queue : m_pool->queues) {
            queue.ClearAll();
        }
        m_ready = 0;
        if (!m_running) {
            m_remaining = 0;
            notifyDrained = true;
        }
    }
    if (notifyDrained) {
        m_pool->drained.notify_all();
    }
#else
    m_closed = true;
    m_cancel = true;
    m_abortRequested.store(true, std::memory_order_release);
    for (Deque& queue : m_pool->queues) {
        queue.ClearAll();
    }
    m_ready = 0;
    if (!m_running) {
        m_remaining = 0;
    }
#endif
}
bool JobSystem::Stop() {
    if (!m_started) {
        return true;
    }
    if (!JobSystem::CanWait()) {
        return false;
    }
    Close();
    (void)CancelAndDrain();
#if NOVA_NATIVE_WORKERS
    m_pool->StopThreads(m_workers);
    m_retiredSleeps += m_pool->sleeps;
    m_retiredWakes += m_pool->wakes;
    m_retiredEmptyWakes += m_pool->emptyWakes;
#endif
    m_pool.Reset();
    m_started = false;
    m_workers = 0;
    m_abortRequested.store(true, std::memory_order_release);
    return true;
}
void JobSystem::Enqueue(unsigned node, unsigned owner) {
    m_pool->queues[owner].Push(node);
    if (++m_ready > m_current.peakReady) {
        m_current.peakReady = m_ready;
    }
    if (m_ready > m_total.queuePeak) {
        m_total.queuePeak = m_ready;
    }
}
Result<void> JobSystem::Submit(const Plan& plan, Identity ticket, Work work, void* context, Release release) {
    return SubmitPlan(plan, ticket, work, context, release, false);
}
Result<void> JobSystem::SubmitPlan(const Plan& plan, Identity ticket, Work work, void* context, Release release,
                                   bool continueRange) {
    if (runningPool || !m_started || m_active) {
        return Fail(ErrorCode::InvalidState, "busy or not started");
    }
    if (!plan.Valid() || !work || !ticket.session || !ticket.world || !ticket.request) {
        return Fail(ErrorCode::InvalidArgument, "submission");
    }
    unsigned toWake = 0;
    {
#if NOVA_NATIVE_WORKERS
        std::lock_guard<std::mutex> guard(m_pool->lock);
#endif
        if (m_closed) {
            return Fail(ErrorCode::InvalidState, "busy or not started");
        }
        m_work = work;
        m_context = context;
        m_release = release;
        m_plan = plan;
        m_ticket = ticket;
        m_cancel = false;
        m_failed = false;
        m_abortRequested.store(false, std::memory_order_release);
        m_active = true;
        if (!continueRange) {
            m_current = {};
        }
        ++m_current.waves;
        ++m_total.waves;
        m_errors.Fill({});
        m_remaining = plan.count;
        m_pool->minFailedOrderPos = plan.count;
        for (unsigned i = 0; i < kMaxNodes; ++i) {
            m_pool->orderPos[i] = kMaxNodes;
        }
        for (unsigned i = 0; i < plan.count; ++i) {
            m_pool->orderPos[plan.order[i]] = i;
            unsigned count = 0;
            for (uint32_t bits = plan.requiresMask[i]; bits; bits &= bits - 1) {
                ++count;
            }
            m_dependencies[i] = count;
        }
        // Initial work is placed on queue 0 in canonical topological order so
        // inline and multi-worker claims preserve deterministic first-error parity.
        unsigned newlyReady = 0;
        for (unsigned i = 0; i < plan.count; ++i) {
            const unsigned node = plan.order[i];
            if (!plan.requiresMask[node]) {
                Enqueue(node, 0);
                ++newlyReady;
            }
        }
#if NOVA_NATIVE_WORKERS
        toWake = newlyReady < m_pool->sleeping ? newlyReady : m_pool->sleeping;
        m_pool->wakes += toWake;
#else
        (void)newlyReady;
#endif
    }
#if NOVA_NATIVE_WORKERS
    for (unsigned i = 0; i < toWake; ++i) {
        m_pool->wake.notify_one();
    }
#else
    (void)toWake;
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
        ++m_total.claimed;
        if (offset) {
            ++m_current.stolen;
            ++m_total.stolen;
        }
        return queue.PopMinOrder(m_pool->orderPos);
    }
    return kMaxNodes;
}
void JobSystem::Execute(unsigned node) {
    runningPool = this;
    const Result<void> result = m_work(m_context, node);
    m_errors[node] = result.GetError();
    if (!result.IsOk()) {
        // Stop new claims at or after this node in canonical topological order before
        // a potentially slow release callback. Complete still accounts for the failed
        // claim only once its release has returned.
#if NOVA_NATIVE_WORKERS
        std::lock_guard<std::mutex> guard(m_pool->lock);
#endif
        m_failed = true;
        const unsigned pos = m_pool->orderPos[node];
        if (pos < m_pool->minFailedOrderPos) {
            m_pool->minFailedOrderPos = pos;
            const unsigned qCount = m_workers ? m_workers : 1u;
            for (unsigned q = 0; q < qCount; ++q) {
                m_ready -= m_pool->queues[q].PurgeAtOrAfter(m_pool->orderPos, pos);
            }
        }
        m_abortRequested.store(true, std::memory_order_release);
    }
    if (m_release) {
        m_release(m_context, node);
    }
    runningPool = nullptr;
}
unsigned JobSystem::Complete(unsigned node, unsigned worker) {
    --m_running;
    // A subsequent range wave starts only after kMaxNodes returns. Preserve
    // the prefix and keep counting without overrunning its fixed capacity.
    if (m_current.returned < kMaxNodes) {
        m_current.completion[m_current.returned] = node;
    }
    ++m_current.returned;
    ++m_total.returned;
    if (m_cancel) {
        if (!m_running) {
            m_remaining = 0;
        }
        return 0;
    }
    unsigned newlyReady = 0;
    if (m_errors[node].IsOk()) {
        for (unsigned i = 0; i < m_plan.count; ++i) {
            const unsigned next = m_plan.order[i];
            if ((m_plan.requiresMask[next] & (uint32_t{1} << node)) && --m_dependencies[next] == 0) {
                if (!m_failed || i < m_pool->minFailedOrderPos) {
                    Enqueue(next, worker);
                    ++newlyReady;
                }
            }
        }
    }
    if (m_failed) {
        if (!m_running && !m_ready) {
            m_remaining = 0;
        }
    } else {
        --m_remaining;
    }
    return newlyReady;
}
#if NOVA_NATIVE_WORKERS
void JobSystem::Worker(unsigned index) {
    std::unique_lock<std::mutex> guard(m_pool->lock);
    for (;;) {
        while (!m_pool->stop && (!m_ready || m_cancel)) {
            ++m_pool->sleeps;
            ++m_pool->sleeping;
            m_pool->wake.wait(guard);
            --m_pool->sleeping;
            if (!m_pool->stop && (!m_ready || m_cancel)) {
                ++m_pool->emptyWakes;
            }
        }
        if (m_pool->stop) {
            return;
        }
        const unsigned node = Claim(index);
        if (node >= kMaxNodes) {
            continue;
        }
        guard.unlock();
        Execute(node);
        guard.lock();
        const unsigned newlyReady = Complete(node, index);
        unsigned toWake = 0;
        if (newlyReady && m_ready > 1 && !m_cancel && !m_pool->stop) {
            const unsigned othersNeeded = m_ready - 1;
            toWake = newlyReady < othersNeeded ? newlyReady : othersNeeded;
            if (toWake > m_pool->sleeping) {
                toWake = m_pool->sleeping;
            }
            m_pool->wakes += toWake;
        }
        const bool isDrained = (m_remaining == 0);
        if (toWake || isDrained) {
            guard.unlock();
            for (unsigned i = 0; i < toWake; ++i) {
                m_pool->wake.notify_one();
            }
            if (isDrained) {
                m_pool->drained.notify_all();
            }
            guard.lock();
        }
    }
}
#endif
Result<bool> JobSystem::Pump(unsigned budget) {
    if (runningPool || !m_active || m_workers) {
        return Fail(ErrorCode::InvalidState, "inline only");
    }
#if NOVA_NATIVE_WORKERS
    // A native owner may run inline while another thread closes the pool.
    std::unique_lock<std::mutex> guard(m_pool->lock);
#endif
    while (budget && m_ready && !m_cancel) {
        --budget;
        const unsigned node = Claim(0);
        if (node >= kMaxNodes) {
            break;
        }
#if NOVA_NATIVE_WORKERS
        guard.unlock();
#endif
        Execute(node);
#if NOVA_NATIVE_WORKERS
        guard.lock();
#endif
        (void)Complete(node, 0);
    }
    return m_remaining == 0;
}
Result<void> JobSystem::Wait(Identity expected) {
    if (!JobSystem::CanWait() || !m_active) {
        return Fail(ErrorCode::InvalidState, "worker or idle barrier");
    }
    if (!m_workers) {
        (void)Pump(kMaxNodes);
    }
#if NOVA_NATIVE_WORKERS
    std::unique_lock<std::mutex> guard(m_pool->lock);
    while (m_remaining) {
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
    const Error firstError = m_plan.SelectFirstError(m_errors.AsSpan(), true);
    if (!firstError.IsOk()) {
        return firstError;
    }
    return {};
}
Result<void> JobSystem::CancelAndDrain() {
    if (!JobSystem::CanWait()) {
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
        m_abortRequested.store(true, std::memory_order_release);
        for (Deque& queue : m_pool->queues) {
            queue.ClearAll();
        }
        m_ready = 0;
        if (!m_running) {
            m_remaining = 0;
        }
    }
    return Wait(m_ticket);
}

namespace {
struct RangeWaveState {
    RangeWork work = nullptr;
    void* context = nullptr;
    FixedArray<Chunk, kMaxNodes> chunks;
    unsigned firstChunk = 0;

    static Result<void> Run(void* state, unsigned node) {
        RangeWaveState& wave = *static_cast<RangeWaveState*>(state);
        Result<void> status = wave.work(wave.context, wave.chunks[node]);
        if (!status) {
            Error error = status.GetError();
            if (error.position == 0) {
                error.position = wave.firstChunk + node;
            }
            return error;
        }
        return status;
    }
};
} // namespace

Result<void> ParallelForRange(JobSystem& jobs, Identity ticket, unsigned count, RangeWork work, void* context,
                              unsigned grain) {
    if (!JobSystem::CanWait() || !jobs.m_started || jobs.m_active) {
        return Fail(ErrorCode::InvalidState, "busy or not started");
    }
#if NOVA_NATIVE_WORKERS
    std::unique_lock<std::mutex> guard(jobs.m_pool->lock);
#endif
    if (jobs.m_closed) {
        return Fail(ErrorCode::InvalidState, "busy or not started");
    }
    if (!grain || !work || !ticket.session || !ticket.world || !ticket.request) {
        return Fail(ErrorCode::InvalidArgument, "range");
    }
    if (!jobs.m_workers || count == 0) {
        jobs.m_cancel = false;
        jobs.m_failed = false;
        jobs.m_abortRequested.store(false, std::memory_order_release);
        jobs.m_current = {};
        if (count == 0) {
            jobs.m_last = {};
            return {};
        }
        // Single-threaded inline fast path: zero allocation, zero Fact sorting, zero deque overhead.
        jobs.m_active = true;
        jobs.m_ticket = ticket;
        runningPool = &jobs;
        Result<void> status{};
        unsigned start = 0;
        unsigned chunkIndex = 0;
        while (start < count) {
            const unsigned left = count - start;
            const unsigned len = left < grain ? left : grain;
            if ((chunkIndex % kMaxNodes) == 0u) {
                ++jobs.m_current.waves;
                ++jobs.m_total.waves;
            }
            ++jobs.m_current.claimed;
            ++jobs.m_total.claimed;
#if NOVA_NATIVE_WORKERS
            guard.unlock();
#endif
            Result<void> chunkRes = work(context, Chunk{start, len});
#if NOVA_NATIVE_WORKERS
            guard.lock();
#endif
            if (jobs.m_current.returned < kMaxNodes) {
                jobs.m_current.completion[jobs.m_current.returned] = chunkIndex;
            }
            ++jobs.m_current.returned;
            ++jobs.m_total.returned;
            // Match Wait(): Close revokes the ticket even if the claimed
            // callback reports a failure as it returns from cancellation.
            if (jobs.m_cancel) {
                status = Fail(ErrorCode::Canceled, "revoked ticket");
                break;
            }
            if (!chunkRes) {
                jobs.m_failed = true;
                jobs.m_abortRequested.store(true, std::memory_order_release);
                Error error = chunkRes.GetError();
                if (error.position == 0) {
                    error.position = chunkIndex;
                }
                status = error;
                break;
            }
            start += len;
            ++chunkIndex;
        }
        runningPool = nullptr;
        jobs.m_last = jobs.m_current;
        jobs.m_active = false;
        return status;
    }

#if NOVA_NATIVE_WORKERS
    guard.unlock();
#endif
    RangeWaveState wave{};
    wave.work = work;
    wave.context = context;
    unsigned start = 0;
    unsigned chunkBase = 0;
    while (start < count) {
        Plan plan;
        unsigned waveNodes = 0;
        while (start < count && waveNodes < kMaxNodes) {
            const unsigned left = count - start;
            const unsigned len = left < grain ? left : grain;
            wave.chunks[waveNodes] = {start, len};
            plan.order[waveNodes] = waveNodes;
            start += len;
            ++waveNodes;
        }
        plan.count = waveNodes;
        wave.firstChunk = chunkBase;
        Result<void> submitted = jobs.SubmitPlan(plan, ticket, RangeWaveState::Run, &wave, nullptr, chunkBase != 0);
        if (!submitted) {
            return submitted;
        }
        Result<void> waited = jobs.Wait(ticket);
        if (!waited) {
            return waited;
        }
        chunkBase += waveNodes;
    }
    return {};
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
    Result<void> status = batch.m_transform(batch.m_context, batch.m_firstNode + node, range,
                                            batch.m_frozen.AsSpan().Subspan(range.start, range.count),
                                            batch.m_staged.AsSpan().Subspan(range.start, range.count));
    if (!status) {
        Error error = status.GetError();
        if (error.position == 0) {
            error.position = batch.m_firstNode + node;
        }
        return error;
    }
    return status;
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
            return status;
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
