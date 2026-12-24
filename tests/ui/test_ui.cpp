#include <time.h>
#include <math.h>
#include "../../engine/localization/localization_server.hpp"
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "backends/null/null_device.hpp"
#include "memory/allocator.hpp"
#include "renderer2d.hpp"
#include "ui.hpp"

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#endif

namespace {

using namespace nova;
using namespace nova::ui;

int g_failures = 0;
int g_passedUnits = 0;

void CheckCond(bool cond, const char* unit, const char* expr, int line) noexcept {
    if (!cond) {
        printf("FAIL [%s] line %d: %s\n", unit, line, expr);
        ++g_failures;
    }
}

#define CHECK(unit, expr) CheckCond((expr), (unit), #expr, __LINE__)

struct TestRhiFixture {
    HeapAllocator heap{};
    AllocatorContext allocator = MakeAllocatorContext(heap);
    Unique<rhi::NullDevice> device;
    render::Graphics2D g2d;

    bool Init() noexcept {
        rhi::DeviceDesc desc{};
        desc.backend = rhi::BackendType::Null;
        Result<Unique<rhi::NullDevice>> devRes = rhi::NullDevice::Create(allocator, desc);
        if (devRes.IsErr()) {
            return false;
        }
        device = std::move(devRes.Value());
        if (g2d.Initialize(allocator, 256u, 1024u, 2048u).IsErr()) {
            return false;
        }
        return true;
    }
};

static const char* kSimpleRcss =
    "body { font-family: NovaCJK; font-size: 20px; width: 100%; height: 100%; }\n"
    ".panel { display: block; width: 400px; height: 260px; padding: 12px; background-color: #202838; }\n"
    "button { display: block; width: 180px; height: 48px; margin-top: 8px; background-color: #3a6ea5; color: #ffffff; }\n"
    ".hidden-display { display: none; width: 120px; height: 40px; }\n"
    ".hidden-vis { display: block; visibility: hidden; width: 120px; height: 40px; }\n";

static const char* kSimpleRml =
    "<rml><head><link type=\"text/rcss\" href=\"simple.rcss\"/></head>"
    "<body><div class=\"panel\">"
    "<div id=\"title\">NovaUI Ready</div>"
    "<button id=\"btn_ok\">OK</button>"
    "</div></body></rml>";

// ---- UI-01: Per-viewport context create/destroy + recoverable file load failure ----
void TestUI01() noexcept {
    const int failBefore = g_failures;
    TestRhiFixture fx;
    CHECK("UI-01", fx.Init());

    UiSystem ui;
    UiSystemConfig cfg{};
    cfg.allocator = fx.allocator;
    cfg.device = fx.device.Get();
    cfg.graphics2D = &fx.g2d;
    CHECK("UI-01", ui.Initialize(cfg).IsOk());

    CHECK("UI-01", ui.SetMemoryFile(StringView("simple.rcss"), StringView(kSimpleRcss)).IsOk());
    CHECK("UI-01", ui.SetMemoryFile(StringView("simple.rml"), StringView(kSimpleRml)).IsOk());

    Result<UiContextHandle> mainRes = ui.CreateContext(StringView("vp_main"), 1280, 720, 1.0f);
    Result<UiContextHandle> miniRes = ui.CreateContext(StringView("vp_minimap"), 320, 240, 1.0f);
    CHECK("UI-01", mainRes.IsOk() && miniRes.IsOk());
    const UiContextHandle vpMain = mainRes.Value();
    const UiContextHandle vpMini = miniRes.Value();
    CHECK("UI-01", ui.IsContextAlive(vpMain) && ui.IsContextAlive(vpMini));

    // Inject file load failure -> must fail cleanly without corrupting context.
    ui.SetFileLoadFailure(StringView("simple.rml"), true);
    const Result<UiDocumentHandle> failDoc = ui.LoadDocumentFromFile(vpMain, StringView("simple.rml"));
    CHECK("UI-01", failDoc.IsErr() && failDoc.Code() == ErrorCode::IOError);
    CHECK("UI-01", ui.GetContextStats(vpMain).fileLoadFailures >= 1u);

    // Clear failure and retry -> succeeds cleanly!
    ui.SetFileLoadFailure(StringView("simple.rml"), false);
    const Result<UiDocumentHandle> retryDoc = ui.LoadDocumentFromFile(vpMain, StringView("simple.rml"));
    CHECK("UI-01", retryDoc.IsOk());
    CHECK("UI-01", ui.UpdateContext(vpMain).IsOk());

    // Destroy secondary viewport; primary remains alive and operational.
    CHECK("UI-01", ui.DestroyContext(vpMini).IsOk());
    CHECK("UI-01", !ui.IsContextAlive(vpMini));
    CHECK("UI-01", ui.IsContextAlive(vpMain));
    CHECK("UI-01", ui.DestroyContext(vpMini).IsErr());
    CHECK("UI-01", ui.DestroyContext(vpMain).IsOk());
    CHECK("UI-01", !ui.IsContextAlive(vpMain));

    ui.Shutdown();
    if (g_failures == failBefore) {
        ++g_passedUnits;
        printf("PASS UI-01 contexts=2 retry_recovered=1\n");
    }
}

// ---- UI-02: Stylesheet dependencies, input disabled until first layout, malformed RCSS preserves valid doc ----
void TestUI02() noexcept {
    const int failBefore = g_failures;
    TestRhiFixture fx;
    CHECK("UI-02", fx.Init());

    UiSystem ui;
    UiSystemConfig cfg{};
    cfg.allocator = fx.allocator;
    cfg.device = fx.device.Get();
    cfg.graphics2D = &fx.g2d;
    CHECK("UI-02", ui.Initialize(cfg).IsOk());

    CHECK("UI-02", ui.SetMemoryFile(StringView("simple.rcss"), StringView(kSimpleRcss)).IsOk());
    CHECK("UI-02", ui.SetMemoryFile(StringView("broken.rcss"), StringView("body { color: red; .unclosed {")).IsOk());

    const UiContextHandle ctx = ui.CreateContext(StringView("ui02_ctx"), 800, 600, 1.0f).Value();
    const Result<UiDocumentHandle> docRes =
        ui.LoadDocumentFromMemory(ctx, StringView(kSimpleRml), StringView("valid.rml"));
    CHECK("UI-02", docRes.IsOk());
    const UiDocumentHandle validDoc = docRes.Value();

    // Input MUST stay disabled until initial UpdateContext layout completes.
    CHECK("UI-02", !ui.IsInputEnabled(ctx));
    const Result<bool> earlyClick = ui.ProcessPointerClick(ctx, 50, 50);
    CHECK("UI-02", earlyClick.IsErr() && earlyClick.Code() == ErrorCode::InvalidState);
    CHECK("UI-02", ui.GetContextStats(ctx).inputBlockedBeforeLayoutCount == 1u);

    // Run initial layout -> input now enabled!
    CHECK("UI-02", ui.UpdateContext(ctx).IsOk());
    CHECK("UI-02", ui.IsInputEnabled(ctx));

    // Attempt loading a document with malformed RCSS -> must fail AND preserve validDoc intact!
    const char* badRml =
        "<rml><head><link type=\"text/rcss\" href=\"broken.rcss\"/></head><body><div id=\"bad\">Bad</div></body></rml>";
    const Result<UiDocumentHandle> badRes =
        ui.LoadDocumentFromMemory(ctx, StringView(badRml), StringView("bad.rml"));
    CHECK("UI-02", badRes.IsErr() && badRes.Code() == ErrorCode::CompileFailed);
    CHECK("UI-02", ui.GetContextStats(ctx).malformedStyleRejections >= 1u);

    // Previously loaded valid document is still alive and readable!
    const Result<UiElementHandle> titleEl = ui.FindElementById(ctx, validDoc, StringView("title"));
    CHECK("UI-02", titleEl.IsOk());
    UiFixedText<256> titleText{};
    CHECK("UI-02", ui.GetElementText(titleEl.Value(), titleText).IsOk());
    CHECK("UI-02", titleText.Equals(StringView("NovaUI Ready")));

    ui.Shutdown();
    if (g_failures == failBefore) {
        ++g_passedUnits;
        printf("PASS UI-02 input_gated=1 bad_rcss_preserved_old=1\n");
    }
}

// ---- UI-03: Batched relayout (<=1 Update per frame) + late events ignored after close ----
void TestUI03() noexcept {
    const int failBefore = g_failures;
    TestRhiFixture fx;
    CHECK("UI-03", fx.Init());

    UiSystem ui;
    UiSystemConfig cfg{};
    cfg.allocator = fx.allocator;
    cfg.device = fx.device.Get();
    cfg.graphics2D = &fx.g2d;
    CHECK("UI-03", ui.Initialize(cfg).IsOk());
    CHECK("UI-03", ui.SetMemoryFile(StringView("simple.rcss"), StringView(kSimpleRcss)).IsOk());

    const UiContextHandle ctx = ui.CreateContext(StringView("ui03_ctx"), 800, 600, 1.0f).Value();
    CHECK("UI-03", ui.CreateDataModel(ctx, StringView("hud")).IsOk());
    CHECK("UI-03", ui.RegisterFieldInt32(ctx, StringView("hud"), StringView("score"), 0).IsOk());
    CHECK("UI-03", ui.RegisterFieldInt32(ctx, StringView("hud"), StringView("hp"), 100).IsOk());

    const char* rml =
        "<rml><head><link type=\"text/rcss\" href=\"simple.rcss\"/></head>"
        "<body data-model=\"hud\"><div id=\"info\">Score {{ score }} HP {{ hp }}</div></body></rml>";
    const UiDocumentHandle doc = ui.LoadDocumentFromMemory(ctx, StringView(rml), StringView("ui03.rml")).Value();
    CHECK("UI-03", ui.UpdateContext(ctx).IsOk());

    const UiElementHandle infoEl = ui.FindElementById(ctx, doc, StringView("info")).Value();
    const UiContextStats before = ui.GetContextStats(ctx);

    // Queue multiple mutations in the same frame: resize + 2 model fields + style class.
    CHECK("UI-03", ui.ResizeContext(ctx, 1024, 768, 1.0f).IsOk());
    CHECK("UI-03", ui.SetFieldInt32(ctx, StringView("hud"), StringView("score"), 50).IsOk());
    CHECK("UI-03", ui.SetFieldInt32(ctx, StringView("hud"), StringView("hp"), 80).IsOk());
    CHECK("UI-03", ui.SetElementClass(infoEl, StringView("active"), true).IsOk());

    // Zero relayouts before UpdateContext().
    CHECK("UI-03", ui.GetContextStats(ctx).layoutCount == before.layoutCount);
    CHECK("UI-03", ui.GetContextStats(ctx).updatePassCount == before.updatePassCount);

    // Single UpdateContext batches ALL mutations into at most ONE relayout pass!
    CHECK("UI-03", ui.UpdateContext(ctx).IsOk());
    const UiContextStats after = ui.GetContextStats(ctx);
    CHECK("UI-03", after.updatePassCount == before.updatePassCount + 1u);
    CHECK("UI-03", (after.layoutCount - before.layoutCount) <= 1u);

    // Redundant UpdateContext with no mutations does zero extra passes.
    CHECK("UI-03", ui.UpdateContext(ctx).IsOk());
    CHECK("UI-03", ui.GetContextStats(ctx).updatePassCount == after.updatePassCount);

    // Close document & destroy context: late events safely ignored!
    CHECK("UI-03", ui.CloseDocument(ctx, doc).IsOk());
    CHECK("UI-03", ui.ProcessPointerClick(ctx, 10, 10).IsErr());
    CHECK("UI-03", ui.ProcessKeyEvent(ctx, 65u, true).IsErr());
    CHECK("UI-03", ui.GetContextStats(ctx).lateEventsIgnored >= 2u);

    CHECK("UI-03", ui.DestroyContext(ctx).IsOk());
    CHECK("UI-03", ui.UpdateContext(ctx).IsErr());
    CHECK("UI-03", ui.ProcessPointerMove(ctx, 5, 5).IsErr());

    ui.Shutdown();
    if (g_failures == failBefore) {
        ++g_passedUnits;
        printf("PASS UI-03 batched_relayout_delta=%llu late_ignored=1\n",
               static_cast<unsigned long long>(after.layoutCount - before.layoutCount));
    }
}

// ---- GEOM-01: Geometry compilation to RHI buffers + Graphics2D::DrawMesh + index & stale texture rejection ----
void TestGEOM01() noexcept {
    const int failBefore = g_failures;
    TestRhiFixture fx;
    CHECK("GEOM-01", fx.Init());

    UiSystem ui;
    UiSystemConfig cfg{};
    cfg.allocator = fx.allocator;
    cfg.device = fx.device.Get();
    cfg.graphics2D = &fx.g2d;
    CHECK("GEOM-01", ui.Initialize(cfg).IsOk());

    // Register a synthetic 2x2 RGBA texture asset for LoadTexture verification.
    const uint8_t rgba[16] = {
        255, 0, 0, 255, 0, 255, 0, 255, 0, 0, 255, 255, 255, 255, 255, 255,
    };
    CHECK("GEOM-01", ui.RegisterTextureAsset(StringView("icon.rgba"), 2u, 2u, Span<const uint8_t>(rgba, 16u)).IsOk());
    CHECK("GEOM-01", ui.SetMemoryFile(StringView("simple.rcss"), StringView(kSimpleRcss)).IsOk());

    const char* rml =
        "<rml><head><link type=\"text/rcss\" href=\"simple.rcss\"/></head>"
        "<body><div class=\"panel\"><img src=\"icon.rgba\" style=\"width:32px;height:32px;\"/>"
        "<button id=\"b\">DrawTest</button></div></body></rml>";

    const UiContextHandle ctx = ui.CreateContext(StringView("geom01_ctx"), 800, 600, 1.0f).Value();
    CHECK("GEOM-01", ui.LoadDocumentFromMemory(ctx, StringView(rml), StringView("geom01.rml")).IsOk());
    CHECK("GEOM-01", ui.UpdateContext(ctx).IsOk());

    fx.g2d.BeginFrame();
    CHECK("GEOM-01", ui.RenderContext(ctx, &fx.g2d).IsOk());

    const UiRenderStats rs = ui.GetRenderStats();
    CHECK("GEOM-01", sizeof(render::Vertex2D) == 20u);
    CHECK("GEOM-01", rs.compiledGeometries > 0u);
    CHECK("GEOM-01", rs.drawCommandsLastFrame > 0u);
    CHECK("GEOM-01", rs.graphics2DSubmissions == rs.drawCommandsLastFrame);
    CHECK("GEOM-01", fx.g2d.Items().Size() == rs.drawCommandsLastFrame);
    CHECK("GEOM-01", fx.g2d.MeshPayloads().Size() == rs.drawCommandsLastFrame);
    CHECK("GEOM-01", fx.device->LiveBufferCount() >= rs.activeGeometries * 2u);

    bool allExternalGpuBuffers = true;
    for (size_t i = 0; i < fx.g2d.MeshPayloads().Size(); ++i) {
        const render::RecordedMeshPayload& mp = fx.g2d.MeshPayloads()[i];
        if (!mp.usesExternalGpuBuffers || !mp.externalVertexBuffer.IsValid() || !mp.externalIndexBuffer.IsValid()) {
            allExternalGpuBuffers = false;
        }
    }
    CHECK("GEOM-01", allExternalGpuBuffers);

    // Counterexample 1: Invalid/negative index range MUST be rejected.
    const Result<bool> idxTest = ui.TestInvalidIndexRejection();
    CHECK("GEOM-01", idxTest.IsOk() && idxTest.Value());

    // Counterexample 2: Stale/expired texture handle after slot reuse MUST be rejected!
    const Result<UiStaleTextureTestResult> staleRes = ui.TestStaleTextureRejection();
    CHECK("GEOM-01", staleRes.IsOk());
    CHECK("GEOM-01", staleRes.Value().reusedSameSlot);
    CHECK("GEOM-01", staleRes.Value().staleRejected);
    CHECK("GEOM-01", staleRes.Value().newAccepted);
    CHECK("GEOM-01", staleRes.Value().newTextureDrawHits == 1u);

    ui.Shutdown();
    if (g_failures == failBefore) {
        ++g_passedUnits;
        printf("PASS GEOM-01 draws=%u g2d_meshes=%u stale_rejected=1\n", rs.drawCommandsLastFrame,
               static_cast<unsigned>(fx.g2d.MeshPayloads().Size()));
    }
}

// ---- GEOM-02: Scissor replace semantics, SetTransform + reset, HiDPI DPR, zero clip leak to world ----
void TestContextViewport() noexcept {
    constexpr const char* unit = "GEOM-02-viewport";
    TestRhiFixture fx;
    CHECK(unit, fx.Init());
    UiSystem ui;
    UiSystemConfig cfg{};
    cfg.allocator = fx.allocator;
    cfg.device = fx.device.Get();
    cfg.graphics2D = &fx.g2d;
    CHECK(unit, ui.Initialize(cfg).IsOk());
    const auto ctx = ui.CreateContext("viewport", 800, 480, 1.0f).Value();
    const UiRectI safe{20, 60, 740, 390};
    CHECK(unit, ui.SetContextViewport(ctx, 800, 480, 1.0f, safe).IsOk());
    CHECK(unit, ui.UpdateViewportLayout(ctx).IsOk());
    CHECK(unit, ui.CreateDataModel(ctx, "menu").IsOk());
    CHECK(unit, ui.BindActionCallback(ctx, "menu", "select_btn", 101u).IsOk());
    const char* menu =
        "<rml><head><style>body{font-family:NovaCJK;font-size:14px;width:100%;height:100%;}"
        "#pick{position:absolute;left:10px;top:10px;width:72px;height:28px;background-color:#445566;}"
        "#clip{display:block;position:absolute;bottom:4px;right:4px;width:50px;height:34px;overflow:hidden;}"
        "#content{display:block;width:120px;height:100px;background-color:#ffaa88;}"
        "</style></head><body data-model='menu'>"
        "<button id='pick' data-event-click='select_btn(1)'>按键</button>"
        "<div id='clip'><div id='content'>Clipped Content 1234567890</div></div></body></rml>";
    const auto doc = ui.LoadDocumentFromMemory(ctx, menu, "viewport.rml").Value();
    const auto button = ui.FindElementById(ctx, doc, "pick").Value();
    const auto clip = ui.FindElementById(ctx, doc, "clip").Value();
    const auto layout = [&](int32_t x, int32_t y, int32_t right, int32_t bottom) {
        CHECK(unit, ui.UpdateViewportLayout(ctx).IsOk());
        const auto actual = ui.GetElementRect(button).Value();
        const auto farEdge = ui.GetElementRect(clip).Value();
        CHECK(unit, actual.x == x && actual.y == y);
        CHECK(unit, farEdge.x + farEdge.width == right && farEdge.y + farEdge.height == bottom);
        UiDomSnapshot snapshot{};
        CHECK(unit, ui.CaptureDomSnapshot(ctx, doc, fx.allocator, snapshot).IsOk());
        const auto* node = snapshot.FindById("pick");
        CHECK(unit, snapshot.viewportWidth == 800 && snapshot.viewportHeight == 480);
        CHECK(unit, node && node->hitRect.x == x && node->hitRect.y == y && node->clickable);
        fx.g2d.BeginFrame();
        CHECK(unit, ui.RenderContext(ctx).IsOk());
        bool drawn = false;
        bool clipped = false;
        const auto draws = ui.LastFrameDraws();
        for (size_t i = 0; i < draws.Size(); ++i) {
            const auto& draw = draws[i];
            if (draw.translationX == static_cast<float>(x) && draw.translationY == static_cast<float>(y))
                drawn = true;
            if (draw.scissorEnabled && draw.scissorRect.x == right - 50 && draw.scissorRect.y == bottom - 34 &&
                draw.scissorRect.width == 50u && draw.scissorRect.height == 34u)
                clipped = true;
        }
        CHECK(unit, drawn);
        CHECK(unit, clipped);
        CHECK(unit, fx.g2d.ClipStackDepth() == 0u);
        ui.NotifyFrameSubmitted({});
    };
    layout(30, 70, 756, 446);
    const auto settled = ui.GetContextStats(ctx).layoutVersion;
    CHECK(unit, ui.SetContextViewport(ctx, 800, 480, 1.0f, safe).IsOk());
    CHECK(unit, ui.UpdateViewportLayout(ctx).IsOk());
    CHECK(unit, ui.GetContextStats(ctx).layoutVersion == settled);
    CHECK(unit, ui.SetDispatchContext(ctx, 777u, 12u, 9001u).IsOk());
    CHECK(unit, ui.BeginStep(ctx, 12u).IsOk());
    CHECK(unit, ui.ProcessPointerClick(ctx, 15, 17, 11u).IsOk());
    CHECK(unit, ui.PendingActionEvents(ctx).IsEmpty());
    CHECK(unit, ui.ProcessPointerClick(ctx, 35, 75, 12u).Value());
    CHECK(unit, ui.PendingActionEvents(ctx).Size() == 1u);
    CHECK(unit, ui.SetContextViewport(ctx, 800, 480, 1.0f, UiRectI{80, 10, 740, 390}).IsErr());
    CHECK(unit, ui.SetContextViewport(ctx, 800, 480, 1.0f, UiRectI{0, 0, 0, 1}).IsErr());
    layout(30, 70, 756, 446);
    CHECK(unit, ui.SetContextViewport(ctx, 800, 480, 1.0f, UiRectI{40, 40, 740, 390}).IsOk());
    layout(50, 50, 776, 426);
    CHECK(unit, ui.ResizeContext(ctx, 800, 480, 1.0f).IsOk());
    layout(10, 10, 796, 476);
    CHECK(unit, ui.SetContextViewport(ctx, 800, 480, 2.0f, safe).IsOk());
    layout(30, 70, 756, 446);
    ui.Shutdown();
}

void TestGEOM02() noexcept {
    const int failBefore = g_failures;
    TestRhiFixture fx;
    CHECK("GEOM-02", fx.Init());

    UiSystem ui;
    UiSystemConfig cfg{};
    cfg.allocator = fx.allocator;
    cfg.device = fx.device.Get();
    cfg.graphics2D = &fx.g2d;
    CHECK("GEOM-02", ui.Initialize(cfg).IsOk());

    const char* rcss =
        "body { font-family: NovaCJK; font-size: 20px; width: 100%; height: 100%; }\n"
        "#clip_outer { display: block; position: absolute; left: 40dp; top: 30dp; width: 140dp; height: 60dp; overflow: hidden; background-color: #112233; }\n"
        "#clip_inner { display: block; width: 300dp; height: 120dp; background-color: #334455; }\n"
        "#xform_box { display: block; position: absolute; left: 10dp; top: 120dp; width: 80dp; height: 40dp; background-color: #556677; transform: translate(12px, 8px); }\n"
        "#after_box { display: block; position: absolute; left: 10dp; top: 180dp; width: 80dp; height: 40dp; background-color: #778899; }\n";
    const char* rml =
        "<rml><head><link type=\"text/rcss\" href=\"clip.rcss\"/></head>"
        "<body><div id=\"clip_outer\"><div id=\"clip_inner\">Clipped Content 1234567890</div></div>"
        "<div id=\"xform_box\">Xform</div><div id=\"after_box\">Reset</div></body></rml>";

    CHECK("GEOM-02", ui.SetMemoryFile(StringView("clip.rcss"), StringView(rcss)).IsOk());

    // HiDPI DPR = 2.0
    const UiContextHandle ctx = ui.CreateContext(StringView("geom02_ctx"), 800, 600, 2.0f).Value();
    CHECK("GEOM-02", ui.LoadDocumentFromMemory(ctx, StringView(rml), StringView("clip.rml")).IsOk());
    CHECK("GEOM-02", ui.UpdateContext(ctx).IsOk());

    fx.g2d.BeginFrame();
    CHECK("GEOM-02", ui.RenderContext(ctx, &fx.g2d).IsOk());

    const UiRenderStats rs = ui.GetRenderStats();
    CHECK("GEOM-02", rs.scissorEnableCalls > 0u);
    CHECK("GEOM-02", rs.scissorSetCalls > 0u);
    CHECK("GEOM-02", rs.transformSetCalls > 0u);
    CHECK("GEOM-02", rs.transformResetCalls > 0u);
    CHECK("GEOM-02", fx.g2d.ClipStackDepth() == 0u);

    bool foundScaledClip = false;
    const Span<const UiDrawRecord> draws = ui.LastFrameDraws();
    for (size_t i = 0; i < draws.Size(); ++i) {
        if (draws[i].scissorEnabled && draws[i].scissorRect.width > 0u && draws[i].scissorRect.height > 0u) {
            foundScaledClip = true;
            // With DPR=2.0, left=40dp -> 80px in RmlUi, scaled by DPR=2 -> >= 80px clip box.
            CHECK("GEOM-02", draws[i].scissorRect.width >= 140u);
        }
    }
    CHECK("GEOM-02", foundScaledClip);

    // World Graphics2D draw AFTER UI render MUST have clipStateId == 0 (zero scissor leak!).
    fx.g2d.SetActiveCanvas(1u, render::kWorldCanvasDefaultOrder, 0u, 1u);
    const size_t itemsBeforeWorld = fx.g2d.Items().Size();
    CHECK("GEOM-02", fx.g2d.DrawRect(Rect2(Vec2(0.0f, 0.0f), Vec2(64.0f, 64.0f)), 0xFF00FF00u).IsOk());
    CHECK("GEOM-02", fx.g2d.Items().Size() == itemsBeforeWorld + 1u);
    CHECK("GEOM-02", fx.g2d.Items()[itemsBeforeWorld].batchKey.clipStateId == 0u);

    ui.Shutdown();
    if (g_failures == failBefore) {
        ++g_passedUnits;
        printf("PASS GEOM-02 scissor_sets=%u xform_sets=%u world_clip_leak=0\n", rs.scissorSetCalls,
               rs.transformSetCalls);
    }
}

// ---- GEOM-03: DeferredDeletionQueue GPU lifetime + device epoch rebuild ----
void TestGEOM03() noexcept {
    const int failBefore = g_failures;
    TestRhiFixture fx;
    CHECK("GEOM-03", fx.Init());

    UiSystem ui;
    UiSystemConfig cfg{};
    cfg.allocator = fx.allocator;
    cfg.device = fx.device.Get();
    cfg.graphics2D = &fx.g2d;
    CHECK("GEOM-03", ui.Initialize(cfg).IsOk());
    CHECK("GEOM-03", ui.SetMemoryFile(StringView("simple.rcss"), StringView(kSimpleRcss)).IsOk());

    const UiContextHandle ctx = ui.CreateContext(StringView("geom03_ctx"), 800, 600, 1.0f).Value();
    const UiDocumentHandle doc1 =
        ui.LoadDocumentFromMemory(ctx, StringView(kSimpleRml), StringView("geom03_a.rml")).Value();
    CHECK("GEOM-03", ui.UpdateContext(ctx).IsOk());
    fx.g2d.BeginFrame();
    CHECK("GEOM-03", ui.RenderContext(ctx, &fx.g2d).IsOk());

    // Submit a real command buffer on NullDevice so we have an IN-FLIGHT SubmissionToken.
    rhi::CommandEncoder enc;
    CHECK("GEOM-03", enc.Initialize(*fx.device, fx.allocator).IsOk());
    Result<rhi::CommandBuffer> cbRes = enc.Finish();
    CHECK("GEOM-03", cbRes.IsOk());
    const rhi::SubmissionToken inFlightToken = fx.device->Submit(cbRes.Value()).Value();
    CHECK("GEOM-03", !fx.device->IsComplete(inFlightToken));
    ui.NotifyFrameSubmitted(inFlightToken);

    const size_t buffersBeforeClose = fx.device->LiveBufferCount();
    CHECK("GEOM-03", buffersBeforeClose > 0u);

    // Close document + Update triggers RmlUi ReleaseGeometry -> buffers MUST stay deferred while in-flight!
    CHECK("GEOM-03", ui.CloseDocument(ctx, doc1).IsOk());
    CHECK("GEOM-03", ui.UpdateContext(ctx).IsOk());

    const UiRenderStats rsPending = ui.GetRenderStats();
    CHECK("GEOM-03", rsPending.deferredPendingGeometries > 0u);
    CHECK("GEOM-03", fx.device->LiveBufferCount() == buffersBeforeClose);

    // Complete GPU submission and collect deferred deletions -> buffers now reclaimed!
    fx.device->CompleteSubmissionsUpTo(inFlightToken.value);
    CHECK("GEOM-03", fx.device->IsComplete(inFlightToken));
    const size_t reclaimed = ui.CollectDeferredDeletions(inFlightToken);
    CHECK("GEOM-03", reclaimed > 0u);
    CHECK("GEOM-03", ui.GetRenderStats().deferredPendingGeometries == 0u);
    CHECK("GEOM-03", fx.device->LiveBufferCount() < buffersBeforeClose);

    // Device epoch change / rebuild: load doc on device 1, then rebind to device 2 (new epoch)!
    const UiDocumentHandle doc2 =
        ui.LoadDocumentFromMemory(ctx, StringView(kSimpleRml), StringView("geom03_b.rml")).Value();
    (void)doc2;
    CHECK("GEOM-03", ui.UpdateContext(ctx).IsOk());
    fx.g2d.BeginFrame();
    CHECK("GEOM-03", ui.RenderContext(ctx, &fx.g2d).IsOk());
    const uint32_t epoch1 = fx.device->GetEpoch();

    rhi::DeviceDesc desc2{};
    desc2.backend = rhi::BackendType::Null;
    Result<Unique<rhi::NullDevice>> dev2Res = rhi::NullDevice::Create(fx.allocator, desc2);
    CHECK("GEOM-03", dev2Res.IsOk());
    Unique<rhi::NullDevice> device2 = std::move(dev2Res.Value());
    const uint32_t epoch2 = device2->GetEpoch();
    CHECK("GEOM-03", epoch2 != epoch1);

    const uint64_t dirtyBytesBeforeRebind = ui.GetRenderStats().glyphPageDirtyUploadBytes;
    CHECK("GEOM-03", ui.RebindDevice(device2.Get()).IsOk());
    fx.g2d.BeginFrame();
    CHECK("GEOM-03", ui.RenderContext(ctx, &fx.g2d).IsOk());

    const UiRenderStats rsRebuilt = ui.GetRenderStats();
    CHECK("GEOM-03", rsRebuilt.glyphPageDirtyUploadBytes == dirtyBytesBeforeRebind);
    CHECK("GEOM-03", rsRebuilt.epochRebuiltGeometries > 0u);
    const Span<const UiDrawRecord> draws2 = ui.LastFrameDraws();
    CHECK("GEOM-03", !draws2.IsEmpty());
    for (size_t i = 0; i < draws2.Size(); ++i) {
        CHECK("GEOM-03", draws2[i].vertexBuffer.IsValid() && draws2[i].vertexBuffer.DeviceEpoch() == epoch2);
        CHECK("GEOM-03", draws2[i].indexBuffer.IsValid() && draws2[i].indexBuffer.DeviceEpoch() == epoch2);
    }

    ui.Shutdown();
    if (g_failures == failBefore) {
        ++g_passedUnits;
        printf("PASS GEOM-03 deferred_reclaimed=%u epoch_rebuilt=%u\n", static_cast<unsigned>(reclaimed),
               rsRebuilt.epochRebuiltGeometries);
    }
}

// ---- FONT-01: Font metrics match rasterized font+scale + missing codepoint placeholder & separate counter ----
void TestFONT01() noexcept {
    const int failBefore = g_failures;
    TestRhiFixture fx;
    CHECK("FONT-01", fx.Init());

    UiSystem ui;
    UiSystemConfig cfg{};
    cfg.allocator = fx.allocator;
    cfg.device = fx.device.Get();
    CHECK("FONT-01", ui.Initialize(cfg).IsOk());

    // U+5F97 '得', U+5206 '分'
    const StringView sample("\xE5\xBE\x97\xE5\x88\x86 10");
    const UiTextMetrics m1 = ui.MeasureText(sample, 20, 1.0f).Value();
    const UiTextMetrics m2 = ui.MeasureText(sample, 20, 2.0f).Value();
    CHECK("FONT-01", m1.cjkCount == 2u && m1.asciiCount == 3u && m1.missingCount == 0u);
    CHECK("FONT-01", m1.widthPx == 20 + 20 + 10 + 12 + 12);
    CHECK("FONT-01", m2.widthPx == m1.widthPx * 2);
    CHECK("FONT-01", fabsf(m2.actualScale - 2.0f) < 1e-4f);

    // Block '分' (U+5206) -> must fall back to visible placeholder with separate missing-glyph counter!
    DesktopGlyphRasterizer* desk = ui.GetDesktopRasterizer();
    CHECK("FONT-01", desk != nullptr);
    CHECK("FONT-01", desk->BackendKind() == GlyphRasterizerBackend::DesktopDeterministic);
    const int32_t verBefore = ui.GetPrimaryFontVersion(20);
    desk->SetCodepointBlocked(0x5206u, true);
    ui.InvalidateCodepointAndBumpFonts(0x5206u);

    const UiTextMetrics mBlocked = ui.MeasureText(sample, 20, 1.0f).Value();
    CHECK("FONT-01", mBlocked.missingCount == 1u);
    CHECK("FONT-01", ui.GetAtlas()->Stats().missingCodepointCount >= 1u);
    CHECK("FONT-01", ui.GetAtlas()->Stats().placeholderFallbackCount >= 1u);
    CHECK("FONT-01", ui.GetAtlas()->Stats().hostRasterizeFailureCount == 0u);
    CHECK("FONT-01", ui.GetPrimaryFontVersion(20) > verBefore);

    // Unblock and recover!
    desk->SetCodepointBlocked(0x5206u, false);
    ui.InvalidateCodepointAndBumpFonts(0x5206u);
    const UiTextMetrics mRecovered = ui.MeasureText(sample, 20, 1.0f).Value();
    CHECK("FONT-01", mRecovered.missingCount == 0u);
    CHECK("FONT-01", mRecovered.widthPx == m1.widthPx);

    ui.Shutdown();
#if defined(NOVA_UI_WIN32_GDI)
    // A new context and atlas isolate system metrics from the deterministic replay above.
    Win32GlyphRasterizer systemFont;
    UiSystem systemUi;
    cfg.rasterizer = &systemFont;
    const bool initialized = systemUi.Initialize(cfg).IsOk();
    CHECK("FONT-01", initialized);
    if (initialized) {
        const FontFaceMetrics face = systemFont.QueryFaceMetrics(StringView("NovaCJK"), 32, 400, 1.0f);
        const auto measured = systemUi.MeasureText(sample, 32, 1.0f);
        CHECK("FONT-01", measured.IsOk());
        if (measured.IsOk()) {
            CHECK("FONT-01", measured.Value().actualFontId == face.actualFontId && face.actualFontId != 0);
            CHECK("FONT-01", measured.Value().missingCount == 0 && measured.Value().cjkCount == 2);
            CHECK("FONT-01", measured.Value().widthPx > 0 && systemUi.GetAtlas()->Stats().glyphsRasterized >= 4);
        }
        systemUi.Shutdown();
    }
#endif
    if (g_failures == failBefore) {
        ++g_passedUnits;
        printf("PASS FONT-01 w1x=%d w2x=%d missing_recovered=1\n", m1.widthPx, m2.widthPx);
    }
}

// ---- FONT-02: Desktop CJK + Latin + digits + punctuation baseline alignment + font-missing fallback ----
void TestFONT02() noexcept {
    const int failBefore = g_failures;
    DesktopGlyphRasterizer raster;
    uint8_t buf[64 * 64]{};
    const Span<uint8_t> scratch(buf, sizeof(buf));

    const FontFaceMetrics fm = raster.QueryFaceMetrics(StringView("NovaCJK"), 20u, 400u, 1.0f);
    CHECK("FONT-02", fm.ascent == 16.0f && fm.descent == 4.0f && fm.lineSpacing == 24.0f);

    const uint32_t cps[6] = {0x6682u, 'A', 'a', 'g', '9', ':'}; // '暂', 'A', 'a', 'g', '9', ':'
    RasterizedGlyphInfo infos[6]{};
    for (int i = 0; i < 6; ++i) {
        GlyphRasterizeRequest req{};
        req.family = StringView("NovaCJK");
        req.codepoint = cps[i];
        req.pixelSize = 20u;
        req.scale = 1.0f;
        CHECK("FONT-02", raster.RasterizeGlyph(req, scratch, infos[i]));
        CHECK("FONT-02", infos[i].found && !infos[i].hostFailed);
        CHECK("FONT-02", infos[i].bitmapWidth > 0 && infos[i].bitmapHeight > 0);
    }

    // Verify exact baseline alignment:
    // Uppercase 'A', lowercase 'a', digit '9', punctuation ':' sit on baseline (bitmapHeight - bearingY == 0).
    CHECK("FONT-02", infos[1].bitmapHeight - infos[1].bearingY == 0);
    CHECK("FONT-02", infos[2].bitmapHeight - infos[2].bearingY == 0);
    CHECK("FONT-02", infos[4].bitmapHeight - infos[4].bearingY == 0);
    CHECK("FONT-02", infos[5].bitmapHeight - infos[5].bearingY == 0);
    // Descender 'g' extends below baseline by (descent - 1) == 3px.
    CHECK("FONT-02", infos[3].bitmapHeight - infos[3].bearingY == 3);
    // CJK '暂' top sits at ascent - 1 and bottom at descent - 1.
    CHECK("FONT-02", infos[0].bearingY == 15);
    CHECK("FONT-02", infos[0].bitmapHeight - infos[0].bearingY == 3);

    // Font missing simulation falls back cleanly to missing (found=false, not hostFailed).
    raster.SetFontMissing(true);
    RasterizedGlyphInfo missInfo{};
    GlyphRasterizeRequest req{};
    req.codepoint = 0x6682u;
    req.pixelSize = 20u;
    req.scale = 1.0f;
    CHECK("FONT-02", !raster.RasterizeGlyph(req, scratch, missInfo));
    CHECK("FONT-02", !missInfo.found && !missInfo.hostFailed);
    raster.SetFontMissing(false);

    if (g_failures == failBefore) {
        ++g_passedUnits;
        printf("PASS FONT-02 baseline_cjk_latin_digits_punct=1\n");
    }
}

// ---- FONT-03: Web Canvas-scale rasterizer + empty/failed host bitmap retry ----
void TestFONT03() noexcept {
    const int failBefore = g_failures;
    TestRhiFixture fx;
    CHECK("FONT-03", fx.Init());

    CanvasGlyphRasterizer webRaster(GlyphRasterizerBackend::WebCanvasAdapter, 2.0f);
    CHECK("FONT-03", webRaster.BackendKind() == GlyphRasterizerBackend::DesktopDeterministic);
    UiSystem ui;
    UiSystemConfig cfg{};
    cfg.allocator = fx.allocator;
    cfg.device = fx.device.Get();
    cfg.rasterizer = &webRaster;
    CHECK("FONT-03", ui.Initialize(cfg).IsOk());

    // Canvas scale = 2.0: pixels and logical advance share exact scale.
    const UiTextMetrics m2x = ui.MeasureText(StringView("\xE6\x9A\x82\xE5\x81\x9C A1"), 20, 1.0f).Value();
    CHECK("FONT-03", fabsf(m2x.actualScale - 2.0f) < 1e-4f);
    CHECK("FONT-03", m2x.widthPx == (40 + 40 + 20 + 24 + 24));
    CHECK("FONT-03", m2x.missingCount == 0u);

    // Inject empty/failed host bitmap on codepoint 'B' -> explicit hostRasterizeFailureCount + placeholder!
    webRaster.SetCodepointHostFailure('B', true);
    const UiTextMetrics mFail = ui.MeasureText(StringView("B"), 20, 1.0f).Value();
    CHECK("FONT-03", mFail.missingCount == 1u);
    CHECK("FONT-03", ui.GetAtlas()->Stats().hostRasterizeFailureCount == 1u);
    CHECK("FONT-03", ui.GetAtlas()->Stats().placeholderFallbackCount >= 1u);

    // Clear host failure and retry -> succeeds cleanly!
    webRaster.SetCodepointHostFailure('B', false);
    const UiTextMetrics mRetry = ui.MeasureText(StringView("B"), 20, 1.0f).Value();
    CHECK("FONT-03", mRetry.missingCount == 0u);
    CHECK("FONT-03", mRetry.widthPx == 24);

    ui.Shutdown();
    if (g_failures == failBefore) {
        ++g_passedUnits;
        printf("PASS FONT-03 canvas_2x_width=%d host_fail_retry=1\n", m2x.widthPx);
    }
}

// ---- FONT-04: Multi-page R8Unorm Shelf-Skyline + dirty-rect partial upload + in-flight page lock ----
void TestFONT04() noexcept {
    const int failBefore = g_failures;
    TestRhiFixture fx;
    CHECK("FONT-04", fx.Init());

    DynamicGlyphAtlas atlas;
    GlyphAtlasConfig acfg{};
    acfg.pageWidth = 128u;
    acfg.pageHeight = 128u;
    acfg.maxPages = 2u;
    acfg.paddingPx = 1u;
    CHECK("FONT-04", atlas.Initialize(fx.allocator, acfg, fx.device.Get()).IsOk());

    DesktopGlyphRasterizer raster;
    atlas.BeginFrame(1u);
    for (uint32_t cp = 0x4E00u; cp < 0x4E04u; ++cp) {
        GlyphKey k{1u, cp, 20u, 400u, 1000u, 0u, 1u};
        const AtlasGlyphEntry e = atlas.ResolveGlyph(k, StringView("NovaCJK"), raster);
        CHECK("FONT-04", !e.isPlaceholder && e.atlasX >= 1u && e.atlasY >= 1u);
    }

    // Dirty-rect partial upload MUST upload strictly less than full page (128*128 = 16384 bytes)!
    rhi::SubmissionToken uploadTok1{};
    const Result<uint32_t> up1 = atlas.FlushDirtyUploads(&uploadTok1);
    CHECK("FONT-04", up1.IsOk() && up1.Value() == 1u);
    CHECK("FONT-04", uploadTok1.IsValid());
    CHECK("FONT-04", atlas.Stats().dirtyUploadCount == 1u);
    const uint64_t firstDirtyBytes = atlas.Stats().lastDirtyUploadBytes;
    CHECK("FONT-04", firstDirtyBytes > 0u && firstDirtyBytes < 128u * 128u);

    // Fill page 0 and page 1 completely, then flush so BOTH pages have IN-FLIGHT GPU tokens!
    for (uint32_t cp = 0x4E04u; cp < 0x4E48u; ++cp) {
        GlyphKey k{1u, cp, 20u, 400u, 1000u, 0u, 1u};
        (void)atlas.ResolveGlyph(k, StringView("NovaCJK"), raster);
    }
    CHECK("FONT-04", atlas.Stats().activePageCount == 2u);
    rhi::SubmissionToken uploadTok2{};
    CHECK("FONT-04", atlas.FlushDirtyUploads(&uploadTok2).IsOk());
    CHECK("FONT-04", atlas.IsPageInFlight(0u) || atlas.IsPageInFlight(1u));
    // Ensure BOTH pages carry an in-flight token.
    atlas.NotifyPageSubmitted(0u, uploadTok2);
    atlas.NotifyPageSubmitted(1u, uploadTok2);
    CHECK("FONT-04", atlas.IsPageInFlight(0u) && atlas.IsPageInFlight(1u));

    // Advance frame so pages are NOT pinned in current frame, yet STILL in-flight on GPU -> MUST NOT evict!
    atlas.BeginFrame(2u);
    const uint32_t gen0Before = atlas.PageGeneration(0u);
    const uint32_t gen1Before = atlas.PageGeneration(1u);
    bool sawBlocked = false;
    for (uint32_t cp = 0x5000u; cp < 0x5040u; ++cp) {
        GlyphKey k{1u, cp, 20u, 400u, 1000u, 0u, 1u};
        bool evicted = false;
        const AtlasGlyphEntry e = atlas.ResolveGlyph(k, StringView("NovaCJK"), raster, &evicted);
        CHECK("FONT-04", !evicted);
        if (e.isPlaceholder) {
            sawBlocked = true;
            break;
        }
    }
    CHECK("FONT-04", sawBlocked);
    CHECK("FONT-04", atlas.Stats().pagesEvicted == 0u);
    CHECK("FONT-04", atlas.Stats().inFlightEvictionBlockedCount > 0u);
    CHECK("FONT-04", atlas.Stats().atlasFullCount > 0u);
    CHECK("FONT-04", atlas.PageGeneration(0u) == gen0Before && atlas.PageGeneration(1u) == gen1Before);

    const uint64_t inFlightBlocked = atlas.Stats().inFlightEvictionBlockedCount;
    atlas.Shutdown();
    if (g_failures == failBefore) {
        ++g_passedUnits;
        printf("PASS FONT-04 dirty_bytes=%llu full_page=16384 inflight_blocked=%llu\n",
               static_cast<unsigned long long>(firstDirtyBytes), static_cast<unsigned long long>(inFlightBlocked));
    }
}

// ---- FONT-05: Idle page eviction bumps pageGeneration & RmlUi GetVersion(), rotating CJK/ASCII > 2 pages ----
void TestFONT05() noexcept {
    const int failBefore = g_failures;
    TestRhiFixture fx;
    CHECK("FONT-05", fx.Init());

    UiSystem ui;
    UiSystemConfig cfg{};
    cfg.allocator = fx.allocator;
    cfg.device = fx.device.Get();
    cfg.graphics2D = &fx.g2d;
    cfg.atlasConfig.pageWidth = 128u;
    cfg.atlasConfig.pageHeight = 128u;
    cfg.atlasConfig.maxPages = 2u;
    cfg.atlasConfig.paddingPx = 1u;
    CHECK("FONT-05", ui.Initialize(cfg).IsOk());
    CHECK("FONT-05", ui.SetMemoryFile(StringView("simple.rcss"), StringView(kSimpleRcss)).IsOk());

    const UiContextHandle ctx = ui.CreateContext(StringView("font05_ctx"), 800, 600, 1.0f).Value();
    CHECK("FONT-05", ui.CreateDataModel(ctx, StringView("screen")).IsOk());
    CHECK("FONT-05", ui.RegisterFieldText(ctx, StringView("screen"), StringView("body_text"),
                                          StringView("\xE9\xA6\x96\xE5\xB1\x8F\xE8\x8F\x9C\xE5\x8D\x95 HUD 01")).IsOk());

    const char* rml =
        "<rml><head><link type=\"text/rcss\" href=\"simple.rcss\"/></head>"
        "<body data-model=\"screen\"><div id=\"lbl\">{{ body_text }}</div></body></rml>";
    CHECK("FONT-05", ui.LoadDocumentFromMemory(ctx, StringView(rml), StringView("font05.rml")).IsOk());
    CHECK("FONT-05", ui.UpdateContext(ctx).IsOk());
    fx.g2d.BeginFrame();
    CHECK("FONT-05", ui.RenderContext(ctx, &fx.g2d).IsOk());
    ui.NotifyBatchSubmitted({}, true); // Discard unsubmitted fixture draws.
    rhi::SubmissionToken tok{};
    CHECK("FONT-05", ui.FlushAtlasUploads(&tok).IsOk());
    fx.device->CompleteAllSubmissions();

    const int32_t fontVerStart = ui.GetPrimaryFontVersion(20);
    const uint64_t genCallsStart = ui.GetContextStats(ctx).generateStringCalls;

    // Rotate 6 distinct CJK screens (24 unique CJK codepoints each = 144 > 2 pages of 128x128 @ 20px!).
    for (int screenIdx = 0; screenIdx < 6; ++screenIdx) {
        char utf8Buf[128]{};
        size_t pos = 0u;
        const uint32_t baseCp = 0x4E10u + static_cast<uint32_t>(screenIdx * 24);
        for (uint32_t j = 0; j < 24u; ++j) {
            uint8_t enc[4]{};
            const uint32_t n = EncodeUtf8(baseCp + j, enc);
            if (pos + n + 1u < sizeof(utf8Buf)) {
                memcpy(utf8Buf + pos, enc, n);
                pos += n;
            }
        }
        utf8Buf[pos] = '\0';
        CHECK("FONT-05",
              ui.SetFieldText(ctx, StringView("screen"), StringView("body_text"), StringView(utf8Buf, pos)).IsOk());
        CHECK("FONT-05", ui.UpdateContext(ctx).IsOk());
        fx.g2d.BeginFrame();
        CHECK("FONT-05", ui.RenderContext(ctx, &fx.g2d).IsOk());
        ui.NotifyBatchSubmitted({}, true); // Discard unsubmitted fixture draws.
        rhi::SubmissionToken screenTok{};
        CHECK("FONT-05", ui.FlushAtlasUploads(&screenTok).IsOk());
        fx.device->CompleteAllSubmissions();
    }

    const GlyphAtlasStats stMid = ui.GetAtlas()->Stats();
    CHECK("FONT-05", stMid.pagesEvicted >= 1u);
    CHECK("FONT-05", stMid.pageGenerationBumps >= 1u);
    CHECK("FONT-05", ui.GetPrimaryFontVersion(20) > fontVerStart);
    CHECK("FONT-05", ui.GetContextStats(ctx).generateStringCalls > genCallsStart);

    // Return to initial screen -> zero missing glyphs, bounded live count!
    const StringView initialText("\xE9\xA6\x96\xE5\xB1\x8F\xE8\x8F\x9C\xE5\x8D\x95 HUD 01");
    CHECK("FONT-05", ui.SetFieldText(ctx, StringView("screen"), StringView("body_text"), initialText).IsOk());
    CHECK("FONT-05", ui.UpdateContext(ctx).IsOk());
    fx.g2d.BeginFrame();
    CHECK("FONT-05", ui.RenderContext(ctx, &fx.g2d).IsOk());
    ui.NotifyBatchSubmitted({}, true); // Discard unsubmitted fixture draws.
    const UiTextMetrics retMetrics = ui.MeasureText(initialText, 20, 1.0f).Value();
    CHECK("FONT-05", retMetrics.missingCount == 0u);
    CHECK("FONT-05", ui.GetAtlas()->Stats().activePageCount <= 2u);

    const int32_t fontVerEnd = ui.GetPrimaryFontVersion(20);
    ui.Shutdown();
    if (g_failures == failBefore) {
        ++g_passedUnits;
        printf("PASS FONT-05 evicted=%llu font_ver=%d return_missing=0\n",
               static_cast<unsigned long long>(stMid.pagesEvicted), fontVerEnd);
    }
}

// ---- FONT-06: IME preedit separation + failed theme swap preserves input value & focus ----
void TestFONT06() noexcept {
    const int failBefore = g_failures;
    TestRhiFixture fx;
    CHECK("FONT-06", fx.Init());

    UiSystem ui;
    UiSystemConfig cfg{};
    cfg.allocator = fx.allocator;
    cfg.device = fx.device.Get();
    CHECK("FONT-06", ui.Initialize(cfg).IsOk());

    const char* lightCss = "body { font-family: NovaCJK; font-size: 20px; background-color: #ffffff; }\n"
                           "#name_field { display: block; width: 220px; height: 36px; }\n";
    const char* darkCss = "body { font-family: NovaCJK; font-size: 20px; background-color: #111111; color: #eeeeee; }\n"
                          "#name_field { display: block; width: 220px; height: 36px; }\n";
    const char* rml = "<rml><head><link type=\"text/rcss\" href=\"light.rcss\"/></head>"
                      "<body><div id=\"name_field\" value=\"\xE7\x8E\xA9\xE5\xAE\xB6\">\xE7\x8E\xA9\xE5\xAE\xB6</div></body></rml>";

    CHECK("FONT-06", ui.SetMemoryFile(StringView("light.rcss"), StringView(lightCss)).IsOk());
    CHECK("FONT-06", ui.SetMemoryFile(StringView("dark.rcss"), StringView(darkCss)).IsOk());

    const UiContextHandle ctx = ui.CreateContext(StringView("font06_ctx"), 800, 600, 1.0f).Value();
    const UiDocumentHandle doc = ui.LoadDocumentFromMemory(ctx, StringView(rml), StringView("ime.rml")).Value();
    CHECK("FONT-06", ui.UpdateContext(ctx).IsOk());

    const UiElementHandle field = ui.FindElementById(ctx, doc, StringView("name_field")).Value();
    CHECK("FONT-06", ui.FocusElement(field).IsOk());
    CHECK("FONT-06", !ui.WantsTextInput(ctx)); // A focused div is not a native text field.
    CHECK("FONT-06", ui.TextInputGeneration(ctx) == 0u);

    // Begin IME composition: preedit MUST stay strictly separate from committed value!
    CHECK("FONT-06", ui.ImeSetComposition(ctx, StringView("wanjia")).IsOk());
    const UiImeState composing = ui.GetImeState(ctx);
    CHECK("FONT-06", composing.composing);
    CHECK("FONT-06", composing.preeditText.Equals(StringView("wanjia")));
    CHECK("FONT-06", composing.committedValue.Equals(StringView("\xE7\x8E\xA9\xE5\xAE\xB6")));
    CHECK("FONT-06", composing.focusedElementId.Equals(StringView("name_field")));

    // Failed theme swap (malformed RCSS) MUST preserve input text, preedit, and focus!
    const Result<void> badTheme = ui.ApplyThemeStylesheet(ctx, doc, StringView("body { color "), true);
    CHECK("FONT-06", badTheme.IsErr() && badTheme.Code() == ErrorCode::CompileFailed);
    const UiImeState afterBadTheme = ui.GetImeState(ctx);
    CHECK("FONT-06", afterBadTheme.committedValue.Equals(StringView("\xE7\x8E\xA9\xE5\xAE\xB6")));
    CHECK("FONT-06", afterBadTheme.preeditText.Equals(StringView("wanjia")));
    CHECK("FONT-06", afterBadTheme.focusedElementId.Equals(StringView("name_field")));

    // Commit IME text and apply valid dark theme -> committed text & focus preserved!
    CHECK("FONT-06", ui.ImeCommitComposition(ctx, StringView("\xE4\xB8\x80")).IsOk());
    const UiImeState committed = ui.GetImeState(ctx);
    CHECK("FONT-06", !committed.composing && committed.preeditText.IsEmpty());
    CHECK("FONT-06", committed.committedValue.Equals(StringView("\xE7\x8E\xA9\xE5\xAE\xB6\xE4\xB8\x80")));

    CHECK("FONT-06", ui.ApplyThemeStylesheet(ctx, doc, StringView("dark.rcss"), false).IsOk());
    CHECK("FONT-06", ui.UpdateContext(ctx).IsOk());
    const UiImeState afterDarkTheme = ui.GetImeState(ctx);
    CHECK("FONT-06", afterDarkTheme.committedValue.Equals(StringView("\xE7\x8E\xA9\xE5\xAE\xB6\xE4\xB8\x80")));
    CHECK("FONT-06", afterDarkTheme.focusedElementId.Equals(StringView("name_field")));

    const auto editDoc = ui.LoadDocumentFromMemory(
        ctx,
        StringView("<rml><head><link type=\"text/rcss\" href=\"light.rcss\"/></head>"
                   "<body><input type=\"text\" id=\"editable\" style=\"width: 200px; height: 30px;\"/>"
                   "<input type=\"text\" id=\"second\"/>"
                   "<input type=\"text\" readonly=\"readonly\" id=\"locked\"/>"
                   "<textarea id=\"notes\" style=\"width: 240px; height: 100px;\"></textarea>"
                   "<input type=\"checkbox\" id=\"toggle\"/></body></rml>"),
        StringView("edit.rml"));
    CHECK("FONT-06", editDoc.IsOk());
    CHECK("FONT-06", ui.UpdateContext(ctx).IsOk());
    float caretX = 0, caretY = 0, lineHeight = 0;
    for (const char* id : {"locked", "toggle", "editable"}) {
        const auto elem = ui.FindElementById(ctx, editDoc.Value(), StringView(id));
        CHECK("FONT-06", elem.IsOk() && ui.FocusElement(elem.Value()).IsOk());
        CHECK("FONT-06", ui.WantsTextInput(ctx) == (StringView(id) == StringView("editable")));
        CHECK("FONT-06", ui.QueryTextCaret(ctx, caretX, caretY, lineHeight) == ui.WantsTextInput(ctx));
    }
    CHECK("FONT-06", lineHeight > 0);
    const uint64_t firstGeneration = ui.TextInputGeneration(ctx);
    CHECK("FONT-06", firstGeneration != 0u);
    CHECK("FONT-06", ui.ImeSetComposition(ctx, StringView("ni")).IsOk());
    char tooLong[256];
    memset(tooLong, 'a', sizeof(tooLong));
    CHECK("FONT-06", ui.ImeSetComposition(ctx, StringView(tooLong, 128u)).Code() == ErrorCode::OutOfCapacity);
    CHECK("FONT-06", ui.ImeCommitComposition(ctx, StringView(tooLong, sizeof(tooLong))).Code() == ErrorCode::OutOfCapacity);
    CHECK("FONT-06", ui.GetImeState(ctx).preeditText.Equals(StringView("ni")));
    CHECK("FONT-06", ui.ImeCancelComposition(ctx).IsOk());
    CHECK("FONT-06", !ui.GetImeState(ctx).composing);
    const float beforeTyping = caretX;
    CHECK("FONT-06", ui.ProcessTextInput(ctx, StringView("A")).IsOk());
    CHECK("FONT-06", ui.QueryTextCaret(ctx, caretX, caretY, lineHeight) && caretX > beforeTyping);
    CHECK("FONT-06", ui.ImeSetComposition(ctx, StringView("ni")).IsOk());
    CHECK("FONT-06", ui.ImeCommitComposition(ctx, StringView("\xE4\xBD\xA0")).IsOk());
    CHECK("FONT-06", ui.GetImeState(ctx).committedValue.Equals(StringView("A\xE4\xBD\xA0")));

    // A malformed update must leave the pending composition retryable.
    CHECK("FONT-06", ui.ImeSetComposition(ctx, StringView("hao")).IsOk());
    CHECK("FONT-06", ui.ImeSetComposition(ctx, StringView("x\0y", 3u)).Code() == ErrorCode::InvalidArgument);
    CHECK("FONT-06", ui.ImeCommitComposition(ctx, StringView("\xE4\xBD", 2u)).Code() == ErrorCode::InvalidArgument);
    CHECK("FONT-06", ui.GetImeState(ctx).preeditText.Equals(StringView("hao")));
    CHECK("FONT-06", ui.ImeCommitComposition(ctx, StringView("\xE5\xA5\xBD")).IsOk());
    CHECK("FONT-06", ui.GetImeState(ctx).committedValue.Equals(StringView("A\xE4\xBD\xA0\xE5\xA5\xBD")));

    // Composition belongs to the original control. Neither a late commit nor
    // its retry may insert into the newly focused control.
    const auto second = ui.FindElementById(ctx, editDoc.Value(), StringView("second"));
    const auto locked = ui.FindElementById(ctx, editDoc.Value(), StringView("locked"));
    CHECK("FONT-06", ui.ImeSetComposition(ctx, StringView("old")).IsOk());
    CHECK("FONT-06", ui.TextInputGeneration(ctx) == firstGeneration);
    CHECK("FONT-06", second.IsOk() && ui.FocusElement(second.Value()).IsOk());
    const uint64_t secondGeneration = ui.TextInputGeneration(ctx);
    CHECK("FONT-06", secondGeneration != 0u && secondGeneration != firstGeneration);
    CHECK("FONT-06", !ui.GetImeState(ctx).composing);
    CHECK("FONT-06", ui.ImeCommitComposition(ctx, StringView("X")).IsErr());
    CHECK("FONT-06", ui.ImeCommitComposition(ctx, StringView("X")).IsErr());
    CHECK("FONT-06", ui.GetImeState(ctx).committedValue.IsEmpty());
    CHECK("FONT-06", ui.ProcessTextInput(ctx, StringView("B")).IsOk());
    CHECK("FONT-06", ui.ImeSetComposition(ctx, StringView("new")).IsOk());
    CHECK("FONT-06", ui.ImeCommitComposition(ctx, StringView("Y")).IsOk());
    CHECK("FONT-06", ui.GetImeState(ctx).committedValue.Equals(StringView("BY")));
    CHECK("FONT-06", ui.TextInputGeneration(ctx) == secondGeneration);
    CHECK("FONT-06", locked.IsOk() && ui.FocusElement(locked.Value()).IsOk());
    CHECK("FONT-06", ui.TextInputGeneration(ctx) == 0u);
    CHECK("FONT-06", ui.ImeSetComposition(ctx, StringView("blocked")).IsErr());
    CHECK("FONT-06", ui.ImeCommitComposition(ctx, StringView("Z")).IsErr());
    CHECK("FONT-06", ui.GetImeState(ctx).committedValue.IsEmpty());

    // Returning to A creates another session. A second context with the same
    // element ID must neither take over A's caret nor invalidate it on close.
    const auto first = ui.FindElementById(ctx, editDoc.Value(), StringView("editable"));
    CHECK("FONT-06", first.IsOk() && ui.FocusElement(first.Value()).IsOk());
    const uint64_t returnedGeneration = ui.TextInputGeneration(ctx);
    CHECK("FONT-06", returnedGeneration != 0u && returnedGeneration != firstGeneration &&
                     returnedGeneration != secondGeneration);
    CHECK("FONT-06", ui.QueryTextCaret(ctx, caretX, caretY, lineHeight));
    uint64_t previousOther = 0u;
    for (int reopen = 0; reopen < 2; ++reopen) {
        const auto other = ui.CreateContext(StringView("other_ime"), 800, 600, 1.0f);
        CHECK("FONT-06", other.IsOk());
        if (other.IsErr()) break;
        const auto otherCtx = other.Value();
        const auto otherDoc = ui.LoadDocumentFromMemory(otherCtx, StringView(
            "<rml><head><link type=\"text/rcss\" href=\"light.rcss\"/></head><body>"
            "<input id=\"editable\" type=\"text\" style=\"position:absolute; left:400px; width:200px;\"/>"
            "</body></rml>"), StringView("other_ime.rml"));
        CHECK("FONT-06", otherDoc.IsOk() && ui.UpdateContext(otherCtx).IsOk());
        if (otherDoc.IsErr()) break;
        const auto otherField = ui.FindElementById(otherCtx, otherDoc.Value(), StringView("editable"));
        CHECK("FONT-06", otherField.IsOk() && ui.FocusElement(otherField.Value()).IsOk());
        const uint64_t otherGen = ui.TextInputGeneration(otherCtx);
        CHECK("FONT-06", otherGen != 0u && otherGen != returnedGeneration && otherGen != previousOther);
        previousOther = otherGen;
        float x = 0, y = 0, h = 0;
        CHECK("FONT-06", ui.QueryTextCaret(otherCtx, x, y, h) && x >= 400.0f);
        CHECK("FONT-06", ui.QueryTextCaret(ctx, x, y, h) && x == caretX && y == caretY && h == lineHeight);
        CHECK("FONT-06", ui.ProcessTextInput(ctx, StringView("C")).IsOk());
        CHECK("FONT-06", ui.QueryTextCaret(ctx, x, y, h) && x > caretX && x < 400.0f);
        caretX = x;
        CHECK("FONT-06", ui.QueryTextCaret(otherCtx, x, y, h) && x >= 400.0f);
        CHECK("FONT-06", ui.DestroyContext(otherCtx).IsOk());
        CHECK("FONT-06", ui.TextInputGeneration(otherCtx) == 0u && !ui.QueryTextCaret(otherCtx, x, y, h));
        CHECK("FONT-06", ui.TextInputGeneration(ctx) == returnedGeneration);
        CHECK("FONT-06", ui.QueryTextCaret(ctx, x, y, h) && x == caretX);
    }

    // A single-line Enter submits without adding a newline. The same
    // keys in a textarea must insert one LF on Down, never on Up.
    const float singleX = caretX;
    const float singleY = caretY;
    CHECK("FONT-06", ui.ProcessKeyEvent(ctx, 13u, true).IsOk());
    CHECK("FONT-06", ui.ProcessKeyEvent(ctx, 13u, false).IsOk());
    CHECK("FONT-06", ui.QueryTextCaret(ctx, caretX, caretY, lineHeight) && caretX == singleX && caretY == singleY);
    const auto notes = ui.FindElementById(ctx, editDoc.Value(), StringView("notes"));
    CHECK("FONT-06", notes.IsOk() && ui.FocusElement(notes.Value()).IsOk());
    CHECK("FONT-06", ui.ProcessTextInput(ctx, StringView("A")).IsOk());
    CHECK("FONT-06", ui.QueryTextCaret(ctx, caretX, caretY, lineHeight));
    const float initialY = caretY;
    for (const uint32_t key : {13u, 136u}) {
        CHECK("FONT-06", ui.ProcessKeyEvent(ctx, key, true).IsOk());
        CHECK("FONT-06", ui.ProcessKeyEvent(ctx, key, false).IsOk());
    }
    CHECK("FONT-06", ui.QueryTextCaret(ctx, caretX, caretY, lineHeight) && caretY > initialY);
    for (auto mod : {UiKeyModifier::Ctrl, UiKeyModifier::Alt, UiKeyModifier::Meta}) {
        CHECK("FONT-06", ui.ProcessKeyEventWithModifiers(ctx, 13u, true, static_cast<uint32_t>(mod)).IsOk());
        CHECK("FONT-06", ui.ProcessKeyEvent(ctx, 13u, false).IsOk());
    }
    CHECK("FONT-06", ui.ImeSetComposition(ctx, StringView("ni")).IsOk());
    CHECK("FONT-06", ui.ProcessKeyEvent(ctx, 13u, true).IsOk());
    CHECK("FONT-06", ui.ProcessKeyEvent(ctx, 13u, false).IsOk());
    CHECK("FONT-06", ui.ImeCommitComposition(ctx, StringView("B")).IsOk());
    CHECK("FONT-06", ui.GetImeState(ctx).committedValue.Equals(StringView("A\n\nB")));

    ui.Shutdown();
    CHECK("FONT-06", !ui.WantsTextInput(ctx));
    CHECK("FONT-06", ui.TextInputGeneration(ctx) == 0u);
    CHECK("FONT-06", !ui.QueryTextCaret(ctx, caretX, caretY, lineHeight));
    if (g_failures == failBefore) {
        ++g_passedUnits;
        printf("PASS FONT-06 ime_separated=1 failed_theme_preserved=1\n");
    }
}

// ---- MODEL-01: DataModel reflection field binding + nonexistent field rejection ----
void TestMODEL01() noexcept {
    const int failBefore = g_failures;
    TestRhiFixture fx;
    CHECK("MODEL-01", fx.Init());

    UiSystem ui;
    UiSystemConfig cfg{};
    cfg.allocator = fx.allocator;
    cfg.device = fx.device.Get();
    CHECK("MODEL-01", ui.Initialize(cfg).IsOk());
    CHECK("MODEL-01", ui.SetMemoryFile(StringView("simple.rcss"), StringView(kSimpleRcss)).IsOk());

    const UiContextHandle ctx = ui.CreateContext(StringView("model01_ctx"), 800, 600, 1.0f).Value();
    CHECK("MODEL-01", ui.CreateDataModel(ctx, StringView("player")).IsOk());
    CHECK("MODEL-01", ui.RegisterFieldInt32(ctx, StringView("player"), StringView("score"), 0).IsOk());
    CHECK("MODEL-01", ui.RegisterFieldInt32(ctx, StringView("player"), StringView("hp"), 100).IsOk());
    CHECK("MODEL-01", ui.RegisterFieldBool(ctx, StringView("player"), StringView("alive"), true).IsOk());
    CHECK("MODEL-01",
          ui.RegisterFieldText(ctx, StringView("player"), StringView("score_label"), StringView("\xE5\xBE\x97\xE5\x88\x86")).IsOk());

    const char* rml =
        "<rml><head><link type=\"text/rcss\" href=\"simple.rcss\"/></head>"
        "<body data-model=\"player\">"
        "<div id=\"score_el\">{{ score_label }} {{ score }}</div>"
        "<div id=\"hp_el\">HP {{ hp }}</div>"
        "<div id=\"game_over\" data-if=\"!alive\">GAME OVER</div>"
        "</body></rml>";
    const UiDocumentHandle doc = ui.LoadDocumentFromMemory(ctx, StringView(rml), StringView("m1.rml")).Value();
    CHECK("MODEL-01", ui.UpdateContext(ctx).IsOk());

    UiDomSnapshot snap1{};
    CHECK("MODEL-01", ui.CaptureDomSnapshot(ctx, doc, fx.allocator, snap1).IsOk());
    const UiDomNodeSnapshot* scoreBefore = snap1.FindById(StringView("score_el"));
    const UiDomNodeSnapshot* gameOverBefore = snap1.FindById(StringView("game_over"));
    CHECK("MODEL-01", scoreBefore != nullptr && scoreBefore->text.Equals(StringView("\xE5\xBE\x97\xE5\x88\x86 0")));
    CHECK("MODEL-01", gameOverBefore == nullptr || !gameOverBefore->visible);

    const auto stable = ui.GetContextStats(ctx);
    CHECK("MODEL-01", ui.SetFieldText(ctx, "player", "score_label", "candidate").IsOk());
    CHECK("MODEL-01", ui.SetFieldInt32(ctx, "player", "score", 48).IsOk());
    ui.DiscardPendingFields(ctx);
    CHECK("MODEL-01", ui.SetFieldText(ctx, "player", "score_label", StringView("\xE5\xBE", 2)).IsErr());
    CHECK("MODEL-01", ui.SetFieldText(ctx, "player", "score_label", StringView("x\0y", 3)).IsErr());
    char full[16385];
    memset(full, 'x', sizeof(full));
    CHECK("MODEL-01", ui.RegisterFieldText(ctx, "player", "oversize", StringView(full, 16385)).IsErr());
    CHECK("MODEL-01", ui.SetFieldText(ctx, "player", "score_label", StringView(full, 16385)).IsErr());
    CHECK("MODEL-01", ui.SetFieldText(ctx, "player", "score_label", StringView(full, 256)).IsOk());
    CHECK("MODEL-01", ui.SetFieldText(ctx, "player", "score_label", "\xE5\xBE\x97\xE5\x88\x86").IsOk());
    CHECK("MODEL-01", ui.UpdateContext(ctx).IsOk());
    CHECK("MODEL-01", ui.GetContextStats(ctx).dirtyNotifications == stable.dirtyNotifications);
    CHECK("MODEL-01", ui.GetContextStats(ctx).updatePassCount == stable.updatePassCount);

    // Mutate bound fields -> rendered DOM refreshes cleanly!
    CHECK("MODEL-01", ui.SetFieldInt32(ctx, StringView("player"), StringView("score"), 240).IsOk());
    CHECK("MODEL-01", ui.SetFieldInt32(ctx, StringView("player"), StringView("hp"), 0).IsOk());
    CHECK("MODEL-01", ui.SetFieldBool(ctx, StringView("player"), StringView("alive"), false).IsOk());
    CHECK("MODEL-01", ui.UpdateContext(ctx).IsOk());

    UiDomSnapshot snap2{};
    CHECK("MODEL-01", ui.CaptureDomSnapshot(ctx, doc, fx.allocator, snap2).IsOk());
    const UiDomNodeSnapshot* scoreAfter = snap2.FindById(StringView("score_el"));
    const UiDomNodeSnapshot* hpAfter = snap2.FindById(StringView("hp_el"));
    const UiDomNodeSnapshot* gameOverAfter = snap2.FindById(StringView("game_over"));
    CHECK("MODEL-01", scoreAfter != nullptr && scoreAfter->text.Equals(StringView("\xE5\xBE\x97\xE5\x88\x86 240")));
    CHECK("MODEL-01", hpAfter != nullptr && hpAfter->text.Equals(StringView("HP 0")));
    CHECK("MODEL-01", gameOverAfter != nullptr && gameOverAfter->visible);

    // Two generations, same model name. Late writes must never bind to the new document.
    const auto reused = ui.CreateContext("reused", 320, 200).Value();
    const char* digest = "abcdef0123456789abcdef0123456789abcdef0123456789abcdef0123456789";
    const UiProperty property{88, "Float32", 0, 8u, "1.5"};
    const UiBinding binding{88, "meters", "length", "Float32", 0, UiFieldType::Float32};
    UiBindingError error;
    const auto mount = [&](StringView rml) {
        return ui.LoadBoundDocument(reused, rml, "meters.rml", digest, digest, {&property, 1}, {&binding, 1}, {}, error);
    };
    const auto missingFont = mount("<rml><head></head><body data-model='meters'><div>{{length}}</div></body></rml>");
    CHECK("MODEL-01", missingFont.Code() == ErrorCode::CompileFailed);
    const char* valid = "<rml><head><link type=\"text/rcss\" href=\"simple.rcss\"/></head>"
                        "<body data-model=\"meters\"><div>{{length}}</div></body></rml>";
    const auto first = mount(valid);
    if (!first) printf("meters activation rejected code=%u field=%s\n", static_cast<unsigned>(first.Code()), error.field.CStr());
    CHECK("MODEL-01", first && ui.UpdateContext(reused));
    if (first) {
        CHECK("MODEL-01", ui.SetBoundFloat32(first.Value(), 88, 5.0f).IsOk());
        CHECK("MODEL-01", ui.CloseDocument(reused, first.Value()).IsOk());
        const auto second = mount(valid);
        CHECK("MODEL-01", second && second.Value() != first.Value() && ui.UpdateContext(reused));
        CHECK("MODEL-01", ui.SetBoundFloat32(first.Value(), 88, 9.0f).IsErr());
        if (second) {
            CHECK("MODEL-01", ui.SetBoundFloat32(second.Value(), 88, 5.0f).IsOk());
            CHECK("MODEL-01", ui.SetBoundFloat32(second.Value(), 88, 1.5f).IsOk());
            CHECK("MODEL-01", ui.UpdateContext(reused) && ui.GetContextStats(reused).dirtyNotifications == 0);
        }
    }
    CHECK("MODEL-01", ui.DestroyContext(reused).IsOk());

    // Counterexample: mutating nonexistent/unregistered field MUST be explicitly rejected!
    const Result<void> badField = ui.SetFieldInt32(ctx, StringView("player"), StringView("mana_missing"), 42);
    CHECK("MODEL-01", badField.IsErr() && badField.Code() == ErrorCode::NotFound);

    ui.Shutdown();
    if (g_failures == failBefore) {
        ++g_passedUnits;
        printf("PASS MODEL-01 bound_refreshed=1 unregistered_rejected=1\n");
    }
}

// ---- MODEL-02: Upstream action events to Stage::First + same-step deduplication ----
void TestMODEL02() noexcept {
    const int failBefore = g_failures;
    TestRhiFixture fx;
    CHECK("MODEL-02", fx.Init());

    UiSystem ui;
    UiSystemConfig cfg{};
    cfg.allocator = fx.allocator;
    cfg.device = fx.device.Get();
    CHECK("MODEL-02", ui.Initialize(cfg).IsOk());
    CHECK("MODEL-02", ui.SetMemoryFile(StringView("simple.rcss"), StringView(kSimpleRcss)).IsOk());

    const UiContextHandle ctx = ui.CreateContext(StringView("model02_ctx"), 800, 600, 1.0f).Value();
    CHECK("MODEL-02", ui.CreateDataModel(ctx, StringView("actions")).IsOk());
    CHECK("MODEL-02", ui.BindActionCallback(ctx, StringView("actions"), StringView("restart_game"), 101u).IsOk());

    const char* rml =
        "<rml><head><link type=\"text/rcss\" href=\"simple.rcss\"/></head>"
        "<body data-model=\"actions\"><div class=\"panel\">"
        "<button id=\"btn_restart\" data-event-click=\"restart_game(42)\">Restart</button>"
        "</div></body></rml>";
    const UiDocumentHandle doc = ui.LoadDocumentFromMemory(ctx, StringView(rml), StringView("m2.rml")).Value();
    CHECK("MODEL-02", ui.UpdateContext(ctx).IsOk());

    const UiElementHandle btn = ui.FindElementById(ctx, doc, StringView("btn_restart")).Value();
    const UiRectI rect = ui.GetElementRect(btn).Value();

    CHECK("MODEL-02", ui.SetDispatchContext(ctx, 777u, 12u, 9001u).IsOk());
    CHECK("MODEL-02", ui.BeginStep(ctx, 12u).IsOk());

    // Dispatch click TWICE in the same step (tick 12) -> MUST be deduplicated and delivered ONCE!
    CHECK("MODEL-02", ui.ProcessPointerClick(ctx, rect.CenterX(), rect.CenterY(), 10u).Value());
    CHECK("MODEL-02", ui.ProcessPointerClick(ctx, rect.CenterX(), rect.CenterY(), 11u).Value());

    const Span<const UiActionEvent> pending = ui.PendingActionEvents(ctx);
    CHECK("MODEL-02", pending.Size() == 1u);
    CHECK("MODEL-02", ui.GetContextStats(ctx).duplicateActionEventsDropped == 1u);
    if (pending.Size() == 1u) {
        CHECK("MODEL-02", pending[0].worldKey == 777u);
        CHECK("MODEL-02", pending[0].targetTick == 12u);
        CHECK("MODEL-02", pending[0].entityRef == 9001u);
        CHECK("MODEL-02", pending[0].actionId == 101u);
        CHECK("MODEL-02", pending[0].targetStage == UiDispatchStage::First);
        CHECK("MODEL-02", pending[0].arg.type == UiActionArgType::Int64 && pending[0].arg.intValue == 42);
        CHECK("MODEL-02", pending[0].sourceElementId.Equals(StringView("btn_restart")));
    }

    UiActionEvent drained[4]{};
    CHECK("MODEL-02", ui.DrainActionEvents(ctx, Span<UiActionEvent>(drained, 4u)) == 1u);
    CHECK("MODEL-02", ui.PendingActionEvents(ctx).IsEmpty());

    // Next step (tick 13) delivers cleanly again.
    CHECK("MODEL-02", ui.BeginStep(ctx, 13u).IsOk());
    CHECK("MODEL-02", ui.ProcessPointerClick(ctx, rect.CenterX(), rect.CenterY(), 12u).Value());
    CHECK("MODEL-02", ui.PendingActionEvents(ctx).Size() == 1u);

    ui.Shutdown();
    if (g_failures == failBefore) {
        ++g_passedUnits;
        printf("PASS MODEL-02 stage_first=1 dedup_dropped=1\n");
    }
}

// ---- MODEL-03: Generational script element handles + immediate invalidation on document close ----
void TestMODEL03() noexcept {
    const int failBefore = g_failures;
    TestRhiFixture fx;
    CHECK("MODEL-03", fx.Init());

    UiSystem ui;
    UiSystemConfig cfg{};
    cfg.allocator = fx.allocator;
    cfg.device = fx.device.Get();
    CHECK("MODEL-03", ui.Initialize(cfg).IsOk());
    CHECK("MODEL-03", ui.SetMemoryFile(StringView("simple.rcss"), StringView(kSimpleRcss)).IsOk());

    const UiContextHandle ctx = ui.CreateContext(StringView("model03_ctx"), 800, 600, 1.0f).Value();
    const UiDocumentHandle doc = ui.LoadDocumentFromMemory(ctx, StringView(kSimpleRml), StringView("m3.rml")).Value();
    CHECK("MODEL-03", ui.UpdateContext(ctx).IsOk());

    const UiElementHandle title = ui.FindElementById(ctx, doc, StringView("title")).Value();
    CHECK("MODEL-03", title.IsValid());
    CHECK("MODEL-03", ui.SetElementText(title, StringView("ScriptUpdated")).IsOk());
    CHECK("MODEL-03", ui.UpdateContext(ctx).IsOk());

    UiFixedText<256> readBack{};
    CHECK("MODEL-03", ui.GetElementText(title, readBack).IsOk());
    CHECK("MODEL-03", readBack.Equals(StringView("ScriptUpdated")));

    // Closing document MUST immediately invalidate all script element handles!
    CHECK("MODEL-03", ui.CloseDocument(ctx, doc).IsOk());
    CHECK("MODEL-03", ui.SetElementText(title, StringView("StaleWrite")).Code() == ErrorCode::StaleLease);
    CHECK("MODEL-03", ui.GetElementText(title, readBack).Code() == ErrorCode::StaleLease);
    CHECK("MODEL-03", ui.GetElementRect(title).Code() == ErrorCode::StaleLease);
    CHECK("MODEL-03", ui.FindElementById(ctx, doc, StringView("title")).Code() == ErrorCode::StaleLease);

    ui.Shutdown();
    if (g_failures == failBefore) {
        ++g_passedUnits;
        printf("PASS MODEL-03 handle_mutate=1 stale_after_close_rejected=1\n");
    }
}

// ---- MODEL-04: Observable DOM snapshot exporter + hidden elements reject clicks ----
void TestMODEL04() noexcept {
    const int failBefore = g_failures;
    TestRhiFixture fx;
    CHECK("MODEL-04", fx.Init());

    UiSystem ui;
    UiSystemConfig cfg{};
    cfg.allocator = fx.allocator;
    cfg.device = fx.device.Get();
    CHECK("MODEL-04", ui.Initialize(cfg).IsOk());

    const char* rcss =
        "body { font-family: NovaCJK; font-size: 20px; width: 100%; height: 100%; }\n"
        "#btn_vis { display: block; position: absolute; left: 20px; top: 20px; width: 160px; height: 48px; }\n"
        "#btn_none { display: none; position: absolute; left: 20px; top: 90px; width: 160px; height: 48px; }\n"
        "#btn_hidden { display: block; visibility: hidden; position: absolute; left: 20px; top: 160px; width: 160px; height: 48px; }\n";
    const char* rml =
        "<rml><head><link type=\"text/rcss\" href=\"m4.rcss\"/></head>"
        "<body data-model=\"m4\">"
        "<button id=\"btn_vis\" data-event-click=\"fire(1)\">Visible</button>"
        "<button id=\"btn_none\" data-event-click=\"fire(2)\">None</button>"
        "<button id=\"btn_hidden\" data-event-click=\"fire(3)\">Hidden</button>"
        "</body></rml>";

    CHECK("MODEL-04", ui.SetMemoryFile(StringView("m4.rcss"), StringView(rcss)).IsOk());

    const UiContextHandle ctx = ui.CreateContext(StringView("model04_ctx"), 800, 600, 1.0f).Value();
    CHECK("MODEL-04", ui.CreateDataModel(ctx, StringView("m4")).IsOk());
    CHECK("MODEL-04", ui.BindActionCallback(ctx, StringView("m4"), StringView("fire"), 200u).IsOk());

    const UiDocumentHandle doc = ui.LoadDocumentFromMemory(ctx, StringView(rml), StringView("m4.rml")).Value();
    CHECK("MODEL-04", ui.UpdateContext(ctx).IsOk());

    UiDomSnapshot snap{};
    CHECK("MODEL-04", ui.CaptureDomSnapshot(ctx, doc, fx.allocator, snap).IsOk());
    CHECK("MODEL-04", snap.layoutVersion > 0u);

    const UiDomNodeSnapshot* nVis = snap.FindById(StringView("btn_vis"));
    const UiDomNodeSnapshot* nNone = snap.FindById(StringView("btn_none"));
    const UiDomNodeSnapshot* nHidden = snap.FindById(StringView("btn_hidden"));
    CHECK("MODEL-04", nVis != nullptr && nVis->visible && nVis->clickable);
    CHECK("MODEL-04", nVis->hitRect.x == 20 && nVis->hitRect.y == 20 && nVis->hitRect.width == 160 &&
                          nVis->hitRect.height == 48);
    CHECK("MODEL-04", nNone != nullptr && !nNone->visible && !nNone->clickable);
    CHECK("MODEL-04", nHidden != nullptr && !nHidden->visible && !nHidden->clickable);

    // Click hidden (visibility:hidden) & display:none regions -> MUST reject and emit ZERO events!
    CHECK("MODEL-04", ui.BeginStep(ctx, 1u).IsOk());
    CHECK("MODEL-04", !ui.ProcessPointerClick(ctx, 100, 184).Value()); // inside #btn_hidden
    CHECK("MODEL-04", !ui.ProcessPointerClick(ctx, 100, 114).Value()); // where #btn_none would be
    CHECK("MODEL-04", ui.PendingActionEvents(ctx).IsEmpty());
    CHECK("MODEL-04", ui.GetContextStats(ctx).hiddenClickRejections >= 1u);

    // Click visible button -> accepted and emits event!
    CHECK("MODEL-04", ui.ProcessPointerClick(ctx, nVis->hitRect.CenterX(), nVis->hitRect.CenterY()).Value());
    CHECK("MODEL-04", ui.PendingActionEvents(ctx).Size() == 1u);
    CHECK("MODEL-04", ui.PendingActionEvents(ctx)[0].arg.intValue == 1);

    const uint64_t hiddenRej = ui.GetContextStats(ctx).hiddenClickRejections;
    ui.Shutdown();
    if (g_failures == failBefore) {
        ++g_passedUnits;
        printf("PASS MODEL-04 layout_ver=%llu visible=%u hidden_rejected=%llu\n",
               static_cast<unsigned long long>(snap.layoutVersion), snap.visibleCount,
               static_cast<unsigned long long>(hiddenRej));
    }
}

// ---- HUD-01 & HUD-02: Chinese/ASCII pause menu @ tick 60, 120 zero-step frames, resume 61, key capture & modal ----
void TestHUD01_And_HUD02() noexcept {
    const int failBefore = g_failures;
    TestRhiFixture fx;
    CHECK("HUD-01", fx.Init());

    UiSystem ui;
    UiSystemConfig cfg{};
    cfg.allocator = fx.allocator;
    cfg.device = fx.device.Get();
    cfg.graphics2D = &fx.g2d;
    CHECK("HUD-01", ui.Initialize(cfg).IsOk());

    const char* hudRcss =
        "body { font-family: NovaCJK; font-size: 20px; width: 100%; height: 100%; }\n"
        "#hud_top { display: block; position: absolute; left: 16px; top: 16px; width: 420px; height: 36px; }\n"
        "#modal_backdrop { display: block; position: absolute; left: 0px; top: 0px; width: 720px; height: 1280px; background-color: rgba(0,0,0,160); }\n"
        "#pause_box { display: block; position: absolute; left: 160px; top: 320px; width: 400px; height: 300px; background-color: #1f2b3d; }\n"
        "#btn_sfx { display: block; position: absolute; left: 200px; top: 400px; width: 280px; height: 52px; }\n"
        "#btn_resume { display: block; position: absolute; left: 200px; top: 472px; width: 280px; height: 52px; }\n";

    const char* hudRml =
        "<rml><head><link type=\"text/rcss\" href=\"pause.rcss\"/></head>"
        "<body data-model=\"game_hud\">"
        "<div id=\"hud_top\">\xE5\xBE\x97\xE5\x88\x86 {{ score }} | Tick {{ tick }} | SFX {{ sfx_label }}</div>"
        "<div id=\"modal_backdrop\" data-if=\"paused\">"
        "  <div id=\"pause_box\">\xE6\x9A\x82\xE5\x81\x9C\xE8\x8F\x9C\xE5\x8D\x95 PAUSE</div>"
        "  <button id=\"btn_sfx\" data-event-click=\"toggle_sfx(1)\">\xE9\x9F\xB3\xE6\x95\x88\xE5\xBC\x80\xE5\x85\xB3 SFX</button>"
        "  <button id=\"btn_resume\" data-event-click=\"resume_game(1)\">\xE7\xBB\xA7\xE7\xBB\xAD\xE6\xB8\xB8\xE6\x88\x8F Resume</button>"
        "</div>"
        "</body></rml>";

    CHECK("HUD-01", ui.SetMemoryFile(StringView("pause.rcss"), StringView(hudRcss)).IsOk());

    const UiContextHandle ctx = ui.CreateContext(StringView("hud_ctx"), 720, 1280, 1.0f).Value();
    CHECK("HUD-01", ui.CreateDataModel(ctx, StringView("game_hud")).IsOk());
    CHECK("HUD-01", ui.RegisterFieldInt32(ctx, StringView("game_hud"), StringView("score"), 0).IsOk());
    CHECK("HUD-01", ui.RegisterFieldInt32(ctx, StringView("game_hud"), StringView("tick"), 0).IsOk());
    CHECK("HUD-01", ui.RegisterFieldBool(ctx, StringView("game_hud"), StringView("paused"), false).IsOk());
    CHECK("HUD-01", ui.RegisterFieldText(ctx, StringView("game_hud"), StringView("sfx_label"), StringView("ON")).IsOk());
    CHECK("HUD-01", ui.BindActionCallback(ctx, StringView("game_hud"), StringView("toggle_sfx"), 301u).IsOk());
    CHECK("HUD-01", ui.BindActionCallback(ctx, StringView("game_hud"), StringView("resume_game"), 302u).IsOk());

    const UiDocumentHandle doc = ui.LoadDocumentFromMemory(ctx, StringView(hudRml), StringView("pause.rml")).Value();
    CHECK("HUD-01", ui.UpdateContext(ctx).IsOk());

    constexpr uint32_t kKeyRight = 68u;
    int32_t simTick = 0;
    int32_t simScore = 0;
    bool paused = false;
    bool sfxOn = true;
    int32_t gameplayClickThroughs = 0;

    // Advance gameplay ticks 1..60.
    for (int i = 1; i <= 60; ++i) {
        simTick = i;
        simScore += 5;
        CHECK("HUD-01", ui.SetFieldInt32(ctx, StringView("game_hud"), StringView("tick"), simTick).IsOk());
        CHECK("HUD-01", ui.SetFieldInt32(ctx, StringView("game_hud"), StringView("score"), simScore).IsOk());
        CHECK("HUD-01", ui.UpdateContext(ctx, 1.0 / 60.0).IsOk());
    }
    CHECK("HUD-01", simTick == 60);

    // Hold movement key BEFORE pausing, then enter pause at tick 60!
    CHECK("HUD-02", ui.ProcessKeyEvent(ctx, kKeyRight, true).Value());
    CHECK("HUD-02", ui.ConsumeGameplayKeyEdge(ctx, kKeyRight));

    paused = true;
    CHECK("HUD-01", ui.SetFieldBool(ctx, StringView("game_hud"), StringView("paused"), true).IsOk());
    CHECK("HUD-02", ui.SetModalActive(ctx, true, StringView("modal_backdrop")).IsOk());
    CHECK("HUD-01", ui.UpdateContext(ctx).IsOk());

    UiDomSnapshot pauseSnap{};
    CHECK("HUD-01", ui.CaptureDomSnapshot(ctx, doc, fx.allocator, pauseSnap).IsOk());
    const UiDomNodeSnapshot* btnSfx = pauseSnap.FindById(StringView("btn_sfx"));
    const UiDomNodeSnapshot* btnResume = pauseSnap.FindById(StringView("btn_resume"));
    CHECK("HUD-01", btnSfx != nullptr && btnSfx->visible && btnSfx->clickable);
    CHECK("HUD-01", btnResume != nullptr && btnResume->visible && btnResume->clickable);

    // Run 120 consecutive ZERO-STEP frames while paused at tick 60!
    int32_t sfxTogglesDuringPause = 0;
    bool resumedFromUi = false;
    for (int frame = 0; frame < 120; ++frame) {
        // Simulation stays strictly frozen at tick 60 during zero-step frames!
        CHECK("HUD-01", simTick == 60);
        CHECK("HUD-01", ui.BeginStep(ctx, static_cast<uint64_t>(simTick)).IsOk());

        // Frame 10: Click modal backdrop outside pause buttons -> MUST NOT pass through to gameplay!
        if (frame == 10) {
            const bool consumed = ui.ProcessPointerClick(ctx, 40, 1000).Value();
            CHECK("HUD-02", consumed);
            if (!consumed) {
                ++gameplayClickThroughs;
            }
        }
        // Frame 40: Toggle SFX button inside pause menu -> responsive during zero-step pause!
        if (frame == 40) {
            const bool consumed = ui.ProcessPointerClick(ctx, btnSfx->hitRect.CenterX(), btnSfx->hitRect.CenterY()).Value();
            CHECK("HUD-01", consumed);
            UiActionEvent evs[4]{};
            const size_t n = ui.DrainActionEvents(ctx, Span<UiActionEvent>(evs, 4u));
            for (size_t k = 0; k < n; ++k) {
                if (evs[k].actionId == 301u) {
                    sfxOn = !sfxOn;
                    ++sfxTogglesDuringPause;
                    CHECK("HUD-01",
                          ui.SetFieldText(ctx, StringView("game_hud"), StringView("sfx_label"),
                                          sfxOn ? StringView("ON") : StringView("OFF"))
                              .IsOk());
                }
            }
        }
        // Frame 119: Click Resume button inside pause menu!
        if (frame == 119) {
            const bool consumed =
                ui.ProcessPointerClick(ctx, btnResume->hitRect.CenterX(), btnResume->hitRect.CenterY()).Value();
            CHECK("HUD-01", consumed);
            UiActionEvent evs[4]{};
            const size_t n = ui.DrainActionEvents(ctx, Span<UiActionEvent>(evs, 4u));
            for (size_t k = 0; k < n; ++k) {
                if (evs[k].actionId == 302u) {
                    paused = false;
                    resumedFromUi = true;
                    CHECK("HUD-01", ui.SetFieldBool(ctx, StringView("game_hud"), StringView("paused"), false).IsOk());
                    CHECK("HUD-02", ui.SetModalActive(ctx, false).IsOk());
                }
            }
        }

        CHECK("HUD-01", ui.UpdateContext(ctx, 1.0 / 60.0).IsOk());
        fx.g2d.BeginFrame();
        CHECK("HUD-01", ui.RenderContext(ctx, &fx.g2d).IsOk());
    }

    CHECK("HUD-01", sfxTogglesDuringPause == 1 && !sfxOn);
    CHECK("HUD-01", resumedFromUi && !paused);
    CHECK("HUD-02", gameplayClickThroughs == 0);
    CHECK("HUD-02", ui.GetContextStats(ctx).modalBlockedClicks >= 1u);

    // Resume simulation cleanly from tick 61, 62, 63!
    // HUD-02: keyRight was STILL held across pause/resume -> MUST NOT emit a new edge until released & pressed again!
    int32_t firstResumedTick = 0;
    for (int step = 0; step < 3; ++step) {
        ++simTick;
        if (step == 0) {
            firstResumedTick = simTick;
            // Repeat key-down while still held -> suppressed!
            CHECK("HUD-02", !ui.ProcessKeyEvent(ctx, kKeyRight, true).Value());
            CHECK("HUD-02", !ui.ConsumeGameplayKeyEdge(ctx, kKeyRight));
        } else if (step == 1) {
            // Release key -> clears requiresRelease!
            CHECK("HUD-02", !ui.ProcessKeyEvent(ctx, kKeyRight, false).Value());
            CHECK("HUD-02", !ui.ConsumeGameplayKeyEdge(ctx, kKeyRight));
        } else if (step == 2) {
            // Press key again AFTER release -> emits fresh gameplay press edge!
            CHECK("HUD-02", ui.ProcessKeyEvent(ctx, kKeyRight, true).Value());
            CHECK("HUD-02", ui.ConsumeGameplayKeyEdge(ctx, kKeyRight));
        }
        CHECK("HUD-01", ui.SetFieldInt32(ctx, StringView("game_hud"), StringView("tick"), simTick).IsOk());
        CHECK("HUD-01", ui.UpdateContext(ctx, 1.0 / 60.0).IsOk());
    }

    CHECK("HUD-01", firstResumedTick == 61 && simTick == 63);

    ui.Shutdown();
    if (g_failures == failBefore) {
        g_passedUnits += 2; // HUD-01 & HUD-02
        printf("PASS HUD-01 pause_tick=60 zero_step_frames=120 resumed_tick=%d sfx_toggles=%d\n", firstResumedTick,
               sfxTogglesDuringPause);
        printf("PASS HUD-02 key_release_required=1 modal_click_through=0\n");
    }
}

#include "c15_atlas.hpp"
#include "c15_locale.hpp"
#if defined(NOVA_UI_VERIFY_LOCALE)
#include "c15_server.hpp"
#endif
#include "c15_cost.hpp"

} // namespace

