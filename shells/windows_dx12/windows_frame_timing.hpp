#pragma once

#include "runtime_app.hpp"
#include "d3d12_device.hpp"

#if NOVA_DIAG_ENABLE_HEAVY_TRACE
#if defined(NOVA_WIN32_HOST_TRACE)
#include <stdio.h>
#endif

namespace nova::windows {

// Timestamp only the direct command list associated with the presented token.
// CPU submission and independent compute passes do not contribute to this value.
class FrameTiming {
public:
    void Record(runtime2d::Runtime2DApp& app, rhi::D3D12Device& device, bool replay) noexcept {
        auto* profiler = app.DevFrameProfiler();
        if (!profiler || replay) {
            return;
        }
        const auto current = profiler->Latest();
        if (!current.presentedFrame || current.presentedFrame != app.PresentFrameId()) {
            return;
        }
        for (auto& entry : m_entries) {
            if (!entry.token.IsValid()) {
                continue;
            }
            if (entry.frame.deviceGeneration != current.deviceGeneration) {
                entry = {};
                continue;
            }
            if (entry.frame.attempt != current.attempt) {
                Finish(*profiler, device, entry);
            }
        }
        auto& next = m_entries[m_cursor];
        if (next.token.IsValid()) {
            diag::GpuReadbackResult dropped{};
            dropped.queryId = next.queryId;
            dropped.dropped = true;
            (void)profiler->CompleteGpuPass(next.frame, dropped);
            next = {};
        }
        const auto token = app.LastSubmissionToken();
        const uint32_t id = 0xD3120000u + m_cursor;
        if (token.IsValid() && profiler->SubmitGpuPass(id, "D3D12.Direct") == ErrorCode::Ok) {
            next = {current, token, id};
            m_cursor = (m_cursor + 1u) % kSlots;
        }
    }

private:
    struct Entry {
        diag::FrameIdentity frame{};
        rhi::SubmissionToken token{};
        uint32_t queryId = 0;
    };
    static constexpr uint32_t kSlots = 8u;
    Entry m_entries[kSlots]{};
    uint32_t m_cursor = 0;

    static void Finish(diag::FrameProfiler& profiler, rhi::D3D12Device& device, Entry& entry) noexcept {
        using Status = rhi::D3D12Device::TimestampStatus;
        diag::GpuReadbackResult read{};
        read.queryId = entry.queryId;
        uint64_t frequency = 0;
        const auto status = device.PollTimestamps(entry.token, read.startTicks, read.endTicks, frequency);
        if (status == Status::Pending) {
            return;
        }
        read.deviceLost = status == Status::Lost;
        read.dropped = status == Status::Expired;
        read.timestampSupported = status != Status::Unsupported;
        read.timestampPeriodNs = frequency ? 1.0e9 / static_cast<double>(frequency) : 0.0;
        read.disjoint = read.endTicks < read.startTicks;
        const auto result = profiler.CompleteGpuPass(entry.frame, read);
#if defined(NOVA_WIN32_HOST_TRACE)
        if (result == ErrorCode::Ok) {
            const auto& pass = profiler.LatestGpuPass();
            if (pass.durationMs.IsAvailable()) {
                printf("NOVA_GPU_TIME {\"frame\":%llu,\"readback\":%llu,\"device\":%u,"
                       "\"ticks\":%llu,\"frequency\":%llu,\"ms\":%.9f,\"available\":1}\n",
                       pass.submissionFrameId, pass.readbackFrameId, entry.frame.deviceGeneration,
                       read.endTicks - read.startTicks, frequency, pass.durationMs.value);
            } else {
                printf("NOVA_GPU_TIME {\"frame\":%llu,\"readback\":%llu,\"device\":%u,"
                       "\"available\":0,\"reason\":\"%s\"}\n",
                       pass.submissionFrameId, pass.readbackFrameId, entry.frame.deviceGeneration,
                       diag::UnavailableReasonName(pass.durationMs.reason));
            }
        }
#else
        (void)result;
#endif
        entry = {};
    }
};
} // namespace nova::windows
#endif
