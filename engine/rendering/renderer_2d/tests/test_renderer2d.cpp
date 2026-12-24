#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <utility>

#if defined(_WIN32)
extern "C" {
__declspec(dllimport) int __stdcall QueryPerformanceCounter(long long* lpPerformanceCount);
__declspec(dllimport) int __stdcall QueryPerformanceFrequency(long long* lpFrequency);
}
#else
#include <time.h>
#endif

#include "camera2d.hpp"
#include "core/core.hpp"
#include "math/pcg32.hpp"
#include "renderer2d.hpp"
#include "rhi.hpp"
#include "tests/test_harness.hpp"
#include "scene_extract.hpp"

namespace nova::render::test {

namespace {

using nova::test::RunCase;
using nova::test::TestAllocator;
using nova::test::TestContext;

#if defined(_MSC_VER)
#define NOVA_R2D_TEST_NOINLINE __declspec(noinline)
#elif defined(__GNUC__) || defined(__clang__)
#define NOVA_R2D_TEST_NOINLINE __attribute__((noinline))
#else
#define NOVA_R2D_TEST_NOINLINE
#endif

NOVA_R2D_TEST_NOINLINE void RunCaseIsolated(TestContext& ctx, const char* name, void (*fn)(TestContext&)) {
    RunCase(ctx, name, fn);
}

[[nodiscard]] uint64_t HostClockNowNs(void*) noexcept {
#if defined(_WIN32)
    static long long freq = 0;
    if (freq == 0) {
        (void)QueryPerformanceFrequency(&freq);
    }
    long long counter = 0;
    (void)QueryPerformanceCounter(&counter);
    if (freq <= 0) {
        return 0u;
    }
    const long long sec = counter / freq;
    const long long rem = counter % freq;
    return static_cast<uint64_t>(sec) * UINT64_C(1000000000) +
           static_cast<uint64_t>((rem * 1000000000LL) / freq);
#else
    struct timespec ts {};
    (void)clock_gettime(CLOCK_MONOTONIC, &ts);
    return static_cast<uint64_t>(ts.tv_sec) * UINT64_C(1000000000) + static_cast<uint64_t>(ts.tv_nsec);
#endif
}

[[nodiscard]] ClockSource HostClock() noexcept { return ClockSource{&HostClockNowNs, nullptr}; }

struct NullRendererFixture {
    Unique<rhi::NullDevice> device;
    rhi::TextureHandle colorTexture{};
    rhi::TextureViewHandle colorView{};
    rhi::ShaderModuleHandle vs{};
    rhi::ShaderModuleHandle fs{};
    rhi::PipelineLayoutHandle pipeLayout{};
    rhi::RenderPipelineHandle instancedPipeline{};
    rhi::RenderPipelineHandle meshPipeline{};
    rhi::RenderPipelineHandle debugLinePipeline{};
    rhi::SamplerHandle sampler{};
    rhi::BufferHandle instanceBuffer{};
    rhi::BufferHandle meshVertexBuffer{};
    rhi::BufferHandle meshIndex16Buffer{};
    rhi::BufferHandle meshIndex32Buffer{};
    rhi::Extent2D extent{1280u, 720u};

    [[nodiscard]] bool Create(AllocatorContext allocator, size_t uploadRingBytes = 2u * 1024u * 1024u,
                              u64 instanceBufBytes = 2u * 1024u * 1024u, u64 meshBufBytes = 256u * 1024u,
                              bool textured = false) noexcept {
        rhi::DeviceDesc desc;
        desc.uploadRingBytes = uploadRingBytes;
        auto created = rhi::NullDevice::Create(allocator, desc);
        if (created.IsErr()) {
            return false;
        }
        device = std::move(created.Value());

        rhi::TextureDesc td;
        td.label = StringView("MainColor");
        td.dimension = rhi::TextureDimension::Dim2D;
        td.format = rhi::Format::RGBA8Unorm;
        td.extent = rhi::Extent3D{extent.width, extent.height, 1u};
        td.mipLevels = 1u;
        td.usage = rhi::TextureUsage::ColorAttachment | rhi::TextureUsage::Sampled;
        auto texRes = device->CreateTexture(td);
        if (texRes.IsErr()) {
            return false;
        }
        colorTexture = texRes.Value();

        rhi::TextureViewDesc tvd;
        tvd.label = StringView("MainColorView");
        auto viewRes = device->CreateTextureView(colorTexture, tvd);
        if (viewRes.IsErr()) {
            return false;
        }
        colorView = viewRes.Value();

        rhi::ShaderModuleDesc vsDesc;
        vsDesc.label = StringView("VS2D");
        vsDesc.stage = rhi::ShaderStage::Vertex;
        vsDesc.entryPoint = StringView("vs_main");
        vsDesc.source = StringView("void vs_main() {}");
        auto vsRes = device->CreateShaderModule(vsDesc);

        rhi::ShaderModuleDesc fsDesc;
        fsDesc.label = StringView("FS2D");
        fsDesc.stage = rhi::ShaderStage::Fragment;
        fsDesc.entryPoint = StringView("fs_main");
        fsDesc.source = StringView("void fs_main() {}");
        auto fsRes = device->CreateShaderModule(fsDesc);
        if (vsRes.IsErr() || fsRes.IsErr()) {
            return false;
        }
        vs = vsRes.Value();
        fs = fsRes.Value();

        rhi::PipelineLayoutDesc pld;
        pld.label = StringView("Layout2D");
        rhi::BindGroupLayoutHandle layout{};
        if (textured) {
            using enum rhi::BindingType;
            const rhi::BindingLayoutEntry entries[] = {
                {0, SampledTexture, rhi::ShaderStage::Fragment},
                {1, SampledTexture, rhi::ShaderStage::Fragment},
                {2, Sampler, rhi::ShaderStage::Fragment},
            };
            auto result = device->CreateBindGroupLayout({{}, 0, {entries, 3}});
            if (!result) {
                return false;
            }
            layout = result.Value();
            pld.layouts = {&layout, 1};
        }
        auto plRes = device->CreatePipelineLayout(pld);
        if (plRes.IsErr()) {
            return false;
        }
        pipeLayout = plRes.Value();

        rhi::ColorTargetState colorTarget;
        colorTarget.format = rhi::Format::RGBA8Unorm;
        colorTarget.blend.enabled = true;
        colorTarget.blend.color = {rhi::BlendFactor::SrcAlpha, rhi::BlendFactor::OneMinusSrcAlpha, rhi::BlendOp::Add};
        colorTarget.blend.alpha = {rhi::BlendFactor::One, rhi::BlendFactor::OneMinusSrcAlpha, rhi::BlendOp::Add};

        const Instance2DVertexLayoutSpec instLayout = MakeInstance2DVertexLayout(0u);
        rhi::RenderPipelineDesc instPipeDesc;
        instPipeDesc.label = StringView("SpriteInstanced2D");
        instPipeDesc.layout = pipeLayout;
        instPipeDesc.vertexShader = vs;
        instPipeDesc.fragmentShader = fs;
        instPipeDesc.vertexLayout = instLayout.Desc();
        instPipeDesc.colorTargets = Span<const rhi::ColorTargetState>(&colorTarget, 1u);
        auto instPipeRes = device->CreateRenderPipeline(instPipeDesc);
        if (instPipeRes.IsErr()) {
            return false;
        }
        instancedPipeline = instPipeRes.Value();

        const Vertex2DVertexLayoutSpec meshLayout = MakeVertex2DVertexLayout(0u);
        rhi::RenderPipelineDesc meshPipeDesc;
        meshPipeDesc.label = StringView("Mesh2D");
        meshPipeDesc.layout = pipeLayout;
        meshPipeDesc.vertexShader = vs;
        meshPipeDesc.fragmentShader = fs;
        meshPipeDesc.vertexLayout = meshLayout.Desc();
        meshPipeDesc.colorTargets = Span<const rhi::ColorTargetState>(&colorTarget, 1u);
        auto meshPipeRes = device->CreateRenderPipeline(meshPipeDesc);
        if (meshPipeRes.IsErr()) {
            return false;
        }
        meshPipeline = meshPipeRes.Value();

        rhi::RenderPipelineDesc linePipeDesc = meshPipeDesc;
        linePipeDesc.label = StringView("DebugLine2D");
        linePipeDesc.primitive.topology = rhi::PrimitiveTopology::LineList;
        auto linePipeRes = device->CreateRenderPipeline(linePipeDesc);
        if (linePipeRes.IsErr()) {
            return false;
        }
        debugLinePipeline = linePipeRes.Value();

        rhi::SamplerDesc sampDesc;
        sampDesc.label = StringView("LinearClamp");
        sampDesc.minFilter = rhi::FilterMode::Linear;
        sampDesc.magFilter = rhi::FilterMode::Linear;
        auto sampRes = device->CreateSampler(sampDesc);
        if (sampRes.IsErr()) {
            return false;
        }
        sampler = sampRes.Value();

        rhi::BufferDesc ibd;
        ibd.label = StringView("InstGPU");
        ibd.usage = rhi::BufferUsage::Vertex | rhi::BufferUsage::CopyDst;
        ibd.size = instanceBufBytes;
        auto instBufRes = device->CreateBuffer(ibd);

        rhi::BufferDesc mvbd;
        mvbd.label = StringView("MeshVertGPU");
        mvbd.usage = rhi::BufferUsage::Vertex | rhi::BufferUsage::CopyDst;
        mvbd.size = meshBufBytes;
        auto mvBufRes = device->CreateBuffer(mvbd);

        rhi::BufferDesc mi16bd;
        mi16bd.label = StringView("MeshIdx16GPU");
        mi16bd.usage = rhi::BufferUsage::Index | rhi::BufferUsage::CopyDst;
        mi16bd.size = meshBufBytes;
        auto mi16BufRes = device->CreateBuffer(mi16bd);

        rhi::BufferDesc mi32bd;
        mi32bd.label = StringView("MeshIdx32GPU");
        mi32bd.usage = rhi::BufferUsage::Index | rhi::BufferUsage::CopyDst;
        mi32bd.size = meshBufBytes;
        auto mi32BufRes = device->CreateBuffer(mi32bd);

        if (instBufRes.IsErr() || mvBufRes.IsErr() || mi16BufRes.IsErr() || mi32BufRes.IsErr()) {
            return false;
        }
        instanceBuffer = instBufRes.Value();
        meshVertexBuffer = mvBufRes.Value();
        meshIndex16Buffer = mi16BufRes.Value();
        meshIndex32Buffer = mi32BufRes.Value();
        return true;
    }

    [[nodiscard]] rhi::TextureHandle MakeSampledTexture(u32 w = 64u, u32 h = 64u) noexcept {
        rhi::TextureDesc td;
        td.label = StringView("AtlasTex");
        td.dimension = rhi::TextureDimension::Dim2D;
        td.format = rhi::Format::RGBA8Unorm;
        td.extent = rhi::Extent3D{w, h, 1u};
        td.mipLevels = 1u;
        td.usage = rhi::TextureUsage::Sampled | rhi::TextureUsage::CopyDst;
        auto res = device->CreateTexture(td);
        return res.IsOk() ? res.Value() : rhi::TextureHandle{};
    }

