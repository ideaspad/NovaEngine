#include "surface.hpp"

// CPU adapter only. Exercise the production input boundary without a display.
namespace surface {
static uint32_t submitted = 0;
uint32_t Start(const wchar_t*, const Digest&, const Digest&, uint64_t) noexcept {
    return 1;
}

uint32_t Stop() noexcept {
    return 0;
}

uint32_t Draw(const uint32_t* rows, uint32_t count, uint8_t*, uint64_t, NovaSurfaceReceipt& receipt) noexcept {
    struct Quad {
        float m00, m01, m02, m10, m11, m12;
        uint32_t rgba;
    };
    for (uint32_t i = 0; i < count; ++i) {
        Quad q{};
        Apply(q, rows + i * kWords);
        if (q.m00 != 2 || q.m01 != 0.25f || q.m02 != static_cast<float>(i) ||
            q.m10 != -0.5f || q.m11 != 1 || q.m12 != -3 || q.rgba != (0xaabb0000u | i)) {
            return 1;
        }
    }
    ++submitted;
    receipt = {submitted, 1, 1, submitted, 2, 3, count, 1, 1, 1, 1};
    return 0;
}
} // namespace surface

int main() {
    using namespace surface;
    uint32_t words[kSprites * kWords]{};
    for (uint32_t i = 0; i < kSprites; ++i) {
        uint32_t* row = &words[i * kWords];
        row[0] = 0x40000000;
        row[1] = 0x3e800000;
        const float x = static_cast<float>(i);
        memcpy(&row[2], &x, sizeof(x));
        row[3] = 0xbf000000;
        row[4] = 0x3f800000;
        row[5] = 0xc0400000;
        row[6] = 0xaabb0000u | i;
        row[7] = i;
        row[8] = i % kSlots;
        row[9] = i + 1;
    }
    owner = {GetCurrentThreadId(), nullptr, 2, 2, true};
    NovaSurfaceReceipt receipt{};
    uint8_t buffer[16]{};
    if (ViewDraw(words, 1, buffer, 16, &receipt) || ViewDraw(words, kSprites, buffer, 16, &receipt) ||
        ViewDraw(words, kSprites + 1, buffer, 16, &receipt) != 104 || receipt.submitted ||
        ViewDraw(words, 0, buffer, 16, &receipt) != 104 || ViewDraw(words, 1, buffer, 15, &receipt) != 104 ||
        ViewDraw(nullptr, 1, buffer, 16, &receipt) != 104 || ViewDraw(words, 1, nullptr, 16, &receipt) != 104) {
        return 1;
    }
    uint32_t* last = &words[(kSprites - 1) * kWords];
    last[8] = kSlots;
    if (ViewDraw(words, kSprites, buffer, 16, &receipt) != 104) {
        return 2;
    }
    last[8] = kSlots - 1;
    for (uint32_t i = 0; i < 6; ++i) {
        const uint32_t saved = last[i];
        last[i] = 0x7fc00000u;
        if (ViewDraw(words, kSprites, buffer, 16, &receipt) != 104) {
            return 3;
        }
        last[i] = 0xff800000u;
        if (ViewDraw(words, kSprites, buffer, 16, &receipt) != 104) {
            return 4;
        }
        last[i] = saved;
    }
    {
        Call nested;
        if (!nested.entered || ViewDraw(words, 1, buffer, 16, &receipt) != 212 || ViewClose() != 212) {
            return 5;
        }
    }
    owner.thread ^= 1u;
    if (ViewDraw(words, 1, buffer, 16, &receipt) != 211) {
        return 6;
    }
    owner.thread = GetCurrentThreadId();
    return ViewDraw(words, kSprites, buffer, 16, &receipt) || submitted != 3 || ViewClose() ? 7 : 0;
}
