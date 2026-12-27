#include "app.hpp"

namespace sample_app {

bool Hud::Input(const nova::InputEdge& edge) noexcept {
    // Runtime routes only focused input. Key 1 activates this button.
    if (edge.code != 1 || (edge.kind != nova::InputKind::Press && edge.kind != nova::InputKind::Release)) {
        return false;
    }
    pressed = edge.kind == nova::InputKind::Press;
    ++consumed;
    return true;
}

void Hud::Reset() noexcept {
    // Losing focus cancels the hold without synthesizing a release.
    pressed = false;
}

void Hud::Build(const w::Binding& binding, uint32_t offset, w::DirectDraw& batch, w::DirectDraw& ui,
                g::Rect& clip) const noexcept {
    batch = {{12, 0, 2, 0, 12, 2}, binding, {101, 0x80808080u}};

    // Keep the full 16 px button in local coordinates. Only the center 8 px
    // are visible through its viewport, even when the parent view moves.
    clip = {offset + 4, 4, 8, 8};
    ui = {{16, 0, -4, 0, 16, -4}, binding, {102, pressed ? 0x000000c0u : 0x00000080u}};
}

} // namespace sample_app
