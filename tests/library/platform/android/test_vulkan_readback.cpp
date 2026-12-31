// CPU harness. Include the unmodified backend in this translation unit so the
// existing VulkanProbe friend can supply a device without loading a driver.
#define VK_NO_PROTOTYPES 1
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <vk_mem_alloc.h>

namespace {
unsigned checks = 0;
unsigned failures = 0;
const char* scenario = "";

bool Check(bool condition, const char* text, int line) {
    ++checks;
    if (!condition) {
        fprintf(stderr, "Vulkan readback %s at %d failed %s\n", scenario, line, text);
        ++failures;
    }
    return condition;
}
#define NOVA_CHECK(expr) Check(static_cast<bool>(expr), #expr, __LINE__)

// Any unimplemented Vulkan entry point that becomes reachable fails the test.
// Use Vulkan's own PFN types for the ABI. No loader or GPU is linked.
template <class T> struct Stub;
template <class R, class... A> struct Stub<R(VKAPI_PTR*)(A...)> {
    [[noreturn]] static R VKAPI_CALL Unexpected(A...) {
        NOVA_CHECK(false);
        abort();
    }
    static void VKAPI_CALL Ignore(A...) {}
};
#define NOVA_FORBID(fn) constexpr PFN_##fn fn = Stub<PFN_##fn>::Unexpected
#define NOVA_IGNORE(fn) constexpr PFN_##fn fn = Stub<PFN_##fn>::Ignore
NOVA_FORBID(vkAllocateCommandBuffers);
NOVA_FORBID(vkAllocateDescriptorSets);
NOVA_FORBID(vkAllocateMemory);
NOVA_FORBID(vkBindBufferMemory);
NOVA_FORBID(vkCmdBindDescriptorSets);
NOVA_FORBID(vkCmdBindIndexBuffer);
NOVA_FORBID(vkCmdBindPipeline);
NOVA_FORBID(vkCmdBindVertexBuffers);
NOVA_FORBID(vkCmdCopyBuffer);
NOVA_FORBID(vkCmdCopyBufferToImage);
NOVA_FORBID(vkCmdDispatch);
NOVA_FORBID(vkCmdDraw);
NOVA_FORBID(vkCmdDrawIndexed);
NOVA_FORBID(vkCmdPushConstants);
NOVA_FORBID(vkCmdResetQueryPool);
NOVA_FORBID(vkCmdWriteTimestamp);
NOVA_FORBID(vkCreateBuffer);
NOVA_FORBID(vkCreateCommandPool);
NOVA_FORBID(vkCreateComputePipelines);
NOVA_FORBID(vkCreateDescriptorPool);
NOVA_FORBID(vkCreateDescriptorSetLayout);
NOVA_FORBID(vkCreateDevice);
NOVA_FORBID(vkCreateGraphicsPipelines);
NOVA_FORBID(vkCreateInstance);
NOVA_FORBID(vkCreatePipelineLayout);
NOVA_FORBID(vkCreateQueryPool);
NOVA_FORBID(vkCreateSampler);
NOVA_FORBID(vkCreateShaderModule);
NOVA_FORBID(vkEnumeratePhysicalDevices);
NOVA_FORBID(vkFlushMappedMemoryRanges);
NOVA_FORBID(vkFreeDescriptorSets);
NOVA_FORBID(vkGetBufferMemoryRequirements);
NOVA_FORBID(vkGetDeviceQueue);
NOVA_FORBID(vkGetInstanceProcAddr);
NOVA_FORBID(vkGetPhysicalDeviceMemoryProperties);
NOVA_FORBID(vkGetPhysicalDeviceProperties);
NOVA_FORBID(vkGetPhysicalDeviceQueueFamilyProperties);
NOVA_FORBID(vkGetQueryPoolResults);
NOVA_FORBID(vkInvalidateMappedMemoryRanges);
NOVA_FORBID(vkMapMemory);
NOVA_FORBID(vkUnmapMemory);
NOVA_FORBID(vkUpdateDescriptorSets);
NOVA_IGNORE(vkCmdBeginRenderPass);
NOVA_IGNORE(vkCmdBeginRendering);
NOVA_IGNORE(vkCmdEndRendering);
NOVA_IGNORE(vkCmdEndRenderPass);
NOVA_IGNORE(vkCmdSetScissor);
NOVA_IGNORE(vkCmdSetViewport);
NOVA_IGNORE(vkDestroyBuffer);
NOVA_IGNORE(vkDestroyCommandPool);
NOVA_IGNORE(vkDestroyDescriptorPool);
NOVA_IGNORE(vkDestroyDescriptorSetLayout);
NOVA_IGNORE(vkDestroyDevice);
NOVA_IGNORE(vkDestroyFence);
NOVA_IGNORE(vkDestroyFramebuffer);
NOVA_IGNORE(vkDestroyImageView);
NOVA_IGNORE(vkDestroyInstance);
NOVA_IGNORE(vkDestroyPipeline);
NOVA_IGNORE(vkDestroyPipelineLayout);
NOVA_IGNORE(vkDestroyQueryPool);
NOVA_IGNORE(vkDestroyRenderPass);
NOVA_IGNORE(vkDestroySampler);
NOVA_IGNORE(vkDestroySemaphore);
NOVA_IGNORE(vkDestroyShaderModule);
NOVA_IGNORE(vkDestroySurfaceKHR);
NOVA_IGNORE(vkDestroySwapchainKHR);
NOVA_IGNORE(vkFreeMemory);
#undef NOVA_IGNORE
#undef NOVA_FORBID

constexpr uint32_t kWidth = 5;
constexpr uint32_t kHeight = 3;
constexpr uint32_t kBytes = kWidth * kHeight * 4;
constexpr VkImageUsageFlags kAttachment = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
constexpr VkImageUsageFlags kCopy = VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
constexpr VkImageLayout kColorLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
constexpr VkImageLayout kReadLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
enum class Fault { None, Allocation, Begin, Submit, Wait, Invalidate, CreateChain, AcquireBusy };
struct Storage {
    uint64_t submitted;
    unsigned char data[kBytes];
};
struct Trace {
    VkExtent2D extent{kWidth, kHeight};
    bool presentFence = false;
    bool surfaceCopy = true;
    bool formatCopy = true;
    VkImageUsageFlags requested = 0;
    VkBool32 clipped = VK_TRUE;
    VkImage images[2]{};
    VkImage copied{};
    VkImage lastBarrier{};
    VkSemaphore acquired{};
    VkSemaphore ready{};
    VkSemaphore timeline{};
    Storage* pending = nullptr;
    unsigned index = 0;
    unsigned allocated = 0;
    unsigned destroyed = 0;
    unsigned barriers = 0;
    unsigned hostReads = 0;
    unsigned restores = 0;
    unsigned presents = 0;
    unsigned waitAcquire = 0;
    unsigned blockingWaits = 0;
    unsigned nonblockingAcquires = 0;
    unsigned signalReady = 0;
    unsigned copies = 0;
    uint64_t submitted = 0;
    uint64_t completed = 0;
    Fault fault = Fault::None;
};
Trace trace;
uintptr_t nextHandle = 16;
template <class T> T NextHandle() {
    return reinterpret_cast<T>(++nextHandle);
}

VkResult VKAPI_CALL vkGetPhysicalDeviceSurfaceSupportKHR(VkPhysicalDevice, uint32_t, VkSurfaceKHR, VkBool32* yes) {
    *yes = VK_TRUE;
    return VK_SUCCESS;
}
VkResult VKAPI_CALL vkGetPhysicalDeviceSurfaceCapabilitiesKHR(VkPhysicalDevice, VkSurfaceKHR,
                                                              VkSurfaceCapabilitiesKHR* p) {
    p->supportedUsageFlags = kAttachment | (trace.surfaceCopy ? kCopy : 0u);
    p->supportedCompositeAlpha = VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR;
    p->supportedTransforms = VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR;
    p->currentTransform = VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR;
    p->minImageCount = p->maxImageCount = 2;
    p->minImageExtent = {1, 1};
    p->maxImageExtent = {512, 512};
    p->currentExtent = trace.extent;
    return VK_SUCCESS;
}
VkResult VKAPI_CALL vkGetPhysicalDeviceSurfaceFormatsKHR(VkPhysicalDevice, VkSurfaceKHR, uint32_t* n,
                                                         VkSurfaceFormatKHR* p) {
    *n = 1;
    if (p) {
        *p = {VK_FORMAT_R8G8B8A8_UNORM, VK_COLOR_SPACE_SRGB_NONLINEAR_KHR};
    }
    return VK_SUCCESS;
}
VkResult VKAPI_CALL vkGetPhysicalDeviceSurfacePresentModesKHR(VkPhysicalDevice, VkSurfaceKHR, uint32_t* n,
                                                              VkPresentModeKHR* p) {
    *n = 1;
    if (p) {
        *p = VK_PRESENT_MODE_FIFO_KHR;
    }
    return VK_SUCCESS;
}
void VKAPI_CALL vkGetPhysicalDeviceFormatProperties(VkPhysicalDevice, VkFormat, VkFormatProperties* p) {
    p->optimalTilingFeatures = VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BIT;
    if (trace.formatCopy) {
        p->optimalTilingFeatures |= VK_FORMAT_FEATURE_TRANSFER_SRC_BIT;
    }
}
VkResult VKAPI_CALL vkGetPhysicalDeviceImageFormatProperties(VkPhysicalDevice, VkFormat, VkImageType, VkImageTiling,
                                                             VkImageUsageFlags, VkImageCreateFlags,
                                                             VkImageFormatProperties*) {
    return VK_SUCCESS;
}
VkResult VKAPI_CALL vkCreateSwapchainKHR(VkDevice, const VkSwapchainCreateInfoKHR* ci, const VkAllocationCallbacks*,
                                         VkSwapchainKHR* chain) {
    if (trace.fault == Fault::CreateChain) {
        NOVA_CHECK(ci->oldSwapchain != VK_NULL_HANDLE);
        return VK_ERROR_OUT_OF_HOST_MEMORY;
    }
    trace.requested = ci->imageUsage;
    trace.clipped = ci->clipped;
    *chain = NextHandle<VkSwapchainKHR>();
    return VK_SUCCESS;
}
VkResult VKAPI_CALL vkGetSwapchainImagesKHR(VkDevice, VkSwapchainKHR, uint32_t* n, VkImage* images) {
    if (!NOVA_CHECK(images && *n >= 2)) {
        return VK_INCOMPLETE;
    }
    *n = 2;
    for (unsigned i = 0; i < 2; ++i) {
        images[i] = trace.images[i] = NextHandle<VkImage>();
    }
    return VK_SUCCESS;
}
VkResult VKAPI_CALL vkAcquireNextImageKHR(VkDevice, VkSwapchainKHR, uint64_t timeout, VkSemaphore sem, VkFence,
                                          uint32_t* i) {
    if (!timeout) {
        ++trace.nonblockingAcquires;
    }
    if (trace.fault == Fault::AcquireBusy) {
        return VK_NOT_READY;
    }
    trace.acquired = sem;
    *i = trace.index;
    return VK_SUCCESS;
}
template <class Info, class T> VkResult VKAPI_CALL Create(VkDevice, const Info*, const VkAllocationCallbacks*, T* out) {
    *out = NextHandle<T>();
    return VK_SUCCESS;
}
constexpr PFN_vkCreateImageView vkCreateImageView = Create;
constexpr PFN_vkCreateFramebuffer vkCreateFramebuffer = Create;
constexpr PFN_vkCreateRenderPass vkCreateRenderPass = Create;
constexpr PFN_vkCreateFence vkCreateFence = Create;
constexpr PFN_vkCreateSemaphore vkCreateSemaphore = Create;

VkResult VKAPI_CALL vkResetCommandBuffer(VkCommandBuffer, VkCommandBufferResetFlags) {
    trace.pending = nullptr;
    return VK_SUCCESS;
}
VkResult VKAPI_CALL vkBeginCommandBuffer(VkCommandBuffer, const VkCommandBufferBeginInfo*) {
    return trace.fault == Fault::Begin ? VK_ERROR_OUT_OF_HOST_MEMORY : VK_SUCCESS;
}
VkResult VKAPI_CALL vkEndCommandBuffer(VkCommandBuffer) {
    return VK_SUCCESS;
}
VkResult VKAPI_CALL vkResetFences(VkDevice, uint32_t, const VkFence*) {
    return VK_SUCCESS;
}
VkResult VKAPI_CALL vkGetFenceStatus(VkDevice, VkFence) {
    if (trace.fault == Fault::Wait) {
        return VK_NOT_READY;
    }
    trace.completed = trace.submitted;
    return VK_SUCCESS;
}
VkResult VKAPI_CALL vkDeviceWaitIdle(VkDevice) {
    ++trace.blockingWaits;
    trace.completed = trace.submitted;
    return VK_SUCCESS;
}

template <class Image, class Buffer>
void Barriers(uint32_t imageCount, const Image* images, uint32_t bufferCount, const Buffer* buffers) {
    for (uint32_t i = 0; i < imageCount; ++i) {
        const auto& barrier = images[i];
        if (barrier.newLayout == kReadLayout) {
            NOVA_CHECK(barrier.oldLayout == kColorLayout || barrier.oldLayout == kReadLayout);
            NOVA_CHECK((barrier.dstAccessMask & VK_ACCESS_TRANSFER_READ_BIT) != 0);
            ++trace.barriers;
            trace.lastBarrier = barrier.image;
        }
        if (barrier.oldLayout == kReadLayout && barrier.newLayout == kColorLayout) {
            NOVA_CHECK(barrier.image == trace.copied);
            NOVA_CHECK((barrier.srcAccessMask & VK_ACCESS_TRANSFER_READ_BIT) != 0);
            NOVA_CHECK((barrier.dstAccessMask & VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT) != 0);
            ++trace.restores;
        }
    }
    for (uint32_t i = 0; i < bufferCount; ++i) {
        if (buffers[i].dstAccessMask & VK_ACCESS_MEMORY_READ_BIT) {
            NOVA_CHECK((buffers[i].srcAccessMask & VK_ACCESS_TRANSFER_WRITE_BIT) != 0);
            ++trace.hostReads;
        }
    }
}
void VKAPI_CALL vkCmdPipelineBarrier(VkCommandBuffer, VkPipelineStageFlags, VkPipelineStageFlags, VkDependencyFlags,
                                     uint32_t, const VkMemoryBarrier*, uint32_t nb, const VkBufferMemoryBarrier* b,
                                     uint32_t ni, const VkImageMemoryBarrier* i) {
    Barriers(ni, i, nb, b);
}
void VKAPI_CALL vkCmdPipelineBarrier2(VkCommandBuffer, const VkDependencyInfo* dependency) {
    Barriers(dependency->imageMemoryBarrierCount, dependency->pImageMemoryBarriers,
             dependency->bufferMemoryBarrierCount, dependency->pBufferMemoryBarriers);
}
void VKAPI_CALL vkCmdCopyImageToBuffer(VkCommandBuffer, VkImage source, VkImageLayout layout, VkBuffer dst, uint32_t n,
                                       const VkBufferImageCopy* copy) {
    NOVA_CHECK(n == 1 && source && dst && source == trace.lastBarrier && layout == kReadLayout);
    NOVA_CHECK(copy->imageSubresource.aspectMask == VK_IMAGE_ASPECT_COLOR_BIT &&
               copy->imageSubresource.layerCount == 1 && !copy->imageSubresource.baseArrayLayer &&
               !copy->imageSubresource.mipLevel);
    NOVA_CHECK(copy->imageExtent.width == trace.extent.width && copy->imageExtent.height == trace.extent.height &&
               copy->imageExtent.depth == 1 && !copy->bufferRowLength && !copy->bufferImageHeight &&
               !copy->bufferOffset && !copy->imageOffset.x && !copy->imageOffset.y && !copy->imageOffset.z);
    trace.copied = source;
    ++trace.copies;
    trace.pending = reinterpret_cast<Storage*>(dst);
}
VkResult Dispatch(VkSemaphore wait, uint64_t waitValue, VkSemaphore ready) {
    if (trace.fault == Fault::Submit) {
        return VK_ERROR_OUT_OF_DEVICE_MEMORY;
    }
    if (wait) {
        if (wait == trace.timeline) {
            NOVA_CHECK(waitValue == trace.submitted);
        } else {
            NOVA_CHECK(trace.acquired == wait);
            ++trace.waitAcquire;
            trace.acquired = VK_NULL_HANDLE;
        }
    }
    if (ready) {
        NOVA_CHECK(!trace.ready && !trace.acquired);
        trace.ready = ready;
        ++trace.signalReady;
    }
    ++trace.submitted;
    if (trace.pending) {
        trace.pending->submitted = trace.submitted;
        // Distinct per-submit bytes detect stale data on a repeated read.
        for (uint32_t i = 0; i < kBytes; ++i) {
            trace.pending->data[i] = static_cast<unsigned char>(trace.submitted + i);
        }
        trace.pending = nullptr;
    }
    return VK_SUCCESS;
}
VkResult VKAPI_CALL vkQueueSubmit(VkQueue, uint32_t n, const VkSubmitInfo* p, VkFence fence) {
    NOVA_CHECK(n == 1 && p->commandBufferCount == 1 && fence && !trace.timeline);
    NOVA_CHECK(p->waitSemaphoreCount <= 1 && p->signalSemaphoreCount <= 1);
    return Dispatch(p->waitSemaphoreCount ? p->pWaitSemaphores[0] : VK_NULL_HANDLE, 0,
                    p->signalSemaphoreCount ? p->pSignalSemaphores[0] : VK_NULL_HANDLE);
}
VkResult VKAPI_CALL vkQueueSubmit2(VkQueue, uint32_t n, const VkSubmitInfo2* p, VkFence fence) {
    NOVA_CHECK(n == 1 && p->commandBufferInfoCount == 1 && !fence && trace.timeline);
    NOVA_CHECK(p->waitSemaphoreInfoCount <= 1 && p->signalSemaphoreInfoCount >= 1 && p->signalSemaphoreInfoCount <= 2);
    NOVA_CHECK(p->pSignalSemaphoreInfos[0].semaphore == trace.timeline &&
               p->pSignalSemaphoreInfos[0].value == trace.submitted + 1);
    const bool wait = p->waitSemaphoreInfoCount != 0;
    const bool ready = p->signalSemaphoreInfoCount == 2;
    if (ready) {
        NOVA_CHECK(wait && p->pWaitSemaphoreInfos[0].semaphore == trace.timeline);
    }
    return Dispatch(wait ? p->pWaitSemaphoreInfos[0].semaphore : VK_NULL_HANDLE,
                    wait ? p->pWaitSemaphoreInfos[0].value : 0,
                    ready ? p->pSignalSemaphoreInfos[1].semaphore : VK_NULL_HANDLE);
}
VkResult VKAPI_CALL vkQueuePresentKHR(VkQueue, const VkPresentInfoKHR* p) {
    NOVA_CHECK((p->pNext != nullptr) == trace.presentFence);
    NOVA_CHECK(p->swapchainCount == 1 && p->pImageIndices[0] == trace.index);
    NOVA_CHECK(p->waitSemaphoreCount == 1 && trace.ready && p->pWaitSemaphores[0] == trace.ready);
    trace.ready = VK_NULL_HANDLE;
    ++trace.presents;
    return VK_SUCCESS;
}
VkResult VKAPI_CALL vkWaitForFences(VkDevice, uint32_t n, const VkFence*, VkBool32 all, uint64_t) {
    ++trace.blockingWaits;
    NOVA_CHECK(n > 0 && all == VK_TRUE);
    if (trace.fault == Fault::Wait) {
        return VK_TIMEOUT;
    }
    trace.completed = trace.submitted;
    return VK_SUCCESS;
}
VkResult VKAPI_CALL vkWaitSemaphores(VkDevice, const VkSemaphoreWaitInfo* p, uint64_t) {
    ++trace.blockingWaits;
    NOVA_CHECK(p->semaphoreCount == 1 && p->pSemaphores[0] == trace.timeline && p->pValues[0] <= trace.submitted);
    if (trace.fault == Fault::Wait) {
        return VK_TIMEOUT;
    }
    trace.completed = p->pValues[0];
    return VK_SUCCESS;
}
VkResult VKAPI_CALL vkGetSemaphoreCounterValue(VkDevice, VkSemaphore, uint64_t* value) {
    *value = trace.completed;
    return VK_SUCCESS;
}
} // namespace

