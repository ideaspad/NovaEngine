#pragma once

// Included in test_ui.cpp. NullDevice validates the draw and its resource lifetime.
// Pixel comparisons are performed separately by the WebGL2 consumer.
struct C15GlyphPass {
    rhi::TextureHandle target{};
    rhi::TextureViewHandle targetView{};
    rhi::TextureViewHandle glyphView{};
    rhi::BindGroupLayoutHandle bindings{};
    rhi::BindGroupHandle group{};
    rhi::PipelineLayoutHandle layout{};
    rhi::ShaderModuleHandle vs{};
    rhi::ShaderModuleHandle fs{};
    rhi::RenderPipelineHandle pipeline{};

    template <typename T>
    static bool Take(const Result<T>& result, T& handle) noexcept {
        if (result.IsErr()) {
            return false;
        }
        handle = result.Value();
        return true;
    }

    bool Initialize(rhi::NullDevice& device, rhi::TextureHandle sampled) noexcept {
        rhi::TextureDesc desc{};
        desc.extent = {320u, 200u, 1u};
        desc.format = rhi::Format::RGBA8Unorm;
        desc.mipLevels = 1u;
        desc.usage = rhi::TextureUsage::ColorAttachment;
        const rhi::BindingLayoutEntry slot{0u, rhi::BindingType::SampledTexture, rhi::ShaderStage::Fragment, 1u};
        if (!Take(device.CreateTexture(desc), target) ||
            !Take(device.CreateTextureView(target, {}), targetView) ||
            !Take(device.CreateTextureView(sampled, {}), glyphView) ||
            !Take(device.CreateBindGroupLayout({{}, 0u, {&slot, 1u}}), bindings)) {
            return false;
        }
        const rhi::BindGroupEntry entry{0u, rhi::BindGroupResource::FromTextureView(glyphView)};
        if (!Take(device.CreateBindGroup({{}, bindings, {&entry, 1u}}), group) ||
            !Take(device.CreatePipelineLayout({{}, {&bindings, 1u}}), layout) ||
            !Take(device.CreateShaderModule({{}, rhi::ShaderStage::Vertex, "main", "null vs"}), vs) ||
            !Take(device.CreateShaderModule({{}, rhi::ShaderStage::Fragment, "main", "null fs"}), fs)) {
            return false;
        }
        rhi::ColorTargetState color{};
        color.format = desc.format;
        rhi::RenderPipelineDesc pipe{};
        pipe.vertexShader = vs;
        pipe.fragmentShader = fs;
        pipe.layout = layout;
        pipe.colorTargets = Span<const rhi::ColorTargetState>(&color, 1u);
        return Take(device.CreateRenderPipeline(pipe), pipeline);
    }

    void Release(rhi::NullDevice& device) noexcept {
        CHECK("C15-ATLAS", device.DestroyBindGroup(group).IsOk());
        CHECK("C15-ATLAS", device.DestroyRenderPipeline(pipeline).IsOk());
        CHECK("C15-ATLAS", device.DestroyPipelineLayout(layout).IsOk());
        CHECK("C15-ATLAS", device.DestroyBindGroupLayout(bindings).IsOk());
        CHECK("C15-ATLAS", device.DestroyShaderModule(fs).IsOk());
        CHECK("C15-ATLAS", device.DestroyShaderModule(vs).IsOk());
        CHECK("C15-ATLAS", device.DestroyTextureView(glyphView).IsOk());
        CHECK("C15-ATLAS", device.DestroyTextureView(targetView).IsOk());
        CHECK("C15-ATLAS", device.DestroyTexture(target).IsOk());
    }

