#include "vulkan_device.hpp"

#include "resources/format.hpp"
#include "sequence/array.hpp"
#include "sync/barrier_compiler.hpp"

#if defined(__ANDROID__)
#define VK_USE_PLATFORM_ANDROID_KHR 1
#include <android/native_window.h>
#endif
#include <math.h>
#include <new>
#include <stdio.h>
#include <stdlib.h>
#include <time.h>
#include <vk_mem_alloc.h>
#include <vulkan/vulkan.h>
#if defined(__ANDROID__)
#include <vulkan/vulkan_android.h>
#endif

namespace nova::rhi {
namespace {
constexpr u64 kTimeout = 5000000000ull;
constexpr u32 kFrames = 2;
constexpr u32 kImages = 8;
constexpr u32 kBindings = kDefaultMaxBindingsPerBindGroup;

template <class T> T Info(VkStructureType type) {
    T result{};
    result.sType = type;
    return result;
}
template <class T = void> Result<T> Fail(const char* msg, ErrorCode code = ErrorCode::InvalidState, u32 index = 0) {
    return Result<T>::Failure({code, StringView("RHI.Vulkan"), StringView(msg), index});
}
Result<void> Ok() {
    return Result<void>::Success();
}
VKAPI_ATTR VkBool32 VKAPI_CALL Debug(VkDebugUtilsMessageSeverityFlagBitsEXT severity, VkDebugUtilsMessageTypeFlagsEXT,
                                     const VkDebugUtilsMessengerCallbackDataEXT* data, void* user) {
    auto& log = *static_cast<VulkanDiagnostics*>(user);
    if (severity & VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT) {
        ++log.errors;
    } else {
        ++log.warnings;
    }
    const char* id = data->pMessageIdName ? data->pMessageIdName : "";
    if (!strcmp(id, "SYNC-HAZARD-WRITE-AFTER-WRITE")) {
        ++log.hazards;
    }
    fprintf(stderr, "%s %s\n", id, data->pMessage);
    return VK_FALSE;
}
template <class T> T ConvertProc(PFN_vkVoidFunction p) {
    T result{};
    static_assert(sizeof(result) == sizeof(p));
    memcpy(&result, &p, sizeof(p));
    return result;
}
template <class T> T Proc(VkInstance instance, const char* name) {
    return ConvertProc<T>(vkGetInstanceProcAddr(instance, name));
}
template <class T> bool PrepareList(Array<T>& list, u32 count) {
    list.Clear();
    // A non-null data pointer keeps a zero-size second query in fill mode.
    if (!list.Reserve(count ? count : 1u)) {
        return false;
    }
    for (u32 i = 0; i < count; ++i) {
        if (!list.TryEmplaceBack()) {
            return false;
        }
    }
    return true;
}
bool Supports(const VkExtensionProperties* properties, u32 count, const char* name) {
    for (u32 i = 0; i < count; ++i) {
        if (!strcmp(properties[i].extensionName, name)) {
            return true;
        }
    }
    return false;
}
VkFormat Native(Format format) {
    constexpr VkFormat formats[] = {VK_FORMAT_UNDEFINED,
                                    VK_FORMAT_R8_UNORM,
                                    VK_FORMAT_R8G8_UNORM,
                                    VK_FORMAT_R8G8B8A8_UNORM,
                                    VK_FORMAT_R8G8B8A8_SRGB,
                                    VK_FORMAT_B8G8R8A8_UNORM,
                                    VK_FORMAT_B8G8R8A8_SRGB,
                                    VK_FORMAT_R16_SFLOAT,
                                    VK_FORMAT_R16G16_SFLOAT,
                                    VK_FORMAT_R16G16B16A16_SFLOAT,
                                    VK_FORMAT_R32_SFLOAT,
                                    VK_FORMAT_R32_UINT,
                                    VK_FORMAT_A2B10G10R10_UNORM_PACK32,
                                    VK_FORMAT_B10G11R11_UFLOAT_PACK32,
                                    VK_FORMAT_D16_UNORM,
                                    VK_FORMAT_D24_UNORM_S8_UINT,
                                    VK_FORMAT_D32_SFLOAT};
    return u32(format) < sizeof(formats) / sizeof(*formats) ? formats[u32(format)] : VK_FORMAT_UNDEFINED;
}
// One acquired image can span several submissions, including uploads
// before the first draw. The presentation semaphore has a single producer.
struct FrameSubmit {
    bool waitAcquire;
    bool signalReady;
};
constexpr FrameSubmit FrameSync(bool acquired, u64 previous, bool finishing) {
    return {acquired && previous == 0, acquired && finishing};
}
constexpr bool RestoreAcquired(ResourceLayout native, ResourceLayout previous) {
    return native == ResourceLayout::Present && previous != ResourceLayout::Undefined &&
           previous != ResourceLayout::Present;
}
#include "test_vulkan_frame.inc"

// TD-021: Per-buffer in-flight byte-range fence tracking so WriteBuffer only
// waits when the flush-aligned write range overlaps an uncompleted GPU access.
struct ByteRange {
    u64 start = 0;
    u64 end = 0; // exclusive
};

constexpr ByteRange AlignRangeToAtom(u64 offset, u64 size, u64 limit, u64 atom) noexcept {
    if (size == 0u || offset >= limit) {
        return {offset, offset};
    }
    const u64 writeEnd = size > limit - offset ? limit : (offset + size);
    if (atom <= 1u) {
        return {offset, writeEnd};
    }
    const u64 alignedStart = (offset / atom) * atom;
    const u64 rem = writeEnd % atom;
    u64 alignedEnd = writeEnd;
    if (rem != 0u) {
        const u64 pad = atom - rem;
        alignedEnd = pad > limit - writeEnd ? limit : (writeEnd + pad);
    }
    return {alignedStart, alignedEnd};
}

constexpr bool RangesOverlap(u64 aStart, u64 aEnd, u64 bStart, u64 bEnd) noexcept {
    return aStart < aEnd && bStart < bEnd && aStart < bEnd && bStart < aEnd;
}

struct BufferInFlightRange {
    u64 bufferRaw = 0;
    u64 start = 0;
    u64 end = 0; // exclusive; UINT64_MAX means to end of buffer
    u64 submitValue = 0;
    bool isWrite = false;
};

struct BufferWriteSyncQuery {
    u64 requiredSubmit = 0;
    bool hasOtherInFlight = false;
    bool hasOtherGpuWrite = false;
};

struct BufferSyncTracker {
    static constexpr u32 kMaxRanges = 256u;

    BufferInFlightRange entries[kMaxRanges]{};
    u32 count = 0;

    constexpr void Prune(u64 completedValue) noexcept {
        u32 out = 0;
        for (u32 i = 0; i < count; ++i) {
            if (entries[i].submitValue > completedValue) {
                if (out != i) {
                    entries[out] = entries[i];
                }
                ++out;
            }
        }
        for (u32 i = out; i < count; ++i) {
            entries[i] = BufferInFlightRange{};
        }
        count = out;
    }

    constexpr void ForgetBuffer(u64 bufferRaw) noexcept {
        if (!bufferRaw) {
            return;
        }
        u32 out = 0;
        for (u32 i = 0; i < count; ++i) {
            if (entries[i].bufferRaw != bufferRaw) {
                if (out != i) {
                    entries[out] = entries[i];
                }
                ++out;
            }
        }
        for (u32 i = out; i < count; ++i) {
            entries[i] = BufferInFlightRange{};
        }
        count = out;
    }

    constexpr bool HasSubmissionRange(u64 bufferRaw, u64 submitValue) const noexcept {
        for (u32 i = 0; i < count; ++i) {
            if (entries[i].bufferRaw == bufferRaw && entries[i].submitValue == submitValue) {
                return true;
            }
        }
        return false;
    }

    constexpr void RecordRange(u64 bufferRaw, u64 offset, u64 sizeBytes, u64 submitValue, bool isWrite,
                               u64& overflowSubmit, bool& overflowWrite, u64 completedValue) noexcept {
        if (!bufferRaw || submitValue <= completedValue) {
            return;
        }
        const u64 start = offset;
        const u64 end =
            (sizeBytes == 0u || sizeBytes > UINT64_MAX - offset) ? UINT64_MAX : (offset + sizeBytes);
        if (start >= end) {
            return;
        }
        for (u32 i = 0; i < count; ++i) {
            BufferInFlightRange& e = entries[i];
            if (e.bufferRaw != bufferRaw || e.submitValue <= completedValue) {
                continue;
            }
            if (e.submitValue == submitValue && e.start <= end && start <= e.end) {
                if (start < e.start) {
                    e.start = start;
                }
                if (end > e.end) {
                    e.end = end;
                }
                e.isWrite = e.isWrite || isWrite;
                return;
            }
            if (e.start == start && e.end == end) {
                if (submitValue > e.submitValue) {
                    e.submitValue = submitValue;
                }
                e.isWrite = e.isWrite || isWrite;
                return;
            }
            if (e.start <= start && e.end >= end && e.submitValue >= submitValue && (e.isWrite || !isWrite)) {
                return;
            }
        }
        if (count >= kMaxRanges) {
            Prune(completedValue);
        }
        if (count >= kMaxRanges) {
            if (submitValue > overflowSubmit) {
                overflowSubmit = submitValue;
            }
            overflowWrite = overflowWrite || isWrite;
            return;
        }
        entries[count++] = BufferInFlightRange{bufferRaw, start, end, submitValue, isWrite};
    }

    constexpr BufferWriteSyncQuery QueryWrite(u64 bufferRaw, u64 offset, u64 sizeBytes, u64 limit, u64 atom,
                                              u64 overflowSubmit, bool overflowWrite,
                                              u64 completedValue) const noexcept {
        BufferWriteSyncQuery out{};
        if (!bufferRaw || sizeBytes == 0u) {
            return out;
        }
        const ByteRange aligned = AlignRangeToAtom(offset, sizeBytes, limit, atom);
        if (overflowSubmit > completedValue) {
            out.requiredSubmit = overflowSubmit;
            out.hasOtherInFlight = true;
            out.hasOtherGpuWrite = overflowWrite;
        }
        for (u32 i = 0; i < count; ++i) {
            const BufferInFlightRange& e = entries[i];
            if (e.bufferRaw != bufferRaw || e.submitValue <= completedValue) {
                continue;
            }
            if (RangesOverlap(aligned.start, aligned.end, e.start, e.end)) {
                if (e.submitValue > out.requiredSubmit) {
                    out.requiredSubmit = e.submitValue;
                }
            } else {
                out.hasOtherInFlight = true;
                out.hasOtherGpuWrite = out.hasOtherGpuWrite || e.isWrite;
            }
        }
        return out;
    }

