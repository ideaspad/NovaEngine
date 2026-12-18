#include "gles3_device.hpp"

#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "commands/command_encoder.hpp"
#include "device/surface.hpp"
#include "memory/allocator.hpp"

namespace {

int g_checks = 0;
int g_failures = 0;

void Check(bool cond, const char* name) {
    ++g_checks;
    if (!cond) {
        ++g_failures;
        fprintf(stderr, "FAIL: %s\n", name);
    }
}

class MockAndroidSurface final : public nova::rhi::ISurface {
public:
    MockAndroidSurface(nova::rhi::u32 w, nova::rhi::u32 h) : m_extent{w, h} {}
    nova::rhi::Extent2D Extent() const noexcept override { return m_extent; }
    nova::rhi::SurfaceState State() const noexcept override { return m_state; }
    nova::rhi::Format PreferredFormat() const noexcept override { return nova::rhi::Format::RGBA8Unorm; }
    void Recover() noexcept override { m_state = nova::rhi::SurfaceState::Active; }
    void Resize(nova::rhi::u32 w, nova::rhi::u32 h) noexcept { m_extent = {w, h}; }
private:
    nova::rhi::Extent2D m_extent{};
    nova::rhi::SurfaceState m_state = nova::rhi::SurfaceState::Active;
};

} // namespace

