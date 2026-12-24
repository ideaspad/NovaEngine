#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "compute/compute_protocol.hpp"
#include "compute/compute_reflection.hpp"
#include "compute/compute_types.hpp"
#include "core/compute_dispatch.hpp"
#include "test_harness.hpp"

namespace {

using namespace nova;
using namespace nova::rhi;
using namespace nova::rhi::compute;
using namespace nova::rhi::test;
using namespace nova::render;

[[nodiscard]] Digest256 MakeTestDigest(u8 seed) noexcept {
    Digest256 d{};
    for (u32 i = 0; i < 32u; ++i) {
        d.bytes[i] = static_cast<u8>((seed + i * 7u) | 1u);
    }
    return d;
}

[[nodiscard]] DeviceCaps MakeComputeDeviceCaps(BackendType backend, Feature extraFeatures = Feature::None) noexcept {
    DeviceCaps caps{};
    caps.backend = backend;
    caps.tier = DeviceTier::Tier2;
    caps.features = Feature::Compute | Feature::StorageBuffer | Feature::StorageTexture | extraFeatures;
    caps.limits.maxStorageBufferBindingSize = 16u * 1024u * 1024u;
    caps.limits.minStorageBufferOffsetAlignment = 256u;
    caps.limits.maxComputeWorkgroupSizeX = 256u;
    caps.limits.maxComputeWorkgroupSizeY = 256u;
    caps.limits.maxComputeWorkgroupSizeZ = 64u;
    return caps;
}

[[nodiscard]] ComputeCapabilities MakeValidComputeCaps(u32 epoch = 1u, bool singleIndirect = true) noexcept {
    const DeviceCaps dev = MakeComputeDeviceCaps(BackendType::D3D12);
    return BuildComputeCapabilities(GraphicsProfile::WindowsD3D12, dev, epoch, singleIndirect, 256u, 32768u, 65535u, 8u,
                                    8u, 4u, 4u, 65536u);
}

[[nodiscard]] NormalizedBufferDesc MakeStorageBufferDesc(u64 sizeBytes, BufferUsage extra = BufferUsage::None) noexcept {
    NormalizedBufferDesc d{};
    d.usage = BufferUsage::Storage | BufferUsage::CopySrc | BufferUsage::CopyDst | extra;
    d.memory = MemoryType::GPUOnly;
    d.size = sizeBytes;
    return d;
}

// Reference 65-item compute kernel (workgroup size 64):
// Workgroup 0 processes globalIdX 0..63; Workgroup 1 thread 0 processes globalIdX 64 (last legal item);
// Workgroup 1 threads 1..63 (globalIdX 65..127) exit early without touching trailing sentinels!
void KernelWrite65Items(const ComputeInvocationContext& ctx, void* userData) noexcept {
    (void)userData;
    if (ctx.globalIdX >= ctx.logicalItemCount) {
        return;
    }
    if (ctx.boundSlots.Size() < 2u) {
        return;
    }
    const StorageBufferAccessDesc& stateAcc = ctx.boundSlots[0].bufferAccess;
    const StorageBufferAccessDesc& visAcc = ctx.boundSlots[1].bufferAccess;

    u8* stateBase = ctx.ResolveBufferBytes(stateAcc.buffer, stateAcc.byteOffset, stateAcc.byteSize);
    u8* visBase = ctx.ResolveBufferBytes(visAcc.buffer, visAcc.byteOffset, visAcc.byteSize);
    if (stateBase == nullptr || visBase == nullptr) {
        return;
    }
    const u32 elemIdx = ctx.globalIdX;
    const u32 value = (elemIdx + 1u) * 100u + 7u;
    memcpy(stateBase + static_cast<size_t>(elemIdx) * sizeof(u32), &value, sizeof(u32));
    memcpy(visBase + static_cast<size_t>(elemIdx) * sizeof(u32), &elemIdx, sizeof(u32));
}

// Second-stage compute kernel: publishes visibleCount + clamped single indirect draw args + optional completion summary.
struct PublishDrawArgsUserData {
    u32 indexCount = 6u;
    u32 rawVisibleCount = 65u;
    u32 maxVisibleCapacity = 128u;
    u32 overflowObserved = 0u;
    bool writeSummary = false;
    ComputeCompletionPayload summaryPayload{};
};

void KernelPublishDrawAndSummary(const ComputeInvocationContext& ctx, void* userData) noexcept {
    if (ctx.globalIdX != 0u || userData == nullptr) {
        return;
    }
    PublishDrawArgsUserData* cfg = static_cast<PublishDrawArgsUserData*>(userData);
    if (ctx.boundSlots.Size() < 2u) {
        return;
    }
    const StorageBufferAccessDesc& countAcc = ctx.boundSlots[0].bufferAccess;
    const StorageBufferAccessDesc& indAcc = ctx.boundSlots[1].bufferAccess;
    u8* countBase = ctx.ResolveBufferBytes(countAcc.buffer, countAcc.byteOffset, countAcc.byteSize);
    u8* indBase = ctx.ResolveBufferBytes(indAcc.buffer, indAcc.byteOffset, indAcc.byteSize);
    if (countBase != nullptr && countAcc.byteSize >= sizeof(u32)) {
        const u32 clamped = cfg->rawVisibleCount < cfg->maxVisibleCapacity ? cfg->rawVisibleCount
                                                                           : cfg->maxVisibleCapacity;
        memcpy(countBase, &clamped, sizeof(u32));
    }
    if (indBase != nullptr && indAcc.byteSize >= sizeof(DrawIndexedIndirectArgs)) {
        const DrawIndexedIndirectArgs args = BuildClampedIndirectArgs(cfg->indexCount, cfg->rawVisibleCount,
                                                                      cfg->maxVisibleCapacity, cfg->overflowObserved);
        memcpy(indBase, &args, sizeof(args));
    }
    if (cfg->writeSummary && ctx.boundSlots.Size() >= 3u) {
        const StorageBufferAccessDesc& sumAcc = ctx.boundSlots[2].bufferAccess;
        u8* sumBase = ctx.ResolveBufferBytes(sumAcc.buffer, sumAcc.byteOffset, sumAcc.byteSize);
        if (sumBase != nullptr && sumAcc.byteSize >= sizeof(ComputeCompletionPayload)) {
            memcpy(sumBase, &cfg->summaryPayload, sizeof(ComputeCompletionPayload));
        }
    }
}

void CaseCheckedArithmeticAndSoAPageLayout(TestContext& ctx) {
    // particle-compute.md §3: capacity 128 -> base 7744 B (aligned 256 -> 7936 B),
    // custom1+custom2 -> 11840 B (aligned 256 -> 12032 B).
    const Result<ComputeSoAPageLayout> baseRes = BuildComputeSoAPageLayout(128u, false, false, 256u);
    NOVA_CHECK(ctx, baseRes.IsOk());
    if (baseRes.IsOk()) {
        const ComputeSoAPageLayout& l = baseRes.Value();
        NOVA_CHECK(ctx, l.headerBytes == 64u);
        NOVA_CHECK(ctx, l.positionOffset == 64u);
        NOVA_CHECK(ctx, l.velocityOffset == 1088u);
        NOVA_CHECK(ctx, l.lifetimeOffset == 2112u);
        NOVA_CHECK(ctx, l.birthSeqOffset == 3136u);
        NOVA_CHECK(ctx, l.rotationOffset == 4160u);
        NOVA_CHECK(ctx, l.sizeOffset == 5184u);
        NOVA_CHECK(ctx, l.colorOffset == 6208u);
        NOVA_CHECK(ctx, l.birthStepOffset == 6720u);
        NOVA_CHECK(ctx, l.rawPageBytes == 7744u);
        NOVA_CHECK(ctx, l.alignedPageStride == 7936u);
    }

    const Result<ComputeSoAPageLayout> fullRes = BuildComputeSoAPageLayout(128u, true, true, 256u);
    NOVA_CHECK(ctx, fullRes.IsOk());
    if (fullRes.IsOk()) {
        const ComputeSoAPageLayout& l = fullRes.Value();
        NOVA_CHECK(ctx, l.custom1Offset == 7744u);
        NOVA_CHECK(ctx, l.custom2Offset == 9792u);
        NOVA_CHECK(ctx, l.rawPageBytes == 11840u);
        NOVA_CHECK(ctx, l.alignedPageStride == 12032u);
    }

    // Custom2 only sits immediately after birthStepOffset (7744) with raw size 9792.
    const Result<ComputeSoAPageLayout> c2Only = BuildComputeSoAPageLayout(128u, false, true, 256u);
    NOVA_CHECK(ctx, c2Only.IsOk());
    if (c2Only.IsOk()) {
        NOVA_CHECK(ctx, c2Only.Value().custom2Offset == 7744u);
        NOVA_CHECK(ctx, c2Only.Value().rawPageBytes == 9792u);
    }

    // Overflow & invalid alignment rejections.
    u64 tmp = 0;
    NOVA_CHECK(ctx, !nova::rhi::compute::CheckedAddU64(UINT64_MAX - 4u, 8u, tmp));
    NOVA_CHECK(ctx, !nova::rhi::compute::CheckedMulU64(UINT64_MAX / 2u + 2u, 2u, tmp));
    NOVA_CHECK(ctx, !nova::rhi::compute::CheckedAlignUpU64(UINT64_MAX - 3u, 256u, tmp));
    NOVA_CHECK(ctx, !nova::rhi::compute::CheckByteRangeU64(256u, UINT64_MAX - 4u, 20u));
    NOVA_CHECK(ctx, BuildComputeSoAPageLayout(0u, false, false, 256u).IsErr());
    NOVA_CHECK(ctx, BuildComputeSoAPageLayout(128u, false, false, 12u).IsErr());
}

void CaseCapabilitiesAndSingleIndirectProbe(TestContext& ctx) {
    // 1. WebGL2 and Android GLES3 NEVER qualify for compute even if feature bits were erroneously set.
    const DeviceCaps bogusWeb = MakeComputeDeviceCaps(BackendType::WebGL2);
    const ComputeCapabilities webCaps =
            BuildComputeCapabilities(GraphicsProfile::WebWebGL2, bogusWeb, 1u, true);
    const ComputeEligibilityReport webElig = EvaluateComputeEligibility(webCaps, 64u, 1u, 1u, 0u, 2u, 2u, 4096u);
    NOVA_CHECK(ctx, !webElig.directInstancedEligible);
    NOVA_CHECK(ctx, !webElig.indirectIndexedEligible);
    NOVA_CHECK(ctx, webElig.rejectionCode == ErrorCode::UnsupportedPlatform);

    const DeviceCaps glesDev = MakeComputeDeviceCaps(BackendType::WebGL2);
    const ComputeCapabilities glesCaps =
            BuildComputeCapabilities(GraphicsProfile::AndroidGLES3, glesDev, 1u, true);
    NOVA_CHECK(ctx, !EvaluateComputeEligibility(glesCaps, 64u, 1u, 1u, 0u, 2u, 2u, 4096u).directInstancedEligible);

    // 2. Single DrawIndexedIndirect MUST NOT be inferred from MultiDrawIndirect or IndirectDrawCount!
    const DeviceCaps multiOnly =
            MakeComputeDeviceCaps(BackendType::Vulkan, Feature::MultiDrawIndirect | Feature::IndirectDrawCount);
    const ComputeCapabilities vkNoSingleIndirect = BuildComputeCapabilities(
            GraphicsProfile::AndroidVulkan, multiOnly, 2u, /*probedSingleDrawIndexedIndirect=*/false);
    NOVA_CHECK(ctx, !vkNoSingleIndirect.supportsDrawIndexedIndirect);
    const ComputeEligibilityReport vkElig =
            EvaluateComputeEligibility(vkNoSingleIndirect, 64u, 1u, 1u, 0u, 2u, 2u, 4096u);
    // Direct instanced qualifies independently when single indirect is unsupported.
    NOVA_CHECK(ctx, vkElig.directInstancedEligible);
    NOVA_CHECK(ctx, !vkElig.indirectIndexedEligible);

    // 3. Explicit single indirect probe enables both.
    const ComputeCapabilities d3dCaps = MakeValidComputeCaps(3u, true);
    const ComputeEligibilityReport d3dElig = EvaluateComputeEligibility(d3dCaps, 64u, 1u, 1u, 1024u, 2u, 2u, 4096u);
    NOVA_CHECK(ctx, d3dElig.directInstancedEligible);
    NOVA_CHECK(ctx, d3dElig.indirectIndexedEligible);

    // 4. Epoch 0 rejected.
    const ComputeCapabilities zeroEpoch = MakeValidComputeCaps(0u, true);
    NOVA_CHECK(ctx, !EvaluateComputeEligibility(zeroEpoch, 64u, 1u, 1u, 0u, 1u, 1u, 256u).directInstancedEligible);
}

void CaseWorkgroupAndStorageReflectionValidation(TestContext& ctx) {
    const ComputeCapabilities caps = MakeValidComputeCaps(1u, true);

    ComputeBindingReflection validBindings[2]{};
    validBindings[0].group = 0u;
    validBindings[0].binding = 0u;
    validBindings[0].kind = ComputeResourceKind::ReadWriteStorageBuffer;
    validBindings[0].access = ComputeAccessMode::ReadWrite;
    validBindings[0].stages = ShaderStage::Compute;
    validBindings[0].alignment = 4u;
    validBindings[0].minByteSize = 260u;
    validBindings[0].elementStride = 4u;
    validBindings[0].physicalSlot = 0u;
    validBindings[0].memberLayoutHash = UINT64_C(0x1122334455667788);

    validBindings[1].group = 0u;
    validBindings[1].binding = 1u;
    validBindings[1].kind = ComputeResourceKind::ReadWriteStorageBuffer;
    validBindings[1].access = ComputeAccessMode::ReadWrite;
    validBindings[1].stages = ShaderStage::Compute;
    validBindings[1].alignment = 4u;
    validBindings[1].minByteSize = 260u;
    validBindings[1].elementStride = 4u;
    validBindings[1].physicalSlot = 1u;
    validBindings[1].memberLayoutHash = UINT64_C(0xAABBCCDDEEFF0011);

    ComputeKernelReflection kernel{};
    kernel.variantKey = StringView("cs_sim_64_v1");
    kernel.kernelId = StringView("vfx.sim65");
    kernel.entryPoint = StringView("computeMain");
    kernel.stage = ShaderStage::Compute;
    kernel.workgroupSizeX = 64u;
    kernel.workgroupSizeY = 1u;
    kernel.workgroupSizeZ = 1u;
    kernel.sharedMemoryBytes = 1024u;
    kernel.requiredCapabilities = ComputeCapabilityBits::Compute | ComputeCapabilityBits::StorageBuffer;
    kernel.payloadFormat = ComputePayloadFormat::Dxil;
    kernel.payloadByteSize = 512u;
    kernel.layoutDigest = MakeTestDigest(1u);
    kernel.reflectionDigest = MakeTestDigest(2u);
    kernel.payloadDigest = MakeTestDigest(3u);
    kernel.outputLayoutDigest = MakeTestDigest(4u);
    kernel.bindings = Span<const ComputeBindingReflection>(validBindings, 2u);

    ComputeReflectionDiagnostic diag{};
    NOVA_CHECK(ctx, ValidateComputeKernelReflection(kernel, caps, &diag).IsOk());

    // Valid purpose pairing compute write -> vertex read with identical stride/alignment/hash.
    StringView stageSeq[1] = {StringView("vfx.sim65")};
    ComputeBindingReflection vsReadBindings[1]{};
    vsReadBindings[0].group = 0u;
    vsReadBindings[0].binding = 0u;
    vsReadBindings[0].kind = ComputeResourceKind::ReadOnlyStorageBuffer;
    vsReadBindings[0].access = ComputeAccessMode::ReadOnly;
    vsReadBindings[0].stages = ShaderStage::Vertex;
    vsReadBindings[0].alignment = 4u;
    vsReadBindings[0].minByteSize = 260u;
    vsReadBindings[0].elementStride = 4u;
    vsReadBindings[0].physicalSlot = 0u;
    vsReadBindings[0].memberLayoutHash = UINT64_C(0x1122334455667788);

    ComputePurposeReflection purpose{};
    purpose.purposeId = StringView("vfx.group20.compute");
    purpose.effectVersion = 1u;
    purpose.dependencyGroupId = 20u;
    purpose.attributeMask = 0xFFu;
    purpose.stageSequence = Span<const StringView>(stageSeq, 1u);
    purpose.workgroupVariant = 64u;
    purpose.statePageLayoutDigest = MakeTestDigest(5u);
    purpose.outputPageLayoutDigest = kernel.outputLayoutDigest;
    purpose.materialPurposeId = StringView("vfx.mat.quad");
    purpose.drawMode = ComputeDrawMode::IndirectIndexed;
    purpose.vertexReadBindings = Span<const ComputeBindingReflection>(vsReadBindings, 1u);

    ComputeShaderSectionDesc section{};
    section.buildId = StringView("build-p18-test");
    section.targetProfile = GraphicsProfile::WindowsD3D12;
    section.backend = BackendType::D3D12;
    section.toolchainDigest = MakeTestDigest(9u);
    section.kernels = Span<const ComputeKernelReflection>(&kernel, 1u);
    section.purposes = Span<const ComputePurposeReflection>(&purpose, 1u);
    NOVA_CHECK(ctx, ValidateComputeShaderSection(section, caps, &diag).IsOk());

    // Negative 1: Zero workgroup dimension rejected.
    ComputeKernelReflection badWg = kernel;
    badWg.workgroupSizeX = 0u;
    NOVA_CHECK(ctx, ValidateComputeKernelReflection(badWg, caps, &diag).IsErr());

    // Negative 2: Workgroup total invocations > caps.maxWorkgroupInvocations (256).
    ComputeKernelReflection hugeWg = kernel;
    hugeWg.workgroupSizeX = 64u;
    hugeWg.workgroupSizeY = 8u;
    NOVA_CHECK(ctx, ValidateComputeKernelReflection(hugeWg, caps, &diag).Code() == ErrorCode::OutOfCapacity);

    // Negative 3: Shared memory exceeds device limit.
    ComputeKernelReflection hugeShared = kernel;
    hugeShared.sharedMemoryBytes = caps.maxSharedMemoryBytes + 4u;
    NOVA_CHECK(ctx, ValidateComputeKernelReflection(hugeShared, caps, &diag).Code() == ErrorCode::OutOfCapacity);

    // Negative 4: Physical slot collision rejected.
    ComputeBindingReflection slotConflict[2] = {validBindings[0], validBindings[1]};
    slotConflict[1].physicalSlot = slotConflict[0].physicalSlot;
    ComputeKernelReflection badSlotKernel = kernel;
    badSlotKernel.bindings = Span<const ComputeBindingReflection>(slotConflict, 2u);
    NOVA_CHECK(ctx, ValidateComputeKernelReflection(badSlotKernel, caps, &diag).Code() == ErrorCode::DuplicateKey);

    // Negative 5: Undeclared write on ReadOnlyStorageBuffer rejected.
    ComputeBindingReflection badPerm[2] = {validBindings[0], validBindings[1]};
    badPerm[0].kind = ComputeResourceKind::ReadOnlyStorageBuffer;
    badPerm[0].access = ComputeAccessMode::ReadWrite;
    ComputeKernelReflection badPermKernel = kernel;
    badPermKernel.bindings = Span<const ComputeBindingReflection>(badPerm, 2u);
    NOVA_CHECK(ctx, ValidateComputeKernelReflection(badPermKernel, caps, &diag).Code() == ErrorCode::IncompatibleContent);

    // Negative 6: Zero digest rejected.
    ComputeKernelReflection zeroDigest = kernel;
    zeroDigest.reflectionDigest = Digest256{};
    NOVA_CHECK(ctx, ValidateComputeKernelReflection(zeroDigest, caps, &diag).IsErr());

    // Negative 7: Non-empty compute section on WebGL2 rejected; explicit empty WebGL2 section accepted.
    ComputeShaderSectionDesc webSection = section;
    webSection.targetProfile = GraphicsProfile::WebWebGL2;
    webSection.backend = BackendType::WebGL2;
    const ComputeCapabilities webCaps = BuildComputeCapabilities(
            GraphicsProfile::WebWebGL2, MakeComputeDeviceCaps(BackendType::WebGL2), 1u, false);
    NOVA_CHECK(ctx, ValidateComputeShaderSection(webSection, webCaps, &diag).Code() == ErrorCode::UnsupportedPlatform);
    webSection.kernels = {};
    webSection.purposes = {};
    NOVA_CHECK(ctx, ValidateComputeShaderSection(webSection, webCaps, &diag).IsOk());

    // Negative 8: Vertex consumer stride mismatch against compute writer rejected.
    ComputeBindingReflection badVsStride[1] = {vsReadBindings[0]};
    badVsStride[0].elementStride = 8u; // compute writer is 4B!
    ComputePurposeReflection badPurpose = purpose;
    badPurpose.vertexReadBindings = Span<const ComputeBindingReflection>(badVsStride, 1u);
    NOVA_CHECK(ctx, ValidateComputePurposeReflection(badPurpose, Span<const ComputeKernelReflection>(&kernel, 1u), caps,
                                                     &diag)
                            .Code() == ErrorCode::IncompatibleContent);

    // Negative 9: Writable storage in Vertex stage rejected.
    ComputeBindingReflection badVsWrite[1] = {vsReadBindings[0]};
    badVsWrite[0].kind = ComputeResourceKind::ReadWriteStorageBuffer;
    badVsWrite[0].access = ComputeAccessMode::ReadWrite;
    badPurpose.vertexReadBindings = Span<const ComputeBindingReflection>(badVsWrite, 1u);
    NOVA_CHECK(ctx, ValidateComputePurposeReflection(badPurpose, Span<const ComputeKernelReflection>(&kernel, 1u), caps,
                                                     &diag)
                            .Code() == ErrorCode::IncompatibleContent);
}

void CaseOutOfPassDispatchCommandProtocol(TestContext& ctx) {
    TestAllocator alloc;
    const ComputeCapabilities caps = MakeValidComputeCaps(1u, true);
    const ComputePipelineHandle pipe = MakeHandle<ComputePipelineTag>(1u, 1u, 1u);
    const TextureViewHandle rtView = MakeHandle<TextureViewTag>(1u, 1u, 1u);

    ComputeBindingReflection kBind[1]{};
    kBind[0].group = 0u;
    kBind[0].binding = 0u;
    kBind[0].kind = ComputeResourceKind::ReadWriteStorageBuffer;
    kBind[0].access = ComputeAccessMode::ReadWrite;
    kBind[0].stages = ShaderStage::Compute;
    kBind[0].alignment = 4u;
    kBind[0].minByteSize = 64u;
    kBind[0].elementStride = 4u;
    kBind[0].physicalSlot = 0u;

    ComputeKernelReflection kernel{};
    kernel.kernelId = StringView("k.nop");
    kernel.entryPoint = StringView("main");
    kernel.stage = ShaderStage::Compute;
    kernel.workgroupSizeX = 64u;
    kernel.workgroupSizeY = 1u;
    kernel.workgroupSizeZ = 1u;
    kernel.requiredCapabilities = ComputeCapabilityBits::Compute | ComputeCapabilityBits::StorageBuffer;
    kernel.payloadFormat = ComputePayloadFormat::Dxil;
    kernel.payloadByteSize = 64u;
    kernel.layoutDigest = MakeTestDigest(10u);
    kernel.reflectionDigest = MakeTestDigest(11u);
    kernel.payloadDigest = MakeTestDigest(12u);
    kernel.outputLayoutDigest = MakeTestDigest(13u);
    kernel.bindings = Span<const ComputeBindingReflection>(kBind, 1u);

    // Negative 1: Dispatch inside an open render pass MUST fail preflight!
    {
        ComputeCommandEncoder enc;
        NOVA_CHECK(ctx, enc.Initialize(alloc.Context(), 1u).IsOk());
        NOVA_CHECK(ctx, enc.BeginRenderPass(1u, rtView).IsOk());
        NOVA_CHECK(ctx, enc.Dispatch(1u, 1u, 1u, 64u, 64u).IsOk());
        NOVA_CHECK(ctx, enc.EndRenderPass(1u).IsOk());
        Result<ComputeCommandBuffer> cb = enc.Finish();
        NOVA_CHECK(ctx, cb.IsOk());
        const ComputePreflightResult pre = PreflightComputeCommandBuffer(
                alloc.Context(), cb.Value(), caps, Span<const ComputeKernelReflection>(&kernel, 1u), {});
        NOVA_CHECK(ctx, !pre.ok);
        NOVA_CHECK(ctx, pre.code == ErrorCode::InvalidState);
    }

    // Negative 2: SetComputePipeline inside an open render pass MUST fail preflight!
    {
        ComputeCommandEncoder enc;
        NOVA_CHECK(ctx, enc.Initialize(alloc.Context(), 1u).IsOk());
        NOVA_CHECK(ctx, enc.BeginRenderPass(1u, rtView).IsOk());
        NOVA_CHECK(ctx, enc.SetComputePipeline(pipe, 0u).IsOk());
        NOVA_CHECK(ctx, enc.EndRenderPass(1u).IsOk());
        Result<ComputeCommandBuffer> cb = enc.Finish();
        NOVA_CHECK(ctx, cb.IsOk());
        const ComputePreflightResult pre = PreflightComputeCommandBuffer(
                alloc.Context(), cb.Value(), caps, Span<const ComputeKernelReflection>(&kernel, 1u), {});
        NOVA_CHECK(ctx, !pre.ok);
        NOVA_CHECK(ctx, pre.code == ErrorCode::InvalidState);
    }

    // Negative 3: DrawIndexedDirect outside render pass MUST fail preflight!
    {
        ComputeCommandEncoder enc;
        NOVA_CHECK(ctx, enc.Initialize(alloc.Context(), 1u).IsOk());
        DirectInstancedDrawDesc dd{};
        dd.indexCount = 6u;
        dd.maxInstanceCapacity = 65u;
        NOVA_CHECK(ctx, enc.DrawIndexedDirect(dd, 3u).IsOk());
        Result<ComputeCommandBuffer> cb = enc.Finish();
        NOVA_CHECK(ctx, cb.IsOk());
        const ComputePreflightResult pre = PreflightComputeCommandBuffer(
                alloc.Context(), cb.Value(), caps, Span<const ComputeKernelReflection>(&kernel, 1u), {});
        NOVA_CHECK(ctx, !pre.ok);
        NOVA_CHECK(ctx, pre.code == ErrorCode::InvalidState);
    }

    // Negative 4: Unclosed render pass rejected.
    {
        ComputeCommandEncoder enc;
        NOVA_CHECK(ctx, enc.Initialize(alloc.Context(), 1u).IsOk());
        NOVA_CHECK(ctx, enc.BeginRenderPass(1u, rtView).IsOk());
        Result<ComputeCommandBuffer> cb = enc.Finish();
        NOVA_CHECK(ctx, cb.IsOk());
        const ComputePreflightResult pre = PreflightComputeCommandBuffer(
                alloc.Context(), cb.Value(), caps, Span<const ComputeKernelReflection>(&kernel, 1u), {});
        NOVA_CHECK(ctx, !pre.ok);
        NOVA_CHECK(ctx, pre.code == ErrorCode::InvalidState);
    }

    // Negative 5: Corrupted stream (non-zero padding byte & bad protocol digest) rejected.
    {
        u8 badBytes[64]{};
        ComputeCommandHeader hdr{};
        hdr.op = static_cast<u16>(ComputeCommandOp::SetComputePipeline);
        hdr.flags = 0u;
        hdr.payloadSize = static_cast<u32>(sizeof(CmdSetComputePipelinePayload));
        memcpy(badBytes, &hdr, sizeof(hdr));
        badBytes[63] = 0xABu; // Non-zero padding byte!
        Result<ComputeCommandBuffer> syn = ComputeCommandBuffer::CreateSynthetic(
                alloc.Context(), Span<const u8>(badBytes, 64u), {}, {}, 1u, 1u);
        NOVA_CHECK(ctx, syn.IsOk());
        const ComputePreflightResult pre = PreflightComputeCommandBuffer(
                alloc.Context(), syn.Value(), caps, Span<const ComputeKernelReflection>(&kernel, 1u), {});
        NOVA_CHECK(ctx, !pre.ok);
        NOVA_CHECK(ctx, pre.code == ErrorCode::InvalidArgument);

        // Wrong protocol digest rejected with VersionMismatch.
        badBytes[63] = 0u;
        Result<ComputeCommandBuffer> badProto = ComputeCommandBuffer::CreateSynthetic(
                alloc.Context(), Span<const u8>(badBytes, 64u), {}, {}, 1u, 1u, kComputeCommandStreamVersion,
                UINT64_C(0x1234));
        NOVA_CHECK(ctx, badProto.IsOk());
        const ComputePreflightResult preProto = PreflightComputeCommandBuffer(
                alloc.Context(), badProto.Value(), caps, Span<const ComputeKernelReflection>(&kernel, 1u), {});
        NOVA_CHECK(ctx, !preProto.ok);
        NOVA_CHECK(ctx, preProto.code == ErrorCode::VersionMismatch);
    }

    NOVA_CHECK(ctx, alloc.ActiveBlocks() == 0u && alloc.ActiveBytes() == 0u);
}

// Builds the standard 2-kernel reflection for the 65-item dispatch + draw pipeline.
struct P18PipelineFixture {
    ComputeBindingReflection k0Bindings[2]{};
    ComputeBindingReflection k1Bindings[3]{};
    ComputeKernelReflection kernels[2]{};
    Digest256 outputDigest{};

