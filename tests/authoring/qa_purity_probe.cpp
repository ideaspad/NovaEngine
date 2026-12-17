#include "ai_probe.hpp"
#include "localization.hpp"
#include "qa_reload_bridge.hpp"
#include "vfx.hpp"

#include <stdio.h>

int main() {
    using namespace nova;

    HeapAllocator heap;
    {
        const AllocatorContext alloc = heap.Context();

        // Pure headless probe check: CaptureFramePng MUST fail with UnsupportedPlatform.
        probe::LocalProbe probe;
        probe::Config cfg{7001u, 101u};
        cfg.profile = probe::BuildProfile::Development;
        cfg.local = true;
        cfg.dom = nullptr;
        cfg.pixels = nullptr;
        auto opened = probe.Open(alloc, cfg, 42u);
        if (!opened) {
            return 1;
        }
        auto capErr = probe.CaptureFramePng({7001u, opened.Value().worldEpoch, 1u});
        if (capErr.IsOk() || capErr.GetError().code != ErrorCode::UnsupportedPlatform) {
            return 2;
        }

        // Pure CPU VFX capability check (zero GPU backend).
        const rhi::DeviceCaps headlessCaps{};
        const vfx::SimCapabilityReport gpuCheck = vfx::EvaluateSimCapability(headlessCaps, vfx::SimMode::ForceGpu);
        if (gpuCheck.supported) {
            return 3;
        }

        // Pure localization check.
        i18n::LocalizationServer loc(alloc);
        if (!loc.AddLocaleNode("en-US") || !loc.BuildFallbackGraph()) {
            return 4;
        }

        // Pure reload session check.
        if (!qa::RunReloadPurityCheck(alloc)) {
            return 6;
        }
    }

    const uint64_t leaks = heap.ActiveCount() + heap.ActiveBytes() + heap.InvalidDeallocationCount() +
                           heap.CrossContextDeallocationCount();
    if (leaks != 0u) {
        printf("NOVA_QA_PURITY fail leaks=%llu\n", static_cast<unsigned long long>(leaks));
        return 7;
    }
    puts("NOVA_QA_PURITY ok leaks=0");
    return 0;
}
