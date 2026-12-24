#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <type_traits>

#include "compute/compute_protocol.hpp"
#include "compute/compute_reflection.hpp"
#include "compute/compute_types.hpp"
#include "core/compute_dispatch.hpp"

namespace {

using namespace nova::rhi;
using namespace nova::rhi::compute;
using namespace nova::render;

// Compile-time contract & layout invariants (strict zero-STL; adheres to P18 verify.py ALLOWED_STD_SYMS).
static_assert(kComputeContractVersion == 3u);
static_assert(kMaxComputeBindGroups == 4u && kMaxComputeBindingsPerGroup == 16u);
static_assert(kIndirectArgsAlignment == 4u && kDrawIndexedIndirectArgsSize == 20u);
static_assert(kComputeCommandStreamVersion == 1u && kMaxComputeRecordPayloadBytes == 4096u);
static_assert(kMaxDispatchBoundSlots == 16u);
static_assert(kComputeCompletionMagic == 0x4E434D50u);

static_assert(sizeof(DrawIndexedIndirectArgs) == 20u && alignof(DrawIndexedIndirectArgs) == 4u);
static_assert(std::is_trivially_copyable_v<DrawIndexedIndirectArgs> &&
              std::is_trivially_destructible_v<DrawIndexedIndirectArgs>);
static_assert(offsetof(DrawIndexedIndirectArgs, indexCount) == 0u);
static_assert(offsetof(DrawIndexedIndirectArgs, instanceCount) == 4u);
static_assert(offsetof(DrawIndexedIndirectArgs, firstIndex) == 8u);
static_assert(offsetof(DrawIndexedIndirectArgs, baseVertex) == 12u);
static_assert(offsetof(DrawIndexedIndirectArgs, firstInstance) == 16u);

static_assert(sizeof(ComputeCommandHeader) == 8u && std::is_trivially_copyable_v<ComputeCommandHeader> &&
              std::is_standard_layout_v<ComputeCommandHeader>);
static_assert(sizeof(CmdComputeBarriersPayload) == 8u && std::is_trivially_copyable_v<CmdComputeBarriersPayload> &&
              std::is_standard_layout_v<CmdComputeBarriersPayload>);
static_assert(sizeof(ComputeCompletionPayload) == 64u && std::is_trivially_copyable_v<ComputeCompletionPayload> &&
              std::is_standard_layout_v<ComputeCompletionPayload> &&
              std::is_trivially_destructible_v<ComputeCompletionPayload>);
static_assert(offsetof(ComputeCompletionPayload, magic) == 0u);
static_assert(offsetof(ComputeCompletionPayload, aliveCount) == 4u);
static_assert(offsetof(ComputeCompletionPayload, emittedCount) == 8u);
static_assert(offsetof(ComputeCompletionPayload, droppedCount) == 12u);
static_assert(offsetof(ComputeCompletionPayload, overflowCount) == 16u);
static_assert(offsetof(ComputeCompletionPayload, drainLatched) == 20u);
static_assert(offsetof(ComputeCompletionPayload, substepStart) == 24u);
static_assert(offsetof(ComputeCompletionPayload, substepEnd) == 32u);
static_assert(offsetof(ComputeCompletionPayload, firstDrainSubstep) == 40u);
static_assert(offsetof(ComputeCompletionPayload, reserved) == 48u);

static_assert(std::is_trivially_copyable_v<CmdSetComputePipelinePayload>);
static_assert(std::is_trivially_copyable_v<CmdSetComputeBindGroupPayload>);
static_assert(std::is_trivially_copyable_v<CmdDispatchPayload>);
static_assert(std::is_trivially_copyable_v<CmdCopyBufferToBufferPayload>);
static_assert(std::is_trivially_copyable_v<CmdComputeBeginRenderPassPayload>);
static_assert(std::is_trivially_copyable_v<CmdComputeEndRenderPassPayload>);
static_assert(std::is_trivially_copyable_v<CmdDrawIndexedDirectPayload>);
static_assert(std::is_trivially_copyable_v<CmdDrawIndexedIndirectSinglePayload>);
static_assert(std::is_trivially_copyable_v<ComputeCompletionSummary>);
static_assert(std::is_trivially_copyable_v<RetiredComputePage>);
static_assert(std::is_trivially_copyable_v<ComputeBindingReflection>);

static_assert(ComputeRecordStride(sizeof(CmdSetComputePipelinePayload)) % kCommandRecordAlignment == 0u);
static_assert(ComputeRecordStride(sizeof(CmdSetComputeBindGroupPayload)) % kCommandRecordAlignment == 0u);
static_assert(ComputeRecordStride(sizeof(CmdDispatchPayload)) % kCommandRecordAlignment == 0u);
static_assert(ComputeRecordStride(sizeof(CmdComputeBarriersPayload)) % kCommandRecordAlignment == 0u);
static_assert(ComputeRecordStride(sizeof(CmdCopyBufferToBufferPayload)) % kCommandRecordAlignment == 0u);
static_assert(ComputeRecordStride(sizeof(CmdComputeBeginRenderPassPayload)) % kCommandRecordAlignment == 0u);
static_assert(ComputeRecordStride(sizeof(CmdComputeEndRenderPassPayload)) % kCommandRecordAlignment == 0u);
static_assert(ComputeRecordStride(sizeof(CmdDrawIndexedDirectPayload)) % kCommandRecordAlignment == 0u);
static_assert(ComputeRecordStride(sizeof(CmdDrawIndexedIndirectSinglePayload)) % kCommandRecordAlignment == 0u);
static_assert(ComputeRecordStride(kMaxComputeRecordPayloadBytes + 1u) == 0u);

// Ownership / move-only invariants for heap-owning protocol & dispatch types.
static_assert(!std::is_copy_constructible_v<ComputeCommandBuffer> &&
              std::is_move_constructible_v<ComputeCommandBuffer> &&
              std::is_nothrow_move_constructible_v<ComputeCommandBuffer>);
static_assert(!std::is_copy_constructible_v<ComputeCommandEncoder> &&
              !std::is_move_constructible_v<ComputeCommandEncoder>);
static_assert(!std::is_copy_constructible_v<ComputePreflightContext> &&
              !std::is_move_constructible_v<ComputePreflightContext>);
static_assert(!std::is_copy_constructible_v<ComputeDispatchSession> &&
              !std::is_move_constructible_v<ComputeDispatchSession>);

[[nodiscard]] constexpr bool VerifyP18ConstexprInvariants() noexcept {
    u32 out32 = 0u;
    if (!CheckedAddU32(10u, 20u, out32) || out32 != 30u || CheckedAddU32(UINT32_MAX, 1u, out32)) {
        return false;
    }
    if (!CheckedMulU32(16u, 32u, out32) || out32 != 512u || CheckedMulU32(0x10000u, 0x10000u, out32)) {
        return false;
    }
    if (!CheckedAlignUpU32(257u, 256u, out32) || out32 != 512u || CheckedAlignUpU32(UINT32_MAX, 256u, out32) ||
        CheckedAlignUpU32(16u, 3u, out32)) {
        return false;
    }
    u64 out64 = 0u;
    if (!CheckedMulAddU64(64u, 128u, 64u, out64) || out64 != 8256u ||
        CheckedMulAddU64(UINT64_MAX / 2u, 3u, 0u, out64) || CheckedMulAddU64(1u, UINT64_MAX, 1u, out64)) {
        return false;
    }
    if (!IsBaseNonComputeProfile(GraphicsProfile::WebWebGL2) ||
        !IsBaseNonComputeProfile(GraphicsProfile::AndroidGLES3) ||
        IsBaseNonComputeProfile(GraphicsProfile::WindowsD3D12) ||
        IsBaseNonComputeProfile(GraphicsProfile::AndroidVulkan) ||
        IsBaseNonComputeProfile(GraphicsProfile::IosMetal)) {
        return false;
    }
    if (ComputeResourceMetalKind(ComputeResourceKind::ReadWriteStorageBuffer) != 1u ||
        ComputeResourceMetalKind(ComputeResourceKind::ReadOnlyStorageTexture) != 2u ||
        ComputeResourceMetalKind(ComputeResourceKind::Sampler) != 3u ||
        ComputeResourceMetalKind(static_cast<ComputeResourceKind>(99u)) != 0u) {
        return false;
    }
    if (!IsStorageResourceKind(ComputeResourceKind::ReadWriteStorageBuffer) ||
        !IsWritableStorageKind(ComputeResourceKind::ReadWriteStorageTexture) ||
        IsWritableStorageKind(ComputeResourceKind::ReadOnlyStorageBuffer) ||
        IsValidComputeResourceKind(static_cast<ComputeResourceKind>(7u))) {
        return false;
    }
    u32 overflow = 0u;
    const DrawIndexedIndirectArgs clamped = BuildClampedIndirectArgs(6u, 90u, 64u, overflow);
    if (clamped.indexCount != 6u || clamped.instanceCount != 64u || overflow != 26u || clamped.baseVertex != 0 ||
        clamped.firstInstance != 0u) {
        return false;
    }
    const DrawIndexedIndirectArgs zeroArgs = BuildClampedIndirectArgs(6u, 0u, 64u, overflow);
    if (zeroArgs.instanceCount != 0u || overflow != 0u) {
        return false;
    }
    DeviceCaps webDev{};
    webDev.backend = BackendType::WebGL2;
    webDev.features = Feature::Compute | Feature::StorageBuffer;
    const ComputeCapabilities webCaps = BuildComputeCapabilities(GraphicsProfile::WebWebGL2, webDev, 1u, true);
    if (webCaps.supportsComputeQueue || webCaps.supportsDrawIndexedIndirect) {
        return false;
    }
    DeviceCaps vkDev{};
    vkDev.backend = BackendType::Vulkan;
    vkDev.features = Feature::Compute | Feature::StorageBuffer | Feature::MultiDrawIndirect | Feature::IndirectDrawCount;
    vkDev.limits.maxComputeWorkgroupSizeX = 256u;
    vkDev.limits.maxComputeWorkgroupSizeY = 256u;
    vkDev.limits.maxComputeWorkgroupSizeZ = 64u;
    vkDev.limits.maxStorageBufferBindingSize = 1024u * 1024u;
    const ComputeCapabilities vkCaps = BuildComputeCapabilities(GraphicsProfile::AndroidVulkan, vkDev, 1u, false);
    if (!vkCaps.supportsComputeQueue || vkCaps.supportsDrawIndexedIndirect) {
        return false;
    }
    const ComputeEligibilityReport elig = EvaluateComputeEligibility(vkCaps, 64u, 1u, 1u, 0u, 2u, 2u, 4096u);
    if (!elig.directInstancedEligible || elig.indirectIndexedEligible) {
        return false;
    }
    return true;
}

static_assert(VerifyP18ConstexprInvariants());

} // namespace

