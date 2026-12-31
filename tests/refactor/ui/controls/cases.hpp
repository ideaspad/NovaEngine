#pragma once

#include <nova/ui_controls.hpp>

#include <stdint.h>

namespace fixture {
namespace ui = nova::ui::layout;

inline ui::Node Node(uint32_t parent, uint64_t localId, ui::Kind kind, float x, float y, float width, float height,
                     uint64_t action = 0) noexcept {
    ui::Node node{};
    node.parent = parent;
    node.source = {0x1234, 17, 1, localId};
    node.kind = kind;
    node.x = x;
    node.y = y;
    node.width = width;
    node.height = height;
    node.action = action;
    if (action) {
        node.signature = ui::ActionSignature::Invoke;
    }
    if (kind == ui::Kind::Button || kind == ui::Kind::TextInput) {
        node.input = ui::Input::Receive;
    }
    return node;
}

// Fixed metrics isolate composition and capture from any installed font.
inline ui::Status Measure(void*, const ui::TextRequest&, ui::TextMetrics& result) noexcept {
    result = {32, 16, 12, 1, 0};
    return ui::Status::Ok;
}

struct Panel {
    ui::Service service;
    ui::Controls controls{service};
    ui::Node nodes[6]{};
    uint64_t version = 0;
    uint64_t binding = 1;
    float scale = 1;
    ui::Insets safe{};

    [[nodiscard]] ui::Status Prepare(uint32_t count) noexcept {
        ui::Request request{};
        request.nodes = nodes;
        request.count = count;
        request.version = ++version;
        request.frame = 100 + version;
        request.bindingGeneration = binding;
        request.width = 640;
        request.height = 480;
        request.scale = scale;
        request.safe = safe;
        request.measure = Measure;
        return controls.Prepare(request);
    }

    [[nodiscard]] ui::Status Present(bool displayed = true) noexcept {
        return controls.Present({100 + version, version, 1, 1, 200 + version, displayed});
    }
};

// Four reusable slots over 4096 business rows. Keep action and local ID
// stable so only the full-width row key distinguishes recycled entries.
constexpr uint64_t kFirstKey = UINT64_C(0xf100000000000001);
constexpr uint32_t kRows = 4096;
constexpr float kStride = 30;

inline void BindWindow(Panel& panel, uint32_t first) noexcept {
    panel.nodes[0] = Node(ui::kNone, 1, ui::Kind::List, 8, 12, 160, 60);
    for (uint32_t i = 0; i < 4; ++i) {
        const uint32_t index = first + i;
        ui::Node& row = panel.nodes[i + 1];
        row = Node(0, i + 2, ui::Kind::Button, 0, static_cast<float>(index) * kStride, 160, kStride, 901 + i);
        row.payload = kFirstKey + index;
    }
    // The tail supplies the full scroll extent without allocating every control.
    panel.nodes[5] = Node(0, 6, ui::Kind::Panel, 0, (kRows - 1) * kStride, 160, kStride);
    panel.nodes[5].payload = kFirstKey + kRows - 1;
}
} // namespace fixture