    constexpr bool HasActiveInFlight(u64 bufferRaw, u64 overflowSubmit, u64 completedValue) const noexcept {
        if (overflowSubmit > completedValue) {
            return true;
        }
        for (u32 i = 0; i < count; ++i) {
            if (entries[i].bufferRaw == bufferRaw && entries[i].submitValue > completedValue) {
                return true;
            }
        }
        return false;
    }
};

constexpr bool TestBufferSyncTracker() {
    BufferSyncTracker tracker{};
    u64 overflowA = 0;
    u64 overflowB = 0;
    bool overflowWriteA = false;
    bool overflowWriteB = false;

    // Submit 1 reads buffer A [0, 32); submit 2 writes buffer A [256, 320).
    tracker.RecordRange(101u, 0u, 32u, 1u, false, overflowA, overflowWriteA, 0u);
    tracker.RecordRange(101u, 256u, 64u, 2u, true, overflowA, overflowWriteA, 0u);

    // 1. Independent idle buffer B never stalls on A's in-flight submits.
    const auto idleB = tracker.QueryWrite(202u, 0u, 64u, 512u, 64u, overflowB, overflowWriteB, 0u);
    if (idleB.requiredSubmit != 0u || idleB.hasOtherInFlight) {
        return false;
    }
    // 2. Disjoint range [64, 128) on A (outside 64B atom of [0, 32) and [256, 320)) does not stall.
    const auto disjointA = tracker.QueryWrite(101u, 64u, 64u, 512u, 64u, overflowA, overflowWriteA, 0u);
    if (disjointA.requiredSubmit != 0u || !disjointA.hasOtherInFlight || !disjointA.hasOtherGpuWrite) {
        return false;
    }
    // 3. Sub-atom neighbor [32, 64) shares 64B flush atom [0, 64) with [0, 32) -> must wait on submit 1 only.
    const auto atomOverlapA = tracker.QueryWrite(101u, 32u, 32u, 512u, 64u, overflowA, overflowWriteA, 0u);
    if (atomOverlapA.requiredSubmit != 1u || !atomOverlapA.hasOtherInFlight) {
        return false;
    }
    // 4. Direct overlap with submit 2 [256, 320) waits on submit 2.
    const auto overlap2 = tracker.QueryWrite(101u, 300u, 16u, 512u, 64u, overflowA, overflowWriteA, 0u);
    if (overlap2.requiredSubmit != 2u) {
        return false;
    }
    // 5. Once completedValue reaches 1, [0, 64) no longer stalls, while [256, 320) still waits on 2.
    tracker.Prune(1u);
    if (tracker.QueryWrite(101u, 0u, 32u, 512u, 64u, overflowA, overflowWriteA, 1u).requiredSubmit != 0u ||
        tracker.QueryWrite(101u, 256u, 64u, 512u, 64u, overflowA, overflowWriteA, 1u).requiredSubmit != 2u) {
        return false;
    }
    // 6. Whole-buffer usage (sizeBytes == 0) from offset 128 overlaps [128, 192) but not [0, 64).
    tracker.RecordRange(202u, 128u, 0u, 3u, false, overflowB, overflowWriteB, 1u);
    if (tracker.QueryWrite(202u, 0u, 64u, 512u, 64u, overflowB, overflowWriteB, 1u).requiredSubmit != 0u ||
        tracker.QueryWrite(202u, 128u, 64u, 512u, 64u, overflowB, overflowWriteB, 1u).requiredSubmit != 3u) {
        return false;
    }
    // 7. Overflow isolation: >256 ranges on buffer A spill only to A; idle buffer B stays zero-wait.
    BufferSyncTracker ov{};
    u64 ovA = 0u;
    u64 ovB = 0u;
    bool ovWriteA = false;
    bool ovWriteB = false;
    for (u32 i = 0; i < BufferSyncTracker::kMaxRanges + 8u; ++i) {
        ov.RecordRange(101u, static_cast<u64>(i) * 256u, 64u, 10u + (i & 1u), false, ovA, ovWriteA, 0u);
    }
    if (ovA != 11u || ovB != 0u ||
        ov.QueryWrite(101u, 900000u, 64u, 1000000u, 64u, ovA, ovWriteA, 0u).requiredSubmit != 11u ||
        ov.QueryWrite(202u, 0u, 64u, 512u, 64u, ovB, ovWriteB, 0u).requiredSubmit != 0u) {
        return false;
    }
    // 8. Non-coherent atom clamp at end of allocation avoids u64 overflow.
    const ByteRange clamped = AlignRangeToAtom(96u, 32u, 112u, 64u);
    if (clamped.start != 64u || clamped.end != 112u) {
        return false;
    }
    // 9. ForgetBuffer clears destroyed buffer entries cleanly.
    tracker.ForgetBuffer(101u);
    if (tracker.QueryWrite(101u, 256u, 64u, 512u, 64u, 0u, false, 1u).requiredSubmit != 0u) {
        return false;
    }
    return true;
}
static_assert(TestBufferSyncTracker());

struct LegacyPass;
struct Frame {
    LegacyPass* passes{};
    VkFence fence{};
    VkSemaphore acquired{};
    VkCommandBuffer cmd{};
    u64 submitted = 0;
};
void ReleaseLegacyPasses(VkDevice device, AllocatorContext allocator, Frame& frame);
struct Chain {
    u64 chainId = 0;
    VkSwapchainKHR handle{};
    VkImage images[kImages]{};
    VkSemaphore ready[kImages]{};
    VkFence presented[kImages]{};
    bool pending[kImages]{};
    bool presentedOk[kImages]{};
    bool retired = false;
    bool transferSource = false;
    u32 count = 0;
    u32 importing = 0;
    VkExtent2D extent{};
    Format format{};
};
struct LiveVfxTarget {
    VulkanVfxDesc desc{};
    VkFramebuffer framebuffer{};
    bool retiring = false;
    bool queued = false;
    VkDescriptorPool pool{};
    VkDescriptorSet set{};
    VkBuffer history{};
    VmaAllocation memory{};
    u32 page = 0;
    u32 lastStep = UINT32_MAX;
};
struct LiveVfxShared {
    VkDescriptorSetLayout binding{};
    VkPipelineLayout layout{};
    VkDescriptorPool pool{};
    VkDescriptorSet set{};
    VkRenderPass pass{};
    VkPipeline simulate{};
    VkPipeline draw{};
    VkPipeline historySimulate{};
    VkPipeline historyDraw{};
    VkBuffer transforms{};
    VmaAllocation memory{};
};
struct Object {
    ResourceKind kind{};
    u64 raw = 0;
    VmaAllocation allocation{};
    VkBuffer buffer{};
    VkImage image{};
    VkImageView view{};
    LiveVfxTarget* burst = nullptr;
    VkShaderModule shader{};
    VkSampler sampler{};
    VkDescriptorSetLayout layout{};
    VkDescriptorSet set{};
    VkPipelineLayout pipelineLayout{};
    VkPipeline pipeline{};
    PipelineKey128 key{};
    VkFormat colors[4]{};
    VkFormat depth{};
    u32 count = 0;
    Object* texture = nullptr;
    NormalizedTextureDesc desc{};
    bool external = false;
    bool valid = false;
    bool nextValid = false;
    bool stencilValid = false;
    bool nextStencilValid = false;
    bool sampledUpload = false;
    bool nextSampledUpload = false;
    u32 uploadedRows = 0;
    u32 nextUploadedRows = 0;
    u64 overflowSubmit = 0;
    bool overflowWrite = false;
    ResourceState state{};
    ResourceState beforePresent{};
    ResourceState next{};
    char entry[128]{};
};
// NVSH Spirv13 also applies to direct RHI modules, which can bypass
// the offline package reader. SPIR-V reserves the top and bottom bytes.
constexpr bool PortableSpirv(u32 version) noexcept {
    return (version & 0xffff00ffu) == 0x00010000u && version <= 0x00010300u;
}
static_assert(PortableSpirv(0x00010000u) && PortableSpirv(0x00010300u));
static_assert(!PortableSpirv(0x00010400u) && !PortableSpirv(0x00010301u) && !PortableSpirv(0x01010300u));

VkFormat NativeVertexFormat(VertexFormat format) noexcept {
    switch (format) {
        case VertexFormat::Float32: return VK_FORMAT_R32_SFLOAT;
        case VertexFormat::Float32x2: return VK_FORMAT_R32G32_SFLOAT;
        case VertexFormat::Float32x3: return VK_FORMAT_R32G32B32_SFLOAT;
        case VertexFormat::Float32x4: return VK_FORMAT_R32G32B32A32_SFLOAT;
        case VertexFormat::Uint8x4: return VK_FORMAT_R8G8B8A8_UINT;
        case VertexFormat::Uint16x2: return VK_FORMAT_R16G16_UINT;
        case VertexFormat::Uint16x4: return VK_FORMAT_R16G16B16A16_UINT;
        case VertexFormat::Uint32: return VK_FORMAT_R32_UINT;
        case VertexFormat::Unorm8x4: return VK_FORMAT_R8G8B8A8_UNORM;
    }
    return VK_FORMAT_UNDEFINED;
}
VkImageAspectFlags Aspect(Format f) {
    if (IsStencilFormat(f)) {
        return VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT;
    }
    return IsDepthFormat(f) ? VK_IMAGE_ASPECT_DEPTH_BIT : VK_IMAGE_ASPECT_COLOR_BIT;
}
} // namespace

#define NOVA_VULKAN_SWAPCHAIN_POLICY_ONLY 1
#include "vulkan_swapchain.inc"
#undef NOVA_VULKAN_SWAPCHAIN_POLICY_ONLY

struct VulkanDevice::Impl {
    VulkanDevice& owner;
    VulkanDiagnostics& log;
    ISurface& surface;
    VkInstance instance{};
    VkDebugUtilsMessengerEXT debug{};
    VkSurfaceKHR nativeSurface{};
    VkPhysicalDevice gpu{};
    VkDevice device{};
    PFN_vkCmdBeginRendering beginRendering{};
    PFN_vkCmdEndRendering endRendering{};
    PFN_vkCmdPipelineBarrier2 pipelineBarrier2{};
    PFN_vkQueueSubmit2 queueSubmit2{};
    PFN_vkWaitSemaphores waitSemaphores{};
    PFN_vkGetSemaphoreCounterValue semaphoreValue{};
    VkQueue queue{};
    u32 family = UINT32_MAX;
    VmaAllocator allocator{};
    VkDescriptorPool pool{};
    u32 capacity = 0;
    u32 sets = 0;
    VkCommandPool commandPool{};
    bool enhanced = false;
    bool presentFences = true; // Effective only when enhanced is true; false enables RFC-0017 modern mode.
    VkSemaphore timeline{};
    Frame frames[kFrames]{};
    u32 slot = 0;
    Chain chain{};
    Chain retiredChains[kImages]{};
    u32 retiredCount = 0;
    u64 retireAfter = 0;
    u64 nextChainId = 0;
    u32 desiredImages = 0;
    SwapchainRetireState retire{};
    Chain* importing = nullptr;
    SwapchainHandle swapchain{};
    SwapchainImage current{};
    u64 presentValue = 0;
    bool currentRendered = false;
    bool paused = false;
    bool releasingChain = false;
    bool vsync = true;
    bool failAcquire = false;
    bool obsolete = false;
    bool surfaceLost = false;
    bool failAllocation = false;
    bool omitDependency = false;
    BufferSyncTracker bufferSync{};
    LiveVfxShared vfx{};
#if defined(NOVA_LIVE_VFX_PROBE)
    bool rejectHistory = false;
#endif
    bool retryVfxRetire = false;
    Object objects[512]{};

