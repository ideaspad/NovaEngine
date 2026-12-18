// Included inside nova::render::test namespace after NullRendererFixture.

void TestG0901CameraUboAndSubframeInterpolation(TestContext& ctx) {
    TestAllocator alloc;
    {
        // Screen ortho UBO (top-left vs WebGL2 bottom-left flipV).
        const Camera2DUboData orthoTop = BuildScreenOrthoCameraUbo2D(1280.0f, 720.0f, false);
        const Camera2DUboData orthoFlip = BuildScreenOrthoCameraUbo2D(1280.0f, 720.0f, true);
        NOVA_CHECK(ctx, sizeof(Camera2DUboData) == 128u && alignof(Camera2DUboData) == 16u);
        NOVA_CHECK(ctx, AbsFloat(orthoTop.invHalfViewportX - (2.0f / 1280.0f)) < 1e-6f);
        NOVA_CHECK(ctx, AbsFloat(orthoTop.invHalfViewportY - (2.0f / 720.0f)) < 1e-6f);
        NOVA_CHECK(ctx, orthoTop.flipV == 0.0f && orthoFlip.flipV == 1.0f);
        NOVA_CHECK(ctx, AbsFloat(orthoTop.viewProj[5] + orthoFlip.viewProj[5]) < 1e-6f);
        NOVA_CHECK(ctx, AbsFloat(orthoTop.viewProj[13] + orthoFlip.viewProj[13]) < 1e-6f);

        // Shortest-arc angle interpolation across +/-pi boundary.
        const float a0 = 3.0f;
        const float a1 = -3.0f;
        const float aMid = InterpolateAngleShortest2D(a0, a1, 0.5f);
        NOVA_CHECK(ctx, AbsFloat(AbsFloat(aMid) - 3.14159265f) < 1e-3f);

        // Subframe interpolation validation & invalid-input rejection.
        Vec2 outPos{};
        float outRot = 0.0f;
        float outZoom = 0.0f;
        NOVA_CHECK(ctx, InterpolateCamera2DParams(Vec2(0.0f, 0.0f), 0.0f, 1.0f, Vec2(100.0f, 40.0f), 0.5f, 2.0f,
                                                  0.25f, outPos, outRot, outZoom)
                            .IsOk());
        NOVA_CHECK(ctx, outPos.ApproxEquals(Vec2(25.0f, 10.0f), 1e-4f));
        NOVA_CHECK(ctx, AbsFloat(outRot - 0.125f) < 1e-5f);
        NOVA_CHECK(ctx, AbsFloat(outZoom - 1.25f) < 1e-5f);
        NOVA_CHECK(ctx, InterpolateCamera2DParams(Vec2(0.0f, 0.0f), 0.0f, 1.0f, Vec2(10.0f, 10.0f), 0.0f, 1.0f,
                                                  -0.1f, outPos, outRot, outZoom)
                            .Code() == ErrorCode::InvalidArgument);
        NOVA_CHECK(ctx, InterpolateCamera2DParams(Vec2(0.0f, 0.0f), 0.0f, 0.0f, Vec2(10.0f, 10.0f), 0.0f, 1.0f,
                                                  0.5f, outPos, outRot, outZoom)
                            .Code() == ErrorCode::InvalidArgument);

        // CanvasComposer subframe-interpolated WorldCanvas vs fixed ScreenCanvas UBO.
        camera::Camera2DSystem camSys;
        NOVA_CHECK(ctx, SetupCameraSystem(camSys, 1u, 1280u, 720u, Vec2(0.0f, 0.0f), 1.0f, 0.0f));
        const camera::Camera2DSnapshot snap = camSys.GetSnapshot(1u).Value();

        CanvasComposer composer;
        NOVA_CHECK(ctx, composer.RegisterWorldCanvas(1u, 1u, 0).IsOk());
        NOVA_CHECK(ctx, composer.RegisterScreenCanvas(2u, 1u, 100).IsOk());

        camera::Camera2DState prevState{};
        prevState.position = Vec2(0.0f, 0.0f);
        prevState.zoom = 1.0f;
        prevState.rotation = 0.0f;

        camera::Camera2DState currState{};
        currState.position = Vec2(200.0f, -100.0f);
        currState.zoom = 2.0f;
        currState.rotation = 0.4f;

        NOVA_CHECK(ctx, composer.BindInterpolatedCamera(1u, prevState, currState, snap.layout, 0.5f).IsOk());
        NOVA_CHECK(ctx, composer.BindInterpolatedCamera(2u, prevState, currState, snap.layout, 0.5f).IsOk());

        Camera2DUboData worldUbo{};
        Camera2DUboData screenUbo{};
        Camera2DUboData directUbo{};
        NOVA_CHECK(ctx, composer.BuildCanvasCameraUbo(1u, true, worldUbo).IsOk());
        NOVA_CHECK(ctx, composer.BuildCanvasCameraUbo(2u, true, screenUbo).IsOk());
        NOVA_CHECK(ctx, CanvasComposer::BuildInterpolatedCameraUbo(prevState, currState, snap.layout, 0.5f, true,
                                                                   directUbo)
                            .IsOk());
        NOVA_CHECK(ctx, std::memcmp(&worldUbo, &directUbo, sizeof(Camera2DUboData)) == 0);
        NOVA_CHECK(ctx, AbsFloat(worldUbo.cameraPosX - 100.0f) < 1e-4f);
        NOVA_CHECK(ctx, AbsFloat(worldUbo.cameraPosY + 50.0f) < 1e-4f);
        NOVA_CHECK(ctx, AbsFloat(worldUbo.cameraZoom - 1.5f) < 1e-4f);
        NOVA_CHECK(ctx, AbsFloat(worldUbo.interpolationAlpha - 0.5f) < 1e-5f);
        // ScreenCanvas remains invariant to camera pan/zoom/rotation.
        NOVA_CHECK(ctx, AbsFloat(screenUbo.cameraZoom - 1.0f) < 1e-5f && AbsFloat(screenUbo.cameraRotation) < 1e-5f);
        NOVA_CHECK(ctx, std::memcmp(worldUbo.viewProj, screenUbo.viewProj, sizeof(worldUbo.viewProj)) != 0);
    }
    NOVA_CHECK(ctx, alloc.ActiveBlocks() == 0u);
}