    void Init(bool includeSummaryBinding) noexcept {
        outputDigest = MakeTestDigest(42u);

        k0Bindings[0] = {0u, 0u, ComputeResourceKind::ReadWriteStorageBuffer, ComputeAccessMode::ReadWrite,
                         ShaderStage::Compute, 256u, 65u * 4u, 4u, 0u, UINT64_C(0xA1)};
        k0Bindings[1] = {0u, 1u, ComputeResourceKind::ReadWriteStorageBuffer, ComputeAccessMode::ReadWrite,
                         ShaderStage::Compute, 256u, 65u * 4u, 4u, 1u, UINT64_C(0xA2)};

        kernels[0].variantKey = StringView("p18.write65");
        kernels[0].kernelId = StringView("p18.write65");
        kernels[0].entryPoint = StringView("write65Main");
        kernels[0].stage = ShaderStage::Compute;
        kernels[0].workgroupSizeX = 64u;
        kernels[0].workgroupSizeY = 1u;
        kernels[0].workgroupSizeZ = 1u;
        kernels[0].requiredCapabilities = ComputeCapabilityBits::Compute | ComputeCapabilityBits::StorageBuffer;
        kernels[0].payloadFormat = ComputePayloadFormat::Dxil;
        kernels[0].payloadByteSize = 256u;
        kernels[0].layoutDigest = MakeTestDigest(20u);
        kernels[0].reflectionDigest = MakeTestDigest(21u);
        kernels[0].payloadDigest = MakeTestDigest(22u);
        kernels[0].outputLayoutDigest = outputDigest;
        kernels[0].bindings = Span<const ComputeBindingReflection>(k0Bindings, 2u);

        k1Bindings[0] = {0u, 0u, ComputeResourceKind::ReadWriteStorageBuffer, ComputeAccessMode::ReadWrite,
                         ShaderStage::Compute, 256u, 4u, 4u, 0u, UINT64_C(0xB1)};
        k1Bindings[1] = {0u, 1u, ComputeResourceKind::ReadWriteStorageBuffer, ComputeAccessMode::ReadWrite,
                         ShaderStage::Compute, 256u, kDrawIndexedIndirectArgsSize, 20u, 1u, UINT64_C(0xB2)};
        k1Bindings[2] = {0u, 2u, ComputeResourceKind::ReadWriteStorageBuffer, ComputeAccessMode::ReadWrite,
                         ShaderStage::Compute, 256u, sizeof(ComputeCompletionPayload), 64u, 2u, UINT64_C(0xB3)};

        kernels[1].variantKey = StringView("p18.publish");
        kernels[1].kernelId = StringView("p18.publish");
        kernels[1].entryPoint = StringView("publishMain");
        kernels[1].stage = ShaderStage::Compute;
        kernels[1].workgroupSizeX = 1u;
        kernels[1].workgroupSizeY = 1u;
        kernels[1].workgroupSizeZ = 1u;
        kernels[1].requiredCapabilities = ComputeCapabilityBits::Compute | ComputeCapabilityBits::StorageBuffer;
        kernels[1].payloadFormat = ComputePayloadFormat::Dxil;
        kernels[1].payloadByteSize = 128u;
        kernels[1].layoutDigest = MakeTestDigest(30u);
        kernels[1].reflectionDigest = MakeTestDigest(31u);
        kernels[1].payloadDigest = MakeTestDigest(32u);
        kernels[1].outputLayoutDigest = outputDigest;
        kernels[1].bindings = Span<const ComputeBindingReflection>(k1Bindings, includeSummaryBinding ? 3u : 2u);
    }
};

void CaseDispatch65Workgroup64SentinelsAndDirectVsIndirectParity(TestContext& ctx) {
    TestAllocator alloc;
    const ComputeCapabilities caps = MakeValidComputeCaps(1u, true);
    P18PipelineFixture fix{};
    fix.Init(false);

    // Guarded buffer layout for 65 items with workgroup size 64:
    //   [0..63]   : 64 leading sentinel u32 words (256 bytes, aligns data start to 256B!)
    //   [64..128] : 65 valid item u32 words (260 bytes; index 64 is item 0, index 128 is item 64)
    //   [129..208]: 80 trailing sentinel u32 words (covers all 63 inactive threads of wg 1 + 17 extra guards!)
    static constexpr u32 kLeadSentinels = 64u;
    static constexpr u32 kItemCount = 65u;
    static constexpr u32 kTrailSentinels = 80u;
    static constexpr u32 kTotalWords = kLeadSentinels + kItemCount + kTrailSentinels;
    static constexpr u32 kLeadSentinelValue = 0xDEADBEEFu;
    static constexpr u32 kTrailSentinelValue = 0xCAFEBABEu;

    u32 stateMem[kTotalWords]{};
    u32 visMem[kTotalWords]{};
    for (u32 i = 0; i < kLeadSentinels; ++i) {
        stateMem[i] = kLeadSentinelValue;
        visMem[i] = kLeadSentinelValue;
    }
    for (u32 i = 0; i < kTrailSentinels; ++i) {
        stateMem[kLeadSentinels + kItemCount + i] = kTrailSentinelValue;
        visMem[kLeadSentinels + kItemCount + i] = kTrailSentinelValue;
    }

    u8 countMem[256]{};
    u8 indirectMem[256]{};

    const BufferHandle stateBuf = MakeHandle<BufferTag>(1u, 1u, 1u);
    const BufferHandle visBuf = MakeHandle<BufferTag>(1u, 2u, 1u);
    const BufferHandle countBuf = MakeHandle<BufferTag>(1u, 3u, 1u);
    const BufferHandle indBuf = MakeHandle<BufferTag>(1u, 4u, 1u);
    const ComputePipelineHandle pipe0 = MakeHandle<ComputePipelineTag>(1u, 1u, 1u);
    const ComputePipelineHandle pipe1 = MakeHandle<ComputePipelineTag>(1u, 2u, 1u);
    const BindGroupHandle bg0 = MakeHandle<BindGroupTag>(1u, 1u, 1u);
    const BindGroupHandle bg1 = MakeHandle<BindGroupTag>(1u, 2u, 1u);
    const TextureViewHandle rtView = MakeHandle<TextureViewTag>(1u, 1u, 1u);

    const u64 guardedBytes = static_cast<u64>(kTotalWords) * sizeof(u32);
    const u64 dataOffset = static_cast<u64>(kLeadSentinels) * sizeof(u32); // 256 B
    const u64 dataSize = static_cast<u64>(kItemCount) * sizeof(u32);       // 260 B

    ComputeBufferResourceSpec specs[4]{};
    specs[0] = {stateBuf, MakeStorageBufferDesc(guardedBytes)};
    specs[1] = {visBuf, MakeStorageBufferDesc(guardedBytes)};
    specs[2] = {countBuf, MakeStorageBufferDesc(sizeof(countMem))};
    specs[3] = {indBuf, MakeStorageBufferDesc(sizeof(indirectMem), BufferUsage::Indirect)};

    RuntimeComputeBinding b0[2]{};
    b0[0].group = 0u;
    b0[0].binding = 0u;
    b0[0].bufferAccess = {stateBuf, dataOffset, dataSize, 4u, kItemCount, 256u, ComputeAccessMode::ReadWrite,
                          ShaderStage::Compute, 1u};
    b0[0].bufferDesc = specs[0].desc;

    b0[1].group = 0u;
    b0[1].binding = 1u;
    b0[1].bufferAccess = {visBuf, dataOffset, dataSize, 4u, kItemCount, 256u, ComputeAccessMode::ReadWrite,
                          ShaderStage::Compute, 1u};
    b0[1].bufferDesc = specs[1].desc;

    RuntimeComputeBinding b1[2]{};
    b1[0].group = 0u;
    b1[0].binding = 0u;
    b1[0].bufferAccess = {countBuf, 0u, 4u, 4u, 1u, 256u, ComputeAccessMode::ReadWrite, ShaderStage::Compute, 1u};
    b1[0].bufferDesc = specs[2].desc;

    b1[1].group = 0u;
    b1[1].binding = 1u;
    b1[1].bufferAccess = {indBuf, 0u, kDrawIndexedIndirectArgsSize, 20u, 1u, 256u, ComputeAccessMode::ReadWrite,
                          ShaderStage::Compute, 1u};
    b1[1].bufferDesc = specs[3].desc;

    auto buildPipelineCmd = [&](bool useIndirect) -> Result<ComputeCommandBuffer> {
        ComputeCommandEncoder enc;
        const Result<void> init = enc.Initialize(alloc.Context(), 1u);
        if (init.IsErr()) {
            return Result<ComputeCommandBuffer>::Failure(init.GetError());
        }
        (void)enc.SetComputePipeline(pipe0, 0u);
        (void)enc.SetComputeBindGroup(0u, bg0, Span<const RuntimeComputeBinding>(b0, 2u));
        // Dispatch CeilDiv(65, 64) = 2 workgroups of 64 threads = 128 threads.
        (void)enc.Dispatch(CeilDivU32(kItemCount, 64u), 1u, 1u, kItemCount, 64u, 1u, 1u);

        (void)enc.SetComputePipeline(pipe1, 1u);
        (void)enc.SetComputeBindGroup(0u, bg1, Span<const RuntimeComputeBinding>(b1, 2u));
        (void)enc.Dispatch(1u, 1u, 1u, 1u, 1u, 1u, 1u);

        if (!useIndirect) {
            const u64 directVisBytes = 128u * sizeof(u32);
            ComputeBarrier barriers[3] = {
                MakeComputeBufferBarrier(stateBuf, dataOffset, dataSize, ComputeStageMask::ComputeShader,
                                         ComputeAccessMask::StorageWrite, ComputeStageMask::VertexShader,
                                         ComputeAccessMask::StorageRead),
                MakeComputeBufferBarrier(visBuf, dataOffset, directVisBytes, ComputeStageMask::ComputeShader,
                                         ComputeAccessMask::StorageWrite, ComputeStageMask::VertexShader,
                                         ComputeAccessMask::StorageRead),
                MakeComputeBufferBarrier(countBuf, 0u, 4u, ComputeStageMask::ComputeShader,
                                         ComputeAccessMask::StorageWrite, ComputeStageMask::VertexShader,
                                         ComputeAccessMask::StorageRead),
            };
            (void)enc.RecordBarriers(Span<const ComputeBarrier>(barriers, 3u));
            (void)enc.BeginRenderPass(1u, rtView);
            DirectInstancedDrawDesc dd{};
            dd.indexCount = 6u;
            dd.maxInstanceCapacity = 128u;
            dd.visibleCountBuffer = countBuf;
            dd.visibleCountOffset = 0u;
            dd.stateBuffer = stateBuf;
            dd.stateOffset = dataOffset;
            dd.stateSize = dataSize;
            dd.visibleIndexBuffer = visBuf;
            dd.visibleIndexOffset = dataOffset;
            dd.visibleIndexSize = directVisBytes;
            dd.outputLayoutDigest = fix.outputDigest;
            (void)enc.DrawIndexedDirect(dd, 3u);
            (void)enc.EndRenderPass(1u);
        } else {
            ComputeBarrier barriers[3] = {
                MakeComputeBufferBarrier(stateBuf, dataOffset, dataSize, ComputeStageMask::ComputeShader,
                                         ComputeAccessMask::StorageWrite, ComputeStageMask::VertexShader,
                                         ComputeAccessMask::StorageRead),
                MakeComputeBufferBarrier(visBuf, dataOffset, dataSize, ComputeStageMask::ComputeShader,
                                         ComputeAccessMask::StorageWrite, ComputeStageMask::VertexShader,
                                         ComputeAccessMask::StorageRead),
                MakeComputeBufferBarrier(indBuf, 0u, kDrawIndexedIndirectArgsSize, ComputeStageMask::ComputeShader,
                                         ComputeAccessMask::StorageWrite, ComputeStageMask::DrawIndirect,
                                         ComputeAccessMask::IndirectRead),
            };
            (void)enc.RecordBarriers(Span<const ComputeBarrier>(barriers, 3u));
            (void)enc.BeginRenderPass(1u, rtView);
            SingleIndirectDrawDesc id{};
            id.indirectBuffer = indBuf;
            id.indirectOffset = 0u;
            id.expectedIndexCount = 6u;
            id.maxVisibleCapacity = 65u;
            id.stateBuffer = stateBuf;
            id.stateOffset = dataOffset;
            id.stateSize = dataSize;
            id.visibleIndexBuffer = visBuf;
            id.visibleIndexOffset = dataOffset;
            id.visibleIndexSize = dataSize;
            id.outputLayoutDigest = fix.outputDigest;
            (void)enc.DrawIndexedIndirectSingle(id, 2u);
            (void)enc.EndRenderPass(1u);
        }
        return enc.Finish();
    };

    PublishDrawArgsUserData pubCfg{};
    pubCfg.indexCount = 6u;
    pubCfg.rawVisibleCount = kItemCount;
    pubCfg.maxVisibleCapacity = 65u;

    ComputeKernelRegistration regs[2] = {
        {0u, &KernelWrite65Items, nullptr},
        {1u, &KernelPublishDrawAndSummary, &pubCfg},
    };
    ComputeHostBufferBinding hostBufs[4] = {
        {stateBuf, reinterpret_cast<u8*>(stateMem), guardedBytes},
        {visBuf, reinterpret_cast<u8*>(visMem), guardedBytes},
        {countBuf, countMem, sizeof(countMem)},
        {indBuf, indirectMem, sizeof(indirectMem)},
    };

    // Execute DIRECT instanced path.
    Result<ComputeCommandBuffer> cbDirect = buildPipelineCmd(false);
    NOVA_CHECK(ctx, cbDirect.IsOk());
    const ComputePreflightResult preDirect = PreflightComputeCommandBuffer(
            alloc.Context(), cbDirect.Value(), caps, Span<const ComputeKernelReflection>(fix.kernels, 2u),
            Span<const ComputeBufferResourceSpec>(specs, 4u));
    NOVA_CHECK(ctx, preDirect.ok);
    NOVA_CHECK(ctx, preDirect.dispatchCount == 2u && preDirect.directDrawCount == 1u);

    Array<RenderedInstanceRecord> directInstances(alloc.Context());
    NOVA_CHECK(ctx, directInstances.Reserve(128u));
    const ComputeReferenceExecutionReport repDirect = ExecuteComputeReference(
            alloc.Context(), cbDirect.Value(), Span<const ComputeKernelRegistration>(regs, 2u),
            Span<const ComputeHostBufferBinding>(hostBufs, 4u), &directInstances);
    NOVA_CHECK(ctx, repDirect.ok);
    NOVA_CHECK(ctx, repDirect.executedDispatches == 2u);
    NOVA_CHECK(ctx, repDirect.executedInvocations == 129u); // 2*64 + 1 = 129 threads executed
    NOVA_CHECK(ctx, repDirect.directDrawCapacitySubmitted == 128u);
    NOVA_CHECK(ctx, repDirect.directDrawEmptyInstances == 63u); // 128 - 65 empty instances skipped safely
    NOVA_CHECK(ctx, repDirect.drawnValidInstances == 65u);

    // Verify ALL 65 items (especially first item 0, wg0 last item 63, and wg1 thread 0 last item 64!).
    for (u32 i = 0; i < kItemCount; ++i) {
        const u32 expected = (i + 1u) * 100u + 7u;
        NOVA_CHECK(ctx, stateMem[kLeadSentinels + i] == expected);
        NOVA_CHECK(ctx, visMem[kLeadSentinels + i] == i);
    }
    NOVA_CHECK(ctx, stateMem[kLeadSentinels + 64u] == 6507u); // 65th (last legal) element!

    // Verify BOTH-SIDE SENTINELS untouched bit-for-bit!
    bool leadIntact = true;
    for (u32 i = 0; i < kLeadSentinels; ++i) {
        if (stateMem[i] != kLeadSentinelValue || visMem[i] != kLeadSentinelValue) {
            leadIntact = false;
            break;
        }
    }
    bool trailIntact = true;
    for (u32 i = 0; i < kTrailSentinels; ++i) {
        if (stateMem[kLeadSentinels + kItemCount + i] != kTrailSentinelValue ||
            visMem[kLeadSentinels + kItemCount + i] != kTrailSentinelValue) {
            trailIntact = false;
            break;
        }
    }
    NOVA_CHECK(ctx, leadIntact);
    NOVA_CHECK(ctx, trailIntact);

    // Execute SINGLE INDIRECT path and verify identical pixel digest & instance output!
    Result<ComputeCommandBuffer> cbIndirect = buildPipelineCmd(true);
    NOVA_CHECK(ctx, cbIndirect.IsOk());
    const ComputePreflightResult preIndirect = PreflightComputeCommandBuffer(
            alloc.Context(), cbIndirect.Value(), caps, Span<const ComputeKernelReflection>(fix.kernels, 2u),
            Span<const ComputeBufferResourceSpec>(specs, 4u));
    NOVA_CHECK(ctx, preIndirect.ok);
    NOVA_CHECK(ctx, preIndirect.indirectDrawCount == 1u);

    Array<RenderedInstanceRecord> indirectInstances(alloc.Context());
    NOVA_CHECK(ctx, indirectInstances.Reserve(128u));
    const ComputeReferenceExecutionReport repIndirect = ExecuteComputeReference(
            alloc.Context(), cbIndirect.Value(), Span<const ComputeKernelRegistration>(regs, 2u),
            Span<const ComputeHostBufferBinding>(hostBufs, 4u), &indirectInstances);
    NOVA_CHECK(ctx, repIndirect.ok);
    NOVA_CHECK(ctx, repIndirect.indirectDrawInstancesSubmitted == 65u);
    NOVA_CHECK(ctx, repIndirect.drawnValidInstances == 65u);
    NOVA_CHECK(ctx, repIndirect.outputPixelDigest == repDirect.outputPixelDigest);
    NOVA_CHECK(ctx, directInstances.Size() == 65u && indirectInstances.Size() == 65u);
    bool parity = true;
    for (size_t i = 0; i < directInstances.Size(); ++i) {
        if (directInstances[i].visibleIndex != indirectInstances[i].visibleIndex ||
            directInstances[i].payloadWord != indirectInstances[i].payloadWord) {
            parity = false;
            break;
        }
    }
    NOVA_CHECK(ctx, parity);

    directInstances.Reset();
    indirectInstances.Reset();
    cbDirect = Result<ComputeCommandBuffer>::Failure(Error{});
    cbIndirect = Result<ComputeCommandBuffer>::Failure(Error{});
    NOVA_CHECK(ctx, alloc.ActiveBlocks() == 0u && alloc.ActiveBytes() == 0u);
}

void CaseFailureVectorBrokenBinding(TestContext& ctx) {
    TestAllocator alloc;
    const ComputeCapabilities caps = MakeValidComputeCaps(1u, true);
    P18PipelineFixture fix{};
    fix.Init(false);

    const BufferHandle baselinePage = MakeHandle<BufferTag>(1u, 10u, 1u);
    const BufferHandle candState = MakeHandle<BufferTag>(1u, 11u, 1u);
    const BufferHandle visBuf = MakeHandle<BufferTag>(1u, 12u, 1u);
    const ComputePipelineHandle pipe0 = MakeHandle<ComputePipelineTag>(1u, 1u, 1u);
    const BindGroupHandle bg0 = MakeHandle<BindGroupTag>(1u, 1u, 1u);

    ComputeDispatchSession session;
    NOVA_CHECK(ctx, session.Initialize(alloc.Context(), caps, 77u, 1u).IsOk());
    NOVA_CHECK(ctx, session.SetCommittedBaseline(baselinePage, 5u, 100u).IsOk());

    ComputeBufferResourceSpec specs[2] = {
        {candState, MakeStorageBufferDesc(1024u)},
        {visBuf, MakeStorageBufferDesc(1024u)},
    };

    auto runBrokenCase = [&](Span<const RuntimeComputeBinding> brokenBindings, ErrorCode expectedCode) {
        ComputeCommandEncoder enc;
        NOVA_CHECK(ctx, enc.Initialize(alloc.Context(), 1u).IsOk());
        NOVA_CHECK(ctx, enc.SetComputePipeline(pipe0, 0u).IsOk());
        NOVA_CHECK(ctx, enc.SetComputeBindGroup(0u, bg0, brokenBindings).IsOk());
        NOVA_CHECK(ctx, enc.Dispatch(2u, 1u, 1u, 65u, 64u).IsOk());
        Result<ComputeCommandBuffer> cb = enc.Finish();
        NOVA_CHECK(ctx, cb.IsOk());

        ComputeSubmissionSegment seg{};
        seg.commandBuffer = &cb.Value();
        seg.writesCandidatePage = true;
        seg.candidateStateBuffer = candState;

        ComputeTurnRequest req{};
        req.substepStart = 1u;
        req.substepEnd = 1u;
        req.nextInputCursor = 101u;
        req.candidateStateBuffer = candState;
        req.segments = Span<const ComputeSubmissionSegment>(&seg, 1u);
        req.kernels = Span<const ComputeKernelReflection>(fix.kernels, 1u);
        req.buffers = Span<const ComputeBufferResourceSpec>(specs, 2u);

        u32 submitCalls = 0u;
        auto neverCalled = [](u32, const ComputeSubmissionSegment&, void* ud) noexcept -> Result<SubmissionToken> {
            ++(*static_cast<u32*>(ud));
            return Result<SubmissionToken>::Success(SubmissionToken{1u, 1u});
        };
        const ComputeSegmentedSubmitResult res = session.SubmitSegmentedFrame(req, neverCalled, &submitCalls);
        NOVA_CHECK(ctx, !res.ok);
        NOVA_CHECK(ctx, !res.published);
        NOVA_CHECK(ctx, res.error.code == expectedCode);
        NOVA_CHECK(ctx, submitCalls == 0u); // Zero-write preflight blocked before submit!
        // Previous committed frame MUST remain intact and redrawable!
        NOVA_CHECK(ctx, res.previousFrameRedrawable);
        NOVA_CHECK(ctx, session.CommittedStateBuffer() == baselinePage);
        NOVA_CHECK(ctx, session.CommittedContentVersion() == 5u);
        NOVA_CHECK(ctx, session.CommittedInputCursor() == 100u);
    };

    RuntimeComputeBinding good[2]{};
    good[0] = {0u, 0u, false, {candState, 0u, 260u, 4u, 65u, 256u, ComputeAccessMode::ReadWrite, ShaderStage::Compute, 1u},
               specs[0].desc, {}, {}, {}};
    good[1] = {0u, 1u, false, {visBuf, 0u, 260u, 4u, 65u, 256u, ComputeAccessMode::ReadWrite, ShaderStage::Compute, 1u},
               specs[1].desc, {}, {}, {}};

    // Vector 1a: Wrong elementStride (8B instead of reflected 4B, with valid 520B range).
    RuntimeComputeBinding badStride[2] = {good[0], good[1]};
    badStride[0].bufferAccess.elementStride = 8u;
    badStride[0].bufferAccess.byteSize = 65u * 8u;
    runBrokenCase(Span<const RuntimeComputeBinding>(badStride, 2u), ErrorCode::IncompatibleContent);

    // Vector 1b: Wrong write permission (ReadOnly bound for RW storage kernel binding).
    RuntimeComputeBinding badPerm[2] = {good[0], good[1]};
    badPerm[0].bufferAccess.access = ComputeAccessMode::ReadOnly;
    runBrokenCase(Span<const RuntimeComputeBinding>(badPerm, 2u), ErrorCode::IncompatibleContent);

    // Vector 1c: Missing binding (only slot 0 bound, slot 1 omitted).
    runBrokenCase(Span<const RuntimeComputeBinding>(good, 1u), ErrorCode::NotFound);

    // Vector 1d: Intra-dispatch overlapping alias on same buffer range.
    RuntimeComputeBinding alias[2] = {good[0], good[1]};
    alias[1].bufferAccess.buffer = candState;
    alias[1].bufferAccess.byteOffset = 0u;
    runBrokenCase(Span<const RuntimeComputeBinding>(alias, 2u), ErrorCode::InvalidState);

    // Vector 1e: Stale device epoch on bound buffer.
    RuntimeComputeBinding staleEpoch[2] = {good[0], good[1]};
    staleEpoch[0].bufferAccess.buffer = MakeHandle<BufferTag>(99u, 11u, 1u);
    runBrokenCase(Span<const RuntimeComputeBinding>(staleEpoch, 2u), ErrorCode::CrossContext);
}

void CaseFailureVectorMissingBarrier(TestContext& ctx) {
    TestAllocator alloc;
    const ComputeCapabilities caps = MakeValidComputeCaps(1u, true);
    P18PipelineFixture fix{};
    fix.Init(true);

    const BufferHandle stateBuf = MakeHandle<BufferTag>(1u, 20u, 1u);
    const BufferHandle visBuf = MakeHandle<BufferTag>(1u, 21u, 1u);
    const BufferHandle countBuf = MakeHandle<BufferTag>(1u, 22u, 1u);
    const BufferHandle indBuf = MakeHandle<BufferTag>(1u, 23u, 1u);
    const BufferHandle devSumBuf = MakeHandle<BufferTag>(1u, 24u, 1u);
    const BufferHandle hostSumBuf = MakeHandle<BufferTag>(1u, 25u, 1u);
    const ComputePipelineHandle pipe0 = MakeHandle<ComputePipelineTag>(1u, 1u, 1u);
    const ComputePipelineHandle pipe1 = MakeHandle<ComputePipelineTag>(1u, 2u, 1u);
    const BindGroupHandle bg0 = MakeHandle<BindGroupTag>(1u, 1u, 1u);
    const BindGroupHandle bg1 = MakeHandle<BindGroupTag>(1u, 2u, 1u);
    const TextureViewHandle rtView = MakeHandle<TextureViewTag>(1u, 1u, 1u);

    ComputeBufferResourceSpec specs[6]{};
    specs[0] = {stateBuf, MakeStorageBufferDesc(1024u)};
    specs[1] = {visBuf, MakeStorageBufferDesc(1024u)};
    specs[2] = {countBuf, MakeStorageBufferDesc(256u)};
    specs[3] = {indBuf, MakeStorageBufferDesc(256u, BufferUsage::Indirect)};
    specs[4] = {devSumBuf, MakeStorageBufferDesc(256u)};
    specs[5] = {hostSumBuf, MakeStorageBufferDesc(256u, BufferUsage::MapRead)};

    RuntimeComputeBinding b0[2]{};
    b0[0] = {0u, 0u, false, {stateBuf, 0u, 260u, 4u, 65u, 256u, ComputeAccessMode::ReadWrite, ShaderStage::Compute, 1u},
             specs[0].desc, {}, {}, {}};
    b0[1] = {0u, 1u, false, {visBuf, 0u, 260u, 4u, 65u, 256u, ComputeAccessMode::ReadWrite, ShaderStage::Compute, 1u},
             specs[1].desc, {}, {}, {}};

    RuntimeComputeBinding b1[3]{};
    b1[0] = {0u, 0u, false, {countBuf, 0u, 4u, 4u, 1u, 256u, ComputeAccessMode::ReadWrite, ShaderStage::Compute, 1u},
             specs[2].desc, {}, {}, {}};
    b1[1] = {0u, 1u, false,
             {indBuf, 0u, kDrawIndexedIndirectArgsSize, 20u, 1u, 256u, ComputeAccessMode::ReadWrite,
              ShaderStage::Compute, 1u},
             specs[3].desc, {}, {}, {}};
    b1[2] = {0u, 2u, false,
             {devSumBuf, 0u, sizeof(ComputeCompletionPayload), 64u, 1u, 256u, ComputeAccessMode::ReadWrite,
              ShaderStage::Compute, 1u},
             specs[4].desc, {}, {}, {}};

    // Vector 2a: Missing TransferWrite -> Compute StorageRead barrier on uploaded buffer!
    {
        ComputeBufferResourceSpec uploadSpecs[2] = {specs[0], specs[1]};
        uploadSpecs[0].requiresSynchronizationBeforeRead = true;
        uploadSpecs[0].initialWriterStage = ComputeStageMask::Transfer;
        uploadSpecs[0].initialWriterAccess = ComputeAccessMask::TransferWrite;
        uploadSpecs[0].initialWrittenOffset = 0u;
        uploadSpecs[0].initialWrittenSize = 260u;

        ComputeCommandEncoder enc;
        NOVA_CHECK(ctx, enc.Initialize(alloc.Context(), 1u).IsOk());
        (void)enc.SetComputePipeline(pipe0, 0u);
        (void)enc.SetComputeBindGroup(0u, bg0, Span<const RuntimeComputeBinding>(b0, 2u));
        (void)enc.Dispatch(2u, 1u, 1u, 65u, 64u);
        Result<ComputeCommandBuffer> cb = enc.Finish();
        NOVA_CHECK(ctx, cb.IsOk());
        const ComputePreflightResult pre = PreflightComputeCommandBuffer(
                alloc.Context(), cb.Value(), caps, Span<const ComputeKernelReflection>(fix.kernels, 2u),
                Span<const ComputeBufferResourceSpec>(uploadSpecs, 2u));
        NOVA_CHECK(ctx, !pre.ok);
        NOVA_CHECK(ctx, pre.code == ErrorCode::InvalidState);
        NOVA_CHECK(ctx, pre.resourceHandle == stateBuf.value);
    }

    // Vector 2b: Missing Compute -> Compute barrier between chained dispatches!
    {
        ComputeCommandEncoder enc;
        NOVA_CHECK(ctx, enc.Initialize(alloc.Context(), 1u).IsOk());
        (void)enc.SetComputePipeline(pipe0, 0u);
        (void)enc.SetComputeBindGroup(0u, bg0, Span<const RuntimeComputeBinding>(b0, 2u));
        (void)enc.Dispatch(2u, 1u, 1u, 65u, 64u);
        // Second dispatch writes/reads same stateBuf without intervening Compute -> Compute barrier!
        (void)enc.Dispatch(2u, 1u, 1u, 65u, 64u);
        Result<ComputeCommandBuffer> cb = enc.Finish();
        NOVA_CHECK(ctx, cb.IsOk());
        const ComputePreflightResult pre = PreflightComputeCommandBuffer(
                alloc.Context(), cb.Value(), caps, Span<const ComputeKernelReflection>(fix.kernels, 2u),
                Span<const ComputeBufferResourceSpec>(specs, 2u));
        NOVA_CHECK(ctx, !pre.ok);
        NOVA_CHECK(ctx, pre.code == ErrorCode::InvalidState);
    }

    // Vector 2c: Missing Compute -> VertexShader barrier on stateBuffer OR omitted last vertex-read declaration!
    {
        ComputeCommandEncoder enc;
        NOVA_CHECK(ctx, enc.Initialize(alloc.Context(), 1u).IsOk());
        (void)enc.SetComputePipeline(pipe0, 0u);
        (void)enc.SetComputeBindGroup(0u, bg0, Span<const RuntimeComputeBinding>(b0, 2u));
        (void)enc.Dispatch(2u, 1u, 1u, 65u, 64u);
        (void)enc.SetComputePipeline(pipe1, 1u);
        (void)enc.SetComputeBindGroup(0u, bg1, Span<const RuntimeComputeBinding>(b1, 3u));
        (void)enc.Dispatch(1u, 1u, 1u, 1u, 1u);
        // Barrier ONLY visBuf and countBuf, OMIT stateBuf!
        ComputeBarrier partial[2] = {
            MakeComputeBufferBarrier(visBuf, 0u, 260u, ComputeStageMask::ComputeShader,
                                     ComputeAccessMask::StorageWrite, ComputeStageMask::VertexShader,
                                     ComputeAccessMask::StorageRead),
            MakeComputeBufferBarrier(countBuf, 0u, 4u, ComputeStageMask::ComputeShader,
                                     ComputeAccessMask::StorageWrite, ComputeStageMask::VertexShader,
                                     ComputeAccessMask::StorageRead),
        };
        (void)enc.RecordBarriers(Span<const ComputeBarrier>(partial, 2u));
        (void)enc.BeginRenderPass(1u, rtView);
        DirectInstancedDrawDesc dd{6u, 65u, 0u, 0, 0u, countBuf, 0u, stateBuf, 0u, 260u, visBuf, 0u, 260u,
                                   fix.outputDigest};
        (void)enc.DrawIndexedDirect(dd, 3u);
        (void)enc.EndRenderPass(1u);
        Result<ComputeCommandBuffer> cb = enc.Finish();
        NOVA_CHECK(ctx, cb.IsOk());
        const ComputePreflightResult pre = PreflightComputeCommandBuffer(
                alloc.Context(), cb.Value(), caps, Span<const ComputeKernelReflection>(fix.kernels, 2u),
                Span<const ComputeBufferResourceSpec>(specs, 6u));
        NOVA_CHECK(ctx, !pre.ok);
        NOVA_CHECK(ctx, pre.code == ErrorCode::InvalidState);
        NOVA_CHECK(ctx, pre.resourceHandle == stateBuf.value);
    }

    // Vector 2d: Omitted last vertex-read declaration (vertexReadDeclarationCount == 2 < 3) rejected even with barriers!
    {
        ComputeCommandEncoder enc;
        NOVA_CHECK(ctx, enc.Initialize(alloc.Context(), 1u).IsOk());
        (void)enc.SetComputePipeline(pipe0, 0u);
        (void)enc.SetComputeBindGroup(0u, bg0, Span<const RuntimeComputeBinding>(b0, 2u));
        (void)enc.Dispatch(2u, 1u, 1u, 65u, 64u);
        (void)enc.SetComputePipeline(pipe1, 1u);
        (void)enc.SetComputeBindGroup(0u, bg1, Span<const RuntimeComputeBinding>(b1, 3u));
        (void)enc.Dispatch(1u, 1u, 1u, 1u, 1u);
        ComputeBarrier all3[3] = {
            MakeComputeBufferBarrier(stateBuf, 0u, 260u, ComputeStageMask::ComputeShader,
                                     ComputeAccessMask::StorageWrite, ComputeStageMask::VertexShader,
                                     ComputeAccessMask::StorageRead),
            MakeComputeBufferBarrier(visBuf, 0u, 260u, ComputeStageMask::ComputeShader,
                                     ComputeAccessMask::StorageWrite, ComputeStageMask::VertexShader,
                                     ComputeAccessMask::StorageRead),
            MakeComputeBufferBarrier(countBuf, 0u, 4u, ComputeStageMask::ComputeShader,
                                     ComputeAccessMask::StorageWrite, ComputeStageMask::VertexShader,
                                     ComputeAccessMask::StorageRead),
        };
        (void)enc.RecordBarriers(Span<const ComputeBarrier>(all3, 3u));
        (void)enc.BeginRenderPass(1u, rtView);
        DirectInstancedDrawDesc dd{6u, 65u, 0u, 0, 0u, countBuf, 0u, stateBuf, 0u, 260u, visBuf, 0u, 260u,
                                   fix.outputDigest};
        (void)enc.DrawIndexedDirect(dd, /*vertexReadDeclarationCount=*/2u); // Missing last vertex-read declaration!
        (void)enc.EndRenderPass(1u);
        Result<ComputeCommandBuffer> cb = enc.Finish();
        NOVA_CHECK(ctx, cb.IsOk());
        const ComputePreflightResult pre = PreflightComputeCommandBuffer(
                alloc.Context(), cb.Value(), caps, Span<const ComputeKernelReflection>(fix.kernels, 2u),
                Span<const ComputeBufferResourceSpec>(specs, 6u));
        NOVA_CHECK(ctx, !pre.ok);
        NOVA_CHECK(ctx, pre.code == ErrorCode::InvalidState);
    }

    // Vector 2e: Indirect draw synchronizes state + visible, but OMITS DrawIndirect/IndirectRead barrier!
    {
        ComputeCommandEncoder enc;
        NOVA_CHECK(ctx, enc.Initialize(alloc.Context(), 1u).IsOk());
        (void)enc.SetComputePipeline(pipe0, 0u);
        (void)enc.SetComputeBindGroup(0u, bg0, Span<const RuntimeComputeBinding>(b0, 2u));
        (void)enc.Dispatch(2u, 1u, 1u, 65u, 64u);
        (void)enc.SetComputePipeline(pipe1, 1u);
        (void)enc.SetComputeBindGroup(0u, bg1, Span<const RuntimeComputeBinding>(b1, 3u));
        (void)enc.Dispatch(1u, 1u, 1u, 1u, 1u);
        ComputeBarrier noInd[2] = {
            MakeComputeBufferBarrier(stateBuf, 0u, 260u, ComputeStageMask::ComputeShader,
                                     ComputeAccessMask::StorageWrite, ComputeStageMask::VertexShader,
                                     ComputeAccessMask::StorageRead),
            MakeComputeBufferBarrier(visBuf, 0u, 260u, ComputeStageMask::ComputeShader,
                                     ComputeAccessMask::StorageWrite, ComputeStageMask::VertexShader,
                                     ComputeAccessMask::StorageRead),
        };
        (void)enc.RecordBarriers(Span<const ComputeBarrier>(noInd, 2u));
        (void)enc.BeginRenderPass(1u, rtView);
        SingleIndirectDrawDesc id{indBuf, 0u, 6u, 65u, stateBuf, 0u, 260u, visBuf, 0u, 260u, fix.outputDigest};
        (void)enc.DrawIndexedIndirectSingle(id, 2u);
        (void)enc.EndRenderPass(1u);
        Result<ComputeCommandBuffer> cb = enc.Finish();
        NOVA_CHECK(ctx, cb.IsOk());
        const ComputePreflightResult pre = PreflightComputeCommandBuffer(
                alloc.Context(), cb.Value(), caps, Span<const ComputeKernelReflection>(fix.kernels, 2u),
                Span<const ComputeBufferResourceSpec>(specs, 6u));
        NOVA_CHECK(ctx, !pre.ok);
        NOVA_CHECK(ctx, pre.code == ErrorCode::InvalidState);
        NOVA_CHECK(ctx, pre.resourceHandle == indBuf.value);
    }

    // Vector 2f: Async completion summary copy missing TransferWrite -> Host HostRead barrier!
    {
        ComputeCommandEncoder enc;
        NOVA_CHECK(ctx, enc.Initialize(alloc.Context(), 1u).IsOk());
        (void)enc.SetComputePipeline(pipe1, 1u);
        (void)enc.SetComputeBindGroup(0u, bg1, Span<const RuntimeComputeBinding>(b1, 3u));
        (void)enc.Dispatch(1u, 1u, 1u, 1u, 1u);
        ComputeBarrier c2t = MakeComputeBufferBarrier(devSumBuf, 0u, sizeof(ComputeCompletionPayload),
                                                      ComputeStageMask::ComputeShader, ComputeAccessMask::StorageWrite,
                                                      ComputeStageMask::Transfer, ComputeAccessMask::TransferRead);
        (void)enc.RecordBarriers(Span<const ComputeBarrier>(&c2t, 1u));
        (void)enc.CopyBufferToBuffer(devSumBuf, 0u, hostSumBuf, 0u, sizeof(ComputeCompletionPayload), true);
        // Deliberately omit TransferWrite -> Host HostRead barrier!
        Result<ComputeCommandBuffer> cb = enc.Finish();
        NOVA_CHECK(ctx, cb.IsOk());
        const ComputePreflightResult pre = PreflightComputeCommandBuffer(
                alloc.Context(), cb.Value(), caps, Span<const ComputeKernelReflection>(fix.kernels, 2u),
                Span<const ComputeBufferResourceSpec>(specs, 6u), /*requireHostSummaryBarrier=*/true);
        NOVA_CHECK(ctx, !pre.ok);
        NOVA_CHECK(ctx, pre.code == ErrorCode::InvalidState);
    }

    NOVA_CHECK(ctx, alloc.ActiveBlocks() == 0u && alloc.ActiveBytes() == 0u);
}

void CaseFailureVectorOutOfRangeIndirectArgs(TestContext& ctx) {
    const ComputeCapabilities caps = MakeValidComputeCaps(1u, true);
    const ComputeCapabilities noIndirectCaps = MakeValidComputeCaps(1u, false);
    const BufferHandle indBuf = MakeHandle<BufferTag>(1u, 30u, 1u);
    const BufferHandle stateBuf = MakeHandle<BufferTag>(1u, 31u, 1u);
    const BufferHandle visBuf = MakeHandle<BufferTag>(1u, 32u, 1u);

    const NormalizedBufferDesc indDesc = MakeStorageBufferDesc(64u, BufferUsage::Indirect);
    const NormalizedBufferDesc noIndUsageDesc = MakeStorageBufferDesc(64u);
    const NormalizedBufferDesc stateDesc = MakeStorageBufferDesc(1024u);
    const NormalizedBufferDesc visDesc = MakeStorageBufferDesc(1024u);

    SingleIndirectDrawDesc valid{};
    valid.indirectBuffer = indBuf;
    valid.indirectOffset = 44u; // 44 + 20 == 64 (exact boundary OK)
    valid.expectedIndexCount = 6u;
    valid.maxVisibleCapacity = 65u;
    valid.stateBuffer = stateBuf;
    valid.stateOffset = 0u;
    valid.stateSize = 260u;
    valid.visibleIndexBuffer = visBuf;
    valid.visibleIndexOffset = 0u;
    valid.visibleIndexSize = 260u;
    valid.outputLayoutDigest = MakeTestDigest(77u);
    NOVA_CHECK(ctx, ValidateSingleIndirectDraw(valid, indDesc, stateDesc, visDesc, caps).IsOk());

    // 1. Exact 1-byte OOB: offset = 48 (48 + 20 = 68 > 64) and offset = 45 (misaligned + OOB).
    SingleIndirectDrawDesc oob1 = valid;
    oob1.indirectOffset = 48u;
    NOVA_CHECK(ctx, ValidateSingleIndirectDraw(oob1, indDesc, stateDesc, visDesc, caps).Code() ==
                            ErrorCode::OutOfCapacity);

    // 2. Misaligned indirectOffset (2 bytes).
    SingleIndirectDrawDesc misalign = valid;
    misalign.indirectOffset = 2u;
    NOVA_CHECK(ctx, ValidateSingleIndirectDraw(misalign, indDesc, stateDesc, visDesc, caps).Code() ==
                            ErrorCode::InvalidAlignment);

    // 3. Unsigned 64-bit wrap-around overflow offset (UINT64_MAX - 8, 4-byte aligned!).
    SingleIndirectDrawDesc wrap = valid;
    wrap.indirectOffset = UINT64_MAX - 7u;
    NOVA_CHECK(ctx, ValidateSingleIndirectDraw(wrap, indDesc, stateDesc, visDesc, caps).Code() ==
                            ErrorCode::OutOfCapacity);

    // 4. Buffer missing BufferUsage::Indirect.
    NOVA_CHECK(ctx, ValidateSingleIndirectDraw(valid, noIndUsageDesc, stateDesc, visDesc, caps).Code() ==
                            ErrorCode::InvalidState);

    // 5. Device without supportsDrawIndexedIndirect rejected.
    NOVA_CHECK(ctx, ValidateSingleIndirectDraw(valid, indDesc, stateDesc, visDesc, noIndirectCaps).Code() ==
                            ErrorCode::UnsupportedPlatform);

    // 6. Materialized DrawIndexedIndirectArgs v1 invariants: non-zero baseVertex / firstInstance / excess instanceCount.
    DrawIndexedIndirectArgs badBase{6u, 10u, 0u, 1, 0u};
    NOVA_CHECK(ctx, ValidateDrawIndexedIndirectArgs(badBase, 6u, 65u).Code() == ErrorCode::InvalidArgument);
    DrawIndexedIndirectArgs badFirstInst{6u, 10u, 0u, 0, 2u};
    NOVA_CHECK(ctx, ValidateDrawIndexedIndirectArgs(badFirstInst, 6u, 65u).Code() == ErrorCode::InvalidArgument);
    DrawIndexedIndirectArgs badInstCap{6u, 66u, 0u, 0, 0u};
    NOVA_CHECK(ctx, ValidateDrawIndexedIndirectArgs(badInstCap, 6u, 65u).Code() == ErrorCode::OutOfCapacity);

    // 7. Compute clamping: overflow clamped to capacity and reported; zero visible writes explicit 0.
    u32 overflow = 0u;
    const DrawIndexedIndirectArgs clamped = BuildClampedIndirectArgs(6u, 80u, 65u, overflow);
    NOVA_CHECK(ctx, clamped.instanceCount == 65u && overflow == 15u);
    NOVA_CHECK(ctx, clamped.baseVertex == 0 && clamped.firstInstance == 0u);

    const DrawIndexedIndirectArgs zeroVis = BuildClampedIndirectArgs(6u, 0u, 65u, overflow);
    NOVA_CHECK(ctx, zeroVis.instanceCount == 0u && overflow == 0u);
    NOVA_CHECK(ctx, ValidateDrawIndexedIndirectArgs(zeroVis, 6u, 65u).IsOk());
}

void CaseFailureVectorLastSegmentSubmitAndAsyncSummary(TestContext& ctx) {
    TestAllocator alloc;
    const ComputeCapabilities caps = MakeValidComputeCaps(1u, true);
    P18PipelineFixture fix{};
    fix.Init(true);

    const BufferHandle baselineState = MakeHandle<BufferTag>(1u, 40u, 1u);
    const BufferHandle candState = MakeHandle<BufferTag>(1u, 41u, 1u);
    const BufferHandle visBuf = MakeHandle<BufferTag>(1u, 42u, 1u);
    const BufferHandle countBuf = MakeHandle<BufferTag>(1u, 43u, 1u);
    const BufferHandle indBuf = MakeHandle<BufferTag>(1u, 44u, 1u);
    const BufferHandle devSumBuf = MakeHandle<BufferTag>(1u, 45u, 1u);
    const BufferHandle hostSumBuf = MakeHandle<BufferTag>(1u, 46u, 1u);
    const ComputePipelineHandle pipe0 = MakeHandle<ComputePipelineTag>(1u, 1u, 1u);
    const ComputePipelineHandle pipe1 = MakeHandle<ComputePipelineTag>(1u, 2u, 1u);
    const BindGroupHandle bg0 = MakeHandle<BindGroupTag>(1u, 1u, 1u);
    const BindGroupHandle bg1 = MakeHandle<BindGroupTag>(1u, 2u, 1u);
    const TextureViewHandle rtView = MakeHandle<TextureViewTag>(1u, 1u, 1u);

    ComputeBufferResourceSpec specs[6]{};
    specs[0] = {candState, MakeStorageBufferDesc(1024u)};
    specs[1] = {visBuf, MakeStorageBufferDesc(1024u)};
    specs[2] = {countBuf, MakeStorageBufferDesc(256u)};
    specs[3] = {indBuf, MakeStorageBufferDesc(256u, BufferUsage::Indirect)};
    specs[4] = {devSumBuf, MakeStorageBufferDesc(256u)};
    specs[5] = {hostSumBuf, MakeStorageBufferDesc(256u, BufferUsage::MapRead)};

    RuntimeComputeBinding b0[2]{};
    b0[0] = {0u, 0u, false, {candState, 0u, 260u, 4u, 65u, 256u, ComputeAccessMode::ReadWrite, ShaderStage::Compute, 1u},
             specs[0].desc, {}, {}, {}};
    b0[1] = {0u, 1u, false, {visBuf, 0u, 260u, 4u, 65u, 256u, ComputeAccessMode::ReadWrite, ShaderStage::Compute, 1u},
             specs[1].desc, {}, {}, {}};

    RuntimeComputeBinding b1[3]{};
    b1[0] = {0u, 0u, false, {countBuf, 0u, 4u, 4u, 1u, 256u, ComputeAccessMode::ReadWrite, ShaderStage::Compute, 1u},
             specs[2].desc, {}, {}, {}};
    b1[1] = {0u, 1u, false,
             {indBuf, 0u, kDrawIndexedIndirectArgsSize, 20u, 1u, 256u, ComputeAccessMode::ReadWrite,
              ShaderStage::Compute, 1u},
             specs[3].desc, {}, {}, {}};
    b1[2] = {0u, 2u, false,
             {devSumBuf, 0u, sizeof(ComputeCompletionPayload), 64u, 1u, 256u, ComputeAccessMode::ReadWrite,
              ShaderStage::Compute, 1u},
             specs[4].desc, {}, {}, {}};

    // Segment 0: compute update (65 items, wg 64)
    ComputeCommandEncoder enc0;
    NOVA_CHECK(ctx, enc0.Initialize(alloc.Context(), 1u).IsOk());
    (void)enc0.SetComputePipeline(pipe0, 0u);
    (void)enc0.SetComputeBindGroup(0u, bg0, Span<const RuntimeComputeBinding>(b0, 2u));
    (void)enc0.Dispatch(2u, 1u, 1u, 65u, 64u);
    Result<ComputeCommandBuffer> cb0 = enc0.Finish();
    NOVA_CHECK(ctx, cb0.IsOk());

    // Segment 1: publish indirect args + async completion summary copy + HostRead barrier
    ComputeCommandEncoder enc1;
    NOVA_CHECK(ctx, enc1.Initialize(alloc.Context(), 1u).IsOk());
    (void)enc1.SetComputePipeline(pipe1, 1u);
    (void)enc1.SetComputeBindGroup(0u, bg1, Span<const RuntimeComputeBinding>(b1, 3u));
    (void)enc1.Dispatch(1u, 1u, 1u, 1u, 1u);
    ComputeBarrier c2t = MakeComputeBufferBarrier(devSumBuf, 0u, sizeof(ComputeCompletionPayload),
                                                  ComputeStageMask::ComputeShader, ComputeAccessMask::StorageWrite,
                                                  ComputeStageMask::Transfer, ComputeAccessMask::TransferRead);
    (void)enc1.RecordBarriers(Span<const ComputeBarrier>(&c2t, 1u));
    (void)enc1.CopyBufferToBuffer(devSumBuf, 0u, hostSumBuf, 0u, sizeof(ComputeCompletionPayload), true);
    ComputeBarrier t2h = MakeComputeBufferBarrier(hostSumBuf, 0u, sizeof(ComputeCompletionPayload),
                                                  ComputeStageMask::Transfer, ComputeAccessMask::TransferWrite,
                                                  ComputeStageMask::Host, ComputeAccessMask::HostRead);
    (void)enc1.RecordBarriers(Span<const ComputeBarrier>(&t2h, 1u));
    Result<ComputeCommandBuffer> cb1 = enc1.Finish();
    NOVA_CHECK(ctx, cb1.IsOk());

    // Segment 2 (LAST SEGMENT): explicit cross-segment barriers + render pass single indirect draw
    ComputeCommandEncoder enc2;
    NOVA_CHECK(ctx, enc2.Initialize(alloc.Context(), 1u).IsOk());
    ComputeBarrier seg2Barriers[3] = {
        MakeComputeBufferBarrier(candState, 0u, 260u, ComputeStageMask::ComputeShader, ComputeAccessMask::StorageWrite,
                                 ComputeStageMask::VertexShader, ComputeAccessMask::StorageRead),
        MakeComputeBufferBarrier(visBuf, 0u, 260u, ComputeStageMask::ComputeShader, ComputeAccessMask::StorageWrite,
                                 ComputeStageMask::VertexShader, ComputeAccessMask::StorageRead),
        MakeComputeBufferBarrier(indBuf, 0u, kDrawIndexedIndirectArgsSize, ComputeStageMask::ComputeShader,
                                 ComputeAccessMask::StorageWrite, ComputeStageMask::DrawIndirect,
                                 ComputeAccessMask::IndirectRead),
    };
    (void)enc2.RecordBarriers(Span<const ComputeBarrier>(seg2Barriers, 3u));
    (void)enc2.BeginRenderPass(1u, rtView);
    SingleIndirectDrawDesc id{indBuf, 0u, 6u, 65u, candState, 0u, 260u, visBuf, 0u, 260u, fix.outputDigest};
    (void)enc2.DrawIndexedIndirectSingle(id, 2u);
    (void)enc2.EndRenderPass(1u);
    Result<ComputeCommandBuffer> cb2 = enc2.Finish();
    NOVA_CHECK(ctx, cb2.IsOk());

    ComputeSubmissionSegment segments[3]{};
    segments[0] = {&cb0.Value(), 0u, false, true, candState, false, {}, 0u, {}, 0u};
    segments[1] = {&cb1.Value(), 1u, false, false, {}, true, devSumBuf, 0u, hostSumBuf, 0u};
    segments[2] = {&cb2.Value(), 2u, true, false, {}, false, {}, 0u, {}, 0u};

    ComputeDispatchSession session;
    NOVA_CHECK(ctx, session.Initialize(alloc.Context(), caps, 9001u, 42u).IsOk());
    NOVA_CHECK(ctx, session.SetCommittedBaseline(baselineState, 10u, 500u).IsOk());

    ComputeTurnRequest req{};
    req.substepStart = 30u;
    req.substepEnd = 33u;
    req.nextInputCursor = 504u;
    req.candidateStateBuffer = candState;
    req.segments = Span<const ComputeSubmissionSegment>(segments, 3u);
    req.kernels = Span<const ComputeKernelReflection>(fix.kernels, 2u);
    req.buffers = Span<const ComputeBufferResourceSpec>(specs, 6u);

    struct SubmitDriver {
        u32 failSegmentIndex = kInvalidIndex32;
        u64 nextFence = 100u;
        u32 epoch = 1u;
    } driver{};

    auto submitCb = [](u32 segIdx, const ComputeSubmissionSegment&, void* ud) noexcept -> Result<SubmissionToken> {
        SubmitDriver* d = static_cast<SubmitDriver*>(ud);
        if (segIdx == d->failSegmentIndex) {
            return Result<SubmissionToken>::Failure(
                    Error{ErrorCode::InternalError, StringView("Test.Submit"),
                          StringView("injected last-segment submit failure"), segIdx});
        }
        return Result<SubmissionToken>::Success(SubmissionToken{++d->nextFence, d->epoch});
    };

    // 1. Inject LAST-SEGMENT (segment 2) submit failure!
    driver.failSegmentIndex = 2u;
    const ComputeSegmentedSubmitResult failRes = session.SubmitSegmentedFrame(req, submitCb, &driver);
    NOVA_CHECK(ctx, !failRes.ok);
    NOVA_CHECK(ctx, !failRes.published);
    NOVA_CHECK(ctx, failRes.totalSegments == 3u);
    NOVA_CHECK(ctx, failRes.succeededSegments == 2u);
    NOVA_CHECK(ctx, failRes.failedSegmentIndex == 2u);
    NOVA_CHECK(ctx, failRes.partialExecutionSuspected);
    NOVA_CHECK(ctx, failRes.previousFrameRedrawable);
    // Candidate page MUST NOT be published; previous baseline & cursor remain intact!
    NOVA_CHECK(ctx, session.CommittedStateBuffer() == baselineState);
    NOVA_CHECK(ctx, session.CommittedContentVersion() == 10u);
    NOVA_CHECK(ctx, session.CommittedInputCursor() == 500u);
    NOVA_CHECK(ctx, session.PendingSummaryCount() == 0u);
    NOVA_CHECK(ctx, session.PendingRetiredPageCount() == 0u);

    // 2. Fix failure and retry valid 3-segment turn; hold a snapshot reader lease on old baseline page!
    session.AcquireCommittedPageReader();
    driver.failSegmentIndex = kInvalidIndex32;
    const ComputeSegmentedSubmitResult okRes = session.SubmitSegmentedFrame(req, submitCb, &driver);
    NOVA_CHECK(ctx, okRes.ok);
    NOVA_CHECK(ctx, okRes.published);
    NOVA_CHECK(ctx, okRes.succeededSegments == 3u);
    NOVA_CHECK(ctx, !okRes.partialExecutionSuspected);
    NOVA_CHECK(ctx, session.CommittedStateBuffer() == candState);
    NOVA_CHECK(ctx, session.CommittedContentVersion() == 11u);
    NOVA_CHECK(ctx, session.CommittedInputCursor() == 504u);
    NOVA_CHECK(ctx, session.PendingRetiredPageCount() == 1u);
    NOVA_CHECK(ctx, session.PendingSummaryCount() == 1u);

    // Prepare host staging completion payload.
    ComputeCompletionPayload payload{};
    payload.magic = kComputeCompletionMagic;
    payload.aliveCount = 0u;
    payload.emittedCount = 65u;
    payload.droppedCount = 1u;
    payload.overflowCount = 0u;
    payload.drainLatched = 1u;
    payload.substepStart = 30u;
    payload.substepEnd = 33u;
    payload.firstDrainSubstep = 33u;
    u8 stagingBytes[sizeof(ComputeCompletionPayload)]{};
    memcpy(stagingBytes, &payload, sizeof(payload));

    u32 drainCbCount = 0u;
    u64 observedDrainStep = 0u;
    auto drainCb = [](const ComputeCompletionSummary& s, void* ud) noexcept {
        u64* pair = static_cast<u64*>(ud);
        pair[0] += 1u;
        pair[1] = s.firstDrainSubstep;
    };
    u64 cbState[2] = {0u, 0u};

    // Stale epoch callback MUST be rejected!
    const Result<u32> staleCb = session.OnFenceCompleted(okRes.lastValidPrefixToken.value, /*callbackEpoch=*/99u,
                                                         Span<const u8>(stagingBytes, sizeof(stagingBytes)), drainCb,
                                                         cbState);
    NOVA_CHECK(ctx, staleCb.Code() == ErrorCode::CrossContext);
    NOVA_CHECK(ctx, cbState[0] == 0u);

    // Valid fence completion delivers async summary once, but old page stays pinned while reader lease is active!
    const Result<u32> doneCb = session.OnFenceCompleted(okRes.lastValidPrefixToken.value, /*callbackEpoch=*/1u,
                                                        Span<const u8>(stagingBytes, sizeof(stagingBytes)), drainCb,
                                                        cbState);
    NOVA_CHECK(ctx, doneCb.IsOk() && doneCb.Value() == 1u);
    drainCbCount = static_cast<u32>(cbState[0]);
    observedDrainStep = cbState[1];
    NOVA_CHECK(ctx, drainCbCount == 1u && observedDrainStep == 33u);
    NOVA_CHECK(ctx, session.LastCompletedSummary().emittedCount == 65u);
    NOVA_CHECK(ctx, session.LastCompletedSummary().droppedCount == 1u);
    NOVA_CHECK(ctx, session.LastCompletedSummary().drainLatched);
    NOVA_CHECK(ctx, session.DrainNotificationDelivered() && session.DrainNotificationCount() == 1u);
    // Old page still held by snapshot reader!
    NOVA_CHECK(ctx, session.PendingRetiredPageCount() == 1u);
    NOVA_CHECK(ctx, session.ReclaimedPageCount() == 0u);

    // Repeating OnFenceCompleted does NOT duplicate drain delivery.
    const Result<u32> repeatCb = session.OnFenceCompleted(okRes.lastValidPrefixToken.value + 5u, 1u,
                                                          Span<const u8>(stagingBytes, sizeof(stagingBytes)), drainCb,
                                                          cbState);
    NOVA_CHECK(ctx, repeatCb.IsOk() && repeatCb.Value() == 0u);
    NOVA_CHECK(ctx, cbState[0] == 1u);

    // Releasing the snapshot reader immediately reclaims the fence-completed old page!
    session.ReleaseCommittedPageReader();
    NOVA_CHECK(ctx, session.PendingRetiredPageCount() == 0u);
    NOVA_CHECK(ctx, session.ReclaimedPageCount() == 1u);

    // Device lost advances epoch and rejects old epoch callbacks.
    const ComputeCapabilities epoch2Caps = MakeValidComputeCaps(2u, true);
    session.HandleDeviceLost(2u, epoch2Caps);
    NOVA_CHECK(ctx, session.DeviceEpoch() == 2u);
    NOVA_CHECK(ctx, !session.HasCommittedBaseline());
    NOVA_CHECK(ctx, session.OnFenceCompleted(999u, 1u, Span<const u8>(stagingBytes, sizeof(stagingBytes)))
                            .Code() == ErrorCode::CrossContext);
}

void CaseVerifierAuditRegressions(TestContext& ctx) {
    TestAllocator alloc;
    const ComputeCapabilities caps = MakeValidComputeCaps(1u, true);

    // Regression #3 (#87): ReadOnlyStorageBuffer and ReadOnlyStorageTexture MUST reject writable runtime bindings.
    {
        ComputeBindingReflection roBindings[2]{};
        roBindings[0] = {0u, 0u, ComputeResourceKind::ReadOnlyStorageBuffer, ComputeAccessMode::ReadOnly,
                         ShaderStage::Compute, 256u, 64u, 4u, 0u, UINT64_C(0xD1)};
        roBindings[1] = {0u, 1u, ComputeResourceKind::ReadOnlyStorageTexture, ComputeAccessMode::ReadOnly,
                         ShaderStage::Compute, 4u, 0u, 0u, 0u, UINT64_C(0xD2)};

        ComputeKernelReflection roKernel{};
        roKernel.kernelId = StringView("k.ro.only");
        roKernel.entryPoint = StringView("roMain");
        roKernel.stage = ShaderStage::Compute;
        roKernel.workgroupSizeX = 64u;
        roKernel.workgroupSizeY = 1u;
        roKernel.workgroupSizeZ = 1u;
        roKernel.requiredCapabilities = ComputeCapabilityBits::Compute | ComputeCapabilityBits::StorageBuffer |
                                        ComputeCapabilityBits::StorageTexture;
        roKernel.payloadFormat = ComputePayloadFormat::Dxil;
        roKernel.payloadByteSize = 128u;
        roKernel.layoutDigest = MakeTestDigest(60u);
        roKernel.reflectionDigest = MakeTestDigest(61u);
        roKernel.payloadDigest = MakeTestDigest(62u);
        roKernel.bindings = Span<const ComputeBindingReflection>(roBindings, 2u);

        ComputeReflectionDiagnostic diag{};
        NOVA_CHECK(ctx, ValidateComputeKernelReflection(roKernel, caps, &diag).IsOk());

        const BufferHandle roBuf = MakeHandle<BufferTag>(1u, 70u, 1u);
        const TextureHandle roTex = MakeHandle<TextureTag>(1u, 71u, 1u);
        const TextureViewHandle roView = MakeHandle<TextureViewTag>(1u, 72u, 1u);
        NormalizedTextureDesc texDesc{};
        texDesc.dimension = TextureDimension::Dim2D;
        texDesc.format = Format::RGBA8Unorm;
        texDesc.extent = {64u, 64u, 1u};
        texDesc.mipLevels = 1u;
        texDesc.arrayLayers = 1u;
        texDesc.usage = TextureUsage::Storage | TextureUsage::Sampled;
        FormatCapabilities fmtCaps{};
        fmtCaps.status = CapabilityStatus::Supported;
        fmtCaps.storage = true;

        RuntimeComputeBinding validRo[2]{};
        validRo[0] = {0u, 0u, false, {roBuf, 0u, 64u, 4u, 16u, 256u, ComputeAccessMode::ReadOnly, ShaderStage::Compute, 1u},
                      MakeStorageBufferDesc(256u), {}, {}, {}};
        validRo[1] = {0u, 1u, true, {}, {}, {roTex, roView, Format::RGBA8Unorm, {}, ComputeAccessMode::ReadOnly,
                      ShaderStage::Compute, ResourceLayout::General, 1u}, texDesc, fmtCaps};
        NOVA_CHECK(ctx, ValidateRuntimeBindingsAgainstKernel(roKernel, Span<const RuntimeComputeBinding>(validRo, 2u),
                                                             caps, &diag)
                                .IsOk());

        // Attempt to bind ReadWrite to ReadOnlyStorageBuffer -> MUST reject!
        RuntimeComputeBinding rwBuf[2] = {validRo[0], validRo[1]};
        rwBuf[0].bufferAccess.access = ComputeAccessMode::ReadWrite;
        NOVA_CHECK(ctx, ValidateRuntimeBindingsAgainstKernel(roKernel, Span<const RuntimeComputeBinding>(rwBuf, 2u),
                                                             caps, &diag)
                                .Code() == ErrorCode::IncompatibleContent);

        // Attempt to bind ReadWrite to ReadOnlyStorageTexture -> MUST reject!
        RuntimeComputeBinding rwTex[2] = {validRo[0], validRo[1]};
        rwTex[1].textureAccess.access = ComputeAccessMode::ReadWrite;
        NOVA_CHECK(ctx, ValidateRuntimeBindingsAgainstKernel(roKernel, Span<const RuntimeComputeBinding>(rwTex, 2u),
                                                             caps, &diag)
                                .Code() == ErrorCode::IncompatibleContent);
    }

    // Regression #2 (#87): Cross-segment missing barrier MUST be caught by PreflightSegmentedFrame!
    {
        P18PipelineFixture fix{};
        fix.Init(true);
        const BufferHandle stateBuf = MakeHandle<BufferTag>(1u, 80u, 1u);
        const BufferHandle visBuf = MakeHandle<BufferTag>(1u, 81u, 1u);
        const BufferHandle countBuf = MakeHandle<BufferTag>(1u, 82u, 1u);
        const BufferHandle indBuf = MakeHandle<BufferTag>(1u, 83u, 1u);
        const BufferHandle devSumBuf = MakeHandle<BufferTag>(1u, 84u, 1u);
        const BufferHandle hostSumBuf = MakeHandle<BufferTag>(1u, 85u, 1u);
        const ComputePipelineHandle pipe0 = MakeHandle<ComputePipelineTag>(1u, 1u, 1u);
        const ComputePipelineHandle pipe1 = MakeHandle<ComputePipelineTag>(1u, 2u, 1u);
        const BindGroupHandle bg0 = MakeHandle<BindGroupTag>(1u, 1u, 1u);
        const BindGroupHandle bg1 = MakeHandle<BindGroupTag>(1u, 2u, 1u);
        const TextureViewHandle rtView = MakeHandle<TextureViewTag>(1u, 1u, 1u);

        ComputeBufferResourceSpec specs[6]{};
        specs[0] = {stateBuf, MakeStorageBufferDesc(1024u)};
        specs[1] = {visBuf, MakeStorageBufferDesc(1024u)};
        specs[2] = {countBuf, MakeStorageBufferDesc(256u)};
        specs[3] = {indBuf, MakeStorageBufferDesc(256u, BufferUsage::Indirect)};
        specs[4] = {devSumBuf, MakeStorageBufferDesc(256u)};
        specs[5] = {hostSumBuf, MakeStorageBufferDesc(256u, BufferUsage::MapRead)};

        RuntimeComputeBinding b0[2]{};
        b0[0] = {0u, 0u, false, {stateBuf, 0u, 260u, 4u, 65u, 256u, ComputeAccessMode::ReadWrite, ShaderStage::Compute, 1u},
                 specs[0].desc, {}, {}, {}};
        b0[1] = {0u, 1u, false, {visBuf, 0u, 260u, 4u, 65u, 256u, ComputeAccessMode::ReadWrite, ShaderStage::Compute, 1u},
                 specs[1].desc, {}, {}, {}};

        RuntimeComputeBinding b1[3]{};
        b1[0] = {0u, 0u, false, {countBuf, 0u, 4u, 4u, 1u, 256u, ComputeAccessMode::ReadWrite, ShaderStage::Compute, 1u},
                 specs[2].desc, {}, {}, {}};
        b1[1] = {0u, 1u, false,
                 {indBuf, 0u, kDrawIndexedIndirectArgsSize, 20u, 1u, 256u, ComputeAccessMode::ReadWrite,
                  ShaderStage::Compute, 1u},
                 specs[3].desc, {}, {}, {}};
        b1[2] = {0u, 2u, false,
                 {devSumBuf, 0u, sizeof(ComputeCompletionPayload), 64u, 1u, 256u, ComputeAccessMode::ReadWrite,
                  ShaderStage::Compute, 1u},
                 specs[4].desc, {}, {}, {}};

        ComputeCommandEncoder e0;
        NOVA_CHECK(ctx, e0.Initialize(alloc.Context(), 1u).IsOk());
        (void)e0.SetComputePipeline(pipe0, 0u);
        (void)e0.SetComputeBindGroup(0u, bg0, Span<const RuntimeComputeBinding>(b0, 2u));
        (void)e0.Dispatch(2u, 1u, 1u, 65u, 64u);
        Result<ComputeCommandBuffer> cb0 = e0.Finish();

        ComputeCommandEncoder e1;
        NOVA_CHECK(ctx, e1.Initialize(alloc.Context(), 1u).IsOk());
        (void)e1.SetComputePipeline(pipe1, 1u);
        (void)e1.SetComputeBindGroup(0u, bg1, Span<const RuntimeComputeBinding>(b1, 3u));
        (void)e1.Dispatch(1u, 1u, 1u, 1u, 1u);
        Result<ComputeCommandBuffer> cb1 = e1.Finish();

        // Segment 2 deliberately omits barriers for seg0's stateBuf/visBuf and seg1's indBuf!
        ComputeCommandEncoder e2;
        NOVA_CHECK(ctx, e2.Initialize(alloc.Context(), 1u).IsOk());
        (void)e2.BeginRenderPass(1u, rtView);
        SingleIndirectDrawDesc id{indBuf, 0u, 6u, 65u, stateBuf, 0u, 260u, visBuf, 0u, 260u, fix.outputDigest};
        (void)e2.DrawIndexedIndirectSingle(id, 2u);
        (void)e2.EndRenderPass(1u);
        Result<ComputeCommandBuffer> cb2 = e2.Finish();

        ComputeSubmissionSegment segs[3]{};
        segs[0] = {&cb0.Value(), 0u, false, true, stateBuf, false, {}, 0u, {}, 0u};
        segs[1] = {&cb1.Value(), 1u, false, false, {}, false, {}, 0u, {}, 0u};
        segs[2] = {&cb2.Value(), 2u, true, false, {}, false, {}, 0u, {}, 0u};

        ComputeDispatchSession session;
        NOVA_CHECK(ctx, session.Initialize(alloc.Context(), caps, 55u, 1u).IsOk());

        ComputeTurnRequest req{};
        req.substepStart = 1u;
        req.substepEnd = 1u;
        req.nextInputCursor = 1u;
        req.candidateStateBuffer = stateBuf;
        req.segments = Span<const ComputeSubmissionSegment>(segs, 3u);
        req.kernels = Span<const ComputeKernelReflection>(fix.kernels, 2u);
        req.buffers = Span<const ComputeBufferResourceSpec>(specs, 6u);

        const ComputeSegmentedPreflightResult pre = session.PreflightSegmentedFrame(req);
        NOVA_CHECK(ctx, !pre.ok);
        NOVA_CHECK(ctx, pre.failedSegmentIndex == 2u);
        NOVA_CHECK(ctx, pre.code == ErrorCode::InvalidState);
    }

    // Regression #1 (#87): OnFenceCompleted must preflight ALL ready summaries atomically BEFORE mutating/compacting.
    {
        P18PipelineFixture fix{};
        fix.Init(true);
        const BufferHandle countBuf = MakeHandle<BufferTag>(1u, 90u, 1u);
        const BufferHandle indBuf = MakeHandle<BufferTag>(1u, 91u, 1u);
        const BufferHandle devSumBuf = MakeHandle<BufferTag>(1u, 92u, 1u);
        const BufferHandle hostSumBuf = MakeHandle<BufferTag>(1u, 93u, 1u);
        const ComputePipelineHandle pipe1 = MakeHandle<ComputePipelineTag>(1u, 2u, 1u);
        const BindGroupHandle bg1 = MakeHandle<BindGroupTag>(1u, 2u, 1u);

        ComputeBufferResourceSpec specs[4]{};
        specs[0] = {countBuf, MakeStorageBufferDesc(256u)};
        specs[1] = {indBuf, MakeStorageBufferDesc(256u, BufferUsage::Indirect)};
        specs[2] = {devSumBuf, MakeStorageBufferDesc(256u)};
        specs[3] = {hostSumBuf, MakeStorageBufferDesc(256u, BufferUsage::MapRead)};

        RuntimeComputeBinding b1[3]{};
        b1[0] = {0u, 0u, false, {countBuf, 0u, 4u, 4u, 1u, 256u, ComputeAccessMode::ReadWrite, ShaderStage::Compute, 1u},
                 specs[0].desc, {}, {}, {}};
        b1[1] = {0u, 1u, false,
                 {indBuf, 0u, kDrawIndexedIndirectArgsSize, 20u, 1u, 256u, ComputeAccessMode::ReadWrite,
                  ShaderStage::Compute, 1u},
                 specs[1].desc, {}, {}, {}};
        b1[2] = {0u, 2u, false,
                 {devSumBuf, 0u, sizeof(ComputeCompletionPayload), 64u, 1u, 256u, ComputeAccessMode::ReadWrite,
                  ShaderStage::Compute, 1u},
                 specs[2].desc, {}, {}, {}};

        auto makeSummaryCmd = [&](u64 dstOff) -> Result<ComputeCommandBuffer> {
            ComputeCommandEncoder e;
            (void)e.Initialize(alloc.Context(), 1u);
            (void)e.SetComputePipeline(pipe1, 1u);
            (void)e.SetComputeBindGroup(0u, bg1, Span<const RuntimeComputeBinding>(b1, 3u));
            (void)e.Dispatch(1u, 1u, 1u, 1u, 1u);
            ComputeBarrier c2t = MakeComputeBufferBarrier(devSumBuf, 0u, sizeof(ComputeCompletionPayload),
                                                          ComputeStageMask::ComputeShader, ComputeAccessMask::StorageWrite,
                                                          ComputeStageMask::Transfer, ComputeAccessMask::TransferRead);
            (void)e.RecordBarriers(Span<const ComputeBarrier>(&c2t, 1u));
            (void)e.CopyBufferToBuffer(devSumBuf, 0u, hostSumBuf, dstOff, sizeof(ComputeCompletionPayload), true);
            ComputeBarrier t2h = MakeComputeBufferBarrier(hostSumBuf, dstOff, sizeof(ComputeCompletionPayload),
                                                          ComputeStageMask::Transfer, ComputeAccessMask::TransferWrite,
                                                          ComputeStageMask::Host, ComputeAccessMask::HostRead);
            (void)e.RecordBarriers(Span<const ComputeBarrier>(&t2h, 1u));
            return e.Finish();
        };

        Result<ComputeCommandBuffer> c0 = makeSummaryCmd(0u);
        Result<ComputeCommandBuffer> c1 = makeSummaryCmd(64u);
        Result<ComputeCommandBuffer> c2 = makeSummaryCmd(128u);
        NOVA_CHECK(ctx, c0.IsOk() && c1.IsOk() && c2.IsOk());

        ComputeDispatchSession session;
        NOVA_CHECK(ctx, session.Initialize(alloc.Context(), caps, 88u, 2u).IsOk());

        // Submit 3 summaries with fences: E0=5, E1=10, E2=6 (exact counterexample order from #87!).
        u64 fenceValues[3] = {5u, 10u, 6u};
        u32 submitIdx = 0u;
        auto submitFixed = [](u32, const ComputeSubmissionSegment&, void* ud) noexcept -> Result<SubmissionToken> {
            u64* v = static_cast<u64*>(ud);
            return Result<SubmissionToken>::Success(SubmissionToken{*v, 1u});
        };

        const ComputeCommandBuffer* cbs[3] = {&c0.Value(), &c1.Value(), &c2.Value()};
        const u64 offsets[3] = {0u, 64u, 128u};
        for (submitIdx = 0u; submitIdx < 3u; ++submitIdx) {
            ComputeSubmissionSegment seg{};
            seg.commandBuffer = cbs[submitIdx];
            seg.hasCompletionSummary = true;
            seg.deviceSummaryBuffer = devSumBuf;
            seg.hostStagingBuffer = hostSumBuf;
            seg.hostStagingOffset = offsets[submitIdx];
            ComputeTurnRequest req{};
            req.substepStart = submitIdx;
            req.substepEnd = submitIdx;
            req.nextInputCursor = submitIdx + 1u;
            req.segments = Span<const ComputeSubmissionSegment>(&seg, 1u);
            req.kernels = Span<const ComputeKernelReflection>(fix.kernels, 2u);
            req.buffers = Span<const ComputeBufferResourceSpec>(specs, 4u);
            const ComputeSegmentedSubmitResult sr = session.SubmitSegmentedFrame(req, submitFixed, &fenceValues[submitIdx]);
            NOVA_CHECK(ctx, sr.ok && sr.published);
        }
        NOVA_CHECK(ctx, session.PendingSummaryCount() == 3u);

        // Staging buffer: E0 valid+drain, E1 valid, E2 BAD MAGIC!
        u8 staging[192]{};
        ComputeCompletionPayload p0{};
        p0.magic = kComputeCompletionMagic;
        p0.drainLatched = 1u;
        p0.firstDrainSubstep = 5u;
        ComputeCompletionPayload p1{};
        p1.magic = kComputeCompletionMagic;
        ComputeCompletionPayload p2{};
        p2.magic = 0xBAD0BAD0u; // Corrupted magic!
        memcpy(staging + 0u, &p0, sizeof(p0));
        memcpy(staging + 64u, &p1, sizeof(p1));
        memcpy(staging + 128u, &p2, sizeof(p2));

        u32 drainCalls = 0u;
        auto countDrain = [](const ComputeCompletionSummary&, void* ud) noexcept {
            ++(*static_cast<u32*>(ud));
        };

        // Call OnFenceCompleted(6): E2 fails magic -> MUST NOT fire drain, MUST NOT corrupt/compact queue!
        const Result<u32> failFence = session.OnFenceCompleted(6u, 1u, Span<const u8>(staging, sizeof(staging)),
                                                               countDrain, &drainCalls);
        NOVA_CHECK(ctx, failFence.Code() == ErrorCode::IncompatibleContent);
        NOVA_CHECK(ctx, drainCalls == 0u);
        NOVA_CHECK(ctx, !session.DrainNotificationDelivered());
        NOVA_CHECK(ctx, session.CompletedFenceValue() == 0u);
        NOVA_CHECK(ctx, session.PendingSummaryCount() == 3u);

        // Now fix E2 magic and retry OnFenceCompleted(6): E0 & E2 complete cleanly, E1 remains pending (1)!
        p2.magic = kComputeCompletionMagic;
        memcpy(staging + 128u, &p2, sizeof(p2));
        const Result<u32> okFence6 = session.OnFenceCompleted(6u, 1u, Span<const u8>(staging, sizeof(staging)),
                                                              countDrain, &drainCalls);
        NOVA_CHECK(ctx, okFence6.IsOk() && okFence6.Value() == 2u);
        NOVA_CHECK(ctx, drainCalls == 1u);
        NOVA_CHECK(ctx, session.PendingSummaryCount() == 1u);

        // Complete E1 (fence 10) -> queue empties cleanly, drain still fired only once!
        const Result<u32> okFence10 = session.OnFenceCompleted(10u, 1u, Span<const u8>(staging, sizeof(staging)),
                                                               countDrain, &drainCalls);
        NOVA_CHECK(ctx, okFence10.IsOk() && okFence10.Value() == 1u);
        NOVA_CHECK(ctx, drainCalls == 1u);
        NOVA_CHECK(ctx, session.PendingSummaryCount() == 0u);
    }

    NOVA_CHECK(ctx, alloc.ActiveBlocks() == 0u && alloc.ActiveBytes() == 0u);
}

void CaseRound6ReflectionOverflowAndNonComputeFailClosed(TestContext& ctx) {
    const ComputeCapabilities caps = MakeValidComputeCaps(1u, true);
    const ComputeCapabilities webCaps =
            BuildComputeCapabilities(GraphicsProfile::WebWebGL2, MakeComputeDeviceCaps(BackendType::WebGL2), 1u, false);
    ComputeCapabilities noQueueCaps = caps;
    noQueueCaps.supportsComputeQueue = false;
    ComputeCapabilities autoBackendCaps = caps;
    autoBackendCaps.backend = BackendType::Auto;
    ComputeCapabilities mismatchCaps = caps;
    mismatchCaps.profile = GraphicsProfile::WindowsD3D12;
    mismatchCaps.backend = BackendType::Vulkan;
    ComputeCapabilities invalidProfileCaps = caps;
    invalidProfileCaps.profile = GraphicsProfile::Invalid;

    ComputeBindingReflection baseBindings[1]{};
    baseBindings[0] = {0u, 0u, ComputeResourceKind::ReadWriteStorageBuffer, ComputeAccessMode::ReadWrite,
                       ShaderStage::Compute, 256u, 256u, 4u, 0u, UINT64_C(0x55AA)};

    ComputeKernelReflection kernel{};
    kernel.variantKey = StringView("r6.var");
    kernel.kernelId = StringView("r6.kernel");
    kernel.entryPoint = StringView("r6Main");
    kernel.stage = ShaderStage::Compute;
    kernel.workgroupSizeX = 64u;
    kernel.workgroupSizeY = 1u;
    kernel.workgroupSizeZ = 1u;
    kernel.requiredCapabilities = ComputeCapabilityBits::Compute | ComputeCapabilityBits::StorageBuffer;
    kernel.payloadFormat = ComputePayloadFormat::Dxil;
    kernel.payloadByteSize = 256u;
    kernel.layoutDigest = MakeTestDigest(50u);
    kernel.reflectionDigest = MakeTestDigest(51u);
    kernel.payloadDigest = MakeTestDigest(52u);
    kernel.outputLayoutDigest = MakeTestDigest(53u);
    kernel.bindings = Span<const ComputeBindingReflection>(baseBindings, 1u);

    StringView stageSeq[1] = {StringView("r6.kernel")};
    ComputeBindingReflection vsRead[1]{};
    vsRead[0] = {0u, 0u, ComputeResourceKind::ReadOnlyStorageBuffer, ComputeAccessMode::ReadOnly,
                 ShaderStage::Vertex, 256u, 256u, 4u, 0u, UINT64_C(0x55AA)};

    ComputePurposeReflection purpose{};
    purpose.purposeId = StringView("r6.purpose");
    purpose.stageSequence = Span<const StringView>(stageSeq, 1u);
    purpose.workgroupVariant = 64u;
    purpose.statePageLayoutDigest = MakeTestDigest(54u);
    purpose.outputPageLayoutDigest = kernel.outputLayoutDigest;
    purpose.materialPurposeId = StringView("r6.mat");
    purpose.drawMode = ComputeDrawMode::DirectInstanced;
    purpose.vertexReadBindings = Span<const ComputeBindingReflection>(vsRead, 1u);

    ComputeReflectionDiagnostic diag{};
    NOVA_CHECK(ctx, ValidateComputeKernelReflection(kernel, caps, &diag).IsOk());
    NOVA_CHECK(ctx, ValidateComputePurposeReflection(purpose, Span<const ComputeKernelReflection>(&kernel, 1u), caps,
                                                     &diag)
                            .IsOk());

    // 1. Non-compute / invalid / mismatched capabilities fail closed across reflection APIs.
    const ComputeCapabilities badCapsList[5] = {webCaps, noQueueCaps, autoBackendCaps, mismatchCaps,
                                                invalidProfileCaps};
    for (u32 i = 0; i < 5u; ++i) {
        NOVA_CHECK(ctx, ValidateComputeKernelReflection(kernel, badCapsList[i], &diag).Code() ==
                                ErrorCode::UnsupportedPlatform);
        NOVA_CHECK(ctx, ValidateComputePurposeReflection(purpose, Span<const ComputeKernelReflection>(&kernel, 1u),
                                                         badCapsList[i], &diag)
                                .Code() == ErrorCode::UnsupportedPlatform);
        NOVA_CHECK(ctx, ValidateRuntimeBindingsAgainstKernel(kernel, {}, badCapsList[i], &diag).Code() ==
                                ErrorCode::UnsupportedPlatform);
    }

    // 2. Workgroup invocation product overflow in both EvaluateComputeEligibility and ValidateComputeKernelReflection.
    const ComputeEligibilityReport ovElig =
            EvaluateComputeEligibility(caps, 0x10000000u, 0x10000000u, 0x10000000u, 0u, 1u, 1u, 256u);
    NOVA_CHECK(ctx, !ovElig.directInstancedEligible && ovElig.rejectionCode == ErrorCode::SizeOverflow);

    ComputeKernelReflection ovKernel = kernel;
    ovKernel.workgroupSizeX = 0x10000000u;
    ovKernel.workgroupSizeY = 0x10000000u;
    ovKernel.workgroupSizeZ = 0x10000000u;
    NOVA_CHECK(ctx, ValidateComputeKernelReflection(ovKernel, caps, &diag).Code() == ErrorCode::SizeOverflow);

    // 3. Invalid capability bits, missing Compute bit, embedded NUL, invalid resource kind / access mode, ordering.
    ComputeKernelReflection badCapBits = kernel;
    badCapBits.requiredCapabilities =
            ComputeCapabilityBits::Compute | static_cast<ComputeCapabilityBits>(1u << 5);
    NOVA_CHECK(ctx, ValidateComputeKernelReflection(badCapBits, caps, &diag).Code() == ErrorCode::UnsupportedPlatform);

    ComputeKernelReflection noComputeBit = kernel;
    noComputeBit.requiredCapabilities = ComputeCapabilityBits::StorageBuffer;
    NOVA_CHECK(ctx, ValidateComputeKernelReflection(noComputeBit, caps, &diag).Code() == ErrorCode::InvalidArgument);

    const char nulName[] = {'k', '\0', '1'};
    ComputeKernelReflection nulKernel = kernel;
    nulKernel.kernelId = StringView(nulName, 3u);
    NOVA_CHECK(ctx, ValidateComputeKernelReflection(nulKernel, caps, &diag).Code() == ErrorCode::InvalidArgument);
    ComputeKernelReflection nulVariant = kernel;
    nulVariant.variantKey = StringView(nulName, 3u);
    NOVA_CHECK(ctx, ValidateComputeKernelReflection(nulVariant, caps, &diag).Code() == ErrorCode::InvalidArgument);

    ComputeBindingReflection badKind[1] = {baseBindings[0]};
    badKind[0].kind = static_cast<ComputeResourceKind>(99u);
    ComputeKernelReflection badKindKernel = kernel;
    badKindKernel.bindings = Span<const ComputeBindingReflection>(badKind, 1u);
    NOVA_CHECK(ctx, ValidateComputeKernelReflection(badKindKernel, caps, &diag).Code() ==
                            ErrorCode::IncompatibleContent);

    ComputeBindingReflection badAccess[1] = {baseBindings[0]};
    badAccess[0].access = static_cast<ComputeAccessMode>(99u);
    ComputeKernelReflection badAccessKernel = kernel;
    badAccessKernel.bindings = Span<const ComputeBindingReflection>(badAccess, 1u);
    NOVA_CHECK(ctx, ValidateComputeKernelReflection(badAccessKernel, caps, &diag).Code() ==
                            ErrorCode::IncompatibleContent);

    ComputeBindingReflection badOrder[2] = {baseBindings[0], baseBindings[0]};
    badOrder[0].binding = 2u;
    badOrder[0].physicalSlot = 0u;
    badOrder[1].binding = 1u;
    badOrder[1].physicalSlot = 1u;
    ComputeKernelReflection badOrderKernel = kernel;
    badOrderKernel.bindings = Span<const ComputeBindingReflection>(badOrder, 2u);
    NOVA_CHECK(ctx, ValidateComputeKernelReflection(badOrderKernel, caps, &diag).Code() == ErrorCode::DuplicateKey);

    ComputeBindingReflection badAlign[1] = {baseBindings[0]};
    badAlign[0].alignment = 6u;
    ComputeKernelReflection badAlignKernel = kernel;
    badAlignKernel.bindings = Span<const ComputeBindingReflection>(badAlign, 1u);
    NOVA_CHECK(ctx, ValidateComputeKernelReflection(badAlignKernel, caps, &diag).Code() == ErrorCode::InvalidAlignment);

    ComputeBindingReflection badMinSz[1] = {baseBindings[0]};
    badMinSz[0].elementStride = 32u;
    badMinSz[0].minByteSize = 16u;
    ComputeKernelReflection badMinSzKernel = kernel;
    badMinSzKernel.bindings = Span<const ComputeBindingReflection>(badMinSz, 1u);
    NOVA_CHECK(ctx, ValidateComputeKernelReflection(badMinSzKernel, caps, &diag).Code() == ErrorCode::InvalidArgument);

    // 4. Purpose validation edge cases: bad drawMode, embedded NUL, missing stage, duplicate physicalSlot.
    ComputePurposeReflection badPurpose = purpose;
    badPurpose.drawMode = static_cast<ComputeDrawMode>(7u);
    NOVA_CHECK(ctx, ValidateComputePurposeReflection(badPurpose, Span<const ComputeKernelReflection>(&kernel, 1u), caps,
                                                     &diag)
                            .Code() == ErrorCode::InvalidArgument);

    badPurpose = purpose;
    badPurpose.materialPurposeId = StringView(nulName, 3u);
    NOVA_CHECK(ctx, ValidateComputePurposeReflection(badPurpose, Span<const ComputeKernelReflection>(&kernel, 1u), caps,
                                                     &diag)
                            .Code() == ErrorCode::InvalidArgument);

    StringView missingSeq[1] = {StringView("no.such.kernel")};
    badPurpose = purpose;
    badPurpose.stageSequence = Span<const StringView>(missingSeq, 1u);
    NOVA_CHECK(ctx, ValidateComputePurposeReflection(badPurpose, Span<const ComputeKernelReflection>(&kernel, 1u), caps,
                                                     &diag)
                            .Code() == ErrorCode::MissingDependency);

    ComputeBindingReflection dupSlotVs[2] = {vsRead[0], vsRead[0]};
    dupSlotVs[1].binding = 1u; // Same physicalSlot 0!
    badPurpose = purpose;
    badPurpose.vertexReadBindings = Span<const ComputeBindingReflection>(dupSlotVs, 2u);
    NOVA_CHECK(ctx, ValidateComputePurposeReflection(badPurpose, Span<const ComputeKernelReflection>(&kernel, 1u), caps,
                                                     &diag)
                            .Code() == ErrorCode::DuplicateKey);

    // 5. ShaderSection validation: invalid profile/backend, mismatch, buildId > 63B, bad version, duplicate keys.
    ComputeShaderSectionDesc sec{};
    sec.buildId = StringView("build-r6");
    sec.targetProfile = GraphicsProfile::WindowsD3D12;
    sec.backend = BackendType::D3D12;
    sec.toolchainDigest = MakeTestDigest(55u);
    sec.kernels = Span<const ComputeKernelReflection>(&kernel, 1u);
    sec.purposes = Span<const ComputePurposeReflection>(&purpose, 1u);
    NOVA_CHECK(ctx, ValidateComputeShaderSection(sec, caps, &diag).IsOk());

    ComputeShaderSectionDesc badSec = sec;
    badSec.contractVersion = 99u;
    NOVA_CHECK(ctx, ValidateComputeShaderSection(badSec, caps, &diag).Code() == ErrorCode::VersionMismatch);

    badSec = sec;
    badSec.buildId = StringView("0123456789012345678901234567890123456789012345678901234567890123"); // 64 bytes
    NOVA_CHECK(ctx, ValidateComputeShaderSection(badSec, caps, &diag).Code() == ErrorCode::InvalidArgument);

    badSec = sec;
    badSec.targetProfile = GraphicsProfile::Invalid;
    NOVA_CHECK(ctx, ValidateComputeShaderSection(badSec, caps, &diag).Code() == ErrorCode::InvalidArgument);

    badSec = sec;
    badSec.backend = BackendType::Auto;
    NOVA_CHECK(ctx, ValidateComputeShaderSection(badSec, caps, &diag).Code() == ErrorCode::InvalidArgument);

    badSec = sec;
    badSec.backend = BackendType::Vulkan;
    NOVA_CHECK(ctx, ValidateComputeShaderSection(badSec, caps, &diag).Code() == ErrorCode::IncompatibleContent);

    badSec = sec;
    badSec.toolchainDigest = Digest256{};
    NOVA_CHECK(ctx, ValidateComputeShaderSection(badSec, caps, &diag).Code() == ErrorCode::InvalidArgument);

    NOVA_CHECK(ctx, ValidateComputeShaderSection(sec, noQueueCaps, &diag).Code() == ErrorCode::UnsupportedPlatform);

    ComputeCapabilities vkCaps = BuildComputeCapabilities(GraphicsProfile::AndroidVulkan,
                                                          MakeComputeDeviceCaps(BackendType::Vulkan), 1u, true);
    NOVA_CHECK(ctx, ValidateComputeShaderSection(sec, vkCaps, &diag).Code() == ErrorCode::IncompatibleContent);

    ComputeKernelReflection dupKernels[2] = {kernel, kernel};
    badSec = sec;
    badSec.kernels = Span<const ComputeKernelReflection>(dupKernels, 2u);
    NOVA_CHECK(ctx, ValidateComputeShaderSection(badSec, caps, &diag).Code() == ErrorCode::DuplicateKey);

    // 6. Runtime bindings: UniformBuffer, SampledTexture, Sampler rejection, and RW texture subresource aliasing.
    ComputeBindingReflection uboTexBinds[3]{};
    uboTexBinds[0] = {0u, 0u, ComputeResourceKind::UniformBuffer, ComputeAccessMode::ReadOnly, ShaderStage::Compute,
                      16u, 64u, 0u, 0u, UINT64_C(0xC1)};
    uboTexBinds[1] = {0u, 1u, ComputeResourceKind::SampledTexture, ComputeAccessMode::ReadOnly, ShaderStage::Compute,
                      4u, 0u, 0u, 0u, UINT64_C(0xC2)};
    uboTexBinds[2] = {0u, 2u, ComputeResourceKind::ReadWriteStorageTexture, ComputeAccessMode::ReadWrite,
                      ShaderStage::Compute, 4u, 0u, 0u, 1u, UINT64_C(0xC3)};
    ComputeKernelReflection utKernel = kernel;
    utKernel.requiredCapabilities = ComputeCapabilityBits::Compute | ComputeCapabilityBits::StorageTexture;
    utKernel.bindings = Span<const ComputeBindingReflection>(uboTexBinds, 3u);
    NOVA_CHECK(ctx, ValidateComputeKernelReflection(utKernel, caps, &diag).IsOk());

    NormalizedBufferDesc uboDesc{};
    uboDesc.usage = BufferUsage::Uniform | BufferUsage::CopyDst;
    uboDesc.memory = MemoryType::GPUOnly;
    uboDesc.size = 256u;

    NormalizedTextureDesc texDesc{};
    texDesc.dimension = TextureDimension::Dim2D;
    texDesc.format = Format::RGBA8Unorm;
    texDesc.extent = {64u, 64u, 1u};
    texDesc.mipLevels = 2u;
    texDesc.arrayLayers = 2u;
    texDesc.usage = TextureUsage::Sampled | TextureUsage::Storage;
    FormatCapabilities fmtCaps{};
    fmtCaps.status = CapabilityStatus::Supported;
    fmtCaps.sampled = true;
    fmtCaps.storage = true;

    const BufferHandle uboBuf = MakeHandle<BufferTag>(1u, 200u, 1u);
    const TextureHandle sharedTex = MakeHandle<TextureTag>(1u, 201u, 1u);
    const TextureViewHandle viewMip0 = MakeHandle<TextureViewTag>(1u, 202u, 1u);
    const TextureViewHandle viewMip1 = MakeHandle<TextureViewTag>(1u, 203u, 1u);

    SubresourceRange mip0{TextureAspect::Color, 0u, 1u, 0u, 1u};
    SubresourceRange mip1{TextureAspect::Color, 1u, 1u, 0u, 1u};

    RuntimeComputeBinding rtUt[3]{};
    rtUt[0] = {0u, 0u, false, {uboBuf, 0u, 64u, 0u, 0u, 16u, ComputeAccessMode::ReadOnly, ShaderStage::Compute, 1u},
               uboDesc, {}, {}, {}};
    rtUt[1] = {0u, 1u, true, {}, {}, {sharedTex, viewMip0, Format::RGBA8Unorm, mip0, ComputeAccessMode::ReadOnly,
               ShaderStage::Compute, ResourceLayout::General, 1u}, texDesc, fmtCaps};
    rtUt[2] = {0u, 2u, true, {}, {}, {sharedTex, viewMip1, Format::RGBA8Unorm, mip1, ComputeAccessMode::ReadWrite,
               ShaderStage::Compute, ResourceLayout::General, 1u}, texDesc, fmtCaps};

    // Disjoint mips on the same texture -> OK!
    NOVA_CHECK(ctx, ValidateRuntimeBindingsAgainstKernel(utKernel, Span<const RuntimeComputeBinding>(rtUt, 3u), caps,
                                                         &diag)
                            .IsOk());

    // Overlapping mip subresource with writable storage texture -> InvalidState alias!
    RuntimeComputeBinding aliasTex[3] = {rtUt[0], rtUt[1], rtUt[2]};
    aliasTex[2].textureAccess.range = mip0;
    NOVA_CHECK(ctx, ValidateRuntimeBindingsAgainstKernel(utKernel, Span<const RuntimeComputeBinding>(aliasTex, 3u),
                                                         caps, &diag)
                            .Code() == ErrorCode::InvalidState);

    // UniformBuffer missing BufferUsage::Uniform -> InvalidState.
    RuntimeComputeBinding badUbo[3] = {rtUt[0], rtUt[1], rtUt[2]};
    badUbo[0].bufferDesc.usage = BufferUsage::Storage;
    NOVA_CHECK(ctx, ValidateRuntimeBindingsAgainstKernel(utKernel, Span<const RuntimeComputeBinding>(badUbo, 3u), caps,
                                                         &diag)
                            .Code() == ErrorCode::InvalidState);

    // UniformBuffer stale epoch -> CrossContext.
    RuntimeComputeBinding staleUbo[3] = {rtUt[0], rtUt[1], rtUt[2]};
    staleUbo[0].bufferAccess.buffer = MakeHandle<BufferTag>(7u, 200u, 1u);
    NOVA_CHECK(ctx, ValidateRuntimeBindingsAgainstKernel(utKernel, Span<const RuntimeComputeBinding>(staleUbo, 3u),
                                                         caps, &diag)
                            .Code() == ErrorCode::CrossContext);

    // SampledTexture OOB mip level -> OutOfCapacity.
    RuntimeComputeBinding oobTex[3] = {rtUt[0], rtUt[1], rtUt[2]};
    oobTex[1].textureAccess.range = SubresourceRange{TextureAspect::Color, 2u, 1u, 0u, 1u};
    NOVA_CHECK(ctx, ValidateRuntimeBindingsAgainstKernel(utKernel, Span<const RuntimeComputeBinding>(oobTex, 3u), caps,
                                                         &diag)
                            .Code() == ErrorCode::OutOfCapacity);

    // Duplicate runtime binding slot -> DuplicateKey.
    RuntimeComputeBinding dupRt[2] = {rtUt[0], rtUt[0]};
    NOVA_CHECK(ctx, ValidateRuntimeBindingsAgainstKernel(utKernel, Span<const RuntimeComputeBinding>(dupRt, 2u), caps,
                                                         &diag)
                            .Code() == ErrorCode::DuplicateKey);

    // Kernel declaring Sampler binding rejected by ValidateRuntimeBindingsAgainstKernel.
    ComputeBindingReflection samplerBind[1]{};
    samplerBind[0] = {0u, 0u, ComputeResourceKind::Sampler, ComputeAccessMode::ReadOnly, ShaderStage::Compute, 4u, 0u,
                      0u, 0u, 0u};
    ComputeKernelReflection samplerKernel = kernel;
    samplerKernel.bindings = Span<const ComputeBindingReflection>(samplerBind, 1u);
    NOVA_CHECK(ctx, ValidateRuntimeBindingsAgainstKernel(samplerKernel, {}, caps, &diag).Code() ==
                            ErrorCode::UnsupportedPlatform);
}

void CaseRound6ProtocolOverflowDisjointWriteAndSelfCopy(TestContext& ctx) {
    TestAllocator alloc;
    const ComputeCapabilities caps = MakeValidComputeCaps(1u, true);
    const ComputePipelineHandle pipeW = MakeHandle<ComputePipelineTag>(1u, 10u, 1u);
    const ComputePipelineHandle pipeR = MakeHandle<ComputePipelineTag>(1u, 11u, 1u);
    const BindGroupHandle bg0 = MakeHandle<BindGroupTag>(1u, 10u, 1u);
    const BindGroupHandle bg1 = MakeHandle<BindGroupTag>(1u, 11u, 1u);
    const BindGroupHandle bg2 = MakeHandle<BindGroupTag>(1u, 12u, 1u);
    const BufferHandle buf = MakeHandle<BufferTag>(1u, 300u, 1u);
    const BufferHandle countBuf = MakeHandle<BufferTag>(1u, 301u, 1u);
    const BufferHandle visBuf = MakeHandle<BufferTag>(1u, 302u, 1u);
    const TextureViewHandle rtView = MakeHandle<TextureViewTag>(1u, 10u, 1u);

    // 1. 32-bit checked arithmetic and CheckTextureSubresourceBounds (from R8 compute_types hardening).
    u32 out32 = 0u;
    NOVA_CHECK(ctx, nova::rhi::compute::CheckedAddU32(UINT32_MAX - 1u, 1u, out32) && out32 == UINT32_MAX);
    NOVA_CHECK(ctx, !nova::rhi::compute::CheckedAddU32(UINT32_MAX, 1u, out32));
    NOVA_CHECK(ctx, nova::rhi::compute::CheckedMulU32(1024u, 1024u, out32) && out32 == 1048576u);
    NOVA_CHECK(ctx, !nova::rhi::compute::CheckedMulU32(0x10000u, 0x10000u, out32));
    NOVA_CHECK(ctx, nova::rhi::compute::CheckedAlignUpU32(257u, 256u, out32) && out32 == 512u);
    NOVA_CHECK(ctx, !nova::rhi::compute::CheckedAlignUpU32(UINT32_MAX - 1u, 256u, out32));
    NOVA_CHECK(ctx, !nova::rhi::compute::CheckedAlignUpU32(16u, 0u, out32));
    NOVA_CHECK(ctx, nova::rhi::compute::CeilDivU64(UINT64_MAX, 1u) == UINT64_MAX);
    NOVA_CHECK(ctx, nova::rhi::compute::CheckTextureSubresourceBounds(
                            4u, 2u, SubresourceRange{TextureAspect::Color, 1u, 3u, 0u, 2u}));
    NOVA_CHECK(ctx, !nova::rhi::compute::CheckTextureSubresourceBounds(
                            4u, 2u, SubresourceRange{TextureAspect::Color, 2u, 3u, 0u, 1u}));

    // Build 2 minimal kernels: kernel[0] writes 1 RW storage buffer, kernel[1] reads 1 RO storage buffer.
    ComputeBindingReflection bindW[1] = {{0u, 0u, ComputeResourceKind::ReadWriteStorageBuffer,
                                          ComputeAccessMode::ReadWrite, ShaderStage::Compute, 256u, 256u, 4u, 0u, 1u}};
    ComputeBindingReflection bindR[1] = {{0u, 0u, ComputeResourceKind::ReadOnlyStorageBuffer,
                                          ComputeAccessMode::ReadOnly, ShaderStage::Compute, 256u, 256u, 4u, 0u, 1u}};

    ComputeKernelReflection kernels[2]{};
    for (u32 i = 0; i < 2u; ++i) {
        kernels[i].kernelId = i == 0u ? StringView("r6.write") : StringView("r6.read");
        kernels[i].entryPoint = StringView("main");
        kernels[i].stage = ShaderStage::Compute;
        kernels[i].workgroupSizeX = 64u;
        kernels[i].workgroupSizeY = 1u;
        kernels[i].workgroupSizeZ = 1u;
        kernels[i].requiredCapabilities = ComputeCapabilityBits::Compute | ComputeCapabilityBits::StorageBuffer;
        kernels[i].payloadFormat = ComputePayloadFormat::Dxil;
        kernels[i].payloadByteSize = 128u;
        kernels[i].layoutDigest = MakeTestDigest(static_cast<u8>(60u + i));
        kernels[i].reflectionDigest = MakeTestDigest(static_cast<u8>(62u + i));
        kernels[i].payloadDigest = MakeTestDigest(static_cast<u8>(64u + i));
        kernels[i].outputLayoutDigest = MakeTestDigest(66u);
    }
    kernels[0].bindings = Span<const ComputeBindingReflection>(bindW, 1u);
    kernels[1].bindings = Span<const ComputeBindingReflection>(bindR, 1u);

    ComputeBufferResourceSpec specs[3] = {
        {buf, MakeStorageBufferDesc(1024u)},
        {countBuf, MakeStorageBufferDesc(256u)},
        {visBuf, MakeStorageBufferDesc(1024u)},
    };

    RuntimeComputeBinding sliceAW{0u, 0u, false,
                                  {buf, 0u, 256u, 4u, 64u, 256u, ComputeAccessMode::ReadWrite, ShaderStage::Compute, 1u},
                                  specs[0].desc, {}, {}, {}};
    RuntimeComputeBinding sliceBW{0u, 0u, false,
                                  {buf, 512u, 256u, 4u, 64u, 256u, ComputeAccessMode::ReadWrite, ShaderStage::Compute, 1u},
                                  specs[0].desc, {}, {}, {}};
    RuntimeComputeBinding sliceAR{0u, 0u, false,
                                  {buf, 0u, 256u, 4u, 64u, 256u, ComputeAccessMode::ReadOnly, ShaderStage::Compute, 1u},
                                  specs[0].desc, {}, {}, {}};

    // 2. Disjoint-write RAW hazard preservation (R6 RecordBufferWrite fix):
    //    Write slice A [0,256), write disjoint slice B [512,768), barrier ONLY slice B, then read slice A -> MUST FAIL!
    {
        ComputeCommandEncoder enc;
        NOVA_CHECK(ctx, enc.Initialize(alloc.Context(), 1u).IsOk());
        (void)enc.SetComputePipeline(pipeW, 0u);
        (void)enc.SetComputeBindGroup(0u, bg0, Span<const RuntimeComputeBinding>(&sliceAW, 1u));
        (void)enc.Dispatch(1u, 1u, 1u, 64u, 64u);
        (void)enc.SetComputeBindGroup(0u, bg1, Span<const RuntimeComputeBinding>(&sliceBW, 1u));
        (void)enc.Dispatch(1u, 1u, 1u, 64u, 64u);
        ComputeBarrier onlyB = MakeComputeBufferBarrier(buf, 512u, 256u, ComputeStageMask::ComputeShader,
                                                        ComputeAccessMask::StorageWrite, ComputeStageMask::ComputeShader,
                                                        ComputeAccessMask::StorageRead);
        (void)enc.RecordBarriers(Span<const ComputeBarrier>(&onlyB, 1u));
        (void)enc.SetComputePipeline(pipeR, 1u);
        (void)enc.SetComputeBindGroup(0u, bg2, Span<const RuntimeComputeBinding>(&sliceAR, 1u));
        (void)enc.Dispatch(1u, 1u, 1u, 64u, 64u);
        Result<ComputeCommandBuffer> cb = enc.Finish();
        NOVA_CHECK(ctx, cb.IsOk());
        const ComputePreflightResult pre = PreflightComputeCommandBuffer(
                alloc.Context(), cb.Value(), caps, Span<const ComputeKernelReflection>(kernels, 2u),
                Span<const ComputeBufferResourceSpec>(specs, 3u));
        NOVA_CHECK(ctx, !pre.ok && pre.code == ErrorCode::InvalidState && pre.resourceHandle == buf.value);
    }

    // Adding barrier for slice A as well -> MUST SUCCEED!
    {
        ComputeCommandEncoder enc;
        NOVA_CHECK(ctx, enc.Initialize(alloc.Context(), 1u).IsOk());
        (void)enc.SetComputePipeline(pipeW, 0u);
        (void)enc.SetComputeBindGroup(0u, bg0, Span<const RuntimeComputeBinding>(&sliceAW, 1u));
        (void)enc.Dispatch(1u, 1u, 1u, 64u, 64u);
        (void)enc.SetComputeBindGroup(0u, bg1, Span<const RuntimeComputeBinding>(&sliceBW, 1u));
        (void)enc.Dispatch(1u, 1u, 1u, 64u, 64u);
        ComputeBarrier bothAB[2] = {
            MakeComputeBufferBarrier(buf, 512u, 256u, ComputeStageMask::ComputeShader, ComputeAccessMask::StorageWrite,
                                     ComputeStageMask::ComputeShader, ComputeAccessMask::StorageRead),
            MakeComputeBufferBarrier(buf, 0u, 256u, ComputeStageMask::ComputeShader, ComputeAccessMask::StorageWrite,
                                     ComputeStageMask::ComputeShader, ComputeAccessMask::StorageRead),
        };
        (void)enc.RecordBarriers(Span<const ComputeBarrier>(bothAB, 2u));
        (void)enc.SetComputePipeline(pipeR, 1u);
        (void)enc.SetComputeBindGroup(0u, bg2, Span<const RuntimeComputeBinding>(&sliceAR, 1u));
        (void)enc.Dispatch(1u, 1u, 1u, 64u, 64u);
        Result<ComputeCommandBuffer> cb = enc.Finish();
        NOVA_CHECK(ctx, cb.IsOk());
        const ComputePreflightResult pre = PreflightComputeCommandBuffer(
                alloc.Context(), cb.Value(), caps, Span<const ComputeKernelReflection>(kernels, 2u),
                Span<const ComputeBufferResourceSpec>(specs, 3u));
        NOVA_CHECK(ctx, pre.ok && pre.dispatchCount == 3u);
    }

    // 3. Overlapping overwrite invalidates prior VertexShader sync -> draw without fresh barrier fails!
    {
        ComputeCommandEncoder enc;
        NOVA_CHECK(ctx, enc.Initialize(alloc.Context(), 1u).IsOk());
        (void)enc.SetComputePipeline(pipeW, 0u);
        (void)enc.SetComputeBindGroup(0u, bg0, Span<const RuntimeComputeBinding>(&sliceAW, 1u));
        (void)enc.Dispatch(1u, 1u, 1u, 64u, 64u);
        ComputeBarrier syncs[2] = {
            MakeComputeBufferBarrier(buf, 0u, 256u, ComputeStageMask::ComputeShader, ComputeAccessMask::StorageWrite,
                                     ComputeStageMask::VertexShader, ComputeAccessMask::StorageRead),
            MakeComputeBufferBarrier(buf, 0u, 256u, ComputeStageMask::ComputeShader, ComputeAccessMask::StorageWrite,
                                     ComputeStageMask::ComputeShader, ComputeAccessMask::StorageWrite),
        };
        (void)enc.RecordBarriers(Span<const ComputeBarrier>(syncs, 2u));
        // Second write overwrites [0,256), invalidating the prior VertexShader sync!
        (void)enc.Dispatch(1u, 1u, 1u, 64u, 64u);
        (void)enc.BeginRenderPass(1u, rtView);
        DirectInstancedDrawDesc dd{6u, 64u, 0u, 0, 0u, countBuf, 0u, buf, 0u, 256u, visBuf, 0u, 256u,
                                   kernels[0].outputLayoutDigest};
        (void)enc.DrawIndexedDirect(dd, 3u);
        (void)enc.EndRenderPass(1u);
        Result<ComputeCommandBuffer> cb = enc.Finish();
        NOVA_CHECK(ctx, cb.IsOk());
        const ComputePreflightResult pre = PreflightComputeCommandBuffer(
                alloc.Context(), cb.Value(), caps, Span<const ComputeKernelReflection>(kernels, 2u),
                Span<const ComputeBufferResourceSpec>(specs, 3u));
        NOVA_CHECK(ctx, !pre.ok && pre.code == ErrorCode::InvalidState && pre.resourceHandle == buf.value);
    }

    // 4. Dispatch invocation overflow (32-bit globalIdX overflow & 64-bit totalInvocations overflow) + executor guard.
    {
        ComputeCapabilities hugeCaps = caps;
        hugeCaps.maxDispatchGroupsX = UINT32_MAX;
        hugeCaps.maxDispatchGroupsY = UINT32_MAX;
        hugeCaps.maxDispatchGroupsZ = UINT32_MAX;

        ComputeCommandEncoder enc32;
        NOVA_CHECK(ctx, enc32.Initialize(alloc.Context(), 1u).IsOk());
        (void)enc32.SetComputePipeline(pipeW, 0u);
        (void)enc32.SetComputeBindGroup(0u, bg0, Span<const RuntimeComputeBinding>(&sliceAW, 1u));
        (void)enc32.Dispatch(0x10000000u, 1u, 1u, 64u, 64u, 1u, 1u); // 0x10000000 * 64 > UINT32_MAX
        Result<ComputeCommandBuffer> cb32 = enc32.Finish();
        NOVA_CHECK(ctx, cb32.IsOk());
        const ComputePreflightResult pre32 = PreflightComputeCommandBuffer(
                alloc.Context(), cb32.Value(), hugeCaps, Span<const ComputeKernelReflection>(kernels, 2u),
                Span<const ComputeBufferResourceSpec>(specs, 3u));
        NOVA_CHECK(ctx, !pre32.ok && pre32.code == ErrorCode::SizeOverflow);
        // Reference executor also rejects invocation overflow fail-closed!
        const ComputeReferenceExecutionReport execOv =
                ExecuteComputeReference(alloc.Context(), cb32.Value(), {}, {});
        NOVA_CHECK(ctx, !execOv.ok && execOv.code == ErrorCode::SizeOverflow);

        // 64-bit total invocation product overflow with workgroup 1x1x1.
        ComputeKernelReflection k1x1 = kernels[0];
        k1x1.workgroupSizeX = 1u;
        ComputeCommandEncoder enc64;
        NOVA_CHECK(ctx, enc64.Initialize(alloc.Context(), 1u).IsOk());
        (void)enc64.SetComputePipeline(pipeW, 0u);
        (void)enc64.SetComputeBindGroup(0u, bg0, Span<const RuntimeComputeBinding>(&sliceAW, 1u));
        (void)enc64.Dispatch(0x80000000u, 0x80000000u, 4u, 1u, 1u, 1u, 1u); // 2^31 * 2^31 * 4 = 2^64 overflow!
        Result<ComputeCommandBuffer> cb64 = enc64.Finish();
        NOVA_CHECK(ctx, cb64.IsOk());
        const ComputePreflightResult pre64 = PreflightComputeCommandBuffer(
                alloc.Context(), cb64.Value(), hugeCaps, Span<const ComputeKernelReflection>(&k1x1, 1u),
                Span<const ComputeBufferResourceSpec>(specs, 3u));
        NOVA_CHECK(ctx, !pre64.ok && pre64.code == ErrorCode::SizeOverflow);
    }

    // 5. Non-compute device fail-closed in PreflightComputeCommandBuffer.
    {
        ComputeCommandEncoder enc;
        NOVA_CHECK(ctx, enc.Initialize(alloc.Context(), 1u).IsOk());
        Result<ComputeCommandBuffer> emptyCb = enc.Finish();
        NOVA_CHECK(ctx, emptyCb.IsOk());
        const ComputeCapabilities webCaps = BuildComputeCapabilities(
                GraphicsProfile::WebWebGL2, MakeComputeDeviceCaps(BackendType::WebGL2), 1u, false);
        const ComputePreflightResult preWeb = PreflightComputeCommandBuffer(
                alloc.Context(), emptyCb.Value(), webCaps, Span<const ComputeKernelReflection>(kernels, 2u),
                Span<const ComputeBufferResourceSpec>(specs, 3u));
        NOVA_CHECK(ctx, !preWeb.ok && preWeb.code == ErrorCode::UnsupportedPlatform);
    }

    // 6. CopyBufferToBuffer: overlapping self-copy rejected in preflight + executor; non-overlapping self-copy OK;
    //    host staging without MapRead rejected; stale epoch rejected.
    {
        ComputeCommandEncoder encOverlap;
        NOVA_CHECK(ctx, encOverlap.Initialize(alloc.Context(), 1u).IsOk());
        (void)encOverlap.CopyBufferToBuffer(buf, 0u, buf, 64u, 128u, false);
        Result<ComputeCommandBuffer> cbOverlap = encOverlap.Finish();
        NOVA_CHECK(ctx, cbOverlap.IsOk());
        const ComputePreflightResult preOv = PreflightComputeCommandBuffer(
                alloc.Context(), cbOverlap.Value(), caps, Span<const ComputeKernelReflection>(kernels, 2u),
                Span<const ComputeBufferResourceSpec>(specs, 3u));
        NOVA_CHECK(ctx, !preOv.ok && preOv.code == ErrorCode::InvalidArgument);
        u8 hostMem[1024]{};
        ComputeHostBufferBinding hb[1] = {{buf, hostMem, sizeof(hostMem)}};
        const ComputeReferenceExecutionReport execSelfOv = ExecuteComputeReference(
                alloc.Context(), cbOverlap.Value(), {}, Span<const ComputeHostBufferBinding>(hb, 1u));
        NOVA_CHECK(ctx, !execSelfOv.ok && execSelfOv.code == ErrorCode::InvalidArgument);

        // Non-overlapping self-copy [0,64) -> [64,128) succeeds in preflight and copies exact bytes.
        ComputeCommandEncoder encDisjoint;
        NOVA_CHECK(ctx, encDisjoint.Initialize(alloc.Context(), 1u).IsOk());
        (void)encDisjoint.CopyBufferToBuffer(buf, 0u, buf, 64u, 64u, false);
        Result<ComputeCommandBuffer> cbDisjoint = encDisjoint.Finish();
        NOVA_CHECK(ctx, cbDisjoint.IsOk());
        const ComputePreflightResult preDis = PreflightComputeCommandBuffer(
                alloc.Context(), cbDisjoint.Value(), caps, Span<const ComputeKernelReflection>(kernels, 2u),
                Span<const ComputeBufferResourceSpec>(specs, 3u));
        NOVA_CHECK(ctx, preDis.ok);
        for (u32 i = 0; i < 64u; ++i) {
            hostMem[i] = static_cast<u8>(0x30u + i);
        }
        const ComputeReferenceExecutionReport execDis = ExecuteComputeReference(
                alloc.Context(), cbDisjoint.Value(), {}, Span<const ComputeHostBufferBinding>(hb, 1u));
        NOVA_CHECK(ctx, execDis.ok && memcmp(hostMem, hostMem + 64u, 64u) == 0);

        // Host staging copy to buffer lacking MapRead -> InvalidState.
        ComputeCommandEncoder encNoMap;
        NOVA_CHECK(ctx, encNoMap.Initialize(alloc.Context(), 1u).IsOk());
        (void)encNoMap.CopyBufferToBuffer(buf, 0u, countBuf, 0u, 64u, /*destinationIsHostStaging=*/true);
        Result<ComputeCommandBuffer> cbNoMap = encNoMap.Finish();
        NOVA_CHECK(ctx, cbNoMap.IsOk());
        const ComputePreflightResult preNoMap = PreflightComputeCommandBuffer(
                alloc.Context(), cbNoMap.Value(), caps, Span<const ComputeKernelReflection>(kernels, 2u),
                Span<const ComputeBufferResourceSpec>(specs, 3u));
        NOVA_CHECK(ctx, !preNoMap.ok && preNoMap.code == ErrorCode::InvalidState);

        // Stale epoch in CopyBufferToBuffer -> CrossContext.
        ComputeCommandEncoder encStaleCopy;
        NOVA_CHECK(ctx, encStaleCopy.Initialize(alloc.Context(), 1u).IsOk());
        (void)encStaleCopy.CopyBufferToBuffer(MakeHandle<BufferTag>(9u, 300u, 1u), 0u, countBuf, 0u, 64u, false);
        Result<ComputeCommandBuffer> cbStaleCopy = encStaleCopy.Finish();
        NOVA_CHECK(ctx, cbStaleCopy.IsOk());
        const ComputePreflightResult preStaleCopy = PreflightComputeCommandBuffer(
                alloc.Context(), cbStaleCopy.Value(), caps, Span<const ComputeKernelReflection>(kernels, 2u),
                Span<const ComputeBufferResourceSpec>(specs, 3u));
        NOVA_CHECK(ctx, !preStaleCopy.ok && preStaleCopy.code == ErrorCode::CrossContext);
    }

    // 7. Synthetic reserved-field, passId mismatch, unconsumed tail bindings/barriers, misaligned draw offset.
    {
        auto makeSingleRecord = [&](ComputeCommandOp op, const void* payload, size_t payloadSize,
                                    Span<const ComputeBarrier> extraBarriers = {},
                                    Span<const RuntimeComputeBinding> extraBindings = {}) {
            const size_t stride = ComputeRecordStride(payloadSize);
            Array<u8> raw(alloc.Context());
            (void)raw.Reserve(stride);
            for (size_t i = 0; i < stride; ++i) {
                (void)raw.TryPushBack(0u);
            }
            ComputeCommandHeader h{static_cast<u16>(op), 0u, static_cast<u32>(payloadSize)};
            memcpy(raw.Data(), &h, sizeof(h));
            memcpy(raw.Data() + sizeof(h), payload, payloadSize);
            return ComputeCommandBuffer::CreateSynthetic(alloc.Context(), raw.AsSpan(), extraBarriers, extraBindings,
                                                         1u, 1u);
        };

        CmdSetComputePipelinePayload badPipe{pipeW, 0u, /*reserved=*/1u};
        Result<ComputeCommandBuffer> synPipe = makeSingleRecord(ComputeCommandOp::SetComputePipeline, &badPipe,
                                                                sizeof(badPipe));
        NOVA_CHECK(ctx, synPipe.IsOk());
        NOVA_CHECK(ctx, PreflightComputeCommandBuffer(alloc.Context(), synPipe.Value(), caps,
                                                      Span<const ComputeKernelReflection>(kernels, 2u),
                                                      Span<const ComputeBufferResourceSpec>(specs, 3u))
                                .code == ErrorCode::InvalidArgument);

        CmdCopyBufferToBufferPayload badCopy{buf, countBuf, 0u, 0u, 64u, false, {0, 0, 0, 0, 0, 0, 1u}};
        Result<ComputeCommandBuffer> synCopy = makeSingleRecord(ComputeCommandOp::CopyBufferToBuffer, &badCopy,
                                                                sizeof(badCopy));
        NOVA_CHECK(ctx, synCopy.IsOk());
        NOVA_CHECK(ctx, PreflightComputeCommandBuffer(alloc.Context(), synCopy.Value(), caps,
                                                      Span<const ComputeKernelReflection>(kernels, 2u),
                                                      Span<const ComputeBufferResourceSpec>(specs, 3u))
                                .code == ErrorCode::InvalidArgument);

        // Unconsumed tail binding in synthetic buffer -> InvalidState.
        CmdSetComputePipelinePayload okPipe{pipeW, 0u, 0u};
        Result<ComputeCommandBuffer> synTailBind = makeSingleRecord(
                ComputeCommandOp::SetComputePipeline, &okPipe, sizeof(okPipe), {},
                Span<const RuntimeComputeBinding>(&sliceAW, 1u));
        NOVA_CHECK(ctx, synTailBind.IsOk());
        NOVA_CHECK(ctx, PreflightComputeCommandBuffer(alloc.Context(), synTailBind.Value(), caps,
                                                      Span<const ComputeKernelReflection>(kernels, 2u),
                                                      Span<const ComputeBufferResourceSpec>(specs, 3u))
                                .code == ErrorCode::InvalidState);

        // EndRenderPass passId mismatch -> InvalidState.
        ComputeCommandEncoder encPass;
        NOVA_CHECK(ctx, encPass.Initialize(alloc.Context(), 1u).IsOk());
        (void)encPass.BeginRenderPass(7u, rtView);
        (void)encPass.EndRenderPass(8u);
        Result<ComputeCommandBuffer> cbPass = encPass.Finish();
        NOVA_CHECK(ctx, cbPass.IsOk());
        NOVA_CHECK(ctx, PreflightComputeCommandBuffer(alloc.Context(), cbPass.Value(), caps,
                                                      Span<const ComputeKernelReflection>(kernels, 2u),
                                                      Span<const ComputeBufferResourceSpec>(specs, 3u))
                                .code == ErrorCode::InvalidState);

        // Direct draw misaligned stateOffset (128u when minStorageBufferOffsetAlignment == 256u) -> InvalidAlignment.
        ComputeCommandEncoder encDrawAlign;
        NOVA_CHECK(ctx, encDrawAlign.Initialize(alloc.Context(), 1u).IsOk());
        (void)encDrawAlign.BeginRenderPass(1u, rtView);
        DirectInstancedDrawDesc dd{6u, 64u, 0u, 0, 0u, countBuf, 0u, buf, 128u, 256u, visBuf, 0u, 256u,
                                   kernels[0].outputLayoutDigest};
        (void)encDrawAlign.DrawIndexedDirect(dd, 3u);
        (void)encDrawAlign.EndRenderPass(1u);
        Result<ComputeCommandBuffer> cbDrawAlign = encDrawAlign.Finish();
        NOVA_CHECK(ctx, cbDrawAlign.IsOk());
        NOVA_CHECK(ctx, PreflightComputeCommandBuffer(alloc.Context(), cbDrawAlign.Value(), caps,
                                                      Span<const ComputeKernelReflection>(kernels, 2u),
                                                      Span<const ComputeBufferResourceSpec>(specs, 3u))
                                .code == ErrorCode::InvalidAlignment);

        // ComputeBarrier invalidations: stale epoch, IndirectRead without DrawIndirect, HostRead without Host.
        ComputeBarrier staleBar = MakeComputeBufferBarrier(MakeHandle<BufferTag>(5u, 300u, 1u), 0u, 64u,
                                                           ComputeStageMask::ComputeShader,
                                                           ComputeAccessMask::StorageWrite,
                                                           ComputeStageMask::VertexShader,
                                                           ComputeAccessMask::StorageRead);
        ComputeCommandEncoder encBar;
        NOVA_CHECK(ctx, encBar.Initialize(alloc.Context(), 1u).IsOk());
        (void)encBar.RecordBarriers(Span<const ComputeBarrier>(&staleBar, 1u));
        Result<ComputeCommandBuffer> cbBar = encBar.Finish();
        NOVA_CHECK(ctx, cbBar.IsOk());
        NOVA_CHECK(ctx, PreflightComputeCommandBuffer(alloc.Context(), cbBar.Value(), caps,
                                                      Span<const ComputeKernelReflection>(kernels, 2u),
                                                      Span<const ComputeBufferResourceSpec>(specs, 3u))
                                .code == ErrorCode::CrossContext);

        ComputeBarrier badIndBar = MakeComputeBufferBarrier(buf, 0u, 64u, ComputeStageMask::ComputeShader,
                                                            ComputeAccessMask::StorageWrite,
                                                            ComputeStageMask::VertexShader,
                                                            ComputeAccessMask::IndirectRead);
        NOVA_CHECK(ctx, ValidateComputeBarrier(badIndBar).Code() == ErrorCode::InvalidArgument);
        ComputeBarrier badHostBar = MakeComputeBufferBarrier(buf, 0u, 64u, ComputeStageMask::Transfer,
                                                             ComputeAccessMask::TransferWrite,
                                                             ComputeStageMask::ComputeShader,
                                                             ComputeAccessMask::HostRead);
        NOVA_CHECK(ctx, ValidateComputeBarrier(badHostBar).Code() == ErrorCode::InvalidArgument);
    }

    NOVA_CHECK(ctx, alloc.ActiveBlocks() == 0u && alloc.ActiveBytes() == 0u);
}

void CaseRound6DispatchSessionNonComputeStaleEpochAndSummaryBounds(TestContext& ctx) {
    TestAllocator alloc;
    const ComputeCapabilities caps = MakeValidComputeCaps(1u, true);
    const ComputeCapabilities webCaps =
            BuildComputeCapabilities(GraphicsProfile::WebWebGL2, MakeComputeDeviceCaps(BackendType::WebGL2), 1u, false);
    ComputeCapabilities noQueueCaps = caps;
    noQueueCaps.supportsComputeQueue = false;
    ComputeCapabilities mismatchCaps = caps;
    mismatchCaps.backend = BackendType::Vulkan;

    // 1. Initialize rejects non-compute / mismatched capabilities.
    {
        ComputeDispatchSession badSess;
        NOVA_CHECK(ctx, badSess.Initialize(alloc.Context(), webCaps, 1u, 1u).Code() == ErrorCode::UnsupportedPlatform);
        NOVA_CHECK(ctx, badSess.Initialize(alloc.Context(), noQueueCaps, 1u, 1u).Code() ==
                                ErrorCode::UnsupportedPlatform);
        NOVA_CHECK(ctx, badSess.Initialize(alloc.Context(), mismatchCaps, 1u, 1u).Code() ==
                                ErrorCode::UnsupportedPlatform);
        NOVA_CHECK(ctx, !badSess.IsInitialized());
    }

    P18PipelineFixture fix{};
    fix.Init(true);
    const BufferHandle baseState = MakeHandle<BufferTag>(1u, 400u, 1u);
    const BufferHandle candState = MakeHandle<BufferTag>(1u, 401u, 1u);
    const BufferHandle otherCand = MakeHandle<BufferTag>(1u, 402u, 1u);
    const BufferHandle countBuf = MakeHandle<BufferTag>(1u, 403u, 1u);
    const BufferHandle indBuf = MakeHandle<BufferTag>(1u, 404u, 1u);
    const BufferHandle devSumBuf = MakeHandle<BufferTag>(1u, 405u, 1u);
    const BufferHandle hostSumBuf = MakeHandle<BufferTag>(1u, 406u, 1u);
    const ComputePipelineHandle pipe1 = MakeHandle<ComputePipelineTag>(1u, 2u, 1u);
    const BindGroupHandle bg1 = MakeHandle<BindGroupTag>(1u, 2u, 1u);

    ComputeBufferResourceSpec specs[4]{};
    specs[0] = {countBuf, MakeStorageBufferDesc(256u)};
    specs[1] = {indBuf, MakeStorageBufferDesc(256u, BufferUsage::Indirect)};
    specs[2] = {devSumBuf, MakeStorageBufferDesc(256u)};
    specs[3] = {hostSumBuf, MakeStorageBufferDesc(256u, BufferUsage::MapRead)};

    RuntimeComputeBinding b1[3]{};
    b1[0] = {0u, 0u, false, {countBuf, 0u, 4u, 4u, 1u, 256u, ComputeAccessMode::ReadWrite, ShaderStage::Compute, 1u},
             specs[0].desc, {}, {}, {}};
    b1[1] = {0u, 1u, false,
             {indBuf, 0u, kDrawIndexedIndirectArgsSize, 20u, 1u, 256u, ComputeAccessMode::ReadWrite,
              ShaderStage::Compute, 1u},
             specs[1].desc, {}, {}, {}};
    b1[2] = {0u, 2u, false,
             {devSumBuf, 0u, sizeof(ComputeCompletionPayload), 64u, 1u, 256u, ComputeAccessMode::ReadWrite,
              ShaderStage::Compute, 1u},
             specs[2].desc, {}, {}, {}};

    {
    ComputeCommandEncoder enc;
    NOVA_CHECK(ctx, enc.Initialize(alloc.Context(), 1u).IsOk());
    (void)enc.SetComputePipeline(pipe1, 1u);
    (void)enc.SetComputeBindGroup(0u, bg1, Span<const RuntimeComputeBinding>(b1, 3u));
    (void)enc.Dispatch(1u, 1u, 1u, 1u, 1u);
    ComputeBarrier c2t = MakeComputeBufferBarrier(devSumBuf, 0u, sizeof(ComputeCompletionPayload),
                                                  ComputeStageMask::ComputeShader, ComputeAccessMask::StorageWrite,
                                                  ComputeStageMask::Transfer, ComputeAccessMask::TransferRead);
    (void)enc.RecordBarriers(Span<const ComputeBarrier>(&c2t, 1u));
    (void)enc.CopyBufferToBuffer(devSumBuf, 0u, hostSumBuf, 0u, sizeof(ComputeCompletionPayload), true);
    ComputeBarrier t2h = MakeComputeBufferBarrier(hostSumBuf, 0u, sizeof(ComputeCompletionPayload),
                                                  ComputeStageMask::Transfer, ComputeAccessMask::TransferWrite,
                                                  ComputeStageMask::Host, ComputeAccessMask::HostRead);
    (void)enc.RecordBarriers(Span<const ComputeBarrier>(&t2h, 1u));
    Result<ComputeCommandBuffer> cb = enc.Finish();
    NOVA_CHECK(ctx, cb.IsOk());

    ComputeDispatchSession session;
    NOVA_CHECK(ctx, session.Initialize(alloc.Context(), caps, 500u, 7u).IsOk());
    // Stale baseline epoch rejected.
    NOVA_CHECK(ctx, session.SetCommittedBaseline(MakeHandle<BufferTag>(9u, 400u, 1u), 1u, 10u).Code() ==
                            ErrorCode::CrossContext);
    NOVA_CHECK(ctx, session.SetCommittedBaseline(baseState, 1u, 10u).IsOk());

    auto makeBaseReq = [&](ComputeSubmissionSegment* segArr, u32 segCount) {
        ComputeTurnRequest req{};
        req.substepStart = 10u;
        req.substepEnd = 12u;
        req.nextInputCursor = 20u;
        req.candidateStateBuffer = candState;
        req.segments = Span<const ComputeSubmissionSegment>(segArr, segCount);
        req.kernels = Span<const ComputeKernelReflection>(fix.kernels, 2u);
        req.buffers = Span<const ComputeBufferResourceSpec>(specs, 4u);
        return req;
    };

    // 2. Candidate page & substep bounds validation.
    {
        ComputeSubmissionSegment seg{};
        seg.commandBuffer = &cb.Value();
        seg.writesCandidatePage = true;
        seg.candidateStateBuffer = candState;

        // substepEnd < substepStart -> InvalidArgument.
        ComputeTurnRequest badStep = makeBaseReq(&seg, 1u);
        badStep.substepStart = 15u;
        badStep.substepEnd = 14u;
        NOVA_CHECK(ctx, session.PreflightSegmentedFrame(badStep).code == ErrorCode::InvalidArgument);

        // Request candidateStateBuffer stale epoch -> CrossContext.
        ComputeTurnRequest staleCand = makeBaseReq(&seg, 1u);
        staleCand.candidateStateBuffer = MakeHandle<BufferTag>(8u, 401u, 1u);
        NOVA_CHECK(ctx, session.PreflightSegmentedFrame(staleCand).code == ErrorCode::CrossContext);

        // In-place overwrite of active committed baseline -> InvalidState.
        ComputeTurnRequest inPlace = makeBaseReq(&seg, 1u);
        inPlace.candidateStateBuffer = baseState;
        NOVA_CHECK(ctx, session.PreflightSegmentedFrame(inPlace).code == ErrorCode::InvalidState);

        // Segment candidateStateBuffer invalid / stale / baseline / mismatched.
        ComputeSubmissionSegment badSeg = seg;
        badSeg.candidateStateBuffer = BufferHandle{};
        NOVA_CHECK(ctx, session.PreflightSegmentedFrame(makeBaseReq(&badSeg, 1u)).code == ErrorCode::InvalidHandle);

        badSeg = seg;
        badSeg.candidateStateBuffer = MakeHandle<BufferTag>(8u, 401u, 1u);
        NOVA_CHECK(ctx, session.PreflightSegmentedFrame(makeBaseReq(&badSeg, 1u)).code == ErrorCode::CrossContext);

        badSeg = seg;
        badSeg.candidateStateBuffer = baseState;
        NOVA_CHECK(ctx, session.PreflightSegmentedFrame(makeBaseReq(&badSeg, 1u)).code == ErrorCode::InvalidState);

        badSeg = seg;
        badSeg.candidateStateBuffer = otherCand;
        NOVA_CHECK(ctx, session.PreflightSegmentedFrame(makeBaseReq(&badSeg, 1u)).code == ErrorCode::InvalidArgument);
    }

    // 3. Completion summary segment bounds, alignment, usage, registration, and duplicate summary checks.
    {
        ComputeSubmissionSegment sumSeg{};
        sumSeg.commandBuffer = &cb.Value();
        sumSeg.hasCompletionSummary = true;
        sumSeg.deviceSummaryBuffer = devSumBuf;
        sumSeg.deviceSummaryOffset = 0u;
        sumSeg.hostStagingBuffer = hostSumBuf;
        sumSeg.hostStagingOffset = 0u;
        NOVA_CHECK(ctx, session.PreflightSegmentedFrame(makeBaseReq(&sumSeg, 1u)).ok);

        // Duplicate summary segments in one turn -> InvalidArgument at segment 1.
        ComputeSubmissionSegment dupSum[2] = {sumSeg, sumSeg};
        const ComputeSegmentedPreflightResult preDup = session.PreflightSegmentedFrame(makeBaseReq(dupSum, 2u));
        NOVA_CHECK(ctx, !preDup.ok && preDup.code == ErrorCode::InvalidArgument && preDup.failedSegmentIndex == 1u);

        // Stale epoch on summary buffer -> CrossContext.
        ComputeSubmissionSegment badSum = sumSeg;
        badSum.hostStagingBuffer = MakeHandle<BufferTag>(4u, 406u, 1u);
        NOVA_CHECK(ctx, session.PreflightSegmentedFrame(makeBaseReq(&badSum, 1u)).code == ErrorCode::CrossContext);

        // Misaligned deviceSummaryOffset / hostStagingOffset -> InvalidAlignment.
        badSum = sumSeg;
        badSum.deviceSummaryOffset = 2u;
        NOVA_CHECK(ctx, session.PreflightSegmentedFrame(makeBaseReq(&badSum, 1u)).code == ErrorCode::InvalidAlignment);
        badSum = sumSeg;
        badSum.hostStagingOffset = 6u;
        NOVA_CHECK(ctx, session.PreflightSegmentedFrame(makeBaseReq(&badSum, 1u)).code == ErrorCode::InvalidAlignment);

        // Unregistered summary buffer -> NotFound.
        badSum = sumSeg;
        badSum.hostStagingBuffer = MakeHandle<BufferTag>(1u, 999u, 1u);
        NOVA_CHECK(ctx, session.PreflightSegmentedFrame(makeBaseReq(&badSum, 1u)).code == ErrorCode::NotFound);

        // Missing MapRead on hostStagingBuffer -> InvalidState.
        ComputeBufferResourceSpec noMapSpecs[4] = {specs[0], specs[1], specs[2], specs[3]};
        noMapSpecs[3].desc.usage = BufferUsage::Storage | BufferUsage::CopyDst;
        ComputeTurnRequest noMapReq = makeBaseReq(&sumSeg, 1u);
        noMapReq.buffers = Span<const ComputeBufferResourceSpec>(noMapSpecs, 4u);
        NOVA_CHECK(ctx, session.PreflightSegmentedFrame(noMapReq).code == ErrorCode::InvalidState);

        // Summary offset + 64 exceeds buffer size (200 + 64 = 264 > 256) and u64 overflow wrap-around -> OutOfCapacity.
        badSum = sumSeg;
        badSum.hostStagingOffset = 200u;
        NOVA_CHECK(ctx, session.PreflightSegmentedFrame(makeBaseReq(&badSum, 1u)).code == ErrorCode::OutOfCapacity);

        badSum = sumSeg;
        badSum.deviceSummaryOffset = UINT64_MAX - 15u; // 4-byte aligned, wraps on +64!
        NOVA_CHECK(ctx, session.PreflightSegmentedFrame(makeBaseReq(&badSum, 1u)).code == ErrorCode::OutOfCapacity);
    }

    // 4. Stale-epoch submission token rejected without publishing candidate page or advancing cursor.
    {
        ComputeSubmissionSegment sumSeg{};
        sumSeg.commandBuffer = &cb.Value();
        sumSeg.writesCandidatePage = true;
        sumSeg.candidateStateBuffer = candState;
        sumSeg.hasCompletionSummary = true;
        sumSeg.deviceSummaryBuffer = devSumBuf;
        sumSeg.hostStagingBuffer = hostSumBuf;

        auto staleTokenSubmit = [](u32, const ComputeSubmissionSegment&, void*) noexcept -> Result<SubmissionToken> {
            return Result<SubmissionToken>::Success(SubmissionToken{50u, /*staleEpoch=*/99u});
        };
        const ComputeSegmentedSubmitResult badTokRes =
                session.SubmitSegmentedFrame(makeBaseReq(&sumSeg, 1u), staleTokenSubmit, nullptr);
        NOVA_CHECK(ctx, !badTokRes.ok && !badTokRes.published && badTokRes.error.code == ErrorCode::CrossContext);
        NOVA_CHECK(ctx, session.CommittedStateBuffer() == baseState && session.CommittedInputCursor() == 10u);
        NOVA_CHECK(ctx, session.PendingSummaryCount() == 0u);

        // Valid submit publishes candidate page and queues 1 pending summary.
        auto okTokenSubmit = [](u32, const ComputeSubmissionSegment&, void*) noexcept -> Result<SubmissionToken> {
            return Result<SubmissionToken>::Success(SubmissionToken{55u, 1u});
        };
        const ComputeSegmentedSubmitResult okRes =
                session.SubmitSegmentedFrame(makeBaseReq(&sumSeg, 1u), okTokenSubmit, nullptr);
        NOVA_CHECK(ctx, okRes.ok && okRes.published && session.PendingSummaryCount() == 1u);

        // 5. OnFenceCompleted payload bounds & malformed-field atomic rejections.
        u8 shortBuf[32]{};
        NOVA_CHECK(ctx, session.OnFenceCompleted(55u, 1u, Span<const u8>(shortBuf, sizeof(shortBuf))).Code() ==
                                ErrorCode::OutOfCapacity);
        NOVA_CHECK(ctx, session.PendingSummaryCount() == 1u && session.CompletedFenceValue() == 0u);

        ComputeCompletionPayload badPayload{};
        badPayload.magic = kComputeCompletionMagic;
        badPayload.substepStart = 10u;
        badPayload.substepEnd = 12u;
        u8 staging[sizeof(ComputeCompletionPayload)]{};

        // drainLatched > 1 rejected.
        badPayload.drainLatched = 2u;
        memcpy(staging, &badPayload, sizeof(badPayload));
        NOVA_CHECK(ctx, session.OnFenceCompleted(55u, 1u, Span<const u8>(staging, sizeof(staging))).Code() ==
                                ErrorCode::IncompatibleContent);
        NOVA_CHECK(ctx, session.PendingSummaryCount() == 1u && !session.DrainNotificationDelivered());

        // substepEnd < substepStart rejected.
        badPayload.drainLatched = 1u;
        badPayload.substepStart = 12u;
        badPayload.substepEnd = 11u;
        memcpy(staging, &badPayload, sizeof(badPayload));
        NOVA_CHECK(ctx, session.OnFenceCompleted(55u, 1u, Span<const u8>(staging, sizeof(staging))).Code() ==
                                ErrorCode::IncompatibleContent);

        // Non-zero reserved word rejected.
        badPayload.substepStart = 10u;
        badPayload.substepEnd = 12u;
        badPayload.reserved[2] = 0x1u;
        memcpy(staging, &badPayload, sizeof(badPayload));
        NOVA_CHECK(ctx, session.OnFenceCompleted(55u, 1u, Span<const u8>(staging, sizeof(staging))).Code() ==
                                ErrorCode::IncompatibleContent);

        // callbackEpoch == 0 rejected.
        badPayload.reserved[2] = 0u;
        memcpy(staging, &badPayload, sizeof(badPayload));
        NOVA_CHECK(ctx, session.OnFenceCompleted(55u, 0u, Span<const u8>(staging, sizeof(staging))).Code() ==
                                ErrorCode::CrossContext);

        // Valid payload succeeds cleanly after all rejections!
        const Result<u32> okComp = session.OnFenceCompleted(55u, 1u, Span<const u8>(staging, sizeof(staging)));
        NOVA_CHECK(ctx, okComp.IsOk() && okComp.Value() == 1u && session.PendingSummaryCount() == 0u);
        NOVA_CHECK(ctx, session.CompletedFenceValue() == 55u && session.DrainNotificationDelivered());
    }

    // 6. HandleDeviceLost switching to non-compute backend fails subsequent baseline & preflight closed.
    {
        session.HandleDeviceLost(2u, webCaps);
        NOVA_CHECK(ctx, session.DeviceEpoch() == 2u && !session.HasCommittedBaseline());
        NOVA_CHECK(ctx, session.SetCommittedBaseline(MakeHandle<BufferTag>(2u, 400u, 1u), 1u, 1u).Code() ==
                                ErrorCode::UnsupportedPlatform);
        ComputeSubmissionSegment seg{};
        seg.commandBuffer = &cb.Value();
        NOVA_CHECK(ctx, session.PreflightSegmentedFrame(makeBaseReq(&seg, 1u)).code == ErrorCode::UnsupportedPlatform);
    }
    }

    NOVA_CHECK(ctx, alloc.ActiveBlocks() == 0u && alloc.ActiveBytes() == 0u);
}

} // namespace

