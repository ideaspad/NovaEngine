#pragma once
#include <nova/graphics.hpp>
namespace nova::graphics {
// Borrow only within the callback. Do not reenter the engine.
// Display and readback may fail independently. Redraw has no new World submission.
struct Observer {
    void* context = nullptr;
    void (*accepted)(void*, const world::DrawFrame&, const Output&, const Receipt&) noexcept = nullptr;
};
[[nodiscard]] Status DrawObserved(Display&, world::Store&, FrameToken, const world::DrawRequest&, const Output&,
                                  Receipt&, Observer) noexcept;
} // namespace nova::graphics
