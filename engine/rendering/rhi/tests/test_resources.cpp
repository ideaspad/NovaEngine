#include <cmath>
#include <utility>

#include "test_harness.hpp"

namespace nova::rhi::test {

namespace {

[[nodiscard]] Result<Unique<NullDevice>> MakeDevice(AllocatorContext allocator, size_t ringBytes = 8192) {
    DeviceDesc desc;
    desc.uploadRingBytes = ringBytes;
    return NullDevice::Create(allocator, desc);
}

[[nodiscard]] Result<SubmissionToken> SubmitEmpty(NullDevice& device, AllocatorContext allocator) {
    CommandEncoder encoder;
    CommandEncoderDescriptor desc;
    desc.arenaCapacityBytes = 512;
    const Result<void> initialized = encoder.Initialize(device, allocator, desc);
    if (initialized.IsErr()) {
        return Result<SubmissionToken>::Failure(initialized.GetError());
    }
    Result<CommandBuffer> buffer = encoder.Finish();
    if (buffer.IsErr()) {
        return Result<SubmissionToken>::Failure(buffer.GetError());
    }
    return device.Submit(buffer.Value());
}

void Gpu01NormalizeBufferDesc(TestContext& context) {
    Limits limits;
    NormalizedBufferDesc normalized;
    BufferDesc desc;
    desc.usage = BufferUsage::Vertex | BufferUsage::Index;
    desc.memory = MemoryType::Auto;
    desc.size = 13;
    NOVA_CHECK(context, NormalizeBufferDesc(desc, limits, normalized).IsOk());
    NOVA_CHECK(context, normalized.size == 16 && normalized.memory == MemoryType::GPUOnly &&
                               HasUsage(normalized.usage, BufferUsage::Vertex) &&
                               HasUsage(normalized.usage, BufferUsage::Index) &&
                               !HasUsage(normalized.usage, BufferUsage::Uniform));
    BufferDesc vertexOnly = desc;
    vertexOnly.usage = BufferUsage::Vertex;
    vertexOnly.size = 12;
    NormalizedBufferDesc vertexNormalized;
    NOVA_CHECK(context, NormalizeBufferDesc(vertexOnly, limits, vertexNormalized).IsOk());
    NOVA_CHECK(context, HasUsage(vertexNormalized.usage, BufferUsage::Vertex) &&
                               !HasUsage(vertexNormalized.usage, BufferUsage::Index));
    BufferDesc indexOnly = vertexOnly;
    indexOnly.usage = BufferUsage::Index;
    NormalizedBufferDesc indexNormalized;
    NOVA_CHECK(context, NormalizeBufferDesc(indexOnly, limits, indexNormalized).IsOk());
    NOVA_CHECK(context, HasUsage(indexNormalized.usage, BufferUsage::Index) &&
                               !HasUsage(indexNormalized.usage, BufferUsage::Vertex));

    BufferDesc emptyUsage = desc;
    emptyUsage.usage = BufferUsage::None;
    uint32_t errorPosition = 0;
    NOVA_CHECK(context, !NormalizeBufferDesc(emptyUsage, limits, normalized).IsOk());
    (void)errorPosition;
    BufferDesc unknownUsage = desc;
    unknownUsage.usage = static_cast<BufferUsage>(1u << 31);
    NOVA_CHECK(context, NormalizeBufferDesc(unknownUsage, limits, normalized).IsErr());
    BufferDesc zeroSize = desc;
    zeroSize.size = 0;
    NOVA_CHECK(context, NormalizeBufferDesc(zeroSize, limits, normalized).IsErr());
    BufferDesc oversized = desc;
    oversized.size = limits.maxBufferSize + 4;
    NOVA_CHECK(context, NormalizeBufferDesc(oversized, limits, normalized).IsErr() &&
                               NormalizeBufferDesc(oversized, limits, normalized).Code() == ErrorCode::OutOfCapacity);
    BufferDesc overflow = desc;
    overflow.size = UINT64_MAX;
    NOVA_CHECK(context, NormalizeBufferDesc(overflow, limits, normalized).IsErr());
    BufferDesc autoRead = desc;
    autoRead.usage = BufferUsage::CopyDst | BufferUsage::MapRead;
    autoRead.memory = MemoryType::Auto;
    NOVA_CHECK(context, NormalizeBufferDesc(autoRead, limits, normalized).IsOk() &&
                               normalized.memory == MemoryType::GPUToCPU);
    BufferDesc autoWrite = desc;
    autoWrite.usage = BufferUsage::CopyDst | BufferUsage::MapWrite;
    autoWrite.memory = MemoryType::Auto;
    NOVA_CHECK(context, NormalizeBufferDesc(autoWrite, limits, normalized).IsOk() &&
                               normalized.memory == MemoryType::CPUToGPU);
    BufferDesc bothMap = desc;
    bothMap.usage = BufferUsage::MapRead | BufferUsage::MapWrite;
    NOVA_CHECK(context, NormalizeBufferDesc(bothMap, limits, normalized).IsErr());
    BufferDesc gpuMapped = desc;
    gpuMapped.usage = BufferUsage::MapRead;
    gpuMapped.memory = MemoryType::GPUOnly;
    NOVA_CHECK(context, NormalizeBufferDesc(gpuMapped, limits, normalized).IsErr());
    BufferDesc cpuWithoutDst = desc;
    cpuWithoutDst.usage = BufferUsage::Vertex;
    cpuWithoutDst.memory = MemoryType::CPUToGPU;
    NOVA_CHECK(context, NormalizeBufferDesc(cpuWithoutDst, limits, normalized).IsErr());

    TestAllocator allocator;
    {
        auto created = MakeDevice(allocator.Context());
        NOVA_CHECK(context, created.IsOk());
        if (created.IsErr()) {
            return;
        }
        Unique<NullDevice> device = std::move(created.Value());
        BufferDesc validDesc;
        validDesc.usage = BufferUsage::Vertex | BufferUsage::CopyDst;
        validDesc.size = 64;
        const Result<BufferHandle> createdBuffer = device->CreateBuffer(validDesc);
        NOVA_CHECK(context, createdBuffer.IsOk());
        if (createdBuffer.IsOk()) {
            const Result<NormalizedBufferDesc> stored = device->GetBufferDesc(createdBuffer.Value());
            NOVA_CHECK(context, stored.IsOk() && stored.Value().size == 64 &&
                                       HasUsage(stored.Value().usage, BufferUsage::Vertex) &&
                                       HasUsage(stored.Value().usage, BufferUsage::CopyDst));
        }
        BufferDesc overLimit = validDesc;
        overLimit.size = device->GetLimits().maxBufferSize + 16;
        NOVA_CHECK(context, device->CreateBuffer(overLimit).IsErr());
        BufferDesc storageDesc = validDesc;
        storageDesc.usage = BufferUsage::Storage | BufferUsage::CopyDst;
        storageDesc.size = 64;
        const Result<BufferHandle> storageBuffer = device->CreateBuffer(storageDesc);
        NOVA_CHECK(context, storageBuffer.IsErr() && storageBuffer.Code() == ErrorCode::UnsupportedPlatform);
        BufferDesc invalidUsage = validDesc;
        invalidUsage.usage = static_cast<BufferUsage>(0x40000000u);
        NOVA_CHECK(context, device->CreateBuffer(invalidUsage).IsErr());
        NOVA_CHECK(context, device->CreateBuffer(zeroSize).IsErr());
    }
    NOVA_CHECK(context, allocator.ActiveBlocks() == 0);
}

void Gpu02UploadRangeValidation(TestContext& context) {
    TestAllocator allocator;
    {
        auto created = MakeDevice(allocator.Context(), 256);
        NOVA_CHECK(context, created.IsOk());
        if (created.IsErr()) {
            return;
        }
        Unique<NullDevice> device = std::move(created.Value());
        BufferDesc desc;
        desc.usage = BufferUsage::Vertex | BufferUsage::CopyDst;
        desc.size = 128;
        const Result<BufferHandle> buffer = device->CreateBuffer(desc);
        NOVA_CHECK(context, buffer.IsOk());
        if (buffer.IsErr()) {
            return;
        }
        u8 bytes[64] = {};
        for (u32 i = 0; i < 64; ++i) {
            bytes[i] = static_cast<u8>(i + 1);
        }
        NOVA_CHECK(context, device->WriteBuffer(buffer.Value(), 0, Span<const u8>(bytes, 64)).IsOk());
        NOVA_CHECK(context, device->GetUploadRing().UsedBytes() == 64);
        NOVA_CHECK(context, device->WriteBuffer(buffer.Value(), 124, Span<const u8>(bytes, 4)).IsOk());
        NOVA_CHECK(context, device->GetUploadRing().UsedBytes() == 68);
        NOVA_CHECK(context, device->Stats().uploadBytes == 68);
        NOVA_CHECK(context, device->WriteBuffer(buffer.Value(), 125, Span<const u8>(bytes, 4)).IsErr());
        NOVA_CHECK(context, device->GetUploadRing().UsedBytes() == 68);
        NOVA_CHECK(context, device->Stats().uploadBytes == 68);
        NOVA_CHECK(context, device->WriteBuffer(buffer.Value(), UINT64_MAX, Span<const u8>(bytes, 4)).IsErr());
        NOVA_CHECK(context, device->GetUploadRing().UsedBytes() == 68);
        NOVA_CHECK(context, device->WriteBuffer(buffer.Value(), 0, Span<const u8>()).IsOk());
        NOVA_CHECK(context, device->GetUploadRing().UsedBytes() == 68);
        BufferDesc vertexOnly = desc;
        vertexOnly.usage = BufferUsage::Vertex;
        const Result<BufferHandle> readOnly = device->CreateBuffer(vertexOnly);
        NOVA_CHECK(context, readOnly.IsOk());
        if (readOnly.IsOk()) {
            NOVA_CHECK(context, device->WriteBuffer(readOnly.Value(), 0, Span<const u8>(bytes, 8)).IsErr());
            NOVA_CHECK(context, device->Stats().uploadBytes == 68);
        }
        // Fill the ring; next write fails cleanly without changing ring state.
        NOVA_CHECK(context, device->WriteBuffer(buffer.Value(), 0, Span<const u8>(bytes, 60)).IsOk());
        NOVA_CHECK(context, device->WriteBuffer(buffer.Value(), 0, Span<const u8>(bytes, 64)).IsOk());
        NOVA_CHECK(context, device->WriteBuffer(buffer.Value(), 0, Span<const u8>(bytes, 64)).IsOk());
        NOVA_CHECK(context, device->GetUploadRing().UsedBytes() == 256);
        const size_t usedBefore = device->GetUploadRing().UsedBytes();
        NOVA_CHECK(context, device->WriteBuffer(buffer.Value(), 0, Span<const u8>(bytes, 64)).IsErr());
        NOVA_CHECK(context, device->GetUploadRing().UsedBytes() == usedBefore);
        const u64 uploadBefore = device->Stats().uploadBytes;
        NOVA_CHECK(context, device->WriteBuffer(buffer.Value(), 0, Span<const u8>(bytes, 64)).IsErr());
        NOVA_CHECK(context, device->Stats().uploadBytes == uploadBefore);
        BufferHandle stale = buffer.Value();
        NOVA_CHECK(context, device->DestroyBuffer(stale).IsOk());
        NOVA_CHECK(context, device->WriteBuffer(stale, 0, Span<const u8>(bytes, 4)).Code() ==
                                   ErrorCode::InvalidHandle);
    }
    NOVA_CHECK(context, allocator.ActiveBlocks() == 0);
}

void Gpu03TextureDescAndMipChain(TestContext& context) {
    Limits limits;
    {
        TextureDesc color = ColorTextureDesc(16u, 8u, Format::RGBA8Unorm);
        color.usage = TextureUsage::ColorAttachment;
        NormalizedTextureDesc baseline{};
        NOVA_CHECK(context, !color.hasOptimizedClearColor && NormalizeTextureDesc(color, limits, baseline).IsOk());
        color.hasOptimizedClearColor = true;
        color.optimizedClearColor = ColorF{0.5f, 0.25f, 0.0f, 0.75f};
        NormalizedTextureDesc hinted{};
        NOVA_CHECK(context, NormalizeTextureDesc(color, limits, hinted).IsOk());
        NOVA_CHECK(context, hinted.usage == baseline.usage && hinted.format == baseline.format &&
                                   hinted.mipLevels == baseline.mipLevels && hinted.extent.width == baseline.extent.width);
        color.optimizedClearColor.g = NAN;
        NOVA_CHECK(context, NormalizeTextureDesc(color, limits, hinted).Code() == ErrorCode::InvalidArgument);
        color.optimizedClearColor.g = 0.0f;
        color.optimizedClearColor.a = INFINITY;
        NOVA_CHECK(context, NormalizeTextureDesc(color, limits, hinted).Code() == ErrorCode::InvalidArgument);
        color.optimizedClearColor.a = 1.0f;
        color.usage = TextureUsage::Sampled;
        NOVA_CHECK(context, NormalizeTextureDesc(color, limits, hinted).Code() == ErrorCode::InvalidArgument);
        color.format = Format::D16Unorm;
        color.usage = TextureUsage::DepthStencilAttachment;
        NOVA_CHECK(context, NormalizeTextureDesc(color, limits, hinted).IsErr());
        color.hasOptimizedClearColor = false;
        NOVA_CHECK(context, NormalizeTextureDesc(color, limits, hinted).IsOk());
    }
    TextureDesc desc;
    desc.dimension = TextureDimension::Dim2D;
    desc.format = Format::RGBA8Unorm;
    desc.extent = Extent3D{8, 8, 1};
    desc.mipLevels = 0;
    desc.arrayLayers = 2;
    desc.sampleCount = 1;
    desc.usage = TextureUsage::Sampled | TextureUsage::CopyDst;
    NormalizedTextureDesc normalized;
    NOVA_CHECK(context, NormalizeTextureDesc(desc, limits, normalized).IsOk());
    NOVA_CHECK(context, normalized.mipLevels == 4 && normalized.arrayLayers == 2);
    const Extent3D expected[4] = {{8, 8, 1}, {4, 4, 1}, {2, 2, 1}, {1, 1, 1}};
    u64 totalBytes = 0;
    NOVA_CHECK(context, ComputeTextureByteSize(normalized, totalBytes).IsOk());
    NOVA_CHECK(context, totalBytes == 680);
    for (u32 mip = 0; mip < 4; ++mip) {
        Extent3D extent{};
        NOVA_CHECK(context, ComputeMipExtent(normalized, mip, extent).IsOk());
        NOVA_CHECK(context, extent.width == expected[mip].width && extent.height == expected[mip].height &&
                                   extent.depth == expected[mip].depth);
    }
    Extent3D outExtent{};
    NOVA_CHECK(context, ComputeMipExtent(normalized, 4, outExtent).IsErr());
    NOVA_CHECK(context, ComputeMaxMipLevels(Extent3D{8, 8, 1}, TextureDimension::Dim2D) == 4);
    NOVA_CHECK(context, ComputeMaxMipLevels(Extent3D{8, 4, 2}, TextureDimension::Dim3D) == 4);

    NormalizedTextureDesc single = normalized;
    single.mipLevels = 1;
    single.arrayLayers = 1;
    u64 singleBytes = 0;
    NOVA_CHECK(context, ComputeTextureByteSize(single, singleBytes).IsOk() && singleBytes == 256);
    NormalizedTextureDesc bc1 = normalized;
    bc1.format = Format::BC1RGBAUnorm;
    bc1.extent = Extent3D{8, 8, 1};
    bc1.mipLevels = 2;
    bc1.arrayLayers = 1;
    u64 bcBytes = 0;
    NOVA_CHECK(context, ComputeTextureByteSize(bc1, bcBytes).IsOk() && bcBytes == 40);
    NormalizedTextureDesc volume = normalized;
    volume.dimension = TextureDimension::Dim3D;
    volume.extent = Extent3D{4, 4, 2};
    volume.mipLevels = 2;
    volume.arrayLayers = 1;
    u64 volumeBytes = 0;
    NOVA_CHECK(context, ComputeTextureByteSize(volume, volumeBytes).IsOk() && volumeBytes == 128 + 16);
    Extent3D volumeMip{};
    NOVA_CHECK(context, ComputeMipExtent(volume, 1, volumeMip).IsOk() && volumeMip.width == 2 &&
                               volumeMip.height == 2 && volumeMip.depth == 1);

    TextureDesc invalid = desc;
    invalid.format = Format::Undefined;
    NOVA_CHECK(context, NormalizeTextureDesc(invalid, limits, normalized).IsErr());
    invalid = desc;
    invalid.format = static_cast<Format>(777);
    NOVA_CHECK(context, NormalizeTextureDesc(invalid, limits, normalized).IsErr());
    invalid = desc;
    invalid.extent = Extent3D{0, 8, 1};
    NOVA_CHECK(context, NormalizeTextureDesc(invalid, limits, normalized).IsErr());
    invalid = desc;
    invalid.extent = Extent3D{8192, 8, 1};
    NOVA_CHECK(context, NormalizeTextureDesc(invalid, limits, normalized).IsErr());
    invalid = desc;
    invalid.dimension = TextureDimension::Dim3D;
    invalid.extent = Extent3D{8, 8, 4};
    invalid.arrayLayers = 2;
    NOVA_CHECK(context, NormalizeTextureDesc(invalid, limits, normalized).IsErr());
    invalid = desc;
    invalid.mipLevels = 5;
    NOVA_CHECK(context, NormalizeTextureDesc(invalid, limits, normalized).IsErr());
    invalid = desc;
    invalid.format = Format::D32Float;
    invalid.usage = TextureUsage::ColorAttachment;
    NOVA_CHECK(context, NormalizeTextureDesc(invalid, limits, normalized).IsErr());
    invalid = desc;
    invalid.usage = TextureUsage::DepthStencilAttachment;
    NOVA_CHECK(context, NormalizeTextureDesc(invalid, limits, normalized).IsErr());
    invalid = desc;
    invalid.sampleCount = 2;
    invalid.usage = TextureUsage::ColorAttachment | TextureUsage::Sampled;
    NOVA_CHECK(context, NormalizeTextureDesc(invalid, limits, normalized).IsErr());
    invalid = desc;
    invalid.usage = TextureUsage::Storage;
    invalid.format = Format::R8Unorm;
    NOVA_CHECK(context, NormalizeTextureDesc(invalid, limits, normalized).IsErr());
    invalid = desc;
    invalid.format = Format::BC1RGBAUnorm;
    invalid.extent = Extent3D{6, 8, 1};
    NOVA_CHECK(context, NormalizeTextureDesc(invalid, limits, normalized).IsErr());
    invalid = desc;
    invalid.arrayLayers = 300;
    NOVA_CHECK(context, NormalizeTextureDesc(invalid, limits, normalized).IsErr());

    TestAllocator allocator;
    {
        auto created = MakeDevice(allocator.Context());
        NOVA_CHECK(context, created.IsOk());
        if (created.IsErr()) {
            return;
        }
        Unique<NullDevice> device = std::move(created.Value());
        const Result<TextureHandle> texture = device->CreateTexture(desc);
        NOVA_CHECK(context, texture.IsOk());
        if (texture.IsOk()) {
            const Result<NormalizedTextureDesc> stored = device->GetTextureDesc(texture.Value());
            NOVA_CHECK(context, stored.IsOk() && stored.Value().mipLevels == 4 &&
                                       stored.Value().arrayLayers == 2 &&
                                       stored.Value().extent.width == 8);
        }
        invalid = desc;
        invalid.extent = Extent3D{4097, 8, 1};
        NOVA_CHECK(context, device->CreateTexture(invalid).IsErr());
        invalid = desc;
        invalid.format = Format::D24UnormS8Uint;
        invalid.usage = TextureUsage::ColorAttachment;
        NOVA_CHECK(context, device->CreateTexture(invalid).IsErr());
    }
    NOVA_CHECK(context, allocator.ActiveBlocks() == 0);
}

void Gpu04TextureViews(TestContext& context) {
    TestAllocator allocator;
    {
        auto created = MakeDevice(allocator.Context());
        NOVA_CHECK(context, created.IsOk());
        if (created.IsErr()) {
            return;
        }
        Unique<NullDevice> device = std::move(created.Value());
        TextureDesc desc = ColorTextureDesc(32, 32, Format::RGBA8Unorm,
                                            TextureUsage::Sampled | TextureUsage::CopyDst, 4, 2);
        const Result<TextureHandle> texture = device->CreateTexture(desc);
        NOVA_CHECK(context, texture.IsOk());
        if (texture.IsErr()) {
            return;
        }
        TextureViewDesc defaultView;
        const Result<TextureViewHandle> view0 = device->CreateTextureView(texture.Value(), defaultView);
        NOVA_CHECK(context, view0.IsOk());
        if (view0.IsOk()) {
            const Result<NormalizedTextureViewDesc> viewDesc = device->GetTextureViewDesc(view0.Value());
            NOVA_CHECK(context, viewDesc.IsOk() && viewDesc.Value().viewType == TextureViewType::D2 &&
                                       viewDesc.Value().range.baseMipLevel == 0 &&
                                       viewDesc.Value().range.mipLevelCount == 1 &&
                                       viewDesc.Value().range.layerCount == 1);
            NOVA_CHECK(context, device->GetTextureViewTexture(view0.Value()).IsOk() &&
                                       device->GetTextureViewTexture(view0.Value()).Value() == texture.Value());
        }
        TextureViewDesc mipView;
        mipView.range.baseMipLevel = 2;
        mipView.range.mipLevelCount = 1;
        mipView.range.baseArrayLayer = 1;
        mipView.range.layerCount = 1;
        const Result<TextureViewHandle> view1 = device->CreateTextureView(texture.Value(), mipView);
        NOVA_CHECK(context, view1.IsOk());
        if (view1.IsOk()) {
            const Result<NormalizedTextureViewDesc> viewDesc = device->GetTextureViewDesc(view1.Value());
            NOVA_CHECK(context, viewDesc.IsOk() && viewDesc.Value().range.baseMipLevel == 2 &&
                                       viewDesc.Value().range.baseArrayLayer == 1 &&
                                       viewDesc.Value().viewType == TextureViewType::D2);
        }
        TextureViewDesc arrayView;
        arrayView.range.layerCount = 2;
        const Result<TextureViewHandle> view2 = device->CreateTextureView(texture.Value(), arrayView);
        NOVA_CHECK(context, view2.IsOk() && device->GetTextureViewDesc(view2.Value()).IsOk() &&
                                   device->GetTextureViewDesc(view2.Value()).Value().viewType ==
                                           TextureViewType::D2Array);
        TextureViewDesc bad = mipView;
        bad.range.baseMipLevel = 4;
        NOVA_CHECK(context, device->CreateTextureView(texture.Value(), bad).IsErr());
        bad = mipView;
        bad.range.baseMipLevel = 3;
        bad.range.mipLevelCount = 2;
        NOVA_CHECK(context, device->CreateTextureView(texture.Value(), bad).IsErr());
        bad = defaultView;
        bad.range.mipLevelCount = 0;
        NOVA_CHECK(context, device->CreateTextureView(texture.Value(), bad).IsErr());
        bad = defaultView;
        bad.range.baseArrayLayer = 2;
        NOVA_CHECK(context, device->CreateTextureView(texture.Value(), bad).IsErr());
        bad = defaultView;
        bad.range.baseArrayLayer = 1;
        bad.range.layerCount = 2;
        NOVA_CHECK(context, device->CreateTextureView(texture.Value(), bad).IsErr());
        bad = defaultView;
        bad.viewType = TextureViewType::Cube;
        NOVA_CHECK(context, device->CreateTextureView(texture.Value(), bad).IsErr());
        bad = defaultView;
        bad.viewType = TextureViewType::D3;
        NOVA_CHECK(context, device->CreateTextureView(texture.Value(), bad).IsErr());
        bad = defaultView;
        bad.range.aspect = TextureAspect::Depth;
        NOVA_CHECK(context, device->CreateTextureView(texture.Value(), bad).IsErr());
        NOVA_CHECK(context, device->CreateTextureView(TextureHandle(), defaultView).IsErr());

        TextureDesc cubeTextureDesc = ColorTextureDesc(16, 16, Format::RGBA8Unorm,
                                                      TextureUsage::Sampled | TextureUsage::CopyDst, 1, 6);
        const Result<TextureHandle> cubeTexture = device->CreateTexture(cubeTextureDesc);
        NOVA_CHECK(context, cubeTexture.IsOk());
        if (cubeTexture.IsOk()) {
            TextureViewDesc cubeView;
            cubeView.viewType = TextureViewType::Cube;
            cubeView.range.layerCount = 6;
            const Result<TextureViewHandle> cube = device->CreateTextureView(cubeTexture.Value(), cubeView);
            NOVA_CHECK(context, cube.IsOk());
            if (cube.IsOk()) {
                NOVA_CHECK(context, device->GetTextureViewDesc(cube.Value()).IsOk() &&
                                           device->GetTextureViewDesc(cube.Value()).Value().viewType ==
                                                   TextureViewType::Cube);
            }
        }
        // Texture with a live view cannot be destroyed until the view is destroyed.
        if (view0.IsOk()) {
            NOVA_CHECK(context, device->DestroyTexture(texture.Value()).Code() == ErrorCode::InvalidState);
            NOVA_CHECK(context, device->DestroyTextureView(view0.Value()).IsOk());
            NOVA_CHECK(context, device->GetTextureViewDesc(view0.Value()).Code() ==
                                       ErrorCode::InvalidHandle);
        }
        NOVA_CHECK(context, device->DestroyTextureView(view1.Value()).IsOk());
        NOVA_CHECK(context, device->DestroyTextureView(view2.Value()).IsOk());
        NOVA_CHECK(context, device->DestroyTexture(texture.Value()).IsOk());
    }
    NOVA_CHECK(context, allocator.ActiveBlocks() == 0);
}

void Gpu05SamplerCache(TestContext& context) {
    TestAllocator allocator;
    {
        auto created = MakeDevice(allocator.Context());
        NOVA_CHECK(context, created.IsOk());
        if (created.IsErr()) {
            return;
        }
        Unique<NullDevice> device = std::move(created.Value());
        SamplerDesc desc;
        desc.minFilter = FilterMode::Linear;
        desc.magFilter = FilterMode::Linear;
        desc.mipmapFilter = FilterMode::Linear;
        desc.addressU = AddressMode::Repeat;
        desc.addressV = AddressMode::Repeat;
        desc.addressW = AddressMode::ClampToEdge;
        desc.maxAnisotropy = 4.0f;
        desc.label = StringView("first");
        const Result<SamplerHandle> samplerA = device->CreateSampler(desc);
        NOVA_CHECK(context, samplerA.IsOk());
        if (samplerA.IsErr()) {
            return;
        }
        desc.label = StringView("equivalent");
        const Result<SamplerHandle> samplerB = device->CreateSampler(desc);
        NOVA_CHECK(context, samplerB.IsOk() && samplerB.Value() == samplerA.Value());
        NOVA_CHECK(context, device->Stats().samplerBackendCreates == 1);
        NOVA_CHECK(context, device->LiveSamplerCount() == 1);
        SamplerDesc nearest = desc;
        nearest.minFilter = FilterMode::Nearest;
        nearest.magFilter = FilterMode::Nearest;
        nearest.mipmapFilter = FilterMode::Nearest;
        nearest.maxAnisotropy = 1.0f;
        nearest.addressU = AddressMode::ClampToEdge;
        const Result<SamplerHandle> samplerC = device->CreateSampler(nearest);
        NOVA_CHECK(context, samplerC.IsOk() && samplerC.Value() != samplerA.Value());
        NOVA_CHECK(context, device->Stats().samplerBackendCreates == 2);

        SamplerDesc invalid = desc;
        invalid.minFilter = static_cast<FilterMode>(7);
        NOVA_CHECK(context, device->CreateSampler(invalid).IsErr());
        invalid = desc;
        invalid.magFilter = static_cast<FilterMode>(9);
        NOVA_CHECK(context, device->CreateSampler(invalid).IsErr());
        invalid = desc;
        invalid.mipmapFilter = static_cast<FilterMode>(3);
        NOVA_CHECK(context, device->CreateSampler(invalid).IsErr());
        invalid = desc;
        invalid.addressU = static_cast<AddressMode>(9);
        NOVA_CHECK(context, device->CreateSampler(invalid).IsErr());
        invalid = desc;
        invalid.addressV = static_cast<AddressMode>(4);
        NOVA_CHECK(context, device->CreateSampler(invalid).IsErr());
        invalid = desc;
        invalid.addressW = static_cast<AddressMode>(8);
        NOVA_CHECK(context, device->CreateSampler(invalid).IsErr());
        invalid = desc;
        invalid.compare = static_cast<CompareOp>(9);
        NOVA_CHECK(context, device->CreateSampler(invalid).IsErr());
        invalid = desc;
        invalid.maxAnisotropy = 3.0f;
        NOVA_CHECK(context, device->CreateSampler(invalid).IsErr());
        invalid = desc;
        invalid.maxAnisotropy = 32.0f;
        NOVA_CHECK(context, device->CreateSampler(invalid).IsErr());
        invalid = desc;
        invalid.maxAnisotropy = 0.0f;
        NOVA_CHECK(context, device->CreateSampler(invalid).IsErr());
        invalid = desc;
        invalid.maxAnisotropy = 8.0f;
        invalid.minFilter = FilterMode::Nearest;
        NOVA_CHECK(context, device->CreateSampler(invalid).IsErr());
        invalid = desc;
        invalid.mipLodBias = 99.0f;
        NOVA_CHECK(context, device->CreateSampler(invalid).IsErr());
        invalid = desc;
        invalid.compareEnabled = true;
        NOVA_CHECK(context, device->CreateSampler(invalid).Code() == ErrorCode::UnsupportedPlatform);
        invalid = desc;
        invalid.compareEnabled = true;
        invalid.minFilter = FilterMode::Nearest;
        invalid.magFilter = FilterMode::Nearest;
        invalid.mipmapFilter = FilterMode::Nearest;
        invalid.maxAnisotropy = 1.0f;
        const Result<SamplerHandle> comparisonSampler = device->CreateSampler(invalid);
        NOVA_CHECK(context, comparisonSampler.IsOk());
        NOVA_CHECK(context, device->Stats().samplerBackendCreates == 3);
        // Shared deduplicated samplers are reference-counted (RFC-0013 §07 / RHI §7.1):
        // releasing one of the two shared references keeps the underlying sampler alive.
        NOVA_CHECK(context, device->DestroySampler(samplerA.Value()).IsOk());
        NOVA_CHECK(context, device->GetTextureDesc(TextureHandle()).IsErr());
        const Result<SamplerHandle> sharedAgain = device->CreateSampler(desc);
        NOVA_CHECK(context, sharedAgain.IsOk() && sharedAgain.Value() == samplerA.Value());
        NOVA_CHECK(context, device->Stats().samplerBackendCreates == 3);
        // Releasing both remaining references destroys the backend sampler once.
        NOVA_CHECK(context, device->DestroySampler(samplerB.Value()).IsOk());
        NOVA_CHECK(context, device->DestroySampler(sharedAgain.Value()).IsOk());
        const Result<SamplerHandle> recreated = device->CreateSampler(desc);
        NOVA_CHECK(context, recreated.IsOk() && recreated.Value() != samplerA.Value());
        NOVA_CHECK(context, device->Stats().samplerBackendCreates == 4);
    }
    NOVA_CHECK(context, allocator.ActiveBlocks() == 0);
}

void Gpu06UploadRing(TestContext& context) {
    TestAllocator allocator;
    {
        UploadRing ring;
        NOVA_CHECK(context, ring.Initialize(allocator.Context(), 512, 7, 4).IsOk());
        NOVA_CHECK(context, ring.IsValid() && ring.CapacityBytes() == 512 && ring.DeviceEpoch() == 7);
        UploadAllocation seg1;
        NOVA_CHECK(context, ring.Allocate(120, 64, SubmissionToken{6, 7}, seg1).IsOk());
        NOVA_CHECK(context, seg1.offset == 0 && seg1.sizeBytes == 120 && seg1.mapped == ring.Bytes().Data());
        memset(seg1.mapped, 0xA5, 120);
        UploadAllocation seg2;
        NOVA_CHECK(context, ring.Allocate(100, 32, SubmissionToken{8, 7}, seg2).IsOk());
        NOVA_CHECK(context, seg2.offset == 128 && (seg2.offset % 32) == 0);
        memset(seg2.mapped, 0x5A, 100);
        UploadAllocation seg3;
        NOVA_CHECK(context, ring.Allocate(200, 64, SubmissionToken{10, 7}, seg3).IsOk());
        NOVA_CHECK(context, seg3.offset == 256 && (seg3.offset % 64) == 0);
        memset(seg3.mapped, 0x3C, 200);
        NOVA_CHECK(context, ring.UsedBytes() == 420 && ring.Cursor() == 456 && ring.InFlightCount() == 3);

        const u64 usedBefore = ring.UsedBytes();
        const size_t cursorBefore = ring.Cursor();
        const u64 failuresBefore = ring.FailureCount();
        UploadAllocation failed;
        const Result<void> saturated = ring.Allocate(100, 32, SubmissionToken{11, 7}, failed);
        NOVA_CHECK(context, saturated.IsErr() && saturated.Code() == ErrorCode::OutOfCapacity);
        NOVA_CHECK(context, ring.UsedBytes() == usedBefore && ring.Cursor() == cursorBefore &&
                                   ring.FailureCount() == failuresBefore + 1 && !failed.IsValid());
        NOVA_CHECK(context, ring.Bytes()[0] == 0xA5u && ring.Bytes()[128] == 0x5Au &&
                                   ring.Bytes()[256] == 0x3Cu);

        UploadAllocation seg4;
        NOVA_CHECK(context, ring.Allocate(16, 8, SubmissionToken{}, seg4).IsOk());
        NOVA_CHECK(context, seg4.offset == 456 && ring.InFlightCount() == 4);
        UploadAllocation fifth;
        NOVA_CHECK(context, ring.Allocate(16, 8, SubmissionToken{}, fifth).Code() == ErrorCode::OutOfCapacity);
        NOVA_CHECK(context, ring.Allocate(16, 3, SubmissionToken{}, fifth).Code() == ErrorCode::InvalidArgument);
        NOVA_CHECK(context, ring.Allocate(0, 8, SubmissionToken{}, fifth).Code() == ErrorCode::InvalidArgument);
        NOVA_CHECK(context, ring.Allocate(600, 8, SubmissionToken{}, fifth).Code() == ErrorCode::OutOfCapacity);
        NOVA_CHECK(context, ring.Allocate(16, 8, SubmissionToken{11, 8}, fifth).Code() == ErrorCode::CrossContext);

        // First segment still pending (token6 > completed5); wrong epoch frees nothing.
        NOVA_CHECK(context, ring.CollectCompleted(SubmissionToken{5, 7}) == 0);
        NOVA_CHECK(context, ring.CollectCompleted(SubmissionToken{99, 8}) == 0);
        NOVA_CHECK(context, ring.CollectCompleted(SubmissionToken{6, 7}) == 1);
        NOVA_CHECK(context, ring.UsedBytes() == 316 && ring.InFlightCount() == 3);
        NOVA_CHECK(context, ring.Bytes()[128] == 0x5Au && ring.Bytes()[256] == 0x3Cu);
        // Wrap to offset 0 with alignment; no active segment overlaps [0,100).
        UploadAllocation wrapped;
        NOVA_CHECK(context, ring.Allocate(100, 32, SubmissionToken{13, 7}, wrapped).IsOk());
        NOVA_CHECK(context, wrapped.offset == 0 && ring.WrapCount() == 1 && (wrapped.offset % 32) == 0);
        NOVA_CHECK(context, ring.UsedBytes() == 416);
        memset(wrapped.mapped, 0x11, 100);
        NOVA_CHECK(context, ring.Bytes()[0] == 0x11u);
        NOVA_CHECK(context, ring.Bytes()[128] == 0x5Au);
        // Retire pending seg4 and test completion ordering.
        NOVA_CHECK(context, ring.Retire(456, SubmissionToken{12, 7}).IsOk());
        NOVA_CHECK(context, ring.Retire(456, SubmissionToken{14, 7}).Code() == ErrorCode::InvalidState);
        NOVA_CHECK(context, ring.Retire(999, SubmissionToken{14, 7}).Code() == ErrorCode::NotFound);
        NOVA_CHECK(context, ring.Retire(456, SubmissionToken{12, 8}).Code() == ErrorCode::CrossContext);
        NOVA_CHECK(context, ring.CollectCompleted(SubmissionToken{7, 7}) == 0);
        NOVA_CHECK(context, ring.CollectCompleted(SubmissionToken{11, 7}) == 2);
        NOVA_CHECK(context, ring.UsedBytes() == 116);
        NOVA_CHECK(context, ring.CollectCompleted(SubmissionToken{12, 7}) == 1);
        NOVA_CHECK(context, ring.UsedBytes() == 100);
        NOVA_CHECK(context, ring.CollectCompleted(SubmissionToken{13, 7}) == 1);
        NOVA_CHECK(context, ring.UsedBytes() == 0 && ring.InFlightCount() == 0);
        ring.Release();
        NOVA_CHECK(context, !ring.IsValid());
    }
    NOVA_CHECK(context, allocator.ActiveBlocks() == 0);
}

void Gpu07SubmissionTokensAndFences(TestContext& context) {
    TestAllocator allocator;
    {
        auto created = MakeDevice(allocator.Context());
        NOVA_CHECK(context, created.IsOk());
        if (created.IsErr()) {
            return;
        }
        Unique<NullDevice> device = std::move(created.Value());
        const Result<FenceHandle> fence = device->CreateFence(5);
        NOVA_CHECK(context, fence.IsOk());
        if (fence.IsOk()) {
            const Result<u64> value = device->GetFenceValue(fence.Value());
            NOVA_CHECK(context, value.IsOk() && value.Value() == 5);
            NOVA_CHECK(context, device->DestroyFence(fence.Value()).IsOk());
            NOVA_CHECK(context, device->GetFenceValue(fence.Value()).Code() == ErrorCode::InvalidHandle);
        }
        const Result<SubmissionToken> token1 = SubmitEmpty(*device, allocator.Context());
        NOVA_CHECK(context, token1.IsOk() && token1.Value().value == 1 &&
                                   token1.Value().epoch == device->GetEpoch());
        if (token1.IsErr()) {
            return;
        }
        NOVA_CHECK(context, !device->IsComplete(token1.Value()));
        device->CompleteSubmissionsUpTo(0);
        NOVA_CHECK(context, !device->IsComplete(token1.Value()));
        device->CompleteSubmissionsUpTo(1);
        NOVA_CHECK(context, device->IsComplete(token1.Value()));
        const Result<SubmissionToken> token2 = SubmitEmpty(*device, allocator.Context());
        NOVA_CHECK(context, token2.IsOk() && token2.Value().value == 2);
        if (token2.IsOk()) {
            NOVA_CHECK(context, device->IsComplete(token1.Value()));
            NOVA_CHECK(context, !device->IsComplete(token2.Value()));
            NOVA_CHECK(context, device->WaitIdle().IsOk());
            NOVA_CHECK(context, device->IsComplete(token2.Value()));
        }
        NOVA_CHECK(context, !device->IsComplete(SubmissionToken{3, device->GetEpoch()}));
        NOVA_CHECK(context, !device->IsComplete(SubmissionToken{1, device->GetEpoch() + 1}));
        NOVA_CHECK(context, !device->IsComplete(SubmissionToken{0, device->GetEpoch()}));

        device->SimulateNextSubmitFailure(ErrorCode::OutOfMemory);
        const Result<SubmissionToken> failed = SubmitEmpty(*device, allocator.Context());
        NOVA_CHECK(context, failed.IsErr() && failed.Code() == ErrorCode::OutOfMemory);
        NOVA_CHECK(context, device->LastSubmittedToken().value == 2);
        NOVA_CHECK(context, device->Stats().submissionsFailed == 1);
        const Result<SubmissionToken> token3 = SubmitEmpty(*device, allocator.Context());
        NOVA_CHECK(context, token3.IsOk() && token3.Value().value == 3);
        NOVA_CHECK(context, device->Stats().submissionsSucceeded == 3 &&
                                   device->Stats().submissionsFailed == 1);
        CommandBuffer unsealed;
        const Result<SubmissionToken> rejectedUnsealed = device->Submit(unsealed);
        NOVA_CHECK(context, rejectedUnsealed.IsErr() && rejectedUnsealed.Code() == ErrorCode::InvalidState);
        NOVA_CHECK(context, device->LastSubmittedToken().value == 3);
        const Result<SubmissionToken> token4 = SubmitEmpty(*device, allocator.Context());
        NOVA_CHECK(context, token4.IsOk() && token4.Value().value == 4);
        NOVA_CHECK(context, device->Stats().submissionsFailed == 2);
    }
    NOVA_CHECK(context, allocator.ActiveBlocks() == 0);
}

struct DeletionProbe {
    u64 ids[16] = {};
    u64 backendIds[16] = {};
    size_t count = 0;
};

void DeletionCollectCallback(void* context, const DeletionRecord& record) noexcept {
    DeletionProbe* probe = static_cast<DeletionProbe*>(context);
    if (probe->count < 16) {
        probe->ids[probe->count] = record.id;
        probe->backendIds[probe->count] = record.backendObjectId;
        ++probe->count;
    }
}

void Gpu08DeferredDeletion(TestContext& context) {
    TestAllocator allocator;
    {
        DeferredDeletionQueue queue;
        NOVA_CHECK(context, queue.Initialize(allocator.Context(), 4).IsOk());
        NOVA_CHECK(context, queue.Enqueue(1, ResourceKind::Buffer, 0x11, 101, SubmissionToken{3, 1}).IsOk());
        NOVA_CHECK(context, queue.Enqueue(2, ResourceKind::Texture, 0x22, 102, SubmissionToken{3, 1}).IsOk());
        NOVA_CHECK(context, queue.Enqueue(3, ResourceKind::Sampler, 0x33, 103, SubmissionToken{3, 1}).IsOk());
        NOVA_CHECK(context, queue.Enqueue(4, ResourceKind::Buffer, 0x44, 104, SubmissionToken{4, 1}).IsOk());
        NOVA_CHECK(context, queue.Enqueue(1, ResourceKind::Buffer, 0x11, 101, SubmissionToken{3, 1}).Code() ==
                                   ErrorCode::AlreadyExists);
        NOVA_CHECK(context, queue.Enqueue(5, ResourceKind::Buffer, 0x55, 105, SubmissionToken{5, 1}).Code() ==
                                   ErrorCode::OutOfCapacity);
        NOVA_CHECK(context, queue.PendingCount() == 4 && queue.DestroyedCount() == 0 && queue.IsPending(0x11));
        DeletionProbe probe;
        NOVA_CHECK(context, queue.CollectCompleted(SubmissionToken{2, 1}, &DeletionCollectCallback, &probe) == 0);
        NOVA_CHECK(context, queue.CollectCompleted(SubmissionToken{99, 2}, &DeletionCollectCallback, &probe) == 0);
        NOVA_CHECK(context, queue.CollectCompleted(SubmissionToken{3, 1}, &DeletionCollectCallback, &probe) == 3);
        NOVA_CHECK(context, probe.count == 3 && probe.ids[0] == 1 && probe.ids[1] == 2 && probe.ids[2] == 3);
        NOVA_CHECK(context, probe.backendIds[0] == 101 && probe.backendIds[1] == 102 && probe.backendIds[2] == 103);
        NOVA_CHECK(context, queue.PendingCount() == 1 && queue.DestroyedCount() == 3 && queue.IsPending(0x44));
        NOVA_CHECK(context, queue.CollectCompleted(SubmissionToken{3, 1}, &DeletionCollectCallback, &probe) == 0);
        NOVA_CHECK(context, queue.CollectCompleted(SubmissionToken{4, 1}, &DeletionCollectCallback, &probe) == 1);
        NOVA_CHECK(context, probe.count == 4 && probe.ids[3] == 4);
        NOVA_CHECK(context, queue.DestroyAll(&DeletionCollectCallback, &probe) == 0);
        NOVA_CHECK(context, queue.Enqueue(5, ResourceKind::Buffer, 0x55, 105, SubmissionToken{}).IsOk());
        NOVA_CHECK(context, queue.DestroyAll(&DeletionCollectCallback, &probe) == 1);
        NOVA_CHECK(context, probe.count == 5 && probe.ids[4] == 5);
        queue.Reset();
        NOVA_CHECK(context, queue.RecordCount() == 0);
    }
    {
        auto created = MakeDevice(allocator.Context());
        NOVA_CHECK(context, created.IsOk());
        if (created.IsErr()) {
            return;
        }
        Unique<NullDevice> device = std::move(created.Value());
        BufferDesc desc;
        desc.usage = BufferUsage::Vertex | BufferUsage::CopyDst;
        desc.size = 64;
        const Result<BufferHandle> buffer = device->CreateBuffer(desc);
        NOVA_CHECK(context, buffer.IsOk());
        if (buffer.IsErr()) {
            return;
        }
        const Result<SubmissionToken> token1 = SubmitEmpty(*device, allocator.Context());
        const Result<SubmissionToken> token2 = SubmitEmpty(*device, allocator.Context());
        const Result<SubmissionToken> token3 = SubmitEmpty(*device, allocator.Context());
        NOVA_CHECK(context, token1.IsOk() && token2.IsOk() && token3.IsOk());
        if (token1.IsErr() || token2.IsErr() || token3.IsErr()) {
            return;
        }
        const u64 liveBefore = device->Stats().liveResources;
        const u64 destroyedBefore = device->Stats().resourcesDestroyed;
        NOVA_CHECK(context, device->DestroyBuffer(buffer.Value()).IsOk());
        NOVA_CHECK(context, device->GetBufferDesc(buffer.Value()).Code() == ErrorCode::InvalidHandle);
        NOVA_CHECK(context, device->LiveBufferCount() == 0);
        NOVA_CHECK(context, device->PendingDeferredCount() == 1);
        NOVA_CHECK(context, device->Stats().liveResources == liveBefore &&
                                   device->Stats().resourcesDestroyed == destroyedBefore);
        auto countDestroyedEvents = [&](u64 handleRaw) {
            u64 count = 0;
            const Span<const NullAuditEvent> log = device->AuditLog();
            for (size_t i = 0; i < log.Size(); ++i) {
                if (log[i].op == NullAuditOp::ResourceDestroyed && log[i].kind == ResourceKind::Buffer &&
                    log[i].handle == handleRaw) {
                    ++count;
                }
            }
            return count;
        };
        NOVA_CHECK(context, countDestroyedEvents(buffer.Value().value) == 0);
        device->CompleteSubmissionsUpTo(token1.Value().value);
        NOVA_CHECK(context, device->PendingDeferredCount() == 1 &&
                                   device->Stats().resourcesDestroyed == destroyedBefore);
        device->CompleteSubmissionsUpTo(token2.Value().value);
        NOVA_CHECK(context, device->PendingDeferredCount() == 1 &&
                                   device->Stats().resourcesDestroyed == destroyedBefore);
        device->CompleteSubmissionsUpTo(token3.Value().value);
        NOVA_CHECK(context, device->PendingDeferredCount() == 0 &&
                                   device->Stats().resourcesDestroyed == destroyedBefore + 1 &&
                                   device->Stats().liveResources == liveBefore - 1);
        NOVA_CHECK(context, countDestroyedEvents(buffer.Value().value) == 1);
        device->CollectGarbage();
        device->CompleteAllSubmissions();
        NOVA_CHECK(context, device->WaitIdle().IsOk());
        NOVA_CHECK(context, countDestroyedEvents(buffer.Value().value) == 1 &&
                                   device->Stats().resourcesDestroyed == destroyedBefore + 1);

        // Two resources retired by the same in-flight token are reclaimed in FIFO order.
        BufferDesc secondDesc = desc;
        secondDesc.size = 32;
        const Result<BufferHandle> first = device->CreateBuffer(desc);
        const Result<BufferHandle> second = device->CreateBuffer(secondDesc);
        NOVA_CHECK(context, first.IsOk() && second.IsOk());
        const Result<SubmissionToken> token4 = SubmitEmpty(*device, allocator.Context());
        NOVA_CHECK(context, token4.IsOk());
        if (first.IsOk() && second.IsOk() && token4.IsOk()) {
            const u64 destroyedBase = device->Stats().resourcesDestroyed;
            NOVA_CHECK(context, device->DestroyBuffer(first.Value()).IsOk());
            NOVA_CHECK(context, device->DestroyBuffer(second.Value()).IsOk());
            NOVA_CHECK(context, device->PendingDeferredCount() == 2);
            const Span<const NullAuditEvent> before = device->AuditLog();
            (void)before;
            device->CompleteSubmissionsUpTo(token4.Value().value);
            NOVA_CHECK(context, device->PendingDeferredCount() == 0 &&
                                       device->Stats().resourcesDestroyed == destroyedBase + 2);
            const Span<const NullAuditEvent> log = device->AuditLog();
            size_t firstIndex = static_cast<size_t>(-1);
            size_t secondIndex = static_cast<size_t>(-1);
            for (size_t i = 0; i < log.Size(); ++i) {
                if (log[i].op == NullAuditOp::ResourceDestroyed && log[i].kind == ResourceKind::Buffer) {
                    if (log[i].handle == first.Value().value) {
                        firstIndex = i;
                    }
                    if (log[i].handle == second.Value().value) {
                        secondIndex = i;
                    }
                }
            }
            NOVA_CHECK(context, firstIndex != static_cast<size_t>(-1) &&
                                       secondIndex != static_cast<size_t>(-1) && firstIndex < secondIndex);
        }
    }
    NOVA_CHECK(context, allocator.ActiveBlocks() == 0);
}

class LedgerProbeDevice final : public DeviceBase {
public:
    LedgerProbeDevice(AllocatorContext allocator, const DeviceDesc& desc) noexcept
        : DeviceBase(allocator, NullDevice::NullCaps(), desc) {}