    [[nodiscard]] BatchSubmitConfig MakeSubmitConfig(uint32_t chunkBytes = kDefaultUploadChunkBytes) const noexcept {
        BatchSubmitConfig cfg;
        cfg.device = device.Get();
        cfg.colorTarget = colorView;
        cfg.targetExtent = extent;
        cfg.instanceGpuBuffer = instanceBuffer;
        cfg.meshVertexGpuBuffer = meshVertexBuffer;
        cfg.meshIndex16GpuBuffer = meshIndex16Buffer;
        cfg.meshIndex32GpuBuffer = meshIndex32Buffer;
        cfg.uploadChunkBytes = chunkBytes;
        return cfg;
    }
};

[[nodiscard]] bool SetupCameraSystem(camera::Camera2DSystem& sys, uint16_t viewportId, uint32_t width, uint32_t height,
                                     Vec2 camPos = Vec2(0.0f, 0.0f), float zoom = 1.0f, float rot = 0.0f,
                                     float dpr = 1.0f) noexcept {
    camera::ScreenAdapterConfig cfg;
    cfg.designWidth = static_cast<float>(width);
    cfg.designHeight = static_cast<float>(height);
    cfg.scaleMode = camera::ScaleMode::Expand;
    cfg.safePolicy = camera::SafeAreaPolicy::Ignore;
    cfg.maxDpr = 2.0f;
    if (sys.RegisterViewport(viewportId, cfg).IsErr()) {
        return false;
    }
    camera::SurfaceMetrics m;
    m.logicalWidth = width;
    m.logicalHeight = height;
    m.rawDpr = dpr;
    if (sys.CommitSurfaceMetrics(viewportId, m).IsErr()) {
        return false;
    }
    camera::Camera2DState st;
    st.position = camPos;
    st.zoom = zoom;
    st.rotation = rot;
    return sys.SetCameraState(viewportId, st).IsOk();
}

// ---- DRAW-01: Frozen scene extract & post-extract destruction safety -------
void TestDraw01FrozenExtractAndDestroySafety(TestContext& ctx) {
    TestAllocator alloc;
    {
        WorldManager mgr(alloc.Context(), 1u);
        auto wkRes = mgr.Create();
        NOVA_CHECK(ctx, wkRes.IsOk());
        if (wkRes.IsErr()) return;
        const WorldKey wk = wkRes.Value();
        SceneWorld* world = mgr.Find(wk);
        NOVA_CHECK(ctx, world != nullptr);

        auto parentRes = world->Spawn(EntityUUID{1u, 100u}, Attributes{10, {}},
                                      Transform2D::Translation(Vec2(100.0f, 50.0f)));
        auto childRes = world->Spawn(EntityUUID{1u, 200u}, Attributes{20, {}},
                                     Transform2D::Translation(Vec2(25.0f, -10.0f)));
        auto hiddenRes = world->Spawn(EntityUUID{1u, 300u}, Attributes{30, {}},
                                      Transform2D::Translation(Vec2(500.0f, 500.0f)));
        NOVA_CHECK(ctx, parentRes.IsOk() && childRes.IsOk() && hiddenRes.IsOk());
        NOVA_CHECK(ctx, world->SetParent(childRes.Value(), parentRes.Value()).IsOk());
        NOVA_CHECK(ctx, world->Refresh().IsOk());

        const rhi::TextureHandle tex = rhi::MakeHandle<rhi::TextureTag>(1u, 1u, 1u);
        SceneSpriteBinding bindings[3];
        bindings[0].entity = parentRes.Value();
        bindings[0].stableOrder = 10u;
        bindings[0].visual.size = Vec2(32.0f, 32.0f);
        bindings[0].visual.texture = tex;
        bindings[0].visual.visible = true;

        bindings[1].entity = childRes.Value();
        bindings[1].stableOrder = 20u;
        bindings[1].visual.size = Vec2(16.0f, 16.0f);
        bindings[1].visual.texture = tex;
        bindings[1].visual.visible = true;

        bindings[2].entity = hiddenRes.Value();
        bindings[2].stableOrder = 30u;
        bindings[2].visual.size = Vec2(16.0f, 16.0f);
        bindings[2].visual.texture = tex;
        bindings[2].visual.visible = false;

        FrozenScene2DSnapshot snapshot;
        NOVA_CHECK(ctx, SceneExtractor2D::ExtractFromScene(snapshot, *world, {bindings, 3u}, alloc.Context()).IsOk());
        NOVA_CHECK(ctx, snapshot.Count() == 2u);
        NOVA_CHECK(ctx, snapshot.Records()[0].entityId == (SpriteIdentity2D{1u, 100u}));
        NOVA_CHECK(ctx, snapshot.Records()[1].entityId == (SpriteIdentity2D{1u, 200u}));
        NOVA_CHECK(ctx, snapshot.Records()[0].entityStableId != snapshot.Records()[1].entityStableId);
        NOVA_CHECK(ctx, snapshot.Records()[1].worldTransform.Apply(Vec2(0.0f, 0.0f))
                            .ApproxEquals(Vec2(125.0f, 40.0f), 1e-4f));

        // Failed replacement must preserve the committed snapshot. Runtime reads
        // return a value copy that cannot change after a live sprite is edited.
        NOVA_CHECK(ctx, SceneExtractor2D::ExtractFromScene(snapshot, *world, {bindings, 3u}, {}).IsErr());
        NOVA_CHECK(ctx, snapshot.Count() == 2u && snapshot.Records()[0].entityId == (SpriteIdentity2D{1u, 100u}));
        Sprite2DComponent source{};
        source.atlasTileIndex = 2u;
        source.colorRgba = 0x55667788u;
        NOVA_CHECK(ctx, world->SetSprite2D(parentRes.Value(), source).IsOk());
        ExtractedSprite2D extracted{};
        NOVA_CHECK(ctx, SceneExtractor2D::ReadSprite(*world, parentRes.Value(), extracted));
        NOVA_CHECK(ctx, extracted.hasSprite && extracted.sprite.atlasTileIndex == 2u);
        source.visible = false;
        source.colorRgba = 0x11223344u;
        NOVA_CHECK(ctx, world->SetSprite2D(parentRes.Value(), source).IsOk());
        NOVA_CHECK(ctx, !SceneExtractor2D::ReadSprite(*world, parentRes.Value(), extracted));
        NOVA_CHECK(ctx, extracted.sprite.colorRgba == 0x55667788u);
        source.visible = true;
        NOVA_CHECK(ctx, world->SetSprite2D(parentRes.Value(), source).IsOk());
        NOVA_CHECK(ctx, SceneExtractor2D::ReadSprite(*world, parentRes.Value(), extracted));
        NOVA_CHECK(ctx, extracted.sprite.colorRgba == source.colorRgba);

        // Repeat extraction produces identical stable IDs.
        FrozenScene2DSnapshot snapshot2;
        NOVA_CHECK(ctx, SceneExtractor2D::ExtractFromScene(snapshot2, *world, {bindings, 3u}, alloc.Context()).IsOk());
        NOVA_CHECK(ctx, snapshot.Records()[0].entityStableId == snapshot2.Records()[0].entityStableId);
        NOVA_CHECK(ctx, snapshot.Records()[1].entityStableId == snapshot2.Records()[1].entityStableId);

        // No caller order: swap-removing the first sprite moves the last to the
        // front. Neither survivor's sequence may depend on its dense position.
        bindings[2].visual.visible = true;
        for (SceneSpriteBinding& binding : bindings) {
            binding.stableOrder = 0u;
        }
        NOVA_CHECK(ctx, SceneExtractor2D::ExtractFromScene(snapshot2, *world, {bindings, 3u}, alloc.Context()).IsOk());
        NOVA_CHECK(ctx, snapshot2.Count() == 3u);
        const uint64_t movedOrder = snapshot2.Records()[2].stableOrder;
        const uint64_t keptOrder = snapshot2.Records()[1].stableOrder;
        bindings[0] = bindings[2];
        NOVA_CHECK(ctx, SceneExtractor2D::ExtractFromScene(snapshot2, *world, {bindings, 2u}, alloc.Context()).IsOk());
        NOVA_CHECK(ctx, snapshot2.Count() == 2u && snapshot2.Records()[0].stableOrder == movedOrder &&
                            snapshot2.Records()[1].stableOrder == keptOrder && movedOrder != keptOrder);

        // Destroy ALL source entities AND destroy the entire SceneWorld AFTER extract!
        NOVA_CHECK(ctx, world->Destroy(EntityRef{wk, parentRes.Value()}).IsOk());
        NOVA_CHECK(ctx, world->Commit().IsOk());
        NOVA_CHECK(ctx, mgr.Stop(wk).IsOk());
        NOVA_CHECK(ctx, mgr.Find(wk) == nullptr);

        // Emitting frozen snapshot after world destruction MUST succeed without dereferencing stale objects.
        Graphics2D g;
        NOVA_CHECK(ctx, g.Initialize(alloc.Context(), 16u, 32u, 48u).IsOk());
        auto emitted = g.EmitFrozenSnapshot(snapshot, nullptr);
        NOVA_CHECK(ctx, emitted.IsOk() && emitted.Value() == 2u);
        NOVA_CHECK(ctx, g.Instances().Size() == 2u);
        NOVA_CHECK(ctx, Vec2(g.Instances()[0].x, g.Instances()[0].y).ApproxEquals(Vec2(100.0f, 50.0f), 1e-4f));
        NOVA_CHECK(ctx, Vec2(g.Instances()[1].x, g.Instances()[1].y).ApproxEquals(Vec2(125.0f, 40.0f), 1e-4f));
    }
    NOVA_CHECK(ctx, alloc.ActiveBlocks() == 0u);
}

// ---- DRAW-02: 48B Instance2D layout, validation, & sheared quad fallback ---
void TestDraw02InstanceLayoutAndShearFallback(TestContext& ctx) {
    TestAllocator alloc;
    {
        NOVA_CHECK(ctx, sizeof(Instance2D) == 48u && alignof(Instance2D) == 16u);
        const Instance2DVertexLayoutSpec validSpec = MakeInstance2DVertexLayout(0u);
        NOVA_CHECK(ctx, ValidateInstance2DLayout(validSpec.Desc()).IsOk());

        // Mismatched stride MUST fail explicitly.
        Instance2DVertexLayoutSpec badStride = validSpec;
        badStride.buffers[0].stride = 44u;
        NOVA_CHECK(ctx, ValidateInstance2DLayout(badStride.Desc()).Code() == ErrorCode::InvalidArgument);

        // Mismatched perInstance step mode MUST fail explicitly.
        Instance2DVertexLayoutSpec badStep = validSpec;
        badStep.buffers[0].perInstance = false;
        NOVA_CHECK(ctx, ValidateInstance2DLayout(badStep.Desc()).Code() == ErrorCode::InvalidArgument);

        // Mismatched packedFlags format (Float32 instead of strict integer Uint32) MUST fail explicitly.
        Instance2DVertexLayoutSpec badFormat = validSpec;
        badFormat.attributes[3].format = rhi::VertexFormat::Float32;
        NOVA_CHECK(ctx, ValidateInstance2DLayout(badFormat.Desc()).Code() == ErrorCode::InvalidArgument);

        // Mismatched offset MUST fail explicitly.
        Instance2DVertexLayoutSpec badOffset = validSpec;
        badOffset.attributes[4].offset = 36u;
        NOVA_CHECK(ctx, ValidateInstance2DLayout(badOffset.Desc()).Code() == ErrorCode::InvalidArgument);

        // Bit-packing roundtrip and texSlot overwrite preserving high 28 bits.
        const uint32_t flags = PackInstanceFlags(3u, ShapeType2D::SDFRect, 5u, EncodeCornerRadius8_8(4.5f));
        NOVA_CHECK(ctx, UnpackInstanceTexSlot(flags) == 3u);
        NOVA_CHECK(ctx, UnpackInstanceShapeType(flags) == ShapeType2D::SDFRect);
        NOVA_CHECK(ctx, UnpackInstanceBlendFlags(flags) == 5u);
        NOVA_CHECK(ctx, UnpackInstanceCornerRadius8_8(flags) == EncodeCornerRadius8_8(4.5f));
        const uint32_t patched = WithInstanceTexSlot(flags, 7u);
        NOVA_CHECK(ctx, UnpackInstanceTexSlot(patched) == 7u);
        NOVA_CHECK(ctx, (patched & 0xFFFFFFF0u) == (flags & 0xFFFFFFF0u));

        // Sheared world transform: non-uniform parent scale (2.0, 0.5) + child rotation (pi/4).
        Graphics2D g;
        NOVA_CHECK(ctx, g.Initialize(alloc.Context(), 16u, 32u, 48u).IsOk());
        const rhi::TextureHandle tex = rhi::MakeHandle<rhi::TextureTag>(1u, 2u, 1u);
        const float angle = 0.78539816339f; // pi/4
        const Mat3 parentScale = Mat3::FromTransform2D(Transform2D::Scaling(Vec2(2.0f, 0.5f)));
        const Mat3 childRot = Mat3::FromTransform2D(Transform2D::Rotation(angle));
        const Mat3 sheared = parentScale.Multiply(childRot);
        NOVA_CHECK(ctx, DecomposeAffine2D(sheared).sheared == true);

        NOVA_CHECK(ctx, g.PushTransform(sheared).IsOk());
        const Rect2 dst(Vec2(-10.0f, -20.0f), Vec2(20.0f, 40.0f));
        NOVA_CHECK(ctx, g.DrawImage(tex, Rect2(Vec2(0.0f, 0.0f), Vec2(1.0f, 1.0f)), dst, 0.0f, 0.25f,
                                    PackRGBA8(255u, 128u, 64u, 255u))
                            .IsOk());
        NOVA_CHECK(ctx, g.PopTransform().IsOk());

        // Must have fallen back to 4 transformed Vertex2D corners (IndexedMesh20B), NOT Instance2D.
        NOVA_CHECK(ctx, g.ShearFallbackCount() == 1u);
        NOVA_CHECK(ctx, g.Instances().Size() == 0u);
        NOVA_CHECK(ctx, g.Items().Size() == 1u);
        NOVA_CHECK(ctx, g.Items()[0].batchKey.vertexLayout == Draw2DKind::IndexedMesh20B);
        NOVA_CHECK(ctx, g.MeshVertices().Size() == 4u && g.MeshIndices16().Size() == 6u);

        const Vec2 expectedCorners[4] = {
            sheared.ApplyPoint(Vec2(-10.0f, -20.0f)),
            sheared.ApplyPoint(Vec2(10.0f, -20.0f)),
            sheared.ApplyPoint(Vec2(10.0f, 20.0f)),
            sheared.ApplyPoint(Vec2(-10.0f, 20.0f)),
        };
        for (int i = 0; i < 4; ++i) {
            const Vertex2D& v = g.MeshVertices()[i];
            NOVA_CHECK(ctx, Vec2(v.x, v.y).ApproxEquals(expectedCorners[i], 1e-4f));
        }
    }
    NOVA_CHECK(ctx, alloc.ActiveBlocks() == 0u);
}

// ---- DRAW-03: 20B Vertex2D indexed mesh & out-of-range index rejection -----
void TestDraw03IndexedMeshAndBoundsRejection(TestContext& ctx) {
    TestAllocator alloc;
    {
        NOVA_CHECK(ctx, sizeof(Vertex2D) == 20u);
        const Vertex2DVertexLayoutSpec validVert = MakeVertex2DVertexLayout(0u);
        NOVA_CHECK(ctx, ValidateVertex2DLayout(validVert.Desc()).IsOk());

        Vertex2DVertexLayoutSpec badVert = validVert;
        badVert.buffers[0].stride = 24u;
        NOVA_CHECK(ctx, ValidateVertex2DLayout(badVert.Desc()).Code() == ErrorCode::InvalidArgument);

        Graphics2D g;
        NOVA_CHECK(ctx, g.Initialize(alloc.Context(), 16u, 64u, 96u).IsOk());
        const rhi::TextureHandle tex = rhi::MakeHandle<rhi::TextureTag>(1u, 3u, 1u);

        const Vertex2D verts[4] = {
            {0.0f, 0.0f, 0xFFFFFFFFu, 0.0f, 0.0f},
            {10.0f, 0.0f, 0xFFFFFFFFu, 1.0f, 0.0f},
            {10.0f, 10.0f, 0xFFFFFFFFu, 1.0f, 1.0f},
            {0.0f, 10.0f, 0xFFFFFFFFu, 0.0f, 1.0f},
        };
        const uint16_t goodIdx16[6] = {0u, 1u, 2u, 0u, 2u, 3u};
        const uint16_t badIdx16[6] = {0u, 1u, 2u, 0u, 2u, 4u}; // 4 >= vertexCount (4)!
        const uint32_t badIdx32[3] = {0u, 1u, 99u};

        Mesh2DData goodMesh;
        goodMesh.vertices = Span<const Vertex2D>(verts, 4u);
        goodMesh.indices16 = Span<const uint16_t>(goodIdx16, 6u);
        goodMesh.indexFormat = rhi::IndexFormat::Uint16;
        goodMesh.texture = tex;
        NOVA_CHECK(ctx, g.DrawMesh(goodMesh).IsOk());
        NOVA_CHECK(ctx, g.Items().Size() == 1u && g.MeshVertices().Size() == 4u && g.MeshIndices16().Size() == 6u);

        Mesh2DData oob16 = goodMesh;
        oob16.indices16 = Span<const uint16_t>(badIdx16, 6u);
        NOVA_CHECK(ctx, g.DrawMesh(oob16).Code() == ErrorCode::InvalidArgument);
        NOVA_CHECK(ctx, g.Items().Size() == 1u); // Failed draw must not pollute state.

        Mesh2DData oob32;
        oob32.vertices = Span<const Vertex2D>(verts, 4u);
        oob32.indices32 = Span<const uint32_t>(badIdx32, 3u);
        oob32.indexFormat = rhi::IndexFormat::Uint32;
        oob32.texture = tex;
        NOVA_CHECK(ctx, g.DrawMesh(oob32).Code() == ErrorCode::InvalidArgument);
        NOVA_CHECK(ctx, g.Items().Size() == 1u);

        // Nine-patch produces 16 vertices + 54 indices.
        NinePatchData np;
        np.texture = tex;
        np.dstRect = Rect2(Vec2(0.0f, 0.0f), Vec2(100.0f, 80.0f));
        np.borderLeft = 10.0f;
        np.borderRight = 10.0f;
        np.borderTop = 10.0f;
        np.borderBottom = 10.0f;
        np.uvBorderLeft = 0.2f;
        np.uvBorderRight = 0.2f;
        np.uvBorderTop = 0.2f;
        np.uvBorderBottom = 0.2f;
        NOVA_CHECK(ctx, g.DrawNinePatch(np).IsOk());
        NOVA_CHECK(ctx, g.Items().Size() == 2u && g.MeshVertices().Size() == 20u && g.MeshIndices16().Size() == 60u);
    }
    NOVA_CHECK(ctx, alloc.ActiveBlocks() == 0u);
}

// ---- DRAW-04: Atlas UV trim/offset, 90-deg rotation, & empty tile skip -----
void TestDraw04AtlasUvRotationAndEmptySkip(TestContext& ctx) {
    TestAllocator alloc;
    {
        // Standard trimmed tile (no rotation): 256x256 atlas, packed rect (64, 32, 32, 48), original 64x64, trim (16, 8).
        AtlasRegion trimmed;
        trimmed.atlasWidth = 256u;
        trimmed.atlasHeight = 256u;
        trimmed.pixelX = 64u;
        trimmed.pixelY = 32u;
        trimmed.pixelW = 32u;
        trimmed.pixelH = 48u;
        trimmed.originalW = 64u;
        trimmed.originalH = 64u;
        trimmed.trimOffsetX = 16.0f;
        trimmed.trimOffsetY = 8.0f;
        trimmed.rotated90 = false;

        AtlasUVQuad qTrim;
        NOVA_CHECK(ctx, ComputeAtlasUV(trimmed, qTrim).IsOk());
        NOVA_CHECK(ctx, !qTrim.empty && !qTrim.rotated90);
        NOVA_CHECK(ctx, qTrim.uvTL.ApproxEquals(Vec2(0.25f, 0.125f), 1e-5f));
        NOVA_CHECK(ctx, qTrim.uvTR.ApproxEquals(Vec2(0.375f, 0.125f), 1e-5f));
        NOVA_CHECK(ctx, qTrim.uvBR.ApproxEquals(Vec2(0.375f, 0.3125f), 1e-5f));
        NOVA_CHECK(ctx, qTrim.uvBL.ApproxEquals(Vec2(0.25f, 0.3125f), 1e-5f));
        NOVA_CHECK(ctx, qTrim.normalizedTrimRect.position.ApproxEquals(Vec2(0.25f, 0.125f), 1e-5f));
        NOVA_CHECK(ctx, qTrim.normalizedTrimRect.size.ApproxEquals(Vec2(0.5f, 0.75f), 1e-5f));

        // 90-degree rotated tile: 256x256 atlas, packed rect (128, 64, 64, 32) representing logical 32x64 sprite.
        AtlasRegion rot90;
        rot90.atlasWidth = 256u;
        rot90.atlasHeight = 256u;
        rot90.pixelX = 128u;
        rot90.pixelY = 64u;
        rot90.pixelW = 64u;
        rot90.pixelH = 32u;
        rot90.originalW = 32u;
        rot90.originalH = 64u;
        rot90.rotated90 = true;

        AtlasUVQuad qRot;
        NOVA_CHECK(ctx, ComputeAtlasUV(rot90, qRot).IsOk());
        NOVA_CHECK(ctx, !qRot.empty && qRot.rotated90);
        // uMin=0.5, uMax=0.75, vMin=0.25, vMax=0.375
        NOVA_CHECK(ctx, qRot.uvTL.ApproxEquals(Vec2(0.75f, 0.25f), 1e-5f));
        NOVA_CHECK(ctx, qRot.uvTR.ApproxEquals(Vec2(0.75f, 0.375f), 1e-5f));
        NOVA_CHECK(ctx, qRot.uvBR.ApproxEquals(Vec2(0.5f, 0.375f), 1e-5f));
        NOVA_CHECK(ctx, qRot.uvBL.ApproxEquals(Vec2(0.5f, 0.25f), 1e-5f));

        // Empty / zero-size tile is safely skipped without polluting subsequent draws.
        AtlasRegion emptyTile;
        emptyTile.atlasWidth = 256u;
        emptyTile.atlasHeight = 256u;
        emptyTile.pixelW = 0u;
        emptyTile.pixelH = 0u;

        Graphics2D g;
        NOVA_CHECK(ctx, g.Initialize(alloc.Context(), 16u, 32u, 48u).IsOk());
        const rhi::TextureHandle tex = rhi::MakeHandle<rhi::TextureTag>(1u, 4u, 1u);

        NOVA_CHECK(ctx, g.DrawAtlasSprite(tex, emptyTile, Rect2(Vec2(0.0f, 0.0f), Vec2(64.0f, 64.0f)), 0.0f, 0.0f,
                                          0xFFFFFFFFu)
                            .IsOk());
        NOVA_CHECK(ctx, g.SkippedEmptyAtlasCount() == 1u && g.Items().Size() == 0u);

        NOVA_CHECK(ctx, g.DrawAtlasSprite(tex, rot90, Rect2(Vec2(10.0f, 20.0f), Vec2(32.0f, 64.0f)), 0.0f, 0.0f,
                                          0xFFFFFFFFu)
                            .IsOk());
        NOVA_CHECK(ctx, g.Items().Size() == 1u && g.MeshVertices().Size() == 4u);
        NOVA_CHECK(ctx, Vec2(g.MeshVertices()[0].u, g.MeshVertices()[0].v).ApproxEquals(qRot.uvTL, 1e-5f));
        NOVA_CHECK(ctx, Vec2(g.MeshVertices()[1].u, g.MeshVertices()[1].v).ApproxEquals(qRot.uvTR, 1e-5f));
        NOVA_CHECK(ctx, Vec2(g.MeshVertices()[2].u, g.MeshVertices()[2].v).ApproxEquals(qRot.uvBR, 1e-5f));
        NOVA_CHECK(ctx, Vec2(g.MeshVertices()[3].u, g.MeshVertices()[3].v).ApproxEquals(qRot.uvBL, 1e-5f));

        // Subsequent normal trimmed draw is completely unpolluted.
        NOVA_CHECK(ctx, g.DrawAtlasSprite(tex, trimmed, Rect2(Vec2(100.0f, 100.0f), Vec2(64.0f, 64.0f)), 0.0f, 0.0f,
                                          0xFFFFFFFFu)
                            .IsOk());
        NOVA_CHECK(ctx, g.Instances().Size() == 1u);
        NOVA_CHECK(ctx, Vec2(g.Instances()[0].u0, g.Instances()[0].v0).ApproxEquals(qTrim.uvTL, 1e-5f));
        NOVA_CHECK(ctx, Vec2(g.Instances()[0].u1, g.Instances()[0].v1).ApproxEquals(qTrim.uvBR, 1e-5f));
        // Trimmed dst center: x = 100 + 16 + 16 = 132, y = 100 + 8 + 24 = 132; size = (32, 48).
        NOVA_CHECK(ctx, Vec2(g.Instances()[0].x, g.Instances()[0].y).ApproxEquals(Vec2(132.0f, 132.0f), 1e-4f));
        NOVA_CHECK(ctx, Vec2(g.Instances()[0].sx, g.Instances()[0].sy).ApproxEquals(Vec2(32.0f, 48.0f), 1e-4f));
    }
    NOVA_CHECK(ctx, alloc.ActiveBlocks() == 0u);
}

// ---- DRAW-05: Unified state stack & underflow preservation -----------------
void TestDraw05StateStackAndUnderflow(TestContext& ctx) {
    TestAllocator alloc;
    {
        Graphics2D g;
        NOVA_CHECK(ctx, g.Initialize(alloc.Context(), 16u, 32u, 48u).IsOk());
        const rhi::TextureHandle tex = rhi::MakeHandle<rhi::TextureTag>(1u, 5u, 1u);

        // Underflow on initial stacks returns InvalidState and preserves valid state.
        NOVA_CHECK(ctx, g.PopTransform().Code() == ErrorCode::InvalidState);
        NOVA_CHECK(ctx, g.PopOpacity().Code() == ErrorCode::InvalidState);
        NOVA_CHECK(ctx, g.PopClipRect().Code() == ErrorCode::InvalidState);
        NOVA_CHECK(ctx, g.CurrentTransform().ApproxEquals(Mat3::Identity(), 1e-6f));
        NOVA_CHECK(ctx, AbsFloat(g.CurrentOpacity() - 1.0f) <= 1e-6f);
        NOVA_CHECK(ctx, !g.HasActiveClip());

        // Compose transforms and opacities.
        NOVA_CHECK(ctx, g.PushTransform(Mat3::FromTransform2D(Transform2D::Translation(Vec2(10.0f, 20.0f)))).IsOk());
        NOVA_CHECK(ctx, g.PushTransform(Mat3::FromTransform2D(Transform2D::Translation(Vec2(5.0f, -4.0f)))).IsOk());
        NOVA_CHECK(ctx, g.PushOpacity(0.5f).IsOk());
        NOVA_CHECK(ctx, g.PushOpacity(0.5f).IsOk());
        NOVA_CHECK(ctx, AbsFloat(g.CurrentOpacity() - 0.25f) <= 1e-5f);

        // Invalid opacity rejected without mutating stack.
        NOVA_CHECK(ctx, g.PushOpacity(1.5f).Code() == ErrorCode::InvalidArgument);
        NOVA_CHECK(ctx, g.PushOpacity(-0.1f).Code() == ErrorCode::InvalidArgument);
        NOVA_CHECK(ctx, AbsFloat(g.CurrentOpacity() - 0.25f) <= 1e-5f);

        NOVA_CHECK(ctx, g.DrawImage(tex, Rect2(Vec2(0.0f, 0.0f), Vec2(1.0f, 1.0f)),
                                    Rect2(Vec2(0.0f, 0.0f), Vec2(20.0f, 20.0f)), 0.0f, 0.0f,
                                    PackRGBA8(200u, 100u, 50u, 200u))
                            .IsOk());
        NOVA_CHECK(ctx, g.Instances().Size() == 1u);
        // Center (10,10) + (10,20) + (5,-4) = (25, 26); alpha 200 * 0.25 = 50.
        NOVA_CHECK(ctx, Vec2(g.Instances()[0].x, g.Instances()[0].y).ApproxEquals(Vec2(25.0f, 26.0f), 1e-4f));
        NOVA_CHECK(ctx, UnpackColorA(g.Instances()[0].colorRGBA) == 50u);

        NOVA_CHECK(ctx, g.PopOpacity().IsOk());
        NOVA_CHECK(ctx, AbsFloat(g.CurrentOpacity() - 0.5f) <= 1e-5f);
        NOVA_CHECK(ctx, g.PopOpacity().IsOk());
        NOVA_CHECK(ctx, AbsFloat(g.CurrentOpacity() - 1.0f) <= 1e-5f);
        NOVA_CHECK(ctx, g.PopOpacity().Code() == ErrorCode::InvalidState);
        NOVA_CHECK(ctx, AbsFloat(g.CurrentOpacity() - 1.0f) <= 1e-5f);

        NOVA_CHECK(ctx, g.PopTransform().IsOk());
        NOVA_CHECK(ctx, g.PopTransform().IsOk());
        NOVA_CHECK(ctx, g.PopTransform().Code() == ErrorCode::InvalidState);
        NOVA_CHECK(ctx, g.CurrentTransform().ApproxEquals(Mat3::Identity(), 1e-6f));
    }
    NOVA_CHECK(ctx, alloc.ActiveBlocks() == 0u);
}

// ---- DRAW-06: Camera2D visibility culling (edge retained, outside zero) ----
void TestDraw06VisibilityCulling(TestContext& ctx) {
    TestAllocator alloc;
    {
        camera::Camera2DSystem camSys;
        // 800x600 viewport centered at world (0,0), zoom 1 -> visible world rect [-400, 400] x [-300, 300].
        NOVA_CHECK(ctx, SetupCameraSystem(camSys, 1u, 800u, 600u, Vec2(0.0f, 0.0f), 1.0f, 0.0f));
        auto snapRes = camSys.GetSnapshot(1u);
        NOVA_CHECK(ctx, snapRes.IsOk());
        auto boundsRes = ComputeCameraViewBounds2D(snapRes.Value(), camera::CameraSample::FixedTick);
        NOVA_CHECK(ctx, boundsRes.IsOk());
        const ViewBounds2D& view = boundsRes.Value();

        WorldManager mgr(alloc.Context(), 1u);
        auto wk = mgr.Create().Value();
        SceneWorld* world = mgr.Find(wk);

        // 1) Inside center (0, 0)
        auto eInside = world->Spawn(EntityUUID{2u, 1u}, {}, Transform2D::Translation(Vec2(0.0f, 0.0f))).Value();
        // 2) Edge-intersecting: center at (410, 0), size 40x40 -> spans [390, 430], overlaps right edge 400!
        auto eEdge = world->Spawn(EntityUUID{2u, 2u}, {}, Transform2D::Translation(Vec2(410.0f, 0.0f))).Value();
        // 3) Touching exact edge: center at (-420, 0), size 40x40 -> spans [-440, -400], touches left edge -400!
        auto eTouch = world->Spawn(EntityUUID{2u, 3u}, {}, Transform2D::Translation(Vec2(-420.0f, 0.0f))).Value();
        // 4) Fully outside: center at (1000, 0), size 40x40
        auto eOut1 = world->Spawn(EntityUUID{2u, 4u}, {}, Transform2D::Translation(Vec2(1000.0f, 0.0f))).Value();
        // 5) Fully outside: center at (0, -900), size 40x40
        auto eOut2 = world->Spawn(EntityUUID{2u, 5u}, {}, Transform2D::Translation(Vec2(0.0f, -900.0f))).Value();
        NOVA_CHECK(ctx, world->Refresh().IsOk());

        const rhi::TextureHandle tex = rhi::MakeHandle<rhi::TextureTag>(1u, 6u, 1u);
        SceneSpriteBinding bindings[5];
        const EntityHandle handles[5] = {eInside, eEdge, eTouch, eOut1, eOut2};
        for (int i = 0; i < 5; ++i) {
            bindings[i].entity = handles[i];
            bindings[i].stableOrder = static_cast<uint64_t>(i + 1);
            bindings[i].visual.size = Vec2(40.0f, 40.0f);
            bindings[i].visual.texture = tex;
        }

        FrozenScene2DSnapshot frozen;
        NOVA_CHECK(ctx, SceneExtractor2D::ExtractFromScene(frozen, *world, {bindings, 5u}, alloc.Context())
                            .IsOk());

        Graphics2D g;
        NOVA_CHECK(ctx, g.Initialize(alloc.Context(), 16u, 32u, 48u).IsOk());
        auto emitted = g.EmitFrozenSnapshot(frozen, &view);
        NOVA_CHECK(ctx, emitted.IsOk() && emitted.Value() == 3u); // inside + edge + touch retained!
        NOVA_CHECK(ctx, g.CulledCount() == 2u);

        // Fully outside scene emits ZERO draw items and ZERO batches!
        SceneSpriteBinding outsideOnly[2] = {bindings[3], bindings[4]};
        FrozenScene2DSnapshot frozenOut;
        NOVA_CHECK(ctx, SceneExtractor2D::ExtractFromScene(frozenOut, *world, {outsideOnly, 2u}, alloc.Context())
                            .IsOk());
        g.BeginFrame();
        auto emittedOut = g.EmitFrozenSnapshot(frozenOut, &view);
        NOVA_CHECK(ctx, emittedOut.IsOk() && emittedOut.Value() == 0u && g.Items().Size() == 0u);
        Batcher2D batcher;
        NOVA_CHECK(ctx, batcher.Initialize(alloc.Context(), 16u, 32u, 48u).IsOk());
        NOVA_CHECK(ctx, batcher.Compile(g, BatcherConfig{}).IsOk());
        NOVA_CHECK(ctx, batcher.Batches().Size() == 0u && batcher.Stats().drawCalls == 0u);

        NOVA_CHECK(ctx, mgr.Stop(wk).IsOk());
    }
    NOVA_CHECK(ctx, alloc.ActiveBlocks() == 0u);
}

// ---- CAN-01: Dual Canvas (WorldCanvas + ScreenCanvas) & duplicate reject ---
void TestCan01DualCanvasAndDuplicateRejection(TestContext& ctx) {
    TestAllocator alloc;
    {
        camera::Camera2DSystem camSys;
        NOVA_CHECK(ctx, SetupCameraSystem(camSys, 1u, 1280u, 720u, Vec2(0.0f, 0.0f), 1.0f, 0.0f));

        CanvasComposer composer;
        NOVA_CHECK(ctx, composer.RegisterWorldCanvas(10u, 1u, 0).IsOk());
        NOVA_CHECK(ctx, composer.RegisterScreenCanvas(20u, 1u, 100).IsOk());
        // Duplicate canvas ID MUST be rejected (no double draw).
        NOVA_CHECK(ctx, composer.RegisterWorldCanvas(10u, 1u, 0).Code() == ErrorCode::AlreadyExists);
        NOVA_CHECK(ctx, composer.RegisterScreenCanvas(20u, 1u, 100).Code() == ErrorCode::AlreadyExists);
        NOVA_CHECK(ctx, composer.CanvasCount() == 2u);

        uint16_t ordered[4] = {};
        auto cnt = composer.CollectOrderedCanvasIds(Span<uint16_t>(ordered, 4u));
        NOVA_CHECK(ctx, cnt.IsOk() && cnt.Value() == 2u && ordered[0] == 10u && ordered[1] == 20u);

        auto snapA = camSys.GetSnapshot(1u).Value();
        NOVA_CHECK(ctx, composer.BindCameraSnapshot(10u, snapA, camera::CameraSample::FixedTick).IsOk());
        NOVA_CHECK(ctx, composer.BindCameraSnapshot(20u, snapA, camera::CameraSample::FixedTick).IsOk());

        const Vec2 worldPtBefore = composer.ProjectPoint(10u, Vec2(50.0f, 30.0f)).Value();
        const Vec2 screenPtBefore = composer.ProjectPoint(20u, Vec2(100.0f, 40.0f)).Value();

        // Move Camera2D by (+200, -100) and zoom 2.0x.
        camera::Camera2DState moved;
        moved.position = Vec2(200.0f, -100.0f);
        moved.zoom = 2.0f;
        NOVA_CHECK(ctx, camSys.SetCameraState(1u, moved).IsOk());
        auto snapB = camSys.GetSnapshot(1u).Value();
        NOVA_CHECK(ctx, composer.BindCameraSnapshot(10u, snapB, camera::CameraSample::FixedTick).IsOk());
        NOVA_CHECK(ctx, composer.BindCameraSnapshot(20u, snapB, camera::CameraSample::FixedTick).IsOk());

        const Vec2 worldPtAfter = composer.ProjectPoint(10u, Vec2(50.0f, 30.0f)).Value();
        const Vec2 screenPtAfter = composer.ProjectPoint(20u, Vec2(100.0f, 40.0f)).Value();

        NOVA_CHECK(ctx, !worldPtBefore.ApproxEquals(worldPtAfter, 1e-2f));
        NOVA_CHECK(ctx, screenPtBefore.ApproxEquals(screenPtAfter, 1e-6f));
    }
    NOVA_CHECK(ctx, alloc.ActiveBlocks() == 0u);
}

// ---- CAN-02: Generic world-to-screen anchor projection and disappear hide --
void TestCan02AnchorProjectionAndDisappear(TestContext& ctx) {
    TestAllocator alloc;
    {
        camera::Camera2DSystem camSys;
        NOVA_CHECK(ctx, SetupCameraSystem(camSys, 1u, 1280u, 720u, Vec2(0.0f, 0.0f), 1.0f, 0.0f));
        CanvasComposer composer;
        NOVA_CHECK(ctx, composer.RegisterWorldCanvas(1u, 1u, 0).IsOk());
        NOVA_CHECK(ctx, composer.RegisterScreenCanvas(2u, 1u, 100).IsOk());

        WorldManager mgr(alloc.Context(), 1u);
        const WorldKey wk = mgr.Create().Value();
        SceneWorld* world = mgr.Find(wk);
        const EntityHandle hero =
            world->Spawn(EntityUUID{3u, 1u}, {}, Transform2D::Translation(Vec2(100.0f, -50.0f))).Value();
        NOVA_CHECK(ctx, world->Refresh().IsOk());

        Graphics2D g;
        NOVA_CHECK(ctx, g.Initialize(alloc.Context(), 16u, 32u, 48u).IsOk());

        const camera::SnapshotToken tok1 = camSys.GetSnapshotToken(1u).Value();
        WorldAnchorProjection2D proj1;
        NOVA_CHECK(ctx, SceneExtractor2D::ProjectEntityAnchor(*world, hero, Vec2(0.0f, -30.0f), true, camSys, tok1,
                                                            camera::CameraSample::FixedTick, proj1)
                            .IsOk());
        // World anchor = (100, -80); screen center = (640, 360) -> screen anchor = (740, 280).
        NOVA_CHECK(ctx, proj1.visible && proj1.insideViewport);
        NOVA_CHECK(ctx, proj1.screenAnchor.ApproxEquals(Vec2(740.0f, 280.0f), 1e-3f));

        // Caller draws its own overlay marker on ScreenCanvas using the projected screenAnchor.
        NOVA_CHECK(ctx, composer.ActivateCanvas(g, 2u).IsOk());
        if (proj1.visible) {
            NOVA_CHECK(ctx, g.DrawRect(Rect2(proj1.screenAnchor - Vec2(30.0f, 8.0f), Vec2(60.0f, 8.0f)), 0xFF00FF00u)
                                .IsOk());
        }
        NOVA_CHECK(ctx, g.Items().Size() == 1u);

        // Move hero to (200, 10) -> projected anchor updates accordingly.
        NOVA_CHECK(ctx, world->SetLocal(hero, Transform2D::Translation(Vec2(200.0f, 10.0f))).IsOk());
        NOVA_CHECK(ctx, world->Refresh().IsOk());
        WorldAnchorProjection2D proj2;
        NOVA_CHECK(ctx, SceneExtractor2D::ProjectEntityAnchor(*world, hero, Vec2(0.0f, -30.0f), true, camSys, tok1,
                                                            camera::CameraSample::FixedTick, proj2)
                            .IsOk());
        NOVA_CHECK(ctx, proj2.visible && proj2.screenAnchor.ApproxEquals(Vec2(840.0f, 340.0f), 1e-3f));

        // Hidden entity -> marked hidden and omitted (0 items emitted).
        WorldAnchorProjection2D projHidden;
        NOVA_CHECK(ctx, SceneExtractor2D::ProjectEntityAnchor(*world, hero, Vec2(0.0f, -30.0f), false, camSys, tok1,
                                                            camera::CameraSample::FixedTick, projHidden)
                            .IsOk());
        NOVA_CHECK(ctx, !projHidden.visible);
        g.BeginFrame();
        if (projHidden.visible) {
            NOVA_CHECK(ctx, g.DrawRect(Rect2(projHidden.screenAnchor, Vec2(60.0f, 8.0f)), 0xFF00FF00u).IsOk());
        }
        NOVA_CHECK(ctx, g.Items().Size() == 0u);

        // Destroyed entity -> marked hidden and omitted.
        NOVA_CHECK(ctx, world->Destroy(EntityRef{wk, hero}).IsOk());
        NOVA_CHECK(ctx, world->Commit().IsOk());
        WorldAnchorProjection2D projDead;
        NOVA_CHECK(ctx, SceneExtractor2D::ProjectEntityAnchor(*world, hero, Vec2(0.0f, -30.0f), true, camSys, tok1,
                                                            camera::CameraSample::FixedTick, projDead)
                            .IsOk());
        NOVA_CHECK(ctx, !projDead.visible);
        NOVA_CHECK(ctx, g.Items().Size() == 0u);

        NOVA_CHECK(ctx, mgr.Stop(wk).IsOk());
    }
    NOVA_CHECK(ctx, alloc.ActiveBlocks() == 0u);
}

// ---- CAN-03: Offscreen RenderTarget compositing & rebuild safety -----------
void TestCan03OffscreenCompositeAndRebuildSafety(TestContext& ctx) {
    TestAllocator alloc;
    {
        NullRendererFixture fx;
        NOVA_CHECK(ctx, fx.Create(alloc.Context()));
        if (!fx.device) return;

        CanvasComposer composer;
        NOVA_CHECK(ctx, composer.RegisterScreenCanvas(100u, 1u, 100).IsOk());
        Graphics2D g;
        NOVA_CHECK(ctx, g.Initialize(alloc.Context(), 16u, 32u, 48u).IsOk());
        g.SetDefaultPipelines(fx.instancedPipeline, fx.meshPipeline);
        g.SetDefaultSampler(fx.sampler);

        const rhi::Extent2D resolutions[3] = {{640u, 360u}, {1280u, 720u}, {1920u, 1080u}};
        const float dprs[3] = {1.0f, 1.5f, 2.0f};

        auto genRes = composer.CreateOffscreenTarget(*fx.device, 1u, resolutions[0], dprs[0]);
        NOVA_CHECK(ctx, genRes.IsOk() && genRes.Value() == 1u);
        const rhi::TextureHandle oldTex = composer.FindOffscreenSlot(1u)->colorTexture;

        // Composite across 640x360, 1280x720, 1920x1080 with DPR clarity.
        for (int i = 0; i < 3; ++i) {
            CompositeDrawPlan plan;
            const auto* slot = composer.FindOffscreenSlot(1u);
            NOVA_CHECK(ctx, composer.BuildOffscreenCompositePlan(*fx.device, 1u, slot->colorTexture, slot->generation,
                                                                 resolutions[i], dprs[i], plan)
                                .IsOk());
            const float expectedLogicalW = static_cast<float>(resolutions[i].width) / dprs[i];
            const float expectedLogicalH = static_cast<float>(resolutions[i].height) / dprs[i];
            NOVA_CHECK(ctx, plan.dstRect.size.ApproxEquals(Vec2(expectedLogicalW, expectedLogicalH), 1e-3f));
            NOVA_CHECK(ctx, composer.EmitOffscreenComposite(g, 100u, plan).IsOk());
        }
        NOVA_CHECK(ctx, g.Instances().Size() == 3u);

        // Begin rebuild: old texture is freed -> reading during rebuild MUST be rejected!
        NOVA_CHECK(ctx, composer.BeginRebuildOffscreenTarget(*fx.device, 1u).IsOk());
        CompositeDrawPlan midRebuildPlan;
        NOVA_CHECK(ctx, composer.BuildOffscreenCompositePlan(*fx.device, 1u, oldTex, 1u, resolutions[1], 1.0f,
                                                             midRebuildPlan)
                            .Code() == ErrorCode::InvalidState);

        // Complete rebuild at 1920x1080 @ DPR 2.0: old handle/generation MUST be rejected (StaleLease)!
        auto gen2 = composer.CompleteRebuildOffscreenTarget(*fx.device, 1u, resolutions[2], 2.0f);
        NOVA_CHECK(ctx, gen2.IsOk() && gen2.Value() == 2u);
        NOVA_CHECK(ctx, composer.BuildOffscreenCompositePlan(*fx.device, 1u, oldTex, 1u, resolutions[2], 2.0f,
                                                             midRebuildPlan)
                            .Code() == ErrorCode::StaleLease);

        // New live handle succeeds and is pixel-exact for 1920x1080 @ DPR 2.0.
        const rhi::TextureHandle newTex = composer.FindOffscreenSlot(1u)->colorTexture;
        NOVA_CHECK(ctx, newTex != oldTex);
        CompositeDrawPlan freshPlan;
        NOVA_CHECK(ctx, composer.BuildOffscreenCompositePlan(*fx.device, 1u, newTex, gen2.Value(), resolutions[2], 2.0f,
                                                             freshPlan)
                            .IsOk());
        NOVA_CHECK(ctx, freshPlan.pixelExact == true);
        NOVA_CHECK(ctx, composer.DestroyOffscreenTarget(*fx.device, 1u).IsOk());
    }
    NOVA_CHECK(ctx, alloc.ActiveBlocks() == 0u);
}

// ---- CAN-04: Nested PushClipRect intersection, restore, & >65536 clips -----
void TestCan04NestedClipRectIntersection(TestContext& ctx) {
    TestAllocator alloc;
    {
        Graphics2D g;
        NOVA_CHECK(ctx, g.Initialize(alloc.Context(), 16u, 32u, 48u).IsOk());
        const rhi::TextureHandle tex = rhi::MakeHandle<rhi::TextureTag>(1u, 7u, 1u);

        NOVA_CHECK(ctx, g.PushClipRect(rhi::Rect2D{10, 20, 100, 80}).IsOk()); // [10..110) x [20..100)
        const uint32_t parentId = g.CurrentClipStateId();
        NOVA_CHECK(ctx, parentId != 0u);
        NOVA_CHECK(ctx, g.CurrentClipState().rect.x == 10 && g.CurrentClipState().rect.y == 20 &&
                            g.CurrentClipState().rect.width == 100u && g.CurrentClipState().rect.height == 80u);

        // Overlapping child: [50..180) x [40..90) -> exact intersection [50..110) x [40..90) = {50, 40, 60, 50}.
        NOVA_CHECK(ctx, g.PushClipRect(rhi::Rect2D{50, 40, 130, 50}).IsOk());
        const uint32_t childId = g.CurrentClipStateId();
        NOVA_CHECK(ctx, childId != parentId);
        const ClipState2D inter = g.CurrentClipState();
        NOVA_CHECK(ctx, !inter.empty && inter.rect.x == 50 && inter.rect.y == 40 && inter.rect.width == 60u &&
                            inter.rect.height == 50u);

        // Disjoint grandchild: [200..250) x [200..250) -> empty clip, culls draws cleanly!
        NOVA_CHECK(ctx, g.PushClipRect(rhi::Rect2D{200, 200, 50, 50}).IsOk());
        NOVA_CHECK(ctx, g.CurrentClipState().empty == true);
        NOVA_CHECK(ctx, g.DrawImage(tex, Rect2(Vec2(0.0f, 0.0f), Vec2(1.0f, 1.0f)),
                                    Rect2(Vec2(0.0f, 0.0f), Vec2(10.0f, 10.0f)), 0.0f, 0.0f, 0xFFFFFFFFu)
                            .IsOk());
        NOVA_CHECK(ctx, g.Items().Size() == 0u && g.CulledCount() == 1u);

        // Pop restores exact child, then exact parent, then unclipped (id == 0).
        NOVA_CHECK(ctx, g.PopClipRect().IsOk());
        NOVA_CHECK(ctx, g.CurrentClipStateId() == childId && g.CurrentClipState() == inter);
        NOVA_CHECK(ctx, g.PopClipRect().IsOk());
        NOVA_CHECK(ctx, g.CurrentClipStateId() == parentId && g.CurrentClipState().rect.width == 100u);
        NOVA_CHECK(ctx, g.PopClipRect().IsOk());
        NOVA_CHECK(ctx, g.CurrentClipStateId() == 0u && !g.HasActiveClip());

        // Stress > 65,537 distinct clip states: zero 16-bit truncation or ID collision.
        g.BeginFrame();
        uint32_t lastId = 0u;
        for (uint32_t i = 0; i < 65540u; ++i) {
            NOVA_CHECK(ctx, g.PushClipRect(rhi::Rect2D{static_cast<int32_t>(i & 1023u),
                                                       static_cast<int32_t>(i >> 10u), 10u, 10u})
                                .IsOk());
            const uint32_t id = g.CurrentClipStateId();
            NOVA_CHECK(ctx, id == i + 1u);
            if (i == 65539u) {
                lastId = id;
            }
            NOVA_CHECK(ctx, g.PopClipRect().IsOk());
        }
        NOVA_CHECK(ctx, g.ClipStateCount() == 65540u && lastId == 65540u);
        NOVA_CHECK(ctx, g.PushClipRect(rhi::Rect2D{0, 64, 10u, 10u}).IsOk());
        NOVA_CHECK(ctx, g.CurrentClipStateId() == 65537u && g.ClipStateCount() == 65540u);
        NOVA_CHECK(ctx, g.PopClipRect().IsOk());
        const ClipState2D* check65540 = g.TryGetClipState(65540u);
        NOVA_CHECK(ctx, check65540 != nullptr && check65540->rect.x == static_cast<int32_t>(65539u & 1023u));
    }
    NOVA_CHECK(ctx, alloc.ActiveBlocks() == 0u);
}

#include "order_cases.inl"

// ---- BATCH-01: Stable sort key & 6-permutation invariance ------------------
void TestBatch01StableSortAndNoTransparentInterleave(TestContext& ctx) {
    TestAllocator alloc;
    {
        const rhi::RenderPipelineHandle pipe = rhi::MakeHandle<rhi::RenderPipelineTag>(1u, 1u, 1u);
        const rhi::TextureHandle texA = rhi::MakeHandle<rhi::TextureTag>(1u, 1u, 1u);
        const rhi::TextureHandle texB = rhi::MakeHandle<rhi::TextureTag>(1u, 2u, 1u);

        // Counterexample: Transparent A (texA, order 1), Opaque B (texB, order 2), Transparent C (texA, order 3).
        // Shuffled across all 6 permutations of storage order -> MUST produce identical order [1, 2, 3]!
        // Transparent A and C MUST NEVER be grouped around B!
        DrawItem2D baseItems[3];
        Instance2D baseInsts[3];
        const rhi::TextureHandle texs[3] = {texA, texB, texA};
        const bool opaques[3] = {false, true, false};
        for (int i = 0; i < 3; ++i) {
            baseItems[i].batchKey.pipeline = pipe;
            baseItems[i].batchKey.canvasId = 1u;
            baseItems[i].batchKey.viewportId = 1u;
            baseItems[i].canvasOrder = 0;
            baseItems[i].sortingLayer = 0;
            baseItems[i].zIndex = 0;
            baseItems[i].groupOrder = 0;
            baseItems[i].stableOrder = static_cast<uint64_t>(i + 1);
            baseItems[i].entityStableId = static_cast<uint64_t>(100 + i);
            baseItems[i].sourceTexture = texs[i];
            baseItems[i].isOpaque = opaques[i];
            baseItems[i].zDepth = 0.2f + 0.3f * static_cast<float>(i);
            baseInsts[i].zDepth = baseItems[i].zDepth;
            baseInsts[i].x = static_cast<float>(i * 10);
        }

        const int perms[6][3] = {{0, 1, 2}, {0, 2, 1}, {1, 0, 2}, {1, 2, 0}, {2, 0, 1}, {2, 1, 0}};
        uint64_t referenceHash = 0u;
        Graphics2D g;
        Batcher2D batcher;
        NOVA_CHECK(ctx, g.Initialize(alloc.Context(), 32u, 32u, 32u).IsOk());
        NOVA_CHECK(ctx, batcher.Initialize(alloc.Context(), 32u, 32u, 32u).IsOk());

        for (int p = 0; p < 6; ++p) {
            g.BeginFrame();
            for (int i = 0; i < 3; ++i) {
                const int idx = perms[p][i];
                NOVA_CHECK(ctx, g.AppendRawItem(baseItems[idx], baseInsts[idx]).IsOk());
            }
            BatcherConfig cfg;
            cfg.maxTextureSlots = 1u; // Force texture check to verify order is never reordered.
            NOVA_CHECK(ctx, batcher.Compile(g, cfg).IsOk());
            NOVA_CHECK(ctx, batcher.SortedIndices().Size() == 3u);
            NOVA_CHECK(ctx, g.Items()[batcher.SortedIndices()[0]].stableOrder == 1u);
            NOVA_CHECK(ctx, g.Items()[batcher.SortedIndices()[1]].stableOrder == 2u);
            NOVA_CHECK(ctx, g.Items()[batcher.SortedIndices()[2]].stableOrder == 3u);
            NOVA_CHECK(ctx, batcher.Batches().Size() == 3u); // [A], [B], [C] - NEVER reordered!
            for (size_t i = 0; i < 3u; ++i) {
                NOVA_CHECK(ctx, batcher.UploadInstances()[i].x == baseInsts[i].x);
            }
            if (p == 0) {
                referenceHash = batcher.LastOrderHash();
            } else {
                NOVA_CHECK(ctx, batcher.LastOrderHash() == referenceHash);
            }
        }

        // TransparentDepthBackToFront: far-to-near (zDepth 0.8 before 0.2), ties by stableOrder.
        g.BeginFrame();
        DrawItem2D dNear = baseItems[0];
        dNear.groupMode = DrawGroupMode::TransparentDepthBackToFront;
        dNear.zDepth = 0.2f;
        dNear.stableOrder = 1u;
        DrawItem2D dFar = baseItems[2];
        dFar.groupMode = DrawGroupMode::TransparentDepthBackToFront;
        dFar.zDepth = 0.8f;
        dFar.stableOrder = 2u;
        NOVA_CHECK(ctx, g.AppendRawItem(dNear, baseInsts[0]).IsOk());
        NOVA_CHECK(ctx, g.AppendRawItem(dFar, baseInsts[2]).IsOk());
        NOVA_CHECK(ctx, batcher.Compile(g, BatcherConfig{}).IsOk());
        NOVA_CHECK(ctx, g.Items()[batcher.SortedIndices()[0]].stableOrder == 2u); // Far first
        NOVA_CHECK(ctx, g.Items()[batcher.SortedIndices()[1]].stableOrder == 1u); // Near second

        // Reject out-of-range zDepth in TransparentDepthBackToFront.
        g.BeginFrame();
        dFar.zDepth = 1.5f;
        NOVA_CHECK(ctx, g.AppendRawItem(dFar, baseInsts[2]).IsOk());
        NOVA_CHECK(ctx, batcher.Compile(g, BatcherConfig{}).Code() == ErrorCode::InvalidArgument);
        CheckOrderCases(ctx, g, batcher, alloc);
    }
    NOVA_CHECK(ctx, alloc.ActiveBlocks() == 0u);
}

// ---- BATCH-02: Adjacent instanced sprite batching & state break rules ------
void TestBatch02AdjacentInstanceBatching(TestContext& ctx) {
    TestAllocator alloc;
    {
        Graphics2D g;
        Batcher2D batcher;
        NOVA_CHECK(ctx, g.Initialize(alloc.Context(), 32u, 32u, 32u).IsOk());
        NOVA_CHECK(ctx, batcher.Initialize(alloc.Context(), 32u, 32u, 32u).IsOk());

        const rhi::RenderPipelineHandle pipe1 = rhi::MakeHandle<rhi::RenderPipelineTag>(1u, 1u, 1u);
        const rhi::RenderPipelineHandle pipe2 = rhi::MakeHandle<rhi::RenderPipelineTag>(1u, 2u, 1u);
        const rhi::TextureHandle tex = rhi::MakeHandle<rhi::TextureTag>(1u, 1u, 1u);
        const rhi::SamplerHandle samp = rhi::MakeHandle<rhi::SamplerTag>(1u, 1u, 1u);
        g.SetDefaultPipelines(pipe1, pipe2);
        g.SetDefaultSampler(samp);

        // 4 adjacent compatible sprites -> merge into 1 batch.
        DrawSubmitOptions opts;
        opts.materialBindingId = 10u;
        opts.blendMode = static_cast<uint8_t>(BlendMode2D::Alpha);
        for (int i = 0; i < 4; ++i) {
            NOVA_CHECK(ctx, g.DrawImage(tex, Rect2(Vec2(0.0f, 0.0f), Vec2(1.0f, 1.0f)),
                                        Rect2(Vec2(static_cast<float>(i * 16), 0.0f), Vec2(16.0f, 16.0f)), 0.0f, 0.0f,
                                        0xFFFFFFFFu, opts)
                                .IsOk());
        }
        // Material change -> break batch!
        opts.materialBindingId = 20u;
        NOVA_CHECK(ctx, g.DrawImage(tex, Rect2(Vec2(0.0f, 0.0f), Vec2(1.0f, 1.0f)),
                                    Rect2(Vec2(80.0f, 0.0f), Vec2(16.0f, 16.0f)), 0.0f, 0.0f, 0xFFFFFFFFu, opts)
                            .IsOk());
        // Blend change -> break batch!
        opts.blendMode = static_cast<uint8_t>(BlendMode2D::Additive);
        NOVA_CHECK(ctx, g.DrawImage(tex, Rect2(Vec2(0.0f, 0.0f), Vec2(1.0f, 1.0f)),
                                    Rect2(Vec2(96.0f, 0.0f), Vec2(16.0f, 16.0f)), 0.0f, 0.0f, 0xFFFFFFFFu, opts)
                            .IsOk());
        // Pipeline change -> break batch!
        opts.pipeline = pipe2;
        NOVA_CHECK(ctx, g.DrawImage(tex, Rect2(Vec2(0.0f, 0.0f), Vec2(1.0f, 1.0f)),
                                    Rect2(Vec2(112.0f, 0.0f), Vec2(16.0f, 16.0f)), 0.0f, 0.0f, 0xFFFFFFFFu, opts)
                            .IsOk());
        // Clip change -> break batch!
        NOVA_CHECK(ctx, g.PushClipRect(rhi::Rect2D{0, 0, 200, 200}).IsOk());
        NOVA_CHECK(ctx, g.DrawImage(tex, Rect2(Vec2(0.0f, 0.0f), Vec2(1.0f, 1.0f)),
                                    Rect2(Vec2(128.0f, 0.0f), Vec2(16.0f, 16.0f)), 0.0f, 0.0f, 0xFFFFFFFFu, opts)
                            .IsOk());
        NOVA_CHECK(ctx, g.PopClipRect().IsOk());

        NOVA_CHECK(ctx, batcher.Compile(g, BatcherConfig{}).IsOk());
        NOVA_CHECK(ctx, batcher.Batches().Size() == 5u);
        NOVA_CHECK(ctx, batcher.Batches()[0].elementCount == 4u);
        NOVA_CHECK(ctx, batcher.Batches()[1].breakReason == BatchBreakReason::Material);
        NOVA_CHECK(ctx, batcher.Batches()[2].breakReason == BatchBreakReason::Blend);
        NOVA_CHECK(ctx, batcher.Batches()[3].breakReason == BatchBreakReason::Pipeline);
        NOVA_CHECK(ctx, batcher.Batches()[4].breakReason == BatchBreakReason::Clip);
    }
    NOVA_CHECK(ctx, alloc.ActiveBlocks() == 0u);
}

// ---- BATCH-03: Mesh batching with vertex base-index relocation & split -----
void TestBatch03MeshRelocationAndCapacitySplit(TestContext& ctx) {
    TestAllocator alloc;
    {
        Graphics2D g;
        Batcher2D batcher;
        NOVA_CHECK(ctx, g.Initialize(alloc.Context(), 32u, 128u, 256u).IsOk());
        NOVA_CHECK(ctx, batcher.Initialize(alloc.Context(), 32u, 128u, 256u).IsOk());

        const rhi::RenderPipelineHandle meshPipe = rhi::MakeHandle<rhi::RenderPipelineTag>(1u, 2u, 1u);
        const rhi::TextureHandle tex = rhi::MakeHandle<rhi::TextureTag>(1u, 1u, 1u);
        const uint16_t triIdx[3] = {0u, 1u, 2u};

        Vertex2D expectedSeq[9];
        for (int m = 0; m < 3; ++m) {
            const float ox = static_cast<float>(m * 100);
            Vertex2D verts[3] = {
                {ox + 0.0f, 0.0f, PackRGBA8(static_cast<uint8_t>(m * 50), 255u, 0u, 255u), 0.0f, 0.0f},
                {ox + 10.0f, 0.0f, PackRGBA8(static_cast<uint8_t>(m * 50), 255u, 0u, 255u), 1.0f, 0.0f},
                {ox + 5.0f, 10.0f, PackRGBA8(static_cast<uint8_t>(m * 50), 255u, 0u, 255u), 0.5f, 1.0f},
            };
            for (int v = 0; v < 3; ++v) {
                expectedSeq[m * 3 + v] = verts[v];
            }
            Mesh2DData md;
            md.vertices = Span<const Vertex2D>(verts, 3u);
            md.indices16 = Span<const uint16_t>(triIdx, 3u);
            md.indexFormat = rhi::IndexFormat::Uint16;
            md.pipeline = meshPipe;
            md.texture = tex;
            NOVA_CHECK(ctx, g.DrawMesh(md).IsOk());
        }

        // All 3 meshes merge into 1 batch with relocated indices [0,1,2, 3,4,5, 6,7,8].
        NOVA_CHECK(ctx, batcher.Compile(g, BatcherConfig{}).IsOk());
        NOVA_CHECK(ctx, batcher.Batches().Size() == 1u);
        NOVA_CHECK(ctx, batcher.Batches()[0].vertexCount == 9u && batcher.Batches()[0].elementCount == 9u);
        for (uint32_t i = 0; i < 9u; ++i) {
            const uint16_t relocIdx = batcher.MergedIndices16()[i];
            NOVA_CHECK(ctx, relocIdx == i);
            const Vertex2D& got = batcher.MergedVertices()[relocIdx];
            NOVA_CHECK(ctx, AbsFloat(got.x - expectedSeq[i].x) <= 1e-6f &&
                                AbsFloat(got.y - expectedSeq[i].y) <= 1e-6f &&
                                got.colorRGBA == expectedSeq[i].colorRGBA);
        }

        // Configured index/vertex capacity limit safely splits into 2 batches.
        BatcherConfig capCfg;
        capCfg.maxMeshVerticesPerBatch = 6u; // Fits 2 triangles (6 verts), 3rd must split!
        NOVA_CHECK(ctx, batcher.Compile(g, capCfg).IsOk());
        NOVA_CHECK(ctx, batcher.Batches().Size() == 2u);
        NOVA_CHECK(ctx, batcher.Batches()[0].vertexCount == 6u && batcher.Batches()[1].vertexCount == 3u);
        NOVA_CHECK(ctx, batcher.Batches()[1].breakReason == BatchBreakReason::IndexCapacity);
        // Second batch's indices restart cleanly at baseVertex 0!
        const DrawBatch2D& b1 = batcher.Batches()[1];
        NOVA_CHECK(ctx, batcher.MergedIndices16()[b1.firstElement + 0u] == 0u &&
                            batcher.MergedIndices16()[b1.firstElement + 1u] == 1u &&
                            batcher.MergedIndices16()[b1.firstElement + 2u] == 2u);

        // One triangle takes 60 vertex + 6 index bytes. Even the first
        // primitive must fit, and retry must emit every triangle once.
        BatcherConfig tiny{};
        tiny.maxMeshVerticesPerBatch = 2u;
        NOVA_CHECK(ctx, batcher.Compile(g, tiny).Code() == ErrorCode::OutOfCapacity);
        tiny.maxMeshVerticesPerBatch = 3u;
        tiny.maxMeshIndicesPerBatch = 2u;
        NOVA_CHECK(ctx, batcher.Compile(g, tiny).Code() == ErrorCode::OutOfCapacity);
        tiny.maxMeshIndicesPerBatch = 3u;
        tiny.uploadChunkBytes = 65u;
        NOVA_CHECK(ctx, batcher.Compile(g, tiny).Code() == ErrorCode::OutOfCapacity);
        NOVA_CHECK(ctx, batcher.Batches().IsEmpty() && batcher.MergedVertices().IsEmpty());
        tiny.uploadChunkBytes = 66u;
        NOVA_CHECK(ctx, batcher.Compile(g, tiny).IsOk());
        NOVA_CHECK(ctx, batcher.Batches().Size() == 3u && batcher.Stats().uploadChunkCount == 3u &&
                            batcher.Stats().uploadBytes == 198u);
        for (size_t i = 0u; i < batcher.Batches().Size(); ++i) {
            const DrawBatch2D& batch = batcher.Batches()[i];
            NOVA_CHECK(ctx, batch.chunkIndex == i && batch.uploadByteSize == 66u && batch.firstVertex == i * 3u &&
                                batch.firstElement == i * 3u && batch.elementCount == 3u);
            NOVA_CHECK(ctx, i == 0u || (batch.stateDiffMask & BatchBreakBit(BatchBreakReason::UploadChunk)) != 0u);
        }
    }
    NOVA_CHECK(ctx, alloc.ActiveBlocks() == 0u);
}

void CheckTextureSubmission(TestContext& ctx, AllocatorContext allocator) {
    NullRendererFixture fx;
    const bool ready = fx.Create(allocator, 4096u, 4096u, 4096u, true);
    NOVA_CHECK(ctx, ready);
    if (!ready) {
        return;
    }
    auto& device = *fx.device.Get();
    const auto layout = device.GetPipelineLayoutGroup(fx.pipeLayout, 0);
    NOVA_CHECK(ctx, layout.IsOk());
    if (!layout) {
        return;
    }
    const auto a = fx.MakeSampledTexture();
    const auto b = fx.MakeSampledTexture();
    const auto c = fx.MakeSampledTexture();
    const auto va = device.CreateTextureView(a, {});
    const auto vb = device.CreateTextureView(b, {});
    const auto vc = device.CreateTextureView(c, {});
    const auto other = device.CreateSampler({});
    NOVA_CHECK(ctx, va && vb && vc && other);
    if (!va || !vb || !vc || !other) {
        return;
    }
    auto bind = [&](rhi::TextureViewHandle first, rhi::TextureViewHandle second, rhi::SamplerHandle sampler) {
        using Resource = rhi::BindGroupResource;
        const rhi::BindGroupEntry entries[] = {
            {0, Resource::FromTextureView(first)}, {1, Resource::FromTextureView(second)},
            {2, Resource::FromSampler(sampler)},
        };
        return device.CreateBindGroup({{}, layout.Value(), {entries, 3}});
    };
    const auto ab = bind(va.Value(), vb.Value(), fx.sampler);
    const auto ca = bind(vc.Value(), va.Value(), fx.sampler);
    const auto ba = bind(vb.Value(), va.Value(), fx.sampler);
    const auto wrongSampler = bind(va.Value(), vb.Value(), other.Value());
    NOVA_CHECK(ctx, ab && ca && ba && wrongSampler);
    if (!ab || !ca || !ba || !wrongSampler) {
        return;
    }
    Graphics2D graphics;
    Batcher2D batcher;
    NOVA_CHECK(ctx, graphics.Initialize(allocator, 16, 16, 16).IsOk());
    NOVA_CHECK(ctx, batcher.Initialize(allocator, 16, 16, 16).IsOk());
    graphics.SetDefaultPipelines(fx.instancedPipeline, fx.meshPipeline);
    graphics.SetDefaultSampler(fx.sampler);
    const rhi::TextureHandle sequence[] = {a, b, a, c};
    const Rect2 rect(Vec2(0, 0), Vec2(1, 1));
    for (auto texture : sequence) {
        NOVA_CHECK(ctx, graphics.DrawImage(texture, rect, rect, 0, 0, 0xFFFFFFFFu).IsOk());
    }
    BatcherConfig cfg{};
    cfg.maxTextureSlots = 2;
    NOVA_CHECK(ctx, batcher.Compile(graphics, cfg).IsOk());
    NOVA_CHECK(ctx, batcher.Batches().Size() == 2u);
    auto submit = fx.MakeSubmitConfig(4096u);
    NOVA_CHECK(ctx, batcher.SubmitToDevice(graphics, submit).IsErr());
    rhi::BindGroupHandle groups[] = {ab.Value(), ca.Value()};
    const BatchBindings2D records[] = {{{groups, 1}, 0}, {{groups + 1, 1}, 0}};
    submit.bindings = {records, 1};
    NOVA_CHECK(ctx, batcher.SubmitToDevice(graphics, submit).IsErr());
    submit.bindings = {records, 2};
    groups[0] = ba.Value();
    NOVA_CHECK(ctx, batcher.SubmitToDevice(graphics, submit).IsErr());
    groups[0] = wrongSampler.Value();
    NOVA_CHECK(ctx, batcher.SubmitToDevice(graphics, submit).IsErr());
    groups[0] = ab.Value();
    groups[1] = ab.Value();
    NOVA_CHECK(ctx, batcher.SubmitToDevice(graphics, submit).IsErr());
    NOVA_CHECK(ctx, !device.LastSubmittedToken().IsValid());
    groups[1] = ca.Value();
    NOVA_CHECK(ctx, batcher.Prepare(graphics, submit).IsOk());
    groups[1] = ba.Value();
    const auto frozen = batcher.PreparedBindings(1u);
    NOVA_CHECK(ctx, frozen && frozen.Value().groups.Size() == 1u && frozen.Value().groups[0] == ca.Value());
    NOVA_CHECK(ctx, batcher.PreparedBindings(2u).IsErr());
    groups[1] = ca.Value();
    const auto submitted = batcher.SubmitToDevice(graphics, submit);
    NOVA_CHECK(ctx, submitted && submitted.Value().drawCallsEncoded == 2u);
    NOVA_CHECK(ctx, device.DestroyBindGroup(ca.Value()).IsOk());
    NOVA_CHECK(ctx, batcher.SubmitToDevice(graphics, submit).IsErr());
}

// ---- BATCH-04: Multi-texture slot variant selection & K=2 A/B/A/C rule -----
void TestBatch04MultiTextureSlotsAndVariantSelection(TestContext& ctx) {
    TestAllocator alloc;
    CheckTextureSubmission(ctx, alloc.Context());
    {
        // Variant selection tests per docs/renderer-2d.md §4.
        const uint32_t pub48[2] = {4u, 8u};
        TextureVariantSelection sel6;
        NOVA_CHECK(ctx, SelectTextureSlotVariant(6u, 0u, Span<const uint32_t>(pub48, 2u), sel6).IsOk());
        NOVA_CHECK(ctx, sel6.selectedK == 4u && sel6.availableSlots == 6u);

        const uint32_t pub8Only[1] = {8u};
        TextureVariantSelection selFail;
        NOVA_CHECK(ctx, SelectTextureSlotVariant(6u, 0u, Span<const uint32_t>(pub8Only, 1u), selFail).Code() ==
                            ErrorCode::UnsupportedPlatform);

        const uint32_t pubAll[4] = {1u, 2u, 4u, 8u};
        TextureVariantSelection sel8;
        NOVA_CHECK(ctx, SelectTextureSlotVariant(8u, 0u, Span<const uint32_t>(pubAll, 4u), sel8).IsOk());
        NOVA_CHECK(ctx, sel8.selectedK == 8u);

        // Counterexample: K = 2, sequence A / B / A / C -> [A, B, A] (slots 0, 1, 0) and [C] (slot 0)!
        Graphics2D g;
        Batcher2D batcher;
        NOVA_CHECK(ctx, g.Initialize(alloc.Context(), 32u, 32u, 32u).IsOk());
        NOVA_CHECK(ctx, batcher.Initialize(alloc.Context(), 32u, 32u, 32u).IsOk());

        const rhi::TextureHandle texA = rhi::MakeHandle<rhi::TextureTag>(1u, 10u, 1u);
        const rhi::TextureHandle texB = rhi::MakeHandle<rhi::TextureTag>(1u, 11u, 1u);
        const rhi::TextureHandle texC = rhi::MakeHandle<rhi::TextureTag>(1u, 12u, 1u);
        const rhi::TextureHandle seq[4] = {texA, texB, texA, texC};

        for (int i = 0; i < 4; ++i) {
            NOVA_CHECK(ctx, g.DrawImage(seq[i], Rect2(Vec2(0.0f, 0.0f), Vec2(1.0f, 1.0f)),
                                        Rect2(Vec2(static_cast<float>(i * 10), 0.0f), Vec2(10.0f, 10.0f)), 0.0f, 0.0f,
                                        0xFFFFFFFFu)
                                .IsOk());
        }

        BatcherConfig cfg;
        cfg.maxTextureSlots = 2u;
        NOVA_CHECK(ctx, batcher.Compile(g, cfg).IsOk());
        NOVA_CHECK(ctx, batcher.Batches().Size() == 2u);
        NOVA_CHECK(ctx, batcher.Batches()[0].elementCount == 3u && batcher.Batches()[0].textureSlotCount == 2u);
        NOVA_CHECK(ctx, batcher.Batches()[1].elementCount == 1u && batcher.Batches()[1].textureSlotCount == 1u);
        NOVA_CHECK(ctx, batcher.Batches()[1].breakReason == BatchBreakReason::TextureSlotsFull);

        // Upload copies carry assigned texSlot [0, 1, 0, 0] while source instances stay untouched (slot 0).
        NOVA_CHECK(ctx, UnpackInstanceTexSlot(batcher.UploadInstances()[0].packedFlags) == 0u);
        NOVA_CHECK(ctx, UnpackInstanceTexSlot(batcher.UploadInstances()[1].packedFlags) == 1u);
        NOVA_CHECK(ctx, UnpackInstanceTexSlot(batcher.UploadInstances()[2].packedFlags) == 0u);
        NOVA_CHECK(ctx, UnpackInstanceTexSlot(batcher.UploadInstances()[3].packedFlags) == 0u);
        NOVA_CHECK(ctx, UnpackInstanceTexSlot(g.Instances()[1].packedFlags) == 0u);
    }
    NOVA_CHECK(ctx, alloc.ActiveBlocks() == 0u);
}

// ---- BATCH-05: Interleaved InstancedQuad + IndexedMesh & clip boundary -----
void TestBatch05InterleavedMeshInstanceAndClipBoundary(TestContext& ctx) {
    TestAllocator alloc;
    {
        Graphics2D g;
        Batcher2D batcher;
        NOVA_CHECK(ctx, g.Initialize(alloc.Context(), 32u, 64u, 96u).IsOk());
        NOVA_CHECK(ctx, batcher.Initialize(alloc.Context(), 32u, 64u, 96u).IsOk());

        const rhi::RenderPipelineHandle pInst = rhi::MakeHandle<rhi::RenderPipelineTag>(1u, 1u, 1u);
        const rhi::RenderPipelineHandle pMesh = rhi::MakeHandle<rhi::RenderPipelineTag>(1u, 2u, 1u);
        const rhi::TextureHandle tex = rhi::MakeHandle<rhi::TextureTag>(1u, 1u, 1u);
        g.SetDefaultPipelines(pInst, pMesh);

        const Vertex2D triVerts[3] = {{0.0f, 0.0f, 0xFFFFFFFFu, 0.0f, 0.0f},
                                      {10.0f, 0.0f, 0xFFFFFFFFu, 1.0f, 0.0f},
                                      {5.0f, 10.0f, 0xFFFFFFFFu, 0.5f, 1.0f}};
        const uint16_t triIdx[3] = {0u, 1u, 2u};
        Mesh2DData mesh;
        mesh.vertices = Span<const Vertex2D>(triVerts, 3u);
        mesh.indices16 = Span<const uint16_t>(triIdx, 3u);
        mesh.texture = tex;
        mesh.pipeline = pMesh;

        // Sequence: Sprite1 -> Mesh1 -> Sprite2 (clip A) -> Sprite3 (clip B) -> Mesh2 (clip B)
        NOVA_CHECK(ctx, g.DrawImage(tex, Rect2(Vec2(0.0f, 0.0f), Vec2(1.0f, 1.0f)),
                                    Rect2(Vec2(0.0f, 0.0f), Vec2(10.0f, 10.0f)), 0.0f, 0.0f, 0xFFFFFFFFu)
                            .IsOk());
        NOVA_CHECK(ctx, g.DrawMesh(mesh).IsOk());
        NOVA_CHECK(ctx, g.PushClipRect(rhi::Rect2D{0, 0, 100, 100}).IsOk());
        NOVA_CHECK(ctx, g.DrawImage(tex, Rect2(Vec2(0.0f, 0.0f), Vec2(1.0f, 1.0f)),
                                    Rect2(Vec2(20.0f, 0.0f), Vec2(10.0f, 10.0f)), 0.0f, 0.0f, 0xFFFFFFFFu)
                            .IsOk());
        NOVA_CHECK(ctx, g.PopClipRect().IsOk());
        NOVA_CHECK(ctx, g.PushClipRect(rhi::Rect2D{50, 50, 100, 100}).IsOk());
        NOVA_CHECK(ctx, g.DrawImage(tex, Rect2(Vec2(0.0f, 0.0f), Vec2(1.0f, 1.0f)),
                                    Rect2(Vec2(40.0f, 0.0f), Vec2(10.0f, 10.0f)), 0.0f, 0.0f, 0xFFFFFFFFu)
                            .IsOk());
        NOVA_CHECK(ctx, g.DrawMesh(mesh).IsOk());
        NOVA_CHECK(ctx, g.PopClipRect().IsOk());

        NOVA_CHECK(ctx, batcher.Compile(g, BatcherConfig{}).IsOk());
        NOVA_CHECK(ctx, batcher.Batches().Size() == 5u);
        NOVA_CHECK(ctx, batcher.Batches()[0].kind == Draw2DKind::InstancedQuad48B);
        NOVA_CHECK(ctx, batcher.Batches()[1].kind == Draw2DKind::IndexedMesh20B);
        NOVA_CHECK(ctx, batcher.Batches()[2].kind == Draw2DKind::InstancedQuad48B);
        NOVA_CHECK(ctx, batcher.Batches()[3].kind == Draw2DKind::InstancedQuad48B);
        NOVA_CHECK(ctx, batcher.Batches()[3].breakReason == BatchBreakReason::Clip);
        NOVA_CHECK(ctx, batcher.Batches()[4].kind == Draw2DKind::IndexedMesh20B);
    }
    NOVA_CHECK(ctx, alloc.ActiveBlocks() == 0u);
}

// ---- BATCH-06: Bounded UploadRing chunking & in-flight protection ----------
void TestBatch06UploadChunkingAndInFlightProtection(TestContext& ctx) {
    TestAllocator alloc;
    {
        // Small bounded UploadRing (4096 B) with 200 instances (200 * 48 = 9600 B > 4096 B) -> 3 ordered chunks!
        NullRendererFixture fx;
        NOVA_CHECK(ctx, fx.Create(alloc.Context(), 4096u, 4096u, 4096u));
        if (!fx.device) return;
        const rhi::TextureHandle tex = fx.MakeSampledTexture();

        Graphics2D g;
        Batcher2D batcher;
        NOVA_CHECK(ctx, g.Initialize(alloc.Context(), 256u, 32u, 32u).IsOk());
        NOVA_CHECK(ctx, batcher.Initialize(alloc.Context(), 256u, 32u, 32u).IsOk());
        g.SetDefaultPipelines(fx.instancedPipeline, fx.meshPipeline);
        g.SetDefaultSampler(fx.sampler);

        for (int i = 0; i < 200; ++i) {
            NOVA_CHECK(ctx, g.DrawImage(tex, Rect2(Vec2(0.0f, 0.0f), Vec2(1.0f, 1.0f)),
                                        Rect2(Vec2(static_cast<float>(i), 0.0f), Vec2(8.0f, 8.0f)), 0.0f, 0.0f,
                                        PackRGBA8(static_cast<uint8_t>(i & 0xFF), 128u, 255u, 255u))
                                .IsOk());
        }

        BatcherConfig bcfg;
        bcfg.uploadChunkBytes = 4096u; // 85 instances per chunk (4080 B) -> 85 + 85 + 30 = 200 instances, 3 chunks.
        NOVA_CHECK(ctx, batcher.Compile(g, bcfg).IsOk());
        NOVA_CHECK(ctx, batcher.Batches().Size() == 3u);
        NOVA_CHECK(ctx, batcher.Batches()[0].elementCount == 85u && batcher.Batches()[1].elementCount == 85u &&
                            batcher.Batches()[2].elementCount == 30u);
        NOVA_CHECK(ctx, batcher.Stats().BreakCount(BatchBreakReason::UploadChunk) == 2u);

        // Positive: allowStallReclaim=true submits all 3 chunks cleanly in order.
        BatchSubmitConfig scfg = fx.MakeSubmitConfig(4096u);
        scfg.allowStallReclaim = true;
        scfg.completeFinalSubmission = true;
        auto subRes = batcher.SubmitToDevice(g, scfg);
        NOVA_CHECK(ctx, subRes.IsOk());
        if (subRes.IsOk()) {
            NOVA_CHECK(ctx, subRes.Value().chunksSubmitted == 3u);
            NOVA_CHECK(ctx, subRes.Value().drawCallsEncoded == 3u);
            NOVA_CHECK(ctx, subRes.Value().uploadBytes == 200u * sizeof(Instance2D));
            NOVA_CHECK(ctx, fx.device->Stats().drawCalls == 3u);
            NOVA_CHECK(ctx, fx.device->Stats().uploadBytes == 200u * sizeof(Instance2D));
            NOVA_CHECK(ctx, fx.device->GetUploadRing().UsedBytes() == 0u);
        }

        // Negative: allowStallReclaim=false refuses to overwrite in-flight chunk 0 when chunk 1 cannot fit!
        BatchSubmitConfig noStall = fx.MakeSubmitConfig(4096u);
        noStall.allowStallReclaim = false;
        noStall.completeFinalSubmission = false;
        // Reject the whole oversized frame before the first write. Independently
        // occupy the ring with the exact original first chunk and retry against it.
        const auto previous = fx.device->LastSubmittedToken();
        NOVA_CHECK(ctx, batcher.SubmitToDevice(g, noStall).Code() == ErrorCode::OutOfCapacity);
        NOVA_CHECK(ctx, fx.device->GetUploadRing().UsedBytes() == 0u && fx.device->LastSubmittedToken() == previous);
        const auto* data = reinterpret_cast<const rhi::u8*>(batcher.UploadInstances().Data());
        NOVA_CHECK(ctx, fx.device->WriteBuffer(fx.instanceBuffer, 0u, {data, 85u * sizeof(Instance2D)}).IsOk());
        auto blocked = batcher.SubmitToDevice(g, noStall);
        NOVA_CHECK(ctx, blocked.Code() == ErrorCode::OutOfCapacity);
        // Chunk 0 segment in UploadRing MUST remain intact & uncorrupted!
        NOVA_CHECK(ctx, fx.device->GetUploadRing().InFlightCount() == 1u);
        NOVA_CHECK(ctx, fx.device->GetUploadRing().UsedBytes() == 85u * sizeof(Instance2D));
        const Span<const rhi::u8> ringBytes = fx.device->GetUploadRing().Bytes();
        Instance2D verifyFirst;
        std::memcpy(&verifyFirst, ringBytes.Data(), sizeof(Instance2D));
        NOVA_CHECK(ctx, UnpackColorR(verifyFirst.colorRGBA) == 0u && UnpackColorG(verifyFirst.colorRGBA) == 128u);

        // Flush the independent staging write, then retry the complete request.
        rhi::CommandEncoder drain;
        NOVA_CHECK(ctx, drain.Initialize(*fx.device.Get(), alloc.Context()).IsOk());
        auto finished = drain.Finish();
        NOVA_CHECK(ctx, finished && fx.device->Submit(finished.Value()).IsOk());
        NOVA_CHECK(ctx, fx.device->WaitIdle().IsOk());
        (void)fx.device->GetUploadRing().CollectCompleted(fx.device->LastSubmittedToken());
        auto retry = batcher.SubmitToDevice(g, scfg);
        NOVA_CHECK(ctx, retry && retry.Value().chunksSubmitted == 3u && fx.device->Stats().drawCalls == 6u);
    }
    NOVA_CHECK(ctx, alloc.ActiveBlocks() == 0u);
}

// ---- BATCH-07: Break diagnostics histogram & Unavailable metrics -----------
void TestBatch07DiagnosticsAndUnavailableMetrics(TestContext& ctx) {
    TestAllocator alloc;
    {
        Graphics2D g;
        Batcher2D batcher;
        NOVA_CHECK(ctx, g.Initialize(alloc.Context(), 32u, 32u, 32u).IsOk());
        NOVA_CHECK(ctx, batcher.Initialize(alloc.Context(), 32u, 32u, 32u).IsOk());

        const rhi::RenderPipelineHandle p1 = rhi::MakeHandle<rhi::RenderPipelineTag>(1u, 1u, 1u);
        const rhi::TextureHandle t1 = rhi::MakeHandle<rhi::TextureTag>(1u, 1u, 1u);
        g.SetDefaultPipelines(p1, p1);

        DrawSubmitOptions o1;
        o1.materialBindingId = 1u;
        NOVA_CHECK(ctx, g.DrawImage(t1, Rect2(Vec2(0.0f, 0.0f), Vec2(1.0f, 1.0f)),
                                    Rect2(Vec2(0.0f, 0.0f), Vec2(10.0f, 10.0f)), 0.0f, 0.0f, 0xFFFFFFFFu, o1)
                            .IsOk());
        // Simultaneous material + blend change: primary = Material, diffMask has BOTH Material & Blend!
        DrawSubmitOptions o2 = o1;
        o2.materialBindingId = 2u;
        o2.blendMode = static_cast<uint8_t>(BlendMode2D::Additive);
        NOVA_CHECK(ctx, g.DrawImage(t1, Rect2(Vec2(0.0f, 0.0f), Vec2(1.0f, 1.0f)),
                                    Rect2(Vec2(10.0f, 0.0f), Vec2(10.0f, 10.0f)), 0.0f, 0.0f, 0xFFFFFFFFu, o2)
                            .IsOk());

        // Compile WITHOUT a clock -> timing metrics MUST be Unavailable (never faked as 0!).
        NOVA_CHECK(ctx, batcher.Compile(g, BatcherConfig{}, ClockSource{}).IsOk());
        const BatchStats& st = batcher.Stats();
        NOVA_CHECK(ctx, st.drawCalls == 2u && st.instanceCount == 2u);
        NOVA_CHECK(ctx, st.BreakCount(BatchBreakReason::FirstBatch) == 1u);
        NOVA_CHECK(ctx, st.BreakCount(BatchBreakReason::Material) == 1u);
        NOVA_CHECK(ctx, batcher.BreakRecords().Size() == 2u);
        const uint32_t mask = batcher.BreakRecords()[1].stateDiffMask;
        NOVA_CHECK(ctx, (mask & BatchBreakBit(BatchBreakReason::Material)) != 0u);
        NOVA_CHECK(ctx, (mask & BatchBreakBit(BatchBreakReason::Blend)) != 0u);
        NOVA_CHECK(ctx, st.sortTimeNs.IsUnavailable());
        NOVA_CHECK(ctx, st.batchTimeNs.IsUnavailable());
        NOVA_CHECK(ctx, st.gpuTimeNs.IsUnavailable());
        NOVA_CHECK(ctx, st.vramBytes.IsUnavailable());
    }
    NOVA_CHECK(ctx, alloc.ActiveBlocks() == 0u);
}

// ---- BATCH-08: DebugDraw2D wireframe overlay & disable purge ---------------
void TestBatch08DebugDrawOverlayAndDisable(TestContext& ctx) {
    TestAllocator alloc;
    {
        NullRendererFixture fx;
        NOVA_CHECK(ctx, fx.Create(alloc.Context()));
        if (!fx.device) return;
        const rhi::TextureHandle whiteTex = fx.MakeSampledTexture(4u, 4u);

        Graphics2D g;
        Batcher2D batcher;
        DebugDraw2D dbg;
        NOVA_CHECK(ctx, g.Initialize(alloc.Context(), 32u, 128u, 256u).IsOk());
        NOVA_CHECK(ctx, batcher.Initialize(alloc.Context(), 32u, 128u, 256u).IsOk());
        NOVA_CHECK(ctx, dbg.Initialize(alloc.Context(), 64u, 128u).IsOk());
        g.SetDefaultPipelines(fx.instancedPipeline, fx.meshPipeline);
        g.SetDefaultSampler(fx.sampler);

        // Gameplay draws on WorldCanvas (order 0) and ScreenCanvas (order 100).
        g.SetActiveCanvas(1u, 0, 1u, 1u);
        NOVA_CHECK(ctx, g.DrawImage(whiteTex, Rect2(Vec2(0.0f, 0.0f), Vec2(1.0f, 1.0f)),
                                    Rect2(Vec2(0.0f, 0.0f), Vec2(32.0f, 32.0f)), 0.0f, 0.0f, 0xFFFFFFFFu)
                            .IsOk());
        g.SetActiveCanvas(2u, 100, 2u, 1u);
        NOVA_CHECK(ctx, g.DrawImage(whiteTex, Rect2(Vec2(0.0f, 0.0f), Vec2(1.0f, 1.0f)),
                                    Rect2(Vec2(10.0f, 10.0f), Vec2(64.0f, 16.0f)), 0.0f, 0.0f, 0xFFFFFFFFu)
                            .IsOk());

        // Enabled debug overlay: 1 line (2v/2i) + 1 box (4v/8i) + 1 circle 12 segs (12v/24i) = 18v / 34i.
        NOVA_CHECK(ctx, dbg.DrawLine(Vec2(0.0f, 0.0f), Vec2(100.0f, 100.0f), 0xFF00FF00u).IsOk());
        NOVA_CHECK(ctx, dbg.DrawBox(Rect2(Vec2(10.0f, 10.0f), Vec2(50.0f, 30.0f)), 0xFFFF0000u).IsOk());
        NOVA_CHECK(ctx, dbg.DrawCircle(Vec2(50.0f, 50.0f), 20.0f, 0xFF0000FFu, 12u).IsOk());
        NOVA_CHECK(ctx, dbg.VertexCount() == 18u && dbg.IndexCount() == 34u && dbg.SegmentCount() == 17u);

        auto flushed = dbg.FlushToGraphics(g, 99u, fx.debugLinePipeline, whiteTex, fx.sampler);
        NOVA_CHECK(ctx, flushed.IsOk() && flushed.Value() == 17u);
        NOVA_CHECK(ctx, batcher.Compile(g, BatcherConfig{}).IsOk());
        NOVA_CHECK(ctx, batcher.Batches().Size() == 3u);
        // Gameplay canvases come strictly before debug overlay canvas (0, 100, 10000).
        NOVA_CHECK(ctx, batcher.Batches()[0].canvasOrder == 0);
        NOVA_CHECK(ctx, batcher.Batches()[1].canvasOrder == 100);
        NOVA_CHECK(ctx, batcher.Batches()[2].canvasOrder == kDebugOverlayDefaultOrder);
        NOVA_CHECK(ctx, batcher.Batches()[2].key.pipeline == fx.debugLinePipeline);

        // Submit enabled debug overlay through NullDevice cleanly.
        NOVA_CHECK(ctx, batcher.SubmitToDevice(g, fx.MakeSubmitConfig()).IsOk());

        // Disable debug draw -> purges all vertices immediately and emits ZERO residual vertices/batches!
        dbg.SetEnabled(false);
        NOVA_CHECK(ctx, dbg.VertexCount() == 0u && dbg.IndexCount() == 0u);
        NOVA_CHECK(ctx, dbg.DrawLine(Vec2(0.0f, 0.0f), Vec2(50.0f, 50.0f), 0xFFFFFFFFu).IsOk());
        NOVA_CHECK(ctx, dbg.DrawBox(Rect2(Vec2(0.0f, 0.0f), Vec2(10.0f, 10.0f)), 0xFFFFFFFFu).IsOk());
        NOVA_CHECK(ctx, dbg.DrawCircle(Vec2(0.0f, 0.0f), 10.0f, 0xFFFFFFFFu, 8u).IsOk());
        NOVA_CHECK(ctx, dbg.VertexCount() == 0u && dbg.IndexCount() == 0u);

        g.BeginFrame();
        g.SetActiveCanvas(1u, 0, 1u, 1u);
        NOVA_CHECK(ctx, g.DrawImage(whiteTex, Rect2(Vec2(0.0f, 0.0f), Vec2(1.0f, 1.0f)),
                                    Rect2(Vec2(0.0f, 0.0f), Vec2(32.0f, 32.0f)), 0.0f, 0.0f, 0xFFFFFFFFu)
                            .IsOk());
        auto flushedOff = dbg.FlushToGraphics(g, 99u, fx.debugLinePipeline, whiteTex, fx.sampler);
        NOVA_CHECK(ctx, flushedOff.IsOk() && flushedOff.Value() == 0u);
        NOVA_CHECK(ctx, batcher.Compile(g, BatcherConfig{}).IsOk());
        NOVA_CHECK(ctx, batcher.Batches().Size() == 1u && batcher.Stats().vertexCount == 0u);
    }
    NOVA_CHECK(ctx, alloc.ActiveBlocks() == 0u);
}

// ---- BATCH-09: 4-tier benchmark (1K, 10K, 20K, 50K) & overload tail sample -
void TestBatch09FourTierBenchmarkAndTailSample(TestContext& ctx) {
    TestAllocator alloc;
    // Count renderer attempts independently of Graphics2D and NullDevice. The
    // batcher's allocator is also used by CommandEncoder and FinishInto.
    TestAllocator rendererAlloc;
    {
        constexpr uint32_t kRingBytes = 2u * 1024u * 1024u; // 2 MiB bounded ring
        NullRendererFixture fx;
        NOVA_CHECK(ctx, fx.Create(alloc.Context(), kRingBytes, kRingBytes, 64u * 1024u));
        if (!fx.device) return;

        rhi::TextureHandle textures[10];
        for (int t = 0; t < 10; ++t) {
            textures[t] = fx.MakeSampledTexture(256u, 256u);
            NOVA_CHECK(ctx, textures[t].IsValid());
        }

        Graphics2D g;
        Batcher2D batcher;
        NOVA_CHECK(ctx, g.Initialize(alloc.Context(), 50000u, 64u, 64u).IsOk());
        NOVA_CHECK(ctx, batcher.Initialize(rendererAlloc.Context(), 50000u, 64u, 64u).IsOk());
        g.SetDefaultPipelines(fx.instancedPipeline, fx.meshPipeline);
        g.SetDefaultSampler(fx.sampler);

        const uint32_t tiers[] = {1000u, 10000u, 20000u, 50000u, 20000u};
        const ClockSource clk = HostClock();

        for (int ti = 0; ti < 5; ++ti) {
            const uint32_t count = tiers[ti];
            const bool stress = ti == 4; // K+1 textures with K=8
            const char* suffix = stress ? "_kplus1" : "";
            TailFrameSample worstTail{};

            // Run 3 frames per tier to exercise steady-state reuse and capture tail-frame sample.
            for (uint32_t frame = 0u; frame < 3u; ++frame) {
                const uint64_t t0 = clk.NowNs();
                g.BeginFrame();
                g.SetActiveCanvas(1u, 0, 1u, 1u);

                DrawItem2D proto;
                proto.batchKey.pipeline = fx.instancedPipeline;
                proto.batchKey.sampler = fx.sampler;
                proto.batchKey.canvasId = 1u;
                proto.batchKey.viewportId = 1u;
                proto.canvasOrder = 0;
                proto.canvasCreateOrder = 1u;

                for (uint32_t i = 0; i < count; ++i) {
                    proto.sourceTexture = textures[stress ? i % 9u : 0u];
                    proto.stableOrder = static_cast<uint64_t>(i + 1u);
                    proto.entityStableId = static_cast<uint64_t>(i + 1u);
                    Instance2D inst;
                    inst.x = static_cast<float>(8u + (i * 7u + frame) % 1264u);
                    inst.y = static_cast<float>(8u + (i * 13u + frame) % 704u);
                    inst.sx = 16.0f;
                    inst.sy = 16.0f;
                    inst.colorRGBA = 0xFFFFFFFFu;
                    inst.packedFlags = PackInstanceFlags(0u, ShapeType2D::Sprite, 0u, 0u);
                    NOVA_CHECK(ctx, g.AppendRawItem(proto, inst).IsOk());
                }
                const uint64_t t1 = clk.NowNs();
                const uint64_t extractNs = t1 >= t0 ? t1 - t0 : 0u;

                BatcherConfig bcfg;
                bcfg.maxTextureSlots = 8u;
                bcfg.uploadChunkBytes = kRingBytes;
                bcfg.extractTimeNs = OptionalMetric<uint64_t>::Available(extractNs);
                const uint64_t beforeCompile = rendererAlloc.Attempts();
                NOVA_CHECK(ctx, batcher.Compile(g, bcfg, clk).IsOk());
                const uint64_t beforeSubmit = rendererAlloc.Attempts();

                // Explicit synchronous fixture only: 50K crosses the 2 MiB ring.
                BatchSubmitConfig scfg = fx.MakeSubmitConfig(kRingBytes);
                scfg.allowStallReclaim = true;
                scfg.completeFinalSubmission = true;
                auto subRes = batcher.SubmitToDevice(g, scfg, clk);
                NOVA_CHECK(ctx, subRes.IsOk());

                const uint64_t tEnd = clk.NowNs();
                const uint64_t totalNs = tEnd >= t0 ? tEnd - t0 : 0u;
                const uint64_t batchAllocs = beforeSubmit - beforeCompile;
                const uint64_t encodeAllocs = rendererAlloc.Attempts() - beforeSubmit;
                const BatchStats& st = batcher.Stats();

                if (frame > 0u) {
                    NOVA_CHECK(ctx, batchAllocs == 0u && encodeAllocs == 0u);
                }
                NOVA_CHECK(ctx, rendererAlloc.Failures() == 0u);
                NOVA_CHECK(ctx, st.instanceCount == count);
                NOVA_CHECK(ctx, st.uploadBytes == static_cast<uint64_t>(count) * sizeof(Instance2D));
                NOVA_CHECK(ctx, st.gpuTimeNs.IsUnavailable());
                NOVA_CHECK(ctx, st.extractTimeNs.IsAvailable() && st.extractTimeNs.value == extractNs &&
                                    st.sortTimeNs.IsAvailable() && st.batchTimeNs.IsAvailable() && st.fillTimeNs.IsAvailable() &&
                                    st.encodeUploadTimeNs.IsAvailable());
                const uint32_t expectedChunks = count * sizeof(Instance2D) > kRingBytes ? 2u : 1u;
                const uint32_t expectedDraws = stress ? 2500u : expectedChunks;
                NOVA_CHECK(ctx, st.uploadChunkCount == expectedChunks && st.batchCount == expectedDraws);
                NOVA_CHECK(ctx, subRes && subRes.Value().drawCallsEncoded == expectedDraws);
                NOVA_CHECK(ctx, st.BreakCount(BatchBreakReason::FirstBatch) == 1u);
                NOVA_CHECK(ctx, st.BreakCount(BatchBreakReason::TextureSlotsFull) == (stress ? 2499u : 0u));
                NOVA_CHECK(ctx, st.BreakCount(BatchBreakReason::UploadChunk) == expectedChunks - 1u);

                const uint64_t totalCpuCopy = g.CpuCopyBytes() + st.cpuCopyBytes;
                if (frame == 0u || totalNs > worstTail.frameTimeNs.value) {
                    worstTail.frameIndex = frame;
                    worstTail.spriteCount = count;
                    worstTail.batchCount = st.batchCount;
                    worstTail.chunkCount = st.uploadChunkCount;
                    worstTail.uploadBytes = st.uploadBytes;
                    worstTail.cpuCopyBytes = totalCpuCopy;
                    worstTail.frameTimeNs = OptionalMetric<uint64_t>::Available(totalNs);
                    worstTail.overloaded = stress || st.uploadChunkCount > 1u;
                }

                printf("TIMING tier=%u%s frame=%u phase=%s extract_us=%.2f sort_us=%.2f batch_us=%.2f "
                       "fill_us=%.2f submit_us=%.2f total_us=%.2f encoder_allocs=%llu batcher_allocs=%llu "
                       "renderer_peak_bytes=%llu\n",
                       count, suffix, frame, frame == 0u ? "warmup" : "steady",
                       static_cast<double>(st.extractTimeNs.value) / 1000.0,
                       static_cast<double>(st.sortTimeNs.value) / 1000.0,
                       static_cast<double>(st.batchTimeNs.value) / 1000.0,
                       static_cast<double>(st.fillTimeNs.value) / 1000.0,
                       static_cast<double>(st.encodeUploadTimeNs.value) / 1000.0,
                       static_cast<double>(totalNs) / 1000.0, static_cast<unsigned long long>(encodeAllocs),
                       static_cast<unsigned long long>(batchAllocs), static_cast<unsigned long long>(rendererAlloc.PeakBytes()));
            }

            NOVA_CHECK(ctx, worstTail.frameTimeNs.IsAvailable() && (!stress || worstTail.overloaded));
            printf("BENCH_FUNC tier=%u%s batches=%u chunks=%u upload_bytes=%llu cpu_copy_bytes=%llu overloaded=%u",
                   count, suffix, worstTail.batchCount, worstTail.chunkCount,
                   static_cast<unsigned long long>(worstTail.uploadBytes),
                   static_cast<unsigned long long>(worstTail.cpuCopyBytes), worstTail.overloaded ? 1u : 0u);
            uint32_t breaks = 0u;
            for (size_t i = 0; i < static_cast<size_t>(BatchBreakReason::Count); ++i) {
                const auto reason = static_cast<BatchBreakReason>(i);
                const uint32_t n = batcher.Stats().BreakCount(reason);
                if (n > 0u) {
                    printf(" %s=%u", BatchBreakReasonName(reason), n);
                    breaks += n;
                }
            }
            printf("\n");
            NOVA_CHECK(ctx, breaks == worstTail.batchCount);
            printf("TIMING tier=%u%s tail_frame_us=%.2f\n", count, suffix,
                   static_cast<double>(worstTail.frameTimeNs.value) / 1000.0);
        }
    }
    NOVA_CHECK(ctx, rendererAlloc.ActiveBlocks() == 0u);
    NOVA_CHECK(ctx, alloc.ActiveBlocks() == 0u);
}

#include "frame_cases.inl"
#include "g09_cases.inl"
#include "graph_cases.inl"

[[nodiscard]] float FloatFromBits(uint32_t bits) noexcept {
    float out = 0.0f;
    std::memcpy(&out, &bits, sizeof(float));
    return out;
}

// ---- SORT-01: Deterministic quantized Y-sort keys & SortingGroup2D tie-break ----
void TestSort01QuantizedYSortAndTieBreaking(TestContext& ctx) {
    TestAllocator alloc;
    {
        constexpr uint32_t kMax24 = (uint32_t{1u} << kDefaultYSortQuantizationBits) - 1u;
        const float qNaN = FloatFromBits(0x7FC00000u);
        const float posInf = FloatFromBits(0x7F800000u);
        const float negInf = FloatFromBits(0xFF800000u);
        const float negZero = FloatFromBits(0x80000000u);

        // 1. Fail-closed validation: NaN / Inf / minY >= maxY / invalid quantizationBits.
        NOVA_CHECK(ctx, ComputeYSortKey(qNaN, -100.0f, 100.0f, false).Code() == ErrorCode::InvalidArgument);
        NOVA_CHECK(ctx, ComputeYSortKey(posInf, -100.0f, 100.0f, false).Code() == ErrorCode::InvalidArgument);
        NOVA_CHECK(ctx, ComputeYSortKey(negInf, -100.0f, 100.0f, false).Code() == ErrorCode::InvalidArgument);
        NOVA_CHECK(ctx, ComputeYSortKey(0.0f, qNaN, 100.0f, false).Code() == ErrorCode::InvalidArgument);
        NOVA_CHECK(ctx, ComputeYSortKey(0.0f, -100.0f, qNaN, false).Code() == ErrorCode::InvalidArgument);
        NOVA_CHECK(ctx, ComputeYSortKey(0.0f, negInf, 100.0f, false).Code() == ErrorCode::InvalidArgument);
        NOVA_CHECK(ctx, ComputeYSortKey(0.0f, -100.0f, posInf, false).Code() == ErrorCode::InvalidArgument);
        NOVA_CHECK(ctx, ComputeYSortKey(0.0f, 10.0f, 10.0f, false).Code() == ErrorCode::InvalidArgument);
        NOVA_CHECK(ctx, ComputeYSortKey(0.0f, negZero, 0.0f, false).Code() == ErrorCode::InvalidArgument);
        NOVA_CHECK(ctx, ComputeYSortKey(0.0f, 50.0f, -50.0f, false).Code() == ErrorCode::InvalidArgument);
        NOVA_CHECK(ctx, ComputeYSortKey(0.0f, 50.0f, -50.0f, true).Code() == ErrorCode::InvalidArgument);
        NOVA_CHECK(ctx, ComputeQuantizedSortKey(0.0f, -10.0f, 10.0f, 0u, false).Code() == ErrorCode::InvalidArgument);
        NOVA_CHECK(ctx, ComputeQuantizedSortKey(0.0f, -10.0f, 10.0f, 33u, false).Code() == ErrorCode::InvalidArgument);

        // 2. Boundary clamping, -0.0f/+0.0f invariance, monotonicity, and exact inversion symmetry.
        const float samples[] = {-1200.0f, -500.0f, -499.5f, -125.25f, -1.0f, negZero,
                                 0.0f,     1.0f,    125.25f, 499.5f,   500.0f, 9999.0f};
        constexpr size_t kSampleCount = sizeof(samples) / sizeof(samples[0]);
        uint32_t prevNorm = 0u;
        uint32_t prevInv = kMax24;
        for (size_t i = 0u; i < kSampleCount; ++i) {
            const auto rNorm = ComputeYSortKey(samples[i], -500.0f, 500.0f, false);
            const auto rInv = ComputeYSortKey(samples[i], -500.0f, 500.0f, true);
            NOVA_CHECK(ctx, rNorm.IsOk() && rInv.IsOk());
            if (rNorm.IsOk() && rInv.IsOk()) {
                NOVA_CHECK(ctx, rNorm.Value() <= kMax24 && rInv.Value() <= kMax24);
                NOVA_CHECK(ctx, rNorm.Value() + rInv.Value() == kMax24); // Exact inversion involution!
                if (i > 0u) {
                    NOVA_CHECK(ctx, prevNorm <= rNorm.Value());
                    NOVA_CHECK(ctx, prevInv >= rInv.Value());
                }
                prevNorm = rNorm.Value();
                prevInv = rInv.Value();
            }
        }
        NOVA_CHECK(ctx, ComputeYSortKey(-1200.0f, -500.0f, 500.0f, false).Value() == 0u);
        NOVA_CHECK(ctx, ComputeYSortKey(-500.0f, -500.0f, 500.0f, false).Value() == 0u);
        NOVA_CHECK(ctx, ComputeYSortKey(500.0f, -500.0f, 500.0f, false).Value() == kMax24);
        NOVA_CHECK(ctx, ComputeYSortKey(9999.0f, -500.0f, 500.0f, false).Value() == kMax24);
        NOVA_CHECK(ctx, ComputeYSortKey(-500.0f, -500.0f, 500.0f, true).Value() == kMax24);
        NOVA_CHECK(ctx, ComputeYSortKey(500.0f, -500.0f, 500.0f, true).Value() == 0u);
        NOVA_CHECK(ctx, ComputeYSortKey(negZero, -500.0f, 500.0f, false).Value() ==
                            ComputeYSortKey(0.0f, -500.0f, 500.0f, false).Value());
        NOVA_CHECK(ctx, ComputeYSortKey(-10.0f, -500.0f, 500.0f, false).Value() <
                            ComputeYSortKey(10.0f, -500.0f, 500.0f, false).Value());
        NOVA_CHECK(ctx, ComputeYSortKey(-10.0f, -500.0f, 500.0f, true).Value() >
                            ComputeYSortKey(10.0f, -500.0f, 500.0f, true).Value());

        // 3. Configurable quantization bit widths (1, 8, 16, 24, 32 bits).
        const uint32_t bitWidths[5] = {1u, 8u, 16u, 24u, 32u};
        for (uint32_t bits : bitWidths) {
            const uint32_t maxK = (bits == 32u) ? UINT32_MAX : ((uint32_t{1u} << bits) - 1u);
            const auto lo = ComputeQuantizedSortKey(-100.0f, -100.0f, 100.0f, bits, false);
            const auto hi = ComputeQuantizedSortKey(100.0f, -100.0f, 100.0f, bits, false);
            const auto mid = ComputeQuantizedSortKey(0.0f, -100.0f, 100.0f, bits, false);
            const auto midInv = ComputeQuantizedSortKey(0.0f, -100.0f, 100.0f, bits, true);
            NOVA_CHECK(ctx, lo.IsOk() && lo.Value() == 0u);
            NOVA_CHECK(ctx, hi.IsOk() && hi.Value() == maxK);
            NOVA_CHECK(ctx, mid.IsOk() && midInv.IsOk() && (mid.Value() + midInv.Value() == maxK));
        }

        // 4. ComposedSortKey2D signed int16 layer/order roundtrip & deterministic tie-breaking.
        const int16_t layers[5] = {static_cast<int16_t>(-32768), static_cast<int16_t>(-1), 0, 1, 32767};
        for (int i = 0; i < 5; ++i) {
            const ComposedSortKey2D k = ComposeSortingGroupKey(layers[i], layers[4 - i], 0x123456u, 77u, 3u, 9u);
            NOVA_CHECK(ctx, k.SortingLayer() == layers[i]);
            NOVA_CHECK(ctx, k.OrderInLayer() == layers[4 - i]);
            NOVA_CHECK(ctx, k.QuantizedKey() == 0x123456u);
            NOVA_CHECK(ctx, k.tieBreaker == (SourceOrderKey2D{77u, 3u, 9u}));
            if (i > 0) {
                const ComposedSortKey2D prev =
                    ComposeSortingGroupKey(layers[i - 1], 32767, UINT32_MAX, UINT64_MAX, UINT32_MAX, UINT32_MAX);
                NOVA_CHECK(ctx, prev < k);
            }
        }

        // Equal layer/order/worldY -> tie-broken strictly by SourceOrderKey2D (creation, local, part).
        const auto kEqualA = ComposeYSortKey(2, -5, 42.25f, -100.0f, 100.0f, false, SourceOrderKey2D{10u, 0u, 0u});
        const auto kEqualB = ComposeYSortKey(2, -5, 42.25f, -100.0f, 100.0f, false, SourceOrderKey2D{10u, 1u, 0u});
        const auto kEqualC = ComposeYSortKey(2, -5, 42.25f, -100.0f, 100.0f, false, SourceOrderKey2D{10u, 1u, 2u});
        const auto kEqualD = ComposeYSortKey(2, -5, 42.25f, -100.0f, 100.0f, false, SourceOrderKey2D{11u, 0u, 0u});
        NOVA_CHECK(ctx, kEqualA.IsOk() && kEqualB.IsOk() && kEqualC.IsOk() && kEqualD.IsOk());
        NOVA_CHECK(ctx, kEqualA.Value().primaryKey == kEqualB.Value().primaryKey &&
                            kEqualB.Value().primaryKey == kEqualC.Value().primaryKey &&
                            kEqualC.Value().primaryKey == kEqualD.Value().primaryKey);
        NOVA_CHECK(ctx, kEqualA.Value() < kEqualB.Value() && kEqualB.Value() < kEqualC.Value() &&
                            kEqualC.Value() < kEqualD.Value());

        // Direct group & leaf composition helpers reject NaN fail-closed.
        SortingGroupNode2D badGrp{};
        badGrp.anchorPos = Vec2(0.0f, qNaN);
        NOVA_CHECK(ctx, ComposeSortingGroupYSortKey(badGrp, -100.0f, 100.0f, false).Code() ==
                            ErrorCode::InvalidArgument);
        SortingLeafItem2D badLeaf{};
        badLeaf.anchorPos = Vec2(0.0f, posInf);
        NOVA_CHECK(ctx, ComposeSortingLeafYSortKey(badLeaf, -100.0f, 100.0f, false).Code() ==
                            ErrorCode::InvalidArgument);

        // 5. End-to-end SortingDomain2D::BuildPlan (QuantizedYSort) + permutation invariance + Batcher2D::CompileOrdered.
        SortingDomain2D domain;
        NOVA_CHECK(ctx, domain.Initialize(alloc.Context(), 16u, 32u).IsOk());

        // Invalid domain range rejected fail-closed.
        SortingDomainDesc2D badDesc{};
        badDesc.rootSortMode = SortingMode2D::QuantizedYSort;
        badDesc.rootYSortRange = YSortRange2D{100.0f, 100.0f, 24u, false};
        NOVA_CHECK(ctx, domain.BuildPlan(badDesc, {}, {}).Code() == ErrorCode::InvalidArgument);

        // Build 5 leaves in a QuantizedYSort group:
        //   item 0: layer 0, order 0, y=50.0,  creation=1
        //   item 1: layer 0, order 0, y=50.0,  creation=2  (same Y as 0 -> tie-break by creationOrder!)
        //   item 2: layer 0, order 0, y=-20.0, creation=3  (smaller Y)
        //   item 3: layer 0, order 0, y=120.0, creation=4  (larger Y)
        //   item 4: layer -1, order 10, y=999.0, creation=5 (lower sortingLayer always comes first!)
        SortingGroupNode2D grp{};
        grp.groupId = 1u;
        grp.parentGroupId = 0u;
        grp.childSortMode = SortingMode2D::QuantizedYSort;
        grp.childYSortRange = YSortRange2D{-100.0f, 200.0f, 16u, false};
        grp.sourceOrder = SourceOrderKey2D{100u, 0u, 0u};

        SortingLeafItem2D baseLeaves[5];
        const int16_t leafLayers[5] = {0, 0, 0, 0, -1};
        const int16_t leafOrders[5] = {0, 0, 0, 0, 10};
        const float leafYs[5] = {50.0f, 50.0f, -20.0f, 120.0f, 999.0f};
        for (uint32_t i = 0u; i < 5u; ++i) {
            baseLeaves[i].itemIndex = i;
            baseLeaves[i].parentGroupId = 1u;
            baseLeaves[i].sortingLayer = leafLayers[i];
            baseLeaves[i].orderInLayer = leafOrders[i];
            baseLeaves[i].anchorPos = Vec2(0.0f, leafYs[i]);
            baseLeaves[i].sourceOrder = SourceOrderKey2D{static_cast<uint64_t>(i + 1u), 0u, 0u};
        }

        // Submit in scrambled order -> non-inverted expected order: [4 (layer -1), 2 (y=-20), 0 (y=50,c=1), 1 (y=50,c=2), 3 (y=120)].
        SortingDomainDesc2D desc{};
        desc.rootSortMode = SortingMode2D::NormalPainterOrder;
        const uint32_t expectedNorm[5] = {4u, 2u, 0u, 1u, 3u};
        const size_t permA[5] = {3u, 1u, 4u, 0u, 2u};
        const size_t permB[5] = {1u, 0u, 2u, 4u, 3u};
        uint64_t hashA = 0u;
        for (int p = 0; p < 2; ++p) {
            SortingLeafItem2D permuted[5];
            for (size_t i = 0u; i < 5u; ++i) {
                permuted[i] = baseLeaves[p == 0 ? permA[i] : permB[i]];
            }
            NOVA_CHECK(ctx, domain.BuildPlan(desc, {&grp, 1u}, {permuted, 5u}).IsOk());
            NOVA_CHECK(ctx, domain.Entries().Size() == 5u);
            for (size_t i = 0u; i < 5u; ++i) {
                NOVA_CHECK(ctx, domain.Entries()[i].itemIndex == expectedNorm[i]);
            }
            // Equal-Y items 0 & 1 share identical quantizedSortKey while strictly preserving creationOrder 1 < 2.
            NOVA_CHECK(ctx, domain.Entries()[2].quantizedSortKey == domain.Entries()[3].quantizedSortKey);
            NOVA_CHECK(ctx, domain.Entries()[1].quantizedSortKey < domain.Entries()[2].quantizedSortKey);
            NOVA_CHECK(ctx, domain.Entries()[3].quantizedSortKey < domain.Entries()[4].quantizedSortKey);
            if (p == 0) {
                hashA = domain.OrderHash();
            } else {
                NOVA_CHECK(ctx, domain.OrderHash() == hashA);
            }
        }

        // Inverted Y-sort: larger Y first, while layer -1 STILL first and equal-Y tie-break STILL 0 before 1!
        grp.childYSortRange.invertY = true;
        const uint32_t expectedInv[5] = {4u, 3u, 0u, 1u, 2u};
        SortingLeafItem2D scrambledInv[5] = {baseLeaves[1], baseLeaves[2], baseLeaves[0], baseLeaves[4], baseLeaves[3]};
        NOVA_CHECK(ctx, domain.BuildPlan(desc, {&grp, 1u}, {scrambledInv, 5u}).IsOk());
        NOVA_CHECK(ctx, domain.Entries().Size() == 5u);
        for (size_t i = 0u; i < 5u; ++i) {
            NOVA_CHECK(ctx, domain.Entries()[i].itemIndex == expectedInv[i]);
        }

        // Leaf with NaN anchorPos.y in QuantizedYSort group is rejected fail-closed.
        scrambledInv[2].anchorPos.y = qNaN;
        NOVA_CHECK(ctx, domain.BuildPlan(desc, {&grp, 1u}, {scrambledInv, 5u}).Code() == ErrorCode::InvalidArgument);

        // CompileOrdered consumes the valid QuantizedYSort plan cleanly into 1 merged batch.
        scrambledInv[2].anchorPos.y = baseLeaves[0].anchorPos.y;
        NOVA_CHECK(ctx, domain.BuildPlan(desc, {&grp, 1u}, {scrambledInv, 5u}).IsOk());

        Graphics2D g;
        Batcher2D batcher;
        NOVA_CHECK(ctx, g.Initialize(alloc.Context(), 16u, 32u, 32u).IsOk());
        NOVA_CHECK(ctx, batcher.Initialize(alloc.Context(), 16u, 32u, 32u).IsOk());
        const rhi::RenderPipelineHandle pipe = rhi::MakeHandle<rhi::RenderPipelineTag>(1u, 1u, 1u);
        const rhi::TextureHandle tex = rhi::MakeHandle<rhi::TextureTag>(1u, 1u, 1u);
        g.SetDefaultPipelines(pipe, pipe);
        for (uint32_t i = 0u; i < 5u; ++i) {
            DrawItem2D item{};
            item.batchKey.pipeline = pipe;
            item.batchKey.canvasId = 1u;
            item.batchKey.viewportId = 1u;
            item.batchKey.sortingGroupId = 1u;
            item.sortingLayer = leafLayers[i];
            item.zIndex = leafOrders[i];
            item.sourceTexture = tex;
            item.stableOrder = static_cast<uint64_t>(i + 1u);
            Instance2D inst{};
            inst.x = static_cast<float>(i);
            inst.y = leafYs[i];
            NOVA_CHECK(ctx, g.AppendRawItem(item, inst).IsOk());
        }
        NOVA_CHECK(ctx, batcher.CompileOrdered(g, domain.View(), BatcherConfig{}).IsOk());
        NOVA_CHECK(ctx, batcher.UploadInstances().Size() == 5u);
        for (size_t i = 0u; i < 5u; ++i) {
            NOVA_CHECK(ctx, batcher.UploadInstances()[i].x == static_cast<float>(expectedInv[i]));
        }
        // Layer -1 (item 4) vs layer 0 (items 3, 0, 1, 2) -> 2 batches (1 GroupBoundary break, 3 merged draw calls).
        const BatchBreakStats& bs = batcher.BreakStats();
        NOVA_CHECK(ctx, bs.totalBatches == 2u && bs.breaksByOther == 1u && bs.mergedDrawCalls == 3u &&
                            bs.TotalBreaks() == 1u);
    }
    NOVA_CHECK(ctx, alloc.ActiveBlocks() == 0u);
}

// ---- BATCH-10: Structured BatchBreakStats attribution for every break reason ----
void TestBatch10StructuredBreakStatsTelemetry(TestContext& ctx) {
    TestAllocator alloc;
    TestAllocator batcherAlloc;
    {
        auto verifyInvariants = [&ctx](const Batcher2D& batcher) {
            const BatchBreakStats& bs = batcher.BreakStats();
            const BatchBreakStats projected = SummarizeBatchBreakStats(batcher.Stats());
            NOVA_CHECK(ctx, bs.totalBatches == batcher.Batches().Size());
            NOVA_CHECK(ctx, bs.totalBatches == projected.totalBatches);
            NOVA_CHECK(ctx, bs.breaksByPipeline == projected.breaksByPipeline);
            NOVA_CHECK(ctx, bs.breaksByTexture == projected.breaksByTexture);
            NOVA_CHECK(ctx, bs.breaksByBlend == projected.breaksByBlend);
            NOVA_CHECK(ctx, bs.breaksByScissorClip == projected.breaksByScissorClip);
            NOVA_CHECK(ctx, bs.breaksByMaterialParams == projected.breaksByMaterialParams);
            NOVA_CHECK(ctx, bs.breaksByCapacity == projected.breaksByCapacity);
            NOVA_CHECK(ctx, bs.breaksByOther == projected.breaksByOther);
            NOVA_CHECK(ctx, bs.mergedDrawCalls == projected.mergedDrawCalls);
            const uint32_t expectedBreaks = bs.totalBatches > 0u ? (bs.totalBatches - 1u) : 0u;
            NOVA_CHECK(ctx, bs.TotalBreaks() == expectedBreaks);
            NOVA_CHECK(ctx, bs.totalBatches + bs.mergedDrawCalls == batcher.Stats().submittedItems);
        };

        Graphics2D g;
        Batcher2D batcher;
        NOVA_CHECK(ctx, g.Initialize(alloc.Context(), 64u, 128u, 256u).IsOk());
        NOVA_CHECK(ctx, batcher.Initialize(batcherAlloc.Context(), 64u, 128u, 256u).IsOk());

        const rhi::RenderPipelineHandle p1 = rhi::MakeHandle<rhi::RenderPipelineTag>(1u, 1u, 1u);
        const rhi::RenderPipelineHandle p2 = rhi::MakeHandle<rhi::RenderPipelineTag>(1u, 2u, 1u);
        const rhi::RenderPipelineHandle pMesh = rhi::MakeHandle<rhi::RenderPipelineTag>(1u, 3u, 1u);
        const rhi::TextureHandle texA = rhi::MakeHandle<rhi::TextureTag>(1u, 10u, 1u);
        const rhi::TextureHandle texB = rhi::MakeHandle<rhi::TextureTag>(1u, 11u, 1u);
        const rhi::TextureHandle texC = rhi::MakeHandle<rhi::TextureTag>(1u, 12u, 1u);
        const rhi::SamplerHandle samp1 = rhi::MakeHandle<rhi::SamplerTag>(1u, 1u, 1u);
        const rhi::SamplerHandle samp2 = rhi::MakeHandle<rhi::SamplerTag>(1u, 2u, 1u);
        g.SetDefaultPipelines(p1, pMesh);
        g.SetDefaultSampler(samp1);

        // 1. Empty frame -> all zeros.
        NOVA_CHECK(ctx, batcher.Compile(g, BatcherConfig{}).IsOk());
        verifyInvariants(batcher);
        NOVA_CHECK(ctx, batcher.BreakStats().totalBatches == 0u && batcher.BreakStats().TotalBreaks() == 0u &&
                            batcher.BreakStats().mergedDrawCalls == 0u);

        // 2. Pure merge frame -> 6 items -> 1 batch, 0 breaks, 5 merged draw calls.
        for (int i = 0; i < 6; ++i) {
            NOVA_CHECK(ctx, g.DrawImage(texA, Rect2(Vec2(0.0f, 0.0f), Vec2(1.0f, 1.0f)),
                                        Rect2(Vec2(static_cast<float>(i * 16), 0.0f), Vec2(16.0f, 16.0f)), 0.0f, 0.0f,
                                        0xFFFFFFFFu)
                                .IsOk());
        }
        NOVA_CHECK(ctx, batcher.Compile(g, BatcherConfig{}).IsOk());
        verifyInvariants(batcher);
        NOVA_CHECK(ctx, batcher.BreakStats().totalBatches == 1u && batcher.BreakStats().TotalBreaks() == 0u &&
                            batcher.BreakStats().mergedDrawCalls == 5u);

        // 3. Combined state-break attribution covering Pipeline, Texture (slots full + sampler),
        //    Blend, ScissorClip (clip + mask), and MaterialParams (materialBindingId + paramPageId).
        MaterialParamPagePool2D paramPool;
        NOVA_CHECK(ctx, paramPool.Initialize(alloc.Context(), 4u).IsOk());
        MaterialParamPageDesc2D pageDesc{};
        pageDesc.deviceEpoch = 1u;
        pageDesc.widthTexels = 2u;
        pageDesc.heightRows = 8u;
        pageDesc.texture = texA;
        const auto page1 = paramPool.CreatePage(pageDesc);
        const auto page2 = paramPool.CreatePage(pageDesc);
        NOVA_CHECK(ctx, page1.IsOk() && page2.IsOk());
        NOVA_CHECK(ctx, paramPool.BeginCandidateFrame(1u, 0u).IsOk());
        const uint8_t rowData[32] = {};
        const auto row1 = paramPool.ReserveRowOnPage(page1.Value(), {rowData, 32u});
        const auto row2 = paramPool.ReserveRowOnPage(page2.Value(), {rowData, 32u});
        NOVA_CHECK(ctx, row1.IsOk() && row2.IsOk());
        NOVA_CHECK(ctx, paramPool.CommitCandidateFrame().IsOk());

        g.BeginFrame();
        uint64_t seq = 1u;
        auto pushQuad = [&](const DrawItem2D& tpl) {
            DrawItem2D item = tpl;
            item.stableOrder = seq++;
            item.entityStableId = item.stableOrder;
            Instance2D inst{};
            inst.x = static_cast<float>(item.stableOrder);
            inst.sx = 8.0f;
            inst.sy = 8.0f;
            NOVA_CHECK(ctx, g.AppendRawItem(item, inst).IsOk());
        };

        DrawItem2D cur{};
        cur.batchKey.pipeline = p1;
        cur.batchKey.sampler = samp1;
        cur.batchKey.blendMode = static_cast<uint8_t>(BlendMode2D::Alpha);
        cur.batchKey.materialBindingId = 1u;
        cur.batchKey.canvasId = 1u;
        cur.batchKey.viewportId = 1u;
        cur.sourceTexture = texA;

        // Batch 0: 3 merged quads (texA, texA, texB within K=2) -> 2 merged draw calls.
        pushQuad(cur);
        pushQuad(cur);
        cur.sourceTexture = texB;
        pushQuad(cur);

        // Break -> TextureSlotsFull (texC exceeds K=2): breaksByTexture = 1.
        cur.sourceTexture = texC;
        pushQuad(cur);

        // Break -> Sampler (samp2): breaksByTexture = 2.
        cur.batchKey.sampler = samp2;
        pushQuad(cur);

        // Break -> Pipeline (p2) + 1 merged quad: breaksByPipeline = 1, merged += 1.
        cur.batchKey.pipeline = p2;
        pushQuad(cur);
        pushQuad(cur);

        // Break -> Blend (Additive): breaksByBlend = 1.
        cur.batchKey.blendMode = static_cast<uint8_t>(BlendMode2D::Additive);
        pushQuad(cur);

        // Break -> ScissorClip (Clip): breaksByScissorClip = 1.
        NOVA_CHECK(ctx, g.PushClipRect(rhi::Rect2D{0, 0, 128, 128}).IsOk());
        cur.batchKey.clipStateId = g.CurrentClipStateId();
        NOVA_CHECK(ctx, g.PopClipRect().IsOk());
        pushQuad(cur);

        // Break -> ScissorClip (StencilOrMask): breaksByScissorClip = 2.
        cur.batchKey.maskStateId = 7u;
        pushQuad(cur);

        // Break -> MaterialParams (Material): breaksByMaterialParams = 1.
        cur.batchKey.materialBindingId = 42u;
        pushQuad(cur);

        // Break -> MaterialParams (ParamPage 1 -> ParamPage 2): breaksByMaterialParams = 3 (0->page1, page1->page2).
        cur.usesParamPage = true;
        cur.paramPageEpoch = 1u;
        cur.batchKey.paramPageId = row1.Value().pageId;
        cur.batchKey.paramPageGeneration = row1.Value().pageGeneration;
        cur.paramRowIndex = row1.Value().rowIndex;
        pushQuad(cur);

        cur.batchKey.paramPageId = row2.Value().pageId;
        cur.batchKey.paramPageGeneration = row2.Value().pageGeneration;
        cur.paramRowIndex = row2.Value().rowIndex;
        pushQuad(cur);

        BatcherConfig stateCfg{};
        stateCfg.maxTextureSlots = 2u;
        stateCfg.paramPages = &paramPool;
        stateCfg.expectedDeviceEpoch = 1u;
        NOVA_CHECK(ctx, batcher.Compile(g, stateCfg).IsOk());
        verifyInvariants(batcher);
        {
            const BatchBreakStats& bs = batcher.BreakStats();
            NOVA_CHECK(ctx, bs.totalBatches == 10u);
            NOVA_CHECK(ctx, bs.breaksByPipeline == 1u);
            NOVA_CHECK(ctx, bs.breaksByTexture == 2u);
            NOVA_CHECK(ctx, bs.breaksByBlend == 1u);
            NOVA_CHECK(ctx, bs.breaksByScissorClip == 2u);
            NOVA_CHECK(ctx, bs.breaksByMaterialParams == 3u);
            NOVA_CHECK(ctx, bs.breaksByCapacity == 0u);
            NOVA_CHECK(ctx, bs.breaksByOther == 0u);
            NOVA_CHECK(ctx, bs.mergedDrawCalls == 3u);
        }

        // Steady-state re-compile MUST perform zero allocations and produce identical BreakStats.
        const uint64_t allocBefore = batcherAlloc.Attempts();
        NOVA_CHECK(ctx, batcher.Compile(g, stateCfg).IsOk());
        NOVA_CHECK(ctx, batcherAlloc.Attempts() == allocBefore);
        NOVA_CHECK(ctx, batcher.BreakStats().totalBatches == 10u && batcher.BreakStats().mergedDrawCalls == 3u);

        // 4. Capacity break attribution: UploadChunk (instanced) & IndexCapacity + mesh Texture.
        g.BeginFrame();
        for (int i = 0; i < 5; ++i) {
            NOVA_CHECK(ctx, g.DrawImage(texA, Rect2(Vec2(0.0f, 0.0f), Vec2(1.0f, 1.0f)),
                                        Rect2(Vec2(static_cast<float>(i * 10), 0.0f), Vec2(10.0f, 10.0f)), 0.0f, 0.0f,
                                        0xFFFFFFFFu)
                                .IsOk());
        }
        BatcherConfig chunkCfg{};
        chunkCfg.uploadChunkBytes = static_cast<uint32_t>(2u * sizeof(Instance2D)); // 2 + 2 + 1 -> 3 chunks, 2 cap breaks
        NOVA_CHECK(ctx, batcher.Compile(g, chunkCfg).IsOk());
        verifyInvariants(batcher);
        NOVA_CHECK(ctx, batcher.BreakStats().totalBatches == 3u && batcher.BreakStats().breaksByCapacity == 2u &&
                            batcher.BreakStats().mergedDrawCalls == 2u);

        // Mesh IndexCapacity + Mesh Texture break attribution.
        g.BeginFrame();
        const Vertex2D triVerts[3] = {{0.0f, 0.0f, 0xFFFFFFFFu, 0.0f, 0.0f},
                                      {10.0f, 0.0f, 0xFFFFFFFFu, 1.0f, 0.0f},
                                      {5.0f, 10.0f, 0xFFFFFFFFu, 0.5f, 1.0f}};
        const uint16_t triIdx[3] = {0u, 1u, 2u};
        Mesh2DData mesh{};
        mesh.vertices = Span<const Vertex2D>(triVerts, 3u);
        mesh.indices16 = Span<const uint16_t>(triIdx, 3u);
        mesh.indexFormat = rhi::IndexFormat::Uint16;
        mesh.pipeline = pMesh;
        mesh.texture = texA;
        NOVA_CHECK(ctx, g.DrawMesh(mesh).IsOk());
        NOVA_CHECK(ctx, g.DrawMesh(mesh).IsOk()); // Merges with mesh 0 (6 verts)
        NOVA_CHECK(ctx, g.DrawMesh(mesh).IsOk()); // Breaks by IndexCapacity (maxMeshVerticesPerBatch = 6)
        mesh.texture = texB;
        NOVA_CHECK(ctx, g.DrawMesh(mesh).IsOk()); // Breaks by Texture
        BatcherConfig meshCapCfg{};
        meshCapCfg.maxMeshVerticesPerBatch = 6u;
        NOVA_CHECK(ctx, batcher.Compile(g, meshCapCfg).IsOk());
        verifyInvariants(batcher);
        NOVA_CHECK(ctx, batcher.BreakStats().totalBatches == 3u && batcher.BreakStats().breaksByCapacity == 1u &&
                            batcher.BreakStats().breaksByTexture == 1u && batcher.BreakStats().mergedDrawCalls == 1u);

        // 5. Reset clears BreakStats cleanly.
        batcher.Reset();
        NOVA_CHECK(ctx, batcher.BreakStats().totalBatches == 0u && batcher.BreakStats().TotalBreaks() == 0u &&
                            batcher.BreakStats().mergedDrawCalls == 0u);
    }
    NOVA_CHECK(ctx, batcherAlloc.ActiveBlocks() == 0u);
    NOVA_CHECK(ctx, alloc.ActiveBlocks() == 0u);
}

} // namespace

} // namespace nova::render::test

