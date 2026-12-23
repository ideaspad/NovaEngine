#include <math.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "backends/null/null_device.hpp"
#include "memory/allocator.hpp"
#include "renderer2d.hpp"
#include "ui.hpp"
#include "ui_presentation_bridge.hpp"
#include "ui_presentation_rmlui_host.hpp"

namespace {

using namespace nova;
using namespace nova::ui;
using namespace nova::ui_presentation;

int g_failures = 0;
int g_passedUnits = 0;

void CheckCond(bool cond, const char* unit, const char* expr, int line) noexcept {
    if (!cond) {
        printf("FAIL [%s] line %d: %s\n", unit, line, expr);
        ++g_failures;
    }
}

#define CHECK(unit, expr) CheckCond((expr), (unit), #expr, __LINE__)

[[nodiscard]] bool ApproxEq(float a, float b, float eps = 1e-4f) noexcept {
    return fabsf(a - b) <= eps;
}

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
        if (g2d.Initialize(allocator, 512u, 2048u, 4096u).IsErr()) {
            return false;
        }
        return true;
    }

    rhi::TextureHandle CreateDummyTexture(uint32_t w, uint32_t h) noexcept {
        rhi::TextureDesc td{};
        td.extent = rhi::Extent3D{w, h, 1u};
        td.mipLevels = 1u;
        td.format = rhi::Format::RGBA8Unorm;
        td.usage = rhi::TextureUsage::Sampled | rhi::TextureUsage::ColorAttachment;
        Result<rhi::TextureHandle> res = device->CreateTexture(td);
        return res.IsOk() ? res.Value() : rhi::TextureHandle{};
    }
};

// Reference RML + RCSS from docs/architecture/presentation/rmlui.md §2 (nested scrollboxes + CJK text).
static const char* kPreviewRcss =
    "body { font-family: NovaCJK; font-size: 16px; width: 320px; height: 240px; }\n"
    "#scroll { display: block; width: 320px; height: 200px; overflow: auto; }\n"
    "#card { display: block; position: relative; z-index: 0; width: 280px; height: 160px; overflow: hidden; background-color: #182030; }\n"
    "nova-view { display: block; pointer-events: none; }\n"
    "#portrait, #sparks { position: absolute; left: 0px; top: 0px; width: 280px; height: 160px; }\n"
    "#portrait { z-index: 1; pointer-events: auto; }\n"
    "#sparks { z-index: 2; }\n"
    "#title { display: block; position: absolute; left: 8px; top: 8px; z-index: 3; pointer-events: none; color: #ffffff; }\n"
    "#ui_actor { display: block; position: relative; z-index: 0; width: 200px; height: 120px; }\n"
    "#close { display: block; width: 80px; height: 32px; background-color: #3a6ea5; color: #ffffff; }\n";

static const char* kPreviewRml =
    "<rml>\n"
    "  <head>\n"
    "    <title>\xE8\xA7\x92\xE8\x89\xB2\xE9\xA2\x84\xE8\xA7\x88</title>\n"
    "    <link type=\"text/rcss\" href=\"preview.rcss\"/>\n"
    "  </head>\n"
    "  <body data-model=\"preview\">\n"
    "    <div id=\"scroll\">\n"
    "      <div id=\"card\">\n"
    "        <nova-view id=\"portrait\" view-key=\"portrait\" fit=\"contain\" input-mode=\"box\"></nova-view>\n"
    "        <nova-view id=\"sparks\" view-key=\"sparks\" fit=\"contain\" input-mode=\"none\"></nova-view>\n"
    "        <span id=\"title\">{{ caption }}</span>\n"
    "      </div>\n"
    "      <nova-view id=\"ui_actor\" view-key=\"actor\" fit=\"cover\" input-mode=\"none\"></nova-view>\n"
    "    </div>\n"
    "    <button id=\"close\" data-event-click=\"dismiss()\">\xE5\x85\xB3\xE9\x97\xAD</button>\n"
    "  </body>\n"
    "</rml>\n";

static const char* kNoSlotCjkRml =
    "<rml>\n"
    "  <head><link type=\"text/rcss\" href=\"preview.rcss\"/></head>\n"
    "  <body>\n"
    "    <div id=\"card\"><span id=\"title\">\xE8\xA7\x92\xE8\x89\xB2\xE9\xA2\x84\xE8\xA7\x88</span></div>\n"
    "    <button id=\"close\">\xE5\x85\xB3\xE9\x97\xAD</button>\n"
    "  </body>\n"
    "</rml>\n";

[[nodiscard]] SlotBindingDesc MakeBaseSlot(const char* key, uint64_t worldKey, uint64_t srcId, SlotSourceKind kind,
                                           SlotRenderMode renderMode, SlotOwnership ownership,
                                           PresentationClockDomain clock, Vec2 extent, SlotFitMode fit,
                                           SlotInputMode inputMode, bool peAuto, bool required) noexcept {
    SlotBindingDesc s{};
    s.viewKey.Assign(StringView(key));
    s.sourceWorldKey = worldKey;
    s.sourceInstanceId = srcId;
    s.sourceKind = kind;
    s.renderMode = renderMode;
    s.ownership = ownership;
    s.clockDomain = clock;
    s.sourceExtent = extent;
    s.fitMode = fit;
    s.inputMode = inputMode;
    s.elementPointerEventsAuto = peAuto;
    s.required = required;
    return s;
}

[[nodiscard]] PresentationSourceDesc MakeColorPatchSource(uint64_t worldKey, uint64_t srcId, SlotSourceKind kind,
                                                          PresentationClockDomain clock, Vec2 extent,
                                                          const ColorPremulF& c0, render::BlendMode2D blend0,
                                                          bool addSecond = false,
                                                          const ColorPremulF& c1 = ColorPremulF{},
                                                          render::BlendMode2D blend1 = render::BlendMode2D::PremultipliedAlpha) noexcept {
    PresentationSourceDesc src{};
    src.worldKey = worldKey;
    src.sourceInstanceId = srcId;
    src.kind = kind;
    src.clockDomain = clock;
    src.extent = extent;
    src.primitiveCount = addSecond ? 2u : 1u;

    src.primitives[0].localRect = RectF{0.0f, 0.0f, extent.x, extent.y};
    src.primitives[0].color = c0;
    src.primitives[0].blendMode = blend0;
    src.primitives[0].localPartOrder = 0u;
    src.primitives[0].stableSourceId = srcId * 10u + 1u;

    if (addSecond) {
        src.primitives[1].localRect = RectF{0.0f, 0.0f, extent.x, extent.y};
        src.primitives[1].color = c1;
        src.primitives[1].blendMode = blend1;
        src.primitives[1].localPartOrder = 1u;
        src.primitives[1].stableSourceId = srcId * 10u + 2u;
    }
    return src;
}

// Mock optional Spine adapter verifying @p16-spine-bridge hookup without Spine headers.
class MockSpineAdapter final : public ISpineSlotSourceAdapter {
public:
    uint64_t actorWorldKey = 100u;
    uint64_t actorId = 9001u;
    bool actorAlive = true;
    uint32_t evaluateCalls = 0u;
    uint32_t releaseCalls = 0u;
    SlotOwnership lastReleaseOwnership = SlotOwnership::Borrow;
    uint32_t currentPoseSeq = 0u;

    bool HasActor(uint64_t worldKey, uint64_t sourceInstanceId) const noexcept override {
        return actorAlive && worldKey == actorWorldKey && sourceInstanceId == actorId;
    }

    Result<uint32_t> EvaluatePoseOnce(const SpinePoseRequest& /*request*/) noexcept override {
        ++evaluateCalls;
        ++currentPoseSeq;
        return Result<uint32_t>::Success(currentPoseSeq);
    }

    Result<uint32_t> ExtractDrawSpans(uint64_t worldKey, uint64_t sourceInstanceId, uint32_t poseSequence,
                                      Span<SpineSlotDrawSpan> outSpans) const noexcept override {
        if (!HasActor(worldKey, sourceInstanceId) || outSpans.Size() < 2u) {
            return Result<uint32_t>::Failure(Error{ErrorCode::OutOfCapacity, StringView("mock_spine"),
                                                   StringView("insufficient span buffer"), 0u});
        }
        // Body + weapon span (two overlapping alpha=0.5 premul parts).
        outSpans.Data()[0] = SpineSlotDrawSpan{};
        outSpans.Data()[0].skeletonInstanceId = sourceInstanceId;
        outSpans.Data()[0].poseSequence = poseSequence;
        outSpans.Data()[0].slotIndex = 0u;
        outSpans.Data()[0].localOrder = 1u;
        outSpans.Data()[0].localBounds = RectF{0.0f, 0.0f, 140.0f, 140.0f};
        outSpans.Data()[0].tintColor = ColorPremulF{0.5f, 0.0f, 0.0f, 0.5f};
        outSpans.Data()[0].blendMode = render::BlendMode2D::PremultipliedAlpha;

        outSpans.Data()[1] = SpineSlotDrawSpan{};
        outSpans.Data()[1].skeletonInstanceId = sourceInstanceId;
        outSpans.Data()[1].poseSequence = poseSequence;
        outSpans.Data()[1].slotIndex = 1u;
        outSpans.Data()[1].localOrder = 2u;
        outSpans.Data()[1].localBounds = RectF{0.0f, 0.0f, 140.0f, 140.0f};
        outSpans.Data()[1].tintColor = ColorPremulF{0.0f, 0.0f, 0.5f, 0.5f};
        outSpans.Data()[1].blendMode = render::BlendMode2D::PremultipliedAlpha;
        return Result<uint32_t>::Success(2u);
    }

    void ReleaseSubscription(uint64_t /*worldKey*/, uint64_t /*sourceInstanceId*/,
                             SlotOwnership ownership) noexcept override {
        ++releaseCalls;
        lastReleaseOwnership = ownership;
        if (ownership == SlotOwnership::Own) {
            actorAlive = false;
        }
    }
};

