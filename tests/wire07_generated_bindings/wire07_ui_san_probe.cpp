#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>

#if (defined(NOVA_CHECK_ADDRESS) + defined(NOVA_CHECK_UNDEFINED)) > 1
#error "Define at most one of NOVA_CHECK_ADDRESS or NOVA_CHECK_UNDEFINED"
#endif

#if defined(__GNUC__) || defined(__clang__)
#define NOVA_PROBE_NOINLINE __attribute__((noinline))
#elif defined(_MSC_VER)
#define NOVA_PROBE_NOINLINE __declspec(noinline)
#else
#define NOVA_PROBE_NOINLINE
#endif

#if !defined(NOVA_CHECK_ADDRESS) && !defined(NOVA_CHECK_UNDEFINED)
#include "backends/null/null_device.hpp"
#include "das_bindings.hpp"
#include "renderer2d.hpp"
#include "ui.hpp"
#endif

// Pure source-built sanitizer probe (Emscripten ASan / UBSan) exercising:
//   * Generated stable field table (das_bindings.hpp)
//   * Real RmlUi 6.1 UiSystem DataModel driven strictly by das_bindings.hpp
//   * Chinese HUD DOM updates, layout update, Graphics2D submission, and zero leaks
// Compiled without prebuilt non-ASan daScript archives so ASan/UBSan can instrument 100% of linked TUs.
// Optional isolated self-check macros (-DNOVA_CHECK_ADDRESS or -DNOVA_CHECK_UNDEFINED) verify live firing.
namespace {

volatile int32_t g_sanSink = 0;

#if defined(NOVA_CHECK_ADDRESS)
NOVA_PROBE_NOINLINE int32_t TriggerHeapOverflow(volatile int32_t* values, size_t oobIndex) {
    values[oobIndex] = 7;
    return values[oobIndex];
}
#elif defined(NOVA_CHECK_UNDEFINED)
NOVA_PROBE_NOINLINE int32_t TriggerSignedOverflow(int32_t value, int32_t delta) {
    return value + delta;
}
#else

using namespace nova;
using namespace nova::ui;
namespace gen = ::nova::generated::das_bindings;

uint32_t g_checks = 0u;
uint32_t g_failures = 0u;

void CheckImpl(bool cond, const char* expr, int line) noexcept {
    ++g_checks;
    if (!cond) {
        ++g_failures;
        fprintf(stderr, "FAIL [UI_SAN] line=%d expr=%s\n", line, expr);
        fflush(stderr);
    }
}
#define CHECK(expr) CheckImpl((expr), #expr, __LINE__)

static const char* kRcss =
    "body { font-family: NovaCJK; font-size: 20px; width: 100%; height: 100%; background-color: #0f172a; color: #f8fafc; }\n"
    "#panel { display: block; position: absolute; left: 16px; top: 16px; width: 520px; height: 240px; }\n"
    "#s, #h, #b { display: block; width: 480px; height: 32px; }\n";

static const char* kRml =
    "<rml><head><link type=\"text/rcss\" href=\"san.rcss\"/></head>"
    "<body data-model=\"hud\"><div id=\"panel\">"
    "  <div id=\"s\">\xE5\xBE\x97\xE5\x88\x86\xEF\xBC\x9A{{ score }}</div>"
    "  <div id=\"h\">\xE7\x94\x9F\xE5\x91\xBD\xEF\xBC\x9A{{ hp }}</div>"
    "  <div id=\"b\" data-if=\"shield\">\xE6\x8A\xA4\xE7\x9B\xBE\xE5\xB7\xB2\xE6\xBF\x80\xE6\xB4\xBB</div>"
    "</div></body></rml>";

#endif

} // namespace

