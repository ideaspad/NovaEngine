#include <limits.h>
#include <math.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <utility>

#include "backends/null/null_device.hpp"
#include "localization.hpp"
#include "memory/allocator.hpp"
#include "renderer2d.hpp"
#include "text/utf8.hpp"
#include "ui.hpp"
#include "../font_runs/synthetic_run_host.hpp"

namespace {

using namespace nova;
using namespace nova::ui;
using namespace nova::i18n;

uint64_t g_checks = 0u;
uint64_t g_failures = 0u;
uint64_t g_totalAllocs = 0u;
uint64_t g_totalDeallocs = 0u;
uint64_t g_totalLeaks = 0u;
int g_passedSuites = 0;

void CheckCond(bool cond, const char* suite, const char* expr, int line) noexcept {
    ++g_checks;
    if (!cond) {
        printf("FAIL [%s] line %d: %s\n", suite, line, expr);
        ++g_failures;
    }
}

#define CHECK(suite, expr) CheckCond(static_cast<bool>(expr), (suite), #expr, __LINE__)

constexpr uint64_t kFnvOffset = UINT64_C(0xCBF29CE484222325);
constexpr uint64_t kFnvPrime = UINT64_C(0x100000001B3);

[[nodiscard]] uint64_t FoldBytes(uint64_t hash, const void* data, size_t size) noexcept {
    const uint8_t* p = static_cast<const uint8_t*>(data);
    for (size_t i = 0; i < size; ++i) {
        hash ^= static_cast<uint64_t>(p[i]);
        hash *= kFnvPrime;
    }
    return hash;
}

[[nodiscard]] uint64_t FoldU64(uint64_t hash, uint64_t value) noexcept {
    uint8_t le[8]{};
    for (int i = 0; i < 8; ++i) {
        le[i] = static_cast<uint8_t>((value >> (i * 8)) & 0xFFu);
    }
    return FoldBytes(hash, le, sizeof(le));
}

[[nodiscard]] uint64_t FoldI64(uint64_t hash, int64_t value) noexcept {
    return FoldU64(hash, static_cast<uint64_t>(value));
}

[[nodiscard]] uint64_t FoldStr(uint64_t hash, StringView sv) noexcept {
    hash = FoldU64(hash, static_cast<uint64_t>(sv.Size()));
    if (sv.Data() != nullptr && sv.Size() > 0u) {
        hash = FoldBytes(hash, sv.Data(), sv.Size());
    }
    return hash;
}

[[nodiscard]] uint64_t FoldRect(uint64_t hash, const UiRectI& r) noexcept {
    hash = FoldI64(hash, r.x);
    hash = FoldI64(hash, r.y);
    hash = FoldI64(hash, r.width);
    hash = FoldI64(hash, r.height);
    return hash;
}

struct XorShift64 {
    uint64_t state = UINT64_C(0x2026121555494C59);

    [[nodiscard]] uint64_t Next() noexcept {
        uint64_t x = state;
        x ^= x >> 12u;
        x ^= x << 25u;
        x ^= x >> 27u;
        state = x;
        return x * UINT64_C(0x2545F4914F6CDD1D);
    }

    [[nodiscard]] uint32_t Range(uint32_t bound) noexcept {
        return bound > 0u ? static_cast<uint32_t>(Next() % static_cast<uint64_t>(bound)) : 0u;
    }
};

struct RhiFixture {
    AllocatorContext allocator{};
    Unique<rhi::NullDevice> device;
    render::Graphics2D g2d;

