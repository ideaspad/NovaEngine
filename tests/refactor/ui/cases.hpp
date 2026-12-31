#pragma once

#include <nova/ui_layout.hpp>

#include <stdint.h>
#include <string.h>

namespace fixture {
namespace ui = nova::ui::layout;

constexpr uint64_t kRoot = UINT64_C(0xfe00000000000010);
constexpr uint64_t kClaimLeft = 1016;
constexpr uint64_t kClaimRight = 1017;

inline ui::Node Node(uint64_t id, uint32_t parent, float width, float height) noexcept {
    ui::Node node{};
    node.source = {kRoot, 1, 1, id};
    node.parent = parent;
    node.width = width;
    node.height = height;
    return node;
}

inline ui::Node Button(float width, float height, uint64_t action) noexcept {
    ui::Node node = Node(9, 0, width, height);
    node.kind = ui::Kind::Button;
    node.input = ui::Input::Receive;
    node.signature = ui::ActionSignature::Invoke;
    node.action = action;
    return node;
}

inline ui::Request View(const ui::Node* nodes, uint32_t count, uint64_t version) noexcept {
    ui::Request request{};
    request.nodes = nodes;
    request.count = count;
    request.version = version;
    request.frame = 100 + version;
    request.bindingGeneration = 1;
    request.width = 960;
    request.height = 540;
    return request;
}

inline ui::Receipt Receipt(const ui::Request& request, bool presented = true) noexcept {
    return {request.frame, request.version, request.target, request.targetGeneration, 200 + request.version, presented};
}

// Both placements use the same local button ID. The origins and height
// follow the gameplay fixture in tests/refactor/fixtures/RewardCards.cs.
struct Cards {
    uint64_t left[2]{16, 4};
    uint64_t right[2]{17, 4};
    ui::Node nodes[4]{Node(1, ui::kNone, 960, 540), Button(120, 64, kClaimLeft), Button(80, 64, kClaimRight),
                      Node(10, 0, 120, 64)};

    Cards() noexcept {
        nodes[1].source = {kRoot, 16, 1, 9, 11, left, 2};
        nodes[1].x = 180;
        nodes[1].y = 238;
        nodes[2].source = {kRoot, 17, 1, 9, 11, right, 2};
        nodes[2].x = 660;
        nodes[2].y = 238;
        nodes[3].kind = ui::Kind::EffectSlot;
        nodes[3].payload = 27;
        nodes[3].x = 660;
        nodes[3].y = 238;
    }
    Cards(const Cards&) = delete;
    Cards& operator=(const Cards&) = delete;

    [[nodiscard]] ui::Request Request(uint64_t version, uint32_t count = 3) const noexcept {
        return View(nodes, count, version);
    }
};

// A deliberately fixed two-em label isolates layout from installed fonts.
// DirectWrite and real font fallback are exercised separately in text.cpp.
inline ui::Status Measure(void*, const ui::TextRequest& request, ui::TextMetrics& output) noexcept {
    if (request.text.size != 6 || !request.text.data || memcmp(request.text.data, "领取", 6) != 0 ||
        request.language.size != 5 || !request.language.data || memcmp(request.language.data, "zh-CN", 5) != 0 ||
        request.family.size != 4 || !request.family.data || memcmp(request.family.data, "Test", 4) != 0 ||
        request.weight != 600 || request.maxWidth <= 0) {
        return ui::Status::MeasureFailed;
    }
    output = {2 * request.fontSize, request.fontSize, request.fontSize * 0.75f, 1, 1};
    return ui::Status::Ok;
}
} // namespace fixture