    rhi::SubmissionToken Submit(TestRhiFixture& fx, const UiDrawRecord& draw, uint32_t firstIndex,
                                uint32_t count, bool injectFailure = false) const noexcept {
        rhi::CommandEncoder encoder;
        rhi::RenderPassColorAttachment attachment{};
        attachment.view = targetView;
        attachment.loadOp = rhi::LoadOp::Clear;
        attachment.storeOp = rhi::StoreOp::Store;
        rhi::RenderPassDesc pass{};
        pass.colorAttachments = Span<const rhi::RenderPassColorAttachment>(&attachment, 1u);
        CHECK("C15-ATLAS", encoder.Initialize(*fx.device, fx.allocator).IsOk());
        CHECK("C15-ATLAS", encoder.BeginRenderPass(pass).IsOk());
        CHECK("C15-ATLAS", encoder.SetPipeline(pipeline).IsOk());
        CHECK("C15-ATLAS", encoder.SetScissor(draw.scissorRect).IsOk());
        CHECK("C15-ATLAS", encoder.SetBindGroup(0u, group).IsOk());
        CHECK("C15-ATLAS", encoder.SetVertexBuffer(0u, draw.vertexBuffer, 0u).IsOk());
        CHECK("C15-ATLAS", encoder.SetIndexBuffer(draw.indexBuffer, rhi::IndexFormat::Uint32, 0u).IsOk());
        CHECK("C15-ATLAS", encoder.DrawIndexed(count, 1u, firstIndex, 0, 0u).IsOk());
        CHECK("C15-ATLAS", encoder.EndRenderPass().IsOk());
        const Result<rhi::CommandBuffer> commands = encoder.Finish();
        CHECK("C15-ATLAS", commands.IsOk());
        if (commands.IsErr()) {
            return {};
        }
        if (injectFailure) {
            fx.device->SimulateNextSubmitFailure();
        }
        const Result<rhi::SubmissionToken> token = fx.device->Submit(commands.Value());
        CHECK("C15-ATLAS", injectFailure ? token.Code() == ErrorCode::InternalError : token.IsOk());
        return token.IsOk() ? token.Value() : rhi::SubmissionToken{};
    }
};

// Follow the UV written by Graphics2D all the way to the R8 texels. The repeated A
// occupies one slot, which moves when a larger glyph takes over its old location.
uint64_t C15GlyphCoverage(const DynamicGlyphAtlas& atlas, render::Vertex2D topLeft,
                          render::Vertex2D bottomRight) noexcept {
    const uint32_t width = atlas.Stats().pageWidth;
    const uint32_t height = atlas.Stats().pageHeight;
    const uint32_t x = static_cast<uint32_t>(topLeft.u * width);
    const uint32_t y = static_cast<uint32_t>(topLeft.v * height);
    const uint32_t endX = static_cast<uint32_t>(bottomRight.u * width);
    const uint32_t endY = static_cast<uint32_t>(bottomRight.v * height);
    const Span<const uint8_t> pixels = atlas.PagePixelsR8(0u);
    if (x >= endX || y >= endY || endX > width || endY > height || pixels.Size() != width * height) {
        return 0u;
    }
    uint64_t hash = 0u;
    for (uint32_t row = y; row < endY; ++row) {
        hash = Hash64(pixels.Data() + row * width + x, endX - x, hash);
    }
    return hash;
}

