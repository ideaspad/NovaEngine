#pragma once
#include <nova/frame.hpp>

namespace nova::resources {
// All calls are owner-thread operations except RunWork. Store is owned by the
// resource service until Cleanup. Keep the configuration at a stable address.
struct Store;
struct Digest {
    uint8_t bytes[32]{};
    constexpr bool operator==(const Digest&) const noexcept = default;
};
enum class File : uint32_t { None, Delivery, Catalog, Startup, OnDemand };
enum class Target : uint32_t { None, Windows, Web, Android, Ios };
enum class Profile : uint32_t { None, Development, Shipping };
enum class Kind : uint32_t { None, Texture, Prefab, Float32, UInt32 };
enum class Fault : uint32_t {
    None,
    Argument,
    Version,
    Source,
    Missing,
    Truncated,
    Trailing,
    Digest,
    Json,
    Catalog,
    Graph,
    Pack,
    Block,
    Type,
    Key,
    LocalId,
    Variant,
    NotResident,
    PayloadBudget,
    ScratchBudget,
    FixedBudget,
    ReaderLimit,
    WorkLimit,
    ReceiptLimit,
    Memory,
    Held,
    Expired,
    Cancelled
};
struct Result {
    Status status = Status::Ok;
    Fault fault = Fault::None;
    File file = File::None;
    uint64_t guid = 0;
    uint64_t offset = 0;
    uint64_t shortage = 0;
};
struct Version {
    RuntimeToken runtime{};
    Digest revision{};
    uint64_t mount = 0;
    uint64_t device = 0; // Zero for CPU-only data, also in world::Version.
    constexpr bool operator==(const Version&) const noexcept = default;
};
// An omitted local id has both fields zero. A present id may itself be zero.
// All references are validated against their directory. Variant zero is v1.
struct Key {
    uint64_t guid = 0;
    uint64_t localId = 0;
    uint32_t hasLocalId = 0;
    Kind type = Kind::None;
    uint32_t variant = 0;
    constexpr bool operator==(const Key&) const noexcept = default;
};
// A source identifies one immutable delivery. Missing files may become available.
// Retain/release are paired on the owner. Read and size can also run on workers.
// Unavailable denotes a missing file. A short read is reported via actual.
struct Source {
    void* context = nullptr;
    Status (*retain)(void*) noexcept = nullptr;
    void (*release)(void*) noexcept = nullptr;
    Status (*size)(void*, File, uint64_t& bytes) noexcept = nullptr;
    Status (*read)(void*, File, uint64_t job, uint64_t offset, uint8_t* dst, uint32_t count,
                   uint32_t& actual) noexcept = nullptr;
    // Advisory only, on final cancellation of a running read. Never returns ownership.
    void (*cancel)(void*, uint64_t job) noexcept = nullptr;
};
// Pin the complete original delivery.json separately from its compatibility
// digest. The startup pack is checked even when empty. The on-demand pack
// need not be present until a request for one of its entries.
struct MountInput {
    Source source{};
    Target target = Target::None;
    Profile profile = Profile::None;
    uint32_t abi = 0;
    Digest compatibility{};
    Digest delivery{};
};
// Byte budgets cover NBL1 payloads. Scratch is part of reserved, fixed is part
// of active. A zero byte limit is valid. The owner reserves all control slots
// at service start. Slot counts cannot grow while a worker may hold a ticket.
inline constexpr uint32_t kMaxReaders = 1u << 20;
inline constexpr uint32_t kMaxWork = 1u << 16;
struct Limits {
    uint64_t payloadBytes = 64ull * 1024 * 1024;
    uint64_t scratchBytes = 16ull * 1024 * 1024;
    uint64_t fixedBytes = 16ull * 1024 * 1024;
    uint32_t readers = 4096;
    uint32_t work = 8;
    uint32_t receipts = kRequestCapacity;
};
struct FieldSpec {
    uint64_t id = 0;
    Kind kind = Kind::None;
    uint32_t bits = 0;
};
// The application owns context through cleanup. The service snapshots limits
// and callbacks once. Start publishes the store only after preparation succeeds. A
// nonempty pointer is rejected without modifying the original owner. A source and its callbacks must outlive every
// successful retain.
struct ServiceConfig {
    Limits limits{};
    void* context = nullptr;
    // Called once per project component (even when empty). The leading intrinsic row
    // is built in. Absence of a validator means no project components are supported.
    bool (*supports)(void*, uint64_t typeGuid, const FieldSpec*, uint32_t count) noexcept = nullptr;
    Store* store = nullptr;
};
struct MountInfo {
    Version version{};
    Digest buildId{};
    Digest compatibility{};
    Digest delivery{};
    Digest sourceMap{};
    Target target = Target::None;
    Profile profile = Profile::None;
    uint32_t abi = 0;
    uint32_t entries = 0;
    uint32_t startup = 0;
    uint32_t onDemand = 0;
};
struct Description {
    Key key{};
    Digest block{};
    File pack = File::None;
    uint64_t offset = 0;
    uint32_t bytes = 0;
    uint32_t dependencies = 0;
    bool resident = false;
};
// An independent owner token. Copying the value does not create a new reader.
// Acquire and Retain require an empty output. Release clears a valid token.
// The bytes borrowed by Read are immutable until this reader is released.
// Returning a valid reader on its owner thread is allowed from a source
// callback, including World destruction during a nested stop. It never
// invokes user code or opens other operations to reentry.
struct Lease {
    Version version{};
    Key key{};
    uint64_t serial = 0;
    constexpr bool operator==(const Lease&) const noexcept = default;
};
struct View {
    const uint8_t* data = nullptr; // Entire NBL1 block.
    uint32_t bytes = 0;
    const uint8_t* pixels = nullptr;
    uint32_t width = 0;
    uint32_t height = 0;
    uint32_t x = 0;
    uint32_t y = 0;
    uint32_t sliceWidth = 0;
    uint32_t sliceHeight = 0;
};
enum class Priority : uint32_t { Normal, High, Fixed };
struct Reclaimed {
    uint64_t bytes = 0;
    uint64_t shortage = 0;
    uint64_t heldGuid = 0;
    uint32_t readers = 0;
    uint32_t pending = 0;
    bool fixed = false;
};
// Logical store byte counts. Peak covers active + retired + reserved at one
// instant. Tables accounts for heap allocations other than payloads.
// Operations counts read calls including failed attempts. Read traffic is
// aggregated at mount or when technical results return to the owner.
struct Stats {
    uint64_t active = 0;
    uint64_t retired = 0;
    uint64_t reserved = 0;
    uint64_t scratch = 0;
    uint64_t fixed = 0;
    uint64_t peak = 0;
    uint64_t readBytes = 0;
    uint64_t operations = 0;
    uint64_t readsStarted = 0;
    uint64_t readsFinished = 0;
    uint64_t cancels = 0;
    uint64_t late = 0;
    uint64_t evicted = 0; // Cumulative payload bytes.
    uint64_t tables = 0;
    uint32_t readers = 0;
    uint32_t work = 0;
    uint32_t receipts = 0;
};
struct Ticket {
    RuntimeToken runtime{};
    uint64_t mount = 0;
    uint64_t serial = 0;
    constexpr bool operator==(const Ticket&) const noexcept = default;
};
struct Notice {
    Key key{};
    Version version{};
    uint64_t owner = 0;
    uint64_t generation = 0;
    Result result{};
};
// One owner-thread settle per accepted subscription. Keep the listener alive
// through its return. Notice.result conveys I/O failure. A failure returned by
// deliver is a game callback failure. A successful delivery can Acquire a lease.
struct Listener {
    void* context = nullptr;
    uint64_t owner = 0;
    uint64_t generation = 0;
    bool (*alive)(void*, uint64_t owner, uint64_t generation) noexcept = nullptr;
    Status (*deliver)(void*, RequestToken, const Notice&) noexcept = nullptr;
    void (*settle)(void*, RequestToken, Status) noexcept = nullptr;
};
[[nodiscard]] Status ResourceService(void*, RuntimeToken, Stage, bool& owns) noexcept;
// First mount only, during startup or between frames. Output becomes current
// only after verification of every startup block and all referenced metadata.
[[nodiscard]] Result Mount(Store&, const MountInput&, MountInfo&) noexcept;
[[nodiscard]] Result Current(Store&, MountInfo&) noexcept;
// Resolve public names or aliases without a trailing NUL. The returned key
// identifies the entire asset. Dependency enumerates the ordered, unique
// direct block references in graph.dependencies, before any slice selection.
[[nodiscard]] Result ResolveKey(Store&, const char* text, uint32_t bytes, Kind, Key&) noexcept;
[[nodiscard]] Result Describe(Store&, const Key&, Description&) noexcept;
[[nodiscard]] Result Dependency(Store&, const Key&, uint32_t index, Key&) noexcept;
[[nodiscard]] Result Acquire(Store&, const Key&, const Version&, Lease&) noexcept;
[[nodiscard]] Result Retain(Store&, const Lease&, Lease&) noexcept;
[[nodiscard]] Result Check(Store&, const Lease&, const Version&) noexcept;
[[nodiscard]] Result Read(Store&, const Lease&, View&) noexcept;
[[nodiscard]] Result Release(Store&, Lease&) noexcept;
[[nodiscard]] Result Prioritize(Store&, const Key&, Priority) noexcept;
[[nodiscard]] Result Reclaim(Store&, uint64_t bytes, Reclaimed&) noexcept;
[[nodiscard]] Result Inspect(Store&, Stats&) noexcept;
// Pass empty outputs to Request and TakeWork. Both reject nonempty tokens.
// Only the service may post completions to these request tokens. Cancellation
// removes one subscriber. Work can outlive its last subscriber. PumpReads
// selects up to limit completed jobs from a single cutoff, even while
// suspended. The game receives notices only on a successful frame.
[[nodiscard]] Result Request(Store&, const Key&, const Listener&, RequestToken&) noexcept;
[[nodiscard]] Result Cancel(Store&, RequestToken) noexcept;
// The host must call RunWork exactly once per issued ticket, even after cancellation.
// Use the owner thread as fallback if a worker cannot be scheduled. Join before destruction.
[[nodiscard]] Result TakeWork(Store&, Ticket&) noexcept;
[[nodiscard]] Result RunWork(Store&, Ticket) noexcept;
[[nodiscard]] Result PumpReads(Store&, uint32_t limit, uint32_t& processed) noexcept;
} // namespace nova::resources
