#include <stddef.h>
#include <stdint.h>
#include <type_traits>

#include "compute/compute_types.hpp"
#include "rhi.hpp"

// Zero-STL compile-time guards (ADR-0012): public RHI headers must not transitively pull in STL containers/streams.
#if defined(_VECTOR_) || defined(_GLIBCXX_VECTOR) || defined(_LIBCPP_VECTOR) || defined(_STRING_) ||                  \
        defined(_GLIBCXX_STRING) || defined(_LIBCPP_STRING) || defined(_MAP_) || defined(_GLIBCXX_MAP) ||              \
        defined(_LIBCPP_MAP) || defined(_UNORDERED_MAP_) || defined(_GLIBCXX_UNORDERED_MAP) ||                         \
        defined(_LIBCPP_UNORDERED_MAP) || defined(_SET_) || defined(_GLIBCXX_SET) || defined(_LIBCPP_SET) ||           \
        defined(_LIST_) || defined(_GLIBCXX_LIST) || defined(_LIBCPP_LIST) || defined(_DEQUE_) ||                      \
        defined(_GLIBCXX_DEQUE) || defined(_LIBCPP_DEQUE) || defined(_MEMORY_) || defined(_GLIBCXX_MEMORY) ||          \
        defined(_LIBCPP_MEMORY) || defined(_FUNCTIONAL_) || defined(_GLIBCXX_FUNCTIONAL) ||                            \
        defined(_LIBCPP_FUNCTIONAL) || defined(_OPTIONAL_) || defined(_GLIBCXX_OPTIONAL) ||                            \
        defined(_LIBCPP_OPTIONAL) || defined(_VARIANT_) || defined(_GLIBCXX_VARIANT) || defined(_LIBCPP_VARIANT) ||    \
        defined(_ALGORITHM_) || defined(_GLIBCXX_ALGORITHM) || defined(_LIBCPP_ALGORITHM) || defined(_IOSTREAM_) ||    \
        defined(_GLIBCXX_IOSTREAM) || defined(_LIBCPP_IOSTREAM) || defined(_SSTREAM_) || defined(_GLIBCXX_SSTREAM) ||  \
        defined(_LIBCPP_SSTREAM) || defined(_FSTREAM_) || defined(_GLIBCXX_FSTREAM) || defined(_LIBCPP_FSTREAM) ||     \
        defined(_SPAN_) || defined(_GLIBCXX_SPAN) || defined(_LIBCPP_SPAN) || defined(_STRING_VIEW_) ||                \
        defined(_GLIBCXX_STRING_VIEW) || defined(_LIBCPP_STRING_VIEW)
#error "Public RHI headers must not transitively include forbidden STL headers (ADR-0012)"
#endif