void CheckC15GlyphUvs(TestRhiFixture& fx, UiSystemConfig config) noexcept {
    config.meshSubmitMode = UiMeshSubmitMode::CpuTransformed;
    UiSystem ui;
    const int before = g_failures;
    CHECK("C15-UV", ui.Initialize(config).IsOk());
    if (g_failures != before) {
        return;
    }
    const Result<UiContextHandle> created = ui.CreateContext(StringView("c15_uv"), 320, 200);
    CHECK("C15-UV", created.IsOk());
    if (created.IsErr()) {
        return;
    }
    const UiContextHandle ctx = created.Value();
    const char* rml = "<rml><head><style>body {font-family:NovaCJK; font-size:24px;}</style></head>"
                      "<body><div>AAA</div></body></rml>";
    ui.BeginFrame();
    fx.g2d.BeginFrame();
    CHECK("C15-UV", ui.LoadDocumentFromMemory(ctx, StringView(rml), StringView("uv.rml")).IsOk());
    CHECK("C15-UV", ui.UpdateContext(ctx).IsOk() && ui.RenderContext(ctx).IsOk());
    CHECK("C15-UV", fx.g2d.MeshVertices().Size() == 12u);
    if (g_failures != before) {
        return;
    }
    DynamicGlyphAtlas& atlas = *ui.GetAtlas();
    const render::Vertex2D oldStart = fx.g2d.MeshVertices()[0];
    const render::Vertex2D oldEnd = fx.g2d.MeshVertices()[2];
    const uint64_t oldCoverage = C15GlyphCoverage(atlas, oldStart, oldEnd);
    CHECK("C15-UV", oldCoverage != 0u);
    ui.NotifyFrameSubmitted({});
    fx.device->CompleteAllSubmissions();
    ui.BeginFrame();
    fx.g2d.BeginFrame();
    const Result<UiTextMetrics> pressure = ui.MeasureText(StringView("\xE4\xB8\x80"), 38);
    CHECK("C15-UV", pressure.IsOk() && pressure.Value().missingCount == 0u);
    CHECK("C15-UV", atlas.Stats().pagesEvicted == 1u);
    CHECK("C15-UV", C15GlyphCoverage(atlas, oldStart, oldEnd) != oldCoverage);
    CHECK("C15-UV", ui.UpdateContext(ctx).IsOk() && ui.RenderContext(ctx).IsOk());
    CHECK("C15-UV", fx.g2d.MeshVertices().Size() == 12u);
    if (fx.g2d.MeshVertices().Size() == 12u) {
        const Span<const render::Vertex2D> vertices = fx.g2d.MeshVertices();
        for (size_t i = 0u; i < 12u; i += 4u) {
            CHECK("C15-UV", vertices[i].u != oldStart.u || vertices[i].v != oldStart.v);
            CHECK("C15-UV", C15GlyphCoverage(atlas, vertices[i], vertices[i + 2u]) == oldCoverage);
        }
    }
    CHECK("C15-UV", atlas.Stats().atlasFullCount == 0u);
    ui.NotifyFrameSubmitted({});
    fx.device->CompleteAllSubmissions();
}

void CheckC15WhitespaceCache() noexcept {
    HeapAllocator heap;
    DynamicGlyphAtlas atlas;
    DesktopGlyphRasterizer raster;
    CHECK("C15-SPACE", atlas.Initialize(heap.Context(), {64u, 64u, 1u, 1u}).IsOk());
    const auto resolve = [&](GlyphKey key) { return atlas.ResolveGlyph(key, StringView("NovaCJK"), raster); };
    const GlyphKey visible{1u, 'A', 20u, 400u, 1000u, 0u, 1u};
    const auto warm = resolve(visible);
    CHECK("C15-SPACE", !warm.isPlaceholder && !warm.isWhitespace);
    GlyphKey space = visible;
    space.codepoint = ' ';
    uint64_t steadyBytes = 0u;
    for (uint32_t i = 0u; i < 2048u; ++i) {
        space.scaleMilli = static_cast<uint16_t>(1000u + i);
        const auto glyph = resolve(space);
        CHECK("C15-SPACE", glyph.isWhitespace && !glyph.isPlaceholder);
        if (i == 256u) steadyBytes = heap.ActiveBytes();
    }
    CHECK("C15-SPACE", heap.ActiveBytes() == steadyBytes && atlas.Stats().liveGlyphCount == 257u);
    CHECK("C15-SPACE", !atlas.Stats().pagesEvicted && !atlas.Stats().atlasFullCount);
    CHECK("C15-SPACE", atlas.RebindDevice(nullptr).IsOk());
    const uint64_t rasterized = atlas.Stats().glyphsRasterized;
    CHECK("C15-SPACE", resolve(space).isWhitespace && resolve(visible).atlasX == warm.atlasX);
    CHECK("C15-SPACE", atlas.Stats().glyphsRasterized == rasterized);
    CHECK("C15-SPACE", atlas.InvalidateCodepoint(' ') == 256u && atlas.Stats().liveGlyphCount == 1u);
    CHECK("C15-SPACE", resolve(space).isWhitespace);
    for (uint32_t i = 0; i < 64u && !atlas.Stats().pagesEvicted; ++i) {
        atlas.BeginFrame(i + 1u);
        (void)resolve(GlyphKey{1u, 0x4e00u + i, 20u, 400u, 1000u, 0u, 1u});
    }
    const uint64_t afterEviction = atlas.Stats().glyphsRasterized;
    CHECK("C15-SPACE", atlas.Stats().pagesEvicted && resolve(space).pageGeneration == atlas.PageGeneration(0u));
    CHECK("C15-SPACE", atlas.Stats().glyphsRasterized == afterEviction);
    atlas.Shutdown();
    CHECK("C15-SPACE", heap.ActiveCount() == 0u);
}