// ---- G11-CORE: Dirty-rect RGBA8 glyphs, zero WaitIdle, zero-width chars, safe SetElementText, >256 DOM, flex, input ----
void TestG11Core() noexcept {
    const int failBefore = g_failures;
    TestRhiFixture fx;
    CHECK("G11-CORE", fx.Init());

    UiSystem ui;
    UiSystemConfig cfg{};
    cfg.allocator = fx.allocator;
    cfg.device = fx.device.Get();
    cfg.graphics2D = &fx.g2d;
    cfg.meshSubmitMode = UiMeshSubmitMode::CpuTransformed;
    cfg.atlasConfig = GlyphAtlasConfig{512u, 512u, 2u, 1u};
    CHECK("G11-CORE", ui.Initialize(cfg).IsOk());

    struct InvCounter {
        uint32_t count = 0u;
        UiBridgeTextureInvalidationReason lastReason = UiBridgeTextureInvalidationReason::TextureReleased;
    } invCounter{};
    ui.SetTextureInvalidationCallback(
        [](void* ud, rhi::TextureHandle /*tex*/, UiBridgeTextureInvalidationReason reason) noexcept {
            auto* c = static_cast<InvCounter*>(ud);
            ++c->count;
            c->lastReason = reason;
        },
        &invCounter);

    const char* rcss =
        "body { font-family: NovaCJK; font-size: 20px; width: 100%; height: 100%; }\n"
        "#flex_row { display: flex; flex-direction: row; width: 300px; height: 40px; }\n"
        ".cell { display: block; width: 80px; height: 30px; }\n"
        "#scroll_box { display: block; width: 200px; height: 60px; overflow: auto; }\n";
    CHECK("G11-CORE", ui.SetMemoryFile(StringView("g11.rcss"), StringView(rcss)).IsOk());

    const UiContextHandle ctx = ui.CreateContext(StringView("g11_ctx"), 800, 600, 1.0f).Value();
    CHECK("G11-CORE", ui.CreateDataModel(ctx, StringView("g11")).IsOk());
    CHECK("G11-CORE", ui.RegisterFieldText(ctx, StringView("g11"), StringView("cjk"), StringView("Init")).IsOk());

    // 1. Build DOM with > 256 nodes (300 items) to verify CaptureDomSnapshot never exhausts element handle slots!
    String rml(fx.allocator);
    CHECK("G11-CORE",
          rml.TryAppend(StringView("<rml><head><link type=\"text/rcss\" href=\"g11.rcss\"/></head>"
                                   "<body data-model=\"g11\"><div id=\"dyn\">{{ cjk }}</div>"
                                   "<div id=\"flex_row\"><div id=\"fa\" class=\"cell\">A</div>"
                                   "<div id=\"fb\" class=\"cell\">B</div></div>"
                                   "<div id=\"inj\">safe</div><div id=\"scroll_box\">")));
    for (int i = 0; i < 300; ++i) {
        char buf[64]{};
        const int n = snprintf(buf, sizeof(buf), "<div id=\"n%d\">%d</div>", i, i);
        CHECK("G11-CORE", n > 0 && rml.TryAppend(StringView(buf, static_cast<size_t>(n))));
    }
    CHECK("G11-CORE", rml.TryAppend(StringView("</div></body></rml>")));

    const UiDocumentHandle doc = ui.LoadDocumentFromMemory(ctx, rml.View(), StringView("g11.rml")).Value();
    CHECK("G11-CORE", ui.UpdateContext(ctx).IsOk());

    // Initial render creates the stable RGBA8 page 0 texture ONCE.
    fx.g2d.BeginFrame();
    CHECK("G11-CORE", ui.RenderContext(ctx, &fx.g2d).IsOk());
    const UiRenderStats rs0 = ui.GetRenderStats();
    CHECK("G11-CORE", rs0.glyphPageFullRebuilds == 1u);
    CHECK("G11-CORE", rs0.regularWaitIdleCount == 0u);
    rhi::TextureHandle stablePageTex{};
    for (size_t i = 0u; i < ui.LastFrameDraws().Size(); ++i) {
        if (ui.LastFrameDraws()[i].rhiTexture.IsValid()) {
            stablePageTex = ui.LastFrameDraws()[i].rhiTexture;
            break;
        }
    }
    CHECK("G11-CORE", stablePageTex.IsValid());
    ui.NotifyFrameSubmitted({});

    // 2. Stream 54 brand-new CJK glyphs across 3 batches on the SAME page:
    //    MUST do ZERO full-page rebuilds, ZERO regular WaitIdle(), and upload strictly < 1 MiB (dirty rects only)!
    for (int batch = 0; batch < 3; ++batch) {
        char cjkBuf[128]{};
        size_t pos = 0u;
        for (int j = 0; j < 18; ++j) {
            uint8_t enc[4]{};
            const uint32_t bytes = EncodeUtf8(0x4E00u + static_cast<uint32_t>(batch * 18 + j), enc);
            memcpy(cjkBuf + pos, enc, bytes);
            pos += bytes;
        }
        CHECK("G11-CORE", ui.SetFieldText(ctx, StringView("g11"), StringView("cjk"), StringView(cjkBuf, pos)).IsOk());
        CHECK("G11-CORE", ui.UpdateContext(ctx).IsOk());
        fx.g2d.BeginFrame();
        CHECK("G11-CORE", ui.RenderContext(ctx, &fx.g2d).IsOk());
        ui.NotifyFrameSubmitted({});
    }
    const UiRenderStats rsAfterCjk = ui.GetRenderStats();
    CHECK("G11-CORE", rsAfterCjk.glyphPageFullRebuilds == 1u);
    CHECK("G11-CORE", rsAfterCjk.glyphPageDirtyUploads >= 3u);
    CHECK("G11-CORE", rsAfterCjk.glyphPageDirtyUploadBytes > 0u &&
                          rsAfterCjk.glyphPageDirtyUploadBytes < 512u * 512u * 4u);
    CHECK("G11-CORE", rsAfterCjk.regularWaitIdleCount == 0u);
    bool keptStableTex = false;
    for (size_t i = 0u; i < ui.LastFrameDraws().Size(); ++i) {
        if (ui.LastFrameDraws()[i].rhiTexture == stablePageTex) {
            keptStableTex = true;
            break;
        }
    }
    CHECK("G11-CORE", keptStableTex);

    // 3. Zero-width whitespace (\n, \r, U+200B) & 64px @ dpr=2.0 (128px) dynamic m_scratchPixels.
    const UiTextMetrics zw = ui.MeasureText(StringView("A\nB\r\nC\xE2\x80\x8B" "D"), 20, 1.0f).Value();
    const UiTextMetrics plain = ui.MeasureText(StringView("ABCD"), 20, 1.0f).Value();
    CHECK("G11-CORE", zw.missingCount == 0u && zw.widthPx == plain.widthPx);
    const UiTextMetrics hidpiTitle = ui.MeasureText(StringView("\xE6\xA0\x87\xE9\xA2\x98"), 64, 2.0f).Value();
    CHECK("G11-CORE", hidpiTitle.missingCount == 0u && hidpiTitle.widthPx >= 240);

    // 4. SetElementText RML injection prevention + conditional dirty marking.
    const UiElementHandle injEl = ui.FindElementById(ctx, doc, StringView("inj")).Value();
    const StringView payload("<button id=\"evil_btn\">A & B</button>");
    CHECK("G11-CORE", ui.SetElementText(injEl, payload).IsOk());
    CHECK("G11-CORE", ui.UpdateContext(ctx).IsOk());
    UiFixedText<256> readInj{};
    CHECK("G11-CORE", ui.GetElementText(injEl, readInj).IsOk() && readInj.Equals(payload));
    CHECK("G11-CORE", ui.FindElementById(ctx, doc, StringView("evil_btn")).Code() == ErrorCode::NotFound);
    // Identical SetElementText & empty-space pointer move MUST NOT mark dirty!
    // First enter the document so the transition from no hover to body:hover
    // is distinct from moving within an unchanged empty target.
    CHECK("G11-CORE", ui.ProcessPointerMove(ctx, 789, 590).IsOk());
    CHECK("G11-CORE", ui.UpdateContext(ctx).IsOk());
    const uint64_t updBeforeNoop = ui.GetContextStats(ctx).updatePassCount;
    CHECK("G11-CORE", ui.SetElementText(injEl, payload).IsOk());
    CHECK("G11-CORE", ui.ProcessPointerMove(ctx, 790, 590).IsOk());
    CHECK("G11-CORE", ui.UpdateContext(ctx).IsOk());
    CHECK("G11-CORE", ui.GetContextStats(ctx).updatePassCount == updBeforeNoop);

    // 5. SetElementVisible preserves display:flex!
    const UiElementHandle flexRow = ui.FindElementById(ctx, doc, StringView("flex_row")).Value();
    const UiElementHandle fa = ui.FindElementById(ctx, doc, StringView("fa")).Value();
    const UiElementHandle fb = ui.FindElementById(ctx, doc, StringView("fb")).Value();
    CHECK("G11-CORE", ui.SetElementVisible(flexRow, false).IsOk() && ui.UpdateContext(ctx).IsOk());
    CHECK("G11-CORE", ui.SetElementVisible(flexRow, true).IsOk() && ui.UpdateContext(ctx).IsOk());
    const UiRectI rA = ui.GetElementRect(fa).Value();
    const UiRectI rB = ui.GetElementRect(fb).Value();
    CHECK("G11-CORE", rB.x >= rA.x + rA.width && rA.y == rB.y);

    // 6. CaptureDomSnapshot > 256 nodes + subsequent FindElementById still succeeds!
    UiDomSnapshot bigSnap{};
    CHECK("G11-CORE", ui.CaptureDomSnapshot(ctx, doc, fx.allocator, bigSnap).IsOk());
    CHECK("G11-CORE", bigSnap.nodes.Size() >= 300u);
    CHECK("G11-CORE", ui.FindElementById(ctx, doc, StringView("n299")).IsOk());

    // 7. Full mouse/wheel/keyboard/text input forwarding into RmlUi.
    CHECK("G11-CORE", ui.ProcessPointerWheel(ctx, 0.0f, -1.0f).IsOk());
    CHECK("G11-CORE", ui.ProcessPointerButton(ctx, 0, true, 10, 10).IsOk());
    CHECK("G11-CORE", ui.ProcessPointerButton(ctx, 0, false, 10, 10).IsOk());
    CHECK("G11-CORE", ui.ProcessKeyEventWithModifiers(ctx, 13u, true, static_cast<uint32_t>(UiKeyModifier::Shift)).IsOk());
    CHECK("G11-CORE", ui.ProcessTextInput(ctx, StringView("hi")).IsOk());
    CHECK("G11-CORE", ui.ProcessMouseLeave(ctx).IsOk());

    // 8. Close document fires external texture invalidation callback.
    CHECK("G11-CORE", ui.CloseDocument(ctx, doc).IsOk());
    CHECK("G11-CORE", invCounter.count >= 1u);

    ui.Shutdown();
    if (g_failures == failBefore) {
        printf("PASS G11-CORE full_rebuilds=%llu dirty_uploads=%llu dirty_bytes=%llu wait_idle=%llu nodes=%u\n",
               static_cast<unsigned long long>(rsAfterCjk.glyphPageFullRebuilds),
               static_cast<unsigned long long>(rsAfterCjk.glyphPageDirtyUploads),
               static_cast<unsigned long long>(rsAfterCjk.glyphPageDirtyUploadBytes),
               static_cast<unsigned long long>(rsAfterCjk.regularWaitIdleCount),
               static_cast<unsigned>(bigSnap.nodes.Size()));
    }
}

