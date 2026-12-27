#include "store.hpp"

namespace nova::resources {
namespace detail {
namespace {
// Only the job table is shared. The owner alone changes subscriptions, holds,
// budgets and diagnostics. Never call into a source or the runtime under this lock.
class JobLock {
public:
    explicit JobLock(Store& store) noexcept : m_mutex(store.mutex) {
        m_mutex.lock();
    }
    ~JobLock() noexcept {
        m_mutex.unlock();
    }
    JobLock(const JobLock&) = delete;
    JobLock& operator=(const JobLock&) = delete;

private:
    std::mutex& m_mutex;
};

Result Expired() noexcept {
    return Fail(Status::Stale, Fault::Expired);
}

// The owner is the only producer of new jobs. An empty slot stays empty
// while we reserve and allocate. Different slices of one block share the read.
Result Attach(Store& store, Catalog& catalog, uint32_t index, Ticket& ticket) noexcept {
    Job* vacant = nullptr;
    {
        JobLock lock(store);
        for (Job& job : store.jobs) {
            if (job.catalog == &catalog && job.entry == index && !job.cancelled) {
                ticket = job.ticket;
                return {};
            }
            if (!vacant && job.state == WorkState::Empty) {
                vacant = &job;
            }
        }
    }
    const Directory& directory = catalog.directory;
    const Entry& entry = directory.entries[index];
    if (!vacant || store.nextTicket == UINT64_MAX) {
        return Fail(Status::Capacity, Fault::WorkLimit, entry.pack, entry.guid, 0, 1);
    }
    Result result = Reserve(store, entry.bytes, true);
    if (result.status != Status::Ok) {
        result.file = entry.pack;
        if (!result.guid) {
            result.guid = entry.guid;
        }
        return result;
    }
    Job fresh{};
    if (!fresh.data.Allocate(directory.allocator, entry.bytes)) {
        Return(store, entry.bytes, true);
        return Fail(Status::Capacity, Fault::Memory, entry.pack, entry.guid, 0, entry.bytes);
    }
    ticket = {store.runtime, directory.info.version.mount, ++store.nextTicket};
    fresh.ticket = ticket;
    fresh.state = WorkState::Queued;
    fresh.catalog = &catalog;
    fresh.entry = index;
    {
        JobLock lock(store);
        *vacant = std::move(fresh);
    }
    ++store.stats.work;
    return {};
}

void CancelJob(Store& store, Job& job, bool deferRunning = false) noexcept {
    Source source{};
    uint64_t serial = 0;
    Buffer discard{};
    {
        JobLock lock(store);
        // Publication cannot call the source. Leave an in-progress read for
        // maintenance, or let it finish and discard it by catalog identity.
        if (job.state == WorkState::Empty || job.cancelled || (deferRunning && job.state == WorkState::Running)) {
            return;
        }
        job.cancelled = true;
        if (job.state == WorkState::Queued) {
            discard = std::move(job.data);
            job = {};
        } else if (job.state == WorkState::Running) {
            source = job.catalog->directory.source;
            serial = job.ticket.serial;
        }
    }
    if (discard.data) {
        Return(store, discard.size, true);
        --store.stats.work;
    }
    if (source.cancel) {
        source.cancel(source.context, serial);
    }
}

void CancelOldJobs(Store& store, bool deferRunning) noexcept {
    if (!store.stats.work) {
        return;
    }
    // Only the owner changes a job's catalog. Workers can change its state.
    for (Job& job : store.jobs) {
        if (job.catalog && job.catalog != store.active.Get()) {
            CancelJob(store, job, deferRunning);
        }
    }
}

void Detach(Store& store, Subscription& sub) noexcept {
    const Ticket ticket = sub.ticket;
    sub.ticket = {};
    if (!ticket.serial) {
        return;
    }
    for (const Subscription& peer : store.subscriptions) {
        if (peer.ticket == ticket) {
            return;
        }
    }
    // Workers change state but never identity. Only the owner retires jobs.
    for (Job& job : store.jobs) {
        if (job.ticket == ticket) {
            CancelJob(store, job);
            return;
        }
    }
}

void Post(Subscription& sub, Result result) noexcept {
    sub.ticket = {};
    sub.notice.result = result;
    // A third-party post can win the mailbox race, even with the right serial.
    // Only a successful post by this producer authorizes business delivery.
    sub.posted = PostCompletion(sub.token, sub.token.serial) == Status::Ok;
}

bool Alive(void* context, RequestToken token) noexcept {
    const auto& sub = *static_cast<Subscription*>(context);
    if (!sub.posted || sub.token != token || sub.store->busy || sub.store->active.Get() != sub.catalog ||
        sub.catalog->directory.info.version != sub.notice.version) {
        return false;
    }
    Guard guard(*sub.store);
    const Listener& listener = sub.listener;
    return !listener.alive || listener.alive(listener.context, listener.owner, listener.generation);
}

Status Deliver(void* context, RequestToken token, uint64_t) noexcept {
    const auto& sub = *static_cast<Subscription*>(context);
    // Game delivery may acquire, issue new requests and cancel other subscribers.
    return sub.listener.deliver(sub.listener.context, token, sub.notice);
}

void Finish(Subscription& sub, Status status) noexcept {
    Store& store = *sub.store;
    Detach(store, sub);
    if (status == Status::Cancelled) {
        ++store.stats.cancels;
    }
    sub.listener.settle(sub.listener.context, sub.token, status);
    // Keep both the context and its resident hold until user settlement returns.
    --sub.catalog->blocks[sub.entry].holds;
    --store.stats.receipts;
    sub = {};
}

void Settle(void* context, RequestToken token, Status status) noexcept {
    auto& sub = *static_cast<Subscription*>(context);
    if (!sub.store || sub.token != token) {
        return; // Rollback of a provisional mailbox reservation.
    }
    if (sub.store->busy) {
        Finish(sub, status);
    } else {
        Guard guard(*sub.store);
        Finish(sub, status);
    }
}

void Publish(Store& store, Job& job, bool stopped) noexcept {
    Account(store, job.io);
    ++store.stats.readsFinished;
    --store.stats.work;
    Catalog& catalog = *job.catalog;
    const bool expired = job.cancelled || stopped || store.active.Get() != &catalog;
    if (!expired && job.result.status == Status::Ok) {
        if (catalog.directory.entries[job.entry].pack == File::OnDemand) {
            catalog.verified = true;
        }
        Commit(store, catalog.blocks[job.entry], std::move(job.data), true);
    } else {
        Return(store, job.data.size, true);
    }
    if (expired) {
        ++store.stats.late;
    }
    for (Subscription& sub : store.subscriptions) {
        if (sub.ticket == job.ticket) {
            Post(sub, expired ? Expired() : job.result);
        }
    }
}
} // namespace

void ExpireRequests(Store& store) noexcept {
    // Retire queued buffers now and prevent outstanding tickets from
    // starting another read. Each issued ticket still owes its one return.
    CancelOldJobs(store, true);
    // PostCompletion only copies a value. Never cancel the mailbox token
    // here: that would synchronously invoke the listener during publication.
    // Already posted notices are rejected by Alive at their existing cutoff.
    for (Subscription& sub : store.subscriptions) {
        if (sub.ticket.serial && sub.catalog != store.active.Get()) {
            Post(sub, Expired());
        }
    }
}

void CancelExpired(Store& store) noexcept {
    CancelOldJobs(store, false);
}

void CancelAll(Store& store) noexcept {
    for (Job& job : store.jobs) {
        CancelJob(store, job);
    }
}

Result PumpCompleted(Store& store, uint32_t limit, uint32_t& processed) noexcept {
    processed = 0;
    if (!limit || !store.stats.work) {
        return {};
    }
    RuntimeInfo info{};
    const bool stopped = store.stopping || QueryRuntime(store.runtime, info) != Status::Ok || info.stopRequested;
    const uint32_t count = static_cast<uint32_t>(store.jobs.Size());
    const uint32_t start = store.drainCursor;
    uint32_t selected = 0;
    {
        // Freeze this pump's cut under one lock. Resume after the last selected
        // job so a busy low slot cannot starve a higher one with a small limit.
        JobLock lock(store);
        for (uint32_t n = 0; n < count && selected < limit; ++n) {
            const uint32_t index = (start + n) % count;
            Job& job = store.jobs[index];
            if (job.state == WorkState::Finished) {
                job.state = WorkState::Draining;
                store.drainCursor = (index + 1) % count;
                ++selected;
            }
        }
    }
    uint32_t cursor = start;
    while (processed < selected) {
        Job result{};
        {
            JobLock lock(store);
            // No worker can reclaim a marked job. Scan each slot at most
            // once here and unlock only for the selected publications.
            while (store.jobs[cursor].state != WorkState::Draining) {
                cursor = (cursor + 1) % count;
            }
            Job& job = store.jobs[cursor];
            result = std::move(job);
            job = {};
            cursor = (cursor + 1) % count;
        }
        Publish(store, result, stopped);
        ++processed;
    }
    return {};
}
} // namespace detail

Result Request(Store& store, const Key& key, const Listener& listener, RequestToken& out) noexcept {
    Result result = detail::Access(store, true);
    if (result.status != Status::Ok) {
        return result;
    }
    if (out != RequestToken{}) {
        return detail::Fail(Status::Conflict, Fault::Argument);
    }
    if (!listener.owner || !listener.generation || !listener.deliver || !listener.settle) {
        return detail::Fail(Status::Invalid, Fault::Argument);
    }
    detail::Guard guard(store);
    detail::Catalog& catalog = *store.active.Get();
    uint32_t index = detail::kNone;
    result = detail::Lookup(catalog.directory, key, index);
    if (result.status != Status::Ok) {
        return result;
    }
    detail::Subscription* sub = nullptr;
    for (detail::Subscription& slot : store.subscriptions) {
        if (!slot.store) {
            sub = &slot;
            break;
        }
    }
    const File pack = catalog.directory.entries[index].pack;
    if (!sub) {
        return detail::Fail(Status::Capacity, Fault::ReceiptLimit, pack, key.guid, 0, 1);
    }
    RequestToken token{};
    const Status status = BeginRequest(store.runtime, {sub, detail::Deliver, detail::Settle, detail::Alive}, token);
    if (status != Status::Ok) {
        if (status == Status::Capacity) {
            return detail::Fail(status, Fault::ReceiptLimit, pack, key.guid, 0, 1);
        }
        return detail::Fail(status, Fault::Argument);
    }
    detail::Resident& block = catalog.blocks[index];
    Ticket ticket{};
    if (!block.data.data) {
        result = detail::Attach(store, catalog, index, ticket);
        if (result.status != Status::Ok) {
            // No user code runs between BeginRequest and this synchronous rollback.
            (void)CancelRequest(token);
            return result;
        }
    }
    const Notice notice{key, catalog.directory.info.version, listener.owner, listener.generation, {}};
    *sub = {&store, token, listener, notice, ticket, &catalog, index, true, false};
    ++block.holds;
    ++store.stats.receipts;
    if (!ticket.serial) {
        detail::Touch(store, block);
        detail::Post(*sub, {});
    }
    out = token;
    return {};
}

Result Cancel(Store& store, RequestToken token) noexcept {
    Result result = detail::Access(store, true);
    if (result.status != Status::Ok) {
        return result;
    }
    for (const detail::Subscription& sub : store.subscriptions) {
        if (sub.store == &store && sub.token == token && sub.catalog == store.active.Get()) {
            const Status status = CancelRequest(token);
            if (status == Status::Stale) {
                return detail::Expired();
            }
            return status == Status::Ok ? Result{} : detail::Fail(status, Fault::Argument);
        }
    }
    return detail::Expired();
}

Result TakeWork(Store& store, Ticket& out) noexcept {
    Result result = detail::Access(store, true);
    if (result.status != Status::Ok) {
        return result;
    }
    if (out != Ticket{}) {
        return detail::Fail(Status::Conflict, Fault::Argument);
    }
    detail::JobLock lock(store);
    detail::Job* first = nullptr;
    for (detail::Job& job : store.jobs) {
        if (job.state == detail::WorkState::Queued && job.catalog == store.active.Get() &&
            (!first || job.ticket.serial < first->ticket.serial)) {
            first = &job;
        }
    }
    if (!first) {
        return detail::Fail(Status::Pending, Fault::None);
    }
    first->state = detail::WorkState::Issued;
    const File pack = first->catalog->directory.entries[first->entry].pack;
    first->verified = pack == File::Startup || first->catalog->verified;
    out = first->ticket;
    ++store.stats.readsStarted;
    return {};
}

Result RunWork(Store& store, Ticket ticket) noexcept {
    if (!ticket.serial || ticket.runtime != store.runtime) {
        return detail::Expired();
    }
    RuntimeInfo info{};
    const Status thread = QueryRuntime(ticket.runtime, info);
    if (thread == Status::Ok && store.busy) {
        return detail::Fail(Status::Reentrant, Fault::Argument);
    }
    if (thread != Status::Ok && thread != Status::WrongThread) {
        return detail::Expired();
    }
    detail::Job* selected = nullptr;
    {
        detail::JobLock lock(store);
        for (detail::Job& job : store.jobs) {
            if (job.ticket == ticket && job.state == detail::WorkState::Issued) {
                if (job.cancelled) {
                    job.state = detail::WorkState::Finished;
                    return {};
                }
                job.state = detail::WorkState::Running;
                selected = &job;
                break;
            }
        }
    }
    if (!selected) {
        return detail::Expired();
    }
    // A running job owns its immutable directory and output buffer until the
    // worker publishes Finished, even if the final listener goes away.
    const detail::Directory& directory = selected->catalog->directory;
    const detail::Output output{selected->entry, selected->data.data};
    const File pack = directory.entries[selected->entry].pack;
    detail::IoStats io{};
    const auto read = [&]() noexcept {
        return detail::ReadPackage(directory, pack, ticket.serial, &output, 1, selected->verified, io);
    };
    Result result{};
    if (thread == Status::Ok) {
        detail::Guard guard(store);
        result = read();
    } else {
        result = read();
    }
    {
        detail::JobLock lock(store);
        selected->io = io;
        selected->result = result;
        selected->state = detail::WorkState::Finished;
    }
    return {};
}

Result PumpReads(Store& store, uint32_t limit, uint32_t& processed) noexcept {
    Result result = detail::Access(store, true, true);
    if (result.status != Status::Ok) {
        return result;
    }
    detail::Guard guard(store);
    return detail::PumpCompleted(store, limit, processed);
}
} // namespace nova::resources
