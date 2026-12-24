#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

#include "backends/null/null_device.hpp"
#include "commands/command_encoder.hpp"
#include "memory/allocator.hpp"
#include "sync/resource_state.hpp"
#include "td021_buffer_sync_tests.hpp"

// Include the exact production swapchain retirement and semaphore sync state machine
// from engine/rendering/rhi/backends/vulkan/vulkan_swapchain.inc (zero STL, zero Vulkan headers).
namespace nova::rhi {
#define NOVA_VULKAN_SWAPCHAIN_POLICY_ONLY 1
#include "../../engine/rendering/rhi/backends/vulkan/vulkan_swapchain.inc"
#undef NOVA_VULKAN_SWAPCHAIN_POLICY_ONLY
} // namespace nova::rhi

namespace {

using namespace nova;
using namespace nova::rhi;
using namespace nova::td021_test;

int g_checks = 0;
int g_failures = 0;

void Check(bool cond, const char* name) {
    ++g_checks;
    if (!cond) {
        ++g_failures;
        fprintf(stderr, "FAIL: %s\n", name);
    }
}

[[nodiscard]] uint64_t NowNs() noexcept {
    struct timespec ts {};
#if defined(_WIN32)
    if (timespec_get(&ts, TIME_UTC) == TIME_UTC) {
        return static_cast<uint64_t>(ts.tv_sec) * 1000000000ull + static_cast<uint64_t>(ts.tv_nsec);
    }
#elif defined(CLOCK_MONOTONIC)
    if (clock_gettime(CLOCK_MONOTONIC, &ts) == 0) {
        return static_cast<uint64_t>(ts.tv_sec) * 1000000000ull + static_cast<uint64_t>(ts.tv_nsec);
    }
#endif
    return 0u;
}

// Strict Vulkan WSI / semaphore / fence validation simulator driving the exact
// production SwapchainRetireState and PlanSubmitSync logic from vulkan_swapchain.inc.
struct MockSwapchainObj {
    bool alive = false;
    uint64_t id = 0;
    uint32_t imageCount = 0;
    bool passedAsOld = false;
    bool readySignaled[kSwapchainMaxImages]{};
    bool presentInFlight[kSwapchainMaxImages]{};
    bool presentFenceSignaled[kSwapchainMaxImages]{};
    uint64_t readySemIds[kSwapchainMaxImages]{};
    uint64_t fenceIds[kSwapchainMaxImages]{};
};

struct MockFrameSlot {
    uint64_t submitted = 0;
    bool fenceInFlight = false;
    bool fenceSignaled = false;
    bool acquireSemSignaled = false;
    bool acquireSemWaiting = false;
};

struct VkWsiHarness {
    static constexpr uint32_t kFrameSlots = 2u;
    static constexpr uint32_t kMaxTrackedChains = 64u;

    SwapchainRetireState retire{};
    MockFrameSlot frames[kFrameSlots]{};
    MockSwapchainObj chains[kMaxTrackedChains]{};
    uint32_t slot = 0;
    uint64_t nextChainId = 100u;
    uint64_t nextSyncId = 1u;
    uint64_t lastSubmitted = 0;
    uint64_t completedValue = 0;
    uint64_t presentValue = 0;
    uint32_t nextAcquireCursor = 0;
    uint32_t liveSwapchains = 0;
    uint32_t liveSemaphores = 0;
    uint32_t liveFences = 0;
    uint32_t vuidErrors = 0;
    uint32_t globalWaitIdles = 0;
    uint32_t totalPresents = 0;
    bool isAndroid = true;

    void BeginDevice(uint32_t generation, SwapchainSyncMode mode, bool androidPlatform = true) noexcept {
        *this = VkWsiHarness{};
        isAndroid = androidPlatform;
        retire.BeginDeviceGeneration(generation, mode);
        // Frame slots allocate acquire semaphores (and legacy submit fences in Classic mode).
        for (uint32_t i = 0; i < kFrameSlots; ++i) {
            ++liveSemaphores; // frame.acquired
            if (!ModeUsesTimeline(mode)) {
                ++liveFences; // frame.fence
            }
        }
        if (ModeUsesTimeline(mode)) {
            ++liveSemaphores; // timeline semaphore
        }
    }

    MockSwapchainObj* FindChain(uint64_t id) noexcept {
        if (id == 0u) {
            return nullptr;
        }
        for (uint32_t i = 0; i < kMaxTrackedChains; ++i) {
            if (chains[i].alive && chains[i].id == id) {
                return &chains[i];
            }
        }
        return nullptr;
    }

    bool DestroyChainById(uint64_t id, bool inTeardown) noexcept {
        MockSwapchainObj* obj = FindChain(id);
        if (!obj) {
            ++vuidErrors;
            return false;
        }
        // VUID check: cannot destroy a swapchain or its ready semaphores while a present
        // wait is still in flight unless we are in final device teardown after WaitIdle.
        if (!inTeardown && !retire.deviceLost) {
            for (uint32_t i = 0; i < obj->imageCount; ++i) {
                if (obj->presentInFlight[i]) {
                    ++vuidErrors;
                    return false;
                }
            }
        }
        liveSemaphores -= obj->imageCount;
        if (ModeUsesPresentFences(retire.mode)) {
            liveFences -= obj->imageCount;
        }
        --liveSwapchains;
        *obj = MockSwapchainObj{};
        return true;
    }

    // Complete GPU submissions up to targetValue (simulating timeline/fence progress).
    // Note: does NOT automatically complete WSI presentation engine waits unless
    // presentFences are signaled or re-acquire proof has completed!
    void AdvanceGpuQueueTo(uint64_t targetValue) noexcept {
        if (targetValue > lastSubmitted) {
            targetValue = lastSubmitted;
        }
        if (targetValue <= completedValue) {
            return;
        }
        completedValue = targetValue;
        for (uint32_t i = 0; i < kFrameSlots; ++i) {
            if (frames[i].submitted > 0u && frames[i].submitted <= completedValue) {
                frames[i].fenceInFlight = false;
                frames[i].fenceSignaled = true;
                frames[i].acquireSemWaiting = false;
                frames[i].submitted = 0;
            }
        }
    }

    // Simulate WSI presentation engine finishing a presented image on a chain
    // (signals present fence in Enhanced mode and releases ready semaphore wait).
    void CompleteWsiPresent(uint64_t chainId, uint32_t imageIndex) noexcept {
        MockSwapchainObj* obj = FindChain(chainId);
        if (!obj || imageIndex >= obj->imageCount) {
            return;
        }
        obj->presentInFlight[imageIndex] = false;
        obj->readySignaled[imageIndex] = false;
        if (ModeUsesPresentFences(retire.mode)) {
            obj->presentFenceSignaled[imageIndex] = true;
        }
    }

    // Complete ALL WSI presents on all retired chains (models WSI finishing old chain once
    // successor chain has displayed and returned an image to the application).
    void CompleteRetiredWsiPresents() noexcept {
        for (uint32_t r = 0; r < retire.retiredCount; ++r) {
            MockSwapchainObj* obj = FindChain(retire.retired[r].chainId);
            if (!obj) {
                continue;
            }
            for (uint32_t i = 0; i < obj->imageCount; ++i) {
                obj->presentInFlight[i] = false;
                obj->readySignaled[i] = false;
                if (ModeUsesPresentFences(retire.mode)) {
                    obj->presentFenceSignaled[i] = true;
                }
            }
        }
    }

