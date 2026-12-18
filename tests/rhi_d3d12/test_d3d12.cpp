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

bool LoadShader(D3D12Device& device, const char* path, ShaderStage stage, ShaderModuleHandle& out) {
    FILE* input = nullptr;
    CHECK(fopen_s(&input, path, "rb") == 0 && input);
    static char bytes[65536];
    const size_t count = fread(bytes, 1, sizeof(bytes), input);
    const bool end = feof(input) != 0;
    fclose(input);
    CHECK(end && count);
    ShaderModuleDesc desc{};
    desc.stage = stage;
    desc.entryPoint = stage == ShaderStage::Vertex ? "vertexMain" : "fragmentMain";
    desc.source = StringView(bytes, count);
    auto shader = device.CreateShaderModule(desc);
    CHECK(shader.IsOk());
    out = shader.Value();
    return true;
}

// G06 mesh DXIL. A 2x2 image exercises unaligned source rows, TEXCOORD1 uint4,
// two register spaces, indexed vertices, sampling, scissoring and top-left readback.
bool Mesh(D3D12Device& device, AllocatorContext allocator, const char* vsPath, const char* psPath) {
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
    CHECK(encoder.Initialize(device, allocator).IsOk());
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
    u8 pixels[16 * 16 * 4]{};
    CHECK(device.Readback(dst.Value(), {pixels, sizeof(pixels)}).IsOk());
    CHECK(device.IsComplete(submit.Value()));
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

struct Generation {
    SubmissionToken token;
    TextureHandle texture;
    SwapchainHandle chain;
};

#if defined(NOVA_D3D12_LOCAL_RECOVERY_TEST)
bool Retire(D3D12Device& device, D3D12Diagnostics& log, Generation previous, const CommandBuffer& commands) {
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
    printf("removed epoch=%u reason=0x%08lx lost=%u presents=%u\n", previous.token.epoch,
           static_cast<unsigned long>(log.removedReason), static_cast<unsigned>(device.IsLost()), log.presents);
    CHECK(device.IsLost() && FAILED(log.removedReason) && !device.IsComplete(previous.token));
    const auto submit = device.Submit(commands);
    CHECK(submit.IsErr() && submit.GetError().code == ErrorCode::DeviceLost);
    const auto acquire = device.AcquireNextImage(previous.chain);
    CHECK(acquire.IsErr() && acquire.GetError().code == ErrorCode::DeviceLost);
    u8 pixels[48 * 32 * 4]{};
    const auto read = device.Readback(previous.texture, {pixels, sizeof(pixels)});
    CHECK(read.IsErr() && read.GetError().code == ErrorCode::DeviceLost);
    const auto wait = device.WaitIdle();
    CHECK(wait.IsErr() && wait.GetError().code == ErrorCode::DeviceLost);
    return true;
}
#endif

bool Exercise(HWND window, D3D12Diagnostics& diagnostics, AllocatorContext allocator, bool validation, char** shaders,
              Generation* retired = nullptr) {
    D3D12Surface surface(window);
    D3D12Device device(allocator);
    const auto open = device.Open(surface, diagnostics, validation);
    if (open.IsErr()) {
        const auto e = open.GetError();
        printf("D3D12 unavailable: %.*s (0x%08x)\n", static_cast<int>(e.message.Size()), e.message.Data(), e.position);
        return false;
    }
    CHECK(device.GetBackendType() == BackendType::D3D12 && diagnostics.bindingTier >= 2 &&
          diagnostics.validation == validation);
    SwapchainDesc desc{};
    desc.surface = &surface;
    desc.format = Format::RGBA8Unorm;
    desc.vsync = false;
    desc.imageCount = 1;
    CHECK(device.CreateSwapchain(desc).IsErr());
    desc.imageCount = 2;
    auto chain = device.CreateSwapchain(desc);
    CHECK(chain.IsOk());
    const auto h = chain.Value();
    if (retired && retired->token.IsValid()) {
        CHECK(device.GetEpoch() && device.GetEpoch() != retired->token.epoch);
        CHECK(!device.IsComplete(retired->token));
        CHECK(device.GetTextureDesc(retired->texture).IsErr());
        CHECK(device.AcquireNextImage(retired->chain).IsErr());
        printf("rebuilt epoch=%u old epoch=%u stale token, texture and chain rejected\n", device.GetEpoch(),
               retired->token.epoch);
    }
    CHECK(device.ReconfigureSwapchain(h, 0, 0).IsErr());
    TextureHandle old{};
    for (u32 i = 0; i < 20; ++i) {
        if (i == 8) {
            auto pending = device.AcquireNextImage(h);
            CHECK(pending.IsOk());
            old = pending.Value().texture;
            CHECK(SetWindowPos(window, nullptr, 0, 0, 48, 32, SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE));
            CHECK(device.ReconfigureSwapchain(h, 48, 32).IsOk());
            CHECK(device.GetTextureDesc(old).IsErr());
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
            printf("frame=%u clear RGBA=%u,%u,%u,%u\n", i, pixels[0], pixels[1], pixels[2], pixels[3]);
            // At 0.5 the two closest UNORM8 values are equidistant. Also verify
            // an exact 128/255 input after resize, with no tolerance.
            CHECK(pixels[0] == 255 && pixels[1] == 0 && pixels[3] == 255);
            CHECK(pixels[2] == 128 || (i == 0 && pixels[2] == 127));
        }
        CHECK(device.Present(h, image.Value(), submit.Value()).IsOk());
        CHECK(device.Present(h, image.Value(), submit.Value()).IsErr());
#if defined(NOVA_D3D12_LOCAL_RECOVERY_TEST)
        if (i == 19 && retired && !retired->token.IsValid()) {
            *retired = {submit.Value(), image.Value().texture, h};
            CHECK(Mesh(device, allocator, shaders[0], shaders[1]));
            return Retire(device, diagnostics, *retired, commands.Value());
        }
#endif
    }
    CHECK(device.DestroySwapchain(h).IsOk());
    if (shaders)
        CHECK(Mesh(device, allocator, shaders[0], shaders[1]));
    CHECK(device.WaitIdle().IsOk() && device.PendingDeferredCount() == 0);
    if (retired)
        CHECK(!device.IsComplete(retired->token) && device.GetTextureDesc(retired->texture).IsErr());
    CHECK(!device.LiveTextureCount() && !device.LiveTextureViewCount() && !device.LiveSwapchainCount());
    return true;
}

#if defined(NOVA_D3D12_LOCAL_RECOVERY_TEST)
bool Recovery(HWND window, D3D12Diagnostics& log, nova::rhi::test::TestAllocator& alloc, char** shaders) {
    Generation retired{};
    D3D12Diagnostics old{};
    CHECK(Exercise(window, old, alloc.Context(), false, shaders, &retired));
    // Exercise has returned, releasing every old device reference before reopening on the same HWND.
    CHECK(retired.token.IsValid() && FAILED(old.removedReason) && old.presents == 20);
    CHECK(!old.errors && !old.warnings && !old.allocations && !old.memoryBlocks);
    CHECK(!alloc.ActiveBlocks() && !alloc.ActiveBytes());
    CHECK(SetWindowPos(window, nullptr, 0, 0, 64, 64, SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE));
    CHECK(Exercise(window, log, alloc.Context(), false, shaders, &retired));
    CHECK(!log.removedReason && strcmp(old.adapter, log.adapter) == 0);
    return true;
}
#endif
} // namespace

