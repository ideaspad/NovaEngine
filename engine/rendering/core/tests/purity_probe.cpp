#include <stdint.h>

#include "core/core.hpp"

int main() {
    nova::render::Viewport viewport;
    if (viewport.SetReferenceExtent(1280, 720).IsErr() || viewport.SetRect(0, 0, 1280, 720).IsErr() ||
        viewport.SetTargetExtent(nova::rhi::Extent2D{640, 360}).IsErr()) {
        return 1;
    }
    if (viewport.IsEmpty()) {
        return 1;
    }

    // Verify safe-area & scissor clamping helpers link cleanly with zero STL.
    const nova::render::SafeAreaInsets mobileSafe{24.0f, 40.0f, 24.0f, 32.0f};
    if (viewport.SetSafeAreaInsets(mobileSafe).IsErr()) {
        return 2;
    }
    const nova::render::SafeAreaInsets readBack = viewport.SafeArea();
    if (readBack.left != 24.0f || readBack.top != 40.0f || readBack.right != 24.0f || readBack.bottom != 32.0f) {
        return 3;
    }
    const nova::Result<nova::render::ClampedViewportResult> clamped =
            viewport.ResolveClampedForTarget(nova::rhi::Extent2D{640, 360});
    if (clamped.IsErr() || !clamped.Value().valid || clamped.Value().scissor.x != 24 ||
        clamped.Value().scissor.y != 40 || clamped.Value().scissor.width != 592 ||
        clamped.Value().scissor.height != 288) {
        return 4;
    }
    const nova::Result<nova::render::ClampedViewportResult> overrideClamped =
            viewport.ResolveClampedForTarget(nova::rhi::Extent2D{640, 360},
                                             nova::render::SafeAreaInsets{10.0f, 20.0f, 10.0f, 20.0f});
    if (overrideClamped.IsErr() || !overrideClamped.Value().valid || overrideClamped.Value().scissor.x != 10 ||
        overrideClamped.Value().scissor.y != 20 || overrideClamped.Value().scissor.width != 620 ||
        overrideClamped.Value().scissor.height != 320) {
        return 5;
    }
    const nova::Result<nova::rhi::Rect2D> subScissor =
            viewport.ClampSubScissorForTarget(nova::rhi::Rect2D{-10, 0, 700, 400}, nova::rhi::Extent2D{640, 360});
    if (subScissor.IsErr() || subScissor.Value().x != 24 || subScissor.Value().y != 40 ||
        subScissor.Value().width != 592 || subScissor.Value().height != 288) {
        return 6;
    }
    const nova::Result<nova::rhi::Rect2D> subScissorOverride =
            viewport.ClampSubScissorForTarget(nova::rhi::Rect2D{-10, 0, 700, 400}, nova::rhi::Extent2D{640, 360},
                                              nova::render::SafeAreaInsets{10.0f, 20.0f, 10.0f, 20.0f});
    if (subScissorOverride.IsErr() || subScissorOverride.Value().x != 10 || subScissorOverride.Value().y != 20 ||
        subScissorOverride.Value().width != 620 || subScissorOverride.Value().height != 320) {
        return 7;
    }
    const nova::Result<nova::rhi::ViewportRect> staticVp = nova::render::Viewport::ClampViewportRect(
            nova::rhi::ViewportRect{-10.0f, 0.0f, 700.0f, 400.0f, 0.0f, 1.0f}, nova::rhi::Extent2D{640, 360},
            mobileSafe);
    if (staticVp.IsErr() || staticVp.Value().x != 24.0f || staticVp.Value().y != 40.0f ||
        staticVp.Value().width != 592.0f || staticVp.Value().height != 288.0f) {
        return 8;
    }
    const nova::Result<nova::rhi::Rect2D> staticScissor = nova::render::Viewport::ClampScissorRect(
            nova::rhi::Rect2D{-10, 0, 700, 400}, nova::rhi::Extent2D{640, 360}, mobileSafe);
    if (staticScissor.IsErr() || staticScissor.Value().x != 24 || staticScissor.Value().y != 40 ||
        staticScissor.Value().width != 592 || staticScissor.Value().height != 288) {
        return 9;
    }

    // Verify zero-STL execution diagnostics & device-epoch reset recovery APIs.
    nova::HeapAllocator allocator;
    {
        nova::render::RenderPipeline pipeline;
        if (pipeline.Initialize(allocator.Context(), 8, 16).IsErr()) {
            return 10;
        }
        if (pipeline.RecoverFromDeviceEpochReset(0u).Code() != nova::ErrorCode::InvalidArgument) {
            return 11;
        }
        if (pipeline.RecoverFromDeviceEpochReset(2u).IsErr()) {
            return 12;
        }
        const nova::render::RenderGraphExecutionDiagnostics diag = pipeline.QueryExecutionDiagnostics();
        if (!diag.valid || diag.deviceEpochRecoveryCount != 1u || diag.activeDeviceEpoch != 2u ||
            diag.transientPeak.compiledPlanEpoch != 2u ||
            diag.transientPeak.lastInvalidationReason != nova::render::PlanInvalidationReason::DeviceEpochChanged ||
            !diag.passTimings.IsEmpty()) {
            return 13;
        }
    }
    if (allocator.ActiveCount() != 0u || allocator.ActiveBytes() != 0u) {
        return 14;
    }
    return 0;
}