    [[nodiscard]] bool Init(AllocatorContext alloc) noexcept {
        allocator = alloc;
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

void VerifyZeroLeaks(const char* suite, const HeapAllocator& heap) noexcept {
    const uint64_t activeCount = heap.ActiveCount();
    const uint64_t activeBytes = heap.ActiveBytes();
    const uint64_t crossCtx = heap.CrossContextDeallocationCount();
    const uint64_t invalidDealloc = heap.InvalidDeallocationCount();
    const uint64_t allocs = heap.TotalAllocationCount();
    const uint64_t deallocs = heap.TotalDeallocationCount();

    g_totalAllocs += allocs;
    g_totalDeallocs += deallocs;
    g_totalLeaks += activeCount;

    CHECK(suite, activeCount == 0u);
    CHECK(suite, activeBytes == 0u);
    CHECK(suite, crossCtx == 0u);
    CHECK(suite, invalidDealloc == 0u);
    CHECK(suite, allocs == deallocs);
}

bool VerifyTofuSlotIntact(const DynamicGlyphAtlas& atlas) noexcept {
    const Span<const uint8_t> page0 = atlas.PagePixelsR8(0u);
    const GlyphAtlasStats& st = atlas.Stats();
    if (page0.Size() < static_cast<size_t>(st.pageWidth) * static_cast<size_t>(st.pageHeight)) {
        return false;
    }
    const uint32_t pad = st.paddingPx;
    constexpr uint32_t kTofuW = 14u;
    constexpr uint32_t kTofuH = 14u;
    for (uint32_t py = 0u; py < kTofuH; ++py) {
        for (uint32_t px = 0u; px < kTofuW; ++px) {
            const bool border = (px == 0u || py == 0u || px == kTofuW - 1u || py == kTofuH - 1u);
            const bool diag = (px == py || px == (kTofuW - 1u - py));
            const uint8_t expected = (border || diag) ? 255u : 0u;
            const size_t idx =
                static_cast<size_t>(pad + py) * static_cast<size_t>(st.pageWidth) + static_cast<size_t>(pad + px);
            if (page0[idx] != expected) {
                return false;
            }
        }
    }
    return true;
}

uint64_t HashTofuSlot(const DynamicGlyphAtlas& atlas) noexcept {
    const Span<const uint8_t> page0 = atlas.PagePixelsR8(0u);
    const GlyphAtlasStats& st = atlas.Stats();
    uint64_t h = kFnvOffset;
    const uint32_t pad = st.paddingPx;
    for (uint32_t py = 0u; py < 14u; ++py) {
        const size_t rowOff =
            static_cast<size_t>(pad + py) * static_cast<size_t>(st.pageWidth) + static_cast<size_t>(pad);
        if (rowOff + 14u <= page0.Size()) {
            h = FoldBytes(h, page0.Data() + rowOff, 14u);
        }
    }
    return h;
}

bool CheckAtlasAccountingInvariant(const GlyphAtlasStats& st) noexcept {
    return st.activePageCount <= st.maxPages &&
           st.placeholderFallbackCount == (st.missingCodepointCount + st.hostRasterizeFailureCount + st.atlasFullCount);
}

static const char* kBaseRcss =
    "body { font-family: NovaCJK; font-size: 20px; width: 100%; height: 100%; }\n"
    ".box { display: block; width: 320px; height: 220px; padding: 8px; background-color: #182030; }\n"
    "button { display: block; width: 140px; height: 44px; background-color: #2f5e8e; color: #ffffff; }\n";

// ============================================================================
// Suite 1: MODEL_BINDING_HARDEN
// Capacity boundaries, duplicate/type/missing rejections, 127B text truncation,
// typed action arg marshaling, same-step dedup, partial FIFO drain, batching.
// ============================================================================
uint64_t RunSuiteModelBindingHarden() noexcept {
    const char* kSuite = "MODEL_BINDING_HARDEN";
    const uint64_t failBefore = g_failures;
    const uint64_t checksBefore = g_checks;
    uint64_t fp = kFnvOffset;

    HeapAllocator heap;
    {
        RhiFixture fx;
        CHECK(kSuite, fx.Init(heap.Context()));

        UiSystem ui;
        UiSystemConfig cfg{};
        cfg.allocator = fx.allocator;
        cfg.device = fx.device.Get();
        cfg.graphics2D = &fx.g2d;
        CHECK(kSuite, ui.Initialize(cfg).IsOk());
        CHECK(kSuite, ui.SetMemoryFile(StringView("base.rcss"), StringView(kBaseRcss)).IsOk());

        // Invalid context creation boundaries
        CHECK(kSuite, ui.CreateContext(StringView(""), 800, 600, 1.0f).Code() == ErrorCode::InvalidArgument);
        CHECK(kSuite, ui.CreateContext(StringView("bad_w"), 0, 600, 1.0f).Code() == ErrorCode::InvalidArgument);
        CHECK(kSuite, ui.CreateContext(StringView("bad_h"), 800, -1, 1.0f).Code() == ErrorCode::InvalidArgument);
        CHECK(kSuite, ui.CreateContext(StringView("bad_dpr"), 800, 600, 0.0f).Code() == ErrorCode::InvalidArgument);

        const UiContextHandle ctx = ui.CreateContext(StringView("m_ctx"), 800, 600, 1.0f).Value();
        CHECK(kSuite, ui.CreateContext(StringView("m_ctx"), 800, 600, 1.0f).Code() == ErrorCode::AlreadyExists);

        // Model capacity boundary: 8 models max, empty/duplicate rejected.
        CHECK(kSuite, ui.CreateDataModel(ctx, StringView("")).Code() == ErrorCode::InvalidArgument);
        CHECK(kSuite, ui.CreateDataModel(ctx, StringView("primary")).IsOk());
        CHECK(kSuite, ui.CreateDataModel(ctx, StringView("primary")).Code() == ErrorCode::AlreadyExists);
        for (int i = 1; i < 8; ++i) {
            char name[32]{};
            snprintf(name, sizeof(name), "extra_%d", i);
            CHECK(kSuite, ui.CreateDataModel(ctx, StringView(name)).IsOk());
        }
        CHECK(kSuite, ui.CreateDataModel(ctx, StringView("overflow_9")).Code() == ErrorCode::OutOfCapacity);

        // Field registration: 32 fields max, empty/duplicate rejected across types.
        CHECK(kSuite, ui.RegisterFieldInt32(ctx, StringView("primary"), StringView(""), 0).Code() ==
                          ErrorCode::AlreadyExists);
        CHECK(kSuite, ui.RegisterFieldInt32(ctx, StringView("missing_model"), StringView("a"), 0).Code() ==
                          ErrorCode::NotFound);
        CHECK(kSuite, ui.RegisterFieldInt32(ctx, StringView("primary"), StringView("i_val"), INT32_MIN).IsOk());
        CHECK(kSuite, ui.RegisterFieldFloat32(ctx, StringView("primary"), StringView("f_val"), -99.25f).IsOk());
        CHECK(kSuite, ui.RegisterFieldBool(ctx, StringView("primary"), StringView("b_val"), true).IsOk());
        CHECK(kSuite,
              ui.RegisterFieldText(ctx, StringView("primary"), StringView("t_val"), StringView("init")).IsOk());

        // Cross-type duplicate field names MUST be rejected!
        CHECK(kSuite, ui.RegisterFieldFloat32(ctx, StringView("primary"), StringView("i_val"), 1.0f).Code() ==
                          ErrorCode::AlreadyExists);
        CHECK(kSuite, ui.RegisterFieldBool(ctx, StringView("primary"), StringView("f_val"), false).Code() ==
                          ErrorCode::AlreadyExists);
        CHECK(kSuite, ui.RegisterFieldText(ctx, StringView("primary"), StringView("b_val"), StringView("x")).Code() ==
                          ErrorCode::AlreadyExists);
        CHECK(kSuite, ui.RegisterFieldInt32(ctx, StringView("primary"), StringView("t_val"), 1).Code() ==
                          ErrorCode::AlreadyExists);

        // The dynamic model accepts fields beyond the old 32-field limit.
        for (int i = 4; i < 512; ++i) {
            char fname[32]{};
            snprintf(fname, sizeof(fname), "pad_%d", i);
            CHECK(kSuite, ui.RegisterFieldInt32(ctx, StringView("primary"), StringView(fname), i).IsOk());
        }
        CHECK(kSuite, ui.RegisterFieldInt32(ctx, StringView("primary"), StringView("pad_512"), 512).Code() ==
                          ErrorCode::OutOfCapacity);

        // Action callback capacity boundary: 16 max, 17th rejected.
        CHECK(kSuite, ui.BindActionCallback(ctx, StringView("primary"), StringView(""), 1u).Code() ==
                          ErrorCode::InvalidArgument);
        CHECK(kSuite, ui.BindActionCallback(ctx, StringView("primary"), StringView("act_int"), 10u).IsOk());
        CHECK(kSuite, ui.BindActionCallback(ctx, StringView("primary"), StringView("act_flt"), 11u).IsOk());
        CHECK(kSuite, ui.BindActionCallback(ctx, StringView("primary"), StringView("act_bool"), 12u).IsOk());
        CHECK(kSuite, ui.BindActionCallback(ctx, StringView("primary"), StringView("act_txt"), 13u).IsOk());
        CHECK(kSuite, ui.BindActionCallback(ctx, StringView("primary"), StringView("act_none"), 14u).IsOk());
        for (uint32_t i = 5u; i < 16u; ++i) {
            char cname[32]{};
            snprintf(cname, sizeof(cname), "act_extra_%u", static_cast<unsigned>(i));
            CHECK(kSuite, ui.BindActionCallback(ctx, StringView("primary"), StringView(cname), 100u + i).IsOk());
        }
        CHECK(kSuite, ui.BindActionCallback(ctx, StringView("primary"), StringView("act_overflow"), 999u).Code() ==
                          ErrorCode::InvalidArgument);

        const char* rml =
            "<rml><head><link type=\"text/rcss\" href=\"base.rcss\"/></head>"
            "<body data-model=\"primary\">"
            "<div id=\"out_i\">{{ i_val }}</div>"
            "<div id=\"out_t\">{{ t_val }}</div>"
            "<div id=\"out_b\" data-if=\"b_val\">VISIBLE</div>"
            "<button id=\"btn_int_a\" style=\"position:absolute;left:10px;top:100px;\" "
            "data-event-click=\"act_int(-7)\">A</button>"
            "<button id=\"btn_int_b\" style=\"position:absolute;left:170px;top:100px;\" "
            "data-event-click=\"act_int(42)\">B</button>"
            "<button id=\"btn_flt\" style=\"position:absolute;left:330px;top:100px;\" "
            "data-event-click=\"act_flt(3.5)\">F</button>"
            "<button id=\"btn_bool\" style=\"position:absolute;left:10px;top:160px;\" "
            "data-event-click=\"act_bool(true)\">Bool</button>"
            "<button id=\"btn_txt\" style=\"position:absolute;left:170px;top:160px;\" "
            "data-event-click=\"act_txt('nova_ok')\">Txt</button>"
            "<button id=\"btn_none\" style=\"position:absolute;left:330px;top:160px;\" "
            "data-event-click=\"act_none()\">None</button>"
            "</body></rml>";

        const UiDocumentHandle doc = ui.LoadDocumentFromMemory(ctx, StringView(rml), StringView("m_harden.rml")).Value();
        CHECK(kSuite, ui.UpdateContext(ctx).IsOk());

        // Type-mismatch setters MUST fail AND leave existing DOM values untouched!
        CHECK(kSuite, ui.SetFieldFloat32(ctx, StringView("primary"), StringView("i_val"), 1.5f).Code() ==
                          ErrorCode::InvalidArgument);
        CHECK(kSuite, ui.SetFieldBool(ctx, StringView("primary"), StringView("f_val"), true).Code() ==
                          ErrorCode::InvalidArgument);
        CHECK(kSuite, ui.SetFieldText(ctx, StringView("primary"), StringView("b_val"), StringView("no")).Code() ==
                          ErrorCode::InvalidArgument);
        CHECK(kSuite, ui.SetFieldInt32(ctx, StringView("primary"), StringView("t_val"), 99).Code() ==
                          ErrorCode::InvalidArgument);
        CHECK(kSuite, ui.SetFieldText(ctx, StringView("primary"), StringView("nonexistent"), StringView("x")).Code() ==
                          ErrorCode::NotFound);

        // Heap-managed String model text (WP-08): 220-byte text is preserved completely without 127-byte truncation!
        char longBuf[221]{};
        for (int i = 0; i < 220; ++i) {
            longBuf[i] = static_cast<char>('A' + (i % 26));
        }
        longBuf[220] = '\0';

        // Batched mutation storm in single frame: 32 field updates + resize + text truncation -> <=1 relayout!
        const UiContextStats stBefore = ui.GetContextStats(ctx);
        CHECK(kSuite, ui.ResizeContext(ctx, 900, 640, 1.0f).IsOk());
        CHECK(kSuite, ui.SetFieldInt32(ctx, StringView("primary"), StringView("i_val"), INT32_MAX).IsOk());
        CHECK(kSuite, ui.SetFieldFloat32(ctx, StringView("primary"), StringView("f_val"), 12345.5f).IsOk());
        CHECK(kSuite, ui.SetFieldBool(ctx, StringView("primary"), StringView("b_val"), false).IsOk());
        CHECK(kSuite, ui.SetFieldText(ctx, StringView("primary"), StringView("t_val"), StringView(longBuf, 220u)).IsOk());
        for (int i = 4; i < 32; ++i) {
            char fname[32]{};
            snprintf(fname, sizeof(fname), "pad_%d", i);
            CHECK(kSuite, ui.SetFieldInt32(ctx, StringView("primary"), StringView(fname), i * 10).IsOk());
        }
        CHECK(kSuite, ui.GetContextStats(ctx).layoutCount == stBefore.layoutCount);
        CHECK(kSuite, ui.UpdateContext(ctx).IsOk());
        const UiContextStats stAfter = ui.GetContextStats(ctx);
        CHECK(kSuite, stAfter.updatePassCount == stBefore.updatePassCount + 1u);
        CHECK(kSuite, (stAfter.layoutCount - stBefore.layoutCount) <= 1u);

        UiDomSnapshot snap{};
        CHECK(kSuite, ui.CaptureDomSnapshot(ctx, doc, fx.allocator, snap).IsOk());
        const UiDomNodeSnapshot* outI = snap.FindById(StringView("out_i"));
        const UiDomNodeSnapshot* outT = snap.FindById(StringView("out_t"));
        const UiDomNodeSnapshot* outB = snap.FindById(StringView("out_b"));
        CHECK(kSuite, outI != nullptr && outI->text.Equals(StringView("2147483647")));
        CHECK(kSuite, outT != nullptr && outT->text.length == 220u &&
                          outT->text.Equals(StringView(longBuf, 220u)));
        CHECK(kSuite, outB == nullptr || !outB->visible);
        fp = FoldStr(fp, outI != nullptr ? outI->text.View() : StringView());
        fp = FoldStr(fp, outT != nullptr ? outT->text.View() : StringView());

        // Action marshaling + same-step dedup vs distinct sourceElementId + partial FIFO drain!
        const UiDomNodeSnapshot* bIntA = snap.FindById(StringView("btn_int_a"));
        const UiDomNodeSnapshot* bIntB = snap.FindById(StringView("btn_int_b"));
        const UiDomNodeSnapshot* bFlt = snap.FindById(StringView("btn_flt"));
        const UiDomNodeSnapshot* bBool = snap.FindById(StringView("btn_bool"));
        const UiDomNodeSnapshot* bTxt = snap.FindById(StringView("btn_txt"));
        const UiDomNodeSnapshot* bNone = snap.FindById(StringView("btn_none"));
        CHECK(kSuite, bIntA && bIntB && bFlt && bBool && bTxt && bNone);

        CHECK(kSuite, ui.SetDispatchContext(ctx, UINT64_C(0xCAFE01), 50u, UINT64_C(8888)).IsOk());
        CHECK(kSuite, ui.BeginStep(ctx, 50u).IsOk());

        // Click btn_int_a THREE times in step 50 -> 1 delivered, 2 dropped.
        CHECK(kSuite, ui.ProcessPointerClick(ctx, bIntA->hitRect.CenterX(), bIntA->hitRect.CenterY(), 1u).Value());
        CHECK(kSuite, ui.ProcessPointerClick(ctx, bIntA->hitRect.CenterX(), bIntA->hitRect.CenterY(), 2u).Value());
        CHECK(kSuite, ui.ProcessPointerClick(ctx, bIntA->hitRect.CenterX(), bIntA->hitRect.CenterY(), 3u).Value());
        // Click btn_int_b (same actionId=10, DIFFERENT sourceElementId) -> MUST NOT be deduplicated!
        CHECK(kSuite, ui.ProcessPointerClick(ctx, bIntB->hitRect.CenterX(), bIntB->hitRect.CenterY(), 4u).Value());
        // Click float, bool, text, none actions in same step -> all distinct!
        CHECK(kSuite, ui.ProcessPointerClick(ctx, bFlt->hitRect.CenterX(), bFlt->hitRect.CenterY(), 5u).Value());
        CHECK(kSuite, ui.ProcessPointerClick(ctx, bBool->hitRect.CenterX(), bBool->hitRect.CenterY(), 6u).Value());
        CHECK(kSuite, ui.ProcessPointerClick(ctx, bTxt->hitRect.CenterX(), bTxt->hitRect.CenterY(), 7u).Value());
        CHECK(kSuite, ui.ProcessPointerClick(ctx, bNone->hitRect.CenterX(), bNone->hitRect.CenterY(), 8u).Value());

        CHECK(kSuite, ui.GetContextStats(ctx).duplicateActionEventsDropped == 2u);
        CHECK(kSuite, ui.PendingActionEvents(ctx).Size() == 6u);

        // Partial FIFO drain: drain 2, verify remaining 4, drain 4, verify 0.
        UiActionEvent batch1[2]{};
        CHECK(kSuite, ui.DrainActionEvents(ctx, Span<UiActionEvent>(batch1, 2u)) == 2u);
        CHECK(kSuite, batch1[0].actionId == 10u && batch1[0].arg.type == UiActionArgType::Int64 &&
                          batch1[0].arg.intValue == -7 && batch1[0].sourceElementId.Equals(StringView("btn_int_a")));
        CHECK(kSuite, batch1[1].actionId == 10u && batch1[1].arg.type == UiActionArgType::Int64 &&
                          batch1[1].arg.intValue == 42 && batch1[1].sourceElementId.Equals(StringView("btn_int_b")));
        CHECK(kSuite, ui.PendingActionEvents(ctx).Size() == 4u);

        UiActionEvent batch2[8]{};
        CHECK(kSuite, ui.DrainActionEvents(ctx, Span<UiActionEvent>(batch2, 8u)) == 4u);
        CHECK(kSuite, batch2[0].actionId == 11u && batch2[0].arg.type == UiActionArgType::Float64 &&
                          fabs(batch2[0].arg.floatValue - 3.5) < 1e-6);
        CHECK(kSuite, batch2[1].actionId == 12u && batch2[1].arg.type == UiActionArgType::Bool &&
                          batch2[1].arg.boolValue == true);
        CHECK(kSuite, batch2[2].actionId == 13u && batch2[2].arg.type == UiActionArgType::Text &&
                          batch2[2].arg.textValue.Equals(StringView("nova_ok")));
        CHECK(kSuite, batch2[3].actionId == 14u && batch2[3].arg.type == UiActionArgType::None);
        CHECK(kSuite, ui.DrainActionEvents(ctx, Span<UiActionEvent>(batch2, 8u)) == 0u);

        for (int i = 0; i < 2; ++i) {
            fp = FoldU64(fp, batch1[i].actionId);
            fp = FoldI64(fp, batch1[i].arg.intValue);
        }
        for (int i = 0; i < 4; ++i) {
            fp = FoldU64(fp, batch2[i].actionId);
            fp = FoldU64(fp, static_cast<uint64_t>(batch2[i].arg.type));
        }

        // Destroy context -> stale mutations rejected cleanly with InvalidHandle.
        CHECK(kSuite, ui.DestroyContext(ctx).IsOk());
        CHECK(kSuite, ui.SetFieldInt32(ctx, StringView("primary"), StringView("i_val"), 1).Code() ==
                          ErrorCode::InvalidHandle);
        CHECK(kSuite, ui.SetFieldText(ctx, StringView("primary"), StringView("t_val"), StringView("z")).Code() ==
                          ErrorCode::InvalidHandle);

        ui.Shutdown();
    }

    VerifyZeroLeaks(kSuite, heap);
    if (g_failures == failBefore) {
        ++g_passedSuites;
        printf("PASS %s checks=%llu leaks=0 fp=%016llx\n", kSuite,
               static_cast<unsigned long long>(g_checks - checksBefore), static_cast<unsigned long long>(fp));
    }
    return fp;
}

// ============================================================================
// Suite 2: ELEMENT_HANDLE_LIFECYCLE
// Generational handle invalidation on reload/close, slot reuse, pre-layout gate,
// malformed inline/linked RCSS rejection preserving live DOM & IME/focus state.
// ============================================================================
uint64_t RunSuiteElementHandleLifecycle() noexcept {
    const char* kSuite = "ELEMENT_HANDLE_LIFECYCLE";
    const uint64_t failBefore = g_failures;
    const uint64_t checksBefore = g_checks;
    uint64_t fp = kFnvOffset;

    HeapAllocator heap;
    {
        RhiFixture fx;
        CHECK(kSuite, fx.Init(heap.Context()));

        UiSystem ui;
        UiSystemConfig cfg{};
        cfg.allocator = fx.allocator;
        cfg.device = fx.device.Get();
        cfg.graphics2D = &fx.g2d;
        CHECK(kSuite, ui.Initialize(cfg).IsOk());
        CHECK(kSuite, ui.SetMemoryFile(StringView("base.rcss"), StringView(kBaseRcss)).IsOk());

        const UiContextHandle ctx = ui.CreateContext(StringView("eh_ctx"), 800, 600, 1.0f).Value();

        const char* docV1 =
            "<rml><head><link type=\"text/rcss\" href=\"base.rcss\"/></head>"
            "<body><div id=\"lbl\" value=\"V1\">V1</div><button id=\"act\">Click</button></body></rml>";
        const UiDocumentHandle hDoc1 = ui.LoadDocumentFromMemory(ctx, StringView(docV1), StringView("v1.rml")).Value();

        // Pre-layout input gate: ALL input entry points MUST be blocked before first UpdateContext!
        CHECK(kSuite, !ui.IsInputEnabled(ctx));
        CHECK(kSuite, ui.ProcessPointerMove(ctx, 10, 10).Code() == ErrorCode::InvalidState);
        CHECK(kSuite, ui.ProcessPointerClick(ctx, 10, 10).Code() == ErrorCode::InvalidState);
        CHECK(kSuite, ui.ProcessKeyEvent(ctx, 32u, true).Code() == ErrorCode::InvalidState);
        CHECK(kSuite, ui.GetContextStats(ctx).inputBlockedBeforeLayoutCount == 3u);

        CHECK(kSuite, ui.UpdateContext(ctx).IsOk());
        CHECK(kSuite, ui.IsInputEnabled(ctx));

        const UiElementHandle lbl1 = ui.FindElementById(ctx, hDoc1, StringView("lbl")).Value();
        CHECK(kSuite, ui.FocusElement(lbl1).IsOk());
        CHECK(kSuite, ui.ImeSetComposition(ctx, StringView("pinyin")).IsOk());

        // Malformed RCSS / RML rejection matrix — every failure MUST keep hDoc1, lbl1, and IME intact!
        const char* kBadRcssCases[] = {
            "",                              // empty RCSS
            "body { color: red;",            // unclosed brace
            "body { color: red; }}",         // extra closing brace
            "body { invalid_decl; }",        // declaration missing colon
            "body { /* unclosed comment }",  // unclosed block comment
            "body { font-family: \"unterm; }", // unclosed string literal
        };
        for (size_t i = 0; i < sizeof(kBadRcssCases) / sizeof(kBadRcssCases[0]); ++i) {
            const Result<void> badTheme = ui.ApplyThemeStylesheet(ctx, hDoc1, StringView(kBadRcssCases[i]), true);
            CHECK(kSuite, badTheme.IsErr() && badTheme.Code() == ErrorCode::CompileFailed);
        }

        // Malformed inline <style>, unclosed <style>, unclosed <link> at EOF, missing linked file, broken linked RCSS, empty RML
        CHECK(kSuite, ui.SetMemoryFile(StringView("bad_linked.rcss"), StringView("body { color red; }")).IsOk());
        const char* kBadRmlCases[] = {
            "<rml><head><style>body { color red; }</style></head><body><div id=\"x\">X</div></body></rml>",
            "<rml><head><style>body { color: red; }</head><body><div id=\"x\">X</div></body></rml>",
            "<rml><head><link type=\"text/rcss\" href=\"base.rcss\"",
            "<rml><head><link type=\"text/rcss\" href=\"does_not_exist.rcss\"/></head><body></body></rml>",
            "<rml><head><link type=\"text/rcss\" href=\"bad_linked.rcss\"/></head><body></body></rml>",
        };
        for (size_t i = 0; i < sizeof(kBadRmlCases) / sizeof(kBadRmlCases[0]); ++i) {
            const Result<UiDocumentHandle> badDoc =
                ui.LoadDocumentFromMemory(ctx, StringView(kBadRmlCases[i]), StringView("bad.rml"));
            CHECK(kSuite, badDoc.IsErr());
        }
        CHECK(kSuite, ui.LoadDocumentFromMemory(ctx, StringView(""), StringView("empty.rml")).Code() ==
                          ErrorCode::InvalidArgument);

        // Live document + focus + IME preedit MUST be 100% preserved after all rejections!
        UiFixedText<256> readBack{};
        CHECK(kSuite, ui.GetElementText(lbl1, readBack).IsOk() && readBack.Equals(StringView("V1")));
        const UiImeState ime = ui.GetImeState(ctx);
        CHECK(kSuite, ime.composing && ime.preeditText.Equals(StringView("pinyin")) &&
                          ime.committedValue.Equals(StringView("V1")));
        CHECK(kSuite, ui.GetContextStats(ctx).malformedStyleRejections >= 10u);

        // Load valid document V2 -> immediately bumps documentGeneration and invalidates hDoc1 & lbl1!
        const char* docV2 =
            "<rml><head><link type=\"text/rcss\" href=\"base.rcss\"/></head>"
            "<body><div id=\"lbl\">V2</div></body></rml>";
        const UiDocumentHandle hDoc2 = ui.LoadDocumentFromMemory(ctx, StringView(docV2), StringView("v2.rml")).Value();
        CHECK(kSuite, hDoc2.documentGeneration == hDoc1.documentGeneration + 1u);
        // Reload resets input gate until new layout completes!
        CHECK(kSuite, !ui.IsInputEnabled(ctx));
        CHECK(kSuite, ui.UpdateContext(ctx).IsOk());
        CHECK(kSuite, ui.IsInputEnabled(ctx));

        // Slot 1 is reused by lbl2 with bumped generation; lbl1 MUST be rejected by ALL element APIs!
        const UiElementHandle lbl2 = ui.FindElementById(ctx, hDoc2, StringView("lbl")).Value();
        CHECK(kSuite, lbl2.slot == lbl1.slot && lbl2.generation != lbl1.generation);
        CHECK(kSuite, ui.SetElementText(lbl1, StringView("stale")).Code() == ErrorCode::StaleLease);
        CHECK(kSuite, ui.GetElementText(lbl1, readBack).Code() == ErrorCode::StaleLease);
        CHECK(kSuite, ui.SetElementClass(lbl1, StringView("c"), true).Code() == ErrorCode::StaleLease);
        CHECK(kSuite, ui.SetElementVisible(lbl1, false).Code() == ErrorCode::StaleLease);
        CHECK(kSuite, ui.GetElementRect(lbl1).Code() == ErrorCode::StaleLease);
        CHECK(kSuite, ui.FocusElement(lbl1).Code() == ErrorCode::StaleLease);

        // Old document handle hDoc1 MUST be rejected everywhere!
        CHECK(kSuite, ui.FindElementById(ctx, hDoc1, StringView("lbl")).Code() == ErrorCode::StaleLease);
        CHECK(kSuite, ui.ApplyThemeStylesheet(ctx, hDoc1, StringView(kBaseRcss), true).Code() == ErrorCode::InvalidHandle);
        CHECK(kSuite, ui.CloseDocument(ctx, hDoc1).Code() == ErrorCode::InvalidHandle);
        UiDomSnapshot staleSnap{};
        CHECK(kSuite, ui.CaptureDomSnapshot(ctx, hDoc1, fx.allocator, staleSnap).Code() == ErrorCode::StaleLease);

        // lbl2 remains valid and reads "V2"!
        CHECK(kSuite, ui.GetElementText(lbl2, readBack).IsOk() && readBack.Equals(StringView("V2")));
        fp = FoldU64(fp, hDoc2.documentGeneration);
        fp = FoldU64(fp, lbl2.generation);
        fp = FoldU64(fp, ui.GetContextStats(ctx).malformedStyleRejections);

        ui.Shutdown();
    }

    VerifyZeroLeaks(kSuite, heap);
    if (g_failures == failBefore) {
        ++g_passedSuites;
        printf("PASS %s checks=%llu leaks=0 fp=%016llx\n", kSuite,
               static_cast<unsigned long long>(g_checks - checksBefore), static_cast<unsigned long long>(fp));
    }
    return fp;
}

// ============================================================================
// Suite 3: GLYPH_CACHE_DIRTY_RECT_EVICTION
// Invalid configs, Shelf-Skyline 1px-padding non-overlap & zero bleed, exact
// dirty-rect bounding box, pinned-in-frame lock, in-flight GPU lock, selective
// partial-completion LRU eviction, 3-page LRU order, oversized glyph guard,
// RebindDevice epoch rebuild, InvalidateCodepoint multi-size purge.
// ============================================================================
uint64_t RunSuiteGlyphCacheDirtyRectEviction() noexcept {
    const char* kSuite = "GLYPH_CACHE_DIRTY_RECT_EVICTION";
    const uint64_t failBefore = g_failures;
    const uint64_t checksBefore = g_checks;
    uint64_t fp = kFnvOffset;

    HeapAllocator heap;
    {
        RhiFixture fx;
        CHECK(kSuite, fx.Init(heap.Context()));
        DesktopGlyphRasterizer raster;

        // 1. Invalid config & uninitialized guardrails
        DynamicGlyphAtlas badAtlas;
        CHECK(kSuite, badAtlas.FlushDirtyUploads().Code() == ErrorCode::InvalidState);
        CHECK(kSuite, badAtlas.RebindDevice(fx.device.Get()).Code() == ErrorCode::InvalidState);
        {
            const GlyphKey k{1u, 'A', 20u, 400u, 1000u, 0u, 1u};
            const AtlasGlyphEntry e = badAtlas.ResolveGlyph(k, StringView("NovaCJK"), raster);
            CHECK(kSuite, e.isPlaceholder);
        }
        GlyphAtlasConfig badCfg{};
        CHECK(kSuite, badAtlas.Initialize(AllocatorContext{}, badCfg, nullptr).Code() == ErrorCode::InvalidArgument);
        badCfg.pageWidth = 63u;
        CHECK(kSuite, badAtlas.Initialize(fx.allocator, badCfg, nullptr).Code() == ErrorCode::InvalidArgument);
        badCfg.pageWidth = 128u;
        badCfg.pageHeight = 32u;
        CHECK(kSuite, badAtlas.Initialize(fx.allocator, badCfg, nullptr).Code() == ErrorCode::InvalidArgument);
        badCfg.pageHeight = 128u;
        badCfg.maxPages = 0u;
        CHECK(kSuite, badAtlas.Initialize(fx.allocator, badCfg, nullptr).Code() == ErrorCode::InvalidArgument);
        badCfg.maxPages = kMaxAtlasPagesHardLimit + 1u;
        CHECK(kSuite, badAtlas.Initialize(fx.allocator, badCfg, nullptr).Code() == ErrorCode::InvalidArgument);

        // 2. Non-overlap geometric invariant, 1px padding zero-bleed, and exact dirty-rect bounding box!
        DynamicGlyphAtlas atlas;
        GlyphAtlasConfig cfg{};
        cfg.pageWidth = 128u;
        cfg.pageHeight = 128u;
        cfg.maxPages = 3u;
        cfg.paddingPx = 1u;
        CHECK(kSuite, atlas.Initialize(fx.allocator, cfg, fx.device.Get()).IsOk());
        CHECK(kSuite, VerifyTofuSlotIntact(atlas));
        // Out-of-range page index accessors are safe.
        CHECK(kSuite, !atlas.GetPageInfo(99u).active);
        CHECK(kSuite, atlas.PagePixelsR8(99u).IsEmpty());
        CHECK(kSuite, atlas.PageGeneration(99u) == 0u);
        CHECK(kSuite, !atlas.IsPageInFlight(99u));

        // Initial flush uploads ONLY page 0 placeholder dirty rect (16x16 = 256 bytes << 16384)!
        rhi::SubmissionToken initTok{};
        const Result<uint32_t> initUp = atlas.FlushDirtyUploads(&initTok);
        CHECK(kSuite, initUp.IsOk() && initUp.Value() == 1u);
        CHECK(kSuite, atlas.Stats().lastDirtyUploadBytes == 16u * 16u);
        CHECK(kSuite, atlas.LastFlushedDirtyRects().Size() == 1u);
        CHECK(kSuite, atlas.LastFlushedDirtyRects()[0].x == 0u && atlas.LastFlushedDirtyRects()[0].y == 0u &&
                          atlas.LastFlushedDirtyRects()[0].width == 16u &&
                          atlas.LastFlushedDirtyRects()[0].height == 16u);
        // Second flush with no mutations uploads 0 pages.
        CHECK(kSuite, atlas.FlushDirtyUploads().Value() == 0u);
        CHECK(kSuite, atlas.Stats().lastDirtyUploadBytes == 0u);
        fx.device->CompleteAllSubmissions();

        // Pack mixed sizes (10, 14, 20, 28) on page 0 and verify strict non-overlap + padding + exact dirty-rect union!
        struct PlacedRect {
            uint32_t x, y, w, h;
        };
        PlacedRect placed[32]{};
        size_t placedCount = 0u;
        // Reserve tofu box [1,15) x [1,15) in overlap table
        placed[placedCount++] = PlacedRect{1u, 1u, 14u, 14u};

        uint32_t expMinX = cfg.pageWidth;
        uint32_t expMinY = cfg.pageHeight;
        uint32_t expMaxX = 0u;
        uint32_t expMaxY = 0u;

        const uint16_t sizes[4] = {10u, 14u, 20u, 28u};
        const uint32_t cps[4] = {'A', 'g', ':', 0x4E00u};
        atlas.BeginFrame(2u);
        for (int s = 0; s < 4; ++s) {
            for (int c = 0; c < 4; ++c) {
                GlyphKey k{1u, cps[c], sizes[s], 400u, 1000u, 0u, 1u};
                const AtlasGlyphEntry e = atlas.ResolveGlyph(k, StringView("NovaCJK"), raster);
                CHECK(kSuite, !e.isPlaceholder && e.pageIndex == 0u);
                const uint32_t gx = e.atlasX;
                const uint32_t gy = e.atlasY;
                const uint32_t gw = static_cast<uint32_t>(e.bitmapWidth);
                const uint32_t gh = static_cast<uint32_t>(e.bitmapHeight);
                CHECK(kSuite, gx >= cfg.paddingPx && gy >= cfg.paddingPx &&
                                  gx + gw + cfg.paddingPx <= cfg.pageWidth &&
                                  gy + gh + cfg.paddingPx <= cfg.pageHeight);
                // Non-overlap with 1px padding separation against all previously placed boxes (including tofu!).
                for (size_t prev = 0; prev < placedCount; ++prev) {
                    const PlacedRect& pr = placed[prev];
                    const bool sepX = (gx + gw + cfg.paddingPx <= pr.x) || (pr.x + pr.w + cfg.paddingPx <= gx);
                    const bool sepY = (gy + gh + cfg.paddingPx <= pr.y) || (pr.y + pr.h + cfg.paddingPx <= gy);
                    CHECK(kSuite, sepX || sepY);
                }
                placed[placedCount++] = PlacedRect{gx, gy, gw, gh};

                // Verify 1px padding ring around glyph is strictly 0 (zero bleed!).
                const Span<const uint8_t> pix = atlas.PagePixelsR8(0u);
                bool padClean = true;
                for (uint32_t x = gx - 1u; x <= gx + gw; ++x) {
                    if (pix[(gy - 1u) * cfg.pageWidth + x] != 0u || pix[(gy + gh) * cfg.pageWidth + x] != 0u) {
                        padClean = false;
                    }
                }
                for (uint32_t y = gy - 1u; y <= gy + gh; ++y) {
                    if (pix[y * cfg.pageWidth + (gx - 1u)] != 0u || pix[y * cfg.pageWidth + (gx + gw)] != 0u) {
                        padClean = false;
                    }
                }
                CHECK(kSuite, padClean);

                if (gx - cfg.paddingPx < expMinX) expMinX = gx - cfg.paddingPx;
                if (gy - cfg.paddingPx < expMinY) expMinY = gy - cfg.paddingPx;
                if (gx + gw + cfg.paddingPx > expMaxX) expMaxX = gx + gw + cfg.paddingPx;
                if (gy + gh + cfg.paddingPx > expMaxY) expMaxY = gy + gh + cfg.paddingPx;

                fp = FoldU64(fp, (static_cast<uint64_t>(gx) << 16u) | gy);
            }
        }

        // Verify exact dirty-rect bounding box matches union of all blitted glyph+padding rects!
        const AtlasPageInfo p0Dirty = atlas.GetPageInfo(0u);
        CHECK(kSuite, p0Dirty.dirty);
        CHECK(kSuite, p0Dirty.dirtyRect.x == expMinX && p0Dirty.dirtyRect.y == expMinY &&
                          p0Dirty.dirtyRect.width == (expMaxX - expMinX) &&
                          p0Dirty.dirtyRect.height == (expMaxY - expMinY));
        const uint64_t expectedDirtyBytes =
            static_cast<uint64_t>(expMaxX - expMinX) * static_cast<uint64_t>(expMaxY - expMinY);
        CHECK(kSuite, atlas.FlushDirtyUploads().Value() == 1u);
        CHECK(kSuite, atlas.Stats().lastDirtyUploadBytes == expectedDirtyBytes);
        CHECK(kSuite, expectedDirtyBytes < static_cast<uint64_t>(cfg.pageWidth) * cfg.pageHeight);
        fx.device->CompleteAllSubmissions();

        // 3. Multi-page fill + pinned-in-frame eviction block!
        // Fill all 3 pages inside frame 10 -> every page is pinnedInFrame == true -> MUST NOT evict!
        atlas.BeginFrame(10u);
        // Pin page 0 by touching a cached glyph on page 0.
        (void)atlas.ResolveGlyph(GlyphKey{1u, 0x4E00u, 20u, 400u, 1000u, 0u, 1u}, StringView("NovaCJK"), raster);
        // Also cache a whitespace glyph (should survive eviction!).
        const AtlasGlyphEntry wsEntry =
            atlas.ResolveGlyph(GlyphKey{1u, ' ', 20u, 400u, 1000u, 0u, 1u}, StringView("NovaCJK"), raster);
        CHECK(kSuite, wsEntry.isWhitespace && wsEntry.advancePx == 10);

        bool hitPinnedFull = false;
        uint32_t nextCp = 0x5000u;
        for (uint32_t i = 0; i < 200u; ++i) {
            bool evicted = false;
            const AtlasGlyphEntry e = atlas.ResolveGlyph(GlyphKey{1u, nextCp++, 20u, 400u, 1000u, 0u, 1u},
                                                         StringView("NovaCJK"), raster, &evicted);
            CHECK(kSuite, !evicted);
            if (e.isPlaceholder) {
                hitPinnedFull = true;
                break;
            }
        }
        CHECK(kSuite, hitPinnedFull);
        CHECK(kSuite, atlas.Stats().activePageCount == 3u);
        CHECK(kSuite, atlas.Stats().pagesEvicted == 0u);
        CHECK(kSuite, atlas.Stats().atlasFullCount >= 1u);
        CHECK(kSuite, CheckAtlasAccountingInvariant(atlas.Stats()));

        // 4. Selective partial-completion in-flight GPU lock + strict 3-page LRU ordering!
        // Record one known cached glyph per page so we can control lastUsedFrame and test eviction!
        GlyphKey p0Key{1u, 0x4E00u, 20u, 400u, 1000u, 0u, 1u};
        GlyphKey p1Key{};
        GlyphKey p2Key{};
        for (uint32_t cp = 0x5000u; cp < nextCp; ++cp) {
            const AtlasGlyphEntry e =
                atlas.ResolveGlyph(GlyphKey{1u, cp, 20u, 400u, 1000u, 0u, 1u}, StringView("NovaCJK"), raster);
            if (!e.isPlaceholder && e.pageIndex == 1u && p1Key.codepoint == 0u) {
                p1Key = e.key;
            } else if (!e.isPlaceholder && e.pageIndex == 2u && p2Key.codepoint == 0u) {
                p2Key = e.key;
            }
        }
        CHECK(kSuite, p1Key.codepoint != 0u && p2Key.codepoint != 0u);

        // Flush dirty uploads and assign distinct GPU tokens: tokA (completed later) on page 1,
        // tokB (stays in-flight!) on pages 0 and 2!
        rhi::SubmissionToken tokFlush{};
        CHECK(kSuite, atlas.FlushDirtyUploads(&tokFlush).IsOk());
        fx.device->CompleteAllSubmissions();

        // Create two distinct real NullDevice submission tokens: tokA < tokB.
        rhi::CommandEncoder encA;
        CHECK(kSuite, encA.Initialize(*fx.device, fx.allocator).IsOk());
        const rhi::SubmissionToken tokA = fx.device->Submit(encA.Finish().Value()).Value();
        rhi::CommandEncoder encB;
        CHECK(kSuite, encB.Initialize(*fx.device, fx.allocator).IsOk());
        const rhi::SubmissionToken tokB = fx.device->Submit(encB.Finish().Value()).Value();
        CHECK(kSuite, tokA.value < tokB.value);

        atlas.NotifyPageSubmitted(0u, tokB);
        atlas.NotifyPageSubmitted(1u, tokA);
        atlas.NotifyPageSubmitted(2u, tokB);

        // Touch in order: page 2 @ frame 20 (oldest), page 1 @ frame 21 (middle), page 0 @ frame 22 (newest).
        atlas.BeginFrame(20u);
        (void)atlas.ResolveGlyph(p2Key, StringView("NovaCJK"), raster);
        atlas.BeginFrame(21u);
        (void)atlas.ResolveGlyph(p1Key, StringView("NovaCJK"), raster);
        atlas.BeginFrame(22u);
        (void)atlas.ResolveGlyph(p0Key, StringView("NovaCJK"), raster);

        // Frame 23: ALL 3 pages are unpinned, ALL 3 are in-flight -> eviction MUST be blocked!
        atlas.BeginFrame(23u);
        {
            bool evicted = false;
            const AtlasGlyphEntry blocked = atlas.ResolveGlyph(GlyphKey{1u, 0x6000u, 20u, 400u, 1000u, 0u, 1u},
                                                               StringView("NovaCJK"), raster, &evicted);
            CHECK(kSuite, !evicted && blocked.isPlaceholder);
            CHECK(kSuite, atlas.Stats().inFlightEvictionBlockedCount >= 1u);
        }

        // Complete ONLY tokA (page 1 idle, while oldest page 2 and newest page 0 stay IN-FLIGHT on tokB)!
        fx.device->CompleteSubmissionsUpTo(tokA.value);
        CHECK(kSuite, atlas.IsPageInFlight(0u) && !atlas.IsPageInFlight(1u) && atlas.IsPageInFlight(2u));

        const uint32_t g0Before = atlas.PageGeneration(0u);
        const uint32_t g1Before = atlas.PageGeneration(1u);
        const uint32_t g2Before = atlas.PageGeneration(2u);
        {
            bool evicted = false;
            const AtlasGlyphEntry e = atlas.ResolveGlyph(GlyphKey{1u, 0x6001u, 20u, 400u, 1000u, 0u, 1u},
                                                         StringView("NovaCJK"), raster, &evicted);
            CHECK(kSuite, evicted && !e.isPlaceholder && e.pageIndex == 1u);
            // ONLY page 1 generation bumped; in-flight pages 0 & 2 completely untouched!
            CHECK(kSuite, atlas.PageGeneration(0u) == g0Before);
            CHECK(kSuite, atlas.PageGeneration(1u) == g1Before + 1u);
            CHECK(kSuite, atlas.PageGeneration(2u) == g2Before);
            // Evicted page 1 MUST be marked full-page dirty [0, 0, 128, 128) to wipe stale GPU texels!
            const AtlasPageInfo p1Info = atlas.GetPageInfo(1u);
            CHECK(kSuite, p1Info.dirty && p1Info.dirtyRect.x == 0u && p1Info.dirtyRect.y == 0u &&
                              p1Info.dirtyRect.width == cfg.pageWidth && p1Info.dirtyRect.height == cfg.pageHeight);
        }
        // Fill page 1 to full while tokB is STILL in-flight (so pages 0 & 2 cannot evict yet!).
        for (uint32_t cp = 0x6002u; cp < 0x6080u; ++cp) {
            bool evicted = false;
            const AtlasGlyphEntry e = atlas.ResolveGlyph(GlyphKey{1u, cp, 20u, 400u, 1000u, 0u, 1u},
                                                         StringView("NovaCJK"), raster, &evicted);
            CHECK(kSuite, !evicted);
            if (e.isPlaceholder) {
                break;
            }
        }
        // NOW complete tokB -> page 2 (lastUsedFrame=20) is strictly older than page 0 (frame 22) and page 1 (frame 23)!
        fx.device->CompleteSubmissionsUpTo(tokB.value);
        // Evict in frame 24 -> page 2 (oldest, frame 20) MUST be evicted before page 0 (frame 22)!
        atlas.BeginFrame(24u);
        const uint32_t g2PreLru = atlas.PageGeneration(2u);
        const uint32_t g0PreLru = atlas.PageGeneration(0u);
        bool sawPage2Evicted = false;
        for (uint32_t cp = 0x6100u; cp < 0x6180u; ++cp) {
            bool evicted = false;
            const AtlasGlyphEntry e = atlas.ResolveGlyph(GlyphKey{1u, cp, 20u, 400u, 1000u, 0u, 1u},
                                                         StringView("NovaCJK"), raster, &evicted);
            if (evicted) {
                CHECK(kSuite, e.pageIndex == 2u);
                CHECK(kSuite, atlas.PageGeneration(2u) == g2PreLru + 1u);
                CHECK(kSuite, atlas.PageGeneration(0u) == g0PreLru);
                sawPage2Evicted = true;
                break;
            }
        }
        CHECK(kSuite, sawPage2Evicted);

        // Fill page 2 completely in frame 24 (pinning p2), then advance to frame 25 and pin p1 & p2
        // so ONLY page 0 (oldest, lastUsedFrame=22) is evictable -> verify tofu slot survives page-0 eviction!
        const uint32_t g0BeforeEvict = atlas.PageGeneration(0u);
        atlas.BeginFrame(25u);
        // Pin page 1 and page 2 in frame 25 (leave page 0 unpinned and oldest!)
        (void)atlas.ResolveGlyph(GlyphKey{1u, 0x6001u, 20u, 400u, 1000u, 0u, 1u}, StringView("NovaCJK"), raster);
        (void)atlas.ResolveGlyph(GlyphKey{1u, 0x6100u, 20u, 400u, 1000u, 0u, 1u}, StringView("NovaCJK"), raster);
        bool sawPage0Evicted = false;
        for (uint32_t cp = 0x6200u; cp < 0x6300u; ++cp) {
            bool evicted = false;
            const AtlasGlyphEntry e = atlas.ResolveGlyph(GlyphKey{1u, cp, 20u, 400u, 1000u, 0u, 1u},
                                                         StringView("NovaCJK"), raster, &evicted);
            if (evicted && e.pageIndex == 0u) {
                sawPage0Evicted = true;
                break;
            }
        }
        CHECK(kSuite, sawPage0Evicted);
        CHECK(kSuite, atlas.PageGeneration(0u) == g0BeforeEvict + 1u);
        CHECK(kSuite, VerifyTofuSlotIntact(atlas));

        // 5. Oversized glyph (> page capacity) on 64x64 atlas MUST NOT evict or corrupt!
        DynamicGlyphAtlas tinyAtlas;
        GlyphAtlasConfig tinyCfg{64u, 64u, 1u, 1u};
        CHECK(kSuite, tinyAtlas.Initialize(fx.allocator, tinyCfg, fx.device.Get()).IsOk());
        tinyAtlas.BeginFrame(1u);
        const AtlasGlyphEntry tinyOk =
            tinyAtlas.ResolveGlyph(GlyphKey{1u, 'A', 12u, 400u, 1000u, 0u, 1u}, StringView("NovaCJK"), raster);
        CHECK(kSuite, !tinyOk.isPlaceholder);
        tinyAtlas.BeginFrame(2u);
        // 96px * 2.0 = 192px > 64px page!
        const uint32_t tinyGenBefore = tinyAtlas.PageGeneration(0u);
        bool tinyEvicted = false;
        const AtlasGlyphEntry oversized = tinyAtlas.ResolveGlyph(GlyphKey{1u, 0x4E00u, 96u, 400u, 2000u, 0u, 1u},
                                                                 StringView("NovaCJK"), raster, &tinyEvicted);
        CHECK(kSuite, oversized.isPlaceholder);
        CHECK(kSuite, VerifyTofuSlotIntact(tinyAtlas));
        CHECK(kSuite, CheckAtlasAccountingInvariant(tinyAtlas.Stats()));
        fp = FoldU64(fp, tinyGenBefore);
        tinyAtlas.Shutdown();

        // 6. InvalidateCodepoint multi-size purge + RebindDevice epoch rebuild!
        const GlyphKey invA{1u, 'Z', 16u, 400u, 1000u, 0u, 1u};
        const GlyphKey invB{1u, 'Z', 24u, 400u, 1000u, 0u, 1u};
        const GlyphKey keepK{1u, 'Y', 16u, 400u, 1000u, 0u, 1u};
        atlas.BeginFrame(30u);
        (void)atlas.ResolveGlyph(invA, StringView("NovaCJK"), raster);
        (void)atlas.ResolveGlyph(invB, StringView("NovaCJK"), raster);
        (void)atlas.ResolveGlyph(keepK, StringView("NovaCJK"), raster);
        const uint32_t removedZ = atlas.InvalidateCodepoint('Z');
        CHECK(kSuite, removedZ == 2u);

        rhi::DeviceDesc desc2{};
        desc2.backend = rhi::BackendType::Null;
        Result<Unique<rhi::NullDevice>> dev2Res = rhi::NullDevice::Create(fx.allocator, desc2);
        CHECK(kSuite, dev2Res.IsOk());
        Unique<rhi::NullDevice> device2 = std::move(dev2Res.Value());
        const uint32_t epoch2 = device2->GetEpoch();
        const uint64_t verPreRebind = atlas.AtlasVersion();
        CHECK(kSuite, atlas.RebindDevice(device2.Get()).IsOk());
        CHECK(kSuite, atlas.AtlasVersion() == verPreRebind + 1u);
        for (uint32_t p = 0u; p < 3u; ++p) {
            const AtlasPageInfo pi = atlas.GetPageInfo(p);
            CHECK(kSuite, pi.active && pi.dirty && pi.rhiTexture.IsValid() && pi.rhiTexture.DeviceEpoch() == epoch2);
            CHECK(kSuite, pi.dirtyRect.width == cfg.pageWidth && pi.dirtyRect.height == cfg.pageHeight);
        }
        CHECK(kSuite, VerifyTofuSlotIntact(atlas));
        rhi::SubmissionToken tokDev2{};
        CHECK(kSuite, atlas.FlushDirtyUploads(&tokDev2).Value() == 3u);
        CHECK(kSuite, tokDev2.IsValid());
        device2->CompleteAllSubmissions();

        CHECK(kSuite, CheckAtlasAccountingInvariant(atlas.Stats()));
        fp = FoldU64(fp, atlas.Stats().pagesEvicted);
        fp = FoldU64(fp, atlas.Stats().pageGenerationBumps);
        fp = FoldU64(fp, atlas.Stats().dirtyUploadCount);
        fp = FoldU64(fp, HashTofuSlot(atlas));

        atlas.Shutdown();
    }

    VerifyZeroLeaks(kSuite, heap);
    if (g_failures == failBefore) {
        ++g_passedSuites;
        printf("PASS %s checks=%llu leaks=0 fp=%016llx\n", kSuite,
               static_cast<unsigned long long>(g_checks - checksBefore), static_cast<unsigned long long>(fp));
    }
    return fp;
}

// ============================================================================
// Suite 4: TOFU_FALLBACK_HARDEN
// Tofu pixel invariant, missing/blocked/font-missing/malformed-UTF8 corpus,
// CanvasGlyphRasterizer host failures (false, empty bitmap lie, negative dim,
// transient recovery without cache poisoning), undersized scratch buffer guard.
// ============================================================================
struct CustomHostState {
    int mode = 0; // 0 = return false, 1 = return true w/ width=0, 2 = return true w/ width=-4, 3 = valid
    uint32_t calls = 0u;
};

bool FaultyCanvasHostCallback(void* userData, const GlyphRasterizeRequest& request, Span<uint8_t> outR8Pixels,
                              RasterizedGlyphInfo& outInfo) noexcept {
    auto* st = static_cast<CustomHostState*>(userData);
    ++st->calls;
    if (st->mode == 0) {
        outInfo.hostFailed = true;
        return false;
    }
    if (st->mode == 1) {
        outInfo.found = true;
        outInfo.isWhitespace = false;
        outInfo.bitmapWidth = 0;
        outInfo.bitmapHeight = 12;
        outInfo.advancePx = 12;
        return true; // malformed empty bitmap lie!
    }
    if (st->mode == 2) {
        outInfo.found = true;
        outInfo.isWhitespace = false;
        outInfo.bitmapWidth = -4;
        outInfo.bitmapHeight = 12;
        outInfo.advancePx = 12;
        return true; // negative bitmap dimension!
    }
    // mode == 3: valid recovery!
    outInfo.found = true;
    outInfo.hostFailed = false;
    outInfo.isWhitespace = false;
    outInfo.bitmapWidth = 10;
    outInfo.bitmapHeight = 12;
    outInfo.bearingX = 1;
    outInfo.bearingY = 12;
    outInfo.advancePx = 14;
    outInfo.actualFontId = 777u;
    outInfo.actualScale = request.scale;
    for (size_t i = 0; i < 120u && i < outR8Pixels.Size(); ++i) {
        outR8Pixels[i] = 220u;
    }
    return true;
}

uint64_t RunSuiteTofuFallbackHarden() noexcept {
    const char* kSuite = "TOFU_FALLBACK_HARDEN";
    const uint64_t failBefore = g_failures;
    const uint64_t checksBefore = g_checks;
    uint64_t fp = kFnvOffset;

    HeapAllocator heap;
    {
        RhiFixture fx;
        CHECK(kSuite, fx.Init(heap.Context()));

        // 1. Undersized scratch buffer rejection in DesktopGlyphRasterizer (zero OOB write!)
        {
            DesktopGlyphRasterizer desk;
            uint8_t tinyBuf[8]{0xAAu, 0xAAu, 0xAAu, 0xAAu, 0xAAu, 0xAAu, 0xAAu, 0xAAu};
            RasterizedGlyphInfo info{};
            GlyphRasterizeRequest req{};
            req.family = StringView("NovaCJK");
            req.codepoint = 0x4E00u;
            req.pixelSize = 20u;
            req.scale = 1.0f;
            CHECK(kSuite, !desk.RasterizeGlyph(req, Span<uint8_t>(tinyBuf, 4u), info));
            CHECK(kSuite, !info.found && info.hostFailed);
            for (int i = 4; i < 8; ++i) {
                CHECK(kSuite, tinyBuf[i] == 0xAAu);
            }
        }

        // 2. Missing codepoints, blocked codepoints, font-missing, and malformed UTF-8 in UiSystem!
        test::SyntheticRunHost runHost;
        UiSystem ui;
        UiSystemConfig cfg{};
        cfg.allocator = fx.allocator;
        cfg.device = fx.device.Get();
        cfg.graphics2D = &fx.g2d;
        CHECK(kSuite, ui.Initialize(cfg).IsOk());
        CHECK(kSuite, ui.SetMemoryFile(StringView("base.rcss"), StringView(kBaseRcss)).IsOk());

        const uint64_t tofuHashInit = HashTofuSlot(*ui.GetAtlas());
        CHECK(kSuite, VerifyTofuSlotIntact(*ui.GetAtlas()));

        // Unsupported codepoints directly on atlas: Emoji, Arabic, Cyrillic, PUA, control char, U+FFFD, > U+10FFFF.
        const uint32_t unsupportedCps[] = {0xFFFDu, 0x1F600u, 0x0627u, 0x0410u, 0xE000u, 0x0001u, 0x007Fu, 0x110000u};
        DesktopGlyphRasterizer* desk = ui.GetDesktopRasterizer();
        for (size_t i = 0; i < sizeof(unsupportedCps) / sizeof(unsupportedCps[0]); ++i) {
            const GlyphKey k{1u, unsupportedCps[i], 20u, 400u, 1000u, 0u, 1u};
            const AtlasGlyphEntry e = ui.GetAtlas()->ResolveGlyph(k, StringView("NovaCJK"), *desk);
            CHECK(kSuite, e.isPlaceholder && e.pageIndex == 0u && e.atlasX == 1u && e.atlasY == 1u);
        }
        CHECK(kSuite, ui.GetAtlas()->Stats().missingCodepointCount == 8u);
        CHECK(kSuite, ui.GetAtlas()->Stats().hostRasterizeFailureCount == 0u);
        CHECK(kSuite, CheckAtlasAccountingInvariant(ui.GetAtlas()->Stats()));

        // Malformed UTF-8 fuzz corpus passed through UiSystem::MeasureText!
        const uint8_t badUtf8Bytes[] = {
            'O',  'K',  0x80u,                    // lone continuation
            0xC2u,                                // truncated 2-byte
            0xE4u, 0xB8u,                         // truncated 3-byte
            0xF0u, 0x9Fu, 0x98u,                  // truncated 4-byte
            0xC0u, 0xAFu,                         // overlong '/'
            0xEDu, 0xA0u, 0x80u,                  // UTF-16 high surrogate U+D800
            0xFEu, 0xFFu,                         // invalid lead bytes
            0xE5u, 0xBEu, 0x97u,                  // valid CJK '得'
            '9',
        };
        const StringView corruptStr(reinterpret_cast<const char*>(badUtf8Bytes), sizeof(badUtf8Bytes));
        // Count bad bytes independently of the rejected fragment. No malformed
        // run may enter the host or poison the glyph cache.
        ui.SetRasterizer(&runHost);
        const UiTextMetrics mCorrupt = ui.MeasureText(corruptStr, 20, 1.0f).Value();
        CHECK(kSuite, mCorrupt.utf8Errors == 14u);
        CHECK(kSuite, mCorrupt.codepointCount == 18u && mCorrupt.missingCount == 1u);
        CHECK(kSuite, runHost.runs == 0u && ui.GetAtlas()->Stats().hostRasterizeFailureCount == 1u);
        CHECK(kSuite, ui.GetAtlas()->Stats().missingCodepointCount == 8u);
        CHECK(kSuite, mCorrupt.asciiCount == 3u); // 'O', 'K', '9'
        CHECK(kSuite, mCorrupt.cjkCount == 1u);   // '得'
        CHECK(kSuite, mCorrupt.widthPx > 0);
        fp = FoldU64(fp, mCorrupt.utf8Errors);
        fp = FoldI64(fp, mCorrupt.widthPx);
        // The same 14 malformed bytes across 14 lines yield 14 failed runs.
        uint8_t separate[28]{};
        for (size_t i = 0; i < 14u; ++i) {
            separate[2 * i] = badUtf8Bytes[2 + i];
            separate[2 * i + 1] = '\n';
        }
        const auto split = ui.MeasureText(StringView(reinterpret_cast<const char*>(separate), sizeof(separate)), 20, 1.0f);
        CHECK(kSuite, split && split.Value().utf8Errors == 14u && split.Value().missingCount == 14u);
        CHECK(kSuite, runHost.runs == 0u && ui.GetAtlas()->Stats().hostRasterizeFailureCount == 15u);
        CHECK(kSuite, ui.GetAtlas()->Stats().missingCodepointCount == 8u);
        ui.SetRasterizer(desk);

        // Invalid UTF-8 must not enter the model or consume the field name. Retry with replacement text.
        const UiContextHandle ctx = ui.CreateContext(StringView("tofu_ctx"), 800, 600, 1.0f).Value();
        CHECK(kSuite, ui.CreateDataModel(ctx, StringView("tofu")).IsOk());
        CHECK(kSuite, ui.RegisterFieldText(ctx, StringView("tofu"), StringView("msg"), corruptStr).Code() ==
                          ErrorCode::InvalidArgument);
        CHECK(kSuite, ui.RegisterFieldText(ctx, StringView("tofu"), StringView("msg"), StringView("OK得�9")).IsOk());
        const char* tofuRml =
            "<rml><head><link type=\"text/rcss\" href=\"base.rcss\"/></head>"
            "<body data-model=\"tofu\"><div id=\"t\">{{ msg }}</div></body></rml>";
        CHECK(kSuite, ui.LoadDocumentFromMemory(ctx, StringView(tofuRml), StringView("tofu.rml")).IsOk());
        CHECK(kSuite, ui.UpdateContext(ctx).IsOk());
        fx.g2d.BeginFrame();
        // The replacement character is valid UTF-8. A scalar-only fixture
        // cannot accept the full run. Reject input and drawing until retry.
        CHECK(kSuite, ui.RenderContext(ctx, &fx.g2d).IsErr());
        CHECK(kSuite, !ui.IsInputEnabled(ctx) && fx.g2d.Items().IsEmpty());
        const auto failed = ui.GetAtlas()->Stats().hostRasterizeFailureCount;
        CHECK(kSuite, failed > 15u);
        const auto missing = ui.GetAtlas()->Stats().missingCodepointCount;
        runHost.missingRuns = true;
        ui.SetRasterizer(&runHost);
        ui.BeginFrame();
        CHECK(kSuite, ui.UpdateContext(ctx).IsOk());
        fx.g2d.BeginFrame();
        CHECK(kSuite, ui.RenderContext(ctx, &fx.g2d).IsOk());
        CHECK(kSuite, ui.GetRenderStats().drawCommandsLastFrame > 0u);
        CHECK(kSuite, runHost.runs > 0u && ui.GetAtlas()->Stats().missingCodepointCount > missing);
        CHECK(kSuite, ui.GetAtlas()->Stats().hostRasterizeFailureCount == failed);
        ui.SetRasterizer(desk);

        // SetFontMissing(true) fallback & full recovery
        desk->SetFontMissing(true);
        ui.InvalidateCodepointAndBumpFonts('Q');
        const UiTextMetrics mFontMiss = ui.MeasureText(StringView("QQ"), 20, 1.0f).Value();
        CHECK(kSuite, mFontMiss.missingCount == 2u && mFontMiss.actualFontId == 0xFFFF0001u);
        desk->SetFontMissing(false);
        ui.InvalidateCodepointAndBumpFonts('Q');
        const UiTextMetrics mFontOk = ui.MeasureText(StringView("QQ"), 20, 1.0f).Value();
        CHECK(kSuite, mFontOk.missingCount == 0u && mFontOk.widthPx == 24);

        // 3. CanvasGlyphRasterizer host failure injection & non-poisoning cache recovery!
        CanvasGlyphRasterizer canvasRaster(GlyphRasterizerBackend::WebCanvasAdapter, 1.5f);
        CustomHostState hostState{};
        canvasRaster.SetHostCallback(&FaultyCanvasHostCallback, &hostState);
        ui.SetRasterizer(&canvasRaster);

        const uint64_t hostFailStart = ui.GetAtlas()->Stats().hostRasterizeFailureCount;
        const uint64_t missingStart = ui.GetAtlas()->Stats().missingCodepointCount;

        // Mode 0: callback returns false
        hostState.mode = 0;
        const UiTextMetrics c0 = ui.MeasureText(StringView("X"), 20, 1.0f).Value();
        CHECK(kSuite, c0.missingCount == 1u);
        // Mode 1: callback lies (returns true with bitmapWidth == 0, isWhitespace == false)
        hostState.mode = 1;
        const UiTextMetrics c1 = ui.MeasureText(StringView("X"), 20, 1.0f).Value();
        CHECK(kSuite, c1.missingCount == 1u);
        // Mode 2: callback returns negative bitmapWidth
        hostState.mode = 2;
        const UiTextMetrics c2 = ui.MeasureText(StringView("X"), 20, 1.0f).Value();
        CHECK(kSuite, c2.missingCount == 1u);
        // ForceEmptyBitmap flag
        canvasRaster.SetForceEmptyBitmap(true);
        const UiTextMetrics c3 = ui.MeasureText(StringView("X"), 20, 1.0f).Value();
        CHECK(kSuite, c3.missingCount == 1u);
        canvasRaster.SetForceEmptyBitmap(false);

        CHECK(kSuite, ui.GetAtlas()->Stats().hostRasterizeFailureCount == hostFailStart + 4u);
        CHECK(kSuite, ui.GetAtlas()->Stats().missingCodepointCount == missingStart);

        // Mode 3: transient host failure cleared -> retry succeeds IMMEDIATELY (failed glyph was never cached)!
        hostState.mode = 3;
        const UiTextMetrics cOk = ui.MeasureText(StringView("X"), 20, 1.0f).Value();
        CHECK(kSuite, cOk.missingCount == 0u && cOk.widthPx == 14);
        // Second call hits atlas cache (hostState.calls MUST NOT increment!).
        const uint32_t callsAfterCache = hostState.calls;
        const UiTextMetrics cCached = ui.MeasureText(StringView("X"), 20, 1.0f).Value();
        CHECK(kSuite, cCached.missingCount == 0u && cCached.widthPx == 14 && hostState.calls == callsAfterCache);

        CHECK(kSuite, HashTofuSlot(*ui.GetAtlas()) == tofuHashInit);
        CHECK(kSuite, CheckAtlasAccountingInvariant(ui.GetAtlas()->Stats()));

        fp = FoldU64(fp, ui.GetAtlas()->Stats().missingCodepointCount);
        fp = FoldU64(fp, ui.GetAtlas()->Stats().hostRasterizeFailureCount);
        fp = FoldU64(fp, ui.GetAtlas()->Stats().placeholderFallbackCount);
        fp = FoldU64(fp, tofuHashInit);

        ui.Shutdown();
    }

    VerifyZeroLeaks(kSuite, heap);
    if (g_failures == failBefore) {
        ++g_passedSuites;
        printf("PASS %s checks=%llu leaks=0 fp=%016llx\n", kSuite,
               static_cast<unsigned long long>(g_checks - checksBefore), static_cast<unsigned long long>(fp));
    }
    return fp;
}

// ============================================================================
// Suite 5: LOCALE_SWITCH_HIT_TEST_CAPTURE_FREEZE
// Real UiSystem + LocalizationServer + LocalePointerGate + ILocaleConsumer:
// - Hit-test capture freeze across mid-press locale switch (button swap/reflow)
// - Layout rotation capture invalidation
// - Transactional PrepareLocale failure + RollbackLocale preserves capture & UI
// - Re-entrant locale switch rejection inside subscriber
// - Multi-locale glyph cache churn + PseudoLocalize overflow detection
// - Key capture freeze across modal + locale switch & 64-key capacity boundary
// ============================================================================
static const char* kEnUsTable =
    "key,text,args,note\n"
    "btn.confirm,Confirm,,\n"
    "btn.cancel,Cancel,,\n"
    "hud.title,Settings,,\n";

static const char* kZhCnTable =
    "key,text,args,note\n"
    "btn.confirm,\xE7\xA1\xAE\xE8\xAE\xA4\xE6\x93\x8D\xE4\xBD\x9C,,\n"
    "btn.cancel,\xE5\x8F\x96\xE6\xB6\x88\xE8\xBF\x94\xE5\x9B\x9E,,\n"
    "hud.title,\xE7\xB3\xBB\xE7\xBB\x9F\xE8\xAE\xBE\xE7\xBD\xAE\xE9\x9D\xA2\xE6\x9D\xBF,,\n";

static const char* kDeDeTable =
    "key,text,args,note\n"
    "btn.confirm,Einstellungen Bestaetigen,,\n"
    "btn.cancel,Abbrechen und Zurueckkehren,,\n"
    "hud.title,Systemeinstellungen Uebersicht,,\n";

static const char* kLtrRcss =
    "body { font-family: NovaCJK; font-size: 20px; width: 100%; height: 100%; }\n"
    "#title_bar { display: block; position: absolute; left: 20px; top: 16px; width: 300px; height: 36px; }\n"
    "#btn_confirm { display: block; position: absolute; left: 20px; top: 80px; width: 140px; height: 48px; }\n"
    "#btn_cancel { display: block; position: absolute; left: 180px; top: 80px; width: 140px; height: 48px; }\n";

// Swapped/expanded layout (simulates locale-driven button reflow / mirrored button order!)
static const char* kSwappedLocaleRcss =
    "body { font-family: NovaCJK; font-size: 20px; width: 100%; height: 100%; }\n"
    "#title_bar { display: block; position: absolute; left: 20px; top: 16px; width: 300px; height: 36px; }\n"
    "#btn_cancel { display: block; position: absolute; left: 20px; top: 80px; width: 180px; height: 48px; }\n"
    "#btn_confirm { display: block; position: absolute; left: 220px; top: 80px; width: 180px; height: 48px; }\n";

class UiLocaleConsumer final : public ILocaleConsumer {
public:
    UiLocaleConsumer(UiSystem* ui, UiContextHandle ctx, UiDocumentHandle doc, LocalizationServer* server) noexcept
        : m_ui(ui), m_ctx(ctx), m_doc(doc), m_server(server) {}

    void SetForceBadThemeOnLocale(StringView tag) noexcept { m_badThemeTag.Assign(tag); }
    void ClearForceBadTheme() noexcept { m_badThemeTag.Clear(); }
    [[nodiscard]] uint32_t RollbackCalls() const noexcept { return m_rollbackCalls; }
    [[nodiscard]] uint32_t CommitCalls() const noexcept { return m_commitCalls; }

    Result<void> PrepareLocale(const LocaleSnapshot& candidate, const LocaleSnapshot& /*current*/) override {
        const StringView tag = candidate.uiLocale.Tag();
        if (!m_badThemeTag.IsEmpty() && tag == m_badThemeTag.View()) {
            // Attempt applying a malformed locale stylesheet -> fails cleanly in PrepareLocale!
            return m_ui->ApplyThemeStylesheet(m_ctx, m_doc, StringView("body { broken "), true);
        }
        const StringView css = (tag == StringView("en-US")) ? StringView(kLtrRcss) : StringView(kSwappedLocaleRcss);
        const Result<void> themeRes = m_ui->ApplyThemeStylesheet(m_ctx, m_doc, css, true);
        if (themeRes.IsErr()) {
            return themeRes;
        }
        const StringView title = m_server->Get(StringView("hud.title"), &candidate);
        const StringView confirm = m_server->Get(StringView("btn.confirm"), &candidate);
        const StringView cancel = m_server->Get(StringView("btn.cancel"), &candidate);
        if (m_ui->SetFieldText(m_ctx, StringView("loc_ui"), StringView("title"), title).IsErr() ||
            m_ui->SetFieldText(m_ctx, StringView("loc_ui"), StringView("confirm_lbl"), confirm).IsErr() ||
            m_ui->SetFieldText(m_ctx, StringView("loc_ui"), StringView("cancel_lbl"), cancel).IsErr()) {
            return Error{ErrorCode::InternalError, StringView("UiLocaleConsumer"), StringView("model update failed"), 1};
        }
        return Result<void>::Success();
    }

    void CommitLocale(const LocaleSnapshot& candidate) noexcept override {
        m_appliedGen = candidate.generation;
        ++m_commitCalls;
        (void)m_ui->UpdateContext(m_ctx);
    }

    void RollbackLocale(const LocaleSnapshot& previous) noexcept override {
        ++m_rollbackCalls;
        const StringView prevTag = previous.uiLocale.Tag();
        const StringView css = (prevTag == StringView("en-US")) ? StringView(kLtrRcss) : StringView(kSwappedLocaleRcss);
        (void)m_ui->ApplyThemeStylesheet(m_ctx, m_doc, css, true);
        (void)m_ui->SetFieldText(m_ctx, StringView("loc_ui"), StringView("title"),
                                 m_server->Get(StringView("hud.title"), &previous));
        (void)m_ui->SetFieldText(m_ctx, StringView("loc_ui"), StringView("confirm_lbl"),
                                 m_server->Get(StringView("btn.confirm"), &previous));
        (void)m_ui->SetFieldText(m_ctx, StringView("loc_ui"), StringView("cancel_lbl"),
                                 m_server->Get(StringView("btn.cancel"), &previous));
        (void)m_ui->UpdateContext(m_ctx);
    }

    uint64_t AppliedGeneration() const noexcept override { return m_appliedGen; }

private:
    UiSystem* m_ui = nullptr;
    UiContextHandle m_ctx{};
    UiDocumentHandle m_doc{};
    LocalizationServer* m_server = nullptr;
    UiFixedText<32> m_badThemeTag{};
    uint64_t m_appliedGen = 0u;
    uint32_t m_commitCalls = 0u;
    uint32_t m_rollbackCalls = 0u;
};

class FaultConsumer final : public ILocaleConsumer {
public:
    bool shouldFail = false;
    uint64_t appliedGen = 0u;

    Result<void> PrepareLocale(const LocaleSnapshot& /*candidate*/, const LocaleSnapshot& /*current*/) override {
        if (shouldFail) {
            return Error{ErrorCode::IOError, StringView("FaultConsumer"), StringView("injected pack fault"), 1};
        }
        return Result<void>::Success();
    }
    void CommitLocale(const LocaleSnapshot& candidate) noexcept override { appliedGen = candidate.generation; }
    void RollbackLocale(const LocaleSnapshot& /*previous*/) noexcept override {}
    uint64_t AppliedGeneration() const noexcept override { return appliedGen; }
};

// Simulates UI hit-test resolution from DOM snapshot for a given screen coordinate.
[[nodiscard]] const UiDomNodeSnapshot* HitTestClickableButton(const UiDomSnapshot& snap, int32_t x, int32_t y) noexcept {
    for (size_t i = 0; i < snap.nodes.Size(); ++i) {
        const UiDomNodeSnapshot& n = snap.nodes.Data()[i];
        if (n.visible && n.clickable && n.hitRect.Contains(x, y)) {
            return &n;
        }
    }
    return nullptr;
}

uint64_t RunSuiteLocaleSwitchHitTestCaptureFreeze() noexcept {
    const char* kSuite = "LOCALE_SWITCH_HIT_TEST_CAPTURE_FREEZE";
    const uint64_t failBefore = g_failures;
    const uint64_t checksBefore = g_checks;
    uint64_t fp = kFnvOffset;

    HeapAllocator heap;
    {
        RhiFixture fx;
        CHECK(kSuite, fx.Init(heap.Context()));

        test::SyntheticRunHost runHost;
        UiSystem ui;
        UiSystemConfig cfg{};
        cfg.allocator = fx.allocator;
        cfg.device = fx.device.Get();
        cfg.graphics2D = &fx.g2d;
        cfg.atlasConfig.pageWidth = 128u;
        cfg.atlasConfig.pageHeight = 128u;
        cfg.atlasConfig.maxPages = 2u;
        cfg.atlasConfig.paddingPx = 1u;
        CHECK(kSuite, ui.Initialize(cfg).IsOk());
        CHECK(kSuite, ui.SetMemoryFile(StringView("ltr.rcss"), StringView(kLtrRcss)).IsOk());

        const UiContextHandle ctx = ui.CreateContext(StringView("loc_ctx"), 720, 1280, 1.0f).Value();
        CHECK(kSuite, ui.CreateDataModel(ctx, StringView("loc_ui")).IsOk());
        CHECK(kSuite, ui.RegisterFieldText(ctx, StringView("loc_ui"), StringView("title"), StringView("Settings")).IsOk());
        CHECK(kSuite,
              ui.RegisterFieldText(ctx, StringView("loc_ui"), StringView("confirm_lbl"), StringView("Confirm")).IsOk());
        CHECK(kSuite,
              ui.RegisterFieldText(ctx, StringView("loc_ui"), StringView("cancel_lbl"), StringView("Cancel")).IsOk());
        CHECK(kSuite, ui.BindActionCallback(ctx, StringView("loc_ui"), StringView("on_confirm"), 501u).IsOk());
        CHECK(kSuite, ui.BindActionCallback(ctx, StringView("loc_ui"), StringView("on_cancel"), 502u).IsOk());

        const char* rml =
            "<rml><head><link type=\"text/rcss\" href=\"ltr.rcss\"/></head>"
            "<body data-model=\"loc_ui\">"
            "<div id=\"title_bar\">{{ title }}</div>"
            "<button id=\"btn_confirm\" data-event-click=\"on_confirm(1)\">{{ confirm_lbl }}</button>"
            "<button id=\"btn_cancel\" data-event-click=\"on_cancel(2)\">{{ cancel_lbl }}</button>"
            "</body></rml>";
        const UiDocumentHandle doc = ui.LoadDocumentFromMemory(ctx, StringView(rml), StringView("loc.rml")).Value();
        CHECK(kSuite, ui.UpdateContext(ctx).IsOk());

        LocalizationServer loc(fx.allocator);
        CHECK(kSuite, loc.AddLocaleNode(StringView("en-US")).IsOk());
        CHECK(kSuite, loc.AddLocaleNode(StringView("zh-CN")).IsOk());
        CHECK(kSuite, loc.AddLocaleNode(StringView("de-DE")).IsOk());
        CHECK(kSuite, loc.AddFallbackEdge(StringView("zh-CN"), StringView("en-US")).IsOk());
        CHECK(kSuite, loc.AddFallbackEdge(StringView("de-DE"), StringView("en-US")).IsOk());
        CHECK(kSuite, loc.BuildFallbackGraph().IsOk());
        CHECK(kSuite, loc.LoadStringTable(StringView("en-US"), StringView(kEnUsTable), StringTableFormat::Csv).IsOk());
        CHECK(kSuite, loc.LoadStringTable(StringView("zh-CN"), StringView(kZhCnTable), StringTableFormat::Csv).IsOk());
        CHECK(kSuite, loc.LoadStringTable(StringView("de-DE"), StringView(kDeDeTable), StringTableFormat::Csv).IsOk());

        UiLocaleConsumer uiConsumer(&ui, ctx, doc, &loc);
        FaultConsumer faultConsumer;
        CHECK(kSuite, loc.AttachConsumer(1u, &uiConsumer).IsOk());
        CHECK(kSuite, loc.AttachConsumer(2u, &faultConsumer).IsOk());

        // Subscribe a re-entrancy probe that tries calling SetActiveLocale from inside callback!
        struct ReentrantProbe {
            LocalizationServer* server = nullptr;
            bool rejected = false;
        };
        ReentrantProbe probe{&loc, false};
        auto reentrantFn = [](void* ctxPtr, const LocaleSnapshot&, const LocaleSnapshot&) {
            auto* p = static_cast<ReentrantProbe*>(ctxPtr);
            const Result<void> re = p->server->SetActiveLocale(StringView("en-US"));
            if (re.IsErr() && re.Code() == ErrorCode::InvalidState) {
                p->rejected = true;
            }
        };
        const SubscriptionHandle sub = loc.Subscribe(
            99u, Callback<void(const LocaleSnapshot&, const LocaleSnapshot&)>(reentrantFn, &probe));
        CHECK(kSuite, sub.IsValid());

        // 1. Publish initial en-US locale
        CHECK(kSuite, loc.SetActiveLocale(StringView("en-US")).IsOk());
        CHECK(kSuite, probe.rejected);
        const uint64_t genEn = loc.InteractionGeneration();

        UiDomSnapshot snapEn{};
        CHECK(kSuite, ui.CaptureDomSnapshot(ctx, doc, fx.allocator, snapEn).IsOk());
        const UiDomNodeSnapshot* enConfirm = snapEn.FindById(StringView("btn_confirm"));
        const UiDomNodeSnapshot* enCancel = snapEn.FindById(StringView("btn_cancel"));
        CHECK(kSuite, enConfirm != nullptr && enCancel != nullptr);
        CHECK(kSuite, enConfirm->hitRect.x == 20 && enCancel->hitRect.x == 180);
        const int32_t pressX = enConfirm->hitRect.CenterX(); // (90, 104)
        const int32_t pressY = enConfirm->hitRect.CenterY();
        CHECK(kSuite, HitTestClickableButton(snapEn, pressX, pressY) == enConfirm);
        fp = FoldRect(fp, enConfirm->hitRect);

        // 2. MID-PRESS LOCALE SWITCH -> CAPTURE FREEZE & ZERO STALE CLICK-THROUGH!
        CHECK(kSuite, loc.PointerGate().PointerDown(1u, genEn, StringView("btn_confirm")).IsOk());
        CHECK(kSuite, loc.PointerGate().CaptureActive());
        // Duplicate active PointerDown MUST be rejected while captured!
        CHECK(kSuite, loc.PointerGate().PointerDown(2u, genEn, StringView("btn_cancel")).Code() ==
                          ErrorCode::InvalidState);

        // Switch locale en-US -> zh-CN while pointer 1 is held down!
        // Buttons swap positions: #btn_cancel now occupies (20, 80, 180, 48) directly under (pressX, pressY)!
        CHECK(kSuite, loc.SetActiveLocale(StringView("zh-CN")).IsOk());
        const uint64_t genZh = loc.InteractionGeneration();
        CHECK(kSuite, genZh == genEn + 1u);
        CHECK(kSuite, !loc.PointerGate().CaptureActive());
        CHECK(kSuite, loc.PointerGate().Cancellations() == 1u);

        UiDomSnapshot snapZh{};
        CHECK(kSuite, ui.CaptureDomSnapshot(ctx, doc, fx.allocator, snapZh).IsOk());
        const UiDomNodeSnapshot* underOldPoint = HitTestClickableButton(snapZh, pressX, pressY);
        CHECK(kSuite, underOldPoint != nullptr && underOldPoint->id.Equals(StringView("btn_cancel")));
        fp = FoldRect(fp, underOldPoint->hitRect);

        // Stale pointer-up arrives at old coordinates (now hitting #btn_cancel!) with old gen OR new gen:
        CHECK(kSuite, ui.BeginStep(ctx, 1u).IsOk());
        const PointerReleaseResult relOld = loc.PointerGate().PointerUp(1u, genEn, underOldPoint->id.View());
        const PointerReleaseResult relNew = loc.PointerGate().PointerUp(1u, genZh, underOldPoint->id.View());
        CHECK(kSuite, relOld == PointerReleaseResult::RejectedCanceled);
        CHECK(kSuite, relNew == PointerReleaseResult::RejectedCanceled);
        // Unrelated pointer releasing with stale generation -> RejectedStaleGeneration!
        CHECK(kSuite, loc.PointerGate().PointerUp(2u, genEn, underOldPoint->id.View()) ==
                          PointerReleaseResult::RejectedStaleGeneration);
        // Because capture was frozen/canceled, UI click MUST NOT be dispatched!
        CHECK(kSuite, ui.PendingActionEvents(ctx).IsEmpty());

        // Fresh press + release at genZh on #btn_cancel succeeds and fires ONLY action 502!
        CHECK(kSuite, loc.PointerGate().PointerDown(1u, genZh, underOldPoint->id.View()).IsOk());
        const PointerReleaseResult relFresh = loc.PointerGate().PointerUp(1u, genZh, underOldPoint->id.View());
        CHECK(kSuite, relFresh == PointerReleaseResult::Clicked);
        CHECK(kSuite, ui.ProcessPointerClick(ctx, pressX, pressY, 1u).Value());
        CHECK(kSuite, ui.PendingActionEvents(ctx).Size() == 1u && ui.PendingActionEvents(ctx)[0].actionId == 502u);
        UiActionEvent drained[4]{};
        CHECK(kSuite, ui.DrainActionEvents(ctx, Span<UiActionEvent>(drained, 4u)) == 1u);

        // 3. TRANSACTIONAL ROLLBACK PRESERVES ACTIVE CAPTURE & PRIOR DOM!
        // Start a fresh press on #btn_cancel at genZh, then trigger a FAILING locale switch to de-DE!
        CHECK(kSuite, loc.PointerGate().PointerDown(3u, genZh, StringView("btn_cancel")).IsOk());
        faultConsumer.shouldFail = true;
        const uint32_t rollbacksBefore = uiConsumer.RollbackCalls();
        const Result<void> failedSwitch = loc.SetActiveLocale(StringView("de-DE"));
        CHECK(kSuite, failedSwitch.IsErr() && failedSwitch.Code() == ErrorCode::IOError);
        CHECK(kSuite, loc.RollbackCount() == 1u);
        CHECK(kSuite, uiConsumer.RollbackCalls() == rollbacksBefore + 1u);
        // InteractionGeneration & capture MUST remain intact because publish rolled back!
        CHECK(kSuite, loc.InteractionGeneration() == genZh);
        CHECK(kSuite, loc.PointerGate().CaptureActive());
        CHECK(kSuite, loc.PointerGate().PointerUp(3u, genZh, StringView("btn_cancel")) == PointerReleaseResult::Clicked);
        faultConsumer.shouldFail = false;

        // Also test consumer-1 malformed theme failure rolling back cleanly!
        uiConsumer.SetForceBadThemeOnLocale(StringView("de-DE"));
        CHECK(kSuite, loc.SetActiveLocale(StringView("de-DE")).Code() == ErrorCode::CompileFailed);
        CHECK(kSuite, loc.ActiveLocale().Tag() == StringView("zh-CN"));
        uiConsumer.ClearForceBadTheme();

        // 4. LAYOUT ROTATION (portrait -> landscape) INVALIDATES CAPTURE!
        CHECK(kSuite, loc.PointerGate().PointerDown(4u, genZh, StringView("btn_confirm")).IsOk());
        CHECK(kSuite, ui.ResizeContext(ctx, 1280, 720, 1.0f).IsOk());
        loc.NotifyLayoutRotation();
        CHECK(kSuite, !loc.PointerGate().CaptureActive());
        CHECK(kSuite, loc.InteractionGeneration() == genZh + 1u);
        CHECK(kSuite, loc.PointerGate().PointerUp(4u, genZh, StringView("btn_confirm")) ==
                          PointerReleaseResult::RejectedCanceled);
        CHECK(kSuite, ui.UpdateContext(ctx).IsOk());

        // 5. PSEUDO-LOCALIZATION OVERFLOW DETECTION + MULTI-LOCALE GLYPH CACHE CHURN!
        const PseudoLocaleConfig pCfg{45u, true, false, '~'};
        PseudoLocalizationReport pRep{};
        Result<String> pseudoRes =
            PseudoLocalize(fx.allocator, StringView("System Settings Overview"), pCfg, &pRep);
        CHECK(kSuite, pseudoRes.IsOk());
        const String pseudoTitle = std::move(pseudoRes.Value());
        CHECK(kSuite, pRep.outputCodePoints > pRep.sourceCodePoints);
        // Accented pseudo-localization can require the complete run. A
        // placeholder's advance cannot be used as the actual title width.
        const auto previousFailures = ui.GetAtlas()->Stats().hostRasterizeFailureCount;
        const auto unsupported = ui.MeasureText(pseudoTitle.View(), 20, 1.0f);
        CHECK(kSuite, unsupported && !unsupported.Value().utf8Errors && unsupported.Value().missingCount == 1u);
        CHECK(kSuite, ui.GetAtlas()->Stats().hostRasterizeFailureCount == previousFailures + 1u);
        ui.SetRasterizer(&runHost);
        const UiTextMetrics pseudoMetrics = ui.MeasureText(pseudoTitle.View(), 20, 1.0f).Value();
        CHECK(kSuite, runHost.runs > 0u && !pseudoMetrics.missingCount && !pseudoMetrics.utf8Errors);
        CHECK(kSuite, pseudoMetrics.codepointCount == pRep.outputCodePoints);
        CHECK(kSuite, ui.GetAtlas()->Stats().hostRasterizeFailureCount == previousFailures + 1u);
        ui.SetRasterizer(ui.GetDesktopRasterizer());
        const LayoutBound tightBound{0.0f, 0.0f, 180.0f, 36.0f};
        const TextMeasurement measured{static_cast<float>(pseudoMetrics.widthPx),
                                       static_cast<float>(pseudoMetrics.lineHeightPx)};
        const OverflowReport ovTight =
            DetectTextOverflow(Span<const LayoutBound>(&tightBound, 1u), Span<const TextMeasurement>(&measured, 1u));
        CHECK(kSuite, ovTight.overflowCount == 1u && ovTight.maxOverflowX > 0.0f);
        const LayoutBound roomyBound{0.0f, 0.0f, static_cast<float>(pseudoMetrics.widthPx) + 32.0f, 64.0f};
        const OverflowReport ovRoomy =
            DetectTextOverflow(Span<const LayoutBound>(&roomyBound, 1u), Span<const TextMeasurement>(&measured, 1u));
        CHECK(kSuite, ovRoomy.overflowCount == 0u);

        // Rapid multi-locale switching with render + atlas flush
        const char* locales[3] = {"de-DE", "zh-CN", "en-US"};
        for (int round = 0; round < 6; ++round) {
            CHECK(kSuite, loc.SetActiveLocale(StringView(locales[round % 3])).IsOk());
            fx.g2d.BeginFrame();
            CHECK(kSuite, ui.RenderContext(ctx, &fx.g2d).IsOk());
            CHECK(kSuite, ui.FlushAtlasUploads().IsOk());
            fx.device->CompleteAllSubmissions();
            CHECK(kSuite, fx.g2d.ClipStackDepth() == 0u);
            CHECK(kSuite, VerifyTofuSlotIntact(*ui.GetAtlas()));
        }

        // 6. KEY CAPTURE FREEZE ACROSS MODAL + LOCALE SWITCH & 64-KEY CAPACITY BOUNDARY!
        constexpr uint32_t kKeyMove = 65u;
        CHECK(kSuite, ui.ProcessKeyEvent(ctx, kKeyMove, true).Value());
        CHECK(kSuite, ui.ConsumeGameplayKeyEdge(ctx, kKeyMove));
        // Open modal settings menu and switch locale while key is held!
        CHECK(kSuite, ui.SetModalActive(ctx, true, StringView("title_bar")).IsOk());
        CHECK(kSuite, loc.SetActiveLocale(StringView("zh-CN")).IsOk());
        // Close modal -> held key MUST remain suppressed until released & re-pressed!
        CHECK(kSuite, ui.SetModalActive(ctx, false).IsOk());
        CHECK(kSuite, !ui.ProcessKeyEvent(ctx, kKeyMove, true).Value());
        CHECK(kSuite, !ui.ConsumeGameplayKeyEdge(ctx, kKeyMove));
        CHECK(kSuite, !ui.ProcessKeyEvent(ctx, kKeyMove, false).Value());
        CHECK(kSuite, ui.ProcessKeyEvent(ctx, kKeyMove, true).Value());
        CHECK(kSuite, ui.ConsumeGameplayKeyEdge(ctx, kKeyMove));

        // UiKeyCaptureState 64-key capacity boundary (65th distinct key returns false cleanly, no OOB!).
        UiKeyCaptureState capState;
        for (uint32_t k = 1u; k <= UiKeyCaptureState::kMaxTrackedKeys; ++k) {
            CHECK(kSuite, capState.OnKeyEvent(k, true, false));
        }
        CHECK(kSuite, !capState.OnKeyEvent(999u, true, false));
        CHECK(kSuite, !capState.IsKeyDown(999u));

        CHECK(kSuite, loc.Unsubscribe(sub).IsOk());
        loc.DetachConsumer(2u);
        loc.DetachConsumer(1u);

        fp = FoldU64(fp, loc.SwitchCount());
        fp = FoldU64(fp, loc.RollbackCount());
        fp = FoldU64(fp, loc.PointerGate().Cancellations());
        fp = FoldU64(fp, loc.PointerGate().CanceledReleaseRejects());
        fp = FoldU64(fp, loc.PointerGate().AcceptedClicks());
        fp = FoldU64(fp, ovTight.overflowCount);

        ui.Shutdown();
    }

    VerifyZeroLeaks(kSuite, heap);
    if (g_failures == failBefore) {
        ++g_passedSuites;
        printf("PASS %s checks=%llu leaks=0 fp=%016llx\n", kSuite,
               static_cast<unsigned long long>(g_checks - checksBefore), static_cast<unsigned long long>(fp));
    }
    return fp;
}

// ============================================================================
// Suite 6: DETERMINISTIC_STATE_FUZZ
// 600-step seeded property-based state-machine fuzzing across UiSystem,
// DynamicGlyphAtlas, LocalizationServer, and LocalePointerGate with continuous
// invariant checks & cross-target fingerprint parity.
// ============================================================================
uint64_t RunSuiteDeterministicStateFuzz() noexcept {
    const char* kSuite = "DETERMINISTIC_STATE_FUZZ";
    const uint64_t failBefore = g_failures;
    const uint64_t checksBefore = g_checks;
    uint64_t fp = kFnvOffset;

    HeapAllocator heap;
    {
        RhiFixture fx;
        CHECK(kSuite, fx.Init(heap.Context()));

        UiSystem ui;
        UiSystemConfig cfg{};
        cfg.allocator = fx.allocator;
        cfg.device = fx.device.Get();
        cfg.graphics2D = &fx.g2d;
        cfg.atlasConfig.pageWidth = 128u;
        cfg.atlasConfig.pageHeight = 128u;
        cfg.atlasConfig.maxPages = 2u;
        cfg.atlasConfig.paddingPx = 1u;
        CHECK(kSuite, ui.Initialize(cfg).IsOk());
        CHECK(kSuite, ui.SetMemoryFile(StringView("ltr.rcss"), StringView(kLtrRcss)).IsOk());

        const UiContextHandle ctx = ui.CreateContext(StringView("fuzz_ctx"), 800, 600, 1.0f).Value();
        CHECK(kSuite, ui.CreateDataModel(ctx, StringView("loc_ui")).IsOk());
        CHECK(kSuite, ui.RegisterFieldText(ctx, StringView("loc_ui"), StringView("title"), StringView("Init")).IsOk());
        CHECK(kSuite, ui.RegisterFieldText(ctx, StringView("loc_ui"), StringView("confirm_lbl"), StringView("OK")).IsOk());
        CHECK(kSuite, ui.RegisterFieldText(ctx, StringView("loc_ui"), StringView("cancel_lbl"), StringView("No")).IsOk());
        CHECK(kSuite, ui.RegisterFieldInt32(ctx, StringView("loc_ui"), StringView("counter"), 0).IsOk());
        CHECK(kSuite, ui.BindActionCallback(ctx, StringView("loc_ui"), StringView("on_confirm"), 601u).IsOk());
        CHECK(kSuite, ui.BindActionCallback(ctx, StringView("loc_ui"), StringView("on_cancel"), 602u).IsOk());

        const char* rml =
            "<rml><head><link type=\"text/rcss\" href=\"ltr.rcss\"/></head>"
            "<body data-model=\"loc_ui\">"
            "<div id=\"title_bar\">{{ title }} #{{ counter }}</div>"
            "<button id=\"btn_confirm\" data-event-click=\"on_confirm(1)\">{{ confirm_lbl }}</button>"
            "<button id=\"btn_cancel\" data-event-click=\"on_cancel(2)\">{{ cancel_lbl }}</button>"
            "</body></rml>";
        const UiDocumentHandle doc = ui.LoadDocumentFromMemory(ctx, StringView(rml), StringView("fuzz.rml")).Value();
        CHECK(kSuite, ui.UpdateContext(ctx).IsOk());

        LocalizationServer loc(fx.allocator);
        CHECK(kSuite, loc.AddLocaleNode(StringView("en-US")).IsOk());
        CHECK(kSuite, loc.AddLocaleNode(StringView("zh-CN")).IsOk());
        CHECK(kSuite, loc.AddLocaleNode(StringView("de-DE")).IsOk());
        CHECK(kSuite, loc.AddFallbackEdge(StringView("zh-CN"), StringView("en-US")).IsOk());
        CHECK(kSuite, loc.AddFallbackEdge(StringView("de-DE"), StringView("en-US")).IsOk());
        CHECK(kSuite, loc.BuildFallbackGraph().IsOk());
        CHECK(kSuite, loc.LoadStringTable(StringView("en-US"), StringView(kEnUsTable), StringTableFormat::Csv).IsOk());
        CHECK(kSuite, loc.LoadStringTable(StringView("zh-CN"), StringView(kZhCnTable), StringTableFormat::Csv).IsOk());
        CHECK(kSuite, loc.LoadStringTable(StringView("de-DE"), StringView(kDeDeTable), StringTableFormat::Csv).IsOk());

        UiLocaleConsumer uiConsumer(&ui, ctx, doc, &loc);
        FaultConsumer faultConsumer;
        CHECK(kSuite, loc.AttachConsumer(1u, &uiConsumer).IsOk());
        CHECK(kSuite, loc.AttachConsumer(2u, &faultConsumer).IsOk());
        CHECK(kSuite, loc.SetActiveLocale(StringView("en-US")).IsOk());

        XorShift64 rng{};
        bool modelPressActive = false;
        uint32_t modelPressPointer = 0u;
        uint64_t modelPressGen = 0u;
        bool modelPressInvalidated = false;

        rhi::SubmissionToken latestToken{};
        uint32_t evictionCountObserved = 0u;
        uint32_t canceledReleasesObserved = 0u;
        uint32_t validClicksObserved = 0u;

        constexpr uint32_t kSteps = 600u;
        const char* kLocTags[3] = {"en-US", "zh-CN", "de-DE"};
        DesktopGlyphRasterizer* desk = ui.GetDesktopRasterizer();
        DynamicGlyphAtlas* atlas = ui.GetAtlas();

        for (uint32_t step = 0u; step < kSteps; ++step) {
            const uint32_t op = rng.Range(8u);
            if (op == 0u) {
                // Model mutation (valid + occasional type-mismatch guard)
                const int32_t val = static_cast<int32_t>(rng.Next() & 0xFFFFu) - 32768;
                CHECK(kSuite, ui.SetFieldInt32(ctx, StringView("loc_ui"), StringView("counter"), val).IsOk());
                if ((step & 7u) == 0u) {
                    CHECK(kSuite, ui.SetFieldText(ctx, StringView("loc_ui"), StringView("counter"), StringView("bad"))
                                      .Code() == ErrorCode::InvalidArgument);
                }
                fp = FoldI64(fp, val);
            } else if (op == 1u) {
                // Resolve a burst of 6 glyphs (mix of CJK, ASCII, unsupported tofu, blocked) to drive real LRU evictions!
                for (uint32_t burst = 0u; burst < 6u; ++burst) {
                    const uint32_t mode = rng.Range(4u);
                    uint32_t cp = 0x4E00u + rng.Range(320u);
                    if (mode == 1u) {
                        cp = 0x20u + rng.Range(95u);
                    } else if (mode == 2u) {
                        cp = 0x1F600u + rng.Range(16u); // unsupported -> tofu
                    } else if (mode == 3u) {
                        desk->SetCodepointBlocked(0x4E05u, (step & 1u) != 0u);
                        cp = 0x4E05u;
                    }
                    const uint16_t pxSize = static_cast<uint16_t>(16u + rng.Range(3u) * 6u);
                    const bool p0Flight = atlas->IsPageInFlight(0u);
                    const bool p1Flight = atlas->IsPageInFlight(1u);
                    const uint32_t g0Pre = atlas->PageGeneration(0u);
                    const uint32_t g1Pre = atlas->PageGeneration(1u);
                    bool evicted = false;
                    const AtlasGlyphEntry e =
                        atlas->ResolveGlyph(GlyphKey{1u, cp, pxSize, 400u, 1000u, 0u, 1u}, StringView("NovaCJK"), *desk,
                                            &evicted);
                    // In-flight page MUST NEVER be evicted!
                    if (p0Flight) {
                        CHECK(kSuite, atlas->PageGeneration(0u) == g0Pre);
                    }
                    if (p1Flight) {
                        CHECK(kSuite, atlas->PageGeneration(1u) == g1Pre);
                    }
                    if (evicted) {
                        ++evictionCountObserved;
                    }
                    fp = FoldU64(fp, (static_cast<uint64_t>(e.pageIndex) << 24u) |
                                         (static_cast<uint64_t>(e.isPlaceholder ? 1u : 0u) << 16u) | e.atlasX);
                }
            } else if (op == 2u) {
                // Flush atlas dirty uploads and randomly complete or leave in-flight
                rhi::SubmissionToken tok{};
                const Result<uint32_t> up = ui.FlushAtlasUploads(&tok);
                CHECK(kSuite, up.IsOk());
                if (tok.IsValid()) {
                    latestToken = tok;
                }
                if (latestToken.IsValid() && rng.Range(3u) != 0u) {
                    fx.device->CompleteSubmissionsUpTo(latestToken.value);
                }
                fp = FoldU64(fp, up.Value());
            } else if (op == 3u) {
                // UpdateContext + RenderContext (also calls atlas.BeginFrame)
                CHECK(kSuite, ui.UpdateContext(ctx, 1.0 / 60.0).IsOk());
                fx.g2d.BeginFrame();
                CHECK(kSuite, ui.RenderContext(ctx, &fx.g2d).IsOk());
                CHECK(kSuite, fx.g2d.ClipStackDepth() == 0u);
                fp = FoldU64(fp, ui.GetRenderStats().drawCommandsLastFrame);
            } else if (op == 4u) {
                // Locale switch (75% commit, 25% injected transactional rollback)
                const char* target = kLocTags[rng.Range(3u)];
                const bool injectFault = (rng.Range(4u) == 0u);
                faultConsumer.shouldFail = injectFault;
                const uint64_t genBefore = loc.InteractionGeneration();
                const Result<void> sw = loc.SetActiveLocale(StringView(target));
                faultConsumer.shouldFail = false;
                if (injectFault) {
                    CHECK(kSuite, sw.IsErr());
                    CHECK(kSuite, loc.InteractionGeneration() == genBefore);
                } else {
                    CHECK(kSuite, sw.IsOk());
                    CHECK(kSuite, loc.InteractionGeneration() == genBefore + 1u);
                    if (modelPressActive) {
                        modelPressInvalidated = true;
                        CHECK(kSuite, !loc.PointerGate().CaptureActive());
                    }
                }
                fp = FoldU64(fp, loc.InteractionGeneration());
            } else if (op == 5u) {
                // Layout rotation + viewport resize
                const int32_t w = (step & 1u) != 0u ? 1280 : 720;
                const int32_t h = (step & 1u) != 0u ? 720 : 1280;
                CHECK(kSuite, ui.ResizeContext(ctx, w, h, 1.0f).IsOk());
                loc.NotifyLayoutRotation();
                if (modelPressActive) {
                    modelPressInvalidated = true;
                    CHECK(kSuite, !loc.PointerGate().CaptureActive());
                }
                fp = FoldU64(fp, loc.LayoutRotationCount());
            } else if (op == 6u) {
                // Pointer down / up capture state machine check
                if (!modelPressActive) {
                    const uint32_t pid = 1u + rng.Range(4u);
                    const uint64_t gen = loc.InteractionGeneration();
                    const StringView btn = (rng.Range(2u) == 0u) ? StringView("btn_confirm") : StringView("btn_cancel");
                    CHECK(kSuite, loc.PointerGate().PointerDown(pid, gen, btn).IsOk());
                    modelPressActive = true;
                    modelPressPointer = pid;
                    modelPressGen = gen;
                    modelPressInvalidated = false;
                } else {
                    const uint64_t releaseGen = (rng.Range(2u) == 0u) ? modelPressGen : loc.InteractionGeneration();
                    const PointerReleaseResult res =
                        loc.PointerGate().PointerUp(modelPressPointer, releaseGen, StringView("btn_cancel"));
                    if (modelPressInvalidated) {
                        // CORE INVARIANT: a press invalidated by locale switch or rotation MUST NEVER click!
                        CHECK(kSuite, res == PointerReleaseResult::RejectedCanceled);
                        ++canceledReleasesObserved;
                    } else if (releaseGen != modelPressGen) {
                        CHECK(kSuite, res == PointerReleaseResult::RejectedStaleGeneration);
                    } else {
                        CHECK(kSuite, res == PointerReleaseResult::Clicked);
                        ++validClicksObserved;
                    }
                    modelPressActive = false;
                    modelPressInvalidated = false;
                    fp = FoldU64(fp, static_cast<uint64_t>(res));
                }
            } else {
                // Measure malformed/mixed UTF-8 & check DOM snapshot invariants
                const uint8_t fuzzUtf8[6] = {'A', 0xE4u, 0xB8u, 0xADu, 0xFFu, '1'};
                const UiTextMetrics tm = ui.MeasureText(StringView(reinterpret_cast<const char*>(fuzzUtf8), 6u), 20, 1.0f).Value();
                CHECK(kSuite, tm.utf8Errors == 1u && tm.cjkCount == 1u && tm.asciiCount == 2u);
                fp = FoldI64(fp, tm.widthPx);
            }

            // Continuous per-step invariants!
            CHECK(kSuite, CheckAtlasAccountingInvariant(atlas->Stats()));
            CHECK(kSuite, VerifyTofuSlotIntact(*atlas));
        }

        // Complete all GPU work before clean teardown
        fx.device->CompleteAllSubmissions();
        desk->ClearBlockedCodepoints();
        CHECK(kSuite, evictionCountObserved > 0u);
        CHECK(kSuite, canceledReleasesObserved > 0u);
        CHECK(kSuite, validClicksObserved > 0u);

        loc.DetachConsumer(2u);
        loc.DetachConsumer(1u);

        fp = FoldU64(fp, evictionCountObserved);
        fp = FoldU64(fp, canceledReleasesObserved);
        fp = FoldU64(fp, validClicksObserved);
        fp = FoldU64(fp, atlas->Stats().pagesEvicted);
        fp = FoldU64(fp, loc.SwitchCount());
        fp = FoldU64(fp, loc.RollbackCount());

        ui.Shutdown();
    }

    VerifyZeroLeaks(kSuite, heap);
    if (g_failures == failBefore) {
        ++g_passedSuites;
        printf("PASS %s checks=%llu leaks=0 fp=%016llx\n", kSuite,
               static_cast<unsigned long long>(g_checks - checksBefore), static_cast<unsigned long long>(fp));
    }
    return fp;
}

} // namespace

int main() {
    uint64_t overallFp = kFnvOffset;
    overallFp = FoldU64(overallFp, RunSuiteModelBindingHarden());
    overallFp = FoldU64(overallFp, RunSuiteElementHandleLifecycle());
    overallFp = FoldU64(overallFp, RunSuiteGlyphCacheDirtyRectEviction());
    overallFp = FoldU64(overallFp, RunSuiteTofuFallbackHarden());
    overallFp = FoldU64(overallFp, RunSuiteLocaleSwitchHitTestCaptureFreeze());
    overallFp = FoldU64(overallFp, RunSuiteDeterministicStateFuzz());

    printf("HARDEN_UI_LAYOUT suites=%d/6 checks=%llu failures=%llu allocs=%llu/%llu leaks=%llu overall_fp=%016llx\n",
           g_passedSuites, static_cast<unsigned long long>(g_checks), static_cast<unsigned long long>(g_failures),
           static_cast<unsigned long long>(g_totalAllocs), static_cast<unsigned long long>(g_totalDeallocs),
           static_cast<unsigned long long>(g_totalLeaks), static_cast<unsigned long long>(overallFp));

    return (g_failures == 0u && g_passedSuites == 6 && g_totalLeaks == 0u && g_totalAllocs == g_totalDeallocs) ? 0 : 1;
}
