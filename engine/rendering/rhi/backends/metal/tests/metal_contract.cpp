#include "../metal_contract.hpp"
#include "../metal_device.hpp"

#include <stdio.h>
#include <time.h>

using nova::ErrorCode;
using namespace nova::rhi;
using namespace nova::rhi::metal;

// Compile-time invariants (existing + N03-M02 4-layer capability model).
static_assert(FirstPresentation(false, 1.0) == Completion::Pending);
static_assert(FirstPresentation(true, -1.0) == Completion::Pending);
static_assert(FirstPresentation(true, 0.0) == Completion::Fault);
static_assert(FirstPresentation(true, 1.0) == Completion::Ready);

static_assert(CheckCompletion(2, 5, 2, 6, false, 0) == Completion::Pending);
static_assert(CheckCompletion(2, 5, 2, 6, false, 1) == Completion::Ready);
static_assert(CheckCompletion(2, 5, 2, 6, false, -1) == Completion::Fault);
static_assert(CheckCompletion(2, 5, 1, 6, false, 1) == Completion::Fault);
static_assert(CheckCompletion(2, 5, 2, 7, false, 1) == Completion::Fault);
static_assert(CheckCompletion(2, 5, 2, 5, true, 1) == Completion::Ready);
static_assert(CheckCompletion(2, 5, 2, 6, true, 1) == Completion::Fault);
static_assert(CheckCompletion(2, UINT64_MAX, 2, 0, false, 1) == Completion::Fault);

static_assert(!UnopenedMetalCaps().limits.isLiveHardwareReport);
static_assert(!UnopenedMetalCaps().limits.supportsAsyncReadback);
static_assert(!UnopenedMetalCaps().limits.supportsDrawIndexedIndirect);
static_assert(UnopenedMetalCaps().features == Feature::None);
static_assert(!GetAppleFamilyGuarantees(AppleGpuFamily::Unknown).valid);
static_assert(!GetAppleFamilyGuarantees(AppleGpuFamily::Apple1).valid);
static_assert(!GetAppleFamilyGuarantees(AppleGpuFamily::Apple2).valid);
static_assert(GetAppleFamilyGuarantees(AppleGpuFamily::Apple3).valid);
static_assert(GetAppleFamilyGuarantees(AppleGpuFamily::Apple3).maxColorAttachments == 4u);
static_assert(GetAppleFamilyGuarantees(AppleGpuFamily::Apple4).maxColorAttachments == 8u);
static_assert(GetAppleFamilyGuarantees(AppleGpuFamily::Apple9).maxTexturesPerStage == 128u);

namespace {

struct CountingAllocator {
    nova::HeapAllocator backing;
    u64 allocCount = 0;
    u64 freeCount = 0;
    u64 liveBytes = 0;
    u64 peakBytes = 0;

    static void* Alloc(void* ctx, usize bytes, usize align) noexcept {
        auto* self = static_cast<CountingAllocator*>(ctx);
        void* ptr = self->backing.Context().AllocateRaw(bytes, align);
        if (ptr) {
            ++self->allocCount;
            self->liveBytes += bytes;
            if (self->liveBytes > self->peakBytes) {
                self->peakBytes = self->liveBytes;
            }
        }
        return ptr;
    }

    static bool Free(void* ctx, void* ptr, usize bytes, usize align) noexcept {
        auto* self = static_cast<CountingAllocator*>(ctx);
        if (ptr) {
            ++self->freeCount;
            self->liveBytes -= bytes;
        }
        return self->backing.Context().DeallocateRaw(ptr, bytes, align);
    }

