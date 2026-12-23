#include "d3d12_device.hpp"
#include "tests/test_harness.hpp"
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>

namespace {
using namespace nova;
using namespace nova::rhi;

#define CHECK(test)                                                                                                    \
    do {                                                                                                               \
        if (!(test)) {                                                                                                 \
            printf("FAIL line=%d %s\n", __LINE__, #test);                                                              \
            return false;                                                                                              \
        }                                                                                                              \
    } while (0)

struct ShaderBytes {
    u8 data[65536]{};
    size_t size = 0;
};

bool ReadFileBytes(const char* path, ShaderBytes& out) {
    FILE* input = nullptr;
    CHECK(path && fopen_s(&input, path, "rb") == 0 && input);
    const size_t count = fread(out.data, 1, sizeof(out.data), input);
    const bool end = feof(input) != 0;
    fclose(input);
    CHECK(end && count > 0u);
    out.size = count;
    return true;
}

bool LoadShader(D3D12Device& device, const char* path, ShaderStage stage, ShaderModuleHandle& out) {
    ShaderBytes bytes{};
    CHECK(ReadFileBytes(path, bytes));
    ShaderModuleDesc desc{};
    desc.stage = stage;
    desc.entryPoint = stage == ShaderStage::Vertex ? "vertexMain"
                      : stage == ShaderStage::Fragment ? "fragmentMain"
                                                       : "computeMain";
    desc.source = StringView(reinterpret_cast<const char*>(bytes.data), bytes.size);
    auto shader = device.CreateShaderModule(desc);
    CHECK(shader.IsOk());
    out = shader.Value();
    return true;
}

// Public layout validation accepts arrays, but D3D12 rejects them when building
// the root signature. Rollback must work even if a submitted frame fills the
// deferred queue and no published resource can be destroyed yet.
bool CheckCreationRollback(D3D12Device& device, test::TestAllocator& alloc, BindGroupLayoutHandle& parent) {
    const BindingLayoutEntry entry{0, BindingType::UniformBuffer, ShaderStage::Vertex, 2};
    auto created = device.CreateBindGroupLayout({"array", 0, {&entry, 1}});
    CHECK(created.IsOk());
    parent = created.Value();
    const size_t capacity = device.GetDeferredDeletionQueue().Capacity();
    const size_t pending = device.PendingDeferredCount();
    CHECK(pending > 0 && pending < capacity);
    for (size_t n = pending; n < capacity; ++n) {
        auto filler = device.CreateBindGroupLayout({"filler", 0, {&entry, 1}});
        CHECK(filler.IsOk() && device.DestroyBindGroupLayout(filler.Value()).IsOk());
    }
    CHECK(device.PendingDeferredCount() == capacity);
    CHECK(device.DestroyBindGroupLayout(parent).Code() == ErrorCode::OutOfCapacity);
    const size_t live = device.LivePipelineLayoutCount();
    const size_t buffers = device.LiveBufferCount();
    for (u32 attempt = 0; attempt < 3; ++attempt) {
        auto failed = device.CreatePipelineLayout({"array", {&parent, 1}});
        CHECK(failed.IsErr() && failed.Code() == ErrorCode::InvalidState);
        CHECK(failed.GetError().message == "unsupported descriptor array or root budget");
        CHECK(device.LivePipelineLayoutCount() == live);
        CHECK(device.PendingDeferredCount() == capacity);

        // The uploads just retired left free public slots. Fail the next CPU
        // shadow allocation after D3D12 has acquired a native object slot.
        alloc.FailOnAttempt(alloc.Attempts() + 1);
        auto buffer =
            device.CreateBuffer({"shadow", BufferUsage::Vertex | BufferUsage::CopyDst, MemoryType::CPUToGPU, 256});
        alloc.AllowAll();
        CHECK(buffer.IsErr() && buffer.Code() == ErrorCode::OutOfMemory);
        CHECK(buffer.GetError().message == "buffer storage unavailable");
        CHECK(device.LiveBufferCount() == buffers);
        CHECK(device.PendingDeferredCount() == capacity);
    }
    printf("layout rollback 3/3 buffer rollback 3/3 full deferred queue=%zu layouts=%zu buffers=%zu\n", capacity,
           live, buffers);
    return true;
}

// G06 mesh DXIL. A 2x2 image exercises unaligned source rows, TEXCOORD1 uint4,
// two register spaces, indexed vertices, sampling, scissoring and top-left readback.
bool Mesh(D3D12Device& device, test::TestAllocator& alloc, const char* vsPath, const char* psPath) {
    TextureDesc texture{};
    texture.format = Format::RGBA8Unorm;
    texture.extent = {2, 2, 1};
    texture.mipLevels = 1;
    texture.usage = TextureUsage::Sampled | TextureUsage::CopyDst;
    auto src = device.CreateTexture(texture);
    texture.extent = {16, 16, 1};
    texture.usage = TextureUsage::ColorAttachment | TextureUsage::CopySrc;
    auto dst = device.CreateTexture(texture);
    CHECK(src.IsOk() && dst.IsOk());
    auto a = device.CreateTextureView(src.Value(), {});
    auto b = device.CreateTextureView(dst.Value(), {});
    auto sampler = device.CreateSampler({});
    CHECK(a.IsOk() && b.IsOk() && sampler.IsOk());
    const BindingLayoutEntry texLayout[]{{0, BindingType::SampledTexture, ShaderStage::Fragment},
                                         {1, BindingType::Sampler, ShaderStage::Fragment}};
    const BindingLayoutEntry cbLayout[]{{0, BindingType::UniformBuffer, ShaderStage::Vertex}};
    auto l0 = device.CreateBindGroupLayout({"texture", 0, {texLayout, 2}});
    auto l1 = device.CreateBindGroupLayout({"matrix", 1, {cbLayout, 1}});
    CHECK(l0.IsOk() && l1.IsOk());
    const BindGroupLayoutHandle layouts[]{l0.Value(), l1.Value()};
    auto layout = device.CreatePipelineLayout({"mesh", {layouts, 2}});
    CHECK(layout.IsOk());
    RenderPipelineDesc desc{};
    desc.layout = layout.Value();
    CHECK(LoadShader(device, vsPath, ShaderStage::Vertex, desc.vertexShader));
    CHECK(LoadShader(device, psPath, ShaderStage::Fragment, desc.fragmentShader));
    struct Vertex {
        float x, y;
        u32 rgba;
        float u, v;
    };
    const Vertex vertices[]{
        {-1, 1, UINT32_MAX, 0, 0}, {1, 1, UINT32_MAX, 1, 0}, {-1, -1, UINT32_MAX, 0, 1}, {1, -1, UINT32_MAX, 1, 1}};
    const u16 indices[]{0, 1, 2, 2, 1, 3};
    const float matrix[]{1, 0, 0, 0, 0, 1, 0, 0};
    const u8 colors[]{255, 0, 0, 255, 0, 255, 0, 255, 0, 0, 255, 255, 255, 255, 0, 255};
    const VertexBufferLayout vb{0, sizeof(Vertex), false};
    const VertexAttribute attrs[]{
        {0, 0, VertexFormat::Float32x2, 0}, {1, 0, VertexFormat::Uint8x4, 8}, {2, 0, VertexFormat::Float32x2, 12}};
    desc.vertexLayout = {{&vb, 1}, {attrs, 3}};
    desc.primitive.cullMode = CullMode::None;
    const ColorTargetState target{Format::RGBA8Unorm};
    desc.colorTargets = {&target, 1};
    auto pipeline = device.CreateRenderPipeline(desc);
    if (pipeline.IsErr())
        printf("PSO HRESULT=%08x\n", pipeline.GetError().position);
    CHECK(pipeline.IsOk());
    auto upload = [&](BufferUsage usage, const void* data, size_t size, BufferHandle& handle) {
        auto result = device.CreateBuffer({"upload", usage | BufferUsage::CopyDst, MemoryType::CPUToGPU, size});
        if (result.IsErr())
            return false;
        handle = result.Value();
        return device.WriteBuffer(handle, 0, {static_cast<const u8*>(data), size}).IsOk();
    };
    BufferHandle v{}, i{}, m{}, t{};
    CHECK(upload(BufferUsage::Vertex, vertices, sizeof(vertices), v));
    CHECK(upload(BufferUsage::Index, indices, sizeof(indices), i));
    CHECK(upload(BufferUsage::Uniform, matrix, sizeof(matrix), m));
    CHECK(upload(BufferUsage::CopySrc, colors, sizeof(colors), t));
    const BindGroupEntry tex[]{{0, BindGroupResource::FromTextureView(a.Value())},
                               {1, BindGroupResource::FromSampler(sampler.Value())}};
    const BindGroupEntry cb[]{{0, BindGroupResource::FromBuffer(m, 0, sizeof(matrix))}};
    auto g0 = device.CreateBindGroup({"tex", l0.Value(), {tex, 2}});
    auto g1 = device.CreateBindGroup({"cb", l1.Value(), {cb, 1}});
    CHECK(g0.IsOk() && g1.IsOk());
    CommandEncoder encoder;
    CHECK(encoder.Initialize(device, alloc.Context()).IsOk());
    BufferTextureCopy copy{};
    copy.buffer = t;
    copy.texture = src.Value();
    copy.extent = {2, 2, 1};
    copy.bytesPerRow = 8;
    copy.rowsPerImage = 2;
    CHECK(encoder.CopyBufferToTexture(copy).IsOk());
    RenderPassColorAttachment attachment{};
    attachment.view = b.Value();
    CHECK(encoder.BeginRenderPass({"mesh", {&attachment, 1}}).IsOk());
    CHECK(encoder.SetPipeline(pipeline.Value()).IsOk());
    CHECK(encoder.SetBindGroup(0, g0.Value()).IsOk());
    CHECK(encoder.SetBindGroup(1, g1.Value()).IsOk());
    CHECK(encoder.SetVertexBuffer(0, v).IsOk());
    CHECK(encoder.SetIndexBuffer(i, IndexFormat::Uint16).IsOk());
    CHECK(encoder.SetScissor({1, 1, 14, 14}).IsOk());
    CHECK(encoder.DrawIndexed(6).IsOk());
    CHECK(encoder.EndRenderPass().IsOk());
    auto commands = encoder.Finish();
    CHECK(commands.IsOk());
    auto submit = device.Submit(commands.Value());
    CHECK(submit.IsOk());
    CHECK(device.DestroyBuffer(v).IsOk() && device.DestroyBuffer(i).IsOk() && device.DestroyBuffer(t).IsOk());
    BindGroupLayoutHandle arrayLayout{};
    CHECK(CheckCreationRollback(device, alloc, arrayLayout));
    u8 pixels[16 * 16 * 4]{};
    CHECK(device.Readback(dst.Value(), {pixels, sizeof(pixels)}).IsOk());
    CHECK(device.IsComplete(submit.Value()));
    CHECK(device.PendingDeferredCount() == 0 && device.DestroyBindGroupLayout(arrayLayout).IsOk());
    auto retry = device.CreatePipelineLayout({"retry", {layouts, 2}});
    CHECK(retry.IsOk() && device.DestroyPipelineLayout(retry.Value()).IsOk());
    auto retryBuffer =
        device.CreateBuffer({"retry", BufferUsage::Vertex | BufferUsage::CopyDst, MemoryType::CPUToGPU, 256});
    CHECK(retryBuffer.IsOk() && device.DestroyBuffer(retryBuffer.Value()).IsOk());
    for (u32 y = 0; y < 16; ++y) {
        for (u32 x = 0; x < 16; ++x) {
            const u8* value = pixels + (y * 16 + x) * 4;
            const u8 black[]{0, 0, 0, 255};
            const u8* expected = x && y && x < 15 && y < 15 ? colors + ((y / 8) * 2 + x / 8) * 4 : black;
            if (memcmp(value, expected, 4)) {
                printf("pixel mismatch %u,%u actual %u,%u,%u,%u\n", x, y, value[0], value[1], value[2], value[3]);
                return false;
            }
        }
    }
    CHECK(device.DestroyBindGroup(g0.Value()).IsOk() && device.DestroyBindGroup(g1.Value()).IsOk());
    CHECK(device.DestroyBuffer(m).IsOk() && device.DestroySampler(sampler.Value()).IsOk());
    CHECK(device.DestroyRenderPipeline(pipeline.Value()).IsOk());
    CHECK(device.DestroyPipelineLayout(layout.Value()).IsOk());
    CHECK(device.DestroyBindGroupLayout(l0.Value()).IsOk() && device.DestroyBindGroupLayout(l1.Value()).IsOk());
    CHECK(device.DestroyShaderModule(desc.vertexShader).IsOk() &&
          device.DestroyShaderModule(desc.fragmentShader).IsOk());
    CHECK(device.DestroyTextureView(a.Value()).IsOk() && device.DestroyTextureView(b.Value()).IsOk());
    CHECK(device.DestroyTexture(src.Value()).IsOk() && device.DestroyTexture(dst.Value()).IsOk());
    printf("mesh DXIL four corners + scissor 256/256 pixels\n");
    return true;
}

// Compute DXIL dispatch + Dimension 1 (Normal) cache hit/miss check.
bool ComputeCheck(D3D12Device& device, D3D12Diagnostics& diag, const char* csPath) {
    ShaderBytes csBytes{};
    CHECK(ReadFileBytes(csPath, csBytes));
    constexpr u32 kCount = 64u;
    u32 initial[kCount]{};
    for (u32 i = 0; i < kCount; ++i)
        initial[i] = 1000u + i * 3u;
    auto bufRes = device.CreateBuffer(
        {"compute_uav", BufferUsage::Storage | BufferUsage::CopySrc | BufferUsage::CopyDst, MemoryType::GPUOnly,
         sizeof(initial)});
    CHECK(bufRes.IsOk());
    const BufferHandle buf = bufRes.Value();
    CHECK(device.WriteBuffer(buf, 0u, {reinterpret_cast<const u8*>(initial), sizeof(initial)}).IsOk());

    D3D12ComputeBinding binding{};
    binding.kind = D3D12ComputeBinding::Kind::StructuredUav;
    binding.shaderRegister = 0u;
    binding.registerSpace = 0u;
    binding.buffer = buf;
    binding.byteOffset = 0u;
    binding.byteSize = sizeof(initial);
    binding.structureByteStride = sizeof(u32);

    D3D12ComputePassDesc pass{};
    pass.dxilBytecode = {csBytes.data, csBytes.size};
    pass.bindings = {&binding, 1u};
    pass.groupCountX = kCount / 8u;
    pass.groupCountY = 1u;
    pass.groupCountZ = 1u;
    pass.emitUavBarriersAfter = true;

    const u64 rsHits0 = diag.computeRootSigCacheHits;
    const u64 rsMiss0 = diag.computeRootSigCacheMisses;
    const u64 psoHits0 = diag.computePsoCacheHits;
    const u64 psoMiss0 = diag.computePsoCacheMisses;

    auto execRes = device.ExecuteComputePasses({&pass, 1u});
    if (execRes.IsErr()) {
        printf("ComputeCheck err=%.*s hr=0x%08x\n", static_cast<int>(execRes.GetError().message.Size()),
               execRes.GetError().message.Data(), execRes.GetError().position);
    }
    CHECK(execRes.IsOk());
    CHECK(diag.computeRootSigCacheMisses == rsMiss0 + 1u);
    CHECK(diag.computePsoCacheMisses == psoMiss0 + 1u);
    CHECK(diag.computeRootSigCacheHits == rsHits0);
    CHECK(diag.computePsoCacheHits == psoHits0);
    CHECK(diag.computeRootSigCacheEntries >= 1u && diag.computePsoCacheEntries >= 1u);

    constexpr u32 kRepeatHits = 3u;
    for (u32 rep = 0u; rep < kRepeatHits; ++rep) {
        CHECK(device.ExecuteComputePasses({&pass, 1u}).IsOk());
    }
    CHECK(diag.computeRootSigCacheMisses == rsMiss0 + 1u);
    CHECK(diag.computePsoCacheMisses == psoMiss0 + 1u);
    CHECK(diag.computeRootSigCacheHits == rsHits0 + kRepeatHits);
    CHECK(diag.computePsoCacheHits == psoHits0 + kRepeatHits);

    u32 readback[kCount]{};
    CHECK(device.ReadbackBuffer(buf, 0u, {reinterpret_cast<u8*>(readback), sizeof(readback)}).IsOk());
    for (u32 i = 0; i < kCount; ++i) {
        if (readback[i] != initial[i] + 1u + kRepeatHits) {
            printf("compute mismatch [%u] actual=%u expected=%u\n", i, readback[i], initial[i] + 1u + kRepeatHits);
            return false;
        }
    }
    CHECK(device.DestroyBuffer(buf).IsOk());
    printf("compute DXIL 64/64 elements verified (cache misses=%llu/%llu hits=%llu/%llu entries=%u/%u)\n",
           static_cast<unsigned long long>(diag.computeRootSigCacheMisses),
           static_cast<unsigned long long>(diag.computePsoCacheMisses),
           static_cast<unsigned long long>(diag.computeRootSigCacheHits),
           static_cast<unsigned long long>(diag.computePsoCacheHits), diag.computeRootSigCacheEntries,
           diag.computePsoCacheEntries);
    return true;
}

// Dimension 2 (Boundary): bounded compute cache fill, LRU eviction, MRU hit retention, and multi-pass batch reuse.
bool ComputeCacheBoundaryEvictionCheck(D3D12Device& device, D3D12Diagnostics& diag, const char* csPath) {
    ShaderBytes csBytes{};
    CHECK(ReadFileBytes(csPath, csBytes));
    constexpr u32 kCount = 64u;
    u32 initial[kCount]{};
    u32 extraData[kCount]{};
    for (u32 i = 0; i < kCount; ++i) {
        initial[i] = 5000u + i * 5u;
        extraData[i] = i;
    }
    auto bufRes = device.CreateBuffer(
        {"cache_evict_uav", BufferUsage::Storage | BufferUsage::CopySrc | BufferUsage::CopyDst, MemoryType::GPUOnly,
         sizeof(initial)});
    auto extraRes = device.CreateBuffer(
        {"cache_evict_srv", BufferUsage::Storage | BufferUsage::CopySrc | BufferUsage::CopyDst, MemoryType::GPUOnly,
         sizeof(extraData)});
    CHECK(bufRes.IsOk() && extraRes.IsOk());
    const BufferHandle buf = bufRes.Value();
    const BufferHandle extraBuf = extraRes.Value();
    CHECK(device.WriteBuffer(buf, 0u, {reinterpret_cast<const u8*>(initial), sizeof(initial)}).IsOk());
    CHECK(device.WriteBuffer(extraBuf, 0u, {reinterpret_cast<const u8*>(extraData), sizeof(extraData)}).IsOk());

    auto makeBindings = [&](u32 variant, D3D12ComputeBinding (&out)[2]) {
        out[0] = {};
        out[0].kind = D3D12ComputeBinding::Kind::StructuredUav;
        out[0].shaderRegister = 0u;
        out[0].registerSpace = 0u;
        out[0].buffer = buf;
        out[0].byteOffset = 0u;
        out[0].byteSize = sizeof(initial);
        out[0].structureByteStride = sizeof(u32);

        out[1] = {};
        out[1].kind = D3D12ComputeBinding::Kind::StructuredSrv;
        out[1].shaderRegister = 1u + variant;
        out[1].registerSpace = 1u;
        out[1].buffer = extraBuf;
        out[1].byteOffset = 0u;
        out[1].byteSize = sizeof(extraData);
        out[1].structureByteStride = sizeof(u32);
    };

    constexpr u32 kOverfill = D3D12Device::kComputePsoCacheCapacity + 8u;
    const u64 rsEvict0 = diag.computeRootSigCacheEvictions;
    const u64 psoEvict0 = diag.computePsoCacheEvictions;
    u32 totalDispatches = 0u;

    for (u32 v = 0u; v < kOverfill; ++v) {
        D3D12ComputeBinding bindings[2]{};
        makeBindings(v, bindings);
        D3D12ComputePassDesc pass{};
        pass.dxilBytecode = {csBytes.data, csBytes.size};
        pass.bindings = {bindings, 2u};
        pass.groupCountX = kCount / 8u;
        pass.groupCountY = 1u;
        pass.groupCountZ = 1u;
        pass.emitUavBarriersAfter = true;
        CHECK(device.ExecuteComputePasses({&pass, 1u}).IsOk());
        ++totalDispatches;
        CHECK(diag.computeRootSigCacheEntries <= D3D12Device::kComputeRootSigCacheCapacity);
        CHECK(diag.computePsoCacheEntries <= D3D12Device::kComputePsoCacheCapacity);
    }

    CHECK(diag.computeRootSigCacheEntries == D3D12Device::kComputeRootSigCacheCapacity);
    CHECK(diag.computePsoCacheEntries == D3D12Device::kComputePsoCacheCapacity);
    CHECK(diag.computeRootSigCacheEvictions >= rsEvict0 + 8u);
    CHECK(diag.computePsoCacheEvictions >= psoEvict0 + 8u);

    // Re-running the 4 most-recently-used variants must produce 4 hits, 0 misses, 0 evictions.
    const u64 rsHitsBeforeMru = diag.computeRootSigCacheHits;
    const u64 rsMissBeforeMru = diag.computeRootSigCacheMisses;
    const u64 rsEvictBeforeMru = diag.computeRootSigCacheEvictions;
    const u64 psoHitsBeforeMru = diag.computePsoCacheHits;
    const u64 psoMissBeforeMru = diag.computePsoCacheMisses;
    const u64 psoEvictBeforeMru = diag.computePsoCacheEvictions;
    D3D12ComputeBinding batchBindings[4][2]{};
    D3D12ComputePassDesc batchPasses[4]{};
    for (u32 k = 0u; k < 4u; ++k) {
        makeBindings(kOverfill - 4u + k, batchBindings[k]);
        batchPasses[k].dxilBytecode = {csBytes.data, csBytes.size};
        batchPasses[k].bindings = {batchBindings[k], 2u};
        batchPasses[k].groupCountX = kCount / 8u;
        batchPasses[k].groupCountY = 1u;
        batchPasses[k].groupCountZ = 1u;
        batchPasses[k].emitUavBarriersAfter = true;
    }
    CHECK(device.ExecuteComputePasses({batchPasses, 4u}).IsOk());
    totalDispatches += 4u;
    CHECK(diag.computeRootSigCacheHits == rsHitsBeforeMru + 4u);
    CHECK(diag.computeRootSigCacheMisses == rsMissBeforeMru);
    CHECK(diag.computeRootSigCacheEvictions == rsEvictBeforeMru);
    CHECK(diag.computePsoCacheHits == psoHitsBeforeMru + 4u);
    CHECK(diag.computePsoCacheMisses == psoMissBeforeMru);
    CHECK(diag.computePsoCacheEvictions == psoEvictBeforeMru);

    // Re-running variant 0 (evicted by LRU) must cleanly miss & evict one older entry without leaking COM objects.
    const u64 rsMissBeforeOld = diag.computeRootSigCacheMisses;
    const u64 rsEvictBeforeOld = diag.computeRootSigCacheEvictions;
    const u64 psoMissBeforeOld = diag.computePsoCacheMisses;
    const u64 psoEvictBeforeOld = diag.computePsoCacheEvictions;
    D3D12ComputeBinding oldBindings[2]{};
    makeBindings(0u, oldBindings);
    D3D12ComputePassDesc oldPass{};
    oldPass.dxilBytecode = {csBytes.data, csBytes.size};
    oldPass.bindings = {oldBindings, 2u};
    oldPass.groupCountX = kCount / 8u;
    oldPass.groupCountY = 1u;
    oldPass.groupCountZ = 1u;
    oldPass.emitUavBarriersAfter = true;
    CHECK(device.ExecuteComputePasses({&oldPass, 1u}).IsOk());
    ++totalDispatches;
    CHECK(diag.computeRootSigCacheMisses == rsMissBeforeOld + 1u);
    CHECK(diag.computeRootSigCacheEvictions == rsEvictBeforeOld + 1u);
    CHECK(diag.computePsoCacheMisses == psoMissBeforeOld + 1u);
    CHECK(diag.computePsoCacheEvictions == psoEvictBeforeOld + 1u);
    CHECK(diag.computeRootSigCacheEntries == D3D12Device::kComputeRootSigCacheCapacity);
    CHECK(diag.computePsoCacheEntries == D3D12Device::kComputePsoCacheCapacity);

    u32 readback[kCount]{};
    CHECK(device.ReadbackBuffer(buf, 0u, {reinterpret_cast<u8*>(readback), sizeof(readback)}).IsOk());
    for (u32 i = 0; i < kCount; ++i) {
        if (readback[i] != initial[i] + totalDispatches) {
            printf("eviction compute mismatch [%u] actual=%u expected=%u\n", i, readback[i],
                   initial[i] + totalDispatches);
            return false;
        }
    }
    CHECK(device.DestroyBuffer(extraBuf).IsOk());
    CHECK(device.DestroyBuffer(buf).IsOk());
    printf("compute cache boundary eviction verified (cap=%u/%u dispatches=%u evictions=%llu/%llu hits=%llu/%llu)\n",
           D3D12Device::kComputeRootSigCacheCapacity, D3D12Device::kComputePsoCacheCapacity, totalDispatches,
           static_cast<unsigned long long>(diag.computeRootSigCacheEvictions),
           static_cast<unsigned long long>(diag.computePsoCacheEvictions),
           static_cast<unsigned long long>(diag.computeRootSigCacheHits),
           static_cast<unsigned long long>(diag.computePsoCacheHits));
    return true;
}

// Dimension 3 (non-fatal failures): OOB upload rejection, bad DXIL & invalid PSO rejection with ZERO D3D12 errors.
bool ExerciseInvalidInputsAndOob(D3D12Device& device, const D3D12Diagnostics& diag, const char* vsPath,
                                 const char* psPath, const char* csPath) {
    // 1. OOB buffer creation & WriteBuffer rejection + preservation of prior valid bytes.
    CHECK(device.CreateBuffer({"zero", BufferUsage::Uniform | BufferUsage::CopyDst, MemoryType::CPUToGPU, 0u}).IsErr());
    CHECK(device.CreateBuffer({"overflow", BufferUsage::Uniform | BufferUsage::CopyDst, MemoryType::CPUToGPU,
                               UINT64_MAX})
              .IsErr());

    auto bufRes = device.CreateBuffer(
        {"oob_buf", BufferUsage::Storage | BufferUsage::CopySrc | BufferUsage::CopyDst, MemoryType::CPUToGPU, 64u});
    CHECK(bufRes.IsOk());
    const BufferHandle buf = bufRes.Value();
    u8 pattern[64]{};
    for (u32 i = 0; i < 64u; ++i)
        pattern[i] = static_cast<u8>(0xA0u + (i & 0x3Fu));
    CHECK(device.WriteBuffer(buf, 0u, {pattern, sizeof(pattern)}).IsOk());

    // OOB writes: exact overflow, start past end, wraparound offset+size, empty write.
    const u8 badByte[8]{0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF};
    CHECK(device.WriteBuffer(buf, 60u, {badByte, 8u}).IsErr());
    CHECK(device.WriteBuffer(buf, 64u, {badByte, 1u}).IsErr());
    CHECK(device.WriteBuffer(buf, 128u, {badByte, 4u}).IsErr());
    CHECK(device.WriteBuffer(buf, UINT64_MAX - 4u, {badByte, 8u}).IsErr());
    CHECK(device.WriteBuffer(buf, 0u, {nullptr, 0u}).IsErr());

    // OOB ReadbackBuffer rejection.
    u8 rbOut[64]{};
    CHECK(device.ReadbackBuffer(buf, 60u, {rbOut, 8u}).IsErr());
    CHECK(device.ReadbackBuffer(buf, 64u, {rbOut, 4u}).IsErr());

    // Verify original valid 64 bytes survived untouched on GPU!
    CHECK(device.ReadbackBuffer(buf, 0u, {rbOut, sizeof(rbOut)}).IsOk());
    CHECK(memcmp(rbOut, pattern, sizeof(pattern)) == 0);

    // 2. Corrupt / malformed DXIL shader rejection (ZERO Debug Layer errors!).
    const char garbage[64]{"NOT_DXBC_GARBAGE_PAYLOAD_0123456789"};
    ShaderModuleDesc badShader{};
    badShader.stage = ShaderStage::Vertex;
    badShader.entryPoint = "vertexMain";
    badShader.source = StringView(garbage, sizeof(garbage));
    CHECK(device.CreateShaderModule(badShader).IsErr());

    u8 fakeDxbc[64]{};
    memcpy(fakeDxbc, "DXBC", 4u);
    badShader.source = StringView(reinterpret_cast<const char*>(fakeDxbc), sizeof(fakeDxbc));
    CHECK(device.CreateShaderModule(badShader).IsErr());

    // Truncated DXBC header.
    badShader.source = StringView(reinterpret_cast<const char*>(fakeDxbc), 16u);
    CHECK(device.CreateShaderModule(badShader).IsErr());

    // Stage mismatch and bad PSO tests when real DXIL shaders are provided.
    if (vsPath && psPath) {
        ShaderBytes vsBytes{}, psBytes{};
        CHECK(ReadFileBytes(vsPath, vsBytes));
        CHECK(ReadFileBytes(psPath, psBytes));

        // Corrupt DXBC container size field (offset 24).
        ShaderBytes corruptSize = vsBytes;
        corruptSize.data[24] ^= 0xFFu;
        badShader.stage = ShaderStage::Vertex;
        badShader.source = StringView(reinterpret_cast<const char*>(corruptSize.data), corruptSize.size);
        CHECK(device.CreateShaderModule(badShader).IsErr());

        // Stage mismatch: PS bytecode passed as Vertex, VS bytecode passed as Fragment/Compute.
        badShader.stage = ShaderStage::Vertex;
        badShader.source = StringView(reinterpret_cast<const char*>(psBytes.data), psBytes.size);
        CHECK(device.CreateShaderModule(badShader).IsErr());

        badShader.stage = ShaderStage::Fragment;
        badShader.source = StringView(reinterpret_cast<const char*>(vsBytes.data), vsBytes.size);
        CHECK(device.CreateShaderModule(badShader).IsErr());

        badShader.stage = ShaderStage::Compute;
        badShader.source = StringView(reinterpret_cast<const char*>(vsBytes.data), vsBytes.size);
        CHECK(device.CreateShaderModule(badShader).IsErr());

        // Load valid VS/PS + layout, then feed multiple invalid PSO descriptors.
        ShaderModuleHandle vsMod{}, psMod{};
        CHECK(LoadShader(device, vsPath, ShaderStage::Vertex, vsMod));
        CHECK(LoadShader(device, psPath, ShaderStage::Fragment, psMod));
        const BindingLayoutEntry texLayout[]{{0, BindingType::SampledTexture, ShaderStage::Fragment},
                                             {1, BindingType::Sampler, ShaderStage::Fragment}};
        const BindingLayoutEntry cbLayout[]{{0, BindingType::UniformBuffer, ShaderStage::Vertex}};
        auto l0 = device.CreateBindGroupLayout({"bad_pso_l0", 0, {texLayout, 2}});
        auto l1 = device.CreateBindGroupLayout({"bad_pso_l1", 1, {cbLayout, 1}});
        CHECK(l0.IsOk() && l1.IsOk());
        const BindGroupLayoutHandle layouts[]{l0.Value(), l1.Value()};
        auto pl = device.CreatePipelineLayout({"bad_pso_pl", {layouts, 2}});
        CHECK(pl.IsOk());

        const VertexBufferLayout vb{0, 20, false};
        const VertexAttribute goodAttrs[]{
            {0, 0, VertexFormat::Float32x2, 0}, {1, 0, VertexFormat::Uint8x4, 8}, {2, 0, VertexFormat::Float32x2, 12}};
        const ColorTargetState goodTarget{Format::RGBA8Unorm};

        const size_t psoCountBefore = device.LiveRenderPipelineCount();

        // Bad PSO A: unsupported MSAA sampleCount=4.
        RenderPipelineDesc pso{};
        pso.layout = pl.Value();
        pso.vertexShader = vsMod;
        pso.fragmentShader = psMod;
        pso.vertexLayout = {{&vb, 1}, {goodAttrs, 3}};
        pso.colorTargets = {&goodTarget, 1};
        pso.sampleCount = 4u;
        CHECK(device.CreateRenderPipeline(pso).IsErr());

        // Bad PSO B: no color targets and no depth format.
        pso.sampleCount = 1u;
        pso.colorTargets = {};
        CHECK(device.CreateRenderPipeline(pso).IsErr());

        // Bad PSO C: stencilEnabled without stencil format.
        pso.colorTargets = {&goodTarget, 1};
        pso.depthStencil.format = Format::D32Float;
        pso.depthStencil.stencilEnabled = true;
        CHECK(device.CreateRenderPipeline(pso).IsErr());

        // Bad PSO D: depthWriteEnabled without depth format.
        pso.depthStencil.format = Format::Undefined;
        pso.depthStencil.stencilEnabled = false;
        pso.depthStencil.depthWriteEnabled = true;
        CHECK(device.CreateRenderPipeline(pso).IsErr());

        // Bad PSO E: attribute references undeclared bufferSlot=5.
        pso.depthStencil.depthWriteEnabled = false;
        const VertexAttribute badSlotAttr[]{{0, 5, VertexFormat::Float32x2, 0}};
        pso.vertexLayout = {{&vb, 1}, {badSlotAttr, 1}};
        CHECK(device.CreateRenderPipeline(pso).IsErr());

        // Bad PSO F: duplicate attribute location=0.
        const VertexAttribute dupLocAttrs[]{{0, 0, VertexFormat::Float32x2, 0}, {0, 0, VertexFormat::Float32x2, 8}};
        pso.vertexLayout = {{&vb, 1}, {dupLocAttrs, 2}};
        CHECK(device.CreateRenderPipeline(pso).IsErr());

        // Bad PSO G: depth format passed as color target.
        pso.vertexLayout = {{&vb, 1}, {goodAttrs, 3}};
        const ColorTargetState depthAsColor{Format::D32Float};
        pso.colorTargets = {&depthAsColor, 1};
        CHECK(device.CreateRenderPipeline(pso).IsErr());

        // Bad PSO H: non-blendable R32Uint format with blend enabled.
        ColorTargetState nonBlendable{Format::R32Uint};
        nonBlendable.blend.enabled = true;
        pso.colorTargets = {&nonBlendable, 1};
        CHECK(device.CreateRenderPipeline(pso).IsErr());

        CHECK(device.LiveRenderPipelineCount() == psoCountBefore);

        CHECK(device.DestroyPipelineLayout(pl.Value()).IsOk());
        CHECK(device.DestroyBindGroupLayout(l0.Value()).IsOk() && device.DestroyBindGroupLayout(l1.Value()).IsOk());
        CHECK(device.DestroyShaderModule(vsMod).IsOk() && device.DestroyShaderModule(psMod).IsOk());
    }

    // 3. Invalid compute passes: bad DXIL + OOB compute binding + misaligned CBV/Raw/Structured + OOB dispatch.
    // Must fail preflight cleanly without polluting the compute cache (0 D3D12 errors).
    {
        const u64 rsHitsBefore = diag.computeRootSigCacheHits;
        const u64 rsMissBefore = diag.computeRootSigCacheMisses;
        const u64 rsEvictBefore = diag.computeRootSigCacheEvictions;
        const u32 rsEntriesBefore = diag.computeRootSigCacheEntries;
        const u64 psoHitsBefore = diag.computePsoCacheHits;
        const u64 psoMissBefore = diag.computePsoCacheMisses;
        const u64 psoEvictBefore = diag.computePsoCacheEvictions;
        const u32 psoEntriesBefore = diag.computePsoCacheEntries;

        D3D12ComputeBinding b{};
        b.kind = D3D12ComputeBinding::Kind::StructuredUav;
        b.buffer = buf;
        b.byteOffset = 0u;
        b.byteSize = 64u;
        b.structureByteStride = 4u;

        D3D12ComputePassDesc badPass{};
        badPass.dxilBytecode = {fakeDxbc, sizeof(fakeDxbc)};
        badPass.bindings = {&b, 1u};
        badPass.groupCountX = 1u;
        CHECK(device.ExecuteComputePasses({&badPass, 1u}).IsErr());

        if (csPath) {
            ShaderBytes csBytes{};
            CHECK(ReadFileBytes(csPath, csBytes));
            badPass.dxilBytecode = {csBytes.data, csBytes.size};

            // OOB compute binding (offset 32, size 64 > 64-byte logical buffer!).
            b.byteOffset = 32u;
            b.byteSize = 64u;
            CHECK(device.ExecuteComputePasses({&badPass, 1u}).IsErr());

            // Offset beyond logical buffer with byteSize=0.
            b.byteOffset = 128u;
            b.byteSize = 0u;
            CHECK(device.ExecuteComputePasses({&badPass, 1u}).IsErr());

            // Misaligned StructuredUav stride.
            b.byteOffset = 2u;
            b.byteSize = 8u;
            b.structureByteStride = 4u;
            CHECK(device.ExecuteComputePasses({&badPass, 1u}).IsErr());

            // Dispatch groupCountX == 0 rejected.
            b.byteOffset = 0u;
            b.byteSize = 64u;
            badPass.groupCountX = 0u;
            CHECK(device.ExecuteComputePasses({&badPass, 1u}).IsErr());

            // Dispatch groupCountX > 65535 (D3D12_CS_DISPATCH_MAX_THREAD_GROUPS_PER_DIMENSION) rejected.
            badPass.groupCountX = 65536u;
            CHECK(device.ExecuteComputePasses({&badPass, 1u}).IsErr());

            // Non-storage buffer bound as UAV rejected.
            auto nonStorageRes = device.CreateBuffer(
                {"non_storage", BufferUsage::Uniform | BufferUsage::CopyDst, MemoryType::CPUToGPU, 64u});
            CHECK(nonStorageRes.IsOk());
            b.buffer = nonStorageRes.Value();
            badPass.groupCountX = 1u;
            CHECK(device.ExecuteComputePasses({&badPass, 1u}).IsErr());
            CHECK(device.DestroyBuffer(nonStorageRes.Value()).IsOk());
        }

        CHECK(diag.computeRootSigCacheHits == rsHitsBefore);
        CHECK(diag.computeRootSigCacheMisses == rsMissBefore);
        CHECK(diag.computeRootSigCacheEvictions == rsEvictBefore);
        CHECK(diag.computeRootSigCacheEntries == rsEntriesBefore);
        CHECK(diag.computePsoCacheHits == psoHitsBefore);
        CHECK(diag.computePsoCacheMisses == psoMissBefore);
        CHECK(diag.computePsoCacheEvictions == psoEvictBefore);
        CHECK(diag.computePsoCacheEntries == psoEntriesBefore);
    }

    CHECK(device.DestroyBuffer(buf).IsOk());
    printf("oob upload + corrupt DXIL + bad PSO rejection verified (0 D3D12 errors)\n");
    return true;
}

// Dimension 2 (Boundary): 0x0 minimize, rapid DPI/resize storm, max in-flight frame saturation.
bool ExerciseBoundaryResizeAndInFlight(HWND window, D3D12Surface& surface, D3D12Device& device,
                                       D3D12Diagnostics& diagnostics, SwapchainHandle h, AllocatorContext allocator) {
    CHECK(diagnostics.dpi >= 96u);
    CHECK(surface.Dpi() >= 96u);

    // 1. 0x0 minimize boundary (real 0x0 client area -> Minimized state -> Acquire & Reconfigure(0,0) fail cleanly).
    CHECK(SetWindowPos(window, nullptr, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE));
    CHECK(surface.Extent().width == 0u && surface.Extent().height == 0u);
    CHECK(surface.State() == SurfaceState::Minimized);
    auto minAcq = device.AcquireNextImage(h);
    CHECK(minAcq.IsErr() && minAcq.GetError().code == ErrorCode::SurfaceLost);
    auto minReconf = device.ReconfigureSwapchain(h, 0u, 0u);
    CHECK(minReconf.IsErr() && minReconf.GetError().code == ErrorCode::SurfaceLost);

    // Restore from 0x0 minimize to 96x64 and verify clean swapchain recovery + exact readback.
    CHECK(SetWindowPos(window, nullptr, 0, 0, 96, 64, SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE));
    CHECK(surface.State() == SurfaceState::Active);
    CHECK(device.ReconfigureSwapchain(h, 96u, 64u).IsOk());

    // 2. Rapid DPI & odd-dimension resize storm (simulating 96/120/144/192 DPI steps + 1x1 + 257x129 + mid-acquire resize).
    struct Dim {
        int w;
        int h;
    };
    const Dim storm[]{{120, 90}, {144, 108}, {192, 144}, {1, 1}, {63, 37}, {257, 129}, {320, 180}, {48, 32}};
    const u32 resizesBefore = diagnostics.swapchainResizes;
    for (size_t i = 0; i < sizeof(storm) / sizeof(storm[0]); ++i) {
        if (i == 3u) {
            // Mid-acquire resize: acquire at 192x144, then resize to 1x1 before present -> stale present must fail cleanly!
            auto mid = device.AcquireNextImage(h);
            CHECK(mid.IsOk());
            const TextureHandle staleTex = mid.Value().texture;
            CHECK(SetWindowPos(window, nullptr, 0, 0, storm[i].w, storm[i].h,
                               SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE));
            CHECK(device.ReconfigureSwapchain(h, static_cast<u32>(storm[i].w), static_cast<u32>(storm[i].h)).IsOk());
            CHECK(device.GetTextureDesc(staleTex).IsErr());
            continue;
        }
        CHECK(SetWindowPos(window, nullptr, 0, 0, storm[i].w, storm[i].h, SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE));
        CHECK(device.ReconfigureSwapchain(h, static_cast<u32>(storm[i].w), static_cast<u32>(storm[i].h)).IsOk());
    }
    CHECK(diagnostics.swapchainResizes >= resizesBefore + 8u);

    // 3. Max in-flight frames saturation (12 consecutive submissions without WaitIdle -> wraps 8-slot Frame ring!).
    // Each submission executes both a render pass clear (matching optimized clear value 0,0,0,1 for 0 warnings)
    // and a distinct CopyBufferToBuffer write into a 12-slot verification buffer read back after WaitIdle.
    TextureDesc rtDesc{};
    rtDesc.format = Format::RGBA8Unorm;
    rtDesc.extent = {32u, 32u, 1u};
    rtDesc.mipLevels = 1u;
    rtDesc.usage = TextureUsage::ColorAttachment | TextureUsage::CopySrc;
    auto rtRes = device.CreateTexture(rtDesc);
    CHECK(rtRes.IsOk());
    auto rtView = device.CreateTextureView(rtRes.Value(), {});
    CHECK(rtView.IsOk());

    auto srcBufRes =
        device.CreateBuffer({"inflight_src", BufferUsage::CopySrc | BufferUsage::CopyDst, MemoryType::CPUToGPU, 48u});
    auto dstBufRes =
        device.CreateBuffer({"inflight_dst", BufferUsage::CopySrc | BufferUsage::CopyDst, MemoryType::GPUOnly, 48u});
    CHECK(srcBufRes.IsOk() && dstBufRes.IsOk());
    u32 srcWords[12]{};
    for (u32 k = 0; k < 12u; ++k)
        srcWords[k] = 0x51A00000u + k;
    CHECK(device.WriteBuffer(srcBufRes.Value(), 0u, {reinterpret_cast<const u8*>(srcWords), sizeof(srcWords)}).IsOk());

    SubmissionToken tokens[12]{};
    for (u32 k = 0; k < 12u; ++k) {
        CommandEncoder enc;
        CHECK(enc.Initialize(device, allocator).IsOk());
        CHECK(enc.CopyBufferToBuffer(srcBufRes.Value(), k * sizeof(u32), dstBufRes.Value(), k * sizeof(u32),
                                     sizeof(u32))
                  .IsOk());
        RenderPassColorAttachment color{};
        color.view = rtView.Value();
        color.clearValue = {0.0f, 0.0f, 0.0f, 1.0f};
        RenderPassDesc rp{};
        rp.colorAttachments = {&color, 1u};
        CHECK(enc.BeginRenderPass(rp).IsOk());
        CHECK(enc.EndRenderPass().IsOk());
        auto cb = enc.Finish();
        CHECK(cb.IsOk());
        auto tok = device.Submit(cb.Value());
        CHECK(tok.IsOk());
        tokens[k] = tok.Value();
        if (k > 0u)
            CHECK(tokens[k].value > tokens[k - 1u].value && tokens[k].epoch == tokens[k - 1u].epoch);
    }
    CHECK(device.WaitIdle().IsOk());
    for (u32 k = 0; k < 12u; ++k)
        CHECK(device.IsComplete(tokens[k]));

    u32 dstWords[12]{};
    CHECK(device.ReadbackBuffer(dstBufRes.Value(), 0u, {reinterpret_cast<u8*>(dstWords), sizeof(dstWords)}).IsOk());
    for (u32 k = 0; k < 12u; ++k)
        CHECK(dstWords[k] == srcWords[k]);

    u8 rtPixels[32 * 32 * 4]{};
    CHECK(device.Readback(rtRes.Value(), {rtPixels, sizeof(rtPixels)}).IsOk());
    CHECK(rtPixels[0] == 0u && rtPixels[1] == 0u && rtPixels[2] == 0u && rtPixels[3] == 255u);

    CHECK(device.DestroyBuffer(srcBufRes.Value()).IsOk());
    CHECK(device.DestroyBuffer(dstBufRes.Value()).IsOk());
    CHECK(device.DestroyTextureView(rtView.Value()).IsOk());
    CHECK(device.DestroyTexture(rtRes.Value()).IsOk());

    // Restore window back to 64x64 and reconfigure cleanly.
    CHECK(SetWindowPos(window, nullptr, 0, 0, 64, 64, SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE));
    CHECK(device.ReconfigureSwapchain(h, 64u, 64u).IsOk());
    printf("boundary 0x0 minimize + %u rapid DPI/resizes + 12 max in-flight submits verified\n",
           diagnostics.swapchainResizes);
    return true;
}

struct Generation {
    SubmissionToken token;
    TextureHandle texture;
    SwapchainHandle chain;
    BufferHandle buffer;
};

#if defined(NOVA_D3D12_LOCAL_RECOVERY_TEST)
bool VerifyLostStateContract(D3D12Device& device, const Generation& previous, const CommandBuffer& commands) {
    CHECK(device.IsLost());
#if !defined(NOVA_SHIPPING) || !NOVA_SHIPPING
    u64 startTicks = 1, endTicks = 1, frequencyHz = 1;
    CHECK(device.PollTimestamps(previous.token, startTicks, endTicks, frequencyHz) ==
          D3D12Device::TimestampStatus::Lost);
    CHECK(!startTicks && !endTicks && !frequencyHz);
#endif
    CHECK(!device.IsComplete(previous.token));
    const auto submit = device.Submit(commands);
    CHECK(submit.IsErr() && submit.GetError().code == ErrorCode::DeviceLost);
    const auto acquire = device.AcquireNextImage(previous.chain);
    CHECK(acquire.IsErr() && acquire.GetError().code == ErrorCode::DeviceLost);
    const auto reconf = device.ReconfigureSwapchain(previous.chain, 64u, 64u);
    CHECK(reconf.IsErr() && reconf.GetError().code == ErrorCode::DeviceLost);
    u8 pixels[64 * 64 * 4]{};
    const auto read = device.Readback(previous.texture, {pixels, sizeof(pixels)});
    CHECK(read.IsErr() && read.GetError().code == ErrorCode::DeviceLost);
    const auto wait = device.WaitIdle();
    CHECK(wait.IsErr() && wait.GetError().code == ErrorCode::DeviceLost);
    const auto createBuf =
        device.CreateBuffer({"lost_buf", BufferUsage::Uniform | BufferUsage::CopyDst, MemoryType::CPUToGPU, 64u});
    CHECK(createBuf.IsErr() && createBuf.GetError().code == ErrorCode::DeviceLost);
    const u8 byte[4]{1, 2, 3, 4};
    if (previous.buffer.IsValid()) {
        const auto wb = device.WriteBuffer(previous.buffer, 0u, {byte, sizeof(byte)});
        CHECK(wb.IsErr() && wb.GetError().code == ErrorCode::DeviceLost);
    }
    return true;
}

bool RetireByDeviceRemoved(D3D12Device& device, D3D12Diagnostics& log, Generation previous,
                           const CommandBuffer& commands) {
    CHECK(device.WaitIdle().IsOk() && device.IsComplete(previous.token));
    CHECK(device.GetTextureDesc(previous.texture).IsOk());
    auto removed = device.RemoveLocalTestDevice();
    if (removed.IsErr()) {
        printf("RemoveLocalTestDevice failed 0x%08x\n", removed.GetError().position);
        return false;
    }
    const ULONGLONG start = GetTickCount64();
    do {
        device.Poll();
        if (device.IsLost())
            break;
        Sleep(1);
    } while (GetTickCount64() - start < 2000);
    printf("removed epoch=%u reason=0x%08lx lost=%u presents=%u dredCaptured=%u dredBcHr=0x%08lx dredPfHr=0x%08lx "
           "dredNodes=%u dredTotalOps=%u dredCompletedOps=%u dredLastOp=%u dredCmdList=\"%s\" faultVA=0x%llx\n",
           previous.token.epoch, static_cast<unsigned long>(log.removedReason), static_cast<unsigned>(device.IsLost()),
           log.presents, static_cast<unsigned>(log.dredCaptured), static_cast<unsigned long>(log.dredAutoBreadcrumbsHr),
           static_cast<unsigned long>(log.dredPageFaultHr), log.dredNodeCount, log.dredTotalOps, log.dredCompletedOps,
           log.dredLastOp, log.dredLastCommandList, static_cast<unsigned long long>(log.faultAddress));
    CHECK(device.IsLost() && FAILED(log.removedReason));
    CHECK(log.computeRootSigCacheEntries == 0u && log.computePsoCacheEntries == 0u);
    if (log.computePsoCacheMisses > 0u)
        CHECK(log.computeCacheFlushes >= 1u);
    if (log.validation) {
        // Live DRED API query must succeed (S_OK) on both auto-breadcrumbs and page fault outputs.
        // Note: synthetic CPU-side ID3D12Device5::RemoveDevice() on Windows 10 19041 does not trigger
        // a hardware WDDM TDR, so pHeadAutoBreadcrumbNode may legitimately be empty (0 nodes).
        CHECK(log.dredCaptured && SUCCEEDED(log.dredAutoBreadcrumbsHr) && SUCCEEDED(log.dredPageFaultHr));
    }
    return VerifyLostStateContract(device, previous, commands);
}

bool RetireByDeviceReset(D3D12Device& device, D3D12Diagnostics& log, SwapchainHandle h, AllocatorContext allocator,
                         Generation& outPrevious) {
    auto image = device.AcquireNextImage(h);
    CHECK(image.IsOk());
    CommandEncoder encoder;
    CHECK(encoder.Initialize(device, allocator).IsOk());
    RenderPassColorAttachment color{};
    color.view = image.Value().view;
    color.clearValue = {0.25f, 0.5f, 0.75f, 1.0f};
    RenderPassDesc pass{};
    pass.colorAttachments = {&color, 1u};
    CHECK(encoder.BeginRenderPass(pass).IsOk());
    CHECK(encoder.EndRenderPass().IsOk());
    auto commands = encoder.Finish();
    CHECK(commands.IsOk());
    auto submit = device.Submit(commands.Value());
    CHECK(submit.IsOk());

    CHECK(device.InjectLocalTestDeviceReset().IsOk());
    const auto pres = device.Present(h, image.Value(), submit.Value());
    CHECK(pres.IsErr() && pres.GetError().code == ErrorCode::DeviceLost);
    CHECK(device.IsLost() && log.removedReason == DXGI_ERROR_DEVICE_RESET);
    CHECK(log.computeRootSigCacheEntries == 0u && log.computePsoCacheEntries == 0u);
    if (log.computePsoCacheMisses > 0u)
        CHECK(log.computeCacheFlushes >= 1u);
    outPrevious = {submit.Value(), image.Value().texture, h, BufferHandle{}};
    printf("reset epoch=%u reason=0x%08lx lost=%u presents=%u\n", submit.Value().epoch,
           static_cast<unsigned long>(log.removedReason), static_cast<unsigned>(device.IsLost()), log.presents);
    return VerifyLostStateContract(device, outPrevious, commands.Value());
}
#endif

enum class RecoveryMode : u8 {
    None = 0,
    DeviceRemoved,
    DeviceReset,
};

bool Exercise(HWND window, D3D12Diagnostics& diagnostics, test::TestAllocator& alloc, bool validation,
              const char* vsPath, const char* psPath, const char* csPath, Generation* retired = nullptr,
              RecoveryMode mode = RecoveryMode::None) {
    (void)mode;
    const AllocatorContext allocator = alloc.Context();
    D3D12Surface surface(window);
    D3D12Device device(allocator);
    const auto open = device.Open(surface, diagnostics, validation);
    if (open.IsErr()) {
        const auto e = open.GetError();
        printf("D3D12 unavailable: %.*s (0x%08x)\n", static_cast<int>(e.message.Size()), e.message.Data(), e.position);
        return false;
    }
    CHECK(device.GetBackendType() == BackendType::D3D12 && diagnostics.bindingTier >= 2 &&
          diagnostics.validation == validation && diagnostics.suppressedMessages == 0u);
    SwapchainDesc desc{};
    desc.surface = &surface;
    desc.format = Format::RGBA8Unorm;
    desc.vsync = false;
    desc.imageCount = 1;
    CHECK(device.CreateSwapchain(desc).IsErr());
    desc.imageCount = 9;
    CHECK(device.CreateSwapchain(desc).IsErr());
    desc.imageCount = 3;
    auto chain = device.CreateSwapchain(desc);
    CHECK(chain.IsOk());
    const auto h = chain.Value();
    if (retired && retired->token.IsValid()) {
        CHECK(device.GetEpoch() && device.GetEpoch() != retired->token.epoch);
#if !defined(NOVA_SHIPPING) || !NOVA_SHIPPING
        u64 startTicks = 1, endTicks = 1, frequencyHz = 1;
        CHECK(device.PollTimestamps(retired->token, startTicks, endTicks, frequencyHz) ==
              D3D12Device::TimestampStatus::Expired);
        CHECK(!startTicks && !endTicks && !frequencyHz);
#endif
        CHECK(!device.IsComplete(retired->token));
        CHECK(device.GetTextureDesc(retired->texture).IsErr());
        CHECK(device.AcquireNextImage(retired->chain).IsErr());
        if (retired->buffer.IsValid())
            CHECK(device.GetBufferDesc(retired->buffer).IsErr());
        printf("rebuilt epoch=%u old epoch=%u stale token, texture, buffer and chain rejected\n", device.GetEpoch(),
               retired->token.epoch);
    }
    CHECK(device.ReconfigureSwapchain(h, 0, 0).IsErr());
    CHECK(ExerciseInvalidInputsAndOob(device, diagnostics, vsPath, psPath, csPath));

    TextureHandle old{};
#if !defined(NOVA_SHIPPING) || !NOVA_SHIPPING
    SubmissionToken firstTimingToken{};
#endif
    for (u32 i = 0; i < 20; ++i) {
        if (i == 8) {
            auto pending = device.AcquireNextImage(h);
            CHECK(pending.IsOk());
            old = pending.Value().texture;
            CHECK(SetWindowPos(window, nullptr, 0, 0, 48, 32, SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE));
            // Deliberately do not poll the preceding frame. The resize must
            // drain the full retirement queue before rebuilding DXGI images.
            const auto last = device.LastSubmittedToken();
            CHECK(last.IsValid() && !device.IsComplete(last));
            const size_t capacity = device.GetDeferredDeletionQueue().Capacity();
            const BindingLayoutEntry entry{0, BindingType::UniformBuffer, ShaderStage::Vertex};
            auto held = device.CreateBindGroupLayout({"resize canary", 0, {&entry, 1}});
            CHECK(held.IsOk() && capacity > 0);
            for (size_t n = device.PendingDeferredCount(); n < capacity; ++n) {
                auto filler = device.CreateBindGroupLayout({"resize filler", 0, {&entry, 1}});
                CHECK(filler.IsOk() && device.DestroyBindGroupLayout(filler.Value()).IsOk());
            }
            CHECK(device.PendingDeferredCount() == capacity);
            CHECK(device.DestroyBindGroupLayout(held.Value()).Code() == ErrorCode::OutOfCapacity);
            CHECK(device.ReconfigureSwapchain(h, 48, 32).IsOk());
            CHECK(device.GetTextureDesc(old).IsErr());
            CHECK(device.IsComplete(last) && device.PendingDeferredCount() == 0);
            CHECK(device.DestroyBindGroupLayout(held.Value()).IsOk());
            printf("resize drained %zu deferred entries before replacing acquired image\n", capacity);
        }
        auto image = device.AcquireNextImage(h);
        CHECK(image.IsOk() && device.AcquireNextImage(h).IsErr());
        CHECK(device.DestroyTextureView(image.Value().view).IsErr());
        CommandEncoder encoder;
        CHECK(encoder.Initialize(device, allocator).IsOk());
        RenderPassColorAttachment color{};
        color.view = image.Value().view;
        color.clearValue = {1, 0, i == 0 ? 0.5f : 128.0f / 255.0f, 1};
        RenderPassDesc pass{};
        pass.colorAttachments = Span<const RenderPassColorAttachment>(&color, 1);
        CHECK(encoder.BeginRenderPass(pass).IsOk());
        CHECK(encoder.EndRenderPass().IsOk());
        auto commands = encoder.Finish();
        CHECK(commands.IsOk());
        auto submit = device.Submit(commands.Value());
        CHECK(submit.IsOk());
        if (i == 0 || i == 8) {
            static u8 pixels[64 * 64 * 4]{};
            CHECK(device.Readback(image.Value().texture, Span<u8>(pixels, sizeof(pixels))).IsOk());
#if !defined(NOVA_SHIPPING) || !NOVA_SHIPPING
            // The existing readback completed this queue. Polling timestamps adds no wait.
            u64 startTicks = 0, endTicks = 0, frequencyHz = 0;
            CHECK(device.PollTimestamps(submit.Value(), startTicks, endTicks, frequencyHz) ==
                  D3D12Device::TimestampStatus::Ready);
            CHECK(frequencyHz > 0 && endTicks >= startTicks);
            printf("C23 timestamp direct ticks=%llu frequency=%llu\n", endTicks - startTicks, frequencyHz);
            if (i == 0) {
                firstTimingToken = submit.Value();
            } else {
                CHECK(device.PollTimestamps(firstTimingToken, startTicks, endTicks, frequencyHz) ==
                      D3D12Device::TimestampStatus::Expired);
                CHECK(!startTicks && !endTicks && !frequencyHz);
            }
#endif
            printf("frame=%u clear RGBA=%u,%u,%u,%u\n", i, pixels[0], pixels[1], pixels[2], pixels[3]);
            // At 0.5 the two closest UNORM8 values are equidistant. Also verify
            // an exact 128/255 input after resize, with no tolerance.
            CHECK(pixels[0] == 255 && pixels[1] == 0 && pixels[3] == 255);
            CHECK(pixels[2] == 128 || (i == 0 && pixels[2] == 127));
        }
        CHECK(device.Present(h, image.Value(), submit.Value()).IsOk());
        CHECK(device.Present(h, image.Value(), submit.Value()).IsErr());
#if defined(NOVA_D3D12_LOCAL_RECOVERY_TEST)
        if (i == 19 && retired && mode != RecoveryMode::None) {
            if (vsPath && psPath)
                CHECK(Mesh(device, alloc, vsPath, psPath));
            if (csPath)
                CHECK(ComputeCheck(device, diagnostics, csPath));
            auto canaryBuf = device.CreateBuffer(
                {"canary", BufferUsage::Uniform | BufferUsage::CopyDst, MemoryType::CPUToGPU, 64u});
            CHECK(canaryBuf.IsOk());
            if (mode == RecoveryMode::DeviceRemoved) {
                *retired = {submit.Value(), image.Value().texture, h, canaryBuf.Value()};
                return RetireByDeviceRemoved(device, diagnostics, *retired, commands.Value());
            } else {
                Generation resetGen{};
                const bool ok = RetireByDeviceReset(device, diagnostics, h, allocator, resetGen);
                resetGen.buffer = canaryBuf.Value();
                *retired = resetGen;
                return ok;
            }
        }
#endif
    }
    CHECK(ExerciseBoundaryResizeAndInFlight(window, surface, device, diagnostics, h, allocator));
    // Verify one more clean present after boundary storm (21+ presents total!).
    {
        auto image = device.AcquireNextImage(h);
        CHECK(image.IsOk());
        CommandEncoder encoder;
        CHECK(encoder.Initialize(device, allocator).IsOk());
        RenderPassColorAttachment color{};
        color.view = image.Value().view;
        color.clearValue = {0.0f, 1.0f, 128.0f / 255.0f, 1.0f};
        RenderPassDesc pass{};
        pass.colorAttachments = {&color, 1u};
        CHECK(encoder.BeginRenderPass(pass).IsOk());
        CHECK(encoder.EndRenderPass().IsOk());
        auto commands = encoder.Finish();
        CHECK(commands.IsOk());
        auto submit = device.Submit(commands.Value());
        CHECK(submit.IsOk());
        u8 pixels[64 * 64 * 4]{};
        CHECK(device.Readback(image.Value().texture, {pixels, sizeof(pixels)}).IsOk());
        CHECK(pixels[0] == 0u && pixels[1] == 255u && pixels[2] == 128u && pixels[3] == 255u);
        CHECK(device.Present(h, image.Value(), submit.Value()).IsOk());
    }
    CHECK(device.DestroySwapchain(h).IsOk());
    if (vsPath && psPath)
        CHECK(Mesh(device, alloc, vsPath, psPath));
    if (csPath) {
        CHECK(ComputeCheck(device, diagnostics, csPath));
        CHECK(ComputeCacheBoundaryEvictionCheck(device, diagnostics, csPath));
    }
    CHECK(device.WaitIdle().IsOk() && device.PendingDeferredCount() == 0);
    if (retired && retired->token.IsValid())
        CHECK(!device.IsComplete(retired->token) && device.GetTextureDesc(retired->texture).IsErr());
    CHECK(!device.LiveTextureCount() && !device.LiveTextureViewCount() && !device.LiveSwapchainCount());
    return true;
}

void SortDoubles(double* values, size_t count) noexcept {
    for (size_t i = 1; i < count; ++i) {
        const double key = values[i];
        size_t j = i;
        while (j > 0u && values[j - 1u] > key) {
            values[j] = values[j - 1u];
            --j;
        }
        values[j] = key;
    }
}

struct PerfMetrics {
    double minMs = 0.0;
    double p50Ms = 0.0;
    double p95Ms = 0.0;
    double p99Ms = 0.0;
    double maxMs = 0.0;
    double meanMs = 0.0;
};

bool MeasurePresentPerf(HWND window, AllocatorContext allocator, bool validation, PerfMetrics& out) {
    CHECK(SetWindowPos(window, nullptr, 0, 0, 128, 128, SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE));
    D3D12Surface surface(window);
    D3D12Diagnostics diag{};
    {
        D3D12Device device(allocator);
        auto open = device.Open(surface, diag, validation);
        CHECK(open.IsOk());
        SwapchainDesc desc{};
        desc.surface = &surface;
        desc.format = Format::RGBA8Unorm;
        desc.imageCount = 3u;
        desc.vsync = false;
        auto chain = device.CreateSwapchain(desc);
        CHECK(chain.IsOk());
        const SwapchainHandle h = chain.Value();

        LARGE_INTEGER freq{};
        CHECK(QueryPerformanceFrequency(&freq) && freq.QuadPart > 0);
        const double msScale = 1000.0 / static_cast<double>(freq.QuadPart);

        constexpr u32 kWarmup = 10u;
        constexpr u32 kSamples = 50u;
        double samples[kSamples]{};
        double sum = 0.0;
        for (u32 i = 0; i < kWarmup + kSamples; ++i) {
            LARGE_INTEGER t0{}, t1{};
            QueryPerformanceCounter(&t0);
            auto img = device.AcquireNextImage(h);
            CHECK(img.IsOk());
            CommandEncoder enc;
            CHECK(enc.Initialize(device, allocator).IsOk());
            RenderPassColorAttachment color{};
            color.view = img.Value().view;
            color.clearValue = {0.1f, 0.2f, 0.3f, 1.0f};
            RenderPassDesc pass{};
            pass.colorAttachments = {&color, 1u};
            CHECK(enc.BeginRenderPass(pass).IsOk());
            CHECK(enc.EndRenderPass().IsOk());
            auto cb = enc.Finish();
            CHECK(cb.IsOk());
            auto tok = device.Submit(cb.Value());
            CHECK(tok.IsOk());
            CHECK(device.Present(h, img.Value(), tok.Value()).IsOk());
            QueryPerformanceCounter(&t1);
            if (i >= kWarmup) {
                const double dt = static_cast<double>(t1.QuadPart - t0.QuadPart) * msScale;
                samples[i - kWarmup] = dt;
                sum += dt;
            }
        }
        CHECK(device.DestroySwapchain(h).IsOk());
        CHECK(device.WaitIdle().IsOk());
        SortDoubles(samples, kSamples);
        out.minMs = samples[0];
        out.p50Ms = samples[kSamples / 2u];
        out.p95Ms = samples[(kSamples * 95u) / 100u];
        out.p99Ms = samples[(kSamples * 99u) / 100u];
        out.maxMs = samples[kSamples - 1u];
        out.meanMs = sum / static_cast<double>(kSamples);
    }
    CHECK(diag.errors == 0u && diag.warnings == 0u && diag.liveLeaks == 0u && diag.allocations == 0u &&
          diag.memoryBlocks == 0u);
    printf("PERF validation=%u frames=50 min=%.3fms p50=%.3fms p95=%.3fms p99=%.3fms max=%.3fms mean=%.3fms "
           "errors=%u warnings=%u liveLeaks=%u\n",
           static_cast<unsigned>(validation), out.minMs, out.p50Ms, out.p95Ms, out.p99Ms, out.maxMs, out.meanMs,
           diag.errors, diag.warnings, diag.liveLeaks);
    return true;
}

#if defined(NOVA_D3D12_LOCAL_RECOVERY_TEST)
bool Recovery(HWND window, D3D12Diagnostics& log, nova::rhi::test::TestAllocator& alloc, bool validation,
              const char* vsPath, const char* psPath, const char* csPath) {
    // Phase 0: Verify DRED breadcrumb & page-fault linked-list parser against multi-node D3D12 DRED v1 structs.
    D3D12Diagnostics parserDiag{};
    CHECK(D3D12Device::SelfTestDredParser(parserDiag));
    printf("dred_parser_selftest nodes=%u totalOps=%u completedOps=%u lastOp=%u cmdList=\"%s\" faultVA=0x%llx "
           "existingAllocs=%u freedAllocs=%u\n",
           parserDiag.dredNodeCount, parserDiag.dredTotalOps, parserDiag.dredCompletedOps, parserDiag.dredLastOp,
           parserDiag.dredLastCommandList, static_cast<unsigned long long>(parserDiag.faultAddress),
           parserDiag.dredExistingAllocNodes, parserDiag.dredFreedAllocNodes);

    // Phase 1: DXGI_ERROR_DEVICE_REMOVED (real ID3D12Device5::RemoveDevice) + live DRED API readback + full rebuild.
    Generation retiredRemoved{};
    D3D12Diagnostics removedDiag{};
    CHECK(Exercise(window, removedDiag, alloc, validation, vsPath, psPath, csPath, &retiredRemoved,
                   RecoveryMode::DeviceRemoved));
    CHECK(retiredRemoved.token.IsValid() && FAILED(removedDiag.removedReason) && removedDiag.presents == 20u);
    CHECK(!removedDiag.errors && !removedDiag.warnings && !removedDiag.liveLeaks && !removedDiag.allocations &&
          !removedDiag.memoryBlocks);
    CHECK(removedDiag.computeRootSigCacheEntries == 0u && removedDiag.computePsoCacheEntries == 0u);
    if (csPath) {
        CHECK(removedDiag.computeRootSigCacheMisses >= 1u && removedDiag.computeRootSigCacheHits >= 3u &&
              removedDiag.computePsoCacheMisses >= 1u && removedDiag.computePsoCacheHits >= 3u &&
              removedDiag.computeCacheFlushes >= 1u);
    }
    CHECK(!alloc.ActiveBlocks() && !alloc.ActiveBytes());
    CHECK(removedDiag.suppressedMessages == 0u);
    if (validation) {
        CHECK(removedDiag.dredCaptured && SUCCEEDED(removedDiag.dredAutoBreadcrumbsHr) &&
              SUCCEEDED(removedDiag.dredPageFaultHr));
    }
    printf("phase1_removed_teardown errors=%u warnings=%u liveLeaks=%u allocs=%u heaps=%u cpuBytes=%llu\n",
           removedDiag.errors, removedDiag.warnings, removedDiag.liveLeaks, removedDiag.allocations,
           removedDiag.memoryBlocks, static_cast<unsigned long long>(alloc.ActiveBytes()));

    // Phase 2: Full rebuild on same HWND -> verify first frame + DXGI_ERROR_DEVICE_RESET on Present().
    CHECK(SetWindowPos(window, nullptr, 0, 0, 64, 64, SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE));
    Generation retiredReset = retiredRemoved;
    D3D12Diagnostics resetDiag{};
    CHECK(Exercise(window, resetDiag, alloc, validation, vsPath, psPath, csPath, &retiredReset,
                   RecoveryMode::DeviceReset));
    CHECK(retiredReset.token.IsValid() && resetDiag.removedReason == DXGI_ERROR_DEVICE_RESET &&
          resetDiag.presents == 20u);
    CHECK(!resetDiag.errors && !resetDiag.warnings && !resetDiag.liveLeaks && !resetDiag.allocations &&
          !resetDiag.memoryBlocks);
    CHECK(resetDiag.computeRootSigCacheEntries == 0u && resetDiag.computePsoCacheEntries == 0u);
    if (csPath) {
        CHECK(resetDiag.computeRootSigCacheMisses >= 1u && resetDiag.computeRootSigCacheHits >= 3u &&
              resetDiag.computePsoCacheMisses >= 1u && resetDiag.computePsoCacheHits >= 3u &&
              resetDiag.computeCacheFlushes >= 1u);
    }
    CHECK(!alloc.ActiveBlocks() && !alloc.ActiveBytes());
    CHECK(resetDiag.suppressedMessages == 0u);
    printf("phase2_reset_teardown errors=%u warnings=%u liveLeaks=%u allocs=%u heaps=%u cpuBytes=%llu\n",
           resetDiag.errors, resetDiag.warnings, resetDiag.liveLeaks, resetDiag.allocations, resetDiag.memoryBlocks,
           static_cast<unsigned long long>(alloc.ActiveBytes()));

    // Phase 3: Full rebuild after DXGI_ERROR_DEVICE_RESET -> 21 presents + boundary + mesh 256/256 + compute 64/64!
    CHECK(SetWindowPos(window, nullptr, 0, 0, 64, 64, SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE));
    CHECK(Exercise(window, log, alloc, validation, vsPath, psPath, csPath, &retiredReset,
                   RecoveryMode::None));
    CHECK(!log.removedReason && strcmp(removedDiag.adapter, log.adapter) == 0);
    CHECK(!log.errors && !log.warnings && !log.liveLeaks && !log.suppressedMessages);
    CHECK(!log.allocations && !log.memoryBlocks && !alloc.ActiveBlocks() && !alloc.ActiveBytes());
    CHECK(log.computeRootSigCacheEntries == 0u && log.computePsoCacheEntries == 0u);
    if (csPath) {
        CHECK(log.computeRootSigCacheMisses >= 1u && log.computeRootSigCacheHits >= 7u &&
              log.computePsoCacheMisses >= 1u && log.computePsoCacheHits >= 7u &&
              log.computeRootSigCacheEvictions >= 8u && log.computePsoCacheEvictions >= 8u &&
              log.computeCacheFlushes >= 1u);
    }
    return true;
}
#endif
} // namespace

int main(int argc, char** argv) {
    bool validation = false;
    bool runPerf = false;
    bool removeLocalDevice = false;
    const char* vsPath = nullptr;
    const char* psPath = nullptr;
    const char* csPath = nullptr;
    for (int i = 1; i < argc; ++i) {
        if (strcmp(argv[i], "--validation") == 0) {
            validation = true;
        } else if (strcmp(argv[i], "--perf") == 0) {
            runPerf = true;
        } else if (strcmp(argv[i], "--remove-local-device") == 0) {
            removeLocalDevice = true;
        } else if (strcmp(argv[i], "--compute") == 0 && i + 1 < argc) {
            csPath = argv[++i];
        } else if (!vsPath) {
            vsPath = argv[i];
        } else if (!psPath) {
            psPath = argv[i];
        } else {
            return 2;
        }
    }
    if ((vsPath != nullptr) != (psPath != nullptr))
        return 2;
#if defined(NOVA_D3D12_LOCAL_RECOVERY_TEST)
    if (!removeLocalDevice || !vsPath || !psPath)
        return 2;
#else
    if (removeLocalDevice)
        return 2;
#endif
    HWND window = CreateWindowExW(0, L"STATIC", L"Nova D3D12 test", WS_POPUP, 0, 0, 64, 64, nullptr, nullptr,
                                  GetModuleHandleW(nullptr), nullptr);
    if (!window)
        return 2;
    nova::rhi::test::TestAllocator alloc;
    nova::rhi::D3D12Diagnostics log{};
#if defined(NOVA_D3D12_LOCAL_RECOVERY_TEST)
    bool ok = Recovery(window, log, alloc, validation, vsPath, psPath, csPath);
#else
    bool ok = Exercise(window, log, alloc, validation, vsPath, psPath, csPath);
#endif
    if (ok && runPerf) {
        PerfMetrics offPerf{}, onPerf{};
        ok = MeasurePresentPerf(window, alloc.Context(), false, offPerf) &&
             MeasurePresentPerf(window, alloc.Context(), true, onPerf);
        if (ok) {
            const double deltaP50 = onPerf.p50Ms - offPerf.p50Ms;
            const double ratioP50 = offPerf.p50Ms > 0.0001 ? (onPerf.p50Ms / offPerf.p50Ms) : 0.0;
            printf("PERF_OVERHEAD p50_off=%.3fms p50_on=%.3fms delta=%.3fms ratio=%.2fx\n", offPerf.p50Ms,
                   onPerf.p50Ms, deltaP50, ratioP50);
        }
    }
    DestroyWindow(window);
    printf("adapter=%s tier=%u validation=%u presents=%u resizes=%u dpi=%u waits=%llu errors=%u warnings=%u "
           "liveLeaks=%u suppressed=%u allocations=%u heaps=%u cpuBytes=%llu "
           "csCacheRs=%llu/%llu/%llu csCachePso=%llu/%llu/%llu csCacheFlushes=%u\n",
           log.adapter, log.bindingTier, static_cast<unsigned>(log.validation), log.presents, log.swapchainResizes,
           log.dpi, static_cast<unsigned long long>(log.fenceWaits), log.errors, log.warnings, log.liveLeaks,
           log.suppressedMessages, log.allocations, log.memoryBlocks,
           static_cast<unsigned long long>(alloc.ActiveBytes()),
           static_cast<unsigned long long>(log.computeRootSigCacheHits),
           static_cast<unsigned long long>(log.computeRootSigCacheMisses),
           static_cast<unsigned long long>(log.computeRootSigCacheEvictions),
           static_cast<unsigned long long>(log.computePsoCacheHits),
           static_cast<unsigned long long>(log.computePsoCacheMisses),
           static_cast<unsigned long long>(log.computePsoCacheEvictions), log.computeCacheFlushes);
    return ok && log.presents >= 20u && !log.errors && !log.warnings && !log.liveLeaks && !log.suppressedMessages &&
                   !log.allocations && !log.memoryBlocks && !log.computeRootSigCacheEntries &&
                   !log.computePsoCacheEntries && !alloc.ActiveBlocks()
               ? 0
               : 1;
}
