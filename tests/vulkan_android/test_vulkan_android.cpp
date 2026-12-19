#include "android_vulkan_surface.hpp"
#include "td021_buffer_sync_tests.hpp"

#include <stdint.h>
#include <stdio.h>

#include "memory/allocator.hpp"

namespace {

int g_checks = 0;
int g_failures = 0;

void Check(bool cond, const char* name) {
    ++g_checks;
    if (!cond) {
        ++g_failures;
        fprintf(stderr, "FAIL: %s\n", name);
    }
}

} // namespace

int main() {
    using namespace nova;
    using namespace nova::rhi;
    using namespace nova::platform::vulkan_android;

    HeapAllocator heap;
    AllocatorContext alloc = MakeAllocatorContext(heap);

    {
        Check(!AndroidVulkanSurface::IsAndroidVulkanAvailable(), "host_not_android");
        String diag(alloc);
        AndroidVulkanConfig realCfg{};
        realCfg.enableMockDriverForTests = false;
        auto unsup = AndroidVulkanSurface::Create(alloc, realCfg, &diag);
        Check(!unsup.IsOk() && unsup.GetError().code == ErrorCode::UnsupportedPlatform, "non_android_rejected");

        AndroidVulkanConfig cfg{};
        cfg.width = 1080;
        cfg.height = 2400;
        cfg.minImageCount = 3;
        cfg.preferSrgb = true;
        cfg.enableMockDriverForTests = true;
        auto res = AndroidVulkanSurface::Create(alloc, cfg, &diag);
        Check(res.IsOk(), "create_mock_surface_ok");
        if (!res) {
            return 1;
        }
        AndroidVulkanSurface& surf = *res.Value();
        Check(surf.State() == SurfaceState::Active, "initial_active");
        Check(surf.Extent().width == 1080 && surf.Extent().height == 2400, "initial_extent");
        Check(surf.PreferredFormat() == Format::RGBA8Srgb, "srgb_format");
        Check(surf.Info().swapchainGeneration == 1 && surf.Info().imageCount == 3, "swapchain_gen_1");

        // Acquire + present 3 frames cycling through 3 swapchain images.
        for (u32 i = 0; i < 3u; ++i) {
            auto idx = surf.AcquireNextSwapchainImage();
            Check(idx.IsOk() && idx.Value() == i, "acquire_cycle");
            Check(surf.AcquireNextSwapchainImage().IsErr(), "reject_duplicate_acquire");
            Check(surf.Resize(800, 600).IsErr(), "reject_resize_with_pending_image");
            Check(surf.PresentSwapchainImage(i + 1).IsErr(), "reject_wrong_image");
            Check(surf.PresentSwapchainImage(idx.Value()).IsOk(), "present_cycle");
            Check(surf.PresentSwapchainImage(i).IsErr(), "reject_duplicate_present");
        }
        Check(surf.Stats().framesAcquired == 3 && surf.Stats().framesPresented == 3, "frame_counts_3");

        // Out-of-date + Recover() rebuilds swapchain cleanly.
        surf.NotifyOutOfDate();
        Check(surf.State() == SurfaceState::OutOfDate, "state_out_of_date");
        Check(!surf.AcquireNextSwapchainImage().IsOk(), "acquire_blocked_out_of_date");
        surf.Recover();
        Check(surf.State() == SurfaceState::Active && surf.Info().swapchainGeneration == 2, "recovered_gen_2");
        Check(surf.Stats().outOfDateRecoveries == 1, "out_of_date_recovery_counted");

        // Pre-rotation 90 deg landscape resize + 0x0 minimize pause + SuspendSurface + ResumeSurface.
        Check(surf.Resize(2400, 1080, PreTransform::Rotate90).IsOk(), "resize_landscape_rot90");
        Check(surf.Info().preTransform == PreTransform::Rotate90 && surf.Extent().width == 2400, "rot90_applied");

        Check(surf.Resize(0, 0).IsOk(), "resize_0x0");
        Check(surf.State() == SurfaceState::Minimized, "state_minimized");
        Check(!surf.AcquireNextSwapchainImage().IsOk(), "acquire_skipped_0x0");
        Check(surf.Stats().zeroAreaSkips == 1, "zero_area_skip_counted");

        Check(surf.SuspendSurface().IsOk(), "suspend_surface");
        Check(!surf.Info().surfaceCreated && surf.Stats().suspendCount == 1, "suspended_flags");
        Check(surf.Resize(640, 480).IsErr(), "resize_does_not_reattach");
        Check(surf.AcquireNextSwapchainImage().IsErr(), "no_acquire_while_suspended");

        int fakeWin = 7;
        Check(surf.ResumeSurface(&fakeWin, 1080, 2400).IsOk(), "resume_surface");
        Check(surf.ResumeSurface(&fakeWin, 1, 1).IsErr(), "reject_duplicate_resume");
        Check(surf.Info().surfaceCreated && surf.State() == SurfaceState::Active && surf.Stats().resumeCount == 1,
              "resumed_active");
        auto idxAfter = surf.AcquireNextSwapchainImage();
        Check(idxAfter.IsOk() && surf.PresentSwapchainImage(idxAfter.Value()).IsOk(), "present_after_resume");

        // Device lost rejects everything cleanly.
        surf.NotifyDeviceLost();
        Check(surf.State() == SurfaceState::Lost, "state_lost");
        Check(!surf.AcquireNextSwapchainImage().IsOk(), "acquire_rejected_lost");
        Check(!surf.Resize(800, 600).IsOk(), "resize_rejected_lost");

        // TD-021: Per-buffer / in-flight range sync regression & double-buffer comparison.
        nova::td021_test::RunTd021BufferSyncTests(alloc, Check);
    }

    const uint64_t leaks = heap.ActiveCount();
    Check(leaks == 0, "foundation_zero_leaks");
    printf("NOVA_VULKAN_ANDROID_TESTS checks=%d failures=%d leaks=%llu\n",
           g_checks, g_failures, static_cast<unsigned long long>(leaks));
    return (g_failures == 0 && leaks == 0) ? 0 : 1;
}