    uint32_t PollAndReap(bool waitPresentFences) noexcept {
        if (ModeUsesPresentFences(retire.mode)) {
            for (uint32_t r = 0; r < retire.retiredCount; ++r) {
                MockSwapchainObj* obj = FindChain(retire.retired[r].chainId);
                if (!obj) {
                    continue;
                }
                for (uint32_t i = 0; i < obj->imageCount; ++i) {
                    if (!retire.retired[r].pending[i]) {
                        continue;
                    }
                    if (waitPresentFences) {
                        CompleteWsiPresent(obj->id, i);
                    }
                    if (obj->presentFenceSignaled[i]) {
                        obj->presentFenceSignaled[i] = false;
                        retire.OnRetiredPresentFenceSignaled(r, i);
                    }
                }
            }
        }
        uint64_t dropped[kSwapchainMaxRetired]{};
        const uint32_t count = retire.ReapCompletedRetired(completedValue, dropped, kSwapchainMaxRetired);
        for (uint32_t i = 0; i < count; ++i) {
            (void)DestroyChainById(dropped[i], false);
        }
        return count;
    }

    bool WaitPresents() noexcept {
        (void)PollAndReap(ModeUsesPresentFences(retire.mode));
        if (!ModeUsesPresentFences(retire.mode)) {
            return true;
        }
        MockSwapchainObj* activeObj = FindChain(retire.active.chainId);
        if (!activeObj) {
            return true;
        }
        for (uint32_t i = 0; i < retire.active.imageCount; ++i) {
            if (retire.active.pending[i]) {
                CompleteWsiPresent(activeObj->id, i);
                activeObj->presentFenceSignaled[i] = false;
                retire.OnActivePresentFenceSignaled(i);
            }
        }
        return true;
    }

    bool CreateOrRecreateSwapchain(uint32_t imageCount, bool failCreate = false) noexcept {
        (void)PollAndReap(false);
        if (!retire.CanBeginCreateChain() && ModeUsesPresentFences(retire.mode)) {
            (void)PollAndReap(true);
        }
        if (!retire.CanBeginCreateChain()) {
            return false;
        }
        // On reconfigure/create, wait GPU submissions and (in Enhanced) present fences.
        AdvanceGpuQueueTo(lastSubmitted);
        (void)WaitPresents();

        const uint64_t oldId = retire.PrepareOldSwapchainId();
        if (oldId != 0u) {
            MockSwapchainObj* oldObj = FindChain(oldId);
            if (!oldObj || oldObj->passedAsOld) {
                // VUID violation: passing already-retired oldSwapchain a second time!
                ++vuidErrors;
                return false;
            }
            oldObj->passedAsOld = true;
        }
        if (failCreate) {
            return false;
        }
        uint32_t freeIdx = kMaxTrackedChains;
        for (uint32_t i = 0; i < kMaxTrackedChains; ++i) {
            if (!chains[i].alive) {
                freeIdx = i;
                break;
            }
        }
        if (freeIdx == kMaxTrackedChains) {
            return false;
        }
        MockSwapchainObj& obj = chains[freeIdx];
        obj = MockSwapchainObj{};
        obj.alive = true;
        obj.id = ++nextChainId;
        obj.imageCount = imageCount;
        for (uint32_t i = 0; i < imageCount; ++i) {
            obj.readySemIds[i] = ++nextSyncId;
            ++liveSemaphores;
            if (ModeUsesPresentFences(retire.mode)) {
                obj.fenceIds[i] = ++nextSyncId;
                ++liveFences;
            }
        }
        ++liveSwapchains;

        bool dropOld = false;
        uint64_t droppedOldId = 0;
        if (!retire.CommitReplacement(obj.id, imageCount, dropOld, droppedOldId)) {
            (void)DestroyChainById(obj.id, true);
            return false;
        }
        if (dropOld && droppedOldId != 0u) {
            (void)DestroyChainById(droppedOldId, false);
        }
        nextAcquireCursor = 0;
        return true;
    }

    bool Acquire(uint32_t& outImageIndex, bool outOfDate = false, bool suboptimal = false,
                 bool surfaceLost = false) noexcept {
        if (retire.deviceLost || retire.surfaceLost || retire.obsolete || retire.paused || retire.acquired ||
            retire.active.chainId == 0u) {
            return false;
        }
        MockFrameSlot& f = frames[slot];
        if (f.submitted > completedValue) {
            AdvanceGpuQueueTo(f.submitted);
        }
        (void)PollAndReap(false);
        if (f.acquireSemSignaled || f.acquireSemWaiting) {
            // VUID violation: reusing an acquire semaphore that is still signaled/waiting!
            ++vuidErrors;
            return false;
        }
        if (outOfDate) {
            retire.obsolete = true;
            return false;
        }
        if (surfaceLost) {
            retire.surfaceLost = true;
            return false;
        }
        const uint32_t idx = nextAcquireCursor % retire.active.imageCount;
        ++nextAcquireCursor;

        // When WSI hands back an image that was previously presented, the presentation
        // engine has finished presenting that image (and any superseded old swapchains).
        MockSwapchainObj* activeObj = FindChain(retire.active.chainId);
        if (activeObj && activeObj->presentInFlight[idx]) {
            CompleteWsiPresent(activeObj->id, idx);
            if (retire.active.presentedOk[idx]) {
                CompleteRetiredWsiPresents();
            }
        }
        f.acquireSemSignaled = true;
        if (!retire.OnAcquireSuccess(idx, isAndroid, suboptimal)) {
            return false;
        }
        outImageIndex = idx;
        return true;
    }

    bool Submit(bool failSubmit = false, uint64_t* outToken = nullptr) noexcept {
        if (retire.deviceLost) {
            return false;
        }
        MockFrameSlot& f = frames[slot];
        if (f.submitted > completedValue) {
            AdvanceGpuQueueTo(f.submitted);
        }
        const uint64_t nextVal = lastSubmitted + 1u;
        const PresentSubmitSync plan = PlanSubmitSync(retire.mode, retire.acquired, presentValue, false, nextVal);
        if (failSubmit) {
            return false;
        }
        if (plan.waitAcquireBinary) {
            if (!f.acquireSemSignaled) {
                ++vuidErrors;
                return false;
            }
            f.acquireSemSignaled = false;
            f.acquireSemWaiting = true;
            retire.OnAcquireWaitSubmitted(nextVal);
        }
        lastSubmitted = nextVal;
        f.submitted = nextVal;
        if (!ModeUsesTimeline(retire.mode)) {
            f.fenceInFlight = true;
            f.fenceSignaled = false;
        }
        if (retire.acquired) {
            presentValue = nextVal;
        }
        slot = (slot + 1u) % kFrameSlots;
        if (outToken) {
            *outToken = nextVal;
        }
        return true;
    }

    bool Present(uint32_t imageIndex, PresentOutcome outcome = PresentOutcome::Success,
                 bool failFinishSubmit = false) noexcept {
        if (retire.deviceLost || !retire.acquired || imageIndex != retire.acquiredIndex || presentValue == 0u) {
            return false;
        }
        MockSwapchainObj* activeObj = FindChain(retire.active.chainId);
        if (!activeObj || imageIndex >= activeObj->imageCount) {
            return false;
        }
        // In Enhanced mode, wait and reset previous present fence before signaling ready[i].
        if (ModeUsesPresentFences(retire.mode) && retire.active.pending[imageIndex]) {
            CompleteWsiPresent(activeObj->id, imageIndex);
            activeObj->presentFenceSignaled[imageIndex] = false;
            retire.OnActivePresentFenceSignaled(imageIndex);
        }
        if (failFinishSubmit) {
            retire.OnPresentSubmitFailed();
            presentValue = 0;
            return false;
        }
        // Finishing submit signals ready[imageIndex].
        MockFrameSlot& f = frames[slot];
        if (f.submitted > completedValue) {
            AdvanceGpuQueueTo(f.submitted);
        }
        const uint64_t finishVal = lastSubmitted + 1u;
        const PresentSubmitSync plan = PlanSubmitSync(retire.mode, true, presentValue, true, finishVal);
        if (!plan.signalReadyBinary) {
            ++vuidErrors;
            return false;
        }
        if (ModeUsesTimeline(retire.mode) && (!plan.waitPriorTimeline || plan.waitTimelineValue != presentValue)) {
            // Must chain timeline wait on prior acquire-waiting submission!
            ++vuidErrors;
            return false;
        }
        if (activeObj->readySignaled[imageIndex] || activeObj->presentInFlight[imageIndex]) {
            // VUID violation: signaling ready[i] while prior present wait is still active!
            ++vuidErrors;
            return false;
        }
        activeObj->readySignaled[imageIndex] = true;
        lastSubmitted = finishVal;
        f.submitted = finishVal;
        if (!ModeUsesTimeline(retire.mode)) {
            f.fenceInFlight = true;
            f.fenceSignaled = false;
        }
        slot = (slot + 1u) % kFrameSlots;
        presentValue = 0;

        retire.OnPresentResult(imageIndex, outcome, isAndroid);
        if (outcome == PresentOutcome::Success || outcome == PresentOutcome::Suboptimal) {
            activeObj->presentInFlight[imageIndex] = true;
            ++totalPresents;
            return true;
        }
        if (outcome == PresentOutcome::OutOfDate || outcome == PresentOutcome::SurfaceLost) {
            activeObj->presentInFlight[imageIndex] = true;
            return false;
        }
        if (outcome == PresentOutcome::AllocationFailed) {
            // Wait was NOT enqueued; ready semaphore remains signaled until chain is dropped.
            activeObj->presentInFlight[imageIndex] = false;
            return false;
        }
        return false;
    }

