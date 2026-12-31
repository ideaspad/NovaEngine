#include <nova/ui_layout.h>

#include <nova/ui_layout.hpp>
#if defined(NOVA_UI_BINDING_CONTROLS)
#include <nova/ui_controls.h>
#include <nova/ui_controls.hpp>

#include <string.h>
#endif
#if defined(NOVA_UI_BINDING_TEXT)
#include <nova/ui_win32_text.hpp>
#endif

#include <float.h>
#include <new>

namespace ui = nova::ui::layout;

// One service owns layout for this handle. The optional controls share it.
// Scratch adapts one batch and is reused until a larger forest arrives.
struct NovaUiLayout {
    ui::Service service{};
#if defined(NOVA_UI_BINDING_CONTROLS)
    ui::Controls controls{service};
#endif
    ui::Node* scratch = nullptr;
    uint32_t capacity = 0;

    NovaUiLayout() noexcept = default;
    NovaUiLayout(const NovaUiLayout&) = delete;
    NovaUiLayout& operator=(const NovaUiLayout&) = delete;

    ~NovaUiLayout() {
        delete[] scratch;
    }

    [[nodiscard]] bool Reserve(uint32_t count) noexcept {
        if (count <= capacity) {
            return true;
        }
        ui::Node* next = new (std::nothrow) ui::Node[count];
        if (!next) {
            return false;
        }
        delete[] scratch;
        scratch = next;
        capacity = count;
        return true;
    }
};