// Exercise a complete shaped run. Transient host rejection must never turn
// the temporary placeholder width into a persistent menu hit target.
class RetryMenuRasterizer final : public IGlyphRasterizer {
public:
    DesktopGlyphRasterizer fallback;
    bool reject = true;
    uint32_t calls = 0;

    bool SupportsTextRuns() const noexcept override { return true; }
    GlyphRasterizerBackend BackendKind() const noexcept override { return fallback.BackendKind(); }
    FontFaceMetrics QueryFaceMetrics(StringView family, uint16_t size, uint16_t weight, float scale) const noexcept override {
        return fallback.QueryFaceMetrics(family, size, weight, scale);
    }
    bool RasterizeGlyph(const GlyphRasterizeRequest& req, Span<uint8_t> pixels, RasterizedGlyphInfo& info) noexcept override {
        if (req.runUtf8.IsEmpty()) return fallback.RasterizeGlyph(req, pixels, info);
        ++calls;
        info = {};
        info.found = true;
        if (reject || pixels.Size() < 200u * 12u) {
            info.hostFailed = true;
            return false;
        }
        info.advancePx = info.bitmapWidth = 200;
        info.bitmapHeight = info.bearingY = 12;
        memset(pixels.Data(), 255, 200u * 12u);
        return true;
    }
};

