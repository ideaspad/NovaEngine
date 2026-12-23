#include <utility>

#include "test_harness.hpp"

namespace nova::rhi::test {

namespace {

[[nodiscard]] Result<Unique<NullDevice>> MakeDevice(AllocatorContext allocator, size_t ringBytes = 8192) {
    DeviceDesc desc;
    desc.uploadRingBytes = ringBytes;
    return NullDevice::Create(allocator, desc);
}

// CPU-only contract fixture. No native API or platform surface is created.
class ProfileDevice final : public DeviceBase {
public:
    ProfileDevice(AllocatorContext allocator, BackendType backend, const DeviceDesc& desc) noexcept
        : DeviceBase(allocator, DeviceCaps{backend}, desc) {}
};

void DeviceFactoryProfiles(TestContext& context) {
    static_assert(static_cast<u8>(BackendType::WebGL2) == 2u && static_cast<u8>(BackendType::Vulkan) == 3u &&
                  static_cast<u8>(BackendType::D3D12) == 4u && static_cast<u8>(BackendType::Metal) == 5u);
    using Profile = GraphicsProfile;
    NOVA_CHECK(context, ResolveGraphicsProfile("web", "WebGL2") == Profile::WebWebGL2);
    NOVA_CHECK(context, ResolveGraphicsProfile("android", "GLES3") == Profile::AndroidGLES3);
    NOVA_CHECK(context, ResolveGraphicsProfile("android", "Vulkan") == Profile::AndroidVulkan);
    NOVA_CHECK(context, ResolveGraphicsProfile("windows", "D3D12") == Profile::WindowsD3D12);
    NOVA_CHECK(context, ResolveGraphicsProfile("ios", "Metal") == Profile::IosMetal);
    NOVA_CHECK(context, ResolveGraphicsProfile("windows", "Vulkan") == Profile::Invalid);
    NOVA_CHECK(context, ResolveGraphicsProfile("android", "") == Profile::Invalid);
    NOVA_CHECK(context, ResolveGraphicsProfile("web", "GLES3") == Profile::Invalid);
    NOVA_CHECK(context, ResolveGraphicsProfile("ios", "metal") == Profile::Invalid);
    NOVA_CHECK(context, ResolveGraphicsProfile("ios", StringView("Metal\0", 6)) == Profile::Invalid);
    NOVA_CHECK(context, GraphicsBackend(Profile::AndroidGLES3) == GraphicsBackend(Profile::WebWebGL2));
    NOVA_CHECK(context, GraphicsBackend(static_cast<Profile>(255u)) == BackendType::Auto);

    TestAllocator allocator;
    u32 calls = 0;
    BackendType actual = BackendType::WebGL2;
    auto create = [&allocator, &calls, &actual](const DeviceDesc& desc) noexcept -> Result<Unique<ProfileDevice>> {
        ++calls;
        return MakeUnique<ProfileDevice>(allocator.Context(), allocator.Context(), actual, desc);
    };
    DeviceDesc desc{};
    desc.uploadRingBytes = 8192;
    NOVA_CHECK(context, CreateGraphicsDevice<Profile::WebWebGL2>(Profile::WebWebGL2, desc, create).IsErr());
    desc.backend = BackendType::WebGL2;
    NOVA_CHECK(context, CreateGraphicsDevice<Profile::WebWebGL2>(Profile::AndroidGLES3, desc, create).IsErr());
    NOVA_CHECK(context, CreateGraphicsDevice<Profile::WebWebGL2>(Profile::Invalid, desc, create).IsErr());
    NOVA_CHECK(context, calls == 0u);
    RequirementReport report{};
    {
        auto result = CreateGraphicsDevice<Profile::AndroidGLES3>(Profile::AndroidGLES3, desc, create, &report);
        NOVA_CHECK(context, result.IsOk() && calls == 1u && report.satisfied);
    }
    actual = BackendType::Vulkan;
    NOVA_CHECK(context, CreateGraphicsDevice<Profile::AndroidGLES3>(Profile::AndroidGLES3, desc, create, &report)
                            .Code() == ErrorCode::UnsupportedPlatform);
    NOVA_CHECK(context, !report.satisfied && report.mismatch.backendMismatch && calls == 2u);
    desc.backend = BackendType::Vulkan;
    desc.requiredFeatures = Feature::RayTracing;
    NOVA_CHECK(context, CreateGraphicsDevice<Profile::AndroidVulkan>(Profile::AndroidVulkan, desc, create, &report)
                            .Code() == ErrorCode::UnsupportedPlatform);
    NOVA_CHECK(context, report.mismatch.missingFeatures == Feature::RayTracing && calls == 3u);
    NOVA_CHECK(context, allocator.ActiveBlocks() == 0u);
}

void Dev01PublicSurface(TestContext& context) {
    NOVA_CHECK(context, StringView(BackendTypeName(BackendType::Null)) == StringView("Null"));
    NOVA_CHECK(context, StringView(BackendTypeName(BackendType::Vulkan)) == StringView("Vulkan"));
    NOVA_CHECK(context, StringView(BackendTypeName(static_cast<BackendType>(200))) == StringView("Unknown"));
    NOVA_CHECK(context, StringView(DeviceTierName(DeviceTier::Tier0)) == StringView("Tier0"));
    NOVA_CHECK(context, StringView(DeviceTierName(DeviceTier::Tier3)) == StringView("Tier3"));
    NOVA_CHECK(context, StringView(FeatureName(Feature::Compute)) == StringView("Compute"));
    NOVA_CHECK(context, StringView(FeatureName(Feature::RayTracing)) == StringView("RayTracing"));
    const char* names[24] = {};
    const u32 count = AppendFeatureNames(Feature::Compute | Feature::RayTracing, names, 24);
    NOVA_CHECK(context, count == 2 && StringView(names[0]) == StringView("Compute") &&
                               StringView(names[1]) == StringView("RayTracing"));
    const char* small[1] = {};
    NOVA_CHECK(context, AppendFeatureNames(Feature::Compute | Feature::RayTracing, small, 1) == 1);
    NOVA_CHECK(context, static_cast<u32>(PipelineStage::AllCommands) != 0u);
    NOVA_CHECK(context, static_cast<u64>(AccessFlags::MemoryRead) != static_cast<u64>(AccessFlags::MemoryWrite));
    NOVA_CHECK(context, StringView(ResourceLayoutName(ResourceLayout::ShaderReadOnly)) ==
                               StringView("ShaderReadOnly"));
    NOVA_CHECK(context, StringView(ResourceKindName(ResourceKind::BindGroup)) == StringView("BindGroup"));
    NOVA_CHECK(context, sizeof(BufferHandle) == 8 && sizeof(SubmissionToken) == 16);
    const BufferHandle example = MakeHandle<BufferTag>(3, 5, 7);
    NOVA_CHECK(context, example.IsValid() && example.DeviceEpoch() == 3 && example.Index() == 5 &&
                               example.Generation() == 7);
}

void Dev02RequirementAdapter(TestContext& context) {
    TestAllocator allocator;
    {
    const DeviceCaps caps = NullDevice::NullCaps();
    DeviceRequirements requirements;
    requirements.backend = BackendType::Null;
    requirements.requiredFeatures = Feature::BaseVertexFirstInst;
    requirements.optionalFeatures = Feature::TextureCompressionBC;
    RequirementReport report = CheckDeviceRequirements(caps, requirements);
    NOVA_CHECK(context, report.satisfied);
    NOVA_CHECK(context, report.mismatch.missingFeatures == Feature::None);
    NOVA_CHECK(context, report.mismatch.missingOptionalFeatures == Feature::None);
    NOVA_CHECK(context, report.mismatch.failedLimitCount == 0);

    requirements.requiredFeatures = Feature::BaseVertexFirstInst | Feature::RayTracing;
    requirements.optionalFeatures = Feature::MeshShader;
    report = CheckDeviceRequirements(caps, requirements);
    NOVA_CHECK(context, !report.satisfied);
    NOVA_CHECK(context, HasFeature(report.mismatch.missingFeatures, Feature::RayTracing));
    NOVA_CHECK(context, HasFeature(report.mismatch.missingOptionalFeatures, Feature::MeshShader));
    String diagnostic(allocator.Context());
    NOVA_CHECK(context, FormatRequirementMismatch(report.mismatch, allocator.Context(), diagnostic).IsOk());
    NOVA_CHECK(context, diagnostic.View() == StringView(diagnostic.View()) && diagnostic.Size() > 10);
    {
        const char* requiredNames[8] = {};
        const u32 requiredCount = AppendFeatureNames(report.mismatch.missingFeatures, requiredNames, 8);
        NOVA_CHECK(context, requiredCount == 1 &&
                                   StringView(requiredNames[0]) == StringView("RayTracing"));
        NOVA_CHECK(context, diagnostic.View().StartsWith(StringView("missing required feature: ")));
    }
    String expected(allocator.Context());
    (void)expected.TryAssign(StringView("missing required feature: RayTracing; "));
    NOVA_CHECK(context, diagnostic.View().StartsWith(expected.View()));
    String optionalDiag(allocator.Context());
    (void)FormatRequirementMismatch(report.mismatch, allocator.Context(), optionalDiag);
    String optionalNeedle(allocator.Context());
    (void)optionalNeedle.TryAssign(StringView("missing optional feature: MeshShader; "));
    NOVA_CHECK(context, optionalDiag.View().EndsWith(StringView("missing optional feature: MeshShader; ")));

    // Backend and limit mismatches.
    DeviceRequirements backendRequirements;
    backendRequirements.backend = BackendType::Vulkan;
    report = CheckDeviceRequirements(caps, backendRequirements);
    NOVA_CHECK(context, !report.satisfied && report.mismatch.backendMismatch);
    NOVA_CHECK(context, report.mismatch.requestedBackend == BackendType::Vulkan &&
                               report.mismatch.actualBackend == BackendType::Null);
    DeviceRequirements limitRequirements;
    limitRequirements.requiredLimits.maxTextureDimension2D = 8192;
    limitRequirements.requiredLimits.maxBindGroups = 8;
    report = CheckDeviceRequirements(caps, limitRequirements);
    NOVA_CHECK(context, !report.satisfied && report.mismatch.failedLimitCount == 2);
    bool sawTextureLimit = false;
    bool sawBindGroupLimit = false;
    for (u32 i = 0; i < report.mismatch.failedLimitCount; ++i) {
        if (StringView(report.mismatch.failedLimitFields[i]) == StringView("maxTextureDimension2D")) {
            sawTextureLimit = report.mismatch.failedLimitRequested[i] == 8192 &&
                              report.mismatch.failedLimitActual[i] == 4096;
        }
        if (StringView(report.mismatch.failedLimitFields[i]) == StringView("maxBindGroups")) {
            sawBindGroupLimit = report.mismatch.failedLimitRequested[i] == 8 &&
                                report.mismatch.failedLimitActual[i] == 4;
        }
    }
    NOVA_CHECK(context, sawTextureLimit && sawBindGroupLimit);
    String limitDiag(allocator.Context());
    NOVA_CHECK(context, FormatRequirementMismatch(report.mismatch, allocator.Context(), limitDiag).IsOk());
    String limitNeedle(allocator.Context());
    (void)limitNeedle.TryAssign(
            StringView("limit maxTextureDimension2D requested 8192 actual 4096; "));
    NOVA_CHECK(context, limitDiag.View().StartsWith(limitNeedle.View()));

    // CreateDevice negotiation rejects unsatisfied requests with diagnostics.
    DeviceDesc request;
    request.uploadRingBytes = 1024;
    request.requiredFeatures = Feature::RayTracing;
    String createDiagnostic(allocator.Context());
    Result<Unique<NullDevice>> rejected =
            NullDevice::Create(allocator.Context(), request, &createDiagnostic);
    NOVA_CHECK(context, rejected.IsErr() && rejected.Code() == ErrorCode::UnsupportedPlatform);
    String rayNeedle(allocator.Context());
    (void)rayNeedle.TryAssign(StringView("missing required feature: RayTracing; "));
    NOVA_CHECK(context, createDiagnostic.View().StartsWith(rayNeedle.View()));
    DeviceDesc successful;
    successful.uploadRingBytes = 1024;
    successful.requiredFeatures = Feature::BaseVertexFirstInst;
    successful.optionalFeatures = Feature::MeshShader;
    String optionalCreateDiag(allocator.Context());
    Result<Unique<NullDevice>> accepted =
            NullDevice::Create(allocator.Context(), successful, &optionalCreateDiag);
    NOVA_CHECK(context, accepted.IsOk());
    if (accepted.IsOk()) {
        NOVA_CHECK(context, accepted.Value()->GetBackendType() == BackendType::Null);
        NOVA_CHECK(context, accepted.Value()->GetTier() == DeviceTier::Tier1);
        NOVA_CHECK(context, HasFeature(accepted.Value()->GetFeatures(), Feature::BaseVertexFirstInst));
        NOVA_CHECK(context, !HasFeature(accepted.Value()->GetFeatures(), Feature::RayTracing));
        accepted.Value().Reset();
    }
    }
    NOVA_CHECK(context, allocator.ActiveBlocks() == 0);
}

void Dev03FormatCapabilities(TestContext& context) {
    const FormatInfo rgba8 = GetFormatInfo(Format::RGBA8Unorm);
    NOVA_CHECK(context, rgba8.known && rgba8.blockWidth == 1 && rgba8.blockHeight == 1 &&
                               rgba8.bytesPerBlock == 4 && !rgba8.compressed && !rgba8.depth && !rgba8.stencil &&
                               !rgba8.srgb);
    const FormatCapabilities rgba8Caps = GetFormatCapabilities(Format::RGBA8Unorm);
    NOVA_CHECK(context, rgba8Caps.status == CapabilityStatus::Supported && rgba8Caps.sampled &&
                               rgba8Caps.linearFilter && rgba8Caps.renderAttachment && rgba8Caps.blendable &&
                               rgba8Caps.storage && rgba8Caps.copySrc && rgba8Caps.copyDst && !rgba8Caps.vertex &&
                               rgba8Caps.msaaSampleMask == 0x07u);
    const FormatInfo srgb = GetFormatInfo(Format::RGBA8Srgb);
    NOVA_CHECK(context, srgb.known && srgb.srgb && GetFormatCapabilities(Format::RGBA8Srgb).renderAttachment &&
                               !GetFormatCapabilities(Format::RGBA8Srgb).storage);
    const FormatInfo depth = GetFormatInfo(Format::D32Float);
    NOVA_CHECK(context, depth.known && depth.depth && !depth.stencil && depth.bytesPerBlock == 4);
    NOVA_CHECK(context, IsDepthFormat(Format::D32Float) && !IsColorFormat(Format::D32Float));
    NOVA_CHECK(context, IsStencilFormat(Format::D24UnormS8Uint) && IsDepthFormat(Format::D24UnormS8Uint));
    const FormatCapabilities depthCaps = GetFormatCapabilities(Format::D32Float);
    NOVA_CHECK(context, depthCaps.status == CapabilityStatus::Supported && depthCaps.sampled &&
                               depthCaps.renderAttachment && !depthCaps.blendable && depthCaps.msaaSampleMask == 0x07u);
    const FormatInfo bc1 = GetFormatInfo(Format::BC1RGBAUnorm);
    NOVA_CHECK(context, bc1.known && bc1.compressed && bc1.blockWidth == 4 && bc1.blockHeight == 4 &&
                               bc1.bytesPerBlock == 8);
    const FormatCapabilities bc1Tier1 = GetFormatCapabilities(Format::BC1RGBAUnorm, DeviceTier::Tier1);
    NOVA_CHECK(context, bc1Tier1.status == CapabilityStatus::Supported && bc1Tier1.sampled && bc1Tier1.linearFilter &&
                               !bc1Tier1.renderAttachment && !bc1Tier1.blendable && bc1Tier1.copySrc &&
                               bc1Tier1.copyDst && bc1Tier1.msaaSampleMask == 0x01u);
    const FormatCapabilities bc1Tier0 = GetFormatCapabilities(Format::BC1RGBAUnorm, DeviceTier::Tier0);
    NOVA_CHECK(context, bc1Tier0.status == CapabilityStatus::Unavailable && !bc1Tier0.sampled &&
                               !bc1Tier0.copySrc);
    const FormatCapabilities unknown = GetFormatCapabilities(static_cast<Format>(9999));
    NOVA_CHECK(context, unknown.status == CapabilityStatus::Unavailable && !unknown.sampled &&
                               !unknown.renderAttachment && !unknown.blendable && !unknown.storage &&
                               !unknown.copySrc && !unknown.copyDst && !unknown.linearFilter &&
                               unknown.msaaSampleMask == 0);
    const FormatInfo unknownInfo = GetFormatInfo(static_cast<Format>(9999));
    NOVA_CHECK(context, !unknownInfo.known && unknownInfo.bytesPerBlock == 0);
    NOVA_CHECK(context, !IsKnownFormat(Format::Undefined) && !IsKnownFormat(static_cast<Format>(9999)));
    NOVA_CHECK(context, IsKnownFormat(Format::RGBA16Float) && IsCompressedFormat(Format::BC7RGBAUnorm) &&
                               IsCompressedFormat(Format::ETC2RGBA8Unorm) &&
                               IsCompressedFormat(Format::ASTC4x4Unorm));
    NOVA_CHECK(context, StringView(FormatName(Format::BC7RGBAUnorm)) == StringView("BC7RGBAUnorm"));
    NOVA_CHECK(context, StringView(FormatName(static_cast<Format>(9999))) == StringView("Undefined"));
}

void Dev04CreateDeviceAndEmptyFrame(TestContext& context) {
    TestAllocator allocator;
    // All-or-nothing allocator rejection leaves no partial objects behind.
    {
        allocator.FailAll();
        DeviceDesc desc;
        desc.uploadRingBytes = 1024;
        Result<Unique<NullDevice>> rejected = NullDevice::Create(allocator.Context(), desc);
        NOVA_CHECK(context, rejected.IsErr() && rejected.Code() == ErrorCode::OutOfMemory);
        NOVA_CHECK(context, allocator.ActiveBlocks() == 0);
        allocator.AllowAll();
    }
    // Fail each allocation attempt in turn; every failure must reclaim everything.
    int failureCount = 0;
    int successCount = 0;
    for (uint64_t attempt = 1; attempt <= 64; ++attempt) {
        TestAllocator attemptAllocator;
        attemptAllocator.FailOnAttempt(attempt);
        DeviceDesc desc;
        desc.uploadRingBytes = 1024;
        Result<Unique<NullDevice>> result = NullDevice::Create(attemptAllocator.Context(), desc);
        if (result.IsOk()) {
            ++successCount;
            NOVA_CHECK(context, result.Value()->IsInitialized());
            result.Value().Reset();
            attemptAllocator.AllowAll();
            NOVA_CHECK(context, attemptAllocator.ActiveBlocks() == 0);
            break;
        }
        ++failureCount;
        attemptAllocator.AllowAll();
        NOVA_CHECK(context, attemptAllocator.ActiveBlocks() == 0);
    }
    NOVA_CHECK(context, failureCount > 0 && successCount == 1);

    {
        DeviceDesc desc;
        desc.uploadRingBytes = 2048;
        Result<Unique<NullDevice>> created = NullDevice::Create(allocator.Context(), desc);
        NOVA_CHECK(context, created.IsOk());
        if (created.IsErr()) {
            return;
        }
        Unique<NullDevice> device = std::move(created.Value());
        NOVA_CHECK(context, device->GetBackendType() == BackendType::Null);
        NOVA_CHECK(context, device->GetEpoch() != 0);
        NOVA_CHECK(context, device->GetLimits().maxBindGroups == 4);
        CommandEncoder encoder;
        CommandEncoderDescriptor encoderDesc;
        encoderDesc.arenaCapacityBytes = 1024;
        NOVA_CHECK(context, encoder.Initialize(*device, allocator.Context(), encoderDesc).IsOk());
        Result<CommandBuffer> finished = encoder.Finish();
        NOVA_CHECK(context, finished.IsOk() && finished.Value().IsSealed() && finished.Value().IsEmpty());
        if (finished.IsErr()) {
            return;
        }
        Result<SubmissionToken> submitted = device->Submit(finished.Value());
        NOVA_CHECK(context, submitted.IsOk());
        if (submitted.IsOk()) {
            NOVA_CHECK(context, submitted.Value().IsValid() && submitted.Value().value == 1 &&
                                       submitted.Value().epoch == device->GetEpoch());
            NOVA_CHECK(context, !device->IsComplete(submitted.Value()));
            NOVA_CHECK(context, device->WaitIdle().IsOk());
            NOVA_CHECK(context, device->IsComplete(submitted.Value()));
        }
        NOVA_CHECK(context, device->Stats().submissionsSucceeded == 1);
        NOVA_CHECK(context, device->Stats().commandsEncoded == 0);
        NOVA_CHECK(context, device->LiveBufferCount() == 0);
    }
    NOVA_CHECK(context, allocator.ActiveBlocks() == 0);
}

void Dev05GenerationalHandlesAndRebuild(TestContext& context) {
    TestAllocator allocator;
    {
        auto createdA = MakeDevice(allocator.Context());
        NOVA_CHECK(context, createdA.IsOk());
        if (createdA.IsErr()) {
            return;
        }
        Unique<NullDevice> deviceA = std::move(createdA.Value());
        const u32 epochA = deviceA->GetEpoch();
        BufferDesc desc;
        desc.usage = BufferUsage::Vertex | BufferUsage::CopyDst;
        desc.size = 64;
        const Result<BufferHandle> bufferA = deviceA->CreateBuffer(desc);
        const Result<BufferHandle> bufferB = deviceA->CreateBuffer(desc);
        NOVA_CHECK(context, bufferA.IsOk() && bufferB.IsOk());
        if (bufferA.IsErr() || bufferB.IsErr()) {
            return;
        }
        const BufferHandle handleA = bufferA.Value();
        const BufferHandle handleB = bufferB.Value();
        NOVA_CHECK(context, handleA.IsValid() && handleB.IsValid());
        NOVA_CHECK(context, handleA.DeviceEpoch() == epochA && handleB.DeviceEpoch() == epochA);
        NOVA_CHECK(context, handleA.Index() != handleB.Index());
        NOVA_CHECK(context, handleA.Generation() == 1 && handleB.Generation() == 1);
        NOVA_CHECK(context, deviceA->GetBufferDesc(handleA).IsOk());
        NOVA_CHECK(context, deviceA->DestroyBuffer(handleA).IsOk());
        const ErrorCode staleError = deviceA->GetBufferDesc(handleA).Code();
        NOVA_CHECK(context, staleError == ErrorCode::InvalidHandle);
        NOVA_CHECK(context, deviceA->DestroyBuffer(handleA).IsErr());
        const Result<BufferHandle> reused = deviceA->CreateBuffer(desc);
        NOVA_CHECK(context, reused.IsOk());
        if (reused.IsOk()) {
            NOVA_CHECK(context, reused.Value().Index() == handleA.Index() &&
                                       reused.Value().Generation() == handleA.Generation() + 1);
            NOVA_CHECK(context, deviceA->GetBufferDesc(reused.Value()).IsOk());
            NOVA_CHECK(context, deviceA->GetBufferDesc(handleA).Code() == ErrorCode::InvalidHandle);
        }
        NOVA_CHECK(context, deviceA->GetBufferDesc(BufferHandle()).Code() == ErrorCode::InvalidHandle);
        const BufferHandle forged = MakeHandle<BufferTag>(epochA, handleB.Index(), handleB.Generation() + 7);
        NOVA_CHECK(context, deviceA->GetBufferDesc(forged).Code() == ErrorCode::InvalidHandle);

        auto createdB = MakeDevice(allocator.Context());
        NOVA_CHECK(context, createdB.IsOk());
        if (createdB.IsErr()) {
            return;
        }
        Unique<NullDevice> deviceB = std::move(createdB.Value());
        const u32 epochB = deviceB->GetEpoch();
        NOVA_CHECK(context, epochB != epochA);
        const Result<BufferHandle> bufferInB = deviceB->CreateBuffer(desc);
        NOVA_CHECK(context, bufferInB.IsOk());
        if (bufferInB.IsOk()) {
            NOVA_CHECK(context, bufferInB.Value().DeviceEpoch() == epochB);
            NOVA_CHECK(context, bufferInB.Value().DeviceEpoch() != handleB.DeviceEpoch());
            NOVA_CHECK(context, deviceB->GetBufferDesc(bufferB.Value()).Code() == ErrorCode::CrossContext);
            NOVA_CHECK(context, deviceA->GetBufferDesc(bufferInB.Value()).Code() == ErrorCode::CrossContext);
            NOVA_CHECK(context, deviceB->DestroyBuffer(bufferInB.Value()).IsOk());
        }
        TextureDesc textureDesc = ColorTextureDesc(16, 16, Format::RGBA8Unorm);
        const Result<TextureHandle> texture = deviceA->CreateTexture(textureDesc);
        NOVA_CHECK(context, texture.IsOk() && texture.Value().DeviceEpoch() == epochA);
        if (texture.IsOk()) {
            NOVA_CHECK(context, deviceA->GetTextureDesc(texture.Value()).IsOk());
            NOVA_CHECK(context, deviceB->GetTextureDesc(texture.Value()).Code() == ErrorCode::CrossContext);
        }
    }
    NOVA_CHECK(context, allocator.ActiveBlocks() == 0);
}

void Dev06ReleaseOwner(TestContext& context) {
    TestAllocator allocator;
    {
        auto created = MakeDevice(allocator.Context());
        NOVA_CHECK(context, created.IsOk());
        if (created.IsErr()) {
            return;
        }
        Unique<NullDevice> device = std::move(created.Value());
        BufferDesc desc;
        desc.usage = BufferUsage::Vertex | BufferUsage::CopyDst;
        desc.size = 32;
        const Result<BufferHandle> first = device->CreateBuffer(desc);
        const Result<BufferHandle> second = device->CreateBuffer(desc);
        NOVA_CHECK(context, first.IsOk() && second.IsOk());
        if (first.IsErr() || second.IsErr()) {
            return;
        }
        DeviceReleaseOwner owner;
        NOVA_CHECK(context, owner.Initialize(*device, 7, allocator.Context()).IsOk());
        NOVA_CHECK(context, owner.OwnerThreadId() == 7);
        NOVA_CHECK(context, owner.Track(ResourceKind::Buffer, first.Value().value).IsOk());
        NOVA_CHECK(context, owner.Track(ResourceKind::Buffer, first.Value().value).IsErr());
        NOVA_CHECK(context, owner.CpuRefCount(ResourceKind::Buffer, first.Value().value) == 1);
        NOVA_CHECK(context, owner.Retain(ResourceKind::Buffer, first.Value().value).IsOk());
        NOVA_CHECK(context, owner.CpuRefCount(ResourceKind::Buffer, first.Value().value) == 2);
        NOVA_CHECK(context, owner.Release(ResourceKind::Buffer, first.Value().value, 9) ==
                                   ReleaseDisposition::Retained);
        NOVA_CHECK(context, owner.Release(ResourceKind::Buffer, first.Value().value, 9) ==
                                   ReleaseDisposition::DeferredToOwnerThread);
        NOVA_CHECK(context, owner.PendingCrossThreadReleases() == 1 && owner.TransferredCount() == 1);
        NOVA_CHECK(context, device->GetBufferDesc(first.Value()).IsOk());
        NOVA_CHECK(context, owner.FlushOwnerThread(9) == 0);
        NOVA_CHECK(context, owner.PendingCrossThreadReleases() == 1);
        NOVA_CHECK(context, owner.FlushOwnerThread(7) == 1);
        NOVA_CHECK(context, owner.PendingCrossThreadReleases() == 0 && owner.ReturnedCount() == 1);
        NOVA_CHECK(context, device->GetBufferDesc(first.Value()).Code() == ErrorCode::InvalidHandle);
        NOVA_CHECK(context, owner.Release(ResourceKind::Buffer, first.Value().value, 7) ==
                                   ReleaseDisposition::Invalid);

        NOVA_CHECK(context, owner.Track(ResourceKind::Buffer, second.Value().value).IsOk());
        NOVA_CHECK(context, owner.Release(ResourceKind::Buffer, second.Value().value, 7) ==
                                   ReleaseDisposition::ReturnedToDevice);
        NOVA_CHECK(context, device->GetBufferDesc(second.Value()).Code() == ErrorCode::InvalidHandle);
        NOVA_CHECK(context, owner.ReturnedCount() == 2 && owner.CpuRefCount(ResourceKind::Buffer,
                                                                             second.Value().value) == 0);
        NOVA_CHECK(context, owner.Track(ResourceKind::Buffer, 0).IsErr());
        NOVA_CHECK(context, owner.Retain(ResourceKind::Buffer, 12345).IsErr());
        DeviceReleaseOwner invalidOwner;
        NOVA_CHECK(context, invalidOwner.Initialize(*device, 0, allocator.Context()).IsErr());
    }
    NOVA_CHECK(context, allocator.ActiveBlocks() == 0);
}

enum class ChainBlocker { OneSlot, MissingLastSlot, ExactFit, ExternalView, BoundView };

void ExerciseSwapchainRetirement(TestContext& context, AllocatorContext allocator, bool destroy, ChainBlocker blocker) {
    NullSurface surface(Extent2D{80, 60}, Format::RGBA8Unorm);
    auto made = MakeDevice(allocator);
    NOVA_CHECK(context, made.IsOk());
    if (!made) return;
    auto& device = *made.Value();
    SwapchainDesc desc{};
    desc.surface = &surface;
    desc.imageCount = 2;
    desc.format = Format::RGBA8Unorm;
    const auto created = device.CreateSwapchain(desc);
    NOVA_CHECK(context, created.IsOk());
    if (!created) return;
    const SwapchainHandle swap = created.Value();
    const auto retire = [&]() {
        return destroy ? device.DestroySwapchain(swap) : device.ReconfigureSwapchain(swap, 90, 70);
    };
    CommandEncoder encoder;
    CommandEncoderDescriptor encoderDesc{};
    encoderDesc.arenaCapacityBytes = 1024;
    const auto initialized = encoder.Initialize(device, allocator, encoderDesc);
    NOVA_CHECK(context, initialized.IsOk());
    if (!initialized) return;
    auto commands = encoder.Finish();
    NOVA_CHECK(context, commands.IsOk());
    if (!commands) return;
    const auto first = device.Submit(commands.Value());
    NOVA_CHECK(context, first.IsOk());
    if (!first) return;
    SwapchainImage images[2]{};
    for (auto& image : images) {
        const auto next = device.AcquireNextImage(swap);
        NOVA_CHECK(context, next.IsOk());
        if (!next) return;
        image = next.Value();
        NOVA_CHECK(context, device.RetireOffscreenTexture(image.texture, image.view).Code() == ErrorCode::InvalidArgument);
        NOVA_CHECK(context, device.RetireTexture(image.texture, image.view).Code() == ErrorCode::InvalidArgument);
        NOVA_CHECK(context, device.Present(swap, image, first.Value()).IsOk());
    }

    TextureViewHandle extra{};
    BindGroupLayoutHandle layout{};
    BindGroupHandle group{};
    const size_t needed = destroy ? 5u : 4u;
    const bool referenced = blocker == ChainBlocker::ExternalView || blocker == ChainBlocker::BoundView;
    if (blocker == ChainBlocker::ExternalView) {
        const auto view = device.CreateTextureView(images[1].texture, {});
        NOVA_CHECK(context, view.IsOk());
        if (!view) return;
        extra = view.Value();
    } else if (blocker == ChainBlocker::BoundView) {
        BindingLayoutEntry binding{};
        binding.type = BindingType::SampledTexture;
        binding.visibility = ShaderStage::Fragment;
        BindGroupLayoutDesc layoutDesc{};
        layoutDesc.entries = {&binding, 1};
        const auto createdLayout = device.CreateBindGroupLayout(layoutDesc);
        NOVA_CHECK(context, createdLayout.IsOk());
        if (!createdLayout) return;
        layout = createdLayout.Value();
        BindGroupEntry entry{};
        entry.resource = BindGroupResource::FromTextureView(images[1].view);
        BindGroupDesc bind{};
        bind.layout = layout;
        bind.entries = {&entry, 1};
        const auto createdGroup = device.CreateBindGroup(bind);
        NOVA_CHECK(context, createdGroup.IsOk());
        if (!createdGroup) return;
        group = createdGroup.Value();
    } else {
        const size_t leave = blocker == ChainBlocker::OneSlot ? 1u :
                             blocker == ChainBlocker::ExactFit ? needed : needed - 1u;
        const size_t capacity = device.GetDeferredDeletionQueue().Capacity();
        NOVA_CHECK(context, capacity >= needed);
        if (capacity < needed) return;
        BufferDesc buffer{};
        buffer.usage = BufferUsage::CopyDst;
        buffer.size = 32;
        for (size_t i = 0; i < capacity - leave; ++i) {
            const auto item = device.CreateBuffer(buffer);
            if (!item || !device.DestroyBuffer(item.Value())) {
                NOVA_CHECK(context, false);
                return;
            }
        }
        NOVA_CHECK(context, device.PendingDeferredCount() == capacity - leave);
    }
    const auto second = device.Submit(commands.Value());
    NOVA_CHECK(context, second.IsOk());
    if (!second) return;
    NOVA_CHECK(context, !device.IsComplete(first.Value()) && second.Value().value > first.Value().value);
    const size_t before = device.PendingDeferredCount();
    const auto result = retire();
    if (blocker == ChainBlocker::ExactFit) {
        NOVA_CHECK(context, result.IsOk());
        NOVA_CHECK(context, device.PendingDeferredCount() == before + needed);
        device.CompleteSubmissionsUpTo(first.Value().value);
    } else {
        NOVA_CHECK(context, result.Code() == (referenced ? ErrorCode::InvalidState : ErrorCode::OutOfCapacity));
        NOVA_CHECK(context, device.PendingDeferredCount() == before);
        NOVA_CHECK(context, device.LiveSwapchainCount() == 1 && device.LiveTextureCount() == 2 &&
                            device.LiveTextureViewCount() == (extra.IsValid() ? 3u : 2u));
        for (const auto& image : images) {
            NOVA_CHECK(context, device.GetTextureDesc(image.texture).IsOk());
            NOVA_CHECK(context, device.GetTextureViewDesc(image.view).IsOk());
        }
        device.CompleteSubmissionsUpTo(first.Value().value);
        if (extra.IsValid()) NOVA_CHECK(context, device.DestroyTextureView(extra).IsOk());
        if (group.IsValid()) {
            NOVA_CHECK(context, device.DestroyBindGroup(group).IsOk());
            NOVA_CHECK(context, device.DestroyBindGroupLayout(layout).IsOk());
        }
        const size_t pending = device.PendingDeferredCount();
        NOVA_CHECK(context, retire().IsOk());
        NOVA_CHECK(context, device.PendingDeferredCount() == pending + needed);
    }
    NOVA_CHECK(context, !device.IsComplete(second.Value()) && device.PendingDeferredCount() >= needed);
    for (const auto& image : images) {
        NOVA_CHECK(context, device.GetTextureDesc(image.texture).IsErr());
        NOVA_CHECK(context, device.GetTextureViewDesc(image.view).IsErr());
    }
    device.CompleteAllSubmissions();
    NOVA_CHECK(context, device.PendingDeferredCount() == 0);
    if (!destroy) {
        NOVA_CHECK(context, device.LiveTextureCount() == 2 && device.LiveTextureViewCount() == 2);
        NOVA_CHECK(context, device.DestroySwapchain(swap).IsOk());
    }
    NOVA_CHECK(context, device.LiveSwapchainCount() == 0 && device.LiveTextureCount() == 0 &&
                        device.LiveTextureViewCount() == 0);
}

void SwapchainRetirementAtomicity(TestContext& context) {
    TestAllocator allocator;
    constexpr ChainBlocker blockers[] = {ChainBlocker::OneSlot, ChainBlocker::MissingLastSlot,
                                         ChainBlocker::ExactFit, ChainBlocker::ExternalView, ChainBlocker::BoundView};
    for (auto blocker : blockers) {
        ExerciseSwapchainRetirement(context, allocator.Context(), false, blocker);
        ExerciseSwapchainRetirement(context, allocator.Context(), true, blocker);
        NOVA_CHECK(context, allocator.ActiveBlocks() == 0);
    }
}

void SurfaceLifecycleAndLoss(TestContext& context) {
    TestAllocator allocator;
    {
        auto created = MakeDevice(allocator.Context());
        NOVA_CHECK(context, created.IsOk());
        if (created.IsErr()) {
            return;
        }
        Unique<NullDevice> device = std::move(created.Value());
        NullSurface surface(Extent2D{800, 600}, Format::BGRA8Unorm);
        SwapchainDesc swapDesc;
        swapDesc.surface = &surface;
        swapDesc.imageCount = 2;
        swapDesc.format = Format::BGRA8Unorm;
        swapDesc.width = 800;
        swapDesc.height = 600;
        const Result<SwapchainHandle> swapchain = device->CreateSwapchain(swapDesc);
        NOVA_CHECK(context, swapchain.IsOk());
        if (swapchain.IsErr()) {
            return;
        }
        const SwapchainHandle swap = swapchain.Value();
        const Result<SwapchainImage> image0 = device->AcquireNextImage(swap);
        NOVA_CHECK(context, image0.IsOk() && image0.Value().valid && image0.Value().imageIndex == 0 &&
                                   image0.Value().epoch == device->GetEpoch());
        NOVA_CHECK(context, device->AcquireNextImage(swap).Code() == ErrorCode::InvalidState);
        CommandEncoder encoder;
        CommandEncoderDescriptor encoderDesc;
        encoderDesc.arenaCapacityBytes = 1024;
        NOVA_CHECK(context, encoder.Initialize(*device, allocator.Context(), encoderDesc).IsOk());
        Result<CommandBuffer> command = encoder.Finish();
        NOVA_CHECK(context, command.IsOk());
        const Result<SubmissionToken> token1 = device->Submit(command.Value());
        NOVA_CHECK(context, token1.IsOk());
        NOVA_CHECK(context, device->Present(swap, image0.Value(), token1.Value()).IsOk());
        NOVA_CHECK(context, device->Present(swap, image0.Value(), token1.Value()).Code() ==
                                   ErrorCode::InvalidState);
        const Result<SwapchainImage> image1 = device->AcquireNextImage(swap);
        NOVA_CHECK(context, image1.IsOk() && image1.Value().imageIndex == 1);
        NOVA_CHECK(context, device->Present(swap, image1.Value(), SubmissionToken{999, device->GetEpoch()}).Code() ==
                                   ErrorCode::InvalidArgument);
        NOVA_CHECK(context, device->Present(swap, image1.Value(), token1.Value()).IsOk());
        NOVA_CHECK(context, device->Stats().swapchainPresents == 2);

        // SurfaceLost propagates without corrupting live resource handles.
        BufferDesc bufferDesc;
        bufferDesc.usage = BufferUsage::Vertex | BufferUsage::CopyDst;
        bufferDesc.size = 32;
        const Result<BufferHandle> liveBuffer = device->CreateBuffer(bufferDesc);
        NOVA_CHECK(context, liveBuffer.IsOk());
        surface.SetLost();
        NOVA_CHECK(context, device->AcquireNextImage(swap).Code() == ErrorCode::SurfaceLost);
        NOVA_CHECK(context, device->Present(swap, image0.Value(), token1.Value()).Code() ==
                                   ErrorCode::SurfaceLost);
        NOVA_CHECK(context, device->CreateSwapchain(swapDesc).Code() == ErrorCode::SurfaceLost);
        if (liveBuffer.IsOk()) {
            NOVA_CHECK(context, device->GetBufferDesc(liveBuffer.Value()).IsOk());
            NOVA_CHECK(context, device->DestroyBuffer(liveBuffer.Value()).IsOk());
        }
        surface.Recover();
        const Result<SwapchainImage> recovered = device->AcquireNextImage(swap);
        NOVA_CHECK(context, recovered.IsOk());
        if (recovered.IsOk()) {
            CommandEncoder encoder2;
            NOVA_CHECK(context, encoder2.Initialize(*device, allocator.Context(), encoderDesc).IsOk());
            Result<CommandBuffer> empty2 = encoder2.Finish();
            const Result<SubmissionToken> token2 = device->Submit(empty2.Value());
            NOVA_CHECK(context, token2.IsOk());
            NOVA_CHECK(context, device->Present(swap, recovered.Value(), token2.Value()).IsOk());
        }
        // Reconfigure creates new extent attachments and retires old ones.
        const SwapchainImage oldImage = image0.Value();
        const Result<NormalizedTextureDesc> oldDesc = device->GetTextureDesc(oldImage.texture);
        NOVA_CHECK(context, oldDesc.IsOk());
        surface.SetExtent(1024, 768);
        NOVA_CHECK(context, device->AcquireNextImage(swap).Code() == ErrorCode::InvalidState);
        NOVA_CHECK(context, device->ReconfigureSwapchain(swap, 1024, 768).IsOk());
        NOVA_CHECK(context, device->GetTextureDesc(oldImage.texture).Code() == ErrorCode::InvalidHandle);
        const Result<SwapchainImage> resizedImage = device->AcquireNextImage(swap);
        NOVA_CHECK(context, resizedImage.IsOk());
        if (resizedImage.IsOk()) {
            const Result<NormalizedTextureDesc> resizedDesc = device->GetTextureDesc(resizedImage.Value().texture);
            NOVA_CHECK(context, resizedDesc.IsOk() && resizedDesc.Value().extent.width == 1024 &&
                                       resizedDesc.Value().extent.height == 768);
            CommandEncoder encoder3;
            NOVA_CHECK(context, encoder3.Initialize(*device, allocator.Context(), encoderDesc).IsOk());
            Result<CommandBuffer> empty3 = encoder3.Finish();
            const Result<SubmissionToken> token3 = device->Submit(empty3.Value());
            NOVA_CHECK(context, token3.IsOk());
            NOVA_CHECK(context, device->Present(swap, resizedImage.Value(), token3.Value()).IsOk());
        }
        NOVA_CHECK(context, device->DestroySwapchain(swap).IsOk());
        NOVA_CHECK(context, device->AcquireNextImage(swap).Code() == ErrorCode::InvalidHandle);
        NOVA_CHECK(context, device->DestroySwapchain(swap).IsErr());

        // DeviceLost propagates and old device handles are rejected cross-device.
        const Result<BufferHandle> lostHandle = device->CreateBuffer(bufferDesc);
        NOVA_CHECK(context, lostHandle.IsOk());
        CommandEncoder lostEncoder;
        NOVA_CHECK(context, lostEncoder.Initialize(*device, allocator.Context(), encoderDesc).IsOk());
        Result<CommandBuffer> lostCommand = lostEncoder.Finish();
        NOVA_CHECK(context, lostCommand.IsOk());
        const u32 oldEpoch = device->GetEpoch();
        device->SimulateDeviceLost(ErrorCode::DeviceLost);
        NOVA_CHECK(context, device->IsLost() && device->LostReason() == ErrorCode::DeviceLost);
        NOVA_CHECK(context, device->CreateBuffer(bufferDesc).Code() == ErrorCode::DeviceLost);
        NOVA_CHECK(context, device->Submit(lostCommand.Value()).Code() == ErrorCode::DeviceLost);
        if (lostHandle.IsOk()) {
            NOVA_CHECK(context, device->DestroyBuffer(lostHandle.Value()).Code() == ErrorCode::DeviceLost);
            NOVA_CHECK(context, device->GetBufferDesc(lostHandle.Value()).IsOk());
        }
        NOVA_CHECK(context, device->GetEpoch() == oldEpoch);
        auto createdNew = MakeDevice(allocator.Context());
        if (createdNew.IsOk() && lostHandle.IsOk()) {
            NOVA_CHECK(context, createdNew.Value()->GetEpoch() != oldEpoch);
            NOVA_CHECK(context, createdNew.Value()->GetBufferDesc(lostHandle.Value()).Code() ==
                                       ErrorCode::CrossContext);
            createdNew.Value().Reset();
        }
        device->CompleteAllSubmissions();
    }
    NOVA_CHECK(context, allocator.ActiveBlocks() == 0);
}

void BackendIndexLayoutAndLifecycle(TestContext& context) {
    struct StandardPayload {
        u64 tag = 0;
        u32 nativeId = 0;
        bool active = false;
    };
    struct alignas(16) OverAlignedPayload {
        u64 lo = 0;
        u64 hi = 0;
    };

    using StdTable = BackendObjectTable<BufferTag, StandardPayload>;
    using AlignedTable = BackendObjectTable<TextureTag, OverAlignedPayload>;

    static_assert(std::is_standard_layout_v<StdTable::LiveSlot>);
    static_assert(std::is_standard_layout_v<StdTable::RetiredBucket>);
    static_assert(std::is_standard_layout_v<AlignedTable::LiveSlot>);
    static_assert(std::is_standard_layout_v<AlignedTable::RetiredBucket>);
    static_assert(offsetof(StdTable::LiveSlot, object) == sizeof(detail::BackendLiveSlotHeader));
    static_assert(offsetof(StdTable::RetiredBucket, object) == sizeof(detail::BackendRetiredBucketHeader));
    static_assert(offsetof(AlignedTable::LiveSlot, object) >= sizeof(detail::BackendLiveSlotHeader));
    static_assert(offsetof(AlignedTable::LiveSlot, object) % alignof(OverAlignedPayload) == 0u);
    static_assert(offsetof(AlignedTable::RetiredBucket, object) >= sizeof(detail::BackendRetiredBucketHeader));
    static_assert(offsetof(AlignedTable::RetiredBucket, object) % alignof(OverAlignedPayload) == 0u);

    TestAllocator allocator;
    {
        StdTable table;
        const BufferHandle h0Gen1 = MakeHandle<BufferTag>(1u, 0u, 1u);
        const BufferHandle h0GenMax = MakeHandle<BufferTag>(1u, 0u, kHandleGenerationMask);
        const BufferHandle h1Gen1 = MakeHandle<BufferTag>(1u, 1u, 1u);
        const BufferHandle hCapOob = MakeHandle<BufferTag>(1u, 2u, 1u);
        const BufferHandle hWrongEpoch = MakeHandle<BufferTag>(2u, 0u, 1u);

        // Failure: uninitialized table rejects operations cleanly.
        NOVA_CHECK(context, table.Insert(h0Gen1, 10u, StandardPayload{1u, 100u, true}).Code() == ErrorCode::InvalidState);
        NOVA_CHECK(context, table.Find(h0Gen1) == nullptr);
        NOVA_CHECK(context, table.DetachToRetired(h0Gen1, 10u).Code() == ErrorCode::InvalidState);

        // Normal: initialize with tight capacity (max 2 live slots, max 2 retired buckets).
        NOVA_CHECK(context, table.Initialize(allocator.Context(), 1u, 1u, 2u, 2u).IsOk());
        NOVA_CHECK(context, table.Epoch() == 1u && table.MaxSlotCapacity() == 2u && table.RetiredCapacity() == 2u);

        // Failure: invalid handle/backendId & cross-epoch rejected.
        NOVA_CHECK(context, table.Insert(BufferHandle{}, 10u, StandardPayload{}).Code() == ErrorCode::InvalidHandle);
        NOVA_CHECK(context, table.Insert(h0Gen1, 0u, StandardPayload{}).Code() == ErrorCode::InvalidHandle);
        NOVA_CHECK(context, table.Insert(hWrongEpoch, 10u, StandardPayload{}).Code() == ErrorCode::CrossContext);

        // Boundary: slot index at capacity limit rejected.
        NOVA_CHECK(context, table.Insert(hCapOob, 99u, StandardPayload{}).Code() == ErrorCode::OutOfCapacity);

        // Normal: insert, O(1) lookup, and LiveSlots() direct header/object access.
        NOVA_CHECK(context, table.Insert(h0GenMax, 11u, StandardPayload{0xA1u, 7u, true}).IsOk());
        NOVA_CHECK(context, table.Insert(h0GenMax, 12u, StandardPayload{}).Code() == ErrorCode::AlreadyExists);
        NOVA_CHECK(context, table.Insert(h1Gen1, 22u, StandardPayload{0xB2u, 8u, true}).IsOk());
        NOVA_CHECK(context, table.LiveCount() == 2u);
        const StandardPayload* found0 = table.Find(h0GenMax);
        NOVA_CHECK(context, found0 != nullptr && found0->tag == 0xA1u && found0->nativeId == 7u && found0->active);
        NOVA_CHECK(context, table.Find(h0Gen1) == nullptr); // stale/mismatched generation rejected

        u32 liveVisited = 0;
        for (const auto& s : table.LiveSlots()) {
            if (s.occupied) {
                ++liveVisited;
                NOVA_CHECK(context, s.object.active);
            }
        }
        NOVA_CHECK(context, liveVisited == 2u);

        // Boundary + Normal: retire slot 0 at max generation (zero heap allocations) and wrap to gen 1.
        const uint64_t allocAttemptsBeforeRetire = allocator.Attempts();
        NOVA_CHECK(context, table.DetachToRetired(h0GenMax, 999u).Code() == ErrorCode::InvalidHandle);
        NOVA_CHECK(context, table.DetachToRetired(h0GenMax, 11u).IsOk());
        NOVA_CHECK(context, allocator.Attempts() == allocAttemptsBeforeRetire);
        NOVA_CHECK(context, table.LiveCount() == 1u && table.RetiredCount() == 1u);
        NOVA_CHECK(context, table.Find(h0GenMax) == nullptr);

        NOVA_CHECK(context, table.Insert(h0Gen1, 33u, StandardPayload{0xC3u, 9u, true}).IsOk());
        NOVA_CHECK(context, table.Find(h0GenMax) == nullptr);
        const StandardPayload* wrapped = table.Find(h0Gen1);
        NOVA_CHECK(context, wrapped != nullptr && wrapped->tag == 0xC3u && wrapped->nativeId == 9u);

        // RetiredBuckets() direct header/object access + retired capacity boundary.
        u32 retiredVisited = 0;
        for (const auto& b : table.RetiredBuckets()) {
            if (b.occupied) {
                ++retiredVisited;
                NOVA_CHECK(context, b.backendId == 11u && b.object.tag == 0xA1u && b.object.nativeId == 7u);
            }
        }
        NOVA_CHECK(context, retiredVisited == 1u);
        NOVA_CHECK(context, table.DetachToRetired(h1Gen1, 22u).IsOk());
        NOVA_CHECK(context, table.RetiredCount() == 2u);
        NOVA_CHECK(context, table.DetachToRetired(h0Gen1, 33u).Code() == ErrorCode::OutOfCapacity);

        // Take retired once; double Take fails cleanly; live wrapped slot untouched.
        StandardPayload taken{};
        NOVA_CHECK(context, table.Take(h0GenMax, 11u, taken) && taken.tag == 0xA1u && taken.nativeId == 7u);
        NOVA_CHECK(context, !table.Take(h0GenMax, 11u, taken));
        NOVA_CHECK(context, table.RetiredCount() == 1u && table.LiveCount() == 1u);
        NOVA_CHECK(context, table.Find(h0Gen1) != nullptr && table.Find(h0Gen1)->nativeId == 9u);

        // Recovery: ResetForNewEpoch invalidates old-epoch handles and allows clean rebind.
        table.ResetForNewEpoch(2u);
        NOVA_CHECK(context, table.Epoch() == 2u && table.LiveCount() == 0u && table.RetiredCount() == 0u);
        NOVA_CHECK(context, table.Find(h0Gen1) == nullptr);
        NOVA_CHECK(context, table.Insert(h0Gen1, 44u, StandardPayload{}).Code() == ErrorCode::CrossContext);
        NOVA_CHECK(context, table.Insert(hWrongEpoch, 55u, StandardPayload{0xD4u, 10u, true}).IsOk());
        StandardPayload immediate{};
        NOVA_CHECK(context, table.TakeImmediate(hWrongEpoch, 55u, immediate) && immediate.nativeId == 10u);
        NOVA_CHECK(context, table.LiveCount() == 0u);

        // Boundary: over-aligned payload (alignas(16)) preserves alignment and exact object values.
        AlignedTable alignedTable;
        NOVA_CHECK(context, alignedTable.Initialize(allocator.Context(), 2u, 3u, 4u, 4u).IsOk());
        const TextureHandle t0 = MakeHandle<TextureTag>(3u, 0u, 1u);
        NOVA_CHECK(context, alignedTable.Insert(t0, 77u, OverAlignedPayload{0x1122334455667788ull, 0x99AABBCCDDEEFF00ull})
                                    .IsOk());
        const OverAlignedPayload* alignedPtr = alignedTable.Find(t0);
        NOVA_CHECK(context, alignedPtr != nullptr &&
                                   (reinterpret_cast<uintptr_t>(alignedPtr) % alignof(OverAlignedPayload)) == 0u &&
                                   alignedPtr->lo == 0x1122334455667788ull &&
                                   alignedPtr->hi == 0x99AABBCCDDEEFF00ull);
        NOVA_CHECK(context, alignedTable.DetachToRetired(t0, 77u).IsOk());
        OverAlignedPayload alignedOut{};
        NOVA_CHECK(context, alignedTable.TakeRetired(77u, alignedOut) &&
                                   alignedOut.lo == 0x1122334455667788ull &&
                                   alignedOut.hi == 0x99AABBCCDDEEFF00ull);

        const auto emptySlot = [](const AlignedTable::LiveSlot& slot) {
            return !slot.occupied && slot.generation == 0u && slot.handleRaw == 0u && slot.backendId == 0u &&
                   slot.object.lo == 0u && slot.object.hi == 0u;
        };
        const TextureHandle firstAligned = MakeHandle<TextureTag>(3u, 1u, 1u);
        const TextureHandle reusedAligned = MakeHandle<TextureTag>(3u, 1u, 2u);
        NOVA_CHECK(context, alignedTable.Insert(firstAligned, 78u, OverAlignedPayload{11u, 12u}).IsOk());
        NOVA_CHECK(context, alignedTable.Insert(t0, 79u, OverAlignedPayload{13u, 14u}).IsOk());
        NOVA_CHECK(context, alignedTable.DetachToRetired(firstAligned, 78u).IsOk());
        NOVA_CHECK(context, alignedTable.LiveSlots().Size() == 2u && emptySlot(alignedTable.LiveSlots()[1]));
        NOVA_CHECK(context, alignedTable.Insert(reusedAligned, 80u, OverAlignedPayload{15u, 16u}).IsOk());
        NOVA_CHECK(context, !alignedTable.TakeImmediate(firstAligned, 78u, alignedOut));
        NOVA_CHECK(context, !alignedTable.TakeImmediate(reusedAligned, 79u, alignedOut));
        NOVA_CHECK(context, alignedTable.TakeImmediate(reusedAligned, 80u, alignedOut) &&
                                    alignedOut.lo == 15u && alignedOut.hi == 16u);
        NOVA_CHECK(context, alignedTable.LiveSlots().Size() == 2u && emptySlot(alignedTable.LiveSlots()[1]));
        NOVA_CHECK(context, alignedTable.TakeRetired(78u, alignedOut) && alignedOut.lo == 11u && alignedOut.hi == 12u);
        NOVA_CHECK(context, !alignedTable.TakeRetired(78u, alignedOut));
        NOVA_CHECK(context, alignedTable.TakeImmediate(t0, 79u, alignedOut) &&
                                    alignedOut.lo == 13u && alignedOut.hi == 14u);
        NOVA_CHECK(context, alignedTable.LiveCount() == 0u && alignedTable.RetiredCount() == 0u);
    }
    NOVA_CHECK(context, allocator.ActiveBlocks() == 0u);
}

} // namespace

void RunDeviceTests(TestContext& context) {
    RunCase(context, "DEV-01 public RHI surface and type helpers", Dev01PublicSurface);
    RunCase(context, "DEV-02 adapter capability negotiation and mismatch diff", Dev02RequirementAdapter);
    RunCase(context, "DEV-03 format metadata and capability table", Dev03FormatCapabilities);
    RunCase(context, "DEV-04 device creation, empty frame and partial failure reclaim", Dev04CreateDeviceAndEmptyFrame);
    RunCase(context, "DEV-05 generational handles, stale/cross-device rejection and rebuild",
            Dev05GenerationalHandlesAndRebuild);
    RunCase(context, "DEV-06 release owner binding and wrong-thread handoff", Dev06ReleaseOwner);
    RunCase(context, "N00-G02 graphics profiles and device factory", DeviceFactoryProfiles);
    RunCase(context, "NULL-11 atomic swapchain retirement", SwapchainRetirementAtomicity);
    RunCase(context, "SURFACE-01 swapchain lifecycle, resize, SurfaceLost and DeviceLost",
            SurfaceLifecycleAndLoss);
    RunCase(context, "DEV-07 BackendObjectTable standard-layout, boundary and epoch recovery",
            BackendIndexLayoutAndLifecycle);
}

} // namespace nova::rhi::test
