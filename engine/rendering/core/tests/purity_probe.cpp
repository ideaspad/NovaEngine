#include <stdint.h>

#include "core/core.hpp"

int main() {
    nova::render::Viewport viewport;
    if (viewport.SetReferenceExtent(1280, 720).IsErr() || viewport.SetRect(0, 0, 1280, 720).IsErr() ||
        viewport.SetTargetExtent(nova::rhi::Extent2D{640, 360}).IsErr()) {
        return 1;
    }
    if (viewport.IsEmpty()) {
        return 1;
    }
    return 0;
}