    Result<void> InitVfx();
    Result<void> PrepareHistory(LiveVfxTarget&);
    Result<void> CreateVfxStorage(VkDeviceSize, VkBuffer&, VmaAllocation&, VkDescriptorPool&, VkDescriptorSet&);
    void DropVfx();
    void ReapVfx();
    Object* FindVfx(u64 instance, u32 generation);

    [[nodiscard]] SwapchainSyncMode SyncMode() const noexcept {
        if (!enhanced) {
            return SwapchainSyncMode::Classic;
        }
        // Aligned with RFC-0017 split selection: Impl::enhanced indicates modern rendering/timeline,
        // while log.startup.enhanced is true only when VK_EXT_swapchain_maintenance1 present fences are active.
        return (presentFences && log.startup.enhanced) ? SwapchainSyncMode::Enhanced : SwapchainSyncMode::Modern;
    }
    [[nodiscard]] bool UsesTimelineSubmit() const noexcept { return ModeUsesTimeline(SyncMode()); }
    [[nodiscard]] bool UsesPresentFences() const noexcept { return ModeUsesPresentFences(SyncMode()); }

    Result<void> Status(VkResult value, const char* msg) {
        if (value == VK_SUCCESS) {
            return Ok();
        }
        if (value == VK_ERROR_DEVICE_LOST) {
            owner.MarkDeviceLost(ErrorCode::DeviceLost);
        }
        if (value == VK_ERROR_SURFACE_LOST_KHR) {
            surfaceLost = true;
            retire.surfaceLost = true;
        }
        if (value == VK_ERROR_OUT_OF_DATE_KHR) {
            obsolete = true;
            retire.obsolete = true;
        }
        ErrorCode code = ErrorCode::InternalError;
        if (value == VK_ERROR_DEVICE_LOST) {
            code = ErrorCode::DeviceLost;
        }
        if (value == VK_ERROR_SURFACE_LOST_KHR) {
            code = ErrorCode::SurfaceLost;
        }
        if (value == VK_ERROR_OUT_OF_DATE_KHR || value == VK_TIMEOUT) {
            code = ErrorCode::InvalidState;
        }
        if (value == VK_ERROR_OUT_OF_DEVICE_MEMORY || value == VK_ERROR_OUT_OF_HOST_MEMORY) {
            code = ErrorCode::OutOfMemory;
        }
        if (value == VK_ERROR_OUT_OF_POOL_MEMORY || value == VK_ERROR_FRAGMENTED_POOL) {
            code = ErrorCode::OutOfCapacity;
        }
        return Fail(msg, code, static_cast<u32>(value));
    }
    Object* Find(ResourceKind kind, u64 raw) {
        if (raw) {
            for (auto& o : objects) {
                if (o.raw == raw && o.kind == kind) {
                    return &o;
                }
            }
        }
        return nullptr;
    }
    void Stats() {
        VmaTotalStatistics stats{};
        vmaCalculateStatistics(allocator, &stats);
        log.allocations = stats.total.statistics.allocationCount;
        log.memoryBlocks = stats.total.statistics.blockCount;
    }
    void Release(Object& o) {
        if (o.burst) {
            vkDestroyDescriptorPool(device, o.burst->pool, nullptr);
            if (o.burst->history) {
                vmaDestroyBuffer(allocator, o.burst->history, o.burst->memory);
            }
            vkDestroyFramebuffer(device, o.burst->framebuffer, nullptr);
            o.burst->~LiveVfxTarget();
            owner.m_allocator.DeallocateRaw(o.burst, sizeof(LiveVfxTarget), alignof(LiveVfxTarget));
        }
        if (o.pipeline) {
            bool shared = false;
            for (auto& other : objects) {
                if (&other != &o && other.pipeline == o.pipeline) {
                    shared = true;
                }
            }
            if (!shared) {
                vkDestroyPipeline(device, o.pipeline, nullptr);
            }
        }
        if (o.set) {
            vkFreeDescriptorSets(device, pool, 1, &o.set);
            --sets;
        }
        if (o.pipelineLayout) {
            vkDestroyPipelineLayout(device, o.pipelineLayout, nullptr);
        }
        if (o.layout) {
            vkDestroyDescriptorSetLayout(device, o.layout, nullptr);
        }
        if (o.shader) {
            vkDestroyShaderModule(device, o.shader, nullptr);
        }
        if (o.sampler) {
            vkDestroySampler(device, o.sampler, nullptr);
        }
        if (o.view) {
            vkDestroyImageView(device, o.view, nullptr);
        }
        if (o.buffer) {
            bufferSync.ForgetBuffer(o.raw);
            vmaDestroyBuffer(allocator, o.buffer, o.allocation);
        }
        if (o.image && !o.external) {
            vmaDestroyImage(allocator, o.image, o.allocation);
        }
        if (o.allocation) {
            Stats();
        }
        o = Object{};
    }
    void Drop(Chain& c) {
        if (c.handle) {
            vkDestroySwapchainKHR(device, c.handle, nullptr);
        }
        for (u32 i = 0; i < kImages; ++i) {
            if (c.presented[i]) {
                vkDestroyFence(device, c.presented[i], nullptr);
            }
            if (c.ready[i]) {
                vkDestroySemaphore(device, c.ready[i], nullptr);
            }
        }
        c = Chain{};
    }
    void DropRetired();
    void DropRetiredAt(u32 index);
    Result<void> ReapRetired(bool waitFences);
    void ReplaceChain(const Chain& replacement);
    Result<void> WaitPresents();