namespace {

using namespace nova::rhi;
namespace rhi_compute = nova::rhi::compute;

// ---- ABI / size / alignment / standard-layout guards ----------------------
template <typename HandleT>
constexpr bool CheckPackedHandleAbi() noexcept {
    return sizeof(HandleT) == 8u && alignof(HandleT) == 8u && std::is_trivially_copyable_v<HandleT> &&
           std::is_standard_layout_v<HandleT>;
}

static_assert(CheckPackedHandleAbi<BufferHandle>());
static_assert(CheckPackedHandleAbi<TextureHandle>());
static_assert(CheckPackedHandleAbi<TextureViewHandle>());
static_assert(CheckPackedHandleAbi<SamplerHandle>());
static_assert(CheckPackedHandleAbi<ShaderModuleHandle>());
static_assert(CheckPackedHandleAbi<BindGroupLayoutHandle>());
static_assert(CheckPackedHandleAbi<BindGroupHandle>());
static_assert(CheckPackedHandleAbi<PipelineLayoutHandle>());
static_assert(CheckPackedHandleAbi<RenderPipelineHandle>());
static_assert(CheckPackedHandleAbi<FenceHandle>());
static_assert(CheckPackedHandleAbi<SwapchainHandle>());
static_assert(CheckPackedHandleAbi<rhi_compute::ComputePipelineHandle>());

static_assert(sizeof(SubmissionToken) == 16u && alignof(SubmissionToken) == 8u &&
              std::is_trivially_copyable_v<SubmissionToken> && std::is_standard_layout_v<SubmissionToken>);
static_assert(offsetof(SubmissionToken, value) == 0u && offsetof(SubmissionToken, epoch) == 8u);

static_assert(sizeof(BackendType) == 1u && sizeof(GraphicsProfile) == 1u && sizeof(DeviceTier) == 1u);
static_assert(sizeof(Feature) == 8u && sizeof(CapabilityStatus) == 1u && sizeof(MemoryType) == 1u);
static_assert(sizeof(BufferUsage) == 4u && sizeof(TextureUsage) == 4u && sizeof(ShaderStage) == 4u);
static_assert(sizeof(Format) == 2u && sizeof(ResourceKind) == 1u && sizeof(TextureAspect) == 1u);
static_assert(sizeof(PipelineStage) == 8u && sizeof(AccessFlags) == 8u && sizeof(ResourceLayout) == 1u);
static_assert(sizeof(rhi_compute::ComputeStageMask) == 8u && sizeof(rhi_compute::ComputeAccessMask) == 8u &&
              sizeof(rhi_compute::ComputeCapabilityBits) == 4u && sizeof(rhi_compute::ComputeAccessMode) == 1u);

static_assert(sizeof(Extent2D) == 8u && alignof(Extent2D) == 4u && std::is_trivially_copyable_v<Extent2D>);
static_assert(sizeof(Extent3D) == 12u && alignof(Extent3D) == 4u && std::is_trivially_copyable_v<Extent3D>);
static_assert(sizeof(Origin3D) == 12u && alignof(Origin3D) == 4u && std::is_trivially_copyable_v<Origin3D>);
static_assert(sizeof(ViewportRect) == 24u && alignof(ViewportRect) == 4u && std::is_trivially_copyable_v<ViewportRect>);
static_assert(sizeof(Rect2D) == 16u && alignof(Rect2D) == 4u && std::is_trivially_copyable_v<Rect2D>);
static_assert(sizeof(ColorF) == 16u && alignof(ColorF) == 4u && std::is_trivially_copyable_v<ColorF>);
static_assert(sizeof(Rect2U) == 16u && alignof(Rect2U) == 4u && std::is_trivially_copyable_v<Rect2U>);
static_assert(sizeof(SubresourceRange) == 20u && alignof(SubresourceRange) == 4u &&
              std::is_trivially_copyable_v<SubresourceRange>);
static_assert(sizeof(FormatInfo) == 8u && alignof(FormatInfo) == 1u && std::is_trivially_copyable_v<FormatInfo>);
static_assert(sizeof(ReadbackLayout) == 72u && alignof(ReadbackLayout) == 8u &&
              std::is_trivially_copyable_v<ReadbackLayout>);
static_assert(sizeof(ResourceState) == 24u && alignof(ResourceState) == 8u &&
              std::is_trivially_copyable_v<ResourceState>);
static_assert(sizeof(Barrier) == 96u && alignof(Barrier) == 8u && std::is_trivially_copyable_v<Barrier>);
static_assert(sizeof(ResourceUse) == 88u && alignof(ResourceUse) == 8u && std::is_trivially_copyable_v<ResourceUse>);
static_assert(sizeof(rhi_compute::DrawIndexedIndirectArgs) == 20u &&
              alignof(rhi_compute::DrawIndexedIndirectArgs) == 4u &&
              std::is_trivially_copyable_v<rhi_compute::DrawIndexedIndirectArgs> &&
              std::is_standard_layout_v<rhi_compute::DrawIndexedIndirectArgs>);

// ---- Constexpr validator & overflow-safe arithmetic compile-time guards ---
constexpr bool CheckCheckedMathConstexpr() noexcept {
    u32 out32 = 0u;
    if (!rhi_compute::CheckedAddU32(UINT32_MAX - 1u, 1u, out32) || out32 != UINT32_MAX) {
        return false;
    }
    if (rhi_compute::CheckedAddU32(UINT32_MAX, 1u, out32)) {
        return false;
    }
    if (!rhi_compute::CheckedMulU32(65535u, 65537u, out32) || out32 != 0xFFFFFFFFu) {
        return false;
    }
    if (rhi_compute::CheckedMulU32(65536u, 65536u, out32)) {
        return false;
    }
    if (!rhi_compute::CheckedAlignUpU32(13u, 16u, out32) || out32 != 16u) {
        return false;
    }
    if (rhi_compute::CheckedAlignUpU32(13u, 0u, out32) || rhi_compute::CheckedAlignUpU32(13u, 12u, out32) ||
        rhi_compute::CheckedAlignUpU32(UINT32_MAX, 16u, out32)) {
        return false;
    }

    u64 out64 = 0u;
    if (!rhi_compute::CheckedAddU64(UINT64_MAX - 5u, 5u, out64) || out64 != UINT64_MAX) {
        return false;
    }
    if (rhi_compute::CheckedAddU64(UINT64_MAX - 5u, 6u, out64)) {
        return false;
    }
    if (!rhi_compute::CheckedMulU64(UINT64_C(1) << 32, UINT64_C(1) << 31, out64) || out64 != (UINT64_C(1) << 63)) {
        return false;
    }
    if (rhi_compute::CheckedMulU64(UINT64_C(1) << 32, UINT64_C(1) << 32, out64)) {
        return false;
    }
    if (!rhi_compute::CheckedMulAddU64(16u, 4u, 8u, out64) || out64 != 72u) {
        return false;
    }
    if (rhi_compute::CheckedMulAddU64(UINT64_MAX, 1u, 1u, out64)) {
        return false;
    }
    if (!rhi_compute::CheckedAlignUpU64(65u, 64u, out64) || out64 != 128u) {
        return false;
    }
    if (rhi_compute::CheckedAlignUpU64(65u, 0u, out64) || rhi_compute::CheckedAlignUpU64(65u, 48u, out64) ||
        rhi_compute::CheckedAlignUpU64(UINT64_MAX, 64u, out64)) {
        return false;
    }
    return true;
}
static_assert(CheckCheckedMathConstexpr(), "compute checked arithmetic constexpr invariants failed");

constexpr bool CheckFormatMathConstexpr() noexcept {
    u64 blocks = 0u;
    if (!CheckedBlockCountU64(UINT32_MAX, 4u, blocks) || blocks != (UINT64_C(1) << 30)) {
        return false;
    }
    if (CheckedBlockCountU64(16u, 0u, blocks)) {
        return false;
    }
    u64 aligned = 0u;
    if (!CheckedAlignUpMultipleU64(13u, 12u, aligned) || aligned != 24u) {
        return false;
    }
    if (CheckedAlignUpMultipleU64(13u, 0u, aligned) || CheckedAlignUpMultipleU64(UINT64_MAX, 256u, aligned)) {
        return false;
    }
    FormatInfo rgba8{};
    rgba8.blockWidth = 1u;
    rgba8.blockHeight = 1u;
    rgba8.bytesPerBlock = 4u;
    rgba8.known = true;
    u64 rowBytes = 0u;
    if (!CheckedFormatRowBytesU64(1920u, rgba8, rowBytes) || rowBytes != 7680u) {
        return false;
    }
    u64 imgBytes = 0u;
    if (!CheckedFormatImageBytesU64(1920u, 1080u, rgba8, 4u, imgBytes) || imgBytes != UINT64_C(1920) * 1080u * 16u) {
        return false;
    }
    if (CheckedFormatImageBytesU64(UINT32_MAX, UINT32_MAX, rgba8, 4u, imgBytes)) {
        return false;
    }
    ReadbackLayout layout{};
    layout.width = 4u;
    layout.height = 2u;
    layout.format = Format::RGBA8Unorm;
    layout.tightBytesPerRow = 16u;
    layout.alignedBytesPerRow = 256u;
    layout.tightTotalBytes = 32u;
    layout.alignedTotalBytes = 272u;
    layout.alignedPaddedBytes = 512u;
    layout.bufferOffset = 256u;
    layout.requiredBufferBytes = 528u;
    layout.requiredPaddedBufferBytes = 768u;
    if (!IsValidReadbackLayout(layout)) {
        return false;
    }
    layout.bufferOffset = UINT64_MAX - 100u;
    if (IsValidReadbackLayout(layout)) {
        return false;
    }
    return true;
}
static_assert(CheckFormatMathConstexpr(), "format constexpr math and ReadbackLayout invariants failed");

constexpr bool CheckResourceStateConstexpr() noexcept {
    const ResourceState validState{PipelineStage::ComputeShader, AccessFlags::StorageWrite, ResourceLayout::General};
    if (!IsValidResourceState(validState)) {
        return false;
    }
    const ResourceState badState{static_cast<PipelineStage>(UINT64_C(1) << 20), AccessFlags::StorageRead,
                                 ResourceLayout::General};
    if (IsValidResourceState(badState)) {
        return false;
    }

    Barrier bufBarrier{};
    bufBarrier.kind = ResourceKind::Buffer;
    bufBarrier.handle = MakeHandle<BufferTag>(1u, 0u, 1u).value;
    bufBarrier.bufferOffset = 64u;
    bufBarrier.bufferSize = 128u;
    bufBarrier.srcStageMask = PipelineStage::ComputeShader;
    bufBarrier.dstStageMask = PipelineStage::DrawIndirect;
    bufBarrier.srcAccessMask = AccessFlags::StorageWrite;
    bufBarrier.dstAccessMask = AccessFlags::IndirectRead;
    if (!IsValidBarrier(bufBarrier) || !BarriersEqual(bufBarrier, bufBarrier)) {
        return false;
    }
    Barrier overflowBarrier = bufBarrier;
    overflowBarrier.bufferOffset = UINT64_MAX - 64u;
    overflowBarrier.bufferSize = 128u;
    if (IsValidBarrier(overflowBarrier)) {
        return false;
    }

    const ResourceUse bufWrite = MakeBufferUse(bufBarrier.handle, 0u, 0u, PipelineStage::Transfer,
                                               AccessFlags::TransferWrite, ResourceLayout::Undefined, true);
    if (!IsValidResourceUse(bufWrite)) {
        return false;
    }
    const ResourceUse mismatchedRead = MakeBufferUse(bufBarrier.handle, 0u, 64u, PipelineStage::Transfer,
                                                     AccessFlags::TransferWrite, ResourceLayout::Undefined, false);
    if (IsValidResourceUse(mismatchedRead)) {
        return false;
    }
    const ResourceUse texUse = MakeTextureUse(MakeHandle<TextureTag>(1u, 1u, 1u).value, 0u, 1u, 0u, 1u,
                                              TextureAspect::Color, PipelineStage::FragmentShader,
                                              AccessFlags::SampledTextureRead, ResourceLayout::ShaderReadOnly, false);
    if (!IsValidResourceUse(texUse)) {
        return false;
    }
    const ResourceUse badTexUse = MakeTextureUse(MakeHandle<TextureTag>(1u, 1u, 1u).value, UINT32_MAX, 1u, 0u, 1u,
                                                 TextureAspect::Color, PipelineStage::FragmentShader,
                                                 AccessFlags::SampledTextureRead, ResourceLayout::ShaderReadOnly,
                                                 false);
    if (IsValidResourceUse(badTexUse)) {
        return false;
    }
    return true;
}
static_assert(CheckResourceStateConstexpr(), "resource_state constexpr validator invariants failed");

constexpr bool CheckComputeConstexpr() noexcept {
    u32 overflowCount = 0u;
    const rhi_compute::DrawIndexedIndirectArgs clamped =
            rhi_compute::BuildClampedIndirectArgs(6u, 100u, 64u, overflowCount);
    if (clamped.indexCount != 6u || clamped.instanceCount != 64u || overflowCount != 36u || clamped.baseVertex != 0 ||
        clamped.firstInstance != 0u) {
        return false;
    }
    DeviceCaps webglCaps{};
    webglCaps.backend = BackendType::WebGL2;
    webglCaps.features = Feature::Compute | Feature::StorageBuffer;
    const rhi_compute::ComputeCapabilities webglCompute =
            rhi_compute::BuildComputeCapabilities(GraphicsProfile::WebWebGL2, webglCaps, 1u, true);
    if (webglCompute.supportsComputeQueue || webglCompute.supportsDrawIndexedIndirect) {
        return false;
    }
    const rhi_compute::ComputeEligibilityReport webglReport =
            rhi_compute::EvaluateComputeEligibility(webglCompute, 64u, 1u, 1u, 0u, 1u, 1u, 1024u);
    if (webglReport.directInstancedEligible || webglReport.rejectionCode != nova::ErrorCode::UnsupportedPlatform) {
        return false;
    }
    DeviceCaps vkCaps{};
    vkCaps.backend = BackendType::Vulkan;
    vkCaps.features = Feature::Compute | Feature::StorageBuffer | Feature::StorageTexture;
    vkCaps.limits.maxComputeWorkgroupSizeX = 256u;
    vkCaps.limits.maxComputeWorkgroupSizeY = 256u;
    vkCaps.limits.maxComputeWorkgroupSizeZ = 64u;
    vkCaps.limits.maxStorageBufferBindingSize = 65536u;
    const rhi_compute::ComputeCapabilities vkCompute =
            rhi_compute::BuildComputeCapabilities(GraphicsProfile::AndroidVulkan, vkCaps, 2u, true);
    const rhi_compute::ComputeEligibilityReport vkReport =
            rhi_compute::EvaluateComputeEligibility(vkCompute, 64u, 1u, 1u, 4096u, 2u, 2u, 4096u);
    if (!vkReport.directInstancedEligible || !vkReport.indirectIndexedEligible) {
        return false;
    }
    const SubresourceRange validRange{TextureAspect::Color, 0u, 1u, 0u, 1u};
    const SubresourceRange badAspect{static_cast<TextureAspect>(9u), 0u, 1u, 0u, 1u};
    if (!rhi_compute::CheckTextureSubresourceBounds(4u, 2u, validRange) ||
        rhi_compute::CheckTextureSubresourceBounds(4u, 2u, badAspect)) {
        return false;
    }
    return true;
}
static_assert(CheckComputeConstexpr(), "compute_types constexpr invariants failed");

} // namespace

