#include "compare.hpp"

#include "backends/null/null_device.hpp"
#include "internal/win32_glyph.hpp"
#include "memory/ownership.hpp"
#include "renderer2d.hpp"
#include "ui.hpp"

#include <stdio.h>
#include <string.h>
#include <utility>

namespace comparison {
namespace {

using namespace nova;
using namespace nova::ui;

// One live button. A row rebind changes its id and callback argument through
// the same model field without replacing the node or cancelling a pointer press.
constexpr char kDocument[] = R"rml(
<rml>
<head>
<style>
    body { width: 100%; height: 100%; font-family: Microsoft YaHei; font-size: 20dp; }
    .slot { position: absolute; display: block; left: 660dp; top: 238dp; height: 64dp; }
    .inactive { pointer-events: none; }
    #shield { z-index: 1; background-color: #333; }
    #editor { position: absolute; left: 100dp; top: 100dp; width: 200dp; height: 40dp; }
</style>
</head>
<body id="comparison" data-model="card">
    <button class="slot" data-attr-id="'claim' + row_key" data-event-click="claim(row_key)"
            data-class-inactive="inactive" data-attrif-disabled="inactive"
            data-style-width="extent + 'dp'">领奖</button>
    <div id="shield" class="slot" data-if="blocked" data-style-width="extent + 'dp'"></div>
    <input id="editor" type="text"/>
</body>
</rml>
)rml";

constexpr char kSource[] = "comparison.rml";
constexpr uint32_t kClaim = 1000;

struct Host {
    Unique<rhi::NullDevice> device;
    render::Graphics2D graphics;
    Win32GlyphRasterizer glyphs;
    UiSystem ui;
    UiContextHandle context;
    UiDocumentHandle document;
    uint64_t step = 0;
    float scale = 1.0f;

    [[nodiscard]] bool Initialize(AllocatorContext allocator) noexcept {
        rhi::DeviceDesc desc{};
        desc.backend = rhi::BackendType::Null;
        auto result = rhi::NullDevice::Create(allocator, desc);
        if (!result || !graphics.Initialize(allocator, 256, 1024, 2048) || !glyphs.Open()) {
            return false;
        }
        device = std::move(result.Value());
        UiSystemConfig config{};
        config.allocator = allocator;
        config.device = device.Get();
        config.graphics2D = &graphics;
        config.rasterizer = &glyphs;
        config.meshSubmitMode = UiMeshSubmitMode::CpuTransformed;
        if (!ui.Initialize(config)) {
            return false;
        }
        const auto viewport = ui.CreateContext("comparison", 960, 540, scale);
        if (!viewport) {
            return false;
        }
        context = viewport.Value();
        if (!ui.SetDispatchContext(context, 1, 1, 1) || !ui.CreateDataModel(context, "card") ||
            !ui.RegisterFieldInt32(context, "card", "row_key", 17) ||
            !ui.RegisterFieldInt32(context, "card", "extent", 80) ||
            !ui.RegisterFieldBool(context, "card", "blocked", false) ||
            !ui.RegisterFieldBool(context, "card", "inactive", false) ||
            !ui.BindActionCallback(context, "card", "claim", kClaim)) {
            return false;
        }
        const auto loaded = ui.LoadDocumentFromMemory(context, kDocument, kSource);
        if (!loaded) {
            return false;
        }
        document = loaded.Value();
        return true;
    }
};

HeapAllocator g_heap;
Unique<Host> g_host;

} // namespace

const char* Backend() noexcept {
    return "legacy";
}

bool Open() noexcept {
    if (g_host) {
        return false;
    }
    const AllocatorContext allocator = MakeAllocatorContext(g_heap);
    auto host = MakeUnique<Host>(allocator);
    if (!host || !host->Initialize(allocator)) {
        return false;
    }
    g_host = std::move(host);
    return true;
}

bool Layout(const Input& input) noexcept {
    if (!g_host || (input.scale != 1.0f && input.scale != 1.5f) || input.width <= 0 ||
        (input.key != 17 && input.key != 18)) {
        return false;
    }
    Host& host = *g_host;
    UiSystem& ui = host.ui;
    const UiContextHandle context = host.context;
    // This adapter has no presentation receipt. Withhold the mutation in the
    // host for this case. The previous live document still routes all input.
    if (!input.present) {
        return ui.IsInputEnabled(context);
    }
    ui.BeginFrame();
    if (host.scale != input.scale) {
        if (!ui.ResizeContext(context, static_cast<int32_t>(960 * input.scale), static_cast<int32_t>(540 * input.scale),
                              input.scale)) {
            return false;
        }
        host.scale = input.scale;
    }
    return ui.SetFieldInt32(context, "card", "extent", input.width) &&
           ui.SetFieldInt32(context, "card", "row_key", static_cast<int32_t>(input.key)) &&
           ui.SetFieldBool(context, "card", "blocked", input.blocked) &&
           ui.SetFieldBool(context, "card", "inactive", !input.enabled) && ui.UpdateViewportLayout(context) &&
           ui.IsInputEnabled(context);
}

