// Included in vulkan_device.cpp inside nova::rhi. One render thread, one surface.
// Also included with NOVA_VULKAN_SWAPCHAIN_POLICY_ONLY by host contract tests
// to verify the exact production swapchain retirement and semaphore reuse rules.
#if defined(NOVA_VULKAN_SWAPCHAIN_POLICY_ONLY)
#ifndef NOVA_VULKAN_SWAPCHAIN_POLICY_INCLUDED
#define NOVA_VULKAN_SWAPCHAIN_POLICY_INCLUDED

constexpr uint32_t kSwapchainMaxImages = 8u;
constexpr uint32_t kSwapchainMaxRetired = 8u;

enum class SwapchainSyncMode : uint8_t {
    Classic = 0,  // Legacy VkFence submit + classic present retirement (reacquire + wait proof)
    Modern = 1,   // Timeline semaphore submit + classic present retirement (RFC-0017 section 3)
    Enhanced = 2, // Timeline semaphore submit + VK_EXT_swapchain_maintenance1 present fences
};

enum class PresentOutcome : uint8_t {
    Success = 0,
    Suboptimal = 1,
    OutOfDate = 2,
    SurfaceLost = 3,
    AllocationFailed = 4,
    DeviceLost = 5,
};

[[nodiscard]] constexpr bool ModeUsesTimeline(SwapchainSyncMode mode) noexcept {
    return mode != SwapchainSyncMode::Classic;
}

[[nodiscard]] constexpr bool ModeUsesPresentFences(SwapchainSyncMode mode) noexcept {
    return mode == SwapchainSyncMode::Enhanced;
}

struct PresentSubmitSync {
    bool waitAcquireBinary = false;
    bool waitPriorTimeline = false;
    uint64_t waitTimelineValue = 0;
    bool signalReadyBinary = false;
    bool signalTimeline = false;
    uint64_t signalTimelineValue = 0;
};

[[nodiscard]] constexpr PresentSubmitSync PlanSubmitSync(SwapchainSyncMode mode, bool acquired,
                                                         uint64_t priorPresentValue, bool finishing,
                                                         uint64_t submitValue) noexcept {
    PresentSubmitSync out{};
    out.waitAcquireBinary = acquired && priorPresentValue == 0u;
    out.signalReadyBinary = acquired && finishing;
    if (ModeUsesTimeline(mode)) {
        out.signalTimeline = true;
        out.signalTimelineValue = submitValue;
        // Ensure the finishing submission that signals the per-image present-wait
        // semaphore happens-after the prior acquire-waiting submission even when
        // the intermediate submit did not touch the swapchain image.
        if (out.signalReadyBinary && !out.waitAcquireBinary && priorPresentValue > 0u &&
            submitValue > priorPresentValue) {
            out.waitPriorTimeline = true;
            out.waitTimelineValue = priorPresentValue;
        }
    }
    return out;
}

struct ChainTracker {
    uint64_t chainId = 0;
    uint32_t imageCount = 0;
    uint32_t deviceGeneration = 0;
    uint32_t swapchainGeneration = 0;
    bool pending[kSwapchainMaxImages]{};
    bool presentedOk[kSwapchainMaxImages]{};
    bool retired = false;

    [[nodiscard]] constexpr bool HasPendingPresent() const noexcept {
        for (uint32_t i = 0; i < imageCount && i < kSwapchainMaxImages; ++i) {
            if (pending[i]) {
                return true;
            }
        }
        return false;
    }

    [[nodiscard]] constexpr bool HasAcceptedPresent() const noexcept {
        for (uint32_t i = 0; i < imageCount && i < kSwapchainMaxImages; ++i) {
            if (presentedOk[i]) {
                return true;
            }
        }
        return false;
    }
};

struct SwapchainRetireState {
    SwapchainSyncMode mode = SwapchainSyncMode::Classic;
    uint32_t deviceGeneration = 0;
    uint32_t swapchainGeneration = 0;
    ChainTracker active{};
    ChainTracker retired[kSwapchainMaxRetired]{};
    uint32_t retiredCount = 0;
    uint64_t retireAfter = 0;
    bool acquireReacquiredPresented = false;
    bool acquired = false;
    uint32_t acquiredIndex = 0;
    bool obsolete = false;
    bool surfaceLost = false;
    bool deviceLost = false;
    bool paused = false;

    constexpr void BeginDeviceGeneration(uint32_t newGeneration, SwapchainSyncMode newMode) noexcept {
        *this = SwapchainRetireState{};
        mode = newMode;
        deviceGeneration = newGeneration;
    }

    constexpr void OnDeviceLost() noexcept {
        deviceLost = true;
        deviceGeneration = 0;
        acquired = false;
        acquiredIndex = 0;
        acquireReacquiredPresented = false;
        obsolete = true;
    }

    [[nodiscard]] constexpr bool IsCallbackValid(uint32_t callbackDeviceGen,
                                                 uint32_t callbackSwapchainGen) const noexcept {
        if (deviceLost || deviceGeneration == 0u || callbackDeviceGen != deviceGeneration) {
            return false;
        }
        if (callbackSwapchainGen != 0u && callbackSwapchainGen != swapchainGeneration) {
            return false;
        }
        return true;
    }

    [[nodiscard]] constexpr bool CanBeginCreateChain() const noexcept {
        if (deviceLost || surfaceLost) {
            return false;
        }
        if (retiredCount >= kSwapchainMaxRetired && active.HasPendingPresent()) {
            return false;
        }
        return true;
    }

    [[nodiscard]] constexpr uint64_t PrepareOldSwapchainId() noexcept {
        // A replacement attempt retires oldSwapchain even if vkCreateSwapchainKHR fails.
        // Retries must never pass the same retired handle a second time.
        const uint64_t oldId = active.retired ? 0u : active.chainId;
        if (active.chainId != 0u) {
            active.retired = true;
            obsolete = true;
        }
        return oldId;
    }