    void PruneBufferSync() noexcept {
        const u64 completed = owner.m_completedValue;
        bufferSync.Prune(completed);
        for (auto& o : objects) {
            if (o.raw && o.overflowSubmit && o.overflowSubmit <= completed) {
                o.overflowSubmit = 0;
                o.overflowWrite = false;
            }
        }
    }
    void TrackSubmittedBuffers(const CommandBuffer& commands, u64 submitValue) noexcept {
        const u64 completed = owner.m_completedValue;
        const Span<const CommandUsageRecord> usages = commands.UsageSummary();
        for (size_t i = 0; i < usages.Size(); ++i) {
            const CommandUsageRecord& rec = usages[i];
            if (rec.kind != ResourceKind::Buffer) {
                continue;
            }
            if (Object* o = Find(ResourceKind::Buffer, rec.handle)) {
                bufferSync.RecordRange(o->raw, rec.offset, rec.sizeBytes, submitValue, rec.writes, o->overflowSubmit,
                                       o->overflowWrite, completed);
            }
        }
        const Span<const Barrier> barriers = commands.Barriers();
        for (size_t i = 0; i < barriers.Size(); ++i) {
            const Barrier& b = barriers[i];
            if (b.kind != ResourceKind::Buffer) {
                continue;
            }
            if (Object* o = Find(ResourceKind::Buffer, b.handle)) {
                const bool writes = AnyAccess(b.dstAccessMask & AllWriteAccess());
                if (b.bufferSize != 0u || writes || !bufferSync.HasSubmissionRange(o->raw, submitValue)) {
                    bufferSync.RecordRange(o->raw, b.bufferOffset, b.bufferSize, submitValue, writes,
                                           o->overflowSubmit, o->overflowWrite, completed);
                }
            }
        }
        const Span<const CommandReference> refs = commands.ReferencedHandles();
        for (size_t i = 0; i < refs.Size(); ++i) {
            const CommandReference& ref = refs[i];
            if (ref.kind == ResourceKind::Buffer) {
                if (Object* o = Find(ResourceKind::Buffer, ref.handle)) {
                    if (!bufferSync.HasSubmissionRange(o->raw, submitValue) && o->overflowSubmit < submitValue) {
                        bufferSync.RecordRange(o->raw, 0u, 0u, submitValue, false, o->overflowSubmit, o->overflowWrite,
                                               completed);
                    }
                }
            } else if (ref.kind == ResourceKind::BindGroup) {
                const auto entries = owner.GetBindGroupEntries(BindGroupHandle(ref.handle));
                if (entries.IsOk()) {
                    for (size_t j = 0; j < entries.Value()->Size(); ++j) {
                        const auto& res = entries.Value()->Data()[j].resource;
                        if (res.kind != BindGroupResource::Kind::Buffer) {
                            continue;
                        }
                        if (Object* o = Find(ResourceKind::Buffer, res.handle)) {
                            if (o->overflowSubmit < submitValue) {
                                const u64 size = res.size == UINT64_MAX ? 0u : res.size;
                                bufferSync.RecordRange(o->raw, res.offset, size, submitValue, false, o->overflowSubmit,
                                                       o->overflowWrite, completed);
                            }
                        }
                    }
                }
            }
        }
    }
    void CompleteLegacy(u64 value) {
        // All commands use one queue. A later submit fence covers prior work
        // on that queue, but does not establish presentation completion.
        for (auto& frame : frames) {
            if (frame.submitted && frame.submitted <= value) {
                ReleaseLegacyPasses(device, owner.m_allocator, frame);
                frame.submitted = 0;
            }
        }
        owner.SetCompletedSubmissionValue(value);
        PruneBufferSync();
    }
    Result<void> Wait(u64 value) {
        if (owner.IsLost()) {
            return Fail("device lost", ErrorCode::DeviceLost);
        }
        if (value <= owner.m_completedValue) {
            return Ok();
        }
        if (value > owner.m_lastSubmittedValue) {
            return Fail("unsubmitted value");
        }
        if (!UsesTimelineSubmit()) {
            VkFence waitFences[kFrames]{};
            u32 waitCount = 0;
            bool foundTarget = false;
            for (auto& frame : frames) {
                if (frame.submitted > owner.m_completedValue && frame.submitted <= value) {
                    waitFences[waitCount++] = frame.fence;
                    if (frame.submitted == value) {
                        foundTarget = true;
                    }
                }
            }
            if (!foundTarget || waitCount == 0u) {
                return Fail("missing submit fence");
            }
            auto result = Status(vkWaitForFences(device, waitCount, waitFences, VK_TRUE, kTimeout), "submit fence");
            if (result.IsOk()) {
                CompleteLegacy(value);
                (void)ReapRetired(false);
            }
            return result;
        }
        auto wait = Info<VkSemaphoreWaitInfo>(VK_STRUCTURE_TYPE_SEMAPHORE_WAIT_INFO);
        wait.semaphoreCount = 1;
        wait.pSemaphores = &timeline;
        wait.pValues = &value;
        ++log.timelineWaits;
        auto r = Status(waitSemaphores(device, &wait, kTimeout), "timeline wait");
        if (r.IsOk()) {
            owner.SetCompletedSubmissionValue(value);
            PruneBufferSync();
            (void)ReapRetired(false);
        }
        return r;
    }
    Result<void> Init(void* window, bool validation);
    Result<void> MakeChain(Chain& c, Format format, u32 desired, Extent2D size, bool vsync);
    Result<void> BuildPipeline(Object& o, const RenderPipelineDesc& desc, const RenderPipelineInfo& pipeline);
    Result<void> Barrier2(VkCommandBuffer cmd, const Barrier& barrier);
    Result<void> Use(VkCommandBuffer cmd, Object& o, ResourceState next);
    Result<void> Record(VkCommandBuffer cmd, const CommandBuffer& commands, bool& renderedCurrent);
    Result<void> EncodePass(VkCommandBuffer cmd, const CommandBeginRenderPassPayload& pass, CommandStreamReader reader);
    Result<void> Begin(VkCommandBuffer& cmd);
    enum class PresentTicket { Advance, Preserve };
    Result<void> Send(VkCommandBuffer cmd, u64 value, bool finishing, PresentTicket ticket = PresentTicket::Advance);
};

VulkanDevice::VulkanDevice(AllocatorContext a) noexcept : DeviceBase(a, {BackendType::Vulkan, DeviceTier::Tier0}, {}) {
    m_frontEndReady = m_initialized;
    m_initialized = false;
}
VulkanDevice::~VulkanDevice() {
    if (!m_impl) {
        return;
    }
    Impl& p = *m_impl;
    if (p.device) {
        if (!IsLost()) {
            (void)p.WaitPresents();
            (void)vkDeviceWaitIdle(p.device);
        }
        for (auto& frame : p.frames) {
            ReleaseLegacyPasses(p.device, m_allocator, frame);
        }
        EnqueueAllDeferredForTeardown();
        vkDestroyCommandPool(p.device, p.commandPool, nullptr);
        for (u32 kind = u32(ResourceKind::RenderPipeline) + 1; kind > 0; --kind) {
            for (auto& o : p.objects) {
                if (o.raw && u32(o.kind) == kind - 1) {
                    p.Release(o);
                }
            }
        }
        p.DropVfx();
        p.Drop(p.chain);
        p.DropRetired();
        for (auto& frame : p.frames) {
            vkDestroyFence(p.device, frame.fence, nullptr);
            vkDestroySemaphore(p.device, frame.acquired, nullptr);
        }
        vkDestroySemaphore(p.device, p.timeline, nullptr);
        vkDestroyDescriptorPool(p.device, p.pool, nullptr);
        if (p.allocator) {
            p.Stats();
            vmaDestroyAllocator(p.allocator);
        }
        vkDestroyDevice(p.device, nullptr);
    }
    if (p.instance) {
        if (p.nativeSurface) {
            vkDestroySurfaceKHR(p.instance, p.nativeSurface, nullptr);
        }
        if (p.debug) {
            Proc<PFN_vkDestroyDebugUtilsMessengerEXT>(p.instance, "vkDestroyDebugUtilsMessengerEXT")(p.instance,
                                                                                                     p.debug, nullptr);
        }
        vkDestroyInstance(p.instance, nullptr);
    }
    p.~Impl();
    m_allocator.DeallocateRaw(m_impl, sizeof(Impl), alignof(Impl));
}

Result<void> VulkanDevice::Open(void* window, ISurface& surface, VulkanDiagnostics& diagnostics, bool validation,
                                u32 capacity) {
    if (m_impl || !window || !capacity || capacity > 1024 || !m_frontEndReady) {
        return Fail("invalid Vulkan startup");
    }
    void* storage = m_allocator.AllocateRaw(sizeof(Impl), alignof(Impl));
    if (!storage) {
        return Fail("backend state", ErrorCode::OutOfMemory);
    }
    m_impl = new (storage) Impl{*this, diagnostics, surface};
    m_impl->capacity = capacity;
    auto result = m_impl->Init(window, validation);
    m_initialized = result.IsOk();
    if (m_initialized) {
        m_impl->retire.BeginDeviceGeneration(m_epoch, m_impl->SyncMode());
        // Preserve the chosen adapter's opaque Vulkan driver version verbatim.
        // The diagnostics object is caller-owned and may be reused on recovery.
        const auto& startup = diagnostics.startup;
        if (startup.selected < startup.examined && startup.selected < vulkan::Startup::kMaxAdapters) {
            const auto& adapter = startup.adapters[startup.selected];
            if (adapter.vendorId && adapter.deviceId && adapter.driverVersion) {
                const int length = snprintf(m_driverVersion, sizeof(m_driverVersion), "%u",
                                            static_cast<unsigned>(adapter.driverVersion));
                if (length > 0 && static_cast<size_t>(length) < sizeof(m_driverVersion)) {
                    m_shaderIdentity = {adapter.vendorId, adapter.deviceId,
                                        StringView(m_driverVersion, static_cast<size_t>(length))};
                }
            }
        }
    }
    return result;
}

#include "vulkan_init.inc"

// DeviceBase owns generation validation. Native objects retain the full old
// handle until the deferred callback, even after a slot has been reused.
template <class H, class Build> Result<H> VulkanDevice::Materialize(ResourceKind kind, Result<H> result, Build build) {
    if (result.IsErr()) {
        return result;
    }
    const u64 raw = result.Value().value;
    if (m_impl->Find(kind, raw)) {
        return result;
    }
    for (auto& o : m_impl->objects) {
        if (!o.raw) {
            o.kind = kind;
            o.raw = raw;
            auto created = build(o);
            if (created.IsOk()) {
                return result;
            }
            m_impl->Release(o);
            // MarkDeviceLost synchronously clears Vulkan's handle tables.
            // Otherwise the new slot never escaped or reached the GPU queue.
            if (!IsLost()) DiscardUnpublished(result.Value());
            return Result<H>::Failure(created.GetError());
        }
    }
    DiscardUnpublished(result.Value());
    return Fail<H>("native object capacity", ErrorCode::OutOfCapacity);
}
void VulkanDevice::OnBackendDestroy(ResourceKind kind, u64 raw, u64) noexcept {
    if (!m_impl) {
        return;
    }
    if (Object* o = m_impl->Find(kind, raw)) {
        m_impl->Release(*o);
    }
}
void VulkanDevice::FailNextAllocation() noexcept {
    m_impl->failAllocation = true;
}
void VulkanDevice::OmitNextTransferDependency() noexcept {
    m_impl->omitDependency = true;
}
void VulkanDevice::FailNextAcquire() noexcept {
    m_impl->failAcquire = true;
}
void VulkanDevice::SimulateDeviceLost() noexcept {
    (void)m_impl->Status(VK_ERROR_DEVICE_LOST, "simulated device loss");
}
void VulkanDevice::OnDeviceLostMarked(ErrorCode) noexcept {
    // DeviceBase metadata queries check initialization, not loss. Retire their
    // tables too. Native ownership is independent and survives until teardown.
    m_epoch = 0;
    m_swapchains = {};
    m_pipelines = {};
    m_pipelineLayouts = {};
    m_bindGroups = {};
    m_bindGroupLayouts = {};
    m_shaders = {};
    m_samplers = {};
    m_textureViews = {};
    m_textures = {};
    m_buffers = {};
    m_fences = {};
    if (m_impl) {
        m_impl->retire.OnDeviceLost();
        m_impl->current = {};
        m_impl->presentValue = 0;
        m_impl->currentRendered = false;
        m_impl->swapchain = {};
        m_impl->obsolete = true;
        m_impl->bufferSync = {};
        for (auto& o : m_impl->objects) {
            o.overflowSubmit = 0;
            o.overflowWrite = false;
        }
    }
}
Result<void> VulkanDevice::DestroyTextureView(TextureViewHandle view) {
    if (m_impl && !m_impl->releasingChain && !m_impl->importing) {
        Object* o = m_impl->Find(ResourceKind::TextureView, view.value);
        if (o && o->texture->external) {
            return Fail("swapchain owns this view");
        }
    }
    return DeviceBase::DestroyTextureView(view);
}

Result<BufferHandle> VulkanDevice::CreateBuffer(const BufferDesc& d) {
    return Materialize(ResourceKind::Buffer, DeviceBase::CreateBuffer(d), [this](Object& o) {
        Impl& p = *m_impl;
        auto desc = GetBufferDesc(BufferHandle(o.raw)).Value();
        auto ci = Info<VkBufferCreateInfo>(VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO);
        ci.size = desc.size;
        if (HasUsage(desc.usage, BufferUsage::Vertex)) {
            ci.usage |= VK_BUFFER_USAGE_VERTEX_BUFFER_BIT;
        }
        if (HasUsage(desc.usage, BufferUsage::Index)) {
            ci.usage |= VK_BUFFER_USAGE_INDEX_BUFFER_BIT;
        }
        if (HasUsage(desc.usage, BufferUsage::Uniform)) {
            ci.usage |= VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT;
        }
        if (HasUsage(desc.usage, BufferUsage::Storage)) {
            ci.usage |= VK_BUFFER_USAGE_STORAGE_BUFFER_BIT;
        }
        if (HasUsage(desc.usage, BufferUsage::Indirect)) {
            ci.usage |= VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT;
        }
        if (HasUsage(desc.usage, BufferUsage::CopySrc) || HasUsage(desc.usage, BufferUsage::MapWrite)) {
            ci.usage |= VK_BUFFER_USAGE_TRANSFER_SRC_BIT;
        }
        if (HasUsage(desc.usage, BufferUsage::CopyDst) || HasUsage(desc.usage, BufferUsage::MapRead)) {
            ci.usage |= VK_BUFFER_USAGE_TRANSFER_DST_BIT;
        }
        if (!ci.usage) {
            return Fail("unsupported buffer usage", ErrorCode::UnsupportedPlatform);
        }
        VmaAllocationCreateInfo a{};
        a.flags = VMA_ALLOCATION_CREATE_DEDICATED_MEMORY_BIT;
        a.usage = VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE;
        if (desc.memory != MemoryType::GPUOnly || HasUsage(desc.usage, BufferUsage::CopyDst) ||
            HasUsage(desc.usage, BufferUsage::MapWrite)) {
            a.requiredFlags = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT;
            a.flags |= VMA_ALLOCATION_CREATE_MAPPED_BIT |
                       (desc.memory == MemoryType::GPUToCPU ? VMA_ALLOCATION_CREATE_HOST_ACCESS_RANDOM_BIT
                                                            : VMA_ALLOCATION_CREATE_HOST_ACCESS_SEQUENTIAL_WRITE_BIT);
            a.usage = VMA_MEMORY_USAGE_AUTO_PREFER_HOST;
        }
        auto r = p.Status(vmaCreateBuffer(p.allocator, &ci, &a, &o.buffer, &o.allocation, nullptr), "VMA buffer");
        if (r.IsOk()) {
            p.Stats();
        }
        return r;
    });
}
Result<TextureHandle> VulkanDevice::CreateTexture(const TextureDesc& d) {
    return Materialize(ResourceKind::Texture, DeviceBase::CreateTexture(d), [this](Object& o) {
        Impl& p = *m_impl;
        o.desc = GetTextureDesc(TextureHandle(o.raw)).Value();
        const auto& t = o.desc;
        if (p.importing) {
            if (p.importing->importing >= p.importing->count) {
                return Fail("invalid image count");
            }
            o.image = p.importing->images[p.importing->importing++];
            o.external = true;
            return Ok();
        }
        if (t.dimension != TextureDimension::Dim2D || t.mipLevels != 1 || t.arrayLayers != 1 || t.sampleCount != 1 ||
            !Native(t.format) || HasUsage(t.usage, TextureUsage::Present)) {
            return Fail("requires 2D single subresource", ErrorCode::UnsupportedPlatform);
        }
        auto ci = Info<VkImageCreateInfo>(VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO);
        ci.imageType = VK_IMAGE_TYPE_2D;
        ci.format = Native(t.format);
        ci.extent = {t.extent.width, t.extent.height, 1};
        ci.mipLevels = ci.arrayLayers = 1;
        ci.samples = VK_SAMPLE_COUNT_1_BIT;
        if (HasUsage(t.usage, TextureUsage::Sampled)) {
            ci.usage |= VK_IMAGE_USAGE_SAMPLED_BIT;
        }
        if (HasUsage(t.usage, TextureUsage::ColorAttachment)) {
            ci.usage |= VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
        }
        if (HasUsage(t.usage, TextureUsage::DepthStencilAttachment)) {
            ci.usage |= VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT;
        }
        if (HasUsage(t.usage, TextureUsage::CopySrc)) {
            ci.usage |= VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
        }
        if (HasUsage(t.usage, TextureUsage::CopyDst)) {
            ci.usage |= VK_IMAGE_USAGE_TRANSFER_DST_BIT;
        }
        VkImageFormatProperties limits{};
        if (!ci.usage || vkGetPhysicalDeviceImageFormatProperties(p.gpu, ci.format, ci.imageType, ci.tiling, ci.usage,
                                                                  0, &limits) != VK_SUCCESS) {
            return Fail("image format/usage", ErrorCode::UnsupportedPlatform);
        }
        VmaAllocationCreateInfo a{};
        a.flags = VMA_ALLOCATION_CREATE_DEDICATED_MEMORY_BIT;
        a.usage = VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE;
        auto r = p.Status(vmaCreateImage(p.allocator, &ci, &a, &o.image, &o.allocation, nullptr), "VMA image");
        if (r.IsErr()) {
            return r;
        }
        p.Stats();
        if (p.failAllocation) {
            p.failAllocation = false;
            return Fail("injected failure after image allocation", ErrorCode::OutOfMemory);
        }
        return Ok();
    });
}
Result<TextureViewHandle> VulkanDevice::CreateTextureView(TextureHandle t, const TextureViewDesc& d) {
    if (m_impl && !m_impl->importing) {
        Object* texture = m_impl->Find(ResourceKind::Texture, t.value);
        if (texture && texture->external) {
            return Fail<TextureViewHandle>("use the acquired view");
        }
    }
    return Materialize(ResourceKind::TextureView, DeviceBase::CreateTextureView(t, d), [this, t](Object& o) {
        Impl& p = *m_impl;
        o.texture = p.Find(ResourceKind::Texture, t.value);
        const auto& desc = o.texture->desc;
        auto ci = Info<VkImageViewCreateInfo>(VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO);
        ci.image = o.texture->image;
        ci.viewType = VK_IMAGE_VIEW_TYPE_2D;
        ci.format = Native(desc.format);
        ci.subresourceRange = {Aspect(desc.format), 0, 1, 0, 1};
        if (!HasUsage(desc.usage, TextureUsage::Sampled) && !HasUsage(desc.usage, TextureUsage::ColorAttachment) &&
            !HasUsage(desc.usage, TextureUsage::DepthStencilAttachment)) {
            return Fail("transfer-only view");
        }
        return p.Status(vkCreateImageView(p.device, &ci, nullptr, &o.view), "image view");
    });
}
Result<void> VulkanDevice::WriteBuffer(BufferHandle buffer, u64 offset, Span<const u8> bytes) {
    auto r = EnsureOperational();
    if (r.IsErr()) {
        return r;
    }
    if (!m_impl) {
        return Fail("vulkan device not open", ErrorCode::InvalidState);
    }
    auto desc = GetBufferDesc(buffer);
    if (desc.IsErr()) {
        return Result<void>::Failure(desc.GetError());
    }
    auto d = desc.Value();
    if (offset > d.size || bytes.Size() > d.size - offset || (!bytes.Data() && bytes.Size()) ||
        (!HasUsage(d.usage, BufferUsage::CopyDst) && !HasUsage(d.usage, BufferUsage::MapWrite))) {
        return Fail("upload range or usage", ErrorCode::InvalidArgument);
    }
    if (!bytes.Size()) {
        return ValidateAndTrackDirectBufferWrite(buffer, offset, 0u);
    }
    if (bytes.Data() == nullptr) {
        return Fail("null write buffer bytes", ErrorCode::InvalidArgument);
    }
    Impl& p = *m_impl;
    Object* o = p.Find(ResourceKind::Buffer, buffer.value);
    if (!o) {
        return Fail("buffer missing in backend", ErrorCode::InvalidHandle);
    }
    VmaAllocationInfo a{};
    vmaGetAllocationInfo(p.allocator, o->allocation, &a);
    if (!a.pMappedData) {
        return Fail("not host visible");
    }
    if (offset > a.size || bytes.Size() > a.size - offset) {
        return Fail("write range exceeds allocation", ErrorCode::InvalidArgument);
    }
    // Dedicated, persistently mapped allocation. The last atom may end at
    // allocationSize. Exercise the same path on coherent-only adapters.
    const u64 atom = p.log.atom > 0u ? p.log.atom : 1u;
    const ByteRange flushRange = AlignRangeToAtom(offset, bytes.Size(), a.size, atom);
    const BufferWriteSyncQuery sync = p.bufferSync.QueryWrite(
        buffer.value, offset, bytes.Size(), a.size, atom, o->overflowSubmit, o->overflowWrite, m_completedValue);
    if (sync.requiredSubmit > m_completedValue) {
        // Non-blocking completion check before stalling on the specific overlapping submit.
        Poll();
        if (IsLost()) {
            return Fail("device lost", ErrorCode::DeviceLost);
        }
        if (sync.requiredSubmit > m_completedValue) {
            r = p.Wait(sync.requiredSubmit);
            if (r.IsErr()) {
                return r;
            }
        }
    }
    r = ValidateDirectBufferWrite(buffer, offset, bytes.Size());
    if (r.IsErr()) {
        return r;
    }
    memcpy(static_cast<u8*>(a.pMappedData) + offset, bytes.Data(), bytes.Size());
    VkMemoryPropertyFlags flags{};
    vmaGetAllocationMemoryProperties(p.allocator, o->allocation, &flags);
    p.log.coherent = (flags & VK_MEMORY_PROPERTY_HOST_COHERENT_BIT) != 0;
    auto range = Info<VkMappedMemoryRange>(VK_STRUCTURE_TYPE_MAPPED_MEMORY_RANGE);
    range.memory = a.deviceMemory;
    range.offset = flushRange.start;
    range.size = flushRange.end - flushRange.start;
    p.log.flushOffset = range.offset;
    p.log.flushBytes = range.size;
    r = p.Status(vkFlushMappedMemoryRanges(p.device, 1, &range), "flush mapped range");
    if (r.IsOk()) {
        // Track committed direct host write in DeviceBase ONLY after the flush
        // succeeds so failed writes never pollute writtenRanges (TD-015).
        CommitDirectBufferWrite(buffer, offset, bytes.Size());
        const bool keepGpuState = p.bufferSync.HasActiveInFlight(buffer.value, o->overflowSubmit, m_completedValue) ||
                                  AnyAccess(o->state.access & AllWriteAccess());
        if (keepGpuState) {
            o->state.stages = o->state.stages | PipelineStage::Host;
            o->state.access = o->state.access | AccessFlags::MemoryWrite;
            o->state.layout = ResourceLayout::General;
        } else {
            o->state = {PipelineStage::Host, AccessFlags::MemoryWrite, ResourceLayout::General};
        }
    }
    return r;
}

Result<SamplerHandle> VulkanDevice::CreateSampler(const SamplerDesc& d) {
    return Materialize(ResourceKind::Sampler, DeviceBase::CreateSampler(d), [this, &d](Object& o) {
        if (d.maxAnisotropy > 1) {
            return Fail("anisotropy", ErrorCode::UnsupportedPlatform);
        }
        constexpr VkSamplerAddressMode modes[] = {VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE, VK_SAMPLER_ADDRESS_MODE_REPEAT,
                                                  VK_SAMPLER_ADDRESS_MODE_MIRRORED_REPEAT};
        auto ci = Info<VkSamplerCreateInfo>(VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO);
        ci.magFilter = VkFilter(d.magFilter);
        ci.minFilter = VkFilter(d.minFilter);
        ci.mipmapMode = VkSamplerMipmapMode(d.mipmapFilter);
        ci.addressModeU = modes[u32(d.addressU)];
        ci.addressModeV = modes[u32(d.addressV)];
        ci.addressModeW = modes[u32(d.addressW)];
        ci.mipLodBias = d.mipLodBias;
        ci.compareEnable = d.compareEnabled;
        ci.compareOp = VkCompareOp(d.compare);
        return m_impl->Status(vkCreateSampler(m_impl->device, &ci, nullptr, &o.sampler), "sampler");
    });
}
Result<ShaderModuleHandle> VulkanDevice::CreateShaderModule(const ShaderModuleDesc& d) {
    if (d.source.Data() == nullptr || d.source.Size() < 20 || d.source.Size() % 4 || uintptr_t(d.source.Data()) % 4 ||
        memcmp(d.source.Data(), "\x03\x02\x23\x07", 4) || d.entryPoint.Data() == nullptr || d.entryPoint.Size() == 0 ||
        d.entryPoint.Size() >= 128) {
        return Fail<ShaderModuleHandle>("aligned SPIR-V and short entry required", ErrorCode::InvalidArgument);
    }
    u32 version = 0;
    memcpy(&version, d.source.Data() + 4, sizeof(version));
    if (!PortableSpirv(version)) {
        return Fail<ShaderModuleHandle>("expected SPIR-V 1.0 through 1.3", ErrorCode::InvalidArgument);
    }
    for (size_t i = 0; i < d.entryPoint.Size(); ++i) {
        if (d.entryPoint.Data()[i] == '\0') {
            return Fail<ShaderModuleHandle>("shader entry point contains embedded NUL", ErrorCode::InvalidArgument);
        }
    }
    return Materialize(ResourceKind::ShaderModule, DeviceBase::CreateShaderModule(d), [this, &d](Object& o) {
        memcpy(o.entry, d.entryPoint.Data(), d.entryPoint.Size());
        auto ci = Info<VkShaderModuleCreateInfo>(VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO);
        ci.codeSize = d.source.Size();
        ci.pCode = reinterpret_cast<const u32*>(d.source.Data());
        return m_impl->Status(vkCreateShaderModule(m_impl->device, &ci, nullptr, &o.shader), "shader");
    });
}
Result<BindGroupLayoutHandle> VulkanDevice::CreateBindGroupLayout(const BindGroupLayoutDesc& d) {
    return Materialize(ResourceKind::BindGroupLayout, DeviceBase::CreateBindGroupLayout(d), [this, &d](Object& o) {
        VkDescriptorSetLayoutBinding bindings[kBindings]{};
        auto ci = Info<VkDescriptorSetLayoutCreateInfo>(VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO);
        ci.pBindings = bindings;
        for (size_t i = 0; i < d.entries.Size(); ++i) {
            const auto& e = d.entries[i];
            if (i >= kBindings || e.count != 1) {
                return Fail("descriptor arrays unsupported", ErrorCode::UnsupportedPlatform);
            }
            auto& b = bindings[ci.bindingCount++];
            b.binding = e.binding;
            b.descriptorCount = 1;
            if (e.type == BindingType::SampledTexture) {
                b.descriptorType = VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE;
            } else if (e.type == BindingType::Sampler) {
                b.descriptorType = VK_DESCRIPTOR_TYPE_SAMPLER;
            } else if (e.type == BindingType::UniformBuffer) {
                b.descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
            } else if (e.type == BindingType::StorageBuffer || e.type == BindingType::ReadOnlyStorageBuffer) {
                b.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
            } else {
                return Fail("Tier 0 binding type", ErrorCode::UnsupportedPlatform);
            }
            if (HasStage(e.visibility, ShaderStage::Vertex)) {
                b.stageFlags |= VK_SHADER_STAGE_VERTEX_BIT;
            }
            if (HasStage(e.visibility, ShaderStage::Fragment)) {
                b.stageFlags |= VK_SHADER_STAGE_FRAGMENT_BIT;
            }
            if (HasStage(e.visibility, ShaderStage::Compute)) {
                b.stageFlags |= VK_SHADER_STAGE_COMPUTE_BIT;
            }
            if (!b.stageFlags) {
                return Fail("unsupported stage");
            }
        }
        return m_impl->Status(vkCreateDescriptorSetLayout(m_impl->device, &ci, nullptr, &o.layout),
                              "descriptor set layout");
    });
}
Result<BindGroupHandle> VulkanDevice::CreateBindGroup(const BindGroupDesc& d) {
    return Materialize(ResourceKind::BindGroup, DeviceBase::CreateBindGroup(d), [this, &d](Object& o) {
        Impl& p = *m_impl;
        if (p.sets >= p.capacity) {
            return Fail("descriptor pool exhausted", ErrorCode::OutOfCapacity);
        }
        auto ai = Info<VkDescriptorSetAllocateInfo>(VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO);
        ai.descriptorPool = p.pool;
        ai.descriptorSetCount = 1;
        ai.pSetLayouts = &p.Find(ResourceKind::BindGroupLayout, d.layout.value)->layout;
        auto r = p.Status(vkAllocateDescriptorSets(p.device, &ai, &o.set), "allocate descriptor set");
        if (r.IsErr()) {
            return r;
        }
        ++p.sets;
        auto entries = GetBindGroupEntries(BindGroupHandle(o.raw)).Value();
        for (size_t i = 0; i < entries->Size(); ++i) {
            const auto& e = entries->Data()[i];
            const auto& res = e.resource;
            auto w = Info<VkWriteDescriptorSet>(VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET);
            w.dstSet = o.set;
            w.dstBinding = e.binding;
            w.descriptorCount = 1;
            VkDescriptorImageInfo image{};
            VkDescriptorBufferInfo buffer{};
            if (res.kind == BindGroupResource::Kind::Buffer) {
                buffer = {p.Find(ResourceKind::Buffer, res.handle)->buffer, res.offset, res.size};
                w.pBufferInfo = &buffer;
                w.descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
            } else {
                w.pImageInfo = &image;
                if (res.kind == BindGroupResource::Kind::Sampler) {
                    image.sampler = p.Find(ResourceKind::Sampler, res.handle)->sampler;
                    w.descriptorType = VK_DESCRIPTOR_TYPE_SAMPLER;
                } else {
                    auto view = p.Find(ResourceKind::TextureView, res.handle);
                    if (view->texture->external) {
                        return Fail("swapchain sampling not enabled");
                    }
                    image.imageView = view->view;
                    image.imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
                    w.descriptorType = VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE;
                }
            }
            vkUpdateDescriptorSets(p.device, 1, &w, 0, nullptr);
        }
        return Ok();
    });
}
Result<PipelineLayoutHandle> VulkanDevice::CreatePipelineLayout(const PipelineLayoutDesc& d) {
    return Materialize(ResourceKind::PipelineLayout, DeviceBase::CreatePipelineLayout(d), [this, &d](Object& o) {
        VkDescriptorSetLayout layouts[kDefaultMaxBindGroups]{};
        auto ci = Info<VkPipelineLayoutCreateInfo>(VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO);
        ci.pSetLayouts = layouts;
        for (size_t i = 0; i < d.layouts.Size(); ++i) {
            layouts[ci.setLayoutCount++] = m_impl->Find(ResourceKind::BindGroupLayout, d.layouts[i].value)->layout;
        }
        return m_impl->Status(vkCreatePipelineLayout(m_impl->device, &ci, nullptr, &o.pipelineLayout),
                              "pipeline layout");
    });
}

Result<RenderPipelineHandle> VulkanDevice::CreateRenderPipeline(const RenderPipelineDesc& d) {
    return Materialize(ResourceKind::RenderPipeline, DeviceBase::CreateRenderPipeline(d), [this, &d](Object& o) {
        return m_impl->BuildPipeline(o, d, *GetRenderPipelineInfo(RenderPipelineHandle(o.raw)).Value());
    });
}

#include "vulkan_swapchain.inc"

#include "vulkan_barriers.inc"

#include "vulkan_render_pass.inc"

Result<void> VulkanDevice::Impl::Record(VkCommandBuffer cmd, const CommandBuffer& commands, bool& renderedCurrent) {
    // In-stream barriers (CommandOp::Barriers) execute at their exact stream
    // position outside dynamic rendering; never replay the whole table up front.
    const Span<const Barrier> barriers = commands.Barriers();
    u32 barrierCursor = 0;
    auto reader = commands.Reader();
    CommandRecordView rec{};
    VkPipelineLayout layout{};
    bool inPass = false;
    while (reader.Next(rec)) {
        const u32 index = reader.Index();
        auto bad = [index]() { return Fail("invalid command state", ErrorCode::InvalidState, index); };
        if (!inPass && rec.op != CommandOp::BeginRenderPass && rec.op != CommandOp::CopyBufferToTexture &&
            rec.op != CommandOp::CopyBufferToBuffer && rec.op != CommandOp::Barriers) {
            return bad();
        }
        switch (rec.op) {
            case CommandOp::BeginRenderPass: {
                auto* a = rec.TryAs<CommandBeginRenderPassPayload>();
                if (!a || inPass) {
                    return bad();
                }
                auto r = EncodePass(cmd, *a, reader);
                if (r.IsErr()) {
                    auto error = r.GetError();
                    if (!error.position) {
                        error.position = index;
                    }
                    return Result<void>::Failure(error);
                }
                // An upload can consume the acquire wait without drawing this image.
                // Only a successfully submitted pass can make this acquisition readable.
                for (u32 i = 0; current.valid && i < a->colorCount; ++i) {
                    if (a->colorAttachments[i].view == current.view) {
                        renderedCurrent = true;
                    }
                }
                inPass = true;
                layout = VK_NULL_HANDLE;
                break;
            }
            case CommandOp::EndRenderPass:
                if (enhanced) {
                    endRendering(cmd);
                } else {
                    vkCmdEndRenderPass(cmd);
                }
                inPass = false;
                break;
            case CommandOp::SetPipeline: {
                CommandSetPipelinePayload payload{};
                if (!rec.ReadPayload(payload)) {
                    return bad();
                }
                auto h = payload.pipeline;
                auto* pipeline = Find(ResourceKind::RenderPipeline, h.value);
                auto info = owner.GetRenderPipelineInfo(h);
                if (!pipeline || info.IsErr()) {
                    return bad();
                }
                auto* pl = Find(ResourceKind::PipelineLayout, info.Value()->layout.value);
                if (!pl) {
                    return bad();
                }
                layout = pl->pipelineLayout;
                vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline->pipeline);
                break;
            }
            case CommandOp::SetBindGroup: {
                CommandSetBindGroupPayload b{};
                if (!layout || !rec.ReadPayload(b)) {
                    return bad();
                }
                auto* group = Find(ResourceKind::BindGroup, b.bindGroup.value);
                if (!group) {
                    return bad();
                }
                vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, layout, b.group, 1, &group->set, 0,
                                        nullptr);
                break;
            }
            case CommandOp::SetVertexBuffer: {
                CommandSetVertexBufferPayload v{};
                if (!rec.ReadPayload(v)) {
                    return bad();
                }
                auto* vb = Find(ResourceKind::Buffer, v.buffer.value);
                if (!vb) {
                    return bad();
                }
                vkCmdBindVertexBuffers(cmd, v.slot, 1, &vb->buffer, &v.offset);
                break;
            }
            case CommandOp::SetIndexBuffer: {
                CommandSetIndexBufferPayload v{};
                if (!rec.ReadPayload(v)) {
                    return bad();
                }
                auto* ib = Find(ResourceKind::Buffer, v.buffer.value);
                if (!ib) {
                    return bad();
                }
                vkCmdBindIndexBuffer(cmd, ib->buffer, v.offset,
                                     v.format == IndexFormat::Uint16 ? VK_INDEX_TYPE_UINT16 : VK_INDEX_TYPE_UINT32);
                break;
            }
            case CommandOp::SetViewport: {
                CommandSetViewportPayload vpPayload{};
                if (!rec.ReadPayload(vpPayload)) {
                    return bad();
                }
                auto& v = vpPayload.viewport;
                VkViewport vp{v.x, v.y + v.height, v.width, -v.height, v.minDepth, v.maxDepth};
                vkCmdSetViewport(cmd, 0, 1, &vp);
                break;
            }
            case CommandOp::SetScissor: {
                CommandSetScissorPayload scPayload{};
                if (!rec.ReadPayload(scPayload)) {
                    return bad();
                }
                auto& s = scPayload.scissor;
                VkRect2D rect{{s.x, s.y}, {s.width, s.height}};
                vkCmdSetScissor(cmd, 0, 1, &rect);
                break;
            }
            case CommandOp::Draw: {
                CommandDrawPayload d{};
                if (!layout || !rec.ReadPayload(d)) {
                    return bad();
                }
                vkCmdDraw(cmd, d.vertexCount, d.instanceCount, d.firstVertex, d.firstInstance);
                break;
            }
            case CommandOp::DrawIndexed: {
                CommandDrawIndexedPayload d{};
                if (!layout || !rec.ReadPayload(d)) {
                    return bad();
                }
                vkCmdDrawIndexed(cmd, d.indexCount, d.instanceCount, d.firstIndex, d.baseVertex, d.firstInstance);
                break;
            }
            case CommandOp::CopyBufferToBuffer: {
                CommandCopyBufferToBufferPayload c{};
                if (!rec.ReadPayload(c)) {
                    return bad();
                }
                auto* src = Find(ResourceKind::Buffer, c.source.value);
                auto* dst = Find(ResourceKind::Buffer, c.destination.value);
                if (inPass || !src || !dst || src == dst) {
                    return bad();
                }
                auto r = Use(cmd, *src, kTransferRead);
                if (r.IsErr()) {
                    return r;
                }
                r = Use(cmd, *dst, kTransferWrite);
                if (r.IsErr()) {
                    return r;
                }
                VkBufferCopy copy{c.sourceOffset, c.destinationOffset, c.size};
                vkCmdCopyBuffer(cmd, src->buffer, dst->buffer, 1, &copy);
                break;
            }
            case CommandOp::CopyBufferToTexture: {
                CommandCopyBufferToTexturePayload c{};
                if (!rec.ReadPayload(c)) {
                    return bad();
                }
                auto* src = Find(ResourceKind::Buffer, c.buffer.value);
                auto* dst = Find(ResourceKind::Texture, c.texture.value);
                if (inPass || !src || !dst || dst->external || IsDepthFormat(dst->desc.format)) {
                    return bad();
                }
                u32 bytes = GetFormatInfo(dst->desc.format).bytesPerBlock;
                if (!bytes || c.bytesPerRow % bytes || c.bufferOffset % bytes ||
                    c.origin.x > static_cast<u32>(INT32_MAX) || c.origin.y > static_cast<u32>(INT32_MAX) ||
                    c.origin.z > static_cast<u32>(INT32_MAX) || c.origin.x > dst->desc.extent.width ||
                    c.extent.width > dst->desc.extent.width - c.origin.x || c.origin.y > dst->desc.extent.height ||
                    c.extent.height > dst->desc.extent.height - c.origin.y || c.origin.z > dst->desc.extent.depth ||
                    c.extent.depth > dst->desc.extent.depth - c.origin.z) {
                    return bad();
                }
                auto r = Use(cmd, *src, kTransferRead);
                if (r.IsErr()) {
                    return r;
                }
                r = Use(cmd, *dst, kTransferWrite);
                if (r.IsErr()) {
                    return r;
                }
                VkBufferImageCopy copy{};
                copy.bufferOffset = c.bufferOffset;
                copy.bufferRowLength = c.bytesPerRow / bytes;
                copy.bufferImageHeight = c.rowsPerImage;
                copy.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, c.mipLevel, c.arrayLayer, 1};
                copy.imageOffset = {i32(c.origin.x), i32(c.origin.y), i32(c.origin.z)};
                copy.imageExtent = {c.extent.width, c.extent.height, c.extent.depth};
                vkCmdCopyBufferToImage(cmd, src->buffer, dst->image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &copy);
                if (!dst->nextValid && c.origin.x == 0 && c.origin.z == 0 && c.extent.width == dst->desc.extent.width &&
                    c.extent.depth == dst->desc.extent.depth && c.origin.y <= dst->nextUploadedRows) {
                    const u32 coveredEnd = c.origin.y + c.extent.height;
                    if (coveredEnd > dst->nextUploadedRows) {
                        dst->nextUploadedRows = coveredEnd;
                    }
                    if (dst->nextUploadedRows >= dst->desc.extent.height) {
                        dst->nextValid = true;
                    }
                }
                break;
            }
            case CommandOp::Barriers: {
                CommandBarriersPayload bPayload{};
                if (inPass || !rec.ReadPayload(bPayload) || bPayload.count == 0u ||
                    static_cast<size_t>(bPayload.first) > barriers.Size() ||
                    static_cast<size_t>(bPayload.count) > barriers.Size() - static_cast<size_t>(bPayload.first) ||
                    bPayload.first != barrierCursor) {
                    return Fail("invalid in-stream barrier range", ErrorCode::InvalidArgument,
                                static_cast<u32>(rec.byteOffset));
                }
                for (u32 i = 0; i < bPayload.count; ++i) {
                    auto r = Barrier2(cmd, barriers[bPayload.first + i]);
                    if (r.IsErr()) {
                        auto error = r.GetError();
                        if (!error.position) {
                            error.position = static_cast<u32>(rec.byteOffset);
                        }
                        return Result<void>::Failure(error);
                    }
                }
                barrierCursor += bPayload.count;
                break;
            }
            default:
                return bad();
        }
    }
    if (inPass || reader.Index() != commands.CommandCount() || static_cast<size_t>(barrierCursor) != barriers.Size()) {
        return Fail("unclosed, truncated, or unconsumed-barrier stream", ErrorCode::InvalidState,
                    static_cast<u32>(commands.Bytes().Size()));
    }
    return Ok();
}