void TestMeasuredLabelEviction() noexcept {
    const char* unit = "C15-LABEL-EVICTION";
    TestRhiFixture fx;
    CHECK(unit, fx.Init());
    UiSystem ui;
    UiSystemConfig cfg{};
    cfg.allocator = fx.allocator;
    cfg.device = fx.device.Get();
    cfg.graphics2D = &fx.g2d;
    cfg.atlasConfig.pageWidth = 96u;
    cfg.atlasConfig.pageHeight = 96u;
    cfg.atlasConfig.maxPages = 1u;
    CHECK(unit, ui.Initialize(cfg).IsOk());
    const auto ctx = ui.CreateContext("labels", 640, 384).Value();
    const char* rml = "<rml><head><style>body{font-family:NovaCJK;font-size:16px;}</style></head>"
                      "<body><div id='label'>文</div></body></rml>";
    const auto doc = ui.LoadDocumentFromMemory(ctx, rml, "labels.rml").Value();
    const auto label = ui.FindElementById(ctx, doc, "label").Value();
    // The first character is always cached. Width queries must not lock
    // its page against replacement when the next labels need fresh ink.
    const char* rows[] = {"文春夏秋冬东南西北", "文江河湖海风雨雷电", "文山林草木花鸟鱼虫",
                          "文日月星辰天地玄黄", "文柴米油盐酱醋茶水", "文金银铜铁石玉沙土"};
    auto* atlas = ui.GetAtlas();
    rhi::TextureHandle firstPage{};
    rhi::TextureViewHandle reader{};
    bool returned = false;
    for (unsigned lap = 0; lap < 2u; ++lap) {
        for (const char* row : rows) {
            ui.BeginFrame();
            fx.g2d.BeginFrame();
            CHECK(unit, ui.SetElementText(label, row).IsOk());
            CHECK(unit, ui.UpdateContext(ctx).IsOk());
            CHECK(unit, !atlas->GetPageInfo(0u).pinnedInFrame);
            CHECK(unit, ui.RenderContext(ctx).IsOk());
            CHECK(unit, !fx.g2d.Items().IsEmpty());
            const auto sampled = atlas->GetPageInfo(0u);
            CHECK(unit, sampled.pinnedInFrame && sampled.pendingReaders > 0u);
            CHECK(unit, ui.FlushAtlasUploads().IsOk());
            ui.NotifyFrameSubmitted({});
            fx.device->CompleteAllSubmissions();
            // Keep the renderer's view across page replacement. The old RGBA
            // texture must outlive the borrower, then drain before device teardown.
            for (const auto& draw : ui.LastFrameDraws()) {
                if (!draw.rhiTexture.IsValid() || returned) {
                    continue;
                }
                if (!firstPage.IsValid()) {
                    firstPage = draw.rhiTexture;
                    const auto view = fx.device->CreateTextureView(firstPage, {});
                    CHECK(unit, view.IsOk());
                    if (view.IsOk()) {
                        reader = view.Value();
                    }
                } else if (reader.IsValid() && draw.rhiTexture != firstPage) {
                    CHECK(unit, fx.device->GetTextureDesc(firstPage).IsOk());
                    CHECK(unit, fx.device->TextureRetirements().pendingTextures == 1u);
                    CHECK(unit, fx.device->DestroyTextureView(reader).IsOk());
                    fx.device->Poll();
                    CHECK(unit, fx.device->GetTextureDesc(firstPage).IsErr());
                    CHECK(unit, fx.device->TextureRetirements().pendingTextures == 0u);
                    CHECK(unit, fx.device->GetTextureDesc(draw.rhiTexture).IsOk());
                    returned = true;
                }
            }
            CHECK(unit, firstPage.IsValid());
            CHECK(unit, atlas->Stats().pagesEvicted == 0u || returned);
            CHECK(unit, atlas->GetPageInfo(0u).pendingReaders == 0u);
        }
    }
    CHECK(unit, atlas->Stats().pagesEvicted >= 2u && atlas->Stats().atlasFullCount == 0u);
    CHECK(unit, ui.IsInputEnabled(ctx) && ui.IsHitTarget(label));

    // Keep the last sampled page in flight. A future label that needs the
    // page cannot replace its texels until that particular submission ends.
    bool blocked = false;
    for (const char* row : rows) {
        ui.BeginFrame();
        fx.g2d.BeginFrame();
        const auto page = atlas->GetPageInfo(0u);
        CHECK(unit, ui.SetElementText(label, row).IsOk());
        CHECK(unit, ui.UpdateContext(ctx).IsOk());
        const auto draw = ui.RenderContext(ctx);
        if (draw.IsOk()) {
            CHECK(unit, ui.FlushAtlasUploads().IsOk());
            rhi::CommandEncoder encoder;
            CHECK(unit, encoder.Initialize(*fx.device, fx.allocator).IsOk());
            const auto token = fx.device->Submit(encoder.Finish().Value()).Value();
            ui.NotifyFrameSubmitted(token);
            fx.device->CompleteSubmissionsUpTo(token.value - 1u);
            CHECK(unit, atlas->GetPageInfo(0u).lastSubmittedToken == token);
            continue;
        }
        blocked = true;
        CHECK(unit, draw.Code() == ErrorCode::OutOfCapacity &&
                        draw.GetError().sourceTag == StringView("UI.GlyphAtlas.InFlight"));
        CHECK(unit, !ui.IsInputEnabled(ctx) && !ui.IsHitTarget(label));
        CHECK(unit, fx.g2d.Items().IsEmpty() && ui.PendingActionEvents(ctx).IsEmpty());
        ui.NotifyFrameSubmitted({});
        ui.BeginFrame();
        fx.g2d.BeginFrame();
        const auto pending = ui.RenderContext(ctx);
        CHECK(unit, pending.IsErr() && pending.GetError().sourceTag == StringView("UI.GlyphAtlas.InFlight"));
        CHECK(unit, !fx.device->IsComplete(page.lastSubmittedToken));
        CHECK(unit, atlas->PageGeneration(0u) == page.pageGeneration && atlas->GetPageInfo(0u).pendingReaders == 0u);
        CHECK(unit, fx.g2d.Items().IsEmpty() && !ui.IsInputEnabled(ctx));
        ui.NotifyFrameSubmitted({});
        fx.device->CompleteAllSubmissions();
        ui.BeginFrame();
        fx.g2d.BeginFrame();
        CHECK(unit, ui.RenderContext(ctx).IsOk());
        CHECK(unit, !fx.g2d.Items().IsEmpty() && ui.IsInputEnabled(ctx) && ui.IsHitTarget(label));
        CHECK(unit, atlas->PageGeneration(0u) != page.pageGeneration);
        ui.NotifyFrameSubmitted({});
        fx.device->CompleteAllSubmissions();
        break;
    }
    CHECK(unit, blocked);

    // This line alone exceeds the page. No pending GPU work can make it fit.
    ui.BeginFrame();
    fx.g2d.BeginFrame();
    CHECK(unit, ui.SetElementText(label, "春夏秋冬东南西北江河湖海风雨雷电山林草木花鸟鱼虫日月星辰天地玄黄"
                                       "柴米油盐酱醋茶水金银铜铁石玉沙土脉冲穹顶量子裂隙炽焰轨炮霜华矩阵").IsOk());
    CHECK(unit, ui.UpdateContext(ctx).IsOk());
    const auto overfull = ui.RenderContext(ctx);
    CHECK(unit, overfull.IsErr() && overfull.Code() == ErrorCode::InvalidState);
    CHECK(unit, !ui.IsInputEnabled(ctx));
    ui.NotifyFrameSubmitted({});
    fx.device->CompleteAllSubmissions();
    ui.Shutdown();
}