void TestG0902FiveBlendPipelinesAndSampling(TestContext& ctx) {
    TestAllocator alloc;
    {
        NullRendererFixture fx;
        NOVA_CHECK(ctx, fx.Create(alloc.Context(), 8192u, 8192u, 8192u, false));
        if (!fx.device) {
            return;
        }
        auto& device = *fx.device.Get();

        // Verify all 5 canonical blend states are distinct and exact.
        const rhi::BlendState bsOpaque = MakeBlendState2D(BlendMode2D::Opaque);
        const rhi::BlendState bsAlpha = MakeBlendState2D(BlendMode2D::Alpha);
        const rhi::BlendState bsPremul = MakeBlendState2D(BlendMode2D::PremultipliedAlpha);
        const rhi::BlendState bsAdd = MakeBlendState2D(BlendMode2D::Additive);
        const rhi::BlendState bsMul = MakeBlendState2D(BlendMode2D::Multiply);
        NOVA_CHECK(ctx, !bsOpaque.enabled);
        NOVA_CHECK(ctx, bsAlpha.enabled && bsAlpha.color.srcFactor == rhi::BlendFactor::SrcAlpha &&
                            bsAlpha.color.dstFactor == rhi::BlendFactor::OneMinusSrcAlpha);
        NOVA_CHECK(ctx, bsPremul.enabled && bsPremul.color.srcFactor == rhi::BlendFactor::One &&
                            bsPremul.color.dstFactor == rhi::BlendFactor::OneMinusSrcAlpha);
        NOVA_CHECK(ctx, bsAdd.enabled && bsAdd.color.srcFactor == rhi::BlendFactor::SrcAlpha &&
                            bsAdd.color.dstFactor == rhi::BlendFactor::One);
        NOVA_CHECK(ctx, bsMul.enabled && bsMul.color.srcFactor == rhi::BlendFactor::DstColor &&
                            bsMul.color.dstFactor == rhi::BlendFactor::OneMinusSrcAlpha);

        // Create real 5-blend pipeline sets on NullDevice for both InstancedQuad48B and IndexedMesh20B.
        const Instance2DVertexLayoutSpec instSpec = MakeInstance2DVertexLayout(0u);
        const Vertex2DVertexLayoutSpec meshSpec = MakeVertex2DVertexLayout(0u);
        rhi::RenderPipelineDesc baseDesc{};
        baseDesc.label = StringView("G09.BlendPipe");
        baseDesc.layout = fx.pipeLayout;
        baseDesc.vertexShader = fx.vs;
        baseDesc.fragmentShader = fx.fs;
        baseDesc.vertexLayout = instSpec.Desc();
        baseDesc.primitive.cullMode = rhi::CullMode::None;

        BlendPipelineSet2D instBlends{};
        BlendPipelineSet2D meshBlends{};
        NOVA_CHECK(ctx, CreateBlendPipelines2D(device, baseDesc, rhi::Format::RGBA8Unorm, instBlends).IsOk());
        NOVA_CHECK(ctx, instBlends.HasAll());
        baseDesc.vertexLayout = meshSpec.Desc();
        NOVA_CHECK(ctx, CreateBlendPipelines2D(device, baseDesc, rhi::Format::RGBA8Unorm, meshBlends).IsOk());
        NOVA_CHECK(ctx, meshBlends.HasAll());

        // Distinct handles for all 5 blend modes.
        for (uint32_t i = 0u; i < kBlendMode2DCount; ++i) {
            for (uint32_t j = i + 1u; j < kBlendMode2DCount; ++j) {
                NOVA_CHECK(ctx, instBlends.Get(static_cast<BlendMode2D>(i)) !=
                                    instBlends.Get(static_cast<BlendMode2D>(j)));
            }
        }

        // Nearest and Linear samplers via MakeSamplerDesc2D.
        const auto sNearest = device.CreateSampler(MakeSamplerDesc2D(FilterMode2D::Nearest));
        const auto sLinear = device.CreateSampler(MakeSamplerDesc2D(FilterMode2D::Linear));
        NOVA_CHECK(ctx, sNearest.IsOk() && sLinear.IsOk() && sNearest.Value() != sLinear.Value());
        if (!sNearest || !sLinear) {
            return;
        }

        const auto texA = fx.MakeSampledTexture();
        const auto texB = fx.MakeSampledTexture();

        Graphics2D g;
        Batcher2D batcher;
        NOVA_CHECK(ctx, g.Initialize(alloc.Context(), 32u, 32u, 32u).IsOk());
        NOVA_CHECK(ctx, batcher.Initialize(alloc.Context(), 32u, 32u, 32u).IsOk());
        g.SetBlendPipelines(instBlends, meshBlends);
        g.SetDefaultSamplers(sNearest.Value(), sLinear.Value());

        const Rect2 uv(Vec2(0.0f, 0.0f), Vec2(1.0f, 1.0f));
        const Rect2 dst(Vec2(0.0f, 0.0f), Vec2(32.0f, 32.0f));
        // Emit all 5 blend modes in order, then switch Linear vs Nearest on Alpha while preserving A/B/A order.
        const BlendMode2D modes[5] = {BlendMode2D::Opaque, BlendMode2D::Alpha, BlendMode2D::PremultipliedAlpha,
                                      BlendMode2D::Additive, BlendMode2D::Multiply};
        for (int i = 0; i < 5; ++i) {
            DrawSubmitOptions opt{};
            opt.blendMode = static_cast<uint8_t>(modes[i]);
            opt.filterMode = FilterMode2D::Nearest;
            NOVA_CHECK(ctx, g.DrawImage(texA, uv, dst, 0.0f, 0.0f, 0xFFFFFFFFu, opt).IsOk());
        }
        // Alpha + Linear A, B, A -> single batch with slot 0, 1, 0 in A/B/A order.
        DrawSubmitOptions linOpt{};
        linOpt.blendMode = static_cast<uint8_t>(BlendMode2D::Alpha);
        linOpt.filterMode = FilterMode2D::Linear;
        NOVA_CHECK(ctx, g.DrawImage(texA, uv, dst, 0.0f, 0.0f, 0x80FFFFFFu, linOpt).IsOk());
        NOVA_CHECK(ctx, g.DrawImage(texB, uv, dst, 0.0f, 0.0f, 0x80FFFFFFu, linOpt).IsOk());
        NOVA_CHECK(ctx, g.DrawImage(texA, uv, dst, 0.0f, 0.0f, 0x80FFFFFFu, linOpt).IsOk());

        NOVA_CHECK(ctx, batcher.Compile(g, {}).IsOk());
        NOVA_CHECK(ctx, batcher.Batches().Size() == 6u);
        for (size_t i = 0u; i < 5u; ++i) {
            NOVA_CHECK(ctx, batcher.Batches()[i].key.pipeline == instBlends.Get(modes[i]));
            NOVA_CHECK(ctx, batcher.Batches()[i].key.sampler == sNearest.Value());
        }
        const DrawBatch2D& linBatch = batcher.Batches()[5];
        NOVA_CHECK(ctx, linBatch.key.pipeline == instBlends.Get(BlendMode2D::Alpha) &&
                            linBatch.key.sampler == sLinear.Value() && linBatch.elementCount == 3u &&
                            linBatch.textureSlotCount == 2u);
        NOVA_CHECK(ctx, UnpackInstanceTexSlot(batcher.UploadInstances()[5].packedFlags) == 0u &&
                            UnpackInstanceTexSlot(batcher.UploadInstances()[6].packedFlags) == 1u &&
                            UnpackInstanceTexSlot(batcher.UploadInstances()[7].packedFlags) == 0u);

        NOVA_CHECK(ctx, DestroyBlendPipelines2D(device, instBlends).IsOk());
        NOVA_CHECK(ctx, DestroyBlendPipelines2D(device, meshBlends).IsOk());
        NOVA_CHECK(ctx, device.DestroySampler(sNearest.Value()).IsOk());
        NOVA_CHECK(ctx, device.DestroySampler(sLinear.Value()).IsOk());
    }
    NOVA_CHECK(ctx, alloc.ActiveBlocks() == 0u);
}

