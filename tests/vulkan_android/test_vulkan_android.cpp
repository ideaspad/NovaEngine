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

void RunCreateValidationTests(nova::AllocatorContext alloc) {
    using namespace nova;
    using namespace nova::rhi;
    using namespace nova::platform::vulkan_android;

    Check(!AndroidVulkanSurface::IsAndroidVulkanAvailable(), "host_not_android");

    String diag(alloc);

    // Invalid allocator rejected cleanly.
    {
        AndroidVulkanConfig cfg{};
        cfg.enableMockDriverForTests = true;
        auto res = AndroidVulkanSurface::Create(AllocatorContext{}, cfg, &diag);
        Check(res.IsErr() && res.GetError().code == ErrorCode::InvalidArgument, "create_invalid_allocator_rejected");
    }

    // Non-Android host rejects non-mock driver.
    {
        AndroidVulkanConfig realCfg{};
        realCfg.enableMockDriverForTests = false;
        auto unsup = AndroidVulkanSurface::Create(alloc, realCfg, &diag);
        Check(unsup.IsErr() && unsup.GetError().code == ErrorCode::UnsupportedPlatform && !diag.View().IsEmpty(),
              "non_android_rejected_with_diag");
    }

    // minImageCount bounds: invalid (1, 17, UINT32_MAX) rejected; valid (0->3, 2, 16) accepted.
    {
        const u32 badCounts[3] = {1u, 17u, UINT32_MAX};
        for (u32 i = 0; i < 3u; ++i) {
            AndroidVulkanConfig cfg{};
            cfg.enableMockDriverForTests = true;
            cfg.minImageCount = badCounts[i];
            diag.Clear();
            auto res = AndroidVulkanSurface::Create(alloc, cfg, &diag);
            Check(res.IsErr() && res.GetError().code == ErrorCode::InvalidArgument && !diag.View().IsEmpty(),
                  "create_bad_min_image_count_rejected");
        }

        const u32 goodCounts[3] = {0u, 2u, 16u};
        const u32 expectedCounts[3] = {3u, 2u, 16u};
        for (u32 i = 0; i < 3u; ++i) {
            AndroidVulkanConfig cfg{};
            cfg.enableMockDriverForTests = true;
            cfg.minImageCount = goodCounts[i];
            cfg.preferSrgb = (i == 0u);
            auto res = AndroidVulkanSurface::Create(alloc, cfg, &diag);
            Check(res.IsOk(), "create_valid_min_image_count_ok");
            if (res.IsOk()) {
                Check(res.Value()->Info().imageCount == expectedCounts[i], "create_image_count_matches");
                Check(res.Value()->PreferredFormat() == (cfg.preferSrgb ? Format::RGBA8Srgb : Format::RGBA8Unorm),
                      "create_format_matches");
                Check(!res.Value()->Info().isRealAndroidVulkan &&
                          res.Value()->Info().apiVersion == ((1u << 22) | (3u << 12)),
                      "create_mock_info_honest");
            }
        }
    }

    // Extent bounds: >65535 rejected; 65535x65535 accepted.
    {
        AndroidVulkanConfig badW{};
        badW.enableMockDriverForTests = true;
        badW.width = 65536u;
        badW.height = 1080u;
        auto resW = AndroidVulkanSurface::Create(alloc, badW, &diag);
        Check(resW.IsErr() && resW.GetError().code == ErrorCode::InvalidArgument, "create_width_oob_rejected");

        AndroidVulkanConfig badH{};
        badH.enableMockDriverForTests = true;
        badH.width = 1080u;
        badH.height = 65536u;
        auto resH = AndroidVulkanSurface::Create(alloc, badH, &diag);
        Check(resH.IsErr() && resH.GetError().code == ErrorCode::InvalidArgument, "create_height_oob_rejected");

        AndroidVulkanConfig maxCfg{};
        maxCfg.enableMockDriverForTests = true;
        maxCfg.width = 65535u;
        maxCfg.height = 65535u;
        auto resMax = AndroidVulkanSurface::Create(alloc, maxCfg, &diag);
        Check(resMax.IsOk() && resMax.Value()->Extent().width == 65535u && resMax.Value()->Extent().height == 65535u,
              "create_max_extent_accepted");
    }

    // Zero-extent Create (0x0, 0xH, Wx0) starts cleanly in Minimized without swapchain activation.
    {
        const u32 zeroWidths[3] = {0u, 0u, 1080u};
        const u32 zeroHeights[3] = {0u, 2400u, 0u};
        for (u32 i = 0; i < 3u; ++i) {
            int winToken = static_cast<int>(10 + i);
            AndroidVulkanConfig cfg{};
            cfg.nativeWindow = &winToken;
            cfg.width = zeroWidths[i];
            cfg.height = zeroHeights[i];
            cfg.enableMockDriverForTests = true;
            auto res = AndroidVulkanSurface::Create(alloc, cfg, &diag);
            Check(res.IsOk(), "create_zero_extent_ok");
            if (res.IsOk()) {
                AndroidVulkanSurface& surf = *res.Value();
                Check(surf.State() == SurfaceState::Minimized, "create_zero_extent_minimized");
                Check(surf.Info().surfaceCreated && !surf.Info().swapchainActive, "create_zero_extent_flags");
                Check(surf.Extent().width == 0u && surf.Extent().height == 0u, "create_zero_extent_normalized_0x0");
                Check(surf.SurfaceGeneration() == 1u && surf.Info().swapchainGeneration == 0u,
                      "create_zero_extent_generations");
                Check(surf.Stats().swapchainRebuilds == 0u, "create_zero_extent_no_rebuild");
                Check(surf.ActiveNativeWindow() == &winToken && surf.MatchesNativeWindow(&winToken),
                      "create_zero_extent_window_tracked");
                Check(!surf.IsGenerationCurrent(1u, 0u) && !surf.IsGenerationCurrent(1u, 1u),
                      "create_zero_extent_not_current");
                auto acq = surf.AcquireNextSwapchainImage();
                Check(acq.IsErr() && acq.GetError().code == ErrorCode::InvalidState &&
                          surf.Stats().zeroAreaSkips == 1u,
                      "create_zero_extent_acquire_skipped");
                // Recover() and NotifyOutOfDate() are no-ops while Minimized.
                surf.NotifyOutOfDate();
                Check(surf.State() == SurfaceState::Minimized, "minimized_ignores_notify_out_of_date");
                surf.Recover();
                Check(surf.State() == SurfaceState::Minimized && surf.Stats().outOfDateRecoveries == 0u,
                      "minimized_ignores_recover");
                // Growing to valid extent activates swapchain gen 1.
                Check(surf.Resize(720u, 1280u).IsOk(), "zero_extent_grow_activates");
                Check(surf.State() == SurfaceState::Active && surf.Info().swapchainActive &&
                          surf.Info().swapchainGeneration == 1u && surf.IsGenerationCurrent(1u, 1u),
                      "zero_extent_grown_active");
                auto idx = surf.AcquireNextSwapchainImage();
                Check(idx.IsOk() && surf.PresentSwapchainImage(idx.Value(), 1u).IsOk(),
                      "zero_extent_grown_present_ok");
            }
        }
    }
}