int main() {
    using namespace nova::render::test;
    nova::test::TestContext context;

    RunCaseIsolated(context, "DRAW-01 frozen scene extract and post-extract destroy safety",
                    TestDraw01FrozenExtractAndDestroySafety);
    RunCaseIsolated(context, "DRAW-02 48B Instance2D layout validation and shear fallback",
                    TestDraw02InstanceLayoutAndShearFallback);
    RunCaseIsolated(context, "DRAW-03 20B Vertex2D indexed mesh and out-of-range index rejection",
                    TestDraw03IndexedMeshAndBoundsRejection);
    RunCaseIsolated(context, "DRAW-04 atlas UV trim/offset 90-deg rotation and empty tile skip",
                    TestDraw04AtlasUvRotationAndEmptySkip);
    RunCaseIsolated(context, "DRAW-05 unified state stack composition and underflow guard",
                    TestDraw05StateStackAndUnderflow);
    RunCaseIsolated(context, "DRAW-06 Camera2D visibility culling edge retain and outside zero",
                    TestDraw06VisibilityCulling);
    RunCaseIsolated(context, "CAN-01 WorldCanvas and ScreenCanvas isolation and duplicate reject",
                    TestCan01DualCanvasAndDuplicateRejection);
    RunCaseIsolated(context, "CAN-02 entity anchor projection and disappear hide",
                    TestCan02AnchorProjectionAndDisappear);
    RunCaseIsolated(context, "CAN-03 offscreen RenderTarget compositing and rebuild safety",
                    TestCan03OffscreenCompositeAndRebuildSafety);
    RunCaseIsolated(context, "CAN-04 nested PushClipRect intersection restore and >65536 states",
                    TestCan04NestedClipRectIntersection);
    RunCaseIsolated(context, "BATCH-01 stable sort key 6-perm invariance and no transparent interleave",
                    TestBatch01StableSortAndNoTransparentInterleave);
    RunCaseIsolated(context, "BATCH-02 adjacent instanced sprite batching and state break rules",
                    TestBatch02AdjacentInstanceBatching);
    RunCaseIsolated(context, "BATCH-03 mesh batching base-vertex relocation and capacity split",
                    TestBatch03MeshRelocationAndCapacitySplit);
    RunCaseIsolated(context, "BATCH-04 multi-texture slot variant selection and K=2 A/B/A/C",
                    TestBatch04MultiTextureSlotsAndVariantSelection);
    RunCaseIsolated(context, "BATCH-05 interleaved mesh and instance order and clip boundary",
                    TestBatch05InterleavedMeshInstanceAndClipBoundary);
    RunCaseIsolated(context, "BATCH-06 bounded UploadRing chunking and in-flight protection",
                    TestBatch06UploadChunkingAndInFlightProtection);
    RunCaseIsolated(context, "BATCH-07 break diagnostics histogram and Unavailable metrics",
                    TestBatch07DiagnosticsAndUnavailableMetrics);
    RunCaseIsolated(context, "BATCH-08 DebugDraw2D wireframe overlay and disable purge",
                    TestBatch08DebugDrawOverlayAndDisable);
    RunCaseIsolated(context, "BATCH-09 four-tier 1K/10K/20K/50K benchmark and tail-frame sample",
                    TestBatch09FourTierBenchmarkAndTailSample);

    RunCaseIsolated(context, "C10-01 frames cache, fences and rebind", TestBatchFrames);
    RunCaseIsolated(context, "C10-01 graph recording and tail split", TestBatchGraph);
    RunCaseIsolated(context, "C10-01 offscreen prefix preflight and retry", TestOffscreenPrefix);
    RunCaseIsolated(context, "G09-01 GPU camera UBO and subframe interpolation",
                    TestG0901CameraUboAndSubframeInterpolation);
    RunCaseIsolated(context, "G09-02 five real blend pipelines and nearest/linear sampling",
                    TestG0902FiveBlendPipelinesAndSampling);
    RunCaseIsolated(context, "G09-03 SDF rounded rect and high-bit flags slot fidelity",
                    TestG0903SdfRoundedRectAndHighBitFlagsFidelity);
    RunCaseIsolated(context, "G09-04 custom 2D fragment material slots and variant selection",
                    TestG0904CustomMaterialSlotsAndVariantSelection);
    RunCaseIsolated(context, "G09-05 multi-texture LRU view cache and cross-epoch safety",
                    TestG0905MultiTextureLruViewCache);
    RunCaseIsolated(context, "G09-06 draw-only RecordDraws, dynamic sizing, and 64-tex pass cap",
                    TestG0906DrawOnlyRecordingDynamicSizingAnd64TexCap);
    RunCaseIsolated(context, "SORT-01 deterministic quantized Y-sort keys and SortingGroup2D tie-breaking",
                    TestSort01QuantizedYSortAndTieBreaking);
    RunCaseIsolated(context, "BATCH-10 structured BatchBreakStats telemetry for every break reason",
                    TestBatch10StructuredBreakStatsTelemetry);
    printf("NOVA_RENDERER_2D_TESTS summary cases=%llu checks=%llu failures=%llu failed_cases=%llu\n",
           static_cast<unsigned long long>(context.cases), static_cast<unsigned long long>(context.checks),
           static_cast<unsigned long long>(context.failures), static_cast<unsigned long long>(context.failedCases));
    return context.failures == 0 ? 0 : 1;
}