void TestG0903SdfRoundedRectAndHighBitFlagsFidelity(TestContext& ctx) {
    TestAllocator alloc;
    {
        // CPU SDF reference checks (center inside, sharp corner outside rounded arc, boundary near 0).
        const Vec2 halfSize(50.0f, 30.0f);
        const float radius = 10.0f;
        NOVA_CHECK(ctx, EvaluateRoundedRectSdf2D(Vec2(0.0f, 0.0f), halfSize, radius) < -20.0f);
        NOVA_CHECK(ctx, EvaluateRoundedRectSdf2D(Vec2(50.0f, 30.0f), halfSize, radius) > 4.0f);
        NOVA_CHECK(ctx, AbsFloat(EvaluateRoundedRectSdf2D(Vec2(50.0f, 0.0f), halfSize, radius)) < 1e-5f);
        NOVA_CHECK(ctx, EvaluateRoundedRectCoverage2D(Vec2(0.0f, 0.0f), halfSize, radius, 1.0f) == 1.0f);
        NOVA_CHECK(ctx, EvaluateRoundedRectCoverage2D(Vec2(50.0f, 30.0f), halfSize, radius, 1.0f) == 0.0f);

        // RFC-0013 §05 / RENDERING_ACCEPTANCE §2.3 exact integer precision boundary:
        // Two rounded rects with cornerRadius=1.0 (8.8 fixed = 256), ShapeType2D::SDFRect (1), blendFlags=0,
        // on texture slots 0 and 1 MUST produce exact packedFlags 16,777,232 and 16,777,233.
        const uint32_t expectedSlot0 = PackInstanceFlags(0u, ShapeType2D::SDFRect, 0u, EncodeCornerRadius8_8(1.0f));
        const uint32_t expectedSlot1 = PackInstanceFlags(1u, ShapeType2D::SDFRect, 0u, EncodeCornerRadius8_8(1.0f));
        NOVA_CHECK(ctx, expectedSlot0 == 16777232u && expectedSlot1 == 16777233u);

        Graphics2D g;
        Batcher2D batcher;
        NOVA_CHECK(ctx, g.Initialize(alloc.Context(), 16u, 16u, 16u).IsOk());
        NOVA_CHECK(ctx, batcher.Initialize(alloc.Context(), 16u, 16u, 16u).IsOk());

        const auto tex0 = rhi::MakeHandle<rhi::TextureTag>(1u, 10u, 1u);
        const auto tex1 = rhi::MakeHandle<rhi::TextureTag>(1u, 11u, 1u);

        // Emit via DrawRoundedRect (clamps excessive radius cleanly) + raw SDF instances with 2 distinct textures.
        DrawSubmitOptions opt{};
        opt.blendMode = 0u;
        g.SetWhiteTexture(tex0);
        NOVA_CHECK(ctx, g.DrawRoundedRect(Rect2(Vec2(0.0f, 0.0f), Vec2(20.0f, 20.0f)), 0xFF112233u, 50.0f, 0.25f,
                                          0.0f, opt)
                            .IsOk());
        // Excess radius 50 on 20x20 rect clamped to 10.0 (2560 in 8.8).
        NOVA_CHECK(ctx, UnpackInstanceCornerRadius8_8(g.Instances()[0].packedFlags) == EncodeCornerRadius8_8(10.0f));
        NOVA_CHECK(ctx, AbsFloat(g.Instances()[0].rotation - 0.25f) < 1e-6f);

        g.BeginFrame();
        Instance2D inst0{};
        inst0.x = 32.0f;
        inst0.y = 32.0f;
        inst0.sx = 24.0f;
        inst0.sy = 24.0f;
        inst0.colorRGBA = PackRGBA8(255u, 32u, 32u, 255u);
        inst0.packedFlags = PackInstanceFlags(0u, ShapeType2D::SDFRect, 0u, EncodeCornerRadius8_8(1.0f));

        Instance2D inst1 = inst0;
        inst1.x = 64.0f;
        inst1.colorRGBA = PackRGBA8(32u, 255u, 32u, 255u);

        NOVA_CHECK(ctx, g.DrawInstances(tex0, Span<const Instance2D>(&inst0, 1u), opt).IsOk());
        NOVA_CHECK(ctx, g.DrawInstances(tex1, Span<const Instance2D>(&inst1, 1u), opt).IsOk());
        NOVA_CHECK(ctx, g.DrawInstances(tex0, Span<const Instance2D>(&inst0, 1u), opt).IsOk());

        BatcherConfig cfg{};
        cfg.maxTextureSlots = 2u;
        NOVA_CHECK(ctx, batcher.Compile(g, cfg).IsOk());
        NOVA_CHECK(ctx, batcher.Batches().Size() == 1u && batcher.UploadInstances().Size() == 3u);
        // Exact bit-for-bit high-28-bit + low-4-bit slot fidelity in uploaded instances (A/B/A -> 0/1/0).
        NOVA_CHECK(ctx, batcher.UploadInstances()[0].packedFlags == 16777232u);
        NOVA_CHECK(ctx, batcher.UploadInstances()[1].packedFlags == 16777233u);
        NOVA_CHECK(ctx, batcher.UploadInstances()[2].packedFlags == 16777232u);
        // Original cached source instances must NEVER be mutated by Batcher2D::Compile.
        NOVA_CHECK(ctx, g.Instances()[1].packedFlags == 16777232u);
    }
    NOVA_CHECK(ctx, alloc.ActiveBlocks() == 0u);
}