// ---- P20-01: Document slot mounting, validation rejections, optional missing source, & no-slot CJK regression ----
void TestP20_01_MountValidationAndCjkRegression() noexcept {
    const int failBefore = g_failures;
    const char* kUnit = "P20-01";

    TestRhiFixture fx;
    CHECK(kUnit, fx.Init());

    UiSystem ui;
    UiSystemConfig cfg{};
    cfg.allocator = fx.allocator;
    cfg.device = fx.device.Get();
    cfg.graphics2D = &fx.g2d;
    CHECK(kUnit, ui.Initialize(cfg).IsOk());
    CHECK(kUnit, RegisterNovaViewRmlUiElement().IsOk());

    CHECK(kUnit, ui.SetMemoryFile(StringView("preview.rcss"), StringView(kPreviewRcss)).IsOk());
    CHECK(kUnit, ui.SetMemoryFile(StringView("no_slot_cjk.rml"), StringView(kNoSlotCjkRml)).IsOk());

    // No-slot CJK document regression: measure text, layout, render & button hit remain intact.
    Result<UiContextHandle> ctxRes = ui.CreateContext(StringView("preview_ctx"), 320, 240, 1.0f);
    CHECK(kUnit, ctxRes.IsOk());
    const UiContextHandle ctx = ctxRes.Value();
    Result<UiDocumentHandle> noSlotDoc = ui.LoadDocumentFromFile(ctx, StringView("no_slot_cjk.rml"));
    CHECK(kUnit, noSlotDoc.IsOk());
    CHECK(kUnit, ui.UpdateContext(ctx).IsOk());
    Result<UiTextMetrics> cjkMetrics = ui.MeasureText(StringView("\xE8\xA7\x92\xE8\x89\xB2\xE9\xA2\x84\xE8\xA7\x88"), 16);
    CHECK(kUnit, cjkMetrics.IsOk() && cjkMetrics.Value().cjkCount == 4u && cjkMetrics.Value().widthPx > 0);
    fx.g2d.BeginFrame();
    CHECK(kUnit, ui.RenderContext(ctx, &fx.g2d).IsOk());
    CHECK(kUnit, fx.g2d.Items().Size() > 0u);
    CHECK(kUnit, ui.CloseDocument(ctx, noSlotDoc.Value()).IsOk());

    // Mount validation tests on UiPresentationBridge.
    static UiPresentationBridge bridge;
    bridge.Initialize(101u, 1u);

    const uint64_t worldA = 1000u;
    const uint64_t worldB = 2000u;
    CHECK(kUnit, bridge.RegisterSource(MakeColorPatchSource(
                     worldA, 1u, SlotSourceKind::ColorPatchMatrix, PresentationClockDomain::WorldScaled,
                     Vec2(140.0f, 140.0f), ColorPremulF{0.8f, 0.2f, 0.2f, 1.0f},
                     render::BlendMode2D::PremultipliedAlpha))
                     .IsOk());

    // Valid baseline mount with 1 required slot + 1 optional missing slot.
    SlotBindingDesc validSlots[2] = {
        MakeBaseSlot("portrait", worldA, 1u, SlotSourceKind::ColorPatchMatrix, SlotRenderMode::Direct,
                     SlotOwnership::Borrow, PresentationClockDomain::WorldScaled, Vec2(140.0f, 140.0f),
                     SlotFitMode::Contain, SlotInputMode::Box, true, true),
        MakeBaseSlot("optional_sparks", worldA, 999u, SlotSourceKind::Effect, SlotRenderMode::Direct,
                     SlotOwnership::Own, PresentationClockDomain::UIUnscaled, Vec2(140.0f, 140.0f),
                     SlotFitMode::Contain, SlotInputMode::None, false, false),
    };
    Result<DocumentTableIdentity> mountRes =
        bridge.MountDocumentBindingTable(worldA, 1u, 1u, 1u, 1u, Span<const SlotBindingDesc>(validSlots, 2u));
    CHECK(kUnit, mountRes.IsOk());
    const DocumentTableIdentity liveId = mountRes.Value();
    CHECK(kUnit, bridge.IsSlotSourceAvailable(liveId, 0u));
    CHECK(kUnit, !bridge.IsSlotSourceAvailable(liveId, 1u));
    CHECK(kUnit, bridge.GetSlotOptionalUnavailableReason(liveId, 1u) == ErrorCode::NotFound);

    // Case-sensitive unique view-key lookup.
    CHECK(kUnit, bridge.LookupSlotIndexByKey(liveId, StringView("portrait")).IsOk());
    CHECK(kUnit, bridge.LookupSlotIndexByKey(liveId, StringView("Portrait")).IsErr());

    // Fault 1: Duplicate view-key -> MUST reject atomically & keep existing live document active!
    SlotBindingDesc dupSlots[2] = {validSlots[0], validSlots[0]};
    Result<DocumentTableIdentity> dupRes =
        bridge.MountDocumentBindingTable(worldA, 1u, 1u, 1u, 2u, Span<const SlotBindingDesc>(dupSlots, 2u));
    CHECK(kUnit, dupRes.IsErr() && dupRes.Code() == ErrorCode::DuplicateKey);
    CHECK(kUnit, bridge.IsDocumentMounted(liveId));

    // Fault 2: pointer-events mismatch (input-mode=box with pointer-events:none) -> rejected!
    SlotBindingDesc peMismatch = validSlots[0];
    peMismatch.elementPointerEventsAuto = false;
    Result<DocumentTableIdentity> peRes =
        bridge.MountDocumentBindingTable(worldA, 1u, 1u, 1u, 3u, Span<const SlotBindingDesc>(&peMismatch, 1u));
    CHECK(kUnit, peRes.IsErr() && peRes.Code() == ErrorCode::IncompatibleContent);
    CHECK(kUnit, bridge.IsDocumentMounted(liveId));

    // Fault 3: Cross-world source -> rejected with CrossContext!
    SlotBindingDesc crossWorld = validSlots[0];
    crossWorld.sourceWorldKey = worldB;
    Result<DocumentTableIdentity> cwRes =
        bridge.MountDocumentBindingTable(worldA, 1u, 1u, 1u, 4u, Span<const SlotBindingDesc>(&crossWorld, 1u));
    CHECK(kUnit, cwRes.IsErr() && cwRes.Code() == ErrorCode::CrossContext);

    // Fault 4: Missing required source -> rejected with MissingDependency!
    SlotBindingDesc missingReq = validSlots[1];
    missingReq.required = true;
    Result<DocumentTableIdentity> reqRes =
        bridge.MountDocumentBindingTable(worldA, 1u, 1u, 1u, 5u, Span<const SlotBindingDesc>(&missingReq, 1u));
    CHECK(kUnit, reqRes.IsErr() && reqRes.Code() == ErrorCode::MissingDependency);
    CHECK(kUnit, bridge.IsDocumentMounted(liveId));

    // Fault 5: Invalid extent -> rejected!
    SlotBindingDesc badExtent = validSlots[0];
    badExtent.sourceExtent = Vec2(0.0f, 140.0f);
    Result<DocumentTableIdentity> extRes =
        bridge.MountDocumentBindingTable(worldA, 1u, 1u, 1u, 6u, Span<const SlotBindingDesc>(&badExtent, 1u));
    CHECK(kUnit, extRes.IsErr() && extRes.Code() == ErrorCode::InvalidArgument);
    CHECK(kUnit, bridge.IsDocumentMounted(liveId));

    CHECK(kUnit, bridge.CloseDocument(liveId).IsOk());
    CHECK(kUnit, bridge.Leases().TotalAll() == 0u);
    UnregisterNovaViewRmlUiElementScope();
    ui.Shutdown();

    if (g_failures == failBefore) {
        ++g_passedUnits;
        printf("PASS %s mount/validation/optional/cjk_regression=ok\n", kUnit);
    }
}

// ---- P20-02: Real RmlUi nested scrollboxes + CJK title paint order + source advance deduplication ----
void TestP20_02_NestedScrollboxInPlaceAndDeduplication() noexcept {
    const int failBefore = g_failures;
    const char* kUnit = "P20-02";

    TestRhiFixture fx;
    CHECK(kUnit, fx.Init());

    UiSystem ui;
    UiSystemConfig cfg{};
    cfg.allocator = fx.allocator;
    cfg.device = fx.device.Get();
    cfg.graphics2D = &fx.g2d;
    CHECK(kUnit, ui.Initialize(cfg).IsOk());
    CHECK(kUnit, RegisterNovaViewRmlUiElement().IsOk());

    CHECK(kUnit, ui.SetMemoryFile(StringView("preview.rcss"), StringView(kPreviewRcss)).IsOk());
    CHECK(kUnit, ui.SetMemoryFile(StringView("preview.rml"), StringView(kPreviewRml)).IsOk());

    Result<UiContextHandle> ctxRes = ui.CreateContext(StringView("preview_ctx"), 320, 240, 1.0f);
    CHECK(kUnit, ctxRes.IsOk());
    const UiContextHandle ctx = ctxRes.Value();

    // Register DataModel "preview" with CJK caption and dismiss action (rmlui.md §2).
    CHECK(kUnit, ui.CreateDataModel(ctx, StringView("preview")).IsOk());
    CHECK(kUnit, ui.RegisterFieldText(ctx, StringView("preview"), StringView("caption"),
                                      StringView("\xE9\xA2\x84\xE8\xA7\x88"))
                     .IsOk());
    CHECK(kUnit, ui.BindActionCallback(ctx, StringView("preview"), StringView("dismiss"), 41u).IsOk());

    Result<UiDocumentHandle> docRes = ui.LoadDocumentFromFile(ctx, StringView("preview.rml"));
    CHECK(kUnit, docRes.IsOk());
    CHECK(kUnit, ui.UpdateContext(ctx).IsOk());

    // Mount P20 bridge binding table matching RML view-keys: portrait, sparks, actor.
    static UiPresentationBridge bridge;
    bridge.Initialize(202u, 1u);
    const uint64_t worldKey = 5001u;
    const uint64_t worldActorId = 10u;
    const uint64_t sparksId = 20u;
    const uint64_t uiActorId = 30u;

    CHECK(kUnit, bridge.RegisterSource(MakeColorPatchSource(
                     worldKey, worldActorId, SlotSourceKind::ColorPatchMatrix, PresentationClockDomain::WorldScaled,
                     Vec2(140.0f, 140.0f), ColorPremulF{0.2f, 0.6f, 0.9f, 1.0f},
                     render::BlendMode2D::PremultipliedAlpha))
                     .IsOk());
    CHECK(kUnit, bridge.RegisterSource(MakeColorPatchSource(
                     worldKey, sparksId, SlotSourceKind::Effect, PresentationClockDomain::UIUnscaled,
                     Vec2(140.0f, 140.0f), ColorPremulF{1.0f, 0.7f, 0.1f, 0.0f}, render::BlendMode2D::Additive))
                     .IsOk());
    CHECK(kUnit, bridge.RegisterSource(MakeColorPatchSource(
                     worldKey, uiActorId, SlotSourceKind::ColorPatchMatrix, PresentationClockDomain::UIUnscaled,
                     Vec2(200.0f, 120.0f), ColorPremulF{0.5f, 0.0f, 0.0f, 0.5f},
                     render::BlendMode2D::PremultipliedAlpha, true, ColorPremulF{0.0f, 0.0f, 0.5f, 0.5f},
                     render::BlendMode2D::PremultipliedAlpha))
                     .IsOk());

    SlotBindingDesc slots[3] = {
        MakeBaseSlot("portrait", worldKey, worldActorId, SlotSourceKind::ColorPatchMatrix, SlotRenderMode::Direct,
                     SlotOwnership::Borrow, PresentationClockDomain::WorldScaled, Vec2(140.0f, 140.0f),
                     SlotFitMode::Contain, SlotInputMode::Box, true, true),
        MakeBaseSlot("sparks", worldKey, sparksId, SlotSourceKind::Effect, SlotRenderMode::Direct, SlotOwnership::Own,
                     PresentationClockDomain::UIUnscaled, Vec2(140.0f, 140.0f), SlotFitMode::Contain,
                     SlotInputMode::None, false, false),
        MakeBaseSlot("actor", worldKey, uiActorId, SlotSourceKind::ColorPatchMatrix, SlotRenderMode::Isolate,
                     SlotOwnership::Own, PresentationClockDomain::UIUnscaled, Vec2(200.0f, 120.0f), SlotFitMode::Cover,
                     SlotInputMode::None, false, true),
    };
    const uint64_t layoutRev = ui.GetContextStats(ctx).layoutVersion;
    Result<DocumentTableIdentity> mountRes = bridge.MountDocumentBindingTable(
        worldKey, ctx.slot, ctx.generation, 1u, layoutRev, Span<const SlotBindingDesc>(slots, 3u));
    CHECK(kUnit, mountRes.IsOk());
    const DocumentTableIdentity docId = mountRes.Value();

    // Advance clock once, notify main viewport + preview camera + UI mirror -> worldActor MUST advance ONCE!
    bridge.AdvanceClocks(1.0 / 60.0, false);
    bridge.AdvanceWorldSourceForViewport(worldKey, worldActorId); // Main viewport
    bridge.AdvanceWorldSourceForViewport(worldKey, worldActorId); // Preview camera
    CHECK(kUnit, bridge.PrepareFrame(1u).IsOk());                 // UI mirror slot

    CHECK(kUnit, bridge.GetSourceAdvanceCount(worldKey, worldActorId) == 1u);
    CHECK(kUnit, bridge.GetSourceAdvanceCount(worldKey, sparksId) == 1u);
    CHECK(kUnit, bridge.GetSourceAdvanceCount(worldKey, uiActorId) == 1u);

    // Render REAL RmlUi context inside ScopedRmlUiPresentationRenderFrame!
    ResetNovaViewRenderTrace();
    fx.g2d.BeginFrame();
    {
        ScopedRmlUiPresentationRenderFrame scope(&bridge, docId, &fx.g2d, 1.0f);
        CHECK(kUnit, ui.RenderContext(ctx, &fx.g2d).IsOk());
    }
    const RmlUiNovaViewRenderTrace trace = GetLastNovaViewRenderTrace();
    CHECK(kUnit, trace.onRenderCallbacks == 3u);
    CHECK(kUnit, trace.resolvedSlotLookups == 3u);
    CHECK(kUnit, trace.pointerEventsMismatchCount == 0u);
    CHECK(kUnit, trace.renderedKeyCount == 3u);
    CHECK(kUnit, trace.renderedViewKeys[0].Equals(StringView("portrait")));
    CHECK(kUnit, trace.renderedViewKeys[1].Equals(StringView("sparks")));
    CHECK(kUnit, trace.renderedViewKeys[2].Equals(StringView("actor")));

    // Verify in-place DOM paint order in Graphics2D:
    // #card background rendered BEFORE portrait, sparks rendered AFTER portrait,
    // and CJK #title + #close rendered AFTER sparks (items after sparks < total items in Graphics2D)!
    CHECK(kUnit, trace.renderedGraphics2DItemCountBefore[0] > 0u); // Card background precedes portrait
    CHECK(kUnit, trace.renderedGraphics2DItemCountAfter[0] > trace.renderedGraphics2DItemCountBefore[0]);
    CHECK(kUnit, trace.renderedGraphics2DItemCountBefore[1] >= trace.renderedGraphics2DItemCountAfter[0]);
    CHECK(kUnit, trace.renderedGraphics2DItemCountAfter[1] > trace.renderedGraphics2DItemCountBefore[1]);
    CHECK(kUnit, static_cast<uint64_t>(fx.g2d.Items().Size()) > trace.renderedGraphics2DItemCountAfter[1]);

    Result<uint64_t> pubRes = bridge.FinalizeAndPublishFrame(10u);
    CHECK(kUnit, pubRes.IsOk() && pubRes.Value() == 1u);

    // Repaint with dt=0 -> ZERO extra advances, and <nova-view> hits cached slot index (ZERO string lookups)!
    bridge.AdvanceClocks(0.0, false);
    CHECK(kUnit, bridge.PrepareFrame(1u).IsOk());
    CHECK(kUnit, bridge.GetSourceAdvanceCount(worldKey, worldActorId) == 1u);
    CHECK(kUnit, bridge.GetSourceAdvanceCount(worldKey, uiActorId) == 1u);
    ResetNovaViewRenderTrace();
    fx.g2d.BeginFrame();
    {
        ScopedRmlUiPresentationRenderFrame scope(&bridge, docId, &fx.g2d, 1.0f);
        CHECK(kUnit, ui.RenderContext(ctx, &fx.g2d).IsOk());
    }
    const RmlUiNovaViewRenderTrace trace2 = GetLastNovaViewRenderTrace();
    CHECK(kUnit, trace2.resolvedSlotLookups == 0u);
    CHECK(kUnit, trace2.cachedSlotHits == 3u);
    CHECK(kUnit, bridge.FinalizeAndPublishFrame(11u).IsOk());

    CHECK(kUnit, bridge.CloseDocument(docId, 11u).IsOk());
    bridge.CollectCompletedGpuFences(11u);
    CHECK(kUnit, bridge.Leases().TotalAll() == 0u);

    UnregisterNovaViewRmlUiElementScope();
    ui.Shutdown();

    if (g_failures == failBefore) {
        ++g_passedUnits;
        printf("PASS %s nested_scroll_rmlui_inplace_order_and_dedup=ok callbacks=%u cached=%u\n", kUnit,
               trace.onRenderCallbacks, trace2.cachedSlotHits);
    }
}