int main(int argc, char** argv) {
    (void)argv;
#if defined(NOVA_CHECK_ADDRESS)
    volatile int32_t* values = static_cast<int32_t*>(malloc(sizeof(int32_t)));
    if (values == nullptr) {
        return 2;
    }
    values[0] = 3;
    const size_t oobIndex = (argc > 0) ? static_cast<size_t>(argc) : static_cast<size_t>(1);
    g_sanSink = TriggerHeapOverflow(values, oobIndex);
    printf("NOVA_SAN_PROBE_DEFECT_NOT_CAUGHT mode=address sink=%d\n", static_cast<int>(g_sanSink));
    fflush(stdout);
    fflush(stderr);
    free(const_cast<int32_t*>(values));
    return 0;
#elif defined(NOVA_CHECK_UNDEFINED)
    volatile int32_t value = INT32_MAX;
    volatile int32_t delta = (argc > 0) ? INT32_C(1) : INT32_C(2);
    g_sanSink = TriggerSignedOverflow(value, delta);
    printf("NOVA_SAN_PROBE_DEFECT_NOT_CAUGHT mode=undefined sink=%d\n", static_cast<int>(g_sanSink));
    fflush(stdout);
    fflush(stderr);
    return 0;
#else
    const int32_t safeArgc = (argc >= 0 && argc < 1000) ? static_cast<int32_t>(argc) : INT32_C(1);
    g_sanSink = safeArgc;

    HeapAllocator heap{};
    const AllocatorContext alloc = MakeAllocatorContext(heap);

    {
        rhi::DeviceDesc desc{};
        desc.backend = rhi::BackendType::Null;
        Result<Unique<rhi::NullDevice>> devRes = rhi::NullDevice::Create(alloc, desc);
        CHECK(devRes.IsOk());
        if (devRes.IsOk()) {
            Unique<rhi::NullDevice> device = static_cast<Unique<rhi::NullDevice>&&>(devRes.Value());

            render::Graphics2D g2d;
            const bool g2dOk = g2d.Initialize(alloc, 128u, 512u, 1024u).IsOk();
            CHECK(g2dOk);

            UiSystem ui;
            UiSystemConfig cfg{};
            cfg.allocator = alloc;
            cfg.device = device.Get();
            cfg.graphics2D = &g2d;
            const bool uiOk = g2dOk && ui.Initialize(cfg).IsOk();
            CHECK(uiOk);

            if (uiOk) {
                CHECK(ui.SetMemoryFile(StringView("san.rcss"), StringView(kRcss)).IsOk());

                Result<UiContextHandle> ctxRes = ui.CreateContext(StringView("san_ctx"), 800, 600, 1.0f);
                CHECK(ctxRes.IsOk());
                if (ctxRes.IsOk()) {
                    const UiContextHandle ctx = ctxRes.Value();

                    CHECK(ui.CreateDataModel(ctx, StringView("hud")).IsOk());
                    CHECK(gen::kTypeCount > 0u);
                    if (gen::kTypeCount > 0u) {
                        const gen::TypeBinding& gType = gen::kTypes[0];
                        CHECK(gType.property_count == 6u);
                        for (uint32_t i = 0u; i < gType.property_count; ++i) {
                            const gen::PropertyBinding& p = gType.properties[i];
                            if (StringView(p.type_name) == StringView("Int64")) {
                                CHECK(ui.RegisterFieldInt32(ctx, StringView("hud"), StringView(p.name), 0).IsOk());
                            } else if (StringView(p.type_name) == StringView("Bool")) {
                                CHECK(ui.RegisterFieldBool(ctx, StringView("hud"), StringView(p.name), false).IsOk());
                            }
                        }
                    }

                    Result<UiDocumentHandle> docRes = ui.LoadDocumentFromMemory(ctx, StringView(kRml), StringView("san.rml"));
                    CHECK(docRes.IsOk());
                    if (docRes.IsOk()) {
                        const UiDocumentHandle doc = docRes.Value();
                        CHECK(ui.UpdateContext(ctx).IsOk());

                        CHECK(ui.SetFieldInt32(ctx, StringView("hud"), StringView("score"), 42).IsOk());
                        CHECK(ui.SetFieldInt32(ctx, StringView("hud"), StringView("hp"), 75).IsOk());
                        CHECK(ui.SetFieldBool(ctx, StringView("hud"), StringView("shield"), true).IsOk());
                        CHECK(ui.UpdateContext(ctx).IsOk());

                        g2d.BeginFrame();
                        CHECK(ui.RenderContext(ctx, &g2d).IsOk());
                        CHECK(g2d.ClipStackDepth() == 0u);
                        rhi::SubmissionToken tok{};
                        tok.value = 1u;
                        ui.NotifyFrameSubmitted(tok);

                        UiDomSnapshot dom{};
                        CHECK(ui.CaptureDomSnapshot(ctx, doc, alloc, dom).IsOk());
                        const UiDomNodeSnapshot* ns = dom.FindById(StringView("s"));
                        const UiDomNodeSnapshot* nh = dom.FindById(StringView("h"));
                        const UiDomNodeSnapshot* nb = dom.FindById(StringView("b"));
                        CHECK(ns != nullptr && ns->text.Equals(StringView("\xE5\xBE\x97\xE5\x88\x86\xEF\xBC\x9A" "42")));
                        CHECK(nh != nullptr && nh->text.Equals(StringView("\xE7\x94\x9F\xE5\x91\xBD\xEF\xBC\x9A" "75")));
                        CHECK(nb != nullptr && nb->visible);

                        CHECK(ui.CloseDocument(ctx, doc).IsOk());
                        (void)ui.CollectDeferredDeletions(tok);
                    }
                    CHECK(ui.DestroyContext(ctx).IsOk());
                }
                ui.Shutdown();
            }
        }
    }

    const uint64_t activeCount = heap.ActiveCount();
    const uint64_t activeBytes = heap.ActiveBytes();
    CHECK(activeCount == 0u && activeBytes == 0u);
    printf("WIRE07_UI_SAN_PROBE checks=%u failures=%u leaks=%llu\n", g_checks, g_failures,
           static_cast<unsigned long long>(activeCount));
    fflush(stdout);
    fflush(stderr);
    return (g_failures == 0u && activeCount == 0u) ? 0 : 1;
#endif
}