void CheckC15FontWrap(UiSystem& ui) noexcept {
    DynamicGlyphAtlas& atlas = *ui.GetAtlas();
    CHECK("C15-WRAP", ui.MeasureText(StringView("A "), 20).IsOk());
    const uint32_t generation = atlas.PageGeneration(0u);
    CHECK("C15-WRAP", atlas.PinPage(0u, generation));
    const uint64_t rasterized = atlas.Stats().glyphsRasterized;
    const auto occupied = atlas.GetPageInfo(0u).glyphCount;
    auto* raster = ui.GetDesktopRasterizer();
    for (uint32_t i = 0u; i < 255u; ++i) {
        ui.SetRasterizer(raster);
    }
    CHECK("C15-WRAP", atlas.Stats().liveGlyphCount == 0u && atlas.GetPageInfo(0u).glyphCount == occupied);
    CHECK("C15-WRAP", atlas.PageGeneration(0u) == generation && atlas.GetPageInfo(0u).pendingReaders != 0u);
    CHECK("C15-WRAP", ui.MeasureText(StringView("A "), 20).IsOk());
    CHECK("C15-WRAP", atlas.Stats().glyphsRasterized == rasterized + 2u);
    atlas.UnpinPage(0u, generation);
}

#if defined(__EMSCRIPTEN__)
void CheckC15WebStagingReuse() noexcept {
    struct UploadDevice final : rhi::DeviceBase {
        explicit UploadDevice(AllocatorContext allocator) noexcept
            : DeviceBase(allocator, rhi::DeviceCaps{rhi::BackendType::WebGL2}, rhi::DeviceDesc{}) {}
        uint32_t creates = 0;
        uint64_t bytes = 0;
        Result<rhi::BufferHandle> CreateBuffer(const rhi::BufferDesc& desc) override {
            ++creates;
            bytes = desc.size;
            return DeviceBase::CreateBuffer(desc);
        }
    };
    HeapAllocator heap;
    const auto alloc = heap.Context();
    auto device = MakeUnique<UploadDevice>(alloc, alloc);
    auto atlas = MakeUnique<DynamicGlyphAtlas>(alloc);
    CHECK("C15-STAGING", device && atlas);
    if (!device || !atlas) return;
    CHECK("C15-STAGING", atlas->Initialize(alloc, {512u, 512u, 2u, 1u}, device.Get()).IsOk());
    CHECK("C15-STAGING", atlas->FlushDirtyUploads().IsOk());
    const uint64_t initial = atlas->Stats().lastDirtyUploadBytes;
    CHECK("C15-STAGING", device->WaitIdle().IsOk());
    atlas->BeginFrame(1u);
    DesktopGlyphRasterizer raster;
    for (uint32_t i = 0; i < 64u; ++i) {
        const GlyphKey key{1u, 0x4e00u + i, 32u, 400u, 1000u, 0u, 1u};
        CHECK("C15-STAGING", !atlas->ResolveGlyph(key, StringView("NovaCJK"), raster).isPlaceholder);
    }
    CHECK("C15-STAGING", atlas->FlushDirtyUploads().IsOk());
    const uint64_t dirty = atlas->Stats().lastDirtyUploadBytes;
    CHECK("C15-STAGING", device->creates == 1u && device->bytes == 512u * 512u);
    CHECK("C15-STAGING", dirty > initial && dirty < device->bytes);
    atlas->Shutdown();
}
#endif

