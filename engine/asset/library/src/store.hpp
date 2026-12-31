#pragma once
#include "catalog.hpp"
#include "memory/ownership.hpp"
#include "texture_port.hpp"

#include <nova/resources_change.hpp>

#include <mutex>

namespace nova::resources::detail {
struct Resident {
    Buffer data{};
    uint64_t used = 0;
    uint32_t readers = 0;
    uint32_t holds = 0; // accepted CPU-ready notifications or prepared work
    Priority priority = Priority::Normal;
};
struct Job;
struct Catalog {
    explicit Catalog(AllocatorContext alloc) noexcept : directory(alloc), blocks(alloc) {}
    ~Catalog() noexcept {
        if (retained) {
            directory.source.release(directory.source.context);
        }
    }
    Catalog(const Catalog&) = delete;
    Catalog& operator=(const Catalog&) = delete;
    Catalog(Catalog&&) = delete;
    Catalog& operator=(Catalog&&) = delete;
    Directory directory;
    Array<Resident> blocks; // one per directory.entries, never resized after mount
    Unique<Catalog> retiredNext{};
    bool retained = false;
    // Protected by Store::mutex once mounted. The verifier owns the whole
    // on-demand digest. Other tickets still validate their own blocks.
    bool verified = false;
    Job* verifier = nullptr;
    uint32_t waiters = 0;
};
enum class Role : uint32_t { Detached, Scene, Batch };
struct Reader {
    Lease lease{};
    Catalog* catalog = nullptr;
    uint32_t entry = kNone;
    Role role = Role::Detached;
    Choice choice{}; // original request and permitted fallback of a tracked batch
};
struct Need {
    bool needed = false;
    Priority priority = Priority::Normal;
};
struct Planned {
    uint32_t slot = kNone;
    Lease before{};
    Role role = Role::Detached;
    Key actual{};
    uint32_t entry = kNone;
};
// Only the optional bridge knows the component and field layout. apply validates
// the complete captured set before the first write. Neither apply nor destroy
// may enter an application callback.
struct ScenePlan {
    void* data = nullptr;
    void (*destroy)(void*) noexcept = nullptr;
    Result (*apply)(void*, Store&, const Version&) noexcept = nullptr;
};
struct Candidate {
    explicit Candidate(AllocatorContext alloc) noexcept : needs(alloc), bindings(alloc), priorities(alloc) {}
    ~Candidate() noexcept {
        if (scene.destroy) {
            scene.destroy(scene.data);
        }
    }
    Candidate(const Candidate&) = delete;
    Candidate& operator=(const Candidate&) = delete;
    Candidate(Candidate&&) = delete;
    Candidate& operator=(Candidate&&) = delete;

    Change ticket{};
    MountInput input{};
    Unique<Catalog> image{};
    Array<Need> needs;          // by candidate entry
    Array<Planned> bindings;    // live scene and batch slots in ascending order
    Array<Priority> priorities; // resident priority of each baseline entry
    ScenePlan scene{};
    uint64_t reserved = 0;
    uint64_t fixed = 0;
    bool demand = false;
    Result deferred{}; // final validation failed, process outside the publication hook
};
struct Worlds {
    void* context = nullptr;
    Result (*capture)(void*, Store&, Candidate&) noexcept = nullptr;
};
enum class WorkState : uint32_t { Empty, Queued, Issued, Running, Finished, Draining };
struct Job {
    Ticket ticket{};
    WorkState state = WorkState::Empty;
    Catalog* catalog = nullptr;
    uint32_t entry = kNone;
    Buffer data{};
    bool awaitingPack = false; // may have finished range I/O before the verifier
    bool cancelled = false;
    IoStats io{};
    Result result{};
};
struct Subscription {
    Store* store = nullptr;
    RequestToken token{};
    Listener listener{};
    Notice notice{};
    Ticket ticket{};
    Catalog* catalog = nullptr;
    uint32_t entry = kNone;
    bool held = false;
    bool posted = false;
};
} // namespace nova::resources::detail

namespace nova::resources {
struct Store {
    Store(RuntimeToken, const ServiceConfig&) noexcept;
    RuntimeToken runtime{};
    ServiceConfig config{}; // immutable copy without the store pointer
    ServiceConfig* ownerConfig = nullptr;
    HeapAllocator heap{};
    Unique<detail::Catalog> active{};
    Unique<detail::Catalog> retired{};
    Unique<detail::Candidate> candidate{};
    detail::Worlds worlds{};
    detail::TexturePort textures{};
    Revision revision{};
    FrameToken lastFrame{};
    MountInfo lastMount{};
    Array<detail::Reader> readers;
    Array<detail::Job> jobs;
    Array<detail::Subscription> subscriptions;
    std::mutex mutex{}; // only job state transfer, not held over callbacks or I/O
    Stats stats{};
    uint64_t nextMount = 0;
    uint64_t nextChange = 0;
    uint32_t completionLimit = 0;
    bool enabled = false;
    uint32_t drainCursor = 0;
    uint64_t clock = 0;
    bool busy = false;
    bool stopping = false;
    bool texturesDrained = false;
};
namespace detail {
// Several stores may mount the same delivery on one Runtime. Their public
// Lease and Ticket values carry a runtime, not a store, so they must share
// the serial namespace even when no frame maintenance hook is installed.
struct Serials {
    uint32_t generation = 0;
    uint64_t reader = 0;
    uint64_t ticket = 0;
};
Serials& OwnerSerials(RuntimeToken) noexcept;

// QueryRuntime checks the calling thread before any owner-only state is read.
// Read and release stay available during stop. Only technical cleanup may write
// with draining=true. Guards cover source and type callbacks, never game delivery.
Result Access(Store&, bool write, bool draining = false) noexcept;
class Guard {
public:
    explicit Guard(Store& store) noexcept : m_store(store) {
        m_store.busy = true;
    }
    ~Guard() noexcept {
        m_store.busy = false;
    }
    Guard(const Guard&) = delete;
    Guard& operator=(const Guard&) = delete;

private:
    Store& m_store;
};
Result Prepare(Store&) noexcept; // reserves and sizes reader, jobs, subscriptions. no later growth
void Account(Store&, IoStats) noexcept;
void Peak(Store&) noexcept; // active + retired + reserved, subset fixed, scratch (issued buffer transferred to active)
void Touch(Store&, Resident&) noexcept;
bool Holds(const Store&, const Catalog&) noexcept; // owner checks readers, holds, jobs
// residency
Result Reserve(Store&, uint64_t bytes,
               bool scratch) noexcept; // evict if needed, success increments reserved (+scratch when applicable)
void Return(Store&, uint64_t bytes, bool scratch) noexcept;      // undo exactly the reservation
void Commit(Store&, Resident&, Buffer&&, bool scratch) noexcept; // consume reserved to active
Result Evict(Store&, uint64_t bytes, Reclaimed&) noexcept;       // local no guard
// frame, called by modules on shutdown
void CancelAll(Store&) noexcept;                                            // cancel work, preserve issued/running jobs
Result PumpCompleted(Store&, uint32_t limit, uint32_t& processed) noexcept; // internal after owner guard
void ExpireRequests(Store&) noexcept; // only the callback-free part, during publication
void CancelExpired(Store&) noexcept;  // signal still-running sources outside publication
void CollectRetired(Store&) noexcept;
void StopChanges(Store&) noexcept;
} // namespace detail
} // namespace nova::resources