    constexpr bool CommitReplacement(uint64_t newChainId, uint32_t imageCount, bool& outDropOldImmediately,
                                     uint64_t& outDroppedOldId) noexcept {
        outDropOldImmediately = false;
        outDroppedOldId = 0;
        if (newChainId == 0u || imageCount == 0u || imageCount > kSwapchainMaxImages) {
            return false;
        }
        if (active.chainId != 0u) {
            if (active.HasPendingPresent()) {
                if (retiredCount >= kSwapchainMaxRetired) {
                    return false;
                }
                retired[retiredCount++] = active;
            } else {
                outDropOldImmediately = true;
                outDroppedOldId = active.chainId;
            }
        }
        ++swapchainGeneration;
        active = ChainTracker{};
        active.chainId = newChainId;
        active.imageCount = imageCount;
        active.deviceGeneration = deviceGeneration;
        active.swapchainGeneration = swapchainGeneration;
        retireAfter = 0;
        acquireReacquiredPresented = false;
        acquired = false;
        acquiredIndex = 0;
        obsolete = false;
        paused = false;
        return true;
    }

    constexpr bool OnAcquireSuccess(uint32_t imageIndex, bool isAndroid, bool suboptimal) noexcept {
        if (deviceLost || surfaceLost || active.chainId == 0u || imageIndex >= active.imageCount || acquired) {
            return false;
        }
        if (!isAndroid && suboptimal) {
            obsolete = true;
        }
        acquired = true;
        acquiredIndex = imageIndex;
        acquireReacquiredPresented = active.presentedOk[imageIndex];
        return true;
    }

    constexpr void OnAcquireWaitSubmitted(uint64_t submitValue) noexcept {
        // In classic and modern (timeline + classic present) modes, only completing
        // a submission that waited on the acquire semaphore of a *re-acquired
        // previously-presented* image on the successor chain proves that retired
        // ancestor swapchains have completed presentation (RFC-0017 section 3).
        if (!ModeUsesPresentFences(mode) && retiredCount > 0u && retireAfter == 0u && acquireReacquiredPresented &&
            submitValue > 0u) {
            retireAfter = submitValue;
        }
        acquireReacquiredPresented = false;
    }

    constexpr void OnPresentSubmitFailed() noexcept {
        obsolete = true;
        acquired = false;
        acquiredIndex = 0;
        acquireReacquiredPresented = false;
    }

    constexpr void OnActivePresentFenceSignaled(uint32_t imageIndex) noexcept {
        if (imageIndex < active.imageCount && imageIndex < kSwapchainMaxImages) {
            active.pending[imageIndex] = false;
        }
    }

    constexpr void OnRetiredPresentFenceSignaled(uint32_t retiredIndex, uint32_t imageIndex) noexcept {
        if (retiredIndex < retiredCount && imageIndex < retired[retiredIndex].imageCount &&
            imageIndex < kSwapchainMaxImages) {
            retired[retiredIndex].pending[imageIndex] = false;
        }
    }

    constexpr void OnPresentResult(uint32_t imageIndex, PresentOutcome outcome, bool isAndroid) noexcept {
        acquired = false;
        acquiredIndex = 0;
        acquireReacquiredPresented = false;
        if (imageIndex >= active.imageCount || imageIndex >= kSwapchainMaxImages) {
            obsolete = true;
            return;
        }
        if (outcome == PresentOutcome::Success || outcome == PresentOutcome::Suboptimal) {
            active.pending[imageIndex] = true;
            active.presentedOk[imageIndex] = true;
            if (!isAndroid && outcome == PresentOutcome::Suboptimal) {
                obsolete = true;
            }
            return;
        }
        if (outcome == PresentOutcome::DeviceLost) {
            OnDeviceLost();
            return;
        }
        obsolete = true;
        if (outcome == PresentOutcome::SurfaceLost) {
            surfaceLost = true;
        }
        // Per Vulkan WSI, OUT_OF_DATE and SURFACE_LOST still enqueue the wait operation
        // on the ready semaphore (and present fence if enabled), so the chain stays
        // pending until retired. Host/device allocation failure does not enqueue a wait
        // (and will never signal a present fence), while the ready semaphore was already
        // signaled by the finishing submit -> obsolete forces swapchain replacement.
        if (outcome == PresentOutcome::OutOfDate || outcome == PresentOutcome::SurfaceLost) {
            active.pending[imageIndex] = true;
        }
    }

    constexpr void RemoveRetiredAt(uint32_t index) noexcept {
        if (index >= retiredCount) {
            return;
        }
        for (uint32_t j = index; j + 1u < retiredCount; ++j) {
            retired[j] = retired[j + 1u];
        }
        retired[--retiredCount] = ChainTracker{};
    }

    constexpr uint32_t ReapCompletedRetired(uint64_t completedValue, uint64_t* outDroppedIds,
                                            uint32_t maxDrops) noexcept {
        uint32_t dropped = 0;
        if (ModeUsesPresentFences(mode)) {
            uint32_t idx = 0;
            while (idx < retiredCount) {
                if (!retired[idx].HasPendingPresent()) {
                    if (outDroppedIds && dropped < maxDrops) {
                        outDroppedIds[dropped] = retired[idx].chainId;
                    }
                    ++dropped;
                    RemoveRetiredAt(idx);
                } else {
                    ++idx;
                }
            }
            return dropped;
        }
        // Classic and Modern modes: never retire solely on completedValue when retireAfter == 0.
        if (retiredCount > 0u && retireAfter != 0u && completedValue >= retireAfter) {
            while (retiredCount > 0u) {
                const uint32_t tail = retiredCount - 1u;
                if (outDroppedIds && dropped < maxDrops) {
                    outDroppedIds[dropped] = retired[tail].chainId;
                }
                ++dropped;
                retired[tail] = ChainTracker{};
                --retiredCount;
            }
            retireAfter = 0;
        }
        return dropped;
    }

