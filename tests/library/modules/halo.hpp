#pragma once

#include <stdint.h>

namespace project {

inline constexpr uint64_t kHaloGuid = 0xa001002003004005ULL;

struct Definition {
    uint64_t texture = 0;
    float opacity = 1;
};

// Zero denotes success. The two targets share the field numbers and constraints.
[[nodiscard]] inline uint32_t Check(const Definition& input) noexcept {
    if (input.texture == 0) {
        return 1;
    }
    return input.opacity >= 0 && input.opacity <= 1 ? 0 : 2;
}

struct Halo {
    Definition value{};
    bool dirty = false;
    bool alive = false;
};

struct Importer {
    uint32_t (*decode)(const Definition&, Definition&) noexcept;
};

struct Factory {
    uint32_t (*create)(const Definition&, Halo&) noexcept;
    uint32_t (*setOpacity)(Halo&, float) noexcept;
    void (*destroy)(Halo&) noexcept;
};

extern const Importer kHaloImporter;
extern const Factory kHaloFactory;

} // namespace project
