#pragma once

#include <nova/runtime.hpp>

namespace nova {

struct FrameToken {
    RuntimeToken runtime{};
    uint64_t frameId = 0;
    constexpr bool operator==(const FrameToken&) const noexcept = default;
};

inline constexpr uint32_t kMaintenanceVersion = 1;
struct FrameMaintenance {
    void* context = nullptr;
    // Ready Pump uses frameId zero, even while suspended, and returns this
    // result. BeginFrame calls after validation and the mailbox cutoff.
    // Ok and Pending allow the frame. A stop takes priority over the result.
    Status (*prepare)(void*, FrameToken) noexcept = nullptr;
    // Irrevocable, once per successful BeginFrame. No game or I/O callbacks.
    void (*publish)(void*, FrameToken) noexcept = nullptr;
};

// Bind once at Ready. Both callbacks are required. The runtime copies the
// table. Its context must remain valid through the last callback before stop.
[[nodiscard]] Status BindMaintenance(RuntimeToken runtime, uint32_t version, uint32_t bytes,
                                     const FrameMaintenance* maintenance) noexcept;

struct FrameOpportunity {
    uint64_t monotonicNs = 0;
    bool available = true;
};

// Borrowed until EndFrame. The application owns its simulation clock.
struct FrameView {
    FrameToken token{};
    uint64_t monotonicNs = 0;
    uint64_t elapsedNs = 0;
};

struct FrameWork {
    void* context = nullptr;
    Status (*game)(void*, const FrameView&) noexcept = nullptr;
    // Optional: called during EndFrame only if dispatch succeeded without a stop.
    // Ok acknowledges submission, not presentation. Context lives through EndFrame.
    Status (*submit)(void*, FrameToken) noexcept = nullptr;
};

struct FrameReport {
    FrameToken token{};
    Status firstError = Status::Ok;
    bool entered = false;
    bool closed = false;
    bool submitted = false;
};

// BeginFrame produces a token only on success. Each success requires one EndFrame,
// even if DispatchFrame fails or a callback requests shutdown. Match the full token
// against the intended runtime; a rejected token leaves its active frame untouched.
// Frame boundaries and Release are not allowed from callbacks, even on a peer Runtime.
[[nodiscard]] Status BeginFrame(RuntimeToken runtime, FrameOpportunity opportunity, FrameToken& out) noexcept;
// Owner-thread inspection, including callbacks. Stale outside the matching
// active frame. Does not dispatch, consume input or change frame ownership.
[[nodiscard]] Status ValidateFrame(RuntimeToken runtime, FrameToken token) noexcept;
[[nodiscard]] Status DispatchFrame(RuntimeToken runtime, FrameToken token, FrameWork work) noexcept;
[[nodiscard]] Status EndFrame(RuntimeToken runtime, FrameToken token, FrameReport& report) noexcept;
// Default host. Headless frames cannot submit graphics.
[[nodiscard]] Status RunHeadlessFrame(RuntimeToken runtime, FrameOpportunity opportunity, FrameWork work,
                                      FrameReport& report) noexcept;

// Focus is explicit, including for a headless host. Input and receipts share
// the same budget. Drain receipts to make space. Focus loss cancels every
// undelivered edge and invalidates the previous generation.
inline constexpr uint32_t kInputCapacity = 64;
enum class InputKind : uint32_t { Press, Release, Capture, Uncapture };
struct InputState {
    uint64_t generation = 1;
    uint64_t pressed = 0;
    uint64_t captured = 0;
    bool focused = false;
    bool suspended = false;
};

struct InputEdge {
    uint64_t generation = 0;
    InputKind kind = InputKind::Press;
    uint32_t code = 0; // 0..63 in the respective key or pointer mask.
    bool injected = false;
    // Render-target pixels from the top left at event time. Captured pointers
    // may be outside the target. Ignore both coordinates unless hasPosition.
    int32_t x = 0;
    int32_t y = 0;
    bool hasPosition = false;
};

enum class InputResult : uint32_t { Cancelled, Ui, Game, Ignored };
struct InputReceipt {
    uint64_t serial = 0;
    FrameToken frame{}; // Frame id zero if cancelled outside a frame.
    InputResult result = InputResult::Cancelled;
};

struct InputRoute {
    void* context = nullptr;
    bool (*ui)(void*, const InputEdge&) noexcept = nullptr;
    void (*game)(void*, const InputEdge&) noexcept = nullptr;
};

// Change focus, suspension or input only between frames. Resume does not
// grant focus. A suspended host cannot open a frame or accept input. Resume
// and focus regain reset elapsedNs at the next successful BeginFrame.
[[nodiscard]] Status SetFocus(RuntimeToken runtime, bool focused) noexcept;
[[nodiscard]] Status SetSuspended(RuntimeToken runtime, bool suspended) noexcept;
[[nodiscard]] Status QueryInput(RuntimeToken runtime, InputState& out) noexcept;
[[nodiscard]] Status QueueInput(RuntimeToken runtime, InputEdge edge, uint64_t& serial) noexcept;
[[nodiscard]] Status TakeInputReceipt(RuntimeToken runtime, InputReceipt& out) noexcept;
// Optional, once from the game callback. Unrouted edges expire at EndFrame.
[[nodiscard]] Status RouteInput(FrameToken token, InputRoute route) noexcept;

inline constexpr uint32_t kRequestCapacity = 32;
struct RequestToken {
    RuntimeToken runtime{};
    uint64_t serial = 0;
    constexpr bool operator==(const RequestToken&) const noexcept = default;
};

struct CompletionSink {
    void* context = nullptr;
    Status (*deliver)(void*, RequestToken, uint64_t value) noexcept = nullptr;
    void (*settle)(void*, RequestToken, Status) noexcept = nullptr;
    bool (*alive)(void*, RequestToken) noexcept = nullptr;
};

// Sink and its target check must be valid until the one owner-thread settle.
// BeginRequest and CancelRequest are also available inside game and delivery
// callbacks. Cancellation settles synchronously. A settled token is stale.
[[nodiscard]] Status BeginRequest(RuntimeToken runtime, CompletionSink sink, RequestToken& out) noexcept;
[[nodiscard]] Status CancelRequest(RequestToken request) noexcept;
// Sole worker-thread entry. Copy a value, never a borrowed pointer. A rejected
// post transfers no ownership. Ready results are cut off at successful begin,
// revalidated and delivered before game in posting order.
[[nodiscard]] Status PostCompletion(RequestToken request, uint64_t value) noexcept;

} // namespace nova