    constexpr void OnDestroySwapchain(bool& outDropActiveImmediately, uint64_t& outDroppedActiveId) noexcept {
        outDropActiveImmediately = false;
        outDroppedActiveId = 0;
        acquired = false;
        acquiredIndex = 0;
        acquireReacquiredPresented = false;
        if (active.chainId != 0u && !active.HasPendingPresent()) {
            outDropActiveImmediately = true;
            outDroppedActiveId = active.chainId;
            active = ChainTracker{};
        }
    }

    constexpr uint32_t OnTeardownDrain(uint64_t* outDroppedIds, uint32_t maxDrops) noexcept {
        uint32_t dropped = 0;
        if (active.chainId != 0u) {
            if (outDroppedIds && dropped < maxDrops) {
                outDroppedIds[dropped] = active.chainId;
            }
            ++dropped;
            active = ChainTracker{};
        }
        while (retiredCount > 0u) {
            const uint32_t tail = retiredCount - 1u;
            if (outDroppedIds && dropped < maxDrops) {
                outDroppedIds[dropped] = retired[tail].chainId;
            }
            ++dropped;
            retired[tail] = ChainTracker{};
            --retiredCount;
        }
        retireAfter = 0;
        acquired = false;
        acquiredIndex = 0;
        acquireReacquiredPresented = false;
        return dropped;
    }
};

constexpr bool TestSwapchainRetirePolicy() {
    // 1. Modern mode (timeline submit + classic present retirement): submission completion
    //    alone MUST NOT retire old swapchain; only re-acquired presented image wait proof does.
    SwapchainRetireState s{};
    s.BeginDeviceGeneration(1u, SwapchainSyncMode::Modern);
    bool dropOld = false;
    uint64_t droppedId = 0;
    if (!s.CommitReplacement(10u, 3u, dropOld, droppedId) || dropOld) {
        return false;
    }
    if (!s.OnAcquireSuccess(0u, true, false)) {
        return false;
    }
    s.OnAcquireWaitSubmitted(1u);
    s.OnPresentResult(0u, PresentOutcome::Success, true);

    // Replace S10 with S20 -> S10 must be retired (pending present).
    if (s.PrepareOldSwapchainId() != 10u) {
        return false;
    }
    if (!s.CommitReplacement(20u, 3u, dropOld, droppedId) || dropOld || s.retiredCount != 1u) {
        return false;
    }
    // First frame on S20 (image 0 never presented yet): completing submit 5 MUST NOT drop S10!
    if (!s.OnAcquireSuccess(0u, true, false)) {
        return false;
    }
    s.OnAcquireWaitSubmitted(5u);
    if (s.retireAfter != 0u || s.ReapCompletedRetired(5u, nullptr, 0u) != 0u || s.retiredCount != 1u) {
        return false;
    }
    s.OnPresentResult(0u, PresentOutcome::Success, true);
    // Re-acquire image 0 on S20 -> submit 8 waits on acquire -> completing submit 8 drops S10.
    if (!s.OnAcquireSuccess(0u, true, false)) {
        return false;
    }
    s.OnAcquireWaitSubmitted(8u);
    if (s.retireAfter != 8u || s.ReapCompletedRetired(7u, nullptr, 0u) != 0u) {
        return false;
    }
    uint64_t drops[4]{};
    if (s.ReapCompletedRetired(8u, drops, 4u) != 1u || drops[0] != 10u || s.retiredCount != 0u) {
        return false;
    }
    // 2. PlanSubmitSync in Modern mode chains timeline wait on finishing submit.
    const PresentSubmitSync finishPlan = PlanSubmitSync(SwapchainSyncMode::Modern, true, 8u, true, 9u);
    if (!finishPlan.waitPriorTimeline || finishPlan.waitTimelineValue != 8u || !finishPlan.signalReadyBinary ||
        !finishPlan.signalTimeline || finishPlan.signalTimelineValue != 9u) {
        return false;
    }
    // 3. Stale device generation callback rejection.
    s.OnDeviceLost();
    if (s.IsCallbackValid(1u, s.swapchainGeneration)) {
        return false;
    }
    return true;
}
static_assert(TestSwapchainRetirePolicy());

#endif // NOVA_VULKAN_SWAPCHAIN_POLICY_INCLUDED
#else  // !NOVA_VULKAN_SWAPCHAIN_POLICY_ONLY

namespace {
bool HasPendingPresent(const Chain& c) {
    for (u32 i = 0; i < c.count; ++i) {
        if (c.pending[i]) {
            return true;
        }
    }
    return false;
}
} // namespace

void VulkanDevice::Impl::DropRetired() {
    while (retiredCount) {
        Drop(retiredChains[--retiredCount]);
    }
    retire.retiredCount = 0;
    retire.retireAfter = 0;
    retireAfter = 0;
}

void VulkanDevice::Impl::DropRetiredAt(u32 index) {
    if (index >= retiredCount) {
        return;
    }
    Drop(retiredChains[index]);
    for (u32 j = index; j + 1u < retiredCount; ++j) {
        retiredChains[j] = retiredChains[j + 1u];
    }
    retiredChains[--retiredCount] = Chain{};
    retire.RemoveRetiredAt(index);
}