void TestC15Atlas() noexcept {
    const int before = g_failures;
#if defined(__EMSCRIPTEN__)
    CheckC15WebStagingReuse();
#endif
    CheckC15WhitespaceCache();
    TestRhiFixture fx;
    CHECK("C15-ATLAS", fx.Init());
    UiSystem ui;
    UiSystemConfig config{};
    config.allocator = fx.allocator;
    config.device = fx.device.Get();
    config.graphics2D = &fx.g2d;
    config.meshSubmitMode = UiMeshSubmitMode::ExternalGpuBuffers;
    config.atlasConfig = {64u, 64u, 1u, 1u};
    CHECK("C15-ATLAS", ui.Initialize(config).IsOk());
    if (g_failures != before) {
        return;
    }
    const char* css = "body {font-family:NovaCJK; font-size:20px; width:100%; height:100%;}"
                      "#clip {display:block; width:90px; height:36px; overflow:hidden;}"
                      "#inner {display:block; width:200px; height:120px;}";
    const char* rml = "<rml><head><link type=\"text/rcss\" href=\"atlas.rcss\"/></head>"
                      "<body><div id=\"clip\"><div id=\"inner\">ABC</div></div></body></rml>";
    CHECK("C15-ATLAS", ui.SetMemoryFile(StringView("atlas.rcss"), StringView(css)).IsOk());
    const Result<UiContextHandle> created = ui.CreateContext(StringView("c15_atlas"), 320, 200);
    CHECK("C15-ATLAS", created.IsOk());
    if (created.IsErr()) {
        return;
    }
    const UiContextHandle ctx = created.Value();
    ui.BeginFrame();
    CHECK("C15-ATLAS", ui.LoadDocumentFromMemory(ctx, StringView(rml), StringView("atlas.rml")).IsOk());
    CHECK("C15-ATLAS", ui.UpdateContext(ctx).IsOk());
    DynamicGlyphAtlas& atlas = *ui.GetAtlas();
    const uint32_t generation = atlas.PageGeneration(0u);
    // ABC fits the placeholder shelf. Keep a second row occupied until eviction.
    const Result<UiTextMetrics> fill = ui.MeasureText(StringView("\xE4\xBA\x8C"), 20);
    CHECK("C15-ATLAS", fill.IsOk() && fill.Value().missingCount == 0u);

    // The only draw lives inside overflow:hidden. No fallback draw may escape the failed clip.
    fx.g2d.BeginFrame();
    for (size_t i = 0u; i < render::Graphics2D::kMaxStackDepth; ++i) {
        CHECK("C15-CLIP", fx.g2d.PushClipRect({0, 0, 320u, 200u}).IsOk());
    }
    CHECK("C15-CLIP", ui.RenderContext(ctx).IsErr());
    CHECK("C15-CLIP", ui.GetRenderStats().clipRejections > 0u);
    CHECK("C15-CLIP", fx.g2d.Items().IsEmpty() && ui.LastFrameDraws().IsEmpty());
    CHECK("C15-CLIP", fx.g2d.ClipStackDepth() == render::Graphics2D::kMaxStackDepth);
    CHECK("C15-CLIP", atlas.GetPageInfo(0u).pendingReaders == 0u);
    ui.NotifyFrameSubmitted({});

    fx.g2d.BeginFrame();
    CHECK("C15-ATLAS", ui.RenderContext(ctx).IsOk());
    CHECK("C15-ATLAS", ui.LastFrameDraws().Size() == 1u);
    if (ui.LastFrameDraws().Size() != 1u) {
        return;
    }
    const UiDrawRecord first = ui.LastFrameDraws()[0];
    CHECK("C15-ATLAS", first.scissorEnabled && first.indexCount == 18u);
    CHECK("C15-ATLAS", first.rhiTexture.IsValid() && first.rhiTexture != atlas.GetPageInfo(0u).rhiTexture);
    rhi::SubmissionToken upload{};
    CHECK("C15-ATLAS", ui.FlushAtlasUploads(&upload).IsOk() && upload.IsValid());
    CHECK("C15-ATLAS", atlas.GetPageInfo(0u).lastUploadToken == upload);
    CHECK("C15-ATLAS", !atlas.GetPageInfo(0u).lastSubmittedToken.IsValid());
    fx.device->CompleteAllSubmissions();
    CHECK("C15-ATLAS", !atlas.IsPageInFlight(0u) && atlas.GetPageInfo(0u).pendingReaders > 0u);
    // The frame's recorded draw is still a reader even after the upload fence passed.
    const StringView pressure("\xE4\xB8\x80");
    ui.BeginFrame();
    const Result<UiTextMetrics> pending = ui.MeasureText(pressure, 38);
    CHECK("C15-ATLAS", pending.IsOk() && pending.Value().missingCount == 1u);
    CHECK("C15-ATLAS", atlas.Stats().readerEvictionBlockedCount == 1u && atlas.PageGeneration(0u) == generation);
    C15GlyphPass pass{};
    CHECK("C15-ATLAS", pass.Initialize(*fx.device, first.rhiTexture));
    if (g_failures != before) {
        return;
    }
    const rhi::SubmissionToken warm = pass.Submit(fx, first, 0u, first.indexCount);
    ui.NotifyFrameSubmitted(warm);
    CHECK("C15-ATLAS", atlas.GetPageInfo(0u).lastSubmittedToken == warm);
    fx.device->CompleteSubmissionsUpTo(warm.value);
    const uint32_t compiled = ui.GetRenderStats().compiledGeometries;
    const uint64_t generated = ui.GetContextStats(ctx).generateStringCalls;

    // Exercise the cached geometry path. Only the first two chunks reach the queue.
    ui.BeginFrame();
    fx.g2d.BeginFrame();
    CHECK("C15-ATLAS", ui.UpdateContext(ctx).IsOk() && ui.RenderContext(ctx).IsOk());
    CHECK("C15-ATLAS", ui.GetRenderStats().compiledGeometries == compiled);
    CHECK("C15-ATLAS", ui.GetContextStats(ctx).generateStringCalls == generated);
    CHECK("C15-ATLAS", ui.LastFrameDraws().Size() == 1u);
    if (ui.LastFrameDraws().Size() != 1u) {
        pass.Release(*fx.device);
        return;
    }
    const UiDrawRecord cached = ui.LastFrameDraws()[0];
    CHECK("C15-ATLAS", cached.geometryHandle == first.geometryHandle && cached.rhiTexture == first.rhiTexture);
    const Span<const rhi::TextureHandle> sampled(&cached.rhiTexture, 1u);
    const rhi::SubmissionToken a = pass.Submit(fx, cached, 0u, 6u);
    ui.NotifyBatchSubmitted(a, false, sampled);
    CHECK("C15-ATLAS", atlas.GetPageInfo(0u).lastSubmittedToken == a);
    const rhi::SubmissionToken b = pass.Submit(fx, cached, 6u, 6u);
    ui.NotifyBatchSubmitted(b, false, sampled);
    CHECK("C15-ATLAS", atlas.GetPageInfo(0u).lastSubmittedToken == b);
    const rhi::SubmissionToken failed = pass.Submit(fx, cached, 12u, 6u, true);
    CHECK("C15-ATLAS", !failed.IsValid());
    ui.NotifyBatchSubmitted(failed, true);
    fx.device->CompleteSubmissionsUpTo(a.value);
    CHECK("C15-ATLAS", atlas.GetPageInfo(0u).pendingReaders == 0u);
    CHECK("C15-ATLAS", atlas.GetPageInfo(0u).lastSubmittedToken == b && atlas.InFlightPageCount() == 1u);

    // This glyph fits a fresh page, but not one that also holds the 20 px CJK row.
    const GlyphAtlasStats baseline = atlas.Stats();
    ui.BeginFrame();
    const Result<UiTextMetrics> blocked = ui.MeasureText(pressure, 38);
    CHECK("C15-ATLAS", blocked.IsOk() && blocked.Value().missingCount == 1u);
    CHECK("C15-ATLAS", atlas.Stats().atlasFullCount == baseline.atlasFullCount + 1u);
    CHECK("C15-ATLAS", atlas.Stats().inFlightEvictionBlockedCount > baseline.inFlightEvictionBlockedCount);
    CHECK("C15-ATLAS", atlas.Stats().missingCodepointCount == baseline.missingCodepointCount);
    CHECK("C15-ATLAS", atlas.Stats().hostRasterizeFailureCount == baseline.hostRasterizeFailureCount);
    CHECK("C15-ATLAS", atlas.PageGeneration(0u) == generation && !fx.device->IsComplete(b));
    fx.device->CompleteSubmissionsUpTo(b.value);
    pass.Release(*fx.device);
    CHECK("C15-ATLAS", atlas.InFlightPageCount() == 0u);
    ui.BeginFrame();
    const Result<UiTextMetrics> retry = ui.MeasureText(pressure, 38);
    CHECK("C15-ATLAS", retry.IsOk() && retry.Value().missingCount == 0u);
    CHECK("C15-ATLAS", atlas.PageGeneration(0u) != generation);
    CHECK("C15-ATLAS", !atlas.PinPage(0u, generation) && !atlas.NotifyPageSubmitted(0u, generation, b));
    CHECK("C15-ATLAS", !atlas.GetPageInfo(0u).lastSubmittedToken.IsValid());

    // No DOM mutation. The old geometry and callback must both be replaced on the first redraw.
    ui.BeginFrame();
    fx.g2d.BeginFrame();
    CHECK("C15-ATLAS", ui.UpdateContext(ctx).IsOk() && ui.RenderContext(ctx).IsOk());
    CHECK("C15-ATLAS", ui.GetContextStats(ctx).generateStringCalls > generated);
    CHECK("C15-ATLAS", ui.LastFrameDraws().Size() == 1u);
    if (ui.LastFrameDraws().Size() == 1u) {
        const UiDrawRecord restored = ui.LastFrameDraws()[0];
        CHECK("C15-ATLAS", restored.geometryHandle != first.geometryHandle && restored.indexCount == first.indexCount);
        CHECK("C15-ATLAS", restored.rhiTexture.IsValid() && restored.rhiTexture != first.rhiTexture);
        CHECK("C15-ATLAS", restored.scissorEnabled && restored.scissorRect.width == first.scissorRect.width);
    }
    CHECK("C15-ATLAS", atlas.Stats().atlasFullCount == baseline.atlasFullCount + 1u);
    CHECK("C15-ATLAS", ui.PendingActionEvents(ctx).IsEmpty());
    ui.NotifyFrameSubmitted({});
    fx.device->CompleteAllSubmissions();
    CheckC15FontWrap(ui);
    ui.Shutdown();
    CheckC15GlyphUvs(fx, config);
    if (g_failures == before) {
        printf("PASS C15-ATLAS clip_rejected=1 cached=1 submitted_chunks=2 failed_chunk=3 "
               "upload=%llu last_sample=%llu delayed_eviction=1 stale_generation_rejected=1 regenerated=1 "
               "uv_coverage_matches=3\n",
               static_cast<unsigned long long>(upload.value), static_cast<unsigned long long>(b.value));
    }
}
