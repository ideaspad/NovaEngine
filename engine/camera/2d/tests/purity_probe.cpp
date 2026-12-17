#include <cstdint>

#include "camera2d.hpp"
#include "memory/allocator.hpp"
#include "memory/ownership.hpp"

int main() {
    nova::HeapAllocator heap;
    auto system = nova::MakeUnique<nova::camera::Camera2DSystem>(heap.Context());
    if (!system) {
        return 6;
    }
    nova::camera::ScreenAdapterConfig cfg;
    cfg.designWidth = 720.0f;
    cfg.designHeight = 1280.0f;
    cfg.scaleMode = nova::camera::ScaleMode::Letterbox;
    cfg.maxDpr = 2.0f;

    if (system->RegisterViewport(1u, cfg).IsErr()) {
        return 1;
    }

    nova::camera::SurfaceMetrics metrics;
    metrics.logicalWidth = 400u;
    metrics.logicalHeight = 800u;
    metrics.rawDpr = 3.0f;
    if (system->CommitSurfaceMetrics(1u, metrics).IsErr()) {
        return 2;
    }

    const nova::Result<nova::camera::SnapshotToken> token = system->GetSnapshotToken(1u);
    if (token.IsErr()) {
        return 3;
    }

    const nova::Result<nova::Vec2> worldCenter =
        system->ScreenToWorld2D(token.Value(), nova::Vec2(200.0f, 400.0f), nova::camera::CameraSample::FixedTick);
    if (worldCenter.IsErr()) {
        return 4;
    }
    if (!worldCenter.Value().ApproxEquals(nova::Vec2(0.0f, 0.0f), 1e-3f)) {
        return 5;
    }
    return 0;
}
