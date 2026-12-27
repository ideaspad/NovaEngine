#pragma once
#include <nova/trace.hpp>

namespace nova::trace {
inline constexpr uint32_t kCommandBytes = 2048;
inline constexpr uint32_t kReplyBytes = 65536;
inline constexpr uint32_t kProtocol = 2;
enum class Op : uint32_t {
    Hello,
    Query,
    Pause,
    Resume,
    Inject,
    Focus,
    Suspend,
    Step,
    Pump,
    Move,
    Region,
    Image,
    Stop,
    Detach,
    Project
};
enum class Mode : uint32_t { Plain, Overlay, Shift, Double, Fail, Exit };
enum class State : uint32_t { Running, Paused, Stopping, Stopped };
struct Request {
    Op op = Op::Query;
    uint32_t protocol = kProtocol;
    uint64_t run = 0;
    uint64_t session = 0;
    uint64_t seq = 0;
    bool control = false; // Role requested in Hello.
    Key key{};            // All requests after Hello specify runtime, buildId, revision and mount.
    InputEdge input{};
    bool value = false;
    Mode mode = Mode::Plain;
    Capture capture = Capture::Off;
    Region region{};
    resources::Digest delivery{};
    resources::Digest sourceMap{};
};

struct Snapshot {
    resources::MountInfo current{};
    State state = State::Running;
    InputState input{};
    uint64_t games = 0;
    FrameToken last{};
    resources::Revision change{};
};
struct Delivery {
    uint64_t session = 0;
    uint64_t seq = 0;
    InputEdge edge{};
    InputReceipt receipt{};
    bool queued = false;
};
struct Reply {
    const char* result = "ok";
    const char* reason = "none";
    uint64_t run = 0;
    uint64_t session = 0;
    uint64_t seq = 0;
    bool control = false;
    RuntimeToken runtime{};
    Snapshot snapshot{};
    Delivery input[kInputCapacity]{};
    uint32_t inputCount = 0;
    FrameReport report{};
    Frame frames[2]{};
    uint32_t frameCount = 0;
    View view{}; // Borrowed for a region or image response only.
    Page page{};
    bool image = false;
    uint64_t elapsedNs = 0; // Zero means no host measurement.
};

struct Host {
    uint64_t run = 0;
    RuntimeToken runtime{};
    bool allowControl = false;
    Limits limits{};
    void* context = nullptr;
    Status (*inspect)(void*, Snapshot&) noexcept = nullptr;
    Status (*execute)(void*, const Request&, History*, Reply&) noexcept = nullptr;
};
struct Channel;
[[nodiscard]] Status Start(const Host&, Channel*&) noexcept;
// Lines exclude LF and NUL. Reserve kReplyBytes+1 bytes including the terminating NUL.
[[nodiscard]] Status Exchange(Channel&, const char* line, uint32_t size, char* out, uint32_t capacity,
                              uint32_t& used) noexcept;
// Opt-in for application-defined commands on the same authenticated local session.
// The command borrows non-terminated text without the final " end". Both callbacks
// are required. Keep property names (unique ASCII identifiers up to 31 bytes) live
// through serialization. Observation failure does not roll back an action.
inline constexpr uint32_t kMaxProperties = 96;
struct Property {
    const char* name = nullptr;
    uint64_t value = 0;
};
struct Properties {
    Property rows[kMaxProperties]{};
    uint32_t count = 0;
};
struct Project {
    void* context = nullptr;
    Status (*command)(void*, const Request&, const char* text, uint32_t size) noexcept = nullptr;
    Status (*observe)(void*, const Reply&, Properties&) noexcept = nullptr;
};
[[nodiscard]] Status ExchangeProject(Channel&, const Project&, const char* line, uint32_t size, char* out,
                                     uint32_t capacity, uint32_t& used) noexcept;
void DeviceLost(Channel&, uint64_t device) noexcept;
[[nodiscard]] Status Shutdown(Channel*&) noexcept;
} // namespace nova::trace