// ---- P20-03: World paused while UI unscaled time continues (V16) ----
void TestP20_03_WorldPausedUiUnscaledTime() noexcept {
    const int failBefore = g_failures;
    const char* kUnit = "P20-03";

    static UiPresentationBridge bridge;
    bridge.Initialize(303u, 1u);

    const uint64_t worldKey = 100u;
    CHECK(kUnit, bridge.RegisterSource(MakeColorPatchSource(
                     worldKey, 1u, SlotSourceKind::ColorPatchMatrix, PresentationClockDomain::WorldScaled,
                     Vec2(140.0f, 140.0f), ColorPremulF{1.0f, 0.0f, 0.0f, 1.0f},
                     render::BlendMode2D::PremultipliedAlpha))
                     .IsOk());
    CHECK(kUnit, bridge.RegisterSource(MakeColorPatchSource(
                     worldKey, 2u, SlotSourceKind::ColorPatchMatrix, PresentationClockDomain::UIUnscaled,
                     Vec2(200.0f, 120.0f), ColorPremulF{0.0f, 1.0f, 0.0f, 1.0f},
                     render::BlendMode2D::PremultipliedAlpha))
                     .IsOk());

    SlotBindingDesc slots[2] = {
        MakeBaseSlot("portrait", worldKey, 1u, SlotSourceKind::ColorPatchMatrix, SlotRenderMode::Direct,
                     SlotOwnership::Borrow, PresentationClockDomain::WorldScaled, Vec2(140.0f, 140.0f),
                     SlotFitMode::Contain, SlotInputMode::Box, true, true),
        MakeBaseSlot("actor", worldKey, 2u, SlotSourceKind::ColorPatchMatrix, SlotRenderMode::Isolate,
                     SlotOwnership::Own, PresentationClockDomain::UIUnscaled, Vec2(200.0f, 120.0f), SlotFitMode::Cover,
                     SlotInputMode::None, false, true),
    };
    Result<DocumentTableIdentity> mountRes =
        bridge.MountDocumentBindingTable(worldKey, 1u, 1u, 1u, 1u, Span<const SlotBindingDesc>(slots, 2u));
    CHECK(kUnit, mountRes.IsOk());

    // Step 1: 40 ms unpaused -> both advance to 0.04s.
    bridge.AdvanceClocks(0.04, false);
    CHECK(kUnit, bridge.PrepareFrame(1u).IsOk());
    CHECK(kUnit, bridge.FinalizeAndPublishFrame().IsOk());
    CHECK(kUnit, bridge.GetSourceAdvanceCount(worldKey, 1u) == 1u);
    CHECK(kUnit, bridge.GetSourceAdvanceCount(worldKey, 2u) == 1u);
    CHECK(kUnit, ApproxEq(static_cast<float>(bridge.GetSourceElapsedTime(worldKey, 1u)), 0.04f));
    CHECK(kUnit, ApproxEq(static_cast<float>(bridge.GetSourceElapsedTime(worldKey, 2u)), 0.04f));

    // Step 2: 60 ms WORLD PAUSED -> world portrait stays frozen at 0.04s (count=1), UI actor advances to 0.10s (count=2)!
    bridge.AdvanceClocks(0.06, true);
    CHECK(kUnit, bridge.PrepareFrame(1u).IsOk());
    CHECK(kUnit, bridge.FinalizeAndPublishFrame().IsOk());
    CHECK(kUnit, bridge.GetSourceAdvanceCount(worldKey, 1u) == 1u);
    CHECK(kUnit, bridge.GetSourceAdvanceCount(worldKey, 2u) == 2u);
    CHECK(kUnit, ApproxEq(static_cast<float>(bridge.GetSourceElapsedTime(worldKey, 1u)), 0.04f));
    CHECK(kUnit, ApproxEq(static_cast<float>(bridge.GetSourceElapsedTime(worldKey, 2u)), 0.10f));

    // Step 3: 60 ms resumed -> world advances to 0.10s (count=2), UI actor advances to 0.16s (count=3).
    bridge.AdvanceClocks(0.06, false);
    CHECK(kUnit, bridge.PrepareFrame(1u).IsOk());
    CHECK(kUnit, bridge.FinalizeAndPublishFrame().IsOk());
    CHECK(kUnit, bridge.GetSourceAdvanceCount(worldKey, 1u) == 2u);
    CHECK(kUnit, bridge.GetSourceAdvanceCount(worldKey, 2u) == 3u);
    CHECK(kUnit, ApproxEq(static_cast<float>(bridge.GetSourceElapsedTime(worldKey, 1u)), 0.10f));
    CHECK(kUnit, ApproxEq(static_cast<float>(bridge.GetSourceElapsedTime(worldKey, 2u)), 0.16f));

    CHECK(kUnit, bridge.CloseDocument(mountRes.Value()).IsOk());
    CHECK(kUnit, bridge.Leases().TotalAll() == 0u);

    if (g_failures == failBefore) {
        ++g_passedUnits;
        printf("PASS %s world_paused_ui_unscaled_time=ok\n", kUnit);
    }
}

