#pragma once
#include <nova/trace_session.hpp>

namespace nova::trace {
struct Client {
    uint64_t session = 0;
    uint64_t last = 0;
    bool control = false;
};
struct Inputs {
    Delivery pending[kInputCapacity]{};
    uint32_t count = 0;
};
struct Channel {
    Host host{};
    Client clients[8]{};
    History* history = nullptr;
    Inputs inputs{};
    bool busy = false;
};

namespace detail {
struct ImagePart {
    uint32_t first = 0;
    uint32_t count = 0;
};
inline constexpr uint32_t kImagePartPixels = 4096;

struct ProjectCall {
    const Project* project = nullptr;
    const char* text = nullptr;
    uint32_t size = 0;
};

// Framing excludes LF. Invalid syntax does not consume a request sequence.
Status Parse(const char* line, uint32_t size, Request& out, ProjectCall* = nullptr, ImagePart* part = nullptr) noexcept;
Status Format(const Reply&, char* out, uint32_t capacity, uint32_t& used, const Properties* = nullptr,
              ImagePart* part = nullptr) noexcept;
void Process(Channel&, const Request&, Reply&, const ProjectCall* = nullptr) noexcept;
Status Disconnect(Channel&) noexcept;

// Inputs owns the pending-injection map. Pull actual receipts after an application
// action and before returning control. No synthesized game or UI delivery.
Status Inject(RuntimeToken, Inputs&, const Request&, Reply&) noexcept;
Status Collect(RuntimeToken, Inputs&, Reply&) noexcept;
Status CancelInputs(RuntimeToken, Inputs&, Reply&) noexcept;
} // namespace detail
} // namespace nova::trace