void RunSurfaceLifecycleHardeningTests(nova::AllocatorContext alloc) {
    using namespace nova;
    using namespace nova::rhi;
    using namespace nova::platform::vulkan_android;

    int win1 = 101;
    int win2 = 202;
    int win3 = 303;
    int foreignWin = 999;

    String diag(alloc);
    AndroidVulkanConfig cfg{};
    cfg.nativeWindow = &win1;
    cfg.width = 1080u;
    cfg.height = 2400u;
    cfg.minImageCount = 3u;
    cfg.preferSrgb = true;
    cfg.enableMockDriverForTests = true;
    auto res = AndroidVulkanSurface::Create(alloc, cfg, &diag);
    Check(res.IsOk(), "create_mock_surface_ok");
    if (res.IsErr()) {
        return;
    }
    AndroidVulkanSurface& surf = *res.Value();
    Check(surf.State() == SurfaceState::Active, "initial_active");
    Check(surf.Extent().width == 1080u && surf.Extent().height == 2400u, "initial_extent");
    Check(surf.PreferredFormat() == Format::RGBA8Srgb, "srgb_format");
    Check(surf.SurfaceGeneration() == 1u && surf.Info().swapchainGeneration == 1u && surf.Info().imageCount == 3u,
          "swapchain_gen_1");
    Check(surf.ActiveNativeWindow() == &win1 && surf.MatchesNativeWindow(&win1) &&
              !surf.MatchesNativeWindow(&foreignWin) && !surf.MatchesNativeWindow(nullptr),
          "initial_native_window_matching");
    Check(surf.IsGenerationCurrent(1u, 1u) && !surf.IsGenerationCurrent(0u, 1u) && !surf.IsGenerationCurrent(1u, 0u) &&
              !surf.IsGenerationCurrent(2u, 1u) && !surf.IsGenerationCurrent(1u, 2u),
          "generation_current_matrix");

    // Acquire + present 3 frames cycling through 3 swapchain images, exercising generation-checked Present.
    for (u32 i = 0; i < 3u; ++i) {
        auto idx = surf.AcquireNextSwapchainImage();
        Check(idx.IsOk() && idx.Value() == i, "acquire_cycle");
        Check(surf.AcquireNextSwapchainImage().IsErr(), "reject_duplicate_acquire");
        Check(surf.Resize(800u, 600u).IsErr(), "reject_resize_with_pending_image");
        Check(surf.PresentSwapchainImage(i + 1u).IsErr(), "reject_wrong_image");
        // Generation-mismatch Present rejects without consuming the pending image.
        auto zeroGen = surf.PresentSwapchainImage(idx.Value(), 0u);
        Check(zeroGen.IsErr() && zeroGen.GetError().code == ErrorCode::SurfaceLost &&
                  !surf.LastDiagnostic().IsEmpty(),
              "reject_present_zero_gen");
        auto futureGen = surf.PresentSwapchainImage(idx.Value(), 2u);
        Check(futureGen.IsErr() && futureGen.GetError().code == ErrorCode::SurfaceLost, "reject_present_future_gen");
        Check(surf.PresentSwapchainImage(idx.Value(), 1u).IsOk(), "present_cycle_checked_gen");
        Check(surf.PresentSwapchainImage(i).IsErr(), "reject_duplicate_present");
    }
    Check(surf.Stats().framesAcquired == 3u && surf.Stats().framesPresented == 3u, "frame_counts_3");

    // Recover() while Active is a strict no-op.
    surf.Recover();
    Check(surf.Info().swapchainGeneration == 1u && surf.Stats().outOfDateRecoveries == 0u &&
              surf.Stats().swapchainRebuilds == 1u,
          "recover_noop_when_active");

    // Out-of-date while an image IS acquired: Recover() clears stale acquired state and rebuilds cleanly.
    {
        auto pending = surf.AcquireNextSwapchainImage();
        Check(pending.IsOk(), "acquire_before_ood");
        const u32 oldGen = surf.Info().swapchainGeneration;
        surf.NotifyOutOfDate();
        Check(surf.State() == SurfaceState::OutOfDate && !surf.Info().swapchainActive &&
                  !surf.IsGenerationCurrent(surf.SurfaceGeneration(), oldGen),
              "state_out_of_date");
        auto acqOod = surf.AcquireNextSwapchainImage();
        Check(acqOod.IsErr() && acqOod.GetError().code == ErrorCode::SurfaceLost, "acquire_blocked_out_of_date");

        // Recover() clears the in-flight acquisition from oldGen and advances swapchainGeneration.
        surf.Recover();
        Check(surf.State() == SurfaceState::Active && surf.Info().swapchainActive &&
                  surf.Info().swapchainGeneration == oldGen + 1u,
              "recovered_gen_2");
        Check(surf.Stats().outOfDateRecoveries == 1u, "out_of_date_recovery_counted");
        // Stale present using oldGen is rejected even after recovery.
        auto stalePres = surf.PresentSwapchainImage(pending.Value(), oldGen);
        Check(stalePres.IsErr() && stalePres.GetError().code == ErrorCode::SurfaceLost,
              "stale_gen_present_rejected_after_recover");
        // Fresh acquire + present on recovered generation succeeds cleanly.
        auto fresh = surf.AcquireNextSwapchainImage();
        Check(fresh.IsOk() && surf.PresentSwapchainImage(fresh.Value(), surf.Info().swapchainGeneration).IsOk(),
              "fresh_frame_after_ood_recover");
    }

    // Out-of-date with explicit Present attempt before Recover() also returns SurfaceLost and clears acquired.
    {
        auto pending = surf.AcquireNextSwapchainImage();
        Check(pending.IsOk(), "acquire_before_ood_present");
        surf.NotifyOutOfDate();
        auto presOod = surf.PresentSwapchainImage(pending.Value());
        Check(presOod.IsErr() && presOod.GetError().code == ErrorCode::SurfaceLost, "present_fails_when_ood");
        surf.Recover();
        Check(surf.State() == SurfaceState::Active && surf.Stats().outOfDateRecoveries == 2u,
              "recover_after_ood_present_fail");
    }

    // PreTransform validation & all valid rotations + invalid bounds/enum guards.
    {
        const u32 genBefore = surf.Info().swapchainGeneration;
        auto badTransform = surf.Resize(1080u, 2400u, static_cast<PreTransform>(4u));
        Check(badTransform.IsErr() && badTransform.GetError().code == ErrorCode::InvalidArgument &&
                  surf.Info().swapchainGeneration == genBefore,
              "resize_invalid_pretransform_rejected");
        auto badExtentW = surf.Resize(65536u, 1080u, PreTransform::Identity);
        auto badExtentH = surf.Resize(1080u, 65536u, PreTransform::Identity);
        Check(badExtentW.IsErr() && badExtentW.GetError().code == ErrorCode::InvalidArgument &&
                  badExtentH.IsErr() && badExtentH.GetError().code == ErrorCode::InvalidArgument &&
                  surf.Info().swapchainGeneration == genBefore,
              "resize_oob_extent_rejected");

        Check(surf.Resize(2400u, 1080u, PreTransform::Rotate90).IsOk(), "resize_landscape_rot90");
        Check(surf.Info().preTransform == PreTransform::Rotate90 && surf.Extent().width == 2400u, "rot90_applied");
        Check(surf.Resize(1080u, 2400u, PreTransform::Rotate180).IsOk() &&
                  surf.Info().preTransform == PreTransform::Rotate180,
              "rot180_applied");
        Check(surf.Resize(2400u, 1080u, PreTransform::Rotate270).IsOk() &&
                  surf.Info().preTransform == PreTransform::Rotate270,
              "rot270_applied");

        // Recover() preserves current PreTransform (Rotate270).
        surf.NotifyOutOfDate();
        surf.Recover();
        Check(surf.State() == SurfaceState::Active && surf.Info().preTransform == PreTransform::Rotate270,
              "recover_preserves_pretransform");
    }

    // Zero-dimension Resizes (0xH, Wx0, 0x0) minimize cleanly and block acquire/present.
    {
        const u32 genBeforeZero = surf.Info().swapchainGeneration;
        Check(surf.Resize(0u, 1080u).IsOk(), "resize_0xH");
        Check(surf.State() == SurfaceState::Minimized && !surf.Info().swapchainActive &&
                  surf.Extent().width == 0u && surf.Extent().height == 0u &&
                  surf.Info().swapchainGeneration == genBeforeZero,
              "resize_0xH_minimized");
        Check(surf.Resize(1080u, 0u).IsOk() && surf.State() == SurfaceState::Minimized, "resize_Wx0_minimized");
        Check(surf.Resize(0u, 0u).IsOk() && surf.State() == SurfaceState::Minimized, "resize_0x0_minimized");
        const u64 skipsBefore = surf.Stats().zeroAreaSkips;
        Check(surf.AcquireNextSwapchainImage().IsErr() && surf.Stats().zeroAreaSkips == skipsBefore + 1u,
              "acquire_skipped_0x0");
        Check(surf.PresentSwapchainImage(0u).IsErr(), "present_rejected_0x0");
        // Restore active state before suspend checks.
        Check(surf.Resize(1080u, 2400u, PreTransform::Identity).IsOk() && surf.State() == SurfaceState::Active,
              "restore_active_from_minimized");
    }

    // Window-guarded SuspendSurface, double-suspend rejection, and ResumeSurface rollback/0x0 hardening.
    {
        // Mismatched or null window must be rejected without suspending the live surface.
        auto badSuspNull = surf.SuspendSurface(nullptr);
        Check(badSuspNull.IsErr() && badSuspNull.GetError().code == ErrorCode::InvalidState &&
                  surf.Info().surfaceCreated && surf.State() == SurfaceState::Active &&
                  !surf.LastDiagnostic().IsEmpty(),
              "suspend_null_window_rejected");
        auto badSuspForeign = surf.SuspendSurface(&foreignWin);
        Check(badSuspForeign.IsErr() && badSuspForeign.GetError().code == ErrorCode::InvalidState &&
                  surf.Info().surfaceCreated && surf.State() == SurfaceState::Active,
              "suspend_stale_window_rejected");

        // Suspend while an image is acquired clears acquisition and succeeds when window matches.
        auto acqBeforeSusp = surf.AcquireNextSwapchainImage();
        Check(acqBeforeSusp.IsOk(), "acquire_before_suspend");
        const u32 genBeforeSusp = surf.Info().swapchainGeneration;
        const u32 surfGenBeforeSusp = surf.SurfaceGeneration();
        Check(surf.SuspendSurface(&win1).IsOk(), "suspend_matching_window_ok");
        Check(!surf.Info().surfaceCreated && !surf.Info().swapchainActive && surf.ActiveNativeWindow() == nullptr &&
                  !surf.MatchesNativeWindow(&win1) && surf.State() == SurfaceState::Minimized &&
                  surf.Stats().suspendCount == 1u && surf.SurfaceGeneration() == surfGenBeforeSusp,
              "suspended_flags_and_window_cleared");
        Check(!surf.IsGenerationCurrent(surfGenBeforeSusp, genBeforeSusp), "suspended_gen_not_current");
        Check(surf.PresentSwapchainImage(acqBeforeSusp.Value()).IsErr(), "present_rejected_after_suspend");

        // Double-suspend (both unguarded and guarded) MUST fail and MUST NOT increment suspendCount.
        auto dblSusp = surf.SuspendSurface();
        Check(dblSusp.IsErr() && dblSusp.GetError().code == ErrorCode::InvalidState &&
                  surf.Stats().suspendCount == 1u,
              "double_suspend_rejected");
        auto dblSuspWin = surf.SuspendSurface(&win1);
        Check(dblSuspWin.IsErr() && dblSuspWin.GetError().code == ErrorCode::InvalidState &&
                  surf.Stats().suspendCount == 1u,
              "double_suspend_guarded_rejected");

        // Resize, Acquire, NotifyOutOfDate, Recover while suspended.
        Check(surf.Resize(640u, 480u).IsErr(), "resize_does_not_reattach");
        Check(surf.AcquireNextSwapchainImage().IsErr(), "no_acquire_while_suspended");
        surf.NotifyOutOfDate();
        surf.Recover();
        Check(surf.State() == SurfaceState::Minimized && !surf.Info().surfaceCreated,
              "suspended_ignores_ood_and_recover");

        // ResumeSurface negative validation: null window and OOB extent keep surface cleanly suspended.
        auto resNull = surf.ResumeSurface(nullptr, 1080u, 2400u);
        Check(resNull.IsErr() && resNull.GetError().code == ErrorCode::InvalidArgument &&
                  !surf.Info().surfaceCreated && surf.SurfaceGeneration() == surfGenBeforeSusp &&
                  surf.Stats().resumeCount == 0u,
              "resume_null_window_rejected");
        auto resOobW = surf.ResumeSurface(&win2, 65536u, 2400u);
        auto resOobH = surf.ResumeSurface(&win2, 1080u, 65536u);
        Check(resOobW.IsErr() && resOobW.GetError().code == ErrorCode::InvalidArgument &&
                  resOobH.IsErr() && resOobH.GetError().code == ErrorCode::InvalidArgument &&
                  !surf.Info().surfaceCreated && surf.SurfaceGeneration() == surfGenBeforeSusp &&
                  surf.Stats().resumeCount == 0u,
              "resume_oob_extent_rejected_no_gen_bump");

        // ResumeSurface with 0x0 extent attaches win2 in Minimized state, bumps surfaceGeneration.
        Check(surf.ResumeSurface(&win2, 0u, 0u).IsOk(), "resume_zero_extent_ok");
        Check(surf.Info().surfaceCreated && !surf.Info().swapchainActive && surf.State() == SurfaceState::Minimized &&
                  surf.ActiveNativeWindow() == &win2 && surf.MatchesNativeWindow(&win2) &&
                  !surf.MatchesNativeWindow(&win1) && surf.SurfaceGeneration() == surfGenBeforeSusp + 1u &&
                  surf.Stats().resumeCount == 1u,
              "resumed_zero_extent_minimized");
        // Duplicate resume rejected while attached even in Minimized state.
        Check(surf.ResumeSurface(&win3, 1080u, 2400u).IsErr(), "reject_duplicate_resume_while_minimized");
        // Stale win1 cannot suspend active win2 (Android async onSurfaceDestroyed race).
        Check(surf.SuspendSurface(&win1).IsErr() && surf.Info().surfaceCreated && surf.MatchesNativeWindow(&win2),
              "stale_win1_cannot_suspend_win2");
        // Activate win2 via Resize and present a frame.
        Check(surf.Resize(1080u, 2400u).IsOk() && surf.State() == SurfaceState::Active, "resize_activates_win2");
        Check(!surf.IsGenerationCurrent(surfGenBeforeSusp, surf.Info().swapchainGeneration) &&
                  surf.IsGenerationCurrent(surf.SurfaceGeneration(), surf.Info().swapchainGeneration),
              "old_surface_gen_rejected_new_accepted");
        auto idxWin2 = surf.AcquireNextSwapchainImage();
        Check(idxWin2.IsOk() && surf.PresentSwapchainImage(idxWin2.Value(), surf.Info().swapchainGeneration).IsOk(),
              "present_after_zero_extent_resume");

        // Second suspend/resume cycle to win3 with non-zero extent directly activates swapchain.
        Check(surf.SuspendSurface(&win2).IsOk() && surf.Stats().suspendCount == 2u, "suspend_win2_ok");
        Check(surf.ResumeSurface(&win3, 1440u, 3200u).IsOk(), "resume_win3_ok");
        Check(surf.ResumeSurface(&win3, 1u, 1u).IsErr(), "reject_duplicate_resume");
        Check(surf.Info().surfaceCreated && surf.Info().swapchainActive && surf.State() == SurfaceState::Active &&
                  surf.ActiveNativeWindow() == &win3 && surf.SurfaceGeneration() == surfGenBeforeSusp + 2u &&
                  surf.Stats().resumeCount == 2u && surf.Extent().width == 1440u && surf.Extent().height == 3200u,
              "resumed_win3_active");
        auto idxWin3 = surf.AcquireNextSwapchainImage();
        Check(idxWin3.IsOk() && surf.PresentSwapchainImage(idxWin3.Value(), surf.Info().swapchainGeneration).IsOk(),
              "present_after_win3_resume");
    }

    // DeviceLost is strictly terminal across every operation.
    {
        auto acqBeforeLost = surf.AcquireNextSwapchainImage();
        Check(acqBeforeLost.IsOk(), "acquire_before_device_lost");
        const u32 curSurfGen = surf.SurfaceGeneration();
        const u32 curScGen = surf.Info().swapchainGeneration;
        surf.NotifyDeviceLost();
        Check(surf.State() == SurfaceState::Lost && !surf.Info().swapchainActive &&
                  !surf.IsGenerationCurrent(curSurfGen, curScGen) && !surf.LastDiagnostic().IsEmpty(),
              "state_lost");
        auto CheckLostErr = [](const auto& r, const char* name) {
            Check(r.IsErr() && r.GetError().code == ErrorCode::DeviceLost, name);
        };
        CheckLostErr(surf.AcquireNextSwapchainImage(), "acquire_rejected_lost");
        CheckLostErr(surf.PresentSwapchainImage(acqBeforeLost.Value()), "present_rejected_lost");
        CheckLostErr(surf.PresentSwapchainImage(acqBeforeLost.Value(), curScGen), "present_gen_rejected_lost");
        CheckLostErr(surf.Resize(800u, 600u), "resize_rejected_lost");
        CheckLostErr(surf.Resize(0u, 0u), "resize_0x0_rejected_lost");
        CheckLostErr(surf.SuspendSurface(), "suspend_rejected_lost");
        CheckLostErr(surf.SuspendSurface(&win3), "suspend_win_rejected_lost");
        CheckLostErr(surf.ResumeSurface(&win3, 800u, 600u), "resume_rejected_lost");
        surf.NotifyOutOfDate();
        surf.Recover();
        Check(surf.State() == SurfaceState::Lost, "lost_stays_lost_after_ood_and_recover");
    }
}

} // namespace

int main() {
    using namespace nova;

    HeapAllocator heap;
    AllocatorContext alloc = MakeAllocatorContext(heap);

    {
        RunCreateValidationTests(alloc);
        RunSurfaceLifecycleHardeningTests(alloc);

        // TD-021: Per-buffer / in-flight range sync regression & double-buffer comparison.
        nova::td021_test::RunTd021BufferSyncTests(alloc, Check);
    }

    const uint64_t leaks = heap.ActiveCount();
    Check(leaks == 0u, "foundation_zero_leaks");
    printf("NOVA_VULKAN_ANDROID_TESTS checks=%d failures=%d leaks=%llu "
           "scope=host_offline_contract_not_physical_android_device\n",
           g_checks, g_failures, static_cast<unsigned long long>(leaks));
    return (g_failures == 0 && leaks == 0u) ? 0 : 1;
}