int main() {
    u32 checks = 0u;
    bool ok = true;

    const u64 digest = ComputeCommandProtocolDigest();
    const u64 digestRepeat = ComputeCommandProtocolDigest();
    ok = ok && (digest != 0u) && (digest == digestRepeat);
    ++checks;

    ok = ok && (FindComputeCommandOpSpec(0u) == nullptr) && (FindComputeCommandOpSpec(10u) == nullptr);
    for (u16 op = 1u; op <= static_cast<u16>(ComputeCommandOp::DrawIndexedIndirectSingle); ++op) {
        const ComputeCommandOpSpec* spec = FindComputeCommandOpSpec(op);
        ok = ok && (spec != nullptr) && (static_cast<u16>(spec->op) == op) && (spec->payloadSize > 0u) &&
             (ComputeRecordStride(spec->payloadSize) >= sizeof(ComputeCommandHeader) + spec->payloadSize);
    }
    ++checks;

    ok = ok && IsPayloadFormatValidForProfile(GraphicsProfile::WindowsD3D12, BackendType::D3D12,
                                              ComputePayloadFormat::Dxil);
    ok = ok && IsPayloadFormatValidForProfile(GraphicsProfile::AndroidVulkan, BackendType::Vulkan,
                                              ComputePayloadFormat::Spirv13);
    ok = ok && IsPayloadFormatValidForProfile(GraphicsProfile::IosMetal, BackendType::Metal,
                                              ComputePayloadFormat::MetalLib);
    ok = ok && !IsPayloadFormatValidForProfile(GraphicsProfile::WebWebGL2, BackendType::WebGL2,
                                               ComputePayloadFormat::Spirv13);
    ok = ok && !IsPayloadFormatValidForProfile(GraphicsProfile::AndroidGLES3, BackendType::WebGL2,
                                               ComputePayloadFormat::Spirv13);
    ok = ok && !IsPayloadFormatValidForProfile(GraphicsProfile::WindowsD3D12, BackendType::D3D12,
                                               ComputePayloadFormat::Spirv13);
    ++checks;

    printf("P18 purity probe digest=0x%016llx checks=%u ok=%d\n", static_cast<unsigned long long>(digest), checks,
           ok ? 1 : 0);
    return ok ? 0 : 1;
}
