#include "png.hpp"

#include <fcntl.h>
#include <io.h>
#include <stdio.h>

namespace {
constexpr uint32_t kMax = 64 * 1024 * 1024;
uint8_t batch[kMax]{};

bool Boundaries() noexcept {
    using namespace surface;
    Source images[kSlots]{};
    if (Parse(nullptr, 64, images, false) != Code::Invalid ||
        Parse(batch, kMax + 1, images, false) != Code::Capacity ||
        Parse(batch, 63, images, false) != Code::Invalid || Parse(batch, 64, images, true) != Code::Invalid ||
        Parse(batch, 65, images, false) != Code::Invalid || Parse(batch, 64, images, false) != Code::Ok) {
        return false;
    }
    batch[0] = 1;
    batch[3] = 1;
    if (Parse(batch, 64, images, false) != Code::Capacity) {
        return false;
    }
    batch[3] = 0;
    if (Parse(batch, 64, images, false) != Code::Invalid || Parse(batch, 65, images, false) != Code::Ok ||
        images[0].data != batch + 4 || images[0].bytes != 1 || images[15].bytes != 0) {
        return false;
    }
    const uint32_t part = (kMax / 4) - 16;
    for (uint32_t i = 0; i < 4; ++i) {
        memcpy(batch + i * (part + 4), &part, 4);
    }
    return Parse(batch, kMax, images, false) == Code::Ok;
}
} // namespace

int main(int argc, char**) {
    using namespace surface;
    if (argc == 1) {
        return Boundaries() ? 0 : 1;
    }
    if (_setmode(_fileno(stdin), _O_BINARY) == -1 || _setmode(_fileno(stdout), _O_BINARY) == -1) {
        return 2;
    }
    const uint32_t size = static_cast<uint32_t>(fread(batch, 1, kMax, stdin));
    if (fgetc(stdin) != EOF || ferror(stdin)) {
        return 3;
    }
    Source images[kSlots]{};
    const Code parsed = Parse(batch, size, images, true);
    if (parsed != Code::Ok) {
        return 10 + static_cast<int>(parsed);
    }
    for (const Source png : images) {
        Pixels image;
        const Code result = DecodePng(png, image);
        if (result != Code::Ok) {
            return 20 + static_cast<int>(result);
        }
        const uint16_t dimensions[]{static_cast<uint16_t>(image.width), static_cast<uint16_t>(image.height)};
        if (fwrite("NRG1", 1, 4, stdout) != 4 || fwrite(dimensions, 1, 4, stdout) != 4 ||
            fwrite(image.rgba, 1, image.bytes, stdout) != image.bytes) {
            return 4;
        }
    }
    return fflush(stdout) == 0 ? 0 : 5;
}
