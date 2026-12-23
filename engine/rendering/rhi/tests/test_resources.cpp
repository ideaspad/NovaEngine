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
}

} // namespace nova::rhi::test
