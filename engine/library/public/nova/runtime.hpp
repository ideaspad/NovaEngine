#pragma once

#include <stdint.h>

namespace nova {

inline constexpr uint32_t kRuntimeVersion = 1;
inline constexpr uint32_t kRuntimeCapacity = 64;

enum class Status : uint32_t {
    Ok, Pending, Unsupported, Unavailable, Invalid, Stale, Capacity, Conflict,
    Cancelled, Failed, Incompatible, WrongThread, Reentrant
};

enum class RuntimeState : uint32_t { Created, Starting, Ready, InFrame, Stopping, Stopped };
enum class Stage : uint32_t { Start, Poll, Cancel, Drain, Cleanup };

struct RuntimeToken {
    uint32_t id = 0;
    uint32_t generation = 0;
    constexpr bool operator==(const RuntimeToken&) const noexcept = default;
};

// The host keeps context alive until Stopped. Start runs once. Pending schedules Poll.
// Cancel is a one-shot notification. Drain must confirm Ok before final Cleanup.
// Cleanup relinquishes ownership even on failure. Lifecycle callbacks can
// inspect status and request a stop but never advance the same instance.
struct RuntimeConfig {
    void* context = nullptr;
    Status (*lifecycle)(void*, RuntimeToken, Stage) noexcept = nullptr;
};

struct RuntimeInfo {
    RuntimeState state = RuntimeState::Created;
    // Lifecycle results only. QueryFailures also retains terminal frame errors.
    Status firstError = Status::Ok;
    Status cleanupError = Status::Ok;
    Stage failedStage = Stage::Start; // Meaningful only when firstError != Ok.
    bool stopRequested = false;
    RuntimeToken token{};
};

inline constexpr uint32_t kFailureVersion = 1;
enum class FailurePoint : uint32_t { None, Start, Poll, Delivery, Game, Submit, Cancel, Drain, Cleanup };

struct Failure {
    FailurePoint point = FailurePoint::None;
    Status status = Status::Ok;
    uint64_t frameId = 0;
    uint64_t request = 0;
};

struct RuntimeFailures {
    RuntimeToken token{};
    Failure first{};     // First terminal failure. A stop request is not a failure.
    Failure lastFrame{}; // Cleared at successful begin. Includes recoverable submit errors.
    Status cancel = Status::Ok;
    Status drain = Status::Ok;   // First failed drain, even after a successful retry.
    Status cleanup = Status::Ok;
    uint32_t drainErrors = 0;
    bool drainOverflow = false;
};

// Owner thread, including callbacks, up to Release. On rejection no output is written.
// Use kFailureVersion and sizeof(RuntimeFailures). Pending lifecycle steps
// are not errors. Frame, delivery and submit callbacks are synchronous:
// Pending from them is Invalid. A failed submit is terminal only on shutdown.
[[nodiscard]] Status QueryFailures(RuntimeToken token, uint32_t version, uint32_t bytes,
                                   RuntimeFailures* out) noexcept;

[[nodiscard]] uint32_t RuntimeVersion() noexcept;
// Supply a separate empty output. On failure it is cleared. All subsequent operations
// belong to the creating thread and the same library image.
[[nodiscard]] Status CreateRuntime(uint32_t version, uint32_t bytes, const RuntimeConfig* config,
                                   RuntimeToken& out) noexcept;
[[nodiscard]] Status Start(RuntimeToken token) noexcept;
[[nodiscard]] Status Pump(RuntimeToken token) noexcept;
// On error only the attempted token is meaningful.
[[nodiscard]] Status QueryRuntime(RuntimeToken token, RuntimeInfo& out) noexcept;
[[nodiscard]] Status RequestStop(RuntimeToken token) noexcept;
// Pending preserves ownership. Keep pumping until Stopped, even after a startup error.
[[nodiscard]] Status Release(RuntimeToken token) noexcept;

} // namespace nova
