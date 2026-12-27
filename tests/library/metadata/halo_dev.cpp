#include "halo_impl.hpp"

#include <nova/halo_dev.hpp>

namespace nova::halo {

Result Inspect(Context& context, Token token, Inspection& out) noexcept {
    const Slot* slot = context.Find(token);
    if (!slot) {
        return {Status::Stale};
    }
    out = {slot->value, slot->pendingOpacity, slot->dirty, slot->submittedCount};
    return {};
}

} // namespace nova::halo
