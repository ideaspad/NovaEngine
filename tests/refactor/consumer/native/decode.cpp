#include "decode.hpp"

#if defined(NOVA_PACK_ONLY)
#error The package host must not compile the source texture adapter
#endif

namespace counter {

nova::preview::Status StagePng(nova::preview::Display display, const uint8_t* rgba, uint64_t size, uint32_t width,
                               uint32_t height, uint32_t x, uint32_t y, uint32_t sliceWidth, uint32_t sliceHeight,
                               nova::preview::Texture& texture) noexcept {
    // Validate the managed/native boundary before passing any borrowed pixels
    // to the display. Division first keeps even malformed dimensions in range.
    if (!display || texture || !rgba || !width || !height || size % 4 != 0 || uint64_t{width} * height != size / 4 ||
        !sliceWidth || !sliceHeight || x >= width || y >= height || sliceWidth > width - x ||
        sliceHeight > height - y) {
        return nova::preview::Status::Invalid;
    }
    const nova::preview::Image image{rgba, size, width, height, x, y, sliceWidth, sliceHeight};
    return nova::preview::Stage(display, image, texture);
}

} // namespace counter