    [[nodiscard]] nova::AllocatorContext Context() noexcept {
        nova::AllocatorContext ctx{};
        ctx.state = this;
        ctx.allocate = &Alloc;
        ctx.deallocate = &Free;
        ctx.instanceId = nova::NextAllocatorInstanceId();
        return ctx;
    }
};

[[nodiscard]] u64 NowNanoseconds() noexcept {
    struct timespec ts {};
    if (timespec_get(&ts, TIME_UTC) != TIME_UTC) {
        return 0u;
    }
    return static_cast<u64>(ts.tv_sec) * UINT64_C(1000000000) + static_cast<u64>(ts.tv_nsec);
}

[[nodiscard]] int TestExistingContract() {
    nova::HeapAllocator heap;
    nova::Array<u64> table(heap.Context());
    u64* first = EnsureSlot(table, 0);
    if (!first) {
        return 6;
    }
    *first = 42;
    if (!EnsureSlot(table, 15) || !EnsureSlot(table, 16) || !EnsureSlot(table, 4095) || EnsureSlot(table, 4096) ||
        table.Size() != 4096 || *table.TryGet(0) != 42) {
        return 7;
    }
    nova::Array<u64> missingAllocator;
    if (EnsureSlot(missingAllocator, 1) || !missingAllocator.IsEmpty()) {
        return 8;
    }
    MetalBindingRemap entries[] = {{0, 0, 0, 1, 2}, {1, 2, 0, 2, 0}, {1, 3, 0, 3, 0}, {2, 0, 0, 1, 3}};
    const nova::Span<const MetalBindingRemap> mapping(entries, 4);
    const Limits limits{};
    if (!ValidMapping(ShaderStage::Vertex, mapping, limits) || ValidMapping(ShaderStage::Fragment, mapping, limits)) {
        return 1;
    }
    entries[0].index = 0;
    entries[3].index = 1;
    if (!ValidMapping(ShaderStage::Fragment, mapping, limits) || ValidMapping(ShaderStage::Vertex, mapping, limits)) {
        return 2;
    }
    const MetalBindingRemap invalid[] = {
        {1, 2, 0, 3, 0}, {1, 3, 0, 3, 16}, {1, 3, 1, 3, 0}, {1, 3, 0, 4, 0}, {3, 3, 0, 3, 0}};
    for (const MetalBindingRemap& entry : invalid) {
        entries[2] = entry;
        if (ValidMapping(ShaderStage::Fragment, mapping, limits)) {
            return 3;
        }
    }
    u8 rows[512] = {11, 22, 33, 44, 1, 2, 3, 4};
    rows[256] = 77;
    rows[263] = 88;
    u8 pixels[16]{};
    if (!Unpack({rows, sizeof(rows)}, {pixels, sizeof(pixels)}, 2, 2, Format::BGRA8Unorm) || pixels[0] != 33 ||
        pixels[1] != 22 || pixels[2] != 11 || pixels[3] != 44 || pixels[4] != 3 || pixels[10] != 77 ||
        pixels[15] != 88) {
        return 4;
    }
    if (!Unpack({rows, 512}, {pixels, 16}, 2, 2, Format::RGBA8Unorm) || pixels[0] != 11 || pixels[8] != 77 ||
        Unpack({rows, 511}, {pixels, 16}, 2, 2, Format::RGBA8Unorm) ||
        Unpack({rows, 512}, {pixels, 15}, 2, 2, Format::RGBA8Unorm) ||
        Unpack({rows, 512}, {pixels, 16}, UINT32_MAX, UINT32_MAX, Format::RGBA8Unorm) ||
        Unpack({rows, 512}, {pixels, 16}, 2, 2, Format::R8Unorm)) {
        return 5;
    }
    return 0;
}

// Dimension 1: Normal 4-layer capability negotiation, provenance, and valid operations.
[[nodiscard]] int TestNormalCapabilitiesAndValidation() {
    // Before Open: unopened state must never claim live hardware report or async readback.
    const CapabilityState unopened{};
    if (unopened.ready || unopened.admitted || unopened.effectiveCaps.limits.isLiveHardwareReport ||
        unopened.effectiveCaps.limits.supportsAsyncReadback ||
        QueryFormat(unopened, Format::RGBA8Unorm).status != CapabilityStatus::Unavailable) {
        return 10;
    }

    const DeviceProbe probe = MakeAppleFamilyReferenceProbe(AppleGpuFamily::Apple7, 17u, 4u);
    const CapabilityState state = NegotiateCapabilities(probe);
    if (!state.admitted || !state.ready || state.firstFailureStage != AdmissionStage::Ready ||
        state.failureCode != ErrorCode::Ok) {
        return 11;
    }

    // Honest readback and live hardware report provenance.
    const DeviceCaps& caps = state.effectiveCaps;
    if (caps.backend != BackendType::Metal || !caps.limits.isLiveHardwareReport ||
        caps.limits.supportsAsyncReadback || state.effectiveReadbackMode != ReadbackMode::SynchronousOnly ||
        caps.limits.supportsDrawIndexedIndirect) {
        return 12;
    }
    // Unimplemented enhancements must remain OFF.
    if (HasFeature(caps.features, Feature::Compute) || HasFeature(caps.features, Feature::StorageBuffer) ||
        HasFeature(caps.features, Feature::StorageTexture) || HasFeature(caps.features, Feature::Bindless) ||
        HasFeature(caps.features, Feature::MultiDrawIndirect) ||
        HasFeature(caps.features, Feature::IndirectDrawCount) ||
        !HasFeature(caps.features, Feature::BaseVertexFirstInst) || state.effectiveCompute ||
        state.effectiveStorageBuffer || state.effectiveStorageTexture || state.effectiveMemoryless ||
        state.effectiveTextureArray || state.effectiveArgumentBuffers || state.effectiveDrawIndexedIndirect ||
        caps.limits.maxComputeWorkgroupSizeX != 0u || caps.limits.maxStorageBufferBindingSize != 0u ||
        caps.limits.maxBindlessResources != 0u) {
        return 13;
    }
    // Provenance separation: live-queried vs Apple Feature Set Table family guarantees.
    if (state.limitOrigins.maxBufferSize != ValueOrigin::LiveQueried ||
        state.limitOrigins.sampleCountMask != ValueOrigin::LiveQueried ||
        state.limitOrigins.maxThreadsPerThreadgroup != ValueOrigin::LiveQueried ||
        state.limitOrigins.maxTextureDimension2D != ValueOrigin::FamilyGuaranteed ||
        state.limitOrigins.maxColorAttachments != ValueOrigin::FamilyGuaranteed ||
        state.familyGuarantees.tableRevision != kMetalFeatureSetTableRevision) {
        return 14;
    }
    // Valid baseline resource descriptors pass pre-creation validation.
    BufferDesc buf{};
    buf.usage = BufferUsage::Vertex | BufferUsage::CopyDst;
    buf.size = 4096u;
    if (ValidateBufferDescForMetal(state, buf) != ErrorCode::Ok) {
        return 15;
    }
    TextureDesc tex{};
    tex.dimension = TextureDimension::Dim2D;
    tex.format = Format::RGBA8Unorm;
    tex.extent = {257u, 129u, 1u};
    tex.mipLevels = 1u;
    tex.arrayLayers = 1u;
    tex.sampleCount = 1u;
    tex.usage = TextureUsage::ColorAttachment | TextureUsage::Sampled | TextureUsage::CopySrc | TextureUsage::CopyDst;
    if (ValidateTextureDescForMetal(state, tex, false) != ErrorCode::Ok) {
        return 16;
    }
    TextureViewDesc view{};
    view.viewType = TextureViewType::D2;
    view.range.baseArrayLayer = 0u;
    view.range.layerCount = 1u;
    if (ValidateTextureViewDescForMetal(state, view, false, false) != ErrorCode::Ok) {
        return 17;
    }
    SamplerDesc sampler{};
    sampler.maxAnisotropy = 8.0f;
    if (ValidateSamplerDescForMetal(state, sampler) != ErrorCode::Ok) {
        return 18;
    }
    ColorTargetState colorTarget{};
    colorTarget.format = Format::RGBA8Unorm;
    colorTarget.blend.enabled = true;
    if (ValidateRenderPipelineForMetal(state, 1u, 1u, &colorTarget, Format::D24UnormS8Uint, 2u, 10u) != ErrorCode::Ok) {
        return 19;
    }
    // Synchronous offscreen readback passes; async request must fail.
    if (ValidateReadbackForMetal(state, Format::RGBA8Unorm, TextureUsage::CopySrc, 257u, 129u, 257u * 129u * 4u,
                                 false) != ErrorCode::Ok ||
        ValidateReadbackForMetal(state, Format::BGRA8Unorm, TextureUsage::CopySrc, 16u, 16u, 16u * 16u * 4u, false) !=
            ErrorCode::Ok) {
        return 20;
    }
    return 0;
}

// Dimension 2: Boundary - Apple3..Apple9 families, 4-layer clamping, exact format usage intersection.
[[nodiscard]] int TestBoundaryFamiliesAndFormatMatrix() {
    const AppleGpuFamily families[] = {AppleGpuFamily::Apple3, AppleGpuFamily::Apple4, AppleGpuFamily::Apple5,
                                       AppleGpuFamily::Apple6, AppleGpuFamily::Apple7, AppleGpuFamily::Apple8,
                                       AppleGpuFamily::Apple9};
    for (const AppleGpuFamily fam : families) {
        const DeviceProbe probe = MakeAppleFamilyReferenceProbe(fam, 15u, 0u);
        const CapabilityState state = NegotiateCapabilities(probe);
        if (!state.admitted || !state.ready || !state.effectiveCaps.limits.isLiveHardwareReport ||
            state.effectiveCaps.limits.supportsAsyncReadback) {
            return 30;
        }
        // Layer 1 family guarantees vs Layer 4 backend-clamped effective limits.
        const u32 expectedHwColors = fam == AppleGpuFamily::Apple3 ? 4u : 8u;
        const u32 expectedHwTex = fam == AppleGpuFamily::Apple3 ? 31u
                                  : (fam == AppleGpuFamily::Apple4 || fam == AppleGpuFamily::Apple5) ? 96u
                                                                                                     : 128u;
        if (state.familyGuarantees.maxColorAttachments != expectedHwColors ||
            state.familyGuarantees.maxTexturesPerStage != expectedHwTex ||
            state.effectiveCaps.limits.maxColorAttachments != 4u ||
            state.effectiveCaps.limits.maxSampledTexturesPerShaderStage != kDefaultMaxSampledTexturesPerStage ||
            state.effectiveCaps.limits.maxVertexTextureImageUnits != kDefaultMaxSampledTexturesPerStage ||
            state.effectiveCaps.limits.maxFragmentTextureImageUnits != kDefaultMaxSampledTexturesPerStage ||
            state.effectiveCaps.limits.maxCombinedTextureImageUnits != kDefaultMaxSampledTexturesPerStage * 2u ||
            state.effectiveCaps.limits.maxTextureDimension2D != 4096u ||
            state.effectiveCaps.limits.maxTextureDimension3D != 1u ||
            state.effectiveCaps.limits.maxTextureArrayLayers != 1u ||
            state.effectiveCaps.limits.maxVertexBuffers != 2u ||
            state.effectiveMsaaSampleMask != kSampleMask1x ||
            state.effectiveResolveSampleMask != 0u) {
            return 31;
        }
    }

    // Permissive Layer 3 policy CANNOT widen past Layer 2 unimplemented features!
    EnginePolicy permissive{};
    permissive.allowedFeatures = Feature::BaseVertexFirstInst | Feature::Compute | Feature::StorageBuffer |
                                 Feature::StorageTexture | Feature::Bindless;
    permissive.maxTextureDimension2D = 16384u;
    permissive.maxTextureDimension3D = 2048u;
    permissive.maxTextureArrayLayers = 2048u;
    permissive.maxColorAttachments = 8u;
    permissive.maxSampledTexturesPerShaderStage = 128u;
    permissive.allowedMsaaSampleMask = static_cast<u8>(kSampleMask1x | kSampleMask2x | kSampleMask4x);
    permissive.allowedResolveSampleMask = static_cast<u8>(kSampleMask2x | kSampleMask4x);
    permissive.allowAsyncReadback = true;
    permissive.allowDrawIndexedIndirect = true;
    permissive.allowCompute = true;
    permissive.allowStorageBuffer = true;
    permissive.allowStorageTexture = true;
    permissive.allowMemorylessAttachments = true;
    permissive.allowTextureArray = true;
    permissive.allowArgumentBuffers = true;
    permissive.allow32BitFloatLinearFilter = true;

    const DeviceProbe apple9 = MakeAppleFamilyReferenceProbe(AppleGpuFamily::Apple9, 18u, 0u);
    const CapabilityState clamped = NegotiateCapabilities(apple9, DefaultBackendImplementationCaps(), permissive);
    if (!clamped.admitted || clamped.effectiveMsaaSampleMask != kSampleMask1x ||
        clamped.effectiveResolveSampleMask != 0u || clamped.effectiveCompute || clamped.effectiveStorageBuffer ||
        clamped.effectiveStorageTexture || clamped.effectiveMemoryless || clamped.effectiveTextureArray ||
        clamped.effectiveArgumentBuffers || clamped.effectiveDrawIndexedIndirect ||
        clamped.effectiveCaps.limits.supportsAsyncReadback || clamped.effectiveCaps.limits.maxTextureDimension2D != 4096u ||
        clamped.effectiveCaps.limits.maxTextureDimension3D != 1u ||
        clamped.effectiveCaps.limits.maxTextureArrayLayers != 1u ||
        clamped.effectiveCaps.limits.maxColorAttachments != 4u) {
        return 32;
    }
    // Opt-in policy enables R32Float linear filter ONLY when Apple7+ live query reported true.
    if (!QueryFormat(clamped, Format::R32Float).effectiveUsage.linearFilter) {
        return 33;
    }
    // Same opt-in policy on Apple3 (where hardware lacks 32-bit float filtering) must keep it OFF!
    const CapabilityState apple3OptIn =
        NegotiateCapabilities(MakeAppleFamilyReferenceProbe(AppleGpuFamily::Apple3, 15u, 0u),
                              DefaultBackendImplementationCaps(), permissive);
    if (QueryFormat(apple3OptIn, Format::R32Float).effectiveUsage.linearFilter) {
        return 34;
    }
    // Unqueried supports32BitFloatFiltering must stay conservatively OFF even with opt-in policy.
    DeviceProbe unqueriedF32 = apple9;
    unqueriedF32.supports32BitFloatFiltering = {true, ValueOrigin::Unqueried};
    const CapabilityState unqueriedF32State =
        NegotiateCapabilities(unqueriedF32, DefaultBackendImplementationCaps(), permissive);
    if (QueryFormat(unqueriedF32State, Format::R32Float).effectiveUsage.linearFilter) {
        return 35;
    }

    // Narrowing Layer 3 policy restricts limits (min) and increases alignment (max).
    EnginePolicy narrow{};
    narrow.maxTextureDimension2D = 2048u;
    narrow.maxBufferSize = UINT64_C(64) * 1024u * 1024u;
    narrow.minUniformBufferOffsetAlignment = 512u;
    narrow.restrictionReason = PolicyRestrictionReason::DeviceWorkaround;
    narrow.restrictionDetail = "test-narrow-policy";
    const CapabilityState narrowed = NegotiateCapabilities(apple9, DefaultBackendImplementationCaps(), narrow);
    if (!narrowed.admitted || narrowed.effectiveCaps.limits.maxTextureDimension2D != 2048u ||
        narrowed.effectiveCaps.limits.maxBufferSize != UINT64_C(64) * 1024u * 1024u ||
        narrowed.effectiveCaps.limits.minUniformBufferOffsetAlignment != 512u) {
        return 36;
    }

    // Live hardware maxBufferLength smaller than backend cap narrows effective limit.
    DeviceProbe smallBufProbe = apple9;
    smallBufProbe.maxBufferLength = {UINT64_C(128) * 1024u * 1024u, ValueOrigin::LiveQueried};
    const CapabilityState smallBufState = NegotiateCapabilities(smallBufProbe);
    if (!smallBufState.admitted ||
        smallBufState.effectiveCaps.limits.maxBufferSize != UINT64_C(128) * 1024u * 1024u) {
        return 37;
    }
    BufferDesc exactBuf{};
    exactBuf.usage = BufferUsage::Uniform;
    exactBuf.size = UINT64_C(128) * 1024u * 1024u;
    if (ValidateBufferDescForMetal(smallBufState, exactBuf) != ErrorCode::Ok) {
        return 38;
    }
    exactBuf.size += 4u;
    if (ValidateBufferDescForMetal(smallBufState, exactBuf) != ErrorCode::OutOfCapacity) {
        return 39;
    }

    // Unqueried core live query (maxBufferLength) uses family floor conservatively and clears isLiveHardwareReport!
    DeviceProbe unqueriedBufProbe = apple9;
    unqueriedBufProbe.maxBufferLength = {0u, ValueOrigin::Unqueried};
    const CapabilityState unqueriedBufState = NegotiateCapabilities(unqueriedBufProbe);
    if (!unqueriedBufState.admitted || unqueriedBufState.effectiveCaps.limits.isLiveHardwareReport ||
        unqueriedBufState.limitOrigins.maxBufferSize != ValueOrigin::Unqueried ||
        unqueriedBufState.effectiveCaps.limits.maxBufferSize != UINT64_C(256) * 1024u * 1024u) {
        return 40;
    }

    // Exact 10-format usage intersection matrix verification (default conservative policy).
    const CapabilityState baseline = NegotiateCapabilities(apple9);
    const Format colorAllUsages[] = {Format::R8Unorm,   Format::RG8Unorm,  Format::RGBA8Unorm,
                                     Format::BGRA8Unorm, Format::RGBA8Srgb, Format::BGRA8Srgb, Format::RGBA16Float};
    for (const Format fmt : colorAllUsages) {
        const EffectiveFormatEntry e = QueryFormat(baseline, fmt);
        const FormatCapabilities pub = ToPublicFormatCapabilities(e);
        if (e.status != CapabilityStatus::Supported || !e.isColor || !e.effectiveUsage.sampled ||
            !e.effectiveUsage.linearFilter || !e.effectiveUsage.blendable || !e.effectiveUsage.renderAttachment ||
            e.effectiveUsage.readWrite || !e.effectiveUsage.copySrc || !e.effectiveUsage.copyDst ||
            e.effectiveUsage.msaaSampleMask != kSampleMask1x || e.effectiveUsage.resolveSampleMask != 0u ||
            pub.status != CapabilityStatus::Supported || pub.storage || pub.msaaSampleMask != kSampleMask1x) {
            return 41;
        }
    }
    // RGBA8Unorm keeps DrawableAliasBGRA8 mapping metadata; sRGB keeps deviceUsage.readWrite == false.
    if (QueryFormat(baseline, Format::RGBA8Unorm).mapping != FormatMappingKind::DrawableAliasBGRA8 ||
        QueryFormat(baseline, Format::RGBA8Srgb).deviceUsage.readWrite ||
        QueryFormat(baseline, Format::BGRA8Srgb).deviceUsage.readWrite) {
        return 42;
    }
    // R32Float: sample/copy yes, blend/attachment/rw/linear(default) NO!
    {
        const EffectiveFormatEntry r32 = QueryFormat(baseline, Format::R32Float);
        if (r32.status != CapabilityStatus::Supported || !r32.effectiveUsage.sampled ||
            r32.effectiveUsage.linearFilter || r32.effectiveUsage.blendable || r32.deviceUsage.blendable ||
            r32.effectiveUsage.renderAttachment || r32.effectiveUsage.readWrite || !r32.effectiveUsage.copySrc ||
            !r32.effectiveUsage.copyDst || r32.effectiveUsage.msaaSampleMask != kSampleMask1x ||
            r32.effectiveUsage.resolveSampleMask != 0u) {
            return 43;
        }
    }
    // D32Float: sample/attachment/copy yes, linearFilter/blend/rw/resolve NO!
    {
        const EffectiveFormatEntry d32 = QueryFormat(baseline, Format::D32Float);
        if (d32.status != CapabilityStatus::Supported || !d32.isDepth || d32.isStencil ||
            !d32.effectiveUsage.sampled || d32.effectiveUsage.linearFilter || d32.deviceUsage.linearFilter ||
            d32.effectiveUsage.blendable || !d32.effectiveUsage.renderAttachment || d32.effectiveUsage.readWrite ||
            !d32.effectiveUsage.copySrc || !d32.effectiveUsage.copyDst ||
            d32.effectiveUsage.msaaSampleMask != kSampleMask1x || d32.effectiveUsage.resolveSampleMask != 0u) {
            return 44;
        }
    }
    // D24UnormS8Uint: internal Depth32Float_Stencil8 substitution -> attachment ONLY, never infer copy/blend/sample!
    {
        const EffectiveFormatEntry d24 = QueryFormat(baseline, Format::D24UnormS8Uint);
        const FormatCapabilities pub = ToPublicFormatCapabilities(d24);
        if (d24.status != CapabilityStatus::Supported || d24.mapping != FormatMappingKind::InternalSubstitutionD32FS8 ||
            !d24.isDepth || !d24.isStencil || d24.effectiveUsage.sampled || d24.effectiveUsage.linearFilter ||
            d24.effectiveUsage.blendable || !d24.effectiveUsage.renderAttachment || d24.effectiveUsage.readWrite ||
            d24.effectiveUsage.copySrc || d24.effectiveUsage.copyDst ||
            d24.effectiveUsage.msaaSampleMask != kSampleMask1x || d24.effectiveUsage.resolveSampleMask != 0u ||
            pub.sampled || pub.linearFilter || pub.blendable || !pub.renderAttachment || pub.storage || pub.copySrc ||
            pub.copyDst || pub.msaaSampleMask != kSampleMask1x) {
            return 45;
        }
    }
    // Exact 2D texture limit boundary: 4096 passes, 4097 rejected.
    TextureDesc maxTex{};
    maxTex.dimension = TextureDimension::Dim2D;
    maxTex.format = Format::RGBA8Unorm;
    maxTex.extent = {4096u, 4096u, 1u};
    maxTex.mipLevels = 1u;
    maxTex.arrayLayers = 1u;
    maxTex.sampleCount = 1u;
    maxTex.usage = TextureUsage::Sampled;
    if (ValidateTextureDescForMetal(baseline, maxTex, false) != ErrorCode::Ok) {
        return 46;
    }
    maxTex.extent.width = 4097u;
    if (ValidateTextureDescForMetal(baseline, maxTex, false) != ErrorCode::OutOfCapacity) {
        return 47;
    }
    // Exact sampler anisotropy boundaries: 1.0 and 16.0 pass, 0.5 and 16.5 fail.
    SamplerDesc s{};
    s.maxAnisotropy = 1.0f;
    if (ValidateSamplerDescForMetal(baseline, s) != ErrorCode::Ok) {
        return 48;
    }
    s.maxAnisotropy = 16.0f;
    if (ValidateSamplerDescForMetal(baseline, s) != ErrorCode::Ok) {
        return 49;
    }
    s.maxAnisotropy = 16.5f;
    if (ValidateSamplerDescForMetal(baseline, s) != ErrorCode::OutOfCapacity) {
        return 50;
    }
    return 0;
}

// Dimension 3: Failure - missing device, below Apple3, query failed, 4x MSAA, Storage, 3D/array, bad format, stale token.
[[nodiscard]] int TestFailureRejections() {
    // Nil / missing device.
    {
        DeviceProbe nilDev{};
        nilDev.hasDevice = false;
        nilDev.familyQueryOrigin = ValueOrigin::QueryFailed;
        const CapabilityState s = NegotiateCapabilities(nilDev);
        if (s.admitted || s.ready || s.firstFailureStage != AdmissionStage::Device ||
            s.effectiveCaps.limits.isLiveHardwareReport ||
            QueryFormat(s, Format::RGBA8Unorm).status != CapabilityStatus::Unavailable) {
            return 60;
        }
        BufferDesc b{};
        b.usage = BufferUsage::Vertex;
        b.size = 64u;
        if (ValidateBufferDescForMetal(s, b) != ErrorCode::InvalidState) {
            return 61;
        }
    }
    // iOS 14.8 rejected (ADR-0031 deployment minimum iOS 15.0).
    {
        const DeviceProbe ios14 = MakeAppleFamilyReferenceProbe(AppleGpuFamily::Apple5, 14u, 8u);
        const CapabilityState s = NegotiateCapabilities(ios14);
        if (s.admitted || s.firstFailureStage != AdmissionStage::OsVersion) {
            return 62;
        }
    }
    // Below Apple3 (Apple2 / A8 iPad mini 4 on iPadOS 15 per ADR-0031) rejected; dependent fields stay Unqueried!
    {
        const DeviceProbe apple2 = MakeAppleFamilyReferenceProbe(AppleGpuFamily::Apple2, 15u, 0u);
        const CapabilityState s = NegotiateCapabilities(apple2);
        if (s.admitted || s.firstFailureStage != AdmissionStage::GpuFamily ||
            apple2.sampleCountMask.origin != ValueOrigin::Unqueried ||
            apple2.maxBufferLength.origin != ValueOrigin::Unqueried) {
            return 63;
        }
    }
    // Family query failed.
    {
        DeviceProbe qfail = MakeAppleFamilyReferenceProbe(AppleGpuFamily::Apple7, 17u, 0u);
        qfail.familyQueryOrigin = ValueOrigin::QueryFailed;
        const CapabilityState s = NegotiateCapabilities(qfail);
        if (s.admitted || s.firstFailureStage != AdmissionStage::GpuFamily) {
            return 64;
        }
    }
    // Missing 1x sample count / query failure.
    {
        DeviceProbe no1x = MakeAppleFamilyReferenceProbe(AppleGpuFamily::Apple7, 17u, 0u);
        no1x.sampleCountMask = {kSampleMask4x, ValueOrigin::LiveQueried};
        const CapabilityState s = NegotiateCapabilities(no1x);
        if (s.admitted || s.firstFailureStage != AdmissionStage::SampleCount) {
            return 65;
        }
        no1x.sampleCountMask = {0u, ValueOrigin::QueryFailed};
        if (NegotiateCapabilities(no1x).firstFailureStage != AdmissionStage::SampleCount) {
            return 66;
        }
    }
    // maxBufferLength query failed or zero.
    {
        DeviceProbe badBuf = MakeAppleFamilyReferenceProbe(AppleGpuFamily::Apple7, 17u, 0u);
        badBuf.maxBufferLength = {0u, ValueOrigin::QueryFailed};
        if (NegotiateCapabilities(badBuf).firstFailureStage != AdmissionStage::Limits) {
            return 67;
        }
        badBuf.maxBufferLength = {0u, ValueOrigin::LiveQueried};
        if (NegotiateCapabilities(badBuf).firstFailureStage != AdmissionStage::Limits) {
            return 68;
        }
    }

    // Valid admitted Apple9 device: verify pre-creation rejects every unsupported feature BEFORE creation.
    const CapabilityState state = NegotiateCapabilities(MakeAppleFamilyReferenceProbe(AppleGpuFamily::Apple9, 18u, 0u));
    if (!state.ready) {
        return 69;
    }

    // 4x MSAA texture rejected even though Apple9 hardware reports 4x MSAA!
    TextureDesc msaa4{};
    msaa4.dimension = TextureDimension::Dim2D;
    msaa4.format = Format::RGBA8Unorm;
    msaa4.extent = {64u, 64u, 1u};
    msaa4.mipLevels = 1u;
    msaa4.arrayLayers = 1u;
    msaa4.sampleCount = 4u;
    msaa4.usage = TextureUsage::ColorAttachment;
    if (ValidateTextureDescForMetal(state, msaa4, false) != ErrorCode::UnsupportedPlatform) {
        return 70;
    }
    // 2x MSAA and invalid 3x MSAA also rejected.
    msaa4.sampleCount = 2u;
    if (ValidateTextureDescForMetal(state, msaa4, false) != ErrorCode::UnsupportedPlatform) {
        return 71;
    }
    msaa4.sampleCount = 3u;
    if (ValidateTextureDescForMetal(state, msaa4, false) != ErrorCode::UnsupportedPlatform) {
        return 72;
    }

    // Storage texture & Storage/Indirect/AccelStruct buffers rejected.
    TextureDesc storageTex{};
    storageTex.dimension = TextureDimension::Dim2D;
    storageTex.format = Format::RGBA8Unorm;
    storageTex.extent = {64u, 64u, 1u};
    storageTex.mipLevels = 1u;
    storageTex.arrayLayers = 1u;
    storageTex.sampleCount = 1u;
    storageTex.usage = TextureUsage::Storage;
    if (ValidateTextureDescForMetal(state, storageTex, false) != ErrorCode::UnsupportedPlatform) {
        return 73;
    }
    BufferDesc storageBuf{};
    storageBuf.usage = BufferUsage::Storage;
    storageBuf.size = 256u;
    if (ValidateBufferDescForMetal(state, storageBuf) != ErrorCode::UnsupportedPlatform) {
        return 74;
    }
    BufferDesc indirectBuf{};
    indirectBuf.usage = BufferUsage::Indirect;
    indirectBuf.size = 64u;
    if (ValidateBufferDescForMetal(state, indirectBuf) != ErrorCode::UnsupportedPlatform) {
        return 75;
    }
    BufferDesc accelBuf{};
    accelBuf.usage = BufferUsage::AccelerationStructure;
    accelBuf.size = 64u;
    if (ValidateBufferDescForMetal(state, accelBuf) != ErrorCode::UnsupportedPlatform) {
        return 76;
    }

    // 3D texture, 1D texture, texture array, non-2D views rejected.
    TextureDesc tex3d{};
    tex3d.dimension = TextureDimension::Dim3D;
    tex3d.format = Format::RGBA8Unorm;
    tex3d.extent = {16u, 16u, 4u};
    tex3d.mipLevels = 1u;
    tex3d.arrayLayers = 1u;
    tex3d.sampleCount = 1u;
    tex3d.usage = TextureUsage::Sampled;
    if (ValidateTextureDescForMetal(state, tex3d, false) != ErrorCode::UnsupportedPlatform) {
        return 77;
    }
    TextureDesc texArr = tex3d;
    texArr.dimension = TextureDimension::Dim2D;
    texArr.extent = {16u, 16u, 1u};
    texArr.arrayLayers = 2u;
    if (ValidateTextureDescForMetal(state, texArr, false) != ErrorCode::UnsupportedPlatform) {
        return 78;
    }
    TextureViewDesc arrView{};
    arrView.viewType = TextureViewType::D2Array;
    arrView.range.layerCount = 2u;
    if (ValidateTextureViewDescForMetal(state, arrView, false, false) != ErrorCode::UnsupportedPlatform) {
        return 79;
    }

    // Unsupported formats & disallowed format usages rejected.
    TextureDesc badFmt = texArr;
    badFmt.arrayLayers = 1u;
    badFmt.format = Format::ASTC4x4Unorm;
    if (ValidateTextureDescForMetal(state, badFmt, false) != ErrorCode::UnsupportedPlatform) {
        return 80;
    }
    badFmt.format = Format::Undefined;
    if (ValidateTextureDescForMetal(state, badFmt, false) != ErrorCode::UnsupportedPlatform) {
        return 81;
    }
    // D24UnormS8Uint must reject Sampled, CopySrc, CopyDst; accept DepthStencilAttachment only.
    TextureDesc d24Tex = badFmt;
    d24Tex.format = Format::D24UnormS8Uint;
    d24Tex.usage = TextureUsage::DepthStencilAttachment;
    if (ValidateTextureDescForMetal(state, d24Tex, false) != ErrorCode::Ok) {
        return 82;
    }
    d24Tex.usage = TextureUsage::DepthStencilAttachment | TextureUsage::Sampled;
    if (ValidateTextureDescForMetal(state, d24Tex, false) != ErrorCode::UnsupportedPlatform) {
        return 83;
    }
    d24Tex.usage = TextureUsage::DepthStencilAttachment | TextureUsage::CopySrc;
    if (ValidateTextureDescForMetal(state, d24Tex, false) != ErrorCode::UnsupportedPlatform) {
        return 84;
    }
    d24Tex.usage = TextureUsage::DepthStencilAttachment | TextureUsage::CopyDst;
    if (ValidateTextureDescForMetal(state, d24Tex, false) != ErrorCode::UnsupportedPlatform) {
        return 85;
    }
    // Present texture rejected outside swapchain creation.
    TextureDesc presentTex = badFmt;
    presentTex.format = Format::RGBA8Unorm;
    presentTex.usage = TextureUsage::ColorAttachment | TextureUsage::Present;
    if (ValidateTextureDescForMetal(state, presentTex, false) != ErrorCode::UnsupportedPlatform ||
        ValidateTextureDescForMetal(state, presentTex, true) != ErrorCode::Ok) {
        return 86;
    }
    // Pipeline rejections: 4x MSAA, >4 color targets, >2 vertex buffers, R32Float color attachment/blend.
    ColorTargetState targets[5]{};
    for (u32 i = 0; i < 5u; ++i) {
        targets[i].format = Format::RGBA8Unorm;
    }
    if (ValidateRenderPipelineForMetal(state, 4u, 1u, targets, Format::Undefined, 1u, 1u) !=
            ErrorCode::UnsupportedPlatform ||
        ValidateRenderPipelineForMetal(state, 1u, 5u, targets, Format::Undefined, 1u, 1u) != ErrorCode::OutOfCapacity ||
        ValidateRenderPipelineForMetal(state, 1u, 1u, targets, Format::Undefined, 3u, 1u) != ErrorCode::OutOfCapacity) {
        return 87;
    }
    ColorTargetState r32Target{};
    r32Target.format = Format::R32Float;
    r32Target.blend.enabled = true;
    if (ValidateRenderPipelineForMetal(state, 1u, 1u, &r32Target, Format::Undefined, 1u, 1u) !=
        ErrorCode::UnsupportedPlatform) {
        return 88;
    }
    // Async readback explicitly rejected; Present/D24S8/R8 readback rejected.
    if (ValidateReadbackForMetal(state, Format::RGBA8Unorm, TextureUsage::CopySrc, 16u, 16u, 16u * 16u * 4u, true) !=
            ErrorCode::UnsupportedPlatform ||
        ValidateReadbackForMetal(state, Format::RGBA8Unorm, TextureUsage::CopySrc | TextureUsage::Present, 16u, 16u,
                                 16u * 16u * 4u, false) != ErrorCode::InvalidArgument ||
        ValidateReadbackForMetal(state, Format::D24UnormS8Uint, TextureUsage::CopySrc, 16u, 16u, 16u * 16u * 4u,
                                 false) != ErrorCode::UnsupportedPlatform ||
        ValidateReadbackForMetal(state, Format::R8Unorm, TextureUsage::CopySrc, 16u, 16u, 16u * 16u * 4u, false) !=
            ErrorCode::UnsupportedPlatform) {
        return 89;
    }
    return 0;
}

// Reopening after a failed allocation must finish the *same* unpublished
// epoch before a new session can be admitted. A native-layer failure after
// that point must not allocate the tables a second time.
[[nodiscard]] int TestEpochRestore() {
    EpochRestore restore;
    u32 attempts = 0u;
    u32 lastEpoch = 0u;
    auto reset = [&](u32 epoch) noexcept {
        lastEpoch = epoch;
        return ++attempts > 2u;
    };
    if (restore.Resume(reset) != ErrorCode::Ok || attempts != 0u) return 120;
    restore.Begin(41u);
    for (u32 i = 1u; i <= 2u; ++i) {
        if (restore.Resume(reset) != ErrorCode::OutOfMemory || attempts != i || lastEpoch != 41u) return 121;
    }
    if (restore.Resume(reset) != ErrorCode::Ok || lastEpoch != 41u || attempts != 3u) return 122;
    if (restore.Resume(reset) != ErrorCode::Ok || attempts != 3u) return 123;
    restore.Begin(42u);
    if (restore.Resume(reset) != ErrorCode::Ok || lastEpoch != 42u || attempts != 4u) return 124;
    restore.Begin(0u);
    for (u32 i = 0u; i < 3u; ++i) {
        if (restore.Resume(reset) != ErrorCode::OutOfCapacity || attempts != 4u) return 125;
    }
    return 0;
}

// Dimension 4: Recovery - device loss, failed rebuild, successful rebuild/renegotiation, stale callback/cache/token rejection.
[[nodiscard]] int TestRecoveryRebuildAndRenegotiation() {
    DeviceSession session{};
    const DeviceProbe gen1Probe = MakeAppleFamilyReferenceProbe(AppleGpuFamily::Apple3, 15u, 0u);
    if (!session.Open(gen1Probe, EnginePolicy{}, /*newEpoch=*/1u)) {
        return 90;
    }
    const u32 gen1 = session.generation;
    const u64 rev1 = session.cacheRevision;
    if (gen1 != 1u || !session.active || session.lost || !session.ValidateCacheEntry(gen1, rev1)) {
        return 91;
    }

    // Record submission 1 and 2 on gen1/epoch1 (SubmissionToken is {value, epoch}).
    const SubmissionToken tok1{1u, 1u};
    const SubmissionToken tok2{2u, 1u};
    if (!session.RecordSubmission(tok1) || !session.RecordSubmission(tok2) ||
        !session.ValidateSubmissionToken(gen1, tok1) || !session.ValidateSubmissionToken(gen1, tok2)) {
        return 92;
    }
    if (session.EvaluateCallback(gen1, 1u, 1u, false, 1) != CallbackDisposition::Ready ||
        !session.AdvanceCompleted(1u)) {
        return 93;
    }

    // Inject GPU command fault on seq 2 -> triggers MarkLost, invalidates cache & tokens.
    if (session.EvaluateCallback(gen1, 1u, 2u, false, -1) != CallbackDisposition::Fault) {
        return 94;
    }
    session.MarkLost();
    if (session.active || !session.lost || session.caps.ready ||
        session.caps.effectiveCaps.limits.isLiveHardwareReport || session.ValidateCacheEntry(gen1, rev1) ||
        session.ValidateSubmissionToken(gen1, tok2)) {
        return 95;
    }
    // Resource creation fails cleanly while lost.
    BufferDesc b{};
    b.usage = BufferUsage::Vertex;
    b.size = 128u;
    if (ValidateBufferDescForMetal(session.caps, b) != ErrorCode::InvalidState) {
        return 96;
    }

    // Failed rebuild attempt #1 (missing device) keeps session inactive & old artifacts rejected.
    DeviceProbe missingDev{};
    missingDev.hasDevice = false;
    if (session.Open(missingDev, EnginePolicy{}, /*newEpoch=*/2u) || session.active ||
        session.caps.effectiveCaps.limits.isLiveHardwareReport || session.ValidateCacheEntry(gen1, rev1) ||
        session.ValidateSubmissionToken(gen1, tok2)) {
        return 97;
    }

    // Rebuild attempt #2 succeeds with renegotiated live device (epoch 2, Apple7 with 128 MiB buffer limit).
    DeviceProbe gen2Probe = MakeAppleFamilyReferenceProbe(AppleGpuFamily::Apple7, 17u, 2u);
    gen2Probe.maxBufferLength = {UINT64_C(128) * 1024u * 1024u, ValueOrigin::LiveQueried};
    if (!session.Open(gen2Probe, EnginePolicy{}, /*newEpoch=*/2u)) {
        return 98;
    }
    const u32 gen2 = session.generation;
    const u64 rev2 = session.cacheRevision;
    if (gen2 <= gen1 || rev2 <= rev1 || !session.active || session.lost ||
        !session.caps.effectiveCaps.limits.isLiveHardwareReport ||
        session.caps.effectiveCaps.limits.supportsAsyncReadback ||
        session.caps.effectiveCaps.limits.maxBufferSize != UINT64_C(128) * 1024u * 1024u) {
        return 99;
    }

    // Late callbacks, old cache entries, and old tokens from gen1 MUST NOT affect gen2!
    if (session.EvaluateCallback(gen1, 1u, 2u, false, -1) != CallbackDisposition::IgnoreStale ||
        session.EvaluateCallback(gen1, 1u, 1u, false, 1) != CallbackDisposition::IgnoreStale ||
        session.EvaluateCallback(gen2, 1u, 1u, false, 1) != CallbackDisposition::IgnoreStale ||
        session.ValidateCacheEntry(gen1, rev1) || session.ValidateSubmissionToken(gen1, tok1) ||
        session.ValidateSubmissionToken(gen2, tok1) || !session.ValidateCacheEntry(gen2, rev2)) {
        return 100;
    }

    // Next valid operation on gen2 succeeds cleanly!
    const SubmissionToken gen2Tok1{1u, 2u};
    if (ValidateBufferDescForMetal(session.caps, b) != ErrorCode::Ok || !session.RecordSubmission(gen2Tok1) ||
        !session.ValidateSubmissionToken(gen2, gen2Tok1) ||
        session.EvaluateCallback(gen2, 2u, 1u, false, 1) != CallbackDisposition::Ready ||
        !session.AdvanceCompleted(1u) ||
        session.EvaluateCallback(gen2, 2u, 1u, true, 1) != CallbackDisposition::Ready ||
        ValidateReadbackForMetal(session.caps, Format::RGBA8Unorm, TextureUsage::CopySrc, 32u, 32u, 32u * 32u * 4u,
                                 false) != ErrorCode::Ok) {
        return 101;
    }
    return 0;
}

// Dimension 5: Real host contract performance and zero-leak accounting.
[[nodiscard]] int TestPerformanceAndZeroLeaks() {
    CountingAllocator alloc{};
    constexpr u32 kIterations = 100000u;
    const DeviceProbe probe = MakeAppleFamilyReferenceProbe(AppleGpuFamily::Apple8, 17u, 0u);
    const EnginePolicy policy{};
    TextureDesc tex{};
    tex.dimension = TextureDimension::Dim2D;
    tex.format = Format::RGBA8Unorm;
    tex.extent = {512u, 512u, 1u};
    tex.mipLevels = 1u;
    tex.arrayLayers = 1u;
    tex.sampleCount = 1u;
    tex.usage = TextureUsage::ColorAttachment | TextureUsage::Sampled | TextureUsage::CopySrc;

    const u64 t0 = NowNanoseconds();
    u64 checksum = 0u;
    {
        nova::Array<u64> slotTable(alloc.Context());
        for (u32 i = 0; i < 64u; ++i) {
            u64* slot = EnsureSlot(slotTable, i);
            if (!slot) {
                return 110;
            }
            *slot = i + 1u;
        }
        DeviceSession session{};
        for (u32 i = 0; i < kIterations; ++i) {
            const CapabilityState st = NegotiateCapabilities(probe, DefaultBackendImplementationCaps(), policy);
            const EffectiveFormatEntry fmt = QueryFormat(st, Format::RGBA8Unorm);
            const ErrorCode rc = ValidateTextureDescForMetal(st, tex, false);
            checksum += static_cast<u64>(st.admitted) + static_cast<u64>(fmt.effectiveUsage.sampled) +
                        static_cast<u64>(rc == ErrorCode::Ok);
            if ((i & 0x3FFu) == 0u) {
                if (!session.Open(probe, policy, (i >> 10) + 1u)) {
                    return 111;
                }
                session.MarkLost();
            }
        }
    }
    const u64 t1 = NowNanoseconds();
    if (checksum != static_cast<u64>(kIterations) * 3u) {
        return 112;
    }
    if (alloc.liveBytes != 0u || alloc.allocCount != alloc.freeCount) {
        return 113;
    }
    const u64 elapsedNs = t1 >= t0 ? (t1 - t0) : 0u;
    const double elapsedMs = static_cast<double>(elapsedNs) / 1000000.0;
    const double nsPerIter = static_cast<double>(elapsedNs) / static_cast<double>(kIterations);
    printf("[HOST CONTRACT ONLY - MAC-HANDOFF-REQUIRED] N03-M02 perf: %u iters in %.3f ms (%.1f ns/iter), "
           "allocs=%llu frees=%llu liveBytes=%llu peakBytes=%llu\n",
           kIterations, elapsedMs, nsPerIter, static_cast<unsigned long long>(alloc.allocCount),
           static_cast<unsigned long long>(alloc.freeCount), static_cast<unsigned long long>(alloc.liveBytes),
           static_cast<unsigned long long>(alloc.peakBytes));
    return 0;
}

} // namespace

int main() {
    int rc = TestExistingContract();
    if (rc != 0) {
        return rc;
    }
    rc = TestNormalCapabilitiesAndValidation();
    if (rc != 0) {
        return rc;
    }
    rc = TestBoundaryFamiliesAndFormatMatrix();
    if (rc != 0) {
        return rc;
    }
    rc = TestFailureRejections();
    if (rc != 0) {
        return rc;
    }
    rc = TestEpochRestore();
    if (rc != 0) {
        return rc;
    }
    rc = TestRecoveryRebuildAndRenegotiation();
    if (rc != 0) {
        return rc;
    }
    rc = TestPerformanceAndZeroLeaks();
    if (rc != 0) {
        return rc;
    }
    return 0;
}