void VMA_CALL_POST vmaCalculateStatistics(VmaAllocator, VmaTotalStatistics* result) {
    *result = {};
    result->total.statistics.allocationCount = trace.allocated - trace.destroyed;
}
void VMA_CALL_POST vmaDestroyAllocator(VmaAllocator) {}
void VMA_CALL_POST vmaGetAllocationMemoryProperties(VmaAllocator, VmaAllocation, VkMemoryPropertyFlags*) {
    NOVA_CHECK(false);
}
VkResult VMA_CALL_POST vmaCreateBuffer(VmaAllocator, const VkBufferCreateInfo* buffer,
                                       const VmaAllocationCreateInfo* alloc, VkBuffer* out, VmaAllocation* memory,
                                       VmaAllocationInfo*) {
    NOVA_CHECK(buffer->size == kBytes && (buffer->usage & VK_BUFFER_USAGE_TRANSFER_DST_BIT) != 0);
    NOVA_CHECK((alloc->requiredFlags & VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT) != 0);
    if (trace.fault == Fault::Allocation) {
        return VK_ERROR_OUT_OF_HOST_MEMORY;
    }
    void* storage = calloc(1, sizeof(Storage));
    if (!storage) {
        return VK_ERROR_OUT_OF_HOST_MEMORY;
    }
    *out = static_cast<VkBuffer>(storage);
    *memory = static_cast<VmaAllocation>(storage);
    ++trace.allocated;
    return VK_SUCCESS;
}
void VMA_CALL_POST vmaDestroyBuffer(VmaAllocator, VkBuffer buffer, VmaAllocation memory) {
    NOVA_CHECK(reinterpret_cast<VmaAllocation>(buffer) == memory);
    NOVA_CHECK(reinterpret_cast<Storage*>(memory)->submitted <= trace.completed);
    free(memory);
    ++trace.destroyed;
}
VkResult VMA_CALL_POST vmaCreateImage(VmaAllocator, const VkImageCreateInfo*, const VmaAllocationCreateInfo*,
                                      VkImage* image, VmaAllocation* allocation, VmaAllocationInfo*) {
    *image = NextHandle<VkImage>();
    *allocation = NextHandle<VmaAllocation>();
    return VK_SUCCESS;
}
void VMA_CALL_POST vmaDestroyImage(VmaAllocator, VkImage, VmaAllocation) {}
VkResult VMA_CALL_POST vmaInvalidateAllocation(VmaAllocator, VmaAllocation, VkDeviceSize offset, VkDeviceSize size) {
    NOVA_CHECK(offset == 0 && size == VK_WHOLE_SIZE && trace.completed == trace.submitted);
    return trace.fault == Fault::Invalidate ? VK_ERROR_OUT_OF_HOST_MEMORY : VK_SUCCESS;
}
void VMA_CALL_POST vmaGetAllocationInfo(VmaAllocator, VmaAllocation allocation, VmaAllocationInfo* out) {
    NOVA_CHECK(trace.completed == trace.submitted && trace.fault == Fault::None);
    out->pMappedData = reinterpret_cast<Storage*>(allocation)->data;
}

