#include "gles3_device.hpp"

#include <GLES3/gl3.h>

#include "memory/allocator.hpp"
#include "sequence/span.hpp"

namespace {

class ProbeSurface final : public nova::rhi::ISurface {
public:
    nova::rhi::Extent2D Extent() const noexcept override { return {65u, 37u}; }
    nova::rhi::SurfaceState State() const noexcept override { return nova::rhi::SurfaceState::Active; }
    nova::rhi::Format PreferredFormat() const noexcept override { return nova::rhi::Format::RGBA8Unorm; }
    void Recover() noexcept override {}
};

} // namespace

// Real EGL pbuffer, sampled after Present without swapping away the back buffer.
// The final scissor must not clip the blit, and the top-left rectangle must not
// move to the bottom of the window. A nonblack clear detects missing copies.
extern "C" int nova_gles3_android_present_probe() {
    using namespace nova;
    using namespace nova::rhi;
    using namespace nova::rhi::gles3;
    HeapAllocator heap;
    AllocatorContext alloc = MakeAllocatorContext(heap);
    ProbeSurface surface;
    Gles3DeviceDesc desc{};
    desc.width = 65;
    desc.height = 37;
    desc.depth = false;
    auto opened = Gles3Device::Create(alloc, desc);
    if (!opened) {
        return -1;
    }
    auto& dev = *opened.Value();
    SwapchainDesc swap{};
    swap.surface = &surface;
    swap.width = desc.width;
    swap.height = desc.height;
    swap.format = Format::RGBA8Unorm;
    auto chain = dev.CreateSwapchain(swap);
    if (!chain) {
        return -2;
    }
    const auto image = dev.AcquireNextImage(chain.Value());
    ShaderModuleDesc shader{};
    shader.entryPoint = StringView("main");
    shader.stage = ShaderStage::Vertex;
    shader.source = StringView("#version 300 es\n"
                               "void main(){vec2 p=vec2((gl_VertexID<<1)&2,gl_VertexID&2);"
                               "gl_Position=vec4(p*2.0-1.0,0.0,1.0);}");
    const auto vertex = dev.CreateShaderModule(shader);
    shader.stage = ShaderStage::Fragment;
    shader.source = StringView("#version 300 es\nprecision mediump float;"
                               "out vec4 o; void main(){o=vec4(1.0);}");
    const auto fragment = dev.CreateShaderModule(shader);
    const auto layout = dev.CreatePipelineLayout(PipelineLayoutDesc{});
    if (!image || !vertex || !fragment || !layout) {
        return -3;
    }
    ColorTargetState color{};
    color.format = Format::RGBA8Unorm;
    RenderPipelineDesc pipeline{};
    pipeline.vertexShader = vertex.Value();
    pipeline.fragmentShader = fragment.Value();
    pipeline.layout = layout.Value();
    pipeline.colorTargets = Span<const ColorTargetState>(&color, 1);
    const auto pso = dev.CreateRenderPipeline(pipeline);
    RenderPassColorAttachment output{};
    output.view = image.Value().view;
    output.loadOp = LoadOp::Clear;
    output.storeOp = StoreOp::Store;
    output.clearValue = {1.0f, 0.0f, 0.0f, 1.0f};
    RenderPassDesc pass{};
    pass.colorAttachments = Span<const RenderPassColorAttachment>(&output, 1);
    CommandEncoder encoder;
    if (!pso || !encoder.Initialize(dev, alloc) || !encoder.BeginRenderPass(pass) ||
        !encoder.SetViewport({0.f, 0.f, 65.f, 37.f, 0.f, 1.f}) ||
        !encoder.SetScissor({7, 3, 11, 5}) || !encoder.SetPipeline(pso.Value()) ||
        !encoder.Draw(3, 1, 0, 0) || !encoder.EndRenderPass()) {
        return -4;
    }
    auto frame = encoder.Finish();
    if (!frame) {
        return -5;
    }
    const auto token = dev.Submit(frame.Value());
    if (!token || !dev.Present(chain.Value(), image.Value(), token.Value()) ||
        !dev.WaitIdle() || !dev.IsComplete(token.Value())) {
        return -6;
    }
    u8 window[65 * 37 * 4]{};
    glReadPixels(0, 0, 65, 37, GL_RGBA, GL_UNSIGNED_BYTE, window);
    u8 topLeft[sizeof(window)]{};
    if (glGetError() != GL_NO_ERROR ||
        !dev.ReadTextureRGBA8TopLeft(image.Value().texture, 0, Span<u8>(topLeft, sizeof(topLeft)))) {
        return -7;
    }
    for (u32 y = 0; y < 37; ++y) {
        for (u32 x = 0; x < 65; ++x) {
            const bool white = x >= 7 && x < 18 && y >= 3 && y < 8;
            for (u32 c = 0; c < 4; ++c) {
                const u8 expected = white || c == 0u || c == 3u ? 255u : 0u;
                if (window[((36u - y) * 65 + x) * 4 + c] != expected ||
                    topLeft[(y * 65 + x) * 4 + c] != expected) {
                    return -8;
                }
            }
        }
    }
    return 0;
}

extern "C" int nova_gles3_android_probe_entry(void* nativeWindow, unsigned int width, unsigned int height) {
    nova::HeapAllocator heap;
    nova::AllocatorContext alloc = nova::MakeAllocatorContext(heap);
    nova::rhi::gles3::Gles3DeviceDesc desc{};
    desc.nativeWindow = nativeWindow;
    desc.width = width;
    desc.height = height;
    desc.depth = true;
    desc.enableMockDriverForTests = false;

    auto devRes = nova::rhi::gles3::Gles3Device::Create(alloc, desc);
    if (!devRes) {
        return -1;
    }
    auto& dev = *devRes.Value();
    (void)dev.ResizeSurface(width, height);
    (void)dev.SuspendSurface();
    (void)dev.ResumeSurface(nativeWindow, width, height);

    nova::rhi::BufferDesc bdesc{};
    bdesc.usage = nova::rhi::BufferUsage::Vertex | nova::rhi::BufferUsage::CopyDst;
    bdesc.size = 64;
    auto bRes = dev.CreateBuffer(bdesc);
    if (bRes) {
        const nova::rhi::u8 bytes[4] = {1, 2, 3, 4};
        (void)dev.WriteBuffer(bRes.Value(), 0, nova::Span<const nova::rhi::u8>(bytes, 4));
        (void)dev.DestroyBuffer(bRes.Value());
    }
    (void)dev.WaitIdle();
    dev.CollectGarbage();
    return dev.GetContextInfo().supportsEtc2 ? 0 : 1;
}
