#include <nova/graphics.hpp>

// A link-only control. Retain the actual full observer in optimized builds.
extern "C" {
__declspec(dllexport) decltype(&nova::graphics::Draw) NovaObserveEntry = &nova::graphics::Draw;
}
int main() {
    return NovaObserveEntry == nullptr;
}