int main() {
#if NOVA_RHI_ENABLE_TEST_HOOKS
    const nova::rhi::DeviceCaps caps = nova::rhi::NullDevice::NullCaps();
    if (caps.backend != nova::rhi::BackendType::Null) {
        return 1;
    }
#else
    const nova::rhi::DeviceCaps caps{};
    if (caps.limits.maxBindGroups == 0u) {
        return 1;
    }
#endif
    if (nova::rhi::GetFormatCapabilities(nova::rhi::Format::RGBA8Unorm).renderAttachment != true) {
        return 2;
    }

    // Runtime verification of format readback layout and compute header validators.
    nova::rhi::ReadbackLayout rbLayout{};
    if (nova::rhi::ComputeReadbackLayout(16u, 8u, nova::rhi::Format::RGBA8Unorm, 256u, 256u, 64u, rbLayout).IsErr() ||
        !nova::rhi::IsValidReadbackLayout(rbLayout)) {
        return 3;
    }
    if (nova::rhi::ComputeReadbackLayout(UINT32_MAX, 2u, nova::rhi::Format::RGBA8Unorm, 256u, 256u, 0u, rbLayout)
                .IsOk()) {
        return 4;
    }

    const auto soaOk = nova::rhi::compute::BuildComputeSoAPageLayout(1024u, true, true, 256u);
    if (soaOk.IsErr() || soaOk.Value().alignedPageStride < soaOk.Value().rawPageBytes) {
        return 5;
    }
    if (nova::rhi::compute::BuildComputeSoAPageLayout(1024u, false, false, 12u).IsOk()) {
        return 6;
    }

    nova::rhi::compute::ComputeCapabilities compCaps{};
    compCaps.profile = nova::rhi::GraphicsProfile::AndroidVulkan;
    compCaps.backend = nova::rhi::BackendType::Vulkan;
    compCaps.deviceEpoch = 1u;
    compCaps.supportsComputeQueue = true;
    compCaps.supportsSingleGraphicsComputeQueue = true;
    compCaps.supportsStorageBuffer = true;
    compCaps.supportsStorageTexture = true;
    compCaps.minStorageBufferOffsetAlignment = 256u;
    compCaps.maxStorageBufferBindingSize = 65536u;

    nova::rhi::NormalizedBufferDesc bufDesc{};
    bufDesc.size = 4096u;
    bufDesc.usage = nova::rhi::BufferUsage::Storage;

    nova::rhi::compute::StorageBufferAccessDesc badModeAccess{};
    badModeAccess.buffer = nova::rhi::MakeHandle<nova::rhi::BufferTag>(1u, 0u, 1u);
    badModeAccess.byteOffset = 0u;
    badModeAccess.byteSize = 256u;
    badModeAccess.access = static_cast<nova::rhi::compute::ComputeAccessMode>(99u);
    badModeAccess.stages = nova::rhi::ShaderStage::Compute;
    if (nova::rhi::compute::ValidateStorageBufferAccess(badModeAccess, bufDesc, compCaps).IsOk()) {
        return 7;
    }

    nova::rhi::compute::StorageBufferAccessDesc badAlignAccess = badModeAccess;
    badAlignAccess.access = nova::rhi::compute::ComputeAccessMode::ReadWrite;
    badAlignAccess.requiredAlignment = 12u;
    if (nova::rhi::compute::ValidateStorageBufferAccess(badAlignAccess, bufDesc, compCaps).IsOk()) {
        return 8;
    }

    nova::rhi::compute::ComputeBarrier badBarrier = nova::rhi::compute::MakeComputeBufferBarrier(
            badModeAccess.buffer, UINT64_MAX - 8u, 32u, nova::rhi::compute::ComputeStageMask::ComputeShader,
            nova::rhi::compute::ComputeAccessMask::StorageWrite, nova::rhi::compute::ComputeStageMask::DrawIndirect,
            nova::rhi::compute::ComputeAccessMask::IndirectRead);
    if (nova::rhi::compute::ValidateComputeBarrier(badBarrier).IsOk()) {
        return 9;
    }

    return 0;
}
