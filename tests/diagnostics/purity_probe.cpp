#include <stdio.h>

#include "diagnostics.hpp"
#include "memory/allocator.hpp"

namespace {

[[maybe_unused]] uint64_t MockClockNs(void* state) noexcept {
    uint64_t* counter = static_cast<uint64_t*>(state);
    *counter += 1000u;
    return *counter;
}

} // namespace

int main() {
    using namespace nova;
    using namespace nova::diag;

    int debugDrawSideEffect = 0;
    int telemetrySideEffect = 0;
    int verifySideEffect = 0;
    uint64_t clockCounter = 0;
    (void)clockCounter;

    HeapAllocator allocator;
    static MemoryTagRegistry memoryRegistry;
    static DiagnosticsServer server;
    static CpuProfiler cpuProfiler;
    static FailureCaptureBuffer failureBuffer;
    memoryRegistry.Reset();
    server.Reset();
    cpuProfiler.Reset();
    failureBuffer.Reset();

#if NOVA_DIAG_ENABLE_HEAVY_TRACE
    static TelemetryCollector telemetryCollector;
    telemetryCollector.Reset();
#endif

#if NOVA_DIAG_ENABLE_DEBUG_DRAW
    DebugDrawCollector collector;
    DebugDrawBudget budget{};
    budget.maxLines2D = 64;
    budget.maxRects2D = 16;
    budget.maxCircles2D = 16;
    budget.maxMarkers2D = 16;
    if (collector.Initialize(allocator.Context(), budget, &memoryRegistry) != ErrorCode::Ok) {
        return 1;
    }
#endif

    NOVA_DEBUG_DRAW_BEGIN_FRAME(collector, 1u, 0.016f);
    NOVA_DEBUG_DRAW_LINE_2D(collector, Vec2(static_cast<float>(++debugDrawSideEffect), 0.0f), Vec2(10.0f, 10.0f),
                            ColorRGBA8(255, 0, 0, 255), DebugDrawSpace::World, 1u, 0u, 0.0f);
    NOVA_DEBUG_DRAW_END_FRAME(collector);

    NOVA_PROFILE_FRAME(cpuProfiler, 1u, 16.0);
    {
        NOVA_PROFILE_SCOPE(cpuProfiler, "PurityScope", 1u, 1u, &MockClockNs, &clockCounter);
    }

    NOVA_TELEMETRY_UPDATE_JOBS(telemetryCollector, (++telemetrySideEffect, JobPoolTelemetry{}));
    NOVA_TELEMETRY_UPDATE_UI(telemetryCollector, (++telemetrySideEffect, UiSubsystemTelemetry{}));
    NOVA_TELEMETRY_UPDATE_VFX(telemetryCollector, (++telemetrySideEffect, VfxSubsystemTelemetry{}));
    NOVA_TELEMETRY_UPDATE_SCRIPTING(telemetryCollector, (++telemetrySideEffect, ScriptHotReloadTelemetry{}));
    NOVA_TELEMETRY_UPDATE_MEMORY_RESIDENCY(telemetryCollector, (++telemetrySideEffect, MemoryResidencyTelemetry{}));
    NOVA_TELEMETRY_UPDATE_FRAME_TIMING(telemetryCollector, (++telemetrySideEffect, FrameTimingTelemetry{}));
    NOVA_TELEMETRY_UPDATE_RENDER_BATCH_SHADER(telemetryCollector,
                                              (++telemetrySideEffect, RenderBatchShaderTelemetry{}));

    const ErrorCode verifyResult = NOVA_VERIFY((++verifySideEffect, true), ErrorCode::InvalidState, "purity verify");
    if (verifyResult != ErrorCode::Ok || verifySideEffect != 1) {
        return 2;
    }

    const MetricValue missing = server.QueryMetric(9999u);
    if (missing.state != MetricState::Unavailable) {
        return 3;
    }

#if NOVA_DIAG_ENABLE_DEBUG_DRAW
    if (debugDrawSideEffect != 1 || telemetrySideEffect != 7) {
        return 4;
    }
    collector.Shutdown();
#else
    if (debugDrawSideEffect != 0 || telemetrySideEffect != 0) {
        return 5;
    }
#endif

    if (allocator.ActiveCount() != 0 || allocator.ActiveBytes() != 0 || !memoryRegistry.VerifyAllBalances()) {
        return 6;
    }

    (void)failureBuffer.HasCapturedFailure();
    printf("NOVA_DIAG_PURITY profile=%s tag=%s draw_eval=%d verify_eval=%d leaks=0 ok\n",
           BuildProfileName(CurrentBuildProfile()), DiagnosticsVersionTag(), debugDrawSideEffect, verifySideEffect);
    return 0;
}