#ifdef _MSC_VER
#pragma warning(push)
// Existing Android-only Vulkan VFX functions use two local names that also occur as Impl members.
#pragma warning(disable : 4458)
#endif
#include "vulkan_device.cpp"
#ifdef _MSC_VER
#pragma warning(pop)
#endif

#include "commands/command_encoder.hpp"

namespace nova::rhi {
namespace {
enum class Mode { Classic, Modern, Enhanced };
struct TestSurface final : ISurface {
    SurfaceState state = SurfaceState::Active;
    Extent2D Extent() const noexcept override {
        return {trace.extent.width, trace.extent.height};
    }
    SurfaceState State() const noexcept override {
        return state;
    }
    Format PreferredFormat() const noexcept override {
        return Format::RGBA8Unorm;
    }
    void Recover() noexcept override {
        state = SurfaceState::Active;
    }
};
} // namespace

struct VulkanProbe {
    static void Attach(VulkanDevice& device, VulkanDiagnostics& diagnostics, ISurface& surface, Mode mode) {
        // Replace only instance/physical-device creation. Use the real object tables,
        // command encoder, submission, WSI policy, memory retirement and shutdown.
        using Driver = VulkanDevice::Impl;
        void* storage = device.m_allocator.AllocateRaw(sizeof(Driver), alignof(Driver));
        if (!NOVA_CHECK(storage && device.m_frontEndReady && !device.m_impl)) {
            abort();
        }
        auto& p = *new (storage) Driver{device, diagnostics, surface};
        device.m_impl = &p;
        device.m_initialized = true;
        p.device = NextHandle<VkDevice>();
        p.queue = NextHandle<VkQueue>();
        p.allocator = NextHandle<VmaAllocator>();
        const bool modern = mode != Mode::Classic;
        p.enhanced = modern;
        p.presentFences = diagnostics.startup.enhanced = trace.presentFence = mode == Mode::Enhanced;
        if (modern) {
            p.timeline = trace.timeline = NextHandle<VkSemaphore>();
            p.queueSubmit2 = vkQueueSubmit2;
            p.waitSemaphores = vkWaitSemaphores;
            p.semaphoreValue = vkGetSemaphoreCounterValue;
            p.pipelineBarrier2 = vkCmdPipelineBarrier2;
            p.beginRendering = vkCmdBeginRendering;
            p.endRendering = vkCmdEndRendering;
        }
        for (auto& frame : p.frames) {
            frame.cmd = NextHandle<VkCommandBuffer>();
            frame.acquired = NextHandle<VkSemaphore>();
            if (!modern) {
                frame.fence = NextHandle<VkFence>();
            }
        }
        p.retire.BeginDeviceGeneration(device.GetEpoch(), p.SyncMode());
    }
    static auto& Driver(VulkanDevice& device) {
        return *device.m_impl;
    }
    static void Invalidate(VulkanDevice& device, TextureViewHandle view) {
        device.InvalidateTextureViewTarget(view);
    }
    static bool Invalidated(VulkanDevice& device, TextureHandle texture) {
        return device.IsResourceContentsInvalidated(ResourceKind::Texture, texture.value);
    }
    static void LimitRetirements(VulkanDevice& device) {
        NOVA_CHECK(device.PendingDeferredCount() == 0);
        NOVA_CHECK(device.m_deferred.Initialize(device.m_allocator, 1).IsOk());
    }
    static void SetSubmitted(VulkanDevice& device, u64 value) {
        device.m_lastSubmittedValue = value;
    }
};

namespace {
struct Case {
    TestSurface surface{};
    VulkanDiagnostics diagnostics{};
    VulkanDevice device;
    SwapchainHandle swap{};
    SwapchainImage image{};
    SubmissionToken ticket{};
    u8 pixels[kBytes]{};

