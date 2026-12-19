// Included in vulkan_device.cpp inside nova::rhi. One render thread, one surface.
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
    retireAfter = 0;
}

void VulkanDevice::Impl::ReplaceChain(const Chain& replacement) {
    // MakeChain reserves room before it can retire the previous handle.
    // A second resize before reacquisition extends the same history.
    if (HasPendingPresent(chain)) {
        retiredChains[retiredCount++] = chain;
    } else {
        Drop(chain);
    }
    chain = replacement;
    retireAfter = 0;
}

Result<void> VulkanDevice::Impl::WaitPresents() {
    if (!enhanced) {
        // Drawing completion alone says nothing about the final WSI wait.
        // The tracked submission also waited on a reacquired *presented*
        // image of the successor chain. Only that proof can drain history.
        if (retireAfter && owner.m_completedValue >= retireAfter) {
            DropRetired();
        }
        return Ok();
    }
    for (u32 i = 0; i < chain.count; ++i) {
        if (chain.pending[i]) {
            auto r = Status(vkWaitForFences(device, 1, &chain.presented[i], VK_TRUE, kTimeout), "present fence");
            if (r.IsErr()) {
                return r;
            }
            r = Status(vkResetFences(device, 1, &chain.presented[i]), "reset completed present fence");
            if (r.IsErr()) {
                return r;
            }
            chain.pending[i] = false;
        }
    }
    return Ok();
}

Result<void> VulkanDevice::Impl::MakeChain(Chain& c, Format format, u32 desired, Extent2D size, bool useVsync) {
    if (surfaceLost || surface.State() == SurfaceState::Lost) {
        return Fail("lost surface", ErrorCode::SurfaceLost);
    }
    if (retiredCount >= kImages && HasPendingPresent(chain)) {
        return Fail("pending swapchain retirement limit", ErrorCode::OutOfCapacity);
    }
    VkSurfaceCapabilitiesKHR caps{};
    auto r = Status(vkGetPhysicalDeviceSurfaceCapabilitiesKHR(gpu, nativeSurface, &caps), "surface capabilities");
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
    c.extent = caps.currentExtent.width == UINT32_MAX ? VkExtent2D{size.width, size.height} : caps.currentExtent;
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
    ci.clipped = VK_TRUE;
    ci.compositeAlpha =
        VkCompositeAlphaFlagBitsKHR(caps.supportedCompositeAlpha & (~caps.supportedCompositeAlpha + 1u));
    // A replacement attempt retires oldSwapchain even when creation fails.
    // A retry must not supply that retired handle a second time.
    ci.oldSwapchain = chain.retired ? VK_NULL_HANDLE : chain.handle;
    chain.retired = chain.handle != VK_NULL_HANDLE;
    if (chain.handle) {
        obsolete = true;
    }
    r = Status(vkCreateSwapchainKHR(device, &ci, nullptr, &c.handle), "swapchain");
    if (r.IsErr()) {
        return r;
    }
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
        if (enhanced) {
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
        if (!HasPendingPresent(m_impl->chain)) {
            m_impl->Drop(m_impl->chain);
        }
        m_impl->swapchain = {};
    }
    return r;
}
Result<void> VulkanDevice::ReconfigureSwapchain(SwapchainHandle h, u32 width, u32 height) {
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
    if (s->acquired) {
        return Fail("present image before resize");
    }
    if (!width || !height) {
        p.paused = true;
        return Ok();
    }
    r = WaitIdle();
    if (r.IsErr()) {
        return r;
    }
    Chain next{};
    r = p.MakeChain(next, s->format, p.chain.count, {width, height}, p.vsync);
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
    p.obsolete = p.paused = false;
    p.log.imageCount = next.count;
    p.log.views = u32(s->views.Size());
    return Ok();
}
Result<SwapchainImage> VulkanDevice::AcquireNextImage(SwapchainHandle h) {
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
        return Fail<SwapchainImage>("surface lost", ErrorCode::SurfaceLost);
    }
    auto size = p.surface.Extent();
    if (p.paused || p.obsolete || s->acquired || p.surface.State() != SurfaceState::Active ||
        size.width != s->extent.width || size.height != s->extent.height) {
        return Fail<SwapchainImage>("acquire paused or obsolete");
    }
    Frame& f = p.frames[p.slot];
    r = p.Wait(f.submitted);
    if (r.IsErr()) {
        return Result<SwapchainImage>::Failure(r.GetError());
    }
    if (p.retireAfter && m_completedValue >= p.retireAfter) {
        p.DropRetired();
    }
    u32 i = 0;
    VkResult acquired = p.failAcquire
                            ? VK_ERROR_OUT_OF_DATE_KHR
                            : vkAcquireNextImageKHR(p.device, p.chain.handle, kTimeout, f.acquired, VK_NULL_HANDLE, &i);
    p.failAcquire = false;
    // Android can report suboptimal continuously during compositor rotation.
    // Continue until a SurfaceView change or OUT_OF_DATE invalidates the chain.
