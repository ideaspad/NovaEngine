#include "compare.hpp"

#include <nova/ui_controls.hpp>
#include <nova/ui_win32_text.hpp>

#include <inttypes.h>
#include <new>
#include <stdio.h>
#include <string.h>

namespace comparison {
namespace {
namespace ui = nova::ui::layout;

constexpr uint32_t kList = 0;
constexpr uint32_t kButton = 1;
constexpr uint32_t kEditor = 2;

struct Session {
    ui::Service service;
    ui::Controls controls{service};
    uint64_t serial = 0;
};

// One owner per comparison process. Include construction in Open and release
// both native buffers in Close, before the host samples retained memory.
Session* g_session = nullptr;

[[nodiscard]] ui::Node Node(ui::Kind kind, uint64_t localId, float x, float y, float width, float height) noexcept {
    ui::Node node{};
    node.source = {UINT64_C(0xc300000000000024), 1, 1, localId};
    node.kind = kind;
    node.x = x;
    node.y = y;
    node.width = width;
    node.height = height;
    return node;
}

template <size_t N> [[nodiscard]] bool Copy(char (&buffer)[N], ui::Utf8 text) noexcept {
    if (text.size >= N) {
        return false;
    }
    if (text.size) {
        memcpy(buffer, text.data, text.size);
    }
    buffer[text.size] = '\0';
    return true;
}
} // namespace

const char* Backend() noexcept {
    return "candidate";
}

bool Open() noexcept {
    if (g_session) {
        return false;
    }
    g_session = new (std::nothrow) Session{};
    return g_session != nullptr;
}

bool Layout(const Input& input) noexcept {
    if (!g_session || (input.scale != 1.0f && input.scale != 1.5f) || input.width <= 0 ||
        (input.key != 17 && input.key != 18)) {
        return false;
    }
    const float width = static_cast<float>(input.width);
    const uint64_t placements[] = {input.key, 4};
    ui::Node nodes[4]{};
    nodes[kList] = Node(ui::Kind::List, 1, 660, 238, width, 64);
    ui::Node& button = nodes[kButton];
    button = Node(ui::Kind::Button, 9, 0, 0, width, 64);
    button.parent = kList;
    button.source.placements = placements;
    button.source.placementCount = 2;
    button.source.component = 11;
    button.payload = input.key;
    button.action = 1000u + input.key;
    button.signature = ui::ActionSignature::Invoke;
    button.text = {"领奖", sizeof("领奖") - 1};
    button.input = ui::Input::Receive;
    button.enabled = input.enabled;
    nodes[kEditor] = Node(ui::Kind::TextInput, 2, 100, 100, 200, 40);
    nodes[kEditor].input = ui::Input::Receive;
    if (input.blocked) {
        nodes[3] = Node(ui::Kind::Panel, 3, 660, 238, width, 64);
        nodes[3].input = ui::Input::Block;
    }

    ui::Request request{};
    request.nodes = nodes;
    request.count = input.blocked ? 4u : 3u;
    request.frame = ++g_session->serial;
    request.version = request.frame;
    request.bindingGeneration = 1;
    request.width = 960 * input.scale;
    request.height = 540 * input.scale;
    request.scale = input.scale;
    request.theme.mask = ui::kFamily | ui::kFontSize;
    request.theme.family = {"Microsoft YaHei", sizeof("Microsoft YaHei") - 1};
    request.theme.fontSize = 20;
    request.measure = ui::MeasureDirectWrite;
    if (g_session->controls.Prepare(request) != ui::Status::Ok) {
        return false;
    }
    // The harness supplies a CPU presentation result. Even a failed attempt
    // consumes a submission, while the previous Shown snapshot stays live.
    const ui::Receipt receipt{request.frame, request.version, request.target, request.targetGeneration,
                              request.frame, input.present};
    const ui::Status expected = input.present ? ui::Status::Ok : ui::Status::NotPresented;
    return g_session->controls.Present(receipt) == expected;
}

bool Inspect(Geometry& out) noexcept {
    out = {};
    if (!g_session || g_session->service.Shown().count <= kButton) {
        return false;
    }
    const ui::Snapshot& shown = g_session->service.Shown();
    const ui::Row& row = shown.rows[kButton];
    const ui::Source& source = row.source;
    if (source.placementCount != 2 || source.placements[0] != row.payload || row.metrics.width <= 0 ||
        row.metrics.fallbacks != 0) {
        return false;
    }
    out.x = static_cast<int32_t>(row.transform.m02);
    out.y = static_cast<int32_t>(row.transform.m12);
    out.width = static_cast<int32_t>(row.bounds.width * row.transform.m00);
    out.height = static_cast<int32_t>(row.bounds.height * row.transform.m11);
    out.version = shown.version;
    const int size = snprintf(out.source, sizeof(out.source), "%" PRIu64 "/%" PRIu64 "/%" PRIu64 "/%" PRIu64,
                              source.placements[0], source.placements[1], source.localId, source.component);
    return size > 0 && static_cast<size_t>(size) < sizeof(out.source);
}

bool Pointer(bool down, int32_t x, int32_t y, uint32_t& action) noexcept {
    action = 0;
    if (!g_session) {
        return false;
    }
    ui::Controls& controls = g_session->controls;
    const float px = static_cast<float>(x);
    const float py = static_cast<float>(y);
    const ui::Hit hit = down ? controls.Press(0, px, py) : controls.Release(0, px, py);
    if (!hit.action) {
        return true;
    }
    const ui::Snapshot& shown = g_session->service.Shown();
    if (down || hit.row != kButton || hit.row >= shown.count || hit.action != 1000u + shown.rows[hit.row].payload) {
        return false;
    }
    action = static_cast<uint32_t>(hit.action);
    return true;
}

bool Edit(EditOp op, const char* utf8, Text& out) noexcept {
    out = {};
    if (!g_session || g_session->service.Shown().count <= kEditor) {
        return false;
    }
    ui::Controls& controls = g_session->controls;
    ui::Status status = ui::Status::Ok;
    switch (op) {
        case EditOp::Focus:
            status = controls.Focus(kEditor);
            break;
        case EditOp::Preedit:
        case EditOp::Commit: {
            if (!utf8) {
                return false;
            }
            const size_t length = strlen(utf8);
            if (length >= sizeof(out.preedit) ||
                (op == EditOp::Commit && controls.Edit(kEditor).text.size + length >= sizeof(out.committed))) {
                return false;
            }
            const ui::Utf8 text{utf8, static_cast<uint32_t>(length)};
            const uint64_t token = controls.Keyboard().token;
            status = op == EditOp::Commit ? controls.Commit(token, text) : controls.Composition(token, text);
            break;
        }
        case EditOp::Cancel:
            status = controls.Cancel(controls.Keyboard().token);
            break;
        case EditOp::Read:
            break;
        default:
            return false;
    }
    if (status != ui::Status::Ok) {
        return false;
    }
    const ui::EditView edit = controls.Edit(kEditor);
    out.requested = controls.Keyboard().requested;
    return Copy(out.committed, edit.text) && Copy(out.preedit, edit.preedit);
}

bool Close() noexcept {
    if (!g_session) {
        return false;
    }
    delete g_session;
    g_session = nullptr;
    return true;
}
} // namespace comparison