    Case(HeapAllocator& heap, Mode mode) : device(heap.Context()) {
        VulkanProbe::Attach(device, diagnostics, surface, mode);
        SwapchainDesc desc{};
        desc.surface = &surface;
        desc.format = surface.PreferredFormat();
        const auto created = device.CreateSwapchain(desc);
        if (!NOVA_CHECK(created.IsOk())) {
            abort();
        }
        swap = created.Value();
    }

    void Acquire(u32 index) {
        trace.index = index;
        const auto acquired = device.AcquireNextImage(swap);
        if (!NOVA_CHECK(acquired.IsOk())) {
            abort();
        }
        image = acquired.Value();
        NOVA_CHECK(image.valid && image.imageIndex == index && image.epoch == device.GetEpoch());
    }

    Result<SubmissionToken> Submit(TextureViewHandle view, StoreOp store = StoreOp::Store) {
        CommandEncoder encoder;
        CommandEncoderDescriptor settings{};
        settings.arenaCapacityBytes = 8192;
        if (!NOVA_CHECK(encoder.Initialize(device, device.GetAllocatorContext(), settings).IsOk())) {
            abort();
        }
        if (view.IsValid()) {
            RenderPassColorAttachment color{};
            color.view = view;
            color.loadOp = LoadOp::Clear;
            color.storeOp = store;
            RenderPassDesc pass{};
            pass.colorAttachments = {&color, 1};
            if (!NOVA_CHECK(encoder.BeginRenderPass(pass).IsOk() && encoder.EndRenderPass().IsOk())) {
                abort();
            }
        }
        auto commands = encoder.Finish();
        if (!NOVA_CHECK(commands.IsOk())) {
            abort();
        }
        return device.Submit(commands.Value());
    }

