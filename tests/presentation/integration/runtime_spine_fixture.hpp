#pragma once

#include "presentation_catalog.hpp"
#include "spine_reference_fixture.hpp"

namespace nova::runtime_spine_fixture {
inline void Write(Array<uint8_t>& bytes, uint64_t n, uint32_t len = 4u) noexcept {
    for (uint32_t i = 0; i < len; ++i)
        (void)bytes.TryPushBack(static_cast<uint8_t>(n >> (8u * i)));
}

[[nodiscard]] inline bool Build(AllocatorContext alloc, Array<uint8_t>& npac, Array<uint8_t>& payload,
                                bool movingRoot = false) noexcept {
    npac.Clear();
    payload.Clear();
    if (!npac.Reserve(284u) || !payload.Reserve(2u * (8u + 256u * 256u * 4u) + 4096u))
        return false;
    Write(npac, 0x4341504eu);
    Write(npac, 1u);
    Write(npac, 0u);
    Write(npac, 3u);
    Write(npac, 2u);
    Write(npac, 1u);
    Write(npac, 0u, 8u);
    for (uint32_t i = 0u; i < 3u; ++i) {
        const size_t start = payload.Size();
        if (i == 2u) {
            Array<uint8_t> data(alloc);
            if (!data.Reserve(4096u))
                return false;
            for (uint32_t k = 0; k < 4096u; ++k)
                (void)data.TryPushBack(0u);
            auto built = spine::BuildCanonicalSpine42Spn1(
                data.AsSpan(), spine::kSpn1CapTwoColorTint | spine::kSpn1CapSequence | spine::kSpn1CapClipping, true,
                true);
            if (built.IsErr())
                return false;
            if (movingRoot) {
                // Same length, preserving the SPN1 envelope. The catalog below
                // hashes these bytes. Only sequence_cycle translates the root.
                constexpr char from[] = R"([{"time":0},{"time":0.4}])";
                constexpr char to[] = R"([{},{"time":0.4,"x":20} ])";
                static_assert(sizeof(from) == sizeof(to));
                bool changed = false;
                for (size_t j = 0u; j + sizeof(from) - 1u <= built.Value(); ++j) {
                    if (memcmp(data.Data() + j, from, sizeof(from) - 1u) != 0) continue;
                    memcpy(data.Data() + j, to, sizeof(to) - 1u);
                    changed = true;
                    break;
                }
                if (!changed) return false;
            }
            for (size_t k = 0; k < built.Value(); ++k)
                (void)payload.TryPushBack(data[k]);
        } else {
            Write(payload, 0x3147524eu);
            Write(payload, 256u, 2u);
            Write(payload, 256u, 2u);
            for (uint32_t j = 0; j < 256u * 256u; ++j)
                Write(payload, 0x802080ffu);
        }
        const size_t size = payload.Size() - start;
        Write(npac, 0x21u + i, 8u);
        Write(npac, 0u);
        Write(npac, i == 2u ? 8u : 1u, 2u);
        Write(npac, 1u, 2u);
        Write(npac, 1u, 8u);
        Write(npac, start, 8u);
        Write(npac, size);
        Write(npac, 0u);
        Write(npac, i == 2u ? 2u : 0u);
        Write(npac, 0u);
        const auto sha = asset::ComputeSha256({payload.Data() + start, size});
        for (const uint8_t c : sha.bytes)
            (void)npac.TryPushBack(c);
    }
    Write(npac, 0u);
    Write(npac, 1u);
    Write(npac, 2u);

    return true;
}
} // namespace nova::runtime_spine_fixture
