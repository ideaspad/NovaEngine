#pragma once

#include <nova/resources.hpp>

namespace nova::resources {
struct Change {
    RuntimeToken runtime{};
    uint64_t base = 0;
    uint64_t serial = 0;
    constexpr bool operator==(const Change&) const noexcept = default;
};
enum class Phase : uint32_t { None, Directory, Startup, OnDemand, Ready, Published, Rejected, Cancelled, Uploading };
struct Revision {
    Change ticket{};
    Phase phase = Phase::None;
    Result result{};
    Version before{};
    Version after{}; // only valid after publication
    FrameToken effective{};
    uint64_t payload = 0;
    uint32_t bindings = 0;
    uint32_t placeholders = 0;
};
struct Batch {
    RuntimeToken runtime{};
    uint64_t serial = 0;
    constexpr bool operator==(const Batch&) const noexcept = default;
};
struct Choice {
    Key requested{};
    // Empty means required. An explicit texture permits a candidate-local fallback.
    Key fallback{};
};
struct Selection {
    Choice choice{};
    Key actual{};
    Version version{};
    bool placeholder = false;
};

// One mounted service per hook. Enable once at Ready and keep the service alive
// through shutdown. Each Pump (including suspended) or valid BeginFrame drains
// up to limit work completions and advances one preparation stage. Only a
// successful BeginFrame can publish. A failed candidate leaves the old frame usable.
[[nodiscard]] Result EnableChanges(Store&, uint32_t limit = kRequestCapacity) noexcept;
// One candidate at a time. QueueChange requires an empty output and retains the
// immutable source on success. Build, target, profile, ABI and compatibility
// must match. Rejected, cancelled and published receipts survive until the
// next accepted queue. Cancel does not revoke an already published change.
[[nodiscard]] Result QueueChange(Store&, const Version&, const MountInput&, Change&) noexcept;
[[nodiscard]] Result CancelChange(Store&, Change) noexcept;
[[nodiscard]] Result InspectChange(Store&, Change, Revision&) noexcept;
// Exact last successful frame since registration, including frames with no change.
[[nodiscard]] Result FrameMount(Store&, FrameToken, MountInfo&) noexcept;
// Track a live texture binding across publications. AcquireBatch returns a
// separate reader that the caller must release. A detached lease keeps old
// bytes readable after a change, but Check will refuse a new submission.
// Untrack releases the internal reader. Remaining batches expire at shutdown.
[[nodiscard]] Result Track(Store&, const Choice&, Batch&) noexcept;
[[nodiscard]] Result Selected(Store&, Batch, Selection&) noexcept;
[[nodiscard]] Result AcquireBatch(Store&, Batch, Lease&) noexcept;
[[nodiscard]] Result Untrack(Store&, Batch&) noexcept;
} // namespace nova::resources