namespace {
// Preserve the pure layout build. In the controls build even calls through
// the original ABI must respect capture, rebinding and modal restrictions.
template <class T> [[nodiscard]] auto& Driver(T& layout) noexcept {
#if defined(NOVA_UI_BINDING_CONTROLS)
    return layout.controls;
#else
    return layout.service;
#endif
}

constexpr bool kWide = sizeof(void*) == 8;
constexpr bool kAlign8 = alignof(uint64_t) == 8;
static_assert(sizeof(void*) == 4 || (kWide && kAlign8));
static_assert(sizeof(float) == 4 && sizeof(NovaUiRect) == 16 && sizeof(NovaUiInsets) == 16);
static_assert(sizeof(NovaUiUtf8) == (kWide ? 16 : 8) && sizeof(NovaUiStyle) == (kWide ? 48 : 36));
static_assert(sizeof(NovaUiRequest) == (kWide ? 152 : kAlign8 ? 128 : 124));
static_assert(offsetof(NovaUiRequest, theme) == (kWide ? 88 : kAlign8 ? 84 : 80));
static_assert(sizeof(NovaUiNode) == (kWide ? 264 : 224) && alignof(NovaUiNode) == alignof(uint64_t));
static_assert(offsetof(NovaUiNode, local) == (kWide ? 128 : 120) && offsetof(NovaUiNode, text) == (kWide ? 224 : 192));
static_assert(sizeof(NovaUiReceipt) == (kAlign8 ? 48 : 44) && offsetof(NovaUiReceipt, presented) == 40);
static_assert(sizeof(NovaUiRow) == 192 && alignof(NovaUiRow) == alignof(uint64_t));
static_assert(offsetof(NovaUiRow, bounds) == 100 && offsetof(NovaUiRow, themeMask) == 160);
static_assert(sizeof(NovaUiSnapshot) == (kAlign8 ? 56 : 52) && sizeof(NovaUiHit) == 16);
static_assert(ui::kMaxNodes <= UINT32_MAX / sizeof(NovaUiNode) && ui::kMaxNodes <= SIZE_MAX / sizeof(ui::Node));

template <class T> constexpr uint32_t Code(T value) noexcept {
    return static_cast<uint32_t>(value);
}

static_assert(Code(ui::Status::Ok) == NOVA_UI_OK && Code(ui::Status::InvalidArgument) == NOVA_UI_INVALID_ARGUMENT &&
              Code(ui::Status::InvalidTree) == NOVA_UI_INVALID_TREE &&
              Code(ui::Status::InvalidAction) == NOVA_UI_INVALID_ACTION &&
              Code(ui::Status::MissingResource) == NOVA_UI_MISSING_RESOURCE &&
              Code(ui::Status::MeasureFailed) == NOVA_UI_MEASURE_FAILED &&
              Code(ui::Status::Capacity) == NOVA_UI_CAPACITY && Code(ui::Status::Stale) == NOVA_UI_STALE &&
              Code(ui::Status::NotPresented) == NOVA_UI_NOT_PRESENTED &&
              Code(ui::Status::Unavailable) == NOVA_UI_UNAVAILABLE && Code(ui::Status::Reentrant) == NOVA_UI_REENTRANT);
static_assert(Code(ui::Kind::Panel) == NOVA_UI_PANEL && Code(ui::Kind::Button) == NOVA_UI_BUTTON &&
              Code(ui::Kind::Text) == NOVA_UI_TEXT && Code(ui::Kind::Image) == NOVA_UI_IMAGE &&
              Code(ui::Kind::EffectSlot) == NOVA_UI_EFFECT_SLOT && Code(ui::Kind::Scroll) == NOVA_UI_SCROLL &&
              Code(ui::Kind::List) == NOVA_UI_LIST && Code(ui::Kind::TextInput) == NOVA_UI_TEXT_INPUT &&
              Code(ui::Kind::Layer) == NOVA_UI_LAYER);
static_assert(Code(ui::Flow::Stack) == NOVA_UI_STACK && Code(ui::Flow::Row) == NOVA_UI_ROW &&
              Code(ui::Flow::Column) == NOVA_UI_COLUMN);
static_assert(Code(ui::Align::Start) == NOVA_UI_START && Code(ui::Align::Center) == NOVA_UI_CENTER &&
              Code(ui::Align::End) == NOVA_UI_END && Code(ui::Align::Stretch) == NOVA_UI_STRETCH);
static_assert(Code(ui::Input::Pass) == NOVA_UI_PASS && Code(ui::Input::Block) == NOVA_UI_BLOCK &&
              Code(ui::Input::Receive) == NOVA_UI_RECEIVE);
static_assert(Code(ui::Blend::Alpha) == NOVA_UI_ALPHA && Code(ui::Blend::Opaque) == NOVA_UI_OPAQUE &&
              Code(ui::Blend::Additive) == NOVA_UI_ADDITIVE &&
              Code(ui::Blend::PremultipliedAlpha) == NOVA_UI_PREMULTIPLIED_ALPHA);
static_assert(Code(ui::ActionSignature::None) == NOVA_UI_NO_ACTION &&
              Code(ui::ActionSignature::Invoke) == NOVA_UI_INVOKE);
static_assert(ui::kColor == NOVA_UI_COLOR && ui::kFamily == NOVA_UI_FAMILY && ui::kFontSize == NOVA_UI_FONT_SIZE &&
              ui::kWeight == NOVA_UI_WEIGHT && ui::kPadding == NOVA_UI_PADDING && ui::kGap == NOVA_UI_GAP &&
              ui::kMotion == NOVA_UI_MOTION);

// The caller owns the backing allocations. Check alignment and range arithmetic
// before accessing any borrowed element, including nested placement paths.
template <class T> [[nodiscard]] bool Valid(const T* pointer, uint32_t count = 1) noexcept {
    const uintptr_t base = reinterpret_cast<uintptr_t>(pointer);
    return count == 0 || (pointer && base % alignof(T) == 0 && count <= (UINTPTR_MAX - base) / sizeof(T));
}

[[nodiscard]] bool ValidString(NovaUiUtf8 value) noexcept {
    return Valid(value.data, value.size);
}

[[nodiscard]] ui::Style ToStyle(const NovaUiStyle& style) noexcept {
    return {style.mask,     style.color,   {style.family.data, style.family.size},
            style.fontSize, style.weight,  style.padding,
            style.gap,      style.motionMs};
}

[[nodiscard]] ui::Node ToNode(const NovaUiNode& node) noexcept {
    ui::Node result{};
    result.parent = node.parent;
    result.source = {node.rootGuid,  node.instance,   node.generation,    node.localId,
                     node.component, node.placements, node.placementCount};
    result.kind = static_cast<ui::Kind>(node.kind);
    result.flow = static_cast<ui::Flow>(node.flow);
    result.horizontal = static_cast<ui::Align>(node.horizontal);
    result.vertical = static_cast<ui::Align>(node.vertical);
    result.input = static_cast<ui::Input>(node.input);
    result.blend = static_cast<ui::Blend>(node.blend);
    result.clip = node.clip != 0;
    result.enabled = node.enabled != 0;
    result.wrap = node.wrap != 0;
    result.x = node.x;
    result.y = node.y;
    result.width = node.width;
    result.height = node.height;
    result.minWidth = node.minWidth;
    result.minHeight = node.minHeight;
    result.maxWidth = node.maxWidth;
    result.maxHeight = node.maxHeight;
    result.opacity = node.opacity;
    result.local = ToStyle(node.local);
    result.instance = ToStyle(node.instanceStyle);
    result.text = {node.text.data, node.text.size};
    result.payload = node.payload;
    result.action = node.action;
    result.signature = static_cast<ui::ActionSignature>(node.signature);
    return result;
}

[[nodiscard]] ui::Status Convert(NovaUiLayout& layout, const NovaUiRequest* source, ui::Request& request) noexcept {
    if (!Valid(source)) {
        return ui::Status::InvalidArgument;
    }
    if (source->count > ui::kMaxNodes) {
        return ui::Status::Capacity;
    }
    if (source->count > source->nodeBytes / sizeof(NovaUiNode) || !Valid(source->nodes, source->count) ||
        !ValidString(source->language) || !ValidString(source->theme.family)) {
        return ui::Status::InvalidArgument;
    }
    for (uint32_t i = 0; i < source->count; ++i) {
        const NovaUiNode& node = source->nodes[i];
        if (node.clip > 1 || node.enabled > 1 || node.wrap > 1 || !Valid(node.placements, node.placementCount) ||
            !ValidString(node.text) || !ValidString(node.local.family) || !ValidString(node.instanceStyle.family)) {
            return ui::Status::InvalidArgument;
        }
    }
    if (!layout.Reserve(source->count)) {
        return ui::Status::Capacity;
    }
    for (uint32_t i = 0; i < source->count; ++i) {
        layout.scratch[i] = ToNode(source->nodes[i]);
    }
    request.nodes = layout.scratch;
    request.count = source->count;
    request.frame = source->frame;
    request.version = source->version;
    request.bindingGeneration = source->bindingGeneration;
    request.target = source->target;
    request.targetGeneration = source->targetGeneration;
    request.width = source->width;
    request.height = source->height;
    request.scale = source->scale;
    request.safe = {source->safe.left, source->safe.top, source->safe.right, source->safe.bottom};
    request.theme = ToStyle(source->theme);
    request.language = {source->language.data, source->language.size};
#if defined(NOVA_UI_BINDING_TEXT)
    request.measure = ui::MeasureDirectWrite;
#endif
    return ui::Status::Ok;
}

[[nodiscard]] NovaUiRect ToRect(const ui::Rect& rect) noexcept {
    return {rect.x, rect.y, rect.width, rect.height};
}

[[nodiscard]] NovaUiRow ToRow(const ui::Row& row) noexcept {
    const ui::Source& source = row.source;
    const ui::Transform& transform = row.transform;
    const ui::Style& style = row.style;
    const ui::TextMetrics& metrics = row.metrics;
    return {source.rootGuid, source.instance,   source.generation, source.localId,     source.component,
            row.payload,     row.action,        row.parent,        Code(row.kind),     Code(row.input),
            Code(row.blend), Code(row.enabled), transform.m00,     transform.m01,      transform.m02,
            transform.m10,   transform.m11,     transform.m12,     ToRect(row.bounds), ToRect(row.clip),
            row.opacity,     style.color,       style.fontSize,    style.weight,       style.padding,
            style.gap,       style.motionMs,    row.themeMask,     row.localMask,      row.instanceMask,
            metrics.width,   metrics.height,    metrics.baseline,  metrics.lines,      metrics.fallbacks};
}
} // namespace