Result<void> VulkanDevice::Impl::Begin(VkCommandBuffer& cmd) {
    Frame& frame = frames[slot];
    auto r = Wait(frame.submitted);
    if (r.IsErr()) {
        return r;
    }
    cmd = frame.cmd;
    r = Status(vkResetCommandBuffer(cmd, 0), "reset command buffer");
    if (r.IsErr()) {
        return r;
    }
    // Also discard unsubmitted passes from a previous failed recording.
    ReleaseLegacyPasses(device, owner.m_allocator, frame);
    for (auto& o : objects) {
        if (o.raw) {
            o.next = o.state;
            o.nextValid = o.valid;
            o.nextSampledUpload = o.sampledUpload;
            o.nextStencilValid = o.stencilValid;
            o.nextUploadedRows = o.uploadedRows;
        }
    }
    auto begin = Info<VkCommandBufferBeginInfo>(VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO);
    begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    r = Status(vkBeginCommandBuffer(cmd, &begin), "begin commands");
    if (r.IsErr() || !current.valid || presentValue) {
        return r;
    }
    // The graph tracks the logical last use, while WSI privately transitioned
    // this image to PRESENT_SRC. Restore that image's logical state once, on
    // the submission waiting for acquire, before validating graph barriers.
    Object* image = Find(ResourceKind::Texture, current.texture.value);
    if (!image || !image->external) {
        return Fail("acquired texture missing", ErrorCode::InvalidState);
    }
    if (RestoreAcquired(image->next.layout, image->beforePresent.layout)) {
        return Use(cmd, *image, image->beforePresent);
    }
    return Ok();
}
Result<void> VulkanDevice::Impl::Send(VkCommandBuffer cmd, u64 value, bool finishing, PresentTicket ticket) {
    auto r = Status(vkEndCommandBuffer(cmd), "end commands");
    if (r.IsErr()) {
        return r;
    }
    // A private readback advances queue completion without replacing the caller's
    // present ticket. The final transition must wait for the latest queue work.
    const u64 prior = presentValue ? owner.m_lastSubmittedValue : 0;
    const PresentSubmitSync sync = PlanSubmitSync(SyncMode(), current.valid, prior, finishing, value);
    if (!UsesTimelineSubmit()) {
        Frame& frame = frames[slot];
        auto submit = Info<VkSubmitInfo>(VK_STRUCTURE_TYPE_SUBMIT_INFO);
        const VkPipelineStageFlags stages = VK_PIPELINE_STAGE_ALL_COMMANDS_BIT;
        submit.commandBufferCount = 1;
        submit.pCommandBuffers = &cmd;
        if (sync.waitAcquireBinary) {
            submit.waitSemaphoreCount = 1;
            submit.pWaitSemaphores = &frame.acquired;
            submit.pWaitDstStageMask = &stages;
        }
        if (sync.signalReadyBinary) {
            submit.signalSemaphoreCount = 1;
            submit.pSignalSemaphores = &chain.ready[current.imageIndex];
        }
        // Begin waited for this slot. Do not associate the reset fence with
        // a token until queue submission succeeds.
        r = Status(vkResetFences(device, 1, &frame.fence), "reset submit fence");
        if (r.IsOk()) {
            r = Status(vkQueueSubmit(queue, 1, &submit, frame.fence), "queue submit");
        }
    } else {
        auto submit = Info<VkSubmitInfo2>(VK_STRUCTURE_TYPE_SUBMIT_INFO_2);
        auto command = Info<VkCommandBufferSubmitInfo>(VK_STRUCTURE_TYPE_COMMAND_BUFFER_SUBMIT_INFO);
        command.commandBuffer = cmd;
        submit.commandBufferInfoCount = 1;
        submit.pCommandBufferInfos = &command;
        auto wait = Info<VkSemaphoreSubmitInfo>(VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO);
        wait.stageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
        VkSemaphoreSubmitInfo signals[] = {wait, wait};
        signals[0].semaphore = timeline;
        signals[0].value = sync.signalTimelineValue;
        if (sync.waitAcquireBinary) {
            wait.semaphore = frames[slot].acquired;
            submit.waitSemaphoreInfoCount = 1;
            submit.pWaitSemaphoreInfos = &wait;
        } else if (sync.waitPriorTimeline) {
            wait.semaphore = timeline;
            wait.value = sync.waitTimelineValue;
            submit.waitSemaphoreInfoCount = 1;
            submit.pWaitSemaphoreInfos = &wait;
        }
        if (sync.signalReadyBinary) {
            signals[1].semaphore = chain.ready[current.imageIndex];
        }
        submit.signalSemaphoreInfoCount = sync.signalReadyBinary ? 2 : 1;
        submit.pSignalSemaphoreInfos = signals;
        r = Status(queueSubmit2(queue, 1, &submit, VK_NULL_HANDLE), "queue submit");
    }
    if (r.IsErr()) {
        return r;
    }
    if (sync.waitAcquireBinary) {
        retire.OnAcquireWaitSubmitted(value);
        retireAfter = retire.retireAfter;
    }
    if (current.valid && ticket == PresentTicket::Advance) {
        presentValue = value;
    }
    frames[slot].submitted = value;
    slot = (slot + 1) % kFrames;
    for (auto& o : objects) {
        if (o.raw) {
            o.state = o.next;
            o.valid = o.nextValid;
            o.sampledUpload = o.nextSampledUpload;
            o.stencilValid = o.nextStencilValid;
            o.uploadedRows = o.nextUploadedRows;
        }
    }
    return Ok();
}
Result<SubmissionToken> VulkanDevice::Submit(const CommandBuffer& commands) {
    if (!commands.IsSealed()) {
        return Fail<SubmissionToken>("command buffer is not sealed", ErrorCode::InvalidState);
    }
    if (commands.FormatVersion() != kCommandStreamFormatVersion) {
        return Fail<SubmissionToken>("command stream format version mismatch", ErrorCode::UnsupportedPlatform);
    }
    if (commands.DeviceEpoch() != GetEpoch()) {
        return Fail<SubmissionToken>("command buffer belongs to a different device epoch", ErrorCode::CrossContext);
    }
    const CommandStreamValidationResult streamCheck =
            ValidateCommandStream(commands.Bytes(), commands.CommandCount(), commands.Barriers().Size());
    if (!streamCheck.ok) {
        return Result<SubmissionToken>::Failure(Error{streamCheck.code, StringView("RHI.Vulkan"),
                                                      streamCheck.messageView,
                                                      static_cast<u32>(streamCheck.byteOffset)});
    }
    // Validate the entire stream, transitive dependencies and token capacity
    // before touching any VkCommandBuffer; publish only after a successful queue submission.
    SubmissionToken candidate{};
    const Result<void> prepared = PrepareSubmission(commands, candidate);
    if (prepared.IsErr()) {
        return Result<SubmissionToken>::Failure(prepared.GetError());
    }
    auto& p = *m_impl;
    VkCommandBuffer cmd{};
    auto r = p.Begin(cmd);
    if (r.IsErr()) {
        return Result<SubmissionToken>::Failure(r.GetError());
    }
    const bool negative = p.omitDependency;
    bool renderedCurrent = false;
    r = p.Record(cmd, commands, renderedCurrent);
    if (r.IsOk() && !negative) {
        r = p.Send(cmd, candidate.value, false);
    }
    if (negative || r.IsErr()) {
        // No submission owns this command buffer. Drop recorded references
        // before the caller can release attachments on an error path.
        if (!p.enhanced && !IsLost()) {
            auto reset = p.Status(vkResetCommandBuffer(cmd, 0), "discard unsent commands");
            if (reset.IsOk()) {
                ReleaseLegacyPasses(p.device, m_allocator, p.frames[p.slot]);
            }
        }
        if (negative) {
            return Fail<SubmissionToken>("negative recording discarded");
        }
        return Result<SubmissionToken>::Failure(r.GetError());
    }
    if (renderedCurrent) {
        p.currentRendered = true;
    }
    p.TrackSubmittedBuffers(commands, candidate.value);
    return Result<SubmissionToken>::Success(PublishSubmission(commands, candidate));
}
#include "vulkan_vfx.inc"