// ---- P20-04: Group Premultiplied Alpha Compositing (0.375 vs 0.4375) & V08 Soft-Edge Mask ----
void TestP20_04_GroupPremulAlphaAndSoftEdge() noexcept {
    const int failBefore = g_failures;
    const char* kUnit = "P20-04";

    static UiPresentationBridge bridge;
    bridge.Initialize(404u, 1u);

    const uint64_t worldKey = 100u;
    // Two overlapping alpha=0.5 primitives: semi-transparent red (0.5, 0, 0, 0.5) under blue (0, 0, 0.5, 0.5).
    CHECK(kUnit, bridge.RegisterSource(MakeColorPatchSource(
                     worldKey, 10u, SlotSourceKind::Composite, PresentationClockDomain::UIUnscaled,
                     Vec2(64.0f, 64.0f), ColorPremulF{0.5f, 0.0f, 0.0f, 0.5f},
                     render::BlendMode2D::PremultipliedAlpha, true, ColorPremulF{0.0f, 0.0f, 0.5f, 0.5f},
                     render::BlendMode2D::PremultipliedAlpha))
                     .IsOk());

    // Mount as Isolate with group opacity = 0.5 -> MUST produce (0.125, 0, 0.25, 0.375), NOT 0.4375!
    SlotBindingDesc isoSlot =
        MakeBaseSlot("group_iso", worldKey, 10u, SlotSourceKind::Composite, SlotRenderMode::Isolate,
                     SlotOwnership::Borrow, PresentationClockDomain::UIUnscaled, Vec2(64.0f, 64.0f),
                     SlotFitMode::Contain, SlotInputMode::None, false, true);
    isoSlot.tweenOpacity = 0.5f;

    Result<DocumentTableIdentity> isoDoc =
        bridge.MountDocumentBindingTable(worldKey, 1u, 1u, 1u, 1u, Span<const SlotBindingDesc>(&isoSlot, 1u));
    CHECK(kUnit, isoDoc.IsOk());

    CHECK(kUnit, bridge.PrepareFrame(1u).IsOk());
    SlotRenderGeometryInput geom{};
    geom.slotIndex = 0u;
    geom.contentOriginPhysical = Vec2(0.0f, 0.0f);
    geom.contentSizePhysical = Vec2(64.0f, 64.0f);
    geom.dpr = 1.0f;
    geom.rmlEffectiveOpacity = 1.0f;
    geom.visible = true;
    CHECK(kUnit, bridge.RenderSlotInPlace(isoDoc.Value(), geom).IsOk());
    CHECK(kUnit, bridge.FinalizeAndPublishFrame().IsOk());

    const ColorPremulF innerPx = bridge.LastIsolateSurface().SamplePixel(8u, 8u);
    const ColorPremulF finalPx = bridge.LastCompositedSurface().SamplePixel(8u, 8u);
    // Inner isolated group before parent fade: (0.25, 0, 0.5, 0.75)
    CHECK(kUnit, ApproxEq(innerPx.r, 0.25f) && ApproxEq(innerPx.g, 0.0f) && ApproxEq(innerPx.b, 0.5f) &&
                     ApproxEq(innerPx.a, 0.75f));
    // After group opacity 0.5: (0.125, 0, 0.25, 0.375) -- strictly NOT 0.4375!
    CHECK(kUnit, ApproxEq(finalPx.r, 0.125f) && ApproxEq(finalPx.g, 0.0f) && ApproxEq(finalPx.b, 0.25f) &&
                     ApproxEq(finalPx.a, 0.375f));
    CHECK(kUnit, fabsf(finalPx.a - 0.4375f) > 0.06f);

    // Contrast: Direct mode (per-primitive fade) yields 0.4375 alpha (proving Isolate is genuinely distinct!).
    SlotBindingDesc dirSlot = isoSlot;
    dirSlot.renderMode = SlotRenderMode::Direct;
    Result<DocumentTableIdentity> dirDoc =
        bridge.MountDocumentBindingTable(worldKey, 1u, 1u, 2u, 1u, Span<const SlotBindingDesc>(&dirSlot, 1u));
    CHECK(kUnit, dirDoc.IsOk());
    CHECK(kUnit, bridge.PrepareFrame(1u).IsOk());
    CHECK(kUnit, bridge.RenderSlotInPlace(dirDoc.Value(), geom).IsOk());
    CHECK(kUnit, bridge.FinalizeAndPublishFrame().IsOk());
    const ColorPremulF naiveDirectPx = bridge.LastCompositedSurface().SamplePixel(8u, 8u);
    CHECK(kUnit, ApproxEq(naiveDirectPx.a, 0.4375f));

    // rmlui.md §5 second case: two opaque (alpha=1.0) attachments faded to 0.5 in Isolate -> 0.5 (not 0.75),
    // and with outer mask coverage 0.4 -> 0.2!
    CHECK(kUnit, bridge.RegisterSource(MakeColorPatchSource(
                     worldKey, 11u, SlotSourceKind::Composite, PresentationClockDomain::UIUnscaled,
                     Vec2(64.0f, 64.0f), ColorPremulF{1.0f, 0.0f, 0.0f, 1.0f},
                     render::BlendMode2D::PremultipliedAlpha, true, ColorPremulF{0.0f, 1.0f, 0.0f, 1.0f},
                     render::BlendMode2D::PremultipliedAlpha))
                     .IsOk());
    SlotBindingDesc opaqueIso = isoSlot;
    opaqueIso.sourceInstanceId = 11u;
    opaqueIso.tweenOpacity = 0.5f;
    opaqueIso.outerMaskCoverage = 0.4f;
    Result<DocumentTableIdentity> opqDoc =
        bridge.MountDocumentBindingTable(worldKey, 1u, 1u, 3u, 1u, Span<const SlotBindingDesc>(&opaqueIso, 1u));
    CHECK(kUnit, opqDoc.IsOk());
    CHECK(kUnit, bridge.PrepareFrame(1u).IsOk());
    CHECK(kUnit, bridge.RenderSlotInPlace(opqDoc.Value(), geom).IsOk());
    CHECK(kUnit, bridge.FinalizeAndPublishFrame().IsOk());
    const ColorPremulF maskedPx = bridge.LastCompositedSurface().SamplePixel(8u, 8u);
    CHECK(kUnit, ApproxEq(maskedPx.a, 0.2f));

    // order-mask.md §6 soft-edge example: 2px inside 4px left soft edge, rest hard (0), parent=0.5, opacity=0.8 -> k=0.2,
    // premul (0.4, 0.2, 0.1, 0.5) -> (0.08, 0.04, 0.02, 0.1).
    const RectF softRect{10.0f, 10.0f, 110.0f, 110.0f};
    const SoftEdgeWidths sw{4.0f, 0.0f, 0.0f, 0.0f};
    const float edgeCov = ComputeSoftEdgeCoverage(softRect, sw, Vec2(12.0f, 50.0f)); // d=2, w=4 => t=0.5 => f=0.5
    CHECK(kUnit, ApproxEq(edgeCov, 0.5f));
    const float k = ComputeEffectiveOpacity(0.8f, 1.0f, edgeCov * 0.5f); // 0.8 * 0.25 = 0.2
    CHECK(kUnit, ApproxEq(k, 0.2f));
    const ColorPremulF softOut = ScalePremulByOpacity(ColorPremulF{0.4f, 0.2f, 0.1f, 0.5f}, k);
    CHECK(kUnit, ApproxEq(softOut.r, 0.08f) && ApproxEq(softOut.g, 0.04f) && ApproxEq(softOut.b, 0.02f) &&
                     ApproxEq(softOut.a, 0.1f));

    CHECK(kUnit, bridge.CloseDocument(isoDoc.Value()).IsOk());
    CHECK(kUnit, bridge.CloseDocument(dirDoc.Value()).IsOk());
    CHECK(kUnit, bridge.CloseDocument(opqDoc.Value()).IsOk());
    CHECK(kUnit, bridge.Leases().TotalAll() == 0u);

    if (g_failures == failBefore) {
        ++g_passedUnits;
        printf("PASS %s isolate_alpha=%.4f direct_alpha=%.4f masked_alpha=%.4f\n", kUnit, finalPx.a, naiveDirectPx.a,
               maskedPx.a);
    }
}

// ---- P20-05: Zero-Alpha Zero-Glow Suppression for Additive Sparks (rmlui.md §5, V16) ----
void TestP20_05_ZeroAlphaZeroGlowSuppression() noexcept {
    const int failBefore = g_failures;
    const char* kUnit = "P20-05";

    static UiPresentationBridge bridge;
    bridge.Initialize(505u, 1u);

    const uint64_t worldKey = 100u;
    // Bright additive spark with alpha == 0.0f and RGB = (1.0, 0.8, 0.2).
    CHECK(kUnit, bridge.RegisterSource(MakeColorPatchSource(
                     worldKey, 77u, SlotSourceKind::Effect, PresentationClockDomain::UIUnscaled, Vec2(64.0f, 64.0f),
                     ColorPremulF{1.0f, 0.8f, 0.2f, 0.0f}, render::BlendMode2D::Additive))
                     .IsOk());

    SlotBindingDesc sparkSlot =
        MakeBaseSlot("sparks", worldKey, 77u, SlotSourceKind::Effect, SlotRenderMode::Direct, SlotOwnership::Own,
                     PresentationClockDomain::UIUnscaled, Vec2(64.0f, 64.0f), SlotFitMode::Contain,
                     SlotInputMode::None, false, true);
    sparkSlot.tweenOpacity = 0.0f;

    Result<DocumentTableIdentity> docRes =
        bridge.MountDocumentBindingTable(worldKey, 1u, 1u, 1u, 1u, Span<const SlotBindingDesc>(&sparkSlot, 1u));
    CHECK(kUnit, docRes.IsOk());

    CHECK(kUnit, bridge.PrepareFrame(1u).IsOk());
    SlotRenderGeometryInput geom{};
    geom.slotIndex = 0u;
    geom.contentOriginPhysical = Vec2(0.0f, 0.0f);
    geom.contentSizePhysical = Vec2(64.0f, 64.0f);
    geom.dpr = 1.0f;
    geom.rmlEffectiveOpacity = 1.0f;
    geom.visible = true;
    CHECK(kUnit, bridge.RenderSlotInPlace(docRes.Value(), geom).IsOk());
    CHECK(kUnit, bridge.FinalizeAndPublishFrame().IsOk());

    // Zero draws emitted, suppressed counter incremented, and composited pixel RGB is strictly (0,0,0,0)!
    CHECK(kUnit, bridge.LastFrameDraws().Size() == 0u);
    CHECK(kUnit, bridge.Diagnostics().suppressedZeroAlphaDraws == 1u);
    const ColorPremulF pxZero = bridge.LastCompositedSurface().SamplePixel(8u, 8u);
    CHECK(kUnit, pxZero.r == 0.0f && pxZero.g == 0.0f && pxZero.b == 0.0f && pxZero.a == 0.0f);

    // Also verify partial opacity 0.25 scales additive RGB even though alpha == 0!
    CHECK(kUnit, bridge.SetSlotTweenOpacity(docRes.Value(), 0u, 0.25f).IsOk());
    CHECK(kUnit, bridge.PrepareFrame(1u).IsOk());
    CHECK(kUnit, bridge.RenderSlotInPlace(docRes.Value(), geom).IsOk());
    CHECK(kUnit, bridge.FinalizeAndPublishFrame().IsOk());
    CHECK(kUnit, bridge.LastFrameDraws().Size() == 1u);
    const ColorPremulF pxPartial = bridge.LastCompositedSurface().SamplePixel(8u, 8u);
    CHECK(kUnit, ApproxEq(pxPartial.r, 0.25f) && ApproxEq(pxPartial.g, 0.20f) && ApproxEq(pxPartial.b, 0.05f) &&
                     ApproxEq(pxPartial.a, 0.0f));

    CHECK(kUnit, bridge.CloseDocument(docRes.Value()).IsOk());
    CHECK(kUnit, bridge.Leases().TotalAll() == 0u);

    if (g_failures == failBefore) {
        ++g_passedUnits;
        printf("PASS %s zero_alpha_zero_glow_suppression=ok\n", kUnit);
    }
}