void TestG0904CustomMaterialSlotsAndVariantSelection(TestContext& ctx) {
    TestAllocator alloc;
    {
        NullRendererFixture fx;
        NOVA_CHECK(ctx, fx.Create(alloc.Context(), 8192u, 8192u, 8192u, false));
        if (!fx.device) {
            return;
        }
        auto& device = *fx.device.Get();
        const uint32_t epoch = device.GetEpoch();
        const auto texA = fx.MakeSampledTexture();
        const auto maskA = fx.MakeSampledTexture();
        const auto maskB = fx.MakeSampledTexture();
        const auto viewA = device.CreateTextureView(maskA, {});
        const auto viewB = device.CreateTextureView(maskB, {});
        NOVA_CHECK(ctx, viewA.IsOk() && viewB.IsOk());
        if (!viewA || !viewB) {
            return;
        }

        MaterialSlotTable2D materials;
        NOVA_CHECK(ctx, materials.Initialize(alloc.Context(), 8u).IsOk());

        const uint8_t params1[16] = {1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16};
        const uint8_t params2[16] = {1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 99};

        CustomMaterialDesc2D desc1{};
        desc1.deviceEpoch = epoch;
        desc1.pipeline = fx.instancedPipeline;
        desc1.fixedTextureCount = 2u;
        desc1.fixedTextures[0] = CustomMaterialTextureBinding2D{maskA, viewA.Value(), fx.sampler, 1u, 0u};
        desc1.fixedTextures[1] = CustomMaterialTextureBinding2D{maskB, viewB.Value(), fx.sampler, 1u, 1u};
        desc1.constantBytes = Span<const uint8_t>(params1, sizeof(params1));

        const uint64_t allocsBefore = alloc.Attempts();
        const auto id1a = materials.RegisterOrFind(desc1);
        const auto id1b = materials.RegisterOrFind(desc1);
        NOVA_CHECK(ctx, id1a.IsOk() && id1b.IsOk() && id1a.Value() == id1b.Value() && id1a.Value() != 0u);

        // Changing constant bytes produces a distinct materialBindingId.
        CustomMaterialDesc2D desc2 = desc1;
        desc2.constantBytes = Span<const uint8_t>(params2, sizeof(params2));
        const auto id2 = materials.RegisterOrFind(desc2);
        NOVA_CHECK(ctx, id2.IsOk() && id2.Value() != id1a.Value());

        // Cross-epoch handle rejected cleanly.
        CustomMaterialDesc2D foreign = desc1;
        foreign.deviceEpoch = epoch + 1u;
        NOVA_CHECK(ctx, materials.RegisterOrFind(foreign).Code() == ErrorCode::CrossContext);
        NOVA_CHECK(ctx, alloc.Attempts() == allocsBefore); // Steady-state zero heap allocations!

        // Wire MaxReservedMaterialTextures (2) into SelectTextureSlotVariantForDevice (device limit 8 - 2 = 6 -> K=4).
        const uint32_t published48[2] = {4u, 8u};
        TextureVariantSelection sel{};
        NOVA_CHECK(ctx, SelectTextureSlotVariantForDevice(device, materials.MaxReservedMaterialTextures(),
                                                          Span<const uint32_t>(published48, 2u), sel)
                            .IsOk());
        NOVA_CHECK(ctx, sel.availableSlots == 6u && sel.selectedK == 4u);

        // Only K=8 published with 6 available -> explicit UnsupportedPlatform failure (never fakes K=6).
        const uint32_t published8Only[1] = {8u};
        TextureVariantSelection selFail{};
        NOVA_CHECK(ctx, SelectTextureSlotVariantForDevice(device, materials.MaxReservedMaterialTextures(),
                                                          Span<const uint32_t>(published8Only, 1u), selFail)
                            .Code() == ErrorCode::UnsupportedPlatform);

        // Batcher2D breaks across custom materialBindingId even when sourceTexture is identical (A/B/A -> 3 batches).
        Graphics2D g;
        Batcher2D batcher;
        NOVA_CHECK(ctx, g.Initialize(alloc.Context(), 16u, 16u, 16u).IsOk());
        NOVA_CHECK(ctx, batcher.Initialize(alloc.Context(), 16u, 16u, 16u).IsOk());
        g.SetDefaultPipelines(fx.instancedPipeline, fx.meshPipeline);
        g.SetDefaultSampler(fx.sampler);

        DrawSubmitOptions opt1{};
        opt1.materialBindingId = id1a.Value();
        DrawSubmitOptions opt2{};
        opt2.materialBindingId = id2.Value();
        const Rect2 rect(Vec2(0.0f, 0.0f), Vec2(16.0f, 16.0f));
        NOVA_CHECK(ctx, g.DrawImage(texA, rect, rect, 0.0f, 0.0f, 0xFFFFFFFFu, opt1).IsOk());
        NOVA_CHECK(ctx, g.DrawImage(texA, rect, rect, 0.0f, 0.0f, 0xFFFFFFFFu, opt2).IsOk());
        NOVA_CHECK(ctx, g.DrawImage(texA, rect, rect, 0.0f, 0.0f, 0xFFFFFFFFu, opt1).IsOk());

        BatcherConfig bcfg{};
        NOVA_CHECK(ctx, ApplyTextureVariantSelection(bcfg, sel).IsOk());
        NOVA_CHECK(ctx, bcfg.maxTextureSlots == 4u);
        NOVA_CHECK(ctx, batcher.Compile(g, bcfg).IsOk());
        NOVA_CHECK(ctx, batcher.Batches().Size() == 3u &&
                            batcher.Stats().BreakCount(BatchBreakReason::Material) == 2u);

        materials.InvalidateEpoch(epoch);
        NOVA_CHECK(ctx, materials.ActiveCount() == 0u);
        NOVA_CHECK(ctx, device.DestroyTextureView(viewA.Value()).IsOk());
        NOVA_CHECK(ctx, device.DestroyTextureView(viewB.Value()).IsOk());
    }
    NOVA_CHECK(ctx, alloc.ActiveBlocks() == 0u);
}

