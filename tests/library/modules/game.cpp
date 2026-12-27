#include "halo.hpp"

namespace project {
namespace {

uint32_t Create(const Definition& source, Halo& halo) noexcept {
    const uint32_t field = Check(source);
    if (!field) {
        halo = {source, false, true};
    }
    return field;
}

uint32_t SetOpacity(Halo& halo, float opacity) noexcept {
    const Definition next{halo.value.texture, opacity};
    const uint32_t field = Check(next);
    if (!field && halo.alive) {
        halo.value = next;
        halo.dirty = true;
    }
    return field ? field : (halo.alive ? 0 : 1);
}

void Destroy(Halo& halo) noexcept {
    halo = {};
}

} // namespace

constinit const Factory kHaloFactory{Create, SetOpacity, Destroy};

} // namespace project