// ---- P20-06: Exact Coordinate/Clip/Hit-Testing Worked Examples & Pointer Capture (rmlui.md §6, frame-walkthrough.md §4) ----
void TestP20_06_HitTestingCoordinatesAndCapture() noexcept {
    const int failBefore = g_failures;
    const char* kUnit = "P20-06";

    TestRhiFixture fx;
    CHECK(kUnit, fx.Init());
    const rhi::TextureHandle rtTex = fx.CreateDummyTexture(512u, 512u);
    CHECK(kUnit, rtTex.IsValid());

    static UiPresentationBridge bridge;
    bridge.Initialize(606u, 1u);
    const uint64_t worldKey = 100u;

    // Example 1 from rmlui.md §6:
    // DPR=2, content box physical (40,20) 280x160, source 140x140, Contain => scale=8/7, image [100,260)x[20,180).
    // Parent clip [80,240)x[30,170), grandparent [60,300)x[40,160) => visible [100,240)x[40,160).
    // Logical (90,50) -> physical (180,100) -> source (70,70) HIT!
    // Logical (45,50) -> physical (90,100) in letterbox -> REJECT!
    // Logical (120,50) -> physical (240,100) right open edge -> REJECT!
    CHECK(kUnit, bridge.RegisterSource(MakeColorPatchSource(
                     worldKey, 1u, SlotSourceKind::ColorPatchMatrix, PresentationClockDomain::WorldScaled,
                     Vec2(140.0f, 140.0f), ColorPremulF{1.0f, 1.0f, 1.0f, 1.0f},
                     render::BlendMode2D::PremultipliedAlpha))
                     .IsOk());
    SlotBindingDesc ex1Slot =
        MakeBaseSlot("portrait", worldKey, 1u, SlotSourceKind::ColorPatchMatrix, SlotRenderMode::Direct,
                     SlotOwnership::Borrow, PresentationClockDomain::WorldScaled, Vec2(140.0f, 140.0f),
                     SlotFitMode::Contain, SlotInputMode::Box, true, true);
    Result<DocumentTableIdentity> doc1 =
        bridge.MountDocumentBindingTable(worldKey, 1u, 1u, 1u, 1u, Span<const SlotBindingDesc>(&ex1Slot, 1u));
    CHECK(kUnit, doc1.IsOk());

    CHECK(kUnit, bridge.PrepareFrame(10u).IsOk());
    SlotRenderGeometryInput g1{};
    g1.slotIndex = 0u;
    g1.contentOriginPhysical = Vec2(40.0f, 20.0f);
    g1.contentSizePhysical = Vec2(280.0f, 160.0f);
    g1.dpr = 2.0f;
    g1.rmlEffectiveOpacity = 1.0f;
    g1.ancestorClipCount = 2u;
    g1.ancestorClips[0] = PixelRectI{80, 30, 240, 170};
    g1.ancestorClips[1] = PixelRectI{60, 40, 300, 160};
    g1.visible = true;
    CHECK(kUnit, bridge.RenderSlotInPlace(doc1.Value(), g1).IsOk());
    CHECK(kUnit, bridge.FinalizeAndPublishFrame().IsOk());

    const SlotHitResult h1 = bridge.HitTestLogical(Vec2(90.0f, 50.0f), 2.0f, 10u);
    CHECK(kUnit, h1.hit && ApproxEq(h1.sourcePoint.x, 70.0f) && ApproxEq(h1.sourcePoint.y, 70.0f));
    const SlotHitResult h1Letterbox = bridge.HitTestLogical(Vec2(45.0f, 50.0f), 2.0f, 10u);
    CHECK(kUnit, !h1Letterbox.hit);
    const SlotHitResult h1OpenRight = bridge.HitTestLogical(Vec2(120.0f, 50.0f), 2.0f, 10u);
    CHECK(kUnit, !h1OpenRight.hit);
    // Stale surface revision must reject!
    CHECK(kUnit, !bridge.HitTestLogical(Vec2(90.0f, 50.0f), 2.0f, 9u).hit);

    // Example 2 from frame-walkthrough.md §4:
    // Logical box (40,60) 128x128 -> at DPR=2 physical (80,120) 256x256, showing full 512x512 RenderTexture.
    // Host physical pointer (144,312) -> logical (72,156) -> UV (0.25, 0.75) -> RT pixel (128, 384).
    // Right edge x=168 (logical) -> open boundary -> REJECT!
    RegisteredTargetDesc rtDesc{};
    rtDesc.ref.worldKey = worldKey;
    rtDesc.ref.slot = 1u;
    rtDesc.ref.generation = 1u;
    rtDesc.ref.descRevision = 1u;
    rtDesc.ref.contentVersion = 1u;
    rtDesc.ref.deviceEpoch = 1u;
    rtDesc.width = 512u;
    rtDesc.height = 512u;
    rtDesc.texture = rtTex;
    rtDesc.writtenThisFrameOrValidHistory = true;
    rtDesc.hasCameraInverse = true;
    rtDesc.cameraToken.viewportId = 2u;
    rtDesc.cameraToken.metricsRevision = 1u;
    rtDesc.cameraToken.cameraGeneration = 7u;
    rtDesc.cameraToken.presentationToken = 0u; // Matches published presentation token
    rtDesc.cameraToken.targetPixelToWorld = Transform2D::Translation(Vec2(10.0f, 20.0f));
    rtDesc.cameraToken.valid = true;
    CHECK(kUnit, bridge.RegisterTarget(rtDesc).IsOk());

    SlotBindingDesc ex2Slot =
        MakeBaseSlot("rt_preview", worldKey, 0u, SlotSourceKind::RenderTexture, SlotRenderMode::Sample,
                     SlotOwnership::Borrow, PresentationClockDomain::WorldScaled, Vec2(512.0f, 512.0f),
                     SlotFitMode::Contain, SlotInputMode::Box, true, true);
    ex2Slot.sampleTargetSlot = 1u;
    Result<DocumentTableIdentity> doc2 =
        bridge.MountDocumentBindingTable(worldKey, 1u, 1u, 2u, 1u, Span<const SlotBindingDesc>(&ex2Slot, 1u));
    CHECK(kUnit, doc2.IsOk());

    CHECK(kUnit, bridge.PrepareFrame(11u).IsOk());
    SlotRenderGeometryInput g2{};
    g2.slotIndex = 0u;
    g2.contentOriginPhysical = Vec2(80.0f, 120.0f); // logical (40,60) * DPR 2
    g2.contentSizePhysical = Vec2(256.0f, 256.0f);   // logical 128x128 * DPR 2
    g2.dpr = 2.0f;
    g2.rmlEffectiveOpacity = 1.0f;
    g2.visible = true;
    CHECK(kUnit, bridge.RenderSlotInPlace(doc2.Value(), g2).IsOk());
    CHECK(kUnit, bridge.FinalizeAndPublishFrame().IsOk());

    const SlotHitResult h2 = bridge.HitTestHostPhysical(Vec2(144.0f, 312.0f), 2.0f, 11u);
    CHECK(kUnit, h2.hit && ApproxEq(h2.uvPoint.x, 0.25f) && ApproxEq(h2.uvPoint.y, 0.75f));
    CHECK(kUnit, ApproxEq(h2.targetPixelPoint.x, 128.0f) && ApproxEq(h2.targetPixelPoint.y, 384.0f));
    CHECK(kUnit, h2.hasWorldPoint && ApproxEq(h2.worldPoint.x, 138.0f) && ApproxEq(h2.worldPoint.y, 404.0f));
    // Open right boundary x=168 (logical) => REJECT!
    CHECK(kUnit, !bridge.HitTestLogical(Vec2(168.0f, 156.0f), 2.0f, 11u).hit);

    // Another viewport may publish the same generation and metrics.
    CameraInverseToken otherViewport = rtDesc.cameraToken;
    otherViewport.viewportId = 3u;
    CHECK(kUnit, bridge.UpdateTargetContent(1u, 1u, 1u, rtTex, true, otherViewport).IsOk());
    const SlotHitResult staleViewport = bridge.HitTestHostPhysical(Vec2(144.0f, 312.0f), 2.0f, 11u);
    CHECK(kUnit, !staleViewport.hit && !staleViewport.hasWorldPoint &&
                     staleViewport.rejectReason == ErrorCode::StaleLease);
    CHECK(kUnit, bridge.UpdateTargetContent(1u, 1u, 1u, rtTex, true, rtDesc.cameraToken).IsOk());
    const SlotHitResult sameViewport = bridge.HitTestHostPhysical(Vec2(144.0f, 312.0f), 2.0f, 11u);
    CHECK(kUnit, sameViewport.hit && sameViewport.hasWorldPoint);

    // Expire camera token generation -> MUST reject with StaleLease!
    CameraInverseToken newCam = rtDesc.cameraToken;
    newCam.cameraGeneration = 8u;
    CHECK(kUnit, bridge.UpdateTargetContent(1u, 2u, 1u, rtTex, true, newCam).IsOk());
    const SlotHitResult h2Expired = bridge.HitTestHostPhysical(Vec2(144.0f, 312.0f), 2.0f, 11u);
    CHECK(kUnit, !h2Expired.hit && h2Expired.rejectReason == ErrorCode::StaleLease);

    // C11: flip local Y and rotate a quarter turn. Target (128,384) now lies
    // at host physical (312,144). The UI box remains interactive outside the camera.
    newCam.hasPixelViewport = true;
    newCam.pixelViewport = RectF{128.0f, 384.0f, 256.0f, 448.0f};
    newCam.targetPixelToWorld = Transform2D(0, -1, 400, 1, 0, -100);
    CHECK(kUnit, bridge.UpdateTargetContent(1u, 3u, 1u, rtTex, true, newCam).IsOk());
    g2.ancestorTransform = Transform2D(0, 1, 0, 1, 0, 0);
    CHECK(kUnit, bridge.PrepareFrame(11u).IsOk());
    CHECK(kUnit, bridge.RenderSlotInPlace(doc2.Value(), g2).IsOk());
    CHECK(kUnit, bridge.FinalizeAndPublishFrame().IsOk());
    const auto corner = bridge.HitTestHostPhysical(Vec2(312, 144), 2.0f, 11u);
    CHECK(kUnit, corner.hit && corner.hasWorldPoint && ApproxEq(corner.worldPoint.x, 16.0f) &&
                     ApproxEq(corner.worldPoint.y, 28.0f));
    const auto outsideLeft = bridge.HitTestHostPhysical(Vec2(312, 143), 2.0f, 11u);
    const auto outsideRight = bridge.HitTestHostPhysical(Vec2(312, 208), 2.0f, 11u);
    const auto outsideBottom = bridge.HitTestHostPhysical(Vec2(344, 144), 2.0f, 11u);
    CHECK(kUnit, outsideLeft.hit && !outsideLeft.hasWorldPoint);
    CHECK(kUnit, outsideRight.hit && !outsideRight.hasWorldPoint);
    CHECK(kUnit, outsideBottom.hit && !outsideBottom.hasWorldPoint);
    CHECK(kUnit, !bridge.HitTestHostPhysical(Vec2(312, 144), 2.0f, 10u).hit);

    // InputMode::Shape contour hit test (triangle inside 100x100) + singular matrix skip.
    SlotBindingDesc shapeSlot = ex1Slot;
    shapeSlot.viewKey.Assign(StringView("shape_slot"));
    shapeSlot.sourceExtent = Vec2(100.0f, 100.0f);
    shapeSlot.inputMode = SlotInputMode::Shape;
    shapeSlot.hitContour.vertexCount = 3u;
    shapeSlot.hitContour.vertices[0] = Vec2(50.0f, 10.0f);
    shapeSlot.hitContour.vertices[1] = Vec2(90.0f, 90.0f);
    shapeSlot.hitContour.vertices[2] = Vec2(10.0f, 90.0f);
    Result<DocumentTableIdentity> doc3 =
        bridge.MountDocumentBindingTable(worldKey, 1u, 1u, 3u, 1u, Span<const SlotBindingDesc>(&shapeSlot, 1u));
    CHECK(kUnit, doc3.IsOk());
    CHECK(kUnit, bridge.PrepareFrame(12u).IsOk());
    SlotRenderGeometryInput g3{};
    g3.slotIndex = 0u;
    g3.contentOriginPhysical = Vec2(0.0f, 0.0f);
    g3.contentSizePhysical = Vec2(100.0f, 100.0f);
    g3.dpr = 1.0f;
    g3.visible = true;
    CHECK(kUnit, bridge.RenderSlotInPlace(doc3.Value(), g3).IsOk());
    CHECK(kUnit, bridge.FinalizeAndPublishFrame().IsOk());
    CHECK(kUnit, bridge.HitTestLogical(Vec2(50.0f, 60.0f), 1.0f, 12u).hit);  // Inside triangle
    CHECK(kUnit, !bridge.HitTestLogical(Vec2(12.0f, 15.0f), 1.0f, 12u).hit); // Inside box, outside triangle

    // Pointer capture: down inside, drag outside (still routed!), scroll takeover -> exactly ONE cancel!
    CHECK(kUnit, bridge.ProcessPointerDown(1u, Vec2(50.0f, 60.0f), 1.0f, 12u).Value().hit);
    CHECK(kUnit, bridge.HasActiveCapture());
    CHECK(kUnit, bridge.ProcessPointerMove(1u, Vec2(250.0f, 250.0f), 1.0f, 12u).Value());
    bridge.CancelActiveCapture(CaptureCancelReason::ScrollTakeover);
    CHECK(kUnit, !bridge.HasActiveCapture());
    // Subsequent release does NOT produce click!
    CHECK(kUnit, !bridge.ProcessPointerUp(1u, Vec2(50.0f, 60.0f), 1.0f, 12u).Value());

    FixedArray<SlotPointerEvent, 16> evBuf{};
    Span<const SlotPointerEvent> evs = bridge.DrainPointerEvents(evBuf.AsSpan());
    uint32_t cancelCount = 0u;
    bool sawOobMove = false;
    bool sawClick = false;
    for (size_t i = 0u; i < evs.Size(); ++i) {
        if (evs.Data()[i].kind == PointerEventKind::Cancel) {
            ++cancelCount;
        }
        if (evs.Data()[i].kind == PointerEventKind::Move && evs.Data()[i].outOfBounds) {
            sawOobMove = true;
        }
        if (evs.Data()[i].kind == PointerEventKind::Click) {
            sawClick = true;
        }
    }
    CHECK(kUnit, cancelCount == 1u && sawOobMove && !sawClick);

    CHECK(kUnit, bridge.CloseDocument(doc1.Value()).IsOk());
    CHECK(kUnit, bridge.CloseDocument(doc2.Value()).IsOk());
    CHECK(kUnit, bridge.CloseDocument(doc3.Value()).IsOk());
    CHECK(kUnit, bridge.Leases().TotalAll() == 0u);

    if (g_failures == failBefore) {
        ++g_passedUnits;
        printf("PASS %s hit_testing_rmlui_and_rt_unproject_and_capture=ok\n", kUnit);
    }
}

