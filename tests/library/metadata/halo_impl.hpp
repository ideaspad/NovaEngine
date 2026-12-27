#pragma once

#include "provider.hpp"

namespace nova::halo {

// Only the project implementation sees these slots. A generation of zero
// permanently retires an exhausted slot. Calls on a context are serialized.
struct Slot {
    Definition value{};
    float pendingOpacity = 1.0f;
    uint32_t generation = 1;
    bool active = false;
    bool dirty = false;
#if NOVA_HALO_BUILD_DEVELOPMENT
    uint32_t submittedCount = 0;
#endif
};

struct Context {
    static constexpr uint32_t kCapacity = 64;
    uint64_t owner = 0;
    Slot slots[kCapacity]{};

    [[nodiscard]] Slot* Find(Token token) noexcept {
        if (owner != token.owner || !token.slot || token.slot > kCapacity) {
            return nullptr;
        }
        Slot& slot = slots[token.slot - 1];
        return slot.active && slot.generation == token.generation ? &slot : nullptr;
    }
};

} // namespace nova::halo