    void Draw() {
        const auto result = Submit(image.view);
        if (!NOVA_CHECK(result.IsOk())) {
            fprintf(stderr, "draw failure code %u\n", unsigned(result.Code()));
            abort();
        }
        ticket = result.Value();
        NOVA_CHECK(ticket.value == trace.submitted && ticket.epoch == device.GetEpoch());
    }

    Result<void> Read() {
        return device.Readback(image.texture, {pixels, kBytes});
    }

    void Present() {
        const u32 before = trace.presents;
        NOVA_CHECK(device.Present(swap, image, ticket).IsOk());
        NOVA_CHECK(trace.presents == before + 1);
        NOVA_CHECK(trace.signalReady == trace.presents && trace.waitAcquire == trace.presents);
        NOVA_CHECK(!VulkanProbe::Driver(device).current.valid);
    }
};

void Rejected(Case& c, TextureHandle source, size_t size = kBytes) {
    auto& p = VulkanProbe::Driver(c.device);
    const u64 publicTicket = p.presentValue;
    const u64 previous = trace.submitted;
    const u32 allocations = trace.allocated;
    const u32 copies = trace.copies;
    memset(c.pixels, 0xa5, kBytes);
    NOVA_CHECK(c.device.Readback(source, {c.pixels, size}).IsErr());
    NOVA_CHECK(trace.copies == copies && trace.allocated == allocations && trace.submitted == previous);
    NOVA_CHECK(p.presentValue == publicTicket);
    for (u8 pixel : c.pixels) {
        if (pixel != 0xa5) {
            NOVA_CHECK(pixel == 0xa5);
            break;
        }
    }
}

void VerifyBytes(Case& c) {
    for (u32 i = 0; i < kBytes; ++i) {
        if (c.pixels[i] != static_cast<u8>(trace.submitted + i)) {
            NOVA_CHECK(c.pixels[i] == static_cast<u8>(trace.submitted + i));
            return;
        }
    }
    NOVA_CHECK(trace.completed == trace.submitted);
}

void RoundTrip(Case& c) {
    NOVA_CHECK(trace.requested == (kCopy | kAttachment) && trace.clipped == VK_FALSE);
    c.Acquire(0);
    Rejected(c, c.image.texture);
    c.Draw();
    auto& p = VulkanProbe::Driver(c.device);
    auto& src = *p.Find(ResourceKind::Texture, c.image.texture.value);
    const ResourceState state = src.state;
    NOVA_CHECK(state.layout == ResourceLayout::ColorAttachment && src.valid);
    Rejected(c, c.image.texture, kBytes - 1);
    NOVA_CHECK(c.device.Readback(c.image.texture, {}).IsErr());
    for (u32 i = 1; i <= 2; ++i) {
        if (!NOVA_CHECK(c.Read().IsOk())) {
            // Keep exercising the original present token on the unfixed backend.
            break;
        }
        VerifyBytes(c);
        NOVA_CHECK(trace.copied == trace.images[0] && trace.copies == i);
        NOVA_CHECK(trace.barriers == i && trace.hostReads == i && trace.restores == i);
        NOVA_CHECK(src.state.layout == state.layout && src.state.stages == state.stages &&
                   src.state.access == state.access && src.valid);
        NOVA_CHECK(p.current.valid && p.presentValue == c.ticket.value);
        NOVA_CHECK(trace.waitAcquire == 1 && !trace.signalReady && !trace.presents);
        const auto internal = c.device.LastSubmittedToken();
        NOVA_CHECK(internal.value == c.ticket.value + i && internal.epoch == c.ticket.epoch);
        NOVA_CHECK(c.device.CompletedSubmissionValue() == internal.value);
        NOVA_CHECK(c.device.Present(c.swap, c.image, internal).IsErr());
        NOVA_CHECK(trace.submitted == internal.value && !trace.presents);
    }
    c.Present();
    NOVA_CHECK(src.state.layout == ResourceLayout::Present && src.beforePresent.layout == state.layout);
    Rejected(c, c.image.texture);
}

void Reacquire(Case& c) {
    c.Acquire(0);
    c.Draw();
    const auto old = c.image;
    c.Present();
    c.Acquire(1);
    c.Draw();
    Rejected(c, old.texture);
    c.Present();

    c.Acquire(0);
    NOVA_CHECK(c.image.texture == old.texture);
    // The image has valid old contents. Neither a failed pass nor an upload-only
    // queue submission may turn it into this frame's draw.
    Rejected(c, old.texture);
    trace.fault = Fault::Submit;
    NOVA_CHECK(c.Submit(c.image.view).IsErr());
    trace.fault = Fault::None;
    NOVA_CHECK(c.Submit({}).IsOk());
    Rejected(c, old.texture);
    NOVA_CHECK(c.Submit(c.image.view, StoreOp::Discard).IsOk());
    Rejected(c, old.texture);
    c.Draw();
    NOVA_CHECK(c.Read().IsOk());
    c.Present();
}

void InvalidState(Case& c) {
    c.Acquire(1);
    c.Draw();
    auto& p = VulkanProbe::Driver(c.device);
    auto& src = *p.Find(ResourceKind::Texture, c.image.texture.value);
    const auto original = p.current;
    auto reject = [&]() { Rejected(c, c.image.texture); };
    ++p.current.epoch;
    reject();
    p.current = original;
    p.current.imageIndex = p.chain.count;
    reject();
    p.current = original;
    p.current.imageIndex = 0;
    reject();
    p.current = original;
    p.chain.retired = true;
    reject();
    p.chain.retired = false;
    const auto originalUsage = src.desc.usage;
    src.desc.usage = TextureUsage::ColorAttachment;
    reject();
    src.desc.usage = originalUsage;
    const auto originalFormat = src.desc.format;
    src.desc.format = Format::BGRA8Unorm;
    reject();
    src.desc.format = originalFormat;
    src.valid = false;
    reject();
    src.valid = true;
    const auto originalLayout = src.state.layout;
    src.state.layout = ResourceLayout::Present;
    reject();
    src.state.layout = originalLayout;
    p.presentValue = 0;
    reject();
    p.presentValue = c.ticket.value + 1;
    reject();
    p.presentValue = c.ticket.value;
    c.surface.state = SurfaceState::Lost;
    NOVA_CHECK(c.Read().Code() == ErrorCode::SurfaceLost);
    c.surface.Recover();
    VulkanProbe::SetSubmitted(c.device, UINT64_MAX - 1);
    NOVA_CHECK(c.Read().Code() == ErrorCode::OutOfCapacity);
    VulkanProbe::SetSubmitted(c.device, UINT64_MAX);
    reject();
    VulkanProbe::SetSubmitted(c.device, c.ticket.value);
    VulkanProbe::Invalidate(c.device, c.image.view);
    NOVA_CHECK(VulkanProbe::Invalidated(c.device, c.image.texture));
    reject();
    c.Draw();
    NOVA_CHECK(!VulkanProbe::Invalidated(c.device, c.image.texture));
    NOVA_CHECK(c.Read().IsOk());
    c.Present();
}

void MissingTransfer(Case& c) {
    NOVA_CHECK(trace.requested == kAttachment && trace.clipped == VK_TRUE);
    c.Acquire(1);
    c.Draw();
    NOVA_CHECK(c.Read().Code() == ErrorCode::UnsupportedPlatform);
    NOVA_CHECK(trace.copies == 0 && trace.allocated == 0 && trace.submitted == c.ticket.value);
    c.Present();
}

void Offscreen(Case& c) {
    TextureDesc desc{};
    desc.extent = {kWidth, kHeight, 1};
    desc.format = Format::RGBA8Unorm;
    desc.mipLevels = 1;
    desc.usage = TextureUsage::ColorAttachment | TextureUsage::CopySrc;
    const auto texture = c.device.CreateTexture(desc);
    if (!NOVA_CHECK(texture.IsOk())) {
        return;
    }
    const auto view = c.device.CreateTextureView(texture.Value(), {});
    if (!NOVA_CHECK(view.IsOk())) {
        return;
    }
    NOVA_CHECK(c.Submit(view.Value()).IsOk());
    NOVA_CHECK(c.device.Readback(texture.Value(), {c.pixels, kBytes}).IsOk());
    VerifyBytes(c);
    NOVA_CHECK(trace.copies == 1 && trace.waitAcquire == 0 && trace.signalReady == 0);
    c.Acquire(0);
    c.Draw();
    Rejected(c, texture.Value());
    c.Present();
    NOVA_CHECK(c.device.WaitIdle().IsOk());
    NOVA_CHECK(c.device.DestroyTextureView(view.Value()).IsOk());
    NOVA_CHECK(c.device.DestroyTexture(texture.Value()).IsOk());
}

void ResizeHeld(Case& c) {
    const auto waits = trace.blockingWaits;
    trace.fault = Fault::AcquireBusy;
    const auto busy = c.device.TryAcquireNextImage(c.swap, c.image);
    NOVA_CHECK(busy.IsOk() && !busy.Value() && !c.image.valid && !trace.acquired);
    trace.fault = Fault::None;
    const auto acquired = c.device.TryAcquireNextImage(c.swap, c.image);
    NOVA_CHECK(acquired.IsOk() && acquired.Value() && c.image.valid && trace.nonblockingAcquires == 2);
    const auto old = c.image;
    const u32 width = trace.extent.height;
    const u32 height = trace.extent.width;
    auto stale = old;
    stale.epoch++;
    NOVA_CHECK(c.device.TryReconfigureSwapchain(c.swap, width, height, stale).Code() == ErrorCode::InvalidHandle);
    NOVA_CHECK(c.device.TryReconfigureSwapchain(c.swap, width, height).IsErr());
    NOVA_CHECK(c.device.ReconfigureSwapchain(c.swap, width, height).IsErr());
    // Simulate an aborted frame, then a failed private submit while suspended.
    trace.fault = Fault::Submit;
    NOVA_CHECK(c.device.TryReconfigureSwapchain(c.swap, width, height, c.image).IsErr());
    NOVA_CHECK(c.image.valid && trace.acquired && !trace.submitted);
    trace.fault = Fault::None;
    const auto drain = c.device.TryReconfigureSwapchain(c.swap, width, height, c.image);
    NOVA_CHECK(drain.IsOk() && !drain.Value() && c.image.valid);
    NOVA_CHECK(trace.submitted == 1 && trace.waitAcquire == 1 && !trace.ready && !trace.presents);
    trace.fault = Fault::Wait;
    const auto pending = c.device.TryReconfigureSwapchain(c.swap, width, height, c.image);
    NOVA_CHECK(pending.IsOk() && !pending.Value() && c.image.valid && trace.submitted == 1);
    trace.completed = trace.submitted;
    trace.extent = {width, height};
    trace.fault = Fault::CreateChain;
    NOVA_CHECK(c.device.TryReconfigureSwapchain(c.swap, width, height, c.image).IsErr());
    NOVA_CHECK(c.image.valid && c.image.texture == old.texture && trace.waitAcquire == 1);
    NOVA_CHECK(c.device.TryAcquireNextImage(c.swap, c.image).IsErr());
    trace.fault = Fault::None;
    const auto replaced = c.device.TryReconfigureSwapchain(c.swap, width, height, c.image);
    NOVA_CHECK(replaced.IsOk() && replaced.Value() && !c.image.valid);
    NOVA_CHECK(trace.blockingWaits == waits && trace.waitAcquire == 1 && !trace.presents && !trace.signalReady);
    const auto next = c.device.TryAcquireNextImage(c.swap, c.image);
    NOVA_CHECK(next.IsOk() && next.Value() && c.image.valid && c.image.texture != old.texture);
    c.Draw();
    NOVA_CHECK(c.device.TryReconfigureSwapchain(c.swap, height, width, c.image).IsErr());
    NOVA_CHECK(c.device.Present(c.swap, old, c.ticket).IsErr());
    NOVA_CHECK(c.device.Present(c.swap, c.image, c.ticket).IsOk());
    NOVA_CHECK(trace.waitAcquire == 2 && trace.signalReady == 1 && trace.presents == 1);
}

void ResumeAfterCancelledResize(Case& c) {
    const auto waits = trace.blockingWaits;
    const auto acquired = c.device.TryAcquireNextImage(c.swap, c.image);
    NOVA_CHECK(acquired.IsOk() && acquired.Value() && c.image.valid);
    const auto held = c.image;
    // The window returns to its original size before the resize drain completes.
    // The next preflight must poll the existing image instead of acquiring again.
    const auto drain = c.device.TryReconfigureSwapchain(c.swap, trace.extent.height, trace.extent.width, c.image);
    NOVA_CHECK(drain.IsOk() && !drain.Value() && c.image.valid);
    trace.fault = Fault::Wait;
    const auto busy = c.device.TryAcquireNextImage(c.swap, c.image);
    NOVA_CHECK(busy.IsOk() && !busy.Value() && c.image.valid);
    trace.completed = trace.submitted;
    trace.fault = Fault::None;
    const auto resumed = c.device.TryAcquireNextImage(c.swap, c.image);
    NOVA_CHECK(resumed.IsOk() && resumed.Value() && c.image.texture == held.texture && c.image.view == held.view);
    NOVA_CHECK(trace.nonblockingAcquires == 1 && trace.blockingWaits == waits && trace.waitAcquire == 1);
    c.Draw();
    NOVA_CHECK(c.Read().IsOk());
    VerifyBytes(c);
    c.Present();
    NOVA_CHECK(trace.waitAcquire == 1 && trace.signalReady == 1 && trace.presents == 1);
}

void ResizeDuringPresentFence(Case& c) {
    c.Acquire(0);
    c.Draw();
    c.Present();
    c.image = {};
    trace.completed = trace.submitted;
    trace.fault = Fault::Wait;
    const auto waits = trace.blockingWaits;
    const auto first = c.device.TryAcquireNextImage(c.swap, c.image);
    NOVA_CHECK(first.IsOk() && !first.Value() && c.image.valid);
    const auto again = c.device.TryAcquireNextImage(c.swap, c.image);
    NOVA_CHECK(again.IsOk() && !again.Value() && trace.nonblockingAcquires == 1);
    trace.extent = {trace.extent.height, trace.extent.width};
    const auto drain = c.device.TryReconfigureSwapchain(c.swap, trace.extent.width, trace.extent.height, c.image);
    NOVA_CHECK(drain.IsOk() && !drain.Value() && trace.waitAcquire == 2);
    trace.completed = trace.submitted;
    const auto resized = c.device.TryReconfigureSwapchain(c.swap, trace.extent.width, trace.extent.height, c.image);
    NOVA_CHECK(resized.IsOk() && resized.Value() && !c.image.valid);
    NOVA_CHECK(trace.blockingWaits == waits && trace.signalReady == 1 && trace.presents == 1);
    NOVA_CHECK(VulkanProbe::Driver(c.device).retiredCount == 1);
    trace.fault = Fault::None;
    c.device.Poll();
    NOVA_CHECK(VulkanProbe::Driver(c.device).retiredCount == 0);
}

void Resize(Case& c) {
    c.Acquire(0);
    c.Draw();
    const auto old = c.image;
    const auto ticket = c.ticket;
    c.Present();
    for (unsigned i = 0; i < 2; ++i) {
        NOVA_CHECK(c.device.ReconfigureSwapchain(c.swap, 0, 0).IsOk());
        NOVA_CHECK(c.device.AcquireNextImage(c.swap).IsErr());
        trace.surfaceCopy = i != 0;
        trace.extent = {trace.extent.height, trace.extent.width};
        NOVA_CHECK(c.device.ReconfigureSwapchain(c.swap, trace.extent.width, trace.extent.height).IsOk());
        c.Acquire(0);
        NOVA_CHECK(c.image.texture != old.texture && c.image.view != old.view);
        c.Draw();
        Rejected(c, old.texture);
        NOVA_CHECK(c.device.Present(c.swap, old, c.ticket).IsErr());
        NOVA_CHECK(c.device.Present(c.swap, c.image, ticket).IsErr());
        if (trace.surfaceCopy) {
            NOVA_CHECK(trace.requested == (kAttachment | kCopy) && c.Read().IsOk());
            VerifyBytes(c);
        } else {
            NOVA_CHECK(trace.requested == kAttachment && c.Read().Code() == ErrorCode::UnsupportedPlatform);
        }
        c.Present();
    }
}

void FailedCopy(Case& c, Fault fault, bool pressure = false) {
    c.Acquire(0);
    c.Draw();
    if (pressure) {
        // Fill the real deletion queue before a copy that will time out.
        VulkanProbe::LimitRetirements(c.device);
        BufferDesc desc{};
        desc.size = kBytes;
        desc.usage = BufferUsage::CopyDst | BufferUsage::MapRead;
        desc.memory = MemoryType::GPUToCPU;
        for (u32 i = 0; i < 32 && !c.device.IsDeferredQueueBackpressured(100); ++i) {
            const auto buffer = c.device.CreateBuffer(desc);
            if (!NOVA_CHECK(buffer.IsOk() && c.device.DestroyBuffer(buffer.Value()).IsOk())) {
                return;
            }
        }
        NOVA_CHECK(c.device.IsDeferredQueueBackpressured(100));
    }
    trace.fault = fault;
    memset(c.pixels, 0x6b, kBytes);
    NOVA_CHECK(c.Read().IsErr());
    trace.fault = Fault::None;
    for (u8 v : c.pixels) {
        if (v != 0x6b) {
            NOVA_CHECK(v == 0x6b);
            break;
        }
    }
    const bool sent = fault == Fault::Wait || fault == Fault::Invalidate;
    NOVA_CHECK(trace.submitted == c.ticket.value + (sent ? 1u : 0u));
    NOVA_CHECK(c.device.LastSubmittedToken().value == trace.submitted);
    auto& p = VulkanProbe::Driver(c.device);
    NOVA_CHECK(p.current.valid && p.presentValue == c.ticket.value);
    NOVA_CHECK(p.Find(ResourceKind::Texture, c.image.texture.value)->state.layout == ResourceLayout::ColorAttachment);
    if (fault == Fault::Wait) {
        NOVA_CHECK(trace.completed < trace.submitted && trace.allocated > trace.destroyed);
    }
    NOVA_CHECK(c.device.WaitIdle().IsOk());
    if (pressure) {
        NOVA_CHECK(c.device.GetDeferredDeletionQueue().EnqueueRejectCount() > 0);
        NOVA_CHECK(c.device.PendingDeferredCount() == 0);
    }
    NOVA_CHECK(trace.allocated == trace.destroyed);
    NOVA_CHECK(c.Read().IsOk());
    VerifyBytes(c);
    c.Present();
}

template <class F> void Run(Mode mode, const char* name, F exercise, bool surface = true, bool format = true) {
    scenario = name;
    trace = {};
    trace.surfaceCopy = surface;
    trace.formatCopy = format;
    HeapAllocator heap;
    {
        Case c(heap, mode);
        exercise(c);
        NOVA_CHECK(c.device.WaitIdle().IsOk());
        NOVA_CHECK(c.device.DestroySwapchain(c.swap).IsOk());
    }
    NOVA_CHECK(trace.allocated == trace.destroyed && !trace.acquired && !trace.ready);
    NOVA_CHECK(heap.ActiveCount() == 0 && heap.InvalidDeallocationCount() == 0 &&
               heap.CrossContextDeallocationCount() == 0 && heap.FailureCount() == 0);
}

void Suite(Mode mode, const char* name) {
    const unsigned start = checks;
    Run(mode, "round_trip", RoundTrip);
    Run(mode, "reacquire", Reacquire);
    Run(mode, "state", InvalidState);
    Run(mode, "no_surface_transfer", MissingTransfer, false, true);
    Run(mode, "no_format_transfer", MissingTransfer, true, false);
    Run(mode, "offscreen", Offscreen);
    Run(mode, "resize", Resize);
    Run(mode, "resize_held", ResizeHeld);
    Run(mode, "cancel_resize_held", ResumeAfterCancelledResize);
    if (mode == Mode::Enhanced) {
        Run(mode, "resize_during_present_fence", ResizeDuringPresentFence);
    }
    Run(mode, "allocation", [](Case& c) { FailedCopy(c, Fault::Allocation); });
    Run(mode, "begin", [](Case& c) { FailedCopy(c, Fault::Begin); });
    Run(mode, "submit", [](Case& c) { FailedCopy(c, Fault::Submit); });
    Run(mode, "wait", [](Case& c) { FailedCopy(c, Fault::Wait); });
    Run(mode, "wait_full_queue", [](Case& c) { FailedCopy(c, Fault::Wait, true); });
    Run(mode, "invalidate", [](Case& c) { FailedCopy(c, Fault::Invalidate); });
    printf("vulkan_readback mode=%s checks=%u failures=%u\n", name, checks - start, failures);
}
} // namespace
} // namespace nova::rhi

int main() {
    using namespace nova::rhi;
    Suite(Mode::Classic, "classic");
    Suite(Mode::Modern, "modern");
    Suite(Mode::Enhanced, "enhanced");
    return failures ? 1 : 0;
}
