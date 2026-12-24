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

        // 8. Oversized bounds, zero-extent, layout, and preflight contract guards.
        {
            // Invalid allocator Create fails closed.
            AllocatorContext invalidAlloc{};
            auto badAllocDev = Gles3Device::Create(invalidAlloc, desc, &diag);
            Check(!badAllocDev.IsOk() && badAllocDev.GetError().code == ErrorCode::InvalidArgument,
                  "create_invalid_allocator_rejected");

            // Buffer bounds & null upload rejection.
            BufferDesc zeroBuf{};
            zeroBuf.usage = BufferUsage::Vertex;
            zeroBuf.size = 0;
            Check(!dev.CreateBuffer(zeroBuf).IsOk(), "reject_zero_size_buffer");

            BufferDesc noUsageBuf{};
            noUsageBuf.usage = BufferUsage::None;
            noUsageBuf.size = 64;
            Check(!dev.CreateBuffer(noUsageBuf).IsOk(), "reject_zero_usage_buffer");

            const u64 uploadsBeforeEmpty = dev.GetStateCacheStats().bufferUploads;
            const Span<const u8> nullSpan(nullptr, 16);
            Check(nullSpan.IsEmpty() && dev.WriteBuffer(vbRes.Value(), 0, nullSpan).IsOk(),
                  "null_span_normalizes_empty_write_buffer_noop");
            Check(!dev.WriteBuffer(vbRes.Value(), 120, Span<const u8>(vbData, 16)).IsOk(),
                  "reject_oob_write_buffer");
            Check(!dev.WriteBuffer(vbRes.Value(), UINT64_MAX - 4u, Span<const u8>(vbData, 8)).IsOk(),
                  "reject_wraparound_write_buffer");
            Check(dev.WriteBuffer(vbRes.Value(), 0, Span<const u8>(vbData, 0)).IsOk(),
                  "zero_len_write_buffer_noop");
            Check(dev.GetStateCacheStats().bufferUploads == uploadsBeforeEmpty,
                  "zero_len_write_buffer_no_upload_bump");

            // Texture zero-extent & oversized bounds rejection (> maxTextureDimension2D).
            const u32 maxTexDim = dev.GetLimits().maxTextureDimension2D;
            TextureDesc zeroW = colorDesc;
            zeroW.extent = {0, 8, 1};
            Check(!dev.CreateTexture(zeroW).IsOk(), "reject_zero_width_texture");
            TextureDesc zeroH = colorDesc;
            zeroH.extent = {8, 0, 1};
            Check(!dev.CreateTexture(zeroH).IsOk(), "reject_zero_height_texture");
            TextureDesc overW = colorDesc;
            overW.extent = {maxTexDim + 1u, 8, 1};
            Check(!dev.CreateTexture(overW).IsOk(), "reject_oversized_width_texture");
            TextureDesc overH = colorDesc;
            overH.extent = {8, maxTexDim + 1u, 1};
            Check(!dev.CreateTexture(overH).IsOk(), "reject_oversized_height_texture");
            TextureDesc hugeTex = colorDesc;
            hugeTex.extent = {UINT32_MAX, 8, 1};
            Check(!dev.CreateTexture(hugeTex).IsOk(), "reject_u32max_width_texture");

            // WriteTexturePixels boundary, alignment, null, and padded sub-region readback.
            Gles3TextureUpload badTexUp{};
            badTexUp.texture = TextureHandle{};
            badTexUp.width = 4;
            badTexUp.height = 4;
            auto badHandleUp = dev.WriteTexturePixels(badTexUp, Span<const u8>(rgbaPattern, sizeof(rgbaPattern)));
            Check(!badHandleUp.IsOk() && badHandleUp.GetError().code == ErrorCode::InvalidHandle,
                  "reject_invalid_tex_handle_upload");

            badTexUp = {};
            badTexUp.texture = colorRes.Value();
            badTexUp.arrayLayer = 1;
            badTexUp.width = 4;
            badTexUp.height = 4;
            Check(!dev.WriteTexturePixels(badTexUp, Span<const u8>(rgbaPattern, sizeof(rgbaPattern))).IsOk(),
                  "reject_nonzero_array_layer_upload");

            badTexUp = {};
            badTexUp.texture = colorRes.Value();
            badTexUp.originY = UINT32_MAX;
            badTexUp.width = 1;
            badTexUp.height = 1;
            Check(!dev.WriteTexturePixels(badTexUp, Span<const u8>(rgbaPattern, sizeof(rgbaPattern))).IsOk(),
                  "reject_wraparound_origin_y_upload");

            badTexUp = {};
            badTexUp.texture = colorRes.Value();
            badTexUp.originX = 6;
            badTexUp.width = 4;
            badTexUp.height = 4;
            Check(!dev.WriteTexturePixels(badTexUp, Span<const u8>(rgbaPattern, sizeof(rgbaPattern))).IsOk(),
                  "reject_oob_subrect_width_upload");

            badTexUp = {};
            badTexUp.texture = colorRes.Value();
            badTexUp.width = 4;
            badTexUp.height = 4;
            badTexUp.bytesPerRow = 18; // Not divisible by RGBA8 bpp=4.
            Check(!dev.WriteTexturePixels(badTexUp, Span<const u8>(rgbaPattern, sizeof(rgbaPattern))).IsOk(),
                  "reject_unaligned_row_pitch_upload");

            badTexUp.bytesPerRow = 8; // Smaller than width * 4 = 16.
            auto shortPitchRes = dev.WriteTexturePixels(badTexUp, Span<const u8>(rgbaPattern, sizeof(rgbaPattern)));
            Check(!shortPitchRes.IsOk() && shortPitchRes.GetError().code == ErrorCode::BufferTooSmall,
                  "reject_short_row_pitch_upload");

            badTexUp.bytesPerRow = 16;
            auto shortDataRes = dev.WriteTexturePixels(badTexUp, Span<const u8>(rgbaPattern, 16 * 4 - 1));
            Check(!shortDataRes.IsOk() && shortDataRes.GetError().code == ErrorCode::BufferTooSmall,
                  "reject_undersized_pixel_span_upload");

            auto nullDataRes = dev.WriteTexturePixels(badTexUp, Span<const u8>(nullptr, 16 * 4));
            Check(!nullDataRes.IsOk() && nullDataRes.GetError().code == ErrorCode::InvalidArgument,
                  "reject_null_pixel_span_upload");

            // Padded sub-region upload (2x2 at origin (2, 2) with bytesPerRow=24 -> unpack alignment=8).
            u8 paddedSub[24 * 2]{};
            for (u32 row = 0; row < 2; ++row) {
                for (u32 col = 0; col < 2; ++col) {
                    const size_t off = row * 24u + col * 4u;
                    paddedSub[off + 0] = static_cast<u8>(0xA0u + row);
                    paddedSub[off + 1] = static_cast<u8>(0xB0u + col);
                    paddedSub[off + 2] = 0xCCu;
                    paddedSub[off + 3] = 0xFFu;
                }
            }
            Gles3TextureUpload subUp{};
            subUp.texture = colorRes.Value();
            subUp.originX = 2;
            subUp.originY = 2;
            subUp.width = 2;
            subUp.height = 2;
            subUp.bytesPerRow = 24;
            Check(dev.WriteTexturePixels(subUp, Span<const u8>(paddedSub, sizeof(paddedSub))).IsOk(),
                  "padded_subregion_upload_ok");
            Check(dev.LastUnpackAlignment() == 8u, "padded_row_24_unpack_alignment_8");
            u8 subRead[8 * 8 * 4]{};
            Check(dev.ReadTextureRGBA8TopLeft(colorRes.Value(), 0, Span<u8>(subRead, sizeof(subRead))).IsOk(),
                  "readback_after_subregion_ok");
            const size_t p22 = (2u * 8u + 2u) * 4u;
            const size_t p33 = (3u * 8u + 3u) * 4u;
            Check(subRead[p22 + 0] == 0xA0u && subRead[p22 + 1] == 0xB0u && subRead[p22 + 2] == 0xCCu &&
                          subRead[p22 + 3] == 0xFFu,
                  "subregion_pixel_2_2_exact");
            Check(subRead[p33 + 0] == 0xA1u && subRead[p33 + 1] == 0xB1u && subRead[p33 + 2] == 0xCCu &&
                          subRead[p33 + 3] == 0xFFu,
                  "subregion_pixel_3_3_exact");

            // ReadTextureRGBA8TopLeft negative contracts.
            auto badReadHandle = dev.ReadTextureRGBA8TopLeft(TextureHandle{}, 0, Span<u8>(subRead, sizeof(subRead)));
            Check(!badReadHandle.IsOk() && badReadHandle.GetError().code == ErrorCode::InvalidHandle,
                  "reject_readback_invalid_handle");
            auto badReadFmt = dev.ReadTextureRGBA8TopLeft(r8Res.Value(), 0, Span<u8>(subRead, sizeof(subRead)));
            Check(!badReadFmt.IsOk() && badReadFmt.GetError().code == ErrorCode::InvalidArgument,
                  "reject_readback_non_rgba8");
            auto badReadBuf = dev.ReadTextureRGBA8TopLeft(colorRes.Value(), 0, Span<u8>(subRead, sizeof(subRead) - 1));
            Check(!badReadBuf.IsOk() && badReadBuf.GetError().code == ErrorCode::BufferTooSmall,
                  "reject_readback_short_buffer");

            // Empty shader source & invalid pipeline shaders rejected cleanly.
            ShaderModuleDesc emptyShader{};
            emptyShader.stage = ShaderStage::Vertex;
            emptyShader.entryPoint = StringView("main");
            emptyShader.source = StringView("");
            auto emptyShRes = dev.CreateShaderModule(emptyShader);
            Check(!emptyShRes.IsOk() && emptyShRes.GetError().code == ErrorCode::InvalidArgument,
                  "reject_empty_shader_source");
            Check(!dev.LastDiagnostic().IsEmpty(), "diagnostic_populated_on_shader_error");

            RenderPipelineDesc badPipe = pipeDesc;
            badPipe.vertexShader = ShaderModuleHandle{};
            auto badPipeRes = dev.CreateRenderPipeline(badPipe);
            Check(!badPipeRes.IsOk() && badPipeRes.GetError().code == ErrorCode::InvalidHandle,
                  "reject_pipeline_invalid_vs");

            // Command preflight negative contracts: unsealed buffer, non-zero firstInstance / baseVertex,
            // and zero-count draws skipped cleanly.
            CommandBuffer unsealedCb{};
            auto unsealedSub = dev.Submit(unsealedCb);
            Check(!unsealedSub.IsOk() && unsealedSub.GetError().code == ErrorCode::InvalidState,
                  "reject_unsealed_command_buffer");

            CommandEncoder badEnc;
            Check(badEnc.Initialize(dev, alloc).IsOk(), "bad_enc_init_first_inst");
            Check(badEnc.BeginRenderPass(rp).IsOk() && badEnc.SetPipeline(pipeRes.Value()).IsOk() &&
                          badEnc.SetBindGroup(0, bgRes.Value()).IsOk() &&
                          badEnc.SetVertexBuffer(0, vbRes.Value(), 0).IsOk(),
                  "prepare_nonzero_first_instance");
            auto badDraw1 = badEnc.Draw(3, 1, 0, 1);
            Check(!badDraw1.IsOk() && badDraw1.GetError().code == ErrorCode::UnsupportedPlatform,
                  "reject_nonzero_first_instance_draw");

            CommandEncoder badEnc2;
            Check(badEnc2.Initialize(dev, alloc).IsOk(), "bad_enc_init_base_vertex");
            Check(badEnc2.BeginRenderPass(rp).IsOk() && badEnc2.SetPipeline(pipeRes.Value()).IsOk() &&
                          badEnc2.SetBindGroup(0, bgRes.Value()).IsOk() &&
                          badEnc2.SetVertexBuffer(0, vbRes.Value(), 0).IsOk() &&
                          badEnc2.SetIndexBuffer(ibRes.Value(), IndexFormat::Uint16, 0).IsOk(),
                  "prepare_nonzero_base_vertex");
            auto badDraw2 = badEnc2.DrawIndexed(6, 1, 0, 1, 0);
            Check(!badDraw2.IsOk() && badDraw2.GetError().code == ErrorCode::UnsupportedPlatform,
                  "reject_nonzero_base_vertex_draw_indexed");

            // GLES3 preflight rejects SetBindGroup before SetPipeline inside a pass.
            CommandEncoder badEnc3;
            Check(badEnc3.Initialize(dev, alloc).IsOk(), "bad_enc_init_bg_before_pipe");
            Check(badEnc3.BeginRenderPass(rp).IsOk() && badEnc3.SetBindGroup(0, bgRes.Value()).IsOk() &&
                          badEnc3.EndRenderPass().IsOk(),
                  "encode_bg_before_pipe");
            auto badCb3 = badEnc3.Finish();
            Check(badCb3.IsOk(), "finish_bg_before_pipe");
            auto badSub3 = dev.Submit(badCb3.Value());
            Check(!badSub3.IsOk() && badSub3.GetError().code == ErrorCode::InvalidArgument,
                  "reject_bg_before_pipeline_in_gles3_preflight");

            // Zero-vertex / zero-instance draw skips cleanly without bumping drawCalls.
            const u64 drawsBeforeSkip = dev.GetStateCacheStats().drawCalls;
            CommandEncoder skipEnc;
            Check(skipEnc.Initialize(dev, alloc).IsOk(), "skip_enc_init");
            Check(skipEnc.BeginRenderPass(rp).IsOk() && skipEnc.SetPipeline(pipeRes.Value()).IsOk() &&
                          skipEnc.SetBindGroup(0, bgRes.Value()).IsOk() &&
                          skipEnc.SetVertexBuffer(0, vbRes.Value(), 0).IsOk() &&
                          skipEnc.Draw(0, 1, 0, 0).IsOk() && skipEnc.Draw(3, 0, 0, 0).IsOk() &&
                          skipEnc.EndRenderPass().IsOk(),
                  "encode_zero_count_draws");
            auto skipCb = skipEnc.Finish();
            Check(skipCb.IsOk() && dev.Submit(skipCb.Value()).IsOk(), "submit_zero_count_draws_ok");
            Check(dev.GetStateCacheStats().drawCalls == drawsBeforeSkip, "zero_count_draws_skipped");

            // Zero-extent half-axis resizes & resume(0, h) / resume(w, 0) keep surface suspended.
            Check(dev.ResizeSurface(0, 600).IsOk(), "resize_0x600_suspends");
            Check(dev.GetContextInfo().surfaceSuspended && dev.GetContextInfo().surfaceWidth == 0 &&
                          dev.GetContextInfo().surfaceHeight == 0,
                  "suspended_on_0x600");
            Check(dev.ResizeSurface(800, 0).IsOk(), "resize_800x0_suspends");
            Check(dev.GetContextInfo().surfaceSuspended, "suspended_on_800x0");
            Check(dev.ResumeSurface(&fakeWindowSentinel, 0, 1080).IsOk(), "resume_0x1080_remains_suspended");
            Check(dev.GetContextInfo().surfaceSuspended, "suspended_after_resume_0x1080");
            Check(!dev.Submit(cbRes.Value()).IsOk(), "submit_rejected_after_resume_0x1080");
            Check(dev.ResumeSurface(nullptr, 2400, 1080).IsOk(), "resume_pbuffer_restores_active");
            Check(!dev.GetContextInfo().surfaceSuspended && dev.GetContextInfo().isPbuffer,
                  "resumed_pbuffer_flag_true");
            Check(dev.ResumeSurface(&fakeWindowSentinel, 2400, 1080).IsOk(), "resume_window_restores_window");
            Check(!dev.GetContextInfo().surfaceSuspended && !dev.GetContextInfo().isPbuffer,
                  "resumed_window_flag_false");

            // Swapchain zero-extent & oversized reconfigure rejected cleanly without breaking active swapchain.
            MockAndroidSurface zeroSurf(0, 480);
            SwapchainDesc badSwZero{};
            badSwZero.surface = &zeroSurf;
            badSwZero.width = 0;
            badSwZero.height = 0;
            badSwZero.format = Format::RGBA8Unorm;
            auto badSwZeroRes = dev.CreateSwapchain(badSwZero);
            Check(!badSwZeroRes.IsOk() && badSwZeroRes.GetError().code == ErrorCode::InvalidState,
                  "reject_swapchain_zero_surface_extent");
            SwapchainDesc badSwOver{};
            badSwOver.surface = &surf;
            badSwOver.width = maxTexDim + 1u;
            badSwOver.height = 480;
            badSwOver.format = Format::RGBA8Unorm;
            Check(!dev.CreateSwapchain(badSwOver).IsOk(), "reject_swapchain_oversized_width");
            SwapchainDesc badSwNull{};
            badSwNull.surface = nullptr;
            badSwNull.width = 320;
            badSwNull.height = 240;
            badSwNull.format = Format::RGBA8Unorm;
            Check(!dev.CreateSwapchain(badSwNull).IsOk(), "reject_swapchain_null_surface");
            Check(!dev.ReconfigureSwapchain(swRes.Value(), 0, 1080).IsOk(), "reject_reconfigure_zero_width");
            Check(!dev.ReconfigureSwapchain(swRes.Value(), 2400, 0).IsOk(), "reject_reconfigure_zero_height");
            Check(!dev.ReconfigureSwapchain(swRes.Value(), maxTexDim + 1u, 1080).IsOk(),
                  "reject_reconfigure_oversized_width");
        }

        // 9. EGL_CONTEXT_LOST marks every operational path fail-closed.
        dev.NotifyExternalContextLost();
        Check(dev.IsLost() && dev.GetContextInfo().contextLost && dev.GetContextInfo().surfaceSuspended,
              "context_lost_marked");
        Check(!dev.LastDiagnostic().IsEmpty(), "context_lost_diagnostic_set");
        Check(!dev.Submit(cbRes.Value()).IsOk(), "submit_rejected_after_context_lost");
        Check(!dev.ResizeSurface(800, 600).IsOk(), "resize_rejected_after_context_lost");
        Check(!dev.SuspendSurface().IsOk(), "suspend_rejected_after_context_lost");
        Check(!dev.ResumeSurface(&fakeWindowSentinel, 800, 600).IsOk(), "resume_rejected_after_context_lost");
        Check(!dev.WaitIdle().IsOk(), "wait_idle_rejected_after_context_lost");
        Check(!dev.CreateBuffer(vbDesc).IsOk(), "create_buffer_rejected_after_context_lost");
        Check(!dev.CreateTexture(colorDesc).IsOk(), "create_texture_rejected_after_context_lost");
        Check(!dev.WriteBuffer(vbRes.Value(), 0, Span<const u8>(vbData, 4)).IsOk(),
              "write_buffer_rejected_after_context_lost");
        Check(!dev.WriteTexturePixels(r8Up, r8Pixels.AsSpan()).IsOk(),
              "write_texture_rejected_after_context_lost");
        Check(!dev.ReadTextureRGBA8TopLeft(colorRes.Value(), 0, Span<u8>(readback, sizeof(readback))).IsOk(),
              "readback_rejected_after_context_lost");
        Check(!dev.Present(swRes.Value(), img3.Value(), resumed).IsOk(), "present_rejected_after_context_lost");
        dev.Poll(); // Must remain safe no-op while lost.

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

    // 10. Context-lost full device recreation + zero-extent Create fallback (defaults to 128x128).
    {
        String diag2(alloc);
        Gles3DeviceDesc zeroDesc{};
        zeroDesc.width = 0;
        zeroDesc.height = 0;
        zeroDesc.depth = false;
        zeroDesc.enableMockDriverForTests = true;
        auto recreatedRes = Gles3Device::Create(alloc, zeroDesc, &diag2);
        Check(recreatedRes.IsOk(), "recreate_after_context_lost_ok");
        if (recreatedRes.IsOk()) {
            Gles3Device& dev2 = *recreatedRes.Value();
            Check(!dev2.IsLost() && !dev2.GetContextInfo().contextLost && !dev2.GetContextInfo().surfaceSuspended,
                  "recreated_device_healthy");
            Check(dev2.GetContextInfo().contextGeneration == 1u, "recreated_context_gen_1");
            Check(dev2.GetContextInfo().surfaceWidth == 128u && dev2.GetContextInfo().surfaceHeight == 128u,
                  "zero_extent_create_defaults_to_128x128");
            Check(dev2.GetContextInfo().isPbuffer, "null_window_create_is_pbuffer");

            MockAndroidSurface surf2(128, 128);
            SwapchainDesc sw2Desc{};
            sw2Desc.surface = &surf2;
            sw2Desc.width = 128;
            sw2Desc.height = 128;
            sw2Desc.format = Format::RGBA8Unorm;
            auto sw2 = dev2.CreateSwapchain(sw2Desc);
            Check(sw2.IsOk(), "recreated_create_swapchain");
            auto img = dev2.AcquireNextImage(sw2.Value());
            Check(img.IsOk(), "recreated_acquire_image");
            CommandEncoder enc2;
            Check(enc2.Initialize(dev2, alloc).IsOk(), "recreated_encoder_init");
            RenderPassColorAttachment ca2{};
            ca2.view = img.Value().view;
            ca2.loadOp = LoadOp::Clear;
            ca2.storeOp = StoreOp::Store;
            ca2.clearValue = {0.5f, 0.5f, 0.5f, 1.0f};
            RenderPassDesc rp2{};
            rp2.colorAttachments = Span<const RenderPassColorAttachment>(&ca2, 1);
            Check(enc2.BeginRenderPass(rp2).IsOk() && enc2.EndRenderPass().IsOk(), "recreated_encode_pass");
            auto cb2 = enc2.Finish();
            Check(cb2.IsOk(), "recreated_finish_cb");
            auto tok2 = dev2.Submit(cb2.Value());
            Check(tok2.IsOk(), "recreated_submit_ok");
            Check(dev2.Present(sw2.Value(), img.Value(), tok2.Value()).IsOk(), "recreated_present_ok");
            Check(dev2.WaitIdle().IsOk() && dev2.IsComplete(tok2.Value()), "recreated_wait_idle_complete");
            Check(dev2.GetStateCacheStats().swapBuffersCalls == 1u, "recreated_swap_count_1");
            (void)dev2.DestroySwapchain(sw2.Value());
            dev2.CollectGarbage();
        }
    }

    const uint64_t leaks = heap.ActiveCount();
    const uint64_t leakBytes = heap.ActiveBytes();
    Check(leaks == 0 && leakBytes == 0, "foundation_zero_leaks");
    Check(heap.InvalidDeallocationCount() == 0 && heap.CrossContextDeallocationCount() == 0,
          "foundation_zero_invalid_or_cross_free");
    printf("NOVA_RHI_GLES3_TESTS checks=%d failures=%d leaks=%llu\n",
           g_checks, g_failures, static_cast<unsigned long long>(leaks));
    return (g_failures == 0 && leaks == 0 && leakBytes == 0) ? 0 : 1;
}
