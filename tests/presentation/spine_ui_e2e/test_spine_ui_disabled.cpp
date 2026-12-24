// NovaEngine V15 / V16 / TD-022 E2E Disabled-Spine Gate & Multi-Window RmlUi Stress Test.
// Built with NOVA_ENABLE_SPINE=OFF:
//   - Proves compile-time and runtime Spine exclusion (zero Spine symbols in link map).
//   - Proves RmlUi <nova-view> multi-window E2E, CJK nested scrollbox, group alpha 0.375 vs 0.4375,
//     world-paused vs UI unscaled, zero-alpha zero-glow, and TD-022 220-cycle open/close/resize
//     memory stability + stale async ticket rejection + first click after reopen work cleanly with Spine OFF.
// Strictly zero STL containers (ADR-0012).

#include <limits.h>
#include <math.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <time.h>
#include <utility>

#include "backends/null/null_device.hpp"
#include "memory/allocator.hpp"
#include "renderer2d.hpp"
#include "sequence/array.hpp"
#include "sequence/fixed_array.hpp"
#include "spine_config.hpp"
#include "ui.hpp"
#include "ui_presentation_bridge.hpp"
#include "ui_presentation_rmlui_host.hpp"
#include "ui_window_stack.hpp"

static_assert(!nova::spine::IsSpineCompileTimeEnabled(),
              "nova_spine_ui_e2e_disabled MUST be compiled with NOVA_ENABLE_SPINE=OFF");