// ---- P20-07: Capacity Off-By-One, Feedback Cycles (Self & A<->B), and Device Lost/Rebuild Recovery ----
void TestP20_07_PreflightFaultsAndDeviceRecovery() noexcept {
    const int failBefore = g_failures;
    const char* kUnit = "P20-07";

    TestRhiFixture fx;
    CHECK(kUnit, fx.Init());
    const rhi::TextureHandle tex1 = fx.CreateDummyTexture(256u, 256u);
    const rhi::TextureHandle tex2 = fx.CreateDummyTexture(256u, 256u);

    static UiPresentationBridge bridge;
    BridgeLimits limits{};
    limits.maxDrawCommandsPerFrame = 2u; // Tight cap to test off-by-one atomic rollback!
    bridge.Initialize(707u, 1u, limits);

    const uint64_t worldKey = 100u;
    // Register 2-primitive source + 1-primitive source -> total 3 draws > 2 capacity!
    CHECK(kUnit, bridge.RegisterSource(MakeColorPatchSource(
                     worldKey, 1u, SlotSourceKind::ColorPatchMatrix, PresentationClockDomain::UIUnscaled,
                     Vec2(64.0f, 64.0f), ColorPremulF{1, 0, 0, 1}, render::BlendMode2D::PremultipliedAlpha, true,
                     ColorPremulF{0, 1, 0, 1}, render::BlendMode2D::PremultipliedAlpha))
                     .IsOk());
    CHECK(kUnit, bridge.RegisterSource(MakeColorPatchSource(
                     worldKey, 2u, SlotSourceKind::ColorPatchMatrix, PresentationClockDomain::UIUnscaled,
                     Vec2(64.0f, 64.0f), ColorPremulF{0, 0, 1, 1}, render::BlendMode2D::PremultipliedAlpha))
                     .IsOk());

    SlotBindingDesc capSlots[2] = {
        MakeBaseSlot("s0", worldKey, 1u, SlotSourceKind::ColorPatchMatrix, SlotRenderMode::Direct,
                     SlotOwnership::Borrow, PresentationClockDomain::UIUnscaled, Vec2(64.0f, 64.0f),
                     SlotFitMode::Contain, SlotInputMode::Box, true, true),
        MakeBaseSlot("s1", worldKey, 2u, SlotSourceKind::ColorPatchMatrix, SlotRenderMode::Direct,
                     SlotOwnership::Borrow, PresentationClockDomain::UIUnscaled, Vec2(64.0f, 64.0f),
                     SlotFitMode::Contain, SlotInputMode::Box, true, true),
    };
    Result<DocumentTableIdentity> docRes =
        bridge.MountDocumentBindingTable(worldKey, 1u, 1u, 1u, 1u, Span<const SlotBindingDesc>(capSlots, 2u));
    CHECK(kUnit, docRes.IsOk());

    CHECK(kUnit, bridge.PrepareFrame(1u).IsOk());
    SlotRenderGeometryInput g0{};
    g0.slotIndex = 0u;
    g0.contentSizePhysical = Vec2(64.0f, 64.0f);
    g0.visible = true;
    SlotRenderGeometryInput g1 = g0;
    g1.slotIndex = 1u;

    CHECK(kUnit, bridge.RenderSlotInPlace(docRes.Value(), g0).IsOk());
    // Off-by-one: 3rd command overflows maxDrawCommandsPerFrame=2!
    Result<void> overflowRes = bridge.RenderSlotInPlace(docRes.Value(), g1);
    CHECK(kUnit, overflowRes.IsErr() && overflowRes.Code() == ErrorCode::OutOfCapacity);
    CHECK(kUnit, bridge.FirstError().latched && bridge.FirstError().code == ErrorCode::OutOfCapacity);
    Result<uint64_t> abortPub = bridge.FinalizeAndPublishFrame();
    CHECK(kUnit, abortPub.IsErr());
    // Atomic rejection: zero partial output and zero published hits!
    CHECK(kUnit, bridge.LastFrameDraws().Size() == 0u && bridge.PublishedHitRecords().Size() == 0u);

    // Next frame with valid command count recovers cleanly!
    CHECK(kUnit, bridge.PrepareFrame(2u).IsOk());
    CHECK(kUnit, bridge.RenderSlotInPlace(docRes.Value(), g0).IsOk());
    CHECK(kUnit, bridge.FinalizeAndPublishFrame().IsOk());
    CHECK(kUnit, bridge.LastFrameDraws().Size() == 2u && bridge.PublishedHitRecords().Size() == 1u);
    CHECK(kUnit, bridge.CloseDocument(docRes.Value()).IsOk());

    // RenderTexture feedback cycle tests: self-sampling & cross-slot A<->B cycle!
    RegisteredTargetDesc t1{};
    t1.ref = RenderTextureRef{worldKey, 1u, 1u, 1u, 1u, 1u};
    t1.width = 256u;
    t1.height = 256u;
    t1.texture = tex1;
    t1.writtenThisFrameOrValidHistory = true;
    RegisteredTargetDesc t2 = t1;
    t2.ref.slot = 2u;
    t2.texture = tex2;
    CHECK(kUnit, bridge.RegisterTarget(t1).IsOk() && bridge.RegisterTarget(t2).IsOk());

    // Self-sampling cycle (reads 1, writes 1) -> CyclicDependency!
    SlotBindingDesc selfCyc =
        MakeBaseSlot("self", worldKey, 0u, SlotSourceKind::RenderTexture, SlotRenderMode::Sample, SlotOwnership::Borrow,
                     PresentationClockDomain::WorldScaled, Vec2(256.0f, 256.0f), SlotFitMode::Contain,
                     SlotInputMode::None, false, true);
    selfCyc.sampleTargetSlot = 1u;
    selfCyc.writeTargetSlot = 1u;
    Result<DocumentTableIdentity> cycDoc1 =
        bridge.MountDocumentBindingTable(worldKey, 1u, 1u, 2u, 1u, Span<const SlotBindingDesc>(&selfCyc, 1u));
    CHECK(kUnit, cycDoc1.IsOk());
    Result<void> prepSelf = bridge.PrepareFrame(3u);
    CHECK(kUnit, prepSelf.IsErr() && prepSelf.Code() == ErrorCode::CyclicDependency);
    CHECK(kUnit, bridge.CloseDocument(cycDoc1.Value()).IsOk());

    // Cross-slot A<->B cycle (slot0 writes 1 reads 2; slot1 writes 2 reads 1) -> CyclicDependency!
    SlotBindingDesc abCyc[2] = {selfCyc, selfCyc};
    abCyc[0].viewKey.Assign(StringView("a"));
    abCyc[0].writeTargetSlot = 1u;
    abCyc[0].sampleTargetSlot = 2u;
    abCyc[1].viewKey.Assign(StringView("b"));
    abCyc[1].writeTargetSlot = 2u;
    abCyc[1].sampleTargetSlot = 1u;
    Result<DocumentTableIdentity> cycDoc2 =
        bridge.MountDocumentBindingTable(worldKey, 1u, 1u, 2u, 1u, Span<const SlotBindingDesc>(abCyc, 2u));
    CHECK(kUnit, cycDoc2.IsOk());
    Result<void> prepAb = bridge.PrepareFrame(4u);
    CHECK(kUnit, prepAb.IsErr() && prepAb.Code() == ErrorCode::CyclicDependency);
    CHECK(kUnit, bridge.CloseDocument(cycDoc2.Value()).IsOk());

    // Device lost -> failed rebuild stays unavailable (forbids sampling stale texture!) -> retry succeeds -> redraw -> sample OK!
    SlotBindingDesc validSample = selfCyc;
    validSample.viewKey.Assign(StringView("rt_ok"));
    validSample.writeTargetSlot = 0u;
    validSample.sampleTargetSlot = 1u;
    Result<DocumentTableIdentity> rtDoc =
        bridge.MountDocumentBindingTable(worldKey, 1u, 1u, 3u, 1u, Span<const SlotBindingDesc>(&validSample, 1u));
    CHECK(kUnit, rtDoc.IsOk());

    bridge.OnDeviceLost(2u);
    CHECK(kUnit, !bridge.IsDeviceReady());
    CHECK(kUnit, bridge.PrepareFrame(5u).IsErr());
    // Simulated rebuild failure -> MUST remain unavailable!
    CHECK(kUnit, bridge.RebuildDevice(true).IsErr());
    CHECK(kUnit, !bridge.IsDeviceReady());
    CHECK(kUnit, bridge.PrepareFrame(6u).IsErr());
    // Retry rebuild succeeds (epoch becomes 2), but target is still on old epoch 1 -> MUST reject sampling stale texture!
    CHECK(kUnit, bridge.RebuildDevice(false).IsOk());
    CHECK(kUnit, bridge.IsDeviceReady() && bridge.DeviceEpoch() == 2u);
    Result<void> staleSamplePrep = bridge.PrepareFrame(7u);
    CHECK(kUnit, staleSamplePrep.IsErr() && staleSamplePrep.Code() == ErrorCode::StaleLease);
    // Redraw target on new epoch 2 -> now sampling succeeds!
    CHECK(kUnit, bridge.UpdateTargetContent(1u, 2u, 2u, tex1).IsOk());
    CHECK(kUnit, bridge.PrepareFrame(8u).IsOk());
    CHECK(kUnit, bridge.RenderSlotInPlace(rtDoc.Value(), g0).IsOk());
    CHECK(kUnit, bridge.FinalizeAndPublishFrame(50u).IsOk());
    CHECK(kUnit, bridge.LastFrameDraws().Size() == 1u && bridge.LastFrameDraws().Data()[0].deviceEpoch == 2u);

    CHECK(kUnit, bridge.CloseDocument(rtDoc.Value(), 50u).IsOk());
    bridge.CollectCompletedGpuFences(50u);
    CHECK(kUnit, bridge.Leases().TotalAll() == 0u);

    if (g_failures == failBefore) {
        ++g_passedUnits;
        printf("PASS %s capacity_rollback_cycles_device_recovery=ok\n", kUnit);
    }
}