void TestG0905MultiTextureLruViewCache(TestContext& ctx) {
    TestAllocator alloc;
    TestAllocator cacheAlloc;
    {
        NullRendererFixture fx1;
        NullRendererFixture fx2;
        NOVA_CHECK(ctx, fx1.Create(alloc.Context(), 4096u, 4096u, 4096u, true));
        NOVA_CHECK(ctx, fx2.Create(alloc.Context(), 4096u, 4096u, 4096u, true));
        if (!fx1.device || !fx2.device) {
            return;
        }
        auto& dev1 = *fx1.device.Get();
        auto& dev2 = *fx2.device.Get();

        // Create texture with 2 mip levels to verify viewDesc differentiation.
        rhi::TextureDesc mipDesc{};
        mipDesc.label = StringView("G09.MipTex");
        mipDesc.dimension = rhi::TextureDimension::Dim2D;
        mipDesc.format = rhi::Format::RGBA8Unorm;
        mipDesc.extent = rhi::Extent3D{64u, 64u, 1u};
        mipDesc.mipLevels = 2u;
        mipDesc.usage = rhi::TextureUsage::Sampled | rhi::TextureUsage::CopyDst;
        const auto texMip = dev1.CreateTexture(mipDesc);
        const auto texB = fx1.MakeSampledTexture();
        const auto texC = fx1.MakeSampledTexture();
        const auto texForeign = fx2.MakeSampledTexture();
        NOVA_CHECK(ctx, texMip.IsOk());
        if (!texMip) {
            return;
        }

        TextureViewCache2D cache;
        BatchFrames2D frames;
        NOVA_CHECK(ctx, cache.Initialize(cacheAlloc.Context(), dev1, 3u).IsOk());
        NOVA_CHECK(ctx, frames.Initialize(alloc.Context(), dev1, 8u).IsOk());
        const auto layout0 = dev1.GetPipelineLayoutGroup(fx1.pipeLayout, 0u);
        NOVA_CHECK(ctx, layout0.IsOk());
        if (!layout0) {
            return;
        }
        auto resolveBg = [&](rhi::TextureViewHandle first, rhi::TextureViewHandle second) {
            using Resource = rhi::BindGroupResource;
            const rhi::BindGroupEntry entries[] = {
                {0u, Resource::FromTextureView(first)},
                {1u, Resource::FromTextureView(second)},
                {2u, Resource::FromSampler(fx1.sampler)},
            };
            return frames.ResolveGroup({{}, layout0.Value(), {entries, 3u}});
        };

        rhi::TextureViewDesc mip0Desc{};
        mip0Desc.range.baseMipLevel = 0u;
        mip0Desc.range.mipLevelCount = 1u;
        rhi::TextureViewDesc mip1Desc{};
        mip1Desc.range.baseMipLevel = 1u;
        mip1Desc.range.mipLevelCount = 1u;

        // Frame 1: acquire 3 distinct views and resolve cached bind groups in BatchFrames2D.
        cache.BeginFrame();
        NOVA_CHECK(ctx, frames.BeginFrame(2u, 4u).IsOk());
        uint64_t gen0 = 0u;
        uint64_t gen1 = 0u;
        uint64_t genB = 0u;
        const auto vMip0 = cache.AcquireView(texMip.Value(), mip0Desc, 1u, &gen0, &frames);
        const auto vMip1 = cache.AcquireView(texMip.Value(), mip1Desc, 1u, &gen1, &frames);
        const auto vB = cache.AcquireView(texB, {}, 1u, &genB, &frames);
        NOVA_CHECK(ctx, vMip0.IsOk() && vMip1.IsOk() && vB.IsOk());
        NOVA_CHECK(ctx, vMip0.Value() != vMip1.Value() && vMip0.Value() != vB.Value());
        NOVA_CHECK(ctx, frames.RegisterView(texMip.Value(), vMip1.Value(), gen1).IsOk());
        NOVA_CHECK(ctx, frames.RegisterView(texB, vB.Value(), genB).IsOk());
        const auto bgMip1 = resolveBg(vMip1.Value(), vB.Value());
        const auto bgBOnly = resolveBg(vB.Value(), vB.Value());
        NOVA_CHECK(ctx, bgMip1.IsOk() && bgBOnly.IsOk());
        // All 3 are pinned in active frame -> acquiring 4th must fail with OutOfCapacity (zero mid-frame eviction!).
        NOVA_CHECK(ctx, cache.AcquireView(texC, {}, 1u, nullptr, &frames).Code() == ErrorCode::OutOfCapacity);
        // Foreign device epoch handle rejected with CrossContext.
        NOVA_CHECK(ctx, cache.AcquireView(texForeign, {}, 1u, nullptr, &frames).Code() == ErrorCode::CrossContext);
        NOVA_CHECK(ctx, frames.EndFrame({}).IsOk());
        cache.EndFrame();

        // Steady-state zero heap allocations in TextureViewCache2D across hits, mid-frame LRU eviction & invalidation!
        const uint64_t allocsBeforeSteady = cacheAlloc.Attempts();

        // Frame 2 (ACTIVE BatchFrames2D): touch vMip0 so it becomes MRU; vMip1 is unpinned LRU!
        cache.BeginFrame();
        NOVA_CHECK(ctx, frames.BeginFrame(2u, 4u).IsOk());
        uint64_t gen0Again = 0u;
        const auto vMip0Hit = cache.AcquireView(texMip.Value(), mip0Desc, 1u, &gen0Again, &frames);
        NOVA_CHECK(ctx, vMip0Hit.IsOk() && vMip0Hit.Value() == vMip0.Value() && gen0Again == gen0);
        // Mid-frame AcquireView MUST evict unpinned LRU (vMip1) and invalidate bgMip1 in frames WITHOUT deadlocking!
        const auto vC = cache.AcquireView(texC, {}, 1u, nullptr, &frames);
        NOVA_CHECK(ctx, vC.IsOk() && cache.Stats().evictions == 1u);
        NOVA_CHECK(ctx, dev1.GetTextureViewTexture(vMip1.Value()).IsErr()); // vMip1 evicted & destroyed
        NOVA_CHECK(ctx, dev1.GetBindGroupEntries(bgMip1.Value()).IsErr());  // dependent bind group invalidated
        NOVA_CHECK(ctx, dev1.GetBindGroupEntries(bgBOnly.Value()).IsOk());  // unrelated bind group preserved
        NOVA_CHECK(ctx, dev1.GetTextureViewTexture(vMip0.Value()).IsOk());  // vMip0 retained!
        NOVA_CHECK(ctx, dev1.GetTextureViewTexture(vB.Value()).IsOk());     // vB retained!
        // Content generation bump keeps same view handle but increments viewGeneration.
        uint64_t gen0Bumped = 0u;
        const auto vMip0Bumped = cache.AcquireView(texMip.Value(), mip0Desc, 2u, &gen0Bumped, &frames);
        NOVA_CHECK(ctx, vMip0Bumped.IsOk() && vMip0Bumped.Value() == vMip0.Value() && gen0Bumped > gen0);
        NOVA_CHECK(ctx, frames.EndFrame({}).IsOk());
        cache.EndFrame();

        // External view destruction on unreferenced view vC: AcquireView detects dead view and recreates cleanly!
        NOVA_CHECK(ctx, dev1.DestroyTextureView(vC.Value()).IsOk());
        cache.BeginFrame();
        NOVA_CHECK(ctx, frames.BeginFrame(2u, 4u).IsOk());
        const auto vCRecreated = cache.AcquireView(texC, {}, 1u, nullptr, &frames);
        NOVA_CHECK(ctx, vCRecreated.IsOk() && vCRecreated.Value() != vC.Value());
        NOVA_CHECK(ctx, frames.EndFrame({}).IsOk());
        cache.EndFrame();

        // Explicit invalidation (UI close / font swap / locale change) invalidates dependent bind group + destroys view.
        const auto invB = cache.InvalidateView(vB.Value(), &frames);
        NOVA_CHECK(ctx, invB.IsOk() && invB.Value() == true);
        NOVA_CHECK(ctx, dev1.GetBindGroupEntries(bgBOnly.Value()).IsErr());
        NOVA_CHECK(ctx, dev1.GetTextureViewTexture(vB.Value()).IsErr());
        const auto invRes = cache.InvalidateTexture(texMip.Value(), &frames);
        NOVA_CHECK(ctx, invRes.IsOk() && invRes.Value() == 1u);
        NOVA_CHECK(ctx, dev1.GetTextureViewTexture(vMip0.Value()).IsErr());
        NOVA_CHECK(ctx, cacheAlloc.Attempts() == allocsBeforeSteady); // Zero steady-state heap allocations!
        NOVA_CHECK(ctx, frames.Shutdown().IsOk());

        // Rebind to new device epoch: never destroys dev1 views through dev2, rejects dev1 handles.
        NOVA_CHECK(ctx, cache.RebindDevice(dev2).IsOk());
        NOVA_CHECK(ctx, cache.DeviceEpoch() == dev2.GetEpoch());
        NOVA_CHECK(ctx, cache.AcquireView(texB).Code() == ErrorCode::CrossContext);
        const auto vForeignOnDev2 = cache.AcquireView(texForeign);
        NOVA_CHECK(ctx, vForeignOnDev2.IsOk());
        NOVA_CHECK(ctx, cache.Shutdown().IsOk());
        NOVA_CHECK(ctx, dev1.DestroyTexture(texMip.Value()).IsOk());
    }
    NOVA_CHECK(ctx, cacheAlloc.ActiveBlocks() == 0u);
    NOVA_CHECK(ctx, alloc.ActiveBlocks() == 0u);
}