bool Inspect(Geometry& out) noexcept {
    out = {};
    if (!g_host) {
        return false;
    }
    Host& host = *g_host;
    UiSystem& ui = host.ui;
    const auto first = ui.FindElementById(host.context, host.document, "claim17");
    const auto second = ui.FindElementById(host.context, host.document, "claim18");
    if (first.IsOk() == second.IsOk()) {
        return false;
    }
    const auto rect = ui.GetElementRect(first ? first.Value() : second.Value());
    const auto* atlas = ui.GetAtlas();
    if (!rect || !atlas || atlas->Stats().glyphsRasterized < 2 || atlas->Stats().placeholderFallbackCount != 0 ||
        atlas->Stats().hostRasterizeFailureCount != 0 || atlas->Stats().missingCodepointCount != 0) {
        return false;
    }
    out.x = rect.Value().x;
    out.y = rect.Value().y;
    out.width = rect.Value().width;
    out.height = rect.Value().height;
    out.version = ui.GetContextStats(host.context).layoutVersion;
    const int count = snprintf(out.source, sizeof(out.source), "%s#%s", kSource, first ? "claim17" : "claim18");
    return count > 0 && static_cast<size_t>(count) < sizeof(out.source);
}

bool Pointer(bool down, int32_t x, int32_t y, uint32_t& action) noexcept {
    action = 0;
    if (!g_host) {
        return false;
    }
    Host& host = *g_host;
    UiSystem& ui = host.ui;
    const uint64_t step = ++host.step;
    if (!ui.BeginStep(host.context, step) || !ui.ProcessPointerButton(host.context, 0, down, x, y, 0, step)) {
        return false;
    }
    UiActionEvent events[2]{};
    const size_t count = ui.DrainActionEvents(host.context, Span<UiActionEvent>(events, 2));
    if (count == 0) {
        return true;
    }
    const UiActionEvent& event = events[0];
    if (count != 1 || event.targetTick != step || event.sourceSequence != step || event.actionId != kClaim ||
        !event.actionName.Equals("claim") || event.arg.type != UiActionArgType::Int64 ||
        (event.arg.intValue != 17 && event.arg.intValue != 18) ||
        !event.sourceElementId.Equals(event.arg.intValue == 17 ? "claim17" : "claim18")) {
        return false;
    }
    action = event.actionId + static_cast<uint32_t>(event.arg.intValue);
    return true;
}

bool Edit(EditOp op, const char* utf8, Text& out) noexcept {
    out = {};
    if (!g_host) {
        return false;
    }
    Host& host = *g_host;
    UiSystem& ui = host.ui;
    const UiContextHandle context = host.context;
    switch (op) {
        case EditOp::Focus: {
            const auto editor = ui.FindElementById(context, host.document, "editor");
            if (!editor || !ui.FocusElement(editor.Value())) {
                return false;
            }
            break;
        }
        case EditOp::Preedit:
            if (!utf8 || !ui.ImeSetComposition(context, utf8)) {
                return false;
            }
            break;
        case EditOp::Commit:
            if (!utf8 || !ui.ImeCommitComposition(context, utf8)) {
                return false;
            }
            break;
        case EditOp::Cancel:
            if (!ui.ImeCancelComposition(context)) {
                return false;
            }
            break;
        case EditOp::Read:
            break;
        default:
            return false;
    }
    const UiImeState ime = ui.GetImeState(context);
    out.requested = ui.WantsTextInput(context);
    if (ime.preeditText.length >= sizeof(out.preedit)) {
        return false;
    }
    memcpy(out.preedit, ime.preeditText.data, ime.preeditText.length);
    if (out.requested) {
        return ui.GetEditableText(context, Span<char>(out.committed, sizeof(out.committed) - 1)).IsOk();
    }
    if (ime.committedValue.length >= sizeof(out.committed)) {
        return false;
    }
    memcpy(out.committed, ime.committedValue.data, ime.committedValue.length);
    return true;
}

bool Close() noexcept {
    if (!g_host) {
        return false;
    }
    const bool destroyed = g_host->ui.DestroyContext(g_host->context).IsOk();
    g_host->ui.Shutdown();
    g_host.Reset();
    return destroyed && g_heap.ActiveCount() == 0 && g_heap.InvalidDeallocationCount() == 0;
}

} // namespace comparison
