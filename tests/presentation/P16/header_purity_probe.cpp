// Verifies that spine_2d.hpp compiles completely standalone with zero STL
// containers and zero Esoteric vendor Spine headers.
#include "spine_2d.hpp"

int main() {
    const nova::spine_2d::SpineDarkColor2D dark = nova::spine_2d::PackDarkColorRGBA8(0.2f, 0.1f, 0.0f);
    return (dark.darkRGBA & 0xFF000000u) == 0u ? 0 : 1;
}