extern "C" {
uint32_t nova_ui_create(uint32_t abi, uint32_t requestSize, uint32_t nodeSize, uint32_t rowSize,
                        NovaUiLayout** out) noexcept {
    if (!Valid(out)) {
        return NOVA_UI_INVALID_ARGUMENT;
    }
    if (abi != NOVA_UI_ABI || requestSize != sizeof(NovaUiRequest) || nodeSize != sizeof(NovaUiNode) ||
        rowSize != sizeof(NovaUiRow)) {
        return NOVA_UI_INCOMPATIBLE_ABI;
    }
    NovaUiLayout* layout = new (std::nothrow) NovaUiLayout{};
    if (!layout) {
        return NOVA_UI_CAPACITY;
    }
    *out = layout;
    return NOVA_UI_OK;
}

uint32_t nova_ui_destroy(NovaUiLayout* layout) noexcept {
    if (!Valid(layout)) {
        return NOVA_UI_INVALID_ARGUMENT;
    }
    delete layout;
    return NOVA_UI_OK;
}

uint32_t nova_ui_prepare(NovaUiLayout* layout, const NovaUiRequest* request) noexcept {
    if (!Valid(layout)) {
        return NOVA_UI_INVALID_ARGUMENT;
    }
    ui::Request native{};
    const ui::Status conversion = Convert(*layout, request, native);
    // Failed conversions submit the invalid default request. The native service
    // alone retires any outstanding candidate without changing the shown view.
    const ui::Status status = Driver(*layout).Prepare(native);
    for (uint32_t i = 0; i < native.count; ++i) {
        layout->scratch[i] = {};
    }
    return Code(conversion == ui::Status::Ok || status == ui::Status::Reentrant ? status : conversion);
}

uint32_t nova_ui_present(NovaUiLayout* layout, const NovaUiReceipt* receipt) noexcept {
    if (!Valid(layout) || !Valid(receipt) || receipt->presented > 1) {
        return NOVA_UI_INVALID_ARGUMENT;
    }
    return Code(Driver(*layout).Present({receipt->frame, receipt->version, receipt->target, receipt->targetGeneration,
                                         receipt->submission, receipt->presented != 0}));
}

uint32_t nova_ui_snapshot(const NovaUiLayout* layout, uint32_t shown, NovaUiRow* rows, uint32_t capacity,
                          NovaUiSnapshot* out) noexcept {
    if (!Valid(layout) || !Valid(out) || shown > 1 || !Valid(rows, capacity)) {
        return NOVA_UI_INVALID_ARGUMENT;
    }
    const ui::Snapshot& view = shown ? layout->service.Shown() : layout->service.Candidate();
    if (!view.version) {
        return NOVA_UI_UNAVAILABLE;
    }
    *out = {view.frame,      view.version, view.bindingGeneration, view.target, view.targetGeneration,
            view.submission, view.count};
    if (capacity < view.count) {
        return NOVA_UI_CAPACITY;
    }
    for (uint32_t i = 0; i < view.count; ++i) {
        rows[i] = ToRow(view.rows[i]);
    }
    return NOVA_UI_OK;
}

uint32_t nova_ui_hit_test(const NovaUiLayout* layout, float x, float y, NovaUiHit* out) noexcept {
    if (!Valid(layout) || !Valid(out) || !(x >= -FLT_MAX && x <= FLT_MAX && y >= -FLT_MAX && y <= FLT_MAX)) {
        return NOVA_UI_INVALID_ARGUMENT;
    }
    const ui::Hit hit = Driver(*layout).HitTest(x, y);
    *out = {Code(hit.input), hit.row, hit.action};
    return NOVA_UI_OK;
}

uint32_t nova_ui_focus(NovaUiLayout* layout, uint32_t row) noexcept {
    if (!Valid(layout)) {
        return NOVA_UI_INVALID_ARGUMENT;
    }
    return Code(Driver(*layout).Focus(row));
}

uint32_t nova_ui_focused(const NovaUiLayout* layout, uint32_t* out) noexcept {
    if (!Valid(layout) || !Valid(out)) {
        return NOVA_UI_INVALID_ARGUMENT;
    }
    *out = layout->service.Focused();
    return NOVA_UI_OK;
}

uint32_t nova_ui_invalidate(NovaUiLayout* layout) noexcept {
    if (!Valid(layout)) {
        return NOVA_UI_INVALID_ARGUMENT;
    }
    Driver(*layout).Invalidate();
    return NOVA_UI_OK;
}
} // extern "C"

#if defined(NOVA_UI_BINDING_CONTROLS)
#include "controls_binding.inl"
#endif
