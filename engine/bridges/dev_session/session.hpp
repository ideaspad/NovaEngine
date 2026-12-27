#pragma once

#include <nova/frame.hpp>
#include <nova/halo.hpp>

namespace nova::dev_session {

// Calls are synchronous on the Runtime owner thread. No pipe text, client
// handles or pointers to Runtime frame views travel across this boundary.
enum class ControlOp { Query, Pause, Inject, Step, Resume, Pump, Detach };

struct ControlRequest {
    ControlOp op = ControlOp::Query;
    uint64_t request = 0;
    uint64_t seq = 0;
    InputEdge edge{};
};

struct Delivery {
    uint64_t request = 0; // Zero denotes input supplied directly by the host.
    uint64_t seq = 0;
    InputReceipt receipt{};
};

struct ControlReply {
    // Stable names from the host, never a message supplied by a client.
    const char* result = "ok";
    const char* reason = "none";
    const char* dev = "running";
    const char* event = "none";
    const char* error = nullptr;
    InputState input{};
    FrameReport frame{};
    bool frameAttempted = false;
    uint64_t serial = 0;
    uint64_t pending = 0;
    uint64_t pendingRequest = 0;
    uint64_t cancelledRequest = 0;
    uint64_t simulation = 0;
    uint64_t cleanups = 0;
    uint64_t completions = 0;
    uint64_t settlements = 0;
    uint64_t deliveryCount = 0;
    Delivery deliveries[kInputCapacity]{};
};

// Borrowed from the application for the duration of RunLocal. A target can
// exist before its provider is registered or its first object becomes ready.
struct Target {
    RuntimeToken runtime{};
    const halo::Api* api = nullptr;
    halo::Context* context = nullptr;
    halo::Token object{};
    bool registered = false;
    FrameReport lastFrame{};
    void* application = nullptr;
    Status (*control)(void*, const ControlRequest&, ControlReply&) noexcept = nullptr;
};

// Explicit development entry, on the Runtime owner thread between frames.
// One process, inherited local pipes only. EOF relinquishes all sessions.
// The caller still owns both applications, their objects and their cleanup.
[[nodiscard]] int RunLocal(Target& a, Target& b, bool allowWrite) noexcept;

} // namespace nova::dev_session
