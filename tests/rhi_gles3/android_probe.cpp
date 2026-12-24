#include "gles3_device.hpp"

#include <GLES3/gl3.h>
#include <stdint.h>

#include "commands/command_encoder.hpp"
#include "device/surface.hpp"
#include "memory/allocator.hpp"
#include "sequence/span.hpp"

namespace {

constexpr unsigned int kMaxAndroidProbeExtent = 32768u;

class ProbeSurface final : public nova::rhi::ISurface {
public:
    nova::rhi::Extent2D Extent() const noexcept override { return {65u, 37u}; }
    nova::rhi::SurfaceState State() const noexcept override { return nova::rhi::SurfaceState::Active; }
    nova::rhi::Format PreferredFormat() const noexcept override { return nova::rhi::Format::RGBA8Unorm; }
    void Recover() noexcept override {}
};

bool HeapIsClean(const nova::HeapAllocator& heap) noexcept {
    return heap.ActiveCount() == 0u && heap.ActiveBytes() == 0u &&
           heap.InvalidDeallocationCount() == 0u && heap.CrossContextDeallocationCount() == 0u;
}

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
    {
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
        // Negative readback & upload boundary checks must fail closed without polluting GL state.
        if (dev.ReadTextureRGBA8TopLeft(image.Value().texture, 0, Span<u8>(topLeft, sizeof(topLeft) - 1u)).IsOk()) {
            return -7;
        }
        Gles3TextureUpload badUpload{};
        badUpload.texture = image.Value().texture;
        badUpload.originX = UINT32_MAX;
        badUpload.width = 1;
        badUpload.height = 1;
        if (dev.WriteTexturePixels(badUpload, Span<const u8>(topLeft, 4u)).IsOk()) {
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
        (void)dev.DestroyRenderPipeline(pso.Value());
        (void)dev.DestroyPipelineLayout(layout.Value());
        (void)dev.DestroyShaderModule(fragment.Value());
        (void)dev.DestroyShaderModule(vertex.Value());
        (void)dev.DestroySwapchain(chain.Value());
        dev.CollectGarbage();
    }
    return HeapIsClean(heap) ? 0 : -9;
}

extern "C" int nova_gles3_android_lifecycle_contract_probe() {
    using namespace nova;
    using namespace nova::rhi;
    using namespace nova::rhi::gles3;
    HeapAllocator heap;
    AllocatorContext alloc = MakeAllocatorContext(heap);

    // Phase 1: create pbuffer device, verify zero-extent suspend, oversized bounds rejection,
    // and fail-closed EGL_CONTEXT_LOST transition.
    {
        Gles3DeviceDesc desc{};
        desc.nativeWindow = nullptr;
        desc.width = 65;
        desc.height = 37;
        desc.depth = false;
        desc.enableMockDriverForTests = false;
        auto devRes = Gles3Device::Create(alloc, desc);
        if (!devRes) {
            return -1;
        }
        auto& dev = *devRes.Value();

        if (!dev.ResizeSurface(0u, 0u).IsOk() || !dev.GetContextInfo().surfaceSuspended) {
            return -2;
        }
        if (!dev.SuspendSurface().IsOk() || !dev.GetContextInfo().surfaceSuspended) {
            return -3;
        }
        if (!dev.ResumeSurface(nullptr, 65u, 37u).IsOk() || dev.GetContextInfo().surfaceSuspended) {
            return -4;
        }

        TextureDesc oversized{};
        oversized.format = Format::RGBA8Unorm;
        oversized.extent = {dev.GetLimits().maxTextureDimension2D + 1u, 8u, 1u};
        oversized.mipLevels = 1;
        oversized.usage = TextureUsage::Sampled | TextureUsage::CopyDst;
        if (dev.CreateTexture(oversized).IsOk()) {
            return -5;
        }

        dev.NotifyExternalContextLost();
        if (!dev.IsLost() || !dev.GetContextInfo().contextLost ||
            dev.ResizeSurface(65u, 37u).IsOk() || dev.WaitIdle().IsOk()) {
            return -6;
        }
        dev.CollectGarbage();
    }

    // Phase 2: full device recreation after context loss + buffer upload + clean teardown.
    {
        Gles3DeviceDesc desc{};
        desc.nativeWindow = nullptr;
        desc.width = 65;
        desc.height = 37;
        desc.depth = false;
        desc.enableMockDriverForTests = false;
        auto devRes = Gles3Device::Create(alloc, desc);
        if (!devRes) {
            return -7;
        }
        auto& dev = *devRes.Value();
        if (dev.IsLost() || dev.GetContextInfo().contextLost || dev.GetContextInfo().surfaceSuspended) {
            return -8;
        }
        BufferDesc bdesc{};
        bdesc.usage = BufferUsage::Vertex | BufferUsage::CopyDst;
        bdesc.size = 64;
        auto bRes = dev.CreateBuffer(bdesc);
        if (!bRes) {
            return -9;
        }
        const u8 bytes[4] = {1, 2, 3, 4};
        if (!dev.WriteBuffer(bRes.Value(), 0, Span<const u8>(bytes, 4)).IsOk() ||
            dev.WriteBuffer(bRes.Value(), 64, Span<const u8>(bytes, 4)).IsOk()) {
            (void)dev.DestroyBuffer(bRes.Value());
            return -10;
        }
        (void)dev.DestroyBuffer(bRes.Value());
        if (!dev.WaitIdle().IsOk()) {
            return -11;
        }
        dev.CollectGarbage();
    }

    return HeapIsClean(heap) ? 0 : -12;
}

extern "C" int nova_gles3_android_probe_entry(void* nativeWindow, unsigned int width, unsigned int height) {
    if (width == 0u || height == 0u || width > kMaxAndroidProbeExtent || height > kMaxAndroidProbeExtent) {
        return -2;
    }
    nova::HeapAllocator heap;
    nova::AllocatorContext alloc = nova::MakeAllocatorContext(heap);
    bool supportsEtc2 = false;
    {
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
        if (!dev.ResizeSurface(0u, 0u).IsOk() || !dev.GetContextInfo().surfaceSuspended) {
            return -3;
        }
        if (!dev.ResizeSurface(width, height).IsOk() || dev.GetContextInfo().surfaceSuspended) {
            return -4;
        }
        if (!dev.SuspendSurface().IsOk() || !dev.GetContextInfo().surfaceSuspended) {
            return -5;
        }
        if (!dev.ResumeSurface(nativeWindow, width, height).IsOk() || dev.GetContextInfo().surfaceSuspended) {
            return -6;
        }

        nova::rhi::BufferDesc bdesc{};
        bdesc.usage = nova::rhi::BufferUsage::Vertex | nova::rhi::BufferUsage::CopyDst;
        bdesc.size = 64;
        auto bRes = dev.CreateBuffer(bdesc);
        if (!bRes) {
            return -7;
        }
        const nova::rhi::u8 bytes[4] = {1, 2, 3, 4};
        if (!dev.WriteBuffer(bRes.Value(), 0, nova::Span<const nova::rhi::u8>(bytes, 4)).IsOk() ||
            dev.WriteBuffer(bRes.Value(), 64, nova::Span<const nova::rhi::u8>(bytes, 4)).IsOk()) {
            (void)dev.DestroyBuffer(bRes.Value());
            return -8;
        }
        (void)dev.DestroyBuffer(bRes.Value());
        if (!dev.WaitIdle().IsOk()) {
            return -9;
        }
        supportsEtc2 = dev.GetContextInfo().supportsEtc2;
        dev.NotifyExternalContextLost();
        if (!dev.IsLost() || dev.ResizeSurface(width, height).IsOk()) {
            return -10;
        }
        dev.CollectGarbage();
    }
    if (!HeapIsClean(heap)) {
        return -11;
    }
    return supportsEtc2 ? 0 : 1;
}