    void DestroySwapchain() noexcept {
        AdvanceGpuQueueTo(lastSubmitted);
        (void)WaitPresents();
        bool dropActive = false;
        uint64_t droppedId = 0;
        retire.OnDestroySwapchain(dropActive, droppedId);
        if (dropActive && droppedId != 0u) {
            (void)DestroyChainById(droppedId, false);
        }
    }

    void TeardownDevice() noexcept {
        if (!retire.deviceLost) {
            (void)WaitPresents();
            AdvanceGpuQueueTo(lastSubmitted);
            ++globalWaitIdles;
        }
        uint64_t dropped[kSwapchainMaxRetired + 1u]{};
        const uint32_t count = retire.OnTeardownDrain(dropped, kSwapchainMaxRetired + 1u);
        for (uint32_t i = 0; i < count; ++i) {
            (void)DestroyChainById(dropped[i], true);
        }
        for (uint32_t i = 0; i < kFrameSlots; ++i) {
            --liveSemaphores;
            if (!ModeUsesTimeline(retire.mode)) {
                --liveFences;
            }
        }
        if (ModeUsesTimeline(retire.mode)) {
            --liveSemaphores;
        }
    }
};

// Pure helper replicating vulkan_device.cpp's contiguous prefix Poll() logic for legacy fences.
[[nodiscard]] uint64_t ComputeContiguousLegacyCompleted(uint64_t currentCompleted, const uint64_t* submitted,
                                                        const bool* signaled, uint32_t count) noexcept {
    uint64_t earliestPending = UINT64_MAX;
    uint64_t highestSignaled = currentCompleted;
    for (uint32_t i = 0; i < count; ++i) {
        if (submitted[i] > currentCompleted) {
            if (signaled[i]) {
                if (submitted[i] > highestSignaled) {
                    highestSignaled = submitted[i];
                }
            } else {
                if (submitted[i] < earliestPending) {
                    earliestPending = submitted[i];
                }
            }
        }
    }
    uint64_t completed = currentCompleted;
    for (uint32_t i = 0; i < count; ++i) {
        if (submitted[i] > completed && submitted[i] < earliestPending && submitted[i] <= highestSignaled) {
            completed = submitted[i];
        }
    }
    return completed;
}

void RunDimension1_Normal(AllocatorContext alloc) {
    // 1A. Classic (Vulkan 1.1) and Modern (RFC-0017 timeline + classic present) normal flow.
    const SwapchainSyncMode classicModes[2] = {SwapchainSyncMode::Classic, SwapchainSyncMode::Modern};
    for (uint32_t m = 0; m < 2u; ++m) {
        VkWsiHarness h{};
        h.BeginDevice(1u, classicModes[m], true);
        Check(h.CreateOrRecreateSwapchain(3u), "d1_normal_create_s0");
        // Present 6 frames (2 full wraps of 3 images) with multi-submit frames (upload + game + present).
        for (uint32_t f = 0; f < 6u; ++f) {
            uint32_t img = 0;
            Check(h.Acquire(img), "d1_normal_acquire_s0");
            Check(h.Submit(), "d1_normal_submit_upload");
            Check(h.Submit(), "d1_normal_submit_game");
            Check(h.Present(img), "d1_normal_present_s0");
        }
        // Recreate swapchain S0 -> S1: S0 has pending presents so it MUST be retained.
        Check(h.CreateOrRecreateSwapchain(3u), "d1_normal_recreate_s1");
        Check(h.retire.retiredCount == 1u && h.liveSwapchains == 2u, "d1_normal_old_chain_retained");

        // First 3 frames on S1 (images 0, 1, 2 never presented before on S1):
        // even completing timeline/fence submissions MUST NOT retire S0!
        for (uint32_t f = 0; f < 3u; ++f) {
            uint32_t img = 0;
            uint64_t tok = 0;
            Check(h.Acquire(img), "d1_normal_acquire_s1_first_pass");
            Check(h.Submit(false, &tok), "d1_normal_submit_s1_first_pass");
            h.AdvanceGpuQueueTo(tok);
            Check(h.PollAndReap(false) == 0u && h.retire.retiredCount == 1u,
                  "d1_normal_no_premature_retire_on_submit_completion");
            Check(h.Present(img), "d1_normal_present_s1_first_pass");
        }
        // Frame 4 on S1 re-acquires image 0 -> submit waits on acquire -> completion drops S0!
        uint32_t img = 0;
        uint64_t proofTok = 0;
        Check(h.Acquire(img) && img == 0u, "d1_normal_reacquire_img0");
        Check(h.Submit(false, &proofTok), "d1_normal_submit_reacquired_img0");
        Check(h.retire.retireAfter == proofTok, "d1_normal_retire_after_armed");
        h.AdvanceGpuQueueTo(proofTok);
        Check(h.PollAndReap(false) == 1u && h.retire.retiredCount == 0u && h.liveSwapchains == 1u,
              "d1_normal_old_chain_reaped_after_proof");
        Check(h.Present(img), "d1_normal_present_after_reap");

        h.TeardownDevice();
        Check(h.vuidErrors == 0u && h.liveSwapchains == 0u && h.liveSemaphores == 0u && h.liveFences == 0u,
              "d1_normal_clean_teardown_zero_leaks");
    }

    // 1B. Enhanced (Vulkan 1.3 timeline + present fences) normal flow.
    {
        VkWsiHarness h{};
        h.BeginDevice(1u, SwapchainSyncMode::Enhanced, true);
        Check(h.CreateOrRecreateSwapchain(3u), "d1_enh_create");
        for (uint32_t f = 0; f < 9u; ++f) {
            uint32_t img = 0;
            Check(h.Acquire(img), "d1_enh_acquire");
            Check(h.Submit(), "d1_enh_submit");
            Check(h.Present(img), "d1_enh_present");
        }
        Check(h.CreateOrRecreateSwapchain(3u), "d1_enh_recreate");
        Check(h.retire.retiredCount == 0u && h.liveSwapchains == 1u, "d1_enh_present_fence_immediate_drop");
        h.TeardownDevice();
        Check(h.vuidErrors == 0u && h.liveSwapchains == 0u && h.liveSemaphores == 0u && h.liveFences == 0u,
              "d1_enh_zero_leaks");
    }

    // 1C. TD-021 per-resource fence tracking (zero global WaitIdle on unrelated buffers).
    RunTd021BufferSyncTests(alloc, Check);
}

void RunDimension2_Boundary() {
    // 2A. 20 consecutive back-to-back 0-frame recreations in Classic, Modern, and Enhanced.
    const SwapchainSyncMode allModes[3] = {SwapchainSyncMode::Classic, SwapchainSyncMode::Modern,
                                           SwapchainSyncMode::Enhanced};
    for (uint32_t m = 0; m < 3u; ++m) {
        VkWsiHarness h{};
        h.BeginDevice(1u, allModes[m], true);
        Check(h.CreateOrRecreateSwapchain(3u), "d2_b2b_init");
        uint32_t img = 0;
        Check(h.Acquire(img) && h.Submit() && h.Present(img), "d2_b2b_initial_present");
        for (uint32_t k = 0; k < 20u; ++k) {
            Check(h.CreateOrRecreateSwapchain(3u), "d2_b2b_zero_frame_recreate");
        }
        const uint32_t expectedRetired = ModeUsesPresentFences(allModes[m]) ? 0u : 1u;
        Check(h.retire.retiredCount == expectedRetired, "d2_b2b_retired_bounded");
        h.TeardownDevice();
        Check(h.vuidErrors == 0u && h.liveSwapchains == 0u && h.liveSemaphores == 0u && h.liveFences == 0u,
              "d2_b2b_zero_leaks");
    }

    // 2B. Consecutive 1-frame-then-recreate storm hitting kSwapchainMaxRetired (8) in Modern,
    //     rejecting 9th cleanly, then draining all 8 after re-acquire proof!
    {
        VkWsiHarness h{};
        h.BeginDevice(1u, SwapchainSyncMode::Modern, true);
        Check(h.CreateOrRecreateSwapchain(3u), "d2_storm_s0");
        for (uint32_t k = 0; k < kSwapchainMaxRetired; ++k) {
            uint32_t img = 0;
            Check(h.Acquire(img) && h.Submit() && h.Present(img), "d2_storm_present_1");
            Check(h.CreateOrRecreateSwapchain(3u), "d2_storm_recreate_ok");
        }
        Check(h.retire.retiredCount == kSwapchainMaxRetired, "d2_storm_at_cap_8");
        uint32_t img = 0;
        Check(h.Acquire(img) && h.Submit() && h.Present(img), "d2_storm_present_on_s8");
        // 9th recreate MUST fail with capacity limit without corrupting state or leaking.
        Check(!h.CreateOrRecreateSwapchain(3u), "d2_storm_reject_over_cap");
        Check(h.retire.retiredCount == kSwapchainMaxRetired && h.vuidErrors == 0u, "d2_storm_state_preserved");
        // Present remaining 2 images + re-acquire image 0 on S8 -> drains ALL 8 retired chains!
        for (uint32_t f = 0; f < 2u; ++f) {
            Check(h.Acquire(img) && h.Submit() && h.Present(img), "d2_storm_finish_pass");
        }
        uint64_t proofTok = 0;
        Check(h.Acquire(img) && img == 0u && h.Submit(false, &proofTok), "d2_storm_reacquire_proof");
        h.AdvanceGpuQueueTo(proofTok);
        Check(h.PollAndReap(false) == kSwapchainMaxRetired && h.retire.retiredCount == 0u && h.liveSwapchains == 1u,
              "d2_storm_drained_all_8");
        Check(h.Present(img), "d2_storm_present_clean");
        h.TeardownDevice();
        Check(h.vuidErrors == 0u && h.liveSwapchains == 0u && h.liveSemaphores == 0u && h.liveFences == 0u,
              "d2_storm_zero_leaks");
    }

    // 2C. Enhanced mode 16x 1-frame-then-recreate storm never hits cap (fences drain immediately).
    {
        VkWsiHarness h{};
        h.BeginDevice(1u, SwapchainSyncMode::Enhanced, true);
        Check(h.CreateOrRecreateSwapchain(3u), "d2_enh_storm_s0");
        for (uint32_t k = 0; k < 16u; ++k) {
            uint32_t img = 0;
            Check(h.Acquire(img) && h.Submit() && h.Present(img), "d2_enh_storm_present");
            Check(h.CreateOrRecreateSwapchain(3u), "d2_enh_storm_recreate");
        }
        Check(h.retire.retiredCount == 0u && h.liveSwapchains == 1u, "d2_enh_storm_zero_retired");
        h.TeardownDevice();
        Check(h.vuidErrors == 0u && h.liveSwapchains == 0u && h.liveSemaphores == 0u && h.liveFences == 0u,
              "d2_enh_storm_zero_leaks");
    }

    // 2D. 0-frame shutdown without next acquire across ALL 3 modes!
    for (uint32_t m = 0; m < 3u; ++m) {
        VkWsiHarness h{};
        h.BeginDevice(1u, allModes[m], true);
        Check(h.CreateOrRecreateSwapchain(3u), "d2_shutdown_create");
        uint32_t img = 0;
        Check(h.Acquire(img) && h.Submit() && h.Present(img), "d2_shutdown_present_1");
        // DestroySwapchain without ever acquiring again:
        h.DestroySwapchain();
        if (ModeUsesPresentFences(allModes[m])) {
            Check(h.liveSwapchains == 0u, "d2_shutdown_enh_dropped_on_destroy");
        } else {
            // Classic & Modern MUST retain pending swapchain until teardown (not premature drop!).
            Check(h.liveSwapchains == 1u, "d2_shutdown_classic_modern_retained_until_teardown");
        }
        h.TeardownDevice();
        Check(h.vuidErrors == 0u && h.liveSwapchains == 0u && h.liveSemaphores == 0u && h.liveFences == 0u,
              "d2_shutdown_zero_leaks");
    }

    // 2E. Max in-flight frames (kFrames=2) & out-of-order legacy fence contiguous prefix check
    //     + max swapchain images (kSwapchainMaxImages = 8).
    {
        const uint64_t submitted[2] = {2u, 3u};
        const bool outOfOrder[2] = {false, true};
        Check(ComputeContiguousLegacyCompleted(1u, submitted, outOfOrder, 2u) == 1u,
              "d2_legacy_ooo_fence_does_not_skip_pending");
        const bool inOrder[2] = {true, false};
        Check(ComputeContiguousLegacyCompleted(1u, submitted, inOrder, 2u) == 2u,
              "d2_legacy_inorder_prefix_advances_to_2");
        const bool bothDone[2] = {true, true};
        Check(ComputeContiguousLegacyCompleted(1u, submitted, bothDone, 2u) == 3u,
              "d2_legacy_both_done_advances_to_3");
        // Empty and already-completed slots never regress or advance past pending.
        Check(ComputeContiguousLegacyCompleted(5u, nullptr, nullptr, 0u) == 5u, "d2_legacy_empty_noop");
        const uint64_t sub3[3] = {5u, 7u, 6u};
        const bool sig3a[3] = {true, true, false};
        Check(ComputeContiguousLegacyCompleted(5u, sub3, sig3a, 3u) == 5u, "d2_legacy_3slot_ooo_blocks_at_6");
        const bool sig3b[3] = {true, true, true};
        Check(ComputeContiguousLegacyCompleted(5u, sub3, sig3b, 3u) == 7u, "d2_legacy_3slot_all_done_7");

        VkWsiHarness h{};
        h.BeginDevice(1u, SwapchainSyncMode::Modern, true);
        Check(h.CreateOrRecreateSwapchain(kSwapchainMaxImages), "d2_max_8_images_create");
        for (uint32_t f = 0; f < kSwapchainMaxImages * 2u; ++f) {
            uint32_t img = 0;
            Check(h.Acquire(img) && h.Submit() && h.Present(img), "d2_max_8_images_cycle");
        }
        h.TeardownDevice();
        Check(h.vuidErrors == 0u && h.liveSwapchains == 0u && h.liveSemaphores == 0u && h.liveFences == 0u,
              "d2_max_8_images_zero_leaks");
    }

    // 2F. Exhaustive PlanSubmitSync matrix across Classic, Modern, and Enhanced modes.
    {
        for (uint32_t m = 0; m < 3u; ++m) {
            const SwapchainSyncMode mode = allModes[m];
            const bool usesTl = ModeUsesTimeline(mode);

            // Background/compute submit (not acquired).
            const PresentSubmitSync bg = PlanSubmitSync(mode, false, 0u, false, 10u);
            Check(!bg.waitAcquireBinary && !bg.waitPriorTimeline && !bg.signalReadyBinary &&
                      bg.signalTimeline == usesTl && bg.signalTimelineValue == (usesTl ? 10u : 0u),
                  "d2_plan_bg_submit");

            // First submit after acquire (not finishing).
            const PresentSubmitSync first = PlanSubmitSync(mode, true, 0u, false, 11u);
            Check(first.waitAcquireBinary && !first.waitPriorTimeline && !first.signalReadyBinary &&
                      first.signalTimeline == usesTl && first.signalTimelineValue == (usesTl ? 11u : 0u),
                  "d2_plan_first_after_acquire");

            // Single-submit frame (acquire + finish combined).
            const PresentSubmitSync single = PlanSubmitSync(mode, true, 0u, true, 12u);
            Check(single.waitAcquireBinary && !single.waitPriorTimeline && single.signalReadyBinary &&
                      single.signalTimeline == usesTl && single.signalTimelineValue == (usesTl ? 12u : 0u),
                  "d2_plan_single_submit_frame");

            // Intermediate submit after acquire-wait already submitted.
            const PresentSubmitSync mid = PlanSubmitSync(mode, true, 11u, false, 13u);
            Check(!mid.waitAcquireBinary && !mid.waitPriorTimeline && !mid.signalReadyBinary &&
                      mid.signalTimeline == usesTl && mid.signalTimelineValue == (usesTl ? 13u : 0u),
                  "d2_plan_intermediate_submit");

            // Finishing submit after prior acquire-wait submit -> chains timeline wait in Modern/Enhanced.
            const PresentSubmitSync fin = PlanSubmitSync(mode, true, 11u, true, 14u);
            Check(!fin.waitAcquireBinary && fin.signalReadyBinary && fin.waitPriorTimeline == usesTl &&
                      fin.waitTimelineValue == (usesTl ? 11u : 0u) && fin.signalTimeline == usesTl &&
                      fin.signalTimelineValue == (usesTl ? 14u : 0u),
                  "d2_plan_finishing_submit_chains_timeline");

            // Guard against non-monotonic submitValue <= priorPresentValue: never emits backwards wait.
            const PresentSubmitSync nonMono = PlanSubmitSync(mode, true, 14u, true, 14u);
            Check(!nonMono.waitPriorTimeline && nonMono.waitTimelineValue == 0u && nonMono.signalReadyBinary,
                  "d2_plan_non_monotonic_no_backward_wait");
        }
    }

    // 2G. CommitReplacement validation, out-of-order Enhanced retired fence reaping,
    //     maxDrops cap / nullptr outDroppedIds, and out-of-bounds index no-ops.
    {
        SwapchainRetireState s{};
        s.BeginDeviceGeneration(3u, SwapchainSyncMode::Enhanced);
        bool dropOld = false;
        uint64_t droppedId = 0u;

        // Invalid CommitReplacement inputs rejected without mutating state.
        Check(!s.CommitReplacement(0u, 3u, dropOld, droppedId) && s.swapchainGeneration == 0u,
              "d2_commit_zero_id_rejected");
        Check(!s.CommitReplacement(10u, 0u, dropOld, droppedId) && s.swapchainGeneration == 0u,
              "d2_commit_zero_images_rejected");
        Check(!s.CommitReplacement(10u, kSwapchainMaxImages + 1u, dropOld, droppedId) && s.swapchainGeneration == 0u,
              "d2_commit_too_many_images_rejected");

        // Build 3 retired chains (S10, S20, S30) with pending presents + active S40.
        Check(s.CommitReplacement(10u, 3u, dropOld, droppedId) && !dropOld, "d2_ooo_s10");
        Check(s.OnAcquireSuccess(0u, true, false), "d2_ooo_acq_s10");
        s.OnPresentResult(0u, PresentOutcome::Success, true);

        Check(s.PrepareOldSwapchainId() == 10u && s.CommitReplacement(20u, 3u, dropOld, droppedId) && !dropOld,
              "d2_ooo_s20");
        Check(s.OnAcquireSuccess(1u, true, false), "d2_ooo_acq_s20");
        s.OnPresentResult(1u, PresentOutcome::Success, true);

        Check(s.PrepareOldSwapchainId() == 20u && s.CommitReplacement(30u, 3u, dropOld, droppedId) && !dropOld,
              "d2_ooo_s30");
        Check(s.OnAcquireSuccess(2u, true, false), "d2_ooo_acq_s30");
        s.OnPresentResult(2u, PresentOutcome::Success, true);

        Check(s.PrepareOldSwapchainId() == 30u && s.CommitReplacement(40u, 3u, dropOld, droppedId) && !dropOld,
              "d2_ooo_s40");
        Check(s.retiredCount == 3u, "d2_ooo_three_retired");

        // Out-of-bounds fence/remove calls are safe no-ops.
        s.OnActivePresentFenceSignaled(kSwapchainMaxImages);
        s.OnRetiredPresentFenceSignaled(99u, 0u);
        s.OnRetiredPresentFenceSignaled(0u, kSwapchainMaxImages);
        s.RemoveRetiredAt(99u);
        Check(s.retiredCount == 3u, "d2_ooo_oob_ops_safe");

        // Signal middle retired chain (index 1, id=20) first -> reaps ONLY id=20 and compacts [10, 30].
        s.OnRetiredPresentFenceSignaled(1u, 1u);
        uint64_t drops[4]{};
        Check(s.ReapCompletedRetired(0u, drops, 4u) == 1u && drops[0] == 20u && s.retiredCount == 2u &&
                  s.retired[0].chainId == 10u && s.retired[1].chainId == 30u,
              "d2_ooo_reap_middle_compacts");

        // Signal remaining two (10 and 30) and reap with maxDrops=1 cap -> both reaped, only 1 written.
        s.OnRetiredPresentFenceSignaled(0u, 0u);
        s.OnRetiredPresentFenceSignaled(1u, 2u);
        uint64_t capped[2] = {0xDEADu, 0xBEEFu};
        Check(s.ReapCompletedRetired(0u, capped, 1u) == 2u && capped[0] == 10u && capped[1] == 0xBEEFu &&
                  s.retiredCount == 0u,
              "d2_ooo_reap_respects_max_drops");

        // OnTeardownDrain with nullptr outDroppedIds still returns count and drains cleanly.
        Check(s.OnTeardownDrain(nullptr, 0u) == 1u && s.active.chainId == 0u, "d2_ooo_teardown_nullptr_ok");
    }

    // 2H. At retired capacity (8), an active chain WITHOUT pending presents can still be replaced immediately.
    {
        SwapchainRetireState s{};
        s.BeginDeviceGeneration(1u, SwapchainSyncMode::Modern);
        bool dropOld = false;
        uint64_t droppedId = 0u;
        Check(s.CommitReplacement(100u, 3u, dropOld, droppedId), "d2_cap_idle_init");
        for (uint32_t k = 0; k < kSwapchainMaxRetired; ++k) {
            Check(s.OnAcquireSuccess(0u, true, false), "d2_cap_idle_acq");
            s.OnPresentResult(0u, PresentOutcome::Success, true);
            (void)s.PrepareOldSwapchainId();
            Check(s.CommitReplacement(101u + k, 3u, dropOld, droppedId) && !dropOld, "d2_cap_idle_fill");
        }
        Check(s.retiredCount == kSwapchainMaxRetired && !s.active.HasPendingPresent(), "d2_cap_idle_full_active_clean");
        Check(s.CanBeginCreateChain(), "d2_cap_idle_allows_create_when_active_idle");
        (void)s.PrepareOldSwapchainId();
        Check(s.CommitReplacement(200u, 3u, dropOld, droppedId) && dropOld && droppedId == 108u &&
                  s.retiredCount == kSwapchainMaxRetired,
              "d2_cap_idle_drops_old_immediately");
        // Verify retireAfter boundary: completedValue == retireAfter - 1 must NOT reap; == retireAfter reaps all 8.
        Check(s.OnAcquireSuccess(0u, true, false), "d2_cap_idle_first_acq");
        s.OnAcquireWaitSubmitted(50u);
        s.OnPresentResult(0u, PresentOutcome::Success, true);
        Check(s.OnAcquireSuccess(0u, true, false), "d2_cap_idle_reacq");
        s.OnAcquireWaitSubmitted(55u);
        Check(s.retireAfter == 55u && s.ReapCompletedRetired(54u, nullptr, 0u) == 0u &&
                  s.retiredCount == kSwapchainMaxRetired,
              "d2_cap_idle_no_reap_before_retire_after");
        Check(s.ReapCompletedRetired(55u, nullptr, 0u) == kSwapchainMaxRetired && s.retiredCount == 0u &&
                  s.retireAfter == 0u,
              "d2_cap_idle_reaps_exact_at_retire_after");
    }

    // 2I. Interleaved background (non-present) submits between frames never corrupt presentValue
    //     or prematurely retire ancestors across Classic, Modern, and Enhanced.
    for (uint32_t m = 0; m < 3u; ++m) {
        VkWsiHarness h{};
        h.BeginDevice(1u, allModes[m], true);
        Check(h.CreateOrRecreateSwapchain(3u), "d2_bg_init");
        uint32_t img = 0;
        Check(h.Submit(), "d2_bg_pre_acquire_compute");
        Check(h.Acquire(img) && h.Submit() && h.Present(img), "d2_bg_frame0");
        Check(h.Submit(), "d2_bg_post_present_compute");
        Check(h.CreateOrRecreateSwapchain(3u), "d2_bg_recreate");
        // 4 background submits on new chain must NOT retire S0 in Classic/Modern.
        for (uint32_t b = 0; b < 4u; ++b) {
            uint64_t tok = 0;
            Check(h.Submit(false, &tok), "d2_bg_between_frames_compute");
            h.AdvanceGpuQueueTo(tok);
            (void)h.PollAndReap(false);
        }
        if (!ModeUsesPresentFences(allModes[m])) {
            Check(h.retire.retiredCount == 1u, "d2_bg_compute_never_prematurely_retires");
        }
        h.TeardownDevice();
        Check(h.vuidErrors == 0u && h.liveSwapchains == 0u && h.liveSemaphores == 0u && h.liveFences == 0u,
              "d2_bg_zero_leaks");
    }
}

void RunDimension3_Failure() {
    // 3A. OUT_OF_DATE on acquire & on present (Modern mode).
    {
        VkWsiHarness h{};
        h.BeginDevice(1u, SwapchainSyncMode::Modern, true);
        Check(h.CreateOrRecreateSwapchain(3u), "d3_ood_create");
        uint32_t img = 0;
        Check(!h.Acquire(img, true, false, false), "d3_ood_acquire_rejected");
        Check(h.retire.obsolete && !h.retire.acquired && h.vuidErrors == 0u, "d3_ood_acquire_clean");

        // Recover via recreate, then inject OUT_OF_DATE on Present.
        Check(h.CreateOrRecreateSwapchain(3u), "d3_ood_recreate_1");
        Check(h.Acquire(img) && h.Submit(), "d3_ood_acquire_submit");
        Check(!h.Present(img, PresentOutcome::OutOfDate), "d3_ood_present_rejected");
        Check(h.retire.obsolete && h.retire.active.pending[img] && !h.retire.active.presentedOk[img],
              "d3_ood_present_marks_pending_not_presentedOk");
        // Subsequent acquire is blocked until recreate.
        Check(!h.Acquire(img), "d3_ood_blocks_acquire_until_recreate");
        h.TeardownDevice();
        Check(h.vuidErrors == 0u && h.liveSwapchains == 0u && h.liveSemaphores == 0u, "d3_ood_zero_leaks");
    }

    // 3B. SUBOPTIMAL on Android vs non-Android.
    {
        VkWsiHarness hAnd{};
        hAnd.BeginDevice(1u, SwapchainSyncMode::Modern, true);
        Check(hAnd.CreateOrRecreateSwapchain(3u), "d3_subopt_and_create");
        uint32_t img = 0;
        Check(hAnd.Acquire(img, false, true, false) && !hAnd.retire.obsolete, "d3_subopt_android_stays_active_acq");
        Check(hAnd.Submit() && hAnd.Present(img, PresentOutcome::Suboptimal) && !hAnd.retire.obsolete,
              "d3_subopt_android_stays_active_pres");
        hAnd.TeardownDevice();

        VkWsiHarness hDesk{};
        hDesk.BeginDevice(1u, SwapchainSyncMode::Modern, false);
        Check(hDesk.CreateOrRecreateSwapchain(3u), "d3_subopt_desk_create");
        Check(hDesk.Acquire(img, false, true, false) && hDesk.retire.obsolete, "d3_subopt_desktop_marks_obsolete");
        Check(hDesk.Submit() && hDesk.Present(img, PresentOutcome::Suboptimal), "d3_subopt_desktop_present_consumes");
        Check(!hDesk.Acquire(img), "d3_subopt_desktop_blocks_next_acquire");
        hDesk.TeardownDevice();
    }

    // 3C. AllocationFailed on Present does NOT arm unsignaled present fence; PresentSubmitFailed invalidates chain;
    //     SurfaceLost blocks recreate; DeviceLost zeroes generation & invalidates callbacks.
    {
        VkWsiHarness h{};
        h.BeginDevice(7u, SwapchainSyncMode::Enhanced, true);
        Check(h.CreateOrRecreateSwapchain(3u), "d3_alloc_create");
        uint32_t img = 0;
        Check(h.Acquire(img) && h.Submit(), "d3_alloc_acq_sub");
        Check(!h.Present(img, PresentOutcome::AllocationFailed), "d3_alloc_present_fail");
        Check(h.retire.obsolete && !h.retire.active.pending[img], "d3_alloc_no_pending_fence_hang");
        // Recreate drops obsolete chain cleanly without hanging on unsignaled fence.
        Check(h.CreateOrRecreateSwapchain(3u), "d3_alloc_recreate_ok");

        // Present finish submit failure invalidates chain cleanly.
        Check(h.Acquire(img) && h.Submit(), "d3_finish_fail_acq_sub");
        Check(!h.Present(img, PresentOutcome::Success, true), "d3_finish_fail_rejected");
        Check(h.retire.obsolete && !h.retire.acquired, "d3_finish_fail_obsolete");
        Check(h.CreateOrRecreateSwapchain(3u), "d3_finish_fail_recreate_ok");

        // SurfaceLost blocks recreate.
        Check(h.Acquire(img) && h.Submit(), "d3_surflost_acq_sub");
        Check(!h.Present(img, PresentOutcome::SurfaceLost), "d3_surflost_present");
        Check(h.retire.surfaceLost && !h.retire.CanBeginCreateChain(), "d3_surflost_blocks_create");
        h.TeardownDevice();
        Check(h.vuidErrors == 0u && h.liveSwapchains == 0u && h.liveSemaphores == 0u && h.liveFences == 0u,
              "d3_alloc_surflost_zero_leaks");
    }

    // 3D. DeviceLost invalidates device generation & callbacks immediately, and drains multiple
    //     retired + active chains cleanly on teardown with zero leaks.
    {
        VkWsiHarness h{};
        h.BeginDevice(42u, SwapchainSyncMode::Modern, true);
        Check(h.CreateOrRecreateSwapchain(3u), "d3_devlost_create");
        // Create 2 retired chains so DeviceLost must drain active + 2 retired (3 total).
        for (uint32_t r = 0; r < 2u; ++r) {
            uint32_t img = 0;
            Check(h.Acquire(img) && h.Submit() && h.Present(img), "d3_devlost_seed_present");
            Check(h.CreateOrRecreateSwapchain(3u), "d3_devlost_seed_recreate");
        }
        Check(h.retire.retiredCount == 2u && h.liveSwapchains == 3u, "d3_devlost_has_retired_chains");
        const uint32_t scGen = h.retire.swapchainGeneration;
        Check(h.retire.IsCallbackValid(42u, 0u), "d3_devlost_device_cb_valid_before");
        Check(h.retire.IsCallbackValid(42u, scGen), "d3_devlost_cb_valid_before");
        Check(!h.retire.IsCallbackValid(42u, scGen - 1u), "d3_devlost_stale_sc_cb_rejected_before");
        Check(!h.retire.IsCallbackValid(0u, 0u), "d3_devlost_zero_gen_cb_rejected");
        uint32_t img = 0;
        Check(h.Acquire(img) && h.Submit(), "d3_devlost_acq_sub");
        Check(!h.Present(img, PresentOutcome::DeviceLost), "d3_devlost_present");
        Check(h.retire.deviceLost && h.retire.deviceGeneration == 0u, "d3_devlost_marked");
        Check(!h.retire.IsCallbackValid(42u, 0u) && !h.retire.IsCallbackValid(42u, scGen), "d3_devlost_cb_rejected");
        Check(!h.Acquire(img) && !h.CreateOrRecreateSwapchain(3u), "d3_devlost_ops_rejected");
        h.TeardownDevice();
        Check(h.vuidErrors == 0u && h.liveSwapchains == 0u && h.liveSemaphores == 0u && h.liveFences == 0u,
              "d3_devlost_zero_leaks");
    }

    // 3E. Pause (0x0 minimize) blocks Acquire until recreate, and direct SwapchainRetireState
    //     OOB/duplicate acquire/present guards stay safe.
    {
        VkWsiHarness h{};
        h.BeginDevice(9u, SwapchainSyncMode::Modern, true);
        Check(h.CreateOrRecreateSwapchain(3u), "d3_pause_create");
        h.retire.paused = true;
        uint32_t img = 0;
        Check(!h.Acquire(img), "d3_pause_blocks_acquire");
        Check(h.CreateOrRecreateSwapchain(3u) && !h.retire.paused, "d3_pause_cleared_on_recreate");
        Check(h.Acquire(img), "d3_pause_acquire_after_recreate");
        // Duplicate acquire and OOB imageIndex rejected safely.
        Check(!h.retire.OnAcquireSuccess(0u, true, false), "d3_dup_acquire_rejected");
        Check(!h.retire.OnAcquireSuccess(3u, true, false), "d3_oob_acquire_rejected");
        // OOB OnPresentResult marks obsolete and clears acquired without OOB write.
        h.retire.OnPresentResult(kSwapchainMaxImages, PresentOutcome::Success, true);
        Check(h.retire.obsolete && !h.retire.acquired, "d3_oob_present_marks_obsolete");
        h.TeardownDevice();
        Check(h.vuidErrors == 0u && h.liveSwapchains == 0u && h.liveSemaphores == 0u && h.liveFences == 0u,
              "d3_pause_zero_leaks");
    }

    // 3F. Overlapping hazard write detection & serialization (direct + 64B non-coherent atom neighbor).
    {
        BufferSyncTracker tracker{};
        u64 ovA = 0u;
        u64 ovB = 0u;
        bool owA = false;
        bool owB = false;
        tracker.RecordRange(1001u, 0u, 32u, 10u, false, ovA, owA, 0u);
        tracker.RecordRange(1001u, 256u, 64u, 11u, true, ovA, owA, 0u);
        // Sub-atom neighbor [32, 64) collides with [0, 32) on 64B atom -> waits on 10 only (not 11).
        Check(tracker.QueryWrite(1001u, 32u, 32u, 1024u, 64u, ovA, owA, 0u).requiredSubmit == 10u,
              "d3_hazard_atom_neighbor_serialized_on_10");
        // Direct overlap with GPU write [256, 320) -> waits on 11.
        Check(tracker.QueryWrite(1001u, 280u, 16u, 1024u, 64u, ovA, owA, 0u).requiredSubmit == 11u,
              "d3_hazard_direct_overlap_serialized_on_11");
        // Unrelated buffer B -> zero wait!
        Check(tracker.QueryWrite(2002u, 0u, 256u, 1024u, 64u, ovB, owB, 0u).requiredSubmit == 0u,
              "d3_hazard_unrelated_buffer_zero_wait");
    }
}

void RunDimension4_Recovery(AllocatorContext alloc) {
    // 4A. Swapchain recreate recovery with transient first vkCreateSwapchainKHR failure
    //     (verifies oldSwapchain is NEVER passed twice, stale swapchain callback discarded,
    //     and first post-recovery present succeeds cleanly).
    {
        VkWsiHarness h{};
        h.BeginDevice(1u, SwapchainSyncMode::Modern, true);
        Check(h.CreateOrRecreateSwapchain(3u), "d4_sc_init");
        const uint32_t oldScGen = h.retire.swapchainGeneration;
        uint32_t img = 0;
        Check(h.Acquire(img) && h.Submit() && h.Present(img), "d4_sc_frame0");

        // Trigger OUT_OF_DATE on Present.
        Check(h.Acquire(img) && h.Submit() && !h.Present(img, PresentOutcome::OutOfDate), "d4_sc_ood");
        // First recreate attempt fails inside vkCreateSwapchainKHR (retires oldSwapchain once).
        Check(!h.CreateOrRecreateSwapchain(3u, true), "d4_sc_recreate_fail_first");
        // Second recreate attempt succeeds (MUST pass VK_NULL_HANDLE, never oldSwapchain twice!).
        Check(h.CreateOrRecreateSwapchain(3u, false), "d4_sc_recreate_retry_succeeds");
        const uint32_t newScGen = h.retire.swapchainGeneration;
        Check(newScGen > oldScGen, "d4_sc_gen_incremented");
        Check(!h.retire.IsCallbackValid(1u, oldScGen), "d4_sc_stale_swapchain_cb_discarded");
        Check(h.retire.IsCallbackValid(1u, newScGen), "d4_sc_new_swapchain_cb_accepted");

        // First post-recovery acquire + submit + present succeeds cleanly!
        Check(h.Acquire(img) && h.Submit() && h.Present(img), "d4_sc_first_post_recovery_present_clean");
        // Complete wrap to drain retired old swapchain.
        for (uint32_t f = 0; f < 2u; ++f) {
            Check(h.Acquire(img) && h.Submit() && h.Present(img), "d4_sc_wrap");
        }
        uint64_t tok = 0;
        Check(h.Acquire(img) && h.Submit(false, &tok), "d4_sc_reacquire");
        h.AdvanceGpuQueueTo(tok);
        Check(h.PollAndReap(false) == 1u && h.retire.retiredCount == 0u, "d4_sc_retired_drained");
        Check(h.Present(img), "d4_sc_post_drain_present");
        h.TeardownDevice();
        Check(h.vuidErrors == 0u && h.liveSwapchains == 0u && h.liveSemaphores == 0u && h.liveFences == 0u,
              "d4_sc_zero_leaks");
    }

    // 4B. Full device-rebuild recovery across real RHI NullDevice epochs + SwapchainRetireState:
    //     stale handles, tokens, and generation callbacks from lost device gen 1 are rejected by gen 2.
    {
        DeviceDesc devDesc{};
        devDesc.backend = BackendType::Null;
        auto dev1Res = NullDevice::Create(alloc, devDesc);
        Check(dev1Res.IsOk(), "d4_dev1_create");
        if (dev1Res.IsOk()) {
            NullDevice& dev1 = *dev1Res.Value();
            const u32 epoch1 = dev1.GetEpoch();
            BufferDesc bd{};
            bd.size = 256u;
            bd.usage = BufferUsage::CopySrc | BufferUsage::CopyDst | BufferUsage::MapWrite;
            bd.memory = MemoryType::CPUToGPU;
            auto oldBufRes = dev1.CreateBuffer(bd);
            Check(oldBufRes.IsOk(), "d4_dev1_buf");
            const BufferHandle oldBuf = oldBufRes.Value();

            VkWsiHarness h{};
            h.BeginDevice(epoch1, SwapchainSyncMode::Modern, true);
            Check(h.CreateOrRecreateSwapchain(3u), "d4_dev1_sc");
            const uint32_t oldScGen = h.retire.swapchainGeneration;
            uint32_t img = 0;
            Check(h.Acquire(img) && h.Submit() && !h.Present(img, PresentOutcome::DeviceLost), "d4_dev1_lost");
            dev1.SimulateDeviceLost(ErrorCode::DeviceLost);
            Check(dev1.IsLost() && h.retire.deviceLost, "d4_dev1_both_lost");
            h.TeardownDevice();
            Check(h.vuidErrors == 0u && h.liveSwapchains == 0u && h.liveSemaphores == 0u && h.liveFences == 0u,
                  "d4_dev1_teardown_zero_leaks");

            // Rebuild device gen 2!
            auto dev2Res = NullDevice::Create(alloc, devDesc);
            Check(dev2Res.IsOk(), "d4_dev2_create");
            if (dev2Res.IsOk()) {
                NullDevice& dev2 = *dev2Res.Value();
                const u32 epoch2 = dev2.GetEpoch();
                Check(epoch2 != epoch1 && epoch2 != 0u, "d4_dev2_new_epoch");
                // Old handle from epoch 1 MUST be rejected on rebuilt device epoch 2.
                Check(dev2.GetBufferDesc(oldBuf).IsErr(), "d4_dev2_rejects_old_epoch_handle");

                h.BeginDevice(epoch2, SwapchainSyncMode::Modern, true);
                Check(h.CreateOrRecreateSwapchain(3u), "d4_dev2_sc_create");
                Check(!h.retire.IsCallbackValid(epoch1, oldScGen), "d4_dev2_discards_stale_device_cb");
                Check(h.retire.IsCallbackValid(epoch2, h.retire.swapchainGeneration), "d4_dev2_accepts_new_cb");
                // First post-recovery present clean.
                Check(h.Acquire(img) && h.Submit() && h.Present(img), "d4_dev2_first_present_clean");
                h.TeardownDevice();
                Check(h.vuidErrors == 0u && h.liveSwapchains == 0u && h.liveSemaphores == 0u && h.liveFences == 0u,
                      "d4_dev2_zero_leaks");
            }
        }
    }
}

void RunDimension5_RealPerfMicrobench() {
    // Microbenchmark 1: TD-021 BufferSyncTracker 100,000-frame double-buffered + ring disjoint vs hazard queries.
    constexpr uint32_t kTdIters = 100000u;
    BufferSyncTracker bench{};
    u64 ov0 = 0u, ov1 = 0u, ovRing = 0u;
    bool ow0 = false, ow1 = false, owRing = false;
    uint64_t lastSub = 0u;
    uint64_t doneSub = 0u;
    uint32_t globalWaits = 0u;
    uint32_t disjointWaits = 0u;
    uint32_t hazardsCaught = 0u;

    const uint64_t t0 = NowNs();
    for (uint32_t f = 0; f < kTdIters; ++f) {
        if (lastSub >= 2u) {
            doneSub = lastSub - 1u;
            bench.Prune(doneSub);
        }
        const u64 writeBuf = (f & 1u) == 0u ? 0x2001u : 0x2002u;
        const u64 busyBuf = (f & 1u) == 0u ? 0x2002u : 0x2001u;
        u64& wOv = (f & 1u) == 0u ? ov0 : ov1;
        bool& wOw = (f & 1u) == 0u ? ow0 : ow1;
        const u64 bOv = (f & 1u) == 0u ? ov1 : ov0;
        const bool bOw = (f & 1u) == 0u ? ow1 : ow0;
        const u64 ringOff = (f & 1u) == 0u ? 0u : 2048u;

        if (lastSub > doneSub) {
            ++globalWaits;
            if (bench.QueryWrite(writeBuf, 0u, 256u, 4096u, 64u, wOv, wOw, doneSub).requiredSubmit > doneSub) {
                ++disjointWaits;
            }
            if (bench.QueryWrite(0x2003u, ringOff, 256u, 4096u, 64u, ovRing, owRing, doneSub).requiredSubmit >
                doneSub) {
                ++disjointWaits;
            }
            if (bench.QueryWrite(busyBuf, 64u, 64u, 4096u, 64u, bOv, bOw, doneSub).requiredSubmit == lastSub) {
                ++hazardsCaught;
            }
        }
        ++lastSub;
        bench.RecordRange(writeBuf, 0u, 256u, lastSub, false, wOv, wOw, doneSub);
        bench.RecordRange(0x2003u, ringOff, 256u, lastSub, false, ovRing, owRing, doneSub);
    }
    const uint64_t t1 = NowNs();
    const double tdNsPerFrame = (t1 > t0) ? static_cast<double>(t1 - t0) / static_cast<double>(kTdIters) : 0.0;
    Check(globalWaits == kTdIters - 1u && disjointWaits == 0u && hazardsCaught == kTdIters - 1u,
          "d5_td021_microbench_invariants");

    // Microbenchmark 2: SwapchainRetireState + PlanSubmitSync 50,000-frame Modern cycle with periodic recreates.
    constexpr uint32_t kScFrames = 50000u;
    VkWsiHarness h{};
    h.BeginDevice(1u, SwapchainSyncMode::Modern, true);
    Check(h.CreateOrRecreateSwapchain(3u), "d5_sc_bench_init");
    uint32_t recreates = 0u;
    const uint64_t s0 = NowNs();
    for (uint32_t f = 0; f < kScFrames; ++f) {
        if (f > 0u && (f % 500u) == 0u) {
            (void)h.CreateOrRecreateSwapchain(3u);
            ++recreates;
        }
        uint32_t img = 0;
        (void)h.Acquire(img);
        (void)h.Submit();
        (void)h.Present(img);
    }
    const uint64_t s1 = NowNs();
    const double scNsPerFrame = (s1 > s0) ? static_cast<double>(s1 - s0) / static_cast<double>(kScFrames) : 0.0;
    h.TeardownDevice();
    Check(h.vuidErrors == 0u && h.liveSwapchains == 0u && h.liveSemaphores == 0u && h.liveFences == 0u &&
              h.totalPresents == kScFrames,
          "d5_sc_bench_zero_errors_zero_leaks");

    printf("SWAPCHAIN_RETIREMENT_BENCH scope=host_offline_contract_not_physical_vk12_13_device "
           "td021_iters=%u td021_ns_per_frame=%.2f td021_global_waits=%u td021_disjoint_waits=%u "
           "td021_hazards_caught=%u sc_frames=%u sc_recreates=%u sc_ns_per_frame=%.2f\n",
           kTdIters, tdNsPerFrame, globalWaits, disjointWaits, hazardsCaught, kScFrames, recreates, scNsPerFrame);
}

} // namespace

int main() {
    HeapAllocator heap;
    AllocatorContext alloc = MakeAllocatorContext(heap);

    RunDimension1_Normal(alloc);
    RunDimension2_Boundary();
    RunDimension3_Failure();
    RunDimension4_Recovery(alloc);
    RunDimension5_RealPerfMicrobench();

    const uint64_t leaks = heap.ActiveCount();
    Check(leaks == 0u, "foundation_zero_leaks");
    printf("SWAPCHAIN_RETIREMENT_TESTS checks=%d failures=%d leaks=%llu "
           "scope=host_offline_contract_not_physical_vk12_13_device\n",
           g_checks, g_failures, static_cast<unsigned long long>(leaks));
    return (g_failures == 0 && leaks == 0u) ? 0 : 1;
}
