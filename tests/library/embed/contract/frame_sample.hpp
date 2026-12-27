#pragma once

#include <nova/runtime.hpp>

namespace nova::sample {

// A pair of hosts may have the same local frame number. Consult the authoritative
// frame as well as the runtime, never a "closed" bit supplied by the caller.
struct FrameToken {
    RuntimeToken runtime{};
    uint64_t frameId = 0;
    constexpr bool operator==(const FrameToken&) const noexcept = default;
};

struct FrameSample {
    FrameToken current{};
    bool closed = false;

    [[nodiscard]] Status Close(FrameToken supplied) noexcept {
        if (!supplied.frameId || supplied != current) {
            return Status::Stale;
        }
        RuntimeInfo info{};
        const Status result = QueryRuntime(supplied.runtime, info);
        if (result != Status::Ok) {
            return result;
        }
        if (closed || info.state != RuntimeState::Ready) {
            return Status::Conflict;
        }
        closed = true;
        return Status::Ok;
    }
};

} // namespace nova::sample
