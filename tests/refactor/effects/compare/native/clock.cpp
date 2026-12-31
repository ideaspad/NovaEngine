#include "clock.hpp"

#include "backends/d3d12/d3d12_device.hpp"
#include "direct_internal.hpp"

#if !defined(NOVA_SHIPPING) || NOVA_SHIPPING || !defined(NOVA_BACKEND_D3D12) || !NOVA_BACKEND_D3D12
#error This private clock requires the non-shipping D3D12 test target.
#endif

namespace fx {
Query PollClock(nova::direct::Display& display, NovaComposeStamp& stamp) noexcept {
    const auto* graphics = display.display;
    if (!graphics || !graphics->backend.gpu) {
        return Query::Lost;
    }
    if (!stamp.frame || !stamp.device || !stamp.epoch || stamp.epoch > UINT32_MAX || !stamp.completion) {
        return Query::Invalid;
    }
    if (graphics->stats.device != stamp.device) {
        return Query::Expired;
    }
    // The isolated target builds exactly one backend. d3d12_commands.inc puts
    // the pair around Record(), after buffer copies and before query resolve.
    // Presentation, CPU work and pixel readback are outside this interval.
    using Device = nova::rhi::D3D12Device;
    const auto& gpu = *static_cast<const Device*>(graphics->backend.gpu);
    const nova::rhi::SubmissionToken token{stamp.completion, static_cast<uint32_t>(stamp.epoch)};
    if (!token.IsValid()) {
        return Query::Invalid;
    }
    switch (gpu.PollTimestamps(token, stamp.begin, stamp.end, stamp.frequency)) {
        case Device::TimestampStatus::Ready:
            return stamp.frequency && stamp.begin && stamp.end > stamp.begin ? Query::Ready : Query::Invalid;
        case Device::TimestampStatus::Pending:
            return Query::Pending;
        case Device::TimestampStatus::Unsupported:
            return Query::Unsupported;
        case Device::TimestampStatus::Expired:
            return Query::Expired;
        case Device::TimestampStatus::Lost:
            return Query::Lost;
    }
    return Query::Invalid;
}
} // namespace fx