Result<void> VulkanDevice::Impl::ReapRetired(bool waitFences) {
    if (UsesPresentFences()) {
        u32 idx = 0;
        while (idx < retiredCount) {
            Chain& rc = retiredChains[idx];
            for (u32 i = 0; i < rc.count; ++i) {
                if (!rc.pending[i]) {
                    continue;
                }
                if (waitFences) {
                    auto r = Status(vkWaitForFences(device, 1, &rc.presented[i], VK_TRUE, kTimeout),
                                    "retired present fence");
                    if (r.IsErr()) {
                        return r;
                    }
                    r = Status(vkResetFences(device, 1, &rc.presented[i]), "reset retired present fence");
                    if (r.IsErr()) {
                        return r;
                    }
                    rc.pending[i] = false;
                    retire.OnRetiredPresentFenceSignaled(idx, i);
                } else {
                    const VkResult st = vkGetFenceStatus(device, rc.presented[i]);
                    if (st == VK_SUCCESS) {
                        auto r = Status(vkResetFences(device, 1, &rc.presented[i]), "reset retired present fence");
                        if (r.IsErr()) {
                            return r;
                        }
                        rc.pending[i] = false;
                        retire.OnRetiredPresentFenceSignaled(idx, i);
                    } else if (st != VK_NOT_READY) {
                        return Status(st, "poll retired present fence");
                    }
                }
            }
            if (!HasPendingPresent(rc)) {
                DropRetiredAt(idx);
            } else {
                ++idx;
            }
        }
        return Ok();
    }
    // Classic and Modern paths: drawing completion alone never proves presentation
    // completion. Only after a re-acquired previously-presented image of the successor
    // chain completes its acquire-waiting submission (retire.retireAfter) may retired
    // swapchains and their present-wait semaphores be destroyed.
    if (retiredCount && retire.retireAfter && owner.m_completedValue >= retire.retireAfter) {
        DropRetired();
    }
    return Ok();
}

void VulkanDevice::Impl::ReplaceChain(const Chain& replacement) {
    // MakeChain reserves room before it can retire the previous handle.
    // A second resize before reacquisition extends the same history.
    bool dropOld = false;
    uint64_t droppedId = 0;
    (void)retire.CommitReplacement(replacement.chainId, replacement.count, dropOld, droppedId);
    if (HasPendingPresent(chain)) {
        retiredChains[retiredCount++] = chain;
    } else {
        Drop(chain);
    }
    chain = replacement;
    retireAfter = retire.retireAfter;
}

Result<void> VulkanDevice::Impl::WaitPresents() {
    auto r = ReapRetired(UsesPresentFences());
    if (r.IsErr()) {
        return r;
    }
    if (!UsesPresentFences()) {
        return Ok();
    }
    for (u32 i = 0; i < chain.count; ++i) {
        if (chain.pending[i]) {
            r = Status(vkWaitForFences(device, 1, &chain.presented[i], VK_TRUE, kTimeout), "present fence");
            if (r.IsErr()) {
                return r;
            }
            r = Status(vkResetFences(device, 1, &chain.presented[i]), "reset completed present fence");
            if (r.IsErr()) {
                return r;
            }
            chain.pending[i] = false;
            retire.OnActivePresentFenceSignaled(i);
        }
    }
    return Ok();
}