void TestViewportLayoutRetry() noexcept {
    const char* unit = "GEOM-02-viewport-retry";
    TestRhiFixture fx;
    CHECK(unit, fx.Init());
    RetryMenuRasterizer host;
    UiSystem ui;
    UiSystemConfig cfg{};
    cfg.allocator = fx.allocator;
    cfg.device = fx.device.Get();
    cfg.graphics2D = &fx.g2d;
    cfg.rasterizer = &host;
    CHECK(unit, ui.Initialize(cfg).IsOk());
    const auto ctx = ui.CreateContext("viewport_retry", 640, 384).Value();
    const char* rml = "<rml><head><style>body{font-family:NovaCJK;font-size:24px;width:100%;height:100%;}"
                      "button{display:inline-block;white-space:nowrap;height:36px;}"
                      "</style></head><body><button id='resume'>سعر123Aسعر123A</button></body></rml>";
    const auto doc = ui.LoadDocumentFromMemory(ctx, rml, "retry.rml").Value();
    const auto button = ui.FindElementById(ctx, doc, "resume").Value();
    const UiRectI safe{12, 30, 600, 330};
    for (int i = 0; i < 2; ++i) {
        CHECK(unit, ui.SetContextViewport(ctx, 640, 384, 1.0f, safe).IsOk());
        CHECK(unit, ui.UpdateViewportLayout(ctx).IsErr());
        CHECK(unit, !ui.IsInputEnabled(ctx) && !ui.IsHitTarget(button));
    }
    host.reject = false;
    CHECK(unit, ui.ResizeContext(ctx, 640, 384, 1.0f).IsOk());
    CHECK(unit, ui.UpdateViewportLayout(ctx).IsOk());
    CHECK(unit, ui.IsHitTarget(button));
    const auto restored = ui.GetElementRect(button).Value();
    CHECK(unit, restored.width == 200);
    CHECK(unit, ui.SetContextViewport(ctx, 640, 384, 1.0f, safe).IsOk());
    CHECK(unit, ui.UpdateViewportLayout(ctx).IsOk());
    const auto inset = ui.GetElementRect(button).Value();
    CHECK(unit, inset.x == restored.x + 12 && inset.y == restored.y + 30 && inset.width == restored.width);
    CHECK(unit, ui.IsInputEnabled(ctx) && ui.IsHitTarget(button));
    ui.Shutdown();
}