// ---- P20-08: Close/Reopen Same-Name Slot, Stale Tickets/Callbacks, Drag-Close Single Cancel & Lease Baseline (V16) ----
void TestP20_08_CloseReopenStaleTicketsAndLeaseBaseline() noexcept {
    const int failBefore = g_failures;
    const char* kUnit = "P20-08";

    TestRhiFixture fx;
    CHECK(kUnit, fx.Init());
    const rhi::TextureHandle rtTex = fx.CreateDummyTexture(256u, 256u);

    static UiPresentationBridge bridge;
    bridge.Initialize(808u, 1u);
    const uint64_t worldKey = 100u;

    CHECK(kUnit, bridge.RegisterSource(MakeColorPatchSource(
                     worldKey, 1u, SlotSourceKind::ColorPatchMatrix, PresentationClockDomain::WorldScaled,
                     Vec2(140.0f, 140.0f), ColorPremulF{0.3f, 0.7f, 0.2f, 1.0f},
                     render::BlendMode2D::PremultipliedAlpha))
                     .IsOk());
    CHECK(kUnit, bridge.RegisterSource(MakeColorPatchSource(
                     worldKey, 2u, SlotSourceKind::Effect, PresentationClockDomain::UIUnscaled, Vec2(140.0f, 140.0f),
                     ColorPremulF{1.0f, 0.5f, 0.0f, 0.0f}, render::BlendMode2D::Additive))
                     .IsOk());
    RegisteredTargetDesc rt{};
    rt.ref = RenderTextureRef{worldKey, 1u, 1u, 1u, 1u, 1u};
    rt.width = 256u;
    rt.height = 256u;
    rt.texture = rtTex;
    rt.writtenThisFrameOrValidHistory = true;
    CHECK(kUnit, bridge.RegisterTarget(rt).IsOk());

    // Baseline leases must start at 0.
    CHECK(kUnit, bridge.Leases().TotalAll() == 0u);

    SlotBindingDesc slots[3] = {
        MakeBaseSlot("portrait", worldKey, 1u, SlotSourceKind::ColorPatchMatrix, SlotRenderMode::Direct,
                     SlotOwnership::Borrow, PresentationClockDomain::WorldScaled, Vec2(140.0f, 140.0f),
                     SlotFitMode::Contain, SlotInputMode::Box, true, true),
        MakeBaseSlot("sparks", worldKey, 2u, SlotSourceKind::Effect, SlotRenderMode::Direct, SlotOwnership::Own,
                     PresentationClockDomain::UIUnscaled, Vec2(140.0f, 140.0f), SlotFitMode::Contain,
                     SlotInputMode::None, false, false),
        MakeBaseSlot("preview_rt", worldKey, 0u, SlotSourceKind::RenderTexture, SlotRenderMode::Sample,
                     SlotOwnership::Borrow, PresentationClockDomain::WorldScaled, Vec2(256.0f, 256.0f),
                     SlotFitMode::Contain, SlotInputMode::Box, true, true),
    };
    slots[2].sampleTargetSlot = 1u;

    // Open document generation 1.
    Result<DocumentTableIdentity> docGen1Res =
        bridge.MountDocumentBindingTable(worldKey, 1u, 1u, 1u, 1u, Span<const SlotBindingDesc>(slots, 3u));
    CHECK(kUnit, docGen1Res.IsOk());
    const DocumentTableIdentity docGen1 = docGen1Res.Value();
    CHECK(kUnit, bridge.Leases().activeSourceLeases == 2u);
    CHECK(kUnit, bridge.Leases().activeTextureLeases == 1u);

    // Render & publish gen 1.
    CHECK(kUnit, bridge.PrepareFrame(1u).IsOk());
    SlotRenderGeometryInput g0{};
    g0.slotIndex = 0u;
    g0.contentOriginPhysical = Vec2(0.0f, 0.0f);
    g0.contentSizePhysical = Vec2(140.0f, 140.0f);
    g0.dpr = 1.0f;
    g0.visible = true;
    CHECK(kUnit, bridge.RenderSlotInPlace(docGen1, g0).IsOk());
    CHECK(kUnit, bridge.FinalizeAndPublishFrame(100u).IsOk());

    // Submit async load ticket & readback ticket on gen 1 + start dragging!
    Result<AsyncSlotTicket> oldLoadTicket = bridge.SubmitAsyncTicket(docGen1, 0u, 1u);
    Result<AsyncSlotTicket> oldReadbackTicket = bridge.SubmitAsyncTicket(docGen1, 2u, 1u);
    CHECK(kUnit, oldLoadTicket.IsOk() && oldReadbackTicket.IsOk());
    CHECK(kUnit, bridge.Leases().activeTicketLeases == 2u);

    CHECK(kUnit, bridge.ProcessPointerDown(7u, Vec2(50.0f, 50.0f), 1.0f, 1u).Value().hit);
    CHECK(kUnit, bridge.ProcessPointerMove(7u, Vec2(65.0f, 55.0f), 1.0f, 1u).Value());
    CHECK(kUnit, bridge.HasActiveCapture());

    // Close window WHILE dragging!
    CHECK(kUnit, bridge.CloseDocument(docGen1, 100u).IsOk());
    CHECK(kUnit, !bridge.HasActiveCapture());
    // Borrowed world actor (id=1) MUST still be alive; Owned UI sparks (id=2) MUST be retired!
    CHECK(kUnit, bridge.IsSourceAlive(worldKey, 1u));
    CHECK(kUnit, !bridge.IsSourceAlive(worldKey, 2u));

    // Verify EXACTLY ONE cancel event emitted!
    FixedArray<SlotPointerEvent, 16> evBuf{};
    Span<const SlotPointerEvent> evs = bridge.DrainPointerEvents(evBuf.AsSpan());
    uint32_t cancelCount = 0u;
    for (size_t i = 0u; i < evs.Size(); ++i) {
        if (evs.Data()[i].kind == PointerEventKind::Cancel) {
            ++cancelCount;
        }
    }
    CHECK(kUnit, cancelCount == 1u);

    // Reopen SAME-NAME slots in documentSlot 1 (now generation 2!).
    // Re-register fresh Own sparks source for reopened window.
    CHECK(kUnit, bridge.RegisterSource(MakeColorPatchSource(
                     worldKey, 2u, SlotSourceKind::Effect, PresentationClockDomain::UIUnscaled, Vec2(140.0f, 140.0f),
                     ColorPremulF{1.0f, 0.5f, 0.0f, 0.0f}, render::BlendMode2D::Additive))
                     .IsOk());
    Result<DocumentTableIdentity> docGen2Res =
        bridge.MountDocumentBindingTable(worldKey, 1u, 1u, 1u, 2u, Span<const SlotBindingDesc>(slots, 3u));
    CHECK(kUnit, docGen2Res.IsOk());
    const DocumentTableIdentity docGen2 = docGen2Res.Value();
    CHECK(kUnit, docGen2.documentGeneration > docGen1.documentGeneration);

    // Render gen 2 first frame.
    CHECK(kUnit, bridge.PrepareFrame(2u).IsOk());
    CHECK(kUnit, bridge.RenderSlotInPlace(docGen2, g0).IsOk());
    SlotRenderGeometryInput g2 = g0;
    g2.slotIndex = 2u;
    g2.contentOriginPhysical = Vec2(150.0f, 0.0f);
    CHECK(kUnit, bridge.RenderSlotInPlace(docGen2, g2).IsOk());
    CHECK(kUnit, bridge.FinalizeAndPublishFrame(101u).IsOk());

    // Inject STALE callbacks from gen 1 + STALE pointer-up from old drag -> ALL MUST be rejected without mutating gen 2!
    Result<void> staleCb1 = bridge.DeliverAsyncTicketCallback(oldLoadTicket.Value(), 0xDEAD1u);
    Result<void> staleCb2 = bridge.DeliverAsyncTicketCallback(oldReadbackTicket.Value(), 0xDEAD2u);
    CHECK(kUnit, staleCb1.IsErr() && staleCb1.Code() == ErrorCode::StaleLease);
    CHECK(kUnit, staleCb2.IsErr() && staleCb2.Code() == ErrorCode::StaleLease);
    CHECK(kUnit, bridge.GetSlotLastDeliveredPayload(docGen2, 0u) == 0u);
    CHECK(kUnit, bridge.GetSlotLastDeliveredPayload(docGen2, 2u) == 0u);
    CHECK(kUnit, bridge.Leases().activeTicketLeases == 0u); // Stale callbacks still released their candidate leases!

    // Late pointer-up from pointer 7 must NOT click the new window!
    CHECK(kUnit, !bridge.ProcessPointerUp(7u, Vec2(50.0f, 50.0f), 1.0f, 2u).Value());

    // Now perform fresh first click, fresh ticket delivery, and rebind on gen 2 -> ALL MUST succeed!
    CHECK(kUnit, bridge.ProcessPointerDown(8u, Vec2(50.0f, 50.0f), 1.0f, 2u).Value().hit);
    CHECK(kUnit, bridge.ProcessPointerUp(8u, Vec2(50.0f, 50.0f), 1.0f, 2u).Value()); // Click!
    Result<AsyncSlotTicket> freshTicket = bridge.SubmitAsyncTicket(docGen2, 0u, 2u);
    CHECK(kUnit, freshTicket.IsOk());
    CHECK(kUnit, bridge.DeliverAsyncTicketCallback(freshTicket.Value(), 0xCAFEu).IsOk());
    CHECK(kUnit, bridge.GetSlotLastDeliveredPayload(docGen2, 0u) == 0xCAFEu);

    // Close gen 2 and complete all GPU fences -> ALL leases MUST return strictly to baseline (0)!
    CHECK(kUnit, bridge.CloseDocument(docGen2, 101u).IsOk());
    CHECK(kUnit, bridge.Leases().TotalActive() == 0u);
    CHECK(kUnit, bridge.Leases().retiredPendingGpuLeases > 0u); // Still awaiting GPU fence 101!
    bridge.CollectCompletedGpuFences(101u);
    CHECK(kUnit, bridge.Leases().TotalAll() == 0u);

    if (g_failures == failBefore) {
        ++g_passedUnits;
        printf("PASS %s close_reopen_stale_reject_lease_baseline=ok stale_rejected=%u\n", kUnit,
               bridge.Diagnostics().rejectedStaleCallbacks);
    }
}

// ---- P20-09: Clean Optional @p16-spine-bridge Adapter Hook ----
void TestP20_09_OptionalSpineBridgeHook() noexcept {
    const int failBefore = g_failures;
    const char* kUnit = "P20-09";

    static UiPresentationBridge bridge;
    bridge.Initialize(909u, 1u);
    const uint64_t worldKey = 100u;

    SlotBindingDesc spineSlot =
        MakeBaseSlot("spine_hero", worldKey, 9001u, SlotSourceKind::SpineActor, SlotRenderMode::Isolate,
                     SlotOwnership::Borrow, PresentationClockDomain::WorldScaled, Vec2(140.0f, 140.0f),
                     SlotFitMode::Contain, SlotInputMode::Box, true, true);

    // Without Spine adapter registered: required SpineActor rejects cleanly with MissingDependency; optional keeps empty box!
    Result<DocumentTableIdentity> noSpineReq =
        bridge.MountDocumentBindingTable(worldKey, 1u, 1u, 1u, 1u, Span<const SlotBindingDesc>(&spineSlot, 1u));
    CHECK(kUnit, noSpineReq.IsErr() && noSpineReq.Code() == ErrorCode::MissingDependency);

    SlotBindingDesc optSpine = spineSlot;
    optSpine.required = false;
    Result<DocumentTableIdentity> noSpineOpt =
        bridge.MountDocumentBindingTable(worldKey, 1u, 1u, 1u, 1u, Span<const SlotBindingDesc>(&optSpine, 1u));
    CHECK(kUnit, noSpineOpt.IsOk());
    CHECK(kUnit, !bridge.IsSlotSourceAvailable(noSpineOpt.Value(), 0u));
    CHECK(kUnit, bridge.GetSlotOptionalUnavailableReason(noSpineOpt.Value(), 0u) == ErrorCode::MissingDependency);
    CHECK(kUnit, bridge.CloseDocument(noSpineOpt.Value()).IsOk());

    // Register optional @p16-spine-bridge adapter -> mount succeeds, pose evaluated ONCE across viewports,
    // Isolate compositing produces exact 0.375 alpha at group opacity 0.5, and close releases subscription cleanly!
    MockSpineAdapter spineAdapter;
    bridge.RegisterSpineAdapter(&spineAdapter);

    spineSlot.tweenOpacity = 0.5f;
    Result<DocumentTableIdentity> withSpine =
        bridge.MountDocumentBindingTable(worldKey, 1u, 1u, 1u, 1u, Span<const SlotBindingDesc>(&spineSlot, 1u));
    CHECK(kUnit, withSpine.IsOk() && bridge.IsSlotSourceAvailable(withSpine.Value(), 0u));

    bridge.AdvanceClocks(1.0 / 60.0, false);
    bridge.AdvanceWorldSourceForViewport(worldKey, 9001u); // Main viewport
    CHECK(kUnit, bridge.PrepareFrame(1u).IsOk());          // UI mirror
    CHECK(kUnit, spineAdapter.evaluateCalls == 1u);        // Strictly evaluated ONCE!

    SlotRenderGeometryInput geom{};
    geom.slotIndex = 0u;
    geom.contentOriginPhysical = Vec2(0.0f, 0.0f);
    geom.contentSizePhysical = Vec2(140.0f, 140.0f);
    geom.dpr = 1.0f;
    geom.visible = true;
    CHECK(kUnit, bridge.RenderSlotInPlace(withSpine.Value(), geom).IsOk());
    CHECK(kUnit, bridge.FinalizeAndPublishFrame().IsOk());

    const ColorPremulF spineIsoPx = bridge.LastCompositedSurface().SamplePixel(8u, 8u);
    CHECK(kUnit, ApproxEq(spineIsoPx.r, 0.125f) && ApproxEq(spineIsoPx.b, 0.25f) && ApproxEq(spineIsoPx.a, 0.375f));

    CHECK(kUnit, bridge.CloseDocument(withSpine.Value()).IsOk());
    CHECK(kUnit, spineAdapter.releaseCalls == 1u && spineAdapter.lastReleaseOwnership == SlotOwnership::Borrow);
    CHECK(kUnit, spineAdapter.actorAlive); // Borrowed actor stays alive!
    CHECK(kUnit, bridge.Leases().TotalAll() == 0u);

    if (g_failures == failBefore) {
        ++g_passedUnits;
        printf("PASS %s optional_spine_bridge_hook=ok evals=%u iso_alpha=%.4f\n", kUnit, spineAdapter.evaluateCalls,
               spineIsoPx.a);
    }
}