int main(int argc, char** argv) {
#if defined(NOVA_D3D12_LOCAL_RECOVERY_TEST)
    if (argc != 4 || strcmp(argv[1], "--remove-local-device") != 0)
        return 2;
#else
    const bool validation = argc >= 2 && strcmp(argv[1], "--validation") == 0;
    const int first = validation ? 2 : 1;
    if (argc != first && argc != first + 2)
        return 2;
#endif
    HWND window = CreateWindowExW(0, L"STATIC", L"Nova D3D12 test", WS_POPUP, 0, 0, 64, 64, nullptr, nullptr,
                                  GetModuleHandleW(nullptr), nullptr);
    if (!window)
        return 2;
    nova::rhi::test::TestAllocator alloc;
    nova::rhi::D3D12Diagnostics log{};
#if defined(NOVA_D3D12_LOCAL_RECOVERY_TEST)
    const bool ok = Recovery(window, log, alloc, argv + 2);
#else
    const bool ok = Exercise(window, log, alloc.Context(), validation, argc == first ? nullptr : argv + first);
#endif
    DestroyWindow(window);
    printf("adapter=%s tier=%u validation=%u presents=%u waits=%llu errors=%u warnings=%u allocations=%u heaps=%u "
           "cpuBytes=%llu\n",
           log.adapter, log.bindingTier, static_cast<unsigned>(log.validation), log.presents,
           static_cast<unsigned long long>(log.fenceWaits), log.errors, log.warnings, log.allocations, log.memoryBlocks,
           static_cast<unsigned long long>(alloc.ActiveBytes()));
    return ok && log.presents == 20 && !log.errors && !log.warnings && !log.allocations && !log.memoryBlocks &&
                   !alloc.ActiveBlocks()
               ? 0
               : 1;
}