void TestMenuLayoutRetry(bool redrawOnly = false) noexcept {
    const char* unit = "C15-MENU-RETRY";
    TestRhiFixture fx;
    CHECK(unit, fx.Init());
    RetryMenuRasterizer host;
    UiSystem ui;
    UiSystemConfig cfg{};
    cfg.allocator = fx.allocator;
    cfg.device = fx.device.Get();
    cfg.graphics2D = &fx.g2d;
    cfg.rasterizer = &host;
    CHECK(unit, ui.Initialize(cfg).IsOk());
    const auto ctx = ui.CreateContext("menu", 640, 384).Value();
    CHECK(unit, ui.CreateDataModel(ctx, "menu").IsOk());
    CHECK(unit, ui.BindActionCallback(ctx, "menu", "resume", 101u).IsOk());
    const char* menu =
        "<rml><head><style>body{font-family:NovaCJK;font-size:24px;width:100%;height:100%;}"
        "button{display:inline-block;white-space:nowrap;height:36px;transform:translate(100px,24px);}"
        "</style></head><body data-model='menu'><button id='resume' data-event-click='resume(1)'>"
        "سعر123Aسعر123A</button></body></rml>";
    for (int attempt = 0; attempt < 2; ++attempt) {
        const auto doc = ui.LoadDocumentFromMemory(ctx, menu, "menu.rml").Value();
        const auto button = ui.FindElementById(ctx, doc, "resume").Value();
        for (int frame = 0; frame < 2; ++frame) {
            ui.BeginFrame();
            fx.g2d.BeginFrame();
            CHECK(unit, ui.UpdateContext(ctx).IsOk());
            // Even if the host recovers before drawing, this pass measured
            // an invalid width. The next layout must run before publication.
            host.reject = false;
            CHECK(unit, ui.RenderContext(ctx).IsErr());
            CHECK(unit, fx.g2d.Items().IsEmpty());
            CHECK(unit, !ui.IsInputEnabled(ctx) && !ui.IsHitTarget(button));
            CHECK(unit, ui.ProcessPointerClick(ctx, 105, 40).IsErr());
            CHECK(unit, ui.PendingActionEvents(ctx).IsEmpty());
            host.reject = true;
            ui.NotifyFrameSubmitted({});
        }
        CHECK(unit, host.calls > 0);
        if (attempt == 1) {
            host.reject = false;
            ui.BeginFrame();
            fx.g2d.BeginFrame();
            if (redrawOnly) {
                // Simulate a host stuck in a redraw-only loop. A failed redraw
                // must not publish or permit a second attempt in the same frame.
                const auto updates = ui.GetContextStats(ctx).updatePassCount;
                const auto beforeRetry = host.calls;
                host.reject = true;
                CHECK(unit, ui.RenderContext(ctx).IsErr());
                CHECK(unit, host.calls > beforeRetry);
                const auto failedCalls = host.calls;
                host.reject = false;
                CHECK(unit, ui.RenderContext(ctx).IsErr());
                CHECK(unit, host.calls == failedCalls && !ui.IsInputEnabled(ctx));
                CHECK(unit, fx.g2d.Items().IsEmpty() && ui.PendingActionEvents(ctx).IsEmpty());
                ui.NotifyFrameSubmitted({});
                ui.BeginFrame();
                fx.g2d.BeginFrame();
                CHECK(unit, ui.RenderContext(ctx).IsOk());
                CHECK(unit, host.calls > failedCalls && !fx.g2d.Items().IsEmpty());
                CHECK(unit, ui.GetContextStats(ctx).updatePassCount == updates);
                CHECK(unit, ui.PendingActionEvents(ctx).IsEmpty());
            } else {
                CHECK(unit, ui.UpdateContext(ctx).IsOk());
                CHECK(unit, ui.RenderContext(ctx).IsOk());
            }
            CHECK(unit, ui.GetElementRect(button).Value().width == 200);
            CHECK(unit, ui.IsInputEnabled(ctx));
            const auto version = ui.GetContextStats(ctx).layoutVersion;
            const auto hotCalls = host.calls;
            ui.NotifyFrameSubmitted({});
            for (int frame = 0; frame < 3; ++frame) {
                ui.BeginFrame();
                fx.g2d.BeginFrame();
                CHECK(unit, ui.UpdateContext(ctx).IsOk());
                CHECK(unit, ui.RenderContext(ctx).IsOk());
                CHECK(unit, ui.GetContextStats(ctx).layoutVersion == version && host.calls == hotCalls);
                ui.NotifyFrameSubmitted({});
            }
            CHECK(unit, ui.BeginStep(ctx, 3u).IsOk());
            CHECK(unit, ui.ProcessPointerClick(ctx, 285, 40).Value());
            CHECK(unit, ui.PendingActionEvents(ctx).Size() == 1u);
        }
        CHECK(unit, ui.CloseDocument(ctx, doc).IsOk());
        CHECK(unit, ui.GetElementRect(button).IsErr());
    }
    ui.Shutdown();
}

void TestG11HudReuse() noexcept {
    const int initialFailures = g_failures;
    TestRhiFixture fx;
    CHECK("G11-HUD", fx.Init());

    UiSystem ui;
    UiSystemConfig cfg{};
    cfg.allocator = fx.allocator;
    cfg.device = fx.device.Get();
    cfg.graphics2D = &fx.g2d;
    cfg.meshSubmitMode = UiMeshSubmitMode::CpuTransformed;
    cfg.atlasConfig = GlyphAtlasConfig{512u, 512u, 2u, 1u};
    CHECK("G11-HUD", ui.Initialize(cfg).IsOk());

    const char* rcss =
        "body { font-family: NovaCJK; font-size: 20px; width: 100%; height: 100%; }\n";
    CHECK("G11-HUD", ui.SetMemoryFile(StringView("g11.rcss"), StringView(rcss)).IsOk());

    const UiContextHandle ctx = ui.CreateContext(StringView("g11_ctx"), 800, 600, 1.0f).Value();
    CHECK("G11-HUD", ui.CreateDataModel(ctx, StringView("g11")).IsOk());
    CHECK("G11-HUD", ui.RegisterFieldText(ctx, StringView("g11"), StringView("cjk"), StringView("Init")).IsOk());

    const auto doc = ui.LoadDocumentFromMemory(
        ctx, StringView("<rml><head><link type=\"text/rcss\" href=\"g11.rcss\"/></head>"
                        "<body data-model=\"g11\"><div>{{ cjk }}</div></body></rml>"), StringView("hud.rml"));
    CHECK("G11-HUD", doc.IsOk());
    const auto renderLabel = [&](const char* label) noexcept {
        CHECK("G11-HUD", ui.SetFieldText(ctx, StringView("g11"), StringView("cjk"), StringView(label)).IsOk());
        CHECK("G11-HUD", ui.UpdateContext(ctx).IsOk());
        fx.g2d.BeginFrame();
        CHECK("G11-HUD", ui.RenderContext(ctx, &fx.g2d).IsOk());
        ui.NotifyFrameSubmitted({});
        return ui.GetRenderStats();
    };

    // Keep text width constant and exercise all digits before sampling live bytes.
    size_t warmBytes = 0;
    const auto beforeCounter = ui.GetRenderStats();
    for (unsigned i = 0; i < 512u; ++i) {
        char label[24]{};
        snprintf(label, sizeof(label), "Score %06u", i);
        renderLabel(label);
        if (i == 255u) {
            warmBytes = fx.heap.ActiveBytes();
        }
    }
    const auto afterCounter = ui.GetRenderStats();
    printf("G11_COUNTER warm=%zu final=%zu compiled=%u\n", warmBytes, size_t(fx.heap.ActiveBytes()),
           afterCounter.compiledGeometries - beforeCounter.compiledGeometries);
    CHECK("G11-HUD", afterCounter.compiledGeometries >= beforeCounter.compiledGeometries + 512u);
    CHECK("G11-HUD", afterCounter.submissionRejections == beforeCounter.submissionRejections);
    CHECK("G11-HUD", fx.heap.ActiveBytes() <= warmBytes);

    // A longer counter should reuse a previously released large mesh. Change
    // both labels every time so an exact cache hit cannot mask capacity growth.
    constexpr unsigned kWarmPairs = 4u;
    constexpr unsigned kSamplePairs = 20u;
    size_t pairWarmBytes = 0;
    for (unsigned i = 0; i < kWarmPairs + kSamplePairs; ++i) {
        char label[48]{};
        const unsigned value = 1000u + i;
        snprintf(label, sizeof(label), "Score %06u%06u%06u", value, value, value);
        const auto longFrame = renderLabel(label);
        snprintf(label, sizeof(label), "Score %06u", value);
        const auto shortFrame = renderLabel(label);
        CHECK("G11-HUD", longFrame.verticesLastFrame > shortFrame.verticesLastFrame);
        CHECK("G11-HUD", longFrame.indicesLastFrame > shortFrame.indicesLastFrame);
        CHECK("G11-HUD", shortFrame.verticesLastFrame == afterCounter.verticesLastFrame);
        if (i + 1u == kWarmPairs) {
            pairWarmBytes = fx.heap.ActiveBytes();
        }
    }
    const auto afterPairs = ui.GetRenderStats();
    printf("G11_PAIRS warm=%zu final=%zu compiled=%u\n", pairWarmBytes, size_t(fx.heap.ActiveBytes()),
           afterPairs.compiledGeometries - afterCounter.compiledGeometries);
    CHECK("G11-HUD", afterPairs.compiledGeometries >=
                         afterCounter.compiledGeometries + 2u * (kWarmPairs + kSamplePairs));
    CHECK("G11-HUD", fx.heap.ActiveBytes() <= pairWarmBytes);

    // Returning to the same two labels should exercise exact cache hits.
    const char* hotLabels[] = {"Score 123456789012345678", "Score 987654"};
    const auto hotLong = renderLabel(hotLabels[0]);
    const auto hotShort = renderLabel(hotLabels[1]);
    CHECK("G11-HUD", hotLong.verticesLastFrame > hotShort.verticesLastFrame);
    for (const char* label : hotLabels) {
        const auto before = ui.GetRenderStats();
        const auto frame = renderLabel(label);
        CHECK("G11-HUD", frame.geometryCacheHits > before.geometryCacheHits);
        CHECK("G11-HUD", frame.compiledGeometries == before.compiledGeometries);
        CHECK("G11-HUD", frame.verticesLastFrame != before.verticesLastFrame);
    }
    const auto afterHot = ui.GetRenderStats();
    CHECK("G11-HUD", afterHot.submissionRejections == afterCounter.submissionRejections);
    CHECK("G11-HUD", afterHot.activeGeometries == afterCounter.activeGeometries);
    ui.Shutdown();
    if (g_failures == initialFailures) {
        printf("PASS G11-HUD pairs=%u hits=%llu\n", kSamplePairs,
               static_cast<unsigned long long>(afterHot.geometryCacheHits - hotShort.geometryCacheHits));
    }
}