void VulkanDevice::Poll() noexcept {
    if (!m_initialized || IsLost() || !m_impl) {
        return;
    }
    if (!m_impl->UsesTimelineSubmit()) {
        // Advance only across a contiguous signaled prefix so an out-of-order
        // fence signal cannot prematurely clear or reset an earlier in-flight fence.
        u64 earliestPending = UINT64_MAX;
        u64 highestSignaled = m_completedValue;
        for (const auto& frame : m_impl->frames) {
            if (frame.submitted > m_completedValue) {
                const VkResult status = vkGetFenceStatus(m_impl->device, frame.fence);
                if (status == VK_SUCCESS) {
                    if (frame.submitted > highestSignaled) {
                        highestSignaled = frame.submitted;
                    }
                } else if (status == VK_NOT_READY) {
                    if (frame.submitted < earliestPending) {
                        earliestPending = frame.submitted;
                    }
                } else {
                    (void)m_impl->Status(status, "poll submit fence");
                    return;
                }
            }
        }
        u64 completed = m_completedValue;
        for (const auto& frame : m_impl->frames) {
            if (frame.submitted > completed && frame.submitted < earliestPending && frame.submitted <= highestSignaled) {
                completed = frame.submitted;
            }
        }
        if (completed > m_completedValue) {
            m_impl->CompleteLegacy(completed);
        }
        (void)m_impl->ReapRetired(false);
        CollectGarbage();
        m_impl->ReapVfx();
        return;
    }
    u64 value = 0;
    if (m_impl->Status(m_impl->semaphoreValue(m_impl->device, m_impl->timeline, &value), "poll timeline").IsOk()) {
        SetCompletedSubmissionValue(value);
        m_impl->PruneBufferSync();
        (void)m_impl->ReapRetired(false);
        CollectGarbage();
        m_impl->ReapVfx();
    }
}
Result<void> VulkanDevice::WaitIdle() {
    auto r = EnsureOperational();
    if (r.IsErr()) {
        return r;
    }
    r = m_impl->Wait(m_lastSubmittedValue);
    if (r.IsErr()) {
        return r;
    }
    r = m_impl->WaitPresents();
    if (r.IsOk()) {
        CollectGarbage();
    }
    return r;
}
Result<void> VulkanDevice::Readback(TextureHandle source, Span<u8> bytes) {
    auto r = EnsureOperational();
    if (r.IsErr()) {
        return r;
    }
    Impl& p = *m_impl;
    auto* src = p.Find(ResourceKind::Texture, source.value);
    if (!src || GetTextureDesc(source).IsErr() || !src->valid || src->desc.format != Format::RGBA8Unorm ||
        !HasUsage(src->desc.usage, TextureUsage::CopySrc) || p.current.valid != src->external || !bytes.Data() ||
        m_lastSubmittedValue == UINT64_MAX) {
        return Fail("invalid readback source");
    }
    if (src->external) {
        const SwapchainImage& image = p.current;
        if (image.epoch != m_epoch || image.texture != source || !p.chain.handle || p.chain.retired ||
            image.imageIndex >= p.chain.count || p.chain.images[image.imageIndex] != src->image) {
            return Fail("readback needs the acquired swapchain image");
        }
        if (!p.currentRendered || !p.presentValue || p.presentValue > m_lastSubmittedValue ||
            src->state.layout != ResourceLayout::ColorAttachment ||
            IsResourceContentsInvalidated(ResourceKind::Texture, source.value)) {
            return Fail("readback needs valid submitted contents");
        }
        if (p.surfaceLost || p.surface.State() != SurfaceState::Active) {
            return Fail("surface unavailable for readback", ErrorCode::SurfaceLost);
        }
        if (!p.chain.transferSource) {
            return Fail("swapchain transfer source unavailable", ErrorCode::UnsupportedPlatform);
        }
        // Present still needs a private queue submission after this copy.
        if (m_lastSubmittedValue == UINT64_MAX - 1) {
            return Fail("no readback submit before present", ErrorCode::OutOfCapacity);
        }
    }
    auto extent = src->desc.extent;
    if (extent.width == 0u || extent.height == 0u ||
        static_cast<u64>(extent.width) > (UINT64_MAX / 4u) / static_cast<u64>(extent.height)) {
        return Fail("readback extent size overflow", ErrorCode::SizeOverflow);
    }
    const u64 size = static_cast<u64>(extent.width) * static_cast<u64>(extent.height) * 4u;
    if (size > static_cast<u64>(SIZE_MAX) || bytes.Size() != static_cast<size_t>(size)) {
        return Fail("invalid readback size");
    }
    BufferDesc d{};
    d.size = size;
    d.usage = BufferUsage::MapRead | BufferUsage::CopyDst;
    d.memory = MemoryType::GPUToCPU;
    auto buffer = CreateBuffer(d);
    if (buffer.IsErr()) {
        return Result<void>::Failure(buffer.GetError());
    }
    auto* dst = p.Find(ResourceKind::Buffer, buffer.Value().value);
    VkCommandBuffer cmd{};
    r = p.Begin(cmd);
    if (r.IsOk()) {
        r = p.Use(cmd, *src, kTransferRead);
    }
    if (r.IsOk()) {
        VkBufferImageCopy copy{};
        copy.imageExtent = {extent.width, extent.height, 1};
        copy.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
        vkCmdCopyImageToBuffer(cmd, src->image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, dst->buffer, 1, &copy);
        dst->next = kTransferWrite;
        r = p.Use(cmd, *dst, {PipelineStage::Host, AccessFlags::MemoryRead, ResourceLayout::General});
    }
    if (r.IsOk() && src->external) {
        // Present remembers the logical state to restore on the next acquire.
        r = p.Use(cmd, *src, src->state);
    }
    if (r.IsOk()) {
        r = p.Send(cmd, m_lastSubmittedValue + 1, false, Impl::PresentTicket::Preserve);
    }
    if (r.IsOk()) {
        m_lastSubmittedToken = {++m_lastSubmittedValue, m_epoch};
        r = p.Wait(m_lastSubmittedValue);
    }
    if (r.IsOk()) {
        r = p.Status(vmaInvalidateAllocation(p.allocator, dst->allocation, 0, VK_WHOLE_SIZE), "invalidate readback");
    }
    if (r.IsOk()) {
        VmaAllocationInfo a{};
        vmaGetAllocationInfo(p.allocator, dst->allocation, &a);
        memcpy(bytes.Data(), a.pMappedData, static_cast<size_t>(size));
    }
    // A wait can time out with the copy still queued. Transfer ownership even
    // under deferred-deletion pressure, as this private handle cannot escape.
    auto released = RetireBuffer(buffer.Value());
    return r.IsErr() ? r : released;
}

#include "vulkan_compute.inc"

} // namespace nova::rhi