// Keep the draw list fixed while changing only a secondary material binding.
// This distinguishes the pass-wide limit from the number of sprites or slots.
void CheckBoundTextureLimit(TestContext& ctx, AllocatorContext allocator) {
    NullRendererFixture fx;
    const bool ready = fx.Create(allocator, 65536u, 65536u, 65536u, true);
    NOVA_CHECK(ctx, ready);
    if (!ready) return;
    auto& device = *fx.device.Get();
    const auto layout = device.GetPipelineLayoutGroup(fx.pipeLayout, 0u);
    NOVA_CHECK(ctx, layout.IsOk());
    if (!layout) return;

    rhi::TextureHandle textures[65]{};
    rhi::TextureViewHandle views[65]{};
    rhi::BufferDesc staging{};
    staging.usage = rhi::BufferUsage::CopyDst | rhi::BufferUsage::CopySrc;
    staging.size = 4u;
    const auto source = device.CreateBuffer(staging);
    NOVA_CHECK(ctx, source.IsOk());
    if (!source) return;
    const rhi::u8 white[] = {255u, 255u, 255u, 255u};
    NOVA_CHECK(ctx, device.WriteBuffer(source.Value(), 0u, {white, 4u}).IsOk());
    rhi::CommandEncoder init;
    rhi::CommandEncoderDescriptor desc{};
    desc.arenaCapacityBytes = 16384u;
    desc.commandLimit = 128u;
    NOVA_CHECK(ctx, init.Initialize(device, allocator, desc).IsOk());
    for (size_t i = 0u; i < 65u; ++i) {
        textures[i] = fx.MakeSampledTexture(1u, 1u);
        const auto view = device.CreateTextureView(textures[i], {});
        NOVA_CHECK(ctx, view.IsOk());
        if (!view) return;
        views[i] = view.Value();
        rhi::BufferTextureCopy copy{};
        copy.buffer = source.Value();
        copy.bytesPerRow = 4u;
        copy.texture = textures[i];
        copy.extent = {1u, 1u, 1u};
        NOVA_CHECK(ctx, init.CopyBufferToTexture(copy).IsOk());
    }
    const auto copies = init.Finish();
    NOVA_CHECK(ctx, copies && device.Submit(copies.Value()).IsOk());
    device.CompleteAllSubmissions();
    NOVA_CHECK(ctx, device.Stats().copyCalls == 65u);

    Graphics2D graphics;
    Batcher2D batcher;
    NOVA_CHECK(ctx, graphics.Initialize(allocator, 64u, 16u, 16u).IsOk());
    NOVA_CHECK(ctx, batcher.Initialize(allocator, 64u, 64u, 64u).IsOk());
    graphics.SetDefaultPipelines(fx.instancedPipeline, fx.meshPipeline);
    graphics.SetDefaultSampler(fx.sampler);
    auto bind = [&](rhi::TextureViewHandle sprite, rhi::TextureViewHandle material) {
        using Resource = rhi::BindGroupResource;
        const rhi::BindGroupEntry entries[] = {
            {0u, Resource::FromTextureView(sprite)}, {1u, Resource::FromTextureView(material)},
            {2u, Resource::FromSampler(fx.sampler)},
        };
        return device.CreateBindGroup({{}, layout.Value(), {entries, 3u}});
    };
    const Rect2 rect(Vec2(0, 0), Vec2(1, 1));
    rhi::BindGroupHandle groups[63]{};
    BatchBindings2D bindings[63]{};
    for (size_t i = 0u; i < 63u; ++i) {
        NOVA_CHECK(ctx, graphics.DrawImage(textures[i + 1u], rect, rect, 0, 0, 0xFFFFFFFFu).IsOk());
        const auto group = bind(views[i + 1u], views[0]);
        NOVA_CHECK(ctx, group.IsOk());
        if (!group) return;
        groups[i] = group.Value();
        bindings[i].groups = {&groups[i], 1u};
    }
    BatcherConfig config{};
    config.maxTextureSlots = 1u;
    NOVA_CHECK(ctx, batcher.Compile(graphics, config).IsOk() && batcher.Batches().Size() == 63u);
    auto submit = fx.MakeSubmitConfig(65536u);
    submit.bindings = {bindings, 63u};
    submit.reservedWhiteTexture = textures[0];
    NOVA_CHECK(ctx, batcher.Prepare(graphics, submit).IsOk() && batcher.UniqueSampledTextureCount() == 64u);
    const auto extra = bind(views[63], views[64]);
    NOVA_CHECK(ctx, extra.IsOk());
    if (!extra) return;
    const auto original = groups[62];
    groups[62] = extra.Value();
    const auto token = device.LastSubmittedToken();
    const auto used = device.GetUploadRing().UsedBytes();
    const auto rejected = batcher.SubmitToDevice(graphics, submit);
    NOVA_CHECK(ctx, rejected.Code() == ErrorCode::OutOfCapacity && rejected.GetError().position == 65u);
    NOVA_CHECK(ctx, batcher.Uploads().IsEmpty() && device.GetUploadRing().UsedBytes() == used &&
                        device.LastSubmittedToken() == token && device.Stats().drawCalls == 0u);
    groups[62] = original;
    const auto retry = batcher.SubmitToDevice(graphics, submit);
    NOVA_CHECK(ctx, retry && retry.Value().drawCallsEncoded == 63u && device.Stats().drawCalls == 63u);
    device.CompleteAllSubmissions();
}