// ---- CORE-41: Tight color-budget rollback (G-01), upload/submit fault recovery, run isolation & RmlUi color retry ----
void TestCore41GlyphRecovery() noexcept {
    constexpr const char* kUnit = "CORE41-GLYPH-RECOVERY";
    const int failBefore = g_failures;

    struct Core41FaultDevice final : rhi::DeviceBase {
        explicit Core41FaultDevice(AllocatorContext allocator) noexcept
            : DeviceBase(allocator, rhi::DeviceCaps{rhi::BackendType::Null}, rhi::DeviceDesc{}) {}

        bool failNextRgbaTexture = false;
        bool failNextR8Texture = false;
        bool failNextWriteBuffer = false;
        bool failNextSubmit = false;
        uint32_t texFailCount = 0u;
        uint32_t writeFailCount = 0u;
        uint32_t submitFailCount = 0u;

        Result<rhi::TextureHandle> CreateTexture(const rhi::TextureDesc& desc) override {
            if (desc.format == rhi::Format::RGBA8Unorm && failNextRgbaTexture) {
                failNextRgbaTexture = false;
                ++texFailCount;
                return Result<rhi::TextureHandle>::Failure(
                    Error{ErrorCode::OutOfMemory, StringView("Core41Fault"), StringView("rgba tex fault"), 1u});
            }
            if (desc.format == rhi::Format::R8Unorm && failNextR8Texture) {
                failNextR8Texture = false;
                ++texFailCount;
                return Result<rhi::TextureHandle>::Failure(
                    Error{ErrorCode::OutOfMemory, StringView("Core41Fault"), StringView("r8 tex fault"), 2u});
            }
            return DeviceBase::CreateTexture(desc);
        }
        Result<void> WriteBuffer(rhi::BufferHandle buffer, uint64_t offset, Span<const uint8_t> data) override {
            if (failNextWriteBuffer) {
                failNextWriteBuffer = false;
                ++writeFailCount;
                return Result<void>::Failure(
                    Error{ErrorCode::InternalError, StringView("Core41Fault"), StringView("write fault"), 3u});
            }
            return DeviceBase::WriteBuffer(buffer, offset, data);
        }
        Result<rhi::SubmissionToken> Submit(const rhi::CommandBuffer& cmdBuffer) override {
            if (failNextSubmit) {
                failNextSubmit = false;
                ++submitFailCount;
                return Result<rhi::SubmissionToken>::Failure(
                    Error{ErrorCode::InternalError, StringView("Core41Fault"), StringView("submit fault"), 4u});
            }
            return DeviceBase::Submit(cmdBuffer);
        }
    };

    struct Core41ColorRasterizer final : IGlyphRasterizer {
        DesktopGlyphRasterizer mono{};
        uint32_t colorRunRasterCalls = 0u;

        [[nodiscard]] bool SupportsTextRuns() const noexcept override { return true; }
        [[nodiscard]] bool SupportsColorGlyphs() const noexcept override { return true; }
        [[nodiscard]] GlyphRasterizerBackend BackendKind() const noexcept override {
            return GlyphRasterizerBackend::DesktopDeterministic;
        }
        [[nodiscard]] FontFaceMetrics QueryFaceMetrics(StringView family, uint16_t pixelSize, uint16_t weight,
                                                       float scale) const noexcept override {
            return mono.QueryFaceMetrics(family, pixelSize, weight, scale);
        }
        [[nodiscard]] bool RasterizeGlyph(const GlyphRasterizeRequest& request, Span<uint8_t> outR8Pixels,
                                          RasterizedGlyphInfo& outInfo) noexcept override {
            if (!request.runUtf8.IsEmpty()) {
                outInfo = RasterizedGlyphInfo{};
                constexpr int32_t kW = 12;
                constexpr int32_t kH = 12;
                if (outR8Pixels.Size() < static_cast<size_t>(kW * kH)) {
                    outInfo.hostFailed = true;
                    outInfo.bitmapWidth = kW;
                    outInfo.bitmapHeight = kH;
                    return false;
                }
                outInfo.found = true;
                outInfo.advancePx = kW + 2;
                outInfo.bitmapWidth = kW;
                outInfo.bitmapHeight = kH;
                outInfo.bearingX = 1;
                outInfo.bearingY = kH;
                outInfo.actualFontId = 33u;
                outInfo.actualScale = 1.0f;
                outInfo.appliedLetterSpacingPx = request.letterSpacingPx;
                memset(outR8Pixels.Data(), 200, static_cast<size_t>(kW * kH));
                return true;
            }
            return mono.RasterizeGlyph(request, outR8Pixels, outInfo);
        }
        [[nodiscard]] bool RasterizeColorGlyph(const GlyphRasterizeRequest& request, Span<uint8_t> outRgba8Pixels,
                                               RasterizedGlyphInfo& outInfo) noexcept override {
            outInfo = RasterizedGlyphInfo{};
            const bool isEmojiRun = !request.runUtf8.IsEmpty() &&
                                    static_cast<uint8_t>(request.runUtf8.Data()[0]) == 0xF0u;
            const bool isEmojiCp = request.runUtf8.IsEmpty() && request.codepoint >= 0x1F600u &&
                                   request.codepoint <= 0x1F6FFu;
            if (!isEmojiRun && !isEmojiCp) {
                return false;
            }
            if (isEmojiRun) {
                ++colorRunRasterCalls;
            }
            constexpr int32_t kSide = 30;
            const size_t need = static_cast<size_t>(kSide) * static_cast<size_t>(kSide) * 4u;
            if (outRgba8Pixels.Size() < need) {
                outInfo.hostFailed = true;
                outInfo.bitmapWidth = kSide;
                outInfo.bitmapHeight = kSide;
                return false;
            }
            outInfo.found = true;
            outInfo.isColorGlyph = true;
            outInfo.pixelFormat = GlyphPixelFormat::RGBA8Unorm;
            outInfo.advancePx = kSide + 2;
            outInfo.bitmapWidth = kSide;
            outInfo.bitmapHeight = kSide;
            outInfo.bearingX = 1;
            outInfo.bearingY = kSide - 2;
            outInfo.actualFontId = 99u;
            outInfo.actualScale = 1.0f;
            outInfo.appliedLetterSpacingPx = request.letterSpacingPx;
            const uint8_t red = static_cast<uint8_t>(0x40u + ((request.codepoint & 0x1Fu) * 5u));
            for (size_t i = 0u; i < need; i += 4u) {
                outRgba8Pixels[i + 0u] = red;
                outRgba8Pixels[i + 1u] = 210u;
                outRgba8Pixels[i + 2u] = 48u;
                outRgba8Pixels[i + 3u] = 255u;
            }
            return true;
        }
    };

    HeapAllocator heap{};
    const AllocatorContext alloc = heap.Context();
    {
        auto dev = MakeUnique<Core41FaultDevice>(alloc, alloc);
        auto atlas = MakeUnique<DynamicGlyphAtlas>(alloc);
        auto raster = MakeUnique<Core41ColorRasterizer>(alloc);
        CHECK(kUnit, dev && atlas && raster);
        if (!dev || !atlas || !raster) {
            return;
        }

        // Exact 2-page color budget (32,768 B = 2 * 64 * 64 * 4) reproduces CORE-41 G-01.
        constexpr uint64_t kColorPageBytes = 64u * 64u * 4u;
        GlyphAtlasConfig cfg{};
        cfg.pageWidth = 64u;
        cfg.pageHeight = 64u;
        cfg.maxPages = 2u;
        cfg.paddingPx = 1u;
        cfg.colorPageWidth = 64u;
        cfg.colorPageHeight = 64u;
        cfg.colorMaxPages = 2u;
        cfg.colorMemoryBudgetBytes = 2u * kColorPageBytes;
        CHECK(kUnit, atlas->Initialize(alloc, cfg, dev.Get()).IsOk());

        // 1. Fill color page 0 with 4x 30x30 color glyphs (full 2x2 grid in 62x62 usable space).
        atlas->BeginFrame(1u);
        for (uint32_t i = 0u; i < 4u; ++i) {
            const GlyphKey k{1u, 0x1F600u + i, 28u, 400u, 1000u, 0u, 1u};
            const AtlasGlyphEntry e = atlas->ResolveColorGlyph(k, StringView("NovaEmoji"), *raster);
            CHECK(kUnit, !e.isPlaceholder && e.isColorGlyph && e.pageIndex == 0u);
        }
        CHECK(kUnit, atlas->Stats().activeColorPageCount == 1u);
        CHECK(kUnit, atlas->Stats().colorMemoryBytesAllocated == kColorPageBytes);
        const uint32_t page0Gen = atlas->ColorPageGeneration(0u);
        const uint64_t heapBytesBeforeFail = heap.ActiveBytes();

        // 2. G-01: Inject RGBA8 CreateTexture failure during expansion to page 1 under exact 2-page budget.
        //    Old page 0 must stay intact, CPU backing freed, and colorMemoryBytesAllocated rolled back!
        dev->failNextRgbaTexture = true;
        const GlyphKey page1Key{1u, 0x1F604u, 28u, 400u, 1000u, 0u, 1u};
        const AtlasGlyphEntry failedExpand = atlas->ResolveColorGlyph(page1Key, StringView("NovaEmoji"), *raster);
        CHECK(kUnit, failedExpand.isPlaceholder);
        CHECK(kUnit, dev->texFailCount == 1u);
        CHECK(kUnit, atlas->Stats().activeColorPageCount == 1u);
        CHECK(kUnit, atlas->Stats().colorMemoryBytesAllocated == kColorPageBytes);
        CHECK(kUnit, !atlas->GetColorPageInfo(1u).active);
        CHECK(kUnit, atlas->PagePixelsRgba8(1u).IsEmpty());
        CHECK(kUnit, atlas->ColorPageGeneration(0u) == page0Gen);
        CHECK(kUnit, heap.ActiveBytes() <= heapBytesBeforeFail);
        // Existing cached glyph on page 0 remains intact and zero-reraster hit.
        const uint64_t colorRasterBeforeHit = atlas->Stats().colorGlyphsRasterized;
        const AtlasGlyphEntry page0Hit =
            atlas->ResolveColorGlyph(GlyphKey{1u, 0x1F600u, 28u, 400u, 1000u, 0u, 1u}, StringView("NovaEmoji"), *raster);
        CHECK(kUnit, !page0Hit.isPlaceholder && page0Hit.isColorGlyph && page0Hit.pageIndex == 0u &&
                         atlas->Stats().colorGlyphsRasterized == colorRasterBeforeHit);

        // 3. Clear fault and retry -> page 1 MUST expand within exact 32,768 B budget!
        const AtlasGlyphEntry retryExpand = atlas->ResolveColorGlyph(page1Key, StringView("NovaEmoji"), *raster);
        CHECK(kUnit, !retryExpand.isPlaceholder && retryExpand.isColorGlyph && retryExpand.pageIndex == 1u);
        CHECK(kUnit, atlas->Stats().activeColorPageCount == 2u);
        CHECK(kUnit, atlas->Stats().colorMemoryBytesAllocated == 2u * kColorPageBytes);

        // 4. Dirty upload WriteBuffer + Submit failure preserve dirty flags and clear LastFlushed* rects; retry succeeds.
        const uint64_t uploadsBefore = atlas->Stats().dirtyUploadCount;
        dev->failNextWriteBuffer = true;
        CHECK(kUnit, atlas->FlushDirtyUploads().IsErr());
        CHECK(kUnit, dev->writeFailCount == 1u);
        CHECK(kUnit, atlas->GetColorPageInfo(0u).dirty && atlas->GetColorPageInfo(1u).dirty);
        CHECK(kUnit, atlas->LastFlushedDirtyRects().IsEmpty() && atlas->LastFlushedColorDirtyRects().IsEmpty());
        CHECK(kUnit, atlas->Stats().dirtyUploadCount == uploadsBefore);

        dev->failNextSubmit = true;
        CHECK(kUnit, atlas->FlushDirtyUploads().IsErr());
        CHECK(kUnit, dev->submitFailCount == 1u);
        CHECK(kUnit, atlas->GetColorPageInfo(0u).dirty && atlas->GetColorPageInfo(1u).dirty);
        CHECK(kUnit, atlas->LastFlushedDirtyRects().IsEmpty() && atlas->LastFlushedColorDirtyRects().IsEmpty());
        CHECK(kUnit, atlas->Stats().dirtyUploadCount == uploadsBefore);

        rhi::SubmissionToken uploadTok{};
        const Result<uint32_t> flushed = atlas->FlushDirtyUploads(&uploadTok);
        CHECK(kUnit, flushed.IsOk() && flushed.Value() == 3u && uploadTok.IsValid());
        CHECK(kUnit, !atlas->GetColorPageInfo(0u).dirty && !atlas->GetColorPageInfo(1u).dirty);
        CHECK(kUnit, atlas->LastFlushedColorDirtyRects().Size() == 2u);
        CHECK(kUnit, atlas->Stats().dirtyUploadCount == uploadsBefore + 1u);
        CHECK(kUnit, atlas->Stats().colorDirtyUploadCount == 1u);
        CHECK(kUnit, dev->WaitIdle().IsOk());

        // 5. R8 run FIFO wraparound (>128 runs) MUST NOT invalidate cached color runs!
        atlas->BeginFrame(2u);
        const StringView emojiRun("\xF0\x9F\x98\x80\xE2\x80\x8D\xF0\x9F\x9A\x80");
        const GlyphKey runKey{1u, 0xFFFCu, 28u, 400u, 1000u, 0u, 1u};
        const AtlasGlyphEntry colorRun1 =
            atlas->ResolveColorRun(runKey, StringView("NovaEmoji"), *raster, emojiRun, false);
        CHECK(kUnit, !colorRun1.isPlaceholder && colorRun1.isColorGlyph && colorRun1.pageIndex == 1u);
        const uint32_t colorRunCallsAfterFirst = raster->colorRunRasterCalls;
        for (uint32_t i = 0u; i < 132u; ++i) {
            char buf[24]{};
            const int n = snprintf(buf, sizeof(buf), "run_%03u", i);
            CHECK(kUnit, n > 0);
            atlas->BeginFrame(3u + i);
            const AtlasGlyphEntry r8Run =
                atlas->ResolveRun(GlyphKey{1u, 0xFFFCu, 16u, 400u, 1000u, 0u, 1u}, StringView("NovaCJK"), *raster,
                                  StringView(buf, static_cast<size_t>(n)), false);
            CHECK(kUnit, !r8Run.isPlaceholder);
        }
        const AtlasGlyphEntry colorRun2 =
            atlas->ResolveColorRun(runKey, StringView("NovaEmoji"), *raster, emojiRun, false);
        CHECK(kUnit, !colorRun2.isPlaceholder && colorRun2.isColorGlyph &&
                         colorRun2.pageIndex == colorRun1.pageIndex && colorRun2.atlasX == colorRun1.atlasX &&
                         raster->colorRunRasterCalls == colorRunCallsAfterFirst);

        atlas->Shutdown();
        CHECK(kUnit, dev->LiveTextureCount() == 0u && dev->LiveBufferCount() == 0u);
    }

    // 6. RmlUi color page callback upload failure -> next-frame retry pins color page & records GPU submission fence.
    {
        auto dev = MakeUnique<Core41FaultDevice>(alloc, alloc);
        auto g2d = MakeUnique<render::Graphics2D>(alloc);
        auto raster = MakeUnique<Core41ColorRasterizer>(alloc);
        auto ui = MakeUnique<UiSystem>(alloc);
        CHECK(kUnit, dev && g2d && raster && ui);
        if (!dev || !g2d || !raster || !ui) {
            return;
        }
        CHECK(kUnit, g2d->Initialize(alloc, 128u, 512u, 1024u).IsOk());
        UiSystemConfig cfg{};
        cfg.allocator = alloc;
        cfg.device = dev.Get();
        cfg.graphics2D = g2d.Get();
        cfg.rasterizer = raster.Get();
        cfg.meshSubmitMode = UiMeshSubmitMode::CpuTransformed;
        cfg.atlasConfig.pageWidth = 64u;
        cfg.atlasConfig.pageHeight = 64u;
        cfg.atlasConfig.maxPages = 2u;
        cfg.atlasConfig.colorPageWidth = 64u;
        cfg.atlasConfig.colorPageHeight = 64u;
        cfg.atlasConfig.colorMaxPages = 2u;
        cfg.atlasConfig.colorMemoryBudgetBytes = 2u * 64u * 64u * 4u;
        CHECK(kUnit, ui->Initialize(cfg).IsOk());

        const auto ctxRes = ui->CreateContext(StringView("core41_color_retry"), 320, 200, 1.0f);
        CHECK(kUnit, ctxRes.IsOk());
        if (ctxRes.IsOk()) {
            const UiContextHandle ctx = ctxRes.Value();
            const char* rml = "<rml><head><style>body{font-family:NovaEmoji;font-size:28px;}</style></head>"
                              "<body><div id='em'>\xF0\x9F\x98\x80</div></body></rml>";
            CHECK(kUnit, ui->LoadDocumentFromMemory(ctx, StringView(rml), StringView("c41.rml")).IsOk());
            CHECK(kUnit, ui->UpdateContext(ctx).IsOk());

            // Inject RGBA8 texture creation failure during first RenderContext callback upload.
            ui->BeginFrame();
            g2d->BeginFrame();
            dev->failNextRgbaTexture = true;
            CHECK(kUnit, ui->RenderContext(ctx, g2d.Get()).IsErr());
            CHECK(kUnit, g2d->Items().IsEmpty());
            ui->NotifyFrameSubmitted({});

            // Retry next frame -> succeeds, pins color page 0, and records GPU fence token cleanly!
            ui->BeginFrame();
            g2d->BeginFrame();
            CHECK(kUnit, ui->RenderContext(ctx, g2d.Get()).IsOk());
            CHECK(kUnit, !g2d->Items().IsEmpty() && g2d->MeshVertices().Size() >= 4u);
            CHECK(kUnit, ui->GetAtlas()->GetColorPageInfo(0u).pendingReaders > 0u);
            rhi::CommandEncoder enc;
            CHECK(kUnit, enc.Initialize(*dev, alloc).IsOk());
            const Result<rhi::CommandBuffer> cb = enc.Finish();
            CHECK(kUnit, cb.IsOk());
            const Result<rhi::SubmissionToken> sub = cb.IsOk() ? dev->Submit(cb.Value())
                                                               : Result<rhi::SubmissionToken>::Failure(cb.GetError());
            CHECK(kUnit, sub.IsOk() && sub.Value().IsValid());
            const rhi::SubmissionToken frameTok = sub.IsOk() ? sub.Value() : rhi::SubmissionToken{};
            ui->NotifyFrameSubmitted(frameTok);
            CHECK(kUnit, ui->GetAtlas()->GetColorPageInfo(0u).pendingReaders == 0u);
            CHECK(kUnit, ui->GetAtlas()->GetColorPageInfo(0u).lastSubmittedToken == frameTok);

            // 7. CORE-49 G-02: Corrupt font binary rejected without version bump; valid SFNT header accepted & bumps version.
            const int32_t fontVerBeforeCorrupt = ui->GetPrimaryFontVersion(20);
            const uint8_t badFont[8] = {0xDEu, 0xADu, 0xBEu, 0xEFu, 0x00u, 0xFFu, 0x13u, 0x37u};
            CHECK(kUnit, ui->LoadFontFaceFromMemory(StringView("BadFont"), Span<const uint8_t>(badFont, sizeof(badFont)))
                             .IsErr());
            CHECK(kUnit, ui->GetPrimaryFontVersion(20) == fontVerBeforeCorrupt);
            const uint8_t validSfnt[28] = {
                0x00u, 0x01u, 0x00u, 0x00u, 0u, 1u, 0u, 16u, 0u, 0u, 0u, 0u,
                'h', 'e', 'a', 'd', 0u, 0u, 0u, 0u, 0u, 0u, 0u, 28u, 0u, 0u, 0u, 0u,
            };
            CHECK(kUnit, ui->LoadFontFaceFromMemory(StringView("ValidSfnt"),
                                                    Span<const uint8_t>(validSfnt, sizeof(validSfnt)))
                             .IsOk());
            CHECK(kUnit, ui->GetPrimaryFontVersion(20) > fontVerBeforeCorrupt);
        }
        ui->Shutdown();
        g2d.Reset();
        CHECK(kUnit, dev->LiveTextureCount() == 0u && dev->LiveBufferCount() == 0u);
    }

    CHECK(kUnit, heap.ActiveCount() == 0u && heap.ActiveBytes() == 0u && heap.InvalidDeallocationCount() == 0u);
    if (g_failures == failBefore) {
        printf("PASS CORE41-GLYPH-RECOVERY tight_color_budget_gap=0 upload_retry=1 run_fifo_isolated=1 rml_color_fence=1 "
               "leaks=0\n");
    }
}