namespace {

using namespace nova;
using namespace nova::ui;
using namespace nova::ui_presentation;

int g_checks = 0;
int g_failures = 0;
int g_passedUnits = 0;

void CheckCond(bool cond, const char* unit, const char* expr, int line) noexcept {
    if (g_checks < INT_MAX) {
        ++g_checks;
    }
    if (!cond) {
        fprintf(stderr, "FAIL [%s] line %d: %s\n", unit, line, expr);
        if (g_failures < INT_MAX) {
            ++g_failures;
        }
    }
}

#define CHECK(unit, expr) CheckCond((expr), (unit), #expr, __LINE__)

[[nodiscard]] bool ApproxEq(float a, float b, float eps = 1e-3f) noexcept {
    return fabsf(a - b) <= eps;
}

[[nodiscard]] uint64_t NowNs() noexcept {
    struct timespec ts {};
    if (timespec_get(&ts, TIME_UTC) != TIME_UTC || ts.tv_sec < 0 || ts.tv_nsec < 0) {
        return 0u;
    }
    const uint64_t sec = static_cast<uint64_t>(ts.tv_sec);
    const uint64_t nsec = static_cast<uint64_t>(ts.tv_nsec);
    if (sec > (UINT64_MAX - nsec) / 1000000000ull) {
        return UINT64_MAX;
    }
    return sec * 1000000000ull + nsec;
}

void SortU64(uint64_t* data, size_t n) noexcept {
    for (size_t gap = n / 2u; gap > 0u; gap /= 2u) {
        for (size_t i = gap; i < n; ++i) {
            const uint64_t tmp = data[i];
            size_t j = i;
            while (j >= gap && data[j - gap] > tmp) {
                data[j] = data[j - gap];
                j -= gap;
            }
            data[j] = tmp;
        }
    }
}

struct LatencyStats {
    uint64_t p50Ns = 0u;
    uint64_t p95Ns = 0u;
    uint64_t p99Ns = 0u;
    uint64_t maxNs = 0u;
};

[[nodiscard]] LatencyStats ComputeLatencyStats(Array<uint64_t>& samples) noexcept {
    LatencyStats out{};
    const size_t n = samples.Size();
    if (n == 0u) {
        return out;
    }
    SortU64(samples.Data(), n);
    auto pct = [&](size_t num, size_t den) -> uint64_t {
        const size_t q = n / den;
        const size_t r = n % den;
        size_t idx = q * num + (r * num + den - 1u) / den;
        if (idx > 0u) {
            --idx;
        }
        if (idx >= n) {
            idx = n - 1u;
        }
        return samples.Data()[idx];
    };
    out.p50Ns = pct(50u, 100u);
    out.p95Ns = pct(95u, 100u);
    out.p99Ns = pct(99u, 100u);
    out.maxNs = samples.Data()[n - 1u];
    return out;
}

[[nodiscard]] bool AppendStr(Array<char>& buf, const char* s) noexcept {
    if (s == nullptr) {
        return false;
    }
    const size_t len = strlen(s);
    if (len > SIZE_MAX - buf.Size() - 1u) {
        return false;
    }
    const size_t needed = buf.Size() + len + 1u;
    if (needed > buf.Capacity()) {
        size_t nextCap = needed;
        if (buf.Capacity() <= (SIZE_MAX - len - 256u) / 2u) {
            const size_t doubled = buf.Capacity() * 2u + len + 256u;
            if (doubled > nextCap) {
                nextCap = doubled;
            }
        }
        if (!buf.Reserve(nextCap)) {
            return false;
        }
    }
    for (size_t i = 0u; i < len; ++i) {
        if (!buf.TryPushBack(s[i])) {
            return false;
        }
    }
    return true;
}

[[nodiscard]] bool BuildDynamicText(Array<char>& out, uint32_t repeatSegments, uint32_t seed) noexcept {
    out.Clear();
    char seg[64]{};
    for (uint32_t i = 0u; i < repeatSegments; ++i) {
        const int n = snprintf(seg, sizeof(seg), "\xE8\xA7\x92\xE8\x89\xB2%04u_%02u ", seed + i, i % 97u);
        if (n < 0 || static_cast<size_t>(n) >= sizeof(seg) || !AppendStr(out, seg)) {
            return false;
        }
    }
    return out.TryPushBack('\0');
}

[[nodiscard]] bool BuildPopupRml(Array<char>& out, uint32_t rows, uint32_t cycle) noexcept {
    out.Clear();
    if (!AppendStr(out,
                   "<rml><head><link type=\"text/rcss\" href=\"e2e.rcss\"/></head><body>"
                   "<div id=\"popup_panel\">"
                   "<nova-view id=\"popup_slot\" view-key=\"hero\" fit=\"contain\" input-mode=\"box\"></nova-view>"
                   "<button id=\"reopen_btn\">\xE7\xA1\xAE\xE8\xAE\xA4</button>"
                   "<div id=\"rows\">")) {
        return false;
    }
    char line[160]{};
    for (uint32_t r = 0u; r < rows; ++r) {
        const int n = snprintf(line, sizeof(line), "<div class=\"row\">Item %03u Cycle %04u \xE9\xA2\x84\xE8\xA7\x88</div>",
                               r, cycle);
        if (n < 0 || static_cast<size_t>(n) >= sizeof(line) || !AppendStr(out, line)) {
            return false;
        }
    }
    return AppendStr(out, "</div></div></body></rml>") && out.TryPushBack('\0');
}

static const char* kE2eRcss =
    "body { font-family: NovaCJK; font-size: 16px; width: 100%; height: 100%; margin: 0px; padding: 0px; }\n"
    "#outer_scroll { display: block; width: 420px; height: 260px; overflow: auto; }\n"
    "#inner_scroll { display: block; width: 360px; height: 220px; overflow: auto; }\n"
    "#card { display: block; position: relative; width: 280px; height: 160px; overflow: hidden; background-color: #182030; }\n"
    "nova-view { display: block; pointer-events: none; }\n"
    "#portrait { position: absolute; left: 0px; top: 0px; width: 140px; height: 140px; z-index: 1; pointer-events: auto; }\n"
    "#sparks { position: absolute; left: 0px; top: 0px; width: 140px; height: 140px; z-index: 2; pointer-events: none; }\n"
    "#title { display: block; position: absolute; left: 8px; top: 8px; z-index: 3; color: #ffffff; }\n"
    "#dyn_lbl { display: block; width: 600px; height: 24px; color: #f0f4ff; }\n"
    "#popup_panel { display: block; position: absolute; left: 32px; top: 32px; width: 400px; height: 320px; background-color: #202838; }\n"
    "#popup_slot { display: block; width: 120px; height: 120px; pointer-events: auto; }\n"
    "#reopen_btn { display: block; width: 120px; height: 40px; background-color: #3a6ea5; color: #ffffff; }\n"
    ".row { display: block; width: 360px; height: 18px; background-color: #223044; margin-bottom: 1px; color: #ffffff; }\n";

static const char* kHudRml =
    "<rml><head><link type=\"text/rcss\" href=\"e2e.rcss\"/></head><body>"
    "<div id=\"outer_scroll\"><div id=\"inner_scroll\"><div id=\"card\">"
    "<nova-view id=\"portrait\" view-key=\"hero\" fit=\"contain\" input-mode=\"box\"></nova-view>"
    "<nova-view id=\"sparks\" view-key=\"sparks\" fit=\"contain\" input-mode=\"none\"></nova-view>"
    "<span id=\"title\">\xE8\xA7\x92\xE8\x89\xB2\xE9\xA2\x84\xE8\xA7\x88</span>"
    "</div></div></div>"
    "<div id=\"dyn_lbl\">init</div>"
    "</body></rml>";

[[nodiscard]] SlotBindingDesc MakeSlot(const char* key, uint64_t worldKey, uint64_t srcId, SlotSourceKind kind,
                                       SlotRenderMode renderMode, SlotOwnership ownership,
                                       PresentationClockDomain clock, Vec2 extent, SlotInputMode inputMode,
                                       bool peAuto, bool required) noexcept {
    SlotBindingDesc s{};
    s.viewKey.Assign(StringView(key));
    s.sourceWorldKey = worldKey;
    s.sourceInstanceId = srcId;
    s.sourceKind = kind;
    s.renderMode = renderMode;
    s.ownership = ownership;
    s.clockDomain = clock;
    s.sourceExtent = extent;
    s.fitMode = SlotFitMode::Contain;
    s.inputMode = inputMode;
    s.elementPointerEventsAuto = peAuto;
    s.required = required;
    return s;
}

[[nodiscard]] PresentationSourceDesc MakeTwoPatchSource(uint64_t worldKey, uint64_t srcId, SlotSourceKind kind,
                                                        PresentationClockDomain clock, Vec2 extent,
                                                        const ColorPremulF& c0, render::BlendMode2D b0, bool hasSecond,
                                                        const ColorPremulF& c1 = ColorPremulF{},
                                                        render::BlendMode2D b1 = render::BlendMode2D::PremultipliedAlpha) noexcept {
    PresentationSourceDesc src{};
    src.worldKey = worldKey;
    src.sourceInstanceId = srcId;
    src.kind = kind;
    src.clockDomain = clock;
    src.extent = extent;
    src.primitiveCount = hasSecond ? 2u : 1u;
    src.primitives[0].localRect = RectF{0.0f, 0.0f, extent.x, extent.y};
    src.primitives[0].color = c0;
    src.primitives[0].blendMode = b0;
    src.primitives[0].localPartOrder = 0u;
    src.primitives[0].stableSourceId = srcId * 10u + 1u;
    if (hasSecond) {
        src.primitives[1].localRect = RectF{0.0f, 0.0f, extent.x, extent.y};
        src.primitives[1].color = c1;
        src.primitives[1].blendMode = b1;
        src.primitives[1].localPartOrder = 1u;
        src.primitives[1].stableSourceId = srcId * 10u + 2u;
    }
    return src;
}

void TestDisabledGateAndFallback() noexcept {
    const int failBefore = g_failures;
    const char* kUnit = "DIS-01";

    const nova::spine::SpineAdmissionInfo info = nova::spine::QuerySpineAdmissionInfo();
    CHECK(kUnit, !info.compileTimeEnabled);
    CHECK(kUnit, !info.officialVendorAdmitted);
    CHECK(kUnit, !info.supportsParallelWorkingDomains);
    CHECK(kUnit, info.backendKind == nova::spine::SpineRuntimeBackendKind::Disabled);
    CHECK(kUnit, info.bridgeContractVersion == nova::spine::kSpineBridgeContractVersion);
    CHECK(kUnit, info.lockedExportMajor == nova::spine::kSpineLockedExportMajor &&
                     info.lockedExportMinor == nova::spine::kSpineLockedExportMinor);
    CHECK(kUnit, info.vendorLockId == StringView("disabled"));
    CHECK(kUnit, info.licenseStatus == StringView("DISABLED_ZERO_VENDOR_SYMBOLS"));
    CHECK(kUnit, !nova::spine::IsOfficialSpineVendorAdmitted());
    CHECK(kUnit, nova::spine::IsValidSpineExtensionLimits(nova::spine::SpineExtensionLimits{}));
    {
        nova::spine::SpineExtensionLimits badLimits{};
        badLimits.maxEventsPerStep = 0u;
        CHECK(kUnit, !nova::spine::IsValidSpineExtensionLimits(badLimits));
        const nova::spine::SpineEventCapacityCheck capOk = nova::spine::EvaluateSpineEventCapacity(64u, 64u);
        CHECK(kUnit, !capOk.overflowed && capOk.acceptedCount == 64u && capOk.overflowCount == 0u);
        const nova::spine::SpineEventCapacityCheck capOver = nova::spine::EvaluateSpineEventCapacity(66u, 64u);
        CHECK(kUnit, capOver.overflowed && capOver.acceptedCount == 64u && capOver.overflowCount == 2u);
    }

    static UiPresentationBridge bridge;
    bridge.Initialize(7100u, 1u);
    const uint64_t worldKey = 100u;

    // Required SpineActor without adapter MUST reject with MissingDependency; optional degrades cleanly!
    SlotBindingDesc reqSpine = MakeSlot("hero", worldKey, 1u, SlotSourceKind::SpineActor, SlotRenderMode::Isolate,
                                        SlotOwnership::Borrow, PresentationClockDomain::WorldScaled,
                                        Vec2(140.0f, 140.0f), SlotInputMode::Box, true, true);
    Result<DocumentTableIdentity> reqRes =
        bridge.MountDocumentBindingTable(worldKey, 1u, 1u, 1u, 1u, Span<const SlotBindingDesc>(&reqSpine, 1u));
    CHECK(kUnit, reqRes.IsErr() && reqRes.Code() == ErrorCode::MissingDependency);

    SlotBindingDesc optSpine = reqSpine;
    optSpine.required = false;
    Result<DocumentTableIdentity> optRes =
        bridge.MountDocumentBindingTable(worldKey, 1u, 1u, 1u, 1u, Span<const SlotBindingDesc>(&optSpine, 1u));
    CHECK(kUnit, optRes.IsOk());
    CHECK(kUnit, !bridge.IsSlotSourceAvailable(optRes.Value(), 0u));
    CHECK(kUnit, bridge.GetSlotOptionalUnavailableReason(optRes.Value(), 0u) == ErrorCode::MissingDependency);
    CHECK(kUnit, bridge.CloseDocument(optRes.Value()).IsOk());
    // Double-close on stale document identity must fail closed without altering lease counts.
    CHECK(kUnit, bridge.CloseDocument(optRes.Value()).IsErr());
    CHECK(kUnit, bridge.Leases().TotalAll() == 0u);

    // Verify group alpha 0.375 vs 0.4375, world-paused vs UI unscaled, and zero-alpha zero-glow work with Spine OFF.
    CHECK(kUnit, bridge.RegisterSource(MakeTwoPatchSource(
                     worldKey, 10u, SlotSourceKind::Composite, PresentationClockDomain::WorldScaled,
                     Vec2(64.0f, 64.0f), ColorPremulF{0.5f, 0.0f, 0.0f, 0.5f},
                     render::BlendMode2D::PremultipliedAlpha, true, ColorPremulF{0.0f, 0.0f, 0.5f, 0.5f},
                     render::BlendMode2D::PremultipliedAlpha))
                     .IsOk());
    CHECK(kUnit, bridge.RegisterSource(MakeTwoPatchSource(
                     worldKey, 20u, SlotSourceKind::Effect, PresentationClockDomain::UIUnscaled, Vec2(64.0f, 64.0f),
                     ColorPremulF{1.0f, 0.8f, 0.2f, 0.0f}, render::BlendMode2D::Additive, false))
                     .IsOk());

    SlotBindingDesc slots[2] = {
        MakeSlot("iso", worldKey, 10u, SlotSourceKind::Composite, SlotRenderMode::Isolate, SlotOwnership::Borrow,
                 PresentationClockDomain::WorldScaled, Vec2(64.0f, 64.0f), SlotInputMode::Box, true, true),
        MakeSlot("sparks", worldKey, 20u, SlotSourceKind::Effect, SlotRenderMode::Direct, SlotOwnership::Own,
                 PresentationClockDomain::UIUnscaled, Vec2(64.0f, 64.0f), SlotInputMode::None, false, true),
    };
    slots[0].tweenOpacity = 0.5f;
    slots[1].tweenOpacity = 0.0f;

    Result<DocumentTableIdentity> docRes =
        bridge.MountDocumentBindingTable(worldKey, 1u, 1u, 1u, 1u, Span<const SlotBindingDesc>(slots, 2u));
    CHECK(kUnit, docRes.IsOk());
    const uint32_t leasesBeforeFailedMount = bridge.Leases().TotalAll();
    // Rollback/isolation check: mounting a required SpineActor document while docRes is active MUST fail
    // with MissingDependency and preserve active leases & documents untouched.
    Result<DocumentTableIdentity> reqSpineWhileActive =
        bridge.MountDocumentBindingTable(worldKey, 1u, 1u, 3u, 1u, Span<const SlotBindingDesc>(&reqSpine, 1u));
    CHECK(kUnit, reqSpineWhileActive.IsErr() && reqSpineWhileActive.Code() == ErrorCode::MissingDependency);
    CHECK(kUnit, bridge.Leases().TotalAll() == leasesBeforeFailedMount);
    // Out-of-bounds slot index and fabricated async ticket MUST fail closed.
    CHECK(kUnit, bridge.SubmitAsyncTicket(docRes.Value(), 99u, 1u).IsErr());
    CHECK(kUnit, bridge.DeliverAsyncTicketCallback(AsyncSlotTicket{}, 0x1234u).IsErr());

    bridge.AdvanceClocks(1.0 / 60.0, false);
    // Out-of-bounds slot index fails closed with InvalidArgument, and DiscardPreparedFrame recovers cleanly.
    CHECK(kUnit, bridge.PrepareFrame(1u).IsOk());
    SlotRenderGeometryInput g0{};
    g0.slotIndex = 0u;
    g0.contentSizePhysical = Vec2(64.0f, 64.0f);
    g0.visible = true;
    SlotRenderGeometryInput g1 = g0;
    g1.slotIndex = 1u;
    SlotRenderGeometryInput gOob = g0;
    gOob.slotIndex = 99u;
    const Result<void> oobRes = bridge.RenderSlotInPlace(docRes.Value(), gOob);
    CHECK(kUnit, oobRes.IsErr() && oobRes.Code() == ErrorCode::InvalidArgument);
    bridge.DiscardPreparedFrame();

    CHECK(kUnit, bridge.PrepareFrame(1u).IsOk());
    CHECK(kUnit, bridge.RenderSlotInPlace(docRes.Value(), g0).IsOk());
    CHECK(kUnit, bridge.RenderSlotInPlace(docRes.Value(), g1).IsOk());
    CHECK(kUnit, bridge.FinalizeAndPublishFrame(1u).IsOk());

    const ColorPremulF isoPx = bridge.LastCompositedSurface().SamplePixel(8u, 8u);
    CHECK(kUnit, ApproxEq(isoPx.a, 0.375f, 1e-3f) && fabsf(isoPx.a - 0.4375f) > 0.05f);
    CHECK(kUnit, bridge.Diagnostics().suppressedZeroAlphaDraws == 1u);
    CHECK(kUnit, bridge.LastFrameDraws().Size() == 1u);

    // Direct contrast -> 0.4375.
    SlotBindingDesc dirSlot = slots[0];
    dirSlot.renderMode = SlotRenderMode::Direct;
    Result<DocumentTableIdentity> dirDoc =
        bridge.MountDocumentBindingTable(worldKey, 1u, 1u, 2u, 1u, Span<const SlotBindingDesc>(&dirSlot, 1u));
    CHECK(kUnit, dirDoc.IsOk());
    // Pause world -> world source stays at 1 advance, UI source advances to 2!
    bridge.AdvanceClocks(1.0 / 60.0, true);
    CHECK(kUnit, bridge.PrepareFrame(2u).IsOk());
    CHECK(kUnit, bridge.RenderSlotInPlace(dirDoc.Value(), g0).IsOk());
    CHECK(kUnit, bridge.FinalizeAndPublishFrame(2u).IsOk());
    CHECK(kUnit, ApproxEq(bridge.LastCompositedSurface().SamplePixel(8u, 8u).a, 0.4375f, 1e-3f));
    CHECK(kUnit, bridge.GetSourceAdvanceCount(worldKey, 10u) == 1u);
    CHECK(kUnit, bridge.GetSourceAdvanceCount(worldKey, 20u) == 2u);

    CHECK(kUnit, bridge.CloseDocument(docRes.Value(), 2u).IsOk());
    CHECK(kUnit, bridge.CloseDocument(dirDoc.Value(), 2u).IsOk());
    bridge.UnregisterSource(worldKey, 10u);
    bridge.UnregisterSource(worldKey, 20u);
    bridge.CollectCompletedGpuFences(2u);
    CHECK(kUnit, bridge.Leases().TotalAll() == 0u);

    if (g_failures == failBefore) {
        ++g_passedUnits;
        printf("PASS %s spine_enabled=0 iso_alpha=%.4f direct_alpha=0.4375 world_evals=1 ui_evals=2\n", kUnit,
               isoPx.a);
    }
}

void TestDisabledMultiWindow220CycleStress() noexcept {
    const int failBefore = g_failures;
    const char* kUnit = "DIS-02";

    HeapAllocator heap{};
    AllocatorContext alloc = MakeAllocatorContext(heap);
    constexpr uint32_t kCycles = 220u;
    size_t curve[11]{};
    uint32_t staleRejectedTotal = 0u;
    uint32_t firstClickOkTotal = 0u;
    LatencyStats lat{};

    {
        rhi::DeviceDesc ddesc{};
        ddesc.backend = rhi::BackendType::Null;
        Result<Unique<rhi::NullDevice>> devRes = rhi::NullDevice::Create(alloc, ddesc);
        CHECK(kUnit, devRes.IsOk());
        Unique<rhi::NullDevice> device = std::move(devRes.Value());

        {
            render::Graphics2D g2d;
            CHECK(kUnit, g2d.Initialize(alloc, 2048u, 16384u, 32768u).IsOk());

            UiSystem ui;
            UiSystemConfig ucfg{};
            ucfg.allocator = alloc;
            ucfg.device = device.Get();
            ucfg.graphics2D = &g2d;
            ucfg.meshSubmitMode = UiMeshSubmitMode::CpuTransformed;
            CHECK(kUnit, ui.Initialize(ucfg).IsOk());
            CHECK(kUnit, RegisterNovaViewRmlUiElement().IsOk());
            CHECK(kUnit, ui.SetMemoryFile(StringView("e2e.rcss"), StringView(kE2eRcss)).IsOk());

            Result<UiContextHandle> ctxRes = ui.CreateContext(StringView("dis_e2e"), 1280, 720, 1.0f);
            CHECK(kUnit, ctxRes.IsOk());
            const UiContextHandle ctx = ctxRes.Value();

            UiWindowStack stack;
            UiWindowStackConfig scfg{};
            scfg.allocator = alloc;
            scfg.uiSystem = &ui;
            scfg.context = ctx;
            scfg.initialLocaleTag = StringView("zh-CN");
            scfg.initialSurfaceVersion = 1u;
            scfg.initialWorldKey = 100u;
            CHECK(kUnit, stack.Initialize(scfg).IsOk());

            static UiPresentationBridge bridge;
            bridge.Initialize(7200u, 1u);
            const uint64_t worldKey = 100u;

            CHECK(kUnit, bridge.RegisterSource(MakeTwoPatchSource(
                             worldKey, 1u, SlotSourceKind::ColorPatchMatrix, PresentationClockDomain::WorldScaled,
                             Vec2(140.0f, 140.0f), ColorPremulF{0.2f, 0.6f, 0.9f, 1.0f},
                             render::BlendMode2D::PremultipliedAlpha, false))
                             .IsOk());
            CHECK(kUnit, bridge.RegisterSource(MakeTwoPatchSource(
                             worldKey, 2u, SlotSourceKind::Effect, PresentationClockDomain::UIUnscaled, Vec2(140.0f, 140.0f),
                             ColorPremulF{1.0f, 0.7f, 0.1f, 0.0f}, render::BlendMode2D::Additive, false))
                             .IsOk());

            SlotBindingDesc hudSlots[2] = {
                MakeSlot("hero", worldKey, 1u, SlotSourceKind::ColorPatchMatrix, SlotRenderMode::Isolate,
                         SlotOwnership::Borrow, PresentationClockDomain::WorldScaled, Vec2(140.0f, 140.0f),
                         SlotInputMode::Box, true, true),
                MakeSlot("sparks", worldKey, 2u, SlotSourceKind::Effect, SlotRenderMode::Direct, SlotOwnership::Own,
                         PresentationClockDomain::UIUnscaled, Vec2(140.0f, 140.0f), SlotInputMode::None, false, true),
            };
            Result<DocumentTableIdentity> hudDocRes = bridge.MountDocumentBindingTable(
                worldKey, ctx.slot, ctx.generation, 1u, 1u, Span<const SlotBindingDesc>(hudSlots, 2u));
            CHECK(kUnit, hudDocRes.IsOk());
            const DocumentTableIdentity hudDoc = hudDocRes.Value();

            UiWindowDesc hudWin{};
            hudWin.windowId = StringView("hud_win");
            hudWin.mode = UiWindowMode::Overlay;
            hudWin.rmlContent = StringView(kHudRml);
            hudWin.isInlineRml = true;
            hudWin.isHudLayer = true;
            CHECK(kUnit, stack.PushWindow(hudWin).IsOk());

            // Measure CJK text intact in disabled mode.
            Result<UiTextMetrics> cjk = ui.MeasureText(StringView("\xE8\xA7\x92\xE8\x89\xB2\xE9\xA2\x84\xE8\xA7\x88"), 16);
            CHECK(kUnit, cjk.IsOk() && cjk.Value().cjkCount == 4u && cjk.Value().widthPx > 0);

            Array<char> dynText(alloc);
            Array<char> popupRml(alloc);
            Array<uint64_t> cycleNs(alloc);
            CHECK(kUnit, cycleNs.Reserve(kCycles));

            struct ViewportMode {
                int32_t w;
                int32_t h;
                float dpr;
            };
            const ViewportMode vpModes[4] = {
                {1280, 720, 1.0f},
                {1920, 1080, 1.5f},
                {800, 600, 1.0f},
                {1440, 900, 2.0f},
            };

            uint64_t surfaceRev = 1u;

            for (uint32_t c = 0u; c < kCycles; ++c) {
                const uint64_t t0 = NowNs();

                // Resize every 4th cycle to exercise layout/DPR churn.
                const ViewportMode& vp = vpModes[c % 4u];
                if ((c % 4u) == 0u || (c % 4u) == 1u) {
                    CHECK(kUnit, ui.ResizeContext(ctx, vp.w, vp.h, vp.dpr).IsOk());
                    ++surfaceRev;
                    stack.OnSurfaceChanged(surfaceRev);
                }

                // Dynamic small/large/oversize CJK text update in HUD.
                const uint32_t segs = (c % 3u == 0u) ? 2u : ((c % 3u == 1u) ? 16u : 48u);
                CHECK(kUnit, BuildDynamicText(dynText, segs, 1000u + c) && dynText.Size() > 0u);
                CHECK(kUnit, stack.SetWindowElementText(StringView("hud_win"), StringView("dyn_lbl"),
                                                        StringView(dynText.Data(), dynText.Size() - 1u))
                                 .IsOk());

                // Register popup Own source & mount popup window with SAME view-key="hero"!
                const uint64_t popupSrcId = 1000u + c;
                CHECK(kUnit, bridge.RegisterSource(MakeTwoPatchSource(
                                 worldKey, popupSrcId, SlotSourceKind::ColorPatchMatrix, PresentationClockDomain::UIUnscaled,
                                 Vec2(120.0f, 120.0f), ColorPremulF{0.7f, 0.3f, 0.2f, 1.0f},
                                 render::BlendMode2D::PremultipliedAlpha, false))
                                 .IsOk());
                SlotBindingDesc popSlot = MakeSlot("hero", worldKey, popupSrcId, SlotSourceKind::ColorPatchMatrix,
                                                   SlotRenderMode::Isolate, SlotOwnership::Own,
                                                   PresentationClockDomain::UIUnscaled, Vec2(120.0f, 120.0f),
                                                   SlotInputMode::Box, true, true);
                Result<DocumentTableIdentity> popDocRes = bridge.MountDocumentBindingTable(
                    worldKey, ctx.slot, ctx.generation, 2u, surfaceRev, Span<const SlotBindingDesc>(&popSlot, 1u));
                CHECK(kUnit, popDocRes.IsOk());
                const DocumentTableIdentity popDoc = popDocRes.Value();

                CHECK(kUnit, BuildPopupRml(popupRml, 24u, c) && popupRml.Size() > 0u);
                UiWindowDesc popWin{};
                popWin.windowId = StringView("popup_win");
                popWin.mode = UiWindowMode::Overlay;
                popWin.rmlContent = StringView(popupRml.Data(), popupRml.Size() - 1u);
                popWin.isInlineRml = true;
                CHECK(kUnit, stack.PushWindow(popWin).IsOk());

                // Render both windows together via WindowDocumentBinding (same view-key="hero" isolated per window!).
                bridge.AdvanceClocks(1.0 / 60.0, false);
                CHECK(kUnit, bridge.PrepareFrame(surfaceRev).IsOk());
                ui.BeginFrame();
                g2d.BeginFrame();
                CHECK(kUnit, stack.Update(1.0 / 60.0).IsOk());
                ResetNovaViewRenderTrace();
                {
                    const WindowDocumentBinding bindings[2] = {
                        {StringView("hud_win"), hudDoc},
                        {StringView("popup_win"), popDoc},
                    };
                    ScopedRmlUiPresentationRenderFrame scope(&bridge, Span<const WindowDocumentBinding>(bindings, 2u), &g2d,
                                                             vp.dpr);
                    CHECK(kUnit, stack.Render(&g2d).IsOk());
                }
                const RmlUiNovaViewRenderTrace tr = GetLastNovaViewRenderTrace();
                CHECK(kUnit, tr.onRenderCallbacks == 3u && tr.pointerEventsMismatchCount == 0u);
                const uint64_t fence = static_cast<uint64_t>(c) + 1u;
                CHECK(kUnit, bridge.FinalizeAndPublishFrame(fence).IsOk());
                ui.NotifyFrameSubmitted({});

                // Submit async ticket on popup, verify first click works immediately after reopen, then close & reject stale!
                Result<AsyncSlotTicket> ticketRes = bridge.SubmitAsyncTicket(popDoc, 0u, c + 1u);
                CHECK(kUnit, ticketRes.IsOk());

                if ((c % 20u) == 0u) {
                    Result<UiRectI> btnRect = stack.GetWindowElementRect(StringView("popup_win"), StringView("reopen_btn"));
                    CHECK(kUnit, btnRect.IsOk() && btnRect.Value().width > 0 && btnRect.Value().height > 0);
                    if (btnRect.IsOk()) {
                        const int32_t cx = btnRect.Value().x + btnRect.Value().width / 2;
                        const int32_t cy = btnRect.Value().y + btnRect.Value().height / 2;
                        Result<UiInputRouteResult> clickRes = stack.ProcessPointerClick(cx, cy, static_cast<uint64_t>(c) + 1u);
                        CHECK(kUnit, clickRes.IsOk() && clickRes.Value().triggeredClick &&
                                         clickRes.Value().hitWindowId.View() == StringView("popup_win") &&
                                         clickRes.Value().hitElementId.View() == StringView("reopen_btn"));
                        if (clickRes.IsOk() && clickRes.Value().triggeredClick && firstClickOkTotal < UINT32_MAX) {
                            ++firstClickOkTotal;
                        }
                    }
                }

                // Close popup window -> deliver stale ticket -> MUST reject with StaleLease!
                CHECK(kUnit, stack.CloseWindow(StringView("popup_win")).IsOk());
                CHECK(kUnit, bridge.CloseDocument(popDoc, fence).IsOk());
                CHECK(kUnit, !bridge.IsSourceAlive(worldKey, popupSrcId));
                bridge.UnregisterSource(worldKey, popupSrcId);
                Result<void> staleRes = bridge.DeliverAsyncTicketCallback(ticketRes.Value(), 0xBADu);
                CHECK(kUnit, staleRes.IsErr() && staleRes.Code() == ErrorCode::StaleLease);
                if (staleRes.IsErr() && staleRes.Code() == ErrorCode::StaleLease && staleRejectedTotal < UINT32_MAX) {
                    ++staleRejectedTotal;
                }
                if ((c % 20u) == 0u) {
                    Result<void> staleDup = bridge.DeliverAsyncTicketCallback(ticketRes.Value(), 0xBAD2u);
                    CHECK(kUnit, staleDup.IsErr() && staleDup.Code() == ErrorCode::StaleLease);
                }

                // Render post-close cleanup frame & collect GPU fence.
                ui.BeginFrame();
                g2d.BeginFrame();
                CHECK(kUnit, stack.Update(0.0).IsOk());
                CHECK(kUnit, stack.Render(&g2d).IsOk());
                ui.NotifyFrameSubmitted({});
                bridge.CollectCompletedGpuFences(fence);

                const uint64_t t1 = NowNs();
                CHECK(kUnit, cycleNs.TryPushBack(t1 >= t0 ? (t1 - t0) : 0u));
                if ((c + 1u) % 20u == 0u) {
                    curve[(c + 1u) / 20u - 1u] = heap.ActiveBytes();
                }
            }

            lat = ComputeLatencyStats(cycleNs);
            CHECK(kUnit, staleRejectedTotal == kCycles);
            CHECK(kUnit, firstClickOkTotal == (kCycles / 20u));
            CHECK(kUnit, ui.GetRenderStats().submissionRejections == 0u);
            CHECK(kUnit, curve[10] <= curve[1] + 262144u);

            // Close HUD & verify baseline return + zero native leaks.
            CHECK(kUnit, stack.CloseWindow(StringView("hud_win")).IsOk());
            CHECK(kUnit, bridge.CloseDocument(hudDoc, kCycles + 10u).IsOk());
            bridge.UnregisterSource(worldKey, 1u);
            bridge.UnregisterSource(worldKey, 2u);
            bridge.CollectCompletedGpuFences(kCycles + 10u);
            CHECK(kUnit, bridge.Leases().TotalAll() == 0u);

            ui.BeginFrame();
            g2d.BeginFrame();
            CHECK(kUnit, stack.Update(0.0).IsOk());
            CHECK(kUnit, stack.Render(&g2d).IsOk());
            ui.NotifyFrameSubmitted({});
            CHECK(kUnit, ui.GetRenderStats().activeGeometries == 0u);

            UnregisterNovaViewRmlUiElementScope();
            stack.Shutdown();
            ui.Shutdown();
        }
        CHECK(kUnit, device->Stats().liveResources == 0u);
    }

    CHECK(kUnit, heap.ActiveBytes() == 0u && heap.ActiveCount() == 0u && heap.InvalidDeallocationCount() == 0u);

    if (g_failures == failBefore) {
        ++g_passedUnits;
        printf("PASS %s cycles=%u stale_rejected=%u first_click_ok=%u c40=%zu c220=%zu p50Ns=%llu p95Ns=%llu "
               "p99Ns=%llu maxNs=%llu leaks=0\n",
               kUnit, kCycles, staleRejectedTotal, firstClickOkTotal, curve[1], curve[10],
               static_cast<unsigned long long>(lat.p50Ns), static_cast<unsigned long long>(lat.p95Ns),
               static_cast<unsigned long long>(lat.p99Ns), static_cast<unsigned long long>(lat.maxNs));
        printf("DIS_CURVE");
        for (uint32_t i = 0u; i < 11u; ++i) {
            printf(" c%u=%zu", (i + 1u) * 20u, curve[i]);
        }
        printf("\n");
    }
}

} // namespace

int main() {
    TestDisabledGateAndFallback();
    TestDisabledMultiWindow220CycleStress();
    printf("NOVA_SPINE_UI_DISABLED_E2E passed_units=%d/2 checks=%d failures=%d\n", g_passedUnits, g_checks, g_failures);
    return (g_failures == 0 && g_passedUnits == 2) ? 0 : 1;
}