void TestG0906DrawOnlyRecordingDynamicSizingAnd64TexCap(TestContext& ctx) {
    TestAllocator alloc;
    CheckBoundTextureLimit(ctx, alloc.Context());
    NOVA_CHECK(ctx, alloc.ActiveBlocks() == 0u);
    {
        NullRendererFixture fx;
        NOVA_CHECK(ctx, fx.Create(alloc.Context(), 64u * 1024u, 64u * 1024u, 64u * 1024u, false));
        if (!fx.device) {
            return;
        }
        auto& device = *fx.device.Get();
        const auto texA = fx.MakeSampledTexture();
        const auto texB = fx.MakeSampledTexture();

        Graphics2D gWorld;
        Graphics2D gHud;
        Batcher2D bWorld;
        Batcher2D bHud;
        NOVA_CHECK(ctx, gWorld.Initialize(alloc.Context(), 32u, 32u, 32u).IsOk());
        NOVA_CHECK(ctx, gHud.Initialize(alloc.Context(), 32u, 32u, 32u).IsOk());
        NOVA_CHECK(ctx, bWorld.Initialize(alloc.Context(), 32u, 32u, 32u).IsOk());
        NOVA_CHECK(ctx, bHud.Initialize(alloc.Context(), 32u, 32u, 32u).IsOk());
        gWorld.SetDefaultPipelines(fx.instancedPipeline, fx.meshPipeline);
        gWorld.SetDefaultSampler(fx.sampler);
        gHud.SetDefaultPipelines(fx.instancedPipeline, fx.meshPipeline);
        gHud.SetDefaultSampler(fx.sampler);

        const Rect2 rect(Vec2(0.0f, 0.0f), Vec2(16.0f, 16.0f));
        NOVA_CHECK(ctx, gWorld.DrawImage(texA, rect, rect, 0.0f, 0.0f, 0xFFFFFFFFu).IsOk());
        NOVA_CHECK(ctx, gHud.DrawImage(texB, rect, rect, 0.0f, 0.0f, 0xFFFFFFFFu).IsOk());
        NOVA_CHECK(ctx, bWorld.Compile(gWorld, {}).IsOk());
        NOVA_CHECK(ctx, bHud.Compile(gHud, {}).IsOk());

        auto cfgWorld = fx.MakeSubmitConfig(4096u);
        cfgWorld.instanceOffset = 0u;
        auto cfgHud = fx.MakeSubmitConfig(4096u);
        cfgHud.instanceOffset = 256u;
        NOVA_CHECK(ctx, bWorld.Prepare(gWorld, cfgWorld).IsOk());
        NOVA_CHECK(ctx, bHud.Prepare(gHud, cfgHud).IsOk());

        // Dynamic command region sizing scales with batch count.
        const auto regionSmall = bWorld.ComputeCommandRegionSize(16u, 0u);
        NOVA_CHECK(ctx, bWorld.ComputeCommandRegionSize(SIZE_MAX, 0u).Code() == ErrorCode::OutOfCapacity);
        NOVA_CHECK(ctx, regionSmall.IsOk() && regionSmall.Value().commandLimit > 16u &&
                            regionSmall.Value().arenaCapacityBytes >=
                                regionSmall.Value().commandLimit * rhi::kCommandRecordAlignment);

        // RecordDraws MUST reject when caller has not opened a physical render pass.
        rhi::CommandEncoder encoder;
        NOVA_CHECK(ctx, encoder.Initialize(device, alloc.Context(), regionSmall.Value()).IsOk());
        NOVA_CHECK(ctx, bWorld.RecordDraws(encoder).Code() == ErrorCode::InvalidState);

        // Caller (RenderCore) opens ONE physical render pass and merges World + HUD + empty logical pass inside it!
        rhi::RenderPassColorAttachment colorAtt{};
        colorAtt.view = fx.colorView;
        colorAtt.loadOp = rhi::LoadOp::Clear;
        colorAtt.storeOp = rhi::StoreOp::Store;
        rhi::RenderPassDesc passDesc{};
        passDesc.label = StringView("G08.MergedPhysicalPass");
        passDesc.colorAttachments = Span<const rhi::RenderPassColorAttachment>(&colorAtt, 1u);

        NOVA_CHECK(ctx, encoder.BeginRenderPass(passDesc).IsOk());
        const auto d1 = bWorld.RecordDraws(encoder);
        const auto d2 = bHud.RecordDraws(encoder);
        NOVA_CHECK(ctx, d1.IsOk() && d1.Value().drawCallsEncoded == 1u);
        NOVA_CHECK(ctx, d2.IsOk() && d2.Value().drawCallsEncoded == 1u);
        NOVA_CHECK(ctx, encoder.InRenderPass() && encoder.PassCount() == 1u);

        // Empty batcher inside caller physical pass records 0 draws cleanly without touching pass state.
        Graphics2D gEmpty;
        Batcher2D bEmpty;
        NOVA_CHECK(ctx, gEmpty.Initialize(alloc.Context(), 8u, 8u, 8u).IsOk());
        NOVA_CHECK(ctx, bEmpty.Initialize(alloc.Context(), 8u, 8u, 8u).IsOk());
        NOVA_CHECK(ctx, bEmpty.Compile(gEmpty, {}).IsOk());
        NOVA_CHECK(ctx, bEmpty.Prepare(gEmpty, cfgWorld).IsOk());
        const auto beforeEmpty = encoder.CommandCount();
        const auto dEmpty = bEmpty.RecordDraws(encoder);
        NOVA_CHECK(ctx, encoder.CommandCount() == beforeEmpty);
        NOVA_CHECK(ctx, dEmpty.IsOk() && dEmpty.Value().drawCallsEncoded == 0u && encoder.InRenderPass());

        NOVA_CHECK(ctx, encoder.EndRenderPass().IsOk());
        const auto cmdBuf = encoder.Finish();
        NOVA_CHECK(ctx, cmdBuf.IsOk());
        if (cmdBuf.IsOk()) {
            for (size_t i = 0u; i < bWorld.Uploads().Size(); ++i) {
                const auto& u = bWorld.Uploads()[i];
                NOVA_CHECK(ctx, device.WriteBuffer(u.buffer, u.offset, u.bytes).IsOk());
            }
            for (size_t i = 0u; i < bHud.Uploads().Size(); ++i) {
                const auto& u = bHud.Uploads()[i];
                NOVA_CHECK(ctx, device.WriteBuffer(u.buffer, u.offset, u.bytes).IsOk());
            }
            NOVA_CHECK(ctx, device.Submit(cmdBuf.Value()).IsOk());
            NOVA_CHECK(ctx, device.Stats().renderPasses == 1u && device.Stats().drawCalls == 2u);
            device.CompleteAllSubmissions();
        }

        const auto beforeClear = device.LastSubmittedToken();
        const auto clearOnly = bEmpty.SubmitToDevice(gEmpty, cfgWorld);
        NOVA_CHECK(ctx, clearOnly && clearOnly.Value().chunksSubmitted == 1u &&
                            clearOnly.Value().drawCallsEncoded == 0u && clearOnly.Value().uploadBytes == 0u);
        NOVA_CHECK(ctx, device.LastSubmittedToken() != beforeClear && device.Stats().renderPasses == 2u &&
                            device.Stats().drawCalls == 2u);
        device.CompleteAllSubmissions();

        // ---- Test 21: 64-underlying-texture-per-pass cap (64 passes, 65th rejected with ZERO submit/write) ----
        const auto whiteTex = fx.MakeSampledTexture();
        Array<rhi::TextureHandle> extraTex(alloc.Context());
        NOVA_CHECK(ctx, extraTex.Reserve(64u));
        for (uint32_t i = 0u; i < 64u; ++i) {
            (void)extraTex.TryPushBack(fx.MakeSampledTexture());
        }

        Graphics2D gCap;
        Batcher2D bCap;
        NOVA_CHECK(ctx, gCap.Initialize(alloc.Context(), 128u, 32u, 32u).IsOk());
        NOVA_CHECK(ctx, bCap.Initialize(alloc.Context(), 128u, 32u, 32u).IsOk());
        gCap.SetDefaultPipelines(fx.instancedPipeline, fx.meshPipeline);
        gCap.SetDefaultSampler(fx.sampler);

        // White + 63 distinct textures = 64 unique underlying textures -> MUST PASS!
        for (uint32_t i = 0u; i < 63u; ++i) {
            NOVA_CHECK(ctx, gCap.DrawImage(*extraTex.TryGet(i), rect, rect, 0.0f, 0.0f, 0xFFFFFFFFu).IsOk());
        }
        // Repeated whiteTex does NOT double-count.
        NOVA_CHECK(ctx, gCap.DrawImage(whiteTex, rect, rect, 0.0f, 0.0f, 0xFFFFFFFFu).IsOk());
        BatcherConfig capCfg{};
        capCfg.maxTextureSlots = 4u;
        NOVA_CHECK(ctx, bCap.Compile(gCap, capCfg).IsOk());

        auto capSubmit = fx.MakeSubmitConfig(64u * 1024u);
        capSubmit.reservedWhiteTexture = whiteTex;
        NOVA_CHECK(ctx, bCap.Prepare(gCap, capSubmit).IsOk());
        NOVA_CHECK(ctx, bCap.UniqueSampledTextureCount() == 64u);
        const auto region64 = bCap.ComputeCommandRegionSize(16u, 0u);
        NOVA_CHECK(ctx, region64.IsOk() && region64.Value().commandLimit > regionSmall.Value().commandLimit);

        // Add 64th distinct extra texture (+ whiteTex = 65 unique underlying textures) -> MUST REJECT with ZERO submit!
        NOVA_CHECK(ctx, gCap.DrawImage(*extraTex.TryGet(63u), rect, rect, 0.0f, 0.0f, 0xFFFFFFFFu).IsOk());
        NOVA_CHECK(ctx, bCap.Compile(gCap, capCfg).IsOk());
        const uint64_t drawsBeforeReject = device.Stats().drawCalls;
        const size_t ringBeforeReject = device.GetUploadRing().UsedBytes();
        const auto tokBeforeReject = device.LastSubmittedToken();

        NOVA_CHECK(ctx, bCap.Prepare(gCap, capSubmit).Code() == ErrorCode::OutOfCapacity);
        NOVA_CHECK(ctx, bCap.Uploads().IsEmpty());
        NOVA_CHECK(ctx, bCap.SubmitToDevice(gCap, capSubmit).Code() == ErrorCode::OutOfCapacity);
        NOVA_CHECK(ctx, device.Stats().drawCalls == drawsBeforeReject &&
                            device.GetUploadRing().UsedBytes() == ringBeforeReject &&
                            device.LastSubmittedToken() == tokBeforeReject);
    }
    // ---- UploadRing wrap padding accounting in Batcher2D::Plan ----
    {
        NullRendererFixture fxWrap;
        NOVA_CHECK(ctx, fxWrap.Create(alloc.Context(), 1024u, 4096u, 4096u, false));
        if (fxWrap.device) {
            auto& dev = *fxWrap.device.Get();
            rhi::BufferDesc scratchDesc{};
            scratchDesc.usage = rhi::BufferUsage::CopyDst;
            scratchDesc.size = 1024u;
            const auto scratch = dev.CreateBuffer(scratchDesc);
            NOVA_CHECK(ctx, scratch.IsOk());
            if (scratch.IsOk()) {
                FixedArray<rhi::u8, 932u> pad{};
                FixedArray<rhi::u8, 48u> hold{};
                // Write 932B and submit T1; write 48B at [932..980) BEFORE retiring T1 so ring stays non-empty
                // and cursor remains at 980 (tail=44 < 48, FreeBytes=976) after T1 completes!
                NOVA_CHECK(ctx, dev.WriteBuffer(scratch.Value(), 0u, Span<const rhi::u8>(pad.Data(), pad.Size())).IsOk());
                rhi::SubmissionToken t1{};
                {
                    rhi::CommandEncoder enc;
                    NOVA_CHECK(ctx, enc.Initialize(dev, alloc.Context()).IsOk());
                    const auto cb = enc.Finish();
                    const auto sub1 = cb.IsOk() ? dev.Submit(cb.Value()) : Result<rhi::SubmissionToken>::Failure(cb.GetError());
                    NOVA_CHECK(ctx, sub1.IsOk());
                    if (sub1.IsOk()) {
                        t1 = sub1.Value();
                    }
                }
                NOVA_CHECK(ctx, dev.WriteBuffer(scratch.Value(), 0u, Span<const rhi::u8>(hold.Data(), hold.Size())).IsOk());
                dev.CompleteSubmissionsUpTo(t1.value);
                NOVA_CHECK(ctx, dev.GetUploadRing().Cursor() == 980u && dev.GetUploadRing().FreeBytes() == 976u);

                Graphics2D gWrap;
                Batcher2D bWrap;
                NOVA_CHECK(ctx, gWrap.Initialize(alloc.Context(), 32u, 16u, 16u).IsOk());
                NOVA_CHECK(ctx, bWrap.Initialize(alloc.Context(), 32u, 16u, 16u).IsOk());
                gWrap.SetDefaultPipelines(fxWrap.instancedPipeline, fxWrap.meshPipeline);
                gWrap.SetDefaultSampler(fxWrap.sampler);
                const auto wrapTex = fxWrap.MakeSampledTexture();
                const Rect2 r(Vec2(0.0f, 0.0f), Vec2(8.0f, 8.0f));
                // 20 instances = 960B (<= 976 budget), wraps to 0 with 44B skipped tail -> 960+44=1004 > 976 MUST reject!
                for (uint32_t i = 0u; i < 20u; ++i) {
                    NOVA_CHECK(ctx, gWrap.DrawImage(wrapTex, r, r, 0.0f, 0.0f, 0xFFFFFFFFu).IsOk());
                }
                NOVA_CHECK(ctx, bWrap.Compile(gWrap, {}).IsOk());
                auto wrapCfg = fxWrap.MakeSubmitConfig(1024u);
                wrapCfg.completeFinalSubmission = false;
                NOVA_CHECK(ctx, bWrap.Prepare(gWrap, wrapCfg).Code() == ErrorCode::OutOfCapacity);
                NOVA_CHECK(ctx, bWrap.Uploads().IsEmpty());
                NOVA_CHECK(ctx, dev.DestroyBuffer(scratch.Value()).IsOk());
            }
        }
    }
    NOVA_CHECK(ctx, alloc.ActiveBlocks() == 0u);
}