int main() {
    TestContext ctx{};
    RunCase(ctx, "P18.CheckedArithmeticAndSoAPageLayout", CaseCheckedArithmeticAndSoAPageLayout);
    RunCase(ctx, "P18.CapabilitiesAndSingleIndirectProbe", CaseCapabilitiesAndSingleIndirectProbe);
    RunCase(ctx, "P18.WorkgroupAndStorageReflectionValidation", CaseWorkgroupAndStorageReflectionValidation);
    RunCase(ctx, "P18.OutOfPassDispatchCommandProtocol", CaseOutOfPassDispatchCommandProtocol);
    RunCase(ctx, "P18.Dispatch65Workgroup64SentinelsAndDirectVsIndirectParity",
            CaseDispatch65Workgroup64SentinelsAndDirectVsIndirectParity);
    RunCase(ctx, "P18.FailureVectorBrokenBinding", CaseFailureVectorBrokenBinding);
    RunCase(ctx, "P18.FailureVectorMissingBarrier", CaseFailureVectorMissingBarrier);
    RunCase(ctx, "P18.FailureVectorOutOfRangeIndirectArgs", CaseFailureVectorOutOfRangeIndirectArgs);
    RunCase(ctx, "P18.FailureVectorLastSegmentSubmitAndAsyncSummary",
            CaseFailureVectorLastSegmentSubmitAndAsyncSummary);
    RunCase(ctx, "P18.VerifierAuditRegressions", CaseVerifierAuditRegressions);
    RunCase(ctx, "P18.Round6ReflectionOverflowAndNonComputeFailClosed",
            CaseRound6ReflectionOverflowAndNonComputeFailClosed);
    RunCase(ctx, "P18.Round6ProtocolOverflowDisjointWriteAndSelfCopy",
            CaseRound6ProtocolOverflowDisjointWriteAndSelfCopy);
    RunCase(ctx, "P18.Round6DispatchSessionNonComputeStaleEpochAndSummaryBounds",
            CaseRound6DispatchSessionNonComputeStaleEpochAndSummaryBounds);

    printf("P18 summary cases=%llu checks=%llu failures=%llu failed_cases=%llu\n",
           static_cast<unsigned long long>(ctx.cases), static_cast<unsigned long long>(ctx.checks),
           static_cast<unsigned long long>(ctx.failures), static_cast<unsigned long long>(ctx.failedCases));
    return ctx.failures == 0u ? 0 : 1;
}