// ---- CORE-42 + CORE-43: UI Font Bridge UAX #29/#14/#9 Consumer Wiring & Honesty Regression ----
void TestCore42And43UiUnicodeBidi() noexcept {
    constexpr const char* kUnit = "CORE42-43-UI-UNICODE-BIDI";
    const int failBefore = g_failures;

    struct NoShapingFixedRasterizer final : IGlyphRasterizer {
        [[nodiscard]] bool SupportsTextRuns() const noexcept override { return false; }
        [[nodiscard]] bool SupportsColorGlyphs() const noexcept override { return false; }
        [[nodiscard]] GlyphRasterizerBackend BackendKind() const noexcept override {
            return GlyphRasterizerBackend::DesktopDeterministic;
        }
        [[nodiscard]] FontFaceMetrics QueryFaceMetrics(StringView, uint16_t pixelSize, uint16_t,
                                                       float scale) const noexcept override {
            FontFaceMetrics fm{};
            fm.pixelSize = pixelSize;
            fm.scale = scale;
            fm.ascent = 16.0f;
            fm.descent = 4.0f;
            fm.lineSpacing = 20.0f;
            fm.xHeight = 10.0f;
            fm.actualFontId = 7u;
            return fm;
        }
        [[nodiscard]] bool RasterizeGlyph(const GlyphRasterizeRequest& req, Span<uint8_t> pixels,
                                          RasterizedGlyphInfo& info) noexcept override {
            info = RasterizedGlyphInfo{};
            info.actualFontId = 7u;
            info.actualScale = 1.0f;
            info.found = true;
            const uint32_t cp = req.codepoint;
            if (IsZeroWidthWhitespace(cp) || cp == 0x2060u || cp == 0x061Cu || cp == 0x200Eu || cp == 0x200Fu ||
                (cp >= 0x202Au && cp <= 0x202Eu) || (cp >= 0x2066u && cp <= 0x2069u)) {
                info.advancePx = 0;
                info.isWhitespace = true;
                return true;
            }
            info.advancePx = 10;
            if (cp == ' ' || cp == '\t' || cp == 0x00A0u || cp == 0x2007u || cp == 0x202Fu || cp == 0x3000u) {
                info.isWhitespace = true;
                return true;
            }
            info.bitmapWidth = 8;
            info.bitmapHeight = 8;
            info.bearingX = 1;
            info.bearingY = 8;
            if (pixels.Size() >= 64u && pixels.Data() != nullptr) {
                memset(pixels.Data(), 200, 64u);
            }
            return true;
        }
    };

    HeapAllocator heap{};
    const AllocatorContext alloc = heap.Context();
    {
        rhi::DeviceDesc desc{};
        desc.backend = rhi::BackendType::Null;
        auto devRes = rhi::NullDevice::Create(alloc, desc);
        auto g2d = MakeUnique<render::Graphics2D>(alloc);
        auto raster = MakeUnique<NoShapingFixedRasterizer>(alloc);
        auto ui = MakeUnique<UiSystem>(alloc);
        CHECK(kUnit, devRes.IsOk() && g2d && raster && ui);
        if (devRes.IsErr() || !g2d || !raster || !ui) {
            return;
        }
        CHECK(kUnit, g2d->Initialize(alloc, 64u, 256u, 512u).IsOk());

        UiSystemConfig cfg{};
        cfg.allocator = alloc;
        cfg.device = devRes.Value().Get();
        cfg.graphics2D = g2d.Get();
        cfg.rasterizer = raster.Get();
        CHECK(kUnit, ui->Initialize(cfg).IsOk());

        // Honesty invariant on WebCanvas capability probe.
        CHECK(kUnit, !ui->GetWebCanvasTextCapabilities().certifiedShaping);

        auto query = [&](StringView text, UiTextDirection dir, float maxW, UiTextParagraphLayout& out) noexcept -> bool {
            UiTextLayoutRequest req{};
            req.family = StringView("NovaCJK");
            req.pixelSize = 20;
            req.scale = 1.0f;
            req.maxWidthPx = maxW;
            req.direction = dir;
            const Result<void> r = ui->QueryParagraphLayout(text, req, alloc, out);
            return r.IsOk() && !out.certifiedShaping;
        };

        // ---- 1. CORE-42 UAX #29 GB11 & GB9c cluster parity ----
        struct ClusterExpect {
            const char* text;
            uint32_t expectedClusters;
        };
        const ClusterExpect clusterCases[] = {
            {"\xF0\x9F\x87\xBA\xE2\x80\x8D\xF0\x9F\x98\x80", 2u},             // 🇺 + ZWJ + 😀 (RI+ZWJ must split)
            {"\xF0\x9F\x98\x80\xE2\x80\x8D\xE2\x80\x8D\xF0\x9F\x98\x80", 2u}, // 😀 + ZWJ + ZWJ + 😀
            {"\xF0\x9F\x8F\xBD\xE2\x80\x8D\xF0\x9F\x98\x80", 2u},             // 🏽 + ZWJ + 😀
            {"\xF0\x9F\x91\xA8\xE2\x80\x8D\xF0\x9F\x91\xA9\xE2\x80\x8D\xF0\x9F\x91\xA7\xE2\x80\x8D\xF0\x9F\x91\xA6", 1u}, // 👨‍👩‍👧‍👦
            {"\xF0\x9F\x91\xA9\xF0\x9F\x8F\xBD\xE2\x80\x8D\xE2\x9A\x95\xEF\xB8\x8F", 1u}, // 👩🏽‍⚕️
            {"\xF0\x9F\x87\xBA\xF0\x9F\x87\xB8", 1u},                         // 🇺🇸
            {"\xF0\x9F\x87\xBA\xF0\x9F\x87\xB8\xF0\x9F\x87\xAF\xF0\x9F\x87\xB5", 2u}, // 🇺🇸🇯🇵
            {"\xE0\xA4\x95\xE0\xA5\x8D\xE0\xA4\xB7", 1u},                     // Devanagari क्ष (GB9c)
            {"\xE0\xA4\x95\xE0\xA5\x8D\xE0\xA4\xA4\xE0\xA5\x8D\xE0\xA4\xB0", 1u}, // Devanagari क्त्र
            {"\xE0\xA4\x95\xE0\xA4\xBC\xE0\xA5\x8D\xE0\xA4\xB6", 1u},         // Devanagari क़्श (Nukta+Virama)
            {"\xE0\xA4\x95\xE0\xA5\x8D\xE2\x80\x8D\xE0\xA4\xB7", 1u},         // क + ् + ZWJ + ष
            {"\xE0\xA6\x95\xE0\xA7\x8D\xE0\xA6\xB7", 1u},                     // Bengali ক্ষ (GB9c)
            {"\xE0\xA4\x95\xE0\xA4\xA4", 2u},                                 // कत (no linker -> 2)
        };
        for (const ClusterExpect& tc : clusterCases) {
            UiTextParagraphLayout lay{};
            CHECK(kUnit, query(StringView(tc.text), UiTextDirection::Auto, 0.0f, lay));
            CHECK(kUnit, !lay.hasUtf8Errors && !lay.certifiedShaping);
            CHECK(kUnit, lay.clusters.Size() == tc.expectedClusters);
        }

        // Mid-cluster caret clamping on 25-byte ZWJ family emoji + 'Z'.
        {
            const char kFamZ[] =
                "\xF0\x9F\x91\xA8\xE2\x80\x8D\xF0\x9F\x91\xA9\xE2\x80\x8D\xF0\x9F\x91\xA7\xE2\x80\x8D\xF0\x9F\x91\xA6Z";
            UiTextParagraphLayout lay{};
            CHECK(kUnit, query(StringView(kFamZ, sizeof(kFamZ) - 1u), UiTextDirection::Ltr, 0.0f, lay));
            CHECK(kUnit, lay.clusters.Size() == 2u && lay.clusters.Data()[0].logicalEndByte == 25u);
            for (uint32_t b = 1u; b < 25u; ++b) {
                const auto caret = ui->QueryLayoutCaret(lay, b);
                CHECK(kUnit, caret.IsOk() && caret.Value().byteOffset == 0u);
            }
        }

        // ---- 2. CORE-42 UAX #14 LB11/LB12/LB12a no-break glue & Word Joiner in UI soft-wrap ----
        {
            // "Hello 100\u00A0km": 6 chars ("Hello ", 60px) + 6 chars ("100\u00A0km", 60px).
            // At maxWidth=85px, MUST wrap after "Hello " and keep entire "100\u00A0km" intact on line 1!
            UiTextParagraphLayout lay{};
            CHECK(kUnit, query(StringView("Hello 100\xC2\xA0km"), UiTextDirection::Ltr, 85.0f, lay));
            CHECK(kUnit, lay.lineCount == 2u && lay.clusters.Size() == 12u);
            for (uint32_t i = 0u; i < 6u; ++i) {
                CHECK(kUnit, lay.clusters.Data()[i].lineIndex == 0u);
            }
            for (uint32_t i = 6u; i < 12u; ++i) {
                CHECK(kUnit, lay.clusters.Data()[i].lineIndex == 1u);
            }
        }
        {
            // "Hello 100\u202F%": NNBSP glue must keep "100\u202F%" intact on line 1.
            UiTextParagraphLayout lay{};
            CHECK(kUnit, query(StringView("Hello 100\xE2\x80\xAF%"), UiTextDirection::Ltr, 85.0f, lay));
            CHECK(kUnit, lay.lineCount == 2u && lay.clusters.Size() == 11u);
            for (uint32_t i = 6u; i < 11u; ++i) {
                CHECK(kUnit, lay.clusters.Data()[i].lineIndex == 1u);
            }
        }
        {
            // "Hi non\u2011breaking": Non-breaking hyphen must keep "non\u2011breaking" intact on line 1.
            UiTextParagraphLayout lay{};
            CHECK(kUnit, query(StringView("Hi non\xE2\x80\x91" "breaking"), UiTextDirection::Ltr, 125.0f, lay));
            CHECK(kUnit, lay.lineCount == 2u && lay.clusters.Size() == 15u);
            for (uint32_t i = 3u; i < 15u; ++i) {
                CHECK(kUnit, lay.clusters.Data()[i].lineIndex == 1u);
            }
        }
        {
            // "AB 你\u2060好": Word Joiner (0px) glues 你 and 好; at maxWidth=35px wraps after "AB ".
            UiTextParagraphLayout lay{};
            CHECK(kUnit, query(StringView("AB \xE4\xBD\xA0\xE2\x81\xA0\xE5\xA5\xBD"), UiTextDirection::Ltr, 35.0f, lay));
            CHECK(kUnit, lay.lineCount == 2u && lay.clusters.Size() == 6u);
            CHECK(kUnit, lay.clusters.Data()[3].lineIndex == 1u && lay.clusters.Data()[4].lineIndex == 1u &&
                             lay.clusters.Data()[5].lineIndex == 1u);
        }

        // ---- 3. CORE-42 invalid UTF-8 graceful degradation + immediate recovery ----
        {
            const char kBad[] = "OK\xFF\xFE!";
            UiTextParagraphLayout badLay{};
            CHECK(kUnit, query(StringView(kBad, sizeof(kBad) - 1u), UiTextDirection::Auto, 0.0f, badLay));
            CHECK(kUnit, badLay.hasUtf8Errors && !badLay.certifiedShaping);
            UiTextParagraphLayout goodLay{};
            CHECK(kUnit, query(StringView("Recovered"), UiTextDirection::Auto, 0.0f, goodLay));
            CHECK(kUnit, !goodLay.hasUtf8Errors && !goodLay.certifiedShaping && goodLay.clusters.Size() == 9u);
        }

        // ---- 4. CORE-43 G-01: Auto direction excludes Arabic-Indic digits, combining marks, and LRI isolates ----
        {
            UiTextParagraphLayout lay1{};
            CHECK(kUnit, query(StringView("\xD9\xA1\xD9\xA2 ABC \xD7\x90\xD7\x91\xD7\x92"), UiTextDirection::Auto, 0.0f, lay1));
            CHECK(kUnit, lay1.resolvedDirection == UiTextDirection::Ltr && !lay1.certifiedShaping);

            UiTextParagraphLayout lay2{};
            CHECK(kUnit, query(StringView("\xD9\x8E ABC"), UiTextDirection::Auto, 0.0f, lay2));
            CHECK(kUnit, lay2.resolvedDirection == UiTextDirection::Ltr && !lay2.certifiedShaping);

            UiTextParagraphLayout lay3{};
            CHECK(kUnit, query(StringView("\xE2\x81\xA6" "ABC\xE2\x81\xA9 \xD8\xB3\xD8\xB9\xD8\xB1"), UiTextDirection::Auto,
                               0.0f, lay3));
            CHECK(kUnit, lay3.resolvedDirection == UiTextDirection::Rtl && !lay3.certifiedShaping);

            // "سعر ١٢٣": Arabic-Indic digits MUST remain LTR (even bidiLevel, minX(١) < minX(٢) < minX(٣)).
            UiTextParagraphLayout lay4{};
            CHECK(kUnit, query(StringView("\xD8\xB3\xD8\xB9\xD8\xB1 \xD9\xA1\xD9\xA2\xD9\xA3"), UiTextDirection::Auto,
                               0.0f, lay4));
            CHECK(kUnit, lay4.resolvedDirection == UiTextDirection::Rtl && lay4.clusters.Size() == 7u);
            const UiTextClusterInfo& cSeen = lay4.clusters.Data()[0];
            const UiTextClusterInfo& cRa = lay4.clusters.Data()[2];
            const UiTextClusterInfo& d1 = lay4.clusters.Data()[4];
            const UiTextClusterInfo& d2 = lay4.clusters.Data()[5];
            const UiTextClusterInfo& d3 = lay4.clusters.Data()[6];
            CHECK(kUnit, cSeen.isRtl && cSeen.leadingX > cRa.leadingX);
            CHECK(kUnit, !d1.isRtl && !d2.isRtl && !d3.isRtl);
            CHECK(kUnit, (d1.bidiLevel & 1u) == 0u && d1.bidiLevel == 2u);
            CHECK(kUnit, d1.minX < d2.minX && d2.minX < d3.minX && d3.maxX < cRa.minX);
        }

        // ---- 5. CORE-43 G-02: "سعر 123 ABC" RTL visual ordering (ABC < 123 < سعر, separate runs) ----
        {
            UiTextParagraphLayout lay{};
            CHECK(kUnit, query(StringView("\xD8\xB3\xD8\xB9\xD8\xB1 123 ABC"), UiTextDirection::Rtl, 0.0f, lay));
            CHECK(kUnit, lay.resolvedDirection == UiTextDirection::Rtl && lay.clusters.Size() == 11u);
            const UiTextClusterInfo& cSeen = lay.clusters.Data()[0];
            const UiTextClusterInfo& cRa = lay.clusters.Data()[2];
            const UiTextClusterInfo& c1 = lay.clusters.Data()[4];
            const UiTextClusterInfo& c3 = lay.clusters.Data()[6];
            const UiTextClusterInfo& cA = lay.clusters.Data()[8];
            const UiTextClusterInfo& cC = lay.clusters.Data()[10];
            CHECK(kUnit, cSeen.isRtl && cSeen.leadingX > cRa.leadingX);
            CHECK(kUnit, !c1.isRtl && !c3.isRtl && c1.minX < c3.minX);
            CHECK(kUnit, !cA.isRtl && !cC.isRtl && cA.minX < cC.minX);
            CHECK(kUnit, cC.maxX < c1.minX && c3.maxX < cRa.minX);
            CHECK(kUnit, lay.runs.Size() >= 4u);

            // Cache hit preserves exact layout & certifiedShaping == false.
            UiTextParagraphLayout cached{};
            CHECK(kUnit, query(StringView("\xD8\xB3\xD8\xB9\xD8\xB1 123 ABC"), UiTextDirection::Rtl, 0.0f, cached));
            CHECK(kUnit, cached.fromCache && !cached.certifiedShaping && cached.clusters.Size() == 11u);
        }

        // ---- 6. CORE-43 W4 CS glue ("سعر 1\u00A0000" & "سعر 1\u202F000") ----
        {
            const char* csCases[] = {
                "\xD8\xB3\xD8\xB9\xD8\xB1 1\xC2\xA0" "000",
                "\xD8\xB3\xD8\xB9\xD8\xB1 1\xE2\x80\xAF" "000",
            };
            for (const char* text : csCases) {
                UiTextParagraphLayout lay{};
                CHECK(kUnit, query(StringView(text), UiTextDirection::Rtl, 0.0f, lay));
                CHECK(kUnit, lay.clusters.Size() == 9u);
                for (uint32_t i = 4u; i < 9u; ++i) {
                    CHECK(kUnit, !lay.clusters.Data()[i].isRtl && (lay.clusters.Data()[i].bidiLevel & 1u) == 0u);
                    if (i > 4u) {
                        CHECK(kUnit, lay.clusters.Data()[i - 1u].minX < lay.clusters.Data()[i].minX);
                    }
                }
            }
        }

        // ---- 7. CORE-43 LRI/PDI isolates + hit-test + selection rects ----
        {
            const char kIso[] =
                "\xD8\xB3\xD8\xB9\xD8\xB1 \xE2\x81\xA6Nova 2026\xE2\x81\xA9 \xD7\xA9\xD7\x9C\xD7\x95\xD7\x9D";
            UiTextParagraphLayout lay{};
            CHECK(kUnit, query(StringView(kIso, sizeof(kIso) - 1u), UiTextDirection::Rtl, 0.0f, lay));
            CHECK(kUnit, lay.resolvedDirection == UiTextDirection::Rtl && lay.clusters.Size() == 20u);
            const UiTextClusterInfo& cSeen = lay.clusters.Data()[0];
            const UiTextClusterInfo& cLri = lay.clusters.Data()[4];
            const UiTextClusterInfo& cN = lay.clusters.Data()[5];
            const UiTextClusterInfo& c6 = lay.clusters.Data()[13];
            const UiTextClusterInfo& cPdi = lay.clusters.Data()[14];
            const UiTextClusterInfo& cShin = lay.clusters.Data()[16];
            CHECK(kUnit, cLri.maxX == cLri.minX && cPdi.maxX == cPdi.minX);
            CHECK(kUnit, !cN.isRtl && !c6.isRtl && cN.minX < c6.minX);
            CHECK(kUnit, cShin.isRtl && cShin.maxX <= cN.minX && c6.maxX <= cSeen.minX);

            const auto hitN = ui->HitTestLayoutPoint(lay, cN.minX + 2.0f, cN.y + 5.0f);
            CHECK(kUnit, hitN.IsOk() && hitN.Value() == cN.logicalStartByte);
            const auto hitSeen = ui->HitTestLayoutPoint(lay, cSeen.maxX - 2.0f, cSeen.y + 5.0f);
            CHECK(kUnit, hitSeen.IsOk() && hitSeen.Value() == cSeen.logicalStartByte);

            UiRectF selRects[16]{};
            const auto selCount =
                ui->QueryLayoutSelectionRects(lay, 0u, lay.textLengthBytes, Span<UiRectF>(selRects, 16u));
            CHECK(kUnit, selCount.IsOk() && selCount.Value() >= 1u);
            for (uint32_t r = 0u; r < selCount.Value() && r < 16u; ++r) {
                CHECK(kUnit, !selRects[r].IsEmpty());
            }
        }

        // ---- 8. CORE-43 multi-line BidiClass::B isolation ("Hi\n سعر") & L1 trailing space ----
        {
            UiTextParagraphLayout lay{};
            CHECK(kUnit, query(StringView("Hi\n \xD8\xB3\xD8\xB9\xD8\xB1"), UiTextDirection::Auto, 0.0f, lay));
            CHECK(kUnit, lay.resolvedDirection == UiTextDirection::Ltr && lay.lineCount == 2u &&
                             lay.clusters.Size() == 7u);
            const UiTextClusterInfo& cSpace = lay.clusters.Data()[3];
            const UiTextClusterInfo& cRa = lay.clusters.Data()[6];
            CHECK(kUnit, cSpace.lineIndex == 1u && cSpace.bidiLevel == 0u && !cSpace.isRtl);
            CHECK(kUnit, cSpace.maxX <= cRa.minX + 0.01f);
        }
        {
            // RTL soft wrap: "مرحبا Nova world" -> line 0 ends with trailing space reset to RTL level 1 (leftmost).
            UiTextParagraphLayout lay{};
            CHECK(kUnit, query(StringView("\xD9\x85\xD8\xB1\xD8\xAD\xD8\xA8\xD8\xA7 Nova world"), UiTextDirection::Rtl,
                               115.0f, lay));
            CHECK(kUnit, lay.lineCount == 2u && lay.clusters.Size() == 16u);
            const UiTextClusterInfo& cTrailSpace = lay.clusters.Data()[10];
            CHECK(kUnit, cTrailSpace.lineIndex == 0u && cTrailSpace.bidiLevel == 1u && cTrailSpace.isRtl &&
                             cTrailSpace.visualOrder == 0u);
        }

        ui->Shutdown();
        g2d.Reset();
        CHECK(kUnit, devRes.Value()->LiveTextureCount() == 0u && devRes.Value()->LiveBufferCount() == 0u);
    }

    CHECK(kUnit, heap.ActiveCount() == 0u && heap.ActiveBytes() == 0u && heap.InvalidDeallocationCount() == 0u);
    if (g_failures == failBefore) {
        printf("PASS CORE42-43-UI-UNICODE-BIDI gb11=1 gb9c=1 lb11_glue=1 bidi_g01=1 bidi_g02=1 isolates=1 honesty=0 leaks=0\n");
    }
}

int main() {
    // Keep each fixture on an independent call frame under the default wasm32
    // stack. A single inlined caller otherwise competes with nested RML parsing.
    constexpr void (*cases[])() noexcept = {
        TestG11Core,
        TestCore41GlyphRecovery,
        TestCore42And43UiUnicodeBidi,
        TestMeasuredLabelEviction,
        []() noexcept { TestMenuLayoutRetry(); },
        []() noexcept { TestMenuLayoutRetry(true); },
        TestG11HudReuse,
        TestC15Atlas,
        TestC15Locale,
#if defined(NOVA_UI_VERIFY_LOCALE)
        TestC15Server,
#endif
        TestC15Cost,
        TestUI01,
        TestUI02,
        TestUI03,
        TestGEOM01,
        TestGEOM02,
        TestContextViewport,
        TestViewportLayoutRetry,
        TestGEOM03,
        TestFONT01,
        TestFONT02,
        TestFONT03,
        TestFONT04,
        TestFONT05,
        TestFONT06,
        TestMODEL01,
        TestMODEL02,
        TestMODEL03,
        TestMODEL04,
        TestHUD01_And_HUD02,
    };
    for (auto runCase : cases) runCase();

    printf("NOVA_UI_TESTS passed_units=%d/18 failures=%d\n", g_passedUnits, g_failures);
    return (g_failures == 0 && g_passedUnits == 18) ? 0 : 1;
}