int main() {
    using namespace nova;
    using namespace nova::rhi;
    using namespace nova::rhi::gles3;

    HeapAllocator heap;
    AllocatorContext alloc = MakeAllocatorContext(heap);

    {
        // 1. Non-Android host rejects non-mock Create cleanly.
        Check(!Gles3Device::IsAndroidEglAvailable(), "host_is_not_android_egl");
        String diag(alloc);
        Gles3DeviceDesc realDesc{};
        realDesc.enableMockDriverForTests = false;
        auto unsupported = Gles3Device::Create(alloc, realDesc, &diag);
        Check(!unsupported.IsOk(), "non_android_create_fails");
        Check(unsupported.GetError().code == ErrorCode::UnsupportedPlatform, "non_android_error_unsupported");

        // 2. Create GLES3 device in contract/mock driver mode and verify capabilities.
        Gles3DeviceDesc desc{};
        desc.width = 320;
        desc.height = 240;
        desc.depth = true;
        desc.enableMockDriverForTests = true;
        auto devRes = Gles3Device::Create(alloc, desc, &diag);
        Check(devRes.IsOk(), "gles3_create_ok");
        if (!devRes) {
            return 1;
        }
        Gles3Device& dev = *devRes.Value();
        Check(dev.GetBackendType() == BackendType::WebGL2, "backend_type_tier0_family");
        Check(dev.GetTier() == DeviceTier::Tier0, "tier0");
        Check(HasFeature(dev.GetFeatures(), Feature::TextureCompressionETC2), "etc2_supported");
        Check(dev.GetContextInfo().surfaceWidth == 320 && dev.GetContextInfo().surfaceHeight == 240, "initial_surface_size");
        Check(dev.GetLimits().maxTextureDimension2D >= 2048, "limits_max_tex");

        // 3. Buffers + WriteBuffer + CopyBufferToBuffer.
        BufferDesc vbDesc{};
        vbDesc.label = StringView("vb");
        vbDesc.usage = BufferUsage::Vertex | BufferUsage::CopySrc | BufferUsage::CopyDst;
        vbDesc.size = 128;
        auto vbRes = dev.CreateBuffer(vbDesc);
        Check(vbRes.IsOk(), "create_vb");

        BufferDesc ibDesc{};
        ibDesc.label = StringView("ib");
        ibDesc.usage = BufferUsage::Index | BufferUsage::CopyDst;
        ibDesc.size = 64;
        auto ibRes = dev.CreateBuffer(ibDesc);
        Check(ibRes.IsOk(), "create_ib");

        BufferDesc uboDesc{};
        uboDesc.label = StringView("ubo");
        uboDesc.usage = BufferUsage::Uniform | BufferUsage::CopyDst;
        uboDesc.size = 256;
        auto uboRes = dev.CreateBuffer(uboDesc);
        Check(uboRes.IsOk(), "create_ubo");

        BufferDesc stageDesc{};
        stageDesc.label = StringView("stage");
        stageDesc.usage = BufferUsage::CopySrc | BufferUsage::CopyDst;
        stageDesc.size = 64 * 4;
        auto stageRes = dev.CreateBuffer(stageDesc);
        Check(stageRes.IsOk(), "create_stage");

        u8 vbData[16] = {1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16};
        Check(dev.WriteBuffer(vbRes.Value(), 0, Span<const u8>(vbData, sizeof(vbData))).IsOk(), "write_vb");
        u16 indices[6] = {0, 1, 2, 0, 2, 3};
        Check(dev.WriteBuffer(ibRes.Value(), 0,
                              Span<const u8>(reinterpret_cast<const u8*>(indices), sizeof(indices))).IsOk(),
              "write_ib");

        // 4. Odd-row R8 texture upload alignment check (65x37 -> alignment=1) + RGBA8 texture readback.
        TextureDesc r8Desc{};
        r8Desc.label = StringView("r8_odd");
        r8Desc.format = Format::R8Unorm;
        r8Desc.extent = {65, 37, 1};
        r8Desc.mipLevels = 1;
        r8Desc.usage = TextureUsage::Sampled | TextureUsage::CopyDst;
        auto r8Res = dev.CreateTexture(r8Desc);
        Check(r8Res.IsOk(), "create_r8_odd");
        Array<u8> r8Pixels(alloc);
        Check(r8Pixels.Reserve(65u * 37u), "reserve_r8_pixels");
        for (size_t i = 0; i < 65u * 37u; ++i) {
            (void)r8Pixels.TryPushBack(static_cast<u8>(0x5Au));
        }
        Gles3TextureUpload r8Up{};
        r8Up.texture = r8Res.Value();
        r8Up.width = 65;
        r8Up.height = 37;
        Check(dev.WriteTexturePixels(r8Up, r8Pixels.AsSpan()).IsOk(), "upload_r8_odd");
        auto invalidUpload = r8Up;
        invalidUpload.originX = UINT32_MAX;
        Check(!dev.WriteTexturePixels(invalidUpload, r8Pixels.AsSpan()), "reject_wraparound_texture_write");
        invalidUpload = r8Up;
        invalidUpload.mipLevel = 32;
        Check(!dev.WriteTexturePixels(invalidUpload, r8Pixels.AsSpan()), "reject_invalid_upload_level");
        Check(dev.LastUnpackAlignment() == 1u, "r8_odd_unpack_alignment_1");

        TextureDesc colorDesc{};
        colorDesc.label = StringView("rt_color");
        colorDesc.format = Format::RGBA8Unorm;
        colorDesc.extent = {8, 8, 1};
        colorDesc.mipLevels = 1;
        colorDesc.usage = TextureUsage::ColorAttachment | TextureUsage::Sampled | TextureUsage::CopySrc |
                          TextureUsage::CopyDst;
        auto colorRes = dev.CreateTexture(colorDesc);
        Check(colorRes.IsOk(), "create_color_rt");
        TextureViewDesc viewDesc{};
        auto colorViewRes = dev.CreateTextureView(colorRes.Value(), viewDesc);
        Check(colorViewRes.IsOk(), "create_color_view");

        TextureDesc depthDesc{};
        depthDesc.label = StringView("rt_depth");
        depthDesc.format = Format::D24UnormS8Uint;
        depthDesc.extent = {8, 8, 1};
        depthDesc.mipLevels = 1;
        depthDesc.usage = TextureUsage::DepthStencilAttachment;
        auto depthRes = dev.CreateTexture(depthDesc);
        Check(depthRes.IsOk(), "create_depth_rt");
        TextureViewDesc dViewDesc{};
        dViewDesc.range.aspect = TextureAspect::Depth;
        auto depthViewRes = dev.CreateTextureView(depthRes.Value(), dViewDesc);
        Check(depthViewRes.IsOk(), "create_depth_view");

        u8 rgbaPattern[8 * 8 * 4]{};
        for (u32 i = 0; i < 64u; ++i) {
            rgbaPattern[i * 4 + 0] = static_cast<u8>(i * 3u);
            rgbaPattern[i * 4 + 1] = 0x80u;
            rgbaPattern[i * 4 + 2] = 0xC0u;
            rgbaPattern[i * 4 + 3] = 0xFFu;
        }
        Check(dev.WriteBuffer(stageRes.Value(), 0, Span<const u8>(rgbaPattern, sizeof(rgbaPattern))).IsOk(),
              "write_stage_rgba");

        // 5. Sampler + Shader negative/positive + BindGroup + Pipeline.
        SamplerDesc sampDesc{};
        sampDesc.minFilter = FilterMode::Linear;
        sampDesc.magFilter = FilterMode::Linear;
        auto sampRes = dev.CreateSampler(sampDesc);
        Check(sampRes.IsOk(), "create_sampler");

        ShaderModuleDesc badShader{};
        badShader.stage = ShaderStage::Vertex;
        badShader.entryPoint = StringView("main");
        badShader.source = StringView("#version 300 es\nSYNTAX_ERROR void main() {}");
        auto badShaderRes = dev.CreateShaderModule(badShader);
        Check(!badShaderRes.IsOk(), "bad_shader_rejected");
        Check(badShaderRes.GetError().code == ErrorCode::CompileFailed, "bad_shader_compile_failed");

        ShaderModuleDesc missingVer{};
        missingVer.stage = ShaderStage::Fragment;
        missingVer.entryPoint = StringView("main");
        missingVer.source = StringView("void main() {}");
        Check(!dev.CreateShaderModule(missingVer).IsOk(), "missing_version_300_es_rejected");

        ShaderModuleDesc vsDesc{};
        vsDesc.stage = ShaderStage::Vertex;
        vsDesc.entryPoint = StringView("main");
        vsDesc.source = StringView("#version 300 es\nlayout(location=0) in vec2 p; void main(){ gl_Position=vec4(p,0.0,1.0); }");
        auto vsRes = dev.CreateShaderModule(vsDesc);
        Check(vsRes.IsOk(), "create_vs");

        ShaderModuleDesc fsDesc{};
        fsDesc.stage = ShaderStage::Fragment;
        fsDesc.entryPoint = StringView("main");
        fsDesc.source = StringView("#version 300 es\nprecision mediump float; out vec4 o; void main(){ o=vec4(1.0); }");
        auto fsRes = dev.CreateShaderModule(fsDesc);
        Check(fsRes.IsOk(), "create_fs");

        BindingLayoutEntry bglEntries[3]{};
        bglEntries[0] = {0, BindingType::UniformBuffer, ShaderStage::Vertex | ShaderStage::Fragment, 1};
        bglEntries[1] = {1, BindingType::SampledTexture, ShaderStage::Fragment, 1};
        bglEntries[2] = {2, BindingType::Sampler, ShaderStage::Fragment, 1};
        BindGroupLayoutDesc bglDesc{};
        bglDesc.group = 0;
        bglDesc.entries = Span<const BindingLayoutEntry>(bglEntries, 3);
        auto bglRes = dev.CreateBindGroupLayout(bglDesc);
        Check(bglRes.IsOk(), "create_bgl");

        BindGroupEntry bgEntries[3]{};
        bgEntries[0] = {0, BindGroupResource::FromBuffer(uboRes.Value(), 0, 256)};
        bgEntries[1] = {1, BindGroupResource::FromTextureView(colorViewRes.Value())};
        bgEntries[2] = {2, BindGroupResource::FromSampler(sampRes.Value())};
        BindGroupDesc bgDesc{};
        bgDesc.layout = bglRes.Value();
        bgDesc.entries = Span<const BindGroupEntry>(bgEntries, 3);
        auto bgRes = dev.CreateBindGroup(bgDesc);
        Check(bgRes.IsOk(), "create_bg");

        BindGroupLayoutHandle bglArr[1] = {bglRes.Value()};
        PipelineLayoutDesc plDesc{};
        plDesc.layouts = Span<const BindGroupLayoutHandle>(bglArr, 1);
        auto plRes = dev.CreatePipelineLayout(plDesc);
        Check(plRes.IsOk(), "create_pl");

        VertexBufferLayout vbl[1] = {{0, 8, false}};
        VertexAttribute va[1] = {{0, 0, VertexFormat::Float32x2, 0}};
        ColorTargetState cts[1]{};
        cts[0].format = Format::RGBA8Unorm;
        cts[0].blend.enabled = true;
        cts[0].blend.color = {BlendFactor::SrcAlpha, BlendFactor::OneMinusSrcAlpha, BlendOp::Add};
        cts[0].blend.alpha = {BlendFactor::One, BlendFactor::Zero, BlendOp::Add};
        RenderPipelineDesc pipeDesc{};
        pipeDesc.layout = plRes.Value();
        pipeDesc.vertexShader = vsRes.Value();
        pipeDesc.fragmentShader = fsRes.Value();
        pipeDesc.vertexLayout.buffers = Span<const VertexBufferLayout>(vbl, 1);
        pipeDesc.vertexLayout.attributes = Span<const VertexAttribute>(va, 1);
        pipeDesc.depthStencil.format = Format::D24UnormS8Uint;
        pipeDesc.depthStencil.depthWriteEnabled = true;
        pipeDesc.depthStencil.depthCompare = CompareOp::LessEqual;
        pipeDesc.colorTargets = Span<const ColorTargetState>(cts, 1);
        auto pipeRes = dev.CreateRenderPipeline(pipeDesc);
        Check(pipeRes.IsOk(), "create_pipeline");

        // 6. Encode 2 passes + state cache deduplication + top-left Y-flip + copies.
        CommandEncoder enc;
        Check(enc.Initialize(dev, alloc).IsOk(), "encoder_init");
        Check(enc.CopyBufferToBuffer(vbRes.Value(), 0, stageRes.Value(), 0, 16).IsOk(), "encode_copy_buf");
        BufferTextureCopy btc{};
        btc.buffer = stageRes.Value();
        btc.bufferOffset = 0;
        btc.texture = colorRes.Value();
        btc.bytesPerRow = 8 * 4;
        btc.rowsPerImage = 8;
        btc.extent = {8, 8, 1};
        Check(enc.CopyBufferToTexture(btc).IsOk(), "encode_copy_buf_to_tex");

        RenderPassColorAttachment ca{};
        ca.view = colorViewRes.Value();
        ca.loadOp = LoadOp::Clear;
        ca.storeOp = StoreOp::Store;
        ca.clearValue = {0.1f, 0.2f, 0.3f, 1.0f};
        RenderPassDepthStencilAttachment da{};
        da.view = depthViewRes.Value();
        da.depthLoadOp = LoadOp::Clear;
        da.depthStoreOp = StoreOp::Store;
        da.depthClearValue = 1.0f;
        RenderPassDesc rp{};
        rp.colorAttachments = Span<const RenderPassColorAttachment>(&ca, 1);
        rp.depthStencil = &da;

        Check(enc.BeginRenderPass(rp).IsOk(), "begin_pass_1");
        Check(enc.SetPipeline(pipeRes.Value()).IsOk(), "set_pipe_1");
        Check(enc.SetPipeline(pipeRes.Value()).IsOk(), "set_pipe_2_cached");
        Check(enc.SetBindGroup(0, bgRes.Value()).IsOk(), "set_bg");
        Check(enc.SetVertexBuffer(0, vbRes.Value(), 0).IsOk(), "set_vb");
        Check(enc.SetIndexBuffer(ibRes.Value(), IndexFormat::Uint16, 0).IsOk(), "set_ib");
        // Top-left (0, 2, 8, 4) in 8px-tall pass => GL bottom-left y = 8 - 2 - 4 = 2.
        ViewportRect vp{0.0f, 2.0f, 8.0f, 4.0f, 0.0f, 1.0f};
        Check(enc.SetViewport(vp).IsOk(), "set_vp_1");
        Check(enc.SetViewport(vp).IsOk(), "set_vp_2_cached");
        Rect2D sc{0, 1, 8, 5}; // GL y = 8 - 1 - 5 = 2.
        Check(enc.SetScissor(sc).IsOk(), "set_sc_1");
        Check(enc.Draw(3, 1, 0, 0).IsOk(), "draw_1");
        Check(enc.DrawIndexed(6, 2, 0, 0, 0).IsOk(), "draw_indexed_instanced");
        Check(enc.EndRenderPass().IsOk(), "end_pass_1");

        Check(enc.BeginRenderPass(rp).IsOk(), "begin_pass_2");
        Check(enc.SetPipeline(pipeRes.Value()).IsOk(), "set_pipe_pass_2_cached");
        Check(enc.SetBindGroup(0, bgRes.Value()).IsOk(), "set_bg_pass_2");
        Check(enc.SetVertexBuffer(0, vbRes.Value(), 0).IsOk(), "set_vb_pass_2");
        Check(enc.Draw(3, 1, 0, 0).IsOk(), "draw_2");
        Check(enc.EndRenderPass().IsOk(), "end_pass_2");

        auto cbRes = enc.Finish();
        Check(cbRes.IsOk(), "encoder_finish");
        auto tokRes = dev.Submit(cbRes.Value());
        Check(tokRes.IsOk(), "submit_ok");

        const Gles3StateCacheStats st = dev.GetStateCacheStats();
        Check(st.programApplies == 1 && st.programSkips == 2, "state_cache_program_skips");
        Check(st.blendApplies == 1 && st.blendSkips == 2, "state_cache_blend_skips");
        Check(st.viewportApplies == 1 && st.viewportSkips == 1, "state_cache_viewport_skips");
        Check(st.fboBinds == 2, "fbo_binds_2");
        Check(st.drawCalls == 2 && st.drawIndexedCalls == 1, "draw_counts");
        Check(st.copyBufferCalls == 1 && st.copyTextureCalls == 1, "copy_counts");
        Check(dev.LastViewportGlY() == 2, "viewport_top_left_to_gl_y");
        Check(dev.LastScissorGlY() == 2, "scissor_top_left_to_gl_y");

        u8 readback[8 * 8 * 4]{};
        Check(dev.ReadTextureRGBA8TopLeft(colorRes.Value(), 0, Span<u8>(readback, sizeof(readback))).IsOk(),
              "readback_rgba8");
        Check(memcmp(readback, vbData, 16) == 0, "copy_buf_to_tex_bytes_match_copied_vb");

        dev.InvalidateStateCache();
        Check(dev.GetStateCacheStats().invalidations == 1, "state_cache_invalidation_counted");

        // 7. Android Activity surface lifecycle + swapchain + EGL_CONTEXT_LOST.
        MockAndroidSurface surf(1080, 2400);
        SwapchainDesc swDesc{};
        swDesc.surface = &surf;
        swDesc.width = 1080;
        swDesc.height = 2400;
        swDesc.format = Format::RGBA8Unorm;
        auto swRes = dev.CreateSwapchain(swDesc);
        Check(swRes.IsOk(), "create_swapchain");

        Check(dev.ResizeSurface(1080, 2400).IsOk(), "resize_1080x2400");
        Check(dev.GetContextInfo().surfaceWidth == 1080 && dev.GetContextInfo().surfaceHeight == 2400, "resized_dims");

        auto imgRes = dev.AcquireNextImage(swRes.Value());
        Check(imgRes.IsOk(), "acquire_swapchain");
        auto clearImage = [&](const SwapchainImage& image) {
            CommandEncoder frame;
            Check(frame.Initialize(dev, alloc).IsOk(), "image_encoder_init");
            RenderPassColorAttachment target{};
            target.view = image.view;
            target.loadOp = LoadOp::Clear;
            target.storeOp = StoreOp::Store;
            target.clearValue = {0.2f, 0.4f, 0.6f, 1.0f};
            RenderPassDesc pass{};
            pass.colorAttachments = Span<const RenderPassColorAttachment>(&target, 1);
            Check(frame.BeginRenderPass(pass).IsOk() && frame.EndRenderPass().IsOk(), "encode_image_clear");
            auto cb = frame.Finish();
            Check(cb.IsOk(), "finish_image_clear");
            auto rendered = dev.Submit(cb.Value());
            Check(rendered.IsOk(), "submit_image_clear");
            return rendered.Value();
        };
        Check(!dev.Present(swRes.Value(), imgRes.Value(), tokRes.Value()), "reject_unrelated_token");
        const SubmissionToken frameToken = clearImage(imgRes.Value());
        Check(!dev.IsComplete(frameToken), "not_complete_before_poll");
        SubmissionToken badToken = frameToken;
        ++badToken.epoch;
        Check(!dev.Present(swRes.Value(), imgRes.Value(), badToken), "reject_stale_epoch");
        badToken = frameToken;
        ++badToken.value;
        Check(!dev.Present(swRes.Value(), imgRes.Value(), badToken), "reject_future_token");
        auto badImage = imgRes.Value();
        badImage.view = colorViewRes.Value();
        Check(!dev.Present(swRes.Value(), badImage, frameToken), "reject_other_view");
        Check(dev.GetStateCacheStats().swapBuffersCalls == 0, "bad_present_no_swap");
        Check(dev.Present(swRes.Value(), imgRes.Value(), frameToken).IsOk(), "present_ok");
        Check(!dev.Present(swRes.Value(), imgRes.Value(), frameToken), "reject_double_present");
        Check(dev.GetStateCacheStats().swapBuffersCalls == 1, "swap_buffers_called");
        dev.Poll();
        Check(dev.IsComplete(frameToken), "poll_retires_submission");

        Check(dev.ResizeSurface(0, 0).IsOk(), "resize_0x0_pause");
        Check(dev.GetContextInfo().surfaceSuspended, "suspended_on_0x0");
        Check(dev.SuspendSurface().IsOk(), "suspend_surface");
        auto img2 = dev.AcquireNextImage(swRes.Value());
        Check(img2.IsOk(), "acquire_2");
        Check(!dev.Present(swRes.Value(), img2.Value(), tokRes.Value()).IsOk(), "present_rejected_while_suspended");
        Check(!dev.Submit(cbRes.Value()), "submit_rejected_while_suspended");

        int fakeWindowSentinel = 42;
        Check(dev.ResumeSurface(&fakeWindowSentinel, 2400, 1080).IsOk(), "resume_surface_landscape");
        Check(!dev.GetContextInfo().surfaceSuspended && dev.GetContextInfo().surfaceWidth == 2400 &&
                      dev.GetContextInfo().surfaceHeight == 1080,
              "resumed_landscape_dims");
        Check(!dev.Present(swRes.Value(), img2.Value(), tokRes.Value()), "reject_pre_rotation_image");
        surf.Resize(2400, 1080);
        Check(!dev.ReconfigureSwapchain(swRes.Value(), 2400, 1080), "acquired_image_blocks_reconfigure");
        const SubmissionToken beforeResize = clearImage(img2.Value());
        const auto stale = dev.Present(swRes.Value(), img2.Value(), beforeResize);
        Check(!stale && stale.GetError().code == ErrorCode::SurfaceLost, "release_mismatched_extent");
        Check(dev.GetStateCacheStats().swapBuffersCalls == 1, "rotation_no_stale_swap");
        Check(dev.ReconfigureSwapchain(swRes.Value(), 2400, 1080).IsOk(), "reconfigure_after_rotation");
        auto img3 = dev.AcquireNextImage(swRes.Value());
        Check(img3.IsOk(), "acquire_landscape");
        const SubmissionToken resumed = clearImage(img3.Value());
        Check(dev.Present(swRes.Value(), img3.Value(), resumed).IsOk(), "present_after_resume_ok");
        Check(dev.GetStateCacheStats().swapBuffersCalls == 2, "resume_one_swap");

        Check(dev.WaitIdle().IsOk(), "wait_idle_ok");

        dev.NotifyExternalContextLost();
        Check(dev.IsLost() && dev.GetContextInfo().contextLost, "context_lost_marked");
        Check(!dev.Submit(cbRes.Value()).IsOk(), "submit_rejected_after_context_lost");
        Check(!dev.ResizeSurface(800, 600).IsOk(), "resize_rejected_after_context_lost");

        (void)dev.DestroySwapchain(swRes.Value());
        (void)dev.DestroyRenderPipeline(pipeRes.Value());
        (void)dev.DestroyPipelineLayout(plRes.Value());
        (void)dev.DestroyBindGroup(bgRes.Value());
        (void)dev.DestroyBindGroupLayout(bglRes.Value());
        (void)dev.DestroyShaderModule(vsRes.Value());
        (void)dev.DestroyShaderModule(fsRes.Value());
        (void)dev.DestroySampler(sampRes.Value());
        (void)dev.DestroyTextureView(depthViewRes.Value());
        (void)dev.DestroyTextureView(colorViewRes.Value());
        (void)dev.DestroyTexture(depthRes.Value());
        (void)dev.DestroyTexture(colorRes.Value());
        (void)dev.DestroyTexture(r8Res.Value());
        (void)dev.DestroyBuffer(stageRes.Value());
        (void)dev.DestroyBuffer(uboRes.Value());
        (void)dev.DestroyBuffer(ibRes.Value());
        (void)dev.DestroyBuffer(vbRes.Value());
        dev.CollectGarbage();
    }

    const uint64_t leaks = heap.ActiveCount();
    Check(leaks == 0, "foundation_zero_leaks");
    printf("NOVA_RHI_GLES3_TESTS checks=%d failures=%d leaks=%llu\n",
           g_checks, g_failures, static_cast<unsigned long long>(leaks));
    return (g_failures == 0 && leaks == 0) ? 0 : 1;
}