#if !defined(__ANDROID__)
    if (acquired == VK_SUBOPTIMAL_KHR) {
        p.obsolete = true;
    }
#endif
    if (acquired != VK_SUCCESS && acquired != VK_SUBOPTIMAL_KHR) {
        return Result<SwapchainImage>::Failure(p.Status(acquired, "acquire").GetError());
    }
    // Both submit paths wait on f.acquired before signalling ready[i].
    // Frame-slot completion protects f.acquired; only reacquiring image i
    // and consuming its wait protects the corresponding ready semaphore.
    s->acquired = true;
    s->acquiredIndex = i;
    p.current = {s->textures.Data()[i], s->views.Data()[i], i, m_epoch, true};
    return Result<SwapchainImage>::Success(p.current);
}
Result<void> VulkanDevice::Present(SwapchainHandle h, const SwapchainImage& image, SubmissionToken token) {
    if (IsLost()) {
        return Fail("device lost", ErrorCode::DeviceLost);
    }
    if (!m_impl || !m_impl->presentValue || m_impl->presentValue != token.value) {
        return Fail("present needs current submit");
    }
    Impl& p = *m_impl;
    const u32 i = image.imageIndex;
    if (!p.current.valid || i != p.current.imageIndex || i >= p.chain.count) {
        return Fail("present image does not match acquire", ErrorCode::InvalidHandle);
    }
    auto* target = p.Find(ResourceKind::Texture, p.current.texture.value);
    if (!target || !target->external || m_lastSubmittedValue == UINT64_MAX) {
        return Fail("missing swapchain image or exhausted submit counter", ErrorCode::InvalidState);
    }
    // Recycle a maintenance1 fence only after its last signal. Doing this
    // here leaves a retryable acquisition and submission on timeout.
    if (p.enhanced && p.chain.pending[i]) {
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
        p.obsolete = true;
        p.current = {};
        p.presentValue = 0;
        return r;
    }
    target->beforePresent = logical;
    m_lastSubmittedToken = {++m_lastSubmittedValue, m_epoch};
    if (!p.enhanced && p.retiredCount && !p.retireAfter && p.chain.pending[i]) {
        // The next completed submit for this re-acquired image proves that
        // a presentation on the replacement chain has finished.
        p.retireAfter = token.value;
    }
    auto pi = Info<VkPresentInfoKHR>(VK_STRUCTURE_TYPE_PRESENT_INFO_KHR);
    VkSwapchainPresentFenceInfoEXT fence{};
    if (p.enhanced) {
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
    if (result == VK_SUCCESS || result == VK_SUBOPTIMAL_KHR) {
        p.chain.pending[i] = true;
        ++p.log.presents;
#if !defined(__ANDROID__)
        if (result == VK_SUBOPTIMAL_KHR) {
            p.obsolete = true;
        }
#endif
        return Ok();
    }
    p.obsolete = true;
    // WSI may reject the presentation yet still enqueue the semaphore wait.
    // Allocation failure, in contrast, does not enqueue any operations.
    if (result == VK_ERROR_OUT_OF_DATE_KHR || result == VK_ERROR_SURFACE_LOST_KHR) {
        p.chain.pending[i] = true;
    }
    return p.Status(result, "present");
}