Result<void> VulkanDevice::Impl::MakeChain(Chain& c, Format format, u32 desired, Extent2D size, bool useVsync) {
    if (surfaceLost || surface.State() == SurfaceState::Lost) {
        retire.surfaceLost = true;
        return Fail("lost surface", ErrorCode::SurfaceLost);
    }
    auto r = ReapRetired(false);
    if (r.IsErr()) {
        return r;
    }
    if (!retire.CanBeginCreateChain() && UsesPresentFences()) {
        r = ReapRetired(true);
        if (r.IsErr()) {
            return r;
        }
    }
    if (!retire.CanBeginCreateChain() || (retiredCount >= kImages && HasPendingPresent(chain))) {
        return Fail("pending swapchain retirement limit", ErrorCode::OutOfCapacity);
    }
    // RFC-0017 section 3: surface/swapchain rebuild must re-verify queue present support.
    VkBool32 canPresent = VK_FALSE;
    r = Status(vkGetPhysicalDeviceSurfaceSupportKHR(gpu, family, nativeSurface, &canPresent),
               "reverify surface present support");
    if (r.IsErr()) {
        return r;
    }
    if (canPresent != VK_TRUE) {
        surfaceLost = true;
        retire.surfaceLost = true;
        return Fail("queue family lost surface present support", ErrorCode::SurfaceLost);
    }
    VkSurfaceCapabilitiesKHR caps{};
    r = Status(vkGetPhysicalDeviceSurfaceCapabilitiesKHR(gpu, nativeSurface, &caps), "surface capabilities");
    if (r.IsErr()) {
        return r;
    }
    Array<VkSurfaceFormatKHR> formats(owner.m_allocator);
    Array<VkPresentModeKHR> modes(owner.m_allocator);
    u32 nf = 0;
    u32 nm = 0;
    r = Status(vkGetPhysicalDeviceSurfaceFormatsKHR(gpu, nativeSurface, &nf, nullptr), "surface format count");
    if (r.IsErr()) {
        return r;
    }
    r = Status(vkGetPhysicalDeviceSurfacePresentModesKHR(gpu, nativeSurface, &nm, nullptr), "present mode count");
    if (r.IsErr()) {
        return r;
    }
    if (!PrepareList(formats, nf) || !PrepareList(modes, nm)) {
        return Fail("surface capabilities storage", ErrorCode::OutOfMemory);
    }
    r = Status(vkGetPhysicalDeviceSurfaceFormatsKHR(gpu, nativeSurface, &nf, formats.Data()), "surface formats");
    if (r.IsErr()) {
        return r;
    }
    r = Status(vkGetPhysicalDeviceSurfacePresentModesKHR(gpu, nativeSurface, &nm, modes.Data()), "present modes");
    if (r.IsErr()) {
        return r;
    }
    auto ci = Info<VkSwapchainCreateInfoKHR>(VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR);
    const VkFormat requested = Native(format);
    for (u32 i = 0; i < nf; ++i) {
        const auto& available = formats.Data()[i];
        if (available.colorSpace == VK_COLOR_SPACE_SRGB_NONLINEAR_KHR && available.format == requested) {
            ci.imageFormat = requested;
            ci.imageColorSpace = available.colorSpace;
            break;
        }
    }
    if (!ci.imageFormat || !(caps.supportedUsageFlags & VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT) ||
        !caps.supportedCompositeAlpha) {
        return Fail("surface format or usage", ErrorCode::UnsupportedPlatform);
    }
    VkFormatProperties properties{};
    vkGetPhysicalDeviceFormatProperties(gpu, ci.imageFormat, &properties);
    if (!(properties.optimalTilingFeatures & VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BIT)) {
        return Fail("surface format cannot render", ErrorCode::UnsupportedPlatform);
    }
    bool fifo = false;
    bool mailbox = false;
    for (u32 i = 0; i < nm; ++i) {
        fifo |= modes.Data()[i] == VK_PRESENT_MODE_FIFO_KHR;
        mailbox |= modes.Data()[i] == VK_PRESENT_MODE_MAILBOX_KHR;
    }
    if (!fifo) {
        return Fail("FIFO presentation unavailable", ErrorCode::UnsupportedPlatform);
    }
    ci.presentMode = !useVsync && mailbox ? VK_PRESENT_MODE_MAILBOX_KHR : VK_PRESENT_MODE_FIFO_KHR;
#if defined(__ANDROID__)
    // VK_KHR_android_surface allows imageExtent to differ from currentExtent.
    // During rotation the producer can still report the old buffer geometry
    // after the SurfaceHolder has delivered a new size. Honor the holder's
    // size within the advertised range instead of discarding the healthy device.
    c.extent = {size.width, size.height};
#else
    c.extent = caps.currentExtent.width == UINT32_MAX ? VkExtent2D{size.width, size.height} : caps.currentExtent;
#endif
    if (!size.width || !size.height || c.extent.width != size.width || c.extent.height != size.height ||
        size.width < caps.minImageExtent.width || size.height < caps.minImageExtent.height ||
        size.width > caps.maxImageExtent.width || size.height > caps.maxImageExtent.height) {
        return Fail("surface extent changed", ErrorCode::SurfaceLost);
    }
    ci.surface = nativeSurface;
    ci.minImageCount = desired < caps.minImageCount ? caps.minImageCount : desired;
    if (caps.maxImageCount && ci.minImageCount > caps.maxImageCount) {
        ci.minImageCount = caps.maxImageCount;
    }
    if (ci.minImageCount > kImages || ci.minImageCount < caps.minImageCount) {
        return Fail("surface image count", ErrorCode::OutOfCapacity);
    }
    ci.imageExtent = c.extent;
    ci.imageArrayLayers = 1;
    ci.imageUsage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
    // DeviceBase describes CopySrc on every imported texture. The actual WSI
    // image also needs transfer support from both the surface and its format.
    c.transferSource = format == Format::RGBA8Unorm && (caps.supportedUsageFlags & VK_IMAGE_USAGE_TRANSFER_SRC_BIT) &&
                       (properties.optimalTilingFeatures & VK_FORMAT_FEATURE_TRANSFER_SRC_BIT);
    if (c.transferSource) {
        ci.imageUsage |= VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
    }
#if defined(__ANDROID__)
    // The renderer draws in SurfaceView coordinates. Android handles
    // rotation because the projection, viewport and scissor are unrotated.
    if (!(caps.supportedTransforms & VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR)) {
        return Fail("Android surface requires pre-rotation", ErrorCode::UnsupportedPlatform);
    }
    ci.preTransform = VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR;
#else
    ci.preTransform = caps.currentTransform;
#endif
    log.surfaceTransform = caps.currentTransform;
    // Readback covers the entire image, including pixels obscured by other windows.
    ci.clipped = c.transferSource ? VK_FALSE : VK_TRUE;
    ci.compositeAlpha =
        VkCompositeAlphaFlagBitsKHR(caps.supportedCompositeAlpha & (~caps.supportedCompositeAlpha + 1u));
    // A replacement attempt retires oldSwapchain even when creation fails.
    // A retry must not supply that retired handle a second time.
    const uint64_t oldId = retire.PrepareOldSwapchainId();
    ci.oldSwapchain = (oldId && !chain.retired) ? chain.handle : VK_NULL_HANDLE;
    chain.retired = chain.handle != VK_NULL_HANDLE;
    if (chain.handle) {
        obsolete = true;
    }
    r = Status(vkCreateSwapchainKHR(device, &ci, nullptr, &c.handle), "swapchain");
    if (r.IsErr()) {
        return r;
    }
    c.chainId = ++nextChainId;
    c.format = format;
    c.count = kImages;
    const auto images = vkGetSwapchainImagesKHR(device, c.handle, &c.count, c.images);
    if (images == VK_INCOMPLETE || (images == VK_SUCCESS && (c.count < ci.minImageCount || c.count > kImages))) {
        return Fail("swapchain image count", ErrorCode::OutOfCapacity);
    }
    r = Status(images, "swapchain images");
    if (r.IsErr()) {
        return r;
    }
    auto sem = Info<VkSemaphoreCreateInfo>(VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO);
    auto fence = Info<VkFenceCreateInfo>(VK_STRUCTURE_TYPE_FENCE_CREATE_INFO);
    for (u32 i = 0; i < c.count; ++i) {
        r = Status(vkCreateSemaphore(device, &sem, nullptr, &c.ready[i]), "present wait semaphore");
        if (r.IsErr()) {
            return r;
        }
        if (UsesPresentFences()) {
            r = Status(vkCreateFence(device, &fence, nullptr, &c.presented[i]), "present fence");
            if (r.IsErr()) {
                return r;
            }
        }
    }
#if !defined(NOVA_SHIPPING)
    printf("VK-02 formats=%u modes=%u rejected=%u VK-03 %ux%u images=%u format=%u\n", nf, nm, log.rejectedFamilies,
           size.width, size.height, c.count, u32(ci.imageFormat));
#endif
    return Ok();
}
Result<SwapchainHandle> VulkanDevice::CreateSwapchain(const SwapchainDesc& d) {
    auto r = EnsureOperational();
    if (r.IsErr()) {
        return Result<SwapchainHandle>::Failure(r.GetError());
    }
    Impl& p = *m_impl;
    if (d.surface != &p.surface || p.swapchain || !d.imageCount || d.imageCount > kImages ||
        p.surface.State() != SurfaceState::Active) {
        return Fail<SwapchainHandle>("invalid surface or chain");
    }
    Chain c{};
    auto size = d.width && d.height ? Extent2D{d.width, d.height} : p.surface.Extent();
    r = p.Wait(m_lastSubmittedValue);
    if (r.IsErr()) {
        return Result<SwapchainHandle>::Failure(r.GetError());
    }
    r = p.WaitPresents();
    if (r.IsErr()) {
        return Result<SwapchainHandle>::Failure(r.GetError());
    }
    r = p.MakeChain(c, d.format, d.imageCount, size, d.vsync);
    if (r.IsErr()) {
        p.Drop(c);
        return Result<SwapchainHandle>::Failure(r.GetError());
    }
    SwapchainDesc actual = d;
    actual.imageCount = c.count;
    p.importing = &c;
    auto result = DeviceBase::CreateSwapchain(actual);
    p.importing = nullptr;
    if (result.IsErr()) {
        p.Drop(c);
        return result;
    }
    p.ReplaceChain(c);
    p.desiredImages = d.imageCount;
    p.vsync = d.vsync;
    p.swapchain = result.Value();
    p.obsolete = p.paused = false;
    p.log.imageCount = c.count;
    p.log.views = c.importing;
    return result;
}
Result<void> VulkanDevice::DestroySwapchain(SwapchainHandle h) {
    auto r = WaitIdle();
    if (r.IsErr()) {
        return r;
    }
    m_impl->releasingChain = true;
    r = DeviceBase::DestroySwapchain(h);
    m_impl->releasingChain = false;
    if (r.IsOk()) {
        // With no presentation fences, retain the last native chain until
        // replacement (as oldSwapchain) or final device teardown.
        bool dropActive = false;
        uint64_t droppedId = 0;
        m_impl->retire.OnDestroySwapchain(dropActive, droppedId);
        if (dropActive && !HasPendingPresent(m_impl->chain)) {
            m_impl->Drop(m_impl->chain);
        }
        m_impl->swapchain = {};
    }
    return r;
}
Result<void> VulkanDevice::ReconfigureSwapchain(SwapchainHandle h, u32 width, u32 height) {
    return ReconfigureReady(h, width, height, true);
}
Result<bool> VulkanDevice::TryReconfigureSwapchain(SwapchainHandle h, u32 width, u32 height) {
    SwapchainImage none{};
    return TryReconfigureSwapchain(h, width, height, none);
}
Result<bool> VulkanDevice::TryReconfigureSwapchain(SwapchainHandle h, u32 width, u32 height, SwapchainImage& held) {
    Poll();
    const auto operational = EnsureOperational();
    if (operational.IsErr()) return Result<bool>::Failure(operational.GetError());
    Impl& p = *m_impl;
    if (h != p.swapchain || !h) return Fail<bool>("stale swapchain", ErrorCode::InvalidHandle);
    if (p.surfaceLost) return Fail<bool>("surface lost", ErrorCode::SurfaceLost);
    if (held.valid) {
        if (!p.current.valid || held.imageIndex != p.current.imageIndex || held.epoch != m_epoch ||
            held.texture != p.current.texture || held.view != p.current.view) {
            return Fail<bool>("stale held swapchain image", ErrorCode::InvalidHandle);
        }
        if (!width || !height || p.currentRendered) {
            return Fail<bool>("cannot discard a rendered image or pause while acquired", ErrorCode::InvalidState);
        }
    }
    if (m_completedValue < m_lastSubmittedValue) return Result<bool>::Success(false);
    if (held.valid && !p.presentValue) {
        // An acquire may already have signalled this slot's binary semaphore,
        // even if TryAcquireNextImage was waiting for the old present fence.
        // Consume the wait once on the normal queue without presenting or
        // signalling a ready semaphore. Begin's slot is already complete.
        if (m_lastSubmittedValue == UINT64_MAX) {
            return Fail<bool>("exhausted submit counter", ErrorCode::OutOfCapacity);
        }
        VkCommandBuffer drain{};
        auto submitted = p.Begin(drain);
        if (submitted.IsOk()) {
            submitted = p.Send(drain, m_lastSubmittedValue + 1, false);
        }
        if (submitted.IsErr()) {
            return Result<bool>::Failure(submitted.GetError());
        }
        m_lastSubmittedToken = {++m_lastSubmittedValue, m_epoch};
        return Result<bool>::Success(false);
    }
    // MakeChain normally waits on the oldest retired chain at capacity.
    // Instead leave the previous extent published and let the next Poll reap it.
    if (p.UsesPresentFences() && !p.retire.CanBeginCreateChain()) {
        return Result<bool>::Success(false);
    }
    // All rendering commands completed. ReplaceChain keeps any outstanding
    // presentation references alive until their own completion proof arrives.
    const auto resized = ReconfigureReady(h, width, height, false, held.valid);
    if (resized.IsErr()) return Result<bool>::Failure(resized.GetError());
    held = {};
    return Result<bool>::Success(true);
}
Result<void> VulkanDevice::ReconfigureReady(SwapchainHandle h, u32 width, u32 height, bool wait, bool replaceHeld) {
    auto r = EnsureOperational();
    if (r.IsErr()) {
        return r;
    }
    Impl& p = *m_impl;
    ErrorCode code{};
    auto* s = m_swapchains.Find(h, code);
    if (!s) {
        return Fail("stale swapchain", code);
    }
    if (s->acquired != replaceHeld || (replaceHeld && s->acquiredIndex != p.current.imageIndex)) {
        return Fail("present image before resize");
    }
    if (!width || !height) {
        p.paused = true;
        p.retire.paused = true;
        return Ok();
    }
    if (wait) {
        r = WaitIdle();
        if (r.IsErr()) {
            return r;
        }
    }
    const u32 desired = p.desiredImages ? p.desiredImages : p.chain.count;
    Chain next{};
    r = p.MakeChain(next, s->format, desired, {width, height}, p.vsync);
    if (r.IsErr()) {
        p.Drop(next);
        return r;
    }
    Array<TextureHandle> textures;
    Array<TextureViewHandle> views;
    p.importing = &next;
    r = CreateSwapchainImages({width, height}, s->format, next.count, textures, views);
    p.importing = nullptr;
    if (r.IsErr()) {
        p.Drop(next);
        return r;
    }
    for (size_t i = 0; i < s->views.Size(); ++i) {
        (void)DeviceBase::DestroyTextureView(s->views.Data()[i]);
    }
    for (size_t i = 0; i < s->textures.Size(); ++i) {
        (void)DestroyTexture(s->textures.Data()[i]);
    }
    s->textures = std::move(textures);
    s->views = std::move(views);
    s->extent = {width, height};
    s->nextImage = 0;
    p.ReplaceChain(next);
    if (replaceHeld) {
        s->acquired = false;
        s->acquiredIndex = 0;
        p.current = {};
        p.presentValue = 0;
        p.currentRendered = false;
    }
    p.obsolete = p.paused = false;
    p.log.imageCount = next.count;
    p.log.views = u32(s->views.Size());
    return Ok();
}
Result<SwapchainImage> VulkanDevice::AcquireNextImage(SwapchainHandle h) {
    return AcquireWithTimeout(h, kTimeout);
}
Result<bool> VulkanDevice::TryAcquireNextImage(SwapchainHandle h, SwapchainImage& image) {
    Poll();
    const auto operational = EnsureOperational();
    if (operational.IsErr()) return Result<bool>::Failure(operational.GetError());
    Impl& p = *m_impl;
    if (h != p.swapchain || !h) return Fail<bool>("stale swapchain", ErrorCode::InvalidHandle);
    if (p.surfaceLost || p.chain.retired) {
        return Fail<bool>("surface lost or swapchain retired", ErrorCode::SurfaceLost);
    }
    // Present uses a second command slot. Both must be available even
    // when resuming a held image after a cancelled resize.
    for (const Frame& frame : p.frames) {
        if (frame.submitted > m_completedValue) return Result<bool>::Success(false);
    }
    if (!image.valid) {
        const auto acquired = AcquireWithTimeout(h, 0u);
        if (acquired.IsErr()) return Result<bool>::Failure(acquired.GetError());
        image = acquired.Value();
        if (!image.valid) return Result<bool>::Success(false);
    }
    const u32 i = image.imageIndex;
    if (h != p.swapchain || !p.current.valid || i >= p.chain.count || i != p.current.imageIndex ||
        image.epoch != m_epoch || image.texture != p.current.texture || image.view != p.current.view) {
        return Fail<bool>("stale held swapchain image", ErrorCode::InvalidHandle);
    }
    if (p.UsesPresentFences() && p.chain.pending[i]) {
        const VkResult status = vkGetFenceStatus(p.device, p.chain.presented[i]);
        if (status == VK_NOT_READY) return Result<bool>::Success(false);
        if (status != VK_SUCCESS) return Result<bool>::Failure(p.Status(status, "poll present fence").GetError());
    }
    return Result<bool>::Success(true);
}
Result<SwapchainImage> VulkanDevice::AcquireWithTimeout(SwapchainHandle h, u64 timeoutNs) {
    auto r = EnsureOperational();
    if (r.IsErr()) {
        return Result<SwapchainImage>::Failure(r.GetError());
    }
    Impl& p = *m_impl;
    ErrorCode code{};
    auto* s = m_swapchains.Find(h, code);
    if (!s) {
        return Fail<SwapchainImage>("stale swapchain", code);
    }
    if (p.surfaceLost || p.surface.State() == SurfaceState::Lost) {
        p.retire.surfaceLost = true;
        return Fail<SwapchainImage>("surface lost", ErrorCode::SurfaceLost);
    }
    auto size = p.surface.Extent();
    if (p.paused || p.obsolete || s->acquired || p.surface.State() != SurfaceState::Active ||
        size.width != s->extent.width || size.height != s->extent.height) {
        return Fail<SwapchainImage>("acquire paused or obsolete");
    }
    Frame& f = p.frames[p.slot];
    if (timeoutNs != 0u) {
        r = p.Wait(f.submitted);
        if (r.IsErr()) {
            return Result<SwapchainImage>::Failure(r.GetError());
        }
    }
    r = p.ReapRetired(false);
    if (r.IsErr()) {
        return Result<SwapchainImage>::Failure(r.GetError());
    }
    u32 i = 0;
    VkResult acquired = p.failAcquire
                            ? VK_ERROR_OUT_OF_DATE_KHR
                            : vkAcquireNextImageKHR(p.device, p.chain.handle, timeoutNs, f.acquired, VK_NULL_HANDLE, &i);
    p.failAcquire = false;
    if (timeoutNs == 0u && (acquired == VK_NOT_READY || acquired == VK_TIMEOUT)) {
        return Result<SwapchainImage>::Success(SwapchainImage{});
    }
    // Android can report suboptimal continuously during compositor rotation.
    // Continue until a SurfaceView change or OUT_OF_DATE invalidates the chain.
#if defined(__ANDROID__)
    constexpr bool kIsAndroidPlatform = true;
#else
    constexpr bool kIsAndroidPlatform = false;
#endif
    if (acquired != VK_SUCCESS && acquired != VK_SUBOPTIMAL_KHR) {
        return Result<SwapchainImage>::Failure(p.Status(acquired, "acquire").GetError());
    }
    if (i >= p.chain.count || i >= s->textures.Size() || i >= s->views.Size()) {
        p.obsolete = true;
        p.retire.obsolete = true;
        return Fail<SwapchainImage>("acquire returned out-of-range image index", ErrorCode::InternalError);
    }
    if (!p.retire.OnAcquireSuccess(i, kIsAndroidPlatform, acquired == VK_SUBOPTIMAL_KHR)) {
        return Fail<SwapchainImage>("acquire state mismatch", ErrorCode::InvalidState);
    }
    p.obsolete = p.retire.obsolete;
    // Both submit paths wait on f.acquired before signalling ready[i].
    // Frame-slot completion protects f.acquired; only reacquiring image i
    // and consuming its wait protects the corresponding ready semaphore.
    s->acquired = true;
    s->acquiredIndex = i;
    p.current = {s->textures.Data()[i], s->views.Data()[i], i, m_epoch, true};
    p.currentRendered = false;
    return Result<SwapchainImage>::Success(p.current);
}
Result<void> VulkanDevice::Present(SwapchainHandle h, const SwapchainImage& image, SubmissionToken token) {
    if (IsLost()) {
        return Fail("device lost", ErrorCode::DeviceLost);
    }
    if (!m_impl || !m_impl->presentValue || m_impl->presentValue != token.value || !token.IsValid() ||
        token.epoch != m_epoch) {
        return Fail("present needs current submit");
    }
    Impl& p = *m_impl;
    const u32 i = image.imageIndex;
    if (!p.current.valid || !image.valid || image.epoch != m_epoch || i != p.current.imageIndex ||
        image.texture != p.current.texture || image.view != p.current.view || i >= p.chain.count) {
        return Fail("present image does not match acquire", ErrorCode::InvalidHandle);
    }
    auto* target = p.Find(ResourceKind::Texture, p.current.texture.value);
    if (!target || !target->external || m_lastSubmittedValue == UINT64_MAX) {
        return Fail("missing swapchain image or exhausted submit counter", ErrorCode::InvalidState);
    }
    // Recycle a maintenance1 fence only after its last signal. Doing this
    // after validating image/token epoch leaves stale-generation calls side-effect free.
    if (p.UsesPresentFences() && p.chain.pending[i]) {
        auto waited = p.Status(vkWaitForFences(p.device, 1, &p.chain.presented[i], VK_TRUE, kTimeout),
                               "previous present");
        if (waited.IsErr()) {
            return waited;
        }
        waited = p.Status(vkResetFences(p.device, 1, &p.chain.presented[i]), "reset present fence");
        if (waited.IsErr()) {
            return waited;
        }
        p.chain.pending[i] = false;
        p.retire.OnActivePresentFenceSignaled(i);
    }
    auto r = DeviceBase::Present(h, image, token);
    if (r.IsErr()) {
        return r;
    }
    // Validate the public token before emitting any extra commands. Only
    // Present knows which submit was last. As for Readback, track the private
    // queue operation in the same monotonically increasing completion stream.
    const ResourceState logical = target->state;
    VkCommandBuffer finish{};
    r = p.Begin(finish);
    if (r.IsOk()) {
        r = p.Use(finish, *target, {PipelineStage::None, AccessFlags::None, ResourceLayout::Present});
    }
    if (r.IsOk()) {
        r = p.Send(finish, m_lastSubmittedValue + 1, true);
    }
    if (r.IsErr()) {
        // DeviceBase consumed the image, so a failed final submit invalidates
        // this chain. Never present an unsignalled semaphore or reuse the image.
        p.retire.OnPresentSubmitFailed();
        p.obsolete = true;
        p.current = {};
        p.presentValue = 0;
        p.currentRendered = false;
        return r;
    }
    target->beforePresent = logical;
    m_lastSubmittedToken = {++m_lastSubmittedValue, m_epoch};
    p.retireAfter = p.retire.retireAfter;
    auto pi = Info<VkPresentInfoKHR>(VK_STRUCTURE_TYPE_PRESENT_INFO_KHR);
    VkSwapchainPresentFenceInfoEXT fence{};
    if (p.UsesPresentFences()) {
        fence.sType = VK_STRUCTURE_TYPE_SWAPCHAIN_PRESENT_FENCE_INFO_EXT;
        fence.swapchainCount = 1;
        fence.pFences = &p.chain.presented[i];
        pi.pNext = &fence;
    }
    pi.waitSemaphoreCount = 1;
    pi.pWaitSemaphores = &p.chain.ready[i];
    pi.swapchainCount = 1;
    pi.pSwapchains = &p.chain.handle;
    pi.pImageIndices = &i;
    VkResult result = vkQueuePresentKHR(p.queue, &pi);
    p.current = {};
    p.presentValue = 0;
    p.currentRendered = false;
#if defined(__ANDROID__)
    constexpr bool kIsAndroidPresent = true;
#else
    constexpr bool kIsAndroidPresent = false;
#endif
    PresentOutcome outcome = PresentOutcome::AllocationFailed;
    if (result == VK_SUCCESS) {
        outcome = PresentOutcome::Success;
    } else if (result == VK_SUBOPTIMAL_KHR) {
        outcome = PresentOutcome::Suboptimal;
    } else if (result == VK_ERROR_OUT_OF_DATE_KHR) {
        outcome = PresentOutcome::OutOfDate;
    } else if (result == VK_ERROR_SURFACE_LOST_KHR) {
        outcome = PresentOutcome::SurfaceLost;
    } else if (result == VK_ERROR_DEVICE_LOST) {
        outcome = PresentOutcome::DeviceLost;
    }
    p.retire.OnPresentResult(i, outcome, kIsAndroidPresent);
    p.chain.pending[i] = p.retire.active.pending[i];
    p.chain.presentedOk[i] = p.retire.active.presentedOk[i];
    p.obsolete = p.retire.obsolete;
    if (result == VK_SUCCESS || result == VK_SUBOPTIMAL_KHR) {
        ++p.log.presents;
        return Ok();
    }
    return p.Status(result, "present");
}
#endif // NOVA_VULKAN_SWAPCHAIN_POLICY_ONLY