// ---- P20-10: Verifier audit regressions (ancestorTransform clip/hit, Graphics2D watermark rollback, retire ring overflow) ----
void TestP20_10_VerifierAuditRegressions() noexcept {
    const int failBefore = g_failures;
    const char* kUnit = "P20-10";

    TestRhiFixture fx;
    CHECK(kUnit, fx.Init());

    static UiPresentationBridge bridge;
    bridge.Initialize(1010u, 1u);
    const uint64_t worldKey = 100u;

    // 1. Non-identity ancestorTransform = Translation(200, 0):
    // contentOrigin=(0,0), contentSize=(100,100), sourceExtent=(100,100), Contain, dpr=1.
    // Rendered slot is at physical [200,300)x[0,100): scissor MUST be [200,300)x[0,100),
    // clicking (250,50) MUST hit source (50,50), clicking pre-transform (50,50) MUST miss!
    CHECK(kUnit, bridge.RegisterSource(MakeColorPatchSource(
                     worldKey, 1u, SlotSourceKind::ColorPatchMatrix, PresentationClockDomain::UIUnscaled,
                     Vec2(100.0f, 100.0f), ColorPremulF{0.4f, 0.6f, 0.8f, 1.0f},
                     render::BlendMode2D::PremultipliedAlpha))
                     .IsOk());
    SlotBindingDesc xformSlot =
        MakeBaseSlot("xform_slot", worldKey, 1u, SlotSourceKind::ColorPatchMatrix, SlotRenderMode::Direct,
                     SlotOwnership::Borrow, PresentationClockDomain::UIUnscaled, Vec2(100.0f, 100.0f),
                     SlotFitMode::Contain, SlotInputMode::Box, true, true);
    Result<DocumentTableIdentity> docRes =
        bridge.MountDocumentBindingTable(worldKey, 1u, 1u, 1u, 1u, Span<const SlotBindingDesc>(&xformSlot, 1u));
    CHECK(kUnit, docRes.IsOk());

    fx.g2d.BeginFrame();
    CHECK(kUnit, bridge.PrepareFrame(1u).IsOk());
    SlotRenderGeometryInput geom{};
    geom.slotIndex = 0u;
    geom.contentOriginPhysical = Vec2(0.0f, 0.0f);
    geom.contentSizePhysical = Vec2(100.0f, 100.0f);
    geom.dpr = 1.0f;
    geom.rmlEffectiveOpacity = 1.0f;
    geom.ancestorTransform = Transform2D::Translation(Vec2(200.0f, 0.0f));
    geom.visible = true;
    CHECK(kUnit, bridge.RenderSlotInPlace(docRes.Value(), geom, &fx.g2d).IsOk());
    CHECK(kUnit, bridge.FinalizeAndPublishFrame().IsOk());

    // Check Graphics2D scissor pushed on item 0 is post-transform [200, 300) x [0, 100)!
    CHECK(kUnit, fx.g2d.Items().Size() == 1u);
    const render::ClipState2D* g2dClip = fx.g2d.TryGetClipState(fx.g2d.Items().Data()[0].batchKey.clipStateId);
    CHECK(kUnit, g2dClip != nullptr && g2dClip->rect.x == 200 && g2dClip->rect.y == 0 && g2dClip->rect.width == 100u &&
                     g2dClip->rect.height == 100u);
    CHECK(kUnit, bridge.LastFrameDraws().Size() == 1u && bridge.LastFrameDraws().Data()[0].clipRectPhysical.left == 200 &&
                     bridge.LastFrameDraws().Data()[0].clipRectPhysical.right == 300);

    const SlotHitResult hitPost = bridge.HitTestLogical(Vec2(250.0f, 50.0f), 1.0f, 1u);
    CHECK(kUnit, hitPost.hit && ApproxEq(hitPost.sourcePoint.x, 50.0f) && ApproxEq(hitPost.sourcePoint.y, 50.0f));
    const SlotHitResult hitPre = bridge.HitTestLogical(Vec2(50.0f, 50.0f), 1.0f, 1u);
    CHECK(kUnit, !hitPre.hit);

    // Pointer drag inside transformed box vs outside transformed box.
    CHECK(kUnit, bridge.ProcessPointerDown(1u, Vec2(250.0f, 50.0f), 1.0f, 1u).Value().hit);
    CHECK(kUnit, bridge.ProcessPointerMove(1u, Vec2(260.0f, 50.0f), 1.0f, 1u).Value());
    CHECK(kUnit, bridge.ProcessPointerMove(1u, Vec2(150.0f, 50.0f), 1.0f, 1u).Value());
    bridge.CancelActiveCapture(CaptureCancelReason::FocusLost);
    FixedArray<SlotPointerEvent, 8> evBuf{};
    Span<const SlotPointerEvent> evs = bridge.DrainPointerEvents(evBuf.AsSpan());
    CHECK(kUnit, evs.Size() == 4u && evs.Data()[1].kind == PointerEventKind::Move && !evs.Data()[1].outOfBounds &&
                     evs.Data()[2].kind == PointerEventKind::Move && evs.Data()[2].outOfBounds);

    CHECK(kUnit, bridge.CloseDocument(docRes.Value()).IsOk());

    // 2. Partial Graphics2D draw rollback on mid-slot capacity failure:
    // 2-primitive Direct slot submitted to Graphics2D capped at maxItems=1 -> MUST roll back primitive #1!
    CHECK(kUnit, bridge.RegisterSource(MakeColorPatchSource(
                     worldKey, 2u, SlotSourceKind::ColorPatchMatrix, PresentationClockDomain::UIUnscaled,
                     Vec2(64.0f, 64.0f), ColorPremulF{1, 0, 0, 1}, render::BlendMode2D::PremultipliedAlpha, true,
                     ColorPremulF{0, 1, 0, 1}, render::BlendMode2D::PremultipliedAlpha))
                     .IsOk());
    SlotBindingDesc twoPrimSlot =
        MakeBaseSlot("two_prim", worldKey, 2u, SlotSourceKind::ColorPatchMatrix, SlotRenderMode::Direct,
                     SlotOwnership::Borrow, PresentationClockDomain::UIUnscaled, Vec2(64.0f, 64.0f),
                     SlotFitMode::Contain, SlotInputMode::Box, true, true);
    Result<DocumentTableIdentity> doc2 =
        bridge.MountDocumentBindingTable(worldKey, 1u, 1u, 2u, 1u, Span<const SlotBindingDesc>(&twoPrimSlot, 1u));
    CHECK(kUnit, doc2.IsOk());

    render::Graphics2DFrameLimits tightLimits{};
    tightLimits.maxItems = 1u;
    fx.g2d.SetFrameLimits(tightLimits);
    fx.g2d.BeginFrame();
    CHECK(kUnit, bridge.PrepareFrame(2u).IsOk());
    SlotRenderGeometryInput g2{};
    g2.slotIndex = 0u;
    g2.contentSizePhysical = Vec2(64.0f, 64.0f);
    g2.dpr = 1.0f;
    g2.visible = true;
    Result<void> g2dFail = bridge.RenderSlotInPlace(doc2.Value(), g2, &fx.g2d);
    CHECK(kUnit, g2dFail.IsErr() && g2dFail.Code() == ErrorCode::OutOfCapacity);
    // Graphics2D MUST have 0 leaked items and balanced stacks!
    CHECK(kUnit, fx.g2d.Items().Size() == 0u && fx.g2d.ClipStackDepth() == 0u && fx.g2d.TransformStackDepth() == 1u &&
                     fx.g2d.OpacityStackDepth() == 1u);
    CHECK(kUnit, bridge.FinalizeAndPublishFrame().IsErr());
    fx.g2d.SetFrameLimits(render::Graphics2DFrameLimits{});
    CHECK(kUnit, bridge.CloseDocument(doc2.Value()).IsOk());

    // 3. Retirement ring overflow (> kMaxAsyncTickets distinct fences):
    // Retire 40 distinct Isolate frames (kMaxAsyncTickets == 32) without collecting, then collect at fence 40 -> 0 leaks!
    SlotBindingDesc isoSlot = twoPrimSlot;
    isoSlot.viewKey.Assign(StringView("iso_ring"));
    isoSlot.renderMode = SlotRenderMode::Isolate;
    isoSlot.inputMode = SlotInputMode::None;
    isoSlot.elementPointerEventsAuto = false;
    Result<DocumentTableIdentity> doc3 =
        bridge.MountDocumentBindingTable(worldKey, 1u, 1u, 3u, 1u, Span<const SlotBindingDesc>(&isoSlot, 1u));
    CHECK(kUnit, doc3.IsOk());

    const uint32_t totalFences = kMaxAsyncTickets + 8u; // 40 > 32
    for (uint32_t f = 1u; f <= totalFences; ++f) {
        CHECK(kUnit, bridge.PrepareFrame(100u + f).IsOk());
        CHECK(kUnit, bridge.RenderSlotInPlace(doc3.Value(), g2).IsOk());
        CHECK(kUnit, bridge.FinalizeAndPublishFrame(static_cast<uint64_t>(f)).IsOk());
    }
    CHECK(kUnit, bridge.Leases().retiredPendingGpuLeases == totalFences);
    bridge.CollectCompletedGpuFences(static_cast<uint64_t>(totalFences));
    CHECK(kUnit, bridge.Leases().retiredPendingGpuLeases == 0u);

    CHECK(kUnit, bridge.CloseDocument(doc3.Value()).IsOk());
    CHECK(kUnit, bridge.Leases().TotalAll() == 0u);

    if (g_failures == failBefore) {
        ++g_passedUnits;
        printf("PASS %s verifier_audit_regressions=ok fences_reclaimed=%u\n", kUnit, totalFences);
    }
}

} // namespace

int main() {
    TestP20_01_MountValidationAndCjkRegression();
    TestP20_02_NestedScrollboxInPlaceAndDeduplication();
    TestP20_03_WorldPausedUiUnscaledTime();
    TestP20_04_GroupPremulAlphaAndSoftEdge();
    TestP20_05_ZeroAlphaZeroGlowSuppression();
    TestP20_06_HitTestingCoordinatesAndCapture();
    TestP20_07_PreflightFaultsAndDeviceRecovery();
    TestP20_08_CloseReopenStaleTicketsAndLeaseBaseline();
    TestP20_09_OptionalSpineBridgeHook();
    TestP20_10_VerifierAuditRegressions();

    printf("NOVA_P20_TESTS passed_units=%d/10 failures=%d\n", g_passedUnits, g_failures);
    return (g_failures == 0 && g_passedUnits == 10) ? 0 : 1;
}
