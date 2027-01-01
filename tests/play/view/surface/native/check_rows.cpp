// CPU-only. Compile the same private decoder without exporting a test hook.
#include "live_direct.cpp"

namespace {
uint32_t words[kMaxRecords * kRowWords]{};

bool CheckRows() noexcept {
    for (uint32_t i = 0; i < kTextureSlots; ++i) {
        app.slots[i].texture.serial = i + 1;
    }
    for (uint32_t i = 0; i < kMaxRecords; ++i) {
        uint32_t* row = &words[kRowWords * i];
        row[0] = 0x40000000; // 2 by 1 at (i, -3), with shear.
        row[1] = 0x3e800000;
        const float x = static_cast<float>(i);
        memcpy(&row[2], &x, sizeof(x));
        row[3] = 0xbf000000;
        row[4] = 0x3f800000;
        row[5] = 0xc0400000;
        row[6] = 0xaabb0000 | i;
        row[7] = 0x80000000 | i;
        row[8] = i % kTextureSlots;
        row[9] = i + 1;
    }
    Rows decoded;
    if (decoded.DecodeAll(nullptr, 1) != Status::Invalid || decoded.DecodeAll(words, 0) != Status::Invalid ||
        decoded.DecodeAll(words, kMaxRecords + 1) != Status::Invalid || decoded.Data()) {
        return false;
    }
    constexpr uint32_t sizes[]{1, 127, 128, 129, 257, kMaxRecords};
    for (const uint32_t count : sizes) {
        if (decoded.DecodeAll(words, count) != Status::Ok) {
            return false;
        }
        for (uint32_t i = 0; i < count; ++i) {
            const draw::Sprite& record = decoded.Data()[i];
            if (record.texture.serial != i % kTextureSlots + 1 || record.rgba != (0xaabb0000 | i) ||
                record.m00 != 2 || record.m01 != .25f || record.m02 != static_cast<float>(i) ||
                record.m10 != -.5f || record.m11 != 1 || record.m12 != -3) {
                return false;
            }
        }
    }
    const draw::Sprite* const retained = decoded.Data();
    uint32_t* last = &words[kRowWords * (kMaxRecords - 1)];
    last[8] = kTextureSlots;
    if (decoded.DecodeAll(words, kMaxRecords) != Status::Invalid) {
        return false;
    }
    last[8] = 0;
    for (uint32_t i = 0; i < 6; ++i) {
        const uint32_t saved = last[i];
        last[i] = 0x7fc00000; // NaN
        if (decoded.DecodeAll(words, kMaxRecords) != Status::Invalid) {
            return false;
        }
        last[i] = 0xff800000; // -infinity
        if (decoded.DecodeAll(words, kMaxRecords) != Status::Invalid) {
            return false;
        }
        last[i] = saved;
    }
    if (decoded.DecodeAll(words, kMaxRecords) != Status::Ok || decoded.Data() != retained ||
        decoded.Data()[kMaxRecords - 1].texture.serial != 1) {
        return false;
    }
    decoded.Clear();
    return !decoded.Data();
}
} // namespace

int main() {
    if (!CheckRows()) {
        return 1;
    }
    puts("CPU decoder: 1/127/128/129/257/65536 rows, order, reject and recover passed");
    return 0;
}