    void AddComputePipeline(u64 bytes = 0) noexcept {
        TrackExternalResourceCreated(RhiResourceCategory::ComputePipeline, bytes);
    }
    void RemoveComputePipeline(u64 bytes = 0) noexcept {
        TrackExternalResourceDestroyed(RhiResourceCategory::ComputePipeline, bytes);
    }
    void DiscardBufferUnpublished(BufferHandle h) noexcept { DiscardUnpublished(h); }
    [[nodiscard]] bool ResetEpochForTest(u32 newEpoch) noexcept { return ResetResourceTablesForNewEpoch(newEpoch); }
    [[nodiscard]] static u32 NextEpochForTest() noexcept { return AllocateNextDeviceEpoch(); }
};

void Gpu09ResourceLedgerLifecycleAndPeaks(TestContext& context) {
    TestAllocator allocator;
    {
        auto created = MakeDevice(allocator.Context());
        NOVA_CHECK(context, created.IsOk());
        if (created.IsErr()) {
            return;
        }
        Unique<NullDevice> device = std::move(created.Value());

        // Zero-allocation query on fresh device.
        const uint64_t allocBeforeQuery = allocator.Attempts();
        const RhiResourceLedgerSnapshot initial = device->QueryResourceLedger();
        NOVA_CHECK(context, allocator.Attempts() == allocBeforeQuery);
        NOVA_CHECK(context, initial.deviceEpoch == device->GetEpoch());
        NOVA_CHECK(context, initial.totalLiveCount == 0 && initial.totalLiveBytes == 0 &&
                                   initial.totalPendingDeferredCount == 0 &&
                                   initial.totalPendingDeferredBytes == 0 &&
                                   initial.peakDeferredQueueDepth == 0 && initial.forcedDrainCount == 0 &&
                                   !initial.HasLeaks());

        // Buffers (100B + 256B = 356B).
        BufferDesc bDesc{};
        bDesc.usage = BufferUsage::Uniform | BufferUsage::CopyDst;
        bDesc.size = 100;
        const Result<BufferHandle> bufA = device->CreateBuffer(bDesc);
        bDesc.size = 256;
        const Result<BufferHandle> bufB = device->CreateBuffer(bDesc);
        NOVA_CHECK(context, bufA.IsOk() && bufB.IsOk());

        // Failed creation must not mutate ledger or peaks.
        BufferDesc badBuf{};
        badBuf.usage = BufferUsage::Vertex;
        badBuf.size = 0;
        NOVA_CHECK(context, device->CreateBuffer(badBuf).IsErr());

        // Texture (16x16 RGBA8 = 1024B) + TextureView (does not inflate Texture count).
        TextureDesc tDesc = ColorTextureDesc(16, 16, Format::RGBA8Unorm);
        const Result<TextureHandle> tex = device->CreateTexture(tDesc);
        NOVA_CHECK(context, tex.IsOk());
        TextureViewDesc tvDesc{};
        const Result<TextureViewHandle> view = device->CreateTextureView(tex.Value(), tvDesc);
        NOVA_CHECK(context, view.IsOk());

        // Samplers: deduplicated pair counts as 1 unique sampler; distinct adds a 2nd.
        SamplerDesc sDescA{};
        sDescA.minFilter = FilterMode::Linear;
        sDescA.magFilter = FilterMode::Linear;
        const Result<SamplerHandle> sampA1 = device->CreateSampler(sDescA);
        const Result<SamplerHandle> sampA2 = device->CreateSampler(sDescA);
        SamplerDesc sDescB{};
        sDescB.minFilter = FilterMode::Nearest;
        sDescB.magFilter = FilterMode::Nearest;
        const Result<SamplerHandle> sampB = device->CreateSampler(sDescB);
        NOVA_CHECK(context, sampA1.IsOk() && sampA2.IsOk() && sampA1.Value() == sampA2.Value() && sampB.IsOk());

        // BindGroupLayout + BindGroup.
        BindingLayoutEntry layoutEntries[3]{};
        layoutEntries[0].binding = 0;
        layoutEntries[0].type = BindingType::UniformBuffer;
        layoutEntries[0].visibility = ShaderStage::Vertex;
        layoutEntries[1].binding = 1;
        layoutEntries[1].type = BindingType::SampledTexture;
        layoutEntries[1].visibility = ShaderStage::Fragment;
        layoutEntries[2].binding = 2;
        layoutEntries[2].type = BindingType::Sampler;
        layoutEntries[2].visibility = ShaderStage::Fragment;
        BindGroupLayoutDesc bglDesc{};
        bglDesc.group = 0;
        bglDesc.entries = Span<const BindingLayoutEntry>(layoutEntries, 3);
        const Result<BindGroupLayoutHandle> bgl = device->CreateBindGroupLayout(bglDesc);
        NOVA_CHECK(context, bgl.IsOk());

        BindGroupEntry bgEntries[3]{};
        bgEntries[0].binding = 0;
        bgEntries[0].resource = BindGroupResource::FromBuffer(bufA.Value(), 0, 100);
        bgEntries[1].binding = 1;
        bgEntries[1].resource = BindGroupResource::FromTextureView(view.Value());
        bgEntries[2].binding = 2;
        bgEntries[2].resource = BindGroupResource::FromSampler(sampA1.Value());
        BindGroupDesc bgDesc{};
        bgDesc.layout = bgl.Value();
        bgDesc.entries = Span<const BindGroupEntry>(bgEntries, 3);
        const Result<BindGroupHandle> bg = device->CreateBindGroup(bgDesc);
        NOVA_CHECK(context, bg.IsOk());

        // Shaders + PipelineLayout + RenderPipeline.
        ShaderModuleDesc vsDesc = ShaderDesc(ShaderStage::Vertex);
        ShaderModuleDesc fsDesc = ShaderDesc(ShaderStage::Fragment);
        const u64 expectedShaderBytes =
                static_cast<u64>(vsDesc.source.Size()) + static_cast<u64>(fsDesc.source.Size());
        const Result<ShaderModuleHandle> vs = device->CreateShaderModule(vsDesc);
        const Result<ShaderModuleHandle> fs = device->CreateShaderModule(fsDesc);
        NOVA_CHECK(context, vs.IsOk() && fs.IsOk());

        BindGroupLayoutHandle bglList[1] = {bgl.Value()};
        PipelineLayoutDesc plDesc{};
        plDesc.layouts = Span<const BindGroupLayoutHandle>(bglList, 1);
        const Result<PipelineLayoutHandle> pl = device->CreatePipelineLayout(plDesc);
        NOVA_CHECK(context, pl.IsOk());

        ColorTargetState colorTarget{};
        colorTarget.format = Format::RGBA8Unorm;
        RenderPipelineDesc rpDesc{};
        rpDesc.layout = pl.Value();
        rpDesc.vertexShader = vs.Value();
        rpDesc.fragmentShader = fs.Value();
        rpDesc.colorTargets = Span<const ColorTargetState>(&colorTarget, 1);
        const Result<RenderPipelineHandle> rp = device->CreateRenderPipeline(rpDesc);
        NOVA_CHECK(context, rp.IsOk());

        // Swapchain (2 x 32x32 BGRA8 = 2 x 4096 = 8192 bytes of swapchain textures).
        NullSurface surface(Extent2D{32, 32}, Format::BGRA8Unorm);
        SwapchainDesc scDesc{};
        scDesc.surface = &surface;
        scDesc.imageCount = 2;
        scDesc.format = Format::BGRA8Unorm;
        scDesc.width = 32;
        scDesc.height = 32;
        const Result<SwapchainHandle> sc = device->CreateSwapchain(scDesc);
        NOVA_CHECK(context, sc.IsOk());

        const RhiResourceLedgerSnapshot peak = device->QueryResourceLedger();
        NOVA_CHECK(context, peak.HasLeaks());
        NOVA_CHECK(context, peak.At(RhiResourceCategory::Buffer).liveCount == 2 &&
                                   peak.At(RhiResourceCategory::Buffer).liveBytes == 356 &&
                                   peak.At(RhiResourceCategory::Buffer).peakCount == 2 &&
                                   peak.At(RhiResourceCategory::Buffer).peakBytes == 356 &&
                                   peak.At(RhiResourceCategory::Buffer).totalCreated == 2 &&
                                   peak.At(RhiResourceCategory::Buffer).totalDestroyed == 0);
        NOVA_CHECK(context, peak.At(RhiResourceCategory::Texture).liveCount == 3 &&
                                   peak.At(RhiResourceCategory::Texture).liveBytes == 1024 + 8192 &&
                                   peak.At(RhiResourceCategory::Texture).peakCount == 3 &&
                                   peak.At(RhiResourceCategory::Texture).peakBytes == 1024 + 8192);
        NOVA_CHECK(context, peak.At(RhiResourceCategory::Sampler).liveCount == 2 &&
                                   peak.At(RhiResourceCategory::Sampler).peakCount == 2 &&
                                   peak.At(RhiResourceCategory::Sampler).totalCreated == 2);
        NOVA_CHECK(context, peak.At(RhiResourceCategory::BindGroupLayout).liveCount == 1 &&
                                   peak.At(RhiResourceCategory::BindGroup).liveCount == 1 &&
                                   peak.At(RhiResourceCategory::ShaderModule).liveCount == 2 &&
                                   peak.At(RhiResourceCategory::ShaderModule).liveBytes == expectedShaderBytes &&
                                   peak.At(RhiResourceCategory::RenderPipeline).liveCount == 1 &&
                                   peak.At(RhiResourceCategory::Swapchain).liveCount == 1);
        NOVA_CHECK(context, peak.totalLiveCount == 13 &&
                                   peak.totalLiveBytes == 356 + 1024 + 8192 + expectedShaderBytes);

        // Release one reference of the deduplicated sampler: unique sampler stays live.
        NOVA_CHECK(context, device->DestroySampler(sampA2.Value()).IsOk());
        NOVA_CHECK(context, device->QueryResourceLedger().At(RhiResourceCategory::Sampler).liveCount == 2);

        // Destroy everything in reverse dependency order (device is idle -> immediate destroy).
        NOVA_CHECK(context, device->DestroySwapchain(sc.Value()).IsOk());
        NOVA_CHECK(context, device->DestroyRenderPipeline(rp.Value()).IsOk());
        NOVA_CHECK(context, device->DestroyPipelineLayout(pl.Value()).IsOk());
        NOVA_CHECK(context, device->DestroyShaderModule(fs.Value()).IsOk());
        NOVA_CHECK(context, device->DestroyShaderModule(vs.Value()).IsOk());
        NOVA_CHECK(context, device->DestroyBindGroup(bg.Value()).IsOk());
        NOVA_CHECK(context, device->DestroyBindGroupLayout(bgl.Value()).IsOk());
        NOVA_CHECK(context, device->DestroySampler(sampA1.Value()).IsOk());
        NOVA_CHECK(context, device->DestroySampler(sampB.Value()).IsOk());
        NOVA_CHECK(context, device->DestroyTextureView(view.Value()).IsOk());
        NOVA_CHECK(context, device->DestroyTexture(tex.Value()).IsOk());
        NOVA_CHECK(context, device->DestroyBuffer(bufB.Value()).IsOk());
        NOVA_CHECK(context, device->DestroyBuffer(bufA.Value()).IsOk());

        const RhiResourceLedgerSnapshot clean = device->QueryResourceLedger();
        NOVA_CHECK(context, !clean.HasLeaks());
        NOVA_CHECK(context, clean.totalLiveCount == 0 && clean.totalLiveBytes == 0 &&
                                   clean.totalPendingDeferredCount == 0 &&
                                   clean.totalPendingDeferredBytes == 0);
        // High-water marks persist after destruction.
        NOVA_CHECK(context, clean.At(RhiResourceCategory::Buffer).peakCount == 2 &&
                                   clean.At(RhiResourceCategory::Buffer).peakBytes == 356 &&
                                   clean.At(RhiResourceCategory::Buffer).totalCreated == 2 &&
                                   clean.At(RhiResourceCategory::Buffer).totalDestroyed == 2);
        NOVA_CHECK(context, clean.At(RhiResourceCategory::Texture).peakCount == 3 &&
                                   clean.At(RhiResourceCategory::Texture).peakBytes == 1024 + 8192 &&
                                   clean.At(RhiResourceCategory::Texture).totalCreated == 3 &&
                                   clean.At(RhiResourceCategory::Texture).totalDestroyed == 3);
        NOVA_CHECK(context, clean.At(RhiResourceCategory::Sampler).peakCount == 2 &&
                                   clean.At(RhiResourceCategory::Sampler).totalDestroyed == 2);
        NOVA_CHECK(context, clean.At(RhiResourceCategory::Swapchain).peakCount == 1 &&
                                   clean.At(RhiResourceCategory::Swapchain).totalDestroyed == 1);
    }

    // External category (ComputePipeline), DiscardUnpublished, and ResetResourceTablesForNewEpoch.
    {
        DeviceDesc desc{};
        desc.uploadRingBytes = 4096;
        LedgerProbeDevice probe(allocator.Context(), desc);
        NOVA_CHECK(context, probe.IsInitialized());
        probe.AddComputePipeline(2048);
        probe.AddComputePipeline(4096);
        const RhiResourceLedgerSnapshot compSnap = probe.QueryResourceLedger();
        NOVA_CHECK(context, compSnap.At(RhiResourceCategory::ComputePipeline).liveCount == 2 &&
                                   compSnap.At(RhiResourceCategory::ComputePipeline).liveBytes == 6144 &&
                                   compSnap.At(RhiResourceCategory::ComputePipeline).peakCount == 2 &&
                                   compSnap.At(RhiResourceCategory::ComputePipeline).peakBytes == 6144);
        probe.RemoveComputePipeline(2048);
        NOVA_CHECK(context, probe.QueryResourceLedger().At(RhiResourceCategory::ComputePipeline).liveCount == 1 &&
                                   probe.QueryResourceLedger().At(RhiResourceCategory::ComputePipeline).liveBytes ==
                                           4096);

        BufferDesc bDesc{};
        bDesc.usage = BufferUsage::Vertex | BufferUsage::CopyDst;
        bDesc.size = 512;
        const Result<BufferHandle> tempBuf = probe.CreateBuffer(bDesc);
        NOVA_CHECK(context, tempBuf.IsOk());
        probe.DiscardBufferUnpublished(tempBuf.Value());
        NOVA_CHECK(context, probe.QueryResourceLedger().At(RhiResourceCategory::Buffer).liveCount == 0 &&
                                   probe.QueryResourceLedger().At(RhiResourceCategory::Buffer).totalCreated == 1 &&
                                   probe.QueryResourceLedger().At(RhiResourceCategory::Buffer).totalDestroyed == 1);

        // Create a live buffer and reset to a new epoch.
        const Result<BufferHandle> epochBuf = probe.CreateBuffer(bDesc);
        NOVA_CHECK(context, epochBuf.IsOk());
        const u32 oldEpoch = probe.GetEpoch();
        const u32 newEpoch = LedgerProbeDevice::NextEpochForTest();
        NOVA_CHECK(context, newEpoch != 0 && newEpoch != oldEpoch);
        NOVA_CHECK(context, probe.ResetEpochForTest(newEpoch));
        const RhiResourceLedgerSnapshot postReset = probe.QueryResourceLedger();
        NOVA_CHECK(context, postReset.deviceEpoch == newEpoch && !postReset.HasLeaks() &&
                                   postReset.totalLiveCount == 0 && postReset.totalLiveBytes == 0 &&
                                   postReset.At(RhiResourceCategory::Buffer).totalCreated == 2 &&
                                   postReset.At(RhiResourceCategory::Buffer).totalDestroyed == 2 &&
                                   postReset.At(RhiResourceCategory::ComputePipeline).totalCreated == 2 &&
                                   postReset.At(RhiResourceCategory::ComputePipeline).totalDestroyed == 2);
    }
    NOVA_CHECK(context, allocator.ActiveBlocks() == 0);
}

void Gpu10DeferredBackpressureAndForcedFlush(TestContext& context) {
    TestAllocator allocator;
    // Standalone DeferredDeletionQueue backpressure, peak depth, and partial/full forced drain.
    {
        DeferredDeletionQueue queue;
        NOVA_CHECK(context, queue.Initialize(allocator.Context(), 4).IsOk());
        NOVA_CHECK(context, queue.UtilizationPercent() == 0 && !queue.IsBackpressured(75) &&
                                   queue.PeakDepth() == 0 && queue.ForcedDrainCount() == 0 &&
                                   queue.EnqueueRejectCount() == 0);

        NOVA_CHECK(context, queue.Enqueue(1, ResourceKind::Buffer, 0x101, 1, SubmissionToken{5, 1}, 512).IsOk());
        NOVA_CHECK(context, queue.Enqueue(2, ResourceKind::Texture, 0x102, 2, SubmissionToken{5, 1}, 2048).IsOk());
        NOVA_CHECK(context, queue.Enqueue(3, ResourceKind::ShaderModule, 0x103, 3, SubmissionToken{6, 1}, 128).IsOk());
        NOVA_CHECK(context, queue.PendingCount() == 3 && queue.PendingBytes() == 2688 &&
                                   queue.PeakDepth() == 3 && queue.UtilizationPercent() == 75 &&
                                   queue.IsBackpressured(75) && !queue.IsBackpressured(80));
        NOVA_CHECK(context, queue.PendingCountForCategory(RhiResourceCategory::Buffer) == 1 &&
                                   queue.PendingBytesForCategory(RhiResourceCategory::Buffer) == 512 &&
                                   queue.PendingCountForCategory(RhiResourceCategory::Texture) == 1 &&
                                   queue.PendingBytesForCategory(RhiResourceCategory::Texture) == 2048 &&
                                   queue.PendingCountForCategory(RhiResourceCategory::ShaderModule) == 1 &&
                                   queue.PendingBytesForCategory(RhiResourceCategory::ShaderModule) == 128);

        NOVA_CHECK(context, queue.Enqueue(4, ResourceKind::Buffer, 0x104, 4, SubmissionToken{6, 1}, 256).IsOk());
        NOVA_CHECK(context, queue.PendingCount() == 4 && queue.PeakDepth() == 4 &&
                                   queue.UtilizationPercent() == 100 && queue.IsBackpressured(100));

        // Full queue rejects without mutating pending accounting.
        NOVA_CHECK(context, queue.Enqueue(5, ResourceKind::Buffer, 0x105, 5, SubmissionToken{7, 1}, 64).Code() ==
                                   ErrorCode::OutOfCapacity);
        NOVA_CHECK(context, queue.EnqueueRejectCount() == 1 && queue.PendingCount() == 4 &&
                                   queue.PendingBytes() == 2944);

        // Partial forced drain removes oldest 2 in FIFO order.
        DeletionProbe probe{};
        NOVA_CHECK(context, queue.ForceDrainOldest(0, &DeletionCollectCallback, &probe) == 0 &&
                                   queue.ForcedDrainCount() == 0);
        NOVA_CHECK(context, queue.ForceDrainOldest(2, &DeletionCollectCallback, &probe) == 2);
        NOVA_CHECK(context, probe.count == 2 && probe.ids[0] == 1 && probe.ids[1] == 2);
        NOVA_CHECK(context, queue.PendingCount() == 2 && queue.PendingBytes() == 384 &&
                                   queue.PendingCountForCategory(RhiResourceCategory::Buffer) == 1 &&
                                   queue.PendingBytesForCategory(RhiResourceCategory::Buffer) == 256 &&
                                   queue.PendingCountForCategory(RhiResourceCategory::Texture) == 0 &&
                                   queue.PendingBytesForCategory(RhiResourceCategory::Texture) == 0 &&
                                   queue.ForcedDrainCount() == 1 && queue.PeakDepth() == 4);

        // Enqueue after partial drain compacts destroyed records with zero heap allocations.
        const uint64_t allocBeforeCompact = allocator.Attempts();
        NOVA_CHECK(context, queue.Enqueue(5, ResourceKind::Buffer, 0x105, 5, SubmissionToken{7, 1}, 64).IsOk());
        NOVA_CHECK(context, allocator.Attempts() == allocBeforeCompact);
        NOVA_CHECK(context, queue.PendingCount() == 3 && queue.PendingBytes() == 448);

        // Full forced drain clears remaining records in FIFO order; second call is a no-op.
        NOVA_CHECK(context, queue.ForceDrain(&DeletionCollectCallback, &probe) == 3);
        NOVA_CHECK(context, probe.count == 5 && probe.ids[2] == 3 && probe.ids[3] == 4 && probe.ids[4] == 5);
        NOVA_CHECK(context, queue.PendingCount() == 0 && queue.PendingBytes() == 0 &&
                                   queue.ForcedDrainCount() == 2 && queue.PeakDepth() == 4);
        NOVA_CHECK(context, queue.ForceDrain(&DeletionCollectCallback, &probe) == 0 &&
                                   queue.ForcedDrainCount() == 2);
    }

    // End-to-end DeviceBase deferred deletion backpressure & forced flush.
    {
        auto created = MakeDevice(allocator.Context());
        NOVA_CHECK(context, created.IsOk());
        if (created.IsErr()) {
            return;
        }
        Unique<NullDevice> device = std::move(created.Value());
        const Result<SubmissionToken> inFlight = SubmitEmpty(*device, allocator.Context());
        NOVA_CHECK(context, inFlight.IsOk());

        const size_t capacity = device->GetDeferredDeletionQueue().Capacity();
        NOVA_CHECK(context, capacity >= 32u);
        BufferDesc bDesc{};
        bDesc.usage = BufferUsage::Vertex | BufferUsage::CopyDst;
        bDesc.size = 64;

        for (size_t i = 0; i < capacity; ++i) {
            const Result<BufferHandle> h = device->CreateBuffer(bDesc);
            if (h.IsErr() || device->DestroyBuffer(h.Value()).IsErr()) {
                NOVA_CHECK(context, false);
                return;
            }
        }
        NOVA_CHECK(context, device->IsDeferredQueueBackpressured(75) && device->IsDeferredQueueBackpressured(100));

        // One more live buffer cannot enter the full deferred queue.
        const Result<BufferHandle> overflowBuf = device->CreateBuffer(bDesc);
        NOVA_CHECK(context, overflowBuf.IsOk());
        NOVA_CHECK(context, device->DestroyBuffer(overflowBuf.Value()).Code() == ErrorCode::OutOfCapacity);
        NOVA_CHECK(context, device->GetDeferredDeletionQueue().EnqueueRejectCount() == 1);

        const RhiResourceLedgerSnapshot saturated = device->QueryResourceLedger();
        NOVA_CHECK(context, saturated.At(RhiResourceCategory::Buffer).liveCount == 1 &&
                                   saturated.At(RhiResourceCategory::Buffer).liveBytes == 64 &&
                                   saturated.At(RhiResourceCategory::Buffer).pendingDeferredCount == capacity &&
                                   saturated.At(RhiResourceCategory::Buffer).pendingDeferredBytes == capacity * 64u &&
                                   saturated.peakDeferredQueueDepth == capacity &&
                                   saturated.forcedDrainCount == 0);

        // Partial forced flush relieves backpressure so overflowBuf can retire.
        const size_t partialDrained = device->ForceDrainOldestDeferredDeletions(16);
        NOVA_CHECK(context, partialDrained == 16);
        NOVA_CHECK(context, device->DestroyBuffer(overflowBuf.Value()).IsOk());
        const RhiResourceLedgerSnapshot midSnap = device->QueryResourceLedger();
        NOVA_CHECK(context, midSnap.forcedDrainCount == 1 &&
                                   midSnap.At(RhiResourceCategory::Buffer).liveCount == 0 &&
                                   midSnap.At(RhiResourceCategory::Buffer).pendingDeferredCount == capacity - 15u &&
                                   midSnap.At(RhiResourceCategory::Buffer).totalDestroyed == 16u);

        // Full forced flush drains the rest deterministically.
        const size_t restDrained = device->ForceDrainDeferredDeletions();
        NOVA_CHECK(context, restDrained == capacity - 15u);
        NOVA_CHECK(context, device->ForceDrainDeferredDeletions() == 0);
        const RhiResourceLedgerSnapshot drained = device->QueryResourceLedger();
        NOVA_CHECK(context, !drained.HasLeaks() && drained.totalLiveCount == 0 &&
                                   drained.totalPendingDeferredCount == 0 &&
                                   drained.totalPendingDeferredBytes == 0 &&
                                   drained.peakDeferredQueueDepth == capacity &&
                                   drained.forcedDrainCount == 2 &&
                                   drained.At(RhiResourceCategory::Buffer).totalCreated == capacity + 1u &&
                                   drained.At(RhiResourceCategory::Buffer).totalDestroyed == capacity + 1u);
    }
    NOVA_CHECK(context, allocator.ActiveBlocks() == 0);
}

void Gpu11DeviceLostDeferredDrainAndLeakAttrib(TestContext& context) {
    TestAllocator allocator;
    {
        auto created = MakeDevice(allocator.Context());
        NOVA_CHECK(context, created.IsOk());
        if (created.IsErr()) {
            return;
        }
        Unique<NullDevice> device = std::move(created.Value());

        BufferDesc b1Desc{};
        b1Desc.usage = BufferUsage::Vertex | BufferUsage::CopyDst;
        b1Desc.size = 128;
        BufferDesc b2Desc = b1Desc;
        b2Desc.size = 256;
        const Result<BufferHandle> retiredBuf = device->CreateBuffer(b1Desc);
        const Result<BufferHandle> leakedBuf = device->CreateBuffer(b2Desc);
        const Result<TextureHandle> leakedTex =
                device->CreateTexture(ColorTextureDesc(64, 64, Format::RGBA8Unorm));
        NOVA_CHECK(context, retiredBuf.IsOk() && leakedBuf.IsOk() && leakedTex.IsOk());

        const Result<SubmissionToken> token = SubmitEmpty(*device, allocator.Context());
        NOVA_CHECK(context, token.IsOk());
        NOVA_CHECK(context, device->DestroyBuffer(retiredBuf.Value()).IsOk());

        const RhiResourceLedgerSnapshot preLost = device->QueryResourceLedger();
        NOVA_CHECK(context, preLost.totalLiveCount == 2 && preLost.totalLiveBytes == 256 + 16384 &&
                                   preLost.totalPendingDeferredCount == 1 &&
                                   preLost.totalPendingDeferredBytes == 128 &&
                                   preLost.forcedDrainCount == 0);

        // Device loss forces immediate drain of pending deferred deletions while retaining
        // live resource leak attribution for post-mortem diagnostics.
        device->SimulateDeviceLost(ErrorCode::DeviceLost);
        const RhiResourceLedgerSnapshot postLost = device->QueryResourceLedger();
        NOVA_CHECK(context, device->PendingDeferredCount() == 0);
        NOVA_CHECK(context, postLost.totalPendingDeferredCount == 0 &&
                                   postLost.totalPendingDeferredBytes == 0 &&
                                   postLost.peakDeferredQueueDepth == 1 &&
                                   postLost.forcedDrainCount == 1);
        NOVA_CHECK(context, postLost.HasLeaks() && postLost.totalLiveCount == 2 &&
                                   postLost.totalLiveBytes == 256 + 16384 &&
                                   postLost.At(RhiResourceCategory::Buffer).liveCount == 1 &&
                                   postLost.At(RhiResourceCategory::Buffer).liveBytes == 256 &&
                                   postLost.At(RhiResourceCategory::Buffer).totalCreated == 2 &&
                                   postLost.At(RhiResourceCategory::Buffer).totalDestroyed == 1 &&
                                   postLost.At(RhiResourceCategory::Texture).liveCount == 1 &&
                                   postLost.At(RhiResourceCategory::Texture).liveBytes == 16384);

        char summary[512]{};
        const size_t written = device->FormatLeakSummary(summary, sizeof(summary));
        NOVA_CHECK(context, written > 0 && written == strlen(summary));
        NOVA_CHECK(context, strstr(summary, "status=LEAK") != nullptr &&
                                   strstr(summary, "pending=0") != nullptr &&
                                   strstr(summary, "forced_drains=1") != nullptr &&
                                   strstr(summary, "Buffer(live=1,bytes=256") != nullptr &&
                                   strstr(summary, "Texture(live=1,bytes=16384") != nullptr);
    }

    // Device loss with empty deferred queue must not spuriously increment forcedDrainCount.
    {
        auto created = MakeDevice(allocator.Context());
        NOVA_CHECK(context, created.IsOk());
        if (created.IsOk()) {
            created.Value()->SimulateDeviceLost(ErrorCode::DeviceLost);
            const RhiResourceLedgerSnapshot snap = created.Value()->QueryResourceLedger();
            NOVA_CHECK(context, snap.forcedDrainCount == 0 && !snap.HasLeaks());
        }
    }
    NOVA_CHECK(context, allocator.ActiveBlocks() == 0);
}

void Gpu12LeakSummaryFormattingAndBounds(TestContext& context) {
    TestAllocator allocator;
    {
        auto created = MakeDevice(allocator.Context());
        NOVA_CHECK(context, created.IsOk());
        if (created.IsErr()) {
            return;
        }
        Unique<NullDevice> device = std::move(created.Value());

        // Null / zero / single-byte edge cases.
        NOVA_CHECK(context, device->FormatLeakSummary(nullptr, 0) == 0);
        NOVA_CHECK(context, device->FormatLeakSummary(nullptr, 64) == 0);
        char tiny[4] = {0x5A, 0x5A, 0x5A, 0x5A};
        NOVA_CHECK(context, device->FormatLeakSummary(tiny, 0) == 0 && tiny[0] == 0x5A);
        NOVA_CHECK(context, device->FormatLeakSummary(tiny, 1) == 0 && tiny[0] == '\0' && tiny[1] == 0x5A);

        // Clean report uses zero heap allocations.
        char cleanBuf[512]{};
        const uint64_t allocBeforeFormat = allocator.Attempts();
        const size_t cleanLen = device->FormatLeakSummary(cleanBuf, sizeof(cleanBuf));
        NOVA_CHECK(context, allocator.Attempts() == allocBeforeFormat);
        NOVA_CHECK(context, cleanLen > 0 && cleanLen == strlen(cleanBuf) && cleanLen < sizeof(cleanBuf));
        NOVA_CHECK(context, strstr(cleanBuf, "rhi_ledger epoch=") != nullptr &&
                                   strstr(cleanBuf, "status=CLEAN") != nullptr &&
                                   strstr(cleanBuf, "live=0 live_bytes=0 pending=0 pending_bytes=0") != nullptr &&
                                   strstr(cleanBuf, "status=LEAK") == nullptr &&
                                   strstr(cleanBuf, " | ") == nullptr);

        // Create mixed live + pending deferred resources for full leak attribution summary.
        BufferDesc liveBufDesc{};
        liveBufDesc.usage = BufferUsage::Vertex | BufferUsage::CopyDst;
        liveBufDesc.size = 512;
        BufferDesc pendingBufDesc = liveBufDesc;
        pendingBufDesc.size = 128;
        const Result<BufferHandle> liveBuf = device->CreateBuffer(liveBufDesc);
        const Result<BufferHandle> pendingBuf = device->CreateBuffer(pendingBufDesc);
        const Result<TextureHandle> liveTex =
                device->CreateTexture(ColorTextureDesc(16, 16, Format::RGBA8Unorm));
        SamplerDesc sampDesc{};
        const Result<SamplerHandle> liveSamp = device->CreateSampler(sampDesc);
        NOVA_CHECK(context, liveBuf.IsOk() && pendingBuf.IsOk() && liveTex.IsOk() && liveSamp.IsOk());

        const Result<SubmissionToken> token = SubmitEmpty(*device, allocator.Context());
        NOVA_CHECK(context, token.IsOk());
        NOVA_CHECK(context, device->DestroyBuffer(pendingBuf.Value()).IsOk());

        char fullLeak[512]{};
        const uint64_t allocBeforeLeakFmt = allocator.Attempts();
        const size_t fullLen = device->FormatLeakSummary(fullLeak, sizeof(fullLeak));
        NOVA_CHECK(context, allocator.Attempts() == allocBeforeLeakFmt);
        NOVA_CHECK(context, fullLen > 0 && fullLen == strlen(fullLeak) && fullLen < sizeof(fullLeak));
        NOVA_CHECK(context, strstr(fullLeak, "status=LEAK") != nullptr &&
                                   strstr(fullLeak, "live=3 live_bytes=1536 pending=1 pending_bytes=128") != nullptr &&
                                   strstr(fullLeak, "Buffer(live=1,bytes=512,pending=1,pbytes=128,peak=2,created=2,destroyed=0)") != nullptr &&
                                   strstr(fullLeak, "Texture(live=1,bytes=1024,pending=0,pbytes=0,peak=1,created=1,destroyed=0)") != nullptr &&
                                   strstr(fullLeak, "Sampler(live=1,bytes=0,pending=0,pbytes=0,peak=1,created=1,destroyed=0)") != nullptr &&
                                   strstr(fullLeak, "Swapchain(") == nullptr &&
                                   strstr(fullLeak, "RenderPipeline(") == nullptr);

        // Bounded truncation safety across small capacities with trailing canary guard.
        const size_t caps[] = {2, 8, 16, 32, 64, 100};
        for (size_t c = 0; c < sizeof(caps) / sizeof(caps[0]); ++c) {
            const size_t cap = caps[c];
            char guarded[128];
            memset(guarded, 0x3F, sizeof(guarded));
            const size_t written = device->FormatLeakSummary(guarded, cap);
            NOVA_CHECK(context, written == cap - 1u && guarded[written] == '\0' && strlen(guarded) == written);
            NOVA_CHECK(context, memcmp(guarded, fullLeak, written) == 0);
            NOVA_CHECK(context, guarded[cap] == 0x3F && guarded[sizeof(guarded) - 1u] == 0x3F);
        }

        // Destroy remaining 3 live resources while token is still in-flight (queue depth 1 -> 4),
        // then complete all submissions -> clean zero-leak summary with peak_q=4.
        NOVA_CHECK(context, device->DestroySampler(liveSamp.Value()).IsOk());
        NOVA_CHECK(context, device->DestroyTexture(liveTex.Value()).IsOk());
        NOVA_CHECK(context, device->DestroyBuffer(liveBuf.Value()).IsOk());
        device->CompleteAllSubmissions();
        char postClean[512]{};
        const size_t postLen = device->FormatLeakSummary(postClean, sizeof(postClean));
        NOVA_CHECK(context, postLen > 0 && !device->QueryResourceLedger().HasLeaks() &&
                                   strstr(postClean, "status=CLEAN") != nullptr &&
                                   strstr(postClean, "live=0 live_bytes=0 pending=0 pending_bytes=0") != nullptr &&
                                   strstr(postClean, "peak_q=4") != nullptr);
    }
    NOVA_CHECK(context, allocator.ActiveBlocks() == 0);
}

void Gpu13SubmissionWrittenTrackingOomSafety(TestContext& context) {
    TestAllocator allocator;
    {
        auto created = MakeDevice(allocator.Context(), 16384);
        NOVA_CHECK(context, created.IsOk());
        if (created.IsErr()) {
            return;
        }
        Unique<NullDevice> device = std::move(created.Value());

        // Staging buffer (written) and unwritten buffer (for erase/split tests).
        BufferDesc stagingDesc{};
        stagingDesc.usage = BufferUsage::CopySrc | BufferUsage::CopyDst;
        stagingDesc.size = 1024;
        const Result<BufferHandle> stagingBuf = device->CreateBuffer(stagingDesc);
        const Result<BufferHandle> unwrittenBuf = device->CreateBuffer(stagingDesc);
        NOVA_CHECK(context, stagingBuf.IsOk() && unwrittenBuf.IsOk());
        if (stagingBuf.IsErr() || unwrittenBuf.IsErr()) {
            return;
        }
        u8 pixels[1024];
        memset(pixels, 0x5C, sizeof(pixels));
        NOVA_CHECK(context, device->WriteBuffer(stagingBuf.Value(), 0, Span<const u8>(pixels, sizeof(pixels))).IsOk());

        TextureDesc texDesc = ColorTextureDesc(16, 16, Format::RGBA8Unorm);
        texDesc.usage = TextureUsage::CopyDst | TextureUsage::Sampled | TextureUsage::ColorAttachment;
        const Result<TextureHandle> texA = device->CreateTexture(texDesc);
        const Result<TextureHandle> texB = device->CreateTexture(texDesc);
        const Result<TextureHandle> texC = device->CreateTexture(texDesc);
        const Result<TextureHandle> texSplit = device->CreateTexture(texDesc);
        const Result<TextureHandle> texPass = device->CreateTexture(texDesc);
        NOVA_CHECK(context, texA.IsOk() && texB.IsOk() && texC.IsOk() && texSplit.IsOk() && texPass.IsOk());
        if (texA.IsErr() || texB.IsErr() || texC.IsErr() || texSplit.IsErr() || texPass.IsErr()) {
            return;
        }
        const Result<TextureViewHandle> passView = device->CreateTextureView(texPass.Value(), TextureViewDesc{});
        NOVA_CHECK(context, passView.IsOk());
        if (passView.IsErr()) {
            return;
        }

        // Verify leak ledger tracks all live resources accurately prior to OOM faults.
        const RhiResourceLedgerSnapshot ledgerBefore = device->QueryResourceLedger();
        NOVA_CHECK(context, ledgerBefore.At(RhiResourceCategory::Buffer).liveCount == 2u &&
                                   ledgerBefore.At(RhiResourceCategory::Buffer).liveBytes == 2048u &&
                                   ledgerBefore.At(RhiResourceCategory::Texture).liveCount == 5u &&
                                   ledgerBefore.At(RhiResourceCategory::Texture).liveBytes == 5u * 1024u);

        auto makeCopyDesc = [](BufferHandle src, TextureHandle dst, Origin3D origin, Extent3D extent, u32 bytesPerRow,
                               u32 rowsPerImage) noexcept {
            BufferTextureCopy copy{};
            copy.buffer = src;
            copy.bufferOffset = 0u;
            copy.bytesPerRow = bytesPerRow;
            copy.rowsPerImage = rowsPerImage;
            copy.texture = dst;
            copy.mipLevel = 0u;
            copy.arrayLayer = 0u;
            copy.origin = origin;
            copy.extent = extent;
            return copy;
        };

        auto encodeFullCopy = [&](BufferHandle src, TextureHandle dst) -> Result<CommandBuffer> {
            CommandEncoder enc;
            CommandEncoderDescriptor encDesc{};
            encDesc.arenaCapacityBytes = 1024;
            const Result<void> init = enc.Initialize(*device, allocator.Context(), encDesc);
            if (init.IsErr()) {
                return Result<CommandBuffer>::Failure(init.GetError());
            }
            const Result<void> cp =
                    enc.CopyBufferToTexture(makeCopyDesc(src, dst, Origin3D{0, 0, 0}, Extent3D{16, 16, 1}, 64, 16));
            if (cp.IsErr()) {
                return Result<CommandBuffer>::Failure(cp.GetError());
            }
            return enc.Finish();
        };

        // 1. Single CopyBufferToTexture OOM: Submit must fail with OutOfMemory, never succeed
        // while leaving IsTextureSubresourceWritten == false, and leak 0 reservation blocks.
        Result<CommandBuffer> cbTexA = encodeFullCopy(stagingBuf.Value(), texA.Value());
        NOVA_CHECK(context, cbTexA.IsOk());
        if (cbTexA.IsErr()) {
            return;
        }
        const uint64_t blocksPreA = allocator.ActiveBlocks();
        const uint64_t bytesPreA = allocator.ActiveBytes();
        const u64 tokenPreA = device->LastSubmittedToken().value;
        allocator.FailNext();
        const Result<SubmissionToken> oomSubmitA = device->Submit(cbTexA.Value());
        allocator.AllowAll();
        NOVA_CHECK(context, oomSubmitA.IsErr() && oomSubmitA.Code() == ErrorCode::OutOfMemory);
        NOVA_CHECK(context, device->LastSubmittedToken().value == tokenPreA);
        NOVA_CHECK(context, !device->IsTextureSubresourceWritten(texA.Value(), 0, 0));
        NOVA_CHECK(context, allocator.ActiveBlocks() == blocksPreA && allocator.ActiveBytes() == bytesPreA);

        // Retry with allocation enabled -> succeeds and marks subresource written.
        const Result<SubmissionToken> okSubmitA = device->Submit(cbTexA.Value());
        NOVA_CHECK(context, okSubmitA.IsOk());
        NOVA_CHECK(context, device->IsTextureSubresourceWritten(texA.Value(), 0, 0));

        // Steady-state re-upload onto an already-covered full subresource requires 0 allocations.
        allocator.FailAll();
        const Result<SubmissionToken> steadyReupload = device->Submit(cbTexA.Value());
        allocator.AllowAll();
        NOVA_CHECK(context, steadyReupload.IsOk());
        NOVA_CHECK(context, device->IsTextureSubresourceWritten(texA.Value(), 0, 0));

        // 2. Multi-target rollback: texB reserves then texC OOMs -> texB's empty reservation rolls back.
        Result<CommandBuffer> cbTwoTex = Result<CommandBuffer>::Failure(Error{});
        {
            CommandEncoder enc;
            CommandEncoderDescriptor encDesc{};
            encDesc.arenaCapacityBytes = 1024;
            NOVA_CHECK(context, enc.Initialize(*device, allocator.Context(), encDesc).IsOk());
            NOVA_CHECK(context, enc.CopyBufferToTexture(makeCopyDesc(stagingBuf.Value(), texB.Value(),
                                                                     Origin3D{0, 0, 0}, Extent3D{16, 16, 1}, 64, 16))
                                        .IsOk());
            NOVA_CHECK(context, enc.CopyBufferToTexture(makeCopyDesc(stagingBuf.Value(), texC.Value(),
                                                                     Origin3D{0, 0, 0}, Extent3D{16, 16, 1}, 64, 16))
                                        .IsOk());
            cbTwoTex = enc.Finish();
        }
        NOVA_CHECK(context, cbTwoTex.IsOk());
        if (cbTwoTex.IsOk()) {
            const uint64_t blocksPreBC = allocator.ActiveBlocks();
            const uint64_t bytesPreBC = allocator.ActiveBytes();
            const u64 tokenPreBC = device->LastSubmittedToken().value;
            // Fail the 2nd allocation (texB succeeds, texC OOMs).
            allocator.FailOnAttempt(allocator.Attempts() + 2u);
            const Result<SubmissionToken> oomBC = device->Submit(cbTwoTex.Value());
            allocator.AllowAll();
            NOVA_CHECK(context, oomBC.IsErr() && oomBC.Code() == ErrorCode::OutOfMemory);
            NOVA_CHECK(context, device->LastSubmittedToken().value == tokenPreBC);
            NOVA_CHECK(context, !device->IsTextureSubresourceWritten(texB.Value(), 0, 0) &&
                                       !device->IsTextureSubresourceWritten(texC.Value(), 0, 0));
            NOVA_CHECK(context, allocator.ActiveBlocks() == blocksPreBC && allocator.ActiveBytes() == bytesPreBC);

            NOVA_CHECK(context, device->Submit(cbTwoTex.Value()).IsOk());
            NOVA_CHECK(context, device->IsTextureSubresourceWritten(texB.Value(), 0, 0) &&
                                       device->IsTextureSubresourceWritten(texC.Value(), 0, 0));
        }

        // 3. Multi-region CopyBufferToTexture in a single CB pre-reserves all regions before Publish.
        Result<CommandBuffer> cbSplitTex = Result<CommandBuffer>::Failure(Error{});
        {
            CommandEncoder enc;
            CommandEncoderDescriptor encDesc{};
            encDesc.arenaCapacityBytes = 1024;
            NOVA_CHECK(context, enc.Initialize(*device, allocator.Context(), encDesc).IsOk());
            NOVA_CHECK(context, enc.CopyBufferToTexture(makeCopyDesc(stagingBuf.Value(), texSplit.Value(),
                                                                     Origin3D{0, 0, 0}, Extent3D{8, 16, 1}, 32, 16))
                                        .IsOk());
            NOVA_CHECK(context, enc.CopyBufferToTexture(makeCopyDesc(stagingBuf.Value(), texSplit.Value(),
                                                                     Origin3D{8, 0, 0}, Extent3D{8, 16, 1}, 32, 16))
                                        .IsOk());
            cbSplitTex = enc.Finish();
        }
        NOVA_CHECK(context, cbSplitTex.IsOk());
        if (cbSplitTex.IsOk()) {
            allocator.FailAll();
            NOVA_CHECK(context, device->Submit(cbSplitTex.Value()).Code() == ErrorCode::OutOfMemory);
            allocator.AllowAll();
            NOVA_CHECK(context, !device->IsTextureSubresourceWritten(texSplit.Value(), 0, 0));
            NOVA_CHECK(context, device->Submit(cbSplitTex.Value()).IsOk());
            NOVA_CHECK(context, device->IsTextureSubresourceWritten(texSplit.Value(), 0, 0));
        }

        // 4. BeginRenderPass Clear+Store pre-reserves writtenRegions before Publish.
        Result<CommandBuffer> cbPass = Result<CommandBuffer>::Failure(Error{});
        {
            CommandEncoder enc;
            CommandEncoderDescriptor encDesc{};
            encDesc.arenaCapacityBytes = 1024;
            NOVA_CHECK(context, enc.Initialize(*device, allocator.Context(), encDesc).IsOk());
            RenderPassColorAttachment colorAtt{};
            colorAtt.view = passView.Value();
            colorAtt.loadOp = LoadOp::Clear;
            colorAtt.storeOp = StoreOp::Store;
            RenderPassDesc passDesc{};
            passDesc.colorAttachments = Span<const RenderPassColorAttachment>(&colorAtt, 1);
            NOVA_CHECK(context, enc.BeginRenderPass(passDesc).IsOk());
            NOVA_CHECK(context, enc.EndRenderPass().IsOk());
            cbPass = enc.Finish();
        }
        NOVA_CHECK(context, cbPass.IsOk());
        if (cbPass.IsOk()) {
            allocator.FailAll();
            NOVA_CHECK(context, device->Submit(cbPass.Value()).Code() == ErrorCode::OutOfMemory);
            allocator.AllowAll();
            NOVA_CHECK(context, !device->IsTextureSubresourceWritten(texPass.Value(), 0, 0));
            NOVA_CHECK(context, device->Submit(cbPass.Value()).IsOk());
            NOVA_CHECK(context, device->IsTextureSubresourceWritten(texPass.Value(), 0, 0));
        }

        // 5. EraseCommittedTextureRegion OOM safety: cutting center hole out of texA needs 4 remainder pieces.
        Result<CommandBuffer> cbErase = Result<CommandBuffer>::Failure(Error{});
        {
            CommandEncoder enc;
            CommandEncoderDescriptor encDesc{};
            encDesc.arenaCapacityBytes = 1024;
            NOVA_CHECK(context, enc.Initialize(*device, allocator.Context(), encDesc).IsOk());
            NOVA_CHECK(context, enc.CopyBufferToTexture(makeCopyDesc(unwrittenBuf.Value(), texA.Value(),
                                                                     Origin3D{4, 4, 0}, Extent3D{8, 8, 1}, 32, 8))
                                        .IsOk());
            cbErase = enc.Finish();
        }
        NOVA_CHECK(context, cbErase.IsOk());
        if (cbErase.IsOk()) {
            allocator.FailAll();
            NOVA_CHECK(context, device->Submit(cbErase.Value()).Code() == ErrorCode::OutOfMemory);
            allocator.AllowAll();
            NOVA_CHECK(context, device->IsTextureSubresourceWritten(texA.Value(), 0, 0));
            NOVA_CHECK(context, device->Submit(cbErase.Value()).IsOk());
            NOVA_CHECK(context, !device->IsTextureRegionWritten(texA.Value(), 0, 0, TextureAspect::Color,
                                                                Origin3D{4, 4, 0}, Extent3D{8, 8, 1}));
            NOVA_CHECK(context, device->IsTextureRegionWritten(texA.Value(), 0, 0, TextureAspect::Color,
                                                               Origin3D{0, 0, 0}, Extent3D{4, 16, 1}));
            NOVA_CHECK(context, device->IsTextureRegionWritten(texA.Value(), 0, 0, TextureAspect::Color,
                                                               Origin3D{12, 0, 0}, Extent3D{4, 16, 1}));
        }

        // 6. CopyBufferToBuffer split + self-copy OOM safety (SubtractBufferValidRange + MergeBufferValidRange).
        BufferDesc bufDesc{};
        bufDesc.usage = BufferUsage::CopySrc | BufferUsage::CopyDst;
        bufDesc.size = 256;
        const Result<BufferHandle> splitDst = device->CreateBuffer(bufDesc);
        NOVA_CHECK(context, splitDst.IsOk());
        if (splitDst.IsOk()) {
            NOVA_CHECK(context, device->WriteBuffer(splitDst.Value(), 0, Span<const u8>(pixels, 256)).IsOk());
            Result<CommandBuffer> cbBufSplit = Result<CommandBuffer>::Failure(Error{});
            {
                CommandEncoder enc;
                CommandEncoderDescriptor encDesc{};
                encDesc.arenaCapacityBytes = 1024;
                NOVA_CHECK(context, enc.Initialize(*device, allocator.Context(), encDesc).IsOk());
                NOVA_CHECK(context, enc.CopyBufferToBuffer(unwrittenBuf.Value(), 0, splitDst.Value(), 64, 64).IsOk());
                cbBufSplit = enc.Finish();
            }
            NOVA_CHECK(context, cbBufSplit.IsOk());
            if (cbBufSplit.IsOk()) {
                allocator.FailAll();
                NOVA_CHECK(context, device->Submit(cbBufSplit.Value()).Code() == ErrorCode::OutOfMemory);
                allocator.AllowAll();
                NOVA_CHECK(context, device->IsBufferRangeWritten(splitDst.Value(), 0, 256));
                NOVA_CHECK(context, device->Submit(cbBufSplit.Value()).IsOk());
                NOVA_CHECK(context, device->IsBufferRangeWritten(splitDst.Value(), 0, 64) &&
                                           !device->IsBufferRangeWritten(splitDst.Value(), 64, 64) &&
                                           device->IsBufferRangeWritten(splitDst.Value(), 128, 128));
            }
            // Self-copy from fragmented [0, 128) -> [128, 256) with zero scratch heap allocations in PublishSubmission.
            Result<CommandBuffer> cbSelfCopy = Result<CommandBuffer>::Failure(Error{});
            {
                CommandEncoder enc;
                CommandEncoderDescriptor encDesc{};
                encDesc.arenaCapacityBytes = 1024;
                NOVA_CHECK(context, enc.Initialize(*device, allocator.Context(), encDesc).IsOk());
                NOVA_CHECK(context, enc.CopyBufferToBuffer(splitDst.Value(), 0, splitDst.Value(), 128, 128).IsOk());
                cbSelfCopy = enc.Finish();
            }
            NOVA_CHECK(context, cbSelfCopy.IsOk());
            if (cbSelfCopy.IsOk()) {
                allocator.FailAll();
                NOVA_CHECK(context, device->Submit(cbSelfCopy.Value()).Code() == ErrorCode::OutOfMemory);
                allocator.AllowAll();
                NOVA_CHECK(context, device->Submit(cbSelfCopy.Value()).IsOk());
                NOVA_CHECK(context, device->IsBufferRangeWritten(splitDst.Value(), 0, 64) &&
                                           !device->IsBufferRangeWritten(splitDst.Value(), 64, 64) &&
                                           device->IsBufferRangeWritten(splitDst.Value(), 128, 64) &&
                                           !device->IsBufferRangeWritten(splitDst.Value(), 192, 64));
            }
            NOVA_CHECK(context, device->DestroyBuffer(splitDst.Value()).IsOk());
        }

        // Release remaining live resources and confirm clean ledger + zero leaks.
        NOVA_CHECK(context, device->DestroyTextureView(passView.Value()).IsOk());
        NOVA_CHECK(context, device->DestroyTexture(texPass.Value()).IsOk());
        NOVA_CHECK(context, device->DestroyTexture(texSplit.Value()).IsOk());
        NOVA_CHECK(context, device->DestroyTexture(texC.Value()).IsOk());
        NOVA_CHECK(context, device->DestroyTexture(texB.Value()).IsOk());
        NOVA_CHECK(context, device->DestroyTexture(texA.Value()).IsOk());
        NOVA_CHECK(context, device->DestroyBuffer(unwrittenBuf.Value()).IsOk());
        NOVA_CHECK(context, device->DestroyBuffer(stagingBuf.Value()).IsOk());
        device->CompleteAllSubmissions();
        const RhiResourceLedgerSnapshot finalSnap = device->QueryResourceLedger();
        NOVA_CHECK(context, !finalSnap.HasLeaks() && finalSnap.totalLiveCount == 0u &&
                                   finalSnap.totalPendingDeferredCount == 0u);
    }
    NOVA_CHECK(context, allocator.ActiveBlocks() == 0);
}

} // namespace

void RunResourceTests(TestContext& context) {
    RunCase(context, "GPU-01 buffer descriptor normalization and usage capacity", Gpu01NormalizeBufferDesc);
    RunCase(context, "GPU-02 upload range boundaries and rejection without ring advance",
            Gpu02UploadRangeValidation);
    RunCase(context, "GPU-03 texture normalization, mip recomputation and unsupported combos",
            Gpu03TextureDescAndMipChain);
    RunCase(context, "GPU-04 texture view subresource ranges and independence", Gpu04TextureViews);
    RunCase(context, "GPU-05 sampler validation and normalized content cache", Gpu05SamplerCache);
    RunCase(context, "GPU-06 upload ring alignment, wrap, in-flight protection and failure",
            Gpu06UploadRing);
    RunCase(context, "GPU-07 submission tokens and fence handles", Gpu07SubmissionTokensAndFences);
    RunCase(context, "GPU-08 fence-gated deferred deletion three-frame delay and FIFO reclamation",
            Gpu08DeferredDeletion);
    RunCase(context, "GPU-09 resource ledger lifecycle accounting and peak tracking",
            Gpu09ResourceLedgerLifecycleAndPeaks);
    RunCase(context, "GPU-10 deferred deletion backpressure, peak depth and forced flush",
            Gpu10DeferredBackpressureAndForcedFlush);
    RunCase(context, "GPU-11 device-lost deferred drain and post-loss leak attribution",
            Gpu11DeviceLostDeferredDrainAndLeakAttrib);
    RunCase(context, "GPU-12 leak detection summary formatting bounds and zero-leak report",
            Gpu12LeakSummaryFormattingAndBounds);
    RunCase(context, "GPU-13 submission written-region tracking OOM safety and ledger integrity",
            Gpu13SubmissionWrittenTrackingOomSafety);
}

} // namespace nova::rhi::test
