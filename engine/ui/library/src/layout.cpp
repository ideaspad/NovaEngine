#include <nova/ui_layout.hpp>

#include <stdlib.h>
#include <string.h>

namespace nova::ui::layout {
namespace {

// Both slots grow independently. Scratch space behind the rows is reused
// across validation, measurement and arrangement, including after a failed edit.
constexpr uint64_t kStorageLimit = 64ull * 1024 * 1024;

struct Scratch {
    float contentWidth = 0;
    float contentHeight = 0;
    float limitWidth = 0;
    float cursor = 0;
    uint64_t children = 0;
};

[[nodiscard]] float Max(float a, float b) noexcept {
    return a > b ? a : b;
}
[[nodiscard]] float Min(float a, float b) noexcept {
    return a < b ? a : b;
}

[[nodiscard]] float Clamp(float value, float minimum, float maximum) noexcept {
    return Max(minimum, Min(value, maximum));
}

[[nodiscard]] bool IsLength(float value) noexcept {
    return value >= 0 && value <= kMaxExtent;
}
[[nodiscard]] bool IsOffset(float value) noexcept {
    return value >= -kMaxExtent && value <= kMaxExtent;
}

// Reject invalid scalar values, overlong encodings and embedded NULs before
// delegating measurement to a platform provider.
[[nodiscard]] bool IsUtf8(Utf8 text) noexcept {
    if (text.size != 0 && !text.data) {
        return false;
    }
    for (uint32_t i = 0; i < text.size;) {
        const uint8_t first = static_cast<uint8_t>(text.data[i++]);
        if (!first) {
            return false;
        }
        if (first <= 0x7f) {
            continue;
        }
        if (first < 0xc2 || first > 0xf4) {
            return false;
        }
        const uint32_t extra = first < 0xe0 ? 1u : first < 0xf0 ? 2u : 3u;
        if (extra > text.size - i) {
            return false;
        }
        const uint8_t second = static_cast<uint8_t>(text.data[i]);
        if ((first == 0xe0 && second < 0xa0) || (first == 0xed && second > 0x9f) || (first == 0xf0 && second < 0x90) ||
            (first == 0xf4 && second > 0x8f)) {
            return false;
        }
        for (uint32_t j = 0; j < extra; ++j) {
            if ((static_cast<uint8_t>(text.data[i++]) & 0xc0) != 0x80) {
                return false;
            }
        }
    }
    return true;
}

[[nodiscard]] bool IsStyle(const Style& style) noexcept {
    const uint32_t bits = style.mask;
    return !(bits & ~kAllStyles) &&
           (!(bits & kFamily) ||
            (style.family.size > 0 && style.family.size <= kMaxNameBytes && IsUtf8(style.family))) &&
           (!(bits & kFontSize) || (style.fontSize > 0 && IsLength(style.fontSize))) &&
           (!(bits & kWeight) || (style.weight > 0 && style.weight <= 999)) &&
           (!(bits & kPadding) || IsLength(style.padding)) && (!(bits & kGap) || IsLength(style.gap)) &&
           (!(bits & kMotion) || IsLength(style.motionMs));
}

void ApplyStyle(const Style& from, Style& to) noexcept {
    if (from.mask & kColor) {
        to.color = from.color;
    }
    if (from.mask & kFamily) {
        to.family = from.family;
    }
    if (from.mask & kFontSize) {
        to.fontSize = from.fontSize;
    }
    if (from.mask & kWeight) {
        to.weight = from.weight;
    }
    if (from.mask & kPadding) {
        to.padding = from.padding;
    }
    if (from.mask & kGap) {
        to.gap = from.gap;
    }
    if (from.mask & kMotion) {
        to.motionMs = from.motionMs;
    }
}

[[nodiscard]] Status ValidateNode(const Node& node) noexcept {
    const Source& source = node.source;
    if (source.placementCount > kMaxPlacements || node.text.size > kMaxTextBytes) {
        return Status::Capacity;
    }
    if (!source.rootGuid || !source.instance || !source.generation || !source.localId ||
        (source.placementCount && !source.placements)) {
        return Status::InvalidTree;
    }
    for (uint32_t i = 0; i < source.placementCount; ++i) {
        if (!source.placements[i]) {
            return Status::InvalidTree;
        }
    }
    if (node.kind > Kind::Layer || node.flow > Flow::Column || node.horizontal > Align::Stretch ||
        node.vertical > Align::Stretch || node.input > Input::Receive || node.blend > Blend::PremultipliedAlpha ||
        !IsOffset(node.x) || !IsOffset(node.y) || (node.width != kAuto && !IsLength(node.width)) ||
        (node.height != kAuto && !IsLength(node.height)) || !IsLength(node.minWidth) || !IsLength(node.maxWidth) ||
        node.minWidth > node.maxWidth || !IsLength(node.minHeight) || !IsLength(node.maxHeight) ||
        node.minHeight > node.maxHeight || !IsLength(node.opacity) || node.opacity > 1 || !IsStyle(node.local) ||
        !IsStyle(node.instance) || !IsUtf8(node.text)) {
        return Status::InvalidArgument;
    }
    if ((node.kind == Kind::Button && !node.action) ||
        node.signature != (node.action ? ActionSignature::Invoke : ActionSignature::None)) {
        return Status::InvalidAction;
    }
    if ((node.kind == Kind::Image || node.kind == Kind::EffectSlot) && !node.payload) {
        return Status::MissingResource;
    }
    return Status::Ok;
}

[[nodiscard]] Status SizeStorage(const Request& request, uint64_t& bytes, uint64_t& sites) noexcept {
    if (request.count > kMaxNodes || request.language.size > kMaxNameBytes) {
        return Status::Capacity;
    }
    const Insets& safe = request.safe;
    if ((!request.nodes && request.count) || !request.language.size || !IsUtf8(request.language) ||
        !IsLength(request.scale) || request.scale == 0 || !IsLength(request.width) || !IsLength(request.height) ||
        !IsLength(safe.left) || !IsLength(safe.right) || !IsLength(safe.top) || !IsLength(safe.bottom) ||
        request.width <= safe.left + safe.right || request.height <= safe.top + safe.bottom ||
        !IsStyle(request.theme)) {
        return Status::InvalidArgument;
    }
    bytes = request.language.size +
            static_cast<uint64_t>(request.count) * (sizeof(Row) + sizeof(Scratch) + 2 * sizeof(uint32_t));
    sites = 0;
    uint32_t ancestor = kNone;
    for (uint32_t i = 0; i < request.count; ++i) {
        const Node& node = request.nodes[i];
        while (ancestor != node.parent) {
            if (ancestor == kNone) {
                return Status::InvalidTree;
            }
            ancestor = request.nodes[ancestor].parent;
        }
        ancestor = i;
        const Status valid = ValidateNode(node);
        if (valid != Status::Ok) {
            return valid;
        }
        sites += node.source.placementCount;
        Style style{};
        ApplyStyle(request.theme, style);
        ApplyStyle(node.local, style);
        ApplyStyle(node.instance, style);
        bytes += style.family.size + node.text.size;
    }
    bytes += sizeof(uint64_t) * sites;
    return bytes <= kStorageLimit ? Status::Ok : Status::Capacity;
}

[[nodiscard]] Utf8 CopyString(Utf8 source, char*& cursor) noexcept {
    if (!source.size) {
        return {};
    }
    Utf8 copy{cursor, source.size};
    memcpy(cursor, source.data, source.size);
    cursor += source.size;
    return copy;
}

// Compare complete identities on collision, including the ordered placement
// chain. Never truncate a local id to a pointer-sized integer.
[[nodiscard]] bool AddIdentity(const Row* rows, uint32_t index, uint32_t* slots, uint32_t count) noexcept {
    const Source& key = rows[index].source;
    uint64_t hash = key.rootGuid ^ key.localId;
    hash = hash * 1099511628211ull + key.instance;
    hash = hash * 1099511628211ull + key.component;
    hash = hash * 1099511628211ull + key.generation;
    for (uint32_t i = 0; i < key.placementCount; ++i) {
        hash = hash * 1099511628211ull + key.placements[i];
    }
    uint32_t at = static_cast<uint32_t>((hash ^ (hash >> 32)) % count);
    while (slots[at] != kNone) {
        if (rows[slots[at]].source == key) {
            return false;
        }
        at = (at + 1) % count;
    }
    slots[at] = index;
    return true;
}

[[nodiscard]] Rect SafeRect(const Request& request) noexcept {
    const Insets& safe = request.safe;
    return {safe.left, safe.top, request.width - safe.left - safe.right, request.height - safe.top - safe.bottom};
}

[[nodiscard]] Status BindRows(const Request& request, Row* rows, Scratch* scratch, uint32_t* slots, uint64_t* sites,
                              char* strings) noexcept {
    const float rootWidth = SafeRect(request).width / request.scale;
    if (!IsLength(rootWidth)) {
        return Status::InvalidArgument;
    }
    memset(slots, 0xff, 2 * request.count * sizeof(uint32_t));
    for (uint32_t i = 0; i < request.count; ++i) {
        const Node& node = request.nodes[i];
        Row& row = rows[i];
        row = {};
        row.source = node.source;
        if (row.source.placementCount) {
            memcpy(sites, row.source.placements, row.source.placementCount * sizeof(uint64_t));
            row.source.placements = sites;
            sites += row.source.placementCount;
        } else {
            row.source.placements = nullptr;
        }
        if (!AddIdentity(rows, i, slots, 2 * request.count)) {
            return Status::InvalidTree;
        }
        row.parent = node.parent;
        row.kind = node.kind;
        row.input = node.input;
        row.blend = node.blend;
        row.action = node.action;
        row.payload = node.payload;
        row.text = CopyString(node.text, strings);
        row.enabled = node.enabled && (node.parent == kNone || rows[node.parent].enabled);
        row.opacity = node.opacity * (node.parent == kNone ? 1.0f : rows[node.parent].opacity);
        row.instanceMask = node.instance.mask;
        row.localMask = node.local.mask & ~row.instanceMask;
        row.themeMask = request.theme.mask & ~(row.localMask | row.instanceMask);
        ApplyStyle(request.theme, row.style);
        ApplyStyle(node.local, row.style);
        ApplyStyle(node.instance, row.style);
        row.style.mask = kAllStyles;
        row.style.family = CopyString(row.style.family, strings);
        const float available = node.parent == kNone ? rootWidth : scratch[node.parent].limitWidth;
        const float width = Clamp(node.width == kAuto ? available : node.width, node.minWidth, node.maxWidth);
        scratch[i] = {};
        scratch[i].limitWidth = Max(0, width - 2 * row.style.padding);
    }
    return Status::Ok;
}

void IncludeChild(Flow flow, float gap, const Node& child, const Rect& bounds, Scratch& parent) noexcept {
    const float spacing = parent.children++ ? gap : 0;
    const float width = Max(0, bounds.width + child.x);
    const float height = Max(0, bounds.height + child.y);
    parent.contentWidth = flow == Flow::Row ? parent.contentWidth + width + spacing : Max(parent.contentWidth, width);
    parent.contentHeight =
        flow == Flow::Column ? parent.contentHeight + height + spacing : Max(parent.contentHeight, height);
}

[[nodiscard]] Status Measure(const Request& request, Row* rows, Scratch* scratch) noexcept {
    // Reverse preorder completes every child before calculating its parent's
    // intrinsic dimensions. Child offsets are relative to the flow position.
    for (uint32_t n = request.count; n > 0; --n) {
        const uint32_t i = n - 1;
        const Node& node = request.nodes[i];
        const Scratch& size = scratch[i];
        Row& row = rows[i];
        if (row.text.size) {
            if (!request.measure) {
                return Status::MissingResource;
            }
            const TextRequest text{row.text,
                                   row.style.family,
                                   request.language,
                                   row.style.fontSize * request.scale,
                                   Max(1, size.limitWidth * request.scale),
                                   row.style.weight,
                                   node.wrap};
            if (!IsLength(text.fontSize) || text.fontSize == 0 || !IsLength(text.maxWidth)) {
                return Status::InvalidArgument;
            }
            const Status measured = request.measure(request.context, text, row.metrics);
            if (measured != Status::Ok) {
                return measured;
            }
            if (!IsLength(row.metrics.width) || !IsLength(row.metrics.height) || !IsLength(row.metrics.baseline) ||
                row.metrics.baseline > row.metrics.height) {
                return Status::MeasureFailed;
            }
        }
        const float padding = 2 * row.style.padding;
        const float width = Max(size.contentWidth, row.metrics.width / request.scale) + padding;
        const float height = Max(size.contentHeight, row.metrics.height / request.scale) + padding;
        row.bounds.width = Clamp(node.width == kAuto ? width : node.width, node.minWidth, node.maxWidth);
        row.bounds.height = Clamp(node.height == kAuto ? height : node.height, node.minHeight, node.maxHeight);
        if (node.parent != kNone) {
            IncludeChild(request.nodes[node.parent].flow, rows[node.parent].style.gap, node, row.bounds,
                         scratch[node.parent]);
        }
    }
    return Status::Ok;
}

[[nodiscard]] Rect Intersect(const Rect& a, const Rect& b) noexcept {
    const float left = Max(a.x, b.x);
    const float top = Max(a.y, b.y);
    return {left, top, Max(0, Min(a.x + a.width, b.x + b.width) - left),
            Max(0, Min(a.y + a.height, b.y + b.height) - top)};
}

[[nodiscard]] float AlignOffset(Align align, float available, float& extent, float minimum, float maximum) noexcept {
    switch (align) {
        case Align::Stretch:
            extent = Clamp(available, minimum, maximum);
            return 0;
        case Align::Center:
            return (available - extent) / 2;
        case Align::End:
            return available - extent;
        case Align::Start:
            return 0;
    }
    return 0;
}

[[nodiscard]] Status Arrange(const Request& request, Row* rows, Scratch* scratch) noexcept {
    const Rect safe = SafeRect(request);
    const float scale = request.scale;
    for (uint32_t i = 0; i < request.count; ++i) {
        Row& row = rows[i];
        const Node& node = request.nodes[i];
        Rect area = safe;
        Rect clip = safe;
        Flow flow = Flow::Stack;
        float x = node.x;
        float y = node.y;
        if (node.parent != kNone) {
            const Row& parent = rows[node.parent];
            const float padding = parent.style.padding;
            clip = parent.clip;
            area = {parent.transform.m02 + padding * scale, parent.transform.m12 + padding * scale,
                    Max(0, parent.bounds.width - 2 * padding) * scale,
                    Max(0, parent.bounds.height - 2 * padding) * scale};
            flow = request.nodes[node.parent].flow;
            float& cursor = scratch[node.parent].cursor;
            if (flow == Flow::Row) {
                x += cursor;
                cursor += Max(0, row.bounds.width + node.x) + parent.style.gap;
            } else if (flow == Flow::Column) {
                y += cursor;
                cursor += Max(0, row.bounds.height + node.y) + parent.style.gap;
            }
        }
        if (flow != Flow::Row) {
            x += AlignOffset(node.horizontal, area.width / scale, row.bounds.width, node.minWidth, node.maxWidth);
        }
        if (flow != Flow::Column) {
            y += AlignOffset(node.vertical, area.height / scale, row.bounds.height, node.minHeight, node.maxHeight);
        }
        const Rect target{area.x + x * scale, area.y + y * scale, row.bounds.width * scale, row.bounds.height * scale};
        if (!IsOffset(target.x) || !IsOffset(target.y) || !IsLength(target.width) || !IsLength(target.height)) {
            return Status::InvalidArgument;
        }
        row.transform = {scale, 0, target.x, 0, scale, target.y};
        row.clip = node.clip ? Intersect(clip, target) : clip;
    }
    return Status::Ok;
}

} // namespace

Status Service::Build(const Request& request, Storage& output) noexcept {
    uint64_t bytes = 0;
    uint64_t sites = 0;
    const Status valid = SizeStorage(request, bytes, sites);
    if (valid != Status::Ok) {
        return valid;
    }
    if (bytes > output.capacity) {
        void* memory = malloc(static_cast<size_t>(bytes));
        if (!memory) {
            return Status::Capacity;
        }
        free(output.memory);
        output.memory = memory;
        output.capacity = static_cast<size_t>(bytes);
    }

    // Placement ids precede the byte payload so every integer stays aligned.
    static_assert(sizeof(Row) % alignof(Scratch) == 0);
    static_assert(sizeof(Scratch) % alignof(uint64_t) == 0);
    static_assert(2 * sizeof(uint32_t) % alignof(uint64_t) == 0);
    Row* rows = static_cast<Row*>(output.memory);
    Scratch* scratch = reinterpret_cast<Scratch*>(rows + request.count);
    uint32_t* slots = reinterpret_cast<uint32_t*>(scratch + request.count);
    uint64_t* placements = reinterpret_cast<uint64_t*>(slots + 2 * request.count);
    char* strings = reinterpret_cast<char*>(placements + sites);
    const Utf8 language = CopyString(request.language, strings);
    const Status bound = BindRows(request, rows, scratch, slots, placements, strings);
    if (bound != Status::Ok) {
        return bound;
    }
    const Status measured = Measure(request, rows, scratch);
    if (measured != Status::Ok) {
        return measured;
    }
    const Status arranged = Arrange(request, rows, scratch);
    if (arranged != Status::Ok) {
        return arranged;
    }
    output.snapshot = {request.frame,
                       request.version,
                       request.bindingGeneration,
                       request.target,
                       request.targetGeneration,
                       0,
                       request.count ? rows : nullptr,
                       request.count,
                       language};
    return Status::Ok;
}

} // namespace nova::ui::layout
